/* SPDX-License-Identifier: MIT
 * ft4dec.c - FT4 decoder (see ft4dec.h).
 *
 * Provenance: the LDPC belief-propagation decoder, the ordered-statistics decoder (OSD), the CRC check, the
 * callsign hash table and the LLR normalisation are adapted copies from the owner's ft8dec.c (MIT, which is built
 * on kgoba/ft8_lib, MIT; vendored in src/owner/ft8).  Everything else (waterfall search, coherent baseband sync
 * and bit metrics, subtraction, SNR) is new.
 *
 * Signal: 105 slots of 48 ms (slot 0 and 104 ramp, tone 0), 4-GFSK (BT 1), tone spacing 1/48 ms = 20.83 Hz,
 * Costas groups (4 symbols) in slots 1, 34, 67, 100, 87 data symbols = 174 LDPC bits.  At 8 kS/s a slot is 384
 * samples and the tone spacing is 1/384 of the sample rate (an FFT of one slot has the tones on its bins).
 *
 * Per call:
 *   1. The capture is copied into a float residual in `work`.
 *   2. Waterfall (Hann over 2 slots, hop 1/2 slot, bins of half a tone spacing, uint8 in 0.5 dB steps; the 768-point
 *      real FFT is three 128-point complex FFTs of digi_fft.c plus a radix-3 step).  Candidates: per frequency
 *      column the 3 best start times (local maxima of the Costas score: linear tone powers over the local noise
 *      baseline, 16 sync symbols), non-maximum suppressed over neighbouring columns, best MAXC kept.
 *   3. Per candidate, strongest first.  Stage 1: the baseband (mixed down, decimated by 24: 333 Hz, 16 samples per
 *      slot, 129-tap Kaiser FIR - computed as one FIR with complex taps, and only for the 4 x 88 samples around
 *      the Costas groups); fine search of time (3 ms steps) and frequency (0.5 Hz steps) with the four Costas
 *      groups, each summed coherently over its 4 symbols and the four group powers added (the symbol sums are
 *      built from quarter-symbol sums, so that a frequency hypothesis is a 16-term complex dot product);
 *      parabolic refinement; a sync-to-noise ratio (against the same sums with wrong tones) rejects non-signals.
 *      Stage 2: the whole baseband at the refined time / frequency; per slot the complex correlations with the 4
 *      tones.  The phase steps between the four groups give the residual frequency, but only modulo
 *      1 / (33 slots) = 0.63 Hz, so the 3 best of these frequency lobes (by the coherent block metric) are tried
 *      in turn.  Bit metrics: coherent sums over 4, 2 and 1 symbols (as WSJT-X's FT4 decoder), per bit ln sum I0
 *      (exact noncoherent LLR, the argument from the Costas amplitude and noise); each set goes to BP; the
 *      4-symbol set also to OSD (the other two add nothing there, measured); then CRC-14; an OSD result must also
 *      look like a signal (SNR floor, sync ratio for large distances).
 *   4. A decoded signal gets its frequency refined from the phase advance of all 103 known tones (multi-lag, a few
 *      mHz), is rebuilt (GFSK, measured complex amplitude and phase slope) and subtracted from the residual at once;
 *      after the list the waterfall is rebuilt from the residual and searched again, up to MAXPASS passes.  A
 *      candidate that failed in an earlier pass is tried again only if a signal was subtracted near it since.
 *   5. SNR in 2500 Hz from the decoded tone power against the other three tones' power.
 * All memory is in `work` (layout fixed: ft4_work_need()), stack use is small (peak 5 KB measured).
 * Vector kernels: digi_simd.h (NEON on the target, plain C elsewhere, same results).
 */
#include "ft4dec.h"
#include "digi.h"
#include "digi_math.h"
#include "digi_simd.h"
#include "ft8/constants.h"
#include "ft8/crc.h"
#include "ft8/message.h"
#include "ft8/encode.h"

#define SPS      384            /* samples per slot */
#define NSLOT    FT4_NN         /* 105 */
#define NDATA    FT4_ND         /* 87 */
#define HOP      192            /* waterfall hop, samples */
#define NFFT     768
#define NHALF    384
#define NSUB     128            /* NHALF = 3 * NSUB */
#define QT       41             /* start time search: -QT .. +QT hops around the nominal (+-0.98 s) */
#define NST      (2 * QT + 1)
#define NFR      (2 * QT + 1 + 2 * (NSLOT - 1))
#define NBMAX    300            /* waterfall columns (10.4 Hz) */
#define DEC      24
#define SPB      16             /* baseband samples per slot */
#define NTAP     129
#define MAXC     100
#define MAXSIG   64
#define NPRE1    16
#define TR       12             /* stage 1 time search +-TR baseband samples */
#define NDF      25             /* stage 1 frequency search: (d - 12) * 0.5 Hz */
#define NZG      (4 * SPB + 2 * TR)     /* 88: stage-1 baseband samples per Costas group */
#define NQP      10             /* quarter-symbol sums per symbol and phase (positions 0 .. 2 TR + 12, step 4) */
#define NZ2      (SPB * NSLOT)
#define DF_HZ    (8000.0f / 384.0f)
#define FSB      (8000.0f / (float)DEC)
#define MAXPASS  3
#define NLOBE    5
#define NFAIL    128
#define REDO_HZ  270.0f         /* a subtracted signal this close (tone 0 to tone 0) can change a candidate's baseband */

#ifdef FT4_DEBUG
#include <stdio.h>
#define DBG(...) fprintf(stderr, __VA_ARGS__)
#else
#define DBG(...) ((void)0)
#endif

