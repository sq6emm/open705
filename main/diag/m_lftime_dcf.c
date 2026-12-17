/* open705 module m_lftime - DCF77 decoder, see m_lftime_dcf.h and main/diag/M_LFTIME.md section 5.
 * Integer arithmetic only (the image is soft-float, no libm). Portable: no firmware headers. */
#include <string.h>
#include "m_lftime_dcf.h"

extern const int16_t ecz_SIN1024[1024];     /* m_lftime_sintab.c: sin(2 pi i / 1024), Q15 */

/* ------------------------------------------------------------------ small integer helpers */
static uint32_t isqrt64(uint64_t v)
{
    uint64_t r = 0, b = (uint64_t)1 << 62;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return (uint32_t)r;
}

static int32_t log2_q8(uint64_t v)
{
    static const uint16_t lg[17] = { 0, 22, 44, 63, 82, 100, 118, 134, 150, 165, 179, 193, 207, 220, 232, 244, 256 };
    int e = 63;
    uint64_t m;
    uint32_t i, f;
    if (!v) return 0;
    while (!(v >> e)) e--;
    m = e >= 12 ? v >> (e - 12) : v << (12 - e);
    i = (uint32_t)(m >> 8) & 15; f = (uint32_t)m & 0xFF;
    return e * 256 + lg[i] + (((int32_t)(lg[i + 1] - lg[i]) * (int32_t)f) >> 8);
}

int lft_db10(uint64_t num, uint64_t den)
{
    if (!num) return -99;
    if (!den) return 99;
    return (log2_q8(num) - log2_q8(den)) * 301 / 25600;
}

