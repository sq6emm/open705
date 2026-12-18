/* open705 - the freestanding run-time of the codec2 port (main/codec2, docs/FREEDV.md "Port"): heap, stdio sinks, the few
 * string functions, assert, cabsf / cargf. Built for the target only; the host build of the port uses the system C library.
 *
 * Heap: codec2 allocates its state in freedv_open and frees it in freedv_close, and the LDPC decoder allocates and frees its
 * node arrays once per codeword (mpdecode_core.c run_ldpc_decoder): a first-fit list over one arena given by the caller
 * (c2p_heap_init), blocks in address order, neighbours merged on free. 8-byte alignment (doubles, NEON loads). The arena is
 * the caller's: nothing here is static except the list head and the counters. Not thread- or interrupt-safe (main loop only). */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include "c2_port.h"

struct blk { uint32_t size; uint32_t used; };          /* size includes the header; multiple of 8 */
#define HDR ((uint32_t)sizeof(struct blk))
static uint8_t *h_base, *h_end;
static struct c2p_heap_stats hs;

void c2p_heap_init(void *base, uint32_t bytes)
{
    uintptr_t b = ((uintptr_t)base + 7u) & ~(uintptr_t)7u;
    uintptr_t e = ((uintptr_t)base + bytes) & ~(uintptr_t)7u;
    h_base = (uint8_t *)b; h_end = (uint8_t *)e;
    hs.arena = (uint32_t)(e - b); hs.in_use = hs.peak = 0; hs.allocs = hs.frees = hs.fails = 0;
    if (e > b + HDR) { struct blk *k = (struct blk *)b; k->size = (uint32_t)(e - b); k->used = 0; }
    else h_base = h_end = 0;
}

void c2p_heap_stats(struct c2p_heap_stats *s) { *s = hs; }

void *malloc(size_t n)
{
    uint32_t need = (uint32_t)((n + HDR + 7u) & ~(size_t)7u);
    uint8_t *p;
    if (!h_base || n > 0x7FFFFFF0u) { hs.fails++; return 0; }
    for (p = h_base; p < h_end; p += ((struct blk *)p)->size) {
        struct blk *k = (struct blk *)p;
        if (k->used || k->size < need) continue;
        if (k->size - need >= HDR + 8u) {               /* split: the rest stays free */
            struct blk *r = (struct blk *)(p + need);
            r->size = k->size - need; r->used = 0; k->size = need;
        }
        k->used = 1;
        hs.allocs++; hs.in_use += k->size; if (hs.in_use > hs.peak) hs.peak = hs.in_use;
        return p + HDR;
    }
    hs.fails++;
    return 0;
}

void free(void *v)
{
    uint8_t *p, *prev = 0;
    struct blk *k;
    if (!v) return;
    k = (struct blk *)((uint8_t *)v - HDR);
    if ((uint8_t *)k < h_base || (uint8_t *)k >= h_end || !k->used) { c2p_assert_fail("free: not a heap block", __FILE__, __LINE__); }
    k->used = 0; hs.frees++; hs.in_use -= k->size;
    for (p = h_base; p < h_end; ) {                     /* merge every run of free neighbours (the list is short: tens of blocks) */
        struct blk *b = (struct blk *)p;
        if (!b->used && prev && !((struct blk *)prev)->used) { ((struct blk *)prev)->size += b->size; p = prev + ((struct blk *)prev)->size; continue; }
        prev = p; p += b->size;
    }
}

void *calloc(size_t n, size_t m)
{
    size_t t = n * m;
    uint8_t *p;
    if (m && t / m != n) { hs.fails++; return 0; }
    p = malloc(t);
    if (p) for (size_t i = 0; i < t; i++) p[i] = 0;
    return p;
}

void *realloc(void *v, size_t n)
{
    struct blk *k;
    uint8_t *p;
    if (!v) return malloc(n);
    k = (struct blk *)((uint8_t *)v - HDR);
    if (k->size - HDR >= n) return v;
    p = malloc(n);
    if (p) { for (uint32_t i = 0; i < k->size - HDR; i++) p[i] = ((uint8_t *)v)[i]; free(v); }
    return p;
}

/* ---- assert / exit: the engine's fault hook (the glue longjmps out of the library; default = stop here) */
static void (*fail_hook)(const char *, const char *, int);
void c2p_set_fail_hook(void (*h)(const char *expr, const char *file, int line)) { fail_hook = h; }
void c2p_assert_fail(const char *expr, const char *file, int line)
{
    if (fail_hook) fail_hook(expr, file, line);
    for (;;) { }
}
void exit(int code) { (void)code; c2p_assert_fail("exit", "", 0); }
void abort(void) { c2p_assert_fail("abort", "", 0); }

/* ---- stdio: codec2 only reports to stderr (debug) and never needs the text */
struct c2p_file { int dummy; };
static struct c2p_file c2p_files[3];
FILE_T *const stdin = &c2p_files[0], *const stdout = &c2p_files[1], *const stderr = &c2p_files[2];
int printf(const char *f, ...) { (void)f; return 0; }
int fprintf(FILE_T *s, const char *f, ...) { (void)s; (void)f; return 0; }
int vfprintf(FILE_T *s, const char *f, va_list a) { (void)s; (void)f; (void)a; return 0; }
int fputs(const char *t, FILE_T *s) { (void)t; (void)s; return 0; }
int putchar(int c) { return c; }
int fflush(FILE_T *s) { (void)s; return 0; }
size_t fwrite(const void *p, size_t n, size_t m, FILE_T *s) { (void)p; (void)s; return n * m; }
size_t fread(void *p, size_t n, size_t m, FILE_T *s) { (void)p; (void)n; (void)m; (void)s; return 0; }
FILE_T *fopen(const char *n, const char *m) { (void)n; (void)m; return 0; }
int fclose(FILE_T *s) { (void)s; return 0; }

/* ---- string: weak, the firmware's own memcpy / memset / memmove win where it has them */
__attribute__((weak)) void *memcpy(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; return d; }
__attribute__((weak)) void *memset(void *d, int c, size_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }
__attribute__((weak)) void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    if (a < b) while (n--) *a++ = *b++; else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
__attribute__((weak)) int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (uint8_t)*a - (uint8_t)*b; }
__attribute__((weak)) size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
__attribute__((weak)) char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) { } return r; }
