/* open705 product firmware - the operator application's receiver model and actions (M1.5; from diag m_radio.c, the control part).
 * Every action is a command to the RT-core (app_cmd -> the command ring); what the receiver really does comes back as events
 * (EV_STATE: frequency, mode, filter, PRE / ATT / NB / NR / AGC / MUTE, RX state; EV_METER: the calibrated S-meter; EV_POWER:
 * Vin / Vd; CAPS: scope, side tone). The UI (input.c, view.c, lay.c, menu.c) reads the rad_* variables as in diag; an action sets
 * its variable at once (the screen follows the knob) and the next EV_STATE confirms or corrects it. Band stacks and VFO B are the
 * application's (RAM, as diag). v12 (M2 step 2): transmit through TX_ARM / PTT / TX_HEARTBEAT only (the section "transmit" below). */
#include "ui.h"
#include "dg.h"                                    /* (20261218v33: dg_rds_want) */

/* ---- state (ui.h; read by the UI and the tests) */
int  rad_on, rad_page_shown = 1, rad_knobs, rad_tx_presses, rad_band = -1, rad_primed;
uint32_t rad_hz = 7074000u;
int  rad_mode = MIF_USB, rad_fil = 2, rad_step = 100, rad_af, rad_muted = 1;   /* (rad_muted: EV_STATE; the RT-core starts muted until told) */
int  rad_split, rad_rit, rad_dtx, rad_xfc, rad_rit_hz, rad_qsplit_khz;   /* 20261218 (API 0.9, rtcore/vfo.c) */
uint32_t rad_tx_hz = 7074000u, rad_rx_hz = 7074000u;
static int vfo_gen = -1, vfo_reask;
static uint32_t t_vfo_own;                  /* the last VFO_OP / VFO B change sent: an answer older than it is not taken (below) */
#define VFO_OWN_MS 400u
int  rad_vfo, rad_agc = MIF_AGC_MID, rad_rf = 255, rad_sql, rad_nb, rad_nr, rad_kfn;
struct rad_vfo rad_other = { 7074000u, MIF_USB, 2 };
int  rad_scope, rad_span, rad_scope_rate = 2;
int  rad_width, rad_shift, rad_pbt_fn;
int  rad_night, rad_bl = 60, rad_aflimit = 255, rad_dialdiv = 1, rad_meter_hz = 8, rad_keys_on = 1;
char rad_msg[41]; uint32_t rad_msg_t;
struct mif_meter rad_meter; int rad_meter_r = MIF_E_OFF; uint32_t rad_t_start;
int  rad_dbm, rad_scopeauto = 1, rad_bootmute = 0, rad_stone_cap, rad_txboot = 1;   /* (txboot: owner 2026-12-16, TX enabled at power-on) */
/* (bootmute: 0 since 20261215v06, owner 2026-12-15 "start unmuted"; 1 = the night rule) */
static int cap_scope, rx_pending;
static int dbm10_last, held, pre_on, att_on, tuned;
int rad_cfg_af = RAD_START_AF; static int cfg_mute; static int st_mute = -1;   /* st_mute: MUTE of the restored operating state (20261221v86, owner: "dodaj pamiec mute"), -1 = none stored */ /* start values without a live variable (af= / mute=, used with bootmute=0) */
struct app_pw pw;
static int vd_mv = -1;
int ui_lcd_ok = 1, ui_hold, touch_log_on;
uint32_t ui_sheet_t;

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
        rad_stack[b][1].hz = stk_data[b]; rad_stack[b][1].mode = MIF_USBD; rad_stack[b][1].fil = 1;   /* (20261218: the data register = USB-D FIL1) */
        rad_stack[b][2].hz = stk_cw[b]; rad_stack[b][2].mode = MIF_CW; rad_stack[b][2].fil = 2;
        rad_stack_pos[b] = 0;
    }
}
static const uint8_t cycle[5] = { MIF_LSB, MIF_USB, MIF_CW, MIF_AM, MIF_FM };
const char *const rad_mname[MIF_NMODES] = { "LSB", "USB", "CW", "CW-R", "RTTY", "RTTY-R", "AM", "FM", "WFM", "DV", "USB-D" };
static const uint8_t to_api[MIF_NMODES] = { O705_MODE_LSB, O705_MODE_USB, O705_MODE_CW, O705_MODE_CWR, O705_MODE_RTTY, O705_MODE_RTTYR,
                                           O705_MODE_AM, O705_MODE_FM, O705_MODE_WFM, O705_MODE_DV, O705_MODE_USBD };
static int from_api(int m)
{
    static const int8_t t[] = { MIF_LSB, MIF_USB, MIF_AM, MIF_CW, MIF_RTTY, MIF_FM, MIF_WFM, MIF_CWR, MIF_RTTYR, MIF_DV, MIF_LSB, MIF_USBD, MIF_AM, MIF_FM };   /* (LSB-D / AM-D / FM-D: no mode of their own in the application) */
    return m >= 0 && m < (int)sizeof t ? t[m] : MIF_USB;
}

/* ------------------------------------------------------------------ the diag names the copied UI uses */
int  mif_held(void) { return rad_on && held; }
int  rfp_preamp(void) { return pre_on; }
int  rfp_att(void) { return att_on; }
int  power_vd_mv(void) { return vd_mv; }
static struct o705_power pwr; static int pwr_have;      /* 20261216: the last EV_POWER (the RT-core's charge manager, API 0.8) */
int  power_iin_ma(void) { return pwr_have && pwr.iin_ma != O705_NA16 ? (int)pwr.iin_ma : -1; }      /* the charger's input current (BQ25703A ADC, 50 mA steps) */
/* 20261222v94 (owner: on the pack alone the voltmeter read 0.5 V): the voltmeter shows the supply that feeds the radio. DC at the jack (EV_POWER source 5,
 * the RT-core's DC-present logic) = the jack, "Vin" (pw.vin_mv). Otherwise, when the pack is sensed = the pack, "Vbat": BTVIN (main ADC AN7, 8.986 mV a
 * count, pack_mv), else the charger's ADC VBAT when the manager runs. No supply report yet: the jack as before. *bat = 1 for the pack. */
int rad_supply_mv(int *bat)
{
    int b = 0; unsigned mv = pw.vin_mv;
    if (pwr_have && pwr.source != 5) {
        if (pwr.pack_mv != O705_NA16 && pwr.pack_mv) { mv = pwr.pack_mv; b = 1; }
        else if (pwr.vbat_mv != O705_NA16 && pwr.vbat_mv) { mv = pwr.vbat_mv; b = 1; }
        else if (pwr.source == 0) mv = 0;                           /* pack alone, not sensed: the empty jack is no reading */
    }
    if (bat) *bat = b;
    return (int)mv;
}
int  power_ibat_ma(void) { return pwr_have && pwr.ibat_ma != O705_NA16 ? (int)pwr.ibat_ma : -1; }   /* the pack's discharge current on the pack alone (256 mA steps) */
int  m_gps_rtc_read(uint32_t *e) { (void)e; return -1; }   /* no time source in M1.5 */
int  m_gps_rtc_write(uint32_t u, int k) { (void)u; (void)k; return -1; }
int  m_gps_tz(void) { return 0; }
const char *app_dsp_name(void) { return "24D (built in)"; }
int  rad_own_dsp(void) { return cap_scope; }
int  radio_scope_ok(void) { return cap_scope; }
int  mif_usb_af_get(void) { return 1; }     /* (the RT-core sends receiver audio to the USB codec, as diag's default) */
int  mif_usb_af(int on) { (void)on; return 0; }
int  m_boot_fpga_auto(const char *p, uint32_t c, char *why, int cap) { (void)p; (void)c; snprintf_(why, cap, "images are built in"); return 0; }
int  m_boot_dsp_auto(const char *p, uint32_t c, char *why, int cap) { (void)p; (void)c; snprintf_(why, cap, "images are built in"); return 0; }
void m_ui_cmd(char *arg) { (void)arg; }
int *rad_cfg_int(const char *k) { static int none; return streq(k, "af") ? &rad_cfg_af : streq(k, "mute") ? &cfg_mute : &none; }
char *rad_cfg_img(int fpga, uint32_t **crc) { static char n[2][4]; static uint32_t c[2]; *crc = &c[fpga & 1]; return n[fpga & 1]; }

/* ------------------------------------------------------------------ helpers (diag) */
int rad_band_of(uint32_t hz) { for (int i = 0; i < RAD_NBAND; i++) if (hz >= rad_bands[i].lo && hz <= rad_bands[i].hi) return i; return -1; }
int rad_ham_of(uint32_t hz, int region) { return o705_ham_of_r(hz, region); }
const char *rad_step_text(int st)
{
    return st == 10 ? "10 Hz" : st == 100 ? "100 Hz" : st == 1000 ? "1 kHz" : st == 10000 ? "10 kHz" : st == 100000 ? "100 kHz" : "1 MHz";
}
void rad_freq_text(uint32_t hz, char *o, int cap) { snprintf_(o, cap, "%u.%03u.%02u", hz / 1000000u, hz / 1000u % 1000u, hz % 1000u / 10u); }   /* (v08: 10 Hz resolution, owner rule; Hz inside) */
void rad_freq_text64(uint64_t hz, char *o, int cap)   /* 20261218v30: the same for a transverter's RF ("10368.200.00": MHz up to 999999) */
{
    uint32_t k = (uint32_t)(hz / 1000u), h = (uint32_t)(hz % 1000u);
    snprintf_(o, cap, "%u.%03u.%02u", k / 1000u, k % 1000u, h / 10u);
}
void rad_say(const char *fmt, ...)          /* the screen's message line (5 s) + the application's log */
{
    va_list ap;
    va_start(ap, fmt); vsnprintf_(rad_msg, sizeof rad_msg, fmt, ap); va_end(ap);
    rad_msg_t = ms_now();
    log_printf("radio: %s", rad_msg);
    rad_ui_mark();
}

/* ------------------------------------------------------------------ commands */
static uint32_t lv_t[3];                    /* when the application sent it: an EV_STATE from before (its old value) is not taken back */
#define LV_OWN_MS 500u
static int lv_sent[3] = { -1, -1, -1 };    /* 20261220 v70: the AF / RF / SQL the application last sent (EV_STATE levels: only someone else's change is taken) */
static void u8cmd(uint16_t type, int v)
{
    struct o705_set_u8 s = { (uint8_t)v, { 0, 0, 0 } };
    int k = type == O705_MSG_SET_AF ? 0 : type == O705_MSG_SET_RF ? 1 : type == O705_MSG_SET_SQL ? 2 : -1;
    if (k >= 0) { lv_sent[k] = v & 0xFF; lv_t[k] = ms_now(); }
    app_cmd(type, &s, sizeof s, 0);
}
/* 20261220 v70: EV_STATE's levels - AF / RF / SQL that someone else set (CI-V 14 01..03, the API) are followed; the values the application
 * sent itself (also the squelch opened while PTT is held) are not taken back */
uint32_t rad_levels_taken;                  /* (tests) */
void radio_levels_event(const struct o705_state_lv *l)
{
    if (!(l->levels & 1) || lv_sent[0] < 0 || lv_sent[1] < 0 || lv_sent[2] < 0) return;   /* (not before the application's own start values went out) */
    uint32_t now = ms_now();
    if (l->af != lv_sent[0] && now - lv_t[0] >= LV_OWN_MS) { rad_af = l->af > rad_aflimit ? rad_aflimit : l->af; lv_sent[0] = l->af; rad_levels_taken++; idle_note_remote(); rad_ui_mark(); }
    if (l->rf != lv_sent[1] && now - lv_t[1] >= LV_OWN_MS) { rad_rf = l->rf; lv_sent[1] = l->rf; rad_levels_taken++; idle_note_remote(); rad_ui_mark(); }
    if (l->sql != lv_sent[2] && now - lv_t[2] >= LV_OWN_MS) { rad_sql = l->sql; lv_sent[2] = l->sql; rad_levels_taken++; idle_note_remote(); rad_ui_mark(); }
}
/* 20261225 (fw-mic hold_repeat: 50 steps sent, 44 kept): SET_FREQ commands in quick succession (a held mic key, a fast dial) are each
 * answered by an EV_STATE with THAT frequency; one that arrives after the next step took rad_hz back to the older value and the steps
 * between were lost. The frequencies sent in the last FQ_MS are kept: an EV_STATE with one of them that is not the newest is the
 * echo of our own older command - not taken. A change from outside (CI-V, WLAN, a memory) is another frequency and is taken. */
