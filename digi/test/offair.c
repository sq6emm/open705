/* offair.c - run a recording through the front end and one period decoder, as the firmware would.
 *   offair <ft8|wspr|jt4a..g|pi4> <file.wav> [utc_ms_of_first_sample] [ref.txt]
 * WAV: 16 bit, 8 / 12 / 48 kS/s (6 kS/s recordings are interpolated to 12 kS/s here first).  ref.txt (FT8):
 * jt9 output of the same file; prints how many of its messages were decoded.
 * Output: one line per decode, then  "<mode> <file>: decodes=<n> ref=<n> common=<n> ms=<decode time>". */
#include "th.h"

static th_results_t res;

static int16_t *up2(const int16_t *x, uint32_t n)        /* 6 k -> 12 k: zero stuffing + windowed-sinc half-band, 95 taps */
{
    enum { NT = 95 };
    double h[NT];
    for (int k = 0; k < NT; k++) {
        double t = k - (NT - 1) / 2.0, w = 0.54 - 0.46 * cos(2 * M_PI * k / (NT - 1));
        h[k] = (t == 0 ? 1.0 : sin(M_PI * t / 2.0) / (M_PI * t / 2.0)) * w;      /* cutoff fs/4, gain 2 at DC after stuffing */
    }
    int16_t *o = malloc(sizeof(int16_t) * 2 * n);
    for (uint32_t i = 0; i < 2 * n; i++) {
        double a = 0;
        for (int k = 0; k < NT; k++) { int64_t j = (int64_t)i - k + (NT - 1) / 2; if (j >= 0 && j < 2 * (int64_t)n && !(j & 1)) a += h[k] * x[j / 2]; }
        o[i] = (int16_t)fmax(-32768.0, fmin(32767.0, floor(a + 0.5)));
    }
    return o;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: offair mode file.wav [utc_ms] [ref.txt]\n"); return 2; }
    const char *mode = argv[1];
    uint32_t rate = 0, n = 0;
    int16_t *x = th_wav_read(argv[2], &rate, &n);
    if (!x) { fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }
    if (rate == 6000) { int16_t *y = up2(x, n); free(x); x = y; n *= 2; rate = 12000; }
    digi_in_t in = rate == 8000 ? DIGI_IN_REAL_8K : rate == 12000 ? DIGI_IN_REAL_12K : rate == 48000 ? DIGI_IN_REAL_48K : (digi_in_t)99;
    if (in == (digi_in_t)99) { fprintf(stderr, "%s: unsupported rate %u\n", argv[2], rate); return 2; }
    int kind = !strcmp(mode, "ft8") ? 0 : !strcmp(mode, "wspr") ? 1 : !strncmp(mode, "jt4", 3) ? 2 : !strcmp(mode, "pi4") ? 3 : -1;
    if (kind < 0) { fprintf(stderr, "unknown mode\n"); return 2; }
    static const uint32_t ab[4] = { DIGI_FT8_ARENA_REC, DIGI_WSPR_ARENA_REC, DIGI_JT4_ARENA_REC, DIGI_PI4_ARENA_REC };
    uint8_t *arena = aligned_alloc(64, (ab[kind] + 63u) & ~63u);
    digi_pdec_t d; digi_fe_t fe;
    digi_pcfg_t c = { .submode = kind == 2 && mode[3] ? mode[3] - 'a' : 0, .on_result = th_collect, .user = &res };
    if (kind == 0 && getenv("OFFAIR_PROF")) c.submode = atoi(getenv("OFFAIR_PROF"));       /* FT8 decoder profile */
    if (kind == 2 && c.submode >= 4) { c.f_lo = 300; c.f_hi = 1500; }                    /* wide sub-modes: tone 0 further down */
    int rc = kind == 0 ? digi_ft8_init(&d, &c, arena, ab[kind]) : kind == 1 ? digi_wspr_init(&d, &c, arena, ab[kind])
           : kind == 2 ? digi_jt4_init(&d, &c, arena, ab[kind]) : digi_pi4_init(&d, &c, arena, ab[kind]);
    if (rc) { fprintf(stderr, "init %d\n", rc); return 2; }
    if (argc > 3 && strcmp(argv[3], "-")) digi_pdec_set_time(&d, (uint32_t)strtoul(argv[3], 0, 10));
    digi_fe_init(&fe, in, 0, 0);
    uint32_t blk = rate / 10;
    int16_t *o = malloc(sizeof(int16_t) * (blk + 16));
    double t = 0;
    for (uint32_t i = 0; i < n; i += blk) {
        uint32_t k = n - i < blk ? n - i : blk;
        digi_pdec_feed(&d, o, digi_fe_run(&fe, x + i, k, o));
        double ta = th_now();
        while (digi_pdec_step(&d, 0x7fffffff) == DIGI_BUSY) { }
        t += th_now() - ta;
    }
    digi_pdec_flush(&d);                                   /* a recording that ends inside the capture window */
    { double ta = th_now(); while (digi_pdec_step(&d, 0x7fffffff) == DIGI_BUSY) { } t += th_now() - ta; }
    for (int i = 0; i < res.n; i++)
        printf("  %-22s snr %+5.1f  f %7.1f  dt %+5.2f  t %u\n", res.r[i].text, res.r[i].snr_db, res.r[i].freq_hz, res.r[i].dt_s, res.r[i].t_ms);
    int nref = 0, common = 0;
    static char refs[128][64]; int nrefs = 0;
    if (argc > 4) {
        FILE *f = fopen(argv[4], "r");
        char line[256];
        while (f && fgets(line, sizeof line, f)) {
            char *p = strchr(line, '~');
            if (!p) continue;
            p++; while (*p == ' ') p++;
            char *e = p + strlen(p);
            while (e > p && (e[-1] == ' ' || e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
            char *q = strstr(p, "  "); if (q) *q = 0;       /* drop jt9's trailing flags (a1, ?) */
            if (!*p) continue;
            nref++;
            if (nrefs < 128) snprintf(refs[nrefs++], sizeof refs[0], "%s", p);
            int hit = th_find(&res, p), rs = 0, rf = 0; float rdt = 0;
            if (hit >= 0) {
                common++;                                   /* jt9 line: time, SNR, DT, frequency */
                if (sscanf(line, "%*s %d %f %d", &rs, &rdt, &rf) == 3)
                    printf("  = common: refsnr %d dsnr %+.1f ddt %+.2f df %+.1f\n", rs, res.r[hit].snr_db - (float)rs, res.r[hit].dt_s - rdt, res.r[hit].freq_hz - (float)rf);
            } else printf("  - not decoded: %s\n", line);
        }
        if (f) fclose(f);
    }
    if (argc > 4)                                          /* decodes that the reference does not have: suspicious */
        for (int i = 0; i < res.n; i++) {
            int hit = 0;
            for (int k = 0; k < nrefs; k++) if (!strcmp(refs[k], res.r[i].text)) hit = 1;
            if (!hit) printf("  + not in the reference: %-22s snr %+5.1f  f %7.1f  dt %+5.2f\n", res.r[i].text, res.r[i].snr_db, res.r[i].freq_hz, res.r[i].dt_s);
        }
    const char *base = strrchr(argv[2], '/');
    printf("%s %s: decodes=%d ref=%d common=%d ms=%.0f\n", mode, base ? base + 1 : argv[2], res.n, nref, common, 1000.0 * t);
    return 0;
}
