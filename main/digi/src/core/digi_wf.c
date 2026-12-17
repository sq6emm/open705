/* SPDX-License-Identifier: MIT
 * digi_wf.c - waterfall rows from the 8 kS/s stream (Hann, 512-point FFT) and the result ring.
 */
#include "digi.h"
#include "digi_math.h"

int digi_wf_init(digi_wf_t *w, uint32_t hop, float ref_db, digi_wf_fn fn, void *user)
{
    if (!w || !fn || hop == 0 || hop > DIGI_WF_NFFT * 16u) return DIGI_ERR_ARG;
    if (!(ref_db > -1000.0f && ref_db < 1000.0f)) return DIGI_ERR_ARG;      /* NaN / inf: the row values would be undefined */
    uint8_t *z = (uint8_t *)w;
    for (uint32_t i = 0; i < sizeof *w; i++) z[i] = 0;
    digi_fft_init(&w->fft, DIGI_WF_NFFT, w->tab);
    for (uint32_t i = 0; i < DIGI_WF_NFFT; i++) {
        double s, c;
        dm_sincos(6.283185307179586477 * (double)i / (double)DIGI_WF_NFFT, &s, &c);
        w->win[i] = (float)(0.5 - 0.5 * c);
    }
    w->hop = hop; w->ref_db = ref_db; w->fn = fn; w->user = user;
    return 0;
}

void digi_wf_feed(digi_wf_t *w, const int16_t *x, uint32_t n)
{
    uint32_t wr = w->wr;
    for (uint32_t i = 0; i < n; i++) {
        w->ring[wr] = w->ring[wr + DIGI_WF_NFFT] = x[i];
        if (++wr == DIGI_WF_NFFT) wr = 0;
    }
    w->wr = wr;
    w->pending += n;
}

int digi_wf_step(digi_wf_t *w)
{
    if (w->pending < w->hop) return DIGI_IDLE;
    /* rows that fell behind by more than one FFT are dropped: the ring holds only the last NFFT samples */
    /* (never below one hop: with hop > NFFT the subtraction after the loop went negative - fuzz finding) */
    while (w->pending >= w->hop + DIGI_WF_NFFT && w->pending - w->hop >= w->hop) { w->pending -= w->hop; w->rows++; }
    w->pending -= w->hop;
    float x[DIGI_WF_NFFT + 2], p[DIGI_WF_NFFT / 2 + 1];
    uint8_t row[DIGI_WF_BINS];
    const int16_t *r = w->ring + w->wr;                  /* the last NFFT samples, oldest first */
    for (uint32_t i = 0; i < DIGI_WF_NFFT; i++) x[i] = (float)r[i] * w->win[i];
    digi_rfft_power(&w->fft, x, p);
    /* a full-scale sine reads 0 dBFS: |X| = 32768 * N / 4 with the Hann window */
    const float full = 20.0f * dm_log10f(32768.0f * (float)DIGI_WF_NFFT / 4.0f);
    for (uint32_t k = 0; k < DIGI_WF_BINS; k++) {
        float db = 10.0f * dm_log10f(p[k] + 1e-9f) - full;
        int v = (int)(2.0f * (db - w->ref_db));
        row[k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    w->fn(w->user, row, DIGI_WF_BINS, w->rows++);
    return w->pending >= w->hop ? DIGI_BUSY : DIGI_IDLE;
}

/* ---- result ring */
void digi_queue_init(digi_queue_t *q) { q->head = q->tail = q->dropped = 0; }

void digi_queue_put(void *queue, const digi_result_t *r)
{
    digi_queue_t *q = (digi_queue_t *)queue;
    if (q->head - q->tail >= DIGI_QUEUE_LEN) { q->tail++; q->dropped++; }
    q->r[q->head % DIGI_QUEUE_LEN] = *r;
    q->head++;
}

int digi_queue_get(digi_queue_t *q, digi_result_t *out)
{
    if (q->head == q->tail) return 0;
    *out = q->r[q->tail % DIGI_QUEUE_LEN];
    q->tail++;
    return 1;
}
