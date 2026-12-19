/* SPDX-License-Identifier: GPL-3.0-or-later
 * jttydec.c - the JTTY receiver (jttydec.h): down-converter, sync search, peak-up, payload correlations, subtraction, frame and
 * message assembly.  Port of WSJT-X v3.2.0-rc1 lib/jtty/jtty_mdecode.f90 (jtty_mdecode, jtty_mdecode_step, the message
 * bookkeeping), jtty_peakup.f90, subtract_jtty.f90, gen_jttywave.f90, gen_syncwave.f90, jtty_payload_correlators.f90 and
 * lib/gfsk_pulse.f90; (C) Joe Taylor K1JT and the WSJT-X development group, GPL-3.0-or-later.  Rates: WSJT-X works on a 6 kS/s
 * analytic chunk; here the audio is mixed down to the search band centre and decimated to 1 kS/s complex as it arrives (a
 * 192-tap Blackman FIR), every other step is the same at 32 samples a symbol.  Freestanding, no allocation. */
#include <stdint.h>
#include <string.h>
#include "digi.h"
#include "digi_math.h"
#include "jttydec.h"

const uint8_t jtty_sync13[JTTY_NSYNC] = { 0, 2, 2, 3, 0, 0, 3, 2, 1, 3, 1, 2, 0 };
uint32_t jtty_stats[8];                                   /* (diagnostics) TBCC decodes tried, accepted at rung 1 .. 4; [5] windows searched, [6] s0 builds, [7] shadowed */

#define FSD        1000.0f
#define NSS        JTTY_NSS
#define NSYNCS     (JTTY_NSYNC * NSS)                    /* 416 samples of sync */
#define NFFT       1024
#define DF         (FSD / NFFT)                           /* 0.977 Hz */
#define TSTEP      4                                      /* sync search time grid: 4 ms (WSJT-X 2 ms: 12 samples at 6 kS/s; half the FFTs) */
#define NT         (JTTY_STEPD / TSTEP + 1)               /* 119 time steps (0 .. a quarter frame) */
#define NB_MAX     640                                    /* search bins (0.977 Hz) incl. the two-bin halo: 1200 .. 1800 Hz + channel 0 */
#define NFIR       192
#define FIR_DELAY_S ((NFIR - 1) * 0.5f / 8000.0f)                 /* the down-converter's group delay */
#define MAXCAND    100
#define NFZ        10                                     /* nint(10 Hz / df) */
#define NTZ        4                                      /* 16 ms in time steps */
#define MAX_SUB    16
#define MAX_RECENT 120
#define MAX_GAP    3
#define MAX_RETRO  3
#define FRAME_S    ((float)JTTY_FRAMED / FSD)             /* 1.888 s */
#define TWOPI      6.283185307179586f
#define BAUD       (FSD / NSS)

typedef struct { float f1, xdt, tsync, snr; char dec[JTTY_MSG_MAX + 1]; uint8_t sep, last; } cand_t;
typedef struct { uint32_t id; float f1, tsync, t0, snr; int k, nfr; char dec[JTTY_MSG_MAX + 1]; uint8_t sep; } msg_t;
typedef struct { float f1, tsync; } fp_t;

struct jtty_rx {
    jtty_cfg_t cfg;
    float    fc;                                          /* audio frequency of the 1 kS/s baseband's 0 Hz */
    int      jlo, jhi;                                    /* s0 bins (signed, f = fc + j df), incl. the halo */
    int      ch_ja[3], ch_jb[3]; float ch_fc[3], ch_fw[3]; uint8_t ch_ok[3];
    /* down-converter */
    float    fir[NFIR];
    float    hre[NFIR * 2], him[NFIR * 2]; uint32_t hpos;  /* mixed input history (doubled for a linear read) */
    uint32_t mph, mstep; uint32_t ndec;                   /* mixer phase / step (2^32 = a turn), samples to the next output */
    float    ring[JTTY_RINGD][2]; uint32_t wr;            /* decimated history; wr = samples written (not wrapped) */
    /* constant tables */
    float    csync[NSYNCS][2];
    float    ctone[4][NSS][2];
    float    pulse[3 * NSS];
    float    swin[2 * NSS + 1];                           /* the subtraction low pass (cos^2, normalised) */
    float    ftab[NFFT];
    digi_fft_t fft;
    /* one call's work */
    float    c0[JTTY_CHUNKD][2], c1[JTTY_CHUNKD][2];
    float    fz[NFFT][2];
    uint16_t s0[NT][NB_MAX];                              /* the sync surface as 512 log2(power) + 32768 (0 = cleared): the order of the floats */
    uint8_t  mask[NT][(NB_MAX + 7) / 8];
    uint16_t rmax[NT]; int16_t rarg[NT];                  /* the search's maximum of each time row (and its bin; -1 = none) */
    float    cref[JTTY_FRAMED][2], camp[JTTY_FRAMED][2];
    float    dphi[(JTTY_NSYM + 2) * NSS];
    float    zc[JTTY_NDATA][4][2], zh[JTTY_NDATA][4][2];
    cand_t   cand[MAXCAND];
    /* state across calls */
    msg_t    act[JTTY_ACTIVE_MAX]; int nact;
    fp_t     recent[MAX_RECENT]; int nrecent;
    uint32_t next_id;
    int      first;                                       /* no call yet */
    /* subtractions of the forward call (retro sweeps) */
    int      nsub; float sub_f1[MAX_SUB], sub_ts[MAX_SUB]; uint64_t sub_w[MAX_SUB];
    int      ndecodes;
    int      (*abort_fn)(void);
    int      stop;                                        /* abort_fn asked to stop: the step ends at once */
    uint64_t tbcc_ws[1];                                  /* (the TBCC workspace follows the struct: jtty_rx_bytes) */
};

