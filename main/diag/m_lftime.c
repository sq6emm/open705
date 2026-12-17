/* open705 - module m_lftime: DCF77 (77.5 kHz) and e-CzasPL (225 kHz) as time sources. main/diag/M_LFTIME.md.
 *
 * This file: the session (receiver tuned and given back, audio tap, sample clock -> CPU clock), the RTC, the
 * console `lftime ...` and the functions for a time-source selector (m_lftime.h). The decoders are
 * m_lftime_ecz*.c (e-CzasPL: the owner's core, taken over) and m_lftime_dcf.c (DCF77).
 *
 * Signal path: rf_path row of the frequency (pre-amplifier off) -> receiver (m_ifdsp) in USB, dial = carrier - 1000 Hz,
 * FIL3 (600..2400 Hz), AGC slow, NB / NR / notch off, squelch open -> the carrier is a 1000 Hz tone in the IF-DSP's
 * DCX_REC audio -> module AUDIO's stream (48 kHz, sets of 50 ms) -> audio_sink_set(): 400 samples at 8 kHz per set ->
 * decoder. The receiver is BUSY while a source is decoded: it is retuned for it and given back afterwards
 * (frequency, mode, filter, AGC, noise functions, squelch, band path; a receiver that was off is off again).
 *
 * Time: the decoders count audio samples. Every finished set is noticed by audio_poll with the CPU cycle counter;
 * (cycle counter - samples so far x 48000) is the offset of the two clocks plus the polling delay of that notice,
 * the smallest of the last 32 (1.6 s) is taken as the offset. lft_delay_us (antenna -> audio sample; `lftime delay`)
 * is taken off. No interrupts, no FPU: everything is polled and integer. */
#include "diag.h"
#include "m_audio.h"
#include "m_ifdsp.h"
#include "m_gps.h"
#include "m_tx.h"
#include "m_lftime.h"
#include "m_ntp.h"                          /* the time-source record and selector (M_NTP.md), the software clock */
#include "m_lftime_ecz.h"
#include "m_lftime_dcf.h"

#define CC_PER_SAMPLE   (CPU_HZ / 8000u)        /* CPU cycles per 8 kHz sample (nominal) */
#define CC_PER_TICK     (CPU_HZ / 8000000u)     /* ... per timekeeper tick (1/8 us) */
#define CC_PER_US       (CPU_HZ / 1000000u)
#define NOFF            32
#define LFT_FIL         3                       /* USB FIL3: 600..2400 Hz, the narrowest stock SSB filter around the 1 kHz tone */
#define LFT_PATH_DELAY_US 0                     /* antenna -> audio sample of the IF-DSP: NOT MEASURED on a radio (M_LFTIME.md 7) */
#define LFT_RTC_LEAD_US 300                     /* rtc_write() call -> the seconds register written: start, address, pointer, seconds at 100 kHz (estimate) */
#define DEF_LIMIT_S     300u
#define DEF_TMO_ECZ_S   120u
#define DEF_TMO_DCF_S   300u

extern uint32_t aud_xruns;
int32_t lft_delay_us = LFT_PATH_DELAY_US;
int32_t lft_rtc_lead_us = LFT_RTC_LEAD_US;
uint32_t lft_rtc_sets;                          /* RTC writes of this module (tests) */

static struct {
    uint8_t  sys;                               /* LFT_*: being decoded */
    uint8_t  open;                              /* the receiver state was taken: finish() has work to do */
    uint8_t  rx_ours, aud, rf_changed, rf_was_up, blocking, confirmed;
    uint8_t  sel_run;                           /* a run of the time-source selector (lftime_sync_bg): RTC set when confirmed, then given back */
    uint8_t  rf_save[RFP_SAVE];
    uint8_t  save[MIF_SAVE];
    char     was[48];
    uint32_t t0_ms, limit_s, sync_ms;
    uint64_t nsamp;
    uint32_t cc_last;
    uint64_t cc64;
    int64_t  off[NOFF];
    uint8_t  noff, ioff;
    uint32_t xr0, restarts;
    char     why[96];
} L;
static ecz_rx_t E;
static dcf_rx_t D;
struct lftime_fix lft_fix[3];                 /* [LFT_*]; [0] is free (the emulation tests use it as a buffer) */
static uint8_t have_fix[3];

static const char *const NAME[3] = { "-", "dcf77", "eczas" };
static const char *const LONG[3] = { "-", "DCF77, carrier 77500 Hz", "e-CzasPL, carrier 225000 Hz" };
static const uint32_t DIAL[3] = { 0, 76500u, 224000u };

void ecz_yield(void) { bg_poll(); }             /* between the retries of a long frame decode: the audio stream keeps being served */

/* ------------------------------------------------------------------ clocks */
static uint64_t cc_now(void)
{
    uint32_t c = ccnt_read();
    L.cc64 += (uint32_t)(c - L.cc_last); L.cc_last = c;
    return L.cc64;
}

/* ---- DCF77 gain setting (M_LFTIME.md 5a). The second marks are amplitude: a receiver that regulates its gain faster than
 * 100 ms removes them. ICOM's IF-DSP program does NOT with AGC slow (the setting used here: the marks pass at 15 %), it does
 * partly with AGC mid / fast; the search below is for a receiver that does. The marks are looked for in windows of 1.2 s of
 * the 10 ms envelope; a steady carrier without marks starts a search: RF gain down step by step with the fastest AGC (the
 * worst case), until the marks are there - the carrier is then under the AGC's knee, the receiver linear; if no RF gain
 * does it, the same with AGC off. Nothing is assumed about the DSP's laws: every step is judged by the marks themselves. */
