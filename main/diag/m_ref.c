/* open705 diagnostic firmware - the reference trim REFV (20261220v78), as the product firmware and the stock firmware set it: P8_14 =
 * PWM1G -> VCONT of the 64.512 MHz TCXO X411 (main/drivers/refosc.c, RE of the stock FUN_2011b394), set up whenever PWRS rises
 * (fw.c rails_get; REF3R3V is a PWRS rail) with this radio's REF OSC word (calibration block +0x118, READ ONLY via mtx_cal_get();
 * ICOM's ROM default 255 when the block is not plausible), released before PWRS drops (rails.c). Until 20261220 the diagnostic left
 * REFV at its reset state (TCXO free running, on the owner's radio about -4.2 ppm): measurements are comparable with the product now.
 * No test needs the reset state; `ref off` gives it back for a measurement (RAM, until `ref stock`).
 *   ref                 state, duty, source
 *   ref duty <0..511>   bench value (RAM only)
 *   ref off | stock     REFV released (reset state) / the calibrated duty again */
#include "diag.h"
#include "rails.h"
#include "refosc.h"
#include "m_tx.h"

static int bench = -1;                  /* -1 none, -2 off, else the duty */

static int cal_duty(int *from_cal, unsigned *word)
{
    const uint8_t *c = mtx_cal_get();
    int ok = 0, d = c != mtx_cal_default ? refosc_cal_duty(c, &ok) : (int)REFOSC_ROM_DUTY;
    if (from_cal) *from_cal = ok;
    if (word) *word = (unsigned)c[REFOSC_CAL_OFF] | (unsigned)c[REFOSC_CAL_OFF + 1] << 8;
    return d;
}

static void apply(void)
{
    int fc = 0; unsigned w = 0, d;
    if (bench == -2) { refosc_release(); log_printf("ref: REFV off (bench: reset state)"); return; }
    d = bench >= 0 ? (unsigned)bench : (unsigned)cal_duty(&fc, &w);
    refosc_apply(d);
    if (bench >= 0) log_printf("ref: REFV duty %u/512 (bench value, RAM only)", d);
    else log_printf("ref: REFV duty %u/512 (%s) - PWM1G as stock", d, fc ? "cal +0x118, this radio's calibration block" : "ICOM's ROM default 255");
}

void diag_ref_rails_on(void) { apply(); }       /* fw.c rails_get, PWRS just raised */

static int dec(const char *s, int *v) { int n = 0, k = 0; for (; *s >= '0' && *s <= '9' && k < 4; s++, k++) n = n * 10 + (*s - '0'); if (!k || *s) return -1; *v = n; return 0; }

void m_ref_cmd(char *arg)
{
    int v, fc = 0; unsigned w = 0;
    if (!strncmp(arg, "duty ", 5)) {
        if (dec(arg + 5, &v) || v > (int)REFOSC_STEPS - 1) { dprintf("ref: usage: ref duty 0..511"); return; }
        bench = v;
    } else if (streq(arg, "off")) bench = -2;
    else if (streq(arg, "stock")) bench = -1;
    else if (*arg) { dprintf("ref: usage: ref [duty 0..511 | off | stock]   (the TCXO trim REFV, RAM only)"); return; }
    if (*arg && rails_pwrs_is_on()) apply();
    v = cal_duty(&fc, &w);
    dprintf("ref: REFV (P8_14 PWM1G -> TCXO VCONT) %s, duty %u/512; source %s", refosc_on() ? "DRIVEN" : rails_pwrs_is_on() ? "off (bench `ref off`)" : "off (PWRS off: set up when PWRS rises)",
            refosc_duty(), bench == -2 ? "bench: off" : bench >= 0 ? "bench (RAM only)" : fc ? "calibration" : "ROM default");
    dprintf("ref: REF OSC +0x118 = 0x%04x (%s) -> stock duty %d; set-ups %u", w, fc ? "this radio's calibration block, read only" : "not used: ROM default 255", v, refosc_applies());
}
