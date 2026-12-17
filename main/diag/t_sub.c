/* open705 diagnostic firmware - group sub: the link to the stock sub-CPU firmware in mode 2
 * (identity, backlight ramp, analog values, EXTSPK) and, with PWRS, the front panel (group panel:
 * rail read-back, raw key ladders + key bitmap, encoders, main dial). Allow-listed frames only
 * (main/drivers/subcpu.c); FB A1 / TX bits exist only in t_tx.c. */
#include "diag.h"
#include "subcpu.h"
#include "rails.h"

static uint8_t rep[SUB_REPLY];
static char ident[13];
int sub_ident_ok;                           /* identity of the analysed firmware seen in this session */

/* read reports until one covering [lo, hi] arrived (bounded) */
static int sub_wait_report(int lo, int hi, uint32_t ms)
{
    uint32_t t0 = ms_now();
    while (ms_now() - t0 < ms) {
        int n = sub_rx(rep, 2000, 0, 0, 0);
        if (n > 0 && sub_last_offset <= lo && sub_last_offset + n > hi) return 1;
        if (n < 0 && n != SUB_E_NOFRAME) return n;
        bg_poll();
        if (test_expired()) return 0;
    }
    return 0;
}
static void sub_drain(void) { for (int i = 0; i < 6; i++) if (sub_rx(rep, 3000, 0, 0, 0) == 0) break; }

int t_subid(struct tctx *c)
{
    int r;
    if (!ui_sub_ok) return t_fail(c, "link not up at start-up (SCACK / SCIF3): see log");
    r = sub_read_ident(rep, ident, 300);
    if (r < 0) return t_fail(c, "identity request: %s", sub_err(r));
    if (r == 0) return t_fail(c, "no identity report within 300 ms (SCACK %d SCRXD %d)", sub_ack(), sub_rxd());
    sub_ident_ok = streq(ident, SUB_IDENT_E140);
    if (ident[0] == 'O' && ident[1] == '7' && ident[2] == '0' && ident[3] == '5')      /* an open sub-CPU (diagnostic) firmware */
        return t_pass(c, "open sub-CPU firmware '%s', region matrix %02x %02x %02x; its own tests: run subdiag", ident, rep[0], rep[1], rep[2]);
    if (!sub_ident_ok) return t_fail(c, "identity '%s' is not the analysed firmware (%s)", ident, SUB_IDENT_E140);
    return t_pass(c, "identity %s, region matrix %02x %02x %02x", ident, rep[0], rep[1], rep[2]);
}

int t_subbl(struct tctx *c)
{
    static const uint8_t lv[] = { 0, 20, 40, 60, 80, 100, 60 };
    int r = SUB_OK;
    if (!ui_sub_ok) return t_skip(c, "sub-CPU link is not up");
    for (unsigned i = 0; i < sizeof lv && r == SUB_OK; i++) { r = sub_backlight(lv[i]); wait_ms((boot_flags & BF_QUICK) ? 5 : 250); }
    if (r != SUB_OK) return t_fail(c, "backlight frame: %s", sub_err(r));
    return t_pass(c, "ramp 0-20-40-60-80-100 sent, level left at 60 (visual check)");
}

int t_subana(struct tctx *c)
{
    int r;
    if (!ui_sub_ok) return t_skip(c, "sub-CPU link is not up");
    sub_drain();
    if ((r = sub_request_analog()) != SUB_OK) return t_fail(c, "analog request: %s", sub_err(r));
    if ((r = sub_wait_report(SUB_R_ANALOG, SUB_R_ANALOG + 11, 300)) <= 0) return t_fail(c, "no analog report within 300 ms (%s)", r ? sub_err(r) : "silence");
    return t_pass(c, "ALC %u VDL %u THML %u BTSENC %u VIN %u TEMP %u (10-bit raw)", sub_val(rep, 0x27), sub_val(rep, 0x29), sub_val(rep, 0x2B),
                  sub_val(rep, 0x2D), sub_val(rep, 0x2F), sub_val(rep, 0x31));
}

int t_subspk(struct tctx *c)
{
    int r;
    if (!ui_sub_ok) return t_skip(c, "sub-CPU link is not up");
    sub_drain();
    if ((r = sub_request_keys()) != SUB_OK) return t_fail(c, "status request: %s", sub_err(r));
    if ((r = sub_wait_report(SUB_R_STATUS, SUB_R_STATUS, 300)) <= 0) return t_fail(c, "no status report within 300 ms (%s)", r ? sub_err(r) : "silence");
    return t_pass(c, "status byte %02x: external speaker plug %s", rep[SUB_R_STATUS], (rep[SUB_R_STATUS] & 1) ? "IN" : "out");
}

