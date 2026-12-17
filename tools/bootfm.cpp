/*
 * bootfm - boot a two-CPU image on the emulated FM-7 and read back the screen.
 *
 * The kernel bringup needs three things that run6809 cannot provide:
 *
 *   1. A sub-CPU image.  On the FM-7 the text screen lives at $C000-$CFFF in
 *      the *sub* CPU's address space; the main CPU can only reach the sub side
 *      through the 128-byte shared window at $FC80-$FCFF, and only while the
 *      sub CPU has released the bus ($FD05 bit 7).  A kernel therefore needs a
 *      driver running on the sub CPU, and the loader has to place it there.
 *
 *   2. A text readback.  Console output is not a UART on this machine: it is
 *      80x25 cells in console RAM.  This tool decodes those cells to ASCII so
 *      a headless run still produces readable output (and a non-empty screen
 *      is a much stronger signal than a magic mailbox word).
 *
 *   3. A deterministic machine state.  Both CPUs are frozen with BUSREQ, the
 *      stack is placed below $8000 (above it is ROM at reset), and the ROM is
 *      switched out by the payload itself, not by the loader.
 *
 * Usage:
 *   bootfm -k kernel.srec [-S sub.srec] [-f 600] [-m 00F0] [-s 7FF0]
 *          [-r roms] [-t n [--trace-after f]] [-D addr,len]...
 *          [--raw] [--snapshot out.ppm]
 *
 * License: GPLv2, same as the rest of fm77-cli.
 */
#include "../emu.h"
#include "../vm/device.h"
#include "../vm/vm.h"
#include "../vm/fm7/fm7.h"
#include "../vm/fm7/fm7_mainmem.h"
#include "../vm/fm7/fm7_display.h"
#include "osd.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

const char *fm77cli_resource_dir = NULL;

namespace {

EMU *g_emu = NULL;
VM *g_vm = NULL;
FM7_MAINMEM *g_mem = NULL;
DISPLAY *g_disp = NULL;

int parse_hex(const char *s, int dflt)
{
    if (!s || !*s) return dflt;
    char *end = NULL;
    long v = strtol(s, &end, 16);
    if (end == s) return dflt;
    return (int)v;
}

int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Loader target: main RAM (FM7_MAINMEM::write_data8) or the sub CPU bus
 * (DISPLAY::write_data8, which decodes $0000-$FFFF as the sub side). */
bool load_srec(const char *path, bool sub, int *entry, int *bytes_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "bootfm: cannot open %s\n", path); return false; }
    char line[512];
    int first = -1, bytes = 0;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] != 'S') continue;
        if (line[1] != '1' && line[1] != '2' && line[1] != '3') continue;
        int count = hexval(line[2]) * 16 + hexval(line[3]);
        int alen = (line[1] == '1') ? 2 : (line[1] == '2' ? 3 : 4);
        int addr = 0;
        for (int i = 0; i < alen; i++)
            addr = (addr << 8) | (hexval(line[4 + 2 * i]) * 16 + hexval(line[5 + 2 * i]));
        int data = count - alen - 1;
        for (int i = 0; i < data; i++) {
            int pos = 4 + 2 * alen + 2 * i;
            int v = hexval(line[pos]) * 16 + hexval(line[pos + 1]);
            if (sub) g_disp->write_data8((uint32_t)(addr + i), (uint32_t)v);
            else     g_mem->write_data8((uint32_t)(addr + i), (uint32_t)v);
        }
        if (first < 0) first = addr;
        bytes += data;
    }
    fclose(f);
    printf("# bootfm: %s %d bytes from %s, first %04X\n",
           sub ? "sub" : "main", bytes, path, first);
    if (entry) *entry = first;
    if (bytes_out) *bytes_out = bytes;
    return first >= 0;
}

