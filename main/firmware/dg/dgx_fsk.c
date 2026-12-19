/* open705 product firmware - the two-tone FSK receiver shared by RTTY and NAVTEX / SITOR-B (dgx.h). GPL-3.0-or-later, own code.
 *
 * Input: the 8 kS/s audio of the front end. Output: one soft decision v a sample at DGX_FSK_FS (2 kS/s), v > 0 = mark, to the
 * owner's on_v callback while a signal is locked and present; on_lock / on_unlock when the state changes.
 *   search   256-point spectra (31.25 Hz bins, Hann), averaged (0.85 / 0.15 per 32 ms): the strongest pair of peaks `shift`
 *            apart in 300 .. 3600 Hz, both at least 6 dB over the noise (the 40th percentile of the band), in 3 consecutive
 *            spectra -> locked at their midpoint fc; AFC: the midpoint re-measured every spectrum (+-60 Hz) and followed slowly;
 *            no pair for 0.5 s: squelched (no v); for 4 s: unlocked.
 *   demod    mixer to fc, 33-tap low pass (cut-off shift / 2 + 1.5 baud) + 4:1 decimation; two sliding complex correlators of
 *            one bit length on +-shift / 2 (the non-coherent matched filters); the decision = the envelope difference moved by
 *            half the difference of the two tones' key-down swings (a linear ATC: selective fading does not bias it; at low
 *            SNR as good as the plain difference - the squared "optimal ATC" lost ~3 dB on the test signals).
 * Mark is the upper tone (the higher RF frequency on a USB dial: the standard for RTTY and SITOR-B); rev: the lower. */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

#define FS_IN   8000.0f
#define FS      DGX_FSK_FS
#define NB      (DGX_NFFT / 2u)
#define BIN_HZ  (FS_IN / (float)DGX_NFFT)

static void set_fc(dgx_fsk_t *d, float fc)
{
    float a = -6.28318530718f * fc / FS_IN;
    d->fc = fc; d->cr = dm_cosf(a); d->ci = dm_sinf(a);
}

void dgx_fsk_init(dgx_fsk_t *d, float baud, float shift, int rev)
{
    float fcut, sum = 0.0f, a;
    uint32_t i;
    memset(d, 0, sizeof *d);
    d->baud = baud; d->shift = shift; d->rev = rev != 0;
    d->wr = 1.0f;
    set_fc(d, 1500.0f);
    fcut = shift * 0.5f + 1.5f * baud;
    for (i = 0; i < DGX_FSK_NTAP; i++) {                 /* windowed sinc (Blackman), DC gain 1 */
        float m = (float)i - (float)(DGX_FSK_NTAP - 1u) * 0.5f, x = 6.28318530718f * fcut / FS_IN * m;
        float w = 0.42f - 0.5f * dm_cosf(6.28318530718f * (float)i / (float)(DGX_FSK_NTAP - 1u))
                + 0.08f * dm_cosf(12.5663706144f * (float)i / (float)(DGX_FSK_NTAP - 1u));
        d->h[i] = (m == 0.0f ? 1.0f : dm_sinf(x) / x) * w; sum += d->h[i];
    }
    for (i = 0; i < DGX_FSK_NTAP; i++) d->h[i] /= sum;
    d->nbit = (uint32_t)(FS / baud + 0.5f);
    if (d->nbit > 64u) d->nbit = 64u;
    a = 6.28318530718f * (shift * 0.5f) / FS;            /* mark at +shift / 2 (upper tone) unless reversed */
    d->om.re = dm_cosf(a); d->om.im = -dm_sinf(a);
    d->os.re = d->om.re;   d->os.im = -d->om.im;
    if (d->rev) { dgx_c t = d->om; d->om = d->os; d->os = t; }
    d->pm.re = d->ps.re = 1.0f;
}

