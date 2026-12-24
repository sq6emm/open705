/* open705 product firmware - RDS in WFM (20261218v33): the IQ stream ring -> digi_dfr_feed -> digi_rds_feed (main/digi digi_rds.h).
 *
 * Where the signal comes from: FPGA OWN19T mixes its WFM discriminator output (the MPX) with 57 kHz and sends the result instead of
 * the receiver IQ on DFR_RXIF while the demodulator byte is WFM (fpga/rtl/wfm_rx.v, ic705_core.v); the IF-DSP's stream mode 2
 * (12 kS/s) carries it unchanged into the ring. Nothing else in the receiver changes (the WFM audio comes on DFR_WFM as before).
 *
 * Ownership of the ring: one consumer at a time. The period decoders (dg.c) and the long-wave sync (dg_lf.c) win; RDS pauses while
 * either runs (the ring and the arena are theirs) and starts again after them. The decoder state (digi_dfr_t, the pairs buffer,
 * digi_rds_t) lives in the cached arena __dg_arena_start.. like theirs; dg.c re-initialises its library at its next start (dg_g.inited
 * cleared here, as dg_lf.c does). The application calls dg_rds_want() once a pass (app/radio.c rad_ui_poll): on = WFM and the
 * receiver running. A new dial = another station: the decoder starts from nothing. */
#include <stdint.h>
#include <string.h>
#include "dg.h"
#include "dg_priv.h"
#include "digi_rds.h"
#include "api.h"
#include "o705api.h"

extern uint8_t __dg_arena_start[], __dg_arena_end[];

struct rds_work {
    digi_dfr_t dfr;
    int32_t iq[2u * DG_PAIRS_MAX];
    digi_rds_t d;
};
static struct {
    uint8_t want, on, faulted, opened;
    uint32_t dial, epoch, ring_lost_seen, sets, lost, restarts, last_set_ms, open_ms, opens, pairs;
    struct rds_work *w;
} R;
_Static_assert(sizeof(struct rds_work) + 64u < 1572864u, "the RDS decoder fits the arena");

static void stream_open(void)
{
    struct o705_stream_open o = { O705_STREAM_IQ, O705_RING_IQ, O705_IQ_FMT_MODE2, 0, O705_IQ_RATE };
    api_cmd(O705_MSG_STREAM_OPEN, &o, sizeof o);
    R.open_ms = api_time_ms(); R.opens++; R.opened = 1;
}
static void stream_close(void)
{
    struct o705_set_u8 s = { O705_RING_IQ, { 0, 0, 0 } };
    api_cmd(O705_MSG_STREAM_CLOSE, &s, sizeof s);
    R.opened = 0;
}
static int others(void)                         /* the period decoders or a long-wave sync have the ring */
{
    struct dg_lf_status lf;
    int rade_running(void);                     /* (20261224: or the RADE speed test the arena) */
    return rade_running() || dg_g.mode != DG_OFF || dg_lf_status(&lf);
}
static void start(void)
{
    uintptr_t a0 = ((uintptr_t)__dg_arena_start + 63u) & ~(uintptr_t)63u;
    struct o705_iqring *r = api_iq_ring();
    if (a0 + sizeof(struct rds_work) > (uintptr_t)__dg_arena_end) return;
    dg_g.inited = 0; dg_g.pd = 0; dg_g.cw = 0;                  /* (the arena is ours now: dg.c re-initialises at its next start) */
    R.w = (struct rds_work *)a0;
    memset(R.w, 0, sizeof *R.w);
    digi_dfr_init(&R.w->dfr, 0);
    digi_rds_init(&R.w->d, 0, 0);
    R.on = 1; R.pairs = 0;
    R.epoch = r->epoch; R.ring_lost_seen = r->lost_sets;
    r->tail_set = r->head_set;                                  /* from now on: older sets are not RDS */
    R.last_set_ms = api_time_ms();
    stream_open();
    log_printf("rds: on (WFM %u Hz): IQ stream mode 2, decoder %u bytes in the arena", R.dial, (unsigned)sizeof *R.w);
}
static void stop(int close)
{
    if (!R.on) return;
    R.on = 0;
    if (close && R.opened) stream_close();
    log_printf("rds: off (%s): %u sets", close ? "not WFM" : "another decoder has the IQ ring", R.sets);   /* (the arena may be theirs already: nothing read from it) */
}
void dg_rds_want(int on, uint32_t dial_hz)
{
    if (on && R.on && dial_hz != R.dial && R.w) {               /* another station */
        digi_rds_init(&R.w->d, 0, 0);
        log_printf("rds: retuned %u -> %u Hz: the station data forgotten", R.dial, dial_hz);
    }
    R.want = (uint8_t)(on != 0);
    if (on) R.dial = dial_hz;
}
void dg_rds_fault(void) { if (R.on) { R.on = 0; R.faulted = 1; R.w = 0; } }   /* (fault path: no library call) */

