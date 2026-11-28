#include "desktop.h"
#include <user.h>
#include <velo/syscall.h>
#include <velo/config.h>
#include <stddef.h>
#include <string.h>

int g_win_id = -1;
int g_screen_w = 1920;
int g_screen_h = 1080;
static int g_need_redraw = 1;
static int g_clock_poll = 0;
static int g_clock_year = -1, g_clock_month = -1, g_clock_day = -1;
static int g_clock_hour = -1, g_clock_minute = -1;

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

static void draw_avatar(int win_id, int center_x, int center_y) {
    int radius = 30;
    for (int row = -radius; row <= radius; row++) {
        int width = 0;
        while (width < radius &&
               width * width + row * row <= radius * radius) width++;
        velo_draw_gradient(win_id, center_x - width, center_y + row,
                           width * 2 + 1, 1, 0x0038BDF8, 0x001D4ED8);
    }
    velo_draw_text_scaled(win_id, "V", center_x - 8, center_y - 16,
                          0x00FFFFFF, 2);
}

static int login_screen(void) {
    char username[32] = "";
    char password[32] = "";
    int user_len = 0, pass_len = 0, focus = 0, failed = 0;
    VeloSysInfo info;
    if (velo_get_sysinfo(&info) == 0) {
        while (info.user_name[user_len] && user_len < 31) {
            username[user_len] = info.user_name[user_len];
            user_len++;
        }
        username[user_len] = '\0';
    }

    for (;;) {
        velo_draw_gradient(g_win_id, 0, 0, g_screen_w, g_screen_h,
                           0x00112A45, 0x00050B17);
        velo_draw_gradient(g_win_id, 0, 0, g_screen_w / 2, g_screen_h,
                           0x001B4264, 0x000A192B);

        int card_w = 460;
        int card_h = 456;
        int x = (g_screen_w - card_w) / 2;
        if (g_screen_w >= 1100) x = g_screen_w * 58 / 100 - card_w / 2;
        int y = (g_screen_h - card_h) / 2;
        if (y < 20) y = 20;

        if (g_screen_w >= 1100) {
            int brand_x = g_screen_w * 16 / 100;
            velo_draw_text_scaled(g_win_id, "VeloOS", brand_x, y + 120,
                                  0x00FFFFFF, 3);
            velo_draw_text_col(g_win_id, "Willkommen zurueck", brand_x, y + 188,
                               0x00D5E7F5);
            velo_draw_text_col(g_win_id, "Melde dich an, um deine Sitzung", brand_x,
                               y + 224, 0x0098B4CA);
            velo_draw_text_col(g_win_id, "sicher fortzusetzen.", brand_x, y + 248,
                               0x0098B4CA);
            velo_draw_rect_col(g_win_id, brand_x, y + 292, 72, 3, 0x0038BDF8);
            velo_draw_text_col(g_win_id, "TTY 1  |  GRAFISCHE SITZUNG", brand_x,
                               y + 316, 0x007A9AB5);
        }

        draw_round_rect(g_win_id, x + 6, y + 8, card_w, card_h, 20, 0x00030710);
        draw_round_rect(g_win_id, x, y, card_w, card_h, 20, 0x00152232);
        draw_round_rect(g_win_id, x + 1, y + 1, card_w - 2, 3, 1, 0x0038BDF8);
        draw_avatar(g_win_id, x + card_w / 2, y + 76);
        velo_draw_text_scaled(g_win_id, "Anmelden", x + 28, y + 124,
                              0x00FFFFFF, 2);
        velo_draw_text_col(g_win_id, "Mit deinem Setup-Konto fortfahren.",
                           x + 28, y + 162, 0x0094A3B8);

        velo_draw_text_col(g_win_id, "Benutzername", x + 28, y + 202, 0x00B4C4D5);
        draw_round_rect(g_win_id, x + 28, y + 222, 404, 40, 8,
                        focus == 0 ? 0x0038BDF8 : 0x00334155);
        draw_round_rect(g_win_id, x + 30, y + 224, 400, 36, 7, 0x000B1220);
        velo_draw_text_col(g_win_id, username, x + 42, y + 234, 0x00FFFFFF);

        velo_draw_text_col(g_win_id, "Passwort", x + 28, y + 278, 0x00B4C4D5);
        draw_round_rect(g_win_id, x + 28, y + 298, 404, 40, 8,
                        focus == 1 ? 0x0038BDF8 : 0x00334155);
        draw_round_rect(g_win_id, x + 30, y + 300, 400, 36, 7, 0x000B1220);
        char masked[32];
        for (int i = 0; i < pass_len; i++) masked[i] = '*';
        masked[pass_len] = '\0';
        velo_draw_text_col(g_win_id, masked, x + 42, y + 310, 0x00FFFFFF);

        if (failed)
            velo_draw_text_col(g_win_id, "Anmeldung fehlgeschlagen. Bitte erneut versuchen.",
                               x + 28, y + 348, 0x00F87171);
        draw_round_rect(g_win_id, x + 28, y + 382, 404, 42, 9, 0x000284C7);
        velo_draw_text_col(g_win_id, "Anmelden", x + 190, y + 395, 0x00FFFFFF);
        velo_draw_text_col(g_win_id, "Enter zum Anmelden  |  Tab zum Wechseln",
                           x + 72, y + 432, 0x007D91A8);
        velo_mark_dirty();

        UserEvent ev;
        while (velo_get_event(g_win_id, &ev)) {
            if (ev.type == VELO_EV_CLICK) {
                if (ev.x >= x + 28 && ev.x < x + 432 &&
                    ev.y >= y + 222 && ev.y < y + 262) {
                    focus = 0;
                } else if (ev.x >= x + 28 && ev.x < x + 432 &&
                           ev.y >= y + 298 && ev.y < y + 338) {
                    focus = 1;
                } else if (ev.x >= x + 28 && ev.x < x + 432 &&
                           ev.y >= y + 382 && ev.y < y + 424) {
                    int authenticated = velo_syscall(
                        SYS_AUTHENTICATE, (UINT64)username, (UINT64)password, 0, 0) == 1;
                    memset(password, 0, sizeof(password));
                    pass_len = 0;
                    if (authenticated) return 1;
                    failed = 1;
                    focus = 1;
                }
            } else if (ev.type == VELO_EV_KEY) {
                char key = ev.key;
                if (key == '\t') {
                    focus = !focus;
                } else if (key == '\n' || key == '\r') {
                    if (focus == 0) {
                        focus = 1;
                        continue;
                    }
                    int authenticated = velo_syscall(
                        SYS_AUTHENTICATE, (UINT64)username, (UINT64)password, 0, 0) == 1;
                    memset(password, 0, sizeof(password));
                    pass_len = 0;
                    if (authenticated) return 1;
                    failed = 1;
                    focus = 1;
                } else if (key == '\b') {
                    if (focus == 0 && user_len > 0) username[--user_len] = '\0';
                    else if (focus == 1 && pass_len > 0) password[--pass_len] = '\0';
                    failed = 0;
                } else if (velo_is_printable_char(key)) {
                    if (focus == 0 && user_len < 31) {
                        username[user_len++] = key;
                        username[user_len] = '\0';
                    } else if (focus == 1 && pass_len < 31) {
                        password[pass_len++] = key;
                        password[pass_len] = '\0';
                    }
                    failed = 0;
                }
            }
        }
        velo_sleep(10);
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    UINT64 dims = velo_syscall(SYS_GET_WIN_SIZE, (UINT64)-1, 0, 0, 0);
    int dw = (int)(dims >> 32);
    int dh = (int)(dims & 0xFFFFFFFF);
    if (dw > 0 && dh > 0) {
        g_screen_w = dw;
        g_screen_h = dh;
    }
    if (g_screen_w > 1920) g_screen_w = 1920;
    if (g_screen_h > 1080) g_screen_h = 1080;

    g_win_id = velo_create_window("Desktop", g_screen_w, g_screen_h);
    if (g_win_id < 0) {
        velo_exit();
    }

    SystemConfig config;
    int setup_started = 0;
    for (;;) {
        memset(&config, 0, sizeof(config));
        int conf_size = velo_read_file("/etc/velo.conf", &config, sizeof(config));
        if (conf_size >= 124 && memcmp(config.magic, "VELO_CFG", 8) == 0 &&
            config.setup_completed == 1) break;
        if (!setup_started) {
            if (velo_syscall(SYS_EXEC_APP, (UINT64)"/bin/SETUP.BIN", 0, 0, 0) <= 0) {
                velo_exit();
                return 1;
            }
            setup_started = 1;
        }
        velo_sleep(25);
    }

    if (!login_screen()) {
        velo_exit();
        return 1;
    }

    wallpaper_init();
    widgets_init();
    g_need_redraw = 1;

    UserEvent ev;
    while (1) {
        // NUR neu rendern, wenn es nötig ist (kein Tearing/Blinken mehr!)
        if (g_need_redraw) {
            wallpaper_render(g_win_id, g_screen_w, g_screen_h);
            widgets_render(g_win_id, g_screen_w, g_screen_h);
            taskbar_render(g_win_id, g_screen_w, g_screen_h);
            velo_mark_dirty();
            if (velo_syscall(SYS_DESKTOP_READY, 0, 0, 0, 0) != 0) {
                velo_exit();
                return 1;
            }
            g_need_redraw = 0;
        }

        if (velo_get_event(g_win_id, &ev)) {
            if (ev.type == VELO_EV_CLICK) {
                if (widgets_handle_click(ev.x, ev.y, g_screen_w, g_screen_h)) {
                    g_need_redraw = 1;
                }
            } else if (ev.type == VELO_EV_RESIZE) {
                g_screen_w = ev.x;
                g_screen_h = ev.y;
                g_need_redraw = 1;
            }
        }

        if (++g_clock_poll >= 40) {
            g_clock_poll = 0;
            VeloDateTime now;
            if (velo_get_datetime(&now) == 0 &&
                (g_clock_year != (int)now.year ||
                 g_clock_month != (int)now.month ||
                 g_clock_day != (int)now.day ||
                 g_clock_hour != (int)now.hour ||
                 g_clock_minute != (int)now.minute)) {
                g_clock_year = (int)now.year;
                g_clock_month = (int)now.month;
                g_clock_day = (int)now.day;
                g_clock_hour = (int)now.hour;
                g_clock_minute = (int)now.minute;
                g_need_redraw = 1;
            }
        }

        velo_sleep(5); // Entlastet die CPU
    }

    return 0;
}
