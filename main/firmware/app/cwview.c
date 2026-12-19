/* open705 product firmware - the CW decoder's view on the DIGI screen (owner 2026-12-19: CW Skimmer style).
 *
 * In CW the DIGI screen's decode list (W_DECO of ui/DIGI.LAY, dgview.c hands it over) shows one ROW PER SIGNAL (dg.h
 * dg_cw_rows, by audio frequency): frequency (RF kHz when the dial is known, else the audio Hz), WPM, SNR, then the station's
 * text, its newest characters at the right edge (older ones scroll out to the left). A row silent for dg_cw_dim_ms is dimmed,
 * after dg_cw_drop_ms it goes. A tap on a row = listen to that station: the dial moves so that its tone lands on the
 * receiver's CW pitch (MENU > CW > pitch; the rows follow), and the list shows that station's whole text kept (up to
 * DG_CWTEXT - 1 characters), wrapped; a tap there = the rows again. The classic engine (one signal) shows the same way.
 * Self-contained: dgview.c calls cwv_draw / cwv_tap / cwv_clear only. */
#include "app.h"
#include "ui.h"
#include "dg.h"

uint32_t cwv_taps, cwv_tuned;               /* (tests) taps on rows, tunes made */
int32_t  cwv_last_dhz;                      /* (tests) the last tune's dial step */
uint32_t cwv_open_id;                       /* the station whose whole text is shown, 0 = the rows */
uint32_t cwv_rows_drawn, cwv_dimmed;        /* (tests) rows on the screen at the last draw, of them dimmed */

