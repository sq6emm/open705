/* open705 product firmware - the neural CW reader (cwnn.h): front end, station scan, reading, words.
 *
 * Ported from the owner's EMMdecoder (emm/nnread.py, nn/features.py; his own code, reused freely), for one zone at 8 kS/s:
 *  - spectrum: 40 ms symmetric Hann window (np.hanning), 25 Hz bins, a frame every 20 ms, log10 of the power (the same
 *    analysis in time and frequency as EMM's 480-point frames at 12 kS/s; the constant level offset is removed by Norm);
 *    computed as five 64-point FFTs of the polyphase parts (320 = 5 x 64);
 *  - scan (_scan_py): every 2.5 s over the last 8 s, tones 200-3500 Hz whose 90th - 30th percentile power is >= 8 dB,
 *    keyed 8-85 % of the time with >= 6 key-downs, narrower than 100-150 Hz (contrast with the bins beside them);
 *  - reading (_read_stream): per station a strip of 32 bins around it, Norm (floor / peak trackers), the network frame
 *    by frame from 8.5 s before the detection (the ring keeps 30 s), greedy CTC, words; the same place on the scale is
 *    read once (SAME_HZ, read_upto);
 *  - the gate of network-only stations (_emit): words held until a call or a 6-character locator comes twice (one or two
 *    letters may differ), or a call + a report or locator + DE / UR within 30 s; then everything held goes out.
 * Not ported: EMM's classic ear (emm/morse.py, follow.py, words.py), fusion, consensus, beacon, whitening of wide strips. */
#include <string.h>
#include "cwnn_priv.h"

#define FRAME_S      0.02f
#define SCAN_N       400u              /* 8 s */
#define SCAN_MIN     200u              /* the first scan after 4 s (on a shorter window) */
#define NB0          4u                /* the narrow scan from 100 Hz (EMM's ear listens from 50 Hz, its network scan from 200 Hz) */
#define SCAN_EVERY   125u              /* 2.5 s */
#define SCAN_B0      8u                /* 200 Hz */
#define SCAN_B1      140u              /* 3500 Hz (exclusive) */
#define SCAN_DB      0.8f
#define SCAN_ON_LO   0.08f
#define SCAN_ON_HI   0.85f
#define SCAN_EDGES   6u
#define SCAN_SEP     75.0f
#define SCAN_LOST    500u              /* 10 s */
#define SCAN_NARROW  0.4f
#define SCAN_APPLY   25u               /* the sliced scan's result is taken 0.5 s after its window */
#define SAME_HZ      50.0f
#define CTX          4u
#define WARM         250u
#define BACK         25u               /* frames read before the first mark */
#define GATE_FR      1500u             /* 30 s */
#define HELD_MAX     48u
#define SEEN_MAX     24u
#define WORD_MAX     24u
#define UPTO_N       16u
#define AUDIO_RING   8192u
#define LONG_N       1500u             /* 30 s */
#define LONG_NB      (SCAN_B1 - SCAN_B0)
#define LONG_NC      32u               /* candidates kept */
#define LONG_EVERY   750u              /* 15 s (EMM: 10 s; 15 s keeps the CPU of one station under 25 %) */
#define LONG_APPLY   100u              /* the sliced job's result is taken 2 s after its window (the same frame on host and target) */
#define LONG_Z       6.0f
#define LONG_ON_LO   0.1f
#define LONG_ON_HI   0.8f
#define LONG_EDGE    0.25f
#define LONG_JOIN    250.0f
#define LONG_LOST    1000u             /* 20 s */
#define LONG_MAX_HZ  600.0f
#define LONG_BACK    750u              /* 15 s */
#define LONG_SAME    0.3f
static const uint8_t long_w[5] = { 3, 5, 8, 12, 16 };
#define LONG_DECIM   1u                /* frames averaged per long-scan row (cfg long_decim) */
#define LONG_WMASK   0x1Fu             /* the widths used (cfg long_wmask: bit i = long_w[i]) */

/* (the firmware has no str* functions: small local ones) */
static uint32_t s_len(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }
static int s_cmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (int)(uint8_t)*a - (int)(uint8_t)*b; }
static void s_cpy(char *d, const char *s) { while ((*d++ = *s++) != 0) ; }
static const char *s_chr(const char *s, char c) { for (; *s; s++) if (*s == c) return s; return 0; }

typedef struct { char w[WORD_MAX + 1]; uint32_t t; } cwnn_seen_t;
typedef struct { char w[WORD_MAX + 1]; uint32_t t0, t1; float wpm; } cwnn_word_t;

typedef struct {
    uint8_t  used, confirmed, wide, prev;      /* prev: the last argmax (CTC) */
    uint32_t nscan;                            /* narrow scans that found it */
    uint8_t  closing;                          /* lost: read up to now (in the normal slices), then finished */
    uint32_t nlong;                            /* long scans that found it */
    uint8_t  ok_scan;                          /* found often enough (scans): out once the held text is plausible (cfg min_chars) */
    uint32_t id;
    float    lo, hi;                           /* Hz */
    uint32_t first_mark, last_seen;            /* frames */
    uint32_t pos;                              /* next frame through the network (its frame number, not the lagged one) */
    uint32_t start;                            /* first frame whose characters count */
    uint32_t done;                             /* characters emitted up to this frame */
    double   nfloor, npeak; uint8_t ninit;     /* Norm */
    cwnn_ns_t ns;
    char     cur[WORD_MAX + 1]; uint32_t ncur, cur_t0, cur_t1, cur_tl; float cur_units;   /* the word being read */
    cwnn_word_t held[HELD_MAX]; uint32_t nheld;
    cwnn_seen_t seen[SEEN_MAX]; uint32_t nseen;
    float    wpm, snr_db;
} cwnn_st_t;

struct cwnn {
    cwnn_cfg_t cfg;
    cwnn_net_t net;
    uint32_t nmax;
    /* audio */
    int16_t  au[AUDIO_RING]; uint32_t au_w;    /* samples written (total) */
    uint32_t frames;                           /* spectrum frames made (frame f = samples f*160 .. f*160+319) */
    float    win[CWNN_WIN];
    float    tw_c[320], tw_s[320];             /* e^{-2 pi i j / 320} */
    float    f64_c[32], f64_s[32];
    int16_t  *ring;                            /* CWNN_RING x CWNN_NBIN, log10 power x 1000 */
    /* stations */
    cwnn_st_t st[CWNN_MAXST];
    uint32_t next_id, rr;                      /* rr: the station the round robin starts with */
    struct { float lo, hi; uint32_t f; } upto[UPTO_N]; uint32_t nupto;
    uint32_t last_scan;
    /* statistics */
    uint32_t net_frames, stations, results, dropped;
    float    last_wpm, last_snr, last_hz;
    float    scratch[CWNN_SCRATCH_FLOATS];
    float    logits[CWNN_MAXV];
    float    col[SCAN_N], col2[SCAN_N];        /* scan work */
    float    strip[CWNN_K];
    float    p10_hi[1024], p10_lo[64];       /* p10i: 10^(((k << 6) - 32768) / 1000), 10^(j / 1000) */
    /* the long scan (EMM _long_py / _long_pick), sliced: started every LONG_EVERY frames, applied LONG_APPLY frames later */
    int16_t  *le;                              /* LONG_N x LONG_NB band powers of one width (log10 x 1000) */
    int16_t  *lenv;                            /* LONG_NC x LONG_N standardised envelopes of the candidates (x 1000) */
    uint32_t lj_state, lj_f0, lj_w, lj_stage, lj_k, last_long, lj_T, lj_D, lj_n, lj_wmask;
    float    lj_rowmed[LONG_N], lj_x[LONG_N], lj_y[LONG_N];
    float    lj_floor[LONG_NB], lj_c[LONG_NB], lj_frac[LONG_NB];
    uint8_t  lj_inside[LONG_NB];
    float    lc_z[LONG_NC]; uint8_t lc_w[LONG_NC], lc_i[LONG_NC]; uint32_t nlc;
    /* the narrow scan (EMM _scan_py), sliced: 1 percentiles, 2 candidates, 3 done (waits for its frame) */
    uint32_t sc_state, sc_f0, sc_b, sc_nf, sc_n;
    float    sc_p30[SCAN_B1], sc_p90[SCAN_B1], sc_c[SCAN_B1], sc_found[16], sc_snr[16], sc_memo[SCAN_B1 + 8u];
    uint8_t  sc_have[SCAN_B1 + 8u], sc_taken[SCAN_B1];
};

