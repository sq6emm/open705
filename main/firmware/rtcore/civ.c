/* open705 product firmware - the CI-V engine of the external sessions (milestone M4 WP-A, docs/M4_PLAN.md; interface rtcore/ext.h).
 *
 * Address A4 (the IC-705's default), any controller address, no echo, transceive off. Frames FE FE <to> <from> <cmd> [sub] [data] FD;
 * frames to another address than A4 / 00 are ignored. Every command reaches the RT-core through ext_cmd() - the same path, checks
 * and rules as the framed API (lease, ownership, the transmitter's interlocks). Reads are answered from the RT-core's last EV_STATE /
 * EV_METER (extport.c cache); a control command takes the session's lease implicitly (15 s, renewed by every frame to A4) and answers
 * FA when another session holds it, the policy is read only, or the RT-core refused.
 *
 *   03 / 05          read / set the frequency (5 BCD bytes, 1 Hz, little-endian pairs; 05 takes 4 bytes too)
 *   04 / 06          read / set the mode (00 LSB 01 USB 02 AM 03 CW 04 RTTY 05 FM 06 WFM 07 CW-R 08 RTTY-R 17 DV; filter 1..3); 06
 *                    clears the data mode as the radio does
 *   1A 06            data mode read (dd ff) / set (dd 00 | 01 [ff]): USB-D / LSB-D / AM-D / FM-D of the API
 *   25 00 / 01       the selected / unselected VFO's frequency (read; set with 5 BCD bytes)
 *   26 00 / 01       the selected / unselected VFO's mode, data mode, filter (read: mm dd ff; set: mm [dd [ff]], dd 00 / 01; a filter
 *                    left out = the VFO's own)
 *   1C 00            PTT: read 00 / 01; 01 = TX_ARM(mode of the receiver, power 14 0A) then PTT(on, heartbeat 500 ms), FB / FA after the
 *                    ACK; the heartbeat goes every 150 ms only while the link is up, the lease is held, the last CI-V byte came less than
 *                    15 s ago and PTT is wanted; 00 = PTT(off), TX_ABORT 200 ms later. Needs EXT_POL_CIVPTT (USB: always; WLAN civ_ptt=1)
 *   15 02            S-meter 0000..0241 (S9 = 0120, S9+60 = 0241; IARU R1: S9 -73 dBm HF, -93 dBm from 30 MHz, 6 dB per S unit)
 *   15 11 / 12 / 15  PO (0213 = 100 % of 10 W) / SWR (0000 1.0, 0048 1.5, 0080 2.0, 0120 3.0) / Vd (0013 = 10 V, 0241 = 16 V)
 *   14 0A            RF power 0000..0255 (RAM, clamped, default 0026 = 10 %); while keyed by this session it is sent at once
 *   14 0B            MIC gain 0000..0255 of the current slot (20261219v15, rtcore/tx.c: the mode and the source - the radio's mic or the
 *                    headset; = word 58 byte 0; set = round(v x 100 / 255) %, stored like MENU > Mic gain); out of range FA
 *   14 01 / 02 / 03  AF level / RF gain / SQL 0000..0255 (20261220v69; read = the RT-core's operator values; AF while muted is kept for
 *                    the unmute). The application does not follow these three (EV_STATE has no field for them)
 *   11               attenuator: read 00 / 20; set 00 (off) / 20 (20 dB); FA above 74.8 MHz (no attenuator there, as stock)
 *   16 02            preamp: read / set 00 off, 01 P.AMP1, 02 P.AMP2 (20261220v69)
 *   16 12            AGC: read / set 01 FAST, 02 MID, 03 SLOW; 00 = AGC OFF (open705 extension; the stock radio has no 16 12 00)
 *   16 22 / 16 40    NB / NR: read / set 00 off, 01 on (on = the UI key's levels: NB 5, NR 8)
 *                    (11 / 16 reads come from the last EV_STATE: the application follows, the `status` line shows PRE / ATT / AGC)
 *   19 00            ID: A4
 *   0F               split: read 00 / 01; set 00 (off) / 01 (on): receive on the selected VFO, transmit on the unselected one (rtcore/vfo.c)
 *   07               07 alone (VFO mode) FB; 07 00 / 01 select VFO A / B, 07 B0 exchange A and B, 07 A0 equalize (the unselected = the
 *                    selected)
 *   21 00            the RIT / dTX shift (one shift, as stock): 3 bytes - 10 Hz|1 Hz, 1 kHz|100 Hz (BCD), 00 + / 01 -; -9.999..+9.999 kHz
 *   21 01 / 21 02    RIT / dTX on (01) / off (00), read and set
 *                    (0.9, 20261218: 1C 00 01 with split transmits on the unselected VFO, with dTX at + the shift: the RT-core's
 *                    vfo_tx_hz() at the key-up; the mode = the receiver's)
 *   anything else    FA */
