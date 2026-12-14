/*
 * fm77-cli - Fujitsu FM-8 / FM-7 / FM-77 headless emulator
 *
 * [ cli/osd.h ]  Platform abstraction layer for terminal / headless hosts.
 *
 * This file replaces src/win32/osd.h.  It deliberately has no dependency on
 * Windows, DirectX, SDL or X11.  The emulator core (VM_TEMPLATE / EMU) only
 * needs a small subset of the original OSD interface; everything else is
 * present as a documented no-op so the unmodified VM sources still compile.
 *
 * Based on the "Skelton for retropc emulator" by Takeda.Toshiya (GPLv2).
 */
#ifndef FM77CLI_CLI_OSD_H
#define FM77CLI_CLI_OSD_H

#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <mutex>
#include <atomic>

#include "../common.h"

class VM_TEMPLATE;
class FIFO;
class FILEIO;
class OSD;

/* Some non-MSVC VM sources refer to a global OSD pointer. */
extern OSD* osd;

/* Console text attributes used by the debugger console. */
#ifndef OSD_CONSOLE_BLUE
#define OSD_CONSOLE_BLUE       1
#define OSD_CONSOLE_GREEN      2
#define OSD_CONSOLE_RED        4
#define OSD_CONSOLE_INTENSITY  8
#endif

/* The original VM keyboard layer uses Win32 virtual-key constants even on
 * non-Windows hosts.  Define the subset it references here. */
#ifndef VK_SHIFT
#define VK_SHIFT    0x10
#define VK_CONTROL  0x11
#define VK_MENU     0x12
#define VK_LSHIFT   0xA0
#define VK_RSHIFT   0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU    0xA4
#define VK_RMENU    0xA5
#define VK_CAPITAL  0x14
#define VK_KANA     0x15
#define VK_KANJI    0x19
#define VK_PAUSE    0x13
#define VK_ESCAPE   0x1B
#endif
#ifndef KEY_KEEP_FRAMES
#define KEY_KEEP_FRAMES 0x01
#endif

/* -------------------------------------------------------------------------
 * Neutral replacements for the Win32 GDI helper types.
 * The printer device uses these; in CLI mode they are simple pixel buffers.
 * ------------------------------------------------------------------------- */
typedef struct bitmap_s {
    int width, height;
    std::vector<scrntype_t> pixels;

    bitmap_s() : width(0), height(0) {}
    inline bool initialized() const { return !pixels.empty(); }
    inline scrntype_t* get_buffer(int y)
    {
        if (y < 0 || y >= height) return NULL;
        return &pixels[(size_t)y * width];
    }
} bitmap_t;

typedef struct font_s {
    int width, height, rotate;
    bool bold, italic;
    char family[64];
    font_s() : width(0), height(0), rotate(0), bold(false), italic(false) { family[0] = 0; }
    inline bool initialized() const { return width > 0 && height > 0; }
} font_t;

typedef struct pen_s {
    int width;
    uint8_t r, g, b;
    pen_s() : width(1), r(0), g(0), b(0) {}
    inline bool initialized() const { return true; }
} pen_t;

/* -------------------------------------------------------------------------
 * OSD - the interface EMU expects.
 * ------------------------------------------------------------------------- */
class OSD
{
private:
    int lock_count;
    std::mutex vm_mutex;

    uint8_t key_status[256];
    uint8_t joy_status[4 * 32];
    int32_t mouse_status[3];

    std::vector<scrntype_t> screen_buffer;
    std::atomic<int> frame_counter;

public:
    OSD();
    ~OSD();

    /* EMU / CLI-facing state --------------------------------------------- */
    VM_TEMPLATE* vm;
    int host_cpus;
    void* glv;
    void* main_window_handle;
    void* instance_handle;
    bool now_auto_key;
    bool now_record_video;
    bool now_record_sound;
    bool screen_skip_line;

    /* common -------------------------------------------------------------- */
    void initialize(int rate, int samples);
    void release();
    void power_off();
    void suspend();
    void restore();
    void lock_vm();
    void unlock_vm();
    bool is_vm_locked() { return (lock_count != 0); }
    void force_unlock_vm();
    void sleep(uint32_t ms);

    /* Qt-era capability query still used by mc6809.cpp. */
    bool check_feature(const _TCHAR* feature)
    {
        if (feature == NULL) return false;
#ifdef USE_DEBUGGER
        if (!strcmp(feature, "USE_DEBUGGER")) return true;
#endif
        return false;
    }

    /* console - redirected to stdout/stderr ------------------------------- */
    void open_console(const _TCHAR* title);
    void close_console();
    unsigned int get_console_code_page() { return 65001; }
    bool is_console_active() { return true; }
    void set_console_text_attribute(unsigned short attr);
    void write_console(const _TCHAR* buffer, unsigned int length);
    int read_console_input(_TCHAR* buffer, unsigned int length);
    bool is_console_key_pressed(int vk);
    void close_debugger_console() {}

