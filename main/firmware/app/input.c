/* open705 product firmware (from diag m_radio_ui.c 0.8I-0.8L, M1.5) - the operator UI: inputs, gestures, the physical keys, menu items, meter physics,
 * panorama frames, and the draw loop of the screens. What is on a screen and what a touch does come from the layout files
 * (m_ui_lay.c, main/diag/ui/NAME.LAY, docs/UI_LAYOUT_FORMAT.md); the widgets are drawn by m_radio_view.c.
 *
 * Touch: a widget acts on release (short) or after LONG_MS still down (long = its hold action, else its tap action); a list row:
 * left third = -, else +; the frequency digits: that digit becomes the step; the scope widget takes strokes (tap = tune, double tap
 * = zoom in, hold still then drag up / down = zoom; single touch: docs/TOUCH_MULTITOUCH.md).
 * Physical keys (docs/UI_PHYSICAL_KEYS.md, SM p22 / p77 / p78): bound by the firmware to their PRINTED functions, never by a layout.
 * A printed function that is not implemented says "<FUNC> not available yet" (v12: VOX / BK-IN and dTX too; transmit = the status
 * bar's TX key, the mic PTT (EV_KEY MICPTT) and CW break-in, radio.c). Main dial = tune by the step; AF/RF/SQL = the knob function (push: AF -> RF -> SQL); TWIN PBT = shift / width
 * (push: shift <-> width, held: PBT clear); MULTI turns / pushes select and apply in the BAND / MENU lists, elsewhere the MULTI menu
 * is not available yet. v12: transmit only through radio.c rad_tx_* / rad_mic_ptt (the RT-core API). */
#include "ui.h"
#include "map.h"                                   /* 20261218: the map (aprsview.c) */
static int clip_bins(void);


#define NROW 9                              /* text rows 0..8 (rad_text: the page's content as text, read by the emulation tests) */
#define MULTI_DIV  4                        /* DIAL-C quadrature counts per detent (one full cycle) */
#define KFN_IDLE_MS 10000u                  /* the knob function goes back to AF after this idle time */
#define MPOP_IDLE_MS 1500                   /* v03: 1.5 s (owner: 1-2 s); v02: 10 s; the MULTI pop-up closes after this time without MULTI (push or turn) */
#define LONG_MS 600u                        /* touch / key held this long = the second function */
#define TUNE_HOLD_MS 1000u                  /* v04 (owner): TUNE (the carrier) only after the TX key is held 1 s */

