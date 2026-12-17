/* cw_common.h - shared by test_cw.c and sweep_cw.c: random text, keyed-signal synthesis (jitter, dash ratio, speed
 * change, drift, QSB; stage 2: Doppler spread, chirp, frequency step, hand-keying gaps, bug key), scenes without CW
 * for the false-character tests, decoder driver, character error scoring.  Host only. */
#ifndef CW_COMMON_H
#define CW_COMMON_H
#include "th.h"
#include "digi_cw.h"

/* ------------------------------------------------------------------------------------------ random text */
static const char *CW_LET = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char *CW_DIG = "0123456789";

/* about nchars non-space characters in groups: words, numbers, callsigns, report; returns length incl. spaces */
static int cw_rand_text(th_rng_t *r, int nchars, char *out, int cap)
{
    int n = 0, nc = 0;
    while (nc < nchars && n < cap - 16) {
        int kind = (int)(th_uniform(r) * 4.0);
        char g[16]; int gl = 0;
        if (kind == 0) {                                  /* word */
            int l = 2 + (int)(th_uniform(r) * 5.0);
            for (int i = 0; i < l; i++) g[gl++] = CW_LET[(int)(th_uniform(r) * 26.0)];
        } else if (kind == 1) {                           /* number */
            int l = 1 + (int)(th_uniform(r) * 4.0);
            for (int i = 0; i < l; i++) g[gl++] = CW_DIG[(int)(th_uniform(r) * 10.0)];
        } else if (kind == 2) {                           /* call */
            int p = (int)(th_uniform(r) * 3.0);
            for (int i = 0; i < (p == 2 ? 1 : p + 1) && i < 2; i++) g[gl++] = CW_LET[(int)(th_uniform(r) * 26.0)];
            g[gl++] = CW_DIG[(int)(th_uniform(r) * 10.0)];
            int s = 1 + (int)(th_uniform(r) * 3.0);
            for (int i = 0; i < s; i++) g[gl++] = CW_LET[(int)(th_uniform(r) * 26.0)];
        } else {                                          /* mixed */
            int l = 3 + (int)(th_uniform(r) * 3.0);
            for (int i = 0; i < l; i++) g[gl++] = (th_uniform(r) < 0.5) ? CW_LET[(int)(th_uniform(r) * 26.0)] : CW_DIG[(int)(th_uniform(r) * 10.0)];
        }
        if (n) out[n++] = ' ';
        for (int i = 0; i < gl; i++) out[n++] = g[i];
        nc += gl;
    }
    out[n] = 0;
    return n;
}

/* ------------------------------------------------------------------------------------- keyed signal synth */
typedef struct {
    double wpm, wpm2, t_change;      /* speed; wpm2 > 0: switch to it at t_change s after the start of the signal */
    double jitter;                   /* element length error, uniform +-jitter (fraction) */
    double ratio;                    /* dash : dot (0 = 3) */
    double f0, drift;                /* Hz, Hz per s */
    double snr_db;
    double qsb_db, qsb_hz;           /* fading depth and rate (0 = none) */
    double rise_ms;                  /* 0 = 5 */
    double farns;                    /* Farnsworth overall wpm (0 = off) */
    double t0;                       /* start in the scene, s */
    int    chirp_clicks;             /* add key-click-like broadband noise bursts (count per minute) */
    /* stage 2 (all 0 = off) */
    double spread_hz;                /* Doppler spread: the keyed carrier is multiplied by complex Gaussian noise with a
                                        Gaussian power spectrum of this full width at half maximum and unit mean power
                                        (rain scatter, aurora).  snr_db is then the total keyed power in 2500 Hz. */
    double chirp_hz, chirp_ms;       /* oscillator chirp: +chirp_hz at key-down, decaying with chirp_ms (0 = 30) */
    double fstep_hz, fstep_t;        /* frequency step of fstep_hz at fstep_t s after the start of the signal */
    double cgap, wgap;               /* scale of the inter-character / inter-word gaps (0 = 1): 0.6 run together, 1.8 wide */
    int    bug;                      /* bug key: dots exact (machine made), dashes ratio * (1 +- jitter), gaps jittered */
    double drift_t;                  /* > 0: the drift reverses every drift_t seconds (triangle), else it is linear */
} cw_sig_t;

static double cw_rc(double u) { u += 0.5; if (u <= 0) return 0; if (u >= 1) return 1; return 0.5 - 0.5 * cos(M_PI * u); }

