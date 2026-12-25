/* open705 product firmware - the FreeDV mode glue (fdv.h; docs/FREEDV.md). Main loop only; softfp + NEON. */
#include <stdint.h>
#include <string.h>
#include "fdv.h"
#include "fdv_eng.h"
#include "api.h"
#include "o705api.h"
#include "apath.h"
#include "digi.h"
#include "digi_deframe.h"
#include "c2_port.h"
#include "fdv_mod.h"
#include "mod.h"
int  log_printf(const char *fmt, ...);                  /* rtcore/log.c */

/* 20261219 (docs/MODULES.md): codec2 + the engine are the loadable module FDV - held from fdv_start to fdv_stop (and dropped by a
 * fault); every engine / port call goes through its export table */
static const struct fdv_exports *E;
static uint8_t fdv_mod_wait;                            /* eng_open said 1: the module is being loaded (fdv_poll tries every pass) */
#define fdv_eng_open(...)        E->open(__VA_ARGS__)
#define fdv_eng_close(...)       E->close(__VA_ARGS__)
#define fdv_eng_set_squelch(...) E->set_squelch(__VA_ARGS__)
#define fdv_eng_set_text(...)    E->set_text(__VA_ARGS__)
#define fdv_eng_rx(...)          E->rx(__VA_ARGS__)
#define fdv_eng_tx(...)          E->tx(__VA_ARGS__)
#define fdv_eng_tx_reset(...)    E->tx_reset(__VA_ARGS__)
#define fdv_eng_n_nom_modem(...) E->n_nom_modem(__VA_ARGS__)
#define c2p_heap_init(...)       E->heap_init(__VA_ARGS__)
#define c2p_heap_stats(...)      E->heap_stats(__VA_ARGS__)
#define c2p_set_fail_hook(...)   E->set_fail_hook(__VA_ARGS__)
#define c2p_assert_fail(...)     E->assert_fail(__VA_ARGS__)
static const char *const fdv_names[FDV_MODES] = { "700D", "700E", "1600", "RADEV2" };   /* (resident copies of fdv_eng.c's two helpers) */
const char *fdv_mode_name(int m) { return m >= 0 && m < FDV_MODES ? fdv_names[m] : "?"; }
int fdv_mode_parse(const char *s) { for (int m = 0; m < FDV_MODES; m++) if (s && !strcmp(s, fdv_names[m])) return m; return -1; }
/* 20261225: RADE V2 is module RADE (main/modules/rade), the same engine table as FDV; 16 kS/s speech both ways, 8 kS/s modem audio */
static const char *E_mod;                              /* the module E came from */
static uint8_t mode_now;                               /* (F is declared below) */
#define RADE_ON   (mode_now == FDV_RADE2)
#define SPK_RATE  (RADE_ON ? 16000 : RATE)
static void mod_release(void) { if (E) { mod_put(E_mod); E = 0; } fdv_mod_wait = 0; }
static int mod_take(void)                               /* 0 = the module is there, 1 = loading, < 0 refused */
{
    int st;
    if (E) return 0;
    E_mod = RADE_ON ? "RADE" : "FDV";
    E = mod_get(E_mod, &st);
    if (!E) { if (st == MOD_PENDING) return 1; log_printf("fdv: FreeDV not available: %s", mod_why(E_mod)); return -2; }
    if (E->ver != FDV_EXPORTS_VER) { mod_put(E_mod); E = 0; log_printf("fdv: module %s: wrong exports version", E_mod); return -2; }
    return 0;
}

int  log_printf(const char *fmt, ...);                  /* rtcore/log.c */
int  snprintf_(char *b, int cap, const char *fmt, ...); /* main/bootloader/core/util.c (the image's only printf) */
void dg_stop(void);                                     /* main/firmware/dg (dg.h): FreeDV takes the IQ ring and the arena */
void dg_lf_stop(void);
extern uint8_t __dg_arena_start[], __dg_arena_end[];

