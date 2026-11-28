#ifndef KLIB_H
#define KLIB_H

#include <stddef.h>
#include <stdint.h>

#ifndef UINT32
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef uint64_t  UINTN;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Standard Memory Builtins (von GCC -O2 verlangt) */
void*  memcpy(void *dest, const void *src, size_t n);
void*  memset(void *s, int c, size_t n);
void*  memmove(void *dest, const void *src, size_t n);
int    memcmp(const void *s1, const void *s2, size_t n);

/* Standard String Builtins */
size_t strlen(const char *s);
char*  strcpy(char *dest, const char *src);
char*  strncpy(char *dest, const char *src, size_t n);
int    strcmp(const char *s1, const char *s2);
int    strncmp(const char *s1, const char *s2, size_t n);
int    strcasecmp(const char *s1, const char *s2);
int    strncasecmp(const char *s1, const char *s2, size_t n);
char*  strstr(const char *haystack, const char *needle);
char*  strcat(char *dest, const char *src);

/* Kernel Konvertierungs- & Formatierungs-Tools */
void   kitoa(int64_t val, char *buf, int base);
void   ku64toa(uint64_t val, char *buf);
int    katoi(const char *s);

#ifdef __cplusplus
}
#endif

#endif /* KLIB_H */