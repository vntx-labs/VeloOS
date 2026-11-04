#include <velo/syscall.h>
#include <velo/config.h>
#include <velo/tty.h>
#include <user.h>
#include <stddef.h>
#include <stdint.h>

#define TERM_W 840
#define TERM_H 520
#define ROWS 28
#define COLS 100
#define MAX_HIST 16

typedef struct {
    char   chars[ROWS][COLS];
    UINT32 fg[ROWS][COLS];
    int    cur_x;
    int    cur_y;
    int    prompt_x;

    int    auth_ok;
    int    auth_stage;
    char   user[32];
    char   pass[32];

    char   input[256];
    int    input_len;
    int    input_cursor;

    char   history[MAX_HIST][256];
    int    hist_count;
    int    hist_idx;

    char   cwd[128];
} KShellApp;

static KShellApp g_sh;
static int g_win_id = -1;

/* =========================================================================
 * STRING- & HILFSFUNKTIONEN
 * ========================================================================= */
static inline int kstrlen(const char *s) {
    int len = 0;
    while (s && s[len]) len++;
    return len;
}

static inline int kstrcmp(const char *s1, const char *s2) {
    if (!s1 || !s2) return -1;
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

static inline void kstrcpy(char *dst, const char *src) {
    while (*src) *dst++ = *src++;
    *dst = '\0';
}

/* =========================================================================
 * TERMINAL-PUFFER & SCROLLING
 * ========================================================================= */
static void term_new_line(void) {
    g_sh.cur_x = 0;
    if (g_sh.cur_y < ROWS - 1) {
        g_sh.cur_y++;
    } else {
        for (int r = 0; r < ROWS - 1; r++) {
            __builtin_memcpy(g_sh.chars[r], g_sh.chars[r + 1], COLS);
            __builtin_memcpy(g_sh.fg[r], g_sh.fg[r + 1], COLS * sizeof(UINT32));
        }
        for (int c = 0; c < COLS; c++) {
            g_sh.chars[ROWS - 1][c] = ' ';
            g_sh.fg[ROWS - 1][c] = 0x00E2E8F0;
        }
    }
}

static void term_putc(char c, UINT32 col) {
    if (c == '\r') return;
    if (c == '\n') { term_new_line(); return; }

    if (g_sh.cur_x >= COLS - 1) term_new_line();
    g_sh.chars[g_sh.cur_y][g_sh.cur_x] = c;
    g_sh.fg[g_sh.cur_y][g_sh.cur_x] = col;
    g_sh.cur_x++;
}

static void term_print(const char *str, UINT32 col) {
    if (!str) return;
    while (*str) term_putc(*str++, col);
    term_new_line();
}

static void term_print_prompt(void) {
    VeloSysInfo info;
    const char *user = g_sh.user[0] ? g_sh.user : "admin";
    const char *host = "velo-workstation";
    if (velo_get_sysinfo(&info) == 0) {
        if (info.user_name[0]) user = info.user_name;
        if (info.pc_name[0]) host = info.pc_name;
    }
    while (*user) term_putc(*user++, 0x00F87171);
    term_putc('@', 0x00F87171);
    while (*host) term_putc(*host++, 0x00F87171);
    const char *p1 = " [";
    while (*p1) term_putc(*p1++, 0x00F87171);
    const char *pwd = g_sh.cwd;
    while (*pwd) term_putc(*pwd++, 0x0060A5FA);
    term_putc(']', 0x00F87171);
    term_putc('#', 0x00F87171);
    term_putc(' ', 0x00F87171);

    g_sh.prompt_x = g_sh.cur_x;
    g_sh.input_len = 0;
    g_sh.input_cursor = 0;
    g_sh.input[0] = '\0';
}

/* =========================================================================
 * RENDERING: ZEICHNET DAS TERMINAL PER SYSCALLS
 * ========================================================================= */
static void render_terminal(void) {
    velo_draw_rect_col(g_win_id, 0, 0, TERM_W, TERM_H, 0x000F172A);

    for (int r = 0; r < ROWS; r++) {
        char line_buf[COLS + 1];
        int pos = 0;
        for (int c = 0; c < COLS; c++) {
            line_buf[pos++] = g_sh.chars[r][c];
        }
        line_buf[pos] = '\0';

        // Ganze Zeile zeichnen
        velo_draw_text_col(g_win_id, line_buf, 12, 8 + r * 18, g_sh.fg[r][0] ? g_sh.fg[r][0] : 0x00E2E8F0);
    }

    // Cursor rendern
    int cur_px = 12 + g_sh.cur_x * 8;
    int cur_py = 8 + g_sh.cur_y * 18;
    velo_draw_rect_col(g_win_id, cur_px, cur_py, 8, 16, 0x0038BDF8);

    velo_mark_dirty();
}

/* =========================================================================
 * AUTHENTIFIZIERUNG GEGEN /etc/velo.conf
 * ========================================================================= */
static int verify_login(const char *u, const char *p) {
    return (int)velo_syscall(SYS_AUTHENTICATE, (UINT64)u, (UINT64)p, 0, 0) == 1;
}

/* =========================================================================
 * BEFEHLSAUSFÜHRUNG (BUILT-INS & POSIX EXT4 TOOLS)
 * ========================================================================= */
static void exec_command(const char *cmd) {
    if (!cmd || !cmd[0]) return;

    if (kstrcmp(cmd, "help") == 0 || kstrcmp(cmd, "?") == 0) {
        term_print("=================================================================", 0x0038BDF8);
        term_print("        VeloOS Linux Recovery Shell (Ring 3 Userland)            ", 0x00FFFFFF);
        term_print("=================================================================", 0x0038BDF8);
        term_print("Built-ins:  help, clear, exit, logout, run desktop, reboot, shutdown", 0x00FBBF24);
        term_print("POSIX-Tools: ls, cat, touch, mkdir, rm, cp, mv, uname, ps, df", 0x004ADE80);
        return;
    }

    if (kstrcmp(cmd, "clear") == 0 || kstrcmp(cmd, "reset") == 0) {
        g_sh.cur_x = 0; g_sh.cur_y = 0; g_sh.prompt_x = 0;
        for (int r = 0; r < ROWS; r++) {
            for (int c = 0; c < COLS; c++) {
                g_sh.chars[r][c] = ' ';
                g_sh.fg[r][c] = 0x00E2E8F0;
            }
        }
        return;
    }

    if (kstrcmp(cmd, "exit") == 0 || kstrcmp(cmd, "logout") == 0) {
        g_sh.auth_ok = 0;
        g_sh.auth_stage = 0;
        g_sh.cur_x = 0; g_sh.cur_y = 0;
        term_print("[+] Abgemeldet. Bitte neu einloggen.", 0x00FBBF24);
        const char *l = "Login: "; while (*l) term_putc(*l++, 0x0038BDF8);
        g_sh.prompt_x = g_sh.cur_x;
        return;
    }

    if (kstrcmp(cmd, "run desktop") == 0 || kstrcmp(cmd, "desktop") == 0) {
        term_print("[+] Starte Desktop...", 0x004ADE80);
        if (velo_set_tty(VELO_DESKTOP_TTY) < 0)
            term_print("[-] Desktop konnte nicht gestartet werden.", 0x00F87171);
        return;
    }

    if (kstrcmp(cmd, "reboot") == 0) {
        velo_syscall(SYS_SYSTEM_REBOOT, 0, 0, 0, 0);
        return;
    }

    if (kstrcmp(cmd, "shutdown") == 0 || kstrcmp(cmd, "poweroff") == 0) {
        velo_syscall(SYS_SYSTEM_SHUTDOWN, 0, 0, 0, 0);
        return;
    }

    // Externe POSIX-Binary aus /bin/ starten & Output pipen
    char bin_name[64];
    int bp = 0;
    while (cmd[bp] && cmd[bp] != ' ' && bp < 63) {
        char ch = cmd[bp];
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        bin_name[bp] = ch;
        bp++;
    }
    bin_name[bp] = '\0';

    int clen = kstrlen(cmd);
    velo_syscall(SYS_WRITE_FILE, (UINT64)"/tmp/cmdline.dat", (UINT64)cmd, clen, 0);
    velo_syscall(SYS_WRITE_FILE, (UINT64)"/tmp/cwd", (UINT64)g_sh.cwd, kstrlen(g_sh.cwd), 0);
    velo_syscall(SYS_DELETE_FILE, (UINT64)"/tmp/stdout.dat", 0, 0, 0);

    char full_path[128] = "/bin/";
    int p = 5; const char *bn = bin_name;
    while (*bn) full_path[p++] = *bn++;
    full_path[p++] = '.'; full_path[p++] = 'B'; full_path[p++] = 'I'; full_path[p++] = 'N';
    full_path[p] = '\0';

    int ret = (int)velo_syscall(SYS_EXEC_APP, (UINT64)full_path, 0, 0, 0);
    if (ret > 0) {
        char stdout_buf[4096];
        int n = -1;
        for (int w = 0; w < 30; w++) {
            velo_sleep(2);
            n = (int)velo_syscall(SYS_READ_FILE, (UINT64)"/tmp/stdout.dat", (UINT64)stdout_buf, sizeof(stdout_buf) - 1, 0);
            if (n > 0) break;
        }

        if (n > 0) {
            stdout_buf[n] = '\0';
            for (int i = 0; i < n; i++) term_putc(stdout_buf[i], 0x00E2E8F0);
            if (stdout_buf[n - 1] != '\n') term_new_line();
        }
        velo_syscall(SYS_DELETE_FILE, (UINT64)"/tmp/stdout.dat", 0, 0, 0);
        velo_syscall(SYS_DELETE_FILE, (UINT64)"/tmp/cmdline.dat", 0, 0, 0);
        return;
    }

    term_print("kshell: Befehl nicht gefunden. Tippen Sie 'help'.", 0x00F87171);
}

/* =========================================================================
 * MAIN EVENT LOOP
 * ========================================================================= */
int main(int argc, char **argv) {
    (void)argc; (void)argv;

    g_win_id = velo_create_window("KShell Recovery Console", TERM_W, TERM_H);
    if (g_win_id < 0) velo_exit();

    __builtin_memset(&g_sh, 0, sizeof(KShellApp));
    VeloSysInfo info;
    if (velo_syscall(SYS_GET_SYSINFO, (UINT64)&info, 0, 0, 0) == 0 && info.home_dir[0]) {
        kstrcpy(g_sh.cwd, info.home_dir);
    } else {
        kstrcpy(g_sh.cwd, "/home/admin");
    }

    for (int r = 0; r < ROWS; r++) {
        for (int c = 0; c < COLS; c++) {
            g_sh.chars[r][c] = ' ';
            g_sh.fg[r][c] = 0x00E2E8F0;
        }
    }

    term_print("=================================================================", 0x00F87171);
    term_print("   VeloOS Linux Recovery Shell [Ring 3 Isolation]                ", 0x00F87171);
    term_print("   Sicherheit: /etc/velo.conf Authentifizierung aktiv            ", 0x00FBBF24);
    term_print("=================================================================", 0x00F87171);
    term_print("Geben Sie Ihre Zugangsdaten ein, um die Shell freizuschalten.\n", 0x00E2E8F0);

    const char *login_str = "Login: ";
    while (*login_str) term_putc(*login_str++, 0x0038BDF8);
    g_sh.prompt_x = g_sh.cur_x;

    render_terminal();

    UserEvent ev;
    while (1) {
        if (velo_get_event(g_win_id, &ev)) {
            if (ev.type == 2) { // Tastenanschlag
                char k = ev.key;

                if (k == '\n' || k == '\r') {
                    g_sh.input[g_sh.input_len] = '\0';
                    term_new_line();

                    if (!g_sh.auth_ok) {
                        if (g_sh.auth_stage == 0) {
                            kstrcpy(g_sh.user, g_sh.input);
                            g_sh.auth_stage = 1;
                            const char *pw = "Passwort: ";
                            while (*pw) term_putc(*pw++, 0x0038BDF8);
                            g_sh.prompt_x = g_sh.cur_x;
                        } else {
                            kstrcpy(g_sh.pass, g_sh.input);
                            if (verify_login(g_sh.user, g_sh.pass)) {
                                g_sh.auth_ok = 1;
                                term_print("\n[+] Login erfolgreich verifiziert.", 0x004ADE80);
                                term_print("Tippen Sie 'help' oder 'ls'.\n", 0x00FBBF24);
                                term_print_prompt();
                            } else {
                                term_print("\n[-] Falsches Passwort.", 0x00F87171);
                                g_sh.auth_stage = 0;
                                const char *l = "Login: ";
                                while (*l) term_putc(*l++, 0x0038BDF8);
                                g_sh.prompt_x = g_sh.cur_x;
                            }
                        }
                    } else {
                        if (g_sh.input_len > 0) {
                            exec_command(g_sh.input);
                        }
                        term_print_prompt();
                    }

                    g_sh.input_len = 0;
                    g_sh.input_cursor = 0;
                    g_sh.input[0] = '\0';
                    render_terminal();
                } else if (k == '\b') {
                    if (g_sh.input_cursor > 0) {
                        g_sh.input[--g_sh.input_len] = '\0';
                        g_sh.input_cursor--;
                        if (g_sh.cur_x > g_sh.prompt_x) {
                            g_sh.cur_x--;
                            g_sh.chars[g_sh.cur_y][g_sh.cur_x] = ' ';
                        }
                        render_terminal();
                    }
                } else if ((unsigned char)k >= 32 && g_sh.input_len < 240) {
                    g_sh.input[g_sh.input_len++] = k;
                    g_sh.input_cursor++;
                    g_sh.input[g_sh.input_len] = '\0';

                    char display_ch = (!g_sh.auth_ok && g_sh.auth_stage == 1) ? '*' : k;
                    term_putc(display_ch, 0x00FFFFFF);
                    render_terminal();
                }
            }
        }
        velo_sleep(2);
    }

    return 0;
}