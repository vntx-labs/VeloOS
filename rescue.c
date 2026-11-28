#include "rescue.h"
#include "klib.h"
#include "gfx.h"
#include "font.h"
#include "vfs.h"
#include "ext4.h"
#include "ahci.h"
#include "nvme.h"
#include "sched.h"
#include "keyboard.h"
#include "pmm_vmm.h"
#include "syscall.h"
#include <velo/datetime.h>
#include <velo/tty.h>

extern UINTN gop_width;
extern UINTN gop_height;
extern UINT64 g_total_ram_mb;
extern char g_cpu_brand[49];
extern char g_user_name_active[32];
extern char g_pc_name_active[32];
extern Task g_tasks[MAX_TASKS];
extern int g_current_tty;
extern int kernel_switch_tty(int tty_id);
extern int kernel_authenticate_user(const char *username, const char *password);
extern int kernel_tty_is_authenticated(int tty_id);
extern int kernel_get_datetime(VeloDateTime *out, int utc);
extern UINT64 syscall_handler_c(UINT64 num, UINT64 a1, UINT64 a2, UINT64 a3, UINT64 a4);

int g_emergency_mode = 0;

/* Terminal-Puffer */
#define TERM_MAX_COLS 160
#define TERM_MAX_ROWS 60
#define SHELL_MAX_ENV 24
#define SHELL_MAX_HISTORY 16
#define SHELL_MAX_TOKENS 64
#define SHELL_MAX_WORD 256
#define SHELL_IO_BUFFER 8192

typedef struct {
    char name[32];
    char value[256];
} ShellVariable;

typedef struct {
    int initialized;
    char cwd[256];
    char oldcwd[256];
    int last_status;
    ShellVariable vars[SHELL_MAX_ENV];
    int var_count;
    char history[SHELL_MAX_HISTORY][512];
    int history_count;
} ShellSession;

static char   g_term_buf[TERM_MAX_ROWS][TERM_MAX_COLS];
static UINT32 g_term_fg[TERM_MAX_ROWS][TERM_MAX_COLS];
static int g_term_cols = 80;
static int g_term_rows = 25;
static int g_cur_x = 0;
static int g_cur_y = 0;
static UINT32 g_cur_color = 0x00F1F5F9;
static int g_console_task_started = 0;
static ShellSession g_shell_sessions[VELO_TTY_COUNT + 1];
static ShellSession *g_shell = NULL;
static char *g_output_capture = NULL;
static UINT32 g_output_capture_len = 0;
static int g_output_capture_overflow = 0;
static char g_pipe_input[SHELL_IO_BUFFER];
static UINT32 g_pipe_input_len = 0;

/* =========================================================================
 * FRAMEBUFFER TERMINAL OUTPUT
 * ========================================================================= */

static void term_redraw(void) {
    gfx_clear(0x000F172A); /* Dunkles Schieferblau/Schwarz */

    for (int y = 0; y < g_term_rows; y++) {
        for (int x = 0; x < g_term_cols; x++) {
            char c = g_term_buf[y][x];
            if ((unsigned char)c >= 32 && (unsigned char)c != 0x7F) {
                char tmp[2] = { c, '\0' };
                gfx_draw_text_console(tmp, x * 8, y * 16, g_term_fg[y][x], 0);
            }
        }
    }

    /* Cursor zeichnen */
    gfx_draw_rect(g_cur_x * 8, g_cur_y * 16 + 14, 8, 2, 0x0038BDF8);
    gfx_swap();
}

static void term_scroll(void) {
    for (int y = 0; y < g_term_rows - 1; y++) {
        memcpy(g_term_buf[y], g_term_buf[y + 1], g_term_cols);
        memcpy(g_term_fg[y], g_term_fg[y + 1], g_term_cols * sizeof(UINT32));
    }
    memset(g_term_buf[g_term_rows - 1], ' ', g_term_cols);
    for (int x = 0; x < g_term_cols; x++) {
        g_term_fg[g_term_rows - 1][x] = g_cur_color;
    }
    g_cur_y = g_term_rows - 1;
}

static void term_putc(char c) {
    if (g_output_capture) {
        if (g_output_capture_len + 1 < SHELL_IO_BUFFER) {
            g_output_capture[g_output_capture_len++] = c;
            g_output_capture[g_output_capture_len] = '\0';
        } else {
            g_output_capture_overflow = 1;
        }
        return;
    }

    if (c == '\r') {
        g_cur_x = 0;
        return;
    }
    if (c == '\n') {
        g_cur_x = 0;
        g_cur_y++;
        if (g_cur_y >= g_term_rows) term_scroll();
        return;
    }
    if (c == '\b') {
        if (g_cur_x == 0 && g_cur_y > 0) {
            g_cur_y--;
            g_cur_x = g_term_cols - 1;
        }
        if (g_cur_x > 0) {
            g_cur_x--;
            g_term_buf[g_cur_y][g_cur_x] = ' ';
        }
        return;
    }
    if (c == '\t') {
        int tab = 4 - (g_cur_x % 4);
        while (tab--) term_putc(' ');
        return;
    }

    g_term_buf[g_cur_y][g_cur_x] = c;
    g_term_fg[g_cur_y][g_cur_x] = g_cur_color;
    g_cur_x++;

    if (g_cur_x >= g_term_cols) {
        g_cur_x = 0;
        g_cur_y++;
        if (g_cur_y >= g_term_rows) term_scroll();
    }
}

static void term_puts(const char *s) {
    if (!s) return;
    while (*s) term_putc(*s++);
    if (!g_output_capture) term_redraw();
}

static void term_set_color(UINT32 col) {
    g_cur_color = col;
}

static void term_clear(void) {
    for (int y = 0; y < g_term_rows; y++) {
        memset(g_term_buf[y], ' ', g_term_cols);
        for (int x = 0; x < g_term_cols; x++) g_term_fg[y][x] = 0x00F1F5F9;
    }
    g_cur_x = 0;
    g_cur_y = 0;
    term_redraw();
}

static int shell_name_char(char c, int first) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           c == '_' || (!first && c >= '0' && c <= '9');
}

static const char *shell_getenv(const char *name) {
    if (!g_shell || !name) return "";
    if (strcmp(name, "?") == 0) {
        static char status[16];
        kitoa(g_shell->last_status, status, 10);
        return status;
    }
    if (strcmp(name, "PWD") == 0) return g_shell->cwd;
    for (int i = 0; i < g_shell->var_count; i++) {
        if (strcmp(g_shell->vars[i].name, name) == 0)
            return g_shell->vars[i].value;
    }
    return "";
}