/* ns samples of a complex Gaussian process with a Gaussian power spectrum, FWHM w_hz, E|g|^2 = 1 (caller frees).
 * The process is slow against fs: it is evaluated exactly every D samples and interpolated linearly. */
static void cw_doppler(th_rng_t *r, double fs, double w_hz, int64_t ns, float **gi_out, float **gq_out)
{
    double sf = w_hz / 2.3548, st = fs / (2.0 * M_PI * 1.41421356 * sf);     /* sd of the impulse response, samples */
    int L = (int)(3.5 * st) + 1, nt = 2 * L + 1, D = (int)(st / 6.0);
    if (D < 1) D = 1;
    double *h = malloc(sizeof(double) * (size_t)nt), e2 = 0;
    for (int k = 0; k < nt; k++) { double u = (k - L) / st; h[k] = exp(-0.5 * u * u); e2 += h[k] * h[k]; }
    for (int k = 0; k < nt; k++) h[k] /= sqrt(2.0 * e2);                     /* each component: variance 1/2 */
    int64_t nw = ns + D + nt;
    float *wi = malloc(sizeof(float) * (size_t)nw), *wq = malloc(sizeof(float) * (size_t)nw);
    for (int64_t k = 0; k < nw; k++) { wi[k] = (float)th_gauss(r); wq[k] = (float)th_gauss(r); }
    float *gi = malloc(sizeof(float) * (size_t)(ns + 1)), *gq = malloc(sizeof(float) * (size_t)(ns + 1));
    double pa = 0, pb = 0;
    for (int j = 0; j < nt; j++) { pa += h[j] * wi[j]; pb += h[j] * wq[j]; }
    for (int64_t k = 0; k < ns; k += D) {
        double ca = 0, cb = 0;
        for (int j = 0; j < nt; j++) { ca += h[j] * wi[k + D + j]; cb += h[j] * wq[k + D + j]; }
        for (int j = 0; j < D && k + j < ns; j++) {
            double u = (double)j / D;
            gi[k + j] = (float)(pa + (ca - pa) * u); gq[k + j] = (float)(pb + (cb - pb) * u);
        }
        pa = ca; pb = cb;
    }
    free(h); free(wi); free(wq);
    *gi_out = gi; *gq_out = gq;
}

