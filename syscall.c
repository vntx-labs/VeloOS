#include <stddef.h>
#include <stdint.h>
#include "syscall.h"
#include "klib.h"
#include "gfx.h"
#include "vfs.h"
#include "ext4.h"
#include "font.h"
#include "mouse.h"
#include "keyboard.h"
#include "net.h"
#include "sched.h"
#include "pmm_vmm.h"
#include "ahci.h"
#include "nvme.h"
#include <velo/config.h>
#include <velo/password.h>
#include "loader.h"
#include "rtc.h"
#include <velo/datetime.h>
#include <velo/icons.h>
#include <velo/tty.h>

extern int g_intro_active;
int g_intro_task_id = -1;
int g_has_config_global = 0;
extern int g_desktop_alive;
extern int g_current_tty;
extern int kernel_switch_tty(int tty_id);
extern int kernel_authenticate_user(const char *username, const char *password);
extern void kernel_set_system_config(const SystemConfig *config);
extern int kernel_get_datetime(VeloDateTime *out, int utc);
extern int kernel_tty_is_authenticated(int tty_id);
extern void acpi_poweroff(void);
extern void acpi_reboot(void);
extern volatile int g_xhci_last_err;
extern volatile int g_ehci_last_err;

static void *g_last_cloned_port = NULL;

static int app_allowed_before_login(const char *path) {
    if (!path) return 0;
    static const char *allowed[] = {
        "/bin/WM.BIN", "/bin/DESKTOP.BIN", "/bin/SETUP.BIN"
    };
    for (UINT32 i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        const char *a = path;
        const char *b = allowed[i];
        while (*a && *b) {
            char ca = *a++, cb = *b++;
            if (ca >= 'a' && ca <= 'z') ca -= 32;
            if (cb >= 'a' && cb <= 'z') cb -= 32;
            if (ca != cb) break;
        }
        if (!*a && !*b) return 1;
    }
    return 0;
}

extern int g_active_win;

static inline void* USER_PTR(UINT64 p) {
    return (void*)(uintptr_t)(p & 0x00000000FFFFFFFFULL);
}

#ifndef NULL
#define NULL ((void*)0)
#endif

extern void klog(const char *s);
extern void klog_hex(UINT64 val);
extern void klog_dec(UINT64 val);

extern UINTN gop_width;
extern UINTN gop_height;
extern UINT64 g_total_ram_mb;
extern char g_cpu_brand[49];
extern char g_user_name_active[32];
extern char g_pc_name_active[32];
extern Task g_tasks[MAX_TASKS];

#define APP_MAX_EXEC_SIZE       16777216U
#define APP_BUFFER_SIZE         8388608U
#define USER_HEAP_SIZE          8388608U
#define INSTALL_MINIMUM_SECTORS 131072ULL

static UINT8 *g_app_buffer = NULL;
static UINT8 *g_user_heap = NULL;
static UINTN g_heap_offset = 0;
int g_app_win_ids[MAX_TASKS];

#define MAX_FDS 64

typedef struct {
    vfs_node_t *node;
    UINT64 offset;
    int flags;
    int in_use;
} file_desc_t;

static file_desc_t g_fd_table[MAX_FDS];

static int alloc_fd(vfs_node_t *node, int flags) {
    for (int i = 3; i < MAX_FDS; i++) {
        if (!g_fd_table[i].in_use) {
            g_fd_table[i].node = node;
            g_fd_table[i].offset = 0;
            g_fd_table[i].flags = flags;
            g_fd_table[i].in_use = 1;
            return i;
        }
    }
    return -1;
}

typedef struct {
    UINT8  e_ident[16];
    UINT16 e_type;
    UINT16 e_machine;
    UINT32 e_version;
    UINT64 e_entry;
    UINT64 e_phoff;
    UINT64 e_shoff;
    UINT32 e_flags;
    UINT16 e_ehsize;
    UINT16 e_phentsize;
    UINT16 e_phnum;
    UINT16 e_shentsize;
    UINT16 e_shnum;
    UINT16 e_shstrndx;
} __attribute__((packed)) Elf64_Ehdr;

typedef struct {
    UINT32 p_type;
    UINT32 p_flags;
    UINT64 p_offset;
    UINT64 p_vaddr;
    UINT64 p_paddr;
    UINT64 p_filesz;
    UINT64 p_memsz;
    UINT64 p_align;
} __attribute__((packed)) Elf64_Phdr;

typedef struct {
    UINT32 sh_name;
    UINT32 sh_type;
    UINT64 sh_flags;
    UINT64 sh_addr;
    UINT64 sh_offset;
    UINT64 sh_size;
    UINT32 sh_link;
    UINT32 sh_info;
    UINT64 sh_addralign;
    UINT64 sh_entsize;
} __attribute__((packed)) Elf64_Shdr;

typedef struct {
    UINT64 r_offset;
    UINT64 r_info;
    INT64  r_addend;
} __attribute__((packed)) Elf64_Rela;

void enable_user_paging(void) {
    UINT64 cr0, cr3;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ULL << 16);
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0));

    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    UINT64 *pml4 = (UINT64*)(UINTN)(cr3 & 0x000FFFFFFFFFF000ULL);
    if (!pml4) return;

    pml4[0] |= (1ULL << 2) | (1ULL << 1);
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3));
}

static inline void* sanitize_ptr(UINT64 p) {
    if ((p & 0xFFFFFFFF80000000ULL) == 0xFFFFFFFF80000000ULL) {
        return (void*)(uintptr_t)(p & 0x00000000FFFFFFFFULL);
    }
    return (void*)(uintptr_t)p;
}

static UINT32 blend_glyph_color(UINT32 background, UINT32 foreground,
                                int coverage) {
    UINT32 result = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        int bg = (background >> shift) & 0xFF;
        int fg = (foreground >> shift) & 0xFF;
        int value = (bg * (255 - coverage) + fg * coverage + 127) / 255;
        result |= (UINT32)value << shift;
    }
    return result;
}

