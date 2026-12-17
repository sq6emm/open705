/* open705 product firmware (from diag m_radio_view.c 0.8I-0.8L, M1.5) - the widget renderers (ui.h; layouts main/firmware/ui/NAME.LAY, docs/UI_LAYOUT_FORMAT.md).
 * Each widget draws inside its rectangle from its bind (m_ui_lay.c ui_bind_text) and the theme's colours; it remembers a hash of what
 * it shows and redraws only when that changes (no flicker, dirty rectangles only). The meter widgets move 30 times a second; the scope
 * widget draws every panorama frame: 2D spectrum + waterfall, or the 3D waterfall (own rendering, hidden lines removed).
 * Fonts: the 5x7 glyphs at 6x8 (small), 6x14 (label), 12x16 (big); 7-segment digits 42 / 20 / 14 px high (dig_l / dig_m / dig_s). */
#include "ui.h"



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
    int f = font == F_BOLD ? UF_BOLD : font >= F_SEGL ? F_LABEL : font, tw = uf_width(f, s), base;
    if (align == 1) x += (wd - tw) / 2; else if (align == 2) x += wd - tw - 2; else x += 2;
    base = y + (h - uf_cap(f) - uf_gdesc(f)) / 2 + uf_cap(f);
    if (w) uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    uf_text(f, x, base, fg, UF_BLEND, s);
    uf_clip(0, 0, LCD_W, LCD_H);
}
static void small_at(int x, int y_top, const char *s, uint16_t fg) { uf_text(F_SMALL, x, y_top + uf_cap(F_SMALL), fg, UF_BLEND, s); }
static uint16_t back(const struct uiw *w) { return w->bg == UI_NONE ? ui_pal[K_BG] : PC(w->bg); }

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
    int base = w->y + (w->h - uf_cap(fo)) / 2 + uf_cap(fo) - 2, segy = w->y + (w->h - dgof(w)->h - 5) / 2;
    for (const char *q = f; *q; q++) if (*q != '.') total++;
    for (int st = rad_step; st > 1; st /= 10) p10++;
    if (main) ui_freq_n = 0;
    for (int i = 0; i < n; i++) {
        int pw10 = total - k;                   /* (v08: the last digit is the 10 Hz digit) */
        uint16_t c = held ? ui_pal[K_DIM] : !main ? PC(w->fg) : pw10 >= 6 ? ui_pal[K_ACCENT] : pw10 >= 2 ? ui_pal[K_TEXT] : ui_pal[K_HZ];
        if (f[i] == '.') {
            if (is_seg(w)) gfx_rect(cx[i] + cw[i] / 2 - 2, segy + dgof(w)->h - 4, dgof(w)->t > 2 ? 4 : 2, dgof(w)->t > 2 ? 4 : 2, ui_pal[K_DIM]);
            else { char d[2] = "."; uf_text(fo, cx[i], base, ui_pal[K_DIM], UF_BLEND, d); }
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
int ui_freq_digit_step(const struct uiw *w, int x)
{
    int16_t cx[16], cw[16]; char f[16]; int n, k = 0, idx = -1, total = 0, st = 1;
    rad_freq_text(rad_hz, f, sizeof f);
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
void rad_view_meter_reset(void)
{
    peak_px = 0; rad_peak_px = 0; shown_px = shown_pk = -1; shown_np = -1; shown_ml[0] = 0;
    for (int i = 0; i < ui_scr[ui_cur].n; i++) if (ui_scr[ui_cur].w[i].type == W_METER || ui_scr[ui_cur].w[i].type == W_NEEDLE) ui_scr[ui_cur].w[i].sig = 0;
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
static void meter_value_label(const struct uiw *w, int x, int y, int h, int full)
{
    char t[24]; int f = h >= 14 ? F_LABEL : F_SMALL;
    rad_meter_label(t, sizeof t);
    if (!full && streq(t, shown_ml)) return;
    snprintf_(shown_ml, sizeof shown_ml, "%s", t);
    gfx_rect(x, y, ML_W, h, back(w));
    uf_clip(x, y, x + ML_W, y + h);
    uf_text(f, x + 2, y + (h - uf_cap(f)) / 2 + uf_cap(f), rad_meter_shown() == MT_S ? (rad_s_floor() ? ui_pal[K_DIM] : ui_pal[K_TEXT]) : ui_pal[K_ACCENT], UF_BLEND, t);
    uf_clip(0, 0, LCD_W, LCD_H);
}
static void bar_scale(const struct uiw *w)
{
    const struct meter_def *d = &meter_defs[rad_meter_shown()];
    int bx, bw, by, bh, lab = bar_geo(w, &bx, &bw, &by, &bh);
    gfx_rect(w->x, w->y, w->w, w->h, back(w));
    meter_value_label(w, w->x, w->y, bh + 4 > 18 ? 18 : bh + 4, 1);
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
    meter_value_label(w, w->x, w->y, bh + 4 > 18 ? 18 : bh + 4, 0);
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
static void arc_geo(const struct uiw *w, struct arc *g)
{
    static const int32_t A[3] = { 20589, 34315, 51472 };            /* 18, 30, 45 degrees in Q16 rad */
    int lab = w->h >= 28, hh = w->h - (lab ? 14 : 4), k = w->h * 3 < w->w ? 0 : w->h * 2 < w->w ? 1 : 2, r1, r2;
    g->a = A[k];
    r1 = (int)(((int64_t)(w->w / 2 - 14) << 16) / isin(g->a));
    r2 = (int)(((int64_t)hh << 16) / (MQ - icos(g->a)));
    g->r = r1 < r2 ? r1 : r2;
    g->cx = w->x + w->w / 2; g->top = w->y + 3;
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
        int x0, y0, x1, y1, x0q, y0q, x1q, y1q; int32_t q = meter_pos(rad_meter_shown(), d->tick[k]);
        arc_xy(g, q, g->r, &x0, &y0); arc_xy(g, q, g->r - (w->h > 60 ? 8 : 4), &x1, &y1);
        arc_q(g, q, g->r, &x0q, &y0q); arc_q(g, q, g->r - (w->h > 60 ? 8 : 4), &x1q, &y1q);
        aa_line(x0q, y0q, x1q, y1q, ui_pal[K_TEXT]); aa_line(x0q + 10, y0q, x1q + 10, y1q, ui_pal[K_TEXT]);
        if (w->h >= 28 && y0 + 14 <= g->y1) small_at(x0 - uf_width(F_SMALL, d->tl[k]) / 2, y0 + 5, d->tl[k], ui_pal[K_DIM]);
        (void)x1; (void)y1;
    }
    aa_clip(0, 0, LCD_W, LCD_H);
    meter_value_label(w, w->x + 2, w->y + 2, w->h > 60 ? 18 : 12, 1);                   /* (the needle: its value top left) */
}
static void needle_line(const struct uiw *w, const struct arc *g, int32_t pos, uint16_t c, int erase)
{
    int x0, y0, x1, y1;
    if (erase) {                                                    /* the old needle and its blended fringe: 4 px wide, hard */
        arc_xy(g, pos, g->r + 3, &x0, &y0); arc_xy(g, pos, g->r - w->h, &x1, &y1);
        for (int k = -1; k <= 2; k++) line_clip(g, x0 + k, y0, x1 + k, y1, c);
        return;
    }
    arc_q(g, pos, g->r + 3, &x0, &y0); arc_q(g, pos, g->r - w->h, &x1, &y1);   /* a 2 px anti-aliased needle */
    aa_clip(g->x0, g->y0, g->x1, g->y1);
    aa_line(x0 - 6, y0, x1 - 6, y1, c); aa_line(x0 + 10, y0, x1 + 10, y1, c);
    aa_clip(0, 0, LCD_W, LCD_H);
}
static void needle_move(const struct uiw *w, int32_t pos, int full)
{
    struct arc g; arc_geo(w, &g);
    if (full || shown_np < 0) { gfx_rect(w->x, w->y, w->w, w->h, back(w)); arc_scale(w, &g); shown_np = -1; }
    meter_value_label(w, w->x + 2, w->y + 2, w->h > 60 ? 18 : 12, 0);
    if (shown_np >= 0 && pos / 164 == shown_np / 164) return;      /* (1/400 of the scale: no visible change) */
    if (shown_np >= 0) { needle_line(w, &g, shown_np, back(w), 1); arc_scale(w, &g); }
    needle_line(w, &g, pos, (rad_meter_shown() == MT_S && rad_s_floor() ? ui_pal[K_DIM] : ui_pal[K_ACCENT]), 0);
    shown_np = pos;
}
static void meter_widget(const struct uiw *w, int full)
{
    int32_t pos = rad_needle_q16(rad_meter_shown());
    int bx, bw, by, bh, px;
    pos = pos < 0 ? 0 : pos > MQ ? MQ : pos;
    if (w->type == W_NEEDLE) { if (rad_view_can) needle_move(w, pos, full); return; }
    bar_geo(w, &bx, &bw, &by, &bh);
    px = (int)(((int64_t)pos * bw) >> 16);
    if (px >= peak_px) { peak_px = px; t_pk = ms_now(); }          /* peak hold 1 s, then down */
    else if (ms_now() - t_pk > 1000u) { peak_px -= 5; if (peak_px < px) peak_px = px; }
    rad_bar_px = px; rad_peak_px = peak_px;
    if (!rad_view_can) return;
    if (full) { bar_scale(w); shown_px = shown_pk = -1; }
    bar_move(w, px, peak_px);
}
void ui_view_meter(int full)
{
    struct uiscr *s = &ui_scr[ui_cur];
    for (int i = 0; i < s->n; i++) {
        struct uiw *w = &s->w[i];
        if (w->type != W_METER && w->type != W_NEEDLE) continue;
        if (w->type == W_METER && rad_meter_style) {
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
#define NHIST 12                            /* 3D: the live trace + 11 history lines (08L: 12, inside the frame budget) */
static uint8_t hist[NHIST][MIF_SCOPE_BINS]; static int hist_n, hist_head;
static const int16_t speed_t10[6] = { 200, 100, 50, 20, 10, 5 };     /* lines a second x 10 */
int rad_wf_speed = 1, rad_3d_speed = 1;     /* index: 20 / 10 / 5 / 2 / 1 / 0.5 lines a second (2D default 10, 3D default 2) */
int rad_scope_acc;                          /* 0 = average, 1 = peak hold between history lines */
int rad_scope_smooth = 2;                   /* the live trace: 0 off, n = 1/2^n of each new frame */
const char *rad_speed_text(int i) { static const char *const t[6] = { "20 /s", "10 /s", "5 /s", "2 /s", "1 /s", "0.5 /s" }; return t[i < 0 || i > 5 ? 1 : i]; }
uint32_t rad_hist_lines;                    /* history lines pushed (tests) */
uint8_t rad_hist_last[MIF_SCOPE_BINS];      /* the last history line (tests: averaging) */
/* 08L colour maps (the waterfall, the 3D surface): 256 RGB565 entries over the display range REF .. REF + range.
 *   classic  black -> dark blue -> blue -> cyan -> green -> yellow -> orange -> red -> white (perceptual, strength = colour)
 *   mono     black -> the theme's text colour;  theme  the theme's ground -> cyan -> wfhi (0.8I);  NIGHT theme: black -> red */
int rad_wfmap;                              /* 0 classic, 1 mono, 2 theme */
int rad_scope_range = 2;                    /* index: 30 / 45 / 60 / 75 dB (the display range above REF) */
static const int8_t range_db[4] = { 30, 45, 60, 75 };
int rad_range_db(void) { return range_db[rad_scope_range & 3]; }
static uint16_t wfc[256]; static int wfc_key = -1;
static uint16_t rgb(int r, int g, int b) { return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)); }
static void ramp(const uint8_t (*st)[3], int n)                    /* n stops evenly over 0..255 */
{
    for (int i = 0; i < 256; i++) {
        int seg = i * (n - 1) / 256, f = i * (n - 1) - seg * 256;   /* f = 0..255 inside the segment */
        const uint8_t *a = st[seg], *b = st[seg + 1 < n ? seg + 1 : seg];
        wfc[i] = rgb(a[0] + (b[0] - a[0]) * f / 256, a[1] + (b[1] - a[1]) * f / 256, a[2] + (b[2] - a[2]) * f / 256);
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
        for (int k = 0; k < 3; k++) { st[k][0] = (uint8_t)((c[k] >> 11) << 3); st[k][1] = (uint8_t)(((c[k] >> 5) & 63) << 2); st[k][2] = (uint8_t)((c[k] & 31) << 3); }
        ramp((const uint8_t (*)[3])st, rad_wfmap == 2 ? 3 : 2);
    }
    wfc_key = rad_theme | rad_wfmap << 4;
}
static int level(int bin, int floor) { int c = (bin - floor) * 255 / (2 * rad_range_db()); return c < 0 ? 0 : c > 255 ? 255 : c; }   /* 0.5 dB a bin unit */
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
    if (rad_mode == MIF_USB) { lo = 300 + rad_shift; hi = lo + wd - 300; }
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
static int bin_at(const struct uiw *w, int x) { int b = (x - w->x) * MIF_SCOPE_BINS / w->w; return b < 0 ? 0 : b >= MIF_SCOPE_BINS ? MIF_SCOPE_BINS - 1 : b; }
static void spec_2d(const struct uiw *w, const uint8_t *bins, int floor)
{
    int h = w->rows < w->h ? w->rows : w->h, px0, px1, prev = -1;
    pass_band(w, &px0, &px1);
    gfx_rect(w->x, w->y, w->w, h, ui_pal[K_SCOPE]);
    gfx_rect(px0, w->y, px1 - px0, h, ui_pal[K_SHADE]);
    grid(w, h);
    aa_clip(w->x, w->y, w->x + w->w, w->y + h);
    for (int x = w->x; x < w->x + w->w; x++) {                     /* the bottom = the reference, the height = the display range */
        int vq = ((int)bins[bin_at(w, x)] - floor) * h * 16 / (2 * rad_range_db()), yq, yt;   /* (1/16 px) */
        if (vq < 0) vq = 0;
        if (vq > (h - 1) * 16) vq = (h - 1) * 16;
        yq = (w->y + h - 1) * 16 + 8 - vq;
        yt = (yq >> 4) + 1;
        if (yt < w->y + h) gfx_rect(x, yt, 1, w->y + h - yt, ui_pal[K_FILL]);      /* the area under the trace, its top edge soft */
        if (rad_aa) aa_px(x, yq >> 4, ui_pal[K_FILL], 16 - (yq & 15));
        if (prev >= 0) aa_line((x - 1) * 16 + 8, prev, x * 16 + 8, yq, ui_pal[K_CYAN]);   /* the trace: an anti-aliased polyline */
        prev = yq;
        if ((x & 63) == 63) m_radio_sample();                       /* (no knob edge lost while a frame is drawn) */
    }
    aa_clip(0, 0, LCD_W, LCD_H);
    gfx_rect(w->x + w->w / 2, w->y, 1, h, ui_pal[K_ACCENT]);        /* the receive frequency */
}
static void waterfall_2d(const struct uiw *w, const uint8_t *bins, int floor)
{
    uint16_t *fb = gfx_fb;
    int y0 = w->y + w->rows, y1 = w->y + w->h;
    if (y0 >= y1) return;
    for (int y = y1 - 1; y > y0; y--) { memcpy(fb + y * LCD_W + w->x, fb + (y - 1) * LCD_W + w->x, (size_t)w->w * 2); if (!(y & 15)) m_radio_sample(); }
    for (int x = w->x; x < w->x + w->w; x++) fb[y0 * LCD_W + x] = wfc[level(bins[bin_at(w, x)], floor)];   /* colour = strength */
}
/* 3D waterfall (08L, a surface): the live trace in front, the history behind it, drawn BACK TO FRONT (painter's order): each line
 * is filled from its trace down to its own baseline with a dark tint of its level colour, then outlined with an anti-aliased line in
 * the level colour (the waterfall's colour map), darkened with age (not another hue). A ridge hides what is behind it.
 * Perspective: the spacing grows towards the viewer (geometric 0.85), the width narrows to 60 % at the back, the amplitude with it.
 * Each trace: 3-tap spatial smoothing, linear interpolation between the 240 bins (no stair steps); REF / range as the 2D view. */
int rad_3d_cols, rad_3d_hidden;             /* pixels drawn / pixels of farther lines painted over by nearer ones (tests) */
static uint16_t mix16(uint16_t fg, uint16_t bg, int a)            /* a 0..16 */
{
    int r = ((fg >> 11) * a + (bg >> 11) * (16 - a)) >> 4, g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (16 - a)) >> 4, b = ((fg & 31) * a + (bg & 31) * (16 - a)) >> 4;
    return (uint16_t)(r << 11 | g << 5 | b);
}
/* 3D surface (v09, the owner's reference docs/ui_ref/ref_3d_spectrum_aethersdr.jpg for the style): a DENSE surface of the last
 * rad_3d_rows history lines (32..96, default 64) receding upwards in perspective (row spacing shrinks geometrically towards the back,
 * the amplitude with it), the full width at every depth; each point coloured by its level (the colour map, its floor raised to blue:
 * blue mesh -> cyan -> green -> yellow -> red peaks). Drawn FRONT TO BACK with a per-column horizon: a row only paints what lies above
 * everything nearer (vertical spans from its top down to the horizon), so each pixel of the panel is written once - no painter's
 * overdraw, no anti-aliasing needed. The panel is the widget's spectrum height (rows / spec=); the 2D waterfall goes on underneath.
 * The front row is the live trace. Throttled to <= 10 frames a second (rad_3d_fps). v04 (owner: real perspective): a vanishing point -
 * each row is centred and narrows linearly with its depth to 50 % of the width at the back (a trapezoid, the bins resampled to it),
 * the row spacing shrinks faster (0.93 a row) and older rows dim a little more (to 9/16). */
#define N3D 96
static uint8_t h3[N3D][MIF_SCOPE_BINS]; static int16_t h3fl[N3D]; static int h3_n, h3_head;   /* v03: h3fl = the floor each row was pushed with */
int rad_3d_rows = 64, rad_3d_depth = 70, rad_3d_amp = 50;   /* rows, the back's rise in % of the panel, the front's amplitude in % */
uint32_t rad_3d_frames, rad_3d_px;
static void h3_push(const uint8_t *l, int fl) { h3_head = (h3_head + 1) % N3D; memcpy(h3[h3_head], l, MIF_SCOPE_BINS); h3fl[h3_head] = (int16_t)fl; if (h3_n < N3D) h3_n++; }
static void scope_3d(const struct uiw *w, int floor, const uint8_t *live)
{
    static int16_t horizon[LCD_W];
    static uint16_t pal3[64], rc[64], rt[64];
    uint16_t *fb = gfx_fb, bgc = ui_pal[K_SCOPE];
    int y0 = w->y, ph = w->rows < w->h ? w->rows : w->h, ybot = y0 + ph - 1, rows = rad_3d_rows < 8 ? 8 : rad_3d_rows > N3D ? N3D : rad_3d_rows;
    int n = h3_n + 1 > rows ? rows : h3_n + 1, rise = ph * rad_3d_depth / 100, amp = ph * rad_3d_amp / 100, px = 0, last_dim = -1;
    int32_t g = 4096, gsum = 0, gk[N3D], kl = (255 << 16) / (2 * rad_range_db());       /* level per bin unit, Q16 (no divide a pixel) */
    for (int k = 0; k < rows; k++) { gk[k] = gsum; gsum += g; g = g * 93 / 100; }        /* depth of row k: sum of 0.93^i (Q12; v04: 0.95 -> 0.93, deeper) */
    for (int i = 0; i < 64; i++) pal3[i] = wfc[48 + i * 207 / 63];                     /* the colour map from its blue part up */
    bgc = aa_mix(pal3[0], 0, 3);                                                      /* the sky: almost black, a hint of the floor's blue (any theme) */
    for (int x = 0; x < w->w; x++) horizon[x] = (int16_t)(ybot + 1);
    for (int k = 0; k < n; k++) {                                                       /* front (live) to back */
        const uint8_t *b = k ? h3[(h3_head - (k - 1) + N3D) % N3D] : live;
        int rfl = k ? h3fl[(h3_head - (k - 1) + N3D) % N3D] : floor;     /* v03: each history row with the floor it was taken with (radio v02: keyed in
                                                                         * 3D, the receive rows drawn with the transmit scale - and later the transmit
                                                                         * rows with the receive one - turned the whole surface yellow / red) */
        int32_t d = gk[rows - 1] ? (int32_t)(((int64_t)gk[k] << 12) / gk[rows - 1]) : 0; /* 0 front .. 4096 back */
        int base = ybot - (int)(((int64_t)rise * d) >> 12), a = amp - (int)(((int64_t)amp * 2 * d) >> 14);   /* the back: half the amplitude */
        int dim = 16 - (int)((7 * (int64_t)d) >> 12), a8 = (a << 8) / 255;            /* older rows slightly darker: 16 .. 9 (v04: .. 9) */
        int rw = w->w - (int)(((int64_t)w->w * 2 * d) >> 14), xo = (w->w - rw) / 2;  /* v04 (owner): a vanishing point - the row's width 100 % at the front .. 50 % at the back, centred (a trapezoid) */
        uint32_t bstep = rw > 0 ? (uint32_t)(MIF_SCOPE_BINS << 16) / (uint32_t)rw : 0, bpos = 0;
        uint16_t *col = fb + w->x + xo;
        if (base < y0) break;
        if (dim != last_dim) {                                                          /* this depth's colours: fill, ridge (one table a row) */
            for (int i = 0; i < 64; i++) { uint16_t c = dim < 16 ? aa_mix(pal3[i], 0, dim) : pal3[i]; rc[i] = c; rt[i] = aa_mix(0xFFFF, c, 3); }   /* (ridge: 3/16 white over the fill) */
            last_dim = dim;
        }
        for (int x = xo; x < xo + rw; x++, col++, bpos += bstep) {
            int bi = (int)(bpos >> 16), lev = (((int)b[bi < MIF_SCOPE_BINS ? bi : MIF_SCOPE_BINS - 1] - rfl) * kl) >> 16, top, hz = horizon[x];
            uint16_t c, *q;
            lev = lev < 0 ? 0 : lev > 255 ? 255 : lev;
            top = base - ((lev * a8) >> 8);
            if (top < y0) top = y0;
            if (top >= hz) continue;                                                    /* hidden behind something nearer */
            c = rc[lev >> 2];
            q = col + top * LCD_W;
            *q = rt[lev >> 2]; q += LCD_W;
            for (int y = top + 1; y < hz; y++, q += LCD_W) *q = c;
            px += hz - top;
            horizon[x] = (int16_t)top;
        }
        if (k & 1) m_radio_sample();                                  /* (v03: every 2nd row, was 8th: keyed in 3D the FD 31 keep-alive gap reached 131 ms) */
    }
    for (int x = 0; x < w->w; x++) { uint16_t *q = fb + y0 * LCD_W + w->x + x; for (int y = y0; y < horizon[x]; y++, q += LCD_W) *q = bgc; }   /* the sky */
    gfx_rect(w->x + w->w / 2, ybot - 3, 1, 4, ui_pal[K_ACCENT]);                        /* the receive frequency at the front */
    rad_3d_cols = px; rad_3d_hidden = 0; rad_3d_frames++; rad_3d_px = (uint32_t)px;
}
static void scope_empty(const struct uiw *w)
{
    int h = w->rows < w->h ? w->rows : w->h;
    gfx_rect(w->x, w->y, w->w, h, ui_pal[K_SCOPE]);
    grid(w, h);
    gfx_rect(w->x + w->w / 2, w->y, 1, h, ui_pal[K_ACCENT]);
    if (h < w->h) { if (wfc_key != (rad_theme | rad_wfmap << 4)) wfc_init(); gfx_rect(w->x, w->y + h, w->w, w->h - h, wfc[0]); }
}
uint32_t rad_scope_drawn, rad_scope_t_draw;  /* frames drawn (rad_scope_frames: received), when the last one was drawn */
void ui_view_scope_frame(const uint8_t *bins, int floor, int draw)
{
    const struct uiw *w = scope_w();
    uint32_t c0 = ms_now(), t = c0;
    static int last3d = -1, accn, sm_ok;
    static uint32_t acc[MIF_SCOPE_BINS], t_push;
    static uint8_t accmax[MIF_SCOPE_BINS], live[MIF_SCOPE_BINS];
    static int32_t sm[MIF_SCOPE_BINS];
    int push, sp = rad_scope3d ? rad_3d_speed : rad_wf_speed;
    for (int i = 0; i < MIF_SCOPE_BINS; i++) {                     /* the live trace (smoothed) and the pending history line */
        int32_t v = (int32_t)bins[i] << 8;
        if (!sm_ok || !rad_scope_smooth) sm[i] = v; else sm[i] += (v - sm[i]) >> rad_scope_smooth;
        live[i] = (uint8_t)(sm[i] >> 8);
        acc[i] += bins[i];
        if (!accn || bins[i] > accmax[i]) accmax[i] = bins[i];
    }
    sm_ok = 1; accn++;
    push = t - t_push >= (uint32_t)(10000 / speed_t10[sp < 0 || sp > 5 ? 1 : sp]);
    if (push) {
        uint8_t *l = hist[hist_head = (hist_head + 1) % NHIST];
        for (int i = 0; i < MIF_SCOPE_BINS; i++) { l[i] = rad_scope_acc ? accmax[i] : (uint8_t)(acc[i] / (uint32_t)accn); acc[i] = 0; }
        accn = 0; t_push = t; rad_hist_lines++;
        memcpy(rad_hist_last, l, MIF_SCOPE_BINS);
        if (hist_n < NHIST) hist_n++;
        h3_push(l, floor);                                                 /* (v09: the 3D surface's own, longer history) */
    }
    if (!rad_view_can || !draw || !w) return;
    if (wfc_key != (rad_theme | rad_wfmap << 4)) wfc_init();
    if (last3d != rad_scope3d) { last3d = rad_scope3d; scope_empty(w); }
    rad_scope_drawn++; rad_scope_t_draw = t;
    if (rad_scope3d) {                                              /* v09: the 3D surface (<= 10 / s) over the 2D waterfall */
        static uint32_t t3d;
        int h3d = w->rows < w->h ? w->rows : w->h;
        if (t - t3d >= 100u || push) { if (t - t3d >= 100u) { t3d = t; scope_3d(w, floor, live); } if (push) waterfall_2d(w, hist[hist_head], floor); }
        else return;
        (void)h3d;
    }
    else { spec_2d(w, live, floor); if (push) waterfall_2d(w, hist[hist_head], floor); }
    gfx_present(w->x, w->y, w->w, w->h);                           /* the finished frame, in one copy: no half-drawn scope on the panel */
    rad_scope_us = (ms_now() - c0) * 1000u;                     /* (ms resolution: the application has no cycle counter) */
    if (rad_scope_us > rad_scope_us_max) rad_scope_us_max = rad_scope_us;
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
    case W_DECO: case W_WFALL: dgv_widget(w, full); return;           /* M3: the decode list, the decoder waterfall (dgview.c) */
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
            aa_rrect(w->x, y, w->w, rh - 4, 3, i == rad_sel ? ui_pal[K_SEL] : PC(w->bg), ui_pal[K_KEYB], ui_pal[K_BG]);
            if (rad_menu_cur(i)) text_in(w, w->x + 4, y, w->w - 30, rh - 4, rad_menu_item(i), ui_pal[K_CUR], F_BOLD, 0);   /* (v08: current value: accent + bold) */
            else text_in(w, w->x + 4, y, w->w - 30, rh - 4, rad_menu_item(i), ui_pal[K_TEXT], w->font, 0);
            text_in(w, w->x + 4, y, w->w - 30, rh - 4, b, ui_pal[K_ACCENT], w->font, 2);
            text_in(w, w->x + w->w - 22, y, 18, rh - 4, ">", ui_pal[K_DIM], w->font, 1);
            m_radio_sample();
        }
        return; }
    default: break;
    }
    h = hash(t, h);
    h = hashi(hashi(hashi(hashi(h, st), on), rad_theme), rad_on);
    if (w->type == W_FREQ) h = hashi(hashi(h, rad_step), mif_held());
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
        if (w->bind == B_TX) {                                      /* v12: the TX / TUNE key: red while transmitting, dim while TX is not enabled */
            gfx_rect(w->x, w->y, w->w, w->h, back(w));
            if (st == 2) { aa_rrect(w->x + 1, w->y + 2, w->w - 2, w->h - 4, 4, RGB(0xD8, 0x10, 0x10), -1, back(w)); text_in(w, w->x, w->y, w->w, w->h, t, RGB(0xFF, 0xFF, 0xFF), w->font, 1); }
            else { frame(w->x + 1, w->y + 2, w->w - 2, w->h - 4, st ? ui_pal[K_TEXT] : ui_pal[K_DIM]); text_in(w, w->x, w->y, w->w, w->h, t, st ? ui_pal[K_TEXT] : ui_pal[K_DIM], w->font, 1); }
            break;
        }
        gfx_rect(w->x, w->y, w->w, w->h, back(w));
        if (w->bd != UI_NONE) frame(w->x, w->y, w->w, w->h, PC(w->bd));
        text_in(w, w->x, w->y, w->w, w->h, t, (on || ((w->bind == B_INFO || w->bind == B_KNOB || w->bind == B_MPOP_NAME) && st)) ? ui_pal[K_ACCENT] : PC(w->fg), w->font, w->align);
        break;
    case W_FREQ:
        gfx_rect(w->x, w->y, w->w, w->h, back(w));
        if (t[0]) draw_freq(w, t, w->bind == B_FREQ_MAIN && (!rad_on || mif_held()));   /* (dim: held, or the receiver not running) */
        break;
    case W_VFOTAG: {
        uint16_t c = st ? ui_pal[K_TEXT] : ui_pal[K_DIM];
        gfx_rect(w->x, w->y, w->w, w->h, back(w));
        if (rad_night && st) { gfx_rect(w->x, w->y, w->w, w->h, c); text_in(w, w->x, w->y, w->w, w->h, t, ui_pal[K_BG], w->font, 1); }
        else { frame(w->x, w->y, w->w, w->h, c); text_in(w, w->x, w->y, w->w, w->h, t, c, w->font, 1); }
        break; }
    case W_KEY: {
        int ctx = w->flags & 1;
        uint16_t bg = on ? (rad_night ? ui_pal[K_TEXT] : ui_pal[K_ACCENT]) : PC(w->bg), fg = on ? ui_pal[K_BG] : ctx ? ui_pal[K_ACCENT] : PC(w->fg);
        if (!rad_on && w->tap != A_MENU && w->tap != A_BACK && !on) fg = ui_pal[K_DIM];
        {   /* a rounded key (radius 4, anti-aliased corners); the context key with a 2 px accent ring */
            uint16_t ring = ctx ? (rad_night ? ui_pal[K_TEXT] : ui_pal[K_ACCENT]) : PC(w->bd);
            aa_rrect(w->x, w->y, w->w, w->h, 4, bg, ring, ui_pal[K_BG]);
            if (ctx) aa_rrect(w->x + 1, w->y + 1, w->w - 2, w->h - 2, 3, bg, ring, ring);
        }
        text_in(w, w->x, w->y, w->w, w->h, t, fg, w->font, 1);
        break; }
    case W_TILE: {                                                  /* lines split at '|': the first in the label font, the rest small */
        uint16_t bg = st == 1 || on ? ui_pal[K_KEYON] : st == 2 ? ui_pal[K_SEL] : PC(w->bg);
        int big = w->font == F_BIG;                                 /* 20261216v05 (owner: bigger FUNCTION tile texts): font=big = first line big, the
                                                                     * rest in the label font, the block centred vertically; the MENU tiles (no font=) as before */
        char *p = t; int ln = 0, y = w->y + 4;
        aa_rrect(w->x, w->y, w->w, w->h, 4, bg, w->bd != UI_NONE ? (int32_t)(st == 1 ? ui_pal[K_ACCENT] : PC(w->bd)) : -1, ui_pal[K_BG]);
        if (big) {
            int hsum = 0, n = 0;
            for (const char *q = t; ; q++) { if (*q == '|' || !*q) { int f = n ? F_LABEL : F_BIG; hsum += uf_cap(f) + uf_gdesc(f) + (n ? 3 : 0); n++; } if (!*q) break; }
            if (hsum < w->h - 8) y = w->y + (w->h - hsum) / 2;
        }
        while (p && *p) {
            char *e = p; int f = ln ? (big ? F_LABEL : F_SMALL) : (big ? F_BIG : F_LABEL), sy = uf_cap(f) + uf_gdesc(f);   /* (from the font) */
            while (*e && *e != '|') e++;
            if (*e) *e++ = 0; else e = 0;
            text_in(w, w->x, y, w->w, sy, p, ln ? ui_pal[K_DIM] : PC(w->fg), f, 1);
            y += sy + 3; ln++; p = e;
        }
        break; }
    default: break;
    }
}
