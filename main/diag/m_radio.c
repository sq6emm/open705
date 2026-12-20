/* open705 diagnostic firmware 0.8 - module RADIO, control part: receiver actions, start / stop, ADC priming, RADIO.CFG, console
 * (main/diag/M_RADIO.md). Its operator UI (page, touch, knobs, band grid, menu) is m_radio_ui.c (docs/UI_DESIGN.md phase 1); the two
 * share m_radio_int.h. Below: the description of 0.7, still valid for everything but the page layout.
 *
 * LCD page RADIO (number INPUTS + 5, outside the NEXT PAGE cycle; entered by `radio on` / `page radio`): big frequency,
 * band / mode / filter / step, S-meter bar (8 polls a second), AF + MUTE, PRE / ATT, twelve touch buttons. Main dial =
 * tuning by the step (10 Hz / 100 Hz / 1 kHz / 10 kHz: STEP button or MULTI push), encoder DIAL-B = AF, AF/RF-SQL push =
 * MUTE. Band up / down over the list 630 m .. 70 cm with the last frequency / mode / filter of each band kept in RAM.
 * Console: `radio on [Hz|MHz] [mode] | off | status | cfg | freq | band | mode | fil | step | af | mute | unmute | pre | att`.
 * Power-on start from \OPEN705\RADIO.CFG (autostart=1), optionally with an own FPGA bitstream accepted by its CRC.
 *
 * RECEIVE ONLY. Everything goes through the receiver module (m_ifdsp.c, mif_*: its receive guard is the only way a word
 * reaches the IF-DSP), the receive path (rf_path.c, rfp_*: receive frames only) and m_boot.c (FPGA source). This file has
 * no transmit function and calls none: the PTT / TX element of the page only says "TX disabled".
 * Inputs reuse the panel code of test `knobs` / page INPUTS (t_sub.c knobs_*, sub_keys): the encoder lines and the main
 * dial counter are opened while the page is shown with the receiver on (their pull-ups are on the switched 3R3V, which
 * the receiver holds) and closed when the page is left. */
#include "diag.h"
#include "lcd.h"
#include "subcpu.h"
#include "m_ifdsp.h"
#include "m_boot.h"
#include "m_radio.h"
#include "m_radio_int.h"
#include "m_meter.h"                    /* needle model of the meters: step-response self test, presets */
#include "m_ui.h"                       /* the screens: layouts, themes (0.8I) */
#include "rails.h"
#include "fatfs/ff.h"
#include "fsg.h"

int  sub_keys(unsigned *word);              /* t_sub.c: the key bitmap of the sub-CPU (as page INPUTS) */
void knobs_open(void); void knobs_close(void); unsigned knobs_enc(void); int knobs_dial(void);

#define CFG_PATH "/OPEN705/RADIO.CFG"
/* ---- state (m_radio_int.h; read by the UI and the tests) */
int  rad_on, rad_page_shown, rad_knobs, rad_tx_presses, rad_auto_done, rad_band = -1, rad_primed, rad_raw0_retries;
uint32_t rad_hz = 7074000u;
int  rad_mode = MIF_USB, rad_fil = 2, rad_step = 100, rad_af = 10, rad_muted;
int  rad_vfo, rad_agc = MIF_AGC_MID, rad_rf = 255, rad_sql, rad_nb, rad_nr, rad_kfn;
struct rad_vfo rad_other = { 7074000u, MIF_USB, 2 };
int  rad_scope, rad_span, rad_scope_rate = 2;
int  rad_width, rad_shift, rad_pbt_fn;
int  rad_night, rad_bl = 60, rad_aflimit = 255, rad_dialdiv = 1, rad_meter_hz = 8, rad_keys_on = 1;
char rad_msg[41]; uint32_t rad_msg_t;
struct mif_meter rad_meter; int rad_meter_r = MIF_E_OFF; uint32_t rad_t_start;

/* ---- the band list (owner 2026-12-08: 630 m is the lowest band; IARU region 1 edges) */
const struct rad_band rad_bands[RAD_NBAND] = {
    { "630m",   472000u,    479000u,    474200u, MIF_USB }, { "160m",  1810000u,   2000000u,   1850000u, MIF_LSB },
    { "80m",   3500000u,   3800000u,   3700000u, MIF_LSB }, { "60m",   5351500u,   5366500u,   5357000u, MIF_USB },
    { "40m",   7000000u,   7200000u,   7100000u, MIF_LSB }, { "30m",  10100000u,  10150000u,  10136000u, MIF_USB },
    { "20m",  14000000u,  14350000u,  14200000u, MIF_USB }, { "17m",  18068000u,  18168000u,  18130000u, MIF_USB },
    { "15m",  21000000u,  21450000u,  21200000u, MIF_USB }, { "12m",  24890000u,  24990000u,  24940000u, MIF_USB },
    { "10m",  28000000u,  29700000u,  28500000u, MIF_USB }, { "6m",   50000000u,  52000000u,  50150000u, MIF_USB },
    { "4m",   70000000u,  70500000u,  70200000u, MIF_USB }, { "2m",  144000000u, 146000000u, 145500000u, MIF_FM },
    { "70cm", 430000000u, 440000000u, 433500000u, MIF_FM },
};
#define NBAND RAD_NBAND
#define bands rad_bands
/* band stack registers, RAM only: 3 per band, preset to the phone / data (FT8) / CW parts of the band; the register in use keeps the
 * last setting of the band (BAND = grid; the band in use tapped again = its next register) */
struct rad_vfo rad_stack[RAD_NBAND][RAD_NSTACK];
int rad_stack_pos[RAD_NBAND];
static const uint32_t stk_data[RAD_NBAND] = { 474200u, 1840000u, 3573000u, 5357000u, 7074000u, 10136000u, 14074000u, 18100000u, 21074000u,
                                              24915000u, 28074000u, 50313000u, 70154000u, 144174000u, 432174000u };
static const uint32_t stk_cw[RAD_NBAND] = { 475000u, 1830000u, 3530000u, 5352000u, 7030000u, 10116000u, 14030000u, 18080000u, 21030000u,
                                            24900000u, 28030000u, 50090000u, 70030000u, 144050000u, 432050000u };
static void stack_init(void)
{
    for (int b = 0; b < RAD_NBAND; b++) {
        rad_stack[b][0].hz = rad_bands[b].def; rad_stack[b][0].mode = rad_bands[b].mode; rad_stack[b][0].fil = 2;
        rad_stack[b][1].hz = stk_data[b]; rad_stack[b][1].mode = MIF_USB; rad_stack[b][1].fil = 2;
        rad_stack[b][2].hz = stk_cw[b]; rad_stack[b][2].mode = MIF_CW; rad_stack[b][2].fil = 2;
        rad_stack_pos[b] = 0;
    }
}

static const uint8_t cycle[5] = { MIF_LSB, MIF_USB, MIF_CW, MIF_AM, MIF_FM };
const char *const rad_mname[MIF_NMODES] = { "LSB", "USB", "CW", "CW-R", "RTTY", "RTTY-R", "AM", "FM", "WFM", "DV" };

/* ---- RADIO.CFG */
static struct {
    int autostart, runall, af, mute, fil, step, dialdiv, mode, found, usbaf, meter, keys, adcprime, restart, night, bl, aflimit, agc, meterdyn, meterstyle, pep, smeterdbm, scope3d, home, uiset;   /* night = the theme 0..3 */
    uint32_t hz, fpgacrc, dspcrc;
    char fpga[64], dsp[64];
} cfg = { 0, 1, 10, 0, 2, 100, 1, MIF_USB, 0, 1, 8, 1, 1, 1, 0, 60, 255, MIF_AGC_MID, MDYN_ANALOG, 0, 0, 0, 0, 0, 1, 7074000u, 0, 0, "", "" };

static uint8_t auto_armed;
static uint32_t t_meter, t_shown, t_retune, n_retune;
extern uint32_t rad_n_keyreq;
static int id_tries;
static uint32_t t_raw0, t_post; static uint8_t raw0_done, restarting, in_auto, post_due;
/* RADIO's own PWRS reference (DIAG07G). The RX ADC's supply 1R8VA comes from IC417 (LP5907, EN tied to IN) on 3R3V (SM p82),
 * and 3R3V is IC41's DC-DC, enabled by PWRS (block diagram SM p76): every PWRS off loses the ADC set-up ICOM's DSP wrote at the
 * priming. So RADIO holds PWRS from its start (priming included) through its own restarts and gives it back only when it ends
 * (`radio off`, OFF button, a line that ends it, power off). The receiver / RF path keep their own references as before. */
static uint8_t rail_held;
static void hold_rails(void) { if (!rail_held && rails_get()) rail_held = 1; }
static void release_rails(void) { if (rail_held) { rail_held = 0; rails_put(); } }


int ui_radio_page(void) { return ui_inputs_page() + 5; }   /* GPS + 1, POWER + 2, TX + 3, AUDIO + 4: ui.c */

