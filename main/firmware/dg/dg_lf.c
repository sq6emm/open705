/* open705 product firmware - the long-wave time decoders in the application (20261218, docs/API.md 19): DCF77 (77.5 kHz) and e-CzasPL
 * (225 kHz) from the IQ stream ring, through the main/digi/ library (digi_lftime.h; the decoders the library has, not re-written).
 *
 * Chain (main/digi/INTEGRATION.md 5 "LF time decoders"): api_iq_ring() sets -> digi_dfr_feed (int32 I, Q pairs, losses, restarts)
 * -> digi_iq16_run (int32 -> s16, automatic gain) -> digi_dcf77_feed / digi_eczas_feed, step(budget) once a pass. The receiver is
 * tuned by the caller (app/timesync.c) with the IQ centre `offset_hz` below the carrier (100 Hz: DC off the carrier). Runs instead of
 * the period decoders (dg.c), never beside them: the same IQ ring consumer and the same arena (__dg_arena_start..); dg_start()
 * stops a running sync first.
 * Time of a fix: the decoder says "UTC second utc_s began at input pair sample + frac" (its own filter delays removed). The pair's
 * arrival at the CPU comes from the ring's t_ms stamps filtered against the pair count exactly as dg_time.c does for the period
 * decoders (ref = the earliest (t_ms - pairs / 12) since the stream started, creeping up 1 ms every 100 sets), minus the IF-DSP's
 * 40-tap FIR (0.833 ms, DG_DSP_DELAY_US). Not removed: the FPGA / DSP pipeline delay before the FIR and the receiver's analogue delay
 * (both unknown, CONTRACT 6.3.2), and the propagation from the transmitter (Mainflingen -> Poland ~2-3 ms, Solec Kujawski: < 2 ms).
 * A confirmed fix goes to the RT-core as TIME_OFFER {UTC, quality, at_ms = the ms clock it holds for}; the selector decides. */
#include <stdint.h>
#include <string.h>
#include "dg.h"
#include "dg_priv.h"
#include "digi_lftime.h"
#include "api.h"
#include "o705api.h"
#include "aprs.h"

#define UNIX_2000 946684800u
extern uint8_t __dg_arena_start[], __dg_arena_end[];

struct lf_work {
    digi_dfr_t dfr;
    digi_iq16_t iq16;
    int32_t iq[2u * DG_PAIRS_MAX];
    int16_t s16[2u * DG_PAIRS_MAX];
    union { digi_dcf77_t dcf; digi_eczas_t ecz; } d;
};
static struct {
    uint8_t on, kind, have_ref, fix_new, offered, faulted;
    uint32_t epoch, ring_lost_seen, sets, lost, last_set_ms, open_ms, opens, t0_ms;
    uint32_t pairs, ref, ref_n;                     /* pairs fed (+ dropped) since the decoder's init; arrival clock (1/12 ms) of pair 0 */
    uint32_t fixes, offers, restarts, step_us_max;
    float offset_hz;
    digi_lf_fix_t fix;
    int32_t last_err_ms;                            /* offered UTC minus the clock at the offer (as the RT-core will see it, ms) */
    struct o705_time_offer last;
    struct lf_work *w;
} L;
_Static_assert(sizeof(struct lf_work) + 64u < 1572864u, "the long-wave decoder fits the arena");

static void on_fix(void *user, const digi_lf_fix_t *f)
{
    (void)user;
    if (!f->confirmed) return;
    L.fix = *f; L.fix_new = 1; L.fixes++;
}
static int dec_init(void)
{
    digi_lf_cfg_t c;
    memset(&c, 0, sizeof c);
    c.offset_hz = L.offset_hz; c.fs_in = 12000u; c.on_fix = on_fix;
    digi_dfr_init(&L.w->dfr, 0);
    digi_iq16_init(&L.w->iq16, 0, DIGI_AGC_AUTO, 0);
    L.pairs = 0; L.have_ref = 0; L.fix_new = 0;
    return L.kind == DG_LF_DCF77 ? digi_dcf77_init(&L.w->d.dcf, &c) : digi_eczas_init(&L.w->d.ecz, &c);
}
static void stream_open(void)
{
    struct o705_stream_open o = { O705_STREAM_IQ, O705_RING_IQ, O705_IQ_FMT_MODE2, 0, O705_IQ_RATE };
    api_cmd(O705_MSG_STREAM_OPEN, &o, sizeof o);
    L.open_ms = api_time_ms(); L.opens++;
}

