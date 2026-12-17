/* digi_dcf77.c - DCF77 (77.5 kHz) time-signal decoder on complex IQ: amplitude second marks + minute code + the
 * pseudo-random phase code (PZF), see ../../include/digi_lftime.h.  Own code; the method follows the owner's
 * firmware/common/dcf.c / dcfbits.c (second-mark fold, per-second soft bits, parity / BCD checks, expected-frame
 * confirmation, PTB phase-code sequence), restructured for a free-running IQ stream.
 *
 * feed():  mix by -offset, boxcar R (6 at 12 kS/s) -> 2 kS/s complex ring.
 * step():  1. carrier: 256-point FFT search on a 50 Hz decimated copy (+-search_hz), then a PLL (50 Hz updates,
 *             Bn 2 Hz for 10 s, then 0.8 Hz) that derotates the 2 kS/s samples: i = carrier, q = phase code;
 *          2. second marks: i / amp folded modulo 1 s (decaying), matched filter for the 100 ms reduction;
 *          3. per second: AM features (10..90 ms, 110..190 ms, 300..900 ms), and the phase code: q correlated with the
 *             512-chip sequence at lags +-48 samples (then +-3); the decaying |c|^2 over the lags gives the second
 *             boundary to a fraction of a sample (parabolic) - a timing tracker follows it;
 *          4. every second the last 60 seconds are tried as a minute (hypothesis: second k is the marker): soft bits
 *             (AM and PM log-likelihoods added), parity / BCD / calendar checks, repair of one bit per parity group,
 *             two consecutive minutes agreeing -> confirmed; later minutes also by the expected-frame fit.
 * Timing model: a grid of integer-sample seconds S_k (2000 samples, +-1 slips) and d = fractional position of the
 * true second start: start = S_k - 0.5 + d (sample-centre coordinates of the 2 kS/s stream); input pair coordinate
 * = (S_k + d) R - 0.5.
 * Instance size: see the static assert (< DIGI_DCF77_BYTES); stack < 2 KB.
 */
#include "digi_lft_priv.h"

#define SPS      2000
#define RING     2048u
#define QN       4096u
#define NSLOT    64
#define LAGMAX   48
#define NLAG     (2 * LAGMAX + 1)
#define FFTN     256
#define PM_N0    400           /* first sample of the code in a second (0.2 s) */

enum { ST_SEARCH = 0, ST_TRACK };
enum { FIX_NONE = 0, FIX_FAILED, FIX_UNCONF, FIX_CONF, FIX_PRED };

typedef struct {
    float a0, a1, nz, cn;     /* AM levels relative to the carrier, noise var, PM correlation per chip-sample */
    float dres;               /* d at the time */
    int64_t S;                /* start sample of this second's grid slot */
    float ref;                /* mean carrier level of the second (raw units) */
    uint8_t valid, pmv;
} slot_t;

struct dcf {
    digi_lf_cfg_t cfg;
    lft_fe_t fe;
    uint32_t seen_overruns, R;
    uint64_t n;                          /* next ring sample to consume */
    float ring[2 * RING];
    float qr[QN];                        /* derotated quadrature */
    /* carrier */
    int      tstate;
    double   thc, fh;                    /* NCO phase (cycles), residual frequency (Hz) */
    float    ti, tq; int tcnt;           /* 20 ms phase-detector sums */
    float    err_avg; uint32_t lock_upd, lost_upd, trk_upd;
    float    bxr, bxi; int bxc;          /* 50 Hz decimator (search) */
    float    z50[2 * FFTN]; int z50n;
    float    spec[FFTN]; int nfr;
    float    excl_f; uint32_t excl_n;
    float    search_hz;
    digi_fft_t fft; float fft_tab[FFTN]; float fbuf[2 * FFTN];
    uint32_t amp_n; float amp;
    /* second-mark search */
    float    yf[SPS]; float yw; int64_t n0; uint32_t fsec; int fold_on;
    int      have_mark; float mark_sigma; uint32_t since_lock_s;
    /* grid / timing */
    int64_t  S, S_next; uint64_t sec_id; double d, rho; int adj_cur, adj_prev; int64_t pm_S; int pm_shift;
    float    pre[2 * SPS + 1];
    float    yb[SPS]; uint32_t ybn;      /* AM block fold for the timing tracker without phase code */
    /* current second accumulators */
    float    s0, s1, sR, sR2; int c0, c1, cR; uint8_t sec_ok;
    float    sig2, lr; int sig_n;        /* noise variance relative to the carrier, reduced level */
    float    ref_amp;
    /* phase code */
    int8_t   W[SPS]; int wlo, whi; uint32_t wn;
    float    pw[NLAG]; int lagc, lagw; float pm_ratio; int pm_good; int pm_n;
    float    pm_d;                       /* lag (fractional) of the peak, samples */
    uint32_t pm_pending;                 /* PM of the previous second still to be done */
    uint32_t pm_bad, pm_good_n;
    float    pm_a_learn; int pm_pol;     /* learned amplitude / polarity (0 = unknown) */
    slot_t   slot[NSLOT];
    /* frames */
    int      have_last, have_ref; int64_t last_utc_min, ref_utc_min; uint64_t last_k, ref_k;
    uint32_t fail_streak;
    uint8_t  prev_a1, prev_a2;           /* last confirmed minute: A1 / A2 hard bits (strong) */
    uint32_t n_tested, n_conf, n_failed;
    digi_lf_fix_t fix; int have_fix;
    float    pw_hist_ratio;
    uint32_t amp_low;
    uint8_t  prn[512];
};
typedef char dcf_fits[sizeof(struct dcf) <= sizeof(digi_dcf77_t) ? 1 : -1];
typedef char dcf_aligned[(sizeof(struct dcf) % 8) == 0 ? 1 : -1];

