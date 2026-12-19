/* open705 product firmware - the DIGI screen (docs/M3_PLAN.md WP1 UI): the decoders of main/firmware/dg (dg.h) on the operator UI.
 *
 * Layout ui/DIGI.LAY: a header (mode, dial, decoder state, UTC + its source), the decode list (W_DECO, newest at the bottom, the
 * WSJT-X columns UTC / dB / DT / Hz / message), a waterfall strip (W_WFALL, 0..4 kHz of the audio pass band, rows from
 * dg_wf_take) and the keys BACK MODE BAND CLR TIME MENU. Entry: M.SCOPE held (input.c) or `tap=screen:DIGI` in any layout.
 * Entering starts the decoder (FT8 by default, the last mode otherwise) with USB-D (20261218: the data profile) and the mode's standard dial on the band shown;
 * MODE = the next mode (FT8 FT4 WSPR JT4 PI4 Q65 CW; CW in CW mode, owner 2026-12-16), BAND = the next band that has a dial for the mode (held: the previous one),
 * Q65 (2026-12-18): the header's mode label shows the period and submode ("Q65-60A"); tapped = the next submode the library
 * decodes at that period (15 s: A..C, 30 s: A..D, 60 s: A..E), held = the next period (15 -> 30 -> 60 s; the submode kept, or the
 * period's highest); the choice is stored (settings key dgq65 = "60A", asked for at the first DIGI entry) and the decoder restarts
 * on it. In the other modes the label is the MODE key (tapped or held = the next mode).
 * CLR = the list emptied, TIME = the time and its source on the message line. Leaving to a home screen or SCOPE stops the decoder;
 * the overlays (MENU, BAND, ...) keep it running. Nothing here touches the RT-core except through radio.c / the API.
 * 20261218: + RTTY, NAVTEX, ACARS, PSK, SSTV, WEFAX (dg/dgx.h, docs/API.md 23): in the paged picker; RTTY / NAVTEX / PSK choices on the header
 * label; NAVTEX / ACARS / WEFAX step through their channel lists with BAND; SSTV / WEFAX show their picture on DGIMG.LAY (the label
 * switches between it and the line list). */
#include "app.h"
#include "ui.h"
#include "dg.h"

#define NL 24                               /* lines kept (the list shows the newest rows= of them) */
#define WFH 64                              /* waterfall rows kept (the strip's height at most) */
static struct dg_line lines[NL];
static int nl;                              /* lines held (oldest first) */
static uint32_t last_seq, clears;
static uint8_t wf[WFH][256];
static int wf_head, wf_n;
static uint32_t wf_rows;
static int dg_mode_cur = DG_FT8;            /* FT8 = the default profile (owner 2026-12-08) */
int dgv_q65 = 0x00;                         /* Q65 dg_start sub: (period << 4) | submode (dg.h); default Q65-60A (6 m / 2 m) */
int dgv_cweng;                              /* 20261218 (tools/cwnn): CW engine 0 = neural (default), 1 = classic; settings key dgcw = "neural" / "classic" */
uint32_t dgv_cw_puts;                       /* (tests) SETTINGS_PUT dgcw sent */
static int q65_asked;                       /* SETTINGS_GET dgq65 sent */
uint32_t dgv_q65_puts;                      /* (tests) SETTINGS_PUT dgq65 sent */
int dgv_running;                            /* (tests) */
uint32_t dgv_lines_taken, dgv_wf_taken;     /* (tests) */

int dgv_js8;                                /* JS8 dg_start sub (20261218 group 3): 0 Normal, 1 Fast, 2 Turbo, 3 Slow; the header label tapped = next */
static const char *const js8_sub[4] = { "Normal", "Fast", "Turbo", "Slow" };
static const char *const mname[DG_NMODES] = { "OFF", "FT8", "FT4", "WSPR", "JT4", "PI4", "Q65", "CW", "OLIVIA", "CONTESTIA", "MFSK", "DSC", "POCSAG", "AX.25",
                                              "RTTY", "NAVTEX", "ACARS", "PSK31", "SSTV", "WEFAX", "JS8", "JTTY", "SELCAL", "ALE" };