#include "rt.h"
#include "api.h"
#include "ext.h"

#define CIV_LEASE_MS 15000u
#define CIV_HB_MS    150u
#define CIV_PTT_HB   500u
#define CIV_SILENT   15000u
extern uint8_t tx_dbg_state;
int tx_micgain_civ(int set, unsigned v);      /* 20261219v15 (tx.h): 14 0B */
static uint32_t civ_seq = 0x40000000u;

/* ---- helpers */
static void reply(struct ext_sess *s, uint8_t to, const uint8_t *d, int n)
{
    uint8_t f[48]; int k = 0;
    if (n > (int)sizeof f - 5) return;
    f[k++] = 0xFE; f[k++] = 0xFE; f[k++] = to; f[k++] = CIV_ADDR;
    for (int i = 0; i < n; i++) f[k++] = d[i];
    f[k++] = 0xFD;
    if (s->link->space() >= k) s->link->write(f, k);
}
static void ok_(struct ext_sess *s, uint8_t to) { uint8_t b = 0xFB; reply(s, to, &b, 1); }
static void fa(struct ext_sess *s, uint8_t to) { uint8_t b = 0xFA; s->civ.fa++; reply(s, to, &b, 1); }
static uint8_t bcd(unsigned v) { return (uint8_t)((v / 10u % 10u) << 4 | v % 10u); }
static int unbcd(uint8_t b) { return (b >> 4) > 9 || (b & 15) > 9 ? -1 : (b >> 4) * 10 + (b & 15); }
static void bcd4(uint8_t *o, unsigned v) { o[0] = bcd(v / 100u); o[1] = bcd(v % 100u); }      /* 0..9999 -> "0120" = 01 20 */
static int unbcd4(const uint8_t *p) { int a = unbcd(p[0]), b = unbcd(p[1]); return a < 0 || b < 0 ? -1 : a * 100 + b; }
static void freq_bcd(uint8_t *o, uint32_t hz) { for (int i = 0; i < 5; i++) { o[i] = bcd(hz % 100u); hz /= 100u; } }
static long freq_unbcd(const uint8_t *p, int n)
{
    long hz = 0, m = 1;
    for (int i = 0; i < n; i++) { int v = unbcd(p[i]); if (v < 0) return -1; hz += v * m; m *= 100; }
    return hz;
}
static int cmd(struct ext_sess *s, uint16_t type, const void *pl, int n, uint16_t *detail)
{
    uint8_t m[8 + 16]; struct o705_hdr *h = (struct o705_hdr *)(void *)m; int st;
    h->len = (uint16_t)(8 + n); h->type = type; h->seq = ++civ_seq;
    memcpy(m + 8, pl, (unsigned)n);
    st = ext_cmd(s, m, 8 + n);
    if (detail) *detail = ext_last_detail();
    return st;
}
static int ctrl(struct ext_sess *s) { return s->lease || ext_lease(s, 1, CIV_LEASE_MS) == O705_OK; }
static int set_u8(struct ext_sess *s, uint16_t type, int v)                            /* 20261220v69: PRE / ATT / AGC / NB / NR / AF / RF / SQL */
{
    struct o705_set_u8 m = { (uint8_t)v, { 0, 0, 0 } };
    if (v < 0 || v > 255 || !ctrl(s)) return O705_EDENIED;
    return cmd(s, type, &m, sizeof m, 0);
}

