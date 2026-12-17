/* SPDX-License-Identifier: MIT
 * digi_cw.c - CW stream decoder.  Interface and result format: digi_cw.h.
 *
 *   ring (8 kS/s) -> blocks of 128 samples -> +-- STFT (512, hop 256, Hann): per-bin average, local noise floor,
 *                                             |   candidate tones and humps, channel supervision, re-tuning
 *                                             +-- per channel: mixer -> 128-tap decimator (16:1, 500 S/s)
 *                                                 -> narrow detector: two complex one-poles (bandwidth ~ 1 / dot) -> |.|
 *                                                 -> band detector:   one complex pole (the measured spread) -> |.|^2
 *                                                                     -> two real one-poles -> sqrt   (non-coherent)
 *                                                 -> one of them (tone / Doppler-spread signal) -> threshold between the
 *                                                    noise level and a key-down level that follows fading within a
 *                                                    few dots, hysteresis -> debounce -> elements
 *                                                 -> timing model: dot length by a log-domain grid fit with the
 *                                                    signal's own dash : dot and character-gap ratios, two-cluster
 *                                                    split of the recent marks and gaps -> character assembler -> text
 *   The tone is followed by a second-order frequency loop (drift) and re-tuned from the STFT after a step.
 *   No language model and no dictionary: only timing statistics (and "mostly single elements" = noise).
 */
#include "digi_cw.h"
#include "digi_math.h"
#include <string.h>
#ifdef CW_DEBUG
#include <stdio.h>
#include <math.h>
#define CW_LOG(...) fprintf(stderr, __VA_ARGS__)
static double dbg_n, dbg_s1, dbg_s2, dbg_N, dbg_sd;      /* developer build only: envelope statistics of the channels */
#else
#define CW_LOG(...) ((void)0)
#endif

#define FS2        500.0f                /* channel rate */
#define DEC        16u
#define NOUT       (DIGI_CW_BLOCK / DEC) /* channel samples per block */
#define BIN_HZ     (8000.0f / (float)DIGI_CW_NFFT)
#define NBIN       (DIGI_CW_NFFT / 2u + 1u)
#ifndef SPAWN_THR
#define SPAWN_THR 2.8f                  /* tone score (smoothed power / local floor) to start a probe */
#endif
#ifndef WSPAWN_THR
#define WSPAWN_THR 2.0f                /* hump score (mean of 7 bins / local floor) to start a band probe */
#endif
#ifndef K_THR
#define K_THR 0.45f                 /* threshold position between noise and key-down level (weak signals) */
#endif
#ifndef K_THR2
#define K_THR2 0.25f                /* ... slope for the part of the range beyond 10 noise sd (strong signals: fading) */
#endif
#ifndef KB
#define KB         1.0f                  /* narrow filter bandwidth per pole = KB / dot length */
#endif
#ifndef KBW
#define KBW        0.7f                  /* band detector: post-detection bandwidth per pole = KBW / dot length */
#endif
#ifndef FIT_ACCEPT
#define FIT_ACCEPT 0.10f
#endif
#ifndef FIT_LOCK
#define FIT_LOCK 0.085f
#endif
#ifndef FIT_LOCK_STRONG
#define FIT_LOCK_STRONG 0.055f          /* ... for a signal more than 10 noise sd above the noise */
#endif
#ifndef FIT_LOCK_WIDE
#define FIT_LOCK_WIDE 0.065f            /* ... for the band detector */
#endif
#ifndef FIT_UNLOCK
#define FIT_UNLOCK 0.20f
#endif
#ifndef HOP_LOCK
#define HOP_LOCK   0.40f                 /* band detector: mean frequency hop between marks / band half-width */
#endif
#ifndef HOP_UNLOCK
#define HOP_UNLOCK 0.55f
#endif
#ifndef S_DOTS
#define S_DOTS     6.0f                  /* leak of the key-down level: this many dots (0.3 .. 1.2 s) */
#endif
#ifndef TM
#define TM         0.42f                 /* dot / dash threshold position between the two cluster means */
#endif
#ifndef TG
#define TG         0.50f                 /* same for the gaps inside / between characters */
#endif
#ifndef FLL_K2
#define FLL_K2     0.3f                  /* drift loop: Hz/s per Hz of error and update */
#endif
#ifndef NCAL
#define NCAL       1.0f
#endif
#ifndef WEAK_K
#define WEAK_K     0.6f                  /* a single-element character below this part of the key-down level is noise */
#endif
#define NSD        0.523f                /* sd / mean of a Rayleigh envelope */
#define L3         1.0986123f            /* ln 3 */
#define LR_LO      0.8329f               /* ln 2.3 */
#define LR_HI      1.3610f               /* ln 3.9 */
#define LW         0.8473f               /* ln (7 / 3) */

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
static float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

/* ----------------------------------------------------------------------------------------- results */
static void ch_flush(digi_cw_t *d, digi_cw_chan_t *c)
{
    if (!c->ntxt) return;
    c->txt[c->ntxt] = 0;
    if (d->cfg.on_result) {
        digi_result_t r;
        memset(&r, 0, sizeof r);
        r.mode = DIGI_CW;
        uint32_t n = c->ntxt < sizeof r.text - 1 ? c->ntxt : (uint32_t)sizeof r.text - 1;
        memcpy(r.text, c->txt, n);
        r.quality = (int16_t)(100.0f / (1.0f + 20.0f * c->fit));
        r.snr_db = c->snr_db;
        r.freq_hz = c->f;
        r.aux = (int32_t)(600.0f / c->d + 0.5f);
        d->cfg.on_result(d->cfg.user, &r);
    }
    c->ntxt = 0;
}

static void ch_put(digi_cw_t *d, digi_cw_chan_t *c, const char *s)
{
    while (*s && c->ntxt < 40) c->txt[c->ntxt++] = *s++;
    if (c->ntxt >= 16) ch_flush(d, c);
}

static uint32_t popc12(uint32_t v)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < 12; i++) n += (v >> i) & 1u;
    return n;
}

static void emit_char(digi_cw_t *d, digi_cw_chan_t *c)
{
    if (!c->ncode) return;
    if (c->ncode == 1 && c->weak) { c->code = 1; c->ncode = 0; return; }      /* a lone weak blip: noise in a gap */
    const char *s = c->ncode <= 9 ? digi_cw_char(c->code) : 0;
    uint32_t one = c->ncode == 1;
    c->code = 1; c->ncode = 0;
    c->nchars++; d->chars++;
    c->badmask = (c->badmask << 1) | (s ? 0u : 1u);
    c->onemask = (c->onemask << 1) | one;
    c->need_sp = 1;
    ch_put(d, c, s ? s : "*");
    if (c->state == 2 && popc12(c->badmask) >= 5) c->steady = 2;     /* garbled: start over */
    if (c->state == 2 && c->nchars >= 12 && popc12(c->onemask) >= 10) c->steady = 2;   /* E T E E T ...: noise */
}

static void emit_space(digi_cw_t *d, digi_cw_chan_t *c)
{
    if (!c->need_sp) return;
    c->need_sp = 0;
    ch_put(d, c, " ");
    ch_flush(d, c);
}

/* thresholds between element classes, in samples at 500 S/s */
/* the limits follow the length bias (marks longer, gaps shorter by the same amount: threshold below half amplitude) */
static float thr_bias(const digi_cw_chan_t *c) { return clampf(0.5f * (c->m1 - c->g1), -0.35f * c->d, 0.35f * c->d); }
static float thr_mark(const digi_cw_chan_t *c)
{
    float b = thr_bias(c);
    return clampf(c->m1 + TM * (c->m3 - c->m1), 1.35f * c->d + b, 3.2f * c->d + b);
}
static float thr_char(const digi_cw_chan_t *c)
{
    float b = thr_bias(c);
    return clampf(c->g1 + TG * (c->g3 - c->g1), 1.35f * c->d - b, 3.2f * c->d - b);
}
static float thr_word(const digi_cw_chan_t *c)
{
    float w = (c->wrel > 0.0f ? c->wrel : 4.6f) * c->d, lo = 1.3f * thr_char(c);
    return w > lo ? w : lo;
}

static void asm_code(const digi_cw_chan_t *c, float dur, uint32_t *code, uint32_t *ncode)
{
    int dash = dur > thr_mark(c);
    if (dur > 2.2f * MAX(c->m3, 3.0f * c->d)) *ncode = 99;          /* not a character element */
    if (*ncode < 90) { *code = (*code << 1) | (uint32_t)dash; (*ncode)++; }
    if (*ncode > 9 && *ncode < 90) *ncode = 99;
}

