/* open705 diagnostic firmware 0.8I - module RADIO, operator UI: inputs, gestures, the physical keys, menu items, meter physics,
 * panorama frames, and the draw loop of the screens. What is on a screen and what a touch does come from the layout files
 * (m_ui_lay.c, main/diag/ui/NAME.LAY, docs/UI_LAYOUT_FORMAT.md); the widgets are drawn by m_radio_view.c.
 *
 * Touch: a widget acts on release (short) or after LONG_MS still down (long = its hold action, else its tap action); a list row:
 * left third = -, else +; the frequency digits: that digit becomes the step; the scope widget takes strokes (tap = tune, double tap
 * = zoom in, hold still then drag up / down = zoom; single touch: docs/TOUCH_MULTITOUCH.md).
 * Physical keys (docs/UI_PHYSICAL_KEYS.md, SM p22 / p77 / p78): bound by the firmware to their PRINTED functions, never by a layout.
 * A printed function that is not implemented says "<FUNC> not available yet"; the transmit ones (VOX / BK-IN, dTX, PTT) say
 * "TX disabled". Main dial = tune by the step; AF/RF/SQL = the knob function (push: AF -> RF -> SQL); TWIN PBT = shift / width
 * (push: shift <-> width, held: PBT clear); MULTI turns / pushes select and apply in the BAND / MENU lists, elsewhere the MULTI menu
 * is not available yet. RECEIVE ONLY: no transmit path is reachable from here. */
#include "diag.h"
#include "lcd.h"
#include "subcpu.h"
#include "m_radio.h"
#include "m_radio_int.h"
#include "m_boot.h"                         /* mb_dsp_src / mb_dsp_crc_now: which IF-DSP program sends the frames */
#include "m_meter.h"                        /* the mechanical needle model of every meter */
#include "m_power.h"                        /* pw.vin_mv: the supply for the Vd meter */
#include "m_ui.h"
#include "m_gfx.h"                          /* the back buffer: draw, then show */
static int clip_bins(void);

int  sub_keys(unsigned *word);              /* t_sub.c: the key bitmap of the sub-CPU (as page INPUTS) */
void knobs_open(void); void knobs_close(void); unsigned knobs_enc(void); int knobs_dial(void);

#define NROW 9                              /* text rows 0..8 (rad_text: the page's content as text, read by the emulation tests) */
#define MULTI_DIV  4                        /* DIAL-C quadrature counts per detent (one full cycle) */
#define KFN_IDLE_MS 10000u                  /* the knob function goes back to AF after this idle time */
#define LONG_MS 600u                        /* touch / key held this long = the second function */

char rad_text[NROW][LCD_COLS + 1];          /* rows: 0 status, 1 frequency, 2 scope header, 3 keys, 5 info line, 6 meter scale, 8 meter + knobs */
int  rad_overlay;                           /* the screen as before 0.8I: 0 home / SCOPE, 1 BAND, 2 MENU, 3 FREQ, 4 XVTR */
int  rad_sel, rad_menu_page;                /* selection in the BAND / MENU screens (MULTI), menu page */
int  rad_bar_px, rad_peak_px;               /* meter bar / peak hold in pixels (tests) */
uint32_t rad_knob_t;                        /* the AF/RF/SQL knob last turned or pushed (bind knob: highlighted for 3 s) */
int rad_pop_kind; uint32_t rad_pop_t;       /* the knob popup (POPUP.LAY over the screen, 1.8 s after the last change) */
void rad_pop(int kind) { rad_pop_kind = kind; rad_pop_t = ms_now() | 1; }
static int kfn_pop(void) { return rad_kfn == RAD_KF_RF ? 2 : rad_kfn == RAD_KF_SQL ? 3 : 1; }
void rad_meter_label(char *o, int cap)      /* the meter's value as its left label: "S9+20" / "-53 dBm" (dBm setting) / "Po 5.0W" */
{
    int fl = 0, d;
    if (rad_meter_sel == MT_S && rad_dbm && rad_on && !mif_held() && rad_meter_r == MIF_OK && rad_meter.raw) {
        d = rad_s_dbm10(&fl);
        snprintf_(o, cap, "%s%d dBm", fl ? "<" : "", (d < 0 ? d - 5 : d + 5) / 10);
        return;
    }
    if (rad_meter_sel == MT_S && rad_dbm) { rad_meter_value_text(o, cap); for (char *p = o; *p; p++) if (*p == ' ') { *p = 0; break; } return; }
    rad_meter_value_text(o, cap);
}
uint32_t rad_n_keyreq;                      /* key requests sent to the sub-CPU */
uint8_t  rad_scope_bins[MIF_SCOPE_BINS];    /* the last panorama frame (tests) */
uint32_t rad_scope_frames;                  /* frames received */

static uint8_t fresh, full_pending = 1, enc_prev, pressed, long_done;
static uint16_t keys_prev;                  /* (16 key bits: M.SCOPE .. XFC are bits 8..15) */
static uint32_t t_press, t_rep;
static int enc_a, enc_b, enc_c, dial_acc, dial_last, req_x, req_y, multi_acc, press_w = -1;
static uint32_t t_draw, t_keys, t_kfn, t_mdraw;