/* ---- modes */
static const uint8_t api2civ[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x17, 0x00, 0x01, 0x02, 0x05 };
static int is_data(int m) { return m >= O705_MODE_LSBD && m <= O705_MODE_FMD; }
static int civ2api(int c, int data)
{
    int m;
    switch (c) {
    case 0x00: m = O705_MODE_LSB; break; case 0x01: m = O705_MODE_USB; break; case 0x02: m = O705_MODE_AM; break;
    case 0x03: m = O705_MODE_CW; break; case 0x04: m = O705_MODE_RTTY; break; case 0x05: m = O705_MODE_FM; break;
    case 0x06: m = O705_MODE_WFM; break; case 0x07: m = O705_MODE_CWR; break; case 0x08: m = O705_MODE_RTTYR; break;
    case 0x17: m = O705_MODE_DV; break;
    default: return -1;
    }
    if (data) {
        if (m == O705_MODE_LSB) return O705_MODE_LSBD;
        if (m == O705_MODE_USB) return O705_MODE_USBD;
        if (m == O705_MODE_AM) return O705_MODE_AMD;
        if (m == O705_MODE_FM) return O705_MODE_FMD;
        return -1;
    }
    return m;
}
static int set_mode_v(struct ext_sess *s, int api, int fil, int vfo)
{
    struct o705_set_mode m = { (uint8_t)api, (uint8_t)fil, { (uint8_t)vfo, 0 } };
    if (api < 0 || fil < 1 || fil > 3 || !ctrl(s)) return O705_EDENIED;
    return cmd(s, O705_MSG_SET_MODE, &m, sizeof m, 0);
}
static int set_mode(struct ext_sess *s, int api, int fil) { return set_mode_v(s, api, fil, 0); }
static int set_freq_v(struct ext_sess *s, long hz, int vfo)
{
    struct o705_set_freq f = { (uint8_t)vfo, { 0, 0, 0 }, 0 };
    if (hz < 0 || !ctrl(s)) return O705_EDENIED;
    f.hz = (uint32_t)hz;
    return cmd(s, O705_MSG_SET_FREQ, &f, sizeof f, 0);
}
static int set_freq(struct ext_sess *s, long hz) { return set_freq_v(s, hz, 0); }
static int vfo_op(struct ext_sess *s, int op, int v, int32_t val)                      /* 0.9: VFO_OP (rtcore/vfo.c) */
{
    struct o705_vfo_op o;
    if (!ctrl(s)) return O705_EDENIED;
    memset(&o, 0, sizeof o); o.op = (uint8_t)op; o.v = (uint8_t)v; o.val = val;
    return cmd(s, O705_MSG_VFO_OP, &o, sizeof o, 0);
}

/* ---- meters (IC-705 CI-V scales) */
static unsigned smeter(const struct o705_meter *m, uint32_t hz)
{
    int s9 = hz >= 30000000u ? -930 : -730, d = m->dbm_x10, v;                     /* dBm x 10 */
    if (d <= s9 - 540) return 0;
    if (d <= s9) v = (d - (s9 - 540)) * 120 / 540;                                   /* S0..S9: 54 dB -> 0..120 */
    else v = 120 + (d - s9) * 121 / 600;                                             /* S9..S9+60 -> 120..241 */
    return v > 241 ? 241u : (unsigned)v;
}
static unsigned po_scale(unsigned po_x10w)                                           /* 10 W = 100 %: 0..50 % -> 0..143, 50..100 % -> 143..213 */
{
    unsigned pct10 = po_x10w * 10u;                                                  /* % x 10 (po in 0.1 W of 10 W) */
    if (pct10 <= 500u) return pct10 * 143u / 500u;
    if (pct10 >= 1000u) return 213u;
    return 143u + (pct10 - 500u) * 70u / 500u;
}
static unsigned swr_scale(unsigned x100)
{
    if (x100 <= 100u) return 0;
    if (x100 <= 150u) return (x100 - 100u) * 48u / 50u;
    if (x100 <= 200u) return 48u + (x100 - 150u) * 32u / 50u;
    if (x100 <= 300u) return 80u + (x100 - 200u) * 40u / 100u;
    { unsigned v = 120u + (x100 - 300u) * 121u / 300u; return v > 255u ? 255u : v; }
}
static unsigned vd_scale(unsigned mv)
{
    if (mv == O705_NA16) return 0;
    if (mv <= 10000u) return mv * 13u / 10000u;
    { unsigned v = 13u + (mv - 10000u) * 228u / 6000u; return v > 255u ? 255u : v; }
}

