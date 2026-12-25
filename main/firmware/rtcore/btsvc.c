/* open705 product firmware - Bluetooth as an external session (M4, docs/M4_PLAN.md WP-C "BT stretch", docs/API.md 17): one state
 * machine in the main loop (rtcore_poll -> btsvc_poll), never waiting for the module.
 *
 *   OFF       MENU > Bluetooth off (bt=0, the default; and no `bt on` typed): the module is never powered, SCIF4 and its pins
 *             untouched (nothing else happens, ever)
 *   WAIT      bt=1 / `bt on`: waits until the receiver runs (or 20 s after confirm() when it does not): PWRS on drives BTPWS low
 *             (the stock idle pin set), so the module is powered only after the rails are up
 *   POWER     the module's power-up in steps (bti_power_step); a failure powers it down, BACKOFF 10 s / 30 s / 60 s, then again
 *   INIT      one request at a time: 0F info, 12 local address / name, 0C paired list, 13 name (only when the btname setting differs
 *             from the module's), 01 01 radio on, 28 00 pairing reception OFF (the module is connectable for devices paired
 *             before, never discoverable by itself)
 *   READY     a paired data device opening its serial (SPP) link = event 1F: the link of ONE ext.h session ("bt") is up; its
 *             bytes are the FE FE .. FD frames the module carries = CI-V (first byte 0xFE). The link going down (event 20, the
 *             device disconnecting 17, the module restarting 15, its supply taken away) calls ext_close() at once: the lease is
 *             gone and, when this session keyed the transmitter, TX_ABORT goes out (extport.c).
 *             Pairing: `bt discoverable [on]` (console, RAM only) sends 28 01 for 120 s (then 28 00). An auth request (06) is
 *             answered only inside that window: numeric comparison / passkey notification -> accept (06 00); a legacy PIN
 *             request -> 06 00 <btpin> (refused without a PIN set); outside the window every request is refused.
 *   DOWN      `bt off`: 01 00, 00 (the module's own power-down), supply off (OFF until `bt on`)
 * Policy from the settings: btctrl=1 -> EXT_POL_CTRL, btptt=1 -> EXT_POL_CIVPTT; default read only. A change in MENU > Bluetooth
 * (SETTINGS_PUT -> btcfg_load -> btsvc_apply) takes effect at the next pass: off = DOWN, on = WAIT, a new name = sent (13) once no
 * request and no data link is in the way, a new control / PTT choice = the session's new policy. Never logged or printed: the
 * PIN. Never sent: 10 (erase pairings), 0D (delete a pairing), module flash / firmware updates. No SD access, no EEPROM. */
#include "rt.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "ext.h"
#include "bt.h"
#include "tx.h"                             /* 20261216v05: the headset's PTT (tx_bt_set) and audio route (rx_bt_route) */

#define WAIT_NORX_MS    20000u
#define REPLY_MS        500u            /* (stock: 125 ticks) */
#define DISC_WINDOW_MS  120000u

enum { S_OFF, S_WAIT, S_POWER, S_INIT, S_READY, S_DOWN, S_BACKOFF };
static const char *const st_name[] = { "OFF", "WAIT", "POWER", "INIT", "READY", "DOWN", "BACKOFF" };

static struct {
    uint8_t st, inited, link, user_off, user_on, step, op_sent, op_reply, want_disc, need_list, named, apply, rename, pol, reread, op_hs;
    uint32_t t, t_op, t_confirm, backoff_ms, disc_until;
    int tries;
    const char *why;
    struct ext_sess *sess;
    uint32_t powerups, fails, links, link_losses, pair_ok, pair_fail, auth_refused, restarts;
} V;
uint32_t btsvc_poll_us_max, btsvc_close_us_max, btsvc_state;

/* ---- the session's byte pipe (ext.h: non-blocking, main loop only) */
static int l_up(void) { return V.link; }
static int l_read(void *buf, int max) { return V.link ? bti_read(buf, max) : 0; }
static int l_write(const void *buf, int n) { return V.link ? bti_write(buf, n) : 0; }
static int l_space(void) { return V.link ? bti_space() : 0; }
static const struct ext_link bt_link = { "bt", l_up, l_read, l_write, l_space };

static unsigned policy(void)
{
    unsigned p = 0;
    if (bt_cfg.ctrl) p |= EXT_POL_CTRL;
    if (bt_cfg.ctrl && bt_cfg.civ_ptt) p |= EXT_POL_CIVPTT;
    return p;
}
static void go(int st) { V.st = (uint8_t)st; V.t = ms_now(); btsvc_state = (uint32_t)st; }

static void hs_reset(const char *why);      /* 20261216v05 (the headset, below) */
static void hs_apply_links(void);
static int hs_status(char *o, int cap);
static void link_end(const char *why)
{
    if (!V.link) return;
    V.link = 0;
    bti_data_reset();
    if (V.sess) { uint32_t c0 = ccnt_read(), us; ext_close(V.sess, why); us = (ccnt_read() - c0) / (CPU_HZ / 1000000u); if (us > btsvc_close_us_max) btsvc_close_us_max = us; }
    V.link_losses++;
    log_printf("bt: data link ended: %s", why);
}
static void backoff(const char *why)
{
    static const uint32_t steps[] = { 10000u, 30000u, 60000u };
    V.why = why; V.fails++;
    V.backoff_ms = steps[V.tries < 2 ? V.tries : 2];
    V.tries++;
    link_end(why);
    hs_reset(why);
    bti_power_off();
    V.want_disc = 0; V.disc_until = 0;
    log_printf("bt: %s: module off, next attempt in %u s", why, V.backoff_ms / 1000u);
    go(S_BACKOFF);
}

