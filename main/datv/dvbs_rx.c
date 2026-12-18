/* dvbs_rx.c - DVB-S (EN 300 421) receiver: IQ samples -> transport-stream packets.  See dvbs.h.
 * Copyright (C) 2026 SQ6EMM and the open705 contributors.  GPL-3.0-or-later.  Own code, written from the standard.
 * Freestanding: no libc, no libm (own sine / arctangent / logarithm approximations below).
 *
 * Sample-rate path (integer, per input sample): shift, NCO mixer, write into the matched-filter window; at every
 * half-symbol strobe one dot product with the polyphase RRC row of the strobe's sub-sample position.
 * Symbol-rate path (float): AGC, Gardner, frequency estimate / phase loop, soft bits, FEC.
 * Stages: 0 timing + AGC settle; 1..3 fourth-power frequency estimates with lags 1, 4, 16 symbols (each covers the
 * error left by the one before); 4 phase loop pull-in; 5 tracking + decoding. */
#include "dvbs.h"

#define PI 3.14159265358979323846
#define N_SETTLE 1500u            /* symbols of stage 0 */
#define N_EST    4096u            /* symbols per frequency estimate */
#define N_FLUSH  48u              /* symbols ignored after a frequency step (filter + loop transients) */
#define N_PULL   1500u            /* symbols of stage 4 */
#define TRIAL_BITS (8u * 1632u)   /* decoded bits a trial may take to show 5 sync bytes in a row */
#define SYNC_HITS 5

/* ------------------------------------------------------------------ small math */
static double dv_sin(double x)
{
    double k = x / (2 * PI); long long n = (long long)(k + (k >= 0 ? 0.5 : -0.5));
    x -= (double)n * 2 * PI;                              /* -pi .. pi */
    if (x > PI / 2) x = PI - x; else if (x < -PI / 2) x = -PI - x;
    double x2 = x * x;
    return x * (1 + x2 * (-1.0 / 6 + x2 * (1.0 / 120 + x2 * (-1.0 / 5040 + x2 * (1.0 / 362880 + x2 * (-1.0 / 39916800 + x2 * (1.0 / 6227020800.0)))))));
}
static double dv_cos(double x) { return dv_sin(x + PI / 2); }
static double dv_abs(double x) { return x < 0 ? -x : x; }

static float dv_atan2(float y, float x)                  /* error < 2e-4 rad */
{
    float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
    if (mx == 0) return 0;
    float a = mn / mx, s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0) r = 3.14159274f - r;
    return y < 0 ? -r : r;
}

static float dv_log10(float x)                           /* error < 0.01 */
{
    union { float f; uint32_t u; } v = { x };
    if (x <= 0) return -30;
    int e = (int)((v.u >> 23) & 255) - 127;
    v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;             /* 1 .. 2 */
    float m = v.f - 1;
    float l2 = m * (1.4424f + m * (-0.7034f + m * (0.3604f - m * 0.0994f)));
    return ((float)e + l2) * 0.30103f;
}

static double rrc(double t, double a)                    /* root raised cosine impulse response, unit energy, symbol period 1 */
{
    if (dv_abs(t) < 1e-9) return 1 - a + 4 * a / PI;
    if (dv_abs(dv_abs(4 * a * t) - 1) < 1e-9) return a / 1.4142135623730951 * ((1 + 2 / PI) * dv_sin(PI / (4 * a)) + (1 - 2 / PI) * dv_cos(PI / (4 * a)));
    return (dv_sin(PI * t * (1 - a)) + 4 * a * t * dv_cos(PI * t * (1 + a))) / (PI * t * (1 - 16 * a * a * t * t));
}

static void loop_gains(float bnt, float *kp, float *ki)  /* second-order loop, damping 0.707, noise bandwidth bnt (per symbol) */
{
    float th = bnt / 1.06f, d = 1 + 1.414f * th + th * th;
    *kp = 2.828f * th / d; *ki = 4 * th * th / d;
}