/* 20261218 (decoders agent 2): the continuous decoders' submodes (dg.h): the header label tapped = the next one, held = the previous */
static uint8_t dgv_sub[DG_NMODES];
static const char *const oli_sub[5] = { "8/250", "16/500", "32/1000", "8/500", "16/1000" }, *const mfsk_sub[2] = { "16", "32" };
static int nsubs(int m) { return m == DG_OLIVIA || m == DG_CONTESTIA ? 5 : m == DG_MFSK || m == DG_DSC ? 2 : 0; }
static int dsc_k;                           /* DSC: the calling frequency in use (dg_dec_dial), BAND = the next */
/* 20261218 (decoders agent 1): the own stream decoders (dgx.h) and their choices */
static int is_img(int m) { return m == DG_SSTV || m == DG_WEFAX; }
int dgv_rtty = 0;                                 /* RTTY dg_start sub: profile 0..3 (45.45/170, 50/170, 50/850, 75/170) | 8 reverse */
int dgv_navtex = 0;                               /* NAVTEX sub: 0 NAVTEX, 1 SITOR-B text only */
int dgv_psk = 0;                                  /* PSK sub: 0 PSK31, 1 PSK63, 2 PSK125 */
static const char *const psk_rate[3] = { "31", "63", "125" };
static int dg_chan;                               /* NAVTEX / ACARS / WEFAX: the channel in use (dg_chan_dial) */
static int is_chan(int m) { return m == DG_NAVTEX || m == DG_ACARS || m == DG_WEFAX; }
static int sub_of(int m) { return m == DG_Q65 ? dgv_q65 : m == DG_RTTY ? dgv_rtty : m == DG_NAVTEX ? dgv_navtex : m == DG_PSK31 ? dgv_psk : m == DG_JS8 ? dgv_js8 : m == DG_CW ? (dgv_cweng ? DG_CW_CLASSIC : DG_CW_NEURAL) :
                                  m == DG_SSTV ? (rad_mode == MIF_LSB ? DG_SSTV_LSB : 0) : DG_IS_X(m) ? 0 : dgv_sub[m]; }   /* (SSTV below 10 MHz: LSB; Olivia etc.: dgv_sub) */