/* ---- one module request at a time: 1 = answered, 0 = waiting, -1 = no answer in time */
static int op(uint8_t cmd, const uint8_t *p, int n, uint8_t reply)
{
    if (!V.op_sent) {
        int r = bti_req(cmd, p, n, reply);
        if (r == -1) return 0;                      /* a data frame is on its way */
        if (r < 0) return -1;
        V.op_sent = 1; V.op_reply = reply; V.t_op = ms_now();
        if (reply == 0xFF) { V.op_sent = 0; return 1; }
        return 0;
    }
    if (bti_req_done()) { V.op_sent = 0; return 1; }
    if (ms_now() - V.t_op >= REPLY_MS) { V.op_sent = 0; return -1; }
    return 0;
}

static uint32_t H_t_ready;                  /* 20261216v07: when READY was reached (the headset auto-connect waits HS_AUTO_WAIT after it) */
static void init_step(void)
{
    static const uint8_t on = 1, off = 0;
    int r = 1, n;
    const uint8_t *rp;
    switch (V.step) {
    case 0: r = op(0x0F, 0, 0, 0x0F); break;                                        /* module info (version) */
    case 1: r = op(0x12, 0, 0, 0x12); break;                                        /* local address, class, name */
    case 2: r = op(0x0C, 0, 0, 0x0C); break;                                        /* paired list */
    case 3:                                                                         /* the profile's name, only when it differs */
        V.named = 0;
        if (!V.op_sent && (!bt_cfg.name[0] || streq(bt_cfg.name, bti_name()))) break;
        r = op(0x13, (const uint8_t *)bt_cfg.name, (int)strlen(bt_cfg.name), 0x13);
        if (r == 1) { V.named = 1; log_printf("bt: local name set to '%s' (13)", bt_cfg.name); }
        break;
    case 4:                                                                         /* (after 13 only: the name read back) */
        if (!V.named) break;
        r = op(0x12, 0, 0, 0x12); break;
    case 5:
        r = op(0x01, &on, 1, 0x01);                                                 /* radio on */
        if (r == 1) { rp = bti_reply(&n); if (n && rp[0]) { backoff("radio enable 01 01 refused"); return; } bti_radio_set(1); }
        break;
    case 6: r = op(0x28, &off, 1, 0x28); break;                                     /* pairing reception off */
    default:
        V.tries = 0; V.why = 0;
        log_printf("bt: ready: module '%s', name '%s', address %s, paired %d, radio on, pairing reception off; session policy %s",
                   bti_info(), bti_name(), bti_addr(), bti_paired(),
                   policy() & EXT_POL_CTRL ? (policy() & EXT_POL_CIVPTT ? "control + CI-V PTT" : "control") : "read only");
        H_t_ready = ms_now();                                                       /* 20261216v07: the auto-connect waits HS_AUTO_WAIT from here */
        go(S_READY);
        return;
    }
    if (r < 0) { backoff("no answer from the module"); return; }
    if (r == 1) V.step++;
}

/* ---- 20261216v05: the HEADSET (docs/BT_HEADSET_PLAN.md 6 / 8), beside the SPP data link, inside READY. One request at a time like
 * the rest (a request is sent only while no other is awaited). States:
 *   H_IDLE     no headset. Auto-connect (bthsauto, once per module start + one retry 30 s later): 0E 00 -> the last headset -> 07 00 bd 01.
 *              bthsscan=1 -> H_SEARCH; bthspick=<n> -> H_PAIR; bthsconn=1 -> H_CONNECT (the first paired headset of the 0C list, else
 *              the module's last one via 0E 00)
 *   H_SEARCH   02 00 sent; the results (02 bd cod name, 10 at most) collected by diag's parser until 03 (or 20 s: 04)
 *   H_PAIR     05 bd cod sent; the module's auth request for THAT address is accepted (06 00; a legacy PIN request: btpin, else
 *              "0000", the common headset PIN) - our own pairing, so no discoverable window is needed; result 05 00 -> H_CONNECT
 *              (45 s at most)
 *   H_CONNECT  07 00 bd tail (HFP; tail 03 from the menu, 01 auto); a refusal (07 st != 0) or 10 s without event 16 -> 07 01 bd tail
 *              (HSP) once; then given up
 *   H_CONN     event 16 type 00 seen: the routing on (rx_bt_route), the PTT line live (tx_bt_set), the audio link (SCO) 1A at once;
 *              activity (receive audio passing the gate, the headset PTT, a transmission) asks for 1A again when it was off; with
 *              bthsidle > 0 and no activity for that long: 1B. bthsdisc=1 -> 08 00 00 bd -> H_DISC
 *   H_DISC     waits for 17 (5 s at most)
 * The headset gone (17, the module restarting / off / its supply away): the PTT line dead and a transmission keyed by it un-keyed
 * AT ONCE (tx_bt_set(0) here; the 1 kHz interrupt drops the RF even before), the speaker back. Never sent: 10, 0D. */