/* ------------------------------------------------------------------ init */
static void acq_restart(dvbs_rx_t *r)
{
    r->stage = 0; r->stage_n = 0; r->dph = 0; r->tper = r->tper0;
    r->wn = 0; r->fai = r->faq = 0;
    r->synced = 0; r->trial_bits = 0; r->nsoft = 0; r->pstep = 0; r->skip = 0; r->trial = 0;
    r->st.lock = 0;
    for (unsigned i = 0; i < sizeof r->hist; i++) r->hist[i] = 0;
}

int dvbs_rx_init(dvbs_rx_t *r, uint32_t fs, uint32_t symrate, dvbs_rate_t rate, dvbs_ts_cb cb, void *user)
{
    if (!symrate || 4 * (uint64_t)fs < 5 * (uint64_t)symrate || fs > 8 * (uint64_t)symrate) return -1;
    { uint8_t *p = (uint8_t *)r; for (unsigned i = 0; i < sizeof *r; i++) p[i] = 0; }
    double sps = (double)fs / symrate;
    r->fs = fs; r->symrate = symrate; r->cb = cb; r->user = user; r->rate_cfg = (uint8_t)rate;
    r->rate = (uint8_t)((unsigned)rate < 5 ? rate : DVBS_R12);
    r->st.rate = (dvbs_rate_t)r->rate;
    unsigned nt = ((unsigned)(10 * sps) + 7u) & ~7u;
    if (nt < 16) nt = 16;
    if (nt > DVBS_MF_MAXTAPS) nt = DVBS_MF_MAXTAPS;
    r->nt = (uint16_t)nt;
    /* row p, tap j (j = 0 oldest sample of the window): the output lies p / 64 samples before the newest sample and
     * nt / 2 samples further back (the filter's delay); sample k = nt - 1 - j back from the newest */
    double peak = 0;
    for (int pass = 0; pass < 2; pass++)
        for (unsigned p = 0; p < DVBS_MF_PHASES; p++) {
            double sum = 0;
            for (unsigned j = 0; j < nt; j++) {
                double k = (double)(nt - 1 - j), v = rrc((k - (double)p / DVBS_MF_PHASES - nt / 2) / sps, 0.35);
                sum += dv_abs(v);
                if (pass) { double q = v * 32000.0 / peak; r->h[p][j] = (int16_t)(q + (q >= 0 ? 0.5 : -0.5)); }
            }
            if (!pass && sum > peak) peak = sum;
        }
    for (int i = 0; i < 1024; i++) { double c = 16384.0 * dv_cos(2 * PI * i / 1024.0); r->nco[i] = (int16_t)(c + (c >= 0 ? 0.5 : -0.5)); }
    r->tper0 = (int32_t)(sps / 2 * 16777216.0 + 0.5); r->tper = r->td = r->tper0;
    r->g = 1e-7f; r->m1 = 1; r->m2 = 1.2f;
    dvbs_vit_init(&r->vit);
    acq_restart(r);
    return 0;
}

/* ------------------------------------------------------------------ FEC side: bits -> packets */
static void sync_lost(dvbs_rx_t *r)
{
    r->synced = 0; r->trial_bits = 0; r->st.relocks++;
    r->st.lock &= ~(DVBS_LOCK_SYNC | DVBS_LOCK_TS);
    for (unsigned i = 0; i < sizeof r->hist; i++) r->hist[i] = 0;
}

