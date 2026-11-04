#include <velo/syscall.h>
#include <velo/config.h>
#include <user.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#define WIN_W 680
#define WIN_H 440

#ifndef SYS_CLONE_DISK
#define SYS_CLONE_DISK 49
#endif

#ifndef SYS_FINALIZE_SETUP
#define SYS_FINALIZE_SETUP 54
#endif

static int g_win_w = WIN_W;
static int g_win_h = WIN_H;

static int g_win_id = -1;
static int g_step = 0;
static int g_lang = 0;
static int g_tz = -1;
static int g_tz_selected = 0;
static int g_dst = 1;
static int g_selected_drive = -1;
static int g_validation_error = 0;
static int g_clone_error = 0;
static int g_setup_error_code = 0;
static UINT32 g_failed_sector = 0;

static char g_user[32] = "admin";
static char g_host[32] = "velo-workstation";
static char g_pass[32] = "";
static char g_pass_confirm[32] = "";
static int g_focus = 0;

static int g_progress = 0;
static int g_cloning_active = 0;
static int g_install_error = 0;
static UINT32 g_current_sector = 0;
static UINT32 g_total_sectors = 0;
static VeloDriveInfo g_install_drives[4];
static int g_install_drive_count = 0;

static const char *g_tz_names[] = {
    "(UTC+01:00) Amsterdam, Berlin, Bern, Rom, Wien",
    "(UTC+00:00) Dublin, Edinburgh, Lissabon, London",
    "(UTC-05:00) Eastern Time (USA & Kanada)",
    "(UTC+09:00) Tokio, Osaka, Sapporo"
};

static int point_in_rect(const UserEvent *ev, int x, int y, int w, int h) {
    return ev->x >= x && ev->x < x + w && ev->y >= y && ev->y < y + h;
}

static void detect_install_drives(void) {
    g_install_drive_count = 0;
    VeloDriveInfo source;
    if (velo_get_drive_info(0, &source) < 0 ||
        source.total_bytes / 512ULL > UINT32_MAX) {
        g_total_sectors = 0;
        return;
    }

    g_total_sectors = (UINT32)(source.total_bytes / 512ULL);
    if (g_total_sectors < 131072U) {
        g_total_sectors = 0;
        return;
    }

    for (int i = 1; i <= 4; i++) {
        VeloDriveInfo info;
        if (velo_get_drive_info(i, &info) < 0) break;
        g_install_drives[g_install_drive_count] = info;
        g_install_drive_count++;
    }
}

