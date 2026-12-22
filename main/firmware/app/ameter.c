/* open705 product firmware (20261222v95) - the METER screen's analog moving-needle meter (layout ui/METER.LAY, widget `ameter`).
 * Our own face design in the spirit of a classic transceiver meter (owner 2026-12-22): a back-lit face with a warm glow, four concentric
 * scales on one needle sweep of +-38 degrees around a pivot below the face, a thin anti-aliased needle with a soft shadow, an optional
 * peak-hold ghost needle. No artwork, logo or font of another maker: the face is drawn here from arcs, ticks and our Nunito fonts.
 *
 * Scales (outer to inner; one needle position 0..1 = the shown meter's own scale, meter.c meter_pos):
 *   S    r 300  S1 3 5 7 9 (S2..S8 minor), +10 +20 +40 +60 dB (+30 / +50 minor) - red above S9 (a 4 px band and red labels)
 *   Po   r 272  0..10 W, labels every 2 W, 1 W minor
 *   SWR  r 244  1 1.5 2 3 5 (inf), red from 3 (the reflection-coefficient scale of meter.c)
 *   ALC  r 216  the ALC zone 0..50 % as a band; a meter with no printed scale of its own (COMP, Id, Vd, Vin, Iin) takes this arc
 * The active scale's name is bold; the value in digits top left, the meter's name top right.
 *
 * Ballistics (am_physics, 100 Hz from input.c rad_meter_physics): a peak detector (attack instant, release tau 0.40 s) drives a second-order
 * movement (w0 18 rad/s, zeta 0.70): fast attack with a slight overshoot, a slow, smooth fall - the detector of a real meter amplifier and the
 * inertia of the moving coil. The ghost needle holds the highest position 1.5 s, then falls at 0.4 of the scale a second.
 *
 * Drawing cost: the face (gradient, scales, labels) is rendered ONCE (screen entered, theme or meter changed) into the canvas and kept in
 * face[] (464 x 174 RGB565, 161 KB of BSS: no flash image, every theme its own colours). A needle move restores only the pixels the old
 * needle(s) covered - row spans of 8 px along the line, from face[] - draws the new needle(s) (exact-coverage strokes, 1/16 px) and presents their two
 * bounding boxes. am_us / am_px count it (tests, console). */
#include "ui.h"

int am_peak_on, am_pm, am_pk_pm, am_test[4];   /* (am_peak_on: stored as meterpeak, default 0 = off; owner 2026-12-22) */
uint32_t am_frames, am_us, am_us_max, am_face_us, am_px;

/* ---------------------------------------------------------------- movement */
#define AM_W0SQ  324                         /* w0 18 rad/s, squared */
#define AM_K8    6451                        /* 2 zeta w0 = 25.2 /s, Q8 */
#define AM_KREL  1638                        /* the detector's release per 10 ms step: 0.01 s / 0.40 s, Q16 */
#define AM_DT    655                         /* 0.01 s, Q16 */
#define AM_HOLD  150                         /* ghost hold: 1.5 s in 10 ms steps */
#define AM_PKFALL (MQ * 4 / 1000)            /* ghost fall per step: 0.4 of the scale a second */
struct am_st { struct needle n; int32_t det, pk; int hold, m; };
static struct am_st st = { { 0, 0 }, 0, 0, 0, -1 };
static void am_step(struct am_st *s, int32_t target)
{
    int64_t a;
    if (target >= s->det) s->det = target;                          /* the detector: attack at once, release exponentially */
    else s->det += (int32_t)(((int64_t)(target - s->det) * AM_KREL) >> 16);
    a = (int64_t)AM_W0SQ * (s->det - s->n.th) - (((int64_t)AM_K8 * s->n.v) >> 8);
    s->n.v += (int32_t)((a * AM_DT) >> 16);
    s->n.th += (int32_t)(((int64_t)s->n.v * AM_DT) >> 16);
    if (s->n.th < -MQ / 50) { s->n.th = -MQ / 50; if (s->n.v < 0) s->n.v = 0; }        /* the pins of a real movement */
    if (s->n.th > MQ + 3 * MQ / 100) { s->n.th = MQ + 3 * MQ / 100; if (s->n.v > 0) s->n.v = 0; }
    if (s->n.th >= s->pk) { s->pk = s->n.th; s->hold = AM_HOLD; }
    else if (s->hold) s->hold--;
    else { s->pk -= AM_PKFALL; if (s->pk < s->n.th) s->pk = s->n.th; }
}
uint32_t am_sweep_t0, am_sweep_ms;          /* console `ui sweep <s>` (bench aid, UI only): the needle driven by a 2 s triangle over the scale */
void am_physics(int meter, int32_t target)
{
    if (am_sweep_ms) {
        uint32_t e = ms_now() - am_sweep_t0, p = e % 2000u;
        if (e >= am_sweep_ms) am_sweep_ms = 0;
        else target = (int32_t)((p < 1000u ? p : 2000u - p) * (uint32_t)MQ / 1000u);
    }
    if (meter != st.m) { st.m = meter; st.pk = st.n.th; st.hold = 0; st.det = target; }   /* another meter: the needle swings over from where it is */
    am_step(&st, target);
    am_pm = (int)(((int64_t)st.n.th * 1000) >> 16); am_pk_pm = (int)(((int64_t)st.pk * 1000) >> 16);
}
/* the step response of this movement, from_pm -> to_pm (per mille of the scale) held 2 s, then back to from_pm:
 * am_test[0] = 10..90 % rise (ms), [1] = overshoot (per mille of the step), [2] = 90..10 % fall (ms), [3] = 2 % settling after the rise (ms) */
