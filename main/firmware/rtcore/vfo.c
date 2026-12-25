/* open705 product firmware - the VFO pair, split, RIT / dTX and XFC (API 0.9, docs/API.md 20; owner 2026-12-18 "split, RIT/dTX, XFC").
 *
 * The receiver (rx.c) keeps the SELECTED VFO: its dial frequency, mode and filter (SET_FREQ / SET_MODE with vfo 0, EV_STATE). This file
 * keeps the rest of the stock IC-705 model (Basic manual 4-2, 4-10, 4-11; CI-V reference 07, 0F, 21, 25, 26):
 *   - the UNSELECTED VFO (frequency, mode, filter): SET_FREQ vfo 1, SET_MODE rsv[0] = 1, VFO_OP SELECT / SWAP / EQUAL / QSPLIT;
 *   - which letter is selected (A / B): only a name - selecting the other letter exchanges the receiver with the unselected VFO;
 *   - split: receive on the selected VFO, transmit on the unselected one;
 *   - ONE shift of -9999..+9999 Hz for RIT and dTX (as stock): RIT on = the receiver at dial + shift (the dial and EV_STATE.hz stay the
 *     dial), dTX on = the transmitter at its VFO + shift;
 *   - XFC held: the receiver listens on the transmit frequency (split: the other VFO; simplex: the dial, + the shift with dTX: the
 *     stock "RIT monitor" too, the RIT is off while it is held).
 * The transmitter asks vfo_tx_hz() at every key-up (tx.c key_up: the sub-CPU's frequency frames, the PLL and the FPGA tuning word, the
 * IF-DSP's word 13, the band row of the RF path); give_back() retunes the receiver to rx_tuned_hz(). Every interlock and the time-out
 * of tx.c stay as they are: only the frequency changes. The receiver follows a changed offset from vfo_poll() (never while the
 * transmitter holds the IF-DSP: then after the un-key).
 * Nothing here is stored: the application keeps its settings (quick-split offset) in the settings store; the VFOs start as the receiver
 * (7.074 MHz USB) as the dial does.
 *
 * 20261225 (issue #8): the repeater DUPLEX. RAM keys the application sends (MENU > Receiver > FM / repeater / memories, a memory
 * recall, CI-V 0F 10..12 / 0D through the application's keys):
 *   duplex=0 | -<hz> | +<hz>   simplex, DUP- or DUP+ with the offset in Hz (1 Hz .. 99.999999 MHz)
 *   duprev=0 | 1               reverse: the receiver listens on the repeater INPUT (dial -/+ the offset), the transmitter keys on the dial
 * Duplex is applied in FM and FM-D only and never together with split (split = the other VFO). With duplex: TX = dial -/+ offset (reverse:
 * the dial), RX = the dial (reverse: dial -/+ offset); XFC held listens on the TX frequency as always (the stock "check the input"). The
 * transmitter asks vfo_tx_hz() at every key-up, so every guard of tx.c (enable, power, the airband / PMR446 locks, the receive gap,
 * the out-of-band warning) judges the frequency it really keys on. */
#include "rt.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "tx.h"

#define DUP_MAX_HZ 99999999
static struct { int8_t dir; uint8_t rev; int32_t ofs; } D;   /* dir 0 simplex, -1 DUP-, +1 DUP+; ofs > 0 (Hz) */

static struct {
    uint8_t sel, split, rit, dtx, xfc, gen, dirty;
    uint8_t umode, ufil;
    int16_t shift;
    uint32_t uhz;
    uint32_t ops, refused, retunes;
} V = { .umode = O705_MODE_USB, .ufil = 2, .uhz = 7074000u, .dirty = 1 };

static uint32_t clamp_hz(int64_t v) { return o705_rx_clamp(v); }   /* (20261219: the receivable ranges, o705api.h) */
static void changed(int data) { if (data) V.gen++; V.dirty = 1; rx_state_mark(); tx_vfo_note(); }

