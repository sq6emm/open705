/* SPDX-License-Identifier: MIT
 * ft8dec.c - FT8 decoder for the IC-705 ICAP digi app (see ft8dec.h).
 *
 * Per call (one 15 s period, audio streamed from the SD capture through dsrc_t):
 *   1. Waterfall like ft8_lib's monitor.c (Hann over 2 symbols, 2x time and 2x frequency oversampling, uint8
 *      magnitudes in 0.5 dB steps) - in the caller's work area, only for the requested band, with an own
 *      mixed-radix FFT (2^a x odd, 2560 = 512 x 5 at 8 kHz) driven by one quarter-wave table; a band that does
 *      not fit is done in several passes over the file.
 *   2. Costas sync search (ft8_lib's ftx_find_candidates, copied with an abort poll) -> per candidate: hard-sync
 *      check, LLRs from the waterfall, BP (ft8_lib's bp_decode + WSJT-X early stop), OSD (order 1 + pairs of the
 *      60 least reliable info bits), CRC-14; if that fails, once more with the tone powers interpolated towards
 *      the true time / frequency (parabola on the Costas tones).
 *   3. Like WSJT-X: decoded signals are subtracted from the audio and the search is repeated (3 passes).  The
 *      subtraction streams the file again: each signal's GFSK reference (BT 2) is correlated symbol by symbol,
 *      the complex amplitude is interpolated between symbol centres and the signal is removed; the residual
 *      feeds the new waterfall directly (no extra file, 1.5 symbols of lag).  After a subtraction only the
 *      bins next to the newly removed signals are searched.
 *   4. DT / frequency from the candidate grid refined by parabolic interpolation (time calibrated); SNR in
 *      2500 Hz from the decoded tone power over a WSJT-X-style noise baseline (low percentile of the period's
 *      average spectrum).
 * Duplicates (same 77-bit payload) are dropped within the call.  Callsign hashes are kept in the caller's
 * ft8_state_t across periods.  should_abort is polled every few ms of A9 CPU (max ~0.6 ms apart on x86).
 * All buffers are in `work` (peak ~232 KB for 200..3000 Hz and a 14.6 s capture at 8 kHz; ft8_work_peak()),
 * except a few KB of stack (BP / OSD / LLR arrays).  ARM and x86 builds decode bit-identically.
 */
#include "ft8dec.h"
#include "ft8/decode.h"
#include "ft8/encode.h"
#include "ft8/message.h"
#include "ft8/constants.h"
#include "ft8/crc.h"

#define TOSR        2          /* time subdivisions per symbol */
#define FOSR        2          /* frequency subdivisions per 6.25 Hz */
#define MAX_SIG     64         /* distinct messages per period */
#define MAX_BLOCKS  93         /* 15 s / 0.16 s */
#define NSYM        FT8_NN     /* 79 */

/* decoder knobs (fixed in the app; the host test driver may override them: test/ft8_host.c, FT8T=...) */
typedef struct { int llr, max_cand, min_score, ldpc_iters, osd, osd_nt, nhmax, passes, nsync_min; float scale, dmax, snr_off; int pct, skip, osd_min, near, interp; } ft8_tune_t;
ft8_tune_t ft8_tune = { 2, 300, 8, 25, 2, 60, 36, 3, 7, 4.9f, 1e9f, -26.0f, 10, 2, 0, 1, 1 };

/* digi: ---- knobs of the fine stage, one set per profile (ft8dec.h FT8_PROF_*; table out/digi/ft8_tradeoff.txt).
 * The legacy profile does not use them (it runs the code above/below unchanged with ft8_tune). */
#include "digi_math.h"                                       /* digi: dm_logf / dm_expf for the metrics */
#include "digi.h"                                            /* digi: shared radix-4 / NEON FFT (digi_fft) for the waterfall */
typedef struct {
    int   max_cand, min_score, passes;   /* waterfall search: heap size, ft8_lib score floor, search rounds */
    int   wfbp;                          /* 1: try BP on the waterfall metrics first (cheap for clear signals) */
    int   fine_max;                      /* candidates per round that may enter the fine stage */
    float rmin;                          /* fine sync gate: Costas power / mean power of the other tones */
    int   nsync_min;                     /* fine sync gate: Costas symbols that are the strongest tone (of 21) */
    int   met;                           /* 0 amplitude max-log (WSJT-X), 1 ln I0 max-log, 2 ln sum I0 */
    float scale;                         /* met 0: LLR standard deviation after normalising; met 1/2: factor on kappa */
    int   sets;                          /* metric sets for BP: bit 0 one symbol, 1 two, 2 three coherent, 3 one normalised */
    int   iters;                         /* BP iterations */
    int   osd_sets;                      /* metric sets that go to OSD when BP failed (0 = no OSD) */
    int   osd_ord, osd_nt;               /* OSD order (1, 2) and the number of least reliable info bits paired */
    float osd_rmin;                      /* OSD only for candidates with at least this sync ratio */
    float g_plain, g_odd, g_known;       /* OSD acceptance: largest distance score per plausibility class */
    int   ap_sets;                       /* a-priori passes use these metric sets (when calls are configured) */
    float g_ap;                          /* acceptance of a-priori OSD results */
    int   fcoh;                          /* 1: frequency refined with coherent Costas groups */
} ft8_knobs_t;
ft8_knobs_t ft8_knobs[FT8_NPROF] = {
    /* cand score pass wfbp fmax rmin  nsync met scale sets iters osd  ord nt  ormin g_plain g_odd g_known ap  g_ap */
    {  300, 8,    3,   1,   60,  2.6f, 9,    0,  3.8f,  7,  25,   6,   2,  60, 2.6f, 1.0f,   0.84f, 1.12f, 6,  0.8f, 1 },   /* default */
    {  300, 8,    3,   1,   0,   0,    0,    0,  0,     0,  25,   0,   0,  0,  0,    0,      0,    0,      0,  0,    0 },   /* legacy (unused) */
    {  300, 8,    3,   1,   40,  2.6f, 9,    0,  3.8f,  7,  25,   0,   2,  60, 2.6f, 1.0f,   0.84f, 1.12f, 6,  0.8f, 1 },   /* fast: no OSD */
    {  300, 8,    3,   1,   120, 2.4f, 8,    0,  3.8f,  7,  30,   7,   2,  91, 2.4f, 1.0f,   0.84f, 1.12f, 6,  0.8f, 1 },   /* deep */
};
#ifndef LAB                                                  /* digi: test-only instrumentation, see test/ft8_lab.c */
#define LAB(ev, a, b, x, y, p) ((void)0)
#endif

#ifdef FT8_DEBUG
#include <stdio.h>
#define DBG(...) fprintf(stderr, __VA_ARGS__)
#else
#define DBG(...) ((void)0)
#endif

static uint32_t peak;
uint32_t ft8_work_peak(void) { return peak; }

/* ---- callsign hash table (ftx_callsign_hash_interface_t has no context pointer: the table of the current call) */
static ft8_state_t *cur_st;
static int h_ro;                                             /* digi: 1 = h_save is a no-op */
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
    if (!cur_st || h_ro) return;                             /* digi: h_ro = marginal decodes do not enter the table */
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

/* ---- helpers */
static uintptr_t al8(uintptr_t p) { return (p + 7u) & ~(uintptr_t)7u; }
static void zero(void *p, uint32_t n) { uint8_t *q = p; while (n--) *q++ = 0; }
static float mx(float a, float b) { return a > b ? a : b; }

/* GFSK (BT = 2) frequency step: S(d) = (1 + erf(pi*sqrt(2/ln2)*2*d)) / 2, d = j/128 symbol from the boundary */
static const float gstep[33] = {
    0.5000000f, 0.5469344f, 0.5932215f, 0.6382405f, 0.6814223f, 0.7222704f, 0.7603782f, 0.7954389f, 0.8272514f,
    0.8557185f, 0.8808406f, 0.9027049f, 0.9214715f, 0.9373570f, 0.9506183f, 0.9615363f, 0.9704009f, 0.9774992f,
    0.9831046f, 0.9874701f, 0.9908230f, 0.9933627f, 0.9952600f, 0.9966577f, 0.9976732f, 0.9984008f, 0.9989150f,
    0.9992733f, 0.9995196f, 0.9996865f, 0.9997981f, 0.9998717f, 0.9999195f };

typedef struct {                 /* a decoded signal (kept for the subtraction passes) */
    float f0;                    /* tone 0, Hz */
    int32_t t0;                  /* first sample of symbol 0 (src index) */
    uint8_t tones[NSYM];
    uint8_t pad;
} sig_t;

typedef struct {                 /* per signal while streaming */
    uint32_t phc, phs;           /* reference phase at the correlation / subtraction sample */
    float cr[4], ci[4];          /* symbol correlations, ring by symbol index & 3 */
    float pr, pi;                /* sum c[k] conj(c[k-1]) -> frequency correction */
    int started_c, started_s;    /* reference phase initialised (a signal may start before the stream) */
} sst_t;
#define STAB 512                 /* reference oscillator sine table (linear interpolation: error < 2e-5) */

typedef struct {
    const dsrc_t *src;
    int (*ab)(void);
    int aborted;
    int fs, block, sub, nfft, N, P, m, nblk;
    int32_t s0;                  /* sample index of the waterfall origin (may be < 0: zeros) */
    float nom, df;
    const float *qs;             /* quarter-wave sine table of nfft points: qs[j] = sin(2 pi j / nfft), j <= nfft/4 */
    float lin[256], amp[256];    /* uint8 waterfall value -> linear power / amplitude */
    float sn[STAB + STAB / 4 + 1]; /* sin(2 pi i / STAB), with a quarter extra for cos */
    uint8_t gidx[1920];          /* sample within symbol -> 1/128 symbol units (block <= 1920) */
    uint32_t gc[FTX_LDPC_N][3];  /* systematic generator by columns (OSD) */
    uint8_t mpos[FTX_LDPC_M][7]; /* BP: for check m, edge i: which of bit Nm[m][i]'s 3 checks it is */
    uint32_t (*w)[6];            /* OSD scratch [FTX_LDPC_K][6] (in the scratch area, after the candidates) */
#ifdef FT8_ARENA_SCRATCH
    struct ft8_scratch *sc;      /* bp/osd/bp_osd working arrays, in the app arena (not .bss) - see FT8_ARENA_SCRATCH */
#endif
    ftx_message_t dec[MAX_SIG];  /* payloads already decoded */
    sig_t sig[MAX_SIG];
    int nsig;
    const float *base;           /* mean noise power per bin, current band pass */
    ft8_result_t *out; int maxout, nout;
    /* digi: fine stage / profiles */
    int osd_ord, osd_nt;         /* digi: OSD depth of this call (ft8_tune or the profile) */
    float osd_d2;                /* digi: distance of the second best codeword of the last osd() */
    int16_t *pcm;                /* digi: writable capture (0: legacy) */
    struct fine_ws *fw;          /* digi: fine-stage work space (0: legacy) */
    ft8_knobs_t k;               /* digi: knobs of the profile */
    int nap;                     /* digi: a-priori patterns in fw->ap */
    float conf[MAX_SIG];         /* digi: OSD distance score of each decode (0 = BP) */
    digi_fft_t fplan;            /* digi: shared FFT plan of P points (n = 0: P > 256, the radix-2 cfft_p is used) */
    float ftab[256];             /* digi: its table */
} ctx_t;

static int poll(ctx_t *c)
{
    if (!c->aborted && c->ab && c->ab()) c->aborted = 1;
    return c->aborted;
}

/* cos/sin of 2 pi j / nfft, 0 <= j < nfft */
static void tsc(const ctx_t *c, int j, float *co, float *si)
{
    int q = c->nfft >> 2;
    if (j < q)          { *si =  c->qs[j];             *co =  c->qs[q - j]; }
    else if (j < 2 * q) { *si =  c->qs[2 * q - j];     *co = -c->qs[j - q]; }
    else if (j < 3 * q) { *si = -c->qs[j - 2 * q];     *co = -c->qs[3 * q - j]; }
    else                { *si = -c->qs[4 * q - j];     *co =  c->qs[j - 3 * q]; }
}
/* cos/sin of a 32-bit phase (2^32 = 2 pi): STAB-entry table, linear interpolation */
static inline void psc(const ctx_t *c, uint32_t ph, float *co, float *si)
{
    uint32_t j = ph >> 23;
    float fr = (float)(ph & 0x7FFFFFu) * (1.0f / 8388608.0f);
    const float *t = c->sn + j;
    *si = t[0] + (t[1] - t[0]) * fr;
    *co = t[STAB / 4] + (t[STAB / 4 + 1] - t[STAB / 4]) * fr;
}

/* ---- FFT: X[k] = sum x[n] e^{-2 pi i k n / nfft} of nfft real samples, via an N = nfft/2 point complex FFT,
 * N = P * m (P = 2^a, m odd): m radix-2 FFTs of P points + an m-point DFT.  z, y: N complex each. */
static void cfft_p(const ctx_t *c, float *s, int P)          /* in place, radix 2 */
{
    for (int i = 1, j = 0; i < P; i++) {
        int bit = P >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float tr = s[2 * i], ti = s[2 * i + 1]; s[2 * i] = s[2 * j]; s[2 * i + 1] = s[2 * j + 1]; s[2 * j] = tr; s[2 * j + 1] = ti; }
    }
    for (int len = 2; len <= P; len <<= 1) {
        int h = len >> 1, st = c->nfft / len;
        for (int k = 0; k < h; k++) {
            float wr, wi;
            tsc(c, k * st, &wr, &wi); wi = -wi;              /* e^{-2 pi i k / len} */
            for (int i = k; i < P; i += len) {
                float *a = s + 2 * i, *b = s + 2 * (i + h);
                float tr = b[0] * wr - b[1] * wi, ti = b[0] * wi + b[1] * wr;
                b[0] = a[0] - tr; b[1] = a[1] - ti; a[0] += tr; a[1] += ti;
            }
        }
    }
}
static void rfft(const ctx_t *c, float *z, float *y)          /* z: windowed input as N complex -> Z in z */
{
    int N = c->N, P = c->P, m = c->m;
    for (int r = 0; r < m; r++)
        for (int q = 0; q < P; q++) { y[2 * (r * P + q)] = z[2 * (q * m + r)]; y[2 * (r * P + q) + 1] = z[2 * (q * m + r) + 1]; }
    if (c->fplan.n == (uint32_t)P) { for (int r = 0; r < m; r++) digi_fft(&c->fplan, y + 2 * r * P); }   /* digi: shared FFT */
    else for (int r = 0; r < m; r++) cfft_p(c, y + 2 * r * P, P);
    if (m == 1) { for (int i = 0; i < 2 * N; i++) z[i] = y[i]; return; }
    float wr[16], wi[16], dr[16], di[16];                   /* W^(r k) by rotation, re-synced from the table */
    for (int r = 1; r < m; r++) { tsc(c, 2 * r, &dr[r], &di[r]); di[r] = -di[r]; }
    for (int k = 0; k < N; k++) {
        int kq = k & (P - 1);
        if (!(k & 63))
            for (int r = 1; r < m; r++) { tsc(c, (int)((2u * (uint32_t)r * (uint32_t)k) % (uint32_t)c->nfft), &wr[r], &wi[r]); wi[r] = -wi[r]; }
        float sr = y[2 * kq], si = y[2 * kq + 1];
        for (int r = 1; r < m; r++) {
            const float *v = y + 2 * (r * P + kq);
            sr += v[0] * wr[r] - v[1] * wi[r]; si += v[0] * wi[r] + v[1] * wr[r];
            float t = wr[r] * dr[r] - wi[r] * di[r]; wi[r] = wr[r] * di[r] + wi[r] * dr[r]; wr[r] = t;
        }
        z[2 * k] = sr; z[2 * k + 1] = si;
    }
}
static float rpow(const ctx_t *c, const float *Z, int k)      /* |X[k]|^2 from the packed complex FFT, 0 < k < N */
{
    int N = c->N, k2 = N - k;
    float ar = Z[2 * k], ai = Z[2 * k + 1], br = Z[2 * k2], bi = -Z[2 * k2 + 1];
    float er = 0.5f * (ar + br), ei = 0.5f * (ai + bi);
    float dr = 0.5f * (ar - br), di = 0.5f * (ai - bi);       /* O = (Zk - conj Z(N-k)) / 2i = (di, -dr) */
    float orr = di, oi = -dr, wr, wi;
    tsc(c, k, &wr, &wi); wi = -wi;
    float xr = er + orr * wr - oi * wi, xi = ei + orr * wi + oi * wr;
    return xr * xr + xi * xi;
}

