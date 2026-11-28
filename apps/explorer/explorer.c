#include <velo/syscall.h>
#include <user.h>
#include <stddef.h>
#include <stdint.h>

#define WIN_W 760
#define WIN_H 480
#define MAX_ITEMS 64

enum {
    SIDEBAR_HOME_Y = 88,
    SIDEBAR_DESKTOP_Y = 118,
    SIDEBAR_DOCUMENTS_Y = 148,
    SIDEBAR_DOWNLOADS_Y = 178,
    SIDEBAR_PICTURES_Y = 208,
    SIDEBAR_FILESYSTEM_Y = 274,
    SIDEBAR_PROGRAMS_Y = 304,
    SIDEBAR_CONFIG_Y = 334,
    SIDEBAR_DEVICES_Y = 364
};

typedef struct {
    char name[64];
    int is_dir;
    UINT32 size;
} FileItem;

static int g_win_id = -1;
static int g_win_w = WIN_W;
static int g_win_h = WIN_H;
static char g_cwd[128] = "/";
static char g_home[64] = "/root";
static char g_search[32];
static int g_search_active = 0;
static FileItem g_items[MAX_ITEMS];
static int g_item_count = 0;
static int g_selected_item = -1;

static int sidebar_width(void) {
    return g_win_w < 240 ? g_win_w / 3 : 200;
}

static int sidebar_row_clicked(int mouse_y, int label_y) {
    return mouse_y >= label_y - 8 && mouse_y <= label_y + 12;
}