static int shell_setenv(const char *name, const char *value) {
    if (!g_shell || !name || !shell_name_char(name[0], 1)) return 0;
    for (int i = 1; name[i]; i++) {
        if (!shell_name_char(name[i], 0)) return 0;
    }
    for (int i = 0; i < g_shell->var_count; i++) {
        if (strcmp(g_shell->vars[i].name, name) == 0) {
            strncpy(g_shell->vars[i].value, value ? value : "",
                    sizeof(g_shell->vars[i].value) - 1);
            g_shell->vars[i].value[sizeof(g_shell->vars[i].value) - 1] = '\0';
            return 1;
        }
    }
    if (g_shell->var_count >= SHELL_MAX_ENV) return 0;
    ShellVariable *var = &g_shell->vars[g_shell->var_count++];
    strncpy(var->name, name, sizeof(var->name) - 1);
    var->name[sizeof(var->name) - 1] = '\0';
    strncpy(var->value, value ? value : "", sizeof(var->value) - 1);
    var->value[sizeof(var->value) - 1] = '\0';
    return 1;
}

static void shell_unsetenv(const char *name) {
    if (!g_shell || !name) return;
    for (int i = 0; i < g_shell->var_count; i++) {
        if (strcmp(g_shell->vars[i].name, name) != 0) continue;
        for (int j = i; j + 1 < g_shell->var_count; j++)
            g_shell->vars[j] = g_shell->vars[j + 1];
        g_shell->var_count--;
        return;
    }
}

static void shell_init_session(int tty_id) {
    if (tty_id < 1 || tty_id > VELO_TTY_COUNT) return;
    g_shell = &g_shell_sessions[tty_id];
    if (g_shell->initialized) return;

    char home[96];
    vfs_build_home_path(g_user_name_active, home, sizeof(home));
    strncpy(g_shell->cwd, home, sizeof(g_shell->cwd) - 1);
    g_shell->cwd[sizeof(g_shell->cwd) - 1] = '\0';
    strncpy(g_shell->oldcwd, home, sizeof(g_shell->oldcwd) - 1);
    g_shell->oldcwd[sizeof(g_shell->oldcwd) - 1] = '\0';
    shell_setenv("HOME", home);
    shell_setenv("USER", g_user_name_active);
    shell_setenv("HOSTNAME", g_pc_name_active);
    shell_setenv("PATH", "/bin:/usr/bin");
    shell_setenv("PWD", home);
    shell_setenv("OLDPWD", home);
    shell_setenv("PS1", "\\u@\\h:\\w$ ");
    g_shell->initialized = 1;
}

static int shell_resolve_path(const char *input, char *out, size_t out_size) {
    if (!g_shell || !out || out_size < 2) return 0;
    const char *path = (input && input[0]) ? input : g_shell->cwd;
    char combined[512];
    size_t used = 0;

    if (path[0] == '~' && (path[1] == '\0' || path[1] == '/')) {
        const char *home = shell_getenv("HOME");
        while (*home && used + 1 < sizeof(combined)) combined[used++] = *home++;
        path++;
    } else if (path[0] != '/') {
        const char *cwd = g_shell->cwd;
        while (*cwd && used + 1 < sizeof(combined)) combined[used++] = *cwd++;
        if (used > 1 && combined[used - 1] != '/') combined[used++] = '/';
    }
    while (*path && used + 1 < sizeof(combined)) {
        combined[used++] = *path == '\\' ? '/' : *path;
        path++;
    }
    if (*path) return 0;
    combined[used] = '\0';

    char normalized[512] = "/";
    size_t out_pos = 1;
    const char *cursor = combined;
    while (*cursor) {
        while (*cursor == '/') cursor++;
        if (!*cursor) break;
        const char *start = cursor;
        while (*cursor && *cursor != '/') cursor++;
        size_t length = (size_t)(cursor - start);
        if (length == 1 && start[0] == '.') continue;
        if (length == 2 && start[0] == '.' && start[1] == '.') {
            if (out_pos > 1) {
                if (normalized[out_pos - 1] == '/') out_pos--;
                while (out_pos > 1 && normalized[out_pos - 1] != '/') out_pos--;
            }
            continue;
        }
        if (out_pos > 1) normalized[out_pos++] = '/';
        if (length >= sizeof(normalized) - out_pos) return 0;
        memcpy(normalized + out_pos, start, length);
        out_pos += length;
    }
    normalized[out_pos] = '\0';
    if (out_pos >= out_size) return 0;
    memcpy(out, normalized, out_pos + 1);
    return 1;
}

/* =========================================================================
 * PARSER & DATEISYSTEM-BEFEHLE
 * ========================================================================= */

static void cmd_help(void) {
    term_set_color(0x0038BDF8);
    term_puts("VeloOS Text-Shell (POSIX-artiger interaktiver Kern):\n");
    term_set_color(0x00F1F5F9);
    term_puts("  help, pwd, cd [pfad], ls [pfad], cat [datei...]\n");
    term_puts("  echo [-n], printf, grep, wc, test, true, false\n");
    term_puts("  date [-u], time [-u]  Hardwarezeit mit Setup-Zeitzone anzeigen\n");
    term_puts("  touch, mkdir [-p], rm, cp, mv, env, export, unset\n");
    term_puts("  Befehlslisten: ;  &&  ||    Pipes: |    Umleitung: < > >>\n");
    term_puts("  Variablen: $NAME, ${NAME}, $?    Quotes: '...' und \"...\"\n");
    term_puts("  Verlauf: Pfeil hoch/runter    exit/logout, run desktop\n");
    term_puts("  reboot, poweroff, clear, ps, free, uname, hostname, whoami\n");
}

static int cmd_ls(const char *path) {
    const char *p = (path && path[0]) ? path : "/";
    VeloDirEntry entries[64];
    int count = vfs_list_dir(p, entries, 64);

    if (count < 0) {
        term_set_color(0x00EF4444);
        term_puts("Fehler: Pfad konnte nicht geoeffnet werden.\n");
        term_set_color(0x00F1F5F9);
        return 1;
    }

    for (int i = 0; i < count; i++) {
        if (entries[i].is_dir) {
            term_set_color(0x0038BDF8);
            term_puts("[DIR]  ");
        } else {
            term_set_color(0x0094A3B8);
            term_puts("[FILE] ");
        }

        term_set_color(0x00F1F5F9);
        char sz[16];
        kitoa(entries[i].size, sz, 10);
        int pad = 8 - strlen(sz);
        while (pad-- > 0) term_putc(' ');
        term_puts(sz);
        term_puts("  ");
        term_puts(entries[i].name);
        term_putc('\n');
    }
    return 0;
}