uint32_t jtty_rx_bytes(void) { return (uint32_t)((sizeof(jtty_rx_t) + 7u) & ~7u) + jtty_tbcc_ws_bytes(); }
static jtty_tbcc_ws_t *tbws(jtty_rx_t *rx) { return (jtty_tbcc_ws_t *)((uint8_t *)rx + ((sizeof(jtty_rx_t) + 7u) & ~7u)); }

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int same_str(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static float db10(float x) { return x > 1.259e-10f ? 10.0f * dm_log10f(x) : -99.0f; }
static int nint(float x) { return dm_iround(x); }

/* ------------------------------------------------------------------------------------------------ init */
static float gfsk_pulse(float b, float t)
{
    const float c = 3.14159265f * dm_sqrtf(2.0f / 0.69314718f);
    return 0.5f * (dm_erff(c * b * (t + 0.5f)) - dm_erff(c * b * (t - 0.5f)));
}

int jtty_rx_init(jtty_rx_t *rx, const jtty_cfg_t *cfg)
{
    float f0, ftol, flo, fhi;
    memset(rx, 0, sizeof *rx);
    memset(tbws(rx), 0, jtty_tbcc_ws_bytes());
    if (cfg) rx->cfg = *cfg;
    f0 = rx->cfg.f0 > 0.0f ? rx->cfg.f0 : 1500.0f;
    ftol = rx->cfg.ftol > 0.0f ? rx->cfg.ftol : 20.0f;
    if (rx->cfg.smin <= 0.0f) rx->cfg.smin = 4.6f;
    if (f0 < 300.0f || f0 > 3500.0f) return DIGI_ERR_ARG;
    if (ftol > 100.0f) ftol = 100.0f;
    rx->cfg.f0 = f0; rx->cfg.ftol = ftol;
    /* channels (WSJT-X channel_window): 0 = f0 +- ftol, 1 = 1350 +- 150, 2 = 1650 +- 150 */
    rx->ch_fc[0] = f0; rx->ch_fw[0] = ftol; rx->ch_fc[1] = 1350.0f; rx->ch_fw[1] = 150.0f; rx->ch_fc[2] = 1650.0f; rx->ch_fw[2] = 150.0f;
    flo = f0 - ftol < 1200.0f ? f0 - ftol : 1200.0f; fhi = f0 + ftol > 1800.0f ? f0 + ftol : 1800.0f;
    if (fhi - flo > 640.0f) {                                    /* channel 0 far from 1200 .. 1800: channels 1 / 2 give way */
        rx->ch_ok[1] = rx->ch_ok[2] = 0; flo = f0 - ftol; fhi = f0 + ftol;
    } else rx->ch_ok[1] = rx->ch_ok[2] = 1;
    rx->ch_ok[0] = 1;
    rx->fc = 0.5f * (flo + fhi + 3.0f * BAUD);
    rx->jlo = 1 << 30; rx->jhi = -(1 << 30);
    for (int c = 0; c < 3; c++) {
        if (!rx->ch_ok[c]) continue;
        rx->ch_ja[c] = (int)((rx->ch_fc[c] - rx->ch_fw[c] - rx->fc) / DF);   /* (int(): toward zero, as WSJT-X) */
        rx->ch_jb[c] = (int)((rx->ch_fc[c] + rx->ch_fw[c] - rx->fc) / DF);
        if (rx->ch_ja[c] - 2 < rx->jlo) rx->jlo = rx->ch_ja[c] - 2;
        if (rx->ch_jb[c] + 2 > rx->jhi) rx->jhi = rx->ch_jb[c] + 2;
    }
    if (rx->jhi - rx->jlo + 1 > NB_MAX) return DIGI_ERR_ARG;
    /* the down-converter: Blackman-windowed sinc, cut-off 500 Hz at 8 kS/s, unity gain at DC */
    {
        float s = 0.0f;
        for (int i = 0; i < NFIR; i++) {
            float x = (float)i - 0.5f * (NFIR - 1), w = 0.42f - 0.5f * dm_cosf(TWOPI * i / (NFIR - 1)) + 0.08f * dm_cosf(2.0f * TWOPI * i / (NFIR - 1));
            float a = TWOPI * 500.0f / 8000.0f * x;
            rx->fir[i] = w * (x == 0.0f ? 1.0f : dm_sinf(a) / a);
            s += rx->fir[i];
        }
        for (int i = 0; i < NFIR; i++) rx->fir[i] /= s;
    }
    rx->mstep = (uint32_t)(int64_t)(-(double)rx->fc / 8000.0 * 4294967296.0);
    rx->ndec = JTTY_DEC;
    /* sync waveform (gen_syncwave): continuous phase, tone spacing = baud */
    {
        double ph = 0.0; int k = 0;
        for (int i = 0; i < JTTY_NSYNC; i++) {
            double dph = 6.283185307179586 * BAUD * jtty_sync13[i] / FSD;
            for (int j = 0; j < NSS; j++, k++) { double s, c; dm_sincos(ph, &s, &c); rx->csync[k][0] = (float)c; rx->csync[k][1] = (float)s; ph += dph; }
        }
    }
    for (int t = 0; t < 4; t++)
        for (int j = 0; j < NSS; j++) { double s, c; dm_sincos(6.283185307179586 * t * j / NSS, &s, &c); rx->ctone[t][j][0] = (float)c; rx->ctone[t][j][1] = (float)s; }
    for (int i = 1; i <= 3 * NSS; i++) rx->pulse[i - 1] = gfsk_pulse(2.0f, ((float)i - 1.5f * NSS) / NSS);
    {
        float s = 0.0f;
        for (int j = -NSS; j <= NSS; j++) { float c = dm_cosf(3.14159265f * j / (2 * NSS)); rx->swin[j + NSS] = c * c; s += c * c; }
        for (int j = 0; j <= 2 * NSS; j++) rx->swin[j] /= s;
    }
    if (digi_fft_init(&rx->fft, NFFT, rx->ftab)) return DIGI_ERR_ARG;
    rx->next_id = 1; rx->first = 1;
    return 0;
}

uint32_t jtty_rx_pos(const jtty_rx_t *rx) { return rx->wr; }

void jtty_rx_feed(jtty_rx_t *rx, const int16_t *x, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        float s, c, v = (float)x[i] * (1.0f / 32768.0f);
        dm_fast_sincos_u32(rx->mph, &s, &c);
        rx->mph += rx->mstep;
        rx->hre[rx->hpos] = rx->hre[rx->hpos + NFIR] = v * c;
        rx->him[rx->hpos] = rx->him[rx->hpos + NFIR] = v * s;
        rx->hpos = rx->hpos + 1u == NFIR ? 0u : rx->hpos + 1u;
        if (--rx->ndec == 0) {
            const float *hr = rx->hre + rx->hpos, *hi = rx->him + rx->hpos;   /* oldest first */
            float re = 0.0f, im = 0.0f;
            for (int k = 0; k < NFIR; k++) { re += rx->fir[k] * hr[k]; im += rx->fir[k] * hi[k]; }
            rx->ring[rx->wr % JTTY_RINGD][0] = 2.0f * re; rx->ring[rx->wr % JTTY_RINGD][1] = 2.0f * im;
            rx->wr++;
            rx->ndec = JTTY_DEC;
        }
    }
}

