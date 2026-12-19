/* open705 main/h264/compat (GPL-3.0-or-later): the heap is main/h264/vlibc.c's arena allocator (vd_heap_init) */
#ifndef VD_STDLIB_H
#define VD_STDLIB_H
#include <stddef.h>
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 0x7fffffff
void *malloc(size_t n);
void *calloc(size_t n, size_t m);
void *realloc(void *p, size_t n);
void free(void *p);
int posix_memalign(void **p, size_t align, size_t n);
void *aligned_alloc(size_t align, size_t n);
void abort(void) __attribute__((noreturn));
void exit(int code) __attribute__((noreturn));
int atoi(const char *s);
long atol(const char *s);
long strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
long long strtoll(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
double strtod(const char *s, char **end);
double atof(const char *s);
int abs(int v);
long labs(long v);
long long llabs(long long v);
int rand(void);
void srand(unsigned s);
void qsort(void *b, size_t n, size_t sz, int (*cmp)(const void *, const void *));
void *bsearch(const void *k, const void *b, size_t n, size_t sz, int (*cmp)(const void *, const void *));
#endif