#define RATE        8000
#define PAIRS_MAX   (O705_IQ_SET_WORDS / 2u + 16u)      /* digi_dfr_feed: max_frames >= nwords / 2 + 12 */
#define PCM_MAX     (PAIRS_MAX * 2u / 3u + 64u)          /* 12 -> 8 kS/s */
#define SETS_PASS   2u                                  /* IQ sets taken per pass at most (one 700D frame = 3.2 sets) */
#define TXCF_PASS   2                                   /* TX codec frames encoded per pass at most */
#define FIFO        4096u                               /* speech / modem fifos (samples, power of two) */
#define HEAP_MAX    (1024u * 1024u)                     /* the codec2 heap: 700D needs 254 K at its peak (docs/FREEDV.md) */

struct fifo { uint32_t h, t; int16_t s[FIFO]; };
struct fdv_work {                                       /* the start of the arena (cached) */
    digi_dfr_t dfr;
    digi_fe_t  fe;
    int32_t    iq[2u * PAIRS_MAX];
    int16_t    pcm[PCM_MAX];
    int16_t    mic[320];
    struct fifo spk, mod;
    struct fdv_eng eng;
};

static struct {
    uint8_t  state, mode, inited, tx, sql, testframes, clip, inject;
    int16_t  sql_db10;
    struct fdv_work *w;
    uint32_t epoch, ring_lost_seen, lost0, sets, lost_pairs, last_set_ms, open_ms, fault_ms;
    uint32_t faults, opens, speech_lost, mic_in, modem_out;
    uint32_t rx_us_max, rx_us_sum, rx_n, tx_us_max, tx_us_sum, tx_n;
    uint32_t text_seq;
    char     line[48], cur[48];
    char     tx_text[32], tx_text_cr[34];
} F;
volatile uint8_t fdv_in_poll;

static const int16_t sql_default[FDV_MODES] = { -20, 0, 20, 0 };   /* 700D -2 dB, 700E 0 dB, 1600 +2 dB (upstream 0 / 0 / 2); RADE V2: none */

static uint32_t ff_n(const struct fifo *f) { return f->h - f->t; }
static void ff_put(struct fifo *f, const int16_t *s, int n) { for (int i = 0; i < n && ff_n(f) < FIFO; i++) f->s[f->h++ & (FIFO - 1u)] = s[i]; }

/* ---- engine callbacks (inside fdv_eng_rx / fdv_eng_tx) */
static void on_speech(void *u, const int16_t *p, int n)
{
    (void)u;
    if (ff_n(&F.w->spk) + (uint32_t)n > FIFO) F.speech_lost += (uint32_t)n - (FIFO - ff_n(&F.w->spk));
    ff_put(&F.w->spk, p, n);
}
static void on_modem(void *u, const int16_t *p, int n) { (void)u; ff_put(&F.w->mod, p, n); }
static void on_char(void *u, char c)
{
    int n = (int)strlen(F.cur);
    (void)u;
    F.text_seq++;
    if (c == '\r' || c == '\n') { if (n) { memcpy(F.line, F.cur, sizeof F.line); F.cur[0] = 0; } return; }
    if (c < 32 || c > 126) return;
    if (n >= (int)sizeof F.cur - 1) { memmove(F.cur, F.cur + 1, (size_t)n); n--; }
    F.cur[n] = c; F.cur[n + 1] = 0;
}
static void on_fail(const char *e, const char *f, int l)
{
    log_printf("fdv: codec2 assertion '%s' (%s:%d): the engine is dropped", e, f, l);
    __builtin_trap();                                   /* -> undefined instruction -> rtcore/fault.c: fdv_fault + back to the main loop */
}

static void stream_open(void)
{
    struct o705_stream_open o = { O705_STREAM_IQ, O705_RING_IQ, O705_IQ_FMT_MODE2, 0, O705_IQ_RATE };
    api_cmd(O705_MSG_STREAM_OPEN, &o, sizeof o);
    F.open_ms = api_time_ms();
}
static void stream_close(void) { struct o705_set_u8 s = { O705_RING_IQ, { 0, 0, 0 } }; api_cmd(O705_MSG_STREAM_CLOSE, &s, sizeof s); }

