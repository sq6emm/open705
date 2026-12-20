/* thd.h - host test harness of the DVB-S modem: RNG, TS generator, channel (carrier / clock offset, AWGN, quantiser),
 * packet checker.  Host only (libc / libm).  GPL-3.0-or-later. */
#ifndef THD_H
#define THD_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "dvbs.h"

static int th_fail __attribute__((unused)), th_pass __attribute__((unused));
#define CHECK(cond, ...) do { if (cond) th_pass++; else { th_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint64_t s; int have; double spare; } rng_t;
static uint64_t rng_u64(rng_t *r) { uint64_t x = r->s; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return r->s = x; }
static double rng_uni(rng_t *r) { return (double)(rng_u64(r) >> 11) / 9007199254740992.0; }
static double rng_gauss(rng_t *r)
{
    if (r->have) { r->have = 0; return r->spare; }
    double u, v, s;
    do { u = 2 * rng_uni(r) - 1; v = 2 * rng_uni(r) - 1; s = u * u + v * v; } while (s >= 1 || s == 0);
    s = sqrt(-2 * log(s) / s); r->spare = v * s; r->have = 1; return u * s;
}

/* TS packet k of the test stream: sync, PID 0x100, continuity counter, payload from a hash of k */
static void ts_packet(uint32_t k, uint8_t *p)
{
    rng_t r = { 0x9E3779B97F4A7C15ull ^ ((uint64_t)k * 0xD1B54A32D192ED03ull + 1), 0, 0 };
    p[0] = 0x47; p[1] = 0x01; p[2] = 0x00; p[3] = 0x10 | (k & 15);
    for (int i = 4; i < 188; i++) p[i] = (uint8_t)(rng_u64(&r) >> 24);
}

typedef struct {
    double fs, rs; dvbs_rate_t rate; uint32_t npackets;
    double esn0_db, foff, ppm;       /* foff: carrier offset as a fraction of the symbol rate; ppm: symbol clock offset */
    int bits; double rms;            /* 8 or 16; rms level per complex sample in LSB */
    int conj; uint64_t seed;
} chan_t;

/* the IQ capture of the test stream through the channel: int16 pairs (8-bit: values within -128..127). caller frees */
static int16_t *chan_make(const chan_t *c, uint32_t *npairs)
{
    rng_t r = { c->seed * 2654435761u + 88172645463325252ull, 0, 0 };
    double sps = c->fs / c->rs;
    uint32_t cap = (uint32_t)((double)c->npackets * 1640 * sps) + 4096, n = 0;
    float *x = malloc(sizeof(float) * 2 * cap);
    dvbs_tx_t tx; dvbs_shaper_t sh; uint8_t ts[188], sym[DVBS_TX_MAXSYM];
    dvbs_tx_init(&tx, c->rate);
    dvbs_shaper_init(&sh, c->fs, c->rs * (1 + c->ppm * 1e-6), 0.35, rng_uni(&r));
    for (uint32_t k = 0; k < c->npackets; k++) {
        ts_packet(k, ts);
        int ns = dvbs_tx_symbols(&tx, ts, sym);
        n += (uint32_t)dvbs_shaper_run(&sh, sym, ns, x + 2 * n, (int)(cap - n));
    }
    double sigma = sqrt(sps / pow(10, c->esn0_db / 10) / 2);          /* per component; the signal has mean power 1 */
    double ph0 = 2 * M_PI * rng_uni(&r), w = 2 * M_PI * c->foff * c->rs / c->fs;
    double a = c->rms / sqrt(1 + 2 * sigma * sigma), lim = c->bits == 8 ? 127 : 32767;
    int16_t *o = malloc(sizeof(int16_t) * 2 * n);
    for (uint32_t i = 0; i < n; i++) {
        double ph = ph0 + w * i, cs = cos(ph), sn = sin(ph);
        double xi = x[2 * i] * cs - x[2 * i + 1] * sn + sigma * rng_gauss(&r);
        double xq = x[2 * i] * sn + x[2 * i + 1] * cs + sigma * rng_gauss(&r);
        if (c->conj) xq = -xq;
        xi = floor(xi * a + 0.5); xq = floor(xq * a + 0.5);
        o[2 * i] = (int16_t)(xi > lim ? lim : xi < -lim - 1 ? -lim - 1 : xi);
        o[2 * i + 1] = (int16_t)(xq > lim ? lim : xq < -lim - 1 ? -lim - 1 : xq);
    }
    free(x); *npairs = n; return o;
}

/* packet checker: the callback of the receiver */
typedef struct {
    uint32_t npackets, got, good, bad, uncorr, first, next; int started;
    uint32_t sym_at_first;           /* receiver symbol count when the first good packet arrived (set by the caller's loop) */
    dvbs_rx_t *rx;
} chk_t;
static void chk_cb(void *user, const uint8_t *ts, int corrected)
{
    chk_t *c = user; uint8_t e[188];
    c->got++;
    if (corrected < 0) c->uncorr++;
    if (!c->started) {                                   /* find the packet in the test stream by its content */
        for (uint32_t k = 0; k < c->npackets; k++) {
            if ((ts[3] & 15) != (k & 15)) continue;
            ts_packet(k, e);
            if (!memcmp(e, ts, 188)) {
                c->started = 1; c->first = k; c->next = k + 1; c->good++;
                if (c->rx) { dvbs_stats_t s; dvbs_rx_stats(c->rx, &s); c->sym_at_first = s.symbols; }
                return;
            }
        }
        c->bad++; return;
    }
    ts_packet(c->next++, e);
    if (!memcmp(e, ts, 188)) c->good++; else c->bad++;
}

typedef struct { chk_t c; dvbs_stats_t st; } run_t;
/* generate, receive in blocks of `blk` pairs, return the checker and the final statistics */
static run_t chan_run(const chan_t *c, dvbs_rate_t rxrate, uint32_t blk)
{
    static dvbs_rx_t rx;
    run_t o; memset(&o, 0, sizeof o);
    uint32_t n; int16_t *x = chan_make(c, &n);
    o.c.npackets = c->npackets; o.c.rx = &rx;
    if (dvbs_rx_init(&rx, (uint32_t)c->fs, (uint32_t)c->rs, rxrate, chk_cb, &o.c)) { free(x); o.c.bad = 1; return o; }
    if (c->bits == 8) {
        int8_t *b = malloc(2 * n);
        for (uint32_t i = 0; i < 2 * n; i++) b[i] = (int8_t)x[i];
        for (uint32_t i = 0; i < n; i += blk) dvbs_rx_s8(&rx, b + 2 * i, n - i < blk ? n - i : blk);
        free(b);
    } else {
        for (uint32_t i = 0; i < n; i += blk) dvbs_rx_s16(&rx, x + 2 * i, n - i < blk ? n - i : blk);
    }
    dvbs_rx_stats(&rx, &o.st);
    free(x); return o;
}
#endif