int dg_lf_start(int kind, float offset_hz)
{
    uintptr_t a0 = ((uintptr_t)__dg_arena_start + 63u) & ~(uintptr_t)63u;
    int rc;
    if (kind != DG_LF_DCF77 && kind != DG_LF_ECZAS) return -1;
    if (dg_g.mode != DG_OFF) return -2;                         /* the period decoders have the ring and the arena */
    aprs_rx_stop();                                             /* (20261218: the APRS receiver gives them back) */
    if (a0 + sizeof(struct lf_work) > (uintptr_t)__dg_arena_end) return -3;
    { int rade_running(void); if (rade_running()) return -3; }     /* (20261224: the RADE speed test has the arena) */
    if (vplay_arena_busy()) return -3;                         /* (20261219: the DATV picture player has the arena, rtcore/vplay.c) */
    { void fdv_stop(void); fdv_stop(); }                         /* (20261218: FreeDV gives the ring and the arena back, main/firmware/fdv) */
    dg_g.inited = 0; dg_g.pd = 0; dg_g.cw = 0;                  /* (the arena is ours now: dg.c re-initialises at its next start) */
    memset(&L, 0, sizeof L);
    L.w = (struct lf_work *)a0; L.kind = (uint8_t)kind; L.offset_hz = offset_hz;
    memset(L.w, 0, sizeof *L.w);
    if ((rc = dec_init()) != 0) { log_printf("digi: long wave %s refused: library init %d", kind == DG_LF_DCF77 ? "dcf77" : "eczas", rc); L.w = 0; return -4; }
    L.on = 1; L.t0_ms = api_time_ms();
    L.epoch = api_iq_ring()->epoch; L.ring_lost_seen = api_iq_ring()->lost_sets;
    api_iq_ring()->tail_set = api_iq_ring()->head_set;
    L.last_set_ms = api_time_ms();
    stream_open();
    log_printf("digi: long wave %s on: IQ centre %d Hz below the carrier, decoder %u bytes", kind == DG_LF_DCF77 ? "DCF77" : "e-CzasPL", (int)offset_hz,
               (unsigned)sizeof L.w->d);
    return 0;
}
void dg_lf_stop(void)
{
    if (!L.on) return;
    L.on = 0;
    { struct o705_set_u8 s = { O705_RING_IQ, { 0, 0, 0 } }; api_cmd(O705_MSG_STREAM_CLOSE, &s, sizeof s); }
    log_printf("digi: long wave %s off: %u sets, %u fixes, %u offers", L.kind == DG_LF_DCF77 ? "DCF77" : "e-CzasPL", L.sets, L.fixes, L.offers);
}
void dg_lf_fault(void) { if (L.on) { L.on = 0; L.faulted = 1; } }    /* (fault path: no library call, no command) */