/* ---- init-time trigonometry (double, small-angle series + rotation) */
static void rot_table(double step, uint32_t n, float *c, float *s)
{
    double x2 = step * step, cd = 1.0, sd = step, t = 1.0, u = step, cc = 1.0, ss = 0.0;
    uint32_t i, k;
    for (k = 1; k < 12; k++) { t *= -x2 / (double)((2 * k - 1) * (2 * k)); u *= -x2 / (double)((2 * k) * (2 * k + 1)); cd += t; sd += u; }
    for (i = 0; i < n; i++) {
        double nc;
        if (c) c[i] = (float)cc;
        if (s) s[i] = (float)ss;
        nc = cc * cd - ss * sd; ss = ss * cd + cc * sd; cc = nc;
        if ((i & 63u) == 63u) { double m = 1.0 / __builtin_sqrt(cc * cc + ss * ss); cc *= m; ss *= m; }   /* (renormalise) */
    }
}

static uint32_t mem_bytes(uint32_t nst)
{
    uint32_t wf = cwnn_net_bytes(cwnn_weights, cwnn_weights_len);
    if (!wf) return 0;
    {
        /* ring floats of one stream: as cwnn_ns_floats, from the header (no load needed) */
        uint32_t c1 = cwnn_weights[8] | cwnn_weights[9] << 8, c2 = cwnn_weights[12] | cwnn_weights[13] << 8, k = CWNN_K;
        uint32_t ns = 3u * (1u * (k + 2u) + c1 * (k + 2u) + c1 * (k / 2u + 2u) + c2 * (k / 4u + 2u));
        return ((uint32_t)sizeof(struct cwnn) + 7u) / 8u * 8u + wf + nst * ns * 4u + CWNN_RING * CWNN_NBIN * 2u +
               LONG_N * LONG_NB * 2u + LONG_NC * LONG_N * 2u + 64u;
    }
}
uint32_t cwnn_bytes(void) { return mem_bytes(CWNN_MAXST); }
cwnn_t *cwnn_of(void *mem) { return (cwnn_t *)(((uintptr_t)mem + 7u) & ~(uintptr_t)7u); }

int cwnn_net_check(void) { return cwnn_net_bytes(cwnn_weights, cwnn_weights_len) ? 0 : DIGI_ERR_ARG; }

int cwnn_init(void *mem, uint32_t bytes, const cwnn_cfg_t *cfg)
{
    cwnn_t *d = cwnn_of(mem);
    uint32_t need = cwnn_bytes(), wf, i;
    uint8_t *p;
    if (!need || bytes < need) return DIGI_ERR_ARENA;
    memset(d, 0, sizeof *d);
    d->cfg = *cfg;
    if (!d->cfg.wide_ok) d->cfg.wide_ok = 1;                 /* (defaults: tuned on the dev split of EMMdecoder's comparison set, tools/cwnn/README.md) */
    if (!d->cfg.min_chars) d->cfg.min_chars = 6;
    if (!d->cfg.narrow_ok) d->cfg.narrow_ok = CWNN_SEEN_OK;
    d->nmax = cfg->max_stations ? cfg->max_stations : 2u;
    if (d->nmax > CWNN_MAXST) d->nmax = CWNN_MAXST;
    p = (uint8_t *)d + ((sizeof *d + 7u) & ~7u);
    wf = cwnn_net_bytes(cwnn_weights, cwnn_weights_len);
    if (cwnn_net_load(&d->net, cwnn_weights, cwnn_weights_len, (float *)p, wf / 4u)) return DIGI_ERR_ARG;
    p += wf;
    for (i = 0; i < CWNN_MAXST; i++) { cwnn_ns_init(&d->net, &d->st[i].ns, (float *)p); p += cwnn_ns_floats(&d->net) * 4u; }
    d->ring = (int16_t *)p; p += CWNN_RING * CWNN_NBIN * 2u;
    d->le = (int16_t *)p; p += LONG_N * LONG_NB * 2u;
    d->lenv = (int16_t *)p;
    /* np.hanning(320): 0.5 - 0.5 cos(2 pi n / 319) */
    rot_table(2.0 * 3.14159265358979323846 / 319.0, CWNN_WIN, d->col2, 0);       /* (col2: 400 floats of scratch) */
    for (i = 0; i < CWNN_WIN; i++) d->win[i] = 0.5f - 0.5f * d->col2[i];
    rot_table(-2.0 * 3.14159265358979323846 / 320.0, 320, d->tw_c, d->tw_s);
    rot_table(-2.0 * 3.14159265358979323846 / 64.0, 32, d->f64_c, d->f64_s);
    for (i = 0; i < 1024u; i++) d->p10_hi[i] = cwnn_expf((float)((int32_t)(i << 6) - 32768) * 0.001f * 2.302585093f);
    for (i = 0; i < 64u; i++) d->p10_lo[i] = cwnn_expf((float)i * 0.001f * 2.302585093f);
    d->next_id = 1;
    return 0;
}

void cwnn_feed(cwnn_t *d, const int16_t *x, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) d->au[(d->au_w + i) % AUDIO_RING] = x[i];
    d->au_w += n;
}

