/* open705 diagnostic firmware 0.8J - RADIO's settings menu: groups -> items -> value editors (touch + MULTI), every setting
 * stored in \OPEN705\RADIO.CFG and written back by the menu atomically: RADIO.TMP written and read back, the old file renamed to
 * RADIO.BAK, RADIO.TMP renamed to RADIO.CFG. Lines the menu does not manage (comments, freq=, dsp= of a hand edit, unknown keys)
 * are kept as they are; a managed key gets its line replaced in place (later duplicates dropped), new ones are appended.
 * Screens: MENU (group tiles), GROUP (the items of a group: the list widget), EDIT (one value: big -/+ keys, MULTI turns,
 * MULTI push = OK, CANCEL = the value before). Values apply at once (the receiver shows the effect); CANCEL restores.
 * RECEIVE ONLY: "Transmit" and the transverters' TX inhibit are fixed read-only lines. */
#include "diag.h"
#include "lcd.h"
#include "m_radio.h"
#include "m_radio_int.h"
#include "m_meter.h"
#include "m_gps.h"
#include "m_boot.h"
#include "m_ui.h"
#include "m_aa.h"
#include "fatfs/ff.h"

int *rad_cfg_int(const char *k);            /* m_radio.c: start values without a live variable */
void m_ui_cmd(char *arg);
char *rad_cfg_img(int fpga, uint32_t **crc);

int set_grp, set_dirty;
struct xvtr ui_xv[4];
int ui_xv_cur;

enum { K_ENUM, K_INT, K_BOOL, K_ACT, K_RO, K_STR, K_IMG };
enum { G_DISPLAY, G_AUDIO, G_RX, G_SCOPE, G_METERS, G_BANDS, G_XVTR, G_CAL, G_SYSTEM, G_DIAG, G_N };
static const char *const grp_name[G_N] = { "Display", "Audio", "Receiver", "Scope", "Meters", "Bands / Stacks", "Transverters", "Calibration",
                                           "System", "Diagnostics" };
enum { I_BL, I_THEME, I_HOME, I_UISET, I_KEYS, I_AA,
       I_AFSTART, I_MUTESTART, I_AFLIMIT, I_USBAF, I_BOOTMUTE,
       I_AGC, I_STEP, I_DIAL, I_PRE, I_ATT, I_NB, I_NR, I_VFO, I_VFOCOPY, I_RX, I_TX, I_AUTO, I_RUNALL, I_PRIME, I_RESTART,
       I_SCOPE, I_SCOPEAUTO, I_3D, I_WFMAP, I_RANGE, I_WFSPEED, I_3DSPEED, I_ACC, I_SMOOTH, I_SPAN, I_REF, I_RATE, I_EDGE,
       I_MSEL, I_MSTYLE, I_MDYN, I_MRATE, I_PEP, I_DBM,
       I_BANDSEL, I_FINP, I_STACK,                                  /* I_STACK + band: read-only */
       I_XPROF = I_STACK + RAD_NBAND, I_XNAME, I_XRFLO, I_XRFHI, I_XIF, I_XERR, I_XPWR, I_XTX, I_XSCREEN,
       I_CALSRC, I_CAL,                                             /* I_CAL + row: read-only */
       I_TIMEH = I_CAL + 16, I_TIMEM, I_FW, I_DSPRUN, I_DSPIMG, I_FPGAIMG, I_SAVE,
       I_DIAGPG, I_TLOG, I_UIRELOAD, I_UIEXPORT, I_UIERR, I_NITEMS };
