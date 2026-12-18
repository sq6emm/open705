/* test_rds.c - RDS decoder (digi_rds.h): the check-word code against the syndromes of IEC 62106 annex B, then synthetic RDS
 * baseband at 12 kS/s end to end (the signal the FPGA's RDS mixer + the IF-DSP's mode-2 stream deliver in WFM):
 *   clean; noise at Eb/N0 12 dB with a carrier phase, a 0.4 Hz frequency error, the bit clock 120 ppm fast and the spectrum
 *   mirrored; a 4 kHz interferer (the top of L-R); a gap (pairs dropped); a new PI (a new station); noise only (no sync, no
 *   characters); 2B text; group callback.
 *   test_rds              all
 *   test_rds sweep        PS / RT success against Eb/N0 (6 seeds each) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "digi_rds.h"

static int fails, passes;
#define CHECK(c, ...) do { if (c) passes++; else { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- generator --------------------------------------------------------------------------------------------------------- */
typedef struct { uint64_t s; } rng_t;
static double urand(rng_t *r) { r->s = r->s * 6364136223846793005ull + 1442695040888963407ull; return (double)(r->s >> 11) / 9007199254740992.0; }
static double grand(rng_t *r) { double u = urand(r) + 1e-300, v = urand(r); return sqrt(-2 * log(u)) * cos(2 * M_PI * v); }

typedef struct {
    uint16_t pi; int pty, tp;
    const char *ps, *rt;            /* rt: 2A (64 characters max, 0x0D after the text) */
    int rt2b;                       /* 1: send the text as 2B (32 characters) */
    int ct_mjd, ct_h, ct_m, ct_off; /* 4A, ct_mjd 0 = none */
} station_t;

/* the group sequence of one cycle: 0A x 4, 2A / 2B x n, 4A; blocks + offsets appended to bits */
static int put_block(uint8_t *bits, int n, uint16_t info, int ofs)
{
    uint32_t b = digi_rds_block(info, ofs);
    for (int k = 25; k >= 0; k--) bits[n++] = (uint8_t)((b >> k) & 1u);
    return n;
}
static int put_group(uint8_t *bits, int n, const station_t *s, uint16_t b, uint16_t c, uint16_t d, int version_b)
{
    n = put_block(bits, n, s->pi, 0);
    n = put_block(bits, n, b, 1);
    n = put_block(bits, n, version_b ? s->pi : c, version_b ? 3 : 2);
    return put_block(bits, n, d, 4);
}
static int cycle(uint8_t *bits, int n, const station_t *s)
{
    uint16_t base = (uint16_t)((s->tp & 1) << 10 | (s->pty & 31) << 5);
    for (int seg = 0; seg < 4; seg++)
        n = put_group(bits, n, s, (uint16_t)(0x0000 | base | seg), 0xE0CD, (uint16_t)((uint8_t)s->ps[2 * seg] << 8 | (uint8_t)s->ps[2 * seg + 1]), 0);
    if (s->rt) {
        char t[64]; int len = (int)strlen(s->rt), max = s->rt2b ? 32 : 64, per = s->rt2b ? 2 : 4;
        memset(t, ' ', sizeof t); memcpy(t, s->rt, (size_t)len); if (len < max) t[len++] = 0x0D;
        int nseg = (len + per - 1) / per;
        for (int seg = 0; seg < nseg; seg++) {
            const uint8_t *p = (const uint8_t *)t + per * seg;
            if (s->rt2b) n = put_group(bits, n, s, (uint16_t)(0x2800 | base | seg), 0, (uint16_t)(p[0] << 8 | p[1]), 1);
            else n = put_group(bits, n, s, (uint16_t)(0x2000 | base | seg), (uint16_t)(p[0] << 8 | p[1]), (uint16_t)(p[2] << 8 | p[3]), 0);
        }
    }
    if (s->ct_mjd) {
        int off = s->ct_off < 0 ? (1 << 5) | (-s->ct_off) : s->ct_off;
        n = put_group(bits, n, s, (uint16_t)(0x4000 | base | ((s->ct_mjd >> 15) & 3)), (uint16_t)(((s->ct_mjd & 0x7FFF) << 1) | ((s->ct_h >> 4) & 1)),
                      (uint16_t)(((s->ct_h & 15) << 12) | (s->ct_m << 6) | off), 0);
    }
    return n;
}

