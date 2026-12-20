/* vlibc.c - the small freestanding C library under the trimmed libavcodec of main/h264 (open705, GPL-3.0-or-later, own code).
 *
 * Heap: one arena given by vd_heap_init (the firmware: the digi decoder arena while DATV runs; the host tests: a static
 * block). First fit over a chain of blocks, 32-byte aligned (libavcodec's av_malloc relies on malloc's alignment here: the build
 * has no posix_memalign), neighbours merged on free. libavcodec allocates a few hundred blocks per stream, so the linear walk
 * is cheap. vd_heap_stats reports the use and the peak.
 *
 * Strings: memcpy / memset / memmove word-wise (string.h maps them to vd_*). When VD_HOST is defined (host test build against
 * glibc) only the heap and the vd_* functions are compiled; everything else comes from the host C library.
 * printf family: integers, strings, %c, %p, %f (6 digits) - what the log and libavutil's few formatters need.
 * libm: plain series / range-reduction implementations, accurate to about 1e-12; the decoder path uses no floating point, only
 * the option / rational helpers of libavutil reach them. */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include "vlibc.h"

/* ---------------------------------------------------------------- heap */
typedef struct blk { uint32_t size; uint32_t used; uint32_t pad[6]; } blk_t;   /* 32 bytes: the payload stays 32-aligned */
static uint8_t *H0, *H1;
static uint32_t h_use, h_peak, h_nalloc, h_fail;
void (*vd_log_hook)(const char *line);

void vd_heap_init(void *base, size_t bytes)
{
    uintptr_t a = ((uintptr_t)base + 31u) & ~(uintptr_t)31u, e = ((uintptr_t)base + bytes) & ~(uintptr_t)31u;
    H0 = (uint8_t *)a; H1 = (uint8_t *)e; h_use = h_peak = h_nalloc = h_fail = 0;
    if (e > a + 64u) { blk_t *b = (blk_t *)H0; b->size = (uint32_t)(e - a); b->used = 0; }
    else H0 = H1 = 0;
}
void vd_heap_stats(vd_heap_stats_t *s)
{
    s->total = (uint32_t)(H1 - H0); s->used = h_use; s->peak = h_peak; s->blocks = h_nalloc; s->failed = h_fail;
}
static blk_t *nxt(blk_t *b) { return (blk_t *)((uint8_t *)b + b->size); }
void *vd_malloc(size_t n)
{
    uint32_t need;
    if (!H0 || n > 0x7FFFFF00u) { h_fail++; return 0; }
    need = (uint32_t)((n + sizeof(blk_t) + 31u) & ~31u);
    for (blk_t *b = (blk_t *)H0; (uint8_t *)b < H1; b = nxt(b)) {
        if (b->used) continue;
        while ((uint8_t *)nxt(b) < H1 && !nxt(b)->used) b->size += nxt(b)->size;    /* merge the free run */
        if (b->size < need) continue;
        if (b->size - need >= 64u) { blk_t *r = (blk_t *)((uint8_t *)b + need); r->size = b->size - need; r->used = 0; b->size = need; }
        b->used = 1; h_use += b->size; h_nalloc++;
        if (h_use > h_peak) h_peak = h_use;
        return b + 1;
    }
    h_fail++;
    return 0;
}
void vd_free(void *p)
{
    blk_t *b;
    if (!p) return;
    b = (blk_t *)p - 1;
    if ((uint8_t *)b < H0 || (uint8_t *)b >= H1 || !b->used) return;      /* not ours / twice: ignore */
    b->used = 0; h_use -= b->size; h_nalloc--;
    while ((uint8_t *)nxt(b) < H1 && !nxt(b)->used) b->size += nxt(b)->size;
}
void *vd_realloc(void *p, size_t n)
{
    blk_t *b; void *q; size_t have;
    if (!p) return vd_malloc(n);
    if (!n) { vd_free(p); return 0; }
    b = (blk_t *)p - 1; have = b->size - sizeof(blk_t);
    if (n <= have) return p;
    q = vd_malloc(n);
    if (q) { vd_memcpy(q, p, have); vd_free(p); }
    return q;
}