static void asm_mark(digi_cw_chan_t *c, float dur) { asm_code(c, dur, &c->code, &c->ncode); }

/* ------------------------------------------------------------------------------------- speed estimate */
/* ln-domain fit of the last elements to marks {1, r} and gaps {1, g, >= g * 7/3} dot lengths (lr = ln r, lc = ln g);
 * returns the mean squared log error, *dout the dot length (samples).  bias: marks are that much longer and gaps
 * shorter than keyed (threshold below half amplitude); lcen > 0: only dot lengths within +-25 % of exp(lcen). */
static float fit_dot(const digi_cw_t *d, const digi_cw_chan_t *c, float lr, float lc, float bias, float lcen, float *dout)
{
    uint32_t n = MIN(c->nel, 20u);
    float lt[20]; uint8_t mk[20];
    float lw = lc + LW, lx = lr + 0.79f;                 /* marks beyond 2.2 dashes: a carrier, not an element */
    for (uint32_t i = 0; i < n; i++) {
        uint32_t idx = (c->el_head + DIGI_CW_NEL - n + i) % DIGI_CW_NEL;
        mk[i] = c->el_mark[idx];
        lt[i] = dm_logf(MAX(c->el[idx] + (mk[i] ? -bias : bias), 1.0f));
    }
    float best = 1e30f; uint32_t bg = DIGI_CW_NGRID;
    for (uint32_t g = 0; g < DIGI_CW_NGRID; g++) {
        float tot = 0.0f, lg = d->cgrid[g];
        if (lcen > 0.0f && dm_fabsf(lg - lcen) > 0.25f) continue;
        for (uint32_t i = 0; i < n; i++) {
            float x = lt[i] - lg, e1 = x * x;
            if (mk[i]) {
                float e3 = x > lx ? 0.3f : (x - lr) * (x - lr) + 0.01f;
                e3 = MIN(e1, e3);
                tot += lcen > 0.0f ? MIN(e3, 0.8f) : e3;      /* locked: one click must not break the lock */
            } else {
                float e3 = (x - lc) * (x - lc) + 0.01f;
                float e7 = x > lw ? 0.02f : (x - lw) * (x - lw) + 0.02f;
                tot += MIN(e1, MIN(e3, e7));
            }
        }
        if (tot < best) { best = tot; bg = g; }
    }
    if (bg >= DIGI_CW_NGRID) { *dout = c->d; return 1.0f; }
    float lg = d->cgrid[bg], sum = 0.0f; uint32_t cnt = 0;
    for (uint32_t i = 0; i < n; i++) {
        float x = lt[i] - lg, e1 = x * x, r;
        if (mk[i]) {
            if (x > lx) continue;
            float e3 = (x - lr) * (x - lr) + 0.01f;
            r = e1 <= e3 ? x : x - lr;
        } else {
            float e3 = (x - lc) * (x - lc) + 0.01f;
            float e7 = x > lw ? 0.02f : (x - lw) * (x - lw) + 0.02f;
            if (e1 <= e3 && e1 <= e7) r = x; else if (e3 <= e7) r = x - lc; else { if (x > lw) continue; r = x - lw; }
        }
        sum += r; cnt++;
    }
    if (cnt) lg += sum / (float)cnt;
    *dout = clampf(dm_expf(lg), d->dmin, d->dmax);
    return best / (float)(n ? n : 1);
}

/* two clusters of n values (n <= 20): 1 and the two means when the split is convincing (both classes present,
 * a clear step between them) */
static int two_means(const float *in, uint32_t n, float *lo, float *hi)
{
    float v[20];
    if (n < 6 || n > 20) return 0;
    for (uint32_t i = 0; i < n; i++) {
        float x = in[i]; uint32_t j = i;
        while (j > 0 && v[j - 1] > x) { v[j] = v[j - 1]; j--; }
        v[j] = x;
    }
    float tot = 0.0f;
    for (uint32_t i = 0; i < n; i++) tot += v[i];
    float s0 = 0.0f, best = 0.0f; uint32_t bi = 0;
    for (uint32_t i = 1; i < n; i++) {
        s0 += v[i - 1];
        float m0 = s0 / (float)i, m1 = (tot - s0) / (float)(n - i), q = (float)i * (float)(n - i) * (m1 - m0) * (m1 - m0);
        if (q > best) { best = q; bi = i; }
    }
    if (bi < 2 || n - bi < 2) return 0;
    s0 = 0.0f;
    for (uint32_t i = 0; i < bi; i++) s0 += v[i];
    float m0 = s0 / (float)bi, m1 = (tot - s0) / (float)(n - bi);
    if (m0 <= 0.0f || m1 < 1.5f * m0 || v[bi] < 1.2f * v[bi - 1]) return 0;
    *lo = m0; *hi = m1;
    return 1;
}

/* dot / dash and inside / between-character gap clusters from the element history, else the running means */
static void clusters(digi_cw_chan_t *c, int mark, float dur)
{
    float v[20]; uint32_t n = 0;
    /* gaps: only those that can be inside or between characters of run-together keying; longer ones (wide letter
     * spacing, Farnsworth, words) are told apart by the word-gap logic and need no cluster here */
    float lim = mark ? 2.2f * MAX(c->m3, 3.0f * c->d) : 4.2f * c->d;
    for (uint32_t i = 1; i <= c->nel && n < 20; i++) {
        uint32_t ix = (c->el_head + DIGI_CW_NEL - i) % DIGI_CW_NEL;
        if (c->el_mark[ix] != (uint8_t)mark || c->el[ix] >= lim) continue;
        v[n++] = c->el[ix];
    }
    float lo, hi;
    if (two_means(v, n, &lo, &hi)) {
        if (mark) { c->m1 += 0.5f * (lo - c->m1); c->m3 += 0.5f * (hi - c->m3); }
        else { c->g1 += 0.5f * (lo - c->g1); c->g3 += 0.5f * (hi - c->g3); }
    } else if (c->nel >= 6) {
        if (mark) {
            if (dur < thr_mark(c)) c->m1 += 0.15f * (dur - c->m1);
            else if (dur < lim) c->m3 += 0.15f * (dur - c->m3);
        } else {
            if (dur < thr_char(c)) c->g1 += 0.15f * (dur - c->g1);
            else if (dur < lim) c->g3 += 0.15f * (dur - c->g3);
        }
    }
    c->m1 = clampf(c->m1, 0.6f * c->d, 1.6f * c->d);
    c->m3 = clampf(c->m3, 1.8f * c->m1, 5.5f * c->m1);
    c->g1 = clampf(c->g1, 0.5f * c->d, 1.6f * c->d);
    c->g3 = clampf(c->g3, 1.5f * c->g1, 30.0f * c->g1);
}

static void set_bw(digi_cw_chan_t *c, float dot)
{
    float b = clampf(KB * FS2 / dot, 6.0f, 60.0f);
    c->alpha = 1.0f - dm_expf(-DM_2PI * b / FS2);
    b = clampf(KBW * FS2 / dot, 4.0f, 45.0f);
    c->alp = 1.0f - dm_expf(-DM_2PI * b / FS2);
    c->sdec = 1.0f / clampf(S_DOTS * dot, 150.0f, 600.0f);
}

static void set_band(digi_cw_chan_t *c, float bwh)
{
    c->bwh = clampf(bwh, 40.0f, 250.0f);
    c->alw = c->bwh >= 200.0f ? 1.0f : 1.0f - dm_expf(-DM_2PI * c->bwh / FS2);
}

static void set_osc(digi_cw_chan_t *c)
{
    float s, co;
    c->f = clampf(c->f, 100.0f, 3900.0f);
    dm_sincos_u32((uint32_t)((double)c->f * (4294967296.0 / 8000.0)), &s, &co);
    c->cr = co; c->ci = -s;
}

static void set_dot(digi_cw_chan_t *c, float dot)
{
    c->d = dot; c->m1 = dot; c->m3 = 3.0f * dot; c->g1 = dot; c->g3 = 3.0f * dot;
    set_bw(c, dot);
}

