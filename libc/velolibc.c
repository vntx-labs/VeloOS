#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <velo/syscall.h>

extern int main(int argc, char **argv);

// ====================================================
// LOW-LEVEL GRAFIK PRIMITIVES (FÜR ALLE GUI APPS)
// ====================================================
void velo_draw_rect_col(int win_id, int x, int y, int w, int h, UINT32 col) {
    UINT64 p1 = ((UINT64)x << 32) | (UINT32)y;
    UINT64 p2 = ((UINT64)w << 32) | (UINT32)h;
    velo_syscall(SYS_DRAW_RECT_COL, (UINT64)win_id, p1, p2, (UINT64)col);
}

void velo_draw_gradient(int win_id, int x, int y, int w, int h, UINT32 top_col, UINT32 bot_col) {
    UINT64 p1 = ((UINT64)x << 32) | (UINT32)y;
    UINT64 p2 = ((UINT64)w << 32) | (UINT32)h;
    UINT64 cols = ((UINT64)top_col << 32) | (UINT32)bot_col;
    velo_syscall(SYS_DRAW_GRADIENT, (UINT64)win_id, p1, p2, cols);
}

void velo_draw_text_col(int win_id, const char *text, int x, int y, UINT32 col) {
    UINT64 p_col = ((UINT64)y << 32) | (UINT32)col;
    velo_syscall(SYS_DRAW_TEXT_COL, (UINT64)win_id, (UINT64)text, (UINT64)x, p_col);
}

void velo_draw_rect(int win_id, int x, int y, int w, int h) {
    velo_draw_rect_col(win_id, x, y, w, h, 0x0093C5FD);
}

void velo_draw_text(int win_id, const char *text, int x, int y) {
    velo_draw_text_col(win_id, text, x, y, 0x00FFFFFF);
}

int velo_create_window(const char *title, int w, int h) {
    return (int)velo_syscall(SYS_CREATE_WINDOW, (UINT64)title, (UINT64)w, (UINT64)h, 0);
}

void velo_clear_window(int win_id) {
    velo_syscall(SYS_CLEAR_WINDOW, (UINT64)win_id, 0, 0, 0);
}

void velo_mark_dirty(void) {
    velo_syscall(SYS_MARK_DIRTY, 0, 0, 0, 0);
}

void velo_sleep(UINT32 ticks) {
    velo_syscall(SYS_TASK_SLEEP, (UINT64)ticks, 0, 0, 0);
}

void velo_yield(void) {
    velo_syscall(SYS_TASK_YIELD, 0, 0, 0, 0);
}

// ====================================================
// STANDARD I/O FILE STRUKTUREN & FILE DESKRIPTOREN
// ====================================================
#define MAX_OPEN_FILES 16

typedef struct VeloFile {
    int fd;
    char path[128];
    UINT32 offset;
    UINT32 size;
    int is_eof;
    int mode; // 1 = read, 2 = write, 3 = append
} VeloFile;

static VeloFile g_file_pool[MAX_OPEN_FILES];

static char _stdout_dummy = 1;
static char _stderr_dummy = 2;
static char _stdin_dummy  = 0;
void *stdout = (void*)&_stdout_dummy;
void *stderr = (void*)&_stderr_dummy;
void *stdin  = (void*)&_stdin_dummy;

static char g_stdout_ram_buf[32768];
static size_t g_stdout_ram_pos = 0;

static void flush_stdout_to_disk(void) {
    if (g_stdout_ram_pos == 0) return;
    velo_write_file("/tmp/stdout.dat", g_stdout_ram_buf, (UINT32)g_stdout_ram_pos);
}

// C++ Konstruktoren
extern void (*__init_array_start[])(void) __attribute__((weak));
extern void (*__init_array_end[])(void) __attribute__((weak));

__attribute__((used)) void init_cpp_ctors(void) {
    if (__init_array_start && __init_array_end) {
        size_t count = (size_t)(__init_array_end - __init_array_start);
        if (count > 0 && count < 4096) {
            for (size_t i = 0; i < count; i++) {
                if (__init_array_start[i]) __init_array_start[i]();
            }
        }
    }
}

