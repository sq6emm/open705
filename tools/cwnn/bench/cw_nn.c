/* open705 tools/cwnn/bench: the neural CW reader (main/modules/cwnn/cwnn*.c, the firmware's code as is) on a raw s16
 * 8 kS/s file; one line per result: "t_s freq_hz wpm text" (spaces as '_').
 *   cw_nn file.s16 [st=N] [hold=0] [long=0] [stats=1]
 *   cw_nn --vec testvec.bin          the network alone against PyTorch (tools/cwnn/export.py): max |logit diff| */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cwnn.h"
#include "cwnn_priv.h"
#include "dg.h"

static double now_s;
uint32_t api_time_ms(void) { return (uint32_t)(now_s * 1000.0); }
void dg_cw_rows_put(const struct dg_line *l, int wpm);
static void on_res(void *u, const digi_result_t *r)
{
    char t[64]; size_t i;
    (void)u;
    for (i = 0; r->text[i] && i < sizeof t - 1; i++) t[i] = r->text[i] == ' ' ? '_' : r->text[i];
    t[i] = 0;
    printf("%.2f %.1f %d %s\n", now_s, r->freq_hz, (int)r->aux, t);
    {   /* the rows and the skimmer spots (dg/cwnn_rows.c, host build), a dial of 7.000 MHz */
        struct dg_line l; memset(&l, 0, sizeof l);
        l.audio_hz = (uint16_t)(r->freq_hz + 0.5f); l.rf_hz = 7000000u + l.audio_hz; l.snr = (int16_t)r->snr_db; l.mode = DG_CW;
        for (i = 0; r->text[i] && i < sizeof l.text - 1; i++) l.text[i] = r->text[i];
        dg_cw_rows_put(&l, (int)r->aux);
    }
}

static int vec(const char *path)
{
    FILE *f = fopen(path, "rb");
    uint32_t hdr[3], T, K, V, t, i, nout = 0;
    float *x, *ref, *mem, lg[CWNN_MAXV], *scr, md = 0.0f;
    cwnn_net_t n; cwnn_ns_t s;
    int agree = 0;
    if (!f || fread(hdr, 4, 3, f) != 3) return 2;
    T = hdr[0]; K = hdr[1]; V = hdr[2];
    x = malloc(T * K * 4); ref = malloc(T * V * 4);
    if (fread(x, 4, T * K, f) != T * K || fread(ref, 4, (T - 4) * V, f) != (T - 4) * V) return 2;
    mem = malloc(cwnn_net_bytes(cwnn_weights, cwnn_weights_len));
    if (cwnn_net_load(&n, cwnn_weights, cwnn_weights_len, mem, cwnn_net_bytes(cwnn_weights, cwnn_weights_len) / 4)) { printf("bad blob\n"); return 3; }
    if (n.v != V || n.k != K) { printf("shape mismatch\n"); return 3; }
    cwnn_ns_init(&n, &s, malloc(cwnn_ns_floats(&n) * 4));
    scr = malloc(CWNN_SCRATCH_FLOATS * 4);
    for (t = 0; t < T; t++) {
        if (!cwnn_ns_push(&n, &s, x + t * K, lg, scr)) continue;
        {
            const float *r = ref + nout * V;
            uint32_t bc = 0, br = 0;
            for (i = 0; i < V; i++) {
                float dd = lg[i] - r[i];
                if (dd < 0) dd = -dd;
                if (dd > md) md = dd;
                if (lg[i] > lg[bc]) bc = i;
                if (r[i] > r[br]) br = i;
            }
            agree += bc == br;
        }
        nout++;
    }
    printf("net: %u params, %u frames compared, max |logit diff| %.6f, argmax agree %d/%u\n", n.params, nout, md, agree, nout);
    return md < 1e-3f ? 0 : 1;
}