/* decoder knobs.  FT4_TUNABLE: a writable global the host tools may change (see ft4dec.h) */
#ifdef FT4_TUNABLE
ft4_tune_t ft4_tune = {
#else
static const ft4_tune_t ft4_tune = {
#endif
    /* smin    rmin  scale   iters osd  nt  nhmax  sets  skipf  skipt */
       3.8f,   5.5f, 5.0f,   15,   2,   60, 34,    7,    5.5f,  0.06f,
    /* snr_off */
       0.3f,
    /* snr_min lse kscale gate_nh gate_r gate_snr nlobe */
       -19.5f, 1,  1.0f,  28,     7.0f,  -18.5f,  3,
    /* osd_sets bp_lobes bail_it bail_nc nsync_min fstep norepeat */
       1,       1,       0,      0,      0,        1,    1,
};
#ifdef FT4_TUNABLE
ft4_stat_t ft4_stat;
#define STAT(x) (ft4_stat.x++)
#else
#define STAT(x) ((void)0)
#endif

/* ---- callsign hash table (ftx_callsign_hash_interface_t has no context pointer: the table of the current call) */
static ft8_state_t *cur_st;
static int hcpy(char *d, const char *s, int n) { int i = 0; for (; i < n - 1 && s[i]; i++) d[i] = s[i]; d[i] = 0; return i; }
static int heq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static bool h_lookup(ftx_callsign_hash_type_t type, uint32_t hash, char *call)
{
    int sh = type == FTX_CALLSIGN_HASH_10_BITS ? 12 : type == FTX_CALLSIGN_HASH_12_BITS ? 10 : 0, best = -1;
    call[0] = 0;
    if (!cur_st) return false;
    for (int i = 0; i < FT8_HASH_SLOTS; i++)                 /* the most recently heard call wins */
        if (cur_st->e[i].used && (cur_st->e[i].h22 >> sh) == hash && (best < 0 || cur_st->e[i].age < cur_st->e[best].age)) best = i;
    if (best < 0) return false;
    hcpy(call, cur_st->e[best].call, 12);
    return true;
}
static void h_save(const char *call, uint32_t h22)
{
    int fr = -1, old = -1;
    if (!cur_st) return;
    for (int i = 0; i < FT8_HASH_SLOTS; i++) {
        if (!cur_st->e[i].used) { if (fr < 0) fr = i; continue; }
        if (cur_st->e[i].h22 == h22 && heq(cur_st->e[i].call, call)) { cur_st->e[i].age = 0; return; }
        if (old < 0 || cur_st->e[i].age > cur_st->e[old].age) old = i;
    }
    if (fr < 0) fr = old; else cur_st->n++;                  /* full: replace the oldest */
    hcpy(cur_st->e[fr].call, call, 12);
    cur_st->e[fr].h22 = h22 & 0x3FFFFFu; cur_st->e[fr].age = 0; cur_st->e[fr].used = 1;
}
static ftx_callsign_hash_interface_t hash_if = { h_lookup, h_save };

/* ---- context (all of it lives in `work`) */
typedef struct { float score; float f0; int32_t t0; } cand_t;
typedef struct { float f0; float t0; } dsig_t;
typedef struct { float f0; int32_t t0; int32_t nsig; } fail_t;   /* failed candidate; nsig: signals decoded when it was tried */
#define NW 6
#define NOB 22                   /* bytes of a 174-bit word */

typedef struct {
    const dsrc_t *src;
    int (*ab)(void);
    int aborted, work;
    int n;                       /* samples in resid */
    int32_t B;                   /* nominal start sample */
    int32_t W0;                  /* window start of waterfall frame 0 */
    int h_lo, nb;                /* waterfall: first FFT bin, number of columns */
    float *resid;                /* n */
    uint8_t *wf;                 /* NFR rows of nb */
    uint8_t valid[NFR];
    float lin[256];
    digi_fft_t f128;             /* 128-point complex FFT (three of them make the 384-point FFT of a frame) */
    float ftab[NSUB];
    float win[NFFT];             /* Hann window incl. the FFT scale */
    float ut[2 * NHALF];         /* exp(-2 pi i k / 768), k < 384 (re, im) */
    float fir[NTAP];
    float tapr[NTAP], tapi[NTAP];/* fir[h] exp(-j w h) of the current down-conversion */
    uint32_t dc_inc;             /* its frequency, 2^32 per sample turn */
    float rr[4][SPB], ri[4][SPB];/* tone reference e^{-j 2 pi (j - 1.5) (m + 1/2) / 16} */
    float er[NDF][16], ei[NDF][16];  /* stage 1: (-1)^k exp(-j 2 pi dfq (16 k + 4 q) / fsb) for symbol k, quarter q */
    float rhor[4][4], rhoi[4][4];    /* stage 1: phase of quarter q of tone j relative to quarter 0 */
    float wg[SPS / 2];           /* GFSK step weights */
    float base[NBMAX];           /* noise baseline per column */
    float tmpcol[NBMAX];
    float pkv[NBMAX][3]; int16_t pki[NBMAX][3];   /* find_cands: best start times per column */
    float cinv[NST];             /* find_cands: 1 / sqrt(valid sync symbols) per start time (0: too few) */
    union {                      /* scratch of stage 1 / of the OSD */
        struct {
            float z1r[4][NZG], z1i[4][NZG];                   /* baseband around the four Costas groups */
            float pr[4][4][4][NQP], pi[4][4][4][NQP];         /* [group][symbol][position mod 4][position / 4] */
        } s1;
        float owt[NOB][256];     /* OSD: weight of every byte value at every byte position */
    } u1;
    union {                      /* scratch of stage 2 / of the candidate search */
        struct { float z2r[NZ2 + 8], z2i[NZ2 + 8]; } s2;
        struct { float rb[8][NFR]; float ab[8][NST]; } fc;    /* normalised power and sync-slot sums of 8 columns */
    } u2;
    float csr[NSLOT][4], csi[NSLOT][4];
    float cs0r[NSLOT][4], cs0i[NSLOT][4];     /* raw correlations (before the frequency derotation) */
    float met[NDF][2 * TR + 1];
    float fz[NFFT], fy[NFFT];
    float amp[256];
    float llr[3][FTX_LDPC_N];
    uint32_t gc[FTX_LDPC_N][3];
    uint8_t mpos[FTX_LDPC_M][7];
    float tov[FTX_LDPC_N][3], toc[FTX_LDPC_M][7], bsum[FTX_LDPC_N];
    float osr[FTX_LDPC_N], osave[FTX_LDPC_N];
    uint8_t operm[FTX_LDPC_N], operm2[FTX_LDPC_N], opiv[FTX_LDPC_K], plain[FTX_LDPC_N];
    uint32_t omat[FTX_LDPC_K][NW];
    cand_t cand[MAXC];
    fail_t fail[NFAIL];
    int nfail;
    ftx_message_t dec[MAXSIG];
    dsig_t sig[MAXSIG];
    int nsig;
    ft4_result_t *out; int maxout, nout;
    float nom;
    float f_lo, f_hi;
    int osd_dbg_nh; float osd_dbg_dm;
} ctx_t;

#ifdef FT4_PROF     /* profiling builds (tools/perf_arm.sh ... -DFT4_PROF): keep the stages visible to tools/icount.py */
#define NI __attribute__((noinline))
static void wf_frame(ctx_t *c, uint8_t *row) NI;
static void build_wf(ctx_t *c) NI;
static void baseline(ctx_t *c) NI;
static int find_cands(ctx_t *c, int *polled_abort) NI;
static void dc_taps(ctx_t *c, float fmix) NI;
static int dc_run(ctx_t *c, int32_t ts, int k0, int k1, float *outr, float *outi) NI;
static int stage1(ctx_t *c, float fc, int32_t t0c, float *f0o, float *t0o, float *Ro) NI;
static int stage2(ctx_t *c, float f1, int32_t t0i) NI;
static int bp(ctx_t *c, const float *llr, int max_iters, uint8_t *plain) NI;
static int osd(ctx_t *c, const float *llr, uint8_t *cw, int *nhard, float *dmin) NI;
static void make_llr(ctx_t *c, int nbs, float kappa, float *llr) NI;
static void sig_wave_params(ctx_t *c, const uint8_t *tones, int32_t t0, float f0, float *ar, float *ai, float *psi, int subtract) NI;
static void derotate(ctx_t *c, float df) NI;
static float block_metric(ctx_t *c) NI;
static float refine_freq(const ctx_t *c, const uint8_t *tones) NI;
static void init_tables(ctx_t *c) NI;
#undef NI
#endif

static uintptr_t al8(uintptr_t p) { return (p + 7u) & ~(uintptr_t)7u; }
#define WF_BYTES ((uint32_t)NFR * NBMAX)
uint32_t ft4_work_need(uint32_t ns)
{
    if (ns > FT4_MAXN) ns = FT4_MAXN;
    return (uint32_t)al8(sizeof(ctx_t)) + (uint32_t)al8(4u * ns) + (uint32_t)al8(WF_BYTES) + 64u;
}

/* should_abort is called when about POLL_UNITS "units" of work have been done; a unit is about 2500 instructions
 * of the target (13 us at 192 MIPS), so the hook runs about every 2 ms of target time */
#define POLL_UNITS 150
static int poll_w(ctx_t *c, int units)
{
    c->work += units;
    if (c->work >= POLL_UNITS && !c->aborted) {
        c->work = 0;
        if (c->ab && c->ab()) c->aborted = 1;
    }
    return c->aborted;
}
static int poll(ctx_t *c) { return poll_w(c, POLL_UNITS); }

/* ---- waterfall of the residual */

/* exp(-2 pi i k / 384), 0 <= k < 384, from the 768-point table */
static inline void tw384(const float *ut, int k, float *wr, float *wi)
{
    if (k < NHALF / 2) { *wr = ut[4 * k]; *wi = ut[4 * k + 1]; }
    else { *wr = -ut[4 * k - 2 * NHALF]; *wi = -ut[4 * k - 2 * NHALF + 1]; }
}

/* one frame: c->fz = 768 windowed samples -> row[b] = power of bin h_lo + b in 0.5 dB steps.
 * X = FFT_768 via Z = FFT_384 of z[i] = x[2i] + j x[2i+1], and Z from three FFT_128 of the decimated sequences. */
static void wf_frame(ctx_t *c, uint8_t *row)
{
    float *z = c->fz, *y = c->fy;
    const float *ut = c->ut;
    for (int q = 0; q < NSUB; q++)
        for (int r = 0; r < 3; r++) { y[2 * (r * NSUB + q)] = z[2 * (q * 3 + r)]; y[2 * (r * NSUB + q) + 1] = z[2 * (q * 3 + r) + 1]; }
    for (int r = 0; r < 3; r++) digi_fft(&c->f128, y + 2 * r * NSUB);
    for (int k = 0; k < NHALF; k++) {                             /* Z[k] = Y0 + w^k Y1 + w^2k Y2, w = exp(-2 pi i / 384) */
        const int kq = k & (NSUB - 1), k2 = 2 * k < NHALF ? 2 * k : 2 * k - NHALF;
        float ar, ai, br, bi;
        tw384(ut, k, &ar, &ai); tw384(ut, k2, &br, &bi);
        const float *v0 = y + 2 * kq, *v1 = v0 + 2 * NSUB, *v2 = v1 + 2 * NSUB;
        z[2 * k] = v0[0] + (v1[0] * ar - v1[1] * ai) + (v2[0] * br - v2[1] * bi);
        z[2 * k + 1] = v0[1] + (v1[0] * ai + v1[1] * ar) + (v2[0] * bi + v2[1] * br);
    }
    for (int b = 0; b < c->nb; b++) {                             /* |X[k]|^2 as in digi_rfft_power; 0 < k < 384 */
        const int k = c->h_lo + b, k2 = NHALF - k;
        const float ar = z[2 * k], ai = z[2 * k + 1], br = z[2 * k2], bi = z[2 * k2 + 1];
        const float er = 0.5f * (ar + br), ei = 0.5f * (ai - bi), dr = 0.5f * (ar - br), di = 0.5f * (ai + bi);
        const float wr = ut[2 * k], wi = ut[2 * k + 1];
        const float pr = wr * dr - wi * di, pi = wr * di + wi * dr;
        const float xr = er + pi, xi = ei - pr;
        const int sc = (int)(6.02059991f * dm_fast_log2f(1e-12f + (xr * xr + xi * xi)) + 240.0f);     /* 20 log10 + 240 */
        row[b] = (uint8_t)(sc < 0 ? 0 : sc > 255 ? 255 : sc);
    }
}

static void build_wf(ctx_t *c)
{
    for (int j = 0; j < NFR; j++) {
        int32_t ws = c->W0 + HOP * j;
        uint8_t *row = c->wf + (size_t)j * (size_t)c->nb;
        if (poll_w(c, 14)) return;
        if (ws + NFFT <= 0 || ws >= c->n) {
            c->valid[j] = 0;
            for (int b = 0; b < c->nb; b++) row[b] = 0;
            continue;
        }
        c->valid[j] = 1;
        if (ws >= 0 && ws + NFFT <= c->n) ds_mul(c->resid + ws, c->win, c->fz, NFFT);
        else
            for (int i = 0; i < NFFT; i++) {
                int32_t idx = ws + i;
                c->fz[i] = (idx >= 0 && idx < c->n ? c->resid[idx] : 0.0f) * c->win[i];
            }
        wf_frame(c, row);
    }
}

/* noise baseline per column: low percentile of the time-averaged tone-bin power over +-BW columns */
#define BW_HALF 24
static void baseline(ctx_t *c)
{
    int nb = c->nb, nv = 0;
    float *tmp = c->tmpcol;
    for (int b = 0; b < nb; b++) tmp[b] = 0.0f;
    for (int j = 0; j < NFR; j++) {
        if (!c->valid[j]) continue;
        nv++;
        const uint8_t *row = c->wf + (size_t)j * (size_t)nb;
        for (int b = 0; b < nb; b++) tmp[b] += c->lin[row[b]];
        if ((nv & 31) == 0) (void)poll_w(c, 20);
    }
    if (nv == 0) nv = 1;
    for (int b = 0; b < nb; b++) tmp[b] /= (float)nv;
    float w[2 * BW_HALF + 1];                                    /* the window, sorted; kept while the window slides */
    int plo = -1, n = 0;
    for (int b = 0; b < nb; b++) {
        int lo = b - BW_HALF, hi = b + BW_HALF;
        if (lo < 0) { hi -= lo; lo = 0; }
        if (hi > nb - 1) { lo -= hi - (nb - 1); hi = nb - 1; if (lo < 0) lo = 0; }
        if (plo < 0) {
            n = 0;
            for (int i = lo; i <= hi; i++) {
                float v = tmp[i]; int j = n++;
                while (j > 0 && w[j - 1] > v) { w[j] = w[j - 1]; j--; }
                w[j] = v;
            }
        } else if (lo != plo) {                                  /* moved by one column: tmp[plo] out, tmp[hi] in */
            const float vo = tmp[plo], v = tmp[hi];
            int j = 0;
            while (j < n - 1 && w[j] != vo) j++;
            for (; j < n - 1; j++) w[j] = w[j + 1];
            j = n - 1;
            while (j > 0 && w[j - 1] > v) { w[j] = w[j - 1]; j--; }
            w[j] = v;
        }
        plo = lo;
        c->base[b] = w[n * 3 / 10] * 1.15f;                      /* 30th percentile of exponential-ish averages */
        if (c->base[b] < 1e-12f) c->base[b] = 1e-12f;
        if ((b & 63) == 63) (void)poll_w(c, 6);
    }
    (void)poll_w(c, 6);
}

static const uint8_t sync_slot0[4] = { 1, 34, 67, 100 };

/* candidate list for the current waterfall: per frequency column the best NPK start times (local maxima, at least 4
 * hops apart; a few columns may have a spurious peak above the true one), non-maximum suppressed over the
 * neighbouring columns; kept sorted by score (descending); returns the count.
 * Costas score of start index i (hops from nominal - QT) at column col0 (tone 0), with r = power / baseline:
 *   T = sum over the 16 sync symbols of [ r(Costas tone) - mean r(the other three tones) ] / sqrt(valid symbols)
 *     = [ 4/3 sum r(Costas tone) - 1/3 sum r(all four tones) ] / sqrt(valid symbols).
 * rb[c & 7][j] holds r of column c for every frame j (0 for frames outside the capture), ab[c & 7][i] its sum over
 * the 16 sync slots for start index i, so a column costs 16 + 4 additions per start time. */
#define NPK 3
static void fc_column(ctx_t *c, int col)
{
    float *r = c->u2.fc.rb[col & 7], *a = c->u2.fc.ab[col & 7];
    const float ib = 1.0f / c->base[col];
    const uint8_t *p = c->wf + col;
    for (int j = 0; j < NFR; j++, p += c->nb) r[j] = c->valid[j] ? c->lin[*p] * ib : 0.0f;
    for (int i = 0; i < NST; i++) {
        float s = 0.0f;
        for (int g = 0; g < 4; g++) {
            const float *q = r + i + 2 * sync_slot0[g];
            s += (q[0] + q[2]) + (q[4] + q[6]);
        }
        a[i] = s;
    }
}
static int find_cands(ctx_t *c, int *polled_abort)
{
    int nb = c->nb, n = 0, have = 0;                            /* have: columns < have are in rb / ab */
    int8_t ctone[4][4];                                         /* [tone][group] = frame offset of the symbol that carries it */
    for (int g = 0; g < 4; g++) for (int k = 0; k < 4; k++) ctone[kFT4_Costas_pattern[g][k]][g] = (int8_t)(2 * k);
    for (int i = 0; i < NST; i++) {
        int cnt = 0;
        for (int g = 0; g < 4; g++) for (int k = 0; k < 4; k++) cnt += c->valid[i + 2 * (sync_slot0[g] + k)];
        c->cinv[i] = cnt < 8 ? 0.0f : 1.0f / dm_sqrtf((float)cnt);
    }
    for (int col = 0; col + 7 < nb; col++) {
        float f = (float)(c->h_lo + col) * (8000.0f / (float)NFFT);
        for (int k = 0; k < NPK; k++) { c->pkv[col][k] = -1e9f; c->pki[col][k] = 0; }
        if (f < c->f_lo - 6.0f || f > c->f_hi + 6.0f) continue;
        if (poll_w(c, 5)) { *polled_abort = 1; return 0; }
        if (have < col) have = col;
        for (; have <= col + 6; have++) fc_column(c, have);
        float sc[NST];
        {
            const float *r0 = c->u2.fc.rb[col & 7], *r1 = c->u2.fc.rb[(col + 2) & 7], *r2 = c->u2.fc.rb[(col + 4) & 7], *r3 = c->u2.fc.rb[(col + 6) & 7];
            const float *a0 = c->u2.fc.ab[col & 7], *a1 = c->u2.fc.ab[(col + 2) & 7], *a2 = c->u2.fc.ab[(col + 4) & 7], *a3 = c->u2.fc.ab[(col + 6) & 7];
            for (int i = 0; i < NST; i++) {
                float t = 0.0f;
                for (int g = 0; g < 4; g++) {
                    const int j = i + 2 * sync_slot0[g];
                    t += (r0[j + ctone[0][g]] + r1[j + ctone[1][g]]) + (r2[j + ctone[2][g]] + r3[j + ctone[3][g]]);
                }
                sc[i] = ((4.0f / 3.0f) * t - (1.0f / 3.0f) * ((a0[i] + a1[i]) + (a2[i] + a3[i]))) * c->cinv[i];
            }
        }
        for (int k = 0; k < NPK; k++) {
            float best = ft4_tune.smin; int bi = -1000;
            for (int i = 0; i <= 2 * QT; i++) {
                int ok = sc[i] > best;
                for (int q = 0; q < k && ok; q++) if (i - c->pki[col][q] - QT > -4 && i - c->pki[col][q] - QT < 4) ok = 0;
                if (ok && (i == 0 || sc[i] >= sc[i - 1]) && (i == 2 * QT || sc[i] >= sc[i + 1])) { best = sc[i]; bi = i - QT; }
            }
            if (bi == -1000) break;
            c->pkv[col][k] = best; c->pki[col][k] = (int16_t)bi;
        }
    }
    for (int col = 0; col + 7 < nb; col++)
        for (int k = 0; k < NPK; k++) {
            float s = c->pkv[col][k];
            if (s < ft4_tune.smin) break;
            int keep = 1;
            for (int d = -2; d <= 2 && keep; d++) {
                int o = col + d;
                if (d == 0 || o < 0 || o + 7 >= nb) continue;
                for (int q = 0; q < NPK && keep; q++) {
                    int dt = c->pki[o][q] - c->pki[col][k];
                    if (dt >= -3 && dt <= 3 && (c->pkv[o][q] > s || (c->pkv[o][q] == s && d < 0))) keep = 0;
                }
            }
            if (!keep) continue;
            cand_t cd;
            cd.score = s;
            cd.f0 = (float)(c->h_lo + col) * (8000.0f / (float)NFFT);
            cd.t0 = c->B + (int32_t)c->pki[col][k] * HOP;
            int j;
            if (n < MAXC) j = n++;
            else { if (c->cand[MAXC - 1].score >= s) continue; j = MAXC - 1; }
            while (j > 0 && c->cand[j - 1].score < s) { c->cand[j] = c->cand[j - 1]; j--; }
            c->cand[j] = cd;
        }
    return n;
}

/* ---- decimating down-converter: out[k] = sum_h fir[h] x[i0 + h] e^{-j w (i0 + h)}, i0 = ts + 24 k - 64, w = 2 pi fmix / 8000
 *      = e^{-j w i0} sum_h x[i0 + h] (fir[h] e^{-j w h}): one real FIR with complex taps per output, then one rotation */
static void dc_taps(ctx_t *c, float fmix)
{
    const uint32_t inc = (uint32_t)(int64_t)((double)fmix * (4294967296.0 / 8000.0) + 0.5);
    c->dc_inc = inc;
    for (int h = 0; h < NTAP; h++) {
        float s, co;
        dm_fast_sincos_u32(inc * (uint32_t)h, &s, &co);
        c->tapr[h] = c->fir[h] * co; c->tapi[h] = -c->fir[h] * s;
    }
}
static int dc_run(ctx_t *c, int32_t ts, int k0, int k1, float *outr, float *outi)
{
    for (int k = k0; k < k1; k++) {
        const int32_t i0 = ts + DEC * k - NTAP / 2;
        int h0 = i0 < 0 ? -i0 : 0, h1 = i0 + NTAP > c->n ? c->n - i0 : NTAP;
        float vr = 0.0f, vi = 0.0f;
        if (h1 > h0) {
            float sr, si, sn, co;
            ds_dot2(c->resid + i0 + h0, c->tapr + h0, c->tapi + h0, (uint32_t)(h1 - h0), &sr, &si);
            dm_fast_sincos_u32(c->dc_inc * (uint32_t)i0, &sn, &co);
            vr = sr * co + si * sn; vi = si * co - sr * sn;
        }
        outr[k - k0] = vr; outi[k - k0] = vi;
        if ((k & 63) == 63 && poll_w(c, DS_NEON ? 8 : 32)) return 1;
    }
    return 0;
}

static float parab(float em, float e0, float ep)              /* vertex offset of a parabola through -1, 0, +1 */
{
    float den = em - 2.0f * e0 + ep;
    if (!(e0 >= em && e0 >= ep) || den >= 0.0f) return 0.0f;
    float d = 0.5f * (em - ep) / den;
    return d < -0.5f ? -0.5f : d > 0.5f ? 0.5f : d;
}

/* Stage 1: fine time / frequency search on the baseband of a candidate.  Returns 1 if the sync looks real.
 * The correlation of sync symbol k (tone j) of a group at time offset ti with the frequency hypothesis d is
 *   sum_{q < 4} E_d[k][q] rho_j^q P_j[ti + 16 k + 4 q],    P_j[n] = sum_{m < 4} z[n + m] ref_j[m]
 * (quarter-symbol sums P, the frequency rotation applied once per quarter: 0.07 dB loss at the +-6 Hz edge), so a
 * group is a 16-term complex dot product; P is stored per position mod 4 so that its four terms are contiguous. */
static int stage1(ctx_t *c, float fc, int32_t t0c, float *f0o, float *t0o, float *Ro)
{
    const int32_t ts = t0c + DEC / 2 - DEC * NPRE1;
    dc_taps(c, fc + 1.5f * DF_HZ);
    for (int g = 0; g < 4; g++) {
        const int n0 = NPRE1 - TR + SPB * sync_slot0[g];
        if (dc_run(c, ts, n0, n0 + NZG, c->u1.s1.z1r[g], c->u1.s1.z1i[g])) return -1;
        for (int k = 0; k < 4; k++) {
            const int j = kFT4_Costas_pattern[g][k];
            const float *zr = c->u1.s1.z1r[g] + SPB * k, *zi = c->u1.s1.z1i[g] + SPB * k;
            const float *rr = c->rr[j], *ri = c->ri[j];
            for (int t = 0; t <= 2 * TR + 12; t++) {
                float sr = 0.0f, si = 0.0f;
                for (int m = 0; m < 4; m++) { sr += zr[t + m] * rr[m] - zi[t + m] * ri[m]; si += zr[t + m] * ri[m] + zi[t + m] * rr[m]; }
                c->u1.s1.pr[g][k][t & 3][t >> 2] = sr; c->u1.s1.pi[g][k][t & 3][t >> 2] = si;
            }
        }
    }
    if (poll_w(c, 10)) return -1;
    const int fs = ft4_tune.fstep < 1 ? 1 : ft4_tune.fstep > 4 ? 4 : ft4_tune.fstep;
    int bd = NDF / 2, bt = 0; float bm = -1.0f;
    for (int d = (NDF / 2) % fs; d < NDF; d += fs) {
        float wr[4][16], wi[4][16];
        for (int g = 0; g < 4; g++)
            for (int k = 0; k < 4; k++) {
                const int j = kFT4_Costas_pattern[g][k];
                for (int q = 0; q < 4; q++) {
                    const float er = c->er[d][4 * k + q], ei = c->ei[d][4 * k + q], pr = c->rhor[j][q], pi = c->rhoi[j][q];
                    wr[g][4 * k + q] = er * pr - ei * pi; wi[g][4 * k + q] = er * pi + ei * pr;
                }
            }
        for (int ti = 0; ti <= 2 * TR; ti++) {
            float M = 0.0f;
            for (int g = 0; g < 4; g++) {
                const float *ar[4], *ai[4];
                float gr, gi;
                for (int k = 0; k < 4; k++) { ar[k] = c->u1.s1.pr[g][k][ti & 3] + (ti >> 2); ai[k] = c->u1.s1.pi[g][k][ti & 3] + (ti >> 2); }
                ds_cdot4x4(ar, ai, wr[g], wi[g], &gr, &gi);
                M += gr * gr + gi * gi;
            }
            c->met[d][ti] = M;
            if (M > bm) { bm = M; bd = d; bt = ti - TR; }
        }
        if (poll_w(c, 4)) return -1;
    }
#ifdef FT4_DEBUG
    { DBG("  stage1 t0c %d best d %d tau %d: M(tau) = ", (int)t0c, bd, bt); for (int q = -TR; q <= TR; q++) DBG("%.0f ", (double)c->met[bd][q + TR]); DBG("\n"); }
#endif
    /* parabolic refinement */
    float fd = 0.0f, ft = 0.0f;
    if (bd - fs >= 0 && bd + fs < NDF) fd = parab(c->met[bd - fs][bt + TR], bm, c->met[bd + fs][bt + TR]) * (float)fs;
    if (bt > -TR && bt < TR) ft = parab(c->met[bd][bt + TR - 1], bm, c->met[bd][bt + TR + 1]);
    /* noise: the same sums with wrong tones at the best point */
    {
        float nsum = 0.0f;
        const int ti = bt + TR;
        for (int p = 1; p <= 3; p++)
            for (int g = 0; g < 4; g++) {
                float gr = 0.0f, gi = 0.0f;
                for (int k = 0; k < 4; k++) {
                    const int j = (kFT4_Costas_pattern[g][k] + p) & 3;
                    const float *zr = c->u1.s1.z1r[g] + SPB * k + ti, *zi = c->u1.s1.z1i[g] + SPB * k + ti;
                    const float *rr = c->rr[j], *ri = c->ri[j];
                    for (int q = 0; q < 4; q++) {
                        float sr = 0.0f, si = 0.0f;
                        for (int m = 0; m < 4; m++) { sr += zr[4 * q + m] * rr[m] - zi[4 * q + m] * ri[m]; si += zr[4 * q + m] * ri[m] + zi[4 * q + m] * rr[m]; }
                        const float er = c->er[bd][4 * k + q], ei = c->ei[bd][4 * k + q], pr = c->rhor[j][q], pi = c->rhoi[j][q];
                        const float xr = er * pr - ei * pi, xi = er * pi + ei * pr;
                        gr += sr * xr - si * xi; gi += sr * xi + si * xr;
                    }
                }
                nsum += gr * gr + gi * gi;
            }
        *Ro = bm / (nsum * (1.0f / 3.0f) + 1e-20f);
    }
    *f0o = fc + ((float)bd - (float)(NDF / 2) + fd) * 0.5f;
    *t0o = (float)t0c + (float)DEC * ((float)bt + ft);
    return *Ro >= ft4_tune.rmin;
}

/* Stage 2: baseband of the whole signal at the refined time / frequency and the slot correlations with the 4 tones */
static int stage2(ctx_t *c, float f1, int32_t t0i)
{
    float *z2r = c->u2.s2.z2r, *z2i = c->u2.s2.z2i;
    dc_taps(c, f1 + 1.5f * DF_HZ);
    if (dc_run(c, t0i + DEC / 2, 0, NZ2, z2r, z2i)) return 1;
    for (int s = 0; s < NSLOT; s++) {
        const int32_t a = t0i + SPS * s;
        for (int j = 0; j < 4; j++) {
            float dr = 0.0f, di = 0.0f;
            if (!(a < 0 || a + SPS > c->n)) {                    /* slots not (fully) inside the capture carry no information */
                ds_cdot(z2r + SPB * s, z2i + SPB * s, c->rr[j], c->ri[j], SPB, &dr, &di);
                if (s & 1) { dr = -dr; di = -di; }
            }
            c->csr[s][j] = dr; c->csi[s][j] = di;
        }
    }
    return poll_w(c, 14);
}

/* ---- BP / OSD / CRC (adapted from ft8dec.c) */
static float th_(float x)
{
    if (x < -4.97f) return -1.0f;
    if (x > 4.97f) return 1.0f;
    float x2 = x * x;
    return x * (945.0f + x2 * (105.0f + x2)) / (945.0f + x2 * (420.0f + x2 * 15.0f));
}
static float ath_(float x)
{
    float x2 = x * x;
    return x * (945.0f + x2 * (-735.0f + x2 * 64.0f)) / (945.0f + x2 * (-1050.0f + x2 * 225.0f));
}
static void tables_init(ctx_t *c)
{
    for (int n = 0; n < FTX_LDPC_N; n++) {                       /* systematic generator by columns */
        c->gc[n][0] = c->gc[n][1] = c->gc[n][2] = 0;
        for (int j = 0; j < FTX_LDPC_K; j++)
            if (n < FTX_LDPC_K ? n == j : (kFTX_LDPC_generator[n - FTX_LDPC_K][j >> 3] & (0x80u >> (j & 7))) != 0)
                c->gc[n][j >> 5] |= 1u << (j & 31);
    }
    for (int m = 0; m < FTX_LDPC_M; m++)
        for (int i = 0; i < kFTX_LDPC_Num_rows[m]; i++) {
            int n = kFTX_LDPC_Nm[m][i] - 1;
            for (int j = 0; j < 3; j++) if (kFTX_LDPC_Mn[n][j] - 1 == m) c->mpos[m][i] = (uint8_t)j;
        }
}
static int bp(ctx_t *c, const float *llr, int max_iters, uint8_t *plain)
{
    float (*tov)[3] = c->tov, (*toc)[7] = c->toc, *sum = c->bsum;
    int nclast = FTX_LDPC_M, ncnt = 0;
    STAT(bp);
    for (int n = 0; n < FTX_LDPC_N; n++) tov[n][0] = tov[n][1] = tov[n][2] = 0;
    for (int iter = 0; iter < max_iters; iter++) {
        int any = 0;
        if (poll_w(c, 12)) return FTX_LDPC_M;
        STAT(bp_iters);
        for (int n = 0; n < FTX_LDPC_N; n++) {
            sum[n] = llr[n] + tov[n][0] + tov[n][1] + tov[n][2];
            plain[n] = sum[n] > 0; any |= plain[n];
        }
        if (!any) return FTX_LDPC_M;
        int ncheck = 0;
        for (int m = 0; m < FTX_LDPC_M; m++) {
            int x = 0;
            for (int i = 0; i < kFTX_LDPC_Num_rows[m]; i++) x ^= plain[kFTX_LDPC_Nm[m][i] - 1];
            ncheck += x;
        }
        if (ncheck == 0) return 0;
        if (iter > 0) {
            if (ncheck < nclast) ncnt = 0; else ncnt++;
            if (ncnt >= 5 && iter >= 10 && ncheck > 15) return ncheck;
        }
        if (ft4_tune.bail_it > 0 && iter >= ft4_tune.bail_it && ncheck >= ft4_tune.bail_nc) return ncheck;
        nclast = ncheck;
        for (int m = 0; m < FTX_LDPC_M; m++)
            for (int i = 0; i < kFTX_LDPC_Num_rows[m]; i++) {
                int n = kFTX_LDPC_Nm[m][i] - 1;
                toc[m][i] = th_(-(sum[n] - tov[n][c->mpos[m][i]]) / 2);
            }
        for (int m = 0; m < FTX_LDPC_M; m++) {
            int nr = kFTX_LDPC_Num_rows[m], small = 0;
            float all = 1.0f;
            for (int k = 0; k < nr; k++) { all *= toc[m][k]; if (toc[m][k] > -1e-6f && toc[m][k] < 1e-6f) small = 1; }
            for (int i = 0; i < nr; i++) {
                float t;
                if (!small) t = all / toc[m][i];
                else { t = 1.0f; for (int k = 0; k < nr; k++) if (k != i) t *= toc[m][k]; }
                int n = kFTX_LDPC_Nm[m][i] - 1;
                tov[n][c->mpos[m][i]] = -2 * ath_(t);
            }
        }
    }
    return nclast;
}

/* CRC-14 check of the 91 bits; on success msg->payload = the 77 message bits with the FT4 XOR sequence undone */
static int crc_ok(const uint8_t *bits174, ftx_message_t *msg)
{
    uint8_t a91[FTX_LDPC_K_BYTES];
    for (int i = 0; i < FTX_LDPC_K_BYTES; i++) a91[i] = 0;
    for (int i = 0; i < FTX_LDPC_K; i++) if (bits174[i]) a91[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
    uint16_t ce = ftx_extract_crc(a91);
    a91[9] &= 0xF8; a91[10] = 0;
    if (ce != ftx_compute_crc(a91, 96 - 14)) return 0;
    int z = 1;
    for (int i = 0; i < 10; i++) { if (a91[i]) z = 0; msg->payload[i] = a91[i] ^ kFT4_XOR_sequence[i]; }
    msg->hash = ce;
    return !z;
}

/* OSD: order 1 + pairs among the nt least reliable info bits; best codeword in cw, hard errors and distance.
 * Positions are sorted by reliability (descending, stable: LSD radix sort on the float bits); the weighted distance
 * of a candidate error pattern is summed from a table per byte position (built once per call), most reliable
 * bytes first, and abandoned as soon as it exceeds the best so far. */
static int osd(ctx_t *c, const float *llr, uint8_t *cw, int *nhard, float *dmin)
{
    uint8_t *perm = c->operm, *tmp = c->operm2, *piv = c->opiv;
    float *r = c->osr;
    float (*wt)[256] = c->u1.owt;
    uint32_t (*M)[NW] = c->omat, h[NW], m0[NW], cc[NW], mm[NW];
    STAT(osd);
    for (int i = 0; i < FTX_LDPC_N; i++) { r[i] = dm_fabsf(llr[i]); perm[i] = (uint8_t)i; }
    for (int sh = 0; sh < 32; sh += 8) {                         /* ascending on ~bits = descending on |llr| */
        uint16_t cnt[257];
        for (int i = 0; i <= 256; i++) cnt[i] = 0;
        for (int i = 0; i < FTX_LDPC_N; i++) { union { float f; uint32_t u; } v; v.f = r[perm[i]]; cnt[((~v.u >> sh) & 255u) + 1]++; }
        for (int i = 0; i < 256; i++) cnt[i + 1] = (uint16_t)(cnt[i + 1] + cnt[i]);
        for (int i = 0; i < FTX_LDPC_N; i++) { union { float f; uint32_t u; } v; v.f = r[perm[i]]; tmp[cnt[(~v.u >> sh) & 255u]++] = perm[i]; }
        { uint8_t *t = perm; perm = tmp; tmp = t; }
    }                                                            /* four passes: the result is back in c->operm */
    for (int j = 0; j < FTX_LDPC_K; j++) for (int w = 0; w < NW; w++) M[j][w] = 0;
    for (int i = 0; i < FTX_LDPC_N; i++) {
        const uint32_t *col = c->gc[perm[i]];
        for (int q = 0; q < 3; q++)
            for (uint32_t x = col[q]; x; x &= x - 1) { int j = q * 32 + __builtin_ctz(x); M[j][i >> 5] |= 1u << (i & 31); }
    }
    if (poll_w(c, 16)) return 0;
    for (int w = 0; w < NW; w++) h[w] = 0;
    for (int i = 0; i < FTX_LDPC_N; i++) if (llr[perm[i]] > 0) h[i >> 5] |= 1u << (i & 31);
    int k = 0;
    for (int col = 0; col < FTX_LDPC_N && k < FTX_LDPC_K; col++) {
        int w = col >> 5, pr = -1; uint32_t b = 1u << (col & 31);
        for (int row = k; row < FTX_LDPC_K; row++) if (M[row][w] & b) { pr = row; break; }
        if (pr < 0) continue;
        if (pr != k) for (int q = 0; q < NW; q++) { uint32_t t = M[k][q]; M[k][q] = M[pr][q]; M[pr][q] = t; }
        for (int row = 0; row < FTX_LDPC_K; row++)
            if (row != k && (M[row][w] & b)) for (int q = 0; q < NW; q++) M[row][q] ^= M[k][q];
        piv[k++] = (uint8_t)col;
        if ((k & 15) == 0 && poll_w(c, 8)) return 0;
    }
    if (k < FTX_LDPC_K) return 0;
    for (int w = 0; w < NW; w++) cc[w] = 0;
    for (int j = 0; j < FTX_LDPC_K; j++) if (h[piv[j] >> 5] >> (piv[j] & 31) & 1u) for (int q = 0; q < NW; q++) cc[q] ^= M[j][q];
    for (int q = 0; q < NW; q++) m0[q] = cc[q] ^ h[q];
    for (int b = 0; b < NOB; b++) {                              /* wt[b][v] = sum of the reliabilities of the bits set in v */
        float rp[8];
        for (int i = 0; i < 8; i++) rp[i] = 8 * b + i < FTX_LDPC_N ? r[perm[8 * b + i]] : 0.0f;
        wt[b][0] = 0.0f;
        for (int v = 1; v < 256; v++) wt[b][v] = wt[b][v & (v - 1)] + rp[__builtin_ctz((unsigned)v)];
    }
    if (poll_w(c, 14)) return 0;
#define DIST(v, out) do { float d_ = 0; for (int q_ = 0; q_ < NW - 1 && d_ < best; q_++) { const uint32_t x_ = (v)[q_]; \
        d_ += (wt[4 * q_][x_ & 255u] + wt[4 * q_ + 1][(x_ >> 8) & 255u]) + (wt[4 * q_ + 2][(x_ >> 16) & 255u] + wt[4 * q_ + 3][x_ >> 24]); } \
        if (d_ < best) { const uint32_t x_ = (v)[NW - 1]; d_ += wt[20][x_ & 255u] + wt[21][(x_ >> 8) & 255u]; } out = d_; } while (0)
    float best = 3.0e38f; DIST(m0, best);
    int b1 = -1, b2 = -1, nt = ft4_tune.osd_nt;
    if (nt > FTX_LDPC_K) nt = FTX_LDPC_K;
    for (int i = 0; i < FTX_LDPC_K; i++) {
        float d;
        for (int q = 0; q < NW; q++) mm[q] = m0[q] ^ M[i][q];
        DIST(mm, d);
        if (d < best) { best = d; b1 = i; b2 = -1; }
    }
    if (ft4_tune.osd >= 2)
        for (int i = FTX_LDPC_K - nt; i < FTX_LDPC_K; i++) {
            uint32_t mi[NW];
            if (poll_w(c, 2)) return 0;
            for (int q = 0; q < NW; q++) mi[q] = m0[q] ^ M[i][q];
            for (int j = i + 1; j < FTX_LDPC_K; j++) {
                float d;
                for (int q = 0; q < NW; q++) mm[q] = mi[q] ^ M[j][q];
                DIST(mm, d);
                if (d < best) { best = d; b1 = i; b2 = j; }
            }
        }
#undef DIST
    int nh = 0;
    for (int q = 0; q < NW; q++) {
        mm[q] = m0[q]; if (b1 >= 0) mm[q] ^= M[b1][q]; if (b2 >= 0) mm[q] ^= M[b2][q];
        cc[q] = mm[q] ^ h[q]; nh += __builtin_popcount(mm[q]);
    }
    for (int i = 0; i < FTX_LDPC_N; i++) cw[perm[i]] = (uint8_t)(cc[i >> 5] >> (i & 31) & 1u);
    *nhard = nh; *dmin = best;
    return 1;
}

