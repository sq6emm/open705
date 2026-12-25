/* open705 product firmware (from diag m_radio_view.c 0.8I-0.8L, M1.5) - the widget renderers (ui.h; layouts main/firmware/ui/NAME.LAY, docs/UI_LAYOUT_FORMAT.md).
 * Each widget draws inside its rectangle from its bind (m_ui_lay.c ui_bind_text) and the theme's colours; it remembers a hash of what
 * it shows and redraws only when that changes (no flicker, dirty rectangles only). The meter widgets move 30 times a second; the scope
 * widget draws every panorama frame: 2D spectrum + waterfall, or the 3D waterfall (own rendering, hidden lines removed).
 * Fonts: the 5x7 glyphs at 6x8 (small), 6x14 (label), 12x16 (big); 7-segment digits 42 / 20 / 14 px high (dig_l / dig_m / dig_s). */
#include "ui.h"
#include "map.h"                                   /* 20261218 */



int  rad_view;                              /* 1 = the SCOPE screen is shown (tests, `radio status`) */
int  rad_scope3d;                           /* 0 = spectrum + waterfall, 1 = 3D waterfall */
uint32_t rad_scope_us, rad_scope_us_max;    /* the last / longest scope frame drawing time, microseconds */
int  rad_view_can = 1;                      /* 0: compute, draw nothing (the LCD is someone else's) */

#define PC(c) ui_col(c)
static void hline(int x, int y, int w, uint16_t c) { gfx_rect(x, y, w, 1, c); }
static void frame(int x, int y, int w, int h, uint16_t c) { hline(x, y, w, c); hline(x, y + h - 1, w, c); gfx_rect(x, y, 1, h, c); gfx_rect(x + w - 1, y, 1, h, c); }
static uint32_t hash(const char *s, uint32_t h) { for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u; return h; }
static uint32_t hashi(uint32_t h, int v) { return (h ^ (uint32_t)v) * 16777619u; }
/* text in a box: anti-aliased (m_font.c uf_*), the block cap height + the deepest descender centred, clipped to the widget */
static void text_in(const struct uiw *w, int x, int y, int wd, int h, const char *s, uint16_t fg, int font, int align)
{
    int f = font == F_BOLD ? UF_BOLD : font == F_BOLDL ? UF_LB : font >= F_SEGL ? F_LABEL : font, tw = uf_width(f, s), base;
    if (align == 1) x += (wd - tw) / 2; else if (align == 2) x += wd - tw - 2; else x += 2;
    base = y + (h - uf_cap(f) - uf_gdesc(f)) / 2 + uf_cap(f);
    if (w) uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    uf_text(f, x, base, fg, UF_BLEND, s);
    uf_clip(0, 0, LCD_W, LCD_H);
}
static void small_at(int x, int y_top, const char *s, uint16_t fg) { uf_text(F_SMALL, x, y_top + uf_cap(F_SMALL), fg, UF_BLEND, s); }
static uint16_t back(const struct uiw *w) { return w->bg == UI_NONE ? ui_pal[K_BG] : PC(w->bg); }

/* ---------------------------------------------------------------- 20261218: the shared touch-surface style (docs/UI_CONSISTENCY.md)
 * Every touch surface - value chip, key, tile, list row - is the home screen's chip: a rounded rectangle (radius UI_R) in its fill
 * (`sel` by default), no frame. Its state is marked the same way everywhere:
 *   SURF_ON   in use / open / on: `shade` fill, a 2 px `accent` ring, the caption in `accent` (the mode in use, the open sheet's chip,
 *             SHIFT on, a function that is on)
 *   SURF_SEL  the MULTI selection: the fill, a 1 px `dim` ring
 * The caption is bold: 19 px (big_b), 14 px bold (label_b) when it does not fit or the widget asks for the label size. */
enum { SURF_NORMAL, SURF_ON, SURF_SEL };
static void surface(const struct uiw *w, int state, uint16_t fill)
{
    if (state == SURF_ON) {
        aa_rrect(w->x, w->y, w->w, w->h, UI_R, ui_pal[K_SHADE], ui_pal[K_ACCENT], ui_pal[K_BG]);
        aa_rrect(w->x + 1, w->y + 1, w->w - 2, w->h - 2, UI_R - 1, ui_pal[K_SHADE], ui_pal[K_ACCENT], ui_pal[K_ACCENT]);
    } else if (w->bd != UI_NONE) {                                  /* a layout's own ring (2 px, as the chips of the sheets) */
        aa_rrect(w->x, w->y, w->w, w->h, UI_R, fill, PC(w->bd), ui_pal[K_BG]);
        aa_rrect(w->x + 1, w->y + 1, w->w - 2, w->h - 2, UI_R - 1, fill, PC(w->bd), PC(w->bd));
    } else aa_rrect(w->x, w->y, w->w, w->h, UI_R, fill, state == SURF_SEL ? (int32_t)ui_pal[K_DIM] : -1, ui_pal[K_BG]);
}
static int caption_font(const char *t, int room, int big)       /* big: 19 px bold unless too wide; else 14 px bold */
{
    return big && uf_width(UF_BOLD, t) <= room ? F_BOLD : F_BOLDL;
}
/* a row of keys (the same y and height, the default caption font, not chips) has ONE caption size: 19 px bold when every caption of
 * the row fits, else 14 px bold for all (worked out when a key is drawn) */
static int row_caption_font(const struct uiw *w, const char *t)
{
    const struct uiscr *s = &ui_scr[ui_cur];
    if (uf_width(UF_BOLD, t) > w->w - 8) return F_BOLDL;
    for (int i = 0; i < s->n; i++) {
        const struct uiw *k = &s->w[i]; char b[48], c[96];
        if (k == w || k->type != W_KEY || k->y != w->y || k->h != w->h || k->font != F_BIG || (k->flags & UIF_CHIP)) continue;
        b[0] = 0;
        if (k->bind > B_TEXT) ui_bind_text(k->bind, k->barg, b, sizeof b);
        snprintf_(c, sizeof c, "%s%s", k->text, b);
        if (uf_width(UF_BOLD, c) > k->w - 8) return F_BOLDL;
    }
    return F_BOLD;
}

/* ---------------------------------------------------------------- 7-segment frequency */
struct dg { int h, w, p, dot, t; };
static const struct dg DG[3] = { { 42, 22, 26, 10, 5 }, { 20, 11, 14, 6, 2 }, { 14, 8, 10, 4, 2 } };
static void seg(int x, int y, const struct dg *g, int d, uint16_t c)
{
    static const uint8_t mask[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };   /* segments a..g */
    int t = g->t, hh = g->h / 2, wd = g->w, h = g->h;
    uint8_t m = mask[d % 10];
    if (m & 0x01) gfx_rect(x + t, y, wd - 2 * t, t, c);
    if (m & 0x02) gfx_rect(x + wd - t, y + t, t, hh - t, c);
    if (m & 0x04) gfx_rect(x + wd - t, y + hh, t, hh - t, c);
    if (m & 0x08) gfx_rect(x + t, y + h - t, wd - 2 * t, t, c);
    if (m & 0x10) gfx_rect(x, y + hh, t, hh - t, c);
    if (m & 0x20) gfx_rect(x, y + t, t, hh - t, c);
    if (m & 0x40) gfx_rect(x + t, y + hh - t / 2, wd - 2 * t, t, c);
}
static int is_seg(const struct uiw *w) { return w->font >= F_SEGL; }
static const struct dg *dgof(const struct uiw *w) { return &DG[w->font == F_SEGM ? 1 : w->font == F_SEGS ? 2 : 0]; }
static int ffont(const struct uiw *w) { return w->font == F_DIGM || w->font == F_DIGS ? w->font : F_DIGL; }
/* the character cells of a frequency text: x and width of each (a leading 0 of a 2-digit MHz stays blank) */
int ui_freq_x[16], ui_freq_n;               /* the main frequency's digit cells as last drawn (tests) */
static int freq_cells(const struct uiw *w, const char *f, int16_t *cx, int16_t *cw)
{
    int n = 0, x, wd = 0;
    for (const char *q = f; *q && n < 16; q++, n++) {
        if (is_seg(w)) cw[n] = (int16_t)(*q == '.' ? dgof(w)->dot : dgof(w)->p);
        else { char c[2] = { *q, 0 }; cw[n] = (int16_t)uf_width(ffont(w), c); }
        wd += cw[n];
    }
    x = w->align == 2 ? w->x + w->w - 4 - wd : w->align == 1 ? w->x + (w->w - wd) / 2 : w->x + 2;
    for (int i = 0; i < n; i++) { cx[i] = (int16_t)x; x += cw[i]; }
    return n;
}
static void draw_freq(const struct uiw *w, const char *f, int held)
{
    int16_t cx[16], cw[16];
    int n = freq_cells(w, f, cx, cw), total = 0, k = 0, p10 = 0, mark = -1, markw = 0, main = w->bind == B_FREQ_MAIN, fo = ffont(w);
    int base = w->y + (w->h - uf_cap(fo)) / 2 + uf_cap(fo) - 2, segy = w->y + (w->h - dgof(w)->h - 5) / 2, txc = main ? rad_freq_tx_class() : 0;
    for (const char *q = f; *q; q++) if (*q != '.') total++;
    for (int st = rad_step; st > 1; st /= 10) p10++;
    if (main) ui_freq_n = 0;
    for (int i = 0; i < n; i++) {
        int pw10 = total - k;                   /* (v08: the last digit is the 10 Hz digit) */
        uint16_t c = held ? ui_pal[K_DIM] : !main ? PC(w->fg) : txc == 1 ? ui_pal[K_TXWARN] : txc == 2 ? ui_pal[K_TXOFF] :   /* (20261219: by TX status) */
                     pw10 >= 6 ? ui_pal[K_ACCENT] : pw10 >= 2 ? ui_pal[K_TEXT] : ui_pal[K_HZ];
        if (f[i] == '.') {
            uint16_t dc = !held && txc ? c : ui_pal[K_DIM];             /* (20261219: the dots too: the whole number) */
            if (is_seg(w)) gfx_rect(cx[i] + cw[i] / 2 - 2, segy + dgof(w)->h - 4, dgof(w)->t > 2 ? 4 : 2, dgof(w)->t > 2 ? 4 : 2, dc);
            else { char d[2] = "."; uf_text(fo, cx[i], base, dc, UF_BLEND, d); }
            continue;
        }
        if (main && ui_freq_n < 16) ui_freq_x[ui_freq_n++] = cx[i];
        if (!(k == 0 && f[i] == '0' && total > 6)) {
            if (is_seg(w)) seg(cx[i], segy, dgof(w), f[i] - '0', c);
            else { char d[2] = { f[i], 0 }; uf_text(fo, cx[i], base, c, UF_BLEND, d); }
        }
        if (pw10 == p10) { mark = cx[i]; markw = cw[i]; }
        k++;
    }
    if (main && mark >= 0) gfx_rect(mark + 2, is_seg(w) ? segy + dgof(w)->h + 3 : base + 4, markw - 4, 2, ui_pal[K_ACCENT]);   /* the step's digit */
}
/* ---------------------------------------------------------------- 20261218: the frequency of home screen B (style=groups)
 * docs/ui_proposal/README.md "Frequency": 1 Hz in groups of three ([GHz.]MHz.kHz.Hz), digits in fixed cells (pitch 0.6 x size, dot
 * 0.24 x size; the Hz group's dot 0.2 x size) so nothing moves while tuning; 52 px below 1 GHz, 44 px from 1 GHz (the size follows
 * the number of groups, not the value); the Hz group smaller (34 / 28 px) and dim. The band target = every digit left of the kHz
 * group, in the accent; its tap= action (the BAND sheet) acts from the left edge to the middle of the dot before the kHz group. */