/* ------------------------------------------------------------------ helpers */
int rad_band_of(uint32_t hz) { for (int i = 0; i < NBAND; i++) if (hz >= bands[i].lo && hz <= bands[i].hi) return i; return -1; }
#define band_of rad_band_of
const char *rad_step_text(int st)
{
    return st == 10 ? "10 Hz" : st == 100 ? "100 Hz" : st == 1000 ? "1 kHz" : st == 10000 ? "10 kHz" : st == 100000 ? "100 kHz" : "1 MHz";
}
#define step_text rad_step_text
void rad_freq_text(uint32_t hz, char *o, int cap) { snprintf_(o, cap, "%u.%03u.%03u", hz / 1000000u, hz / 1000u % 1000u, hz % 1000u); }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int word_is(const char *a, const char *b) { while (*a && *b && lower(*a) == lower(*b)) { a++; b++; } return !*a && !*b; }
static int mode_of(const char *s)
{
    for (int i = 0; i < 5; i++) if (word_is(s, rad_mname[cycle[i]])) return cycle[i];
    return -1;
}
/* "7074000" = Hz, "7.074" / "145.5" = MHz; 0 = ok */
static int parse_freq(const char *s, uint32_t *hz)
{
    uint32_t ip = 0, fp = 0, scale = 1000000u; int dot = 0, n = 0;
    if (!s || !*s) return -1;
    for (; *s; s++) {
        if (*s == '.' || *s == ',') { if (dot++) return -1; continue; }
        if (*s < '0' || *s > '9') return -1;
        if (!dot) { if (++n > 9) return -1; ip = ip * 10u + (uint32_t)(*s - '0'); }     /* <= 9 integer digits: no wrap */
        else if (scale > 1u) { scale /= 10u; fp += (uint32_t)(*s - '0') * scale; }
    }
    if (dot) { if (ip > 4294u) return -1; *hz = ip * 1000000u + fp; }
    else *hz = ip;
    return *hz < MIF_F_MIN || *hz > MIF_F_MAX ? -1 : 0;
}
static int num(const char *s, int lo, int hi, int *v)
{
    int x = 0, n = 0;
    if (!s || !*s) return 0;
    for (; *s; s++) { if (*s < '0' || *s > '9' || ++n > 9) return 0; x = x * 10 + (*s - '0'); }
    if (x < lo || x > hi) return 0;
    *v = x; return 1;
}
void rad_say(const char *fmt, ...)          /* the page's message line (5 s) + log */
{
    va_list ap;
    va_start(ap, fmt); vsnprintf_(rad_msg, sizeof rad_msg, fmt, ap); va_end(ap);
    rad_msg_t = ms_now();
    log_printf("radio: %s", rad_msg);
}
#define say rad_say

/* ------------------------------------------------------------------ receiver actions (all through mif_* / rfp_*) */
void rad_pbt_reset(void);
static uint8_t switching;                   /* band_go between its mode and frequency change: the band left keeps its memory */
static void note_band(void)
{
    int b = band_of(rad_hz);
    rad_band = b;
    if (b >= 0 && !switching) { struct rad_vfo *v = &rad_stack[b][rad_stack_pos[b]]; v->hz = rad_hz; v->mode = (uint8_t)rad_mode; v->fil = (uint8_t)rad_fil; }
}
static void span_check(void);
int rad_set_freq(uint32_t hz)
{
    int r;
    if (hz < MIF_F_MIN) hz = MIF_F_MIN;
    if (hz > MIF_F_MAX) hz = MIF_F_MAX;
    r = mif_set_freq(hz);
    if (r != MIF_OK) { say("retune to %u Hz failed (%d)", hz, r); return r; }
    rad_hz = hz; note_band();
    if (mif_held()) say("HELD: PLL not locked at %u Hz", hz); else rad_msg[0] = 0;
    span_check();
    return r;
}
#define set_freq rad_set_freq
void rad_tune_by(int steps)
{
    uint32_t st = (uint32_t)rad_step, f = rad_hz, base = f - f % st;
    int64_t nf;
    if (steps > 0) nf = (int64_t)base + (int64_t)steps * st;
    else nf = (int64_t)(f % st ? base : f) + (int64_t)(steps + (f % st ? 1 : 0)) * st;
    if (nf < (int64_t)MIF_F_MIN) nf = MIF_F_MIN;
    if (nf > (int64_t)MIF_F_MAX) nf = MIF_F_MAX;
    if ((uint32_t)nf != rad_hz) set_freq((uint32_t)nf);
}
static int set_mode(int mode, int fil)
{
    int r;
    if (mode != rad_mode || fil) rad_pbt_reset();       /* (the builder goes back to the filter's edges) */
    r = mif_set_mode(mode, fil);
    if (r != MIF_OK) { say("mode change failed (%d)", r); return r; }
    rad_mode = mode; if (fil) rad_fil = fil;
    note_band();
    return r;
}
void rad_mode_next(void)
{
    rad_pbt_reset();
    int i = 0;
    while (i < 5 && cycle[i] != rad_mode) i++;
    set_mode(cycle[i < 5 ? (i + 1) % 5 : 0], 0);
}
void rad_fil_next(void)
{
    rad_pbt_reset();
    int f = rad_fil % 3 + 1;
    if (mif_set_filter(f) == MIF_OK) { rad_fil = f; note_band(); } else say("filter change failed");
}
void rad_step_next(void) { rad_step = rad_step >= 10000 ? 10 : rad_step * 10; }
static int set_mode(int mode, int fil);
static void goto_reg(int b)                 /* band b, its stack register in use */
{
    const struct rad_vfo *v = &rad_stack[b][rad_stack_pos[b]];
    switching = 1;
    if (v->mode != rad_mode || v->fil != rad_fil) set_mode(v->mode, v->fil);
    switching = 0;
    set_freq(v->hz);
}
void rad_band_pick(int b)
{
    int cur = band_of(rad_hz);
    if (b < 0 || b >= NBAND || !rad_on) return;
    if (cur >= 0) note_band();
    if (b == cur) rad_stack_pos[b] = (rad_stack_pos[b] + 1) % RAD_NSTACK;     /* the band in use: its next register */
    goto_reg(b);
    say("%s register %d/%d", bands[b].name, rad_stack_pos[b] + 1, RAD_NSTACK);
}
void rad_band_go(int dir)
{
    int cur = band_of(rad_hz), b;
    if (cur >= 0) { note_band(); b = (cur + dir + NBAND) % NBAND; }
    else if (dir > 0) { b = 0; while (b < NBAND && bands[b].lo <= rad_hz) b++; if (b == NBAND) b = 0; }
    else { b = NBAND - 1; while (b >= 0 && bands[b].hi >= rad_hz) b--; if (b < 0) b = NBAND - 1; }
    goto_reg(b);
}
void rad_set_af(int af)
{
    if (af < 0) af = 0;
    if (af > rad_aflimit) af = rad_aflimit;
    rad_af = af;
    if (!rad_muted && mif_set_af((unsigned)af) != MIF_OK) say("AF not set");
}
void rad_set_mute(int on)
{
    int r;
    if (on) r = mif_set_af(0) | mif_audio_gate(1);                     /* AF 0 AND the AF gate closed; no receiver hold: the S-meter goes on */
    else r = mif_set_af((unsigned)rad_af) | mif_audio_gate(0);
    if (r != MIF_OK) { say("MUTE %s: receiver did not take the words (%d)", on ? "on" : "off", r); return; }
    rad_muted = on;
    log_printf("radio: MUTE %s", on ? "on" : "off");
}
void rad_pre_toggle(void)
{
    if (rfp_set_preamp(rfp_preamp() ? 0 : 1)) say("PRE: RF front end not up (%s)", rfp_error());
}
void rad_att_toggle(void)
{
    if (rfp_set_att(!rfp_att())) say("ATT: RF front end not up (%s)", rfp_error());
}
void rad_tx_pressed(void)
{
    rad_tx_presses++;
    say("TX disabled (receive only)");
    ui_status("TX disabled - this firmware does not transmit");
}

/* ---- phase 1 of docs/UI_DESIGN.md: AGC, RF gain, squelch, NB / NR, VFO A/B, the AF/RF-SQL knob, backlight (all receive) */
void rad_agc_next(void)                     /* FAST -> MID -> SLOW -> OFF -> FAST */
{
    int n = rad_agc == MIF_AGC_FAST ? MIF_AGC_MID : rad_agc == MIF_AGC_MID ? MIF_AGC_SLOW : rad_agc == MIF_AGC_SLOW ? MIF_AGC_OFF : MIF_AGC_FAST;
    if (mif_set_agc(n, -1) == MIF_OK) rad_agc = n; else say("AGC not set");
}
void rad_agc_set_off(void) { if (mif_set_agc(MIF_AGC_OFF, -1) == MIF_OK) rad_agc = MIF_AGC_OFF; }
void rad_set_rf(int rf)
{
    rf = rf < 0 ? 0 : rf > 255 ? 255 : rf;
    if (mif_set_rf((unsigned)rf) == MIF_OK) rad_rf = rf; else say("RF gain not set");
}
void rad_set_sql(int sql)
{
    sql = sql < 0 ? 0 : sql > 255 ? 255 : sql;
    if (mif_set_squelch((unsigned)sql, 0) == MIF_OK) rad_sql = sql; else say("squelch not set");
}
void rad_knob(int counts)                   /* DIAL-B: AF 1 per count; RF / SQL 4 per count */
{
    if (rad_kfn == RAD_KF_RF) rad_set_rf(rad_rf + 4 * counts);
    else if (rad_kfn == RAD_KF_SQL) rad_set_sql(rad_sql + 4 * counts);
    else rad_set_af(rad_af + counts);
}
void rad_nb_toggle(void) { if (mif_set_nb(!rad_nb, -1) == MIF_OK) rad_nb = !rad_nb; else say("NB not set"); }
void rad_nr_toggle(void) { if (mif_set_nr(!rad_nr, -1) == MIF_OK) rad_nr = !rad_nr; else say("NR not set"); }
/* ---- width / shift (PBT) of the pass band (phase 3 item, 08D): word 20 = -6 dB edges lo..hi in audio Hz from the carrier point
 * (mif_set_passband, the stock builder's form; LSB mirrored by it), 25 Hz steps. The filter's edges are the stock words'
 * (SSB FIL1 0..3000, FIL2 300..2700, FIL3 650..2400; AM -4500..4500, -3000..3000, -1500..1500). CW / FM: not yet (word 21). */