enum { H_IDLE, H_SEARCH, H_PAIR, H_CONNECT, H_CONN, H_DISC };
#define HS_SEARCH_MS   20000u
#define HS_PAIR_MS     45000u
#define HS_CONNECT_MS  10000u
#define HS_DISC_MS     5000u
#define HS_AUTO_RETRY  30000u
#define HS_AUTO_WAIT   15000u               /* 20261216v07: auto-connect only this long after READY - the module connects the last headset BY ITSELF at
                                             * its power-up (radio 2026-12-16: our 07 were refused, then the status said HSP); 16 / 21 / 22 first */
static struct {
    uint8_t st, linked, prof, tail, tries, auto_n, want_scan, want_conn, want_disc, scanned, sco, sco_sent, last_q, icom;
    uint8_t ours;                           /* 20261216v07: 1 = the link came from OUR 07 (prof = its profile), 0 = the module connected it itself */
    int8_t want_pick;
    uint8_t bd[6], cod[3];
    char name[17];
    const char *why;
    uint32_t t, t_act, t_auto, t_sco;
    uint32_t pairs, conns, drops, sco_on, sco_off;
} H = { .want_pick = -1 };
static const char *hs_bds(const uint8_t *b) { static char s[18]; snprintf_(s, sizeof s, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]); return s; }
static const char *hs_prof(void)            /* 20261216v07: HFP once 21 / 22 came (they exist only in HFP); our own 07's profile; else not known */
{
    if (bti_hs_hfp()) return "HFP";
    if (H.ours) return H.prof ? "HSP" : "HFP";
    return "HFP / HSP";
}
static int hs_ptt_mode(void)                /* 0 off, 1 level, 2 one-touch. auto = level: on the radio (2026-12-16, Shokz OpenComm2) the
                                             * MODULE does the one-touch itself - BTPTT goes high at a press and stays high until the next
                                             * one (event 1E 00 / 01) - so following the line is right; our toggle on top would key at the
                                             * first press and never see a second rising edge */
{
    switch (bt_cfg.hs_ptt) { case 0: return 0; case 2: return 1; case 3: return 2; default: return 1; }
}
static void hs_apply_links(void)            /* the routing / PTT of a connected headset after a settings change */
{
    rx_bt_mic(bt_cfg.hs_mic);               /* 20261216v07: the mic gain (sent by rx.c while a headset is on) */
    if (!H.linked) return;
    rx_bt_route(bt_cfg.hs_route, bt_cfg.hs_lvl);
    tx_bt_set(1, hs_ptt_mode(), bt_cfg.hs_tot);
}
static void hs_gone(const char *why)       /* the headset link ended (or the module went): PTT dead first, then the speaker */
{
    if (H.linked) {
        tx_bt_set(0, 0, bt_cfg.hs_tot);
        rx_bt_route(0, bt_cfg.hs_lvl);
        H.linked = 0; H.sco = 0; H.sco_sent = 0; H.drops++;
        log_printf("bt: headset %s gone: %s (PTT off, speaker back)", H.name, why);
    }
    if (H.st != H_SEARCH) H.st = H_IDLE;
    H.why = why;
}
static void hs_reset(const char *why)      /* the module restarted / off / backoff: nothing of the headset session is left */
{
    hs_gone(why);
    H.st = H_IDLE; H.auto_n = 0; H.t_auto = 0; H.last_q = 0; H.want_scan = H.want_conn = H.want_disc = 0; H.want_pick = -1;
}
static void hs_name_of(const uint8_t bd[6])
{
    char n[17]; uint8_t b[6];
    for (int i = 0; bti_found(i, n, sizeof n, b, 0); i++) if (!memcmp(b, bd, 6)) { snprintf_(H.name, sizeof H.name, "%s", n); return; }
    for (int i = 0; bti_paired_hs(i, n, sizeof n, b); i++) if (!memcmp(b, bd, 6)) { snprintf_(H.name, sizeof H.name, "%s", n); return; }
    if (!H.name[0] || memcmp(H.bd, bd, 6)) snprintf_(H.name, sizeof H.name, "%s", hs_bds(bd));
}
static void hs_connect(const uint8_t bd[6], uint8_t tail)
{
    if (memcmp(H.bd, bd, 6)) H.name[0] = 0;
    memcpy(H.bd, bd, 6); hs_name_of(bd);
    H.prof = 0; H.tail = tail; H.tries = 0;
    H.st = H_CONNECT; H.t = 0;              /* (sent by hs_step) */
}
static void hs_track(void)                  /* every READY pass: the link and the module's answers */
{
    uint8_t bd[6]; int on, r;
    if (bti_hs_conn(bd)) {
        if (!H.linked) {
            if (memcmp(H.bd, bd, 6)) { memcpy(H.bd, bd, 6); H.name[0] = 0; }
            hs_name_of(bd);
            H.icom = H.name[0] == 'I' && H.name[1] == 'C' && H.name[2] == 'O' && H.name[3] == 'M';
            H.ours = H.st == H_CONNECT;     /* (20261216v07: else the module connected it by itself) */
            H.linked = 1; H.st = H_CONN; H.conns++; H.sco = 0; H.sco_sent = 0; H.t_act = ms_now(); H.why = 0;
            rx_bt_mic(bt_cfg.hs_mic);
            rx_bt_route(bt_cfg.hs_route, bt_cfg.hs_lvl);
            tx_bt_set(1, hs_ptt_mode(), bt_cfg.hs_tot);
            log_printf("bt: headset %s (%s) connected (%s), %s; audio %s, PTT %s", H.name, hs_bds(bd), H.ours ? "our 07" : "by the module itself", hs_prof(),
                       bt_cfg.hs_route == 1 ? "headset only" : bt_cfg.hs_route == 2 ? "headset + speaker" : "off",
                       hs_ptt_mode() == 2 ? "one-touch" : hs_ptt_mode() == 1 ? "level" : "off");
        }
    } else if (H.linked) {
        r = bti_hs_drop_reason();
        hs_gone(r == 0x15 ? "the headset ended the link (17 reason 15)" : "link closed (17)");
    }
    if ((r = bti_audio_result(&on)) >= 0) {
        if (!r) { if (on != H.sco) { H.sco = (uint8_t)on; if (on) H.sco_on++; else H.sco_off++; log_printf("bt: headset audio link %s", on ? "ON (1A)" : "off (1B)"); } }
        else log_printf("bt: headset audio link %s refused (%02x)", on ? "1A" : "1B", r);
        H.sco_sent = 0;
    }
}
static void hs_op_done(int r)               /* the awaited request of ours (0E 00) answered (1) / not (-1) */
{
    int n; const uint8_t *p = bti_reply(&n); uint8_t bd[6];
    H.last_q = 0;
    if (r == 1 && n >= 8 && p[0] == 0 && bti_reply_bd(2, bd)) { log_printf("bt: last headset %s: connecting", hs_bds(bd)); hs_connect(bd, H.tail); return; }
    log_printf("bt: no last headset known to the module (0E %s)", r == 1 ? "01" : "not answered");
    if (H.st == H_IDLE) H.why = "no headset paired";
}
static void hs_pair_done(int r)
{
    if (!r) { H.pairs++; log_printf("bt: headset %s paired: connecting", H.name); hs_connect(H.bd, 0x03); }
    else { H.st = H_IDLE; H.why = "pairing refused"; log_printf("bt: headset %s: pairing failed (%02x)", H.name, r); }
}
static int hs_last_q(void)               /* 0E 00 as an awaited request of ours: 1 = sent */
{
    static const uint8_t z = 0;
    V.op_hs = 1; op(0x0E, &z, 1, 0x0E);
    if (!V.op_sent) { V.op_hs = 0; return 0; }
    H.last_q = 1; return 1;
}
static int hs_send(int r) { if (r == -1) return 0; if (r < 0) { H.why = "module request failed"; H.st = H_IDLE; return 0; } return 1; }
static void hs_step(void)                   /* READY, no request awaited: the headset's next request, if any */
{
    uint32_t now = ms_now();
    uint8_t bd[6], cod[3]; char n[17];
    switch (H.st) {
    case H_IDLE:
        if (H.want_scan) {
            if (hs_send(bti_hs_search())) { H.want_scan = 0; H.scanned = 0; H.st = H_SEARCH; H.t = now; H.why = 0; log_printf("bt: headset search (02 00)"); }
            return;
        }
        if (H.want_pick >= 0) {
            int i = H.want_pick; H.want_pick = -1;
            if (!bti_found(i, n, sizeof n, bd, cod)) { H.why = "no such search result"; return; }
            memcpy(H.bd, bd, 6); memcpy(H.cod, cod, 3); snprintf_(H.name, sizeof H.name, "%s", n);
            if (hs_send(bti_hs_pair(bd, cod))) { H.st = H_PAIR; H.t = now; H.why = 0; log_printf("bt: pairing headset %s (%s, class %02X%02X%02X) (05)", n, hs_bds(bd), cod[2], cod[1], cod[0]); }
            return;
        }
        if (H.want_conn) {
            H.want_conn = 0;
            if (bti_paired_hs(0, n, sizeof n, bd)) { snprintf_(H.name, sizeof H.name, "%s", n); hs_connect(bd, 0x03); return; }
            H.tail = 0x03; hs_last_q();
            return;
        }
        if (bt_cfg.hs_auto && H.auto_n < 2 && now - H_t_ready >= HS_AUTO_WAIT && (!H.auto_n || now - H.t_auto >= HS_AUTO_RETRY)) {   /* (20261216v07: the module's own first) */
            H.tail = 0x01;
            if (hs_last_q()) { H.auto_n++; H.t_auto = now; log_printf("bt: headset auto-connect%s: last headset (0E 00)", H.auto_n > 1 ? " (retry)" : ""); }
        }
        return;
    case H_SEARCH:
        if (!bti_searching()) { H.st = H_IDLE; H.scanned = 1; log_printf("bt: headset search done: %d found", bti_found_n()); return; }
        if (now - H.t >= HS_SEARCH_MS) { if (hs_send(bti_hs_search_stop())) { H.st = H_IDLE; H.scanned = 1; log_printf("bt: headset search stopped (04) after %u s", HS_SEARCH_MS / 1000u); } }
        return;
    case H_PAIR:
        if (now - H.t >= HS_PAIR_MS) { H.st = H_IDLE; H.why = "pairing: no answer"; log_printf("bt: headset %s: no pairing result in %u s", H.name, HS_PAIR_MS / 1000u); }
        return;
    case H_CONNECT: {
        int r = bti_conn_result();
        if (!H.t) {                                                 /* (the request not sent yet) */
            if (hs_send(bti_hs_connect(H.prof, H.bd, H.tail))) { H.t = ms_stamp_of(now); log_printf("bt: connecting headset %s (07 %02X %s %02X: %s)", H.name, H.prof, hs_bds(H.bd), H.tail, H.prof ? "HSP" : "HFP"); }
            return;
        }
        if ((r > 0) || now - H.t >= HS_CONNECT_MS) {
            if (H.prof == 0) { log_printf("bt: headset %s: HFP %s: trying HSP", H.name, r > 0 ? "refused" : "no link"); H.prof = 1; H.t = 0; return; }
            H.st = H_IDLE; H.why = "connect failed"; log_printf("bt: headset %s: connect failed (HFP and HSP)", H.name);
        }
        return; }
    case H_CONN: {
        int act = rx_af_open() || tx_bt_active() || tx_rx_busy();
        if (act) H.t_act = now;
        if (H.want_disc) {
            if (hs_send(bti_hs_disconnect(H.bd))) { H.want_disc = 0; H.st = H_DISC; H.t = now; log_printf("bt: disconnecting headset %s (08)", H.name); }
            return;
        }
        if (H.sco_sent && now - H.t_sco >= 2000u) H.sco_sent = 0;    /* (no answer: may be asked again) */
        if (!H.sco && !H.sco_sent && (act || !H.sco_on)) {         /* the audio link: at connect, and on activity */
            if (hs_send(bti_hs_audio(1, H.bd))) { H.sco_sent = 1; H.t_sco = now; }
            return;
        }
        if (H.sco && !H.sco_sent && bt_cfg.hs_idle && !act && now - H.t_act >= bt_cfg.hs_idle * 1000u) {
            if (hs_send(bti_hs_audio(0, H.bd))) { H.sco_sent = 1; H.t_sco = now; log_printf("bt: headset idle %u s: audio link off (1B)", bt_cfg.hs_idle); }
        }
        return; }
    case H_DISC:
        if (now - H.t >= HS_DISC_MS) { log_printf("bt: headset %s: no 17 after 08: taken as gone", H.name); hs_gone("link closed (no answer to 08)"); }
        return;
    }
}
int btsvc_hs_action(const char *kv)         /* SETTINGS_PUT of an action key (btcfg_check said 2) */
{
    const char *v = kv; int x = 0;
    while (*v && *v != '=') v++;
    if (*v) v++;
    for (const char *q = v; *q >= '0' && *q <= '9'; q++) x = x * 10 + (*q - '0');
    if (V.st != S_READY) return O705_ESTATE;
    if (kv[4] == 's' && kv[5] == 'c') {                             /* bthsscan */
        if (H.st == H_CONN || H.st == H_CONNECT || H.st == H_PAIR) return O705_EBUSY;
        if (H.st != H_SEARCH) H.want_scan = 1;
        H.scanned = 0;
        return O705_OK;
    }
    if (kv[4] == 'p') {                                             /* bthspick */
        if (H.st != H_IDLE || H.linked) return O705_EBUSY;
        if (!bti_found(x, 0, 0, 0, 0)) return O705_ERANGE;
        H.want_pick = (int8_t)x; return O705_OK;
    }
    if (kv[4] == 'c') { if (H.linked || H.st != H_IDLE) return O705_EBUSY; H.want_conn = 1; return O705_OK; }      /* bthsconn */
    if (kv[4] == 'd') { if (!H.linked) return O705_ESTATE; H.want_disc = 1; return O705_OK; }                    /* bthsdisc */
    return O705_EINVAL;
}
static int hs_status(char *o, int cap)
{
    if (V.st != S_READY) return snprintf_(o, cap, "Bluetooth not ready");
    switch (H.st) {
    case H_SEARCH: return snprintf_(o, cap, "searching ...");
    case H_PAIR: return snprintf_(o, cap, "pairing %s", H.name);
    case H_CONNECT: return snprintf_(o, cap, "linking %s (%s)", H.name, H.prof ? "HSP" : "HFP");
    case H_DISC: return snprintf_(o, cap, "disconnecting %s", H.name);
    case H_CONN: return snprintf_(o, cap, "%s connected (%s), audio %s, PTT %s", H.name, hs_prof(), H.sco ? "on" : "idle",
                                  hs_ptt_mode() == 2 ? "one-touch" : hs_ptt_mode() == 1 ? "level" : "off");
    }
    return snprintf_(o, cap, "no headset%s%s", H.why ? ": " : "", H.why ? H.why : "");
}
int btsvc_hs_get(const char *k, char *o, int cap)      /* bthsstat / bthsscan / bthsscan<n>: the value; -1 = not one of them */
{
    int i = 0;
    o[0] = 0;
    if (streq(k, "bthsstat")) return hs_status(o, cap);
    if (k[0] != 'b' || k[4] != 's' || k[5] != 'c' || k[6] != 'a' || k[7] != 'n') return -1;
    if (!k[8]) {
        if (V.st != S_READY) return snprintf_(o, cap, "Bluetooth not ready");
        if (H.want_scan || H.st == H_SEARCH) return snprintf_(o, cap, "busy");
        if (!H.scanned) return 0;
        return snprintf_(o, cap, "%d", bti_found_n());
    }
    for (const char *p = k + 8; *p; p++) { if (*p < '0' || *p > '9' || i > 99) return -1; i = i * 10 + (*p - '0'); }
    { char n[17]; uint8_t bd[6]; if (!bti_found(i, n, sizeof n, bd, 0)) return 0; return snprintf_(o, cap, "%s,%s", n, hs_bds(bd)); }
}