#define FQ_N  8
#define FQ_MS 500u
static uint32_t fq_hz[FQ_N], fq_t[FQ_N]; static int fq_i;
static void freq_cmd(uint32_t hz)
{
    struct o705_set_freq f = { 0, { 0, 0, 0 }, hz };
    fq_i = (fq_i + 1) % FQ_N; fq_hz[fq_i] = hz; fq_t[fq_i] = ms_now();
    app_cmd(O705_MSG_SET_FREQ, &f, sizeof f, 0);
}
static int freq_stale_echo(uint32_t hz)     /* 1 = hz is an older frequency of ours, sent less than FQ_MS ago */
{
    uint32_t now = ms_now();
    if (fq_hz[fq_i] == hz) return 0;
    for (int i = 0; i < FQ_N; i++) if (i != fq_i && fq_hz[i] == hz && now - fq_t[i] < FQ_MS) return 1;
    return 0;
}
static void mode_cmd(int mode, int fil) { struct o705_set_mode m = { to_api[mode % MIF_NMODES], (uint8_t)fil, { 0, 0 } }; app_cmd(O705_MSG_SET_MODE, &m, sizeof m, 0); }
static uint8_t switching;                   /* band_go between its mode and frequency change: the band left keeps its memory */
static void note_band(void)
{
    int b = rad_band_of(rad_hz);
    rad_band = b;                           /* (20261218v30: on a TRV band the IF's band - the transmitter's band row; the register is the TRV band's) */
    if (switching) return;
    if (xvtr_act >= 0) { struct rad_vfo *v = xvtr_reg(xvtr_act); v->hz = rad_hz; v->mode = (uint8_t)rad_mode; v->fil = (uint8_t)rad_fil; return; }
    if (b >= 0) { struct rad_vfo *v = &rad_stack[b][rad_stack_pos[b]]; v->hz = rad_hz; v->mode = (uint8_t)rad_mode; v->fil = (uint8_t)rad_fil; }
}
void rad_civ_xv_commit(int profile, uint32_t hz)
{
    note_band();
    xvtr_act = profile;
    rad_disp_off = profile >= 0 ? xvtr_offset_hz(profile) : 0;
    rad_hz = hz;
    note_band();
    rad_ui_mark();
}
static void span_check(void);
int rad_set_freq(uint32_t hz)
{
    if (rad_tx_st == 2) return -1;                                  /* v12: no retune while transmitting (the RT-core refuses it too) */
    if (hz < MIF_F_MIN) hz = MIF_F_MIN;
    if (hz > MIF_F_MAX) hz = MIF_F_MAX;
    if (!o705_rx_ok(hz)) { rad_say("%u.%03u MHz: no receive 200-400 MHz", hz / 1000000u, hz / 1000u % 1000u); return -1; }   /* 20261219: the gap (o705api.h o705_rx_ok) */
    freq_cmd(hz);
    rad_hz = hz; note_band(); rad_msg[0] = 0;
    span_check();
    rad_ui_mark();
    return 0;
}
static void tune_by_st(int steps, uint32_t st);
void rad_tune_by(int steps) { tune_by_st(steps, (uint32_t)rad_step); }
int rad_mstep;                              /* v02: MULTI step, Hz (0 = Auto: 10 x the VFO step, at most 1 MHz) */
uint32_t rad_multi_step(void) { uint32_t s = rad_mstep > 0 ? (uint32_t)rad_mstep : (uint32_t)rad_step * 10u; return s > 1000000u ? 1000000u : s < 10u ? 10u : s; }
void rad_multi_tune(int d)                  /* v02: MULTI with its pop-up closed: a coarse step, snapped to its grid (the dial's path) */
{
    if (!d || !rad_on || rad_overlay) return;
    if (rad_rit || rad_dtx) { rad_shift_by(10 * d); return; }       /* 20261218: RIT / dTX on = MULTI sets the shift, 10 Hz a detent (stock) */
    tune_by_st(d, rad_multi_step());
}
static void other_freq(uint32_t hz)       /* 20261218: the unselected VFO (SET_FREQ vfo 1): the TX VFO in split */
{
    struct o705_set_freq f = { 1, { 0, 0, 0 }, hz };
    if (rad_tx_st == 2) return;
    app_cmd(O705_MSG_SET_FREQ, &f, sizeof f, 0); t_vfo_own = ms_now();
    rad_other.hz = hz; if (rad_split) rad_tx_hz = hz + (rad_dtx ? (uint32_t)rad_rit_hz : 0u);
    rad_ui_mark();
}
static void tune_by_st(int steps, uint32_t st)
{
    int other = rad_xfc && rad_split;       /* 20261218: XFC held in split = the dial tunes the transmit VFO (Basic manual 4-10 step 4) */
    uint32_t f = other ? rad_other.hz : rad_hz, base = f - f % st;
    int64_t nf;
    if (steps > 0) nf = (int64_t)base + (int64_t)steps * st;
    else nf = (int64_t)(f % st ? base : f) + (int64_t)(steps + (f % st ? 1 : 0)) * st;
    if (nf < (int64_t)MIF_F_MIN) nf = MIF_F_MIN;
    if (nf > (int64_t)MIF_F_MAX) nf = MIF_F_MAX;
    if (!o705_rx_ok((uint32_t)nf))                                  /* 20261219: across the 200-400 MHz gap to the other side, on the step's grid */
        nf = steps > 0 ? ((int64_t)O705_RX_GAP_HI_HZ + st - 1) / st * st : (int64_t)O705_RX_GAP_LO_HZ / st * st;
    if (other) { if ((uint32_t)nf != f) other_freq((uint32_t)nf); return; }
    if ((uint32_t)nf != rad_hz) rad_set_freq((uint32_t)nf);
}
static uint8_t fil_voice, fil_data = 1;     /* 20261218 USB-D: the filter of the mode before USB-D (0 = none kept) / USB-D's own (FIL1 = 3.0 kHz at first) */
static int set_mode(int mode, int fil)
{
    int asked = fil;                                                /* (v31: the caller's filter; 0 = the mode's usual one) */
    if (rad_tx_st == 2) return -1;                                  /* v12 */
    if (!fil && mode == MIF_USBD && rad_mode != MIF_USBD) { fil_voice = (uint8_t)rad_fil; fil = fil_data; }   /* (the MODE sheet / DIGI: the wide data filter) */
    else if (!fil && rad_mode == MIF_USBD && mode != MIF_USBD) { fil_data = (uint8_t)rad_fil; if (fil_voice) fil = fil_voice; fil_voice = 0; }
    if (mode == MIF_FM && rad_mode != MIF_FM && !asked) fil = 2;   /* v31 (owner 2026-12-18): FM entered = narrow FM (FIL2, 10 kHz, FM-N deviation);
                                                                     * wide FM (FIL1) only when chosen - it is for broadcast reception */
    if (mode != rad_mode || fil) rad_pbt_reset();
    rad_mode = mode; if (fil) rad_fil = fil;
    mode_cmd(rad_mode, rad_fil);
    note_band();
    return 0;
}
void rad_mode_set(int mode) { if (mode != rad_mode) set_mode(mode, 0); }      /* M3: the DIGI screen (20261218: USB-D for the decoders) */
void rad_mode_fil(int mode, int fil) { if (mode != rad_mode || fil != rad_fil) set_mode(mode, fil); }   /* 20261218: the PMR screen (FM FIL2) and its EXIT */
/* v23: the service console's `freq [<Hz> [mode]]` (overnight bench work without anyone at the front panel). It tunes exactly as the UI does:
 * set_mode (the mode words, the filter kept) and rad_set_freq (O705_MSG_SET_FREQ: the RT-core switches the band, its filters and the
 * settings path; the band stack in RAM; the display is marked for redraw). Any frequency the receiver covers (MIF_F_MIN..MIF_F_MAX) is
 * accepted - outside it is refused, not clamped. Nothing is written to the EEPROM here (EEP_WRITE_ENABLE=0 keeps the settings store
 * RAM-only anyway). No argument: the frequency and mode now. */
int rad_console_freq(const char *arg, char *o, int cap)
{
    uint32_t hz = 0; int nd = 0, md = -1;
    char f[16];
    while (*arg == ' ') arg++;
    if (!*arg) {
        rad_freq_text(rad_hz, f, sizeof f);
        return snprintf_(o, cap, "freq: %u Hz (%s) %s%s", rad_hz, f, rad_mname[rad_mode % MIF_NMODES], rad_on ? "" : " (radio off)");
    }
    while (*arg >= '0' && *arg <= '9' && nd < 10) { hz = hz * 10u + (uint32_t)(*arg++ - '0'); nd++; }
    if (!nd || (*arg && *arg != ' ')) return snprintf_(o, cap, "freq: usage: freq [<Hz> [lsb|usb|cw|cw-r|rtty|rtty-r|am|fm|wfm|dv|usb-d]]");
    while (*arg == ' ') arg++;
    if (*arg) {
        for (md = 0; md < MIF_NMODES; md++) {
            const char *a = arg, *b = rad_mname[md];
            while (*a && *b && (*a | 0x20) == (*b | 0x20)) { a++; b++; }
            if (!*b && (!*a || *a == ' ')) break;
        }
        if (md == MIF_NMODES) return snprintf_(o, cap, "freq: unknown mode '%s' (lsb usb cw cw-r rtty rtty-r am fm wfm dv usb-d)", arg);
    }
    if (!o705_rx_ok(hz)) return snprintf_(o, cap, "freq: %u Hz refused: the receiver covers %u..%u and %u..%u Hz", hz, MIF_F_MIN, O705_RX_GAP_LO_HZ, O705_RX_GAP_HI_HZ, MIF_F_MAX);
    if (!rad_on) return snprintf_(o, cap, "freq: refused: the radio is off (touch a key to start it)");
    if (rad_tx_st == 2) return snprintf_(o, cap, "freq: refused: transmitting");
    if (md >= 0 && set_mode(md, 0)) return snprintf_(o, cap, "freq: mode not set");
    if (rad_set_freq(hz)) return snprintf_(o, cap, "freq: not tuned");
    rad_freq_text(rad_hz, f, sizeof f);
    return snprintf_(o, cap, "freq: %u Hz (%s) %s%s", rad_hz, f, rad_mname[rad_mode % MIF_NMODES], rad_band >= 0 ? "" : " (outside the band table)");
}
/* v24: the service console's `span [<0..8>]` and `ref [<-30..30>]`: the scope as the SPAN key / MENU > Scope sets it (wide-span checks with
 * the transmit monitor need no front panel). Span numbers as the API: 0 48 kHz, 1 24, 2 12, 3 6, 4 100 kHz, 5 250, 6 500, 7 1 MHz, 8 2 MHz */
int rad_console_span(const char *arg, char *o, int cap)
{
    int v = 0, nd = 0, neg = 0;
    while (*arg == ' ') arg++;
    if (!*arg) {
        int n = snprintf_(o, cap, "span: %d = %s, REF %s%d dB, scope %s; spans:", rad_span, rad_span_text(rad_span), rad_scope_ref > 0 ? "+" : "", rad_scope_ref, rad_scope ? "on" : "off");
        for (int k = 0; k < RAD_NSPAN && n < cap; k++) n += snprintf_(o + n, cap - n, " %d=%s%s", k, rad_span_text(k), rad_span_ok(k) ? "" : "(not here)");
        return n;
    }
    while (*arg >= '0' && *arg <= '9' && nd < 3) { v = v * 10 + (*arg++ - '0'); nd++; }
    if (!nd || *arg || v >= RAD_NSPAN) return snprintf_(o, cap, "span: usage: span [0..%d] (0 48 kHz .. 3 6 kHz, 4 100 kHz .. 8 2 MHz)", RAD_NSPAN - 1);
    (void)neg;
    if (!rad_span_ok(v)) return snprintf_(o, cap, "span: %s refused at %u Hz (above 25 MHz: up to 250 kHz)", rad_span_text(v), rad_hz);
    rad_span = v;
    if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1);
    rad_ui_mark();
    return snprintf_(o, cap, "span: %d = %s%s", rad_span, rad_span_text(rad_span), rad_scope ? "" : " (scope off: used when it starts)");
}
int rad_console_ref(const char *arg, char *o, int cap)
{
    int v = 0, nd = 0, neg = 0;
    while (*arg == ' ') arg++;
    if (!*arg) return snprintf_(o, cap, "ref: %s%d dB (REF offset of the scope, -30..+30)", rad_scope_ref > 0 ? "+" : "", rad_scope_ref);
    if (*arg == '-' || *arg == '+') neg = *arg++ == '-';
    while (*arg >= '0' && *arg <= '9' && nd < 3) { v = v * 10 + (*arg++ - '0'); nd++; }
    if (!nd || *arg || v > 30) return snprintf_(o, cap, "ref: usage: ref [-30..30] (dB)");
    rad_scope_ref = neg ? -v : v;
    rad_ui_mark();
    return snprintf_(o, cap, "ref: %s%d dB", rad_scope_ref > 0 ? "+" : "", rad_scope_ref);
}
void rad_mode_next(void)
{
    int i = 0;
    rad_pbt_reset();
    while (i < 5 && cycle[i] != rad_mode) i++;
    set_mode(cycle[i < 5 ? (i + 1) % 5 : 0], 0);
}
void rad_fil_next(void) { if (rad_tx_st == 2) return; rad_pbt_reset(); rad_fil = rad_fil % 3 + 1; mode_cmd(rad_mode, rad_fil); note_band(); }
void rad_step_next(void) { rad_step = rad_step >= 10000 ? 10 : rad_step * 10; }
void rad_goto_vfo(const struct rad_vfo *v)
{
    struct rad_vfo r = *v;                  /* (a copy: set_mode / rad_set_freq write the register v may be) */
    switching = 1;
    if (r.mode != rad_mode || r.fil != rad_fil) set_mode(r.mode, r.fil);
    switching = 0;
    rad_set_freq(r.hz);
}
static void goto_reg(int b) { rad_goto_vfo(&rad_stack[b][rad_stack_pos[b]]); }
/* 20261218v30: b = a BAND sheet index - the radio's bands 0..RAD_NBAND-1, then the transverter bands (xvtr.c); a normal band leaves
 * an active TRV band (its register kept), a TRV band is activated (the band left keeps its register) */
void rad_band_pick(int b)
{
    int cur = xvtr_band_cur();
    if (b < 0 || b >= XVTR_NSHEET || !rad_on) return;
    if (b >= XVTR_BAND0) {
        if (!xvtr_ok(b - XVTR_BAND0)) return;
        note_band();
        xvtr_activate(b - XVTR_BAND0);
        return;
    }
    if (cur >= 0) note_band();
    if (xvtr_act >= 0) xvtr_activate(-1);
    else if (b == cur) rad_stack_pos[b] = (rad_stack_pos[b] + 1) % RAD_NSTACK;
    goto_reg(b);
    log_printf("radio: band %s register %d/%d", rad_bands[b].name, rad_stack_pos[b] + 1, RAD_NSTACK);   /* 20261222v94 (owner): log only, nothing on the screen */
}
void rad_band_go(int dir)
{
    int cur = xvtr_band_cur(), b;
    if (cur >= 0) { note_band(); b = xvtr_sheet_next(cur, dir); }
    else if (dir > 0) { b = 0; while (b < RAD_NBAND && rad_bands[b].lo <= rad_hz) b++; if (b == RAD_NBAND) b = 0; }
    else { b = RAD_NBAND - 1; while (b >= 0 && rad_bands[b].hi >= rad_hz) b--; if (b < 0) b = RAD_NBAND - 1; }
    if (b >= XVTR_BAND0) { xvtr_activate(b - XVTR_BAND0); return; }
    if (xvtr_act >= 0) xvtr_activate(-1);
    goto_reg(b);
}
void rad_set_af(int af)
{
    if (af < 0) af = 0;
    if (af > rad_aflimit) af = rad_aflimit;
    rad_af = af;
    u8cmd(O705_MSG_SET_AF, af);             /* (muted: the RT-core keeps it for the unmute) */
}
void rad_set_mute(int on)
{
    if (!on) u8cmd(O705_MSG_SET_AF, rad_af);
    u8cmd(O705_MSG_SET_MUTE, on != 0);      /* MUTE = AF 0 and the AF gate closed; the S-meter goes on */
    rad_muted = on != 0;
}
void rad_mute_toggle(void)                  /* 20261226 (owner: MIC key B gave no message, AF held did): one MUTE on / off for every key */
{
    if (rad_on) rad_set_mute(!rad_muted);
    rad_say(rad_muted ? "MUTE" : "MUTE off"); rad_ui_mark();
}
void rad_pre_toggle(void)
{
    if (!pre_on && rad_hz < O705_PRE_MIN_HZ) { rad_say("P.AMP off below %u kHz", O705_PRE_MIN_HZ / 1000u); return; }   /* 20261220: the lockout (o705api.h) */
    pre_on = !pre_on; u8cmd(O705_MSG_SET_PREAMP, pre_on);
}
void rad_att_toggle(void)
{
    if (rad_hz >= 74800000u && !att_on) { rad_say("ATT: none on the V/UHF path"); return; }
    att_on = !att_on; u8cmd(O705_MSG_SET_ATT, att_on);
}
/* ------------------------------------------------------------------ v12 (M2 step 2): transmit, only through the RT-core's API.
 * The TX key (status bar, tap) keys the receiver's mode, held = TUNE (the carrier); the mic PTT (EV_KEY MICPTT) keys while it is
 * held; CW semi break-in (MENU > CW keyer > Break-in > 0) keeps the RT-core ARMED in CW so that the paddle keys it. Every
 * transmission is a lease: PTT(on, 500 ms) renewed by TX_HEARTBEAT every 150 ms from this loop - if the application stops, the
 * RT-core's timer interrupt drops the transmitter. TX enable (RT-core key txenable) is RAM only and off at every power-on. */