struct fgc { int n, ng, edge, bend, size, nd; int16_t x[20], w[20]; uint8_t grp[20]; char c[20]; };
static void fg_cells(const struct uiw *w, struct fgc *g)
{
    char f[24]; int x = w->x, gi = 0, sz, hz, p, p2, dot, sdot;
    g->ng = rad_freq_groups(w->bind == B_FREQ_SUB ? (uint64_t)rad_other.hz : rad_disp_hz(), f, sizeof f);
    sz = g->ng > 3 ? 44 : 52; hz = g->ng > 3 ? 28 : 34;
    p = (sz * 6 + 5) / 10; p2 = (hz * 6 + 5) / 10; dot = (sz * 24 + 50) / 100; sdot = (sz * 20 + 50) / 100;
    g->size = sz; g->n = 0; g->nd = 0; g->edge = g->bend = w->x;
    for (const char *q = f; *q && g->n < 20; q++) {
        int i = g->n++;
        if (*q == '.') gi++;
        g->c[i] = *q; g->grp[i] = (uint8_t)gi; g->x[i] = (int16_t)x;
        g->w[i] = (int16_t)(*q == '.' ? (gi == g->ng - 1 ? sdot : dot) : gi == g->ng - 1 ? p2 : p);
        if (*q == '.' && gi == g->ng - 2) { g->edge = x + g->w[i] / 2; g->bend = x; }   /* the dot before the kHz group */
        if (*q != '.') g->nd++;
        x += g->w[i];
    }
}
int ui_freq_band_edge(const struct uiw *w) { struct fgc g; fg_cells(w, &g); return g.edge; }
static int fg_step(const struct uiw *w, int x)          /* the tuning step of the kHz / Hz digit under x (0 = none) */
{
    struct fgc g; int st = 0, k = 0;
    fg_cells(w, &g);
    for (int i = 0; i < g.n; i++) {
        if (g.c[i] == '.') continue;
        k++;
        if (g.grp[i] >= g.ng - 2 && x >= g.x[i] && x < g.x[i] + g.w[i]) { int e10 = g.nd - k; st = 1; while (e10-- > 0) st *= 10; }
    }
    return !st ? 0 : st < 10 ? 10 : st;                 /* (the 1 Hz digit: 10 Hz, the smallest step of the receiver) */
}
static void draw_freq_groups(const struct uiw *w, int held)
{
    struct fgc g; int base = w->y + w->h - 8, k = 0, p10 = 0, fb, txc = w->bind == B_FREQ_MAIN ? rad_freq_tx_class() : 0;
    fg_cells(w, &g);
    fb = g.ng > 3 ? UF_D44 : UF_D52;
    for (int st = rad_step; st > 1; st /= 10) p10++;
    if (w->bind == B_FREQ_MAIN) ui_freq_n = 0;
    if (ui_cur == SC_BAND && w->bind == B_FREQ_MAIN) {             /* the BAND sheet is open: the band target framed (mock-up sheet_band) */
        int cap = g.size * 74 / 100;
        aa_rrect(w->x - 4, base - cap - 6, g.bend - w->x + 8, cap + 14, 6, ui_pal[K_SHADE], ui_pal[K_ACCENT], back(w));
    }
    for (int i = 0; i < g.n; i++) {
        int big = g.grp[i] < g.ng - 1 || (g.c[i] == '.' && g.grp[i] == g.ng - 2), f = big ? fb : fb + 2, band = g.grp[i] < g.ng - 2;
        uint16_t c = held ? ui_pal[K_DIM] : txc == 1 ? ui_pal[K_TXWARN] : txc == 2 ? ui_pal[K_TXOFF] :   /* (20261219: the whole number by TX status) */
                     band ? ui_pal[K_ACCENT] : g.c[i] == '.' || g.grp[i] == g.ng - 1 ? ui_pal[K_DIM] : ui_pal[K_TEXT];
        char d[2] = { g.c[i], 0 };
        if (g.c[i] == '.' && g.grp[i] == g.ng - 1) f = fb + 2;
        uf_text(f, g.x[i] + (g.w[i] - uf_width(f, d)) / 2, base, c, UF_BLEND, d);
        if (g.c[i] == '.') continue;
        if (w->bind == B_FREQ_MAIN && ui_freq_n < 16) ui_freq_x[ui_freq_n++] = g.x[i];
        k++;
        if (g.nd - k == p10 && w->bind == B_FREQ_MAIN && !held) gfx_rect(g.x[i] + 3, base + 5, g.w[i] - 6, 2, ui_pal[K_TEXT]);   /* the step's digit */
    }
}
int ui_freq_digit_step(const struct uiw *w, int x)
{
    if (w->flags & UIF_GROUPS) return fg_step(w, x);
    int16_t cx[16], cw[16]; char f[16]; int n, k = 0, idx = -1, total = 0, st = 1;
    rad_freq_text64(rad_disp_hz(), f, sizeof f);                     /* (20261218v30: as B_FREQ_MAIN shows it) */
    n = freq_cells(w, f, cx, cw);
    for (const char *s = f; *s; s++) if (*s != '.') total++;
    for (int i = 0; i < n; i++) { if (f[i] == '.') continue; if (x >= cx[i] && x < cx[i] + cw[i]) idx = k; k++; }
    if (idx < 0) return 0;
    for (int p10 = total - idx; p10 > 0 && st < 1000000; p10--) st *= 10;
    return st < 10 ? 10 : st;
}

/* ---------------------------------------------------------------- meters: BAR (segments + peak) and NEEDLE (arc) */
static int shown_px = -1, shown_pk = -1, peak_px; static int32_t shown_np = -1; static uint32_t t_pk;
#define ML_W 62                             /* the meter's value label (left of the bar / top left of the needle) */
static char shown_ml[24];                   /* what the value label shows */
static int ml_bw = ML_W;                    /* issue #9: the label box's width on a needle face (clear of the arc), ML_W beside a bar */
int rad_ml_box[6];                          /* the label's box x, y, w, h, the text's width and font (tests) */
void rad_view_meter_reset(void)
{
    peak_px = 0; rad_peak_px = 0; shown_px = shown_pk = -1; shown_np = -1; shown_ml[0] = 0;
    for (int i = 0; i < ui_scr[ui_cur].n; i++) if (ui_scr[ui_cur].w[i].type == W_METER || ui_scr[ui_cur].w[i].type == W_NEEDLE || ui_scr[ui_cur].w[i].type == W_AMETER) ui_scr[ui_cur].w[i].sig = 0;
}
static int bar_geo(const struct uiw *w, int *bx, int *bw, int *by, int *bh)     /* 1 = room for the scale labels */
{
    int lab = w->h >= 20;
    *bx = w->x + ML_W + 4; *bw = w->w - ML_W - 6; *by = w->y + 2; *bh = lab ? w->h - 14 : w->h - 4;
    if (*bh > 12) *bh = 12;
    return lab;
}
/* 08L: the meter's VALUE as its left label ("S9+20" / "-53 dBm" / "Po 5.0W"), a fixed box ML_W wide (tabular digits): the bar does
 * not move; redrawn only when the text changes */
static void meter_value_label(const struct uiw *w, int x, int y, int h, int bw, int full)
{
    char t[24]; int f = h >= 14 ? F_LABEL : F_SMALL, tw;
    rad_meter_label(t, sizeof t);
    if (!full && streq(t, shown_ml)) return;
    snprintf_(shown_ml, sizeof shown_ml, "%s", t);
    if ((tw = uf_width(f, t)) > bw - 2 && f != F_SMALL) tw = uf_width(f = F_SMALL, t);   /* (issue #9: too wide for its box: the small font) */
    rad_ml_box[0] = x; rad_ml_box[1] = y; rad_ml_box[2] = bw; rad_ml_box[3] = h; rad_ml_box[4] = tw; rad_ml_box[5] = f;
    gfx_rect(x, y, bw, h, back(w));
    uf_clip(x, y, x + bw, y + h);
    uf_text(f, x + 2, y + (h - uf_cap(f)) / 2 + uf_cap(f), rad_meter_shown() == MT_S ? (rad_s_floor() ? ui_pal[K_DIM] : ui_pal[K_TEXT]) : ui_pal[K_ACCENT], UF_BLEND, t);
    uf_clip(0, 0, LCD_W, LCD_H);
}
static void bar_scale(const struct uiw *w)
{
    const struct meter_def *d = &meter_defs[rad_meter_shown()];
    int bx, bw, by, bh, lab = bar_geo(w, &bx, &bw, &by, &bh);
    gfx_rect(w->x, w->y, w->w, w->h, back(w));
    meter_value_label(w, w->x, w->y, bh + 4 > 18 ? 18 : bh + 4, ML_W, 1);
    frame(bx - 1, by - 1, bw + 2, bh + 2, ui_pal[K_LINE]);
    gfx_rect(bx, by, bw, bh, ui_pal[K_BARBG]);
    if (!lab) return;
    for (int k = 0; k < d->nt; k++) {
        int tw = uf_width(F_SMALL, d->tl[k]), xt = bx + (int)(((int64_t)meter_pos(rad_meter_shown(), d->tick[k]) * bw) >> 16), x = xt - tw / 2;
        if (x < bx) x = bx;
        if (x + tw > w->x + w->w - 2) x = w->x + w->w - 2 - tw;
        gfx_rect(xt, by + bh + 1, 1, 2, ui_pal[K_DIM]);
        small_at(x, by + bh + 4, d->tl[k], ui_pal[K_DIM]);
    }
}
static void bar_move(const struct uiw *w, int px, int pk)
{
    int bx, bw, by, bh, from, to;
    bar_geo(w, &bx, &bw, &by, &bh);
    meter_value_label(w, w->x, w->y, bh + 4 > 18 ? 18 : bh + 4, ML_W, 0);
    { static int shown_fl = -1; int fl = rad_meter_shown() == MT_S && rad_s_floor(); if (fl != shown_fl) { shown_fl = fl; shown_px = 0; shown_pk = -1; gfx_rect(bx, by, bw, bh, ui_pal[K_BARBG]); } }   /* (v09: the floor colour changed: all again) */
    if (px == shown_px && pk == shown_pk) return;
    if (shown_px < 0) shown_px = 0;
    from = px < shown_px ? px : shown_px;                           /* partial: from the lower of old / new tip, and the old peak */
    if (shown_pk >= 0 && shown_pk < from) from = shown_pk;
    from -= from % 5;
    to = px > shown_px ? px : shown_px;
    if (shown_pk + 2 > to) to = shown_pk + 2;
    if (to > bw) to = bw;
    gfx_rect(bx + from, by, to - from, bh, ui_pal[K_BARBG]);
    for (int sx = from; sx < px; sx += 5) gfx_rect(bx + sx, by, sx + 4 <= px ? 4 : px - sx, bh, (rad_meter_shown() == MT_S && rad_s_floor() ? ui_pal[K_DIM] : ui_pal[K_CYAN]));   /* segments: 4 on 1 off */
    if (pk > 1) gfx_rect(bx + (pk < bw - 2 ? pk : bw - 2), by, 2, bh, ui_pal[K_ACCENT]);
    shown_px = px; shown_pk = pk;
}
/* NEEDLE: an arc across the rectangle; the half angle from its shape (18 / 30 / 45 degrees), the radius as large as fits */
static int32_t qmul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 16); }
static int32_t isin(int32_t x) { int32_t x2 = qmul(x, x); return qmul(x, MQ - qmul(x2 / 6, MQ - qmul(x2 / 20, MQ - x2 / 42))); }
static int32_t icos(int32_t x) { int32_t x2 = qmul(x, x); return MQ - qmul(x2 / 2, MQ - qmul(x2 / 12, MQ - x2 / 30)); }
struct arc { int cx, top, r; int32_t a; int x0, y0, x1, y1; };
/* v97 (owner 2026-12-22: on ANALOG's face the numbers sat on the ticks and the needle reached far below the arc): the tick length, the gap
 * between a tick and its number, and the needle's length (the arc down to just below the numbers: the face band), all from the face size */