static int cmd_cat(const char *path) {
    if (!path || !path[0]) {
        term_puts("Syntax: cat <pfad>\n");
        return 2;
    }
    static char buf[4096];
    int n = vfs_read_file(path, buf, sizeof(buf) - 1);
    if (n < 0) {
        term_set_color(0x00EF4444);
        term_puts("Fehler: Datei konnte nicht gelesen werden.\n");
        term_set_color(0x00F1F5F9);
        return 1;
    }
    buf[n] = '\0';
    term_puts(buf);
    if (n > 0 && buf[n - 1] != '\n') term_putc('\n');
    return 0;
}

static void cmd_repair(void) {
    term_set_color(0x00F59E0B);
    term_puts("[*] Starte ext4-Dateisystemanalyse...\n");

    void *drive = ahci_get_primary_port();
    if (!drive) drive = ahci_get_boot_port();
    if (!drive) drive = nvme_get_device(0);

    if (!drive) {
        term_set_color(0x00EF4444);
        term_puts("[-] FEHLER: Kein gueltiges Storage-Laufwerk gefunden!\n");
        term_set_color(0x00F1F5F9);
        return;
    }

    int remount = vfs_mount("/", drive, &g_ext4_fs_ops);
    if (remount) {
        term_set_color(0x0010B981);
        term_puts("[+] ext4-Superblock validiert (0xEF53). Partition erfolgreich auf / gemountet!\n");
    } else {
        term_set_color(0x00EF4444);
        term_puts("[-] Warnung: ext4 Direkt-Mount fehlgeschlagen. VFS laeuft im Notfall-Overlay.\n");
    }

    vfs_setup_fhs_tree(g_user_name_active);
    vfs_init_everything_is_a_file();
    term_set_color(0x0010B981);
    term_puts("[+] Virtuelle Geraete (/dev, /proc, /sys) wurden wiederhergestellt.\n");
    term_set_color(0x00F1F5F9);
}

static void cmd_exec(const char *bin_path) {
    if (!bin_path || !bin_path[0]) {
        term_puts("Syntax: exec <pfad> (z.B. exec /bin/DESKTOP.BIN)\n");
        return;
    }

    term_set_color(0x0038BDF8);
    term_puts("[*] Starte Binary: ");
    term_puts(bin_path);
    term_puts("...\n");

    int pid = task_spawn_app(bin_path);
    if (pid >= 0) {
        term_set_color(0x0010B981);
        term_puts("[+] Prozess erfolgreich gestartet! PID: ");
        char buf[16];
        kitoa(pid, buf, 10);
        term_puts(buf);
        term_puts(". Uebergebe Bildschirminhalt...\n");

    } else {
        term_set_color(0x00EF4444);
        term_puts("[-] Start fehlgeschlagen! Datei existiert nicht oder Format ungueltig.\n");
        term_set_color(0x00F1F5F9);
    }
}

enum {
    SH_WORD, SH_SEMI, SH_AND, SH_OR, SH_PIPE, SH_OUT, SH_APPEND, SH_IN
};

typedef struct {
    int type;
    char text[SHELL_MAX_WORD];
} ShellToken;

static ShellToken g_shell_tokens[SHELL_MAX_TOKENS];

static int shell_append(char *out, size_t capacity, size_t *length,
                       const char *value) {
    if (!value) return 1;
    while (*value) {
        if (*length + 1 >= capacity) return 0;
        out[(*length)++] = *value++;
    }
    out[*length] = '\0';
    return 1;
}

static int shell_expand_at(const char *line, size_t *position,
                           char *out, size_t capacity, size_t *length) {
    char name[32];
    size_t name_length = 0;
    const char *value;
    (*position)++;

    if (line[*position] == '{') {
        (*position)++;
        while (line[*position] && line[*position] != '}' &&
               name_length + 1 < sizeof(name)) {
            name[name_length++] = line[(*position)++];
        }
        if (line[*position] != '}') return 0;
        (*position)++;
    } else if (line[*position] == '?') {
        name[name_length++] = '?';
        (*position)++;
    } else {
        while (line[*position] &&
               shell_name_char(line[*position], name_length == 0) &&
               name_length + 1 < sizeof(name)) {
            name[name_length++] = line[(*position)++];
        }
        if (name_length == 0) {
            return shell_append(out, capacity, length, "$");
        }
    }
    name[name_length] = '\0';
    value = shell_getenv(name);
    return shell_append(out, capacity, length, value);
}

static int shell_tokenize(const char *line, int *token_count) {
    size_t pos = 0;
    int count = 0;
    while (line[pos]) {
        while (line[pos] == ' ' || line[pos] == '\t') pos++;
        if (!line[pos] || line[pos] == '#') break;
        if (count >= SHELL_MAX_TOKENS) return 0;

        ShellToken *token = &g_shell_tokens[count];
        token->text[0] = '\0';
        token->type = SH_WORD;
        if (line[pos] == ';') {
            token->type = SH_SEMI;
            pos++;
        } else if (line[pos] == '&' && line[pos + 1] == '&') {
            token->type = SH_AND;
            pos += 2;
        } else if (line[pos] == '|' && line[pos + 1] == '|') {
            token->type = SH_OR;
            pos += 2;
        } else if (line[pos] == '|') {
            token->type = SH_PIPE;
            pos++;
        } else if (line[pos] == '>' && line[pos + 1] == '>') {
            token->type = SH_APPEND;
            pos += 2;
        } else if (line[pos] == '>') {
            token->type = SH_OUT;
            pos++;
        } else if (line[pos] == '<') {
            token->type = SH_IN;
            pos++;
        } else {
            size_t out_length = 0;
            char quote = 0;
            int started = 0;
            while (line[pos]) {
                char c = line[pos];
                if (!quote && (c == ' ' || c == '\t' || c == ';' ||
                               c == '|' || c == '>' || c == '<' ||
                               (c == '&' && line[pos + 1] == '&'))) break;
                if (!quote && c == '#' && !started) break;
                if (!quote && (c == '\'' || c == '"')) {
                    quote = c;
                    started = 1;
                    pos++;
                    continue;
                }
                if (quote && c == quote) {
                    quote = 0;
                    pos++;
                    continue;
                }
                if (c == '\\' && quote != '\'') {
                    if (!line[pos + 1]) return 0;
                    if (quote == '"' && line[pos + 1] != '$' &&
                        line[pos + 1] != '"' && line[pos + 1] != '\\') {
                        if (!shell_append(token->text, sizeof(token->text),
                                          &out_length, "\\")) return 0;
                        pos++;
                        continue;
                    }
                    pos++;
                    if (!shell_append(token->text, sizeof(token->text),
                                      &out_length, (char[]){ line[pos++], '\0' })) return 0;
                    started = 1;
                    continue;
                }
                if (c == '$' && quote != '\'') {
                    if (!shell_expand_at(line, &pos, token->text,
                                         sizeof(token->text), &out_length)) return 0;
                    started = 1;
                    continue;
                }
                if (c == '~' && !started &&
                    (line[pos + 1] == '/' || line[pos + 1] == '\0')) {
                    if (!shell_append(token->text, sizeof(token->text),
                                      &out_length, shell_getenv("HOME"))) return 0;
                    pos++;
                    started = 1;
                    continue;
                }
                if (!shell_append(token->text, sizeof(token->text),
                                  &out_length, (char[]){ c, '\0' })) return 0;
                started = 1;
                pos++;
            }
            if (quote) return 0;
            if (!started) return 0;
        }
        count++;
    }
    *token_count = count;
    return 1;
}

