/* open705 product firmware - the operator UI of main/firmware/app (milestone M1.5): the layout-file screens, themes, Nunito anti-aliased
 * fonts, anti-aliased graphics, meters with needle physics, the knob popup, the menu editors. Ported from diag (copy-adapt; diag
 * keeps its own): m_ui.h, m_radio_int.h, m_meter.h, m_aa.h, m_font.h, m_gfx.h are gathered below unchanged in what they declare.
 * The UI reaches the radio ONLY through main/firmware/api (api.h): the diag names it used for the receiver (mif_* / rfp_* / power_*) are the
 * application's own functions here (radio.c), each a command to the RT-core or a value from its events. No driver header, no
 * register, no file system: `make boundary` checks it. */
#ifndef APP_UI_H
#define APP_UI_H
#include <stdint.h>
#include <stdarg.h>
#include "app.h"

/* ---- the diag platform names the copied files use, as the application's own (fmt.c, radio.c, gfx.c); renamed at link level so
 * that they never meet the RT-core's functions of the same diag names in the one image */
#define log_printf app_logf
#define ms_now     app_ms
#define streq      app_streq
#define snprintf_  app_snprintf
#define vsnprintf_ app_vsnprintf
#define rfp_preamp app_rfp_preamp
#define rfp_att    app_rfp_att
#define power_vd_mv app_power_vd_mv
#define LCD_W ((int)O705_LCD_W)
#define LCD_H ((int)O705_LCD_H)
#define RGB(r, g, b) RGB565(r, g, b)
#define FASTBSS __attribute__((section(".fastbss")))   /* a zeroed buffer in CACHED RAM (link.ld .fastbss 0x20560000, 128 KiB): the UI's pixel work */
#define FASTFB  __attribute__((section(".fastfb")))    /* 20261220v17: the gfx canvas (link.ld .fastfb 0x205C0000, cached, 256 KiB) */
#define LCD_COLS 40
uint32_t ms_now(void);                      /* the RT-core's millisecond clock (api_time_ms) */
#ifndef MSTAMP_H                            /* 20261225: = rtcore/mstamp.h (app/ includes only api/ and its own headers) */
#define MSTAMP_H
static inline uint32_t ms_stamp_of(uint32_t now) { return now ? now : 1u; }   /* a timestamp, 0 = none: never later than now */
#endif
int  snprintf_(char *b, int cap, const char *fmt, ...);
int  vsnprintf_(char *b, int cap, const char *fmt, va_list ap);
int  streq(const char *a, const char *b);
int  ustrlen(const char *s);
#define strlen(s) ustrlen(s)
void *memcpy(void *d, const void *s, __SIZE_TYPE__ n);
void *memset(void *d, int c, __SIZE_TYPE__ n);
void *memmove(void *d, const void *s, __SIZE_TYPE__ n);
void log_printf(const char *fmt, ...);      /* the application's own log ring (app_log, read by the tests) */
#define dprintf log_printf

/* ---- the receiver as the application sees it (radio.c): names of diag's m_ifdsp.h kept for the copied code */
enum { MIF_LSB, MIF_USB, MIF_CW, MIF_CWR, MIF_RTTY, MIF_RTTYR, MIF_AM, MIF_FM, MIF_WFM, MIF_DV, MIF_USBD, MIF_NMODES };   /* (20261218: MIF_USBD = USB-D, the USB data mode: API O705_MODE_USBD) */
#define MIF_SSB_USB(m) ((m) == MIF_USB || (m) == MIF_USBD)   /* USB demodulation (USB, USB-D) */
enum { MIF_OK = 0, MIF_E_OFF = -1, MIF_E_ARG = -2, MIF_E_LINK = -3 };
enum { MIF_AGC_OFF, MIF_AGC_FAST, MIF_AGC_MID, MIF_AGC_SLOW };
#define MIF_F_MIN  30000u
#define MIF_F_MAX  470000000u
#define MIF_SCOPE_BINS 240                  /* (= O705_SCOPE_BINS, as an int) */
struct mif_meter { uint16_t raw; uint32_t polls; };
int  mif_held(void);                        /* EV_STATE rx == HELD (PLL not locked from 25 MHz up) */
int  rfp_preamp(void), rfp_att(void);       /* EV_STATE flags */
int  mif_scope(int rate, int span, int avg);/* STREAM_OPEN / SCOPE_CFG / STREAM_CLOSE; MIF_OK = sent */
int  mif_scope_frame(uint8_t bins[MIF_SCOPE_BINS], unsigned *span, unsigned *flags, uint32_t *frames);   /* 1 = a new frame */
int  power_vd_mv(void), power_iin_ma(void), power_ibat_ma(void);   /* EV_POWER / EV_METER, -1 = not given */
struct app_pw { uint16_t vin_mv; };
extern struct app_pw pw;                    /* pw.vin_mv: the DC jack (0 = not known) */
int  m_gps_rtc_read(uint32_t *e);           /* no time source in M1.5: -1 */
int  m_gps_rtc_write(uint32_t u, int k); int m_gps_tz(void);
int  mif_usb_af_get(void), mif_usb_af(int on);
int  m_boot_fpga_auto(const char *p, uint32_t c, char *why, int cap), m_boot_dsp_auto(const char *p, uint32_t c, char *why, int cap);
typedef __SIZE_TYPE__ size_t;
void m_radio_sample(void);                  /* api_sample(): the RT-core samples the encoders while the UI draws long */
extern int ui_lcd_ok, ui_hold;
extern uint32_t ui_sheet_t;
const char *app_dsp_name(void);             /* "24B" (built in) */
/* ==== from main/diag/m_ui.h ==== */
/* open705 - RADIO's data-driven screens (0.8I, docs/UI_LAYOUT_FORMAT.md): widgets drawn in C, placed by layout files
 * (\OPEN705\UI\<SCREEN>.LAY, built-in copies in main/diag/ui/), coloured by theme files (THEME_<NAME>.PAL). A layout line is one widget:
 *   <type> <id> <x> <y> <w> <h> [key=value ...]
 * The engine (m_ui_lay.c) parses once and caches; the renderer (m_radio_view.c) redraws a widget only when what it shows changed. */
#ifndef M_UI_H
#define M_UI_H
#include <stdint.h>