struct item { uint8_t g, kind; uint16_t id; const char *name, *key; };
static struct item it[I_NITEMS]; static int n_it;
static void add(int g, int kind, int id, const char *name, const char *key) { if (n_it < I_NITEMS) { it[n_it].g = (uint8_t)g; it[n_it].kind = (uint8_t)kind; it[n_it].id = (uint16_t)id; it[n_it].name = name; it[n_it].key = key; n_it++; } }
static const char *const band_label[RAD_NBAND] = { "630m", "160m", "80m", "60m", "40m", "30m", "20m", "17m", "15m", "12m", "10m", "6m", "4m", "2m", "70cm" };
static char cal_name[16][12];
static void build(void)
{
    if (n_it) return;
    add(G_DISPLAY, K_ENUM, I_BL, "Backlight", "bl"); add(G_DISPLAY, K_ENUM, I_THEME, "Theme", "theme"); add(G_DISPLAY, K_ENUM, I_HOME, "Home screen", "home");
    add(G_DISPLAY, K_ENUM, I_UISET, "Layout set", "uiset"); add(G_DISPLAY, K_BOOL, I_KEYS, "Panel keys", "keys");
    add(G_DISPLAY, K_BOOL, I_AA, "Anti-aliasing", "aa");
    add(G_AUDIO, K_INT, I_AFSTART, "AF at start", "af"); add(G_AUDIO, K_BOOL, I_MUTESTART, "Muted at start", "mute");
    add(G_AUDIO, K_ENUM, I_AFLIMIT, "AF limit", "aflimit"); add(G_AUDIO, K_BOOL, I_USBAF, "USB audio", "usbaf");
    add(G_AUDIO, K_BOOL, I_BOOTMUTE, "Start muted", "bootmute");    /* the night rule: on = after power-on AF 0 + MUTE */
    add(G_RX, K_ENUM, I_AGC, "AGC", "agc"); add(G_RX, K_ENUM, I_STEP, "Tuning step", "step"); add(G_RX, K_ENUM, I_DIAL, "Dial speed", "dialdiv");
    add(G_RX, K_BOOL, I_PRE, "P.AMP", 0); add(G_RX, K_BOOL, I_ATT, "ATT", 0); add(G_RX, K_BOOL, I_NB, "NB", 0); add(G_RX, K_BOOL, I_NR, "NR", 0);
    add(G_RX, K_ACT, I_VFO, "VFO A <-> B", 0); add(G_RX, K_ACT, I_VFOCOPY, "A = B", 0); add(G_RX, K_ACT, I_RX, "Receiver", 0);
    add(G_RX, K_RO, I_TX, "Transmit", 0); add(G_RX, K_BOOL, I_AUTO, "Autostart", "autostart"); add(G_RX, K_BOOL, I_RUNALL, "Tests at power-on", "runall");
    add(G_RX, K_BOOL, I_PRIME, "ADC priming", "adcprime"); add(G_RX, K_BOOL, I_RESTART, "Restart after priming", "restart");
    add(G_SCOPE, K_BOOL, I_SCOPE, "Scope", 0); add(G_SCOPE, K_BOOL, I_SCOPEAUTO, "Start with our DSP", "scopeauto"); add(G_SCOPE, K_ENUM, I_3D, "Waterfall", "scope3d");
    add(G_SCOPE, K_ENUM, I_WFMAP, "Colour map", "wfmap"); add(G_SCOPE, K_ENUM, I_RANGE, "Display range", "range");
    add(G_SCOPE, K_ENUM, I_WFSPEED, "Speed (2D)", "wfspeed"); add(G_SCOPE, K_ENUM, I_3DSPEED, "Speed (3D)", "speed3d");
    add(G_SCOPE, K_ENUM, I_ACC, "History line", "scopeacc"); add(G_SCOPE, K_ENUM, I_SMOOTH, "Trace smoothing", "smooth"); add(G_SCOPE, K_ENUM, I_SPAN, "Span", 0);
    add(G_SCOPE, K_INT, I_REF, "REF offset", 0); add(G_SCOPE, K_ENUM, I_RATE, "Frame rate", 0); add(G_SCOPE, K_ENUM, I_EDGE, "Edge clip", 0);
    add(G_METERS, K_ENUM, I_MSEL, "Meter shown", 0); add(G_METERS, K_ENUM, I_MSTYLE, "Style", "meterstyle"); add(G_METERS, K_ENUM, I_MDYN, "Movement", "meterdyn");
    add(G_METERS, K_ENUM, I_MRATE, "S-meter readings", "meter"); add(G_METERS, K_BOOL, I_PEP, "Po peak (PEP)", "pep"); add(G_METERS, K_BOOL, I_DBM, "S-meter dBm", "smeterdbm");
    add(G_BANDS, K_ACT, I_BANDSEL, "Band select", 0); add(G_BANDS, K_ACT, I_FINP, "Frequency entry", 0);
    for (int b = 0; b < RAD_NBAND; b++) add(G_BANDS, K_RO, I_STACK + b, band_label[b], 0);
    add(G_XVTR, K_ENUM, I_XPROF, "Profile", 0); add(G_XVTR, K_STR, I_XNAME, "Name", "xvtr"); add(G_XVTR, K_INT, I_XRFLO, "RF from (kHz)", "xvtr");
    add(G_XVTR, K_INT, I_XRFHI, "RF to (kHz)", "xvtr"); add(G_XVTR, K_INT, I_XIF, "Radio IF (kHz)", "xvtr"); add(G_XVTR, K_INT, I_XERR, "LO error (Hz)", "xvtr");
    add(G_XVTR, K_INT, I_XPWR, "Power limit (mW)", "xvtr"); add(G_XVTR, K_RO, I_XTX, "Transmit", 0); add(G_XVTR, K_ACT, I_XSCREEN, "Profile screen", 0);
    add(G_CAL, K_RO, I_CALSRC, "S-meter table", 0);
    for (int r = 0; r < smeter_cal_rows() && r < 16; r++) {
        uint32_t hi; int off, pre, att;
        smeter_cal_get(r, &hi, &off, &pre, &att);
        if (hi == 0xFFFFFFFFu) snprintf_(cal_name[r], sizeof cal_name[r], "above");
        else if (hi < 1000000u) snprintf_(cal_name[r], sizeof cal_name[r], "<= %u kHz", hi / 1000u);
        else if (hi % 1000000u) snprintf_(cal_name[r], sizeof cal_name[r], "<= %u.%u MHz", hi / 1000000u, hi / 100000u % 10u);
        else snprintf_(cal_name[r], sizeof cal_name[r], "<= %u MHz", hi / 1000000u);
        add(G_CAL, K_RO, I_CAL + r, cal_name[r], 0);
    }
    add(G_SYSTEM, K_INT, I_TIMEH, "UTC hour", 0); add(G_SYSTEM, K_INT, I_TIMEM, "UTC minute", 0); add(G_SYSTEM, K_RO, I_FW, "Firmware", 0);
    add(G_SYSTEM, K_RO, I_DSPRUN, "IF-DSP running", 0);
    add(G_SYSTEM, K_IMG, I_DSPIMG, "IF-DSP image", "dsp"); add(G_SYSTEM, K_IMG, I_FPGAIMG, "FPGA image", "fpga"); add(G_SYSTEM, K_ACT, I_SAVE, "Save to RADIO.CFG", 0);
    add(G_DIAG, K_ACT, I_DIAGPG, "Diagnostic pages", 0); add(G_DIAG, K_BOOL, I_TLOG, "Touch log (console)", 0); add(G_DIAG, K_ACT, I_UIRELOAD, "Reload layouts", 0);
    add(G_DIAG, K_ACT, I_UIEXPORT, "Export layouts", 0); add(G_DIAG, K_RO, I_UIERR, "Layout errors", 0);
}

/* ---------------------------------------------------------------- values: enum tables, ranges, get / set */
static const int v_bl[] = { 5, 10, 20, 40, 60, 100 }, v_afl[] = { 32, 64, 128, 255 }, v_step[] = { 10, 100, 1000, 10000, 100000, 1000000 },
                 v_dial[] = { 1, 2, 4, 8 }, v_edge[] = { -1, 0, 4, 8, 16, 32 }, v_mrate[] = { 0, 2, 4, 8, 10 };