static uint32_t chan_hz(int m, int i) { uint32_t c = dg_chan_dial(m, i); return !c ? 0 : m == DG_NAVTEX ? dg_navtex_dial(c) : m == DG_WEFAX ? dg_wefax_dial(c) : c; }
static void sub_text(char *o, int cap, int m)     /* the header label of a decoder with its choice */
{
    static const char *const rp[4] = { "45", "50", "50W", "75" };
    if (m == DG_MFSK) snprintf_(o, cap, "MFSK%s", mfsk_sub[dgv_sub[m] & 1]);
    else if (m == DG_DSC) snprintf_(o, cap, "DSC %s", dgv_sub[m] ? "VHF CH70" : "MF/HF");
    else if (nsubs(m)) snprintf_(o, cap, "%s %s", m == DG_OLIVIA ? "OLIVIA" : "CONTESTIA", oli_sub[dgv_sub[m] % 5]);
    else if (m == DG_RTTY) snprintf_(o, cap, "RTTY-%s%s", rp[dgv_rtty & 3], dgv_rtty & 8 ? "R" : "");
    else if (m == DG_NAVTEX) snprintf_(o, cap, "%s", dgv_navtex ? "SITOR-B" : "NAVTEX");
    else if (m == DG_PSK31) snprintf_(o, cap, "PSK%s", psk_rate[dgv_psk % 3]);
    else if (m == DG_JS8) snprintf_(o, cap, "JS8-%s", js8_sub[dgv_js8 & 3]);
    else snprintf_(o, cap, "%s", mname[m]);
}
int dgv_ntiles(void) { return DG_NMODES - DG_FT8; }
static int fm_mode(int m) { return m == DG_POCSAG || m == DG_AX25 || (m == DG_DSC && dgv_sub[DG_DSC]); }   /* (the decoders of an FM channel's IQ: the radio in FM) */
static uint32_t h32(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static int q65_per(int sub) { int p = (sub >> 4) & 3; return p == 1 ? 15 : p == 2 ? 30 : 60; }
static void q65_text(char *o, int cap, int sub) { snprintf_(o, cap, "%d%c", q65_per(sub), 'A' + (sub & 7)); }   /* "60A" */
static int q65_parse(const char *v)         /* "60A" / "30b" / "15C" -> sub; -1 = not a choice the library decodes */
{
    int p, m, sub;
    if (!v[0] || !v[1] || !v[2] || v[3]) return -1;
    p = (v[0] - '0') * 10 + (v[1] - '0'); m = (v[2] | 0x20) - 'a';
    if (m < 0 || m > 4 || (p != 15 && p != 30 && p != 60)) return -1;
    sub = (p == 15 ? 0x10 : p == 30 ? 0x20 : 0x00) | m;
    return dg_q65_ok(sub) ? sub : -1;
}

static uint32_t dgv_t_start;               /* 20261219: when the decoder was started (B_DG_INFO: a wait is reported after 3 s) */
uint64_t dgv_dial;                          /* 20261218v30: the dial given to the decoders: the RF of an active transverter band (rad_disp_hz), so the spots carry it */
static void take(void)
{
    struct dg_line b[8]; int n;
    if (dgv_running && rad_disp_hz() != dgv_dial) { dgv_dial = rad_disp_hz(); dg_set_dial(dgv_dial); }    /* (rf_hz = dial + audio: every tune) */
    while ((n = dg_lines(b, 8, last_seq)) > 0) {
        if (b[n - 1].seq <= last_seq) break;                       /* (v21) no progress: never loop on a bad ring slot */
        for (int i = 0; i < n; i++) {
            if (nl == NL) { for (int k = 1; k < NL; k++) lines[k - 1] = lines[k]; nl--; }
            lines[nl++] = b[i]; last_seq = b[i].seq; dgv_lines_taken++;
        }
    }
    {                                                               /* (20261218) a finished SSTV / WEFAX picture: said once */
        static uint32_t said_seq; struct dg_image im;
        if (dg_image(&im) && im.done && im.seq != said_seq) { said_seq = im.seq; rad_say("%s picture complete (%u rows): saved to \\OPEN705\\IMG\\ when a card is in", im.title, im.rows); }
    }
    while (dg_wf_take(wf[(wf_head + 1) % WFH])) { wf_head = (wf_head + 1) % WFH; if (wf_n < WFH) wf_n++; wf_rows++; dgv_wf_taken++; }
}

static int band_row(void) { return rad_band_of(rad_hz); }
static void tune_dial(int mode, int row)
{
    uint32_t d = dg_dec_dial(mode, dgv_sub[mode], 0) ? dg_dec_dial(mode, dgv_sub[mode], dsc_k) : row >= 0 ? dg_band_dial(mode, row) : 0;   /* (DSC, AX.25: the list of dg_dec_dial) */
    if (d) rad_set_freq(d);
}
static void run(void)                       /* the decoder on the dial as it is */
{
    dgv_running = dg_start(dg_mode_cur, sub_of(dg_mode_cur)) == 0;    /* (Q65: the chosen period / submode; Olivia etc.: dgv_sub; RTTY: the profile; NAVTEX / SITOR-B) */
    if (dgv_running) { dgv_dial = rad_disp_hz(); dg_set_dial(dgv_dial); dgv_t_start = api_time_ms(); }
    if (!dgv_running) rad_say("%s decoder: not started", mname[dg_mode_cur]);
}
static void start(void)
{
    rad_mode_set(dg_mode_cur == DG_CW ? MIF_CW : fm_mode(dg_mode_cur) ? MIF_FM : dg_mode_cur == DG_ACARS ? MIF_AM : MIF_USBD);   /* (owner 2026-12-16: CW in the MODE cycle; CW keeps the dial; 20261218: USB-D = the data profile, FIL1; DSC VHF: FM; ACARS: AM) */
    if (is_chan(dg_mode_cur)) {                                     /* (20261218) NAVTEX / ACARS / WEFAX: a channel of the list, the one in use if the dial is on one */
        int k;
        for (k = 0; chan_hz(dg_mode_cur, k) && chan_hz(dg_mode_cur, k) != rad_hz; k++) { }
        dg_chan = chan_hz(dg_mode_cur, k) ? k : 0;
        rad_set_freq(chan_hz(dg_mode_cur, dg_chan));
    } else tune_dial(dg_mode_cur, band_row() >= 0 ? band_row() : 4);   /* (off band: 40 m) */
    if (dg_mode_cur == DG_SSTV && dg_sstv_lsb(rad_hz)) rad_mode_set(MIF_LSB);   /* (SSTV on 80 / 40 m: LSB by custom) */
    run();
}
/* the Q65 choice (2026-12-18): tap = submode, hold = period; only what dg_q65_ok() takes */
static int q65_next_sub(int sub)
{
    int s = (sub & 0x30) | ((sub & 7) + 1);
    return dg_q65_ok(s) ? s : sub & 0x30;                           /* after the period's last submode: A */
}
static int q65_next_per(int sub)
{
    static const int nxt[3] = { 0x10, 0x20, 0x00 };                 /* period field 0 = 60 s -> 15 s, 1 = 15 s -> 30 s, 2 = 30 s -> 60 s */
    int s = nxt[((sub >> 4) & 3) % 3] | (sub & 7);
    while ((s & 7) && !dg_q65_ok(s)) s--;                           /* (60E -> 15C: the period's highest submode) */
    return s;
}
static void q65_set(int sub, int store)
{
    char t[8];
    if (!dg_q65_ok(sub)) return;
    dgv_q65 = sub;
    q65_text(t, sizeof t, sub);
    if (store) {
        char kv[O705_SETTING_MAX];
        memset(kv, 0, sizeof kv);
        snprintf_(kv, (int)sizeof kv, "dgq65=%s", t);
        if (app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0) == 0) dgv_q65_puts++;
    }
    if (dg_mode_cur == DG_Q65 && (dgv_running || store)) {          /* the decoder on the new period / submode, the dial kept */
        if (dgv_running) dg_stop();
        dgv_running = 0; run();
    }
    if (store) rad_say("Q65-%s (tap: submode, hold: period 15 / 30 / 60 s)", t);
    rad_ui_mark();
}
/* the DIGI screen's stored keys ("dgq65" = "60A"): 1 = taken (menu.c set_load_key, the EV_SETTING answers: the choice comes back
 * after a restart at the first DIGI entry) */