#define TICK_L(w)  ((w)->h > 60 ? 8 : 4)
#define LAB_GAP(w) ((w)->h / 24 + 1)
#define NDL_L(w)   ((w)->h >= 28 ? TICK_L(w) + 2 * LAB_GAP(w) + uf_cap(F_SMALL) + 10 : (w)->h)
static int arc_dy;                          /* issue #9: the arc moved down this far below the value label (arc_fit, on a full redraw) */
static void arc_geo(const struct uiw *w, struct arc *g)
{
    static const int32_t A[3] = { 20589, 34315, 51472 };            /* 18, 30, 45 degrees in Q16 rad */
    int lab = w->h >= 28, hh = w->h - (lab ? 14 : 4), k = w->h * 3 < w->w ? 0 : w->h * 2 < w->w ? 1 : 2, r1, r2;
    g->a = A[k];
    r1 = (int)(((int64_t)(w->w / 2 - 14) << 16) / isin(g->a));
    r2 = (int)(((int64_t)hh << 16) / (MQ - icos(g->a)));
    g->r = r1 < r2 ? r1 : r2;
    g->cx = w->x + w->w / 2; g->top = w->y + 3 + arc_dy;
    g->x0 = w->x; g->y0 = w->y; g->x1 = w->x + w->w; g->y1 = w->y + w->h;
}
static void arc_xy(const struct arc *g, int32_t pos, int r, int *x, int *y)
{
    int32_t a = qmul(pos - MQ / 2, 2 * g->a);
    *x = g->cx + (int)((r * (int64_t)isin(a)) >> 16); *y = g->top + g->r - (int)((r * (int64_t)icos(a)) >> 16);
}
static void line_clip(const struct arc *g, int x0, int y0, int x1, int y1, uint16_t c)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0, sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (int guard = 0; guard < 2000; guard++) {
        if (y0 >= g->y0 && y0 < g->y1 && x0 >= g->x0 && x0 < g->x1) gfx_fb[y0 * LCD_W + x0] = c;
        if (x0 == x1 && y0 == y1) break;
        { int e2 = 2 * e; if (e2 >= dy) { e += dy; x0 += sx; } if (e2 <= dx) { e += dx; y0 += sy; } }
    }
}
static void arc_q(const struct arc *g, int32_t pos, int r, int *xq, int *yq)     /* the same point in 1/16 px (anti-aliased drawing) */
{
    int32_t a = qmul(pos - MQ / 2, 2 * g->a);
    *xq = g->cx * 16 + 8 + (int)((r * (int64_t)isin(a)) >> 12); *yq = (g->top + g->r) * 16 + 8 - (int)((r * (int64_t)icos(a)) >> 12);
}
static void arc_scale(const struct uiw *w, const struct arc *g)
{
    const struct meter_def *d = &meter_defs[rad_meter_shown()];
    int px = 0, py = 0;
    aa_clip(g->x0, g->y0, g->x1, g->y1);
    for (int k = 0; k <= 60; k++) {                                 /* the arc: 60 anti-aliased segments, 2 px thick */
        int32_t q = (int32_t)((int64_t)k * MQ / 60); int xq, yq;
        arc_q(g, q, g->r, &xq, &yq);
        if (k) { uint16_t c = q > d->red ? ui_pal[K_ACCENT] : ui_pal[K_DIM]; aa_line(px, py, xq, yq, c); aa_line(px, py + 16, xq, yq + 16, c); }
        px = xq; py = yq;
    }
    for (int k = 0; k < d->nt; k++) {
        int xl, yl, x0q, y0q, x1q, y1q, tw = uf_width(F_SMALL, d->tl[k]), ch = uf_cap(F_SMALL), rl; int32_t q = meter_pos(rad_meter_shown(), d->tick[k]);
        int32_t sa = isin(qmul(q - MQ / 2, 2 * g->a)); if (sa < 0) sa = -sa;
        arc_q(g, q, g->r, &x0q, &y0q); arc_q(g, q, g->r - TICK_L(w), &x1q, &y1q);
        aa_line(x0q, y0q, x1q, y1q, ui_pal[K_TEXT]); aa_line(x0q + 10, y0q, x1q + 10, y1q, ui_pal[K_TEXT]);
        /* v97: the label's centre on the tick's radius, clear of the tick: tick length + a gap scaled to the face + half the text's extent
         * along the radius (half its cap height, plus half its width times sin of the tick's angle) */
        rl = g->r - TICK_L(w) - LAB_GAP(w) - ch / 2 - (int)(((int64_t)(tw / 2) * sa) >> 16);
        arc_xy(g, q, rl, &xl, &yl);
        if (w->h >= 28 && yl + ch / 2 + 2 <= g->y1) small_at(xl - tw / 2, yl - ch / 2, d->tl[k], ui_pal[K_DIM]);
    }
    aa_clip(0, 0, LCD_W, LCD_H);
    meter_value_label(w, w->x + 2, w->y + 2, w->h > 60 ? 18 : 12, ml_bw, 1);               /* (the needle: its value top left) */
}
static void needle_line(const struct uiw *w, const struct arc *g, int32_t pos, uint16_t c, int erase)
{
    int x0, y0, x1, y1;
    if (erase) {                                                    /* the old needle and its blended fringe: 4 px wide, hard */
        arc_xy(g, pos, g->r + 3, &x0, &y0); arc_xy(g, pos, g->r - NDL_L(w) - 1, &x1, &y1);
        for (int k = -1; k <= 2; k++) line_clip(g, x0 + k, y0, x1 + k, y1, c);
        return;
    }
    arc_q(g, pos, g->r + 3, &x0, &y0); arc_q(g, pos, g->r - NDL_L(w), &x1, &y1);   /* a 2 px anti-aliased needle (v97: the face band only) */
    aa_clip(g->x0, g->y0, g->x1, g->y1);
    aa_line(x0 - 6, y0, x1 - 6, y1, c); aa_line(x0 + 10, y0, x1 + 10, y1, c);
    aa_clip(0, 0, LCD_W, LCD_H);
}
/* issue #9 (owner: "s-meter text is partially covering s-meter"): the value label's box (ML_W x 18 in the face's top left corner) reached
 * into the arc - blanking it cut the arc, its ticks and the needle's tip between S3 and S5, a long reading ("S9+NN", "-104 dBm") was drawn
 * up to the arc and clipped. Now the box ends 2 px short of the arc band (r - 2 .. r + 4: the arc's 2 px, the needle's tip r + 3 and its
 * blended fringe), and the arc moves down (arc_dy, while the face has room below it: ANALOG's) until the box is ML_NW wide - the widest
 * reading in the label font; a face without the room (a 40 px "meter" in the NEEDLE style) keeps its arc and the label takes the small font
 * when it is wider than its box (still clipped to the box: never on the arc) */
#define ML_NW 80
static int arc_label_w(const struct arc *g, int x0, int y0, int h)
{
    int bw = ML_NW;
    for (int k = 0; k <= 64; k++)                                   /* (the left half in 128ths: ~2 px steps on the largest face) */
        for (int rr = g->r + 4; rr >= g->r - 2; rr -= 3) {
            int x, y; arc_xy(g, (int32_t)((int64_t)k * MQ / 128), rr, &x, &y);
            if (y + 1 >= y0 && y - 1 < y0 + h && x - 2 - x0 < bw) bw = x - 2 - x0;
        }
    return bw < 0 ? 0 : bw;
}
static void arc_fit(const struct uiw *w)                            /* (a full redraw: arc_dy and ml_bw for this face) */
{
    struct arc g; int lh = w->h > 60 ? 18 : 12, spare;
    arc_dy = 0; arc_geo(w, &g);
    spare = w->h - (w->h >= 28 ? 14 : 4) - (int)(((int64_t)g.r * (MQ - icos(g.a))) >> 16);   /* (the rows below the arc the r2 limit leaves) */
    while ((ml_bw = arc_label_w(&g, w->x + 2, w->y + 2, lh)) < ML_NW && arc_dy < spare) { arc_dy++; g.top++; }
}
static void needle_move(const struct uiw *w, int32_t pos, int full)
{
    struct arc g;
    if (full || shown_np < 0) arc_fit(w);
    arc_geo(w, &g);
    if (full || shown_np < 0) { gfx_rect(w->x, w->y, w->w, w->h, back(w)); arc_scale(w, &g); shown_np = -1; }
    meter_value_label(w, w->x + 2, w->y + 2, w->h > 60 ? 18 : 12, ml_bw, 0);
    if (shown_np >= 0 && pos / 164 == shown_np / 164) return;      /* (1/400 of the scale: no visible change) */
    if (shown_np >= 0) { needle_line(w, &g, shown_np, back(w), 1); arc_scale(w, &g); }
    needle_line(w, &g, pos, (rad_meter_shown() == MT_S && rad_s_floor() ? ui_pal[K_DIM] : ui_pal[K_ACCENT]), 0);
    shown_np = pos;
}
/* 20261218: the meter of home screen B (style=stack, mock-up B_waterfall_3d.png): the value in 19 px bold - the S-meter in S units only
 * (S1..S9, S9+dB, owner 2026-12-17: no dBm, whatever the dBm setting) - over a 72 x 4 px bar with the peak (2 x 8 px) */
#define MS_BW 72
static void meter_stack(const struct uiw *w, int px, int pk, int full)
{
    static char shown[24]; static int spx = -1, spk = -1, sfl = -1;
    char t[24]; int d = rad_dbm, fl = rad_meter_shown() == MT_S && rad_s_floor(), by = w->y + 40;
    rad_dbm = 0; rad_meter_value_text(t, sizeof t); rad_dbm = d;
    if (!rad_on) t[0] = 0;
    if (!full && px == spx && pk == spk && fl == sfl && streq(t, shown)) return;
    snprintf_(shown, sizeof shown, "%s", t); spx = px; spk = pk; sfl = fl;
    gfx_rect(w->x, w->y, w->w, w->h, back(w));
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    uf_text(UF_BOLD, w->x, w->y + 19, fl ? ui_pal[K_DIM] : ui_pal[K_TEXT], UF_BLEND, t);
    uf_clip(0, 0, LCD_W, LCD_H);
    aa_rrect(w->x, by, MS_BW, 4, 2, ui_pal[K_LINE], -1, back(w));
    if (px > 1) aa_rrect(w->x, by, px, 4, 2, fl ? ui_pal[K_DIM] : ui_pal[K_CYAN], -1, ui_pal[K_LINE]);
    if (pk > 1) gfx_rect(w->x + (pk < MS_BW - 2 ? pk : MS_BW - 2), by - 2, 2, 8, ui_pal[K_TEXT]);
}
static void meter_widget(const struct uiw *w, int full)
{
    int32_t pos = rad_needle_q16(rad_meter_shown());
    int bx, bw, by, bh, px;
    pos = pos < 0 ? 0 : pos > MQ ? MQ : pos;
    if (w->type == W_NEEDLE) { if (rad_view_can) needle_move(w, pos, full); return; }
    if (w->flags & UIF_STACK) bw = MS_BW; else
    bar_geo(w, &bx, &bw, &by, &bh);
    px = (int)(((int64_t)pos * bw) >> 16);
    if (px >= peak_px) { peak_px = px; t_pk = ms_now(); }          /* peak hold 1 s, then down */
    else if (ms_now() - t_pk > 1000u) { peak_px -= 5; if (peak_px < px) peak_px = px; }
    rad_bar_px = px; rad_peak_px = peak_px;
    if (!rad_view_can) return;
    if (w->flags & UIF_STACK) { meter_stack(w, px, peak_px, full); return; }
    if (full) { bar_scale(w); shown_px = shown_pk = -1; }
    bar_move(w, px, peak_px);
}
void ui_view_meter(int full)
{
    struct uiscr *s = &ui_scr[ui_cur];
    for (int i = 0; i < s->n; i++) {
        struct uiw *w = &s->w[i];
        if (w->type == W_AMETER) { if (full) am_widget(w, 1); else am_move(w); return; }   /* 20261222v95: the METER screen (ameter.c: it presents its own rectangles) */
        if (w->type != W_METER && w->type != W_NEEDLE) continue;
        if (w->type == W_METER && rad_meter_style && !(w->flags & UIF_STACK)) {
            /* a "meter" widget follows the style (BAR / NEEDLE in the same rectangle); a "needle" widget is always a needle */
            struct uiw t = *w; t.type = W_NEEDLE;
            meter_widget(&t, full);
        } else meter_widget(w, full);
        if (rad_view_can) gfx_present(w->x, w->y, w->w, w->h);     /* (drawn in the back buffer: shown in one copy) */
        return;                                                     /* (one meter a screen moves; others show the same) */
    }
}