int rad_tx_en, rad_tx_st, rad_tx_reason, rad_tx_pct = 10, rad_tx_tune, rad_tx_src, rad_bkin, rad_tx_tmo = 180;
int rad_tx_flags;                           /* v19: EV_TX_STATE flags (O705_TXF_OUTBAND / O705_TXF_NOLPF): the out-of-band warning, never a block */
int rad_tx_air;                             /* 20261218v29: txair (menu.c loads / sends it): the aviation band unlocked */
int rad_tx_reg = 1;                         /* 20261222v93: region (menu.c loads / sends it): the band plan of the warning, 1 = IARU R1, 2, 3, 4 = Japan (2026-12-22); the RT-core's value (its default: R1, Japan under a J-keyed bootloader) replaces it at the menu's load */
int rad_tx_class(uint32_t hz) { return o705_tx_freq_class_r(hz, rad_tx_air, rad_tx_reg); }   /* 20261218v29: 0 amateur band, 1 outside (warning), 2 TX not possible */
int rad_freq_tx_class(void)                 /* 20261219: the radio's own TX frequency (split / dTX included); a TRV band: its profile's power limit */
{
    if (rad_tx_hz >= 446000000u && rad_tx_hz <= 446200000u && !rad_txpmr) return O705_TXC_NONE;   /* 20261219: PMR446 blocked (txpmr=0, rtcore/tx.c pmr_gate) */
    if (xvtr_act >= 0) return xvtr_tx_refusal() ? O705_TXC_NONE : O705_TXC_HAM;
    return rad_tx_class(rad_tx_hz);
}
const char *rad_tx_warn_text(void)          /* v19: the warning while transmitting outside the standard bands ("" = none) */
{
    if (rad_tx_st == 2 && (rad_tx_flags & O705_TXF_PMR)) return "PMR446 0.5 W: not legal in the EU";   /* 20261218 (txpmr=1) */
    if (rad_tx_st != 2 || !(rad_tx_flags & O705_TXF_OUTBAND)) return "";
    {   /* English only (owner 2026-12-22); 20261222v93: names the band plan */
        static const char *const w[O705_REGION_MAX][2] = { { "TX outside the IARU R1 amateur bands", "TX outside IARU R1 bands - no LPF" },      /* (rad_msg holds 40 characters) */
                                             { "TX outside the IARU R2 amateur bands", "TX outside IARU R2 bands - no LPF" },
                                             { "TX outside the IARU R3 amateur bands", "TX outside IARU R3 bands - no LPF" },
                                             { "TX outside the Japan amateur bands", "TX outside Japan bands - no LPF" } };    /* (2026-12-22: region 4) */
        return w[rad_tx_reg >= 2 && rad_tx_reg <= O705_REGION_MAX ? rad_tx_reg - 1 : 0][(rad_tx_flags & O705_TXF_NOLPF) != 0];
    }
}
static struct { uint32_t arm_seq, ptt_seq, t_hb, t_arm, t_stop; int arm_mode, arm_band, arm_pct, arm_bkin, armed_ok, arm_refused, ptt_req, meter_was, stop_pend; } TX = { .arm_mode = -1, .meter_was = -1 };   /* (v04: t_stop / stop_pend: a stop is repeated until the RT-core reports it) */
#define TX_HB_MS   500u
#define TX_HB_EVERY 150u
const char *rad_tx_reason_text(int r)
{
    static const char *const t[] = { "-", "not enabled (MENU > Receiver > TX enable)", "blocked here: aviation band 108-137 MHz (MENU > Receiver > Airband TX), no TX filter (37-50, 200-390 MHz) or the transverter power limit 0", "PLL unlocked", "PA supply low",
                                     "PA temperature", "SWR too high", "PA current", "time-out", "sub-CPU", "lease lost (no heartbeat)", "fault",
                                     "IF-DSP (no TX / TXERR)", "not ready (receiver / mode)", "aborted" };
    if (r == O705_TXR_BAND && rad_tx_hz >= 446000000u && rad_tx_hz <= 446200000u) return "PMR446 (MENU > Receiver)";   /* 20261218: the RT-core's PMR block */
    return r >= 0 && r < (int)(sizeof t / sizeof t[0]) ? t[r] : "?";
}
static int tx_mode_ok(int m) { return m == MIF_LSB || MIF_SSB_USB(m) || m == MIF_CW || m == MIF_CWR || m == MIF_AM || m == MIF_FM; }
static int is_cw(void) { return rad_mode == MIF_CW || rad_mode == MIF_CWR; }
static const char *tx_why(int tune)         /* why the application does not even ask (0 = it asks; the RT-core checks again) */
{
    if (!rad_tx_en) return rad_tx_reason_text(O705_TXR_BAN);
    if (!rad_on) return "the receiver is not running";
    if (!tune && !tx_mode_ok(rad_mode)) return "no transmit in this mode";
    return 0;
}
static void tx_arm(int mode)                /* mode = an O705_MODE_* or O705_TXMODE_TUNE */
{
    int b = rad_band_of(rad_hz);
    struct o705_tx_arm a;
    /* v19: TX at any frequency (owner 2026-12-14): outside the standard bands the "band" sent is the frequency itself; the RT-core warns, never refuses */
    memset(&a, 0, sizeof a);
    a.band_lo_hz = b >= 0 ? rad_bands[b].lo : rad_hz; a.band_hi_hz = b >= 0 ? rad_bands[b].hi : rad_hz; a.power_max_pct = (uint8_t)xvtr_tx_pct(rad_tx_pct); a.mode = (uint8_t)mode;   /* (20261218v30: capped on a TRV band) */
    a.rsv[0] = (uint8_t)((mode == O705_MODE_CW || mode == O705_MODE_CWR) ? rad_bkin : 0);
    TX.arm_mode = mode; TX.arm_band = b; TX.arm_pct = xvtr_tx_pct(rad_tx_pct); TX.arm_bkin = a.rsv[0]; TX.armed_ok = 0; TX.arm_refused = 0; TX.t_arm = ms_now();
    app_cmd(O705_MSG_TX_ARM, &a, sizeof a, &TX.arm_seq);
}
static void tx_ptt(int on, int src)
{
    struct o705_ptt q = { (uint8_t)(on != 0), (uint8_t)src, (uint16_t)(on ? TX_HB_MS : 0) };
    app_cmd(O705_MSG_PTT, &q, sizeof q, on ? &TX.ptt_seq : 0);
    TX.ptt_req = on; TX.t_hb = ms_now();
}
void ts_tx_guard(void);                     /* timesync.c (20261218): a running long-wave sync gives the VFO back before the transmitter is armed */
static void tx_start(int tune, int src)
{
    const char *w;
    ts_tx_guard();
    w = tx_why(tune);
    if (w) { rad_say("TX disabled: %s", w); return; }
    xvtr_cap_sync();                                                /* 20261219: the RT-core's txcapx follows the profile (queued before the ARM) */
    if ((w = xvtr_tx_refusal())) { rad_say("%s", w); return; }   /* 20261218v30: the active TRV band's power limit */
    tx_arm(tune ? (int)O705_TXMODE_TUNE : (int)to_api[rad_mode]);
    tx_ptt(1, src);
    rad_tx_tune = tune; rad_tx_src = src == O705_PTT_SRC_MIC ? 2 : src == O705_PTT_SRC_BT ? 3 : src == O705_PTT_SRC_SEND ? 4 : 1;   /* (20261216v05: 3 = the Bluetooth headset; 20261218v29: 4 = the SEND jack) */
}
static int tx_keyed(void) { return rad_tx_st == 2 || TX.ptt_req; }
/* 20261218 (aprs.c): a transmission whose modulation is the application's transmit stream (opened before): armed in the receiver's mode,
 * PTT with the lease as the TX key; the RT-core un-keys by itself at the end of the samples. 0 = asked */
int rad_tx_keyed(void) { return tx_keyed(); }
int rad_tx_data(void)
{
    const char *w = tx_why(0);
    if (w || tx_keyed()) return -1;
    tx_start(0, O705_PTT_SRC_SCREEN);
    rad_tx_src = 4;                         /* (4 = data: APRS / D-PRS) */
    return TX.ptt_req ? 0 : -1;
}
/* v04 (owner, radio v03: a TUNE started by an accidental touch could not be stopped - the radio had to be switched off): a stop is PTT off
 * AND TX_ABORT (the RT-core un-keys on either, whatever keyed it), and it is REPEATED from tx_poll every 200 ms while the RT-core still
 * reports ON (as TX_ABORT: a lost command can no longer leave the carrier on); the lease heartbeat goes only while the application WANTS the
 * transmission (TX.ptt_req) - before, it ran while the state was ON, so a stop that did not arrive kept the lease alive for ever. */
int rad_tx_stops;                           /* v04: stops asked (tests) */
static void tx_stop(void)
{
    tx_ptt(0, 0);                           /* (PTT off: back to ARMED; TX_ABORT only if it is still on 200 ms later, tx_poll) */
    log_printf("radio: TX stop (state %d, src %d, ptt %d)", rad_tx_st, rad_tx_src, TX.ptt_req);
    rad_tx_src = 0; TX.stop_pend = 1; TX.t_stop = ms_now(); rad_tx_stops++;
}
int rad_tx_stop_any(void)                   /* v04: any stop action (a key, the POWER key, a touch, the mic PTT): 1 = it stopped a transmission */
{
    if (!tx_keyed()) return 0;
    tx_stop(); rad_say("TX stopped"); return 1;
}
void rad_tx_pressed(void)
{
    rad_tx_presses++;
    if (tx_keyed()) tx_stop(); else tx_start(0, O705_PTT_SRC_SCREEN);
}
void rad_tune_pressed(void)
{
    rad_tx_presses++;
    if (tx_keyed()) tx_stop(); else tx_start(1, O705_PTT_SRC_SCREEN);
}
void rad_mic_ptt(int down)                  /* v04: a mic PTT edge stops a transmission keyed by anything else (TUNE, the screen, CALL) */
{
    log_printf("radio: mic PTT %s (state %d, src %d, ptt %d)", down ? "pressed" : "released", rad_tx_st, rad_tx_src, TX.ptt_req);
    if (down) { if (!tx_keyed()) tx_start(0, O705_PTT_SRC_MIC); else if (rad_tx_src != 2) tx_stop(); }
    else if (tx_keyed()) tx_stop();
}
void rad_hs_ptt(int down)                   /* 20261216v05: the headset PTT as the mic PTT: a press keys (or stops a transmission keyed by something else);
                                             * its release stops only a transmission it keyed itself. The RT-core refuses PTT(source BT) unless
                                             * the headset asks, and un-keys by itself when it stops asking or the headset goes. */
{
    log_printf("radio: Bluetooth headset PTT %s (state %d, src %d, ptt %d)", down ? "ON" : "off", rad_tx_st, rad_tx_src, TX.ptt_req);
    if (down) { if (!tx_keyed()) tx_start(0, O705_PTT_SRC_BT); else if (rad_tx_src != 3) tx_stop(); }
    else if (tx_keyed() && rad_tx_src == 3) tx_stop();
}
void rad_send_ptt(int down)                 /* 20261218v29: the SEND jack input as the mic PTT: closed keys (or stops a transmission keyed by something else);
                                             * open stops only a transmission it keyed itself. The RT-core refuses PTT(source SEND) unless the jack is
                                             * closed and un-keys by itself when it opens */
{
    log_printf("radio: SEND jack %s (state %d, src %d, ptt %d)", down ? "closed" : "open", rad_tx_st, rad_tx_src, TX.ptt_req);
    if (down) { if (!tx_keyed()) tx_start(0, O705_PTT_SRC_SEND); else if (rad_tx_src != 4) tx_stop(); }
    else if (tx_keyed() && rad_tx_src == 4) tx_stop();
}
static void setting_put(const char *fmt, int v)
{
    char kv[O705_SETTING_MAX];
    memset(kv, 0, sizeof kv); snprintf_(kv, (int)sizeof kv, fmt, v);
    app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0);
}
void rad_tx_enable(int on)
{
    setting_put("txenable=%d", on != 0);
    rad_tx_en = on != 0;                    /* (EV_TX_STATE.ban confirms it) */
    rad_say(on ? "TX enabled (until power-off)" : "TX disabled");
}
int rad_sq_open = 1, rad_tsql, rad_tone_ok, rad_txpmr;
uint32_t rad_meter_n;
void rad_txpmr_set(int on)                  /* 20261218: MENU > Receiver > PMR446 TX - the RT-core's txpmr (RAM; stored here as pmrtx) */
{
    rad_txpmr = on != 0; setting_put("txpmr=%d", rad_txpmr);
    if (rad_txpmr) rad_say("PMR446 TX ON: 0.5 W - not legal in EU");
}
void rad_tx_timeout(int s) { rad_tx_tmo = s; setting_put("txtimeout=%d", s); }
int rad_mic_gain = 25;                      /* v19: 25 % (word 58 byte 0 = 0x40); 50 % until v18 (the RT-core's MICGAIN_DEF too) */
void rad_tx_micgain(int pct) { rad_mic_gain = pct < 0 ? 0 : pct > 100 ? 100 : pct; setting_put("txmicgain=%d", rad_mic_gain); }
/* 20261219v15: MIC gain per mode and source. The RT-core owns the six slots (stored micssb .. micbtfm, rtcore/tx.c) and says which
 * one is current (the receiver's mode, the headset connected or not) with txmicslot - asked at start, then sent by itself on every
 * change (mode, headset, a value set by the MENU, the chip, CI-V 14 0B or the console). The MENU / QUICK / pop-up row is named after
 * it ("Mic SSB", "Mic BT FM") and txmicgain sets that slot. */
