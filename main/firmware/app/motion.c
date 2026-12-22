/* open705 product firmware - the MOTION / LEVEL screen (20261220): the radio's attitude from the accelerometer (IC753 KX123, the RT-core's
 * rtcore/accel.c). Layout ui/MOTION.LAY: a bubble level over an artificial horizon (level widget), pitch / roll in degrees, the X / Y / Z
 * bars in g (axes), the last 5 s of X / Y / Z (trace), STILL / MOVED / SHAKEN, keys BACK / ZERO / CLEAR / FREEZE (no MENU softkey: the physical MENU key).
 *
 * The accelerometer runs only while this screen is shown: entering sends MSG_ACCEL run, leaving (to any screen, the MENU too) stand-by.
 * The values are the RT-core's low-passed ones (~70 ms at 50 Hz), read every pass (api_accel_get, a copy); the screen is redrawn at most
 * 25 times a second and only where something changed. ZERO = the attitude now is level (the RT-core stores accelzero=x,y,z in the settings
 * store), CLEAR forgets it, FREEZE stops the trace (the level stays live).
 * Orientation (20261222v94, measured on the radio by the owner): the chip frame is mapped to the radio's - right = +X, up = -Y, front (towards the
 * operator) = -Z - in rtcore/accel.c; the values here are Right / Up / Front, roll = atan2(-right, up) (+ tilted right), pitch = atan2(front, up)
 * (+ the top tilted away), natural position (front panel vertical) = 0 / 0. ZERO is only the user's fine offset on top of that. */
#include "app.h"
#include "ui.h"

#define TR_MAX 128
static struct o705_accel M;
static int16_t tr[TR_MAX * 3];
static int tr_n;
static uint32_t seq_seen, t_mark;
int motion_frozen;
uint32_t motion_trace_n;                    /* (tests) the trace samples taken while live */
static int running;

