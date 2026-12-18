/* open705 product firmware - SSTV receiver (dgx.h). GPL-3.0-or-later, own implementation.
 *
 * Signal: FM tones, 1200 Hz sync, 1500 Hz black .. 2300 Hz white; the VIS header (leader 1900 Hz 300 ms, break 1200 Hz 10 ms, leader
 * 300 ms, start bit 1200 Hz 30 ms, 7 data bits LSB first 1100 Hz = 1 / 1300 Hz = 0 30 ms each, even parity, stop bit 1200 Hz) names
 * the mode. Mode timings (the published ones, e.g. JL Barber "Proposal for SSTV mode specifications", Dayton 2000):
 *   Martin M1 / M2      sync 4.862, porch 0.572, G B R scans of 146.432 / 73.216 ms, each followed by 0.572 ms   320 x 256
 *   Scottie S1 / S2 / DX  (a 9 ms sync once after the VIS) sep 1.5, G, sep 1.5, B, sync 9, porch 1.5, R; scans 138.24 / 88.064
 *                       / 345.6 ms                                                                               320 x 256
 *   Robot 36            sync 9, porch 3, Y 88, separator 4.5 (1500 Hz: R-Y follows, 2300 Hz: B-Y), porch 1.5, chroma 44 ms
 *                       (the other chroma from the line before)                                                  320 x 240
 *   Robot 72            sync 9, porch 3, Y 138, sep 4.5, porch 1.5, R-Y 69, sep 4.5, porch 1.5, B-Y 69 ms          320 x 240
 *   PD90 / PD120 / PD180  sync 20, porch 2.08, Y(odd row), R-Y, B-Y, Y(even row) scans of 170.24 / 121.6 / 183.04 ms:
 *                       two rows a line                                                                          320 x 256 / 640 x 496
 * Receiver: the IQ (12 kS/s; LSB below 10 MHz by custom: conj) -> dgx_fmd (centre 1700 Hz, 1500 Hz low pass) -> the frequency a
 * sample. The VIS from 1 ms means; the picture timed from the end of the VIS stop bit with the mode's line length; every line's
 * sync (its falling edge into 1200 Hz) pulls the line start towards it (a quarter of the error: clock differences of the
 * transmitter - slant - and the VIS timing error go away within a few lines). Pixels = the mean frequency over each pixel's time.
 * YCrCb modes: R = Y + 1.402 (Cr - 128), G = Y - 0.344 (Cb - 128) - 0.714 (Cr - 128), B = Y + 1.772 (Cb - 128).
 * A picture ends after its last line, at a new VIS, or when no sync came for 4 lines (the signal went away). Lines: "SSTV <mode>
 * (VIS n)" at the start, "SSTV <mode> done, <rows> rows" at the end; freq = 1900 (the leader), aux = the VIS code. */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

#define FS      12000.0
#define MODE_ID 0x44
#ifndef SSTV_EDGE
#define SSTV_EDGE 1.25f              /* the sync edge seen (1 ms means through 1350 Hz) this long after the line start the pixels need (ms):
                                     * measured, the mean picture error against 0 .. 2 ms: Robot 36 best at 1.5, Martin M1 at 1.0 */