static inline int kstrlen(const char *s) { int l = 0; while (s && s[l]) l++; return l; }
static inline void kstrcpy(char *d, const char *s) { while (*s) *d++ = *s++; *d = '\0'; }
static inline int kstrcmp(const char *s1, const char *s2) {
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

static int search_matches(const char *name) {
    if (!g_search[0]) return 1;
    for (const char *start = name; *start; start++) {
        const char *a = start;
        const char *b = g_search;
        while (*a && *b) {
            char ca = *a++, cb = *b++;
            if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
            if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
            if (ca != cb) break;
        }
        if (!*b) return 1;
    }
    return 0;
}

static void draw_path_text(int x, int y, int max_width) {
    char text[128];
    int max_chars = max_width / 8;
    if (max_chars <= 0) return;
    int length = kstrlen(g_cwd);
    if (length <= max_chars) {
        kstrcpy(text, g_cwd);
    } else if (max_chars > 3) {
        int copy_length = max_chars - 3;
        for (int i = 0; i < copy_length; i++) text[i] = g_cwd[i];
        text[copy_length] = '.';
        text[copy_length + 1] = '.';
        text[copy_length + 2] = '.';
        text[copy_length + 3] = '\0';
    } else {
        text[0] = '\0';
    }
    velo_draw_text_col(g_win_id, text, x, y, 0x00343A40);
}

static void home_path(const char *suffix, char *out, int out_size) {
    int p = 0;
    while (g_home[p] && p < out_size - 1) {
        out[p] = g_home[p];
        p++;
    }
    while (suffix && *suffix && p < out_size - 1) out[p++] = *suffix++;
    out[p] = '\0';
}

static void reload_directory(const char *path) {
    kstrcpy(g_cwd, path);
    g_item_count = 0;
    g_selected_item = -1;

    // ".." Eintrag für Überordner
    if (kstrcmp(g_cwd, "/") != 0) {
        kstrcpy(g_items[0].name, "..");
        g_items[0].is_dir = 1;
        g_items[0].size = 0;
        g_item_count = 1;
    }

    VeloDirEntry raw[MAX_ITEMS];
    int num = velo_list_dir(g_cwd, raw, MAX_ITEMS - g_item_count);

    for (int i = 0; i < num && g_item_count < MAX_ITEMS; i++) {
        if (raw[i].name[0] == '.') continue;
        if (!search_matches(raw[i].name)) continue;
        kstrcpy(g_items[g_item_count].name, raw[i].name);
        g_items[g_item_count].is_dir = raw[i].is_dir;
        g_items[g_item_count].size = raw[i].size;
        g_item_count++;
    }
}

static void render_explorer(void) {
    int side_w = sidebar_width();
    int sidebar_h = g_win_h > 48 ? g_win_h - 48 : g_win_h;
    int main_x = side_w + 1;
    int main_w = g_win_w - main_x - 12;
    if (main_w < 0) main_w = 0;

    velo_draw_rect_col(g_win_id, 0, 0, g_win_w, g_win_h, 0x00FFFFFF);

    // Nemo-style header bar and location field.
    velo_draw_rect_col(g_win_id, 0, 0, g_win_w, 48, 0x00F7F7F7);
    velo_draw_rect_col(g_win_id, 0, 47, g_win_w, 1, 0x00D5D8DC);
    velo_draw_rect_col(g_win_id, 10, 8, 30, 30, 0x00E8EAED);
    velo_draw_rect_col(g_win_id, 46, 8, 30, 30, 0x00E8EAED);
    velo_draw_text_col(g_win_id, "<", 20, 15, 0x00424A53);
    velo_draw_text_col(g_win_id, "^", 56, 15, 0x00424A53);
    int location_x = 88;
    int location_w = g_win_w - location_x - 12;
    if (location_w > 380) location_w -= 130;
    if (location_w < 48) location_w = 48;
    velo_draw_rect_col(g_win_id, location_x, 8, location_w, 30, 0x00FFFFFF);
    velo_draw_rect_col(g_win_id, location_x, 8, location_w, 1, 0x00D5D8DC);
    velo_draw_rect_col(g_win_id, location_x, 37, location_w, 1, 0x00D5D8DC);
    velo_draw_rect_col(g_win_id, location_x, 8, 1, 30, 0x00D5D8DC);
    velo_draw_rect_col(g_win_id, location_x + location_w - 1, 8, 1, 30, 0x00D5D8DC);
    draw_path_text(location_x + 10, 15, location_w - 20);
    if (g_win_w > 620) {
        int search_x = location_x + location_w + 12;
        UINT32 search_border = g_search_active ? 0x003887C5 : 0x00D5D8DC;
        velo_draw_rect_col(g_win_id, search_x, 8, 118, 30, 0x00FFFFFF);
        velo_draw_rect_col(g_win_id, search_x, 8, 118, 1, search_border);
        velo_draw_rect_col(g_win_id, search_x, 37, 118, 1, search_border);
        velo_draw_rect_col(g_win_id, search_x, 8, 1, 30, search_border);
        velo_draw_rect_col(g_win_id, search_x + 117, 8, 1, 30, search_border);
        velo_draw_text_col(g_win_id, g_search[0] ? g_search : "Suchen",
                           search_x + 10, 15, g_search[0] ? 0x00343A40 : 0x00767C82);
    }

    // Nemo-style places sidebar.
    velo_draw_rect_col(g_win_id, 0, 48, side_w, sidebar_h, 0x00F5F5F5);
    velo_draw_rect_col(g_win_id, side_w, 48, 1, sidebar_h, 0x00E0E2E5);
    velo_draw_text_col(g_win_id, "ORTE", 14, 62, 0x00767C82);
    velo_draw_text_col(g_win_id, "Home", 30, SIDEBAR_HOME_Y, 0x00343A40);
    velo_draw_text_col(g_win_id, "Desktop", 30, SIDEBAR_DESKTOP_Y, 0x00343A40);
    velo_draw_text_col(g_win_id, "Dokumente", 30, SIDEBAR_DOCUMENTS_Y, 0x00343A40);
    velo_draw_text_col(g_win_id, "Downloads", 30, SIDEBAR_DOWNLOADS_Y, 0x00343A40);
    velo_draw_text_col(g_win_id, "Bilder", 30, SIDEBAR_PICTURES_Y, 0x00343A40);
    velo_draw_rect_col(g_win_id, 12, 234, side_w - 24, 1, 0x00E0E2E5);
    velo_draw_text_col(g_win_id, "GERAETE", 14, 248, 0x00767C82);
    velo_draw_text_col(g_win_id, "Dateisystem", 30, SIDEBAR_FILESYSTEM_Y, 0x00343A40);
    velo_draw_text_col(g_win_id, "Programme", 30, SIDEBAR_PROGRAMS_Y, 0x00343A40);
    velo_draw_text_col(g_win_id, "Konfiguration", 30, SIDEBAR_CONFIG_Y, 0x00343A40);
    velo_draw_text_col(g_win_id, "Geraete", 30, SIDEBAR_DEVICES_Y, 0x00343A40);

    int cx = main_x + 12;
    int content_w = main_w - 16;
    velo_draw_text_col(g_win_id, "Name", cx + 12, 58, 0x00676D73);
    velo_draw_text_col(g_win_id, "Typ", cx + content_w - 120, 58, 0x00676D73);
    velo_draw_rect_col(g_win_id, cx, 80, content_w, 1, 0x00E5E7E9);

    int list_y = 88;
    const int row_h = 34;
    for (int i = 0; i < g_item_count; i++) {
        if (list_y + row_h > g_win_h - 30) break;

        if (i == g_selected_item) {
            velo_draw_rect_col(g_win_id, cx, list_y, content_w, row_h, 0x00DCEBFA);
        }

        if (g_items[i].is_dir) {
            velo_draw_rect_col(g_win_id, cx + 12, list_y + 11, 18, 13, 0x00E6B84A);
            velo_draw_rect_col(g_win_id, cx + 14, list_y + 8, 8, 4, 0x00F0CA6A);
            velo_draw_text_col(g_win_id, "Ordner", cx + content_w - 120,
                               list_y + 9, 0x00767C82);
        } else {
            velo_draw_rect_col(g_win_id, cx + 15, list_y + 7, 13, 20, 0x00FFFFFF);
            velo_draw_rect_col(g_win_id, cx + 15, list_y + 7, 13, 1, 0x00AEB4BA);
            velo_draw_rect_col(g_win_id, cx + 15, list_y + 26, 13, 1, 0x00AEB4BA);
            velo_draw_rect_col(g_win_id, cx + 15, list_y + 7, 1, 20, 0x00AEB4BA);
            velo_draw_rect_col(g_win_id, cx + 27, list_y + 7, 1, 20, 0x00AEB4BA);
            velo_draw_text_col(g_win_id, "Datei", cx + content_w - 120,
                               list_y + 9, 0x00767C82);
        }

        velo_draw_text_col(g_win_id, g_items[i].name, cx + 42, list_y + 9, 0x00343A40);
        list_y += row_h;
    }

    int bar_h = 28;
    int bar_y = g_win_h - bar_h;
    if (bar_y < 0) bar_y = 0;
    velo_draw_rect_col(g_win_id, side_w + 1, bar_y, g_win_w - side_w - 1,
                       g_win_h - bar_y, 0x00F7F7F7);
    velo_draw_rect_col(g_win_id, side_w + 1, bar_y, g_win_w - side_w - 1, 1, 0x00E0E2E5);
    velo_draw_text_col(g_win_id, "VeloOS - Dateimanager", side_w + 14,
                       g_win_h - 20, 0x00767C82);
    velo_draw_text_col(g_win_id, "Doppelklick zum Oeffnen", g_win_w - 220,
                       g_win_h - 20, 0x00767C82);

    velo_mark_dirty();
}

static void open_selected(int idx) {
    if (idx < 0 || idx >= g_item_count) return;

    if (g_items[idx].is_dir) {
        if (kstrcmp(g_items[idx].name, "..") == 0) {
            // Nach oben navigieren
            char parent[128]; kstrcpy(parent, g_cwd);
            char *last = NULL;
            for (char *c = parent; *c; c++) if (*c == '/') last = c;
            if (last && last != parent) *last = '\0';
            else parent[1] = '\0';
            reload_directory(parent);
        } else {
            char next[128];
            if (kstrcmp(g_cwd, "/") == 0) {
                int p = 0; next[p++] = '/';
                const char *n = g_items[idx].name; while (*n) next[p++] = *n++;
                next[p] = '\0';
            } else {
                int p = 0; const char *c = g_cwd; while (*c) next[p++] = *c++;
                next[p++] = '/';
                const char *n = g_items[idx].name; while (*n) next[p++] = *n++;
                next[p] = '\0';
            }
            reload_directory(next);
        }
    } else {
        // Programm ausführen falls .BIN
        char full[128];
        int p = 0; const char *c = g_cwd; while (*c) full[p++] = *c++;
        if (full[p - 1] != '/') full[p++] = '/';
        const char *n = g_items[idx].name; while (*n) full[p++] = *n++;
        full[p] = '\0';

        velo_exec(full);
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    VeloSysInfo info;
    if (velo_syscall(SYS_GET_SYSINFO, (UINT64)&info, 0, 0, 0) == 0 && info.home_dir[0]) {
        int p = 0;
        while (info.home_dir[p] && p < (int)sizeof(g_home) - 1) {
            g_home[p] = info.home_dir[p];
            p++;
        }
        g_home[p] = '\0';
    }

    g_win_id = velo_create_window("Velo Explorer", WIN_W, WIN_H);
    if (g_win_id < 0) velo_exit();
    UINT64 size = velo_syscall(SYS_GET_WIN_SIZE, (UINT64)g_win_id, 0, 0, 0);
    g_win_w = (int)(size >> 32);
    g_win_h = (int)(size & 0xFFFFFFFF);

    reload_directory("/");
    render_explorer();

    UserEvent ev;
    while (1) {
        if (velo_get_event(g_win_id, &ev)) {
            if (ev.type == VELO_EV_RESIZE) {
                g_win_w = ev.x;
                g_win_h = ev.y;
                render_explorer();
            } else if (ev.type == VELO_EV_CLICK) {
                int mx = ev.x, my = ev.y;
                int side_w = sidebar_width();
                int main_x = side_w + 12;

                if (my < 48) {
                    if (mx >= 10 && mx < 78) {
                        g_search_active = 0;
                        if (kstrcmp(g_cwd, "/") != 0) {
                            char parent[128];
                            kstrcpy(parent, g_cwd);
                            char *last = 0;
                            for (char *p = parent; *p; p++) if (*p == '/') last = p;
                            if (last && last != parent) *last = '\0';
                            else parent[1] = '\0';
                            reload_directory(parent);
                        }
                    } else if (g_win_w > 620 && mx >= g_win_w - 130 && my >= 8) {
                        g_search_active = 1;
                    } else {
                        g_search_active = 0;
                    }
                    render_explorer();
                }
                // Sidebar Navigation
                else if (mx >= 0 && mx < side_w && my >= 48) {
                    char path[128];
                    g_search_active = 0;
                    if (sidebar_row_clicked(my, SIDEBAR_HOME_Y)) reload_directory(g_home);
                    else if (sidebar_row_clicked(my, SIDEBAR_DESKTOP_Y)) {
                        home_path("/Desktop", path, sizeof(path));
                        reload_directory(path);
                    } else if (sidebar_row_clicked(my, SIDEBAR_DOCUMENTS_Y)) {
                        home_path("/Documents", path, sizeof(path));
                        reload_directory(path);
                    } else if (sidebar_row_clicked(my, SIDEBAR_DOWNLOADS_Y)) {
                        home_path("/Downloads", path, sizeof(path));
                        reload_directory(path);
                    } else if (sidebar_row_clicked(my, SIDEBAR_PICTURES_Y)) {
                        home_path("/Pictures", path, sizeof(path));
                        reload_directory(path);
                    }
                    else if (sidebar_row_clicked(my, SIDEBAR_FILESYSTEM_Y)) reload_directory("/");
                    else if (sidebar_row_clicked(my, SIDEBAR_PROGRAMS_Y)) reload_directory("/bin");
                    else if (sidebar_row_clicked(my, SIDEBAR_CONFIG_Y)) reload_directory("/etc");
                    else if (sidebar_row_clicked(my, SIDEBAR_DEVICES_Y)) reload_directory("/dev");
                    render_explorer();
                }
                // Dateiliste
                else if (mx >= main_x && my >= 88 && my <= g_win_h - 30) {
                    g_search_active = 0;
                    int clicked_idx = (my - 88) / 34;
                    if (clicked_idx >= 0 && clicked_idx < g_item_count) {
                        if (g_selected_item == clicked_idx) {
                            open_selected(clicked_idx); // Doppelklick -> Öffnen
                        } else {
                            g_selected_item = clicked_idx;
                        }
                        render_explorer();
                    }
                }
            } else if (ev.type == VELO_EV_KEY && g_search_active) {
                if (ev.key == '\b') {
                    int length = kstrlen(g_search);
                    if (length > 0) g_search[length - 1] = '\0';
                } else if (ev.key == 0x1B) {
                    g_search[0] = '\0';
                    g_search_active = 0;
                } else if (velo_is_printable_char(ev.key)) {
                    int length = kstrlen(g_search);
                    if (length < (int)sizeof(g_search) - 1) {
                        g_search[length] = ev.key;
                        g_search[length + 1] = '\0';
                    }
                }
                reload_directory(g_cwd);
                render_explorer();
            } else if (ev.type == VELO_EV_KEY && ev.key == 0x1B) {
                g_search_active = 0;
            }
        }
        velo_sleep(2);
    }
    return 0;
}