/* open705 product firmware - the PMR screen (20261218, docs/PMR.md) and the FM tones of the normal screens (MENU > Receiver (FM tone rows)).
 *
 * PMR446: 16 channels, 446.00625 + (n - 1) x 12.5 kHz (446.00625 .. 446.19375 MHz), FM narrow (FIL2, FM-N deviation). Entered from the
 * MODE sheet's "PMR" tile (MODE.LAY tile 11, action pmr); EXIT = the screen before (the sheet's own screen: home / SCOPE / ANALOG /
 * DUAL) with the frequency, mode, filter and squelch of before. On the screen: the big channel number, the frequency, the channel's
 * CTCSS / DCS ("CTCSS 11 (97.4 Hz)", "DCS 023N", the usual PMR numbering: 38 tones 67.0 .. 250.3 Hz, the 83 DCS codes normal /
 * inverted), RX / BUSY / TX, the S-meter, the squelch, the message line. The main dial and MULTI step the channel (no free tuning),
 * TONE - / + the channel's tone (held: the next group OFF -> CTCSS -> DCS N -> DCS I), SCAN (also the SCAN key) steps through the
 * channels every PMR_DWELL ms and stops on a busy one (squelch open and, with a tone, the tone heard), SQL = the next squelch preset.
 * Receive: the tone squelch of our IF-DSP (RT-core key rxtone -> 7E 0B; the speaker opens only on the channel's tone / code).
 * Transmit: BLOCKED by the RT-core on these channels (TX_BAND, "TX blocked: PMR446 ..."), unless MENU > Receiver > PMR446 TX (txpmr)
 * is on: then 0.5 W at most and a warning at every key-up (radio.c); the channel's tone goes with it (txtone).
 * Stored (application keys): pmrch (the channel; a LAZY key of the store, rtcore/eepcfg.c: no commit per dial step), pmrtones (16
 * tokens "0" / "c974" / "d023n" / "d023i"), pmrsql. The operating state rstate (radio.c) is the frequency of before, not PMR's.
 *
 * FM tones (MENU > Receiver (FM tone rows); stock's TONE / TSQL / DTCS of FM): mode OFF / TONE (encode only) / TSQL (encode + decode) / DTCS (both),
 * the tone (ICOM's 50 CTCSS tones), the DTCS code (the 104 codes) and polarity. Sent as txtone / rxtone whenever the PMR screen is not
 * shown (the RT-core / IF-DSP use them in FM only). */
#include "ui.h"

#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define PMR_NCH 16
#define PMR_F1 446006250u
#define PMR_STEP 12500u
#define PMR_DWELL 400u                      /* the scan: ms on a channel before the busy test (the RT-core's meter 125 ms + its retune) */
#define PMR_NTONE (1 + 38 + 2 * 83)         /* tone list of a channel: 0 off, 1..38 CTCSS, 39..121 DCS N, 122..204 DCS I */

/* the 38 PMR CTCSS tones (Hz x 10; the common PMR446 numbering 1..38), the 83 DCS codes of PMR radios, ICOM's 50 tones / 104 codes */
static const uint16_t pmr_ct[38] = { 670, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000, 1035, 1072, 1109, 1148, 1188, 1230, 1273, 1318,
    1365, 1413, 1462, 1514, 1567, 1622, 1679, 1738, 1799, 1862, 1928, 2035, 2107, 2181, 2257, 2336, 2418, 2503 };
static const uint16_t pmr_dcs[83] = { 023, 025, 026, 031, 032, 043, 047, 051, 054, 065, 071, 072, 073, 074, 0114, 0115, 0116, 0125, 0131, 0132,
    0134, 0143, 0152, 0155, 0156, 0162, 0165, 0172, 0174, 0205, 0223, 0226, 0243, 0244, 0245, 0251, 0261, 0263, 0265, 0271, 0306, 0311, 0315, 0331,
    0343, 0346, 0351, 0364, 0365, 0371, 0411, 0412, 0413, 0423, 0431, 0432, 0445, 0464, 0465, 0466, 0503, 0506, 0516, 0532, 0546, 0565, 0606, 0612,
    0624, 0627, 0631, 0632, 0654, 0662, 0664, 0703, 0712, 0723, 0731, 0732, 0734, 0743, 0754 };