static void normalize(float *v, float target_sd)
{
    float s = 0, s2 = 0;
    for (int i = 0; i < FTX_LDPC_N; i++) { s += v[i]; s2 += v[i] * v[i]; }
    float var = (s2 - s * s / FTX_LDPC_N) / FTX_LDPC_N;
    if (var <= 0) var = s2 / FTX_LDPC_N;
    if (var <= 0) return;
    float f = target_sd / dm_sqrtf(var);
    for (int i = 0; i < FTX_LDPC_N; i++) v[i] *= f;
}

/* ---- bit metrics from the slot correlations */
static inline int data_slot(int d) { return 5 + d + 4 * (d / 29); }
static const uint8_t invgray[4] = { 0, 1, 3, 2 };

/* ln I0(x), x >= 0 (series for small x, asymptotic expansion above) */
static inline float lni0(float x)
{
    if (x < 3.0f) { float q = 0.25f * x * x; return dm_fast_logf(1.0f + q * (1.0f + q * (0.25f + q * (1.0f / 36.0f + q * (1.0f / 576.0f))))); }
    return x - 0.5f * dm_fast_logf(DM_2PI * x) + 0.125f / x;
}

/* squared amplitudes of the coherent sums of the nb symbols in slots sl[] for all 4^nb tone sequences h
 * (symbol 0 in the top two bits of h) -> c->amp[h] */
