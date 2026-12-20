/* open705 product firmware - the reference trim (20261220v78): REFV = P8_14 PWM1G -> VCONT of the 64.512 MHz TCXO X411, set up as the
 * stock firmware does (main/drivers/refosc.c, RE of FUN_2011b394) whenever PWRS rises (drvglue.c rails_get; REF3R3V is a PWRS rail),
 * released before PWRS drops (rails.c).
 *
 * The duty, in this order:
 *   1. a RAM-only bench value from the console (`ref duty <n>`, `ref ppm <x>`, `ref off` = REFV left at its reset state), until
 *      `ref stock` or the next start of the firmware;
 *   2. else this radio's REF OSC word, calibration block +0x118 (EEPROM 0x3FE18, READ ONLY: cal.c; ICOM's ROM default 255 when the
 *      block is not readable / not plausible or the word is not below 512) plus the user trim `reftrim` (block S, our own key,
 *      default 0, -100..100 steps). Stock's equivalent of the trim is its "REF Adjust" menu value, which a full reset sets to
 *      +0x118; the calibration block itself is never written by anything of ours.
 * No automatic steering (stock has none: no temperature or GPS correction). */
#include "rt.h"
#include "rfpath.h"
#include "rails.h"
#include "refosc.h"

#define TRIM_MAX 100
#define UNDRIVEN_EQ 164                 /* the duty whose VCONT equals an undriven REFV: 3.3 V x 47k / 147k = 1.055 V = 0.380 V + 4.12 mV x 164
                                         * (VCONT = 0.640 x REFV + 0.380 V from R411 / R412 / R413, SM p.82; REFV = 3.3 V x duty / 512) */
static int trim;                        /* reftrim (block S) */
static int bench = -1;                  /* -1 none, -2 = REFV off, else the duty */
uint32_t ref_rails_ons;                 /* (tests) */

static int parse_int(const char *s, int *v)
{
    int neg = 0, n = 0, k = 0;
    while (*s == ' ') s++;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    for (; *s >= '0' && *s <= '9' && k < 6; s++, k++) n = n * 10 + (*s - '0');
    while (*s == ' ') s++;
    if (!k || *s) return -1;
    *v = neg ? -n : n;
    return 0;
}
static int parse_x100(const char *s, int *v)    /* "-1.25" -> -125; at most two decimals */
{
    int neg = 0, n = 0, k = 0, d = 0;
    while (*s == ' ') s++;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    for (; *s >= '0' && *s <= '9' && k < 4; s++, k++) n = n * 10 + (*s - '0');
    n *= 100;
    if (*s == '.') { s++; if (*s >= '0' && *s <= '9') { n += (*s++ - '0') * 10; d++; } if (*s >= '0' && *s <= '9') { n += *s++ - '0'; d++; } }
    while (*s == ' ') s++;
    if ((!k && !d) || *s) return -1;
    *v = neg ? -n : n;
    return 0;
}

void ref_cfg_load(void)
{
    struct o705_setting s; int v;
    memset(&s, 0, sizeof s); memcpy(s.kv, "reftrim", 7);
    trim = 0;
    if (eepcfg_get(&s) == O705_OK && s.kv[7] == '=' && parse_int(s.kv + 8, &v) == 0 && v >= -TRIM_MAX && v <= TRIM_MAX) trim = v;
    if (trim) log_printf("ref: user trim reftrim=%d steps", trim);
}

static int base_duty(int *from_cal, unsigned *word)       /* calibration (or ROM default) + trim, clamped */
{
    const uint8_t *c = cal_get();                         /* this radio's block when plausible, else ICOM's ROM default block */
    int ok = 0, d = cal_from_eeprom() ? refosc_cal_duty(c, &ok) : (int)REFOSC_ROM_DUTY;
    if (from_cal) *from_cal = ok;
    if (word) *word = (unsigned)c[REFOSC_CAL_OFF] | (unsigned)c[REFOSC_CAL_OFF + 1] << 8;
    d += trim;
    return d < 0 ? 0 : d > (int)REFOSC_STEPS - 1 ? (int)REFOSC_STEPS - 1 : d;
}

static void apply(int quiet)
{
    int fc = 0; unsigned w = 0; int d;
    if (bench == -2) { refosc_release(); if (!quiet) log_printf("ref: REFV off (bench: reset state, the TCXO free running)"); return; }
    d = bench >= 0 ? bench : base_duty(&fc, &w);
    refosc_apply((unsigned)d);
    if (quiet) return;
    if (bench >= 0) log_printf("ref: REFV duty %d/512 (bench value, RAM only)", d);
    else if (fc) log_printf("ref: REFV duty %d/512 (cal +0x118 = 0x%04x, this radio's calibration block; user trim %s%d) - PWM1G as stock", d, w, trim < 0 ? "-" : "+", trim < 0 ? -trim : trim);
    else log_printf("ref: REFV duty %d/512 (ICOM's ROM default 255, the calibration block %s; user trim %s%d) - PWM1G as stock", d,
                    cal_from_eeprom() ? "word not valid" : "not used", trim < 0 ? "-" : "+", trim < 0 ? -trim : trim);
}

