/* open705 diagnostic firmware - output: console queue (never blocks), RAM log ring, SD files.
 *   dprintf()     console line                         + RAM ring
 *   rprintf()     result line: console + \DIAG\REPORT.TXT + RAM ring
 *   log_printf()  driver / trace line (svc interface): \DIAG\LOG.TXT + RAM ring (console only with `log`)
 * SD lines are queued in RAM and written by sdq_flush() from the top-level poll, and only while the
 * switched rails are off (an SD write can exceed the 131 ms watchdog period that guards PWRS). */
#include "diag.h"
#include "fatfs/ff.h"
#include "fsg.h"
void wlan_con_tee(const char *s, uint32_t n);     /* module WLAN (m_wlan_app.c) */

int con_space(void);                        /* con_inc.c */

/* ---- RAM ring (same shape as main/bootloader/core/log.c: the harness reads `ring`) ---- */
#define RING 0x8000
char ring[RING];
uint32_t ring_w, ring_n;
static void ring_put(const char *s, uint32_t n)
{
    while (n--) { ring[ring_w] = *s++; ring_w = (ring_w + 1) % RING; if (ring_n < RING) ring_n++; }
}

/* ---- console queue ---- */
#define CQ 0x10000u
static char cq[CQ];
static uint32_t cq_w, cq_r;
uint32_t out_dropped;
static void cq_put(const char *s, uint32_t n)
{
    if (n > CQ) return;
    { void m_bt_con_out(const char *, uint32_t); m_bt_con_out(s, n); }   /* m_bt.c: console over Bluetooth (off by default) */
    wlan_con_tee(s, n);                     /* module WLAN: copy for the TCP console client */
    while (cq_w - cq_r + n > CQ) {          /* full: the oldest line goes (it is in the RAM ring / on the card) */
        while (cq_w != cq_r && cq[cq_r % CQ] != '\n') cq_r++;
        if (cq_w != cq_r) cq_r++;
        out_dropped++;
    }
    while (n--) cq[cq_w++ % CQ] = *s++;
}
void out_pump(void)
{
    char tmp[256];
    if (cq_w == cq_r || !con_connected()) return;
    for (int round = 0; round < 4 && cq_w != cq_r; round++) {
        int sp = con_space() - 8, n = 0;
        if (sp <= 0) return;
        while (n < sp && n < (int)sizeof tmp && cq_r + (uint32_t)n != cq_w) { tmp[n] = cq[(cq_r + (uint32_t)n) % CQ]; n++; }
        con_write(tmp, n);                  /* fits as a whole: cannot wait */
        cq_r += (uint32_t)n;
    }
}

/* ---- SD queue: records {tag, len, text} ---- */
#define SDQ 0x10000u
static char sdq[SDQ];
static uint32_t sdq_w, sdq_r, sdq_lost;
static FATFS fs;
static FIL f_log, f_rep;
int sd_mounted, out_sd_ok;
static uint8_t flushing;

static void sdq_put(char tag, const char *s, int n)
{
    if (sdq_w - sdq_r + (uint32_t)n + 3u > SDQ) { sdq_lost++; return; }
    sdq[sdq_w++ % SDQ] = tag; sdq[sdq_w++ % SDQ] = (char)n;
    for (int i = 0; i < n; i++) sdq[sdq_w++ % SDQ] = s[i];
}

/* ---- card state (0.5). SDHI card-detect: SD_INFO1 bit 5 = level, bit 3 / bit 4 = removal / insertion latched
 * (write 0 to clear). The idle loop looks at them; a removal drops everything that belongs to the old card
 * (mount, the two output files, the latched FatFs time-out), an insertion asks for ONE re-init attempt from
 * the idle loop 0.5 s later; every SD user calls sd_use() first, which also re-initialises after a failed or
 * timed-out transfer (sd_err_step / fs_timed_out: the card's state is unknown then).
 * If a card works while card-detect reads "absent" (seen at start-up), card-detect is not trusted at all. */
