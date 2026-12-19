/* open705 product firmware - the APRS / D-PRS station list and messages (docs/APRS.md 3.3). GPL-3.
 * One entry per source call (objects and items: per name, `via` = the station that sent them); a full list drops the entry heard
 * longest ago. Distance and bearing from my position (GPS or the fixed one): spherical law (equirectangular for the distance up to
 * 500 km, the haversine form above), good to < 0.5 % for APRS ranges. Messages: a ring of APRS_NMSG, in and out. */
#include <stdint.h>
#include <string.h>
#include "aprs.h"

struct aprs_db aprs_db;

static float fabsf_(float x) { return x < 0 ? -x : x; }
static float cos_rad(float x)                               /* |x| <= pi */
{
    float x2;
    if (x < 0) x = -x;
    if (x > 1.57079633f) return -cos_rad(3.14159265f - x);
    x2 = x * x;
    return 1.0f - x2 / 2.0f * (1.0f - x2 / 12.0f * (1.0f - x2 / 30.0f * (1.0f - x2 / 56.0f)));
}
static float atan2_(float y, float x)
{
    float ax = fabsf_(x), ay = fabsf_(y), mn = ax < ay ? ax : ay, mx = ax < ay ? ay : ax, a, s, r;
    if (mx <= 0.0f) return 0.0f;
    a = mn / mx; s = a * a;
    r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0) r = 3.14159274f - r;
    return y < 0 ? -r : r;
}
static float sqrt_(float x)
{
    float r;
    if (x <= 0) return 0;
    r = x > 1.0f ? x * 0.5f : 1.0f;
    for (int i = 0; i < 30; i++) { float n = 0.5f * (r + x / r); if (fabsf_(n - r) < 1e-6f * n) { r = n; break; } r = n; }
    return r;
}
uint32_t aprs_dist_m(int32_t lat1, int32_t lon1, int32_t lat2, int32_t lon2, uint16_t *brg_deg)
{
    const float k = 3.14159265f / 180e6f;                   /* micro-degrees -> radians */
    float p1 = (float)lat1 * k, p2 = (float)lat2 * k, dl = (float)((int64_t)lon2 - lon1);
    float dx, dy, d, b;
    if (dl > 180e6f) dl -= 360e6f; else if (dl < -180e6f) dl += 360e6f;
    dl *= k;
    dx = dl * cos_rad(0.5f * (p1 + p2)); dy = p2 - p1;
    d = 6371008.8f * sqrt_(dx * dx + dy * dy);
    b = atan2_(dx, dy) * 57.2957795f;
    if (b < 0) b += 360.0f;
    if (brg_deg) *brg_deg = (uint16_t)((int)(b + 0.5f) % 360);
    return (uint32_t)(d + 0.5f);
}
static int call_len(const char *c) { int n = 0; while (c[n] && c[n] != '-') n++; return n; }
int aprs_call_eq(const char *a, const char *b)
{
    int la = call_len(a), lb = call_len(b);
    const char *sa = a[la] == '-' ? a + la + 1 : "0", *sb = b[lb] == '-' ? b + lb + 1 : "0";
    if (la != lb) return 0;
    for (int i = 0; i < la; i++) { char x = a[i], y = b[i]; if (x >= 'a' && x <= 'z') x = (char)(x - 32); if (y >= 'a' && y <= 'z') y = (char)(y - 32); if (x != y) return 0; }
    while (*sa == '0' && sa[1]) sa++;
    while (*sb == '0' && sb[1]) sb++;
    return !strcmp(sa, sb);
}
int aprs_find(const char *call) { for (int i = 0; i < aprs_db.nst; i++) if (!strcmp(aprs_db.st[i].call, call)) return i; return -1; }
static void scpy(char *d, int cap, const char *s) { int k = 0; while (s && s[k] && k < cap - 1) { d[k] = s[k]; k++; } d[k] = 0; }
static void dist(struct aprs_station *s)
{
    if (s->has_pos && aprs_db.my_ok) s->dist_m = aprs_dist_m(aprs_db.my_lat, aprs_db.my_lon, s->lat, s->lon, &s->brg_deg);
    else { s->dist_m = 0xFFFFFFFFu; s->brg_deg = 0xFFFFu; }
}
void aprs_db_set_me(int32_t lat, int32_t lon, int ok)
{
    aprs_db.my_lat = lat; aprs_db.my_lon = lon; aprs_db.my_ok = (uint8_t)(ok != 0);
    for (int i = 0; i < aprs_db.nst; i++) dist(&aprs_db.st[i]);
}
void aprs_db_clear(void) { aprs_db.nst = 0; aprs_db.nmsg = 0; aprs_db.seq++; }
int aprs_db_put(const char *call, const char *via, const char *path, const struct aprs_pkt *p, uint32_t now_ms, uint32_t utc, int src)
{
    int i = aprs_find(call);
    struct aprs_station *s;
    if (i < 0) {
        if (aprs_db.nst < APRS_NST) i = aprs_db.nst++;
        else { i = 0; for (int k = 1; k < APRS_NST; k++) if ((int32_t)(aprs_db.st[k].heard_ms - aprs_db.st[i].heard_ms) < 0) i = k; }
        s = &aprs_db.st[i];
        memset(s, 0, sizeof *s);
        scpy(s->call, sizeof s->call, call);
        s->first_ms = now_ms; s->course = -1; s->speed_kmh = -1;
    }
    s = &aprs_db.st[i];
    scpy(s->via, sizeof s->via, via ? via : "");
    scpy(s->path, sizeof s->path, path);
    s->src = (uint8_t)src;
    s->heard_ms = now_ms; s->heard_utc = utc; s->count++;
    if (p) {
        s->type = p->type;
        if (p->has_pos) { s->lat = p->lat; s->lon = p->lon; s->has_pos = 1; s->sym_tab = (uint8_t)p->sym_tab; s->sym = (uint8_t)p->sym; }
        if (p->course >= 0) s->course = p->course;
        if (p->speed_kmh >= 0) s->speed_kmh = p->speed_kmh;
        if (p->has_alt) s->alt_m = p->alt_m;
        s->killed = p->killed;
        if (p->type == AP_STATUS) scpy(s->status, sizeof s->status, p->comment);
        else if (p->comment[0] || p->has_pos) {
            if (p->mice[0]) { char t[48]; int n = 0; scpy(t, sizeof t, p->mice); n = (int)strlen(t); if (p->comment[0] && n < 46) { t[n++] = ' '; scpy(t + n, (int)sizeof t - n, p->comment); } scpy(s->comment, sizeof s->comment, t); }
            else scpy(s->comment, sizeof s->comment, p->comment);
        }
        if (p->wx[0]) scpy(s->wx, sizeof s->wx, p->wx);
    }
    dist(s);
    s->seq = ++aprs_db.seq;
    aprs_db.last_heard_ms = now_ms;
    return i;
}
int aprs_msg_add(const char *from, const char *to, const char *text, const char *id, int out, uint32_t now_ms)
{
    struct aprs_msg *m;
    if (!out && id && id[0])                                 /* a repeat of a message already here (the sender retries until our ack) */
        for (int i = 0; i < aprs_db.nmsg; i++) if (!aprs_db.msg[i].out && !strcmp(aprs_db.msg[i].id, id) && aprs_call_eq(aprs_db.msg[i].from, from)) return i;
    if (aprs_db.nmsg == APRS_NMSG) { memmove(&aprs_db.msg[0], &aprs_db.msg[1], sizeof aprs_db.msg[0] * (APRS_NMSG - 1)); aprs_db.nmsg--; }
    m = &aprs_db.msg[aprs_db.nmsg];
    memset(m, 0, sizeof *m);
    scpy(m->from, sizeof m->from, from); scpy(m->to, sizeof m->to, to); scpy(m->text, sizeof m->text, text); scpy(m->id, sizeof m->id, id);
    m->t_ms = now_ms; m->out = (uint8_t)(out != 0);
    aprs_db.msg_seq++; aprs_db.seq++;
    return aprs_db.nmsg++;
}
int aprs_db_frame(const struct ax25_frame *a, uint32_t now_ms, uint32_t utc, int src, char *ack_to, char *ack_id)
{
    struct aprs_pkt p;
    char path[40]; int n = 0, r;
    if (ack_to) ack_to[0] = 0;
    aprs_db.frames++;
    { char t[sizeof aprs_db.last]; ax25_tnc2(a, t, sizeof t); scpy(aprs_db.last, sizeof aprs_db.last, t); }
    path[0] = 0;
    for (int i = 0; i < a->ndigi && n < (int)sizeof path - 12; i++) {
        if (i) path[n++] = ',';
        for (const char *q = a->digi[i]; *q; q++) path[n++] = *q;
        if (a->digi_h[i] && (i + 1 == a->ndigi || !a->digi_h[i + 1])) path[n++] = '*';
        path[n] = 0;
    }
    r = aprs_parse(a->info, a->ninfo, a->dst, &p);
    if (r < 0) { p.type = AP_OTHER; p.has_pos = 0; }
    aprs_db.parsed += r >= 0;
    if (p.type == AP_MSG || p.type == AP_ACK || p.type == AP_REJ) {
        if (aprs_db.mycall[0] && aprs_call_eq(p.to, aprs_db.mycall)) {
            if (p.type == AP_MSG) {
                aprs_msg_add(a->src, p.to, p.text, p.msgid, 0, now_ms);
                if (ack_to && p.msgid[0]) { scpy(ack_to, 10, a->src); scpy(ack_id, 6, p.msgid); }
            } else {
                for (int i = 0; i < aprs_db.nmsg; i++) {
                    struct aprs_msg *m = &aprs_db.msg[i];
                    if (m->out && !m->acked && !strcmp(m->id, p.msgid) && aprs_call_eq(m->to, a->src)) { m->acked = 1; m->rej = p.type == AP_REJ; aprs_db.seq++; }
                }
            }
        }
        return aprs_db_put(a->src, 0, path, 0, now_ms, utc, src);
    }
    if (p.type == AP_OBJ || p.type == AP_ITEM) return aprs_db_put(p.name, a->src, path, &p, now_ms, utc, src);
    return aprs_db_put(a->src, 0, path, r >= 0 ? &p : 0, now_ms, utc, src);
}