/* ------------------------------------------------------------------------------------------- channel */
/* back to probing: forget the elements and the speed, wide filter (speed change, lost sync) */
static void ch_reprobe(digi_cw_t *d, digi_cw_chan_t *c)
{
    CW_LOG("reprobe f=%.1f t=%u state=%u fit=%.3f d=%.1f\n", c->f, c->t, c->state, c->fit, c->d);
    if (c->state == 2) { emit_char(d, c); ch_flush(d, c); }
    c->state = 1; c->birth = c->t; c->t_mode = c->t;
    c->nel = 0; c->el_head = 0; c->nmarks = 0; c->seen_mark = 0; c->code = 1; c->ncode = 0;
    c->fit = 1.0f; c->t_last = c->t; c->diff_n = 0; c->cm = c->rm = 0; c->badmask = 0; c->onemask = 0; c->ngl = 0; c->wrel = 4.6f;
    c->hold = 0; c->weak = 0; c->Sref = 0.0f; c->dipmask = 0; c->dip = 0; c->dipn = 0;
    d->last_d = 0.0f;
    set_dot(c, clampf(30.0f, d->dmin, d->dmax));
}

/* the elements in the history as characters: dry = count only (*st: characters, single-element ones, undecodable) */
static void replay(digi_cw_t *d, digi_cw_chan_t *c, int dry, uint32_t *st)
{
    uint32_t code = 1, ncode = 0;
    if (!dry) { c->code = 1; c->ncode = 0; c->ntxt = 0; }
    for (uint32_t i = 0; i < c->nel; i++) {
        uint32_t idx = (c->el_head + DIGI_CW_NEL - c->nel + i) % DIGI_CW_NEL;
        float dur = c->el[idx];
        if (c->el_mark[idx]) { if (dry) asm_code(c, dur, &code, &ncode); else asm_mark(c, dur); }
        else if (dry) {
            if (dur > thr_char(c) && ncode) {
                st[0]++;
                if (ncode == 1) st[1]++;
                if (ncode > 9 || !digi_cw_char(code)) st[2]++;
                code = 1; ncode = 0;
            }
        } else {
            if (dur > thr_char(c)) emit_char(d, c);
            if (dur > thr_word(c)) emit_space(d, c);
        }
    }
}

/* word-gap threshold from the recent long gaps: two clusters (character / word gaps, also Farnsworth) when the sorted
 * gaps have a ratio >= 1.5 somewhere, else the standard 4.6 dots (or 1.9 x the median for slow character spacing) */
static void gap_update(digi_cw_chan_t *c, float dur)
{
    c->gl[c->gl_head] = dur / c->d; c->gl_head = (c->gl_head + 1) & 15u;
    if (c->ngl < 16) c->ngl++;
    if (c->ngl < 4) return;
    float v[16];
    for (uint32_t i = 0; i < c->ngl; i++) {
        float x = c->gl[i]; uint32_t j = i;
        while (j > 0 && v[j - 1] > x) { v[j] = v[j - 1]; j--; }
        v[j] = x;
    }
    /* the lowest jump between the sorted gaps that can be the one from letter gaps to word gaps (x 1.5 .. 4.5, nominal
     * 7/3; pauses between transmissions lie above it), with two or more gaps below it if there is one (a single gap cut
     * short by noise is not a class); the threshold stays below twice the letter gap */
    float best = 1.0f, thr = 0.0f;
    for (int pass = 0; pass < 2 && thr == 0.0f; pass++)
        for (uint32_t i = pass ? 1u : 2u; i < c->ngl; i++) {
            float r = v[i] / v[i - 1], t = MIN(dm_sqrtf(v[i] * v[i - 1]), 1.9f * v[i - 1]);
            if (r >= 1.5f && r <= 4.5f && t >= 4.0f) { best = r; thr = t; break; }
        }
    float med = v[c->ngl / 2];
    if (best >= 1.5f && thr >= 4.0f) c->wrel = thr;
    else c->wrel = med > 4.8f ? clampf(1.9f * med, 4.6f, 60.0f) : 4.6f;
}

/* Morse-like structure in the recent elements: short gaps between elements and characters, some dashes.  Rules out
 * regular noise blips (all marks one length, only long gaps), which fit the timing model trivially. */
static int plausible(const digi_cw_chan_t *c)
{
    uint32_t n = MIN(c->nel, 20u), sg = 0, dash = 0;
    for (uint32_t i = 1; i <= n; i++) {
        uint32_t ix = (c->el_head + DIGI_CW_NEL - i) % DIGI_CW_NEL;
        float t = c->el[ix];
        if (c->el_mark[ix]) { if (t > thr_mark(c) && t < 2.2f * MAX(c->m3, 3.0f * c->d)) dash++; }
        else if (t > 0.5f * c->d && t < 4.0f * c->d) sg++;
    }
    return sg >= 3 && (dash >= 1 || sg >= 6);
}

static void ch_element(digi_cw_t *d, digi_cw_chan_t *c, int mark, float dur)
{
    uint32_t idx = c->el_head;
    c->el[idx] = dur; c->el_mark[idx] = (uint8_t)mark;
    CW_LOG("el f=%.0f %c %.0f (d=%.1f st=%u w=%u m %.1f %.1f g %.1f %.1f)\n", c->f, mark ? 'M' : 'g', dur, c->d, c->state, c->wide, c->m1, c->m3, c->g1, c->g3);
    c->el_head = (idx + 1) % DIGI_CW_NEL;
    if (c->nel < DIGI_CW_NEL) c->nel++;
    if (mark) c->nmarks++;
    else if (dur > thr_char(c) && c->started) gap_update(c, dur);
    if (c->nel >= 6) {
        float dn, fit;
        if (c->state == 2) {
            float bias = clampf(0.5f * (c->m1 - c->g1), -0.35f * c->d, 0.35f * c->d);
            float m1 = c->m1 - bias, g1 = c->g1 + bias;
            fit = fit_dot(d, c, clampf(dm_logf((c->m3 - bias) / m1), 0.69f, 1.55f), clampf(dm_logf((c->g3 + bias) / g1), 0.47f, 3.4f),
                          bias, dm_logf(c->d), &dn);
        } else {
            /* length bias from the short marks and the short gaps (lower quartiles: dots and gaps inside characters) */
            float vm[20], vg[20], bias = 0.0f, d2, f2; uint32_t nm = 0, ng = 0;
            for (uint32_t i = 1; i <= MIN(c->nel, 20u); i++) {
                uint32_t ix = (c->el_head + DIGI_CW_NEL - i) % DIGI_CW_NEL;
                float x = c->el[ix]; float *v = c->el_mark[ix] ? vm : vg; uint32_t *pn = c->el_mark[ix] ? &nm : &ng, j = (*pn)++;
                while (j > 0 && v[j - 1] > x) { v[j] = v[j - 1]; j--; }
                v[j] = x;
            }
            if (nm >= 3 && ng >= 3) {
                float ml = vm[nm / 4], gs = vg[ng / 4];
                bias = clampf(0.5f * (ml - gs), -0.3f * MIN(ml, gs), 0.3f * MIN(ml, gs) + 0.0f);
                if (dm_fabsf(bias) < 0.08f * (ml + gs)) bias = 0.0f;
            }
            fit = fit_dot(d, c, L3, L3, bias, 0.0f, &dn);
            f2 = fit_dot(d, c, LR_LO, L3, bias, 0.0f, &d2) + 0.004f; if (f2 < fit) { fit = f2; dn = d2; }
            f2 = fit_dot(d, c, LR_HI, L3, bias, 0.0f, &d2) + 0.004f; if (f2 < fit) { fit = f2; dn = d2; }
            if (fit < FIT_ACCEPT && bias != 0.0f) {       /* the clusters start with the bias */
                float sc = dn / c->d;
                c->m1 = (dn + bias) / sc; c->g1 = (dn - bias) / sc; c->m3 = (3.0f * dn + bias) / sc; c->g3 = (3.0f * dn - bias) / sc;
            }
        }
        /* band detector: up to 30 wpm.  Faster "keying" is the fading of the spread signal, and following it would
         * shorten the smoothing until every fade is an element */
        if (c->wide && dn < 20.0f) fit = 1.0f;
        if (fit < FIT_ACCEPT) {
            float scale = dn / c->d;
            c->m1 *= scale; c->m3 *= scale; c->g1 *= scale; c->g3 *= scale;
            c->d = dn;
            set_bw(c, dn);
            if (c->state == 2 && fit < 0.06f) d->last_d = dn;
        }
        c->fit = fit;
    }
    clusters(c, mark, dur);
    if (c->state == 1) {
        float rng = c->S - c->N;
        /* a strong signal has clean edges: its timing must fit well (random bursts of a voice or of noise fit two
         * clusters to 0.05 .. 0.07); a spread signal must stand well above the band noise and stay on one frequency */
        float flock = rng > 10.0f * c->nsd ? FIT_LOCK_STRONG : FIT_LOCK;
        int wok = !c->wide || (rng > 6.0f * c->nsd && c->nel >= 14 && !(c->nhop >= 5 && c->hop > HOP_LOCK * c->bwh));
        if (c->nel >= 10 && c->nmarks >= 4 && c->fit < flock && rng > 4.0f * c->nsd && wok && plausible(c) &&
            (c->d > d->dmin * 1.08f || c->fit < 0.04f)) {
            uint32_t st[3] = { 0, 0, 0 };
            replay(d, c, 1, st);
            int bad = (st[1] >= 3 && st[1] * 10 > st[0] * 6) || (st[2] >= 2 && st[2] * 2 > st[0]);
            /* band detector (a faded carrier keys itself at random): only text that reads, and a tight timing */
            if (c->wide && (st[0] < 3 || st[2] > 0 || st[1] * 3 > st[0] || c->fit > FIT_LOCK_WIDE)) bad = 1;
            /* 38 wpm and more: the filter is as wide as a spread carrier, whose fading then looks like fast keying */
            if (!c->wide && c->d < 16.0f && (c->nel < 16 || st[2] > 0 || c->fit > 0.045f)) bad = 1;
            if (!bad) {
                c->state = 2;
                d->locks++;
                if (c->wide) d->wide_locks++;
                c->badmask = 0; c->onemask = 0; c->nchars = 0;
                replay(d, c, 0, 0);
            }
        }
    } else if (c->state == 2) {
        if (c->fit > FIT_UNLOCK || (c->nel >= 20 && !plausible(c)) ||
            (c->wide && c->nhop >= 8 && c->hop > HOP_UNLOCK * c->bwh)) { ch_reprobe(d, c); return; }
        if (mark) {                       /* most recent marks far from the assumed dot / dash lengths: speed changed */
            uint32_t nm = 0, nshort = 0, nlong = 0, keep = 0, km = 0;
            for (uint32_t i = 1; i <= c->nel && nm < 8; i++) {
                uint32_t ix = (c->el_head + DIGI_CW_NEL - i) % DIGI_CW_NEL;
                if (!c->el_mark[ix]) continue;
                nm++;
                if (c->el[ix] < 0.6f * c->d) nshort++;
                if (c->el[ix] > 6.5f * c->d) { nlong++; keep = i; km = nm; }
            }
            if (nm >= 8 && nlong >= 2) {        /* slower: the elements since the first long mark are of the new speed */
                uint32_t head = c->el_head;
                c->code = 1; c->ncode = 0;
                ch_reprobe(d, c);
                c->el_head = head; c->nel = keep; c->nmarks = km; c->seen_mark = 1;
                return;
            }
            if (nm >= 8 && nshort >= 5) { ch_reprobe(d, c); return; }
        }
        if (mark) asm_mark(c, dur);
    }
}