static void draw_surface_console_text(GfxSurface *surface, const char *text,
                                      int x, int y, UINT32 color) {
    if (!surface || !text) return;
    int origin_x = x;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p == '\n') {
            x = origin_x;
            y += FONT_HEIGHT;
            continue;
        }
        if (*p == '\r') continue;

        const unsigned char *glyph = font_get_glyph(*p);
        for (int gy = 0; gy < FONT_HEIGHT; gy++) {
            int py = y + gy;
            if (py < 0 || py >= surface->height) continue;
            unsigned char row = glyph[gy];
            for (int gx = 0; gx < FONT_WIDTH; gx++) {
                int px = x + gx;
                if (px < 0 || px >= surface->width) continue;
                if (row & (0x80 >> gx))
                    surface->surface[py * SURF_PITCH + px] = color;
            }
        }
        x += FONT_WIDTH;
    }
}

static void draw_surface_ttf_text(GfxSurface *surface, const char *text,
                                  int x, int y, UINT32 color, int scale) {
    if (!surface || !text || scale < 1 ||
        scale > FONT_MAX_PIXEL_HEIGHT / FONT_HEIGHT) return;

    int pixel_height = FONT_HEIGHT * scale;
    int ascent, line_height;
    if (!font_ttf_line_metrics(pixel_height, &ascent, &line_height)) {
        draw_surface_console_text(surface, text, x, y, color);
        return;
    }

    int origin_x = x;
    int baseline = y + ascent;
    uint32_t previous = 0;
    unsigned char bitmap[FONT_MAX_GLYPH_WIDTH * FONT_MAX_PIXEL_HEIGHT];
    for (const char *p = text; *p;) {
        uint32_t codepoint = font_utf8_next(&p);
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
        int glyph_x = x + metrics.x_offset;
        int glyph_y = baseline + metrics.y_offset;
        for (int gy = 0; gy < metrics.height; gy++) {
            int py = glyph_y + gy;
            if (py < 0 || py >= surface->height) continue;
            for (int gx = 0; gx < metrics.width; gx++) {
                int px = glyph_x + gx;
                if (px < 0 || px >= surface->width) continue;
                unsigned char coverage = bitmap[gy * metrics.width + gx];
                if (coverage) {
                    UINT32 *pixel = &surface->surface[py * SURF_PITCH + px];
                    *pixel = blend_glyph_color(*pixel, color, coverage);
                }
            }
        }
        x += metrics.advance;
        previous = codepoint;
    }
}

void init_ring3_and_syscalls(void) {
    enable_user_paging();
    if (!g_user_heap) {
        g_user_heap = (UINT8 *)pmm_alloc_contiguous_low(USER_HEAP_SIZE / PAGE_SIZE);
    }
    g_heap_offset = 0;
    for (int i = 0; i < MAX_TASKS; i++) g_app_win_ids[i] = -1;

    memset(g_fd_table, 0, sizeof(g_fd_table));
    g_fd_table[0].node = vfs_resolve_path("/dev/stdin");
    if (!g_fd_table[0].node) g_fd_table[0].node = vfs_resolve_path("/dev/tty");
    g_fd_table[0].in_use = 1;
    g_fd_table[0].flags = 0;

    g_fd_table[1].node = vfs_resolve_path("/dev/stdout");
    if (!g_fd_table[1].node) g_fd_table[1].node = vfs_resolve_path("/dev/console");
    g_fd_table[1].in_use = 1;
    g_fd_table[1].flags = 1;

    g_fd_table[2].node = vfs_resolve_path("/dev/stderr");
    if (!g_fd_table[2].node) g_fd_table[2].node = vfs_resolve_path("/dev/console");
    g_fd_table[2].in_use = 1;
    g_fd_table[2].flags = 1;
}

static GfxSurface *g_icon_surf = NULL;
static void icon_pixel_setter(int px, int py, unsigned int color) {
    if (g_icon_surf && px >= 0 && px < g_icon_surf->width && py >= 0 && py < g_icon_surf->height) {
        g_icon_surf->surface[py * g_icon_surf->width + px] = color;
    }
}

static AHCI_PORT_INFO *get_drive_info_for_port(void *port) {
    if (!port) return NULL;
    for (int i = 0; i < ahci_get_port_count(); i++) {
        AHCI_PORT_INFO *info = ahci_get_port_info(i);
        if (info && info->active && info->port_addr == port) return info;
    }
    return NULL;
}

static AHCI_PORT_INFO *get_install_target(int target_index) {
    if (target_index < 0) return NULL;

    void *boot_port = ahci_get_boot_port();
    AHCI_PORT_INFO *source_info = get_drive_info_for_port(boot_port);
    UINT64 required_sectors = source_info ? source_info->sector_count
                                          : INSTALL_MINIMUM_SECTORS;
    if (required_sectors < INSTALL_MINIMUM_SECTORS)
        required_sectors = INSTALL_MINIMUM_SECTORS;

    int candidate = 0;
    for (int i = 0; i < ahci_get_port_count(); i++) {
        AHCI_PORT_INFO *info = ahci_get_port_info(i);
        if (!info || !info->active || !info->port_addr ||
            info->port_addr == boot_port ||
            info->sector_count < required_sectors) continue;
        if (candidate++ == target_index) return info;
    }
    return NULL;
}