// ====================================================
// BEFEHLSZEILEN-ARGUMENTE (ARGC, ARGV)
// ====================================================
static char g_cmdline_buf[1024];
static char *g_cmd_argv[64];

static int prepare_cmdline_args(void) {
    int bytes = velo_read_file("/tmp/cmdline.dat", g_cmdline_buf, sizeof(g_cmdline_buf) - 1);
    if (bytes <= 0) {
        g_cmd_argv[0] = "app";
        g_cmd_argv[1] = NULL;
        return 1;
    }
    g_cmdline_buf[bytes] = '\0';

    int argc = 0;
    char *p = g_cmdline_buf;
    char in_quote = 0;

    while (*p && argc < 63) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        g_cmd_argv[argc++] = p;
        while (*p) {
            if (!in_quote && (*p == '\'' || *p == '"')) {
                in_quote = *p;
            } else if (in_quote && *p == in_quote) {
                in_quote = 0;
            } else if (!in_quote && isspace((unsigned char)*p)) {
                break;
            }
            p++;
        }
        if (*p) *p++ = '\0';
    }
    g_cmd_argv[argc] = NULL;
    return (argc > 0) ? argc : 1;
}

// ====================================================
// RING 3 USERLAND ENTRY POINT (CPL=3)
// ====================================================
void __libc_entry(void) {
    g_stdout_ram_pos = 0;
    for (int i = 0; i < MAX_OPEN_FILES; i++) g_file_pool[i].fd = -1;

    init_cpp_ctors();
    int argc = prepare_cmdline_args();
    int exit_code = main(argc, g_cmd_argv);
    exit(exit_code);
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "movw $0x1B, %ax\n\t"
        "movw %ax, %ds\n\t"
        "movw %ax, %es\n\t"
        "xorq %rbp, %rbp\n\t"
        "andq $-16, %rsp\n\t"
        "call __libc_entry\n\t"
        "1: pause; jmp 1b\n\t"
    );
}

// ====================================================
// MODERNE UI WIDGETS & KONTROLLEN (TEXTBOX, BUTTONS)
// ====================================================

/*
 * Zeichnet ein modernes, responsives Textfeld mit sofort erkennbarem Fokus!
 * - Bei Fokus: Strahlender Neon-Cyan-Rahmen, dunkler Hintergrund und vertikaler Cursor '|'
 * - Inaktiv: Dezenter Rahmen, Platzhaltertext
 */
void velo_ui_draw_textbox(int win_id, int x, int y, int w, int h, 
                          const char *text, int cursor_pos, 
                          int is_focused, int is_password, const char *placeholder) {
    if (w <= 0 || h <= 0) return;

    UINT32 bg_col     = is_focused ? 0x00060E18 : 0x000F172A;
    UINT32 border_col = is_focused ? 0x0038BDF8 : 0x00334155;
    UINT32 glow_col   = is_focused ? 0x000284C7 : 0x001E293B;

    // 1. Hintergrund & Rahmen mit Glow-Effekt
    velo_draw_gradient(win_id, x, y, w, h, bg_col, bg_col);
    velo_draw_rect_col(win_id, x, y, w, 1, border_col);
    velo_draw_rect_col(win_id, x, y + h - 1, w, 1, border_col);
    velo_draw_rect_col(win_id, x, y, 1, h, border_col);
    velo_draw_rect_col(win_id, x + w - 1, y, 1, h, border_col);

    // Innerer Akzentrand bei aktivem Fokus
    if (is_focused) {
        velo_draw_rect_col(win_id, x + 1, y + 1, w - 2, 1, glow_col);
        velo_draw_rect_col(win_id, x + 1, y + h - 2, w - 2, 1, glow_col);
    }

    int text_x = x + 10;
    int text_y = y + (h - 16) / 2;

    // 2. Platzhalter oder Inhalt
    int len = text ? (int)strlen(text) : 0;

    if (len == 0 && placeholder && !is_focused) {
        velo_draw_text_col(win_id, placeholder, text_x, text_y, 0x0064748B);
    } else if (text) {
        char display_buf[128];
        int dlen = 0;

        if (is_password) {
            while (text[dlen] && dlen < 127) {
                display_buf[dlen] = '*';
                dlen++;
            }
            display_buf[dlen] = '\0';
        } else {
            strncpy(display_buf, text, 127);
            display_buf[127] = '\0';
            dlen = (int)strlen(display_buf);
        }

        velo_draw_text_col(win_id, display_buf, text_x, text_y, is_focused ? 0x00FFFFFF : 0x00E2E8F0);

        // 3. Echter vertikaler Cursor bei Fokus
        if (is_focused) {
            int cpos = cursor_pos;
            if (cpos < 0) cpos = 0;
            if (cpos > dlen) cpos = dlen;

            int cursor_pixel_x = text_x + (cpos * 8);
            if (cursor_pixel_x < x + w - 6) {
                velo_draw_rect_col(win_id, cursor_pixel_x, text_y - 1, 2, 18, 0x0038BDF8);
            }
        }
    }
}

