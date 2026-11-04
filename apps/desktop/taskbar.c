#include "desktop.h"
#include <user.h>
#include <stdio.h>
#include <velo/syscall.h>

static void draw_round_rect(int win_id, int x, int y, int w, int h,
                            int radius, UINT32 color) {
    for (int row = 0; row < h; row++) {
        int edge_y = row < radius ? radius - row - 1 :
                     (row >= h - radius ? row - (h - radius) : -1);
        int inset = 0;
        if (edge_y >= 0) {
            while (inset < radius &&
                   inset * inset + edge_y * edge_y > radius * radius) inset++;
        }
        velo_draw_rect_col(win_id, x + inset, y + row, w - inset * 2, 1, color);
    }
}

void taskbar_render(int win_id, int w, int h) {
    (void)h;
    static const char *weekdays[] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
    };
    static const char *months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    draw_round_rect(win_id, 12, 8, w - 24, 34, 12, 0x00101828);
    draw_round_rect(win_id, 22, 17, 16, 16, 4, 0x0038BDF8);
    velo_draw_text_col(win_id, "V", 27, 17, 0x00FFFFFF);
    velo_draw_text_col(win_id, "Activities", 46, 18, 0x00F1F5F9);

    VeloDateTime now;
    char clock_label[40] = "--:--";
    if (velo_get_datetime(&now) == 0) {
        snprintf(clock_label, sizeof(clock_label), "%s %s %02u %02u:%02u",
                 weekdays[now.weekday % 7], months[(now.month - 1) % 12],
                 now.day, now.hour, now.minute);
    }
    draw_round_rect(win_id, w / 2 - 82, 13, 164, 24, 8, 0x00202D3C);
    velo_draw_text_col(win_id, clock_label, w / 2 - 64, 18, 0x00F1F5F9);
    velo_draw_text_col(win_id, "VeloOS", w - 82, 18, 0x00CBD5E1);
}