/* ---------------------------------------------------------------- memory */
void *vd_memcpy(void *d, const void *s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    if ((((uintptr_t)a | (uintptr_t)b) & 3u) == 0) {
        uint32_t *wa = (uint32_t *)a; const uint32_t *wb = (const uint32_t *)b;
        while (n >= 16) { uint32_t x0 = wb[0], x1 = wb[1], x2 = wb[2], x3 = wb[3]; wa[0] = x0; wa[1] = x1; wa[2] = x2; wa[3] = x3; wa += 4; wb += 4; n -= 16; }
        while (n >= 4) { *wa++ = *wb++; n -= 4; }
        a = (uint8_t *)wa; b = (const uint8_t *)wb;
    }
    while (n--) *a++ = *b++;
    return d;
}
void *vd_memmove(void *d, const void *s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    if (a <= b || a >= b + n) return vd_memcpy(d, s, n);
    while (n--) a[n] = b[n];
    return d;
}
void *vd_memset(void *d, int c, size_t n)
{
    uint8_t *a = d, v = (uint8_t)c;
    while (n && ((uintptr_t)a & 3u)) { *a++ = v; n--; }
    if (n >= 4) {
        uint32_t w = v * 0x01010101u, *wa = (uint32_t *)a;
        while (n >= 16) { wa[0] = w; wa[1] = w; wa[2] = w; wa[3] = w; wa += 4; n -= 16; }
        while (n >= 4) { *wa++ = w; n -= 4; }
        a = (uint8_t *)wa;
    }
    while (n--) *a++ = v;
    return d;
}

#ifndef VD_HOST
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <time.h>
#include <math.h>
#include <ctype.h>

int vd_errno;

void *malloc(size_t n) { return vd_malloc(n); }
void free(void *p) { vd_free(p); }
void *realloc(void *p, size_t n) { return vd_realloc(p, n); }
void *calloc(size_t n, size_t m)
{
    void *p;
    if (m && n > 0xFFFFFFFFu / m) return 0;
    p = vd_malloc(n * m);
    if (p) vd_memset(p, 0, n * m);
    return p;
}
int posix_memalign(void **p, size_t align, size_t n) { if (align > 32u) return EINVAL; *p = vd_malloc(n); return *p ? 0 : ENOMEM; }
void *aligned_alloc(size_t align, size_t n) { return align > 32u ? 0 : vd_malloc(n); }

void vd_assert_fail(const char *what, const char *file, int line)
{
    char b[160];
    snprintf(b, sizeof b, "h264: assertion %s failed at %s:%d", what, file, line);
    vd_panic(b);
}
void abort(void) { vd_panic("h264: abort"); }
void exit(int code) { (void)code; vd_panic("h264: exit"); }

void *memchr(const void *s, int c, size_t n) { const uint8_t *p = s; for (; n--; p++) if (*p == (uint8_t)c) return (void *)p; return 0; }
size_t strnlen(const char *s, size_t n) { size_t i = 0; while (i < n && s[i]) i++; return i; }
char *strrchr(const char *s, int c) { const char *r = 0; for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; } }
char *strstr(const char *h, const char *n)
{
    size_t k = strlen(n);
    if (!k) return (char *)h;
    for (; *h; h++) if (*h == *n && !strncmp(h, n, k)) return (char *)h;
    return 0;
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) ; return r; }
char *strncpy(char *d, const char *s, size_t n) { size_t i = 0; for (; i < n && s[i]; i++) d[i] = s[i]; for (; i < n; i++) d[i] = 0; return d; }
char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }
size_t strspn(const char *s, const char *a) { size_t i = 0; while (s[i] && strchr(a, s[i])) i++; return i; }
size_t strcspn(const char *s, const char *r) { size_t i = 0; while (s[i] && !strchr(r, s[i])) i++; return i; }
char *strpbrk(const char *s, const char *a) { for (; *s; s++) if (strchr(a, *s)) return (char *)s; return 0; }
char *strdup(const char *s) { size_t n = strlen(s) + 1; char *d = malloc(n); if (d) vd_memcpy(d, s, n); return d; }
char *strerror(int e) { static char b[24]; snprintf(b, sizeof b, "error %d", e); return b; }
int strerror_r(int e, char *b, size_t n) { snprintf(b, n, "error %d", e); return 0; }
char *strtok_r(char *s, const char *d, char **save)
{
    char *e;
    if (!s) s = *save;
    s += strspn(s, d);
    if (!*s) { *save = s; return 0; }
    e = s + strcspn(s, d);
    if (*e) *e++ = 0;
    *save = e;
    return s;
}
int strcasecmp(const char *a, const char *b) { while (*a && tolower(*a) == tolower(*b)) { a++; b++; } return tolower((uint8_t)*a) - tolower((uint8_t)*b); }
int strncasecmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) { int x = tolower((uint8_t)*a), y = tolower((uint8_t)*b); if (x != y || !x) return x - y; }
    return 0;
}

