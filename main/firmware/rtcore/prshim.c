/* open705 product firmware - the probe runtime interface (main/probes/common/probe.h) for the shared hardware sources
 * compiled in unchanged: main/probes/common/lcd.c and main/drivers/subcpu.c. Same role as main/diag/prshim.c; here there is no
 * console, no test time limit and the watchdog always runs (fed by every wait). */
#include "probe.h"
#include <string.h>
int  log_printf(const char *fmt, ...);
int  vsnprintf_(char *b, int cap, const char *fmt, va_list ap);
uint32_t ms_now(void), ccnt_read(void);
void delay_us(uint32_t us);
void wdt_feed(void);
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
int      pr_poll(void) { wdt_feed(); return PR_RUN; }
int      pr_quit(void) { return PR_RUN; }
int      pr_getc(void) { return -1; }
uint32_t pr_ms(void) { return ms_now(); }
uint32_t pr_cycles(void) { return ccnt_read(); }
void     pr_delay_us(uint32_t us) { delay_us(us); }
int      pr_delay_ms(uint32_t ms)
{
    uint32_t t0 = ms_now();
    do { wdt_feed(); delay_us(200); } while (ms_now() - t0 < ms);
    return PR_RUN;
}
void     pr_wdt_feed(void) { wdt_feed(); }
int      pr_wdt_enabled(void) { return 1; }
void     pr_rails(int on) { (void)on; }              /* M0 never raises PWRS */
uint32_t pr_limit_s(void) { return 600; }
void     pr_wdt_off(void) { }
int      pr_power_key(void) { return pwrk_pressed(); }
int      pr_confirm(const char *word, uint32_t seconds) { (void)word; (void)seconds; return 0; }
void     pr_seconds_left(uint32_t s) { (void)s; }
const char *pr_quit_name(int q) { return q ? "quit" : "done"; }
void    *pr_memset(void *d, int c, size_t n) { return memset(d, c, n); }
void    *pr_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