static void ready_poll(void)
{
    uint8_t type;
    int r;
    /* the data link = the session */
    if (bti_datalink() && !V.link) {
        bti_data_reset();
        V.link = 1; V.links++;
        if (V.sess) ext_policy(V.sess, policy());
        log_printf("bt: data link up from %s (session %s)", bti_peer(),
                   policy() & EXT_POL_CTRL ? (policy() & EXT_POL_CIVPTT ? "control + CI-V PTT" : "control") : "read only");
    } else if (!bti_datalink() && V.link) link_end("bt data link lost");
    hs_track();                                     /* 20261216v05: the headset link and the module's answers */
    /* pairing */
    if (V.disc_until && (int32_t)(ms_now() - V.disc_until) >= 0) { V.want_disc = 0; V.disc_until = 0; log_printf("bt: pairing window closed"); }
    if (!V.op_sent && bti_auth(&type)) {
        int in_window = V.want_disc && bti_discoverable();
        uint8_t abd[6];
        int ours = H.st == H_PAIR && bti_auth_bd(abd) && !memcmp(abd, H.bd, 6);   /* 20261216v05: the headset WE are pairing (05 sent to it) */
        int accept = ours || (in_window && (type != 0 || bt_cfg.has_pin));
        r = bti_auth_answer(accept, type == 0 && accept ? (bt_cfg.has_pin ? bt_cfg.pin : "0000") : 0);   /* (a headset without btpin: the common 0000) */
        if (r == 0) {
            if (!accept) V.auth_refused++;
            log_printf("bt: pairing request (%s): %s", type == 0 ? "PIN" : type == 1 ? "numeric comparison" : "passkey",
                       ours ? "accepted (the headset being paired)" : accept ? "accepted" : !in_window ? "refused (pairing reception is off: bt discoverable)" : "refused (no PIN set)");
        }
        return;
    }
    r = bti_pair_result();
    if (r == 0) { V.pair_ok++; V.need_list = 1; log_printf("bt: paired"); }
    else if (r > 0) { V.pair_fail++; log_printf("bt: pairing failed (%02x)", r); }
    if (r >= 0 && H.st == H_PAIR) hs_pair_done(r);  /* 20261216v05 */
    /* requests: pairing reception as wanted, the list after a pairing */
    if (V.op_sent) {
        r = op(0, 0, 0, V.op_reply);
        if (r < 0) log_printf("bt: no answer to request %02x", V.op_reply);
        if (r != 0 && V.op_hs) { V.op_hs = 0; hs_op_done(r); }  /* 20261216v05: the headset's 0E */
        if (r != 0 && V.op_reply == 0x28 && V.want_disc != (uint8_t)bti_discoverable()) {      /* refused / no answer: no retry loop */
            log_printf("bt: pairing reception stays %s (28 %s)", bti_discoverable() ? "on" : "off", r < 0 ? "not answered" : "refused");
            V.want_disc = (uint8_t)bti_discoverable(); V.disc_until = 0;
        }
        return;
    }
    if (V.want_disc != (uint8_t)bti_discoverable()) {
        uint8_t b = V.want_disc;
        op(0x28, &b, 1, 0x28);
        return;
    }
    if (V.need_list) { V.need_list = 0; op(0x0C, 0, 0, 0x0C); return; }
    if (V.rename && !V.link) {                      /* a new btname: 13 now (not while a data link is up), then 12 reads it back */
        V.rename = 0;
        if (bt_cfg.name[0] && !streq(bt_cfg.name, bti_name())) { log_printf("bt: local name set to '%s' (13)", bt_cfg.name); op(0x13, (const uint8_t *)bt_cfg.name, (int)strlen(bt_cfg.name), 0x13); V.reread = 1; }
        return;
    }
    if (V.reread) { V.reread = 0; op(0x12, 0, 0, 0x12); return; }
    hs_step();                                      /* 20261216v05: the headset's next request (nothing else awaited) */
}

