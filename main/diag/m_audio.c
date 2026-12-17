/* open705 diagnostic firmware - module AUDIO: session, SSIF0 / DMA stream, playback, capture, meters.
 *
 * The link is the stock one (docs/RX_CONTROL.md 2, main/probes/audio_common/aud.c): SSIF0 slave, 48 kHz, two
 * 32-bit slots, DMAC channel 3 receives DCX_REC, channel 4 sends DCR_PLAY, each in the stock ping-pong
 * configuration (two register sets, CHCFG 0x61122263 / 0x6122226C, re-armed with CHCFG |= 0x41000000 and
 * CHCTRL = CLREND | CLRTC after every set, as the stock tick FUN_20005c48 does). The pins, the SSIF
 * registers and the start instant (SETEN directly after the tenth word-select edge, stock order) are
 * aud_ssif_start() of the probes, unchanged; only the second register set and REN | RSW are added before it.
 * Differences from stock, both because this image runs without interrupts:
 *   - one register set is 2400 frames (50 ms) instead of 36 (0.75 ms); the pump runs from bg_poll(), i.e.
 *     from every bounded wait of the image, and has to come round once per 50 ms;
 *   - a missed set stops the stream (the chip clears EN when REN was not set again): audio_stream_ok() = 0,
 *     nothing is repeated on the wire.
 * Frame layout of DCR_PLAY as the stock pump FUN_200ffe2c fills its buffer: word 0 of a frame = playback
 * to the speaker path, 8 kHz samples in every 6th frame as sample << 16, the five frames between zero;
 * word 1 = audio to the transmit modulator. Word 1 is NEVER written here: both buffers are cleared at the
 * start and tx_fill() only stores to even word indexes.
 * Nothing here uses the SD card (rails are on while a session is open: out.c). */
#include "diag.h"
#include "aud.h"
#include "m_audio.h"
#include "m_tx.h"

#define HALF       AUDIO_HALF_FRAMES
#define CH_RX      AUD_CH_RX0
#define CH_TX      AUD_CH_TX0
#define ST_EN      0x01u
#define ST_ENDTC   0x60u                    /* END | TC */
#define ST_SR      0x80u                    /* register set in use */

static uint32_t txb[2][HALF * 2u], rxb[2][HALF * 2u];
char audio_why[96];
int aud_refs, aud_stream_on;                /* (read by the emulation tests) */
uint32_t aud_rx_halves, aud_tx_halves, aud_xruns, aud_stalls;
static uint8_t in_pump, last_rx = 0xFF, last_tx = 0xFF;
static uint32_t t_first, t_last, t_alive, n_timed;

static struct { const int16_t *pcm; uint32_t n, pos; uint8_t active, drain; } play;
static struct { int16_t *out; uint32_t n, max; int32_t acc; uint8_t mode, ph; } cap;
static struct { uint64_t sq[2]; uint32_t n, zc, pk[2], txpk; int16_t prev; } acc;

const char *audio_err(int e)
{
    switch (e) {
    case AUD_OK: return "ok";
    case AUD_E_RAILS: return "PWRS refused";
    case AUD_E_NOSRC: return "no DSP image";
    case AUD_E_BOOT: return "FPGA / IF-DSP boot failed";
    case AUD_E_LINK: return "IF-DSP command link";
    case AUD_E_CLOCK: return "no word clock";
    case AUD_E_ARG: return "bad argument";
    case AUD_E_STALL: return "stream stopped";
    case AUD_E_FILE: return "file";
    case AUD_E_ABORT: return "aborted";
    case AUD_E_CLOSED: return "no session";
    case AUD_E_TX: return "transmit module on";
    }
    return "?";
}