static int digv(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'z' ? (c | 32) - 'a' + 10 : 99; }
unsigned long long strtoull(const char *s, char **end, int base)
{
    unsigned long long v = 0; int neg = 0;
    while (isspace((uint8_t)*s)) s++;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] | 32) == 'x') { s += 2; base = 16; }
    else if (base == 0) base = *s == '0' ? 8 : 10;
    while (digv((uint8_t)*s) < base) v = v * (unsigned)base + (unsigned)digv((uint8_t)*s++);
    if (end) *end = (char *)s;
    return neg ? -v : v;
}
long long strtoll(const char *s, char **end, int base) { return (long long)strtoull(s, end, base); }
long strtol(const char *s, char **end, int base) { return (long)strtoull(s, end, base); }
unsigned long strtoul(const char *s, char **end, int base) { return (unsigned long)strtoull(s, end, base); }
int atoi(const char *s) { return (int)strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }
double strtod(const char *s, char **end)
{
    double v = 0, f = 1; int neg = 0, any = 0;
    const char *s0 = s;
    while (isspace((uint8_t)*s)) s++;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    while (isdigit((uint8_t)*s)) { v = v * 10 + (*s++ - '0'); any = 1; }
    if (*s == '.') { s++; while (isdigit((uint8_t)*s)) { f *= 0.1; v += (*s++ - '0') * f; any = 1; } }
    if (any && (*s | 32) == 'e') {
        const char *q = s + 1; int en = 0, e = 0;
        if (*q == '-' || *q == '+') en = *q++ == '-';
        if (isdigit((uint8_t)*q)) { while (isdigit((uint8_t)*q)) e = e * 10 + (*q++ - '0'); while (e--) v = en ? v / 10 : v * 10; s = q; }
    }
    if (end) *end = (char *)(any ? s : s0);
    return neg ? -v : v;
}
double atof(const char *s) { return strtod(s, 0); }
int abs(int v) { return v < 0 ? -v : v; }
long labs(long v) { return v < 0 ? -v : v; }
long long llabs(long long v) { return v < 0 ? -v : v; }
static uint32_t rnd = 1;
int rand(void) { rnd = rnd * 1103515245u + 12345u; return (int)((rnd >> 1) & 0x7FFFFFFF); }
void srand(unsigned s) { rnd = s; }
void qsort(void *b, size_t n, size_t sz, int (*cmp)(const void *, const void *))     /* insertion sort: n is small here */
{
    uint8_t *a = b, t[64];
    if (sz > sizeof t) return;
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && cmp(a + (j - 1) * sz, a + j * sz) > 0; j--) {
            vd_memcpy(t, a + j * sz, sz); vd_memcpy(a + j * sz, a + (j - 1) * sz, sz); vd_memcpy(a + (j - 1) * sz, t, sz);
        }
}
void *bsearch(const void *k, const void *b, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    size_t lo = 0, hi = n;
    while (lo < hi) { size_t m = (lo + hi) / 2; int c = cmp(k, (const uint8_t *)b + m * sz); if (!c) return (void *)((const uint8_t *)b + m * sz); if (c < 0) hi = m; else lo = m + 1; }
    return 0;
}