static const uint16_t icom_ct[50] = { 670, 693, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000, 1035, 1072, 1109, 1148, 1188, 1230, 1273,
    1318, 1365, 1413, 1462, 1514, 1567, 1598, 1622, 1655, 1679, 1713, 1738, 1773, 1799, 1835, 1862, 1899, 1928, 1966, 1995, 2035, 2065, 2107, 2181,
    2257, 2291, 2336, 2418, 2503, 2541 };
static const uint16_t icom_dcs[104] = { 023, 025, 026, 031, 032, 036, 043, 047, 051, 053, 054, 065, 071, 072, 073, 074, 0114, 0115, 0116, 0122,
    0125, 0131, 0132, 0134, 0143, 0145, 0152, 0155, 0156, 0162, 0165, 0172, 0174, 0205, 0212, 0223, 0225, 0226, 0243, 0244, 0245, 0246, 0251, 0252,
    0255, 0261, 0263, 0265, 0266, 0271, 0274, 0306, 0311, 0315, 0325, 0331, 0332, 0343, 0346, 0351, 0356, 0364, 0365, 0371, 0411, 0412, 0413, 0423,
    0431, 0432, 0445, 0446, 0452, 0454, 0455, 0462, 0464, 0465, 0466, 0503, 0506, 0516, 0523, 0526, 0532, 0546, 0565, 0606, 0612, 0624, 0627, 0631,
    0632, 0654, 0662, 0664, 0703, 0712, 0723, 0731, 0732, 0734, 0743, 0754 };
_Static_assert(N(pmr_ct) == 38 && N(pmr_dcs) == 83 && N(icom_ct) == 50 && N(icom_dcs) == 104, "tone tables");

int pmr_ch = 1, pmr_sql = 20, pmr_scan, pmr_on;       /* (tests) the channel, the squelch preset, scanning, the screen shown */
uint8_t pmr_tone[PMR_NCH];                  /* per channel: the tone list index (0 off) */
uint32_t pmr_puts, pmr_scan_stops;          /* (tests) SETTINGS_PUT of pmr keys; scans stopped on a busy channel */
int rad_fmt_mode, rad_fmt_ct = 8, rad_fmt_dcs, rad_fmt_inv;   /* MENU > Receiver (FM tone rows): 0 OFF 1 TONE 2 TSQL 3 DTCS; ICOM tone index (88.5 Hz); DTCS index; polarity */
static struct { uint32_t hz; int mode, fil, sql, ok; } before;
static uint32_t t_ch, m_ch;                 /* the last channel change (the scan's dwell), rad_meter_n then */
static char sent_tx[8], sent_rx[8];

uint32_t pmr_hz_of(int ch) { return PMR_F1 + (uint32_t)(ch - 1) * PMR_STEP; }
int pmr_channel_of(uint32_t hz) { for (int c = 1; c <= PMR_NCH; c++) if (hz == pmr_hz_of(c)) return c; return 0; }