void ref_rails_on(void) { ref_rails_ons++; apply(0); }   /* drvglue.c rails_get, PWRS just raised */

static int ppb_text(char *o, int cap, int ppb) { return snprintf_(o, cap, "%s%d.%02d", ppb < 0 ? "-" : "+", (ppb < 0 ? -ppb : ppb) / 1000, ((ppb < 0 ? -ppb : ppb) % 1000) / 10); }

int ref_console(const char *a, char *o, int cap)
{
    int v, n = 0, fc = 0; unsigned w = 0; char t1[16], t2[16];
    int pwrs = rails_pwrs_is_on();
    while (*a == ' ') a++;
    if (!strncmp(a, "duty", 4) && (a[4] == ' ' || !a[4])) {
        if (parse_int(a + 4, &v) || v < 0 || v > (int)REFOSC_STEPS - 1) return snprintf_(o, cap, "refosc: usage: ref duty 0..511");
        bench = v;
    } else if (!strncmp(a, "ppm", 3) && (a[3] == ' ' || !a[3])) {
        int b = base_duty(0, 0), steps;
        if (parse_x100(a + 3, &v) || v < -2000 || v > 2000) return snprintf_(o, cap, "refosc: usage: ref ppm -20.00..20.00 (relative to the calibrated duty)");
        steps = v * 100 / REFOSC_PPB_STEP; steps = (steps + (steps < 0 ? -5 : 5)) / 10;         /* ppm x100 -> tenths of a step -> steps, rounded */
        v = b + steps; bench = v < 0 ? 0 : v > (int)REFOSC_STEPS - 1 ? (int)REFOSC_STEPS - 1 : v;
    } else if (!strcmp(a, "off")) bench = -2;
    else if (!strcmp(a, "stock")) bench = -1;
    else if (!strncmp(a, "trim", 4) && (a[4] == ' ' || !a[4])) {
        char kv[24]; int d = 0, r;
        if (parse_int(a + 4, &v) || v < -TRIM_MAX || v > TRIM_MAX) return snprintf_(o, cap, "refosc: usage: ref trim -100..100 (steps, stored as reftrim in block S)");
        snprintf_(kv, sizeof kv, "reftrim=%d", v);
        r = eepcfg_put(kv, &d);
        trim = v; bench = -1;
        n += snprintf_(o + n, cap - n, "refosc: reftrim=%d %s\n", v, r == O705_OK ? (d ? "(RAM only: this build does not write the EEPROM)" : "stored (block S)") : "kept in RAM (store busy)");
    } else if (*a) return snprintf_(o, cap, "refosc: usage: ref [duty 0..511 | ppm <x> | off | stock | trim <n>]");
    if (*a && pwrs) apply(0);
    v = base_duty(&fc, &w);
    ppb_text(t1, sizeof t1, (v - UNDRIVEN_EQ) * REFOSC_PPB_STEP);
    ppb_text(t2, sizeof t2, ((int)refosc_duty() - v) * REFOSC_PPB_STEP);
    n += snprintf_(o + n, cap - n, "refosc: REFV (P8_14 PWM1G -> TCXO VCONT) %s, duty %u/512%s; source %s\n",
                   refosc_on() ? "DRIVEN" : pwrs ? "off (bench `ref off`)" : "off (PWRS off: set up when the receiver starts)", refosc_duty(),
                   refosc_on() ? "" : " (last)", bench == -2 ? "bench: off" : bench >= 0 ? "bench (RAM only, `ref stock` = back)" : fc ? "calibration" : "ROM default");
    n += snprintf_(o + n, cap - n, "refosc: calibration block %s, REF OSC +0x118 = 0x%04x%s; ROM default 255; user trim reftrim=%s%d -> stock duty %d\n",
                   cal_from_eeprom() ? "this radio's (EEPROM 0x3FD00, read only)" : "not used (stock defaults)", w, fc ? "" : " (not used)", trim < 0 ? "-" : "+", trim < 0 ? -trim : trim, v);
    n += snprintf_(o + n, cap - n, "refosc: estimate %d ppb/step: stock duty vs undriven REFV %s ppm, programmed vs stock duty %s ppm\n",
                   REFOSC_PPB_STEP, t1, t2);
    n += snprintf_(o + n, cap - n, "refosc: GPS check: not available (no 1PPS line from the GPS receiver to a CPU pin is known, main/diag/M_GPS.md)");
    return n;
}
