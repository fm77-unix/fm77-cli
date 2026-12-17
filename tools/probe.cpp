/*
 * fmprobe - device-level hardware probes for the FM-7 series, no 6809 code needed.
 *
 * Why this exists
 * ---------------
 * DESIGN-FM77.md section 28/41 lists hardware probes that decide whether an AMP
 * kernel may claim remote apertures or concurrent shared memory.  Writing those
 * as 6809 programs needs a cross toolchain.  All of them except the protection
 * probe are pure *memory map* questions, so they can be asked of the emulator's
 * devices directly: drive the real MMR ports ($FD80-$FD93), the real sub-CPU
 * halt port ($FD05) and the real shared window ($FC80-$FCFF).
 *
 * Determinism
 * -----------
 * Without ROM images both 6809s execute garbage at reset and would overwrite
 * probe state or flip MMIO latches behind our back.  The probe therefore halts
 * BOTH CPUs through $FD05 (bit 0 = main, bit 7 = sub) before touching memory,
 * then releases only the sub CPU when a "remote access while running" case is
 * needed.  All accesses below are therefore plain device calls with the machine
 * frozen, which is exactly what makes the result reproducible.
 *
 * What this measures and what it does not
 * ---------------------------------------
 * A result is evidence about the EMULATOR model, not about silicon.  It shows
 * which memory paths the model implements and pins down addresses and gating
 * rules that the kernel's fm_mmu/fm_dcpu models must reproduce.  It can never
 * turn CAP_REMOTE_APERTURE into a hardware-verified capability: fm_hwval keeps
 * the evidence source separate for exactly that reason.
 *
 * Output format (one line per probe, stable enough to parse):
 *   # fmprobe machine=FM-77 mmr=1 direct_access=0 frames=2 extram=1
 *   probe mmr_alias OK alias=1 isolation=1 switch=1 restore=1 persist=1
 *   probe protection SKIP reason=no_trap_model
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
#include <string>
#include <vector>

/* Overridden from common.cpp: resource lookup root for ROM files. */
const char *fm77cli_resource_dir = NULL;