UINT64 syscall_handler_c(UINT64 num, UINT64 a1, UINT64 a2, UINT64 a3, UINT64 a4) {
    int cur_task = task_get_current_id();

    switch (num) {
        case SYS_EXIT: {
            if (cur_task >= 0 && cur_task < MAX_TASKS && g_app_win_ids[cur_task] >= 0) {
                gfx_close_surface_silent(g_app_win_ids[cur_task]);
                g_app_win_ids[cur_task] = -1;
            }

            if (cur_task == g_intro_task_id || g_intro_active) {
                g_intro_active = 0;
                g_intro_task_id = -1;
                g_desktop_alive = 1;
            }

            task_exit();
            return 0;
        }

        case SYS_CREATE_WINDOW: {
            const char *title = (const char *)sanitize_ptr(a1);
            int w = (int)a2, h = (int)a3;
            int slot = gfx_create_surface(cur_task, title, w, h);
            if (cur_task >= 1 && cur_task < MAX_TASKS) g_app_win_ids[cur_task] = slot;
            return (UINT64)slot;
        }

        case SYS_CLEAR_WINDOW: {
            int win_id = (int)a1;
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s) return (UINT64)-1;
            for (int y = 0; y < s->height; y++) {
                UINT32 *row = s->surface + y * SURF_PITCH;
                for (int x = 0; x < s->width; x++) {
                    row[x] = s->bg_color;
                }
            }
            return 0;
        }

        case SYS_DRAW_RECT_COL: {
            int win_id = (int)a1;
            int rx = (int)(a2 >> 32), ry = (int)(a2 & 0xFFFFFFFF);
            int rw = (int)(a3 >> 32), rh = (int)(a3 & 0xFFFFFFFF);
            UINT32 col = (UINT32)a4;
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s) return (UINT64)-1;

            int stride = SURF_PITCH;
            for (int y = ry; y < ry + rh && y < s->height; y++) {
                if (y < 0) continue;
                for (int x = rx; x < rx + rw && x < s->width; x++) {
                    if (x < 0) continue;
                    s->surface[y * stride + x] = col;
                }
            }
            return 0;
        }

        case SYS_DRAW_TEXT: {
            int win_id = (int)a1;
            const char *text = (const char *)sanitize_ptr(a2);
            int tx = (int)a3, ty = (int)a4;
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s || !text) return (UINT64)-1;
            draw_surface_ttf_text(s, text, tx, ty, 0x00FFFFFF, 1);
            return 0;
        }

        case SYS_DRAW_TEXT_COL: {
            int win_id = (int)a1;
            const char *text = (const char *)sanitize_ptr(a2);
            int tx = (int)a3, ty = (int)(a4 >> 32);
            UINT32 col = (UINT32)(a4 & 0xFFFFFFFF);
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s || !text) return (UINT64)-1;
            draw_surface_ttf_text(s, text, tx, ty, col, 1);
            return 0;
        }

        case SYS_DRAW_TEXT_PSF: {
            int win_id = (int)a1;
            const char *text = (const char *)sanitize_ptr(a2);
            int tx = (int)a3, ty = (int)(a4 >> 32);
            UINT32 col = (UINT32)(a4 & 0xFFFFFFFF);
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s || !text) return (UINT64)-1;
            draw_surface_console_text(s, text, tx, ty, col);
            return 0;
        }

        case SYS_DRAW_TEXT_SCALE: {
            int win_id = (int)a1;
            const char *text = (const char *)sanitize_ptr(a2);
            int tx = (int)(UINT32)(a3 >> 32);
            int ty = (int)(UINT32)a3;
            UINT32 color = (UINT32)(a4 >> 32) & 0x00FFFFFF;
            int scale = (int)(UINT32)a4;
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s || !text || scale < 1 || scale > 4) return (UINT64)-1;

            draw_surface_ttf_text(s, text, tx, ty, color, scale);
            return 0;
        }

        case SYS_GET_EVENT: {
            int win_id = (int)a1;
            UserEvent *ev = (UserEvent *)USER_PTR(a2);
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s || !ev) return 0;
            if (s->ev_head == s->ev_tail) return 0;
            *ev = s->ev_queue[s->ev_head];
            s->ev_head = (s->ev_head + 1) % 32;
            return 1;
        }

        case SYS_MARK_DIRTY:
            return 0;

        case SYS_HEAP_ALLOC: {
            if (!g_user_heap) return 0;
            UINTN bytes = (UINTN)a1;
            bytes = (bytes + 15) & ~15;
            if (g_heap_offset + bytes > USER_HEAP_SIZE) return 0;
            void *ptr = &g_user_heap[g_heap_offset];
            g_heap_offset += bytes;
            return (UINT64)(UINTN)ptr;
        }

        case SYS_READ_FILE: {
            if (a1 < MAX_FDS && g_fd_table[a1].in_use) {
                int fd = (int)a1;
                void *buf = USER_PTR(a2);
                UINT32 count = (UINT32)a3;
                if (!g_fd_table[fd].node || !g_fd_table[fd].node->ops || !g_fd_table[fd].node->ops->read) return (UINT64)-1;
                int bytes = g_fd_table[fd].node->ops->read(g_fd_table[fd].node, g_fd_table[fd].offset, buf, count);
                if (bytes > 0) g_fd_table[fd].offset += bytes;
                return (UINT64)bytes;
            } else {
                return (UINT64)vfs_read_file((const char *)USER_PTR(a1), USER_PTR(a2), (UINT32)a3);
            }
        }

        case SYS_WRITE_FILE: {
            if (a1 == 1 || a1 == 2) {
                return (UINT64)vfs_write_file("/tmp/stdout.dat", (const void *)USER_PTR(a2), (UINT32)a3);
            }
            if (a1 < MAX_FDS && g_fd_table[a1].in_use) {
                int fd = (int)a1;
                if (!g_fd_table[fd].node || !g_fd_table[fd].node->ops || !g_fd_table[fd].node->ops->write) return (UINT64)-1;
                int bytes = g_fd_table[fd].node->ops->write(g_fd_table[fd].node, g_fd_table[fd].offset, (const void *)USER_PTR(a2), (UINT32)a3);
                if (bytes > 0) g_fd_table[fd].offset += bytes;
                return (UINT64)bytes;
            } else {
                return (UINT64)vfs_write_file((const char *)USER_PTR(a1), (const void *)USER_PTR(a2), (UINT32)a3);
            }
        }

        case SYS_LIST_FILES:
            return (UINT64)vfs_list_dir((const char *)USER_PTR(a1), (VeloDirEntry *)USER_PTR(a2), (int)a3);

        case SYS_EXEC_APP: {
            const char *path = (const char *)USER_PTR(a1);
            if (!kernel_tty_is_authenticated(g_current_tty) &&
                !app_allowed_before_login(path)) return (UINT64)-1;
            return (UINT64)task_spawn_app(path);
        }

        case SYS_EXEC_APP_TTY: {
            const char *path = (const char *)USER_PTR(a1);
            int tty_id = (int)a2;
            if (tty_id < 1 || tty_id > 8) return (UINT64)-1;
            if (!kernel_tty_is_authenticated(tty_id) &&
                !app_allowed_before_login(path)) return (UINT64)-1;
            return (UINT64)task_spawn_app_on_tty(path, tty_id);
        }

        case SYS_SET_TTY:
            return (UINT64)kernel_switch_tty((int)a1);

        case SYS_GET_CURRENT_TTY:
            return (UINT64)g_current_tty;

        case SYS_AUTHENTICATE:
            return (UINT64)kernel_authenticate_user(
                (const char *)USER_PTR(a1), (const char *)USER_PTR(a2));

        case SYS_DESKTOP_READY: {
            if (cur_task < 0 || cur_task >= MAX_TASKS ||
                g_app_win_ids[cur_task] < 0) return (UINT64)-1;
            GfxSurface *surface = gfx_get_surface(g_app_win_ids[cur_task]);
            if (!surface || strcmp(surface->title, "Desktop") != 0 ||
                surface->tty_id != VELO_DESKTOP_TTY ||
                !kernel_tty_is_authenticated(VELO_DESKTOP_TTY))
                return (UINT64)-1;
            gfx_set_desktop_ready(1);
            return 0;
        }

        case SYS_DRAW_GRADIENT: {
            int win_id = (int)a1;
            int rx = (int)(a2 >> 32), ry = (int)(a2 & 0xFFFFFFFF);
            int rw = (int)(a3 >> 32), rh = (int)(a3 & 0xFFFFFFFF);
            UINT32 top_col = (UINT32)(a4 >> 32), bot_col = (UINT32)(a4 & 0xFFFFFFFF);
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s || rh <= 0) return (UINT64)-1;

            int tr = (top_col >> 16) & 0xFF, tg = (top_col >> 8) & 0xFF, tb = top_col & 0xFF;
            int br = (bot_col >> 16) & 0xFF, bg = (bot_col >> 8) & 0xFF, bb = bot_col & 0xFF;
            int stride = SURF_PITCH;

            for (int y = ry; y < ry + rh && y < s->height; y++) {
                if (y < 0) continue;
                int cr = tr + ((br - tr) * (y - ry)) / rh;
                int cg = tg + ((bg - tg) * (y - ry)) / rh;
                int cb = tb + ((bb - tb) * (y - ry)) / rh;
                UINT32 col = ((UINT32)cr << 16) | ((UINT32)cg << 8) | (UINT32)cb;

                for (int x = rx; x < rx + rw && x < s->width; x++) {
                    if (x < 0) continue;
                    s->surface[y * stride + x] = col;
                }
            }
            return 0;
        }

        case SYS_GET_WIN_SIZE: {
            int win_id = (int)a1;
            if (win_id < 0) {
                return ((UINT64)gop_width << 32) | (UINT32)gop_height;
            }
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s || s->width <= 0 || s->height <= 0)
                return ((UINT64)gop_width << 32) | (UINT32)gop_height;
            return ((UINT64)s->width << 32) | (UINT32)s->height;
        }

        case SYS_GET_SYSINFO: {
            VeloSysInfo *info = (VeloSysInfo *)USER_PTR(a1);
            if (!info) return (UINT64)-1;
            memcpy(info->cpu_brand, g_cpu_brand, sizeof(info->cpu_brand));
            memcpy(info->user_name, g_user_name_active, sizeof(info->user_name));
            memcpy(info->pc_name, g_pc_name_active, sizeof(info->pc_name));
            vfs_build_home_path(g_user_name_active, info->home_dir, sizeof(info->home_dir));
            info->total_ram_mb = g_total_ram_mb;
            return 0;
        }

        case SYS_GET_DATETIME:
            return kernel_get_datetime(
                (VeloDateTime *)USER_PTR(a1), a2 != 0) ? 0 : (UINT64)-1;

        case SYS_TASK_SLEEP:
            task_sleep((UINT32)a1);
            return 0;

        case SYS_TASK_YIELD:
            task_yield();
            return 0;

        case SYS_DELETE_FILE:
            return (UINT64)vfs_delete_file((const char *)USER_PTR(a1));

        case SYS_COPY_FILE: {
            static char cp_buf[65536];
            int n = vfs_read_file((const char *)USER_PTR(a1), cp_buf, sizeof(cp_buf));
            if (n >= 0) return (UINT64)vfs_write_file((const char *)USER_PTR(a2), cp_buf, (UINT32)n);
            return (UINT64)-1;
        }

        case SYS_MOVE_FILE: {
            static char mv_buf[65536];
            int n = vfs_read_file((const char *)USER_PTR(a1), mv_buf, sizeof(mv_buf));
            if (n >= 0) {
                int written = vfs_write_file((const char *)USER_PTR(a2), mv_buf, (UINT32)n);
                if (written != n) return (UINT64)-1;
                return (UINT64)vfs_delete_file((const char *)USER_PTR(a1));
            }
            return (UINT64)-1;
        }

        case SYS_MKDIR:
            return (UINT64)vfs_mkdir((const char *)USER_PTR(a1));

        case SYS_DRAW_ICON: {
            int win_id = (int)a1;
            int itype = (int)a2;
            int ix = (int)(a3 >> 32), iy = (int)(a3 & 0xFFFFFFFF);
            int isz = (int)a4;
            GfxSurface *s = gfx_get_surface(win_id);
            if (!s) return (UINT64)-1;
            g_icon_surf = s;
            if (itype == VELO_ICON_PC) render_icon_pc(ix, iy, isz, icon_pixel_setter);
            else if (itype == VELO_ICON_FOLDER) render_svg_folder(ix, iy, isz, icon_pixel_setter);
            else if (itype == VELO_ICON_DOC) render_svg_doc(ix, iy, isz, icon_pixel_setter);
            else if (itype == VELO_ICON_APP) render_svg_app(ix, iy, isz, icon_pixel_setter);
            g_icon_surf = NULL;
            return 0;
        }

        case SYS_SWAP_BUFFERS: {
            gfx_commit_master((const UINT32*)USER_PTR(a1));
            return 0;
        }

        case SYS_POLL_MOUSE: {
            UserEvent *ev = (UserEvent *)USER_PTR(a1);
            if (!ev) return 0;
            mouse_update();
            MouseState *m = mouse_get_state();
            ev->x = m->x;
            ev->y = m->y;
            ev->scroll_x = m->scroll_z;
            ev->scroll_y = 0;
            ev->key = 0;

            if (m->left_clicked) {
                ev->type = VELO_EV_CLICK;
                m->left_clicked = 0;
                return 1;
            }
            if (m->right_clicked) {
                ev->type = VELO_EV_CLICK;
                ev->key = 1;
                m->right_clicked = 0;
                return 1;
            }
            if (m->scroll_z != 0) {
                ev->type = VELO_EV_SCROLL;
                return 1;
            }
            return 0;
        }

        case SYS_POLL_KEYBOARD:
            return (UINT64)poll_keyboard_ascii();

        case SYS_open: {
            const char *path = (const char *)USER_PTR(a1);
            vfs_node_t *node = vfs_resolve_path(path);
            if (!node && ((int)a2 & 0x40)) {
                if (vfs_write_file(path, NULL, 0) < 0) return (UINT64)-1;
                node = vfs_resolve_path(path);
            }
            if (!node) return (UINT64)-1;
            return (UINT64)alloc_fd(node, (int)a2);
        }

        case SYS_close: {
            int fd = (int)a1;
            if (fd >= 3 && fd < MAX_FDS) {
                g_fd_table[fd].in_use = 0;
                return 0;
            }
            return (UINT64)-1;
        }

        case SYS_lseek: {
            int fd = (int)a1;
            if (fd >= 3 && fd < MAX_FDS && g_fd_table[fd].in_use) {
                if (a3 == 0) g_fd_table[fd].offset = a2;
                else if (a3 == 1) g_fd_table[fd].offset += a2;
                return g_fd_table[fd].offset;
            }
            return (UINT64)-1;
        }

        case SYS_stat: {
            struct stat *st = (struct stat *)USER_PTR(a2);
            vfs_node_t *n = vfs_resolve_path((const char *)USER_PTR(a1));
            if (!st || !n) return (UINT64)-1;
            memset(st, 0, sizeof(struct stat));
            st->st_ino = n->inode;
            st->st_size = n->size;
            st->st_mode = n->mode;
            return 0;
        }

        case SYS_uname: {
            struct utsname *u = (struct utsname *)a1;
            if (!u) return (UINT64)-1;
            strncpy(u->sysname, "VeloOS", 64);
            strncpy(u->nodename, g_pc_name_active, 64);
            strncpy(u->release, "14.0.0-velo", 64);
            strncpy(u->version, "#1 SMP PREEMPT 2026", 64);
            strncpy(u->machine, "x86_64", 64);
            return 0;
        }

        case SYS_getpid:
            return (UINT64)cur_task;

        case SYS_GET_DRIVE_INFO: {
            int drive_idx = (int)a1;
            VeloDriveInfo *dinfo = (VeloDriveInfo *)a2;
            AHCI_PORT_INFO *info = drive_idx == 0
                ? get_drive_info_for_port(ahci_get_boot_port())
                : (drive_idx > 0 ? get_install_target(drive_idx - 1) : NULL);
            if (!dinfo || !info) return (UINT64)-1;

            memset(dinfo, 0, sizeof(*dinfo));
            strncpy(dinfo->model, info->model, sizeof(dinfo->model) - 1);
            static const char *labels[] = { "Disk 1", "Disk 2", "Disk 3", "Disk 4" };
            const char *label = drive_idx == 0 ? "System" :
                                (drive_idx <= 4 ? labels[drive_idx - 1] : "Disk");
            strncpy(dinfo->label, label, sizeof(dinfo->label) - 1);
            dinfo->total_bytes = info->sector_count * 512ULL;
            dinfo->free_bytes = drive_idx == 0 ? vfs_get_free_bytes("/")
                                                : dinfo->total_bytes;
            if (dinfo->free_bytes > dinfo->total_bytes)
                dinfo->free_bytes = dinfo->total_bytes;
            dinfo->is_removable = 0;
            return 0;
        }

        case SYS_CLONE_DISK: {
            UINT32 start_sec = (UINT32)a1;
            UINT32 count_sec = (UINT32)a2;
            int target_drive = (int)a3;

            AHCI_PORT_INFO *target_info = get_install_target(target_drive);
            void *src_port = ahci_get_boot_port();
            AHCI_PORT_INFO *source_info = get_drive_info_for_port(src_port);
            if (!source_info || !target_info || !target_info->sector_count ||
                !count_sec ||
                (UINT64)start_sec + count_sec > source_info->sector_count ||
                (UINT64)start_sec + count_sec > target_info->sector_count) {
                return (UINT64)-1;
            }
            void *dst_port = target_info->port_addr;
            if (src_port == dst_port) return (UINT64)-1;

            g_last_cloned_port = dst_port;

            static UINT8 *clone_chunk = NULL;
            if (!clone_chunk) {
                clone_chunk = (UINT8 *)pmm_alloc_contiguous_low(16); /* 64 KB physisch zusammenhängend */
                if (!clone_chunk) return (UINT64)-1;
            }

            /* Einmalig tatsächliches Partitionsende auf der Quelle ermitteln */
            static void *cached_src = NULL;
            static UINT64 used_end_sec = 0;
            if (start_sec == 0 || cached_src != src_port) {
                cached_src = src_port;
                used_end_sec = source_info->sector_count;
                if (read_sata_sector(src_port, 0, 0, 1, clone_chunk) &&
                    clone_chunk[510] == 0x55 && clone_chunk[511] == 0xAA) {
                    if (clone_chunk[450] == 0xEE) {
                        UINT8 gpt[512];
                        if (read_sata_sector(src_port, 1, 0, 1, gpt) &&
                            memcmp(gpt, "EFI PART", 8) == 0) {
                            UINT64 entries_lba = *(UINT64 *)&gpt[72];
                            UINT32 num_entries = *(UINT32 *)&gpt[80];
                            UINT32 entry_size  = *(UINT32 *)&gpt[84];
                            UINT64 max_end = 4096ULL;
                            if (entry_size >= 128 && entry_size <= 512) {
                                UINT32 per_sec = 512U / entry_size;
                                if (num_entries > 32) num_entries = 32;
                                for (UINT32 e = 0; e < num_entries; e++) {
                                    UINT64 lba = entries_lba + (e / per_sec);
                                    UINT32 off = (e % per_sec) * entry_size;
                                    if (!read_sata_sector(src_port, (UINT32)lba, (UINT32)(lba >> 32), 1, clone_chunk)) break;
                                    UINT64 fl = *(UINT64 *)&clone_chunk[off + 32];
                                    UINT64 ll = *(UINT64 *)&clone_chunk[off + 40];
                                    if (fl > 0 && ll >= fl && ll + 1ULL > max_end) max_end = ll + 1ULL;
                                }
                            }
                            if (max_end < used_end_sec) used_end_sec = max_end;
                        }
                    } else {
                        UINT64 max_end = 4096ULL;
                        for (int p = 0; p < 4; p++) {
                            UINT8 *pe = &clone_chunk[446 + p * 16];
                            UINT32 st = *(UINT32 *)&pe[8];
                            UINT32 sz = *(UINT32 *)&pe[12];
                            if (pe[4] != 0 && sz > 0 && (UINT64)st + sz > max_end) {
                                max_end = (UINT64)st + sz;
                            }
                        }
                        if (max_end < used_end_sec) used_end_sec = max_end;
                    }
                }
            }

            if ((UINT64)start_sec >= used_end_sec) {
                return (UINT64)count_sec;
            }

            UINT32 copied = 0;
            while (copied < count_sec) {
                UINT32 cur_lba = start_sec + copied;
                if ((UINT64)cur_lba >= used_end_sec) {
                    copied = count_sec;
                    break;
                }
                UINT32 batch = (count_sec - copied > 128U) ? 128U : (count_sec - copied);

                __asm__ volatile("cli");
                g_xhci_last_err = 0;
                g_ehci_last_err = 0;
                if (!read_sata_sector(src_port, cur_lba, 0, batch, clone_chunk)) {
                    int err = g_xhci_last_err ? g_xhci_last_err : g_ehci_last_err;
                    klog("[-] CLONE_DISK: READ failed @ LBA ");
                    klog_dec(cur_lba);
                    klog(" err=");
                    klog_dec((UINT64)err);
                    klog("\n");
                    return (UINT64)(-(INT64)(1000 + err));
                }

                int all_zero = 0;
                if (cur_lba >= 8192U) {
                    all_zero = 1;
                    const UINT64 *q = (const UINT64 *)clone_chunk;
                    UINT32 qwords = (batch * 512U) / 8U;
                    for (UINT32 k = 0; k < qwords; k++) {
                        if (q[k] != 0ULL) { all_zero = 0; break; }
                    }
                }
                if (!all_zero) {
                    g_xhci_last_err = 0;
                    g_ehci_last_err = 0;
                    if (!write_sata_sector(dst_port, cur_lba, 0, batch, clone_chunk)) {
                        int err = g_xhci_last_err ? g_xhci_last_err : g_ehci_last_err;
                        klog("[-] CLONE_DISK: WRITE failed @ LBA ");
                        klog_dec(cur_lba);
                        klog(" err=");
                        klog_dec((UINT64)err);
                        klog("\n");
                        return (UINT64)(-(INT64)(2000 + err));
                    }
                }

                copied += batch;
                __asm__ volatile("sti");
                task_yield();
                __asm__ volatile("cli");
            }

            return (UINT64)copied;
        }

        case SYS_FINALIZE_SETUP: {
            SystemConfig *ucfg = (SystemConfig *)USER_PTR(a1);
            UINT32 sz = (UINT32)a2;
            if (!ucfg || sz < sizeof(SystemConfig)) return (UINT64)-1;

            SystemConfig cfg;
            __builtin_memcpy(&cfg, ucfg, sizeof(SystemConfig));
            cfg.username[sizeof(cfg.username) - 1] = '\0';
            cfg.password[sizeof(cfg.password) - 1] = '\0';
            cfg.pcname[sizeof(cfg.pcname) - 1] = '\0';
            cfg.password_hash[sizeof(cfg.password_hash) - 1] = '\0';
            cfg.setup_completed = 1;
            if (cfg.magic[0] != 'V') {
                __builtin_memcpy(cfg.magic, "VELO_CFG", 8);
            }
            if (!cfg.username[0] || !cfg.password[0]) return (UINT64)-5;
            velo_password_hash(cfg.username, cfg.password, cfg.password_hash);
            __builtin_memset(cfg.password, 0, sizeof(cfg.password));

            vfs_node_t *cfg_node = vfs_resolve_path("/etc/velo.conf");
            if (!cfg_node || !cfg_node->device) return (UINT64)-2;
            int written = vfs_write_file("/etc/velo.conf", &cfg, sizeof(SystemConfig));
            if (written != (int)sizeof(SystemConfig)) return (UINT64)-3;

            SystemConfig verify;
            if (vfs_read_file("/etc/velo.conf", &verify, sizeof(verify)) !=
                    (int)sizeof(verify) ||
                __builtin_memcmp(&verify, &cfg, sizeof(cfg)) != 0) {
                return (UINT64)-4;
            }

            char hostname[48];
            UINT32 hostname_len = 0;
            while (cfg.pcname[hostname_len] && hostname_len < sizeof(hostname) - 2) {
                hostname[hostname_len] = cfg.pcname[hostname_len];
                hostname_len++;
            }
            hostname[hostname_len++] = '\n';
            hostname[hostname_len] = '\0';
            if (vfs_write_file("/etc/hostname", hostname, hostname_len) !=
                (int)hostname_len) {
                return (UINT64)-6;
            }

            if (g_last_cloned_port && g_last_cloned_port != ahci_get_boot_port()) {
                vfs_mkdir("/mnt");
                if (vfs_mount("/mnt", g_last_cloned_port, &g_ext4_fs_ops)) {
                    int dst_w = vfs_write_file("/mnt/etc/velo.conf", &cfg, sizeof(SystemConfig));
                    SystemConfig dst_verify;
                    if (dst_w != (int)sizeof(SystemConfig) ||
                        vfs_read_file("/mnt/etc/velo.conf", &dst_verify, sizeof(dst_verify)) != (int)sizeof(dst_verify) ||
                        __builtin_memcmp(&dst_verify, &cfg, sizeof(cfg)) != 0) {
                        klog("[-] SYS_FINALIZE_SETUP: /etc/velo.conf auf Ziellaufwerk fehlgeschlagen!\n");
                        return (UINT64)-7;
                    }
                    klog("[+] SYS_FINALIZE_SETUP: /etc/velo.conf erfolgreich auf Ziellaufwerk geschrieben.\n");
                    vfs_write_file("/mnt/etc/hostname", hostname, hostname_len);
                } else {
                    klog("[-] SYS_FINALIZE_SETUP: ext4-Mount von Ziellaufwerk auf /mnt fehlgeschlagen!\n");
                    return (UINT64)-8;
                }
            }

            strncpy(g_user_name_active, cfg.username, 31);
            g_user_name_active[31] = '\0';
            strncpy(g_pc_name_active, cfg.pcname, 31);
            g_pc_name_active[31] = '\0';
            kernel_set_system_config(&cfg);
            keyboard_set_layout(cfg.lang);
            vfs_setup_fhs_tree(g_user_name_active);
            g_has_config_global = 1;
            return 0;
        }

        case SYS_SOCKET_OPEN:
            return (UINT64)net_socket_open((const char *)a1, (UINT16)a2, (int)a3);
        case SYS_SOCKET_SEND:
            return (UINT64)net_socket_send((int)a1, (const void *)a2, (int)a3);
        case SYS_SOCKET_RECV:
            return (UINT64)net_socket_recv((int)a1, (void *)a2, (int)a3);
        case SYS_SOCKET_CLOSE:
            net_socket_close((int)a1);
            return 0;
        case SYS_HTTP_GET:
            return (UINT64)net_http_get((const char *)a1, (char *)a2, (int)a3);
        case SYS_DNS_RESOLVE:
            return (UINT64)net_dns_resolve((const char *)a1);

        case SYS_DYNAMIC_LOAD: {
            const char *path = (const char *)USER_PTR(a1);
            const char *lib_name = (const char *)USER_PTR(a2);
            if (!path || !lib_name) return (UINT64)-1;
            return (UINT64)loader_load_library(path, lib_name);
        }
        case SYS_DYNAMIC_UNLOAD: {
            const char *lib_name = (const char *)USER_PTR(a1);
            if (!lib_name) return (UINT64)-1;
            return (UINT64)loader_unload_library(lib_name);
        }
        case SYS_DYNAMIC_SYMBOL: {
            const char *symbol_name = (const char *)USER_PTR(a1);
            if (!symbol_name) return (UINT64)0;
            return (UINT64)(UINTN)loader_resolve_symbol(symbol_name);
        }

        case SYS_WM_DISPATCH_EVENT: {
            UserEvent *ev = (UserEvent *)USER_PTR(a1);
            if (!ev) return (UINT64)-1;
            if (g_active_win >= 0) {
                gfx_push_event(g_active_win, ev);
            }
            return 0;
        }

        case SYS_SYSTEM_REBOOT:
            acpi_reboot();
            return 0;

        case SYS_SYSTEM_SHUTDOWN:
            acpi_poweroff();
            return 0;
    }

    return (UINT64)-1;
}

