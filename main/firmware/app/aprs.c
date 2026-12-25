/* open705 product firmware - APRS and D-PRS in the operator application (docs/APRS.md). GPL-3.
 *
 * Receive: the receiver of main/firmware/dg/aprs_dg.c runs while APRS is on (MENU > APRS > APRS), the receiver runs in FM, and neither
 * the DIGI decoders nor a long-wave time sync have the IQ stream; its frames go to the station list (dg/aprs_db.c), a message to my call
 * is stored and acknowledged (when transmit is allowed). D-PRS (MENU > APRS > D-PRS receive): the D-STAR receiver beside it; its
 * header calls, slow-data messages and "$$CRC" / NMEA position sentences go to the same list, marked D-PRS / D-STAR.
 * Transmit (off by default: MENU > APRS > Transmit, and the radio's TX enable): a frame is built here (AX.25 UI -> HDLC -> NRZI ->
 * AFSK 1200 as the FM's instantaneous frequency, dg/aprs_modem.c) and played through the RT-core's transmit sample stream (API 0.9 + 20261218,
 * O705_TXA_FMT_FMFREQ, 48 kS/s): STREAM_OPEN, the samples + eos into the ring, then the radio's own transmit path (TX_ARM in the
 * receiver's FM, PTT with the lease heartbeat - radio.c rad_tx_data); the RT-core un-keys by itself at the end of the samples. Every
 * transmit gate of the RT-core applies. Only on the APRS frequency (MENU > APRS > Frequency, default 144.800 MHz) in FM, not while a
 * packet is being received (DCD), at most one transmission every 5 s. The D-PRS beacon: the same way, GMSK (dg/dstar.c) on the
 * frequency the radio is on (FM: the D-STAR simplex / repeater input the operator tuned).
 * Beacons: manual (APRS screen BCN), every N minutes, or smart beaconing (speed / turn, GPS). Position: GPS (EV_GPS) or the fixed one.
 * Messages: MENU > APRS > Message to / text / Send: up to 3 tries 30 s apart until the ack. */
#include "app.h"
#include "ui.h"
#include "dg.h"
#include "aprs.h"
#include "dstar.h"
#include "map.h"

#define TXDELAY_FLAGS 38                    /* 300 ms of flags at 1200 bit/s (TXD) */
#define TAIL_FLAGS 3
#define DEV_HZ 3000
#define HOLDOFF_MS 5000u
#define BITS_MAX 6000

struct aprs_cfg {
    int on, tx, sym, path, every, pos, freq, dprs, dev;
    char call[12], cmt[44], lat[14], lon[14], r1[10], r2[10], mto[10], mtext[68];
};
struct aprs_cfg aprs_cfg = { 0, 0, 0, 0, 0, 0, 0, 0, DEV_HZ, "", "open705", "", "", "DIRECT", "DIRECT", "", "" };
static const char *const sym_tab[] = { "/>", "/-", "/[", "/k", "/b", "/v", "/Y", "/<", "\\n", "/_" };
static const char *const sym_name[] = { "car", "house", "jogger", "truck", "bike", "van", "yacht", "motorcycle", "node", "weather" };
static const char *const path_tab[] = { "WIDE1-1,WIDE2-1", "WIDE1-1", "WIDE2-2", "WIDE2-1", "" };
static const int every_tab[] = { 0, 5, 10, 15, 20, 30, 60, -1 };      /* minutes; -1 = smart beaconing */
static const uint32_t freq_tab[] = { 144800000u, 144390000u, 145175000u, 144640000u, 144660000u };
static const char *const freq_name[] = { "144.800 (EU)", "144.390 (US)", "145.175 (AU)", "144.640 (CN)", "144.660 (JP)" };
#define NE(a) ((int)(sizeof a / sizeof a[0]))

static struct {
    uint8_t rx_on, want_dstar, st, kind, asked;
    uint32_t t_poll, t_beacon, t_holdoff, t_state, t_gps;
    int32_t lat, lon; uint8_t gps_ok, have_pos; int16_t course, speed; int32_t alt;
    int16_t sb_course; uint32_t sb_t;       /* smart beaconing: the course of the last beacon, its time */
    /* transmit queue: frames (AFSK) or one D-PRS beacon */
    uint8_t q[4][APRS_MAXFRAME]; uint16_t qn[4]; uint8_t qk[4]; int qh, qt;
    uint8_t bits[BITS_MAX]; int nbits;
    struct afsk_tx at; struct gmsk_tx gt;
    uint32_t msgno;
    char dmy[10];                           /* the MY call of the D-STAR header heard last */
    char why[60];
} A;
uint32_t aprs_tx_frames, aprs_tx_refused, aprs_rx_taken, aprs_beacons;   /* (tests) */
uint8_t aprs_tx_last[APRS_MAXFRAME]; uint16_t aprs_tx_last_n;           /* (tests) the frame sent last (no FCS) */

