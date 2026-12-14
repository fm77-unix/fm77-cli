/*
 * fm77-cli - CLI OSD implementation.
 *
 * No Windows / DirectX / SDL / X11 dependencies.  Sound is discarded;
 * video frames are accumulated in a plain pixel buffer that the terminal
 * renderer (or an optional SDL backend) can read.
 */
#include "osd.h"
#include "../vm/vm.h"

#include <chrono>
#include <thread>
#include <cstring>
#include <cmath>

/* Global OSD alias expected by a few VM sources on the non-MSVC path. */
OSD* osd = NULL;

/* Windows virtual key codes used by the original VM keyboard layer. */
#ifndef VK_SHIFT
#define VK_SHIFT   0x10
#define VK_CONTROL 0x11
#define VK_MENU    0x12
#define VK_LSHIFT  0xA0
#define VK_RSHIFT  0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU   0xA4
#define VK_RMENU   0xA5
#define VK_CAPITAL 0x14
#define VK_KANA    0x15
#define VK_KANJI   0x19
#define VK_PAUSE   0x13
#endif
#ifndef KEY_KEEP_FRAMES
#define KEY_KEEP_FRAMES 0x01
#endif

OSD::OSD()
    : lock_count(0), vm(NULL), host_cpus(1), glv(NULL),
      main_window_handle(NULL), instance_handle(NULL),
      now_auto_key(false), now_record_video(false), now_record_sound(false),
      screen_skip_line(false),
      frame_counter(0),
      vm_screen_width(0), vm_screen_height(0),
      vm_window_width(0), vm_window_height(0),
      vm_window_width_aspect(1), vm_window_height_aspect(1)
{
    memset(key_status, 0, sizeof(key_status));
    memset(joy_status, 0, sizeof(joy_status));
    memset(mouse_status, 0, sizeof(mouse_status));
}

OSD::~OSD()
{
}

void OSD::initialize(int rate, int samples)
{
    (void)rate;
    (void)samples;
    memset(key_status, 0, sizeof(key_status));
}

void OSD::release()
{
    screen_buffer.clear();
    screen_buffer.shrink_to_fit();
}

void OSD::power_off()
{
}

void OSD::suspend()
{
}

void OSD::restore()
{
}

void OSD::lock_vm()
{
    vm_mutex.lock();
    lock_count++;
}

void OSD::unlock_vm()
{
    if (lock_count > 0) lock_count--;
    vm_mutex.unlock();
}

void OSD::force_unlock_vm()
{
    lock_count = 0;
    vm_mutex.unlock();
}

