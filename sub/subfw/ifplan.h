/* open705 - first-LO plans from 25 MHz up (shared by the sub firmware, sub/subfw/op.c, and the main CPU's firmware, which has
 * to know when the LO changes and where the IF lies: main/firmware/rtcore/rx.c, rfpath.c, tx.c). Reference model and the
 * reasoning: sub/emu/ifplan.py. Header only, no state.
 *
 * Superhet from 25 MHz: RF - mixer IC352 with the first LO (LMX2571 IC201) - IF window 38.35..39.35 MHz (SM p.76: HPF
 * fc = 38.35 MHz, BPF "38.85MHz", LPF fc = 39.35 MHz, the same filters in the transmit direction) - ADC / DAC at 64.512 MS/s,
 * second Nyquist zone. IF = LO - f; the FPGA tuning word (receive DDC and transmit DUC) = FS - IF = f + FS - LO.
 *
 * IFP_STOCK: LO = floor(f / 1 MHz) x 1 MHz + 39.35 MHz (ICOM's application): the IF lies anywhere in the window, on its edge
 *            for a whole MHz (39.35 MHz) and just below it (38.35 MHz).
 * IFP_CENTRED (sub firmware 2.12, FD 15 with plan byte 1): LO = round(f / 100 kHz) x 100 kHz + 38.85 MHz, moved by
 *            +50 / -50 kHz when the LMX2571 would have an integer-boundary spur closer than 50 kHz or a 1/2, 1/4, 1/8
 *            fractional spur closer than 30 kHz to the carrier: IF = 38.85 MHz +- 50 kHz (+- 100 kHz with the move).
 *            The LO is a multiple of 50 kHz, the VCO step of the default register set is 2 kHz (N step 129.024 MHz, DEN
 *            64512): exact, so the word is exact and so is the transmit frequency. Output divider: ICOM's LO ranges with
 *            three limits lowered so that the VCO stays inside 4300..5376 MHz (LMX2571 SNAS654A, fVCO). */
#ifndef OPEN705_IFPLAN_H
#define OPEN705_IFPLAN_H
#include <stdint.h>

#define IFP_STOCK      0u
#define IFP_CENTRED    1u
#define IFP_FS         64512000u        /* ADC / DAC sample rate (TCXO X411) */
#define IFP_F_DIRECT   25000000u        /* below: direct sampling, no LO */
#define IFP_IF_CENTRE  38850000u
#define IFP_IF_LOW     38350000u        /* the window's lower edge (HPF fc) */
#define IFP_STOCK_IF   39350000u
#define IFP_GRID       100000u
#define IFP_N_STEP     129024000u       /* fPD x prescaler of the default set (stock PLL_FPD) */
#define IFP_IBS_MIN    50000u           /* Hz at the LO */
#define IFP_FRAC_MIN   30000u

/* the centred plan's output divider for an LO: upper LO limit, CHDIV2, its code, CHDIV1, its code (ICOM's ranges, stock
 * table 0x080029F8, with 67.35 -> 67.25, 135.35 -> 134.45 and 439.35 -> 300 MHz) */
struct ifp_div { uint32_t lim; uint8_t d2, c2, d1, c1; };
static inline const struct ifp_div *ifp_divider(uint32_t lo)
{
    static const struct ifp_div divs[10] = {
        {  67250000u, 16, 4, 5, 1 }, {  77350000u, 16, 4, 4, 0 }, {  90350000u, 8, 3, 7, 3 }, { 108300000u, 8, 3, 6, 2 },
        { 134450000u,  8, 3, 5, 1 }, { 154350000u,  8, 3, 4, 0 }, { 179350000u, 4, 2, 7, 3 }, { 215350000u, 4, 2, 6, 2 },
        { 300000000u,  4, 2, 5, 1 }, { 0xFFFFFFFFu, 2, 1, 5, 1 } };
    const struct ifp_div *e = divs;
    while (lo >= e->lim) e++;
    return e;
}

/* 1 = no spur of the default register set too close to the carrier for this LO */
static inline int ifp_spur_ok(uint32_t lo)
{
    const struct ifp_div *e = ifp_divider(lo);
    uint32_t d = (uint32_t)e->d1 * e->d2, r = (uint32_t)((uint64_t)lo * d % IFP_N_STEP);
    for (uint32_t q = 1; q <= 8u; q <<= 1) {
        uint32_t st = IFP_N_STEP / q, x = r % st;
        if (st - x < x) x = st - x;
        if (x < (q == 1u ? IFP_IBS_MIN : IFP_FRAC_MIN) * d) return 0;
    }
    return 1;
}

/* the first LO for f (0 below 25 MHz) */
static inline uint32_t ifp_lo(uint32_t hz, unsigned plan)
{
    uint32_t base;
    if (hz < IFP_F_DIRECT) return 0;
    if (plan != IFP_CENTRED) return hz - hz % 1000000u + IFP_STOCK_IF;
    base = (hz + IFP_GRID / 2u) / IFP_GRID * IFP_GRID + IFP_IF_CENTRE;
    if (ifp_spur_ok(base)) return base;
    if (ifp_spur_ok(base + 50000u)) return base + 50000u;
    if (ifp_spur_ok(base - 50000u)) return base - 50000u;
    return base;
}

/* the FPGA tuning word for f */
static inline uint32_t ifp_word(uint32_t hz, unsigned plan) { return hz < IFP_F_DIRECT ? hz : hz + IFP_FS - ifp_lo(hz, plan); }

/* the IF of f in Hz (0 below 25 MHz) */
static inline uint32_t ifp_if(uint32_t hz, unsigned plan) { return hz < IFP_F_DIRECT ? 0u : ifp_lo(hz, plan) - hz; }

#endif