__attribute__((section(".text.keep.am_steptest"))) void am_steptest(int from_pm, int to_pm)   /* (kept: only the tests call it) */
{
    struct am_st s; int32_t f = (int32_t)((int64_t)from_pm * MQ / 1000), t = (int32_t)((int64_t)to_pm * MQ / 1000), d = t - f, pk = f;
    int t10 = -1, t90 = -1, f90 = -1, f10 = -1, settle = 0;
    s.n.th = f; s.n.v = 0; s.det = f; s.pk = f; s.hold = 0; s.m = 0;
    for (int k = 1; k <= 200; k++) {
        am_step(&s, t);
        if (t10 < 0 && s.n.th >= f + d / 10) t10 = k;
        if (t90 < 0 && s.n.th >= f + d / 10 * 9) t90 = k;
        if (s.n.th > pk) pk = s.n.th;
        if ((int64_t)(s.n.th - t) * 50 > d || (int64_t)(t - s.n.th) * 50 > d) settle = k;
    }
    for (int k = 1; k <= 400; k++) {
        am_step(&s, f);
        if (f90 < 0 && s.n.th <= f + d / 10 * 9) f90 = k;
        if (f10 < 0 && s.n.th <= f + d / 10) f10 = k;
    }
    am_test[0] = t10 >= 0 && t90 >= 0 ? (t90 - t10) * 10 : -1;
    am_test[1] = d ? (int)((int64_t)(pk - t) * 1000 / d) : 0;
    am_test[2] = f90 >= 0 && f10 >= 0 ? (f10 - f90) * 10 : -1;
    am_test[3] = settle * 10;
}

/* ---------------------------------------------------------------- geometry */
#define AH 43465                             /* the half sweep: 38 degrees in Q16 radians */
#define R_S 300
#define R_PO 272
#define R_SWR 244
#define R_ALC 216
#define R_TIP 307                            /* the needle's tip, just past the S arc's ticks */
#define R_SHIELD 30                          /* the pivot shield: a half disc at the face's bottom centre */
#define FACE_MAXPX (464 * 174)
static uint16_t face[FACE_MAXPX];            /* the rendered face (BSS) */
static int fx, fy, fw, fh, cx, cy, face_ok;  /* the face rectangle; the pivot (below the face) */
static uint32_t face_key;
static int32_t q_mul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 16); }
static int32_t i_sin(int32_t x) { int32_t x2 = q_mul(x, x); return q_mul(x, MQ - q_mul(x2 / 6, MQ - q_mul(x2 / 20, MQ - x2 / 42))); }
static int32_t i_cos(int32_t x) { int32_t x2 = q_mul(x, x); return MQ - q_mul(x2 / 2, MQ - q_mul(x2 / 12, MQ - x2 / 30)); }
static int32_t ang(int32_t pos) { return (int32_t)(((int64_t)(pos - MQ / 2) * (2 * AH)) >> 16); }
static void ptq(int32_t pos, int rq, int *xq, int *yq)        /* the point at scale position pos, radius rq (1/16 px), in 1/16 px */
{
    int32_t a = ang(pos);
    *xq = cx * 16 + 8 + (int)(((int64_t)rq * i_sin(a)) >> 16);
    *yq = cy * 16 + 8 - (int)(((int64_t)rq * i_cos(a)) >> 16);
}
static void geo(const struct uiw *w)
{
    fx = w->x; fy = w->y; fw = w->w; fh = w->h;
    if (fw * fh > FACE_MAXPX) fh = FACE_MAXPX / fw;
    cx = fx + fw / 2; cy = fy + 28 + R_S;                           /* the S arc's top 28 px below the face's top: its labels above it */
}