/* ------------------------------------------------------------------ the minute */
static const uint8_t DIM[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
static int leap_year(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static uint32_t days2000(int y, int mo, int d)      /* days from 2000-01-01 to y-mo-d */
{
    uint32_t n = 0;
    int i;
    for (i = 2000; i < y; i++) n += leap_year(i) ? 366u : 365u;
    for (i = 1; i < mo; i++) n += DIM[i - 1] + (i == 2 && leap_year(y) ? 1u : 0u);
    return n + (uint32_t)(d - 1);
}
static int bcd(const uint8_t *b, int first, int n)
{
    static const uint8_t w[8] = { 1, 2, 4, 8, 10, 20, 40, 80 };
    int k, s = 0;
    for (k = 0; k < n; k++) if (b[first + k]) s += w[k];
    return s;
}
static int digit(const uint8_t *b, int first, int n)        /* one BCD digit, weights 1 2 4 8 */
{
    int k, s = 0;
    for (k = 0; k < n; k++) if (b[first + k]) s += 1 << k;
    return s;
}

const char *dcf_errtext(int e)
{
    switch (e) {
    case DCF_OK:       return "ok";
    case DCF_E_START:  return "bit 0 is not 0 or bit 20 is not 1";
    case DCF_E_ZONE:   return "not exactly one of CEST / CET";
    case DCF_E_PARITY: return "parity";
    case DCF_E_RANGE:  return "a BCD field is out of range";
    case DCF_E_ERASED: return "too many seconds without a mark";
    case DCF_E_DATE:   return "date not plausible (weekday, month length or year)";
    case DCF_E_FIXES:  return "too many repaired bits";
    default:           return "?";
    }
}

int dcf_decode_minute(const uint8_t *v, const uint8_t *soft, struct dcf_time *o)
{
    static const uint8_t G[3][2] = { { 21, 28 }, { 29, 35 }, { 36, 58 } };
    uint8_t b[59];
    int g, k, fixed = 0, y, mo, d, h, mi, wd;
    uint32_t days;

    memcpy(b, v, 59);
    if (b[0] == 1 || b[20] == 0) return DCF_E_START;
    if (b[17] == 2 && b[18] == 2) return DCF_E_ERASED;
    if (b[17] == 2) { b[17] = !b[18]; fixed++; }
    else if (b[18] == 2) { b[18] = !b[17]; fixed++; }
    if (b[17] == b[18]) return DCF_E_ZONE;
    if (b[15] == 2) b[15] = 0;
    if (b[16] == 2) b[16] = 0;
    if (b[19] == 2) b[19] = 0;
    for (g = 0; g < 3; g++) {
        int ne = 0, e = -1, p = 0, w = -1;
        for (k = G[g][0]; k <= G[g][1]; k++) {
            if (b[k] == 2) { ne++; e = k; continue; }
            p ^= b[k];
            if (w < 0 || soft[k] < soft[w]) w = k;
        }
        if (ne > 1) return DCF_E_ERASED;
        if (ne == 1) { b[e] = (uint8_t)p; fixed++; }                 /* the parity gives the bit that was not received */
        else if (p) {
            if (soft[w] >= DCF_DOUBT) return DCF_E_PARITY;            /* every bit was received clearly: the minute is wrong */
            b[w] ^= 1; fixed++;
        }
    }
    if (fixed > 3) return DCF_E_FIXES;
    if (digit(b, 21, 4) > 9 || digit(b, 29, 4) > 9 || digit(b, 36, 4) > 9 || digit(b, 45, 4) > 9 || digit(b, 50, 4) > 9 || digit(b, 54, 4) > 9)
        return DCF_E_RANGE;
    mi = bcd(b, 21, 7); h = bcd(b, 29, 6); d = bcd(b, 36, 6); wd = digit(b, 42, 3); mo = bcd(b, 45, 5); y = 2000 + bcd(b, 50, 8);
    if (mi > 59 || h > 23 || d < 1 || d > 31 || wd < 1 || mo < 1 || mo > 12) return DCF_E_RANGE;
    if (y < DCF_Y_MIN || y > DCF_Y_MAX) return DCF_E_DATE;
    if (d > DIM[mo - 1] + (mo == 2 && leap_year(y) ? 1 : 0)) return DCF_E_DATE;
    days = days2000(y, mo, d);
    if ((int)((days + 5u) % 7u) + 1 != wd) return DCF_E_DATE;         /* 2000-01-01 was a Saturday (6; Monday = 1) */
    o->utc = days * 86400u + (uint32_t)h * 3600u + (uint32_t)mi * 60u - (b[17] ? 7200u : 3600u);
    o->cest = b[17]; o->a1 = b[16]; o->a2 = b[19]; o->call = b[15]; o->fixed = (uint8_t)fixed;
    o->min = (uint8_t)mi; o->hour = (uint8_t)h; o->day = (uint8_t)d; o->wday = (uint8_t)wd; o->mon = (uint8_t)mo; o->year = (uint8_t)(y - 2000);
    return DCF_OK;
}

/* ------------------------------------------------------------------ the clock: a minute counts when it follows the one before */
static int follows(const struct dcf_time *a, int64_t as, const struct dcf_time *t, int64_t s)
{
    uint32_t du = t->utc - a->utc;
    int64_t ds = s - as, e;
    if (du < 60u || du > 300u || du % 60u) return 0;
    e = ds - (int64_t)du * DCF_FS;
    if (e > -1600 && e < 1600) return 1;
    e -= DCF_FS;                                    /* a leap second in between (announced by the earlier minute) */
    return a->a2 && e > -1600 && e < 1600;
}

/* the announced leap second is inserted at the end of the last minute of the hour (23:59:60 UTC): the anchor is the
 * start of that minute -> from 60 s on the clock is one second behind the count */
static int leap_adj(const dcf_rx_t *d, int64_t secs)
{
    return d->anchor.a2 && d->anchor.utc % 3600u == 3540u && secs >= 60;
}

int dcf_rx_time(const dcf_rx_t *d, int64_t s, uint32_t *utc, uint32_t *usec)
{
    int64_t e, secs;
    if (!d->synced) return 0;
    e = s - d->anchor_s;
    secs = e / DCF_FS;
    if (e < 0 && e % DCF_FS) secs--;
    e -= secs * DCF_FS;
    if (leap_adj(d, secs)) secs--;
    *utc = d->anchor.utc + (uint32_t)(int32_t)secs;
    *usec = (uint32_t)(e * 125);
    return 1;
}

static void clock_frame(dcf_rx_t *d, const struct dcf_time *t, int64_t s)
{
    int agree = 0, set = 0;
    if (d->synced) {
        uint32_t u, us;
        dcf_rx_time(d, s + 1600, &u, &us);          /* within 200 ms of the clock's second */
        agree = u == t->utc && us < 400000u;
    }
    if (agree) { d->n_confirmed++; set = 1; }
    else if (d->have_cand && follows(&d->cand, d->cand_s, t, s)) {
        if (d->synced) d->n_steps++;
        d->synced = 1; d->n_confirmed++; d->ev |= 4; set = 1;
    }
    else if (d->synced) d->n_rejected++;
    d->cand = *t; d->cand_s = s; d->have_cand = 1;
    if (set) { d->anchor = *t; d->anchor_s = s; }
}

/* ------------------------------------------------------------------ minutes from seconds */
#define RING(i) ((i) & (DCF_NSEC - 1))

static void minute(dcf_rx_t *d, uint32_t i, int skip)      /* i = the marker second; skip 1 = a leap second before it */
{
    uint8_t v[59], soft[59];
    struct dcf_time t;
    uint32_t first = i - 59u - (uint32_t)skip;
    int k, r;
    for (k = 0; k < 59; k++) { v[k] = d->v[RING(first + (uint32_t)k)]; soft[k] = d->soft[RING(first + (uint32_t)k)]; }
    r = dcf_decode_minute(v, soft, &t);
    d->last_err = (int8_t)r;
    if (r == DCF_OK) {
        d->n_ok++; d->ev |= 1; d->last = t;
        d->min_lock = 1; d->miss = 0;
        if (skip) d->n_leap++;
        clock_frame(d, &t, d->ss[RING(i)] + DCF_FS);
    } else {
        d->n_bad++; d->ev |= 2;
        if (d->min_lock && ++d->miss >= 3) d->min_lock = 0;
    }
    d->next_marker = i + 60u;
    d->leap_wait = 0;
}

/* the minute that ends here announces a leap second (bit 19) and the next minute is minute 00: this second is the
 * 60th of 61, the marker follows */
static int leap_due(const dcf_rx_t *d, uint32_t i)
{
    uint32_t first = i - 59u;
    int k;
    if (d->v[RING(i)] != 0 || d->v[RING(first + 19u)] != 1) return 0;
    for (k = 21; k <= 27; k++) if (d->v[RING(first + (uint32_t)k)] != 0) return 0;
    return 1;
}

static void second(dcf_rx_t *d, uint8_t v, uint8_t soft, int64_t ss)
{
    uint32_t i = d->nsec++;
    d->v[RING(i)] = v; d->soft[RING(i)] = soft; d->ss[RING(i)] = ss;
    if (v == 2) d->n_nodip++;
    if (d->min_lock) {
        if (i != d->next_marker) return;                            /* (a second without a mark inside the minute: not received) */
        if (v != 2 && !d->leap_wait && leap_due(d, i)) { d->leap_wait = 1; d->next_marker++; return; }
        minute(d, i, d->leap_wait);
    } else if (v == 2 && i >= 59u) minute(d, i, 0);
}

/* ------------------------------------------------------------------ seconds from the envelope */
static uint32_t env_mean(const dcf_rx_t *d, uint32_t first, uint32_t n)
{
    uint64_t s = 0;
    uint32_t k;
    for (k = 0; k < n; k++) s += d->env[(first + k) & 255u];
    return (uint32_t)(s / n);
}

static void eval_second(dcf_rx_t *d)
{
    uint32_t sb = d->sec_start, a, b, c, thr, full, dist, k;
    uint64_t var = 0;
    int32_t delta, off;
    uint8_t v, soft;

    a = env_mean(d, sb + 1u, 8u); b = env_mean(d, sb + 11u, 8u); c = env_mean(d, sb + 30u, 60u);
    thr = d->hi ? (uint32_t)((uint64_t)c * (d->lo + d->hi) / (2u * d->hi)) : c / 2u;       /* half way, in this second's level */
    full = c > thr ? c - thr : 1u;
    if (a > thr) { v = 2; dist = a - thr; }
    else { v = b < thr; dist = b < thr ? thr - b : b - thr; }
    dist = dist * 255u / full;
    soft = (uint8_t)(dist > 255u ? 255u : dist);
    for (k = 0; k < 60u; k++) { int64_t e = (int64_t)d->env[(sb + 30u + k) & 255u] - c; var += (uint64_t)(e * e); }
    var /= 60u;
    if (var > 0xFFFFFFFFu) var = 0xFFFFFFFFu;                       /* (a loud, noisy tone: var_avg is 32 bits - C/N0 reads low then, never wrapped) */
    if (!d->c_avg) { d->c_avg = c; d->var_avg = (uint32_t)var; }
    else { d->c_avg += ((int32_t)c - (int32_t)d->c_avg) / 8; d->var_avg = (uint32_t)((int64_t)d->var_avg + ((int64_t)var - (int64_t)d->var_avg) / 8); }
    off = d->edge - (int32_t)(sb % 100u) * DCF_BIN;                 /* the mark inside (or just before) its envelope value */
    if (off > DCF_FS / 2) off -= DCF_FS;
    if (off < -DCF_FS / 2) off += DCF_FS;
    second(d, v, soft, (int64_t)sb * DCF_BIN + off);
    /* the next second: 100 values on, moved to where the fold has the mark now (never skipped, never twice) */
    delta = (int32_t)(((uint32_t)d->p0 + 150u - sb % 100u) % 100u) - 50;
    d->sec_start = sb + 100u + (uint32_t)delta;
    d->next_eval = d->sec_start + 90u;
}

static void find_phase(dcf_rx_t *d)
{
    uint32_t best = 0, bw = 0xFFFFFFFFu, p, k, hi, lo, mid, q, span;
    uint64_t shi = 0, slo = 0;      /* 64 bits: 60 fold values of a tone above -7.4 dBFS do not fit 32 (the IF-DSP's AGC gives -6 dBFS) */
    int32_t edge, de;
    int ok;
    for (p = 0; p < 100u; p++) {
        uint32_t w = 0;
        for (k = 0; k < 10u; k++) w += 2u * (d->fold[(p + k) % 100u] >> 4);
        for (k = 10u; k < 20u; k++) w += d->fold[(p + k) % 100u] >> 4;
        if (w < bw) { bw = w; best = p; }
    }
    for (k = 1; k <= 8u; k++) slo += d->fold[(best + k) % 100u];
    for (k = 30u; k < 90u; k++) shi += d->fold[(best + k) % 100u];
    lo = (uint32_t)(slo / 8u); hi = (uint32_t)(shi / 60u);
    ok = hi > 16u && (uint64_t)lo * 10u < (uint64_t)hi * 7u;         /* the marks take at least 30 % off the carrier */
    if (!ok) { d->sec_good = 0; if (!d->sec_ok) { d->hi = hi; d->lo = lo; } return; }
    /* the mark between two values: q = the first value under half way; the share of the value before it that was
     * already low moves the mark back, the share of q that was still high moves it on */
    mid = (hi + lo) / 2u; span = hi - lo;
    for (q = best + 97u; q < best + 104u; q++) if (d->fold[q % 100u] < mid) break;
    {
        uint32_t fp = d->fold[(q + 99u) % 100u], fq = d->fold[q % 100u];
        uint32_t back = fp >= hi ? 0u : fp <= lo ? span : hi - fp, on = fq <= lo ? 0u : fq >= hi ? span : fq - lo;
        edge = (int32_t)((q % 100u) * DCF_BIN) - (int32_t)((uint64_t)back * DCF_BIN / span) + (int32_t)((uint64_t)on * DCF_BIN / span);
    }
    edge = (edge + DCF_FS) % DCF_FS;
    de = edge - d->edge;
    if (de > DCF_FS / 2) de -= DCF_FS;
    if (de < -DCF_FS / 2) de += DCF_FS;
    d->sec_good = (uint8_t)((de > -160 && de < 160) ? (d->sec_good < 250 ? d->sec_good + 1 : 250) : 1);
    d->edge = edge; d->hi = hi; d->lo = lo;
    d->p0 = (uint8_t)(((uint32_t)edge + DCF_BIN / 2u) / DCF_BIN % 100u);
    if (!d->sec_ok && d->sec_good >= 2) {
        d->sec_ok = 1; d->ev |= 8;
        /* the second that began last at p0 */
        d->sec_start = d->nbin - (d->nbin + 100u - d->p0) % 100u;
        if (d->sec_start + 90u <= d->nbin) d->sec_start += 100u;
        d->next_eval = d->sec_start + 90u;
    }
}

static void bin(dcf_rx_t *d, uint32_t m)
{
    uint32_t g = d->fold_n < 7 ? d->fold_n + 1u : 8u;                /* running mean first, then an 8 s time constant */
    d->env[d->nbin & 255u] = m;
    d->fold[d->fb] = (uint32_t)((int32_t)d->fold[d->fb] + ((int32_t)(m << 4) - (int32_t)d->fold[d->fb]) / (int32_t)g);
    d->nbin++;
    if (++d->fb == 100u) {
        d->fb = 0;
        if (d->fold_n < 250) d->fold_n++;
        if (d->fold_n >= 2) find_phase(d);
    }
    if (d->sec_ok && d->nbin == d->next_eval) eval_second(d);
}

void dcf_rx_init(dcf_rx_t *d)
{
    memset(d, 0, sizeof *d);
    d->nco_freq = (uint32_t)(((uint64_t)1000 << 32) / DCF_FS);       /* the tone: carrier 1000 Hz above the USB dial */
}

void dcf_rx_samples(dcf_rx_t *d, const int16_t *x, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        uint32_t t = d->nco_phase >> 22;
        d->ai += ((int32_t)x[i] * ecz_SIN1024[(t + 256u) & 1023u]) >> 8;
        d->aq -= ((int32_t)x[i] * ecz_SIN1024[t]) >> 8;
        d->nco_phase += d->nco_freq;
        if (++d->na == DCF_BIN) {
            uint32_t m = isqrt64((uint64_t)((int64_t)d->ai * d->ai) + (uint64_t)((int64_t)d->aq * d->aq)) >> 4;
            d->ai = d->aq = 0; d->na = 0;
            bin(d, m);
        }
    }
}

int dcf_rx_events(dcf_rx_t *d) { int e = d->ev; d->ev = 0; return e; }

int dcf_rx_depth_pct(const dcf_rx_t *d) { return d->hi > d->lo ? (int)((uint64_t)(d->hi - d->lo) * 100u / d->hi) : 0; }

/* a tone of peak amplitude A gives envelope values of 320 A (sum of 80 products with a Q15 sine, >> 8, >> 4) */
int dcf_rx_level_db(const dcf_rx_t *d)
{
    uint32_t c = d->c_avg ? d->c_avg : d->hi >> 4;
    return lft_db10((uint64_t)c * c, (uint64_t)(320u * 32768u) * (320u * 32768u));
}

/* C / N0 = A^2 / (2 T sigma^2) with T = 10 ms: 50 A^2 / sigma^2 */
int dcf_rx_cn0_db(const dcf_rx_t *d)
{
    if (!d->c_avg) return 0;
    return lft_db10((uint64_t)d->c_avg * d->c_avg * 50u, d->var_avg ? d->var_avg : 1u);
}