enum { W_BOX, W_SEP, W_LABEL, W_FREQ, W_VFOTAG, W_METER, W_NEEDLE, W_SCOPE, W_KEY, W_TILE, W_LIST, W_BAR, W_DECO, W_WFALL, W_APRSL, W_MAP, W_LEVEL, W_AXES, W_TRACE, W_SKY, W_SNR, W_AMETER, W_NTYPE };   /* (20261222v95: W_AMETER the METER screen's analog meter, ameter.c) */   /* (20261220: the MOTION screen's level, XYZ bars, trace (motion.c); the GPS screen's sky plot, SNR bars (gnssview.c)) */   /* (20261218: W_APRSL the APRS station list, W_MAP the map: aprsview.c) */   /* (M3: W_DECO the decode list, W_WFALL the decoder waterfall strip, dgview.c) */
/* fonts: Nunito anti-aliased (tools/fontgen.py: the first seven, same order) + the 7-segment digits of 0.8I as an option */
enum { F_SMALL, F_LABEL, F_BIG, F_DIGL, F_DIGM, F_DIGS, F_HUGE, F_SEGL, F_SEGM, F_SEGS, F_N };
/* theme colour slots */
enum { K_BG, K_TEXT, K_DIM, K_LINE, K_ACCENT, K_CYAN, K_KEY, K_KEYB, K_SCOPE, K_WF, K_HZ, K_BARBG, K_FILL, K_SHADE, K_SEL, K_WFHI, K_KEYON, K_CUR, K_TXWARN, K_TXOFF, K_N };   /* (K_CUR, v08: the current value of a choice list; 20261219 K_TXWARN / K_TXOFF: the main frequency outside the amateur bands / where TX is not possible) */
#define UI_NONE  (-1)                      /* colour: not drawn */
#define UI_RGB   0x10000                   /* colour: UI_RGB | rgb565 = a literal colour */
enum { SC_MAIN, SC_SCOPE, SC_ANALOG, SC_DUAL, SC_BAND, SC_MENU, SC_XVTR, SC_FREQ, SC_GROUP, SC_EDIT, SC_CHOICE, SC_POPUP, SC_FUNC, SC_MPOP, SC_DIGI, SC_KBD, SC_MODE, SC_FIL, SC_DGMODE, SC_DGSUB, SC_DGIMG, SC_FDV, SC_APRS, SC_MAP, SC_PMR, SC_DATV, SC_MOTION, SC_GPS, SC_METER, SC_N };   /* (20261222v95: SC_METER the analog meter screen, ameter.c, ui/METER.LAY) */   /* (20261220: SC_MOTION the MOTION / LEVEL screen, motion.c; SC_GPS the GPS screen, gnssview.c) */   /* (20261220 merge: SC_DATV the DATV screen, datvview.c) */   /* (20261219 merge: SC_PMR the PMR446 screen, pmr.c) */   /* (20261219 merge: SC_APRS / SC_MAP the APRS screens, aprsview.c) */   /* (20261218: SC_FDV the FreeDV screen, fdview.c) */   /* (20261218: SC_DGIMG the picture view of SSTV / WEFAX, dgview.c) */   /* (20261218: SC_MODE / SC_FIL the mode and filter pickers of home screen B) */   /* (M3: SC_DIGI the decoder screen, dgview.c; 20261216v04: SC_KBD the keyboard of the text fields, menu.c) */
/* (SC_POPUP is not a screen: the knob popup's layout, drawn over the screen shown; v24: SC_FUNC = the FUNCTION key's tiles, SC_MPOP =
 * the MULTI pop-up - not a screen either: drawn over the screen shown like the knob popup) */
#define UI_MAXW 56                          /* widgets a screen */

struct uiw {
    uint8_t type, font, align, bind, on, flags;     /* flags: bit 0 = the context key (accent frame) */
    uint8_t tap, hold;                              /* actions */
    int16_t x, y, w, h, rows;
    int32_t barg, targ, harg;                       /* the bind's / the actions' argument */
    int32_t fg, bg, bd;
    char text[40];
    uint32_t sig;                                   /* what is on the screen now (hash); 0 = draw it */
};
struct uiscr { uint8_t n, sd; struct uiw w[UI_MAXW]; };

extern struct uiscr ui_scr[SC_N];
extern const char *const ui_scr_name[SC_N];
extern int ui_cur, ui_home;                 /* the screen shown; the home screen (MAIN / ANALOG / DUAL) */
extern int rad_theme, rad_uiset;            /* theme 0 DAY 1 NIGHT 2 PHOSPHOR 3 AMBER; layout set 0 built-in only, 1 SD card first */
extern uint16_t ui_pal[K_N];                /* the theme's colours (RGB565) */
extern char ui_err[160];                    /* the layout / theme errors of the last load ("" = none) */

/* the engine (m_ui_lay.c) */
void ui_load(void);                         /* built-ins, then (rad_uiset) the SD card's files; never fails: a bad file -> built-in + ui_err */
void ui_theme_set(int t);
void ui_go(int screen);                     /* show a screen (redrawn whole) */
void ui_stack_clear(void);                  /* v97: nothing to go back to (EXIT = home) */
const char *ui_action_name(int a);
int  ui_action(int a, int arg, int is_long);/* run a named action (also for the physical keys); 1 = done */
int  ui_bind_text(int b, int arg, char *o, int cap);     /* a bind's text; returns its state (on=) */
uint16_t ui_col(int32_t c);
/* actions */
enum { A_NONE, A_MENU, A_SCREEN, A_BACK, A_MODE_NEXT, A_MODE_PREV, A_FIL_NEXT, A_FIL_PREV, A_AGC_NEXT, A_AGC_OFF, A_PRE, A_ATT, A_NB, A_NR,
       A_MUTE, A_KNOB_NEXT, A_VFO_SWAP, A_VFO_COPY, A_STEP_NEXT, A_STEP_PREV, A_SCOPE, A_SCOPE3D, A_SPAN_NEXT, A_REF_NEXT, A_METER_NEXT,
       A_METER_STYLE, A_METER_SEL, A_TX, A_RADIO, A_BAND_STACK, A_BAND_GO, A_BAND_NEXT, A_BAND_PREV, A_ENTRY_DIGIT, A_ENTRY_DOT,
       A_ENTRY_DEL, A_ENTRY_CLR, A_ENTRY_UNIT, A_ENTRY_ENTER, A_MENU_PREV, A_MENU_NEXT, A_XVTR_PREV, A_XVTR_NEXT, A_THEME_NEXT,
       A_HOME_NEXT, A_NA, A_FREQ_ENTRY, A_GROUP_OPEN, A_EDIT_DEC, A_EDIT_INC, A_EDIT_OK, A_EDIT_CANCEL, A_EDIT_LEFT, A_EDIT_RIGHT,
       A_CFG_SAVE, A_XVTR_EDIT, A_SCOPE_SPEED, A_TUNE, A_FUNC, A_QUICK, A_FN_GO, A_MPOP, A_DG_MODE, A_DG_BAND, A_DG_CLR, A_DG_TIME,
       A_KBD_KEY, A_KBD_SHIFT, A_KBD_DEL, A_KBD_PAGE, A_KBD_SPACE, A_KBD_SHOW, A_SHEET, A_MODE_SET, A_FIL_SET, A_DG_SET, A_DG_SUB, A_DG_PAGE, A_FDV, A_APRS, A_PMR, A_DATV_SR, A_DATV_FEC, A_DATV_INFO, A_ACCEL, A_GNSS, A_METER_PEAK, A_N };   /* (20261222v95: A_METER_PEAK the METER screen's peak needle on / off) */   /* (20261220: A_ACCEL / A_GNSS the MOTION / GPS screens) */   /* (A_TUNE v12: the carrier key; v24: FUNCTION / QUICK / MULTI; v04: A_KBD_* the keyboard, menu.c) */