static int cfg_eff_call(char *o, int cap)                  /* MENU > APRS > My call, else MENU > Spots > My call */
{
    const char *c = aprs_cfg.call[0] ? aprs_cfg.call : rad_sp_call;
    snprintf_(o, cap, "%s", c);
    return c[0] != 0;
}
static void put_key(const char *k, const char *v)
{
    char kv[O705_SETTING_MAX];
    memset(kv, 0, sizeof kv); snprintf_(kv, (int)sizeof kv, "%s=%s", k, v);
    app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0);
}
static void put_int(const char *k, int v) { char t[12]; snprintf_(t, sizeof t, "%d", v); put_key(k, t); }
static const char *const keys[] = { "aprs", "aprstx", "aprscall", "aprssym", "aprscmt", "aprspath", "aprsint", "aprspos", "aprslat", "aprslon", "aprsfreq", "dprs", "dprsr1", "dprsr2" };
static int req_i = -1; static uint32_t req_t, req_on;
void aprs_request_keys(void) { req_i = 0; }     /* (asked one by one from aprs_poll: the command queue is not flooded at the start) */
static void request_step(uint32_t now)
{
    struct o705_setting s;
    if (!rad_on) { req_on = 0; return; }
    if (!req_on) req_on = ms_stamp_of(now);
    if (req_i < 0 || req_i >= NE(keys) || now - req_on < 20000u || now - req_t < 100u) return;   /* (20 s after the receiver started: not in the start-up rush of RX_START, the state, the scope) */
    req_t = now;
    memset(&s, 0, sizeof s); snprintf_(s.kv, (int)sizeof s.kv, "%s", keys[req_i]);
    if (app_cmd(O705_MSG_SETTINGS_GET, &s, sizeof s, 0) == 0) req_i++;
}
static int atoi_(const char *v, int *o) { int x = 0, n = 0; if (!*v) return 0; for (; *v; v++) { if (*v < '0' || *v > '9') return 0; x = x * 10 + (*v - '0'); n++; } *o = x; return n > 0; }
/* "51.10200" / "-17.0388" degrees -> micro-degrees; 1 = ok */
static int deg_parse(const char *s, int32_t *o, int lim)
{
    int neg = 0, d = 0, f = 0, fd = 0;
    if (*s == '-') { neg = 1; s++; }
    if (*s < '0' || *s > '9') return 0;
    while (*s >= '0' && *s <= '9') { d = d * 10 + (*s++ - '0'); if (d > lim) return 0; }
    if (*s == '.') { s++; while (*s >= '0' && *s <= '9') { if (fd < 6) { f = f * 10 + (*s - '0'); fd++; } s++; } }
    if (*s) return 0;
    while (fd < 6) { f *= 10; fd++; }
    *o = (d * 1000000 + f) * (neg ? -1 : 1);
    return d * 1000000 + f <= lim * 1000000;
}
static void fixed_pos(void)
{
    int32_t la, lo;
    if (aprs_cfg.pos == 1 && deg_parse(aprs_cfg.lat, &la, 90) && deg_parse(aprs_cfg.lon, &lo, 180)) { A.lat = la; A.lon = lo; A.have_pos = 1; }
    else if (aprs_cfg.pos == 1) A.have_pos = 0;
}
static void me_changed(void) { char c[12]; cfg_eff_call(c, sizeof c); snprintf_(aprs_db.mycall, sizeof aprs_db.mycall, "%s", c); aprs_db_set_me(A.lat, A.lon, A.have_pos); }
int aprs_load_key(const char *k, const char *v)            /* EV_SETTING of an APRS key: 1 = taken (menu.c set_load_key) */
{
    int x;
    if (streq(k, "aprs") && atoi_(v, &x)) aprs_cfg.on = x != 0;
    else if (streq(k, "aprstx") && atoi_(v, &x)) aprs_cfg.tx = x != 0;
    else if (streq(k, "aprscall")) snprintf_(aprs_cfg.call, sizeof aprs_cfg.call, "%s", v);
    else if (streq(k, "aprssym")) { for (x = 0; x < NE(sym_tab); x++) if (streq(v, sym_tab[x])) aprs_cfg.sym = x; }
    else if (streq(k, "aprscmt")) snprintf_(aprs_cfg.cmt, sizeof aprs_cfg.cmt, "%s", v);
    else if (streq(k, "aprspath") && atoi_(v, &x) && x < NE(path_tab)) aprs_cfg.path = x;
    else if (streq(k, "aprsint") && atoi_(v, &x) && x < NE(every_tab)) aprs_cfg.every = x;
    else if (streq(k, "aprspos") && atoi_(v, &x)) aprs_cfg.pos = x != 0;
    else if (streq(k, "aprslat")) snprintf_(aprs_cfg.lat, sizeof aprs_cfg.lat, "%s", v);
    else if (streq(k, "aprslon")) snprintf_(aprs_cfg.lon, sizeof aprs_cfg.lon, "%s", v);
    else if (streq(k, "aprsfreq") && atoi_(v, &x) && x < NE(freq_tab)) aprs_cfg.freq = x;
    else if (streq(k, "dprs") && atoi_(v, &x)) aprs_cfg.dprs = x != 0;
    else if (streq(k, "dprsr1")) snprintf_(aprs_cfg.r1, sizeof aprs_cfg.r1, "%s", v);
    else if (streq(k, "dprsr2")) snprintf_(aprs_cfg.r2, sizeof aprs_cfg.r2, "%s", v);
    else return 0;
    fixed_pos(); me_changed();
    return 1;
}
uint32_t aprs_freq(void) { return freq_tab[aprs_cfg.freq % NE(freq_tab)]; }
int aprs_on_freq(void) { uint32_t f = aprs_freq(); return rad_on && rad_mode == MIF_FM && (rad_hz > f ? rad_hz - f : f - rad_hz) < 1000u; }
void aprs_qsy(void) { rad_set_freq(aprs_freq()); rad_mode_set(MIF_FM); rad_say("APRS: %s FM", freq_name[aprs_cfg.freq % NE(freq_tab)]); }
int aprs_my_pos(int32_t *lat, int32_t *lon) { *lat = A.lat; *lon = A.lon; return A.have_pos; }