static int eng_open(void)                               /* the arena -> work block + heap -> the engine; 0 or < 0 */
{
    uintptr_t a0 = ((uintptr_t)__dg_arena_start + 63u) & ~(uintptr_t)63u, h0;
    struct fdv_work *w = (struct fdv_work *)a0;
    struct fdv_cfg c;
    digi_fe32_cfg_t fc = { 0.0f, 0.0f, 0, DIGI_AGC_AUTO, 0 };
    uint32_t hb;
    int rc;
    F.inited = 0;
    if ((rc = mod_take())) return rc;                   /* (20261219: 1 = the module FDV is being loaded) */
    h0 = (a0 + sizeof *w + 63u) & ~(uintptr_t)63u;
    if (h0 + 512u * 1024u > (uintptr_t)__dg_arena_end) return -2;
    hb = (uint32_t)((uintptr_t)__dg_arena_end - h0); if (hb > HEAP_MAX && !RADE_ON) hb = HEAP_MAX;   /* (RADE V2: all of it, 1.9 MB of weights) */
    memset(w, 0, sizeof *w);
    F.w = w;
    c2p_heap_init((void *)h0, hb);
    c2p_set_fail_hook(on_fail);
    digi_dfr_init(&w->dfr, 0);
    if (digi_fe_init32(&w->fe, DIGI_IN_IQ32_12K, &fc)) return -2;
    memset(&c, 0, sizeof c);
    c.testframes = F.testframes; c.clip = F.clip; c.txbpf = 1; c.squelch = F.sql; c.squelch_db = F.sql_db10 / 10.0f;
    c.tx_text = F.tx_text_cr[0] ? F.tx_text_cr : 0;
    rc = fdv_eng_open(&w->eng, F.mode, &c, on_speech, on_modem, on_char, 0);
    if (rc) { log_printf("fdv: %s: engine open failed (%d)", fdv_mode_name(F.mode), rc); return -2; }
    F.opens++; F.inited = 1;
    return 0;
}

static uint32_t fdv_heap_kb(void) { struct c2p_heap_stats hs; c2p_heap_stats(&hs); return hs.arena / 1024u; }

int fdv_start(int mode)
{
    if (mode < 0 || mode >= FDV_MODES) return -1;
    fdvb_stop("FreeDV started");                       /* (20261224: the RADE benchmark holds the arena) */
    if (F.state != FDV_ST_OFF) fdv_stop();
    dg_stop(); dg_lf_stop();                            /* (the IQ ring's one consumer, the arena's one user) */
    F.mode = (uint8_t)mode; mode_now = F.mode; F.sql = mode != FDV_RADE2; F.sql_db10 = sql_default[mode];
    F.clip = mode != FDV_1600;                          /* (700D / 700E: clipper + TX BPF on, as freedv-gui sends them) */
    if (!F.tx_text[0]) snprintf_(F.tx_text, sizeof F.tx_text, "open705");
    snprintf_(F.tx_text_cr, sizeof F.tx_text_cr, "%s\r", F.tx_text);
    F.line[0] = F.cur[0] = 0; F.text_seq = 0; F.speech_lost = F.mic_in = F.modem_out = 0;
    F.rx_us_max = F.rx_us_sum = F.rx_n = F.tx_us_max = F.tx_us_sum = F.tx_n = 0;
    { int rc = eng_open(); if (rc < 0) { F.state = FDV_ST_OFF; mod_release(); return -2; } fdv_mod_wait = rc == 1; }   /* (1: module FDV loading, fdv_poll opens) */
    F.state = FDV_ST_WAIT_IQ; F.tx = 0;
    F.epoch = api_iq_ring()->epoch; F.ring_lost_seen = F.lost0 = api_iq_ring()->lost_sets; F.sets = F.lost_pairs = 0;
    api_iq_ring()->tail_set = api_iq_ring()->head_set;  /* from now on */
    F.last_set_ms = api_time_ms();
    stream_open();
    apath_rx_mute(1);
    log_printf("fdv: FreeDV %s on: heap %u K, squelch %s %s%d.%d dB, clip %u, text '%s'", fdv_mode_name(mode), F.inited ? fdv_heap_kb() : 0u,
               F.sql ? "on" : "off", F.sql_db10 < 0 ? "-" : "", (F.sql_db10 < 0 ? -F.sql_db10 : F.sql_db10) / 10, (F.sql_db10 < 0 ? -F.sql_db10 : F.sql_db10) % 10, F.clip, F.tx_text);
    return 0;
}