/* ---------------------------------------------------------------- scope: 2D spectrum + waterfall, 3D waterfall */
/* 08J speeds: the live trace follows every DSP frame (smoothed: exponential average over frames, rad_scope_smooth = 1/2^n);
 * the waterfall / 3D history takes ONE line per period of its SPEED, made of every frame since the last line (average or peak
 * hold): slow = more averaging, less noise "grass" */
#define NHIST 12                            /* the 2D history lines kept (the waterfall rows still to draw when a frame was not drawn) */
static uint8_t hist[NHIST][MIF_SCOPE_BINS] FASTBSS; static int hist_n, hist_head;
static const int16_t speed_t10[6] = { 200, 100, 50, 20, 10, 5 };     /* lines a second x 10 */
int rad_wf_speed = 1, rad_3d_speed = 1;     /* index: 20 / 10 / 5 / 2 / 1 / 0.5 lines a second (2D and 3D default 10) */
int rad_scope_acc;                          /* 0 = average, 1 = peak hold between history lines */
int rad_scope_smooth = 2;                   /* the live trace: 0 off, n = 1/2^n of each new frame */
const char *rad_speed_text(int i) { static const char *const t[6] = { "20 /s", "10 /s", "5 /s", "2 /s", "1 /s", "0.5 /s" }; return t[i < 0 || i > 5 ? 1 : i]; }
uint32_t rad_hist_lines;                    /* history lines pushed (tests) */
uint8_t rad_hist_last[MIF_SCOPE_BINS];      /* the last history line (tests: averaging) */
uint32_t rad_wf_rows;                       /* 20261219: 2D waterfall rows painted (tests: rows a second) */
uint32_t rad_prof_us[4];                    /* 20261219: the last frame's drawing, microseconds: spectrum, waterfall, 3D, present (console `scope ui`) */
/* 08L colour maps (the waterfall, the 3D surface): 256 entries over the display range REF .. REF + range.
 *   classic  black -> dark blue -> blue -> cyan -> green -> yellow -> orange -> red -> white (perceptual, strength = colour)
 *   mono     black -> the theme's text colour;  theme  the theme's ground -> cyan -> wfhi (0.8I);  NIGHT theme: black -> red
 * 20261219 (owner: the waterfall looked blocky): the map is kept in 8-bit RGB and converted to the panel's RGB565 four times, with the
 * thresholds of an ordered dither: the waterfall picks the table by the pixel's column, so a gradient has ~4 x the 565
 * steps (no visible bands in the dark blues); wfc = the plain (rounded) colours for everything else. */
int rad_wfmap;                              /* 0 classic, 1 mono, 2 theme */
int rad_scope_range = 2;                    /* index: 30 / 45 / 60 / 75 dB (the display range above REF) */
static const int8_t range_db[4] = { 30, 45, 60, 75 };
int rad_range_db(void) { return range_db[rad_scope_range & 3]; }
static uint16_t wfc[256] FASTBSS, wfd[4][256] FASTBSS; static int wfc_key = -1, wfc_gen;
static uint16_t rgb_q(int r, int g, int b, int k)                   /* 8-bit RGB -> RGB565, k/8 of a 565 step added before the cut */
{
    int r5 = (r * 31 * 8 + 255 * k) / (255 * 8), g6 = (g * 63 * 8 + 255 * k) / (255 * 8), b5 = (b * 31 * 8 + 255 * k) / (255 * 8);
    return (uint16_t)(r5 << 11 | g6 << 5 | b5);
}
static void ramp(const uint8_t (*st)[3], int n)                    /* n stops evenly over 0..255 */
{
    for (int i = 0; i < 256; i++) {
        int seg = i * (n - 1) / 256, f = i * (n - 1) - seg * 256;   /* f = 0..255 inside the segment */
        const uint8_t *a = st[seg], *b = st[seg + 1 < n ? seg + 1 : seg];
        int r = a[0] + (b[0] - a[0]) * f / 256, g = a[1] + (b[1] - a[1]) * f / 256, bl = a[2] + (b[2] - a[2]) * f / 256;
        wfc[i] = rgb_q(r, g, bl, 4);
        for (int t = 0; t < 4; t++) wfd[t][i] = rgb_q(r, g, bl, 2 * t + 1);   /* dither thresholds 1/8, 3/8, 5/8, 7/8 */
    }
}
static void wfc_init(void)
{
    static const uint8_t classic[9][3] = { { 0, 0, 0 }, { 0, 0, 96 }, { 0, 40, 220 }, { 0, 190, 255 }, { 0, 210, 60 }, { 250, 230, 0 },
                                           { 255, 140, 0 }, { 230, 20, 0 }, { 255, 255, 255 } };
    static const uint8_t nightred[2][3] = { { 0, 0, 0 }, { 255, 0, 0 } };
    uint8_t st[3][3];
    if (rad_night) ramp(nightred, 2);
    else if (rad_wfmap == 0) ramp(classic, 9);
    else {                                                          /* mono / theme: from the palette */
        uint16_t c[3] = { 0, ui_pal[K_TEXT], ui_pal[K_TEXT] };
        if (rad_wfmap == 2) { c[0] = ui_pal[K_WF]; c[1] = ui_pal[K_CYAN]; c[2] = ui_pal[K_WFHI]; }
        for (int k = 0; k < 3; k++) { st[k][0] = (uint8_t)((c[k] >> 11) * 255 / 31); st[k][1] = (uint8_t)(((c[k] >> 5) & 63) * 255 / 63); st[k][2] = (uint8_t)((c[k] & 31) * 255 / 31); }
        ramp((const uint8_t (*)[3])st, rad_wfmap == 2 ? 3 : 2);
    }
    wfc_key = rad_theme | rad_wfmap << 4; wfc_gen++;
}
/* 20261219: levels from bins - 0.5 dB a bin unit, REF (the floor) .. REF + range = 0 .. 255; kl12 = levels per bin unit (Q12), a bin
 * value in Q8 (interpolated) x kl12 >> 20 = the level */
static int kl12(void) { return (255 << 12) / (2 * rad_range_db()); }
static int lev8(int v8, int fl8, int k) { int c = ((v8 - fl8) * k) >> 20; return c < 0 ? 0 : c > 255 ? 255 : c; }
static const struct uiw *scope_w(void)
{
    struct uiscr *s = &ui_scr[ui_cur];
    for (int i = 0; i < s->n; i++) if (s->w[i].type == W_SCOPE) return &s->w[i];
    return 0;
}
void ui_scope_rect(int *x, int *y, int *w, int *h, int *spec)
{
    const struct uiw *s = scope_w();
    *x = s ? s->x : 0; *y = s ? s->y : 0; *w = s ? s->w : 0; *h = s ? s->h : 0; *spec = s ? s->rows : 0;
}
#define span_hz_of rad_span_hz
static void pass_band(const struct uiw *w, int *x0, int *x1)
{
    int wd = rad_fil_hz(), sp = span_hz_of(rad_span), lo, hi, c = w->x + w->w / 2;
    if (MIF_SSB_USB(rad_mode)) { lo = 300 + rad_shift; hi = lo + wd - 300; }
    else if (rad_mode == MIF_LSB) { hi = -300 - rad_shift; lo = hi - wd + 300; }
    else { lo = -wd / 2 + rad_shift; hi = wd / 2 + rad_shift; }
    *x0 = c + (int)((int64_t)lo * w->w / sp); *x1 = c + (int)((int64_t)hi * w->w / sp);
    if (*x0 < w->x) *x0 = w->x;
    if (*x1 > w->x + w->w) *x1 = w->x + w->w;
    if (*x1 <= *x0) *x1 = *x0 + 1;
}
static void grid(const struct uiw *w, int h)
{
    for (int k = 1; k < 4; k++) hline(w->x, w->y + h * k / 4, w->w, ui_pal[K_LINE]);
    for (int k = 1; k < 5; k++) gfx_rect(w->x + w->w * k / 5, w->y, 1, h, ui_pal[K_LINE]);
}
/* 20261219 (owner: blocky): the 240 bins are no longer stretched to the 480 px by doubling (nearest bin) but interpolated linearly:
 * pixel x of a widget w px wide is at bin x * 240 / w (even pixels exactly on a bin at w = 480 - a peak keeps its full height, bin
 * 120 = the dial = the centre pixel); xm_i = the bin left of it, xm_f = the weight of the next one (Q8, 0..256) */
static uint8_t xm_i[LCD_W] FASTBSS; static uint16_t xm_f[LCD_W] FASTBSS; static int xm_w = -1;
static void xmap(int w)
{
    if (w == xm_w || w <= 0) return;
    for (int x = 0; x < w && x < LCD_W; x++) {
        int p = (int)((int64_t)x * MIF_SCOPE_BINS * 256 / w), i = p >> 8, f = p & 255;
        if (i >= MIF_SCOPE_BINS - 1) { i = MIF_SCOPE_BINS - 2; f = 256; }
        xm_i[x] = (uint8_t)i; xm_f[x] = (uint16_t)f;
    }
    xm_w = w;
}
static inline int bin8(const uint8_t *b, int x) { int i = xm_i[x]; return (b[i] << 8) + (b[i + 1] - b[i]) * xm_f[x]; }   /* Q8 */
/* the live spectrum. 20261219: the trace interpolated across the bins like the waterfall, and drawn per COLUMN (was an aa_line per
 * pixel step: 17 ms a frame in the emulator, the SCOPE screen lost frames): column x holds the polyline from the midpoint with its
 * left neighbour through its own point to the midpoint with its right one - one vertical run in the trace colour, its two end pixels
 * blended by their coverage (1/16 px; a flat piece = two pixels as Wu's line); the area under it filled from the run down */