char rad_text[NROW][LCD_COLS + 1];          /* rows: 0 status, 1 frequency, 2 scope header, 3 keys, 5 info line, 6 meter scale, 8 meter + knobs */
int  rad_overlay;                           /* the screen as before 0.8I: 0 home / SCOPE, 1 BAND, 2 MENU, 3 FREQ, 4 XVTR */
int  rad_sel, rad_menu_page;                /* selection in the BAND / MENU screens (MULTI), menu page */
int  rad_bar_px, rad_peak_px;               /* meter bar / peak hold in pixels (tests) */
uint32_t rad_knob_t;                        /* the AF/RF/SQL knob last turned or pushed (bind knob: highlighted for 3 s) */
int rad_pop_kind; uint32_t rad_pop_t;       /* the knob popup (POPUP.LAY over the screen, 1.8 s after the last change) */
void rad_pop(int kind) { rad_pop_kind = kind; rad_pop_t = ms_stamp_of(ms_now()); }
static int kfn_pop(void) { return rad_kfn == RAD_KF_RF ? 2 : rad_kfn == RAD_KF_SQL ? 3 : 1; }
void rad_meter_label(char *o, int cap)      /* the meter's value as its left label: "S9+20" / "-53 dBm" (dBm setting) / "Po 5.0W" */
{
    int fl = 0, d;
    if (rad_meter_shown() == MT_S && rad_dbm && rad_on && !mif_held() && rad_meter_r == MIF_OK && (rad_meter.raw || !rad_s_low())) {   /* (v13: an extended reading has raw 0) */
        d = rad_s_dbm10(&fl);
        snprintf_(o, cap, "%s%d dBm", fl ? "\x7f" : "", (d < 0 ? d - 5 : d + 5) / 10);
        return;
    }
    if (rad_meter_shown() == MT_S && rad_dbm) { rad_meter_value_text(o, cap); for (char *p = o; *p; p++) if (*p == ' ') { *p = 0; break; } return; }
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

void rad_knobs_off(void) { }                /* (M1.5: the RT-core owns the encoders and opens them while PWRS is held) */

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
    rad_set_freq(f);
    rad_say("tuned from the scope to %u Hz", f);              /* (after the retune: it clears the line) */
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
        int act = w->tap || w->hold || w->type == W_FREQ || w->type == W_LIST || w->type == W_SCOPE || w->type == W_METER || w->type == W_NEEDLE || w->type == W_DECO;
        if (act && x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h) return i;
    }
    return -1;
}
int ui_last_touch[6] = { -1, -1, -1, -1, -1, -1 }; const char *ui_last_touch_text = "";   /* the last touch-down: x, y, screen, widget, type, tap action (console `touch`) */
int ui_tx_touch_stops;                     /* v04: touches that stopped a transmission (tests) */
void m_radio_touch(int x, int y)
{
    int i;
    if (rad_tx_src != 2 && rad_tx_src != 4 && rad_tx_stop_any()) { ui_tx_touch_stops++; pressed = 0; sk.down = 0; fresh = 1; return; }   /* v04 (owner: a TUNE that could not be stopped): ANY touch while transmitting (TUNE, the screen, CALL, break-in; not the mic PTT's voice) stops it and does nothing else */
    if (rad_mpop) { rad_mpop_close(); fresh = 1; return; }          /* v24: a touch closes the MULTI pop-up (and does nothing else) */
    i = hit(x, y);
    ui_last_touch[0] = x; ui_last_touch[1] = y; ui_last_touch[2] = ui_cur; ui_last_touch[3] = i; ui_last_touch[4] = i >= 0 ? ui_scr[ui_cur].w[i].type : -1; ui_last_touch[5] = i >= 0 ? ui_scr[ui_cur].w[i].tap : -1;
    ui_last_touch_text = i >= 0 ? ui_scr[ui_cur].w[i].text : "";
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
    } else if (w->type == W_DECO) {                                 /* 20261219: the decode list (CW: a row = that station, cwview.c) */
        dgv_deco_tap(w, x, y, is_long);
    } else if (w->type == W_FREQ && (w->flags & UIF_GROUPS) && !(is_long && w->hold)) {   /* 20261218: the band target = tap=, the kHz / Hz digits = the step */
        int st;
        if (!rad_on) { rad_ui_start(); return; }
        if (w->tap && x < ui_freq_band_edge(w)) ui_action(w->tap, w->targ, is_long);
        else if (w->bind == B_FREQ_MAIN && (st = ui_freq_digit_step(w, x)) != 0) rad_step = st;
    } else if (w->type == W_FREQ && !(is_long && w->hold) && !w->tap) {
        int st;
        if (!rad_on) { rad_ui_start(); return; }
        if (w->bind == B_FREQ_MAIN && (st = ui_freq_digit_step(w, x)) != 0) rad_step = st;
    } else {
        int a = is_long && w->hold ? w->hold : w->tap, arg = is_long && w->hold ? w->harg : w->targ;
        if (a == A_BAND_GO && (w->bind == B_BANDTILE || w->bind == B_BANDSHEET)) arg = w->barg;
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
    { "MULTI", A_NONE, A_NONE, 0 },                                 /* 1: lists: apply; FUNCTION: the selected tile; else the MULTI pop-up (v24); held CLR = the RIT / dTX shift 0 (20261218) */
    { "RIT", A_NONE, A_NONE, 0 },                                   /* 2: RIT on / off; held dTX on / off (20261218, below) */
    { "MENU", A_MENU, A_MENU, 0 },                                  /* 3: held = the menu too (20261216v05, owner: holding MENU only opens the menu;
                                                                     * v04 had held = receiver off / on: reverted; receiver off / on = MENU > Receiver) */
    { "AF/RF/SQL push", A_KNOB_NEXT, A_KNOB_NEXT, 0 },               /* 4 */
    { "CALL", A_TX, A_NA, "DR" },                                   /* 5: v04 MOX (owner): transmit in the receiver's mode / back to receive (TX enable and every interlock apply); held DR */
    { "VOX", A_NA, A_NA, "BK-IN" },                                 /* 6: VOX / BK-IN (v12: not yet; break-in: MENU > CW keyer) */
    { "FUNCTION", A_FUNC, A_FUNC, 0 },                              /* 7: v24 the FUNCTION tiles (again = back) */
    { "M.SCOPE", A_SCOPE, A_SCOPE, 0 },                             /* 8 */
    { "QUICK", A_QUICK, A_QUICK, 0 },                               /* 9: v24 the QUICK list (again = back) */
    { "EXIT", A_BACK, A_BACK, 0 },                                  /* 10 */
    { "SPEECH", A_NA, A_NA, "LOCK" },                               /* 11 */
    { "AUTOTUNE", A_NA, A_NA, 0 },                                  /* 12 */
    { "SCAN", A_NA, A_NA, 0 },                                      /* 13 */
    { "MPAD", A_NA, A_NA, 0 },                                      /* 14 */
    { "XFC", A_NONE, A_NONE, 0 },                                   /* 15: held = listen on the transmit frequency (20261218: ui_key_event, PRESS / RELEASE) */
};
int rad_pkey_last = -1;                     /* the last physical key acted on (tests) */
/* v97 (owner 2026-12-22): M.SCOPE short press cycles the view screens MAIN -> SCOPE -> METER -> ANALOG -> DUAL -> MAIN (from the one shown
 * to the next; SCOPE skipped while the panorama is off), with the screen's name as a message; from any other screen: SCOPE as before
 * (the panorama started first; the message says why when it cannot be) */