/* 20261218 (tools/cwnn): the CW engine (0 neural, 1 classic): stored as dgcw, the decoder restarted on it when it runs */
static void cw_set(int e, int store)
{
    dgv_cweng = e ? 1 : 0;
    if (store) {
        char kv[O705_SETTING_MAX];
        memset(kv, 0, sizeof kv);
        snprintf_(kv, (int)sizeof kv, "dgcw=%s", dgv_cweng ? "classic" : "neural");
        if (app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0) == 0) dgv_cw_puts++;
    }
    if (dg_mode_cur == DG_CW && dgv_running) { dg_stop(); dgv_running = 0; run(); }
    if (store) rad_say("CW decoder: %s", dgv_cweng ? "classic" : "neural");
    rad_ui_mark();
}
int dgv_load_key(const char *k, const char *v)
{
    int sub;
    if (streq(k, "dgcw")) { int e = streq(v, "classic"); if (e != dgv_cweng) cw_set(e, 0); return 1; }
    if (!streq(k, "dgq65") || (sub = q65_parse(v)) < 0) return 0;
    if (sub != dgv_q65) q65_set(sub, 0);
    return 1;
}

void dgv_screen(int from, int to)
{
    if (to == SC_DIGI && !q65_asked) {             /* the stored Q65 choice (EV_SETTING -> set_load_key -> dgv_load_key) */
        struct o705_setting s;
        memset(&s, 0, sizeof s);
        snprintf_(s.kv, (int)sizeof s.kv, "dgq65");
        q65_asked = app_cmd(O705_MSG_SETTINGS_GET, &s, sizeof s, 0) == 0;
        memset(&s, 0, sizeof s);
        snprintf_(s.kv, (int)sizeof s.kv, "dgcw");                  /* (tools/cwnn) the stored CW engine */
        app_cmd(O705_MSG_SETTINGS_GET, &s, sizeof s, 0);
    }
    if ((to == SC_DIGI || to == SC_DGIMG) && !dgv_running) start();
    else if (from == SC_DIGI || dgv_running) {
        if (dgv_running && (to == SC_MAIN || to == SC_ANALOG || to == SC_DUAL || to == SC_SCOPE)) { dg_stop(); dgv_running = 0; }
    }
}