static int shell_validate_syntax(int token_count) {
    int stage_has_command = 0;
    int pending_redirection = 0;
    int needs_command = 0;
    int trailing_semicolon = 0;

    for (int i = 0; i < token_count; i++) {
        int type = g_shell_tokens[i].type;
        if (type == SH_WORD) {
            if (pending_redirection) {
                pending_redirection = 0;
            } else {
                stage_has_command = 1;
                needs_command = 0;
                trailing_semicolon = 0;
            }
        } else if (type == SH_IN || type == SH_OUT || type == SH_APPEND) {
            if (pending_redirection) return 0;
            pending_redirection = 1;
        } else if (type == SH_PIPE || type == SH_AND || type == SH_OR) {
            if (pending_redirection || !stage_has_command) return 0;
            stage_has_command = 0;
            needs_command = 1;
            trailing_semicolon = 0;
        } else if (type == SH_SEMI) {
            if (pending_redirection || !stage_has_command || needs_command)
                return 0;
            stage_has_command = 0;
            needs_command = 0;
            trailing_semicolon = 1;
        }
    }

    return !pending_redirection && !needs_command &&
           (stage_has_command || trailing_semicolon);
}

static int shell_mkdir_parents(const char *path) {
    char current[256];
    strncpy(current, path, sizeof(current) - 1);
    current[sizeof(current) - 1] = '\0';
    size_t length = strlen(current);
    for (size_t i = 1; i <= length; i++) {
        if (current[i] != '/' && current[i] != '\0') continue;
        char delimiter = current[i];
        current[i] = '\0';
        if (current[0] && !vfs_resolve_path(current) && !vfs_mkdir(current)) {
            current[i] = delimiter;
            return 0;
        }
        current[i] = delimiter;
    }
    return 1;
}

static int shell_assignment(const char *word, char *name, char *value) {
    const char *equal = word;
    size_t length;
    while (*equal && *equal != '=') equal++;
    if (*equal != '=') return 0;
    length = (size_t)(equal - word);
    if (!length || length >= 32) return 0;
    memcpy(name, word, length);
    name[length] = '\0';
    if (!shell_name_char(name[0], 1)) return 0;
    for (size_t i = 1; i < length; i++)
        if (!shell_name_char(name[i], 0)) return 0;
    strncpy(value, equal + 1, 255);
    value[255] = '\0';
    return 1;
}

static int shell_grep(int argc, char **argv) {
    if (argc < 2) {
        term_puts("grep: Muster fehlt\n");
        return 2;
    }
    const char *pattern = argv[1];
    int found = 0;
    if (argc == 2 && g_pipe_input_len) {
        const char *line = g_pipe_input;
        const char *end = line + g_pipe_input_len;
        while (line < end) {
            const char *next = line;
            while (next < end && *next != '\n') next++;
            char saved = (next < end) ? *(char*)next : '\0';
            *(char*)next = '\0';
            if (strstr(line, pattern)) {
                term_puts(line);
                term_putc('\n');
                found = 1;
            }
            if (next < end) *(char*)next = saved;
            line = next + (next < end);
        }
        return found ? 0 : 1;
    }
    for (int i = 2; i < argc; i++) {
        char path[256];
        char contents[SHELL_IO_BUFFER];
        if (!shell_resolve_path(argv[i], path, sizeof(path))) return 2;
        int bytes = vfs_read_file(path, contents, sizeof(contents) - 1);
        if (bytes < 0) {
            term_puts("grep: Datei konnte nicht gelesen werden: ");
            term_puts(argv[i]);
            term_putc('\n');
            return 2;
        }
        contents[bytes] = '\0';
        char *line = contents;
        while (*line) {
            char *next = line;
            while (*next && *next != '\n') next++;
            char saved = *next;
            *next = '\0';
            if (strstr(line, pattern)) {
                term_puts(line);
                term_putc('\n');
                found = 1;
            }
            *next = saved;
            line = saved ? next + 1 : next;
        }
    }
    return found ? 0 : 1;
}

static int shell_print_datetime(int utc, int time_only) {
    static const char *weekdays[] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
    };
    static const char *months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    VeloDateTime now;
    if (!kernel_get_datetime(&now, utc)) {
        term_puts("time: Hardwareuhr konnte nicht gelesen werden\n");
        return 1;
    }

    if (time_only) {
        char number[24];
        if (now.hour < 10) term_putc('0');
        kitoa((int)now.hour, number, 10); term_puts(number); term_putc(':');
        if (now.minute < 10) term_putc('0');
        kitoa((int)now.minute, number, 10); term_puts(number); term_putc(':');
        if (now.second < 10) term_putc('0');
        kitoa((int)now.second, number, 10); term_puts(number); term_putc(' ');
        term_puts(velo_datetime_timezone(&now));
        term_putc('\n');
        return 0;
    }

    char number[24];
    term_puts(weekdays[now.weekday % 7]);
    term_putc(' ');
    term_puts(months[(now.month - 1) % 12]);
    term_putc(' ');
    if (now.day < 10) term_putc('0');
    kitoa((int)now.day, number, 10); term_puts(number); term_putc(' ');
    if (now.hour < 10) term_putc('0');
    kitoa((int)now.hour, number, 10); term_puts(number); term_putc(':');
    if (now.minute < 10) term_putc('0');
    kitoa((int)now.minute, number, 10); term_puts(number); term_putc(':');
    if (now.second < 10) term_putc('0');
    kitoa((int)now.second, number, 10); term_puts(number); term_putc(' ');
    term_puts(velo_datetime_timezone(&now));
    term_putc(' ');
    kitoa((int)now.year, number, 10); term_puts(number); term_putc('\n');
    return 0;
}