static void block_amp2(ctx_t *c, const int *sl, int nb)
{
    float *amp = c->amp;
    if (nb == 4) {                                               /* pairs: (symbol 0, 1) + (symbol 2, 3) */
        float ur[16], ui[16], vr[16], vi[16];
        for (int a = 0; a < 16; a++) {
            ur[a] = c->csr[sl[0]][a >> 2] + c->csr[sl[1]][a & 3]; ui[a] = c->csi[sl[0]][a >> 2] + c->csi[sl[1]][a & 3];
            vr[a] = c->csr[sl[2]][a >> 2] + c->csr[sl[3]][a & 3]; vi[a] = c->csi[sl[2]][a >> 2] + c->csi[sl[3]][a & 3];
        }
        for (int a = 0; a < 16; a++) ds_norm2_off(vr, vi, ur[a], ui[a], amp + 16 * a, 16);
        return;
    }
    const int nh = 1 << (2 * nb);
    for (int h = 0; h < nh; h++) {
        float re = 0.0f, im = 0.0f;
        for (int j = 0; j < nb; j++) {
            int t = (h >> (2 * (nb - 1 - j))) & 3;
            re += c->csr[sl[j]][t]; im += c->csi[sl[j]][t];
        }
        amp[h] = re * re + im * im;
    }
}