/* binds */
enum { B_NONE, B_TEXT, B_MODE, B_MODE_SUB, B_FILTER, B_FIL_SUB, B_AGC, B_PAMP, B_FLAGS, B_VD, B_UTC, B_RX, B_VFO, B_VFO_SUB, B_STEP, B_RIT,
       B_BAND, B_INFO, B_METER_VALUE, B_METER_NAME, B_FREQ_MAIN, B_FREQ_SUB, B_SCOPE_LO, B_SCOPE_HDR, B_SCOPE_HI, B_PAGE, B_ENTRY,
       B_ENTRY_TUNE, B_XVTR_NAME, B_XVTR_RF, B_XVTR_IF, B_XVTR_LO, B_XVTR_ERR, B_XVTR_TX, B_XVTR_PWR, B_XVTR_N, B_BANDTILE, B_THEME,
       B_HOME, B_MSG, B_SMETER, B_MUTE, B_NB, B_NR, B_PRE, B_ATT, B_SCOPE_ON, B_3D, B_NIGHT, B_ON, B_SELBAND,
       B_MENU_TILE, B_MENU_PATH, B_EDIT_NAME, B_EDIT_VALUE, B_EDIT_HELP, B_SAVED, B_DSP_OWN, B_VDPA, B_IIN, B_KNOB, B_POP_NAME, B_POP_VALUE, B_POP_LEVEL, B_TX,
       B_FN_TILE, B_MPOP_TITLE, B_MPOP_NAME, B_MPOP_VALUE, B_DG_MODE, B_DG_FREQ, B_DG_INFO, B_DG_UTC,
       B_KBD_KEY, B_KBD_TEXT, B_KBD_COUNT, B_KBD_SHIFT, B_KBD_PAGE, B_KBD_SHOW, B_FILW, B_BATT, B_TXPWR, B_SCOPE_TICK, B_MODETILE, B_FILTILE, B_BANDSHEET, B_VFOIND, B_DGTILE, B_DGSUB, B_XVTR_TXD, B_DGPAGE, B_FDV, B_APRS, B_PMR, B_DATV_FREQ, B_DATV_SVC, B_DATV_LOCK, B_DATV_SR, B_DATV_FEC, B_DATV_INFO, B_DATV_STAT, B_RDS, B_ACCEL, B_GNSS, B_AGCV, B_PAMPV, B_SPANV, B_VIEWV, B_METER_LINE, B_N };   /* (20261222v95: the value chips of SCOPE - AGC, P.AMP / ATT, span, 2D / 3D - and the METER screen's bottom line) */   /* (20261220: B_ACCEL / B_GNSS) */   /* (B_VD = "vin": the DC jack; B_VDPA = "vd": the PA supply; v04: B_KBD_* the keyboard, menu.c) */

/* the renderer (m_radio_view.c) */
void ui_draw_widget(const struct uiw *w, int full);  /* full: whatever it showed before */
void ui_view_meter(int full);               /* the meter widgets of the screen (30 / s) */
void ui_view_scope_frame(const uint8_t *bins, int floor, int draw);
void ui_view_scope_idle(void);              /* 20261219v14: a main-loop pass without a frame: the next strip of a 3D surface begun */
int  ui_freq_digit_step(const struct uiw *w, int x);
void ui_scope_rect(int *x, int *y, int *w, int *h, int *spec);     /* the current screen's scope widget (w 0 = none) */

/* the settings menu (m_settings.c, 0.8J): groups -> items -> value editors; RADIO.CFG written back atomically (.BAK kept).
 * The list widget shows the items of the open group (rad_menu_*: count / name / value / open). */
int  rad_menu_count(void);
int  rad_menu_cur(int i);                   /* v08: 1 = row i is the current value of the choice list being edited */
#define F_BOLD 100                          /* v08: the bold list font (uf index UF_BOLD of build/fonts_fw/ui_fonts.h) */
#define UF_BOLD 7
const char *rad_menu_item(int i);
void rad_menu_val(int i, char *o, int cap);
void rad_menu_do(int i, int dir);           /* open item i of the group: its editor, or run its action */
extern int set_grp, set_dirty;              /* the open group; 1 = a stored setting changed since the last save */
/* v24 (owner 2026-12-14): QUICK = a list of the common settings (the GROUP screen on a fixed list of items); the MULTI pop-up = 2..4
 * settings of the screen shown, drawn over it: MULTI turns change the selected one in place, MULTI push = the next one (after the last:
 * closed), EXIT / a touch / 10 s idle close it; a change is kept like a menu change (RADIO.CFG when it closes) */
void rad_quick_open(void);
/* 20261225 (GitHub issue 7): the tape recorder's operator side (app/recui.c; the recorder is the RT-core's rtcore/rec.c) */
extern int rec_ui_on, rec_ui_n, rec_ui_split, rec_ui_tx;
extern char rec_ui_stat[64], rec_ui_name[12][24];
int  rec_ui_load(const char *k, const char *v);
void rec_ui_poll(uint32_t t, int list_shown);
void rec_ui_list(void), rec_ui_toggle(void), rec_ui_stop_play(void), rec_ui_play(int i), rec_ui_set(int split, int tx), rec_ui_row(int i, char *o, int cap);
int  rec_ui_ind(char *o, int cap);
extern int rad_mpop;                        /* 1 = the MULTI pop-up is shown */
extern uint32_t rad_mpop_t;                 /* its last activity (ms) */
extern uint32_t rad_mpop_opens, rad_mpop_closes, rad_mpop_timeouts, rad_mpop_resets;   /* v02 */
extern int rad_mstep;                       /* v02: MULTI tuning step, Hz (0 = Auto: 10 x the VFO step) */
void rad_multi_tune(int d);                 /* v02: MULTI turn with the pop-up closed */
uint32_t rad_multi_step(void);              /* v02: the MULTI step in use, Hz */
void rad_mpop_push(void), rad_mpop_turn(int d), rad_mpop_close(void);
int  rad_mpop_rows(void), rad_mpop_sel(void);
void rad_mpop_row(int i, char *name, char *val, int cap);
#define RAD_FN_N 10                         /* v24: the FUNCTION tiles */
void rad_fn_go(int i);
int  set_ngroups(void);
void set_group_text(int g, char *o, int cap);   /* "name|summary" for a tile */
int  set_group_back(void);                    /* 20261216v05: BACK on MENU > Bluetooth > Headset = MENU > Bluetooth: 1 = done */
void set_edit_step(int dir), set_edit_cursor(int dir), set_edit_ok(void), set_edit_cancel(void);
void set_edit_texts(char *name, char *val, char *help, int cap);
/* 20261216v04: the on-screen keyboard of the text fields (K_STR, KBD.LAY): its actions (A_KBD_*, 1 = done), its binds (B_KBD_*: the text,
 * returns the state for on=), 1 = an editor is open (EXIT on the keyboard = CANCEL) */
int  kbd_action(int a, int arg);
int  kbd_bind(int b, int arg, char *o, int cap);
int  set_editing(void);
int  set_save(char *why, int cap);          /* 0 = RADIO.CFG written (old one as RADIO.BAK) */
void set_xvtr_open(int field);              /* XVTR screen: edit field 0 name, 1 IF, 2 RF, 3 LO error, 4 TX delay, 5 power of the shown profile */
/* transverter profiles (20261218v30, owner 2026-12-18): stored as xvtr1..4 = "v2,name,if_khz,rf_khz,loerr_hz,txdelay_ms,pwr_mw" (the old
 * 6-field "name,rflo_khz,rfhi_khz,if_khz,loerr_hz,pwr_mw" still loads: RF = the old RF from). A profile is a band when IF and RF are set
 * and differ (xvtr.c, declared at the end of this file): selected on the BAND sheet it is ACTIVE - the radio tunes the IF, the operator
 * sees and enters the RF. */
struct xvtr { char name[10]; uint32_t if_khz, rf_khz; int32_t lo_err_hz; uint16_t txdelay_ms, pwr_mw; };
extern struct xvtr ui_xv[4];
extern int ui_xv_cur;
void rad_civ_xv_commit(int profile, uint32_t hz);
int rad_ham_of(uint32_t hz, int region);
void set_xvtr_reset(void);
void set_put_key(const char *k);            /* 20261223v04: one managed key to the store (SETTINGS_PUT of its line, menu.c) */
int  set_xvtr_parse(int n, const char *v);  /* the stored line (either format); 0 ok */
/* touch log (m_touchlog.c): `touch log on|off`, raw x / y / pen (+ z1 z2 if IC41 answers ADS7846 0xB0 / 0xC0) at 25 Hz */
void m_touch_cmd(char *arg);
void m_touch_log_poll(void);
extern int touch_log_on;
#endif
/* ==== from main/diag/m_radio_int.h ==== */
/* open705 - module RADIO, the interface between its control part (m_radio.c: receiver actions, start / stop, priming, RADIO.CFG,
 * console) and its operator UI (m_radio_ui.c: page, touch, knobs, keys, band grid, menu). Design: docs/UI_DESIGN.md.
 * v12 (M2): transmit only through the RT-core API (TX_ARM / PTT / TX_HEARTBEAT, radio.c rad_tx_*): the TX / TUNE key, the mic PTT, CW break-in. */
