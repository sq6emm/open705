/* open705 product firmware - the front panel as events (M1.5; PRODUCT_FW_PLAN 1.2 "rtcore/input.c"): the POWER key, the panel keys
 * of the sub-CPU's key bitmap, the four knobs and the touch panel -> EV_KEY / EV_KNOB / EV_TOUCH (docs/API.md 4.2, o705api.h).
 * The hardware parts are diag's, carried over: the encoders and the main dial (main/diag/t_sub.c knobs_*: DIAL-A/B/C on port 8 by GPIO
 * quadrature, the main dial on MTU2 channel 1 in phase counting mode; SM p85), the key bitmap request (FC 0B 0C FE -> report
 * 0x33..0x34; main/diag/t_sub.c sub_keys, thresholds FC 0E), the touch controller (main/probes/panel/touch.c, 25 samples a second as
 * main/diag/ui.c), the POWER key gestures (main/diag/plat.c). Rules:
 *   - the encoders' and the key ladders' pull-ups are on the switched 3R3V (SM p78 / p86): knobs and panel keys are read only while
 *     PWRS is held (the receiver holds it); with PWRS off the ladders read ~0, which the sub-CPU would decode as keys;
 *   - the encoders are sampled every pass, from every bounded wait (bg_poll) and when the application calls api_sample() inside a
 *     long drawing loop, so no quadrature edge is lost; the main dial is a hardware counter;
 *   - knob events are sent at most every 20 ms with the counts gathered meanwhile; a full event ring keeps them for later. */
#include "rt.h"
#include "api.h"
#include "subcpu.h"
#include "touch.h"
#include "tx.h"
#include "rfpath.h"                         /* (20261216v04: cal_touch - the touch table, this radio's from the EEPROM) */
extern int pwrs_refs;                       /* drvglue.c: PWRS references (the receiver holds one) */

#define STBCR3 0xFCFE0420u
#define MTU    0xFCFF0000u
#define MULTI_DIV 4                         /* DIAL-C quadrature counts a detent */
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }

int input_knobs_open, input_dialdiv = 1, input_touch_ok;
extern int panel_off;                       /* console `panel off` (v06 bisect aid) */
uint32_t input_key_reqs, input_ev_keys, input_ev_knobs, input_ev_touch;
static volatile uint8_t enc_prev;
static volatile int enc[3], in_sample;     /* (v13: also from the timer interrupt, input_irq) */
static int dial_last, dial_acc, multi_acc;

/* ---- encoders (main/diag/t_sub.c) */
static void knobs_open(void)
{
    REG16(GPIO_PIBC(8)) = REG16(GPIO_PIBC(8)) | 0x0F03u;
    REG8(STBCR3) = REG8(STBCR3) & (uint8_t)~0x08u; (void)REG8(STBCR3);
    rmw16(GPIO_PFC(10), 0, 0x0003); rmw16(GPIO_PFCE(10), 0x0003, 0); rmw16(GPIO_PFCAE(10), 0x0003, 0); rmw16(GPIO_PMC(10), 0, 0x0003);   /* TCLKA/B */
    REG8(MTU + 0x381) = 0x04;                                   /* TMDR_1: phase counting mode 1 */
    REG8(MTU + 0x280) = REG8(MTU + 0x280) | 0x02u;              /* CST1 */
}
static void knobs_close(void)
{
    REG8(MTU + 0x280) = REG8(MTU + 0x280) & (uint8_t)~0x02u;
    rmw16(GPIO_PMC(10), 0x0003, 0); rmw16(GPIO_PFC(10), 0x0003, 0);
    REG16(GPIO_PIBC(8)) = REG16(GPIO_PIBC(8)) & (uint16_t)~0x0F03u;
}
static unsigned knobs_enc(void) { uint16_t p = REG16(GPIO_PPR(8)); return (p & 3u) | ((p >> 8 & 3u) << 2) | ((p >> 10 & 3u) << 4); }
static int knobs_dial(void) { return (int16_t)REG16(MTU + 0x386); }
void input_sample(void)                     /* every pass, bg_poll, api_sample(): the three encoders' quadrature */
{
    static const int8_t qd[16] = { 0, 1, -1, 0, -1, 0, 0, 1, 1, 0, 0, -1, 0, -1, 1, 0 };
    unsigned e;
    if (!input_knobs_open || in_sample) return;
    in_sample = 1;
    e = knobs_enc();
    if (e != enc_prev) {
        for (int k = 0; k < 3; k++) enc[k] += qd[((enc_prev >> (2 * k) & 3u) << 2) | (e >> (2 * k) & 3u)];
        enc_prev = (uint8_t)e;
    }
    in_sample = 0;
}