/* ---- PTT */
static int arm(struct ext_sess *s, const struct o705_state *st)
{
    struct o705_tx_arm a; uint16_t d = 0;
    memset(&a, 0, sizeof a);
    a.band_lo_hz = st->hz; a.band_hi_hz = st->hz; a.mode = st->mode;
    a.power_max_pct = (uint8_t)((s->civ.rfpwr * 100u + 127u) / 255u);
    return cmd(s, O705_MSG_TX_ARM, &a, sizeof a, &d);
}
static int ptt_on(struct ext_sess *s)
{
    const struct o705_state *st = ext_last_state();
    struct o705_ptt p = { 1, O705_PTT_SRC_SCREEN, CIV_PTT_HB };
    uint16_t d = 0; int r;
    if (!(s->policy & EXT_POL_CIVPTT) || !st || !ctrl(s)) return O705_EDENIED;
    if (s->civ.ptt_want && tx_dbg_state == 2) return O705_OK;
    if ((r = arm(s, st)) != O705_OK) { log_printf("civ: %s: PTT on refused: TX_ARM status %d detail %u", s->link->name, r, ext_last_detail()); return r; }
    r = cmd(s, O705_MSG_PTT, &p, sizeof p, &d);
    if (r != O705_OK) {
        log_printf("civ: %s: PTT on refused: status %d detail %u", s->link->name, r, d);
        { int a = cmd(s, O705_MSG_TX_ABORT, 0, 0, 0); (void)a; }                    /* (disarm) */
        return r;
    }
    s->civ.ptt_want = 1; s->civ.t_hb = ms_now(); s->civ.t_abort = 0;
    log_printf("civ: %s: PTT on (power %u/255)", s->link->name, s->civ.rfpwr);
    return O705_OK;
}
static void ptt_off(struct ext_sess *s)
{
    struct o705_ptt p = { 0, 0, 0 };
    int r = cmd(s, O705_MSG_PTT, &p, sizeof p, 0);
    (void)r;
    s->civ.ptt_want = 0;
    s->civ.t_abort = ms_now() + 200u; if (!s->civ.t_abort) s->civ.t_abort = 1;
    log_printf("civ: %s: PTT off", s->link->name);
}

