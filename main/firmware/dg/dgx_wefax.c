/* open705 product firmware - HF weather fax (WEFAX) receiver (dgx.h). GPL-3.0-or-later, own implementation.
 *
 * Signal (WMO / ITU-T T.4 radiofax as the HF stations send it, e.g. DWD Pinneberg 3855 / 7880 / 13882.5 kHz): FM of a sub-carrier
 * 1900 Hz +- 400 Hz (1500 Hz black, 2300 Hz white) on a USB dial 1.9 kHz below the assigned frequency; 120 lines a minute;
 * IOC 576 (1809 pixels a line) or 288 (905). APT: the start tone (black / white at 300 Hz for IOC 576, 675 Hz for IOC 288, 5 s),
 * phasing (lines black but for a white pulse of 5 % of the line at its start, ~30 s), the picture, the stop tone (450 Hz, 5 s).
 * Receiver: the IQ (12 kS/s; LSB: conj) -> dgx_fmd (centre 1900 Hz, 1100 Hz low pass) -> the luminance a sample (0 black .. 1
 * white). The APT tones from the rate of the luminance's crossings of 1/2 over 200 ms; phasing from the white pulse: its position
 * in each line folded at the 500 ms line period (the line start = the pulse's rising edge); the picture starts with the first line
 * that is not a phasing line. Pixels: 904 a line (IOC 576: every second of the 1809, averaged; IOC 288: all), two lines a row
 * (square pixels at IOC 576) - up to 800 rows (13 minutes); the stop tone, a signal gone for 10 s or a full picture ends it.
 * Without a start tone (tuned in mid-picture): after 20 s of signal the picture starts free-running (its left edge is wherever
 * the line timing happened to begin). Lines: "WEFAX start IOC 576", "WEFAX phasing", "WEFAX picture", "WEFAX done, n lines". */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

#define FS       12000.0f
#define LINE_N   6000u                         /* samples a line at 120 lines a minute */
#define MODE_ID  0x45
#define W_OUT    904u
#ifndef SIG_JIT
#define SIG_JIT  200.0f                        /* mean |f[n] - f[n - 1]| below this: a signal (noise alone: ~440 Hz) */
#endif

static void say(dgx_wefax_t *d, const char *t) { dgx_emit(d->on_result, d->user, MODE_ID, t, 1900.0f, 0.0f, d->ioc, 0); }

int dgx_wefax_init(dgx_wefax_t *d, int sub, dgx_img_t *img, digi_result_fn fn, void *user)
{
    if (sub & ~(DGX_WEFAX_LSB | 1)) return DIGI_ERR_ARG;
    memset(d, 0, sizeof *d);
    dgx_fmd_init(&d->fm, 1900.0f, 1100.0f, (sub & DGX_WEFAX_LSB) != 0);
    d->ioc = sub & 1 ? 288u : 576u;
    d->img = img; d->on_result = fn; d->user = user;
    return 0;
}

static void pic_end(dgx_wefax_t *d, const char *why)
{
    char t[44];
    if (d->st != 3) { d->st = 0; return; }
    dgx_img_end(d->img);
    d->sig_ms = 0;                                   /* (no free-running picture right after one ended) */
    dgx_fmt(t, sizeof t, "WEFAX done, %u lines (%s)", (unsigned)d->lines, why);
    say(d, t);
    d->st = 0; d->pictures++;
}
static void pic_start(dgx_wefax_t *d, uint32_t line_start)
{
    char t[24];
    d->st = 3; d->lines = 0; d->line0 = line_start;
    memset(d->acc, 0, sizeof d->acc); memset(d->cnt, 0, sizeof d->cnt);
    dgx_fmt(t, sizeof t, "WEFAX %u/%u", 120u, (unsigned)d->ioc);
    dgx_img_begin(d->img, W_OUT, DGX_IMG_MAXH, t);
    say(d, "WEFAX picture");
}

/* the luminance alternation rate over the last 200 ms: an APT tone? (300 start 576, 675 start 288, 450 stop) */
static void apt(dgx_wefax_t *d)
{
    float hz = (float)d->xings * 0.5f / 0.2f;      /* crossings / 2 per second */
    int kind = d->var > SIG_JIT ? 0 : hz > 270.0f && hz < 330.0f ? 1 : hz > 630.0f && hz < 720.0f ? 2 : hz > 420.0f && hz < 480.0f ? 3 : 0;   /* (noise crosses at any rate: a signal first) */
    d->xings = 0;
    if (kind && kind == d->apt_kind) d->apt_n++; else { d->apt_kind = (uint8_t)kind; d->apt_n = kind ? 1u : 0u; }
    if (d->apt_n == 10u) {                           /* 2 s of the same tone */
        if (kind == 3) { pic_end(d, "stop tone"); return; }
        if (d->st == 3) pic_end(d, "a new start tone");
        d->sig_ms = 0;
        d->ioc = kind == 1 ? 576u : 288u;
        { char t[32]; dgx_fmt(t, sizeof t, "WEFAX start IOC %u", (unsigned)d->ioc); say(d, t); }
        d->st = 1; d->ph_lines = 0; memset(d->fold, 0, sizeof d->fold);
    }
}