/* LLRs of blocks of nbs consecutive data symbols, coherent sum over the block.  kappa > 0: exact noncoherent
 * sums, ln sum_h I0(kappa |S_h|) per bit value (kappa = 2 A / N); kappa <= 0: max-log of |S_h| */
static void make_llr(ctx_t *c, int nbs, float kappa, float *llr)
{
    float *amp = c->amp;
    for (int d0 = 0; d0 < NDATA; d0 += nbs) {
        int nb = NDATA - d0 < nbs ? NDATA - d0 : nbs;
        int nh = 1 << (2 * nb);
        int sl[4];
        for (int j = 0; j < nb; j++) sl[j] = data_slot(d0 + j);
        block_amp2(c, sl, nb);
        float amax = 0.0f;
        for (int h = 0; h < nh; h++) { amp[h] = dm_sqrtf(amp[h]); if (amp[h] > amax) amax = amp[h]; }
        if (kappa <= 0.0f) {
            float b1[8], b0[8];
            for (int q = 0; q < 2 * nb; q++) b1[q] = b0[q] = -1e30f;
            for (int h = 0; h < nh; h++)
                for (int j = 0; j < nb; j++) {
                    int t = (h >> (2 * (nb - 1 - j))) & 3, g = invgray[t];
                    float a = amp[h];
                    if (g & 2) { if (a > b1[2 * j]) b1[2 * j] = a; } else if (a > b0[2 * j]) b0[2 * j] = a;
                    if (g & 1) { if (a > b1[2 * j + 1]) b1[2 * j + 1] = a; } else if (a > b0[2 * j + 1]) b0[2 * j + 1] = a;
                }
            for (int q = 0; q < 2 * nb; q++) llr[2 * d0 + q] = b1[q] - b0[q];
        } else {
            /* e_h = I0(kappa a_h) / I0(kappa a_max); mg[j][t] = sum of e_h over the sequences with tone t in symbol j */
            float mg[4][4], wmax = lni0(kappa * amax);
            for (int j = 0; j < 4; j++) mg[j][0] = mg[j][1] = mg[j][2] = mg[j][3] = 0.0f;
            for (int h = 0; h < nh; h++) amp[h] = dm_fast_expf(lni0(kappa * amp[h]) - wmax);
            if (nb == 4) {
                float row[16], col[16];
                for (int b = 0; b < 16; b++) col[b] = 0.0f;
                for (int a = 0; a < 16; a++) {
                    const float *e = amp + 16 * a;
                    float s = 0.0f;
                    for (int b = 0; b < 16; b++) { s += e[b]; col[b] += e[b]; }
                    row[a] = s;
                }
                for (int a = 0; a < 16; a++) { mg[0][a >> 2] += row[a]; mg[1][a & 3] += row[a]; mg[2][a >> 2] += col[a]; mg[3][a & 3] += col[a]; }
            } else {
                for (int h = 0; h < nh; h++)
                    for (int j = 0; j < nb; j++) mg[j][(h >> (2 * (nb - 1 - j))) & 3] += amp[h];
            }
            for (int j = 0; j < nb; j++) {                       /* Gray: tone 0, 1, 2, 3 = bits 00, 01, 11, 10 */
                llr[2 * d0 + 2 * j] = dm_fast_logf((mg[j][2] + mg[j][3]) + 1e-30f) - dm_fast_logf((mg[j][0] + mg[j][1]) + 1e-30f);
                llr[2 * d0 + 2 * j + 1] = dm_fast_logf((mg[j][1] + mg[j][2]) + 1e-30f) - dm_fast_logf((mg[j][0] + mg[j][3]) + 1e-30f);
            }
        }
        if (nbs == 4 && (d0 & 4)) (void)poll_w(c, 12);
    }
    (void)poll_w(c, 2);
}