int main(int argc, char **argv)
{
    FILE *f; static int16_t buf[400]; size_t n; uint64_t tot = 0;
    cwnn_cfg_t c; void *mem; cwnn_t *d; int i, stats = 0;
    clock_t t0;
    if (argc > 2 && !strcmp(argv[1], "--vec")) return vec(argv[2]);
    if (argc > 4 && !strcmp(argv[1], "--feat")) {     /* --feat file.s16 hz out.f32: the normalised strips (<= 30 s of audio) */
        extern uint32_t cwnn_debug_strips(cwnn_t *d, float hz, float *out, uint32_t max);
        float *o = malloc(CWNN_RING * CWNN_K * 4); uint32_t k;
        memset(&c, 0, sizeof c);
        mem = malloc(cwnn_bytes() + 16); cwnn_init(mem, cwnn_bytes() + 16, &c); d = cwnn_of(mem);
        if (!(f = fopen(argv[2], "rb"))) return 2;
        while ((n = fread(buf, 2, 400, f)) > 0 && tot < 8000u * 29u) { cwnn_feed(d, buf, (uint32_t)n); tot += n; while (cwnn_step(d, 8) == DIGI_BUSY) ; }
        k = cwnn_debug_strips(d, (float)atof(argv[3]), o, CWNN_RING);
        f = fopen(argv[4], "wb"); fwrite(o, 4, k * CWNN_K, f); fclose(f);
        printf("%u frames\n", k);
        return 0;
    }
    if (argc < 2 || !(f = fopen(argv[1], "rb"))) { fprintf(stderr, "usage: cw_nn file.s16 [st=N] [hold=0]\n"); return 2; }
    memset(&c, 0, sizeof c);
    c.on_result = on_res;
    for (i = 2; i < argc; i++) {
        if (!strncmp(argv[i], "st=", 3)) c.max_stations = (uint32_t)atoi(argv[i] + 3);
        if (!strcmp(argv[i], "hold=0")) c.flags |= CWNN_F_NO_HOLD;
        if (!strcmp(argv[i], "hold=all")) c.flags |= CWNN_F_HOLD_ALL;
        if (!strcmp(argv[i], "junk=0")) c.flags |= CWNN_F_NO_JUNK;
        if (!strncmp(argv[i], "wl=", 3)) c.wide_ok = (uint32_t)atoi(argv[i] + 3);
        if (!strncmp(argv[i], "wz=", 3)) c.wide_z = (float)atof(argv[i] + 3);
        if (!strncmp(argv[i], "mc=", 3)) c.min_chars = (uint32_t)atoi(argv[i] + 3);
        if (!strncmp(argv[i], "no=", 3)) c.narrow_ok = (uint32_t)atoi(argv[i] + 3);
        if (!strncmp(argv[i], "ld=", 3)) c.long_decim = (uint32_t)atoi(argv[i] + 3);
        if (!strncmp(argv[i], "lw=", 3)) c.long_wmask = (uint32_t)strtoul(argv[i] + 3, 0, 0);
        if (!strcmp(argv[i], "long=0")) c.flags |= CWNN_F_NO_LONG;
        if (!strcmp(argv[i], "stats=1")) stats = 1;
    }
    mem = malloc(cwnn_bytes() + 16);
    if (cwnn_init(mem, cwnn_bytes() + 16, &c)) { fprintf(stderr, "init failed\n"); return 3; }
    d = cwnn_of(mem);
    t0 = clock();
    while ((n = fread(buf, 2, 400, f)) > 0) {
        cwnn_feed(d, buf, (uint32_t)n); tot += n; now_s = tot / 8000.0;
        while (cwnn_step(d, 8) == DIGI_BUSY) ;
    }
    cwnn_flush(d);
    {
        struct dg_cwspot sp[DG_CWSPOTS]; int k = dg_cw_spots(sp, DG_CWSPOTS, 0);
        for (i = 0; i < k; i++) printf("#SPOT %u %s %s %u %d %u\n", sp[i].rf_hz, sp[i].call, sp[i].kw, sp[i].hz, sp[i].snr, sp[i].wpm);
    }
    if (stats) {
        struct cwnn_stat s;
        cwnn_stats(d, &s);
        fprintf(stderr, "frames %u net_frames %u stations %u results %u dropped %u cpu %.2f s for %.1f s audio, mem %u bytes\n",
                s.frames, s.net_frames, s.stations, s.results, s.dropped, (double)(clock() - t0) / CLOCKS_PER_SEC, tot / 8000.0, cwnn_bytes());
    }
    return 0;
}