static void down_step(void)
{
    static const uint8_t off = 0;
    int r;
    if (!bti_up()) { bti_power_off(); go(S_OFF); return; }
    switch (V.step) {
    case 0: r = op(0x01, &off, 1, 0x01); if (r) { bti_radio_set(0); V.step++; } return;     /* radio off */
    case 1: r = op(0x00, 0, 0, 0x00); if (r) V.step++; return;                              /* the module's power-down */
    default:
        bti_power_off();
        log_printf("bt: module powered down (bt off)");
        go(S_OFF);
    }
}

static void step(void)
{
    int r;
    switch (V.st) {
    case S_OFF:
        if (!V.inited && bt_cfg.loaded) {           /* (rtcore_poll runs once before eepcfg_init: wait for the settings) */
            V.inited = 1; V.pol = (uint8_t)policy();
            if (bt_cfg.bt_on) V.user_on = 1;
        }
        if (V.user_on) {
            V.user_on = 0;
            if (!V.sess) V.sess = ext_open(&bt_link, policy());
            if (!V.sess) { log_printf("bt: no free external session slot: Bluetooth off"); return; }
            log_printf("bt: on: the module starts once the receiver runs");
            go(S_WAIT);
        }
        return;
    case S_WAIT:
        if (boot_confirmed() && !V.t_confirm) V.t_confirm = ms_stamp_of(ms_now());
        if (rx_running() || (V.t_confirm && ms_now() - V.t_confirm >= WAIT_NORX_MS)) { V.powerups++; go(S_POWER); }
        return;
    case S_POWER:
        r = bti_power_step();
        if (r == 1) { log_printf("bt: module up"); V.step = 0; V.op_sent = 0; go(S_INIT); }
        else if (r < 0) backoff("module power-up failed");
        return;
    case S_INIT:
        init_step();
        return;
    case S_READY:
        ready_poll();
        return;
    case S_DOWN:
        down_step();
        return;
    case S_BACKOFF:
        if (ms_now() - V.t < V.backoff_ms) return;
        V.powerups++;
        go(S_POWER);
        return;
    }
}