static int draw_ok(void) { return ui_lcd_ok && !ui_hold; }

/* ------------------------------------------------------------------ knobs */
static void knobs_on(void)
{
    if (rad_knobs) return;
    knobs_open();
    enc_prev = (uint8_t)knobs_enc(); enc_a = enc_b = enc_c = 0;
    dial_last = knobs_dial(); dial_acc = 0; multi_acc = 0;
    if (ui_sub_ok) sub_key_thresholds();
    keys_prev = 0;
    rad_knobs = 1;
}
void rad_knobs_off(void)
{
    if (!rad_knobs) return;
    rad_knobs = 0;
    if (!inp_active) knobs_close();          /* (page INPUTS may have opened them in this pass) */
}
/* quadrature of DIAL-A (bits 1:0), DIAL-B (bits 3:2, P8_8 / P8_9) and DIAL-C (bits 5:4, P8_10 / P8_11; SM p85); also called from
 * bg_poll and while a scope frame is drawn so that no edge is lost */
void m_radio_sample(void)
{
    static const int8_t q[16] = { 0, 1, -1, 0, -1, 0, 0, 1, 1, 0, 0, -1, 0, -1, 1, 0 };
    unsigned e;
    if (!rad_knobs) return;
    e = knobs_enc();
    if (e == enc_prev) return;
    enc_a += q[((enc_prev & 3) << 2) | (e & 3)];
    enc_b += q[((enc_prev >> 2 & 3) << 2) | (e >> 2 & 3)];
    enc_c += q[((enc_prev >> 4 & 3) << 2) | (e >> 4 & 3)];
    enc_prev = (uint8_t)e;
}

/* ------------------------------------------------------------------ panorama gestures on the scope widget
 *   short tap (< 400 ms, < 12 px movement) = tune there (snapped to the step)
 *   a second tap within 400 ms and 32 px     = zoom in one step around that frequency (the first tap tuned there)
 *   held 400 ms still, then drag up / down    = zoom in / out, one step per 24 px
 * a sample jumping > 40 px from the last accepted one is a glitch (light pressure, second contact) and dropped */
#define SC_HOLD_MS  400u
#define SC_DBL_MS   400u
#define SC_JUMP     40
#define SC_STILL    12
#define SC_DRAG_PX  24
int rad_zoom_events;                        /* zoom changes by gestures (tests) */
static struct { uint8_t down, armed; int n, x0, y0, xl, yl, sx, sy, sn, ay, applied; uint32_t t0; } sk;
static uint32_t t_lasttap; static int x_lasttap = -1000;
static void zoom_by(int steps)              /* + = narrower (zoom in), over all 9 spans (2 MHz .. 6 kHz; above 25 MHz from 250 kHz) */
{
    int span = rad_span_of_level(rad_zoom_level(rad_span) + steps);
    if (span == rad_span) return;
    rad_span = span; rad_zoom_events++;
    mif_scope(rad_scope_rate, rad_span, 1);
    rad_say("span %s", rad_span_text(rad_span));
}
static void scope_tune(int x)
{
    int sx, sy, sw, sh, spec, df;
    uint32_t f, stp = (uint32_t)rad_step;
    ui_scope_rect(&sx, &sy, &sw, &sh, &spec);
    if (!rad_on || !sw) return;
    df = (int)((int64_t)((x - sx) * MIF_SCOPE_BINS / sw - MIF_SCOPE_BINS / 2) * rad_span_hz(rad_span) / MIF_SCOPE_BINS);   /* the bin under the pen */
    f = (uint32_t)((int)rad_hz + df);
    f = (f + stp / 2) / stp * stp;                                  /* snap to the step */
    rad_say("tuned from the scope to %u Hz", f);
    rad_set_freq(f);
}
static void stroke_sample(int x, int y)
{
    int dx = x - sk.xl, dy = y - sk.yl;
    if (dx * dx + dy * dy > SC_JUMP * SC_JUMP) return;
    if (sk.n >= 2) { sk.sx += sk.xl; sk.sy += sk.yl; sk.sn++; }    /* the middle samples: neither the first nor (yet) the last */
    sk.xl = x; sk.yl = y; sk.n++;
}
static void stroke_end(void)
{
    uint32_t t = ms_now();
    int x = sk.sn ? sk.sx / sk.sn : sk.n >= 2 ? sk.xl : sk.x0;
    sk.down = 0;
    if (sk.armed) return;                                           /* a zoom drag: done */
    if (t - sk.t0 >= SC_HOLD_MS) return;                            /* held still without dragging: nothing */
    if (t - t_lasttap < SC_DBL_MS && x - x_lasttap < 32 && x_lasttap - x < 32) { zoom_by(1); t_lasttap = 0; x_lasttap = -1000; return; }
    scope_tune(x);
    t_lasttap = t; x_lasttap = x;
}
static void stroke_poll(uint32_t t)
{
    if (!sk.down) return;
    if (!sk.armed) {
        int dx = sk.xl - sk.x0, dy = sk.yl - sk.y0;
        if (t - sk.t0 >= SC_HOLD_MS && dx * dx + dy * dy <= SC_STILL * SC_STILL) {
            sk.armed = 1; sk.ay = sk.yl; sk.applied = 0;
            rad_say("zoom: drag up = in, down = out");
        }
        return;
    }
    {
        int steps = (sk.ay - sk.yl) / SC_DRAG_PX;                   /* up (smaller y) = zoom in */
        if (steps != sk.applied) { zoom_by(steps - sk.applied); sk.applied = steps; fresh = 1; }
    }
}
void m_radio_move(int x, int y) { if (sk.down) stroke_sample(x, y); }

