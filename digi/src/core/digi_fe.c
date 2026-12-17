/* SPDX-License-Identifier: MIT
 * digi_fe.c - front end: anything the IF-DSP / codec delivers -> 8 kS/s real s16 for the decoders.
 * One polyphase FIR resampler L/M (Kaiser-windowed sinc designed at init), real or complex; the complex path
 * low-passes the IQ, shifts it up by center_hz and takes the real part.
 */
#include "digi.h"
#include "digi_math.h"

static const struct { uint8_t L, M, cplx; uint16_t ntap; float fin, fc; } fe_cfg[4] = {
    /* REAL_8K  */ { 1, 1, 0,   1,  8000.0f,    0.0f },
    /* REAL_12K */ { 2, 3, 0,  48, 12000.0f, 3950.0f },      /* pass 3.4 k, stop 4.5 k (folds above 3.5 k) */
    /* REAL_48K */ { 1, 6, 0, 192, 48000.0f, 3950.0f },
    /* IQ_12K   */ { 2, 3, 1, 176, 12000.0f,    0.0f },      /* fc from center_hz */
};

int digi_fe_init(digi_fe_t *fe, digi_in_t in, float center_hz, float gain)
{
    if (in == DIGI_IN_IQ32_12K || in == DIGI_IN_IQ32_48K) {
        digi_fe32_cfg_t c = { center_hz > 0.0f ? center_hz : 1500.0f, gain, 0, DIGI_AGC_AUTO, 0 };
        return digi_fe_init32(fe, in, &c);
    }
    if (!fe || (unsigned)in > DIGI_IN_IQ_12K) return DIGI_ERR_ARG;
    uint8_t *z = (uint8_t *)fe;
    for (uint32_t i = 0; i < sizeof *fe; i++) z[i] = 0;
    fe->in = (uint8_t)in; fe->L = fe_cfg[in].L; fe->M = fe_cfg[in].M; fe->cplx = fe_cfg[in].cplx;
    fe->ntap = fe_cfg[in].ntap; fe->gain = gain > 0.0f ? gain : 1.0f;
    float fc = fe_cfg[in].fc;
    if (fe->cplx) {
        if (center_hz <= 0.0f) center_hz = 1500.0f;
        if (!(center_hz >= 300.0f && center_hz <= 3700.0f)) return DIGI_ERR_ARG;    /* also NaN (fuzz finding) */
        fc = center_hz < 4000.0f - center_hz ? center_hz : 4000.0f - center_hz;
        fe->ph_inc = (uint32_t)((double)center_hz / (double)DIGI_FS * 4294967296.0);
    }
    if (in == DIGI_IN_REAL_8K) return 0;
    {   /* prototype at L * fin: h[k] = sinc * Kaiser(beta 6.76, ~70 dB), DC gain L */
        const int N = fe->L * fe->ntap;
        const float fsp = (float)fe->L * fe_cfg[in].fin, beta = 6.76f, w0 = 2.0f * fc / fsp;
        const float i0b = dm_i0f(beta), mid = 0.5f * (float)(N - 1);
        double sum = 0.0;
        float h[2 * DIGI_FE_MAXTAPS];
        for (int k = 0; k < N; k++) {
            float t = (float)k - mid, r = t / mid, a = DM_PI * w0 * t;
            float snc = dm_fabsf(a) < 1e-6f ? 1.0f : dm_sinf(a) / a;
            float win = dm_i0f(beta * dm_sqrtf(1.0f - r * r > 0.0f ? 1.0f - r * r : 0.0f)) / i0b;
            h[k] = w0 * snc * win;
            sum += (double)h[k];
        }
        float nrm = (float)((double)fe->L / sum);
        /* branch p, stored reversed so that the dot product runs forward over the history (oldest first) */
        for (int p = 0; p < fe->L; p++)
            for (int j = 0; j < fe->ntap; j++) fe->tap[p][fe->ntap - 1 - j] = h[p + fe->L * j] * nrm;
    }
    return 0;
}

uint32_t digi_fe_max_out(const digi_fe_t *fe, uint32_t nframes)
{
    if (fe->in == DIGI_IN_IQ32_48K) nframes = nframes / 4u + 1u;     /* the first stage hands on every 4th frame */
    return (uint32_t)(((uint64_t)nframes * fe->L) / fe->M) + 2u;
}