#ifndef M_RADIO_INT_H
#define M_RADIO_INT_H
#include <stdint.h>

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
int rad_meter_shown(void);                  /* 20261216v05: the meter drawn (Po while transmitting with S chosen) */
extern int32_t rad_mval[9];                 /* (MT_N: S Po SWR ALC COMP Id Vin Vd Iin) */
void rad_meter_physics(uint32_t t);         /* every main-loop pass: fixed 100 Hz steps of every needle */
/* the calibrated S-meter (docs/SMETER_CAL.md, IARU R1): dBm x 10 from the last reading, its text, its meter scale */
extern int rad_dbm;                         /* 1 = show dBm next to the S-units (menu / smeterdbm=) */
int  rad_s_dbm10(int *floor);
void rad_s_text(char *o, int cap);          /* "S9+20" / "<S3" (noise floor) / "S9+20 -53dBm" with rad_dbm */
int  rad_s_low(void);                       /* v13: the reading is at / below what the meter can show ("<=") */
int  rad_s_floor(void);                     /* v09: 1 = the reading is at or below the meter's floor (drawn dimmed, "\x7f" = the font's "<=" glyph) */
int  rad_s_scale(void);                     /* 0..255 for the needle; 0 when there is no valid reading */   /* 08F: REF offset dB, computed floor (bin units), left-edge bins clipped */
extern int rad_width, rad_shift, rad_pbt_fn;      /* pass band: width (0 = the filter's), shift Hz; DIAL-A adjusts shift (0) or width (1) */    /* phase 2: panorama view on (our IF-DSP only), span code 0..3, rate code 1..3 */
extern int rad_night, rad_bl, rad_aflimit, rad_dialdiv, rad_meter_hz, rad_keys_on;
/* 20261225: the HM-243 keys (rtcore/mickey.c, EV_KEY MICUP / MICDN / MICA / MICB): UP/DN speed (micud: 0 slow, 1 fast; the RT-core's
 * key) and the functions of A / B (mica / micb: an index of rad_mic_fn_name) */
#define RAD_MICFN_N 13
extern int rad_micud, rad_mica, rad_micb;
extern const char *const rad_mic_fn_name[RAD_MICFN_N];
void rad_mic_fn(int f);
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
int  rad_console_freq(const char *arg, char *o, int cap);   /* v23: console `freq [<Hz> [mode]]` */
void rad_mode_next(void), rad_fil_next(void), rad_step_next(void), rad_agc_next(void), rad_agc_set_off(void);
void rad_band_go(int dir);                  /* next / previous band (its stack register in use) */
void rad_band_pick(int b);                  /* band grid: another band = its register in use; the band in use = its next register */
void rad_set_af(int af), rad_set_rf(int rf), rad_set_sql(int sql), rad_set_mute(int on);
void rad_mute_toggle(void);                  /* 20261226 (owner): THE MUTE on / off of every key (AF held, MIC key, the MUTE action): toggle + "MUTE" / "MUTE off" */
void rad_knob(int counts);                  /* DIAL-B: the knob function's value */
void rad_pre_toggle(void), rad_att_toggle(void), rad_nb_toggle(void), rad_nr_toggle(void);
void rad_vfo_swap(void), rad_vfo_copy(void);
/* 20261218 (API 0.9): split, RIT / dTX, XFC - the RT-core keeps the VFO pair (rtcore/vfo.c); these follow EV_STATE.vfo (O705_SV_*) and
 * SETTINGS_GET "vfo" (the unselected VFO, the shift, where the transmitter keys). For the home screen: show "SPLIT" while rad_split, "RIT
 * +0.12" while rad_rit, "dTX +0.12" while rad_dtx (rad_rit_hz, rad_rit_text()), "XFC" while rad_xfc, and the TX frequency rad_tx_hz when
 * it differs from the dial (split / dTX) - each only while on (docs/ui_proposal/README.md) */