/* ----------------------------------------------------------------------------------------------- init */
int digi_dcf77_init(digi_dcf77_t *dd, const digi_lf_cfg_t *cfg)
{
    struct dcf *d = (struct dcf *)dd;
    uint32_t fs = cfg ? cfg->fs_in : 0;
    int t;
    if (!dd || !cfg) return DIGI_ERR_ARG;
    if (fs == 0) fs = 12000;
    if (fs != 12000 && fs != 8000) return DIGI_ERR_ARG;
    if (!lft_in_range(cfg->offset_hz, -4000.f, 4000.f)) return DIGI_ERR_ARG;       /* also NaN / inf */
    memset(d, 0, sizeof *d);
    d->cfg = *cfg; d->cfg.fs_in = fs;
    d->R = fs / 2000u;
    lft_fe_init(&d->fe, (double)cfg->offset_hz, fs, d->R);
    d->search_hz = cfg->search_hz > 0.f ? cfg->search_hz : 8.f;                     /* NaN -> default */
    if (!(d->search_hz <= 12.f)) d->search_hz = 12.f;
    digi_fft_init(&d->fft, FFTN, d->fft_tab);
    digi_dcf77_prn(d->prn);
    d->wlo = -1;
    for (t = 0; t < SPS; t++) {
        float s = ((float)t + 0.5f) / SPS - 0.2f;
        int c = (int)(s * 77500.0f / 120.0f);
        if (s >= 0 && c < 512) { d->W[t] = (int8_t)(1 - 2 * d->prn[c]); if (d->wlo < 0) d->wlo = t; d->whi = t; }
    }
    d->wn = (uint32_t)(d->whi - d->wlo + 1);
    d->lr = 0.15f; d->sig2 = 0.5f;
    d->lagw = LAGMAX; d->lagc = 0;
    return 0;
}

void digi_dcf77_feed(digi_dcf77_t *dd, const int16_t *iq, uint32_t npairs)
{
    struct dcf *d = (struct dcf *)dd;
    if (!d || !iq || !d->R) return;                     /* not initialised */
    lft_fe_feed(&d->fe, d->ring, RING, iq, npairs);
    d->fe.in_n += npairs;
}

void digi_dcf77_drop(digi_dcf77_t *dd, uint32_t npairs)
{
    struct dcf *d = (struct dcf *)dd;
    if (!d || !d->R || !npairs) return;
    if (npairs <= LFT_DROP_RESTART_S * d->cfg.fs_in) {
        /* zeros on the time line: the tracking loops coast through them (as through a ring overrun) */
        lft_fe_drop(&d->fe, d->ring, RING, npairs);
        d->fe.in_n += npairs;
    } else {
        /* a long outage: start again from the carrier search; the pair count, and with it the time stamps of
         * later fixes, goes on */
        digi_lf_cfg_t cfg = d->cfg;
        uint64_t in_n = d->fe.in_n + npairs;
        uint32_t ov = d->fe.overruns + 1u, nt = d->n_tested, nc = d->n_conf, nf = d->n_failed;
        digi_dcf77_init(dd, &cfg);
        d->fe.in_n = in_n; d->fe.overruns = ov; d->seen_overruns = ov;
        d->fe.wr = d->fe.rd = d->n = in_n / d->R;
        d->fe.cnt = (uint32_t)(in_n % d->R);
        d->S_next = (int64_t)d->n;
        d->n_tested = nt; d->n_conf = nc; d->n_failed = nf;
    }
}

/* ----------------------------------------------------------------------------------------------- calendar */
static int weekday_of(uint32_t days2000) { return (int)((days2000 + 5u) % 7u) + 1; }     /* Mon = 1 .. Sun = 7 */

/* EU summer time in force at UTC minute `um` (minutes since 2000)?  Last Sunday of March / October, 01:00 UTC */
static int eu_cest(int64_t um)
{
    int y, mo, dd, h, mi, s;
    uint32_t ds = (uint32_t)(um / 1440), m31, o31, wd;
    int64_t a, b;
    digi_lf_civil(ds * 86400u, &y, &mo, &dd, &h, &mi, &s);
    m31 = digi_lf_days2000(y, 3, 31); wd = (uint32_t)weekday_of(m31); m31 -= wd % 7u;
    o31 = digi_lf_days2000(y, 10, 31); wd = (uint32_t)weekday_of(o31); o31 -= wd % 7u;
    a = (int64_t)m31 * 1440 + 60; b = (int64_t)o31 * 1440 + 60;
    return um >= a && um < b;
}

static void put_bcd(uint8_t *x, int from, int n, int v)
{
    static const int w[8] = { 1, 2, 4, 8, 10, 20, 40, 80 };
    int k;
    for (k = n - 1; k >= 0; k--) { x[from + k] = (uint8_t)(v >= w[k]); if (x[from + k]) v -= w[k]; }
}

/* the 59 bits for the minute at utc_min; bits that are not time (1..16, 19) stay 0 and are not scored */
static void encode(int64_t um, int cest, uint8_t *x)
{
    int64_t lm = um + (cest ? 120 : 60);
    uint32_t days = (uint32_t)(lm / 1440);
    int y, mo, dd, h, mi, s, k, p, hr = (int)(lm % 1440) / 60, mn = (int)(lm % 1440) % 60;
    digi_lf_civil(days * 86400u, &y, &mo, &dd, &h, &mi, &s);
    memset(x, 0, 59);
    x[17] = (uint8_t)(cest ? 1 : 0); x[18] = (uint8_t)(cest ? 0 : 1); x[20] = 1;
    put_bcd(x, 21, 7, mn); put_bcd(x, 29, 6, hr); put_bcd(x, 36, 6, dd);
    { int wd = weekday_of(days); x[42] = (uint8_t)(wd & 1); x[43] = (uint8_t)((wd >> 1) & 1); x[44] = (uint8_t)((wd >> 2) & 1); }
    put_bcd(x, 45, 5, mo); put_bcd(x, 50, 8, y % 100);
    for (p = 0, k = 21; k < 28; k++) p ^= x[k];
    x[28] = (uint8_t)p;
    for (p = 0, k = 29; k < 35; k++) p ^= x[k];
    x[35] = (uint8_t)p;
    for (p = 0, k = 36; k < 58; k++) p ^= x[k];
    x[58] = (uint8_t)p;
}

static int bcd(const uint8_t *x, int from, int n, int *v)
{
    static const int w[8] = { 1, 2, 4, 8, 10, 20, 40, 80 };
    int s = 0, u = 0, k;
    for (k = 0; k < n; k++) s += x[from + k] ? w[k] : 0;
    for (k = 0; k < 4 && k < n; k++) u += x[from + k] << k;
    if (u > 9) return 0;
    *v = s;
    return 1;
}
static int parity_ok(const uint8_t *x, int from, int to)
{
    int s = 0, k;
    for (k = from; k <= to; k++) s ^= x[k];
    return s == 0;
}

