/* open705 product firmware - the CPU PCM audio paths of rtcore/apath.h (FreeDV's interface, docs/API.md 22.7) on the transmit sample
 * stream of rtcore/txa.c and the IF-DSP 27A words 7E 0C / 7E 0D (dsp/CONTRACT.md 7.2, dsp/src/apath.inc). GPL-3. Main loop only,
 * integer only (soft-float RT-core object).
 *
 *   apath_tx_write / apath_tx_space   int16 PCM at `rate` (8 / 12 / 16 / 24 / 48 kS/s) into the ring of the transmit sample stream,
 *                                     format O705_TXA_FMT_AUDIO = the audio of the mode's own modulator (IF-DSP 7E 02 01 00), x2 (+6 dB,
 *                                     saturating: FreeDV's modem peaks at -6 dBFS, the slot's full scale = full drive). Keys nothing:
 *                                     while a voice transmission is ON (the normal gates decided) the first write - or the first
 *                                     apath_mic_read - opens the stream (closed again at the un-key) and switches the running
 *                                     transmission's source to it (tx.c tx_stream_join). Back-pressure: at most APATH_TXQ samples
 *                                     (256 ms at 8 kS/s) wait in the ring; underrun = silence (txa.c).
 *   apath_mic_read                    the microphone at `rate` while the stream runs: the IF-DSP (27A: debug word E000007C bit 31) puts the
 *                                     microphone term of its transmit chain - after the mic gain, before the SSB chain, low-passed at
 *                                     3 kHz - on DCX_REC (both slots) once it got 7E 0C 00 01 (sent here when the stream joins the
 *                                     transmission; 7E 0C 00 00 after the un-key). SSIF0 receives DCX_REC with the stream; this file
 *                                     DECIMATES (every 48000 / rate-th frame of the R slot; the DSP's low pass is the anti-alias filter).
 *                                     Full scale: the DSP's 1.0 = int16 32767 (the mic mix's level: word 58 byte 0 x 4 / 128 after
 *                                     the make-up). Without it the samples are 0 (apath_mic_ok() = 0). Latency: the DSP's 30 ms
 *                                     mic delay line + up to two 100 ms DMA sets (txa.c SETF) + what waits here.
 *   apath_rx_play / apath_rx_mute     CPU PCM to the speaker / phones / BT headset in receive (IF-DSP 7E 0D 00 vv): the samples go into
 *                                     a ring (at most APATH_RXQ = 2048 waiting: 256 ms at 8 kS/s; the return value is what was taken),
 *                                     txa.c plays them on DCR_PLAY (SSIF0 transmit in receive, 50 ms register sets, linear interpolation
 *                                     to 48 kS/s; underrun = silence, counted) and the IF-DSP adds DCR_PLAY L x 0.5 to the receive audio
 *                                     after the AF gate, before the AF level law (the volume follows AF; the radio's MUTE applies).
 *                                     The playback starts with the first apath_rx_play (word 7E 0D 00 01 | mute << 1) and stops after
 *                                     APATH_IDLE_MS without samples (word without bit 0 first, then SSIF0 off). apath_rx_mute(1) = the
 *                                     demodulator muted on the speaker / phones / BT paths (bit 1), independent of the playback; kept
 *                                     over transmissions and receiver restarts (sent again). A key-up stops the playback (the IF-DSP
 *                                     clears its bit 0 itself); while keyed the samples are dropped (counted). USB AF stays the
 *                                     receiver's. Latency: the queue (the playback starts once 100 ms wait, or 100 ms after the first
 *                                     sample) + 50..100 ms (DMA sets) + 1 DSP frame. */
#include "rt.h"
#include "api.h"
#include "tx.h"
#include "ifdsp.h"
#include "apath.h"