/* ---- streaming: read the audio, subtract the known signals (lag), build the waterfall of the residual */
#define GZ 24                    /* GFSK transition zone, 1/128 symbol each side (1 - gstep[24] = 0.002) */
/* phase increment (2^32 / fs units) for symbol k at 1/128-symbol position d */
static uint32_t ph_inc(const ctx_t *c, const sig_t *s, int k, int d, float fscale)
{
    float t = (float)s->tones[k];
    if (d < GZ) { int p = k > 0 ? s->tones[k - 1] : s->tones[0]; t += ((float)p - t) * (1.0f - gstep[d]); }
    else if (d >= 128 - GZ) { int nx = k < NSYM - 1 ? s->tones[k + 1] : s->tones[NSYM - 1]; t += ((float)nx - t) * (1.0f - gstep[128 - d]); }
    return (uint32_t)(int32_t)((s->f0 + c->df * t) * fscale);
}

/* reference phase at sample u of the signal (phase 0 at u = 0) */
static uint32_t ph_at(const ctx_t *c, const sig_t *s, int32_t u, float fscale)
{
    uint32_t ph = 0;
    for (int32_t v = 0; v < u && v < NSYM * c->block; v++) {
        int ks = v / c->block, d = c->gidx[v - ks * c->block];
        ph += ph_inc(c, s, ks, d, fscale);
    }
    return ph;
}

static uint32_t stream_bytes(const ctx_t *c, int nsub)
{
    return (uint32_t)(sizeof(float) * (uint32_t)(3 * c->nfft + 4 * c->sub) + sizeof(sst_t) * (uint32_t)(nsub + 1) + 48);
}

/* correlate (input chunk) or subtract (output chunk, lagged) one signal over samples [a, a+n) of the stream;
 * x: the chunk's samples (ring slots for subtraction: x[j] is at ring index (ri0 + j) mod RL) */
static void sig_corr(const ctx_t *c, const sig_t *s, sst_t *t, int32_t a, const float *x, int n, float fscale)
{
    const int block = c->block;
    int32_t u = a - s->t0;
    int j = 0;
    if (u < 0) { j = -u; u = 0; }
    if (u >= NSYM * block || j >= n) return;
    int ks = u / block, wi = u - ks * block;
    if (!t->started_c) { t->started_c = 1; t->phc = ph_at(c, s, u, fscale); }
    uint32_t flat = ph_inc(c, s, ks, 64, fscale), ph = t->phc;
    float co = 0, si = 0, fc = 1, fsn = 0;
    int rot = 0;                                             /* in the flat part: rotate instead of table lookups */
    psc(c, flat, &fc, &fsn);
    for (; j < n; j++) {
        if (wi == 0) {
            int q = ks & 3; t->cr[q] = t->ci[q] = 0.0f;
            flat = ph_inc(c, s, ks, 64, fscale); psc(c, flat, &fc, &fsn);
        }
        int d = c->gidx[wi], tz = d < GZ || d >= 128 - GZ;
        if (tz || !rot) { psc(c, ph, &co, &si); rot = !tz; }
        else { float t2 = co * fc - si * fsn; si = si * fc + co * fsn; co = t2; }
        t->cr[ks & 3] += x[j] * co; t->ci[ks & 3] -= x[j] * si;
        ph += tz ? ph_inc(c, s, ks, d, fscale) : flat;
        if (++wi == block) {
            if (ks > 0) {                                    /* symbol ks complete: phase step vs ks-1 */
                int qa = ks & 3, qb = (ks - 1) & 3;
                t->pr += t->cr[qa] * t->cr[qb] + t->ci[qa] * t->ci[qb];
                t->pi += t->ci[qa] * t->cr[qb] - t->cr[qa] * t->ci[qb];
            }
            wi = 0;
            if (++ks == NSYM) break;
        }
    }
    t->phc = ph;
}
static void sig_sub(const ctx_t *c, const sig_t *s, sst_t *t, int32_t a, float *ring, int ri0, int RL, int n, float fscale)
{
    const int block = c->block, half = block / 2;
    const float ab = 2.0f / (float)block, inv = 1.0f / (float)block;
    int32_t u = a - s->t0;
    int j = 0;
    if (u < 0) { j = -u; u = 0; }
    if (u >= NSYM * block || j >= n) return;
    int ks = u / block, wi = u - ks * block, ri = ri0 + j;
    if (ri >= RL) ri -= RL;
    if (!t->started_s) { t->started_s = 1; t->phs = ph_at(c, s, u, fscale); }
    uint32_t flat = ph_inc(c, s, ks, 64, fscale), ph = t->phs;
    float co = 0, si = 0, fc = 1, fsn = 0;
    int rot = 0;
    psc(c, flat, &fc, &fsn);
    float ar = 0, ai = 0, dar = 0, dai = 0;
    int seg = 1;                                             /* (re)start the amplitude ramp */
    for (; j < n; j++) {
        if (wi == 0) { flat = ph_inc(c, s, ks, 64, fscale); psc(c, flat, &fc, &fsn); }
        if (seg || wi == 0 || wi == half) {                  /* amplitude: linear between symbol centres */
            int k0, k1; float w;
            if (wi < half) { k0 = ks > 0 ? ks - 1 : 0; k1 = ks; w = ks > 0 ? (float)(wi + half) * inv : 1.0f; }
            else { k0 = ks; k1 = ks < NSYM - 1 ? ks + 1 : ks; w = ks < NSYM - 1 ? (float)(wi - half) * inv : 0.0f; }
            float dr = t->cr[k1 & 3] - t->cr[k0 & 3], di = t->ci[k1 & 3] - t->ci[k0 & 3];
            ar = ab * (t->cr[k0 & 3] + dr * w); ai = ab * (t->ci[k0 & 3] + di * w);
            int edge = (wi < half && ks == 0) || (wi >= half && ks == NSYM - 1);
            dar = edge ? 0.0f : ab * dr * inv; dai = edge ? 0.0f : ab * di * inv;
            seg = 0;
        }
        int d = c->gidx[wi], tz = d < GZ || d >= 128 - GZ;
        if (tz || !rot) { psc(c, ph, &co, &si); rot = !tz; }
        else { float t2 = co * fc - si * fsn; si = si * fc + co * fsn; co = t2; }
        ring[ri] -= ar * co - ai * si;
        ar += dar; ai += dai;
        if (++ri == RL) ri = 0;
        ph += tz ? ph_inc(c, s, ks, d, fscale) : flat;
        if (++wi == block) { wi = 0; if (++ks == NSYM) break; }
    }
    t->phs = ph;
}

static int build_wf(ctx_t *c, int b_lo, int nb, uint8_t *mag, uint8_t *scr, sig_t *sg, int nsub)
{
    const int nfft = c->nfft, sub = c->sub, LAG = 3 * sub, RL = nfft + LAG;
    uintptr_t p = (uintptr_t)scr;
    float *z = (float *)p;          p = al8(p + sizeof(float) * (uint32_t)nfft);
    float *y = (float *)p;          p = al8(p + sizeof(float) * (uint32_t)nfft);
    float *ring = (float *)p;       p = al8(p + sizeof(float) * (uint32_t)RL);
    float *rd = (float *)p;         p = al8(p + sizeof(float) * (uint32_t)sub);
    sst_t *ss = (sst_t *)p;
    const float norm = 2.0f / (float)nfft, fscale = 4294967296.0f / (float)c->fs;
    zero(ring, sizeof(float) * (uint32_t)RL);
    zero(ss, sizeof(sst_t) * (uint32_t)(nsub + 1));
    int32_t n = c->s0;                                       /* next input sample */
    int32_t m = c->s0 - LAG;                                 /* next output (residual) sample */
    int rin = LAG, rout = 0;                                 /* their ring slots (the ring starts at stream index m) */
    int off = 0, steps = c->nblk * TOSR;
    for (int step = -LAG / sub; step < steps; step++) {
        /* input chunk [n, n+sub) -> ring + correlations */
        int k = 0;
        while (k < sub && n + k < 0) rd[k++] = 0.0f;
        if (k < sub && (uint32_t)(n + k) < c->src->len) {
            int r = c->src->read(c->src->ctx, (uint32_t)(n + k), rd + k, (uint32_t)(sub - k));
            if (r < 0) return FT8_ERR_IO;
            k += r;
        }
        while (k < sub) rd[k++] = 0.0f;
        for (int j = 0; j < sub; j++) { ring[rin] = rd[j]; if (++rin == RL) rin = 0; }
        for (int i = 0; i < nsub; i++) { sig_corr(c, &sg[i], &ss[i], n, rd, sub, fscale); if ((i & 3) == 3) (void)poll(c); }   /* digi: keep-alive */
        n += sub;
        /* output chunk [m, m+sub): subtract */
        for (int i = 0; i < nsub; i++) { sig_sub(c, &sg[i], &ss[i], m, ring, rout, RL, sub, fscale); if ((i & 3) == 3) (void)poll(c); }   /* digi: keep-alive */
        m += sub; rout += sub; if (rout >= RL) rout -= RL;
        if (step < 0) { if (poll(c)) return FT8_ERR_ABORT; continue; }
        /* STFT frame = residual [m - nfft, m) = ring slots from rout - nfft */
        int ri = rout - nfft; if (ri < 0) ri += RL;
        {   /* Hann sin^2(pi i/nfft) = (1 - cos(2 pi i/nfft))/2, cos from the quarter table: i, nfft/2 -/+ i, nfft - i */
            const int q = nfft / 4; const float h = 0.5f * norm;
            for (int i = 0; i < nfft; i++) {
                float co = i < q ? c->qs[q - i] : i < 2 * q ? -c->qs[i - q] : i < 3 * q ? -c->qs[3 * q - i] : c->qs[i - 3 * q];
                z[i] = ring[ri] * h * (1.0f - co);
                if (++ri == RL) ri = 0;
            }
        }
        rfft(c, z, y);
        for (int fsub = 0; fsub < FOSR; fsub++)
            for (int bin = b_lo; bin < b_lo + nb; bin++) {
                float m2 = rpow(c, z, bin * FOSR + fsub);
                float db = 10.0f * dg_log10f(1e-12f + m2);
                int sc = (int)(2.0f * db + 240.0f);
                mag[off++] = (uint8_t)(sc < 0 ? 0 : sc > 255 ? 255 : sc);
            }
        if (poll(c)) return FT8_ERR_ABORT;
    }
    for (int i = 0; i < nsub; i++) {                         /* frequency correction from the symbol phase steps */
        float pr = ss[i].pr, pi = ss[i].pi;
        if (pr > 0 && (pi < 0 ? -pi : pi) < pr) sg[i].f0 += (pi / pr) * (float)c->fs / (6.2831853f * (float)c->block);
    }
    return 0;
}

/* ---- candidate decoding: LLRs from the waterfall, BP (ft8_lib), then OSD; CRC (ft8_lib) */
#define NW 6
#ifdef FT8_ARENA_SCRATCH
/* bp/osd/bp_osd working arrays, moved out of .bss into the app arena (frees ~7.7 KiB of the app window so the
 * FT8 beacon encoder fits on the IC-9700).  One block, allocated once per decode in the fixed arena region; every
 * member is fully written before it is read (bp/osd/bp_osd are not reentrant and run only in the decoder task),
 * so the result is bit-identical to the .bss / stack scratch of the current decoder. */
struct ft8_scratch {
    float   tov[FTX_LDPC_N][3];     /* bp */
    float   toc[FTX_LDPC_M][7];     /* bp */
    float   sum[FTX_LDPC_N];        /* bp */
    float   r[FTX_LDPC_N];          /* osd */
    float   rp[NW * 32];            /* osd */
    float   save[FTX_LDPC_N];       /* bp_osd */
    uint8_t perm[FTX_LDPC_N];       /* osd */
    uint8_t piv[FTX_LDPC_K];        /* osd */
    uint8_t plain[FTX_LDPC_N];      /* bp_osd */
};
#endif
static void gen_init(ctx_t *c)                   /* systematic generator by columns: info bits that feed bit n */
{
    for (int n = 0; n < FTX_LDPC_N; n++) {
        c->gc[n][0] = c->gc[n][1] = c->gc[n][2] = 0;
        for (int j = 0; j < FTX_LDPC_K; j++)
            if (n < FTX_LDPC_K ? n == j : (kFTX_LDPC_generator[n - FTX_LDPC_K][j >> 3] & (0x80u >> (j & 7))) != 0)
                c->gc[n][j >> 5] |= 1u << (j & 31);
    }
}


/* BP (sum-product) as ft8_lib's bp_decode, plus WSJT-X's early stop (no progress in 5 iterations after 10) */
static float th(float x)                         /* ft8_lib fast_tanh */
{
    if (x < -4.97f) return -1.0f;
    if (x > 4.97f) return 1.0f;
    float x2 = x * x;
    return x * (945.0f + x2 * (105.0f + x2)) / (945.0f + x2 * (420.0f + x2 * 15.0f));
}
static float ath(float x)                        /* ft8_lib fast_atanh */
{
    float x2 = x * x;
    return x * (945.0f + x2 * (-735.0f + x2 * 64.0f)) / (945.0f + x2 * (-1050.0f + x2 * 225.0f));
}
static void bp_init(ctx_t *c)
{
    for (int m = 0; m < FTX_LDPC_M; m++)
        for (int i = 0; i < kFTX_LDPC_Num_rows[m]; i++) {
            int n = kFTX_LDPC_Nm[m][i] - 1;
            for (int j = 0; j < 3; j++) if (kFTX_LDPC_Mn[n][j] - 1 == m) c->mpos[m][i] = (uint8_t)j;
        }
}
/* IC-9700 build (-DFT8_STATIC_SCRATCH): its loader gives every app a fixed 8 KiB task stack; the BP message
 * arrays (~5 KiB) and the OSD / bp_osd scratch (~2.5 KiB) move to .bss so the deepest chain stays well inside it.  bp() / osd() / bp_osd() are not
 * reentrant (no recursion) and run only in the decoder task; every array is fully written before it is read.  The IC-705 build (16 KiB stack) is unchanged. */
