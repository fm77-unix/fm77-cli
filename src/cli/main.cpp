/*
 * fm77-cli - Fujitsu FM-8 / FM-7 / FM-77 pure-CLI emulator frontend.
 *
 * Usage:
 *   fm77cli [options]
 *
 * Options:
 *   -r, --rom-dir DIR     directory containing FM ROM images (default ./roms)
 *   -d, --d88 FILE        insert D88 disk image into drive 0
 *   -b, --binary FILE     load binary file with vm->load_binary()
 *   -s, --script FILE     run a headless key-event script
 *   -f, --frames N        run N frames then exit (headless)
 *   -o, --snapshot FILE   write final framebuffer as a PPM image
 *   -t, --text            render the framebuffer as ANSI colour text
 *   -a, --ascii           render framebuffer as monochrome ASCII art
 *   -q, --quiet           suppress banner
 *   -h, --help            show help
 *
 * With no --script/--frames the emulator runs interactively: type on the
 * terminal to send keys to the emulated machine.  Press Ctrl-C to quit.
 */
#include "../emu.h"
#include "../vm/device.h"
#include "osd.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <unistd.h>


#if !defined(_WIN32)
#include <termios.h>
#include <sys/select.h>
#endif

/* Overridden from common.cpp: resource lookup root for ROM files. */
const char *fm77cli_resource_dir = NULL;

namespace {

struct Options {
    std::string rom_dir = "roms";
    std::vector<std::string> d88;
    std::string binary;
    std::string script;
    std::string snapshot;
    long frames = -1;
    bool text = false;
    bool ascii = false;
    bool quiet = false;
    bool sdl = false;
    bool cpu_state = false;
    bool self_test = false;
};

void print_help(const char* prog)
{
    printf("fm77-cli - Fujitsu FM-8/FM-7/FM-77 emulator (CLI only)\n\n");
    printf("Usage: %s [options]\n\n", prog);
    printf("  -r, --rom-dir DIR    ROM image directory (default: roms)\n");
    printf("  -d, --d88 FILE       insert D88 disk image (repeatable)\n");
    printf("  -b, --binary FILE    load binary file\n");
    printf("  -s, --script FILE    run key-event script\n");
    printf("  -f, --frames N       run N frames then exit\n");
    printf("  -o, --snapshot FILE  save framebuffer as PPM\n");
    printf("  -t, --text           ANSI colour text display\n");
    printf("  -a, --ascii          monochrome ASCII display\n");
#ifdef WITH_SDL_BACKEND
    printf("      --sdl            use optional SDL2 display backend\n");
#endif
    printf("      --cpu-state      print main CPU PC at end of run\n");
    printf("      --self-test      run 60 frames and verify CPU/framebuffer are live\n");
    printf("  -q, --quiet          no banner\n");
    printf("  -h, --help           this help\n\n");
    printf("Script commands:\n");
    printf("  wait N               wait N frames\n");
    printf("  key NAME             press+release a key (ENTER, ESC, F1, ...)\n");
    printf("  type \"text\"          type a literal string\n");
    printf("  snapshot FILE        save current framebuffer\n");
    printf("  quit                 stop the run\n");
}

int parse_args(int argc, char** argv, Options& o)
{
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { fprintf(stderr, "fm77cli: missing value for %s\n", a.c_str()); exit(2); }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") { print_help(argv[0]); exit(0); }
        else if (a == "-r" || a == "--rom-dir") o.rom_dir = next();
        else if (a == "-d" || a == "--d88") o.d88.push_back(next());
        else if (a == "-b" || a == "--binary") o.binary = next();
        else if (a == "-s" || a == "--script") o.script = next();
        else if (a == "-f" || a == "--frames") o.frames = atol(next().c_str());
        else if (a == "-o" || a == "--snapshot") o.snapshot = next();
        else if (a == "-t" || a == "--text") o.text = true;
        else if (a == "-a" || a == "--ascii") o.ascii = true;
        else if (a == "-q" || a == "--quiet") o.quiet = true;
        else if (a == "--sdl") o.sdl = true;
        else if (a == "--cpu-state") o.cpu_state = true;
        else if (a == "--self-test") { o.self_test = true; o.frames = 60; o.quiet = true; }
        else { fprintf(stderr, "fm77cli: unknown option '%s'\n", a.c_str()); return -1; }
    }
    return 0;
}