/* raw ladders; -> 0 ok */
int sub_ladders(unsigned v[4])
{
    static const uint8_t f[4] = { 0xFC, 0x0D, 0x08, 0xFE };
    int r;
    sub_drain();
    if ((r = sub_tx(f, 4)) != SUB_OK) return r;
    if ((r = sub_wait_report(SUB_R_KI, SUB_R_KI + 7, 300)) <= 0) return r ? r : SUB_E_NOREQ;
    for (int i = 0; i < 4; i++) v[i] = sub_val(rep, SUB_R_KI + 2 * i);
    return 0;
}
int sub_keys(unsigned *word)
{
    int r;
    sub_drain();
    if ((r = sub_request_keys()) != SUB_OK) return r;
    if ((r = sub_wait_report(SUB_R_KEYS, SUB_R_KEYS + 1, 300)) <= 0) return r ? r : SUB_E_NOREQ;
    *word = rep[SUB_R_KEYS] | (unsigned)rep[SUB_R_KEYS + 1] << 8;
    return 0;
}

/* Rail switches one at a time with read-back. Latch read-back for every switch this image owns; for
 * PWRS additionally two measured effects of the switched 3R3V (IC41), independent of each other:
 *  a  FPGA nSTATUS (P2_3; R581 10k to 3R3V, SM p83): low with PWRS off (no supply behind the pull-up),
 *     and high within the FPGA's power-on time once nCONFIG (P2_2) is released with PWRS on. This is
 *     the first step of the stock configuration routine FUN_2011d1d4 and of main/probes/dsp_common
 *     df_fpga_arm() (nCONFIG high, wait nSTATUS high; nCONFIG low, wait nSTATUS low); no clock is sent,
 *     so the FPGA stays unconfigured with its I/O released and is back in reset 1..500 ms later.
 *  b  the key ladders: their pull-ups R901..R904 are on the switched 3R3V (SM p78/p86), so the four
 *     raw values (sub-CPU ADC, H3R3V) go from ~0 to ~1023 when PWRS rises.
 * Verdict (hardware terms):
 *   FAIL  the P7_15 latch does not follow; a ladder below 900 with PWRS on (no pull-up voltage, or a
 *         key is held); nSTATUS still high 1 s after PWRS went off; no effect of PWRS at all (ladders unchanged or not
 *         readable AND nSTATUS never high)
 *   PASS  a and b both seen ("ladders 0 -> 1023, nSTATUS 0->1"); or b alone (then "nSTATUS stays 0":
 *         the FPGA is the business of group dsp); or a alone with the ladders not readable (sub link);
 *         or a seen while the ladders are at ~1023 with PWRS off as well: the rail is proven by a, and
 *         the text says that the ladders did not drop. That last case is what the QEMU machine gives
 *         (its sub-CPU ADC inputs are constants, rz_a1h.c adc_def[]: KI0..KI3 = 4095, not gated by
 *         PWRS); on a radio it means the ladder pull-ups are not on the switched rail after all, or
 *         something back-feeds them - worth a look, not a broken rail. */
