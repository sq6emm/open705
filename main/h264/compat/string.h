/* open705 main/h264/compat (GPL-3.0-or-later): string functions. memcpy / memset / memmove go to the word-wise versions of
 * main/h264/vlibc.c (vd_*): the firmware's own (main/bootloader/core/util.c) copy byte by byte. */
#ifndef VD_STRING_H
#define VD_STRING_H
#include <stddef.h>
void *vd_memcpy(void *d, const void *s, size_t n);
void *vd_memmove(void *d, const void *s, size_t n);
void *vd_memset(void *d, int c, size_t n);
#define memcpy(d, s, n)  vd_memcpy(d, s, n)
#define memmove(d, s, n) vd_memmove(d, s, n)
#define memset(d, c, n)  vd_memset(d, c, n)
int memcmp(const void *a, const void *b, size_t n);
void *memchr(const void *s, int c, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t n);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *h, const char *n);
char *strcpy(char *d, const char *s);
char *strncpy(char *d, const char *s, size_t n);
char *strcat(char *d, const char *s);
size_t strspn(const char *s, const char *a);
size_t strcspn(const char *s, const char *r);
char *strpbrk(const char *s, const char *a);
char *strdup(const char *s);
char *strerror(int e);
int strerror_r(int e, char *b, size_t n);
char *strtok_r(char *s, const char *d, char **save);
#endif