char rad_mic_label[16] = "Mic SSB";
int rad_mic_slot(const char *v)
{
    int bt = v[0] == 'b' && v[1] == 't' && v[2] == ',', x = 0, n = 0;
    const char *p = v + (bt ? 3 : 4), *m;
    if (!bt && !(v[0] == 'm' && v[1] == 'i' && v[2] == 'c' && v[3] == ',')) return 0;
    m = p[0] == 's' && p[1] == 's' && p[2] == 'b' && p[3] == ',' ? "SSB" : p[0] == 'a' && p[1] == 'm' && p[2] == ',' ? "AM" : p[0] == 'f' && p[1] == 'm' && p[2] == ',' ? "FM" : 0;
    if (!m) return 0;
    p += m[0] == 'S' ? 4 : 3;
    for (; *p >= '0' && *p <= '9' && n < 3; p++, n++) x = x * 10 + (*p - '0');
    if (!n || *p || x > 100) return 0;
    char lab[16];
    snprintf_(lab, (int)sizeof lab, "Mic %s%s", bt ? "BT " : "", m);
    if (x != rad_mic_gain || !streq(lab, rad_mic_label)) { rad_mic_gain = x; snprintf_(rad_mic_label, (int)sizeof rad_mic_label, "%s", lab); rad_ui_mark(); }
    return 1;
}
int rad_tx_bw = 2400;                       /* v20: SSB TX audio upper edge (owner decision 2026-12-14: 2.1 - 2.4 kHz), MENU > TX bandwidth, stored as "ssbbw" */
void rad_tx_ssbbw(int hz) { rad_tx_bw = hz == 2100 ? 2100 : 2400; setting_put("txbw=%d", rad_tx_bw); }
/* 20261225 (issue 12): MENU > Receiver > CESSB / CESSB level (IF-DSP 27E 7E 0E: Controlled Envelope SSB, voice USB / LSB only), stored as "cessb" /
 * "cessblvl"; the RT-core's RAM settings txcessb / txcessbl. On by default since 20261227 (radio measurements: +2.5 dB mean power at 6 dB, no added splatter), can be switched off; level 1..12 dB, default 6 */
int rad_cessb = 1, rad_cessb_lvl = 6;   /* (20261227: on by default) */
/* 20261228 (GitHub issue 16): MENU > Meters > Po bench correction, stored as "pocorr"; the RT-core's RAM setting txpocorr. Off by default: the
 * correction table was measured on one radio (the owner's) and over-reads on others (KC3PZD: 2 m 7.2 W shown, 3.24 W measured) */
int rad_pocorr;
void rad_tx_pocorr(int on) { rad_pocorr = on != 0; setting_put("txpocorr=%d", rad_pocorr); }
void rad_tx_cessb(int on, int lvl)
{
    rad_cessb = on != 0; rad_cessb_lvl = lvl < 1 ? 1 : lvl > 12 ? 12 : lvl;
    setting_put("txcessbl=%d", rad_cessb_lvl); setting_put("txcessb=%d", rad_cessb);
}
/* v21: MENU > Equalizer (IF-DSP 23W): TX EQ (7E 08), RX EQ (7E 09), mic noise gate (7E 07). Stored as eqtx / eqtxl / eqtxm / eqtxh,
 * eqrx / eqrxl / eqrxm / eqrxh, micgate (application keys); the RT-core's RAM settings are txeq / rxeq "on,L,M,H" and txgate */