/* Moderner Button mit Farbverlauf, Glanzeffekt und zentriertem Label */
void velo_ui_draw_button(int win_id, int x, int y, int w, int h, const char *label, int is_primary, int is_hovered) {
    UINT32 top_col, bot_col, border_col;

    if (is_primary) {
        top_col    = is_hovered ? 0x000284C7 : 0x000369A1;
        bot_col    = is_hovered ? 0x000369A1 : 0x00075985;
        border_col = 0x0038BDF8;
    } else {
        top_col    = is_hovered ? 0x00334155 : 0x001E293B;
        bot_col    = is_hovered ? 0x001E293B : 0x000F172A;
        border_col = is_hovered ? 0x0064748B : 0x00334155;
    }

    velo_draw_gradient(win_id, x, y, w, h, top_col, bot_col);
    velo_draw_rect_col(win_id, x, y, w, 1, border_col);
    velo_draw_rect_col(win_id, x, y + h - 1, w, 1, border_col);
    velo_draw_rect_col(win_id, x, y, 1, h, border_col);
    velo_draw_rect_col(win_id, x + w - 1, y, 1, h, border_col);

    if (label) {
        int tlen = (int)strlen(label);
        int tx = x + (w - tlen * 8) / 2;
        int ty = y + (h - 16) / 2;
        velo_draw_text_col(win_id, label, tx, ty, 0x00FFFFFF);
    }
}

/* Moderner Radio-Button */
void velo_ui_draw_radio(int win_id, int x, int y, const char *label, int is_selected) {
    UINT32 box_bg     = is_selected ? 0x000B1320 : 0x000F172A;
    UINT32 border_col = is_selected ? 0x0038BDF8 : 0x00334155;

    velo_draw_gradient(win_id, x, y, 18, 18, box_bg, box_bg);
    velo_draw_rect_col(win_id, x, y, 18, 1, border_col);
    velo_draw_rect_col(win_id, x, y + 17, 18, 1, border_col);
    velo_draw_rect_col(win_id, x, y, 1, 18, border_col);
    velo_draw_rect_col(win_id, x + 17, y, 1, 18, border_col);

    if (is_selected) {
        velo_draw_gradient(win_id, x + 4, y + 4, 10, 10, 0x0038BDF8, 0x000284C7);
    }
    if (label) {
        velo_draw_text_col(win_id, label, x + 26, y + 1, is_selected ? 0x00FFFFFF : 0x0094A3B8);
    }
}

