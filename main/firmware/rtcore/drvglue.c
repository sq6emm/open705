/* open705 product firmware - the image side of the shared drivers in ../drivers (rtcore/drvenv/diag.h): results with a message,
 * PWRS references, the lock detector, the hooks main/drivers/dspfpga.c asks its image for. */
#include "rt.h"
#include "rails.h"
#include "drvenv/diag.h"
#include "drvenv/m_power.h"

static int t_msg(struct tctx *c, int st, const char *fmt, va_list ap)
{
    vsnprintf_(c->msg, (int)sizeof c->msg, fmt, ap);
    log_printf("rx: %s", c->msg);
    return st;
}
int t_pass(struct tctx *c, const char *fmt, ...) { va_list ap; int r; va_start(ap, fmt); r = t_msg(c, T_PASS, fmt, ap); va_end(ap); return r; }
int t_fail(struct tctx *c, const char *fmt, ...) { va_list ap; int r; va_start(ap, fmt); r = t_msg(c, T_FAIL, fmt, ap); va_end(ap); return r; }
int t_skip(struct tctx *c, const char *fmt, ...) { va_list ap; int r; va_start(ap, fmt); r = t_msg(c, T_SKIP, fmt, ap); va_end(ap); return r; }
int t_warn(struct tctx *c, const char *fmt, ...) { va_list ap; int r; va_start(ap, fmt); r = t_msg(c, T_WARN, fmt, ap); va_end(ap); return r; }
int test_expired(void) { return 0; }
void dprintf(const char *fmt, ...)
{
    char b[180]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, (int)sizeof b, fmt, ap); va_end(ap);
    log_printf("%s", b);
}
int wait_ms(uint32_t ms) { delay_ms(ms); return 0; }

/* PWRS: counted references (the receive path and the receiver hold one each). The watchdog runs for the whole RUN state in
 * the product, so PWRS never rises without it (rails_pwrs_on() checks it as well). */
int pwrs_refs;
int rails_get(void)
{
    if (pwrs_refs == 0) {
        if (!rails_pwrs_on()) return 0;
        pwrs_refs = 1;
        log_printf("rails: PWRS on (stock idle pin set)");
        delay_ms(60);                           /* regulators settle (as diag) */
        { extern void ref_rails_on(void); ref_rails_on(); }   /* 20261220v77: REFV trim as stock (ref.c; released by rails_pwrs_off) */
        return 1;
    }
    pwrs_refs++;
    return 1;
}
void rails_put(void)
{
    if (pwrs_refs <= 0) return;
    if (--pwrs_refs == 0) { rails_pwrs_off(); log_printf("rails: PWRS off, pins released"); }
}

int pll_locked(void)
{
    uint16_t old = REG16(GPIO_PIBC(0)); int v;
    REG16(GPIO_PIBC(0)) = old | 0x0010u;        /* input buffer on for the read (PPR shows the pin only then) */
    v = (REG16(GPIO_PPR(0)) >> 4) & 1;
    REG16(GPIO_PIBC(0)) = old;
    return v;
}

/* power_charger_write_allowed() (the gate main/drivers/i2c.c i2c_write() asks for every charger write) is the charge manager's: rtcore/power.c
 * (20261216; until then a stub here that refused everything) */

/* hooks of main/drivers/dspfpga.c (diag: m_boot.c). The product never keeps a failed program running (`dsp load ... keep` is the
 * service image's) and has no transmit pair. */
void m_boot_keep_end(const char *why) { log_printf("rx: kept program ended: %s", why); }
int mb_tx_pair(char *what, int cap) { if (what && cap > 0) what[0] = 0; return 0; }