/* ---- POWER key: short press (30 ms .. 1.5 s, sent on release) and hold (2 s, sent while held) - main/diag/plat.c's gestures */
static uint32_t pk_since; static uint8_t pk_long_done;
uint16_t input_t_raw[2]; int input_t_xy[2]; uint32_t input_t_ms, input_t_downs;   /* the last touch sample (console `touch`) */
uint16_t input_kh_code[8]; uint8_t input_kh_act[8]; uint32_t input_kh_ms[8], input_kh_n;     /* the last key events (console `touch`) */
static void key_ev(unsigned code, int action)
{
    struct o705_key k = { (uint16_t)code, (uint8_t)action, 0 };
    input_kh_code[input_kh_n & 7u] = (uint16_t)code; input_kh_act[input_kh_n & 7u] = (uint8_t)action; input_kh_ms[input_kh_n & 7u] = ms_now(); input_kh_n++;
    if (rt_event(O705_EV_KEY, &k, sizeof k)) input_ev_keys++;
}
static void power_key(uint32_t t)
{
    if (pwrk_pressed()) {
        if (!pk_since) { pk_since = t ? t : 1; pk_long_done = 0; tx_power_key(); }   /* v04: POWER pressed = any transmission off at once (the RT-core itself, whatever the application does) */
        else if (!pk_long_done && t - pk_since >= 2000) { pk_long_done = 1; key_ev(O705_KEY_POWER, O705_KEY_HOLD); }
    } else {
        if (pk_since && !pk_long_done && t - pk_since >= 30 && t - pk_since < 1500) key_ev(O705_KEY_POWER, O705_KEY_PRESS);
        pk_since = 0;
    }
}

/* ---- panel keys: the sub-CPU's bitmap, 10 requests a second while PWRS is held (a 150 ms press is seen: diag 08A) */
static uint8_t rep[SUB_REPLY];
static int thresholds_sent;
static uint16_t keys_prev, keys_hold_sent; static uint32_t t_kdown[16];
static int sub_keys(unsigned *word)
{
    int r; uint32_t t0;
    static const uint8_t keys_tx[4] = { 0xFC, 0x0B, 0x0D, 0xFE };  /* v14: the same request with the TX bit kept (tx.c, tx_frame_ok) */
    for (int i = 0; i < 6; i++) { int n0 = sub_rx(rep, 3000, 0, 0, 0); if (n0 == 0) break; power_sub_seen(rep, n0); }   /* (20261216: an analog report the power module asked for goes to it) */
    /* v14: FC 0B 0C FE writes the whole command byte 0B, bit 0 (the TX bit) = 0: while transmitting that ended the open sub
     * firmware's hold within 1 ms (sub/subfw/link.c:91-94, diag.c:109 reason 5) - v13 on the radio: OFF ~100 ms after the key */
    if ((r = tx_sub_txbit() ? sub_tx(keys_tx, 4) : sub_request_keys()) != SUB_OK) return r;
    t0 = ms_now();
    while (ms_now() - t0 < 300u) {
        int n = sub_rx(rep, 2000, 0, 0, 0);
        if (n > 0) power_sub_seen(rep, n);                          /* (20261216: the power module's analog report, if this is it) */
        if (n > 0 && sub_last_offset <= SUB_R_KEYS && sub_last_offset + n > SUB_R_KEYS + 1) { *word = rep[SUB_R_KEYS] | (unsigned)rep[SUB_R_KEYS + 1] << 8; return 0; }
        if (n < 0 && n != SUB_E_NOFRAME) return n;
        wdt_feed(); input_sample();
    }
    return SUB_E_NOREQ;
}
static void panel_keys(uint32_t t)
{
    unsigned w = 0;
    if (!thresholds_sent) { if (sub_key_thresholds() != SUB_OK) return; thresholds_sent = 1; }
    input_key_reqs++;
    if (sub_keys(&w)) return;
    for (int b = 0; b < 16; b++) {
        uint16_t m = (uint16_t)(1u << b);
        if ((w & m) && !(keys_prev & m)) { t_kdown[b] = t; keys_hold_sent &= (uint16_t)~m; key_ev(O705_KEY_PANEL + (unsigned)b, O705_KEY_PRESS); }
        else if ((w & m) && !(keys_hold_sent & m) && t - t_kdown[b] >= O705_KEY_HOLD_MS) { keys_hold_sent |= m; key_ev(O705_KEY_PANEL + (unsigned)b, O705_KEY_HOLD); }
        else if (!(w & m) && (keys_prev & m)) key_ev(O705_KEY_PANEL + (unsigned)b, O705_KEY_RELEASE);
    }
    keys_prev = (uint16_t)w;
}