/* ---- tone tokens (the RT-core's txtone / rxtone syntax, rtcore/tone.c) */
static void dcs_tok(char *o, int cap, int code, int inv) { snprintf_(o, cap, "d%d%d%d%c", (code >> 6) & 7, (code >> 3) & 7, code & 7, inv ? 'i' : 'n'); }
static void tone_tok(int idx, char *o, int cap)       /* a channel's tone list index -> token */
{
    if (idx >= 1 && idx <= 38) snprintf_(o, cap, "c%d", pmr_ct[idx - 1]);
    else if (idx >= 39 && idx < PMR_NTONE) { int k = (idx - 39) % 83; dcs_tok(o, cap, pmr_dcs[k], idx >= 39 + 83); }
    else snprintf_(o, cap, "0");
}
static int tone_idx(const char *t)          /* token -> tone list index; -1 = not a PMR tone */
{
    if (t[0] == '0' && !t[1]) return 0;
    if (t[0] == 'c') {
        int v = 0, n = 0;
        for (t++; *t >= '0' && *t <= '9' && n < 5; t++, n++) v = v * 10 + (*t - '0');
        if (*t || !n) return -1;
        for (int i = 0; i < 38; i++) if (pmr_ct[i] == v) return 1 + i;
        return -1;
    }
    if (t[0] == 'd') {
        int v = 0;
        for (int k = 1; k <= 3; k++) { if (t[k] < '0' || t[k] > '7') return -1; v = v * 8 + (t[k] - '0'); }
        if ((t[4] != 'n' && t[4] != 'i') || t[5]) return -1;
        for (int i = 0; i < 83; i++) if (pmr_dcs[i] == v) return 39 + i + (t[4] == 'i' ? 83 : 0);
    }
    return -1;
}
void pmr_tone_text(int idx, char *o, int cap)         /* "CTCSS 11 (97.4 Hz)", "DCS 023N", "no tone" */
{
    if (idx >= 1 && idx <= 38) snprintf_(o, cap, "CTCSS %d (%d.%d Hz)", idx, pmr_ct[idx - 1] / 10, pmr_ct[idx - 1] % 10);
    else if (idx >= 39 && idx < PMR_NTONE) { int k = (idx - 39) % 83, c = pmr_dcs[k]; snprintf_(o, cap, "DCS %d%d%d%c", (c >> 6) & 7, (c >> 3) & 7, c & 7, idx >= 39 + 83 ? 'I' : 'N'); }
    else snprintf_(o, cap, "no tone");
}

/* ---- the RT-core keys */
static void put_kv(const char *kv)
{
    char b[O705_SETTING_MAX];
    memset(b, 0, sizeof b); snprintf_(b, (int)sizeof b, "%s", kv);
    app_cmd(O705_MSG_SETTINGS_PUT, b, sizeof b, 0);
}
static void tones_send(const char *tx, const char *rx)  /* txtone / rxtone, each only when it changed */
{
    char kv[24];
    if (!streq(tx, sent_tx)) { snprintf_(kv, sizeof kv, "txtone=%s", tx); put_kv(kv); snprintf_(sent_tx, sizeof sent_tx, "%s", tx); }
    if (!streq(rx, sent_rx)) {
        snprintf_(kv, sizeof kv, "rxtone=%s", rx); put_kv(kv); snprintf_(sent_rx, sizeof sent_rx, "%s", rx);   /* (20261225: no "not available yet" message any more - IF-DSP 27A has the tone squelch, rx.c RX_TONE_DSP 1) */
    }
}
void rad_fmt_apply(void)                    /* MENU > Receiver (FM tone rows) -> txtone / rxtone (not while the PMR screen is shown) */
{
    char t[8];
    if (pmr_on) return;
    if (rad_fmt_mode == 3) dcs_tok(t, sizeof t, icom_dcs[rad_fmt_dcs % 104], rad_fmt_inv);
    else snprintf_(t, sizeof t, "c%d", icom_ct[rad_fmt_ct % 50]);
    tones_send(rad_fmt_mode ? t : "0", rad_fmt_mode >= 2 ? t : "0");
}
int rad_fmt_n(int what) { return what == 0 ? 4 : what == 1 ? 50 : what == 2 ? 104 : 2; }
void rad_fmt_label(int what, int v, char *o, int cap)  /* MENU > Receiver (FM tone rows) value texts */
{
    static const char *const m[4] = { "OFF", "TONE (encode)", "TSQL (encode + decode)", "DTCS" };
    if (what == 0) snprintf_(o, cap, "%s", m[v & 3]);
    else if (what == 1) snprintf_(o, cap, "%d.%d Hz", icom_ct[v % 50] / 10, icom_ct[v % 50] % 10);
    else if (what == 2) { int c = icom_dcs[v % 104]; snprintf_(o, cap, "%d%d%d", (c >> 6) & 7, (c >> 3) & 7, c & 7); }
    else snprintf_(o, cap, "%s", v ? "inverted (I)" : "normal (N)");
}
int rad_fmt_line(const char *k, char *o, int cap)     /* the stored form of fmtmode / fmtone / fmdcs / fmdcsp (menu.c line_of); 0 = not ours */
{
    if (streq(k, "fmtmode")) return snprintf_(o, cap, "fmtmode=%d", rad_fmt_mode);
    if (streq(k, "fmtone")) return snprintf_(o, cap, "fmtone=%d", icom_ct[rad_fmt_ct % 50]);
    if (streq(k, "fmdcs")) { int c = icom_dcs[rad_fmt_dcs % 104]; return snprintf_(o, cap, "fmdcs=%d%d%d", (c >> 6) & 7, (c >> 3) & 7, c & 7); }
    if (streq(k, "fmdcsp")) return snprintf_(o, cap, "fmdcsp=%c", rad_fmt_inv ? 'i' : 'n');
    return 0;
}

