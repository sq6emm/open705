/* open705 product firmware - the APRS / D-PRS receiver on the IQ stream (docs/APRS.md 3.1). GPL-3.
 *
 * Path: the IF-DSP's stream mode 2 (12 kS/s complex baseband, flat to +-4.5 kHz, -3 dB at 5.6 kHz: dsp/CONTRACT.md 6.3.2) centred
 * on the dial. With the receiver on 144.800 MHz (EU; 144.390 US) the dial IS the FM carrier, so the stream holds the whole 12.5 kHz
 * channel: an FM signal of 3 kHz deviation with 1200 / 2200 Hz tones (Carson 10.4 kHz) fits, a D-STAR GMSK signal (+-1.2 kHz, ~6 kHz)
 * easily. The receiver's own demodulator (and its squelch) is not used: the FM discriminator runs here, on the CPU (aprs_modem.c).
 * The receiver's mode does not matter for the stream (mode 2 is taken before the demodulator); the application keeps it FM.
 * One IQ ring consumer at a time: this runs only while the DIGI decoders and the long-wave sync are off (dg.c / dg_lf.c stop it).
 * Memory: the decoder arena (cached, __dg_arena_start), like dg_lf.c; the frame queue for the application in .bss. */
#include <stdint.h>
#include <string.h>
#include "dg.h"
#include "dg_priv.h"
#include "aprs.h"
#include "dstar.h"
#include "api.h"
#include "o705api.h"

extern uint8_t __dg_arena_start[], __dg_arena_end[];
struct aprs_work {
    digi_dfr_t dfr;
    int32_t iq[2u * DG_PAIRS_MAX];
    struct afsk_rx afsk;
    struct dstar_rx ds;
};
#define NQ 8u
static struct {
    uint8_t on, dstar, faulted;
    uint32_t epoch, sets, lost, last_set_ms, open_ms, opens, step_us_max;
    struct aprs_work *w;
    struct aprs_heard q[NQ]; uint32_t qh, qt, qdrop;
} R;
_Static_assert(sizeof(struct aprs_work) + 64u < 1572864u, "the APRS receiver fits the arena");