/* ------------------------------------------------------------------------------------------------ signal helpers */
/* c1 = c0 shifted by fhz (twkfreq: the first sample already turned by one step) */
/* samples a .. a + n - 1 only (the phase as for the whole chunk); the phasor turns by one step a sample, exact again every 32 */
static void twk_range(const float (*in)[2], float (*out)[2], int a, int n, float fhz)
{
    const uint32_t st = (uint32_t)(int64_t)((double)fhz / FSD * 4294967296.0);
    float ws, wc, s = 0.0f, c = 1.0f;
    if (a < 0) { n += a; a = 0; }
    if (a + n > JTTY_CHUNKD) n = JTTY_CHUNKD - a;
    dm_sincos_u32(st, &ws, &wc);
    for (int i = a; i < a + n; i++) {
        float t;
        if (((i - a) & 31) == 0) dm_sincos_u32(st * (uint32_t)(i + 1), &s, &c);
        else { t = c * wc - s * ws; s = s * wc + c * ws; c = t; }
        out[i][0] = in[i][0] * c - in[i][1] * s; out[i][1] = in[i][0] * s + in[i][1] * c;
    }
}
static void twk(const float (*in)[2], float (*out)[2], int n, float fhz) { twk_range(in, out, 0, n, fhz); }
/* gen_jttywave: complex GFSK of the 59 tones at nss = 32, tone 0 at fhz */
static void gen_wave(jtty_rx_t *rx, const uint8_t *tones, float fhz, float (*cw)[2])
{
    const int nsym = JTTY_NSYM, nw = nsym * NSS;
    const float pk = TWOPI / NSS;
    double ph = 0.0;
    for (int i = 0; i < (JTTY_NSYM + 2) * NSS; i++) rx->dphi[i] = 0.0f;
    for (int j = 0; j < nsym; j++) for (int i = 0; i < 3 * NSS; i++) rx->dphi[j * NSS + i] += pk * rx->pulse[i] * tones[j];
    for (int i = 0; i < 2 * NSS; i++) rx->dphi[i] += pk * tones[0] * rx->pulse[NSS + i];
    for (int i = 0; i < 2 * NSS; i++) rx->dphi[nsym * NSS + i] += pk * tones[nsym - 1] * rx->pulse[i];
    for (int i = 0; i < (nsym + 2) * NSS; i++) rx->dphi[i] += TWOPI * fhz / FSD;
    for (int k = 0; k < nw; k++) {
        double s, c;
        dm_sincos(ph, &s, &c);
        cw[k][0] = (float)c; cw[k][1] = (float)s;
        ph += rx->dphi[NSS + k];
        if (ph > 6.283185307179586) ph -= 6.283185307179586; else if (ph < 0.0) ph += 6.283185307179586;
    }
    {
        const int nr = 4;                                            /* nint(nss / 8) */
        for (int i = 0; i < nr; i++) {
            float up = (1.0f - dm_cosf(TWOPI * i / (2.0f * nr))) * 0.5f, dn = (1.0f + dm_cosf(TWOPI * i / (2.0f * nr))) * 0.5f;
            cw[i][0] *= up; cw[i][1] *= up;
            cw[nsym * NSS - nr + i][0] *= dn; cw[nsym * NSS - nr + i][1] *= dn;
        }
    }
}
/* subtract_jtty: the frame (sync + data tones) at fhz / xdt out of c0, its complex gain smoothed over two symbols */
static void subtract(jtty_rx_t *rx, const uint8_t *tones59, float fhz, float xdt)
{
    const int nf = JTTY_FRAMED, nh = NSS;
    int ns = nint(xdt * FSD);
    gen_wave(rx, tones59, fhz, rx->cref);
    for (int i = 0; i < nf; i++) {
        int j = ns + i;
        if (j >= 0 && j < JTTY_CHUNKD) {
            float ar = rx->c0[j][0], ai = rx->c0[j][1], br = rx->cref[i][0], bi = rx->cref[i][1];
            rx->camp[i][0] = ar * br + ai * bi; rx->camp[i][1] = ai * br - ar * bi;
        } else rx->camp[i][0] = rx->camp[i][1] = 0.0f;
    }
    for (int i = 0; i < nf; i++) {
        int j = ns + i;
        float gr = 0.0f, gi = 0.0f;
        if ((i & 511) == 511 && rx->abort_fn) (void)rx->abort_fn();          /* (a yield point; the subtraction is finished anyway) */
        if (j < 0 || j >= JTTY_CHUNKD) continue;
        for (int k = -nh; k <= nh; k++) {
            int m = i - k;
            if (m < 0 || m >= nf) continue;                          /* (WSJT-X: circular over the padded FFT; camp is 0 there) */
            gr += rx->swin[k + nh] * rx->camp[m][0]; gi += rx->swin[k + nh] * rx->camp[m][1];
        }
        rx->c0[j][0] -= gr * rx->cref[i][0] - gi * rx->cref[i][1];
        rx->c0[j][1] -= gr * rx->cref[i][1] + gi * rx->cref[i][0];
    }
}
static void frame_tones(uint64_t w34, uint8_t t59[JTTY_NSYM])
{
    memcpy(t59, jtty_sync13, JTTY_NSYNC);
    jtty_tbcc_encode(w34, t59 + JTTY_NSYNC);
}

