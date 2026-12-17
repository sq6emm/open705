/* lft_gen.h - synthetic IQ generators for the long-wave time signals (host tests only; libm allowed).
 *
 * Streaming: lftgen_block() makes the next n IQ pairs (int16, interleaved).  Signal time of pair j:
 *   utc(j) = t0 + j / (fs (1 + ppm 1e-6))     (t0: UTC, seconds since 2000, may be fractional)
 * so a clock error of the sampling (ppm) moves the second boundaries against the sample index; the carrier offset
 * moves with it as it would on a radio whose LO and ADC share a crystal (f_obs = f0 - eps (F_carrier - f0)).
 * C/N0 convention: carrier power A^2 (complex), noise sigma^2 per component:  C/N0 = A^2 fs / (2 sigma^2)  [Hz];
 * SNR in 2500 Hz = C/N0 - 34 dB.
 *
 * DCF77: AM reduction to `dcf_r` for 100 / 200 ms (not in second 59; a leap second 60 has none), phase code
 * +-pm_deg from 0.2 s with 512 chips at 77500/120 chips/s, inverted for a 1 bit; seconds 0..9 are sent inverted and
 * 10..14 not (the owner's receiver finds this on the air), weather bits 1..14 are pseudo-random.
 * e-CzasPL: 96-bit frames from the owner's codec (frame_build), bit 1 = idle phase 0, bit 0 = lvl0 deg, linear 16 ms slews.
 */
#ifndef LFT_GEN_H
#define LFT_GEN_H
#include "th.h"
#include "digi_lftime.h"
#include "digi_lft_priv.h"
#include "digi_lft_ecz_cfg.h"
#include "digi_lft_ecz_frame.h"

typedef struct {
    int      kind;                    /* 0 e-CzasPL, 1 DCF77 */
    double   fs, A, sigma, f0, drift, ppm, t0;
    uint64_t n;
    th_rng_t rng;
    double   ph;                      /* carrier phase, cycles */
    int      noise_on;
    /* e-CzasPL */
    double   lvl0_deg;
    int      ecz_tz, ecz_flags;
    int      ecz_slot_mod;            /* time frame in slots where (slot % ecz_slot_mod) == 0; others carry the idle carrier */
    int64_t  ecz_cached_slot; uint8_t ecz_bits[FRAME_BITS];
    /* DCF77 */
    double   dcf_r, pm_deg, edge_s;
    int      am_on, pm_on, cest, ann_a1, ann_a2;
    int64_t  leap_minute;             /* absolute minute index (utc/60) at whose end a leap second is inserted; -1 none */
    int      dcf_polarity;            /* +1 / -1: sign of the phase for chip 0 */
    uint8_t  prn[512];
    int64_t  cached_min; uint8_t mbits[60];
    uint32_t wx_seed;
} lftgen_t;

/* noise sigma and amplitude for a C/N0 (dB-Hz): peak well inside int16 */
static void lftgen_levels(lftgen_t *g, double cn0_db)
{
    double k = sqrt(2.0 * pow(10.0, cn0_db / 10.0) / g->fs);       /* A / sigma */
    double s0 = 4000.0;
    g->A = s0 * k; g->sigma = s0;
    if (g->A > 9000.0) { g->A = 9000.0; g->sigma = g->A / k; }
    if (cn0_db > 200.0) g->noise_on = 0;
}

static void lftgen_init(lftgen_t *g, int kind, double fs, double cn0_db, double f0, double t0, uint64_t seed)
{
    memset(g, 0, sizeof *g);
    g->kind = kind; g->fs = fs; g->f0 = f0; g->t0 = t0; g->noise_on = 1;
    th_seed(&g->rng, seed);
    lftgen_levels(g, cn0_db);
    g->lvl0_deg = -45.0; g->ecz_slot_mod = 1; g->ecz_cached_slot = -1;
    g->dcf_r = 0.15; g->pm_deg = 13.0; g->edge_s = 0.0; g->am_on = 1; g->pm_on = 1; g->leap_minute = -1;
    g->dcf_polarity = 1; g->cached_min = -1; g->wx_seed = 12345;
    digi_dcf77_prn(g->prn);
}