/* kappa = 2 A / N from the Costas symbols: coherent amplitude of the 16 sync correlations, noise power of the
 * other three tones */
static float sync_kappa(const ctx_t *c)
{
    float sr = 0.0f, si = 0.0f, pn = 0.0f;
    for (int g = 0; g < 4; g++)
        for (int k = 0; k < 4; k++) {
            int s = sync_slot0[g] + k, t = kFT4_Costas_pattern[g][k];
            sr += c->csr[s][t]; si += c->csi[s][t];
            for (int j = 0; j < 4; j++) if (j != t) pn += c->csr[s][j] * c->csr[s][j] + c->csi[s][j] * c->csi[s][j];
        }
    float A = dm_sqrtf(sr * sr + si * si) * (1.0f / 16.0f);
    pn *= 1.0f / 48.0f;
    if (pn < 1e-20f) pn = 1e-20f;
    return 2.0f * A / pn * ft4_tune.kscale;
}

/* ---- subtraction of a decoded signal from the residual */
static void sig_wave_params(ctx_t *c, const uint8_t *tones, int32_t t0, float f0, float *ar, float *ai, float *psi, int subtract)
{
    /* pass 1 (subtract == 0): complex amplitude and phase slope of the residual against the reference;
     * pass 2: subtract A e^{j psi q / 384} ref.  Reference: env(q) e^{j phi(q)}, phase from the GFSK frequency track. */
    const float fscale = 4294967296.0f / 8000.0f;
    uint32_t ph = 0;
    float accr[NSLOT], acci[NSLOT], en[NSLOT];
    if (!subtract) for (int k = 0; k < NSLOT; k++) accr[k] = acci[k] = en[k] = 0.0f;
    const float cr = *ar, ci = *ai;
    /* pass 2: the slope psi (rad per slot) as a phase increment per sample */
    const uint32_t dps = subtract ? (uint32_t)(int32_t)(*psi * (1.0f / (float)SPS) * (4294967296.0f * 0.15915494309f)) : 0u;
    for (int k = 0; k < NSLOT; k++) {
        (void)poll_w(c, 11);                                     /* keep-alive: the abort flag is sticky, callers act on it */
        float tk = (float)tones[k], tp = k > 0 ? (float)tones[k - 1] : 0.0f, tn = k < NSLOT - 1 ? (float)tones[k + 1] : 0.0f;
        const int ramp = k == 0 ? 1 : k == NSLOT - 1 ? 2 : 0;
        for (int r = 0; r < SPS; r++) {
            int32_t q = k * SPS + r, idx = t0 + q;
            float w, tt;
            if (r < SPS / 2) { w = c->wg[r]; tt = tk + (tp - tk) * w; }
            else { w = c->wg[SPS - 1 - r]; tt = tk + (tn - tk) * w; }
            float f = f0 + DF_HZ * tt;
            ph += (uint32_t)(int32_t)(f * fscale);
            if (idx < 0 || idx >= c->n) continue;
            float env = 1.0f;
            if (ramp == 1) { float s = dm_sinf(0.5f * DM_PI * ((float)r + 0.5f) / (float)SPS); env = s * s; }
            else if (ramp == 2) { float s = dm_sinf(0.5f * DM_PI * ((float)(SPS - 1 - r) + 0.5f) / (float)SPS); env = s * s; }
            float sn, cs;
            if (!subtract) {
                dm_fast_sincos_u32(ph, &sn, &cs);
                float x = c->resid[idx] * env;
                accr[k] += x * cs; acci[k] -= x * sn; en[k] += env * env;
            } else {
                dm_fast_sincos_u32(ph + dps * (uint32_t)q, &sn, &cs);      /* A e^{j psi q/384} e^{j phi} */
                c->resid[idx] -= env * (cr * cs - ci * sn);
            }
        }
    }
    if (subtract) return;
    /* amplitude per slot: a_k = 2 sum(x env e^{-j phi}) / sum(env^2); weights en */
    float pr = 0.0f, pim = 0.0f;
    float ak_r[NSLOT], ak_i[NSLOT];
    for (int k = 0; k < NSLOT; k++) {
        float e = en[k] > 1e-3f ? en[k] : 1e-3f;
        ak_r[k] = 2.0f * accr[k] / e; ak_i[k] = 2.0f * acci[k] / e;
    }
    for (int k = 1; k < NSLOT; k++) {
        float w = en[k] * en[k - 1];
        pr += w * (ak_r[k] * ak_r[k - 1] + ak_i[k] * ak_i[k - 1]);
        pim += w * (ak_i[k] * ak_r[k - 1] - ak_r[k] * ak_i[k - 1]);
    }
    float psi_slot = dm_atan2f(pim, pr);                          /* phase step per slot */
    float sr = 0.0f, si = 0.0f, sw = 0.0f;
    for (int k = 0; k < NSLOT; k++) {
        float a = -psi_slot * ((float)k + 0.5f), sn, cs;
        sn = dm_sinf(a); cs = dm_cosf(a);
        sr += en[k] * (ak_r[k] * cs - ak_i[k] * sn); si += en[k] * (ak_r[k] * sn + ak_i[k] * cs); sw += en[k];
    }
    *ar = sr / sw; *ai = si / sw; *psi = psi_slot;
}
static void subtract_sig(ctx_t *c, const uint8_t *tones, float f0, float t0f)
{
    int32_t t0 = (int32_t)(t0f + (t0f >= 0 ? 0.5f : -0.5f));
    float ar = 0, ai = 0, psi = 0;
    sig_wave_params(c, tones, t0, f0, &ar, &ai, &psi, 0);
#ifdef FT4_DEBUG
    double e0 = 0, e1 = 0;
    for (int i = t0; i < t0 + SPS * NSLOT && i < c->n; i++) if (i >= 0) e0 += (double)c->resid[i] * c->resid[i];
#endif
    sig_wave_params(c, tones, t0, f0, &ar, &ai, &psi, 1);
#ifdef FT4_DEBUG
    for (int i = t0; i < t0 + SPS * NSLOT && i < c->n; i++) if (i >= 0) e1 += (double)c->resid[i] * c->resid[i];
    DBG("  subtract: |A| %.4f psi %.5f rad/slot, energy %.3e -> %.3e (%.1f dB)\n", (double)dm_sqrtf(ar * ar + ai * ai), (double)psi, e0, e1, 10.0 * __builtin_log10(e1 / e0));
#endif
}