static int pb_base(int *lo, int *hi)
{
    static const int16_t ssb[3][2] = { { 0, 3000 }, { 300, 2700 }, { 650, 2400 } }, am[3][2] = { { -4500, 4500 }, { -3000, 3000 }, { -1500, 1500 } };
    int f = (rad_fil >= 1 && rad_fil <= 3 ? rad_fil : 2) - 1;
    if (rad_mode == MIF_USB || rad_mode == MIF_LSB) { *lo = ssb[f][0]; *hi = ssb[f][1]; return 1; }
    if (rad_mode == MIF_AM) { *lo = am[f][0]; *hi = am[f][1]; return 1; }
    return 0;
}
int rad_pbt(int width, int shift)
{
    int lo, hi, c, h, r;
    if (!rad_on || !pb_base(&lo, &hi)) { say("WIDTH / SHIFT: SSB and AM only (CW / FM later)"); return -1; }
    if (width && width < 100) width = 100;
    if (width > 8000) width = 8000;
    if (shift < -2000) shift = -2000;
    if (shift > 2000) shift = 2000;
    if (!width && !shift) { r = mif_set_filter(rad_fil); if (r == MIF_OK) { rad_width = rad_shift = 0; } return r == MIF_OK ? 0 : -1; }
    c = (lo + hi) / 2 + shift; h = (width ? width : hi - lo) / 2;
    lo = (c - h) / 25 * 25; hi = (c + h) / 25 * 25;
    if (lo < -8000) lo = -8000;
    if (hi > 8000) hi = 8000;
    if (lo >= hi) return -1;
    r = mif_set_passband(lo, hi);
    if (r != MIF_OK) { say("pass band not set (%d)", r); return -1; }
    rad_width = width; rad_shift = shift;
    return 0;
}
void rad_pbt_knob(int counts)
{
    int lo, hi;
    if (!pb_base(&lo, &hi)) { rad_pbt(0, 0); return; }
    if (rad_pbt_fn) rad_pbt((rad_width ? rad_width : hi - lo) + 50 * counts, rad_shift);
    else rad_pbt(rad_width, rad_shift + 25 * counts);
}
void rad_pbt_reset(void) { rad_width = rad_shift = 0; }

/* ---- the calibrated S-meter (08H, docs/SMETER_CAL.md): raw -> dBm by frequency row, PRE / ATT of the receive path, IARU R1 text */
int rad_dbm;
int rad_s_dbm10(int *floor) { return smeter_dbm10(rad_hz, rad_meter.raw, rfp_preamp() != 0, rfp_att(), floor); }
void rad_s_text(char *o, int cap)
{
    int fl, d = rad_s_dbm10(&fl), n;
    char s[12];
    smeter_text(rad_hz, d, s, sizeof s);
    n = snprintf_(o, cap, "%s%s", fl ? "<" : "", s);
    if (rad_dbm && n < cap) snprintf_(o + n, cap - n, " %s%d%s", fl ? "<" : "", (d - (d < 0 ? 5 : -5)) / 10, "dBm");
}
int rad_s_scale(void)
{
    if (!rad_on || !rad_meter_hz || rad_meter_r != MIF_OK || mif_held() || !rad_meter.raw) return 0;
    return smeter_scale(rad_hz, rad_s_dbm10(0));
}

/* ---- phase 2: the panorama of OUR IF-DSP program (docs/UI_DESIGN.md 4). ICOM's program knows no word 6C: never sent to it */
static int own_dsp(void) { return mb_dsp_src() && mb_dsp_crc_now() != 0x28D03A6Au; }
int rad_own_dsp(void) { return own_dsp(); }
int rad_scopeauto = 1;                      /* our IF-DSP loaded: the home screen's strip starts the panorama at every start (scopeauto=) */
int rad_bootmute = 1;                       /* 1 = after power-on AF 0 and MUTE whatever RADIO.CFG says (the owner's night rule; bootmute=) */
int rad_scope_strip(void)                   /* the panorama in the home screen's strip, without the SCOPE screen; 0 ok */
{
    if (!rad_on || !own_dsp()) return -1;
    if (rad_scope) return 0;
    if (mif_scope(rad_scope_rate, rad_span, 1) != MIF_OK) return -1;
    rad_scope = 1; rad_ui_fresh();
    log_printf("radio: scope on in the home strip (rate code %d, span %s)", rad_scope_rate, rad_span_text(rad_span));
    return 0;
}
/* spans: codes 0..3 = 48 / 24 / 12 / 6 kHz, 4..8 = the wide path (nominal 100 / 250 / 500 kHz / 1 / 2 MHz; FPGA OWN15 + IF-DSP
 * 22A/B). Above 25 MHz the IF window is about 1 MHz wide (SM p76): codes above 5 (fs 512 k, nominal 250 kHz) are not offered
 * there. Zoom order: the widest first. */
/* (codes 4..8: the 240 bins cover the whole sample rate fs of the wide path, not the nominal span - 204.8 k, 512 k, 1.024 M,
 *  3.072 M, 6.4512 MS/s (IF-DSP 22A/B): bins, the scale's edges and the label use fs) */
static const int32_t span_hz_t[RAD_NSPAN] = { 48000, 24000, 12000, 6000, 204800, 512000, 1024000, 3072000, 6451200 };
static const uint8_t zoom_order[RAD_NSPAN] = { 8, 7, 6, 5, 4, 0, 1, 2, 3 };
int rad_span_hz(int span) { return span_hz_t[span < 0 || span >= RAD_NSPAN ? 0 : span]; }
const char *rad_span_text(int span)
{
    static const char *const t[RAD_NSPAN] = { "48 kHz", "24 kHz", "12 kHz", "6 kHz", "205 kHz", "512 kHz", "1.02 MHz", "3.07 MHz", "6.45 MHz" };
    return t[span < 0 || span >= RAD_NSPAN ? 0 : span];
}
int rad_span_ok(int span) { return rad_hz <= 25000000u || span <= 5; }     /* above 25 MHz: at most code 5 (fs 512 k) */
int rad_zoom_level(int span) { for (int i = 0; i < RAD_NSPAN; i++) if (zoom_order[i] == span) return i; return 5; }
int rad_span_of_level(int lvl)              /* zoom level 0 (widest) .. 8 (narrowest), the widest ones skipped when not allowed here */
{
    lvl = lvl < 0 ? 0 : lvl >= RAD_NSPAN ? RAD_NSPAN - 1 : lvl;
    while (lvl < RAD_NSPAN - 1 && !rad_span_ok(zoom_order[lvl])) lvl++;
    return zoom_order[lvl];
}
static void span_check(void)                /* after a retune above 25 MHz: a too wide span becomes 250 kHz */
{
    if (rad_span_ok(rad_span)) return;
    rad_span = 5;
    if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1);
    say("span %s: above 25 MHz the IF window is about 1 MHz", rad_span_text(rad_span));
}
int rad_scope_set(int on)
{
    int r;
    if (!rad_on) return -1;
    if (on && !own_dsp()) { say("scope needs our IF-DSP program (dsp= in RADIO.CFG)"); return -1; }
    r = on ? mif_scope(rad_scope_rate, rad_span, 1) : mif_scope(0, 0, 0);       /* off = 6C000000 */
    if (r != MIF_OK) { say("scope word not taken (%d)", r); return -1; }
    rad_scope = on;
    if (on) ui_go(SC_SCOPE);                /* on: the SCOPE screen (scope first); off: the home screen stays (its scope strip empty) */
    else if (ui_cur == SC_SCOPE) ui_go(ui_home);
    rad_ui_fresh();
    log_printf("radio: scope %s (rate code %d, span %s)", on ? "on" : "off", rad_scope_rate, rad_span_text(rad_span));
    return 0;
}
void rad_span_next(void)                    /* SPAN: one step narrower; after the narrowest: the widest allowed here */
{
    int l = rad_zoom_level(rad_span);
    rad_span = l >= RAD_NSPAN - 1 ? rad_span_of_level(0) : rad_span_of_level(l + 1);
    if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1);
}
void rad_rate_next(void) { rad_scope_rate = rad_scope_rate % 3 + 1; if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); }
static void dsp_settings(void)              /* after a start: what the operator had set (mif_start begins with the stock defaults) */
{
    if (rad_width || rad_shift) rad_pbt(rad_width, rad_shift);
    if ((rad_scope || rad_scopeauto) && own_dsp()) rad_scope = mif_scope(rad_scope_rate, rad_span, 1) == MIF_OK;  /* (scopeauto: the home strip runs it) */
    else rad_scope = 0;
    if (rad_agc != MIF_AGC_MID) mif_set_agc(rad_agc, -1);
    if (rad_rf != 255) mif_set_rf((unsigned)rad_rf);
    if (rad_sql) mif_set_squelch((unsigned)rad_sql, 0);
    if (rad_nb) mif_set_nb(1, -1);
    if (rad_nr) mif_set_nr(1, -1);
}
void rad_vfo_swap(void)
{
    struct rad_vfo was = { rad_hz, (uint8_t)rad_mode, (uint8_t)rad_fil }, to = rad_other;
    if (!rad_on) return;
    if (!to.hz) to = was;
    note_band();                            /* the band stack keeps what VFO A had */
    switching = 1;
    if (to.mode != rad_mode || to.fil != rad_fil) set_mode(to.mode, to.fil);
    switching = 0;
    rad_other = was; rad_vfo ^= 1;
    set_freq(to.hz);
}
void rad_vfo_copy(void) { rad_other.hz = rad_hz; rad_other.mode = (uint8_t)rad_mode; rad_other.fil = (uint8_t)rad_fil; say("VFO %c = VFO %c", rad_vfo ? 'A' : 'B', rad_vfo ? 'B' : 'A'); }
void rad_backlight(int level)
{
    extern int pw_bl_full;                  /* m_power.c: the level its power save comes back to */
    level = level < 1 ? 1 : level > 100 ? 100 : level;
    rad_bl = level; pw_bl_full = level;
    if (ui_sub_ok && sub_backlight(level) != SUB_OK) say("backlight: sub-CPU did not answer");
}

