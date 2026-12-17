/*
 * run6809 - execute a CMOC-built 6809 program on the emulated FM-7 machine.
 *
 * Why this exists
 * ---------------
 * USim proves that a binary is correct for a plain 6809 core, but it is not an
 * FM-7: it has no main/sub CPU split, no MMR, no display hardware and no ROM
 * area.  This tool injects a raw binary into main RAM, points the main CPU at
 * it with interrupts masked, and lets the *machine* run it.  The program
 * reports through a fixed mailbox in RAM instead of a UART, so the host can
 * read results back after N frames.
 *
 * It is deliberately a bare-metal loader: no boot ROM is executed.  That keeps
 * the run deterministic and avoids needing a legal ROM set to test kernel
 * models.  It does mean this measures CPU + RAM + wiring, not disk or display.
 *
 * Usage:
 *   run6809 -b prog.bin [-a 2000] [-s F000] [-m 1F00] [-f 200] [-r roms]
 *
 * License: GPLv2, same as the rest of fm77-cli.
 */
#include "../emu.h"
#include "../vm/device.h"
#include "../vm/vm.h"
#include "../vm/fm7/fm7.h"
#include "../vm/fm7/fm7_mainmem.h"
#include "osd.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

/* Overridden from common.cpp: resource lookup root for ROM files. */
const char *fm77cli_resource_dir = NULL;

namespace {

EMU *g_emu = NULL;
VM *g_vm = NULL;
FM7_MAINMEM *g_mem = NULL;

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

/* Motorola S-record loader.  CMOC emits S1/S9 by default; the record carries
 * its own address, so the host does not have to know --org.  Returns the first
 * load address, or -1. */
bool load_srec(const char *path, int *entry)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "run6809: cannot open %s\n", path); return false; }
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
            g_mem->write_data8((uint32_t)(addr + i), (uint8_t)v);
        }
        if (first < 0) first = addr;
        bytes += data;
    }
    fclose(f);
    printf("# run6809 loaded %d bytes from S-records, first at %04X\n", bytes, first);
    if (entry) *entry = first;
    return first >= 0;
}

bool load_raw(const char *path, int addr, int max)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "run6809: cannot open %s\n", path); return false; }
    std::vector<unsigned char> buf;
    unsigned char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
        buf.insert(buf.end(), chunk, chunk + n);
    fclose(f);
    if ((int)buf.size() > max) {
        fprintf(stderr, "run6809: %zu bytes do not fit below %04X\n", buf.size(), addr + max);
        return false;
    }
    for (size_t i = 0; i < buf.size(); i++)
        g_mem->write_data8((uint32_t)(addr + (int)i), buf[i]);
    printf("# run6809 loaded %zu bytes at %04X\n", buf.size(), addr);
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    const char *binary = NULL;
    const char *romdir = "roms";
    int addr = 0x2000;
    int stack = 0xF000;
    int mailbox = 0x1F00;
    int frames = 200;
    int trace = 0;
    bool entry_given = false;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        auto next = [&]() -> const char * { return (i + 1 < argc) ? argv[++i] : NULL; };
        if (a[0] != '-') { binary = a; continue; }
        if (!strcmp(a, "-b") || !strcmp(a, "--binary")) binary = next();
        else if (!strcmp(a, "-r") || !strcmp(a, "--rom-dir")) romdir = next();
        else if (!strcmp(a, "-a") || !strcmp(a, "--addr")) { addr = parse_hex(next(), addr); entry_given = true; }
        else if (!strcmp(a, "-s") || !strcmp(a, "--stack")) stack = parse_hex(next(), stack);
        else if (!strcmp(a, "-m") || !strcmp(a, "--mailbox")) mailbox = parse_hex(next(), mailbox);
        else if (!strcmp(a, "-f") || !strcmp(a, "--frames")) frames = atoi(next());
        else if (!strcmp(a, "-t") || !strcmp(a, "--trace")) trace = atoi(next());
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            printf("usage: run6809 -b FILE [-a 2000] [-s F000] [-m 1F00] [-f 200] [-r roms]\n");
            return 0;
        } else {
            fprintf(stderr, "run6809: unknown option %s\n", a);
            return 2;
        }
    }
    if (!binary) {
        fprintf(stderr, "usage: run6809 -b FILE [-a 2000] [-s F000] [-m 1F00] [-f 200]\n");
        return 2;
    }

    fm77cli_resource_dir = romdir;

    initialize_config();
    config.sound_frequency = 0;
    config.sound_latency = 0;
    config.cpu_power = 100;
    config.full_speed = true;

    EMU emu;
    g_emu = &emu;
    g_vm = static_cast<VM *>(emu.get_vm());
    if (!g_vm) { fprintf(stderr, "run6809: no VM\n"); return 1; }
    g_mem = g_vm->get_mainmem();
    MC6809 *cpu = g_vm->get_maincpu();
    if (!g_mem || !cpu) { fprintf(stderr, "run6809: machine lacks mainmem/maincpu\n"); return 1; }

    /* Freeze both CPUs before touching memory: without boot ROMs the reset
     * vectors are garbage and either core would trample the payload. */
    /* BUSREQ, not HALTREQ: HALTREQ only latches a request that reset() turns
     * into MC6809_HALT_BIT, and releasing it leaves that bit set - the CPU
     * never resumes.  BUSREQ sets and clears the bit directly. */
    cpu->write_signal(SIG_CPU_BUSREQ, 1, 1);
    if (MC6809 *sub = g_vm->get_subcpu())
        sub->write_signal(SIG_CPU_BUSREQ, 1, 1);

    bool srec = false;
    {
        FILE *probe = fopen(binary, "rb");
        if (probe) { int c = fgetc(probe); fclose(probe); srec = (c == 'S'); }
    }
    if (srec) {
        int first = -1;
        if (!load_srec(binary, &first)) return 1;
        if (!entry_given) addr = first;
    } else {
        if (!load_raw(binary, addr, 0xFC00 - addr)) return 1;
    }

    /* CC = 0x50: I and F set, so the BASIC timer and keyboard cannot divert
     * execution into a ROM handler that we never loaded. */
    cpu->load_entry((uint16_t)addr, (uint16_t)stack, 0x50);
    if (trace > 0) {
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
    printf("# run6809 readback %04X:", addr);
    for (int i = 0; i < 4; i++) printf(" %02X", (unsigned)g_mem->read_data8((uint32_t)(addr + i)));
    printf("\n");
    printf("# run6809 entry pc=%04X next=%04X\n",
           (unsigned)cpu->get_pc(), (unsigned)cpu->get_next_pc());
    cpu->write_signal(SIG_CPU_BUSREQ, 0, 1);
    printf("# run6809 after release pc=%04X next=%04X\n",
           (unsigned)cpu->get_pc(), (unsigned)cpu->get_next_pc());

    for (int i = 0; i < frames; i++) g_emu->run();

    {
        unsigned pc = cpu->get_next_pc();
        printf("# run6809 stopped at pc=%04X frames=%d bytes=%02X %02X %02X %02X %02X %02X\n",
               pc, frames,
               (unsigned)g_mem->read_data8(pc), (unsigned)g_mem->read_data8(pc + 1),
               (unsigned)g_mem->read_data8(pc + 2), (unsigned)g_mem->read_data8(pc + 3),
               (unsigned)g_mem->read_data8(pc + 4), (unsigned)g_mem->read_data8(pc + 5));
    }
    printf("mailbox %04X:", mailbox);
    for (int i = 0; i < 16; i++)
        printf(" %02X", (unsigned)g_mem->read_data8((uint32_t)(mailbox + i)));
    printf("\n");
    return 0;
}