static void render_setup(void) {
    velo_draw_gradient(g_win_id, 0, 0, g_win_w, g_win_h, 0x000F172A, 0x00020617);
    velo_draw_gradient(g_win_id, 0, 0, 190, g_win_h, 0x001E293B, 0x000F172A);
    velo_draw_rect_col(g_win_id, 189, 0, 1, g_win_h, 0x00334155);

    velo_draw_text_col(g_win_id, "VeloOS Installer", 20, 24, 0x0038BDF8);
    velo_draw_text_col(g_win_id, "Festplatten-Installation", 20, 42, 0x0064748B);

    velo_draw_text_col(g_win_id, g_step == 0 ? "> 1. Sprache" : "  1. Sprache", 20, 100, g_step == 0 ? 0x00FFFFFF : 0x0064748B);
    velo_draw_text_col(g_win_id, g_step == 1 ? "> 2. Zeitzone" : "  2. Zeitzone", 20, 140, g_step == 1 ? 0x00FFFFFF : 0x0064748B);
    velo_draw_text_col(g_win_id, g_step == 2 ? "> 3. Benutzer" : "  3. Benutzer", 20, 180, g_step == 2 ? 0x00FFFFFF : 0x0064748B);
    velo_draw_text_col(g_win_id, g_step == 3 ? "> 4. Ziellaufwerk" : "  4. Ziellaufwerk", 20, 220, g_step == 3 ? 0x00FFFFFF : 0x0064748B);

    int cx = 215;

    // SCHRITT 0: SPRACHE
    if (g_step == 0) {
        velo_draw_text_col(g_win_id, "Systemsprache und Region", cx, 30, 0x00FFFFFF);
        velo_draw_text_col(g_win_id, "Waehlen Sie Ihre Sprache aus:", cx, 55, 0x0094A3B8);

        UINT32 b1 = (g_lang == 0) ? 0x0038BDF8 : 0x00334155;
        velo_draw_rect_col(g_win_id, cx, 100, 430, 48, 0x001E293B);
        velo_draw_rect_col(g_win_id, cx, 100, 430, 1, b1);
        velo_draw_text_col(g_win_id, g_lang == 0 ? "(o) Deutsch (Deutschland) - QWERTZ" : "( ) Deutsch (Deutschland) - QWERTZ", cx + 16, 116, 0x00FFFFFF);

        UINT32 b2 = (g_lang == 1) ? 0x0038BDF8 : 0x00334155;
        velo_draw_rect_col(g_win_id, cx, 160, 430, 48, 0x001E293B);
        velo_draw_rect_col(g_win_id, cx, 160, 430, 1, b2);
        velo_draw_text_col(g_win_id, g_lang == 1 ? "(o) English (United States) - QWERTY" : "( ) English (United States) - QWERTY", cx + 16, 176, 0x0094A3B8);

        velo_draw_gradient(g_win_id, WIN_W - 140, WIN_H - 48, 110, 32, 0x000284C7, 0x000369A1);
        velo_draw_text_col(g_win_id, "Weiter >", WIN_W - 115, WIN_H - 40, 0x00FFFFFF);
    }
    // SCHRITT 1: ZEITZONE
    else if (g_step == 1) {
        velo_draw_text_col(g_win_id, "Zeitzone und Uhrzeit", cx, 30, 0x00FFFFFF);
        velo_draw_text_col(g_win_id, "Waehlen Sie Ihren Standort:", cx, 55, 0x0094A3B8);

        int tz_y = 95;
        for (int i = 0; i < 4; i++) {
            UINT32 b = (g_tz == i) ? 0x0038BDF8 : 0x00334155;
            velo_draw_rect_col(g_win_id, cx, tz_y, 430, 36, 0x001E293B);
            velo_draw_rect_col(g_win_id, cx, tz_y, 430, 1, b);
            int selected = g_tz == i;
            velo_draw_text_col(g_win_id, selected ? "(o)" : "( )", cx + 14, tz_y + 10, 0x00FFFFFF);
            velo_draw_text_col(g_win_id, g_tz_names[i], cx + 42, tz_y + 10, selected ? 0x00FFFFFF : 0x0094A3B8);
            tz_y += 42;
        }

        velo_draw_rect_col(g_win_id, cx, tz_y + 10, 18, 18, 0x00020617);
        velo_draw_rect_col(g_win_id, cx, tz_y + 10, 18, 1, 0x0038BDF8);
        if (g_dst) velo_draw_text_col(g_win_id, "X", cx + 5, tz_y + 11, 0x004ADE80);
        velo_draw_text_col(g_win_id, "Automatisch Sommerzeit anpassen (MESZ/MEZ)", cx + 28, tz_y + 11, 0x00FFFFFF);

        velo_draw_gradient(g_win_id, WIN_W - 260, WIN_H - 48, 100, 32, 0x00334155, 0x001E293B);
        velo_draw_text_col(g_win_id, "< Zurueck", WIN_W - 245, WIN_H - 40, 0x00FFFFFF);

        velo_draw_gradient(g_win_id, WIN_W - 140, WIN_H - 48, 110, 32, 0x000284C7, 0x000369A1);
        velo_draw_text_col(g_win_id, "Weiter >", WIN_W - 115, WIN_H - 40, 0x00FFFFFF);
        if (g_validation_error)
            velo_draw_text_col(g_win_id, "Bitte zuerst eine Zeitzone auswaehlen.", cx, 320, 0x00F87171);
    }
    // SCHRITT 2: BENUTZER & WORKSTATION
    else if (g_step == 2) {
        velo_draw_text_col(g_win_id, "Benutzerkonto & Workstation", cx, 24, 0x00FFFFFF);
        velo_draw_text_col(g_win_id, "Klicken Sie in ein Feld zum Bearbeiten (Tab zum Wechseln):", cx, 44, 0x0094A3B8);

        velo_draw_text_col(g_win_id, "Benutzername:", cx, 75, 0x0094A3B8);
        velo_draw_rect_col(g_win_id, cx, 93, 430, 30, (g_focus == 0) ? 0x0038BDF8 : 0x00334155);
        velo_draw_rect_col(g_win_id, cx + 1, 94, 428, 28, 0x000F172A);
        velo_draw_text_col(g_win_id, g_user, cx + 10, 100, 0x00FFFFFF);

        velo_draw_text_col(g_win_id, "Rechnername / Workstation:", cx, 130, 0x0094A3B8);
        velo_draw_rect_col(g_win_id, cx, 148, 430, 30, (g_focus == 1) ? 0x0038BDF8 : 0x00334155);
        velo_draw_rect_col(g_win_id, cx + 1, 149, 428, 28, 0x000F172A);
        velo_draw_text_col(g_win_id, g_host, cx + 10, 155, 0x00FFFFFF);

        velo_draw_text_col(g_win_id, "Passwort:", cx, 185, 0x0094A3B8);
        velo_draw_rect_col(g_win_id, cx, 203, 430, 30, (g_focus == 2) ? 0x0038BDF8 : 0x00334155);
        velo_draw_rect_col(g_win_id, cx + 1, 204, 428, 28, 0x000F172A);
        char masked1[32]; int m1 = 0; while (g_pass[m1]) masked1[m1++] = '*'; masked1[m1] = '\0';
        velo_draw_text_col(g_win_id, masked1, cx + 10, 210, 0x00FFFFFF);

        velo_draw_text_col(g_win_id, "Passwort bestaetigen:", cx, 240, 0x0094A3B8);
        velo_draw_rect_col(g_win_id, cx, 258, 430, 30, (g_focus == 3) ? 0x0038BDF8 : 0x00334155);
        velo_draw_rect_col(g_win_id, cx + 1, 259, 428, 28, 0x000F172A);
        char masked2[32]; int m2 = 0; while (g_pass_confirm[m2]) masked2[m2++] = '*'; masked2[m2] = '\0';
        velo_draw_text_col(g_win_id, masked2, cx + 10, 265, 0x00FFFFFF);

        velo_draw_gradient(g_win_id, WIN_W - 260, WIN_H - 48, 100, 32, 0x00334155, 0x001E293B);
        velo_draw_text_col(g_win_id, "< Zurueck", WIN_W - 245, WIN_H - 40, 0x00FFFFFF);

        velo_draw_gradient(g_win_id, WIN_W - 140, WIN_H - 48, 110, 32, 0x000284C7, 0x000369A1);
        velo_draw_text_col(g_win_id, "Weiter >", WIN_W - 115, WIN_H - 40, 0x00FFFFFF);
        if (g_validation_error == 2)
            velo_draw_text_col(g_win_id, "Die Passwoerter stimmen nicht ueberein.",
                               cx, 310, 0x00F87171);
        else if (g_validation_error == 3)
            velo_draw_text_col(g_win_id, "Bitte ein Passwort festlegen.",
                               cx, 310, 0x00F87171);
    }
    // SCHRITT 3: ZIELLAUFWERK & INSTALLATION
    else if (g_step == 3) {
        velo_draw_text_col(g_win_id, "Ziel-Festplatte auswaehlen", cx, 24, 0x00FFFFFF);
        velo_draw_text_col(g_win_id, "Waehlen Sie die Festplatte fuer die Festinstallation:", cx, 44, 0x0094A3B8);

        if (g_install_drive_count == 0) {
            velo_draw_text_col(g_win_id, "Kein geeignetes Ziellaufwerk gefunden.", cx, 90, 0x00F87171);
            velo_draw_text_col(g_win_id, "Ein weiteres Laufwerk mit Platz fuer das gesamte System ist erforderlich.", cx, 116, 0x0094A3B8);
        }
        for (int i = 0; i < g_install_drive_count; i++) {
            int row_y = 75 + i * 58;
            UINT32 border = (g_selected_drive == i) ? 0x0038BDF8 : 0x00334155;
            char capacity[80];
            unsigned long long size_mb = (unsigned long long)(g_install_drives[i].total_bytes / (1024ULL * 1024ULL));
            snprintf(capacity, sizeof(capacity), "Kapazitaet: %llu MB", size_mb);
            velo_draw_rect_col(g_win_id, cx, row_y, 430, 50, 0x001E293B);
            velo_draw_rect_col(g_win_id, cx, row_y, 430, 1, border);
            velo_draw_text_col(g_win_id, g_selected_drive == i ? "(o)" : "( )", cx + 14, row_y + 10, 0x00FFFFFF);
            velo_draw_text_col(g_win_id, g_install_drives[i].model, cx + 42, row_y + 8, 0x00FFFFFF);
            velo_draw_text_col(g_win_id, capacity, cx + 42, row_y + 27, 0x0094A3B8);
        }

        // Fortschrittsbalken
        int bar_w = 430;
        int bar_y = 315;
        velo_draw_rect_col(g_win_id, cx, bar_y, bar_w, 24, 0x00020617);
        velo_draw_rect_col(g_win_id, cx, bar_y, bar_w, 1, 0x0038BDF8);

        int fill = (bar_w * g_progress) / 100;
        if (fill > 0) {
            velo_draw_gradient(g_win_id, cx, bar_y, fill, 24, 0x004ADE80, 0x0016A34A);
        }

        if (g_install_error) {
            if (g_clone_error) {
                char error[80];
                snprintf(error, sizeof(error), "Plattenkopie bei Sektor %u fehlgeschlagen.", g_failed_sector);
                velo_draw_text_col(g_win_id, error, cx, 350, 0x00F87171);
                velo_draw_text_col(g_win_id, "Konfiguration bleibt auf dem Quelllaufwerk gespeichert.",
                                   cx, 370, 0x0094A3B8);
            } else {
                char error[80];
                snprintf(error, sizeof(error),
                         "Konfiguration nicht gespeichert (Fehler %d).",
                         g_setup_error_code);
                velo_draw_text_col(g_win_id, error, cx, 350, 0x00F87171);
            }
        }
        if (!g_cloning_active && g_progress == 0) {
            UINT32 top = g_selected_drive >= 0 ? 0x0016A34A : 0x00334155;
            UINT32 bottom = g_selected_drive >= 0 ? 0x0014532D : 0x001E293B;
            velo_draw_gradient(g_win_id, WIN_W - 160, WIN_H - 48, 130, 32, top, bottom);
            velo_draw_text_col(g_win_id,
                g_selected_drive >= 0 ? (g_install_error ? "Erneut versuchen" : "Installieren")
                                      : "Laufwerk waehlen",
                WIN_W - 148, WIN_H - 40, 0x00FFFFFF);
        } else if (g_progress >= 100) {
            velo_draw_text_col(g_win_id, "[+] Installation erfolgreich auf Festplatte geschrieben!", cx, 235, 0x004ADE80);
            velo_draw_gradient(g_win_id, WIN_W - 160, WIN_H - 48, 130, 32, 0x000284C7, 0x000369A1);
            velo_draw_text_col(g_win_id, "Abschliessen", WIN_W - 148, WIN_H - 40, 0x00FFFFFF);
        } else {
            velo_draw_text_col(g_win_id, "Kopiere Systemdaten auf das Ziellaufwerk...", cx, 235, 0x0038BDF8);
        }
    }

    velo_mark_dirty();
}