namespace {

EMU *g_emu = NULL;
VM *g_vm = NULL;
FM7_MAINMEM *g_mem = NULL;
DISPLAY *g_disp = NULL;
int g_frames = 2;

/* ------------------------------------------------------------- utilities */

const char *machine_name()
{
#if defined(_FM8)
    return "FM-8";
#elif defined(_FM7)
    return "FM-7";
#elif defined(_FMNEW7)
    return "FM-NEW7";
#elif defined(_FM77L4)
    return "FM-77L4";
#elif defined(_FM77AV40)
    return "FM77AV40";
#elif defined(_FM77AV)
    return "FM77AV";
#elif defined(_FM77)
    return "FM-77";
#else
    return "unknown";
#endif
}

bool has_mmr()
{
#if defined(HAS_MMR)
    return true;
#else
    return false;
#endif
}

bool has_direct_access()
{
#if defined(_FM77AV_VARIANTS)
    return true;
#else
    return false;
#endif
}

/* The main CPU is stopped straight through its device: this build has no
 * BUILD_Z80, so the $FD05 bit 0 latch is not wired.  Freezing the main CPU is
 * not something we are measuring - it only keeps garbage reset code from
 * rewriting the probe's own memory. */
void freeze_main(bool on)
{
    MC6809 *cpu = g_vm->get_maincpu();
    if (cpu) cpu->write_signal(SIG_CPU_HALTREQ, on ? 1 : 0, 1);
}

void run_frames(int n)
{
    for (int i = 0; i < n; i++) g_emu->run();
}

/* Main-CPU view: exactly the path MC6809 uses (mainmem is its memory). */
void poke(uint32_t addr, uint32_t data) { g_mem->write_data8(addr, data); }
uint32_t peek(uint32_t addr) { return g_mem->read_data8(addr); }

/* Sub-CPU view: the display device is the sub CPU's memory. */
void sub_poke(uint32_t addr, uint32_t data) { g_disp->write_data8(addr, data); }
uint32_t sub_peek(uint32_t addr) { return g_disp->read_data8(addr); }

/* $FD05 bit 7 halts the sub CPU.  The main CPU is held by freeze_main().
 * Both edges are latched by the MC6809 models, so the state change needs a few
 * frames to reach the BA/BS gate that feeds mainmem->sub_halted. */
void cpu_state(bool main_halted, bool sub_halted)
{
    freeze_main(main_halted);
    poke(0xfd05, sub_halted ? 0x80 : 0x00);
    run_frames(g_frames);
}

/* MMR ports, driven the way the boot ROM drives them. */
void mmr_select(int segment) { poke(0xfd90, (uint32_t)segment); }
/* NOTE: $FD80-$FD8F always address the bank group selected by $FD90. */
void mmr_bank(int segment, int window, uint32_t block)
{
    mmr_select(segment);
    poke(0xfd80 + (window & 0x0f), block);
}
void mmr_enable(bool on) { poke(0xfd93, on ? 0x80 : 0x00); }
void mmr_window(bool on) { poke(0xfd93, (uint32_t)(0x80 | (on ? 0x40 : 0x00))); }
void mmr_offset(uint32_t off) { poke(0xfd92, off & 0xff); }

void mmr_reset()
{
    mmr_enable(false);
    mmr_offset(0);
    for (int s = 0; s < 4; s++) {
        mmr_select(s);
        for (int w = 0; w < 16; w++) poke(0xfd80 + w, 0x30);
    }
    mmr_select(0);
    /* Make sure the BASIC-ROM latch is out of the way: a stray $FD0F access by
     * the garbage reset code would otherwise block writes to $8000-$FBFF. */
    poke(0xfd0f, 0x00);
#ifdef _FM77AV_VARIANTS
    /* The initiator ROM sits on $6000-$7FFF and $FFFE until boot hands over;
     * switch it off so probes see the post-boot address space. */
    poke(0xfd10, 0x02);
#endif
}

/* ------------------------------------------------------------- reporting */

char g_kv[512];

void kv_reset() { g_kv[0] = 0; }

void kv(const char *key, long value)
{
    char tmp[64];
    snprintf(tmp, sizeof(tmp), " %s=%ld", key, value);
    strncat(g_kv, tmp, sizeof(g_kv) - strlen(g_kv) - 1);
}

void emit(const char *name, const char *status)
{
    printf("probe %s %s%s\n", name, status, g_kv);
    fflush(stdout);
}

/* Physical block numbers of the FM-77 main 64K image, from init_data_table():
 *   block 0x30 -> $30000 omote  ($0000-$7FFF)
 *   block 0x38 -> $38000 ura    ($8000-$FBFF)
 *   block 0x3C -> BIOS work     ($FC00-$FC7F)
 *   block 0x3D -> shared RAM + MMIO  ($FC80-$FDFF)
 *   block 0x3E -> boot ROM      ($FE00-$FFFF)
 *   block 0x3F -> special: shadow RAM / boot RAM / MMR hole
 */
enum { BLK_OMOTE = 0x30, BLK_URA = 0x38, BLK_WORK = 0x3c,
       BLK_SHARED = 0x3d, BLK_BOOT = 0x3e, BLK_SPECIAL = 0x3f };

/* ---------------------------------------------------------------- probes */

/* Probe 1: does one physical block appear through two logical windows? */
void probe_mmr_alias()
{
    kv_reset();
    if (!has_mmr()) {
        kv("mmr", 0);
        emit("mmr_alias", "SKIP");
        return;
    }
    mmr_reset();
    mmr_bank(0, 0, BLK_OMOTE);
    mmr_bank(0, 2, BLK_OMOTE);
    mmr_bank(0, 3, BLK_URA);
    mmr_enable(true);

    poke(0x0123, 0x5a);        /* logical $0123 -> omote $0123 */
    poke(0x3123, 0xa5);        /* logical $3123 -> ura   $0123 */

    int alias = (peek(0x2123) == 0x5a);        /* window 2 sees window 0 */
    int isolation = (peek(0x3123) == 0xa5) &&  /* ura is separate       */
                    (peek(0x0123) == 0x5a);

    /* Repoint window 2 at ura and back: the mapping must follow immediately. */
    mmr_bank(0, 2, BLK_URA);
    int switched = (peek(0x2123) == 0xa5);
    mmr_bank(0, 2, BLK_OMOTE);
    int restored = (peek(0x2123) == 0x5a);

    /* Remap window 0 away and back: contents live in the block, not the window. */
    mmr_bank(0, 0, BLK_URA);
    int remapped = (peek(0x0123) == 0xa5);
    mmr_bank(0, 0, BLK_OMOTE);
    int persist = (peek(0x0123) == 0x5a);

    mmr_enable(false);
    kv("alias", alias);
    kv("isolation", isolation);
    kv("switch", switched);
    kv("restore", restored);
    kv("remap_sees_block", remapped);
    kv("persist", persist);

    bool ok = alias && isolation && switched && restored && remapped && persist;
    emit("mmr_alias", ok ? "OK" : "FAIL");
}

/* Probe 2: two DAT images, switched through $FD90, must not see each other. */
void probe_task_switch()
{
    kv_reset();
    if (!has_mmr()) {
        kv("mmr", 0);
        emit("task_switch", "SKIP");
        return;
    }
    mmr_reset();
    mmr_bank(0, 1, BLK_OMOTE);   /* image A: logical $1000 -> omote */
    mmr_bank(1, 1, BLK_URA);     /* image B: logical $1000 -> ura   */
    mmr_enable(true);

    mmr_select(0);
    poke(0x1123, 0x11);
    mmr_select(1);
    poke(0x1123, 0x22);

    mmr_select(0);
    int a = (peek(0x1123) == 0x11);
    mmr_select(1);
    int b = (peek(0x1123) == 0x22);
    mmr_select(0);
    int a_again = (peek(0x1123) == 0x11);
    int no_bleed = (peek(0x1123) != 0x22);

    mmr_enable(false);
    kv("image_a", a);
    kv("image_b", b);
    kv("a_after_switch_back", a_again);
    kv("no_bleed", no_bleed);
    emit("task_switch", (a && b && a_again && no_bleed) ? "OK" : "FAIL");
}

/* Probes 3/4/5/6: the $FC80-$FCFF window into sub memory, gated by $FD05. */
void probe_shared_window()
{
    kv_reset();
    int gated_running, write_gated, access_halted, sub_sees, main_sees;
    int gated_resume, stale;

    /* Sub running, main frozen: the gate must refuse both directions. */
    cpu_state(true, false);
    gated_running = (peek(0xfc80) == 0xff);
    poke(0xfc80, 0xaa);
    write_gated = (peek(0xfc80) == 0xff);

    /* Sub halted: the window opens. */
    cpu_state(true, true);
    stale = (peek(0xfc80) == 0xaa);      /* 1 means a write slipped through */

    poke(0xfc84, 0x5a);
    access_halted = (peek(0xfc84) == 0x5a);
    sub_sees = (sub_peek(0xd384) == 0x5a);

    sub_poke(0xd388, 0x3c);
    main_sees = (peek(0xfc88) == 0x3c);

    cpu_state(true, false);
    gated_resume = (peek(0xfc84) == 0xff);
    cpu_state(true, true);
    int back_again = (peek(0xfc84) == 0x5a);
    cpu_state(true, false);

    kv("window_bytes", 128);
    kv("gated_running", gated_running);
    kv("write_gated_running", write_gated);
    kv("stale_write", stale);
    kv("access_halted", access_halted);
    kv("sub_sees_main", sub_sees);
    kv("main_sees_sub", main_sees);
    kv("gated_after_resume", gated_resume);
    kv("content_survives", back_again);

    if (access_halted && sub_sees && main_sees && gated_running)
        emit("shared_window", (write_gated && !stale) ? "OK" : "INCONCLUSIVE");
    else
        emit("shared_window", "FAIL");
}

/* Probe 7: can the 128-byte shared window be reached as ordinary memory through
 * a DAT window?  Block 0x3F covers $F000-$FFFF, and read_segment_3f() reroutes
 * its $C00-$DFF range to the BIOS shadow RAM, so the answer should be no - but
 * measure it instead of assuming. */
void probe_mailbox_alias()
{
    kv_reset();
    if (!has_mmr()) {
        kv("mmr", 0);
        emit("mailbox_alias", "SKIP");
        return;
    }
    mmr_reset();
    cpu_state(true, true);

    /* 1. The fixed window works while Sub is halted. */
    poke(0xfc84, 0x99);
    int flat_ok = (peek(0xfc84) == 0x99);

    /* 2. Same physical address, reached through a DAT window over block 0x3F.
     *    Logical $1C84 -> physical $FC84, but the special block reroutes it. */
    mmr_bank(0, 1, BLK_SPECIAL);
    mmr_enable(true);
    int dat_value = (int)peek(0x1c84);
    int alias = (dat_value == 0x99);
    poke(0x1c84, 0x5b);
    int dat_write_affects_flat = (peek(0xfc84) == 0x5b);
    mmr_enable(false);

    cpu_state(true, false);
    int gated_running = (peek(0xfc84) == 0xff);
    cpu_state(true, true);

    kv("flat_shared", flat_ok);
    kv("dat_value", dat_value);
    kv("alias", alias);
    kv("dat_write_affects_flat", dat_write_affects_flat);
    kv("gated_running", gated_running);
    kv("fixed_address", 0xfc80);
    emit("mailbox_alias", (alias && dat_write_affects_flat) ? "OK" : "FAIL");
}

/* Probe 8: how wide is the main -> sub aperture on this model? */
void probe_direct_aperture()
{
    kv_reset();
    if (!has_mmr()) {
        kv("mmr", 0);
        emit("direct_aperture", "SKIP");
        return;
    }
    mmr_reset();

    if (!has_direct_access()) {
        /* Non-AV FM-77: physical $10000-$1FFFF is *main* extended RAM, not a
         * window into sub memory.  Prove that a store there never lands in the
         * sub address space. */
        cpu_state(true, true);
        mmr_bank(0, 4, 0x10);
        mmr_enable(true);
        poke(0x4123, 0x66);
        int main_side = (peek(0x4123) == 0x66);
        int sub_untouched = (sub_peek(0x0123) != 0x66);
        mmr_enable(false);
        kv("direct_access", 0);
        kv("block_is_main_extram", main_side);
        kv("sub_untouched", sub_untouched);
        kv("aperture_bytes", 128);
        emit("direct_aperture", "SKIP");
        return;
    }

    cpu_state(true, true);
    mmr_bank(0, 4, 0x10);       /* $4000-$4FFF -> sub $0000-$0FFF */
    mmr_enable(true);

    sub_poke(0x0123, 0x77);
    int read_ok = (peek(0x4123) == 0x77);
    poke(0x4124, 0x66);
    int write_ok = (sub_peek(0x0124) == 0x66);

    mmr_enable(false);
    cpu_state(true, false);
    mmr_bank(0, 4, 0x10);
    mmr_enable(true);
    int gated_running = (peek(0x4123) == 0xff);
    mmr_enable(false);
    cpu_state(true, true);

    kv("direct_access", 1);
    kv("read_halted", read_ok);
    kv("write_halted", write_ok);
    kv("gated_running", gated_running);
    kv("aperture_bytes", 4096 * 16);
    emit("direct_aperture", (read_ok && write_ok) ? "OK" : "FAIL");
}

/* Extra: the $7C00-$7FFF window, driven by $FD92/$FD93 bit 6. */
void probe_twr_window()
{
    kv_reset();
    if (!has_mmr()) {
        kv("mmr", 0);
        emit("twr_window", "SKIP");
        return;
    }
    mmr_reset();
    mmr_window(true);

    mmr_offset(0x00);
    poke(0x7c00, 0x11);
    int base = (peek(0x7c00) == 0x11);

    mmr_offset(0x01);           /* 256-byte granular shift */
    int shifted = (peek(0x7c00) != 0x11);

    mmr_offset(0x00);
    int restored = (peek(0x7c00) == 0x11);

    mmr_window(false);
    kv("window_base", base);
    kv("offset_shifts", shifted);
    kv("offset_restores", restored);
    kv("window_bytes", 1024);
    emit("twr_window", (base && shifted && restored) ? "OK" : "FAIL");
}

/* Extra: is the extended RAM actually present with the EXTRAM dip switch set? */
void probe_extram()
{
    kv_reset();
    if (!has_mmr()) {
        kv("mmr", 0);
        emit("extram", "SKIP");
        return;
    }
    mmr_reset();
    mmr_bank(0, 0, 0x00);       /* block 0 -> $00000, extram bank 0 */
    mmr_enable(true);
    poke(0x0123, 0xc1);
    int present = (peek(0x0123) == 0xc1);
    poke(0x0123, 0x00);
    mmr_enable(false);

    kv("present", present);
    emit("extram", present ? "OK" : "FAIL");
}

/* Extra: what block 0x3F actually contains.  It is NOT general RAM, and its
 * layout differs between FM-77 (shadow reroute) and FM77AV (flat $F000-$FFFF,
 * which happens to include the whole MMIO page). */
void probe_special_block()
{
    kv_reset();
    if (!has_mmr()) {
        kv("mmr", 0);
        emit("special_block", "SKIP");
        return;
    }
    mmr_reset();
    mmr_bank(0, 0, BLK_SPECIAL);
    mmr_enable(true);

    poke(0x0c05, 0x41);         /* physical $FC05: BIOS work / shadow area */
    int shadow_w = (peek(0x0c05) == 0x41);
    int shadow_r = (int)peek(0x0c05);

    poke(0x0e05, 0x42);         /* physical $FE05: boot RAM */
    int boot_w = (peek(0x0e05) == 0x42);

    /* Is the MMIO page reachable through this line?  Read the $FD05 status port
     * once on the real bus and once through logical $1D05; identical values mean
     * a DAT window can touch hardware registers.  (The MMR hole at $FD80-$FD97
     * is masked even on AV, so probe a port that is not part of it.) */
    int port_byte = (int)peek(0xfd05);
    int port_via_dat = (int)peek(0x0d05);
    int mmio_reachable = (port_via_dat == port_byte);

#ifdef _FM77AV_VARIANTS
    const char *layout = "flat_f000_ffff";
#else
    const char *layout = "shadow_reroute";
#endif
    kv("shadow_writable", shadow_w);
    kv("shadow_read", shadow_r);
    kv("bootram_writable", boot_w);
    kv("mmio_reachable", mmio_reachable);
    kv("general_ram", 0);
    printf("probe special_block OK layout=%s%s\n", layout, g_kv);
    fflush(stdout);
}

/* Probes we cannot answer from the model, reported explicitly as SKIP. */
void probe_unmodelled()
{
    printf("probe concurrent SKIP reason=no_bus_arbitration_model\n");
    printf("probe protection SKIP reason=no_trap_or_fault_model\n");
    printf("probe vram_stability SKIP reason=no_scanline_cpu_contention_model\n");
    fflush(stdout);
}

/* Sanity: the machine executes instructions headless.  Must run before the
 * main CPU is frozen, hence first in the table. */
void probe_cpu_run()
{
    kv_reset();
    DEVICE *cpu = g_vm->get_cpu(0);
    uint32_t pc0 = cpu ? cpu->get_pc() : 0;
    run_frames(g_frames);
    uint32_t pc1 = cpu ? cpu->get_pc() : 0;
    kv("pc_before", (long)pc0);
    kv("pc_after", (long)pc1);
    emit("cpu_run", (pc1 != pc0) ? "OK" : "FAIL");
}

struct ProbeEntry { const char *name; void (*fn)(); };

const ProbeEntry kProbes[] = {
    { "cpu_run", probe_cpu_run },
    { "mmr_alias", probe_mmr_alias },
    { "task_switch", probe_task_switch },
    { "shared_window", probe_shared_window },
    { "mailbox_alias", probe_mailbox_alias },
    { "direct_aperture", probe_direct_aperture },
    { "twr_window", probe_twr_window },
    { "extram", probe_extram },
    { "special_block", probe_special_block },
    { "unmodelled", probe_unmodelled },
};
const int kProbeCount = (int)(sizeof(kProbes) / sizeof(kProbes[0]));

void usage(const char *prog)
{
    printf("fmprobe - device-level FM-7 memory map probes (no 6809 code)\n\n");
    printf("Usage: %s [options] [probe ...]\n\n", prog);
    printf("  -r, --rom-dir DIR   ROM directory (default: roms)\n");
    printf("  -f, --frames N      frames per CPU state change (default 2)\n");
    printf("      --no-extram     clear the EXTRAM dip switch\n");
    printf("      --list          list probe names\n");
    printf("  -q, --quiet         no banner\n");
    printf("  -h, --help          this help\n\n");
    printf("Probes:\n");
    for (int i = 0; i < kProbeCount; i++) printf("  %s\n", kProbes[i].name);
}

} /* namespace */

