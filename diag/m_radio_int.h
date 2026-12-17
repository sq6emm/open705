/* open705 - module RADIO, the interface between its control part (m_radio.c: receiver actions, start / stop, priming, RADIO.CFG,
 * console) and its operator UI (m_radio_ui.c: page, touch, knobs, keys, band grid, menu). Design: docs/UI_DESIGN.md.
 * RECEIVE ONLY: nothing here reaches a transmit function; the UI's TX element only calls rad_tx_pressed(). */
#ifndef M_RADIO_INT_H
#define M_RADIO_INT_H
#include <stdint.h>
#include "m_ifdsp.h"

#define RAD_NBAND 15
#define RAD_NSTACK 3                        /* band stack registers per band */
enum { RAD_KF_AF, RAD_KF_RF, RAD_KF_SQL, RAD_KF_N };      /* what the AF/RF-SQL knob (DIAL-B) adjusts */

struct rad_band { const char *name; uint32_t lo, hi, def; uint8_t mode; };
struct rad_vfo { uint32_t hz; uint8_t mode, fil; };
extern const struct rad_band rad_bands[RAD_NBAND];

/* ---- state (read by the UI and the tests) */
extern int rad_tx_presses, rad_primed;
extern int rad_on, rad_page_shown, rad_knobs, rad_band, rad_mode, rad_fil, rad_step, rad_af, rad_muted;
extern uint32_t rad_hz;
extern int rad_vfo;                         /* 0 = A, 1 = B: the active VFO */
extern struct rad_vfo rad_other;            /* the inactive VFO */
extern int rad_agc, rad_rf, rad_sql, rad_nb, rad_nr, rad_kfn;  /* AGC MIF_AGC_*, RF gain 0..255, squelch 0..255, NB / NR 0/1, knob function */
extern int rad_scope, rad_span, rad_scope_rate;
extern int rad_scope_ref, rad_scope_floor, rad_scope_clip;
/* meters with a mechanical movement (m_meter.h): the one shown (tap on the meter cycles S / Po / SWR / ALC / COMP / Id / Vd),
 * BAR or NEEDLE drawing, FAST / ANALOG / SLOW dynamics, Po peak (PEP) hold; readings of the transmit meters come only from
 * tests / models (`radio meterval`): this firmware never transmits */
extern int rad_meter_sel, rad_meter_style, rad_meter_dyn, rad_pep;
extern int32_t rad_mval[9];                 /* (MT_N: S Po SWR ALC COMP Id Vin Vd Iin) */
void rad_meter_physics(uint32_t t);         /* every main-loop pass: fixed 100 Hz steps of every needle */
/* the calibrated S-meter (docs/SMETER_CAL.md, IARU R1): dBm x 10 from the last reading, its text, its meter scale */
extern int rad_dbm;                         /* 1 = show dBm next to the S-units (menu / smeterdbm=) */
int  rad_s_dbm10(int *floor);
void rad_s_text(char *o, int cap);          /* "S9+20" / "<S3" (noise floor) / "S9+20 -53dBm" with rad_dbm */
int  rad_s_scale(void);                     /* 0..255 for the needle; 0 when there is no valid reading */   /* 08F: REF offset dB, computed floor (bin units), left-edge bins clipped */
extern int rad_width, rad_shift, rad_pbt_fn;      /* pass band: width (0 = the filter's), shift Hz; DIAL-A adjusts shift (0) or width (1) */    /* phase 2: panorama view on (our IF-DSP only), span code 0..3, rate code 1..3 */
extern int rad_night, rad_bl, rad_aflimit, rad_dialdiv, rad_meter_hz, rad_keys_on;
extern int rad_stack_pos[RAD_NBAND];        /* the band stack register in use, per band */
extern struct rad_vfo rad_stack[RAD_NBAND][RAD_NSTACK];   /* hz 0 = empty */
extern char rad_msg[41]; extern uint32_t rad_msg_t;
extern struct mif_meter rad_meter; extern int rad_meter_r; extern uint32_t rad_t_start;
extern const char *const rad_mname[MIF_NMODES];

