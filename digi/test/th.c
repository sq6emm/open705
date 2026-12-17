/* th.c - host test harness, see th.h */
#define _GNU_SOURCE
#include "th.h"
#include <time.h>

int th_fail, th_pass;

static uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
static uint64_t next(th_rng_t *r)                 /* xoroshiro128+ */
{
    uint64_t s0 = r->s[0], s1 = r->s[1], res = s0 + s1;
    s1 ^= s0; r->s[0] = rotl(s0, 24) ^ s1 ^ (s1 << 16); r->s[1] = rotl(s1, 37);
    return res;
}
void th_seed(th_rng_t *r, uint64_t seed)
{
    uint64_t z = seed + 0x9E3779B97F4A7C15ull;
    for (int i = 0; i < 2; i++) { z ^= z >> 30; z *= 0xBF58476D1CE4E5B9ull; z ^= z >> 27; z *= 0x94D049BB133111EBull; z ^= z >> 31; r->s[i] = z; z += 0x9E3779B97F4A7C15ull; }
    r->have = 0;
    for (int i = 0; i < 8; i++) next(r);
}
double th_uniform(th_rng_t *r) { return (double)(next(r) >> 11) * (1.0 / 9007199254740992.0); }
double th_gauss(th_rng_t *r)
{
    if (r->have) { r->have = 0; return r->spare; }
    double u, v, q;
    do { u = 2.0 * th_uniform(r) - 1.0; v = 2.0 * th_uniform(r) - 1.0; q = u * u + v * v; } while (q >= 1.0 || q == 0.0);
    q = sqrt(-2.0 * log(q) / q);
    r->spare = v * q; r->have = 1;
    return u * q;
}

void th_scene_init(th_scene_t *s, double fs, double seconds, int iq, double sigma)
{
    s->fs = fs; s->iq = iq; s->sigma = sigma;
    s->n = (uint32_t)(fs * seconds + 0.5);
    s->x = calloc((size_t)s->n * (iq ? 2 : 1), sizeof(float));
    if (!s->x) { fprintf(stderr, "out of memory\n"); exit(2); }
}
void th_scene_free(th_scene_t *s) { free(s->x); s->x = 0; }

double th_amp(const th_scene_t *s, double snr_db)
{
    double snr = pow(10.0, snr_db / 10.0);
    /* real: (A^2/2) / (sigma^2 * 2500 / (fs/2));   IQ: A^2 / (2 sigma^2 * 2500 / fs) */
    return s->sigma * sqrt((s->iq ? 2.0 : 4.0) * snr * 2500.0 / s->fs);
}

int th_scene_add(th_scene_t *s, const digi_txmsg_t *m, double f0, double t0, double snr_db)
{
    digi_mod_t mod;
    const float ref = 16384.0f;
    int rc = digi_mod_init(&mod, m, s->fs, f0, ref);
    if (rc) return rc;
    double a = th_amp(s, snr_db) / ref;
    int64_t i0 = (int64_t)floor(t0 * s->fs + 0.5);
    int16_t buf[2 * 1024];
    int64_t pos = i0;
    for (;;) {
        uint32_t k = s->iq ? digi_mod_iq(&mod, buf, 1024) : digi_mod_audio(&mod, buf, 1024);
        if (!k) break;
        for (uint32_t i = 0; i < k; i++, pos++) {
            if (pos < 0 || pos >= (int64_t)s->n) continue;
            if (s->iq) { s->x[2 * pos] += (float)(a * buf[2 * i]); s->x[2 * pos + 1] += (float)(a * buf[2 * i + 1]); }
            else s->x[pos] += (float)(a * buf[i]);
        }
    }
    return 0;
}

void th_scene_add_tone(th_scene_t *s, double f, double amp, double t0, double t1)
{
    int64_t a = (int64_t)(t0 * s->fs), b = (int64_t)(t1 * s->fs);
    if (a < 0) a = 0;
    if (b > (int64_t)s->n) b = s->n;
    for (int64_t i = a; i < b; i++) {
        double ph = 2.0 * M_PI * f * (double)i / s->fs;
        if (s->iq) { s->x[2 * i] += (float)(amp * cos(ph)); s->x[2 * i + 1] += (float)(amp * sin(ph)); }
        else s->x[i] += (float)(amp * sin(ph));
    }
}

void th_scene_noise(th_scene_t *s, th_rng_t *r)
{
    uint32_t n = s->n * (s->iq ? 2u : 1u);
    for (uint32_t i = 0; i < n; i++) s->x[i] += (float)(s->sigma * th_gauss(r));
}