#endif
#ifndef SSTV_BW
#define SSTV_BW 1500.0f              /* the low pass of the FM demodulator (Hz) */
#endif
enum { K_SYNC = 1, K_PORCH, K_SCAN, K_SEP };       /* segment kinds; K_SEP: Robot 36's separator (its tone names the chroma) */
struct seg { uint8_t kind, ch; float ms; };
struct dgx_sstv_mode {
    uint8_t vis; const char *name; uint16_t w, h; uint8_t rows_per_line, ycc, nseg; float pre_ms;
    struct seg s[12];
};
/* channels: RGB modes 0 = R, 1 = G, 2 = B; YCrCb modes 0 = Y (first row), 1 = R-Y, 2 = B-Y, 3 = Y (second row: PD) */
static const struct dgx_sstv_mode modes[] = {
    { 44, "Martin M1", 320, 256, 1, 0, 8, 0.0f, { { K_SYNC, 0, 4.862f }, { K_PORCH, 0, 0.572f }, { K_SCAN, 1, 146.432f }, { K_PORCH, 0, 0.572f },
                                                  { K_SCAN, 2, 146.432f }, { K_PORCH, 0, 0.572f }, { K_SCAN, 0, 146.432f }, { K_PORCH, 0, 0.572f } } },
    { 40, "Martin M2", 320, 256, 1, 0, 8, 0.0f, { { K_SYNC, 0, 4.862f }, { K_PORCH, 0, 0.572f }, { K_SCAN, 1, 73.216f }, { K_PORCH, 0, 0.572f },
                                                  { K_SCAN, 2, 73.216f }, { K_PORCH, 0, 0.572f }, { K_SCAN, 0, 73.216f }, { K_PORCH, 0, 0.572f } } },
    { 60, "Scottie S1", 320, 256, 1, 0, 7, 9.0f, { { K_PORCH, 0, 1.5f }, { K_SCAN, 1, 138.24f }, { K_PORCH, 0, 1.5f }, { K_SCAN, 2, 138.24f },
                                                   { K_SYNC, 0, 9.0f }, { K_PORCH, 0, 1.5f }, { K_SCAN, 0, 138.24f } } },
    { 56, "Scottie S2", 320, 256, 1, 0, 7, 9.0f, { { K_PORCH, 0, 1.5f }, { K_SCAN, 1, 88.064f }, { K_PORCH, 0, 1.5f }, { K_SCAN, 2, 88.064f },
                                                   { K_SYNC, 0, 9.0f }, { K_PORCH, 0, 1.5f }, { K_SCAN, 0, 88.064f } } },
    { 76, "Scottie DX", 320, 256, 1, 0, 7, 9.0f, { { K_PORCH, 0, 1.5f }, { K_SCAN, 1, 345.6f }, { K_PORCH, 0, 1.5f }, { K_SCAN, 2, 345.6f },
                                                   { K_SYNC, 0, 9.0f }, { K_PORCH, 0, 1.5f }, { K_SCAN, 0, 345.6f } } },
    { 8, "Robot 36", 320, 240, 1, 1, 6, 0.0f, { { K_SYNC, 0, 9.0f }, { K_PORCH, 0, 3.0f }, { K_SCAN, 0, 88.0f }, { K_SEP, 0, 4.5f },
                                                { K_PORCH, 0, 1.5f }, { K_SCAN, 1, 44.0f } } },
    { 12, "Robot 72", 320, 240, 1, 1, 9, 0.0f, { { K_SYNC, 0, 9.0f }, { K_PORCH, 0, 3.0f }, { K_SCAN, 0, 138.0f }, { K_PORCH, 0, 4.5f },
                                                 { K_PORCH, 0, 1.5f }, { K_SCAN, 1, 69.0f }, { K_PORCH, 0, 4.5f }, { K_PORCH, 0, 1.5f }, { K_SCAN, 2, 69.0f } } },
    { 99, "PD90", 320, 256, 2, 1, 6, 0.0f, { { K_SYNC, 0, 20.0f }, { K_PORCH, 0, 2.08f }, { K_SCAN, 0, 170.24f }, { K_SCAN, 1, 170.24f },
                                            { K_SCAN, 2, 170.24f }, { K_SCAN, 3, 170.24f } } },
    { 95, "PD120", 640, 496, 2, 1, 6, 0.0f, { { K_SYNC, 0, 20.0f }, { K_PORCH, 0, 2.08f }, { K_SCAN, 0, 121.6f }, { K_SCAN, 1, 121.6f },
                                             { K_SCAN, 2, 121.6f }, { K_SCAN, 3, 121.6f } } },
    { 96, "PD180", 640, 496, 2, 1, 6, 0.0f, { { K_SYNC, 0, 20.0f }, { K_PORCH, 0, 2.08f }, { K_SCAN, 0, 183.04f }, { K_SCAN, 1, 183.04f },
                                             { K_SCAN, 2, 183.04f }, { K_SCAN, 3, 183.04f } } },
};
#define NMODES (sizeof modes / sizeof modes[0])