#ifdef FT8_STATIC_SCRATCH
#define FT8_SCRATCH static
#else
#define FT8_SCRATCH
#endif
static int bp(const ctx_t *c, const float *llr, int max_iters, uint8_t *plain)
{
#ifdef FT8_ARENA_SCRATCH
    float (*tov)[3] = c->sc->tov; float (*toc)[7] = c->sc->toc; float *sum = c->sc->sum;
#else
    FT8_SCRATCH float tov[FTX_LDPC_N][3], toc[FTX_LDPC_M][7], sum[FTX_LDPC_N];
#endif
    int nclast = FTX_LDPC_M, ncnt = 0;
    for (int n = 0; n < FTX_LDPC_N; n++) tov[n][0] = tov[n][1] = tov[n][2] = 0;
    for (int iter = 0; iter < max_iters; iter++) {
        if ((iter & 3) == 3) (void)poll((ctx_t *)(uintptr_t)c);   /* digi: keep-alive */
        int any = 0;
        for (int n = 0; n < FTX_LDPC_N; n++) {
            sum[n] = llr[n] + tov[n][0] + tov[n][1] + tov[n][2];
            plain[n] = sum[n] > 0; any |= plain[n];
        }
        if (!any) return FTX_LDPC_M;             /* all-zero: not a valid message */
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
        nclast = ncheck;
        for (int m = 0; m < FTX_LDPC_M; m++)
            for (int i = 0; i < kFTX_LDPC_Num_rows[m]; i++) {
                int n = kFTX_LDPC_Nm[m][i] - 1;
                toc[m][i] = th(-(sum[n] - tov[n][c->mpos[m][i]]) / 2);
            }
        for (int m = 0; m < FTX_LDPC_M; m++) {
            int nr = kFTX_LDPC_Num_rows[m], small = 0;
            float all = 1.0f;
            for (int k = 0; k < nr; k++) { all *= toc[m][k]; if (toc[m][k] > -1e-6f && toc[m][k] < 1e-6f) small = 1; }
            for (int i = 0; i < nr; i++) {
                float t;
                if (!small) t = all / toc[m][i];             /* product of the others */
                else { t = 1.0f; for (int k = 0; k < nr; k++) if (k != i) t *= toc[m][k]; }
                int n = kFTX_LDPC_Nm[m][i] - 1;
                tov[n][c->mpos[m][i]] = -2 * ath(t);
            }
        }
    }
    return nclast;
}

static int crc_ok(const uint8_t *bits174, ftx_message_t *msg)
{
    uint8_t a91[FTX_LDPC_K_BYTES];
    for (int i = 0; i < FTX_LDPC_K_BYTES; i++) a91[i] = 0;
    for (int i = 0; i < FTX_LDPC_K; i++) if (bits174[i]) a91[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
    uint16_t ce = ftx_extract_crc(a91);
    a91[9] &= 0xF8; a91[10] = 0;
    if (ce != ftx_compute_crc(a91, 96 - 14)) return 0;
    int z = 1;
    for (int i = 0; i < 10; i++) { msg->payload[i] = a91[i]; if (a91[i]) z = 0; }
    msg->hash = ce;
    return !z;                                   /* the all-zero message is not valid */
}

/* OSD: order 1 + pairs among the nt least reliable info bits; best codeword in cw, its hard errors and distance */
static int osd(ctx_t *c, const float *llr, uint8_t *cw, int *nhard, float *dmin)
{
#ifdef FT8_ARENA_SCRATCH
    uint8_t *perm = c->sc->perm; uint8_t *piv = c->sc->piv; float *r = c->sc->r;
#else
    FT8_SCRATCH uint8_t perm[FTX_LDPC_N], piv[FTX_LDPC_K];
    FT8_SCRATCH float r[FTX_LDPC_N];
#endif
    uint32_t (*M)[NW] = c->w, h[NW], m0[NW], cc[NW], mm[NW];
    for (int i = 0; i < FTX_LDPC_N; i++) { r[i] = llr[i] < 0 ? -llr[i] : llr[i]; perm[i] = (uint8_t)i; }
    for (int i = 1; i < FTX_LDPC_N; i++) {       /* by reliability, descending (insertion sort, stable) */
        uint8_t v = perm[i]; float rv = r[v]; int j = i - 1;
        while (j >= 0 && r[perm[j]] < rv) { perm[j + 1] = perm[j]; j--; }
        perm[j + 1] = v;
    }
    for (int j = 0; j < FTX_LDPC_K; j++) for (int w = 0; w < NW; w++) M[j][w] = 0;
    for (int i = 0; i < FTX_LDPC_N; i++) {       /* column perm[i] of the generator -> column i */
        const uint32_t *col = c->gc[perm[i]];
        for (int q = 0; q < 3; q++)
            for (uint32_t x = col[q]; x; x &= x - 1) { int j = q * 32 + __builtin_ctz(x); M[j][i >> 5] |= 1u << (i & 31); }
    }
    for (int w = 0; w < NW; w++) h[w] = 0;
    for (int i = 0; i < FTX_LDPC_N; i++) if (llr[perm[i]] > 0) h[i >> 5] |= 1u << (i & 31);
    int k = 0;
    for (int col = 0; col < FTX_LDPC_N && k < FTX_LDPC_K; col++) {    /* reduced row echelon form */
        if ((col & 15) == 15) (void)poll(c);     /* digi: keep-alive */
        int w = col >> 5, pr = -1; uint32_t b = 1u << (col & 31);
        for (int row = k; row < FTX_LDPC_K; row++) if (M[row][w] & b) { pr = row; break; }
        if (pr < 0) continue;
        if (pr != k) for (int q = 0; q < NW; q++) { uint32_t t = M[k][q]; M[k][q] = M[pr][q]; M[pr][q] = t; }
        for (int row = 0; row < FTX_LDPC_K; row++)
            if (row != k && (M[row][w] & b)) for (int q = 0; q < NW; q++) M[row][q] ^= M[k][q];
        piv[k++] = (uint8_t)col;
    }
    if (k < FTX_LDPC_K) return 0;
    (void)poll(c);                               /* digi: keep-alive */
    for (int w = 0; w < NW; w++) cc[w] = 0;      /* order 0: info bits = hard decisions at the pivots */
    for (int j = 0; j < FTX_LDPC_K; j++) if (h[piv[j] >> 5] >> (piv[j] & 31) & 1u) for (int q = 0; q < NW; q++) cc[q] ^= M[j][q];
    for (int q = 0; q < NW; q++) m0[q] = cc[q] ^ h[q];
#define DIST(v, out) do { float d_ = 0; for (int q_ = 0; q_ < NW && d_ < best; q_++) { uint32_t x_ = (v)[q_]; \
        while (x_) { int b_ = __builtin_ctz(x_); x_ &= x_ - 1; d_ += rp[q_ * 32 + b_]; } } out = d_; } while (0)
#ifdef FT8_ARENA_SCRATCH
    float *rp = c->sc->rp;                                   /* reliabilities in permuted order (0 past the end) */
#else
    FT8_SCRATCH float rp[NW * 32];                           /* reliabilities in permuted order (0 past the end) */
#endif
    for (int i = 0; i < NW * 32; i++) rp[i] = i < FTX_LDPC_N ? r[perm[i]] : 0.0f;
    float best = 3.0e38f; DIST(m0, best);
    int b1 = -1, b2 = -1, nt = c->osd_nt;        /* digi: was ft8_tune.osd_nt */
    float sec = 3.0e38f;                         /* digi: second best distance (>= best; exact when < best's early-exit bound) */
    if (nt > FTX_LDPC_K) nt = FTX_LDPC_K;
    for (int i = 0; i < FTX_LDPC_K; i++) {
        float d;
        for (int q = 0; q < NW; q++) mm[q] = m0[q] ^ M[i][q];
        DIST(mm, d);
        if (d < best) { sec = best; best = d; b1 = i; b2 = -1; }   /* digi: sec */
    }
    if (c->osd_ord >= 2)                         /* digi: was ft8_tune.osd */
        for (int i = FTX_LDPC_K - nt; i < FTX_LDPC_K; i++) {
            if ((i & 15) == 15) (void)poll(c);   /* digi: keep-alive */
            for (int j = i + 1; j < FTX_LDPC_K; j++) {
                float d;
                for (int q = 0; q < NW; q++) mm[q] = m0[q] ^ M[i][q] ^ M[j][q];
                DIST(mm, d);
                if (d < best) { sec = best; best = d; b1 = i; b2 = j; }   /* digi: sec */
            }
        }
    c->osd_d2 = sec;                             /* digi */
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
    float f = target_sd / dg_sqrtf(var);
    for (int i = 0; i < FTX_LDPC_N; i++) v[i] *= f;
}

static const uint8_t *cand_mag(const ftx_waterfall_t *wf, const ftx_candidate_t *cd)
{
    int o = ((cd->time_offset * wf->time_osr + cd->time_sub) * wf->freq_osr + cd->freq_sub) * wf->num_bins + cd->freq_offset;
    return wf->mag + o;
}

static int hard_sync(const ftx_waterfall_t *wf, const ftx_candidate_t *cd)
{
    const uint8_t *m = cand_mag(wf, cd);
    int n = 0;
    for (int g = 0; g < FT8_NUM_SYNC; g++)
        for (int k = 0; k < FT8_LENGTH_SYNC; k++) {
            int s = g * FT8_SYNC_OFFSET + k, blk = cd->time_offset + s;
            if (blk < 0 || blk >= wf->num_blocks) continue;
            const uint8_t *p = m + s * wf->block_stride;
            int bi = 0; for (int j = 1; j < 8; j++) if (p[j] > p[bi]) bi = j;
            if (bi == kFT8_Costas_pattern[k]) n++;
        }
    return n;
}