/* add the keyed text to the scene (the scene's noise is added by the caller afterwards); returns end time (s) */
static double cw_synth(th_scene_t *s, th_rng_t *r, const char *text, const cw_sig_t *g)
{
    digi_cw_tx_t tx; digi_cw_txcfg_t c = { 20.0f, (float)g->farns, 5.0f, 700.0f, 8000.0f };
    if (g->farns > 0) { c.wpm = (float)g->wpm; c.farns_wpm = (float)g->farns; }
    if (digi_cw_tx_start(&tx, &c, text)) return 0;
    double ratio = g->ratio > 0 ? g->ratio : 3.0, rise = (g->rise_ms > 0 ? g->rise_ms : 5.0) * 1e-3;
    double nom_dot = 1.2 / c.wpm;
    enum { MAXM = 4000 };
    static __thread double mk0[MAXM], mk1[MAXM];
    int nm = 0, key; float sec; double t = 0;
    while (digi_cw_tx_next(&tx, &key, &sec)) {
        double units = sec / nom_dot, dot = 1.2 / ((g->wpm2 > 0 && t >= g->t_change) ? g->wpm2 : g->wpm);
        double len;
        if (key) {
            int dash = units > 2.0;
            if (g->bug && !dash) len = dot;
            else len = dot * (dash ? ratio : 1.0) * (1.0 + g->jitter * (2.0 * th_uniform(r) - 1.0));
            if (nm < MAXM) { mk0[nm] = t; mk1[nm] = t + len; nm++; }
        } else {
            len = units * dot * (1.0 + g->jitter * (2.0 * th_uniform(r) - 1.0));
            if (g->farns > 0) len = sec * dot / nom_dot;
            else if (units > 5.0) { if (g->wgap > 0) len *= g->wgap; }
            else if (units > 2.0) { if (g->cgap > 0) len *= g->cgap; }
        }
        t += len;
    }
    double amp = th_amp(s, g->snr_db);
    int64_t i0 = (int64_t)((g->t0 - rise) * s->fs), i1 = (int64_t)((g->t0 + t + rise) * s->fs) + 2;
    if (i0 < 0) i0 = 0;
    if (i1 > (int64_t)s->n) i1 = s->n;
    float *gi = 0, *gq = 0;
    if (g->spread_hz > 0 && i1 > i0) cw_doppler(r, s->fs, g->spread_hz, i1 - i0, &gi, &gq);
    int mi = 0;
    double xph = 0, chirp_tau = (g->chirp_ms > 0 ? g->chirp_ms : 30.0) * 1e-3;
    int extra = g->chirp_hz != 0 || g->fstep_hz != 0 || g->drift_t > 0;
    for (int64_t i = i0; i < i1; i++) {
        double tt = (double)i / s->fs - g->t0, e = 0;
        while (mi < nm && mk1[mi] + rise < tt) mi++;
        for (int m = mi; m < nm && m < mi + 2; m++) {
            double v = cw_rc((tt - mk0[m]) / rise) * cw_rc((mk1[m] - tt) / rise);
            if (v > e) e = v;
        }
        double dr = g->drift;
        if (extra) {                    /* phase of the chirp after each key-down, the frequency step, the triangular drift */
            double fx = 0;
            if (g->chirp_hz != 0 && mi < nm) {
                double dt = tt - (mk0[mi] - rise);
                if (dt >= 0) fx += g->chirp_hz * exp(-dt / chirp_tau);
            }
            if (g->fstep_hz != 0 && tt >= g->fstep_t) fx += g->fstep_hz;
            if (g->drift_t > 0) {
                double u = fmod(tt < 0 ? 0 : tt, 2.0 * g->drift_t);
                fx += g->drift * (u < g->drift_t ? u : 2.0 * g->drift_t - u);
                dr = 0;
            }
            xph += 2.0 * M_PI * fx / s->fs;
        }
        if (e == 0) continue;
        double gain = 1.0;
        if (g->qsb_db > 0 && g->qsb_hz > 0)
            gain = pow(10.0, -g->qsb_db / 20.0 * (0.5 - 0.5 * cos(2.0 * M_PI * g->qsb_hz * (double)i / s->fs)));
        double ph = 2.0 * M_PI * (g->f0 * tt + 0.5 * dr * tt * tt) + xph;
        if (gi) s->x[i] += (float)(amp * e * gain * (gi[i - i0] * sin(ph) + gq[i - i0] * cos(ph)));
        else s->x[i] += (float)(amp * e * gain * sin(ph));
    }
    free(gi); free(gq);
    if (g->chirp_clicks > 0) {      /* short broadband bursts at random times */
        int nclk = (int)(g->chirp_clicks * s->n / s->fs / 60.0);
        for (int k = 0; k < nclk; k++) {
            int64_t p = (int64_t)(th_uniform(r) * (s->n - 100));
            for (int j = 0; j < 40; j++) s->x[p + j] += (float)(amp * 6.0 * th_gauss(r) * exp(-j / 8.0));
        }
    }
    return g->t0 + t;
}

/* ------------------------------------------------------------------------- scenes without CW (false characters) */
/* kind: 0 nothing (white noise only), 1 static crashes (about 60 per minute, tens of times the noise level),
 * 2 steady carriers (+10 and 0 dB fixed, +6 dB sweeping +-2 Hz/s), 3 SSB-voice-like noise bursts (phrases of syllables
 * of formant-filtered noise, burst rms as a +15 dB tone, pauses), 4 unkeyed Doppler-spread carriers (100 Hz wide at
 * 900 Hz, 250 Hz wide at 2100 Hz, +6 dB each), 5 coloured noise with a slow level wobble (+-3 dB at 0.3 Hz; applied
 * by cw_scene_post after the noise).  The caller adds the white noise afterwards (th_scene_noise). */
#define CW_NJUNK 6
static const char *cw_junk_name(int kind)
{
    static const char *n[CW_NJUNK] = { "white noise", "static crashes", "steady carriers", "voice-like bursts", "unkeyed spread carriers", "coloured noise + level wobble" };
    return kind >= 0 && kind < CW_NJUNK ? n[kind] : "?";
}