static uint32_t h32(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

/* the longest tail of s that fits w pixels */
static const char *tail_fit(const char *s, int len, int w)
{
    int lo = 0, hi = len;                   /* (binary search on the start: widths grow as the start moves left) */
    while (lo < hi) { int m = (lo + hi) / 2; if (uf_width(F_SMALL, s + m) <= w) hi = m; else lo = m + 1; }
    return s + lo;
}

static void row_head(const struct dg_cwrow *r, char *o, int cap)
{
    if (r->rf_hz) snprintf_(o, cap, "%u.%02u %2u wpm %3d", r->rf_hz / 1000u, r->rf_hz % 1000u / 10u, r->wpm, r->snr);
    else snprintf_(o, cap, "%4u Hz %2u wpm %3d", r->hz, r->wpm, r->snr);
}

static void draw_open(struct uiw *w, const struct dg_cwrow *r, int rows, int rh)
{
    char t[48];
    const char *p = r->text;
    int y = w->y, k, cap = uf_cap(F_SMALL);
    row_head(r, t, sizeof t);
    gfx_rect(w->x, y, w->w, rh - 1, ui_pal[K_SHADE]);
    uf_text(F_SMALL, w->x + 4, y + (rh - cap) / 2 + cap, ui_pal[K_ACCENT], UF_BLEND, t);
    uf_text(F_SMALL, w->x + w->w - 4 - uf_width(F_SMALL, "tap: all stations"), y + (rh - cap) / 2 + cap, ui_pal[K_DIM], UF_BLEND, "tap: all stations");
    /* the whole text wrapped, its end on the last line */
    {
        int len = r->len, lines = 0, start[DG_CWTEXT];
        while (len > 0 && lines < DG_CWTEXT) {      /* lines from the end backwards */
            char cut[DG_CWTEXT];                          /* (tail_fit measures to the NUL: the text cut at len) */
            const char *s;
            memcpy(cut, r->text, (unsigned)len); cut[len] = 0;
            s = r->text + (tail_fit(cut, len, w->w - 8) - cut);
            int st = (int)(s - r->text);
            if (st > 0 && r->text[st - 1] != ' ') { int q = st; while (q < len && r->text[q] != ' ') q++; if (q < len - 1) st = q + 1; }   /* (at a word) */
            if (st >= len) st = len - 1;
            start[lines++] = st; len = st;
        }
        for (k = 0; k < rows - 1 && k < lines; k++) {
            int i = (lines - 1) - ((lines > rows - 1 ? lines - (rows - 1) : 0) + k), e = i == 0 ? r->len : start[i - 1];
            char ln[DG_CWTEXT];
            int n = e - start[i];
            memcpy(ln, p + start[i], (unsigned)n); ln[n] = 0;
            uf_text(F_SMALL, w->x + 4, w->y + (k + 1) * rh + (rh - cap) / 2 + cap, ui_pal[K_TEXT], UF_BLEND, ln);
        }
    }
}

void cwv_draw(struct uiw *w, int full)
{
    const struct dg_cwrow *r[DG_CWROWS];
    int n = dg_cw_rows(r, DG_CWROWS), rows = w->rows > 0 ? w->rows : 1, rh = w->h / rows, k, cap = uf_cap(F_SMALL), dim = 0;
    uint32_t now = ms_now(), h = h32(h32(2166136261u, (uint32_t)rad_theme), cwv_open_id);
    const struct dg_cwrow *open = 0;
    char t[48];
    for (k = 0; k < n; k++) {
        int d = now - r[k]->last_ms > dg_cw_dim_ms;
        h = h32(h32(h32(h32(h, r[k]->id), r[k]->chars), (uint32_t)d), r[k]->hz);
        dim += d;
        if (r[k]->id == cwv_open_id) open = r[k];
    }
    if (cwv_open_id && !open) cwv_open_id = 0;
    if (!full && h == w->sig) return;
    w->sig = h;
    cwv_rows_drawn = (uint32_t)n; cwv_dimmed = (uint32_t)dim;
    if (!rad_view_can) return;
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    if (open) draw_open(w, open, rows, rh);
    else if (!n) uf_text(F_SMALL, w->x + 6, w->y + rh / 2 + cap / 2, ui_pal[K_DIM], UF_BLEND, "CW: no signal yet (one row per station; tap a row: listen)");
    else for (k = 0; k < n && k < rows; k++) {
        const struct dg_cwrow *q = r[k];
        int y = w->y + k * rh, ty = y + (rh - cap) / 2 + cap, x0 = w->x + 150, d = now - q->last_ms > dg_cw_dim_ms;
        uint16_t c = d ? ui_pal[K_DIM] : ui_pal[K_TEXT];
        row_head(q, t, sizeof t);
        if (!(k & 1)) gfx_rect(w->x, y, w->w, rh - 1, ui_pal[K_SHADE]);
        uf_text(F_SMALL, w->x + 4, ty, d ? ui_pal[K_DIM] : ui_pal[K_ACCENT], UF_BLEND, t);
        uf_text(F_SMALL, x0, ty, c, UF_BLEND, tail_fit(q->text, q->len, w->x + w->w - 4 - x0));
        m_radio_sample();
    }
    uf_clip(0, 0, LCD_W, LCD_H);
}

/* a tap on the list: a row = tune it onto the CW pitch and show its whole text; on the whole text = the rows again */
void cwv_tap(struct uiw *w, int x, int y)
{
    const struct dg_cwrow *r[DG_CWROWS];
    int n = dg_cw_rows(r, DG_CWROWS), rows = w->rows > 0 ? w->rows : 1, rh = w->h / rows, k = (y - w->y) / (rh > 0 ? rh : 1);
    (void)x;
    cwv_taps++;
    if (cwv_open_id) { cwv_open_id = 0; w->sig = 0; rad_ui_mark(); return; }
    if (k < 0 || k >= n) return;
    {
        int32_t pitch = app_cwset.pitch ? (int32_t)app_cwset.pitch : 600, hz0 = r[k]->hz, dhz = hz0 - pitch;
        cwv_open_id = r[k]->id;
        if (dhz) {                                  /* (the dial follows: dgview take() hands it to dg_set_dial) */
            rad_set_freq((uint32_t)((int32_t)rad_hz + dhz));
            dg_cw_rows_shift(dhz);
            cwv_tuned++; cwv_last_dhz = dhz;
        }
        { char m[64]; snprintf_(m, sizeof m, "CW %d Hz to pitch %d: dial %s%d Hz", (int)hz0, (int)pitch, dhz < 0 ? "-" : "+", (int)(dhz < 0 ? -dhz : dhz)); rad_say("%s", m); }
    }
    w->sig = 0;
    rad_ui_mark();
}

void cwv_clear(void) { dg_cw_rows_clear(); cwv_open_id = 0; }