float digi_fe_delay(const digi_fe_t *fe)
{
    if (fe->in == DIGI_IN_REAL_8K) return 0.0f;
    float d = 0.5f * (float)(fe->L * fe->ntap - 1) / (float)fe->M;   /* (N-1)/2 prototype samples = / M outputs */
    if (fe->in == DIGI_IN_IQ32_48K) d += 0.5f * (float)(fe->s1n - 1) / 6.0f;     /* first stage: (N1-1)/2 samples at 48 kS/s */
    return d;
}

static inline int16_t q16(digi_fe_t *fe, float v)                  /* clamps before the conversion (fuzz finding: a */
{                                                                    /* large gain made the float -> int32 cast undefined) */
    if (v >= 32767.5f) { fe->clipped++; return 32767; }
    if (v <= -32768.5f) { fe->clipped++; return -32768; }
    if (v != v) { fe->clipped++; return 0; }
    return (int16_t)(int32_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

/* dot product; NEON when the target has it (gcc does not vectorise float reductions on ARM by itself).  The
 * summation order differs from the portable version by design: results agree to rounding, not bit for bit. */
#if defined(__ARM_NEON) && !defined(DIGI_NO_NEON)
#include <arm_neon.h>
static inline float dot(const float *a, const float *b, int n)
{
    float32x4_t s0 = vdupq_n_f32(0.0f), s1 = vdupq_n_f32(0.0f);
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        s0 = vmlaq_f32(s0, vld1q_f32(a + i), vld1q_f32(b + i));
        s1 = vmlaq_f32(s1, vld1q_f32(a + i + 4), vld1q_f32(b + i + 4));
    }
    s0 = vaddq_f32(s0, s1);
    float32x2_t h = vadd_f32(vget_low_f32(s0), vget_high_f32(s0));
    float s = vget_lane_f32(h, 0) + vget_lane_f32(h, 1);
    for (; i < n; i++) s += a[i] * b[i];
    return s;
}
#else
static inline float dot(const float *a, const float *b, int n)
{
    float s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    int i = 0;
    for (; i + 4 <= n; i += 4) { s0 += a[i] * b[i]; s1 += a[i + 1] * b[i + 1]; s2 += a[i + 2] * b[i + 2]; s3 += a[i + 3] * b[i + 3]; }
    for (; i < n; i++) s0 += a[i] * b[i];
    return (s0 + s1) + (s2 + s3);
}
#endif

uint32_t digi_fe_run(digi_fe_t *fe, const int16_t *in, uint32_t nframes, int16_t *out)
{
    uint32_t no = 0;
    const int nt = fe->ntap, L = fe->L, M = fe->M;
    if (fe->in > DIGI_IN_IQ_12K) return 0;                           /* 32-bit front end: digi_fe_run32 */
    if (fe->in == DIGI_IN_REAL_8K) {
        if (fe->gain == 1.0f) for (uint32_t i = 0; i < nframes; i++) out[i] = in[i];
        else for (uint32_t i = 0; i < nframes; i++) out[i] = q16(fe, fe->gain * (float)in[i]);
        return nframes;
    }
    uint32_t hp = fe->hpos;
    int cnt = fe->cnt;
    for (uint32_t n = 0; n < nframes; n++) {
        if (++hp >= (uint32_t)nt) hp = 0;
        if (fe->cplx) {
            fe->hi[hp] = fe->hi[hp + nt] = (float)in[2 * n];
            fe->hq[hp] = fe->hq[hp + nt] = (float)in[2 * n + 1];
        } else fe->hi[hp] = fe->hi[hp + nt] = (float)in[n];
        for (; cnt < L; cnt += M) {
            const float *t = fe->tap[cnt];
            float vi = dot(t, fe->hi + hp + 1, nt), v;
            if (fe->cplx) {
                float vq = dot(t, fe->hq + hp + 1, nt), s, c;
                dm_sincos_u32(fe->ph, &s, &c);
                fe->ph += fe->ph_inc;
                v = vi * c - vq * s;
            } else v = vi;
            out[no++] = q16(fe, fe->gain * v);
        }
        cnt -= L;
    }
    fe->hpos = hp; fe->cnt = (int16_t)cnt;
    return no;
}

/* ===================================================================================== 32-bit IQ of the IF-DSP
 * (ifdsp/CONTRACT.md 6.3).  Structure, per input pair:
 *   x = (I + jQ) / 2^16                       float; 2^31 -> 32768 = s16 full scale
 *   x *= exp(j 2 pi (center - 2000) t)        input-rate mixer: puts audio 2000 Hz on 0 Hz (center 1500, 12 kS/s:
 *                                             a table of 24; other centres: a table up to 96 entries or a phasor)
 *   [48 kS/s only: 32-tap low pass, every 4th output -> 12 kS/s]
 *   polyphase 2/3, 240-tap prototype at 24 kS/s (Kaiser beta 7.857, cut-off 1935 Hz) -> y at 8 kS/s
 *   out[n] = Re(y[n] * j^n)                   the last 2000 Hz are a quarter of the output rate: I, -Q, -I, Q, so
 *                                             only ONE of the two dot products is computed per output sample
 *   out *= gain * 2^exp, rounded, saturated   block-floating gain (digi_agc_t)
 * Filter specification: audio 300 .. 3700 Hz flat within +-0.1 dB; 6 dB down at 65 / 3935 Hz; everything that would
 * fold or mirror into 200 .. 3800 Hz (audio below -200 or above 4200 Hz, i.e. more than 2200 Hz from the filter
 * centre) at least 78 dB down.  48 kS/s first stage: pass +-1990 Hz, stop from 9510 Hz (what folds onto +-2200 Hz at
 * 12 kS/s is 9800 Hz and above).  Numbers by test: test/test_fe32.c. */
#define FE32_NPROTO  240
#define FE32_BETA    7.857f
#define FE32_FC      1935.0
#define FE32_S1TAPS  32
#define FE32_S1FC    5750.0
#define FE32_MIXMAX  96
#define FE32_PI      3.14159265358979323846

static void fe32_design(float *h, int N, double fc, double fsp, float beta, double dc)
{
    const double w0 = 2.0 * fc / fsp, mid = 0.5 * (double)(N - 1);
    const float i0b = dm_i0f(beta);
    double sum = 0.0;
    for (int k = 0; k < N; k++) {
        double t = (double)k - mid, a = FE32_PI * w0 * t, s = 0.0, c = 1.0, snc = 1.0;
        if (a > 1e-9 || a < -1e-9) { dm_sincos(a, &s, &c); snc = s / a; }
        float r = (float)(t / mid), q = 1.0f - r * r;
        h[k] = (float)(w0 * snc) * (dm_i0f(beta * dm_sqrtf(q > 0.0f ? q : 0.0f)) / i0b);
        sum += (double)h[k];
    }
    for (int k = 0; k < N; k++) h[k] = (float)((double)h[k] * dc / sum);
}

/* ---- block-floating gain ---- */
static float agc_pow2(int e)
{
    float g = 1.0f;
    for (; e > 0; e--) g *= 2.0f;
    for (; e < 0; e++) g *= 0.5f;
    return g;
}
#define AGC_RAMP 32
static void agc_set(digi_agc_t *a, int e, int ramp)
{
    if (e < DIGI_AGC_EXP_MIN) e = DIGI_AGC_EXP_MIN;
    if (e > DIGI_AGC_EXP_MAX) e = DIGI_AGC_EXP_MAX;
    if (e == a->exp) return;
    a->exp = (int8_t)e; a->steps++;
    a->g_to = a->ug * agc_pow2(e);
    if (ramp) { a->ramp = AGC_RAMP; a->g_step = (a->g_to - a->g) * (1.0f / (float)AGC_RAMP); }
    else { a->ramp = 0; a->g = a->g_to; }
}
static void agc_init(digi_agc_t *a, int mode, int e, float ug, unsigned sub_len, unsigned blk_len)
{
    uint8_t *z = (uint8_t *)a;
    for (uint32_t i = 0; i < sizeof *a; i++) z[i] = 0;
    a->mode = (uint8_t)mode; a->ug = ug > 0.0f ? ug : 1.0f;
    a->exp = (int8_t)(mode == DIGI_AGC_FIXED ? e : 0);               /* automatic: start where nothing can clip */
    a->g = a->g_to = a->ug * agc_pow2(a->exp);
    a->acq = 2; a->sub_len = (uint16_t)sub_len; a->blk_len = blk_len;
}
/* end of an attack block (and, every blk_len samples, of a level block) */
static __attribute__((noinline)) void agc_block(digi_agc_t *a)
{
    int e = a->exp, attack = 0;
    if (a->mode == DIGI_AGC_AUTO) {
        float pk = a->peak * a->ug * agc_pow2(e);
        if (pk >= 23170.0f) { attack = 1; while (pk >= 16384.0f && e > DIGI_AGC_EXP_MIN) { e--; pk *= 0.5f; } }
    }
    a->peak = 0.0f; a->nblk += a->nsub; a->nsub = 0;
    /* the first two level blocks are short (2 and 8 attack blocks) and always re-centre: quick start */
    if (a->nblk >= (a->acq == 2 ? 2u * a->sub_len : a->acq == 1 ? 8u * a->sub_len : a->blk_len)) {
        a->ms = a->acc / (float)a->nblk;
        if (a->mode == DIGI_AGC_AUTO) {
            float l = dm_sqrtf(a->ms) * a->ug * agc_pow2(e);
            if (a->acq || l < 256.0f || l >= 4096.0f) {
                while (l >= 2048.0f && e > DIGI_AGC_EXP_MIN) { e--; l *= 0.5f; }
                while (l < 1024.0f && e < DIGI_AGC_EXP_MAX) { e++; l *= 2.0f; }
            }
        }
        a->acc = 0.0f; a->nblk = 0;
        if (a->acq) a->acq--;
    }
    if (e != a->exp) agc_set(a, e, !attack);                         /* an attack is not ramped: it ends clipping */
}
static inline float agc_apply(digi_agc_t *a, float v)
{
    float y = v * a->g, av = dm_fabsf(v);
    a->acc += v * v;
    if (av > a->peak) a->peak = av;
    if (a->ramp) { a->g += a->g_step; if (!--a->ramp) a->g = a->g_to; }
    if (++a->nsub >= a->sub_len) agc_block(a);
    return y;
}
static inline int16_t q16s(uint32_t *clipped, float v)              /* clamps before the conversion: any magnitude is safe */
{
    if (v >= 32767.5f) { (*clipped)++; return 32767; }
    if (v <= -32768.5f) { (*clipped)++; return -32768; }
    if (v != v) { (*clipped)++; return 0; }                          /* NaN: never converted */
    return (int16_t)(int32_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}
static float agc_gain_db(const digi_agc_t *a) { return 20.0f * dm_log10f(a->ug) + 6.0205999f * (float)a->exp; }

int digi_fe_init32(digi_fe_t *fe, digi_in_t in, const digi_fe32_cfg_t *cfg)
{
    static const digi_fe32_cfg_t def = { 1500.0f, 0.0f, 0, DIGI_AGC_AUTO, 0 };
    if (!fe || (in != DIGI_IN_IQ32_12K && in != DIGI_IN_IQ32_48K)) return DIGI_ERR_ARG;
    if (!cfg) cfg = &def;
    if (!(cfg->center_hz >= -500.0f && cfg->center_hz <= 4500.0f) || cfg->gain < 0.0f) return DIGI_ERR_ARG;
    if (cfg->agc != DIGI_AGC_AUTO && cfg->agc != DIGI_AGC_FIXED) return DIGI_ERR_ARG;
    if (cfg->agc == DIGI_AGC_FIXED && (cfg->gain_exp < DIGI_AGC_EXP_MIN || cfg->gain_exp > DIGI_AGC_EXP_MAX)) return DIGI_ERR_ARG;
    uint8_t *z = (uint8_t *)fe;
    for (uint32_t i = 0; i < sizeof *fe; i++) z[i] = 0;
    fe->in = (uint8_t)in; fe->L = 2; fe->M = 3; fe->cplx = 1; fe->ntap = FE32_NPROTO / 2;
    fe->gain = cfg->gain > 0.0f ? cfg->gain : 1.0f; fe->flags = cfg->flags;
    agc_init(&fe->agc, cfg->agc, cfg->gain_exp, fe->gain, 64, 4096);
    {
        float h[FE32_NPROTO];
        fe32_design(h, FE32_NPROTO, FE32_FC, 24000.0, FE32_BETA, 2.0);
        for (int p = 0; p < 2; p++)
            for (int j = 0; j < fe->ntap; j++) fe->tap[p][fe->ntap - 1 - j] = h[p + 2 * j];
    }
    const int fs = in == DIGI_IN_IQ32_48K ? 48000 : 12000;
    if (in == DIGI_IN_IQ32_48K) { fe->s1n = FE32_S1TAPS; fe32_design(fe->s1tap, FE32_S1TAPS, FE32_S1FC, 48000.0, FE32_BETA, 1.0); }
    {   /* input mixer by fm = center - 2000 Hz: a table when it repeats within FE32_MIXMAX samples, else a phasor */
        const float fm = cfg->center_hz - 2000.0f;
        const int fi = (int)fm;
        int per = 0;
        if ((float)fi == fm) {
            int a = fi < 0 ? -fi : fi, b = fs;
            while (a) { int t = b % a; b = a; a = t; }               /* b = gcd(fs, |fm|) (fs for fm = 0) */
            if (fs / b <= FE32_MIXMAX) per = fs / b;
        }
        if (per) {
            fe->mixn = (uint16_t)per;
            for (int k = 0; k < per; k++) {
                double s, c;
                dm_sincos(2.0 * FE32_PI * (double)(((int64_t)fi * k) % fs) / (double)fs, &s, &c);
                fe->mix[2 * k] = (float)c; fe->mix[2 * k + 1] = (float)s;
            }
        } else {
            double r = (double)fm / (double)fs, s, c;
            if (r < 0.0) r += 1.0;
            fe->ph_inc = (uint32_t)(r * 4294967296.0 + 0.5);
            dm_sincos(2.0 * FE32_PI * (double)fe->ph_inc / 4294967296.0, &s, &c);
            fe->mix[0] = 1.0f; fe->mix[1] = 0.0f; fe->mix[2] = (float)c; fe->mix[3] = (float)s;     /* phasor, step */
        }
    }
    return 0;
}

uint32_t digi_fe_run32(digi_fe_t *fe, const int32_t *in, uint32_t nframes, int16_t *out)
{
    if (fe->in != DIGI_IN_IQ32_12K && fe->in != DIGI_IN_IQ32_48K) return 0;
    const int nt = fe->ntap, qi = (fe->flags & DIGI_FE_F_QI) != 0, s1n = fe->s1n;
    const uint32_t mask = s1n ? 0xFFFFFF00u : 0xFFFFFFFFu;           /* 48 kS/s streams: bits 7..0 are the tag */
    const float ksc = (fe->flags & DIGI_FE_F_CONJ) ? -1.0f / 65536.0f : 1.0f / 65536.0f;
    uint32_t no = 0, hp = fe->hpos, on = fe->on, mixi = fe->mixi, s1pos = fe->s1pos, s1cnt = fe->s1cnt;
    const uint32_t mixn = fe->mixn;
    int cnt = fe->cnt;
    for (uint32_t n = 0; n < nframes; n++) {
        const int32_t a = (int32_t)((uint32_t)in[2 * n + qi] & mask), b = (int32_t)((uint32_t)in[2 * n + 1 - qi] & mask);
        float xi = (float)a * (1.0f / 65536.0f), xq = (float)b * ksc;
        if (mixn != 1) {
            float c, s;
            if (mixn) { c = fe->mix[2 * mixi]; s = fe->mix[2 * mixi + 1]; if (++mixi >= mixn) mixi = 0; }
            else {
                c = fe->mix[0]; s = fe->mix[1];
                fe->ph += fe->ph_inc;
                if (++mixi >= 64u) { mixi = 0; dm_sincos_u32(fe->ph, &fe->mix[1], &fe->mix[0]); }      /* exact again */
                else { fe->mix[0] = c * fe->mix[2] - s * fe->mix[3]; fe->mix[1] = c * fe->mix[3] + s * fe->mix[2]; }
            }
            const float t = xi * c - xq * s;
            xq = xi * s + xq * c; xi = t;
        }
        if (s1n) {                                                   /* 48 kS/s -> 12 kS/s */
            if (++s1pos >= (uint32_t)s1n) s1pos = 0;
            fe->s1i[s1pos] = fe->s1i[s1pos + s1n] = xi;
            fe->s1q[s1pos] = fe->s1q[s1pos + s1n] = xq;
            if (s1cnt++ & 3u) continue;
            xi = dot(fe->s1tap, fe->s1i + s1pos + 1, s1n);
            xq = dot(fe->s1tap, fe->s1q + s1pos + 1, s1n);
        }
        if (++hp >= (uint32_t)nt) hp = 0;
        fe->hi[hp] = fe->hi[hp + nt] = xi;
        fe->hq[hp] = fe->hq[hp + nt] = xq;
        for (; cnt < 2; cnt += 3) {
            const float *t = fe->tap[cnt];
            float v;
            switch (on) {                                            /* Re(y * j^n) */
            case 0:  v =  dot(t, fe->hi + hp + 1, nt); break;
            case 1:  v = -dot(t, fe->hq + hp + 1, nt); break;
            case 2:  v = -dot(t, fe->hi + hp + 1, nt); break;
            default: v =  dot(t, fe->hq + hp + 1, nt); break;
            }
            on = (on + 1u) & 3u;
            out[no++] = q16s(&fe->clipped, agc_apply(&fe->agc, v));
        }
        cnt -= 2;
    }
    fe->hpos = hp; fe->cnt = (int16_t)cnt; fe->on = (uint8_t)on; fe->mixi = (uint16_t)mixi; fe->s1pos = (uint16_t)s1pos; fe->s1cnt = (uint8_t)s1cnt;
    return no;
}

void digi_fe_agc(digi_fe_t *fe, int mode, int gain_exp)
{
    if (fe->in != DIGI_IN_IQ32_12K && fe->in != DIGI_IN_IQ32_48K) return;
    if (mode != DIGI_AGC_AUTO && mode != DIGI_AGC_HOLD && mode != DIGI_AGC_FIXED) return;
    fe->agc.mode = (uint8_t)mode;
    if (mode == DIGI_AGC_FIXED) agc_set(&fe->agc, gain_exp, 1);
}
float digi_fe_gain_db(const digi_fe_t *fe) { return agc_gain_db(&fe->agc); }
float digi_fe_level_dbfs(const digi_fe_t *fe)
{
    float db = fe->agc.ms > 0.0f ? 10.0f * dm_log10f(fe->agc.ms * (1.0f / (32768.0f * 32768.0f))) : -200.0f;
    return db > -200.0f ? db : -200.0f;                  /* floor: near-silent input read -244 dBFS (fuzz finding) */
}

/* ---- int32 IQ -> s16 IQ (same rate) ---- */
void digi_iq16_init(digi_iq16_t *c, uint32_t flags, int agc_mode, int gain_exp)
{
    agc_init(&c->agc, agc_mode == DIGI_AGC_FIXED ? DIGI_AGC_FIXED : DIGI_AGC_AUTO, gain_exp < DIGI_AGC_EXP_MIN ? DIGI_AGC_EXP_MIN :
             gain_exp > DIGI_AGC_EXP_MAX ? DIGI_AGC_EXP_MAX : gain_exp, 1.0f, 128, 8192);
    c->clipped = 0; c->flags = flags;
}
void digi_iq16_run(digi_iq16_t *c, const int32_t *in, uint32_t npairs, int16_t *out)
{
    const int qi = (c->flags & DIGI_FE_F_QI) != 0;
    const float ksc = (c->flags & DIGI_FE_F_CONJ) ? -1.0f / 65536.0f : 1.0f / 65536.0f;
    for (uint32_t n = 0; n < npairs; n++) {
        out[2 * n]     = q16s(&c->clipped, agc_apply(&c->agc, (float)in[2 * n + qi] * (1.0f / 65536.0f)));
        out[2 * n + 1] = q16s(&c->clipped, agc_apply(&c->agc, (float)in[2 * n + 1 - qi] * ksc));
    }
}
float digi_iq16_gain_db(const digi_iq16_t *c) { return agc_gain_db(&c->agc); }