static void ch_commit(digi_cw_t *d, digi_cw_chan_t *c)
{
    float dur = (float)(c->diff_t - c->t_last);
    if (c->cm == 1 && c->hold) {          /* the end of a carrier: not an element */
        c->hold = 0; c->code = 1; c->ncode = 0;
    } else if (c->cm == 1 || c->seen_mark) {
        if (c->cm == 1) {
            float ref = c->Sref - c->N;
            c->weak = (ref > 8.0f * c->nsd && c->amax < c->N + WEAK_K * ref && c->amax < c->N + 5.0f * c->nsd) ? 1u : 0u;
            if (!c->weak) c->Sref = c->Sref > 0.0f ? c->Sref + 0.5f * (c->S - c->Sref) : c->S;
            if (c->wide && (c->mpr != 0.0f || c->mpi != 0.0f)) {      /* centre frequency of this mark against the last */
                float fm = dm_atan2f(c->mpi, c->mpr) * (FS2 / DM_2PI);
                if (c->nhop) c->hop += (c->nhop < 4 ? 0.5f : 0.2f) * (dm_fabsf(fm - c->fm_prev) - c->hop);
                c->fm_prev = fm; c->nhop++; c->mpr = c->mpi = 0.0f;
            }
            c->dipmask = (uint8_t)((c->dipmask << 1) | c->dip);
            /* keying inside the marks: much faster than the filter passes (speed-up, or a probe that began too slow) */
            if ((c->state == 2 || c->d > 20.0f) && popc12(c->dipmask) >= 3) c->steady = 3;
        }
        ch_element(d, c, c->cm, dur);
    }
    c->cm = c->rm;
    c->t_last = c->diff_t;
    c->diff_n = 0;
    c->amax = 0.0f; c->dip = 0; c->dipn = 0; c->gapq = 0;
    if (c->cm) { c->seen_mark = 1; c->gap_char = c->gap_word = 0; }
}

static void boot_done(digi_cw_chan_t *c)
{
    float *b = c->boot;
    for (uint32_t gap = 64; gap > 0; gap >>= 1)          /* shell sort, once per channel */
        for (uint32_t i = gap; i < 256; i++) {
            float v = b[i]; uint32_t j = i;
            for (; j >= gap && b[j - gap] > v; j -= gap) b[j] = b[j - gap];
            b[j] = v;
        }
    float top = 0.0f;
    for (uint32_t i = 235; i < 256; i++) top += b[i];
    if (c->wide) { c->N = MAX(1.05f * b[64], 1e-3f); c->nsd = 0.15f * c->N; }
    else { c->N = MAX(1.35f * b[64], 1e-3f); c->nsd = NSD * c->N; }
    c->S = MAX(top / 21.0f, c->N + 4.5f * c->nsd);
    c->q20 = b[51];
    c->started = 1;
    c->cm = c->rm = 0; c->t_last = c->t; c->diff_n = 0;
}