int velo_ui_textbox_handle_key(char *text, int max_len, int *cursor_pos, char key) {
    if (!text || !cursor_pos || max_len <= 1) return 0;
    int len = (int)strlen(text);
    int pos = *cursor_pos;
    if (pos > len) pos = len;
    if (pos < 0) pos = 0;

    if (key == KEY_LEFT || key == (char)0x84) {
        if (pos > 0) { *cursor_pos = pos - 1; return 1; }
        return 0;
    } else if (key == KEY_RIGHT || key == (char)0x85) {
        if (pos < len) { *cursor_pos = pos + 1; return 1; }
        return 0;
    } else if (key == KEY_HOME || key == (char)0x86) {
        *cursor_pos = 0;
        return 1;
    } else if (key == KEY_END || key == (char)0x87) {
        *cursor_pos = len;
        return 1;
    } else if (key == KEY_DELETE || key == (char)0x88 || (unsigned char)key == 0x7F) {
        if (pos < len) {
            for (int i = pos; i < len; i++) text[i] = text[i + 1];
            return 1;
        }
        return 0;
    } else if (key == '\b') {
        if (pos > 0) {
            for (int i = pos - 1; i < len; i++) text[i] = text[i + 1];
            *cursor_pos = pos - 1;
            return 1;
        }
        return 0;
    } else if ((unsigned char)key >= 32 && (unsigned char)key < 127 && len < max_len - 1) {
        for (int i = len; i >= pos; i--) text[i + 1] = text[i];
        text[pos] = key;
        *cursor_pos = pos + 1;
        return 1;
    }
    return 0;
}

int velo_ui_textbox_handle_click(const char *text, int *cursor_pos, int click_x, int box_text_start_x, int char_w) {
    if (!text || !cursor_pos || char_w <= 0) return 0;
    int len = (int)strlen(text);
    int cpos = (click_x - box_text_start_x + (char_w / 2)) / char_w;
    if (cpos < 0) cpos = 0;
    if (cpos > len) cpos = len;
    *cursor_pos = cpos;
    return 1;
}

int velo_poll_event(int win, velo_event_t *ev) {
    if (!ev) return -1;
    memset(ev, 0, sizeof(velo_event_t));
    return (int)velo_syscall(SYS_GET_EVENT, (UINT64)win, (UINT64)ev, 0, 0);
}

// ====================================================
// STANDARD POSIX DATEI-OPERATIONEN (FOPEN, FREAD, ETC.)
// ====================================================
void* fopen(const char *filename, const char *mode) {
    if (!filename || !mode) return NULL;
    int slot = -1;
    for (int i = 0; i < MAX_OPEN_FILES; i++) {
        if (g_file_pool[i].fd == -1) { slot = i; break; }
    }
    if (slot == -1) return NULL;

    VeloFile *f = &g_file_pool[slot];
    strncpy(f->path, filename, 127);
    f->path[127] = '\0';
    f->offset = 0;
    f->is_eof = 0;
    f->fd = slot + 10;

    if (strchr(mode, 'w')) {
        f->mode = 2;
        f->size = 0;
        char empty = '\0';
        velo_write_file(f->path, &empty, 0);
    } else if (strchr(mode, 'a')) {
        f->mode = 3;
        static char tmp[4096];
        int s = velo_read_file(f->path, tmp, sizeof(tmp));
        f->size = (s > 0) ? s : 0;
        f->offset = f->size;
    } else {
        f->mode = 1;
        static char tmp[4096];
        int s = velo_read_file(f->path, tmp, sizeof(tmp));
        f->size = (s > 0) ? s : 0;
    }

    return (void*)f;
}

int fclose(void *stream) {
    if (!stream) return -1;
    if (stream == stdout || stream == stderr || stream == stdin) return 0;
    VeloFile *f = (VeloFile*)stream;
    f->fd = -1;
    return 0;
}