/* v27 (owner 2026-12-18: holding the decoder key in Q65 = pick Q65-30D, 60E ... directly): the DGSUB picker, rows by period */
static const uint8_t q65_tab[12] = { 0x10, 0x11, 0x12, 0x20, 0x21, 0x22, 0x23, 0x00, 0x01, 0x02, 0x03, 0x04 };   /* 15A-C 30A-D 60A-E */
int dgv_sub_index(void) { for (int i = 0; i < 12; i++) if (q65_tab[i] == dgv_q65) return i; return 7; }
int dgv_mode_index(void) { return dg_mode_cur >= DG_FT8 && dg_mode_cur < DG_NMODES ? dg_mode_cur - DG_FT8 : 0; }
static void restart(void) { if (dgv_running) dg_stop(); dgv_running = 0; run(); rad_ui_mark(); }
int dgv_action(int a, int arg)
{
    switch (a) {
    case A_DG_MODE:                         /* arg 0: MODE key; 1 / 2: the header label tapped / held (Q65: submode / period; JS8: next submode) */
        if (dg_mode_cur == DG_Q65 && (arg == 1 || arg == 2)) { q65_set(arg == 1 ? q65_next_sub(dgv_q65) : q65_next_per(dgv_q65), 1); return 1; }
        if (dg_mode_cur == DG_CW && arg == 2) { cw_set(!dgv_cweng, 1); return 1; }    /* (tools/cwnn) the label held: neural <-> classic (tapped: the picker) */
        if (dg_mode_cur == DG_JS8 && (arg == 1 || arg == 2)) {          /* (20261218 group 3) Normal -> Fast -> Turbo -> Slow, the dial kept */
            dgv_js8 = (dgv_js8 + 1) & 3;
            if (dgv_running) { dg_stop(); dgv_running = 0; run(); }
            rad_say("JS8 %s (tap: the next submode)", js8_sub[dgv_js8]);
            rad_ui_mark();
            return 1;
        }
        if (arg == 3 && dg_mode_cur == DG_Q65) { ui_action(A_SHEET, SC_DGSUB, 0); return 1; }   /* v27: the key held in Q65 = the submode picker */
        if (nsubs(dg_mode_cur) && (arg == 1 || arg == 2)) {        /* 20261218: Olivia / Contestia / MFSK: tap = the next submode, hold = the previous */
            int n = nsubs(dg_mode_cur); char t[24];
            dgv_sub[dg_mode_cur] = (uint8_t)((dgv_sub[dg_mode_cur] + (arg == 1 ? 1 : n - 1)) % n);
            if (dg_mode_cur == DG_DSC) { dsc_k = 0; if (dgv_running) dg_stop(); dgv_running = 0; start(); }   /* (DSC MF/HF <-> VHF: the mode and the dial too) */
            else if (dgv_running) { dg_stop(); dgv_running = 0; run(); }
            sub_text(t, sizeof t, dg_mode_cur); rad_say("%s (tap: next submode, hold: previous)", t);
            rad_ui_mark();
            return 1;
        }
        if (dg_mode_cur == DG_RTTY && (arg == 1 || arg == 2)) {    /* (20261218) RTTY: tap = the next profile, hold = reverse */
            dgv_rtty = arg == 1 ? (dgv_rtty & 8) | (((dgv_rtty & 3) + 1) & 3) : dgv_rtty ^ 8;
            { char t[16]; sub_text(t, sizeof t, DG_RTTY); rad_say("%s (tap: 45.45/170, 50/170, 50/850, 75/170 Bd/Hz; hold: reverse)", t); }
            restart(); return 1;
        }
        if (is_img(dg_mode_cur) && (arg == 1 || arg == 2)) { ui_go(ui_cur == SC_DGIMG ? SC_DIGI : SC_DGIMG); return 1; }   /* (20261218) the picture view */
        if (dg_mode_cur == DG_PSK31 && (arg == 1 || arg == 2)) { dgv_psk = (dgv_psk + 1) % 3; rad_say("PSK%s (tap: PSK31 / PSK63 / PSK125)", psk_rate[dgv_psk]); restart(); return 1; }
        if (dg_mode_cur == DG_NAVTEX && (arg == 1 || arg == 2)) { dgv_navtex ^= 1; rad_say("%s", dgv_navtex ? "SITOR-B: text only" : "NAVTEX: messages"); restart(); return 1; }
        ui_action(A_SHEET, SC_DGMODE, 0);   /* (owner 2026-12-18: the MODE key opens the decoder picker, as MODE everywhere) */
        return 1;
    case A_DG_PAGE:                         /* 20261218: the picker's next page (rad_sel = its first tile) */
        { int pages = (dgv_ntiles() + DGV_PAGE - 1) / DGV_PAGE; rad_sel = ((rad_sel / DGV_PAGE + 1) % pages) * DGV_PAGE; }
        rad_ui_mark();
        return 1;
    case A_DG_SET:                          /* 20261218: a DGMODE tile (FT8 FT4 WSPR JT4 PI4 Q65 CW OLIVIA CONTESTIA MFSK | DSC POCSAG AX.25 RTTY NAVTEX ACARS PSK SSTV WEFAX, DGV_PAGE a page): that decoder, back to DIGI */
        arg += rad_sel / DGV_PAGE * DGV_PAGE;                       /* (the tile of the page shown) */
        if (arg < 0 || arg >= dgv_ntiles()) return 1;
        if (dg_mode_cur != DG_FT8 + arg) {
            if (dgv_running) dg_stop();
            dgv_running = 0; dg_mode_cur = DG_FT8 + arg; dsc_k = 0;
        }
        rad_sel = arg;
        if (ui_sheet(ui_cur)) ui_action(A_BACK, 0, 0);                 /* (DIGI again: start() runs there) */
        if (ui_cur == SC_DGIMG && !is_img(dg_mode_cur)) ui_go(SC_DIGI);    /* (a text decoder picked on the picture view: the list) */
        if ((ui_cur == SC_DIGI || ui_cur == SC_DGIMG) && !dgv_running) start();
        if (ui_cur == SC_DIGI && is_img(dg_mode_cur)) ui_go(SC_DGIMG);   /* (20261218: SSTV / WEFAX: the picture) */
        rad_ui_mark();
        return 1;
    case A_DG_SUB:                          /* v27: a DGSUB tile (0..11 = 15A..C 30A..D 60A..E): that period / submode, back to DIGI */
        if (arg < 0 || arg > 11 || !dg_q65_ok(q65_tab[arg])) return 1;
        rad_sel = arg;
        if (ui_sheet(ui_cur)) ui_action(A_BACK, 0, 0);
        if (dg_mode_cur != DG_Q65) { if (dgv_running) dg_stop(); dgv_running = 0; dg_mode_cur = DG_Q65; }
        q65_set(q65_tab[arg], 1);                                       /* (stored; the decoder restarts on it when it runs) */
        if (ui_cur == SC_DIGI && !dgv_running) start();
        rad_ui_mark();
        return 1;
    case A_DG_BAND: {
        int r = band_row(), dir = arg < 0 ? -1 : 1;
        if (dg_dec_dial(dg_mode_cur, dgv_sub[dg_mode_cur], 0)) {      /* DSC / AX.25: the next / previous frequency of the list */
            int n = 0;
            while (dg_dec_dial(dg_mode_cur, dgv_sub[dg_mode_cur], n)) n++;
            dsc_k = (dsc_k + (arg < 0 ? n - 1 : 1)) % (n ? n : 1);
            tune_dial(dg_mode_cur, 0); rad_ui_mark(); return 1;
        }
        if (is_chan(dg_mode_cur)) {                              /* (20261218) NAVTEX / ACARS / WEFAX: the next / previous channel */
            int nc = 0;
            while (chan_hz(dg_mode_cur, nc)) nc++;
            if (nc) { if (xvtr_act >= 0) xvtr_activate(-1); dg_chan = (dg_chan + dir + nc) % nc; rad_set_freq(chan_hz(dg_mode_cur, dg_chan)); }   /* (the radio's own frequencies: a TRV band is left) */
            rad_ui_mark();
            return 1;
        }
        for (int k = 0; k < RAD_NBAND; k++) {
            r = r < 0 ? (dir > 0 ? 0 : RAD_NBAND - 1) : (r + dir + RAD_NBAND) % RAD_NBAND;
            if (dg_band_dial(dg_mode_cur, r)) { if (xvtr_act >= 0) xvtr_activate(-1); tune_dial(dg_mode_cur, r); break; }   /* (20261218v30: the radio's own bands only: a TRV band is left) */
        }
        if (dg_mode_cur == DG_SSTV && (rad_mode == MIF_LSB) != dg_sstv_lsb(rad_hz)) {   /* (20261218) SSTV: LSB below 10 MHz, USB-D above */
            rad_mode_set(dg_sstv_lsb(rad_hz) ? MIF_LSB : MIF_USBD);
            if (dgv_running) restart();                                   /* (the decoder's sideband follows) */
        }
        rad_ui_mark();
        return 1; }
    case A_DG_CLR: nl = 0; clears++; if (ui_cur == SC_DGIMG) dg_image_clear(); if (dg_mode_cur == DG_CW) cwv_clear(); rad_ui_mark(); return 1;
    case A_DG_TIME: {
        struct o705_utc u; static const char *const src[8] = { "none", "RTC", "manual", "decodes", "GPS", "NTP", "DCF77", "e-CzasPL" };   /* (20261218: + NTP, DCF77, e-CzasPL) */
        struct dg_status st;
        dg_status(&st);
        if (api_utc_get(&u)) rad_say("UTC %02u:%02u:%02u.%u, source %s, quality %u, decode offset %d ms", u.unix_s / 3600u % 24u, u.unix_s / 60u % 60u, u.unix_s % 60u,
                                     u.ms / 100u, src[u.source < 8 ? u.source : 0], u.quality, st.time_off_ms);
        else rad_say("UTC unknown: MENU > Time (GPS, NTP, DCF77, e-CzasPL) or the decode servo");
        return 1; }
    default: return 0;
    }
}