static float line_ms(const struct dgx_sstv_mode *m) { float t = 0.0f; uint32_t i; for (i = 0; i < m->nseg; i++) t += m->s[i].ms; return t; }
static float sync_at(const struct dgx_sstv_mode *m) { float t = 0.0f; uint32_t i; for (i = 0; i < m->nseg && m->s[i].kind != K_SYNC; i++) t += m->s[i].ms; return t; }
static uint8_t lum(float f) { float v = (f - 1500.0f) * (255.0f / 800.0f); return (uint8_t)(v < 0.0f ? 0 : v > 255.0f ? 255 : v + 0.5f); }
static uint8_t clip(float v) { return (uint8_t)(v < 0.0f ? 0 : v > 255.0f ? 255 : v + 0.5f); }

int dgx_sstv_init(dgx_sstv_t *d, int sub, dgx_img_t *img, digi_result_fn fn, void *user)
{
    if (sub & ~DGX_SSTV_LSB) return DIGI_ERR_ARG;
    memset(d, 0, sizeof *d);
    dgx_fmd_init(&d->fm, 1700.0f, SSTV_BW, (sub & DGX_SSTV_LSB) != 0);
    d->img = img; d->on_result = fn; d->user = user;
    d->prevf1 = 1500.0f;
    return 0;
}

static void say(dgx_sstv_t *d, const char *t, int vis) { dgx_emit(d->on_result, d->user, MODE_ID, t, 1900.0f, 0.0f, vis, 0); }

static void pic_end(dgx_sstv_t *d)
{
    char t[44];
    if (!d->m) return;
    dgx_fmt(t, sizeof t, "SSTV %s done, %u rows", d->m->name, (unsigned)d->img->rows);
    dgx_img_end(d->img);
    say(d, t, d->m->vis);
    d->m = 0; d->pictures++;
}

/* the line (pair) just ended: its pixels -> picture rows */
static void line_out(dgx_sstv_t *d)
{
    const struct dgx_sstv_mode *m = d->m;
    uint8_t v[4][640], r[640], g[640], b[640];
    uint32_t c, x, W = m->w, y = d->line * m->rows_per_line;
    for (c = 0; c < 4u; c++) for (x = 0; x < W; x++) {
        uint16_t k = d->scnt[c][x];
        v[c][x] = k ? lum(d->sacc[c][x] / (float)k) : (uint8_t)(c && m->ycc ? 128 : 0);
        if (!k && c && m->ycc && x) v[c][x] = v[c][x - 1u];
    }
    if (!m->ycc) { dgx_img_row(d->img, y, v[0], v[1], v[2], W); }
    else {
        uint32_t rr;
        if (m->vis == 8) {                                   /* Robot 36: chroma alternates; channel 1 holds this line's */
            uint8_t *dst = d->by_vote > 0 ? d->cr_by : d->by_vote < 0 ? d->cr_ry : d->line & 1u ? d->cr_by : d->cr_ry;
            memcpy(dst, v[1], W);
            memcpy(v[1], d->cr_ry, W); memcpy(v[2], d->cr_by, W);
        }
        for (rr = 0; rr < m->rows_per_line; rr++) {
            const uint8_t *Y = rr ? v[3] : v[0];
            for (x = 0; x < W; x++) {
                float yy = Y[x], cr = (float)v[1][x] - 128.0f, cb = (float)v[2][x] - 128.0f;
                r[x] = clip(yy + 1.402f * cr); g[x] = clip(yy - 0.344f * cb - 0.714f * cr); b[x] = clip(yy + 1.772f * cb);
            }
            dgx_img_row(d->img, y + rr, r, g, b, W);
        }
    }
    memset(d->sacc, 0, sizeof d->sacc); memset(d->scnt, 0, sizeof d->scnt);
    d->by_vote = 0;
}

