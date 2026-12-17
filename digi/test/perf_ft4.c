/* perf_ft4.c - FT4 decoder cost: x86 time per period, poll calls and the longest gap between polls, work area
 * touched (high-water mark by pre-filling), through ft4_decode directly (8 kS/s) and the stack peak through the engine.
 * Usage: perf_ft4 [reps]     Host only. */
#include "th.h"
#include "ft4dec.h"

typedef struct { const int16_t *x; uint32_t n; } buf_t;
static int buf_read(void *ctx, uint32_t start, float *out, uint32_t n)
{
    const buf_t *b = ctx;
    if (start >= b->n) return 0;
    if (n > b->n - start) n = b->n - start;
    for (uint32_t i = 0; i < n; i++) out[i] = (float)b->x[start + i] * (1.0f / 32768.0f);
    return (int)n;
}

static double t_last, gap_max, gap_sum;
static unsigned long polls;
static int hook(void)
{
    double t = th_now();
    if (polls) { double g = t - t_last; if (g > gap_max) gap_max = g; gap_sum += g; }
    polls++; t_last = t;
    return 0;
}

typedef struct { const char *msg; double f0, dt, snr; } sig_t;

static void run(const char *name, const sig_t *sg, int n, int reps, uint64_t seed)
{
    th_scene_t s; th_rng_t r;
    th_seed(&r, seed);
    th_scene_init(&s, 12000.0, 7.5, 0, 2000.0);
    for (int i = 0; i < n; i++) {
        digi_txmsg_t m;
        if (digi_tx_ft4(&m, sg[i].msg)) { printf("encode failed '%s'\n", sg[i].msg); exit(2); }
        th_scene_add(&s, &m, sg[i].f0, 0.5 + sg[i].dt, sg[i].snr);
    }
    th_scene_noise(&s, &r);
    uint32_t nout;
    int16_t *x = th_fe(&s, DIGI_IN_REAL_12K, 0, &nout);
    buf_t b = { x, nout };
    dsrc_t src = { &b, buf_read, nout < 52800 ? nout : 52800, 8000 };
    uint32_t wb = ft4_work_need(src.len);
    uint8_t *w = aligned_alloc(8, (wb + 7u) & ~7u);
    static ft4_result_t out[64];
    double best = 1e9, sum = 0;
    int rc = 0;
    for (int k = 0; k < reps; k++) {
        memset(w, 0xA5, wb);
        polls = 0; gap_max = gap_sum = 0;
        double t0 = th_now();
        rc = ft4_decode(&src, 0, 0, 0.5f, out, 64, w, wb, hook, 0);
        double dt = th_now() - t0;
        if (dt < best) best = dt;
        sum += dt;
    }
    uint32_t touched = 0;                                    /* last byte differing from the fill pattern */
    for (uint32_t i = wb; i > 0; i--) if (w[i - 1] != 0xA5) { touched = i; break; }
    printf("%-10s signals %2d decoded %2d: time %.1f ms (best %.1f), polls %lu, longest gap %.2f ms, mean gap %.3f ms, work %u B allocated, last touched byte %u\n",
           name, n, rc, 1e3 * sum / reps, 1e3 * best, polls, 1e3 * gap_max, 1e3 * gap_sum / (double)(polls ? polls : 1), wb, touched);
    free(w); free(x); th_scene_free(&s);
}

int main(int argc, char **argv)
{
    int reps = argc > 1 ? atoi(argv[1]) : 5;
    static const sig_t one[1] = { { "CQ SP6ABC JO81", 1200.0, 0.1, -10.0 } };
    static const sig_t ten[10] = {
        { "CQ SP6ABC JO81", 420.0, 0.0, -6.0 }, { "SP6ABC SR6LEG -07", 700.5, 0.1, -9.0 }, { "CQ DX OK1TLM JN79", 1000.0, -0.2, -12.0 },
        { "TNX 73 GL", 1330.2, 0.3, -7.0 }, { "W1AW K1ABC FN42", 1650.0, -0.1, -11.0 }, { "SP6ABC SR6LEG RR73", 1900.8, 0.05, -14.0 },
        { "CQ POTA SP6ABC JO81", 2200.0, 0.2, -8.0 }, { "K1ABC W9XYZ -07", 2480.4, -0.3, -13.0 }, { "CQ TEST K1ABC FN42", 2700.0, 0.15, -10.0 },
        { "SR6LEG SP6ABC 73", 2900.0, -0.05, -15.0 } };
    run("one", one, 1, reps, 1);
    run("ten", ten, 10, reps, 2);
    run("noise", one, 0, reps, 3);
    /* engine: stack peak */
    {
        static th_results_t res;
        th_scene_t s; th_rng_t r; digi_txmsg_t m; digi_pdec_t d;
        digi_pcfg_t c = { .on_result = th_collect, .user = &res };
        uint8_t *a = aligned_alloc(64, (DIGI_FT4_ARENA_REC + 63u) & ~63u);
        th_seed(&r, 9);
        th_scene_init(&s, 12000.0, 7.5, 0, 2000.0);
        for (int i = 0; i < 10; i++) { digi_tx_ft4(&m, one[0].msg); th_scene_add(&s, &m, 400.0 + 260.0 * i, 0.5, -8.0); }
        th_scene_noise(&s, &r);
        if (digi_ft4_init(&d, &c, a, DIGI_FT4_ARENA_REC)) { printf("init failed\n"); return 2; }
        th_run(&s, DIGI_IN_REAL_12K, 0, &d, 8, 2);
        printf("engine: results %d (same text, duplicates dropped), stack peak %u B, polls %u, arena %u\n", res.n, d.stats.stack_peak, d.stats.last_polls, DIGI_FT4_ARENA_REC);
        th_scene_free(&s); free(a);
    }
    return 0;
}