static void cw_scene_junk(th_scene_t *s, th_rng_t *r, int kind)
{
    double fs = s->fs;
    if (kind == 1) {
        int nq = (int)(s->n / fs);
        for (int q = 0; q < nq; q++) {
            uint32_t p0 = (uint32_t)(th_uniform(r) * (s->n - 400)); double a = 20.0 * s->sigma * (0.3 + th_uniform(r));
            for (int j = 0; j < 200; j++) s->x[p0 + j] += (float)(a * th_gauss(r) * exp(-j / (4.0 + 20.0 * (q % 3))));
        }
    } else if (kind == 2) {
        th_scene_add_tone(s, 1000, th_amp(s, 10), 2.0, s->n / fs);
        th_scene_add_tone(s, 2200, th_amp(s, 0), 0.0, s->n / fs);
        double a = th_amp(s, 6), ph = 0;
        for (uint32_t i = 0; i < s->n; i++) {
            double u = fmod(i / fs, 120.0), f = 1500.0 + 2.0 * (u < 60 ? u : 120.0 - u);
            ph += 2.0 * M_PI * f / fs;
            s->x[i] += (float)(a * sin(ph));
        }
    } else if (kind == 3) {
        double a = th_amp(s, 15) * 0.7071;
        uint32_t i = (uint32_t)(0.5 * fs);
        while (i + (uint32_t)fs < s->n) {
            int nsyl = 2 + (int)(th_uniform(r) * 8.0);
            for (int q = 0; q < nsyl && i + (uint32_t)fs < s->n; q++) {
                uint32_t len = (uint32_t)((0.08 + 0.27 * th_uniform(r)) * fs);
                double f1 = 300 + 600 * th_uniform(r), f2 = 900 + 1500 * th_uniform(r), lev = 0.4 + 0.6 * th_uniform(r);
                double y1a = 0, y1b = 0, y2a = 0, y2b = 0, rr = 0.97;      /* two resonators, about 80 Hz wide */
                double c1 = 2 * rr * cos(2 * M_PI * f1 / fs), c2 = 2 * rr * cos(2 * M_PI * f2 / fs);
                float *tmp = malloc(sizeof(float) * len); double e2 = 0;
                for (uint32_t j = 0; j < len; j++) {
                    double w = th_gauss(r), env = sin(M_PI * (j + 0.5) / len);
                    double y1 = w + c1 * y1a - rr * rr * y1b; y1b = y1a; y1a = y1;
                    double y2 = w + c2 * y2a - rr * rr * y2b; y2b = y2a; y2a = y2;
                    tmp[j] = (float)(env * (y1 + 0.6 * y2)); e2 += (double)tmp[j] * tmp[j];
                }
                double sc = a * lev / sqrt(e2 / len + 1e-30);         /* syllable rms = lev * rms of a +15 dB tone */
                for (uint32_t j = 0; j < len; j++) s->x[i + j] += (float)(sc * tmp[j]);
                free(tmp);
                i += len + (uint32_t)((0.03 + 0.22 * th_uniform(r)) * fs);
            }
            i += (uint32_t)((0.3 + 1.2 * th_uniform(r)) * fs);
        }
    } else if (kind == 4) {
        for (int q = 0; q < 2; q++) {
            float *gi, *gq; double f0 = q ? 2100.0 : 900.0, amp = th_amp(s, 6);
            cw_doppler(r, fs, q ? 250.0 : 100.0, s->n, &gi, &gq);
            for (uint32_t i = 0; i < s->n; i++) { double ph = 2 * M_PI * f0 * i / fs; s->x[i] += (float)(amp * (gi[i] * sin(ph) + gq[i] * cos(ph))); }
            free(gi); free(gq);
        }
    }
}
static void cw_scene_post(th_scene_t *s, int kind)
{
    if (kind != 5) return;
    float p = 0;
    for (uint32_t i = 0; i < s->n; i++) {
        p += 0.3f * (s->x[i] - p);
        s->x[i] = (s->x[i] * 0.3f + p) * (float)pow(10.0, 0.15 * sin(2 * M_PI * 0.3 * i / s->fs));
    }
}

/* ------------------------------------------------------------------------------------------- decoder driver */
#define CW_MAXS 6
typedef struct {
    char   text[CW_MAXS][4096]; float freq[CW_MAXS]; int nchar[CW_MAXS]; float snr_sum[CW_MAXS]; int nsnr[CW_MAXS];
    float  wpm[CW_MAXS]; int ns; int nres;
    char   all[8192];
} cw_log_t;