/* ---------------------------------------------------------------- printf */
typedef struct { char *b; size_t n, i; } out_t;
static void put(out_t *o, char c) { if (o->i + 1 < o->n) o->b[o->i] = c; o->i++; }
static void pad(out_t *o, int k, char c) { while (k-- > 0) put(o, c); }
int vsnprintf(char *buf, size_t n, const char *f, va_list ap)
{
    out_t o = { buf, n, 0 };
    for (; *f; f++) {
        int left = 0, zero = 0, plus = 0, w = 0, prec = -1, lng = 0, base = 10, upper = 0, neg = 0;
        char tmp[40]; int k = 0; unsigned long long v = 0; const char *s;
        if (*f != '%') { put(&o, *f); continue; }
        for (f++;; f++) { if (*f == '-') left = 1; else if (*f == '0') zero = 1; else if (*f == '+') plus = 1; else if (*f == ' ' || *f == '#') ; else break; }
        if (*f == '*') { w = va_arg(ap, int); if (w < 0) { left = 1; w = -w; } f++; } else while (isdigit((uint8_t)*f)) w = w * 10 + (*f++ - '0');
        if (*f == '.') { f++; prec = 0; if (*f == '*') { prec = va_arg(ap, int); f++; } else while (isdigit((uint8_t)*f)) prec = prec * 10 + (*f++ - '0'); }
        for (;; f++) { if (*f == 'l') lng++; else if (*f == 'h') ; else if (*f == 'z' || *f == 't') lng = 1; else if (*f == 'j' || *f == 'q') lng = 2; else break; }
        switch (*f) {
        case 'd': case 'i': {
            long long x = lng >= 2 ? va_arg(ap, long long) : lng ? (long long)va_arg(ap, long) : (long long)va_arg(ap, int);
            if (x < 0) { neg = 1; v = (unsigned long long)-x; } else v = (unsigned long long)x;
            goto num; }
        case 'o': base = 8; goto unum;
        case 'X': upper = 1; /* fall through */
        case 'x': base = 16; /* fall through */
        case 'u': unum:
            v = lng >= 2 ? va_arg(ap, unsigned long long) : lng ? (unsigned long long)va_arg(ap, unsigned long) : (unsigned long long)va_arg(ap, unsigned);
        num:
            do { int d = (int)(v % (unsigned)base); tmp[k++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10); v /= (unsigned)base; } while (v);
            while (k < prec) tmp[k++] = '0';
            if (neg || plus) tmp[k++] = neg ? '-' : '+';
            if (!left) { if (zero && prec < 0) { if (neg || plus) put(&o, tmp[--k]); pad(&o, w - k - (neg || plus), '0'); } else pad(&o, w - k, ' '); }
            { int kk = k; while (k) put(&o, tmp[--k]); if (left) pad(&o, w - kk, ' '); }
            break;
        case 'p': v = (uintptr_t)va_arg(ap, void *); put(&o, '0'); put(&o, 'x'); base = 16; w -= 2; goto num;
        case 'c': if (!left) pad(&o, w - 1, ' '); put(&o, (char)va_arg(ap, int)); if (left) pad(&o, w - 1, ' '); break;
        case 's': {
            int len; s = va_arg(ap, const char *); if (!s) s = "(null)";
            len = (int)strlen(s); if (prec >= 0 && len > prec) len = prec;
            if (!left) pad(&o, w - len, ' ');
            for (int i = 0; i < len; i++) put(&o, s[i]);
            if (left) pad(&o, w - len, ' ');
            break; }
        case 'f': case 'g': case 'e': case 'F': case 'G': case 'E': {
            double x = va_arg(ap, double); unsigned long long ip, fp; int p = prec < 0 ? 6 : prec > 9 ? 9 : prec; unsigned long long sc = 1;
            for (int i = 0; i < p; i++) sc *= 10;
            if (x < 0) { put(&o, '-'); x = -x; }
            if (x > 1.8e19) { put(&o, 'i'); put(&o, 'n'); put(&o, 'f'); break; }
            ip = (unsigned long long)x; fp = (unsigned long long)((x - (double)ip) * (double)sc + 0.5);
            if (fp >= sc) { ip++; fp -= sc; }
            do { tmp[k++] = (char)('0' + ip % 10); ip /= 10; } while (ip);
            while (k) put(&o, tmp[--k]);
            if (p) { put(&o, '.'); for (unsigned long long d = sc / 10; d; d /= 10) put(&o, (char)('0' + (fp / d) % 10)); }
            break; }
        case '%': put(&o, '%'); break;
        default: put(&o, '%'); if (*f) put(&o, *f); else f--; break;
        }
    }
    if (n) buf[o.i < n ? o.i : n - 1] = 0;
    return (int)o.i;
}
int snprintf(char *b, size_t n, const char *f, ...) { va_list ap; int r; va_start(ap, f); r = vsnprintf(b, n, f, ap); va_end(ap); return r; }
int sprintf(char *b, const char *f, ...) { va_list ap; int r; va_start(ap, f); r = vsnprintf(b, 4096, f, ap); va_end(ap); return r; }
FILE *stdin, *stdout, *stderr;
int vfprintf(FILE *fl, const char *f, va_list ap) { char b[200]; int r = vsnprintf(b, sizeof b, f, ap); (void)fl; if (vd_log_hook) vd_log_hook(b); return r; }
int fprintf(FILE *fl, const char *f, ...) { va_list ap; int r; va_start(ap, f); r = vfprintf(fl, f, ap); va_end(ap); return r; }
int printf(const char *f, ...) { va_list ap; int r; va_start(ap, f); r = vfprintf(stdout, f, ap); va_end(ap); return r; }
int fputs(const char *s, FILE *f) { (void)f; if (vd_log_hook) vd_log_hook(s); return 0; }
int fputc(int c, FILE *f) { (void)f; return c; }
int putchar(int c) { return c; }
int puts(const char *s) { return fputs(s, stdout); }
int fflush(FILE *f) { (void)f; return 0; }
int sscanf(const char *s, const char *fmt, ...) { (void)s; (void)fmt; return 0; }          /* no parsing of option strings */
FILE *fopen(const char *p, const char *m) { (void)p; (void)m; return 0; }
int fclose(FILE *f) { (void)f; return 0; }
size_t fread(void *b, size_t s, size_t n, FILE *f) { (void)b; (void)s; (void)n; (void)f; return 0; }
size_t fwrite(const void *b, size_t s, size_t n, FILE *f) { (void)b; (void)s; (void)f; return n; }