int rad_eq_on[2], rad_eq[2][3], rad_gate = 1;
void rad_eq_send(int rx)
{
    char kv[O705_SETTING_MAX]; int k = rx ? 1 : 0;
    for (int b = 0; b < 3; b++) rad_eq[k][b] = rad_eq[k][b] < -10 ? -10 : rad_eq[k][b] > 10 ? 10 : rad_eq[k][b];
    memset(kv, 0, sizeof kv);
    snprintf_(kv, (int)sizeof kv, "%s=%d,%d,%d,%d", rx ? "rxeq" : "txeq", rad_eq_on[k] != 0, rad_eq[k][0], rad_eq[k][1], rad_eq[k][2]);
    app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0);
}
void rad_tx_gate(int on) { rad_gate = on != 0; setting_put("txgate=%d", rad_gate); }
void rad_tx_power_changed(void) { if (rad_tx_st == 2 && TX.arm_mode >= 0) tx_arm(TX.arm_mode); }
void rad_tx_state_text(char *o, int cap)
{
    if (!rad_tx_en) { snprintf_(o, cap, "DISABLED (TX enable off)"); return; }
    if (rad_tx_st == 2) { const char *w = rad_tx_warn_text(); snprintf_(o, cap, "ON (%s)%s%s", rad_tx_tune ? "TUNE" : rad_tx_src == 2 ? "mic PTT" : rad_tx_src == 3 ? "BT headset PTT" : rad_tx_src == 4 ? "SEND jack" : rad_tx_src == 1 ? "TX key" : "CW break-in", w[0] ? " - " : "", w); return; }
    if (rad_tx_reason) { snprintf_(o, cap, "%s - %s", rad_tx_st ? "armed" : "off", rad_tx_reason_text(rad_tx_reason)); return; }
    snprintf_(o, cap, "%s", rad_tx_st == 1 ? "armed" : "ready");
}
static void tx_meters_end(void)
{
    rad_mval[MT_PO] = rad_mval[MT_SWR] = rad_mval[MT_ALC] = rad_mval[MT_ID] = 0;
    rad_view_meter_reset();                 /* 20261216v05: back to the S-meter at once (rad_meter_shown(); rad_meter_sel never changed) */
}
void radio_tx_event(const struct o705_tx_state *s)
{
    int prev = rad_tx_st, prev_flags = rad_tx_flags;
    rad_tx_st = s->state; rad_tx_reason = s->reason; rad_tx_en = !s->ban; rad_tx_flags = s->flags & ~O705_TXF_NOBIAS;   /* (20261228: the frequency warnings only) */
    if (s->state == 2 && prev != 2 && rad_split) {                /* v31: every key-up in SPLIT says where it transmits (the TX VFO's frequency and mode) */
        char f[16];
        rad_freq_text(rad_tx_hz, f, sizeof f);
        rad_say("SPLIT: TX %s %s", f, rad_mname[rad_other.mode % MIF_NMODES]);
    }
    if (s->state == 2 && prev != 2) {                              /* the TX meters on the meter widget while ON */
        rad_view_meter_reset();             /* 20261216v05: the TX meter shown (rad_meter_shown(): Po for the S choice) */
        if (!TX.ptt_req) { rad_tx_src = 0; rad_tx_tune = 0; }    /* (keyed by the paddle: CW break-in) */
        if (s->flags & O705_TXF_OUTBAND) rad_say("%s", rad_tx_warn_text());       /* v19: warned, transmitting anyway */
        else if (s->flags & O705_TXF_NOLPF) rad_say("TX <1.8 MHz: no LPF, 2nd harm. about -9 dBc");
        else if ((s->flags & O705_TXF_NOBIAS) && (!rad_msg[0] || ms_now() - rad_msg_t > 5000u)) rad_say("TX: no PA bias in the calibration - no RF output");   /* 20261228 (issue 16): only when no other message is shown */
        if (s->flags & O705_TXF_NOBIAS) log_printf("radio: TX ON - no PA bias (no RF output)");
        log_printf("radio: TX ON%s%s", s->flags & O705_TXF_OUTBAND ? " - " : "", rad_tx_warn_text());
    }
    if (s->state != 2 && prev == 2) {
        tx_meters_end(); TX.ptt_req = 0; rad_tx_src = 0;
        if (s->reason && s->reason != O705_TXR_ABORT) rad_say("TX off: %s", rad_tx_reason_text(s->reason));
        log_printf("radio: TX off (state %d reason %d)", s->state, s->reason);
    }
    if (s->state == 0 && prev != 2 && TX.ptt_req) {                /* 20261218v29: a key-up that failed after its TX delay (the PTT itself was OK) */
        TX.ptt_req = 0; rad_tx_src = 0;
        if (s->reason && s->reason != O705_TXR_ABORT) rad_say("TX disabled: %s", rad_tx_reason_text(s->reason));
    }
    if (s->state == 0) { TX.armed_ok = 0; if (!s->reason || s->reason == O705_TXR_BAN) TX.arm_mode = -1; }
    if (s->state == 2 && (s->flags & O705_TXF_PAPROT) && (prev != 2 || !(prev_flags & O705_TXF_PAPROT)))   /* 20261221: the RT-core's PA protection */
        rad_say("TX power limited: PA protection");
    rad_ui_mark();
}
static int tx_ack(uint32_t seq, int status, int detail)    /* 1 = the ACK of a TX_ARM / PTT of ours */
{
    static const char *const st_n[] = { "OK", "EINVAL", "EUNKNOWN", "EVERSION", "ERANGE", "ESTATE", "EBUSY", "ENOLEASE", "EDENIED", "EIO", "ETIMEOUT", "ENOSPC", "ENOTIMPL" };
    if (seq == TX.arm_seq && TX.arm_seq) {
        TX.arm_seq = 0;
        if (status == O705_OK) { TX.armed_ok = 1; return 1; }
        TX.arm_refused = 1;
        rad_say("TX disabled: %s", status == O705_EDENIED ? rad_tx_reason_text(detail) : status == O705_ERANGE ? "no transmit in this mode" : status < 13 ? st_n[status] : "?");
        return 1;
    }
    if (seq == TX.ptt_seq && TX.ptt_seq) {
        TX.ptt_seq = 0;
        if (status == O705_OK) return 1;
        TX.ptt_req = 0; rad_tx_src = 0;
        if (!(TX.arm_refused && detail == O705_TXR_STATE)) rad_say("TX disabled: %s", status == O705_EDENIED ? rad_tx_reason_text(detail) : status < 13 ? st_n[status] : "?");
        return 1;
    }
    return 0;
}
static void tx_poll(uint32_t t)
{
    int bk = rad_tx_en && rad_bkin && is_cw() && rad_on && !xvtr_tx_refusal();     /* (v19: at any frequency; 20261218v30: not on a TRV band whose limit inhibits TX) */
    if ((TX.ptt_req || (rad_tx_st == 2 && !TX.stop_pend && !rad_tx_src) || (bk && rad_tx_st == 1)) && t - TX.t_hb >= TX_HB_EVERY) { TX.t_hb = t; app_cmd(O705_MSG_TX_HEARTBEAT, 0, 0, 0); }   /* (v04: not after a stop; CW break-in keyed by the paddle: src 0) */
    if (TX.stop_pend) {                     /* v04: the stop again every 200 ms until the RT-core reports the transmission off */
        if (rad_tx_st != 2 && !TX.ptt_req) TX.stop_pend = 0;
        else if (t - TX.t_stop >= 200u) { TX.t_stop = t; app_cmd(O705_MSG_TX_ABORT, 0, 0, 0); log_printf("radio: TX still on after a stop: TX_ABORT again"); }
    }
    if (bk && rad_tx_st != 2 && !TX.ptt_req && !TX.arm_seq) {    /* CW semi break-in: ARMED in the receiver's CW mode with the delay */
        int mode = to_api[rad_mode], b = rad_band_of(rad_hz);
        int same = TX.arm_mode == mode && TX.arm_band == b && TX.arm_pct == xvtr_tx_pct(rad_tx_pct) && TX.arm_bkin == rad_bkin;
        if ((!same || (rad_tx_st == 0 && !TX.arm_refused)) && t - TX.t_arm >= 500u) tx_arm(mode);
    }
}
void rad_agc_next(void)
{
    rad_agc = rad_agc == MIF_AGC_FAST ? MIF_AGC_MID : rad_agc == MIF_AGC_MID ? MIF_AGC_SLOW : rad_agc == MIF_AGC_SLOW ? MIF_AGC_OFF : MIF_AGC_FAST;
    u8cmd(O705_MSG_SET_AGC, rad_agc);       /* (MIF_AGC_* = enum o705_agc) */
}
void rad_agc_set_off(void) { rad_agc = MIF_AGC_OFF; u8cmd(O705_MSG_SET_AGC, rad_agc); }
void rad_set_rf(int rf) { rad_rf = rf < 0 ? 0 : rf > 255 ? 255 : rf; u8cmd(O705_MSG_SET_RF, rad_rf); }
void rad_set_sql(int sql) { rad_sql = sql < 0 ? 0 : sql > 255 ? 255 : sql; u8cmd(O705_MSG_SET_SQL, rad_sql); }
void rad_knob(int counts)                   /* DIAL-B: AF 1 per count; RF / SQL 4 per count */
{
    if (rad_kfn == RAD_KF_RF) rad_set_rf(rad_rf + 4 * counts);
    else if (rad_kfn == RAD_KF_SQL) rad_set_sql(rad_sql + 4 * counts);
    else rad_set_af(rad_af + counts);
}
void rad_nb_toggle(void) { rad_nb = !rad_nb; u8cmd(O705_MSG_SET_NB, rad_nb ? 5 : 0); }
void rad_nr_toggle(void) { rad_nr = !rad_nr; u8cmd(O705_MSG_SET_NR, rad_nr ? 8 : 0); }
static int pb_base(int *lo, int *hi)
{
    static const int16_t ssb[3][2] = { { 0, 3000 }, { 300, 2700 }, { 600, 2400 } }, am[3][2] = { { -4500, 4500 }, { -3000, 3000 }, { -1500, 1500 } };
    int f = (rad_fil >= 1 && rad_fil <= 3 ? rad_fil : 2) - 1;
    if (MIF_SSB_USB(rad_mode) || rad_mode == MIF_LSB) { *lo = ssb[f][0]; *hi = ssb[f][1]; return 1; }
    if (rad_mode == MIF_AM) { *lo = am[f][0]; *hi = am[f][1]; return 1; }
    return 0;
}
int rad_pbt(int width, int shift)
{
    struct o705_set_pbt p;
    int lo, hi;
    if (!rad_on || !pb_base(&lo, &hi)) { rad_say("WIDTH / SHIFT: SSB and AM only (CW / FM later)"); return -1; }
    if (width && width < 100) width = 100;
    if (width > 8000) width = 8000;
    if (shift < -2000) shift = -2000;
    if (shift > 2000) shift = 2000;
    p.width_hz = (uint16_t)width; p.shift_hz = (int16_t)shift;
    app_cmd(O705_MSG_SET_PBT, &p, sizeof p, 0);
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
void rad_pbt_reset(void)
{
    if (rad_width || rad_shift) { struct o705_set_pbt p = { 0, 0 }; app_cmd(O705_MSG_SET_PBT, &p, sizeof p, 0); }
    rad_width = rad_shift = 0;
}
/* ------------------------------------------------------------------ 20261218 (API 0.9): the VFO pair, split, RIT / dTX, XFC. The RT-core
 * keeps them (rtcore/vfo.c: CI-V and the transmitter use the same); every action is a VFO_OP / SET_FREQ vfo 1, the variables are set at
 * once (the screen follows the key) and corrected by EV_STATE.vfo and SETTINGS_GET "vfo". Stock IC-705 (Basic manual 2-1, 2-7, 4-2,
 * 4-10, 4-11): RIT key = RIT on / off, held 1 s = dTX on / off; MULTI turned while RIT / dTX is on = the shift (10 Hz a detent), MULTI
 * held = the shift cleared; XFC held = listen on the transmit frequency (split: the dial then tunes the transmit VFO; simplex: the
 * squelch open too); SPLIT and quick split (B = A + the SPLIT offset, split on) in QUICK and MENU > Receiver. */
static void vfo_op(int op, int v, int32_t val) { struct o705_vfo_op o; memset(&o, 0, sizeof o); o.op = (uint8_t)op; o.v = (uint8_t)v; o.val = val; app_cmd(O705_MSG_VFO_OP, &o, sizeof o, 0); t_vfo_own = ms_now(); }
static void vfo_ask(void) { struct o705_setting q; memset(&q, 0, sizeof q); q.kv[0] = 'v'; q.kv[1] = 'f'; q.kv[2] = 'o'; app_cmd(O705_MSG_SETTINGS_GET, &q, sizeof q, 0); }
static void tx_hz_guess(void) { rad_tx_hz = (rad_split ? rad_other.hz : rad_hz) + (rad_dtx ? (uint32_t)rad_rit_hz : 0u); }
static int vfo_busy(void) { if (rad_tx_st == 2) { rad_say("not while transmitting"); return 1; } return 0; }
/* 20261225: the HM-243 keys A / B - one function each, MENU > Receiver > Mic key A / Mic key B (defaults: A = VFO A/B, B = MUTE).
 * None of them transmits; while transmitting the RT-core sends no mic key at all (mickey.c). */
int rad_micud = 1, rad_mica = 1, rad_micb = 2;
const char *const rad_mic_fn_name[RAD_MICFN_N] = { "Off", "VFO A/B", "MUTE", "Band up", "Band down", "Mode", "Filter", "Tuning step",
                                                    "P.AMP", "ATT", "NB", "NR", "AGC" };
void rad_mic_fn(int f)
{
    switch (f) {
    case 1: rad_vfo_swap(); break;
    case 2: rad_mute_toggle(); break;
    case 3: rad_band_go(1); break;
    case 4: rad_band_go(-1); break;
    case 5: rad_mode_next(); break;
    case 6: rad_fil_next(); break;
    case 7: rad_step_next(); rad_say("Tuning step %s", rad_step_text(rad_step)); break;
    case 8: rad_pre_toggle(); break;
    case 9: rad_att_toggle(); break;
    case 10: rad_nb_toggle(); break;
    case 11: rad_nr_toggle(); break;
    case 12: rad_agc_next(); break;
    default: break;
    }
}
void rad_vfo_swap(void)                     /* the selected VFO A <-> B (the FUNCTION tile, MENU): the receiver takes the other VFO */
{
    struct rad_vfo was = { rad_hz, (uint8_t)rad_mode, (uint8_t)rad_fil };
    if (!rad_on || vfo_busy()) return;
    if (!rad_other.hz) rad_other = was;
    note_band();
    if (rad_other.mode != rad_mode || rad_other.fil != rad_fil) rad_pbt_reset();
    vfo_op(O705_VOP_SELECT, !rad_vfo, 0);
    rad_hz = rad_other.hz; rad_mode = rad_other.mode; rad_fil = rad_other.fil; rad_other = was; rad_vfo ^= 1;
    rad_band = rad_band_of(rad_hz); tx_hz_guess(); span_check(); rad_ui_mark();
}
void rad_vfo_copy(void)
{
    if (vfo_busy()) return;
    vfo_op(O705_VOP_EQUAL, 0, 0);
    rad_other.hz = rad_hz; rad_other.mode = (uint8_t)rad_mode; rad_other.fil = (uint8_t)rad_fil; tx_hz_guess();
    rad_say("VFO %c = VFO %c", rad_vfo ? 'A' : 'B', rad_vfo ? 'B' : 'A');
}
static void say_split(void)
{
    char f[16];
    rad_freq_text(rad_tx_hz, f, sizeof f);
    if (rad_split) rad_say("SPLIT ON: TX %s %s (VFO %c)", f, rad_mname[rad_other.mode % MIF_NMODES], rad_vfo ? 'A' : 'B');   /* (v31: + the TX mode) */
    else rad_say("SPLIT off");
}
static uint8_t split_note;
extern int app_home_shown;
static int pmr_pend;                        /* 20261219: the restored PMR screen's channel, entered once the receiver runs (radio_poll) */
static int xv_pend = -1; static uint32_t xv_pend_t;   /* v37: the restored TRV band waiting for its profile (set_load_key xvtrN) */                  /* v31 (a tester: SPLIT left on by WSJT-X, FM on 145.5 sent nothing): restored ON = said once the receiver runs */
void rad_split_set(int on)
{
    if (vfo_busy()) return;
    vfo_op(O705_VOP_SPLIT, on != 0, 0);
    rad_split = on != 0; tx_hz_guess(); say_split(); rad_ui_mark();
}
void rad_quick_split(void)                  /* the unselected VFO = the selected one + the SPLIT offset (MENU), split on */
{
    int32_t ofs = (int32_t)rad_qsplit_khz * 1000;
    if (vfo_busy()) return;
    vfo_op(O705_VOP_QSPLIT, 0, ofs);
    rad_other.hz = o705_rx_clamp((int64_t)rad_hz + ofs);            /* (20261219: never into the gap, as the RT-core's vfo.c) */
    rad_other.mode = (uint8_t)rad_mode; rad_other.fil = (uint8_t)rad_fil; rad_split = 1;
    tx_hz_guess(); say_split(); rad_ui_mark();
}
const char *rad_rit_text(void)
{
    static char t[24];
    int a = rad_rit_hz < 0 ? -rad_rit_hz : rad_rit_hz;
    if (!rad_rit && !rad_dtx) return "";
    snprintf_(t, sizeof t, "%s %c%d.%02d", rad_rit && rad_dtx ? "RIT/dTX" : rad_rit ? "RIT" : "dTX", rad_rit_hz < 0 ? '-' : '+', a / 1000, a % 1000 / 10);
    return t;
}
void rad_rit_set(int on) { if (vfo_busy()) return; vfo_op(O705_VOP_RIT, on != 0, 0); rad_rit = on != 0; rad_say("%s", rad_rit ? rad_rit_text() : "RIT off"); rad_ui_mark(); }
void rad_dtx_set(int on) { if (vfo_busy()) return; vfo_op(O705_VOP_DTX, on != 0, 0); rad_dtx = on != 0; tx_hz_guess(); rad_say("%s", rad_dtx ? rad_rit_text() : "dTX off"); rad_ui_mark(); }
void rad_shift_set(int hz)
{
    hz = hz < -9999 ? -9999 : hz > 9999 ? 9999 : hz;
    if (hz == rad_rit_hz || vfo_busy()) return;
    vfo_op(O705_VOP_SHIFT, 0, hz);
    rad_rit_hz = hz; tx_hz_guess(); rad_say("%s", rad_rit || rad_dtx ? rad_rit_text() : "RIT / dTX shift set"); rad_ui_mark();
}
void rad_shift_by(int hz) { rad_shift_set(rad_rit_hz + hz); }
void rad_xfc_set(int on)                    /* the XFC key held / released */
{
    on = on != 0;
    if (on == rad_xfc || (on && !rad_on)) return;
    vfo_op(O705_VOP_XFC, on, 0);
    rad_xfc = on;
    if (!rad_split && rad_sql) u8cmd(O705_MSG_SET_SQL, on ? 0 : rad_sql);   /* simplex: the squelch open while held (stock) */
    if (on) { char f[16]; rad_freq_text(rad_tx_hz, f, sizeof f); rad_say("XFC: listening on %s%s", f, rad_split ? " (dial = TX VFO)" : ""); }
    rad_ui_mark();
}
void rad_vfo_load(const char *v)            /* "uhz,umode,ufil,shift,tx_hz,rx_hz,bits" (rtcore/vfo.c vfo_setting) */
{
    long a[7]; int n = 0;
    while (n < 7) {
        long x = 0; int neg = *v == '-', d = 0;
        if (neg) v++;
        while (*v >= '0' && *v <= '9') { x = x * 10 + (*v++ - '0'); d++; }
        if (!d) return;
        a[n++] = neg ? -x : x;
        if (*v == ',') v++; else break;
    }
    if (n < 7) return;
    if (ms_now() - t_vfo_own < VFO_OWN_MS) { vfo_reask = 1; return; }   /* (an answer to a question asked before our own last change - a MULTI spin: ask again when it settled) */
    rad_other.hz = (uint32_t)a[0]; rad_other.mode = (uint8_t)from_api((int)a[1]); rad_other.fil = (uint8_t)(a[2] >= 1 && a[2] <= 3 ? a[2] : 2);
    rad_rit_hz = (int)a[3]; rad_tx_hz = (uint32_t)a[4]; rad_rx_hz = (uint32_t)a[5];
    rad_ui_mark();
}
void rad_backlight(int level)
{
    level = level < 1 ? 1 : level > 100 ? 100 : level;
    rad_bl = level;
    idle_bl_lit();                          /* 20261222v94: the level just sent is a lit one (idle.c: nothing dimmed any more) */
    u8cmd(O705_MSG_BACKLIGHT, level);
}

/* ---- the calibrated S-meter (docs/SMETER_CAL.md): the RT-core's dBm x 10 (its calibration table); IARU R1 text and scale here */
static int s_ext, s_le;                     /* v13: EV_METER s_raw flags: the level extended below the raw floor by PAVG, at the extension's floor */
int rad_s_low(void) { return s_ext ? s_le : rad_meter.raw < O705_SM_FLOOR_RAW; }
int rad_s_dbm10(int *floor) { if (floor) *floor = rad_s_low(); return dbm10_last; }
void rad_s_text(char *o, int cap)
{
    int fl, d = rad_s_dbm10(&fl), n;
    char s[12];
    smeter_text(rad_hz, d, s, sizeof s);
    n = snprintf_(o, cap, "%s%s", fl ? "\x7f" : "", s);
    if (rad_dbm && n < cap) snprintf_(o + n, cap - n, " %s%d%s", fl ? "\x7f" : "", (d - (d < 0 ? 5 : -5)) / 10, "dBm");
}
int rad_s_scale(void)
{
    if (!rad_on || !rad_meter_hz || rad_meter_r != MIF_OK || mif_held()) return 0;     /* (v09: below the floor = the floor position, dimmed) */
    return smeter_scale(rad_hz, rad_s_dbm10(0));
}
int rad_s_floor(void) { return rad_on && rad_meter_r == MIF_OK && !mif_held() && rad_s_low(); }   /* v09: at or below the meter's floor */

/* ---- the panorama: the RT-core's scope stream (STREAM_OPEN scope, SCOPE_CFG, EV_SCOPE records in its own ring) */
/* v23: the wide spans are the USABLE widths the IF-DSP (25A) now spreads its 240 bins over (docs/WIDE_SCOPE.md 4); v08..v22 showed the
 * link rate fs (204.8 k .. 6.45 M) as the span: the bins covered fs, the FPGA filters pass about half of it - radio v22, "205 kHz": ~110 kHz
 * of signal, the sides black */
static const int32_t span_hz_t[RAD_NSPAN] = { 48000, 24000, 12000, 6000, 100000, 250000, 500000, 1000000, 2000000 };
static const uint8_t zoom_order[RAD_NSPAN] = { 8, 7, 6, 5, 4, 0, 1, 2, 3 };
int rad_span_hz(int span) { return span_hz_t[span < 0 || span >= RAD_NSPAN ? 0 : span]; }
const char *rad_span_text(int span)
{
    static const char *const t[RAD_NSPAN] = { "48 kHz", "24 kHz", "12 kHz", "6 kHz", "100 kHz", "250 kHz", "500 kHz", "1 MHz", "2 MHz" };
    return t[span < 0 || span >= RAD_NSPAN ? 0 : span];
}
int rad_widespan = 1;                       /* v24: the wide spans are ordinary choices (owner 2026-12-14: "not a separate test option"); v08..v23 only with widespan=1 */
int rad_span_ok(int span) { return span >= 0 && span < RAD_NSPAN && (rad_hz <= 25000000u || span <= 5); }   /* (v24: no widespan gate) */
int rad_zoom_level(int span) { for (int i = 0; i < RAD_NSPAN; i++) if (zoom_order[i] == span) return i; return 5; }
int rad_span_of_level(int lvl)
{
    lvl = lvl < 0 ? 0 : lvl >= RAD_NSPAN ? RAD_NSPAN - 1 : lvl;
    while (lvl < RAD_NSPAN - 1 && !rad_span_ok(zoom_order[lvl])) lvl++;
    return zoom_order[lvl];
}
int mif_scope(int rate, int span, int avg)
{
    if (!rate) { struct o705_set_u8 c = { O705_RING_SCOPE, { 0, 0, 0 } }; return app_cmd(O705_MSG_STREAM_CLOSE, &c, sizeof c, 0) ? MIF_E_LINK : MIF_OK; }
    {
        struct o705_scope_cfg c = { (uint8_t)span, (uint8_t)avg, { 0, 0 } };
        struct o705_stream_open o = { O705_STREAM_SCOPE, O705_RING_SCOPE, O705_SCOPE_FMT_240, 0, (uint32_t)(10 * rate) };
        if (app_cmd(O705_MSG_SCOPE_CFG, &c, sizeof c, 0)) return MIF_E_LINK;
        return app_cmd(O705_MSG_STREAM_OPEN, &o, sizeof o, 0) ? MIF_E_LINK : MIF_OK;
    }
}
uint32_t scope_records, scope_bad;
int mif_scope_frame(uint8_t bins[MIF_SCOPE_BINS], unsigned *span, unsigned *flags, uint32_t *frames)
{
    uint8_t m[O705_MSG_MAX]; int n, got = 0;
    const struct o705_hdr *h = (const void *)m;
    while ((n = api_stream_get(O705_RING_SCOPE, m, sizeof m)) > 0) {    /* the newest frame wins (older ones: the RT-core was faster) */
        const struct o705_scope_frame *f = (const void *)(m + sizeof *h);
        if (h->type != O705_EV_SCOPE || n < (int)(sizeof *h + sizeof *f) || f->nbins != MIF_SCOPE_BINS) { scope_bad++; continue; }
        memcpy(bins, f->bins, MIF_SCOPE_BINS);
        if (span) *span = f->span;
        if (flags) *flags = f->flags;
        scope_records++; got = 1;
    }
    if (frames) *frames = scope_records;
    return got && rad_scope;                /* (records after a close: dropped) */
}
int rad_scope_strip(void)
{
    if (!rad_on || !cap_scope) return -1;
    if (rad_scope) return 0;
    if (mif_scope(rad_scope_rate, rad_span, 1) != MIF_OK) return -1;
    rad_scope = 1; rad_ui_fresh();
    return 0;
}
static void span_check(void)
{
    if (rad_span_ok(rad_span)) return;
    rad_span = 5;
    if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1);
    rad_say("span %s: above 25 MHz the IF window is about 1 MHz", rad_span_text(rad_span));
}
int rad_scope_set(int on)
{
    if (!rad_on) return -1;
    if (on && !cap_scope) { rad_say("scope: not in this receiver (no scope stream)"); return -1; }
    if (mif_scope(on ? rad_scope_rate : 0, rad_span, 1) != MIF_OK) { rad_say("scope: command queue full"); return -1; }
    rad_scope = on;
    if (on) ui_go(SC_SCOPE);
    else if (ui_cur == SC_SCOPE) ui_go(ui_home);
    rad_ui_fresh();
    return 0;
}
void rad_span_next(void)
{
    int l = rad_zoom_level(rad_span);
    rad_span = l >= RAD_NSPAN - 1 ? rad_span_of_level(0) : rad_span_of_level(l + 1);
    if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1);
}
void rad_rate_next(void) { rad_scope_rate = rad_scope_rate % 3 + 1; if (rad_scope) mif_scope(rad_scope_rate, rad_span, 1); }