/* ---------------------------------------------------------------- colours */
struct fpal { uint8_t hi[3], lo[3]; uint16_t ink, dim, red, needle, shadow, bezel, shield, label; };
static struct fpal P;
static void rgb8(uint16_t c, uint8_t *o) { o[0] = (uint8_t)((c >> 11) << 3 | (c >> 13)); o[1] = (uint8_t)(((c >> 5) & 63) << 2 | ((c >> 9) & 3)); o[2] = (uint8_t)((c & 31) << 3 | ((c >> 2) & 7)); }
static void palette(void)
{
    if (rad_theme == 0) {                                           /* DAY: the warm-lit ivory face, black ink, a red zone */
        static const uint8_t hi[3] = { 0xFF, 0xF2, 0xD2 }, lo[3] = { 0xD9, 0xBC, 0x86 };
        memcpy(P.hi, hi, 3); memcpy(P.lo, lo, 3);
        P.ink = RGB(0x1C, 0x16, 0x10); P.dim = RGB(0x5E, 0x4C, 0x36); P.red = RGB(0xC4, 0x1C, 0x12);
        P.needle = RGB(0x14, 0x10, 0x0C); P.shadow = RGB(0xB0, 0x96, 0x6C); P.bezel = RGB(0x2C, 0x28, 0x24);
        P.shield = RGB(0x24, 0x20, 0x1C); P.label = RGB(0xC8, 0xB8, 0x9C);
        return;
    }
    /* NIGHT / PHOSPHOR / AMBER: a dark face in the theme's own hue (never a bright panel at night), the ink = the theme's text */
    rgb8(aa_mix(ui_pal[K_FILL], ui_pal[K_BG], 9), P.hi); rgb8(ui_pal[K_BG], P.lo);
    P.ink = ui_pal[K_TEXT]; P.dim = ui_pal[K_DIM]; P.red = rad_theme == 1 ? ui_pal[K_TEXT] : ui_pal[K_TXWARN];
    P.needle = ui_pal[K_ACCENT]; P.shadow = aa_mix(ui_pal[K_FILL], ui_pal[K_BG], 6); P.bezel = ui_pal[K_LINE];
    P.shield = ui_pal[K_SEL]; P.label = ui_pal[K_DIM];
}

/* ---------------------------------------------------------------- the face */
static const uint8_t bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
static int isq(int v) { int r = 0, b = 1 << 30; if (v <= 0) return 0; while (b > v) b >>= 2; while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; } return r; }
#define FR 12                                /* the face's corner radius */
static void face_fill(int j0, int j1)       /* rows j0 .. j1 - 1 of the face (j0 = 0: the tables first) */
{
    int lx = fw / 2, ly = fh * 62 / 100, ax = fw * 64 / 100, ay = fh * 96 / 100;
    uint32_t kx = (1u << 24) / (uint32_t)(ax * ax), ky = (1u << 24) / (uint32_t)(ay * ay);
    uint8_t bz[3], bg[3];
    static uint16_t lut[65][16], ux[LCD_W];                         /* the glow's colours: 65 levels x the 16 dither phases; the glow's x term */
    rgb8(P.bezel, bz); rgb8(ui_pal[K_BG], bg);
    if (j1 > fh) j1 = fh;
    if (!j0) for (int l = 0; l <= 64; l++)
        for (int d = 0; d < 16; d++) {
            int c[3];
            for (int k = 0; k < 3; k++) c[k] = P.lo[k] + (((int)P.hi[k] - P.lo[k]) * (l * 4) >> 8);
            c[0] += d >> 1; c[1] += d >> 2; c[2] += d >> 1;
            lut[l][d] = RGB565(c[0] > 255 ? 255 : c[0], c[1] > 255 ? 255 : c[1], c[2] > 255 ? 255 : c[2]);
        }
    if (!j0) for (int i = 0; i < fw && i < LCD_W; i++) { int di = i - lx; uint32_t u = ((uint32_t)(di * di) * kx) >> 16; ux[i] = (uint16_t)(u > 1024 ? 1024 : u); }
    for (int j = j0; j < j1; j++) {
        uint16_t *row = gfx_fb + (fy + j) * LCD_W + fx;
        int dj = j - ly; uint32_t uy = ((uint32_t)(dj * dj) * ky) >> 16;
        int sh = j < 12 ? (12 - j) * 10 : 0;                         /* the bezel's soft shadow on the top of the face */
        const uint8_t *bp = bayer + (j & 3) * 4;
        if (!sh && j >= FR && j < fh - FR) {                          /* the inside of the face: the glow from the table; the edges below */
            for (int i = 4; i < fw - 4; i++) {
                uint32_t u = ux[i] + uy; int t = u >= 256 ? 0 : 256 - (int)u;
                row[i] = lut[(t * t >> 8) >> 2][bp[i & 3]];
            }
            for (int i = 0; i < fw; i = i == 3 ? fw - 4 : i + 1) {  /* (the 4 px at each side: the bezel) */
                int depth = (i < fw - 1 - i ? i : fw - 1 - i) * 16 + 16, c[3];
                uint32_t u = ux[i] + uy; int t = u >= 256 ? 0 : 256 - (int)u;
                t = t * t >> 8;
                for (int k = 0; k < 3; k++) {
                    c[k] = P.lo[k] + (((int)P.hi[k] - P.lo[k]) * t >> 8);
                    if (depth < 16) c[k] = (bz[k] * depth + bg[k] * (16 - depth)) >> 4;
                    else if (depth < 40) c[k] = bz[k];
                    else if (depth < 56) c[k] = (c[k] * (depth - 40) + bz[k] * (56 - depth)) >> 4;
                }
                row[i] = RGB565(c[0], c[1], c[2]);
            }
            continue;
        }
        for (int i = 0; i < fw; i++) {
            int di = i - lx, depth, ci = i < FR ? FR - i : i >= fw - FR ? i - (fw - 1 - FR) : 0, cj = j < FR ? FR - j : j >= fh - FR ? j - (fh - 1 - FR) : 0;
            uint32_t u = (((uint32_t)(di * di) * kx) >> 16) + uy;   /* Q8: 256 at the glow's ellipse */
            int t = u >= 256 ? 0 : 256 - (int)u, c[3], d = bayer[(j & 3) * 4 + (i & 3)];
            /* depth = how far inside the rounded outline, 1/16 px (16 = the edge pixel fully inside) */
            if (ci && cj) depth = FR * 16 + 16 - isq(ci * ci * 256 + cj * cj * 256);
            else { int e = i < j ? i : j, e2 = fw - 1 - i < fh - 1 - j ? fw - 1 - i : fh - 1 - j; depth = (e < e2 ? e : e2) * 16 + 16; }
            t = t * t >> 8;                                         /* a softer edge of the glow */
            for (int k = 0; k < 3; k++) {
                int v = P.lo[k] + (((int)P.hi[k] - P.lo[k]) * t >> 8);
                if (sh) v = v * (256 - sh) >> 8;
                c[k] = v;
            }
            /* the outline: outside = the screen's background; 0..16 its anti-aliased edge; 16..40 the bezel (1.5 px); 40..56 into the face */
            for (int k = 0; k < 3; k++) {
                if (depth <= 0) c[k] = bg[k];
                else if (depth < 16) c[k] = (bz[k] * depth + bg[k] * (16 - depth)) >> 4;
                else if (depth < 40) c[k] = bz[k];
                else if (depth < 56) c[k] = (c[k] * (depth - 40) + bz[k] * (56 - depth)) >> 4;
            }
            {   /* RGB565 with an ordered dither: no bands in the glow */
                int r = c[0] + (d >> 1), g = c[1] + (d >> 2), b = c[2] + (d >> 1);
                row[i] = RGB565(r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b);
            }
        }
    }
}
/* ---- anti-aliased shapes by exact coverage (owner 2026-12-22 on the first mock-ups: "smooth everything on the dial"): every pixel near a
 * shape gets the share of it the shape covers, from its distance to the shape's edges in 1/16 px - no stair steps on thick arcs, no uneven
 * Wu pairs on ticks and the needle. Pixel centres are the integer coordinates; the pivot (cx, cy) is a pixel centre. */