static void ch_sample(digi_cw_t *d, digi_cw_chan_t *c, float zr, float zi)
{
    c->t++;
    float pz = zr * zr + zi * zi;
    c->y1r += c->alpha * (zr - c->y1r); c->y1i += c->alpha * (zi - c->y1i);
    c->y2r += c->alpha * (c->y1r - c->y2r); c->y2i += c->alpha * (c->y1i - c->y2i);
    float pn = c->y2r * c->y2r + c->y2i * c->y2i;
    c->ur += c->alw * (zr - c->ur); c->ui += c->alw * (zi - c->ui);
    float q = c->ur * c->ur + c->ui * c->ui;
    c->p1 += c->alp * (q - c->p1); c->p2 += c->alp * (c->p1 - c->p2);
    float a = dm_sqrtf(c->wide ? c->p2 : pn);
    c->Pn += (pn - c->Pn) * (1.0f / 1000.0f);
    c->Pw += (q - c->Pw) * (1.0f / 1000.0f);
    if (!c->started) {
        c->boot[c->nboot < 256 ? c->nboot : 255] = a; c->nboot++;
        if (c->nboot >= 256) boot_done(c);
        c->pyr = c->y2r; c->pyi = c->y2i; c->pur = c->ur; c->pui = c->ui;
        return;
    }
    if (!c->cm && !c->rm && (float)(c->t - c->t_last) > c->d) {   /* 20th percentile of the gaps (past the tail of the mark) */
        float s = 0.004f * c->nsd;         /* slow: the samples are correlated over the filter's time constant */
        if (a < c->q20) c->q20 -= 0.8f * s; else c->q20 += 0.2f * s;
    }
    c->Pall += (pz - c->Pall) * (1.0f / 2000.0f);
    c->duty += ((float)c->cm - c->duty) * (1.0f / 2000.0f);
    float nsd = c->nsd, rng = c->S - c->N;
    /* locked (the filter matches the speed) and strong: a lower threshold rides through fades */
    float koff = (c->state != 2 || rng <= 10.0f * nsd) ? K_THR * rng : K_THR * 10.0f * nsd + K_THR2 * (rng - 10.0f * nsd);
    if (c->wide) koff = dm_sqrtf(0.5f * (c->S * c->S + c->N * c->N)) - c->N;      /* half power: no bias of the lengths */
    float thr = c->N + MAX(koff, 3.0f * nsd);
    float h = MIN(0.5f * nsd, 0.15f * rng);
    if (!c->rm) { if (a > thr + h) c->rm = 1; } else if (a < thr - h) c->rm = 0;
    if (a > c->amax) c->amax = a;
#ifdef CW_DEBUG
    dbg_n++; dbg_s1 += a; dbg_s2 += (double)a * a; dbg_N += c->N; dbg_sd += c->nsd;
#endif

    /* strong tone: the band filter (fast) sees the key going up again inside what the narrow filter holds as one mark */
    if (c->cm && c->rm && !c->wide) {
        if (q > c->Sq) c->Sq += 0.2f * (q - c->Sq);
        if (c->Sq > 30.0f * c->Ew && c->Ew > 0.0f) {
            if (q < 0.06f * c->Sq) { if (c->dipn < 250) c->dipn++; }
            else { if (c->dipn >= 2 && q > 0.25f * c->Sq) c->dip = 1; if (q > 0.25f * c->Sq) c->dipn = 0; }
        }
    }
    c->Sq -= c->Sq * (1.0f / 2500.0f);
    if (!c->cm && q > 9.0f * c->Ew) c->gapq++;

    /* debounce: the committed state follows the raw one after it has differed for m samples */
    if (c->rm != c->cm) {
        if (c->diff_n == 0) c->diff_t = c->t;
        c->diff_n++;
        uint32_t m = (uint32_t)clampf(0.3f * c->d, 3.0f, 24.0f);
        if (c->diff_n >= m) ch_commit(d, c);
    } else c->diff_n = 0;

    uint32_t since = c->t - c->t_last;
    if (c->cm) {
        if (since >= 2) {
            if (a > c->S) c->S += 0.12f * (a - c->S);
            else if (c->wide && c->rm) c->S += 0.03f * (a - c->S);   /* a noise-like signal: the mean, not its peaks */
        }
        if (c->rm && since >= 3) {                            /* frequency error on the key-down signal */
            if (c->wide) {
                float pr = c->ur * c->pur + c->ui * c->pui, pi = c->ui * c->pur - c->ur * c->pui;
                c->fcr += pr; c->fci += pi;
                c->mpr += pr; c->mpi += pi;
            } else {
                c->fcr += c->y2r * c->pyr + c->y2i * c->pyi;
                c->fci += c->y2i * c->pyr - c->y2r * c->pyi;
            }
            c->fcn++;
        }
        if (since > (uint32_t)MAX(750.0f, 10.0f * c->d)) {
            if (c->state == 2 && since < 45000u) {            /* a carrier after text (beacon): keep the timing, wait */
                if (!c->hold) { c->hold = 1; c->code = 1; c->ncode = 0; ch_flush(d, c); CW_LOG("hold f=%.1f t=%u\n", c->f, c->t); }
            } else c->steady = 1;
        }
    } else {
        c->fd -= c->fd * (1.0f / 1500.0f);
    }
    c->S -= (c->S - c->N) * c->sdec;
    c->S = MAX(c->S, c->N + 4.5f * c->nsd);
    if (c->Sref > c->N) c->Sref -= (c->Sref - c->N) * (1.0f / 2500.0f);
    if (c->fcn >= 20 || (c->fcn >= 6 && !c->rm)) {
        float err = clampf(dm_atan2f(c->fci, c->fcr) * (FS2 / DM_2PI), -15.0f, 15.0f);
        if (c->wide) c->f += 0.1f * err;
        else {
            c->f += (c->nmarks < 6 ? 0.6f : 0.3f) * err;
            if (c->nmarks >= 6) c->fd = clampf(0.98f * c->fd + FLL_K2 * err * (1.0f / FS2), -0.03f, 0.03f);
        }
        set_osc(c);
        c->fcr = c->fci = 0.0f; c->fcn = 0;
    }
    c->pyr = c->y2r; c->pyi = c->y2i; c->pur = c->ur; c->pui = c->ui;

    if (c->state == 2 && !c->cm && c->seen_mark) {          /* live gap: character and word ends */
        float gl = (float)((c->diff_n ? c->diff_t : c->t) - c->t_last);
        if (!c->gap_char && gl > thr_char(c)) { c->gap_char = 1; emit_char(d, c); }
        if (!c->gap_word && gl > thr_word(c)) { c->gap_word = 1; emit_space(d, c); }
    }
}

static void ch_block(digi_cw_t *d, digi_cw_chan_t *c, const float *x)
{
    memcpy(c->mre, c->mre + DIGI_CW_BLOCK, DIGI_CW_BLOCK * sizeof(float));
    memcpy(c->mim, c->mim + DIGI_CW_BLOCK, DIGI_CW_BLOCK * sizeof(float));
    float wr = c->wr, wi = c->wi, cr = c->cr, ci = c->ci;
    float *mr = c->mre + DIGI_CW_BLOCK, *mi = c->mim + DIGI_CW_BLOCK;
    for (uint32_t i = 0; i < DIGI_CW_BLOCK; i++) {
        float t = wr * cr - wi * ci;
        wi = wr * ci + wi * cr; wr = t;
        mr[i] = x[i] * wr; mi[i] = x[i] * wi;
    }
    float k = 1.5f - 0.5f * (wr * wr + wi * wi);
    c->wr = wr * k; c->wi = wi * k;
    for (uint32_t m = 0; m < NOUT; m++) {
        const float *pr = c->mre + DIGI_CW_BLOCK + DEC * m + DEC - DIGI_CW_NTAP + 0u;
        const float *pi = c->mim + DIGI_CW_BLOCK + DEC * m + DEC - DIGI_CW_NTAP + 0u;
        /* newest sample index e = BLOCK + 16 m + 15; window e-127 .. e = BLOCK + 16 m - 112 .. */
        float sr = 0.0f, si = 0.0f;
        for (uint32_t j = 0; j < DIGI_CW_NTAP; j++) { sr += d->h[j] * pr[j]; si += d->h[j] * pi[j]; }
        ch_sample(d, c, sr, si);
    }
    if (c->fd != 0.0f && c->state) {                     /* drift: move the oscillator between the loop updates */
        c->f += c->fd * (float)NOUT;
        set_osc(c);
    }
}

static void ch_start(digi_cw_t *d, digi_cw_chan_t *c, float f, int fixed, int wide, float bwh, float dot0)
{
    memset(c, 0, sizeof *c);
    c->state = 1; c->fixed = (uint8_t)fixed; c->wide = (uint8_t)wide;
    c->f = f; c->wr = 1.0f;
    set_osc(c);
    set_band(c, bwh);
    set_dot(c, clampf(dot0, d->dmin, d->dmax));          /* 20 wpm (36 for a broad tone) until the speed is known */
    if (d->last_d > 0.0f && !wide) set_dot(c, clampf(d->last_d, d->dmin, d->dmax));
    c->code = 1;
    c->fit = 1.0f;
    c->snr_db = -30.0f;
    c->wrel = 4.6f;
}

static uint32_t bin_of(float f)
{
    uint32_t k = (uint32_t)(clampf(f, 0.0f, 3990.0f) / BIN_HZ + 0.5f);
    return k < 2 ? 2 : k > NBIN - 3 ? NBIN - 3 : k;
}

static void ch_drop(digi_cw_t *d, digi_cw_chan_t *c, uint32_t black_blocks, int carrier)
{
    CW_LOG("drop f=%.1f t=%u state=%u bl=%u low=%u steady=%u\n", c->f, c->t, c->state, black_blocks, c->low_score_n, c->steady);
#ifdef CW_DEBUG
    if (dbg_n > 0) CW_LOG("  envelope: wide=%u bwh=%.0f alp=%.3f mean %.1f sd %.1f (model N %.1f nsd %.1f) nel=%u\n", c->wide, c->bwh, c->alp, dbg_s1 / dbg_n,
                          sqrt(dbg_s2 / dbg_n - (dbg_s1 / dbg_n) * (dbg_s1 / dbg_n)), dbg_N / dbg_n, dbg_sd / dbg_n, c->nel);
    dbg_n = dbg_s1 = dbg_s2 = dbg_N = dbg_sd = 0;
#endif
    if (c->state == 2) { emit_char(d, c); ch_flush(d, c); }
    c->ntxt = 0;
    if (black_blocks) {
        uint32_t k = 0;
        for (uint32_t i = 1; i < 8; i++) if ((int32_t)(d->black[i].until - d->black[k].until) < 0) k = i;
        d->black[k].f = c->f; d->black[k].until = d->tick + black_blocks;
        uint32_t kb = bin_of(c->f);
        d->black[k].lvl = carrier ? MAX(d->avg[kb], MAX(d->avg[kb - 1], d->avg[kb + 1])) : 0.0f;
    }
    c->state = 0;
    d->drops++;
}