static void __attribute__((optimize("O2"))) spec_2d(const struct uiw *w, const uint8_t *bins, int floor)
{
    static int16_t yv[LCD_W] FASTBSS;
    int h = w->rows < w->h ? w->rows : w->h, px0, px1, fl8 = floor << 8, k = h * 16 * 256 / (2 * rad_range_db()), n = w->w;   /* (1/16 px per bin unit, Q8) */
    int ytop = w->y * 16, ylast = w->y + h - 1;
    uint16_t cf = ui_pal[K_FILL], ct = ui_pal[K_CYAN];
    pass_band(w, &px0, &px1);
    gfx_rect(w->x, w->y, w->w, h, ui_pal[K_SCOPE]);
    gfx_rect(px0, w->y, px1 - px0, h, ui_pal[K_SHADE]);
    grid(w, h);
    xmap(n);
    for (int x = 0; x < n && x < LCD_W; x++) {                     /* the bottom = the reference, the height = the display range */
        int vq = (int)(((int64_t)(bin8(bins, x) - fl8) * k) >> 16);   /* (1/16 px) */
        if (vq < 0) vq = 0;
        if (vq > (h - 1) * 16) vq = (h - 1) * 16;
        yv[x] = (int16_t)(ylast * 16 - vq);                         /* (pixel row r = r * 16) */
    }
    for (int x = 0; x < n && x < LCD_W; x++) {
        int yc = yv[x], ym0 = x ? (yv[x - 1] + yc) >> 1 : yc, ym1 = x + 1 < n ? (yv[x + 1] + yc) >> 1 : yc;
        int t = yc < ym0 ? yc : ym0, b = yc > ym0 ? yc : ym0, ya, yb, ca, cb;
        uint16_t *col = gfx_fb + w->x + x, *q;
        if (ym1 < t) t = ym1;
        if (ym1 > b) b = ym1;
        if (t < ytop) t = ytop;
        ya = t >> 4; yb = (b >> 4) + 1; ca = 16 - (t & 15); cb = b & 15;   /* the run: rows ya .. yb, the ends covered ca / cb sixteenths */
        if (yb > ylast) { yb = ylast; cb = 16; }
        q = col + ya * LCD_W;
        *q = !rad_aa || ca >= 16 ? ct : aa_mix(ct, *q, ca);
        for (int y = ya + 1; y < yb; y++) { q += LCD_W; *q = ct; }
        if (yb > ya) { q = col + yb * LCD_W; *q = !rad_aa ? (cb >= 8 ? ct : cf) : aa_mix(ct, cf, cb); }
        for (int y = yb + 1; y <= ylast; y++) { q += LCD_W; *q = cf; }   /* the area under the trace */
        if ((x & 127) == 127) m_radio_sample();                     /* (no knob edge lost while a frame is drawn) */
    }
    gfx_rect(w->x + w->w / 2, w->y, 1, h, ui_pal[K_ACCENT]);        /* the receive frequency */
}
/* 2D waterfall: 1 px rows; each row the bins interpolated across (xmap), its level in the colour map, dithered (wfd: an ordered
 * dither along the row, thresholds 0 2 1 3 over 4 columns - the same in every row, so identical rows stay identical while they scroll:
 * no shimmer, and a steady band is a steady picture).
 * 20261219: n rows at once (the lines pushed while frames were not drawn: no row is lost, the waterfall keeps its time axis); the
 * scroll copies 32 bytes a step (gfx_copy). */
static uint32_t wf_seq;                     /* history lines pushed (the dither parity of each row) */
static int wf_pend;                         /* history lines not yet painted into the waterfall */
static void __attribute__((optimize("O2"))) wf_row(const struct uiw *w, int y, const uint8_t *b, int floor, uint32_t seq)
{
    static const uint8_t ord[4] = { 0, 2, 1, 3 };
    uint16_t *p = gfx_fb + y * LCD_W + w->x;
    int fl8 = floor << 8, k = kl12(), n = w->w;
    (void)seq;
    for (int x = 0; x < n; x++) p[x] = wfd[ord[x & 3]][lev8(bin8(b, x), fl8, k)];
    rad_wf_rows++;
}
static int waterfall_2d(const struct uiw *w, int floor)          /* the rows painted */
{
    int y0 = w->y + w->rows, y1 = w->y + w->h, n = wf_pend;
    wf_pend = 0;
    if (y0 >= y1 || n <= 0) return 0;
    if (n > hist_n) n = hist_n;
    if (n > y1 - y0) n = y1 - y0;
    xmap(w->w);
    for (int y = y1 - 1; y >= y0 + n; y--) { gfx_copy(gfx_fb + y * LCD_W + w->x, gfx_fb + (y - n) * LCD_W + w->x, w->w); if (!(y & 15)) m_radio_sample(); }
    for (int j = 0; j < n; j++) wf_row(w, y0 + j, hist[(hist_head - j + NHIST) % NHIST], floor, wf_seq - (uint32_t)j);   /* the newest on top */
    return n;
}
/* 3D surface (v09, the owner's reference docs/ui_ref/ref_3d_spectrum_aethersdr.jpg for the style): a DENSE surface of the last
 * rad_3d_rows history lines (32..192, default 64) receding upwards in perspective (row spacing shrinks geometrically towards the back,
 * the amplitude with it), the full width at every depth; each point coloured by its level (the colour map, its floor raised to blue:
 * blue mesh -> cyan -> green -> yellow -> red peaks). Drawn FRONT TO BACK with a per-column horizon: a row only paints what lies above
 * everything nearer (vertical spans from its top down to the horizon), so each pixel of the panel is written once - no painter's
 * overdraw. The panel is the widget's spectrum height (rows / spec=); the 2D waterfall goes on underneath. The front row is the live
 * trace. v04 (owner: real perspective): a vanishing point - each row is centred and narrows linearly with its depth to 50 % of the
 * width at the back (a trapezoid, the bins resampled to it), older rows dim (to 9/16).
 * 20261219 (owner: not smooth, blocky): each row's levels are computed once when the line is pushed (h3l; again only when the display
 * range changes), every column interpolates linearly between two bins (no 2 px stair steps at the front), 128 colours (was 64), and
 * the history glides: `ph` (Q12) = how far the frame is between two history lines, every history row drawn that much deeper - the
 * surface moves back continuously instead of jumping a row at a time.
 * 20261219v11 (owner on the radio, v50: "segments" in DEPTH - the history rows read as separate strips): the band a history row
 * paints in a column - from its own top down to the nearer row's top - is the projection of the surface patch BETWEEN the two rows,
 * and it is now shaded as that patch: the colour runs from this row's level at its top to the nearer row's level at the nearer row's
 * top (per-column linear interpolation in depth, exactly the limit of drawing infinitely many interpolated rows between them; hidden
 * parts stay hidden: the run is clipped at the horizon as before). No ridge line on the history rows (it drew every row as a line),
 * only on the live front row; 16 depth shades (was 8: a 1/16 brightness step every ~8 rows); the row spacing factor follows the row
 * count (0.93 a row at 64 rows; at 128 / 192 rows the same front-to-back ratio, the rows denser instead of piled up at the back). */
int rad_3d_cols, rad_3d_hidden;             /* pixels drawn / pixels of farther lines painted over by nearer ones (tests) */
#define N3D 192
static uint8_t h3[N3D][MIF_SCOPE_BINS] FASTBSS, h3l[N3D][MIF_SCOPE_BINS + 1] FASTBSS; static int16_t h3fl[N3D]; static int h3_n, h3_head, h3_k;   /* h3fl = the floor each row was pushed with; h3l its levels (k = kl12 they were made with) */
int rad_3d_rows = 64, rad_3d_depth = 70, rad_3d_amp = 50;   /* rows, the back's rise in % of the panel, the front's amplitude in % */
uint32_t rad_3d_frames, rad_3d_px;
static void levels(uint8_t *l, const uint8_t *b, int fl, int k)
{
    for (int i = 0; i < MIF_SCOPE_BINS; i++) l[i] = (uint8_t)lev8(b[i] << 8, fl << 8, k);
    l[MIF_SCOPE_BINS] = l[MIF_SCOPE_BINS - 1];                    /* (one more: the interpolation of the last column) */
}
static void h3_push(const uint8_t *l, int fl)
{
    h3_head = (h3_head + 1) % N3D; memcpy(h3[h3_head], l, MIF_SCOPE_BINS); h3fl[h3_head] = (int16_t)fl; if (h3_n < N3D) h3_n++;
    levels(h3l[h3_head], l, fl, h3_k = kl12());
}
static void h3_levels(void)                 /* the display range changed: every row's levels again */
{
    int k = kl12();
    if (k == h3_k) return;
    for (int r = 0; r < N3D; r++) levels(h3l[r], h3[r], h3fl[r], k);
    h3_k = k;
}
/* the depth of row k (Q12 sums of q^i): q such that q^rows = 0.93^64 (the v04 look at 64 rows), found once per row count (Q30) */
static int32_t gk3[N3D + 1] FASTBSS; static int gk3_rows = -1;
static void depths(int rows)
{
    int64_t want = 1 << 30, lo = 1 << 29, hi = 1 << 30, q = 0;
    if (rows == gk3_rows) return;
    for (int i = 0; i < 64; i++) want = want * 93 / 100;           /* 0.93^64 */
    for (int it = 0; it < 30; it++) {                              /* bisection: q^rows against want */
        int64_t p = 1 << 30; q = (lo + hi) / 2;
        for (int i = 0; i < rows; i++) p = (p * q) >> 30;
        if (p < want) lo = q; else hi = q;
    }
    {
        int64_t g = 1 << 30, s = 0;
        for (int k = 0; k <= rows; k++) { gk3[k] = (int32_t)(s >> 18); s += g; g = (g * q) >> 30; }   /* (Q12) */
    }
    gk3_rows = rows;
}
#define HOME3D_PARTS 2                      /* home screen B draws its 3D surface in 2 column strips, one a scope frame: no long pass */
#define HOME3D_MS 100u                      /* 20261219: home screen B: a new surface 10 times a second (was 5: 4 strips, 200 ms); rad_3d_fast: every frame */
static int16_t rcp12[LCD_H + 1] FASTBSS;           /* 4096 / n */
/* one row of the surface over n columns (no marker column among them): col = the frame buffer column of the first, hz = its horizon,
 * pt / pc = the nearer row's top and colour (Q8 of the 128-colour index) in each column - read, then replaced by this row's;
 * bpos / bstep = its bin position (Q16) and step; rt = the ridge colours (the live front row) or 0 (a history row: the band shaded in
 * depth from this row's colour to the nearer row's); the pixels painted. (Its own function: few live values, the loop in registers) */
static int __attribute__((optimize("O2"), noinline)) span3d(uint16_t *col, int16_t *hz, int16_t *pt, int16_t *pc, int n, const uint8_t *L,
                                                           uint32_t bpos, uint32_t bstep, int base, int a8, int y0, const uint16_t *rc, const uint16_t *rt)
{
    int px = 0;
    for (int16_t *he = hz + n; hz < he; hz++, pt++, pc++, col++, bpos += bstep) {
        int i = (int)(bpos >> 16), l0 = L[i], lq = (l0 << 8) + (L[i + 1] - l0) * (int)((bpos >> 8) & 255);
        int top = base - ((lq * a8) >> 16), h = *hz, cq = lq >> 1, t0 = *pt, c0 = *pc;
        uint16_t *q;
        if (top < y0) top = y0;
        *pt = (int16_t)top; *pc = (int16_t)cq;
        if (top >= h) continue;                                                           /* hidden behind something nearer */
        q = col + top * LCD_W;
        if (rt) {                                                                         /* the live row: its ridge, then one colour */
            uint16_t c = rc[cq >> 8];
            *q = rt[cq >> 8];
            for (int y = top + 1; y < h; y++) { q += LCD_W; *q = c; }
        }
        else {                                                                            /* the patch to the nearer row, shaded in depth */
            int dy = t0 - top, st = dy > 0 ? ((c0 - cq) * rcp12[dy < LCD_H ? dy : LCD_H]) >> 12 : 0, a = cq;
            for (int y = top; y < h; y++, q += LCD_W, a += st) *q = rc[a >> 8];
        }
        px += h - top;
        *hz = (int16_t)top;
    }
    return px;
}
/* [xa, xb) = the columns drawn this call (each column has its own horizon: home screen B draws its 480 x 130 panel in HOME3D_PARTS
 * strips on as many passes, so that no pass holds the main loop long); head / hn = the history as it was when the frame began; live =
 * the live trace's levels (241); ph = the glide (Q12) */