#define SD_INFO1 REG16(0xE804E01Cu)
extern int in_disk_io;
static uint8_t cd_known, cd_last, cd_off, sd_retry;
static uint32_t sd_retry_t;
int sd_card_present(void) { return cd_off || (SD_INFO1 & 0x0020u) != 0; }
void sd_drop(void)
{
    if (sd_mounted) f_mount(0, "", 0);
    sd_ready = 0; sd_mounted = 0; out_sd_ok = 0;
    fs_timed_out = 0; fs_deadline = 0; sd_err_step = 0;
}
void sd_poll(void)
{
    uint16_t i1; int p, gone;
    if (cd_off || in_disk_io || flushing) return;
    i1 = SD_INFO1; p = (i1 & 0x0020u) != 0;
    if (i1 & 0x0018u) SD_INFO1 = (uint16_t)~(i1 & 0x0018u);
    if (!cd_known) { cd_known = 1; cd_last = (uint8_t)p; return; }
    gone = cd_last && (!p || (i1 & 0x0008u));
    if (gone) {
        int had = sd_ready;
        sd_drop();
        log_printf("sd: card removed (SD_INFO1 %04x)%s", i1, had ? ": mount and output files dropped" : "");
    }
    if (p && (!cd_last || gone)) {
        log_printf("sd: card inserted (SD_INFO1 %04x): re-initialised on the next SD use", i1);
        sd_retry = 1; sd_retry_t = ms_now();
    }
    cd_last = (uint8_t)p;
}
int sd_use(void)
{
    int r, first = !cd_known;               /* first use: SDHI not set up yet, card-detect not readable before sd_init */
    if (!first) {
        sd_poll();
        if (!sd_card_present()) { if (sd_ready || sd_mounted) sd_drop(); return 1; }
        if (sd_ready && !fs_timed_out && !sd_err_step) return 0;
        if (sd_ready) log_printf("sd: last transfer failed (step %d%s): card state unknown, re-initialising", sd_err_step, fs_timed_out ? ", FatFs time-out" : "");
    }
    sd_drop();
    r = sd_init();
    if (first) {
        if (!r && !(SD_INFO1 & 0x0020u)) { cd_off = 1; log_printf("sd: card works but card-detect reads absent: card-detect is not used"); }
        sd_poll();                          /* base level for the idle loop */
    }
    if (r) {
        if (!cd_off && !(SD_INFO1 & 0x0020u)) { log_printf("sd: no card in the slot (SD_INFO1 card-detect)"); return 1; }
        log_printf("sd: init FAILED step %d (INFO2:INFO1 %08x)", -r, sd_err_info);
        return r;
    }
    sd_err_step = 0;
    log_printf("sd: card ok, %u sectors (%u MiB)", sd_sectors(), sd_sectors() / 2048);
    out_sd_attach();
    log_printf("sd: %s", out_sd_ok ? "\\DIAG\\LOG.TXT + REPORT.TXT open" : sd_mounted ? "mounted, files could NOT be opened" : "FAT mount failed (FAT32 only)");
    return 0;
}

void out_sd_attach(void)
{
    if (f_mount(&fs, "", 1) != FR_OK) return;
    sd_mounted = 1;
    f_mkdir("/DIAG");
    if (f_open(&f_log, "/DIAG/LOG.TXT", FA_WRITE | FA_OPEN_APPEND) != FR_OK) return;
    if (f_open(&f_rep, "/DIAG/REPORT.TXT", FA_WRITE | FA_OPEN_APPEND) != FR_OK) { f_close(&f_log); return; }
    out_sd_ok = 1;
}

void sdq_flush(void)
{
    char line[260]; UINT bw; int wl = 0, wr = 0;
    if (flushing || in_disk_io || pwrs_refs || wdt_guard_on()) return;
    if (!out_sd_ok && sd_retry && ms_now() - sd_retry_t >= 500u) {      /* a card was inserted: one attempt, from the idle loop */
        sd_retry = 0; flushing = 1; sd_use(); flushing = 0;
    }
    if (!out_sd_ok || sdq_w == sdq_r) return;
    if (fs_timed_out) { out_sd_ok = 0; return; }
    flushing = 1;
    while (sdq_w != sdq_r && out_sd_ok) {
        char tag = sdq[sdq_r++ % SDQ]; int n = (uint8_t)sdq[sdq_r++ % SDQ];
        for (int i = 0; i < n; i++) line[i] = sdq[sdq_r++ % SDQ];
        line[n++] = '\r'; line[n++] = '\n';
        if (f_write(tag == 'R' ? &f_rep : &f_log, line, (UINT)n, &bw) != FR_OK || bw != (UINT)n) out_sd_ok = 0;
        if (tag == 'R') wr = 1; else wl = 1;
    }
    if (out_sd_ok && wl && f_sync(&f_log) != FR_OK) out_sd_ok = 0;
    if (out_sd_ok && wr && f_sync(&f_rep) != FR_OK) out_sd_ok = 0;
    flushing = 0;
}
void out_fault_reset(void) { if (flushing) { flushing = 0; out_sd_ok = 0; } }

/* ---- line producers ---- */
static int stamp(char *b, int cap)
{
    uint32_t t = ms_now();
    return snprintf_(b, cap, "[%5u.%03u] ", t / 1000, t % 1000);
}
static void emit(const char *fmt, va_list ap, int con, char tag)
{
    char b[224];
    int k = stamp(b, sizeof b), n;
    n = k + vsnprintf_(b + k, (int)sizeof b - k - 3, fmt, ap);
    if (n > (int)sizeof b - 3) n = (int)sizeof b - 3;
    if (tag) sdq_put(tag, tag == 'R' ? b + k : b, tag == 'R' ? n - k : n);
    b[n++] = '\r'; b[n++] = '\n';
    ring_put(b, (uint32_t)n);
    if (con) cq_put(b + k, (uint32_t)(n - k));
}
void dprintf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); emit(fmt, ap, 1, 0); va_end(ap); }
void rprintf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); emit(fmt, ap, 1, 'R'); va_end(ap); }
int log_verbose;
int log_printf(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); emit(fmt, ap, log_verbose, 'L'); va_end(ap);
    return 0;
}
void log_dump(void)
{
    uint32_t start = (ring_w + RING - ring_n) % RING, n = ring_n;
    while (n) { uint32_t k = RING - start < n ? RING - start : n; if (k > 200) k = 200; cq_put(ring + start, k); start = (start + k) % RING; n -= k; }
}
void con_raw(const char *s, int n) { cq_put(s, (uint32_t)n); }
uint32_t out_queued(void) { return cq_w - cq_r; }
