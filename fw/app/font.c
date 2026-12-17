/* open705 product firmware - anti-aliased text (diag m_font.c 0.8K, the uf_* part; ported for M1.5): Nunito (OFL) glyphs of
 * tools/fontgen.py (build/fonts/ui_fonts.h), 4-bit alpha on a common baseline, drawn into the canvas (gfx.c). */
#include "ui.h"
/* ---------------------------------------------------------------- anti-aliased fonts (0.8K) */
#include "ui_fonts.h"
#define NUF (int)(sizeof ufonts / sizeof ufonts[0])
static int cx0, cy0, cx1 = LCD_W, cy1 = LCD_H;
int uf_nfonts(void) { return NUF; }
const char *uf_name(int f) { return f >= 0 && f < NUF ? ufonts[f].name : "?"; }
void uf_clip(int x0, int y0, int x1, int y1)
{
    cx0 = x0 < 0 ? 0 : x0; cy0 = y0 < 0 ? 0 : y0; cx1 = x1 > LCD_W ? LCD_W : x1; cy1 = y1 > LCD_H ? LCD_H : y1;
}
static const struct ufglyph *gl(const struct ufont *F, char c)
{
    unsigned u = (unsigned char)c;
    if (u < F->first || u > F->last) u = ' ' >= F->first && ' ' <= F->last ? ' ' : F->first;
    return &F->g[u - F->first];
}
int uf_ascent(int f) { return f >= 0 && f < NUF ? ufonts[f].asc : 0; }
int uf_descent(int f) { return f >= 0 && f < NUF ? ufonts[f].desc : 0; }
int uf_cap(int f) { return f >= 0 && f < NUF ? ufonts[f].cap : 0; }
int uf_glyph_bottom(int f, char c)          /* the glyph's lowest row relative to the baseline (> 0 = below it) */
{
    const struct ufglyph *g;
    if (f < 0 || f >= NUF) return 0;
    g = gl(&ufonts[f], c);
    return g->h ? g->y + g->h : 0;
}
int uf_gdesc(int f) { return f >= 0 && f < NUF ? ufonts[f].gdesc : 0; }
int uf_width(int f, const char *s)
{
    int w = 0;
    if (f < 0 || f >= NUF) return 0;
    for (; *s; s++) w += gl(&ufonts[f], *s)->adv;
    return w;
}
int uf_char_x(int f, const char *s, int i) { int w = 0; for (int k = 0; k < i && s[k]; k++) w += gl(&ufonts[f], s[k])->adv; return w; }
static uint16_t mix(uint16_t fg, uint16_t bg, int a)                 /* a 0..15 */
{
    int r = ((fg >> 11) * a + (bg >> 11) * (15 - a)) / 15, g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (15 - a)) / 15,
        b = ((fg & 31) * a + (bg & 31) * (15 - a)) / 15;
    return (uint16_t)(r << 11 | g << 5 | b);
}
int uf_text(int f, int x, int y, uint16_t fg, int32_t bg, const char *s)
{
    uint16_t lut[16], *fb = gfx_fb;         /* (the RADIO back buffer, m_gfx.c) */
    const struct ufont *F;
    if (f < 0 || f >= NUF) return x;
    F = &ufonts[f];
    if (bg != UF_BLEND) for (int a = 0; a < 16; a++) lut[a] = mix(fg, (uint16_t)bg, a);
    for (; *s; s++) {
        const struct ufglyph *g = gl(F, *s);
        const uint8_t *p = F->bits + g->off;
        int gx = x + g->x, gy = y + g->y;
        for (int j = 0; j < g->h; j++) {
            int yy = gy + j;
            for (int i = 0; i < g->w; i++) {
                int k = j * g->w + i, a = (p[k >> 1] >> ((k & 1) ? 0 : 4)) & 15, xx = gx + i;
                if (!a || yy < cy0 || yy >= cy1 || xx < cx0 || xx >= cx1) continue;
                fb[yy * LCD_W + xx] = a == 15 ? fg : bg != UF_BLEND ? lut[a] : mix(fg, fb[yy * LCD_W + xx], a);
            }
        }
        x += g->adv;
    }
    return x;
}