/* ---- the PMR state */
static void store_tones(void)
{
    char kv[O705_SETTING_MAX]; int n = snprintf_(kv, (int)sizeof kv, "pmrtones=");
    for (int c = 0; c < PMR_NCH && n < (int)sizeof kv - 8; c++) { if (c) kv[n++] = ','; tone_tok(pmr_tone[c], kv + n, (int)sizeof kv - n); while (kv[n]) n++; }
    put_kv(kv); pmr_puts++;
}
static void store_int(const char *k, int v) { char kv[24]; snprintf_(kv, sizeof kv, "%s=%d", k, v); put_kv(kv); pmr_puts++; }
static void apply_tone(void)
{
    char t[8];
    tone_tok(pmr_tone[pmr_ch - 1], t, sizeof t);
    tones_send(t, t);                       /* the channel's tone both ways (TSQL behaviour, as PMR radios) */
}
static void go_channel(int ch, int store)
{
    pmr_ch = (ch - 1 + PMR_NCH * 4) % PMR_NCH + 1;
    rad_set_freq(pmr_hz_of(pmr_ch));
    apply_tone();
    t_ch = ms_now(); m_ch = rad_meter_n;
    if (store) store_int("pmrch", pmr_ch);
    rad_ui_mark();
}
void pmr_step(int d)                        /* the main dial / MULTI on the PMR screen: the next / previous channel */
{
    if (!d || rad_tx_st == 2) return;
    if (pmr_scan) { pmr_scan = 0; rad_say("SCAN off"); }
    go_channel(pmr_ch + d, 1);
}
static void tone_step(int d, int group)
{
    int t = pmr_tone[pmr_ch - 1];
    char x[24];
    if (group && d > 0) t = t == 0 ? 1 : t <= 38 ? 39 : t < 39 + 83 ? 39 + 83 : 0;     /* TONE+ held: OFF -> CTCSS 1 -> DCS 023N -> DCS 023I -> OFF */
    else if (group) t = t == 0 ? 39 + 83 : t <= 38 ? 0 : t < 39 + 83 ? 1 : 39;         /* TONE- held: the other way */
    else t = (t + d + PMR_NTONE) % PMR_NTONE;
    pmr_tone[pmr_ch - 1] = (uint8_t)t;
    apply_tone(); store_tones();
    pmr_tone_text(t, x, sizeof x); rad_say("CH %d: %s", pmr_ch, x);
}
static void sql_next(void)
{
    static const uint8_t pre[6] = { 0, 10, 20, 40, 60, 90 };
    int k = 0;
    while (k < 6 && pre[k] <= pmr_sql) k++;
    pmr_sql = pre[k % 6];
    rad_set_sql(pmr_sql); store_int("pmrsql", pmr_sql);
    rad_say("PMR squelch %d%s", pmr_sql, pmr_sql ? "" : " (open)");
}
static int busy(void) { return rad_on && rad_sq_open && (!rad_tsql || rad_tone_ok); }
void pmr_scan_key(void)
{
    if (rad_tx_st == 2) return;
    pmr_scan = !pmr_scan;
    if (pmr_scan) { if (!pmr_sql) rad_say("SCAN: squelch 0 = every channel busy (SQL)"); else rad_say("SCAN on"); go_channel(pmr_ch + 1, 0); }
    else { rad_say("SCAN off"); store_int("pmrch", pmr_ch); }
    rad_ui_mark();
}
void pmr_poll(uint32_t t)
{
    if (!pmr_on || !pmr_scan) return;
    if (rad_tx_st == 2) { pmr_scan = 0; return; }
    if (t - t_ch < PMR_DWELL || rad_meter_n - m_ch < 3u) return;   /* (at least 2 readings of this channel, the 3rd EV_METER after the change: the squelch decided on it) */
    if (busy()) { pmr_scan = 0; pmr_scan_stops++; rad_say("SCAN stopped: CH %d busy", pmr_ch); store_int("pmrch", pmr_ch); rad_ui_mark(); return; }
    go_channel(pmr_ch + 1, 0);
}
void pmr_screen(int from, int to)           /* ui_go: entering / leaving SC_PMR */
{
    if (to == SC_PMR && from != SC_PMR) {
        if (!before.ok) {                                          /* (back from the MENU: the state of before the PMR screen stays) */ before.hz = rad_hz; before.mode = rad_mode; before.fil = rad_fil; before.sql = rad_sql; before.ok = 1; }
        pmr_on = 1; pmr_scan = 0;
        rad_mode_fil(MIF_FM, 2);            /* FM narrow: FIL2, the FM-N deviation of the RT-core's FM code 0B */
        fmr_send();                         /* 20261225: no repeater duplex / reverse on the PMR channels (fmrep.c: simplex while pmr_on) */
        rad_set_sql(pmr_sql);
        go_channel(pmr_ch, 0);
        rad_say("PMR446 CH %d - RX only (TX blocked)", pmr_ch);
    } else if (from == SC_PMR && to != SC_PMR && !ui_sheet(to) && to != SC_MENU && to != SC_GROUP && to != SC_EDIT && to != SC_CHOICE) {
        pmr_on = 0; pmr_scan = 0;
        store_int("pmrch", pmr_ch);
        if (before.ok) { rad_mode_fil(before.mode, before.fil); rad_set_freq(before.hz); rad_set_sql(before.sql); before.ok = 0; }
        rad_fmt_apply();                    /* the FM tones of the normal screens back */
        fmr_send();                         /* 20261225: the duplex of the normal screens back */
    }
}
void pmr_request(void)                      /* menu.c set_request_all: the stored PMR keys */
{
    static const char *const k[3] = { "pmrch", "pmrtones", "pmrsql" };
    for (int i = 0; i < 3; i++) { struct o705_setting s; memset(&s, 0, sizeof s); snprintf_(s.kv, (int)sizeof s.kv, "%s", k[i]); app_cmd(O705_MSG_SETTINGS_GET, &s, sizeof s, 0); }
}
static int num_of(const char *v, int lo, int hi, int *x)
{
    int n = 0, c = 0;
    for (; *v >= '0' && *v <= '9' && c < 6; v++, c++) n = n * 10 + (*v - '0');
    if (*v || !c || n < lo || n > hi) return 0;
    *x = n; return 1;
}
int pmr_load_key(const char *k, const char *v)        /* EV_SETTING of pmrch / pmrtones / pmrsql / fmtmode / fmtone / fmdcs / fmdcsp: 1 = taken */
{
    int x;
    if (streq(k, "pmrch")) { if (num_of(v, 1, PMR_NCH, &x)) { pmr_ch = x; if (pmr_on) go_channel(x, 0); } return 1; }
    if (streq(k, "pmrsql")) { if (num_of(v, 0, 255, &x)) { pmr_sql = x; if (pmr_on) rad_set_sql(x); } return 1; }
    if (streq(k, "pmrtones")) {
        char t[8]; int c = 0;
        while (*v && c < PMR_NCH) {
            int n = 0, i;
            while (*v && *v != ',' && n < 7) t[n++] = *v++;
            t[n] = 0; if (*v == ',') v++;
            i = tone_idx(t); pmr_tone[c++] = (uint8_t)(i < 0 ? 0 : i);
        }
        if (pmr_on) apply_tone();
        return 1;
    }
    if (streq(k, "fmtmode")) { if (num_of(v, 0, 3, &x)) rad_fmt_mode = x; rad_fmt_apply(); return 1; }
    if (streq(k, "fmtone")) { if (num_of(v, 0, 9999, &x)) for (int i = 0; i < 50; i++) if (icom_ct[i] == x) rad_fmt_ct = i; rad_fmt_apply(); return 1; }
    if (streq(k, "fmdcs")) {
        int c = 0, ok = 1;
        for (int i = 0; i < 3; i++) { if (v[i] < '0' || v[i] > '7') ok = 0; else c = c * 8 + (v[i] - '0'); }
        if (ok && !v[3]) for (int i = 0; i < 104; i++) if (icom_dcs[i] == c) rad_fmt_dcs = i;
        rad_fmt_apply(); return 1;
    }
    if (streq(k, "fmdcsp")) { rad_fmt_inv = v[0] == 'i'; rad_fmt_apply(); return 1; }
    return 0;
}