int dgv_bind(int b, int arg, char *o, int cap)
{
    struct dg_status st; struct o705_utc u;
    (void)arg;
    take();
    switch (b) {
    case B_DGPAGE: {                        /* 20261218: the picker page key: "MORE 1/2" */
        int pages = (dgv_ntiles() + DGV_PAGE - 1) / DGV_PAGE;
        snprintf_(o, cap, "MORE %d/%d", rad_sel / DGV_PAGE + 1, pages);
        return 0; }
    case B_DGTILE: {                        /* 20261218: DGMODE tile arg (of the page shown): "FT8" / "Q65|60A" / "CW|decoder" / "OLIVIA|8/250" / "RTTY|45.45/170"; state 1 in use, 2 selected */
        int i = rad_sel / DGV_PAGE * DGV_PAGE + arg, m = DG_FT8 + i;
        if (arg < 0 || arg >= DGV_PAGE || i >= dgv_ntiles()) { o[0] = 0; return 0; }
        if (m == DG_Q65) { char t[8]; q65_text(t, sizeof t, dgv_q65); snprintf_(o, cap, "Q65|%s", t); }
        else if (m == DG_CW) snprintf_(o, cap, "CW|decoder");
        else if (m == DG_MFSK) snprintf_(o, cap, "MFSK|%s", mfsk_sub[dgv_sub[m] & 1]);
        else if (m == DG_DSC) snprintf_(o, cap, "DSC|%s", dgv_sub[m] ? "VHF 70" : "MF/HF");
        else if (nsubs(m)) snprintf_(o, cap, "%s|%s", m == DG_OLIVIA ? "OLIVIA" : "CONTEST.", oli_sub[dgv_sub[m] % 5]);
        else if (m == DG_RTTY) { static const char *const rp[4] = { "45.45/170", "50/170", "50/850", "75/170" }; snprintf_(o, cap, "RTTY|%s%s", rp[dgv_rtty & 3], dgv_rtty & 8 ? " R" : ""); }
        else if (m == DG_NAVTEX) snprintf_(o, cap, "NAVTEX|%s", dgv_navtex ? "SITOR-B" : "518 kHz");
        else if (m == DG_ACARS) snprintf_(o, cap, "ACARS|VHF AM");
        else if (m == DG_PSK31) snprintf_(o, cap, "PSK|%s", psk_rate[dgv_psk % 3]);
        else if (m == DG_SSTV) snprintf_(o, cap, "SSTV|picture");
        else if (m == DG_WEFAX) snprintf_(o, cap, "WEFAX|weather fax");
        else if (m == DG_JS8) snprintf_(o, cap, "JS8|%s", js8_sub[dgv_js8 & 3]);
        else if (m == DG_JTTY) snprintf_(o, cap, "JTTY|keyboard");
        else if (m == DG_SELCAL) snprintf_(o, cap, "SELCAL|aviation");
        else if (m == DG_ALE) snprintf_(o, cap, "ALE|2G");
        else snprintf_(o, cap, "%s", mname[m]);
        return m == dg_mode_cur ? 1 : i == rad_sel ? 2 : 0; }
    case B_DGSUB: {                         /* v27: DGSUB tile arg: "Q65|30D"; state 1 in use, 2 selected; a choice the library refuses: "-" */
        char t[8];
        if (arg < 0 || arg > 11) return 0;
        if (!dg_q65_ok(q65_tab[arg])) { snprintf_(o, cap, "-"); return 0; }
        q65_text(t, sizeof t, q65_tab[arg]);
        snprintf_(o, cap, "Q65|%s", t);
        return q65_tab[arg] == dgv_q65 && dg_mode_cur == DG_Q65 ? 1 : arg == rad_sel ? 2 : 0; }
    case B_DG_MODE:
        if (dg_mode_cur == DG_Q65) { char t[8]; q65_text(t, sizeof t, dgv_q65); snprintf_(o, cap, "Q65-%s", t); }
        else if (dg_mode_cur == DG_CW && dgv_cweng) snprintf_(o, cap, "CW classic");
        else sub_text(o, cap, dg_mode_cur);                         /* (20261218: "OLIVIA 8/250", "MFSK16", "RTTY-45", "PSK63") */
        return dgv_running;
    case B_DG_FREQ: {                       /* the dial and the mode; "(not USB)" etc. when the receiver is not in the decoder's mode; "TRV" on a transverter band (20261218v30: its RF) */
        char f[24]; int ok = dg_mode_cur == DG_ACARS ? rad_mode == MIF_AM : dg_mode_cur == DG_CW ? rad_mode == MIF_CW :
                             dg_mode_cur == DG_SSTV && rad_mode == MIF_LSB ? 1 : MIF_SSB_USB(rad_mode);
        rad_freq_text64(rad_disp_hz(), f, sizeof f);
        snprintf_(o, cap, "%s %s", f, xvtr_act >= 0 ? "TRV" : ok ? rad_mname[rad_mode] : dg_mode_cur == DG_ACARS ? "(not AM)" : dg_mode_cur == DG_CW ? "(not CW)" : "(not USB)");
        return 0; }
    case B_DG_INFO: {                       /* 20261219 (owner): no status counters on the screen (`digi stat` has them) - only what is wrong */
        dg_status(&st);
        o[0] = 0;
        if (!dgv_running) return 0;
        if (st.state == DG_ST_FAULT) snprintf_(o, cap, "decoder fault");
        else if (st.state == DG_ST_WAIT_IQ && api_time_ms() - dgv_t_start > 3000u) snprintf_(o, cap, "no signal path (IQ)");
        else if (st.state == DG_ST_WAIT_TIME && ((dg_mode_cur >= DG_FT8 && dg_mode_cur <= DG_Q65) || dg_mode_cur == DG_JS8) && api_time_ms() - dgv_t_start > 3000u) snprintf_(o, cap, "no time sync");   /* (only the period decoders need UTC: CW and the stream decoders run without it) */
        return o[0] != 0; }
    case B_DG_UTC: {
        static const char *const sc[5] = { "--", "RTC", "MAN", "DEC", "GPS" };
        if (!api_utc_get(&u)) { snprintf_(o, cap, "--:--:-- no time"); return 0; }
        snprintf_(o, cap, "%02u:%02u:%02u %s", u.unix_s / 3600u % 24u, u.unix_s / 60u % 60u, u.unix_s % 60u, sc[u.source < 5 ? u.source : 0]);
        return 0; }
    default: o[0] = 0; return 0;
    }
}