static int clamp16(int v) { return v < 0 ? 0 : v > 16 ? 16 : v; }
static void cov_px(int x, int y, uint16_t c, int a256) { if (a256 > 0) aa_px(x, y, c, (a256 + 8) >> 4); }   /* coverage 0..256 */
/* an arc band from radius r0q to r1q (1/16 px) between scale positions p0 .. p1: radial and angular edges anti-aliased */
static void band(int r0q, int r1q, int32_t p0, int32_t p1, uint16_t c)
{
    int32_t a0 = ang(p0), a1 = ang(p1), s0 = i_sin(a0), c0 = i_cos(a0), s1 = i_sin(a1), c1 = i_cos(a1), cm = c0 < c1 ? c0 : c1;
    int ytop = cy - (r1q >> 4) - 2, ybot = cy - (int)(((int64_t)r0q * cm) >> 20) + 2, ro = r1q + 16, ri = r0q - 16;
    for (int y = ytop; y <= ybot; y++) {
        int dyq = (cy - y) * 16, xo, xi;
        if (dyq >= ro || dyq <= 0) continue;
        xo = isq(ro * ro - dyq * dyq); xi = ri > dyq ? isq(ri * ri - dyq * dyq) : 0;
        for (int s = -1; s <= 1; s += 2)
            for (int k = (xi >> 4) + (s < 0 && xi < 16 ? 1 : 0); k <= (xo >> 4) + 1; k++) {
                int dxq = s * k * 16, d = isq(dxq * dxq + dyq * dyq), cr, e0, e1, ca;
                cr = clamp16(d - r0q + 8); { int t = clamp16(r1q - d + 8); if (t < cr) cr = t; }
                e0 = (int)(((int64_t)dxq * c0 - (int64_t)dyq * s0) >> 16);     /* = d sin(angle - a0): + past the start ray */
                e1 = -(int)(((int64_t)dxq * c1 - (int64_t)dyq * s1) >> 16);    /* before the end ray */
                ca = clamp16(e0 + 8); { int t = clamp16(e1 + 8); if (t < ca) ca = t; }
                cov_px(cx + s * k, y, c, cr * ca);
            }
    }
}
static void arc(int r, int32_t p0, int32_t p1, uint16_t c, int width)       /* an arc `width` px wide from r outwards (r = the inner edge's pixel row) */
{
    band(r * 16 - 8, r * 16 - 8 + width * 16, p0, p1, c);
}
/* a radial stroke at scale position pos from radius r0q to r1q (1/16 px), half width w0q at r0 tapering to w1q at r1; the pivot moved by
 * (oxq, oyq) 1/16 px (the needle's shadow); alpha 0..16 (the ghost, the shadow) */