/* noise at the detector outputs from the STFT floor: complex noise of variance sx2 / 16 per unit-gain sample (500 of
 * 8000 S/s).  Narrow: power gain of the two cascaded one-poles g, Rayleigh mean 0.886 rms.  Band: gain of the one
 * pole aw / (2 - aw); the smoothed power has the relative variance gp (1 + b) / (1 - b), b = (1 - aw)^2 (the squared
 * correlation of successive band samples), and its square root half that relative sd. */
static float pole2_gain(float al)
{
    float q = (1.0f - al) * (1.0f - al), om = 1.0f - q;
    return al * al * al * al * (1.0f + q) / (om * om * om);
}

static void ch_noise(const digi_cw_t *d, digi_cw_chan_t *c)
{
    uint32_t k = bin_of(c->f);
    if (!c->started || d->flo[k] <= 0.0f) return;
    float base = d->flo[k] * (1.0f / 192.0f) * (1.0f / 16.0f);
    c->En = base * pole2_gain(c->alpha);
    c->Ew = base * c->alw / (2.0f - c->alw);
    if (c->wide) {
        float b = (1.0f - c->alw) * (1.0f - c->alw);
        float rv = MIN(1.0f, pole2_gain(c->alp) * (1.0f + b) / (1.0f - b + 1e-6f));
        float rms = dm_sqrtf(c->Ew);
        c->N = rms * (1.0f - 0.125f * rv) * NCAL;
        c->nsd = 0.5f * dm_sqrtf(rv) * rms;
    } else {
        c->N = 0.8862f * dm_sqrtf(c->En) * NCAL;
        c->nsd = NSD * c->N;
    }
    /* the floor of the envelope itself (its 20th percentile) when it lies clearly above the model: coloured noise,
     * a slope under the channel, splatter - anything the STFT floor of the neighbourhood does not show */
    float ne = c->wide ? c->q20 / MAX(1.0f - 0.84f * c->nsd / (c->N + 1e-9f), 0.3f) : 1.876f * c->q20;
    if (ne > 1.3f * c->N) {
        float kn = MIN(ne / (c->N + 1e-9f), 3.0f);
        c->N *= kn; c->nsd *= kn; c->En *= kn * kn; c->Ew *= kn * kn;
    }
}

static void ch_snr(const digi_cw_t *d, digi_cw_chan_t *c)
{
    uint32_t k = bin_of(c->f);
    if (!c->started || d->flo[k] <= 0.0f || c->duty < 0.08f) return;
    float sx2 = d->flo[k] / 192.0f;                       /* noise variance per sample (Hann: sum w^2 = 192) */
    float sp = (c->Pall - sx2 * d->hg) / c->duty;         /* key-down power at the decimator output */
    c->snr_db = sp > 0.0f ? 10.0f * dm_log10f(2.0f * sp / (sx2 * 0.625f)) : -30.0f;
}

/* --------------------------------------------------------------------------------------------- STFT */
static void stft_frame(digi_cw_t *d)
{
    for (uint32_t i = 0; i < DIGI_CW_NFFT; i++) d->work[i] = d->hist[i] * d->win[i];
    digi_rfft_power(&d->fft, d->work, d->pw);
    float a = d->frames == 0 ? 1.0f : 0.08f;
    for (uint32_t k = 0; k < NBIN; k++) d->avg[k] += a * (d->pw[k] - d->avg[k]);
    d->frames++;
    uint32_t lo = d->klo > 3 ? d->klo - 3 : 1, hi = MIN(d->khi + 3, NBIN - 2);
    static const uint8_t off[8] = { 6, 9, 12, 16, 20, 25, 30, 36 };
    for (uint32_t k = lo; k <= hi; k++) {   /* a quarter of the bins per frame once the floor exists (bounded work per step) */
        if (d->frames > 8 && ((k + d->frames) & 3u) != 0) continue;
        /* floor: 25th percentile of the average at 16 bins 94 .. 560 Hz away (keying sidebands excluded) */
        float v[16]; int n = 0;
        for (int o = 0; o < 8; o++) {
            for (int s = -1; s <= 1; s += 2) {
                int q = (int)k + s * (int)off[o];
                if (q < 1) q = 2 - q;
                if (q > (int)NBIN - 2) q = 2 * ((int)NBIN - 2) - q;
                if (q < 1) q = 1;
                float x = d->avg[q]; int j = n++;
                while (j > 0 && v[j - 1] > x) { v[j] = v[j - 1]; j--; }
                v[j] = x;
            }
        }
        d->flo[k] = v[4] * (1.0f / 0.9f);
    }
}

/* power above the floor around bin k0 (+-w bins): centroid (Hz) and rms width (Hz), 0 when there is none; *exc = that
 * power in units of the floor of one bin (a few units are noise) */
static float band_sigma(const digi_cw_t *d, uint32_t k0, int w, float *fc, float *exc)
{
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f;
    for (int o = -w; o <= w; o++) {
        int q = (int)k0 + o;
        if (q < 1 || q > (int)NBIN - 2) continue;
        float p = d->avg[q] - 1.15f * d->flo[k0];
        if (p <= 0.0f) continue;
        s0 += p; s1 += p * (float)o; s2 += p * (float)o * (float)o;
    }
    *exc = s0 / (d->flo[k0] + 1e-9f);
    if (s0 <= 0.0f) { *fc = (float)k0 * BIN_HZ; return 0.0f; }
    float m = s1 / s0, v = s2 / s0 - m * m;
    *fc = ((float)k0 + m) * BIN_HZ;
    return BIN_HZ * dm_sqrtf(MAX(v, 0.0f));
}

static int blacklisted(digi_cw_t *d, float f, float width)
{
    for (uint32_t i = 0; i < 8; i++)
        if ((int32_t)(d->black[i].until - d->tick) > 0 && dm_fabsf(d->black[i].f - f) < width) {
            if (d->black[i].lvl > 0.0f) {          /* a carrier: over when it has gone or is keyed again */
                uint32_t k = bin_of(d->black[i].f);
                if (MAX(d->avg[k], MAX(d->avg[k - 1], d->avg[k + 1])) < 0.6f * d->black[i].lvl) { d->black[i].until = d->tick; continue; }
            }
            return 1;
        }
    return 0;
}