static void pic_start(dgx_sstv_t *d, const struct dgx_sstv_mode *m, uint32_t t_end_vis)
{
    char t[44];
    if (d->m) pic_end(d);
    d->m = m;
    d->spl = line_ms(m) * FS / 1000.0;
    d->line0 = (double)t_end_vis + m->pre_ms * FS / 1000.0;
    d->line = 0; d->nosync = 0; d->by_vote = 0; d->sync_t = d->sync_next = -1e9f;
    memset(d->sacc, 0, sizeof d->sacc); memset(d->scnt, 0, sizeof d->scnt);
    memset(d->cr_ry, 128, sizeof d->cr_ry); memset(d->cr_by, 128, sizeof d->cr_by);
    dgx_img_begin(d->img, m->w, m->h, m->name);
    dgx_fmt(t, sizeof t, "SSTV %s (VIS %u)", m->name, (unsigned)m->vis);
    say(d, t, m->vis);
}

/* the VIS state machine on 1 ms means */
static void vis_ms(dgx_sstv_t *d, float f)
{
    uint32_t now = d->n, i;
    float f10 = 0.0f;
    d->f10b[d->f10p++ % 10u] = f;                         /* the 10 ms mean (the leader and the edges: robust in noise) */
    for (i = 0; i < 10u; i++) f10 += d->f10b[i];
    f10 *= 0.1f;
    if (d->vst == 0 || d->vst == 1) {
        if (f10 > 1820.0f && f10 < 1980.0f) { d->lead_ms++; d->vst = 1; d->miss = 0; return; }
        if (d->vst == 1 && d->lead_ms >= (d->m ? 250u : 150u) && f10 < 1550.0f && f10 > 1000.0f) {   /* (during a picture: a longer leader - the picture's own 1900 Hz areas are no VIS) */   /* into 1200 Hz: the break or the start bit */
            d->vst = 2; d->t_start = now - (uint32_t)(5.0 * FS / 1000.0);   /* (the 10 ms mean crosses half way 5 ms after the edge) */
            memset(d->vacc, 0, sizeof d->vacc); memset(d->vn, 0, sizeof d->vn);
            return;
        }
        if (d->vst == 1 && ++d->miss <= 20u) return;      /* (clicks: up to 20 ms of the leader may look wrong) */
        d->vst = 0; d->lead_ms = 0;
        return;
    }
    {
        float t = (float)(now - d->t_start) * (float)(1000.0 / FS);   /* ms since the start bit began */
        int k = (int)(t / 30.0f);
        float in = t - (float)k * 30.0f;
        if (k == 0 && t > 19.0f && t < 25.0f && f10 > 1700.0f) { d->vst = 1; d->miss = 0; return; }   /* the 10 ms break, not the start bit: the leader again */
        if (k >= 0 && k < 10 && in > 6.0f && in < 24.0f) { d->vacc[k] += f; d->vn[k]++; }
        if (k >= 10) {                                    /* stop bit taken: decode */
            uint32_t code = 0, par = 0; int ok = 1;
            float fb[10];
            for (i = 0; i < 10u; i++) fb[i] = d->vn[i] ? d->vacc[i] / (float)d->vn[i] : 0.0f;
            if (fb[0] > 1260.0f || fb[0] < 1140.0f || fb[9] > 1260.0f || fb[9] < 1140.0f) ok = 0;
            for (i = 0; i < 8u && ok; i++) {
                float v = fb[1 + i];
                if (v < 1040.0f || v > 1360.0f) ok = 0;
                if (v < 1200.0f) { if (i < 7u) code |= 1u << i; par ^= 1u; }
            }
            if (ok && par == 0u) {                        /* even parity over the 8 bits */
                for (i = 0; i < NMODES; i++) if (modes[i].vis == code) { pic_start(d, &modes[i], d->t_start + (uint32_t)(300.0 * FS / 1000.0)); break; }
                if (i == NMODES) { char tx[44]; dgx_fmt(tx, sizeof tx, "SSTV VIS %u: not a mode of this decoder", (unsigned)code); say(d, tx, (int)code); }
            } else d->vis_bad++;
            d->vst = 0; d->lead_ms = 0;
        }
    }
}