static void packet(dvbs_rx_t *r)
{
    uint8_t ts[DVBS_TS_LEN];
    if (r->deint_fill < 11) { r->deint_fill++; return; }             /* the deinterleaver still holds bytes from before the lock */
    int rc = dvbs_rs_decode(r->pkt);
    if (rc >= 0 && r->pkt[0] != 0x47 && r->pkt[0] != 0xB8) rc = -1; /* a valid word without a sync byte: a wrong decode */
    if (rc >= 0) {
        r->rsfail = 0;
        if (r->pkt[0] == 0xB8) { r->group = 0; r->group_ok = 1; }
        else if (r->group == 0) r->group_ok = 0;                    /* 47 where the inverted sync belongs: phase unknown */
    } else if (++r->rsfail >= 24) { sync_lost(r); return; }
    if (!r->group_ok) return;
    const uint8_t *prbs = dvbs_prbs() + r->group * 188u;
    ts[0] = 0x47;
    for (int i = 1; i < DVBS_TS_LEN; i++) ts[i] = r->pkt[i] ^ prbs[i - 1];
    r->group = (r->group + 1) & 7;
    r->st.lock |= DVBS_LOCK_TS;
    r->st.packets++;
    if (rc < 0) { ts[1] |= 0x80; r->st.uncorrectable++; } else r->st.corrected_bytes += (uint32_t)rc;
    if (r->cb) r->cb(r->user, ts, rc);
}

static void next_trial(dvbs_rx_t *r)
{
    const dvbs_punct_t *pp = dvbs_punct((dvbs_rate_t)r->rate);
    unsigned nph = 0;
    for (unsigned s = 0; s < pp->n; s++) nph += pp->px[s] + pp->py[s];
    nph /= 2;                                            /* symbols per puncturing period = alignments to try */
    r->trial_bits = 0;
    for (unsigned i = 0; i < sizeof r->hist; i++) r->hist[i] = 0;
    r->skip = 1;                                         /* drop one symbol: the next alignment */
    if (++r->trial < nph) return;
    r->trial = 0;
    r->rot ^= 1;
    if (r->rot) return;
    if (r->rate_cfg == DVBS_RAUTO) {
        r->rate = (uint8_t)((r->rate + 1) % 5); r->pstep = 0; r->nsoft = 0;
        r->st.rate = (dvbs_rate_t)r->rate;
        if (r->rate) return;
    }
    r->conj ^= 1;
    if (r->conj) return;
    if (++r->lost_n >= 2) { r->lost_n = 0; r->st.relocks++; acq_restart(r); }    /* everything tried twice: start again */
}

static void bit_in(dvbs_rx_t *r, unsigned b)
{
    if (!r->synced) {
        unsigned p = r->bitpos;
        r->bitpos = (uint16_t)(p == 1631 ? 0 : p + 1);
        r->sr = (uint8_t)(r->sr << 1 | b);
        if (r->sr == 0x47 || r->sr == 0xB8) {
            r->hb[p] = (uint8_t)(r->hb[p] << 1 | (r->sr == 0xB8));
            if (++r->hist[p] >= SYNC_HITS) {             /* 5 sync bytes 1632 bits apart: at most one of them is the inverted one */
                unsigned f = r->hb[p] & 31, nb8 = 0;
                while (f) { nb8 += f & 1; f >>= 1; }
                r->inv = (uint8_t)(nb8 >= 3);            /* mostly B8: the data are inverted (constellation turned by 180 degrees) */
                r->synced = 1; r->nbit = 0; r->cur = 0; r->badsync = 0; r->rsfail = 0;
                r->deint_fill = 0; r->group_ok = 0; r->group = 0; r->lost_n = 0;
                dvbs_ilv_init(&r->ilv, 1);
                r->pkt[0] = dvbs_ilv_byte(&r->ilv, (uint8_t)(r->inv ? r->sr ^ 0xFF : r->sr));
                r->bytepos = 1;
                r->st.lock |= DVBS_LOCK_SYNC;
                return;
            }
        } else r->hist[p] = 0;
        if (++r->trial_bits >= TRIAL_BITS) next_trial(r);
        return;
    }
    r->cur = (uint8_t)(r->cur << 1 | (b ^ r->inv));
    if (++r->nbit < 8) return;
    r->nbit = 0;
    if (r->bytepos == 0) {
        if (r->cur == 0x47 || r->cur == 0xB8) r->badsync = 0;
        else if (++r->badsync >= 8) { sync_lost(r); return; }
    }
    r->pkt[r->bytepos] = dvbs_ilv_byte(&r->ilv, r->cur);
    if (++r->bytepos == DVBS_RS_LEN) { r->bytepos = 0; packet(r); }
}