static uint32_t h32(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static void cmd(int op) { struct o705_set_u8 v = { (uint8_t)op, { 0, 0, 0 } }; app_cmd(O705_MSG_ACCEL, &v, sizeof v, 0); }
static void refresh(void)
{
    api_accel_get(&M);
    if (!motion_frozen) { tr_n = api_accel_trace(tr, TR_MAX); motion_trace_n = api_accel_seq(); }
}
void motion_screen(int from, int to)
{
    if (to == SC_MOTION && !running) { running = 1; cmd(O705_ACC_OP_RUN); seq_seen = 0; }
    else if (from == SC_MOTION && to != SC_MOTION && running) { running = 0; cmd(O705_ACC_OP_STANDBY); }
}
void motion_poll(uint32_t t)
{
    uint32_t s;
    if (ui_cur != SC_MOTION) return;
    s = api_accel_seq();
    if (s != seq_seen && t - t_mark >= 40u) { seq_seen = s; t_mark = t; refresh(); rad_ui_mark(); }
    else if (t - t_mark >= 500u) { t_mark = t; refresh(); rad_ui_mark(); }       /* (the state while it starts / fails) */
}
int motion_action(int arg)
{
    switch (arg) {
    case 0: ui_go(ui_home); return 1;                               /* BACK: home (the screen is opened from the MENU) */
    case 1: cmd(O705_ACC_OP_ZERO); rad_say("level: this attitude is now zero"); break;
    case 2: cmd(O705_ACC_OP_CLEAR); rad_say("level: zero cleared"); break;
    case 3: motion_frozen = !motion_frozen; break;
    default: return 0;
    }
    rad_ui_mark();
    return 1;
}
static int sfix(char *o, int cap, int v, int dec)                   /* "+1.000" (dec 3, v in 1/1000) / "-0.5" (dec 1, v in 1/10) */
{
    int a = v < 0 ? -v : v, d = dec == 3 ? 1000 : 10;
    return dec == 3 ? snprintf_(o, cap, "%c%d.%03d", v < 0 ? '-' : '+', a / d, a % d) : snprintf_(o, cap, "%c%d.%d", v < 0 ? '-' : '+', a / d, a % d);
}
int motion_bind(int arg, char *o, int cap)
{
    char a[12], b[12], c[12];
    if (!running && ui_cur == SC_MOTION) refresh();
    switch (arg) {
    case 0:
        if (M.state == O705_ACC_RUNNING) snprintf_(o, cap, "50 Hz +-2 g%s", (M.flags & O705_ACC_F_ZERO) ? "  zero set" : "");   /* (the chip's data rate; the samples taken: console `accel`) */
        else snprintf_(o, cap, "%s", M.state == O705_ACC_STARTING ? "starting" : M.state == O705_ACC_FAILED ? "KX123 not answering" : "standby");
        return M.state == O705_ACC_FAILED;
    case 1: sfix(a, sizeof a, M.pitch_d10, 1); snprintf_(o, cap, "Pitch %s", a); return 0;
    case 2: sfix(a, sizeof a, M.roll_d10, 1); snprintf_(o, cap, "Roll %s", a); return 0;
    case 3:
        if (M.state != O705_ACC_RUNNING) { snprintf_(o, cap, "-"); return 0; }
        snprintf_(o, cap, "%s", (M.flags & O705_ACC_F_SHAKEN) ? "SHAKEN" : (M.flags & O705_ACC_F_MOVED) ? "MOVED" : "STILL");
        return (M.flags & (O705_ACC_F_SHAKEN | O705_ACC_F_MOVED)) != 0;
    case 4: snprintf_(o, cap, "tilt %d.%d deg  |g| %d.%03d g%s", M.tilt_d10 / 10, M.tilt_d10 % 10, M.g_mg / 1000, M.g_mg % 1000, (M.flags & O705_ACC_F_ZERO) ? "  (from zero)" : ""); return 0;
    case 5: snprintf_(o, cap, "R right U up F front (radio axes); ZERO = fine offset"); return 0;   /* 20261222v94: the mapping, measured on the radio (rtcore/accel.c) */
    case 6: snprintf_(o, cap, "%s", motion_frozen ? "LIVE" : "FREEZE"); return motion_frozen;
    case 7: sfix(a, sizeof a, M.x_mg, 3); sfix(b, sizeof b, M.y_mg, 3); sfix(c, sizeof c, M.z_mg, 3); snprintf_(o, cap, "Right %s Up %s Front %s g", a, b, c); return 0;
    }
    o[0] = 0; return 0;
}

/* ---- drawing helpers: fixed point, no float. sine table Q14 for 0..90 degrees in 1-degree steps */
static const int16_t sin_t[91] = {
    0, 286, 572, 857, 1143, 1428, 1713, 1997, 2280, 2563, 2845, 3126, 3406, 3686, 3964, 4240, 4516, 4790, 5063, 5334, 5604, 5872, 6138, 6402,
    6664, 6924, 7182, 7438, 7692, 7943, 8192, 8438, 8682, 8923, 9162, 9397, 9630, 9860, 10087, 10311, 10531, 10749, 10963, 11174, 11381,
    11585, 11786, 11982, 12176, 12365, 12551, 12733, 12911, 13085, 13255, 13421, 13583, 13741, 13894, 14044, 14189, 14330, 14466, 14598,
    14726, 14849, 14968, 15082, 15191, 15296, 15396, 15491, 15582, 15668, 15749, 15826, 15897, 15964, 16026, 16083, 16135, 16182, 16225,
    16262, 16294, 16322, 16344, 16362, 16374, 16382, 16384 };
int ui_sin14(int deg)                       /* sin(deg) x 16384, any integer degree (gnssview.c uses it too) */
{
    deg %= 360; if (deg < 0) deg += 360;
    if (deg <= 90) return sin_t[deg];
    if (deg <= 180) return sin_t[180 - deg];
    if (deg <= 270) return -sin_t[deg - 180];
    return -sin_t[360 - deg];
}
int ui_cos14(int deg) { return ui_sin14(deg + 90); }
static int isq(int v) { int r = 0, b = 1 << 28; if (v <= 0) return 0; while (b > v) b >>= 2; while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; } return r; }
/* a filled disc, centre and radius in 1/16 px, the edge blended (16 levels) */
void ui_disc(int cxq, int cyq, int rq, uint16_t c)
{
    int y0 = (cyq - rq) >> 4, y1 = (cyq + rq) >> 4;
    for (int y = y0; y <= y1; y++) {
        int dy = y * 16 + 8 - cyq, h2 = rq * rq - dy * dy, hw, xl, xr;
        if (h2 <= 0) continue;
        hw = isq(h2);                                               /* half width, 1/16 px */
        xl = cxq - hw; xr = cxq + hw;
        { int a = (xl >> 4) + 1, b = (xr >> 4) - 1; if (b >= a) gfx_rect(a, y, b - a + 1, 1, c); }
        aa_px(xl >> 4, y, c, 16 - (xl & 15)); aa_px(xr >> 4, y, c, xr & 15);
    }
}
/* a circle outline: anti-aliased chords, 12 .. 45 of them by the radius (a chord's sagitta stays under 0.4 px) */
void ui_ring(int cx, int cy, int r, uint16_t c)
{
    int px = cx * 16 + 8 + r * 16, py = cy * 16 + 8, st = r < 12 ? 30 : r < 30 ? 20 : r < 60 ? 12 : 8;
    for (int a = st; a <= 360; a += st) {
        int x = cx * 16 + 8 + (r * 16 * ui_cos14(a)) / 16384, y = cy * 16 + 8 - (r * 16 * ui_sin14(a)) / 16384;
        aa_line(px, py, x, y, c); px = x; py = y;
    }
}