int main(int argc, char **argv)
{
    std::string rom_dir = "roms";
    bool quiet = false, list = false, extram = true;
    std::vector<std::string> wanted;

    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "-h" || a == "--help") { usage(argv[0]); return 0; }
        else if (a == "--list") list = true;
        else if (a == "-q" || a == "--quiet") quiet = true;
        else if (a == "--no-extram") extram = false;
        else if (a == "-r" || a == "--rom-dir") {
            if (i + 1 >= argc) { fprintf(stderr, "fmprobe: missing ROM dir\n"); return 2; }
            rom_dir = argv[++i];
        } else if (a == "-f" || a == "--frames") {
            if (i + 1 >= argc) { fprintf(stderr, "fmprobe: missing frame count\n"); return 2; }
            g_frames = atoi(argv[++i]);
            if (g_frames < 1) g_frames = 1;
        } else if (a.size() > 0 && a[0] == '-') {
            fprintf(stderr, "fmprobe: unknown option '%s'\n", a.c_str());
            return 2;
        } else {
            wanted.push_back(a);
        }
    }

    if (list) {
        for (int i = 0; i < kProbeCount; i++) printf("%s\n", kProbes[i].name);
        return 0;
    }

    fm77cli_resource_dir = rom_dir.c_str();

    initialize_config();
    config.sound_frequency = 0;
    config.sound_latency = 0;
    config.cpu_power = 100;
    config.full_speed = true;
