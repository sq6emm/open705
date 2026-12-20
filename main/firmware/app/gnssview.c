/* open705 product firmware - the GPS screen (20261220): the sky plot, the SNR bars and the fix of the radio's GPS receiver (IC181 GSU-141A,
 * service manual p.78; the RT-core's rtcore/gps_inc.c with the NMEA parser main/diag/m_gps_nmea.c). Layout ui/GPS.LAY.
 *
 * Sky plot (sky widget): elevation rings 0 / 30 / 60 deg, north up, east right; a satellite at r = R (90 - el) / 90; coloured by its system
 * (GPS, SBAS, GLONASS, Galileo, BeiDou, QZSS - whatever the receiver's GSV sentences list), filled when used in the fix (GSA), a ring when
 * only in view; a tap selects the nearest one (its line: "G18 el 73 az 71 SNR 47 used"). SNR bars (snr widget): one bar per satellite,
 * grouped by system, the legend with the counts above. The text rows: fix type and used / in view, HDOP / PDOP / VDOP, latitude /
 * longitude, Maidenhead locator (6) + altitude, speed / course, the receiver's UTC date and time, time to first fix.
 * Keys: BACK, SYS (all -> one system -> ...), USED (used satellites only), GNSS (the receiver's systems: gpssys = GPS + QZSS -> + GLONASS
 * -> + GLONASS + SBAS, the stock @GNS values; stored by the RT-core), MENU.
 * The receiver: the screen holds it on (MSG_GNSS hold) while it is shown and while the MENU is open over it, so a receiver switched off in
 * MENU > Time works here too (then it is NOT a time source); leaving to any other screen releases it. */
#include "app.h"
#include "ui.h"

int ui_sin14(int deg), ui_cos14(int deg);   /* motion.c */
void ui_disc(int cxq, int cyq, int rq, uint16_t c), ui_ring(int cx, int cy, int r, uint16_t c);

#define NS 64
static struct o705_gnss G;
static struct o705_gnss_sat S[NS];
static int ns, held, sys_f = -1, sel_prn = -1, sel_sys = -1;
int gnssv_used_only;
static uint32_t seq_seen, t_get, t_mark;
static const char *const sys_nm[7] = { "GPS", "SBS", "GLO", "GAL", "BDS", "QZS", "NAV" };
static const char sys_ch[8] = "GSRECJI";
static const uint8_t sys_order[6] = { O705_GSYS_GPS, O705_GSYS_GLO, O705_GSYS_GAL, O705_GSYS_BDS, O705_GSYS_QZS, O705_GSYS_SBAS };   /* SYS key, legend, bars */

