/* open705 product firmware - the application's small C library: text formatting (the same %s %c %u %d %x subset and the same
 * output as main/bootloader/core/util.c vsnprintf_, which the diag UI was written against), string helpers, the application's log ring. The
 * application has its own copy so that it needs nothing of the RT-core's side but the API (and builds for the host tests). */
#include "ui.h"

int ustrlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
int streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

int vsnprintf_(char *b, int cap, const char *fmt, va_list ap)
{
    int n = 0;
#define PUT(ch) do { char c_ = (ch); if (n < cap - 1) b[n] = c_; n++; } while (0)
    for (; *fmt; fmt++) {
        int zero = 0, width = 0, left = 0, t = 0;
        char tmp[12];
        if (*fmt != '%') { PUT(*fmt); continue; }
        fmt++;
        if (*fmt == '-') { left = 1; fmt++; }
        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == 'l') fmt++;
        switch (*fmt) {
        case 's': { const char *s = va_arg(ap, const char *); int l;
                    if (!s) s = "(null)";
                    l = ustrlen(s);
                    if (!left) while (l++ < width) PUT(' ');
                    while (*s) PUT(*s++);
                    if (left) while (l++ < width) PUT(' ');
                    continue; }
        case 'c': PUT((char)va_arg(ap, int)); continue;
        case '%': PUT('%'); continue;
        case 'd': { int v = va_arg(ap, int); uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
                    do { tmp[t++] = (char)('0' + u % 10); u /= 10; } while (u);
                    if (v < 0) tmp[t++] = '-';
                    break; }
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
    va_list ap; int n;
    va_start(ap, fmt); n = vsnprintf_(b, cap, fmt, ap); va_end(ap);
    return n;
}

/* the application's log: the last 16 lines (tests; the RT-core's log is the console's `log`) */
char app_log[16][96]; uint32_t app_log_n;
void log_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt); vsnprintf_(app_log[app_log_n % 16u], 96, fmt, ap); va_end(ap);
    app_log_n++;
}
uint32_t ms_now(void) { return api_time_ms(); }
void m_radio_sample(void) { api_sample(); }
