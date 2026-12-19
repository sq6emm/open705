/* open705 product firmware - shared helpers of the own stream decoders (dgx.h). GPL-3.0-or-later. */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

void dgx_emit(digi_result_fn fn, void *user, int mode, const char *text, float freq, float snr, int32_t aux, int quality)
{
    digi_result_t r;
    uint32_t i;
    memset(&r, 0, sizeof r);
    r.mode = (uint8_t)mode; r.quality = (int16_t)quality; r.snr_db = snr; r.freq_hz = freq; r.aux = aux;
    for (i = 0; i < sizeof r.text - 1u && text[i]; i++) r.text[i] = text[i];
    if (fn) fn(user, &r);
}

void dgx_text_flush(dgx_text_t *t, digi_result_fn fn, void *user, int mode)
{
    uint32_t n = t->n, i, errs = 0;
    while (n && t->t[n - 1u] == ' ') n--;
    for (i = 0; i < n; i++) errs += t->t[i] == '*';
    if (n && errs * 2u < n) { t->t[n] = 0; dgx_emit(fn, user, mode, t->t, t->freq, t->snr, t->aux, 0); }   /* (a line of mostly error marks - the noise at the end of a signal - is dropped) */
    t->n = 0; t->t[0] = 0;
}

/* a character into the line: CR / LF end it, a word that would pass 38 characters starts the next one */
void dgx_text_put(dgx_text_t *t, char c, digi_result_fn fn, void *user, int mode)
{
    t->idle = 0;
    if (c == '\r' || c == '\n') { dgx_text_flush(t, fn, user, mode); return; }
    if (c == ' ' && t->n == 0) return;
    if (t->n >= 38u) {                                  /* full: break at the last space when there is one */
        uint32_t k = t->n;
        while (k && t->t[k - 1u] != ' ') k--;
        if (k > 8u && k < t->n) {
            char rest[40]; uint32_t m = t->n - k;
            memcpy(rest, t->t + k, m);
            t->n = k; dgx_text_flush(t, fn, user, mode);
            memcpy(t->t, rest, m); t->n = m;
        } else dgx_text_flush(t, fn, user, mode);
        if (c == ' ' && t->n == 0) return;
    }
    t->t[t->n++] = c; t->t[t->n] = 0;
}

/* n samples without a character: after flush_after of them the text waiting is a line */
void dgx_text_tick(dgx_text_t *t, uint32_t n, uint32_t flush_after, digi_result_fn fn, void *user, int mode)
{
    t->idle += n;
    if (t->n && t->idle >= flush_after) dgx_text_flush(t, fn, user, mode);
}

void dgx_fft(float *z, uint32_t n)
{
    uint32_t i, j = 0, len;
    for (i = 1; i < n; i++) {                           /* bit reversal */
        uint32_t b = n >> 1;
        while (j & b) { j ^= b; b >>= 1; }
        j |= b;
        if (i < j) { float a = z[2 * i], c = z[2 * i + 1]; z[2 * i] = z[2 * j]; z[2 * i + 1] = z[2 * j + 1]; z[2 * j] = a; z[2 * j + 1] = c; }
    }
    for (len = 2; len <= n; len <<= 1) {
        float ang = -6.28318530718f / (float)len, wr0 = dm_cosf(ang), wi0 = dm_sinf(ang);
        for (i = 0; i < n; i += len) {
            float wr = 1.0f, wi = 0.0f;
            for (j = 0; j < len / 2u; j++) {
                float *a = z + 2u * (i + j), *b = z + 2u * (i + j + len / 2u);
                float tr = b[0] * wr - b[1] * wi, ti = b[0] * wi + b[1] * wr, t;
                b[0] = a[0] - tr; b[1] = a[1] - ti; a[0] += tr; a[1] += ti;
                t = wr * wr0 - wi * wi0; wi = wr * wi0 + wi * wr0; wr = t;
            }
        }
    }
}