static void stroke(int32_t pos, int r0q, int r1q, int w0q, int w1q, int oxq, int oyq, uint16_t c, int alpha)
{
    int32_t a = ang(pos), s = i_sin(a), co = i_cos(a), tq = (int32_t)(((int64_t)s << 16) / co), dw = r1q > r0q ? (int32_t)(((int64_t)(w1q - w0q) << 16) / (r1q - r0q)) : 0;
    int PX = cx * 16 + oxq, PY = cy * 16 + oyq, wm = w0q > w1q ? w0q : w1q;
    int ya = (PY - (int)(((int64_t)r1q * co) >> 16)) / 16 - 2, yb = (PY - (int)(((int64_t)r0q * co) >> 16)) / 16 + 2;
    for (int y = ya; y <= yb; y++) {
        int dyq = PY - y * 16, xc = PX + (int)(((int64_t)dyq * tq) >> 16);
        for (int x = (xc - wm - 24) >> 4; x <= (xc + wm + 24) >> 4; x++) {
            int dxq = x * 16 - PX;
            int perp = (int)(((int64_t)dxq * co - (int64_t)dyq * s) >> 16), along = (int)(((int64_t)dxq * s + (int64_t)dyq * co) >> 16);
            int w = w0q + (int)(((int64_t)(along - r0q) * dw) >> 16), cw, cl;
            if (perp < 0) perp = -perp;
            cw = clamp16(w + 8 - perp);
            cl = clamp16(along - r0q + 8); { int t = clamp16(r1q - along + 8); if (t < cl) cl = t; }
            cov_px(x, y, c, cw * cl * alpha >> 4);
        }
    }
}
static void tick(int32_t pos, int r0, int r1, uint16_t c, int thick)
{
    int w = thick ? 14 : 9;                                         /* (half widths: 1.75 / 1.1 px wide) */
    stroke(pos, r0 * 16, r1 * 16, w, w, 0, 0, c, 16);
}
static void ring(int xq, int yq, int rq, int hwq, uint16_t c)      /* a circle line of radius rq, half width hwq, centre in 1/16 px */
{
    int r = (rq + hwq) / 16 + 2;
    for (int y = (yq >> 4) - r; y <= (yq >> 4) + r; y++)
        for (int x = (xq >> 4) - r; x <= (xq >> 4) + r; x++) {
            int dx = x * 16 - xq, dy = y * 16 - yq, d = isq(dx * dx + dy * dy) - rq;
            cov_px(x, y, c, clamp16(hwq + 8 - (d < 0 ? -d : d)) * 16);
        }
}
static void disc(int xq, int yq, int rq, int ymax, uint16_t c)      /* a filled disc, rows above ymax only */
{
    int r = rq / 16 + 2;
    for (int y = (yq >> 4) - r; y <= (yq >> 4) + r && y < ymax; y++)
        for (int x = (xq >> 4) - r; x <= (xq >> 4) + r; x++) {
            int dx = x * 16 - xq, dy = y * 16 - yq;
            cov_px(x, y, c, clamp16(rq + 8 - isq(dx * dx + dy * dy)) * 16);
        }
}
static void label_at(int32_t pos, int r, int f, uint16_t c, const char *s, int align)   /* centred on the point (align 0), right end (1) / left end (2) there */
{
    int xq, yq, tw = uf_width(f, s), x, y;
    ptq(pos, r * 16, &xq, &yq);
    x = xq >> 4; y = (yq >> 4) + uf_cap(f) / 2;
    x = align == 1 ? x - tw : align == 2 ? x : x - tw / 2;
    uf_text(f, x, y, c, UF_BLEND, s);
}
static void infinity(int32_t pos, int r, uint16_t c)                /* the SWR scale's last label: two small loops (our fonts have no infinity sign) */
{
    int xq, yq;
    ptq(pos, r * 16, &xq, &yq);
    ring(xq - 8 - 36, yq - 8, 36, 10, c); ring(xq - 8 + 36, yq - 8, 36, 10, c);   /* (ptq's +8: the pixel-corner convention of aa_line) */
}
static int32_t P_(int num, int den) { return (int32_t)((int64_t)num * MQ / den); }
static void scale_generic(int m, int r, int active)                 /* a meter_defs scale on arc r: ticks outwards, labels inside */
{
    const struct meter_def *d = &meter_defs[m];
    arc(r, 0, MQ, P.ink, 1);
    for (int k = 0; k < d->nt; k++) {
        int32_t q = meter_pos(m, d->tick[k]);
        tick(q, r, r + 7, q > d->red ? P.red : P.ink, 1);
        label_at(q, r - 10, F_SMALL, q > d->red ? P.red : P.ink, d->tl[k], 0);
    }
    if (d->red <= MQ) arc(r, d->red, MQ, P.red, 4);              /* (one band over the line: two touching bands would leave a light seam) */
    label_at(-MQ / 22, r, active ? UF_LB : F_SMALL, active ? P.ink : P.dim, d->name, 1);
}
/* the face in stages, one or more per main-loop pass (a whole face at once took ~160 ms of the emulator's time - past the RT-core's
 * 126 ms watchdog, which one main-loop pass must stay far below): 0..5 the glow and bezel in row sixths, 6 S, 7 Po, 8 SWR, 9 ALC,
 * 10 the shield and the copy into face[]. Returns 1 after the last stage. */