static void scope_cycle(void)
{
    static const uint8_t cyc[5] = { SC_MAIN, SC_SCOPE, SC_METER, SC_ANALOG, SC_DUAL };
    static const char *const nm[5] = { "MAIN", "SCOPE", "METER", "ANALOG", "DUAL" };
    int i = 0;
    while (i < 5 && cyc[i] != ui_cur) i++;
    if (i == 5) { ui_action(A_SCOPE, 0, 0); if (ui_cur == SC_SCOPE) rad_say("SCOPE"); return; }
    i = (i + 1) % 5;
    if (cyc[i] == SC_SCOPE && !rad_scope) i = (i + 1) % 5;
    ui_go(cyc[i]); ui_stack_clear();
    rad_say("%s", nm[i]);
}
static void pkey_act(int bit, int is_long)
{
    extern const char *ui_na_text;
    const struct pkey *k = &pkeys[bit];
    rad_pkey_last = bit;
    if (bit == 0) {                                                 /* TWIN PBT push */
        if (is_long) { if (rad_on) rad_pbt_reset(); rad_say("PBT clear"); }
        else { rad_pbt_fn = !rad_pbt_fn; rad_say("PBT knob: %s", rad_pbt_fn ? "WIDTH" : "SHIFT"); if (rad_on) rad_pop(rad_pbt_fn ? 5 : 4); }
    } else if (bit == 1 && !is_long && (ui_cur == SC_BAND || ui_cur == SC_MENU || ui_cur == SC_GROUP || ui_cur == SC_EDIT || ui_cur == SC_CHOICE || ui_cur == SC_KBD)) {   /* MULTI push in a list = apply (v04: on the keyboard = OK) */
        if (ui_cur == SC_BAND) ui_action(A_BAND_GO, rad_sel, 0);
        else if (ui_cur == SC_MENU) ui_action(A_GROUP_OPEN, rad_sel, 0);
        else if (ui_cur == SC_GROUP) rad_menu_do(rad_sel, 1);
        else set_edit_ok();
    } else if (bit == 1 && !is_long && ui_cur == SC_DGMODE) ui_action(A_DG_SET, rad_sel % DGV_PAGE, 0);   /* (the tile on rad_sel's page) */
    else if (bit == 1 && !is_long && ui_cur == SC_DGSUB) ui_action(A_DG_SUB, rad_sel, 0);   /* v27: the Q65 period / submode picker */   /* 20261218: the decoder picker */
    else if (bit == 1 && !is_long && (ui_cur == SC_MODE || ui_cur == SC_FIL)) ui_action(ui_cur == SC_MODE ? A_MODE_SET : A_FIL_SET, ui_cur == SC_MODE ? rad_sel : rad_sel + 1, 0);   /* 20261218: MULTI push on a picker = take the selection */
    else if (bit == 1 && !is_long && ui_cur == SC_FUNC) rad_fn_go(rad_sel);    /* v24: MULTI push on the FUNCTION tiles = the selected one */
    else if (bit == 1 && !is_long && (ui_cur == ui_home || ui_cur == SC_SCOPE || ui_is_home(ui_cur))) ui_action(A_MPOP, 0, 0);   /* v24: the MULTI pop-up: open / next row / closed after the last */
    else if (bit == 1 && !is_long) rad_say("MULTI: nothing to set on this screen");
    else if (bit == 1 && is_long) { if (rad_rit || rad_dtx) rad_shift_set(0); else rad_say("CLR: RIT / dTX are off"); }   /* 20261218: MULTI held = CLR (stock) */
    else if (bit == 2) { if (!rad_on) rad_say("RIT: the receiver is off"); else if (is_long) rad_dtx_set(!rad_dtx); else rad_rit_set(!rad_rit); }   /* 20261218: RIT / held dTX */
    else if (bit == 10 && rad_mpop) rad_mpop_close();               /* v24: EXIT closes the MULTI pop-up */
    else if (bit == 10 && ui_cur == ui_home) { }                     /* EXIT on the home screen: nothing to leave */
    else if (bit == 4 && is_long) { if (rad_on) rad_set_mute(!rad_muted); rad_say(rad_muted ? "MUTE" : "MUTE off"); rad_ui_mark(); }   /* owner 2026-12-16: AF/RF/SQL held = MUTE on / off */
    else if (bit == 13 && ui_cur == SC_PMR && !is_long) pmr_scan_key();   /* 20261218: SCAN on the PMR screen = the channel scan */
    else if (bit == 8 && is_long) ui_go(ui_cur == SC_DIGI ? ui_home : SC_DIGI);   /* M3: M.SCOPE held = the DIGI screen (FT8 decoder); again = home */
    else if (bit == 8) scope_cycle();                               /* v97: M.SCOPE short = the next view screen */
    else if (bit == 14) ui_go(is_long ? (ui_cur == SC_MAP ? ui_home : SC_MAP) : (ui_cur == SC_APRS ? ui_home : SC_APRS));   /* 20261218: MPAD = APRS, held = MAP (again = home) */
    else {
        int a = is_long ? k->la : k->a;
        ui_na_text = is_long && k->lna ? k->lna : k->label;
        if (a == A_KNOB_NEXT) { t_kfn = ms_now(); rad_knob_t = t_kfn | 1; }
        if (a == A_KNOB_NEXT || a == A_MENU || a == A_RADIO || a == A_SCOPE || a == A_BACK || a == A_TX || a == A_NA || a == A_FUNC || a == A_QUICK) {   /* (A_TX: CALL = MOX, v04) */
            if (a == A_KNOB_NEXT) { rad_kfn = (rad_kfn + 1) % RAD_KF_N; if (rad_on) rad_pop(kfn_pop()); rad_ui_mark(); }   /* (no receiver start for a knob push) */
            else ui_action(a, 0, is_long);
        }
    }
    fresh = 1;
}
/* M1.5: the RT-core sends the key edges (EV_KEY: PRESS / HOLD at O705_KEY_HOLD_MS / RELEASE), the knobs' deltas (EV_KNOB) and the
 * touch samples (EV_TOUCH, 25 / s while down); the bindings are the diag ones above, unchanged. POWER (code 1): short = "POWER: hold
 * to switch off", held 2 s = POWER_OFF is not in M1.5 (power manager later): the message says so. */
