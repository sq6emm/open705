/* vlibc.h - heap and helpers of main/h264/vlibc.c (open705, GPL-3.0-or-later) */
#ifndef VLIBC_H
#define VLIBC_H
#include <stddef.h>
#include <stdint.h>
typedef struct { uint32_t total, used, peak, blocks, failed; } vd_heap_stats_t;
void  vd_heap_init(void *base, size_t bytes);      /* the arena malloc / free work in (again: forgets every block) */
void  vd_heap_stats(vd_heap_stats_t *s);
void *vd_malloc(size_t n);                          /* 32-byte aligned */
void  vd_free(void *p);
void *vd_realloc(void *p, size_t n);
void *vd_memcpy(void *d, const void *s, size_t n);
void *vd_memmove(void *d, const void *s, size_t n);
void *vd_memset(void *d, int c, size_t n);
extern void (*vd_log_hook)(const char *line);      /* stdio output of the library (0 = dropped) */
void  vd_panic(const char *why) __attribute__((noreturn));   /* given by the user of the library (firmware: a fault record) */
#endif
