/* open705 diagnostic firmware - the probe runtime interface (main/probes/common/probe.h) on top of this
 * image, so that the verified probe sources (lcd.c, rails.c, touch.c, DSP/FPGA/audio headers)
 * compile unchanged. Differences to main/probes/common/probe.c: no service image underneath; the
 * watchdog runs only while PWRS is on (started in pr_rails(1), i.e. before rails.c raises PWRS). */
#include "probe.h"
void dprintf(const char *fmt, ...);
int  log_printf(const char *fmt, ...);
int  vsnprintf_(char *b, int cap, const char *fmt, va_list ap);
void bg_poll(void);
uint32_t ms_now(void), ccnt_read(void);
void delay_us(uint32_t us);
int  test_expired(void);
void wdt_guard(int on);
int  wdt_guard_on(void);
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
int  pwrk_pressed(void);

int pr_vsnprintf(char *b, int cap, const char *fmt, va_list ap) { return vsnprintf_(b, cap, fmt, ap); }
int pr_snprintf(char *b, int cap, const char *fmt, ...)
{
    va_list ap; int n;
    va_start(ap, fmt); n = vsnprintf_(b, cap, fmt, ap); va_end(ap);
    return n;
}
void pr_printf(const char *fmt, ...)
{
    char b[164]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, 160, fmt, ap); va_end(ap);
    log_printf("%s", b);
}
void pr_sdlog(const char *fmt, ...)
{
    char b[164]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, 160, fmt, ap); va_end(ap);
    log_printf("%s", b);
}
int      pr_poll(void) { bg_poll(); return test_expired() ? PR_QUIT_TIME : PR_RUN; }
int      pr_quit(void) { return test_expired() ? PR_QUIT_TIME : PR_RUN; }
int      pr_getc(void) { return -1; }
uint32_t pr_ms(void) { return ms_now(); }
uint32_t pr_cycles(void) { return ccnt_read(); }
void     pr_delay_us(uint32_t us) { delay_us(us); }
int      pr_delay_ms(uint32_t ms)
{
    uint32_t t0 = ms_now();
    do { bg_poll(); delay_us(200); } while (ms_now() - t0 < ms);
    return pr_quit();
}
void     pr_wdt_feed(void) { if (wdt_guard_on()) REG16(0xFCFE0002u) = 0x5A00; }
int      pr_wdt_enabled(void) { return 1; }             /* the guard is started by pr_rails(1) */
void     pr_rails(int on) { wdt_guard(on); }
uint32_t pr_limit_s(void) { return 600; }
void     pr_wdt_off(void) { }
int      pr_power_key(void) { return pwrk_pressed(); }
int      pr_confirm(const char *word, uint32_t seconds) { (void)word; (void)seconds; return 0; }
void     pr_seconds_left(uint32_t s) { (void)s; }
const char *pr_quit_name(int q) { return q ? "time limit / abort" : "done"; }
void    *pr_memset(void *d, int c, size_t n) { return memset(d, c, n); }
void    *pr_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