/* ---- MENU > Bluetooth changed (btsvc_apply from the SETTINGS_PUT path) */
void btsvc_apply(void) { V.apply = 1; }
static void apply(void)
{
    V.apply = 0;
    if (!V.inited) return;                          /* (the first OFF step takes the settings as they are) */
    if (!bt_cfg.bt_on && V.st != S_OFF) { V.user_off = 1; log_printf("bt: off (settings)"); }
    else if (bt_cfg.bt_on && V.st == S_OFF && !V.user_on) { V.user_on = 1; V.why = 0; V.tries = 0; V.t_confirm = 0; log_printf("bt: on (settings)"); }
    if ((uint8_t)policy() != V.pol) {
        V.pol = (uint8_t)policy();
        if (V.sess) ext_policy(V.sess, policy());
        log_printf("bt: session policy now %s", policy() & EXT_POL_CTRL ? (policy() & EXT_POL_CIVPTT ? "control + CI-V PTT" : "control") : "read only");
    }
    if (V.st == S_READY && bt_cfg.name[0] && !streq(bt_cfg.name, bti_name())) V.rename = 1;
    hs_apply_links();                               /* 20261216v05: a headset setting changed: its route / PTT now */
}

void btsvc_poll(void)
{
    uint32_t c0, us;
    if (V.apply) apply();
    if (V.st == S_OFF && !V.user_on && (V.inited || !bt_cfg.loaded)) { V.user_off = 0; return; }  /* off: no work, no time read */
    c0 = ccnt_read();
    if (V.st == S_POWER || V.st == S_INIT || V.st == S_READY || V.st == S_DOWN) {
        bti_pump();
        if (V.st == S_DOWN) { }                     /* (down_step: the module gone is the end it wants) */
        else if (V.st != S_POWER && !bti_up()) backoff(bti_lost() ? "module supply taken away" : "module off");
        else if (V.st == S_READY || V.st == S_INIT) {
            if (bti_restarted()) {                  /* the module restarted by itself: nothing of the session is left */
                V.restarts++;
                link_end("bt module restarted");
                hs_reset("the module restarted");
                V.step = 0; V.op_sent = 0; V.want_disc = 0; V.disc_until = 0;
                log_printf("bt: the module restarted by itself: set up again");
                go(S_INIT);
            }
        }
    }
    if (V.user_off) {
        V.user_off = 0;
        link_end("bt off (console)");
        hs_reset("Bluetooth off");
        V.want_disc = 0; V.disc_until = 0;
        if (V.st == S_INIT || V.st == S_READY) { V.step = 0; V.op_sent = 0; go(S_DOWN); }
        else if (V.st != S_DOWN) { bti_power_off(); go(S_OFF); }
    }
    step();
    us = (ccnt_read() - c0) / (CPU_HZ / 1000000u);
    if (us > btsvc_poll_us_max) btsvc_poll_us_max = us;
}

