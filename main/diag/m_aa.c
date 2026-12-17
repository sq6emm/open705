/* open705 diagnostic firmware 0.8K - anti-aliased drawing primitives for the RADIO screens (the panel is fixed at 480 x 272:
 * smooth edges instead of more pixels). All in fixed point, no float, no divide inside the pixel loops:
 *   aa_line   Xiaolin Wu's line between sub-pixel endpoints (1/16 px): the spectrum trace, the meter arc and needle, ticks
 *   aa_rrect  a rounded rectangle (fill + 1 px border) with blended corners (coverage from the distance to the corner centre)
 *   aa_px     one pixel blended with 16 levels (0 = nothing, 16 = the colour) against the frame buffer
 * rad_aa = 0 (MENU > Display > Anti-aliasing, aa=0): the same shapes drawn hard, for comparison and as a speed fallback. */
#include "diag.h"
#include "lcd.h"
#include "m_aa.h"
#include "m_gfx.h"                          /* (everything into the back buffer) */

int rad_aa = 1;
static int cx0, cy0, cx1 = LCD_W, cy1 = LCD_H;
void aa_clip(int x0, int y0, int x1, int y1) { cx0 = x0 < 0 ? 0 : x0; cy0 = y0 < 0 ? 0 : y0; cx1 = x1 > LCD_W ? LCD_W : x1; cy1 = y1 > LCD_H ? LCD_H : y1; }
uint16_t aa_mix(uint16_t fg, uint16_t bg, int a)
{
    int r = ((fg >> 11) * a + (bg >> 11) * (16 - a)) >> 4, g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (16 - a)) >> 4, b = ((fg & 31) * a + (bg & 31) * (16 - a)) >> 4;
    return (uint16_t)(r << 11 | g << 5 | b);
}
void aa_px(int x, int y, uint16_t c, int a)
{
    uint16_t *p;
    if (a <= 0 || x < cx0 || x >= cx1 || y < cy0 || y >= cy1) return;
    p = gfx_fb + y * LCD_W + x;
    *p = a >= 16 ? c : aa_mix(c, *p, a);
}
/* Wu: x0q.. in 1/16 px (pixel centres at n*16 + 8); one sample pair per major-axis pixel */
void aa_line(int x0q, int y0q, int x1q, int y1q, uint16_t c)
{
    int steep = (y1q > y0q ? y1q - y0q : y0q - y1q) > (x1q > x0q ? x1q - x0q : x0q - x1q), t;
    int32_t grad, pos;
    if (!rad_aa) {                                                  /* hard: Bresenham on the pixel grid */
        int xa = x0q >> 4, ya = y0q >> 4, xb = x1q >> 4, yb = y1q >> 4;
        int dx = xb > xa ? xb - xa : xa - xb, dy = yb > ya ? ya - yb : yb - ya, sx = xa < xb ? 1 : -1, sy = ya < yb ? 1 : -1, e = dx + dy;
        for (int guard = 0; guard < 2000; guard++) {
            aa_px(xa, ya, c, 16);
            if (xa == xb && ya == yb) break;
            { int e2 = 2 * e; if (e2 >= dy) { e += dy; xa += sx; } if (e2 <= dx) { e += dx; ya += sy; } }
        }
        return;
    }
    if (steep) { t = x0q; x0q = y0q; y0q = t; t = x1q; x1q = y1q; y1q = t; }
    if (x0q > x1q) { t = x0q; x0q = x1q; x1q = t; t = y0q; y0q = y1q; y1q = t; }
    {
        int xs = (x0q + 8) >> 4, xe = (x1q + 8) >> 4, dxq = x1q - x0q;
        grad = dxq ? (int32_t)(((int64_t)(y1q - y0q) << 16) / dxq) : 0;            /* dy/dx, Q16 */
        pos = ((int32_t)y0q << 12) + (int32_t)(((int64_t)((xs << 4) + 8 - x0q) * grad) >> 4) - (8 << 12);   /* y at the first centre, Q16, minus 0.5 px */
        for (int x = xs; x <= xe; x++, pos += grad) {
            int yi = pos >> 16, f = (pos >> 12) & 15, a1 = f, a0 = 16 - f;
            if (steep) { aa_px(yi, x, c, a0); aa_px(yi + 1, x, c, a1); }
            else { aa_px(x, yi, c, a0); aa_px(x, yi + 1, c, a1); }
        }
    }
}
static int isqrt(int v) { int r = 0, b = 1 << 14; while (b > v) b >>= 2; while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; } return r; }
/* a rounded rectangle: fill, a 1 px border (bd < 0: none), radius r; corners blended against what is behind (out) */
void aa_rrect(int x, int y, int w, int h, int r, uint16_t fill, int32_t bd, uint16_t out)
{
    uint16_t b = bd < 0 ? fill : (uint16_t)bd;
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    gfx_rect(x + r, y, w - 2 * r, h, fill);                         /* the body: no corner pixels */
    gfx_rect(x, y + r, r, h - 2 * r, fill); gfx_rect(x + w - r, y + r, r, h - 2 * r, fill);
    if (bd >= 0) {
        gfx_rect(x + r, y, w - 2 * r, 1, b); gfx_rect(x + r, y + h - 1, w - 2 * r, 1, b);
        gfx_rect(x, y + r, 1, h - 2 * r, b); gfx_rect(x + w - 1, y + r, 1, h - 2 * r, b);
    }
    for (int j = 0; j < r; j++)                                     /* the four corners, pixel by pixel */
        for (int i = 0; i < r; i++) {
            int dx = (r - i) * 16 - 8, dy = (r - j) * 16 - 8, d = isqrt(dx * dx + dy * dy);      /* 1/16 px from the corner centre */
            int cov = r * 16 - d + 8, ci = cov - 16;                /* coverage of the shape / of the inside of the border */
            uint16_t col;
            cov = cov < 0 ? 0 : cov > 16 ? 16 : cov;
            ci = bd < 0 ? cov : ci < 0 ? 0 : ci > 16 ? 16 : ci;
            if (!rad_aa) { cov = cov >= 8 ? 16 : 0; ci = ci >= 8 ? 16 : 0; }
            col = aa_mix(fill, b, ci);                              /* inside: fill, the outer ring: the border */
            for (int q = 0; q < 4; q++) {
                int px = q & 1 ? x + w - 1 - i : x + i, py = q & 2 ? y + h - 1 - j : y + j;
                if (px >= 0 && px < LCD_W && py >= 0 && py < LCD_H) gfx_fb[py * LCD_W + px] = aa_mix(col, out, cov);
            }
        }
}