static int dup_on(void)                     /* 20261225: duplex in effect now (FM / FM-D, no split) */
{
    int m = rx_dial_mode();
    return D.dir && D.ofs && !V.split && (m == O705_MODE_FM || m == O705_MODE_FMD);
}
static int32_t dup_hz(void) { return D.dir < 0 ? -D.ofs : D.ofs; }
uint32_t vfo_tx_hz(void)
{
    int64_t b = V.split ? (int64_t)V.uhz : (int64_t)rx_dial_hz();
    if (dup_on() && !D.rev) b += dup_hz();                      /* 20261225: the repeater input */
    return clamp_hz(b + (V.dtx ? V.shift : 0));
}
int32_t vfo_rx_offset(uint32_t dial)        /* rx.c: the receiver tunes at dial + this */
{
    if (V.xfc) return (int32_t)((int64_t)vfo_tx_hz() - (int64_t)dial);
    return (V.rit ? V.shift : 0) + (dup_on() && D.rev ? dup_hz() : 0);   /* (20261225: reverse = listen on the input) */
}
uint8_t vfo_state_bits(void)
{
    return (uint8_t)((V.sel ? O705_SV_B : 0u) | (V.split ? O705_SV_SPLIT : 0u) | (V.rit ? O705_SV_RIT : 0u) | (V.dtx ? O705_SV_DTX : 0u)
                     | (V.xfc ? O705_SV_XFC : 0u) | (uint8_t)((V.gen & 7u) << O705_SV_GEN_SHIFT));
}
void vfo_get(struct o705_vfo *o)
{
    uint32_t d = rx_dial_hz();
    memset(o, 0, sizeof *o);
    o->sel = V.sel; o->flags = (uint8_t)(vfo_state_bits() & 0x1Fu); o->umode = V.umode; o->ufilter = V.ufil; o->uhz = V.uhz;
    o->shift_hz = V.shift; o->gen = V.gen; o->rx_hz = clamp_hz((int64_t)d + vfo_rx_offset(d)); o->tx_hz = vfo_tx_hz();
}

/* the receiver takes the other VFO: (selected) <-> (unselected) through the receiver's own commands (its checks, EV_STATE) */
static int exchange(void)
{
    struct o705_set_mode m; struct o705_set_freq f; int d = 0, r;
    uint32_t hz = rx_dial_hz(); uint8_t mo = (uint8_t)rx_dial_mode(), fi = (uint8_t)rx_dial_filter();
    memset(&m, 0, sizeof m); memset(&f, 0, sizeof f);
    m.mode = V.umode; m.filter = V.ufil;
    if (m.mode != mo || m.filter != fi) {
        r = rx_command(O705_MSG_SET_MODE, (const uint8_t *)&m, sizeof m, &d); tx_rx_note(O705_MSG_SET_MODE, (const uint8_t *)&m, r);
        if (r != O705_OK && r != O705_ESTATE) return r;
    }
    f.hz = V.uhz;
    r = rx_command(O705_MSG_SET_FREQ, (const uint8_t *)&f, sizeof f, &d); tx_rx_note(O705_MSG_SET_FREQ, (const uint8_t *)&f, r);
    if (r != O705_OK && r != O705_ESTATE) {                         /* (rx.c stored the dial before it failed: the old selected VFO back) */
        int r2;
        f.hz = hz; r2 = rx_command(O705_MSG_SET_FREQ, (const uint8_t *)&f, sizeof f, &d); tx_rx_note(O705_MSG_SET_FREQ, (const uint8_t *)&f, r2);
        if (m.mode != mo || m.filter != fi) { m.mode = mo; m.filter = fi; r2 = rx_command(O705_MSG_SET_MODE, (const uint8_t *)&m, sizeof m, &d); tx_rx_note(O705_MSG_SET_MODE, (const uint8_t *)&m, r2); }
        return r;
    }
    V.uhz = hz; V.umode = mo; V.ufil = fi;
    return O705_OK;
}