typedef struct {
    double ebn0_db;                 /* 0 = no noise */
    double phase, df_hz, ppm, t0_bits;
    int conj;
    double tone_hz, tone_db;        /* an interferer relative to the RDS power */
    double amp;                     /* RDS amplitude (fraction of int32 full scale) */
    uint64_t seed;
} chan_t;

/* bits -> 12 kS/s int32 IQ (interleaved); returns pairs. Bi-phase symbols, differentially coded, at 96 kS/s, low pass 2.4 kHz,
 * decimated by 8 */
static int32_t *synth(const uint8_t *bits, int nb, const chan_t *c, uint32_t *npairs)
{
    const int UP = 8, NT = 257;
    const double fs = 12000.0 * UP, rb = 1187.5 * (1.0 + c->ppm * 1e-6);
    uint32_t n96 = (uint32_t)((nb + c->t0_bits + 2) / rb * fs), n12 = n96 / UP;
    double *x = calloc(n96, sizeof *x), h[257], hsum = 0;
    int32_t *out = malloc(sizeof *out * 2 * n12);
    rng_t r = { c->seed * 0x9E3779B97F4A7C15ull + 1 };
    uint8_t e = 0;
    int last_k = -1;
    for (int k = 0; k < NT; k++) {
        double t = k - (NT - 1) / 2.0, w = 0.54 - 0.46 * cos(2 * M_PI * k / (NT - 1));
        h[k] = w * (t == 0 ? 2 * 2400.0 / fs : sin(2 * M_PI * 2400.0 / fs * t) / (M_PI * t));
        hsum += h[k];
    }
    for (uint32_t i = 0; i < n96; i++) {
        double tb = i / fs * rb - c->t0_bits;
        int k = (int)floor(tb);
        if (tb < 0 || k >= nb) continue;
        while (last_k < k) { last_k++; e ^= bits[last_k]; }      /* differential code: e_k = e_k-1 ^ d_k */
        x[i] = (e ? 1.0 : -1.0) * ((tb - k) < 0.5 ? 1.0 : -1.0);
    }
    double ps = 0; uint32_t nps = 0;
    double *y = calloc(n12, sizeof *y);
    for (uint32_t m = 0; m < n12; m++) {
        double acc = 0; uint32_t i = m * UP;
        for (int k = 0; k < NT; k++) if (i >= (uint32_t)k && i - k < n96) acc += h[k] * x[i - k];
        y[m] = acc / hsum;
        if (fabs(y[m]) > 0) { ps += y[m] * y[m]; nps++; }
    }
    ps = nps ? ps / nps : 1;                                     /* power of the (real) bi-phase signal before the scaling */
    double a = c->amp, sig = 0;
    if (c->ebn0_db > 0) {                                        /* Eb = a^2 ps / rb; complex noise N0 = 2 sigma^2 / fs */
        double ebn0 = pow(10, c->ebn0_db / 10);
        sig = sqrt(a * a * ps / 1187.5 / ebn0 * 12000.0 / 2.0);
    }
    double ta = c->tone_hz ? a * sqrt(ps) * pow(10, c->tone_db / 20) : 0;
    for (uint32_t m = 0; m < n12; m++) {
        double t = m / 12000.0, p = c->phase + 2 * M_PI * c->df_hz * t;
        double re = a * y[m] * cos(p) + ta * cos(2 * M_PI * c->tone_hz * t), im = a * y[m] * sin(p) + ta * sin(2 * M_PI * c->tone_hz * t);
        if (sig > 0) { re += sig * grand(&r); im += sig * grand(&r); }
        if (c->conj) im = -im;
        out[2 * m] = (int32_t)lrint(re * 2147483647.0);
        out[2 * m + 1] = (int32_t)lrint(im * 2147483647.0);
    }
    free(x); free(y);
    *npairs = n12;
    return out;
}