void OSD::sleep(uint32_t ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/* ---------------------------------------------------------------- console */
void OSD::open_console(const _TCHAR* title)
{
    if (title && title[0]) {
        fprintf(stderr, "[fm77-cli] console: %s\n", title);
    }
}

void OSD::close_console()
{
}

void OSD::set_console_text_attribute(unsigned short attr)
{
    (void)attr;
}

void OSD::write_console(const _TCHAR* buffer, unsigned int length)
{
    if (buffer == NULL) return;
    fwrite(buffer, 1, length, stdout);
    fflush(stdout);
}

int OSD::read_console_input(_TCHAR* buffer, unsigned int length)
{
    if (buffer == NULL || length == 0) return 0;
    if (fgets(buffer, (int)length, stdin) == NULL) return 0;
    return (int)strlen(buffer);
}

bool OSD::is_console_key_pressed(int vk)
{
    (void)vk;
    return false;
}

/* ------------------------------------------------------------------ input */
void OSD::update_input()
{
    /* CLI input is pushed by main.cpp through key_down/key_up. */
}

void OSD::key_down_native(int code, bool repeat)
{
    if (code < 0 || code >= 256) return;
    if (key_status[code] == 0) repeat = false;
    key_status[code] = 0x80;

    key_status[VK_SHIFT]   = key_status[VK_LSHIFT]   | key_status[VK_RSHIFT];
    key_status[VK_CONTROL] = key_status[VK_LCONTROL] | key_status[VK_RCONTROL];
    key_status[VK_MENU]    = key_status[VK_LMENU]    | key_status[VK_RMENU];

    if (vm != NULL) {
        if (code == VK_LSHIFT || code == VK_RSHIFT) {
            vm->key_down(VK_SHIFT, repeat);
        }
        vm->key_down(code, repeat);
    }
}

void OSD::key_up_native(int code)
{
    if (code < 0 || code >= 256) return;
    if (key_status[code] == 0) return;
    key_status[code] = 0;

    if (vm != NULL) vm->key_up(code);

    key_status[VK_SHIFT]   = key_status[VK_LSHIFT]   | key_status[VK_RSHIFT];
    key_status[VK_CONTROL] = key_status[VK_LCONTROL] | key_status[VK_RCONTROL];
    key_status[VK_MENU]    = key_status[VK_LMENU]    | key_status[VK_RMENU];

    if (code == VK_LSHIFT || code == VK_RSHIFT) {
        if (vm != NULL) vm->key_up(VK_SHIFT);
    }
}

void OSD::key_down(int code, bool extended, bool repeat)
{
    (void)extended;
    key_down_native(code, repeat);
}

void OSD::key_up(int code, bool extended)
{
    (void)extended;
    key_up_native(code);
}

/* ----------------------------------------------------------------- screen */
double OSD::get_window_mode_power(int mode)
{
    (void)mode;
    return 1.0;
}

int OSD::get_window_mode_width(int mode)
{
    (void)mode;
    return vm_window_width;
}

int OSD::get_window_mode_height(int mode)
{
    (void)mode;
    return vm_window_height;
}

void OSD::set_host_window_size(int w, int h, bool window_mode)
{
    (void)w;
    (void)h;
    (void)window_mode;
}

void OSD::set_vm_screen_size(int sw, int sh, int ww, int wh, int wa, int ha)
{
    if (sw <= 0 || sh <= 0) return;
    if (sw != vm_screen_width || sh != vm_screen_height) {
        vm_screen_width = sw;
        vm_screen_height = sh;
        screen_buffer.assign((size_t)sw * sh, 0);
    }
    vm_window_width = ww;
    vm_window_height = wh;
    vm_window_width_aspect = wa;
    vm_window_height_aspect = ha;
}

scrntype_t* OSD::get_vm_screen_buffer(int y)
{
    if (y < 0 || y >= vm_screen_height) return NULL;
    return &screen_buffer[(size_t)y * vm_screen_width];
}

int OSD::draw_screen()
{
    frame_counter.fetch_add(1);
    return 0;
}

/* ------------------------------------------------- printer bitmap helpers */
void OSD::create_bitmap(bitmap_t *bitmap, int width, int height)
{
    if (bitmap == NULL) return;
    bitmap->width = width;
    bitmap->height = height;
    bitmap->pixels.assign((size_t)width * height, 0);
}

void OSD::release_bitmap(bitmap_t *bitmap)
{
    if (bitmap == NULL) return;
    bitmap->pixels.clear();
    bitmap->width = bitmap->height = 0;
}

void OSD::create_font(font_t *font, const _TCHAR *family, int width, int height, int rotate, bool bold, bool italic)
{
    if (font == NULL) return;
    font->width = width;
    font->height = height;
    font->rotate = rotate;
    font->bold = bold;
    font->italic = italic;
    if (family) snprintf(font->family, sizeof(font->family), "%s", family);
}

void OSD::release_font(font_t *font)
{
    if (font) font->width = font->height = 0;
}

void OSD::create_pen(pen_t *pen, int width, uint8_t r, uint8_t g, uint8_t b)
{
    if (pen == NULL) return;
    pen->width = width;
    pen->r = r; pen->g = g; pen->b = b;
}

void OSD::release_pen(pen_t *pen)
{
    if (pen) pen->width = 0;
}

static inline scrntype_t pack_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    /* scrntype_t is RGB555 on this codebase's generic path. */
    return (scrntype_t)(((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
}

void OSD::clear_bitmap(bitmap_t *bitmap, uint8_t r, uint8_t g, uint8_t b)
{
    if (bitmap == NULL) return;
    scrntype_t c = pack_rgb(r, g, b);
    for (size_t i = 0; i < bitmap->pixels.size(); i++) bitmap->pixels[i] = c;
}

int OSD::get_text_width(bitmap_t *bitmap, font_t *font, const char *text)
{
    (void)bitmap;
    if (font == NULL || text == NULL) return 0;
    return (int)strlen(text) * (font->width > 0 ? font->width : 8);
}

void OSD::draw_text_to_bitmap(bitmap_t *bitmap, font_t *font, int x, int y, const char *text, uint8_t r, uint8_t g, uint8_t b)
{
    (void)bitmap; (void)font; (void)x; (void)y; (void)text; (void)r; (void)g; (void)b;
    /* Text rendering is intentionally a no-op in the headless backend. */
}

void OSD::draw_line_to_bitmap(bitmap_t *bitmap, pen_t *pen, int sx, int sy, int ex, int ey)
{
    if (bitmap == NULL || pen == NULL) return;
    int steps = abs(ex - sx);
    int ysteps = abs(ey - sy);
    if (ysteps > steps) steps = ysteps;
    if (steps == 0) { draw_point_to_bitmap(bitmap, sx, sy, pen->r, pen->g, pen->b); return; }
    for (int i = 0; i <= steps; i++) {
        int x = sx + (int)((ex - sx) * (double)i / steps);
        int y = sy + (int)((ey - sy) * (double)i / steps);
        draw_point_to_bitmap(bitmap, x, y, pen->r, pen->g, pen->b);
    }
}

void OSD::draw_rectangle_to_bitmap(bitmap_t *bitmap, int x, int y, int width, int height, uint8_t r, uint8_t g, uint8_t b)
{
    if (bitmap == NULL) return;
    for (int yy = y; yy < y + height; yy++) {
        for (int xx = x; xx < x + width; xx++) {
            draw_point_to_bitmap(bitmap, xx, yy, r, g, b);
        }
    }
}

void OSD::draw_point_to_bitmap(bitmap_t *bitmap, int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
    if (bitmap == NULL || x < 0 || y < 0 || x >= bitmap->width || y >= bitmap->height) return;
    bitmap->pixels[(size_t)y * bitmap->width + x] = pack_rgb(r, g, b);
}

void OSD::stretch_bitmap(bitmap_t *dest, int dx, int dy, int dw, int dh,
                         bitmap_t *src, int sx, int sy, int sw, int sh)
{
    (void)dest; (void)dx; (void)dy; (void)dw; (void)dh;
    (void)src; (void)sx; (void)sy; (void)sw; (void)sh;
}

void OSD::write_bitmap_to_file(bitmap_t *bitmap, const _TCHAR *file_path)
{
    /* Optional: raw PPM dump of a printer bitmap. */
    if (bitmap == NULL || file_path == NULL) return;
    FILE* fp = fopen(file_path, "wb");
    if (fp == NULL) return;
    fprintf(fp, "P6\n%d %d\n255\n", bitmap->width, bitmap->height);
    for (size_t i = 0; i < bitmap->pixels.size(); i++) {
        scrntype_t p = bitmap->pixels[i];
        uint8_t c[3] = {
            (uint8_t)(((p >> 10) & 0x1f) << 3),
            (uint8_t)(((p >> 5) & 0x1f) << 3),
            (uint8_t)((p & 0x1f) << 3)
        };
        fwrite(c, 1, 3, fp);
    }
    fclose(fp);
}