/* the commands: VFO_OP, SET_FREQ with vfo 1, SET_MODE with rsv[0] 1 (rtcore.c h_rx / h_vfo, after the transmitter's busy check) */
int vfo_command(uint16_t type, const uint8_t *p, uint16_t n, int *detail)
{
    int r;
    (void)n; (void)detail;
    if (type == O705_MSG_SET_FREQ) {
        const struct o705_set_freq *f = (const void *)p;
        if (!o705_rx_ok(f->hz)) return O705_ERANGE;
        if (f->hz != V.uhz) { V.uhz = f->hz; changed(1); }
        return O705_OK;
    }
    if (type == O705_MSG_SET_MODE) {
        const struct o705_set_mode *m = (const void *)p;
        if (m->mode > O705_MODE_FMD || m->filter < 1 || m->filter > 3 || m->rsv[1]) return O705_EINVAL;
        if (m->mode == O705_MODE_DV) return O705_ERANGE;              /* (as the receiver: no DV-DSP) */
        if (m->mode != V.umode || m->filter != V.ufil) { V.umode = m->mode; V.ufil = m->filter; changed(1); }
        return O705_OK;
    }
    if (type != O705_MSG_VFO_OP) return O705_EUNKNOWN;
    {
        const struct o705_vfo_op *o = (const void *)p;
        int has_val = o->op == O705_VOP_SHIFT || o->op == O705_VOP_QSPLIT, no_v = has_val || o->op == O705_VOP_SWAP || o->op == O705_VOP_EQUAL;
        if (o->rsv[0] || o->rsv[1] || o->op > O705_VOP_QSPLIT || (!has_val && o->val) || (no_v ? o->v != 0 : o->v > 1)) return O705_EINVAL;
        V.ops++;
        switch (o->op) {
        case O705_VOP_SELECT:
            if (o->v == V.sel) return O705_OK;
            if ((r = exchange()) != O705_OK) { V.refused++; return r; }
            V.sel = o->v; changed(1);
            log_printf("vfo: VFO %c selected (%u Hz), VFO %c %u Hz", V.sel ? 'B' : 'A', rx_dial_hz(), V.sel ? 'A' : 'B', V.uhz);
            return O705_OK;
        case O705_VOP_SWAP:
            if ((r = exchange()) != O705_OK) { V.refused++; return r; }
            changed(1);
            log_printf("vfo: A <-> B: dial %u Hz, the other %u Hz", rx_dial_hz(), V.uhz);
            return O705_OK;
        case O705_VOP_EQUAL:
            V.uhz = rx_dial_hz(); V.umode = (uint8_t)rx_dial_mode(); V.ufil = (uint8_t)rx_dial_filter(); changed(1);
            return O705_OK;
        case O705_VOP_SPLIT:
            if (V.split != o->v) { V.split = o->v; changed(0); log_printf("vfo: split %s (TX %u Hz)", V.split ? "ON" : "off", vfo_tx_hz()); }
            return O705_OK;
        case O705_VOP_RIT:
            if (V.rit != o->v) { V.rit = o->v; changed(0); }
            return O705_OK;
        case O705_VOP_DTX:
            if (V.dtx != o->v) { V.dtx = o->v; changed(0); }
            return O705_OK;
        case O705_VOP_SHIFT:
            if (o->val < -9999 || o->val > 9999) return O705_ERANGE;
            if (V.shift != o->val) { V.shift = (int16_t)o->val; changed(1); }
            return O705_OK;
        case O705_VOP_XFC:
            if (V.xfc != o->v) { V.xfc = o->v; changed(0); }
            return O705_OK;
        case O705_VOP_QSPLIT:
            if (o->val < -9999000 || o->val > 9999000) return O705_ERANGE;
            V.uhz = clamp_hz((int64_t)rx_dial_hz() + o->val); V.umode = (uint8_t)rx_dial_mode(); V.ufil = (uint8_t)rx_dial_filter();
            V.split = 1; changed(1);
            log_printf("vfo: quick split: TX %u Hz", V.uhz);
            return O705_OK;
        }
        return O705_EINVAL;
    }
}
/* rtcore.c: is this receive command one of ours? (SET_FREQ vfo 1, SET_MODE rsv[0] 1) */
int vfo_owns(uint16_t type, const uint8_t *p)
{
    if (type == O705_MSG_SET_FREQ) return ((const struct o705_set_freq *)(const void *)p)->vfo == 1;
    if (type == O705_MSG_SET_MODE) return ((const struct o705_set_mode *)(const void *)p)->rsv[0] == 1;
    return 0;
}

