/* open705 product firmware - RAM log ring. Same layout and symbol names as main/diag/out.c (ring, ring_w, ring_n),
 * so that the emulation rig (emu/diag/rig.py Session.ram_log) reads it unchanged. M0 has no console and writes
 * nothing to the SD card; a log export joins the hidden service menu (PRODUCT_FW_PLAN 3, S3). */
#include "rt.h"

#define RING 0x8000u
char ring[RING];
uint32_t ring_w, ring_n;

static void put(const char *s, int n)
{
    for (int i = 0; i < n; i++) {
        ring[ring_w] = s[i];
        ring_w = (ring_w + 1) & (RING - 1);
        if (ring_n < RING) ring_n++;
    }
}

int log_printf(const char *fmt, ...)
{
    char b[200]; va_list ap; int n, h;
    h = snprintf_(b, 16, "[%7u] ", ms_now());
    va_start(ap, fmt); n = vsnprintf_(b + h, (int)sizeof b - h - 2, fmt, ap); va_end(ap);
    n += h;
    if (n > (int)sizeof b - 3) n = (int)sizeof b - 3;     /* vsnprintf_ returns the untruncated length */
    b[n++] = '\r'; b[n++] = '\n';
    put(b, n);
    return n;
}
