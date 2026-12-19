/* SPDX-License-Identifier: GPL-3.0-or-later
 * dec_selcal.c - SELCAL (aviation HF selective calling, ICAO Annex 10 Vol. I 3.7 / ARINC 714) on 8 kS/s USB audio (digi_x.h).
 *
 * A call is two tone pairs: tones A+B for 1.0 +- 0.25 s, a gap of 0.2 +- 0.1 s, tones C+D for 1.0 +- 0.25 s (16 tones, letters
 * A-S without I N O; the four letters of a code are distinct).  Own code: per tone a complex mixer and two cascaded one-pole low
 * passes (constant Q: corner 2.5 % of the tone, -2.7 dB at the +-1.5 % tolerance, the neighbour tone 10.9 % away -26 dB), the
 * powers sampled every 20 ms and averaged over 320 ms; per tone a noise floor (slow average while the tone is not one of a
 * pair).  A tick holds a pair when the two strongest tones are >= 3 dB over their floors, within 9 dB of each other and >= 3 dB
 * over every other tone's SNR; a pair stable for 0.6 .. 1.7 s is a half call; two halves with four distinct letters and a gap
 * <= 0.5 s = "SELCAL AB-CD".  Sensitivity (test_hf selcal_sweep): 50 % at about -11 dB per tone in 2500 Hz, 85 % at -10 dB
 * (letters of each pair in alphabetical order, as the codes are assigned).  Line: snr_db = the weakest tone, in 2500 Hz;
 * quality = its SNR in the tone filter (dB); aux = the code as 4 letter indices 0..15, 4 bits each (A high nibble).
 * CPU: 16 tones x (table sin/cos + 2 complex one-poles) per sample: about 2.8 M instructions/s (0.7 % of the A9). */
#include <stdint.h>
#include <string.h>
#include "digi.h"
#include "digi_math.h"
#include "digi_x.h"

#define SC_NT    16
#define SC_TICK  160u                   /* 20 ms */
#define SC_RING  4096u
static const char  SC_LET[SC_NT + 1] = "ABCDEFGHJKLMPQRS";
static const float SC_F[SC_NT] = { 312.6f, 346.7f, 384.6f, 426.6f, 473.2f, 524.8f, 582.1f, 645.7f,
                                   716.1f, 794.3f, 881.0f, 977.2f, 1083.9f, 1202.3f, 1333.5f, 1479.1f };
#define SC_QC    0.025f                 /* one-pole corner / tone frequency */
#define SC_THR   2.0f                   /* 3 dB (on the 320 ms average) */
#define SC_SEP   2.0f                   /* 3 dB over the third tone */
#define SC_W     16u                    /* ticks averaged (320 ms) */
#define SC_BAL   7.94f                  /* 9 dB between the two */

typedef struct {
    digi_x_cfg_t cfg;
    int16_t  ring[SC_RING]; uint32_t rd, wr, dropped;
    uint32_t ph[SC_NT], inc[SC_NT];
    float    a[SC_NT];                  /* one-pole coefficient */
    float    y1r[SC_NT], y1i[SC_NT], y2r[SC_NT], y2i[SC_NT];
    float    floor_[SC_NT];
    float    hist[SC_W][SC_NT], sum[SC_NT]; uint32_t hpos;
    uint32_t nfl;                       /* ticks of floor training */
    uint32_t tpos;                      /* samples into the tick */
    uint32_t ticks;
    /* pair runs */
    int8_t   run_a, run_b; uint16_t run_len, run_miss; uint32_t run_t0; float run_snr, run_snrf;
    int8_t   cand_a, cand_b; uint8_t cand_n;
    int8_t   h1_a, h1_b; uint32_t h1_end; float h1_snr, h1_snrf; uint8_t have_h1;
    uint32_t calls;
} sc_t;

static int sc_init(void *st, const digi_x_cfg_t *cfg)
{
    sc_t *s = (sc_t *)st;
    if (!s || !cfg) return DIGI_ERR_ARG;
    memset(s, 0, sizeof *s);
    s->cfg = *cfg;
    for (int k = 0; k < SC_NT; k++) {
        s->inc[k] = (uint32_t)(SC_F[k] / 8000.0f * 4294967296.0f + 0.5f);
        s->a[k] = 1.0f - dm_expf(-DM_2PI * SC_QC * SC_F[k] / 8000.0f);
        s->floor_[k] = 1e-3f;
    }
    s->run_a = s->cand_a = -1;
    return 0;
}