/* ------------------------------------------------------------------ on / off */
static int start_af(void) { return rad_cfg_af < 0 ? 0 : rad_cfg_af > rad_aflimit ? rad_aflimit : rad_cfg_af; }
static int start_mute(void) { return st_mute >= 0 ? st_mute : cfg_mute != 0; }   /* v86: the stored MUTE, else the menu's "Muted at start" */
static void wanted(void)                    /* what the operator has, before RX_START (the RT-core keeps it for the start) */
{
    freq_cmd(rad_hz); mode_cmd(rad_mode, rad_fil);
    u8cmd(O705_MSG_SET_AGC, rad_agc);
    if (rad_rf != 255) u8cmd(O705_MSG_SET_RF, rad_rf); else lv_sent[1] = 255;   /* (v71: the RT-core's default = the application's) */
    if (rad_sql) u8cmd(O705_MSG_SET_SQL, rad_sql); else lv_sent[2] = 0;
    if (rad_nb) u8cmd(O705_MSG_SET_NB, 5);
    if (rad_nr) u8cmd(O705_MSG_SET_NR, 8);
    if (pre_on && rad_hz >= O705_PRE_MIN_HZ) u8cmd(O705_MSG_SET_PREAMP, 1); else pre_on = 0;   /* (20261220: the P.AMP lockout) */
    if (att_on) u8cmd(O705_MSG_SET_ATT, 1);
    /* the start's audio (20261215v06, owner: start unmuted): in the RT-core before RX_START, so the start block has it already */
    if (rad_bootmute) { u8cmd(O705_MSG_SET_AF, 0); u8cmd(O705_MSG_SET_MUTE, 1); }
    else { u8cmd(O705_MSG_SET_AF, start_af()); u8cmd(O705_MSG_SET_MUTE, start_mute()); }
}
void rad_ui_start(void)
{
    if (rad_on || rx_pending) return;
    wanted();
    app_m.rx_status = -1; rx_pending = 1;   /* (no ACK yet) */
    app_cmd(O705_MSG_RX_START, 0, 0, &app_m.rx_seq);
    rad_say("receiver starting ...");
}
void rad_ui_stop(void) { app_cmd(O705_MSG_RX_STOP, 0, 0, 0); rad_scope = 0; }
void radio_rx_started(void)                 /* RX_START answered OK */
{
    rad_t_start = ms_now(); rad_meter_r = MIF_E_OFF;
    if (streq(rad_msg, "receiver starting ...")) rad_msg[0] = 0;  /* (any other message said during the start stays) */
    if (!rad_bootmute) { rad_af = start_af(); rad_muted = start_mute(); log_printf("radio: power-on: AF %d%s (bootmute=0)", rad_af, rad_muted ? " and MUTE (mute=1)" : ""); }   /* (sent before RX_START: wanted) */
    else { rad_af = 0; rad_muted = 1; log_printf("radio: power-on: AF 0 and MUTE (bootmute=1, the night rule)"); }
    if (rad_width || rad_shift) rad_pbt(rad_width, rad_shift);
    {   /* 20261216v03 (owner 2026-12-16: switch off 'tx disabled'): TX enabled at every power-on, once; MENU > TX enable still turns it off */
        static int txboot_done;
        if (rad_txboot && !txboot_done) { setting_put("txenable=%d", 1); rad_tx_en = 1; log_printf("radio: power-on: TX enabled (txboot=1)"); }
        txboot_done = 1;
    }
    if ((rad_scope || rad_scopeauto) && cap_scope) rad_scope = mif_scope(rad_scope_rate, rad_span, 1) == MIF_OK;
    else rad_scope = 0;
    if (app_cwset.practice) cw_send();
    app_cmd(O705_MSG_CAPS_GET, 0, 0, 0);    /* (the side-tone capability is known once the IF-DSP runs) */
    rad_ui_fresh();
}

/* ------------------------------------------------------------------ 20261218v25: the operating state over power-off (owner 2026-12-18:
 * "the radio does not save its settings at power-off; after restart it starts on 7 MHz again; it should remember its state").
 * Kept in the RT-core's settings store as the LAZY keys (docs/API.md 21; rtcore/eepcfg.c: in RAM at once, committed 10 min after the
 * first change, with any normal commit and at power-off):
 *   rstate=v1;a=<hz>,<mode>,<fil>;b=<hz>,<mode>,<fil>;sel=a|b;split=0|1;step=<Hz>;af=<0..255>;fv=<0..3>;fd=<1..3>
 *     VFO A / B (frequency, mode lsb usb cw cwr rtty rttyr am fm wfm usbd, filter 1..3), the selected one, split, the tuning step, the AF
 *     level, USB-D's filter memory (fv: the voice mode's filter kept while in USB-D, 0 none; fd: USB-D's own)
 *   rstk<band>=<pos>;<hz>,<mode>,<fil>;<hz>,<mode>,<fil>;<hz>,<mode>,<fil>   (band 0 = 630 m .. 14 = 70 cm: rad_bands[])
 *     the band's three stack registers and the one in use - only for a band that differs from the built-in stacks (the text stays small)
 * Not kept (owner rules): TX enable (its own key, txboot), RIT / dTX / XFC and the shift (start clear), MUTE (start unmuted).
 * Written: a changed key at the next 250 ms check (20261221v87; 2 s after it was first seen before; SETTINGS_PUT: RAM, rstate / pmrch then
 * into the store's hot ring ~1.5 s after the last change, rstk<band> 60 s after it), and at power-off at once
 * (app_state_save, called by power_off() before its flush). Read: at the first EV_BOOT, after the managed keys; the receiver starts
 * once the answer is in (at most 3 s), so it comes up on the restored state (wanted()). Every field is checked: anything out of range,
 * truncated or of another version = today's defaults (7.074 USB FIL2) and the reason in the log. */
static const char *const rs_mode[MIF_NMODES] = { "lsb", "usb", "cw", "cwr", "rtty", "rttyr", "am", "fm", "wfm", "dv", "usbd" };
#define RS_KEYS (RAD_NBAND + 1)                     /* rstk0..rstk14, then rstate */
#define RS_WAIT_MS 3000u
static char rs_last[RS_KEYS][O705_SETTING_MAX];     /* each key as the store has it (the answer at start, then each put) */
static int rs_req, rs_dirty;
static uint32_t rs_t_req, rs_t_check, rs_t_dirty;
int rad_state_ready;                                /* the stored state taken (or the defaults kept): saving may begin (tests) */
uint32_t rad_state_puts, rad_state_hook_puts;       /* keys put by the 2 s update / by the power-off hook (tests) */
static int rs_vfo_text(char *o, int cap, const struct rad_vfo *v) { return snprintf_(o, cap, "%u,%s,%u", v->hz, rs_mode[v->mode % MIF_NMODES], v->fil); }
static void rs_compose(int k, char *o, int cap)
{
    int n;
    if (k < RAD_NBAND) {
        n = snprintf_(o, cap, "rstk%d=%d", k, rad_stack_pos[k]);
        for (int r = 0; r < RAD_NSTACK && n < cap; r++) { n += snprintf_(o + n, cap - n, ";"); if (n < cap) n += rs_vfo_text(o + n, cap - n, &rad_stack[k][r]); }
        return;
    }
    {
        struct rad_vfo cur = { rad_hz, (uint8_t)rad_mode, (uint8_t)rad_fil };
        const struct rad_vfo *a = rad_vfo ? &rad_other : &cur, *b = rad_vfo ? &cur : &rad_other;
        n = snprintf_(o, cap, "rstate=v1;a=");
        if (n < cap) n += rs_vfo_text(o + n, cap - n, a);
        if (n < cap) n += snprintf_(o + n, cap - n, ";b=");
        if (n < cap) n += rs_vfo_text(o + n, cap - n, b);
        if (n < cap) snprintf_(o + n, cap - n, ";sel=%c;split=%d;step=%d;af=%d;fv=%u;fd=%u;mute=%d", rad_vfo ? 'b' : 'a', rad_split != 0, rad_step,
                               rad_on && !rad_bootmute ? rad_af : start_af(), fil_voice, fil_data, rad_on && !rad_bootmute ? rad_muted != 0 : start_mute());
        if (n < cap && xvtr_active() >= 0) { int m = (int)strlen(o); snprintf_(o + m, cap - m, ";x=%d", xvtr_active() + 1); }
        if (n < cap && pmr_on) { int m = (int)strlen(o); snprintf_(o + m, cap - m, ";pmr=%d", pmr_ch); }   /* (20261219: the PMR screen, docs/PMR.md) */   /* (v37: the TRV band) */   /* (af: the level now; before the receiver runs, or
                                                                                                      * with bootmute=1 (AF 0 at every start), the one it starts with) */
    }
}
static int rs_default_stack(int k)                  /* 1 = band k holds the built-in registers (not stored) */
{
    if (rad_stack_pos[k]) return 0;
    return rad_stack[k][0].hz == rad_bands[k].def && rad_stack[k][0].mode == rad_bands[k].mode && rad_stack[k][0].fil == 2
        && rad_stack[k][1].hz == stk_data[k] && rad_stack[k][1].mode == MIF_USBD && rad_stack[k][1].fil == 1
        && rad_stack[k][2].hz == stk_cw[k] && rad_stack[k][2].mode == MIF_CW && rad_stack[k][2].fil == 2;
}
static int rs_save(int (*put)(const char *kv))     /* every key that changed since the store last had it: put; the number put */
{
    char kv[O705_SETTING_MAX];
    int n = 0;
    for (int k = 0; k < RS_KEYS; k++) {
        rs_compose(k, kv, (int)sizeof kv);
        if (streq(kv, rs_last[k]) || (k < RAD_NBAND && !rs_last[k][0] && rs_default_stack(k))) continue;
        if (put(kv) != 0) continue;                 /* (O705_OK / the queue took it = 0) */
        snprintf_(rs_last[k], sizeof rs_last[k], "%s", kv); n++;
    }
    return n;
}
static int rs_app_put(const char *kv) { char b[O705_SETTING_MAX]; memset(b, 0, sizeof b); snprintf_(b, sizeof b, "%s", kv); return app_cmd(O705_MSG_SETTINGS_PUT, b, sizeof b, 0); }
void app_state_save(int (*put)(const char *kv))     /* rtcore/power.c power_off() (and the console's `state save`): the state now, straight into the store */
{
    if (!rad_state_ready) return;                   /* (not read at this start yet: what is stored stays) */
    rad_state_hook_puts += (uint32_t)rs_save(put);
}
static void rs_poll(uint32_t t)                     /* radio_poll: a change is put at the first check (every 250 ms) that sees it (v87) */
{
    char kv[O705_SETTING_MAX];
    int ch = 0;
    if (!rad_state_ready || t - rs_t_check < 250u) return;
    rs_t_check = t;
    for (int k = 0; k < RS_KEYS && !ch; k++) {
        rs_compose(k, kv, (int)sizeof kv);
        ch = !streq(kv, rs_last[k]) && !(k < RAD_NBAND && !rs_last[k][0] && rs_default_stack(k));
    }
    if (!ch) { rs_dirty = 0; return; }
    if (!rs_dirty) { rs_dirty = 1; rs_t_dirty = t; }
    (void)rs_t_dirty;                               /* (20261221v87: put at the first check that sees it - the store keeps it ~1.5 s later; was 2 s after it was first seen) */
    rad_state_puts += (uint32_t)rs_save(rs_app_put);
    rs_dirty = 0;
}