/* ------------------------------------------------------------------ ADC priming (radio 2026-12-09)
 * ICOM's SHARC program writes the ADC's (AD9266) registers over SPI at every DSP boot, with SCS_ADC as its select. Our FPGA does
 * not pass that select yet, so on our FPGA alone the ADC stays in pin mode: low / undefined level (S0..S9+1, SINAD 44 dB). Once
 * configured it stays so: one receiver start on ICOM's FPGA first, then ours (S9+15..17, SINAD 57-58.6 dB; 3 of 3,
 * out/radio2/workaround_icom_first.txt). The own bitstream stays in its RAM store meanwhile: only the source pointer changes. */
static int own_fpga(void) { return mb_fpga_src() && mb_fpga_crc() != 0x82EB6EA3u; }
/* OWN17 / OWN17T configure the ADC themselves at start-up (CSB P2 / SCLK P1 / SDIO N1, verified on the radio): no ADC priming with
 * them (adcprime is taken as 0, `radio prime` refused) */
static int fpga_sets_adc(void) { return mb_fpga_sets_adc(); }     /* OWN17 / 17T / 18 / 18T (m_boot_glue.h) */
static int adc_prime(uint32_t hz, int mode)
{
    uint32_t flen = mb_fpga_length(), fcrc = mb_fpga_crc(), dlen = mb_dsp_length(), dcrc = mb_dsp_crc_now(), t0;
    int r;
    if (mif_is_on()) { dprintf("radio: ADC priming: not now - the receiver is in use"); return -1; }   /* (PWRS may be on: RADIO's own hold) */
    mb_dsp_set(0, 0);                                   /* priming = ICOM's FPGA AND ICOM's DSP program from IC553; the files stay in RAM */
    dprintf("radio: ADC priming: ICOM's FPGA + DSP from IC553, receiver on %u Hz for 2 s (AF 0, muted) - ICOM's DSP program configures the ADC", hz);
    mb_fpga_set(0, 0);
    r = mif_start_with(hz, mode, rad_fil, 0, 1);
    if (r == MIF_OK) {
        mif_audio_gate(1);
        t0 = ms_now();
        while (ms_now() - t0 < 2000u) bg_poll();
        mif_stop();
    }
    mb_fpga_set(flen, fcrc);
    mb_dsp_set(dlen, dcrc);
    if (r != MIF_OK) { dprintf("radio: ADC priming FAILED (%s); FPGA source back to crc32 %08x", mif_error(), fcrc); return -1; }
    rad_primed = 1;
    dprintf("radio: ADC priming done: receiver off again, FPGA source back to %s (crc32 %08x), IF-DSP source back to %s", flen ? "the own bitstream" : "IC553", fcrc,
            dlen ? "the file" : "IC553");
    return 0;
}

/* ------------------------------------------------------------------ on / off */
static int radio_start(uint32_t hz, int mode)
{
    int r;
    if (rad_on) return 0;
    if (mif_is_on()) { dprintf("radio: the console receiver (ifdsp on) is stopped: RADIO starts its own"); mif_stop(); }
    if (!rails_pwrs_is_on()) rad_primed = 0;            /* PWRS was off: the ADC has lost its set-up (pin mode) - prime again */
    hold_rails();
    {   /* the first start after power-on / after a priming comes up degraded on the radio (DIAG07E: S8, SINAD 39.6 dB; every
         * later start good): restart=1 -> one restart about 3 s later (poll) */
        int primed_now = (own_fpga() || mb_dsp_src()) && cfg.adcprime && !fpga_sets_adc() && !rad_primed && adc_prime(hz, mode) == 0;
        if (!restarting && cfg.restart && (primed_now || in_auto)) { post_due = 1; t_post = ms_now(); }
    }
    if (!restarting) raw0_done = 0;
    t_raw0 = 0;
    r = mif_start_with(hz, mode, rad_fil, rad_muted ? 0 : rad_af, 1);
    if (r != MIF_OK) {
        dprintf("radio: NOT started: %s", mif_error());
        release_rails();
        say("not started: %s", mif_error());
        return -1;
    }
    if (rad_muted) mif_audio_gate(1);
    dsp_settings();
    if (mif_usb_af(cfg.usbaf) < 0) dprintf("radio: USB AF gate (word 01 bit 14) not sent");     /* receiver audio to the USB codec for PC digital modes */
    rad_on = 1; rad_t_start = ms_now(); rad_hz = hz; rad_mode = mode; note_band();
    rad_msg[0] = 0; rad_meter_r = MIF_E_OFF; t_meter = 0;
    if (mif_held()) say("HELD: PLL not locked at %u Hz", hz);
    dprintf("radio: on %u Hz %s FIL%d, AF %d%s, step %s, band %s; FPGA %s; receive only (TX disabled)", hz, rad_mname[mode], rad_fil, rad_af,
            rad_muted ? " MUTED" : "", step_text(rad_step), rad_band >= 0 ? bands[rad_band].name : "--", mb_fpga_src() ? "from the SD card (RAM)" : "ICOM's (IC553)");
    {
        const char *why = "";
        if (!mif_tuned(&why)) { dprintf("radio: NOT tuned - FPGA tuning word not sent: %s (the poll tries again every 2 s)", why); say("NOT tuned: %s", why); }
        t_retune = ms_now(); n_retune = 0;
    }
    ui_page = ui_radio_page(); ui_redraw();
    return 0;
}
static void radio_stop(const char *why, int leave_page)
{
    if (!rad_on) return;
    rad_knobs_off();
    rad_on = 0;
    if (mif_is_on()) mif_stop();
    if (!restarting) { release_rails(); rad_scope = 0; }    /* a restart of RADIO's own keeps PWRS (the ADC keeps its set-up) and the scope */
    dprintf("radio: %s - receiver off (DSP + FPGA in reset%s)", why, restarting ? "; PWRS kept for the ADC" : ", rails given back");
    if (leave_page && ui_page == ui_radio_page()) { ui_page = 0; ui_redraw(); }
    rad_ui_mark();
}
void rad_ui_start(void)
{
    if (rad_on) return;
    if (mif_is_on()) { say("receiver in use (ifdsp / audio / lftime): type `radio on`"); return; }     /* a console line ends those first */
    radio_start(rad_hz, rad_mode);
}
void rad_ui_stop(void) { radio_stop("off (page)", 0); }
void m_radio_end(const char *why)
{
    char b[48];
    if (!rad_on) return;
    snprintf_(b, sizeof b, "ended for %s", why);
    radio_stop(b, 1);
}
/* console lines and RADIO: the commands below change hardware RADIO depends on (test runs reset FPGA and DSP; the receive path,
 * SD-card loads that need PWRS off, the sub-CPU updater, transmit, power, reboot ...) and end RADIO first, as the other modules
 * do - unless their second word only reads (`fpga status`, `power status`, ...) or works on the running receiver (`fpga dbg`,
 * `fpga opt` / `dcdc` / `adcreplay`). Every other line (read-only commands, `ver` / `version`, `log`, `report`, typos) keeps it.
 * `ifdsp`: its read-only lines keep RADIO; a change behind RADIO's back ends it (the page stays: "RADIO off").
 * 08Q: `tx ...` and `tx-arm` keep RADIO (radio 2026-12-10: they ended it, so `tx on` always started from idle): the transmit
 * module takes the running receiver over as it is (mif_lend: no reload, the IF-DSP stays up) and gives it back at `tx off`;
 * while it has it, m_radio_poll leaves the receiver alone (mif_lent). */
void m_radio_before_cmd(const char *line)
{
    static const char *const ends[] = { "run", "band", "bpf", "lpf", "preamp", "att", "rfoff", "subflash", "dv", "wlan", "gps",
                                        "i2c", "dbg", "blmenu", "bootmenu", "peek", "ntp", "time", "lftime", "power", "ic553", "fpga", "dsp", "reboot",
                                        "watch", "bt" };
    static const char *const reads[] = { "status", "dbg", "opt", "dcdc", "adcreplay" };
    char w[16], w2[16]; int n = 0, k = 0; const char *a;
    if (!rad_on) return;
    while (line[n] && line[n] != ' ' && n < 15) { w[n] = line[n]; n++; }
    w[n] = 0;
    if (!n) return;
    for (a = line + n; *a == ' '; a++) { }
    while (a[k] && a[k] != ' ' && k < 15) { w2[k] = a[k]; k++; }
    w2[k] = 0;
    if (streq(w, "ifdsp")) {
        if (streq(w2, "status") || streq(w2, "smeter") || streq(w2, "words") || streq(w2, "stone") || !k) return;   /* (stone: 08M, the side-tone switch) */
        radio_stop("ended for an `ifdsp` change", 0);
        return;
    }
    for (unsigned i = 0; i < sizeof ends / sizeof ends[0]; i++) {
        if (!streq(w, ends[i])) continue;
        for (unsigned j = 0; j < sizeof reads / sizeof reads[0]; j++) if (streq(w2, reads[j])) return;
        {
            char b[40];
            snprintf_(b, sizeof b, "`%s`", w);
            m_radio_end(b);
        }
        return;
    }
}
void m_radio_fault(void)
{
    rad_on = 0; rad_knobs = 0; rad_page_shown = 0; switching = 0; rail_held = 0; rad_primed = 0;   /* (safe_state dropped every rail reference) */
    if (ui_page == ui_radio_page()) ui_page = 0;
}