size_t fread(void *ptr, size_t size, size_t nmemb, void *stream) {
    if (!ptr || size == 0 || nmemb == 0 || !stream) return 0;
    VeloFile *f = (VeloFile*)stream;
    size_t total = size * nmemb;

    static char file_buf[65536];
    int n = velo_read_file(f->path, file_buf, sizeof(file_buf));
    if (n <= 0 || f->offset >= (UINT32)n) {
        f->is_eof = 1;
        return 0;
    }

    size_t avail = (size_t)n - f->offset;
    size_t to_copy = total < avail ? total : avail;
    memcpy(ptr, file_buf + f->offset, to_copy);
    f->offset += (UINT32)to_copy;

    if (f->offset >= (UINT32)n) f->is_eof = 1;
    return to_copy / size;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, void *stream) {
    if (!ptr || size == 0 || nmemb == 0) return 0;
    size_t total = size * nmemb;

    if (stream == stdout || stream == stderr) {
        if (g_stdout_ram_pos + total < sizeof(g_stdout_ram_buf) - 1) {
            memcpy(g_stdout_ram_buf + g_stdout_ram_pos, ptr, total);
            g_stdout_ram_pos += total;
            g_stdout_ram_buf[g_stdout_ram_pos] = '\0';
        }
        return total;
    }

    VeloFile *f = (VeloFile*)stream;
    velo_write_file(f->path, ptr, (UINT32)total);
    f->offset += (UINT32)total;
    return nmemb;
}

int fseek(void *stream, long offset, int whence) {
    if (!stream) return -1;
    VeloFile *f = (VeloFile*)stream;
    if (whence == 0) f->offset = (UINT32)offset;
    else if (whence == 1) f->offset += (UINT32)offset;
    else if (whence == 2) f->offset = f->size + (UINT32)offset;
    f->is_eof = 0;
    return 0;
}

long ftell(void *stream) {
    if (!stream) return -1;
    VeloFile *f = (VeloFile*)stream;
    return (long)f->offset;
}

void rewind(void *stream) {
    fseek(stream, 0, 0);
}

int feof(void *stream) {
    if (!stream) return 1;
    VeloFile *f = (VeloFile*)stream;
    return f->is_eof;
}

int remove(const char *filename) {
    return velo_delete_file(filename);
}

// ====================================================
// STRING- & SPEICHER-FUNKTIONEN
// ====================================================
size_t strlen(const char *s) {
    size_t len = 0;
    while (s && s[len]) len++;
    return len;
}

char *strcpy(char *dest, const char *src) {
    size_t i = 0;
    while (src && src[i]) { dest[i] = src[i]; i++; }
    dest[i] = '\0';
    return dest;
}

char *strncpy(char *dest, const char *src, size_t n) {
    size_t i = 0;
    while (i < n && src && src[i]) { dest[i] = src[i]; i++; }
    while (i < n) { dest[i] = '\0'; i++; }
    return dest;
}

char *strdup(const char *s) {
    if (!s) return NULL;
    size_t len = strlen(s);
    char *res = (char*)malloc(len + 1);
    if (res) memcpy(res, s, len + 1);
    return res;
}

char *strndup(const char *s, size_t n) {
    if (!s) return NULL;
    size_t len = 0;
    while (len < n && s[len]) len++;
    char *res = (char*)malloc(len + 1);
    if (res) {
        memcpy(res, s, len);
        res[len] = '\0';
    }
    return res;
}

char *strcat(char *dest, const char *src) {
    size_t dlen = strlen(dest);
    size_t i = 0;
    while (src && src[i]) { dest[dlen + i] = src[i]; i++; }
    dest[dlen + i] = '\0';
    return dest;
}

int strcmp(const char *s1, const char *s2) {
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

int strncmp(const char *s1, const char *s2, size_t n) {
    if (!s1 || !s2 || n == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        if (s1[i] != s2[i] || !s1[i]) return (int)(unsigned char)s1[i] - (int)(unsigned char)s2[i];
    }
    return 0;
}

int strcasecmp(const char *s1, const char *s2) {
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);
    while (*s1 && *s2) {
        char c1 = tolower((unsigned char)*s1);
        char c2 = tolower((unsigned char)*s2);
        if (c1 != c2) return (unsigned char)c1 - (unsigned char)c2;
        s1++; s2++;
    }
    return (unsigned char)tolower((unsigned char)*s1) - (unsigned char)tolower((unsigned char)*s2);
}