static void soft_in(dvbs_rx_t *r, float zi, float zq)
{
    uint8_t out[DVBS_VIT_BL];
    const dvbs_punct_t *pp = dvbs_punct((dvbs_rate_t)r->rate);
    if (r->skip) { r->skip--; return; }
    if (r->conj) zq = -zq;
    if (r->rot) { float t = zi; zi = -zq; zq = t; }
    float k = 6.0f / (r->m1 > 0.2f ? r->m1 : 0.2f);
    int ui = (int)(8.0f - zi * k), uq = (int)(8.0f - zq * k);        /* bit 1 = negative axis; 0..15, clipped at 1.25 x the amplitude */
    r->softq[r->nsoft++] = (uint8_t)(ui < 0 ? 0 : ui > 15 ? 15 : ui);
    r->softq[r->nsoft++] = (uint8_t)(uq < 0 ? 0 : uq > 15 ? 15 : uq);
    for (;;) {
        unsigned s = r->pstep, need = pp->px[s] + pp->py[s], q = 0, ux = 0, ex = 0, uy = 0, ey = 0;
        if (r->nsoft < need) break;
        if (pp->px[s]) { ux = r->softq[q++]; ex = 15; }
        if (pp->py[s]) { uy = r->softq[q++]; ey = 15; }
        r->nsoft = (uint8_t)(r->nsoft - need);
        for (unsigned i = 0; i < r->nsoft; i++) r->softq[i] = r->softq[i + need];
        r->pstep = (uint8_t)(s + 1 == pp->n ? 0 : s + 1);
        int n = dvbs_vit_step(&r->vit, ux, ex, uy, ey, out);
        for (int i = 0; i < n; i++) bit_in(r, out[i]);
    }
}