/* ---- one frame: f = FE FE to from cmd ... (FD stripped), n bytes */
static void frame(struct ext_sess *s, const uint8_t *f, int n)
{
    uint8_t to = f[2], from = f[3], c = f[4], r[16];
    const uint8_t *d = f + 5; int dn = n - 5;
    const struct o705_state *st = ext_last_state();
    const struct o705_meter *mt = ext_last_meter();
    if (to != CIV_ADDR && to != 0x00) return;
    s->civ.frames++;
    if (s->lease) s->lease_until = ms_now() + s->lease_ttl;
    switch (c) {
    case 0x03:                                                                       /* read frequency */
        if (dn || !st) break;
        r[0] = 0x03; freq_bcd(r + 1, st->hz); reply(s, from, r, 6); return;
    case 0x05:                                                                       /* set frequency */
        if (dn != 5 && dn != 4) break;
        if (set_freq(s, freq_unbcd(d, dn)) != O705_OK) break;
        ok_(s, from); return;
    case 0x04:                                                                       /* read mode */
        if (dn || !st || st->mode >= sizeof api2civ) break;
        r[0] = 0x04; r[1] = api2civ[st->mode]; r[2] = st->filter ? st->filter : 1; reply(s, from, r, 3); return;
    case 0x06:                                                                       /* set mode [filter] */
        if ((dn != 1 && dn != 2) || !st) break;
        if (set_mode(s, civ2api(d[0], 0), dn == 2 ? d[1] : (st->filter ? st->filter : 1)) != O705_OK) break;
        ok_(s, from); return;
    case 0x1A:
        if (dn >= 1 && d[0] == 0x06) {                                               /* data mode */
            if (!st || st->mode >= sizeof api2civ) break;
            if (dn == 1) { r[0] = 0x1A; r[1] = 0x06; r[2] = (uint8_t)is_data(st->mode); r[3] = is_data(st->mode) ? (st->filter ? st->filter : 1) : 0; reply(s, from, r, 4); return; }
            if (dn == 2 || dn == 3) {
                int on = d[1], fil = dn == 3 && d[2] ? d[2] : (st->filter ? st->filter : 1);
                if (on > 1) break;
                if (set_mode(s, civ2api(api2civ[st->mode], on), fil) != O705_OK) break;
                ok_(s, from); return;
            }
        }
        break;
    case 0x25:                                                                       /* selected (00) / unselected (01) VFO frequency */
        if (dn < 1 || d[0] > 0x01 || !st) break;
        if (dn == 1) { struct o705_vfo v; vfo_get(&v); r[0] = 0x25; r[1] = d[0]; freq_bcd(r + 2, d[0] ? v.uhz : st->hz); reply(s, from, r, 7); return; }
        if (dn == 6 && set_freq_v(s, freq_unbcd(d + 1, 5), d[0]) == O705_OK) { ok_(s, from); return; }
        break;
    case 0x26: {                                                                     /* selected (00) / unselected (01) VFO mode, data, filter */
        struct o705_vfo v; int m, fl;
        if (dn < 1 || d[0] > 0x01 || !st) break;
        vfo_get(&v);
        m = d[0] ? v.umode : st->mode; fl = d[0] ? v.ufilter : st->filter;
        if (fl < 1 || fl > 3) fl = 1;
        if (m >= (int)sizeof api2civ) break;
        if (dn == 1) { r[0] = 0x26; r[1] = d[0]; r[2] = api2civ[m]; r[3] = (uint8_t)is_data(m); r[4] = (uint8_t)fl; reply(s, from, r, 5); return; }
        if (dn >= 2 && dn <= 4 && (dn < 3 || d[2] <= 1)
            && set_mode_v(s, civ2api(d[1], dn >= 3 ? d[2] : 0), dn == 4 && d[3] ? d[3] : fl, d[0]) == O705_OK) { ok_(s, from); return; }
        break; }
    case 0x21: {                                                                     /* 0.9: RIT / dTX shift (00), RIT on (01), dTX on (02) */
        struct o705_vfo v;
        if (dn < 1 || d[0] > 0x02) break;
        vfo_get(&v);
        if (d[0] == 0x00) {
            unsigned a = (unsigned)(v.shift_hz < 0 ? -v.shift_hz : v.shift_hz);
            if (dn == 1) { r[0] = 0x21; r[1] = 0x00; r[2] = bcd(a % 100u); r[3] = bcd(a / 100u); r[4] = v.shift_hz < 0; reply(s, from, r, 5); return; }
            if (dn == 4 && d[3] <= 1) {
                int lo = unbcd(d[1]), hi = unbcd(d[2]);
                if (lo < 0 || hi < 0) break;
                if (vfo_op(s, O705_VOP_SHIFT, 0, (d[3] ? -1 : 1) * (hi * 100 + lo)) == O705_OK) { ok_(s, from); return; }
            }
            break;
        }
        if (dn == 1) { r[0] = 0x21; r[1] = d[0]; r[2] = (v.flags & (d[0] == 1 ? O705_SV_RIT : O705_SV_DTX)) ? 1 : 0; reply(s, from, r, 3); return; }
        if (dn == 2 && d[1] <= 1 && vfo_op(s, d[0] == 1 ? O705_VOP_RIT : O705_VOP_DTX, d[1], 0) == O705_OK) { ok_(s, from); return; }
        break; }
    case 0x1C:                                                                       /* PTT */
        if (dn < 1 || d[0] != 0x00) break;
        if (dn == 1) { r[0] = 0x1C; r[1] = 0x00; r[2] = tx_dbg_state == 2 ? 1 : 0; reply(s, from, r, 3); return; }
        if (dn == 2 && d[1] == 1) { if (ptt_on(s) == O705_OK) { ok_(s, from); return; } break; }
        if (dn == 2 && d[1] == 0) { ptt_off(s); ok_(s, from); return; }
        break;
    case 0x15:                                                                       /* meters */
        if (dn != 1 || !mt || !st) break;
        r[0] = 0x15; r[1] = d[0];
        if (d[0] == 0x02) bcd4(r + 2, smeter(mt, st->hz));
        else if (d[0] == 0x11) bcd4(r + 2, tx_dbg_state == 2 ? po_scale(mt->po_x10w) : 0u);
        else if (d[0] == 0x12) bcd4(r + 2, tx_dbg_state == 2 ? swr_scale(mt->swr_x100) : 0u);
        else if (d[0] == 0x15) bcd4(r + 2, vd_scale(mt->vd_mv));
        else break;
        reply(s, from, r, 4); return;
    case 0x14:                                                                       /* RF power */
        if (dn >= 1 && d[0] == 0x0B) {                                               /* 20261219v15: MIC gain of the current slot */
            if (dn == 1 && tx_micgain_civ(0, 0) >= 0) { r[0] = 0x14; r[1] = 0x0B; bcd4(r + 2, (unsigned)tx_micgain_civ(0, 0)); reply(s, from, r, 4); return; }
            if (dn == 3) {
                int v = unbcd4(d + 1);
                if (v < 0 || v > 255 || !ctrl(s) || tx_micgain_civ(1, (unsigned)v)) break;
                ok_(s, from); return;
            }
            break;
        }
        if (dn >= 1 && d[0] >= 0x01 && d[0] <= 0x03) {                               /* 20261220v69: AF / RF gain / SQL 0000..0255 */
            static const uint16_t lt[3] = { O705_MSG_SET_AF, O705_MSG_SET_RF, O705_MSG_SET_SQL };
            if (dn == 1 && rx_level(d[0]) >= 0) { r[0] = 0x14; r[1] = d[0]; bcd4(r + 2, (unsigned)rx_level(d[0])); reply(s, from, r, 4); return; }
            if (dn == 3) {
                int v = unbcd4(d + 1);
                if (v < 0 || v > 255 || set_u8(s, lt[d[0] - 1], v) != O705_OK) break;
                ok_(s, from); return;
            }
            break;
        }
        if (dn < 1 || d[0] != 0x0A) break;
        if (dn == 1) { r[0] = 0x14; r[1] = 0x0A; bcd4(r + 2, s->civ.rfpwr); reply(s, from, r, 4); return; }
        if (dn == 3) {
            int v = unbcd4(d + 1);
            if (v < 0) break;
            s->civ.rfpwr = (uint8_t)(v > 255 ? 255 : v);
            if (s->civ.ptt_want && tx_dbg_state == 2 && st && arm(s, st) != O705_OK) break;   /* keyed: the new power now (TX_ARM while ON) */
            ok_(s, from); return;
        }
        break;
    case 0x11:                                                                       /* 20261220v69: attenuator 00 off / 20 = 20 dB */
        if (!st) break;
        if (dn == 0) { r[0] = 0x11; r[1] = (st->flags & O705_ST_ATT) ? 0x20 : 0x00; reply(s, from, r, 2); return; }
        if (dn == 1 && (d[0] == 0x00 || d[0] == 0x20) && set_u8(s, O705_MSG_SET_ATT, d[0] ? 1 : 0) == O705_OK) { ok_(s, from); return; }
        break;
    case 0x16: {                                                                     /* 20261220v69: 02 preamp, 12 AGC, 22 NB, 40 NR */
        int cur, v = -1; uint16_t t;
        if (dn < 1 || dn > 2 || !st) break;
        switch (d[0]) {
        case 0x02: t = O705_MSG_SET_PREAMP; cur = (st->flags & O705_ST_PRE2) ? 2 : (st->flags & O705_ST_PRE1) ? 1 : 0; if (dn == 2 && d[1] <= 2) v = d[1]; break;
        case 0x12: t = O705_MSG_SET_AGC; cur = (st->flags & O705_ST_AGC_MASK) >> 8; if (dn == 2 && d[1] <= 3) v = d[1]; break;   /* (00 = AGC off: open705) */
        case 0x22: t = O705_MSG_SET_NB; cur = (st->flags & O705_ST_NB) != 0; if (dn == 2 && d[1] <= 1) v = d[1] ? 5 : 0; break;   /* (levels as the UI's key) */
        case 0x40: t = O705_MSG_SET_NR; cur = (st->flags & O705_ST_NR) != 0; if (dn == 2 && d[1] <= 1) v = d[1] ? 8 : 0; break;
        default: t = 0; cur = 0; break;
        }
        if (!t) break;
        if (dn == 1) { r[0] = 0x16; r[1] = d[0]; r[2] = (uint8_t)cur; reply(s, from, r, 3); return; }
        if (v >= 0 && set_u8(s, t, v) == O705_OK) { ok_(s, from); return; }
        break; }
    case 0x19:                                                                       /* ID */
        if (dn != 1 || d[0] != 0x00) break;
        r[0] = 0x19; r[1] = 0x00; r[2] = CIV_ADDR; reply(s, from, r, 3); return;
    case 0x0F:                                                                       /* split (0.9: rtcore/vfo.c) */
        if (dn == 0) { r[0] = 0x0F; r[1] = (vfo_state_bits() & O705_SV_SPLIT) ? 0x01 : 0x00; reply(s, from, r, 2); return; }
        if (dn == 1 && d[0] <= 0x01 && vfo_op(s, O705_VOP_SPLIT, d[0], 0) == O705_OK) { ok_(s, from); return; }
        break;
    case 0x07:                                                                       /* VFO mode / select / exchange / equalize (0.9) */
        if (dn == 0) { ok_(s, from); return; }
        if (dn != 1) break;
        if (d[0] <= 0x01 && vfo_op(s, O705_VOP_SELECT, d[0], 0) == O705_OK) { ok_(s, from); return; }
        if (d[0] == 0xB0 && vfo_op(s, O705_VOP_SWAP, 0, 0) == O705_OK) { ok_(s, from); return; }
        if (d[0] == 0xA0 && vfo_op(s, O705_VOP_EQUAL, 0, 0) == O705_OK) { ok_(s, from); return; }
        break;
    }
    fa(s, from);
}