void fdv_stop(void)
{
    fdvb_stop("FreeDV / a decoder took the arena");     /* (20261224; dg_start comes here too) */
    if (F.state == FDV_ST_OFF) return;
    if (F.inited) fdv_eng_close(&F.w->eng);
    F.inited = 0; F.state = FDV_ST_OFF; F.tx = 0;
    mod_release();                                      /* (20261219: the module goes with the mode) */
    stream_close();
    apath_rx_mute(0);
    log_printf("fdv: FreeDV off");
}

int fdv_running(void) { return F.state != FDV_ST_OFF; }

void fdv_fault(void)                                    /* no library call: its state is undefined after a fault */
{
    F.faults++; F.inited = 0; fdv_in_poll = 0;
    fdvb_fault();                                       /* (20261224: a fault inside module RADEB during `fdv bench`) */
    mod_release();                                      /* (20261219: a fault inside the module itself: the manager drops it, this put is void) */
    if (F.state != FDV_ST_OFF) F.state = FDV_ST_FAULT;
    F.fault_ms = api_time_ms();
}

static void reopen(void)                                /* a setting that only freedv_open takes: close + open, the state kept */
{
    if (F.state == FDV_ST_OFF) return;
    if (F.inited) fdv_eng_close(&F.w->eng);
    { int rc = eng_open(); if (rc == 1) fdv_mod_wait = 1; else if (rc) { F.state = FDV_ST_FAULT; F.fault_ms = api_time_ms(); } }   /* (1: module FDV still loading: fdv_poll opens it) */
}

void fdv_tx(int on)
{
    on = on != 0;
    if (F.state == FDV_ST_OFF || F.tx == on) return;
    F.tx = (uint8_t)on;
    if (!F.inited) return;
    fdv_eng_tx_reset(&F.w->eng);
    F.w->mod.h = F.w->mod.t = 0;
    if (on) { int16_t d[64]; while (apath_mic_read(d, 64, SPK_RATE) > 0) { } F.state = FDV_ST_TX; }   /* (speech from before the key: dropped) */
    else { F.state = FDV_ST_RX; digi_dfr_reset(&F.w->dfr); }
    log_printf("fdv: TX %s (%u modem frames so far)", on ? "ON" : "off", F.w->eng.st.tx_frames);
}

void fdv_set_squelch(int on, int db10)
{
    F.sql = on != 0; F.sql_db10 = (int16_t)db10;
    if (F.inited) fdv_eng_set_squelch(&F.w->eng, F.sql, db10 / 10.0f);
}
void fdv_set_text(const char *t)
{
    snprintf_(F.tx_text, sizeof F.tx_text, "%s", t ? t : "");
    snprintf_(F.tx_text_cr, sizeof F.tx_text_cr, F.tx_text[0] ? "%s\r" : "", F.tx_text);
    if (F.inited) fdv_eng_set_text(&F.w->eng, F.tx_text_cr[0] ? F.tx_text_cr : 0);
}
void fdv_set_testframes(int on) { if (RADE_ON) return; F.testframes = on != 0; reopen(); }   /* (RADE V2: no test frames) */
void fdv_set_clip(int on) { F.clip = on != 0; reopen(); }

/* ---- the pump: ring sets -> deframer -> front end -> demodulator */
static void rx_audio(const int16_t *pcm, uint32_t n)
{
    uint32_t t0 = api_time_us(), dt;
    if (!fdv_eng_rx(&F.w->eng, pcm, (int)n)) return;
    dt = api_time_us() - t0;
    F.rx_n++; F.rx_us_sum += dt; if (dt > F.rx_us_max) F.rx_us_max = dt;
}

static void pump_set(const uint32_t *wd, uint32_t nw)
{
    struct fdv_work *w = F.w;
    uint32_t off = 0;
    while (off < nw) {
        digi_dfr_out_t o;
        uint32_t used = digi_dfr_feed(&w->dfr, wd + off, nw - off, w->iq, PAIRS_MAX, &o);
        off += used;
        if (o.events & DIGI_DFR_EV_FORMAT) { digi_fe32_cfg_t fc = { 0.0f, 0.0f, 0, DIGI_AGC_AUTO, 0 }; digi_fe_init32(&w->fe, DIGI_IN_IQ32_12K, &fc); }
        else if (o.lost) F.lost_pairs += o.lost;
        if (o.nframes && o.mode == 2) {
            uint32_t n = digi_fe_run32(&w->fe, w->iq, o.nframes, w->pcm);
            if (!F.tx) rx_audio(w->pcm, n);             /* (TX: the receiver's samples are not ours) */
        }
        if (!used && !o.nframes) break;
    }
}

