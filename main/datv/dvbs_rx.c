/* dvbs_rx.c - DVB-S (EN 300 421) receiver: IQ samples -> transport-stream packets.  See dvbs.h.
 * Copyright (C) 2026 SQ6EMM and the open705 contributors.  GPL-3.0-or-later.  Own code, written from the standard.
 * Freestanding: no libc, no libm (own sine / arctangent / logarithm approximations below).
 *
 * Sample-rate path (integer, per input sample): shift, NCO mixer, write into the matched-filter window; at every
 * half-symbol strobe one dot product with the polyphase RRC row of the strobe's sub-sample position.
 * Symbol-rate path (float): AGC, Gardner, frequency estimate / phase loop, soft bits, FEC.
 * Stages: 0 timing + AGC settle; 1..4 fourth-power frequency estimates with lags 1, 3, 9, 27 symbols (each covers the
 * error left by the one before); 5 phase loop pull-in; 6 tracking + decoding. */
#include "dvbs.h"
#ifdef DVBS_TRACE                    /* host debugging: the search and lock events on stdout */
#include <stdio.h>
#define TR(...) printf(__VA_ARGS__)
#else
#define TR(...) ((void)0)
#endif

#define PI 3.14159265358979323846
#define N_SETTLE 1500u            /* symbols of stage 0 */
#define N_EST    4096u            /* symbols per frequency estimate (twice as many for the first) */
#define N_FLUSH  48u              /* symbols ignored after a frequency step (filter + loop transients) */
#define N_PULL   1500u            /* symbols of stage 4 */
#define ST_PULL   5                /* stages: 0 settle, 1..4 frequency estimates, 5 phase loop pull-in, 6 tracking + decoding */
#define ST_TRACK  6
#define TRIAL_BITS (8u * 1632u)   /* decoded bits a trial may take to show 5 sync bytes in a row */
#define SYNC_HITS 5