/* ---- actions (m_radio.c), all through mif_* / rfp_* / sub_backlight */
void rad_say(const char *fmt, ...);
int  rad_band_of(uint32_t hz);
const char *rad_step_text(int st);
void rad_freq_text(uint32_t hz, char *o, int cap);
int  rad_set_freq(uint32_t hz);
void rad_tune_by(int steps);
void rad_mode_next(void), rad_fil_next(void), rad_step_next(void), rad_agc_next(void), rad_agc_set_off(void);
void rad_band_go(int dir);                  /* next / previous band (its stack register in use) */
void rad_band_pick(int b);                  /* band grid: another band = its register in use; the band in use = its next register */
void rad_set_af(int af), rad_set_rf(int rf), rad_set_sql(int sql), rad_set_mute(int on);
void rad_knob(int counts);                  /* DIAL-B: the knob function's value */
void rad_pre_toggle(void), rad_att_toggle(void), rad_nb_toggle(void), rad_nr_toggle(void);
void rad_vfo_swap(void), rad_vfo_copy(void);
void rad_tx_pressed(void);
int  rad_pbt(int width, int shift);         /* 0 ok: word 20 edges (SSB / AM); -1 not in this mode */
void rad_pbt_knob(int counts);              /* DIAL-A: shift 25 Hz / width 50 Hz a count */
void rad_pbt_reset(void);
int  rad_scope_set(int on);                 /* 0 ok; refused without our IF-DSP program */
void rad_span_next(void), rad_rate_next(void);
const char *rad_span_text(int span);
void rad_backlight(int level);              /* 0..100, through the sub-CPU (FC 00) */
void rad_ui_start(void), rad_ui_stop(void); /* ON / OFF of the page */

/* ---- the page (m_radio_ui.c), called by m_radio_poll() while the page is shown */
void rad_ui_enter(void), rad_ui_leave(void), rad_ui_fresh(void), rad_ui_mark(void), rad_knobs_off(void);
void rad_ui_input(uint32_t t);              /* touch, dial, DIAL-B / DIAL-C, panel keys */
void rad_ui_draw(uint32_t t);
extern char rad_text[9][41];                /* what the page shows, as text (tests) */
extern int rad_bar_px, rad_peak_px;
void m_radio_sample(void);
int32_t rad_needle_q16(int m);              /* the meter's needle position, Q16 of its scale */
void rad_meter_value_text(char *o, int cap);
void rad_meter_label(char *o, int cap);      /* 08L: the meter strip's left label = the value ("S9+20" / "-53 dBm" / "Po 5.0W") */
extern uint32_t rad_knob_t;                 /* the AF/RF/SQL knob's last use (ms | 1; 0 = never) */
extern int rad_pop_kind;                    /* the knob popup: 0 none, 1 VOLUME, 2 RF GAIN, 3 SQUELCH, 4 PBT SHIFT, 5 PBT WIDTH */
extern uint32_t rad_pop_t;
void rad_pop(int kind);                     /* show it (again) now *//* the shown meter's value ("S9+20", "Po 5.0W", "HELD", ...) */

/* ---- the screens (0.8I: layouts m_ui_lay.c / m_ui.h, widgets m_radio_view.c) */
extern int rad_view, rad_scope3d, rad_view_can, rad_3d_cols, rad_3d_hidden, rad_overlay, rad_sel, rad_menu_page;
extern uint32_t rad_scope_us, rad_scope_us_max, rad_scope_drawn, rad_scope_frames;
void rad_view_meter_reset(void);
int  rad_fil_hz(void);                      /* the pass band's width, Hz */
int  rad_own_dsp(void);                     /* 1 = our IF-DSP program is the boot source (the panorama is possible) */
extern int rad_scopeauto;                   /* 1 = the home strip starts the panorama with our IF-DSP (scopeauto=) */
extern int rad_bootmute;                    /* 1 = after power-on AF 0 + MUTE (the night rule, default; bootmute=) */
int  rad_scope_strip(void);                 /* the panorama on, staying on the home screen; 0 ok */
extern int rad_wf_speed, rad_3d_speed, rad_scope_acc, rad_scope_smooth;   /* history speeds (index 20 .. 0.5 lines/s), avg / peak, smoothing */
extern uint32_t rad_hist_lines;
extern int rad_wfmap, rad_scope_range;      /* 08L: colour map 0 classic / 1 mono / 2 theme (NIGHT: red); range index 30/45/60/75 dB */
int  rad_range_db(void);
const char *rad_speed_text(int i);
#define RAD_NSPAN 9                         /* span codes 0..3 = 48 / 24 / 12 / 6 kHz, 4..8 = 100 / 250 / 500 kHz / 1 / 2 MHz */
int  rad_span_hz(int span), rad_span_ok(int span), rad_zoom_level(int span), rad_span_of_level(int lvl);
#endif