#define P2_NCONFIG 0x0004u
#define P2_NSTATUS 0x0008u
static int nstatus(void) { return (REG16(GPIO_PPR(2)) & P2_NSTATUS) != 0; }
static int nstatus_wait(int level, uint32_t ms)             /* 1 = level seen; bounded, polls (watchdog guard) */
{
    uint32_t t0 = ms_now();
    while (nstatus() != level) {
        if (ms_now() - t0 >= ms || wait_ms(1)) return 0;
    }
    return 1;
}
int t_rails(struct tctx *c)
{
    unsigned off[4] = { 0, 0, 0, 0 }, on[4] = { 0, 0, 0, 0 }, omax = 0, omin;
    int have = 0, r, up = 0, sd, lcd, lon, st_off = -1, st_on = -1, st_back = -1, st_end = -1, st_in;
    uint32_t t_low = (boot_flags & BF_QUICK) ? 50 : 1000;       /* time the rail gets to decay after an earlier PWRS test */
    uint16_t pibc2;
    if (pwrs_refs) return t_skip(c, "PWRS is already held by the runner");
    up = (REG16(GPIO_P(7)) & 0x2000u) && !(REG16(GPIO_PM(7)) & 0x2000u);
    sd = (REG16(GPIO_P(11)) & 0x0008u) && !(REG16(GPIO_PM(11)) & 0x0008u);
    lcd = (REG16(GPIO_P(8)) & 0x8000u) && !(REG16(GPIO_PM(8)) & 0x8000u);
    lon = (REG16(GPIO_P(6)) & 0x0080u) && !(REG16(GPIO_PM(6)) & 0x0080u);
    /* nSTATUS: a plain input (its reset state; never driven by this image) with its input buffer on for this test */
    pibc2 = REG16(GPIO_PIBC(2));
    st_in = (REG16(GPIO_PM(2)) & P2_NSTATUS) && !(REG16(GPIO_PMC(2)) & P2_NSTATUS);
    if (st_in) { REG16(GPIO_PIBC(2)) = pibc2 | P2_NSTATUS; delay_us(5); st_off = !nstatus_wait(0, t_low); }
    if (ui_sub_ok && sub_ladders(off) == 0) have = 1;
    if (!rails_get()) { REG16(GPIO_PIBC(2)) = pibc2; return t_fail(c, "PWRS refused by the interlock (SCTXS does not read low)"); }
    r = rails_pwrs_is_on();
    wait_ms(40);
    if (have && sub_ladders(on) != 0) have = 0;
    /* a: only from the idle state (nCONFIG driven low), and only if the latch is on */
    if (r && st_in && !(REG16(GPIO_PM(2)) & P2_NCONFIG) && !(REG16(GPIO_PMC(2)) & P2_NCONFIG) && !(REG16(GPIO_P(2)) & P2_NCONFIG)) {
        REG32(GPIO_PSR(2)) = ((uint32_t)P2_NCONFIG << 16) | P2_NCONFIG;
        st_on = nstatus_wait(1, 500);                           /* stock waits up to 3 s here; the FPGA's power-on time is below 0.2 s */
        REG32(GPIO_PSR(2)) = (uint32_t)P2_NCONFIG << 16;        /* back to reset, whatever was seen */
        st_back = nstatus_wait(0, 50) ? 0 : 1;
    }
    rails_put();
    if (st_in) { st_end = !nstatus_wait(0, t_low); REG16(GPIO_PIBC(2)) = pibc2; }
    log_printf("rails: nSTATUS off %d, on %d, nCONFIG low again %d, PWRS off again %d (-1 = not read); ladders off %u %u %u %u on %u %u %u %u%s",
               st_off, st_on, st_back, st_end, off[0], off[1], off[2], off[3], on[0], on[1], on[2], on[3], have ? "" : " (not read)");
    if (!r) return t_fail(c, "P7_15 latch does not read back high");
    if (rails_pwrs_is_on()) return t_fail(c, "PWRS still on after release");
    if (st_off == 1 || st_end == 1) return t_fail(c, "FPGA nSTATUS (P2_3) stays high with PWRS off (before %d, after %d): 3R3V not switched?", st_off, st_end);
    if (!have) {
        if (st_on == 1) return t_pass(c, "UPWS %d SDPWS %d LCD_PWS %d LCD_ON %d; PWRS: nSTATUS 0->1 (no ladder read-back: sub link)", up, sd, lcd, lon);
        if (st_on == 0) return t_fail(c, "PWRS on: FPGA nSTATUS stays low, no ladder read-back (sub link): no sign of 3R3V");
        return t_pass(c, "UPWS %d SDPWS %d LCD_PWS %d LCD_ON %d; PWRS latch on/off ok (no ladder read-back: sub link)", up, sd, lcd, lon);
    }
    omin = on[0];
    for (int i = 0; i < 4; i++) { if (off[i] > omax) omax = off[i]; if (on[i] < omin) omin = on[i]; }
    if (omin < 900)
        return t_fail(c, "PWRS on: ladders %u %u %u %u, expected ~1023 (or a key is held); nSTATUS %d", on[0], on[1], on[2], on[3], st_on);
    if (omax <= 100)
        return t_pass(c, "UPWS %d SDPWS %d LCD_PWS %d LCD_ON %d; PWRS: 3R3V ladders %u -> %u, nSTATUS %s", up, sd, lcd, lon, off[0], on[0],
                      st_on == 1 ? "0->1" : st_on == 0 ? "stays 0" : "not read");
    if (st_on == 1)                                             /* rail proven by the FPGA; the ladders did not drop: say so */
        return t_pass(c, "UPWS %d SDPWS %d LCD_PWS %d LCD_ON %d; PWRS: nSTATUS 0->1; ladders %u with PWRS off too (not ~0)", up, sd, lcd, lon, omax);
    return t_fail(c, "PWRS on/off: no effect seen: ladders %u -> %u (expected ~0 -> ~1023), nSTATUS %d", omax, omin, st_on);
}