void dgx_wefax_feed(dgx_wefax_t *d, const int32_t *iq, uint32_t npairs)
{
    uint32_t i;
    for (i = 0; i < npairs; i++) {
        float f = dgx_fmd_step(&d->fm, (float)iq[2u * i], (float)iq[2u * i + 1u]);
        float l = (f - 1500.0f) * (1.0f / 800.0f);
        uint32_t n = d->n++;
        int hi;
        if (l < 0.0f) l = 0.0f;
        if (l > 1.0f) l = 1.0f;
        hi = l > 0.5f;
        if (hi != d->last_hi) { d->xings++; d->last_hi = (uint8_t)hi; }
        { float j = f - d->prevf; d->prevf = f; d->var += ((j < 0.0f ? -j : j) - d->var) * (1.0f / 2048.0f); }   /* the mean sample-to-sample step of the frequency: a fax signal moves smoothly (tens of Hz), noise jumps (hundreds) */
        if (n % 2400u == 2399u) {                    /* 200 ms */
            apt(d);
            if (d->var < SIG_JIT) d->sig_ms += 200u; else d->sig_ms = 0;
            if (d->var > 1.65f * SIG_JIT) d->quiet_ms += 200u; else d->quiet_ms = 0;
            if (d->st == 3 && d->quiet_ms >= 10000u) pic_end(d, "signal gone");
            if (d->st == 0 && d->sig_ms >= 20000u && d->apt_n == 0) { say(d, "WEFAX free running (no start tone)"); pic_start(d, n + 1u); }
        }
        if (d->st == 1 || d->st == 2) {              /* after the start tone: phasing (fold the luminance at the line period) */
            uint32_t b = (n % LINE_N) / 12u;         /* 1 ms bins */
            d->fold[b] += l;
            d->line_l[b] += l * (1.0f / 12.0f);
            if (n % LINE_N == LINE_N - 1u) {         /* a line done */
                float best = -1.0f, s; uint32_t k, j, at = 0;
                for (k = 0; k < 500u; k++) {         /* the 25 ms window (the pulse) with the most white */
                    s = 0.0f;
                    for (j = 0; j < 25u; j++) s += d->fold[(k + j) % 500u];
                    if (s > best) { best = s; at = k; }
                }
                d->ph_lines++;
                /* this line a phasing line? its pulse window white, the rest black */
                {
                    float w = 0.0f, rest = 0.0f;
                    for (j = 0; j < 25u; j++) w += d->line_l[(at + j) % 500u];
                    for (j = 30u; j < 470u; j++) rest += d->line_l[(at + j) % 500u];
                    w /= 25.0f; rest /= 440.0f;
                    if (w > 0.6f && rest < 0.25f) {
                        if (d->st == 1 && d->ph_lines >= 3u) { d->st = 2; say(d, "WEFAX phasing"); }
                        d->ph_at = at; d->nonph = 0;
                    } else if (d->st == 2 && ++d->nonph >= 1u) {
                        /* the picture began with this line: its start = the pulse position, one line back */
                        uint32_t ls = (n + 1u) - LINE_N + d->ph_at * 12u;
                        pic_start(d, ls);
                    } else if (d->st == 1 && d->ph_lines > 60u) d->st = 0;   /* no phasing after the start tone */
                }
                memset(d->line_l, 0, sizeof d->line_l);
            }
        }
        if (d->st == 3 && n >= d->line0) {           /* the picture */
            uint32_t pos = (n - d->line0) % LINE_N, line = (n - d->line0) / LINE_N;
            uint32_t x = pos * W_OUT / LINE_N;
            if (line != d->lines) {                  /* a line complete: every second one makes a row (the mean of the two) */
                if (d->lines & 1u) {
                    uint8_t g[W_OUT];
                    for (x = 0; x < W_OUT; x++) { float v = d->cnt[x] ? d->acc[x] / (float)d->cnt[x] : 0.0f; g[x] = (uint8_t)(v * 255.0f + 0.5f); }
                    dgx_img_row(d->img, d->lines / 2u, g, g, g, W_OUT);
                    memset(d->acc, 0, sizeof d->acc); memset(d->cnt, 0, sizeof d->cnt);
                    if (d->lines / 2u + 1u >= DGX_IMG_MAXH) { d->lines++; pic_end(d, "the picture is full"); continue; }
                }
                d->lines = line;
                x = pos * W_OUT / LINE_N;
            }
            if (x < W_OUT) { d->acc[x] += l; d->cnt[x]++; }
        }
    }
}