#define FACE_STAGES 11
static int face_render(int shown, int stage)
{
    static const int16_t sv[11] = { 13, 27, 40, 53, 67, 80, 93, 107, 120, 0, 0 };          /* S1..S9 on the 0..255 S scale */
    static const int16_t dbv[6] = { 140, 160, 181, 201, 221, 241 };                         /* S9 +10 .. +60 dB */
    static const char *const dbl[6] = { "+10", "+20", "", "+40", "", "+60" };
    int32_t s9 = P_(120, 255), q;
    char t[4];
    if (stage < 6) { if (!stage) palette(); face_fill(stage * ((fh + 5) / 6), (stage + 1) * ((fh + 5) / 6)); return 0; }
    aa_clip(fx + 2, fy + 2, fx + fw - 2, fy + fh - 2);
    switch (stage) {
    case 6:
    /* S: the main scale */
    arc(R_S, 0, MQ, P.ink, 2);
    arc(R_S, s9, MQ, P.red, 5);                                     /* the red zone: one 5 px band over the line (no seams) */
    for (int k = 0; k < 9; k++) {
        q = P_(sv[k], 255);
        tick(q, R_S, k % 2 == 0 ? R_S + 10 : R_S + 6, P.ink, k % 2 == 0);
        if (k % 2 == 0) { t[0] = (char)('1' + k); t[1] = 0; label_at(q, R_S + 19, UF_LB, P.ink, t, 0); }
    }
    for (int k = 0; k < 6; k++) {
        q = P_(dbv[k], 255);
        tick(q, R_S + 4, dbl[k][0] ? R_S + 12 : R_S + 9, P.red, dbl[k][0] != 0);
        if (dbl[k][0]) label_at(q, R_S + 21, UF_LB, P.red, dbl[k], 0);
    }
    label_at(-MQ / 22, R_S, shown == MT_S ? UF_BOLD : F_LABEL, shown == MT_S ? P.ink : P.dim, "S", 1);
    label_at(MQ + MQ / 30, R_S + 19, F_SMALL, P.red, "dB", 2);
    break;
    case 7:
    /* Po: 0..10 W */
    arc(R_PO, 0, MQ, P.ink, 1);
    for (int wt = 0; wt <= 10; wt++) {
        q = P_(wt, 10);
        tick(q, R_PO, wt % 2 ? R_PO + 4 : R_PO + 7, P.ink, wt % 2 == 0);
        if (wt % 2 == 0) { snprintf_(t, sizeof t, "%d", wt); label_at(q, R_PO - 10, F_SMALL, P.ink, t, 0); }
    }
    label_at(-MQ / 22, R_PO, shown == MT_PO ? UF_LB : F_SMALL, shown == MT_PO ? P.ink : P.dim, "Po", 1);
    /* (20261222v96: no "W" after 10 - the TX key sits in that corner; the readout says "Po 5.0W") */
    break;
    case 8:
    /* SWR: 1 .. inf, red from 3 */
    {
        static const int16_t sw[6] = { 10, 15, 20, 30, 50, 0 }; static const char *const sl[5] = { "1", "1.5", "2", "3", "5" };
        int32_t r3 = meter_pos(MT_SWR, 30);
        arc(R_SWR, 0, MQ, P.ink, 1); arc(R_SWR, r3, MQ, P.red, 3);
        for (int k = 0; k < 6; k++) {
            q = k < 5 ? meter_pos(MT_SWR, sw[k]) : MQ;
            tick(q, R_SWR, R_SWR + 7, q >= r3 ? P.red : P.ink, 1);
            if (k < 5) label_at(q, R_SWR - 10, F_SMALL, q >= r3 ? P.red : P.ink, sl[k], 0); else infinity(q, R_SWR - 10, P.red);
        }
        for (int k = 12; k < 50; k += k < 20 ? 1 : k < 30 ? 5 : 10) { if (k == 15 || k == 20 || k == 30) continue; q = meter_pos(MT_SWR, k); tick(q, R_SWR, R_SWR + 4, q >= r3 ? P.red : P.ink, 0); }
        label_at(-MQ / 22, R_SWR, shown == MT_SWR ? UF_LB : F_SMALL, shown == MT_SWR ? P.ink : P.dim, "SWR", 1);
    }
    break;
    case 9:
    /* ALC (the zone), or the scale of a meter that has none printed */
    if (shown == MT_COMP || shown == MT_ID || shown == MT_VD || shown == MT_VDPA || shown == MT_IIN) scale_generic(shown, R_ALC, 1);
    else {
        arc(R_ALC, 0, MQ, P.dim, 1);
        arc(R_ALC, 0, MQ / 2, P.ink, 4);
        tick(0, R_ALC, R_ALC + 7, P.ink, 1); tick(MQ / 2, R_ALC, R_ALC + 7, P.ink, 1); tick(MQ, R_ALC, R_ALC + 5, P.dim, 0);
        label_at(-MQ / 22, R_ALC, shown == MT_ALC ? UF_LB : F_SMALL, shown == MT_ALC ? P.ink : P.dim, "ALC", 1);
    }
    break;
    default:
    /* the pivot shield and our name on it */
    {
        int sy = fy + fh - 2;
        disc(cx * 16, sy * 16, R_SHIELD * 16, sy + 1, P.shield);
        uf_text(F_SMALL, cx - uf_width(F_SMALL, "open705") / 2, sy - 8, P.label, UF_BLEND, "open705");
    }
    aa_clip(0, 0, LCD_W, LCD_H);
    for (int j = 0; j < fh; j++) memcpy(face + j * fw, gfx_fb + (fy + j) * LCD_W + fx, (size_t)fw * 2);
    return 1;
    }
    aa_clip(0, 0, LCD_W, LCD_H);
    return 0;
}