static void maybe_spawn(digi_cw_t *d)
{
    if (d->frames < 24 || d->cfg.f_fixed > 0.0f) return;
    digi_cw_chan_t *slot = 0; uint32_t act = 0;
    for (uint32_t i = 0; i < DIGI_CW_MAXSIG; i++) { if (d->ch[i].state) act++; else if (!slot) slot = &d->ch[i]; }
    if (!slot || act >= d->cfg.max_signals) return;
    float bs = SPAWN_THR, bf = 0.0f; uint32_t bk = 0;
    for (uint32_t k = d->klo; k <= d->khi; k++) {
        float sc = d->avg[k] / (d->flo[k] + 1e-9f);
        if (sc <= bs) continue;
        int ok = 1;
        for (int o = -3; o <= 3; o++) if (d->avg[k + o] > d->avg[k]) { ok = 0; break; }
        if (!ok) continue;
        /* a tone, not a broad hump (click splatter of a strong signal, noise lobes): clearly above the bins 4 and 5 away */
        if (d->avg[k] < 2.0f * 0.25f * (d->avg[k - 4] + d->avg[k + 4] + d->avg[k - 5] + d->avg[k + 5])) continue;
        float l0 = dm_logf(d->avg[k - 1] + 1e-9f), l1 = dm_logf(d->avg[k] + 1e-9f), l2 = dm_logf(d->avg[k + 1] + 1e-9f);
        float den = l0 - 2.0f * l1 + l2, dl = den < -1e-6f ? clampf(0.5f * (l0 - l2) / den, -0.5f, 0.5f) : 0.0f;
        float f = ((float)k + dl) * BIN_HZ;
        if (f < d->cfg.f_lo - 10.0f || f > d->cfg.f_hi + 10.0f || blacklisted(d, f, 30.0f)) continue;
        for (uint32_t i = 0; i < DIGI_CW_MAXSIG; i++) {
            if (!d->ch[i].state) continue;
            float df = dm_fabsf(d->ch[i].f - f);
            {   /* harmonics and sub-harmonics of a stronger keyed tone (clipping, mixer products) */
                uint32_t kc = bin_of(d->ch[i].f);
                float pc = MAX(d->avg[kc], MAX(d->avg[kc - 1], d->avg[kc + 1]));
                for (int m = 2; m <= 4; m++) {
                    float fm = d->ch[i].f * (float)m;
                    if ((dm_fabsf(f - fm) < 25.0f || dm_fabsf(f * (float)m - d->ch[i].f) < 25.0f) && d->avg[k] < 0.3f * pc) ok = 0;
                }
            }
            if (df < (d->ch[i].wide ? d->ch[i].bwh + 60.0f : 90.0f)) ok = 0;
            else if (df < 200.0f) {         /* keying sidebands of a strong neighbour (more than 10 dB down) */
                uint32_t kc = bin_of(d->ch[i].f);
                float pc = MAX(d->avg[kc], MAX(d->avg[kc - 1], d->avg[kc + 1]));
                if (d->avg[k] < 0.1f * pc) ok = 0;
            }
        }
        if (!ok) continue;
        bs = sc; bf = f; bk = k;
    }
    if (bf > 0.0f) {
        float fc, exc, sg = band_sigma(d, bk, 6, &fc, &exc);
        ch_start(d, slot, bf, 0, 0, 80.0f, sg > 17.0f && exc > 8.0f ? 14.0f : 30.0f);   /* broad and strong: fast keying */
        return;
    }
    if (d->cfg.flags & DIGI_CW_NO_WIDE) return;
    /* a hump: keyed power spread over tens to hundreds of Hz.  Mean of 7 bins over the floor; without its three
     * largest bins it must still stand out (a tone and its window skirts do not). */
    bs = WSPAWN_THR; bk = 0;
    for (uint32_t k = MAX(d->klo, 4u); k <= MIN(d->khi, NBIN - 5u); k++) {
        float v[7], s7 = 0.0f;
        for (int o = -3; o <= 3; o++) {
            float x = d->avg[(int)k + o]; int j = o + 3;
            s7 += x;
            while (j > 0 && v[j - 1] < x) { v[j] = v[j - 1]; j--; }
            v[j] = x;
        }
        float fl = d->flo[k] + 1e-9f, sc = s7 / (7.0f * fl);
        if (sc <= bs || (v[3] + v[4] + v[5] + v[6]) < 4.0f * 1.35f * fl) continue;
        bs = sc; bk = k;
    }
    if (!bk) return;
    float fc, exc, sg = band_sigma(d, bk, 12, &fc, &exc);
    if (fc <d->cfg.f_lo - 10.0f || fc > d->cfg.f_hi + 10.0f || blacklisted(d, fc, 80.0f)) return;
    for (uint32_t i = 0; i < DIGI_CW_MAXSIG; i++)
        if (d->ch[i].state && dm_fabsf(d->ch[i].f - fc) < 160.0f + (d->ch[i].wide ? d->ch[i].bwh : 0.0f)) return;
    ch_start(d, slot, fc, 0, 1, 1.7f * sg + 15.0f, 30.0f);
    d->wide_spawns++;
    CW_LOG("wide spawn f=%.1f sigma=%.1f score=%.2f\n", fc, sg, bs);
}

/* the other detector for this channel (tone <-> spread signal); the probe starts again */
static void ch_mode(digi_cw_t *d, digi_cw_chan_t *c, int wide, float bwh)
{
    CW_LOG("mode f=%.1f t=%u wide=%d bwh=%.0f\n", c->f, c->t, wide, bwh);
    c->wide = (uint8_t)wide;
    if (wide) { set_band(c, bwh); d->wide_spawns++; }
    ch_reprobe(d, c);
    c->q20 = 0.0f;
    ch_noise(d, c);
    c->q20 = c->N - 0.84f * c->nsd;
    c->hop = 0.0f; c->nhop = 0;
    c->S = c->N + 4.5f * c->nsd;
    c->fcr = c->fci = 0.0f; c->fcn = 0; c->fd = 0.0f;
}

static void supervise(digi_cw_t *d)
{
    for (uint32_t i = 0; i < DIGI_CW_MAXSIG; i++) {
        digi_cw_chan_t *c = &d->ch[i];
        if (!c->state) continue;
        ch_snr(d, c);
        ch_noise(d, c);
        /* the signal must still be there */
        uint32_t k = bin_of(c->f);
        float best = 0.0f, fl = d->flo[k];
        if (c->wide) {
            float s7 = 0.0f;
            for (int o = -3; o <= 3; o++) s7 += d->avg[(int)k + o > 0 && (int)k + o < (int)NBIN ? (int)k + o : (int)k];
            best = fl > 0.0f ? 1.25f * s7 / (7.0f * fl) : 0.0f;       /* 1.2 x floor counts as present */
        } else
            for (int o = -2; o <= 2; o++) {
                uint32_t q = (uint32_t)((int)k + o);
                if (q >= 1 && q < NBIN - 1 && d->flo[q] > 0.0f) best = MAX(best, d->avg[q] / d->flo[q]);
            }
        if (best < 1.5f) c->low_score_n++; else c->low_score_n = 0;
        if (!c->fixed && c->low_score_n > (c->state == 2 ? 100u : 70u)) { ch_drop(d, c, 125, 0); continue; }
        if (!c->fixed && fl > 0.0f) {
            if (c->wide) {                               /* follow the centre of the hump */
                float fc, exc, sg = band_sigma(d, k, (int)(c->bwh / BIN_HZ) + 2, &fc, &exc);
                if (sg > 0.0f) { c->f += 0.08f * clampf(fc - c->f, -40.0f, 40.0f); set_osc(c); }
            } else {                                     /* a step: the tone is found beside the channel */
                uint32_t kp = k; float pk = 0.0f;
                for (int o = -6; o <= 6; o++) {
                    uint32_t q = (uint32_t)((int)k + o);
                    if (q >= 2 && q < NBIN - 2 && d->avg[q] > pk) { pk = d->avg[q]; kp = q; }
                }
                float own = MAX(d->avg[k], MAX(d->avg[k - 1], d->avg[k + 1]));
                if (kp != k && kp != k - 1 && kp != k + 1 && pk > SPAWN_THR * fl && own < 0.3f * pk &&
                    d->avg[kp] >= d->avg[kp - 1] && d->avg[kp] >= d->avg[kp + 1]) c->off_n++;
                else c->off_n = 0;
                if (c->off_n >= 5) {
                    float l0 = dm_logf(d->avg[kp - 1] + 1e-9f), l1 = dm_logf(d->avg[kp] + 1e-9f), l2 = dm_logf(d->avg[kp + 1] + 1e-9f);
                    float den = l0 - 2.0f * l1 + l2, dl = den < -1e-6f ? clampf(0.5f * (l0 - l2) / den, -0.5f, 0.5f) : 0.0f;
                    CW_LOG("retune f=%.1f -> %.1f t=%u\n", c->f, ((float)kp + dl) * BIN_HZ, c->t);
                    c->f = ((float)kp + dl) * BIN_HZ; c->fd = 0.0f; c->fcr = c->fci = 0.0f; c->fcn = 0; c->off_n = 0;
                    set_osc(c);
                }
            }
        }
        /* tone or spread signal?  The part of the band power that passes the narrow filter, and the width in the STFT */
        if (c->state == 1 && c->started && !(d->cfg.flags & DIGI_CW_NO_WIDE) && c->t - c->t_mode > 600u && fl > 0.0f) {
            float exw = c->Pw - c->Ew, exn = c->Pn - c->En;
            float bn = c->alpha > 0.0f ? -dm_logf(1.0f - MIN(c->alpha, 0.999f)) * (FS2 / DM_2PI) : 60.0f;
            float fc, exc, sg = band_sigma(d, k, 8, &fc, &exc);
            if (!c->wide) {
                int sure = exw > 0.5f * c->Ew && exn < 0.35f * exw && c->bwh > 2.5f * bn && exc > 6.0f;
                int late = c->t - c->birth > 1250u && c->fit >= FIT_ACCEPT && sg > 17.0f && exc > 8.0f;   /* broad, and no timing found */
                if ((sure && sg > 15.0f) || late) { ch_mode(d, c, 1, 1.7f * sg + 15.0f); continue; }
            } else if (exw > 0.5f * c->Ew && exn > 0.7f * exw && sg < 14.0f) { ch_mode(d, c, 0, 80.0f); continue; }
        }
        for (uint32_t j = i + 1; j < DIGI_CW_MAXSIG; j++) {       /* two channels on one signal */
            digi_cw_chan_t *o = &d->ch[j];
            float sep = (o->wide || c->wide) ? 20.0f + 0.5f * MAX(o->wide ? o->bwh : 0.0f, c->wide ? c->bwh : 0.0f) : 20.0f;
            if (o->state && dm_fabsf(o->f - c->f) < sep) {
                int drop_o = o->state != c->state ? o->state < c->state : o->t < c->t;
                if (drop_o) { if (!o->fixed) ch_drop(d, o, 0, 0); }
                else if (!c->fixed) { ch_drop(d, c, 0, 0); break; }
            }
        }
    }
}