extern int rad_split, rad_rit, rad_dtx, rad_xfc, rad_rit_hz, rad_qsplit_khz;   /* (rad_rit_hz: the ONE RIT / dTX shift, -9999..9999 Hz) */
extern uint32_t rad_tx_hz, rad_rx_hz;      /* where the transmitter keys / the receiver listens (the RT-core's view) */
void rad_split_set(int on), rad_quick_split(void), rad_rit_set(int on), rad_dtx_set(int on), rad_shift_by(int hz), rad_shift_set(int hz), rad_xfc_set(int on);
void rad_vfo_load(const char *v);           /* "vfo=" of SETTINGS_GET (menu.c set_load_key) */
/* 20261218v25: the operating state over power-off (radio.c; the lazy keys rstate / rstk<band>, docs/API.md 21) */
void rad_state_request(void);               /* SETTINGS_GET of rstk0..14 and rstate (menu.c set_request_all, last) */
int  rad_state_key(const char *k, const char *v);   /* EV_SETTING of one of them: 1 = taken (rstate: the state applied) */
int  rad_state_wait(void);                  /* 1 = the receiver start waits for it (asked, no answer, < 3 s; then the defaults) */
extern int rad_state_ready;
const char *rad_rit_text(void);             /* "RIT +0.12" / "dTX -1.25" / "RIT/dTX +0.10" / "" (both off) */
void rad_tx_pressed(void);                  /* v12: the TX key: PTT on (the receiver's mode) / off */
void rad_tune_pressed(void);                /* v12: the TUNE key (held TX key): the carrier on / off */
void rad_mic_ptt(int down);                 /* v12: EV_KEY MICPTT */
void rad_hs_ptt(int down);                  /* 20261216v05: EV_KEY BTPTT (the RT-core's level / one-touch state of the headset PTT) */
void rad_send_ptt(int down);                /* 20261218v29: EV_KEY SEND (the [ALC/SEND] jack closed / open) */
int rad_tx_stop_any(void);                  /* v04: any stop action while transmitting (a key, POWER, a touch): 1 = stopped */
extern int rad_tx_stops;
void rad_tx_enable(int on);                 /* v12: SETTINGS_PUT txenable (RT-core, RAM only, off at power-on) */
void rad_tx_timeout(int s);                 /* v12: SETTINGS_PUT txtimeout */
void rad_tx_micgain(int pct);               /* v15: SETTINGS_PUT txmicgain (MENU > Mic gain); 20261219v15: = the RT-core's CURRENT slot (mode x source), stored there */
extern int rad_mic_gain;                    /* v15: 0..100 %; 20261219v15: the current slot's value (the RT-core's txmicslot) */
extern char rad_mic_label[16];              /* 20261219v15: the MENU row's name = the slot being set: "Mic SSB" / "Mic AM" / "Mic FM" / "Mic BT SSB" .. */
int  rad_mic_slot(const char *v);           /* 20261219v15: EV_SETTING txmicslot = "mic|bt,ssb|am|fm,<0..100>" (sent by the RT-core on a change) */
void rad_tx_ssbbw(int hz);                   /* v20: SETTINGS_PUT txbw 2100 | 2400 (MENU > TX bandwidth, stored as "ssbbw"; IF-DSP 23U 7E 06) */
extern int rad_cessb, rad_cessb_lvl;
extern int rad_pocorr;
void rad_tx_pocorr(int on);                   /* 20261228 (issue 16): SETTINGS_PUT txpocorr (MENU > Meters > Po bench correction, stored as "pocorr"; off by default) */
void rad_tx_cessb(int on, int lvl);           /* 20261225 (issue 12): SETTINGS_PUT txcessb / txcessbl (MENU > Receiver > CESSB / CESSB level, stored as "cessb" / "cessblvl"; IF-DSP 27E 7E 0E) */
extern int rad_tx_bw;                       /* v20: 2100 | 2400 Hz, default 2400 */
extern int rad_eq_on[2], rad_eq[2][3], rad_gate;   /* v21: [0] TX / [1] RX equalizer: on, low / mid / high dB (-10..+10); mic noise gate on */
void rad_eq_send(int rx);                   /* v21: SETTINGS_PUT txeq / rxeq "on,L,M,H" (MENU > Equalizer, stored as eqtx* / eqrx*) */
void rad_tx_gate(int on);                   /* v21: SETTINGS_PUT txgate (MENU > Equalizer > Mic noise gate, stored as "micgate") */
void rad_tx_power_changed(void);            /* v12: the RF power setting changed (while ON: TX_ARM = power only) */
const char *rad_tx_reason_text(int r);
void rad_tx_state_text(char *o, int cap);
extern int rad_tx_en, rad_tx_st, rad_tx_reason, rad_tx_pct, rad_tx_tune, rad_tx_src, rad_bkin, rad_tx_tmo;   /* (rad_bkin: CW break-in delay x 10 ms, 0 = off) */
extern int rad_tx_flags;                    /* v19: EV_TX_STATE flags (O705_TXF_*): out-of-band warning */
extern int rad_tx_air;                      /* 20261218v29: the RT-core's stored txair (MENU > Receiver > Airband TX): 1 = 108..137 MHz transmit unlocked */
int  rad_freq_tx_class(void);              /* 20261219 (owner): the class the main frequency is coloured by - rad_tx_class(rad_tx_hz); on a TRV band the profile: 0 TX possible, 2 not */
int  rad_tx_class(uint32_t hz);             /* 20261218v29: O705_TXC_HAM / OUTSIDE / NONE of the radio's TX frequency hz (api/o705api.h o705_tx_freq_class): the frequency's colour */
extern int rad_tx_reg;                      /* 20261222v93: the stored key region (MENU > Receiver > Band plan): 1 = IARU R1, 2 = R2, 3 = R3, 4 = Japan (default R1; Japan under a J-keyed bootloader) */
const char *rad_tx_warn_text(void);         /* v19: "TX outside the IARU R<n> amateur bands[ - no LPF]" while ON outside the region's amateur bands, else "" */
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
extern int rad_ml_box[6];                  /* issue #9: the meter value label's box x, y, w, h, its text's width and font (tests) */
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
extern int rad_txboot;                     /* 1 = TX enabled at power-on (owner 2026-12-16; MENU > TX enable turns it off until power-off) */
extern int rad_bootmute;                    /* 1 = after power-on AF 0 + MUTE (the night rule; bootmute=); 0 = af= / mute= (default since 20261215v06) */
#define RAD_START_AF 51                     /* af= default (0..255): 0x33, the stock receiver's start-up AF (main/probes/audio_common/dsplink.h; 10 until 20261215v05) */
int  rad_scope_strip(void);                 /* the panorama on, staying on the home screen; 0 ok */
extern int rad_wf_speed, rad_3d_speed, rad_scope_acc, rad_scope_smooth;   /* history speeds (index 20 .. 0.5 lines/s), avg / peak, smoothing */
extern uint32_t rad_hist_lines;
extern int rad_widespan;                    /* v08: wide spans enabled (setting widespan) */
extern int rad_wfmap, rad_scope_range;      /* 08L: colour map 0 classic / 1 mono / 2 theme (NIGHT: red); range index 30/45/60/75 dB */
int  rad_range_db(void);
const char *rad_speed_text(int i);
#define RAD_NSPAN 9                         /* span codes 0..3 = 48 / 24 / 12 / 6 kHz, 4..8 = 100 / 250 / 500 kHz / 1 / 2 MHz */
int  rad_span_hz(int span), rad_span_ok(int span), rad_zoom_level(int span), rad_span_of_level(int lvl);
#endif
/* ==== from main/diag/m_meter.h ==== */
/* open705 - mechanical meter movement (needle inertia) for every meter of the operator UI: S, Po, SWR, ALC, COMP, Id, Vd.
 * One model for all of them, as one moving-coil movement in a real rig: a mass-spring-damper
 *     th'' = w0^2 (target - th) - 2 zeta w0 th'
 * integrated at a fixed 100 Hz step (semi-implicit Euler), independent of how often a reading arrives (each reading is a step
 * target). Fixed point, Q16: 65536 = the full scale (no float: libgcc's soft-float helpers are Thumb code, which this image
 * keeps out - test subdiag call_thumb). Presets FAST / ANALOG (default) / SLOW. docs/UI_DESIGN.md 2a. */
#ifndef M_METER_H
#define M_METER_H
#include <stdint.h>

enum { MDYN_FAST, MDYN_ANALOG, MDYN_SLOW, MDYN_N };
/* MT_VD = "Vin": the DC jack voltage (pw.vin_mv; 0.8L renamed: it is not ICOM's Vd). MT_VDPA = "Vd": the PA supply HV (VDL).
 * MT_IIN = "Iin": the charger's input current (BQ25703A IIN, 50 mA steps; "--" when not valid) */
enum { MT_S, MT_PO, MT_SWR, MT_ALC, MT_COMP, MT_ID, MT_VD, MT_VDPA, MT_IIN, MT_N };
#define MQ 65536                                /* Q16: the full scale */

struct needle { int32_t th, v; };               /* position Q16, velocity Q16 per second */
struct meter_def {
    const char *name;
    uint8_t tx;                                 /* 1 = a transmit meter: idle (0) in receive; values only from tests / models */
    int32_t red;                                /* scale position (Q16) where the red zone starts; > MQ = none */
    int nt; int32_t tick[8]; const char *tl[8]; /* scale ticks: readings (units of meter_pos) and their labels */
};
extern const struct meter_def meter_defs[MT_N];
extern const char *const mdyn_name[MDYN_N];

void    needle_step(struct needle *n, int32_t target, int dyn);    /* one 10 ms integration step */
void    needle_steptest(int dyn, int32_t from, int32_t to, int *rise_ms, int *over_pm, int *settle_ms);   /* 10..90 % rise, overshoot per mille of the step, 2 % settling */
int32_t meter_pos(int meter, int32_t value);    /* reading -> Q16 of the scale (S: scale 0..255; Po 0.1 W; SWR x10; ALC %; COMP dB; Id mA; Vd mV) */
void    meter_labels(int meter, int x0, int w, char *row, int cols);   /* the scale's labels on a text row (12 px a column) */

/* ---- S-meter calibration, IARU Region 1 (docs/SMETER_CAL.md, HP 8642B measurements 2026-12-09): dBm = raw / 5.175 + OFF(f)
 * - PRE(f) [pre-amplifier on] + ATT(f) [attenuator on]; S9 = -73 dBm below 30 MHz, -93 dBm from 30 MHz up, 6 dB an S-unit,
 * above S9 in dB. Below raw 30 the reading is the receiver's noise floor: the floor value is shown (flag), not extrapolated.
 * Tenths of a dB throughout (integer). */