/* SETTINGS_GET "vfo" (a client without EV_VFO, the application): "vfo=<uhz>,<umode>,<ufil>,<shift>,<tx_hz>,<rx_hz>,<bits>" */
static int dup_setting(const char *kv, int put, char *out, int cap)   /* 20261225: duplex / duprev (RAM; see the top) */
{
    const char *v;
    if (!strncmp(kv, "duprev", 6) && (kv[6] == '=' || !kv[6])) {
        if (!put) { snprintf_(out, cap, "duprev=%u", D.rev); return 1; }
        v = kv + 7;
        if (kv[6] != '=' || (v[0] != '0' && v[0] != '1') || v[1]) return -O705_ERANGE;
        if (D.rev != (uint8_t)(v[0] - '0')) { D.rev = (uint8_t)(v[0] - '0'); changed(0); log_printf("vfo: duplex reverse %s", D.rev ? "ON (RX on the input)" : "off"); }
        return 1;
    }
    if (strncmp(kv, "duplex", 6) || (kv[6] != '=' && kv[6])) return 0;
    if (!put) { snprintf_(out, cap, "duplex=%s%d", D.dir < 0 ? "-" : D.dir > 0 ? "+" : "", D.dir ? (int)D.ofs : 0); return 1; }
    {
        int8_t dir = 0; int32_t o = 0; int n = 0;
        v = kv + 7;
        if (kv[6] != '=') return -O705_ERANGE;
        if (*v == '-' || *v == '+') dir = *v++ == '-' ? -1 : 1;
        for (; *v >= '0' && *v <= '9' && n < 9; v++, n++) o = o * 10 + (*v - '0');
        if (*v || !n || (dir && (o < 1 || o > DUP_MAX_HZ)) || (!dir && o)) return -O705_ERANGE;
        if (dir != D.dir || (dir && o != D.ofs)) {
            D.dir = dir; if (dir) D.ofs = o;
            changed(0);
            log_printf("vfo: duplex %s %d Hz (TX %u Hz)", dir < 0 ? "DUP-" : dir > 0 ? "DUP+" : "simplex", dir ? (int)D.ofs : 0, vfo_tx_hz());
        }
    }
    return 1;
}
int vfo_setting(const char *kv, int put, char *out, int cap)
{
    struct o705_vfo v;
    { int d = dup_setting(kv, put, out, cap); if (d) return d; }   /* 20261225 */
    if (kv[0] != 'v' || kv[1] != 'f' || kv[2] != 'o' || (kv[3] && kv[3] != '=')) return 0;
    if (put) return -O705_EDENIED;                                  /* (VFO_OP / SET_FREQ set it, the store never holds it) */
    vfo_get(&v);
    snprintf_(out, cap, "vfo=%u,%u,%u,%d,%u,%u,%u", v.uhz, v.umode, v.ufilter, v.shift_hz, v.tx_hz, v.rx_hz, vfo_state_bits());
    return 1;
}

void vfo_poll(void)
{
    static uint32_t t_fail;
    if (rx_running() && !tx_rx_busy() && (!t_fail || ms_now() - t_fail >= 250u)) {   /* (a retune the receiver refused: again 250 ms later) */
        uint32_t d = rx_dial_hz(), want = clamp_hz((int64_t)d + vfo_rx_offset(d));
        t_fail = 0;
        if (want != rx_tuned_hz()) { V.retunes++; if (rx_vfo_retune() != O705_OK || want != rx_tuned_hz()) t_fail = ms_stamp_of(ms_now()); }
    }
    if (V.dirty) {
        struct o705_vfo v;
        vfo_get(&v);
        if (rt_event(O705_EV_VFO, &v, sizeof v)) V.dirty = 0;
    }
}
void vfo_xfc_drop(void) { if (V.xfc) { V.xfc = 0; changed(0); log_printf("vfo: XFC released (receiver start / stop, or the session that held it ended)"); } }
void vfo_mark(void) { V.dirty = 1; }                   /* rx.c: the dial moved (EV_VFO rx_hz / tx_hz) */

int vfo_describe(char *o, int cap)
{
    struct o705_vfo v;
    vfo_get(&v);
    return snprintf_(o, cap, "vfo: %c selected, dial %u Hz; VFO %c %u Hz mode %u FIL%u; split %s, RIT %s, dTX %s, shift %d Hz, XFC %s; RX %u Hz, TX %u Hz (ops %u, refused %u, retunes %u)",
                     V.sel ? 'B' : 'A', rx_dial_hz(), V.sel ? 'A' : 'B', V.uhz, V.umode, V.ufil, V.split ? "ON" : "off", V.rit ? "ON" : "off",
                     V.dtx ? "ON" : "off", V.shift, V.xfc ? "held" : "-", v.rx_hz, v.tx_hz, V.ops, V.refused, V.retunes);
}
int vfo_dup_describe(char *o, int cap)      /* 20261225: console `vfo`, its second line */
{
    return snprintf_(o, cap, "vfo: duplex %s %d Hz%s%s", D.dir < 0 ? "DUP-" : D.dir > 0 ? "DUP+" : "simplex", D.dir ? (int)D.ofs : 0,
                     D.rev ? ", reverse (RX on the input)" : "", D.dir && !dup_on() ? " (not applied now: FM / FM-D only, never with split)" : "");
}