/* csr = cs0 derotated by e^{-j 2 pi df T s}: a residual frequency df of the baseband */
static void derotate(ctx_t *c, float df)
{
    float a = -DM_2PI * df * ((float)SPS / 8000.0f), sn = dm_sinf(a), cs = dm_cosf(a), cr = 1.0f, ci = 0.0f;
    for (int s = 0; s < NSLOT; s++) {
        for (int j = 0; j < 4; j++) {
            float xr = c->cs0r[s][j], xi = c->cs0i[s][j];
            c->csr[s][j] = xr * cr - xi * ci; c->csi[s][j] = xr * ci + xi * cr;
        }
        float t = cr * cs - ci * sn; ci = cr * sn + ci * cs; cr = t;
        if ((s & 31) == 31) { float m = 1.0f / dm_sqrtf(cr * cr + ci * ci); cr *= m; ci *= m; }
    }
}

/* sum over the 4-symbol data blocks of the best coherent amplitude (frequency / lobe selection) */
static float block_metric(ctx_t *c)
{
    float tot = 0.0f;
    for (int d0 = 0; d0 + 4 <= NDATA; d0 += 4) {
        int sl[4];
        for (int j = 0; j < 4; j++) sl[j] = data_slot(d0 + j);
        block_amp2(c, sl, 4);
        tot += dm_sqrtf(ds_max(c->amp, 256));
    }
    (void)poll_w(c, 8);
    return tot;
}

/* after a decode: residual frequency (Hz) from the phase advance of the known tones, multi-lag so that the
 * estimate stays unambiguous (lag 1, 4, 16, 64 slots) */
static float refine_freq(const ctx_t *c, const uint8_t *tones)
{
    float zr[NSLOT], zi[NSLOT], psi = 0.0f;
    for (int s = 0; s < NSLOT; s++) { zr[s] = c->csr[s][tones[s]]; zi[s] = c->csi[s][tones[s]]; }
    for (int L = 1; L <= 64; L *= 4) {
        float sr = 0.0f, si = 0.0f, a = -psi * (float)L, sn = dm_sinf(a), cs = dm_cosf(a);
        for (int s = 1; s + L < NSLOT - 1; s++) {
            float ur = zr[s + L] * zr[s] + zi[s + L] * zi[s], ui = zi[s + L] * zr[s] - zr[s + L] * zi[s];
            sr += ur * cs - ui * sn; si += ur * sn + ui * cs;
        }
        psi += dm_atan2f(si, sr) / (float)L;
    }
    return psi / (DM_2PI * ((float)SPS / 8000.0f));
}

/* ---- decode one candidate: lobe = rank of the frequency lobe being tried (0 = best block metric) */
static int try_decode(ctx_t *c, int lobe, ftx_message_t *msg, int *nerr_out)
{
    static const int sets[3] = { 4, 2, 1 };
    float kappa = ft4_tune.lse ? sync_kappa(c) : 0.0f;
    int have = 0;
    for (int s = 0; s < 3; s++) {                                /* BP: the 4-symbol set, then (best lobes only) 2 and 1 */
        if (!(ft4_tune.sets & (1 << s))) continue;
        if (s > 0 && lobe >= ft4_tune.bp_lobes && !(ft4_tune.osd && (ft4_tune.osd_sets & (1 << s)))) continue;
        make_llr(c, sets[s], kappa, c->llr[s]);
        normalize(c->llr[s], ft4_tune.scale);
        have |= 1 << s;
        if (s > 0 && lobe >= ft4_tune.bp_lobes) continue;
        if (poll_w(c, 4)) return 0;
        for (int i = 0; i < FTX_LDPC_N; i++) c->osave[i] = c->llr[s][i];
        if (bp(c, c->osave, ft4_tune.bp_iters, c->plain) == 0 && crc_ok(c->plain, msg)) { *nerr_out = 0; STAT(set_ok[s]); return 1; }
    }
    if (ft4_tune.osd) {
        for (int s = 0; s < 3; s++) {
            if (!(have & ft4_tune.osd_sets & (1 << s))) continue;
            if (poll_w(c, 4)) return 0;
            int nh = 0; float dm = 0.0f;
            if (!osd(c, c->llr[s], c->plain, &nh, &dm)) continue;
            if (nh > ft4_tune.nhmax) continue;
            if (crc_ok(c->plain, msg)) { *nerr_out = nh; c->osd_dbg_dm = dm; c->osd_dbg_nh = s; STAT(set_ok[s]); return 1; }
        }
    }
    return 0;
}

static int seen(const ctx_t *c, const ftx_message_t *m)
{
    for (int i = 0; i < c->nsig; i++) {
        int j = 0;
        while (j < FTX_PAYLOAD_LENGTH_BYTES && c->dec[i].payload[j] == m->payload[j]) j++;
        if (j == FTX_PAYLOAD_LENGTH_BYTES) return 1;
    }
    return 0;
}

/* returns 1 if a new message was decoded */
static int process_cand(ctx_t *c, const cand_t *cd)
{
    for (int i = 0; i < c->nsig; i++) {                          /* next to a decoded (subtracted) signal */
        float df = cd->f0 - c->sig[i].f0, dt = ((float)cd->t0 - c->sig[i].t0) * (1.0f / 8000.0f);
        if (df > -ft4_tune.skipf && df < ft4_tune.skipf && dt > -ft4_tune.skipt && dt < ft4_tune.skipt) return 0;
    }
    float f1, t1, R;
    STAT(cands);
    int ok = stage1(c, cd->f0, cd->t0, &f1, &t1, &R);
    DBG("CAND f %.1f t %d score %.1f -> f %.2f t %.1f R %.1f ok %d\n", (double)cd->f0, (int)cd->t0, (double)cd->score, (double)f1, (double)t1, (double)R, ok);
    if (ok <= 0) return 0;
    STAT(s1pass);
    /* stage 2: baseband at the refined time / frequency */
    int32_t t0i = (int32_t)(t1 + (t1 >= 0 ? 0.5f : -0.5f));
    if (stage2(c, f1, t0i)) return 0;
    /* sync quality: Costas symbols whose tone is the strongest of the four */
    int nsync = 0;
    for (int g = 0; g < 4; g++)
        for (int k = 0; k < 4; k++) {
            int s = sync_slot0[g] + k, t = kFT4_Costas_pattern[g][k], bestj = 0; float bp_ = -1.0f;
            for (int j = 0; j < 4; j++) { float p = c->csr[s][j] * c->csr[s][j] + c->csi[s][j] * c->csi[s][j]; if (p > bp_) { bp_ = p; bestj = j; } }
            nsync += bestj == t;
        }
    if (nsync < ft4_tune.nsync_min) { STAT(gated); STAT(nsync_fail[nsync]); return 0; }
    /* residual frequency from the phase steps between the Costas groups: unambiguous only within +-0.3 Hz; the
     * coherent phase of the 4 groups has grating lobes every 1 / (33 T) = 0.63 Hz, so several lobes are tried,
     * best coherent block metric first */
    for (int s = 0; s < NSLOT; s++) for (int j = 0; j < 4; j++) { c->cs0r[s][j] = c->csr[s][j]; c->cs0i[s][j] = c->csi[s][j]; }
    float gr[4], gi[4];
    for (int g = 0; g < 4; g++) {
        gr[g] = gi[g] = 0.0f;
        for (int k = 0; k < 4; k++) { int s = sync_slot0[g] + k, t = kFT4_Costas_pattern[g][k]; gr[g] += c->csr[s][t]; gi[g] += c->csi[s][t]; }
    }
    float pr = 0.0f, pim = 0.0f;
    for (int g = 0; g < 3; g++) {
        float w = dm_sqrtf((gr[g] * gr[g] + gi[g] * gi[g]) * (gr[g + 1] * gr[g + 1] + gi[g + 1] * gi[g + 1]));
        float ur = gr[g + 1] * gr[g] + gi[g + 1] * gi[g], ui = gi[g + 1] * gr[g] - gr[g + 1] * gi[g];
        float m = dm_sqrtf(ur * ur + ui * ui) + 1e-20f;
        pr += w * ur / m; pim += w * ui / m;
    }
    const float Tsl = (float)SPS / 8000.0f;
    float df0 = dm_atan2f(pim, pr) / (DM_2PI * 33.0f * Tsl);
    const float lobe = 1.0f / (33.0f * Tsl);
    float hyp[NLOBE], hm[NLOBE];
    int hord[NLOBE];
    for (int k = 0; k < NLOBE; k++) {
        hyp[k] = df0 + (float)(k - NLOBE / 2) * lobe;
        derotate(c, hyp[k]);
        hm[k] = block_metric(c);
        hord[k] = k;
    }
    for (int i = 1; i < NLOBE; i++) { int v = hord[i], j = i - 1; while (j >= 0 && hm[hord[j]] < hm[v]) { hord[j + 1] = hord[j]; j--; } hord[j + 1] = v; }
    ftx_message_t msg;
    int nerr = 0, got = 0, hsel = 0, lsel = 0;
    c->osd_dbg_dm = 0.0f; c->osd_dbg_nh = -1;
    for (int i = 0; i < ft4_tune.nlobe && !got; i++) {
        hsel = hord[i]; lsel = i;
        derotate(c, hyp[hsel]);
        got = try_decode(c, i, &msg, &nerr);
        if (c->aborted) return 0;
    }
    if (!got) { STAT(nsync_fail[nsync]); return 0; }
    if (seen(c, &msg) || c->nsig >= MAXSIG) return 0;
    uint8_t tones[NSLOT];
    ft4_encode(msg.payload, tones);
    float f0 = f1 + hyp[hsel] + refine_freq(c, tones);
    /* SNR: decoded tone power against the other three tones */
    float ps = 0.0f, pn = 0.0f;
    for (int s = 1; s < NSLOT - 1; s++) {
        for (int j = 0; j < 4; j++) {
            float p = c->csr[s][j] * c->csr[s][j] + c->csi[s][j] * c->csi[s][j];
            if (j == tones[s]) ps += p; else pn += p;
        }
    }
    ps /= (float)(NSLOT - 2); pn /= (float)(3 * (NSLOT - 2));
    float rho = (ps - pn) / (pn > 1e-20f ? pn : 1e-20f);
    float snr = -24.0f;
    if (rho > 0.0f) { snr = 10.0f * dm_log10f(rho * (FSB / (16.0f * 2500.0f))) + ft4_tune.snr_off; if (snr < -24.0f) snr = -24.0f; }
    /* OSD results (nerr > 0 hard errors against the metrics) must look like a signal: a floor on the SNR estimate, and
     * for a large distance a minimum sync strength and SNR (false decodes of noise sit there; measured on 24000 noise
     * periods, 13 false: gate removes 12 of them at the cost of ~1 % of the decodes near threshold) */
    if (nerr > 0 && snr < ft4_tune.snr_min) return 0;
    if (nerr >= ft4_tune.gate_nh && (R < ft4_tune.gate_r || snr < ft4_tune.gate_snr)) return 0;
    char text[FTX_MAX_MESSAGE_LENGTH + 4];
    ftx_message_offsets_t offs;
    text[0] = 0;
    c->dec[c->nsig] = msg;
    if (ftx_message_decode(&msg, &hash_if, text, &offs) != FTX_MESSAGE_RC_OK || !text[0]) return 0;
    c->sig[c->nsig].f0 = f0; c->sig[c->nsig].t0 = t1;
    c->nsig++;
    STAT(dec); STAT(nsync_ok[nsync]); STAT(lobe_ok[lsel]);
#ifdef FT4_TUNABLE
    if (nerr > 0) ft4_stat.dec_osd++;
#endif
    (void)lsel;
    if (c->nout < c->maxout) {
        ft4_result_t *r = &c->out[c->nout++];
        hcpy(r->msg, text, (int)sizeof r->msg);
        r->freq_hz = f0;
        r->dt_s = t1 / 8000.0f - c->nom;
        r->snr_db = snr;
        int q = 100 - (nerr * 100) / FTX_LDPC_N;
        r->quality = q < 0 ? 0 : q > 100 ? 100 : q;
    }
    DBG("  DECODED '%s' f %.2f t %.1f snr %.1f nerr %d R %.1f dm %.1f set %d nsync %d lobe %d\n", text, (double)f0, (double)t1, (double)snr, nerr, (double)R, (double)c->osd_dbg_dm, c->osd_dbg_nh, nsync, lsel);
    subtract_sig(c, tones, f0, t1);
    return 1;
}