/* ---------------------------------------------------------------- my position: EV_GPS */
void aprs_gps_event(const struct o705_gps *g)
{
    A.gps_ok = g->fix != 0; A.t_gps = ms_now();
    if (aprs_cfg.pos == 0 && g->fix) {
        A.lat = g->lat_e7 / 10; A.lon = g->lon_e7 / 10; A.have_pos = 1;
        A.course = g->course_deg == 0xFFFFu ? -1 : (int16_t)g->course_deg; A.speed = (int16_t)(g->speed_kmh10 / 10u); A.alt = g->alt_m;
        aprs_db_set_me(A.lat, A.lon, 1);
    }
}

/* ---------------------------------------------------------------- transmit */
static int q_push(int kind, const uint8_t *f, int n)
{
    if (A.qh - A.qt >= 4 || n > APRS_MAXFRAME) return -1;
    memcpy(A.q[A.qh % 4], f, (size_t)n); A.qn[A.qh % 4] = (uint16_t)n; A.qk[A.qh % 4] = (uint8_t)kind; A.qh++;
    return 0;
}
static const char *tx_block(int kind)                       /* why a transmission may not start now (0 = it may) */
{
    struct aprs_rx_status rs;
    if (!aprs_cfg.on) return "APRS is off (MENU > APRS)";
    if (!aprs_cfg.tx) return "APRS transmit is off (MENU > APRS > Transmit)";
    if (!rad_tx_en) return "TX not enabled (MENU > Receiver > TX enable)";
    if (!rad_on) return "the receiver is off";
    if (rad_mode != MIF_FM) return "not in FM";
    if (kind == 0 && !aprs_on_freq()) return "not on the APRS frequency (QSY)";
    if (rad_tx_st == 2) return "transmitting";
    if (aprs_rx_status(&rs) && rs.dcd) return "channel busy";
    return 0;
}
int aprs_queue_frame(const char *info)                     /* my call > APZ705 via the path : info */
{
    char c[12]; uint8_t f[APRS_MAXFRAME]; int n;
    if (!cfg_eff_call(c, sizeof c)) { rad_say("APRS: no call (MENU > APRS > My call)"); return -1; }
    n = ax25_encode(c, "APZ705", path_tab[aprs_cfg.path % NE(path_tab)], info, f, sizeof f);
    if (n < 0) { rad_say("APRS: call %s not usable (A-Z 0-9, up to 6, SSID 0..15)", c); return -1; }
    if (q_push(0, f, n)) { rad_say("APRS: transmit queue full"); return -1; }
    return 0;
}
int aprs_beacon_text(char *o, int cap)                     /* "=DDMM.mmN/DDDMM.mmE>CCC/SSS/A=xxxxxx comment" */
{
    char p[24]; int n;
    const char *s = sym_tab[aprs_cfg.sym % NE(sym_tab)];
    if (!A.have_pos) return 0;
    aprs_pos_text(A.lat, A.lon, s[0], s[1], p, sizeof p);
    n = snprintf_(o, cap, "=%s", p);
    if (aprs_cfg.pos == 0 && A.gps_ok && A.course >= 0 && A.speed > 2) n += snprintf_(o + n, cap - n, "%03d/%03d", A.course % 360, A.speed * 1000 / 1852);
    if (aprs_cfg.pos == 0 && A.gps_ok && A.alt) n += snprintf_(o + n, cap - n, "/A=%06d", A.alt < 0 ? 0 : A.alt * 3281 / 1000);
    if (aprs_cfg.cmt[0]) n += snprintf_(o + n, cap - n, "%s%s", n && o[n - 1] != '>' ? " " : "", aprs_cfg.cmt);
    return n;
}
int aprs_beacon_now(void)
{
    char t[120]; const char *w = tx_block(0);
    if (w) { rad_say("APRS beacon: %s", w); aprs_tx_refused++; return -1; }
    if (!aprs_beacon_text(t, sizeof t)) { rad_say("APRS beacon: no position (GPS fix or MENU > APRS > Position fixed)"); aprs_tx_refused++; return -1; }
    if (aprs_queue_frame(t)) return -1;
    A.t_beacon = ms_now(); A.sb_course = A.course; aprs_beacons++;
    rad_say("APRS beacon queued");
    return 0;
}
int aprs_dprs_now(void)
{
    char c[12], tnc[140], line[160], t[120]; uint8_t h[DSTAR_HDR_BYTES]; const char *w = tx_block(1);
    if (w) { rad_say("D-PRS beacon: %s", w); aprs_tx_refused++; return -1; }
    if (!cfg_eff_call(c, sizeof c) || !aprs_beacon_text(t, sizeof t)) { rad_say("D-PRS beacon: call and position needed"); aprs_tx_refused++; return -1; }
    snprintf_(tnc, sizeof tnc, "%s>API705,DSTAR*:%s", c, t);
    dprs_make(tnc, line, sizeof line);
    { char my[9]; int i = 0; for (; c[i] && c[i] != '-' && i < 8; i++) my[i] = c[i]; my[i] = 0;
      dstar_hdr_make(h, aprs_cfg.r2, aprs_cfg.r1, "CQCQCQ", my, "705"); }
    A.nbits = dstar_tx_bits(h, line, aprs_cfg.cmt, 42, A.bits, BITS_MAX);
    if (!A.nbits) return -1;
    { uint8_t mark = 1; if (q_push(1, &mark, 1)) return -1; }
    rad_say("D-PRS beacon queued (GMSK, %u Hz)", rad_hz);
    return 0;
}
int aprs_send_msg(const char *to, const char *text)
{
    char t[100], c[12], id[6]; int i;
    if (!cfg_eff_call(c, sizeof c) || !to[0] || !text[0]) return -1;
    snprintf_(id, sizeof id, "%u", (unsigned)(++A.msgno % 1000u));
    i = aprs_msg_add(c, to, text, id, 1, ms_now());
    aprs_db.msg[i].tries = 0; aprs_db.msg[i].t_next = ms_now();
    snprintf_(t, sizeof t, ":%-9s:%s{%s", to, text, id);
    return 0;
}
static void msg_retry(uint32_t now)                         /* the outgoing messages without an ack: up to 3 tries, 30 s apart */
{
    for (int i = 0; i < aprs_db.nmsg; i++) {
        struct aprs_msg *m = &aprs_db.msg[i];
        char t[100];
        if (!m->out || m->acked || m->tries >= 3 || (int32_t)(now - m->t_next) < 0 || !aprs_cfg.on || !aprs_cfg.tx || !rad_tx_en || A.qh != A.qt) continue;
        snprintf_(t, sizeof t, ":%-9s:%s{%s", m->to, m->text, m->id);
        if (aprs_queue_frame(t) == 0) { m->tries++; m->t_next = now + 30000u; aprs_db.seq++; }
        return;
    }
}
struct o705_txaring *aprs_txa(void) { return (struct o705_txaring *)O705_TXA_AREA; }
enum { S_IDLE, S_OPEN, S_KEY, S_ON, S_END };
static int fill_ring(void)                                  /* as many samples as fit; 1 = all written (eos set) */
{
    struct o705_txaring *r = aprs_txa();
    int16_t *d = O705_TXA_DATA(r);
    int16_t tmp[256];
    for (;;) {
        uint32_t room = O705_TXA_SAMPLES - (r->head - r->tail), n;
        if (room < 256u) return 0;
        n = (uint32_t)(A.kind ? gmsk_tx_run(&A.gt, tmp, 256) : afsk_tx_run(&A.at, tmp, 256));
        for (uint32_t i = 0; i < n; i++) d[(r->head + i) % O705_TXA_SAMPLES] = tmp[i];
        r->head = r->head + n;
        if (n < 256u) { r->eos = 1; return 1; }
        api_sample();
    }
}
static void tx_step(uint32_t now)
{
    struct o705_txaring *r = aprs_txa();
    switch (A.st) {
    case S_IDLE: {
        const char *w;
        if (A.qh == A.qt || (int32_t)(now - A.t_holdoff) < 0) return;
        if ((w = tx_block(A.qk[A.qt % 4]))) {
            if (now - A.t_state > 60000u) { A.qt++; rad_say("APRS: a queued transmission dropped (%s)", w); A.t_state = now; }
            return;
        }
        A.kind = A.qk[A.qt % 4];
        if (A.kind == 0) {
            A.nbits = hdlc_bits(A.q[A.qt % 4], A.qn[A.qt % 4], TXDELAY_FLAGS, TAIL_FLAGS, A.bits, BITS_MAX);
            afsk_tx_init(&A.at, A.bits, A.nbits, aprs_cfg.dev);
            memcpy(aprs_tx_last, A.q[A.qt % 4], A.qn[A.qt % 4]); aprs_tx_last_n = A.qn[A.qt % 4];
        } else gmsk_tx_init(&A.gt, A.bits, A.nbits);
        { struct o705_stream_open o = { O705_STREAM_TX_AUDIO, O705_RING_TXA, O705_TXA_FMT_FMFREQ, 0, 48000u }; r->magic = 0; app_cmd(O705_MSG_STREAM_OPEN, &o, sizeof o, 0); }
        A.st = S_OPEN; A.t_state = now;
        return; }
    case S_OPEN:
        if (r->magic != O705_TXA_MAGIC) { if (now - A.t_state > 2000u) { rad_say("APRS: the transmit stream did not open"); A.st = S_END; } return; }
        fill_ring();
        if (rad_tx_data()) { rad_say("APRS: transmit refused"); aprs_tx_refused++; A.st = S_END; return; }
        A.st = S_KEY; A.t_state = now;
        return;
    case S_KEY:
        if (rad_tx_st == 2) { A.st = S_ON; A.t_state = now; aprs_tx_frames++; log_printf("aprs: transmitting (%s, %d bits)", A.kind ? "D-PRS GMSK" : "AFSK", A.nbits); return; }
        if (now - A.t_state > 3000u || (!rad_tx_keyed() && now - A.t_state > 300u)) { aprs_tx_refused++; log_printf("aprs: the key-up did not happen"); A.st = S_END; }
        return;
    case S_ON:
        if (!r->eos) fill_ring();
        if (rad_tx_st != 2 || now - A.t_state > 10000u) { if (rad_tx_st == 2) rad_tx_stop_any(); A.st = S_END; }
        return;
    case S_END:
    default: {
        struct o705_set_u8 c = { O705_RING_TXA, { 0, 0, 0 } };
        app_cmd(O705_MSG_STREAM_CLOSE, &c, sizeof c, 0);
        if (A.qh != A.qt) A.qt++;
        A.st = S_IDLE; A.t_holdoff = now + HOLDOFF_MS; A.t_state = now;
        return; }
    }
}

