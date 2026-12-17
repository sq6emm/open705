/* open705 - RADIO's data-driven screens (0.8I, docs/UI_LAYOUT_FORMAT.md): widgets drawn in C, placed by layout files
 * (\OPEN705\UI\<SCREEN>.LAY, built-in copies in main/diag/ui/), coloured by theme files (THEME_<NAME>.PAL). A layout line is one widget:
 *   <type> <id> <x> <y> <w> <h> [key=value ...]
 * The engine (m_ui_lay.c) parses once and caches; the renderer (m_radio_view.c) redraws a widget only when what it shows changed. */
#ifndef M_UI_H
#define M_UI_H
#include <stdint.h>

enum { W_BOX, W_SEP, W_LABEL, W_FREQ, W_VFOTAG, W_METER, W_NEEDLE, W_SCOPE, W_KEY, W_TILE, W_LIST, W_BAR, W_NTYPE };
/* fonts: Nunito anti-aliased (tools/fontgen.py: the first seven, same order) + the 7-segment digits of 0.8I as an option */
enum { F_SMALL, F_LABEL, F_BIG, F_DIGL, F_DIGM, F_DIGS, F_HUGE, F_SEGL, F_SEGM, F_SEGS, F_N };
/* theme colour slots */
enum { K_BG, K_TEXT, K_DIM, K_LINE, K_ACCENT, K_CYAN, K_KEY, K_KEYB, K_SCOPE, K_WF, K_HZ, K_BARBG, K_FILL, K_SHADE, K_SEL, K_WFHI, K_KEYON, K_N };
#define UI_NONE  (-1)                      /* colour: not drawn */
#define UI_RGB   0x10000                   /* colour: UI_RGB | rgb565 = a literal colour */
enum { SC_MAIN, SC_SCOPE, SC_ANALOG, SC_DUAL, SC_BAND, SC_MENU, SC_XVTR, SC_FREQ, SC_GROUP, SC_EDIT, SC_CHOICE, SC_POPUP, SC_N };
/* (SC_POPUP is not a screen: the knob popup's layout, drawn over the screen shown) */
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
       A_CFG_SAVE, A_XVTR_EDIT, A_SCOPE_SPEED, A_N };
/* binds */
enum { B_NONE, B_TEXT, B_MODE, B_MODE_SUB, B_FILTER, B_FIL_SUB, B_AGC, B_PAMP, B_FLAGS, B_VD, B_UTC, B_RX, B_VFO, B_VFO_SUB, B_STEP, B_RIT,
       B_BAND, B_INFO, B_METER_VALUE, B_METER_NAME, B_FREQ_MAIN, B_FREQ_SUB, B_SCOPE_LO, B_SCOPE_HDR, B_SCOPE_HI, B_PAGE, B_ENTRY,
       B_ENTRY_TUNE, B_XVTR_NAME, B_XVTR_RF, B_XVTR_IF, B_XVTR_LO, B_XVTR_ERR, B_XVTR_TX, B_XVTR_PWR, B_XVTR_N, B_BANDTILE, B_THEME,
       B_HOME, B_MSG, B_SMETER, B_MUTE, B_NB, B_NR, B_PRE, B_ATT, B_SCOPE_ON, B_3D, B_NIGHT, B_ON, B_SELBAND,
       B_MENU_TILE, B_MENU_PATH, B_EDIT_NAME, B_EDIT_VALUE, B_EDIT_HELP, B_SAVED, B_DSP_OWN, B_VDPA, B_IIN, B_KNOB, B_POP_NAME, B_POP_VALUE, B_POP_LEVEL, B_N };     /* (B_VD = "vin": the DC jack; B_VDPA = "vd": the PA supply) */

/* the renderer (m_radio_view.c) */
void ui_draw_widget(const struct uiw *w, int full);  /* full: whatever it showed before */
void ui_view_meter(int full);               /* the meter widgets of the screen (30 / s) */
void ui_view_scope_frame(const uint8_t *bins, int floor, int draw);
int  ui_freq_digit_step(const struct uiw *w, int x);
void ui_scope_rect(int *x, int *y, int *w, int *h, int *spec);     /* the current screen's scope widget (w 0 = none) */

/* the settings menu (m_settings.c, 0.8J): groups -> items -> value editors; RADIO.CFG written back atomically (.BAK kept).
 * The list widget shows the items of the open group (rad_menu_*: count / name / value / open). */
int  rad_menu_count(void);
const char *rad_menu_item(int i);
void rad_menu_val(int i, char *o, int cap);
void rad_menu_do(int i, int dir);           /* open item i of the group: its editor, or run its action */
extern int set_grp, set_dirty;              /* the open group; 1 = a stored setting changed since the last save */
int  set_ngroups(void);
void set_group_text(int g, char *o, int cap);   /* "name|summary" for a tile */
void set_edit_step(int dir), set_edit_cursor(int dir), set_edit_ok(void), set_edit_cancel(void);
void set_edit_texts(char *name, char *val, char *help, int cap);
int  set_save(char *why, int cap);          /* 0 = RADIO.CFG written (old one as RADIO.BAK) */
void set_xvtr_open(int field);              /* XVTR screen: edit field 0 name .. 5 power of the shown profile */
/* transverter profiles (stored as xvtr1..4= in RADIO.CFG; TX is banned anyway: TX inhibit is fixed, the power limit inert) */
struct xvtr { char name[10]; uint32_t rf_lo_khz, rf_hi_khz, if_khz; int32_t lo_err_hz; uint8_t txinh; uint16_t pwr_mw; };
extern struct xvtr ui_xv[4];
extern int ui_xv_cur;
void set_xvtr_reset(void);
int  set_xvtr_parse(int n, const char *v);  /* "name,rflo_khz,rfhi_khz,if_khz,loerr_hz,pwr_mw"; 0 ok */
/* touch log (m_touchlog.c): `touch log on|off`, raw x / y / pen (+ z1 z2 if IC41 answers ADS7846 0xB0 / 0xC0) at 25 Hz */
void m_touch_cmd(char *arg);
void m_touch_log_poll(void);
extern int touch_log_on;
#endif