/* ------------------------------------------------------------------ RADIO.CFG */
static void cfg_line(char *l, int no)
{
    char *k = l, *v, *e; int x; uint32_t u;
    while (*k == ' ' || *k == '\t') k++;
    if (!*k || *k == '#' || *k == ';') return;
    for (v = k; *v && *v != '='; v++) { }
    if (!*v) { dprintf("radio: RADIO.CFG line %d: no '=' - ignored", no); return; }
    for (e = v; e > k && (e[-1] == ' ' || e[-1] == '\t'); e--) { }
    *e = 0; v++;
    while (*v == ' ' || *v == '\t') v++;
    for (e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t'); e--) { }
    *e = 0;
    if (streq(k, "autostart") && num(v, 0, 1, &x)) cfg.autostart = x;
    else if (streq(k, "runall") && num(v, 0, 1, &x)) cfg.runall = x;
    else if (streq(k, "af") && num(v, 0, 255, &x)) cfg.af = x;
    else if (streq(k, "mute") && num(v, 0, 1, &x)) cfg.mute = x;
    else if (streq(k, "usbaf") && num(v, 0, 1, &x)) cfg.usbaf = x;
    else if (streq(k, "meter") && num(v, 0, 10, &x)) cfg.meter = x;
    else if (streq(k, "keys") && num(v, 0, 1, &x)) cfg.keys = x;
    else if (streq(k, "adcprime") && num(v, 0, 1, &x)) cfg.adcprime = x;
    else if (streq(k, "restart") && num(v, 0, 1, &x)) cfg.restart = x;
    else if (streq(k, "night") && num(v, 0, 1, &x)) cfg.night = x;
    else if (streq(k, "theme") && (x = streq(v, "day") ? 0 : streq(v, "night") ? 1 : streq(v, "phosphor") ? 2 : streq(v, "amber") ? 3 : -1) >= 0) cfg.night = x;
    else if (streq(k, "home") && (x = streq(v, "main") ? SC_MAIN : streq(v, "analog") ? SC_ANALOG : streq(v, "dual") ? SC_DUAL : -1) >= 0) cfg.home = x;
    else if (streq(k, "uiset") && (streq(v, "sd") || streq(v, "builtin"))) cfg.uiset = streq(v, "sd");
    else if (streq(k, "bl") && num(v, 1, 100, &x)) cfg.bl = x;
    else if (streq(k, "aflimit") && num(v, 1, 255, &x)) cfg.aflimit = x;
    else if (streq(k, "agc") && (x = streq(v, "off") ? MIF_AGC_OFF : streq(v, "fast") ? MIF_AGC_FAST : streq(v, "mid") ? MIF_AGC_MID : streq(v, "slow") ? MIF_AGC_SLOW : -1) >= 0) cfg.agc = x;
    else if (streq(k, "meterdyn") && (x = streq(v, "fast") ? MDYN_FAST : streq(v, "analog") ? MDYN_ANALOG : streq(v, "slow") ? MDYN_SLOW : -1) >= 0) cfg.meterdyn = x;
    else if (streq(k, "meterstyle") && (streq(v, "bar") || streq(v, "needle"))) cfg.meterstyle = streq(v, "needle");
    else if (streq(k, "pep") && num(v, 0, 1, &x)) cfg.pep = x;
    else if (streq(k, "smeterdbm") && num(v, 0, 1, &x)) cfg.smeterdbm = x;
    else if (streq(k, "scope3d") && num(v, 0, 1, &x)) cfg.scope3d = x;
    else if (streq(k, "scopeauto") && num(v, 0, 1, &x)) rad_scopeauto = x;
    else if (streq(k, "bootmute") && num(v, 0, 1, &x)) rad_bootmute = x;
    else if ((streq(k, "wfspeed") || streq(k, "speed3d")) && num(v, 0, 5, &x)) { if (k[0] == 'w') rad_wf_speed = x; else rad_3d_speed = x; }   /* index 0 = 20/s .. 5 = 0.5/s */
    else if (streq(k, "scopeacc") && (streq(v, "avg") || streq(v, "peak"))) rad_scope_acc = streq(v, "peak");
    else if (streq(k, "smooth") && num(v, 0, 4, &x)) rad_scope_smooth = x;
    else if (streq(k, "wfmap") && (x = streq(v, "classic") ? 0 : streq(v, "mono") ? 1 : streq(v, "theme") ? 2 : -1) >= 0) rad_wfmap = x;
    else if (streq(k, "range") && (x = streq(v, "30") ? 0 : streq(v, "45") ? 1 : streq(v, "60") ? 2 : streq(v, "75") ? 3 : -1) >= 0) rad_scope_range = x;
    else if (streq(k, "aa") && num(v, 0, 1, &x)) { extern int rad_aa; rad_aa = x; }
    else if (streq(k, "fil") && num(v, 1, 3, &x)) cfg.fil = x;
    else if (streq(k, "step") && num(v, 10, 1000000, &x) && (x == 10 || x == 100 || x == 1000 || x == 10000 || x == 100000 || x == 1000000)) cfg.step = x;
    else if (streq(k, "dialdiv") && num(v, 1, 64, &x)) cfg.dialdiv = x;
    else if (streq(k, "freq") && !parse_freq(v, &u)) cfg.hz = u;
    else if (streq(k, "mode") && (x = mode_of(v)) >= 0) cfg.mode = x;
    else if (streq(k, "fpga") && strlen(v) < sizeof cfg.fpga) snprintf_(cfg.fpga, sizeof cfg.fpga, "%s", v);
    else if (streq(k, "fpgacrc") && !parse_hex32(v, &u)) cfg.fpgacrc = u;
    else if (streq(k, "dsp") && strlen(v) < sizeof cfg.dsp) snprintf_(cfg.dsp, sizeof cfg.dsp, "%s", v);
    else if (streq(k, "dspcrc") && !parse_hex32(v, &u)) cfg.dspcrc = u;
    else if (k[0] == 'x' && k[1] == 'v' && k[2] == 't' && k[3] == 'r' && k[4] >= '1' && k[4] <= '4' && !k[5] && !set_xvtr_parse(k[4] - '1', v)) { }
    else dprintf("radio: RADIO.CFG line %d: '%s=%s' unknown key or bad value - ignored", no, k, v);
}
static void cfg_show(void (*pf)(const char *, ...))
{
    pf("radio: cfg autostart=%d runall=%d freq=%u mode=%s fil=%d af=%d mute=%d usbaf=%d meter=%d keys=%d adcprime=%d restart=%d night=%d bl=%d aflimit=%d agc=%d meterdyn=%s meterstyle=%s pep=%d smeterdbm=%d scope3d=%d home=%s uiset=%s step=%d dialdiv=%d fpga=%s fpgacrc=%08x dsp=%s dspcrc=%08x (%s)", cfg.autostart, cfg.runall,
       cfg.hz, rad_mname[cfg.mode], cfg.fil, cfg.af, cfg.mute, cfg.usbaf, cfg.meter, cfg.keys, cfg.adcprime, cfg.restart, cfg.night, cfg.bl, cfg.aflimit, cfg.agc,
       mdyn_name[cfg.meterdyn], cfg.meterstyle ? "needle" : "bar", cfg.pep, cfg.smeterdbm, cfg.scope3d, ui_scr_name[cfg.home], cfg.uiset ? "sd" : "builtin", cfg.step, cfg.dialdiv, cfg.fpga[0] ? cfg.fpga : "-", cfg.fpgacrc, cfg.dsp[0] ? cfg.dsp : "-", cfg.dspcrc,
       cfg.found ? "\\OPEN705\\RADIO.CFG" : "no \\OPEN705\\RADIO.CFG: defaults");
    pf("radio: cfg bootmute=%d%s", rad_bootmute, rad_bootmute ? " (power-on: AF 0 and MUTE, af= / mute= kept for bootmute=0)" : "");
}
static void cfg_apply(void)
{
    rad_meter_hz = cfg.meter; rad_keys_on = cfg.keys; rad_dialdiv = cfg.dialdiv; rad_night = cfg.night; rad_bl = cfg.bl; rad_aflimit = cfg.aflimit; rad_agc = cfg.agc;
    rad_meter_dyn = cfg.meterdyn; rad_meter_style = cfg.meterstyle; rad_pep = cfg.pep; rad_dbm = cfg.smeterdbm; rad_scope3d = cfg.scope3d;
    if (cfg.af > rad_aflimit) cfg.af = rad_aflimit;
    rad_other.hz = cfg.hz; rad_other.mode = (uint8_t)cfg.mode; rad_other.fil = (uint8_t)cfg.fil;
    rad_hz = cfg.hz; rad_mode = cfg.mode; rad_fil = cfg.fil; rad_af = cfg.af; rad_muted = cfg.mute; rad_step = cfg.step;
    if (rad_bootmute) {             /* the owner's night rule (power-on and autostart, the only callers): AF 0 and MUTE; bootmute=0 = af= / mute= */
        rad_af = 0; rad_muted = 1;
        log_printf("radio: power-on: AF 0 and MUTE (bootmute=1, the night rule; MUTE key / AF knob to listen)");
    }
}
static void cfg_read(void)
{
    static FIL f;
    static char buf[1024];
    UINT n = 0; int r, no = 0;
    char *p, *e;
    set_xvtr_reset(); rad_wfmap = 0; rad_scope_range = 2; rad_scopeauto = 1; rad_bootmute = 1; rad_wf_speed = 1; rad_3d_speed = 3; rad_scope_acc = 0; rad_scope_smooth = 2;
    cfg.autostart = 0; cfg.runall = 1; cfg.af = 10; cfg.mute = 0; cfg.fil = 2; cfg.step = 100; cfg.dialdiv = 1; cfg.mode = MIF_USB;
    cfg.hz = 7074000u; cfg.fpgacrc = 0; cfg.fpga[0] = 0; cfg.dspcrc = 0; cfg.dsp[0] = 0; cfg.found = 0; cfg.usbaf = 1; cfg.meter = 8; cfg.keys = 1; cfg.adcprime = 1; cfg.restart = 1; cfg.night = 0; cfg.bl = 60; cfg.aflimit = 255; cfg.agc = MIF_AGC_MID;
    cfg.meterdyn = MDYN_ANALOG; cfg.meterstyle = 0; cfg.pep = 0; cfg.smeterdbm = 0; cfg.scope3d = 0; cfg.home = SC_MAIN; cfg.uiset = 1;
    r = sd_use();
    if (r || !sd_mounted) { log_printf("radio: RADIO.CFG not read: %s", r == 1 ? "no SD card" : "SD card not usable"); return; }
    if (f_open(&f, CFG_PATH, FA_READ) != FR_OK) { log_printf("radio: no \\OPEN705\\RADIO.CFG on the card: defaults (no autostart)"); return; }
    r = f_read(&f, buf, sizeof buf - 1, &n);
    f_close(&f);
    if (r != FR_OK) { dprintf("radio: RADIO.CFG read failed (FatFs error %d): defaults", r); return; }
    buf[n] = 0;
    if (n == sizeof buf - 1) { char *q = buf + n; while (q > buf && q[-1] != '\n') q--; *q = 0; dprintf("radio: RADIO.CFG longer than %u bytes: the rest is ignored", (unsigned)sizeof buf - 1); }
    cfg.found = 1;
    for (p = buf; *p; p = e) {
        for (e = p; *e && *e != '\n' && *e != '\r'; e++) { }
        if (*e) *e++ = 0;
        no++;
        cfg_line(p, no);
    }
    cfg_show(dprintf);
}
/* the menu (m_settings.c): the start values of RADIO.CFG that have no live variable */
int *rad_cfg_int(const char *k)
{
    static const struct { const char *k; int *p; } t[] = { { "autostart", &cfg.autostart }, { "runall", &cfg.runall }, { "adcprime", &cfg.adcprime },
        { "restart", &cfg.restart }, { "af", &cfg.af }, { "mute", &cfg.mute } };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) if (streq(t[i].k, k)) return t[i].p;
    return 0;
}
char *rad_cfg_img(int fpga, uint32_t **crc) { *crc = fpga ? &cfg.fpgacrc : &cfg.dspcrc; return fpga ? cfg.fpga : cfg.dsp; }
void m_radio_boot_cfg(void)
{
    stack_init(); cfg_read(); cfg_apply();
    rad_uiset = cfg.uiset; ui_load();                               /* the screens: built-in, \OPEN705\UI\ files first (m_ui_lay.c) */
    ui_theme_set(cfg.night); ui_home = cfg.home; ui_go(ui_home);
}
int  m_radio_cfg_runall(void)
{
    if (cfg.found && !cfg.runall) dprintf("radio: automatic test run skipped: runall=0 in \\OPEN705\\RADIO.CFG (`run all` / RE-RUN ALL still work)");
    return !cfg.found || cfg.runall;
}
void m_radio_autostart_arm(void) { auto_armed = cfg.found && cfg.autostart; }

