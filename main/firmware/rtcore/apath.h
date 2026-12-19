/* open705 product firmware - the CPU PCM audio paths (docs/FREEDV.md "PCM paths"): the small interface the FreeDV mode (main/firmware/fdv)
 * needs from the RT-core. Phase 2 of FreeDV: the real paths (IF-DSP: CPU PCM into the TX modulator, CPU PCM to the speaker /
 * phones) are another agent's work; until they are merged, rtcore/apath_stub.c implements this header with rings the emulator
 * suite (emu/fw/test_fw_fdv.py) reads and fills. The coordinator adapts the names at the merge if the real ones differ.
 *
 * All calls: main loop only (never from the 1 kHz tick), int16 PCM, rate in Hz (FreeDV: 8000 both ways). Non-blocking: every
 * call returns at once with what it took / gave.
 *
 *   apath_tx_write(s, n, rate)  modem samples for the transmitter's modulator (SSB on USB here), real time at `rate`. Returns the
 *                               samples taken (0 .. n: the path's buffer is full = the caller keeps the rest and tries later).
 *                               Used only while the RT-core reports TX ON (the normal TX gates decide that; this path keys nothing).
 *                               While samples flow the modulator takes them instead of the microphone; when they stop it gets silence.
 *   apath_tx_space(rate)        samples apath_tx_write would take now (pacing: the caller produces no more than that)
 *   apath_mic_read(s, max, rate) the microphone (or headset) speech at `rate` while TX is ON: samples given (0 = none yet)
 *   apath_rx_play(s, n, rate)   speech for the speaker / phones at `rate`; returns the samples taken (as apath_tx_write)
 *   apath_rx_mute(on)           1 = the receiver's own audio (the SSB demodulator) muted at the speaker / phones while the CPU
 *                               path plays; 0 = back to normal. The AF gain / MUTE of the radio still apply to the CPU path. */
#ifndef APATH_H
#define APATH_H
#include <stdint.h>

int  apath_tx_write(const int16_t *s, int n, int rate);
int  apath_tx_space(int rate);
int  apath_mic_read(int16_t *s, int max, int rate);
int  apath_rx_play(const int16_t *s, int n, int rate);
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