int txa_open_auto(int fmt, int rate);
int txa_streaming(void);
int tx_stream_join(void);
int tx_voice_keyed(void);
#define APATH_TXQ 2048u
#define MICQ 4096u
#define RXQ 4096u                                               /* ring (power of two) */
#define APATH_RXQ 2048u                                         /* samples that may wait */
#define APATH_IDLE_MS 400u
#define AP_DBG 0xE000007Cu                                      /* the IF-DSP 27A debug word: bit 31 = 7E 0C / 7E 0D exist (no 7E 00 bit is free:
                                                                 * vv bits 14..8 are the version iq.c checks, cc bits 7..0 are all used) */
#define W0C 0x7E0C0000u
#define W0D 0x7E0D0000u
static struct {
    int16_t mic[MICQ]; uint32_t mic_h, mic_t, mic_rate, mic_ph;
    int16_t rx[RXQ]; uint32_t rx_h, rx_t, rx_rate, rx_last, rx_first, rx_div, rx_sub; int32_t rx_s0, rx_s1;
    uint32_t tx_taken, tx_clip, rx_taken, rx_dropped, rx_under, rx_played, mic_frames, said;
    uint8_t mute, tap_on, rec_on, cap_rec;                      /* (issue 7) rec_on: the recorder wants 7E 0C bit 1; cap_rec: E000007C bit 30 */
    uint32_t w0d_sent, w0c_sent;                                /* the 7E 0D / 7E 0C word the IF-DSP has (0xFFFFFFFF = not known: send) */
} P = { .w0d_sent = W0D, .w0c_sent = W0C };
uint32_t apath_tx_taken, apath_rx_dropped;                      /* (tests, console) */
static struct o705_txaring *ring(void) { return (struct o705_txaring *)O705_TXA_AREA; }
static int ok_rate(int r) { return r == 8000 || r == 12000 || r == 16000 || r == 24000 || r == 48000; }
static int8_t cap_ap = -1;                                      /* -1 not asked for this IF-DSP image yet, 0 / 1 */
static uint32_t cap_crc;                                        /* the image (rtcore/images.c img_dsp_crc_seen) it was asked for */
static uint8_t used;                                            /* an apath call came since power-up: only then is the IF-DSP asked */
extern uint32_t img_dsp_crc_seen;
static int caps_ok(void)                                        /* asked once per receiver start, main loop, never while transmitting (cached) */
{
    uint32_t v = 0;
    used = 1;
    if (cap_crc != img_dsp_crc_seen) { cap_ap = -1; P.cap_rec = 0; cap_crc = img_dsp_crc_seen; }   /* (asked once per image: not after every receiver restart, whose first replies the S-meter hold owns) */
    if (cap_ap >= 0) return cap_ap;
    if (!rx_running() || tx_rx_busy() || rx_caps_bits() < 0) return 0;
    for (int i = 0; i < 3 && cap_ap < 0; i++)                  /* (a class-0 / 7 change may come first: a word not of this shape is asked again) */
        if (ifd_dbg_raw(AP_DBG, &v) && (v & 0x3F00FF00u) == 0) { cap_ap = (int8_t)(v >> 31); P.cap_rec = (uint8_t)(v >> 30 & 1u & (v >> 31)); }   /* (27C: bit 30 = the recorder) */
    if (cap_ap < 0) cap_ap = 0;
    log_printf("apath: IF-DSP %s the CPU audio paths%s (E000007C -> %08x)", cap_ap ? "has" : "has NOT", P.cap_rec ? " and the recorder" : "", v);
    return cap_ap;
}
static void say_once(uint32_t bit, const char *m) { if (!(P.said & bit)) { P.said |= bit; log_printf("apath: %s", m); } }