/* power of tone j of symbol `sym` of candidate cd, waterfall shifted by dt rows / dfh half bins (0 outside) */
static float cellp(const ctx_t *c, const ftx_waterfall_t *wf, const ftx_candidate_t *cd, int sym, int j, int dt, int dfh)
{
    int fs = cd->freq_sub + dfh, fo = cd->freq_offset;
    if (fs < 0) { fs += FOSR; fo--; } else if (fs >= FOSR) { fs -= FOSR; fo++; }
    int row = (cd->time_offset + sym) * TOSR + cd->time_sub + dt, bin = fo + j;
    if (row < 0 || row >= wf->num_blocks * TOSR || bin < 0 || bin >= wf->num_bins) return 0.0f;
    return c->lin[wf->mag[(row * FOSR + fs) * wf->num_bins + bin]];
}
static float parab(float em, float e0, float ep);
static int dbg_ns, dbg_nh; static float dbg_dm;
static int bp_osd(ctx_t *c, const ftx_candidate_t *cd, float *llr, ftx_message_t *msg, int *how)
{
#ifdef FT8_ARENA_SCRATCH
    float *save = c->sc->save; uint8_t *plain = c->sc->plain;
#else
    FT8_SCRATCH float save[FTX_LDPC_N];
    FT8_SCRATCH uint8_t plain[FTX_LDPC_N];
#endif
    normalize(llr, ft8_tune.scale);
    LAB(1, 0, 0, 0, 0, llr);                                 /* digi: test-only hook (no code in the library build) */
    for (int i = 0; i < FTX_LDPC_N; i++) save[i] = llr[i];
    if (bp(c, llr, ft8_tune.ldpc_iters, plain) == 0 && crc_ok(plain, msg)) { *how = 1; return 1; }
    if (!ft8_tune.osd || cd->score < ft8_tune.osd_min || c->fw) return 0;   /* digi: fine profiles: BP only here */
    int nh; float dm;
    if (!osd(c, save, plain, &nh, &dm)) return 0;
    dbg_nh = nh; dbg_dm = dm;
    if (nh > ft8_tune.nhmax || dm > ft8_tune.dmax) return 0;
    if (!crc_ok(plain, msg)) return 0;
    *how = 2;
    return 1;
}
static int decode_cand(ctx_t *c, const ftx_waterfall_t *wf, const ftx_candidate_t *cd, ftx_message_t *msg, int *how)
{
    float llr[FTX_LDPC_N];
    dbg_ns = hard_sync(wf, cd); dbg_nh = -1; dbg_dm = -1;
    if (dbg_ns < ft8_tune.nsync_min) return 0;
    const uint8_t *m = cand_mag(wf, cd);
    for (int k = 0; k < FT8_ND; k++) {
        int si = k + (k < 29 ? 7 : 14), blk = cd->time_offset + si, bi = 3 * k;
        if (blk < 0 || blk >= wf->num_blocks) { llr[bi] = llr[bi + 1] = llr[bi + 2] = 0; continue; }
        const uint8_t *p = m + si * wf->block_stride;
        float s[8];
        if (ft8_tune.llr == 0) for (int j = 0; j < 8; j++) s[j] = (float)p[kFT8_Gray_map[j]] * 0.5f;
        else if (ft8_tune.llr == 1) for (int j = 0; j < 8; j++) s[j] = c->amp[p[kFT8_Gray_map[j]]];
        else for (int j = 0; j < 8; j++) s[j] = dg_sqrtf(c->amp[p[kFT8_Gray_map[j]]]);
        llr[bi]     = mx(mx(s[4], s[5]), mx(s[6], s[7])) - mx(mx(s[0], s[1]), mx(s[2], s[3]));
        llr[bi + 1] = mx(mx(s[2], s[3]), mx(s[6], s[7])) - mx(mx(s[0], s[1]), mx(s[4], s[5]));
        llr[bi + 2] = mx(mx(s[1], s[3]), mx(s[5], s[7])) - mx(mx(s[0], s[2]), mx(s[4], s[6]));
    }
    if (bp_osd(c, cd, llr, msg, how)) return 1;
    if (!ft8_tune.interp || c->fw) return 0;                   /* digi: fine profiles do not use the interpolated retry */
    /* second try: powers interpolated towards the true time / frequency (parabola on the Costas tones) */
    float e[3][3];
    for (int a = -1; a <= 1; a++)
        for (int b = -1; b <= 1; b++) {
            float sum = 0;
            for (int g = 0; g < FT8_NUM_SYNC; g++)
                for (int k = 0; k < FT8_LENGTH_SYNC; k++) sum += cellp(c, wf, cd, g * FT8_SYNC_OFFSET + k, kFT8_Costas_pattern[k], a, b);
            e[a + 1][b + 1] = sum;
        }
    float ta = parab(e[0][1], e[1][1], e[2][1]), fb = parab(e[1][0], e[1][1], e[1][2]);
    int dt = ta < 0 ? -1 : 1, df = fb < 0 ? -1 : 1;
    float wa = ta < 0 ? -ta : ta, wb = fb < 0 ? -fb : fb;
    if (wa < 0.05f && wb < 0.05f) return 0;
    float w00 = (1 - wa) * (1 - wb), w10 = wa * (1 - wb), w01 = (1 - wa) * wb, w11 = wa * wb;
    for (int k = 0; k < FT8_ND; k++) {
        int si = k + (k < 29 ? 7 : 14), blk = cd->time_offset + si, bi = 3 * k;
        if (blk < 0 || blk >= wf->num_blocks) { llr[bi] = llr[bi + 1] = llr[bi + 2] = 0; continue; }
        float s[8];
        for (int j = 0; j < 8; j++) {
            int t = kFT8_Gray_map[j];
            float pw = w00 * cellp(c, wf, cd, si, t, 0, 0) + w10 * cellp(c, wf, cd, si, t, dt, 0)
                     + w01 * cellp(c, wf, cd, si, t, 0, df) + w11 * cellp(c, wf, cd, si, t, dt, df);
            s[j] = dg_sqrtf(dg_sqrtf(pw));
        }
        llr[bi]     = mx(mx(s[4], s[5]), mx(s[6], s[7])) - mx(mx(s[0], s[1]), mx(s[2], s[3]));
        llr[bi + 1] = mx(mx(s[2], s[3]), mx(s[6], s[7])) - mx(mx(s[0], s[1]), mx(s[4], s[5]));
        llr[bi + 2] = mx(mx(s[1], s[3]), mx(s[5], s[7])) - mx(mx(s[0], s[2]), mx(s[4], s[6]));
    }
    if (bp_osd(c, cd, llr, msg, how)) { *how += 2; return 1; }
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

/* sum of the tone-bin powers of a decoded signal, waterfall rows shifted by dt (half symbols) / dfh (half bins) */
static float tone_energy(const ctx_t *c, const ftx_waterfall_t *wf, const ftx_candidate_t *cd, const uint8_t *tones, int dt, int dfh)
{
    int fs = cd->freq_sub + dfh, fo = cd->freq_offset;
    while (fs < 0) { fs += FOSR; fo--; }
    while (fs >= FOSR) { fs -= FOSR; fo++; }
    float e = 0;
    for (int k = 0; k < NSYM; k++) {
        int row = (cd->time_offset + k) * TOSR + cd->time_sub + dt;
        if (row < 0 || row >= wf->num_blocks * TOSR) continue;
        int bin = fo + tones[k];
        if (bin < 0 || bin >= wf->num_bins) continue;
        e += c->lin[wf->mag[(row * FOSR + fs) * wf->num_bins + bin]];
    }
    return e;
}
/* the time parabola is biased (the energy-vs-offset curve of a Hann-2T window is not a parabola): measured map from
 * its vertex (|d|, grid units of half a symbol) to the true offset, synthetic signals in 5 ms steps */
static const float tmap_d[9] = { 0.0f, 0.04f, 0.08f, 0.12f, 0.165f, 0.22f, 0.29f, 0.375f, 0.49f };
static float tcal(float d)
{
    float a = d < 0 ? -d : d, u = 0.5f;
    for (int i = 1; i < 9; i++)
        if (a <= tmap_d[i]) { u = 0.0625f * ((float)(i - 1) + (a - tmap_d[i - 1]) / (tmap_d[i] - tmap_d[i - 1])); break; }
    if (u > 0.5f) u = 0.5f;
    return d < 0 ? -u : u;
}
static float parab(float em, float e0, float ep)              /* vertex offset of a parabola through -1, 0, +1 */
{
    float den = em - 2.0f * e0 + ep;
    if (!(e0 >= em && e0 >= ep)) return em > ep ? -0.5f : 0.5f;   /* the neighbour row is better: half way */
    if (den >= 0) return 0.0f;
    float d = 0.5f * (em - ep) / den;
    return d < -0.5f ? -0.5f : d > 0.5f ? 0.5f : d;
}

/* noise baseline per bin, WSJT-X style (get_spectrum_baseline: lower envelope of the period's average
 * spectrum): the time-averaged power of each bin (frequency subdivision 0), then its pct-th percentile over
 * +-BW_HALF bins.  In a busy band this includes the floor of weak signals, as WSJT-X's SNR does. */
#define BW_HALF 30
static void baseline(const ctx_t *c, const ftx_waterfall_t *wf, float *b, float *tmp)
{
    int rows = wf->num_blocks * TOSR, nb = wf->num_bins;
    for (int bin = 0; bin < nb; bin++) {
        if ((bin & 63) == 63) (void)poll((ctx_t *)(uintptr_t)c);   /* digi: keep-alive */
        float sum = 0;
        for (int row = 0; row < rows; row++) sum += c->lin[wf->mag[(row * FOSR) * nb + bin]];
        tmp[bin] = sum / (float)rows;
    }
    float w[2 * BW_HALF + 1];
    for (int bin = 0; bin < nb; bin++) {
        if ((bin & 31) == 31) (void)poll((ctx_t *)(uintptr_t)c);   /* digi: keep-alive (c->aborted is sticky; the caller acts on it) */
        int lo = bin - BW_HALF, hi = bin + BW_HALF, n = 0;
        if (lo < 0) { hi -= lo; lo = 0; }
        if (hi > nb - 1) { lo -= hi - (nb - 1); hi = nb - 1; if (lo < 0) lo = 0; }
        for (int i = lo; i <= hi; i++) {                     /* insertion into sorted w */
            float v = tmp[i]; int j = n++;
            while (j > 0 && w[j - 1] > v) { w[j] = w[j - 1]; j--; }
            w[j] = v;
        }
        b[bin] = w[n * ft8_tune.pct / 100];
    }
}


/* ---- candidate search: ft8_lib's ftx_find_candidates / ft8_sync_score (decode.c, MIT), same results, with the
 * abort poll inside (the full search is ~0.1-0.2 s on the A9) */
static int sync_score(const ftx_waterfall_t *wf, const ftx_candidate_t *cd)
{
    int score = 0, num = 0;
    const uint8_t *mc = wf->mag + (((cd->time_offset * wf->time_osr + cd->time_sub) * wf->freq_osr + cd->freq_sub) * wf->num_bins + cd->freq_offset);
    for (int m = 0; m < FT8_NUM_SYNC; ++m)
        for (int k = 0; k < FT8_LENGTH_SYNC; ++k) {
            int block = FT8_SYNC_OFFSET * m + k, abs_ = cd->time_offset + block;
            if (abs_ < 0) continue;
            if (abs_ >= wf->num_blocks) break;
            const uint8_t *p8 = mc + block * wf->block_stride;
            int sm = kFT8_Costas_pattern[k];
            if (sm > 0) { score += p8[sm] - p8[sm - 1]; ++num; }
            if (sm < 7) { score += p8[sm] - p8[sm + 1]; ++num; }
            if (k > 0 && abs_ > 0) { score += p8[sm] - p8[sm - wf->block_stride]; ++num; }
            if (k + 1 < FT8_LENGTH_SYNC && abs_ + 1 < wf->num_blocks) { score += p8[sm] - p8[sm + wf->block_stride]; ++num; }
        }
    return num > 0 ? score / num : score;
}
static void heap_down(ftx_candidate_t *h, int n)
{
    int cur = 0;
    for (;;) {
        int l = 2 * cur + 1, r = l + 1, sm = cur;
        if (l < n && h[l].score < h[sm].score) sm = l;
        if (r < n && h[r].score < h[sm].score) sm = r;
        if (sm == cur) break;
        ftx_candidate_t t = h[sm]; h[sm] = h[cur]; h[cur] = t; cur = sm;
    }
}
static void heap_up(ftx_candidate_t *h, int n)
{
    int cur = n - 1;
    while (cur > 0) {
        int par = (cur - 1) / 2;
        if (!(h[cur].score < h[par].score)) break;
        ftx_candidate_t t = h[par]; h[par] = h[cur]; h[cur] = t; cur = par;
    }
}
static int find_candidates(ctx_t *c, const ftx_waterfall_t *wf, int ncand, ftx_candidate_t *heap, int min_score, const uint8_t *binok)
{
    int n = 0;
    ftx_candidate_t cd;
    for (cd.time_sub = 0; cd.time_sub < wf->time_osr; ++cd.time_sub)
        for (cd.freq_sub = 0; cd.freq_sub < wf->freq_osr; ++cd.freq_sub)
            for (cd.time_offset = -10; cd.time_offset < 20; ++cd.time_offset) {
                if (poll(c)) return -1;
                for (cd.freq_offset = 0; cd.freq_offset + 7 < wf->num_bins; ++cd.freq_offset) {
                    if (binok && !binok[cd.freq_offset]) continue;
                    cd.score = (int16_t)sync_score(wf, &cd);
                    if (cd.score < min_score) continue;
                    if (n == ncand && cd.score > heap[0].score) { --n; heap[0] = heap[n]; heap_down(heap, n); }
                    if (n < ncand) { heap[n++] = cd; heap_up(heap, n); }
                }
            }
    for (int len = n; len > 1; ) {                           /* descending by score */
        ftx_candidate_t t = heap[len - 1]; heap[len - 1] = heap[0]; heap[0] = t;
        len--; heap_down(heap, len);
    }
    return n;
}

/* ================================================================================================================
 * digi: fine stage (everything from here to "digi: end of the fine stage" is new in the open705 digi library).
 *
 * A candidate of the waterfall search is mixed to baseband straight from the capture (integer LO on the 6.25 Hz
 * grid, boxcar 8 and a 17-tap Kaiser FIR to 200 S/s = 32 samples per symbol), then, like WSJT-X's ft8b:
 *   - Costas sync on the baseband: time +-60 ms in 5 ms steps, frequency +-2.5 Hz in 0.5 Hz steps (parabola),
 *     time again; the 21 sync symbols are correlated over exactly one symbol each (matched filter) and their
 *     powers added.  Gate: Costas power against the mean power of the other 7 tones in the same symbols.
 *   - complex amplitudes of the 8 tones in all 79 symbols with a phase reference that is continuous over the
 *     frame (tone spacing * symbol time = 1, so a CPFSK signal keeps one phase across symbols);
 *   - bit metrics from 1 symbol and from coherent sums over 2 and 3 symbols (a short last group is completed with
 *     the known Costas symbols that follow it), each set to BP; if all fail, OSD with an acceptance test that
 *     depends on the plausibility class of the message (ft8_msg_class);
 *   - optional a-priori passes (CQ, own call, own call + partner).
 * A decoded signal is rebuilt and subtracted from the capture at once (the owner's sig_corr / sig_sub on the
 * signal's own stretch), after its frequency has been refined from the phase steps of all 79 known tones.
 * Needs fs = 8000 (block 1280) and a writable capture; otherwise the legacy path runs.
 * ================================================================================================================ */
#define FB_SPS   32                      /* baseband samples per symbol */
#define FB_PAD   16                      /* baseband samples before the coarse start (80 ms) */
#define FB_N     (NSYM * FB_SPS + 2 * FB_PAD)
#define FB_DEC   40                      /* 8000 / 200 */
#define FB_TAPS  17
#define FB_CH    64                      /* outputs per block of the decimator */
#define FB_LAG   12                      /* first time search: +- baseband samples */
#define FB_BLOCK 1280
#define NSET     4
#define NAPMAX   6

struct fine_ws {
    float bbr[FB_N], bbi[FB_N];                              /* baseband, 200 S/s */
    float x1r[FB_TAPS + 5 * FB_CH], x1i[FB_TAPS + 5 * FB_CH];/* 1000 S/s stage */
    float h[FB_TAPS];
    int16_t lo[FB_BLOCK + FB_BLOCK / 4];                     /* sin(2 pi i / 1280) * 4096 (cos = a quarter on) */
    float t64c[64], t64s[64];                                /* e^(j 2 pi i / 64) */
    float csr[NSYM][8], csi[NSYM][8];                        /* symbol spectra */
    float llr[NSET][FTX_LDPC_N];
    float zr[21 * FB_SPS], zi[21 * FB_SPS];                  /* sync symbols times the conjugate reference */
    float ring[4 * (FB_BLOCK / TOSR)], rd[FB_BLOCK / TOSR];  /* in-place subtraction */
    float work[FTX_LDPC_N];
    uint8_t plain[FTX_LDPC_N];
    struct { uint8_t bits[77]; uint8_t n, kind; } ap[NAPMAX];/* a-priori: first n message bits (+ i3) known */
    struct { int16_t t, f; } tried[128]; int ntried;         /* fine attempts of this round (waterfall grid units) */
};

typedef struct {
    float f0;                    /* tone 0, Hz */
    float t0;                    /* start of symbol 0, samples of the capture (fractional) */
    float R;                     /* Costas power / mean power of the other tones in the sync symbols */
    float ps, pn;                /* mean Costas power and mean power of one other tone */
    int nsync;                   /* sync symbols whose Costas tone is the strongest */
    int i0, sub;                 /* symbol 0 at baseband index i0; sub: tone 0 sits (sub - 8) / 64 cycles per sample */
    int km; int32_t tb;          /* mixer frequency (6.25 Hz units), capture sample of baseband index 0 */
    float rot, dfc, tau;         /* frequency taken out of the baseband (Hz); phase-ramp corrections: Hz, ms */
} fsync_t;

static float f_i0(float x)                       /* modified Bessel I0 (Kaiser window), series */
{
    float s = 1.0f, t = 1.0f, q = 0.25f * x * x;
    for (int k = 1; k < 20; k++) { t *= q / (float)(k * k); s += t; }
    return s;
}
static void fine_init(ctx_t *c)
{
    struct fine_ws *w = c->fw;
    for (int i = 0; i < FB_BLOCK + FB_BLOCK / 4; i++) {      /* sin(2 pi i / 1280) from the FFT's quarter table (2560 points) */
        float co, si; tsc(c, (2 * i) % c->nfft, &co, &si);
        w->lo[i] = (int16_t)(si * 4096.0f + (si >= 0 ? 0.5f : -0.5f));
    }
    for (int i = 0; i < 64; i++) { float co, si; tsc(c, i * (c->nfft / 64), &co, &si); w->t64c[i] = co; w->t64s[i] = si; }
    float sum = 0;                                           /* low-pass at 1000 S/s: cut-off 100 Hz, Kaiser beta 3.4 */
    for (int k = 0; k < FB_TAPS; k++) {
        float t = (float)(k - (FB_TAPS - 1) / 2), u = t / (float)((FB_TAPS - 1) / 2), sc = 1.0f;
        if (k != (FB_TAPS - 1) / 2) { float co, si; psc(c, (uint32_t)(int32_t)(k - (FB_TAPS - 1) / 2) * 429496730u, &co, &si); sc = si / (3.14159265f * 0.2f * t); }
        w->h[k] = sc * f_i0(3.4f * dg_sqrtf(1.0f - u * u)) / f_i0(3.4f);
        sum += w->h[k];
    }
    for (int k = 0; k < FB_TAPS; k++) w->h[k] /= sum;
    w->ntried = 0;
}

/* baseband samples m0 .. m1-1: bb[m] = capture around sample tb + 40 m + 20, mixed down by km * 6.25 Hz */
static int fine_dc(ctx_t *c, int km, int32_t tb, int m0, int m1)
{
    struct fine_ws *w = c->fw;
    const int16_t *x = c->pcm, *lo = w->lo;
    const int32_t len = (int32_t)c->src->len;
    const float sc = 1.0f / (32768.0f * 4096.0f * 8.0f);
    int32_t a = tb - 48 + FB_DEC * m0;                       /* group delay: 8 * 8 (FIR) + 3.5 (boxcar) - 20 (cell centre) */
    int idx = ((a % FB_BLOCK) + FB_BLOCK) % FB_BLOCK;
    idx = (idx * (km % FB_BLOCK)) % FB_BLOCK;
    const int kmm = km % FB_BLOCK;
    int have = 0, mo = m0, blk = 0;
    while (mo < m1) {
        int nout = m1 - mo < FB_CH ? m1 - mo : FB_CH;
        int need = 5 * (nout - 1) + FB_TAPS;
        for (; have < need; have++) {
            int32_t ar = 0, ai = 0;
            if (a >= 0 && a + 8 <= len) {
                const int16_t *p = x + a;
                for (int i = 0; i < 8; i++) {
                    ar += p[i] * lo[idx + FB_BLOCK / 4]; ai += p[i] * lo[idx];
                    idx += kmm; if (idx >= FB_BLOCK) idx -= FB_BLOCK;
                }
            } else {
                for (int i = 0; i < 8; i++) {
                    if (a + i >= 0 && a + i < len) { ar += x[a + i] * lo[idx + FB_BLOCK / 4]; ai += x[a + i] * lo[idx]; }
                    idx += kmm; if (idx >= FB_BLOCK) idx -= FB_BLOCK;
                }
            }
            a += 8;
            w->x1r[have] = (float)ar * sc; w->x1i[have] = -(float)ai * sc;
        }
        for (int m = 0; m < nout; m++) {
            const float *pr = w->x1r + 5 * m, *pi = w->x1i + 5 * m;
            float sr = 0, si = 0;
            for (int k = 0; k < FB_TAPS; k++) { sr += w->h[k] * pr[k]; si += w->h[k] * pi[k]; }
            w->bbr[mo + m] = sr; w->bbi[mo + m] = si;
        }
        int keep = have - 5 * nout;
        for (int i = 0; i < keep; i++) { w->x1r[i] = w->x1r[i + 5 * nout]; w->x1i[i] = w->x1i[i + 5 * nout]; }
        have = keep; mo += nout;
        if ((++blk & 3) == 0 && poll(c)) return -1;
    }
    return poll(c) ? -1 : 0;
}

static void fine_rotate(ctx_t *c, float df, int m0, int m1)  /* bb[m] *= e^(-j 2 pi df m / 200), m0 <= m < m1 */
{
    struct fine_ws *w = c->fw;
    uint32_t dph = (uint32_t)(int32_t)(-df * (4294967296.0f / 200.0f)), ph = dph * (uint32_t)m0;
    for (int m = m0; m < m1; m++) {
        float co, si; psc(c, ph, &co, &si);
        float r = w->bbr[m] * co - w->bbi[m] * si, i = w->bbr[m] * si + w->bbi[m] * co;
        w->bbr[m] = r; w->bbi[m] = i; ph += dph;
    }
}

/* correlation of 32 baseband samples from p with tone `mult` (phase index q0 at the first sample) */
static inline void fine_corr(const struct fine_ws *w, int p, int mult, int q0, float *re, float *im)
{
    float sr = 0, si = 0;
    int idx = q0 & 63;
    const float *br = w->bbr + p, *bi = w->bbi + p;
    for (int n = 0; n < FB_SPS; n++) {
        float co = w->t64c[idx], sn = w->t64s[idx];
        sr += br[n] * co + bi[n] * sn; si += bi[n] * co - br[n] * sn;
        idx = (idx + mult) & 63;
    }
    *re = sr; *im = si;
}
static float fine_syncpow(const struct fine_ws *w, int i0, int sub)
{
    float s = 0;
    for (int g = 0; g < FT8_NUM_SYNC; g++)
        for (int k = 0; k < FT8_LENGTH_SYNC; k++) {
            float re, im;
            fine_corr(w, i0 + FB_SPS * (g * FT8_SYNC_OFFSET + k), 2 * kFT8_Costas_pattern[k] - 8 + sub, 0, &re, &im);
            s += re * re + im * im;
        }
    return s;
}
static void fine_spectra(struct fine_ws *w, int i0, int sub, int k0, int k1)   /* symbols k0 .. k1-1 */
{
    for (int k = k0; k < k1; k++)
        for (int j = 0; j < 8; j++) {
            int mult = 2 * j - 8 + sub;
            fine_corr(w, i0 + FB_SPS * k, mult, mult * FB_SPS * k, &w->csr[k][j], &w->csi[k][j]);
        }
}

/* sum over the three Costas groups of |coherent sum of the group|^2 after taking out a frequency error (dph per
 * symbol) and a time error (tph per tone step), both as 32-bit phases; spectra in the work space */
static float coh_metric(const ctx_t *c, uint32_t dph, uint32_t tph)
{
    const struct fine_ws *w = c->fw;
    float m = 0;
    for (int g = 0; g < FT8_NUM_SYNC; g++) {
        float re = 0, im = 0;
        for (int k = 0; k < FT8_LENGTH_SYNC; k++) {
            int y = g * FT8_SYNC_OFFSET + k, t = kFT8_Costas_pattern[k];
            float co, si;
            psc(c, dph * (uint32_t)y + tph * (uint32_t)t, &co, &si);
            re += w->csr[y][t] * co - w->csi[y][t] * si; im += w->csr[y][t] * si + w->csi[y][t] * co;
        }
        m += re * re + im * im;
    }
    return m;
}
#define DPH(df)  ((uint32_t)(int32_t)(-(df) * (0.16f * 4294967296.0f)))      /* frequency error (Hz) -> phase per symbol */
#define TPH(tau) ((uint32_t)(int32_t)((tau) * (0.00625f * 4294967296.0f)))   /* time error (ms) -> phase per tone step */

/* fine sync of a candidate at f0c (tone 0, Hz) / t0c (sample of symbol 0) on the three Costas groups only (30 % of
 * the baseband); returns 1 or -1 (abort).  The spectra of the 21 sync symbols are left in the work space, without
 * the phase corrections (fine_data applies them). */
static int fine_acquire(ctx_t *c, float f0c, float t0c, fsync_t *o)
{
    struct fine_ws *w = c->fw;
    const float hb = 0.5f * c->df;
    const int SEG = FT8_LENGTH_SYNC * FB_SPS + 2 * FB_PAD, STEP = FT8_SYNC_OFFSET * FB_SPS;
    float dfb = 0.0f, fr = 0.0f, best;
    int i0 = FB_PAD, genie = 0;
#ifdef FT8_LAB                                               /* test-only: exact time / frequency given (test/ft8_lab.c) */
    if (lab_genie == 2) { f0c = lab_f0; t0c = lab_t0; genie = 1; }
#endif
    int bin2 = (int)(f0c / hb + 0.5f);
    float d0 = f0c - (float)bin2 * hb;
    int sub = bin2 & 1, km = (bin2 >> 1) + 4;
    int32_t ts = (int32_t)(t0c + (t0c >= 0 ? 0.5f : -0.5f)), tb = ts - FB_PAD * FB_DEC;
    o->dfc = o->tau = 0.0f;
    for (int g = 0; g < FT8_NUM_SYNC; g++) {
        if (fine_dc(c, km, tb, STEP * g, STEP * g + SEG)) return -1;
        if (d0 > 0.01f || d0 < -0.01f) fine_rotate(c, d0, STEP * g, STEP * g + SEG);
    }
    if (!genie) {
        /* time: +-60 ms in 10 ms steps, then the neighbours */
        float S[2 * FB_LAG + 1];
        best = -1.0f;
        for (int l = -FB_LAG; l <= FB_LAG; l++) S[l + FB_LAG] = -1.0f;
        for (int l = -FB_LAG; l <= FB_LAG; l += 2) { float s = fine_syncpow(w, FB_PAD + l, sub); S[l + FB_LAG] = s; if (s > best) { best = s; i0 = FB_PAD + l; } }
        for (int l = i0 - FB_PAD - 1; l <= i0 - FB_PAD + 1; l += 2) {
            if (l < -FB_LAG || l > FB_LAG) continue;
            float s = fine_syncpow(w, FB_PAD + l, sub);
            if (s > best) { best = s; i0 = FB_PAD + l; }
        }
        if (poll(c)) return -1;
        /* frequency: the sync symbols times the conjugate Costas reference, then 11 trial rotations */
        for (int g = 0; g < FT8_NUM_SYNC; g++)
            for (int k = 0; k < FT8_LENGTH_SYNC; k++) {
                int p = i0 + FB_SPS * (g * FT8_SYNC_OFFSET + k), mult = 2 * kFT8_Costas_pattern[k] - 8 + sub, idx = 0;
                float *zr = w->zr + FB_SPS * (g * FT8_LENGTH_SYNC + k), *zi = w->zi + FB_SPS * (g * FT8_LENGTH_SYNC + k);
                for (int n = 0; n < FB_SPS; n++) {
                    float co = w->t64c[idx], sn = w->t64s[idx];
                    zr[n] = w->bbr[p + n] * co + w->bbi[p + n] * sn; zi[n] = w->bbi[p + n] * co - w->bbr[p + n] * sn;
                    idx = (idx + mult) & 63;
                }
            }
        float F[11]; int fb = 5; best = -1.0f;
        for (int q = 0; q < 11; q++) {
            float rc[FB_SPS], rs[FB_SPS], s = 0;
            uint32_t ph = 0, dph = (uint32_t)(int32_t)(-(float)(q - 5) * 0.5f * (4294967296.0f / 200.0f));
            for (int n = 0; n < FB_SPS; n++) { psc(c, ph, &rc[n], &rs[n]); ph += dph; }
            for (int y = 0; y < 21; y++) {
                const float *zr = w->zr + FB_SPS * y, *zi = w->zi + FB_SPS * y;
                float re = 0, im = 0;
                for (int n = 0; n < FB_SPS; n++) { re += zr[n] * rc[n] - zi[n] * rs[n]; im += zr[n] * rs[n] + zi[n] * rc[n]; }
                s += re * re + im * im;
            }
            F[q] = s; if (s > best) { best = s; fb = q; }
        }
        dfb = (float)(fb - 5) * 0.5f;
        if (fb > 0 && fb < 10) dfb += 0.5f * parab(F[fb - 1], F[fb], F[fb + 1]);
        if (poll(c)) return -1;
        if (dfb > 0.02f || dfb < -0.02f) for (int g = 0; g < FT8_NUM_SYNC; g++) fine_rotate(c, dfb, STEP * g, STEP * g + SEG);
        /* time again, +-10 ms */
        int ib = i0; best = -1.0f;
        for (int l = -2; l <= 2; l++) {
            int i = i0 + l;
            if (i < 0 || i > 2 * FB_PAD) continue;
            float s = fine_syncpow(w, i, sub);
            if (s > best) { best = s; ib = i; }
        }
        i0 = ib;
        if (poll(c)) return -1;
    }
    for (int g = 0; g < FT8_NUM_SYNC; g++) fine_spectra(w, i0, sub, g * FT8_SYNC_OFFSET, g * FT8_SYNC_OFFSET + FT8_LENGTH_SYNC);
    /* time and frequency once more, from the phases of the 21 Costas correlations with each group summed
     * coherently over its 7 symbols (1.12 s).  A frequency error turns the phase by 2 pi df T per symbol, a time
     * error by 2 pi f_tone tau (tone dependent: the Costas tones span 37.5 Hz), so both are observable; this is
     * good to a few hundredths of a Hz and well under a millisecond at the threshold, where the power searches
     * above give ~0.3 Hz and ~4 ms - too coarse for the 2- and 3-symbol metrics.  The spectra are corrected by
     * the phase ramps in fine_data (a time error beyond half a baseband sample moves the symbol window first). */
    if (c->k.fcoh && !genie) {
        float dfc = 0.0f, tau = 0.0f;                        /* Hz, ms */
        for (int it = 0; it < 3; it++) {
            float Mv[25]; int bq;
            dfc = 0.0f; tau = 0.0f;
            for (int rep = 0; rep < 2; rep++) {
                int q0 = rep ? (int)(dfc * 10.0f + (dfc >= 0 ? 0.5f : -0.5f)) : 0, span = rep ? 2 : 8;
                if (q0 < -8 + span) q0 = -8 + span; else if (q0 > 8 - span) q0 = 8 - span;
                best = -1.0f; bq = q0;
                for (int q = q0 - span; q <= q0 + span; q++) { float m = coh_metric(c, DPH(0.1f * (float)q), TPH(tau)); Mv[q - q0 + span] = m; if (m > best) { best = m; bq = q; } }
                dfc = 0.1f * (float)bq;
                if (bq > q0 - span && bq < q0 + span) dfc += 0.1f * parab(Mv[bq - q0 + span - 1], Mv[bq - q0 + span], Mv[bq - q0 + span + 1]);
                q0 = rep ? (int)(tau + (tau >= 0 ? 0.5f : -0.5f)) : 0; span = rep ? 2 : 12;
                if (q0 < -12 + span) q0 = -12 + span; else if (q0 > 12 - span) q0 = 12 - span;
                best = -1.0f; bq = q0;
                for (int q = q0 - span; q <= q0 + span; q++) { float m = coh_metric(c, DPH(dfc), TPH((float)q)); Mv[q - q0 + span] = m; if (m > best) { best = m; bq = q; } }
                tau = (float)bq;
                if (bq > q0 - span && bq < q0 + span) tau += parab(Mv[bq - q0 + span - 1], Mv[bq - q0 + span], Mv[bq - q0 + span + 1]);
            }
            int sh = (int)(tau * 0.2f + (tau >= 0 ? 0.5f : -0.5f));
            if (!sh || it == 2 || i0 + sh < 0 || i0 + sh > 2 * FB_PAD) break;
            i0 += sh;
            for (int g = 0; g < FT8_NUM_SYNC; g++) fine_spectra(w, i0, sub, g * FT8_SYNC_OFFSET, g * FT8_SYNC_OFFSET + FT8_LENGTH_SYNC);
        }
        o->dfc = dfc; o->tau = tau; fr = tau * 0.2f;
    }
    float ps = 0, pn = 0; int ns = 0;
    for (int g = 0; g < FT8_NUM_SYNC; g++)
        for (int k = 0; k < FT8_LENGTH_SYNC; k++) {
            int y = g * FT8_SYNC_OFFSET + k, t = kFT8_Costas_pattern[k], bi = 0; float pm = -1.0f;
            for (int j = 0; j < 8; j++) {
                float p = w->csr[y][j] * w->csr[y][j] + w->csi[y][j] * w->csi[y][j];
                if (j == t) ps += p; else pn += p;
                if (p > pm) { pm = p; bi = j; }
            }
            if (bi == t) ns++;
        }
    ps *= 1.0f / 21.0f; pn *= 1.0f / 147.0f;
    o->f0 = (float)bin2 * hb + d0 + dfb + o->dfc; o->t0 = (float)tb + (float)FB_DEC * ((float)i0 + fr);
    o->ps = ps; o->pn = pn; o->R = pn > 0 ? ps / pn : 0.0f; o->nsync = ns; o->i0 = i0; o->sub = sub;
    o->km = km; o->tb = tb; o->rot = d0 + dfb;
    return poll(c) ? -1 : 1;
}

/* the rest of the baseband and the spectra of the data symbols for an acquired candidate, then the phase ramps of
 * the coherent estimate on all 79 symbols; returns 0 or -1 (abort) */
static int fine_data(ctx_t *c, const fsync_t *o)
{
    struct fine_ws *w = c->fw;
    const int SEG = FT8_LENGTH_SYNC * FB_SPS + 2 * FB_PAD, STEP = FT8_SYNC_OFFSET * FB_SPS;
    for (int g = 0; g < 2; g++) {
        if (fine_dc(c, o->km, o->tb, STEP * g + SEG, STEP * (g + 1))) return -1;
        if (o->rot > 0.01f || o->rot < -0.01f) fine_rotate(c, o->rot, STEP * g + SEG, STEP * (g + 1));
        fine_spectra(w, o->i0, o->sub, g * FT8_SYNC_OFFSET + FT8_LENGTH_SYNC, (g + 1) * FT8_SYNC_OFFSET);
        if (poll(c)) return -1;
    }
    if (o->dfc != 0.0f || o->tau != 0.0f) {
        const uint32_t dph = DPH(o->dfc), tph = TPH(o->tau);
        for (int k = 0; k < NSYM; k++)
            for (int j = 0; j < 8; j++) {
                float co, si;
                psc(c, dph * (uint32_t)k + tph * (uint32_t)j, &co, &si);
                float r = w->csr[k][j] * co - w->csi[k][j] * si; w->csi[k][j] = w->csr[k][j] * si + w->csi[k][j] * co; w->csr[k][j] = r;
            }
    }
    return 0;
}

static float f_lni0(float x)                     /* ln I0(x), x >= 0 */
{
    if (x < 3.0f) { float q = 0.25f * x * x; return dm_logf(1.0f + q * (1.0f + q * (0.25f + q * (1.0f / 36.0f + q * (1.0f / 576.0f))))); }
    return x - 0.5f * dm_logf(6.2831853f * x) + 0.125f / x;
}

/* bit metrics of the 58 data symbols from coherent sums over nsym symbols (1..3); norm: divide each by the larger
 * of its two maxima (WSJT-X's fourth set).  kappa (2 A / N) is used by met 1 / 2. */
static void fine_llr(ctx_t *c, int nsym, int norm, float kappa, float *llr)
{
    const struct fine_ws *w = c->fw;
    const int met = norm ? 0 : c->k.met;
    for (int half = 0; half < 2; half++)
        for (int k0 = 0; k0 < 29; k0 += nsym) {
            int nb = 29 - k0 < nsym ? 29 - k0 : nsym, y0 = (half ? 43 : 7) + k0;
            float kr = 0, ki = 0, mg[3][8];                  /* mg[i][v]: max (or sum) over the combinations with symbol i = v */
            for (int q = nb; q < nsym; q++) {                /* known Costas symbols behind a short group */
                int y = y0 + q, t = kFT8_Costas_pattern[y - (half ? 72 : 36)];
                kr += w->csr[y][t]; ki += w->csi[y][t];
            }
            for (int i = 0; i < 3; i++) for (int v = 0; v < 8; v++) mg[i][v] = 0.0f;
            const int n2 = nb >= 2 ? 8 : 1, n3 = nb >= 3 ? 8 : 1;
            float pmx = 0.0f;
            for (int pass = met == 2 ? 0 : 1; pass < 2; pass++) {    /* met 2: first the largest power (for the exponent) */
                for (int a = 0; a < 8; a++) {
                    int ta = kFT8_Gray_map[a];
                    float ar = kr + w->csr[y0][ta], ai = ki + w->csi[y0][ta];
                    for (int b = 0; b < n2; b++) {
                        float br = ar, bi = ai;
                        if (nb >= 2) { int tb = kFT8_Gray_map[b]; br += w->csr[y0 + 1][tb]; bi += w->csi[y0 + 1][tb]; }
                        for (int d = 0; d < n3; d++) {
                            float re = br, im = bi;
                            if (nb >= 3) { int td = kFT8_Gray_map[d]; re += w->csr[y0 + 2][td]; im += w->csi[y0 + 2][td]; }
                            float p = re * re + im * im;
                            if (!pass) { if (p > pmx) pmx = p; continue; }
                            if (met == 2) {
                                float e = dm_expf(f_lni0(kappa * dg_sqrtf(p)) - pmx);
                                mg[0][a] += e; mg[1][b] += e; mg[2][d] += e;
                            } else {
                                if (p > mg[0][a]) mg[0][a] = p;
                                if (p > mg[1][b]) mg[1][b] = p;
                                if (p > mg[2][d]) mg[2][d] = p;
                            }
                        }
                    }
                }
                if (!pass) pmx = f_lni0(kappa * dg_sqrtf(pmx));
            }
            float *o = llr + 3 * (29 * half + k0);
            for (int i = 0; i < nb; i++)
                for (int bit = 0; bit < 3; bit++) {
                    float b1 = 0.0f, b0 = 0.0f;
                    for (int v = 0; v < 8; v++) {
                        float x = mg[i][v];
                        if ((v >> (2 - bit)) & 1) { if (met == 2) b1 += x; else if (x > b1) b1 = x; }
                        else { if (met == 2) b0 += x; else if (x > b0) b0 = x; }
                    }
                    float r;
                    if (met == 2) r = dm_logf(b1 + 1e-30f) - dm_logf(b0 + 1e-30f);
                    else {
                        float a1 = dg_sqrtf(b1), a0 = dg_sqrtf(b0);
                        if (met == 1) r = f_lni0(kappa * a1) - f_lni0(kappa * a0);
                        else if (norm) { float den = a1 > a0 ? a1 : a0; r = den > 0 ? (a1 - a0) / den : 0.0f; }
                        else r = a1 - a0;
                    }
                    o[3 * i + bit] = r;
                }
            if (nsym == 3 && (k0 % 9) == 6) (void)poll(c);
        }
}

/* ---- plausibility class of a payload (ft8dec.h) */
static uint32_t pbits(const uint8_t *p, int pos, int n)
{
    uint32_t v = 0;
    for (int i = pos; i < pos + n; i++) v = (v << 1) | ((p[i >> 3] >> (7 - (i & 7))) & 1u);
    return v;
}
static int st_known(const ft8_state_t *st, const char *call)
{
    if (!st || !call[0]) return 0;
    for (int i = 0; i < FT8_HASH_SLOTS; i++) if (st->e[i].used && heq(st->e[i].call, call)) return 1;
    return 0;
}
static int in_set(char ch, const char *set) { while (*set) if (*set++ == ch) return 1; return 0; }
/* a 28-bit call field: -1 impossible, 0 rare (resolved hash), 1 plain, 2 heard before */
static int call28_class(uint32_t n28, int first, const ft8_state_t *st)
{
    const uint32_t NTOK = 2063592u, M22 = 4194304u;
    if (n28 < NTOK) return first && n28 <= 532443u ? 1 : -1;         /* DE QRZ CQ, CQ nnn, CQ abcd: only as the first field */
    n28 -= NTOK;
    if (n28 < M22) {                                                 /* 22-bit hash: must resolve */
        if (st) for (int i = 0; i < FT8_HASH_SLOTS; i++) if (st->e[i].used && st->e[i].h22 == n28) return 2;
        return -1;
    }
    uint32_t n = n28 - M22;
    char s[7], t[7];
    s[5] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ"[n % 27]; n /= 27; s[4] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ"[n % 27]; n /= 27;
    s[3] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ"[n % 27]; n /= 27; s[2] = (char)('0' + n % 10); n /= 10;
    s[1] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[n % 36]; n /= 36;
    if (n >= 37) return -1;
    s[0] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[n]; s[6] = 0;
    /* suffix: 1..3 letters, no gap */
    if (s[3] == ' ' || (s[4] == ' ' && s[5] != ' ')) return -1;
    /* prefix: letter+letter, digit(2-9)+letter, letter+digit(2-9) of the ITU series that have digits, or one letter;
     * a single-letter country (B F G I K M N R W) may be followed by any digit */
    int d0 = s[0] >= '0' && s[0] <= '9', d1 = s[1] >= '0' && s[1] <= '9';
    if (s[0] == 'Q') return -1;
    if (s[0] == ' ') {
        if (d1 || s[1] == 'Q') return -1;
        if (s[2] < '2' && !in_set(s[1], "BFGIKMNRW")) return -1;
    } else if (d0) {
        if (d1) return -1;
        if (s[0] < '2' && !(s[0] == '1' && (s[1] == 'A' || s[1] == 'B' || s[1] == 'S'))) return -1;   /* 1A, 1B, 1S are on the air */
    } else if (d1) {
        if (in_set(s[0], "BFGIKMNRW")) { /* any digit */ }
        else if (!in_set(s[0], "ACDEHJLPSTVZ") || s[1] < '2') return -1;
    }
    int j = 0;
    for (int i = 0; i < 6; i++) if (s[i] != ' ') t[j++] = s[i];
    t[j] = 0;
    return st_known(st, t) ? 2 : 1;
}
int ft8_msg_class(const uint8_t *p, const ft8_state_t *st)
{
    if (!p) return FT8_CLASS_BAD;
    uint32_t i3 = pbits(p, 74, 3), n3 = pbits(p, 71, 3);
    if (i3 == 1 || i3 == 2) {
        int ca = call28_class(pbits(p, 0, 28), 1, st), cb = call28_class(pbits(p, 29, 28), 0, st);
        uint32_t ra = pbits(p, 28, 1), rb = pbits(p, 57, 1), rr = pbits(p, 58, 1), g = pbits(p, 59, 15);
        if (ca < 0 || cb < 0 || g > 32400u + 105u) return FT8_CLASS_BAD;
        if (ra && pbits(p, 0, 28) < 2063592u) return FT8_CLASS_BAD;  /* "CQ/R" */
        if (ca == 2 || cb == 2) return FT8_CLASS_KNOWN;
        if (i3 == 2 || ra || rb || (rr && g <= 32400u)) return FT8_CLASS_ODD;
        return FT8_CLASS_PLAIN;
    }
    if (i3 == 4) {                                                   /* <hash> + non-standard call */
        char s[12], t[12];
        uint32_t hi = pbits(p, 12, 26), lo = pbits(p, 38, 32);       /* 58 bits */
        for (int i = 10; i >= 0; i--) {                              /* divide the 58-bit number by 38 */
            uint64_t v = ((uint64_t)hi << 32) | lo, q = v / 38u;
            s[i] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ/"[(int)(v - q * 38u)];
            hi = (uint32_t)(q >> 32); lo = (uint32_t)q;
        }
        if (hi || lo) return FT8_CLASS_BAD;
        int a = 0, b = 10, nl = 0, nd = 0, nsl = 0, j = 0;
        while (a <= b && s[a] == ' ') a++;
        while (b >= a && s[b] == ' ') b--;
        if (b - a + 1 < 3 || s[a] == '/' || s[b] == '/') return FT8_CLASS_BAD;
        for (int i = a; i <= b; i++) {
            if (s[i] == ' ') return FT8_CLASS_BAD;
            if (s[i] == '/') nsl++; else if (s[i] <= '9') nd++; else nl++;
            t[j++] = s[i];
        }
        t[j] = 0;
        if (!nl || !nd || nsl > 2) return FT8_CLASS_BAD;
        if (st_known(st, t)) return FT8_CLASS_KNOWN;
        if (!pbits(p, 73, 1)) {                                      /* not a CQ: the 12-bit hash must resolve */
            uint32_t h12 = pbits(p, 0, 12); int ok = 0;
            if (st) for (int i = 0; i < FT8_HASH_SLOTS; i++) if (st->e[i].used && (st->e[i].h22 >> 10) == h12) ok = 1;
            if (!ok) return FT8_CLASS_BAD;
        }
        return FT8_CLASS_ODD;
    }
    if (i3 == 0 && n3 == 5) return FT8_CLASS_ODD;                    /* telemetry */
    if (i3 == 0 && n3 == 0) {                                        /* free text: 71 bits, 13 characters base 42 */
        uint32_t v[3] = { pbits(p, 0, 7), pbits(p, 7, 32), pbits(p, 39, 32) };
        int npunct = 0, ndig = 0, nlet = 0, nsp = 0, a = -1, b = -1;
        char s[13];
        for (int i = 12; i >= 0; i--) {
            uint32_t rem = 0;
            for (int q = 0; q < 3; q++) { uint64_t x = ((uint64_t)rem << 32) | v[q]; v[q] = (uint32_t)(x / 42u); rem = (uint32_t)(x % 42u); }
            s[i] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ+-./?"[rem];
        }
        if (v[0] || v[1] || v[2]) return FT8_CLASS_BAD;
        for (int i = 0; i < 13; i++) if (s[i] != ' ') { if (a < 0) a = i; b = i; }
        if (a < 0) return FT8_CLASS_BAD;
        for (int i = a; i <= b; i++) {
            if (s[i] == ' ') nsp++; else if (s[i] >= 'A') nlet++; else if (s[i] >= '0' && s[i] <= '9') ndig++; else npunct++;
        }
        /* text as people send it: words (a blank inside), mostly letters, hardly any punctuation */
        return (nsp >= 1 && npunct <= 1 && nlet >= 3 && ndig <= nlet) ? FT8_CLASS_ODD : FT8_CLASS_BAD;
    }
    return FT8_CLASS_BAD;                                            /* types this decoder cannot print, undefined types */
}

/* message bits 0..76 of a payload */
static void pay_bits(const uint8_t *p, uint8_t *b) { for (int i = 0; i < 77; i++) b[i] = (uint8_t)((p[i >> 3] >> (7 - (i & 7))) & 1u); }

/* a-priori patterns from the configured calls: kind 1 "CQ ? ?", 2 "MYCALL ? ?", 3 "MYCALL DXCALL ?",
 * 4..6 "MYCALL DXCALL RRR / 73 / RR73" (as WSJT-X's iaptype 1..6) */
static void ap_init(ctx_t *c, const char *my, const char *dx)
{
    struct fine_ws *w = c->fw;
    char txt[40]; ftx_message_t m;
    c->nap = 0;
    if (!my || !my[0]) return;
    for (int kind = 1; kind <= 6; kind++) {
        static const char *tail[7] = { 0, "AA00", "AA00", "AA00", "RRR", "73", "RR73" };
        if (kind >= 3 && (!dx || !dx[0])) break;
        int n = 0;
        const char *a = kind == 1 ? "CQ" : my, *b = kind >= 3 ? dx : "K1ABC";
        for (const char *q = a; *q && n < 12; q++) txt[n++] = *q;
        txt[n++] = ' ';
        for (const char *q = b; *q && n < 26; q++) txt[n++] = *q;
        txt[n++] = ' ';
        for (const char *q = tail[kind]; *q; q++) txt[n++] = *q;
        txt[n] = 0;
        ftx_message_init(&m);
        if (ftx_message_encode(&m, 0, txt) != FTX_MESSAGE_RC_OK || pbits(m.payload, 74, 3) != 1) continue;
        pay_bits(m.payload, w->ap[c->nap].bits);
        w->ap[c->nap].n = (uint8_t)(kind <= 2 ? 29 : kind == 3 ? 58 : 77);
        w->ap[c->nap].kind = (uint8_t)kind;
        c->nap++;
    }
}

/* distance score of an OSD result: 0 = the received word itself, 1 = at the acceptance limit of plain messages.
 * (measured: out/digi/ft8_false.txt) */
static float osd_score(int nh, float dm, float sum_abs)
{
    (void)dm; (void)sum_abs;
    return (float)nh / 36.0f;
}

/* decode attempts on the spectra in the work space.  returns 1 with msg; *how: 10 + set (BP), 20 + set (OSD),
 * 30 + kind (a-priori BP), 40 + kind (a-priori OSD); *score: 0 for BP, else the OSD distance score */
static int fine_decode(ctx_t *c, const fsync_t *fs, ftx_message_t *msg, int *how, float *score)
{
    struct fine_ws *w = c->fw;
    static const uint8_t set_nsym[NSET] = { 1, 2, 3, 1 };
    float A = dg_sqrtf(fs->ps > fs->pn ? fs->ps - fs->pn : 0.05f * fs->pn);
    float kappa = fs->pn > 0 ? 2.0f * A / fs->pn * c->k.scale : 0.0f;
    int built = 0;
    *score = 0.0f;
    for (int s = 0; s < NSET; s++) {
        if (!((c->k.sets | c->k.osd_sets | (c->nap ? c->k.ap_sets : 0)) & (1 << s))) continue;
        fine_llr(c, set_nsym[s], s == 3, kappa, w->llr[s]);
        if (c->k.met == 0 || s == 3) normalize(w->llr[s], c->k.scale);
        built |= 1 << s;
        if (poll(c)) return 0;
        if (!(c->k.sets & (1 << s))) continue;
        int nc = bp(c, w->llr[s], c->k.iters, w->plain);
        int ok = nc == 0 && crc_ok(w->plain, msg);
        LAB(3, s, ok, (float)nc, 0, w->plain);
        if (ok) { *how = 10 + s; return 1; }
        if (poll(c)) return 0;
    }
    if (c->k.osd_sets && fs->R >= c->k.osd_rmin)
        for (int s = 0; s < NSET; s++) {
            if (!(c->k.osd_sets & built & (1 << s))) continue;
            int nh; float dm, sa = 0;
            if (!osd(c, w->llr[s], w->plain, &nh, &dm)) continue;
            if (poll(c)) return 0;
            for (int i = 0; i < FTX_LDPC_N; i++) sa += w->llr[s][i] < 0 ? -w->llr[s][i] : w->llr[s][i];
            int ok = crc_ok(w->plain, msg);
            float sc = osd_score(nh, dm, sa);
            LAB(4, s, ok, (float)nh, dm, w->plain);
            if (!ok) continue;
            int cl = ft8_msg_class(msg->payload, cur_st);
            float lim = cl == FT8_CLASS_KNOWN ? c->k.g_known : cl == FT8_CLASS_PLAIN ? c->k.g_plain : cl == FT8_CLASS_ODD ? c->k.g_odd : 0.0f;
            LAB(5, s, cl, sc, lim, w->plain);
            if (sc > lim) continue;
            *how = 20 + s; *score = sc;
            return 1;
        }
    /* a-priori: the known bits get the largest magnitude of the set */
    for (int a = 0; a < c->nap; a++)
        for (int s = 0; s < NSET; s++) {
            if (!(c->k.ap_sets & built & (1 << s))) continue;
            float mxa = 0;
            for (int i = 0; i < FTX_LDPC_N; i++) { float v = w->llr[s][i] < 0 ? -w->llr[s][i] : w->llr[s][i]; if (v > mxa) mxa = v; }
            mxa *= 1.01f;
            for (int i = 0; i < FTX_LDPC_N; i++) w->work[i] = w->llr[s][i];
            for (int i = 0; i < w->ap[a].n; i++) w->work[i] = w->ap[a].bits[i] ? mxa : -mxa;
            for (int i = 74; i < 77; i++) w->work[i] = w->ap[a].bits[i] ? mxa : -mxa;
            int nc = bp(c, w->work, c->k.iters, w->plain);
            int ok = nc == 0 && crc_ok(w->plain, msg);
            if (ok) {                                        /* BP may have overruled an a-priori bit: then it is not this pattern */
                for (int i = 0; i < w->ap[a].n && ok; i++) if (w->plain[i] != w->ap[a].bits[i]) ok = 0;
            }
            LAB(6, w->ap[a].kind, ok, (float)nc, 0, w->plain);
            if (poll(c)) return 0;
            if (ok && ft8_msg_class(msg->payload, cur_st) != FT8_CLASS_BAD) { *how = 30 + w->ap[a].kind; return 1; }
            if (!c->k.osd_sets || fs->R < c->k.osd_rmin) continue;
            int nh; float dm, sa = 0;
            if (!osd(c, w->work, w->plain, &nh, &dm)) continue;
            if (poll(c)) return 0;
            /* distance over the bits that were not given */
            nh = 0;
            for (int i = 0; i < FTX_LDPC_N; i++) {
                int given = i < w->ap[a].n || (i >= 74 && i < 77);
                if (!given) { sa += w->llr[s][i] < 0 ? -w->llr[s][i] : w->llr[s][i]; if ((w->llr[s][i] > 0) != w->plain[i]) nh++; }
                else if (w->plain[i] != w->ap[a].bits[i]) nh = 1000;
            }
            ok = nh < 1000 && crc_ok(w->plain, msg);
            float sc = osd_score(nh, dm, sa);
            LAB(7, w->ap[a].kind, ok, (float)nh, dm, w->plain);
            if (!ok || ft8_msg_class(msg->payload, cur_st) == FT8_CLASS_BAD || sc > c->k.g_ap) continue;
            *how = 40 + w->ap[a].kind; *score = sc;
            return 1;
        }
    return 0;
}

/* residual frequency (Hz) from the phase steps of the known tones in the spectra of the work space */
static float fine_fref(const struct fine_ws *w, const uint8_t *tones)
{
    float pr = 0, pi = 0;
    for (int k = 1; k < NSYM; k++) {
        float ar = w->csr[k][tones[k]], ai = w->csi[k][tones[k]], br = w->csr[k - 1][tones[k - 1]], bi = w->csi[k - 1][tones[k - 1]];
        pr += ar * br + ai * bi; pi += ai * br - ar * bi;
    }
    if (!(pr > 0) || (pi < 0 ? -pi : pi) > pr) return 0.0f;
    return dm_atan2f(pi, pr) * (1.0f / (6.2831853f * 0.16f));
}

/* subtract a decoded signal from the capture, in place (the stretch of the signal only) */
static int sub_inplace(ctx_t *c, const sig_t *s)
{
    struct fine_ws *w = c->fw;
    const int sub = c->sub, LAG = 3 * sub, RL = 4 * sub;
    const int32_t len = (int32_t)c->src->len;
    const float fscale = 4294967296.0f / (float)c->fs;
    sst_t t;
    zero(&t, sizeof t);
    zero(w->ring, sizeof(float) * (uint32_t)RL);
    int32_t n = s->t0, m = s->t0 - LAG;
    int rin = LAG, rout = 0;
    for (int step = 0; step < NSYM * TOSR + 3; step++) {
        for (int j = 0; j < sub; j++) {
            int32_t i = n + j;
            float v = (i >= 0 && i < len) ? (float)c->pcm[i] * (1.0f / 32768.0f) : 0.0f;
            w->rd[j] = v; w->ring[rin] = v; if (++rin == RL) rin = 0;
        }
        sig_corr(c, s, &t, n, w->rd, sub, fscale);
        n += sub;
        if (step >= 3) {
            sig_sub(c, s, &t, m, w->ring, rout, RL, sub, fscale);
            int ri = rout;
            for (int j = 0; j < sub; j++) {
                int32_t i = m + j;
                if (i >= 0 && i < len) {
                    float v = w->ring[ri] * 32768.0f;
                    int q = (int)(v + (v >= 0 ? 0.5f : -0.5f));
                    c->pcm[i] = (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
                }
                if (++ri == RL) ri = 0;
            }
        }
        m += sub; rout += sub; if (rout >= RL) rout -= RL;
        if ((step & 1) && poll(c)) return -1;
    }
    return 0;
}
/* one candidate in a fine profile: waterfall BP, fine sync, metrics, BP / OSD / a-priori, result, subtraction.
 * returns 1 decoded (also a repeat of a known message), 0 nothing, -1 abort */
static int cand_fine(ctx_t *c, const ftx_waterfall_t *wf, int b_lo, const ftx_candidate_t *cd, int *nfine)
{
    struct fine_ws *w = c->fw;
    ftx_message_t msg;
    fsync_t fs;
    int how = 0, got = 0, have_fs = 0;
    float score = 0.0f;
    float f0c = ((float)(b_lo + cd->freq_offset) + (float)cd->freq_sub / FOSR) * c->df;
    float t0c = (float)c->s0 + ((float)cd->time_offset - 1.0f + (float)cd->time_sub / TOSR) * (float)c->block;
    if (c->k.wfbp && decode_cand(c, wf, cd, &msg, &how)) got = 1;
    LAB(2, got, cd->score, f0c, t0c, cd);
    if (poll(c)) return -1;
    if (!got) {
        int tg = cd->time_offset * TOSR + cd->time_sub, fg = cd->freq_offset * FOSR + cd->freq_sub;
        if (*nfine >= c->k.fine_max) return 0;
        for (int i = 0; i < w->ntried; i++) {                /* the fine search of a neighbour covered this one */
            int dt = tg - w->tried[i].t, dfq = fg - w->tried[i].f;
            if (dt >= -1 && dt <= 1 && dfq >= -1 && dfq <= 1) return 0;
        }
        if (w->ntried < (int)(sizeof w->tried / sizeof w->tried[0])) { w->tried[w->ntried].t = (int16_t)tg; w->tried[w->ntried].f = (int16_t)fg; w->ntried++; }
        (*nfine)++;
        int r = fine_acquire(c, f0c, t0c, &fs);
        if (r < 0) return -1;
        have_fs = 1;
        LAB(8, fs.nsync, fs.i0, fs.R, fs.f0, &fs);
        if (fs.R < c->k.rmin || fs.nsync < c->k.nsync_min) return 0;
        if (fine_data(c, &fs) < 0) return -1;
        if (!fine_decode(c, &fs, &msg, &how, &score)) return c->aborted ? -1 : 0;
    }
    if (seen(c, &msg) || c->nsig >= MAX_SIG) return 1;
    sig_t *s = &c->sig[c->nsig];
    ft8_encode(msg.payload, s->tones);
    if (!have_fs) {
        int r = fine_acquire(c, f0c, t0c, &fs);
        if (r < 0 || fine_data(c, &fs) < 0) return -1;
    }
    float f0, start, snr;
    if (fs.nsync >= 7) {
        f0 = fs.f0 + fine_fref(w, s->tones); start = fs.t0;
        /* SNR as in the waterfall path (tone power over the noise baseline): against the off-air set it agrees with
         * jt9 to 3.5 dB rms, where an estimate from the other seven tones of the fine spectra gave 9 dB rms (those
         * tones hold the neighbours on a busy band and the signal's own leakage when it is strong) */
        float xs = 0, xb = 0;
        const uint8_t *mg = cand_mag(wf, cd);
        for (int k = 0; k < NSYM; k++) {
            int blk = cd->time_offset + k;
            if (blk < 0 || blk >= wf->num_blocks) continue;
            xs += c->lin[mg[k * wf->block_stride + s->tones[k]]];
            xb += c->base[cd->freq_offset + s->tones[k]];
        }
        snr = -24.0f;
        if (xb > 0) {
            float a = xs / xb - 1.0f;
            if (a < 0.001f) a = 0.001f;
            snr = 10.0f * dg_log10f(a) + ft8_tune.snr_off;
            if (snr < -24.0f) snr = -24.0f;
        }
    } else {                                                 /* the fine sync did not lock (cannot happen for a real signal): waterfall estimates */
        float e0 = tone_energy(c, wf, cd, s->tones, 0, 0);
        float dtr = parab(tone_energy(c, wf, cd, s->tones, -1, 0), e0, tone_energy(c, wf, cd, s->tones, 1, 0));
        float dfr = parab(tone_energy(c, wf, cd, s->tones, 0, -1), e0, tone_energy(c, wf, cd, s->tones, 0, 1));
        start = (float)c->s0 + ((float)cd->time_offset - 1.0f + ((float)cd->time_sub + tcal(dtr)) / TOSR) * (float)c->block;
        f0 = ((float)(b_lo + cd->freq_offset) + ((float)cd->freq_sub + dfr) / FOSR) * c->df;
        snr = -24.0f;
    }
    c->dec[c->nsig] = msg;
    c->conf[c->nsig] = score;
    s->t0 = (int32_t)(start + (start >= 0 ? 0.5f : -0.5f));
    s->f0 = f0;
    c->nsig++;
    LAB(9, how, c->nsig - 1, score, snr, &msg);
    char text[FTX_MAX_MESSAGE_LENGTH + 4];
    ftx_message_offsets_t offs;
    text[0] = 0;
    h_ro = how >= 20;                                        /* calls of marginal decodes are not evidence for later ones */
    int trc = ftx_message_decode(&msg, &hash_if, text, &offs);
    h_ro = 0;
    if (trc == FTX_MESSAGE_RC_OK && text[0] && c->nout < c->maxout) {
        ft8_result_t *r = &c->out[c->nout++];
        hcpy(r->msg, text, (int)sizeof r->msg);
        r->freq_hz = f0;
        r->dt_s = start / (float)c->fs - c->nom;
        r->snr_db = snr;
        r->quality = cd->score & 0x3FFF;
    }
    if (sub_inplace(c, s) < 0) return -1;
    return 1;
}
/* digi: end of the fine stage ====================================================================================== */

/* one search+decode round over a waterfall; returns 0, or FT8_ERR_ABORT */
static int round_(ctx_t *c, ftx_waterfall_t *wf, int b_lo, ftx_candidate_t *cand, int new0, int new1)
{
    uint8_t binok[1024], *bo = 0;
    if (new1 > new0 && ft8_tune.near && wf->num_bins <= 1024) {   /* after a subtraction: only where something changed */
        for (int b = 0; b < wf->num_bins; b++) binok[b] = 0;
        for (int j = new0; j < new1; j++) {
            int b0 = (int)(c->sig[j].f0 / c->df) - b_lo;
            for (int b = b0 - 9; b <= b0 + 9; b++) if (b >= 0 && b < wf->num_bins) binok[b] = 1;
        }
        bo = binok;
    }
    int nc = find_candidates(c, wf, c->fw ? c->k.max_cand : ft8_tune.max_cand, cand, c->fw ? c->k.min_score : ft8_tune.min_score, bo);   /* digi: profile */
    if (nc < 0 || poll(c)) return FT8_ERR_ABORT;
    int nfine = 0;                                           /* digi: fine attempts of this round */
    if (c->fw) c->fw->ntried = 0;                            /* digi */
#ifdef FT8_LAB                                               /* digi: test-only (test/ft8_lab.c) */
    nc = lab_cands(c, wf, b_lo, cand, nc);
#endif
    for (int i = 0; i < nc; i++) {
        if (poll(c)) return FT8_ERR_ABORT;
        const ftx_candidate_t *cd = &cand[i];
        ftx_message_t msg;
        int how = 0, dup = 0;
        for (int j = 0; j < i && !dup; j++) {                /* a stronger candidate next to it decoded already */
            const ftx_candidate_t *e = &cand[j];
            if (!(e->score & 0x4000)) continue;              /* marks a decoded candidate (scores are < 0x4000) */
            int dt = (cd->time_offset * TOSR + cd->time_sub) - (e->time_offset * TOSR + e->time_sub);
            int dfq = (cd->freq_offset * FOSR + cd->freq_sub) - (e->freq_offset * FOSR + e->freq_sub);
            if (dt >= -ft8_tune.skip && dt <= ft8_tune.skip && dfq >= -ft8_tune.skip && dfq <= ft8_tune.skip) dup = 1;
        }
        if (dup) continue;
        if (new1 > new0 && ft8_tune.near) {                 /* after a subtraction: only where something changed */
            float fc = ((float)(b_lo + cd->freq_offset) + (float)cd->freq_sub / FOSR) * c->df;
            int near = 0;
            for (int j = new0; j < new1 && !near; j++) { float d = fc - c->sig[j].f0; if (d > -9.0f * c->df && d < 9.0f * c->df) near = 1; }
            if (!near) continue;
        }
        if (c->fw) {                                         /* digi: fine profiles */
            int r = cand_fine(c, wf, b_lo, cd, &nfine);
            if (r < 0) return FT8_ERR_ABORT;
            if (r > 0) cand[i].score |= 0x4000;
            continue;
        }
        int okd = decode_cand(c, wf, cd, &msg, &how);

        DBG("CAND %.2f %.3f %d %d %d %.1f %d\n", ((float)(b_lo + cd->freq_offset) + (float)cd->freq_sub / FOSR) * c->df,
            (float)c->s0 / (float)c->fs + ((float)cd->time_offset - 1.0f + (float)cd->time_sub / TOSR) * (float)c->block / (float)c->fs - c->nom,
            cd->score, dbg_ns, dbg_nh, (double)dbg_dm, okd ? how : 0);
        if (okd) cand[i].score |= 0x4000;
        if (!okd || seen(c, &msg) || c->nsig >= MAX_SIG) continue;
        c->dec[c->nsig] = msg;
        sig_t *s = &c->sig[c->nsig++];
        ft8_encode(msg.payload, s->tones);
        /* refine time / frequency on the waterfall grid */
        float e0 = tone_energy(c, wf, cd, s->tones, 0, 0);
        float dtr = parab(tone_energy(c, wf, cd, s->tones, -1, 0), e0, tone_energy(c, wf, cd, s->tones, 1, 0));
        float dfr = parab(tone_energy(c, wf, cd, s->tones, 0, -1), e0, tone_energy(c, wf, cd, s->tones, 0, 1));
        float tsym = (float)cd->time_offset - 1.0f + ((float)cd->time_sub + tcal(dtr)) / TOSR;
        float start = (float)c->s0 + tsym * (float)c->block;          /* samples */
        s->t0 = (int32_t)(start + (start >= 0 ? 0.5f : -0.5f));
        s->f0 = ((float)(b_lo + cd->freq_offset) + ((float)cd->freq_sub + dfr) / FOSR) * c->df;
        /* SNR: mean tone-bin power over the noise baseline */
        float xs = 0, xb = 0;
        const uint8_t *mg = cand_mag(wf, cd);
        for (int k = 0; k < NSYM; k++) {
            int blk = cd->time_offset + k;
            if (blk < 0 || blk >= wf->num_blocks) continue;
            xs += c->lin[mg[k * wf->block_stride + s->tones[k]]];
            xb += c->base[cd->freq_offset + s->tones[k]];
        }
        float snr = -24.0f;
        if (xb > 0) {
            float a = xs / xb - 1.0f;
            if (a < 0.001f) a = 0.001f;
            snr = 10.0f * dg_log10f(a) + ft8_tune.snr_off;
            if (snr < -24.0f) snr = -24.0f;
        }
        char text[FTX_MAX_MESSAGE_LENGTH + 4];
        ftx_message_offsets_t offs;
        text[0] = 0;
        if (ftx_message_decode(&msg, &hash_if, text, &offs) != FTX_MESSAGE_RC_OK || !text[0]) continue;
        if (c->nout >= c->maxout) continue;
        ft8_result_t *r = &c->out[c->nout++];
        hcpy(r->msg, text, (int)sizeof r->msg);
        r->freq_hz = s->f0;
        r->dt_s = start / (float)c->fs - c->nom;
        r->snr_db = snr;
        r->quality = cd->score & 0x3FFF;
        DBG("  dec sc=%d to=%d ts=%d fo=%d fs=%d how=%d dt%+.2f df%+.2f %s\n", cd->score, cd->time_offset, cd->time_sub, cd->freq_offset, cd->freq_sub, how, (double)dtr, (double)dfr, text);
    }
    return 0;
}

/* digi: ft8_decode is ft8_decode_ex without options (the body below is the owner's ft8_decode with marked changes) */
int ft8_decode(const dsrc_t *src, float f_lo, float f_hi, float nominal_start_s,
               ft8_result_t *out, int maxout, void *work, uint32_t work_len, int (*should_abort)(void),
               ft8_state_t *st)
{
    return ft8_decode_ex(src, f_lo, f_hi, nominal_start_s, out, maxout, work, work_len, should_abort, st, 0);
}

int ft8_decode_ex(const dsrc_t *src, float f_lo, float f_hi, float nominal_start_s,
                  ft8_result_t *out, int maxout, void *work, uint32_t work_len, int (*should_abort)(void),
                  ft8_state_t *st, const ft8_ext_t *ext)
{
    peak = 0;
    if (!src || !src->read || !out || maxout <= 0 || !work || ((uintptr_t)work & 7u) || work_len < FT8_WORK_MIN) return FT8_ERR_ARGS;
    if (src->fs < 6000 || src->fs > 12000 || (src->fs * 4) % 25) return FT8_ERR_ARGS;   /* fs*0.16 integer */
    uintptr_t base = (uintptr_t)work, p = base, end = base + work_len;
    ctx_t *c = (ctx_t *)p;                     p = al8(p + sizeof(ctx_t));
    zero(c, sizeof *c);
    c->src = src; c->ab = should_abort; c->out = out; c->maxout = maxout; c->nom = nominal_start_s;
    c->osd_ord = ft8_tune.osd; c->osd_nt = ft8_tune.osd_nt;  /* digi */
    h_ro = 0;                                                /* digi */
    c->fs = (int)src->fs; c->block = c->fs * 4 / 25; c->sub = c->block / TOSR; c->nfft = c->block * FOSR;
    if ((c->block & 1) || (c->nfft & 3)) return FT8_ERR_ARGS;
    c->N = c->nfft / 2; c->m = c->N;
    while (!(c->m & 1)) c->m >>= 1;
    c->P = c->N / c->m;                                      /* N = P * m, P = 2^a, m odd */
    if (c->m > 15 || c->P < 8) return FT8_ERR_ARGS;
    if (c->P <= 256 && digi_fft_init(&c->fplan, (uint32_t)c->P, c->ftab) != 0) c->fplan.n = 0;   /* digi: else cfft_p */
    c->df = (float)c->fs / (float)c->block;
    c->s0 = (int32_t)((nominal_start_s - 0.5f) * (float)c->fs + (nominal_start_s >= 0.5f ? 0.5f : -0.5f));
    int32_t avail = (int32_t)src->len - c->s0;
    c->nblk = avail <= 0 ? 0 : (int)((avail + c->block - 1) / c->block);
    if (c->nblk > MAX_BLOCKS) c->nblk = MAX_BLOCKS;
    if (c->nblk < NSYM / 2) return 0;                        /* less than half a signal */

    /* band in 6.25 Hz bins: tone 0 in [f_lo, f_hi], tones 0..7 below fs/2 */
    int b_lo = (int)(f_lo / c->df), b_top = (int)(f_hi / c->df + 0.999f) + 8;
    int b_max = (c->N - FOSR) / FOSR;
    if (b_lo < 1) b_lo = 1;
    if (b_top > b_max) b_top = b_max;
    if (b_top - b_lo < 16) return FT8_ERR_ARGS;

    float *qs = (float *)p;                    p = al8(p + sizeof(float) * (uint32_t)(c->nfft / 4 + 1));
    for (int j = 0; j <= c->nfft / 4; j++) { double s, co; dg_sincos(6.283185307179586 * (double)j / (double)c->nfft, &s, &co); qs[j] = (float)s; }
    c->qs = qs;
    {   /* 0.5 dB per step from -120 dB */
        float v = 1e-12f; const float r = 1.12201845f;       /* 10^(0.5/10) */
        for (int i = 0; i < 256; i++) { c->lin[i] = v; c->amp[i] = dg_sqrtf(v); v *= r; }
    }
    gen_init(c);
    bp_init(c);
    for (int i = 0; i <= STAB + STAB / 4; i++) { double sv, cv; dg_sincos(6.283185307179586 * (double)i / STAB, &sv, &cv); c->sn[i] = (float)sv; }
    if (c->block > (int)sizeof c->gidx) return FT8_ERR_ARGS;
    for (int i = 0; i < c->block; i++) c->gidx[i] = (uint8_t)(i * 128 / c->block);
#ifdef FT8_ARENA_SCRATCH
    c->sc = (struct ft8_scratch *)p;  p = al8(p + sizeof(struct ft8_scratch));   /* bp/osd scratch in the arena (not .bss) */
#endif
    /* digi: fine profiles need fs 8000, a writable capture and room for the work space; else the legacy path runs */
    int prof = ext ? ext->profile : FT8_PROF_LEGACY;
    if (prof < 0 || prof >= FT8_NPROF) prof = FT8_PROF_DEFAULT;
    c->k = ft8_knobs[prof];
    int max_cand = ft8_tune.max_cand;
    if (ext && ext->pcm && prof != FT8_PROF_LEGACY && c->fs == 8000 && c->block == FB_BLOCK &&
        al8(p + sizeof(struct fine_ws)) + stream_bytes(c, MAX_SIG) + (uint32_t)(c->nblk * TOSR * FOSR) * 24 + 4096 <= end) {
        c->pcm = ext->pcm;
        c->fw = (struct fine_ws *)p;               p = al8(p + sizeof(struct fine_ws));
        c->osd_ord = c->k.osd_ord; c->osd_nt = c->k.osd_nt;
        if (c->k.max_cand > max_cand) max_cand = c->k.max_cand;
        fine_init(c);
        ap_init(c, ext->mycall, ext->dxcall);
    }
    /* digi: end */
    uintptr_t fixed_end = p;
    /* after the waterfall: max(streaming STFT, candidate heap) */
    uint32_t stream_len = stream_bytes(c, MAX_SIG);
    uint32_t cand_len = (uint32_t)al8((uint32_t)max_cand * sizeof(ftx_candidate_t));   /* digi: was ft8_tune.max_cand */
    uint32_t dec_len = cand_len + (uint32_t)(FTX_LDPC_K * 6 * sizeof(uint32_t));
    uint32_t scratch = stream_len > dec_len ? stream_len : dec_len;
    uint32_t row = (uint32_t)(c->nblk * TOSR * FOSR);
    if (fixed_end + scratch + row * 24 + 512 > end) return FT8_ERR_ARGS;
    int nb_max = (int)((end - fixed_end - scratch - 16) / (row + sizeof(float)));

    cur_st = st;
    if (st) for (int i = 0; i < FT8_HASH_SLOTS; i++) if (st->e[i].used && st->e[i].age < 0xFFFF) st->e[i].age++;

    int rc = 0;
    for (int pb = b_lo; pb + 8 < b_top && !rc; ) {           /* band passes (one if it fits) */
        int nb = b_top - pb;
        if (nb > nb_max) nb = nb_max;
        float *bl = (float *)fixed_end;
        uint8_t *mag = (uint8_t *)al8(fixed_end + sizeof(float) * (uintptr_t)nb);
        uint8_t *scr = (uint8_t *)al8((uintptr_t)mag + (uintptr_t)nb * row);
        uint32_t used = (uint32_t)((uintptr_t)scr + scratch - base);
        if (used > peak) peak = used;
        c->base = bl;
        int first = c->nsig;                                 /* signals of an earlier band pass are not subtracted */
        int newfrom = first;                                 /* signals subtracted for the first time in this pass */
        for (int sp = 0; sp < (c->fw ? c->k.passes : ft8_tune.passes); sp++) {   /* 0: raw audio; then minus everything decoded so far.  digi: profile */
            int nsub = c->nsig - first;
            if (sp > 0 && nsub == 0) break;
            DBG("band %d..%d (%d bins) pass %d: subtract %d, nblk %d, wf %u B, peak %u\n", pb, pb + nb, nb, sp, nsub, c->nblk, nb * row, used);
            rc = build_wf(c, pb, nb, mag, scr, c->sig + first, sp && !c->fw ? nsub : 0);   /* digi: fine profiles have subtracted in place already */
            if (rc) break;
            ftx_waterfall_t wf;
            wf.max_blocks = c->nblk; wf.num_blocks = c->nblk; wf.num_bins = nb; wf.time_osr = TOSR; wf.freq_osr = FOSR;
            wf.mag = mag; wf.block_stride = TOSR * FOSR * nb; wf.protocol = FTX_PROTOCOL_FT8;
            if (sp == 0) baseline(c, &wf, bl, (float *)scr);
#ifdef FT8_DEBUG
            for (int i = first; i < c->nsig; i++) {          /* signal power left at each decoded signal (dB over noise) */
                const sig_t *g = &c->sig[i];
                float tq = ((float)(g->t0 - c->s0) / (float)c->block + 1.0f) * TOSR, fq = (g->f0 / c->df - (float)pb) * FOSR;
                int tr = (int)(tq + 0.5f), fr = (int)(fq + 0.5f);
                ftx_candidate_t cd; cd.time_offset = (int16_t)(tr >> 1); cd.time_sub = (uint8_t)(tr & 1); cd.freq_offset = (int16_t)(fr >> 1); cd.freq_sub = (uint8_t)(fr & 1);
                if (cd.freq_offset < 0 || cd.freq_offset + 8 > nb) continue;
                float e = tone_energy(c, &wf, &cd, g->tones, 0, 0) / NSYM, nz = bl[cd.freq_offset + 3];
                DBG("SUBCHK pass %d sig %d f %.1f: %.1f dB over noise\n", sp, i, (double)g->f0, (double)(10.0f * dg_log10f(e / nz)));
            }
#endif
            int before = c->nsig;
            c->w = (uint32_t (*)[6])(scr + cand_len);
            rc = round_(c, &wf, pb, (ftx_candidate_t *)scr, sp ? newfrom : 0, sp ? before : 0);
            newfrom = before;
            if (rc || c->nsig == before) break;
        }
        if (rc || pb + nb >= b_top) break;
        pb += nb - 7;                                        /* next band pass: tone-0 bins not covered yet */
    }
    cur_st = 0;
    if (rc == FT8_ERR_ABORT) return c->nout > 0 ? c->nout : FT8_ERR_ABORT;
    if (rc == FT8_ERR_IO) return c->nout > 0 ? c->nout : FT8_ERR_IO;
    if (rc) return rc;
    return c->nout;
}