static void row_text(const struct dg_line *l, char *o, int cap)
{
    snprintf_(o, cap, "%02u%02u%02u %3d %c%d.%d %4u  %s", l->utc_s / 3600u % 24u, l->utc_s / 60u % 60u, l->utc_s % 60u, l->snr,
              l->dt_cs < 0 ? '-' : '+', (l->dt_cs < 0 ? -l->dt_cs : l->dt_cs) / 100, (l->dt_cs < 0 ? -l->dt_cs : l->dt_cs) / 10 % 10, l->audio_hz, l->text);
}
static void deco(struct uiw *w, int full)
{
    if (dg_mode_cur == DG_CW) { cwv_draw(w, full); return; }   /* (20261219) CW: one row per signal (cwview.c) */
    int rows = w->rows > 0 ? w->rows : 1, rh = w->h / rows, first = nl > rows ? nl - rows : 0;
    uint32_t h = h32(h32(h32(2166136261u, last_seq), clears), (uint32_t)rad_theme);
    char t[80];
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    if (!nl) uf_text(F_SMALL, w->x + 6, w->y + rh / 2 + uf_cap(F_SMALL) / 2, ui_pal[K_DIM], UF_BLEND,
                     dgv_running ? "no decodes yet (UTC dB DT Hz message)" : "decoder stopped");
    for (int k = 0; first + k < nl && k < rows; k++) {
        const struct dg_line *l = &lines[first + k];
        int y = w->y + k * rh, cq = l->text[0] == 'C' && l->text[1] == 'Q' && l->text[2] == ' ';
        row_text(l, t, sizeof t);
        if (cq) gfx_rect(w->x, y, w->w, rh - 1, ui_pal[K_SHADE]);
        uf_text(F_SMALL, w->x + 4, y + (rh - uf_cap(F_SMALL)) / 2 + uf_cap(F_SMALL), cq ? ui_pal[K_ACCENT] : ui_pal[K_TEXT], UF_BLEND, t);
        m_radio_sample();
    }
    uf_clip(0, 0, LCD_W, LCD_H);
}
static void wfall(struct uiw *w, int full)
{
    uint32_t h = h32(h32(2166136261u, wf_rows), (uint32_t)rad_theme);
    int n = w->h < WFH ? w->h : WFH;
    static uint16_t gp[64]; static int gk = -1;                     /* the strip's shades (K_WF .. K_WFHI) of the theme gk */
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    for (int r = 0; r < n; r++) {                                   /* newest row on top */
        uint16_t *p = gfx_fb + (w->y + r) * LCD_W + w->x;
        if (r >= wf_n) { for (int x = 0; x < w->w; x++) p[x] = ui_pal[K_WF]; continue; }
        {
            const uint8_t *b = wf[(wf_head - r + WFH) % WFH];
            uint32_t sum = 0; int mean;
            for (int i = 0; i < 256; i++) sum += b[i];
            mean = (int)(sum / 256u);
            if (gk != rad_theme) {                                  /* 20261219: 64 shades (was aa_mix's 16: bands), 8-bit maths, rounded */
                uint16_t c0 = ui_pal[K_WF], c1 = ui_pal[K_WFHI];
                for (int i = 0; i < 64; i++) {
                    int rd = ((c0 >> 11) * (63 - i) + (c1 >> 11) * i + 31) / 63, g = (((c0 >> 5) & 63) * (63 - i) + ((c1 >> 5) & 63) * i + 31) / 63, bl = ((c0 & 31) * (63 - i) + (c1 & 31) * i + 31) / 63;
                    gp[i] = (uint16_t)(rd << 11 | g << 5 | bl);
                }
                gk = rad_theme;
            }
            for (int x = 0; x < w->w; x++) {                        /* 20261219: the 256 bins interpolated across the strip (no 2 px blocks) */
                int q = x * 255 * 256 / (w->w > 1 ? w->w - 1 : 1), i = q >> 8, f = q & 255;
                int v8 = (b[i] << 8) + (i < 255 ? (b[i + 1] - b[i]) * f : 0) - (mean << 8), a = v8 <= 0 ? 0 : v8 * 63 / (50 << 8);   /* 25 dB above the row's mean = full */
                p[x] = gp[a > 63 ? 63 : a];
            }
        }
        if (!(r & 7)) m_radio_sample();
    }
    for (int k = 1; k < 8; k++) gfx_rect(w->x + w->w * k / 8, w->y, 1, 3, ui_pal[K_LINE]);   /* 500 Hz ticks */
}
/* 20261218: the picture of the image decoders, scaled to fit the widget (nearest pixel, the aspect kept), rows not yet received
 * in the background colour; redrawn when a row arrives (dg_image changed) */