static int mk_bits(uint8_t *bits, int max, const station_t *s, int cycles)
{
    int n = 0;
    for (int k = 0; k < cycles && n + 3000 < max; k++) n = cycle(bits, n, s);
    return n;
}

static void feed_chunks(digi_rds_t *d, const int32_t *iq, uint32_t n, uint32_t chunk)
{
    for (uint32_t i = 0; i < n; i += chunk) digi_rds_feed(d, iq + 2 * i, n - i < chunk ? n - i : chunk);
}

static const station_t ST1 = { 0x3201, 10, 1, "OPEN705 ", "open705 RDS test: radio text from the IC-705", 0, 61392, 21, 45, 2 };
static uint8_t BITS[200000];
static digi_rds_t D;

static int ngroups_cb;
static void on_group(void *u, const digi_rds_group_t *g) { (void)u; if (g->ok == 15) ngroups_cb++; }

static void t_code(void)
{
    /* x^10 d(x) mod g(x) of the offset words d(x) = the "syndrome" table of gr-rds (block_sync: syndrome[] = {383, 14, 303,
     * 663, 748} for A, B, C, D, C'; offset_word[] = {252, 408, 360, 436, 848}), whose check is calc_syndrome(data, 16) xor the
     * offset = the received check word: an implementation that decodes real stations, independent of this one. (The IEC annex B
     * syndromes 3D8 / 3D4 / 25C / 3CC / 258 use the reversed bit order of the parity-check matrix.) */
    CHECK(digi_rds_check(0x0FC) == 0x17F, "syndrome A %03x", digi_rds_check(0x0FC));
    CHECK(digi_rds_check(0x198) == 0x00E, "syndrome B %03x", digi_rds_check(0x198));
    CHECK(digi_rds_check(0x168) == 0x12F, "syndrome C %03x", digi_rds_check(0x168));
    CHECK(digi_rds_check(0x350) == 0x2EC, "syndrome C' %03x", digi_rds_check(0x350));
    CHECK(digi_rds_check(0x1B4) == 0x297, "syndrome D %03x", digi_rds_check(0x1B4));
    CHECK(digi_rds_block(0x0000, 0) == 0x0FCu, "block A of 0: %07x", digi_rds_block(0, 0));
    CHECK(strcmp(digi_rds_pty_name(10), "Pop Music") == 0 && strcmp(digi_rds_pty_name(0), "None") == 0, "PTY names");
}