void civ_start(struct ext_sess *s)
{
    memset(&s->civ, 0, sizeof s->civ);
    s->civ.rfpwr = 26;                                                               /* 10 % */
}
void civ_rx(struct ext_sess *s, const uint8_t *b, int n)
{
    struct civ_st *c = &s->civ;
    for (int i = 0; i < n; i++) {
        uint8_t x = b[i];
        if (c->n < 2) { if (x == 0xFE) c->f[c->n++] = x; else c->n = 0; continue; }
        if (c->n == 2 && x == 0xFE) continue;                                        /* a longer preamble */
        if (x == 0xFC) { c->n = 0; c->bad++; continue; }                             /* jam */
        if (x == 0xFD) { if (c->n >= 5) frame(s, c->f, c->n); else c->bad++; c->n = 0; continue; }
        if (x == 0xFE) { c->n = 0; c->bad++; c->f[c->n++] = x; continue; }          /* a new frame inside an old one */
        if (c->n < sizeof c->f) c->f[c->n++] = x; else { c->n = 0; c->bad++; }
    }
}
void civ_poll(struct ext_sess *s)
{
    struct civ_st *c = &s->civ;
    uint32_t now = ms_now();
    if (c->ptt_want) {
        if (!s->lease || now - s->last_rx >= CIV_SILENT || tx_dbg_state != 2) {
            log_printf("civ: %s: PTT given up (%s)", s->link->name, !s->lease ? "lease gone" : tx_dbg_state != 2 ? "the transmitter went off" : "no CI-V byte for 15 s");
            c->ptt_want = 0;
            if (cmd(s, O705_MSG_TX_ABORT, 0, 0, 0) != O705_OK) { }
        } else if (now - c->t_hb >= CIV_HB_MS) {
            int r = cmd(s, O705_MSG_TX_HEARTBEAT, 0, 0, 0);
            c->t_hb = now;
            if (r != O705_OK) { log_printf("civ: %s: heartbeat refused (%d): PTT given up", s->link->name, r); c->ptt_want = 0; }
        }
    }
    if (c->t_abort && (int32_t)(now - c->t_abort) >= 0) {
        c->t_abort = 0;
        if (!c->ptt_want && tx_dbg_state) { int r = cmd(s, O705_MSG_TX_ABORT, 0, 0, 0); (void)r; }
    }
}
void civ_end(struct ext_sess *s) { (void)s; vfo_xfc_drop(); }