/* ------------------------------------------------------------------ touch: the widget under the pen */
static int hit(int x, int y)                /* the topmost widget of the screen that does something, -1 none */
{
    struct uiscr *s = &ui_scr[ui_cur];
    for (int i = s->n - 1; i >= 0; i--) {
        struct uiw *w = &s->w[i];
        int act = w->tap || w->hold || w->type == W_FREQ || w->type == W_LIST || w->type == W_SCOPE || w->type == W_METER || w->type == W_NEEDLE;
        if (act && x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h) return i;
    }
    return -1;
}
void m_radio_touch(int x, int y)
{
    int i = hit(x, y);
    if (i >= 0 && ui_scr[ui_cur].w[i].type == W_SCOPE) {
        if (!rad_scope) {                                           /* "SCOPE off - tap to start" (our IF-DSP), else why not */
            if (rad_on && rad_own_dsp()) rad_scope_strip();
            else if (rad_on) rad_say("SCOPE: needs our IF-DSP program (dsp= in RADIO.CFG, MENU > System)");
            fresh = 1;
            return;
        }
        memset(&sk, 0, sizeof sk);
        sk.down = 1; sk.t0 = ms_now(); sk.x0 = sk.xl = x; sk.y0 = sk.yl = y; sk.n = 1;
        return;
    }
    pressed = 1; long_done = 0; t_press = ms_now(); req_x = x; req_y = y; press_w = i;
}
static void widget_act(int i, int x, int y, int is_long)
{
    struct uiw *w;
    extern const char *ui_na_text;
    if (i < 0 || i >= ui_scr[ui_cur].n) return;
    w = &ui_scr[ui_cur].w[i];
    if (w->type == W_LIST) {                                        /* a menu row: left third = -, else + */
        int k = (y - w->y) / (w->h / w->rows), it = rad_menu_page * w->rows + k;
        if (is_long || k >= w->rows || it >= rad_menu_count()) return;
        rad_sel = it;
        rad_menu_do(it, x < w->x + w->w / 3 ? -1 : 1);
    } else if (w->type == W_FREQ && !(is_long && w->hold) && !w->tap) {
        int st;
        if (!rad_on) { rad_ui_start(); return; }
        if (w->bind == B_FREQ_MAIN && (st = ui_freq_digit_step(w, x)) != 0) rad_step = st;
    } else {
        int a = is_long && w->hold ? w->hold : w->tap, arg = is_long && w->hold ? w->harg : w->targ;
        if (a == A_BAND_GO && w->bind == B_BANDTILE) arg = w->barg;
        ui_na_text = w->text[0] ? w->text : "This";
        ui_action(a, arg, is_long);
    }
    fresh = 1;
}
void m_radio_release(void)
{
    if (sk.down) { stroke_end(); fresh = 1; return; }
    if (!pressed) return;
    pressed = 0;
    if (!long_done) widget_act(press_w, req_x, req_y, 0);
}

/* ------------------------------------------------------------------ the physical keys (docs/UI_PHYSICAL_KEYS.md: key bitmap of the
 * sub-CPU, bits from the four ladders KI0..KI3 + XFC; SM p22 labels). Short = on release before LONG_MS, long = once at LONG_MS. */
