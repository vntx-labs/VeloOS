#include <stddef.h>
#include <stdint.h>
#include "gfx.h"
#include "font.h"
#include "klib.h"
#include "mouse.h"
#include "keyboard.h"
#include "sched.h"
#include <velo/tty.h>
#include "pmm_vmm.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

extern const char g_wallpaper_start[] __attribute__((weak));
extern const char g_wallpaper_end[] __attribute__((weak));

int g_intro_active = 0;

/* ---------------------------------------------------------------------------
 * Globaler Zustand
 * --------------------------------------------------------------------------- */
static UINT32 *g_fb = NULL;
static int g_width = 1920;
static int g_height = 1080;
static int g_stride = 1920;
static int g_fb_stride = 1920;

static UINT32 *g_master_buf = NULL;
static UINT32 *g_wallpaper_scaled = NULL;
static UINTN   g_fb_buf_pages = 0;
static int g_wallpaper_cached = 0;

static UINT32 *g_surfaces[MAX_GFX_SURFACES];
static UINTN   g_surface_pages[MAX_GFX_SURFACES];
static GfxSurface g_surface_pool[MAX_GFX_SURFACES];
static int g_surf_used[MAX_GFX_SURFACES];
static int g_surf_ever[MAX_GFX_SURFACES];
static int g_view_w[MAX_GFX_SURFACES];
static int g_view_h[MAX_GFX_SURFACES];
static int g_rest_x[MAX_GFX_SURFACES], g_rest_y[MAX_GFX_SURFACES];
static int g_rest_w[MAX_GFX_SURFACES], g_rest_h[MAX_GFX_SURFACES];

static int g_z_order[MAX_GFX_SURFACES];
static int g_z_count = 0;
int g_active_win = -1;
static int g_active_tty = VELO_DESKTOP_TTY;
static int g_desktop_ready = 0;

static int g_drag_win = -1;
static int g_drag_ox = 0, g_drag_oy = 0;
static int g_start_open = 0;

static int g_mouse_x = 0, g_mouse_y = 0, g_prev_left = 0;
static int g_cursor_app = GFX_CURSOR_ARROW;
static int g_cursor_auto_hand = 0;
static int g_cursor_over_client = 0;
static void (*g_close_hook)(GfxSurface *s) = NULL;
extern int kernel_tty_is_authenticated(int tty_id);

static struct { char label[32]; void (*cb)(void); } g_menu[MENU_MAX];
static int g_menu_n = 0;
static void menu_launch_explorer(void);
static void menu_launch_browser(void);
static void menu_launch_shell(void);
static void menu_launch_setup(void);
static const char *g_dock_labels[DOCK_APP_COUNT] = {
    "Dateien", "Browser", "Terminal", "Setup"
};
static void (*g_dock_callbacks[DOCK_APP_COUNT])(void) = {
    menu_launch_explorer, menu_launch_browser, menu_launch_shell, menu_launch_setup
};

static void menu_launch_explorer(void) {
    if (!kernel_tty_is_authenticated(g_active_tty)) return;
    task_spawn_app_on_tty("/bin/EXPLORER.BIN", g_active_tty);
}

static void menu_launch_browser(void) {
    if (!kernel_tty_is_authenticated(g_active_tty)) return;
    task_spawn_app_on_tty("/bin/BROWSER.BIN", g_active_tty);
}

static void menu_launch_shell(void) {
    if (!kernel_tty_is_authenticated(g_active_tty)) return;
    task_spawn_app_on_tty("/bin/SH.BIN", g_active_tty);
}

static void menu_launch_setup(void) {
    if (!kernel_tty_is_authenticated(g_active_tty)) return;
    task_spawn_app_on_tty("/bin/SETUP.BIN", g_active_tty);
}

/* ---------------------------------------------------------------------------
 * Hilfsfunktionen
 * --------------------------------------------------------------------------- */
static inline UINT64 rdtsc(void) {
    UINT32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((UINT64)hi << 32) | lo;
}