#define SM_FLOOR_RAW 30
int  smeter_cal_rows(void);
int  smeter_cal_get(int i, uint32_t *hi, int *off, int *pre, int *pre2, int *att);   /* row i: upper edge Hz, OFF / PRE / ATT x 10 */
int  smeter_row(uint32_t hz);                                   /* the calibration row of a frequency (tests) */
int  smeter_dbm10(uint32_t hz, unsigned raw, int pre, int att, int *floor);   /* calibrated dBm x 10; *floor = 1: at / below the floor */
void smeter_text(uint32_t hz, int dbm10, char *o, int cap);    /* "S7", "S9", "S9+20" (IARU R1) */
int  smeter_scale(uint32_t hz, int dbm10);                      /* the meter scale 0..255 (S1 13, S9 120, S9+60 241) for the needle */
#endif
/* ==== from main/diag/m_aa.h ==== */
/* open705 - anti-aliased drawing primitives (m_aa.c): Wu lines at 1/16 px, rounded rectangles, 16-level blends */
#ifndef M_AA_H
#define M_AA_H
#include <stdint.h>
extern int rad_aa;                          /* 1 = anti-aliased (default), 0 = hard edges (comparison, speed) */
void aa_clip(int x0, int y0, int x1, int y1);
uint16_t aa_mix(uint16_t fg, uint16_t bg, int a);       /* a 0..16 */
void aa_px(int x, int y, uint16_t c, int a);
void aa_line(int x0q, int y0q, int x1q, int y1q, uint16_t c);   /* coordinates in 1/16 px */
void aa_rrect(int x, int y, int w, int h, int r, uint16_t fill, int32_t bd, uint16_t out);
#endif
/* ==== from main/diag/m_font.h ==== */
/* open705 - bitmap text at any pixel position and scale for the operator UI (docs/UI_DESIGN.md, the owner's "01 Main" design
 * at 1x): the classic 5x7 glyphs (the same set as main/probes/common/lcd.c) drawn with sx x sy pixels a dot. sx 1 sy 2 = a tall
 * condensed face (6 x 14 cell, the design's labels), 1 x 1 = small scale labels, 2 x 2 = the 12 x 16 face of lcd_text. */
#ifndef M_FONT_H
#define M_FONT_H
#include <stdint.h>
#define FNT_TRANSPARENT 0x0821u             /* bg value meaning "do not paint the background" */
int  fnt_text(int x, int y, int sx, int sy, uint16_t fg, uint16_t bg, const char *s);   /* returns the x after the text */
int  fnt_width(const char *s, int sx);      /* pixels: 6 sx a character (the last one without its gap) */

/* 0.8K: anti-aliased fonts (Nunito, OFL; tools/fontgen.py -> build/fonts/ui_fonts.h): 4-bit alpha glyphs on a common baseline.
 * f = the font table index (m_ui.h F_SMALL .. F_HUGE); y = the BASELINE; bg = the colour behind (a 16-entry blend table per call),
 * or UF_BLEND = blend with what the frame buffer holds; drawing is clipped to uf_clip(). Digits are tabular. */
#define UF_BLEND (-1)
int  uf_text(int f, int x, int y, uint16_t fg, int32_t bg, const char *s);    /* returns the x after the text */
int  uf_width(int f, const char *s);
int  uf_ascent(int f), uf_descent(int f), uf_cap(int f), uf_nfonts(void);
int  uf_glyph_bottom(int f, char c);            /* the lowest row of a glyph relative to the baseline (> 0 = below it) */
int  uf_gdesc(int f);                          /* the deepest descender of g j p q y (from the glyphs): text blocks = cap + gdesc */
const char *uf_name(int f);
void uf_clip(int x0, int y0, int x1, int y1);   /* the drawing area (x1 / y1 exclusive); uf_clip(0, 0, LCD_W, LCD_H) = all */
int  uf_char_x(int f, const char *s, int i);    /* the x offset of character i of s */
#endif
/* ==== from main/diag/m_gfx.h ==== */
/* open705 - the RADIO screens' off-screen buffer (m_gfx.c): draw into gfx_fb, show with gfx_present */
#ifndef M_GFX_H
#define M_GFX_H
#include <stdint.h>
extern uint16_t *gfx_fb;                    /* the back buffer, LCD_W x LCD_H RGB565 */
void gfx_rect(int x, int y, int w, int h, uint16_t c);
void gfx_fill(uint16_t c);
void gfx_present(int x, int y, int w, int h);   /* the rectangle to the visible frame buffer, in one pass */
extern uint16_t gfx_ovl[];                  /* the overlay buffer (screen size); draw into it by pointing gfx_fb at it */
void gfx_overlay(int x, int y, int w, int h, uint16_t key);   /* show gfx_ovl's rectangle over everything (key = transparent) */
void gfx_overlay_off(void);
int  gfx_overlay_on(void);
#endif