int strncasecmp(const char *s1, const char *s2, size_t n) {
    if (!s1 || !s2 || n == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        if (!s1[i] || !s2[i]) return (unsigned char)tolower((unsigned char)s1[i]) - (unsigned char)tolower((unsigned char)s2[i]);
        char c1 = tolower((unsigned char)s1[i]);
        char c2 = tolower((unsigned char)s2[i]);
        if (c1 != c2) return (unsigned char)c1 - (unsigned char)c2;
    }
    return 0;
}

char *strchr(const char *s, int c) {
    if (!s) return NULL;
    while (*s) {
        if (*s == (char)c) return (char*)s;
        s++;
    }
    return (c == 0) ? (char*)s : NULL;
}

char *strrchr(const char *s, int c) {
    if (!s) return NULL;
    const char *last = NULL;
    do {
        if (*s == (char)c) last = s;
    } while (*s++);
    return (char*)last;
}

char *strstr(const char *haystack, const char *needle) {
    if (!haystack || !needle) return NULL;
    if (!*needle) return (char*)haystack;
    for (size_t i = 0; haystack[i]; i++) {
        size_t k = 0;
        while (needle[k] && haystack[i + k] == needle[k]) k++;
        if (!needle[k]) return (char*)&haystack[i];
    }
    return NULL;
}

char *strtok_r(char *str, const char *delim, char **saveptr) {
    char *s = str ? str : *saveptr;
    if (!s) return NULL;

    while (*s && strchr(delim, *s)) s++;
    if (!*s) {
        *saveptr = NULL;
        return NULL;
    }

    char *token = s;
    while (*s && !strchr(delim, *s)) s++;
    if (*s) {
        *s = '\0';
        *saveptr = s + 1;
    } else {
        *saveptr = NULL;
    }
    return token;
}

static char *g_strtok_ctx = NULL;
char *strtok(char *str, const char *delim) {
    return strtok_r(str, delim, &g_strtok_ctx);
}

void *memcpy(void *dest, const void *src, size_t n) {
    char *d = (char*)dest;
    const char *s = (const char*)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dest;
}

void *memmove(void *dest, const void *src, size_t n) {
    char *d = (char*)dest;
    const char *s = (const char*)src;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dest;
}

void *memset(void *s, int c, size_t n) {
    char *p = (char*)s;
    for (size_t i = 0; i < n; i++) p[i] = (char)c;
    return s;
}

int memcmp(const void *s1, const void *s2, size_t n) {
    const unsigned char *p1 = (const unsigned char*)s1;
    const unsigned char *p2 = (const unsigned char*)s2;
    for (size_t i = 0; i < n; i++) {
        if (p1[i] != p2[i]) return (int)p1[i] - (int)p2[i];
    }
    return 0;
}

// ====================================================
// HEAP ALLOKATOR MIT BLOCK-COALESCING
// ====================================================
typedef struct block_header {
    size_t size;
    int is_free;
    struct block_header *next;
} block_header_t;

static block_header_t *g_heap_head = NULL;

void *malloc(size_t size) {
    if (size == 0) return NULL;
    size_t aligned_size = (size + 15) & ~15;
    block_header_t *curr = g_heap_head;
    block_header_t *prev = NULL;

    while (curr) {
        if (curr->is_free && curr->size >= aligned_size) {
            if (curr->size >= aligned_size + sizeof(block_header_t) + 32) {
                block_header_t *next_block = (block_header_t*)((char*)(curr + 1) + aligned_size);
                next_block->size = curr->size - aligned_size - sizeof(block_header_t);
                next_block->is_free = 1;
                next_block->next = curr->next;
                curr->size = aligned_size;
                curr->next = next_block;
            }
            curr->is_free = 0;
            return (void*)(curr + 1);
        }
        prev = curr;
        curr = curr->next;
    }

    size_t chunk_size = aligned_size + sizeof(block_header_t);
    if (chunk_size < 65536) chunk_size = 65536;

    block_header_t *block = (block_header_t*)(void*)velo_syscall(SYS_HEAP_ALLOC, chunk_size, 0, 0, 0);
    if (!block) return NULL;

    block->size = chunk_size - sizeof(block_header_t);
    block->is_free = 0;
    block->next = NULL;

    if (prev) prev->next = block;
    else g_heap_head = block;

    return (void*)(block + 1);
}