/* ----------------------------------------------------------------------------------------------- API */
int digi_cw_init(digi_cw_t *d, const digi_cw_cfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    if (!d || !arena) return DIGI_ERR_ARG;
    digi_cw_cfg_t c;
    memset(&c, 0, sizeof c);
    if (cfg) c = *cfg;
    if (c.f_lo == 0.0f && c.f_hi == 0.0f) { c.f_lo = 300.0f; c.f_hi = 3000.0f; }
    if (c.wpm_min == 0.0f) c.wpm_min = 5.0f;
    if (c.wpm_max == 0.0f) c.wpm_max = 60.0f;
    if (c.max_signals == 0) c.max_signals = 2;
    if (!(c.f_lo >= 0.0f && c.f_hi > c.f_lo && c.f_hi <= 3900.0f) || !(c.wpm_min >= 2.0f && c.wpm_max > c.wpm_min && c.wpm_max <= 100.0f) ||
        c.max_signals > DIGI_CW_MAXSIG || !(c.f_fixed >= 0.0f && c.f_fixed < 3900.0f))
        return DIGI_ERR_ARG;
    if (((uintptr_t)arena & 7u) || arena_bytes < DIGI_CW_ARENA_BYTES) return DIGI_ERR_ARENA;
    memset(d, 0, sizeof *d);
    d->cfg = c;
    uint8_t *p = (uint8_t *)arena;
    memset(p, 0, DIGI_CW_ARENA_BYTES);
    d->ring = (int16_t *)p; p += DIGI_CW_RING * sizeof(int16_t);
    float *f = (float *)p;
    d->ftab = f; f += DIGI_CW_NFFT;
    d->win = f; f += DIGI_CW_NFFT;
    d->work = f; f += DIGI_CW_NFFT + 2;
    d->hist = f; f += DIGI_CW_NFFT;
    d->pw = f; f += NBIN;
    d->avg = f; f += NBIN;
    d->flo = f;
    digi_fft_init(&d->fft, DIGI_CW_NFFT, d->ftab);
    for (uint32_t i = 0; i < DIGI_CW_NFFT; i++) {
        double s, co;
        dm_sincos(6.283185307179586477 * (double)i / (double)DIGI_CW_NFFT, &s, &co);
        d->win[i] = (float)(0.5 - 0.5 * co);
    }
    d->klo = (uint32_t)(c.f_lo / BIN_HZ); if (d->klo < 6) d->klo = 6;
    d->khi = (uint32_t)(c.f_hi / BIN_HZ); if (d->khi > NBIN - 7) d->khi = NBIN - 7;
    /* decimator prototype: Kaiser-windowed sinc, cut-off 260 Hz, DC gain 1 */
    {
        const float beta = 5.65f, fc = 260.0f / 8000.0f, mid = 0.5f * (float)(DIGI_CW_NTAP - 1);
        float sum = 0.0f, i0b = dm_i0f(beta);
        for (uint32_t k = 0; k < DIGI_CW_NTAP; k++) {
            float u = ((float)k - mid) / mid, x = DM_2PI * fc * ((float)k - mid);
            float w = dm_i0f(beta * dm_sqrtf(MAX(0.0f, 1.0f - u * u))) / i0b;
            d->h[k] = (dm_fabsf(x) < 1e-6f ? 1.0f : dm_sinf(x) / x) * w;
            sum += d->h[k];
        }
        d->hg = 0.0f;
        for (uint32_t k = 0; k < DIGI_CW_NTAP; k++) { d->h[k] /= sum; d->hg += d->h[k] * d->h[k]; }
    }
    d->dmin = 600.0f / c.wpm_max; d->dmax = 600.0f / c.wpm_min;
    {
        float lo = dm_logf(d->dmin * 0.85f), hi = dm_logf(d->dmax * 1.2f);
        for (uint32_t g = 0; g < DIGI_CW_NGRID; g++) d->cgrid[g] = lo + (hi - lo) * (float)g / (float)(DIGI_CW_NGRID - 1);
    }
    d->last_d = 0.0f;
    if (c.f_fixed > 0.0f) ch_start(d, &d->ch[0], c.f_fixed, 1, 0, 80.0f, 30.0f);
    return 0;
}

void digi_cw_feed(digi_cw_t *d, const int16_t *x, uint32_t n)
{
    if (!d || !x || !n) return;
    if (n > DIGI_CW_RING) { d->dropped += n - DIGI_CW_RING; x += n - DIGI_CW_RING; n = DIGI_CW_RING; }
    uint32_t space = DIGI_CW_RING - d->fill;
    if (n > space) {
        uint32_t drop = n - space;
        d->rd = (d->rd + drop) % DIGI_CW_RING; d->fill -= drop; d->dropped += drop;
    }
    uint32_t w = d->wr, first = MIN(n, DIGI_CW_RING - w);
    memcpy(d->ring + w, x, first * sizeof(int16_t));
    if (n > first) memcpy(d->ring, x + first, (n - first) * sizeof(int16_t));
    d->wr = (w + n) % DIGI_CW_RING;
    d->fill += n;
}

static void process_block(digi_cw_t *d)
{
    float x[DIGI_CW_BLOCK];
    uint32_t r = d->rd, first = MIN(DIGI_CW_BLOCK, DIGI_CW_RING - r);
    for (uint32_t i = 0; i < first; i++) x[i] = (float)d->ring[r + i];
    for (uint32_t i = first; i < DIGI_CW_BLOCK; i++) x[i] = (float)d->ring[i - first];
    d->rd = (r + DIGI_CW_BLOCK) % DIGI_CW_RING;
    d->fill -= DIGI_CW_BLOCK;
    memmove(d->hist, d->hist + DIGI_CW_BLOCK, (DIGI_CW_NFFT - DIGI_CW_BLOCK) * sizeof(float));
    memcpy(d->hist + DIGI_CW_NFFT - DIGI_CW_BLOCK, x, sizeof x);
    d->tick++;

    for (uint32_t i = 0; i < DIGI_CW_MAXSIG; i++) {
        digi_cw_chan_t *c = &d->ch[i];
        if (!c->state) continue;
        ch_block(d, c, x);
        if (c->steady == 2) { c->steady = 0; c->badmask = 0; c->onemask = 0; ch_reprobe(d, c); }
        else if (c->steady == 3) { c->steady = 0; ch_reprobe(d, c); c->ntxt = 0; set_dot(c, clampf(14.0f, d->dmin, d->dmax)); }
        else if (c->steady) {
            c->steady = 0;
            if (c->fixed) { c->cm = c->rm = 0; c->hold = 0; c->t_last = c->t; c->code = 1; c->ncode = 0; c->S = c->N * 2.0f; }
            else ch_drop(d, c, 1250, 1);
        } else if (c->started && c->nel > 0 && c->cm == 0 && c->t - c->t_last > 1500u && c->gapq > 300u) {
            /* the tone is there but nothing keys through the narrow filter: the sender got faster; start over wide */
            CW_LOG("stall t=%u t_last=%u\n", c->t, c->t_last);
            ch_reprobe(d, c);
        } else if (!c->fixed && c->state == 1 && c->t - c->birth > 4000u) ch_drop(d, c, 250, 0);
        else if (!c->fixed && c->state == 2 && !c->cm && c->t - c->t_last > 6000u) ch_drop(d, c, 0, 0);
    }
    if ((d->tick % DIGI_CW_HOP) == 0) {
        stft_frame(d);
        if (d->frames >= 24) { supervise(d); maybe_spawn(d); }
    }
}

int digi_cw_step(digi_cw_t *d, uint32_t budget)
{
    if (!d) return DIGI_IDLE;
    if (budget == 0) budget = 1;
    while (budget-- && d->fill >= DIGI_CW_BLOCK) process_block(d);
    return d->fill >= DIGI_CW_BLOCK ? DIGI_BUSY : DIGI_IDLE;
}

void digi_cw_flush(digi_cw_t *d)
{
    if (!d) return;
    for (uint32_t i = 0; i < DIGI_CW_MAXSIG; i++) {
        digi_cw_chan_t *c = &d->ch[i];
        if (c->state == 2) { emit_char(d, c); ch_flush(d, c); }
    }
}