static int find_and_read_app(const char *filename) {
    if (!g_app_buffer) {
        g_app_buffer = (UINT8 *)pmm_alloc_contiguous_low(APP_BUFFER_SIZE / PAGE_SIZE);
        if (!g_app_buffer) return 0;
    }

    int n = vfs_read_file(filename, g_app_buffer, APP_BUFFER_SIZE);
    if (n > 0) return n;

    char path_buf[160];
    const char *prefixes[] = { "/bin/", "/usr/bin/", "/apps/", "/" };
    for (int i = 0; i < 4; i++) {
        int pos = 0;
        const char *p = prefixes[i];
        while (*p && pos < 150) path_buf[pos++] = *p++;
        const char *f = filename;
        while (*f && pos < 159) path_buf[pos++] = *f++;
        path_buf[pos] = '\0';

        n = vfs_read_file(path_buf, g_app_buffer, APP_BUFFER_SIZE);
        if (n > 0) return n;
    }
    return 0;
}

int load_and_run_app(const char *filename) {
    if (!filename) return 0;
    int file_size = find_and_read_app(filename);
    if (file_size <= 0) {
        klog("[LOADER] App-Datei nicht lesbar: ");
        klog(filename);
        klog("\n");
        return 0;
    }

    Elf64_Ehdr *ehdr = (Elf64_Ehdr *)g_app_buffer;
    if (ehdr->e_ident[0] != 0x7F || ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L' || ehdr->e_ident[3] != 'F') {
        klog("[LOADER] Ungueltiges ELF: ");
        klog(filename);
        klog("\n");
        return 0;
    }

    int slot = -1;
    for (int i = 1; i < MAX_TASKS; i++) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_DEAD) {
            slot = i;
            break;
        }
    }
    if (slot == -1) {
        klog("[LOADER] Keine freien Task-Slots fuer ");
        klog(filename);
        klog("\n");
        return 0;
    }

    Elf64_Phdr *phdrs = (Elf64_Phdr *)(g_app_buffer + ehdr->e_phoff);
    UINT64 max_vaddr = 0;
    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdrs[i].p_type == 1) {
            UINT64 seg_end = phdrs[i].p_vaddr + phdrs[i].p_memsz;
            if (seg_end > max_vaddr) max_vaddr = seg_end;
        }
    }
    if (max_vaddr == 0 || max_vaddr > APP_MAX_EXEC_SIZE) {
        klog("[LOADER] Ungueltige Segmentgroesse: ");
        klog(filename);
        klog("\n");
        return 0;
    }

    UINTN exec_pages = (UINTN)((max_vaddr + PAGE_SIZE - 1) / PAGE_SIZE);
    UINTN exec_bytes = exec_pages * PAGE_SIZE;

    UINT8 *exec_dest = (UINT8 *)pmm_alloc_contiguous_low(exec_pages);
    if (!exec_dest) {
        klog("[LOADER] Kein Speicher fuer App: ");
        klog(filename);
        klog("\n");
        return 0;
    }

    UINT64 *app_pml4 = vmm_create_address_space();
    if (!app_pml4) {
        pmm_free_contiguous(exec_dest, exec_pages);
        klog("[LOADER] Kein Adressraum fuer ");
        klog(filename);
        klog("\n");
        return 0;
    }

    loader_load_library("/usr/lib/libvelo.so", "libvelo.so");
    loader_map_all_to_pml4(app_pml4);

    UINT64 base_addr = (UINT64)(UINTN)exec_dest;

    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdrs[i].p_type == 1) {
            if (phdrs[i].p_vaddr + phdrs[i].p_filesz <= exec_bytes) {
                memcpy(exec_dest + phdrs[i].p_vaddr,
                       g_app_buffer + phdrs[i].p_offset,
                       phdrs[i].p_filesz);
            }
            if (phdrs[i].p_memsz > phdrs[i].p_filesz) {
                size_t bss_start = (size_t)(phdrs[i].p_vaddr + phdrs[i].p_filesz);
                size_t bss_size  = (size_t)(phdrs[i].p_memsz - phdrs[i].p_filesz);
                if (bss_start + bss_size <= exec_bytes) {
                    memset(exec_dest + bss_start, 0, bss_size);
                }
            }

            UINT64 virt_start = (base_addr + phdrs[i].p_vaddr) & ~0xFFFULL;
            UINT64 virt_end   = (base_addr + phdrs[i].p_vaddr + phdrs[i].p_memsz + 4095) & ~0xFFFULL;
            for (UINT64 va = virt_start; va < virt_end; va += PAGE_SIZE) {
                vmm_map_page(app_pml4, va, va, PAGE_WRITABLE | PAGE_USER);
            }
        }
    }

    if (ehdr->e_shoff != 0 && ehdr->e_shnum > 0) {
        Elf64_Shdr *shdrs = (Elf64_Shdr *)(g_app_buffer + ehdr->e_shoff);

        for (int s = 0; s < ehdr->e_shnum; s++) {
            if (shdrs[s].sh_type == 4) {
                Elf64_Rela *relas = (Elf64_Rela *)(g_app_buffer + shdrs[s].sh_offset);
                size_t num_relas = shdrs[s].sh_size / sizeof(Elf64_Rela);

                Elf64_Shdr *symtab_hdr = (shdrs[s].sh_link < ehdr->e_shnum) ? &shdrs[shdrs[s].sh_link] : NULL;
                VeloElf64_Sym *symtab  = symtab_hdr ? (VeloElf64_Sym *)(g_app_buffer + symtab_hdr->sh_offset) : NULL;
                Elf64_Shdr *strtab_hdr = (symtab_hdr && symtab_hdr->sh_link < ehdr->e_shnum) ? &shdrs[symtab_hdr->sh_link] : NULL;
                char *strtab           = strtab_hdr ? (char *)(g_app_buffer + strtab_hdr->sh_offset) : NULL;

                for (size_t r = 0; r < num_relas; r++) {
                    UINT32 type    = (UINT32)(relas[r].r_info & 0xFFFFFFFF);
                    UINT32 sym_idx = (UINT32)(relas[r].r_info >> 32);
                    UINT64 offset  = relas[r].r_offset;

                    if (offset + sizeof(UINT64) <= exec_bytes) {
                        UINT64 *target = (UINT64*)(exec_dest + offset);

                        if (type == 8) {
                            *target = base_addr + (UINT64)relas[r].r_addend;
                        } else if ((type == 7 || type == 6 || type == 1) && symtab && strtab) {
                            const char *sym_name = strtab + symtab[sym_idx].st_name;
                            void *sym_addr = loader_resolve_symbol(sym_name);
                            if (sym_addr) {
                                *target = (UINT64)(UINTN)sym_addr + (UINT64)relas[r].r_addend;
                            }
                        }
                    }
                }
            }
        }
    }

    UINT64 entry_point = base_addr + ehdr->e_entry;
    int task_id = task_create_user(filename, entry_point, app_pml4,
                                   0x20000000ULL, 0x40000000ULL);
    if (task_id < 0) {
        vmm_destroy_address_space(app_pml4);
        pmm_free_contiguous(exec_dest, exec_pages);
        klog("[LOADER] User-Task konnte nicht angelegt werden: ");
        klog(filename);
        klog("\n");
        return 0;
    }

    g_tasks[task_id].exec_base = base_addr;
    g_tasks[task_id].exec_pages = exec_pages;
    klog("[LOADER] App "); klog(filename); klog(" @ 0x"); klog_hex(base_addr); klog("\n");
    return task_id;
}