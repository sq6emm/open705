/* open705 product firmware - stand-in for the CPU PCM audio paths (rtcore/apath.h; docs/FREEDV.md "PCM paths", phase 2).
 *
 * Until the real paths (CPU PCM -> TX modulator, CPU PCM -> speaker) are merged, this file implements apath.h with three rings in
 * BSS that the emulator suite fw-fdv reads (TX and RX capture) and fills (microphone): nothing reaches the IF-DSP, nothing is
 * keyed or played. The transmit side models the modulator's input buffer (APATH_STUB_TXBUF samples, drained at the rate of the
 * last write from the RT-core's microsecond clock), so a caller paced by apath_tx_space produces samples at real time, as it
 * will against the real path. Main loop only; no float (soft-float RT-core object). */
#include <stdint.h>
#include "apath.h"

uint32_t rt_us_now(void);
struct apath_stub apath_stub = { .magic = APATH_STUB_MAGIC };
#define S apath_stub
#define MASK (APATH_STUB_RING - 1u)

static void tx_drain(int rate)                          /* the modelled modulator took rate samples / s since the last look */
{
    uint32_t now = rt_us_now(), dt = now - S.tx_drain_us, k;
    if (rate <= 0) rate = 8000;
    k = (uint32_t)(((uint64_t)dt * (uint32_t)rate) / 1000000u);
    if (!k) return;
    S.tx_drain_us += (uint32_t)(((uint64_t)k * 1000000u) / (uint32_t)rate);
    S.tx_fill = S.tx_fill > k ? S.tx_fill - k : 0u;
    if (!S.tx_fill) S.tx_drain_us = now;                /* (empty: no credit for the idle time) */
}

int apath_tx_space(int rate)
{
    tx_drain(rate);
    return (int)(APATH_STUB_TXBUF - S.tx_fill);
}

int apath_tx_write(const int16_t *s, int n, int rate)
{
    int k = apath_tx_space(rate), i;
    if (n < 0) n = 0;
    if (k > n) k = n;
    if (!S.tx_fill) S.tx_drain_us = rt_us_now();
    for (i = 0; i < k; i++) {
        if (S.tx_head - S.tx_tail >= APATH_STUB_RING) { S.tx_tail++; S.tx_drop++; }     /* (the test did not drain: the oldest lost) */
        S.tx[S.tx_head++ & MASK] = s[i];
    }
    S.tx_fill += (uint32_t)k; S.tx_rate = (uint32_t)rate; S.tx_calls++;
    return k;
}

int apath_mic_read(int16_t *s, int max, int rate)
{
    int n = 0;
    S.mic_rate = (uint32_t)rate; S.mic_calls++;
    while (n < max && S.mic_tail != S.mic_head) s[n++] = S.mic[S.mic_tail++ & MASK];
    return n;
}

int apath_rx_play(const int16_t *s, int n, int rate)
{
    for (int i = 0; i < n; i++) {
        if (S.rx_head - S.rx_tail >= APATH_STUB_RING) { S.rx_tail++; S.rx_drop++; }
        S.rx[S.rx_head++ & MASK] = s[i];
    }
    S.rx_rate = (uint32_t)rate; S.rx_calls++;
    return n;
}

void apath_rx_mute(int on) { S.mute = on != 0; S.mutes++; }