static int shell_execute_argv(int argc, char **argv) {
    if (argc == 0) return 0;
    char assign_name[32], assign_value[256];
    if (shell_assignment(argv[0], assign_name, assign_value))
        return shell_setenv(assign_name, assign_value) ? 0 : 1;

    if (strcmp(argv[0], "help") == 0 || strcmp(argv[0], "?") == 0) {
        cmd_help();
        return 0;
    }
    if (strcmp(argv[0], "true") == 0) return 0;
    if (strcmp(argv[0], "false") == 0) return 1;
    if (strcmp(argv[0], "date") == 0 || strcmp(argv[0], "time") == 0) {
        int utc = argc > 1 && strcmp(argv[1], "-u") == 0;
        return shell_print_datetime(utc, strcmp(argv[0], "time") == 0);
    }
    if (strcmp(argv[0], "echo") == 0) {
        int first = 1, newline = 1;
        if (argc > 1 && strcmp(argv[1], "-n") == 0) {
            first = 2;
            newline = 0;
        }
        for (int i = first; i < argc; i++) {
            if (i > first) term_putc(' ');
            term_puts(argv[i]);
        }
        if (newline) term_putc('\n');
        return 0;
    }
    if (strcmp(argv[0], "printf") == 0) {
        if (argc < 2) return 0;
        const char *format = argv[1];
        int arg_index = 2;
        while (*format) {
            if (*format == '\\' && format[1]) {
                format++;
                if (*format == 'n') term_putc('\n');
                else if (*format == 't') term_putc('\t');
                else term_putc(*format);
            } else if (*format == '%' && format[1]) {
                format++;
                if (*format == '%') term_putc('%');
                else if (*format == 's' && arg_index < argc)
                    term_puts(argv[arg_index++]);
                else if (*format == 'c' && arg_index < argc)
                    term_putc(argv[arg_index++][0]);
                else if (*format == 'd' && arg_index < argc)
                    term_puts(argv[arg_index++]);
                else {
                    term_putc('%');
                    term_putc(*format);
                }
            } else {
                term_putc(*format);
            }
            format++;
        }
        return 0;
    }
    if (strcmp(argv[0], "pwd") == 0) {
        term_puts(g_shell->cwd);
        term_putc('\n');
        return 0;
    }
    if (strcmp(argv[0], "cd") == 0) {
        const char *target = argc < 2 ? shell_getenv("HOME") : argv[1];
        if (strcmp(target, "-") == 0) {
            target = g_shell->oldcwd;
            term_puts(target);
            term_putc('\n');
        }
        char path[256];
        if (!shell_resolve_path(target, path, sizeof(path))) return 1;
        vfs_node_t *node = vfs_resolve_path(path);
        if (!node || !vfs_node_is_dir(node->flags)) {
            term_puts("cd: kein Verzeichnis: ");
            term_puts(target);
            term_putc('\n');
            return 1;
        }
        strncpy(g_shell->oldcwd, g_shell->cwd, sizeof(g_shell->oldcwd) - 1);
        g_shell->oldcwd[sizeof(g_shell->oldcwd) - 1] = '\0';
        strncpy(g_shell->cwd, path, sizeof(g_shell->cwd) - 1);
        g_shell->cwd[sizeof(g_shell->cwd) - 1] = '\0';
        shell_setenv("PWD", g_shell->cwd);
        shell_setenv("OLDPWD", g_shell->oldcwd);
        return 0;
    }
    if (strcmp(argv[0], "export") == 0) {
        if (argc == 1) {
            for (int i = 0; i < g_shell->var_count; i++) {
                term_puts("declare -x ");
                term_puts(g_shell->vars[i].name);
                term_puts("=\"");
                term_puts(g_shell->vars[i].value);
                term_puts("\"\n");
            }
            return 0;
        }
        for (int i = 1; i < argc; i++) {
            if (shell_assignment(argv[i], assign_name, assign_value)) {
                if (!shell_setenv(assign_name, assign_value)) return 1;
            } else if (!shell_name_char(argv[i][0], 1)) {
                term_puts("export: ungueltiger Variablenname\n");
                return 1;
            } else {
                for (size_t n = 1; argv[i][n]; n++) {
                    if (!shell_name_char(argv[i][n], 0)) return 1;
                }
                if (!shell_getenv(argv[i])[0] &&
                    !shell_setenv(argv[i], "")) return 1;
            }
        }
        return 0;
    }
    if (strcmp(argv[0], "unset") == 0) {
        for (int i = 1; i < argc; i++) shell_unsetenv(argv[i]);
        return 0;
    }
    if (strcmp(argv[0], "env") == 0) {
        for (int i = 0; i < g_shell->var_count; i++) {
            term_puts(g_shell->vars[i].name);
            term_putc('=');
            term_puts(g_shell->vars[i].value);
            term_putc('\n');
        }
        return 0;
    }
    if (strcmp(argv[0], "ls") == 0) {
        int status = 0;
        if (argc == 1) {
            status = cmd_ls(g_shell->cwd);
        } else {
            for (int i = 1; i < argc; i++) {
                if (argv[i][0] == '-') continue;
                char path[256];
                if (!shell_resolve_path(argv[i], path, sizeof(path))) return 1;
                if (cmd_ls(path) != 0) status = 1;
            }
        }
        return status;
    }
    if (strcmp(argv[0], "cat") == 0) {
        if (argc == 1) {
            for (UINT32 i = 0; i < g_pipe_input_len; i++)
                term_putc(g_pipe_input[i]);
            return 0;
        }
        int status = 0;
        for (int i = 1; i < argc; i++) {
            char path[256];
            if (!shell_resolve_path(argv[i], path, sizeof(path))) return 1;
            if (cmd_cat(path) != 0) status = 1;
        }
        return status;
    }
    if (strcmp(argv[0], "grep") == 0) return shell_grep(argc, argv);
    if (strcmp(argv[0], "wc") == 0) {
        const char *data = g_pipe_input;
        UINT32 length = g_pipe_input_len;
        char file_data[SHELL_IO_BUFFER];
        if (argc > 1) {
            char path[256];
            if (!shell_resolve_path(argv[1], path, sizeof(path))) return 1;
            int bytes = vfs_read_file(path, file_data, sizeof(file_data));
            if (bytes < 0) return 1;
            data = file_data;
            length = (UINT32)bytes;
        }
        UINT32 lines = 0, words = 0;
        int in_word = 0;
        for (UINT32 i = 0; i < length; i++) {
            if (data[i] == '\n') lines++;
            if (data[i] == ' ' || data[i] == '\t' || data[i] == '\n' ||
                data[i] == '\r') in_word = 0;
            else if (!in_word) { words++; in_word = 1; }
        }
        char number[24];
        kitoa(lines, number, 10); term_puts(number); term_putc(' ');
        kitoa(words, number, 10); term_puts(number); term_putc(' ');
        kitoa(length, number, 10); term_puts(number); term_putc('\n');
        return 0;
    }
    if (strcmp(argv[0], "touch") == 0) {
        if (argc < 2) return 2;
        for (int i = 1; i < argc; i++) {
            char path[256];
            if (!shell_resolve_path(argv[i], path, sizeof(path))) return 1;
            if (!vfs_resolve_path(path) && vfs_write_file(path, NULL, 0) < 0) {
                term_puts("touch: Datei konnte nicht erstellt werden\n");
                return 1;
            }
        }
        return 0;
    }
    if (strcmp(argv[0], "mkdir") == 0) {
        int parents = argc > 1 && strcmp(argv[1], "-p") == 0;
        int first_path = parents ? 2 : 1;
        if (first_path >= argc) return 2;
        for (int i = first_path; i < argc; i++) {
            char path[256];
            if (!shell_resolve_path(argv[i], path, sizeof(path)) ||
                !(parents ? shell_mkdir_parents(path) :
                  (vfs_mkdir(path) || vfs_resolve_path(path)))) {
                term_puts("mkdir: Verzeichnis konnte nicht erstellt werden\n");
                return 1;
            }
        }
        return 0;
    }
    if (strcmp(argv[0], "rm") == 0) {
        int status = 0;
        for (int i = 1; i < argc; i++) {
            if (argv[i][0] == '-') continue;
            char path[256];
            if (!shell_resolve_path(argv[i], path, sizeof(path)) ||
                !vfs_delete_file(path)) {
                term_puts("rm: Datei konnte nicht geloescht werden\n");
                status = 1;
            }
        }
        return status;
    }
    if (strcmp(argv[0], "cp") == 0 || strcmp(argv[0], "mv") == 0) {
        if (argc != 3) {
            term_puts(argv[0]);
            term_puts(": Syntax: ");
            term_puts(argv[0]);
            term_puts(" QUELLE ZIEL\n");
            return 2;
        }
        char source[256], destination[256];
        if (!shell_resolve_path(argv[1], source, sizeof(source)) ||
            !shell_resolve_path(argv[2], destination, sizeof(destination))) return 1;
        static char file_data[65536];
        int bytes = vfs_read_file(source, file_data, sizeof(file_data));
        if (bytes < 0 || vfs_write_file(destination, file_data, (UINT32)bytes) != bytes) {
            term_puts(argv[0]);
            term_puts(": Datei konnte nicht kopiert werden\n");
            return 1;
        }
        if (strcmp(argv[0], "mv") == 0 && !vfs_delete_file(source)) return 1;
        return 0;
    }
    if (strcmp(argv[0], "whoami") == 0) {
        term_puts(g_user_name_active);
        term_putc('\n');
        return 0;
    }
    if (strcmp(argv[0], "hostname") == 0) {
        term_puts(g_pc_name_active);
        term_putc('\n');
        return 0;
    }
    if (strcmp(argv[0], "uname") == 0) {
        term_puts(argc > 1 && strcmp(argv[1], "-a") == 0
                  ? "VeloOS velo 1.0 x86_64 custom-kernel\n"
                  : "VeloOS\n");
        return 0;
    }
    if (strcmp(argv[0], "clear") == 0) {
        term_clear();
        return 0;
    }
    if (strcmp(argv[0], "ps") == 0) {
        term_puts("PID  STATE     TICKS     NAME\n");
        for (int i = 0; i < MAX_TASKS; i++) {
            if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_DEAD)
                continue;
            char tmp[24];
            kitoa(g_tasks[i].id, tmp, 10); term_puts(tmp); term_puts("    ");
            term_puts(g_tasks[i].state == TASK_RUNNING ? "RUNNING   " : "READY     ");
            kitoa(g_tasks[i].ticks_run, tmp, 10); term_puts(tmp);
            term_puts("       "); term_puts(g_tasks[i].name); term_putc('\n');
        }
        return 0;
    }
    if (strcmp(argv[0], "free") == 0 || strcmp(argv[0], "mem") == 0) {
        char number[24];
        term_puts("RAM Gesamt : ");
        kitoa(g_total_ram_mb, number, 10); term_puts(number); term_puts(" MB\n");
        term_puts("Freier RAM : ");
        kitoa((int64_t)(pmm_get_free_memory_bytes() / (1024 * 1024)),
              number, 10);
        term_puts(number); term_puts(" MB\n");
        return 0;
    }
    if (strcmp(argv[0], "repair") == 0 || strcmp(argv[0], "fsck") == 0) {
        cmd_repair();
        return 0;
    }
    if (strcmp(argv[0], "fhs") == 0) {
        vfs_setup_fhs_tree(g_user_name_active);
        term_puts("FHS-Dateisystemstruktur erneuert.\n");
        return 0;
    }
    if (strcmp(argv[0], "exec") == 0) {
        if (argc < 2) return 2;
        cmd_exec(argv[1]);
        return 0;
    }
    if (strcmp(argv[0], "run") == 0 && argc == 2 &&
        strcmp(argv[1], "desktop") == 0) {
        kernel_switch_tty(VELO_DESKTOP_TTY);
        return 0;
    }
    if (strcmp(argv[0], "exit") == 0 || strcmp(argv[0], "logout") == 0) {
        extern void kernel_tty_logout(int tty_id);
        kernel_tty_logout(g_current_tty);
        term_puts("Abgemeldet.\n");
        return 0;
    }
    if (strcmp(argv[0], "reboot") == 0) {
        term_puts("Starte System neu...\n");
        syscall_handler_c(SYS_SYSTEM_REBOOT, 0, 0, 0, 0);
    }
    if (strcmp(argv[0], "poweroff") == 0 || strcmp(argv[0], "shutdown") == 0) {
        term_puts("Fahre System herunter...\n");
        syscall_handler_c(SYS_SYSTEM_SHUTDOWN, 0, 0, 0, 0);
    }
    if (strcmp(argv[0], "test") == 0) {
        if (argc >= 3 && argv[1][0] == '-') {
            if (strcmp(argv[1], "-e") == 0 && argc > 2)
                return shell_resolve_path(argv[2], assign_value, sizeof(assign_value)) &&
                       vfs_resolve_path(assign_value) ? 0 : 1;
            if (strcmp(argv[1], "-d") == 0 && argc > 2) {
                if (!shell_resolve_path(argv[2], assign_value, sizeof(assign_value)))
                    return 1;
                vfs_node_t *node = vfs_resolve_path(assign_value);
                return node && vfs_node_is_dir(node->flags) ? 0 : 1;
            }
            if (strcmp(argv[1], "-n") == 0 && argc > 2)
                return argv[2][0] ? 0 : 1;
            if (strcmp(argv[1], "-z") == 0 && argc > 2)
                return argv[2][0] ? 1 : 0;
        }
        if (argc == 4 && strcmp(argv[2], "=") == 0)
            return strcmp(argv[1], argv[3]) == 0 ? 0 : 1;
        if (argc == 4 && strcmp(argv[2], "!=") == 0)
            return strcmp(argv[1], argv[3]) != 0 ? 0 : 1;
        return argc == 2 && argv[1][0] ? 0 : 1;
    }

    term_puts("sh: ");
    term_puts(argv[0]);
    term_puts(": Befehl nicht gefunden\n");
    return 127;
}

