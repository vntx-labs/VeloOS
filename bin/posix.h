#ifndef POSIX_H
#define POSIX_H

#include <velo/syscall.h>
#include <user.h>
#include <stddef.h>
#include <stdint.h>

static inline int p_strlen(const char *s) {
    int len = 0;
    while (s && s[len]) len++;
    return len;
}

static inline int p_strcmp(const char *s1, const char *s2) {
    if (!s1 || !s2) return -1;
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

static inline void p_strcpy(char *dst, const char *src) {
    while (*src) *dst++ = *src++;
    *dst = '\0';
}

/* Schreibt Ausgaben in die Shell-Pipeline (/tmp/stdout.dat) */
static inline void print(const char *str) {
    if (!str) return;
    int len = p_strlen(str);

    char existing[8192];
    int n = (int)velo_syscall(SYS_READ_FILE, (UINT64)"/tmp/stdout.dat", (UINT64)existing, sizeof(existing) - len - 1, 0);
    if (n < 0) n = 0;

    for (int i = 0; i < len; i++) {
        existing[n + i] = str[i];
    }
    existing[n + len] = '\0';

    velo_syscall(SYS_WRITE_FILE, (UINT64)"/tmp/stdout.dat", (UINT64)existing, n + len, 0);
}

static inline void println(const char *str) {
    print(str);
    print("\n");
}

static inline void print_num(UINT64 val) {
    char buf[32];
    int p = 0;
    if (val == 0) buf[p++] = '0';
    while (val > 0) { buf[p++] = '0' + (char)(val % 10); val /= 10; }
    char rev[32];
    for (int i = 0; i < p; i++) rev[i] = buf[p - 1 - i];
    rev[p] = '\0';
    print(rev);
}

/* Parst /tmp/cmdline.dat in argc und argv */
static inline int parse_cmdline(char *argv[], int max_args) {
    static char cmd_buf[512];
    int n = (int)velo_syscall(SYS_READ_FILE, (UINT64)"/tmp/cmdline.dat", (UINT64)cmd_buf, sizeof(cmd_buf) - 1, 0);
    if (n <= 0) return 0;
    cmd_buf[n] = '\0';

    int argc = 0;
    char *p = cmd_buf;

    while (*p && argc < max_args) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') *p++ = '\0';
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    }
    return argc;
}

/* Liest aktuelles Arbeitsverzeichnis der Shell aus /tmp/cwd */
static inline int posix_getcwd(char *out, int max_len) {
    if (!out || max_len < 2) return -1;
    int n = (int)velo_syscall(SYS_READ_FILE, (UINT64)"/tmp/cwd", (UINT64)out, (UINT64)(max_len - 1), 0);
    if (n <= 0) {
        VeloSysInfo info;
        if (velo_get_sysinfo(&info) == 0 && info.home_dir[0]) {
            p_strcpy(out, info.home_dir);
            return p_strlen(out);
        }
        p_strcpy(out, "/");
        return 1;
    }
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    return n;
}

/* Relativen Pfad gegen /tmp/cwd auflösen */
static inline void posix_resolve_path(const char *in, char *out, int max_len) {
    if (!out || max_len < 2) return;
    if (!in || !in[0] || (in[0] == '.' && in[1] == '\0')) {
        posix_getcwd(out, max_len);
        return;
    }
    if (in[0] == '/') {
        p_strcpy(out, in);
        return;
    }
    char cwd[128];
    posix_getcwd(cwd, sizeof(cwd));
    int i = 0;
    while (cwd[i] && i < max_len - 2) { out[i] = cwd[i]; i++; }
    if (i == 0 || out[i - 1] != '/') out[i++] = '/';
    while (*in && i < max_len - 1) out[i++] = *in++;
    out[i] = '\0';
}

#endif /* POSIX_H */