static void cw_on_result(void *u, const digi_result_t *r)
{
    cw_log_t *L = u;
    int k;
    for (k = 0; k < L->ns; k++) if (fabsf(L->freq[k] - r->freq_hz) < 40.0f) break;
    if (k == L->ns) { if (L->ns == CW_MAXS) return; L->ns++; L->freq[k] = r->freq_hz; L->text[k][0] = 0; }
    size_t l = strlen(L->text[k]);
    if (l + strlen(r->text) < sizeof L->text[k]) strcat(L->text[k], r->text);
    size_t la = strlen(L->all);
    if (la + strlen(r->text) < sizeof L->all) strcat(L->all, r->text);
    L->nchar[k] += (int)strlen(r->text);
    L->freq[k] = r->freq_hz; L->snr_sum[k] += r->snr_db; L->nsnr[k]++; L->wpm[k] = (float)r->aux;
    L->nres++;
}

/* run x through a fresh decoder; feed in blocks of `blk` samples (0 = varying 37..1000) */
static void cw_decode(const int16_t *x, uint32_t n, digi_cw_cfg_t cfg, cw_log_t *L, uint32_t blk, double *cpu_s)
{
    memset(L, 0, sizeof *L);
    digi_cw_t *d = calloc(1, sizeof *d);
    void *arena = aligned_alloc(64, (DIGI_CW_ARENA_BYTES + 63u) & ~63u);
    cfg.on_result = cw_on_result; cfg.user = L;
    if (digi_cw_init(d, &cfg, arena, DIGI_CW_ARENA_BYTES)) { fprintf(stderr, "cw init failed\n"); exit(2); }
    double t0 = th_now();
    uint32_t i = 0, k = 0;
    while (i < n) {
        uint32_t b = blk ? blk : 37u + (k * 7919u) % 964u;
        if (b > n - i) b = n - i;
        digi_cw_feed(d, x + i, b);
        i += b; k++;
        for (int g = 0; g < 100000 && digi_cw_step(d, 1) == DIGI_BUSY; g++) ;
    }
    digi_cw_flush(d);
    if (cpu_s) *cpu_s = th_now() - t0;
    free(d); free(arena);
}

/* recording at any rate -> 8 kS/s (boxcar over the ratio, nearest sample; recordings are 8 .. 48 kS/s); caller frees */
static int16_t *cw_to_8k(const int16_t *x, uint32_t n, uint32_t rate, uint32_t *m_out)
{
    uint32_t m = (uint32_t)((double)n * 8000.0 / rate);
    int16_t *y = malloc(sizeof(int16_t) * (m + 8));
    double ratio = (double)rate / 8000.0; int w = (int)ratio; if (w < 1) w = 1;
    for (uint32_t i = 0; i < m; i++) {
        double p = i * ratio; int i0 = (int)p; double acc = 0; int cnt = 0;
        for (int k = -w / 2; k < w - w / 2; k++) { int q = i0 + k; if (q >= 0 && q < (int)n) { acc += x[q]; cnt++; } }
        y[i] = (int16_t)(cnt ? acc / cnt : 0);
    }
    *m_out = m;
    return y;
}

/* ----------------------------------------------------------------------------------------------- scoring */
static int cw_strip(const char *s, char *o) { int n = 0; for (; *s; s++) if (*s != ' ') o[n++] = *s; o[n] = 0; return n; }

/* edit distance of decoded string d against ref = preamble + payload, free edits inside the first `pre` ref
 * characters; returns the number of payload errors.  Spaces are ignored. */
static int cw_score(const char *dec_in, const char *pre_in, const char *pay_in)
{
    static __thread char dec[8192], ref[8192];
    int nd = cw_strip(dec_in, dec), np = cw_strip(pre_in, ref);
    int nr = np + cw_strip(pay_in, ref + np);
    int *D = malloc(sizeof(int) * (size_t)(nr + 1) * (size_t)(nd + 1));
#define DD(i, j) D[(i) * (nd + 1) + (j)]
    DD(0, 0) = 0;
    for (int i = 1; i <= nr; i++) DD(i, 0) = DD(i - 1, 0) + (i - 1 < np ? 0 : 1);
    for (int j = 1; j <= nd; j++) DD(0, j) = 0;                       /* decoded junk before the ref start is free */
    for (int i = 1; i <= nr; i++)
        for (int j = 1; j <= nd; j++) {
            int fr = (i - 1 < np) ? 0 : 1;
            int sub = DD(i - 1, j - 1) + (ref[i - 1] == dec[j - 1] ? 0 : fr);
            int del = DD(i - 1, j) + fr;
            int ins = DD(i, j - 1) + (i <= np ? 0 : 1);
            DD(i, j) = sub < del ? (sub < ins ? sub : ins) : (del < ins ? del : ins);
        }
    int e = DD(nr, nd);
    free(D);
    return e;
}
#endif