/* ---------------------------------------------------------------- time (no wall clock: libavutil only formats it) */
time_t time(time_t *t) { if (t) *t = 0; return 0; }
clock_t clock(void) { return 0; }
static struct tm tm0;
struct tm *gmtime_r(const time_t *t, struct tm *r) { (void)t; *r = tm0; r->tm_mday = 1; r->tm_year = 70; return r; }
struct tm *localtime_r(const time_t *t, struct tm *r) { return gmtime_r(t, r); }
struct tm *gmtime(const time_t *t) { return gmtime_r(t, &tm0); }
struct tm *localtime(const time_t *t) { return gmtime_r(t, &tm0); }
time_t mktime(struct tm *tm) { (void)tm; return 0; }
size_t strftime(char *s, size_t n, const char *f, const struct tm *tm) { (void)f; (void)tm; if (n) s[0] = 0; return 0; }

/* ---------------------------------------------------------------- libm */
double fabs(double x) { return x < 0 ? -x : x; }
float fabsf(float x) { return x < 0 ? -x : x; }
double floor(double x) { double t; if (x >= 9.0e15 || x <= -9.0e15 || x != x) return x; t = (double)(long long)x; return t > x ? t - 1 : t; }
double ceil(double x) { double t = floor(x); return t < x ? t + 1 : t; }
float floorf(float x) { return (float)floor(x); }
float ceilf(float x) { return (float)ceil(x); }
long lround(double x) { return (long)(x < 0 ? -floor(-x + 0.5) : floor(x + 0.5)); }
long long llround(double x) { return (long long)(x < 0 ? -floor(-x + 0.5) : floor(x + 0.5)); }
double sqrt(double x) { double r; if (x <= 0) return x == 0 ? 0 : NAN; r = x > 1 ? x : 1; for (int i = 0; i < 60; i++) { double n = 0.5 * (r + x / r); if (n == r) break; r = n; } return r; }
float sqrtf(float x) { return (float)sqrt(x); }
double ldexp(double x, int e) { while (e > 0) { x *= 2; e--; } while (e < 0) { x *= 0.5; e++; } return x; }
double scalbn(double x, int e) { return ldexp(x, e); }
double frexp(double x, int *e) { int k = 0; if (x == 0 || x != x) { *e = 0; return x; } while (fabs(x) >= 1) { x *= 0.5; k++; } while (fabs(x) < 0.5) { x *= 2; k--; } *e = k; return x; }
double exp(double x)
{
    int k; double r, t, s;
    if (x > 709) return HUGE_VAL;
    if (x < -745) return 0;
    k = (int)floor(x / M_LN2 + 0.5); r = x - k * M_LN2;
    s = 1; t = 1;
    for (int i = 1; i < 25; i++) { t *= r / i; s += t; }
    return ldexp(s, k);
}
double log(double x)
{
    int e; double m, z, z2, s = 0, t;
    if (x <= 0) return x == 0 ? -HUGE_VAL : NAN;
    m = frexp(x, &e) * 2; e--;                         /* x = m 2^e, m in [1, 2) */
    if (m > M_SQRT2) { m *= 0.5; e++; }
    z = (m - 1) / (m + 1); z2 = z * z; t = z;
    for (int i = 1; i < 60; i += 2) { s += t / i; t *= z2; }
    return 2 * s + e * M_LN2;
}
float logf(float x) { return (float)log(x); }
double log10(double x) { return log(x) / M_LN10; }
double pow(double x, double y)
{
    if (y == 0) return 1;
    if (x == 0) return 0;
    if (x < 0) { long long n = (long long)y; if ((double)n != y) return NAN; return (n & 1) ? -exp(y * log(-x)) : exp(y * log(-x)); }
    return exp(y * log(x));
}
double sin(double x)
{
    double s = 0, t; int n = (int)floor(x / (2 * M_PI) + 0.5);
    x -= n * 2 * M_PI; t = x;
    for (int i = 1; i < 40; i += 2) { s += t; t *= -x * x / ((i + 1) * (i + 2)); }
    return s;
}
double cos(double x) { return sin(x + M_PI / 2); }
double tan(double x) { return sin(x) / cos(x); }
float tanf(float x) { return (float)tan(x); }
double atan(double x)
{
    double s = 0, t, x2; int inv = 0, neg = x < 0;
    if (neg) x = -x;
    if (x > 1) { x = 1 / x; inv = 1; }
    if (x > 0.4142135623730950) { double r = (x - 1) / (x + 1); s = M_PI / 4 + atan(r); }
    else { t = x; x2 = x * x; for (int i = 1; i < 80; i += 2) { s += t / i; t *= -x2; } }
    if (inv) s = M_PI / 2 - s;
    return neg ? -s : s;
}
double atan2(double y, double x)
{
    if (x > 0) return atan(y / x);
    if (x < 0) return y >= 0 ? atan(y / x) + M_PI : atan(y / x) - M_PI;
    return y > 0 ? M_PI / 2 : y < 0 ? -M_PI / 2 : 0;
}
double asin(double x) { return atan2(x, sqrt(1 - x * x)); }
double acos(double x) { return atan2(sqrt(1 - x * x), x); }
double sinh(double x) { return (exp(x) - exp(-x)) / 2; }
double cosh(double x) { return (exp(x) + exp(-x)) / 2; }
double tanh(double x) { double a = exp(2 * x); return (a - 1) / (a + 1); }
double fmod(double x, double y) { double q; if (y == 0) return NAN; q = x / y; q = q < 0 ? -floor(-q) : floor(q); return x - q * y; }
float fmodf(float x, float y) { return (float)fmod(x, y); }
double fmin(double x, double y) { return x < y ? x : y; }
double fmax(double x, double y) { return x > y ? x : y; }
float fminf(float x, float y) { return x < y ? x : y; }
float fmaxf(float x, float y) { return x > y ? x : y; }
double modf(double x, double *ip) { double t = x < 0 ? -floor(-x) : floor(x); *ip = t; return x - t; }
#endif