static const char *const l_theme[] = { "DAY", "NIGHT", "PHOSPHOR", "AMBER" }, *const k_theme[] = { "day", "night", "phosphor", "amber" };
static const char *const l_home[] = { "MAIN", "ANALOG", "DUAL" }, *const k_home[] = { "main", "analog", "dual" };
static const char *const l_uiset[] = { "built-in only", "SD card first" }, *const k_uiset[] = { "builtin", "sd" };
static const char *const l_agc[] = { "OFF", "FAST", "MID", "SLOW" }, *const k_agc[] = { "off", "fast", "mid", "slow" };
static const char *const l_3d[] = { "2D", "3D" }, *const l_rate[] = { "10 /s", "20 /s", "30 /s" };
static const char *const l_msel[MT_N] = { "S", "Po", "SWR", "ALC", "COMP", "Id", "Vin", "Vd (PA supply)", "Iin" }, *const l_style[] = { "BAR", "NEEDLE" }, *const k_style[] = { "bar", "needle" };
static const char *const k_dyn[] = { "fast", "analog", "slow" };
static int idx_of(const int *t, int n, int v) { for (int i = 0; i < n; i++) if (t[i] == v) return i; return 0; }
#define N(a) (int)(sizeof a / sizeof a[0])
/* images on the card: [0] = ICOM's (IC553), then *.LDR / *.RBF found in \DIAG and \OPEN705 (or the configured file) */
static char img_path[2][10][40]; static int img_n[2] = { 1, 1 };
static void img_scan(int fpga)
{
    static DIR d; static FILINFO fi;
    static const char *const dirs[2] = { "/DIAG", "/OPEN705" };
    uint32_t *crc; char *cur = rad_cfg_img(fpga, &crc);
    int n = 1;
    snprintf_(img_path[fpga][0], sizeof img_path[fpga][0], "%s", "");
    if (!sd_use() && sd_mounted)
        for (int k = 0; k < 2; k++) {
            if (f_opendir(&d, dirs[k]) != FR_OK) continue;
            while (n < 10 && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
                int L = (int)strlen(fi.fname);
                const char *ext = L > 4 ? fi.fname + L - 4 : "";
                if (fi.fattrib & AM_DIR) continue;
                if (!(fpga ? (streq(ext, ".RBF") || streq(ext, ".rbf")) : (streq(ext, ".LDR") || streq(ext, ".ldr")))) continue;
                snprintf_(img_path[fpga][n], sizeof img_path[fpga][n], "\\%s\\%s", dirs[k] + 1, fi.fname);
                n++;
            }
            f_closedir(&d);
        }
    if (cur[0]) {                                                   /* the configured file is always a choice */
        int found = 0;
        for (int i = 1; i < n; i++) found |= streq(img_path[fpga][i], cur);
        if (!found && n < 10) snprintf_(img_path[fpga][n++], sizeof img_path[fpga][0], "%s", cur);
    }
    img_n[fpga] = n;
}
static int img_cur(int fpga) { uint32_t *c; char *cur = rad_cfg_img(fpga, &c); for (int i = 0; i < img_n[fpga]; i++) if (streq(img_path[fpga][i], cur)) return i; return 0; }
static void enum_info(int id, int *n)
{
    switch (id) {
    case I_BL: *n = N(v_bl); break;
    case I_THEME: *n = 4; break;
    case I_HOME: *n = 3; break;
    case I_UISET: case I_3D: case I_MSTYLE: *n = 2; break;
    case I_AFLIMIT: *n = N(v_afl); break;
    case I_AGC: *n = 4; break;
    case I_STEP: *n = N(v_step); break;
    case I_DIAL: *n = N(v_dial); break;
    case I_SPAN: *n = RAD_NSPAN; break;                             /* (the value: the zoom level, 0 = 2 MHz .. 8 = 6 kHz) */
    case I_WFSPEED: case I_3DSPEED: *n = 6; break;
    case I_SMOOTH: *n = 5; break;
    case I_WFMAP: *n = 3; break;
    case I_RANGE: *n = 4; break;
    case I_RATE: *n = 3; break;
    case I_EDGE: *n = N(v_edge); break;
    case I_MSEL: *n = MT_N; break;
    case I_MDYN: *n = MDYN_N; break;
    case I_MRATE: *n = N(v_mrate); break;
    case I_XPROF: *n = 4; break;
    case I_DSPIMG: *n = img_n[0]; break;
    case I_FPGAIMG: *n = img_n[1]; break;
    default: *n = 2; break;
    }
}
static void int_info(int id, int *lo, int *hi, int *digits)        /* digits > 0: edited digit by digit (cursor) */
{
    *digits = 0;
    switch (id) {
    case I_AFSTART: *lo = 0; *hi = 255; break;
    case I_REF: *lo = -30; *hi = 30; break;
    case I_TIMEH: *lo = 0; *hi = 23; break;
    case I_TIMEM: *lo = 0; *hi = 59; break;
    case I_XRFLO: case I_XRFHI: *lo = 0; *hi = 300000000; *digits = 9; break;      /* kHz: up to 300 GHz */
    case I_XIF: *lo = 0; *hi = 470000; *digits = 6; break;
    case I_XERR: *lo = -99999; *hi = 99999; *digits = 5; break;
    case I_XPWR: *lo = 0; *hi = 10000; *digits = 5; break;
    default: *lo = 0; *hi = 1; break;
    }
}
static uint32_t utc_now(int *ok) { uint32_t e = 0; *ok = !m_gps_rtc_read(&e); return e - (uint32_t)(m_gps_tz() * 60); }
static int get(int id)
{
    int ok;
    switch (id) {
    case I_BL: return idx_of(v_bl, N(v_bl), rad_bl);
    case I_THEME: return rad_theme;
    case I_HOME: return ui_home == SC_ANALOG ? 1 : ui_home == SC_DUAL ? 2 : 0;
    case I_UISET: return rad_uiset;
    case I_KEYS: return rad_keys_on;
    case I_AA: return rad_aa;
    case I_AFSTART: return *rad_cfg_int("af");
    case I_MUTESTART: return *rad_cfg_int("mute");
    case I_BOOTMUTE: return rad_bootmute;
    case I_AFLIMIT: return idx_of(v_afl, N(v_afl), rad_aflimit);
    case I_USBAF: return mif_usb_af_get() != 0;
    case I_AGC: return rad_agc & 3;
    case I_STEP: return idx_of(v_step, N(v_step), rad_step);
    case I_DIAL: return idx_of(v_dial, N(v_dial), rad_dialdiv);
    case I_PRE: return rfp_preamp() != 0;
    case I_ATT: return rfp_att() != 0;
    case I_NB: return rad_nb;
    case I_NR: return rad_nr;
    case I_AUTO: case I_RUNALL: case I_PRIME: case I_RESTART: return *rad_cfg_int(id == I_AUTO ? "autostart" : id == I_RUNALL ? "runall" : id == I_PRIME ? "adcprime" : "restart");
    case I_SCOPE: return rad_scope;
    case I_SCOPEAUTO: return rad_scopeauto;
    case I_WFSPEED: return rad_wf_speed;
    case I_WFMAP: return rad_wfmap;
    case I_RANGE: return rad_scope_range;
    case I_3DSPEED: return rad_3d_speed;
    case I_ACC: return rad_scope_acc;
    case I_SMOOTH: return rad_scope_smooth;
    case I_3D: return rad_scope3d;
    case I_SPAN: return rad_zoom_level(rad_span);
    case I_REF: return rad_scope_ref;
    case I_RATE: return rad_scope_rate - 1;
    case I_EDGE: return idx_of(v_edge, N(v_edge), rad_scope_clip);
    case I_MSEL: return rad_meter_sel;
    case I_MSTYLE: return rad_meter_style;
    case I_MDYN: return rad_meter_dyn;
    case I_MRATE: return idx_of(v_mrate, N(v_mrate), rad_meter_hz);
    case I_PEP: return rad_pep;
    case I_DBM: return rad_dbm;
    case I_XPROF: return ui_xv_cur;
    case I_XRFLO: return (int)ui_xv[ui_xv_cur].rf_lo_khz;
    case I_XRFHI: return (int)ui_xv[ui_xv_cur].rf_hi_khz;
    case I_XIF: return (int)ui_xv[ui_xv_cur].if_khz;
    case I_XERR: return ui_xv[ui_xv_cur].lo_err_hz;
    case I_XPWR: return ui_xv[ui_xv_cur].pwr_mw;
    case I_TIMEH: return (int)(utc_now(&ok) / 3600u % 24u);
    case I_TIMEM: return (int)(utc_now(&ok) / 60u % 60u);
    case I_DSPIMG: return img_cur(0);
    case I_FPGAIMG: return img_cur(1);
    case I_TLOG: return touch_log_on;
    default: return 0;
    }
}
static void rtc_set(int h, int m)           /* UTC hour / minute: the date and the time zone kept, seconds 0 */
{
    int ok; uint32_t u = utc_now(&ok), r;
    if (!ok) u = 0;
    u = u - u % 86400u + (uint32_t)h * 3600u + (uint32_t)m * 60u;
    r = (uint32_t)m_gps_rtc_write(u + (uint32_t)(m_gps_tz() * 60), 0xAA);
    rad_say(r ? "RTC not written (%d)" : "RTC set to %02d:%02d UTC", r ? (int)r : h, m);
}
static int stored(int id) { for (int i = 0; i < n_it; i++) if (it[i].id == id) return it[i].key != 0; return 0; }
static void put(int id, int v)
{
    int was_night = rad_night;
    switch (id) {
    case I_BL: rad_backlight(v_bl[v]); break;
    case I_THEME: ui_theme_set(v); if (rad_night != was_night) rad_backlight(rad_night ? 10 : 60); break;
    case I_HOME: ui_home = v == 1 ? SC_ANALOG : v == 2 ? SC_DUAL : SC_MAIN; break;
    case I_UISET: rad_uiset = v; ui_load(); break;
    case I_KEYS: rad_keys_on = v; break;
    case I_AA: rad_aa = v; rad_ui_fresh(); break;
    case I_AFSTART: *rad_cfg_int("af") = v; break;
    case I_MUTESTART: *rad_cfg_int("mute") = v; break;
    case I_BOOTMUTE: rad_bootmute = v; break;
    case I_AFLIMIT: rad_aflimit = v_afl[v]; if (rad_af > rad_aflimit) rad_set_af(rad_aflimit); break;
    case I_USBAF: mif_usb_af(v); break;
    case I_AGC: if (rad_on) { for (int k = 0; k < 4 && (rad_agc & 3) != v; k++) rad_agc_next(); } else rad_agc = v; break;
    case I_STEP: rad_step = v_step[v]; break;
    case I_DIAL: rad_dialdiv = v_dial[v]; break;
    case I_PRE: if (rad_on && (rfp_preamp() != 0) != v) rad_pre_toggle(); break;
    case I_ATT: if (rad_on && (rfp_att() != 0) != v) rad_att_toggle(); break;
    case I_NB: if (rad_on && rad_nb != v) rad_nb_toggle(); break;
    case I_NR: if (rad_on && rad_nr != v) rad_nr_toggle(); break;
    case I_AUTO: case I_RUNALL: case I_PRIME: case I_RESTART: *rad_cfg_int(id == I_AUTO ? "autostart" : id == I_RUNALL ? "runall" : id == I_PRIME ? "adcprime" : "restart") = v; break;
    case I_SCOPE: if (rad_on && rad_scope != v) rad_scope_set(v); break;
    case I_SCOPEAUTO: rad_scopeauto = v; break;
    case I_WFSPEED: rad_wf_speed = v; break;
    case I_WFMAP: rad_wfmap = v; rad_ui_fresh(); break;
    case I_RANGE: rad_scope_range = v; break;
    case I_3DSPEED: rad_3d_speed = v; break;
    case I_ACC: rad_scope_acc = v; break;
    case I_SMOOTH: rad_scope_smooth = v; break;
    case I_3D: rad_scope3d = v; break;
    case I_SPAN: rad_span = rad_span_of_level(v); if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); break;   /* (> 25 MHz: from 250 kHz) */
    case I_REF: rad_scope_ref = v; break;
    case I_RATE: rad_scope_rate = v + 1; if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); break;
    case I_EDGE: rad_scope_clip = v_edge[v]; break;
    case I_MSEL: rad_meter_sel = v; rad_view_meter_reset(); break;
    case I_MSTYLE: rad_meter_style = v; rad_view_meter_reset(); break;
    case I_MDYN: rad_meter_dyn = v; break;
    case I_MRATE: rad_meter_hz = v_mrate[v]; break;
    case I_PEP: rad_pep = v; break;
    case I_DBM: rad_dbm = v; break;
    case I_XPROF: ui_xv_cur = v; break;
    case I_XRFLO: ui_xv[ui_xv_cur].rf_lo_khz = (uint32_t)v; break;
    case I_XRFHI: ui_xv[ui_xv_cur].rf_hi_khz = (uint32_t)v; break;
    case I_XIF: ui_xv[ui_xv_cur].if_khz = (uint32_t)v; break;
    case I_XERR: ui_xv[ui_xv_cur].lo_err_hz = v; break;
    case I_XPWR: ui_xv[ui_xv_cur].pwr_mw = (uint16_t)v; break;
    case I_TIMEH: { int ok; rtc_set(v, (int)(utc_now(&ok) / 60u % 60u)); } break;
    case I_TIMEM: { int ok; rtc_set((int)(utc_now(&ok) / 3600u % 24u), v); } break;
    case I_DSPIMG: case I_FPGAIMG: {
        int f = id == I_FPGAIMG; uint32_t *crc; char *p = rad_cfg_img(f, &crc);
        snprintf_(p, 64, "%s", img_path[f][v]); *crc = 0;
        break; }
    case I_TLOG: touch_log_on = v; break;
    default: return;
    }
    if (stored(id)) set_dirty = 1;
    rad_ui_mark();
}
static void label(int id, int v, char *o, int cap)                /* the text of value v */
{
    char t[24];
    switch (id) {
    case I_BL: snprintf_(o, cap, "%d %%", v_bl[v % N(v_bl)]); return;
    case I_THEME: snprintf_(o, cap, "%s", l_theme[v & 3]); return;
    case I_HOME: snprintf_(o, cap, "%s", l_home[v % 3]); return;
    case I_UISET: snprintf_(o, cap, "%s", l_uiset[v & 1]); return;
    case I_AFLIMIT: snprintf_(o, cap, "%d", v_afl[v % N(v_afl)]); return;
    case I_AGC: snprintf_(o, cap, "%s", l_agc[v & 3]); return;
    case I_STEP: snprintf_(o, cap, "%s", rad_step_text(v_step[v % N(v_step)])); return;
    case I_DIAL: snprintf_(o, cap, "1/%d", v_dial[v % N(v_dial)]); return;
    case I_3D: snprintf_(o, cap, "%s", l_3d[v & 1]); return;
    case I_SPAN: snprintf_(o, cap, "%s", rad_span_text(rad_span_of_level(v))); return;
    case I_WFSPEED: case I_3DSPEED: snprintf_(o, cap, "%s lines", rad_speed_text(v)); return;
    case I_WFMAP: snprintf_(o, cap, "%s", v == 0 ? "classic (strength)" : v == 1 ? "mono" : "theme"); return;
    case I_RANGE: { static const int r[4] = { 30, 45, 60, 75 }; snprintf_(o, cap, "%d dB", r[v & 3]); } return;
    case I_ACC: snprintf_(o, cap, "%s", v ? "peak hold" : "average"); return;
    case I_SMOOTH: if (v) snprintf_(o, cap, "1/%d a frame", 1 << v); else snprintf_(o, cap, "off"); return;
    case I_RATE: snprintf_(o, cap, "%s", l_rate[v % 3]); return;
    case I_EDGE: if (v_edge[v % N(v_edge)] < 0) snprintf_(o, cap, "auto"); else snprintf_(o, cap, "%d bins", v_edge[v % N(v_edge)]); return;
    case I_MSEL: snprintf_(o, cap, "%s", l_msel[v % MT_N]); return;
    case I_MSTYLE: snprintf_(o, cap, "%s", l_style[v & 1]); return;
    case I_MDYN: snprintf_(o, cap, "%s", mdyn_name[v % MDYN_N]); return;
    case I_MRATE: snprintf_(o, cap, "%d /s", v_mrate[v % N(v_mrate)]); return;
    case I_XPROF: snprintf_(o, cap, "%d  %s", v + 1, ui_xv[v & 3].name); return;
    case I_REF: snprintf_(o, cap, "%s%d dB", v > 0 ? "+" : "", v); return;
    case I_TIMEH: case I_TIMEM: snprintf_(o, cap, "%02d", v); return;
    case I_DSPIMG: case I_FPGAIMG: { int f = id == I_FPGAIMG; snprintf_(o, cap, "%s", v == 0 ? "ICOM (IC553)" : img_path[f][v % 10]); return; }
    case I_XRFLO: case I_XRFHI: case I_XIF: snprintf_(t, sizeof t, "%d", v); snprintf_(o, cap, "%s kHz", t); return;
    case I_XERR: snprintf_(o, cap, "%d Hz", v); return;
    case I_XPWR: snprintf_(o, cap, "%d mW (not used)", v); return;
    case I_AFSTART: snprintf_(o, cap, "%d", v); return;
    default: snprintf_(o, cap, "%s", v ? "on" : "off"); return;
    }
}
static void ro_text(int id, char *o, int cap)
{
    if (id >= I_STACK && id < I_STACK + RAD_NBAND) {                /* the band's three stack registers */
        int b = id - I_STACK, n = 0;
        for (int r = 0; r < RAD_NSTACK; r++) {
            const struct rad_vfo *v = &rad_stack[b][r];
            uint32_t f = v->hz ? v->hz : rad_bands[b].def;
            n += snprintf_(o + n, cap - n, "%s%u.%03u %s", r ? " / " : "", f / 1000000u, f / 1000u % 1000u, rad_mname[v->hz ? v->mode : rad_bands[b].mode]);
        }
        return;
    }
    if (id >= I_CAL && id < I_CAL + 16) {
        uint32_t hi; int off, pre, att;
        if (smeter_cal_get(id - I_CAL, &hi, &off, &pre, &att)) { o[0] = 0; return; }
        snprintf_(o, cap, "%s%d.%d PRE %s%d.%d ATT %d.%d dB", off < 0 ? "-" : "", (off < 0 ? -off : off) / 10, (off < 0 ? -off : off) % 10,
                  pre < 0 ? "-" : "+", (pre < 0 ? -pre : pre) / 10, (pre < 0 ? -pre : pre) % 10, att / 10, att % 10);
        return;
    }
    switch (id) {
    case I_TX: snprintf_(o, cap, "DISABLED (receive only)"); return;
    case I_XTX: snprintf_(o, cap, "TX inhibit (TX disabled)"); return;
    case I_CALSRC: snprintf_(o, cap, "IARU R1, docs/SMETER_CAL.md (read only)"); return;
    case I_FW: snprintf_(o, cap, "diag 0.8 %s", __TIME__); return;
    case I_DSPRUN: ui_bind_text(B_DSP_OWN, 0, o, cap); return;
    case I_UIERR: snprintf_(o, cap, "%s", ui_err[0] ? ui_err : "none"); return;
    default: o[0] = 0; return;
    }
}