static void sc_feed(void *st, const int16_t *x, uint32_t n)
{
    sc_t *s = (sc_t *)st;
    for (uint32_t i = 0; i < n; i++) {
        if (s->wr - s->rd >= SC_RING) { s->rd++; s->dropped++; }
        s->ring[s->wr++ & (SC_RING - 1u)] = x[i];
    }
}

static void emit(sc_t *s, int a, int b, int c, int d, float snr, float snrf)
{
    digi_result_t r;
    memset(&r, 0, sizeof r);
    r.mode = DIGI_X;
    memcpy(r.text, "SELCAL ", 7);
    r.text[7] = SC_LET[a]; r.text[8] = SC_LET[b]; r.text[9] = '-'; r.text[10] = SC_LET[c]; r.text[11] = SC_LET[d]; r.text[12] = 0;
    r.snr_db = snr; r.quality = (int16_t)snrf;
    r.aux = (a << 12) | (b << 8) | (c << 4) | d;
    s->calls++;
    if (s->cfg.on_result) s->cfg.on_result(s->cfg.user, &r);
}

/* a run of one pair ended: a half call when its length fits */
static void run_end(sc_t *s)
{
    uint32_t len = s->run_len;
    if (s->run_a >= 0 && len >= 30u && len <= 85u) {          /* 0.6 .. 1.7 s (the 320 ms average stretches a run) */
        float snr = s->run_snr / (float)len, snrf = s->run_snrf / (float)len;
        if (s->have_h1 && (int32_t)(s->run_t0 - s->h1_end) <= 25 && s->run_a != s->h1_a && s->run_a != s->h1_b && s->run_b != s->h1_a && s->run_b != s->h1_b) {
            emit(s, s->h1_a, s->h1_b, s->run_a, s->run_b, snr < s->h1_snr ? snr : s->h1_snr, snrf < s->h1_snrf ? snrf : s->h1_snrf);
            s->have_h1 = 0;
        } else {
            s->h1_a = s->run_a; s->h1_b = s->run_b; s->h1_end = s->ticks; s->h1_snr = snr; s->h1_snrf = snrf; s->have_h1 = 1;
        }
    }
    s->run_a = -1; s->run_len = 0; s->run_miss = 0; s->run_snr = s->run_snrf = 0.0f;
}