/* ---------------------------------------------------------------- receive */
static void ack(const char *to, const char *id)
{
    char t[40];
    snprintf_(t, sizeof t, ":%-9s:ack%s", to, id);
    if (aprs_cfg.on && aprs_cfg.tx && rad_tx_en) aprs_queue_frame(t);       /* (queued: it goes when the channel is clear, tx_step) */
}
static void take_dprs(const char *line, uint32_t now)       /* a D-PRS / GPS-A sentence of the slow data */
{
    struct aprs_pkt p; struct o705_utc u; uint32_t utc = api_utc_get(&u) ? u.unix_s : 0;
    if (!memcmp(line, "$$CRC", 5)) {                         /* "$$CRCxxxx,SRC>DST,PATH:info" -> an APRS packet of SRC */
        const char *t = line + 10, *gt, *co; struct ax25_frame a; int n = 0;
        if (!dprs_check(line)) return;
        memset(&a, 0, sizeof a);
        for (gt = t; *gt && *gt != '>'; gt++) { }
        for (co = gt; *co && *co != ':'; co++) { }
        if (!*gt || !*co || gt - t > 9) return;
        memcpy(a.src, t, (size_t)(gt - t));
        for (const char *q = gt + 1; q < co && *q != ',' && n < 9; q++) a.dst[n++] = *q;
        n = 0;
        while (co[1 + n] && co[1 + n] != '\r' && n < 256) { a.info[n] = co[1 + n]; n++; }
        a.ninfo = (uint16_t)n; a.ctrl = 3; a.pid = 0xF0;
        snprintf_(a.digi[0], 10, "DSTAR"); a.ndigi = 1; a.digi_h[0] = 1;
        aprs_db_frame(&a, now, utc, SRC_DPRS, 0, 0);
    } else if (line[0] == '$' && !aprs_parse(line, (int)strlen(line), "", &p) && A.dmy[0]) {
        aprs_db_put(A.dmy, 0, "D-STAR GPS-A", &p, now, utc, SRC_DPRS);
    }
}
static void take(uint32_t now)
{
    struct aprs_heard h; struct ax25_frame a; struct o705_utc u;
    int k = 0;
    while (k++ < 8 && aprs_rx_take(&h)) {
        uint32_t utc = api_utc_get(&u) ? u.unix_s : 0;
        aprs_rx_taken++;
        if (h.src == SRC_APRS) {
            char at[10], ai[6];
            if (ax25_decode(h.f, h.n, &a)) continue;
            if (aprs_db_frame(&a, now, utc, SRC_APRS, at, ai) >= 0 && at[0]) ack(at, ai);
            { int m = aprs_db.nmsg - 1; if (at[0] && m >= 0) rad_say("APRS message from %s: %s", aprs_db.msg[m].from, aprs_db.msg[m].text); }
        } else if (h.src == SRC_DSTAR && h.n == DSTAR_HDR_BYTES) {
            struct dstar_hdr d; char path[40];
            dstar_hdr_parse(h.f, &d);
            snprintf_(A.dmy, sizeof A.dmy, "%s", d.my);
            snprintf_(path, sizeof path, "UR %s R1 %s R2 %s", d.ur, d.rpt1, d.rpt2);
            if (d.my[0]) aprs_db_put(d.my, 0, path, 0, now, utc, SRC_DSTAR);
        } else if (h.src == SRC_DPRS) {
            char line[APRS_MAXFRAME + 1];
            memcpy(line, h.f, h.n); line[h.n] = 0;
            if (h.n == 20 && line[0] != '$') {               /* the 20-character slow-data message of a DV transmission */
                if (A.dmy[0]) { int i = aprs_find(A.dmy); if (i >= 0) { snprintf_(aprs_db.st[i].status, sizeof aprs_db.st[i].status, "%s", line); aprs_db.st[i].seq = ++aprs_db.seq; } }
            } else take_dprs(line, now);
        }
    }
}
static void rx_control(void)
{
    int want = aprs_cfg.on && rad_on && rad_mode == MIF_FM && !dgv_running && !ts_active() && ui_cur != SC_DIGI;
    struct aprs_rx_status s;
    int on = aprs_rx_status(&s);
    if (want && (!on || s.dstar != (aprs_cfg.dprs != 0))) {
        if (aprs_rx_start(aprs_cfg.dprs) == 0) A.rx_on = 1;
    } else if (!want && on) { aprs_rx_stop(); A.rx_on = 0; }
}
static void beacon_timer(uint32_t now)
{
    int every = every_tab[aprs_cfg.every % NE(every_tab)];
    if (!aprs_cfg.on || !aprs_cfg.tx || every == 0 || tx_block(0) || !A.have_pos) return;
    if (every > 0) { if (!A.t_beacon || now - A.t_beacon >= (uint32_t)every * 60000u) aprs_beacon_now(); return; }
    {   /* smart beaconing (HamHUD's rules, fixed: slow 5 km/h 30 min, fast 90 km/h 3 min, turn 28 deg + 255 / speed, at least 30 s) */
        uint32_t rate, since = now - A.t_beacon; int sp = A.speed < 0 ? 0 : A.speed;
        if (sp <= 5) rate = 1800u; else if (sp >= 90) rate = 180u; else rate = 180u * 90u / (uint32_t)sp;
        if (!A.t_beacon || since >= rate * 1000u) { aprs_beacon_now(); return; }
        if (sp > 5 && A.course >= 0 && A.sb_course >= 0 && since >= 30000u) {
            int d = A.course - A.sb_course; if (d < 0) d = -d; if (d > 180) d = 360 - d;
            if (d >= 28 + 255 / sp) aprs_beacon_now();
        }
    }
}
uint32_t aprs_poll_n;
/* the entries the emulator tests call (emu/fw/test_fw_aprs.py): kept by the linker (--gc-sections) through this table */
int aprs_dump(void); int aprsv_map_z(void); uint32_t aprsv_map_cu(void), aprsv_map_cv(void);
void *volatile const aprs_test_entries[] = { (void *)aprs_dump, (void *)aprs_rx_feed_iq, (void *)aprsv_map_z, (void *)aprsv_map_cu, (void *)aprsv_map_cv, (void *)aprs_m_str_set, (void *)aprs_m_put, (void *)aprs_beacon_now, (void *)aprs_dprs_now, (void *)aprs_qsy, (void *)aprsv_action };
void aprs_poll(uint32_t now)
{
    if (!A.asked) { A.asked = 1; fixed_pos(); me_changed(); (void)aprs_test_entries[0]; }
    request_step(now);
    take(now);
    tx_step(now);
    if (now - A.t_poll < 250u) return;
    A.t_poll = now; aprs_poll_n++;
    rx_control();
    beacon_timer(now);
    msg_retry(now);
}
int aprs_txa_busy(void) { return A.st != S_IDLE || A.qh != A.qt; }
int aprs_beacon_armed(void) { return aprs_cfg.on && aprs_cfg.tx && every_tab[aprs_cfg.every % NE(every_tab)] != 0; }   /* 20261222v94: a beacon goes out by itself (idle.c: never auto power off) */