    /* input --------------------------------------------------------------- */
    void update_input();
    void key_down(int code, bool extended, bool repeat);
    void key_up(int code, bool extended);
    void key_down_native(int code, bool repeat);
    void key_up_native(int code);
    void key_lost_focus() {}
    uint8_t* get_key_buffer() { return key_status; }
#ifdef USE_JOYSTICK
    uint32_t* get_joy_buffer() { return (uint32_t*)joy_status; }
#endif
#ifdef USE_MOUSE
    void enable_mouse() {}
    void disable_mouse() {}
    void toggle_mouse() {}
    bool is_mouse_enabled() { return false; }
    int32_t* get_mouse_buffer() { return mouse_status; }
#endif

    /* screen -------------------------------------------------------------- */
    double get_window_mode_power(int mode);
    int get_window_mode_width(int mode);
    int get_window_mode_height(int mode);
    void set_host_window_size(int w, int h, bool window_mode);
    void set_vm_screen_size(int sw, int sh, int ww, int wh, int wa, int ha);
    void set_vm_screen_lines(int lines) {}
    int get_vm_window_width() { return vm_window_width; }
    int get_vm_window_height() { return vm_window_height; }
    int get_vm_window_width_aspect() { return vm_window_width_aspect; }
    int get_vm_window_height_aspect() { return vm_window_height_aspect; }
    scrntype_t* get_vm_screen_buffer(int y);
    int draw_screen();
    void capture_screen() {}
    bool start_record_video(int fps) { return false; }
    void stop_record_video() {}
    void restart_record_video() {}
    void add_extra_frames(int extra_frames) { (void)extra_frames; }
    void invalidate_screen() {}
    void reload_bitmap() {}
    int get_frame_counter() const { return frame_counter.load(); }
    int get_screen_width() const { return vm_screen_width; }
    int get_screen_height() const { return vm_screen_height; }
    const std::vector<scrntype_t>& get_screen_pixels() const { return screen_buffer; }

    /* sound - intentionally silent ---------------------------------------- */
    void update_sound(int* extra_frames) { if (extra_frames) *extra_frames = 0; }
    void mute_sound() {}
    void stop_sound() {}
    void start_record_sound() {}
    void stop_record_sound() {}
    void restart_record_sound() {}

    /* debugger (no-op: CLI has no debugger UI) ---------------------------- */
#ifdef USE_DEBUGGER
    void start_waiting_in_debugger() {}
    void finish_waiting_in_debugger() {}
    void process_waiting_in_debugger() {}
#endif

    /* printer bitmap helpers - minimal software implementation ------------ */
    void create_bitmap(bitmap_t *bitmap, int width, int height);
    void release_bitmap(bitmap_t *bitmap);
    void create_font(font_t *font, const _TCHAR *family, int width, int height, int rotate, bool bold, bool italic);
    void release_font(font_t *font);
    void create_pen(pen_t *pen, int width, uint8_t r, uint8_t g, uint8_t b);
    void release_pen(pen_t *pen);
    void clear_bitmap(bitmap_t *bitmap, uint8_t r, uint8_t g, uint8_t b);
    int get_text_width(bitmap_t *bitmap, font_t *font, const char *text);
    void draw_text_to_bitmap(bitmap_t *bitmap, font_t *font, int x, int y, const char *text, uint8_t r, uint8_t g, uint8_t b);
    void draw_line_to_bitmap(bitmap_t *bitmap, pen_t *pen, int sx, int sy, int ex, int ey);
    void draw_rectangle_to_bitmap(bitmap_t *bitmap, int x, int y, int width, int height, uint8_t r, uint8_t g, uint8_t b);
    void draw_point_to_bitmap(bitmap_t *bitmap, int x, int y, uint8_t r, uint8_t g, uint8_t b);
    void stretch_bitmap(bitmap_t *dest, int dx, int dy, int dw, int dh,
                        bitmap_t *src, int sx, int sy, int sw, int sh);
    void write_bitmap_to_file(bitmap_t *bitmap, const _TCHAR *file_path);

private:
    int vm_screen_width, vm_screen_height;
    int vm_window_width, vm_window_height;
    int vm_window_width_aspect, vm_window_height_aspect;
};

/* SDL/X backend hook: only compiled when WITH_SDL is enabled.
 * The pure-CLI build never sees these symbols. */
#ifdef WITH_SDL_BACKEND
namespace fm77cli {
    class DisplayBackend {
    public:
        virtual ~DisplayBackend() {}
        virtual bool init(int width, int height) = 0;
        virtual void present(const scrntype_t* pixels, int width, int height) = 0;
        virtual void poll_events() = 0;
        virtual bool should_close() const { return false; }
        virtual void close() = 0;
    };
    DisplayBackend* create_sdl_backend();
}
#endif

#endif /* FM77CLI_CLI_OSD_H */