/* --------------------------------------------------------------- keyboard */
int vk_for_name(const std::string& name)
{
    struct Entry { const char* n; int vk; };
    static const Entry table[] = {
        {"ENTER", 0x0d}, {"RETURN", 0x0d}, {"ESC", 0x1b}, {"ESCAPE", 0x1b},
        {"TAB", 0x09}, {"SPACE", 0x20}, {"BACKSPACE", 0x08}, {"BS", 0x08},
        {"SHIFT", 0x10}, {"LSHIFT", 0xa0}, {"RSHIFT", 0xa1},
        {"CTRL", 0x11}, {"CONTROL", 0x11}, {"ALT", 0x12},
        {"CAPS", 0x14}, {"CAPITAL", 0x14}, {"KANA", 0x15}, {"KANJI", 0x19},
        {"UP", 0x26}, {"DOWN", 0x28}, {"LEFT", 0x25}, {"RIGHT", 0x27},
        {"HOME", 0x24}, {"END", 0x23}, {"INS", 0x2d}, {"DEL", 0x2e},
        {"PGUP", 0x21}, {"PGDN", 0x22},
        {"F1", 0x70}, {"F2", 0x71}, {"F3", 0x72}, {"F4", 0x73},
        {"F5", 0x74}, {"F6", 0x75}, {"F7", 0x76}, {"F8", 0x77},
        {"F9", 0x78}, {"F10", 0x79}, {"F11", 0x7a}, {"F12", 0x7b},
        {"BREAK", 0x13}, {"PAUSE", 0x13},
    };
    for (const auto& e : table) {
        if (name == e.n) return e.vk;
    }
    if (name.size() == 1) {
        char c = name[0];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
        if (c == ' ') return 0x20;
    }
    return -1;
}

int vk_for_char(unsigned char c)
{
    if (c == '\r' || c == '\n') return 0x0d;
    if (c == '\t') return 0x09;
    if (c == 0x08 || c == 0x7f) return 0x08;
    if (c == 0x1b) return 0x1b;
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ')) return c;
    /* Common BASIC punctuation: map by US keyboard layout. */
    switch (c) {
        case '!': return 0x31; case '"': return 0x32; case '#': return 0x33;
        case '$': return 0x34; case '%': return 0x35; case '&': return 0x37;
        case '\'': return 0x39; case '(': return 0x39; case ')': return 0x30;
        case '*': return 0x38; case '+': return 0xbb; case ',': return 0xbc;
        case '-': return 0xbd; case '.': return 0xbe; case '/': return 0xbf;
        case ':': return 0xba; case ';': return 0xba; case '<': return 0xbc;
        case '=': return 0xbb; case '>': return 0xbe; case '?': return 0xbf;
        case '@': return 0x32; case '[': return 0xdb; case '\\': return 0xdc;
        case ']': return 0xdd; case '^': return 0x36; case '_': return 0xbd;
        default: return 0;
    }
}

void tap_key(EMU& emu, int vk, long hold_frames = 1)
{
    emu.key_down(vk, false, false);
    for (long i = 0; i < hold_frames; i++) emu.run();
    emu.key_up(vk, false);
    emu.run();
}

/* ------------------------------------------------------------ framebuffer */
#ifdef WITH_SDL_BACKEND
static fm77cli::DisplayBackend* g_sdl_backend = NULL;
static bool sdl_present(OSD* osd)
{
    if (g_sdl_backend == NULL) return true;
    g_sdl_backend->poll_events();
    const std::vector<scrntype_t>& px = osd->get_screen_pixels();
    g_sdl_backend->present(px.empty() ? NULL : px.data(),
                           osd->get_screen_width(), osd->get_screen_height());
    return !g_sdl_backend->should_close();
}
#else
static bool sdl_present(OSD*) { return true; }
#endif

static inline void unpack_rgb(scrntype_t p, int& r, int& g, int& b)
{
    r = ((p >> 10) & 0x1f) << 3;
    g = ((p >> 5) & 0x1f) << 3;
    b = (p & 0x1f) << 3;
}

void write_ppm(const char* path, OSD* osd)
{
    int w = osd->get_screen_width();
    int h = osd->get_screen_height();
    const std::vector<scrntype_t>& px = osd->get_screen_pixels();
    if (w <= 0 || h <= 0 || px.empty()) {
        fprintf(stderr, "fm77cli: no framebuffer to snapshot\n");
        return;
    }
    FILE* fp = fopen(path, "wb");
    if (!fp) { perror(path); return; }
    fprintf(fp, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int r, g, b;
            unpack_rgb(px[(size_t)y * w + x], r, g, b);
            unsigned char c[3] = {(unsigned char)r, (unsigned char)g, (unsigned char)b};
            fwrite(c, 1, 3, fp);
        }
    }
    fclose(fp);
    fprintf(stderr, "fm77cli: snapshot written to %s (%dx%d)\n", path, w, h);
}