void free(void *ptr) {
    if (!ptr) return;
    block_header_t *block = ((block_header_t*)ptr) - 1;
    block->is_free = 1;

    block_header_t *curr = g_heap_head;
    while (curr && curr->next) {
        if (curr->is_free && curr->next->is_free &&
            (char*)(curr + 1) + curr->size == (char*)curr->next) {
            curr->size += sizeof(block_header_t) + curr->next->size;
            curr->next = curr->next->next;
        } else {
            curr = curr->next;
        }
    }
}

void *calloc(size_t nmemb, size_t size) {
    size_t total = nmemb * size;
    void *ptr = malloc(total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }

    block_header_t *block = ((block_header_t*)ptr) - 1;
    if (block->size >= size) return ptr;

    void *new_ptr = malloc(size);
    if (new_ptr) {
        memcpy(new_ptr, ptr, block->size);
        free(ptr);
    }
    return new_ptr;
}

void exit(int status) {
    flush_stdout_to_disk();
    velo_syscall(SYS_EXIT, (UINT64)status, 0, 0, 0);
    while (1) {}
}

int atoi(const char *s) {
    int res = 0, sign = 1;
    while (isspace((unsigned char)*s)) s++;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') s++;
    while (isdigit((unsigned char)*s)) { res = res * 10 + (*s - '0'); s++; }
    return res * sign;
}

long atol(const char *s) {
    long res = 0; int sign = 1;
    while (isspace((unsigned char)*s)) s++;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') s++;
    while (isdigit((unsigned char)*s)) { res = res * 10 + (*s - '0'); s++; }
    return res * sign;
}

int abs(int j) { return (j < 0) ? -j : j; }

static void u64_to_str(UINT64 val, char *buf, int base, int is_signed) {
    char tmp[65];
    int i = 0;
    int sign = 0;

    if (is_signed && (INT64)val < 0) {
        sign = 1;
        val = (UINT64)(-(INT64)val);
    }

    if (val == 0) tmp[i++] = '0';
    else {
        while (val > 0) {
            int rem = (int)(val % (UINT64)base);
            tmp[i++] = (rem < 10) ? ('0' + rem) : ('a' + rem - 10);
            val /= (UINT64)base;
        }
    }

    if (sign) tmp[i++] = '-';

    int j = 0;
    while (i > 0) buf[j++] = tmp[--i];
    buf[j] = '\0';
}

char *itoa(int value, char *str, int base) {
    u64_to_str((UINT64)(INT64)value, str, base, 1);
    return str;
}

static unsigned long int g_next_rand = 1;
int rand(void) {
    g_next_rand = g_next_rand * 1103515245 + 12345;
    return (unsigned int)(g_next_rand / 65536) % 32768;
}
void srand(unsigned int seed) { g_next_rand = seed; }