static void __attribute__((optimize("O2"))) scope_3d(const struct uiw *w, const uint8_t *live, int xa, int xb, int head, int hn, int ph)
{
    static int16_t horizon[LCD_W] FASTBSS, ptop[LCD_W] FASTBSS, pcol[LCD_W] FASTBSS;
    static uint16_t pal3[128] FASTBSS, rcd[16][128] FASTBSS, rt0[128] FASTBSS; static int gen3 = -1;   /* the colours of the 16 depths (100 % .. 9/16): made once a colour map */
    const uint16_t *rc = rcd[0];
    uint16_t *fb = gfx_fb, bgc;
    int y0 = w->y, ph_ = w->rows < w->h ? w->rows : w->h, ybot = y0 + ph_ - 1, rows = rad_3d_rows < 8 ? 8 : rad_3d_rows > N3D ? N3D : rad_3d_rows;
    int n = hn + 1 > rows ? rows : hn + 1, rise = ph_ * rad_3d_depth / 100, amp = ph_ * rad_3d_amp / 100, px = 0, last_dim = -1;
    const int32_t *gk = gk3;
    int mk = (w->flags & UIF_3D) != 0, mx = w->w / 2; uint16_t mkd = RGB(0x7A, 0x55, 0x10), acc = ui_pal[K_ACCENT];   /* marker column (home screen B), dark amber below its accent ridge */
    depths(rows);
    if (gen3 != wfc_gen) {
        for (int i = 0; i < 128; i++) pal3[i] = wfc[48 + i * 207 / 127];                /* the colour map from its blue part up */
        for (int dm = 0; dm < 16; dm++)                                                 /* brightness 256 .. 144 (/ 256) */
            for (int i = 0; i < 128; i++) {
                uint16_t c = pal3[i]; int f = 256 - dm * 112 / 15;
                rcd[dm][i] = (uint16_t)((((c >> 11) * f >> 8) << 11) | ((((c >> 5) & 63) * f >> 8) << 5) | ((c & 31) * f >> 8));
            }
        for (int i = 0; i < 128; i++) rt0[i] = aa_mix(0xFFFF, pal3[i], 3);              /* the front ridge: 3/16 white over the fill */
        for (int d = 1; d <= LCD_H; d++) rcp12[d] = (int16_t)(4096 / d > 32767 ? 32767 : 4096 / d);
        rcp12[0] = 0;
        gen3 = wfc_gen;
    }
    bgc = aa_mix(pal3[0], 0, 3);                                                        /* the sky: almost black, a hint of the floor's blue (any theme) */
    if (w->flags & UIF_3D) bgc = ui_pal[K_BG];                                           /* (home screen B: the sky = the screen) */
    for (int x = xa; x < xb; x++) { horizon[x] = (int16_t)(ybot + 1); ptop[x] = (int16_t)(ybot + 1); pcol[x] = 0; }
    for (int k = 0; k < n; k++) {                                                         /* front (live) to back */
        const uint8_t *L = k ? h3l[(head - (k - 1) + N3D) % N3D] : live;
        int32_t pos = k ? gk[k] + (int32_t)(((int64_t)(gk[k + 1] - gk[k]) * ph) >> 12) : 0;
        int32_t d = gk[rows - 1] ? (int32_t)(((int64_t)pos << 12) / gk[rows - 1]) : 0;   /* 0 front .. 4096 back */
        int base, a, dim, a8, rw, xo, xs, xe;
        uint32_t bstep, bpos;
        uint16_t *col;
        const uint16_t *rt = k ? 0 : rt0;
        if (d > 4096) break;                                                              /* (the oldest row glided past the back) */
        base = ybot - (int)(((int64_t)rise * d) >> 12); a = amp - (int)(((int64_t)amp * 2 * d) >> 14);   /* the back: half the amplitude */
        dim = (int)((15 * (int64_t)d) >> 12); a8 = (a << 8) / 255;                       /* older rows darker: 16 shades, 100 % .. 9/16 */
        rw = w->w - (int)(((int64_t)w->w * 2 * d) >> 14); xo = (w->w - rw) / 2;           /* the row's width 100 % at the front .. 50 % at the back, centred */
        xs = xo > xa ? xo : xa; xe = xo + rw < xb ? xo + rw : xb;
        bstep = rw > 0 ? (uint32_t)(MIF_SCOPE_BINS << 16) / (uint32_t)rw : 0; bpos = (uint32_t)(xs - xo) * bstep;
        col = fb + w->x + xs;
        if (base < y0) break;
        if (dim != last_dim) { rc = rcd[dim > 15 ? 15 : dim]; last_dim = dim; }          /* this depth's colours */
        if (!mk || mx + 2 <= xs || mx - 1 >= xe) px += span3d(col, horizon + xs, ptop + xs, pcol + xs, xe - xs, L, bpos, bstep, base, a8, y0, rc, rt);
        else {                                                                            /* the tuned frequency, a column of its own in every row */
            int m0 = mx - 1 > xs ? mx - 1 : xs, m1 = mx + 2 < xe ? mx + 2 : xe;
            px += span3d(col, horizon + xs, ptop + xs, pcol + xs, m0 - xs, L, bpos, bstep, base, a8, y0, rc, rt);
            for (int x = m0; x < m1; x++) {
                uint32_t bp = bpos + (uint32_t)(x - xs) * bstep;
                int i = (int)(bp >> 16), f = (int)(bp >> 8) & 255, lq = (L[i] << 8) + (L[i + 1] - L[i]) * f, ci = lq >> 9;
                int top = base - ((lq * a8) >> 16), hz = horizon[x];
                uint16_t c, *q;
                if (top < y0) top = y0;
                ptop[x] = (int16_t)top; pcol[x] = (int16_t)(lq >> 1);
                if (top >= hz) continue;
                c = rc[ci]; q = col + (x - xs) + top * LCD_W;
                if (x == mx) { *q = acc; c = mkd; }
                else { *q = aa_mix(c, 0, 6); c = *q; }                                    /* (its edges darkened: visible on any colour of the map) */
                q += LCD_W;
                for (int y = top + 1; y < hz; y++, q += LCD_W) *q = c;
                px += hz - top;
                horizon[x] = (int16_t)top;
            }
            px += span3d(col + (m1 - xs), horizon + m1, ptop + m1, pcol + m1, xe - m1, L, bpos + (uint32_t)(m1 - xs) * bstep, bstep, base, a8, y0, rc, rt);
        }
        if (k & 1) m_radio_sample();                                  /* (v03: every 2nd row: keyed in 3D the FD 31 keep-alive gap) */
    }
    for (int x = xa; x < xb; x++) { uint16_t *q = fb + y0 * LCD_W + w->x + x; for (int y = y0; y < horizon[x]; y++, q += LCD_W) *q = bgc; }   /* the sky */
    if (xb < w->w) { rad_3d_cols = px; return; }
    if (!mk) gfx_rect(w->x + w->w / 2, ybot - 3, 1, 4, ui_pal[K_ACCENT]);                     /* the receive frequency at the front */
    rad_3d_cols = px; rad_3d_hidden = 0; rad_3d_frames++; rad_3d_px = (uint32_t)px;
}
static void scope_empty(const struct uiw *w)
{
    int h = w->rows < w->h ? w->rows : w->h;
    if (w->flags & UIF_3D) { gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]); return; }   /* (20261218: home screen B: sky until the first frame) */
    gfx_rect(w->x, w->y, w->w, h, ui_pal[K_SCOPE]);
    grid(w, h);
    gfx_rect(w->x + w->w / 2, w->y, 1, h, ui_pal[K_ACCENT]);
    if (h < w->h) { if (wfc_key != (rad_theme | rad_wfmap << 4)) wfc_init(); gfx_rect(w->x, w->y + h, w->w, w->h - h, wfc[0]); }
}
/* 20261219 (owner: not smooth): a steady cadence, locked to the IF-DSP's frame clock instead of the main loop's milliseconds. The
 * frames come at the stream's rate (10 / 20 / 30 a second, the DSP's own timer) but are TAKEN when the main loop gets to them (a long
 * pass, then two at once); "100 ms since the last line" gave lines 100 / 150 ms apart in turn (emulator: 96..155 ms at 10 a second).
 * Now every frame received (scope_records, also the ones a newer frame superseded) adds the line rate to an accumulator; a line is
 * due when it reaches the frame rate: at 20 frames and 10 lines a second exactly every 2nd frame. What is left in the accumulator =
 * how far the time is between two lines (the 3D glide). */
extern uint32_t scope_records;
static int frames_since(uint32_t *last)
{
    int d = (int)(scope_records - *last);
    *last = scope_records;
    return d < 1 ? 1 : d > 600 ? 1 : d;                             /* (the first frame / a counter jump: one frame) */
}
/* 20261219: the 3D surface's rate follows its cost - a whole surface in under 8 ms (the radio's CPU) = one every frame (20 a second,
 * one pass, the glide in half rows at 10 lines a second); over 10 ms (the emulator's pessimistic 48 MIPS: ~19 ms) = 10 a second (home
 * screen B in HOME3D_PARTS strips). At most ~16 % of the CPU either way; the hysteresis keeps it from switching to and fro. */
int rad_3d_fast;
uint32_t rad_3d_starts; int rad_3d_ph;     /* 3D surfaces begun; the glide phase of the last whole one (tests: capture a steady picture) */
uint32_t rad_3d_us;                         /* the last whole 3D surface, microseconds (all its strips) */
uint32_t rad_3d_fast_us = 8000;              /* the threshold (tests raise it to run the fast path in the emulator) */
static void fast3(uint32_t us) { rad_3d_us = us; rad_3d_fast = rad_3d_fast ? us < rad_3d_fast_us * 5u / 4u : us < rad_3d_fast_us; }
static uint32_t us_since(uint32_t c0) { return (api_cycles() - c0) / 384u; }   /* (the cycle counter, 384 MHz; 20261219: through api_cycles - the app may not read it itself, fw-api boundary) */
/* 20261219v14 (radio, v57: a 64-row surface 59 ms, strips of 15 / 29 ms, the longest pass 32 ms): the surface in STRIPS3D column strips -
 * a constant by the row count (the radio's cost, not a measured time: the same on every build) - and the strips after the first one
 * drawn on the following MAIN-LOOP passes (ui_view_scope_idle), not one a scope frame: 4 strips still make 10 surfaces a second.
 * s3 = the surface being drawn (its snapshot of the history, the live levels and the glide phase) */