static void pump_set(const uint32_t *w, uint32_t nw)
{
    uint32_t off = 0;
    while (off < nw) {
        digi_dfr_out_t o;
        uint32_t used = digi_dfr_feed(&R.w->dfr, w + off, nw - off, R.w->iq, DG_PAIRS_MAX, &o);
        off += used;
        if (o.events & (DIGI_DFR_EV_RESTART | DIGI_DFR_EV_FORMAT)) { if (R.pairs) { R.restarts++; digi_rds_drop(&R.w->d, 1u); } }
        else if (o.lost) { digi_rds_drop(&R.w->d, o.lost); R.lost += o.lost; }
        if (o.nframes && o.mode == 2) { digi_rds_feed(&R.w->d, R.w->iq, o.nframes); R.pairs += o.nframes; }
        if (!used && !o.nframes) break;
    }
}
void dg_rds_poll(void)
{
    struct o705_iqring *r = api_iq_ring();
    uint32_t n = 0, now = api_time_ms();
    if (others()) { stop(0); return; }                          /* (first: a decoder started this pass has opened the stream for itself) */
    if (!R.want) { stop(1); return; }
    if (!R.on) { start(); if (!R.on) return; }
    if (r->magic != O705_IQ_MAGIC || r->set_words != O705_IQ_SET_WORDS) return;
    if (r->epoch != R.epoch) { R.epoch = r->epoch; if (R.pairs) { R.restarts++; digi_rds_drop(&R.w->d, 1u); } digi_dfr_init(&R.w->dfr, 0); }
    if (r->lost_sets != R.ring_lost_seen) { R.lost += (r->lost_sets - R.ring_lost_seen) * (O705_IQ_SET_WORDS / 8u); R.ring_lost_seen = r->lost_sets; digi_rds_drop(&R.w->d, 1u); }
    while (r->head_set != r->tail_set && n < DG_SETS_PASS) {
        uint32_t t = r->tail_set;
        if (r->head_set - t > O705_IQ_SETS) { r->tail_set = r->head_set - O705_IQ_SETS; continue; }
        pump_set(O705_IQ_DATA(r, t), O705_IQ_SET_WORDS);
        if (r->tail_set != t) continue;
        r->tail_set = t + 1u;
        R.sets++; n++; R.last_set_ms = now;
    }
    if (!n && now - R.last_set_ms > 1000u && now - R.open_ms > 3000u) stream_open();     /* (RX restarted, stream refused ...) */
}

int dg_rds_status(struct dg_rds_status *st)
{
    memset(st, 0, sizeof *st);
    st->want = R.want; st->on = R.on; st->dial_hz = R.dial;
    st->sets = R.sets; st->lost = R.lost; st->restarts = R.restarts; st->opens = R.opens;
    if (R.on && R.w && others()) R.on = 0;                     /* (dg_start / dg_lf_start took the arena since the last poll) */
    st->on = R.on;
    if (R.on && R.w) {
        const digi_rds_info_t *i = digi_rds_info(&R.w->d);
        st->sync = i->sync; st->have_pi = i->have_pi; st->pi = i->pi; st->have_pty = i->have_pty; st->pty = i->pty; st->tp = i->tp;
        st->ta = i->ta; st->ps_full = i->ps_full; memcpy(st->ps, i->ps, sizeof st->ps); memcpy(st->rt, i->rt, sizeof st->rt); st->ps[8] = 0; st->rt[64] = 0;
        st->ct_valid = i->ct_valid; st->ct_year = i->ct_year; st->ct_month = i->ct_month; st->ct_day = i->ct_day; st->ct_hour = i->ct_hour;
        st->ct_min = i->ct_min; st->ct_offset = i->ct_offset;
        st->groups = i->groups; st->blocks_ok = i->blocks_ok; st->blocks_bad = i->blocks_bad;
        st->eye_db10 = (int16_t)(i->eye_db * 10.0f);
    }
    return R.on;
}