static uint16_t k_held;                     /* panel keys whose HOLD came (their RELEASE does nothing) */
static uint16_t k_eaten;                    /* v04: panel keys whose press stopped a transmission (their HOLD / RELEASE do nothing) */
int ui_keys_seen;                           /* panel key edges taken (tests) */
void ui_key_event(const struct o705_key *k)
{
    if (k->code == O705_KEY_POWER) {
        if (rad_tx_stop_any() && k->action != O705_KEY_HOLD) { fresh = 1; return; }   /* v04: POWER stops a transmission first (held 2 s: still the power-off) */
        if (k->action == O705_KEY_HOLD) { rad_say("power off ..."); app_cmd(O705_MSG_POWER_OFF, 0, 0, 0); }   /* v08: deep standby */
        else rad_say("POWER: hold to switch off");
        fresh = 1;
        return;
    }
    if (k->code == O705_KEY_MICPTT) { if (k->action != O705_KEY_HOLD) rad_mic_ptt(k->action == O705_KEY_PRESS); fresh = 1; return; }   /* v12 */
    if (k->code == O705_KEY_BTPTT) { if (k->action != O705_KEY_HOLD) rad_hs_ptt(k->action == O705_KEY_PRESS); fresh = 1; return; }   /* 20261216v05: the Bluetooth headset PTT */
    if (k->code == O705_KEY_SEND) { if (k->action != O705_KEY_HOLD) rad_send_ptt(k->action == O705_KEY_PRESS); fresh = 1; return; }   /* 20261218v29: the SEND jack input */
    if (k->code >= O705_KEY_MICUP && k->code <= O705_KEY_MICB) {   /* 20261225: the HM-243 keys (rtcore/mickey.c; never sent while transmitting) */
        if (rad_tx_st == 2) return;
        if (k->code <= O705_KEY_MICDN) { if (k->action != O705_KEY_RELEASE) { int n = k->action == O705_KEY_HOLD && k->rsv ? k->rsv : 1; rad_tune_by(k->code == O705_KEY_MICUP ? n : -n); } }   /* PRESS = a step, HOLD = rsv steps (the repeats due) */
        else if (k->action == O705_KEY_PRESS) rad_mic_fn(k->code == O705_KEY_MICA ? rad_mica : rad_micb);
        fresh = 1;
        return;
    }
    if (k->code < O705_KEY_PANEL || k->code >= O705_KEY_PANEL + 16u) return;
    {
        int bit = (int)(k->code - O705_KEY_PANEL);
        uint16_t m = (uint16_t)(1u << bit);
        ui_keys_seen++;
        if (k->action == O705_KEY_PRESS) k_eaten &= (uint16_t)~m;
        if (k->action == O705_KEY_PRESS && rad_tx_stop_any()) { k_eaten |= m; fresh = 1; return; }   /* v04: ANY panel key pressed while transmitting stops it, and that press does nothing else (its RELEASE / HOLD neither) */
        if (k_eaten & m) { if (k->action == O705_KEY_RELEASE) k_eaten &= (uint16_t)~m; return; }   /* (v04: the press that stopped a transmission) */
        if (bit == 15) {                                            /* 20261218: XFC acts while held (PRESS .. RELEASE), not on a short / long press */
            rad_pkey_last = bit;
            if (k->action == O705_KEY_PRESS) rad_xfc_set(1); else if (k->action == O705_KEY_RELEASE) rad_xfc_set(0);
            fresh = 1; return;
        }
        if (k->action == O705_KEY_PRESS) k_held &= (uint16_t)~m;
        else if (k->action == O705_KEY_HOLD) { k_held |= m; pkey_act(bit, 1); }
        else if (k->action == O705_KEY_RELEASE) { if (!(k_held & m)) pkey_act(bit, 0); k_held &= (uint16_t)~m; }
    }
}
static uint32_t t_touch;
void ui_touch_event(const struct o705_touch *e)
{
    static uint8_t was_down;
    if (!was_down && aprsv_touch(e)) return;                       /* 20261218: a stroke on the map = pan / pick (aprsview.c) */
    if (e->down) {
        if (was_down) m_radio_move(e->x, e->y);                     /* every sample of a stroke (drag gestures) */
        else { was_down = 1; m_radio_touch(e->x, e->y); }
        t_touch = ms_now();
    } else {
        if (was_down) m_radio_release();
        was_down = 0;
    }
}
static int knob_main, knob_b, knob_a, knob_c;
void ui_knob_event(const struct o705_knob *k)
{
    if (k->id == O705_KNOB_MAIN) knob_main += k->delta;            /* tuning steps (the RT-core divided by dialdiv) */
    else if (k->id == O705_KNOB_AF) knob_b += k->delta;            /* DIAL-B counts */
    else if (k->id == O705_KNOB_PBT) knob_a += k->delta;           /* DIAL-A counts */
    else if (k->id == O705_KNOB_MULTI) knob_c += k->delta;         /* detents */
}