/* the transmission keyed in a voice mode takes the stream (and the microphone tap) from now on; 1 = streaming */
static int join(int rate)
{
    if (!txa_streaming()) {
        if (!tx_voice_keyed()) return 0;                        /* (nothing is opened outside a transmission: the next key-up stays the microphone's) */
        if (txa_open_auto(O705_TXA_FMT_AUDIO, rate) != O705_OK) return 0;
        if (!tx_stream_join()) return 0;
    }
    if (!P.tap_on && caps_ok()) {
        if (tx_ap_word(W0C | 1u) == 0) { P.tap_on = 1; P.w0c_sent = W0C | 1u; P.mic_h = P.mic_t = 0; P.mic_ph = 0; log_printf("apath: microphone -> CPU on (7E 0C 00 01)"); }
    } else if (!caps_ok()) say_once(1u, "this IF-DSP program has no microphone path (debug word E000007C bit 31, IF-DSP 27A): apath_mic_read gives silence");
    return 1;
}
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
    if (!join(rate)) return 0;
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
/* txa.c: one finished DCX_REC set (n frames of L, R 32-bit words at 48 kS/s): every div-th frame's R slot (the DSP low-passed it) */
static uint8_t mic_injected;                /* 20261220: apath_mic_inject took over the queue (tests / bench): the DMA's samples are not queued */
void apath_mic_set(const uint32_t *f, uint32_t n)
{
    uint32_t div = P.mic_rate && ok_rate((int)P.mic_rate) ? 48000u / P.mic_rate : 6u;
    P.mic_frames += n;
    if (mic_injected) return;
    for (uint32_t k = 0; k < n; k++) {
        if (P.mic_ph++ % div) continue;
        if (P.mic_h - P.mic_t >= MICQ) P.mic_t++;               /* (nobody reads: the oldest go) */
        P.mic[P.mic_h++ % MICQ] = P.tap_on ? (int16_t)((int32_t)f[2u * k + 1u] >> 16) : 0;
    }
}
int apath_mic_read(int16_t *s, int max, int rate)
{
    int n = 0;
    if (!ok_rate(rate)) return 0;
    if (P.mic_rate != (uint32_t)rate) { P.mic_rate = (uint32_t)rate; P.mic_h = P.mic_t = 0; P.mic_ph = 0; }
    if (!join(rate)) return 0;
    while (n < max && P.mic_t != P.mic_h) s[n++] = P.mic[P.mic_t++ % MICQ];
    return n;
}
int apath_mic_ok(void) { return P.tap_on; }
/* 20261220 (tests, fw-fdv; a bench aid): speech into the microphone queue at the reader's rate instead of the IF-DSP's DCX_REC samples
 * (from the first call on, until the next restart) - the emulator suites fed apath_mic_read through a code hook that faked its
 * return, which Unicorn does not honour inside every translation block (fw-fdv tx_1600: the real body ran with s = 0) */
__attribute__((section(".text.keep.apath_mic_inject"))) int apath_mic_inject(const int16_t *s, int n)
{
    int k = 0;
    if (!mic_injected) { mic_injected = 1; P.mic_t = P.mic_h; }   /* (the first call: what DCX_REC queued before goes) */
    while (k < n && P.mic_h - P.mic_t < MICQ) P.mic[P.mic_h++ % MICQ] = s[k++];
    return k;
}
__attribute__((section(".text.keep.apath_mic_room"))) int apath_mic_room(void) { return (int)(MICQ - (P.mic_h - P.mic_t)); }

/* ---- receive playback ----------------------------------------------------------------------------------------------------- */
static void sync0d(void)                                        /* the 7E 0D word the IF-DSP should have, sent when it differs */
{
    uint32_t w = W0D | (txa_play_running() ? 1u : 0u) | (P.mute ? 2u : 0u);
    if (w == P.w0d_sent || tx_rx_busy() || !rx_running() || !caps_ok()) return;
    if (rx_ap_word(w) == O705_OK) { P.w0d_sent = w; log_printf("apath: IF-DSP word %08x (playback %s, receiver %s)", w, (w & 1u) ? "on" : "off", (w & 2u) ? "muted" : "heard"); }
}
/* (issue 7) the 7E 0C word the IF-DSP should have: bit 0 the microphone tap of a joined transmission, else bit 1 while the recorder
 * records (27C: cap_rec), else 0; sent when it differs (only once the IF-DSP was asked: cap_ap known) - keyed through tx.c, else rx.c */
