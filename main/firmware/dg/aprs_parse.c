/* open705 product firmware - the APRS information field parser (docs/APRS.md 3.2). GPL-3.
 * Written for open705 from the public APRS Protocol Reference 1.0.1 (and the 1.1 / 1.2 notes on Mic-E altitude, objects, items):
 *   '!' '=' position without time, '/' '@' with time (DHM z / HMS h), uncompressed DDMM.mmN/DDDMM.mmE or compressed (base 91);
 *   data extensions CSE/SPD, /A=altitude; '`' 0x27 0x1C 0x1D Mic-E (the destination address carries the latitude); ';' objects,
 *   ')' items; '>' status; ':' messages, ack / rej; '_' positionless weather and the weather fields after a '_' symbol;
 *   '$GPRMC' / '$GPGGA' raw NMEA (also the D-PRS GPS-A form); 'T' telemetry is noted only.
 * Positions are micro-degrees (int32, N / E positive). No libc beyond memcpy / memset. */
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include "aprs.h"

static int snprintf_wx(char *o, int cap, const char *f, ...)       /* %d %s %% only (host and target alike) */
{
    va_list ap; int n = 0;
    if (cap <= 0) return 0;
    va_start(ap, f);
    for (; *f && n < cap - 1; f++) {
        if (*f != '%') { o[n++] = *f; continue; }
        f++;
        if (*f == 'd') {
            int v = va_arg(ap, int); char t[12]; int k = 0; unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
            if (v < 0) o[n++] = '-';
            do { t[k++] = (char)('0' + u % 10u); u /= 10u; } while (u);
            while (k && n < cap - 1) o[n++] = t[--k];
        } else if (*f == 's') { const char *s = va_arg(ap, const char *); while (*s && n < cap - 1) o[n++] = *s++; }
        else if (*f == '%') o[n++] = '%';
        else if (!*f) break;
    }
    va_end(ap);
    o[n] = 0;
    return n;
}
static int dig(char c) { return c >= '0' && c <= '9'; }
static int num(const char *s, int n, int *v)                /* n digits (spaces of position ambiguity count as 0): 1 = ok */
{
    int x = 0;
    for (int i = 0; i < n; i++) { char c = s[i]; if (c == ' ') c = '0'; if (!dig(c)) return 0; x = x * 10 + (c - '0'); }
    *v = x; return 1;
}
static void copy(char *d, int cap, const char *s, int n)
{
    int k = 0;
    for (int i = 0; i < n && s[i] && k < cap - 1; i++) { char c = s[i]; if (c == '\r' || c == '\n') break; d[k++] = (c >= 0x20 && c < 0x7F) ? c : '.'; }
    d[k] = 0;
}
/* "DDMM.mmN" -> micro-degrees; 1 = ok */
static int lat_unc(const char *s, int32_t *o)
{
    int d, m, h;
    if (!num(s, 2, &d) || !num(s + 2, 2, &m) || s[4] != '.' || !num(s + 5, 2, &h) || d > 90 || m > 59) return 0;
    if (s[7] != 'N' && s[7] != 'S' && s[7] != 'n' && s[7] != 's') return 0;
    *o = d * 1000000 + (int32_t)((m * 100 + h) * 1000000LL / 6000);
    if (s[7] == 'S' || s[7] == 's') *o = -*o;
    return 1;
}
static int lon_unc(const char *s, int32_t *o)               /* "DDDMM.mmE" */
{
    int d, m, h;
    if (!num(s, 3, &d) || !num(s + 3, 2, &m) || s[5] != '.' || !num(s + 6, 2, &h) || d > 180 || m > 59) return 0;
    if (s[8] != 'E' && s[8] != 'W' && s[8] != 'e' && s[8] != 'w') return 0;
    *o = d * 1000000 + (int32_t)((m * 100 + h) * 1000000LL / 6000);
    if (s[8] == 'W' || s[8] == 'w') *o = -*o;
    return 1;
}
static int b91(const char *s, int n, int32_t *v)
{
    int32_t x = 0;
    for (int i = 0; i < n; i++) { if (s[i] < 33 || s[i] > 124) return 0; x = x * 91 + (s[i] - 33); }
    *v = x; return 1;
}
static void ext_alt(struct aprs_pkt *p, const char *c)      /* "/A=001234" (feet) anywhere in the comment */
{
    for (const char *q = c; q[0] && q[1] && q[2]; q++) {
        if (q[0] == '/' && q[1] == 'A' && q[2] == '=') {
            int neg = q[3] == '-', v = 0, k = neg ? 4 : 3, i;
            for (i = 0; i < 6 && dig(q[k + i]); i++) v = v * 10 + (q[k + i] - '0');
            if (i == 6 - neg) { p->alt_m = (int32_t)((neg ? -v : v) * 3048 / 10000); p->has_alt = 1; }
            return;
        }
    }
}
/* the weather fields "ddd/sssgGGGtTTTrRRRpPPPPPhHHbBBBBB" (c / s for the positionless form): a summary text */
static int wx_fields(struct aprs_pkt *p, const char *s)
{
    int dir = -1, spd = -1, gust = -1, tf = -9999, hum = -1, baro = -1, rain = -1, n = 0, v;
    const char *q = s;
    if (num(q, 3, &v) && q[3] == '/' && num(q + 4, 3, &spd)) { dir = v; q += 7; }
    for (int guard = 0; *q && guard < 12; guard++) {
        char k = *q; int L = k == 'b' ? 5 : k == 'h' ? 2 : 3, neg = 0;
        const char *d = q + 1;
        if (!(k == 'c' || k == 's' || k == 'g' || k == 't' || k == 'r' || k == 'p' || k == 'P' || k == 'h' || k == 'b')) break;
        if (k == 't' && *d == '-') { neg = 1; d++; L = 2; }
        if (!num(d, L, &v)) { if (d[0] == '.' || d[0] == ' ') { q = d + L; continue; } break; }
        if (neg) v = -v;
        if (k == 'c') dir = v; else if (k == 's') spd = v; else if (k == 'g') gust = v; else if (k == 't') tf = v;
        else if (k == 'r') rain = v; else if (k == 'h') hum = v == 0 ? 100 : v; else if (k == 'b') baro = v;
        q = d + L;
    }
    if (dir < 0 && tf == -9999 && baro < 0) return 0;
    if (dir >= 0 && spd >= 0) n += snprintf_wx(p->wx + n, (int)sizeof p->wx - n, "W%d/%dkm/h", dir, spd * 1609 / 1000);
    if (gust >= 0) n += snprintf_wx(p->wx + n, (int)sizeof p->wx - n, " g%d", gust * 1609 / 1000);
    if (tf != -9999) { int c10 = (tf - 32) * 50 / 9; n += snprintf_wx(p->wx + n, (int)sizeof p->wx - n, " %s%d.%dC", c10 < 0 ? "-" : "", (c10 < 0 ? -c10 : c10) / 10, (c10 < 0 ? -c10 : c10) % 10); }
    if (hum >= 0) n += snprintf_wx(p->wx + n, (int)sizeof p->wx - n, " %d%%", hum);
    if (baro >= 0) n += snprintf_wx(p->wx + n, (int)sizeof p->wx - n, " %d.%dhPa", baro / 10, baro % 10);
    if (rain >= 0) n += snprintf_wx(p->wx + n, (int)sizeof p->wx - n, " r%dmm", rain * 254 / 1000);
    p->type = p->type == AP_NONE ? AP_WX : p->type;
    return (int)(q - s);
}