static int shell_run_pipeline(int first, int end) {
    g_pipe_input_len = 0;
    g_pipe_input[0] = '\0';
    int status = 0;
    int stage = first;
    while (stage < end) {
        int stage_end = stage;
        while (stage_end < end && g_shell_tokens[stage_end].type != SH_PIPE)
            stage_end++;

        char *argv[32];
        int argc = 0;
        char input_file[256] = "";
        char output_file[256] = "";
        int append_output = 0;
        for (int i = stage; i < stage_end; i++) {
            int type = g_shell_tokens[i].type;
            if (type == SH_IN || type == SH_OUT || type == SH_APPEND) {
                if (++i >= stage_end || g_shell_tokens[i].type != SH_WORD) {
                    term_puts("sh: Umleitung ohne Dateiname\n");
                    return 2;
                }
                char resolved[256];
                if (!shell_resolve_path(g_shell_tokens[i].text, resolved,
                                        sizeof(resolved))) return 2;
                if (type == SH_IN) {
                    strncpy(input_file, resolved, sizeof(input_file) - 1);
                } else {
                    strncpy(output_file, resolved, sizeof(output_file) - 1);
                    append_output = type == SH_APPEND;
                }
                continue;
            }
            if (type == SH_WORD && argc < 31) {
                argv[argc++] = g_shell_tokens[i].text;
            }
        }
        argv[argc] = NULL;
        if (input_file[0]) {
            int bytes = vfs_read_file(input_file, g_pipe_input,
                                      sizeof(g_pipe_input) - 1);
            if (bytes < 0) {
                term_puts("sh: Eingabedatei konnte nicht gelesen werden\n");
                return 1;
            }
            g_pipe_input_len = (UINT32)bytes;
            g_pipe_input[g_pipe_input_len] = '\0';
        }

        int has_pipe = stage_end < end;
        int capture = has_pipe || output_file[0];
        char stage_output[SHELL_IO_BUFFER];
        g_output_capture = capture ? stage_output : NULL;
        g_output_capture_len = 0;
        g_output_capture_overflow = 0;
        if (capture) stage_output[0] = '\0';
        status = shell_execute_argv(argc, argv);
        g_output_capture = NULL;

        if (g_output_capture_overflow) {
            term_puts("sh: Ausgabe ueberschreitet den Puffer\n");
            status = 1;
        }
        if (output_file[0]) {
            if (append_output) {
                char old_data[SHELL_IO_BUFFER];
                int old_length = vfs_read_file(output_file, old_data,
                                               sizeof(old_data));
                if (old_length < 0) old_length = 0;
                if ((UINT32)old_length + g_output_capture_len >=
                    sizeof(old_data)) {
                    term_puts("sh: Umleitungsdatei ist zu gross\n");
                    status = 1;
                } else {
                    memcpy(old_data + old_length, stage_output,
                           g_output_capture_len);
                    old_length += (int)g_output_capture_len;
                    if (vfs_write_file(output_file, old_data,
                                       (UINT32)old_length) != old_length)
                        status = 1;
                }
            } else if (vfs_write_file(output_file, stage_output,
                                      g_output_capture_len) !=
                       (int)g_output_capture_len) {
                term_puts("sh: Schreiben fehlgeschlagen\n");
                status = 1;
            }
        }
        if (has_pipe) {
            g_pipe_input_len = g_output_capture_len;
            memcpy(g_pipe_input, stage_output, g_pipe_input_len + 1);
        }
        stage = stage_end + (has_pipe ? 1 : 0);
    }
    return status;
}