void render_text(OSD* osd, bool ascii_mode)
{
    int w = osd->get_screen_width();
    int h = osd->get_screen_height();
    const std::vector<scrntype_t>& px = osd->get_screen_pixels();
    if (w <= 0 || h <= 0 || px.empty()) return;

    const int cell = 8;
    int cols = w / cell;
    int rows = h / cell;
    if (cols < 1 || rows < 1) return;

    printf("\x1b[H");
    for (int cy = 0; cy < rows; cy++) {
        for (int cx = 0; cx < cols; cx++) {
            long sr = 0, sg = 0, sb = 0, n = 0;
            for (int yy = 0; yy < cell; yy++) {
                for (int xx = 0; xx < cell; xx++) {
                    int r, g, b;
                    unpack_rgb(px[(size_t)(cy * cell + yy) * w + (cx * cell + xx)], r, g, b);
                    sr += r; sg += g; sb += b; n++;
                }
            }
            int r = (int)(sr / n), g = (int)(sg / n), b = (int)(sb / n);
            if (ascii_mode) {
                int lum = (r * 299 + g * 587 + b * 114) / 1000;
                static const char ramp[] = " .:-=+*#%@";
                putchar(ramp[std::min(9, lum * 10 / 256)]);
            } else {
                printf("\x1b[48;2;%d;%d;dm ", r, g, b);
            }
        }
        if (!ascii_mode) printf("\x1b[0m");
        putchar('\n');
    }
    fflush(stdout);
}

/* ---------------------------------------------------------------- scripts */
bool run_script(EMU& emu, OSD* osd, const std::string& path, const Options& o)
{
    std::ifstream in(path);
    if (!in) { fprintf(stderr, "fm77cli: cannot open script '%s'\n", path.c_str()); return false; }
    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        lineno++;
        size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        std::istringstream ss(line);
        std::string cmd;
        if (!(ss >> cmd)) continue;
        if (cmd == "wait") {
            long n = 0; ss >> n;
            if (n < 0) n = 0;
            for (long i = 0; i < n; i++) {
                emu.run();
                if (o.text || o.ascii) render_text(osd, o.ascii);
                if (!sdl_present(osd)) return true;
            }
        } else if (cmd == "key") {
            std::string name; ss >> name;
            int vk = vk_for_name(name);
            if (vk < 0) fprintf(stderr, "fm77cli: script line %d: unknown key '%s'\n", lineno, name.c_str());
            else tap_key(emu, vk);
        } else if (cmd == "type") {
            std::string text; std::getline(ss, text);
            if (!text.empty() && text[0] == ' ') text.erase(0, 1);
            if (!text.empty() && text[0] == '"') text.erase(0, 1);
            if (!text.empty() && text.back() == '"') text.pop_back();
            for (unsigned char ch : text) {
                int vk = vk_for_char(ch);
                if (vk) tap_key(emu, vk);
            }
        } else if (cmd == "snapshot") {
            std::string file; ss >> file;
            if (!file.empty()) write_ppm(file.c_str(), osd);
        } else if (cmd == "quit") {
            return true;
        } else {
            fprintf(stderr, "fm77cli: script line %d: unknown command '%s'\n", lineno, cmd.c_str());
        }
    }
    return true;
}

/* ------------------------------------------------------------ interactive */
bool stdin_has_data()
{
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(0, &fds);
    struct timeval tv = {0, 0};
    return select(1, &fds, NULL, NULL, &tv) > 0;
}

#if !defined(_WIN32)
struct TermRaw {
    struct termios old;
    bool active = false;
    void enable() {
        if (tcgetattr(0, &old) == 0) {
            struct termios t = old;
            t.c_lflag &= ~(ICANON | ECHO);
            t.c_cc[VMIN] = 0;
            t.c_cc[VTIME] = 0;
            tcsetattr(0, TCSANOW, &t);
            active = true;
        }
    }
    void disable() { if (active) tcsetattr(0, TCSANOW, &old); }
    ~TermRaw() { disable(); }
};
#endif

void run_interactive(EMU& emu, OSD* osd, const Options& o)
{
#if !defined(_WIN32)
    TermRaw term;
    term.enable();
#endif
    printf("\x1b[2J\x1b[H");
    printf("fm77-cli interactive mode. Type to send keys; Ctrl-C to quit.\r\n");
    long frame = 0;
    for (;;) {
        emu.run();
        frame++;
        if (!sdl_present(osd)) break;
        if (o.text || o.ascii) render_text(osd, o.ascii);
        if (stdin_has_data()) {
            unsigned char c = 0;
            if (read(0, &c, 1) == 1) {
                if (c == 0x03) break; /* Ctrl-C */
                if (c == 0x1b) {
                    /* Consume a possible escape sequence (arrow keys). */
                    struct timeval tv = {0, 10000};
                    fd_set fds; FD_ZERO(&fds); FD_SET(0, &fds);
                    if (select(1, &fds, NULL, NULL, &tv) > 0) {
                        unsigned char seq[2] = {0, 0};
                        read(0, &seq[0], 1);
                        read(0, &seq[1], 1);
                        int vk = 0;
                        if (seq[0] == '[') {
                            if (seq[1] == 'A') vk = 0x26;
                            else if (seq[1] == 'B') vk = 0x28;
                            else if (seq[1] == 'C') vk = 0x27;
                            else if (seq[1] == 'D') vk = 0x25;
                        }
                        if (vk) tap_key(emu, vk);
                    } else {
                        tap_key(emu, 0x1b);
                    }
                } else {
                    int vk = vk_for_char(c);
                    if (vk) tap_key(emu, vk);
                }
            }
        }
        usleep(16000);
    }
    printf("\x1b[0m\x1b[2J\x1b[H");
}

} /* namespace */