static void autostart(void)
{
    char why[120];
    if (rad_on || mif_is_on() || pwrs_refs) { dprintf("radio: autostart skipped - the receiver / PWRS is already in use"); rad_auto_done = 1; return; }
    dprintf("radio: autostart (\\OPEN705\\RADIO.CFG autostart=1)");
    if (cfg.fpga[0]) {
        if (m_boot_fpga_auto(cfg.fpga, cfg.fpgacrc, why, sizeof why) == 1) dprintf("radio: FPGA = %s (crc32 %08x) from the SD card", cfg.fpga, mb_fpga_crc());
        else dprintf("radio: FPGA: %s not used (%s): ICOM's FPGA from IC553", cfg.fpga, why);
    } else dprintf("radio: FPGA: ICOM's FPGA from IC553 (no fpga= in RADIO.CFG)");
    if (cfg.dsp[0]) {                                   /* IF-DSP program from the card (the `dsp load` path, trial on the FPGA source just set) */
        if (m_boot_dsp_auto(cfg.dsp, cfg.dspcrc, why, sizeof why) == 1) dprintf("radio: IF-DSP = %s (crc32 %08x) from the SD card", cfg.dsp, mb_dsp_crc_now());
        else dprintf("radio: IF-DSP: %s not used (%s): ICOM's program from IC553", cfg.dsp, why);
    }
    cfg_apply();
    {   /* exactly what a typed `radio on` does, with every hook of a console line (main.c diag_exec) */
        char l[48];
        void diag_exec(const char *line);
        snprintf_(l, sizeof l, "radio on %u %s", rad_hz, rad_mode == MIF_LSB ? "lsb" : rad_mode == MIF_CW ? "cw" : rad_mode == MIF_AM ? "am" : rad_mode == MIF_FM ? "fm" : "usb");
        in_auto = 1; diag_exec(l); in_auto = 0;
    }
    rad_auto_done = 1;
}

void m_radio_poll(void)
{
    uint32_t t = ms_now();
    int want;
    if (auto_armed) {   /* power-on start, half a second into the main loop - and only once the sub-CPU's identity is known (radio,
                         * DIAG07A: started before anything had read it, tune() gave up and the receiver was deaf). Up to 12 requests, 300 ms apart */
        if (!t_shown) t_shown = t ? t : 1;
        if (t - t_shown >= 500u) {
            extern int sub_fw_open;
            if (ui_sub_ok && sub_fw_open < 0 && id_tries < 12) {
                if (t - t_retune >= 300u) {
                    static uint8_t rep[SUB_REPLY]; char id[13];
                    id_tries++; t_retune = t;
                    if (sub_read_ident(rep, id, 300) == 1) log_printf("radio: autostart: sub-CPU identity %s (request %d)", id, id_tries);
                }
            } else {
                if (sub_fw_open < 0) dprintf("radio: autostart: the sub-CPU gave no identity in %d requests - starting all the same", id_tries);
                auto_armed = 0; t_shown = 0; autostart(); t = ms_now();
            }
        }
    }
    if (post_due && (!rad_on || t - t_post >= 3000u)) {   /* post-priming / first-start restart, once */
        post_due = 0;
        if (rad_on) {
            uint32_t f = rad_hz; int m = rad_mode;
            dprintf("radio: post-priming restart (the first start after power-on / priming is degraded on the radio; restart=0 skips this)");
            restarting = 1;
            radio_stop("restart (post-priming)", 0);
            radio_start(f, m);
            restarting = 0;
            return;
        }
    }
    /* 08Q: the receiver is lent (`tx on` from RADIO took it over): no retune, scope read, S-meter poll or knob word from here
     * until it is given back - its link, its words; the needles still settle */
    if (rad_on && mif_lent()) { rad_meter_physics(t); return; }
    if (rad_on && t - t_retune >= 2000u) {              /* safety net: a receiver without its FPGA tuning word is deaf - tune again */
        const char *why = "";
        t_retune = t;
        if (mif_is_on() && !mif_tuned(&why)) {
            n_retune++;
            set_freq(rad_hz);
            if (mif_tuned(&why)) { dprintf("radio: tuned again after %u tries (FPGA tuning word sent)", n_retune); rad_msg[0] = 0; rad_ui_mark(); }
            else if (n_retune == 1 || n_retune % 15 == 0) log_printf("radio: still NOT tuned (%s)", why);
        }
    }
    if (rad_on && !mif_is_on()) {
        rad_on = 0; rad_knobs_off(); rad_ui_mark(); release_rails();
        dprintf("radio: the receiver was switched off (ifdsp off / lost) - RADIO off");
    }
    if (rad_on) { uint32_t f = mif_freq(); if (f && f != rad_hz) { rad_hz = f; rad_band = band_of(f); } }   /* `ifdsp freq` from the console */
    if (rad_on || rad_page_shown) rad_meter_physics(t); /* every needle, fixed 100 Hz steps (m_meter.c); nothing while RADIO is idle */
    if (rad_on && rad_scope) {                          /* panorama frames: read as soon as the DSP offers one */
        static uint32_t t_chk, seen;
        mif_scope_poll();
        if (t - t_chk >= 1000u) {                       /* no frame for 1 s: the word 6C again (21A/B note: a word sent in the ~5 us
                                                         * before a frame's HSK0 rise is lost; the scope words are idempotent) */
            if (mif_scope_count() == seen) mif_scope(rad_scope_rate, rad_span, 1);
            seen = mif_scope_count(); t_chk = t;
        }
    }
    want = ui_lcd_ok && !ui_hold && ui_page == ui_radio_page();
    if (!want) { rad_ui_leave(); return; }
    rad_ui_enter();
    rad_ui_input(t);                                    /* m_radio_ui.c: touch, dial, DIAL-B / DIAL-C, panel keys */
    if (rad_on && rad_meter_hz && t - t_meter >= 1000u / (uint32_t)rad_meter_hz) {    /* default 8 S-meter readings a second */
        t_meter = t; rad_meter_r = mif_service(&rad_meter);
        if (rad_meter_r == MIF_OK && !rad_meter.raw && !mif_held()) {           /* deaf start check: raw 0 for 5 s -> one restart */
            if (!t_raw0) t_raw0 = t ? t : 1;
            else if (t - t_raw0 >= 5000u && !raw0_done) {
                uint32_t f = rad_hz; int m = rad_mode;
                raw0_done = 1; rad_raw0_retries++;
                dprintf("radio: S-meter raw 0 for 5 s with the receiver on - restarting it once%s", own_fpga() && cfg.adcprime ? " (with ADC priming)" : "");
                restarting = 1;
                radio_stop("restart (S-meter raw 0)", 0);
                if (own_fpga() && cfg.adcprime) rad_primed = 0;
                radio_start(f, m);
                restarting = 0;
                return;
            }
        } else t_raw0 = 0;
    }
    rad_ui_draw(t);
}