/* ==== the product's additions (M1.5) ==== */
void gfx_flush(void);                       /* the rectangles shown since the last call -> LCD_FLIP (kept while the ring is full) */
uint16_t *gfx_canvas(void);
void gfx_copy(uint16_t *d, const uint16_t *s, int n);   /* n pixels, 32 bytes a step when both are word aligned (the waterfall scroll, gfx_present) */
extern uint32_t gfx_flips, gfx_flip_px;
/* radio.c: the receiver model fed by events */
void radio_state_event(const struct o705_state *s);
void radio_levels_event(const struct o705_state_lv *l);   /* 20261220 v70: EV_STATE's AF / RF / SQL (radio.c) */
void radio_meter_event(const struct o705_meter *m);
void radio_power_event(const struct o705_power *p);
int  rad_supply_mv(int *bat);                 /* 20261222v94: the supply feeding the radio, mV: the DC jack, or on the pack alone the pack (*bat = 1: "Vbat") */
int  rad_charger_text(char *o, int cap);      /* 20261216: the charge state in one line (MENU > System "Charger") */
void radio_caps_event(const struct o705_caps *c);
void radio_ack(uint32_t seq, int status, int detail);
void radio_tx_event(const struct o705_tx_state *s);    /* v12: EV_TX_STATE */
void radio_rx_started(void);                /* RX_START answered OK: the operator's settings on top of the start block */
void radio_poll(uint32_t t);
int  radio_scope_ok(void);                  /* CAPS: the scope stream exists */
extern int rad_stone_cap;                   /* CAPS: the IF-DSP's own CW side tone */
/* input.c: events of the RT-core */
/* ---- idle.c (20261222v94): auto power-off + backlight timer. idle_key / idle_touch / idle_knob: 1 = the event only woke a dimmed screen (swallow) */
extern int idle_apo_min, idle_bl_s;         /* stored settings apo (0 | 30 | 60 | 90 | 120 min) / bltimer (0 | 15 | 30 | 60 | 180 | 300 s), default 0 = OFF */
int  idle_key(const struct o705_key *k), idle_touch(const struct o705_touch *e), idle_knob(const struct o705_knob *k);
void idle_cw(void), idle_poll(uint32_t now), idle_note_remote(void), idle_bl_lit(void);
int  idle_console(const char *a, char *o, int cap);
void ui_key_event(const struct o705_key *k);
void ui_knob_event(const struct o705_knob *k);
void ui_touch_event(const struct o705_touch *t);
void ui_cw_event(const struct o705_cw_ev *e);
void rad_ui_poll(uint32_t t);               /* every pass: gestures, popup, meters, draw */
int  rad_ui_started(void);
/* menu.c */
void set_load_key(const char *kv);          /* EV_SETTING "key=value" of a managed key */
void set_request_all(void);                 /* SETTINGS_GET of every managed key (+ M4: the WLAN / Bluetooth keys) */
void set_poll(uint32_t t);                  /* M4: MENU > WLAN / Bluetooth shown: their Status (SETTINGS_GET wlanstat / btstat) each second */
int  set_commit(void);                      /* SETTINGS_PUT of every managed key (RT-core stores block S in EEPROM) */
extern int set_commits;
/* cw (menu.c): the keyer settings sent with SET_CW */
struct app_cw { uint8_t mode, wpm, weight, ratio, reverse, practice, level; uint16_t pitch; };
extern struct app_cw app_cwset;
void cw_send(void);
extern int cw_key_down, cw_tone_kind; extern char cw_text[24];
/* ==== M3: the decoder screen SC_DIGI (dgview.c, main/firmware/dg/dg.h behind it) ==== */
void dgv_widget(struct uiw *w, int full);  /* W_DECO / W_WFALL */
void dgv_deco_tap(struct uiw *w, int x, int y, int is_long);   /* a tap on W_DECO (CW: a row, cwview.c) */
void cwv_draw(struct uiw *w, int full);    /* (cwview.c) the CW rows, one per signal */
void cwv_tap(struct uiw *w, int x, int y);
void cwv_clear(void);
int  dgv_sub_index(void);                   /* dgview.c (20261218v27): the Q65 period / submode in use as a DGSUB tile 0..11 */
int  dgv_mode_index(void);                  /* dgview.c (20261218): the decoder in use as a DGMODE index 0..dgv_ntiles() - 1 (page = index / DGV_PAGE) */
#define DGV_PAGE 10                         /* DGMODE tiles a page (20261218: the picker is paged, key dg.page) */
int  dgv_ntiles(void);                      /* decoders in the picker */
int  dgv_bind(int b, int arg, char *o, int cap);   /* B_DG_*: the text, returns the state (on=) */
int  dgv_action(int a, int arg);            /* A_DG_*: 1 = done */
void dgv_screen(int from, int to);          /* ui_go: entering SC_DIGI starts the decoder (FT8 default, USB, the band's dial), leaving to a home screen stops it */
/* ---- datvview.c (20261219, docs/DATV_VIDEO.md): the DATV screen (ui/DATV.LAY: deco rows=301 = the picture) */
void datv_screen(int from, int to);         /* ui_go: entering SC_DATV starts the receiver + the picture player, leaving to a home screen / DIGI stops them */
int  datv_action(int a, int arg);
int  datv_bind(int b, int arg, char *o, int cap);
void datv_widget(struct uiw *w, int full);
extern int datv_running;
int  dgv_load_key(const char *k, const char *v);   /* 20261218: dgq65 from the settings store (menu.c set_load_key): 1 = taken */
/* ==== 20261218: FreeDV, the screen SC_FDV (fdview.c, main/firmware/fdv/fdv.h behind it; docs/FREEDV.md) ==== */
int  fdvw_bind(int b, int arg, char *o, int cap);  /* B_FDV:n (the FDV screen's fields, the MODE sheet tile): text, state */
int  fdvw_action(int a, int arg);           /* A_FDV:n: 1 = done */
void fdvw_screen(int from, int to);         /* ui_go: entering SC_FDV starts FreeDV (USB, the last submode), leaving to a home screen stops it */
void fdvw_poll(void);                       /* app_poll: the TX state to the glue, FreeDV dropped when the mode leaves USB */
int  fdvw_running(void);                    /* the mode chip says FDV */
void rad_mode_set(int mode);                /* radio.c: a MIF_* mode as the MODE key sets it (filter kept; 20261218: into USB-D = FIL1 and the filter of before back when USB-D is left) */
/* ==== 20261218: home screen B (docs/ui_proposal/README.md; layouts MAIN.LAY, BAND.LAY, MODE.LAY, FILTER.LAY) ==== */
#define UIF_CTX    0x01                     /* style=ctx: the context key (accent ring) */
#define UIF_CHIP   0x02                     /* style=chip: a value chip / sheet tile (radius 6, no ring; selected = accent text + ring on shade) */
#define UIF_GROUPS 0x04                     /* style=groups: freq at 1 Hz in groups of three, 52 / 44 px; tap= acts left of the kHz group */
#define UIF_STACK  0x08                     /* style=stack: meter as a value (19 px, S units only) over a short bar */
#define UIF_3D     0x10                     /* style=3d: scope widget always the 3D surface, with the marker column */
#define UIF_FIL    0x20                     /* style=fil: filter tile with its pass band drawn to scale */
#define UF_D52 8                            /* fonts of fontgen_fw.py: frequency digits 52 / 44 px, Hz digits 34 / 28 px */
#define UF_D44 9
#define UF_H34 10
#define UF_H28 11
#define UF_LB  12                           /* 20261218 (UI consistency): label_b, 14 px bold - captions that do not fit the 19 px bold */
#define F_BOLDL 101                         /* text_in's name for UF_LB (as F_BOLD for UF_BOLD) */
#define UI_R   6                            /* the corner radius of every touch surface (chip, key, tile, list row, field) */
extern int64_t rad_disp_off;                /* radio.c: display offset added to the dial (xvtr.c: RF - IF of the active TRV band, else 0) */
uint64_t rad_disp_hz(void);
int  rad_freq_groups(uint64_t hz, char *o, int cap);
int  rad_batt(int *pct, int *chg, int *src);
int  ui_freq_band_edge(const struct uiw *w);
int  rad_fil_edges(int mode, int fil, int *lo, int *hi);
int  ui_sheet(int s);                       /* 1 = s is one of the home screen B sheets (BAND, MODE, FILTER) */
/* ---- xvtr.c (20261218v30, owner 2026-12-18): transverter operation - the configured profiles are extra bands */
#define XVTR_BAND0 RAD_NBAND                /* BAND sheet indices XVTR_BAND0 .. XVTR_BAND0 + 3 = profiles 1..4 */
#define XVTR_NSHEET (RAD_NBAND + 4)
#define XVTR_MIN_MW 100                     /* the lowest power limit that transmits: 1 % of the 10 W scale (pct 1, the radio's minimum step) */
extern int xvtr_act, xvtr_txd_sent;         /* the active profile (-1 none); the last txdelayx sent (-1 never) */
int  xvtr_ok(int p);                        /* 1 = profile p is a band (IF and RF set, IF != RF, IF within the radio) */
int  xvtr_active(void);                     /* the active profile, -1 = none (for the state persistence, rstate) */
int  xvtr_resume(int p);                    /* v37: the restored state's TRV band on the dial as it is (0 ok, -1 not a band (yet)) */
void xvtr_activate(int p);                  /* p >= 0: that TRV band (its own register); -1: leave it (the offset 0, txdelayx 0) */
void xvtr_sync(void);                       /* a profile edited: the display offset and txdelayx again (a profile no band any more: left) */
int  xvtr_txdelay_ms(void);                 /* the active profile's TX delay, ms (0 = none active / off) */
int64_t xvtr_offset_hz(int p);              /* displayed (RF) = radio dial + this */
void xvtr_cap_sync(void);                  /* 20261219: txcapx = the active profile's limit now (sent before every key-up of the application) */
const char *xvtr_tx_refusal(void);          /* 0 = TX allowed; else why not (the active profile's power limit) */
int  xvtr_tx_pct(int pct);                  /* the RF power % capped by the active profile's power limit */
int  xvtr_band_cur(void);                   /* the BAND sheet index in use: XVTR_BAND0 + p while active, else rad_band */
int  xvtr_sheet_next(int from, int dir);    /* the next BAND sheet index (radio bands + configured profiles), wrapping */
struct rad_vfo *xvtr_reg(int p);            /* the TRV band's register (hz = the IF dial, 0 = never used; mode, filter) */
int  xvtr_rf_to_if(uint64_t rf, uint32_t *if_hz);   /* the active band: 0 = the IF dial for RF; -1 outside the radio */
void xvtr_ack(uint32_t seq, int status);    /* radio_ack: a refused txdelayx PUT logged once */
void rad_freq_text64(uint64_t hz, char *o, int cap);   /* rad_freq_text for the RF of a transverter ("10368.200.00") */
void rad_goto_vfo(const struct rad_vfo *v); /* radio.c: mode / filter / frequency of a register (the band switch) */
/* ==== 20261218: PMR446 and the FM tones (pmr.c, docs/PMR.md; layout PMR.LAY) ==== */
int  pmr_bind(int arg, char *o, int cap);   /* bind=pmr:N - 0 "CH 5", 1 the frequency, 2 the tone, 3 RX / BUSY / TX, 4 SQL, 5 SCAN, 6 the TX note, 7 "TONE|..." */
int  pmr_action(int arg, int is_long);      /* tap=pmr:N - 0 enter (the MODE sheet tile), 1 / 2 channel - / +, 3 / 4 tone - / + (held: the next group), 5 SCAN, 6 SQL */
void pmr_screen(int from, int to);          /* ui_go: entering SC_PMR (FM-N, the channel, its tones) / leaving it (the state of before) */
void pmr_step(int d), pmr_scan_key(void), pmr_poll(uint32_t t), pmr_request(void);
int  pmr_load_key(const char *k, const char *v);   /* the stored pmr* / fm* keys: 1 = taken */
uint32_t pmr_hz_of(int ch);
int  pmr_channel_of(uint32_t hz);           /* 1..16 = a PMR446 channel frequency, 0 = none */
extern int pmr_ch, pmr_sql, pmr_scan, pmr_on;
/* ==== 20261220: the MOTION / LEVEL screen (motion.c, ui/MOTION.LAY) and the GPS screen (gnssview.c, ui/GPS.LAY) ==== */
int  motion_bind(int arg, char *o, int cap);    /* bind=accel:N - 0 status, 1 "Pitch +1.2", 2 "Roll -0.4", 3 STILL / MOVED / SHAKEN, 4 tilt + |g|, 5 the orientation note, 6 FREEZE / LIVE, 7 X / Y / Z */
int  motion_action(int arg);                    /* tap=accel:N - 1 ZERO, 2 CLEAR, 3 FREEZE / LIVE */
void motion_screen(int from, int to);           /* ui_go: entering SC_MOTION runs the accelerometer (MSG_ACCEL run), leaving puts it in stand-by */
void motion_widget(struct uiw *w, int full);    /* W_LEVEL, W_AXES, W_TRACE */
void motion_poll(uint32_t t);                   /* while shown: a redraw per new sample, at most 25 a second */
extern int motion_frozen;
int  gnssv_bind(int arg, char *o, int cap);     /* bind=gnss:N - 0 status, 1 fix / used / in view, 2 DOP, 3 lat / lon, 4 locator + altitude, 5 speed / course,
                                                 * 6 UTC date + time, 7 TTFF, 8 the SYS key, 10 the USED key, 11 the GNSS key, 12 the selected satellite */