static void pump(void)
{
    struct o705_iqring *r = api_iq_ring();
    uint32_t n = 0, now = api_time_ms();
    if (r->magic != O705_IQ_MAGIC || r->set_words != O705_IQ_SET_WORDS) return;
    if (r->epoch != F.epoch) { F.epoch = r->epoch; digi_dfr_reset(&F.w->dfr); }
    if (r->lost_sets != F.ring_lost_seen) F.ring_lost_seen = r->lost_sets;
    while (r->head_set != r->tail_set && n < SETS_PASS) {
        uint32_t t = r->tail_set;
        if (r->head_set - t > O705_IQ_SETS) { r->tail_set = r->head_set - O705_IQ_SETS; continue; }
        pump_set(O705_IQ_DATA(r, t), O705_IQ_SET_WORDS);
        if (r->tail_set != t) continue;                 /* (overwritten while we read) */
        r->tail_set = t + 1u;
        F.sets++; n++; F.last_set_ms = now;
    }
    if (RADE_ON && F.inited && !F.tx) rx_audio(0, 0);   /* (RADE V2: the sets above only queue; one bounded work call a pass) */
    if (n) { if (F.state == FDV_ST_WAIT_IQ) F.state = F.tx ? FDV_ST_TX : FDV_ST_RX; }
    else if (now - F.last_set_ms > 1000u && !F.tx) {
        F.state = FDV_ST_WAIT_IQ;
        if (now - F.open_ms > 3000u) stream_open();     /* (RX restarted, refused while RX was off, ...) */
    }
}

static void speaker(void)                               /* the speech fifo -> apath_rx_play (what it takes) */
{
    struct fifo *f = &F.w->spk;
    while (ff_n(f)) {
        uint32_t i = f->t & (FIFO - 1u), k = ff_n(f), m;
        if (k > FIFO - i) k = FIFO - i;
        m = (uint32_t)apath_rx_play(&f->s[i], (int)k, SPK_RATE);
        f->t += m;
        if (m < k) break;
    }
}

static void transmit(void)                              /* microphone -> engine -> modem fifo -> apath_tx_write, paced by the path */
{
    struct fdv_work *w = F.w;
    struct fifo *f = &w->mod;
    int nom = fdv_eng_n_nom_modem(&w->eng);
    for (int k = 0; k < (RADE_ON ? 4 : TXCF_PASS) && FIFO - ff_n(f) >= (uint32_t)nom; k++) {   /* (RADE V2: 10 ms speech frames) */
        int n = apath_mic_read(w->mic, w->eng.cf_samples - (w->eng.tx_have % w->eng.cf_samples), SPK_RATE);
        uint32_t t0, dt;
        if (n <= 0) break;
        F.mic_in += (uint32_t)n;
        t0 = api_time_us();
        fdv_eng_tx(&w->eng, w->mic, n);
        dt = api_time_us() - t0;
        if (dt > 200u) { F.tx_n++; F.tx_us_sum += dt; if (dt > F.tx_us_max) F.tx_us_max = dt; }   /* (the calls that encoded) */
    }
    while (ff_n(f)) {
        uint32_t i = f->t & (FIFO - 1u), k = ff_n(f), m;
        if (k > FIFO - i) k = FIFO - i;
        m = (uint32_t)apath_tx_write(&f->s[i], (int)k, RATE);
        f->t += m; F.modem_out += m;
        if (m < k) break;
    }
}