int btsvc_describe(char *o, int cap)
{
    const struct bt_cfg *c = &bt_cfg;
    uint32_t rxf = 0, rxd = 0, txd = 0, drop = 0, txf;
    int n = 0;
    n += snprintf_(o + n, cap - n, "bt: state %s, profile %s, module %s", st_name[V.st],
                   !c->loaded ? "not loaded yet" : c->bt_on ? "on (MENU)" : "off (MENU)",
                   bti_up() ? "on" : "off (never powered unless MENU > Bluetooth on / bt on)");
    if (V.st == S_OFF && !bti_up()) {
        if (n < cap && V.why) n += snprintf_(o + n, cap - n, "\nbt: last problem: %s", V.why);
        return n;
    }
    txf = bti_counts(&rxf, &rxd, &txd, &drop);
    if (n < cap) n += snprintf_(o + n, cap - n, "\nbt: version '%s', name '%s', address %s, radio %s, pairing reception %s",
                               bti_info(), bti_name(), bti_up() ? bti_addr() : "-", bti_radio() ? "on" : "off",
                               bti_discoverable() ? "ON" : "off");
    if (n < cap && V.disc_until) n += snprintf_(o + n, cap - n, " (%u s left)", (V.disc_until - ms_now()) / 1000u);
    if (n < cap) n += snprintf_(o + n, cap - n, "\nbt: paired %d, data link %s%s%s, session policy %s, pin %s", bti_paired(),
                               V.link ? "UP from " : "down", V.link ? bti_peer() : "", "",
                               policy() & EXT_POL_CTRL ? (policy() & EXT_POL_CIVPTT ? "control + CI-V PTT" : "control") : "read only",
                               c->has_pin ? "***" : "none");
    if (n < cap) n += snprintf_(o + n, cap - n, "\nbt: power-ups %u (failed %u), links %u (ended %u), pairings %u (failed %u, refused %u), restarts %u, "
                               "module frames rx %u tx %u, data frames rx %u (dropped %u) tx %u B, poll max %u us (ext_close max %u us)",
                               V.powerups, V.fails, V.links, V.link_losses, V.pair_ok, V.pair_fail, V.auth_refused, V.restarts,
                               rxf, txf, rxd, drop, txd, btsvc_poll_us_max, btsvc_close_us_max);
    if (n < cap) n += snprintf_(o + n, cap - n, ", rx overruns %u", bti_rx_overruns());     /* 20261216v07: bytes lost before the RT-core read them */
    for (int i = 0; i < 8 && n < cap; i++) {                                                 /* 20261216v07: the module's paired list (0C) */
        char nm[17]; uint8_t bd[6]; int ty;
        if (!bti_paired_rec(i, nm, sizeof nm, bd, &ty)) continue;
        n += snprintf_(o + n, cap - n, "\nbt: paired %d: %s (%s, %s)", i + 1, nm, hs_bds(bd), ty == 0 ? "headset" : ty == 1 ? "data device" : "other");
    }
    if (n < cap) { n += snprintf_(o + n, cap - n, "\nbt: headset "); if (n < cap) n += hs_status(o + n, cap - n); }   /* 20261216v05 */
    if (n < cap && H.linked) { n += snprintf_(o + n, cap - n, "; "); if (n < cap) n += tx_bt_describe(o + n, cap - n); }
    if (n < cap) n += snprintf_(o + n, cap - n, "\nbt: headset pairings %u, connects %u, drops %u, audio on %u / off %u", H.pairs, H.conns, H.drops, H.sco_on, H.sco_off);
    if (n < cap && V.why) n += snprintf_(o + n, cap - n, "\nbt: last problem: %s%s", V.why, V.st == S_BACKOFF ? " (back-off)" : "");
    return n;
}