/* a position at s (uncompressed or compressed): fills p; returns the characters used (0 = none) */
static int position(struct aprs_pkt *p, const char *s, int n)
{
    if (n >= 19 && dig(s[0]) && lat_unc(s, &p->lat) && lon_unc(s + 9, &p->lon)) {
        p->sym_tab = s[8]; p->sym = s[18]; p->has_pos = 1;
        return 19;
    }
    if (n >= 13 && (s[0] == '/' || s[0] == '\\' || (s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'j'))) {
        int32_t y, x;
        if (!b91(s + 1, 4, &y) || !b91(s + 5, 4, &x)) return 0;
        p->lat = (int32_t)(90000000LL - (int64_t)y * 1000000LL * 10 / 3809260);
        p->lon = (int32_t)(-180000000LL + (int64_t)x * 1000000LL * 10 / 1904630);
        p->sym_tab = s[0]; p->sym = s[9]; p->has_pos = 1;
        if (s[10] != ' ' && s[10] >= '!' && s[10] <= 'z' && s[11] >= '!' && s[11] <= '{') {
            int t = s[12] - 33;
            if ((t & 0x18) == 0x10) {                       /* GGA source: altitude 1.002^cs feet */
                int cs = (s[10] - 33) * 91 + (s[11] - 33); float f = 1.0f;
                for (int i = 0; i < cs && i < 8000; i++) f *= 1.002f;
                p->alt_m = (int32_t)(f * 0.3048f); p->has_alt = 1;
            } else if (s[10] != '{') {
                float sp = 1.0f;
                for (int i = 0; i < s[11] - 33; i++) sp *= 1.08f;
                p->course = (int16_t)((s[10] - 33) * 4); p->speed_kmh = (int16_t)((sp - 1.0f) * 1.852f + 0.5f);
            }
        }
        return 13;
    }
    return 0;
}
static void after_pos(struct aprs_pkt *p, const char *c)    /* data extension, weather, comment */
{
    int v1, v2;
    if (p->sym == '_' && wx_fields(p, c)) { p->type = AP_WX; }
    else if (strlen(c) >= 7 && num(c, 3, &v1) && c[3] == '/' && num(c + 4, 3, &v2)) {
        p->course = (int16_t)(v1 % 360); p->speed_kmh = (int16_t)(v2 * 1852 / 1000);
        c += 7;
    }
    ext_alt(p, c);
    while (*c == ' ') c++;
    copy(p->comment, sizeof p->comment, c, 200);
}