/* local time of the clock-time group: UTC + offset (half hours) */
static void ct_local(const struct dg_rds_status *s, int *h, int *m)
{
    int t = (s->ct_hour * 60 + s->ct_min + s->ct_offset * 30 + 1440) % 1440;
    *h = t / 60; *m = t % 60;
}
int dg_rds_line(int k, char *o, int cap)
{
    struct dg_rds_status s;
    int n = 0;
    if (cap > 0) o[0] = 0;
    if (!dg_rds_status(&s)) return 0;
    if (k == 1) return s.rt[0] ? dg_fmt(o, cap, "%s", s.rt) : 0;
    if (!s.have_pi && !s.ps[0]) return dg_fmt(o, cap, "RDS: %s", s.sync ? "receiving" : "no RDS");
    if (s.ps[0]) n += dg_fmt(o + n, cap - n, "%s", s.ps);
    while (n > 0 && o[n - 1] == ' ') o[--n] = 0;
    if (s.have_pty && s.pty) n += dg_fmt(o + n, cap - n, "%s%s", n ? "  " : "", digi_rds_pty_name(s.pty));
    if (s.have_pi) n += dg_fmt(o + n, cap - n, "%sPI %04X", n ? "  " : "", s.pi);
    if (s.ct_valid) { int h, m; ct_local(&s, &h, &m); n += dg_fmt(o + n, cap - n, "%s%02d:%02d", n ? "  " : "", h, m); }
    return n;
}
int dg_rds_console(const char *args, char *o, int cap)
{
    struct dg_rds_status s;
    int n, h = 0, m = 0;
    (void)args;
    dg_rds_status(&s);
    n = dg_fmt(o, cap, "rds: %s, dial %u Hz, IQ sets %u, lost pairs %u, restarts %u, stream opens %u\n",
               s.on ? "on" : s.want ? "paused (another decoder has the IQ ring)" : "off (not WFM / receiver not running)", s.dial_hz, s.sets, s.lost,
               s.restarts, s.opens);
    if (!s.on) return n;
    ct_local(&s, &h, &m);
    n += dg_fmt(o + n, cap - n, "rds: sync %u, groups %u, blocks %u good / %u bad, eye %s%d.%d dB\n", s.sync, s.groups, s.blocks_ok, s.blocks_bad,
                DG_SG(s.eye_db10 / 10), (s.eye_db10 < 0 ? -s.eye_db10 : s.eye_db10) % 10);
    n += dg_fmt(o + n, cap - n, "rds: PI %04X%s, PTY %u %s, TP %u TA %u, PS '%s'%s\n", s.pi, s.have_pi ? "" : " (none)", s.pty,
                s.have_pty ? digi_rds_pty_name(s.pty) : "-", s.tp, s.ta, s.ps, s.ps_full ? "" : " (partial)");
    n += dg_fmt(o + n, cap - n, "rds: RT '%s'\n", s.rt);
    if (s.ct_valid)
        n += dg_fmt(o + n, cap - n, "rds: CT %04u-%02u-%02u %02u:%02u UTC, local %02d:%02d (offset %s%d min)\n", s.ct_year, s.ct_month, s.ct_day,
                    s.ct_hour, s.ct_min, h, m, DG_SG(s.ct_offset * 30));
    else n += dg_fmt(o + n, cap - n, "rds: CT none\n");
    {   char a[80], b[80];
        dg_rds_line(0, a, sizeof a); dg_rds_line(1, b, sizeof b);
        n += dg_fmt(o + n, cap - n, "rds: home '%s' | '%s'", a, b); }
    return n;
}