/* ---- reading */
static int rs_num(const char **p, uint32_t lo, uint32_t hi, uint32_t *v)
{
    uint32_t x = 0; int d = 0;
    while (**p >= '0' && **p <= '9' && d < 10) { x = x * 10u + (uint32_t)(*(*p)++ - '0'); d++; }
    if (!d || x < lo || x > hi) return 0;
    *v = x; return 1;
}
static int rs_lit(const char **p, const char *w) { while (*w) if (*(*p)++ != *w++) return 0; return 1; }
static int rs_vfo_parse(const char **p, struct rad_vfo *v)
{
    uint32_t hz, f; int m;
    if (!rs_num(p, MIF_F_MIN, MIF_F_MAX, &hz) || !o705_rx_ok(hz) || !rs_lit(p, ",")) return 0;   /* (20261219: not a stored 200-400 MHz) */
    for (m = MIF_NMODES - 1; m >= 0; m--) { const char *q = *p; if (rs_lit(&q, rs_mode[m]) && *q == ',') { *p = q; break; } }
    if (m < 0 || m == MIF_DV || !rs_lit(p, ",") || !rs_num(p, 1, 3, &f)) return 0;     /* (DV: the receiver has no DV-DSP) */
    v->hz = hz; v->mode = (uint8_t)m; v->fil = (uint8_t)f;
    return 1;
}
static int rs_stk_parse(const char *p, int *pos, struct rad_vfo r[RAD_NSTACK])
{
    uint32_t x;
    if (!rs_num(&p, 0, RAD_NSTACK - 1, &x)) return 0;
    *pos = (int)x;
    for (int i = 0; i < RAD_NSTACK; i++) if (!rs_lit(&p, ";") || !rs_vfo_parse(&p, &r[i])) return 0;
    return !*p;
}
struct rs_state { struct rad_vfo a, b; uint32_t sel, split, step, af, fv, fd, mute, x, pmr; };   /* (v86: mute, optional; 2 = none stored) */   /* (20261219: pmr = the PMR screen's channel, 0 = not on it; docs/PMR.md) */   /* (v37: x = TRV profile + 1, 0 = none) */
static const char *rs_parse(const char *p, struct rs_state *s)     /* 0 = good, else why not */
{
    if (p[0] != 'v' || p[1] != '1' || p[2] != ';') return "another version";
    p += 3;
    if (!rs_lit(&p, "a=") || !rs_vfo_parse(&p, &s->a)) return "VFO A";
    if (!rs_lit(&p, ";b=") || !rs_vfo_parse(&p, &s->b)) return "VFO B";
    if (!rs_lit(&p, ";sel=") || (*p != 'a' && *p != 'b')) return "sel";
    s->sel = *p++ == 'b';
    if (!rs_lit(&p, ";split=") || !rs_num(&p, 0, 1, &s->split)) return "split";
    if (!rs_lit(&p, ";step=") || !rs_num(&p, 10, 1000000, &s->step)) return "step";
    if (s->step != 10 && s->step != 100 && s->step != 1000 && s->step != 10000 && s->step != 100000 && s->step != 1000000) return "step";
    if (!rs_lit(&p, ";af=") || !rs_num(&p, 0, 255, &s->af)) return "af";
    if (!rs_lit(&p, ";fv=") || !rs_num(&p, 0, 3, &s->fv)) return "fv";
    if (!rs_lit(&p, ";fd=") || !rs_num(&p, 1, 3, &s->fd)) return "fd";
    s->mute = 2;
    if (*p == ';' && p[1] == 'm') { if (!rs_lit(&p, ";mute=") || !rs_num(&p, 0, 1, &s->mute)) return "mute"; }   /* (v86, optional: older texts have none) */
    s->x = 0;
    if (*p == ';' && p[1] == 'x') { if (!rs_lit(&p, ";x=") || !rs_num(&p, 0, 4, &s->x)) return "x"; }   /* (v37, optional: a TRV band; older texts have none) */
    s->pmr = 0;
    if (*p == ';') { if (!rs_lit(&p, ";pmr=") || !rs_num(&p, 0, 16, &s->pmr)) return "pmr"; }   /* (20261219, optional: back on the PMR screen) */
    return *p ? "text after fd" : 0;
}
static void rs_other(const struct rad_vfo *v)       /* the RT-core's unselected VFO (SET_FREQ vfo 1, SET_MODE rsv[0] 1) */
{
    struct o705_set_freq f = { 1, { 0, 0, 0 }, v->hz };
    struct o705_set_mode m = { to_api[v->mode % MIF_NMODES], v->fil, { 1, 0 } };
    app_cmd(O705_MSG_SET_FREQ, &f, sizeof f, 0); app_cmd(O705_MSG_SET_MODE, &m, sizeof m, 0);
}
static void rs_apply(const char *no_answer)
{
    struct rs_state s; const char *why = no_answer;
    if (!rad_stack[0][0].hz) stack_init();
    for (int k = 0; k < RAD_NBAND && !no_answer; k++) {
        struct rad_vfo r[RAD_NSTACK]; int pos;
        if (!rs_last[k][0]) continue;
        if (!rs_stk_parse(rs_last[k], &pos, r)) { log_printf("state: %s band stack not restored (rstk%d malformed) - its defaults", rad_bands[k].name, k); continue; }
        for (int i = 0; i < RAD_NSTACK; i++) rad_stack[k][i] = r[i];
        rad_stack_pos[k] = pos;
    }
    if (!why) why = rs_last[RAD_NBAND][0] ? rs_parse(rs_last[RAD_NBAND], &s) : "none stored";
    if (!why) {
        const struct rad_vfo *cur = s.sel ? &s.b : &s.a, *oth = s.sel ? &s.a : &s.b;
        /* the RT-core first, as the receiver keeps VFOs (rtcore/vfo.c): the receiver = VFO A, the unselected VFO = B, then SELECT B when B
         * was selected (it exchanges them); wanted() sends the selected one again with RX_START */
        freq_cmd(s.a.hz); mode_cmd(s.a.mode, s.a.fil);
        rs_other(&s.b);
        if (s.sel) vfo_op(O705_VOP_SELECT, 1, 0);
        if (s.split) vfo_op(O705_VOP_SPLIT, 1, 0);
        rad_hz = cur->hz; rad_mode = cur->mode; rad_fil = cur->fil; rad_other = *oth; rad_vfo = (int)s.sel; rad_split = (int)s.split;
        rad_step = (int)s.step; rad_cfg_af = (int)s.af; if (s.mute < 2) st_mute = (int)s.mute; fil_voice = (uint8_t)s.fv; fil_data = (uint8_t)s.fd;
        rad_band = rad_band_of(rad_hz); tx_hz_guess(); span_check();
        if (s.split) split_note = 1;
        if (s.pmr) pmr_pend = (int)s.pmr;                          /* 20261219: back on the PMR screen (radio_poll) */
        if (s.x) { xv_pend = (int)s.x - 1; xv_pend_t = ms_now(); }  /* v37: the TRV band, once its profile has loaded (radio_poll) */                                /* v31: restored SPLIT ON is shown at start (owner: kept, but visible) */
        log_printf("state: restored %u.%06u %s FIL%d (VFO %c)", rad_hz / 1000000u, rad_hz % 1000000u, rad_mname[rad_mode % MIF_NMODES], rad_fil, rad_vfo ? 'B' : 'A');
    } else
        log_printf("state: %s%s%s - defaults (%u.%06u %s FIL%d)", streq(why, "none stored") ? "" : "not restored (", why, streq(why, "none stored") ? "" : ")",
                   rad_hz / 1000000u, rad_hz % 1000000u, rad_mname[rad_mode % MIF_NMODES], rad_fil);
    for (int k = 0; k < RS_KEYS; k++)               /* what the store has from now on (a malformed key stays until its state changes) */
        if (k == RAD_NBAND || rs_last[k][0] || !rs_default_stack(k)) rs_compose(k, rs_last[k], (int)sizeof rs_last[k]);
    rad_state_ready = 1; rs_t_check = ms_now();
    rad_ui_mark();
}
void rad_state_request(void)                        /* menu.c set_request_all (the first EV_BOOT): after the managed keys (step / af there: rstate wins) */
{
    struct o705_setting q;
    for (int k = 0; k < RS_KEYS; k++) {
        memset(&q, 0, sizeof q);
        if (k < RAD_NBAND) snprintf_(q.kv, (int)sizeof q.kv, "rstk%d", k); else snprintf_(q.kv, (int)sizeof q.kv, "rstate");
        app_cmd(O705_MSG_SETTINGS_GET, &q, sizeof q, 0);
    }
    rs_req = 1; rs_t_req = ms_now();
}
int rad_state_key(const char *k, const char *v)     /* menu.c set_load_key: 1 = one of ours (rstk<n> first, rstate last: then it is applied) */
{
    int b;
    if (streq(k, "rstate")) b = RAD_NBAND;
    else if (k[0] == 'r' && k[1] == 's' && k[2] == 't' && k[3] == 'k' && k[4] >= '0' && k[4] <= '9') {
        b = k[4] - '0';
        if (k[5] >= '0' && k[5] <= '9') b = b * 10 + (k[5] - '0');
        if (b >= RAD_NBAND || (k[5] && (k[5] < '0' || k[5] > '9' || k[6]))) return 1;     /* (not a band of ours: ignored) */
    }
    else return 0;
    if (rad_state_ready) return 1;
    snprintf_(rs_last[b], sizeof rs_last[b], "%s", v);
    if (b == RAD_NBAND) rs_apply(0);
    return 1;
}
int rad_state_wait(void)                            /* home.c: 1 = the receiver waits for the stored state (asked, no answer yet, < 3 s) */
{
    if (rad_state_ready || !rs_req) return 0;
    if (ms_now() - rs_t_req < RS_WAIT_MS) return 1;
    for (int k = 0; k < RS_KEYS; k++) rs_last[k][0] = 0;
    rs_apply("no answer from the settings store");
    return 0;
}

/* ------------------------------------------------------------------ events */
void radio_state_event(const struct o705_state *s)
{
    int on = s->rx == O705_RX_RUNNING || s->rx == O705_RX_HELD;
    {                                                               /* 20261222v94: a change of what the operator sets (the client's or his own) restarts the auto power-off timer (idle.c) */
        static uint32_t p_hz, p_flags; static uint8_t p_mode, p_fil, p_vfo, p_set;
        uint32_t fl = s->flags & (O705_ST_MUTED | O705_ST_PRE1 | O705_ST_PRE2 | O705_ST_ATT | O705_ST_NB | O705_ST_NR | O705_ST_AGC_MASK);
        if (p_set && (s->hz != p_hz || s->mode != p_mode || s->filter != p_fil || s->vfo != p_vfo || fl != p_flags)) idle_note_remote();
        p_hz = s->hz; p_mode = s->mode; p_fil = s->filter; p_vfo = s->vfo; p_flags = fl; p_set = 1;
    }
    if (on != rad_on) { rad_on = on; if (!on) rad_scope = 0; rad_ui_fresh(); }
    held = s->rx == O705_RX_HELD;
    tuned = (s->flags & O705_ST_TUNED) != 0;
    if (s->hz && s->hz != rad_hz && !freq_stale_echo(s->hz)) { rad_hz = s->hz; note_band(); }   /* (20261225: not the echo of an older step of ours) */
    rad_band = rad_band_of(rad_hz);
    if (s->mode < 14 && from_api(s->mode) != rad_mode && s->rx != O705_RX_STARTING) { rad_mode = from_api(s->mode); }
    if (s->filter >= 1 && s->filter <= 3) rad_fil = s->filter;
    {                                                               /* 20261218 (API 0.9): the VFO pair's bits; the data behind the count: SETTINGS_GET "vfo" */
        int b = s->vfo, g = b >> O705_SV_GEN_SHIFT;
        if (ms_now() - t_vfo_own >= VFO_OWN_MS) {                   /* (an EV_STATE from before our own last VFO_OP would revert the key just pressed) */
            rad_vfo = (b & O705_SV_B) != 0; rad_split = (b & O705_SV_SPLIT) != 0; rad_rit = (b & O705_SV_RIT) != 0; rad_dtx = (b & O705_SV_DTX) != 0;
        } else vfo_reask = 1;
        if (g != vfo_gen) { vfo_gen = g; vfo_ask(); }
        tx_hz_guess();
        if (!rad_xfc) rad_rx_hz = rad_hz + (rad_rit ? (uint32_t)rad_rit_hz : 0u);
    }
    pre_on = (s->flags & O705_ST_PRE2) ? 2 : (s->flags & O705_ST_PRE1) ? 1 : 0; att_on = (s->flags & O705_ST_ATT) != 0;   /* (20261220 v70: P.AMP2 = 2) */
    rad_nb = (s->flags & O705_ST_NB) != 0; rad_nr = (s->flags & O705_ST_NR) != 0;
    rad_muted = (s->flags & O705_ST_MUTED) != 0;
    rad_sq_open = (s->flags & O705_ST_SQL_OPEN) != 0; rad_tsql = (s->flags & O705_ST_TSQL) != 0; rad_tone_ok = (s->flags & O705_ST_TONE) != 0;   /* 20261218 */
    if (on) rad_agc = (s->flags & O705_ST_AGC_MASK) >> 8;     /* (before RX runs the operator's value is the one: sent with RX_START) */
    if (s->rx == O705_RX_FAILED) { static const char *const w[] = { "", "image CRC", "PWRS refused", "FPGA", "IF-DSP", "IF-DSP link", "RF path", "sub-CPU" };
                                   rad_say("RX FAILED: %s", s->why < 8 ? w[s->why] : "?"); }
    rad_ui_mark();
}
void radio_meter_event(const struct o705_meter *m)
{
    /* v05 (radio 20261215v04: the S-meter at full scale after every transmission): a transmitter record (vin / iin O705_NA16, s_raw 0 and
     * dbm_x10 0) is never an S reading, whatever our state says - one that came before EV_TX_STATE 2 was taken for 0 dBm and the hidden S
     * needle ran to full scale while transmitting. The S reading (and the needle) stays at its value of before the transmission until
     * the receiver's first reading after it (the RT-core sends none in its settle window, rx.c RX_SETTLE_MS); a receive record is never
     * taken for the TX meters either. */
    int txrec = m->vin_mv == O705_NA16 || m->iin_ma == O705_NA16 || (!m->s_raw && !m->dbm_x10);
    if (txrec) {                                                   /* v12: the TX meters while ON (s_raw 0: the S-meter keeps its last value) */
        int alc = m->alc > 1023 ? 1023 : m->alc;
        if (rad_tx_st != 2) return;                                /* v05: (not ON: no TX meter, no S reading) */
        rad_mval[MT_PO] = m->po_x10w; rad_mval[MT_SWR] = (m->swr_x100 + 5) / 10; rad_mval[MT_ALC] = alc * 100 / 1023; rad_mval[MT_ID] = m->id_ma;
    } else if (rad_tx_st != 2) {
        rad_meter_n++;                                              /* 20261218: fresh receive readings (the PMR scan waits for two after a channel change) */
        rad_meter.raw = m->s_raw & O705_SM_RAW_MASK; s_ext = (m->s_raw & O705_SM_EXT) != 0; s_le = (m->s_raw & O705_SM_LE) != 0;   /* v13 */
        rad_meter.polls++; dbm10_last = m->dbm_x10; rad_meter_r = MIF_OK;
    }
    if (m->vin_mv && m->vin_mv != O705_NA16) pw.vin_mv = m->vin_mv;
    if (m->vd_mv && m->vd_mv != O705_NA16) vd_mv = m->vd_mv;
}
void radio_power_event(const struct o705_power *p)
{
    pw.vin_mv = p->vin_mv == O705_NA16 ? 0 : p->vin_mv;
    vd_mv = p->vd_mv == O705_NA16 || !p->vd_mv ? -1 : p->vd_mv;
    pwr = *p; pwr_have = 1;                                         /* 20261216: Iin / Ibat / the charge state */
}
/* 20261216: the charge state in one line (MENU > System "Charger"): "FAST 0.19A, 7.99V, temp ok" / "FULL, 8.31V" / "wait: hot" /
 * "stopped: time limit" / "fault: charger" / "off". The current is the charger's ADC (64 mA steps) when given, else the programmed one;
 * the pack voltage the charger's ADC VBAT when given, else BTVIN; the temperature as ok / cold / hot (no degrees: the NTC's curve is
 * not verified). */