/* ---------------------------------------------------------------- the list widget's view of a group */
static int item_of(int g, int i) { for (int k = 0, n = 0; k < n_it; k++) if (it[k].g == g && n++ == i) return k; return -1; }
int set_ngroups(void) { return G_N; }
/* the editor's state (below); the CHOICE screen's list = the choices of the item being edited (08L: enum / on-off / image) */
static int e_k = -1, e_val, e_old, e_cur, g_page, g_sel; static char e_str[10], e_old_str[10];
static int choosing(void) { return ui_cur == SC_CHOICE && e_k >= 0; }
int rad_menu_count(void)
{
    int n = 0;
    build();
    if (choosing()) { enum_info(it[e_k].id, &n); return n; }
    for (int k = 0; k < n_it; k++) n += it[k].g == set_grp;
    return n;
}
const char *rad_menu_item(int i)
{
    static char lb[48];
    int k;
    if (choosing()) { label(it[e_k].id, i, lb, sizeof lb); return lb; }
    k = item_of(set_grp, i);
    return k < 0 ? "" : it[k].name;
}
void rad_menu_val(int i, char *o, int cap)
{
    int k = item_of(set_grp, i);
    o[0] = 0;
    if (choosing()) { snprintf_(o, cap, "%s", i == e_val ? "* now" : ""); return; }
    if (k < 0) return;
    switch (it[k].kind) {
    case K_RO: ro_text(it[k].id, o, cap); return;
    case K_ACT: snprintf_(o, cap, "%s", it[k].id == I_RX ? (rad_on ? "ON - tap: off" : "off - tap: on") : "open"); return;
    case K_STR: snprintf_(o, cap, "%s", ui_xv[ui_xv_cur].name); return;
    case K_INT: case K_ENUM: case K_BOOL: case K_IMG: label(it[k].id, get(it[k].id), o, cap); return;
    }
}
void set_group_text(int g, char *o, int cap)
{
    static const char *const sum[G_N] = { "theme, light", "AF, USB audio", "AGC, step, start", "2D/3D, span", "S, Po, style",
                                          "stacks, entry", "4 profiles", "S-meter table", "time, images", "pages, touch" };   /* (<= 18: a tile) */
    build();
    snprintf_(o, cap, "%s|%s", g >= 0 && g < G_N ? grp_name[g] : "?", g >= 0 && g < G_N ? sum[g] : "");
}