/* ---------------------------------------------------------------- MENU > APRS (menu.c: ids I_APRS0 + k) */
enum { M_ON, M_TX, M_CALL, M_SYM, M_CMT, M_PATH, M_EVERY, M_POS, M_LAT, M_LON, M_FREQ, M_DPRS, M_R1, M_R2, M_MTO, M_MTXT, M_MSEND, M_BCN, M_DBCN, M_SCR, M_MAP, M_STAT, M_N };
static const char *const m_name[M_N] = { "APRS", "Transmit", "My call-SSID", "Symbol", "Comment", "Path", "Beacon", "Position", "Fixed latitude",
                                         "Fixed longitude", "Frequency", "D-PRS receive", "D-STAR RPT1", "D-STAR RPT2", "Message to", "Message text",
                                         "Send message", "Beacon now", "D-PRS beacon now", "APRS screen", "Map", "Status" };
/* kinds as menu.c's K_ENUM 0, K_INT 1, K_BOOL 2, K_ACT 3, K_RO 4, K_STR 5 */
static const uint8_t m_kind[M_N] = { 2, 2, 5, 0, 5, 0, 0, 0, 5, 5, 0, 2, 5, 5, 5, 5, 3, 3, 3, 3, 3, 4 };
int aprs_m_n(void) { return M_N; }
const char *aprs_m_name(int k) { return k >= 0 && k < M_N ? m_name[k] : "?"; }
int aprs_m_kind(int k) { return k >= 0 && k < M_N ? m_kind[k] : 4; }
int aprs_m_enum_n(int k)
{
    switch (k) { case M_SYM: return NE(sym_tab); case M_PATH: return NE(path_tab); case M_EVERY: return NE(every_tab); case M_POS: return 2; case M_FREQ: return NE(freq_tab); default: return 2; }
}
int aprs_m_get(int k)
{
    switch (k) {
    case M_ON: return aprs_cfg.on; case M_TX: return aprs_cfg.tx; case M_SYM: return aprs_cfg.sym; case M_PATH: return aprs_cfg.path;
    case M_EVERY: return aprs_cfg.every; case M_POS: return aprs_cfg.pos; case M_FREQ: return aprs_cfg.freq; case M_DPRS: return aprs_cfg.dprs;
    default: return 0;
    }
}
void aprs_m_put(int k, int v)
{
    switch (k) {
    case M_ON: aprs_cfg.on = v != 0; put_int("aprs", aprs_cfg.on); break;
    case M_TX: aprs_cfg.tx = v != 0; put_int("aprstx", aprs_cfg.tx); break;
    case M_SYM: aprs_cfg.sym = v % NE(sym_tab); put_key("aprssym", sym_tab[aprs_cfg.sym]); break;
    case M_PATH: aprs_cfg.path = v % NE(path_tab); put_int("aprspath", aprs_cfg.path); break;
    case M_EVERY: aprs_cfg.every = v % NE(every_tab); put_int("aprsint", aprs_cfg.every); break;
    case M_POS: aprs_cfg.pos = v != 0; put_int("aprspos", aprs_cfg.pos); fixed_pos(); me_changed(); break;
    case M_FREQ: aprs_cfg.freq = v % NE(freq_tab); put_int("aprsfreq", aprs_cfg.freq); break;
    case M_DPRS: aprs_cfg.dprs = v != 0; put_int("dprs", aprs_cfg.dprs); break;
    default: break;
    }
}
void aprs_m_label(int k, int v, char *o, int cap)
{
    switch (k) {
    case M_SYM: snprintf_(o, cap, "%s %s", sym_tab[v % NE(sym_tab)], sym_name[v % NE(sym_tab)]); return;
    case M_PATH: snprintf_(o, cap, "%s", path_tab[v % NE(path_tab)][0] ? path_tab[v % NE(path_tab)] : "(none, direct)"); return;
    case M_EVERY: { int e = every_tab[v % NE(every_tab)]; if (e < 0) snprintf_(o, cap, "smart beaconing (GPS)"); else if (!e) snprintf_(o, cap, "manual (BCN key)"); else snprintf_(o, cap, "every %d min", e); return; }
    case M_POS: snprintf_(o, cap, "%s", v ? "fixed (below)" : "GPS (MENU > Time > GPS on)"); return;
    case M_FREQ: snprintf_(o, cap, "%s MHz", freq_name[v % NE(freq_tab)]); return;
    default: snprintf_(o, cap, "%s", v ? "ON" : "off"); return;
    }
}
static char *m_str(int k)
{
    switch (k) {
    case M_CALL: return aprs_cfg.call; case M_CMT: return aprs_cfg.cmt; case M_LAT: return aprs_cfg.lat; case M_LON: return aprs_cfg.lon;
    case M_R1: return aprs_cfg.r1; case M_R2: return aprs_cfg.r2; case M_MTO: return aprs_cfg.mto; default: return aprs_cfg.mtext;
    }
}
static const char cs_call[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-";
static const char cs_deg[] = "0123456789.-";
static const char cs_rpt[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ";
static const char cs_txt[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_.!@#$%&*+=/?,:;'\"()[]<>^";
void aprs_m_str_info(int k, int *max, const char **cs)
{
    switch (k) {
    case M_CALL: case M_MTO: *max = 9; *cs = cs_call; return;
    case M_LAT: case M_LON: *max = 11; *cs = cs_deg; return;
    case M_R1: case M_R2: *max = 8; *cs = cs_rpt; return;
    case M_CMT: *max = 40; *cs = cs_txt; return;
    default: *max = 60; *cs = cs_txt; return;
    }
}
void aprs_m_str_get(int k, char *o, int cap, int shown)
{
    const char *s = m_str(k);
    if (shown && !s[0]) snprintf_(o, cap, "%s", k == M_CALL ? (rad_sp_call[0] ? "(My call of Spots)" : "(not set)") : "(none)");
    else snprintf_(o, cap, "%s", s);
}
int aprs_m_str_set(int k, const char *v)                   /* 0 = taken */
{
    static const char *const key[M_N] = { 0, 0, "aprscall", 0, "aprscmt", 0, 0, 0, "aprslat", "aprslon", 0, 0, "dprsr1", "dprsr2" };
    char *d = m_str(k); int32_t x; uint8_t f[40];
    if (k == M_CALL && v[0] && ax25_encode(v, "APRS", 0, "x", f, sizeof f) < 0) { rad_say("My call: up to 6 letters / digits, SSID -0..-15"); return -1; }
    if ((k == M_LAT || k == M_LON) && v[0] && !deg_parse(v, &x, k == M_LAT ? 90 : 180)) { rad_say("%s: degrees, e.g. %s", m_name[k], k == M_LAT ? "51.1020" : "-17.0388"); return -1; }
    snprintf_(d, k == M_CMT ? 44 : k == M_MTXT ? 68 : k == M_CALL ? 12 : k == M_LAT || k == M_LON ? 14 : 10, "%s", v);
    if (k < M_N && k <= M_R2 && key[k]) put_key(key[k], d);
    fixed_pos(); me_changed();
    return 0;
}
void aprs_m_act(int k)
{
    switch (k) {
    case M_MSEND:
        if (!aprs_cfg.mto[0] || !aprs_cfg.mtext[0]) { rad_say("APRS message: set Message to and Message text first"); return; }
        if (aprs_send_msg(aprs_cfg.mto, aprs_cfg.mtext) == 0) rad_say("APRS message to %s queued (3 tries until the ack)", aprs_cfg.mto);
        return;
    case M_BCN: aprs_beacon_now(); return;
    case M_DBCN: aprs_dprs_now(); return;
    case M_SCR: ui_go(SC_APRS); return;
    case M_MAP: ui_go(SC_MAP); return;
    default: return;
    }
}
void aprs_m_ro(int k, char *o, int cap)
{
    struct aprs_rx_status s;
    (void)k;
    aprs_rx_status(&s);
    snprintf_(o, cap, "%s, %u frames (%u FCS bad), %u stations%s, TX %u", s.on ? "receiving" : aprs_cfg.on ? "waiting (FM, no DIGI)" : "off", s.frames, s.crc_bad,
              (unsigned)aprs_db.nst, s.dstar ? ", D-STAR on" : "", aprs_tx_frames);
}