/* ------------------------------------------------------------------ MULTI, dial, knobs, keys */
void rad_ui_input(uint32_t t)
{
    if (pressed && !long_done && t - t_press >= (press_w >= 0 && press_w < ui_scr[ui_cur].n && ui_scr[ui_cur].w[press_w].hold == A_TUNE ? TUNE_HOLD_MS : LONG_MS)) { long_done = 1; t_rep = t; widget_act(press_w, req_x, req_y, 1); }   /* (v04: TUNE needs a 1 s hold) */
    else if (pressed && long_done && press_w >= 0 && t - t_rep >= 120u) {   /* the editor's - / + held (v04: the keyboard's DEL): auto-repeat */
        const struct uiw *w = &ui_scr[ui_cur].w[press_w];
        if (press_w < ui_scr[ui_cur].n && (w->tap == A_EDIT_INC || w->tap == A_EDIT_DEC || w->tap == A_KBD_DEL)) { t_rep = t; ui_action(w->tap, 0, 0); fresh = 1; }
    }
    stroke_poll(t);
    if (knob_main) {
        int steps = knob_main; knob_main = 0;
        if (!rad_overlay && rad_on) rad_tune_by(steps);             /* (the dial tunes on the home / SCOPE screens only) */
        else if (ui_cur == SC_PMR && rad_on) pmr_step(steps);   /* 20261218: the PMR screen: one channel a step (no free tuning) */
    }
    if (knob_b) { int a = knob_b; knob_b = 0; if (rad_on) { rad_knob(a); t_kfn = t; rad_knob_t = ms_stamp_of(t); rad_pop(kfn_pop()); } fresh = 1; }
    if (knob_a) { int a = knob_a; knob_a = 0; if (!rad_overlay && rad_on) { rad_pbt_knob(a); rad_pop(rad_pbt_fn ? 5 : 4); } fresh = 1; }   /* TWIN PBT: shift / width */
    if (knob_c) {                                                   /* MULTI: the selection of a list; elsewhere its pop-up (v24) */
        int a = knob_c;
        knob_c = 0;
        if (ui_cur == SC_BAND) { int d = a > 0 ? 1 : -1; for (int k = 0; k < (a > 0 ? a : -a); k++) rad_sel = xvtr_sheet_next(rad_sel, d); }   /* (20261218v30: + the TRV bands) */
        else if (ui_cur == SC_MENU) { int n = set_ngroups(); rad_sel = (rad_sel + a % n + n) % n; }
        else if (ui_cur == SC_GROUP) { int n = rad_menu_count(); if (n) { rad_sel = (rad_sel + a % n + n) % n; rad_menu_page = rad_sel / 5; } }
        else if (ui_cur == SC_EDIT) for (int k = 0; k < (a > 0 ? a : -a); k++) set_edit_step(a > 0 ? 1 : -1);   /* every detent */
        else if (ui_cur == SC_CHOICE) {                             /* the choice list: MULTI moves the selection (taken at once) */
            int n = rad_menu_count(), s2 = rad_sel + a;
            s2 = s2 < 0 ? 0 : s2 >= n ? n - 1 : s2;
            rad_sel = s2; rad_menu_page = s2 / 5; rad_menu_do(s2, 1);
        }
        else if (ui_cur == SC_MODE) rad_sel = (rad_sel + a % (MIF_NMODES + 1) + MIF_NMODES + 1) % (MIF_NMODES + 1);   /* (20261218: + the PMR tile; v97: the METER tile removed - M.SCOPE cycles the view screens) */
        else if (ui_cur == SC_PMR) pmr_step(a);                        /* 20261218: MULTI = the channel on the PMR screen */   /* 20261218: the pickers */
        else if (ui_cur == SC_FIL) rad_sel = (rad_sel + a % 3 + 3) % 3;
        else if (ui_cur == SC_DGMODE) { int nd = dgv_ntiles(); rad_sel = (rad_sel + a % nd + nd) % nd; }   /* (20261218: every decoder, paged 10 a page) */
        else if (ui_cur == SC_DGSUB) rad_sel = (rad_sel + a % 12 + 12) % 12;   /* v27: the 12 Q65 period / submodes */   /* 20261218: the decoder picker (7 decoders) */
        else if (ui_cur == SC_FUNC) rad_sel = (rad_sel + a % RAD_FN_N + RAD_FN_N) % RAD_FN_N;   /* v24: the FUNCTION tile selection */
        else if (aprsv_knob(a)) { }                                 /* 20261218: MULTI on the map = zoom */
        else if (ui_cur == ui_home || ui_cur == SC_SCOPE || ui_is_home(ui_cur)) { if (rad_mpop) rad_mpop_turn(a); else rad_multi_tune(a); }   /* v02: pop-up open = its value; closed = tune by the MULTI step (a turn never opens it) */
        else rad_say("MULTI: nothing to set on this screen");
        fresh = 1;
    }
    if (rad_mpop && (int32_t)(ms_now() - rad_mpop_t) >= MPOP_IDLE_MS) { rad_mpop_timeouts++; rad_mpop_close(); }   /* v02: here too (every pass, not only when drawing) */
    if (rad_kfn != RAD_KF_AF && t - t_kfn >= KFN_IDLE_MS) { rad_kfn = RAD_KF_AF; fresh = 1; }
}

/* ------------------------------------------------------------------ meters (m_meter.h): every needle integrated at a fixed 100 Hz */
int rad_meter_sel = MT_S, rad_meter_style, rad_meter_dyn = MDYN_ANALOG, rad_pep;
/* 20261216v05 (owner, radio v04: the S-meter did not switch to the power meter): the meter SHOWN - while transmitting (EV_TX_STATE 2) the
 * S-meter choice shows Po (ICOM's behaviour), any other choice its own TX meter; back to S at the un-key. rad_meter_sel (the operator's
 * choice) is never changed for it: every drawing / text path reads this. */