/* 80x25 cells, two bytes each, char then attribute.  Zero means "blank". */
void dump_text(bool show_blank_rows)
{
    printf("--- screen (console RAM $C000, 80x25) ---\n");
    int last = -1;
    for (int r = 0; r < 25; r++)
        for (int c = 0; c < 80; c++) {
            unsigned ch = g_disp->read_data8((uint32_t)(0xC000 + (r * 80 + c) * 2));
            if (ch && ch != 0x20) last = r;
        }
    if (last < 0) last = show_blank_rows ? 24 : 0;
    for (int r = 0; r <= last; r++) {
        printf("|");
        for (int c = 0; c < 80; c++) {
            unsigned ch = g_disp->read_data8((uint32_t)(0xC000 + (r * 80 + c) * 2));
            if (ch == 0) putchar(' ');
            else if (ch < 0x20 || ch > 0x7e) putchar('.');
            else putchar((int)ch);
        }
        printf("|\n");
    }
}

} // namespace

int main(int argc, char **argv)
{
    const char *kernel = NULL;
    const char *subimg = NULL;
    const char *romdir = "roms";
    const char *snapshot = NULL;
    int frames = 600;
    int stack = 0x7FF0;
    int substack = 0xD300;
    int mailbox = 0x00F0;
    int trace = 0;
    int strace = 0;
    int trace_after = 0;
    bool raw = false;
    /* The EXTRAM dip switch gates every DAT block below $30 in this machine
     * model, not just the extended RAM card (mainmem_mmr.cpp: an
     * `if(!extram_connected)` path turns blocks 0-$2F into holes).  With it off,
     * enabling the MMR therefore unmaps the kernel's own memory.  Default on so
     * a DAT image can work; --no-extram restores the factory state. */
#ifdef HAS_MMR
    bool extram = true;
#endif

    /* -D addr,len may repeat: a generic window onto main RAM, which is the only
     * way to read kernel state (the task table, a saved stack pointer) without
     * baking an address into the tool. */
    struct Dump { int addr; int len; };
    Dump dumps[8];
    int ndump = 0;

    /* --key frame:vk may repeat: press a key at a given frame.  Kernel-side
     * keyboard handling cannot be tested without this - the machine has no
     * other input path, and the keycode only reaches $FD01 through the
     * keyboard device's own 20 ms latch event. */
    struct Key { int frame; int vk; };
    Key keys[8];
    int nkey = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        auto next = [&]() -> const char * { return (i + 1 < argc) ? argv[++i] : NULL; };
        if (a[0] != '-') { kernel = a; continue; }
        if (!strcmp(a, "-k") || !strcmp(a, "--kernel")) kernel = next();
        else if (!strcmp(a, "-S") || !strcmp(a, "--sub")) subimg = next();
        else if (!strcmp(a, "-r") || !strcmp(a, "--rom-dir")) romdir = next();
        else if (!strcmp(a, "-f") || !strcmp(a, "--frames")) { const char *v = next(); if (v) frames = atoi(v); }
        else if (!strcmp(a, "-s") || !strcmp(a, "--stack")) stack = parse_hex(next(), stack);
        else if (!strcmp(a, "-S2")) substack = parse_hex(next(), substack);
        else if (!strcmp(a, "-m") || !strcmp(a, "--mailbox")) mailbox = parse_hex(next(), mailbox);
        else if (!strcmp(a, "-t") || !strcmp(a, "--trace")) { const char *v = next(); if (v) trace = atoi(v); }
        else if (!strcmp(a, "-T") || !strcmp(a, "--strace")) { const char *v = next(); if (v) strace = atoi(v); }
        else if (!strcmp(a, "--trace-after")) { const char *v = next(); if (v) trace_after = atoi(v); }
        else if (!strcmp(a, "--snapshot")) snapshot = next();
        else if (!strcmp(a, "-D") || !strcmp(a, "--dump")) {
            const char *v = next();
            if (v && ndump < 8) {
                dumps[ndump].addr = parse_hex(v, 0);
                const char *c = strchr(v, ',');
                dumps[ndump].len = c ? atoi(c + 1) : 16;
                if (dumps[ndump].len > 0) ndump++;
            }
        }
        else if (!strcmp(a, "--raw")) raw = true;
#ifdef HAS_MMR
        else if (!strcmp(a, "--no-extram")) extram = false;
        else if (!strcmp(a, "--extram")) extram = true;
#endif
        else if (!strcmp(a, "--key")) {
            const char *v = next();
            const char *c = v ? strchr(v, ':') : NULL;
            if (c && nkey < 8) {
                keys[nkey].frame = atoi(v);
                keys[nkey].vk = parse_hex(c + 1, 0);
                if (keys[nkey].vk > 0) nkey++;
            }
        }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            printf("usage: bootfm -k kernel.srec [-S sub.srec] [-f 600] [-m 00F0] "
                   "[-s 7FF0] [-r roms] [-t n] [--trace-after f] [-D addr,len]...\n"
                   "        [--key frame:vk]... [--raw] [--snapshot out.ppm]"
                   " [--no-extram]\n");
            return 0;
        } else {
            fprintf(stderr, "bootfm: unknown option %s\n", a);
            return 2;
        }
    }
    if (!kernel) {
        fprintf(stderr, "bootfm: -k kernel.srec is required\n");
        return 2;
    }

    fm77cli_resource_dir = romdir;

    initialize_config();
    config.sound_frequency = 0;
    config.sound_latency = 0;
    config.cpu_power = 100;
    config.full_speed = true;