uint32_t dgv_pic_drawn;                     /* (tests) */
static void picture(struct uiw *w, int full)
{
    struct dg_image im;
    int have = dg_image(&im);
    uint32_t h = h32(h32(h32(2166136261u, have ? im.changed : 0u), have ? im.seq : 0u), (uint32_t)rad_theme);
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
    if (!have || !im.w || !im.h) {
        uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
        uf_text(F_SMALL, w->x + 6, w->y + 20, ui_pal[K_DIM], UF_BLEND, dgv_running ? (dg_mode_cur == DG_WEFAX ? "waiting for a start tone (or 20 s of fax)" : "waiting for a VIS header") : "decoder stopped");
        uf_clip(0, 0, LCD_W, LCD_H);
        return;
    }
    {
        int dw = w->w, dh = (int)((uint32_t)im.h * (uint32_t)w->w / im.w), x0, y0, y;
        if (dh > w->h) { dh = w->h; dw = (int)((uint32_t)im.w * (uint32_t)w->h / im.h); }
        x0 = w->x + (w->w - dw) / 2; y0 = w->y + (w->h - dh) / 2;
        for (y = 0; y < dh; y++) {
            uint32_t sy = (uint32_t)y * im.h / (uint32_t)dh;
            uint16_t *p = gfx_fb + (y0 + y) * LCD_W + x0;
            if (sy >= im.rows) continue;
            {
                const uint16_t *s = im.px + sy * im.w;
                for (int x = 0; x < dw; x++) p[x] = s[(uint32_t)x * im.w / (uint32_t)dw];
            }
            if (!(y & 15)) m_radio_sample();
        }
    }
    dgv_pic_drawn++;
}
void dgv_widget(struct uiw *w, int full)
{
    take();
    if (w->type == W_DECO && w->rows == 300) picture(w, full);     /* (20261218: a deco with rows=300 = the SSTV / WEFAX picture, DGIMG.LAY) */
    else if (w->type == W_DECO) deco(w, full); else wfall(w, full);
}

/* 20261219: a tap on the decode list (input.c): in CW a row = listen to that station (cwview.c); otherwise nothing */
void dgv_deco_tap(struct uiw *w, int x, int y, int is_long) { if (dg_mode_cur == DG_CW && !is_long) cwv_tap(w, x, y); }