/* ---- stream ---- */
static int stream_start(void)
{
    memset(txb, 0, sizeof txb); memset(rxb, 0, sizeof rxb);
    memset(&play, 0, sizeof play); memset(&cap, 0, sizeof cap); memset(&acc, 0, sizeof acc);
    aud_rx_halves = aud_tx_halves = aud_xruns = aud_stalls = 0; last_rx = last_tx = 0xFF; n_timed = 0;
    aud_dma_rx_arm(AUD_SRC_REC, (uint32_t)rxb[0], HALF * 8u);
    aud_dma_tx_arm((uint32_t)txb[0], HALF * 8u);
    REG32(DMAC_CH(CH_RX) + DM_N1DA) = (uint32_t)rxb[1];             /* second register set + REN | RSW: the stock ping-pong */
    REG32(DMAC_CH(CH_RX) + DM_CHCFG) = 0x61122263u;
    REG32(DMAC_CH(CH_TX) + DM_N1SA) = (uint32_t)txb[1];
    REG32(DMAC_CH(CH_TX) + DM_CHCFG) = 0x6122226Cu;
    if (aud_ssif_start(AUD_SRC_REC, 1)) {                           /* SETEN of both right after the tenth FRM edge */
        aud_dma_stop(CH_TX); aud_dma_stop(CH_RX);
        aud_ssif_stop(AUD_SRC_REC, 1);
        snprintf_(audio_why, sizeof audio_why, "no word clock on FRM (P2_9): the IF-DSP / FPGA give no audio clocks");
        return AUD_E_CLOCK;
    }
    t_alive = ccnt_read();
    aud_stream_on = 1;
    return AUD_OK;
}

static void stream_stop(void)
{
    aud_stream_on = 0;
    aud_dma_stop(CH_TX); aud_dma_stop(CH_RX);
    aud_ssif_stop(AUD_SRC_REC, 1);                                  /* transmitter off, P2_11 an input again, module clock off */
    play.active = 0; cap.mode = AUD_CAP_OFF;
}

static void tx_fill(int h)
{
    uint32_t *b = txb[h];
    for (uint32_t k = 0; k < HALF / 6u; k++) {                      /* even word indexes only: the playback slot */
        int16_t s = 0;
        if (play.active && play.pos < play.n) s = play.pcm[play.pos++];
        b[12u * k] = (uint32_t)(uint16_t)s << 16;
        if ((uint32_t)(s < 0 ? -s : s) > acc.txpk) acc.txpk = (uint32_t)(s < 0 ? -s : s);
    }
    if (play.active && play.pos >= play.n && ++play.drain >= 3) play.active = 0;   /* this set and the one before have left the wire */
}

static audio_sink_fn sink;                  /* continuous receive tap (audio_sink_set): 400 samples at 8 kHz per finished set */
static int16_t sink_buf[HALF / 6u];
static int32_t sink_acc;
void audio_sink_set(audio_sink_fn fn) { sink = fn; sink_acc = 0; }

static void rx_take(int h)
{
    const uint32_t *b = rxb[h];
    uint32_t sn = 0;
    for (uint32_t i = 0; i < HALF; i++) {
        int32_t l = (int16_t)(b[2u * i] >> 16), r = (int16_t)(b[2u * i + 1u] >> 16);
        uint32_t al = (uint32_t)(l < 0 ? -l : l), ar = (uint32_t)(r < 0 ? -r : r);
        if (al > acc.pk[0]) acc.pk[0] = al;
        if (ar > acc.pk[1]) acc.pk[1] = ar;
        acc.sq[0] += (uint32_t)(l * l); acc.sq[1] += (uint32_t)(r * r);
        if ((l >= 0) != (acc.prev >= 0)) acc.zc++;
        acc.prev = (int16_t)l;
        if (sink) { sink_acc += l; if (i % 6u == 5u) { sink_buf[sn++] = (int16_t)(sink_acc / 6); sink_acc = 0; } }
        if (cap.mode == AUD_CAP_8K) {
            cap.acc += l;
            if (++cap.ph == 6u) { cap.out[cap.n++] = (int16_t)(cap.acc / 6); cap.acc = 0; cap.ph = 0; if (cap.n >= cap.max) cap.mode = AUD_CAP_OFF; }
        } else if (cap.mode == AUD_CAP_48K) {
            cap.out[cap.n++] = (int16_t)l; cap.out[cap.n++] = (int16_t)r;
            if (cap.n + 2u > cap.max) cap.mode = AUD_CAP_OFF;
        }
    }
    acc.n += HALF;
    if (sink) sink(sink_buf, sn, t_last);    /* t_last: the cycle counter read when this set was noticed (audio_poll) */
}

/* one channel: a finished register set is acknowledged and re-armed first (stock order), then worked on */
static int pump(int ch, uint8_t *last)
{
    uint32_t b = DMAC_CH(ch), st = REG32(b + DM_CHSTAT);
    int done;
    if (!(st & ST_ENDTC)) {
        if (!(st & ST_EN)) { aud_stalls++; aud_stream_on = 0; }
        return -1;
    }
    done = (st & ST_SR) ? 0 : 1;                                    /* SR = the set in use now: the other one is complete */
    REG32(b + DM_CHCTRL) = 0x60u;                                   /* CLREND | CLRTC */
    REG32(b + DM_CHCFG) = REG32(b + DM_CHCFG) | 0x41000000u;        /* REN again (+ DEM), as stock */
    if (*last == (uint8_t)done) aud_xruns++;                        /* the same set twice: one was missed */
    *last = (uint8_t)done;
    return done;
}