static int finalize_installation(void) {
    if (!g_total_sectors || !g_tz_selected || g_selected_drive < 0 ||
        g_selected_drive >= g_install_drive_count || !g_pass[0] ||
        strcmp(g_pass, g_pass_confirm) != 0) return -1;

    SystemConfig cfg;
    __builtin_memset(&cfg, 0, sizeof(SystemConfig));
    __builtin_memcpy(cfg.magic, "VELO_CFG", 8);
    __builtin_memcpy(cfg.username, g_user, 32);
    __builtin_memcpy(cfg.pcname, g_host, 32);
    __builtin_memcpy(cfg.password, g_pass, 32);
    cfg.timezone_idx = (UINT32)g_tz;
    cfg.dst_auto = (UINT32)g_dst;
    cfg.lang = (UINT32)g_lang;
    cfg.setup_completed = 1;

    return (int)(int64_t)velo_syscall(SYS_FINALIZE_SETUP, (UINT64)&cfg,
                                      (UINT64)sizeof(SystemConfig), 0, 0);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    g_win_id = velo_create_window("VeloOS Installer", WIN_W, WIN_H);
    if (g_win_id < 0) velo_exit();

    detect_install_drives();
    render_setup();

    UserEvent ev;
    while (1) {
        // Klonen läuft NUR, wenn der Nutzer aktiv auf "Installieren" geklickt hat!
        if (g_cloning_active && g_progress < 100) {
            UINT32 step_sectors = 4096;
            UINT32 remaining = g_total_sectors - g_current_sector;
            if (step_sectors > remaining) step_sectors = remaining;
            UINT64 res = velo_syscall(SYS_CLONE_DISK, g_current_sector,
                                      step_sectors, (UINT64)g_selected_drive, 0);

            if (step_sectors == 0 || (int64_t)res < 0 || (UINT32)res != step_sectors) {
                g_failed_sector = g_current_sector;
                g_progress = 0;
                g_cloning_active = 0;
                g_install_error = 1;
                g_clone_error = 1;
                render_setup();
            } else {
                g_current_sector += step_sectors;
                g_progress = (int)(((UINT64)g_current_sector * 100ULL) / g_total_sectors);
                if (g_progress >= 100) {
                    g_cloning_active = 0;
                    g_progress = 100;
                    g_install_error = 0;
                }
                render_setup();
            }
        }

        while (velo_get_event(g_win_id, &ev)) {
            if (ev.type == 1) { // Klick
                if (g_step == 0) {
                    if (point_in_rect(&ev, 215, 100, 430, 48)) { g_lang = 0; render_setup(); }
                    else if (point_in_rect(&ev, 215, 160, 430, 48)) { g_lang = 1; render_setup(); }
                    else if (point_in_rect(&ev, WIN_W - 140, WIN_H - 48, 110, 32)) {
                        g_validation_error = 0;
                        g_step = 1;
                        render_setup();
                    }
                }
                else if (g_step == 1) {
                    int selected_tz = -1;
                    for (int i = 0; i < 4; i++) {
                        if (point_in_rect(&ev, 215, 95 + i * 42, 430, 36)) selected_tz = i;
                    }
                    if (selected_tz >= 0) {
                        g_tz = selected_tz;
                        g_tz_selected = 1;
                        g_validation_error = 0;
                        render_setup();
                    } else if (point_in_rect(&ev, 215, 270, 430, 24)) {
                        g_dst = !g_dst;
                        render_setup();
                    } else if (point_in_rect(&ev, WIN_W - 260, WIN_H - 48, 100, 32)) {
                        g_step = 0;
                        g_validation_error = 0;
                        render_setup();
                    } else if (point_in_rect(&ev, WIN_W - 140, WIN_H - 48, 110, 32)) {
                        if (!g_tz_selected) g_validation_error = 1;
                        else {
                            g_step = 2;
                            g_validation_error = 0;
                        }
                        render_setup();
                    }
                }
                else if (g_step == 2) {
                    if (ev.y >= 93 && ev.y <= 123) g_focus = 0;
                    else if (ev.y >= 148 && ev.y <= 178) g_focus = 1;
                    else if (ev.y >= 203 && ev.y <= 233) g_focus = 2;
                    else if (ev.y >= 258 && ev.y <= 288) g_focus = 3;
                    else if (point_in_rect(&ev, WIN_W - 260, WIN_H - 48, 100, 32)) {
                        g_step = 1;
                        g_validation_error = 0;
                    }
                    else if (point_in_rect(&ev, WIN_W - 140, WIN_H - 48, 110, 32)) {
                        if (!g_pass[0]) {
                            g_validation_error = 3;
                        } else if (strcmp(g_pass, g_pass_confirm) != 0) {
                            g_validation_error = 2;
                        } else {
                            g_validation_error = 0;
                            g_step = 3;
                            detect_install_drives();
                            g_selected_drive = -1;
                        }
                    }
                    render_setup();
                }
                else if (g_step == 3) {
                    int selected = -1;
                    for (int i = 0; i < g_install_drive_count; i++) {
                        if (point_in_rect(&ev, 215, 75 + i * 58, 430, 50)) selected = i;
                    }
                    if (selected >= 0 && !g_cloning_active && g_progress == 0) {
                        g_selected_drive = selected;
                        g_validation_error = 0;
                        render_setup();
                    } else if (!g_cloning_active && g_progress == 0 &&
                               g_total_sectors > 0 &&
                               g_selected_drive >= 0 &&
                               point_in_rect(&ev, WIN_W - 160, WIN_H - 48, 130, 32)) {
                        g_install_error = 0;
                        g_clone_error = 0;
                        g_setup_error_code = finalize_installation();
                        if (g_setup_error_code < 0) {
                            g_install_error = 1;
                        } else {
                            g_cloning_active = 1;
                            g_current_sector = 0;
                            g_install_error = 0;
                            g_clone_error = 0;
                            g_setup_error_code = 0;
                        }
                        render_setup();
                    } else if (g_progress >= 100 &&
                               point_in_rect(&ev, WIN_W - 160, WIN_H - 48, 130, 32)) {
                        // ERST HIER schließt der Nutzer das Setup manuell ab!
                        velo_exit();
                        return 0;
                    }
                }
            } else if (ev.type == 2) { // Tastatur
                if (g_step == 2) {
                    char c = ev.key;
                    char *active = (g_focus == 0) ? g_user :
                                   ((g_focus == 1) ? g_host :
                                   ((g_focus == 2) ? g_pass : g_pass_confirm));

                    if (c == '\t') {
                        g_focus = (g_focus + 1) % 4;
                        render_setup();
                    } else if (c == '\b') {
                        int len = (int)strlen(active);
                        if (len > 0) active[len - 1] = '\0';
                        render_setup();
                    } else if (c >= 32 && c <= 126) {
                        int len = (int)strlen(active);
                        if (len < 24) { active[len] = c; active[len + 1] = '\0'; }
                        render_setup();
                    }
                    if (strcmp(g_pass, g_pass_confirm) == 0 && g_validation_error == 2) {
                        g_validation_error = 0;
                        render_setup();
                    } else if (g_pass[0] && g_validation_error == 3) {
                        g_validation_error = 0;
                        render_setup();
                    }
                }
            } else if (ev.type == VELO_EV_RESIZE) {
            g_win_w = ev.x;
            g_win_h = ev.y;
            render_setup();
            }
        }
        velo_sleep(2);
    }
    return 0;
}