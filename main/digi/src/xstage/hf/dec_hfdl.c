/* SPDX-License-Identifier: GPL-3.0-or-later
 * dec_hfdl.c - HFDL (ARINC 635) building blocks: NOT a decoder yet (no digi_xmode_hfdl).
 *
 * Done: the rate 1/2, K = 7 convolutional code of HFDL (the MIL-STD-188-110 / ARINC 635 code, generators 133 and 171 octal)
 * - encoder (tests) and a soft-decision Viterbi decoder (64 states, 8-bit path metrics renormalised, traceback over the whole
 * block; no division, no allocation: the caller's work area).  Missing (needs the dumphfdl / ARINC 635 reference, which could
 * not be fetched in this session): the prekey / M1 / T / M2 preamble sequences, the data-rate selection, the symbol scrambler,
 * the 1.8 s / 4.3 s interleaver geometry, the PSK demodulator with the probe-symbol channel estimate, the MPDU / SPDU / LPDU
 * formats with their CRCs, the ACARS-in-HFDL layer and the ground-station frequency table. */
#include <stdint.h>
#include <string.h>
#include "digi_x.h"

#define HV_K     7
#define HV_NS    64
#define HV_G0    0133u
#define HV_G1    0171u

static int parity7(uint32_t v) { v &= 0x7Fu; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return (int)(v & 1u); }

/* n data bits (0/1) -> 2n coded bits (G0 first); the encoder starts in state 0 (flush with 6 zero bits to end in state 0) */
void hfdl_conv_encode(const uint8_t *in, uint32_t n, uint8_t *out)
{
    uint32_t sr = 0;
    for (uint32_t i = 0; i < n; i++) {
        sr = ((sr << 1) | (in[i] & 1u)) & 0x7Fu;
        out[2 * i] = (uint8_t)parity7(sr & HV_G0); out[2 * i + 1] = (uint8_t)parity7(sr & HV_G1);
    }
}

/* work bytes of hfdl_viterbi for n data bits */
uint32_t hfdl_viterbi_work(uint32_t n) { return n * HV_NS + 2u * HV_NS * 4u; }

/* soft input: 2n values, > 0 = bit 0 more likely (any scale, clipped to +-127 inside); out: n bits; end_zero: the block was
 * flushed (traceback from state 0).  Returns the best path metric (smaller = better) or -1 (work too small). */
int32_t hfdl_viterbi(const int16_t *soft, uint32_t n, int end_zero, uint8_t *out, void *work, uint32_t work_bytes)
{
    uint8_t *dec = (uint8_t *)work;                         /* n x 64 decisions */
    int32_t *m0, *m1, *t;
    uint8_t ex0[HV_NS * 2], ex1[HV_NS * 2];                /* expected coded bits of each state transition (state, input) */
    if (work_bytes < hfdl_viterbi_work(n)) return -1;
    m0 = (int32_t *)(void *)(dec + ((n * HV_NS + 3u) & ~3u)); m1 = m0 + HV_NS;
    for (uint32_t st = 0; st < HV_NS; st++)
        for (uint32_t b = 0; b < 2; b++) {
            uint32_t sr = (st << 1) | b;                    /* 7-bit register: the 6 state bits then the new bit */
            ex0[2 * st + b] = (uint8_t)parity7(sr & HV_G0); ex1[2 * st + b] = (uint8_t)parity7(sr & HV_G1);
        }
    for (int s = 0; s < HV_NS; s++) m0[s] = s ? 1 << 20 : 0;
    for (uint32_t i = 0; i < n; i++) {
        int32_t a = soft[2 * i], b = soft[2 * i + 1], mn = 0x7FFFFFFF;
        a = a > 127 ? 127 : a < -127 ? -127 : a;
        b = b > 127 ? 127 : b < -127 ? -127 : b;
        for (uint32_t ns = 0; ns < HV_NS; ns++) {          /* new state ns = ((old << 1) | bit) & 63: predecessors ns >> 1 and | 32 */
            uint32_t bit = ns & 1u, p0 = ns >> 1, p1 = p0 | 32u;
            int32_t c0 = m0[p0] + (ex0[2 * p0 + bit] ? a : -a) + (ex1[2 * p0 + bit] ? b : -b);
            int32_t c1 = m0[p1] + (ex0[2 * p1 + bit] ? a : -a) + (ex1[2 * p1 + bit] ? b : -b);
            if (c1 < c0) { m1[ns] = c1; dec[i * HV_NS + ns] = 1; } else { m1[ns] = c0; dec[i * HV_NS + ns] = 0; }
            if (m1[ns] < mn) mn = m1[ns];
        }
        for (int s = 0; s < HV_NS; s++) m1[s] -= mn;        /* renormalise */
        t = m0; m0 = m1; m1 = t;
    }
    {
        uint32_t st = 0; int32_t best = m0[0];
        if (!end_zero) for (uint32_t s = 1; s < HV_NS; s++) if (m0[s] < best) { best = m0[s]; st = s; }
        for (uint32_t i = n; i-- > 0; ) {
            out[i] = (uint8_t)(st & 1u);
            st = (st >> 1) | (dec[i * HV_NS + st] ? 32u : 0u);
        }
        return best;
    }
}