// ====================================================
// PRINTF & FORMATIERUNG
// ====================================================
int vsnprintf(char *str, size_t size, const char *format, va_list ap) {
    if (!str || size == 0) return 0;
    size_t pos = 0;

    while (*format && pos < size - 1) {
        if (*format != '%') {
            str[pos++] = *format++;
            continue;
        }
        format++;

        int is_long = 0;
        int width = 0;
        char pad = ' ';

        while (*format == '-' || *format == '+' || *format == ' ' || *format == '0') {
            if (*format == '0') pad = '0';
            format++;
        }

        while (*format >= '0' && *format <= '9') {
            width = width * 10 + (*format - '0');
            format++;
        }

        while (*format == 'l' || *format == 'h' || *format == 'z') {
            if (*format == 'l') is_long++;
            format++;
        }

        char num_buf[64];
        num_buf[0] = '\0';

        if (*format == 'd' || *format == 'i') {
            if (is_long >= 2) {
                long long val = va_arg(ap, long long);
                u64_to_str((UINT64)val, num_buf, 10, 1);
            } else if (is_long == 1) {
                long val = va_arg(ap, long);
                u64_to_str((UINT64)val, num_buf, 10, 1);
            } else {
                int val = va_arg(ap, int);
                u64_to_str((UINT64)(INT64)val, num_buf, 10, 1);
            }
            int nlen = (int)strlen(num_buf);
            while (width > nlen && pos < size - 1) { str[pos++] = pad; width--; }
            for (size_t k = 0; num_buf[k] && pos < size - 1; k++) str[pos++] = num_buf[k];
        } else if (*format == 'u') {
            if (is_long >= 2) {
                unsigned long long val = va_arg(ap, unsigned long long);
                u64_to_str(val, num_buf, 10, 0);
            } else if (is_long == 1) {
                unsigned long val = va_arg(ap, unsigned long);
                u64_to_str((UINT64)val, num_buf, 10, 0);
            } else {
                unsigned int val = va_arg(ap, unsigned int);
                u64_to_str((UINT64)val, num_buf, 10, 0);
            }
            int nlen = (int)strlen(num_buf);
            while (width > nlen && pos < size - 1) { str[pos++] = pad; width--; }
            for (size_t k = 0; num_buf[k] && pos < size - 1; k++) str[pos++] = num_buf[k];
        } else if (*format == 'x' || *format == 'X' || *format == 'p') {
            UINT64 val;
            if (*format == 'p' || is_long >= 1) val = va_arg(ap, UINT64);
            else val = (UINT64)va_arg(ap, unsigned int);

            u64_to_str(val, num_buf, 16, 0);
            int nlen = (int)strlen(num_buf);
            while (width > nlen && pos < size - 1) { str[pos++] = pad; width--; }
            for (size_t k = 0; num_buf[k] && pos < size - 1; k++) str[pos++] = num_buf[k];
        } else if (*format == 's') {
            const char *s = va_arg(ap, const char*);
            if (!s) s = "(null)";
            int slen = (int)strlen(s);
            while (width > slen && pos < size - 1) { str[pos++] = ' '; width--; }
            while (*s && pos < size - 1) str[pos++] = *s++;
        } else if (*format == 'c') {
            char c = (char)va_arg(ap, int);
            str[pos++] = c;
        } else if (*format == '%') {
            str[pos++] = '%';
        }

        if (*format) format++;
    }
    str[pos] = '\0';
    return (int)pos;
}

int snprintf(char *str, size_t size, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int res = vsnprintf(str, size, format, ap);
    va_end(ap);
    return res;
}

int sprintf(char *str, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int res = vsnprintf(str, 2048, format, ap);
    va_end(ap);
    return res;
}

int printf(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    char buf[4096];
    int res = vsnprintf(buf, sizeof(buf), format, ap);
    va_end(ap);
    if (res > 0) {
        fwrite(buf, 1, res, stdout);
    }
    return res;
}

int puts(const char *s) {
    if (!s) return 0;
    size_t len = strlen(s);
    fwrite(s, 1, len, stdout);
    fwrite("\n", 1, 1, stdout);
    return 1;
}

int putchar(int c) {
    char ch = (char)c;
    fwrite(&ch, 1, 1, stdout);
    return c;
}

void abort(void) { exit(1); }
void __assert_fail(const char *assertion, const char *file, unsigned int line, const char *function) {
    (void)assertion; (void)file; (void)line; (void)function;
    exit(1);
}
void __stack_chk_fail(void) { exit(1); }