/* Mic-E (APRS 1.0.1 chapter 10) */
static int mice(struct aprs_pkt *p, const char *in, int n, const char *dst)
{
    static const char *const msgs[8] = { "Emergency", "Priority", "Special", "Committed", "Returning", "In Service", "En Route", "Off Duty" };
    int dg[6], north = 0, off100 = 0, west = 0, a = 0, custom = 0;
    if (n < 9 || !dst || strlen(dst) < 6) return -1;
    for (int i = 0; i < 6; i++) {
        char c = dst[i]; int bit = 0;
        if (c >= '0' && c <= '9') dg[i] = c - '0';
        else if (c >= 'A' && c <= 'J') { dg[i] = c - 'A'; bit = 1; custom = 1; }
        else if (c == 'K') { dg[i] = 0; bit = 1; custom = 1; }
        else if (c == 'L') dg[i] = 0;
        else if (c >= 'P' && c <= 'Y') { dg[i] = c - 'P'; bit = 1; }
        else if (c == 'Z') { dg[i] = 0; bit = 1; }
        else return -2;
        if (i < 3) a = a << 1 | bit;
        if (i == 3) north = bit;
        if (i == 4) off100 = bit;
        if (i == 5) west = bit;
    }
    {
        int d = dg[0] * 10 + dg[1], m = dg[2] * 10 + dg[3], h = dg[4] * 10 + dg[5];
        if (d > 89 || m > 59) return -3;
        p->lat = d * 1000000 + (int32_t)((m * 100 + h) * 1000000LL / 6000);
        if (!north) p->lat = -p->lat;
    }
    {
        int d = (uint8_t)in[1] - 28, m = (uint8_t)in[2] - 28, h = (uint8_t)in[3] - 28;
        int sp = (uint8_t)in[4] - 28, dc = (uint8_t)in[5] - 28, se = (uint8_t)in[6] - 28, spd, crs;
        if (off100) d += 100;
        if (d >= 180 && d <= 189) d -= 80; else if (d >= 190 && d <= 199) d -= 190;
        if (m >= 60) m -= 60;
        if (d < 0 || d > 180 || m < 0 || m > 59 || h < 0 || h > 99) return -4;
        p->lon = d * 1000000 + (int32_t)((m * 100 + h) * 1000000LL / 6000);
        if (west) p->lon = -p->lon;
        spd = sp * 10 + dc / 10; crs = (dc % 10) * 100 + se;
        if (spd >= 800) spd -= 800;
        if (crs >= 400) crs -= 400;
        p->speed_kmh = (int16_t)(spd * 1852 / 1000); p->course = (int16_t)(crs % 360);
    }
    p->sym = in[7]; p->sym_tab = in[8]; p->has_pos = 1; p->type = AP_MICE;
    {
        const char *c = in + 9; int L = n - 9;
        if (L > 0 && (*c == '>' || *c == ']' || *c == '`' || *c == '\'')) { c++; L--; }   /* radio type bytes */
        if (L >= 4 && c[3] == '}') { int32_t v; if (b91(c, 3, &v)) { p->alt_m = v - 10000; p->has_alt = 1; } c += 4; L -= 4; }
        copy(p->comment, sizeof p->comment, c, L);
    }
    copy(p->mice, sizeof p->mice, custom ? "Custom" : msgs[a & 7], 15);
    if (custom) { p->mice[6] = (char)('0' + (7 - (a & 7))); p->mice[7] = 0; }
    return 0;
}