/* ---------------------------------------------------------------- the editor (the type from the item: range -> EDIT with - / +, enum /
 * on-off / image -> CHOICE: a list of the choices, text -> EDIT with a cursor) */
void rad_menu_do(int i, int dir)
{
    int k = item_of(set_grp, i), id;
    (void)dir;
    if (choosing()) {                                               /* CHOICE: this one (taken at once; CANCEL brings the old back) */
        int n; enum_info(it[e_k].id, &n);
        if (i < 0 || i >= n) return;
        e_val = i;
        if (it[e_k].kind == K_IMG) set_dirty = 1; else put(it[e_k].id, e_val);
        rad_ui_mark();
        return;
    }
    build();
    if (k < 0) return;
    id = it[k].id;
    switch (it[k].kind) {
    case K_RO: return;
    case K_ACT:
        switch (id) {
        case I_VFO: ui_action(A_VFO_SWAP, 0, 0); break;
        case I_VFOCOPY: ui_action(A_VFO_COPY, 0, 0); break;
        case I_RX: ui_go(ui_home); if (rad_on) rad_ui_stop(); else rad_ui_start(); break;
        case I_BANDSEL: ui_go(SC_BAND); break;
        case I_FINP: ui_action(A_FREQ_ENTRY, 0, 0); break;
        case I_XSCREEN: ui_go(SC_XVTR); break;
        case I_SAVE: ui_action(A_CFG_SAVE, 0, 0); break;
        case I_DIAGPG: ui_go(ui_home); ui_page = 0; ui_redraw(); break;
        case I_UIRELOAD: ui_load(); rad_say("layouts reloaded%s", ui_err[0] ? " (errors: see Layout errors)" : ""); break;
        case I_UIEXPORT: { char a[8] = "export"; m_ui_cmd(a); rad_say("layouts written to \\OPEN705\\UI\\"); } break;
        default: break;
        }
        rad_ui_mark();
        return;
    case K_IMG: img_scan(id == I_FPGAIMG); break;
    default: break;
    }
    e_k = k; e_cur = 0; g_page = rad_menu_page; g_sel = rad_sel;
    if (it[k].kind == K_STR) { snprintf_(e_str, sizeof e_str, "%s", ui_xv[ui_xv_cur].name); snprintf_(e_old_str, sizeof e_old_str, "%s", e_str); }
    else e_val = e_old = get(id);
    if (it[k].kind == K_ENUM || it[k].kind == K_BOOL || it[k].kind == K_IMG) {   /* a list of the choices, the current one marked */
        ui_go(SC_CHOICE);
        rad_sel = e_val; rad_menu_page = e_val / 5;
    } else ui_go(SC_EDIT);
}
static void back_to_group(void)             /* OK / CANCEL: the group list where it was */
{
    ui_action(A_BACK, 0, 0);
    if (ui_cur == SC_GROUP) { rad_menu_page = g_page; rad_sel = g_sel; rad_ui_mark(); }
}
static const char charset[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";
void set_edit_step(int dir)
{
    int id, lo, hi, dg, n;
    if (e_k < 0) return;
    id = it[e_k].id;
    switch (it[e_k].kind) {
    case K_STR: {                                                   /* the character at the cursor through the set */
        int L = (int)strlen(e_str), c = 0;
        if (e_cur >= L) { if (L < 9) { e_str[L] = ' '; e_str[L + 1] = 0; } else return; }
        while (charset[c] && charset[c] != e_str[e_cur]) c++;
        c = (c + dir + (int)sizeof charset - 1) % ((int)sizeof charset - 1);
        e_str[e_cur] = charset[c];
        snprintf_(ui_xv[ui_xv_cur].name, sizeof ui_xv[0].name, "%s", e_str);
        { int L2 = (int)strlen(ui_xv[ui_xv_cur].name); while (L2 && ui_xv[ui_xv_cur].name[L2 - 1] == ' ') ui_xv[ui_xv_cur].name[--L2] = 0; }
        set_dirty = 1; rad_ui_mark();
        return; }
    case K_INT: {
        int64_t v;
        int_info(id, &lo, &hi, &dg);
        if (dg) { int64_t p = 1; for (int k = 0; k < dg - 1 - e_cur; k++) p *= 10; v = (int64_t)e_val + dir * p; }   /* the cursor's digit */
        else v = (int64_t)e_val + dir * (id == I_REF ? 5 : 1);
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        e_val = (int)v; put(id, e_val);
        return; }
    case K_BOOL: e_val = !e_val; put(id, e_val); return;
    default:
        enum_info(id, &n);
        if (n < 1) return;
        e_val = (e_val + dir % n + n) % n;
        if (it[e_k].kind == K_IMG) { set_dirty = 1; rad_ui_mark(); return; }      /* (an image: taken at OK) */
        put(id, e_val);
        return;
    }
}
void set_edit_cursor(int dir)
{
    int lo, hi, dg;
    if (e_k < 0) return;
    if (it[e_k].kind == K_STR) { e_cur += dir; if (e_cur < 0) e_cur = 0; if (e_cur > 8) e_cur = 8; }
    else if (it[e_k].kind == K_INT) { int_info(it[e_k].id, &lo, &hi, &dg); if (dg) { e_cur += dir; if (e_cur < 0) e_cur = 0; if (e_cur > dg - 1) e_cur = dg - 1; } }
    rad_ui_mark();
}
void set_edit_ok(void)
{
    if (e_k >= 0 && it[e_k].kind == K_IMG) {                        /* the image: CRC-checked now when the receiver is off */
        int f = it[e_k].id == I_FPGAIMG;
        put(it[e_k].id, e_val);
        if (!rad_on && e_val) {
            char why[96]; uint32_t *crc; char *p = rad_cfg_img(f, &crc);
            int ok = f ? m_boot_fpga_auto(p, 0, why, sizeof why) : m_boot_dsp_auto(p, 0, why, sizeof why);
            if (!ok) { put(it[e_k].id, e_old); rad_say("refused: %s", why); }
            else rad_say("%s checked (allow-list), used from the next start", p);
        } else if (e_val) rad_say("taken; checked by CRC at the next start");
    }
    e_k = -1;
    back_to_group();
}
void set_edit_cancel(void)
{
    if (e_k >= 0) {
        if (it[e_k].kind == K_STR) snprintf_(ui_xv[ui_xv_cur].name, sizeof ui_xv[0].name, "%s", e_old_str);
        else if (it[e_k].kind != K_IMG && e_val != e_old) put(it[e_k].id, e_old);
    }
    e_k = -1;
    back_to_group();
}
void set_edit_texts(char *name, char *val, char *help, int cap)
{
    int lo, hi, dg;
    name[0] = val[0] = help[0] = 0;
    if (e_k < 0) return;
    snprintf_(name, cap, "%s > %s", grp_name[it[e_k].g], it[e_k].name);
    switch (it[e_k].kind) {
    case K_STR: {
        char s[12]; int L;
        snprintf_(s, sizeof s, "%-9s", e_str);
        L = (int)strlen(s);
        snprintf_(val, cap, "%s", s);
        (void)L;
        snprintf_(help, cap, "character %d: MULTI or -/+ change it, < > move", e_cur + 1);
        return; }
    case K_INT:
        int_info(it[e_k].id, &lo, &hi, &dg);
        label(it[e_k].id, e_val, val, cap);
        if (dg) snprintf_(help, cap, "digit %d of %d (< > move): %d .. %d", e_cur + 1, dg, lo, hi);
        else snprintf_(help, cap, "%d .. %d: MULTI or -/+, push = OK", lo, hi);
        return;
    default:
        label(it[e_k].id, e_val, val, cap);
        if (it[e_k].kind == K_IMG) snprintf_(help, cap, "CRC-checked against the allow-list (OK)");
        else snprintf_(help, cap, "MULTI or - / +; MULTI push = OK");
        return;
    }
}
void set_xvtr_open(int field)               /* XVTR screen rows: 0 name, 1 RF from, 2 RF to, 3 IF, 4 LO error, 5 power */
{
    static const int ids[6] = { I_XNAME, I_XRFLO, I_XRFHI, I_XIF, I_XERR, I_XPWR };
    build();
    set_grp = G_XVTR;
    for (int i = 0; i < rad_menu_count(); i++) if (it[item_of(G_XVTR, i)].id == ids[field % 6]) { rad_menu_do(i, 1); return; }
}

/* ---------------------------------------------------------------- transverter profiles in RADIO.CFG */
void set_xvtr_reset(void)
{
    for (int i = 0; i < 4; i++) { memset(&ui_xv[i], 0, sizeof ui_xv[i]); snprintf_(ui_xv[i].name, sizeof ui_xv[i].name, "XVTR%d", i + 1); ui_xv[i].txinh = 1; }
}
static int field(const char **p, int32_t *v)
{
    int neg = **p == '-', any = 0; int64_t x = 0;
    if (neg) (*p)++;
    while (**p >= '0' && **p <= '9') { x = x * 10 + (**p - '0'); (*p)++; any = 1; if (x > 2000000000) return -1; }
    if (!any) return -1;
    if (**p == ',') (*p)++;
    *v = (int32_t)(neg ? -x : x);
    return 0;
}
int set_xvtr_parse(int n, const char *v)
{
    struct xvtr x; int32_t a[5]; int L = 0;
    if (n < 0 || n > 3) return -1;
    memset(&x, 0, sizeof x);
    while (*v && *v != ',' && L < 9) x.name[L++] = *v++;
    if (*v != ',') return -1;
    v++;
    for (int i = 0; i < 5; i++) if (field(&v, &a[i])) return -1;
    x.rf_lo_khz = (uint32_t)a[0]; x.rf_hi_khz = (uint32_t)a[1]; x.if_khz = (uint32_t)a[2]; x.lo_err_hz = a[3]; x.pwr_mw = (uint16_t)a[4]; x.txinh = 1;
    ui_xv[n] = x;
    return 0;
}

/* ---------------------------------------------------------------- RADIO.CFG written back */
#define CFG "/OPEN705/RADIO.CFG"
#define TMP "/OPEN705/RADIO.TMP"
#define BAK "/OPEN705/RADIO.BAK"
static const char *const managed[] = { "bl", "theme", "home", "uiset", "keys", "aa", "bootmute", "af", "mute", "aflimit", "usbaf", "agc", "step", "dialdiv",
                                       "autostart", "runall", "adcprime", "restart", "scope3d", "scopeauto", "wfmap", "range", "wfspeed", "speed3d", "scopeacc", "smooth", "meterstyle", "meterdyn", "meter", "pep",
                                       "smeterdbm", "dsp", "dspcrc", "fpga", "fpgacrc", "xvtr1", "xvtr2", "xvtr3", "xvtr4" };
#define NMAN (int)(sizeof managed / sizeof managed[0])
static int line_of(int m, char *o, int cap)                         /* "key=value" of managed key m */
{
    const char *k = managed[m];
    uint32_t *crc;
    if (k[0] == 'x' && k[1] == 'v') {
        const struct xvtr *x = &ui_xv[k[4] - '1'];
        return snprintf_(o, cap, "%s=%s,%u,%u,%u,%d,%u", k, x->name, x->rf_lo_khz, x->rf_hi_khz, x->if_khz, x->lo_err_hz, x->pwr_mw);
    }
    if (streq(k, "theme")) return snprintf_(o, cap, "theme=%s", k_theme[rad_theme & 3]);
    if (streq(k, "home")) return snprintf_(o, cap, "home=%s", k_home[get(I_HOME)]);
    if (streq(k, "uiset")) return snprintf_(o, cap, "uiset=%s", k_uiset[rad_uiset & 1]);
    if (streq(k, "agc")) return snprintf_(o, cap, "agc=%s", k_agc[rad_agc & 3]);
    if (streq(k, "scopeacc")) return snprintf_(o, cap, "scopeacc=%s", rad_scope_acc ? "peak" : "avg");
    if (streq(k, "wfmap")) return snprintf_(o, cap, "wfmap=%s", rad_wfmap == 1 ? "mono" : rad_wfmap == 2 ? "theme" : "classic");
    if (streq(k, "range")) { static const int r[4] = { 30, 45, 60, 75 }; return snprintf_(o, cap, "range=%d", r[rad_scope_range & 3]); }
    if (streq(k, "meterstyle")) return snprintf_(o, cap, "meterstyle=%s", k_style[rad_meter_style & 1]);
    if (streq(k, "meterdyn")) return snprintf_(o, cap, "meterdyn=%s", k_dyn[rad_meter_dyn % 3]);
    if (streq(k, "dsp") || streq(k, "fpga")) return snprintf_(o, cap, "%s=%s", k, rad_cfg_img(k[0] == 'f', &crc));
    if (streq(k, "dspcrc") || streq(k, "fpgacrc")) { rad_cfg_img(k[0] == 'f', &crc); return snprintf_(o, cap, "%s=%08x", k, *crc); }
    {
        int v = streq(k, "bl") ? rad_bl : streq(k, "keys") ? rad_keys_on : streq(k, "aa") ? rad_aa : streq(k, "bootmute") ? rad_bootmute : streq(k, "af") ? *rad_cfg_int("af") : streq(k, "mute") ? *rad_cfg_int("mute") :
                streq(k, "aflimit") ? rad_aflimit : streq(k, "usbaf") ? mif_usb_af_get() != 0 : streq(k, "step") ? rad_step : streq(k, "dialdiv") ? rad_dialdiv :
                streq(k, "scope3d") ? rad_scope3d : streq(k, "scopeauto") ? rad_scopeauto : streq(k, "wfspeed") ? rad_wf_speed : streq(k, "speed3d") ? rad_3d_speed :
                streq(k, "smooth") ? rad_scope_smooth : streq(k, "meter") ? rad_meter_hz : streq(k, "pep") ? rad_pep : streq(k, "smeterdbm") ? rad_dbm :
                *rad_cfg_int(k);
        return snprintf_(o, cap, "%s=%d", k, v);
    }
}
int set_save_count;                         /* RADIO.CFG writes (tests) */
int set_save(char *why, int cap)
{
    static FIL f; static char in[4096], out[6144];
    UINT n = 0; int on = 0, r, had = 0; uint8_t done[NMAN];
    char *p, *e;
    build();
    memset(done, 0, sizeof done);
    if (sd_use() || !sd_mounted) { snprintf_(why, cap, "no SD card"); return -1; }
    in[0] = 0;
    r = f_open(&f, CFG, FA_READ);
    if (r != FR_OK && r != FR_NO_FILE && r != FR_NO_PATH) {         /* a card error is NOT "no file": set up again, else stop */
        if (sd_use() || (r = f_open(&f, CFG, FA_READ)) != FR_OK) {
            if (r != FR_NO_FILE && r != FR_NO_PATH) { snprintf_(why, cap, "RADIO.CFG not readable (%d)", r); return -1; }
        }
    }
    if (r == FR_OK) {
        had = 1;
        r = f_read(&f, in, sizeof in - 1, &n); f_close(&f);
        if (r != FR_OK) { snprintf_(why, cap, "RADIO.CFG not readable"); return -1; }
        if (n >= sizeof in - 1) { snprintf_(why, cap, "RADIO.CFG longer than 4 KB: edit it on a PC"); return -1; }
        in[n] = 0;
    }
    for (p = in; *p; p = e) {                                       /* every line: kept, or a managed key's line replaced */
        char key[16]; int kl = 0, m = -1, L;
        for (e = p; *e && *e != '\n'; e++) { }
        L = (int)(e - p);
        if (*e) e++;
        { const char *q = p; while (*q == ' ' || *q == '\t') q++; while (q < p + L && *q != '=' && *q != ' ' && kl < 15) key[kl++] = *q++; }
        key[kl] = 0;
        if (streq(key, "night")) continue;                          /* (theme= replaces it) */
        for (int i = 0; i < NMAN; i++) if (streq(key, managed[i])) m = i;
        if (m >= 0) {
            if (done[m]) continue;                                  /* a later duplicate: dropped */
            done[m] = 1;
            on += line_of(m, out + on, (int)sizeof out - on - 2);
            out[on++] = '\n';
        } else {
            if (L && p[L - 1] == '\r') L--;
            if (on + L + 2 >= (int)sizeof out) { snprintf_(why, cap, "RADIO.CFG too long"); return -1; }
            memcpy(out + on, p, (size_t)L); on += L; out[on++] = '\n';
        }
    }
    for (int i = 0; i < NMAN; i++) {
        if (done[i]) continue;
        if ((streq(managed[i], "dsp") || streq(managed[i], "fpga") || streq(managed[i], "dspcrc") || streq(managed[i], "fpgacrc"))) {
            uint32_t *crc; char *pth = rad_cfg_img(managed[i][0] == 'f', &crc);
            if (!pth[0] && !*crc) continue;                         /* (ICOM's images: no line needed) */
        }
        on += line_of(i, out + on, (int)sizeof out - on - 2);
        out[on++] = '\n';
    }
    f_mkdir("/OPEN705");
    if ((r = f_open(&f, TMP, FA_CREATE_ALWAYS | FA_WRITE)) != FR_OK) {           /* once more after the card is set up again */
        if (sd_use() || (r = f_open(&f, TMP, FA_CREATE_ALWAYS | FA_WRITE)) != FR_OK) { snprintf_(why, cap, "RADIO.TMP not created (%d)", r); return -1; }
    }
    r = f_write(&f, out, (UINT)on, &n);
    if (r == FR_OK) r = f_sync(&f);
    f_close(&f);
    if (r != FR_OK || (int)n != on) { f_unlink(TMP); snprintf_(why, cap, "RADIO.TMP not written (%d)", r); return -1; }
    if (f_open(&f, TMP, FA_READ) != FR_OK || f_size(&f) != (FSIZE_t)on) { f_close(&f); f_unlink(TMP); snprintf_(why, cap, "RADIO.TMP read-back failed"); return -1; }
    f_close(&f);
    f_unlink(BAK);
    if (had && (r = f_rename(CFG, BAK)) != FR_OK) { snprintf_(why, cap, "RADIO.CFG not renamed to RADIO.BAK (%d)", r); return -1; }
    if ((r = f_rename(TMP, CFG)) != FR_OK) { snprintf_(why, cap, "RADIO.TMP not renamed (%d; RADIO.BAK holds the old file)", r); log_printf("radio: save: %s", why); return -1; }
    set_dirty = 0; set_save_count++;
    log_printf("radio: settings written to \\OPEN705\\RADIO.CFG (%d bytes; the old file is RADIO.BAK)", on);
    return 0;
}