static void execute_command(char *line) {
    int token_count = 0;
    if (!line || !line[0]) return;
    if (line[0] != '\0') {
        int duplicate = g_shell->history_count > 0 &&
            strcmp(g_shell->history[g_shell->history_count - 1], line) == 0;
        if (!duplicate) {
            if (g_shell->history_count < SHELL_MAX_HISTORY) {
                strncpy(g_shell->history[g_shell->history_count], line,
                        sizeof(g_shell->history[0]) - 1);
                g_shell->history[g_shell->history_count][sizeof(g_shell->history[0]) - 1] = '\0';
                g_shell->history_count++;
            } else {
                for (int i = 0; i < SHELL_MAX_HISTORY - 1; i++)
                    memcpy(g_shell->history[i], g_shell->history[i + 1],
                           sizeof(g_shell->history[i]));
                strncpy(g_shell->history[SHELL_MAX_HISTORY - 1], line,
                        sizeof(g_shell->history[0]) - 1);
                g_shell->history[SHELL_MAX_HISTORY - 1]
                    [sizeof(g_shell->history[0]) - 1] = '\0';
            }
        }
    }
    if (!shell_tokenize(line, &token_count)) {
        term_puts("sh: Syntaxfehler (Zitat, Wortlaenge oder zu viele Argumente)\n");
        g_shell->last_status = 2;
        return;
    }
    if (token_count && !shell_validate_syntax(token_count)) {
        term_puts("sh: Syntaxfehler\n");
        g_shell->last_status = 2;
        return;
    }

    int pos = 0;
    int should_run = 1;
    int status = 0;
    while (pos < token_count) {
        if (g_shell_tokens[pos].type == SH_SEMI) {
            should_run = 1;
            pos++;
            continue;
        }
        if (g_shell_tokens[pos].type == SH_AND) {
            should_run = status == 0;
            pos++;
            continue;
        }
        if (g_shell_tokens[pos].type == SH_OR) {
            should_run = status != 0;
            pos++;
            continue;
        }

        int end = pos;
        while (end < token_count && g_shell_tokens[end].type != SH_SEMI &&
               g_shell_tokens[end].type != SH_AND &&
               g_shell_tokens[end].type != SH_OR) end++;
        if (should_run) status = shell_run_pipeline(pos, end);
        pos = end;
    }
    g_shell->last_status = status;
    term_redraw();
}