#define STRIPS3D(rows) ((rows) <= 32 ? 2 : (rows) <= 64 ? 4 : (rows) <= 96 ? 6 : (rows) <= 128 ? 8 : 12)
static struct { const struct uiw *w; int part, parts, head, n, ph; uint32_t sum, smax; uint8_t live[MIF_SCOPE_BINS + 1]; } s3 FASTBSS;
uint32_t rad_3d_strip_max, rad_3d_strips;  /* the last whole surface: its longest strip (us), its strip count (console `scope ui`) */
static int strip3d(const struct uiw *w)     /* the next strip; 1 = the surface is whole */
{
    uint32_t c1 = api_cycles();
    int p = s3.parts > 0 ? s3.parts : 1;
    scope_3d(w, s3.live, w->w * s3.part / p, w->w * (s3.part + 1) / p, s3.head, s3.n, s3.ph);
    rad_prof_us[2] = us_since(c1); s3.sum += rad_prof_us[2];
    if (!s3.part || rad_prof_us[2] > s3.smax) s3.smax = rad_prof_us[2];
    if (++s3.part < p) return 0;
    s3.part = 0; fast3(s3.sum); rad_3d_ph = s3.ph; rad_3d_strip_max = s3.smax; rad_3d_strips = (uint32_t)p;
    return 1;
}
void ui_view_scope_idle(void)
{
    const struct uiw *w = scope_w();
    uint32_t c0;
    if (!s3.part || !w || w != s3.w || !rad_view_can) return;
    c0 = api_cycles();
    if (strip3d(w)) gfx_present(w->x, w->y, w->w, w->rows < w->h ? w->rows : w->h);   /* (the 3D panel, whole) */
    rad_scope_us = us_since(c0);
}
uint32_t rad_scope_drawn, rad_scope_t_draw;  /* frames drawn (rad_scope_frames: received), when the last one was drawn */
void ui_view_scope_frame(const uint8_t *bins, int floor, int draw)
{
    const struct uiw *w = scope_w();
    uint32_t t = ms_now(), c0 = api_cycles(), c1;
    static int last3d = -1, accn, sm_ok, lacc, f3;
    static int line3;
    static uint32_t acc[MIF_SCOPE_BINS], nf_last;
    static uint8_t accmax[MIF_SCOPE_BINS], live[MIF_SCOPE_BINS];
    static int32_t sm[MIF_SCOPE_BINS];
    int is3d = rad_scope3d || (w && (w->flags & UIF_3D)), push, sp = is3d ? rad_3d_speed : rad_wf_speed, ph, fr10, df;   /* (20261218: style=3d = always 3D) */
    int py = 0, ph_ = w ? w->h : 0;                               /* the rows of the widget to present */
    sp = sp < 0 || sp > 5 ? 1 : sp;
    fr10 = (rad_scope_rate >= 1 && rad_scope_rate <= 3 ? rad_scope_rate : 2) * 100;   /* frames a second x 10 */
    df = frames_since(&nf_last); f3 = f3 + df > 1000 ? 1000 : f3 + df;   /* (frames since the last 3D surface) */
    for (int i = 0; i < MIF_SCOPE_BINS; i++) {                     /* the live trace (smoothed) and the pending history line */
        int32_t v = (int32_t)bins[i] << 8;
        if (!sm_ok || !rad_scope_smooth) sm[i] = v;
        else { int32_t d = v - sm[i], r = (1 << rad_scope_smooth) - 1; sm[i] += d >= 0 ? (d + r) >> rad_scope_smooth : -((-d + r) >> rad_scope_smooth); }   /* (20261219v11: rounded away
                                                                    * from 0: a steady band reaches its value exactly from either side - truncated, where it stopped
                                                                    * depended on how many frames the main loop took) */
        live[i] = (uint8_t)(sm[i] >> 8);
        acc[i] += bins[i];
        if (!accn || bins[i] > accmax[i]) accmax[i] = bins[i];
    }
    sm_ok = 1; accn++;
    lacc += df * speed_t10[sp];                                    /* (lines a second x 10 per frame; a line at the frame rate x 10) */
    push = lacc >= fr10;
    if (push) { lacc -= fr10; if (lacc >= fr10) lacc = 0; }         /* (frames lost: one line, not a burst) */
    if (push) {
        uint8_t *l = hist[hist_head = (hist_head + 1) % NHIST];
        for (int i = 0; i < MIF_SCOPE_BINS; i++) { l[i] = rad_scope_acc ? accmax[i] : (uint8_t)(acc[i] / (uint32_t)accn); acc[i] = 0; }
        accn = 0; rad_hist_lines++; wf_seq++;
        memcpy(rad_hist_last, l, MIF_SCOPE_BINS);
        if (hist_n < NHIST) hist_n++;
        if (wf_pend < NHIST) wf_pend++;
        h3_push(l, floor);                                                 /* (v09: the 3D surface's own, longer history) */
    }
    ph = lacc * 4096 / fr10;                                        /* the glide of the 3D history: 0 .. 4095 between two lines */
    if (push) line3 = 1;                                            /* (a line since the last 3D surface began, also on a frame not drawn) */
    if (!rad_view_can || !draw || !w) return;
    if (wfc_key != (rad_theme | rad_wfmap << 4)) wfc_init();
    if (last3d != is3d) { last3d = is3d; scope_empty(w); }
    rad_scope_drawn++; rad_scope_t_draw = t;
    h3_levels();
    if (is3d) {                                                     /* v09: the 3D surface (10 / s; rad_3d_fast: every frame) over the 2D waterfall */
        /* the surface in HOME3D_PARTS column strips on as many frames (home screen B and, 20261219v11, the SCOPE screen's 3D too: no
         * pass over ~15 ms in the emulator); the waterfall under it (SCOPE) goes on every frame; the panel is shown when a surface is whole */
        int done = 0, start = 0, rows2;
        int rows3 = rad_3d_rows < 8 ? 8 : rad_3d_rows > N3D ? N3D : rad_3d_rows;
        int need3 = rad_3d_fast ? 1 : fr10 * (int)HOME3D_MS / 10000, lpf = fr10 % speed_t10[sp] ? 0 : fr10 / speed_t10[sp];   /* (frames a surface, frames a line) */
        if (w != s3.w) { s3.w = w; s3.part = 0; }
        if (!s3.part && f3 >= need3 && (line3 || lpf != need3 || f3 >= 2 * need3)) {     /* a new surface: 10 a second (fast: every frame); when a line comes every
                                                                       * surface, the surface starts with the line (the same glide phase every time) */
            f3 = 0; start = 1; line3 = 0;
            s3.parts = rad_3d_fast ? 1 : STRIPS3D(rows3);
            s3.sum = 0; rad_3d_starts++;
            levels(s3.live, live, floor, kl12()); s3.head = h3_head; s3.n = h3_n;
            s3.ph = lpf == need3 ? 0 : ph;                           /* (a line every surface: the surface begins with its line, glide phase 0 by
                                                                       * definition - also when that frame was not drawn and it begins one frame later; the
                                                                       * glide matters at slower lines; a steady band gives the same picture every time) */
        }
        if (s3.part || start) done = strip3d(w);
        c1 = api_cycles(); rows2 = waterfall_2d(w, floor); rad_prof_us[1] = us_since(c1);   /* (home screen B: no waterfall, 0) */
        if (!done) py = w->rows;                                    /* (the surface not whole yet: only the waterfall below) */
        if (!rows2) ph_ = w->rows;
        if (!done && !rows2) { rad_scope_us = us_since(c0); return; }
    }
    else {
        c1 = api_cycles(); spec_2d(w, live, floor); rad_prof_us[0] = us_since(c1);
        c1 = api_cycles(); if (!waterfall_2d(w, floor)) ph_ = w->rows; rad_prof_us[1] = us_since(c1);   /* (no new row: only the spectrum to show) */
    }
    c1 = api_cycles();
    if (ph_ > w->h) ph_ = w->h;
    if (py < ph_) gfx_present(w->x, w->y + py, w->w, ph_ - py);   /* the finished frame, in one copy: no half-drawn scope on the panel */
    rad_prof_us[3] = us_since(c1);
    rad_scope_us = us_since(c0);
    if (rad_scope_us > rad_scope_us_max) rad_scope_us_max = rad_scope_us;
}

/* 20261218: a filter tile's pass band to scale (mock-up sheet_filter.png): axis 120 px for the widest filter of the mode + 1/15, the
 * carrier (0) at the vertical tick; a trapezoid 36 px high, 3 px slopes; the filter in use in the accent */