/* ---- the screen's binds (bind=pmr:N) and actions (tap=pmr:N) */
int pmr_bind(int arg, char *o, int cap)
{
    char t[28];
    switch (arg) {
    case 0: snprintf_(o, cap, "CH %d", pmr_ch); return 1;
    case 1: { uint32_t f = pmr_hz_of(pmr_ch); snprintf_(o, cap, "%u.%05u MHz", f / 1000000u, f % 1000000u / 10u); } return 0;
    case 2: pmr_tone_text(pmr_tone[pmr_ch - 1], o, cap); return pmr_tone[pmr_ch - 1] != 0;
    case 3: if (rad_tx_st == 2) { snprintf_(o, cap, "TX"); return 2; }                       /* state 2 TX (red), 1 BUSY, 0 RX */
            if (busy()) { snprintf_(o, cap, "BUSY"); return 1; }
            snprintf_(o, cap, rad_tsql ? "RX TSQL" : "RX"); return 0;
    case 4: snprintf_(o, cap, "SQL %d", rad_sql); return 0;
    case 5: snprintf_(o, cap, "%s", pmr_scan ? "SCAN ON" : "SCAN"); return pmr_scan;
    case 6: if (rad_tx_st == 2 && (rad_tx_flags & O705_TXF_PMR)) snprintf_(o, cap, "TX 0.5 W max - NOT legal with this radio in the EU");
            else snprintf_(o, cap, "%s", rad_txpmr ? "PMR446 TX unlocked (0.5 W max) - not legal with this radio in the EU"
                                                   : "RX only: TX blocked (licence-free PMR446 = type-approved handhelds)"); return rad_txpmr;
    case 7: pmr_tone_text(pmr_tone[pmr_ch - 1], t, sizeof t); snprintf_(o, cap, "TONE|%s", t); return 0;
    default: o[0] = 0; return 0;
    }
}
int pmr_action(int arg, int is_long)
{
    switch (arg) {
    case 0: if (ui_sheet(ui_cur)) ui_action(A_BACK, 0, 0); ui_go(SC_PMR); return 1;    /* the MODE sheet's PMR tile */
    case 1: pmr_step(-1); return 1;
    case 2: pmr_step(1); return 1;
    case 3: tone_step(-1, is_long); return 1;
    case 4: tone_step(1, is_long); return 1;
    case 5: pmr_scan_key(); return 1;
    case 6: sql_next(); return 1;
    }
    return 0;
}

/* ---- 20261225 (issue #8, app/fmrep.c): the tone tables for the memory channels and the tone scan */
int rad_fmt_ct_of(int dhz) { for (int i = 0; i < 50; i++) if (icom_ct[i] == dhz) return i; return -1; }      /* Hz x 10 -> ICOM index, -1 none */
int rad_fmt_ct_dhz(int i) { return icom_ct[(i < 0 ? 0 : i) % 50]; }
int rad_fmt_dcs_of(int code) { for (int i = 0; i < 104; i++) if (icom_dcs[i] == code) return i; return -1; } /* 9-bit code -> index */
int rad_fmt_dcs_code(int i) { return icom_dcs[(i < 0 ? 0 : i) % 104]; }
void rad_fmt_rx_probe(const char *tok) { tones_send(sent_tx, tok); }   /* the tone scan: a receive tone of its own (the transmit tone stays) */
void rad_fmt_resend(void) { sent_rx[0] = 1; sent_rx[1] = 0; rad_fmt_apply(); }   /* (after the scan: the MENU's receive tone again) */
