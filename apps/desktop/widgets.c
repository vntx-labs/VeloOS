#include "desktop.h"
#include <user.h>
#include <velo/syscall.h>
#include <string.h>

#define MAX_DESK_ITEMS 32

typedef struct {
    char name[64];
    char path[160];
    int is_dir;
    int is_app;
    int x, y;
} DesktopItem;

static DesktopItem g_items[MAX_DESK_ITEMS];
static int g_item_count = 0;
static char g_desktop_dir[128] = "/home/admin/Desktop";

static inline int ends_with_case(const char *str, const char *ext) {
    int slen = strlen(str);
    int elen = strlen(ext);
    if (slen < elen) return 0;
    for (int i = 0; i < elen; i++) {
        char c1 = str[slen - elen + i];
        char c2 = ext[i];
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2) return 0;
    }
    return 1;
}

void widgets_init(void) {
    g_item_count = 0;

    // 1. Pfad zu /home/{user}/Desktop ermitteln
    VeloSysInfo sinfo;
    if (velo_syscall(SYS_GET_SYSINFO, (UINT64)&sinfo, 0, 0, 0) == 0 && sinfo.home_dir[0]) {
        strcpy(g_desktop_dir, sinfo.home_dir);
        strcat(g_desktop_dir, "/Desktop");
    }

    // 2. "Computer" / System-Icon immer als erstes
    strcpy(g_items[0].name, "Computer");
    strcpy(g_items[0].path, "/bin/EXPLORER.BIN");
    g_items[0].is_dir = 1;
    g_items[0].is_app = 0;
    g_items[0].x = 32;
    g_items[0].y = 50;
    g_item_count = 1;

    // 3. Verzeichnis /home/{user}/Desktop auslesen
    VeloDirEntry entries[32];
    int count = (int)velo_syscall(SYS_LIST_FILES, (UINT64)g_desktop_dir, (UINT64)entries, 30, 0);

    for (int i = 0; i < count && g_item_count < MAX_DESK_ITEMS; i++) {
        if (entries[i].name[0] == '.') continue; // "." und ".." ignorieren

        DesktopItem *item = &g_items[g_item_count];
        strncpy(item->name, entries[i].name, 63);
        item->name[63] = '\0';
        item->is_dir = entries[i].is_dir;
        item->is_app = ends_with_case(entries[i].name, ".bin") || ends_with_case(entries[i].name, ".elf");

        // Vollständigen Pfad bauen
        strcpy(item->path, g_desktop_dir);
        strcat(item->path, "/");
        strcat(item->path, entries[i].name);

        // Im Raster anordnen (Spalten von oben nach unten)
        int idx = g_item_count;
        item->x = 32 + (idx / 6) * 110;
        item->y = 50 + (idx % 6) * 100;
        g_item_count++;
    }
}

void widgets_render(int win_id, int w, int h) {
    (void)w; (void)h;
    for (int i = 0; i < g_item_count; i++) {
        int ix = g_items[i].x;
        int iy = g_items[i].y;

        // Kachel
        velo_draw_gradient(win_id, ix, iy, 64, 64, 0x001E293B, 0x000F172A);
        velo_draw_rect_col(win_id, ix, iy, 64, 1, 0x0038BDF8);
        velo_draw_rect_col(win_id, ix, iy + 63, 64, 1, 0x00334155);

        // Icon-Symbol
        int type = g_items[i].is_dir ? 2 : (g_items[i].is_app ? 4 : 3);
        velo_syscall(SYS_DRAW_ICON, (UINT64)win_id, (UINT64)type, ((UINT64)(ix + 16) << 32) | (iy + 8), 32);

        // Name zentriert
        velo_draw_text_col(win_id, g_items[i].name, ix - 4, iy + 70, 0x00F1F5F9);
    }
}

int widgets_handle_click(int mx, int my, int w, int h) {
    (void)w; (void)h;
    for (int i = 0; i < g_item_count; i++) {
        int ix = g_items[i].x;
        int iy = g_items[i].y;
        if (mx >= ix && mx <= ix + 72 && my >= iy && my <= iy + 92) {
            if (g_items[i].is_app) {
                velo_syscall(SYS_EXEC_APP, (UINT64)g_items[i].path, 0, 0, 0);
            } else if (g_items[i].is_dir) {
                velo_syscall(SYS_EXEC_APP, (UINT64)"/bin/EXPLORER.BIN", 0, 0, 0);
            } else {
                // Textdatei mit Notepad öffnen
                velo_syscall(SYS_WRITE_FILE, (UINT64)"/tmp/notepad_file.dat", (UINT64)g_items[i].path, strlen(g_items[i].path), 0);
                velo_syscall(SYS_EXEC_APP, (UINT64)"/bin/NOTEPAD.BIN", 0, 0, 0);
            }
            return 1;
        }
    }
    return 0;
}