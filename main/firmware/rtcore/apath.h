/* open705 product firmware - the CPU PCM audio paths (docs/FREEDV.md "PCM paths", docs/API.md 22.7): the small interface the FreeDV mode
 * (main/firmware/fdv) and any CPU-side voice feature needs from the RT-core. Implemented for real in rtcore/apath.c (20261219v12) on
 * rtcore/txa.c and the IF-DSP 27A words 7E 0C / 7E 0D (dsp/CONTRACT.md 7.2); rtcore/apath_stub.c (FreeDV branch, emulator only)
 * implements the same header with the rings below - a build links exactly one of the two.
 *
 * All calls: main loop only (never from the 1 kHz tick), int16 PCM, rate in Hz (8000 / 12000 / 16000 / 24000 / 48000; FreeDV: 8000
 * both ways). Non-blocking: every call returns at once with what it took / gave.
 *
 *   apath_tx_write(s, n, rate)  modem samples for the transmitter's modulator (SSB on USB here), real time at `rate`. Returns the
 *                               samples taken (0 .. n: the path's buffer is full = the caller keeps the rest and tries later).
 *                               Used only while the RT-core reports TX ON (the normal TX gates decide that; this path keys nothing).
 *                               While samples flow the modulator takes them instead of the microphone; when they stop it gets silence.
 *   apath_tx_space(rate)        samples apath_tx_write would take now (pacing: the caller produces no more than that)
 *   apath_mic_read(s, max, rate) the microphone (or headset) speech at `rate` while TX is ON: samples given (0 = none yet). The first
 *                               call of a transmission joins it (the CPU's stream becomes the modulator's source, as apath_tx_write)
 *   apath_mic_ok()              1 = the samples are the microphone (IF-DSP 27A, 7E 0C on in this transmission), 0 = silence
 *   apath_rx_play(s, n, rate)   speech for the speaker / phones / BT headset at `rate`; returns the samples taken (as apath_tx_write;
 *                               while transmitting / without a capable IF-DSP: taken and dropped)
 *   apath_rx_mute(on)           1 = the receiver's own audio (the demodulator) muted at the speaker / phones / BT headset; 0 = back to
 *                               normal (USB AF stays the receiver's). The AF gain / MUTE of the radio still apply to the CPU path. */
#ifndef APATH_H
#define APATH_H
#include <stdint.h>

int  apath_tx_write(const int16_t *s, int n, int rate);
int  apath_tx_space(int rate);
int  apath_mic_read(int16_t *s, int max, int rate);
int  apath_mic_inject(const int16_t *s, int n);   /* 20261220 (tests / bench): speech into the microphone queue instead of DCX_REC */
int  apath_mic_room(void);
int  apath_mic_ok(void);
int  apath_rx_play(const int16_t *s, int n, int rate);
uint32_t apath_rx_underruns(void);                       /* 20261224: samples (at the playback rate) the speaker asked for and did not get, since power-on */
void apath_rx_mute(int on);

/* stub only (rtcore/apath_stub.c; emu/fw/test_fw_fdv.py): every ring is power-of-two samples, head / tail count samples for ever */
#define APATH_STUB_RING 8192u
struct apath_stub {
    uint32_t magic;                                     /* APATH_STUB_MAGIC */
    uint32_t tx_head, tx_tail, tx_drop;                 /* TX capture (producer apath_tx_write, consumer the test) */
    uint32_t rx_head, rx_tail, rx_drop;                 /* RX capture (producer apath_rx_play) */
    uint32_t mic_head, mic_tail;                        /* microphone feed (producer the test, consumer apath_mic_read) */
    uint32_t tx_rate, rx_rate, mic_rate;                /* rate of the last call */
    uint32_t mute, mutes;                               /* apath_rx_mute state, calls */
    uint32_t tx_calls, rx_calls, mic_calls;
    uint32_t tx_drain_us;                               /* apath_tx_space model: the modulator drains at tx_rate from here */
    uint32_t tx_fill;                                   /* samples queued in the modelled modulator buffer */
    int16_t  tx[APATH_STUB_RING], rx[APATH_STUB_RING], mic[APATH_STUB_RING];
};
#define APATH_STUB_MAGIC 0x48544150u                    /* "PATH" */
#define APATH_STUB_TXBUF 2048u                          /* the modelled modulator buffer (256 ms at 8 kS/s) */
extern struct apath_stub apath_stub;
#endif