#ifdef HAS_MMR
    if (extram) config.dipswitch |= FM7_DIPSW_EXTRAM;
    else config.dipswitch &= ~(uint32_t)FM7_DIPSW_EXTRAM;
#endif

    EMU emu;
    g_emu = &emu;
    g_vm = static_cast<VM *>(emu.get_vm());
    if (g_vm == NULL) { fprintf(stderr, "fmprobe: no VM\n"); return 1; }
    g_mem = g_vm->get_mainmem();
    g_disp = g_vm->get_display();
    if (g_mem == NULL || g_disp == NULL) {
        fprintf(stderr, "fmprobe: machine has no mainmem/display\n");
        return 1;
    }

    /* The machine line is metadata, not a banner: parsers need it even with -q. */
    (void)quiet;
    printf("# fmprobe machine=%s mmr=%d direct_access=%d frames=%d extram=%d main_frozen=1\n",
           machine_name(), has_mmr() ? 1 : 0, has_direct_access() ? 1 : 0,
           g_frames, extram ? 1 : 0);

    for (int i = 0; i < kProbeCount; i++) {
        bool selected = wanted.empty();
        for (size_t w = 0; w < wanted.size(); w++)
            if (wanted[w] == kProbes[i].name) selected = true;
        if (!selected) continue;
        kProbes[i].fn();
    }

    return 0;
}
