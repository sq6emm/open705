/* open705 bootloader - log: RAM ring (always) + \OPEN705\LOG.TXT on the SD card (appended, synced per line) */
#include "svc.h"
#include "fatfs/ff.h"
#include "fsg.h"

#define RING 0x4000
static char ring[RING];
static uint32_t ring_w, ring_n;
static uint32_t ring_total, ring_sd_total;         /* bytes ever logged / of those already written to a card */
static int log_attached_once;
static FIL logfil;
int log_sd_ok;
int cur_sink = SINK_CON;
extern void (*oprintf_hook)(const char *line);     /* menu.c: copy of the command output for the screen */

static void ring_put(const char *s, uint32_t n)
{
    ring_total += n;
    while (n--) { ring[ring_w] = *s++; ring_w = (ring_w + 1) % RING; if (ring_n < RING) ring_n++; }
}
/* the last `last` bytes of the ring (all of it when last >= what the ring holds) */
static void ring_out_last(void (*put)(const void *, uint32_t), uint32_t last)
{
    uint32_t n = last < ring_n ? last : ring_n, start = (ring_w + RING - n) % RING;
    while (n) { uint32_t k = RING - start < n ? RING - start : n; put(ring + start, k); start = (start + k) % RING; n -= k; }
}
static void ring_out(void (*put)(const void *, uint32_t))
{
    uint32_t start = (ring_w + RING - ring_n) % RING, n = ring_n;
    while (n) { uint32_t k = RING - start < n ? RING - start : n; put(ring + start, k); start = (start + k) % RING; n -= k; }
}
static void sd_put(const void *p, uint32_t n)
{
    UINT bw;
    if (log_sd_ok && (f_write(&logfil, p, n, &bw) != FR_OK || bw != n)) log_sd_ok = 0;
}

int log_printf(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    int n = snprintf_(line, sizeof line, "[%6u.%03u] ", ms_now() / 1000, ms_now() % 1000);
    va_start(ap, fmt);
    n += vsnprintf_(line + n, (int)sizeof line - n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 3) n = (int)sizeof line - 3;
    line[n++] = '\r'; line[n++] = '\n';
    ring_put(line, (uint32_t)n);
    if (log_sd_ok && fs_timed_out) log_sd_ok = 0;
    if (log_sd_ok && !in_disk_io) { sd_put(line, (uint32_t)n); if (f_sync(&logfil) != FR_OK) log_sd_ok = 0; else ring_sd_total = ring_total; }
    return n;
}

void log_sd_attach(void)
{
    f_mkdir("/OPEN705");
    if (f_open(&logfil, "/OPEN705/LOG.TXT", FA_WRITE | FA_OPEN_APPEND) != FR_OK) return;
    log_sd_ok = 1;
    if (!log_attached_once) { sd_put("\r\n==== boot ====\r\n", 18); ring_out(sd_put); }     /* everything logged before the card was up */
    else { sd_put("\r\n==== card inserted ====\r\n", 27); ring_out_last(sd_put, ring_total - ring_sd_total); }   /* what no card has yet */
    log_attached_once = 1;
    if (f_sync(&logfil) != FR_OK) log_sd_ok = 0; else ring_sd_total = ring_total;
}
/* the card was pulled: the open file is dropped (nothing can be closed any more) */
void log_sd_detach(void) { log_sd_ok = 0; }

/* before the hand-over: last lines are on the card, file closed, volume unmounted */
void log_close(void)
{
    if (log_sd_ok) { log_sd_ok = 0; f_close(&logfil); }
    if (sd_mounted) { sd_mounted = 0; f_mount(0, "", 0); }
}

static void con_put(const void *p, uint32_t n) { con_write(p, (int)n); }
/* does \\OPEN705\\LOG.TXT contain this text? (run-once nonce check; streams through blkbuf) */
int log_contains(const char *needle)
{
    static FIL f;
    UINT br;
    uint32_t nl = (uint32_t)strlen(needle), keep = 0;
    int found = 0;
    if (!nl || nl > 200 || f_open(&f, "/OPEN705/LOG.TXT", FA_READ) != FR_OK) return 0;
    while (!found) {
        if (f_read(&f, blkbuf + keep, 0x8000, &br) != FR_OK || !br) break;
        uint32_t tot = keep + br;
        for (uint32_t i = 0; i + nl <= tot; i++)
            if (blkbuf[i] == (uint8_t)needle[0] && !memcmp(blkbuf + i, needle, nl)) { found = 1; break; }
        keep = tot < nl ? tot : nl - 1;
        memmove(blkbuf, blkbuf + tot - keep, keep);
    }
    f_close(&f);
    return found;
}

void log_dump(void) { ring_out(con_put); }

void oprintf(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf_(line, sizeof line - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 3) n = (int)sizeof line - 3;
    idle_touch();
    if (oprintf_hook) { line[n] = 0; oprintf_hook(line); }
    if (cur_sink & SINK_LOG) { line[n] = 0; log_printf("  %s", line); }
    if (cur_sink & SINK_CON) { line[n++] = '\r'; line[n++] = '\n'; con_write(line, n); }
}