int main(int argc, char** argv)
{
    Options o;
    if (parse_args(argc, argv, o) != 0) return 2;

    fm77cli_resource_dir = o.rom_dir.c_str();

    initialize_config();
    config.sound_frequency = 0;  /* 4000 Hz: sound disabled in CLI */
    config.sound_latency = 0;
    config.cpu_power = 100;
    config.full_speed = true;

    EMU emu;
    OSD* osd = emu.get_osd();
    VM_TEMPLATE* vm = emu.get_vm();

    if (!o.quiet) {
        printf("fm77-cli: machine=%s rom-dir=%s frames=%ld\n",
#ifdef _FM8
            "FM-8",
#elif defined(_FM7)
            "FM-7",
#elif defined(_FMNEW7)
            "FM-NEW7",
#elif defined(_FM77)
            "FM-77",
#elif defined(_FM77L4)
            "FM-77L4",
#elif defined(_FM77AV)
            "FM77AV",
#elif defined(_FM77AV40)
            "FM77AV40",
#else
            "unknown",
#endif
            o.rom_dir.c_str(), o.frames);
    }

    for (size_t i = 0; i < o.d88.size(); i++) {
        vm->open_floppy_disk((int)i, o.d88[i].c_str(), 0);
    }
    if (!o.binary.empty()) {
        vm->load_binary(0, o.binary.c_str());
    }

#ifdef WITH_SDL_BACKEND
    fm77cli::DisplayBackend* backend = NULL;
    if (o.sdl) {
        backend = fm77cli::create_sdl_backend();
        if (backend && !backend->init(640, 400)) { delete backend; backend = NULL; }
        g_sdl_backend = backend;
    }
#endif

    uint32_t pc_before = vm->get_cpu(0) ? vm->get_cpu(0)->get_pc() : 0;

    if (!o.script.empty()) {
        run_script(emu, osd, o.script, o);
    } else if (o.frames >= 0) {
        for (long i = 0; i < o.frames; i++) {
            emu.run();
            if (!sdl_present(osd)) break;
            if (o.text || o.ascii) render_text(osd, o.ascii);
        }
    } else {
        run_interactive(emu, osd, o);
    }

    if (!o.snapshot.empty()) write_ppm(o.snapshot.c_str(), osd);

    if (o.self_test) {
        uint32_t pc_after = vm->get_cpu(0) ? vm->get_cpu(0)->get_pc() : 0;
        bool cpu_ok = (pc_after != pc_before);
        bool fb_ok = (osd->get_screen_width() > 0 && osd->get_screen_height() > 0 &&
                      !osd->get_screen_pixels().empty());
        printf("[self-test] CPU advanced: %s ($%04X -> $%04X)\n",
               cpu_ok ? "PASS" : "FAIL", pc_before, pc_after);
        printf("[self-test] framebuffer allocated: %s (%dx%d)\n",
               fb_ok ? "PASS" : "FAIL", osd->get_screen_width(), osd->get_screen_height());
        printf("[self-test] %s\n", (cpu_ok && fb_ok) ? "PASS" : "FAIL");
        return (cpu_ok && fb_ok) ? 0 : 1;
    }

    if (o.cpu_state) {
        DEVICE* cpu0 = vm->get_cpu(0);
        DEVICE* cpu1 = vm->get_cpu(1);
        printf("[cpu] main PC=$%04X next=$%04X",
               cpu0 ? cpu0->get_pc() : 0, cpu0 ? cpu0->get_next_pc() : 0);
        if (cpu1) printf("  sub PC=$%04X", cpu1->get_pc());
        printf("\n");
    }

#ifdef WITH_SDL_BACKEND
    if (backend) { backend->close(); delete backend; }
#endif

    if (!o.quiet) fprintf(stderr, "fm77cli: done (%d frames rendered)\n", osd->get_frame_counter());
    return 0;
}