struct pkey { const char *label; uint8_t a, la; const char *lna; };
static const struct pkey pkeys[16] = {
    { "TWIN PBT push", A_NONE, A_NONE, 0 },                         /* 0: shift <-> width; held: PBT clear (below) */
    { "MULTI", A_NONE, A_NA, "CLR" },                               /* 1: lists: apply; else the MULTI menu (not yet); held CLR */
    { "RIT", A_NA, A_TX, 0 },                                       /* 2: RIT; held dTX = TX disabled */
    { "MENU", A_MENU, A_MENU, 0 },                                  /* 3 */
    { "AF/RF/SQL push", A_KNOB_NEXT, A_KNOB_NEXT, 0 },               /* 4 */
    { "CALL", A_NA, A_NA, "DR" },                                   /* 5 */
    { "VOX", A_TX, A_TX, 0 },                                       /* 6: VOX / BK-IN: transmit functions */
    { "FUNCTION", A_NA, A_NA, 0 },                                  /* 7 */
    { "M.SCOPE", A_SCOPE, A_SCOPE, 0 },                             /* 8 */
    { "QUICK", A_NA, A_NA, 0 },                                     /* 9 */
    { "EXIT", A_BACK, A_BACK, 0 },                                  /* 10 */
    { "SPEECH", A_NA, A_NA, "LOCK" },                               /* 11 */
    { "AUTOTUNE", A_NA, A_NA, 0 },                                  /* 12 */
    { "SCAN", A_NA, A_NA, 0 },                                      /* 13 */
    { "MPAD", A_NA, A_NA, 0 },                                      /* 14 */
    { "XFC", A_NA, A_NA, 0 },                                       /* 15 */
};
int rad_pkey_last = -1;                     /* the last physical key acted on (tests) */
static void pkey_act(int bit, int is_long)
{
    extern const char *ui_na_text;
    const struct pkey *k = &pkeys[bit];
    rad_pkey_last = bit;
    if (bit == 0) {                                                 /* TWIN PBT push */
        if (is_long) { if (rad_on) rad_pbt_reset(); rad_say("PBT clear"); }
        else { rad_pbt_fn = !rad_pbt_fn; rad_say("PBT knob: %s", rad_pbt_fn ? "WIDTH" : "SHIFT"); if (rad_on) rad_pop(rad_pbt_fn ? 5 : 4); }
    } else if (bit == 1 && !is_long && (ui_cur == SC_BAND || ui_cur == SC_MENU || ui_cur == SC_GROUP || ui_cur == SC_EDIT || ui_cur == SC_CHOICE)) {   /* MULTI push in a list = apply */
        if (ui_cur == SC_BAND) ui_action(A_BAND_GO, rad_sel, 0);
        else if (ui_cur == SC_MENU) ui_action(A_GROUP_OPEN, rad_sel, 0);
        else if (ui_cur == SC_GROUP) rad_menu_do(rad_sel, 1);
        else set_edit_ok();
    } else if (bit == 1 && !is_long) { ui_na_text = "MULTI menu"; ui_action(A_NA, 0, 0); }
    else if (bit == 10 && ui_cur == ui_home) { }                     /* EXIT on the home screen: nothing to leave */
    else {
        int a = is_long ? k->la : k->a;
        ui_na_text = is_long && k->lna ? k->lna : k->label;
        if (a == A_KNOB_NEXT) { t_kfn = ms_now(); rad_knob_t = t_kfn | 1; }
        if (a == A_KNOB_NEXT || a == A_MENU || a == A_SCOPE || a == A_BACK || a == A_TX || a == A_NA) {
            if (a == A_KNOB_NEXT) { rad_kfn = (rad_kfn + 1) % RAD_KF_N; if (rad_on) rad_pop(kfn_pop()); rad_ui_mark(); }   /* (no receiver start for a knob push) */
            else ui_action(a, 0, is_long);
        }
    }
    fresh = 1;
}
static uint32_t t_kdown[16]; static uint16_t k_longdone;
static void pkeys_poll(uint16_t w, uint32_t t)
{
    for (int b = 0; b < 16; b++) {
        uint16_t m = (uint16_t)(1u << b);
        if ((w & m) && !(keys_prev & m)) { t_kdown[b] = t; k_longdone &= (uint16_t)~m; }
        else if ((w & m) && !(k_longdone & m) && t - t_kdown[b] >= LONG_MS) { k_longdone |= m; pkey_act(b, 1); }
        else if (!(w & m) && (keys_prev & m) && !(k_longdone & m)) pkey_act(b, 0);
    }
    keys_prev = w;
}