/* ------------------------------------------------------------------ symbol rate */
static void symbol(dvbs_rx_t *r, float zi, float zq)
{
    float pw = zi * zi + zq * zq;
    /* AGC to a mean power of 2 (constellation points at +-1 +-j when the noise is small) */
    { float e = 1.0f - 0.5f * pw; if (e < -1) e = -1; r->g *= 1 + (r->stage ? 0.002f : 0.02f) * e; }
    /* Gardner: (previous - current) x the sample between them; drives the strobe to the symbol centre */
    { float e = (r->zpi - zi) * r->zmi + (r->zpq - zq) * r->zmq;
      if (e > 2) e = 2; else if (e < -2) e = -2;
      float tp = (float)r->tper0 * 2;                    /* one symbol in Q24 samples */
      r->td += (int32_t)(r->tkp * e * tp);
      r->tper += (int32_t)(r->tki * e * tp * 0.5f); }
    r->zpi = zi; r->zpq = zq;
    r->st.symbols++;
    r->stage_n++;
    switch (r->stage) {
    case 0:
        if (r->stage_n == 1) { r->tkp = 0.02f; r->tki = 4e-5f; }
        if (r->stage_n >= N_SETTLE) { r->stage = 1; r->stage_n = 0; r->wn = 0; r->fai = r->faq = 0; r->st.lock |= DVBS_LOCK_TIMING; r->tkp = 0.008f; r->tki = 6e-6f; }
        break;
    case 1: case 2: case 3: {
        static const uint8_t LAG[4] = { 0, 1, 4, 16 };
        unsigned L = LAG[r->stage];
        if (r->stage_n <= N_FLUSH) break;
        float ai = zi * zi - zq * zq, aq = 2 * zi * zq, wi = ai * ai - aq * aq, wq = 2 * ai * aq;      /* z^4: the modulation is gone */
        unsigned n = r->stage_n - N_FLUSH - 1, k = n & 15;
        if (n >= L) { float pi_ = r->wri[(n - L) & 15], pq = r->wrq[(n - L) & 15]; r->fai += wi * pi_ + wq * pq; r->faq += wq * pi_ - wi * pq; }
        r->wri[k] = wi; r->wrq[k] = wq;
        if (n + 1 >= N_EST) {
            float cyc = dv_atan2(r->faq, r->fai) / (float)(2 * PI * 4) / (float)L;      /* cycles per symbol left on the symbols */
            r->dph += (uint32_t)(int32_t)((double)cyc * r->symrate / r->fs * 4294967296.0);
            r->fai = r->faq = 0; r->stage_n = 0;
            if (++r->stage == 4) { loop_gains(0.01f, &r->pll_kp, &r->pll_ki); r->st.lock |= DVBS_LOCK_CARRIER; }
        }
        break; }
    default: {
        /* decision-directed phase error: for a point (1 + j) e^(j phi) this is 2 sin(phi) */
        float e = 0.5f * ((zi > 0 ? zq : -zq) - (zq > 0 ? zi : -zi));
        if (e > 1) e = 1; else if (e < -1) e = -1;
        r->ph += (uint32_t)(int32_t)(r->pll_kp * e * (float)(4294967296.0 / (2 * PI)));
        r->dph += (uint32_t)(int32_t)((double)(r->pll_ki * e) * r->symrate / r->fs * (4294967296.0 / (2 * PI)));
        float ac = 0.5f * ((zi < 0 ? -zi : zi) + (zq < 0 ? -zq : zq));
        r->m1 += 0.002f * (ac - r->m1); r->m2 += 0.002f * (0.5f * pw - r->m2);
        if (r->stage == 4) { if (r->stage_n >= N_PULL) { r->stage = 5; loop_gains(0.004f, &r->pll_kp, &r->pll_ki); r->tkp = 0.004f; r->tki = 2e-6f; } }
        else soft_in(r, zi, zq);
        break; }
    }
}

/* ------------------------------------------------------------------ sample rate */
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
static inline void mf_dot(const int16_t *xi, const int16_t *xq, const int16_t *h, unsigned n, int32_t *oi, int32_t *oq)
{
    int32x4_t ai = vdupq_n_s32(0), aq = ai;
    for (unsigned k = 0; k < n; k += 8) {
        int16x8_t c = vld1q_s16(h + k), a = vld1q_s16(xi + k), b = vld1q_s16(xq + k);
        ai = vmlal_s16(ai, vget_low_s16(a), vget_low_s16(c)); ai = vmlal_s16(ai, vget_high_s16(a), vget_high_s16(c));
        aq = vmlal_s16(aq, vget_low_s16(b), vget_low_s16(c)); aq = vmlal_s16(aq, vget_high_s16(b), vget_high_s16(c));
    }
    int32x2_t si = vadd_s32(vget_low_s32(ai), vget_high_s32(ai)), sq = vadd_s32(vget_low_s32(aq), vget_high_s32(aq));
    *oi = vget_lane_s32(vpadd_s32(si, si), 0); *oq = vget_lane_s32(vpadd_s32(sq, sq), 0);
}
#else
static inline void mf_dot(const int16_t *xi, const int16_t *xq, const int16_t *h, unsigned n, int32_t *oi, int32_t *oq)
{
    int32_t ai = 0, aq = 0;
    for (unsigned k = 0; k < n; k++) { ai += xi[k] * h[k]; aq += xq[k] * h[k]; }
    *oi = ai; *oq = aq;
}
#endif

static inline int32_t sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