int btsvc_stat(char *o, int cap)                    /* MENU > Bluetooth > Status (SETTINGS_GET btstat): never the PIN */
{
    switch (V.st) {
    case S_OFF: return snprintf_(o, cap, "%s", V.user_on ? "starting" : "off");
    case S_WAIT: return snprintf_(o, cap, "waits for the receiver");
    case S_POWER: case S_INIT: return snprintf_(o, cap, "module starting");
    case S_READY: return V.link ? snprintf_(o, cap, "%s, link from %s", bti_name(), bti_peer()) : snprintf_(o, cap, "%s, ready, %d paired%s", bti_name(), bti_paired(), bti_discoverable() ? ", pairing on" : "");
    case S_DOWN: return snprintf_(o, cap, "switching off");
    case S_BACKOFF: return snprintf_(o, cap, "retry: %s", V.why ? V.why : "-");
    }
    return snprintf_(o, cap, "%s", st_name[V.st]);
}

int btsvc_console(const char *arg, char *o, int cap)
{
    if (!*arg || streq(arg, "status")) return btsvc_describe(o, cap);
    if (streq(arg, "on")) {
        if (V.st != S_OFF) return snprintf_(o, cap, "bt: already on (state %s)", st_name[V.st]);
        V.inited = 1; V.user_on = 1; V.why = 0; V.tries = 0;
        return snprintf_(o, cap, "bt: on (RAM only: until the next start; the module starts once the receiver runs)");
    }
    if (streq(arg, "off")) {
        if (V.st == S_OFF) return snprintf_(o, cap, "bt: already off");
        V.user_off = 1;
        return snprintf_(o, cap, "bt: off (RAM only): radio off, module powered down");
    }
    if (streq(arg, "discoverable") || streq(arg, "discoverable on")) {
        if (V.st != S_READY) return snprintf_(o, cap, "bt: not ready (state %s): bt on first", st_name[V.st]);
        V.want_disc = 1; V.disc_until = (ms_now() + DISC_WINDOW_MS) | 1u;
        return snprintf_(o, cap, "bt: pairing reception on for %u s (a numeric-comparison / passkey pairing is accepted%s)",
                         DISC_WINDOW_MS / 1000u, bt_cfg.has_pin ? ", a PIN pairing gets the PIN of MENU > Bluetooth" : "; a PIN pairing is refused: no PIN set in MENU > Bluetooth");
    }
    if (streq(arg, "discoverable off")) {
        V.want_disc = 0; V.disc_until = 0;
        return snprintf_(o, cap, "bt: pairing reception off");
    }
    return snprintf_(o, cap, "bt: usage: bt status | bt on | bt off | bt discoverable [on|off]   (RAM only)");
}