/* ------------------------------------------------------------------ MULTI, dial, knobs, keys */
void rad_ui_input(uint32_t t)
{
    if (rad_on && !rad_knobs && pwrs_refs) knobs_on();
    if (!rad_on) rad_knobs_off();
    if (pressed && !long_done && t - t_press >= LONG_MS) { long_done = 1; t_rep = t; widget_act(press_w, req_x, req_y, 1); }
    else if (pressed && long_done && press_w >= 0 && t - t_rep >= 120u) {   /* the editor's - / + held: auto-repeat */
        const struct uiw *w = &ui_scr[ui_cur].w[press_w];
        if (press_w < ui_scr[ui_cur].n && (w->tap == A_EDIT_INC || w->tap == A_EDIT_DEC)) { t_rep = t; ui_action(w->tap, 0, 0); fresh = 1; }
    }
    stroke_poll(t);
    if (!rad_knobs) return;
    {
        int d = knobs_dial(), dd = (int16_t)(d - dial_last), steps, dv = rad_dialdiv > 0 ? rad_dialdiv : 1;
        dial_last = d;
        if (rad_overlay) dd = 0;                                    /* (the dial tunes on the home / SCOPE screens only) */
        dial_acc += dd;
        steps = dial_acc / dv; dial_acc -= steps * dv;
        if (steps) rad_tune_by(steps);
    }
    m_radio_sample();
    if (enc_b) { int a = enc_b; enc_b = 0; rad_knob(a); t_kfn = t; rad_knob_t = t | 1; rad_pop(kfn_pop()); fresh = 1; }
    if (enc_a) { int a = enc_a; enc_a = 0; if (!rad_overlay) { rad_pbt_knob(a); rad_pop(rad_pbt_fn ? 5 : 4); } fresh = 1; }   /* TWIN PBT: shift / width */
    if (enc_c) {                                                    /* MULTI: the selection of a list; elsewhere its menu (not yet) */
        int a;
        multi_acc += enc_c; enc_c = 0;
        a = multi_acc / MULTI_DIV; multi_acc -= a * MULTI_DIV;
        if (a) {
            if (ui_cur == SC_BAND) rad_sel = (rad_sel + a % RAD_NBAND + RAD_NBAND) % RAD_NBAND;
            else if (ui_cur == SC_MENU) { int n = set_ngroups(); rad_sel = (rad_sel + a % n + n) % n; }
            else if (ui_cur == SC_GROUP) { int n = rad_menu_count(); if (n) { rad_sel = (rad_sel + a % n + n) % n; rad_menu_page = rad_sel / 5; } }
            else if (ui_cur == SC_EDIT) for (int k = 0; k < (a > 0 ? a : -a); k++) set_edit_step(a > 0 ? 1 : -1);   /* every detent */
            else if (ui_cur == SC_CHOICE) {                         /* the choice list: MULTI moves the selection (taken at once) */
                int n = rad_menu_count(), s2 = rad_sel + a;
                s2 = s2 < 0 ? 0 : s2 >= n ? n - 1 : s2;
                rad_sel = s2; rad_menu_page = s2 / 5; rad_menu_do(s2, 1);
            }
            else rad_say("MULTI menu not available yet");
            fresh = 1;
        }
    }
    if (rad_kfn != RAD_KF_AF && t - t_kfn >= KFN_IDLE_MS) { rad_kfn = RAD_KF_AF; fresh = 1; }
    if (rad_keys_on && ui_sub_ok && t - t_keys >= 100u) {          /* 10 requests a second: a 150 ms press is seen (live :8099, 08A) */
        unsigned w = 0;
        t_keys = t; rad_n_keyreq++;
        if (sub_keys(&w) == 0) pkeys_poll((uint16_t)w, t);
    }
}

/* ------------------------------------------------------------------ meters (m_meter.h): every needle integrated at a fixed 100 Hz */
int rad_meter_sel = MT_S, rad_meter_style, rad_meter_dyn = MDYN_ANALOG, rad_pep;
int32_t rad_mval[MT_N];                     /* readings of the meters that have no live source here (the transmit meters: tests only) */
int rad_needle_pm[MT_N];                    /* needle positions per mille (tests) */
static struct needle ndl[MT_N];
static uint32_t t_phys, t_pep; static int32_t pep_val;
static int32_t meter_reading(int m)
{
    if (m == MT_S) return rad_s_scale();                           /* calibrated dBm (IARU R1) on the S scale */
    if (m == MT_VD) return rad_mval[MT_VD] ? rad_mval[MT_VD] : (int32_t)pw.vin_mv;               /* "Vin": the DC jack */
    if (m == MT_VDPA) { int v = power_vd_mv(); return rad_mval[m] ? rad_mval[m] : v > 0 ? v : 0; }   /* "Vd": the PA supply (VDL) */
    if (m == MT_IIN) { int i = power_iin_ma(); return rad_mval[m] ? rad_mval[m] : i > 0 ? i : 0; }   /* the charger's input current */
    if (m == MT_PO && rad_pep) {                                    /* peak (PEP): hold the highest reading 0.5 s */
        uint32_t t = ms_now();
        if (rad_mval[MT_PO] >= pep_val || t - t_pep > 500u) { pep_val = rad_mval[MT_PO]; t_pep = t; }
        return pep_val;
    }
    return rad_mval[m];                                             /* transmit meters: 0 = idle (receive only) unless a test sets them */
}
void rad_meter_physics(uint32_t t)
{
    int n;
    static uint32_t t_vd;
    if (!t_phys) t_phys = t;
    if (rad_page_shown && !rad_mval[MT_VD] && t - t_vd >= 2000u) { t_vd = t; power_sense_now(); }   /* Vin / Vd on the status bar / meters */
    n = (int)((t - t_phys) / 10u);
    if (n > 20) { n = 20; t_phys = t - 200u; }                     /* after a long stall: at most 0.2 s caught up */
    for (int k = 0; k < n; k++) {
        for (int m = 0; m < MT_N; m++) needle_step(&ndl[m], meter_pos(m, meter_reading(m)), rad_meter_dyn);
        t_phys += 10u;
    }
    for (int m = 0; m < MT_N; m++) rad_needle_pm[m] = (int)(((int64_t)ndl[m].th * 1000) >> 16);
}
int32_t rad_needle_q16(int m) { return ndl[m].th; }
void rad_meter_value_text(char *o, int cap)
{
    int32_t v = meter_reading(rad_meter_sel);
    switch (rad_meter_sel) {
    case MT_PO:   snprintf_(o, cap, "Po %d.%dW%s", v / 10, v % 10, rad_pep ? " PEP" : ""); return;
    case MT_SWR:  snprintf_(o, cap, "SWR %d.%d", v / 10, v % 10); return;
    case MT_ALC:  snprintf_(o, cap, "ALC %d%%", v); return;
    case MT_COMP: snprintf_(o, cap, "COMP %ddB", v); return;
    case MT_ID:   snprintf_(o, cap, "Id %d.%02dA", v / 1000, v % 1000 / 10); return;
    case MT_VD:   snprintf_(o, cap, "Vin %d.%dV", v / 1000, v % 1000 / 100); return;
    case MT_VDPA: if (!rad_mval[MT_VDPA] && power_vd_mv() < 0) snprintf_(o, cap, "Vd --"); else snprintf_(o, cap, "Vd %d.%dV", v / 1000, v % 1000 / 100); return;
    case MT_IIN:  if (!rad_mval[MT_IIN] && power_iin_ma() < 0) snprintf_(o, cap, "Iin --");
                  else { int q = (v + 25) / 50 * 50; snprintf_(o, cap, "Iin %d.%02dA", q / 1000, q % 1000 / 10); }
                  return;
    default: break;
    }
    if (rad_on && mif_held()) snprintf_(o, cap, "HELD");
    else if (!rad_meter_hz) snprintf_(o, cap, "off");
    else if (rad_meter_r == MIF_E_LINK) snprintf_(o, cap, "no reply");
    else if (rad_meter_r != MIF_OK) snprintf_(o, cap, "-");
    else if (!rad_meter.raw && ms_now() - rad_t_start < 3000u) snprintf_(o, cap, "settling");
    else rad_s_text(o, cap);
}