uint32_t aprs_q_puts, aprs_q_drops;                 /* (tests) */
static void q_put(int src, const uint8_t *f, int n)
{
    struct aprs_heard *h;
    if (n > APRS_MAXFRAME) n = APRS_MAXFRAME;
    aprs_q_puts++;
    if (R.qh - R.qt >= NQ) { R.qt++; R.qdrop++; aprs_q_drops++; }
    h = &R.q[R.qh % NQ];
    h->src = (uint8_t)src; h->t_ms = api_time_ms(); h->n = (uint16_t)n; memcpy(h->f, f, (size_t)n);
    R.qh++;
}
static void on_afsk(void *u, const uint8_t *f, int n) { (void)u; q_put(SRC_APRS, f, n); }
static void on_dstar(void *u, int kind, const uint8_t *p, int n) { (void)u; q_put(kind == DSTAR_EV_HEADER ? SRC_DSTAR : SRC_DPRS, p, n); }
int aprs_rx_take(struct aprs_heard *h)
{
    if (R.qh == R.qt) return 0;
    *h = R.q[R.qt % NQ]; R.qt++;
    return 1;
}
static void stream_open(void)
{
    struct o705_stream_open o = { O705_STREAM_IQ, O705_RING_IQ, O705_IQ_FMT_MODE2, 0, O705_IQ_RATE };
    api_cmd(O705_MSG_STREAM_OPEN, &o, sizeof o);
    R.open_ms = api_time_ms(); R.opens++;
}
static void dec_init(void)
{
    digi_dfr_init(&R.w->dfr, 0);
    afsk_rx_init(&R.w->afsk, on_afsk, 0);
    dstar_rx_init(&R.w->ds, on_dstar, 0);
}
int aprs_rx_start(int dstar)
{
    uintptr_t a0 = ((uintptr_t)__dg_arena_start + 63u) & ~(uintptr_t)63u;
    if (R.on) { R.dstar = (uint8_t)(dstar != 0); return 0; }
    { int rade_running(void); if (rade_running()) return -2; }  /* (20261224: the RADE speed test has the arena) */
    if (dg_g.mode != DG_OFF) return -2;                      /* the DIGI decoders have the ring and the arena */
    { struct dg_lf_status ls; if (dg_lf_status(&ls)) return -2; }
    if (a0 + sizeof(struct aprs_work) > (uintptr_t)__dg_arena_end) return -3;
    dg_g.inited = 0; dg_g.pd = 0; dg_g.cw = 0;               /* (the arena is ours now: dg.c re-initialises at its next start) */
    R.w = (struct aprs_work *)a0; R.dstar = (uint8_t)(dstar != 0); R.faulted = 0;
    memset(R.w, 0, sizeof *R.w);
    dec_init();
    R.on = 1; R.sets = R.lost = 0;
    R.epoch = api_iq_ring()->epoch;
    api_iq_ring()->tail_set = api_iq_ring()->head_set;
    R.last_set_ms = api_time_ms();
    stream_open();
    log_printf("aprs: receiver on (AFSK 1200%s), IQ 12 kS/s, FM discriminator on the CPU", R.dstar ? " + D-STAR GMSK" : "");
    return 0;
}
void aprs_rx_stop(void)
{
    if (!R.on) return;
    R.on = 0;
    { struct o705_set_u8 s = { O705_RING_IQ, { 0, 0, 0 } }; api_cmd(O705_MSG_STREAM_CLOSE, &s, sizeof s); }
    log_printf("aprs: receiver off: %u sets, %u frames, %u FCS errors", R.sets, R.w ? R.w->afsk.frames : 0u, R.w ? R.w->afsk.crc_bad : 0u);
}
void aprs_rx_fault(void) { if (R.on) { R.on = 0; R.faulted = 1; } }
void aprs_rx_feed_iq(const int32_t *iq, int n)
{
    if (!R.on || !R.w) return;
    afsk_rx_iq(&R.w->afsk, iq, n);
    if (R.dstar) dstar_rx_iq(&R.w->ds, iq, n);
}
static void pump_set(const uint32_t *w, uint32_t nw)
{
    uint32_t off = 0;
    while (off < nw) {
        digi_dfr_out_t o;
        uint32_t used = digi_dfr_feed(&R.w->dfr, w + off, nw - off, R.w->iq, DG_PAIRS_MAX, &o);
        off += used;
        if (o.lost) R.lost += o.lost;
        if (o.nframes && o.mode == 2) aprs_rx_feed_iq(R.w->iq, (int)o.nframes);   /* (pairs flagged TX - our own transmission - come as zeros) */
        if (!used && !o.nframes) break;
    }
}
void aprs_rx_poll(void)
{
    struct o705_iqring *r = api_iq_ring();
    uint32_t n = 0, now = api_time_ms(), t0;
    if (!R.on) return;
    t0 = api_time_us();
    if (r->magic != O705_IQ_MAGIC || r->set_words != O705_IQ_SET_WORDS) return;
    if (r->epoch != R.epoch) { R.epoch = r->epoch; digi_dfr_init(&R.w->dfr, 0); }
    while (r->head_set != r->tail_set && n < DG_SETS_PASS) {
        uint32_t t = r->tail_set;
        if (r->head_set - t > O705_IQ_SETS) { r->tail_set = r->head_set - O705_IQ_SETS; continue; }
        pump_set(O705_IQ_DATA(r, t), O705_IQ_SET_WORDS);
        if (r->tail_set != t) continue;
        r->tail_set = t + 1u;
        R.sets++; n++; R.last_set_ms = now;
    }
    if (!n && now - R.last_set_ms > 1000u && now - R.open_ms > 3000u) stream_open();     /* (RX restarted, the stream refused ...) */
    t0 = api_time_us() - t0;
    if (t0 > R.step_us_max) R.step_us_max = t0;
}
int aprs_rx_status(struct aprs_rx_status *s)
{
    memset(s, 0, sizeof *s);
    s->on = R.on; s->dstar = R.dstar; s->sets = R.sets; s->lost = R.lost; s->step_us_max = R.step_us_max;
    if (R.w && R.on) {
        s->frames = R.w->afsk.frames; s->crc_bad = R.w->afsk.crc_bad; s->flags = R.w->afsk.flags; s->dcd = (uint8_t)(afsk_rx_dcd(&R.w->afsk) || dstar_rx_dcd(&R.w->ds));
        s->dstar_hdrs = R.w->ds.headers; s->dstar_frames = R.w->ds.frames;
    }
    return R.on;
}
/* tests / service: the station list and the messages as text in aprs_dump_buf, one line each:
 *   R|on|frames|crc_bad|sets|dstar_headers|dstar_frames|frames_parsed
 *   S|call|src|type|has_pos|lat|lon|dist_m|brg|sym|count|via|path|comment|status|wx
 *   M|from|to|text|id|out|acked|tries
 * returns the length */
char aprs_dump_buf[6144];
int aprs_dump(void)
{
    int n = 0, cap = (int)sizeof aprs_dump_buf;
    struct aprs_rx_status s;
    aprs_rx_status(&s);
    n += dg_fmt(aprs_dump_buf + n, cap - n, "R|%u|%u|%u|%u|%u|%u|%u\n", s.on, s.frames, s.crc_bad, s.sets, s.dstar_hdrs, s.dstar_frames, aprs_db.frames);
    for (int i = 0; i < aprs_db.nst && n < cap - 300; i++) {
        const struct aprs_station *t = &aprs_db.st[i];
        n += dg_fmt(aprs_dump_buf + n, cap - n, "S|%s|%u|%u|%u|%d|%d|%u|%u|%c%c|%u|%s|%s|%s|%s|%s\n", t->call, t->src, t->type, t->has_pos, (int)t->lat, (int)t->lon,
                    t->dist_m, t->brg_deg, t->sym_tab ? t->sym_tab : '.', t->sym ? t->sym : '.', t->count, t->via, t->path, t->comment, t->status, t->wx);
    }
    for (int i = 0; i < aprs_db.nmsg && n < cap - 160; i++) {
        const struct aprs_msg *m = &aprs_db.msg[i];
        n += dg_fmt(aprs_dump_buf + n, cap - n, "M|%s|%s|%s|%s|%u|%u|%u\n", m->from, m->to, m->text, m->id, m->out, m->acked, m->tries);
    }
    return n;
}