/* ---------------------------------------------------------------- the needle */
static int32_t shown_th = -MQ, shown_pk = -MQ; static int shown_ghost;
static int r0_of(int32_t a)                  /* where the needle comes out from under the shield (or the face's bottom edge), px */
{
    int32_t s = i_sin(a), c = i_cos(a); int D = cy - (fy + fh - 2), ds = (int)(((int64_t)D * (s < 0 ? -s : s)) >> 16);
    if (ds < R_SHIELD) return (int)(((int64_t)D * c) >> 16) + isq(R_SHIELD * R_SHIELD - ds * ds) + 1;
    return (int)(((int64_t)(cy - (fy + fh - 2)) << 16) / c);
}
struct box { int x0, y0, x1, y1; };
static void bb(struct box *b, int x, int y) { if (x < b->x0) b->x0 = x; if (x > b->x1) b->x1 = x; if (y < b->y0) b->y0 = y; if (y > b->y1) b->y1 = y; }
static void needle_draw(int32_t pos, uint16_t c, int ghost, struct box *b)
{
    int32_t a = ang(pos); int x0, y0, x1, y1, r0 = r0_of(a), tip = ghost ? R_TIP - 4 : R_TIP;
    ptq(pos, r0 * 16, &x0, &y0); ptq(pos, tip * 16, &x1, &y1);
    aa_clip(fx + 2, fy + 2, fx + fw - 2, fy + fh - 2);
    if (ghost) stroke(pos, r0 * 16, tip * 16, 8, 6, 0, 0, c, 16);       /* the ghost: 1 px, faded colour */
    else {
        stroke(pos, r0 * 16, tip * 16, 18, 10, 32, 16, P.shadow, 7);   /* a soft shadow 2 px right, 1 px down, 1 px wider, 7/16 */
        stroke(pos, r0 * 16, tip * 16, 13, 6, 0, 0, c, 16);             /* the needle: 1.6 px at the base tapering to 0.75 px at the tip */
    }
    aa_clip(0, 0, LCD_W, LCD_H);
    bb(b, (x0 >> 4) - 2, (y0 >> 4) - 2); bb(b, (x1 >> 4) - 2, (y1 >> 4) - 2); bb(b, (x0 >> 4) + 5, (y0 >> 4) + 4); bb(b, (x1 >> 4) + 5, (y1 >> 4) + 4);
}
static void needle_erase(int32_t pos, struct box *b)                /* the face back under the needle: one short span per row */
{
    int32_t a = ang(pos), s = i_sin(a), c = i_cos(a); int r0 = r0_of(a) - 1, ya, yb;
    int32_t tq = (int32_t)(((int64_t)s << 16) / c);                  /* tan, Q16: x = cx + (cy - y) tan */
    ya = cy - (int)(((int64_t)R_TIP * c) >> 16) - 2; yb = cy - (int)(((int64_t)r0 * c) >> 16) + 4;
    if (ya < fy + 2) ya = fy + 2;
    if (yb > fy + fh - 2) yb = fy + fh - 2;
    for (int y = ya; y < yb; y++) {
        int xc = cx + (int)(((int64_t)(cy - y) * tq) >> 16), xa = xc - 3, xe = xc + 6;
        if (xa < fx + 2) xa = fx + 2;
        if (xe > fx + fw - 2) xe = fx + fw - 2;
        if (xe > xa) { memcpy(gfx_fb + y * LCD_W + xa, face + (y - fy) * fw + (xa - fx), (size_t)(xe - xa) * 2); am_px += (uint32_t)(xe - xa); }
        bb(b, xa, y); bb(b, xe, y);
    }
}

/* ---------------------------------------------------------------- the readouts on the face */
static char shown_val[24], shown_name[24];
#define VB_X (fx + 14)
#define VB_Y (fy + 8)
#define VB_W 108
#define NB_W 120
static void restore(int x, int y, int w, int h) { for (int j = 0; j < h; j++) memcpy(gfx_fb + (y + j) * LCD_W + x, face + (y + j - fy) * fw + (x - fx), (size_t)w * 2); }
static int readouts(int full)                /* 1 = drawn (present VB / NB) */
{
    char v[24], n[24]; int d = rad_dbm, m = rad_meter_shown(), ch = 0;
    rad_dbm = 0; rad_meter_value_text(v, sizeof v); rad_dbm = d;    /* (the S-meter in S units, as home) */
    if (!rad_on) v[0] = 0;
    snprintf_(n, sizeof n, "%s", m == MT_S ? "S-meter" : meter_defs[m].name);
    if (full || !streq(v, shown_val)) {
        snprintf_(shown_val, sizeof shown_val, "%s", v);
        restore(VB_X, VB_Y, VB_W, 26);
        uf_clip(VB_X, VB_Y, VB_X + VB_W, VB_Y + 26);
        uf_text(UF_BOLD, VB_X, VB_Y + 20, m == MT_S && rad_s_floor() ? P.dim : P.ink, UF_BLEND, v);
        uf_clip(0, 0, LCD_W, LCD_H);
        if (!full) gfx_present(VB_X, VB_Y, VB_W, 26);
        ch = 1;
    }
    if (full || !streq(n, shown_name)) {
        int x = fx + fw - 14 - NB_W;
        snprintf_(shown_name, sizeof shown_name, "%s", n);
        restore(x, VB_Y, NB_W, 30);
        uf_clip(x, VB_Y, x + NB_W, VB_Y + 30);
        uf_text(UF_LB, x + NB_W - uf_width(UF_LB, n), VB_Y + 15, P.ink, UF_BLEND, n);
        if (am_peak_on) uf_text(F_SMALL, x + NB_W - uf_width(F_SMALL, "peak hold"), VB_Y + 28, P.dim, UF_BLEND, "peak hold");
        uf_clip(0, 0, LCD_W, LCD_H);
        if (!full) gfx_present(x, VB_Y, NB_W, 30);
        ch = 1;
    }
    return ch;
}