/* ---- set-up */
static void init_tables(ctx_t *c)
{
    digi_fft_init(&c->f128, NSUB, c->ftab);
    for (int i = 0; i < NFFT; i++) {                              /* Hann over the frame, FFT scale 2 / NFFT */
        double s, co;
        dm_sincos(6.283185307179586 * (double)i / (double)NFFT, &s, &co);
        c->win[i] = (float)(0.5 * (2.0 / (double)NFFT) * (1.0 - co));
        if (i < NHALF) { c->ut[2 * i] = (float)co; c->ut[2 * i + 1] = (float)-s; }
    }
    { float v = 1e-12f; const float r = 1.12201845f; for (int i = 0; i < 256; i++) { c->lin[i] = v; v *= r; } }
    /* decimation FIR: Kaiser-windowed sinc, cutoff (-6 dB) 165 Hz, unit DC gain */
    {
        const double fc = 165.0 / 8000.0, beta = 5.5;
        double sum = 0.0, w[NTAP];
        for (int h = 0; h < NTAP; h++) {
            double x = (double)(h - NTAP / 2), s, co;
            double sinc = x == 0.0 ? 2.0 * fc : 0.0;
            if (x != 0.0) { dm_sincos(6.283185307179586 * fc * x, &s, &co); sinc = s / (3.141592653589793 * x); }
            double r = x / (double)(NTAP / 2);
            double kw = (double)dm_i0f(5.5f * dm_sqrtf((float)(1.0 - r * r))) / (double)dm_i0f((float)beta);
            w[h] = sinc * kw; sum += w[h];
        }
        for (int h = 0; h < NTAP; h++) c->fir[h] = (float)(w[h] / sum);
    }
    for (int j = 0; j < 4; j++)
        for (int m = 0; m < SPB; m++) {
            double s, co;
            dm_sincos(-6.283185307179586 * ((double)j - 1.5) * ((double)m + 0.5) / (double)SPB, &s, &co);   /* sample m is the centre of its cell */
            c->rr[j][m] = (float)co; c->ri[j][m] = (float)s;
        }
    /* stage 1: frequency rotation per quarter symbol, and the tone phase from quarter to quarter */
    for (int d = 0; d < NDF; d++)
        for (int k = 0; k < 4; k++)
            for (int q = 0; q < 4; q++) {
                double dfq = ((double)d - (double)(NDF / 2)) * 0.5, s, co;
                dm_sincos(-6.283185307179586 * dfq * (double)(SPB * k + 4 * q) * ((double)DEC / 8000.0), &s, &co);
                c->er[d][4 * k + q] = (float)(k & 1 ? -co : co); c->ei[d][4 * k + q] = (float)(k & 1 ? -s : s);
            }
    for (int j = 0; j < 4; j++)
        for (int q = 0; q < 4; q++) {
            double s, co;
            dm_sincos(-6.283185307179586 * ((double)j - 1.5) * (double)(4 * q) / (double)SPB, &s, &co);
            c->rhor[j][q] = (float)co; c->rhoi[j][q] = (float)s;
        }
    for (int r = 0; r < SPS / 2; r++) {                           /* GFSK (BT 1) transition weight, as the modulator */
        float fr = ((float)r + 0.5f) / (float)SPS;
        c->wg[r] = 0.5f * (1.0f - dm_erff(5.336446f * fr));
    }
    tables_init(c);
}

/* a candidate that failed before is worth another try only if a signal was subtracted near it since */
static int repeat_of_failed(ctx_t *c, const cand_t *cd, int *slot)
{
    *slot = -1;
    for (int k = 0; k < c->nfail; k++)
        if (c->fail[k].f0 == cd->f0 && c->fail[k].t0 == cd->t0) {
            *slot = k;
            for (int i = c->fail[k].nsig; i < c->nsig; i++) {
                float df = c->sig[i].f0 - cd->f0;
                if (df > -REDO_HZ && df < REDO_HZ) return 0;
            }
            return 1;
        }
    return 0;
}

int ft4_decode(const dsrc_t *src, float f_lo, float f_hi, float nominal_start_s,
               ft4_result_t *out, int maxout, void *work, uint32_t work_len, int (*should_abort)(void),
               ft8_state_t *st)
{
    if (!src || !src->read || !out || maxout <= 0 || !work || ((uintptr_t)work & 7u) || src->fs != FT4_FS) return FT4_ERR_ARGS;
    uint32_t len = src->len < FT4_MAXN ? src->len : FT4_MAXN;
    if (work_len < ft4_work_need(len)) return FT4_ERR_ARGS;
    if (len < 16000u) return 0;
    if (!(f_hi > f_lo)) { f_lo = 200.0f; f_hi = 3000.0f; }
    uintptr_t p = (uintptr_t)work;
    ctx_t *c = (ctx_t *)p;                                        p = al8(p + sizeof(ctx_t));
    { uint8_t *z = (uint8_t *)c; for (uint32_t i = 0; i < sizeof *c; i++) z[i] = 0; }
    c->resid = (float *)p;                                        p = al8(p + 4u * len);
    c->wf = (uint8_t *)p;
    c->src = src; c->ab = should_abort; c->out = out; c->maxout = maxout; c->nom = nominal_start_s;
    c->n = (int)len; c->f_lo = f_lo; c->f_hi = f_hi;
    c->B = (int32_t)(nominal_start_s * 8000.0f + (nominal_start_s >= 0 ? 0.5f : -0.5f));
    c->W0 = c->B - HOP - HOP * QT;
    /* waterfall columns: bins of 10.4167 Hz covering tone 0 in [f_lo, f_hi] and tone 3 above it */
    {
        const float hb = 8000.0f / (float)NFFT;
        int lo = (int)(f_lo / hb) - 1, hi = (int)(f_hi / hb) + 9;
        if (lo < 1) lo = 1;
        if (hi > NHALF - 2) hi = NHALF - 2;
        if (hi - lo + 1 > NBMAX) hi = lo + NBMAX - 1;
        if (hi - lo < 16) return FT4_ERR_ARGS;
        c->h_lo = lo; c->nb = hi - lo + 1;
    }
    init_tables(c);
    for (uint32_t pos = 0; pos < len; ) {                         /* the capture, as floats */
        uint32_t k = len - pos < 4096u ? len - pos : 4096u;
        int r = src->read(src->ctx, pos, c->resid + pos, k);
        if (r < 0) return FT4_ERR_IO;
        for (uint32_t i = (uint32_t)r; i < k; i++) c->resid[pos + i] = 0.0f;
        pos += k;
        if (poll_w(c, 20)) return FT4_ERR_ABORT;
    }
    cur_st = st;
    if (st) for (int i = 0; i < FT8_HASH_SLOTS; i++) if (st->e[i].used && st->e[i].age < 0xFFFF) st->e[i].age++;
    for (int pass = 0; pass < MAXPASS && !c->aborted; pass++) {
        build_wf(c);
        if (c->aborted) break;
        baseline(c);
        int pa = 0;
        int nc = find_cands(c, &pa);
        if (pa) break;
        DBG("pass %d: %d candidates\n", pass, nc);
        int before = c->nsig;
        for (int i = 0; i < nc && !c->aborted; i++) {
            if (poll_w(c, 2)) break;
            cand_t cd = c->cand[i];
            int slot = -1;
            if (ft4_tune.norepeat && repeat_of_failed(c, &cd, &slot)) { STAT(repeats); continue; }
            if (!process_cand(c, &cd) && !c->aborted) {
                if (slot < 0 && c->nfail < NFAIL) slot = c->nfail++;
                if (slot >= 0) { c->fail[slot].f0 = cd.f0; c->fail[slot].t0 = cd.t0; c->fail[slot].nsig = c->nsig; }
            }
        }
        if (c->nsig == before) break;
    }
    cur_st = 0;
    int ab = c->aborted;
    int n = c->nout;
    if (ab && n == 0) return FT4_ERR_ABORT;
    return n;
}

_Static_assert(((sizeof(ctx_t) + 7u) & ~7u) + ((4u * 52800u + 7u) & ~7u) + (((uint32_t)NFR * NBMAX + 7u) & ~7u) + 64u <= FT4_WORK_BYTES, "FT4_WORK_BYTES in ft4dec.h is too small");
