/* open705 product firmware - the APRS screens (docs/APRS.md 4): APRS (ui/APRS.LAY: the station list / the messages, a station's details)
 * and MAP (ui/MAP.LAY: the offline map of app/map.c with my position and the stations heard). GPL-3.
 * Entry: MPAD key (APRS; held: MAP), MENU > APRS > APRS screen / Map, tap=screen:APRS / MAP in any layout.
 * MAP: MULTI turns and the - / + keys zoom (the pack's zoom range; 2..16 without a pack), a drag pans, the arrow keys pan by a third,
 * ME centres on my position, a tap on a marker = its details on the map (tap elsewhere: closed). Map data (C) OpenStreetMap
 * contributors (ODbL), shown on the map. */
#include "app.h"
#include "ui.h"
#include "aprs.h"
#include "map.h"

enum { V_LIST, V_MSGS };
static struct {
    int view, sel, page;                    /* APRS: list / messages; the station whose details are shown (-1 none); first row */
    int z; uint32_t cu, cv; uint8_t placed;  /* MAP: zoom, centre (Q32 Web Mercator) */
    int msel;                               /* MAP: the station picked on the map (-1) */
    uint8_t drag; int dx0, dy0, mx, my; uint32_t cu0, cv0, t_down; uint8_t moved;
    uint32_t drawn_seq;
} V = { V_LIST, -1, 0, 12, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
uint32_t aprsv_draws, aprsv_map_draws;      /* (tests) */
int aprsv_map_z(void) { return V.z; }
uint32_t aprsv_map_cu(void) { return V.cu; }
uint32_t aprsv_map_cv(void) { return V.cv; }
#define MAPW_X 0
#define MAPW_Y 0
static struct uiw *map_w, *list_w;          /* the map widget of the MAP screen, the list of APRS (their rectangles) */
extern int ui_last_touch[6];                /* input.c: the last touch-down (x, y, ...) */

static uint32_t h32(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static void age_text(uint32_t ms, char *o, int cap)
{
    uint32_t s = (ms_now() - ms) / 1000u;
    if (s < 60u) snprintf_(o, cap, "%us", s); else if (s < 3600u) snprintf_(o, cap, "%um", s / 60u); else snprintf_(o, cap, "%uh", s / 3600u);
}
static void dist_text(const struct aprs_station *s, char *o, int cap)
{
    if (s->dist_m == 0xFFFFFFFFu) snprintf_(o, cap, "   -");
    else if (s->dist_m < 10000u) snprintf_(o, cap, "%u.%ukm", s->dist_m / 1000u, s->dist_m / 100u % 10u);
    else snprintf_(o, cap, "%ukm", s->dist_m / 1000u);
}
static const char *src_tag(int s) { return s == SRC_DPRS ? "D-PRS" : s == SRC_DSTAR ? "D-STAR" : "APRS"; }
/* the stations newest first */
static int order(int *ix)
{
    int n = aprs_db.nst;
    for (int i = 0; i < n; i++) ix[i] = i;
    for (int i = 1; i < n; i++) { int t = ix[i], j = i; while (j > 0 && (int32_t)(aprs_db.st[ix[j - 1]].heard_ms - aprs_db.st[t].heard_ms) < 0) { ix[j] = ix[j - 1]; j--; } ix[j] = t; }
    return n;
}
static void pos_text(int32_t lat, int32_t lon, char *o, int cap)
{
    uint32_t a = (uint32_t)(lat < 0 ? -lat : lat), b = (uint32_t)(lon < 0 ? -lon : lon);
    snprintf_(o, cap, "%u.%05u%c %u.%05u%c", a / 1000000u, a % 1000000u / 10u, lat < 0 ? 'S' : 'N', b / 1000000u, b % 1000000u / 10u, lon < 0 ? 'W' : 'E');
}
static int details(const struct aprs_station *s, char lines[][80], int max)
{
    int n = 0; char t[40], d[16];
    snprintf_(lines[n++], 80, "%s  (%s%s%s)  heard %u x, last ", s->call, src_tag(s->src), s->via[0] ? " via " : "", s->via, (unsigned)s->count);
    age_text(s->heard_ms, t, sizeof t); snprintf_(lines[0] + ustrlen(lines[0]), 80 - ustrlen(lines[0]), "%s ago", t);
    if (s->has_pos && n < max) {
        pos_text(s->lat, s->lon, t, sizeof t); dist_text(s, d, sizeof d);
        snprintf_(lines[n++], 80, "%s  %s %s%u deg  sym %c%c", t, d, s->brg_deg == 0xFFFFu ? "" : "brg ", s->brg_deg == 0xFFFFu ? 0u : s->brg_deg, s->sym_tab ? s->sym_tab : ' ', s->sym ? s->sym : ' ');
    }
    if ((s->speed_kmh >= 0 || s->alt_m) && n < max) snprintf_(lines[n++], 80, "speed %d km/h  course %d  alt %d m", s->speed_kmh < 0 ? 0 : s->speed_kmh, s->course < 0 ? 0 : s->course, (int)s->alt_m);
    if (s->path[0] && n < max) snprintf_(lines[n++], 80, "path %s", s->path);
    if (s->comment[0] && n < max) snprintf_(lines[n++], 80, "%s", s->comment);
    if (s->status[0] && n < max) snprintf_(lines[n++], 80, "status: %s", s->status);
    if (s->wx[0] && n < max) snprintf_(lines[n++], 80, "WX %s", s->wx);
    return n;
}
static void text_rows(struct uiw *w, char lines[][80], int n, int first_accent)
{
    int rows = w->rows > 0 ? w->rows : 8, rh = w->h / rows;
    for (int k = 0; k < n && k < rows; k++)
        uf_text(F_SMALL, w->x + 4, w->y + k * rh + (rh - uf_cap(F_SMALL)) / 2 + uf_cap(F_SMALL), k == 0 && first_accent ? ui_pal[K_ACCENT] : ui_pal[K_TEXT], UF_BLEND, lines[k]);
}
static void list_widget(struct uiw *w, int full)
{
    int rows = w->rows > 0 ? w->rows : 8, rh = w->h / rows, ix[APRS_NST], n = order(ix);
    list_w = w;
    uint32_t h = h32(h32(h32(h32(2166136261u, aprs_db.seq), (uint32_t)V.view), (uint32_t)(V.sel + 2 + V.page * 64)), (uint32_t)rad_theme);
    char t[96], a[12], d[16];
    h = h32(h, ms_now() / 10000u);                                  /* (the ages move) */
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    aprsv_draws++;
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    if (V.view == V_LIST && V.sel >= 0 && V.sel < aprs_db.nst) {
        char L[10][80]; int k = details(&aprs_db.st[V.sel], L, 10);
        text_rows(w, L, k, 1);
    } else if (V.view == V_LIST) {
        if (!n) uf_text(F_SMALL, w->x + 6, w->y + rh / 2 + uf_cap(F_SMALL) / 2, ui_pal[K_DIM], UF_BLEND, "no stations heard yet (call  km  brg  age  comment)");
        for (int k = 0; k < rows && V.page + k < n; k++) {
            const struct aprs_station *s = &aprs_db.st[ix[V.page + k]];
            int y = w->y + k * rh;
            dist_text(s, d, sizeof d); age_text(s->heard_ms, a, sizeof a);
            snprintf_(t, sizeof t, "%-9s %c %7s %3s %4s  %s", s->call, s->src == SRC_APRS ? ' ' : 'D', d, s->brg_deg == 0xFFFFu ? "" : "", a, s->wx[0] ? s->wx : s->comment[0] ? s->comment : s->status);
            if (s->brg_deg != 0xFFFFu) { char b[6]; snprintf_(b, sizeof b, "%3u", s->brg_deg); memcpy(t + 20, b, 3); }
            if (k & 1) gfx_rect(w->x, y, w->w, rh - 1, ui_pal[K_SHADE]);
            uf_text(F_SMALL, w->x + 4, y + (rh - uf_cap(F_SMALL)) / 2 + uf_cap(F_SMALL), s->src == SRC_APRS ? ui_pal[K_TEXT] : ui_pal[K_CYAN], UF_BLEND, t);
            m_radio_sample();
        }
    } else {
        int m = aprs_db.nmsg;
        if (!m) uf_text(F_SMALL, w->x + 6, w->y + rh / 2 + uf_cap(F_SMALL) / 2, ui_pal[K_DIM], UF_BLEND, "no messages (MENU > APRS > Message to / text / Send)");
        for (int k = 0; k < rows && k < m; k++) {
            const struct aprs_msg *g = &aprs_db.msg[m - 1 - k];
            age_text(g->t_ms, a, sizeof a);
            snprintf_(t, sizeof t, "%4s %s %-9s %s%s", a, g->out ? "to  " : "from", g->out ? g->to : g->from, g->text, g->out ? (g->acked ? (g->rej ? "  [rej]" : "  [ack]") : g->tries >= 3 ? "  [no ack]" : "  [...]") : "");
            uf_text(F_SMALL, w->x + 4, w->y + k * rh + (rh - uf_cap(F_SMALL)) / 2 + uf_cap(F_SMALL), g->out ? ui_pal[K_DIM] : ui_pal[K_ACCENT], UF_BLEND, t);
        }
    }
    uf_clip(0, 0, LCD_W, LCD_H);
}

/* ---------------------------------------------------------------- the map */
static int zmin(void) { return map_pk.ok ? map_pk.zmin : 2; }
static int zmax(void) { return map_pk.ok ? map_pk.zmax : 16; }
static void centre_me(void)
{
    int32_t la, lo;
    if (aprs_my_pos(&la, &lo)) { map_project(la, lo, &V.cu, &V.cv); V.placed = 1; return; }
    for (int i = 0; i < aprs_db.nst; i++) if (aprs_db.st[i].has_pos) { map_project(aprs_db.st[i].lat, aprs_db.st[i].lon, &V.cu, &V.cv); V.placed = 1; return; }
}
static void marker(int x, int y, uint16_t c, int big)
{
    int r = big ? 5 : 3;
    for (int dy = -r; dy <= r; dy++) for (int dx = -r; dx <= r; dx++) {
        int d2 = dx * dx + dy * dy, px = x + dx, py = y + dy;
        if (d2 > r * r + r || px < 0 || py < 0 || px >= LCD_W || py >= LCD_H) continue;
        gfx_fb[py * LCD_W + px] = d2 >= (r - 1) * (r - 1) + 1 ? RGB565(0, 0, 0) : c;
    }
}
static void map_widget(struct uiw *w, int full)
{
    uint32_t h;
    int32_t la, lo; int sx, sy;
    char t[80];
    map_w = w;
    if (!map_pk.tried) map_open();
    if (!V.placed) centre_me();
    if (!V.placed) { map_project(51107000, 17038000, &V.cu, &V.cv); }    /* (nothing known: a default centre) */
    if (V.z < zmin()) V.z = zmin();
    if (V.z > zmax()) V.z = zmax();
    h = h32(h32(h32(h32(h32(2166136261u, aprs_db.seq), (uint32_t)V.z), V.cu), V.cv), (uint32_t)(V.msel + 2));
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    aprsv_map_draws++;
    map_draw(w->x, w->y, w->w, w->h, V.z, V.cu, V.cv);
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    for (int i = 0; i < aprs_db.nst; i++) {
        const struct aprs_station *s = &aprs_db.st[i];
        if (!s->has_pos || !map_screen_xy(w->x, w->y, w->w, w->h, V.z, V.cu, V.cv, s->lat, s->lon, &sx, &sy)) continue;
        marker(sx, sy, s->src == SRC_APRS ? RGB565(220, 40, 40) : RGB565(40, 90, 230), i == V.msel);
        uf_text(F_SMALL, sx + 7, sy + 4, RGB565(20, 20, 20), UF_BLEND, s->call);
    }
    if (aprs_my_pos(&la, &lo) && map_screen_xy(w->x, w->y, w->w, w->h, V.z, V.cu, V.cv, la, lo, &sx, &sy)) {
        for (int k = -8; k <= 8; k++) { if (sx + k >= 0 && sx + k < LCD_W) gfx_fb[sy * LCD_W + sx + k] = RGB565(0, 140, 0); if (sy + k >= 0 && sy + k < LCD_H) gfx_fb[(sy + k) * LCD_W + sx] = RGB565(0, 140, 0); }
        marker(sx, sy, RGB565(0, 200, 0), 0);
    }
    if (V.msel >= 0 && V.msel < aprs_db.nst) {
        char L[6][80]; int k = details(&aprs_db.st[V.msel], L, 4), bh = 14 * k + 6;
        gfx_rect(w->x + 4, w->y + 4, w->w - 8, bh, ui_pal[K_BG]);
        for (int i = 0; i < k; i++) uf_text(F_SMALL, w->x + 8, w->y + 16 + 14 * i, i ? ui_pal[K_TEXT] : ui_pal[K_ACCENT], UF_BLEND, L[i]);
    }
    snprintf_(t, sizeof t, "(C) OpenStreetMap contributors%s", map_pk.ok ? "" : "  -  no map pack (\\OPEN705\\MAPS\\MAP.PAK)");
    gfx_rect(w->x + w->w - uf_width(F_SMALL, t) - 8, w->y + w->h - 15, uf_width(F_SMALL, t) + 8, 15, RGB565(255, 255, 255));
    uf_text(F_SMALL, w->x + w->w - uf_width(F_SMALL, t) - 4, w->y + w->h - 3, RGB565(60, 60, 60), UF_BLEND, t);
    uf_clip(0, 0, LCD_W, LCD_H);
}
void aprsv_widget(struct uiw *w, int full) { if (w->type == W_MAP) map_widget(w, full); else list_widget(w, full); }

static void pan(int dx, int dy) { int sh = 24 - V.z; V.cu += (uint32_t)(dx * (1 << sh)); V.cv += (uint32_t)(dy * (1 << sh)); rad_ui_mark(); }
static void zoom(int d) { int z = V.z + d; if (z < zmin()) z = zmin(); if (z > zmax()) z = zmax(); if (z != V.z) { V.z = z; rad_ui_mark(); } }
int aprsv_knob(int delta) { if (ui_cur != SC_MAP) return 0; zoom(delta > 0 ? 1 : -1); return 1; }
int aprsv_touch(const struct o705_touch *e)
{
    struct uiw *w = map_w;
    if (ui_cur != SC_MAP || !w) return 0;
    if (e->down && !V.drag) {
        if (e->x < w->x || e->x >= w->x + w->w || e->y < w->y || e->y >= w->y + w->h) return 0;
        V.drag = 1; V.dx0 = e->x; V.dy0 = e->y; V.cu0 = V.cu; V.cv0 = V.cv; V.moved = 0; V.t_down = ms_now();
        return 1;
    }
    if (!V.drag) return 0;
    if (e->down) {
        int dx = (int)e->x - V.dx0, dy = (int)e->y - V.dy0, sh = 24 - V.z;
        if (dx * dx + dy * dy > 64) V.moved = 1;
        if (V.moved) { V.cu = V.cu0 - (uint32_t)(dx * (1 << sh)); V.cv = V.cv0 - (uint32_t)(dy * (1 << sh)); rad_ui_mark(); }
        return 1;
    }
    V.drag = 0;
    if (!V.moved) {                                                 /* a tap: the nearest marker within 20 px, else none */
        int best = -1, bd = 400, sx, sy;
        for (int i = 0; i < aprs_db.nst; i++) {
            const struct aprs_station *s = &aprs_db.st[i]; int d;
            if (!s->has_pos || !map_screen_xy(w->x, w->y, w->w, w->h, V.z, V.cu, V.cv, s->lat, s->lon, &sx, &sy)) continue;
            d = (sx - V.dx0) * (sx - V.dx0) + (sy - V.dy0) * (sy - V.dy0);
            if (d < bd) { bd = d; best = i; }
        }
        V.msel = best; rad_ui_mark();
    }
    return 1;
}

/* actions (aprs:<n>) and binds (aprs.<n>) of ui/APRS.LAY and ui/MAP.LAY */
int aprsv_action(int a, int arg)
{
    (void)a;
    switch (arg) {
    case 0: aprs_beacon_now(); break;
    case 1: aprs_qsy(); break;
    case 2: V.view = V.view == V_LIST ? V_MSGS : V_LIST; V.sel = -1; break;
    case 3: aprs_db_clear(); V.sel = -1; V.msel = -1; rad_say("APRS: list cleared"); break;
    case 4: ui_go(SC_MAP); break;
    case 5: ui_go(SC_APRS); break;
    case 6: zoom(1); break;
    case 7: zoom(-1); break;
    case 8: V.placed = 0; centre_me(); if (!V.placed) rad_say("MAP: no position of mine (GPS or MENU > APRS > Position)"); rad_ui_mark(); break;
    case 9: pan(-160, 0); break;
    case 10: pan(160, 0); break;
    case 11: pan(0, -80); break;
    case 12: pan(0, 80); break;
    case 13: aprs_dprs_now(); break;
    case 14: V.page = V.page + 8 < aprs_db.nst ? V.page + 8 : V.page; break;
    case 15: V.page = V.page >= 8 ? V.page - 8 : 0; break;
    default: if (arg == 100 && list_w) {                             /* a list row tapped: its details / back */
                 int ix[APRS_NST], n = order(ix), rows = list_w->rows > 0 ? list_w->rows : 8, r = V.page + (ui_last_touch[1] - list_w->y) / (list_w->h / rows);
                 V.sel = V.sel >= 0 ? -1 : r < n ? ix[r] : -1;
             }
             break;
    }
    rad_ui_mark();
    return 1;
}
int aprsv_bind(int b, int arg, char *o, int cap)
{
    struct aprs_rx_status s; char f[24]; int32_t la, lo;
    (void)b;
    aprs_rx_status(&s);
    switch (arg) {
    case 0:                                                         /* the APRS header */
        rad_freq_text(rad_hz, f, sizeof f);
        snprintf_(o, cap, "APRS %s %s  %s  %u st  %u pk%s", f, rad_mname[rad_mode % MIF_NMODES], s.on ? (s.dcd ? "RX DCD" : "RX") : "RX off", (unsigned)aprs_db.nst, s.frames,
                  aprs_on_freq() ? "" : "  (QSY)");
        return s.on;
    case 1:                                                         /* the map header */
        map_unproject(V.cu, V.cv, &la, &lo); pos_text(la, lo, f, sizeof f);
        snprintf_(o, cap, "MAP z%d  %s  %u st", V.z, f, (unsigned)aprs_db.nst);
        return 0;
    case 2: snprintf_(o, cap, "%s", V.view == V_LIST ? "MSGS" : "LIST"); return V.view == V_MSGS;
    default: o[0] = 0; return 0;
    }
}