static void tick(sc_t *s)
{
    float p[SC_NT], q[SC_NT];
    int i1 = -1, i2 = -1, pa = -1, pb = -1;
    for (int k = 0; k < SC_NT; k++) {
        float pn = s->y2r[k] * s->y2r[k] + s->y2i[k] * s->y2i[k];
        s->sum[k] += pn - s->hist[s->hpos][k]; s->hist[s->hpos][k] = pn;
        p[k] = s->sum[k] * (1.0f / (float)SC_W); if (p[k] < 0.0f) p[k] = 0.0f;
        q[k] = p[k] / s->floor_[k];
        if (i1 < 0 || q[k] > q[i1]) { i2 = i1; i1 = k; } else if (i2 < 0 || q[k] > q[i2]) i2 = k;
    }
    s->ticks++;
    if (++s->hpos == SC_W) {                                  /* (the running sums again from the window: no float drift) */
        s->hpos = 0;
        for (int k = 0; k < SC_NT; k++) { float t = 0.0f; for (uint32_t j = 0; j < SC_W; j++) t += s->hist[j][k]; s->sum[k] = t; }
    }
    if (s->nfl < 25u) {                                       /* 0.5 s of training: the floors start at the mean level */
        for (int k = 0; k < SC_NT; k++) s->floor_[k] = s->nfl ? s->floor_[k] + (p[k] - s->floor_[k]) / (float)(s->nfl + 1u) : p[k] + 1e-6f;
        s->nfl++;
        return;
    }
    {
        float q3 = 0.0f;
        for (int k = 0; k < SC_NT; k++) if (k != i1 && k != i2 && q[k] > q3) q3 = q[k];
        if (q[i2] >= SC_THR && q[i1] <= q[i2] * SC_BAL && q[i2] >= SC_SEP * (q3 > 1.0f ? q3 : 1.0f) &&
            p[i1] <= p[i2] * SC_BAL) { pa = i1 < i2 ? i1 : i2; pb = i1 < i2 ? i2 : i1; }
    }
#ifdef SC_DEBUG
    { extern int printf(const char *, ...); printf("t %u top %c %.1f %c %.1f pair %d %d run %d len %u\n", s->ticks, SC_LET[i1], 10 * dm_log10f(q[i1]), SC_LET[i2], 10 * dm_log10f(q[i2]), pa, pb, s->run_a, s->run_len); }
#endif
    for (int k = 0; k < SC_NT; k++) {                         /* floors: slow (2 s) while not one of the pair */
        if (k == pa || k == pb) continue;
        s->floor_[k] += (p[k] - s->floor_[k]) * (pa >= 0 || q[k] < 4.0f ? 0.01f : 0.0005f);   /* (a lone tone: very slow) */
        if (s->floor_[k] < 1e-6f) s->floor_[k] = 1e-6f;
    }
    /* pair runs: a run ends on 4 ticks without its pair, or on a different pair seen in 3 ticks running */
    if (pa >= 0 && s->run_a == pa && s->run_b == pb) {
        float qa = q[pa] - 1.0f, qb = q[pb] - 1.0f, qm = qa < qb ? qa : qb;
        int km = qa < qb ? pa : pb;
        /* SNR in 2500 Hz: tone power / (floor per Hz x 2500); the cascade's noise bandwidth is pi fc / 2 */
        float bn = DM_PI * SC_QC * SC_F[km] * 0.5f;
        s->run_len++; s->run_miss = 0; s->cand_n = 0;
        s->run_snr += 10.0f * dm_log10f((qm > 1e-3f ? qm : 1e-3f) * bn / 2500.0f);
        s->run_snrf += 10.0f * dm_log10f(qm > 1e-3f ? qm : 1e-3f);
        return;
    }
    if (pa >= 0) {
        if (pa == s->cand_a && pb == s->cand_b) s->cand_n++; else { s->cand_a = (int8_t)pa; s->cand_b = (int8_t)pb; s->cand_n = 1; }
        if (s->run_a < 0 || s->cand_n >= 3u) {
            if (s->run_a >= 0) run_end(s);
            s->run_a = (int8_t)pa; s->run_b = (int8_t)pb; s->run_len = s->cand_n; s->run_t0 = s->ticks - s->cand_n; s->run_miss = 0;
            s->cand_n = 0;
        }
        return;
    }
    if (s->run_a >= 0 && ++s->run_miss >= 4u) run_end(s);
    s->cand_n = 0;
    if (s->have_h1 && s->ticks - s->h1_end > 25u && s->run_a < 0) s->have_h1 = 0;
}

static int sc_step(void *st, uint32_t budget_us)
{
    sc_t *s = (sc_t *)st;
    uint32_t nt = budget_us / 250u + 1u;                      /* about 0.2 ms per tick on the A9 */
    while (nt--) {
        if (s->wr - s->rd < SC_TICK - s->tpos) {
            /* partial tick: take what is there */
            if (s->wr == s->rd) return DIGI_IDLE;
        }
        while (s->rd != s->wr && s->tpos < SC_TICK) {
            float x = (float)s->ring[s->rd++ & (SC_RING - 1u)] * (1.0f / 32768.0f);
            for (int k = 0; k < SC_NT; k++) {
                float sn, cs, a = s->a[k];
                dm_fast_sincos_u32(s->ph[k], &sn, &cs);
                s->ph[k] += s->inc[k];
                s->y1r[k] += a * (x * cs - s->y1r[k]); s->y1i[k] += a * (-x * sn - s->y1i[k]);
                s->y2r[k] += a * (s->y1r[k] - s->y2r[k]); s->y2i[k] += a * (s->y1i[k] - s->y2i[k]);
            }
            s->tpos++;
        }
        if (s->tpos < SC_TICK) return DIGI_IDLE;
        s->tpos = 0;
        tick(s);
    }
    return s->wr - s->rd >= SC_TICK ? DIGI_BUSY : DIGI_IDLE;
}

const digi_xmode_t digi_xmode_selcal = {
    .name = "selcal", .input = DIGI_X_AUDIO, .nsub = 1, .iq_rate_min = 0, .state_bytes = sizeof(sc_t),
    .init = sc_init, .feed_iq = 0, .feed_audio = sc_feed, .step = sc_step,
};