/* ---- knobs -> EV_KNOB */
static int knob_ev(int id, int delta)
{
    struct o705_knob k = { (uint8_t)id, 0, (int16_t)(delta > 32767 ? 32767 : delta < -32767 ? -32767 : delta) };
    if (!rt_event(O705_EV_KNOB, &k, sizeof k)) return 0;
    input_ev_knobs++;
    return 1;
}
static void knobs(void)
{
    int d = knobs_dial(), dd = (int16_t)(d - dial_last), steps, dv = input_dialdiv > 0 ? input_dialdiv : 1;
    dial_last = d;
    dial_acc += dd;
    steps = dial_acc / dv;
    if (steps && knob_ev(O705_KNOB_MAIN, steps)) dial_acc -= steps * dv;
    input_sample();
    { uint32_t i = irq_save(); int a1 = enc[1], a0 = enc[0], a2 = enc[2]; enc[0] = enc[1] = enc[2] = 0; irq_restore(i);   /* (v13: the interrupt adds to enc[]) */
      if (a1 && !knob_ev(O705_KNOB_AF, a1)) { i = irq_save(); enc[1] += a1; irq_restore(i); }      /* DIAL-B: AF/RF/SQL (ring full: next time) */
      if (a0 && !knob_ev(O705_KNOB_PBT, a0)) { i = irq_save(); enc[0] += a0; irq_restore(i); }      /* DIAL-A: TWIN PBT */
      multi_acc += a2; }
    {                                                               /* DIAL-C: MULTI, in detents */
        int a;
        a = multi_acc / MULTI_DIV;
        if (a && knob_ev(O705_KNOB_MULTI, a)) multi_acc -= a * MULTI_DIV;
    }
}

/* ---- touch: 25 samples a second; down (and every sample while down) = down 1, release = down 0 */
static uint8_t t_down; static uint16_t t_x, t_y;
static void touch(void)
{
    struct o705_touch e;
    uint16_t rx, ry; int x, y;
    if (touch_pen()) {
        if (touch_read(&rx, &ry)) return;
        touch_to_screen_cal(cal_touch(), rx, ry, &x, &y);         /* ICOM's conversion; the table read once with cal.c's block */
        input_t_raw[0] = rx; input_t_raw[1] = ry; input_t_xy[0] = x; input_t_xy[1] = y; input_t_ms = ms_now(); if (!t_down) input_t_downs++;
        t_x = (uint16_t)(x < 0 ? 0 : x >= (int)O705_LCD_W ? (int)O705_LCD_W - 1 : x); t_y = (uint16_t)(y < 0 ? 0 : y >= (int)O705_LCD_H ? (int)O705_LCD_H - 1 : y);
        e.x = t_x; e.y = t_y; e.down = 1; e.rsv[0] = e.rsv[1] = e.rsv[2] = 0;
        if (rt_event(O705_EV_TOUCH, &e, sizeof e)) { t_down = 1; input_ev_touch++; }
    } else if (t_down) {
        e.x = t_x; e.y = t_y; e.down = 0; e.rsv[0] = e.rsv[1] = e.rsv[2] = 0;
        if (rt_event(O705_EV_TOUCH, &e, sizeof e)) { t_down = 0; input_ev_touch++; }
    }
}

void input_irq(void) { if (input_knobs_open) input_sample(); }   /* v13 (TX_BUILD=1): the encoders also every millisecond from the timer interrupt (no edge lost in a long pass) */
void accel_sample(void);
static void sample_hook(void) { wdt_feed(); input_sample(); cw_sample(); tx_cw_pump(); tx_ka_hook(); accel_sample(); }   /* v25: + the FD 31 keep-alive; 20261220: + a ready accelerometer sample (rtcore/accel.c; never from the interrupt) */
/* (v07: the UI's long draws also feed the watchdog; v12: the CW keyer and the key words of a CW transmission) */
void input_init(void)
{
    if (hmi_lcd_ok) { touch_open(); input_touch_ok = 1; }          /* (IC41 is on LCD3R3V) */
    api_sample_hook = sample_hook;
}
void input_poll(void)
{
    static uint32_t t_10, t_keys, t_touch, t_knob;
    uint32_t t = ms_now();
    int want = pwrs_refs > 0;
    if (want != input_knobs_open) {                                 /* the encoders follow PWRS (their pull-ups) */
        if (want) { knobs_open(); { uint32_t i = irq_save(); enc_prev = (uint8_t)knobs_enc(); enc[0] = enc[1] = enc[2] = 0; input_knobs_open = 1; irq_restore(i); } dial_last = knobs_dial(); dial_acc = multi_acc = 0; keys_prev = 0; }
        else { input_knobs_open = 0; knobs_close(); }                 /* (v13: flag first - the interrupt samples while it is set) */
    }
    input_sample();
    if (t - t_10 >= 10u) { t_10 = t; power_key(t); }
    if (input_knobs_open && t - t_knob >= 20u) { t_knob = t; knobs(); }
    if (input_touch_ok && !panel_off && t - t_touch >= 40u) { t_touch = t; touch(); }
    if (input_knobs_open && hmi_sub_ok && !sub_link_dead() && !panel_off && t - t_keys >= 100u) { t_keys = t; panel_keys(t); }
}
void input_dialdiv_set(int d) { input_dialdiv = d >= 1 && d <= 8 ? d : 1; }