/* ------------------------------------------------------------------ panorama frames (our IF-DSP program): 240 bins; automatic
 * reference = the median of the bins (smoothed) - 6 dB; REF moves it in 5 dB steps; 21A / 21B left-edge junk replaced by the median */
#define SC_CLIP 16
int rad_scope_ref;                          /* manual offset of the reference, dB (-30 .. +30) */
int rad_scope_floor;                        /* the bin value at the bottom of the spectrum (tests) */
int rad_scope_clip = -1;                    /* bins at the left edge replaced by the median: -1 = auto (SC_CLIP with 21A / 21B, else 0) */
static int clip_bins(void)
{
    uint32_t c = mb_dsp_crc_now();
    if (rad_scope_clip >= 0) return rad_scope_clip;
    return mb_dsp_src() && (c == 0x6BDB574Fu || c == 0x15F18E43u) ? SC_CLIP : 0;
}
static int sc_med16 = -1;
static int scope_prepare(uint8_t *bins)
{
    static uint16_t h[256];
    int clip = clip_bins(), med = 0, n = 0, half = (MIF_SCOPE_BINS - clip) / 2;
    memset(h, 0, sizeof h);
    for (int i = clip; i < MIF_SCOPE_BINS; i++) h[bins[i]]++;
    while (med < 255 && n + h[med] <= half) n += h[med++];
    for (int i = 0; i < clip; i++) bins[i] = (uint8_t)med;
    sc_med16 = sc_med16 < 0 ? med * 16 : sc_med16 + (med * 16 - sc_med16) / 8;
    rad_scope_floor = sc_med16 / 16 - 12 + 2 * rad_scope_ref;      /* 0.5 dB a bin unit: 6 dB under the noise, REF in dB */
    return rad_scope_floor;
}