#define GS_WIN      120u                        /* envelope values per window (1.2 s: at least one whole mark) */
#define GS_SETTLE   40u                         /* ... left out after a change of the gain */
#define GS_SETTLE0  100u                        /* ... after the start */
#define GS_OK       75                          /* depth of the marks, %, from which the receiver counts as linear (sent: 85) */
#define GS_LOW      70                          /* a steady carrier with less starts the search (noise only makes this figure larger) */
#define GS_FLOOR_DB (-62)                       /* carrier tone below this: lost in the search */
#define GS_CEIL_DB  (-12)                       /* ... above this: no setting is kept (AGC off: a clipped carrier still shows its marks) */
enum { GS_AUTO = 0, GS_OFF = 1, GS_FIXED = 2 }; /* lft_gain_mode */
enum { GS_WATCH = 0, GS_SEARCH = 1, GS_FAILED = 2 };
uint8_t lft_gain_mode, lft_gain_rf = 255, lft_gain_agc = MIF_AGC_SLOW;     /* `lftime gain auto | off | <rf> [off|fast|mid|slow]` */
static const uint8_t GS_RF[] = { 255, 224, 192, 160, 128, 112, 96, 80, 64, 48, 32, 16, 0 };
static struct {
    uint8_t  st, pass, step, low, found, tries;
    uint8_t  rf, agc;                           /* what the receiver has now */
    uint8_t  margin, m_rf; int m_lvl, m_depth;  /* a setting with marks was found: one step further is being tried; that setting */
    uint32_t next_bin;                          /* first envelope value of the window being collected */
    uint32_t t_fail_ms;
    int      lvl0, lvl, depth, carrier;         /* the window that started the search; the last window */
    char     note[100];
} G;

static void decoder_reset(void)
{
    if (L.sys == LFT_ECZAS) ecz_rx_init(&E); else dcf_rx_init(&D);
    L.nsamp = 0; L.noff = L.ioff = 0; L.confirmed = 0;
    G.next_bin = GS_SETTLE; G.low = 0;
}

static void sink(const int16_t *x, uint32_t n, uint32_t t)
{
    L.cc64 += (uint32_t)(t - L.cc_last); L.cc_last = t;
    L.nsamp += n;
    L.off[L.ioff] = (int64_t)L.cc64 - (int64_t)L.nsamp * CC_PER_SAMPLE;
    L.ioff = (uint8_t)((L.ioff + 1u) % NOFF);
    if (L.noff < NOFF) L.noff++;
    if (L.sys == LFT_ECZAS) ecz_rx_samples(&E, x, n);
    else if (L.sys == LFT_DCF77) dcf_rx_samples(&D, x, n);
}

static int64_t off_min(void)
{
    int64_t m = L.off[0];
    for (int i = 1; i < L.noff; i++) if (L.off[i] < m) m = L.off[i];
    return m;
}

/* UTC at CPU time cc (may lie ahead): 1 + second and microseconds into it; 0 = the source's clock is not confirmed */
static int clock_at(uint64_t cc, uint32_t *sec, uint32_t *us)
{
    int64_t tick;
    if (!L.sys || !L.noff) return 0;
    tick = ((int64_t)cc - off_min()) / (int64_t)CC_PER_TICK + (int64_t)lft_delay_us * 8;
    if (L.sys == LFT_ECZAS) return tk_time(&E.tk, tick, sec, us);
    return dcf_rx_time(&D, tick / 1000, sec, us);
}

static int cn0_db(void) { return L.sys == LFT_ECZAS ? ecz_rx_cn0_db(&E) : dcf_rx_cn0_db(&D); }

static void fix_update(void)
{
    struct lftime_fix *f = &lft_fix[L.sys];
    uint32_t sec, us;
    int q;
    if (!clock_at(cc_now(), &sec, &us)) { f->live = 0; return; }
    f->utc = sec; f->tick_ms = ms_now() - us / 1000u;
    f->sub_ms_err = 50;
    q = 50 + 2 * (cn0_db() - 25);
    f->quality = (uint8_t)(q < 50 ? 50 : q > 100 ? 100 : q);
    if (L.sys == LFT_ECZAS) {
        f->tz_h = (int8_t)E.tk.tz;
        f->flags = (uint8_t)((E.tk.tz >= 2 ? LFT_F_DST : 0) | (E.tk.leap_pending ? LFT_F_LEAP : 0) | (E.tk.leap_pending < 0 ? LFT_F_LEAP_NEG : 0) |
                             (E.tk.tzc ? LFT_F_ZONE_SOON : 0));
    } else {
        f->tz_h = D.anchor.cest ? 2 : 1;
        f->flags = (uint8_t)((D.anchor.cest ? LFT_F_DST : 0) | (D.anchor.a2 ? LFT_F_LEAP : 0) | (D.anchor.a1 ? LFT_F_ZONE_SOON : 0));
    }
    f->live = 1;
    have_fix[L.sys] = 1;
}

/* ------------------------------------------------------------------ text */
static int fmt_dt(char *b, int cap, uint32_t e)
{
    int y, mo, d, h, mi, s, wd;
    gps_civil(e, &y, &mo, &d, &h, &mi, &s, &wd);
    return snprintf_(b, cap, "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, s);
}
static void flags_text(char *b, int cap, unsigned fl)
{
    snprintf_(b, cap, "%s%s%s%s", (fl & LFT_F_DST) ? " summer-time" : "", (fl & LFT_F_LEAP) ? ((fl & LFT_F_LEAP_NEG) ? " leap-second(-)" : " leap-second(+)") : "",
              (fl & LFT_F_ZONE_SOON) ? " zone-change-announced" : "", fl ? "" : " none");
}
static void say(const char *fmt, ...)       /* a blocking `lftime sync` talks, the background decoding only logs */
{
    char b[200]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, sizeof b, fmt, ap); va_end(ap);
    if (L.blocking) dprintf("%s", b); else log_printf("%s", b);
}