/* ------------------------------------------------------------------------------------------------ sync surface */
#define MASK_GET(rx, t, b) (((rx)->mask[t][(b) >> 3] >> ((b) & 7)) & 1u)
#define MASK_CLR(rx, t, b) ((rx)->mask[t][(b) >> 3] &= (uint8_t)~(1u << ((b) & 7)))
#define MASK_SET(rx, t, b) ((rx)->mask[t][(b) >> 3] |= (uint8_t)(1u << ((b) & 7)))
/* a non-negative float as 16 bits in the same order: the top of its IEEE pattern (exponent + 7 mantissa bits, 0.03 dB steps) */
static inline uint16_t s0q(float v)
{
    union { float f; uint32_t u; } x;
    x.f = v;
    return (uint16_t)(x.u >> 15);
}
static int build_s0(jtty_rx_t *rx)
{
    const int nb = rx->jhi - rx->jlo + 1;
    jtty_stats[6]++;
    for (int st = 0; st < NT; st++) {
        int i0 = st * TSTEP;
        float p[NB_MAX + 4];
        if ((st & 3) == 3 && rx->abort_fn && rx->abort_fn()) return -1;
        for (int n = 0; n < NSYNCS; n++) {
            float ar = rx->csync[n][0], ai = -rx->csync[n][1], br = rx->c0[i0 + n][0], bi = rx->c0[i0 + n][1];
            rx->fz[n][0] = ar * br - ai * bi; rx->fz[n][1] = ar * bi + ai * br;
        }
        for (int n = NSYNCS; n < NFFT; n++) { rx->fz[n][0] = 0.0f; rx->fz[n][1] = 0.0f; }
        digi_fft(&rx->fft, &rx->fz[0][0]);
        for (int b = 0; b < nb; b++) {
            int k = (rx->jlo + b) & (NFFT - 1);
            p[b] = rx->fz[k][0] * rx->fz[k][0] + rx->fz[k][1] * rx->fz[k][1];
        }
        rx->s0[st][0] = rx->s0[st][1] = rx->s0[st][nb - 2] = rx->s0[st][nb - 1] = 0;
        for (int b = 2; b < nb - 2; b++) rx->s0[st][b] = s0q(p[b - 2] + 2.0f * p[b - 1] + 3.0f * p[b] + 2.0f * p[b + 1] + p[b + 2]);
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------------ peak-up (channel 0) */
static void peakup(jtty_rx_t *rx, float xdt0, float f0, float *xdt, float *f1)
{
    int ia = nint((xdt0 - 0.004f) * FSD), ib = nint((xdt0 + 0.004f) * FSD);
    float pmax = 0.0f, fpk = f0, xpk = xdt0, zb[JTTY_NSYNC][2];
    if (ia < 0) ia = 0;
    if (ib > JTTY_CHUNKD - NSYNCS) ib = JTTY_CHUNKD - NSYNCS;
    for (int idf = -5; idf <= 5; idf++) {
        float fo = f0 + 0.5f * idf;
        if (ia > ib) break;
        twk_range((const float (*)[2])rx->c0, rx->c1, ia, ib - ia + NSYNCS, -fo);
        for (int i0 = ia; i0 <= ib; i0++) {
            float p = 0.0f, zc[JTTY_NSYNC][2];
            for (int i = 0; i < JTTY_NSYNC; i++) {
                float re = 0.0f, im = 0.0f;
                for (int r = 0; r < NSS; r++) {
                    int n = i * NSS + r;
                    float ar = rx->csync[n][0], ai = -rx->csync[n][1], br = rx->c1[i0 + n][0], bi = rx->c1[i0 + n][1];
                    re += ar * br - ai * bi; im += ar * bi + ai * br;
                }
                zc[i][0] = re; zc[i][1] = im; p += re * re + im * im;
            }
            if (p > pmax) { pmax = p; fpk = fo; xpk = (float)i0 / FSD; memcpy(zb, zc, sizeof zb); }
        }
    }
    if (pmax > 0.0f) {
        const float tsym = NSS / FSD;
        float uw[JTTY_NSYNC], ym = 0.0f, sxy = 0.0f, sxx = 0.0f, slope, icpt, rr = 0.0f, dfhz;
        uw[0] = dm_atan2f(zb[0][1], zb[0][0]);
        for (int i = 1; i < JTTY_NSYNC; i++) {
            float d = dm_atan2f(zb[i][1], zb[i][0]) - dm_atan2f(zb[i - 1][1], zb[i - 1][0]);
            while (d > 3.14159265f) d -= TWOPI;
            while (d < -3.14159265f) d += TWOPI;
            uw[i] = uw[i - 1] + d;
        }
        for (int i = 0; i < JTTY_NSYNC; i++) ym += uw[i];
        ym /= 13.0f;
        for (int i = 0; i < JTTY_NSYNC; i++) { sxy += ((float)i - 6.0f) * (uw[i] - ym); sxx += ((float)i - 6.0f) * ((float)i - 6.0f); }
        slope = sxy / sxx; icpt = ym - slope * 6.0f;
        for (int i = 0; i < JTTY_NSYNC; i++) { float r = uw[i] - (slope * i + icpt); rr += r * r; }
        rr = dm_sqrtf(rr / 13.0f);
        dfhz = slope / (TWOPI * tsym);
        if (rr < 1.0f && dm_fabsf(dfhz) <= 0.5f) fpk += dfhz;
    }
    *f1 = fpk; *xdt = xpk;
}

/* ------------------------------------------------------------------------------------------------ payload correlations */
static void correlate(jtty_rx_t *rx, int start)
{
    memset(rx->zc, 0, sizeof rx->zc); memset(rx->zh, 0, sizeof rx->zh);
    if (start < 0) return;
    for (int s = 0; s < JTTY_NDATA; s++) {
        int first = start + s * NSS;
        if (first + NSS > JTTY_CHUNKD) break;
        for (int t = 0; t < 4; t++) {
            float fr = 0.0f, fi = 0.0f, e = 0.0f;
            for (int h = 0; h < 2; h++) {
                float hr = 0.0f, hi = 0.0f;
                for (int o = h * NSS / 2; o < (h + 1) * NSS / 2; o++) {
                    float rr = rx->ctone[t][o][0], ri = rx->ctone[t][o][1], sr = rx->c1[first + o][0], si = rx->c1[first + o][1];
                    hr += rr * sr + ri * si; hi += rr * si - ri * sr;
                }
                fr += hr; fi += hi; e += hr * hr + hi * hi;
            }
            rx->zc[s][t][0] = fr; rx->zc[s][t][1] = fi;
            rx->zh[s][t][0] = dm_sqrtf(e); rx->zh[s][t][1] = 0.0f;
        }
    }
}

/* ------------------------------------------------------------------------------------------------ messages */
static void emit(jtty_rx_t *rx, const msg_t *m, int complete)
{
    char o[JTTY_MSG_MAX + 1];
    int n = 0, k;
    const char *s = m->dec;
    if (!rx->cfg.on_line) return;
    for (int i = 0; s[i] && n < JTTY_MSG_MAX; i++) {                  /* display_message_text */
        if (s[i] == '~' && s[i + 1] == '~' && s[i + 2] == '~' && s[i + 3] == '~' && s[i + 4] == '~') {
            const char *g = " ... ";
            for (int j = 0; j < 5 && n < JTTY_MSG_MAX; j++) o[n++] = g[j];
            i += 4; continue;
        }
        o[n++] = s[i] == '~' ? ' ' : s[i];
    }
    o[n] = 0;
    k = 0; while (o[k] == ' ') k++;
    if (k) for (int i = 0; i <= n - k; i++) o[i] = o[i + k];
    n = slen(o);
    while (n > 0 && o[n - 1] == ' ') o[--n] = 0;
    if (n) rx->cfg.on_line(rx->cfg.user, o, m->f1, m->snr, m->t0 - FIR_DELAY_S, m->nfr, complete);
}
static void remove_act(jtty_rx_t *rx, int i) { if (i < rx->nact - 1) rx->act[i] = rx->act[rx->nact - 1]; rx->nact--; }
/* (open705, not in WSJT-X) a candidate inside the span of a frame already decoded on the same frequency (started 0.05 .. 1.79 s
 * earlier or later) is that frame's sync sidelobe or its data seen through the sync pattern: it is not decoded (WSJT-X runs the
 * whole TBCC ladder on it and fails; on the A9 that is ~0.25 s of CPU each).  A next frame of the same transmission starts a
 * whole frame later and is not affected. */
static int shadowed(const jtty_rx_t *rx, float f1, float ts)
{
    for (int i = 0; i < rx->nrecent; i++) {
        float dt = ts - rx->recent[i].tsync;
        if (dt < 0.0f) dt = -dt;
        if (dm_fabsf(f1 - rx->recent[i].f1) < 12.0f && dt > 0.05f && dt < FRAME_S - 0.1f) return 1;
    }
    return 0;
}
static int recent_has(const jtty_rx_t *rx, const cand_t *c)
{
    for (int i = 0; i < rx->nrecent; i++)
        if (dm_fabsf(c->f1 - rx->recent[i].f1) < 12.0f && dm_fabsf(c->tsync - rx->recent[i].tsync) < 0.05f) return 1;
    return 0;
}
static void remember(jtty_rx_t *rx, const cand_t *c)
{
    if (rx->nrecent >= MAX_RECENT) { for (int i = 0; i < MAX_RECENT - 1; i++) rx->recent[i] = rx->recent[i + 1]; rx->nrecent--; }
    rx->recent[rx->nrecent].f1 = c->f1; rx->recent[rx->nrecent].tsync = c->tsync; rx->nrecent++;
}
/* the sync + data SNR (signal + noise over noise in one tone bin, dB) as SNR in 2500 Hz (the tone bin is 31.25 Hz: -19.03 dB) */
static float snr2500(float r_db)
{
    float r = dm_expf(r_db * 0.230258509f) - 1.0f;
    return r > 1e-3f ? db10(r) - 19.03f : -49.0f;
}
static void scpy(char *d, const char *s, uint32_t cap) { uint32_t i = 0; while (s[i] && i + 1u < cap) { d[i] = s[i]; i++; } d[i] = 0; }
static int len_trim(const char *s) { int n = slen(s); while (n > 0 && s[n - 1] == ' ') n--; return n; }
static void cat(char *d, const char *s, int n)                       /* d = trim(d) // s(1:n), bounded */
{
    int k = len_trim(d);
    for (int i = 0; i < n && s[i] && k < JTTY_MSG_MAX; i++) d[k++] = s[i];
    d[k] = 0;
}
static void start_msg(jtty_rx_t *rx, const cand_t *c)
{
    msg_t m;
    if (!c->last && rx->nact >= JTTY_ACTIVE_MAX) return;
    remember(rx, c);
    memset(&m, 0, sizeof m);
    m.id = rx->next_id++; m.f1 = c->f1; m.tsync = c->tsync; m.t0 = c->tsync; m.snr = snr2500(c->snr); m.nfr = 1;
    if (c->dec[0] == '5' && c->dec[1] == '9' && c->dec[2] == '9' && c->dec[3] == ' ') { m.dec[0] = '~'; cat(m.dec, c->dec, JTTY_MSG_MAX); }
    else cat(m.dec, c->dec, JTTY_MSG_MAX);
    m.k = len_trim(m.dec); m.sep = c->sep;
    if (c->last) emit(rx, &m, 1);
    else rx->act[rx->nact++] = m;
}
static void append_msg(jtty_rx_t *rx, int i, const cand_t *c, int gap)
{
    msg_t *m = &rx->act[i];
    int k = m->k, n = len_trim(c->dec);
    remember(rx, c);
    if (gap > 1) {
        int ns = n >= 1 && c->dec[0] == '~' ? 1 : 0, kz = k + 5 + (n - ns), nch;
        if (kz > JTTY_MSG_MAX) kz = JTTY_MSG_MAX;
        nch = kz - k - 5 > 0 ? kz - k - 5 : 0;
        cat(m->dec, "~~~~~", 5); cat(m->dec, c->dec + ns, nch);
        m->k = k + 5 + nch;
    } else {
        int kz = k + n > JTTY_MSG_MAX ? JTTY_MSG_MAX : k + n;
        if (m->sep) {                                                 /* trim(decoded) // ' ' // candidate(1:kz-k) */
            int u = len_trim(m->dec);
            if (u < JTTY_MSG_MAX) m->dec[u++] = ' ';
            for (int q = 0; q < kz - k && c->dec[q] && u < JTTY_MSG_MAX; q++) m->dec[u++] = c->dec[q];
            m->dec[u] = 0;
        } else cat(m->dec, c->dec, kz - k);
        m->k = kz;
    }
    m->sep = c->sep; m->f1 = c->f1; m->tsync = c->tsync; m->snr = snr2500(c->snr); m->nfr++;
    if (c->last) { emit(rx, m, 1); remove_act(rx, i); }
}
static void prune(jtty_rx_t *rx, float fwd)
{
    float old = fwd - (float)MAX_RETRO * FRAME_S / 4.0f;
    int keep = 0;
    for (int i = 0; i < rx->nrecent; i++) if (!(rx->recent[i].tsync < old - 0.05f)) rx->recent[keep++] = rx->recent[i];
    rx->nrecent = keep;
    for (int i = 0; i < rx->nact; ) {
        if (old - rx->act[i].tsync > (float)MAX_GAP * FRAME_S + 0.1f) { emit(rx, &rx->act[i], 0); remove_act(rx, i); }
        else i++;
    }
}
void jtty_rx_flush(jtty_rx_t *rx)
{
    while (rx->nact) { emit(rx, &rx->act[0], 0); remove_act(rx, 0); }
}
/* classify_active_candidate */
static void classify(const msg_t *e, const cand_t *c, int *match, int *wdupe, int *gap)
{
    float df1 = c->f1 - e->f1, dts = c->tsync - e->tsync, q = FRAME_S / 4.0f, res;
    int nfp = nint(dts / FRAME_S), nst;
    *match = 0; *wdupe = 0; *gap = 1;
    if (nfp >= 1 && nfp <= MAX_GAP && dm_fabsf(dts - FRAME_S * nfp) < 0.1f) {
        *match = dm_fabsf(df1) < 10.0f + 3.0f * (nfp - 1);
        if (*match) *gap = nfp;
    }
    if (!*match) {
        nst = nint(dts / q); res = dm_fabsf(dts - q * nst);
        if ((nst < 0 ? -nst : nst) <= MAX_RETRO && dm_fabsf(df1) < 10.0f && res < 0.003f && !((nst % 4) == 0 && nst != 0)) { *match = 1; *wdupe = 1; }
    }
}

/* ------------------------------------------------------------------------------------------------ one window (jtty_mdecode) */
typedef struct {
    float t0;                                    /* window start, s */
    int ncand, any_sub, s0_valid, n_ok;
    float f_ok[16], ts_ok[16];
} win_t;

static int decode_merge(jtty_rx_t *rx, win_t *w, int ch, float pt, float pa, int nsync, int *ok)
{
    cand_t *c = &rx->cand[w->ncand - 1];
    uint64_t pay; int rg, t5, eom;
    uint8_t t59[JTTY_NSYM];
    float pn;
    *ok = 0;
    correlate(rx, nint(c->xdt * FSD) + JTTY_NSYNC * NSS);
    c->dec[0] = 0;
    {
        int rc = jtty_tbcc_decode(tbws(rx), (const float (*)[4][2])rx->zc, (const float (*)[4][2])rx->zh, &pay, &rg, rx->abort_fn);
        jtty_stats[0]++; if (rc > 0) jtty_stats[rg]++;
        if (rc < 0) { rx->stop = 1; return 0; }
        if (!rc) return 0;
    }
    {
        char t[48];
        if (!jtty_unpack34(pay, t, sizeof t, &t5, &eom)) return 0;
        if (t5) { for (int i = 0; t[i]; i++) if (t[i] == ' ') t[i] = '~'; scpy(c->dec, t, sizeof c->dec); c->sep = 0; }
        else { scpy(c->dec, t, sizeof c->dec); c->sep = 1; }
        c->last = (uint8_t)eom;
    }
    rx->ndecodes++;
    frame_tones(pay, t59);
    for (int j = 0; j < JTTY_NDATA; j++) {
        float pw = 0.0f;
        for (int t = 0; t < 4; t++) pw += rx->zc[j][t][0] * rx->zc[j][t][0] + rx->zc[j][t][1] * rx->zc[j][t][1];
        pt += rx->zc[j][t59[JTTY_NSYNC + j]][0] * rx->zc[j][t59[JTTY_NSYNC + j]][0] + rx->zc[j][t59[JTTY_NSYNC + j]][1] * rx->zc[j][t59[JTTY_NSYNC + j]][1];
        pa += pw;
    }
    pn = (pa - pt) / 3.0f;
    if (pn > 0.0f) c->snr = db10(pt / pn);
    c->tsync = w->t0 + c->xdt;
    *ok = 1;
    (void)nsync;
    /* duplicates */
    for (int i = 0; i < w->ncand - 1; i++)
        if (same_str(rx->cand[i].dec, c->dec) && dm_fabsf(rx->cand[i].tsync - c->tsync) < 0.032f) return 1;
    if (ch != 0)
        for (int i = 0; i < w->n_ok; i++)
            if (dm_fabsf(c->f1 - w->f_ok[i]) < 3.0f && dm_fabsf(c->tsync - w->ts_ok[i]) < 0.05f) return 1;
    subtract(rx, t59, c->f1 - rx->fc, c->xdt);
    w->any_sub = 1; w->s0_valid = 0;
    if (rx->nsub < MAX_SUB) { rx->sub_f1[rx->nsub] = c->f1; rx->sub_ts[rx->nsub] = c->tsync; rx->sub_w[rx->nsub] = pay; rx->nsub++; }
    /* merge into the messages */
    {
        int match = 0, pure = recent_has(rx, c), iact = -1, have_win = 0, best = -1, best_gap = 1;
        float best_df = 1e30f;
        if (!pure && rx->nact > 0) {
            for (int i = 0; i < rx->nact; i++) {
                int m, wd, g;
                classify(&rx->act[i], c, &m, &wd, &g);
                if (!m) continue;
                if (wd) { have_win = 1; continue; }
                if (dm_fabsf(c->f1 - rx->act[i].f1) < best_df) { best_df = dm_fabsf(c->f1 - rx->act[i].f1); best = i; best_gap = g; }
            }
            if (have_win) { match = 1; pure = 1; }
            else if (best >= 0) { match = 1; iact = best; }
        }
        if (!pure && match) append_msg(rx, iact, c, best_gap);
        else if (!pure) start_msg(rx, c);
    }
    return 1;
}

static void record_ok(win_t *w, int ch, const cand_t *c)
{
    if (ch != 0 || w->n_ok >= 16) return;
w->f_ok[w->n_ok] = c->f1; w->ts_ok[w->n_ok] = c->tsync; w->n_ok++;
}

static void row_max(jtty_rx_t *rx, int ch, int t, int ja, int jb)
{
    int best = -1, arg = -1;
    for (int j = ja; j <= jb; j++) {
        if (ch == 0 && !MASK_GET(rx, t, j)) continue;
        if (rx->s0[t][j] > best) { best = rx->s0[t][j]; arg = j; }
    }
    rx->rmax[t] = (uint16_t)(best < 0 ? 0 : best); rx->rarg[t] = (int16_t)arg;
}
static int process_channel(jtty_rx_t *rx, win_t *w, int ch)
{
    const int ja = rx->ch_ja[ch] - rx->jlo, jb = rx->ch_jb[ch] - rx->jlo;    /* s0 columns */
    int nc0 = 2, decoded = 0;
    if (!rx->ch_ok[ch]) return 0;
    if (ch == 0) { int n = nint(rx->ch_fw[0] / (NFZ * DF)); nc0 = n < 2 ? 2 : n > 8 ? 8 : n; }
    if (ch != 0 && w->n_ok > 0) {
        for (int i = 0; i < w->n_ok; i++) {                                  /* channel 0's decodes out of the shared surface */
            int a = nint((w->f_ok[i] - rx->fc) / DF) - NFZ - rx->jlo, b = nint((w->f_ok[i] - rx->fc) / DF) + NFZ - rx->jlo;
            if (a < ja) a = ja;
            if (b > jb) b = jb;
            for (int t = 0; t < NT; t++) for (int j = a; j <= b; j++) rx->s0[t][j] = 0;
        }
    }
    if (ch == 0) for (int t = 0; t < NT; t++) for (int j = ja; j <= jb; j++) MASK_SET(rx, t, j);
    for (int t = 0; t < NT; t++) row_max(rx, ch, t, ja, jb);
    for (int ic = 0; ic < nc0; ic++) {
        int best = -1; float xdt, f1, pt = 0.0f, pa = 0.0f, pn, snr = -99.9f;
        int bj = -1, bt = -1, nsync = 0;
        cand_t *c;
        if (rx->abort_fn && rx->abort_fn()) return -1;
        for (int t = 0; t < NT; t++)                                         /* maxloc over (bin, time): the first maximum */
            if (rx->rarg[t] >= 0 && (int)rx->rmax[t] > best) { best = rx->rmax[t]; bj = rx->rarg[t]; bt = t; }
        if (bj < 0) break;
        {   /* the rectangle around the peak (WSJT-X's 1-based offsets kept: one bin / step past the peak) */
            int a = bj + 1 - NFZ, b = bj + 1 + NFZ, t0 = bt + 1 - NTZ, t1 = bt + 1 + NTZ;
            if (a < ja) a = ja;
            if (b > jb) b = jb;
            if (t0 < 0) t0 = 0;
            if (t1 > NT - 1) t1 = NT - 1;
            for (int t = t0; t <= t1; t++) { for (int j = a; j <= b; j++) { if (ch == 0) MASK_CLR(rx, t, j); else rx->s0[t][j] = 0; } row_max(rx, ch, t, ja, jb); }
        }
        f1 = (float)(bj + rx->jlo) * DF + rx->fc;
        xdt = (float)(bt * TSTEP) / FSD;
        if (ch == 0) { float x1, f11; peakup(rx, xdt, f1 - rx->fc, &x1, &f11); xdt = x1; f1 = f11 + rx->fc; }
        if (w->ncand >= MAXCAND) break;
        c = &rx->cand[w->ncand++];
        memset(c, 0, sizeof *c);
        c->xdt = xdt; c->f1 = f1;
        twk_range((const float (*)[2])rx->c0, rx->c1, nint(xdt * FSD), JTTY_FRAMED, -(f1 - rx->fc));   /* (the frame only: sync, data) */
        for (int j = 0; j < JTTY_NSYNC; j++) {
            int i0 = nint(xdt * FSD) + j * NSS, im = 0;
            float pw[4];
            if (i0 + NSS > JTTY_CHUNKD) break;
            for (int t = 0; t < 4; t++) {
                float re = 0.0f, ii = 0.0f;
                for (int n = 0; n < NSS; n++) {
                    float ar = rx->ctone[t][n][0], ai = -rx->ctone[t][n][1], br = rx->c1[i0 + n][0], bi = rx->c1[i0 + n][1];
                    re += ar * br - ai * bi; ii += ar * bi + ai * br;
                }
                pw[t] = re * re + ii * ii;
            }
            for (int t = 1; t < 4; t++) if (pw[t] > pw[im]) im = t;
            nsync += im == jtty_sync13[j];
            pt += pw[jtty_sync13[j]]; pa += pw[0] + pw[1] + pw[2] + pw[3];
        }
        pn = (pa - pt) / 3.0f;
        if (pn > 0.0f) snr = db10(pt / pn);
        c->snr = snr;
        if (ch == 0 && (nsync <= 6 || snr < rx->cfg.smin)) continue;
        if (ch != 0 && (nsync <= 8 || snr < 5.0f)) continue;
        if (shadowed(rx, f1, w->t0 + xdt)) { jtty_stats[7]++; continue; }
        {
            int ok;
            decode_merge(rx, w, ch, pt, pa, nsync, &ok);
            if (rx->stop) return -1;
            if (ok) { record_ok(w, ch, c); decoded = 1; }
        }
    }
    if (!decoded) {                                                          /* sticky-sync retry of a message's next frame */
        for (int r = 0; r < rx->nact; r++) {
            float xr;
            cand_t *c;
            int ok;
            if (rx->act[r].f1 < rx->ch_fc[ch] - rx->ch_fw[ch] || rx->act[r].f1 > rx->ch_fc[ch] + rx->ch_fw[ch]) continue;
            if (dm_fabsf((w->t0 - rx->act[r].tsync) - FRAME_S) > 0.1f) continue;
            xr = rx->act[r].tsync + FRAME_S - w->t0;
            if (xr < 0.0f) continue;
            if (w->ncand >= MAXCAND) break;
            c = &rx->cand[w->ncand++];
            memset(c, 0, sizeof *c);
            c->xdt = xr; c->f1 = rx->act[r].f1;
            twk_range((const float (*)[2])rx->c0, rx->c1, nint(xr * FSD), JTTY_FRAMED, -(c->f1 - rx->fc));
            decode_merge(rx, w, ch, 0.0f, 0.0f, -1, &ok);
            if (rx->stop) return -1;
            if (ok) record_ok(w, ch, c);
            break;
        }
    }
    return 0;
}

static int mdecode(jtty_rx_t *rx, uint32_t start_d, int use_int, float int_f1, float int_ts, uint64_t int_w)
{
    win_t w;
    memset(&w, 0, sizeof w);
    w.t0 = (float)start_d / FSD;
    jtty_stats[5]++;
    rx->nsub = 0;
    for (int i = 0; i < JTTY_CHUNKD; i++) { const float *s = rx->ring[(start_d + (uint32_t)i) % JTTY_RINGD]; rx->c0[i][0] = s[0]; rx->c0[i][1] = s[1]; }
    {
        float e = 0.0f;
        for (int i = 0; i < JTTY_CHUNKD; i++) e += rx->c0[i][0] * rx->c0[i][0] + rx->c0[i][1] * rx->c0[i][1];
        if (e == 0.0f) return 0;
    }
    if (use_int) { uint8_t t59[JTTY_NSYM]; frame_tones(int_w, t59); subtract(rx, t59, int_f1 - rx->fc, int_ts - w.t0); }
    /* phase A: channel 0 (two passes when it subtracted) */
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1 && !w.any_sub) break;
        if (!w.s0_valid) { if (build_s0(rx)) return -1; w.s0_valid = 1; }
        if (process_channel(rx, &w, 0) < 0) return -1;
    }
    /* phase B: channels 1 / 2 */
    w.any_sub = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1 && !w.any_sub) break;
        if (!w.s0_valid) { if (build_s0(rx)) return -1; w.s0_valid = 1; }
        for (int ch = 1; ch <= 2; ch++) if (process_channel(rx, &w, ch) < 0) return -1;
        w.s0_valid = 0;
    }
    return 0;
}