#ifdef HAS_MMR
    if (extram) config.dipswitch |= FM7_DIPSW_EXTRAM;
    else config.dipswitch &= ~(uint32_t)FM7_DIPSW_EXTRAM;
    printf("# bootfm: extram=%s\n", extram ? "on" : "off");
#endif

    EMU emu;
    g_emu = &emu;
    g_vm = static_cast<VM *>(emu.get_vm());
    if (!g_vm) { fprintf(stderr, "bootfm: no VM\n"); return 1; }
    g_mem = g_vm->get_mainmem();
    g_disp = g_vm->get_display();
    MC6809 *cpu = g_vm->get_maincpu();
    MC6809 *sub = g_vm->get_subcpu();
    if (!g_mem || !g_disp || !cpu) {
        fprintf(stderr, "bootfm: machine lacks mainmem/display/maincpu\n");
        return 1;
    }

    /* Freeze both cores: the reset vectors are ROM, so an unheld CPU would run
     * the BASIC ROM and trample the payload before it is even placed. */
    cpu->write_signal(SIG_CPU_BUSREQ, 1, 1);
    if (sub) sub->write_signal(SIG_CPU_BUSREQ, 1, 1);

    /* Keep the main side off the shared window until the sub image is in. */
    g_mem->write_data8(0xFD05, 0x80);

    if (raw) {
        /* Raw images are for the main CPU only: no address in the file. */
        FILE *f = fopen(kernel, "rb");
        if (!f) { fprintf(stderr, "bootfm: cannot open %s\n", kernel); return 1; }
        std::vector<unsigned char> buf;
        unsigned char chunk[4096];
        size_t n;
        while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
            buf.insert(buf.end(), chunk, chunk + n);
        fclose(f);
        for (size_t i = 0; i < buf.size(); i++)
            g_mem->write_data8((uint32_t)(0x0100 + i), buf[i]);
        printf("# bootfm: main %zu bytes raw at 0100\n", buf.size());
    }

    int entry = 0x0100;
    if (!raw && !load_srec(kernel, false, &entry, NULL)) return 1;
    if (subimg && !load_srec(subimg, true, NULL, NULL)) return 1;

    /* Main: I and F masked so a BASIC timer tick cannot vector into ROM. */
    cpu->load_entry((uint16_t)entry, (uint16_t)stack, 0x50);
    if (sub) {
        /* The sub CPU has no ROM in our image; it starts at the top of its work
         * RAM ($D000) with its own stack just below the shared window. */
        sub->load_entry((uint16_t)0xD000, (uint16_t)substack, 0x50);
    }

    if (strace > 0 && sub) {
        for (int i = 0; i < strace; i++) {
            unsigned pc = sub->get_next_pc();
            printf("S%04X: %02X %02X %02X  s=%04X cc=%02X\n", pc,
                   (unsigned)g_disp->read_data8(pc),
                   (unsigned)g_disp->read_data8(pc + 1),
                   (unsigned)g_disp->read_data8(pc + 2),
                   (unsigned)sub->get_sp(), (unsigned)sub->get_cc());
            sub->run_one_opecode();
        }
        return 0;
    }

    if (trace > 0) {
        /* Trace-only mode does not drive machine events, so a timer interrupt
         * never arrives and anything the kernel does on a tick is invisible.
         * --trace-after runs real frames first, then records instructions. */
        if (trace_after > 0) {
            g_mem->write_data8(0xFD05, 0x00);
            cpu->write_signal(SIG_CPU_BUSREQ, 0, 1);
            if (sub) sub->write_signal(SIG_CPU_BUSREQ, 0, 1);
            for (int i = 0; i < trace_after; i++) g_emu->run();
        }
        unsigned pc0 = cpu->get_next_pc(), pc1 = sub ? sub->get_next_pc() : 0;
        printf("# bootfm: entry main=%04X sub=%04X\n", pc0, pc1);
        for (int i = 0; i < trace; i++) {
            unsigned pc = cpu->get_next_pc();
            printf("%04X: %02X %02X %02X  s=%04X\n", pc,
                   (unsigned)g_mem->read_data8(pc),
                   (unsigned)g_mem->read_data8(pc + 1),
                   (unsigned)g_mem->read_data8(pc + 2), (unsigned)cpu->get_sp());
            cpu->run_one_opecode();
        }
        return 0;
    }

    /* Release both cores.  $FD05 bit 7 = 0 hands the shared window back to the
     * sub CPU (see fm7_mainio.cpp set_fd05 / mainmem.c sub_halted). */
    g_mem->write_data8(0xFD05, 0x00);
    cpu->write_signal(SIG_CPU_BUSREQ, 0, 1);
    if (sub) sub->write_signal(SIG_CPU_BUSREQ, 0, 1);

    for (int i = 0; i < frames; i++) {
        for (int k = 0; k < nkey; k++) {
            if (i == keys[k].frame) {
                g_vm->key_down(keys[k].vk, false);
                printf("# bootfm: key %02X down at frame %d\n", keys[k].vk, i);
            } else if (i == keys[k].frame + 3) {
                /* Three frames later: the keyboard device latches the code into
                 * $FD01 on its own 20 ms event, so a press and release in the
                 * same frame would never be seen. */
                g_vm->key_up(keys[k].vk);
            }
        }
        g_emu->run();
    }

    (void)snapshot; /* framebuffer export lives in fm77cli; text is the signal here */

    /* Shared-window snapshot: halt the sub CPU first, because the window is
     * only readable while it has released the bus. */
    g_mem->write_data8(0xFD05, 0x80);
    printf("shared:");
    for (int i = 0; i < 32; i++)
        printf(" %02X", (unsigned)g_mem->read_data8((uint32_t)(0xFC80 + i)));
    printf("\n");
    printf("shared-ascii: |");
    for (int i = 4; i < 32; i++) {
        unsigned ch = g_mem->read_data8((uint32_t)(0xFC80 + i));
        putchar(ch >= 0x20 && ch < 0x7f ? (int)ch : '.');
    }
    printf("|\n");

    {
        unsigned pc = cpu->get_next_pc();
        printf("# bootfm: main pc=%04X sp=%04X", pc, (unsigned)cpu->get_sp());
        if (sub) printf("  sub pc=%04X", sub->get_next_pc());
        printf("  frames=%d\n", frames);
    }
    printf("mailbox %04X:", mailbox);
    for (int i = 0; i < 16; i++)
        printf(" %02X", (unsigned)g_mem->read_data8((uint32_t)(mailbox + i)));
    printf("\n");

    for (int d = 0; d < ndump; d++) {
        printf("dump %04X:", dumps[d].addr);
        for (int i = 0; i < dumps[d].len; i++) {
            unsigned a = (unsigned)(dumps[d].addr + i) & 0xFFFF;
            printf(" %02X", (unsigned)g_mem->read_data8(a));
        }
        printf("\n");
    }
    printf("fd03=%02X fd05=%02X\n", (unsigned)g_mem->read_data8(0xFD03),
           (unsigned)g_mem->read_data8(0xFD05));
    printf("vectors FFF0-FFFF:");
    for (int i = 0; i < 16; i++) printf(" %02X", (unsigned)g_mem->read_data8((uint32_t)(0xFFF0 + i)));
    printf("\n");
    dump_text(false);
    return 0;
}
