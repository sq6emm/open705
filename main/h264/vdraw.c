/* vdraw.c - a decoded picture (YUV 4:2:0, 8 bit) to the RGB565 frame buffer of the open705 LCD: scaled to fit a rectangle with the
 * display aspect kept (nearest pixel), letterboxed in black. GPL-3.0-or-later, own code.
 *
 * Per output row: the source row is picked, Y / U / V are gathered through a column table into short rows, then converted 8 pixels at
 * a time with NEON (BT.601: R = 1.164 (Y-16) + 1.596 (V-128) ..., 6 fractional bits, saturating; full range: Y as is, 1.402 ...).
 * The plain C path (no NEON: the host tests) computes exactly the same numbers. */
#include "vdec.h"
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#define MAXW 1024
static int16_t colx[MAXW];                        /* source column of every output column */
static uint8_t ry[MAXW] __attribute__((aligned(16))), ru[MAXW] __attribute__((aligned(16))), rv[MAXW] __attribute__((aligned(16)));

typedef struct { int16_t yo, yk, rv, gu, gv, bu; } coef_t;          /* (Y - yo) * yk, the colour terms; all * 64 */
static const coef_t C601 = { 16, 75, 102, 25, 52, 129 };            /* limited range: 1.164, 1.596, 0.391, 0.813, 2.018 */
static const coef_t CFULL = { 0, 64, 90, 22, 46, 113 };             /* full range: 1.0, 1.402, 0.344, 0.714, 1.772 */

static inline int16_t sat16(int v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
static inline uint16_t pack_c(int y, int u, int v, const coef_t *k)
{
    int16_t yy = (int16_t)((y - k->yo) * k->yk), uu = (int16_t)(u - 128), vv = (int16_t)(v - 128);
    int r = sat16(yy + sat16(vv * k->rv)), g = sat16(sat16(yy - sat16(uu * k->gu)) - sat16(vv * k->gv)), b = sat16(yy + sat16(uu * k->bu));
    r >>= 6; g >>= 6; b >>= 6;
    r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
    return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}
static void row_convert(uint16_t *o, int n, const coef_t *k)
{
    int i = 0;
#if defined(__ARM_NEON)
    {
        const int16x8_t yo = vdupq_n_s16(k->yo), c128 = vdupq_n_s16(128);
        for (; i + 8 <= n; i += 8) {
            int16x8_t y = vmulq_n_s16(vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(ry + i))), yo), k->yk);
            int16x8_t u = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(ru + i))), c128);
            int16x8_t v = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(rv + i))), c128);
            int16x8_t r = vqaddq_s16(y, vmulq_n_s16(v, k->rv));
            int16x8_t g = vqsubq_s16(vqsubq_s16(y, vmulq_n_s16(u, k->gu)), vmulq_n_s16(v, k->gv));
            int16x8_t b = vqaddq_s16(y, vmulq_n_s16(u, k->bu));
            uint16x8_t px = vshll_n_u8(vqshrun_n_s16(r, 6), 8);
            px = vsriq_n_u16(px, vshll_n_u8(vqshrun_n_s16(g, 6), 8), 5);
            px = vsriq_n_u16(px, vshll_n_u8(vqshrun_n_s16(b, 6), 8), 11);
            vst1q_u16(o + i, px);
        }
    }
#endif
    for (; i < n; i++) o[i] = pack_c(ry[i], ru[i], rv[i], k);
}

int vd_draw_pic(const vd_pic_t *p, int full_range, uint16_t *fb, int stride, int x, int y, int w, int h, vd_draw_t *info)
{
    const coef_t *k = full_range ? &CFULL : &C601;
    uint64_t dispw, sn = p->sar_num > 0 ? (uint64_t)p->sar_num : 1u, sd = p->sar_num > 0 && p->sar_den > 0 ? (uint64_t)p->sar_den : 1u;
    int dw, dh, dx, dy;
    if (!p || p->w <= 0 || p->h <= 0 || w <= 0 || h <= 0) return 0;
    if (w > MAXW) w = MAXW;
    dispw = (uint64_t)p->w * sn;                                     /* display width in units of 1 / sd */
    /* fit: dw / dh = dispw / (h_src * sd) */
    dw = w; dh = (int)(((uint64_t)w * p->h * sd + dispw / 2) / dispw);
    if (dh > h) { dh = h; dw = (int)(((uint64_t)h * dispw + (uint64_t)p->h * sd / 2) / ((uint64_t)p->h * sd)); if (dw > w) dw = w; }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    dx = x + (w - dw) / 2; dy = y + (h - dh) / 2;
    for (int i = 0; i < dw; i++) colx[i] = (int16_t)(((uint32_t)i * 2u + 1u) * (uint32_t)p->w / (2u * (uint32_t)dw));
    for (int r = y; r < y + h; r++) {
        uint16_t *o = fb + r * stride + x;
        if (r < dy || r >= dy + dh) { for (int i = 0; i < w; i++) o[i] = 0; continue; }
        {
            int sy = (int)(((uint32_t)(r - dy) * 2u + 1u) * (uint32_t)p->h / (2u * (uint32_t)dh));
            const uint8_t *ys = p->y + sy * p->ystride, *us = p->u ? p->u + (sy >> 1) * p->cstride : 0, *vs = p->v ? p->v + (sy >> 1) * p->cstride : 0;
            for (int i = 0; i < dx - x; i++) o[i] = 0;
            for (int i = dx - x + dw; i < w; i++) o[i] = 0;
            for (int i = 0; i < dw; i++) { int c = colx[i]; ry[i] = ys[c]; ru[i] = us ? us[c >> 1] : 128; rv[i] = vs ? vs[c >> 1] : 128; }
            row_convert(o + (dx - x), dw, k);
        }
    }
    if (info) { info->dw = dw; info->dh = dh; info->dx = dx; info->dy = dy; info->sw = p->w; info->sh = p->h; info->n = p->n; }
    return 1;
}