int jtty_rx_step(jtty_rx_t *rx, uint32_t end_d, int (*should_abort)(void))
{
    uint32_t start;
    int n0 = rx->ndecodes, nl;
    float f1l[MAX_SUB], tsl[MAX_SUB]; uint64_t wl[MAX_SUB];
    if (end_d < JTTY_CHUNKD || end_d > rx->wr || rx->wr - (end_d - JTTY_CHUNKD) > JTTY_RINGD) return DIGI_ERR_ARG;
    rx->abort_fn = should_abort; rx->stop = 0;
    start = end_d - JTTY_CHUNKD;
    if (rx->first) { rx->first = 0; rx->nact = 0; rx->nrecent = 0; }
    prune(rx, (float)start / FSD);
    if (mdecode(rx, start, 0, 0.0f, 0.0f, 0) < 0) return rx->ndecodes - n0;
    nl = rx->nsub;
    for (int i = 0; i < nl; i++) { f1l[i] = rx->sub_f1[i]; tsl[i] = rx->sub_ts[i]; wl[i] = rx->sub_w[i]; }
    for (int i = 0; i < nl; i++)
        for (int k = 1; k <= MAX_RETRO; k++) {
            uint32_t back = (uint32_t)k * JTTY_STEPD;
            if (start < back) continue;
            if (rx->wr - (start - back) > JTTY_RINGD) continue;           /* (no longer in the ring) */
            if (mdecode(rx, start - back, 1, f1l[i], tsl[i], wl[i]) < 0) return rx->ndecodes - n0;
        }
    return rx->ndecodes - n0;
}