void fdv_poll(void)
{
    fdvb_poll();                                        /* (20261224: `fdv bench rade`, one timed call a pass; FreeDV is off meanwhile) */
    if (F.state == FDV_ST_OFF) return;
    if (F.state == FDV_ST_FAULT || !F.inited) {
        int rc;
        if (!fdv_mod_wait && api_time_ms() - F.fault_ms < 500u) return;
        fdv_in_poll = 1;
        rc = eng_open();
        fdv_in_poll = 0;
        if (rc == 1) return;                            /* (20261219: module FDV still loading) */
        if (rc) { fdv_mod_wait = 0; F.fault_ms = api_time_ms(); F.state = FDV_ST_FAULT; return; }
        if (fdv_mod_wait) log_printf("fdv: FreeDV %s on (module %s loaded): heap %u K", fdv_mode_name(F.mode), E_mod, fdv_heap_kb());
        else log_printf("fdv: engine re-opened after a fault (%u)", F.faults);
        if (!fdv_mod_wait) api_iq_ring()->tail_set = api_iq_ring()->head_set;   /* (after a fault: from now; after the module load: the sets since fdv_start are kept) */
        fdv_mod_wait = 0;
        F.state = F.tx ? FDV_ST_TX : FDV_ST_WAIT_IQ; F.last_set_ms = api_time_ms();
        return;
    }
    fdv_in_poll = 1;
    if (F.inject) { F.inject = 0; c2p_assert_fail("inject", "fdv.c", __LINE__); }   /* (test hook: `fdv inject assert`) */
    pump();
    if (F.inited) speaker();
    if (F.inited && F.tx) transmit();
    fdv_in_poll = 0;
}

void fdv_status(struct fdv_status *st)
{
    struct c2p_heap_stats hs;
    const struct fdv_stats *s = F.inited ? &F.w->eng.st : 0;
    memset(st, 0, sizeof *st);
    st->state = F.state; st->mode = F.mode; st->squelch = F.sql; st->squelch_db10 = F.sql_db10;
    st->testframes = F.testframes; st->clip = F.clip;
    if (s) {
        float snr = s->snr_db * 10.0f, fo = s->foff_hz * 10.0f, l = digi_fe_level_dbfs(&F.w->fe) * 10.0f;
        st->sync = (uint8_t)(s->sync != 0);
        st->snr_db10 = (int16_t)(snr < -999.0f ? -999 : snr > 999.0f ? 999 : snr);
        st->foff_hz10 = (int16_t)(fo < -9999.0f ? -9999 : fo > 9999.0f ? 9999 : fo);
        st->level_db10 = (int16_t)(l < -2000.0f ? -2000 : l);
        st->frames = s->frames; st->sync_frames = s->sync_frames; st->bad_frames = s->bad_frames;
        st->bits = s->bits; st->errs = s->errs;
        st->ber_ppm = s->bits ? (uint32_t)((uint64_t)s->errs * 1000000u / s->bits) : 0u;
        st->speech_out = s->speech_out; st->tx_frames = s->tx_frames;
    }
    st->speech_lost = F.speech_lost; st->modem_out = F.modem_out; st->mic_in = F.mic_in;
    st->iq_sets = F.sets; st->iq_lost = (api_iq_ring()->lost_sets - F.lost0) + F.lost_pairs / 600u;
    st->rx_us_max = F.rx_us_max; st->rx_us_avg = F.rx_n ? F.rx_us_sum / F.rx_n : 0u; F.rx_us_max = 0;
    st->tx_us_max = F.tx_us_max; st->tx_us_avg = F.tx_n ? F.tx_us_sum / F.tx_n : 0u; F.tx_us_max = 0;
    if (F.w && E && F.inited) { c2p_heap_stats(&hs); st->heap_peak = hs.peak; st->heap_arena = hs.arena; }
    st->faults = F.faults; st->opens = F.opens; st->text_seq = F.text_seq;
    if (F.cur[0] && F.line[0]) snprintf_(st->text, sizeof st->text, "%s %s", F.line, F.cur);
    else snprintf_(st->text, sizeof st->text, "%s", F.cur[0] ? F.cur : F.line);
    snprintf_(st->tx_text, sizeof st->tx_text, "%s", F.tx_text);
}

