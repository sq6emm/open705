/* open705 product firmware - the picture of the image decoders and their FM tone demodulator (dgx.h). GPL-3.0-or-later, own code.
 * The picture: RGB565 in the decoder arena (dg.c places px), written a row at a time; the DIGI picture view reads it (dg_image),
 * the RT-core saves it as a BMP (O705_MSG_IMG_SAVE, rtcore/imgsave.c). */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

void dgx_img_begin(dgx_img_t *im, uint16_t w, uint16_t h, const char *title)
{
    uint32_t i;
    if (w > DGX_IMG_MAXW) w = DGX_IMG_MAXW;
    if (h > DGX_IMG_MAXH) h = DGX_IMG_MAXH;
    im->w = w; im->h = h; im->rows = 0; im->done = 0; im->busy = 1; im->seq++; im->changed++;
    for (i = 0; i < sizeof im->title - 1u && title[i]; i++) im->title[i] = title[i];
    im->title[i] = 0;
    /* (no clearing: 1.4 MB of memset was a 40 ms dg_poll pass; rows not yet written are never shown or saved - rows says how many) */
}

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) { return (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3)); }

void dgx_img_row(dgx_img_t *im, uint32_t y, const uint8_t *r, const uint8_t *g, const uint8_t *b, uint32_t n)
{
    uint32_t x;
    uint16_t *p;
    if (!im->px || y >= im->h || !n) return;
    p = im->px + y * im->w;
    for (x = 0; x < im->w; x++) { uint32_t k = x * n / im->w; p[x] = rgb565(r[k], g[k], b[k]); }
    if (y + 1u > im->rows) im->rows = (uint16_t)(y + 1u);
    im->changed++;
}

void dgx_img_end(dgx_img_t *im) { if (im->busy) { im->busy = 0; im->done = 1; im->changed++; } }

void dgx_fmd_init(dgx_fmd_t *f, float centre, float bw, int conj)
{
    float sum = 0.0f, a = -6.28318530718f * centre / 12000.0f;
    uint32_t i;
    memset(f, 0, sizeof *f);
    f->centre = centre; f->conj = conj != 0;
    f->wr = 1.0f; f->cr = dm_cosf(a); f->ci = dm_sinf(a); f->pr = 1.0f;
    for (i = 0; i < DGX_FMD_NTAP; i++) {               /* windowed sinc (Blackman), DC gain 1 */
        float m = (float)i - (float)(DGX_FMD_NTAP - 1u) * 0.5f, x = 6.28318530718f * bw / 12000.0f * m;
        float w = 0.42f - 0.5f * dm_cosf(6.28318530718f * (float)i / (float)(DGX_FMD_NTAP - 1u))
                + 0.08f * dm_cosf(12.5663706144f * (float)i / (float)(DGX_FMD_NTAP - 1u));
        f->h[i] = (m == 0.0f ? 1.0f : dm_sinf(x) / x) * w; sum += f->h[i];
    }
    for (i = 0; i < DGX_FMD_NTAP; i++) f->h[i] /= sum;
}

float dgx_fmd_step(dgx_fmd_t *f, float I, float Q)
{
    float t, zr = 0.0f, zi = 0.0f, dr, di;
    uint32_t j;
    if (f->conj) Q = -Q;
    f->xr[f->xp] = I * f->wr - Q * f->wi; f->xi[f->xp] = I * f->wi + Q * f->wr;   /* (I + jQ) e^(-j w t) */
    f->xp = (f->xp + 1u) % DGX_FMD_NTAP;
    t = f->wr * f->cr - f->wi * f->ci; f->wi = f->wr * f->ci + f->wi * f->cr; f->wr = t;
    if ((++f->n & 1023u) == 0) { t = 1.5f - 0.5f * (f->wr * f->wr + f->wi * f->wi); f->wr *= t; f->wi *= t; }
    for (j = 0; j < DGX_FMD_NTAP; j++) { uint32_t q = (f->xp + j) % DGX_FMD_NTAP; zr += f->h[j] * f->xr[q]; zi += f->h[j] * f->xi[q]; }
    dr = zr * f->pr + zi * f->pi; di = zi * f->pr - zr * f->pi;                     /* z z*[n - 1] */
    f->pr = zr; f->pi = zi;
    return f->centre + dm_atan2f(di, dr) * (12000.0f / 6.28318530718f);
}