static void khz_label(int hz, char *o, int cap, const char *u)
{
    int a = hz < 0 ? -hz : hz;
    if (a % 1000) snprintf_(o, cap, "%s%d.%d%s", hz < 0 ? "-" : hz > 0 && !*u ? "+" : "", a / 1000, a % 1000 / 100, u);
    else snprintf_(o, cap, "%s%d%s", hz < 0 ? "-" : "", a / 1000, u);
}
static void fil_diagram(const struct uiw *w, int on)
{
    int lo1, hi1, lo, hi, k = rad_fil_edges(rad_mode, 1, &lo1, &hi1), bx = w->x + 15, by = w->y + 148, amin, amax, xl, xh, x0;
    char s[16];
    uint16_t fill = on ? RGB(0x5A, 0x3F, 0x0C) : ui_pal[K_FILL], line = on ? ui_pal[K_ACCENT] : ui_pal[K_CYAN];
    if (!k) return;
    rad_fil_edges(rad_mode, w->barg + 1, &lo, &hi);
    amax = hi1 + hi1 / 15; amin = k == 2 ? -amax : 0;
#define FX(hz) (bx + (int)((int64_t)((hz) - amin) * 120 / (amax - amin)))
    x0 = FX(0); xl = FX(lo); xh = FX(hi);
    gfx_rect(bx, by, 120, 1, ui_pal[K_DIM]);
    gfx_rect(x0, by - 46, 1, 52, ui_pal[K_DIM]);
    for (int y = by - 36; y < by; y++) {                           /* the trapezoid's inside, row by row */
        int d = (y - (by - 36)) * 6 / 36, a = xl + 3 - d, b = xh - 3 + d;
        if (b > a) gfx_rect(a, y, b - a, 1, fill);
    }
    aa_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    aa_line((xl - 3) * 16 + 8, by * 16 + 8, (xl + 3) * 16 + 8, (by - 36) * 16 + 8, line);
    aa_line((xl + 3) * 16 + 8, (by - 36) * 16 + 8, (xh - 3) * 16 + 8, (by - 36) * 16 + 8, line);
    aa_line((xh - 3) * 16 + 8, (by - 36) * 16 + 8, (xh + 3) * 16 + 8, by * 16 + 8, line);
    aa_clip(0, 0, LCD_W, LCD_H);
    if (k == 2) khz_label(-hi1, s, sizeof s, ""); else snprintf_(s, sizeof s, "0");
    uf_text(F_SMALL, FX(k == 2 ? -hi1 : 0) - uf_width(F_SMALL, s) / 2, by + 16, ui_pal[K_DIM], UF_BLEND, s);
    khz_label(hi1, s, sizeof s, " kHz");
    { int tw = uf_width(F_SMALL, s), xr = FX(hi1) - tw / 2; if (xr + tw > w->x + w->w - 4) xr = w->x + w->w - 4 - tw; uf_text(F_SMALL, xr, by + 16, ui_pal[K_DIM], UF_BLEND, s); }
#undef FX
}
/* ---------------------------------------------------------------- one widget */
void ui_draw_widget(const struct uiw *cw, int full)
{
    struct uiw *w = (struct uiw *)cw;
    char t[96], b[80]; int st = 0, on = 0;
    uint32_t h = 2166136261u;
    b[0] = 0;
    if (w->bind > B_TEXT) st = ui_bind_text(w->bind, w->barg, b, sizeof b);
    if (w->on) on = ui_bind_text(w->on, 0, t, sizeof t) != 0;
    if (w->type == W_KEY && (w->bind == B_ACCEL || w->bind == B_GNSS) && st) on = 1;   /* 20261220: the MOTION / GPS keys show their own state (FREEZE, SYS, USED) */
    snprintf_(t, sizeof t, "%s%s", w->text, b);
    switch (w->type) {
    case W_METER: case W_NEEDLE:
        h = hashi(hashi(hashi(h, rad_meter_shown()), rad_meter_style), rad_theme);
        if (full || h != w->sig) { w->sig = h; rad_view_meter_reset(); w->sig = h; ui_view_meter(1); }
        return;
    case W_SCOPE:
        h = hashi(hashi(hashi(h, rad_scope), rad_theme), ui_cur);
        if ((full || h != w->sig) && rad_view_can) { w->sig = h; scope_empty(w); gfx_present(w->x, w->y, w->w, w->h); }
        return;
    case W_DECO: case W_WFALL: if (w->type == W_DECO && w->rows == 301) datv_widget(w, full); else dgv_widget(w, full); return;           /* M3: the decode list, the decoder waterfall (dgview.c) */   /* (20261219: rows=301 = the DATV picture, datvview.c) */
    case W_APRSL: case W_MAP: aprsv_widget(w, full); return;          /* 20261218: the APRS station list, the map (aprsview.c) */
    case W_LEVEL: case W_AXES: case W_TRACE: motion_widget(w, full); return;   /* 20261220: the MOTION screen (motion.c) */
    case W_SKY: case W_SNR: gnssv_widget(w, full); return;          /* 20261220: the GPS screen (gnssview.c) */
    case W_AMETER: am_widget(w, full); return;                      /* 20261222v95: the METER screen's analog meter (ameter.c) */
    case W_LIST: {
        int n = rad_menu_count(), page = rad_menu_page * w->rows;
        h = hashi(hashi(hashi(h, rad_sel), page), rad_theme);
        for (int k = 0; k < w->rows && page + k < n; k++) { rad_menu_val(page + k, b, sizeof b); h = hashi(hash(b, h), rad_menu_cur(page + k)); }
        if (!full && h == w->sig) return;
        w->sig = h;
        if (!rad_view_can) return;
        gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
        for (int k = 0; k < w->rows; k++) {
            int i = page + k, rh = w->h / w->rows, y = w->y + k * rh;
            if (i >= n) continue;
            rad_menu_val(i, b, sizeof b);
            {   /* 20261218: a list row is a chip (the shared surface): the current value of a choice list = in use (shade, accent
                 * ring and name), the MULTI selection = the dim ring; the name left, the value right in the accent, the chevron dim */
                struct uiw r = *w; int cur = rad_menu_cur(i);
                r.y = (int16_t)y; r.h = (int16_t)(rh - 4); r.bd = UI_NONE;
                surface(&r, cur ? SURF_ON : i == rad_sel ? SURF_SEL : SURF_NORMAL, PC(w->bg));
                text_in(w, w->x + 8, y, w->w - 34, rh - 4, rad_menu_item(i), cur ? ui_pal[K_CUR] : ui_pal[K_TEXT], w->font, 0);
                text_in(w, w->x + 8, y, w->w - 34, rh - 4, b, ui_pal[K_ACCENT], w->font, 2);
                text_in(w, w->x + w->w - 24, y, 18, rh - 4, ">", ui_pal[K_DIM], w->font, 1);
            }
            m_radio_sample();
        }
        return; }
    default: break;
    }
    h = hash(t, h);
    h = hashi(hashi(hashi(hashi(h, st), on), rad_theme), rad_on);
    if (w->type == W_FREQ) { uint64_t d = rad_disp_hz(); h = hashi(hashi(hashi(hashi(hashi(h, rad_step), mif_held()), (int)(uint32_t)d), (int)(d >> 32)), w->bind == B_FREQ_MAIN ? rad_freq_tx_class() : 0); }
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    switch (w->type) {
    case W_BOX:                                                     /* with a border: rounded (radius 8, anti-aliased corners) */
        if (w->bd != UI_NONE) aa_rrect(w->x, w->y, w->w, w->h, 8, w->bg != UI_NONE ? PC(w->bg) : ui_pal[K_BG], PC(w->bd), ui_pal[K_BG]);
        else if (w->bg != UI_NONE) gfx_rect(w->x, w->y, w->w, w->h, PC(w->bg));
        break;
    case W_BAR: {                                                   /* a level bar (bind: per mille): rounded track, rounded fill */
        int r = w->h / 2, fw = st * (w->w - 4) / 1000;
        aa_rrect(w->x, w->y, w->w, w->h, r, ui_pal[K_BARBG], ui_pal[K_LINE], back(w));
        if (fw > 2) aa_rrect(w->x + 2, w->y + 2, fw, w->h - 4, r > 2 ? r - 2 : 1, w->fg == K_TEXT ? ui_pal[K_CYAN] : PC(w->fg), -1, ui_pal[K_BARBG]);
        break; }
    case W_SEP: gfx_rect(w->x, w->y, w->w, w->h, PC(w->fg)); break;
    case W_LABEL:
        if (w->bind == B_BATT) {                                    /* 20261218 (owner): the battery instead of the RX tag: "87%" + a glyph
                                                                     * (outline, fill = the level; charging: the fill cyan with a "+"); no pack:
                                                                     * the supply's name ("DC" / "USB") and no glyph */
            int n = (int)strlen(t), chg = n && t[n - 1] == '+', gx = w->x + w->w - 22, gy = w->y + (w->h - 10) / 2;
            if (chg) t[n - 1] = 0;
            gfx_rect(w->x, w->y, w->w, w->h, back(w));
            if (st < 0) { text_in(w, w->x, w->y, w->w, w->h, t, ui_pal[K_DIM], w->font, 2); break; }
            text_in(w, w->x, w->y, w->w - 24, w->h, t, st <= 15 ? ui_pal[K_ACCENT] : ui_pal[K_DIM], w->font, 2);
            frame(gx, gy, 18, 10, ui_pal[K_DIM]);
            gfx_rect(gx + 18, gy + 3, 2, 4, ui_pal[K_DIM]);
            if (st > 0) gfx_rect(gx + 2, gy + 2, (14 * st + 50) / 100 > 0 ? (14 * st + 50) / 100 : 1, 6, chg ? ui_pal[K_CYAN] : st <= 15 ? ui_pal[K_ACCENT] : ui_pal[K_TEXT]);
            if (chg) { gfx_rect(gx + 6, gy + 4, 6, 2, ui_pal[K_BG]); gfx_rect(gx + 8, gy + 2, 2, 6, ui_pal[K_BG]); }
            break;
        }
        if (w->bind == B_TX) {                                      /* v12: the TX / TUNE key: red while transmitting, dim while TX is not enabled */
            gfx_rect(w->x, w->y, w->w, w->h, back(w));
            if (st == 2) { aa_rrect(w->x + 1, w->y + 2, w->w - 2, w->h - 4, 4, RGB(0xD8, 0x10, 0x10), -1, back(w)); text_in(w, w->x, w->y, w->w, w->h, t, RGB(0xFF, 0xFF, 0xFF), w->font, 1); }
            else { aa_rrect(w->x + 1, w->y + 2, w->w - 2, w->h - 4, 4, back(w), st ? ui_pal[K_TEXT] : ui_pal[K_DIM], back(w)); text_in(w, w->x, w->y, w->w, w->h, t, st ? ui_pal[K_TEXT] : ui_pal[K_DIM], w->font, 1); }
            break;
        }
        gfx_rect(w->x, w->y, w->w, w->h, back(w));
        if (w->bd != UI_NONE) aa_rrect(w->x, w->y, w->w, w->h, UI_R, back(w), PC(w->bd), ui_pal[K_BG]);   /* 20261218: a field (an editable value): rounded as every surface */
        text_in(w, w->bd != UI_NONE && w->align == 0 ? w->x + 6 : w->x, w->y, w->bd != UI_NONE && w->align == 0 ? w->w - 6 : w->w, w->h, t, (on || ((w->bind == B_INFO || w->bind == B_KNOB || w->bind == B_MPOP_NAME || w->bind == B_METER_LINE) && st)) ? ui_pal[K_ACCENT] : PC(w->fg), w->font, w->align);
        break;
    case W_FREQ:
        gfx_rect(w->x, w->y, w->w, w->h, back(w));
        if (w->flags & UIF_GROUPS) { if (t[0]) draw_freq_groups(w, w->bind == B_FREQ_MAIN && (!rad_on || mif_held())); break; }
        if (t[0]) draw_freq(w, t, w->bind == B_FREQ_MAIN && (!rad_on || mif_held()));   /* (dim: held, or the receiver not running) */
        break;
    case W_VFOTAG: {
        /* 20261218: a small chip (radius 4): the VFO in use on the chip fill, the other one a dim ring */
        gfx_rect(w->x, w->y, w->w, w->h, back(w));
        aa_rrect(w->x, w->y, w->w, w->h, 4, st ? ui_pal[K_SEL] : back(w), st ? -1 : (int32_t)ui_pal[K_DIM], back(w));
        text_in(w, w->x, w->y, w->w, w->h, t, st ? ui_pal[K_TEXT] : ui_pal[K_DIM], w->font, 1);
        break; }
    case W_KEY: {
        /* 20261218 (UI consistency): every key is a chip (the shared surface): `sel` fill, radius 6, the caption bold (19 px, 14 px
         * when it does not fit or font=label); on= set = in use (shade, accent ring and caption); style=ctx = the screen's primary /
         * context key: the caption in the accent. Dim while the receiver is off (keys: except MENU / BACK / a key that is on). */
        int ctx = w->flags & UIF_CTX, f;
        uint16_t fg = on ? ui_pal[K_ACCENT] : ctx ? ui_pal[K_ACCENT] : PC(w->fg);
        if (w->flags & UIF_CHIP ? !rad_on : !rad_on && w->tap != A_MENU && w->tap != A_BACK && !on) fg = ui_pal[K_DIM];
        if ((w->flags & UIF_CHIP) && w->bind == B_PAMPV && !st) fg = ui_pal[K_DIM];   /* 20261222v95: P.AMP / ATT off = the name dimmed (values only) */
        surface(w, on ? SURF_ON : SURF_NORMAL, PC(w->bg));
        f = w->font != F_BIG ? (w->font == F_LABEL ? F_BOLDL : w->font) : w->flags & UIF_CHIP ? caption_font(t, w->w - 8, 1) : row_caption_font(w, t);
        text_in(w, w->x, w->y, w->w, w->h, t, fg, f, 1);
        break; }
    case W_TILE: {
        int on1 = st == 1 || on;
        uint16_t c1 = on1 ? ui_pal[K_ACCENT] : PC(w->fg), c2 = on1 ? ui_pal[K_TEXT] : ui_pal[K_DIM];
        if ((w->flags & UIF_CHIP) && !t[0] && w->bind == B_BANDSHEET) { gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]); break; }   /* 20261218v30: an unused transverter profile: no tile */
        surface(w, on1 ? SURF_ON : st == 2 ? SURF_SEL : SURF_NORMAL, PC(w->bg));
        if (w->flags & UIF_CHIP) {                                  /* 20261218: a sheet tile (BAND / MODE / FILTER sheets, mock-ups sheet_*.png) */
            char *l2 = t; int c = w->y + w->h / 2, f1, b1, b2;
            while (*l2 && *l2 != '|') l2++;
            if (*l2) *l2++ = 0;
            if (w->flags & UIF_FIL) { f1 = F_HUGE; b1 = w->y + 50; b2 = w->y + 72; }
            else { f1 = uf_width(UF_BOLD, t) > w->w - 8 ? UF_LB : UF_BOLD; b1 = *l2 ? c - 2 : c + uf_cap(f1) / 2; b2 = c + 15; }
            uf_text(f1, w->x + (w->w - uf_width(f1, t)) / 2, b1, c1, UF_BLEND, t);
            if (*l2) uf_text(F_SMALL, w->x + (w->w - uf_width(F_SMALL, l2)) / 2, b2, c2, UF_BLEND, l2);
            if (w->flags & UIF_FIL) fil_diagram(w, on1);
            break;
        }
        {   /* the MENU / FUNCTION tiles: lines split at '|', the block centred. font=big (FUNCTION, owner 20261216v05: bigger names) =
             * the name 19 px bold (14 px bold when too wide), the rest in the label font; otherwise the name 14 px bold, the rest small */
            int big = w->font == F_BIG, hsum = 0, n = 0, y;
            char *p = t;
            for (const char *q = t; ; q++) {
                if (*q == '|' || !*q) { int f = n ? (big ? F_LABEL : F_SMALL) : big ? UF_BOLD : UF_LB; hsum += uf_cap(f) + uf_gdesc(f) + (n ? 3 : 0); n++; }
                if (!*q) break;
            }
            y = w->y + (w->h - hsum) / 2;
            if (y < w->y + 2) y = w->y + 2;
            for (int ln = 0; p && *p; ln++) {
                char *e = p; int f, uf;
                while (*e && *e != '|') e++;
                if (*e) *e++ = 0; else e = 0;
                f = ln ? (big ? F_LABEL : F_SMALL) : big ? caption_font(p, w->w - 8, 1) : F_BOLDL;
                uf = f == F_BOLD ? UF_BOLD : f == F_BOLDL ? UF_LB : f;
                if (ln == 0 && big && f == F_BOLDL) y += (uf_cap(UF_BOLD) - uf_cap(UF_LB)) / 2;
                text_in(w, w->x, y, w->w, uf_cap(uf) + uf_gdesc(uf), p, ln ? c2 : c1, f, 1);
                y += uf_cap(uf) + uf_gdesc(uf) + 3; p = e;
            }
        }
        break; }
    default: break;
    }
}