/* ------------------------------------------------------------------ small math */
static double dv_sin(double x)
{
    double k = x / (2 * PI); int n = (int)(k + (k >= 0 ? 0.5 : -0.5));   /* (int: one VFP instruction on the target; long long would call libgcc) */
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
static void set_rate(dvbs_rx_t *r, unsigned rate)       /* the puncturing pattern as bit masks over the period */
{
    const dvbs_punct_t *pp = dvbs_punct((dvbs_rate_t)rate);
    r->rate = (uint8_t)rate; r->st.rate = (dvbs_rate_t)rate; r->pn = pp->n; r->pxm = r->pym = 0;
    for (unsigned s = 0; s < pp->n; s++) { r->pxm |= (uint8_t)(pp->px[s] << s); r->pym |= (uint8_t)(pp->py[s] << s); }
    r->pstep = 0; r->nsoft = 0; r->sq = 0;
}

static void acq_restart(dvbs_rx_t *r)
{
    r->stage = 0; r->stage_n = 0; r->dph = 0; r->pph = 0; r->pfr = 0; r->tper = r->tper0; r->tper_avg = 0; r->sq = 0; r->nrec = 0;
    r->fai = r->faq = 0;
    r->synced = 0; r->trial_bits = 0; r->nsoft = 0; r->pstep = 0; r->skip = 0; r->trial = 0;
    r->st.lock = 0;
    for (unsigned i = 0; i < sizeof r->hist; i++) r->hist[i] = 0;
}

void (*dvbs_idle)(void);
int dvbs_rx_init(dvbs_rx_t *r, uint32_t fs, uint32_t symrate, dvbs_rate_t rate, dvbs_ts_cb cb, void *user)
{
    if (!symrate || 4 * (uint64_t)fs < 5 * (uint64_t)symrate || fs > 8 * (uint64_t)symrate) return -1;
    { uint8_t *p = (uint8_t *)r; for (unsigned i = 0; i < sizeof *r; i++) p[i] = 0; }
    double sps = (double)fs / symrate;
    r->fs = fs; r->symrate = symrate; r->cb = cb; r->user = user; r->rate_cfg = (uint8_t)rate;
    set_rate(r, (unsigned)rate < 5 ? (unsigned)rate : DVBS_R12);

    unsigned nt = ((unsigned)(10 * sps) + 7u) & ~7u;
    if (nt < 16) nt = 16;
    if (nt > DVBS_MF_MAXTAPS) nt = DVBS_MF_MAXTAPS;
    r->nt = (uint16_t)nt;
    /* row p, tap j (j = 0 oldest sample of the window): the output lies p / 64 samples before the newest sample and
     * nt / 2 samples further back (the filter's delay); sample k = nt - 1 - j back from the newest */
    double peak = 0;
    for (int pass = 0; pass < 2; pass++)
        for (unsigned p = 0; p < DVBS_MF_PHASES; p++) {
            if (dvbs_idle) dvbs_idle();
            double sum = 0;
            for (unsigned j = 0; j < nt; j++) {
                double k = (double)(nt - 1 - j), v = rrc((k - (double)p / DVBS_MF_PHASES - nt / 2) / sps, 0.35);
                sum += dv_abs(v);
                if (pass) { double q = v * 32000.0 / peak; r->h[p][j] = (int16_t)(q + (q >= 0 ? 0.5 : -0.5)); }
            }
            if (!pass && sum > peak) peak = sum;
        }
    for (int i = 0; i < 1024; i++) { double c = 16384.0 * dv_cos(2 * PI * i / 1024.0); r->nco[i] = (int16_t)(c + (c >= 0 ? 0.5 : -0.5)); if (dvbs_idle && !(i & 63)) dvbs_idle(); }
    r->tper0 = (int32_t)(sps / 2 * 16777216.0 + 0.5); r->tper = r->td = r->tper0;
    r->g = 1e-7f; r->m1 = 1; r->m2 = 1.2f; r->ksoft = 6.0f; r->agc_k = 0.02f;
    r->k_front = (float)((double)symrate / fs * 4294967296.0);       /* cycles per symbol -> mixer phase step per sample */
    r->k_gard = (float)r->tper0 * 2;                                 /* one symbol in Q24 samples */
    dvbs_vit_init(&r->vit);
    acq_restart(r);
    return 0;
}

/* ------------------------------------------------------------------ FEC side: bits -> packets */
static void sync_lost(dvbs_rx_t *r)
{
    TR("  [%u] sync lost: badsync %u rsfail %u\n", r->st.symbols, r->badsync, r->rsfail);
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
    unsigned nph = 0, nb = 0;
    for (unsigned s = 0; s < pp->n; s++) nb += pp->px[s] + pp->py[s];
    nph = (nb & 1) ? nb : nb / 2;                        /* symbols until the pattern repeats on a symbol boundary = alignments to try */
    TR("  [%u] next trial (rate %u rot %u conj %u trial %u) pfr %d dph %d m1 %.3f m2 %.3f ber %u/%u\n", r->st.symbols, r->rate, r->rot, r->conj, r->trial, (int)r->pfr, (int)r->dph, (double)r->m1, (double)r->m2, r->vit.ber_errs, r->vit.ber_bits);
    r->trial_bits = 0;
    for (unsigned i = 0; i < sizeof r->hist; i++) r->hist[i] = 0;
    r->skip = 1;                                         /* drop one symbol: the next alignment */
    if (++r->trial < nph) return;
    r->trial = 0;
    r->rot ^= 1;
    if (r->rot) return;
    if (r->rate_cfg == DVBS_RAUTO) {
        set_rate(r, (r->rate + 1u) % 5u);

        if (r->rate) return;
    }
    r->conj ^= 1;
    if (r->conj) return;
    r->st.relocks++; acq_restart(r);                    /* everything tried: the carrier estimate must be wrong, start again */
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
                TR("  [%u] sync: rate %u rot %u conj %u inv %u trial %u\n", r->st.symbols, r->rate, r->rot, r->conj, r->inv, r->trial);
                r->vit.ber_bits = r->vit.ber_errs = 0;
                r->synced = 1; r->nbit = 0; r->cur = 0; r->badsync = 0; r->rsfail = 0;
                r->deint_fill = 0; r->group_ok = 0; r->group = 0;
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

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "dvbs_rx.c packs the trellis steps as little-endian words"
#endif
/* nsym received symbols (z[2i], z[2i + 1], after the phase loop) -> soft values -> depunctured trellis steps (one
 * 32-bit word each = the bytes ux, ex, uy, ey of dvbs_vit_run), decoded once DVBS_RX_NREC or more are waiting */
static void soft_batch(dvbs_rx_t *r, const float *z, unsigned nsym)
{
    uint32_t sq = r->sq;                                 /* waiting soft values, oldest in the low nibble */
    unsigned ns = r->nsoft, s = r->pstep, k = r->nrec, skip = r->skip;
    const unsigned pxm = r->pxm, pym = r->pym, pn = r->pn, conj = r->conj, rot = r->rot;
    const float ks = r->ksoft;
    uint32_t *rec = r->rec;
    for (unsigned i = 0; i < nsym; i++) {
        float zi = z[2 * i], zq = z[2 * i + 1];
        if (skip) { skip--; continue; }
        if (conj) zq = -zq;
        if (rot) { float t = zi; zi = -zq; zq = t; }
        int ui = (int)(8.0f - zi * ks), uq = (int)(8.0f - zq * ks);          /* bit 1 = negative axis; 0..15, clipped at 1.25 x the amplitude */
        ui = ui < 0 ? 0 : ui > 15 ? 15 : ui; uq = uq < 0 ? 0 : uq > 15 ? 15 : uq;
        sq |= (uint32_t)(ui | uq << 4) << (4 * ns);
        ns += 2;
        for (;;) {
            unsigned hx = (pxm >> s) & 1, hy = (pym >> s) & 1;
            uint32_t w = 0;
            if (ns < hx + hy) break;
            if (hx) { w = (sq & 15) | 0x00000F00u; sq >>= 4; }
            if (hy) { w |= (sq & 15) << 16 | 0x0F000000u; sq >>= 4; }
            ns -= hx + hy;
            s = s + 1 == pn ? 0 : s + 1;
            rec[k++] = w;
        }
    }
    r->sq = sq; r->nsoft = (uint8_t)ns; r->pstep = (uint8_t)s; r->nrec = (uint8_t)k; r->skip = (uint8_t)skip;
    if (k >= DVBS_RX_NREC) {
        uint8_t out[DVBS_VIT_BL];
        r->nrec = 0;
        int n = dvbs_vit_run(&r->vit, (const uint8_t *)rec, k, out);
        for (int i = 0; i < n; i++) bit_in(r, out[i]);
    }
}

/* ------------------------------------------------------------------ symbol rate */
/* yi, yq: matched filter output x AGC gain, before the phase loop; mid: the sample half a symbol earlier was taken */
static void symbol(dvbs_rx_t *r, float yi, float yq, int mid)
{
    float pw = yi * yi + yq * yq;
    /* AGC to a mean power of 2 (constellation points at +-1 +-j when the noise is small) */
    { float e = 1.0f - 0.5f * pw; if (e < -1) e = -1; r->g *= 1 + r->agc_k * e; }
    /* Gardner (every second symbol): (previous - current) x the sample between them; drives the strobe to the symbol
     * centre.  It does not mind the carrier phase, so it runs in front of the phase loop */
    if (mid) {
        float e = (r->zpi - yi) * r->zmi + (r->zpq - yq) * r->zmq;
        if (e > 2) e = 2; else if (e < -2) e = -2;
        e *= r->k_gard;                                  /* x one symbol in Q24 samples */
        r->td += (int32_t)(r->tkp * e);
        { int32_t tp = r->tper + (int32_t)(r->tki * e), lim = r->tper0 >> 12;       /* clock offset: at most 244 ppm */
          r->tper = tp > r->tper0 + lim ? r->tper0 + lim : tp < r->tper0 - lim ? r->tper0 - lim : tp; }
        r->tper_avg += 0.001f * ((float)(r->tper - r->tper0) - r->tper_avg);      /* (the statistic: the loop integrator, smoothed) */
    }
    r->zpi = yi; r->zpq = yq;
    r->st.symbols++;
    r->stage_n++;
    if (r->stage >= ST_PULL) {
        unsigned a = r->pph >> 22;
        float c = (float)r->nco[a] * (1.0f / 16384), s = (float)r->nco[(a + 768) & 1023] * (1.0f / 16384);
        float zi = yi * c + yq * s, zq = yq * c - yi * s;                    /* y e^(-j phase) */
        /* decision-directed phase error: for a point (1 + j) e^(j phi) this is 2 sin(phi) */
        float azi = zi < 0 ? -zi : zi, azq = zq < 0 ? -zq : zq;
        float e = 0.5f * ((zi > 0 ? zq : -zq) - (zq > 0 ? zi : -zi));
        if (e > 1) e = 1; else if (e < -1) e = -1;
        e *= (float)(4294967296.0 / (2 * PI));
        int32_t fr = r->pfr + (int32_t)(r->pll_ki * e);
        r->pfr = fr;
        r->pph += (uint32_t)(fr + (int32_t)(r->pll_kp * e));
        if ((r->stage_n & 3u) == 0) {                    /* amplitude and power of the symbols (MER, soft-decision scale) */
            r->m1 += 0.008f * (0.5f * (azi + azq) - r->m1); r->m2 += 0.008f * (0.5f * pw - r->m2);
            if ((r->stage_n & 63u) == 0) r->ksoft = 6.0f / (r->m1 > 0.2f ? r->m1 : 0.2f);
        }
        if (r->stage == ST_TRACK) { float z[2] = { zi, zq }; soft_batch(r, z, 1); }
        else if (r->stage_n >= N_PULL) { r->stage = ST_TRACK; loop_gains(0.004f, &r->pll_kp, &r->pll_ki); r->tkp = 0.004f; r->tki = 5e-7f; }
        return;
    }
    if (r->stage == 0) {
        if (r->stage_n == 1) { r->tkp = 0; r->tki = 0; r->agc_k = 0.02f; }         /* first the level alone, */
        if (r->stage_n == 400) r->tkp = 0.04f;                                     /* then the timing, without its integrator */
        if (r->stage_n >= N_SETTLE) { r->stage = 1; r->stage_n = 0; r->fai = r->faq = 0; r->st.lock |= DVBS_LOCK_TIMING; r->tkp = 0.01f; r->tki = 1e-6f; r->agc_k = 0.002f; }
        return;
    }
    {   /* stages 1..4: frequency estimates */
        static const uint8_t LAG[5] = { 0, 1, 3, 9, 27 };
        unsigned L = LAG[r->stage];
        if (r->stage_n <= N_FLUSH) return;
        float ai = yi * yi - yq * yq, aq = 2 * yi * yq, wi = ai * ai - aq * aq, wq = 2 * ai * aq;      /* y^4: the modulation is gone */
        unsigned n = r->stage_n - N_FLUSH - 1, k = n & 31;
        if (n >= L) { float pi_ = r->wri[(n - L) & 31], pq = r->wrq[(n - L) & 31]; r->fai += wi * pi_ + wq * pq; r->faq += wq * pi_ - wi * pq; }
        r->wri[k] = wi; r->wrq[k] = wq;
        if (n + 1 >= (r->stage == 1 ? 2 * N_EST : N_EST)) {
            float cyc = dv_atan2(r->faq, r->fai) / (float)(2 * PI * 4) / (float)L;      /* cycles per symbol left on the symbols */
            r->dph += (uint32_t)(int32_t)(cyc * r->k_front);                             /* (used from the next chunk on) */
            r->fai = r->faq = 0; r->stage_n = 0;
            if (++r->stage == ST_PULL) { loop_gains(0.01f, &r->pll_kp, &r->pll_ki); r->pph = 0; r->pfr = 0; r->st.lock |= DVBS_LOCK_CARRIER; }
        }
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

/* input level, measured on one chunk in eight: keeps the mean |component| after the shift near 2000 (of 16383) */
static void level(dvbs_rx_t *r, uint32_t sum, unsigned n)
{
    int sh = r->sh;
    r->lvl_acc += sum; r->lvl_n += 2 * n;
    if (r->sh_set && r->lvl_n < 2048) return;
    uint32_t mean = r->lvl_acc / r->lvl_n;
    r->lvl_acc = 0; r->lvl_n = 0;
    if (!r->sh_set) {
        sh = 0;
        while (sh < r->shmax && (mean << sh) < 1448u) sh++;
        while (sh > -8 && (sh >= 0 ? mean << sh : mean >> -sh) >= 2896u) sh--;
        r->sh_set = 1;
    } else {
        uint32_t m = sh >= 0 ? mean << sh : mean >> -sh;
        if (m < 900u && sh < r->shmax) sh++; else if (m > 5000u && sh > -8) sh--;
    }
    if (sh != r->sh) {                                   /* the symbol AGC takes the step out at once */
        int d = sh - r->sh;
        while (d > 0) { r->g *= 0.5f; d--; }
        while (d < 0) { r->g *= 2.0f; d++; }
        r->sh = (int8_t)sh;
    }
}

static inline int32_t clip15(int32_t v) { return v > 16383 ? 16383 : v < -16384 ? -16384 : v; }

/* n mixed samples wait at bi / bq[nt ..]: every strobe that falls among them.  td = time of the next strobe from the
 * first of them (Q24 samples); a strobe at time T is taken with newest sample ceil(T), i.e. it lies f = ceil(T) - T
 * before that sample, and uses the nt samples ending there.  Strobes: every symbol centre, and the point half way
 * before every second one (for the timing detector). */
static void strobes(dvbs_rx_t *r, unsigned n)
{
    unsigned nt = r->nt;
    int32_t T = r->td;
    for (;;) {
        int32_t n0 = (T + 0xFFFFFF) >> 24, oi, oq;
        if (n0 < 0) n0 = 0;
        if ((unsigned)n0 >= n) break;
        unsigned p = (uint32_t)((n0 << 24) - T) >> 18;
        if (p > DVBS_MF_PHASES - 1) p = DVBS_MF_PHASES - 1;
        mf_dot(r->bi + n0 + 1, r->bq + n0 + 1, r->h[p], nt, &oi, &oq);
        float yi = r->g * (float)oi, yq = r->g * (float)oq;
        if (!r->half) { r->zmi = yi; r->zmq = yq; r->half = 1; r->hadmid = 1; r->td = T + r->tper; }
        else {
            int mid = r->hadmid;
            r->hadmid = 0;
            if (mid) r->td = T + 2 * r->tper;            /* this symbol had its half-way sample: the next one goes without */
            else { r->half = 0; r->td = T + r->tper; }
            symbol(r, yi, yq, mid);
        }
        T = r->td;
    }
    r->td = T - (int32_t)(n << 24);
    for (unsigned k = 0; k < nt; k++) { r->bi[k] = r->bi[k + n]; r->bq[k] = r->bq[k + n]; }      /* keep the newest nt samples */
    /* the phase loop hands a frequency it has collected (carrier drift) to the mixer in front of the filter */
    if (r->pfr > (1 << 22) || r->pfr < -(1 << 22)) { r->dph += (uint32_t)(int32_t)((float)r->pfr * (r->k_front * (1.0f / 4294967296.0f))); r->pfr = 0; }
}

/* The same for the tracking stage, where the receiver spends its life: the loops of symbol() with their state in
 * local variables over the chunk, the symbols handed to the decoder in one batch. */
static void strobes_track(dvbs_rx_t *r, unsigned n)
{
    const unsigned nt = r->nt;
    const int32_t tper0 = r->tper0, lim = tper0 >> 12;
    int32_t T = r->td, tper = r->tper, pfr = r->pfr;
    uint32_t pph = r->pph;
    float g = r->g, zpi = r->zpi, zpq = r->zpq, zmi = r->zmi, zmq = r->zmq, m1 = r->m1, m2 = r->m2, tavg = r->tper_avg;
    const float agc_k = r->agc_k, tkp = r->tkp * r->k_gard, tki = r->tki * r->k_gard;
    const float kp = r->pll_kp * (float)(4294967296.0 / (2 * PI)), ki = r->pll_ki * (float)(4294967296.0 / (2 * PI));
    const int16_t *nco = r->nco;
    unsigned half = r->half, hadmid = r->hadmid, sn = r->stage_n, nz = 0;
    float z[2 * DVBS_RX_CHUNK + 8];
    for (;;) {
        int32_t n0 = (T + 0xFFFFFF) >> 24, oi, oq;
        if (n0 < 0) n0 = 0;
        if ((unsigned)n0 >= n) break;
        unsigned p = (uint32_t)((n0 << 24) - T) >> 18;
        if (p > DVBS_MF_PHASES - 1) p = DVBS_MF_PHASES - 1;
        mf_dot(r->bi + n0 + 1, r->bq + n0 + 1, r->h[p], nt, &oi, &oq);
        float yi = g * (float)oi, yq = g * (float)oq;
        if (!half) { zmi = yi; zmq = yq; half = 1; hadmid = 1; T += tper; continue; }
        T += tper;
        if (hadmid) {                                    /* Gardner; the next symbol goes without its half-way sample */
            float e = (zpi - yi) * zmi + (zpq - yq) * zmq;
            if (e > 2) e = 2; else if (e < -2) e = -2;
            T += tper + (int32_t)(tkp * e);
            int32_t tp = tper + (int32_t)(tki * e);
            tper = tp > tper0 + lim ? tper0 + lim : tp < tper0 - lim ? tper0 - lim : tp;
            tavg += 0.001f * ((float)(tper - tper0) - tavg);
            hadmid = 0;
        } else half = 0;
        zpi = yi; zpq = yq;
        float pw = yi * yi + yq * yq;
        { float e = 1.0f - 0.5f * pw; if (e < -1) e = -1; g *= 1 + agc_k * e; }
        unsigned a = pph >> 22;
        float c = (float)nco[a] * (1.0f / 16384), s = (float)nco[(a + 768) & 1023] * (1.0f / 16384);
        float zi = yi * c + yq * s, zq = yq * c - yi * s;
        float azi = zi < 0 ? -zi : zi, azq = zq < 0 ? -zq : zq;
        float e = 0.5f * ((zi > 0 ? zq : -zq) - (zq > 0 ? zi : -zi));
        if (e > 1) e = 1; else if (e < -1) e = -1;
        pfr += (int32_t)(ki * e);
        pph += (uint32_t)(pfr + (int32_t)(kp * e));
        if ((++sn & 3u) == 0) { m1 += 0.008f * (0.5f * (azi + azq) - m1); m2 += 0.008f * (0.5f * pw - m2); }
        z[nz++] = zi; z[nz++] = zq;
    }
    r->td = T - (int32_t)(n << 24); r->tper = tper; r->pfr = pfr; r->pph = pph;
    r->g = g; r->zpi = zpi; r->zpq = zpq; r->zmi = zmi; r->zmq = zmq; r->m1 = m1; r->m2 = m2; r->tper_avg = tavg;
    r->half = (uint8_t)half; r->hadmid = (uint8_t)hadmid; r->stage_n = sn; r->st.symbols += nz / 2;
    r->ksoft = 6.0f / (m1 > 0.2f ? m1 : 0.2f);
    for (unsigned k = 0; k < nt; k++) { r->bi[k] = r->bi[k + n]; r->bq[k] = r->bq[k + n]; }
    if (r->pfr > (1 << 22) || r->pfr < -(1 << 22)) { r->dph += (uint32_t)(int32_t)((float)r->pfr * (r->k_front * (1.0f / 4294967296.0f))); r->pfr = 0; }
    soft_batch(r, z, nz / 2);
}

#define RX_BODY(SHMAX, CLIP) \
    r->shmax = SHMAX; \
    while (npairs) { \
        unsigned n = npairs < DVBS_RX_CHUNK ? (unsigned)npairs : DVBS_RX_CHUNK; \
        if ((r->chunk_n++ & 7u) == 0) { \
            uint32_t sum = 0; \
            for (unsigned i = 0; i < 2 * n; i++) sum += (uint32_t)(iq[i] < 0 ? -iq[i] : iq[i]); \
            level(r, sum, n); \
        } \
        uint32_t ph = r->ph, dph = r->dph; const int16_t *nco = r->nco; \
        int16_t *bi = r->bi + r->nt, *bq = r->bq + r->nt; \
        int shl = r->sh > 0 ? r->sh : 0, shr = r->sh < 0 ? -r->sh : 0; \
        for (unsigned i = 0; i < n; i++) {                   /* x e^(-j theta); |x| <= 16384 so the result fits 16 bit */ \
            int32_t xi = CLIP(((int32_t)iq[2 * i] << shl) >> shr), xq = CLIP(((int32_t)iq[2 * i + 1] << shl) >> shr); \
            unsigned a = ph >> 22; \
            int32_t c = nco[a], s = nco[(a + 768) & 1023]; \
            bi[i] = (int16_t)((xi * c + xq * s) >> 14); bq[i] = (int16_t)((xq * c - xi * s) >> 14); \
            ph += dph; \
        } \
        r->ph = ph; \
        if (r->stage == ST_TRACK) strobes_track(r, n); else strobes(r, n); \
        iq += 2 * n; npairs -= n; \
    }

#define NOCLIP(x) (x)
void dvbs_rx_s8(dvbs_rx_t *r, const int8_t *iq, uint32_t npairs)   { RX_BODY(7, NOCLIP) }       /* 127 << 7 < 16384 */
void dvbs_rx_s16(dvbs_rx_t *r, const int16_t *iq, uint32_t npairs) { RX_BODY(12, clip15) }

void dvbs_rx_stats(const dvbs_rx_t *r, dvbs_stats_t *out)
{
    *out = r->st;
    out->rate = (dvbs_rate_t)r->rate; out->rot90 = r->rot; out->inverted_iq = r->conj; out->inverted_data = r->inv;
    float n = r->m2 - r->m1 * r->m1, mer = n > 1e-3f * r->m2 ? r->m1 * r->m1 / n : 1000.0f;
    out->mer_db = 10 * dv_log10(mer);
    out->ber_in = r->vit.ber_bits ? (float)r->vit.ber_errs / (float)r->vit.ber_bits : 0;
    out->carrier_hz = (float)(((double)(int32_t)r->dph + (double)r->pfr * r->symrate / r->fs) * r->fs / 4294967296.0);
    out->timing_ppm = (float)(-(double)r->tper_avg / r->tper0 * 1e6);
}