/* ------------------------------------------------------------------ DCF77 gain setting */
static const char *agc_name(int a) { return a == MIF_AGC_OFF ? "off" : a == MIF_AGC_FAST ? "fast (0.1 s)" : a == MIF_AGC_MID ? "mid" : "slow"; }

/* one window of the envelope: carrier tone (dBFS, from the upper half of the values), depth of the deepest 50 ms against it (%),
 * and whether the upper half is as steady as a carrier (mean deviation under 15 %; noise alone has 18 %) */
static void gs_measure(void)
{
    static uint32_t v[GS_WIN];
    uint32_t i, j, lo = 0xFFFFFFFFu;
    uint64_t hi = 0, dev = 0;
    for (i = 0; i < GS_WIN; i++) {
        uint32_t x = D.env[(G.next_bin + i) & 255u];
        if (i + 5u <= GS_WIN) {
            uint32_t m = 0;
            for (j = 0; j < 5u; j++) m += D.env[(G.next_bin + i + j) & 255u];
            if (m / 5u < lo) lo = m / 5u;
        }
        for (j = i; j > 0 && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
    for (i = GS_WIN / 2u; i < GS_WIN; i++) hi += v[i];
    hi /= GS_WIN / 2u;
    for (i = GS_WIN / 2u; i < GS_WIN; i++) dev += v[i] > hi ? v[i] - hi : hi - v[i];
    dev /= GS_WIN / 2u;
    G.lvl = lft_db10(hi * hi, (uint64_t)(320u * 32768u) * (320u * 32768u));
    G.depth = hi > lo ? (int)((hi - lo) * 100u / hi) : 0;
    G.carrier = hi > 16u && dev * 100u < hi * 15u && G.lvl >= GS_FLOOR_DB;
}
static int gs_set(int agc, unsigned rf)
{
    int r = mif_set_agc(agc, agc == MIF_AGC_FAST ? 0 : -1);
    if (r == MIF_OK) r = mif_set_rf(rf);
    G.agc = (uint8_t)agc; G.rf = (uint8_t)rf;
    G.next_bin = D.nbin + GS_SETTLE;
    return r;
}
static void gs_init(void)
{
    memset(&G, 0, sizeof G);
    G.rf = 255; G.agc = MIF_AGC_SLOW; G.next_bin = GS_SETTLE0;
}
static void gs_fail(const char *why)
{
    snprintf_(G.note, sizeof G.note, "%s", why);
    say("lftime: gain search ended: %s; receiver back to AGC slow, RF 255", why);
    gs_set(MIF_AGC_SLOW, 255);
    G.margin = 0; G.st = GS_FAILED; G.t_fail_ms = ms_now(); G.tries++;
    decoder_reset();
}
static void gs_next_pass(void)
{
    if (G.pass == 0) {
        G.pass = 1; G.step = 0; G.margin = 0;
        say("lftime: gain search: no RF gain with the AGC on gave the second marks: the same with AGC off");
        gs_set(MIF_AGC_OFF, GS_RF[0]);
    } else gs_fail("the carrier shows no second marks at any gain (AGC on and off)");
}
static void gs_work(void)
{
    if (L.sys != LFT_DCF77 || lft_gain_mode != GS_AUTO) return;
    if (G.st == GS_FAILED) {                                    /* once more after half a minute (the signal may have changed) */
        if (G.tries < 2 && ms_now() - G.t_fail_ms >= 30000u) { G.st = GS_WATCH; G.low = 0; G.next_bin = D.nbin; }
        return;
    }
    if ((uint32_t)(D.nbin - G.next_bin) < GS_WIN || (int32_t)(D.nbin - G.next_bin) < 0) return;
    gs_measure();
    if (G.st == GS_WATCH) {
        G.next_bin += GS_WIN;
        if (!G.carrier || G.depth >= GS_LOW) { G.low = 0; return; }
        if (++G.low < 2) return;
        /* a steady carrier, no marks in it for two windows: the receiver's gain control has them */
        say("lftime: gain: carrier tone %d dBFS but second marks of %d %% only (AGC %s, RF %u): the receiver's AGC flattens them - RF gain search",
            G.lvl, G.depth, agc_name(G.agc), G.rf);
        G.st = GS_SEARCH; G.lvl0 = G.lvl;
        if (!G.found) { G.pass = 0; G.step = 0; gs_set(MIF_AGC_FAST, GS_RF[0]); }
        else if (++G.step < sizeof GS_RF) gs_set(G.agc, GS_RF[G.step]);        /* (after a found setting: on downwards from it) */
        else gs_next_pass();
        return;
    }
    say("lftime: gain search: AGC %s, RF %u: carrier tone %d dBFS, second marks %d %%%s", agc_name(G.agc), G.rf, G.lvl, G.depth,
        G.carrier ? "" : " (no steady carrier)");
    if (G.margin && !(G.carrier && G.depth >= GS_OK)) {         /* the step further lost the carrier / the marks: back to the found one */
        G.step--; gs_set(G.agc, G.m_rf);
        G.lvl = G.m_lvl; G.depth = G.m_depth; G.carrier = 1;
    }
    if (G.carrier && G.depth >= GS_OK && G.lvl <= GS_CEIL_DB) {
        if (!G.margin && G.step + 1u < sizeof GS_RF && G.lvl >= GS_FLOOR_DB + 14) {
            /* found. One step further, so that the carrier is not just at the knee (a little more signal would bring the AGC back) */
            G.margin = 1; G.m_rf = G.rf; G.m_lvl = G.lvl; G.m_depth = G.depth;
            gs_set(G.agc, GS_RF[++G.step]);
            return;
        }
        G.margin = 0;
        G.st = GS_WATCH; G.found = 1;
        snprintf_(G.note, sizeof G.note, "found by search: carrier tone %d dBFS, second marks %d %%", G.lvl, G.depth);
        say("lftime: gain set: AGC %s, RF %u - the receiver is linear there (carrier tone %d dBFS, second marks %d %%); decoding starts again",
            agc_name(G.agc), G.rf, G.lvl, G.depth);
        decoder_reset();
        return;
    }
    if (G.pass == 0 && G.carrier && G.lvl <= G.lvl0 - 25 && G.depth < 30) {
        /* the tone followed the gain 25 dB down - the receiver is linear by now - and still no marks: they are not in the signal */
        gs_fail("the tone followed the RF gain down 25 dB (linear receiver) and has no second marks: not in the signal");
        return;
    }
    if (!G.carrier || ++G.step >= sizeof GS_RF) { gs_next_pass(); return; }
    gs_set(G.agc, GS_RF[G.step]);
}

/* ------------------------------------------------------------------ receiver taken and given back */
static void sel_abort(const char *text)     /* a run of the selector ends without its own end: the selector is told (no hardware access) */
{
    int sys = L.sys;
    if (!sys || !L.sel_run) return;
    L.sel_run = 0;
    m_time_lf_done(sys, LFT_R_OPERATOR, text);
}

static void finish(void)
{
    if (!L.open) return;
    audio_sink_set(0);
    if (L.sys) lft_fix[L.sys].live = 0;
    L.sys = 0; L.open = 0;
    if (L.aud) { audio_close(); L.aud = 0; }
    if (L.rx_ours) { if (mif_is_on()) mif_stop(); }
    else if (mif_is_on()) mif_restore(L.save);
    if (L.rf_changed) {                         /* the band path: as it was (row, frequency, pre-amplifier, attenuator), or off */
        if (L.rf_was_up) rfp_restore(L.rf_save); else rfp_off();
    }
}

static int begin(int src)
{
    const char *why = 0;
    uint32_t hz = DIAL[src];
    int r, row;
    sel_abort("ended by another lftime run");
    finish();
    L.why[0] = 0;
    if (m_tx_active()) { snprintf_(L.why, sizeof L.why, "the transmit module is on (tx off first)"); return -1; }
    if (!mif_is_on() && audio_is_open()) m_audio_suspend();        /* module AUDIO's own IF-DSP session: the receiver has to start it itself */
    memset(&L, 0, sizeof L);
    L.rf_was_up = (uint8_t)rfp_save(L.rf_save);
    L.rx_ours = !mif_is_on();
    if (L.rx_ours) snprintf_(L.was, sizeof L.was, "off");
    else { mif_save(L.save); mif_describe(L.was, sizeof L.was); }
    L.open = 1;
    row = rfp_row_of(hz);
    L.rf_changed = 1;                           /* the row of the long-wave frequency, pre-amplifier and attenuator off */
    if (rfp_band(row)) { snprintf_(L.why, sizeof L.why, "receive path: %s", rfp_error()); finish(); return -1; }
    if (L.rx_ours) r = mif_start(hz, MIF_USB, 1);
    else { r = mif_set_mode(MIF_USB, 0); if (r == MIF_OK) r = mif_set_freq(hz); if (r == MIF_OK) r = mif_set_preamp(0); }
    if (r == MIF_OK) r = mif_set_filter(LFT_FIL);
    if (r == MIF_OK) r = mif_set_agc(MIF_AGC_SLOW, -1);
    if (r == MIF_OK) r = mif_set_rf(255);
    gs_init();
    if (r == MIF_OK && src == LFT_DCF77 && lft_gain_mode == GS_FIXED) {         /* `lftime gain <rf> [agc]`: a fixed setting, no search */
        r = mif_set_agc(lft_gain_agc, lft_gain_agc == MIF_AGC_FAST ? 0 : -1);
        if (r == MIF_OK) r = mif_set_rf(lft_gain_rf);
        G.agc = lft_gain_agc; G.rf = lft_gain_rf;
    }
    if (r == MIF_OK) r = mif_set_nb(0, -1);
    if (r == MIF_OK) r = mif_set_nr(0, -1);
    if (r == MIF_OK) r = mif_set_anf(0);
    if (r == MIF_OK) r = mif_set_notch(0, -1, -1);
    if (r == MIF_OK) r = mif_set_squelch(0, 0);
    if (r != MIF_OK) { snprintf_(L.why, sizeof L.why, "the receiver could not be set (IF-DSP module: %d)", r); finish(); return -1; }
    if (!mif_tuned(&why)) { snprintf_(L.why, sizeof L.why, "the receiver is not tuned: %s", why && why[0] ? why : "no FPGA tuning word"); finish(); return -1; }
    if ((r = audio_open()) != AUD_OK) { snprintf_(L.why, sizeof L.why, "audio stream: %s", audio_why); finish(); return -1; }
    L.aud = 1;
    L.sys = (uint8_t)src;
    decoder_reset();
    G.next_bin = GS_SETTLE0;
    L.xr0 = aud_xruns;
    L.cc_last = ccnt_read();
    L.t0_ms = ms_now();
    audio_sink_set(sink);
    return 0;
}

static void say_start(int src)
{
    dprintf("lftime: %s (%s): receiver USB %u Hz FIL%d AGC slow, the carrier is a 1000 Hz tone", NAME[src], LONG[src], DIAL[src], LFT_FIL);
    dprintf("lftime: the receiver is busy while decoding; before: %s (given back afterwards)", L.was);
}

/* ------------------------------------------------------------------ decoding */
static void work(void)
{
    if (!L.sys) return;
    if (!audio_stream_ok() || !mif_is_on()) {
        snprintf_(L.why, sizeof L.why, "%s", !mif_is_on() ? "the receiver went off" : audio_why[0] ? audio_why : "the audio stream stopped");
        say("lftime: %s stopped: %s", NAME[L.sys], L.why);
        finish();
        return;
    }
    if (aud_xruns != L.xr0) {           /* a 50 ms set was missed: the sample count no longer tells the time - start again */
        L.xr0 = aud_xruns; L.restarts++;
        decoder_reset();
        say("lftime: an audio set was missed (main loop busy): decoding started again");
        return;
    }
    if (L.sys == LFT_ECZAS) {
        struct ecz_event ev;
        while (L.sys && ecz_rx_work(&E, &ev)) {
            char d[24];
            fmt_dt(d, sizeof d, 3u * ev.fi.n3);
            if (ev.kind == ECZ_EV_FRAME || ev.kind == ECZ_EV_CONFIRMED)
                say("lftime: frame %s UTC (N %u)%s, snr %d dB, %u symbols repaired: %s", d, ev.fi.n3, ev.kind == ECZ_EV_CONFIRMED ? " by the expected frame" : "",
                    ev.fi.snr_db, ev.fi.rs_fixed, ev.tk == TK_ACCEPTED ? "agrees with the clock" : ev.tk == TK_SYNCED ? "third agreeing frame - clock set" :
                    ev.tk == TK_STEPPED ? "clock stepped" : ev.tk == TK_CANDIDATE ? "waits for agreement" : "REFUSED (does not fit)");
            else if (ev.kind == ECZ_EV_IMPLAUSIBLE) say("lftime: frame %s UTC not plausible (date or repairs at low snr): ignored", d);
        }
        if (E.tk.synced && !L.confirmed) { L.confirmed = 1; L.sync_ms = ms_now() - L.t0_ms; }
    } else {
        int ev;
        gs_work();
        ev = dcf_rx_events(&D);
        if (ev & 8) say("lftime: second marks found (depth %d %%)", dcf_rx_depth_pct(&D));
        if (ev & 1) {
            char d[24];
            fmt_dt(d, sizeof d, D.last.utc);
            say("lftime: minute %s UTC (%s%s%s), %u bits repaired: %s", d, D.last.cest ? "CEST" : "CET", D.last.a1 ? ", zone change announced" : "",
                D.last.a2 ? ", leap second announced" : "", D.last.fixed, (ev & 4) ? "follows the minute before - clock set" :
                D.synced && D.anchor.utc == D.last.utc ? "agrees with the clock" : D.synced ? "REFUSED (does not fit the clock)" : "waits for the next minute");
        }
        if (ev & 2) say("lftime: minute not decoded: %s", dcf_errtext(D.last_err));
        if (D.synced && !L.confirmed) { L.confirmed = 1; L.sync_ms = ms_now() - L.t0_ms; }
    }
    if (L.sys) fix_update();
}

/* the RTC written at the start of a UTC second (RTC = UTC + the UTC offset of module GPS, as every time source) */
static int rtc_set(void)
{
    uint32_t sec, us, was = 0, wait_us, target;
    uint64_t now, at;
    int64_t tk_at;
    char a[24], b[24];
    int r, rr, tz = m_gps_tz();
    rr = m_gps_rtc_read(&was);
    now = cc_now();
    if (!clock_at(now, &sec, &us)) { snprintf_(L.why, sizeof L.why, "the source's clock is not confirmed"); return -1; }
    target = sec + 1u; wait_us = 1000000u - us;
    if (wait_us < 30000u) { target++; wait_us += 1000000u; }
    at = now + (uint64_t)wait_us * CC_PER_US - (uint64_t)((int64_t)lft_rtc_lead_us * (int64_t)CC_PER_US);
    while ((int64_t)(at - cc_now()) > (int64_t)(15000u * CC_PER_US)) bg_poll();
    while ((int64_t)(at - cc_now()) > 0) { }
    tk_at = tk_now_us();                        /* the time module's clock at this instant = lft_rtc_lead_us before the second `target` */
    r = m_gps_rtc_write(target + (uint32_t)(tz * 60), 0xAA);
    if (r) { say("lftime: RTC NOT set: %s", m_gps_rtc_errtext(r)); snprintf_(L.why, sizeof L.why, "RTC error: %s", m_gps_rtc_errtext(r)); return -1; }
    lft_rtc_sets++;
    fmt_dt(a, sizeof a, target + (uint32_t)(tz * 60)); fmt_dt(b, sizeof b, target);
    say("lftime: RTC set to %s (UTC %s, RTC = UTC %s%d min) at the start of that second", a, b, tz < 0 ? "-" : "+", tz < 0 ? -tz : tz);
    {   /* the one record of who set the RTC (`time status`), and the software clock of the time module unless the chrony-style client owns it */
        char det[72];
        int32_t corr = (int32_t)(sec + (uint32_t)(tz * 60) - was);
        if (L.sys == LFT_ECZAS) snprintf_(det, sizeof det, "three agreeing frames after %u.%u s, C/N0 %d dB-Hz", L.sync_ms / 1000u, L.sync_ms % 1000u / 100u, cn0_db());
        else snprintf_(det, sizeof det, "two consecutive minutes after %u.%u s, marks %d %%, RF %u", L.sync_ms / 1000u, L.sync_ms % 1000u / 100u, dcf_rx_depth_pct(&D), G.rf);
        m_time_source_note(L.sys == LFT_ECZAS ? TSRC_ECZAS : TSRC_DCF77, det, !rr, corr);
        if (!time_chrony_on()) tk_step(((int64_t)target + NTP_UNIX_2000) * 1000000 - lft_rtc_lead_us - tk_at);
        if (!rr) say("lftime: the RTC was %s%u s %s", corr < 0 ? "" : "", (uint32_t)(corr < 0 ? -corr : corr), corr < 0 ? "ahead" : corr > 0 ? "behind" : "off (right to the second)");
        else say("lftime: the RTC had no valid time before (%s)", m_gps_rtc_errtext(rr));
    }
    return 0;
}

/* ------------------------------------------------------------------ API */
int lftime_running(void) { return L.sys; }

int lftime_get(int src, struct lftime_fix *f)
{
    if (src != LFT_DCF77 && src != LFT_ECZAS) return 0;
    if (L.sys == src) fix_update();
    if (!have_fix[src]) return 0;
    *f = lft_fix[src];
    return 1;
}

int lftime_start(int src, uint32_t seconds)
{
    if (src != LFT_DCF77 && src != LFT_ECZAS) return -1;
    if (begin(src)) { dprintf("lftime: %s not started: %s", NAME[src], L.why); return -1; }
    L.limit_s = seconds;
    say_start(src);
    if (seconds) dprintf("lftime: decoding in the background for %u s (lftime status | lftime stop; any other command line ends it)", seconds);
    else dprintf("lftime: decoding in the background until `lftime stop` (lftime status; any other command line ends it)");
    log_printf("lftime: %s started", NAME[src]);
    return 0;
}

void lftime_stop(void) { finish(); }             /* (the selector itself ends its run with this: it is not told) */

static void timeout_text(char *w, int cap, uint32_t timeout_s)
{
    if (L.sys == LFT_ECZAS) snprintf_(w, cap, "no confirmed time from eczas within %u s (frames: %u good, %u bad, %u other; carrier tone %d dBFS)",
                                      timeout_s, E.n_ok, E.n_bad, E.n_not_time, ecz_rx_level_db(&E));
    else snprintf_(w, cap, "no confirmed time from dcf77 within %u s (second marks %s, depth %d %%, minutes: %u good, %u bad; carrier tone %d dBFS; AGC %s, RF %u)",
                   timeout_s, D.sec_ok ? "found" : "not found", dcf_rx_depth_pct(&D), D.n_ok, D.n_bad, dcf_rx_level_db(&D), agc_name(G.agc), G.rf);
}

/* a run for the time-source selector (m_time_lf.c): decoding in the background, quiet (log only); when the time is confirmed the
 * selector is asked whether this source may write now (m_time_lf_may_write), the RTC is set, the receiver given back and the
 * selector told (m_time_lf_done). 0 = started. */
int lftime_sync_bg(int src, uint32_t timeout_s, char *why, int cap)
{
    if (src != LFT_DCF77 && src != LFT_ECZAS) return -1;
    if (begin(src)) { snprintf_(why, cap, "%s", L.why); return -1; }
    L.limit_s = timeout_s; L.sel_run = 1;
    log_printf("lftime: %s started for the time-source selector (at most %u s; before: %s)", NAME[src], timeout_s, L.was);
    return 0;
}
int lftime_sel_run(void) { return L.sys && L.sel_run; }

int lftime_sync(int src, uint32_t timeout_s)
{
    int r = -1;
    if (src != LFT_DCF77 && src != LFT_ECZAS) return -1;
    if (begin(src)) { dprintf("lftime: %s not started: %s", NAME[src], L.why); return -1; }
    L.blocking = 1;
    say_start(src);
    dprintf("lftime: waiting for a confirmed time, at most %u s (Ctrl-C ends it)", timeout_s);
    abort_clear();
    for (;;) {
        bg_poll();
        work();
        if (!L.sys) break;                                          /* work() ended it and said why */
        if (L.confirmed) {
            dprintf("lftime: %s time confirmed after %u.%u s", NAME[src], L.sync_ms / 1000u, L.sync_ms % 1000u / 100u);
            r = rtc_set();
            break;
        }
        if (abort_req()) { abort_clear(); dprintf("lftime: ended by Ctrl-C: RTC not touched"); break; }
        if (ms_now() - L.t0_ms >= timeout_s * 1000u) {
            char w[260];
            timeout_text(w, sizeof w, timeout_s);
            dprintf("lftime: TIME-OUT: %s: RTC not touched", w);
            break;
        }
    }
    if (L.open) {
        char was[48];
        memcpy(was, L.was, sizeof was);
        finish();
        dprintf("lftime: receiver given back: %s", was);
    }
    return r;
}

/* ------------------------------------------------------------------ hooks */
static int is_lftime(const char *line)
{
    static const char a[] = "lftime", b[] = "time";
    int i = 0;
    while (i < 6 && line[i] == a[i]) i++;
    if (i == 6 && (line[6] == 0 || line[6] == ' ')) return 1;
    if (!L.sel_run) return 0;                   /* a run of the selector also stays through `time ...` lines (time status) */
    for (i = 0; i < 4 && line[i] == b[i]; i++) { }
    return i == 4 && (line[4] == 0 || line[4] == ' ');
}
int m_lftime_holds(const char *line) { return L.sys && (!line[0] || is_lftime(line)); }
void m_lftime_before_cmd(const char *line)
{
    char was[48];
    int sys = L.sys, sel = L.sel_run;
    if (!sys || !line[0] || is_lftime(line)) return;
    memcpy(was, L.was, sizeof was);
    finish();
    dprintf("lftime: decoding of %s ended by this command; receiver given back: %s", NAME[sys], was);
    if (sel) m_time_lf_done(sys, LFT_R_OPERATOR, "ended by a console command (the operator comes first)");
}
void m_lftime_abort(void) { int sys = L.sys, sel = L.sel_run; finish(); if (sys && sel) m_time_lf_done(sys, LFT_R_OPERATOR, "ended by RE-RUN ALL"); }
void m_lftime_fault(void) { sel_abort("ended by a CPU fault"); audio_sink_set(0); if (L.sys) lft_fix[L.sys].live = 0; memset(&L, 0, sizeof L); }

void m_lftime_poll(void)
{
    int sys = L.sys;
    if (!sys) return;
    work();
    if (L.sel_run) {                            /* the selector's run: RTC when confirmed (if this source may write now), receiver back */
        char w[260];
        int res = -1;
        if (!L.sys) { m_time_lf_done(sys, LFT_R_FAILED, L.why); return; }          /* work() ended it */
        if (L.confirmed) {
            if (!m_time_lf_may_write(sys, w, sizeof w)) res = LFT_R_LEFT;
            else if (rtc_set()) { res = LFT_R_FAILED; snprintf_(w, sizeof w, "%s", L.why); }
            else { res = LFT_R_SET; snprintf_(w, sizeof w, "RTC set, time confirmed after %u.%u s", L.sync_ms / 1000u, L.sync_ms % 1000u / 100u); }
        } else if (ms_now() - L.t0_ms >= L.limit_s * 1000u) { res = LFT_R_TIMEOUT; timeout_text(w, sizeof w, L.limit_s); }
        if (res < 0) return;
        log_printf("lftime: %s for the time-source selector: %s; receiver given back: %s", NAME[sys], w, L.was);
        finish();
        m_time_lf_done(sys, res, w);
        return;
    }
    if (L.sys && L.limit_s && ms_now() - L.t0_ms >= L.limit_s * 1000u) {
        log_printf("lftime: %s ended after %u s (%s); receiver given back: %s", NAME[L.sys], L.limit_s, L.confirmed ? "time confirmed" : "no confirmed time", L.was);
        finish();
    }
}

/* ------------------------------------------------------------------ console */
static void status(void)
{
    static const char *const PLL[4] = { "frequency search", "pull-in (fast)", "pull-in (medium)", "TRACK" };
    char d[24], fl[72];
    uint32_t now = ms_now();
    if (!L.sys) dprintf("lftime: idle (lftime dcf77|eczas start [seconds] | lftime sync dcf77|eczas [timeout s])");
    else {
        uint32_t run = (now - L.t0_ms) / 1000u;
        work();
        if (!L.sys) return;
        if (L.limit_s) dprintf("lftime: %s (%s) decoding for %u s of %u s, receiver USB %u Hz FIL%d AGC slow", NAME[L.sys], LONG[L.sys], run, L.limit_s, DIAL[L.sys], LFT_FIL);
        else dprintf("lftime: %s (%s) decoding for %u s, receiver USB %u Hz FIL%d AGC slow", NAME[L.sys], LONG[L.sys], run, DIAL[L.sys], LFT_FIL);
        if (L.sys == LFT_ECZAS) {
            int32_t f = dsp_carrier_centihz(&E.dsp);
            dprintf("lftime: carrier tone %d dBFS, C/N0 %d dB-Hz, %d.%02d Hz, carrier loop: %s", ecz_rx_level_db(&E), ecz_rx_cn0_db(&E), (int)(f / 100), (int)(f % 100),
                    PLL[E.dsp.pll_state & 3]);
            dprintf("lftime: frames: %u good, %u bad, %u by the expected frame, %u not plausible, %u refused by the clock, %u other messages; last snr %d dB",
                    E.n_ok, E.n_bad, E.n_conf, E.n_implausible, E.n_rejected, E.n_not_time, E.last_snr_db);
            if (L.confirmed) dprintf("lftime: clock: CONFIRMED by three agreeing frames after %u.%u s, %u steps since", L.sync_ms / 1000u, L.sync_ms % 1000u / 100u, E.tk.n_steps);
            else dprintf("lftime: clock: not confirmed yet (%u frame(s) wait for agreement; three agreeing frames are needed)", E.tk.ncand);
        } else {
            dprintf("lftime: carrier tone %d dBFS, C/N0 %d dB-Hz, second marks: %s, depth %d %%", dcf_rx_level_db(&D), dcf_rx_cn0_db(&D),
                    D.sec_ok ? "found" : "not found", dcf_rx_depth_pct(&D));
            dprintf("lftime: minutes: %u good, %u bad%s%s, %u confirmed, %u refused by the clock; %u seconds, %u without a mark", D.n_ok, D.n_bad,
                    D.n_bad ? ", last error: " : "", D.n_bad ? dcf_errtext(D.last_err) : "", D.n_confirmed, D.n_rejected, D.nsec, D.n_nodip);
            dprintf("lftime: gain: AGC %s, RF %u%s%s%s", agc_name(G.agc), G.rf, lft_gain_mode == GS_OFF ? " (search off)" : lft_gain_mode == GS_FIXED ? " (fixed by `lftime gain`)" :
                    G.st == GS_SEARCH ? " (search running)" : "", G.note[0] ? " - " : "", G.note);
            if (L.confirmed) dprintf("lftime: clock: CONFIRMED by two consecutive minutes after %u.%u s, %u steps since", L.sync_ms / 1000u, L.sync_ms % 1000u / 100u, D.n_steps);
            else dprintf("lftime: clock: not confirmed yet (%s; two consecutive minutes are needed)", D.have_cand ? "one minute waits for the next" : "no minute decoded");
        }
        if (L.restarts) dprintf("lftime: %u restart(s) after a missed audio set", L.restarts);
    }
    for (int s = LFT_DCF77; s <= LFT_ECZAS; s++) {
        struct lftime_fix f;
        uint32_t age;
        if (!lftime_get(s, &f)) { dprintf("lftime: %s time: none decoded yet", NAME[s]); continue; }
        age = ms_now() - f.tick_ms;
        fmt_dt(d, sizeof d, f.utc + age / 1000u);
        flags_text(fl, sizeof fl, f.flags);
        if (f.live) dprintf("lftime: %s time: UTC %s.%u now (second decoded %u.%u s ago), legal time UTC+%d h, quality %u, flags:%s", NAME[s], d, age % 1000u / 100u,
                            age / 1000u, age % 1000u / 100u, f.tz_h, f.quality, fl);
        else dprintf("lftime: %s time: UTC %s now by the CPU clock (last decoded %u s ago), legal time UTC+%d h, quality %u, flags:%s", NAME[s], d, age / 1000u,
                     f.tz_h, f.quality, fl);
    }
    dprintf("lftime: receive-path delay taken off: %d us (lftime delay <us>)", lft_delay_us);
}

static int src_of(const char *s) { return !s ? 0 : streq(s, "dcf77") ? LFT_DCF77 : streq(s, "eczas") ? LFT_ECZAS : 0; }

void m_lftime_cmd(char *arg)
{
    char *tok[4] = { 0, 0, 0, 0 };
    uint32_t v = 0;
    int nt = 0, src;
    while (arg && *arg && nt < 4) {
        while (*arg == ' ') arg++;
        if (!*arg) break;
        tok[nt++] = arg;
        while (*arg && *arg != ' ') arg++;
        if (*arg) *arg++ = 0;
    }
    if (nt == 1 && streq(tok[0], "status")) { status(); return; }
    if (nt == 1 && streq(tok[0], "stop")) {
        if (!L.sys) { dprintf("lftime: nothing is being decoded"); return; }
        {
            char was[48];
            int sys = L.sys;
            uint32_t run = (ms_now() - L.t0_ms) / 1000u;
            memcpy(was, L.was, sizeof was);
            sel_abort("ended by lftime stop");
            finish();
            dprintf("lftime: %s stopped after %u s; receiver given back: %s", NAME[sys], run, was);
        }
        return;
    }
    if (nt >= 1 && streq(tok[0], "delay")) {
        if (nt == 2) {
            int neg = tok[1][0] == '-';
            if (parse_u32(tok[1] + neg, &v) || v > 500000u) { dprintf("usage: lftime delay <us, -500000..500000>"); return; }
            lft_delay_us = neg ? -(int32_t)v : (int32_t)v;
        }
        dprintf("lftime: receive-path delay (antenna -> audio sample) taken off the decoded time: %d us", lft_delay_us);
        return;
    }
    if (nt >= 1 && streq(tok[0], "gain")) {
        if (nt >= 2 && streq(tok[1], "auto")) lft_gain_mode = GS_AUTO;
        else if (nt >= 2 && streq(tok[1], "off")) lft_gain_mode = GS_OFF;
        else if (nt >= 2) {
            int a = nt < 3 ? MIF_AGC_SLOW : streq(tok[2], "off") ? MIF_AGC_OFF : streq(tok[2], "fast") ? MIF_AGC_FAST : streq(tok[2], "mid") ? MIF_AGC_MID : streq(tok[2], "slow") ? MIF_AGC_SLOW : -1;
            if (parse_u32(tok[1], &v) || v > 255u || a < 0) { dprintf("usage: lftime gain auto | off | <RF gain 0..255> [off|fast|mid|slow]"); return; }
            lft_gain_mode = GS_FIXED; lft_gain_rf = (uint8_t)v; lft_gain_agc = (uint8_t)a;
        }
        if (lft_gain_mode == GS_AUTO) dprintf("lftime: gain auto: DCF77 starts with AGC slow / RF 255; a carrier without second marks starts the RF gain search (then AGC off)");
        else if (lft_gain_mode == GS_OFF) dprintf("lftime: gain off: DCF77 stays at AGC slow / RF 255, no search");
        else dprintf("lftime: gain fixed for DCF77: RF %u, AGC %s, no search", lft_gain_rf, agc_name(lft_gain_agc));
        dprintf("lftime: (applies from the next start; e-CzasPL is phase modulated and always uses AGC slow / RF 255)");
        return;
    }
    if (nt >= 2 && (src = src_of(tok[0])) != 0 && streq(tok[1], "start")) {
        v = DEF_LIMIT_S;
        if (nt > 2 && (parse_u32(tok[2], &v) || v > 86400u)) { dprintf("usage: lftime %s start [seconds 0..86400, 0 = until stop]", tok[0]); return; }
        lftime_start(src, v);
        return;
    }
    if (nt >= 2 && streq(tok[0], "sync") && (src = src_of(tok[1])) != 0) {
        v = src == LFT_ECZAS ? DEF_TMO_ECZ_S : DEF_TMO_DCF_S;
        if (nt > 2 && (parse_u32(tok[2], &v) || v < 5u || v > 3600u)) { dprintf("usage: lftime sync %s [timeout s 5..3600]", tok[1]); return; }
        lftime_sync(src, v);
        return;
    }
    dprintf("usage: lftime dcf77|eczas start [seconds] | lftime stop | lftime status | lftime sync dcf77|eczas [timeout s] | lftime delay [us]");
    dprintf("       lftime gain auto | off | <RF 0..255> [off|fast|mid|slow]   DCF77: how the receiver's gain is set (default auto: search)");
    dprintf("       DCF77 77.5 kHz / e-CzasPL 225 kHz as time sources: the receiver is tuned to it (USB, carrier = 1 kHz tone) and given back");
}