int rad_charger_text(char *o, int cap)
{
    static const char *const hn[] = { "no supply", "no pack", "hot", "cold", "no temperature", "DC out of range", "sense", "charger", "CHG_OK low" };
    static const char *const tn[] = { "temp ok", "cold", "hot", "temp not fed" };
    unsigned mv, ma; const char *h = "";
    if (!pwr_have) return snprintf_(o, cap, "?");
    mv = pwr.vbat_mv != O705_NA16 ? pwr.vbat_mv : pwr.pack_mv != O705_NA16 ? pwr.pack_mv : 0;
    ma = pwr.ichg_ma != O705_NA16 && pwr.ichg_ma ? pwr.ichg_ma : pwr.ichg_set_ma;
    for (int i = 0; i < 9; i++) if (pwr.hold >> i & 1) { h = hn[i]; break; }
    switch (pwr.charge) {
    case O705_CHG_PRE: case O705_CHG_FAST:
        return snprintf_(o, cap, "%s %u.%02uA, %u.%02uV, %s", pwr.charge == O705_CHG_PRE ? "PRE" : "FAST", ma / 1000u, ma % 1000u / 10u, mv / 1000u, mv % 1000u / 10u,
                         pwr.temp_state < 4 ? tn[pwr.temp_state] : "temp ?");
    case O705_CHG_FULL: return snprintf_(o, cap, "FULL, %u.%02uV", mv / 1000u, mv % 1000u / 10u);
    case O705_CHG_WAIT: return snprintf_(o, cap, "wait: %s", h[0] ? h : "?");
    case O705_CHG_IDLE:
        if (pwr.source == 0 && pwr.pack == 2 && pwr.pack_mv != O705_NA16)     /* 20261221: on the pack alone - its voltage and estimate */
            return snprintf_(o, cap, "battery %u.%02uV%s", pwr.pack_mv / 1000u, pwr.pack_mv % 1000u / 10u, pwr.flags & O705_PWF_LOWBAT ? " LOW" : "");
        return snprintf_(o, cap, "idle%s%s", h[0] ? ": " : "", h);
    case O705_CHG_TIMEOUT: return snprintf_(o, cap, "stopped: time limit");
    case O705_CHG_FAULT: return snprintf_(o, cap, "fault: charger");
    default: return snprintf_(o, cap, "off");
    }
}
/* 20261221 (field use on battery): the RT-core's supply warnings (EV_POWER flags, rtcore/power.c with ICOM's limits) on the message line,
 * again every 4 s while they hold (the line shows a message for 5 s; a tune clears it), into the log once at each change.
 * "LOW BATTERY 6.10V OFF IN 25s" (the RT-core powers off after 30 s of it, the state saved first) / "HI VOLTAGE 16.2V DC" */
uint32_t rad_pw_warns;                      /* (tests) messages put on the line */
static void power_warn(uint32_t t)
{
    static uint8_t prev; static uint32_t t_said;
    unsigned f = pwr_have ? pwr.flags : 0u, mv;
    char m[sizeof rad_msg];
    m[0] = 0;
    if (f & O705_PWF_LOWBAT) {
        mv = pwr.pack_mv != O705_NA16 ? pwr.pack_mv : 0u;
        if (pwr.lowbat_s != 0xFF) snprintf_(m, sizeof m, "LOW BATTERY %u.%02uV OFF IN %us", mv / 1000u, mv % 1000u / 10u, pwr.lowbat_s);
        else snprintf_(m, sizeof m, "LOW BATTERY %u.%02uV", mv / 1000u, mv % 1000u / 10u);
    } else if (f & O705_PWF_HIVOLT) {
        mv = pw.vin_mv;
        snprintf_(m, sizeof m, "HI VOLTAGE %u.%uV DC", mv / 1000u, mv % 1000u / 100u);
    }
    if (f != prev) {
        if (m[0]) log_printf("radio: %s", m);
        else log_printf("radio: supply warning over");
        prev = (uint8_t)f; t_said = t - 4000u;
    }
    if (m[0] && t - t_said >= 4000u) {
        t_said = t; rad_pw_warns++;
        memcpy(rad_msg, m, sizeof rad_msg); rad_msg_t = ms_now(); rad_ui_mark();
    }
}
void radio_caps_event(const struct o705_caps *c)
{
    cap_scope = (c->flags & O705_CAP_SCOPE) != 0;
    rad_stone_cap = (c->flags & O705_CAP_STONE) != 0;
}
static const char *const st_name[] = { "OK", "EINVAL", "EUNKNOWN", "EVERSION", "ERANGE", "ESTATE", "EBUSY", "ENOLEASE", "EDENIED", "EIO", "ETIMEOUT", "ENOSPC", "ENOTIMPL" };
void radio_ack(uint32_t seq, int status, int detail)
{
    if (tx_ack(seq, status, detail)) return;                         /* v12: TX_ARM / PTT of ours */
    xvtr_ack(seq, status);                                          /* 20261218v30: txdelayx */
    if (seq == app_m.rx_seq && app_m.rx_seq) {
        app_m.rx_status = status; rx_pending = 0;
        if (status == O705_OK) radio_rx_started();
        else rad_say("receiver not started (%s)", status < 13 ? st_name[status] : "?");
        return;
    }
    if (status != O705_OK && status != O705_ESTATE) { app_m.nacks++; log_printf("radio: command seq %u refused: %s", seq, status < 13 ? st_name[status] : "?"); }
}
void radio_poll(uint32_t t)
{
    static uint32_t t_retune;
    if (!rad_stack[0][0].hz) stack_init();
    power_warn(t);                                                  /* 20261221: LOW BATTERY / HI VOLTAGE */
    rs_poll(t);                                                     /* 20261218v25: the operating state into the store (2 s after a change) */
    tx_poll(t);                                                     /* v12: heartbeat, CW break-in arming */
    if (xv_pend >= 0 && (xvtr_resume(xv_pend) == 0 || t - xv_pend_t > 10000u)) {   /* v37: the restored TRV band (profiles load at start) */
        if (xvtr_active() != xv_pend) log_printf("state: TRV band %d not resumed (profile not configured)", xv_pend + 1);
        xv_pend = -1;
    }
    if (pmr_pend && rad_on && tuned && app_home_shown) {   /* (extern: home.c) */
        pmr_ch = pmr_pend; pmr_pend = 0; ui_go(SC_PMR); }   /* 20261219: the restored PMR screen */
    if (split_note && rad_on && tuned) { split_note = 0; if (rad_split) say_split(); }   /* v31: the restored SPLIT, once the receiver runs */
    if (vfo_reask && t - t_vfo_own >= VFO_OWN_MS) { vfo_reask = 0; vfo_ask(); }   /* 20261218: the VFO pair once our own changes settled */
    if (rad_on && !tuned && t - t_retune >= 2000u) { t_retune = t; freq_cmd(rad_hz); }    /* (deaf without its tuning word: once more) */
    {   /* v04: the scope on here but not in the RT-core (EV_STATE without O705_ST_SCOPE) for 2 s: open it again */
        static uint32_t t_sc; static int n_reopen;
        if (!(rad_on && rad_scope && cap_scope) || (app_m.st.flags & O705_ST_SCOPE)) t_sc = t;
        else if (t - t_sc >= 2000u) { t_sc = t; n_reopen++; log_printf("radio: scope stream not open in the RT-core: STREAM_OPEN again (%d)", n_reopen); mif_scope(rad_scope_rate, rad_span, 1); }
    }
}

/* ------------------------------------------------------------------ CW keyer practice (the keyer runs in the RT-core) */
struct app_cw app_cwset = { 3, 20, 50, 30, 0, 0, 60, 600 };
int cw_key_down, cw_tone_kind; char cw_text[24];
void cw_send(void)
{
    struct o705_cw c;
    memset(&c, 0, sizeof c);
    c.mode = app_cwset.mode; c.wpm = app_cwset.wpm; c.weight = app_cwset.weight; c.ratio = app_cwset.ratio; c.reverse = app_cwset.reverse;
    c.debounce_ms = 2; c.practice = app_cwset.practice; c.level_pct = app_cwset.level; c.pitch_hz = app_cwset.pitch; c.dot_mem = 1; c.dash_mem = 1;
    app_cmd(O705_MSG_SET_CW, &c, sizeof c, 0);
}
void ui_cw_event(const struct o705_cw_ev *e)
{
    static uint32_t t_note;
    cw_key_down = e->key; cw_tone_kind = e->tone;
    if (e->ch) { int n = ustrlen(cw_text); if (n >= (int)sizeof cw_text - 1) { memmove(cw_text, cw_text + 8, sizeof cw_text - 8); n -= 8; } cw_text[n] = (char)e->ch; cw_text[n + 1] = 0; }
    if (e->key && e->practice && rad_tx_st != 2 && (!t_note || ms_now() - t_note >= 4000u)) { t_note = ms_stamp_of(ms_now()); rad_say(rad_tx_en ? "practice %s" : "TX disabled - practice %s", cw_text); }
}

/* ------------------------------------------------------------------ the page: every pass */
void rad_ui_poll(uint32_t t)
{
    radio_poll(t);
    dg_rds_want(rad_on && rad_mode == MIF_WFM, rad_hz);  /* 20261218v33: RDS in WFM (main/firmware/dg/dg_rds.c) */
    rad_ui_enter();
    rad_meter_physics(t);
    rad_ui_input(t);
    rad_ui_draw(t);
}

/* ------------------------------------------------------------------ 20261218: home screen B (docs/ui_proposal/README.md)
 * The frequency as the screen shows it: 64 bit, so that a transverter's RF (up to 999.999.999.999 Hz) fits. rad_disp_off is the
 * offset added to the receiver's dial for the display: 0, or RF - IF of the active transverter band (20261218v30, xvtr.c; the UI
 * tests also write it to draw 10 GHz / 999 GHz). */
int64_t rad_disp_off;
uint64_t rad_disp_hz(void) { int64_t v = (int64_t)rad_hz + rad_disp_off; return v < 0 ? 0u : (uint64_t)v; }
/* "7.074.000" / "10.368.100.000": groups of three at 1 Hz, the leading group without leading zeros; returns the number of groups */
int rad_freq_groups(uint64_t hz, char *o, int cap)
{
    char d[16]; int n = 0, g, k = 0;
    if (hz > 999999999999ull) hz = 999999999999ull;
    do { d[n++] = (char)('0' + (int)(hz % 10u)); hz /= 10u; } while (hz && n < 12);
    while (n < 7) d[n++] = '0';                                     /* (at least M.kkk.hhh) */
    g = (n + 2) / 3;
    for (int i = n - 1; i >= 0 && k < cap - 2; i--) { o[k++] = d[i]; if (i && i % 3 == 0) o[k++] = '.'; }
    o[k] = 0;
    return g;
}
/* the battery for the status row (EV_POWER of the RT-core's charge manager, rtcore/power.c): -1 no report yet; else the pack state
 * O705_PACK_* (0 none, 1 low = BTVIN below 5.85 V, 2 a pack); *pct = the RT-core's level estimate (ICOM's BP-272 table, -1 = not
 * known); *chg 1 = charging (PRE / FAST), 2 = full; *src = O705_PSRC_* (0 none, 1..4 USB, 5 DC) */
int rad_batt(int *pct, int *chg, int *src)
{
    if (!pwr_have) return -1;
    *pct = pwr.level_pct == 0xFF ? -1 : pwr.level_pct > 100 ? 100 : pwr.level_pct;
    *chg = pwr.charge == O705_CHG_PRE || pwr.charge == O705_CHG_FAST ? 1 : pwr.charge == O705_CHG_FULL ? 2 : 0;
    *src = pwr.source;
    return pwr.pack;
}