int  gnssv_action(int arg);                     /* tap=gnss:N - 1 SYS (all / one system), 2 USED only, 3 GNSS (the receiver's systems: gpssys), 9 a tap on the sky plot */
void gnssv_screen(int from, int to);            /* ui_go: entering SC_GPS holds the receiver on (MSG_GNSS hold), leaving to a screen that is not the MENU's releases it */
void gnssv_widget(struct uiw *w, int full);     /* W_SKY, W_SNR */
void gnssv_poll(uint32_t t);
extern int gnssv_used_only;
extern int rad_fmt_mode, rad_fmt_ct, rad_fmt_dcs, rad_fmt_inv;   /* MENU > FM tones */
void rad_fmt_apply(void);
int  rad_fmt_n(int what);                   /* the choices: 0 mode, 1 tone, 2 DTCS code, 3 polarity */
void rad_fmt_label(int what, int v, char *o, int cap);
int  rad_fmt_line(const char *k, char *o, int cap);
/* radio.c (20261218) */
void rad_mode_fil(int mode, int fil);       /* a mode with that filter (the PMR screen: FM FIL2) */
extern int rad_sq_open, rad_tsql, rad_tone_ok;   /* EV_STATE: squelch open, tone squelch on, the tone / code heard */
extern uint32_t rad_meter_n;                 /* receive EV_METER readings taken (the PMR scan) */
extern int rad_txpmr;                       /* MENU > Receiver > PMR446 TX (stored as pmrtx; the RT-core's RAM key txpmr) */
void rad_txpmr_set(int on);
/* 20261225 (issue #8, fmrep.c): MENU > Receiver > FM / repeater / memories - duplex, FM squelch type, tone scan, memory channels */
extern int fmr_dup, fmr_rev, fmr_sqltype, fmr_ofs_khz[4], fmr_grp, fmr_scan, fmr_scan_idx, fmr_scan_found;
extern int32_t fmr_cur_hz;
void fmr_send(void), fmr_request(void), fmr_poll(uint32_t t), fmr_menu_poll(uint32_t t, int shown);
int  fmr_load_key(const char *k, const char *v);   /* EV_SETTING: 1 = taken (empty values too) */
int  fmr_civ_key(const char *k, int put, int *v);  /* CI-V: dupdir / dupofs; -2 = not ours */
int  fmr_m_n(void), fmr_m_kind(int k), fmr_m_enum_n(int k), fmr_m_get(int k), fmr_m_ok(int k, int v), fmr_m_str_set(int k, const char *v), fmr_m_act_text(int k, char *o, int cap);
const char *fmr_m_name(int k);
void fmr_m_range(int k, int *lo, int *hi), fmr_m_put(int k, int v), fmr_m_label(int k, int v, char *o, int cap), fmr_m_ro(int k, char *o, int cap), fmr_m_act(int k);
void fmr_m_str_info(int k, int *max, const char **cs), fmr_m_str_get(int k, char *o, int cap, int shown);
int  rad_fmt_ct_of(int dhz), rad_fmt_ct_dhz(int i), rad_fmt_dcs_of(int code), rad_fmt_dcs_code(int i);   /* pmr.c: ICOM's 50 tones / 104 codes */
void rad_fmt_rx_probe(const char *tok), rad_fmt_resend(void);
/* ==== 20261222v95: the METER screen (ameter.c, ui/METER.LAY): an analog moving-needle meter (own face design) ==== */
int  ui_is_home(int s);                     /* lay.c: one of the home screens (MAIN ANALOG DUAL METER) */
void am_widget(struct uiw *w, int full);    /* W_AMETER: full = the face rendered again (screen, theme, meter changed) */
void am_move(const struct uiw *w);          /* 30 / s: the needle (and the peak needle) moved, only the pixels it swept */
void am_physics(int meter, int32_t target);   /* input.c rad_meter_physics, every 10 ms: detector + movement of the shown meter */
void am_steptest(int from_pm, int to_pm);   /* the movement's step response (tests): rise / overshoot / fall into am_test[] */
void rad_meter_text_of(int m, char *o, int cap);    /* input.c: the value text of meter m ("Po 5.0W", "SWR 1.2", ...) */
extern int am_peak_on;                      /* the peak-hold ghost needle shown (hold on the meter) */
extern int am_val_font, am_val_w;           /* v99: the readout's font (UF_BOLD / UF_LB) and its width in px (tests: never wider than its corner) */
extern int am_pm, am_pk_pm;                 /* the needle / peak needle per mille of the scale (tests) */
extern int am_test[4];                      /* am_steptest: 10..90 % rise ms, overshoot per mille, 90..10 % fall ms, 2 % settle after the rise ms */
extern uint32_t am_frames, am_us, am_us_max, am_face_us, am_face_pass_us, am_px;  /* needle redraws; the last / longest one (us); the face render (us); pixels the last redraw touched */
#endif