/* $GPRMC,hhmmss,A,DDMM.mmmm,N,DDDMM.mmmm,E,kn,course,... / $GPGGA,hhmmss,DDMM.mmmm,N,DDDMM.mmmm,E,q,sats,hdop,alt,M,... */
static const char *field(const char *s, int k)
{
    for (int i = 0; i < k; i++) { while (*s && *s != ',') s++; if (*s) s++; else return s; }
    return s;
}
static int nmea_ll(const char *f, int degd, char hemi, int32_t *o)
{
    int d, m; int64_t frac = 0, div = 1;
    if (!num(f, degd, &d) || !num(f + degd, 2, &m) || f[degd + 2] != '.') return 0;
    for (const char *q = f + degd + 3; dig(*q) && div < 100000000; q++) { frac = frac * 10 + (*q - '0'); div *= 10; }
    *o = d * 1000000 + (int32_t)(((int64_t)m * div + frac) * 1000000LL / (60 * div));
    if (hemi == 'S' || hemi == 'W') *o = -*o;
    return 1;
}
static int nmea(struct aprs_pkt *p, const char *s)
{
    int rmc = !memcmp(s + 3, "RMC", 3), gga = !memcmp(s + 3, "GGA", 3);
    const char *la, *lo;
    if (!rmc && !gga) return -1;
    if (rmc && *field(s, 2) != 'A') return -2;
    la = field(s, rmc ? 3 : 2); lo = field(s, rmc ? 5 : 4);
    if (!nmea_ll(la, 2, *field(s, rmc ? 4 : 3), &p->lat) || !nmea_ll(lo, 3, *field(s, rmc ? 6 : 5), &p->lon)) return -3;
    p->has_pos = 1; p->type = AP_NMEA; p->sym_tab = '/'; p->sym = '>';
    if (rmc) {
        const char *k = field(s, 7), *c = field(s, 8); int v = 0, i = 0;
        while (dig(*k)) v = v * 10 + (*k++ - '0');
        p->speed_kmh = (int16_t)(v * 1852 / 1000);
        while (dig(c[i])) i++;
        if (i) { int cv = 0; for (int j = 0; j < i; j++) cv = cv * 10 + (c[j] - '0'); p->course = (int16_t)(cv % 360); }
    } else {
        const char *a = field(s, 9); int v = 0, neg = *a == '-';
        if (neg) a++;
        if (dig(*a)) { while (dig(*a)) v = v * 10 + (*a++ - '0'); p->alt_m = neg ? -v : v; p->has_alt = 1; }
    }
    return 0;
}