static void sync0c(void)
{
    uint32_t w = W0C | (P.tap_on ? 1u : (P.rec_on && P.cap_rec) ? 2u : 0u);
    int r;
    if (w == P.w0c_sent || cap_ap <= 0) return;
    if (tx_rx_busy()) r = tx_ap_word(w) == 0 ? O705_OK : O705_ESTATE;
    else r = rx_running() ? rx_ap_word(w) : O705_ESTATE;
    if (r != O705_OK) return;
    P.w0c_sent = w;
    log_printf("apath: IF-DSP word %08x (%s)", w, (w & 1u) ? "microphone -> CPU" : (w & 2u) ? "the recorder: receive audio / modulation -> CPU" : "DCX_REC off");
}
static void play_on(void);
int apath_rx_play(const int16_t *s, int n, int rate)
{
    uint32_t q; int k;
    if (n <= 0 || !ok_rate(rate)) return 0;
    if (tx_rx_busy() || !rx_running() || !caps_ok()) {          /* taken and dropped: the caller does not stall */
        P.rx_dropped += (uint32_t)n; apath_rx_dropped = P.rx_dropped;
        if (!caps_ok() && rx_running()) say_once(2u, "this IF-DSP program cannot play CPU audio (debug word E000007C bit 31, IF-DSP 27A): dropped");
        return n;
    }
    if (P.rx_rate != (uint32_t)rate) { P.rx_rate = (uint32_t)rate; P.rx_div = 48000u / (uint32_t)rate; P.rx_h = P.rx_t = 0; P.rx_sub = 0; P.rx_s0 = P.rx_s1 = 0; }
    q = P.rx_h - P.rx_t;
    k = q >= APATH_RXQ ? 0 : (int)(APATH_RXQ - q);
    if (k > n) k = n;
    for (int i = 0; i < k; i++) P.rx[(P.rx_h + (uint32_t)i) % RXQ] = s[i];
    if (q == 0 && k) P.rx_first = ms_now();                     /* (the first samples after an empty queue) */
    P.rx_h += (uint32_t)k; P.rx_taken += (uint32_t)k;
    P.rx_last = ms_now();
    if (!txa_play_running() && P.rx_h - P.rx_t >= P.rx_rate / 10u) play_on();   /* 100 ms waiting = the two DMA sets: a start without a gap */
    return k;
}
static void play_on(void)                                       /* (apath_rx_play, apath_poll) the playback starts: SSIF0, then the word */
{
    if (txa_play_start()) { P.rx_dropped += P.rx_h - P.rx_t; apath_rx_dropped = P.rx_dropped; P.rx_t = P.rx_h; return; }   /* (no frame clock: dropped) */
    sync0d();
}
void apath_rx_fill(uint32_t *b, uint32_t n)                    /* txa.c: n DCR_PLAY frames, L = sample << 16 (interpolated), R = 0 */
{
    uint32_t div = P.rx_div ? P.rx_div : 1u;
    for (uint32_t k = 0; k < n; k++) {
        int32_t v;
        if (P.rx_sub == 0) {
            P.rx_s0 = P.rx_s1;
            if (P.rx_t != P.rx_h) { P.rx_s1 = P.rx[P.rx_t++ % RXQ]; P.rx_played++; }
            else { P.rx_s1 = 0; P.rx_under++; }
        }
        v = P.rx_s0 + (P.rx_s1 - P.rx_s0) * (int32_t)P.rx_sub / (int32_t)div;
        if (++P.rx_sub >= div) P.rx_sub = 0;
        b[2u * k] = (uint32_t)v << 16; b[2u * k + 1u] = 0;
    }
}
void apath_rx_mute(int on) { P.mute = (uint8_t)(on != 0); used = 1; sync0d(); }   /* (FreeDV calls it first: the IF-DSP is asked in receive) */
void apath_cap_reset(void) { cap_ap = -1; }                     /* (tests, console: ask again) */
void apath_rx_started(void) { if (P.w0d_sent != W0D || P.mute) P.w0d_sent = 0xFFFFFFFFu; if (P.w0c_sent != W0C) P.w0c_sent = 0xFFFFFFFFu; }   /* (a fresh program: its default is 7E 0D 00 00 / 7E 0C 00 00) */
void apath_key_end(void)
{
    P.tap_on = 0;                                               /* (the 7E 0C word after it: sync0c, in receive) */
    if (P.w0d_sent != 0xFFFFFFFFu) P.w0d_sent &= ~1u;           /* the key-up cleared the IF-DSP's playback bit */
}
void apath_poll(void)
{
    if (txa_play_running()) {
        if (tx_rx_busy()) { txa_play_stop(); P.rx_h = P.rx_t; }  /* (a key-up: the IF-DSP dropped the playback itself) */
        else if (P.rx_t == P.rx_h && ms_now() - P.rx_last > APATH_IDLE_MS) {
            uint32_t w = W0D | (P.mute ? 2u : 0u);
            if (rx_ap_word(w) == O705_OK) P.w0d_sent = w;       /* (the word first: the IF-DSP stops reading before the line stops) */
            txa_play_stop();
        }
    }
    if (!txa_play_running() && P.rx_h != P.rx_t && !tx_rx_busy() && rx_running() && ms_now() - P.rx_first > 100u) play_on();   /* (less than 100 ms came: started anyway) */
    if (tx_rx_busy() || !rx_running()) return;
    if (used && cap_ap < 0) (void)caps_ok();                    /* asked in receive once apath is in use (before a transmission needs it) */
    sync0c();
    sync0d();
}
/* (issue 7, rtcore/rec.c) the recorder: 7E 0C bit 1 wanted (DCX_REC = the receive audio / the modulation, IF-DSP 27C). Returns 1 = the
 * IF-DSP has it, 0 = it has not, -1 = not known yet (asked in receive). A transmission with the microphone tap (FreeDV: apath_mic_read)
 * keeps bit 0 instead - the recorder then gets the microphone (bit 1 would hand FreeDV its own modem output). */