/* ---------------------------------------------------------------- the widget */
static void needles(int full)
{
    struct box b = { LCD_W, LCD_H, 0, 0 };
    int32_t th = st.n.th, pk = st.pk;
    int ghost = am_peak_on && pk - th > MQ / 100 && rad_on;
    uint32_t c0 = api_cycles();
    if (!rad_on) th = 0;
    if (!full && (th - shown_th < 16 && shown_th - th < 16) && ghost == shown_ghost && (!ghost || (pk - shown_pk < 16 && shown_pk - pk < 16))) return;
    am_px = 0;
    if (!full) {
        if (shown_th > -MQ) needle_erase(shown_th, &b);
        if (shown_ghost) needle_erase(shown_pk, &b);
    }
    if (ghost) needle_draw(pk, aa_mix(P.needle, RGB565(P.hi[0], P.hi[1], P.hi[2]), 7), 1, &b);   /* the ghost: the needle's colour faded into the face */
    needle_draw(th, rad_meter_shown() == MT_S && rad_s_floor() ? P.dim : P.needle, 0, &b);
    shown_th = th; shown_pk = pk; shown_ghost = ghost;
    if (!full && b.x1 > b.x0) gfx_present(b.x0, b.y0, b.x1 - b.x0 + 1, b.y1 - b.y0 + 1);
    am_frames++; am_us = (api_cycles() - c0) / 384u; if (am_us > am_us_max) am_us_max = am_us;
}
static int building = -1, build_shown;      /* the next face stage (-1 = none being built), the meter it is built for */
static uint32_t build_key, build_us;
uint32_t am_face_pass_us;                   /* the longest main-loop pass spent on the face (tests: far below the 126 ms watchdog) */
static void finish(void)                    /* the face is in the canvas: the readouts, the needles, shown at once */
{
    st.pk = st.n.th; st.hold = 0;                                   /* (no ghost left over from before: the screen, the meter or the theme is new) */
    shown_th = shown_pk = -MQ; shown_ghost = 0;
    readouts(1);
    needles(1);
    {   /* widgets laid over the face (METER.LAY: the TX key in its bottom right corner) drawn again on the new face */
        const struct uiscr *s = &ui_scr[ui_cur];
        for (int i = 0; i < s->n; i++) {
            struct uiw *o = (struct uiw *)&s->w[i];
            if (o->type == W_AMETER || o->x >= fx + fw || o->x + o->w <= fx || o->y >= fy + fh || o->y + o->h <= fy) continue;
            o->sig = 0; ui_draw_widget(o, 1);
        }
    }
    gfx_present(fx, fy, fw, fh);
}
static void build_step(void)                /* face stages for up to ~12 ms of this pass (at least one) */
{
    uint32_t c0 = api_cycles(), us;
    while (building >= 0) {
        if (face_render(build_shown, building)) { building = -1; face_key = build_key; face_ok = 1; }
        else building++;
        if ((api_cycles() - c0) / 384u > 12000u) break;
    }
    us = (api_cycles() - c0) / 384u; build_us += us;
    if (us > am_face_pass_us) am_face_pass_us = us;
    if (building < 0) { am_face_us = build_us; finish(); }
}
void am_widget(struct uiw *w, int full)
{
    uint32_t key = (uint32_t)rad_theme | (uint32_t)rad_meter_shown() << 4 | (uint32_t)w->x << 9 | (uint32_t)w->y << 18;   /* (what the face shows; "peak hold" is a readout) */
    if (!full && w->sig == key + 1) { if (building >= 0 && rad_view_can) { geo(w); build_step(); } return; }
    w->sig = key + 1;
    if (!rad_view_can) return;
    geo(w);
    if (!face_ok || key != face_key) {                              /* a new face: built over the next passes (the canvas keeps the rest) */
        face_ok = 0; building = 0; build_key = key; build_shown = rad_meter_shown(); build_us = 0;
        build_step();
        return;
    }
    restore(fx, fy, fw, fh);                                        /* (the same face: from the cache) */
    finish();
}
void am_move(const struct uiw *w)
{
    if (!rad_view_can) return;
    if (building >= 0) { am_widget((struct uiw *)w, 0); return; }
    if (!face_ok || w->sig == 0) { am_widget((struct uiw *)w, 1); return; }
    geo(w);
    readouts(0);
    needles(0);
}