static void level(dvbs_rx_t *r)                          /* every 1024 pairs: keep the mean |component| after the shift near 2000 */
{
    uint32_t mean = r->lvl_acc / 2048u;
    int sh = r->sh;
    r->lvl_acc = 0; r->lvl_n = 0;
    if (!r->sh_set) {
        sh = 0;
        while (sh < 12 && (mean << sh) < 1448u) sh++;
        while (sh > -8 && (sh >= 0 ? mean << sh : mean >> -sh) >= 2896u) sh--;
        r->sh_set = 1;
    } else {
        uint32_t m = sh >= 0 ? mean << sh : mean >> -sh;
        if (m < 900u && sh < 12) sh++; else if (m > 5000u && sh > -8) sh--;
    }
    if (sh != r->sh) {                                   /* the symbol AGC takes the step out at once */
        int d = sh - r->sh;
        while (d > 0) { r->g *= 0.5f; d--; }
        while (d < 0) { r->g *= 2.0f; d++; }
        r->sh = (int8_t)sh;
    }
}

static inline void sample(dvbs_rx_t *r, int32_t xi, int32_t xq)
{
    unsigned nt = r->nt;
    r->lvl_acc += (uint32_t)(xi < 0 ? -xi : xi) + (uint32_t)(xq < 0 ? -xq : xq);
    if (++r->lvl_n == 1024) level(r);
    if (r->sh >= 0) { xi = sat16(xi << r->sh); xq = sat16(xq << r->sh); } else { xi >>= -r->sh; xq >>= -r->sh; }
    unsigned a = r->ph >> 22;
    int32_t c = r->nco[a], s = r->nco[(a + 768) & 1023];
    int32_t yi = sat16((xi * c + xq * s) >> 14), yq = sat16((xq * c - xi * s) >> 14);     /* x e^(-j theta) */
    r->ph += r->dph;
    unsigned w = r->wp + 1u; if (w == nt) w = 0;
    r->wp = (uint16_t)w;
    r->bi[w] = r->bi[w + nt] = (int16_t)yi; r->bq[w] = r->bq[w + nt] = (int16_t)yq;
    r->td -= 1 << 24;
    while (r->td <= 0) {
        int32_t oi, oq;
        unsigned p = (uint32_t)(-r->td) >> 18;           /* the strobe lies p / 64 samples before the newest sample */
        if (p > DVBS_MF_PHASES - 1) p = DVBS_MF_PHASES - 1;
        mf_dot(r->bi + w + 1, r->bq + w + 1, r->h[p], nt, &oi, &oq);
        r->td += r->tper;
        float zi = r->g * (float)oi, zq = r->g * (float)oq;
        if (!r->half) { r->zmi = zi; r->zmq = zq; r->half = 1; }
        else { r->half = 0; symbol(r, zi, zq); }
    }
}

void dvbs_rx_s8(dvbs_rx_t *r, const int8_t *iq, uint32_t npairs)
{
    for (uint32_t i = 0; i < npairs; i++) sample(r, iq[2 * i], iq[2 * i + 1]);
}

void dvbs_rx_s16(dvbs_rx_t *r, const int16_t *iq, uint32_t npairs)
{
    for (uint32_t i = 0; i < npairs; i++) sample(r, iq[2 * i], iq[2 * i + 1]);
}

void dvbs_rx_stats(const dvbs_rx_t *r, dvbs_stats_t *out)
{
    *out = r->st;
    out->rate = (dvbs_rate_t)r->rate; out->rot90 = r->rot; out->inverted_iq = r->conj; out->inverted_data = r->inv;
    float n = r->m2 - r->m1 * r->m1, mer = n > 1e-3f * r->m2 ? r->m1 * r->m1 / n : 1000.0f;
    out->mer_db = 10 * dv_log10(mer);
    out->ber_in = r->vit.ber_bits ? (float)r->vit.ber_errs / (float)r->vit.ber_bits : 0;
    out->carrier_hz = (float)((double)(int32_t)r->dph * r->fs / 4294967296.0);
    out->timing_ppm = (float)(((double)r->tper0 / r->tper - 1) * 1e6);
}