int aprs_parse(const char *in, int n, const char *dst, struct aprs_pkt *p)
{
    char t;
    int k;
    memset(p, 0, sizeof *p);
    p->course = -1; p->speed_kmh = -1;
    if (n <= 0) return -1;
    t = in[0];
    switch (t) {
    case '!': case '=': case '/': case '@': {
        const char *s = in + 1; int L = n - 1;
        if (t == '/' || t == '@') { if (L < 7) return -2; s += 7; L -= 7; }
        p->msgr = t == '=' || t == '@';
        if (!(k = position(p, s, L))) {
            return -3;
        }
        p->type = AP_POS;
        { char c[200]; copy(c, sizeof c, s + k, L - k); after_pos(p, c); }
        return 0; }
    case '`': case '\'': case 0x1C: case 0x1D:
        return mice(p, in, n, dst);
    case ';': {
        if (n < 18 || (in[10] != '*' && in[10] != '_')) return -4;
        copy(p->name, sizeof p->name, in + 1, 9);
        for (int i = 8; i >= 0 && p->name[i] == ' '; i--) p->name[i] = 0;
        p->killed = in[10] == '_';
        if (!(k = position(p, in + 18, n - 18))) return -5;
        p->type = AP_OBJ;
        { char c[200]; copy(c, sizeof c, in + 18 + k, n - 18 - k); after_pos(p, c); }
        if (p->type == AP_WX) p->type = AP_OBJ;
        return 0; }
    case ')': {
        int i = 1;
        while (i < n && i < 11 && in[i] != '!' && in[i] != '_') i++;
        if (i < 4 || i >= n || (in[i] != '!' && in[i] != '_')) return -6;
        copy(p->name, sizeof p->name, in + 1, i - 1);
        p->killed = in[i] == '_';
        if (!(k = position(p, in + i + 1, n - i - 1))) return -7;
        p->type = AP_ITEM;
        { char c[200]; copy(c, sizeof c, in + i + 1 + k, n - i - 1 - k); after_pos(p, c); }
        if (p->type == AP_WX) p->type = AP_ITEM;
        return 0; }
    case '>':
        p->type = AP_STATUS;
        copy(p->comment, sizeof p->comment, in + 1, n - 1);
        return 0;
    case ':': {
        const char *b;
        if (n < 11 || in[10] != ':') return -8;
        copy(p->to, sizeof p->to, in + 1, 9);
        for (int i = 8; i >= 0 && p->to[i] == ' '; i--) p->to[i] = 0;
        b = in + 11; k = n - 11;
        if (k >= 3 && (!memcmp(b, "ack", 3) || !memcmp(b, "rej", 3))) {
            p->type = b[0] == 'a' ? AP_ACK : AP_REJ;
            copy(p->msgid, sizeof p->msgid, b + 3, k - 3);
            for (int i = 0; p->msgid[i]; i++) if (p->msgid[i] == '}' ) p->msgid[i] = 0;    /* (reply-ack form "ackMM}AA") */
            return 0;
        }
        p->type = AP_MSG;
        {
            int e = k, j;
            for (j = 0; j < k; j++) if (b[j] == '{') { e = j; break; }
            copy(p->text, sizeof p->text, b, e);
            if (e < k) { copy(p->msgid, sizeof p->msgid, b + e + 1, k - e - 1); for (int i = 0; p->msgid[i]; i++) if (p->msgid[i] == '}') p->msgid[i] = 0; }
        }
        return 0; }
    case '_': {
        if (n < 9) return -9;
        p->type = AP_WX;
        wx_fields(p, in + 9);
        return 0; }
    case '$':
        if (n >= 7 && in[1] == 'G') return nmea(p, in);
        return -10;
    case 'T':
        p->type = AP_TLM; copy(p->comment, sizeof p->comment, in, n);
        return 0;
    default: {
        /* APRS 1.0.1: a '!' up to the 40th character (a beacon text before it) */
        for (int i = 1; i < n && i < 40; i++) if (in[i] == '!') return aprs_parse(in + i, n - i, dst, p);
        p->type = AP_OTHER; copy(p->comment, sizeof p->comment, in, n);
        return 1; }
    }
}

int aprs_pos_text(int32_t lat, int32_t lon, char sym_tab, char sym, char *o, int cap)
{
    uint32_t a = (uint32_t)(lat < 0 ? -lat : lat), b = (uint32_t)(lon < 0 ? -lon : lon);
    uint32_t am = (uint32_t)(((uint64_t)(a % 1000000u) * 6000u + 500000u) / 1000000u), bm = (uint32_t)(((uint64_t)(b % 1000000u) * 6000u + 500000u) / 1000000u);   /* hundredths of a minute, rounded */
    if (am >= 6000u) { am -= 6000u; a += 1000000u; }
    if (bm >= 6000u) { bm -= 6000u; b += 1000000u; }
    char t[24];
    if (cap < 20) return 0;
    t[0] = (char)('0' + a / 10000000u % 10u); t[1] = (char)('0' + a / 1000000u % 10u);
    t[2] = (char)('0' + am / 1000u % 10u); t[3] = (char)('0' + am / 100u % 10u); t[4] = '.'; t[5] = (char)('0' + am / 10u % 10u); t[6] = (char)('0' + am % 10u);
    t[7] = lat < 0 ? 'S' : 'N'; t[8] = sym_tab;
    t[9] = (char)('0' + b / 100000000u % 10u); t[10] = (char)('0' + b / 10000000u % 10u); t[11] = (char)('0' + b / 1000000u % 10u);
    t[12] = (char)('0' + bm / 1000u % 10u); t[13] = (char)('0' + bm / 100u % 10u); t[14] = '.'; t[15] = (char)('0' + bm / 10u % 10u); t[16] = (char)('0' + bm % 10u);
    t[17] = lon < 0 ? 'W' : 'E'; t[18] = sym; t[19] = 0;
    memcpy(o, t, 20);
    return 19;
}
