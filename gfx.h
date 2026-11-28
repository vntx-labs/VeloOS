#ifndef GFX_H
#define GFX_H

#include <stdint.h>
#include <stddef.h>
#include <velo/syscall.h>

#ifndef UINT32
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef uint64_t  UINTN;
#endif

typedef int32_t INT32;
#define MAX_GFX_SURFACES 16
#define SURF_PITCH 1920

/* Cursor-Typen fuer gfx_set_cursor_type() */
#define GFX_CURSOR_ARROW 0
#define GFX_CURSOR_HAND  1
#define GFX_CURSOR_IBEAM 2

/* Maximale Bildschirm- & Surface-Abmessungen */
#define GFX_MAX_W 5120
#define GFX_MAX_H 2160

#define SURF_MAX_W SURF_PITCH
#define SURF_MAX_H 1080

/* Window-Manager & Taskleiste Layout */
#define TITLE_H      28
#define BORDER        1
#define BTN_W        30
#define TASKBAR_H    40
#define START_W     110
#define DOCK_BTN_W   80
#define DOCK_BTN_GAP 4
#define DOCK_APP_COUNT 4
#define TB_BTN_MAX  190
#define MENU_W      520
#define MENU_ITEM_H  72
#define MENU_PAD      8
#define MENU_MAX      8
#define SHADOW_R     12
#define DBLCLICK_MS 400

/* Theme-Farben */
#define COL_ACCENT        0x0038BDF8u
#define COL_ACCENT_DK     0x000369A1u
#define COL_BORDER        0x00334155u
#define COL_TEXT          0x00F1F5F9u
#define COL_TEXT_DIM      0x0094A3B8u
#define COL_TB_TOP        0x001E293Bu
#define COL_TB_BOT        0x000B1220u
#define COL_TITLE_A_TOP   0x000284C7u
#define COL_TITLE_A_BOT   0x00075985u
#define COL_TITLE_I_TOP   0x00334155u
#define COL_TITLE_I_BOT   0x001E293Bu
#define COL_BTN_HOVER     0x00FFFFFFu
#define COL_CLOSE_HOVER   0x00DC2626u

/* Fixpunkt-Arithmetik */
#define FX_SHIFT 8
#define FX_FRAC (1 << FX_SHIFT)

/* Boot-Intro Timings & Konstanten */
#define INTRO_FADE_IN_MS     500
#define INTRO_FADE_OUT_MS    700
#define T_FLASH              450
#define T_A2_START          1900
#define T_COLLAPSE_START    2000
#define T_COLLAPSE_END      4400
#define T_A3_START          4400
#define T_PLANETS_START     4700
#define T_PAN_START         6600
#define T_PAN_END           7700
#define T_ZOOM_START        7000
#define T_ZOOM_END          8200
#define T_A4_START          8200
#define T_MOVE_START       10000
#define T_MOVE_END         11100
#define T_LOGO_START       10700
#define T_BAR_START        11900
#define T_TITLE_START      11500
#define T_SUB_START        12300
#define T_OUT_START        14200
#define INTRO_TOTAL_MS    (T_OUT_START + INTRO_FADE_OUT_MS)
#define INTRO_FRAME_MS      16

#define PLANET_RMAX        420
#define N_BANG             700
#define N_DUST            1800
#define N_STARS            180
#define N_PLANETS            8
#define TCOS_SYS            88
#define TSIN_SYS           240

/*
 * Ein Surface ist ein Fenster. x/y = linke obere Ecke des Fensterrahmens
 * (inkl. Titelleiste), width/height = Groesse der Zeichenflaeche (Client-Area).
 * Der Pixelpuffer hat eine feste Zeilenbreite von SURF_PITCH Pixeln.
 */
typedef struct {
    int id;
    int owner_task;
    int tty_id;
    char title[64];
    int x, y, width, height;
    int is_active;
    int is_minimized;
    int is_maximized;
    int is_closed;
    UINT32 bg_color;
    UINT32 *surface;

    UserEvent ev_queue[32];
    int ev_head;
    int ev_tail;
} GfxSurface;