static uint32_t h32(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static void cmd(int op) { struct o705_set_u8 v = { (uint8_t)op, { 0, 0, 0 } }; app_cmd(O705_MSG_GNSS, &v, sizeof v, 0); }
static void refresh(void)                   /* the state + the satellites sorted by system and number (the receiver's GSV order changes every
                                             * second as each talker's cycle replaces its group: sorted, the plot is redrawn only when it changes) */
{
    api_gnss_get(&G); ns = api_gnss_sats(S, NS); t_get = api_time_ms();
    for (int i = 1; i < ns; i++) {
        struct o705_gnss_sat t = S[i]; int j = i;
        while (j > 0 && (S[j - 1].sys > t.sys || (S[j - 1].sys == t.sys && S[j - 1].prn > t.prn))) { S[j] = S[j - 1]; j--; }
        S[j] = t;
    }
}
static int menu_scr(int s) { return s == SC_MENU || s == SC_GROUP || s == SC_EDIT || s == SC_CHOICE || s == SC_KBD; }
void gnssv_screen(int from, int to)
{
    (void)from;
    if (to == SC_GPS && !held) { held = 1; cmd(O705_GNSS_OP_HOLD); seq_seen = 0; refresh(); }
    else if (held && to != SC_GPS && !menu_scr(to)) { held = 0; cmd(O705_GNSS_OP_RELEASE); }
}
void gnssv_poll(uint32_t t)
{
    uint32_t s;
    if (ui_cur != SC_GPS) return;
    s = api_gnss_seq();
    if ((s != seq_seen && t - t_mark >= 200u) || t - t_mark >= 1000u) { seq_seen = s; t_mark = t; refresh(); rad_ui_mark(); }
}
static uint16_t sys_col(int sys)
{
    static const uint32_t day[7] = { 0x4CD964, 0xA0A8B0, 0xFF5A5A, 0x5C8CFF, 0xFFB224, 0xE070FF, 0x40E0D0 };
    static const uint8_t pal[7] = { K_TEXT, K_DIM, K_ACCENT, K_CYAN, K_HZ, K_WFHI, K_DIM };
    if (sys < 0 || sys > 6) sys = 6;
    if (rad_theme == 0) return RGB((day[sys] >> 16) & 0xFF, (day[sys] >> 8) & 0xFF, day[sys] & 0xFF);
    return ui_pal[pal[sys]];
}
static int shown(const struct o705_gnss_sat *s) { return (sys_f < 0 || s->sys == sys_f) && (!gnssv_used_only || s->used); }
static int sky_xy(const struct uiw *w, const struct o705_gnss_sat *s, int *x, int *y)   /* 1 = on the plot */
{
    int R = w->w / 2 - 10, r;
    if (s->el < 0 || s->el > 90 || s->az > 359) return 0;
    r = R * (90 - s->el) / 90;
    *x = w->x + w->w / 2 + (r * ui_sin14(s->az) + (r >= 0 ? 8192 : -8192)) / 16384;
    *y = w->y + w->h / 2 - (r * ui_cos14(s->az) + 8192) / 16384;
    return 1;
}
static struct uiw *sky_w(void)
{
    for (int i = 0; i < ui_scr[SC_GPS].n; i++) if (ui_scr[SC_GPS].w[i].type == W_SKY) return &ui_scr[SC_GPS].w[i];
    return 0;
}
int gnssv_action(int arg)
{
    extern int ui_last_touch[6];
    switch (arg) {
    case 0: ui_go(ui_home); return 1;                               /* BACK: home */
    case 1: {                                                       /* SYS: all -> GPS -> GLO -> GAL -> BDS -> QZS -> SBS -> all */
        int k = -1;
        for (int i = 0; i < 6; i++) if (sys_order[i] == sys_f) k = i;
        sys_f = k + 1 < 6 ? sys_order[k + 1] : -1;
        break; }
    case 2: gnssv_used_only = !gnssv_used_only; break;
    case 3: {                                                       /* GNSS: the receiver's systems (rtcore stores gpssys) */
        char kv[O705_SETTING_MAX];
        const char *nx = G.gns == 0x09 ? "gps+glo" : G.gns == 0x0B ? "gps+glo+sbas" : "gps";
        memset(kv, 0, sizeof kv); snprintf_(kv, (int)sizeof kv, "gpssys=%s", nx);
        app_cmd(O705_MSG_SETTINGS_PUT, kv, sizeof kv, 0);
        rad_say("GNSS: %s", G.gns == 0x09 ? "GPS + QZSS + GLONASS" : G.gns == 0x0B ? "GPS + QZSS + GLONASS + SBAS" : "GPS + QZSS");
        G.gns = (uint8_t)(G.gns == 0x09 ? 0x0B : G.gns == 0x0B ? 0x0F : 0x09);
        break; }
    case 9: {                                                       /* a tap on the sky plot: the nearest shown satellite within 14 px */
        struct uiw *w = sky_w(); int best = 14 * 14 + 1, bi = -1;
        if (!w) return 0;
        for (int i = 0; i < ns; i++) {
            int x, y, d;
            if (!shown(&S[i]) || !sky_xy(w, &S[i], &x, &y)) continue;
            d = (x - ui_last_touch[0]) * (x - ui_last_touch[0]) + (y - ui_last_touch[1]) * (y - ui_last_touch[1]);
            if (d < best) { best = d; bi = i; }
        }
        sel_prn = bi >= 0 ? S[bi].prn : -1; sel_sys = bi >= 0 ? S[bi].sys : -1;
        break; }
    default: return 0;
    }
    rad_ui_mark();
    return 1;
}
static int dop(char *o, int cap, const char *n, uint16_t v) { return v == 0xFFFFu ? snprintf_(o, cap, "%s -", n) : snprintf_(o, cap, "%s %u.%02u", n, v / 100u, v % 100u); }
static const struct o705_gnss_sat *selected(void)
{
    for (int i = 0; i < ns; i++) if (S[i].prn == sel_prn && S[i].sys == sel_sys && shown(&S[i])) return &S[i];
    return 0;
}
int gnssv_bind(int arg, char *o, int cap)
{
    int n;
    if (ui_cur == SC_GPS && api_time_ms() - t_get > 1000u) refresh();
    switch (arg) {
    case 0:
        switch (G.state) {
        case O705_GNSS_OFF: n = snprintf_(o, cap, "receiver off"); break;
        case O705_GNSS_STARTING: n = snprintf_(o, cap, "starting"); break;
        case O705_GNSS_NODATA: n = snprintf_(o, cap, "no data"); break;
        case O705_GNSS_SEARCHING: n = snprintf_(o, cap, "searching, %u in view", G.in_view); break;
        default: n = snprintf_(o, cap, "%uD fix %u/%u", G.fix, G.used, G.in_view); break;
        }
        if (sys_f >= 0) n += snprintf_(o + n, cap - n, " [%s]", sys_nm[sys_f]);
        if (gnssv_used_only) snprintf_(o + n, cap - n, " [USED]");
        return G.state == O705_GNSS_FIX;
    case 1: snprintf_(o, cap, "%s  used %u / %u in view", G.fix == 3 ? "3D fix" : G.fix == 2 ? "2D fix" : "no fix", G.used, G.in_view); return 0;
    case 2: n = dop(o, cap, "HDOP", G.hdop); n += dop(o + n, cap - n, " PDOP", G.pdop); dop(o + n, cap - n, " VDOP", G.vdop); return 0;
    case 3: {
        uint32_t la, lo;
        if (!(G.flags & O705_GNSS_F_POS)) { snprintf_(o, cap, "no position"); return 0; }
        la = (uint32_t)(G.lat_e7 < 0 ? -G.lat_e7 : G.lat_e7) / 100u; lo = (uint32_t)(G.lon_e7 < 0 ? -G.lon_e7 : G.lon_e7) / 100u;
        snprintf_(o, cap, "%u.%05u %c  %u.%05u %c", la / 100000u, la % 100000u, G.lat_e7 < 0 ? 'S' : 'N', lo / 100000u, lo % 100000u, G.lon_e7 < 0 ? 'W' : 'E');
        return 0; }
    case 4:
        if (!(G.flags & O705_GNSS_F_POS)) { snprintf_(o, cap, "locator -"); return 0; }
        n = snprintf_(o, cap, "%s", G.locator);
        if (G.flags & O705_GNSS_F_ALT) { int a = G.alt_dm < 0 ? -G.alt_dm : G.alt_dm; snprintf_(o + n, cap - n, "  alt %s%d.%d m", G.alt_dm < 0 ? "-" : "", a / 10, a % 10); }
        return 1;
    case 5:
        if (!(G.flags & O705_GNSS_F_SOG)) { snprintf_(o, cap, "speed -"); return 0; }
        snprintf_(o, cap, "%u.%u km/h  course %u.%u", G.speed_kmh10 / 10u, G.speed_kmh10 % 10u, G.course_d10 / 10u, G.course_d10 % 10u); return 0;
    case 6:
        if (!(G.flags & O705_GNSS_F_TIME)) { snprintf_(o, cap, "no time"); return 0; }
        if (G.flags & O705_GNSS_F_DATE) snprintf_(o, cap, "%04u-%02u-%02u %02u:%02u:%02u UTC", G.year, G.mon, G.day, G.hh, G.mm, G.ss);
        else snprintf_(o, cap, "%02u:%02u:%02u UTC", G.hh, G.mm, G.ss);
        return 0;
    case 7:
        if (!G.ttff_ms) snprintf_(o, cap, "TTFF -%s", G.state >= O705_GNSS_NODATA ? " (searching)" : "");
        else snprintf_(o, cap, "TTFF %u.%u s", G.ttff_ms / 1000u, G.ttff_ms / 100u % 10u);
        return 0;
    case 8: snprintf_(o, cap, "%s", sys_f < 0 ? "SYS" : sys_nm[sys_f]); return sys_f >= 0;
    case 10: snprintf_(o, cap, "USED"); return gnssv_used_only;
    case 11: snprintf_(o, cap, "%s", G.gns == 0x0B ? "+GLO" : G.gns == 0x0F ? "+GLO+SB" : "GPS+QZ"); return 0;
    case 12: {
        const struct o705_gnss_sat *s = selected();
        char az[8], sn[8];
        if (!s) { snprintf_(o, cap, "tap a satellite"); return 0; }
        if (s->az == 0xFFFFu) snprintf_(az, sizeof az, "-"); else snprintf_(az, sizeof az, "%u", s->az);
        if (s->snr == 255) snprintf_(sn, sizeof sn, "-"); else snprintf_(sn, sizeof sn, "%u", s->snr);
        snprintf_(o, cap, "%c%02u el %d az %s SNR %s%s", sys_ch[s->sys < 7 ? s->sys : 6], s->prn, s->el, az, sn, s->used ? " used" : "");
        return 1; }
    }
    o[0] = 0; return 0;
}
#define BG_MAX 200
static uint16_t bg[BG_MAX * BG_MAX];        /* the sky plot's background (78 KiB), drawn once per theme */
static uint32_t bg_sig;
static uint32_t sats_hash(uint32_t h)
{
    h = h32(h32(h32(h32(h, (uint32_t)ns), (uint32_t)sys_f), (uint32_t)gnssv_used_only), (uint32_t)(sel_prn * 16 + sel_sys));
    for (int i = 0; i < ns; i++) h = h32(h32(h32(h, S[i].prn | (uint32_t)S[i].sys << 16 | (uint32_t)S[i].used << 24), S[i].az | (uint32_t)(uint8_t)S[i].el << 16), S[i].snr);
    return h;
}
static void draw_sky(struct uiw *w)
{
    int cx = w->x + w->w / 2, cy = w->y + w->h / 2, R = w->w / 2 - 10;
    const struct o705_gnss_sat *sel = selected();
    uint32_t bs = h32(h32(h32(h32(2166136261u, (uint32_t)rad_theme), (uint32_t)w->x), (uint32_t)w->y), (uint32_t)(w->w << 16 | w->h)) | 1u;
    aa_clip(w->x, w->y, w->x + w->w, w->y + w->h); uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    if (bs != bg_sig || w->w > BG_MAX || w->h > BG_MAX) {        /* the plot's background (disc, rings, cross, labels): drawn once per theme, then copied */
        gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
        ui_disc(cx * 16 + 8, cy * 16 + 8, R * 16, ui_pal[K_SCOPE]);
        ui_ring(cx, cy, R, ui_pal[K_DIM]); ui_ring(cx, cy, R * 2 / 3, ui_pal[K_LINE]); ui_ring(cx, cy, R / 3, ui_pal[K_LINE]);
        gfx_rect(cx - R, cy, 2 * R + 1, 1, ui_pal[K_LINE]); gfx_rect(cx, cy - R, 1, 2 * R + 1, ui_pal[K_LINE]);
        uf_text(F_SMALL, cx - uf_width(F_SMALL, "N") / 2, w->y + 9, ui_pal[K_DIM], UF_BLEND, "N");
        uf_text(F_SMALL, cx - uf_width(F_SMALL, "S") / 2, w->y + w->h, ui_pal[K_DIM], UF_BLEND, "S");
        uf_text(F_SMALL, w->x + 1, cy + 4, ui_pal[K_DIM], UF_BLEND, "W");
        uf_text(F_SMALL, w->x + w->w - uf_width(F_SMALL, "E") - 1, cy + 4, ui_pal[K_DIM], UF_BLEND, "E");
        uf_text(F_SMALL, cx + 2, cy - R * 2 / 3 + 10, ui_pal[K_LINE], UF_BLEND, "30");
        uf_text(F_SMALL, cx + 2, cy - R / 3 + 10, ui_pal[K_LINE], UF_BLEND, "60");
        if (w->w <= BG_MAX && w->h <= BG_MAX) { for (int y = 0; y < w->h; y++) memcpy(bg + y * w->w, gfx_fb + (w->y + y) * LCD_W + w->x, (unsigned)w->w * 2u); bg_sig = bs; }
    } else for (int y = 0; y < w->h; y++) memcpy(gfx_fb + (w->y + y) * LCD_W + w->x, bg + y * w->w, (unsigned)w->w * 2u);
    for (int pass = 0; pass < 2; pass++)                            /* (the ones in view first, the used ones over them) */
        for (int i = 0; i < ns; i++) {
            int x, y; char t[6]; uint16_t c = sys_col(S[i].sys);
            if (S[i].used != pass || !shown(&S[i]) || !sky_xy(w, &S[i], &x, &y)) continue;
            if (S[i].used) ui_disc(x * 16 + 8, y * 16 + 8, 6 * 16, c);
            else { ui_disc(x * 16 + 8, y * 16 + 8, 6 * 16, c); ui_disc(x * 16 + 8, y * 16 + 8, 4 * 16, ui_pal[K_SCOPE]); }
            snprintf_(t, sizeof t, "%u", S[i].prn);
            uf_text(F_SMALL, x + 8, y + 4, S[i].used ? ui_pal[K_TEXT] : ui_pal[K_DIM], UF_BLEND, t);
        }
    if (sel) { int x, y; if (sky_xy(w, sel, &x, &y)) { ui_ring(x, y, 9, ui_pal[K_TEXT]); ui_ring(x, y, 10, ui_pal[K_TEXT]); } }
    if (G.state != O705_GNSS_FIX && G.state != O705_GNSS_SEARCHING) {
        const char *t = G.state == O705_GNSS_OFF ? "receiver off" : G.state == O705_GNSS_STARTING ? "starting ..." : "no data";
        uf_text(F_SMALL, cx - uf_width(F_SMALL, t) / 2, cy + 20, ui_pal[K_DIM], UF_BLEND, t);
    }
    aa_clip(0, 0, LCD_W, LCD_H); uf_clip(0, 0, LCD_W, LCD_H);
}
/* the legend ("G 9  R 7 ..." in the systems' colours, counts in view) and one bar per shown satellite, grouped by system: 0 .. 50 dB-Hz,
 * used = filled, in view only = an outline, no SNR = a dot on the base line */
static void draw_snr(struct uiw *w)
{
    int lx = w->x + 2, top = w->y + 16, base = w->y + w->h - 2, hmax = base - top, k = 0, n = 0, bw;
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    for (int j = 0; j < 6; j++) {
        int sys = sys_order[j], c = G.view_sys[sys]; char t[8];
        if (!c) continue;
        snprintf_(t, sizeof t, "%c%u", sys_ch[sys], c);
        lx = uf_text(F_SMALL, lx, w->y + 11, sys_col(sys), UF_BLEND, t) + 8;
    }
    if (!ns) uf_text(F_SMALL, w->x + 2, w->y + 11, ui_pal[K_DIM], UF_BLEND, "no satellites");
    uf_clip(0, 0, LCD_W, LCD_H);
    for (int i = 0; i < ns; i++) if (shown(&S[i])) n++;
    if (!n) return;
    bw = w->w / (n < 12 ? 12 : n); if (bw < 3) bw = 3;
    gfx_rect(w->x, base, w->w, 1, ui_pal[K_LINE]);
    for (int j = 0; j < 7; j++) {
        int sys = j < 6 ? sys_order[j] : O705_GSYS_NAV;
        for (int i = 0; i < ns; i++) {
            const struct o705_gnss_sat *s = &S[i];
            int x = w->x + k * bw, h;
            uint16_t c = sys_col(s->sys);
            if (s->sys != sys || !shown(s)) continue;
            k++;
            if (s->snr == 255 || !s->snr) { gfx_rect(x + bw / 2 - 1, base - 2, 2, 2, c); continue; }
            h = (s->snr > 50 ? 50 : s->snr) * hmax / 50; if (h < 2) h = 2;
            if (s->used) gfx_rect(x + 1, base - h, bw - 2, h, c);
            else { gfx_rect(x + 1, base - h, bw - 2, 1, c); gfx_rect(x + 1, base - h, 1, h, c); gfx_rect(x + bw - 2, base - h, 1, h, c); }
            if (s->prn == sel_prn && s->sys == sel_sys) gfx_rect(x + 1, base + 1 < w->y + w->h ? base + 1 : base, bw - 2, 1, ui_pal[K_TEXT]);
        }
    }
}
void gnssv_widget(struct uiw *w, int full)
{
    uint32_t h = sats_hash(h32(h32(h32(2166136261u, (uint32_t)rad_theme), G.state), (uint32_t)w->type));
    if (w->type == W_SNR) for (int j = 0; j < 8; j++) h = h32(h, G.view_sys[j]);
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    if (w->type == W_SKY) draw_sky(w); else draw_snr(w);
}