/* ------------------------------------------------------------------ console */
static void usage(void)
{
    dprintf("usage: radio on [Hz | MHz with a point] [lsb|usb|cw|am|fm] | radio off | radio status | radio cfg   (operator application, receive only)");
    dprintf("       radio freq <Hz|MHz> | band up|down|<630m..70cm> | mode <m> | fil <1-3> | step <10|100|1000|10000>");
    dprintf("       radio af <0-255> | mute | unmute | pre on|off | att on|off      (page: `page radio`; TX is disabled)");
    dprintf("       radio meter <0-10> (S-meter readings a second, 0 = no poll) | keys on|off (sub-CPU key requests)");
    dprintf("       radio scope on|off | span <0-8> | rate <1-3>   panorama (our IF-DSP program only; docs/UI_DESIGN.md 4)");
    dprintf("       radio scope 2d|3d | view|main | time   2D / 3D waterfall, SCOPE / main view, frame drawing time");
    dprintf("       radio scope speed|speed3d 20|10|5|2|1|0.5 | avg|peak | smooth <0-4>   history lines a second, line = average / peak, live smoothing");
    dprintf("       radio scope map classic|mono|theme | range 30|45|60|75   waterfall / 3D colour map, display range above REF (dB)");
    dprintf("       radio smeter calc <Hz> <raw> [pre] [att] | text <Hz> <dBm> | dbm | nodbm   S-meter calibration, IARU R1 (docs/SMETER_CAL.md)");
    dprintf("       radio meter test [fast|analog|slow] | meterdyn <..> | meterstyle bar|needle | metersel <S|Po|SWR|ALC|COMP|Id|Vin|Vd|Iin>  (Vin = DC jack, Vd = PA supply, Iin = charger input current)");
    dprintf("       radio meterval <Po|SWR|ALC|COMP|Id|Vd> <value>   test reading (Po 0.1 W, SWR x10, ALC %%, COMP dB, Id mA, Vd mV; never transmits)");
    dprintf("       radio width <Hz, 0 = filter> | shift <-2000..2000 Hz>   pass band (SSB / AM; PBT knob: shift, push = width)");
    dprintf("       radio prime   ICOM's FPGA + DSP once so the ADC gets configured (needed before our FPGA: SCS_ADC not passed)");
}
static void status(void)
{
    char s[24];
    int fl, d;
    if (!rad_on) { dprintf("radio: off (radio on [Hz] [mode]); next start %u Hz %s FIL%d AF %d%s step %s", rad_hz, rad_mname[rad_mode], rad_fil, rad_af, rad_muted ? " MUTED" : "", step_text(rad_step)); return; }
    rad_meter_r = mif_service(&rad_meter);
    d = rad_s_dbm10(&fl);
    { int sv = rad_dbm; rad_dbm = 0; rad_s_text(s, sizeof s); rad_dbm = sv; }
    dprintf("radio: on %u Hz %s FIL%d, band %s, AF %d, MUTE %s, step %s, PRE %s, ATT %s, S-meter %s %s%d.%d dBm IARU R1 (raw %u, row %d)%s", rad_hz, rad_mname[rad_mode], rad_fil,
            rad_band >= 0 ? bands[rad_band].name : "--", rad_af, rad_muted ? "ON" : "off", step_text(rad_step), rfp_preamp() ? "on" : "off", rfp_att() ? "on" : "off",
            rad_meter_r == MIF_OK ? s : "-", fl ? "<" : "", d / 10, (d < 0 ? -d : d) % 10, rad_meter.raw, smeter_row(rad_hz), mif_held() ? " - HELD: PLL not locked" : "");
    dprintf("radio: IF-DSP %s%s (crc32 %08x)", mb_dsp_src() ? "from the SD card: " : "ICOM's (IC553)", mb_dsp_src() ? m_boot_dsp_name() : "", mb_dsp_src() ? mb_dsp_crc_now() : 0x28D03A6Au);
    dprintf("radio: FPGA %s; USB AF %s; page %s; TX disabled (receive only)", mb_fpga_src() ? "from the SD card (RAM)" : "ICOM's (IC553)",
            mif_usb_af_get() ? "on" : "off", rad_page_shown ? "shown" : "not shown (`page radio`)");
    {
        const char *why = "";
        if (mif_tuned(&why)) dprintf("radio: tuned: FPGA word %08x (sub-CPU)", mif_tune_word());
        else dprintf("radio: NOT tuned: %s", why);
    }
    dprintf("radio: S-meter %d readings/s (%u polls), key requests %s (%u sent)", rad_meter_hz, rad_meter.polls, rad_keys_on ? "on" : "off", rad_n_keyreq);
}
static int need_on(void) { if (!rad_on) dprintf("radio: off (radio on first)"); return rad_on; }