static void run(const station_t *s, const chan_t *c, int cycles, const char *what, int want_ps, int want_rt, int want_ct)
{
    uint32_t n;
    int nb = mk_bits(BITS, sizeof BITS, s, cycles);
    int32_t *iq = synth(BITS, nb, c, &n);
    digi_rds_init(&D, on_group, 0);
    feed_chunks(&D, iq, n, 600);
    const digi_rds_info_t *i = digi_rds_info(&D);
    char rtw[65]; snprintf(rtw, sizeof rtw, "%s", s->rt ? s->rt : "");
    printf("  %-34s sync %d groups %4u ok %5u bad %4u eye %4.1f dB  PI %04X PTY %2d  PS '%s'%s  RT '%s'  CT %s%04u-%02u-%02u %02u:%02u %+d\n",
           what, i->sync, i->groups, i->blocks_ok, i->blocks_bad, i->eye_db, i->pi, i->pty, i->ps, i->ps_full ? "" : " (part)", i->rt,
           i->ct_valid ? "" : "none ", i->ct_year, i->ct_month, i->ct_day, i->ct_hour, i->ct_min, i->ct_offset);
    if (want_ps) {
        CHECK(i->have_pi && i->pi == s->pi, "%s: PI %04X want %04X", what, i->pi, s->pi);
        CHECK(i->have_pty && i->pty == s->pty && i->tp == s->tp, "%s: PTY %d TP %d", what, i->pty, i->tp);
        CHECK(i->ps_full && memcmp(i->ps, s->ps, 8) == 0, "%s: PS '%s' want '%s'", what, i->ps, s->ps);
    }
    if (want_rt) CHECK(strcmp(i->rt, rtw) == 0 && i->rt_texts > 0, "%s: RT '%s' want '%s'", what, i->rt, rtw);
    if (want_ct) CHECK(i->ct_valid && i->ct_year == 2026 && i->ct_month == 12 && i->ct_day == 18 && i->ct_hour == 21 && i->ct_min == 45 &&
                       i->ct_offset == 2, "%s: CT %04u-%02u-%02u %02u:%02u %+d", what, i->ct_year, i->ct_month, i->ct_day, i->ct_hour,
                       i->ct_min, i->ct_offset);
    free(iq);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "sweep")) {
        for (double eb = 4; eb <= 14; eb += 1) {
            int okp = 0, okr = 0;
            for (int seed = 1; seed <= 6; seed++) {
                chan_t c = { eb, 0.7 * seed, 0.3, 50, 0.3, seed & 1, 0, 0, 0.03, (uint64_t)seed };
                uint32_t n; int nb = mk_bits(BITS, sizeof BITS, &ST1, 3);
                int32_t *iq = synth(BITS, nb, &c, &n);
                digi_rds_init(&D, 0, 0); feed_chunks(&D, iq, n, 600);
                okp += D.info.ps_full && !memcmp(D.info.ps, ST1.ps, 8); okr += !strcmp(D.info.rt, ST1.rt);
                free(iq);
            }
            printf("Eb/N0 %4.1f dB: PS %d/6  RT %d/6\n", eb, okp, okr);
        }
        return 0;
    }
    t_code();
    {   chan_t c = { 0, 0.3, 0, 0, 0.37, 0, 0, 0, 0.03, 1 };
        run(&ST1, &c, 3, "clean", 1, 1, 1);
        CHECK(D.info.blocks_bad <= 4 && D.info.groups >= 3 * 16 - 3, "clean: %u bad blocks, %u groups", D.info.blocks_bad, D.info.groups);
        CHECK(ngroups_cb >= 3 * 16 - 3, "group callback: %d complete groups", ngroups_cb);
        CHECK(D.info.gtype[0] >= 8 && D.info.gtype[4] >= 20 && D.info.gtype[8] >= 2, "group types 0A %u 2A %u 4A %u", D.info.gtype[0], D.info.gtype[4], D.info.gtype[8]);
        CHECK(D.info.eye_db > 3.0f, "clean: eye %.1f dB", D.info.eye_db); }
    {   chan_t c = { 12, 2.1, 0.4, 120, 0.61, 1, 0, 0, 0.02, 2 };
        run(&ST1, &c, 4, "Eb/N0 12 dB, 0.4 Hz, +120 ppm, mirrored", 1, 1, 1); }
    {   chan_t c = { 14, 1.0, -0.2, -80, 0.1, 0, -4000, 6, 0.02, 3 };
        run(&ST1, &c, 4, "4 kHz interferer +6 dB, -80 ppm", 1, 1, 0); }
    {   station_t s = ST1; s.rt = "short 2B text, open705"; s.rt2b = 1; s.ct_mjd = 0;
        chan_t c = { 0, 0.3, 0, 0, 0.5, 0, 0, 0, 0.03, 4 };
        run(&s, &c, 3, "2B text", 1, 1, 0);
        CHECK(D.info.gtype[5] >= 10, "2B groups %u", D.info.gtype[5]); }
    {   /* noise only: no sync, no characters */
        chan_t c = { 0, 0, 0, 0, 0, 0, 0, 0, 0.0, 5 };
        uint32_t n = 12000 * 8; int32_t *iq = malloc(8 * n); rng_t r = { 77 };
        for (uint32_t k = 0; k < 2 * n; k++) iq[k] = (int32_t)lrint(grand(&r) * 0.01 * 2147483647.0);
        (void)c;
        digi_rds_init(&D, 0, 0); feed_chunks(&D, iq, n, 600);
        printf("  %-34s sync %d groups %u ok %u bad %u eye %.1f dB PS '%s' RT '%s'\n", "noise only", D.info.sync, D.info.groups, D.info.blocks_ok,
               D.info.blocks_bad, D.info.eye_db, D.info.ps, D.info.rt);
        CHECK(!D.info.have_pi && !D.info.ps_full && D.info.ps_names == 0 && D.info.rt[0] == 0, "noise only: PI %d PS '%s' RT '%s'", D.info.have_pi, D.info.ps, D.info.rt);
        CHECK(D.info.eye_db < 2.0f, "noise only: eye %.1f dB", D.info.eye_db);
        free(iq); }
    {   /* a gap: 0.5 s of pairs dropped in the middle; the decoder resyncs and completes the text */
        uint32_t n; chan_t c = { 0, 0.3, 0, 0, 0.37, 0, 0, 0, 0.03, 6 };
        int nb = mk_bits(BITS, sizeof BITS, &ST1, 4);
        int32_t *iq = synth(BITS, nb, &c, &n);
        uint32_t cut = n / 3, gap = 6000;
        digi_rds_init(&D, 0, 0);
        feed_chunks(&D, iq, cut, 600);
        digi_rds_drop(&D, gap);
        uint32_t syncs = D.info.syncs;
        feed_chunks(&D, iq + 2 * (cut + gap), n - cut - gap, 600);
        CHECK(D.info.syncs > syncs && D.info.ps_full && !memcmp(D.info.ps, ST1.ps, 8) && !strcmp(D.info.rt, ST1.rt),
              "gap: syncs %u -> %u PS '%s' RT '%s'", syncs, D.info.syncs, D.info.ps, D.info.rt);
        free(iq); }
    {   /* a new PI = another station: the old PS / RT go, the new ones come */
        station_t s2 = ST1; s2.pi = 0x3202; s2.ps = "RADIO 2 "; s2.rt = "second station"; s2.pty = 4;
        uint32_t n1, n2; chan_t c = { 0, 0.3, 0, 0, 0.37, 0, 0, 0, 0.03, 7 };
        int nb = mk_bits(BITS, sizeof BITS, &ST1, 2);
        int32_t *a = synth(BITS, nb, &c, &n1);
        nb = mk_bits(BITS, sizeof BITS, &s2, 3);
        int32_t *b = synth(BITS, nb, &c, &n2);
        digi_rds_init(&D, 0, 0);
        feed_chunks(&D, a, n1, 600);
        CHECK(!memcmp(D.info.ps, ST1.ps, 8), "first station PS '%s'", D.info.ps);
        digi_rds_drop(&D, 1200);
        feed_chunks(&D, b, n2, 600);
        CHECK(D.info.pi == 0x3202 && !memcmp(D.info.ps, "RADIO 2 ", 8) && !strcmp(D.info.rt, "second station") && D.info.pty == 4,
              "second station: PI %04X PS '%s' RT '%s' PTY %d", D.info.pi, D.info.ps, D.info.rt, D.info.pty);
        digi_rds_forget(&D);
        CHECK(!D.info.have_pi && D.info.ps[0] == 0 && D.info.rt[0] == 0, "forget: PS '%s'", D.info.ps);
        free(a); free(b); }
    printf("test_rds: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