int t_keys(struct tctx *c)
{
    unsigned v[4], w = 0; int r;
    if (!ui_sub_ok) return t_skip(c, "sub-CPU link is not up");
    if ((r = sub_key_thresholds()) != SUB_OK) return t_fail(c, "threshold frame: %s", sub_err(r));
    if ((r = sub_ladders(v)) != 0) return t_fail(c, "raw ladder request: %s", sub_err(r));
    if ((r = sub_keys(&w)) != 0) return t_fail(c, "key bitmap request: %s", sub_err(r));
    if (v[0] < 900 && v[1] < 900 && v[2] < 900 && v[3] < 900 && !w) return t_fail(c, "ladders %u %u %u %u with PWRS on: no pull-up voltage", v[0], v[1], v[2], v[3]);
    if (w) {
        int k = 0; while (!(w >> k & 1)) k++;
        return t_pass(c, "ladders %u %u %u %u, key bitmap %04x: %s held", v[0], v[1], v[2], v[3], w, sub_key_names[k]);
    }
    return t_pass(c, "ladders %u %u %u %u (idle ~1023), key bitmap 0000 (press keys: watch keys)", v[0], v[1], v[2], v[3]);
}

/* three small encoders on port 8 (GPIO, quadrature) + main dial on MTU2 channel 1 phase counting (stock FUN_2008cd54) */
#define STBCR3 0xFCFE0420u
#define MTU    0xFCFF0000u
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
void knobs_open(void)
{
    REG16(GPIO_PIBC(8)) = REG16(GPIO_PIBC(8)) | 0x0F03u;
    REG8(STBCR3) = REG8(STBCR3) & (uint8_t)~0x08u; (void)REG8(STBCR3);
    rmw16(GPIO_PFC(10), 0, 0x0003); rmw16(GPIO_PFCE(10), 0x0003, 0); rmw16(GPIO_PFCAE(10), 0x0003, 0); rmw16(GPIO_PMC(10), 0, 0x0003);   /* function 2 = TCLKA/B */
    REG8(MTU + 0x381) = 0x04;                                   /* TMDR_1: phase counting mode 1 */
    REG8(MTU + 0x280) = REG8(MTU + 0x280) | 0x02u;              /* CST1 */
}
void knobs_close(void)
{
    REG8(MTU + 0x280) = REG8(MTU + 0x280) & (uint8_t)~0x02u;
    rmw16(GPIO_PMC(10), 0x0003, 0); rmw16(GPIO_PFC(10), 0x0003, 0);
    REG16(GPIO_PIBC(8)) = REG16(GPIO_PIBC(8)) & (uint16_t)~0x0F03u;
}
unsigned knobs_enc(void)                                        /* bits 1:0 DIAL-A (PBT), 3:2 DIAL-B (AF/RF), 5:4 DIAL-C (MULTI) */
{
    uint16_t p = REG16(GPIO_PPR(8));
    return (p & 3u) | ((p >> 8 & 3u) << 2) | ((p >> 10 & 3u) << 4);
}
int knobs_dial(void) { return (int16_t)REG16(MTU + 0x386); }
int t_knobs(struct tctx *c)
{
    unsigned e0, e1; int d0, d1;
    knobs_open();
    e0 = knobs_enc(); d0 = knobs_dial();
    wait_ms(30);
    e1 = knobs_enc(); d1 = knobs_dial();
    knobs_close();
    /* The idle pattern is the device's: a mechanical encoder rests with its contacts open (line high through
     * the pull-up) or closed, depending on the detent it stopped in, so any mix of 0 and 1 is a pass and the
     * levels are only shown. (The QEMU machine shows 00 01 00: gpio.c reset defaults, no encoder pull-ups
     * modelled.) All six low at once is the picture of missing pull-up voltage: that alone fails. */
    if (e0 == 0 && e1 == 0) return t_fail(c, "all six encoder lines read low with PWRS on (pull-ups / 3R3V?)");
    return t_pass(c, "encoders A/B/C lines %u%u %u%u %u%u, main dial count %d%s (turn them: watch knobs)", e1 & 1, e1 >> 1 & 1, e1 >> 2 & 1, e1 >> 3 & 1,
                  e1 >> 4 & 1, e1 >> 5 & 1, d1, (e0 != e1 || d0 != d1) ? ", moving" : "");
}