void audio_poll(void)
{
    int h;
    if (!aud_stream_on || in_pump) return;
    in_pump = 1;
    if ((h = pump(CH_RX, &last_rx)) >= 0) {
        uint32_t t = ccnt_read();
        if (!n_timed++) t_first = t;
        t_last = t_alive = t;
        rx_take(h); aud_rx_halves++;
    }
    else if (ccnt_read() - t_alive > (CPU_HZ / 1000u) * 300u) {     /* six sets overdue: BCLK / FRM are gone */
        aud_stalls++; aud_stream_on = 0;
        snprintf_(audio_why, sizeof audio_why, "no DMA progress for 300 ms: audio clocks (BCLK / FRM) lost");
    }
    if (aud_stream_on && (h = pump(CH_TX, &last_tx)) >= 0) { tx_fill(h); aud_tx_halves++; }
    if (!aud_stream_on) { play.active = 0; cap.mode = AUD_CAP_OFF; }
    in_pump = 0;
}

int audio_stream_ok(void) { return aud_stream_on; }

uint32_t audio_frame_rate(void)
{
    uint32_t dt = t_last - t_first;
    if (n_timed < 3u || !dt) return 0;
    return (uint32_t)(((uint64_t)(n_timed - 1u) * HALF * CPU_HZ) / dt);
}

/* ---- session ---- */
static uint8_t aud_busy;                    /* a session is open, being opened or being closed */
static void shutdown(void)
{
    stream_stop();
    m_audio_dsp_down();
    rails_put();
    aud_busy = 0;
    log_printf("audio: session closed (%u / %u sets received / sent, %u missed, %u stalls)", aud_rx_halves, aud_tx_halves, aud_xruns, aud_stalls);
}

int audio_open(void)
{
    int r;
    if (m_tx_active()) {                    /* never beside the transmit module: DCR_PLAY also feeds the modulator (M_AUDIO.md 10) */
        snprintf_(audio_why, sizeof audio_why, "the transmit module is on (tx off first)");
        if (aud_refs) audio_force_close();
        return AUD_E_TX;
    }
    if (aud_refs) { aud_refs++; return AUD_OK; }
    audio_why[0] = 0;
    aud_busy = 1;                           /* a fault from here on: audio_fault_reset() has work to do */
    if (!rails_get()) { aud_busy = 0; snprintf_(audio_why, sizeof audio_why, "PWRS refused by the rail interlock (SCTXS not low?)"); return AUD_E_RAILS; }
    if ((r = m_audio_dsp_up()) != AUD_OK) { rails_put(); aud_busy = 0; log_printf("audio: open failed: %s", audio_why); return r; }
    if ((r = stream_start()) != AUD_OK) { m_audio_dsp_down(); rails_put(); aud_busy = 0; log_printf("audio: open failed: %s", audio_why); return r; }
    aud_refs = 1;
    log_printf("audio: session open%s, IF-DSP program %s, volume %u, %s, route %u", audio_shared() ? " in the IF-DSP module's receiver session" : "",
               aud_dsp_ver, aud_vol, aud_muted ? "muted" : "gate open", aud_route);
    return AUD_OK;
}

void audio_close(void)
{
    if (aud_refs <= 0) return;
    if (--aud_refs == 0) shutdown();
}

void audio_force_close(void)
{
    if (aud_refs <= 0) return;
    aud_refs = 0;
    shutdown();
}

void audio_fault_reset(void)
{
    if (!aud_refs && !aud_stream_on && !aud_busy) return;                        /* no session: nothing of ours to put back */
    aud_refs = 0; aud_stream_on = 0; in_pump = 0; aud_busy = 0; play.active = 0; cap.mode = AUD_CAP_OFF;
    aud_dma_stop(CH_TX); aud_dma_stop(CH_RX);
    aud_ssif_stop(AUD_SRC_REC, 1);
    m_audio_dsp_fault();
}

int audio_is_open(void) { return aud_refs > 0; }