void m_radio_cmd(char *arg)
{
    char *av[6] = { 0, 0, 0, 0, 0, 0 }; int ac = 0, x; uint32_t hz;
    while (*arg && ac < 6) {
        av[ac++] = arg;
        while (*arg && *arg != ' ') arg++;
        if (*arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    }
    if (!ac) { usage(); return; }
    if (streq(av[0], "on")) {
        int m = rad_mode;
        hz = rad_hz;
        if (rad_on) { dprintf("radio: already on (radio off first)"); return; }
        if (av[1] && parse_freq(av[1], &hz)) { dprintf("usage: radio on [Hz %u..%u | MHz with a point] [lsb|usb|cw|am|fm]", MIF_F_MIN, MIF_F_MAX); return; }
        if (av[2] && (m = mode_of(av[2])) < 0) { dprintf("usage: radio on [Hz] [lsb|usb|cw|am|fm]"); return; }
        radio_start(hz, m);
    }
    else if (streq(av[0], "off")) { if (!rad_on) dprintf("radio: already off"); else radio_stop("off", 1); }
    else if (streq(av[0], "status")) status();
    else if (streq(av[0], "cfg")) {
        if (!rad_on && !pwrs_refs && !rails_pwrs_is_on()) cfg_read();    /* SD card only with PWRS off */
        else dprintf("radio: (receiver on: the file is not read again while PWRS is on - values of the last read)");
        cfg_show(dprintf);
    }
    else if (streq(av[0], "prime")) {
        if (rad_on) { dprintf("radio: prime: RADIO is on (radio off first)"); return; }
        if (mif_is_on()) { dprintf("radio: prime: the receiver is on (ifdsp off first)"); return; }
        if (fpga_sets_adc()) { dprintf("radio: prime refused: FPGA OWN17 / 17T / 18 / 18T configures the ADC itself"); return; }
        adc_prime(rad_hz, rad_mode);
    }
    else if (streq(av[0], "scope")) {
        if (!av[1]) { usage(); return; }
        if (streq(av[1], "on") || streq(av[1], "off")) { if (need_on() && !rad_scope_set(streq(av[1], "on"))) dprintf("radio: scope %s", rad_scope ? "on" : "off"); else if (rad_on) dprintf("radio: scope: %s", rad_msg); }
        else if (streq(av[1], "span") && num(av[2], 0, RAD_NSPAN - 1, &x)) {
            if (!rad_span_ok(x)) { dprintf("radio: scope span %s refused: above 25 MHz at most %s (SM p76: the IF window)", rad_span_text(x), rad_span_text(5)); return; }
            rad_span = x; if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); dprintf("radio: scope span %s", rad_span_text(x)); }
        else if (streq(av[1], "rate") && num(av[2], 1, 3, &x)) { rad_scope_rate = x; if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); dprintf("radio: scope %d frames a second", x * 10); }
        else if ((streq(av[1], "speed") || streq(av[1], "speed3d")) && av[2]) {     /* lines a second: 20 10 5 2 1 0.5 */
            static const char *const sv[6] = { "20", "10", "5", "2", "1", "0.5" }; int i = 0;
            while (i < 6 && !streq(av[2], sv[i])) i++;
            if (i == 6) { usage(); return; }
            if (streq(av[1], "speed")) rad_wf_speed = i; else rad_3d_speed = i;
            dprintf("radio: %s history %s lines a second", streq(av[1], "speed") ? "waterfall" : "3D", sv[i]);
        }
        else if (streq(av[1], "avg") || streq(av[1], "peak")) { rad_scope_acc = streq(av[1], "peak"); dprintf("radio: history lines = %s of the frames", rad_scope_acc ? "peak" : "average"); }
        else if (streq(av[1], "map") && av[2] && (x = streq(av[2], "classic") ? 0 : streq(av[2], "mono") ? 1 : streq(av[2], "theme") ? 2 : -1) >= 0) {
            rad_wfmap = x; rad_ui_fresh(); dprintf("radio: colour map %s%s", av[2], rad_night ? " (NIGHT shows the red map)" : "");
        }
        else if (streq(av[1], "range") && av[2] && (x = streq(av[2], "30") ? 0 : streq(av[2], "45") ? 1 : streq(av[2], "60") ? 2 : streq(av[2], "75") ? 3 : -1) >= 0) {
            rad_scope_range = x; dprintf("radio: display range %d dB above REF", rad_range_db());
        }
        else if (streq(av[1], "smooth") && num(av[2], 0, 4, &x)) { rad_scope_smooth = x; dprintf("radio: live trace smoothing %s%d", x ? "1/" : "", x ? 1 << x : 0); }
        else if (streq(av[1], "3d") || streq(av[1], "2d")) { rad_scope3d = streq(av[1], "3d"); rad_ui_mark(); dprintf("radio: scope %s", rad_scope3d ? "3D waterfall" : "2D spectrum + waterfall"); }
        else if (streq(av[1], "view") || streq(av[1], "main")) { ui_go(streq(av[1], "view") ? SC_SCOPE : ui_home); dprintf("radio: %s view", rad_view ? "SCOPE" : "main"); }
        else if (streq(av[1], "time")) { dprintf("radio: scope frame drawn in %u us (longest %u us), %s; frames received %u drawn %u; 3D runs drawn %d hidden %d", rad_scope_us,
                                                 rad_scope_us_max, rad_scope3d ? "3D" : "2D", rad_scope_frames, rad_scope_drawn, rad_3d_cols, rad_3d_hidden); rad_scope_us_max = 0; }
        else usage();
    }
    else if (streq(av[0], "width") || streq(av[0], "shift")) {
        int v = 0, neg = av[1] && av[1][0] == '-';
        if (!av[1] || !num(av[1] + neg, 0, 8000, &v)) { usage(); return; }
        if (neg) v = -v;
        if (!need_on()) return;
        if (streq(av[0], "width") ? rad_pbt(v, rad_shift) : rad_pbt(rad_width, v)) dprintf("radio: %s", rad_msg);
        else dprintf("radio: pass band width %d Hz (0 = the filter's), shift %d Hz", rad_width, rad_shift);
    }
    else if (streq(av[0], "meter") && av[1] && streq(av[1], "test")) {     /* the step response of the firmware's own needle model */
        for (int d = 0; d < MDYN_N; d++) {
            int r, o, st;
            if (av[2] && !word_is(av[2], mdyn_name[d])) continue;
            needle_steptest(d, MQ / 10, MQ * 7 / 10, &r, &o, &st);           /* a mid-scale step: no end-stop pin in the way */
            dprintf("radio: meter %s step 0.1 -> 0.7: rise 10-90 %% %d ms, overshoot %d.%d %%, settling 2 %% %d ms", mdyn_name[d], r, o / 10, o % 10, st);
            needle_steptest(d, MQ * 7 / 10, MQ / 10, &r, &o, &st);
            dprintf("radio: meter %s step 0.7 -> 0.1: fall 90-10 %% %d ms, undershoot %d.%d %%, settling 2 %% %d ms", mdyn_name[d], r, o / 10, o % 10, st);
        }
    }
    else if (streq(av[0], "smeter")) {      /* the calibration (docs/SMETER_CAL.md) as the firmware computes it: calc <Hz> <raw> [pre] [att] | text <Hz> <dBm> */
        uint32_t f; int r, fl, d, neg;
        char s[12];
        if (av[1] && streq(av[1], "calc") && av[2] && !parse_freq(av[2], &f) && num(av[3], 0, 1023, &r)) {
            int pre = 0, att = 0;
            for (int i = 4; i < ac; i++) { if (streq(av[i], "pre")) pre = 1; else if (streq(av[i], "att")) att = 1; }
            d = smeter_dbm10(f, (unsigned)r, pre, att, &fl);
            smeter_text(f, d, s, sizeof s);
            dprintf("radio: smeter %u Hz raw %d%s%s: row %d, %s%d.%d dBm = %s%s (scale %d)", f, r, pre ? " PRE" : "", att ? " ATT" : "", smeter_row(f), d < 0 ? "-" : "",
                    (d < 0 ? -d : d) / 10, (d < 0 ? -d : d) % 10, fl ? "<" : "", s, smeter_scale(f, d));
        }
        else if (av[1] && streq(av[1], "text") && av[2] && !parse_freq(av[2], &f) && av[3] && (neg = av[3][0] == '-', num(av[3] + neg, 0, 300, &d))) {
            d = (neg ? -d : d) * 10;
            smeter_text(f, d, s, sizeof s);
            dprintf("radio: smeter %u Hz %d dBm = %s (scale %d)", f, d / 10, s, smeter_scale(f, d));
        }
        else if (av[1] && (streq(av[1], "dbm") || streq(av[1], "nodbm"))) { rad_dbm = streq(av[1], "dbm") && !(av[2] && streq(av[2], "off")); dprintf("radio: S-meter dBm readout %s", rad_dbm ? "on" : "off"); }
        else usage();
    }
    else if (streq(av[0], "meterdyn")) { int d = -1; for (int i = 0; i < MDYN_N; i++) if (av[1] && word_is(av[1], mdyn_name[i])) d = i; if (d < 0) { usage(); return; } rad_meter_dyn = d; dprintf("radio: meter dynamics %s", mdyn_name[d]); }
    else if (streq(av[0], "meterstyle")) { if (!av[1] || (!streq(av[1], "bar") && !streq(av[1], "needle"))) { usage(); return; } rad_meter_style = streq(av[1], "needle"); rad_ui_fresh(); dprintf("radio: meter style %s", av[1]); }
    else if (streq(av[0], "metersel") || streq(av[0], "meterval")) {      /* metersel <name>; meterval <name> <value>: test values (no transmit) */
        int m = -1;
        for (int i = 0; i < MT_N; i++) if (av[1] && word_is(av[1], meter_defs[i].name)) m = i;
        if (m < 0) { usage(); return; }
        if (streq(av[0], "metersel")) { rad_meter_sel = m; rad_ui_fresh(); dprintf("radio: meter %s shown", meter_defs[m].name); }
        else {
            int neg = av[2] && av[2][0] == '-', v;
            if (m == MT_S || !av[2] || !num(av[2] + neg, 0, 100000, &v)) { usage(); return; }
            rad_mval[m] = neg ? -v : v;
            dprintf("radio: meter %s reading %d (test value: this firmware does not transmit)", meter_defs[m].name, rad_mval[m]);
        }
    }
    else if (streq(av[0], "meter")) { if (!num(av[1], 0, 10, &x)) { usage(); return; } rad_meter_hz = x; t_meter = 0; dprintf("radio: S-meter %d readings a second%s", x, x ? "" : " (off: no status poll on RSPI3)"); }
    else if (streq(av[0], "keys")) { if (!av[1] || (!streq(av[1], "on") && !streq(av[1], "off"))) { usage(); return; } rad_keys_on = streq(av[1], "on"); dprintf("radio: key requests to the sub-CPU %s", rad_keys_on ? "on" : "off (MULTI / AF push do nothing)"); }
    else if (streq(av[0], "tx") || streq(av[0], "ptt")) { rad_tx_pressed(); dprintf("radio: TX disabled - this firmware does not transmit (owner's rule)"); }
    else if (streq(av[0], "freq")) { if (!av[1] || parse_freq(av[1], &hz)) { usage(); return; } if (need_on()) { set_freq(hz); status(); } }
    else if (streq(av[0], "band")) {
        if (!av[1]) { usage(); return; }
        if (!need_on()) return;
        if (streq(av[1], "up")) rad_band_go(1);
        else if (streq(av[1], "down")) rad_band_go(-1);
        else {
            int b = -1;
            for (int i = 0; i < NBAND; i++) if (word_is(av[1], bands[i].name)) b = i;
            if (b < 0) { usage(); return; }
            note_band();
            goto_reg(b);
        }
        status();
    }
    else if (streq(av[0], "mode")) { int m; if (!av[1] || (m = mode_of(av[1])) < 0) { usage(); return; } if (need_on()) { set_mode(m, 0); status(); } }
    else if (streq(av[0], "fil")) { if (!num(av[1], 1, 3, &x)) { usage(); return; } if (need_on() && mif_set_filter(x) == MIF_OK) { rad_fil = x; note_band(); status(); } }
    else if (streq(av[0], "step")) { if (!num(av[1], 10, 10000, &x) || (x != 10 && x != 100 && x != 1000 && x != 10000)) { usage(); return; } rad_step = x; dprintf("radio: step %s", step_text(x)); }
    else if (streq(av[0], "af")) { if (!num(av[1], 0, 255, &x)) { usage(); return; } if (rad_on) rad_set_af(x); else rad_af = x; dprintf("radio: AF %d%s", rad_af, rad_muted ? " (muted)" : ""); }
    else if (streq(av[0], "mute") || streq(av[0], "unmute")) {
        int on = streq(av[0], "mute");
        if (rad_on) { if (on != rad_muted) rad_set_mute(on); } else rad_muted = on;
        dprintf("radio: MUTE %s", rad_muted ? "ON" : "off");
    }
    else if (streq(av[0], "pre") || streq(av[0], "att")) {
        int on = av[1] && streq(av[1], "on");
        if (!av[1] || (!on && !streq(av[1], "off"))) { usage(); return; }
        if (!need_on()) return;
        if (streq(av[0], "pre") ? rfp_set_preamp(on) : rfp_set_att(on)) dprintf("radio: %s: RF front end not up (%s)", av[0], rfp_error());
        status();
    }
    else usage();
    rad_ui_mark();
}