/* ---- search / AFC: one spectrum of the last 256 samples */
static float tone_at(const float *p, float f)               /* the larger of the two bins around f */
{
    int k = (int)(f / BIN_HZ);
    if (k < 1) k = 1;
    if (k > (int)NB - 2) k = (int)NB - 2;
    return p[k] > p[k + 1] ? p[k] : p[k + 1];
}
float dgx_noise_floor(const float *p, float lo_hz, float hi_hz)   /* the 40th percentile of a 128-bin spectrum (31.25 Hz bins) */
{
    float v[NB]; uint32_t n = 0, i, j, lo = (uint32_t)(lo_hz / BIN_HZ), hi = (uint32_t)(hi_hz / BIN_HZ);
    if (hi > NB) hi = NB;
    for (i = lo; i < hi; i++) v[n++] = p[i];
    if (!n) return 1e-12f;
    for (i = 0; i <= n * 2u / 5u; i++) {                         /* partial selection sort up to the 40th percentile */
        uint32_t m = i;
        for (j = i + 1u; j < n; j++) if (v[j] < v[m]) m = j;
        { float t = v[i]; v[i] = v[m]; v[m] = t; }
    }
    return v[n * 2u / 5u] + 1e-12f;
}
float dgx_peak_interp(const float *p, float f)              /* the frequency of the peak near f (+-1.5 bins), parabolic */
{
    int k = (int)(f / BIN_HZ + 0.5f), b = k, i;
    float y0, y1, y2, den;
    if (b < 1) b = 1;
    if (b > (int)NB - 2) b = (int)NB - 2;
    for (i = k - 1; i <= k + 1; i++) if (i > 0 && i < (int)NB - 1 && p[i] > p[b]) b = i;
    y0 = p[b - 1]; y1 = p[b]; y2 = p[b + 1]; den = y0 - 2.0f * y1 + y2;
    return ((float)b + (den < 0.0f ? 0.5f * (y0 - y2) / den : 0.0f)) * BIN_HZ;
}
/* the averaged power spectrum of the last DGX_NFFT samples of a ring (Hann; avg = 0.85 avg + 0.15 new) */
void dgx_spectrum(const float *ring, uint32_t pos, float *avg, uint32_t frames)
{
    float z[2u * DGX_NFFT];
    uint32_t i;
    for (i = 0; i < DGX_NFFT; i++) {
        float w = 0.5f - 0.5f * dm_cosf(6.28318530718f * (float)i / (float)DGX_NFFT);
        z[2u * i] = ring[(pos + i) % DGX_NFFT] * w; z[2u * i + 1u] = 0.0f;
    }
    dgx_fft(z, DGX_NFFT);
    for (i = 0; i < NB; i++) {
        float p = z[2u * i] * z[2u * i] + z[2u * i + 1u] * z[2u * i + 1u];
        avg[i] = frames ? avg[i] * 0.85f + p * 0.15f : p;
    }
}

static void search(dgx_fsk_t *d)
{
    float nf, best = 0.0f, bf = 0.0f, f;
    dgx_spectrum(d->fbuf, d->fpos, d->avg, d->frames);
    d->frames++;
    if (d->frames < 4u) return;
    nf = dgx_noise_floor(d->avg, 300.0f, 3600.0f);
    for (f = 300.0f + d->shift * 0.5f; f <= 3600.0f - d->shift * 0.5f; f += BIN_HZ * 0.5f) {
        float a = tone_at(d->avg, f - d->shift * 0.5f), b = tone_at(d->avg, f + d->shift * 0.5f), m = a < b ? a : b;
        if (m > 4.0f * nf && a + b > best && (!d->locked || (f > d->fc - 60.0f && f < d->fc + 60.0f))) { best = a + b; bf = f; }
    }
    if (best > 0.0f) {                                           /* refine: the midpoint of the two peaks */
        float lo = dgx_peak_interp(d->avg, bf - d->shift * 0.5f), hi = dgx_peak_interp(d->avg, bf + d->shift * 0.5f);
        float sh = hi - lo, s;
        if (sh > d->shift * 0.8f && sh < d->shift * 1.2f) bf = 0.5f * (lo + hi);
        s = (best - 2.0f * nf) * 4.8f / ((float)DGX_NFFT * nf);   /* Hann: a tone P peaks at P N^2 / 8, noise s^2 3N / 8 a bin; 2500 of 4000 Hz */
        d->snr_db = s > 1e-6f ? 4.3429448f * dm_logf(s) : -60.0f;
    }
    if (!d->locked) {
        if (best > 0.0f && d->lock_age && bf > d->fc - 25.0f && bf < d->fc + 25.0f) {
            set_fc(d, bf);
            if (++d->lock_age >= 3u) { d->locked = 1; d->lost_n = 0; if (d->on_lock) d->on_lock(d->ctx); }
        } else if (best > 0.0f) { d->lock_age = 1; set_fc(d, bf); }
        else d->lock_age = 0;
        return;
    }
    if (best > 0.0f) {                                           /* AFC: follow slowly */
        d->lost_n = 0;
        set_fc(d, d->fc + 0.2f * (bf - d->fc));
    } else if (++d->lost_n > (uint32_t)(4.0f * FS_IN / DGX_NFFT)) {
        d->locked = 0; d->lock_age = 0;
        if (d->on_unlock) d->on_unlock(d->ctx);
    }
}