int rad_meter_shown(void) { return rad_tx_st == 2 && rad_meter_sel == MT_S ? MT_PO : rad_meter_sel; }
int32_t rad_mval[MT_N];                     /* readings of the meters that have no live source here (the transmit meters: tests only) */
int rad_needle_pm[MT_N];                    /* needle positions per mille (tests) */
static struct needle ndl[MT_N];
static uint32_t t_phys, t_pep; static int32_t pep_val;
static int32_t meter_reading(int m)
{
    if (m == MT_S) return rad_s_scale();                           /* calibrated dBm (IARU R1) on the S scale */
    if (m == MT_VD) return rad_mval[MT_VD] ? rad_mval[MT_VD] : (int32_t)rad_supply_mv(0);       /* "Vin": the DC jack, on the pack alone "Vbat" (20261222v94) */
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
    (void)t_vd;                                                     /* (Vin / Vd: EV_POWER, every 2 s from the RT-core) */
    n = (int)((t - t_phys) / 10u);
    if (n > 20) { n = 20; t_phys = t - 200u; }                     /* after a long stall: at most 0.2 s caught up */
    for (int k = 0; k < n; k++) {
        for (int m = 0; m < MT_N; m++) needle_step(&ndl[m], meter_pos(m, meter_reading(m)), rad_meter_dyn);
        if (ui_cur == SC_METER) { int m = rad_meter_shown(); am_physics(m, meter_pos(m, meter_reading(m))); }   /* 20261222v95: the METER screen's own movement (ameter.c) */
        t_phys += 10u;
    }
    for (int m = 0; m < MT_N; m++) rad_needle_pm[m] = (int)(((int64_t)ndl[m].th * 1000) >> 16);
}
int32_t rad_needle_q16(int m) { return ndl[m].th; }
void rad_meter_value_text(char *o, int cap) { rad_meter_text_of(rad_meter_shown(), o, cap); }
void rad_meter_text_of(int m, char *o, int cap)     /* (20261222v95: any meter's text - the METER screen's TX line - not only the one shown) */
{
    int32_t v = meter_reading(m);
    switch (m) {
    case MT_PO:   snprintf_(o, cap, "Po %d.%dW%s", v / 10, v % 10, rad_pep ? " PEP" : ""); return;
    case MT_SWR:  snprintf_(o, cap, "SWR %d.%d", v / 10, v % 10); return;
    case MT_ALC:  snprintf_(o, cap, "ALC %d%%", v); return;
    case MT_COMP: snprintf_(o, cap, "COMP %ddB", v); return;
    case MT_ID:   snprintf_(o, cap, "Id %d.%02dA", v / 1000, v % 1000 / 10); return;
    case MT_VD: { int bat_ = 0; if (!rad_mval[MT_VD]) rad_supply_mv(&bat_); snprintf_(o, cap, "%s %d.%dV", bat_ ? "Vbat" : "Vin", v / 1000, v % 1000 / 100); } return;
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
    return rad_scope_clip >= 0 ? rad_scope_clip : 0;                /* (the built-in IF-DSP 24B has no left-edge junk: 21A / 21B did) */
}
static int sc_med16 = -1;
int rad_scope_txpk16 = -1;                  /* v23: the transmit monitor's peak bin x 16 (fast attack, slow decay; -1 = not transmitting) */
int rad_scope_txmed16 = -1;                 /* 20261216v05: the transmit frames' median bin x 16 (smoothed 1/4; -1 = not transmitting) */
int rad_scope_rxfloor(void) { return sc_med16 < 0 ? -1 : sc_med16 / 16 - 12 + 2 * rad_scope_ref; }   /* (tests: the receive floor, kept over a transmission) */
static int scope_prepare(uint8_t *bins, unsigned fl)
{
    static uint16_t h[256];
    int clip = clip_bins(), med = 0, n = 0, half = (MIF_SCOPE_BINS - clip) / 2;
    if ((fl & 8u) || rad_tx_st == 2) {      /* 20261216v05 (owner, radio v04 keyed in 3D: the scope turned all red): EVERY frame while
                                             * transmitting gets the transmit scale, flagged or not (a frame without bit 3 - the wide spans' FPGA
                                             * path / one in flight at the key - took the receiver's median floor: all bins far above the top);
                                             * the receiver's median (sc_med16) is not touched, so its floor is the same again after the un-key.
                                             * v23: a TRANSMIT monitor frame (IF-DSP flag bit 3): its own scale. The receiver's rule (the floor
                                             * 6 dB under the median) put the floor at bin ~0 - the transmit output has no noise - and the
                                             * whole trace far above the top: a white screen (radio v22). Now the peak sits 10 dB under the
                                             * top of the range, smoothed (instant attack, -0.5 dB a frame decay); REF moves it as in receive;
                                             * the receiver's median is not touched (its floor is right again after the un-key). */
        int pk = 237;                       /* v03: at least the SSB PEP ceiling's bin (IF-DSP scope.inc sct_tx: |z| 0.2645 shows at bin 237): a
                                             * silent key (no audio: only the -77 dBc residue) is no longer scaled up to 10 dB under the top
                                             * (radio v02: pressing PTT turned the 3D surface yellow / red); a full-drive tone still sits ~10 dB
                                             * under the top */
        int fl_med;
        if (!(fl & 8u)) pk = 0;             /* 20261216v05: an unflagged frame while transmitting (below): its own peak, no SSB ceiling */
        memset(h, 0, sizeof h);
        for (int i = clip; i < MIF_SCOPE_BINS; i++) { if (bins[i] > pk) pk = bins[i]; h[bins[i]]++; }
        while (med < 255 && n + h[med] <= half) n += h[med++];
        rad_scope_txpk16 = rad_scope_txpk16 < 0 || pk * 16 >= rad_scope_txpk16 ? pk * 16 : rad_scope_txpk16 - 16;   /* (v03: >= - at the 237 floor it no longer swings 236 / 237) */
        rad_scope_txmed16 = rad_scope_txmed16 < 0 ? med * 16 : rad_scope_txmed16 + (med * 16 - rad_scope_txmed16) / 4;
        rad_scope_floor = rad_scope_txpk16 / 16 + 20 - 2 * rad_range_db() + 2 * rad_scope_ref;   /* 0.5 dB a bin unit: peak = top - 10 dB */
        fl_med = rad_scope_txmed16 / 16 + 6 + 2 * rad_scope_ref;   /* 20261216v05: never under 3 dB above the frame's median (smoothed): at
                                                                    * least half the bins sit on the floor colour, whatever the loop-back level */
        if (rad_scope_floor < fl_med) rad_scope_floor = fl_med;
        return rad_scope_floor;
    }
    rad_scope_txpk16 = -1; rad_scope_txmed16 = -1;
    memset(h, 0, sizeof h);
    for (int i = clip; i < MIF_SCOPE_BINS; i++) h[bins[i]]++;
    while (med < 255 && n + h[med] <= half) n += h[med++];
    for (int i = 0; i < clip; i++) bins[i] = (uint8_t)med;
    { int dm = med * 16 - sc_med16;                                  /* 20261219v11: rounded away from 0 - it reaches the median exactly (truncated, it
                                                                     * stopped up to 7/16 short, where depended on how many frames the main loop took:
                                                                     * the floor - and a steady 3D picture - differed by a bin unit between builds) */
      sc_med16 = sc_med16 < 0 ? med * 16 : sc_med16 + (dm > 0 ? dm + 7 : dm - 7) / 8; }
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
    else if (ui_cur == SC_MODE) snprintf_(rt[0], sizeof rt[0], "MODE  tap = take");             /* 20261218: the pickers of home screen B */
    else if (ui_cur == SC_FIL) snprintf_(rt[0], sizeof rt[0], "FILTER  tap = take");
    else if (ui_cur == SC_DGMODE) snprintf_(rt[0], sizeof rt[0], "DECODER  tap = take");
    else if (ui_cur == SC_DGSUB) snprintf_(rt[0], sizeof rt[0], "Q65  tap = take");
    else if (ui_cur == SC_PMR) {                                    /* 20261218: "PMR CH 5 446.05625 MHz", the tone, RX / BUSY / TX + SQL + SCAN */
        char a[24], c[28], d[12], e[12], f[12];
        pmr_bind(0, a, sizeof a); pmr_bind(1, c, sizeof c); snprintf_(rt[0], sizeof rt[0], "PMR %s %s", a, c);
        pmr_bind(2, rt[1], sizeof rt[1]);
        pmr_bind(3, d, sizeof d); pmr_bind(4, e, sizeof e); pmr_bind(5, f, sizeof f); snprintf_(rt[2], sizeof rt[2], "%s %s %s", d, e, f);
    }
    else if (ui_cur == SC_MOTION) {                                 /* 20261220: "MOTION 50 Hz", "Pitch +1.2 Roll -0.4", X / Y / Z, STILL, tilt */
        char a[24], c[24];
        motion_bind(0, b, sizeof b); snprintf_(rt[0], sizeof rt[0], "MOTION %s", b);
        motion_bind(1, a, sizeof a); motion_bind(2, c, sizeof c); snprintf_(rt[1], sizeof rt[1], "%s %s", a, c);
        motion_bind(7, rt[2], sizeof rt[2]); motion_bind(3, rt[3], sizeof rt[3]); motion_bind(4, rt[4], sizeof rt[4]);
        return;
    }
    else if (ui_cur == SC_GPS) {                                    /* 20261220: "GPS 3D fix 20/30" + the info rows + the selected satellite */
        gnssv_bind(0, b, sizeof b); snprintf_(rt[0], sizeof rt[0], "GPS %s", b);
        for (int r = 1; r <= 7; r++) gnssv_bind(r, rt[r], sizeof rt[r]);
        gnssv_bind(12, rt[8], sizeof rt[8]);
        return;
    }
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
            snprintf_(rt[k + 1], sizeof rt[k + 1], "%s %s", rad_menu_item(i), rad_menu_cur(i) ? "*" : v);   /* (v08: "*" = the current value, drawn accent + bold) */
        }
        return;
    } else if (ui_cur == SC_EDIT) {
        char n[48], v[48], h[64];
        set_edit_texts(n, v, h, 48);
        snprintf_(rt[0], sizeof rt[0], "EDIT %s", n);
        snprintf_(rt[1], sizeof rt[1], "%s", v);
        snprintf_(rt[2], sizeof rt[2], "%s", h);
        return;
    } else if (ui_cur == SC_KBD) {                                  /* v04: the keyboard: the field, the text (masked as shown), n/max,
                                                                       the 26 key labels, the SHIFT / 123 / SHOW keys' labels */
        char n[48], v[48], h[64], sh[8], pg[8], so[8];
        set_edit_texts(n, v, h, 48);
        snprintf_(rt[0], sizeof rt[0], "KBD %s", n);
        snprintf_(rt[1], sizeof rt[1], "%s", v);
        snprintf_(rt[2], sizeof rt[2], "%s", h);
        for (int k = 0; k < 26; k++) { kbd_bind(B_KBD_KEY, k, b, sizeof b); rt[3][k] = b[0] ? b[0] : ' '; }
        rt[3][26] = 0;
        kbd_bind(B_KBD_SHIFT, 0, sh, sizeof sh); kbd_bind(B_KBD_PAGE, 0, pg, sizeof pg); kbd_bind(B_KBD_SHOW, 0, so, sizeof so);
        snprintf_(rt[4], sizeof rt[4], "%s %s %s", sh, pg, so);
        { volatile char *w = v; for (unsigned i = 0; i < sizeof v; i++) w[i] = 0; }   /* (the text, if shown, not left on the stack) */
        return;
    } else if (!rad_on) snprintf_(rt[0], sizeof rt[0], "RADIO off - touch a key to start");
    else {
        static const char agcc[4] = { 'O', 'F', 'M', 'S' };
        snprintf_(rt[0], sizeof rt[0], "%c %-4s %s FIL%d AGC-%c%s%s%s%s%s RX", rad_vfo ? 'B' : 'A', xvtr_act >= 0 ? ui_xv[xvtr_act].name : rad_band >= 0 ? rad_bands[rad_band].name : "--",
                  rad_mname[rad_mode], rad_fil, agcc[rad_agc & 3], rfp_preamp() ? " PRE" : "", rfp_att() ? " ATT" : "", rad_nb ? " NB" : "", rad_nr ? " NR" : "",
                  rad_muted ? " MUTE" : "");
    }
    if (ui_cur == SC_MENU) return;
    if (rad_on && ui_cur != SC_PMR) rad_freq_groups(rad_disp_hz(), rt[1], sizeof rt[1]);   /* (PMR: rows 1 / 2 its own, above) */   /* (20261218: as the screen shows it, 1 Hz in groups of three) */
    if (ui_cur != SC_PMR) { ui_bind_text(B_SCOPE_HDR, 1, b, sizeof b); snprintf_(rt[2], sizeof rt[2], "%s", b); }   /* row 2: the scope header */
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
        for (int i = 0; i < s->n && n < LCD_COLS; i++) if (s->w[i].type == W_KEY) {
            char kb[24] = "";                                       /* (20261218: a value chip has no text: its value) */
            if (!s->w[i].text[0] && s->w[i].bind > B_TEXT) ui_bind_text(s->w[i].bind, s->w[i].barg, kb, sizeof kb);
            n += snprintf_(rt[3] + n, LCD_COLS + 1 - n, "%s%s%s", n ? " " : "", s->w[i].text, kb);
        }
    }
    ui_bind_text(B_INFO, 0, b, sizeof b); snprintf_(rt[5], sizeof rt[5], "%s", rad_on || rad_msg[0] ? b : "");
    if (ui_cur == SC_METER) { ui_bind_text(B_METER_LINE, 0, b, sizeof b); snprintf_(rt[5], sizeof rt[5], "%s", b); }   /* 20261222v95: row 5 = the METER screen's bottom line */
    {
        const struct meter_def *d = &meter_defs[rad_meter_shown()]; int n = snprintf_(b, sizeof b, "%s ", d->name);
        for (int k = 0; k < d->nt; k++) n += snprintf_(b + n, (int)sizeof b - n, "%s ", d->tl[k]);
        snprintf_(rt[6], sizeof rt[6], "%s", b);
    }
    {
        char m[24], kl[48];
        rad_meter_value_text(m, sizeof m);
        snprintf_(kl, sizeof kl, "%cAF %d %cRF %d %cSQL %d", rad_kfn == RAD_KF_AF ? '>' : ' ', rad_af, rad_kfn == RAD_KF_RF ? '>' : ' ', rad_rf, rad_kfn == RAD_KF_SQL ? '>' : ' ', rad_sql);
        snprintf_(rt[8], sizeof rt[8], "%s%s %s", rad_meter_shown() != MT_S ? "Meter " : rad_dbm ? "" : "S-meter ", m, kl);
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
    static uint32_t psig; static int pmp;
    struct uiscr *p;
    char v[40], nm[40];
    uint32_t sg;
    int x0 = LCD_W, y0 = LCD_H, x1 = 0, y1 = 0;
    int age = (int32_t)(t - rad_pop_t);                             /* (signed: the popup may be newer than this pass's t) */
    if (rad_mpop && (int32_t)(ms_now() - rad_mpop_t) >= MPOP_IDLE_MS) { rad_mpop_timeouts++; rad_mpop_close(); }   /* v24: the MULTI pop-up closes after MPOP_IDLE_MS (v03: 1.5 s) without MULTI (v02: the clock read here, not the pass start) */
    p = &ui_scr[rad_mpop ? SC_MPOP : SC_POPUP];                     /* v24: the MULTI pop-up first (MPOP.LAY), else the knob popup */
    if (rad_mpop != pmp) { if (gfx_overlay_on()) gfx_overlay_off(); psig = 0; pmp = rad_mpop; }   /* (another rectangle) */
    if ((!rad_mpop && (!rad_pop_kind || !rad_pop_t || age >= 1800)) || !rad_view_can || !p->n) {
        if (gfx_overlay_on()) gfx_overlay_off();
        if (rad_pop_kind && age >= 1800) rad_pop_kind = 0;
        psig = 0;
        return;
    }
    if (rad_mpop) {                                                 /* v24: the rows' texts and the selection */
        sg = 0x9E3779B9u ^ (uint32_t)rad_mpop_sel() * 2654435761u ^ (uint32_t)rad_theme << 24 ^ (uint32_t)ui_cur << 16;
        for (int r = 0; r < rad_mpop_rows(); r++) { rad_mpop_row(r, nm, v, sizeof v); for (const char *q = v; *q; q++) sg = (sg ^ (uint8_t)*q) * 16777619u; }
    } else {
        ui_bind_text(B_POP_VALUE, 0, v, sizeof v); ui_bind_text(B_POP_NAME, 0, nm, sizeof nm);
        sg = (uint32_t)rad_pop_kind * 2654435761u ^ (uint32_t)rad_theme << 24;
        for (const char *q = v; *q; q++) sg = (sg ^ (uint8_t)*q) * 16777619u;
    }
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
            int floor = scope_prepare(bins, fl), draw = t - t_sdraw >= rad_scope_us * 3u / 2000u;   /* drawing takes at most 2/3 of the time */
            memcpy(rad_scope_bins, bins, sizeof bins); rad_scope_frames++;
            if (draw) t_sdraw = t;
            ui_view_scope_frame(bins, floor, draw);
        }
        else ui_view_scope_idle();                                  /* 20261219v14: the next strip of a 3D surface between frames (view.c) */
    }
    if (rad_on && t - t_mdraw >= (ui_cur == SC_METER ? 20u : 33u)) { t_mdraw = t; ui_view_meter(0); }   /* the needle / bar: 30 times a second; 20261222v96 (owner): the METER screen 50 (a move <= ~0.8 ms on the radio) */
    popup_draw(t);                                                  /* the knob popup: live while the knob turns */
    if (!fresh && t - t_draw < 120u) return;
    t_draw = t; fresh = 0;
    for (int i = 0; i < s->n; i++) {                                /* each widget whose content changed: drawn, then shown in one copy */
        struct uiw *w = &s->w[i]; uint32_t s0 = w->sig;
        ui_draw_widget(w, 0);
        if (w->sig != s0 && rad_view_can && w->type != W_METER && w->type != W_NEEDLE && w->type != W_SCOPE && w->type != W_AMETER) gfx_present(w->x, w->y, w->w, w->h);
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