int16_t *th_scene_s16(const th_scene_t *s, uint32_t *clipped)
{
    uint32_t n = s->n * (s->iq ? 2u : 1u), c = 0;
    int16_t *o = malloc((size_t)n * sizeof *o);
    for (uint32_t i = 0; i < n; i++) {
        double v = floor((double)s->x[i] + 0.5);
        if (v > 32767) { v = 32767; c++; } else if (v < -32768) { v = -32768; c++; }
        o[i] = (int16_t)v;
    }
    if (clipped) *clipped = c;
    return o;
}

void th_collect(void *user, const digi_result_t *r)
{
    th_results_t *t = user;
    if (t->n < (int)(sizeof t->r / sizeof t->r[0])) t->r[t->n++] = *r;
}
int th_find(const th_results_t *res, const char *text)
{
    for (int i = 0; i < res->n; i++) if (!strcmp(res->r[i].text, text)) return i;
    return -1;
}

uint32_t th_run(const th_scene_t *s, digi_in_t in, float center_hz, digi_pdec_t *d, uint32_t budget, int steps)
{
    digi_fe_t fe;
    uint32_t worked = 0, blk = (uint32_t)(s->fs / 20.0), ch = s->iq ? 2u : 1u;
    int16_t *x = th_scene_s16(s, 0);
    int16_t *o = malloc(sizeof(int16_t) * (blk + 16));
    if (digi_fe_init(&fe, in, center_hz, 0.0f)) { fprintf(stderr, "fe init failed\n"); exit(2); }
    for (uint32_t i = 0; i < s->n; i += blk) {
        uint32_t k = s->n - i < blk ? s->n - i : blk;
        uint32_t no = digi_fe_run(&fe, x + (size_t)i * ch, k, o);
        digi_pdec_feed(d, o, no);
        for (int j = 0; j < steps; j++) if (digi_pdec_step(d, budget) == DIGI_BUSY) worked++; else break;
    }
    for (uint32_t guard = 0; guard < 100000000u && digi_pdec_step(d, budget) == DIGI_BUSY; guard++) worked++;
    free(x); free(o);
    return worked;
}

int16_t *th_fe(const th_scene_t *s, digi_in_t in, float center_hz, uint32_t *nout)
{
    digi_fe_t fe;
    int16_t *x = th_scene_s16(s, 0);
    digi_fe_init(&fe, in, center_hz, 0.0f);
    int16_t *o = malloc(sizeof(int16_t) * digi_fe_max_out(&fe, s->n));
    *nout = digi_fe_run(&fe, x, s->n, o);
    free(x);
    return o;
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
int16_t *th_wav_read(const char *path, uint32_t *rate, uint32_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t h[12];
    int16_t *out = 0;
    uint32_t ch = 1, bits = 16;
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) { fclose(f); return 0; }
    for (;;) {
        uint8_t c[8];
        if (fread(c, 1, 8, f) != 8) break;
        uint32_t len = rd32(c + 4);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t fm[40] = { 0 };
            uint32_t k = len < sizeof fm ? len : sizeof fm;
            if (fread(fm, 1, k, f) != k) break;
            if (len > k) fseek(f, (long)(len - k), SEEK_CUR);
            ch = fm[2] | fm[3] << 8; *rate = rd32(fm + 4); bits = fm[14] | fm[15] << 8;
            if (bits != 16 || ch < 1) break;
        } else if (!memcmp(c, "data", 4)) {
            uint32_t frames = len / (2 * ch);
            int16_t *raw = malloc((size_t)frames * ch * 2);
            frames = (uint32_t)fread(raw, 2 * ch, frames, f);
            out = malloc((size_t)frames * 2 + 2);
            for (uint32_t i = 0; i < frames; i++) out[i] = raw[i * ch];
            free(raw);
            *n = frames;
            break;
        } else fseek(f, (long)(len + (len & 1)), SEEK_CUR);
    }
    fclose(f);
    return out;
}
int th_wav_write(const char *path, const int16_t *x, uint32_t n, uint32_t rate)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint32_t dl = n * 2, v;
    fwrite("RIFF", 1, 4, f); v = 36 + dl; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); uint16_t w = 1; fwrite(&w, 2, 1, f); fwrite(&w, 2, 1, f);
    fwrite(&rate, 4, 1, f); v = rate * 2; fwrite(&v, 4, 1, f); w = 2; fwrite(&w, 2, 1, f); w = 16; fwrite(&w, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&dl, 4, 1, f); fwrite(x, 2, n, f);
    fclose(f);
    return 0;
}

int th_summary(const char *name)
{
    printf("%s: %d checks, %d failed\n", name, th_pass + th_fail, th_fail);
    return th_fail ? 1 : 0;
}
double th_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}