/* =========================================================================
 * RESCUE SHELL TASK
 * ========================================================================= */

static int read_console_line(char *buffer, int capacity, int mask, int tty_id) {
    int length = 0;
    int history_index = g_shell ? g_shell->history_count : 0;
    char draft[512] = "";
    while (g_emergency_mode && g_current_tty == tty_id) {
        char c = poll_keyboard_ascii();
        if (c == 0) {
            task_sleep(1);
            continue;
        }
        if (keyboard_is_alt() && c >= '1' && c <= '8') {
            kernel_switch_tty(c - '0');
            return -1;
        }
        if (!mask && c == KEY_UP && g_shell && history_index > 0) {
            if (history_index == g_shell->history_count) {
                strncpy(draft, buffer, sizeof(draft) - 1);
                draft[sizeof(draft) - 1] = '\0';
            }
            while (length > 0) {
                term_putc('\b');
                length--;
            }
            history_index--;
            strncpy(buffer, g_shell->history[history_index], capacity - 1);
            buffer[capacity - 1] = '\0';
            length = (int)strlen(buffer);
            for (int i = 0; i < length; i++) term_putc(buffer[i]);
            term_redraw();
            continue;
        }
        if (!mask && c == KEY_DOWN && g_shell &&
            history_index < g_shell->history_count) {
            while (length > 0) {
                term_putc('\b');
                length--;
            }
            history_index++;
            if (history_index == g_shell->history_count) {
                strncpy(buffer, draft, capacity - 1);
                buffer[capacity - 1] = '\0';
            } else {
                strncpy(buffer, g_shell->history[history_index], capacity - 1);
                buffer[capacity - 1] = '\0';
            }
            length = (int)strlen(buffer);
            for (int i = 0; i < length; i++) term_putc(buffer[i]);
            term_redraw();
            continue;
        }
        if (c == KEY_CTRL_C) {
            term_puts("^C\n");
            buffer[0] = '\0';
            return mask ? -1 : 0;
        }
        if (!mask && c == KEY_CTRL_D && length == 0) {
            term_putc('\n');
            return -2;
        }
        if (c == '\n' || c == '\r') {
            term_putc('\n');
            buffer[length] = '\0';
            return length;
        }
        if (c == '\b') {
            if (length > 0) {
                length--;
                buffer[length] = '\0';
                term_putc('\b');
                term_redraw();
            }
        } else if (c >= 32 && c <= 126 && length < capacity - 1) {
            buffer[length++] = c;
            buffer[length] = '\0';
            term_putc(mask ? '*' : c);
            term_redraw();
        }
    }
    return -1;
}

void rescue_shell_task(void) {
    g_term_cols = (int)(gop_width / 8);
    g_term_rows = (int)(gop_height / 16);
    if (g_term_cols > TERM_MAX_COLS) g_term_cols = TERM_MAX_COLS;
    if (g_term_rows > TERM_MAX_ROWS) g_term_rows = TERM_MAX_ROWS;

    char input_line[512];
    int shown_tty = 0;

    while (1) {
        if (!g_emergency_mode) {
            task_sleep(20);
            continue;
        }

        int tty_id = g_current_tty;
        if (tty_id != shown_tty) {
            shown_tty = tty_id;
            shell_init_session(tty_id);
            term_clear();
            term_set_color(0x0038BDF8);
            term_puts("VeloOS POSIX-Shell - Textkonsole (TTY ohne Grafikserver)\n");
            term_puts("help fuer Befehle; Pfeil hoch/runter fuer Verlauf.\n");
            term_set_color(0x00F1F5F9);
        }

        if (!kernel_tty_is_authenticated(tty_id)) {
            char username[32] = "";
            char password[32] = "";
            term_set_color(0x00FBBF24);
            term_puts("Anmeldung erforderlich.\n");
            term_set_color(0x00F1F5F9);
            term_puts("login: ");
            if (read_console_line(username, sizeof(username), 0, tty_id) < 0) {
                memset(username, 0, sizeof(username));
                continue;
            }
            term_puts("Passwort: ");
            if (read_console_line(password, sizeof(password), 1, tty_id) < 0) {
                memset(password, 0, sizeof(password));
                continue;
            }
            if (!kernel_authenticate_user(username, password)) {
                memset(username, 0, sizeof(username));
                memset(password, 0, sizeof(password));
                term_set_color(0x00EF4444);
                term_puts("Anmeldung fehlgeschlagen.\n");
                term_set_color(0x00F1F5F9);
                continue;
            }
            memset(username, 0, sizeof(username));
            memset(password, 0, sizeof(password));
            shell_init_session(tty_id);
        }

        term_set_color(0x0010B981);
        term_puts(shell_getenv("USER"));
        term_putc('@');
        term_puts(shell_getenv("HOSTNAME"));
        term_putc(':');
        term_puts(g_shell->cwd);
        term_puts("$ ");
        term_set_color(0x00F1F5F9);
        int line_length = read_console_line(input_line, sizeof(input_line), 0, tty_id);
        if (line_length == -1) continue;
        if (line_length == -2) {
            extern void kernel_tty_logout(int tty_id);
            kernel_tty_logout(tty_id);
            term_clear();
            continue;
        }
        execute_command(input_line);
        if (!kernel_tty_is_authenticated(tty_id)) {
            term_clear();
        }
    }
}

void rescue_console_start(void) {
    if (g_console_task_started) return;
    g_console_task_started = 1;
    task_create("TTYTextConsole", rescue_shell_task);
}

void rescue_init(void) {
    rescue_console_start();
    if (g_current_tty == VELO_DESKTOP_TTY)
        kernel_switch_tty(2);
    else
        g_emergency_mode = 1;
}