/* open705 product firmware - the CPU PCM audio paths of rtcore/apath.h (FreeDV's interface, docs/API.md 22.7) on the transmit sample
 * stream of rtcore/txa.c. GPL-3. Main loop only, integer only (soft-float RT-core object).
 *
 *   apath_tx_write / apath_tx_space   int16 PCM at `rate` (8 / 12 / 16 / 24 / 48 kS/s) into the ring of the transmit sample stream,
 *                                     format O705_TXA_FMT_AUDIO = the audio of the mode's own modulator (IF-DSP 7E 02 01 00: SSB / AM /
 *                                     FM filters and limits as the microphone gets them), x2 (+6 dB, saturating: FreeDV's modem peaks at
 *                                     -6 dBFS, the slot's full scale = full drive). Keys nothing: while a voice transmission is ON (the
 *                                     normal gates decided) the first write opens the stream (closed again at the un-key) and switches
 *                                     the running transmission's source to it (tx.c tx_stream_join). Back-pressure: at most APATH_TXQ
 *                                     samples (256 ms at 8 kS/s) wait in the ring; underrun = silence (txa.c).
 *   apath_mic_read                    the microphone at `rate` while the stream runs: the R slot of DCX_REC (SSIF0 receive, which the
 *                                     stream runs anyway), 48 -> rate by averaging. NEEDS the IF-DSP to put the microphone (IN_MICH) on
 *                                     DCX_REC R while keyed: not in IF-DSP 25U (docs/API.md 22.7) - until then the samples are what the
 *                                     IF-DSP sends there (silence / receive audio): apath_mic_ok() = 0.
 *   apath_rx_play / apath_rx_mute     NOT available with IF-DSP 25U: CPU PCM to the speaker needs DCR_PLAY in receive + the IF-DSP mixing
 *                                     DCR_PLAY L into the speaker path with the demodulator muted (docs/API.md 22.2). Taken and dropped
 *                                     (counted, logged once) so a caller does not stall; the mute state is kept for that future path. */
#include "rt.h"
#include "api.h"
#include "apath.h"

int txa_open_auto(int fmt, int rate);
int txa_streaming(void);
int tx_stream_join(void);
#define APATH_TXQ 2048u
#define MICQ 4096u
static struct {
    int16_t mic[MICQ]; uint32_t mic_h, mic_t, mic_rate, mic_sum, mic_n; int32_t mic_acc;
    uint32_t tx_taken, tx_clip, rx_dropped, mute, said;
} P;
uint32_t apath_tx_taken, apath_rx_dropped;                      /* (tests, console) */
static struct o705_txaring *ring(void) { return (struct o705_txaring *)O705_TXA_AREA; }
static int ok_rate(int r) { return r == 8000 || r == 12000 || r == 16000 || r == 24000 || r == 48000; }

int apath_tx_space(int rate)
{
    struct o705_txaring *r = ring();
    uint32_t q;
    if (!ok_rate(rate)) return 0;
    if (r->magic != O705_TXA_MAGIC || r->fmt != O705_TXA_FMT_AUDIO || r->rate != (uint32_t)rate) return (int)APATH_TXQ;   /* (opened by the first write) */
    q = r->head - r->tail;
    return q >= APATH_TXQ ? 0 : (int)(APATH_TXQ - q);
}
int apath_tx_write(const int16_t *s, int n, int rate)
{
    struct o705_txaring *r = ring();
    int k;
    if (n <= 0 || !ok_rate(rate)) return 0;
    if (txa_open_auto(O705_TXA_FMT_AUDIO, rate) != O705_OK) return 0;
    tx_stream_join();                                           /* (keyed in a voice mode: the stream is the source from now on) */
    k = apath_tx_space(rate);
    if (k > n) k = n;
    for (int i = 0; i < k; i++) {
        int32_t v = 2 * (int32_t)s[i];
        if (v > 32767) { v = 32767; P.tx_clip++; } else if (v < -32768) { v = -32768; P.tx_clip++; }
        O705_TXA_DATA(r)[(r->head + (uint32_t)i) % O705_TXA_SAMPLES] = (int16_t)v;
    }
    r->head = r->head + (uint32_t)k;
    P.tx_taken += (uint32_t)k; apath_tx_taken = P.tx_taken;
    return k;
}
/* txa.c: one finished DCX_REC set (n frames of L, R 32-bit words at 48 kS/s): the R slot averaged down to the reader's rate */
void apath_mic_set(const uint32_t *f, uint32_t n)
{
    uint32_t div = P.mic_rate && ok_rate((int)P.mic_rate) ? 48000u / P.mic_rate : 6u;
    for (uint32_t k = 0; k < n; k++) {
        P.mic_acc += (int32_t)f[2u * k + 1u] >> 16; P.mic_n++;
        if (P.mic_n >= div) {
            if (P.mic_h - P.mic_t >= MICQ) P.mic_t++;           /* (nobody reads: the oldest go) */
            P.mic[P.mic_h++ % MICQ] = (int16_t)(P.mic_acc / (int32_t)div);
            P.mic_acc = 0; P.mic_n = 0;
        }
    }
}
int apath_mic_read(int16_t *s, int max, int rate)
{
    int n = 0;
    if (!ok_rate(rate)) return 0;
    if (P.mic_rate != (uint32_t)rate) { P.mic_rate = (uint32_t)rate; P.mic_h = P.mic_t = 0; P.mic_acc = 0; P.mic_n = 0; }
    if (!txa_streaming()) {                                     /* 20261220: the first read opens the stream too (as the first write does): a
                                                                 * modem that waits for speech before its first sample (FreeDV 700E) never wrote -
                                                                 * the microphone was never read (fw-fdv tx_700e; unified apath.c does the same) */
        if (max <= 0 || txa_open_auto(O705_TXA_FMT_AUDIO, rate) != O705_OK) return 0;
        tx_stream_join();
        if (!txa_streaming()) return 0;
    }
    while (n < max && P.mic_t != P.mic_h) s[n++] = P.mic[P.mic_t++ % MICQ];
    return n;
}
int apath_mic_ok(void) { return 0; }                            /* the IF-DSP does not put the microphone on DCX_REC yet */
int apath_rx_play(const int16_t *s, int n, int rate)
{
    (void)s; (void)rate;
    if (n <= 0) return 0;
    P.rx_dropped += (uint32_t)n; apath_rx_dropped = P.rx_dropped;
    if (!P.said) { P.said = 1; log_printf("apath: CPU audio to the speaker is not available with this IF-DSP program (docs/API.md 22.2): dropped"); }
    return n;
}
void apath_rx_mute(int on) { P.mute = (uint32_t)(on != 0); }
