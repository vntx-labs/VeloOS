#include "klib.h"

/* =========================================================================
 * HOCHOPTIMIERTE MEMORY BUILTINS (FREESTANDING)
 * ========================================================================= */
void *memcpy(void *dest, const void *src, size_t n) {
    uint8_t *d = (uint8_t*)dest;
    const uint8_t *s = (const uint8_t*)src;

    // 64-Bit Fast Path wenn ausgerichtet
    if ((((uintptr_t)d & 7) == 0) && (((uintptr_t)s & 7) == 0)) {
        while (n >= 8) {
            *(uint64_t*)d = *(const uint64_t*)s;
            d += 8;
            s += 8;
            n -= 8;
        }
    }
    while (n--) *d++ = *s++;
    return dest;
}

void *memset(void *s, int c, size_t n) {
    uint8_t *p = (uint8_t*)s;
    uint8_t byte = (uint8_t)c;

    // 64-Bit Fast Path
    if ((((uintptr_t)p & 7) == 0) && n >= 8) {
        uint64_t qword = (uint64_t)byte;
        qword |= (qword << 8);
        qword |= (qword << 16);
        qword |= (qword << 32);

        while (n >= 8) {
            *(uint64_t*)p = qword;
            p += 8;
            n -= 8;
        }
    }
    while (n--) *p++ = byte;
    return s;
}

void *memmove(void *dest, const void *src, size_t n) {
    uint8_t *d = (uint8_t*)dest;
    const uint8_t *s = (const uint8_t*)src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else if (d > s) {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dest;
}

int memcmp(const void *s1, const void *s2, size_t n) {
    const uint8_t *p1 = (const uint8_t*)s1;
    const uint8_t *p2 = (const uint8_t*)s2;
    for (size_t i = 0; i < n; i++) {
        if (p1[i] != p2[i]) return (int)p1[i] - (int)p2[i];
    }
    return 0;
}

/* =========================================================================
 * STRING OPERATIONEN
 * ========================================================================= */
size_t strlen(const char *s) {
    size_t len = 0;
    while (s && s[len]) len++;
    return len;
}

char *strcpy(char *dest, const char *src) {
    char *d = dest;
    while ((*d++ = *src++));
    return dest;
}

char *strncpy(char *dest, const char *src, size_t n) {
    size_t i;
    for (i = 0; i < n && src[i] != '\0'; i++) {
        dest[i] = src[i];
    }
    for (; i < n; i++) {
        dest[i] = '\0';
    }
    return dest;
}

int strcmp(const char *s1, const char *s2) {
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

int strncmp(const char *s1, const char *s2, size_t n) {
    if (!n) return 0;
    while (--n && *s1 && *s1 == *s2) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

int strcasecmp(const char *s1, const char *s2) {
    if (!s1 || !s2) return (s1 == s2) ? 0 : (s1 ? 1 : -1);
    while (*s1 && *s2) {
        char c1 = *s1, c2 = *s2;
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2) return (int)(unsigned char)c1 - (int)(unsigned char)c2;
        s1++; s2++;
    }
    return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

int strncasecmp(const char *s1, const char *s2, size_t n) {
    if (!n) return 0;
    while (--n && *s1 && *s2) {
        char c1 = *s1, c2 = *s2;
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2) return (int)(unsigned char)c1 - (int)(unsigned char)c2;
        s1++; s2++;
    }
    return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

char *strstr(const char *haystack, const char *needle) {
    if (!haystack || !needle) return NULL;
    if (!*needle) return (char*)haystack;
    for (; *haystack; haystack++) {
        if (*haystack == *needle) {
            const char *h = haystack, *n = needle;
            while (*h && *n && *h == *n) { h++; n++; }
            if (!*n) return (char*)haystack;
        }
    }
    return NULL;
}

char *strcat(char *dest, const char *src) {
    char *d = dest;
    while (*d) d++;
    while ((*d++ = *src++));
    return dest;
}

/* =========================================================================
 * KONVERTIERUNGS-ROUTINEN
 * ========================================================================= */
void ku64toa(uint64_t val, char *buf) {
    char tmp[32];
    int p = 0;
    if (val == 0) tmp[p++] = '0';
    while (val > 0) {
        tmp[p++] = '0' + (char)(val % 10);
        val /= 10;
    }
    for (int i = 0; i < p; i++) {
        buf[i] = tmp[p - 1 - i];
    }
    buf[p] = '\0';
}

void kitoa(int64_t val, char *buf, int base) {
    if (base < 2 || base > 16) { buf[0] = '\0'; return; }
    char tmp[65];
    int p = 0;
    int is_neg = 0;

    if (val < 0 && base == 10) {
        is_neg = 1;
        val = -val;
    }

    uint64_t uval = (uint64_t)val;
    if (uval == 0) tmp[p++] = '0';

    static const char digits[] = "0123456789ABCDEF";
    while (uval > 0) {
        tmp[p++] = digits[uval % base];
        uval /= base;
    }
    if (is_neg) tmp[p++] = '-';

    for (int i = 0; i < p; i++) {
        buf[i] = tmp[p - 1 - i];
    }
    buf[p] = '\0';
}

int katoi(const char *s) {
    int res = 0, sign = 1;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') {
        res = res * 10 + (*s++ - '0');
    }
    return res * sign;
}