/* ------------------------------------------------------------------ the page's content as text (tests, `radio status`) */
static char rt[NROW][LCD_COLS + 1];             /* text_rows builds here, then copies at once: a reader never sees half-built rows */
static void text_rows_build(void)
{
    char b[96];
    struct uiscr *s = &ui_scr[ui_cur];
    for (int r = 0; r < NROW; r++) rt[r][0] = 0;
    if (ui_cur == SC_BAND) { snprintf_(rt[0], sizeof rt[0], "BAND  tap = go; band in use = next stack"); }
    else if (ui_cur == SC_MENU) {                                   /* row 0 the title, rows 1.. the groups */
        snprintf_(rt[0], sizeof rt[0], "MENU  %s", set_dirty ? "(changed)" : "");
        for (int g = 0; g < set_ngroups() && g + 1 < NROW; g++) {
            set_group_text(g, b, sizeof b);
            for (char *p = b; *p; p++) if (*p == '|') *p = ' ';
            snprintf_(rt[g + 1], sizeof rt[g + 1], "%s", b);
        }
        return;
    } else if (ui_cur == SC_GROUP || ui_cur == SC_CHOICE) {         /* row 0 the path / the item, rows 1..5 the items / choices of the page */
        int n = rad_menu_count();
        if (ui_cur == SC_CHOICE) { char nm[48], v[48], h[64]; set_edit_texts(nm, v, h, 48); snprintf_(b, sizeof b, "CHOOSE %s", nm); }
        else ui_bind_text(B_MENU_PATH, 0, b, sizeof b);
        snprintf_(rt[0], sizeof rt[0], "%s (%d/%d)", b, rad_menu_page + 1, (n + 4) / 5);
        for (int k = 0; k < 5; k++) {
            int i = rad_menu_page * 5 + k; char v[48];
            if (i >= n) continue;
            rad_menu_val(i, v, sizeof v);
            snprintf_(rt[k + 1], sizeof rt[k + 1], "%s %s", rad_menu_item(i), v);
        }
        return;
    } else if (ui_cur == SC_EDIT) {
        char n[48], v[48], h[64];
        set_edit_texts(n, v, h, 48);
        snprintf_(rt[0], sizeof rt[0], "EDIT %s", n);
        snprintf_(rt[1], sizeof rt[1], "%s", v);
        snprintf_(rt[2], sizeof rt[2], "%s", h);
        return;
    } else if (!rad_on) snprintf_(rt[0], sizeof rt[0], "RADIO off - touch a key to start");
    else {
        static const char agcc[4] = { 'O', 'F', 'M', 'S' };
        snprintf_(rt[0], sizeof rt[0], "%c %-4s %s FIL%d AGC-%c%s%s%s%s%s RX", rad_vfo ? 'B' : 'A', rad_band >= 0 ? rad_bands[rad_band].name : "--",
                  rad_mname[rad_mode], rad_fil, agcc[rad_agc & 3], rfp_preamp() ? " PRE" : "", rfp_att() ? " ATT" : "", rad_nb ? " NB" : "", rad_nr ? " NR" : "",
                  rad_muted ? " MUTE" : "");
    }
    if (ui_cur == SC_MENU) return;
    if (rad_on) rad_freq_text(rad_hz, rt[1], sizeof rt[1]);
    ui_bind_text(B_SCOPE_HDR, 1, b, sizeof b); snprintf_(rt[2], sizeof rt[2], "%s", b);   /* row 2: the scope header */
    {   /* row 7: the meter's value label | the knob label (08L) */
        char ml[24], kb[24];
        rad_meter_label(ml, sizeof ml); ui_bind_text(B_KNOB, 0, kb, sizeof kb);
        snprintf_(rt[7], sizeof rt[7], "%s|%s", ml, kb);
    }
    {   /* row 4: the scale's edges "lo|hi" */
        char lo[20], hi[20];
        ui_bind_text(B_SCOPE_LO, 0, lo, sizeof lo); ui_bind_text(B_SCOPE_HI, 0, hi, sizeof hi);
        snprintf_(rt[4], sizeof rt[4], "%s|%s", lo, hi);
    }
    {   /* row 3: the labels of the screen's keys, left to right */
        int n = 0;
        for (int i = 0; i < s->n && n < LCD_COLS; i++) if (s->w[i].type == W_KEY) n += snprintf_(rt[3] + n, LCD_COLS + 1 - n, "%s%s", n ? " " : "", s->w[i].text);
    }
    ui_bind_text(B_INFO, 0, b, sizeof b); snprintf_(rt[5], sizeof rt[5], "%s", rad_on || rad_msg[0] ? b : "");
    {
        const struct meter_def *d = &meter_defs[rad_meter_sel]; int n = snprintf_(b, sizeof b, "%s ", d->name);
        for (int k = 0; k < d->nt; k++) n += snprintf_(b + n, (int)sizeof b - n, "%s ", d->tl[k]);
        snprintf_(rt[6], sizeof rt[6], "%s", b);
    }
    {
        char m[24], kl[48];
        rad_meter_value_text(m, sizeof m);
        snprintf_(kl, sizeof kl, "%cAF %d %cRF %d %cSQL %d", rad_kfn == RAD_KF_AF ? '>' : ' ', rad_af, rad_kfn == RAD_KF_RF ? '>' : ' ', rad_rf, rad_kfn == RAD_KF_SQL ? '>' : ' ', rad_sql);
        snprintf_(rt[8], sizeof rt[8], "%s%s %s", rad_meter_sel != MT_S ? "Meter " : rad_dbm ? "" : "S-meter ", m, kl);
    }
}
static void text_rows(void) { text_rows_build(); memcpy(rad_text, rt, sizeof rad_text); }

/* ------------------------------------------------------------------ drawing: whole screen on a change of screen / theme / receiver;
 * else the widgets whose content changed (8 / s and after every input), the meter 30 / s, scope frames as they come */
/* the knob popup (POPUP.LAY): rendered into the overlay buffer when its content changes, laid over every rectangle shown
 * (m_gfx.c); gone 1.8 s after the last change - the back buffer under it was never touched */
