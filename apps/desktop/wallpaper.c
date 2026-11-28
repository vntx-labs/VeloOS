#include "desktop.h"
#include <user.h>

void wallpaper_init(void) {}

static int wave_sample(int x, int phase) {
    static const int samples[16] = {
        0, 383, 707, 924, 1000, 924, 707, 383,
        0, -383, -707, -924, -1000, -924, -707, -383
    };
    int p = (x * 1024 / 1000 + phase) & 1023;
    int index = p >> 6;
    int fraction = p & 63;
    int first = samples[index];
    int second = samples[(index + 1) & 15];
    return first + (second - first) * fraction / 64;
}

static void draw_ribbon(int win_id, int w, int h, int base, int amplitude,
                        int thickness, int phase, UINT32 top, UINT32 bottom) {
    int step = w / 80;
    if (step < 8) step = 8;
    for (int x = 0; x < w; x += step) {
        int width = step + 1;
        if (x + width > w) width = w - x;
        int y = base + wave_sample(x * 1000 / w, phase) * amplitude / 1000;
        int top_y = y - thickness / 2;
        if (top_y < 0) top_y = 0;
        int draw_height = thickness;
        if (top_y + draw_height > h) draw_height = h - top_y;
        if (draw_height > 0) {
            velo_draw_gradient(win_id, x, top_y, width, draw_height, top, bottom);
        }
    }
}

void wallpaper_render(int win_id, int w, int h) {
    velo_draw_gradient(win_id, 0, 0, w, h, 0x00152642, 0x00040913);

    int scale = h / 900;
    if (scale < 1) scale = 1;
    draw_ribbon(win_id, w, h, h * 62 / 100, h * 19 / 100,
                108 * scale, 0, 0x00143B58, 0x0009253C);
    draw_ribbon(win_id, w, h, h * 66 / 100, h * 15 / 100,
                64 * scale, 144, 0x00204874, 0x00102650);
    draw_ribbon(win_id, w, h, h * 71 / 100, h * 10 / 100,
                20 * scale, 288, 0x0045C3D7, 0x001A639E);

    velo_draw_gradient(win_id, 0, h * 91 / 100, w, h / 10 + 1,
                       0x0010263C, 0x00050A14);
}