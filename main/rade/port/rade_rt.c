/* open705 - what the vendored RADE / Opus code needs beyond the codec2 port's freestanding libc / libm (main/rade/rade.mk).
 * GPL-3.0-or-later.
 * Opus's vocoders call the double exp / pow / log a few times a frame (gains, not the networks) and rade_c's V2 receiver the double
 * sin / cos; these take the float versions (a last-bit difference against a host build there). tanhf: rade_c's tanh limiter
 * (rade_dsp.h rade_tanh_limit). */
#include <math.h>
#include <stdio.h>
double exp(double x) { return (double)expf((float)x); }
double log(double x) { return (double)logf((float)x); }
double pow(double x, double y) { return (double)powf((float)x, (float)y); }
double sin(double x) { return (double)sinf((float)x); }
double cos(double x) { return (double)cosf((float)x); }
float tanhf(float x)
{
    float e;
    if (x > 9.f) return 1.f;
    if (x < -9.f) return -1.f;
    e = expf(2.f * x);
    return (e - 1.f) / (e + 1.f);
}
int fputc(int c, FILE *f) { (void)f; return c; }
/* 20261225: the weight tables of rade_c's V2 receiver / transmitter (rade.mk RADE_WDEFS: radedecv2_arrays = *o705_radedecv2_w, ...):
 * the caller points these at its WeightArray lists before rade_rx_v2_init / rade_tx_v2_init. */
#include "nnet.h"
const WeightArray (*o705_radedecv2_w)[], (*o705_radesync_w)[], (*o705_radeencv2_w)[];
/* an Opus weight blob (nnet.h WeightHead records, tools/rade/fargan_q8.py blob) parsed in place into list[0..max-1] + the NULL end:
 * the number of arrays, -1 = not a blob / too many arrays (the checks of Opus's parse_lpcnet_weights.c parse_record). The blob must
 * stay where it is while the lists are used. */
int rade_blob_parse(WeightArray *list, int max, const void *blob, int len)
{
    const unsigned char *p = (const unsigned char *)blob;
    int n = 0;
    while (len > 0) {
        const WeightHead *h = (const WeightHead *)p;
        if (n >= max || len < WEIGHT_BLOCK_SIZE || h->block_size < h->size || h->block_size > len - WEIGHT_BLOCK_SIZE ||
            h->name[sizeof h->name - 1] != 0 || h->size < 0 || h->head[0] != 'D' || h->head[1] != 'N' || h->head[2] != 'N' || h->head[3] != 'w') return -1;
        list[n].name = h->name; list[n].type = h->type; list[n].size = h->size; list[n].data = (void *)(p + WEIGHT_BLOCK_SIZE);
        n++;
        p += h->block_size + WEIGHT_BLOCK_SIZE; len -= h->block_size + WEIGHT_BLOCK_SIZE;
    }
    list[n].name = 0;
    return n;
}