/* ---- spectrum of frame f -> ring */
static void fft64(cwnn_t *d, float *re, float *im)
{
    uint32_t i, j, len, k;
    for (i = 1, j = 0; i < 64u; i++) {                      /* bit reversal */
        uint32_t b = 32u;
        for (; j & b; b >>= 1) j ^= b;
        j |= b;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (len = 2; len <= 64u; len <<= 1) {
        uint32_t h = len / 2u, st = 64u / len;
        for (i = 0; i < 64u; i += len)
            for (k = 0; k < h; k++) {
                float wr = d->f64_c[k * st], wi = d->f64_s[k * st];
                float xr = re[i + k + h] * wr - im[i + k + h] * wi, xi = re[i + k + h] * wi + im[i + k + h] * wr;
                re[i + k + h] = re[i + k] - xr; im[i + k + h] = im[i + k] - xi;
                re[i + k] += xr; im[i + k] += xi;
            }
    }
}

static void make_frame(cwnn_t *d)
{
    float yr[5][64], yi[5][64];
    uint32_t base = d->frames * CWNN_HOP, r, m, k;
    int16_t *row = d->ring + (d->frames % CWNN_RING) * CWNN_NBIN;
    for (r = 0; r < 5u; r++) {
        for (m = 0; m < 64u; m++) {
            uint32_t n = 5u * m + r;
            yr[r][m] = (float)d->au[(base + n) % AUDIO_RING] * d->win[n];
            yi[r][m] = 0.0f;
        }
        fft64(d, yr[r], yi[r]);
    }
    for (k = 0; k < CWNN_NBIN; k++) {
        float xr = 0.0f, xi = 0.0f, p, l;
        for (r = 0; r < 5u; r++) {
            uint32_t j = (r * k) % 320u, q = k & 63u;
            float c = d->tw_c[j], s = d->tw_s[j];
            xr += yr[r][q] * c - yi[r][q] * s;
            xi += yr[r][q] * s + yi[r][q] * c;
        }
        p = xr * xr + xi * xi;
        l = cwnn_log10f(p + 1e-12f) * 1000.0f;
        row[k] = (int16_t)(l >= 0.0f ? l + 0.5f : l - 0.5f);
    }
    d->frames++;
}

static inline float spec_at(const cwnn_t *d, uint32_t f, uint32_t b) { return (float)d->ring[(f % CWNN_RING) * CWNN_NBIN + b] * 0.001f; }
static inline int32_t spec_raw(const cwnn_t *d, uint32_t f, uint32_t b) { return d->ring[(f % CWNN_RING) * CWNN_NBIN + b]; }
/* 10^(v / 1000) of a log value in the ring's units by two tables (cwnn_init): the scans' linear powers, a few instructions */
static inline float p10i(const cwnn_t *d, int32_t v)
{
    uint32_t u = (uint32_t)(v < -32768 ? 0 : v > 32767 ? 65535 : v + 32768);
    return d->p10_hi[u >> 6] * d->p10_lo[u & 63u];
}
static inline uint32_t avail(const cwnn_t *d) { return d->frames > CWNN_RING ? d->frames - CWNN_RING : 0u; }

/* ---- percentiles (numpy "linear"): by selection (the long scan section) */
static float pct_sel(float *a, uint32_t n, float q);
static void hist_pct(const float *a, uint32_t n, float q1, float q2, float *o1, float *o2);
static inline float p10(float x);
static inline float flog10(float x);

/* ---- the scan */
static float contrast(cwnn_t *d, uint32_t f0, uint32_t b)   /* EMM _contrast over frames f0 .. f0+sc_n-1 */
{
    uint32_t t, non = 0, noff = 0, n = d->sc_n - 2u;
    float lo, hi, son = 0.0f, soff = 0.0f;
    for (t = 0; t < n; t++) {
        d->col[t] = flog10(0.5f * (p10i(d, spec_raw(d, f0 + t, b)) + p10i(d, spec_raw(d, f0 + t + 2u, b))) + 1e-30f);
    }
    hist_pct(d->col, n, 30.0f, 90.0f, &lo, &hi);
    for (t = 0; t < n; t++) {
        float m = spec_at(d, f0 + t + 1u, b);
        if (d->col[t] > lo + 0.5f * (hi - lo)) { son += m; non++; } else { soff += m; noff++; }
    }
    if (non < 3u || noff < 3u) return 0.0f;
    return son / (float)non - soff / (float)noff;
}

static float st_centre(const cwnn_st_t *s) { return 0.5f * (s->lo + s->hi); }
static void st_finish(cwnn_t *d, cwnn_st_t *s);
static void norm_frame(cwnn_t *d, cwnn_st_t *s, uint32_t f, float *out);
static void release(cwnn_t *d, cwnn_st_t *s);
static void try_release(cwnn_t *d, cwnn_st_t *s);
static int plausible(const cwnn_t *d, const cwnn_st_t *s);
static cwnn_st_t *st_new(cwnn_t *d, float lo, float hi, uint32_t first, float snr)
{
    uint32_t i, k, frm;
    float f = 0.5f * (lo + hi);
    cwnn_st_t *s = 0;
    for (i = 0; i < d->nmax; i++) if (!d->st[i].used) { s = &d->st[i]; break; }
    if (!s) { d->dropped++; return 0; }
    {
        cwnn_ns_t ns = s->ns;
        memset(s, 0, sizeof *s);
        s->ns = ns;
    }
    cwnn_ns_reset(&d->net, &s->ns);
    s->used = 1; s->id = d->next_id++; s->lo = lo; s->hi = hi;
    s->first_mark = first; s->last_seen = d->frames; s->snr_db = snr;
    frm = first > BACK ? first - BACK : 0u;
    for (k = 0; k < d->nupto; k++) {                         /* the same place was read already: not again */
        float c = 0.5f * (d->upto[k].lo + d->upto[k].hi);
        if ((d->upto[k].lo <= s->hi && s->lo <= d->upto[k].hi) || (c - f < SAME_HZ && f - c < SAME_HZ))
            if (d->upto[k].f > frm) frm = d->upto[k].f;
    }
    if (frm < avail(d) + CTX) frm = avail(d) + CTX;
    s->start = s->done = frm;
    s->pos = frm - CTX;
    d->stations++;
    /* Norm warmed on the frames before (EMM WARM) */
    {
        uint32_t w0 = s->pos > WARM ? s->pos - WARM : 0u, t;
        if (w0 < avail(d)) w0 = avail(d);
        for (t = w0; t < s->pos; t++) {
            /* (the same as the reading path, the output dropped) */
            norm_frame(d, s, t, d->strip);
        }
    }
    return s;
}

/* the scan as a sliced job: started at a frame, one bin (percentiles) or one candidate per slice, applied SCAN_APPLY
 * frames later (or when finished, if the slices were starved): no long stall in one cwnn_step call */
static void scan_start(cwnn_t *d)
{
    d->sc_n = d->frames - avail(d) < SCAN_N ? d->frames - avail(d) : SCAN_N;      /* (8 s; less at the start of the stream, from 4 s on) */
    d->sc_f0 = d->frames - d->sc_n; d->sc_state = 1; d->sc_b = NB0; d->sc_nf = 0;
    memset(d->sc_have, 0, sizeof d->sc_have); memset(d->sc_taken, 0, sizeof d->sc_taken);
}

static float scan_ctr(cwnn_t *d, uint32_t b)
{
    if (!d->sc_have[b]) { d->sc_memo[b] = contrast(d, d->sc_f0, b); d->sc_have[b] = 1; }
    return d->sc_memo[b];
}

/* one slice; 1 = finished */
static int scan_slice(cwnn_t *d)
{
    uint32_t f0 = d->sc_f0, b, i, t, best = 0, on_n = 0, edges = 0, prev_on = 0;
    float bc = -1e30f, thr, ctr_j, side = 0.0f, fr;
    int have_side = 0, k;
    if (d->sc_state == 1) {                                  /* a bin: its 30th / 90th percentile over the 8 s */
        b = d->sc_b;
        for (t = 0; t < d->sc_n; t++) d->col[t] = spec_at(d, f0 + t, b);
        hist_pct(d->col, d->sc_n, 30.0f, 90.0f, &d->sc_p30[b], &d->sc_p90[b]);
        if (++d->sc_b < SCAN_B1) return 0;
        for (b = NB0; b < SCAN_B1; b++) {                /* np.convolve(p90 - p30, ones(3) / 3, "same") */
            float s = d->sc_p90[b] - d->sc_p30[b];
            if (b > NB0) s += d->sc_p90[b - 1] - d->sc_p30[b - 1];
            if (b + 1u < SCAN_B1) s += d->sc_p90[b + 1] - d->sc_p30[b + 1];
            d->sc_c[b] = s / 3.0f;
        }
        d->sc_state = 2;
        return 0;
    }
    /* a candidate, by falling c (argsort(-c)) */
    for (b = NB0; b < SCAN_B1; b++) if (!d->sc_taken[b] && d->sc_c[b] > bc) { bc = d->sc_c[b]; best = b; }
    if (bc < SCAN_DB || d->sc_nf >= 16u) { d->sc_state = 3; return 1; }
    d->sc_taken[best] = 1;
    fr = (float)best * 25.0f;
    for (i = 0; i < d->sc_nf; i++) if (fr - d->sc_found[i] < SCAN_SEP && d->sc_found[i] - fr < SCAN_SEP) return 0;
    thr = d->sc_p30[best] + 0.5f * (d->sc_p90[best] - d->sc_p30[best]);
    for (t = 0; t < d->sc_n; t++) {
        uint32_t on = spec_at(d, f0 + t, best) > thr;
        on_n += on;
        if (t && on && !prev_on) edges++;
        prev_on = on;
    }
    {
        float frac = (float)on_n / (float)d->sc_n;
        if (frac < SCAN_ON_LO || frac > SCAN_ON_HI || edges < SCAN_EDGES) return 0;
    }
    ctr_j = scan_ctr(d, best);
    for (k = -6; k <= 6; k += 2) {                           /* narrower than the bins 100-150 Hz beside it */
        int j = (int)best + k;
        if (k == -2 || k == 0 || k == 2) continue;
        if (j < (int)NB0 || j >= (int)SCAN_B1) continue;
        if (!have_side || scan_ctr(d, (uint32_t)j) > side) side = scan_ctr(d, (uint32_t)j);
        have_side = 1;
    }
    if (ctr_j - side < SCAN_NARROW) return 0;
    d->sc_found[d->sc_nf] = fr;
    {   /* key-down power over the noise of the bin, in 2500 Hz (Hann ENBW 37.5 Hz) */
        float on = cwnn_expf(d->sc_p90[best] * 2.302585093f), off = cwnn_expf(d->sc_p30[best] * 2.302585093f);
        d->sc_snr[d->sc_nf] = 10.0f * cwnn_log10f((on - off) / off + 1e-9f) - 18.239f;
    }
    d->sc_nf++;
    return 0;
}

uint32_t cwnn_dbg[CWNN_MAXST][8];           /* (tests, emulator) per station after each scan: centre Hz, width Hz, flags (1 used 2 wide 4 confirmed 8 closing), held words */
static void scan_apply(cwnn_t *d)
{
    uint32_t i, now = d->sc_f0 + d->sc_n;
    for (i = 0; i < d->sc_nf; i++) {
        uint32_t k;
        float f = d->sc_found[i];
        cwnn_st_t *s = 0;
        for (k = 0; k < d->nmax; k++) {
            cwnn_st_t *q = &d->st[k];
            if (!q->used || q->closing) continue;
            if ((st_centre(q) - f < SCAN_SEP && f - st_centre(q) < SCAN_SEP) || (q->wide && q->lo <= f && f <= q->hi)) { s = q; break; }
        }
        if (s) {
            s->last_seen = now; s->snr_db = d->sc_snr[i];
            if (++s->nscan >= (d->cfg.narrow_ok ? d->cfg.narrow_ok : CWNN_SEEN_OK) && !s->wide && !(d->cfg.flags & CWNN_F_HOLD_ALL) && !s->confirmed) { s->ok_scan = 1; try_release(d, s); }
            continue;
        }
        s = st_new(d, f - 50.0f, f + 50.0f, d->sc_f0, d->sc_snr[i]);
        if (s) { s->nscan = 1; if (d->cfg.narrow_ok == 1u && !(d->cfg.flags & CWNN_F_HOLD_ALL)) s->ok_scan = 1; }
    }
    for (i = 0; i < d->nmax; i++) {                          /* EMM _drop: not seen for 10 s (wide: 20 s) */
        cwnn_st_t *s = &d->st[i];
        if (s->used && !s->closing && now - s->last_seen > (s->wide ? LONG_LOST : SCAN_LOST) && now > s->last_seen) s->closing = 1;
    }
    for (i = 0; i < CWNN_MAXST; i++) {
        const cwnn_st_t *q = &d->st[i];
        cwnn_dbg[i][0] = (uint32_t)st_centre(q); cwnn_dbg[i][1] = (uint32_t)(q->hi - q->lo);
        cwnn_dbg[i][2] = (uint32_t)(q->used | q->wide << 1 | q->confirmed << 2 | q->closing << 3); cwnn_dbg[i][3] = q->nheld; cwnn_dbg[i][4] = d->frames - q->pos; cwnn_dbg[i][5] = q->ns.nout; cwnn_dbg[i][6] = q->ncur; cwnn_dbg[i][7] = d->dropped;
    }
    if (d->cfg.on_tones) d->cfg.on_tones(d->cfg.tones_user, d->sc_found, d->sc_snr, d->sc_nf);
    d->sc_state = 0;
}

/* ---- the long scan (EMM _long_py, _band_contrast, _long_pick): wide keyed bands (rain scatter, aurora) over 30 s */
static float kth(float *a, uint32_t n, uint32_t k)          /* quickselect: a[k] = the k-th smallest, a[k+1..] >= it */
{
    int32_t lo = 0, hi = (int32_t)n - 1, kk = (int32_t)k;
    while (hi > lo) {
        float p = a[lo + (hi - lo) / 2];
        int32_t i = lo, j = hi;
        while (i <= j) {
            while (a[i] < p) i++;
            while (a[j] > p) j--;
            if (i <= j) { float t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        }
        if (kk <= j) hi = j; else if (kk >= i) lo = i; else break;
    }
    return a[k];
}
static float pct_sel(float *a, uint32_t n, float q)          /* numpy percentile ("linear"); a is reordered */
{
    float pos = q * 0.01f * (float)(n - 1u), v, fr;
    uint32_t lo = (uint32_t)pos, i;
    v = kth(a, n, lo); fr = pos - (float)lo;
    if (fr > 0.0f && lo + 1u < n) {
        float m = a[lo + 1u];
        for (i = lo + 2u; i < n; i++) if (a[i] < m) m = a[i];
        v += fr * (m - v);
    }
    return v;
}
/* fast 10^x and log10 for the scans (relative error < 2e-4: thresholds only; the network path keeps cwnn_expf / cwnn_log10f) */
static inline float p10(float x)
{
    union { uint32_t u; float f; } v;
    float y = x * 3.321928095f, fr, p;
    int32_t i;
    if (y < -126.0f) return 0.0f;
    if (y > 126.0f) y = 126.0f;
    i = (int32_t)(y + 127.0f) - 127; fr = y - (float)i;           /* (floor for y > -127) */
    p = 1.0f + fr * (0.69583356f + fr * (0.22606716f + fr * 0.078024521f));
    v.u = (uint32_t)(i + 127) << 23;
    return p * v.f;
}
static inline float flog10(float x)
{
    union { uint32_t u; float f; } v;
    float m, l;
    if (!(x > 1e-30f)) return -30.0f;
    v.f = x;
    m = (float)((int32_t)((v.u >> 23) & 0xFFu) - 127);
    v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;                  /* 1 .. 2 */
    l = v.f - 1.0f;
    l = l * (1.4425449f + l * (-0.7181452f + l * (0.4575485f + l * (-0.2779042f + l * (0.121797f + l * -0.0258411f)))));
    return (m + l) * 0.30102999566f;
}
/* two percentiles of a long column by a 1024-bin histogram over its range (linear inside the bin): a resolution of
 * range / 1024 (a few thousandths of a log10 unit here), a few instructions a sample instead of a selection */
static void hist_pct(const float *a, uint32_t n, float q1, float q2, float *o1, float *o2)
{
    static uint16_t h[1024];
    float mn = a[0], mx = a[0], sc, qs[2], *os[2];
    uint32_t i, k, cum = 0, b = 0;
    qs[0] = q1; qs[1] = q2; os[0] = o1; os[1] = o2;
    for (i = 1; i < n; i++) { if (a[i] < mn) mn = a[i]; if (a[i] > mx) mx = a[i]; }
    if (!(mx > mn)) { *o1 = *o2 = mn; return; }
    sc = 1023.99f / (mx - mn);
    memset(h, 0, sizeof h);
    for (i = 0; i < n; i++) h[(uint32_t)((a[i] - mn) * sc)]++;
    for (k = 0; k < 2; k++) {
        float pos = qs[k] * 0.01f * (float)(n - 1u);           /* rank (0-based) */
        while (b < 1023u && (float)(cum + h[b]) <= pos) cum += h[b++];
        *os[k] = mn + ((float)b + (h[b] ? (pos - (float)cum + 0.5f) / (float)h[b] : 0.5f)) / sc;
    }
}
#define LE(t, i) d->le[(t) * LONG_NB + (i)]

/* one slice of the long job; 1 = finished */
static int long_slice(cwnn_t *d)
{
    uint32_t w = long_w[d->lj_w], nbw = LONG_NB + 1u - w, t, i;
    switch (d->lj_stage) {
    case 0: {                                                /* a frame: band powers of width w, the frame's median */
        double cs = 0.0, c[LONG_NB + 1u];
        uint32_t f = d->lj_f0 + d->lj_k * d->lj_D, q;
        c[0] = 0.0;
        for (i = 0; i < LONG_NB; i++) {                      /* (lj_D frames averaged: the long scan at 20 or 40 ms) */
            float p = 0.0f;
            for (q = 0; q < d->lj_D; q++) p += p10i(d, spec_raw(d, f + q, SCAN_B0 + i));
            cs += (double)p; c[i + 1u] = cs;
        }
        for (i = 0; i < nbw; i++) {
            float e = flog10((float)(c[i + w] - c[i]) + 1e-30f) * 1000.0f;
            LE(d->lj_k, i) = (int16_t)(e >= 0.0f ? e + 0.5f : e - 0.5f);
            d->lj_y[i] = (float)LE(d->lj_k, i) * 0.001f;
        }
        d->lj_rowmed[d->lj_k] = pct_sel(d->lj_y, nbw, 50.0f);
        if (++d->lj_k == d->lj_n) { d->lj_stage = 1; d->lj_k = 0; }
        return 0; }
    case 1:                                                  /* a band: its floor (median over time, before the row median goes) */
        for (t = 0; t < d->lj_n; t++) d->lj_x[t] = (float)LE(t, d->lj_k) * 0.001f;
        { float dm; hist_pct(d->lj_x, d->lj_n, 50.0f, 50.0f, &d->lj_floor[d->lj_k], &dm); }
        if (++d->lj_k == nbw) {
            float mf;
            for (i = 0; i < nbw; i++) d->lj_y[i] = d->lj_floor[i];
            mf = pct_sel(d->lj_y, nbw, 50.0f);
            for (i = 0; i < nbw; i++) d->lj_inside[i] = d->lj_floor[i] >= mf - LONG_EDGE;
            d->lj_stage = 2; d->lj_k = 0;
        }
        return 0;
    case 2: {                                                /* a band: "keyed vs quiet" contrast (mask from t-2, t-1, t+1, t+2) */
        uint32_t n = d->lj_n - 4u, n1 = 0, n0 = 0;
        float lo, hi, s1 = 0.0f, s0 = 0.0f;
        i = d->lj_k;
        for (t = 0; t < d->lj_n; t++) d->lj_x[t] = p10i(d, (int32_t)LE(t, i) - (int32_t)(d->lj_rowmed[t] * 1000.0f + (d->lj_rowmed[t] >= 0.0f ? 0.5f : -0.5f)));
        for (t = 0; t < n; t++) d->lj_y[t] = flog10(0.25f * (d->lj_x[t] + d->lj_x[t + 1u] + d->lj_x[t + 3u] + d->lj_x[t + 4u]) + 1e-30f);
        for (t = 0; t < n; t++) d->lj_x[t] = d->lj_y[t];
        hist_pct(d->lj_x, n, 30.0f, 90.0f, &lo, &hi);
        for (t = 0; t < n; t++) {
            float mid = (float)LE(t + 2u, i) * 0.001f - d->lj_rowmed[t + 2u];
            if (d->lj_y[t] > lo + 0.5f * (hi - lo)) { s1 += mid; n1++; } else { s0 += mid; n0++; }
        }
        d->lj_c[i] = n1 >= 3u && n0 >= 3u ? s1 / (float)n1 - s0 / (float)n0 : 0.0f;
        d->lj_frac[i] = (float)n1 / (float)n;
        if (++d->lj_k == nbw) { d->lj_stage = 3; d->lj_k = 0; }
        return 0; }
    default: {                                               /* robust z over the bands, the candidates and their envelopes */
        float med, mad;
        for (i = 0; i < nbw; i++) d->lj_y[i] = d->lj_c[i];
        med = pct_sel(d->lj_y, nbw, 50.0f);
        for (i = 0; i < nbw; i++) if (!d->lj_inside[i]) d->lj_c[i] = med;
        for (i = 0; i < nbw; i++) d->lj_y[i] = d->lj_c[i];
        med = pct_sel(d->lj_y, nbw, 50.0f);
        for (i = 0; i < nbw; i++) d->lj_y[i] = d->lj_c[i] > med ? d->lj_c[i] - med : med - d->lj_c[i];
        mad = 1.4826f * pct_sel(d->lj_y, nbw, 50.0f) + 1e-9f;
        for (i = 0; i < nbw && d->nlc < LONG_NC; i++) {
            float z = (d->lj_c[i] - med) / mad, m = 0.0f, v = 0.0f, sd;
            int16_t *env;
            if (z < LONG_Z || d->lj_frac[i] < LONG_ON_LO || d->lj_frac[i] > LONG_ON_HI) continue;
            env = d->lenv + d->nlc * LONG_N;
            for (t = 0; t < d->lj_n; t++) { d->lj_x[t] = (float)LE(t, i) * 0.001f - d->lj_rowmed[t]; m += d->lj_x[t]; }
            m /= (float)d->lj_n;
            for (t = 0; t < d->lj_n; t++) { float q = d->lj_x[t] - m; v += q * q; }
            sd = __builtin_sqrtf(v / (float)d->lj_n) + 1e-12f;
            for (t = 0; t < d->lj_n; t++) { float q = (d->lj_x[t] - m) / sd * 1000.0f; env[t] = (int16_t)(q > 32767.0f ? 32767 : q < -32767.0f ? -32767 : (int)q); }
            d->lc_z[d->nlc] = z; d->lc_w[d->nlc] = (uint8_t)w; d->lc_i[d->nlc] = (uint8_t)i; d->nlc++;
        }
        d->lj_stage = 0; d->lj_k = 0;
        while (++d->lj_w < sizeof long_w && !(d->lj_wmask & (1u << d->lj_w))) ;
        return d->lj_w >= sizeof long_w;
    } }
}

static void long_start(cwnn_t *d)             /* the window: the last 30 s (less at the start of the stream: from 8 s on, every 2.5 s) */
{
    d->lj_T = d->frames < LONG_N ? d->frames : LONG_N;
    if (d->lj_T > d->frames - avail(d)) d->lj_T = d->frames - avail(d);
    d->lj_D = d->cfg.long_decim ? d->cfg.long_decim : LONG_DECIM; d->lj_n = d->lj_T / d->lj_D;
    d->lj_wmask = d->cfg.long_wmask ? d->cfg.long_wmask : LONG_WMASK;
    d->last_long = d->frames; d->lj_f0 = d->frames - d->lj_T; d->lj_state = 1; d->lj_stage = d->lj_k = 0; d->nlc = 0;
    for (d->lj_w = 0; d->lj_w < sizeof long_w && !(d->lj_wmask & (1u << d->lj_w)); d->lj_w++) ;
}

static float env_dot(const cwnn_t *d, uint32_t a, uint32_t b)
{
    const int16_t *x = d->lenv + a * LONG_N, *y = d->lenv + b * LONG_N;
    int64_t s = 0; uint32_t t;
    for (t = 0; t < d->lj_n; t++) s += (int32_t)x[t] * y[t];
    return (float)s * 1e-6f / (float)d->lj_n;
}

static void long_pick(cwnn_t *d)
{
    uint32_t now = d->lj_f0 + d->lj_T, order[LONG_NC], taken[LONG_NC], ntaken = 0, nm = 0, i, j, k;
    float mlo[LONG_NC], mhi[LONG_NC], mz[LONG_NC]; uint32_t mtk[LONG_NC];
    for (i = 0; i < d->nlc; i++) order[i] = i;
    for (i = 1; i < d->nlc; i++) for (j = i; j && d->lc_z[order[j - 1u]] < d->lc_z[order[j]]; j--) { k = order[j]; order[j] = order[j - 1u]; order[j - 1u] = k; }
    for (k = 0; k < d->nlc; k++) {
        uint32_t c = order[k], same = 0;
        float lo = (float)(SCAN_B0 + d->lc_i[c]) * 25.0f, hi = (float)(SCAN_B0 + d->lc_i[c] + d->lc_w[c]) * 25.0f;
        uint8_t is_same[LONG_NC], skip = 0;
        for (i = 0; i < d->nmax; i++) {                      /* (EMM: bands at the ear's stations are theirs; here the narrow ones play the ear) */
            const cwnn_st_t *q = &d->st[i];
            if (q->used && !q->wide && !q->closing && q->confirmed && (lo > q->lo - 60.0f ? lo : q->lo - 60.0f) <= (hi < q->hi + 60.0f ? hi : q->hi + 60.0f)) skip = 1;
        }
        if (skip) continue;
        for (i = 0; i < ntaken; i++) { is_same[i] = env_dot(d, c, taken[i]) > LONG_SAME; same |= is_same[i]; }
        if (same) {                                          /* a piece of the same station: it widens */
            for (i = 0; i < nm; i++) {
                float gap = lo - mhi[i] > mlo[i] - hi ? lo - mhi[i] : mlo[i] - hi;
                float w0 = (mhi[i] > hi ? mhi[i] : hi) - (mlo[i] < lo ? mlo[i] : lo);
                if (is_same[mtk[i]] && gap < LONG_JOIN && w0 <= LONG_MAX_HZ) { if (lo < mlo[i]) mlo[i] = lo; if (hi > mhi[i]) mhi[i] = hi; }
            }
            continue;
        }
        taken[ntaken] = c;
        mlo[nm] = lo; mhi[nm] = hi; mtk[nm] = ntaken; mz[nm] = d->lc_z[c]; nm++; ntaken++;
    }
    for (i = 0; i < nm; i++) {
        cwnn_st_t *v = 0;
        for (j = 0; j < d->nmax; j++) {
            cwnn_st_t *q = &d->st[j];
            float dc = 0.5f * (q->lo + q->hi - mlo[i] - mhi[i]);
            if (!q->used || q->closing) continue;
            if ((q->lo > mlo[i] ? q->lo : mlo[i]) <= (q->hi < mhi[i] ? q->hi : mhi[i]) || (q->wide && dc < LONG_JOIN && dc > -LONG_JOIN)) { v = q; break; }
        }
        if (!v) {
            v = st_new(d, mlo[i], mhi[i], now > LONG_BACK ? now - LONG_BACK : 0u, 0.0f);
            if (!v) continue;
        } else if (!v->wide) { if (mlo[i] < v->lo) v->lo = mlo[i]; if (mhi[i] > v->hi) v->hi = mhi[i]; }
        v->wide = 1; v->last_seen = d->frames; v->nlong++;
        if (!v->confirmed && !(d->cfg.flags & CWNN_F_HOLD_ALL) && ((d->cfg.wide_ok && v->nlong >= d->cfg.wide_ok) || (d->cfg.wide_z > 0.0f && mz[i] >= d->cfg.wide_z))) { v->ok_scan = 1; try_release(d, v); }
    }
}

/* ---- Norm (nn/features.py) of one strip frame */
static void sort32(float *a, uint32_t n) { uint32_t i, j; for (i = 1; i < n; i++) { float v = a[i]; for (j = i; j && a[j - 1] > v; j--) a[j] = a[j - 1]; a[j] = v; } }
static void norm_frame(cwnn_t *d, cwnn_st_t *s, uint32_t f, float *out)
{
    int c = (int)(st_centre(s) / 25.0f + 0.5f), j;
    float v[CWNN_K], srt[CWNN_K], med, top, span;
    uint8_t ok[CWNN_K];
    uint32_t n = 0, i;
    for (i = 0; i < CWNN_K; i++) {
        j = c - (int)(CWNN_K / 2u) + (int)i;
        ok[i] = j >= 1 && j < (int)CWNN_NBIN;
        if (ok[i]) { v[i] = spec_at(d, f, (uint32_t)j); srt[n++] = v[i]; }
    }
    if (!n) { for (i = 0; i < CWNN_K; i++) out[i] = 0.0f; return; }
    sort32(srt, n);
    med = n & 1u ? srt[n / 2u] : 0.5f * (srt[n / 2u - 1u] + srt[n / 2u]);
    top = srt[n - 1u];
    if (!s->ninit) { s->nfloor = med; s->npeak = top; s->ninit = 1; }
    s->nfloor += (med < s->nfloor ? 0.2 : 0.01) * (med - s->nfloor);
    s->npeak += (top > s->npeak ? 0.5 : 0.007) * (top - s->npeak);
    span = (float)(s->npeak - s->nfloor);
    if (span < 0.3f) span = 0.3f;
    for (i = 0; i < CWNN_K; i++) {
        float z;
        if (!ok[i]) { out[i] = -1.0f; continue; }
        z = (v[i] - (float)s->nfloor) / span;
        out[i] = z < -1.0f ? -1.0f : z > 2.0f ? 2.0f : z;
    }
}

/* ---- words */
static const char *const tok_tab[] = {   /* model.py VOCAB order: "_", " ", A..Z, 0..9, / ? . , = + - ' ( ) : ; " @ ! &, prosigns, "*" */
    "", " ", "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W",
    "X", "Y", "Z", "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "/", "?", ".", ",", "=", "+", "-", "'", "(", ")", ":", ";",
    "\"", "@", "!", "&", "<AR>", "<SK>", "<BT>", "<KN>", "<HH>", "<AS>", "<BK>", "<SN>", "<CT>", "<KA>", "<VE>", "*" };
static const char *const tok_pat[] = {
    "", "", ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--", "-.", "---", ".--.", "--.-",
    ".-.", "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--..", "-----", ".----", "..---", "...--", "....-", ".....", "-....",
    "--...", "---..", "----.", "-..-.", "..--..", ".-.-.-", "--..--", "-...-", ".-.-.", "-....-", ".----.", "-.--.", "-.--.-",
    "---...", "-.-.-.", ".-..-.", ".--.-.", "-.-.--", ".-...", ".-.-.", "...-.-", "-...-", "-.--.", "........", ".-...", "-...-.-",
    "...-.", "-.-.-", "-.-.-", "...-.", "" };
#define NTOK (sizeof tok_tab / sizeof tok_tab[0])
static float tok_units(uint32_t t)
{
    const char *p = t < NTOK ? tok_pat[t] : "";
    float u = 0.0f; uint32_t n = 0;
    for (; *p; p++, n++) u += *p == '-' ? 3.0f : 1.0f;
    return n ? u + (float)(n - 1u) : 7.0f;
}

static int isL(char c) { return c >= 'A' && c <= 'Z'; }
static int isD(char c) { return c >= '0' && c <= '9'; }
/* words.py CALL: ^(?:[A-Z]{1,2}|[A-Z][0-9]|[0-9][A-Z])[0-9][A-Z]{1,4}(?:/[A-Z0-9]{1,3})?$ */
static int call_rest(const char *p)
{
    int n = 0;
    if (!isD(*p)) return 0;
    p++;
    while (isL(*p) && n < 5) { p++; n++; }
    if (n < 1 || n > 4) return 0;
    if (!*p) return 1;
    if (*p != '/') return 0;
    p++; n = 0;
    while ((isL(*p) || isD(*p)) && n < 4) { p++; n++; }
    return n >= 1 && n <= 3 && !*p;
}
static int is_call(const char *w)
{
    if (isL(w[0]) && call_rest(w + 1)) return 1;
    if (isL(w[0]) && isL(w[1]) && call_rest(w + 2)) return 1;
    if (isL(w[0]) && isD(w[1]) && call_rest(w + 2)) return 1;
    if (isD(w[0]) && isL(w[1]) && call_rest(w + 2)) return 1;
    return 0;
}
static int is_loc6(const char *w)
{
    return s_len(w) == 6 && w[0] >= 'A' && w[0] <= 'R' && w[1] >= 'A' && w[1] <= 'R' && isD(w[2]) && isD(w[3]) && w[4] >= 'A' && w[4] <= 'X' && w[5] >= 'A' && w[5] <= 'X';
}
static int is_loc(const char *w)
{
    uint32_t n = (uint32_t)s_len(w);
    return (n == 4 || n == 6) && w[0] >= 'A' && w[0] <= 'R' && w[1] >= 'A' && w[1] <= 'R' && isD(w[2]) && isD(w[3]) &&
           (n == 4 || (w[4] >= 'A' && w[4] <= 'X' && w[5] >= 'A' && w[5] <= 'X'));
}
static int is_report(const char *w)   /* ^5[1-46-9N][9NS]$ */
{
    return s_len(w) == 3 && w[0] == '5' && ((w[1] >= '1' && w[1] <= '4') || (w[1] >= '6' && w[1] <= '9') || w[1] == 'N') &&
           (w[2] == '9' || w[2] == 'N' || w[2] == 'S');
}
static int informative(const char *w) { int n = 0; for (; *w; w++) if (!s_chr("EISHT5", *w)) n++; return n >= 2; }
static int near_(const char *a, const char *b)
{
    uint32_t n = (uint32_t)s_len(a), i, dd = 0;
    if (!s_cmp(a, b)) return 1;
    if (!informative(a) || !informative(b) || s_len(b) != n) return 0;
    for (i = 0; i < n; i++) dd += a[i] != b[i];
    return (n >= 5 && dd == 1) || (n >= 6 && dd == 2);
}

static void out_word(cwnn_t *d, cwnn_st_t *s, const cwnn_word_t *w)
{
    digi_result_t r;
    uint32_t n = (uint32_t)s_len(w->w);
    memset(&r, 0, sizeof r);
    r.mode = DIGI_CW;
    if (n > sizeof r.text - 2u) n = sizeof r.text - 2u;
    memcpy(r.text, w->w, n); r.text[n] = ' '; r.text[n + 1u] = 0;
    r.freq_hz = st_centre(s);
    r.snr_db = s->snr_db;
    r.aux = (int32_t)(w->wpm > 0.0f ? w->wpm + 0.5f : s->wpm + 0.5f);
    r.quality = s->confirmed ? 100 : 50;
    r.t_ms = w->t1 * 20u;
    d->results++; d->last_wpm = (float)r.aux; d->last_snr = s->snr_db; d->last_hz = r.freq_hz;
    if (d->cfg.on_result) d->cfg.on_result(d->cfg.user, &r);
}

static void seen_put(cwnn_st_t *s, const char *w, uint32_t t)
{
    uint32_t i;
    for (i = 0; i < s->nseen; i++) if (!s_cmp(s->seen[i].w, w)) { s->seen[i].t = t; return; }
    if (s->nseen == SEEN_MAX) { memmove(&s->seen[0], &s->seen[1], (SEEN_MAX - 1u) * sizeof s->seen[0]); s->nseen--; }
    s_cpy(s->seen[s->nseen].w, w); s->seen[s->nseen].t = t; s->nseen++;
}

static void release(cwnn_t *d, cwnn_st_t *s)               /* the station is confirmed: everything held goes out */
{
    uint32_t i;
    s->confirmed = 1;
    for (i = 0; i < s->nheld; i++) out_word(d, s, &s->held[i]);
    s->nheld = 0;
}

/* the held text looks like CW traffic: cfg.min_chars characters, or a call, a 6-character locator or a QSO word in it
 * (noise and voice read as a few scattered letters) */
static int plausible(const cwnn_t *d, const cwnn_st_t *s)
{
    static const char *const qso[] = { "CQ", "DE", "TEST", "QRZ", "TU", "TNX", "73", "RR", "RRR", "5NN", "599", "UR", "QSL", "PSE", "BK" };
    uint32_t i, k, n = 0;
    for (i = 0; i < s->nheld; i++) {
        const char *w = s->held[i].w;
        n += s_len(w);
        if (is_call(w) || is_loc6(w)) return 1;
        for (k = 0; k < sizeof qso / sizeof qso[0]; k++) if (!s_cmp(w, qso[k])) return 1;
    }
    return n >= d->cfg.min_chars;
}
static void try_release(cwnn_t *d, cwnn_st_t *s) { if (!s->confirmed && plausible(d, s)) release(d, s); }

static int junk(const char *w)                              /* (rscw / EMM) noise reads as short words of the shortest codes */
{
    uint32_t n = 0;
    for (; *w; w++, n++) if (!s_chr("ETIANM", *w)) return 0;
    return n <= 3u;
}

static void emit(cwnn_t *d, cwnn_st_t *s, const cwnn_word_t *w)
{
    uint32_t i;
    if (!(d->cfg.flags & CWNN_F_NO_JUNK) && junk(w->w)) return;
    if (!s->confirmed && !(d->cfg.flags & CWNN_F_NO_HOLD)) {
        const char *x = w->w;
        uint32_t t = w->t1;
        if (is_call(x) || is_loc6(x)) {
            for (i = 0; i < s->nseen; i++) if (s->seen[i].w[0] != '#' && near_(x, s->seen[i].w)) s->confirmed = 1;
            seen_put(s, x, t);
        } else if (is_report(x) || !s_cmp(x, "DE") || !s_cmp(x, "UR")) {
            char k[WORD_MAX + 2]; k[0] = '#'; s_cpy(k + 1, x);
            if (s_len(k) <= WORD_MAX) seen_put(s, k, t);
        }
        if (!s->confirmed) {
            int calls = 0, marks = 0, deur = 0;
            for (i = 0; i < s->nseen; i++) {
                const char *k = s->seen[i].w;
                if (t - s->seen[i].t > GATE_FR) continue;
                if (k[0] != '#' && is_call(k) && s_len(k) >= 4 && informative(k) && !is_loc(k)) calls++;
                if ((k[0] == '#' && k[1] == '5') || (k[0] != '#' && is_loc6(k) && !(is_call(k) && s_len(k) >= 4 && informative(k)))) marks++;
                if (!s_cmp(k, "#DE") || !s_cmp(k, "#UR")) deur = 1;
            }
            if (calls && marks && deur) s->confirmed = 1;
        }
        if (s->nheld == HELD_MAX) { memmove(&s->held[0], &s->held[1], (HELD_MAX - 1u) * sizeof s->held[0]); s->nheld--; }
        s->held[s->nheld++] = *w;
        if (!s->confirmed && s->ok_scan && plausible(d, s)) s->confirmed = 1;
        if (!s->confirmed) return;
        for (i = 0; i < s->nheld; i++) out_word(d, s, &s->held[i]);
        s->nheld = 0;
        return;
    }
    out_word(d, s, w);
}

static void word_end(cwnn_t *d, cwnn_st_t *s)
{
    cwnn_word_t w;
    if (!s->ncur) return;
    memset(&w, 0, sizeof w);
    memcpy(w.w, s->cur, s->ncur); w.w[s->ncur] = 0;
    w.t0 = s->cur_t0; w.t1 = s->cur_t1;
    if (s->cur_t1 > s->cur_t0 && s->cur_units > 0.0f) {
        w.wpm = 1.2f * s->cur_units / ((float)(s->cur_t1 - s->cur_t0) * FRAME_S);
        if (w.wpm >= 5.0f && w.wpm <= 60.0f) s->wpm = s->wpm > 0.0f ? 0.7f * s->wpm + 0.3f * w.wpm : w.wpm;
        else w.wpm = 0.0f;
    }
    s->ncur = 0; s->cur_units = 0.0f;
    emit(d, s, &w);
}

static void token(cwnn_t *d, cwnn_st_t *s, uint32_t t, uint32_t fr)
{
    const char *x;
    uint32_t n;
    if (t == 1u || t == 58u) { word_end(d, s); return; }      /* " " and <HH> (EMM _words: <HH> is a break, not a letter) */
    x = t < NTOK ? tok_tab[t] : "*";
    n = (uint32_t)s_len(x);
    if (s->ncur + n > WORD_MAX) word_end(d, s);
    if (!s->ncur) { s->cur_t0 = fr; s->cur_units = 0.0f; }
    else s->cur_units += 3.0f + tok_units(t);
    memcpy(s->cur + s->ncur, x, n); s->ncur += n;
    s->cur_t1 = fr;
}

/* one frame through the station's network (frame s->pos); fin = flush with -1 frames past the end */
static void st_frame(cwnn_t *d, cwnn_st_t *s, int fin)
{
    uint32_t i, best = 0;
    if (fin) for (i = 0; i < CWNN_K; i++) d->strip[i] = -1.0f;
    else norm_frame(d, s, s->pos, d->strip);
    d->net_frames++;
    if (cwnn_ns_push(&d->net, &s->ns, d->strip, d->logits, d->scratch)) {
        uint32_t fr = s->pos - CTX;                          /* the frame these logits belong to */
        for (i = 1; i < d->net.v; i++) if (d->logits[i] > d->logits[best]) best = i;
        if (fr >= s->start) {
            if (best != s->prev && best != 0u) token(d, s, best, fr);
            s->done = fr + 1u;
        }
        s->prev = (uint8_t)best;
    }
    s->pos++;
}

static void st_finish(cwnn_t *d, cwnn_st_t *s)
{
    uint32_t k;
    while (s->pos < d->frames) st_frame(d, s, 0);
    for (k = 0; k < CTX; k++) st_frame(d, s, 1);
    word_end(d, s);
    if (s->confirmed || (d->cfg.flags & CWNN_F_NO_HOLD)) {
        if (d->nupto == UPTO_N) { memmove(&d->upto[0], &d->upto[1], (UPTO_N - 1u) * sizeof d->upto[0]); d->nupto--; }
        d->upto[d->nupto].lo = s->lo; d->upto[d->nupto].hi = s->hi; d->upto[d->nupto].f = s->done; d->nupto++;
    }
    s->used = 0;
}

/* the reader of a station: the first (confirmed first, then the oldest) of the stations within SAME_HZ */
static int st_reads(const cwnn_t *d, const cwnn_st_t *s)
{
    uint32_t i;
    for (i = 0; i < d->nmax; i++) {
        const cwnn_st_t *o = &d->st[i];
        float dc = st_centre(o) - st_centre(s);
        if (o == s || !o->used || dc >= SAME_HZ || dc <= -SAME_HZ) continue;
        if (o->confirmed > s->confirmed || (o->confirmed == s->confirmed && (o->first_mark < s->first_mark ||
            (o->first_mark == s->first_mark && o->id < s->id)))) return 0;
    }
    return 1;
}

int cwnn_step(cwnn_t *d, uint32_t budget)
{
    uint32_t i, work = 0, nw = 0, cap = (budget + 1u) / 2u;    /* (per call: <= budget spectrum frames and scan slices, <= budget / 2 network frames) */
    while (budget && (d->frames + 1u) * CWNN_HOP + (CWNN_WIN - CWNN_HOP) <= d->au_w) {
        if (d->au_w - d->frames * CWNN_HOP > AUDIO_RING) { d->frames = (d->au_w - AUDIO_RING / 2u) / CWNN_HOP; d->dropped++; continue; }
        make_frame(d);
        if (!d->sc_state && d->frames >= SCAN_MIN && d->frames - d->last_scan >= SCAN_EVERY) { d->last_scan = d->frames; scan_start(d); }
        if (d->sc_state == 3 && d->frames >= d->sc_f0 + d->sc_n + SCAN_APPLY) scan_apply(d);
        else if (d->sc_state && d->sc_f0 < avail(d)) { d->sc_state = 0; d->dropped++; }
        if (!(d->cfg.flags & CWNN_F_NO_LONG)) {
            if (!d->lj_state && d->frames >= SCAN_N && d->frames - d->last_long >= (d->frames < LONG_N ? 2u * SCAN_EVERY : LONG_EVERY)) long_start(d);
            /* the result at a fixed frame (host = target) unless the slices have not finished it by then (a starved CPU: then
             * when they have; never a stall here); dropped when its window leaves the ring */
            if (d->lj_state == 2 && d->frames >= d->lj_f0 + d->lj_T + LONG_APPLY) { long_pick(d); d->lj_state = 0; }
            else if (d->lj_state == 1 && d->lj_f0 < avail(d)) { d->lj_state = 0; d->dropped++; }
        }
        work++;
        if (work >= budget) break;
    }
    for (i = 0; i < d->nmax && nw < cap; i++) {         /* (round robin: one frame per station in turn, no station starves) */
        cwnn_st_t *s = &d->st[(d->rr + i) % d->nmax];
        if (!s->used) continue;
        if (s->pos < avail(d)) { s->pos = avail(d); cwnn_ns_reset(&d->net, &s->ns); d->dropped++; }   /* (fell behind the ring) */
        if (!st_reads(d, s)) { s->pos = d->frames; if (s->start < d->frames) s->start = d->frames; if (s->closing) st_finish(d, s); continue; }
        if (s->pos < d->frames && nw < cap) { st_frame(d, s, 0); nw++; }
        if (s->closing && s->pos >= d->frames) st_finish(d, s);
    }
    d->rr = (d->rr + 1u) % d->nmax;
    for (i = 0; i < d->nmax && nw < cap; i++) {         /* (what is left of the cap: the stations still behind) */
        cwnn_st_t *s = &d->st[(d->rr + i) % d->nmax];
        while (s->used && !s->closing && st_reads(d, s) && s->pos < d->frames && nw < cap) { st_frame(d, s, 0); nw++; }
    }
    for (i = 0; i < budget && ((d->sc_state && d->sc_state < 3u) || d->lj_state == 1); i++) {   /* (the scans in the spare slices) */
        if (d->sc_state && d->sc_state < 3u) scan_slice(d);
        else if (long_slice(d)) d->lj_state = 2;
    }
    {
        int pending = (d->frames + 1u) * CWNN_HOP + (CWNN_WIN - CWNN_HOP) <= d->au_w;
        for (i = 0; i < d->nmax; i++) if (d->st[i].used && d->st[i].pos < d->frames && st_reads(d, &d->st[i])) pending = 1;
        if (d->lj_state == 1 || (d->sc_state && d->sc_state < 3u)) pending = 1;
        return pending ? DIGI_BUSY : DIGI_IDLE;
    }
}

void cwnn_flush(cwnn_t *d)
{
    uint32_t i;
    while (cwnn_step(d, 64) == DIGI_BUSY) ;
    /* end of the stream: a last scan of what is there (stations that started in the last seconds) */
    if (d->frames >= SCAN_MIN && !d->sc_state && d->last_scan != d->frames) { d->last_scan = d->frames; scan_start(d); }
    if (d->sc_state) { while (d->sc_state != 3) scan_slice(d); scan_apply(d); }
    if (!(d->cfg.flags & CWNN_F_NO_LONG) && d->frames >= SCAN_MIN) {
        if (!d->lj_state) long_start(d);
        while (d->lj_state == 1) if (long_slice(d)) d->lj_state = 2;
        long_pick(d); d->lj_state = 0;
    }
    while (cwnn_step(d, 64) == DIGI_BUSY) ;
    for (i = 0; i < d->nmax; i++) if (d->st[i].used) st_finish(d, &d->st[i]);
}

void cwnn_stats(const cwnn_t *d, struct cwnn_stat *s)
{
    uint32_t i;
    memset(s, 0, sizeof *s);
    s->frames = d->frames; s->net_frames = d->net_frames; s->stations = d->stations; s->results = d->results; s->dropped = d->dropped;
    for (i = 0; i < d->nmax; i++) if (d->st[i].used) { s->held_words += d->st[i].nheld; s->st_hz[s->nst++] = st_centre(&d->st[i]); }
    s->wpm = d->last_wpm; s->snr_db = d->last_snr; s->hz = d->last_hz;
}

uint32_t cwnn_net_params(void)
{
    return cwnn_net_bytes(cwnn_weights, cwnn_weights_len) / 4u;
}

#ifdef CWNN_HOST
/* (host tests) the normalised strip of every frame made so far for a station fixed at hz: out [frames x CWNN_K]; frames */
uint32_t cwnn_debug_strips(cwnn_t *d, float hz, float *out, uint32_t max)
{
    cwnn_st_t s;
    uint32_t f, n = 0;
    memset(&s, 0, sizeof s);
    s.lo = s.hi = hz;
    for (f = avail(d); f < d->frames && n < max; f++, n++) norm_frame(d, &s, f, out + n * CWNN_K);
    return n;
}
#endif

int cwnn_covers(const cwnn_t *d, float hz)
{
    uint32_t i;
    for (i = 0; i < d->nmax; i++) {
        const cwnn_st_t *s = &d->st[i];
        float c = st_centre(s);
        if (!s->used || s->closing) continue;
        if ((c - hz < SCAN_SEP && hz - c < SCAN_SEP) || (s->wide && s->lo <= hz && hz <= s->hi)) return 1;
    }
    return 0;
}