/* one frequency sample of the picture */
static void pic_sample(dgx_sstv_t *d, float f)
{
    const struct dgx_sstv_mode *m = d->m;
    double tl = ((double)d->n - d->line0) * (1000.0 / FS);   /* ms into the line */
    float t, acc = 0.0f;
    uint32_t i;
    if (tl < 0.0) return;
    if (tl >= line_ms(m)) {                                   /* the line ended */
        float sa = sync_at(m);
        line_out(d);
        if (d->sync_t > -1e8f) {                              /* pull the timing towards the sync seen */
            float e = d->sync_t - sa;
            d->line0 += (d->line < 4u ? 0.6 : 0.25) * e * FS / 1000.0;   /* (the first lines: the VIS timing error, larger) */
            d->nosync = 0;
        } else if (++d->nosync >= 4u && d->line > 2u) { d->line++; pic_end(d); return; }   /* the signal went away */
        d->sync_t = d->sync_next > -1e8f ? d->sync_next : -1e9f;   /* (an edge seen early, at the end of this line) */
        d->sync_next = -1e9f;
        d->line0 += d->spl;
        d->line++;
        if (d->line * m->rows_per_line >= m->h) { pic_end(d); return; }
        tl = ((double)d->n - d->line0) * (1000.0 / FS);
        if (tl < 0.0) return;
    }
    t = (float)tl;
    /* the sync's falling edge: the 1 ms mean drops through 1350 Hz within +-4 ms of where it belongs (the 1 ms mean is ~0.5 ms late);
     * a sync at the start of a line (Martin, Robot, PD) may come at the end of the line before when the timing is late */
    if (d->n1 == 0 && d->prevf1 >= 1350.0f && d->f1 < 1350.0f) {
        float sa = sync_at(m), L = line_ms(m), te = t - SSTV_EDGE, wdw = d->line < 4u ? 12.0f : 4.0f;
        if (d->sync_t < -1e8f && te > sa - wdw && te < sa + wdw) d->sync_t = te;
        else if (d->sync_next < -1e8f && te - L > sa - wdw && te - L < sa + wdw) d->sync_next = te - L;
    }
    for (i = 0; i < m->nseg; i++) {
        const struct seg *s = &m->s[i];
        if (t < acc + s->ms) {
            if (s->kind == K_SCAN) {
                uint32_t x = (uint32_t)((t - acc) / s->ms * (float)m->w);
                if (x < m->w) { d->sacc[s->ch][x] += f; d->scnt[s->ch][x]++; }
            } else if (s->kind == K_SEP && t - acc > 1.0f && t - acc < s->ms - 1.0f) {
                d->by_vote += f > 1900.0f ? 1 : -1;            /* Robot 36: 1500 Hz = R-Y follows, 2300 Hz = B-Y */
            }
            break;
        }
        acc += s->ms;
    }
}

void dgx_sstv_feed(dgx_sstv_t *d, const int32_t *iq, uint32_t npairs)
{
    uint32_t i;
    for (i = 0; i < npairs; i++) {
        float f = dgx_fmd_step(&d->fm, (float)iq[2u * i], (float)iq[2u * i + 1u]);
        if (f < 900.0f) f = 900.0f;
        if (f > 2500.0f) f = 2500.0f;
        d->acc1 += f;
        if (++d->n1 == 12u) {                                 /* a 1 ms mean */
            d->prevf1 = d->f1; d->f1 = d->acc1 / 12.0f; d->acc1 = 0.0f; d->n1 = 0;
            vis_ms(d, d->f1);
        }
        if (d->m) pic_sample(d, f);
        d->n++;
    }
}