static inline void gfx_outb(UINT16 port, UINT8 v) {
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
static inline UINT8 gfx_inb(UINT16 port) {
    UINT8 v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static UINT64 g_tsc_hz = 0;

static UINT64 calibrate_tsc(void) {
#ifdef GFX_HOST_TEST
    return 2000000000ULL;
#else
    const UINT16 count = 11932;
    UINT8 g = gfx_inb(0x61);
    gfx_outb(0x61, (UINT8)((g & 0xFC) | 0x01));
    gfx_outb(0x43, 0xB0);
    gfx_outb(0x42, (UINT8)(count & 0xFF));
    gfx_outb(0x42, (UINT8)(count >> 8));
    UINT8 g2 = (UINT8)(gfx_inb(0x61) & 0xFE);
    gfx_outb(0x61, g2);
    gfx_outb(0x61, (UINT8)(g2 | 0x01));
    UINT64 t0 = rdtsc();
    UINT32 guard = 0;
    int ok = 1;
    while (!(gfx_inb(0x61) & 0x20)) {
        if (++guard > 50000000u) { ok = 0; break; }
    }
    UINT64 t1 = rdtsc();
    gfx_outb(0x61, g);
    if (!ok) return 2000000000ULL;
    UINT64 hz = (t1 - t0) * 1193182ULL / count;
    if (hz < 200000000ULL || hz > 10000000000ULL) return 2000000000ULL;
    return hz;
#endif
}

static UINT64 now_ms(void) {
    if (!g_tsc_hz) g_tsc_hz = calibrate_tsc();
    return rdtsc() / (g_tsc_hz / 1000);
}

static UINT64 isqrt64(UINT64 n) {
    UINT64 r = 0, bit = 1ULL << 62;
    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= r + bit) { n -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

static INT32 isin256(int i) {
    i &= 255;
    int neg = i >= 128;
    if (neg) i -= 128;
    INT64 p = (INT64)i * (128 - i);
    INT64 num = 16 * p * 127 * FX_FRAC;
    INT64 den = 5 * 128 * 128 - 4 * p;
    INT32 v = (INT32)(num / den);
    return neg ? -v : v;
}

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int iclamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static int gfx_strlen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

static void gfx_copy_str(char *dst, const char *src, int max) {
    int i = 0;
    if (!src) src = "";
    while (i < max - 1 && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static UINT32 g_gfx_rand_state = 1;
static void gfx_srand(UINT32 seed) { g_gfx_rand_state = seed ? seed : 1; }
static int gfx_rand(void) {
    g_gfx_rand_state = g_gfx_rand_state * 1103515245u + 12345u;
    return (int)((g_gfx_rand_state >> 16) & 0x7FFF);
}

static UINT32 lerp_col(UINT32 a, UINT32 b, int t) {
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    int r = ar + (((br - ar) * t) >> 8);
    int g = ag + (((bg - ag) * t) >> 8);
    int bl = ab + (((bb - ab) * t) >> 8);
    return ((UINT32)r << 16) | ((UINT32)g << 8) | (UINT32)bl;
}

static inline UINT32 blend_px(UINT32 dst, UINT32 src, int a) {
    int ia = 256 - a;
    UINT32 r = ((((src >> 16) & 0xFF) * a) + (((dst >> 16) & 0xFF) * ia)) >> 8;
    UINT32 g = ((((src >> 8) & 0xFF) * a) + (((dst >> 8) & 0xFF) * ia)) >> 8;
    UINT32 b = (((src & 0xFF) * a) + ((dst & 0xFF) * ia)) >> 8;
    return (r << 16) | (g << 8) | b;
}

static inline UINT32 add_px(UINT32 d, UINT32 s, int a) {
    UINT32 r = ((d >> 16) & 0xFF) + ((((s >> 16) & 0xFF) * (UINT32)a) >> 8);
    UINT32 g = ((d >> 8) & 0xFF) + ((((s >> 8) & 0xFF) * (UINT32)a) >> 8);
    UINT32 b = (d & 0xFF) + (((s & 0xFF) * (UINT32)a) >> 8);
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return (r << 16) | (g << 8) | b;
}

typedef struct { UINT32 *px; int w, h, stride; } GCanvas;

static GCanvas master_canvas(void) {
    GCanvas c = { g_master_buf, g_width, g_height, g_stride };
    return c;
}

static GCanvas surface_canvas(const GfxSurface *s) {
    GCanvas c = { s->surface, s->width, s->height, SURF_PITCH };
    return c;
}

static inline void cv_put(GCanvas *c, int x, int y, UINT32 col) {
    if (!c->px || x < 0 || y < 0 || x >= c->w || y >= c->h) return;
    c->px[y * c->stride + x] = col;
}

static void cv_fill(GCanvas *c, int x, int y, int w, int h, UINT32 col) {
    if (!c->px) return;
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    if (x >= x1 || y >= y1) return;
    for (int yy = y; yy < y1; yy++) {
        UINT32 *row = c->px + yy * c->stride;
        for (int xx = x; xx < x1; xx++) row[xx] = col;
    }
}

static void cv_fill_alpha(GCanvas *c, int x, int y, int w, int h, UINT32 col, int a) {
    if (!c->px || a <= 0) return;
    if (a >= 256) { cv_fill(c, x, y, w, h, col); return; }
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    for (int yy = y; yy < y1; yy++) {
        UINT32 *row = c->px + yy * c->stride;
        for (int xx = x; xx < x1; xx++) row[xx] = blend_px(row[xx], col, a);
    }
}

static void cv_round_fill(GCanvas *c, int x, int y, int w, int h,
                          int radius, UINT32 color) {
    if (!c->px || w <= 0 || h <= 0) return;
    if (radius < 1) {
        cv_fill(c, x, y, w, h, color);
        return;
    }
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    int radius_sq = radius * radius;
    for (int row = 0; row < h; row++) {
        int edge_y = row < radius ? radius - row - 1 :
                     (row >= h - radius ? row - (h - radius) : -1);
        int inset = 0;
        if (edge_y >= 0) {
            while (inset < radius &&
                   inset * inset + edge_y * edge_y > radius_sq) inset++;
        }
        cv_fill(c, x + inset, y + row, w - inset * 2, 1, color);
    }
}

static void cv_round_gradient_top(GCanvas *c, int x, int y, int w, int h,
                                  int radius, UINT32 top, UINT32 bottom) {
    if (!c->px || w <= 0 || h <= 0) return;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    int radius_sq = radius * radius;
    for (int row = 0; row < h; row++) {
        int inset = 0;
        if (row < radius) {
            int edge_y = radius - row - 1;
            while (inset < radius &&
                   inset * inset + edge_y * edge_y > radius_sq) inset++;
        }
        int t = h > 1 ? row * 256 / (h - 1) : 0;
        cv_fill(c, x + inset, y + row, w - inset * 2, 1,
                lerp_col(top, bottom, t));
    }
}

static void cv_blit_rounded_bottom(GCanvas *c, const UINT32 *src,
                                   int src_stride, int w, int h,
                                   int dx, int dy, int radius) {
    if (!c->px || !src || w <= 0 || h <= 0) return;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    int radius_sq = radius * radius;
    for (int row = 0; row < h; row++) {
        int inset = 0;
        if (row >= h - radius) {
            int edge_y = row - (h - radius);
            while (inset < radius &&
                   inset * inset + edge_y * edge_y > radius_sq) inset++;
        }
        int screen_y = dy + row;
        if (screen_y < 0 || screen_y >= c->h) continue;
        const UINT32 *source = src + row * src_stride + inset;
        int row_width = w - inset * 2;
        for (int col = 0; col < row_width; col++)
            cv_put(c, dx + inset + col, screen_y, source[col]);
    }
}

static void cv_gradient(GCanvas *c, int x, int y, int w, int h, UINT32 top, UINT32 bot) {
    if (!c->px || w <= 0 || h <= 0) return;
    for (int r = 0; r < h; r++) {
        int t = (h > 1) ? (r * 256) / (h - 1) : 0;
        cv_fill(c, x, y + r, w, 1, lerp_col(top, bot, t));
    }
}

static void cv_console_text(GCanvas *c, const char *str, int x, int y,
                            UINT32 fg, UINT32 bg);

static void cv_text(GCanvas *c, const char *str, int x, int y, UINT32 fg, UINT32 bg, int scale) {
    if (!c->px || !str) return;
    if (scale < 1) scale = 1;
    int pixel_height = FONT_HEIGHT * scale;
    int ascent, line_height;
    if (pixel_height > FONT_MAX_PIXEL_HEIGHT ||
        !font_ttf_line_metrics(pixel_height, &ascent, &line_height)) {
        cv_console_text(c, str, x, y, fg, bg);
        return;
    }

    int origin_x = x;
    int baseline = y + ascent;
    UINT32 previous = 0;
    unsigned char bitmap[FONT_MAX_GLYPH_WIDTH * FONT_MAX_PIXEL_HEIGHT];
    for (; *str;) {
        uint32_t codepoint = font_utf8_next(&str);
        if (codepoint == '\n') {
            x = origin_x;
            y += line_height;
            baseline = y + ascent;
            previous = 0;
            continue;
        }
        if (codepoint == '\r') continue;
        if (previous) x += font_ttf_kerning(previous, codepoint, pixel_height);

        FontGlyphMetrics metrics;
        if (!font_ttf_glyph(codepoint, pixel_height, bitmap, sizeof(bitmap),
                            &metrics)) {
            previous = 0;
            continue;
        }
        if (bg >> 24)
            cv_fill(c, x, y, metrics.advance, line_height, bg);

        int glyph_x = x + metrics.x_offset;
        int glyph_y = baseline + metrics.y_offset;
        for (int gy = 0; gy < metrics.height; gy++) {
            for (int gx = 0; gx < metrics.width; gx++) {
                unsigned char coverage = bitmap[gy * metrics.width + gx];
                if (!coverage) continue;
                int px = glyph_x + gx, py = glyph_y + gy;
                if (px < 0 || py < 0 || px >= c->w || py >= c->h) continue;
                if (coverage == 255) cv_put(c, px, py, fg);
                else c->px[py * c->stride + px] =
                         blend_px(c->px[py * c->stride + px], fg,
                                  (coverage * 256 + 127) / 255);
            }
        }
        x += metrics.advance;
        previous = codepoint;
    }
}

static void cv_console_text(GCanvas *c, const char *str, int x, int y,
                            UINT32 fg, UINT32 bg) {
    if (!c->px || !str) return;
    int origin_x = x;
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        if (*p == '\n') {
            x = origin_x;
            y += FONT_HEIGHT;
            continue;
        }
        if (*p == '\r') continue;

        const unsigned char *glyph = font_get_glyph(*p);
        for (int gy = 0; gy < FONT_HEIGHT; gy++) {
            for (int gx = 0; gx < FONT_WIDTH; gx++) {
                int px = x + gx, py = y + gy;
                if (px < 0 || py < 0 || px >= c->w || py >= c->h) continue;
                if (glyph[gy] & (0x80 >> gx)) cv_put(c, px, py, fg);
                else if (bg >> 24) cv_put(c, px, py, bg);
            }
        }
        x += FONT_WIDTH;
    }
}

static void cv_blit(GCanvas *c, const UINT32 *src, int src_stride, int sw, int sh, int dx, int dy) {
    if (!c->px || !src) return;
    int sx0 = 0, sy0 = 0;
    if (dx < 0) { sx0 = -dx; dx = 0; }
    if (dy < 0) { sy0 = -dy; dy = 0; }
    int w = sw - sx0, h = sh - sy0;
    if (dx + w > c->w) w = c->w - dx;
    if (dy + h > c->h) h = c->h - dy;
    if (w <= 0 || h <= 0) return;
    for (int y = 0; y < h; y++) {
        const UINT32 *s = src + (sy0 + y) * src_stride + sx0;
        UINT32 *d = c->px + (dy + y) * c->stride + dx;
        for (int x = 0; x < w; x++) d[x] = s[x];
    }
}

static void fit_viewport(int sw, int sh, int *dx, int *dy, int *dw, int *dh) {
    if (sw <= 0 || sh <= 0) {
        *dx = *dy = *dw = *dh = 0;
        return;
    }

    int width = g_width;
    int height = (int)((INT64)g_width * sh / sw);
    if (height > g_height) {
        height = g_height;
        width = (int)((INT64)g_height * sw / sh);
    }
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    *dw = width;
    *dh = height;
    *dx = (g_width - width) / 2;
    *dy = (g_height - height) / 2;
}

static void cv_blit_scaled(GCanvas *c, const UINT32 *src, int src_stride,
                           int sw, int sh, int dx, int dy, int dw, int dh) {
    if (!c->px || !src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    int x0 = imax(0, dx), y0 = imax(0, dy);
    int x1 = imin(c->w, dx + dw), y1 = imin(c->h, dy + dh);
    for (int y = y0; y < y1; y++) {
        int sy = (int)((INT64)(y - dy) * sh / dh);
        UINT32 *dst = c->px + y * c->stride;
        const UINT32 *source = src + sy * src_stride;
        for (int x = x0; x < x1; x++) {
            int sx = (int)((INT64)(x - dx) * sw / dw);
            dst[x] = source[sx];
        }
    }
}

static void cv_blit_scaled_nonblack(GCanvas *c, const UINT32 *src, int src_stride,
                                    int sw, int sh, int dx, int dy, int dw, int dh) {
    if (!c->px || !src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    int x0 = imax(0, dx), y0 = imax(0, dy);
    int x1 = imin(c->w, dx + dw), y1 = imin(c->h, dy + dh);
    for (int y = y0; y < y1; y++) {
        int sy = (int)((INT64)(y - dy) * sh / dh);
        UINT32 *dst = c->px + y * c->stride;
        const UINT32 *source = src + sy * src_stride;
        for (int x = x0; x < x1; x++) {
            int sx = (int)((INT64)(x - dx) * sw / dw);
            UINT32 px = source[sx];
            if ((px & 0x00FFFFFFu) != 0) {
                dst[x] = px;
            }
        }
    }
}

static void screen_to_surface(int sx, int sy, int sw, int sh, int *x, int *y) {
    int dx, dy, dw, dh;
    fit_viewport(sw, sh, &dx, &dy, &dw, &dh);
    if (dw <= 0 || dh <= 0) {
        *x = *y = 0;
        return;
    }
    *x = iclamp((int)((INT64)(sx - dx) * sw / dw), 0, sw - 1);
    *y = iclamp((int)((INT64)(sy - dy) * sh / dh), 0, sh - 1);
}

void gfx_init(void *fb_base, UINTN width, UINTN height, UINTN stride) {
    if (width > GFX_MAX_W) width = GFX_MAX_W;
    if (height > GFX_MAX_H) height = GFX_MAX_H;
    if (stride < width) stride = width;
    g_fb = (UINT32*)fb_base;
    g_width = (int)width;
    g_height = (int)height;
    g_fb_stride = (int)stride;
    g_stride = g_width;

    UINTN needed_pages = ((UINTN)g_stride * (UINTN)g_height * sizeof(UINT32) + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!g_master_buf || needed_pages != g_fb_buf_pages) {
        if (g_master_buf) pmm_free_contiguous(g_master_buf, g_fb_buf_pages);
        if (g_wallpaper_scaled) pmm_free_contiguous(g_wallpaper_scaled, g_fb_buf_pages);
        g_master_buf = (UINT32 *)pmm_alloc_contiguous_low(needed_pages);
        g_wallpaper_scaled = (UINT32 *)pmm_alloc_contiguous_low(needed_pages);
        g_fb_buf_pages = needed_pages;
    }

    g_wallpaper_cached = 0;
    g_mouse_x = g_width / 2;
    g_mouse_y = g_height / 2;
    g_menu_n = 0;
    g_start_open = 0;
    gfx_start_menu_add("Dateimanager", menu_launch_explorer);
    gfx_start_menu_add("Webbrowser", menu_launch_browser);
    gfx_start_menu_add("Terminal", menu_launch_shell);
    gfx_start_menu_add("Setup", menu_launch_setup);
    if (!g_tsc_hz) g_tsc_hz = calibrate_tsc();
    gfx_clear(0xFF000000);
}

void gfx_put_pixel(int x, int y, UINT32 color) {
    if (!g_master_buf || x < 0 || x >= g_width || y < 0 || y >= g_height) return;
    g_master_buf[y * g_stride + x] = color;
}

UINT32 gfx_get_pixel(int x, int y) {
    if (!g_master_buf || x < 0 || x >= g_width || y < 0 || y >= g_height) return 0;
    return g_master_buf[y * g_stride + x];
}

void gfx_clear(UINT32 color) {
    if (!g_master_buf) return;
    int n = g_stride * g_height;
    for (int i = 0; i < n; i++) g_master_buf[i] = color;
}

void gfx_draw_rect(int rx, int ry, int rw, int rh, UINT32 col) {
    GCanvas c = master_canvas();
    cv_fill(&c, rx, ry, rw, rh, col);
}

void gfx_draw_gradient(int rx, int ry, int rw, int rh, UINT32 top_col, UINT32 bot_col) {
    GCanvas c = master_canvas();
    cv_gradient(&c, rx, ry, rw, rh, top_col, bot_col);
}

void gfx_draw_shadow(int x, int y, int w, int h) {
    if (!g_master_buf || w <= 0 || h <= 0) return;
    const int R = SHADOW_R, off = 3, max_a = 110;
    int x0 = x - R, x1 = x + w + R;
    int y0 = y - R + off, y1 = y + h + R + off;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g_width) x1 = g_width;
    if (y1 > g_height) y1 = g_height;
    for (int yy = y0; yy < y1; yy++) {
        int dy = (yy < y + off) ? (y + off - yy) : (yy >= y + h + off ? yy - (y + h + off - 1) : 0);
        UINT32 *row = g_master_buf + yy * g_stride;
        for (int xx = x0; xx < x1; xx++) {
            int dx = (xx < x) ? (x - xx) : (xx >= x + w ? xx - (x + w - 1) : 0);
            if (!dx && !dy) continue;
            int d = (dx > dy) ? dx + dy / 2 : dy + dx / 2;
            if (d >= R) continue;
            int a = (max_a * (R - d) * (R - d)) / (R * R);
            row[xx] = blend_px(row[xx], 0x00000000u, a);
        }
    }
}

void gfx_draw_text(const char *str, int x, int y, UINT32 fg, UINT32 bg) {
    GCanvas c = master_canvas();
    cv_text(&c, str, x, y, fg, bg, 1);
}

void gfx_draw_text_console(const char *str, int x, int y, UINT32 fg, UINT32 bg) {
    GCanvas c = master_canvas();
    cv_console_text(&c, str, x, y, fg, bg);
}

void gfx_blit_surface(const UINT32 *src, int src_stride, int dst_x, int dst_y, int w, int h) {
    GCanvas c = master_canvas();
    cv_blit(&c, src, src_stride, w, h, dst_x, dst_y);
}

void gfx_commit_master(const UINT32 *master_buf) {
    if (!g_master_buf || !master_buf) return;
    int n = g_stride * g_height;
    for (int i = 0; i < n; i++) {
        g_master_buf[i] = master_buf[i];
    }
}

void gfx_swap(void) {
    if (!g_fb || !g_master_buf) return;
    for (int y = 0; y < g_height; y++) {
        const UINT32 *s = g_master_buf + y * g_stride;
        UINT32 *d = g_fb + (UINTN)y * (UINTN)g_fb_stride;
        for (int x = 0; x < g_width; x++) d[x] = s[x];
    }
}

static const char *const spr_arrow[] = {
    "X           ", "XX          ", "X.X         ", "X..X        ",
    "X...X       ", "X....X      ", "X.....X     ", "X......X    ",
    "X.......X   ", "X........X  ", "X.....XXXXX ", "X..X..X     ",
    "X.X X..X    ", "XX  X..X    ", "X    X..X   ", "     X..X   ",
    "      X..X  ", "      X..X  ", "       XX   "
};

void gfx_set_cursor_type(int type) {
    g_cursor_app = (type >= 0 && type < 3) ? type : GFX_CURSOR_ARROW;
}

void gfx_draw_cursor(int mx, int my) {
    if (!g_master_buf || mx < 0 || my < 0 || mx >= g_width || my >= g_height) return;

    for (int y = 0; y < 19; y++) {
        int py = my + y;
        if (py < 0 || py >= g_height) continue;
        for (int x = 0; x < 12; x++) {
            int px = mx + x;
            if (px < 0 || px >= g_width) continue;

            char ch = spr_arrow[y][x];
            if (ch == 'X') {
                g_master_buf[py * g_stride + px] = 0x00000000;
            } else if (ch == '.') {
                g_master_buf[py * g_stride + px] = 0x00FFFFFF;
            }
        }
    }
}

static UINT32 rd16(const unsigned char *p) { return (UINT32)p[0] | ((UINT32)p[1] << 8); }
static UINT32 rd32(const unsigned char *p) { return rd16(p) | (rd16(p + 2) << 16); }

static int g_colmap[GFX_MAX_W];

static int wallpaper_from_bmp(void) {
    if (!g_wallpaper_scaled) return 0;
    if (!(UINTN)g_wallpaper_start || (UINTN)g_wallpaper_end <= (UINTN)g_wallpaper_start) return 0;
    const unsigned char *b = (const unsigned char*)g_wallpaper_start;
    UINTN len = (UINTN)g_wallpaper_end - (UINTN)g_wallpaper_start;
    if (len < 54 || b[0] != 'B' || b[1] != 'M') return 0;
    UINT32 off = rd32(b + 10);
    INT32 w = (INT32)rd32(b + 18);
    INT32 hh = (INT32)rd32(b + 22);
    UINT32 bpp = rd16(b + 28);
    UINT32 comp = rd32(b + 30);
    int top_down = hh < 0;
    INT32 h = top_down ? -hh : hh;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return 0;
    if ((bpp != 24 && bpp != 32) || (comp != 0 && comp != 3)) return 0;
    UINT64 row_stride = (((UINT64)w * bpp + 31) / 32) * 4;
    if ((UINT64)off + row_stride * (UINT64)h > len) return 0;
    int bytes = (int)(bpp / 8);

    int src_w, src_h, x0, y0;
    if ((INT64)w * g_height >= (INT64)h * g_width) {
        src_h = h;
        src_w = (int)((INT64)h * g_width / g_height);
        x0 = (w - src_w) / 2; y0 = 0;
    } else {
        src_w = w;
        src_h = (int)((INT64)w * g_height / g_width);
        x0 = 0; y0 = (h - src_h) / 2;
    }
    if (src_w < 1) src_w = 1;
    if (src_h < 1) src_h = 1;
    for (int x = 0; x < g_width; x++) g_colmap[x] = x0 + (int)((INT64)x * src_w / g_width);
    for (int y = 0; y < g_height; y++) {
        int sy = y0 + (int)((INT64)y * src_h / g_height);
        const unsigned char *row = b + off + (UINT64)(top_down ? sy : (h - 1 - sy)) * row_stride;
        UINT32 *dst = g_wallpaper_scaled + y * g_stride;
        for (int x = 0; x < g_width; x++) {
            const unsigned char *p = row + g_colmap[x] * bytes;
            dst[x] = ((UINT32)p[2] << 16) | ((UINT32)p[1] << 8) | p[0];
        }
    }
    return 1;
}

static void wallpaper_build(void) {
    if (!g_wallpaper_scaled) return;
    if (!wallpaper_from_bmp()) {
        for (int y = 0; y < g_height; y++) {
            UINT32 col = lerp_col(0x000B1220u, 0x001E3A5Fu, (y * 256) / (g_height > 1 ? g_height - 1 : 1));
            UINT32 *dst = g_wallpaper_scaled + y * g_stride;
            for (int x = 0; x < g_width; x++) dst[x] = col;
        }
    }
    g_wallpaper_cached = 1;
}

static void draw_wallpaper(GCanvas *c) {
    if (!g_wallpaper_scaled) return;
    if (!g_wallpaper_cached) wallpaper_build();
    cv_blit(c, g_wallpaper_scaled, g_stride, g_width, g_height, 0, 0);
}

static int surf_valid(int id) {
    return id >= 0 && id < MAX_GFX_SURFACES && g_surf_used[id] && g_surfaces[id] != NULL;
}

static void z_remove(int id) {
    int j = 0;
    for (int i = 0; i < g_z_count; i++)
        if (g_z_order[i] != id) g_z_order[j++] = g_z_order[i];
    g_z_count = j;
}

static void z_push_top(int id) {
    z_remove(id);
    if (g_z_count < MAX_GFX_SURFACES) g_z_order[g_z_count++] = id;
}

static void set_active(int id) {
    for (int i = 0; i < MAX_GFX_SURFACES; i++) g_surface_pool[i].is_active = 0;
    g_active_win = -1;
    if (surf_valid(id)) {
        g_surface_pool[id].is_active = 1;
        g_active_win = id;
    }
}

static void activate_topmost(void) {
    for (int i = g_z_count - 1; i >= 0; i--) {
        int id = g_z_order[i];
        if (surf_valid(id) && !g_surface_pool[id].is_minimized &&
            g_surface_pool[id].tty_id == g_active_tty) { set_active(id); return; }
    }
    set_active(-1);
}

void gfx_activate_surface(int id) {
    if (!surf_valid(id)) return;
    if (g_surface_pool[id].tty_id != g_active_tty) return;
    if (strcmp(g_surface_pool[id].title, "Desktop") == 0) return;
    g_surface_pool[id].is_minimized = 0;
    z_push_top(id);
    set_active(id);
}

void gfx_minimize_surface(int id) {
    if (!surf_valid(id)) return;
    g_surface_pool[id].is_minimized = 1;
    if (g_drag_win == id) g_drag_win = -1;
    if (g_active_win == id) activate_topmost();
}

void gfx_toggle_maximize(int id) {
    if (!surf_valid(id)) return;
    GfxSurface *s = &g_surface_pool[id];
    if (!s->is_maximized) {
        g_rest_x[id] = s->x; g_rest_y[id] = s->y;
        g_rest_w[id] = s->width; g_rest_h[id] = s->height;
        s->x = 0; s->y = 0;
        int max_w = imax(1, g_width - 2 * BORDER);
        int max_h = imax(1, g_height - TASKBAR_H - TITLE_H - BORDER);
        if (max_w > SURF_MAX_W) max_w = SURF_MAX_W;
        if (max_h > SURF_MAX_H) max_h = SURF_MAX_H;
        s->width = max_w;
        s->height = max_h;
        g_view_w[id] = max_w;
        g_view_h[id] = max_h;
        s->is_maximized = 1;
    } else {
        s->x = g_rest_x[id]; s->y = g_rest_y[id];
        s->width = g_rest_w[id]; s->height = g_rest_h[id];
        g_view_w[id] = g_rest_w[id]; g_view_h[id] = g_rest_h[id];
        s->is_maximized = 0;
    }

    UserEvent ev;
    ev.type = VELO_EV_RESIZE;
    ev.x = s->width;
    ev.y = s->height;
    ev.key = 0;
    ev.scroll_x = 0;
    ev.scroll_y = 0;
    gfx_push_event(id, &ev);

    gfx_activate_surface(id);
}

int gfx_get_active_surface(void) { return g_active_win; }

void gfx_set_active_tty(int tty_id) {
    if (tty_id < 1 || tty_id > 8) return;
    g_active_tty = tty_id;
    g_start_open = 0;
    activate_topmost();
}

void gfx_reset_session(void) {
    for (int i = 0; i < MAX_GFX_SURFACES; i++) {
        if (g_surfaces[i] && g_surface_pages[i]) {
            pmm_free_contiguous(g_surfaces[i], g_surface_pages[i]);
            g_surfaces[i] = NULL;
            g_surface_pages[i] = 0;
        }
    }
    memset(g_surface_pool, 0, sizeof(g_surface_pool));
    memset(g_surf_used, 0, sizeof(g_surf_used));
    memset(g_surf_ever, 0, sizeof(g_surf_ever));
    memset(g_view_w, 0, sizeof(g_view_w));
    memset(g_view_h, 0, sizeof(g_view_h));
    memset(g_rest_x, 0, sizeof(g_rest_x));
    memset(g_rest_y, 0, sizeof(g_rest_y));
    memset(g_rest_w, 0, sizeof(g_rest_w));
    memset(g_rest_h, 0, sizeof(g_rest_h));
    memset(g_z_order, 0, sizeof(g_z_order));
    g_z_count = 0;
    g_active_win = -1;
    g_desktop_ready = 0;
    g_drag_win = -1;
    g_start_open = 0;
    g_prev_left = 0;
    g_cursor_app = GFX_CURSOR_ARROW;
    g_cursor_auto_hand = 0;
    g_cursor_over_client = 0;
}

void gfx_set_desktop_ready(int ready) {
    g_desktop_ready = ready != 0;
    if (!g_desktop_ready) g_start_open = 0;
}

void gfx_restore_task_window(int task_id) {
    for (int i = 0; i < MAX_GFX_SURFACES; i++) {
        if (!g_surf_used[i] || g_surface_pool[i].owner_task != task_id ||
            g_surface_pool[i].tty_id != g_active_tty) continue;
        g_surface_pool[i].is_minimized = 0;
        z_push_top(i);
        set_active(i);
    }
}

void gfx_set_close_hook(void (*hook)(GfxSurface *s)) { g_close_hook = hook; }

int gfx_create_surface(int task_id, const char *title, int w, int h) {
    int is_desktop = (title && strcmp(title, "Desktop") == 0);

    if (is_desktop) {
        gfx_set_desktop_ready(0);
        w = imin(g_width, SURF_MAX_W);
        h = imin(g_height, SURF_MAX_H);
    } else {
        w = iclamp(w, 1, SURF_MAX_W);
        h = iclamp(h, 1, SURF_MAX_H);
    }

    int slot = -1;
    for (int i = 0; i < MAX_GFX_SURFACES && slot < 0; i++)
        if (!g_surf_used[i] && !g_surf_ever[i]) slot = i;
    for (int i = 0; i < MAX_GFX_SURFACES && slot < 0; i++)
        if (!g_surf_used[i]) slot = i;
    if (slot < 0) return -1;

    if (!g_surfaces[slot]) {
        UINTN pages = ((UINTN)SURF_MAX_W * (UINTN)SURF_MAX_H * sizeof(UINT32) + PAGE_SIZE - 1) / PAGE_SIZE;
        g_surfaces[slot] = (UINT32 *)pmm_alloc_contiguous_low(pages);
        if (!g_surfaces[slot]) return -1;
        g_surface_pages[slot] = pages;
    } else {
        memset(g_surfaces[slot], 0, (size_t)SURF_MAX_W * SURF_MAX_H * sizeof(UINT32));
    }

    GfxSurface *s = &g_surface_pool[slot];
    s->id = slot;
    s->owner_task = task_id;
    s->tty_id = task_get_tty_id(task_id);
    gfx_copy_str(s->title, title, (int)sizeof(s->title));
    s->width = w;
    s->height = h;
    s->is_active = 0;
    s->is_minimized = 0;
    s->is_maximized = is_desktop ? 1 : 0;
    s->is_closed = 0;
    s->bg_color = 0x000000;
    s->surface = g_surfaces[slot];
    s->ev_head = 0;
    s->ev_tail = 0;
    g_view_w[slot] = w;
    g_view_h[slot] = h;

    if (is_desktop) {
        s->x = 0;
        s->y = 0;
    } else {
        int n = 0;
        for (int i = 0; i < MAX_GFX_SURFACES; i++) if (g_surf_used[i]) n++;
        int fw = w + 2 * BORDER, fh = h + TITLE_H + BORDER;
        int x = 60 + (n % 8) * 32, y = 40 + (n % 8) * 32;
        if (x + fw > g_width) x = imax(0, g_width - fw);
        if (y + fh > g_height - TASKBAR_H) y = imax(0, g_height - TASKBAR_H - fh);
        s->x = x;
        s->y = y;
    }

    GCanvas c = surface_canvas(s);
    cv_fill(&c, 0, 0, w, h, s->bg_color);

    g_surf_used[slot] = 1;
    g_surf_ever[slot] = 1;

    if (is_desktop) {
        for (int i = g_z_count; i > 0; i--) g_z_order[i] = g_z_order[i - 1];
        g_z_order[0] = slot;
        g_z_count++;
        set_active(slot);
    } else {
        z_push_top(slot);
        if (s->tty_id == g_active_tty) set_active(slot);
    }

    return slot;
}

static void free_surface_backing(int id) {
    if (g_surfaces[id] && g_surface_pages[id]) {
        pmm_free_contiguous(g_surfaces[id], g_surface_pages[id]);
        g_surfaces[id] = NULL;
        g_surface_pages[id] = 0;
    }
    g_surface_pool[id].surface = NULL;
}

void gfx_close_surface(int id) {
    if (!surf_valid(id)) return;
    GfxSurface *s = &g_surface_pool[id];
    if (strcmp(s->title, "Desktop") == 0) gfx_set_desktop_ready(0);
    s->is_closed = 1;
    s->is_active = 0;
    g_surf_used[id] = 0;
    z_remove(id);
    if (g_drag_win == id) g_drag_win = -1;
    if (g_active_win == id) activate_topmost();
    if (g_close_hook) g_close_hook(s);
    free_surface_backing(id);
}

void gfx_close_surface_silent(int id) {
    if (!surf_valid(id)) return;
    GfxSurface *s = &g_surface_pool[id];
    if (strcmp(s->title, "Desktop") == 0) gfx_set_desktop_ready(0);
    s->is_closed = 1;
    s->is_active = 0;
    g_surf_used[id] = 0;
    z_remove(id);
    if (g_drag_win == id) g_drag_win = -1;
    if (g_active_win == id) activate_topmost();
    free_surface_backing(id);
}

GfxSurface* gfx_get_surface(int id) {
    if (id < 0 || id >= MAX_GFX_SURFACES) return NULL;
    return &g_surface_pool[id];
}

void gfx_surface_clear(int id, UINT32 col) {
    if (!surf_valid(id)) return;
    GfxSurface *s = &g_surface_pool[id];
    s->bg_color = col;
    GCanvas c = surface_canvas(s);
    cv_fill(&c, 0, 0, s->width, s->height, col);
}

void gfx_surface_fill_rect(int id, int x, int y, int w, int h, UINT32 col) {
    if (!surf_valid(id)) return;
    GCanvas c = surface_canvas(&g_surface_pool[id]);
    cv_fill(&c, x, y, w, h, col);
}

void gfx_surface_gradient(int id, int x, int y, int w, int h, UINT32 top_col, UINT32 bot_col) {
    if (!surf_valid(id)) return;
    GCanvas c = surface_canvas(&g_surface_pool[id]);
    cv_gradient(&c, x, y, w, h, top_col, bot_col);
}

void gfx_surface_text(int id, const char *str, int x, int y, UINT32 fg, UINT32 bg) {
    if (!surf_valid(id)) return;
    GCanvas c = surface_canvas(&g_surface_pool[id]);
    cv_text(&c, str, x, y, fg, bg, 1);
}

int gfx_push_event(int id, const UserEvent *ev) {
    if (!surf_valid(id) || !ev) return -1;
    GfxSurface *s = &g_surface_pool[id];
    int next = (s->ev_tail + 1) % 32;
    if (next == s->ev_head) return -1;
    s->ev_queue[s->ev_tail] = *ev;
    s->ev_tail = next;
    return 0;
}

int gfx_pop_event(int id, UserEvent *out) {
    if (id < 0 || id >= MAX_GFX_SURFACES || !out) return -1;
    GfxSurface *s = &g_surface_pool[id];
    if (s->ev_head == s->ev_tail) return -1;
    *out = s->ev_queue[s->ev_head];
    s->ev_head = (s->ev_head + 1) % 32;
    return 0;
}

typedef struct { int x, y, w, h; } GRect;

static int in_rect(const GRect *r, int x, int y) {
    return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

static GRect win_frame(int id) {
    const GfxSurface *s = &g_surface_pool[id];
    int vw = s->is_maximized ? s->width : g_view_w[id];
    int vh = s->is_maximized ? s->height : g_view_h[id];
    GRect r = { s->is_maximized ? 0 : s->x, s->is_maximized ? 0 : s->y,
                vw + 2 * BORDER, TITLE_H + vh + BORDER };
    return r;
}

static GRect win_client(int id) {
    const GfxSurface *s = &g_surface_pool[id];
    if (strcmp(s->title, "Desktop") == 0) {
        GRect desktop = { 0, 0, s->width, s->height };
        return desktop;
    }
    if (g_active_tty != VELO_DESKTOP_TTY && s->tty_id == g_active_tty &&
        strcmp(s->title, "Terminal") == 0) {
        GRect console = { 0, 0, s->width, s->height };
        return console;
    }
    int vw = s->is_maximized ? s->width : g_view_w[id];
    int vh = s->is_maximized ? s->height : g_view_h[id];
    GRect r = { (s->is_maximized ? 0 : s->x) + BORDER, (s->is_maximized ? 0 : s->y) + TITLE_H, vw, vh };
    return r;
}

static GRect win_button(int id, int k) {
    GRect f = win_frame(id);
    GRect r = { f.x + f.w - BORDER - (k + 1) * BTN_W, f.y + BORDER, BTN_W, TITLE_H - BORDER };
    return r;
}

static GRect taskbar_rect(void) { GRect r = { 0, g_height - TASKBAR_H, g_width, TASKBAR_H }; return r; }
static GRect start_rect(void) { GRect r = { 6, g_height - TASKBAR_H + 5, START_W, TASKBAR_H - 10 }; return r; }

static GRect menu_rect(void) {
    int rows = (g_menu_n + 1) / 2;
    int h = 112 + rows * 80 + 48;
    if (h > g_height - TASKBAR_H - 16) h = g_height - TASKBAR_H - 16;
    int x = (g_width - MENU_W) / 2;
    if (x < 8) x = 8;
    GRect r = { x, g_height - TASKBAR_H - h - 8, imin(MENU_W, g_width - 16), h };
    return r;
}

static GRect menu_item_rect(int i) {
    GRect m = menu_rect();
    int col = i % 2;
    int row = i / 2;
    int item_w = (m.w - 48) / 2;
    GRect r = { m.x + 16 + col * (item_w + 12),
                m.y + 104 + row * 80, item_w, MENU_ITEM_H };
    return r;
}

static int live_windows(int *ids) {
    int n = 0;
    for (int i = 0; i < MAX_GFX_SURFACES; i++)
        if (g_surf_used[i] && g_surface_pool[i].tty_id == g_active_tty &&
            strcmp(g_surface_pool[i].title, "Desktop") != 0)
            ids[n++] = i;
    return n;
}

static GRect taskbar_button_rect(int ordinal, int count) {
    int x0 = START_W + 16 + DOCK_APP_COUNT * (DOCK_BTN_W + DOCK_BTN_GAP) + 8;
    int avail = g_width - x0 - 8;
    int bw = (count > 0) ? avail / count - 4 : TB_BTN_MAX;
    bw = iclamp(bw, 48, TB_BTN_MAX);
    GRect r = { x0 + ordinal * (bw + 4), g_height - TASKBAR_H + 5, bw, TASKBAR_H - 10 };
    return r;
}

typedef enum {
    GH_NONE, GH_TASKBAR, GH_START, GH_TB_WIN, GH_MENU_ITEM, GH_MENU,
    GH_DOCK_APP, GH_CLOSE, GH_MAX, GH_MIN, GH_TITLE, GH_CLIENT
} GHitKind;

typedef struct { GHitKind kind; int id; } GHit;
static GHit g_hover = { GH_NONE, -1 };

static GHit hit_test(int mx, int my) {
    GHit h = { GH_NONE, -1 };

    if (g_active_tty == VELO_DESKTOP_TTY && g_start_open) {
        GRect menu = menu_rect();
        if (in_rect(&menu, mx, my)) {
            for (int i = 0; i < g_menu_n; i++) {
                GRect item = menu_item_rect(i);
                if (in_rect(&item, mx, my)) {
                    h.kind = GH_MENU_ITEM;
                    h.id = i;
                    return h;
                }
            }
            h.kind = GH_MENU;
            return h;
        }
    }

    for (int z = g_z_count - 1; z >= 0; z--) {
        int id = g_z_order[z];
        if (!surf_valid(id) || g_surface_pool[id].is_minimized ||
            g_surface_pool[id].tty_id != g_active_tty) continue;
        if (strcmp(g_surface_pool[id].title, "Desktop") == 0) continue;
        if (g_active_tty != VELO_DESKTOP_TTY &&
            strcmp(g_surface_pool[id].title, "Terminal") == 0) continue;

        GRect f = win_frame(id);
        if (!in_rect(&f, mx, my)) continue;
        h.id = id;
        for (int k = 0; k < 3; k++) {
            GRect b = win_button(id, k);
            if (in_rect(&b, mx, my)) { h.kind = (k == 0) ? GH_CLOSE : (k == 1 ? GH_MAX : GH_MIN); return h; }
        }
        h.kind = (my < f.y + TITLE_H) ? GH_TITLE : GH_CLIENT;
        return h;
    }

    if (g_active_tty != VELO_DESKTOP_TTY) {
        for (int z = g_z_count - 1; z >= 0; z--) {
            int id = g_z_order[z];
            if (!surf_valid(id) || g_surface_pool[id].is_minimized ||
                g_surface_pool[id].tty_id != g_active_tty ||
                strcmp(g_surface_pool[id].title, "Terminal") != 0) continue;
            h.id = id;
            h.kind = GH_CLIENT;
            return h;
        }
        return h;
    }

    GRect taskbar = taskbar_rect();
    if (in_rect(&taskbar, mx, my)) {
        GRect start = start_rect();
        if (in_rect(&start, mx, my)) {
            h.kind = GH_START;
            return h;
        }
        for (int i = 0; i < DOCK_APP_COUNT; i++) {
            GRect button = {
                START_W + 16 + i * (DOCK_BTN_W + DOCK_BTN_GAP),
                g_height - TASKBAR_H + 5,
                DOCK_BTN_W,
                TASKBAR_H - 10
            };
            if (in_rect(&button, mx, my)) {
                h.kind = GH_DOCK_APP;
                h.id = i;
                return h;
            }
        }
        int ids[MAX_GFX_SURFACES];
        int count = live_windows(ids);
        for (int i = 0; i < count; i++) {
            GRect button = taskbar_button_rect(i, count);
            if (in_rect(&button, mx, my)) {
                h.kind = GH_TB_WIN;
                h.id = ids[i];
                return h;
            }
        }
        h.kind = GH_TASKBAR;
        return h;
    }

    for (int i = 0; i < MAX_GFX_SURFACES; i++) {
        if (surf_valid(i) && g_surface_pool[i].tty_id == g_active_tty &&
            strcmp(g_surface_pool[i].title, "Desktop") == 0) {
            int dx, dy, dw, dh;
            fit_viewport(g_surface_pool[i].width, g_surface_pool[i].height,
                         &dx, &dy, &dw, &dh);
            if (mx >= dx && mx < dx + dw && my >= dy && my < dy + dh) {
                h.id = i;
                h.kind = GH_CLIENT;
                return h;
            }
        }
    }

    return h;
}

int gfx_hit_client(int mx, int my, int *lx, int *ly) {
    GHit h = hit_test(mx, my);
    if (h.kind != GH_CLIENT) return -1;
    const GfxSurface *s = &g_surface_pool[h.id];
    if (strcmp(s->title, "Desktop") == 0 ||
        (g_active_tty != VELO_DESKTOP_TTY && strcmp(s->title, "Terminal") == 0)) {
        int local_x, local_y;
        screen_to_surface(mx, my, s->width, s->height, &local_x, &local_y);
        if (lx) *lx = local_x;
        if (ly) *ly = local_y;
        return h.id;
    }
    GRect c = win_client(h.id);
    if (lx) *lx = mx - c.x;
    if (ly) *ly = my - c.y;
    return h.id;
}

int gfx_start_menu_add(const char *label, void (*callback)(void)) {
    if (g_menu_n >= MENU_MAX || !callback) return -1;
    gfx_copy_str(g_menu[g_menu_n].label, label, (int)sizeof(g_menu[0].label));
    g_menu[g_menu_n].cb = callback;
    return g_menu_n++;
}

void gfx_toggle_start_menu(void) {
    if (g_active_tty == VELO_DESKTOP_TTY && g_menu_n > 0)
        g_start_open = !g_start_open;
}

static void handle_press(GHit h) {
    if (h.kind != GH_START && h.kind != GH_MENU && h.kind != GH_MENU_ITEM) g_start_open = 0;
    switch (h.kind) {
    case GH_START:
        g_start_open = !g_start_open && g_menu_n > 0;
        break;
    case GH_MENU_ITEM: {
        void (*cb)(void) = g_menu[h.id].cb;
        g_start_open = 0;
        if (cb) cb();
        break;
    }
    case GH_DOCK_APP:
        if (h.id >= 0 && h.id < DOCK_APP_COUNT && g_dock_callbacks[h.id])
            g_dock_callbacks[h.id]();
        break;
    case GH_TB_WIN: {
        GfxSurface *s = &g_surface_pool[h.id];
        if (s->is_minimized || g_active_win != h.id) gfx_activate_surface(h.id);
        else gfx_minimize_surface(h.id);
        break;
    }
    case GH_CLOSE: gfx_close_surface(h.id); break;
    case GH_MAX:   gfx_toggle_maximize(h.id); break;
    case GH_MIN:   gfx_minimize_surface(h.id); break;
    case GH_TITLE: {
        static UINT64 last_ms = 0;
        static int last_id = -1;
        UINT64 t = now_ms();
        int dbl = (last_id == h.id && t - last_ms < DBLCLICK_MS);
        last_id = h.id; last_ms = t;
        gfx_activate_surface(h.id);
        if (dbl) { gfx_toggle_maximize(h.id); last_id = -1; break; }
        if (!g_surface_pool[h.id].is_maximized) {
            g_drag_win = h.id;
            g_drag_ox = g_mouse_x - g_surface_pool[h.id].x;
            g_drag_oy = g_mouse_y - g_surface_pool[h.id].y;
        }
        break;
    }
    case GH_CLIENT: gfx_activate_surface(h.id); break;
    default: break;
    }
}

void gfx_handle_mouse(int x, int y, int buttons) {
    g_mouse_x = iclamp(x, 0, g_width - 1);
    g_mouse_y = iclamp(y, 0, g_height - 1);
    int left = buttons & 1;

    if (g_drag_win >= 0) {
        if (left && surf_valid(g_drag_win)) {
            GfxSurface *s = &g_surface_pool[g_drag_win];
            GRect f = win_frame(g_drag_win);
            s->x = iclamp(g_mouse_x - g_drag_ox, 60 - f.w, g_width - 60);
            s->y = iclamp(g_mouse_y - g_drag_oy, 0, g_height - TASKBAR_H - TITLE_H);
        } else {
            g_drag_win = -1;
        }
    }

    g_hover = hit_test(g_mouse_x, g_mouse_y);
    g_cursor_over_client = (g_hover.kind == GH_CLIENT);
    g_cursor_auto_hand = (g_hover.kind == GH_START || g_hover.kind == GH_TB_WIN ||
                          g_hover.kind == GH_MENU_ITEM || g_hover.kind == GH_CLOSE ||
                          g_hover.kind == GH_MAX || g_hover.kind == GH_MIN);

    if (left && !g_prev_left && g_drag_win < 0) {
        handle_press(g_hover);

        if (g_hover.kind == GH_CLIENT && g_hover.id >= 0) {
            int lx, ly;
            const GfxSurface *s = &g_surface_pool[g_hover.id];
            if (strcmp(s->title, "Desktop") == 0 ||
                (g_active_tty != VELO_DESKTOP_TTY &&
                 strcmp(s->title, "Terminal") == 0)) {
                screen_to_surface(g_mouse_x, g_mouse_y, s->width, s->height, &lx, &ly);
            } else {
                GRect cl = win_client(g_hover.id);
                lx = g_mouse_x - cl.x;
                ly = g_mouse_y - cl.y;
            }
            UserEvent ev;
            ev.type = VELO_EV_CLICK;
            ev.x = lx;
            ev.y = ly;
            ev.key = 0;
            ev.scroll_x = 0;
            ev.scroll_y = 0;
            gfx_push_event(g_hover.id, &ev);
        } else if (g_hover.kind == GH_TITLE && g_hover.id >= 0) {
            gfx_activate_surface(g_hover.id);
        }
    }
    g_prev_left = left;
}

static void draw_title_text(GCanvas *c, const char *title, int x, int y, int max_px, UINT32 col) {
    int maxc = max_px / 8;
    if (maxc < 1) return;
    char buf[64];
    int len = gfx_strlen(title);
    if (len <= maxc) {
        gfx_copy_str(buf, title, (int)sizeof(buf));
    } else {
        int keep = imax(0, imin(maxc - 2, (int)sizeof(buf) - 3));
        int i = 0;
        for (; i < keep; i++) buf[i] = title[i];
        buf[i++] = '.'; buf[i++] = '.'; buf[i] = '\0';
    }
    cv_text(c, buf, x, y, col, 0, 1);
}

static void draw_win_buttons(GCanvas *c, int id) {
    const GfxSurface *s = &g_surface_pool[id];
    for (int k = 0; k < 3; k++) {
        GRect b = win_button(id, k);
        int hover = (g_hover.id == id) &&
                    ((k == 0 && g_hover.kind == GH_CLOSE) || (k == 1 && g_hover.kind == GH_MAX) ||
                     (k == 2 && g_hover.kind == GH_MIN));
        if (hover) {
            if (k == 0) cv_fill(c, b.x, b.y, b.w, b.h, COL_CLOSE_HOVER);
            else cv_fill_alpha(c, b.x, b.y, b.w, b.h, COL_BTN_HOVER, 50);
        }
        int cx = b.x + b.w / 2, cy = b.y + b.h / 2;
        UINT32 ic = COL_TEXT;
        if (k == 0) {
            for (int d = -4; d <= 4; d++) { cv_put(c, cx + d, cy + d, ic); cv_put(c, cx + d + 1, cy + d, ic);
                                            cv_put(c, cx + d, cy - d, ic); cv_put(c, cx + d + 1, cy - d, ic); }
        } else if (k == 1) {
            if (s->is_maximized) {
                cv_fill(c, cx - 4, cy - 2, 7, 1, ic); cv_fill(c, cx - 4, cy + 3, 7, 1, ic);
                cv_fill(c, cx - 4, cy - 2, 1, 6, ic); cv_fill(c, cx + 2, cy - 2, 1, 6, ic);
                cv_fill(c, cx - 2, cy - 4, 7, 1, ic); cv_fill(c, cx + 4, cy - 4, 1, 5, ic);
            } else {
                cv_fill(c, cx - 4, cy - 4, 9, 1, ic); cv_fill(c, cx - 4, cy + 4, 9, 1, ic);
                cv_fill(c, cx - 4, cy - 4, 1, 9, ic); cv_fill(c, cx + 4, cy - 4, 1, 9, ic);
            }
        } else {
            cv_fill(c, cx - 4, cy + 3, 9, 2, ic);
        }
    }
}

static void draw_window(GCanvas *c, int id) {
    const GfxSurface *s = &g_surface_pool[id];
    int is_desktop = (strcmp(s->title, "Desktop") == 0);

    if (g_active_tty != VELO_DESKTOP_TTY && s->tty_id == g_active_tty &&
        strcmp(s->title, "Terminal") == 0) {
        int dx, dy, dw, dh;
        fit_viewport(s->width, s->height, &dx, &dy, &dw, &dh);
        cv_blit_scaled(c, s->surface, SURF_PITCH, s->width, s->height,
                       dx, dy, dw, dh);
        return;
    }

    if (is_desktop) {
        cv_blit(c, s->surface, SURF_PITCH, imin(c->w, s->width),
                imin(c->h, s->height), 0, 0);
        return;
    }

    GRect f = win_frame(id), cl = win_client(id);
    int active = s->is_active;

    int radius = s->is_maximized ? 0 : 11;
    gfx_draw_shadow(f.x, f.y, f.w, f.h);
    cv_round_fill(c, f.x, f.y, f.w, f.h, radius,
                  active ? COL_ACCENT_DK : COL_BORDER);
    cv_round_gradient_top(c, f.x + BORDER, f.y + BORDER,
                          f.w - 2 * BORDER, TITLE_H - BORDER,
                          radius > 0 ? radius - 1 : 0,
                          active ? COL_TITLE_A_TOP : COL_TITLE_I_TOP,
                          active ? COL_TITLE_A_BOT : COL_TITLE_I_BOT);
    draw_title_text(c, s->title, f.x + 10, f.y + (TITLE_H - 16) / 2 + 1,
                    f.w - 3 * BTN_W - 20, active ? COL_TEXT : COL_TEXT_DIM);
    draw_win_buttons(c, id);

    int client_radius = radius > 0 ? radius - 1 : 0;
    cv_round_fill(c, cl.x, cl.y, cl.w, cl.h, client_radius, s->bg_color);
    cv_fill(c, cl.x, cl.y, cl.w,
            imin(cl.h, client_radius), s->bg_color);
    cv_blit_rounded_bottom(c, s->surface, SURF_PITCH,
                           imin(cl.w, s->width), imin(cl.h, s->height),
                           cl.x, cl.y, client_radius);
}

static void draw_taskbar(GCanvas *c) {
    GRect tb = taskbar_rect();
    cv_round_fill(c, tb.x, tb.y, tb.w, tb.h, 14, COL_TB_BOT);
    cv_fill(c, tb.x + 14, tb.y, tb.w - 28, 1, COL_BORDER);

    GRect st = start_rect();
    int st_hover = (g_hover.kind == GH_START);
    cv_round_fill(c, st.x, st.y, st.w, st.h, 8,
                  (st_hover || g_start_open) ? COL_ACCENT : COL_ACCENT_DK);
    cv_text(c, "VeloOS", st.x + (st.w - 6 * 8) / 2, st.y + (st.h - 16) / 2, COL_TEXT, 0, 1);

    for (int i = 0; i < DOCK_APP_COUNT; i++) {
        GRect b = {
            START_W + 16 + i * (DOCK_BTN_W + DOCK_BTN_GAP),
            g_height - TASKBAR_H + 5,
            DOCK_BTN_W,
            TASKBAR_H - 10
        };
        int hover = (g_hover.kind == GH_DOCK_APP && g_hover.id == i);
        cv_round_fill(c, b.x, b.y, b.w, b.h, 7,
                      hover ? COL_TITLE_A_BOT : COL_TB_TOP);
        cv_text(c, g_dock_labels[i],
                b.x + (b.w - (int)strlen(g_dock_labels[i]) * 8) / 2,
                b.y + (b.h - 16) / 2, COL_TEXT, 0, 1);
    }

    int ids[MAX_GFX_SURFACES];
    int n = live_windows(ids);
    for (int k = 0; k < n; k++) {
        const GfxSurface *s = &g_surface_pool[ids[k]];
        GRect b = taskbar_button_rect(k, n);
        int hover = (g_hover.kind == GH_TB_WIN && g_hover.id == ids[k]);
        UINT32 top = s->is_active ? COL_TITLE_A_TOP : (hover ? COL_TITLE_I_TOP : COL_TB_TOP);
        UINT32 bot = s->is_active ? COL_TITLE_A_BOT : (hover ? COL_TITLE_I_BOT : COL_TB_BOT);
        cv_round_fill(c, b.x, b.y, b.w, b.h, 7, s->is_active ? top : bot);
        if (s->is_active) cv_round_fill(c, b.x + 5, b.y + b.h - 3,
                                        b.w - 10, 2, 1, COL_ACCENT);
        draw_title_text(c, s->title, b.x + 8, b.y + (b.h - 16) / 2, b.w - 16,
                        s->is_minimized ? COL_TEXT_DIM : COL_TEXT);
        if (s->is_minimized) cv_fill(c, b.x + b.w / 2 - 6, b.y + b.h - 4, 12, 2, COL_TEXT_DIM);
    }
}

static void draw_menu(GCanvas *c) {
    if (!g_start_open || g_menu_n <= 0) return;
    GRect m = menu_rect();
    gfx_draw_shadow(m.x, m.y, m.w, m.h);
    cv_round_fill(c, m.x, m.y, m.w, m.h, 14, 0x00121B2B);
    cv_round_fill(c, m.x, m.y, 4, m.h, 2, COL_ACCENT);
    cv_text(c, "VeloOS", m.x + 20, m.y + 16, COL_TEXT, 0, FONT_SCALE_LARGE);
    cv_text(c, "Schnellzugriff", m.x + 22, m.y + 62, COL_TEXT_DIM, 0, 1);
    cv_text(c, "DESKTOP", m.x + m.w - 82, m.y + 25, COL_TEXT_DIM, 0, 1);
    cv_fill(c, m.x + 16, m.y + 88, m.w - 32, 1, COL_BORDER);

    static const UINT32 tile_colors[] = {
        0x000E7490, 0x004F46E5, 0x000F766E, 0x00B45309
    };
    static const char *tile_descriptions[] = {
        "Dateien und Ordner", "Im Internet surfen",
        "Befehle ausfuehren", "System einrichten"
    };
    for (int i = 0; i < g_menu_n; i++) {
        GRect it = menu_item_rect(i);
        int hover = g_hover.kind == GH_MENU_ITEM && g_hover.id == i;
        cv_round_fill(c, it.x, it.y, it.w, it.h, 9,
                      hover ? COL_TITLE_A_TOP : 0x00202C40);
        cv_round_fill(c, it.x + 12, it.y + 14, 42, 42, 9,
                      tile_colors[i % (sizeof(tile_colors) / sizeof(tile_colors[0]))]);
        char icon[2] = { g_menu[i].label[0], '\0' };
        cv_text(c, icon, it.x + 26, it.y + 25, COL_TEXT, 0, 1);
        draw_title_text(c, g_menu[i].label, it.x + 66, it.y + 16,
                        it.w - 76, COL_TEXT);
        draw_title_text(c, tile_descriptions[i % 4], it.x + 66, it.y + 40,
                        it.w - 76, COL_TEXT_DIM);
    }
    int footer_y = m.y + m.h - 34;
    cv_fill(c, m.x + 16, footer_y - 8, m.w - 32, 1, COL_BORDER);
    cv_text(c, "VeloOS Workstation", m.x + 20, footer_y, COL_TEXT_DIM, 0, 1);
}

void gfx_compositor_tick(void) {
    if (*(volatile int*)&g_intro_active || !g_master_buf) return;
    GCanvas c = master_canvas();

    if (g_active_tty != VELO_DESKTOP_TTY) {
        cv_fill(&c, 0, 0, c.w, c.h, 0x000B1220);
        for (int z = 0; z < g_z_count; z++) {
            int id = g_z_order[z];
            if (!surf_valid(id) || g_surface_pool[id].is_minimized ||
                g_surface_pool[id].tty_id != g_active_tty) continue;
            draw_window(&c, id);
        }
        return;
    }

    int desktop_id = -1;
    for (int i = 0; i < MAX_GFX_SURFACES; i++) {
        if (surf_valid(i) && g_surface_pool[i].tty_id == g_active_tty &&
            strcmp(g_surface_pool[i].title, "Desktop") == 0) {
            desktop_id = i;
            break;
        }
    }

    if (desktop_id >= 0) {
        GfxSurface *d = &g_surface_pool[desktop_id];
        draw_wallpaper(&c);
        int dx, dy, dw, dh;
        fit_viewport(d->width, d->height, &dx, &dy, &dw, &dh);
        if (g_desktop_ready) {
            cv_blit_scaled(&c, d->surface, SURF_PITCH, d->width, d->height,
                           dx, dy, dw, dh);
        } else {
            cv_blit_scaled_nonblack(&c, d->surface, SURF_PITCH, d->width, d->height,
                                    dx, dy, dw, dh);
        }
    } else {
        draw_wallpaper(&c);
    }

    for (int z = 0; z < g_z_count; z++) {
        int id = g_z_order[z];
        if (!surf_valid(id) || g_surface_pool[id].is_minimized ||
            g_surface_pool[id].tty_id != g_active_tty) continue;
        if (id == desktop_id) continue;

        draw_window(&c, id);
    }

    if (kernel_tty_is_authenticated(VELO_DESKTOP_TTY) && g_desktop_ready) {
        draw_taskbar(&c);
        draw_menu(&c);
    } else {
        g_start_open = 0;
    }
}

void gfx_present_frame(void) {
    if (*(volatile int*)&g_intro_active) return;
    gfx_draw_cursor(g_mouse_x, g_mouse_y);
    gfx_swap();
}

static volatile int g_intro_skip = 0;
static int g_intro_phase = 0;

void gfx_intro_skip(void) { g_intro_skip = 1; }
int gfx_intro_is_active(void) { return *(volatile int*)&g_intro_active; }

static INT32  g_star_x[N_STARS], g_star_y[N_STARS];
static int    g_nx2[GFX_MAX_W];
static int16_t g_sin1k[1024];
static INT32  g_bang_a[N_BANG], g_bang_r[N_BANG];
static INT32  g_dp_x[N_DUST], g_dp_y[N_DUST], g_dp_z[N_DUST], g_dp_om[N_DUST];
static UINT8  g_dp_b[N_DUST];
static UINT32 *g_planet_sprite = NULL;

static inline int s1k(int a) { return g_sin1k[a & 1023]; }
static inline int c1k(int a) { return g_sin1k[(a + 256) & 1023]; }

static void intro_init_luts(void) {
    for (int i = 0; i < 1024; i++) {
        INT32 a = isin256(i / 4), b = isin256(i / 4 + 1);
        INT32 v = a + ((b - a) * (i & 3)) / 4;
        g_sin1k[i] = (int16_t)(((INT64)v * 256) / 32512);
    }
}

static int smooth(UINT32 t, UINT32 t0, UINT32 t1) {
    if (t <= t0) return 0;
    if (t >= t1) return 256;
    int p = (int)((t - t0) * 256 / (t1 - t0));
    return ((p * p >> 8) * (768 - 2 * p)) >> 8;
}

static int ramp(UINT32 t, UINT32 t0, UINT32 t1, int fade) {
    if (t < t0 || t >= t1) return 0;
    int a = (int)((t - t0) * 256 / (UINT32)fade);
    int b = (int)((t1 - t) * 256 / (UINT32)fade);
    return iclamp(imin(a, b), 0, 256);
}

static inline void plot_add(GCanvas *c, int x, int y, UINT32 col, int a) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h || a <= 0) return;
    UINT32 *p = &c->px[y * c->stride + x];
    *p = add_px(*p, col, a);
}

static void dot_add(GCanvas *c, int x, int y, int size, UINT32 col, int a) {
    if (size <= 1) { plot_add(c, x, y, col, a); return; }
    for (int j = 0; j < size; j++)
        for (int i = 0; i < size; i++) plot_add(c, x + i - size / 2, y + j - size / 2, col, a);
}

static void glow_disc(GCanvas *c, int cx, int cy, int R, UINT32 col, int a) {
    if (R < 1 || a <= 0) return;
    int R2 = R * R;
    int rinv = (1 << 24) / R2;
    int y0 = imax(0, cy - R), y1 = imin(c->h - 1, cy + R);
    int x0 = imax(0, cx - R), x1 = imin(c->w - 1, cx + R);
    for (int y = y0; y <= y1; y++) {
        int dy = y - cy;
        UINT32 *row = c->px + y * c->stride;
        for (int x = x0; x <= x1; x++) {
            int dx = x - cx;
            int f = R2 - dx * dx - dy * dy;
            if (f <= 0) continue;
            int fn = (f * rinv) >> 16;
            int aa = (fn * fn * a) >> 16;
            if (aa > 0) row[x] = add_px(row[x], col, aa);
        }
    }
}

static void ring_add(GCanvas *c, int cx, int cy, int Ro, int thick, UINT32 col, int a) {
    if (Ro < 1 || a <= 0) return;
    int Ri = imax(0, Ro - thick);
    int y0 = imax(0, cy - Ro), y1 = imin(c->h - 1, cy + Ro);
    for (int y = y0; y <= y1; y++) {
        int dy = y - cy;
        int xo = (int)isqrt64((UINT64)(Ro * Ro - dy * dy));
        int xi = (Ri * Ri > dy * dy) ? (int)isqrt64((UINT64)(Ri * Ri - dy * dy)) : 0;
        UINT32 *row = c->px + y * c->stride;
        for (int x = cx - xo; x <= cx - xi; x++) if (x >= 0 && x < c->w) row[x] = add_px(row[x], col, a);
        if (xi > 0) {
            for (int x = cx + xi; x <= cx + xo; x++) if (x >= 0 && x < c->w) row[x] = add_px(row[x], col, a);
        } else {
            for (int x = cx + 1; x <= cx + xo; x++) if (x >= 0 && x < c->w) row[x] = add_px(row[x], col, a);
        }
    }
}

static void add_fill(GCanvas *c, UINT32 col, int a) {
    if (a <= 0) return;
    for (int y = 0; y < c->h; y++) {
        UINT32 *row = c->px + y * c->stride;
        for (int x = 0; x < c->w; x++) row[x] = add_px(row[x], col, a);
    }
}

typedef struct { UINT32 ca, cb; int bands; int grs; } PStyle;

static const PStyle ST_JUPITER = { 0x00B07A55u, 0x00694536u, 5, 1 };
static const PStyle ST_PLANETS[N_PLANETS] = {
    { 0x00A09C96u, 0x00605C58u, 0, 0 },
    { 0x00E6CB8Au, 0x00B58A52u, 2, 0 },
    { 0x003B72D8u, 0x002E8B4Au, 0, 0 },
    { 0x00C65A3Cu, 0x008A3A22u, 1, 0 },
    { 0x00B07A55u, 0x00694536u, 5, 1 },
    { 0x00EAD6A4u, 0x00BFA070u, 4, 0 },
    { 0x0090DEE2u, 0x0074C4D0u, 1, 0 },
    { 0x004B70E0u, 0x003050B0u, 2, 0 },
};

static UINT32 shade_planet(int dx, int dy, int r, const PStyle *st) {
    const INT32 lx = -128, ly = -102, lz = 197;
    INT64 d2 = (INT64)dx * dx + (INT64)dy * dy;
    INT64 dist256 = (INT64)isqrt64((UINT64)d2 << 16);
    INT64 edge = (INT64)r * 256 + 256 - dist256;
    if (edge <= 0) return 0;
    int alpha = (int)(edge > 255 ? 255 : edge);

    INT64 nz2 = (INT64)r * r - d2;
    if (nz2 < 0) nz2 = 0;
    int nx = (dx * 256) / r, ny = (dy * 256) / r;
    int nz = (int)((INT64)isqrt64((UINT64)nz2 << 16) / r);
    int lam = (nx * lx + ny * ly + nz * lz) >> 8;
    if (lam < 0) lam = 0;
    int light = 36 + ((lam * 220) >> 8);

    int m = 128;
    if (st->bands) {
        int idx = (dy * 128 * st->bands) / (2 * r);
        int band = (isin256(idx) + isin256(idx * 3 + dx / 6) / 3) >> 8;
        m = iclamp(128 + band, 0, 255);
    } else {
        m = iclamp(128 + (isin256((dx * 3 + dy * 2) * 256 / (2 * r)) >> 9), 0, 255);
    }
    UINT32 base = lerp_col(st->ca, st->cb, m);

    if (st->grs) {
        int gx = -r * 18 / 100, gy = r * 28 / 100, ea = r * 24 / 100, eb = r * 12 / 100;
        if (ea > 0 && eb > 0) {
            int ex = ((dx - gx) * 256) / ea, ey = ((dy - gy) * 256) / eb;
            int q = (ex * ex + ey * ey) >> 8;
            if (q < 256) base = lerp_col(base, 0x00B4482Fu, ((256 - q) * 3) / 4);
        }
    }

    int rim = 256 - nz;
    rim = (rim * rim) >> 8;
    int rr = ((int)((base >> 16) & 0xFF) * light >> 8) + ((0x38 * rim) >> 9);
    int gg = ((int)((base >> 8) & 0xFF) * light >> 8) + ((0xBD * rim) >> 9);
    int bb = ((int)(base & 0xFF) * light >> 8) + ((0xF8 * rim) >> 9);
    return ((UINT32)alpha << 24) | ((UINT32)iclamp(rr, 0, 255) << 16) |
           ((UINT32)iclamp(gg, 0, 255) << 8) | (UINT32)iclamp(bb, 0, 255);
}

static void intro_build_jupiter(int pr) {
    if (!g_planet_sprite) return;
    const int D = 2 * pr + 2;
    for (int py = 0; py < D; py++)
        for (int px = 0; px < D; px++)
            g_planet_sprite[py * D + px] = shade_planet(px - pr, py - pr, pr, &ST_JUPITER);
}

static void draw_ball(GCanvas *c, int cx, int cy, int r, const PStyle *st, int a) {
    if (r < 1 || a <= 0) return;
    if (r <= 1) { dot_add(c, cx, cy, 2, st->ca, a); return; }
    for (int dy = -r - 1; dy <= r + 1; dy++) {
        int y = cy + dy;
        if (y < 0 || y >= c->h) continue;
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            int x = cx + dx;
            if (x < 0 || x >= c->w) continue;
            UINT32 s = shade_planet(dx, dy, r, st);
            int al = (int)(s >> 24);
            if (!al) continue;
            UINT32 *d = &c->px[y * c->stride + x];
            *d = blend_px(*d, s & 0x00FFFFFFu, (al * a) >> 8);
        }
    }
}

static void blit_jupiter(GCanvas *c, int pr_src, int cx, int cy, int Rd, int a) {
    if (!g_planet_sprite || Rd < 1 || a <= 0) return;
    const int D = 2 * pr_src + 2;
    int scale = (pr_src * 256) / Rd;
    int y0 = imax(0, cy - Rd - 1), y1 = imin(c->h - 1, cy + Rd + 1);
    int x0 = imax(0, cx - Rd - 1), x1 = imin(c->w - 1, cx + Rd + 1);
    for (int y = y0; y <= y1; y++) {
        int sy = (((y - cy) * scale) >> 8) + pr_src;
        if (sy < 0 || sy >= D) continue;
        UINT32 *row = c->px + y * c->stride;
        for (int x = x0; x <= x1; x++) {
            int sx = (((x - cx) * scale) >> 8) + pr_src;
            if (sx < 0 || sx >= D) continue;
            UINT32 s = g_planet_sprite[sy * D + sx];
            int al = (int)(s >> 24);
            if (!al) continue;
            row[x] = blend_px(row[x], s & 0x00FFFFFFu, (al * a) >> 8);
        }
    }
}

static void intro_build_background(void) {
    if (!g_wallpaper_scaled) return;
    const UINT32 c_center = 0x000B1D3Cu, c_edge = 0x0001030Au;
    int cx = g_width / 2, cy = g_height * 45 / 100;
    for (int x = 0; x < g_width; x++) {
        int nx = ((x - cx) * 256) / imax(1, g_width / 2);
        g_nx2[x] = (nx * nx) >> 8;
    }
    for (int y = 0; y < g_height; y++) {
        int ny = ((y - cy) * 256) / imax(1, g_height / 2);
        int ny2 = (ny * ny) >> 8;
        UINT32 *dst = g_wallpaper_scaled + y * g_stride;
        for (int x = 0; x < g_width; x++) {
            int t = (g_nx2[x] + ny2) >> 1;
            dst[x] = lerp_col(c_center, c_edge, imin(t, 256));
        }
    }
    g_wallpaper_cached = 0;
}

static void intro_copy_bg(GCanvas *c, int f) {
    if (!g_wallpaper_scaled || f <= 0) { cv_fill(c, 0, 0, c->w, c->h, 0); return; }
    if (f >= 256) { cv_blit(c, g_wallpaper_scaled, g_stride, g_width, g_height, 0, 0); return; }
    for (int y = 0; y < c->h; y++) {
        const UINT32 *s = g_wallpaper_scaled + y * g_stride;
        UINT32 *d = c->px + y * c->stride;
        for (int x = 0; x < c->w; x++) {
            UINT32 p = s[x];
            d[x] = (((((p >> 16) & 0xFF) * (UINT32)f) >> 8) << 16) |
                   (((((p >> 8) & 0xFF) * (UINT32)f) >> 8) << 8) |
                   ((((p & 0xFF) * (UINT32)f) >> 8));
        }
    }
}

static void intro_init_stars(void) {
    gfx_srand(0xC0FFEEu);
    for (int i = 0; i < N_STARS; i++) {
        g_star_x[i] = gfx_rand() % imax(1, g_width);
        g_star_y[i] = gfx_rand() % imax(1, g_height);
    }
}

static void intro_draw_stars(GCanvas *c, UINT32 t, int a) {
    if (a <= 0) return;
    for (int i = 0; i < N_STARS; i++) {
        int layer = i % 3;
        int speed = 8 + layer * 22;
        int x = (int)(((UINT32)g_star_x[i] + (t * (UINT32)speed) / 1000u) % (UINT32)g_width);
        int tw = isin256((int)(t / 9) + i * 37) >> 8;
        int br = iclamp(100 + layer * 55 + tw / 3, 0, 255);
        br = (br * a) >> 8;
        UINT32 col = ((UINT32)br << 16) | ((UINT32)br << 8) | (UINT32)iclamp(br + 30, 0, 255);
        if (layer == 2) cv_fill(c, x, g_star_y[i], 2, 2, col);
        else cv_put(c, x, g_star_y[i], col);
    }
}

static void intro_init_bang(int U) {
    gfx_srand(0xB16BAAu);
    for (int i = 0; i < N_BANG; i++) {
        g_bang_a[i] = gfx_rand() & 1023;
        int v = 180 + (gfx_rand() % 700);
        g_bang_r[i] = U * v / 1000;
    }
}

static void intro_act_bang(GCanvas *c, UINT32 t, int U, int a) {
    int cx = g_width / 2, cy = g_height / 2;
    if (t < T_FLASH) {
        int p = (int)(t * 256 / T_FLASH);
        int pulse = 200 + (isin256((int)(t / 4)) >> 9);
        glow_disc(c, cx, cy, U / 60 + (U / 30 * p >> 8), 0x00FFF4E0u, (p * pulse >> 8) * a >> 8);
        dot_add(c, cx, cy, 3, 0x00FFFFFFu, p * a >> 8);
        return;
    }
    UINT32 u = t - T_FLASH;
    int fi = 256 - iclamp((int)(u * 256 / 1300), 0, 256);
    fi = (fi * fi) >> 8;
    add_fill(c, 0x00FFE8C0u, (fi * 200 >> 8) * a >> 8);
    glow_disc(c, cx, cy, imin(U * 75 / 100, U / 5 + (U / 2 * fi >> 8)), 0x00FFF0D8u, fi * a >> 8);
    glow_disc(c, cx, cy, U / 3, 0x00FF8A40u, ((fi / 2) + 30 * (256 - iclamp((int)(u * 256 / 2200), 0, 256)) / 256) * a >> 8);

    int pw = iclamp((int)(u * 256 / 2000), 0, 256);
    int e = 256 - (((256 - pw) * (256 - pw)) >> 8);
    int Rw = (U * 85 / 100) * e >> 8;
    int wa = (256 - pw);
    ring_add(c, cx, cy, Rw, 3 + (int)(u / 120), 0x00FFC890u, (wa * 90 >> 8) * a >> 8);
    ring_add(c, cx, cy, Rw - 6, 2, 0x00FFFFFFu, (wa * 60 >> 8) * a >> 8);

    for (int i = 0; i < N_BANG; i++) {
        int pf = iclamp((int)(u * 256 / (1700 + (i & 7) * 60)), 0, 256);
        int ee = 256 - (((256 - pf) * (256 - pf)) >> 8);
        int rr = (g_bang_r[i] * ee) >> 8;
        int x = cx + ((c1k(g_bang_a[i]) * rr) >> 8);
        int y = cy + ((s1k(g_bang_a[i]) * rr) >> 8);
        UINT32 col = (pf < 110) ? lerp_col(0x00FFFFFFu, 0x00FFC060u, pf * 256 / 110)
                                : lerp_col(0x00FFC060u, 0x00C03018u, (pf - 110) * 256 / 146);
        int al = ((256 - (pf * 3 / 4)) * a) >> 8;
        dot_add(c, x, y, pf < 60 ? 2 : 1, col, al);
    }
}

typedef struct { int cx, cy, qx, qy, zoom; } GProj;
static inline int pj_x(const GProj *p, int xs) { return p->cx + (((xs - p->qx) * p->zoom) >> 8); }
static inline int pj_y(const GProj *p, int ys) { return p->cy + (((ys - p->qy) * p->zoom) >> 8); }

typedef struct { int ao, rb, rate, ph; } PlanetOrbit;
static const PlanetOrbit g_orbit[N_PLANETS] = {
    {  70,  3, 200, 100 }, { 105,  5, 136, 700 }, { 145,  5, 104, 300 }, { 190,  4,  76, 900 },
    { 290, 22,  40, 500 }, { 370, 18,  24,  50 }, { 445, 11,  16, 800 }, { 510, 11,  12, 250 },
};

static void intro_init_dust(int U) {
    gfx_srand(0x5EED5u);
    int Rn = U * 45 / 100;
    for (int i = 0; i < N_DUST; i++) {
        int x, y, z;
        do {
            x = (gfx_rand() % (2 * Rn + 1)) - Rn;
            y = (gfx_rand() % (2 * Rn + 1)) - Rn;
            z = (gfx_rand() % (2 * Rn + 1)) - Rn;
        } while ((INT64)x * x + (INT64)y * y + (INT64)z * z > (INT64)Rn * Rn);
        g_dp_x[i] = x; g_dp_y[i] = y; g_dp_z[i] = z;
        int rho = (int)isqrt64((UINT64)((INT64)x * x + (INT64)y * y));
        if (rho < Rn / 12) rho = Rn / 12;
        int ratio = (Rn * 256) / rho;
        int r15 = (ratio * (int)isqrt64((UINT64)ratio << 8)) >> 8;
        int rate = iclamp((160 * r15) >> 8, 16, 700);
        g_dp_om[i] = rate * 65;
        g_dp_b[i] = (UINT8)(100 + gfx_rand() % 150);
    }
}

static void jupiter_rel(UINT32 t, int U, int *x, int *y) {
    int a = (g_orbit[4].ph + (int)((g_orbit[4].rate * t) / 1000));
    int R = U * g_orbit[4].ao / 1000;
    *x = (c1k(a) * R) >> 8;
    *y = ((s1k(a) * R) >> 8) * TCOS_SYS >> 8;
}

static void draw_sun(GCanvas *c, const GProj *p, int U, int g, int a) {
    int sx = pj_x(p, 0), sy = pj_y(p, 0);
    int R1 = ((U * (20 + 80 * g / 256) / 1000) * p->zoom) >> 8;
    int R2 = ((U * (10 + 36 * g / 256) / 1000) * p->zoom) >> 8;
    int R3 = ((U * (3 + 10 * g / 256) / 1000) * p->zoom) >> 8;
    if (R1 > U * 2) return;
    glow_disc(c, sx, sy, R1, 0x00FF9A40u, (60 + 40 * g / 256) * a >> 8);
    glow_disc(c, sx, sy, R2, 0x00FFD890u, (130 + 60 * g / 256) * a >> 8);
    glow_disc(c, sx, sy, R3, 0x00FFFFFFu, 230 * a >> 8);
}

static void draw_dust(GCanvas *c, const GProj *p, UINT32 t, int U, int s, int tcos, int tsin, int a) {
    if (a <= 0) return;
    int kr = 256 - ((s * 90) >> 8);
    int kz = 256 - ((s * 240) >> 8);
    for (int i = 0; i < N_DUST; i++) {
        int ang = (int)(((UINT32)g_dp_om[i] * t) >> 16);
        int ca = c1k(ang), sa = s1k(ang);
        int x = (g_dp_x[i] * ca - g_dp_y[i] * sa) >> 8;
        int y = (g_dp_x[i] * sa + g_dp_y[i] * ca) >> 8;
        x = (x * kr) >> 8; y = (y * kr) >> 8;
        int z = (g_dp_z[i] * kz) >> 8;
        int ys = (y * tcos + z * tsin) >> 8;
        int px = pj_x(p, x), py = pj_y(p, ys);
        UINT32 col = (i % 3 == 0) ? 0x007AA8FFu : ((i % 3 == 1) ? 0x00D2B48Cu : 0x00B88A6Au);
        plot_add(c, px, py, col, (g_dp_b[i] * a) >> 8);
    }
    (void)U;
}

static void draw_nebula_blobs(GCanvas *c, const GProj *p, UINT32 t, int U, int s, int a) {
    if (a <= 0) return;
    static const UINT32 cols[6] = { 0x00503C9Cu, 0x002C5AA8u, 0x00A0502Cu, 0x0040288Cu, 0x00305C9Cu, 0x008C3C48u };
    for (int i = 0; i < 6; i++) {
        int ang = (int)(((UINT32)g_dp_om[i] * t) >> 16);
        int x = (g_dp_x[i] * c1k(ang) - g_dp_y[i] * s1k(ang)) >> 8;
        int y = (g_dp_x[i] * s1k(ang) + g_dp_y[i] * c1k(ang)) >> 8;
        int k = 256 - ((s * 120) >> 8);
        glow_disc(c, pj_x(p, x * k >> 8), pj_y(p, y * k >> 8), U * 26 / 100, cols[i], (22 * a) >> 8);
    }
}

static void draw_orbits(GCanvas *c, const GProj *p, int U, int a) {
    for (int k = 0; k < N_PLANETS; k++) {
        int R = U * g_orbit[k].ao / 1000;
        for (int j = 0; j < 512; j++) {
            int ang = j * 2;
            int x = (c1k(ang) * R) >> 8;
            int y = ((s1k(ang) * R) >> 8) * TCOS_SYS >> 8;
            plot_add(c, pj_x(p, x), pj_y(p, y), 0x005577AAu, (46 * a) >> 8);
        }
    }
}

static void draw_planets(GCanvas *c, const GProj *p, UINT32 t, int U, int pass, int pr_sprite, int a) {
    for (int k = 0; k < N_PLANETS; k++) {
        int tk = T_PLANETS_START + k * 230;
        int gk = smooth(t, (UINT32)tk, (UINT32)tk + 600);
        if (gk <= 0) continue;
        int ang = g_orbit[k].ph + (int)((g_orbit[k].rate * t) / 1000);
        int R = U * g_orbit[k].ao / 1000;
        int xs = (c1k(ang) * R) >> 8;
        int ys = ((s1k(ang) * R) >> 8) * TCOS_SYS >> 8;
        if ((ys < 0) != (pass == 0)) continue;
        int rb = ((U * g_orbit[k].rb / 1000) * p->zoom >> 8) * gk >> 8;
        int px = pj_x(p, xs), py = pj_y(p, ys);
        if (rb < 1) { if (gk > 20) dot_add(c, px, py, 2, 0x00FFFFFFu, gk * a >> 8); continue; }
        if (k == 5 && rb < 90) {
            for (int j = 0; j < 256; j++) {
                int an = j * 4;
                for (int rr = 15; rr <= 22; rr += 7) {
                    int rx = rb * rr / 10;
                    plot_add(c, px + ((c1k(an) * rx) >> 8), py + ((((s1k(an) * rx) >> 8) * 70) >> 8), 0x00C8B48Cu, 150 * a >> 8);
                }
            }
        }
        if (k == 4 && rb >= 70) blit_jupiter(c, pr_sprite, px, py, rb, a);
        else if (rb < 90 && k != 4) draw_ball(c, px, py, rb, &ST_PLANETS[k], a);
        else if (rb < 70) draw_ball(c, px, py, rb, &ST_PLANETS[k], a);
    }
}

static void draw_moons(GCanvas *c, UINT32 t, int U, int cx, int cy, int R, int pass, int a) {
    static const PStyle ms[4] = {
        { 0x00E5D27Au, 0x00B89A40u, 0, 0 }, { 0x00D8CFC0u, 0x00A89880u, 0, 0 },
        { 0x009A8F82u, 0x006C6258u, 0, 0 }, { 0x006C6258u, 0x00463C34u, 0, 0 } };
    static const int msz[4] = { 9, 8, 12, 11 };
    static const int fr[4] = { 145, 180, 230, 290 }, rate[4] = { 150, 75, 38, 16 }, ph[4] = { 90, 400, 700, 200 };
    for (int k = 0; k < 4; k++) {
        int ang = ph[k] + (int)((rate[k] * t) / 1000);
        int rx = R * fr[k] / 100;
        int x = cx + ((c1k(ang) * rx) >> 8);
        int y = cy + ((((s1k(ang) * rx) >> 8) * 56) >> 8);
        int behind = (s1k(ang) < 0);
        if (behind != (pass == 0)) continue;
        draw_ball(c, x, y, imax(4, U * msz[k] / 1000), &ms[k], a);
    }
}

static void intro_caption(GCanvas *c, const char *small, const char *main, int a, int sscale, int mscale) {
    if (a <= 0) return;
    int cx = g_width / 2, y = g_height * 87 / 100;
    UINT32 dark = 0x00050B1Au;
    int w = gfx_strlen(small) * 8 * sscale;
    cv_text(c, small, cx - w / 2, y, lerp_col(dark, COL_TEXT_DIM, a), 0, sscale);
    w = gfx_strlen(main) * 8 * mscale;
    cv_text(c, main, cx - w / 2, y + 16 * sscale + 10, lerp_col(dark, COL_TEXT, a), 0, mscale);
}

static void intro_fade(GCanvas *c, int f) {
    for (int y = 0; y < c->h; y++) {
        UINT32 *row = c->px + y * c->stride;
        for (int x = 0; x < c->w; x++) {
            UINT32 p = row[x];
            UINT32 r = (((p >> 16) & 0xFF) * (UINT32)f) >> 8;
            UINT32 g = (((p >> 8) & 0xFF) * (UINT32)f) >> 8;
            UINT32 b = ((p & 0xFF) * (UINT32)f) >> 8;
            row[x] = (r << 16) | (g << 8) | b;
        }
    }
}

static void intro_draw_v(GCanvas *c, int cx, int top, int S, int rows, int grow, int a) {
    int half = S * 60 / 100, thick = S * 30 / 100;
    for (int r = 0; r < rows && r < S; r++) {
        int xl = cx - half + (half * r) / S;
        int xr = cx + half - (half * r) / S;
        UINT32 col = lerp_col(COL_ACCENT, COL_ACCENT_DK, (r * 256) / S);
        int y = top + r;
        cv_fill_alpha(c, xl - grow, y, thick + 2 * grow, 1, col, a);
        cv_fill_alpha(c, xr - thick - grow, y, thick + 2 * grow, 1, col, a);
    }
}

static void intro_text_centered(GCanvas *c, const char *s, int cx, int y, UINT32 col, int scale) {
    int w = gfx_strlen(s) * 8 * scale;
    cv_text(c, s, cx - w / 2, y, col, 0, scale);
}

static void intro_poll_escape(void) {
#ifndef GFX_HOST_TEST
    if ((gfx_inb(0x64) & 0x01) && !(gfx_inb(0x64) & 0x20)) {
        UINT8 sc = gfx_inb(0x60);
        if (sc == 0x01 || sc == 0x76) g_intro_skip = 1;
    }
#endif
}

static int lerp_i(int a, int b, int t256) { return a + (((b - a) * t256) >> 8); }

void gfx_play_boot_intro(void) {
    if (!g_fb || !g_master_buf || !g_wallpaper_scaled) return;
    if (!g_tsc_hz) g_tsc_hz = calibrate_tsc();

    UINTN sprite_dim = 2 * PLANET_RMAX + 2;
    UINTN sprite_pages = (sprite_dim * sprite_dim * sizeof(UINT32) + PAGE_SIZE - 1) / PAGE_SIZE;
    g_planet_sprite = (UINT32 *)pmm_alloc_contiguous_low(sprite_pages);
    if (!g_planet_sprite) return;

    g_intro_active = 1;
    g_intro_skip = 0;
    g_intro_phase = 0;

    GCanvas c = master_canvas();
    const int W = g_width, H = g_height;
    const int U = imin(W, H);
    const int cxm = W / 2, cym = H / 2;
    const int R4 = iclamp(U * 30 / 100, 40, PLANET_RMAX);
    const int pr_small = imin(U / 5, R4);
    const int S = imax(48, H / 6);
    const int tscale = iclamp(H / 270, 2, 6);
    const int sscale = (H >= 1000) ? 2 : 1;
    const int logo_top = H / 2 - S - S / 5;
    const int title_y = logo_top + S + S / 3;
    const int sub_y = title_y + 16 * tscale + 14 * sscale;
    const int bar_w = imax(160, W / 4);
    const int bar_h = imax(3, H / 270);
    const int bar_y = sub_y + 16 * sscale + 18;
    const int rJ0 = imax(2, U * g_orbit[4].rb / 1000);
    const int zmax = (256 * R4) / rJ0;

    intro_init_luts();
    intro_build_background();
    intro_build_jupiter(R4);
    intro_init_stars();
    intro_init_bang(U);
    intro_init_dust(U);

    UINT64 t_start = now_ms();
    UINT64 last = t_start;
    UINT32 out_start = T_OUT_START;

    for (;;) {
        UINT64 now = now_ms();
        if (now - last < INTRO_FRAME_MS) { __asm__ volatile("pause"); continue; }
        last = now;
        UINT32 t = (UINT32)(now - t_start);

        intro_poll_escape();
        if ((g_intro_skip || !*(volatile int*)&g_intro_active) && t < out_start) out_start = t;
        if (t >= out_start + INTRO_FADE_OUT_MS) break;

        g_intro_phase = t < T_A2_START ? 0 : (t < T_A3_START ? 1 : (t < T_A4_START ? 2 : (t < T_MOVE_START ? 3 : 4)));

        intro_copy_bg(&c, smooth(t, 4000, 5200));
        intro_draw_stars(&c, t, smooth(t, 4400, 5400));

        if (t < 2400) {
            int a1 = 256 - smooth(t, 1600, 2400);
            intro_act_bang(&c, t, U, a1);
        }

        if (t >= T_A2_START && t < T_A4_START) {
            int s = smooth(t, T_COLLAPSE_START, T_COLLAPSE_END);
            int tcos = 240 - ((152 * s) >> 8), tsin = 90 + ((150 * s) >> 8);
            int a2 = smooth(t, T_A2_START, 2600);
            int pw = smooth(t, T_PAN_START, T_PAN_END);
            int zw = smooth(t, T_ZOOM_START, T_ZOOM_END);
            int jx, jy;
            jupiter_rel(t, U, &jx, &jy);
            GProj p;
            p.cx = cxm; p.cy = cym;
            p.qx = (jx * pw) >> 8; p.qy = (jy * pw) >> 8;
            p.zoom = 256 + (((zmax - 256) * ((zw * zw) >> 8)) >> 8);

            draw_nebula_blobs(&c, &p, t, U, s, (a2 * (256 - smooth(t, 3000, T_COLLAPSE_END))) >> 8);
            draw_dust(&c, &p, t, U, s, tcos, tsin, (a2 * (256 - smooth(t, 5600, 6800))) >> 8);
            if (t >= T_PLANETS_START) {
                int oa = (smooth(t, T_PLANETS_START, T_PLANETS_START + 800) * (256 - smooth(t, T_PAN_END, T_ZOOM_START + 600))) >> 8;
                draw_orbits(&c, &p, U, oa);
            }
            draw_planets(&c, &p, t, U, 0, R4, 256);
            draw_sun(&c, &p, U, smooth(t, 2600, T_COLLAPSE_END), (a2 * (256 - smooth(t, T_ZOOM_START, 8000))) >> 8);
            draw_planets(&c, &p, t, U, 1, R4, 256);
        }

        if (t >= T_A4_START) {
            int Rt = R4 + R4 * (int)(t - T_A4_START) / 50000;
            int sm = smooth(t, T_MOVE_START, T_MOVE_END);
            int drift = (t > T_MOVE_END) ? (int)((t - T_MOVE_END) / 90) : 0;
            int cj = lerp_i(cxm, W * 82 / 100, sm) - drift;
            int cyj = lerp_i(cym, H * 68 / 100, sm);
            int Rj = lerp_i(Rt, pr_small, sm);
            int am = (smooth(t, 8400, 9000) * (256 - smooth(t, T_MOVE_START, T_MOVE_START + 500))) >> 8;
            draw_moons(&c, t, U, cj, cyj, Rj, 0, am);
            blit_jupiter(&c, R4, cj, cyj, Rj, 256);
            draw_moons(&c, t, U, cj, cyj, Rj, 1, am);
        }

        if (t > T_LOGO_START) {
            int p = iclamp((int)((t - T_LOGO_START) * 256 / 1000), 0, 256);
            int e = 256 - (((256 - p) * (256 - p)) >> 8);
            int rows = (S * e) / 256;
            int pulse = 200 + (isin256((int)(t / 7)) >> 8) / 3;
            for (int g = 6; g >= 1; g--)
                intro_draw_v(&c, cxm, logo_top, S, rows, g * (S / 28 + 1), ((e * pulse) >> 8) / (4 * g + 1));
            intro_draw_v(&c, cxm, logo_top, S, rows, 0, 256);
        }

        if (t >= T_TITLE_START) {
            static const char title[] = "VeloOS";
            int n = iclamp((int)((t - T_TITLE_START) / 170) + 1, 0, 6);
            char buf[8];
            for (int i = 0; i < n; i++) buf[i] = title[i];
            buf[n] = '\0';
            cv_text(&c, buf, cxm - (6 * 8 * tscale) / 2, title_y, COL_TEXT, 0, tscale);
        }

        if (t >= T_SUB_START) {
            char sub[32];
            static const char base[] = "Initializing kernel";
            int i = 0;
            for (; base[i]; i++) sub[i] = base[i];
            int dots = (int)((t / 350) % 4);
            for (int d = 0; d < 3; d++) sub[i + d] = (d < dots) ? '.' : ' ';
            sub[i + 3] = '\0';
            intro_text_centered(&c, sub, cxm, sub_y, COL_TEXT_DIM, sscale);
        }
        if (t >= T_BAR_START) {
            UINT32 span = (out_start > T_BAR_START + 400) ? out_start - T_BAR_START - 200 : 1;
            int prog = iclamp((int)((t - T_BAR_START) * 256 / span), 0, 256);
            int bx = cxm - bar_w / 2;
            cv_fill(&c, bx, bar_y, bar_w, bar_h, COL_TB_TOP);
            cv_gradient(&c, bx, bar_y, (bar_w * prog) / 256, bar_h, COL_ACCENT, COL_ACCENT_DK);
        }

        intro_caption(&c, "13.8 billion years ago", "The Big Bang", ramp(t, 1100, 2300, 350), sscale, sscale + 1);
        intro_caption(&c, "4.6 billion years ago", "A cloud of gas and dust collapses", ramp(t, 2300, 4300, 400), sscale, sscale + 1);
        intro_caption(&c, "Millions of years later", "The Solar System takes shape", ramp(t, 4800, 7000, 400), sscale, sscale + 1);
        intro_caption(&c, "The giant", "Jupiter", ramp(t, 8400, 9900, 400), sscale, sscale + 1);

        int f = 256;
        if (t < INTRO_FADE_IN_MS) f = (int)(t * 256 / INTRO_FADE_IN_MS);
        else if (t >= out_start) f = 256 - (int)((t - out_start) * 256 / INTRO_FADE_OUT_MS);
        if (f < 256) intro_fade(&c, iclamp(f, 0, 256));

        gfx_swap();
    }

    pmm_free_contiguous(g_planet_sprite, sprite_pages);
    g_planet_sprite = NULL;

    g_intro_active = 0;
    g_wallpaper_cached = 0;
    gfx_clear(0xFF000000);
    gfx_swap();
}