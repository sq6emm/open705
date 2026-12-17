/* open705 bootloader - libc-free helpers */
#include "svc.h"

void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    if ((((uintptr_t)a | (uintptr_t)b) & 3) == 0) {
        while (n >= 4) { *(uint32_t *)a = *(const uint32_t *)b; a += 4; b += 4; n -= 4; }
    }
    while (n--) *a++ = *b++;
    return d;
}
void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    if (a <= b || a >= b + n) return memcpy(d, s, n);
    while (n--) a[n] = b[n];
    return d;
}
void *memset(void *d, int c, size_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }
int memcmp(const void *x, const void *y, size_t n)
{
    const uint8_t *a = x, *b = y;
    if ((((uintptr_t)a | (uintptr_t)b) & 3) == 0)
        while (n >= 4 && *(const uint32_t *)a == *(const uint32_t *)b) { a += 4; b += 4; n -= 4; }
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
char *strchr(const char *s, int c) { for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return 0; } }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (uint8_t)*a - (uint8_t)*b; }
int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) { if (*a != *b) return (uint8_t)*a - (uint8_t)*b; if (!*a) break; }
    return 0;
}
int streq(const char *a, const char *b) { return strcmp(a, b) == 0; }
char to_upper(char c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }

uint32_t crc32_upd(uint32_t crc, const void *p, uint32_t n)
{
    static uint32_t tab[256];
    const uint8_t *b = p;
    if (!tab[1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
    }
    crc = ~crc;
    while (n--) crc = tab[(crc ^ *b++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = to_upper(c);
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
int parse_u32(const char *s, uint32_t *v)
{
    uint32_t r = 0; int n = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        for (s += 2; *s; s++, n++) { int h = hexv(*s); if (h < 0 || n >= 8) return -1; r = r << 4 | (uint32_t)h; }
    } else {
        for (; *s; s++, n++) { if (*s < '0' || *s > '9' || n >= 10) return -1; r = r * 10 + (uint32_t)(*s - '0'); }
    }
    if (!n) return -1;
    *v = r; return 0;
}
int hex2bin(const char *s, uint8_t *out, int n)
{
    for (int i = 0; i < n; i++) {
        int a = hexv(s[2 * i]); if (a < 0) return -1;
        int b = hexv(s[2 * i + 1]); if (b < 0) return -1;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return s[2 * n] ? -1 : 0;
}
void bin2hex(const uint8_t *in, int n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[2 * i] = d[in[i] >> 4]; out[2 * i + 1] = d[in[i] & 15]; }
    out[2 * n] = 0;
}

/* %s %c %u %d %x %X with optional width (0-pad for numbers, '-' left-justify for %s), %% */
int vsnprintf_(char *b, int cap, const char *fmt, va_list ap)
{
    int n = 0;
#define PUT(ch) do { char c_ = (ch); if (n < cap - 1) b[n] = c_; n++; } while (0)   /* evaluate (ch) exactly once */
    for (; *fmt; fmt++) {
        if (*fmt != '%') { PUT(*fmt); continue; }
        fmt++;
        int zero = 0, width = 0, left = 0;
        if (*fmt == '-') { left = 1; fmt++; }
        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == 'l') fmt++;
        char tmp[12]; int t = 0;
        switch (*fmt) {
        case 's': { const char *s = va_arg(ap, const char *); if (!s) s = "(null)";
                    int l = (int)strlen(s);
                    if (!left) while (l++ < width) PUT(' ');
                    while (*s) PUT(*s++);
                    if (left) while (l++ < width) PUT(' ');
                    continue; }
        case 'c': PUT((char)va_arg(ap, int)); continue;
        case '%': PUT('%'); continue;
        case 'd': { int v = va_arg(ap, int); uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
                    do { tmp[t++] = (char)('0' + u % 10); u /= 10; } while (u);
                    if (v < 0) { tmp[t++] = '-'; } break; }
        case 'u': { uint32_t u = va_arg(ap, uint32_t);
                    do { tmp[t++] = (char)('0' + u % 10); u /= 10; } while (u); break; }
        case 'x': case 'X': { uint32_t u = va_arg(ap, uint32_t);
                    do { tmp[t++] = "0123456789abcdef"[u & 15]; u >>= 4; } while (u); break; }
        default: PUT('?'); continue;
        }
        while (t < width) { PUT(zero ? '0' : ' '); width--; }
        while (t) PUT(tmp[--t]);
    }
    if (cap > 0) b[n < cap - 1 ? n : cap - 1] = 0;
    return n;
#undef PUT
}
int snprintf_(char *b, int cap, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); int n = vsnprintf_(b, cap, fmt, ap); va_end(ap); return n;
}

int strcmp_nocase(const char *a, const char *b)
{
    while (*a && to_upper(*a) == to_upper(*b)) { a++; b++; }
    return (unsigned char)to_upper(*a) - (unsigned char)to_upper(*b);
}