int apath_rec(int on)
{
    P.rec_on = (uint8_t)(on != 0);
    if (!on) { sync0c(); return 0; }
    used = 1;
    if (cap_ap < 0 && rx_running() && !tx_rx_busy()) (void)caps_ok();
    if (cap_ap < 0) return -1;
    sync0c();
    return cap_ap && P.cap_rec;
}
int apath_rx_muted(void) { return P.mute; }
int apath_describe(char *o, int cap)
{
    int c = rx_caps_bits();
    return snprintf_(o, cap, "apath: IF-DSP %s (7E 00 caps %04x)\n"
                     "apath: tx taken %u clipped %u; microphone %s, %u DCX_REC frames, rate %u, %u waiting\n"
                     "apath: playback %s, rate %u, taken %u played %u underruns %u dropped %u waiting %u; receiver %s; 7E 0D sent %08x",
                     c < 0 ? "not running" : cap_ap < 0 ? "not asked yet" : cap_ap ? "has the CPU audio paths" : "WITHOUT the CPU audio paths (not 27A)", c < 0 ? 0 : c,
                     P.tx_taken, P.tx_clip, P.tap_on ? "ON" : "off", P.mic_frames, P.mic_rate, P.mic_h - P.mic_t,
                     txa_play_running() ? "RUNNING" : "idle", P.rx_rate, P.rx_taken, P.rx_played, P.rx_under, P.rx_dropped, P.rx_h - P.rx_t,
                     P.mute ? "MUTED" : "heard", P.w0d_sent);
}