static void demod(dgx_fsk_t *d, dgx_c z)
{
    uint32_t k = d->rpos % d->nbit, L = d->nbit;
    dgx_c um, us, t;
    float m, s, a, *ring = d->ring;                              /* 4 floats a sample: mark, space products */
    um.re = z.re * d->pm.re - z.im * d->pm.im; um.im = z.re * d->pm.im + z.im * d->pm.re;
    us.re = z.re * d->ps.re - z.im * d->ps.im; us.im = z.re * d->ps.im + z.im * d->ps.re;
    d->sm.re += um.re - ring[4u * k];      d->sm.im += um.im - ring[4u * k + 1u];
    d->ss.re += us.re - ring[4u * k + 2u]; d->ss.im += us.im - ring[4u * k + 3u];
    ring[4u * k] = um.re; ring[4u * k + 1u] = um.im; ring[4u * k + 2u] = us.re; ring[4u * k + 3u] = us.im;
    d->rpos++;
    t.re = d->pm.re * d->om.re - d->pm.im * d->om.im; t.im = d->pm.re * d->om.im + d->pm.im * d->om.re; d->pm = t;
    t.re = d->ps.re * d->os.re - d->ps.im * d->os.im; t.im = d->ps.re * d->os.im + d->ps.im * d->os.re; d->ps = t;
    if ((d->rpos & 255u) == 0) {                                  /* renormalise the phasors; the sums are recomputed exactly */
        uint32_t i;
        a = 1.5f - 0.5f * (d->pm.re * d->pm.re + d->pm.im * d->pm.im); d->pm.re *= a; d->pm.im *= a;
        a = 1.5f - 0.5f * (d->ps.re * d->ps.re + d->ps.im * d->ps.im); d->ps.re *= a; d->ps.im *= a;
        d->sm.re = d->sm.im = d->ss.re = d->ss.im = 0.0f;
        for (i = 0; i < L; i++) { d->sm.re += ring[4u * i]; d->sm.im += ring[4u * i + 1u]; d->ss.re += ring[4u * i + 2u]; d->ss.im += ring[4u * i + 3u]; }
    }
    if (d->rpos < L) return;
    m = __builtin_sqrtf(d->sm.re * d->sm.re + d->sm.im * d->sm.im);
    s = __builtin_sqrtf(d->ss.re * d->ss.re + d->ss.im * d->ss.im);
    {                                                            /* envelope peaks: fast attack, ~16 bit decay; floors the other way round */
        float dk = 1.0f / (16.0f * (float)L), at = 0.25f;
        d->mpk += (m > d->mpk ? at : dk) * (m - d->mpk);
        d->spk += (s > d->spk ? at : dk) * (s - d->spk);
        d->mfl += (m < d->mfl ? at : dk) * (m - d->mfl);
        d->sfl += (s < d->sfl ? at : dk) * (s - d->sfl);
    }
    if (d->locked && d->lost_n < (uint32_t)(0.5f * FS_IN / DGX_NFFT) && d->on_v)    /* squelch: the pair gone for 0.5 s (0.25 s lost characters at -6 dB) */
        d->on_v(d->ctx, (m - s) - 0.5f * ((d->mpk - d->mfl) - (d->spk - d->sfl)));
    else if (d->on_v) d->on_v(d->ctx, 0.0f);                    /* (0 = no signal: the owners reset their framing) */
}

void dgx_fsk_feed(dgx_fsk_t *d, const int16_t *x, uint32_t n)
{
    uint32_t i, j;
    for (i = 0; i < n; i++) {
        float s = (float)x[i], t;
        d->fbuf[d->fpos] = s;
        d->fpos = (d->fpos + 1u) % DGX_NFFT;
        if (d->fpos == 0) search(d);
        d->xr[d->xp] = s * d->wr; d->xi[d->xp] = s * d->wi;
        d->xp = (d->xp + 1u) % DGX_FSK_NTAP;
        t = d->wr * d->cr - d->wi * d->ci; d->wi = d->wr * d->ci + d->wi * d->cr; d->wr = t;
        if (++d->dec == 4u) {
            dgx_c z = { 0.0f, 0.0f };
            d->dec = 0;
            for (j = 0; j < DGX_FSK_NTAP; j++) { uint32_t q = (d->xp + j) % DGX_FSK_NTAP; z.re += d->h[j] * d->xr[q]; z.im += d->h[j] * d->xi[q]; }
            t = 1.5f - 0.5f * (d->wr * d->wr + d->wi * d->wi); d->wr *= t; d->wi *= t;
            demod(d, z);
        }
    }
}