/* the level: the horizon (sky over ground) inside a disc, rings at 2 / 5 / 10 deg, the bubble (pitch up = the bubble up, roll right = the
 * bubble right: it shows where the high side is), clamped to the outer ring */
#define LV_DEG10 150                        /* 15.0 deg at the outer ring */
static void draw_level(struct uiw *w)
{
    int cx = w->x + w->w / 2, cy = w->y + w->h / 2, R = (w->w < w->h ? w->w : w->h) / 2 - 4;
    int run = M.state == O705_ACC_RUNNING;
    uint16_t sky = aa_mix(ui_pal[K_CYAN], ui_pal[K_BG], 5), gnd = aa_mix(ui_pal[K_ACCENT], ui_pal[K_BG], 5), line = ui_pal[K_DIM];
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
    aa_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    ui_disc(cx * 16 + 8, cy * 16 + 8, R * 16, run ? sky : ui_pal[K_BARBG]);
    if (run) {                                                      /* the ground: below the horizon line (offset by pitch, tilted by roll) */
        int roll = M.roll_d10 / 10, off = -M.pitch_d10 * R / 900;  /* (90 deg pitch = R; nose up = the horizon down, as an attitude indicator) */
        int s = ui_sin14(roll), c = ui_cos14(roll);
        for (int y = cy - R + 1; y < cy + R; y++) {                /* ground where dy c - dx s + off 16384 > 0 (screen y grows downwards): one span a row */
            int dy = y - cy, hw = isq(R * R - dy * dy) - 1, k = dy * c + off * 16384, a = -hw, b = hw;
            if (s == 0) { if (k <= 0) continue; }
            else if (s > 0) { int bound = k >= 0 ? k / s : -((-k + s - 1) / s); if (bound - 1 < b) b = bound - 1; }   /* dx < k / s */
            else { int bound = k >= 0 ? -(k / -s) : (-k + (-s) - 1) / (-s); if (bound + 1 > a) a = bound + 1; }       /* dx > k / s */
            if (b >= a) gfx_rect(cx + a, y, b - a + 1, 1, gnd);
            if (!(y & 31)) m_radio_sample();                       /* (the RT-core samples its inputs and the accelerometer) */
        }
        {   /* the horizon line itself */
            int lx = (R * c) / 16384, ly = (R * s) / 16384, ox = -(off * s) / 16384, oy = -(off * c) / 16384;
            aa_line((cx + ox - lx) * 16 + 8, (cy + oy - ly) * 16 + 8, (cx + ox + lx) * 16 + 8, (cy + oy + ly) * 16 + 8, ui_pal[K_TEXT]);
        }
    }
    for (int k = 0; k < 3; k++) { static const int deg10[3] = { 20, 50, 100 }; ui_ring(cx, cy, deg10[k] * R / LV_DEG10, line); }
    m_radio_sample();
    ui_ring(cx, cy, R, ui_pal[K_LINE]);
    gfx_rect(cx - R, cy, 2 * R + 1, 1, aa_mix(line, ui_pal[K_BG], 8)); gfx_rect(cx, cy - R, 1, 2 * R + 1, aa_mix(line, ui_pal[K_BG], 8));
    if (run) {
        int bx = M.roll_d10 * R / LV_DEG10, by = -M.pitch_d10 * R / LV_DEG10, d2 = bx * bx + by * by, lim = R - 12;
        int lvl = M.pitch_d10 >= -5 && M.pitch_d10 <= 5 && M.roll_d10 >= -5 && M.roll_d10 <= 5;
        if (d2 > lim * lim) { int d = isq(d2); bx = bx * lim / d; by = by * lim / d; }
        ui_disc((cx + bx) * 16 + 8, (cy + by) * 16 + 8, 11 * 16, lvl ? ui_pal[K_ACCENT] : ui_pal[K_TEXT]);
        ui_disc((cx + bx) * 16 + 8 - 3 * 16, (cy + by) * 16 + 8 - 3 * 16, 3 * 16, aa_mix(ui_pal[K_BG], lvl ? ui_pal[K_ACCENT] : ui_pal[K_TEXT], 6));
        ui_ring(cx + bx, cy + by, 11, ui_pal[K_BG]);
    } else {
        uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
        { const char *t = M.state == O705_ACC_FAILED ? "no accelerometer" : "starting ..."; uf_text(F_SMALL, cx - uf_width(F_SMALL, t) / 2, cy + 4, ui_pal[K_DIM], UF_BLEND, t); }
        uf_clip(0, 0, LCD_W, LCD_H);
    }
    aa_clip(0, 0, LCD_W, LCD_H);
}
static uint16_t axis_col(int i) { return i == 0 ? ui_pal[K_ACCENT] : i == 1 ? ui_pal[K_CYAN] : ui_pal[K_TEXT]; }
/* X / Y / Z: a bar each from the centre (0 g) to the value, +-2 g full scale, ticks at +-1 g, the value on the right */
static void draw_axes(struct uiw *w)
{
    static const char *const nm[3] = { "R", "U", "F" };           /* 20261222v94: Right / Up / Front of the radio (not the chip's X / Y / Z) */
    int rh = w->h / 3, bx = w->x + 18, bw = w->w - 18 - 60, mid = bx + bw / 2;
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    for (int i = 0; i < 3; i++) {
        int y = w->y + i * rh, v = i == 0 ? M.x_mg : i == 1 ? M.y_mg : M.z_mg, px = v * (bw / 2) / 2000;
        char t[12];
        if (px > bw / 2) px = bw / 2;
        if (px < -bw / 2) px = -bw / 2;
        aa_rrect(bx, y + 4, bw, rh - 8, (rh - 8) / 2, ui_pal[K_BARBG], ui_pal[K_LINE], ui_pal[K_BG]);
        if (M.state == O705_ACC_RUNNING && px) gfx_rect(px > 0 ? mid : mid + px, y + 6, px > 0 ? px : -px, rh - 12, axis_col(i));
        gfx_rect(mid, y + 2, 1, rh - 4, ui_pal[K_DIM]);
        gfx_rect(mid - bw / 4, y + 4, 1, 3, ui_pal[K_DIM]); gfx_rect(mid + bw / 4, y + 4, 1, 3, ui_pal[K_DIM]);
        uf_text(F_LABEL, w->x + 2, y + rh / 2 + uf_cap(F_LABEL) / 2, axis_col(i), UF_BLEND, nm[i]);
        sfix(t, sizeof t, M.state == O705_ACC_RUNNING ? v : 0, 3);
        uf_text(F_SMALL, w->x + w->w - 4 - uf_width(F_SMALL, t), y + rh / 2 + uf_cap(F_SMALL) / 2, ui_pal[K_TEXT], UF_BLEND, t);
    }
    uf_clip(0, 0, LCD_W, LCD_H);
}
/* the last 5.1 s (128 samples at 25 Hz), -1.25 .. +1.25 g, newest on the right */
static void draw_trace(struct uiw *w)
{
    int x0 = w->x + 1, y0 = w->y + 1, iw = w->w - 2, ih = w->h - 2, mid = y0 + ih / 2;
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_SCOPE]);
    gfx_rect(w->x, w->y, w->w, 1, ui_pal[K_LINE]); gfx_rect(w->x, w->y + w->h - 1, w->w, 1, ui_pal[K_LINE]);
    gfx_rect(w->x, w->y, 1, w->h, ui_pal[K_LINE]); gfx_rect(w->x + w->w - 1, w->y, 1, w->h, ui_pal[K_LINE]);
    gfx_rect(x0, mid, iw, 1, ui_pal[K_LINE]);
    for (int k = -1; k <= 1; k += 2) gfx_rect(x0, mid - k * ih * 1000 / 2500, iw, 1, aa_mix(ui_pal[K_LINE], ui_pal[K_SCOPE], 8));
    aa_clip(x0, y0, x0 + iw, y0 + ih);
    for (int a = 0; a < 3 && tr_n > 1; a++) {
        int px = 0, py = 0;
        for (int k = 0; k < tr_n; k++) {
            int x = (x0 + iw - 1 - (tr_n - 1 - k) * iw / TR_MAX) * 16 + 8, v = tr[3 * k + a], y = (mid * 16 + 8) - v * ih * 16 / 2500;
            if (k) aa_line(px, py, x, y, axis_col(a));
            px = x; py = y;
        }
    }
    aa_clip(0, 0, LCD_W, LCD_H);
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    uf_text(F_SMALL, x0 + 3, y0 + ih - 3, ui_pal[K_DIM], UF_BLEND, motion_frozen ? "5 s, +-1 g lines   FROZEN" : "5 s, +-1 g lines");
    uf_clip(0, 0, LCD_W, LCD_H);
}
void motion_widget(struct uiw *w, int full)
{
    uint32_t h = h32(h32(h32(2166136261u, (uint32_t)rad_theme), M.state), (uint32_t)w->type);
    if (w->type == W_LEVEL) h = h32(h32(h, (uint32_t)(M.pitch_d10 * 4 / 10)), (uint32_t)(M.roll_d10 * 4 / 10));   /* (quarter degrees) */
    else if (w->type == W_AXES) h = h32(h32(h32(h, (uint32_t)M.x_mg), (uint32_t)M.y_mg), (uint32_t)M.z_mg);
    else { h = h32(h32(h, (uint32_t)tr_n), (uint32_t)motion_frozen); for (int k = 0; k < tr_n * 3; k += 7) h = h32(h, (uint32_t)tr[k]); if (tr_n) h = h32(h, (uint32_t)tr[tr_n * 3 - 1]); }
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    if (w->type == W_LEVEL) draw_level(w); else if (w->type == W_AXES) draw_axes(w); else draw_trace(w);
}