/* ---------------- DCF77 time code (independent of the decoder) ---------------- */
static void lft_put_bcd(uint8_t *x, int from, int n, int v)
{
    static const int w[8] = { 1, 2, 4, 8, 10, 20, 40, 80 };
    for (int k = n - 1; k >= 0; k--) { x[from + k] = v >= w[k]; if (x[from + k]) v -= w[k]; }
}

/* the 59 bits sent during UTC minute `min_abs` (minutes since 2000), which describe the NEXT minute in local time */
static void lft_dcf_bits(uint8_t *x, int64_t min_abs, int cest, int a1, int a2, uint32_t *wx)
{
    int64_t nxt = min_abs + 1;
    int64_t lm = nxt + (cest ? 120 : 60);
    uint32_t days = (uint32_t)(lm / 1440);
    int y, mo, d, h, mi, s;
    digi_lf_civil(days * 86400u, &y, &mo, &d, &h, &mi, &s);
    int hr = (int)(lm % 1440) / 60, mn = (int)(lm % 1440) % 60;
    int wd = (int)((days + 5) % 7) + 1;                  /* 2000-01-01 was a Saturday (6) */
    memset(x, 0, 60);
    for (int k = 1; k <= 14; k++) { *wx = *wx * 1664525u + 1013904223u; x[k] = (*wx >> 16) & 1; }
    x[16] = a1; x[17] = cest ? 1 : 0; x[18] = cest ? 0 : 1; x[19] = a2; x[20] = 1;
    lft_put_bcd(x, 21, 7, mn); lft_put_bcd(x, 29, 6, hr); lft_put_bcd(x, 36, 6, d);
    x[42] = wd & 1; x[43] = (wd >> 1) & 1; x[44] = (wd >> 2) & 1;
    lft_put_bcd(x, 45, 5, mo); lft_put_bcd(x, 50, 8, y % 100);
    int p = 0; for (int k = 21; k < 28; k++) p ^= x[k]; x[28] = p;
    p = 0; for (int k = 29; k < 35; k++) p ^= x[k]; x[35] = p;
    p = 0; for (int k = 36; k < 58; k++) p ^= x[k]; x[58] = p;
}

static double lft_smooth(double u, double w)          /* 0..1 step at u = 0 with a raised-cosine edge of width w */
{
    if (w <= 0) return u >= 0 ? 1.0 : 0.0;
    if (u <= -0.5 * w) return 0.0;
    if (u >= 0.5 * w) return 1.0;
    return 0.5 * (1.0 + sin(M_PI * u / w));
}

/* amplitude (relative) and phase (rad) of DCF77 at UTC time t */
static void lft_dcf_wave(lftgen_t *g, double t, double *amp, double *phs)
{
    int64_t tm = (int64_t)floor(t / 60.0);
    double u = t - 60.0 * (double)tm;                  /* seconds into the minute */
    int64_t mi = tm;
    int s;
    /* leap second: the minute before 00:00 UTC has 61 seconds: it is `leap_minute`; the next minute starts 1 s late */
    if (g->leap_minute >= 0 && tm == g->leap_minute + 1) { u -= 1.0; if (u < 0) { mi = g->leap_minute; u += 61.0; } }
    else if (g->leap_minute >= 0 && tm > g->leap_minute + 1) { /* minutes after the leap minute are shifted by 1 s */
        double tt = t - 1.0; mi = (int64_t)floor(tt / 60.0); u = tt - 60.0 * (double)mi;
    }
    s = (int)floor(u); if (s > 60) s = 60;
    double v = u - s;                                  /* into the second */
    if (mi != g->cached_min) { lft_dcf_bits(g->mbits, mi, g->cest, g->ann_a1, g->ann_a2, &g->wx_seed); g->cached_min = mi; }
    int leapmin = (g->leap_minute >= 0 && mi == g->leap_minute);
    int bit = (s <= 58) ? g->mbits[s] : 0;
    int marker = leapmin ? (s == 60) : (s == 59);
    int inv;
    *amp = 1.0; *phs = 0.0;
    if (g->am_on && !marker) {
        double w = bit ? 0.2 : 0.1;
        double dip = lft_smooth(v, g->edge_s) - lft_smooth(v - w, g->edge_s);
        *amp = 1.0 - (1.0 - g->dcf_r) * dip;
    }
    if (g->pm_on) {
        inv = (s < 10) ? 1 : (s < 15) ? 0 : bit;
        if (s >= 59) inv = 0;
        double vc = v - 0.2;
        if (vc >= 0 && vc < 512.0 * 120.0 / 77500.0) {
            int c = (int)floor(vc * 77500.0 / 120.0);
            if (c > 511) c = 511;
            int sg = (g->prn[c] ^ inv) ? -1 : 1;
            *phs = g->dcf_polarity * sg * g->pm_deg * M_PI / 180.0;
        }
    }
}