/* arrival reference, as dg_time.c: cand = the 1/12 ms clock of pair 0 had this set no delay; the earliest wins, creeping 1 ms / 5 s */
static void arrival(uint32_t t_ms)
{
    uint32_t cand = t_ms * 12u - L.pairs;
    int32_t d;
    if (!L.have_ref) { L.have_ref = 1; L.ref = cand; L.ref_n = 0; return; }
    d = (int32_t)(cand - L.ref);
    if (d < 0 || d > 24000) { L.ref = cand; L.ref_n = 0; }
    else if (++L.ref_n >= 100u) { L.ref_n = 0; L.ref += 12u; }
}
static void feed(const int32_t *iq, uint32_t n)
{
    if (!n) return;
    digi_iq16_run(&L.w->iq16, iq, n, L.w->s16);
    if (L.kind == DG_LF_DCF77) digi_dcf77_feed(&L.w->d.dcf, L.w->s16, n); else digi_eczas_feed(&L.w->d.ecz, L.w->s16, n);
}
static void pump_set(const uint32_t *w, uint32_t nw)
{
    uint32_t off = 0;
    while (off < nw) {
        digi_dfr_out_t o;
        uint32_t used = digi_dfr_feed(&L.w->dfr, w + off, nw - off, L.w->iq, DG_PAIRS_MAX, &o);
        off += used;
        if (o.events & (DIGI_DFR_EV_RESTART | DIGI_DFR_EV_FORMAT)) {           /* the pair count lost its meaning: the decoder again */
            if (L.pairs) { L.restarts++; dec_init(); }
        } else if (o.lost) {
            if (L.kind == DG_LF_DCF77) digi_dcf77_drop(&L.w->d.dcf, o.lost); else digi_eczas_drop(&L.w->d.ecz, o.lost);
            L.pairs += o.lost; L.lost += o.lost;
        }
        if (o.nframes && o.mode == 2) { feed(L.w->iq, o.nframes); L.pairs += o.nframes; }
        if (!used && !o.nframes) break;
    }
}
static void offer(void)
{
    const digi_lf_fix_t *f = &L.fix;
    uint32_t now = api_time_ms();
    int32_t age12;
    int64_t ms;
    struct o705_utc u;
    if (!L.have_ref) return;
    /* ms since the second began, at the antenna: (now - (ref + sample + frac) / 12) + the IF-DSP's FIR */
    age12 = (int32_t)(now * 12u - (L.ref + (uint32_t)f->sample));
    ms = (int64_t)(f->utc_s + UNIX_2000) * 1000 + (int64_t)((float)age12 / 12.0f - f->frac / 12.0f + (float)DG_DSP_DELAY_US / 1000.0f + 0.5f);
    L.last.unix_s = (uint32_t)(ms / 1000); L.last.ms = (uint16_t)(ms % 1000);
    L.last.source = L.kind == DG_LF_DCF77 ? O705_UTC_DCF77 : O705_UTC_ECZAS;
    L.last.quality = (uint8_t)(f->accuracy_us < 1000.0f ? 85 : f->accuracy_us < 10000.0f ? 80 : 70);
    L.last.at_ms = now;
    L.last_err_ms = api_utc_get(&u) ? (int32_t)(ms - ((int64_t)u.unix_s * 1000 + u.ms)) : 0;
    if (api_cmd(O705_MSG_TIME_OFFER, &L.last, sizeof L.last)) { L.offers++; L.offered = 1; }
    log_printf("digi: long wave %s: UTC second %u (since 2000) at pair %u%s, accuracy %d us, C/N0 %d dB-Hz, offset %d Hz: TIME_OFFER q%u (%s%d ms against the clock)",
               L.kind == DG_LF_DCF77 ? "DCF77" : "e-CzasPL", f->utc_s, (uint32_t)f->sample, f->flags & DIGI_LF_PM_TIMING ? " (phase code)" : "",
               (int)f->accuracy_us, (int)f->cn0_dbhz, (int)f->freq_err_hz, L.last.quality, L.last_err_ms < 0 ? "-" : "+", L.last_err_ms < 0 ? -L.last_err_ms : L.last_err_ms);
}
void dg_lf_poll(void)
{
    struct o705_iqring *r = api_iq_ring();
    uint32_t n = 0, now = api_time_ms(), t0;
    if (!L.on) return;
    t0 = api_time_us();
    if (r->magic != O705_IQ_MAGIC || r->set_words != O705_IQ_SET_WORDS) return;
    if (r->epoch != L.epoch) { L.epoch = r->epoch; if (L.pairs) { L.restarts++; dec_init(); } else digi_dfr_init(&L.w->dfr, 0); }
    if (r->lost_sets != L.ring_lost_seen) { L.ring_lost_seen = r->lost_sets; L.have_ref = 0; }
    while (r->head_set != r->tail_set && n < DG_SETS_PASS) {
        uint32_t t = r->tail_set, tm;
        if (r->head_set - t > O705_IQ_SETS) { r->tail_set = r->head_set - O705_IQ_SETS; continue; }
        tm = r->t_ms[t % O705_IQ_SETS];
        pump_set(O705_IQ_DATA(r, t), O705_IQ_SET_WORDS);
        if (r->tail_set != t) continue;
        r->tail_set = t + 1u;
        arrival(tm);
        L.sets++; n++; L.last_set_ms = now;
    }
    if (!n && now - L.last_set_ms > 1000u && now - L.open_ms > 3000u) stream_open();     /* (RX restarted, stream refused ...) */
    {   /* the decoder's work, 3 ms a pass at most (DCF77 ~0.3 %, e-CzasPL ~1 % of the CPU: INTEGRATION.md) */
        int rc; uint32_t s0 = api_time_us();
        do rc = L.kind == DG_LF_DCF77 ? digi_dcf77_step(&L.w->d.dcf, 4) : digi_eczas_step(&L.w->d.ecz, 4);
        while (rc == DIGI_BUSY && api_time_us() - s0 < 3000u);
    }
    if (L.fix_new) { L.fix_new = 0; offer(); }
    t0 = api_time_us() - t0;
    if (t0 > L.step_us_max) L.step_us_max = t0;
}
int dg_lf_status(struct dg_lf_status *st)
{
    digi_lf_stats_t s;
    memset(st, 0, sizeof *st);
    st->on = L.on; st->kind = L.kind; st->faulted = L.faulted; st->offered = L.offered;
    st->secs = L.on ? (api_time_ms() - L.t0_ms) / 1000u : 0; st->sets = L.sets; st->lost = L.lost;
    st->fixes = L.fixes; st->offers = L.offers; st->restarts = L.restarts; st->step_us_max = L.step_us_max;
    st->last_err_ms = L.last_err_ms; st->last_unix = L.last.unix_s; st->last_q = L.last.quality;
    if (L.w && L.on) {
        if (L.kind == DG_LF_DCF77) digi_dcf77_stats(&L.w->d.dcf, &s); else digi_eczas_stats(&L.w->d.ecz, &s);
        st->state = s.state; st->cn0_db = (int16_t)s.cn0_dbhz; st->freq_err_hz10 = (int16_t)(s.freq_err_hz * 10.0f);
    }
    return L.on;
}