#define POP_KEY 0x0821u                     /* the overlay's transparent colour */
uint32_t rad_pop_renders;                   /* popup renders (tests) */
static void popup_draw(uint32_t t)
{
    static uint32_t psig;
    struct uiscr *p = &ui_scr[SC_POPUP];
    char v[32], nm[24];
    uint32_t sg;
    int x0 = LCD_W, y0 = LCD_H, x1 = 0, y1 = 0;
    int age = (int32_t)(t - rad_pop_t);                             /* (signed: the popup may be newer than this pass's t) */
    if (!rad_pop_kind || !rad_pop_t || age >= 1800 || !rad_view_can || !p->n) {
        if (gfx_overlay_on()) gfx_overlay_off();
        if (rad_pop_kind && age >= 1800) rad_pop_kind = 0;
        psig = 0;
        return;
    }
    ui_bind_text(B_POP_VALUE, 0, v, sizeof v); ui_bind_text(B_POP_NAME, 0, nm, sizeof nm);
    sg = (uint32_t)rad_pop_kind * 2654435761u ^ (uint32_t)rad_theme << 24;
    for (const char *q = v; *q; q++) sg = (sg ^ (uint8_t)*q) * 16777619u;
    if (gfx_overlay_on() && sg == psig) return;
    psig = sg;
    for (int i = 0; i < p->n; i++) {
        const struct uiw *w = &p->w[i];
        if (w->x < x0) x0 = w->x;
        if (w->y < y0) y0 = w->y;
        if (w->x + w->w > x1) x1 = w->x + w->w;
        if (w->y + w->h > y1) y1 = w->y + w->h;
    }
    {
        uint16_t *save = gfx_fb;
        gfx_fb = gfx_ovl;
        gfx_rect(x0, y0, x1 - x0, y1 - y0, POP_KEY);
        for (int i = 0; i < p->n; i++) { p->w[i].sig = 0; ui_draw_widget(&p->w[i], 1); m_radio_sample(); }   /* (no knob edge lost) */
        gfx_fb = save;
    }
    rad_pop_renders++;
    gfx_overlay(x0, y0, x1 - x0, y1 - y0, POP_KEY);
    m_radio_sample();
}
void rad_ui_fresh(void) { fresh = 1; full_pending = 1; }
void m_radio_page_draw(void) { rad_ui_fresh(); }
void rad_ui_draw(uint32_t t)
{
    static int sig = -1;
    struct uiscr *s;
    int sg;
    extern uint32_t ui_sheet_t;
    if (!ui_scr[0].n) ui_load();
    if (ui_sheet_t) { if (t - ui_sheet_t < 20000u) return; ui_sheet_t = 0; full_pending = 1; }   /* (`ui fonts` on the LCD) */
    s = &ui_scr[ui_cur];
    sg = ui_cur | rad_theme << 4 | rad_on << 6 | rad_scope << 7;
    rad_view_can = draw_ok();
    if (sg != sig) { sig = sg; full_pending = 1; }
    if (full_pending) {
        full_pending = 0; fresh = 0; t_draw = t;
        if (rad_view_can) gfx_fill(ui_pal[K_BG]);                    /* (all in the back buffer, m_gfx.c: then one copy) */
        rad_view_meter_reset();
        for (int i = 0; i < s->n; i++) { ui_draw_widget(&s->w[i], 1); m_radio_sample(); }   /* (no knob edge lost while drawing) */
        if (rad_view_can) gfx_present(0, 0, LCD_W, LCD_H);
        popup_draw(t);
        text_rows();
        return;
    }
    if (rad_scope) {
        static uint32_t t_sdraw;
        uint8_t bins[MIF_SCOPE_BINS]; unsigned span = 0, fl = 0; uint32_t nf = 0;
        if (mif_scope_frame(bins, &span, &fl, &nf)) {
            int floor = scope_prepare(bins), draw = t - t_sdraw >= rad_scope_us * 3u / 2000u;   /* drawing takes at most 2/3 of the time */
            memcpy(rad_scope_bins, bins, sizeof bins); rad_scope_frames++;
            if (draw) t_sdraw = t;
            ui_view_scope_frame(bins, floor, draw);
        }
    }
    if (rad_on && t - t_mdraw >= 33u) { t_mdraw = t; ui_view_meter(0); }   /* the needle / bar: 30 times a second */
    popup_draw(t);                                                  /* the knob popup: live while the knob turns */
    if (!fresh && t - t_draw < 120u) return;
    t_draw = t; fresh = 0;
    for (int i = 0; i < s->n; i++) {                                /* each widget whose content changed: drawn, then shown in one copy */
        struct uiw *w = &s->w[i]; uint32_t s0 = w->sig;
        ui_draw_widget(w, 0);
        if (w->sig != s0 && rad_view_can && w->type != W_METER && w->type != W_NEEDLE && w->type != W_SCOPE) gfx_present(w->x, w->y, w->w, w->h);
        m_radio_sample();
    }
    text_rows();
}
void rad_ui_mark(void) { fresh = 1; }

void rad_ui_leave(void)
{
    rad_knobs_off();
    if (rad_page_shown) { rad_page_shown = 0; if (ui_cur != SC_SCOPE) ui_go(ui_home); log_printf("radio: page left%s", rad_on ? " (receiver keeps running)" : ""); }
}
void rad_ui_enter(void)
{
    if (rad_page_shown) return;
    rad_page_shown = 1; rad_ui_fresh();
    log_printf("radio: page shown");
}