/* ---- Hardware-Initialisierung ---- */
void gfx_init(void *fb_base, UINTN width, UINTN height, UINTN stride);

/* ---- 2D-Zeichenprimitive (Ziel: Master-Buffer) ---- */
void gfx_put_pixel(int x, int y, UINT32 color);
UINT32 gfx_get_pixel(int x, int y);
void gfx_clear(UINT32 color);
void gfx_draw_rect(int rx, int ry, int rw, int rh, UINT32 col);
void gfx_draw_gradient(int rx, int ry, int rw, int rh, UINT32 top_col, UINT32 bot_col);
/* Weicher Schlagschatten um das Rechteck (x,y,w,h); das Rechteck selbst bleibt frei */
void gfx_draw_shadow(int x, int y, int w, int h);
/* bg: Alpha-Byte != 0 -> Zeichenzelle wird mit bg gefuellt, sonst transparent */
void gfx_draw_text(const char *str, int x, int y, UINT32 fg, UINT32 bg);
void gfx_draw_text_console(const char *str, int x, int y, UINT32 fg, UINT32 bg);
void gfx_draw_cursor(int mx, int my);
void gfx_set_cursor_type(int type);

/* ---- Zeichnen direkt in ein Fenster (win_id = Surface-ID) ---- */
void gfx_surface_clear(int id, UINT32 col);
void gfx_surface_fill_rect(int id, int x, int y, int w, int h, UINT32 col);
void gfx_surface_gradient(int id, int x, int y, int w, int h, UINT32 top_col, UINT32 bot_col);
void gfx_surface_text(int id, const char *str, int x, int y, UINT32 fg, UINT32 bg);

/* ---- Surface-Management & Compositing ---- */
int  gfx_create_surface(int task_id, const char *title, int w, int h);
void gfx_close_surface(int id);
GfxSurface* gfx_get_surface(int id);
void gfx_blit_surface(const UINT32 *src, int src_stride, int dst_x, int dst_y, int w, int h);
void gfx_commit_master(const UINT32 *master_buf);
void gfx_swap(void);

/* Zeichnet den kompletten Desktop (Wallpaper, Fenster, Taskleiste) in den Master-Buffer.
 * Danach gfx_draw_cursor() und gfx_swap() aufrufen. */
void gfx_compositor_tick(void);
/* Frame abschliessen: Cursor zeichnen + auf den Bildschirm kopieren (nach gfx_compositor_tick) */
void gfx_present_frame(void);

/* ---- Fenster-Verwaltung & Eingabe ---- */
/* Mausdaten vom Treiber: Position in Pixeln, buttons Bit0 = links */
void gfx_handle_mouse(int x, int y, int buttons);
/* Liegt (mx,my) in der Client-Area eines Fensters? -> Surface-ID und lokale Koordinaten, sonst -1 */
int  gfx_hit_client(int mx, int my, int *lx, int *ly);
int  gfx_get_active_surface(void);
void gfx_toggle_start_menu(void);
void gfx_activate_surface(int id);
void gfx_set_active_tty(int tty_id);
void gfx_set_desktop_ready(int ready);
void gfx_reset_session(void);
void gfx_minimize_surface(int id);
void gfx_toggle_maximize(int id);
void gfx_restore_task_window(int task_id);
void gfx_close_surface_silent(int id);
/* Wird aufgerufen, wenn der Nutzer ein Fenster schliesst (z.B. um den Task zu beenden) */
void gfx_set_close_hook(void (*hook)(GfxSurface *s));
/* Eintrag im Startmenue registrieren; Rueckgabe: Index oder -1 */
int  gfx_start_menu_add(const char *label, void (*callback)(void));
/* Event-Queue eines Fensters (Ringpuffer, 31 Eintraege) */
int  gfx_push_event(int id, const UserEvent *ev);
int  gfx_pop_event(int id, UserEvent *out);

/* ---- Boot-Intro ---- */
void gfx_play_boot_intro(void);
void gfx_intro_skip(void);       /* z.B. aus dem Tastatur-Handler bei ESC */
int  gfx_intro_is_active(void);

#endif /* GFX_H */