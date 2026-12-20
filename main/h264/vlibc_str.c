/* vlibc_str.c - the string functions the DATV video module needs and the firmware has in main/bootloader/core/util.c (the module
 * links on its own, vdm.h). open705, GPL-3.0-or-later, own code. */
#include <stddef.h>
#include <stdint.h>
#include "vlibc.h"

int memcmp(const void *x, const void *y, size_t n) { const uint8_t *a = x, *b = y; for (; n--; a++, b++) if (*a != *b) return *a - *b; return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
char *strchr(const char *s, int c) { for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return 0; } }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (uint8_t)*a - (uint8_t)*b; }
int strncmp(const char *a, const char *b, size_t n) { for (; n; n--, a++, b++) if (*a != *b || !*a) return (uint8_t)*a - (uint8_t)*b; return 0; }
/* gcc emits calls to these for struct copies / clears even with -ffreestanding */
void *memcpy(void *d, const void *s, size_t n) { return vd_memcpy(d, s, n); }
void *memset(void *d, int c, size_t n) { return vd_memset(d, c, n); }
void *memmove(void *d, const void *s, size_t n) { return vd_memmove(d, s, n); }