/* ---- playback ---- */
int audio_play_start(const int16_t *pcm, uint32_t n)
{
    if (!aud_refs) return AUD_E_CLOSED;
    if (!aud_stream_on) return AUD_E_STALL;
    if (!pcm || !n) return AUD_E_ARG;
    play.active = 0;
    play.pcm = pcm; play.n = n; play.pos = 0; play.drain = 0;
    play.active = 1;
    return AUD_OK;
}
int  audio_play_busy(void) { return play.active; }
void audio_play_stop(void) { play.active = 0; }
uint32_t audio_play_left(void) { return play.active ? play.n - play.pos : 0; }

static const int16_t sine64[65] = {
    0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212,
    0, -3212, -6393, -9512, -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609,
    -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212, 0 };

uint32_t audio_tone_render(int16_t *dst, uint32_t max, unsigned hz, unsigned ms, unsigned level)
{
    uint32_t n = ms * (AUDIO_PLAY_FS / 1000u), fade = 80u, phase = 0, step;
    if (hz < 50u || hz > 3400u || ms < 20u || level > 32767u || n > max) return 0;
    if (fade > n / 2u) fade = n / 2u;
    step = (uint32_t)(((uint64_t)hz << 32) / AUDIO_PLAY_FS);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t ix = phase >> 26, fr = (phase >> 18) & 0xFFu, env = 256u;
        int32_t s = sine64[ix] + (((int32_t)sine64[ix + 1u] - sine64[ix]) * (int32_t)fr) / 256;
        if (i < fade) env = i * 256u / fade;
        else if (i >= n - fade) env = (n - 1u - i) * 256u / fade;
        s = s * (int32_t)level / 32767;
        dst[i] = (int16_t)(s * (int32_t)env / 256);
        phase += step;
        if ((i & 0xFFFu) == 0) bg_poll();
    }
    return n;
}

/* ---- capture ---- */
int audio_capture_start(int mode, int16_t *dst, uint32_t max_samples)
{
    if (!aud_refs) return AUD_E_CLOSED;
    if (!aud_stream_on) return AUD_E_STALL;
    if ((mode != AUD_CAP_8K && mode != AUD_CAP_48K) || !dst || max_samples < 2u) return AUD_E_ARG;
    cap.mode = AUD_CAP_OFF;
    cap.out = dst; cap.n = 0; cap.max = max_samples; cap.acc = 0; cap.ph = 0;
    cap.mode = (uint8_t)mode;
    return AUD_OK;
}
uint32_t audio_capture_count(void) { return cap.n; }
int  audio_capture_busy(void) { return cap.mode != AUD_CAP_OFF; }
uint32_t audio_capture_stop(void) { cap.mode = AUD_CAP_OFF; return cap.n; }

/* ---- meters ---- */
static int db10_of(uint32_t v)              /* 200 * log10(v / 32768), table of log2(1 + i/16) * 1024 with interpolation */
{
    static const uint16_t lg[17] = { 0, 90, 174, 254, 330, 402, 470, 536, 599, 659, 717, 773, 827, 879, 929, 977, 1024 };
    uint32_t e, m, i, f; int32_t l2;
    if (!v) return -999;
    e = 31u - (uint32_t)__builtin_clz(v);
    m = e >= 12u ? v >> (e - 12u) : v << (12u - e);                 /* 1.12 fixed point, 4096..8191 */
    i = (m >> 8) & 15u; f = m & 0xFFu;
    l2 = (int32_t)(e * 1024u + lg[i] + ((uint32_t)(lg[i + 1u] - lg[i]) * f >> 8)) - 15 * 1024;
    return l2 * 6021 / 102400;                                      /* 20 log10(2) = 6.0206 dB per octave */
}

static void meter(struct audio_meter *m, uint32_t pk, uint64_t sq, uint32_t n)
{
    m->peak = (uint16_t)(pk > 65535u ? 65535u : pk);
    m->rms = n ? (uint16_t)aud_isqrt64(sq / n) : 0;
    m->db10 = (int16_t)db10_of(m->rms);
    m->hz = 0;
}

void audio_levels_take(struct audio_levels *l)
{
    meter(&l->rx_l, acc.pk[0], acc.sq[0], acc.n);
    meter(&l->rx_r, acc.pk[1], acc.sq[1], acc.n);
    meter(&l->tx, acc.txpk, 0, 0);
    l->rx_l.hz = acc.n ? (uint16_t)(((uint64_t)acc.zc * AUDIO_FS) / (2u * acc.n)) : 0;
    l->frames = acc.n;
    acc.sq[0] = acc.sq[1] = 0; acc.n = acc.zc = acc.pk[0] = acc.pk[1] = acc.txpk = 0;
}