typedef struct { int year, month, day, hour, minute, cest; int64_t utc_min; } frame_t;

/* check the 59 bits; 0 = invalid.  The two-digit year is 2000..2099 (weekday not used: it lost good minutes) */
static int check(const uint8_t *x, frame_t *f)
{
    int mi, hr, dy, mo, yr, wd, ds;
    int64_t days;
    if (x[0] != 0 || x[20] != 1) return 0;
    if (x[17] == x[18]) return 0;
    if (!parity_ok(x, 21, 28) || !parity_ok(x, 29, 35) || !parity_ok(x, 36, 58)) return 0;
    if (!bcd(x, 21, 7, &mi) || mi > 59) return 0;
    if (!bcd(x, 29, 6, &hr) || hr > 23) return 0;
    if (!bcd(x, 36, 6, &dy) || dy < 1 || dy > 31) return 0;
    wd = x[42] | x[43] << 1 | x[44] << 2; if (wd < 1 || wd > 7) return 0;
    if (!bcd(x, 45, 5, &mo) || mo < 1 || mo > 12) return 0;
    if (!bcd(x, 50, 8, &yr) || yr > 99) return 0;
    {   static const uint8_t dim[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        if (dy > dim[mo - 1]) return 0;
        if (mo == 2 && dy == 29 && !((yr % 4 == 0) && yr != 0 ? 1 : yr == 0)) return 0; }   /* 2000 is a leap year, 2100 is out of range */
    ds = (int)digi_lf_days2000(2000 + yr, mo, dy);
    days = ds;
    f->minute = mi; f->hour = hr; f->day = dy; f->month = mo; f->year = 2000 + yr; f->cest = x[17];
    f->utc_min = days * 1440 + hr * 60 + mi - (f->cest ? 120 : 60);
    if (f->utc_min < 0) return 0;
    return 1;
}

/* ----------------------------------------------------------------------------------------------- numeric helpers */
static float cn0_db(const struct dcf *d)
{
    float s2 = d->sig2;
    if (d->sig_n < 5 || s2 <= 1e-9f) return 0.f;
    return 10.0f * dm_log10f((float)SPS / (2.0f * s2));
}

/* parabolic peak position (-0.5..0.5) of three values, y1 the largest */
static float parab(float y0, float y1, float y2)
{
    float den = y0 - 2.0f * y1 + y2;
    if (den >= -1e-20f) return 0.f;
    {   float p = 0.5f * (y0 - y2) / den;
        return p > 0.5f ? 0.5f : (p < -0.5f ? -0.5f : p); }
}

/* ----------------------------------------------------------------------------------------------- carrier search */
static void start_track(struct dcf *d, float f)
{
    d->tstate = ST_TRACK; d->fh = f; d->thc = 0.0;
    d->ti = d->tq = 0.f; d->tcnt = 0; d->err_avg = 0.25f; d->lock_upd = 0; d->lost_upd = 0; d->trk_upd = 0;
    d->amp_n = 0; d->amp = 0.f; d->since_lock_s = 0; d->fold_on = 0; d->have_mark = 0;
    d->sig_n = 0; d->sig2 = 0.5f; d->have_fix = d->have_fix;      /* (the last fix stays available) */
    memset(d->yf, 0, sizeof d->yf); d->yw = 0.f; d->fsec = 0;
    memset(d->slot, 0, sizeof d->slot); d->pm_good = 0; d->pm_n = 0; d->pm_pending = 0;
    d->lagw = LAGMAX; d->lagc = 0; memset(d->pw, 0, sizeof d->pw);
    d->have_last = d->have_ref = 0; d->fail_streak = 0;
}

static void search_frame(struct dcf *d)
{
    int k, kb = 1000, kmax = (int)(d->search_hz * FFTN / 50.0f) + 1;
    float pk = 0.f, sum = 0.f, thr;
    int cnt = 0;
    static const float thrs[5] = { 0.f, 16.f, 8.f, 6.f, 5.f };
    for (k = 0; k < FFTN; k++) {                       /* Hann window, FFT */
        float w = 0.5f - 0.5f * dm_cosf(DM_2PI * (float)k / FFTN);
        d->fbuf[2 * k] = d->z50[2 * k] * w; d->fbuf[2 * k + 1] = d->z50[2 * k + 1] * w;
    }
    d->fft.tab = d->fft_tab;
    digi_fft(&d->fft, d->fbuf);
    for (k = 0; k < FFTN; k++) d->spec[k] += d->fbuf[2 * k] * d->fbuf[2 * k] + d->fbuf[2 * k + 1] * d->fbuf[2 * k + 1];
    d->nfr++;
    for (k = -kmax; k <= kmax; k++) {
        float p = d->spec[(k + FFTN) & (FFTN - 1)], f = (float)k * 50.0f / FFTN;
        if (d->excl_n && dm_fabsf(f - d->excl_f) < 1.2f) continue;
        sum += p; cnt++;
        if (p > pk) { pk = p; kb = k; }
    }
    if (kb == 1000 || cnt < 8) return;
    {   float f, pm = d->spec[(kb - 1 + FFTN) & (FFTN - 1)], pp = d->spec[(kb + 1 + FFTN) & (FFTN - 1)], noise;
        int excl_cnt = 0, j;
        float exs = 0.f;
        for (j = -3; j <= 3; j++) { int kk = kb + j; if (kk >= -kmax && kk <= kmax) { exs += d->spec[(kk + FFTN) & (FFTN - 1)]; excl_cnt++; } }
        if (cnt - excl_cnt < 4) return;
        noise = (sum - exs) / (float)(cnt - excl_cnt);
        thr = thrs[d->nfr > 4 ? 4 : d->nfr];
        if (pk > thr * noise && kb > -kmax && kb < kmax) {
            float dl = parab(dm_sqrtf(pm), dm_sqrtf(pk), dm_sqrtf(pp));
            f = ((float)kb + dl) * 50.0f / FFTN;
            start_track(d, f);
            memset(d->spec, 0, sizeof d->spec); d->nfr = 0;
            return;
        }
    }
    if (d->nfr >= 4) { memset(d->spec, 0, sizeof d->spec); d->nfr = 0; }
}

/* ----------------------------------------------------------------------------------------------- minute decode */
typedef struct { float z[59]; float zam[59], zpm[59]; int pm_used; int agree; float weakest; } soft_t;

static float fit(const float *z, const uint8_t *x)
{
    float s = 0; int k;
    for (k = 17; k < 59; k++) if (k != 19) s += x[k] ? -z[k] : z[k];
    return s;
}

static int on_grid(uint64_t k, uint64_t k0, int64_t *el)
{
    int64_t dk = (int64_t)(k - k0), e = (dk + 30) / 60, r = dk - e * 60;
    *el = e;
    return r == 0 && dk > 0;
}

static void make_fix(struct dcf *d, int64_t utc_min, const frame_t *fr, int status, int leap2, const soft_t *sf, int a1, int a2)
{
    digi_lf_fix_t *f = &d->fix;
    int64_t Sn = d->S + (leap2 ? SPS : 0);
    double c = ((double)Sn + d->d) * (double)d->R - 0.5;
    int64_t ci = (int64_t)(c + 0.5);
    float cn = cn0_db(d);
    memset(f, 0, sizeof *f);
    f->utc_s = (uint32_t)(utc_min * 60);
    f->sample = (uint64_t)ci; f->frac = (float)(c - (double)ci);
    f->flags = (uint8_t)((fr->cest ? DIGI_LF_DST : 0) | (a2 ? DIGI_LF_LEAP_ANN : 0) | (a1 ? DIGI_LF_ZONE_ANN : 0) |
                         (d->pm_good ? DIGI_LF_PM_TIMING : 0) | (status == FIX_PRED ? DIGI_LF_PREDICTED : 0));
    f->tz_hours = (int8_t)(fr->cest ? 2 : 1);
    f->freq_err_hz = (float)d->fh; f->cn0_dbhz = cn;
    f->confirmed = (uint8_t)(status == FIX_CONF || status == FIX_PRED);
    f->am_ok = f->pm_ok = 0; f->agree = 255;
    if (sf) {
        int k, nb = 0, ag = 0;
        for (k = 20; k < 59; k++) if (sf->zpm[k] != 0.f) { nb++; if ((sf->zam[k] < 0) == (sf->zpm[k] < 0)) ag++; }
        if (nb) f->agree = (uint8_t)(100 * ag / nb);
        f->am_ok = (uint8_t)sf->pm_used ^ 1u; f->pm_ok = (uint8_t)sf->pm_used;
    }
    if (d->pm_good) { float r = d->pm_ratio; f->accuracy_us = 60.0f + 1500.0f / (r > 1.f ? r : 1.f); }
    else f->accuracy_us = 1500.0f + 4000.0f / (1.0f + 0.05f * cn);
    {   int q = 30 + (f->confirmed ? 20 : 0) + (d->pm_good ? 15 : 0);
        float e = cn - 15.0f; if (e < 0) e = 0; if (e > 35.f) e = 35.f;
        q += (int)e; if (q > 100) q = 100; f->quality = (int16_t)q; }
    d->have_fix = 1;
}

static void deliver(struct dcf *d, const frame_t *fr)
{
    digi_lf_fix_t *f = &d->fix;
    digi_result_t r;
    if (!f->confirmed && !(d->cfg.flags & DIGI_LF_FIX_UNCONFIRMED)) return;
    if (d->cfg.on_fix) d->cfg.on_fix(d->cfg.fix_user, f);
    if (d->cfg.on_result) {
        memset(&r, 0, sizeof r);
        r.mode = DIGI_DCF77; r.flags = f->flags; r.quality = f->quality;
        lft_zone_text(r.text, f->utc_s, fr->cest ? "CEST" : "CET");
        r.snr_db = f->cn0_dbhz - 34.0f; r.freq_hz = d->cfg.offset_hz + f->freq_err_hz;
        r.aux = (int32_t)f->utc_s;
        d->cfg.on_result(d->cfg.user, &r);
    }
}

/* try the last 60 seconds as a minute; k = id of the supposed marker second (the second just completed) */
static void hypothesis(struct dcf *d, uint64_t k)
{
    soft_t sf;
    uint8_t x[59], y[59];
    float r[59], zz[59];
    frame_t fr;
    int s, g, ok, status = FIX_NONE, leap2 = 0, a1 = 0, a2 = 0;
    int pm_ok_flag = 0;
    uint8_t h1, h2;
    int64_t el = 0;
    int ongrid = 0;
    float depth_sum = 0, dk, zmark = 0, zS = 0, S_known = 0, pol, a_pm;
    float cn_sig2 = 0, sig_cn;
    if (d->have_ref) {
        ongrid = on_grid(k, d->ref_k, &el);
        if (!ongrid) return;
    }
    {   int bad = 0;                                   /* a few erased seconds (stream gaps, fades) are repaired by the parity */
        for (s = 0; s < 60; s++) { const slot_t *sl = &d->slot[(k - 59 + (uint64_t)s) % NSLOT]; if (!sl->valid) { bad++; if (s == 59) return; } }
        if (bad > 4) return;
    }
    memset(&sf, 0, sizeof sf);
    /* sync evidence: dip depth of the marker second against the others */
    {   int nv = 0;
        for (s = 0; s < 59; s++) { const slot_t *sl = &d->slot[(k - 59 + (uint64_t)s) % NSLOT]; if (sl->valid) { depth_sum += 1.0f - sl->a0; nv++; } }
        depth_sum /= (float)(nv ? nv : 1); }
    dk = 1.0f - d->slot[k % NSLOT].a0;
    {   float nz = d->slot[k % NSLOT].nz; if (nz < 1e-6f) nz = 1e-6f;
        float sd = dm_sqrtf(nz / 160.0f * 1.02f + 1e-9f);
        zmark = depth_sum > 0.4f ? (depth_sum - dk) / sd : 0.f; }
    /* phase code: polarity / amplitude from the known seconds 0..14 (0..9 inverted, 10..14 not) */
    {   float nzm = 0;
        for (s = 0; s < 59; s++) { const slot_t *sl = &d->slot[(k - 59 + (uint64_t)s) % NSLOT]; nzm += sl->nz; }
        nzm /= 59.0f;                                   /* (erased seconds count as 0: slightly low) */
        cn_sig2 = nzm / (float)d->wn; if (cn_sig2 < 1e-12f) cn_sig2 = 1e-12f;
        sig_cn = dm_sqrtf(cn_sig2);
    }
    for (s = 0; s < 15; s++) {
        const slot_t *sl = &d->slot[(k - 59 + (uint64_t)s) % NSLOT];
        if (!sl->pmv) { S_known = 0; break; }
        S_known += s < 10 ? -sl->cn : sl->cn;
    }
    {   /* significance relative to the rms of the per-second correlation over the minute (data bits make it random) */
        float ms = 0; int kk;
        for (kk = 0; kk < 59; kk++) { float c = d->slot[(k - 59 + (uint64_t)kk) % NSLOT].cn; ms += c * c; }
        ms = dm_sqrtf(ms / 59.0f + 1e-20f);
        zS = dm_fabsf(S_known) / (ms * 3.873f);
        (void)sig_cn;
    }
    pol = S_known > 0 ? 1.f : -1.f;
    a_pm = dm_fabsf(S_known) / 15.0f;
    if (d->pm_pol && zS < 3.3f) { pol = (float)d->pm_pol; a_pm = d->pm_a_learn; }
    if (!(d->cfg.flags & DIGI_LF_NO_PM) && d->pm_good && (zS > 3.3f || d->pm_pol)) pm_ok_flag = 1;
    if (!d->have_ref) {
        int mk = (d->cfg.flags & DIGI_LF_NO_AM) ? 0 : (zmark > 3.5f);
        int pm = (pm_ok_flag && zS > 3.3f);
        if (!mk && !pm) return;
    }
    d->n_tested++;
    for (s = 0; s < 59; s++) {
        const slot_t *sl = &d->slot[(k - 59 + (uint64_t)s) % NSLOT];
        float s2 = sl->nz / 160.0f, za = 0.f, zp = 0.f;
        if (!sl->valid) { sf.zam[s] = sf.zpm[s] = sf.z[s] = 0.f; continue; }      /* erased second */
        if (s2 < 1e-9f) s2 = 1e-9f;
        if (!(d->cfg.flags & DIGI_LF_NO_AM)) za = ((sl->a1 - d->lr) * (sl->a1 - d->lr) - (sl->a1 - 1.f) * (sl->a1 - 1.f)) / (2.f * s2);
        if (pm_ok_flag && sl->pmv && s >= 15) zp = 2.f * a_pm * pol * sl->cn / (sl->nz / (float)d->wn);
        sf.zam[s] = za; sf.zpm[s] = zp; sf.z[s] = za + zp;
    }
    sf.pm_used = pm_ok_flag;
    for (s = 0; s < 59; s++) { x[s] = sf.z[s] < 0 ? 1 : 0; r[s] = dm_fabsf(sf.z[s]); zz[s] = sf.z[s]; }
    /* seconds 0 .. 19 carry no scored time: bit 0 is 0, bit 20 is 1 (the rule), 17/18 the zone (scored through the code) */
    {   /* erased seconds: at most one per parity group (its value follows from the parity); otherwise no decision */
        static const int grp0[3][2] = { { 21, 28 }, { 29, 35 }, { 36, 58 } };
        int gi;
        for (gi = 0; gi < 3; gi++) {
            int ne = 0, kk;
            for (kk = grp0[gi][0]; kk <= grp0[gi][1]; kk++) if (!d->slot[(k - 59 + (uint64_t)kk) % NSLOT].valid) ne++;
            if (ne > 1) return;
        }
    }
    ok = check(x, &fr);
    if (!ok) {
        static const int grp[3][2] = { { 21, 28 }, { 29, 35 }, { 36, 58 } };
        uint8_t xr[59];
        memcpy(xr, x, 59);
        for (g = 0; g < 3; g++) {
            int w = grp[g][0], kk;
            if (parity_ok(xr, grp[g][0], grp[g][1])) continue;
            for (kk = grp[g][0]; kk <= grp[g][1]; kk++) if (r[kk] < r[w]) w = kk;
            xr[w] ^= 1; r[w] = 0;
        }
        /* bit 0 = 0 and bit 20 = 1 are known: force them (they are not parity protected) */
        xr[0] = 0; xr[20] = 1;
        ok = check(xr, &fr);
        if (ok) memcpy(x, xr, 59);
    }
    /* flags from the single bits 16 (A1) and 19 (A2): strong in this minute (|z| > 3) */
    h1 = (uint8_t)(sf.z[16] < -3.f); h2 = (uint8_t)(sf.z[19] < -3.f);
    a1 = h1 && d->prev_a1; a2 = h2 && d->prev_a2;
    if (d->have_ref) {
        int64_t te = d->ref_utc_min + el;
        float sc[5], other; int dd;
        for (dd = -2; dd <= 2; dd++) { encode(te + dd, eu_cest(te + dd), y); sc[dd + 2] = fit(zz, y); }
        other = sc[0];
        for (dd = 1; dd < 5; dd++) if (dd != 2 && sc[dd] > other) other = sc[dd];
        float tot = 0.f; int kk;
        for (kk = 17; kk < 59; kk++) if (kk != 19) tot += dm_fabsf(zz[kk]);
        if (ok && fr.utc_min == te) status = FIX_CONF;
        else if (sc[2] > 20.0f && sc[2] - other > 10.0f && sc[2] > 0.5f * tot && sc[2] - other > 0.25f * tot) {
            int cest = eu_cest(te), y2, mo, dd2, h, mi, s2;
            int64_t lm = te + (cest ? 120 : 60);
            digi_lf_civil((uint32_t)(lm / 1440) * 86400u, &y2, &mo, &dd2, &h, &mi, &s2);
            fr.year = y2; fr.month = mo; fr.day = dd2; fr.hour = (int)(lm % 1440) / 60; fr.minute = (int)(lm % 1440) % 60;
            fr.cest = cest; fr.utc_min = te; status = FIX_PRED;
        } else status = ok ? FIX_UNCONF : FIX_FAILED;
        if (status == FIX_CONF || status == FIX_PRED) {
            d->ref_utc_min = te; d->fail_streak = 0;
            /* a leap second ends the minute just decoded (announced: A2, and the minute described is 00:00 UTC on the 1st):
               its second 59 is an ordinary bit second, 60 is the marker, so the new minute begins one second later */
            if (sf.z[19] < -3.f && te % 1440 == 0) {
                int y2, mo, dd2, h, mi, s2;
                digi_lf_civil((uint32_t)(te / 1440) * 86400u, &y2, &mo, &dd2, &h, &mi, &s2);
                if (dd2 == 1) leap2 = 1;
            }
            d->ref_k = k + (uint64_t)leap2;
        } else if (++d->fail_streak >= 6) { d->have_ref = 0; d->have_last = 0; }
        if (ok) { d->last_utc_min = fr.utc_min; d->last_k = k; d->have_last = 1; }
    } else {
        if (!ok) { d->n_failed++; return; }
        status = FIX_UNCONF;
        if (d->have_last && on_grid(k, d->last_k, &el) && fr.utc_min == d->last_utc_min + el) {
            status = FIX_CONF; d->have_ref = 1; d->ref_utc_min = fr.utc_min; d->ref_k = k; d->fail_streak = 0;
        }
        d->last_utc_min = fr.utc_min; d->last_k = k; d->have_last = 1;
    }
    if (status == FIX_FAILED || status == FIX_NONE) { d->n_failed++; return; }
    d->prev_a1 = h1; d->prev_a2 = h2;
    if (status == FIX_CONF || status == FIX_PRED) {
        d->n_conf++;
        if (zS > 3.3f && pm_ok_flag) { d->pm_pol = pol > 0 ? 1 : -1; d->pm_a_learn = d->pm_a_learn > 0 ? 0.8f * d->pm_a_learn + 0.2f * a_pm : a_pm; }
    }
    make_fix(d, fr.utc_min, &fr, status, leap2, &sf, a1, a2);
    deliver(d, &fr);
}

/* ----------------------------------------------------------------------------------------------- per second */
static void second_end(struct dcf *d)
{
    slot_t *sl = &d->slot[d->sec_id % NSLOT];
    memset(sl, 0, sizeof *sl);
    if (d->sec_ok && d->c0 > 100 && d->c1 > 100 && d->cR > 600) {
        float R = d->sR / (float)d->cR;
        if (R > 1e-6f) {
            float inv = 1.0f / R, var = (d->sR2 / (float)d->cR - R * R) * inv * inv;
            if (var < 1e-8f) var = 1e-8f;
            sl->a0 = d->s0 / (float)d->c0 * inv; sl->a1 = d->s1 / (float)d->c1 * inv;
            sl->nz = var; sl->ref = R; sl->S = d->S; sl->dres = (float)d->d; sl->valid = 1;
            if (d->sig_n < 8) { d->sig2 = d->sig_n ? d->sig2 + (var - d->sig2) / (float)(d->sig_n + 1) : var; d->sig_n++; }
            else d->sig2 += 0.03f * (var - d->sig2);
            if (sl->a0 < 0.6f) d->lr += 0.03f * (sl->a0 - d->lr);
            if (d->lr < 0.0f) d->lr = 0.0f;
            if (d->lr > 0.5f) d->lr = 0.5f;
        }
    }
    d->s0 = d->s1 = d->sR = d->sR2 = 0.f; d->c0 = d->c1 = d->cR = 0; d->sec_ok = 1;
}

/* AM block fold (10 s) -> timing measurement without the phase code: lags -16..16 around the grid */
static float cumsum(const float *y, float *pre)         /* doubled prefix sums of a circular array of SPS */
{
    int j;
    pre[0] = 0.f;
    for (j = 0; j < 2 * SPS; j++) pre[j + 1] = pre[j] + y[j >= SPS ? j - SPS : j];
    return pre[SPS];
}
static float tmpl_corr(const float *pre, int l)         /* dip template, zero mean: -1 (0..100 ms), -0.5 (..200 ms), +0.1875 */
{
    int a = ((l % SPS) + SPS) % SPS;
    float s1 = pre[a + 200] - pre[a], s2 = pre[a + 400] - pre[a + 200], rest = pre[a + SPS] - pre[a + 400];
    return -s1 - 0.5f * s2 + 0.1875f * rest;
}

static void am_block(struct dcf *d)
{
    int l, lb = 0; float cb = -1e30f, c[33];
    float tot = cumsum(d->yb, d->pre);
    for (l = -16; l <= 16; l++) { c[l + 16] = tmpl_corr(d->pre, l); if (c[l + 16] > cb) { cb = c[l + 16]; lb = l; } }
    if (lb > -16 && lb < 16 && tot > 0.f) {
        float mean = tot / (float)SPS;
        int a0 = ((lb + 10) % SPS + SPS) % SPS;
        float dip = (d->pre[a0 + 180] - d->pre[a0]) / 180.0f;
        if (mean - dip > 0.4f * mean) {
            float meas = (float)lb + parab(c[lb + 15], c[lb + 16], c[lb + 17]);
            d->d += 0.4 * ((double)meas - d->d);
        }
    }
    memset(d->yb, 0, sizeof d->yb); d->ybn = 0;
}

/* phase code of the second whose grid slot started at pm_S (its samples are all in the q ring now) */
static void pm_second(struct dcf *d)
{
    slot_t *sl = &d->slot[(d->sec_id - 1) % NSLOT];
    int l, j, jb = 0, w = d->lagw, sh = d->pm_shift;
    float ref = sl->ref, cl[NLAG], best = 0.f, nzr, ratio, noise_mean;
    if (sh) {                                            /* the grid moved by sh samples: lags relative to it move by -sh */
        float t[NLAG]; memset(t, 0, sizeof t);
        for (j = 0; j < NLAG; j++) { int k = j + sh; if (k >= 0 && k < NLAG) t[j] = d->pw[k]; }
        memcpy(d->pw, t, sizeof t);
    }
    if (!sl->valid || ref <= 1e-6f || d->sig_n < 5) { return; }
    for (l = -w; l <= w; l++) {
        const float *q = d->qr;
        int64_t base = d->pm_S + l + d->wlo;
        float acc = 0.f; int t;
        for (t = 0; t < (int)d->wn; t++) acc += (float)d->W[d->wlo + t] * q[(uint32_t)(base + t) & (QN - 1)];
        cl[l + LAGMAX] = acc / (ref * (float)d->wn);
    }
    for (j = LAGMAX - w; j <= LAGMAX + w; j++) d->pw[j] = 0.9f * d->pw[j] + cl[j] * cl[j];
    for (j = LAGMAX - w; j <= LAGMAX + w; j++) if (d->pw[j] > best) { best = d->pw[j]; jb = j; }
    nzr = d->sig2 / (float)d->wn;
    ratio = 0.1f * best / nzr;
    noise_mean = nzr;
    (void)noise_mean;
    d->pm_ratio = ratio;
    if (!d->pm_good) { if (ratio > 2.6f && jb > LAGMAX - w && jb < LAGMAX + w) { if (++d->pm_good_n >= 3) { d->pm_good = 1; d->pm_bad = 0; } } else d->pm_good_n = 0; }
    else {
        if (ratio < 1.8f) { if (++d->pm_bad > 20) { d->pm_good = 0; d->pm_good_n = 0; d->lagw = LAGMAX; memset(d->pw, 0, sizeof d->pw); } }
        else d->pm_bad = 0;
    }
    if (jb > 0 && jb < NLAG - 1) {
        float fr = parab(d->pw[jb - 1], d->pw[jb], d->pw[jb + 1]);
        d->pm_d = (float)(jb - LAGMAX) + fr;
    } else d->pm_d = (float)(jb - LAGMAX);
    {   int lc = (int)(d->pm_d >= 0 ? d->pm_d + 0.5f : d->pm_d - 0.5f);
        if (lc < -w) lc = -w;
        if (lc > w) lc = w;
        sl->cn = cl[lc + LAGMAX]; sl->pmv = 1; }
    if (d->pm_good) {
        double meas = (double)d->pm_d - (double)d->adj_cur + d->rho, r;
        r = meas - d->d;
        d->d += 0.5 * r; d->rho += 0.02 * r;
        if (d->rho > 0.2) d->rho = 0.2;
        if (d->rho < -0.2) d->rho = -0.2;
        if (d->lagw == LAGMAX && d->pm_good_n >= 3 && ratio > 3.5f) { if (++d->pm_n > 15) { d->lagw = 3; d->pm_n = 0; } }
    }
}

static void wrap(struct dcf *d)                 /* the sample n == S_next begins the next second */
{
    int adj = 0;
    double dp;
    second_end(d);
    d->sec_id++;
    d->pm_pending = 1;
    d->pm_S = d->S;                             /* PM of the second that just ended */
    d->pm_shift = d->adj_cur;                   /* its grid slip relative to the one before */
    d->adj_prev = d->adj_cur;
    d->S = d->S_next;
    dp = d->d + d->rho;
    if (dp > 0.5) adj = 1; else if (dp < -0.5) adj = -1;
    d->d = dp - adj;
    d->S_next = d->S + SPS + adj;
    d->adj_cur = adj;
    d->sec_ok = 1;
}

static int fold_search(struct dcf *d)
{
    int l, lb = 0, cnt = 0, j;
    float cb = -1e30f, sum = 0.f, sq = 0.f, tot, mean, sd, z, dip;
    tot = cumsum(d->yf, d->pre);
    for (l = 0; l < SPS; l++) { float c = tmpl_corr(d->pre, l); d->yb[l] = c; if (c > cb) { cb = c; lb = l; } }
    for (l = 0; l < SPS; l++) {
        int dl = l - lb; if (dl < 0) dl = -dl; if (dl > SPS / 2) dl = SPS - dl;
        if (dl > 420) { sum += d->yb[l]; sq += d->yb[l] * d->yb[l]; cnt++; }
    }
    memset(d->yb, 0, sizeof d->yb);
    if (cnt < 100 || tot <= 0.f) return 0;
    mean = sum / (float)cnt; sd = dm_sqrtf(sq / (float)cnt - mean * mean + 1e-30f);
    z = (cb - mean) / sd;
    j = (lb + 10) % SPS;
    dip = (d->pre[j + 180] - d->pre[j]) / 180.0f;
    d->mark_sigma = z;
    if (z > 7.0f && dip < 0.65f * tot / (float)SPS) {
        /* sub-sample position from the three correlation values around the peak */
        float cm = tmpl_corr(d->pre, lb - 1), c0 = cb, cp = tmpl_corr(d->pre, lb + 1), Lt;
        int Li, m;
        Lt = (float)lb + parab(cm, c0, cp);
        Li = dm_iround(Lt);
        /* first occurrence of this mark after the current sample */
        m = (int)((d->n - (uint64_t)d->n0 + 2000u) / SPS);
        d->S_next = d->n0 + (int64_t)m * SPS + Li;
        while (d->S_next <= (int64_t)d->n + 2) d->S_next += SPS;
        d->S = d->S_next - SPS; d->d = (double)Lt - (double)Li; d->rho = 0; d->adj_cur = d->adj_prev = 0;
        d->sec_id = 1000; d->have_mark = 1; d->pm_pending = 0;
        d->s0 = d->s1 = d->sR = d->sR2 = 0.f; d->c0 = d->c1 = d->cR = 0; d->sec_ok = 0;
        memset(d->yb, 0, sizeof d->yb); d->ybn = 0;
        return 1;
    }
    return 0;
}

/* ----------------------------------------------------------------------------------------------- per sample */
static void lose_carrier(struct dcf *d, int exclude)
{
    if (exclude) { d->excl_f = (float)d->fh; d->excl_n = 1; }
    d->tstate = ST_SEARCH; d->bxr = d->bxi = 0.f; d->bxc = 0; d->z50n = 0;
    memset(d->spec, 0, sizeof d->spec); d->nfr = 0;
    d->have_mark = 0; d->fold_on = 0; d->pm_good = 0;
}

static void sample(struct dcf *d, float re, float im)
{
    uint64_t n = d->n++;
    float cs, sn, i, q;
    int gap = (re == 0.f && im == 0.f), usable;
    if (d->tstate == ST_SEARCH) {
        d->bxr += re; d->bxi += im;
        if (++d->bxc == 40) {
            d->z50[2 * d->z50n] = d->bxr * (1.0f / 40.0f); d->z50[2 * d->z50n + 1] = d->bxi * (1.0f / 40.0f);
            d->bxr = d->bxi = 0.f; d->bxc = 0;
            if (++d->z50n == FFTN) { search_frame(d); d->z50n = 0; }
        }
        return;
    }
    /* derotate */
    {   double th = d->thc - (double)(int64_t)d->thc;
        if (th < 0) th += 1.0;
        dm_sincos_u32((uint32_t)(th * 4294967040.0), &sn, &cs);
        i = re * cs + im * sn; q = im * cs - re * sn;
        d->thc += d->fh * (1.0 / SPS); }
    d->qr[n & (QN - 1)] = q;
    d->ti += i; d->tq += q;
    if (++d->tcnt == 40) {
        if (d->ti != 0.f || d->tq != 0.f) {        /* (an all-zero stretch is a gap in the stream: no update) */
            float e = dm_atan2f(d->tq, d->ti) * (1.0f / DM_2PI), bn = d->trk_upd < 500 ? 2.0f : 0.8f;
            double wn = (double)bn / 0.53, T = 0.02;
            d->fh += wn * wn * T * e;
            d->thc += 2.0 * 0.7071 * wn * e * T;
            d->err_avg += 0.02f * (dm_fabsf(e) - d->err_avg);
            d->trk_upd++;
            if (d->err_avg < 0.12f) { d->lost_upd = 0; if (d->trk_upd >= 200) d->lock_upd++; }
            else if (d->err_avg > 0.2f) { d->lost_upd++; d->lock_upd = 0; }
            if (d->trk_upd % 50 == 0 && d->lock_upd) d->since_lock_s++;
            if (d->lost_upd > 500) { lose_carrier(d, 0); return; }
            if (!d->have_mark && d->since_lock_s > 150) { lose_carrier(d, 1); return; }
        }
        d->tcnt = 0; d->ti = d->tq = 0.f;
    }
    if (!gap) {
        if (d->amp_n < 4000) { d->amp_n++; d->amp += (i - d->amp) / (float)d->amp_n; }
        else d->amp += (i - d->amp) * (1.0f / 4000.0f);
    }
    usable = !gap && d->lock_upd > 25 && d->amp_n >= 4000 && d->amp > 0.f;
    if (!d->have_mark) {
        if (!usable) return;
        {   float y = i / d->amp;
            if (!d->fold_on) { d->fold_on = 1; d->n0 = (int64_t)n; d->fsec = 0; memset(d->yf, 0, sizeof d->yf); }
            {   uint32_t b = (uint32_t)((int64_t)n - d->n0) % SPS;
                d->yf[b] += y;
                if (b == SPS - 1) {
                    uint32_t k;
                    d->fsec++;
                    if (d->fsec >= 3 && (d->fsec & 1)) fold_search(d);
                    for (k = 0; k < SPS; k++) d->yf[k] *= 0.92f;
                } } }
        return;
    }
    /* second marks known: AM windows, block fold, PM trigger */
    {   int64_t pp = (int64_t)n - d->S;
        if (!usable) d->sec_ok = 0;
        else {
            float y = i / d->amp;
            if (pp >= 20 && pp < 180) { d->s0 += i; d->c0++; }
            else if (pp >= 220 && pp < 380) { d->s1 += i; d->c1++; }
            else if (pp >= 600 && pp < 1800) { d->sR += i; d->sR2 += i * i; d->cR++; }
            if (pp >= 0 && pp < SPS) d->yb[pp] += y;
        }
        if ((int64_t)n == d->S_next - 1) {                /* last sample of the second */
            if (++d->ybn >= 10) { if (!d->pm_good) am_block(d); else memset(d->yb, 0, sizeof d->yb); d->ybn = 0; }
        }
        if (pp == 64 && d->pm_pending) {
            d->pm_pending = 0;
            if (!(d->cfg.flags & DIGI_LF_NO_PM)) pm_second(d);
            hypothesis(d, d->sec_id - 1);
        }
    }
    if ((int64_t)n + 1 == d->S_next) wrap(d);
}

/* ----------------------------------------------------------------------------------------------- step / API */
int digi_dcf77_step(digi_dcf77_t *dd, uint32_t budget)
{
    struct dcf *d = (struct dcf *)dd;
    uint32_t left = (budget ? budget : 1u) * 500u;
    if (d->fe.overruns != d->seen_overruns) {          /* the caller was too slow: the lost samples are treated as a gap (zeros) */
        d->seen_overruns = d->fe.overruns;
        if (d->fe.rd > d->n && d->fe.rd - d->n > 10u * SPS) { d->err_avg = 0.25f; d->lock_upd = 0; }
    }
    while (left && d->n < d->fe.wr) {
        uint32_t k;
        if (d->n < d->fe.rd) { sample(d, 0.f, 0.f); left--; continue; }
        k = (uint32_t)(d->n & (RING - 1));
        sample(d, d->ring[2 * k], d->ring[2 * k + 1]);
        left--;
    }
    d->fe.rd = d->n;
    return d->n < d->fe.wr ? DIGI_BUSY : DIGI_IDLE;
}

int digi_dcf77_get_fix(const digi_dcf77_t *dd, digi_lf_fix_t *fix)
{
    const struct dcf *d = (const struct dcf *)dd;
    if (!d->have_fix || !d->fix.confirmed) return 0;
    *fix = d->fix;
    return 1;
}

void digi_dcf77_stats(const digi_dcf77_t *dd, digi_lf_stats_t *s)
{
    const struct dcf *d = (const struct dcf *)dd;
    memset(s, 0, sizeof *s);
    s->in_pairs = d->fe.in_n; s->overruns = d->fe.overruns;
    s->minutes = d->n_tested; s->confirmed = d->n_conf; s->failed = d->n_failed;
    s->cn0_dbhz = cn0_db(d); s->freq_err_hz = (float)d->fh;
    s->mark_sigma = d->mark_sigma; s->pm_sigma = d->pm_ratio;
    s->state = d->tstate == ST_SEARCH ? 0 : (!d->have_mark ? 1 : (d->have_ref ? 4 : (d->have_last ? 3 : 2)));
}