/* ---- `fdv ...` service console */
static int streq(const char *a, const char *b) { return !strcmp(a, b); }
static int num(const char *s, int *v)
{
    int x = 0, neg = *s == '-';
    if (neg) s++;
    if (*s < '0' || *s > '9') return -1;
    while (*s >= '0' && *s <= '9') x = x * 10 + (*s++ - '0');
    if (*s == '.' && s[1] >= '0' && s[1] <= '9') { x = x * 10 + (s[1] - '0'); s += 2; } else x *= 10;   /* one decimal: 0.1 units */
    *v = neg ? -x : x;
    return *s ? -1 : 0;
}
static const char *const st_name[] = { "off", "waiting for IQ", "RX", "TX", "fault" };
int fdv_console(const char *a, char *o, int cap)
{
    struct fdv_status s;
    char w[16]; int i = 0, v;
    while (*a == ' ') a++;
    while (a[i] && a[i] != ' ' && i < 15) { w[i] = a[i]; i++; }
    w[i] = 0; a += i; while (*a == ' ') a++;
    if (streq(w, "on") || streq(w, "start")) {
        int m = fdv_mode_parse(*a ? a : "700D");
        if (m < 0) return snprintf_(o, cap, "fdv: modes 700D 700E 1600 RADEV2");
        return snprintf_(o, cap, fdv_start(m) ? "fdv: %s refused" : "fdv: %s on", fdv_mode_name(m));
    }
    if (streq(w, "off") || streq(w, "stop")) { fdv_stop(); return snprintf_(o, cap, "fdv: off"); }
    if (streq(w, "bench")) return fdvb_console(a, o, cap);   /* (20261224: docs/FREEDV_RADE.md) */
    if (streq(w, "sql")) {
        if (streq(a, "on") || streq(a, "off")) fdv_set_squelch(streq(a, "on"), F.sql_db10);
        else if (!num(a, &v)) fdv_set_squelch(1, v);
        return snprintf_(o, cap, "fdv: squelch %s %s%d.%d dB", F.sql ? "on" : "off", F.sql_db10 < 0 ? "-" : "", (F.sql_db10 < 0 ? -F.sql_db10 : F.sql_db10) / 10,
                         (F.sql_db10 < 0 ? -F.sql_db10 : F.sql_db10) % 10);
    }
    if (streq(w, "text")) { fdv_set_text(a); return snprintf_(o, cap, "fdv: TX text '%s'", F.tx_text); }
    if (streq(w, "test")) { fdv_set_testframes(streq(a, "on")); return snprintf_(o, cap, "fdv: test frames %s", F.testframes ? "on" : "off"); }
    if (streq(w, "clip")) { fdv_set_clip(streq(a, "on") || streq(a, "1")); return snprintf_(o, cap, "fdv: TX clipper %s", F.clip ? "on" : "off"); }
    if (streq(w, "inject") && streq(a, "fault")) { F.state = F.state ? FDV_ST_FAULT : 0; fdv_fault(); return snprintf_(o, cap, "fdv: injected fault"); }
    if (streq(w, "inject") && streq(a, "assert")) { F.inject = 1; return snprintf_(o, cap, "fdv: assertion injected (next fdv_poll)"); }
    fdv_status(&s);
    return snprintf_(o, cap, "fdv: %s %s, sync %u, snr %s%d.%d dB, frames %u (sync %u, bad %u), ber %u ppm (%u/%u), squelch %s %s%d.%d, "
                     "speech %u (lost %u), tx frames %u, modem %u, mic %u, iq sets %u lost %u, rx us max %u avg %u, tx us max %u avg %u, "
                     "heap %u of %u, faults %u, text '%s', tx text '%s'",
                     fdv_mode_name(s.mode), st_name[s.state], s.sync, s.snr_db10 < 0 ? "-" : "", (s.snr_db10 < 0 ? -s.snr_db10 : s.snr_db10) / 10,
                     (s.snr_db10 < 0 ? -s.snr_db10 : s.snr_db10) % 10, s.frames, s.sync_frames, s.bad_frames, s.ber_ppm, s.errs, s.bits,
                     s.squelch ? "on" : "off", s.squelch_db10 < 0 ? "-" : "", (s.squelch_db10 < 0 ? -s.squelch_db10 : s.squelch_db10) / 10,
                     (s.squelch_db10 < 0 ? -s.squelch_db10 : s.squelch_db10) % 10, s.speech_out, s.speech_lost, s.tx_frames, s.modem_out, s.mic_in,
                     s.iq_sets, s.iq_lost, s.rx_us_max, s.rx_us_avg, s.tx_us_max, s.tx_us_avg, s.heap_peak, s.heap_arena, s.faults, s.text, s.tx_text);
}