/* ---------------- e-CzasPL ---------------- */
static double lft_ecz_phase(lftgen_t *g, double t)
{
    int64_t slot = (int64_t)floor(t / 3.0);
    double u = t - 3.0 * (double)slot;
    double l0 = g->lvl0_deg * M_PI / 180.0, a = 0.0;
    if (slot != g->ecz_cached_slot) {
        g->ecz_cached_slot = slot;
        frame_build((uint32_t)slot, (uint8_t)g->ecz_tz, (uint8_t)g->ecz_flags, g->ecz_bits);
    }
    if (g->ecz_slot_mod > 1 && (slot % g->ecz_slot_mod) != 0) return 0.0;
    if (u < 1.92 + 0.016) {
        int b = (int)floor(u / 0.02);
        if (b > 95) b = 96;
        double ub = u - 0.02 * b;
        double prev = (b == 0) ? 0.0 : (g->ecz_bits[b - 1] ? 0.0 : l0);
        double cur = (b >= 96) ? 0.0 : (g->ecz_bits[b] ? 0.0 : l0);
        double f = ub / 0.016; if (f > 1) f = 1;
        if (b == 96 && ub >= 0.016) return 0.0;
        a = prev + (cur - prev) * f;
    }
    return a;
}

static void lftgen_block(lftgen_t *g, int16_t *iq, uint32_t n)
{
    double eps = g->ppm * 1e-6, fobs = g->f0;
    double fcar = (g->kind ? 77500.0 : 225000.0);
    double spt = g->fs * (1.0 + eps);                  /* pairs per true second */
    fobs = g->f0 - eps * (fcar - g->f0);
    for (uint32_t i = 0; i < n; i++, g->n++) {
        double tau = (double)g->n / spt;               /* true seconds since sample 0 */
        double t = g->t0 + tau, amp = 1.0, phs = 0.0;
        if (g->kind == 1) lft_dcf_wave(g, t, &amp, &phs); else phs = lft_ecz_phase(g, t);
        double cyc = fobs * tau + 0.5 * g->drift * tau * tau + phs / (2.0 * M_PI);
        cyc -= floor(cyc);
        double c = cos(2.0 * M_PI * cyc), s = sin(2.0 * M_PI * cyc);
        double re = g->A * amp * c, im = g->A * amp * s;
        if (g->noise_on) { re += g->sigma * th_gauss(&g->rng); im += g->sigma * th_gauss(&g->rng); }
        double rr = floor(re + 0.5), ri = floor(im + 0.5);
        iq[2 * i] = (int16_t)(rr > 32767 ? 32767 : rr < -32768 ? -32768 : rr);
        iq[2 * i + 1] = (int16_t)(ri > 32767 ? 32767 : ri < -32768 ? -32768 : ri);
    }
}

/* ---------------- run helpers ---------------- */
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
typedef struct { digi_lf_fix_t fx[1024]; double t_emit[1024]; int n; digi_result_t res[1024]; int nres; double now_s; } lft_fixes_t;
static void lft_on_fix(void *u, const digi_lf_fix_t *f) { lft_fixes_t *o = u; if (o->n < 1024) { o->t_emit[o->n] = o->now_s; o->fx[o->n++] = *f; } }
static void lft_on_res(void *u, const digi_result_t *r) { lft_fixes_t *o = u; if (o->nres < 1024) o->res[o->nres++] = *r; }

/* run `n` independent tasks in up to `par` forked workers; fn(task, out) fills out (size bytes, shared memory) */
static void *lft_parallel(int n, size_t size, int par, void (*fn)(int task, void *out, void *ctx), void *ctx)
{
    char *mem = mmap(0, size * (size_t)n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) { perror("mmap"); exit(2); }
    for (int w = 0; w < par; w++) {
        pid_t p = fork();
        if (p == 0) { for (int i = w; i < n; i += par) fn(i, mem + size * (size_t)i, ctx); _exit(0); }
    }
    while (wait(0) > 0) ;
    return mem;
}
#endif
