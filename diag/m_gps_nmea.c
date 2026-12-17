/* open705 - module GPS/GNSS: NMEA 0183 parser, receiver state, Maidenhead locator, calendar helpers.
 * No hardware access in this file: everything is driven by gps_nmea_line().
 *
 * Accepted: "$" + 5 address characters + fields + "*hh" (checksum REQUIRED - stricter than the stock parser,
 * whose helper FUN_20215bf8 also takes a sentence without one), at most GPS_LINE_MAX characters.
 * Sentences: GGA RMC GSA GSV VTG ZDA GLL (the set the stock firmware asks the receiver for with
 * @BSSL 0x000040EF, plus QSM which is only counted). Talker ids: GP GL GA GB BD GQ QZ GI GN.
 * A sentence is checked completely before anything is stored: a refused sentence changes nothing. */
#include "diag.h"
#include "m_gps.h"

struct gps_state gps;
const char *const gps_sys_name[GSYS_N] = { "GPS", "SBS", "GLO", "GAL", "BDS", "QZS", "NAV" };
const char gps_sys_letter[GSYS_N + 1] = "GSRECJI";

/* ---- small parsers ---- */
static int isdig(char c) { return c >= '0' && c <= '9'; }
static int hexv(char c) { return isdig(c) ? c - '0' : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1; }
/* unsigned integer, whole field; -1 = empty or not a number */
static int32_t f_uint(const char *s)
{
    int32_t v = 0; int n = 0;
    for (; isdig(*s); s++, n++) { if (n >= 9) return -1; v = v * 10 + (*s - '0'); }
    return (*s || !n) ? -1 : v;
}
/* decimal number -> value * 10^dec (truncated); 0 = ok. Accepts "12", "12.5", "-0.4", ".5" */
static int f_fixed(const char *s, int dec, int32_t *out)
{
    int32_t v = 0; int neg = 0, n = 0, d = 0;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;
    for (; isdig(*s); s++, n++) { if (n >= 7) return -1; v = v * 10 + (*s - '0'); }
    if (*s == '.') { s++; for (; isdig(*s); s++, n++) if (d < dec) { v = v * 10 + (*s - '0'); d++; } }
    if (*s || !n) return -1;
    for (; d < dec; d++) v *= 10;
    *out = neg ? -v : v;
    return 0;
}
/* hhmmss[.sss] */
static int f_time(const char *s, uint8_t t[3])
{
    for (int i = 0; i < 6; i++) if (!isdig(s[i])) return -1;
    if (s[6] && s[6] != '.') return -1;
    for (const char *p = s + 6; *p; p++) if (p != s + 6 && !isdig(*p)) return -1;
    t[0] = (uint8_t)((s[0] - '0') * 10 + s[1] - '0'); t[1] = (uint8_t)((s[2] - '0') * 10 + s[3] - '0'); t[2] = (uint8_t)((s[4] - '0') * 10 + s[5] - '0');
    return (t[0] > 23 || t[1] > 59 || t[2] > 60) ? -1 : 0;      /* 60: leap second */
}
static int mdays(int y, int m)
{
    static const uint8_t d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return (m == 2 && (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) ? 29 : d[m - 1];
}
static int date_ok(int y, int m, int d) { return y >= 1980 && y <= 2099 && m >= 1 && m <= 12 && d >= 1 && d <= mdays(y, m); }
/* [d]ddmm.mmmm + hemisphere -> degrees * 1e7 */
static int f_coord(const char *s, const char *hemi, int lat, int32_t *out)
{
    int nd = lat ? 2 : 3, deg = 0; int32_t min_e7; uint32_t v;
    char pos = lat ? 'N' : 'E', neg = lat ? 'S' : 'W';
    for (int i = 0; i < nd; i++) { if (!isdig(s[i])) return -1; deg = deg * 10 + (s[i] - '0'); }
    if (!isdig(s[nd]) || !isdig(s[nd + 1]) || (s[nd + 2] && s[nd + 2] != '.')) return -1;     /* mm[.mmmm]: more digits would overflow f_fixed */
    if (f_fixed(s + nd, 7, &min_e7) || min_e7 < 0 || min_e7 >= 600000000) return -1;
    if ((hemi[0] != pos && hemi[0] != neg) || hemi[1]) return -1;
    if (deg > (lat ? 90 : 180) || (deg == (lat ? 90 : 180) && min_e7)) return -1;
    v = (uint32_t)deg * 10000000u + (uint32_t)min_e7 / 60u;
    *out = hemi[0] == neg ? -(int32_t)v : (int32_t)v;
    return 0;
}

/* ---- calendar: seconds since 2000-01-01 00:00:00 UTC (no leap seconds, as every RTC counts) ---- */
static int32_t days_from_civil(int y, int m, int d)     /* days since 2000-01-01 */
{
    int32_t era, yoe, doy, doe;
    y -= m <= 2;
    era = y / 400; yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 730425;                 /* 730425 = days from 0000-03-01 to 2000-01-01 */
}
uint32_t gps_epoch(int y, int mo, int d, int h, int mi, int s)
{
    return (uint32_t)days_from_civil(y, mo, d) * 86400u + (uint32_t)h * 3600u + (uint32_t)mi * 60u + (uint32_t)s;
}
void gps_civil(uint32_t e, int *y, int *mo, int *d, int *h, int *mi, int *s, int *wday)
{
    int32_t z = (int32_t)(e / 86400u) + 730425, era, doe, yoe, doy, mp, yy;
    uint32_t r = e % 86400u;
    *h = (int)(r / 3600u); *mi = (int)(r / 60u % 60u); *s = (int)(r % 60u);
    *wday = (int)((e / 86400u + 6u) % 7u);              /* 2000-01-01 was a Saturday */
    era = z / 146097; doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    yy = yoe + era * 400; doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1; *mo = mp < 10 ? mp + 3 : mp - 9; *y = yy + (*mo <= 2);
}

/* ---- Maidenhead locator: field 20 x 10 degrees, square 2 x 1, subsquare 5' x 2.5', extended square 30" x 15" ---- */
void gps_locator(int32_t lat_e7, int32_t lon_e7, char out[9])
{
    uint32_t lo, la, r;
    if (lon_e7 < -1800000000) lon_e7 = -1800000000;
    if (lat_e7 < -900000000) lat_e7 = -900000000;
    lo = (uint32_t)lon_e7 + 1800000000u; la = (uint32_t)lat_e7 + 900000000u;     /* unsigned: no overflow east of 34.7 E */
    if (lo > 3599999999u) lo = 3599999999u;             /* 180 E / 90 N belong to the last cell */
    if (la > 1799999999u) la = 1799999999u;
    out[0] = (char)('A' + lo / 200000000u); lo %= 200000000u;
    out[1] = (char)('A' + la / 100000000u); la %= 100000000u;
    out[2] = (char)('0' + lo / 20000000u); lo %= 20000000u;
    out[3] = (char)('0' + la / 10000000u); la %= 10000000u;
    r = lo * 12u / 1000000u;                           /* 0..239: 2 degrees in 240 steps of 30" */
    out[4] = (char)('A' + r / 10u); out[6] = (char)('0' + r % 10u);
    r = la * 24u / 1000000u;                           /* 0..239: 1 degree in 240 steps of 15" */
    out[5] = (char)('A' + r / 10u); out[7] = (char)('0' + r % 10u);
    out[8] = 0;
}
int gps_parse_deg(const char *s, int32_t *e7)
{
    int32_t v, ip = 0, fp = 0; int neg = 0, n = 0, d = 0; const char *p = s;
    if (*p == '-') { neg = 1; p++; } else if (*p == '+') p++;
    for (; isdig(*p); p++, n++) { if (n >= 3) return -1; ip = ip * 10 + (*p - '0'); }
    if (*p == '.') { p++; for (; isdig(*p); p++, n++) if (d < 7) { fp = fp * 10 + (*p - '0'); d++; } }
    if (*p || !n || ip > 180 || (ip == 180 && fp)) return -1;
    for (; d < 7; d++) fp *= 10;
    v = ip * 10000000 + fp;
    if (neg) v = -v;
    *e7 = v;
    return 0;
}

/* ---- state helpers ---- */
static uint8_t st_n, st_group = 0xFF, st_next;
void gps_nmea_reset(void)
{
    memset(&gps, 0, sizeof gps); st_group = 0xFF;
    gps.pdop = gps.hdop = gps.vdop = GPS_NONE16;
}
void gps_nmea_stale(void)
{
    gps.quality = 0; gps.fix_mode = 0; gps.rmc_status = 0; gps.pos_valid = gps.alt_valid = gps.sog_valid = 0;
    gps.used_gga = 0; gps.n_sat = gps.n_used = 0; gps.streak = 0;
    gps.pdop = gps.hdop = gps.vdop = GPS_NONE16;
}
int gps_sat_used(const struct gps_sat *s)
{
    for (int i = 0; i < gps.n_used; i++) if (gps.used[i].prn == s->prn && gps.used[i].sys == s->sys) return 1;
    return 0;
}
const char *gps_fix_name(void)
{
    if (!gps.pos_valid) return "none";
    return gps.fix_mode == 3 ? "3D" : gps.fix_mode == 2 ? "2D" : "fix";
}
/* The rule for setting the RTC (M_GPS.md "time validity"): a date, plausible (2024..2079: after this firmware
 * was written - catches the receiver's default date and a GPS week rollover), RMC status A (the receiver has a
 * fix, so the time is solved, not free-running), two RMC epochs in a row (the stock firmware waits for two
 * as well: FUN_20211c10), and the last one not older than 2.5 s. */
const char *gps_time_invalid(uint32_t now_ms)
{
    static char why[48];
    if (!gps.have_tod || !gps.have_date) return "no time and date received yet";
    if (gps.year < 2024 || gps.year > 2079) return "date not plausible (before 2024 or after 2079)";
    if (gps.rmc_status != 'A') return "no fix (RMC status is not A)";
    if (gps.streak < 2) return "only one epoch so far, two in a row are needed";
    if (now_ms - gps.t_rmc_ms > 2500u) { snprintf_(why, sizeof why, "time is %u ms old", now_ms - gps.t_rmc_ms); return why; }
    return 0;
}

/* talker -> system; GSYS_N = combined (GN) or unknown */
static int talker_sys(const char *a)
{
    if (a[0] == 'G' && a[1] == 'P') return GSYS_GPS;
    if (a[0] == 'G' && a[1] == 'L') return GSYS_GLO;
    if (a[0] == 'G' && a[1] == 'A') return GSYS_GAL;
    if ((a[0] == 'G' && a[1] == 'B') || (a[0] == 'B' && a[1] == 'D')) return GSYS_BDS;
    if ((a[0] == 'G' && a[1] == 'Q') || (a[0] == 'Q' && a[1] == 'Z')) return GSYS_QZS;
    if (a[0] == 'G' && a[1] == 'I') return GSYS_NAV;
    return GSYS_N;
}
/* satellite number ranges of NMEA 0183 inside a GPS-talker or combined sentence */
static int prn_sys(int group, int prn)
{
    if (group != GSYS_GPS && group != GSYS_N) return group;
    if (prn >= 33 && prn <= 64) return GSYS_SBAS;
    if (prn >= 65 && prn <= 96) return GSYS_GLO;
    if (prn >= 193 && prn <= 202) return GSYS_QZS;
    return GSYS_GPS;
}

/* ---- sentences. f[0] = address, f[1].. = fields, nf = number of fields including f[0] ---- */
#define NF 24
struct tod { uint8_t t[3], have; };
static int get_tod(const char *s, struct tod *o) { o->have = 0; if (!*s) return 0; if (f_time(s, o->t)) return -1; o->have = 1; return 0; }
static void put_tod(const struct tod *o, uint32_t now) { if (o->have) { gps.hh = o->t[0]; gps.mm = o->t[1]; gps.ss = o->t[2]; gps.have_tod = 1; gps.t_tod_ms = now; } }
static int get_pos(char **f, int32_t *la, int32_t *lo, int *have)
{
    *have = 0;
    if (!*f[0] && !*f[2]) return 0;
    if (f_coord(f[0], f[1], 1, la) || f_coord(f[2], f[3], 0, lo)) return -1;
    *have = 1;
    return 0;
}
static int get_dop(const char *s, uint16_t *o)
{
    int32_t v;
    *o = GPS_NONE16;
    if (!*s) return 0;
    if (f_fixed(s, 2, &v) || v < 0) return -1;
    *o = v >= 9990 ? GPS_NONE16 : (uint16_t)v;          /* 99.9 = "no value" of most receivers */
    return 0;
}

static int s_gga(char **f, int nf, uint32_t now)
{
    struct tod t; int32_t la = 0, lo = 0, q, n = 0, alt = 0, geo = 0; int hp, ha = 0; uint16_t hd;
    if (nf < 10) return GPS_E_MALFORMED;
    if (get_tod(f[1], &t) || get_pos(f + 2, &la, &lo, &hp)) return GPS_E_FIELD;
    q = f_uint(f[6]); if (q < 0 || q > 9) return GPS_E_FIELD;
    if (*f[7] && ((n = f_uint(f[7])) < 0 || n > 99)) return GPS_E_FIELD;
    if (get_dop(f[8], &hd)) return GPS_E_FIELD;
    if (*f[9]) { if (f_fixed(f[9], 1, &alt)) return GPS_E_FIELD; ha = 1; }
    if (nf > 11 && *f[11] && f_fixed(f[11], 1, &geo)) return GPS_E_FIELD;
    put_tod(&t, now);
    gps.quality = (uint8_t)q; gps.used_gga = (uint8_t)n; gps.hdop = hd;
    if (q > 0 && hp) {
        gps.lat_e7 = la; gps.lon_e7 = lo; gps.pos_valid = 1;
        if (ha) { gps.alt_dm = alt; gps.geoid_dm = geo; gps.alt_valid = 1; }
    } else { gps.pos_valid = 0; gps.alt_valid = 0; }
    return GPS_T_GGA;
}

static int s_rmc(char **f, int nf, uint32_t now)
{
    struct tod t; int32_t la = 0, lo = 0, sp = 0, co = 0; int hp, hs = 0, hc = 0, d = 0, m = 0, y = 0, hd = 0; char st;
    if (nf < 10) return GPS_E_MALFORMED;
    if (get_tod(f[1], &t) || get_pos(f + 3, &la, &lo, &hp)) return GPS_E_FIELD;
    st = f[2][0]; if ((st != 'A' && st != 'V') || f[2][1]) return GPS_E_FIELD;
    if (*f[7]) { if (f_fixed(f[7], 2, &sp) || sp < 0) return GPS_E_FIELD; hs = 1; }
    if (*f[8]) { if (f_fixed(f[8], 2, &co) || co < 0 || co > 36000) return GPS_E_FIELD; hc = 1; }
    if (*f[9]) {
        const char *s = f[9];
        for (int i = 0; i < 6; i++) if (!isdig(s[i])) return GPS_E_FIELD;
        if (s[6]) return GPS_E_FIELD;
        d = (s[0] - '0') * 10 + s[1] - '0'; m = (s[2] - '0') * 10 + s[3] - '0'; y = (s[4] - '0') * 10 + s[5] - '0';
        y += y >= 80 ? 1900 : 2000;                     /* two digits: 80..99 = the GPS epoch years, not 2080 */
        if (!date_ok(y, m, d)) return GPS_E_FIELD;
        hd = 1;
    }
    put_tod(&t, now);
    gps.rmc_status = (uint8_t)st; gps.rmc_seq++; gps.t_rmc_ms = now;
    if (hd) { gps.year = (uint16_t)y; gps.mon = (uint8_t)m; gps.day = (uint8_t)d; gps.have_date = 1; gps.date_src = 'R'; }
    if (st == 'A' && hp) {
        gps.lat_e7 = la; gps.lon_e7 = lo; gps.pos_valid = 1;
        if (hs) {
            gps.speed_ckn = (uint32_t)sp; gps.sog_valid = 1;
            if (!gps.t_vtg_ms || now - gps.t_vtg_ms > 3000u) gps.speed_ckmh = (uint32_t)sp * 463u / 250u;      /* 1 kn = 1.852 km/h */
        }
        if (hc) gps.course_cdeg = (uint32_t)co;
    } else { gps.pos_valid = 0; gps.alt_valid = 0; gps.sog_valid = 0; }
    if (st == 'A' && hd && t.have && y >= 2024 && y <= 2079) {
        uint32_t e = gps_epoch(y, m, d, t.t[0], t.t[1], t.t[2] > 59 ? 59 : t.t[2]);
        if (gps.streak && e > gps.rmc_epoch && e - gps.rmc_epoch <= 10u) { if (gps.streak < 250) gps.streak++; }
        else if (!(gps.streak && e == gps.rmc_epoch)) gps.streak = 1;
        gps.rmc_epoch = e;
    } else gps.streak = 0;
    return GPS_T_RMC;
}

static int s_gsa(char **f, int nf, int tsys)
{
    int32_t mode, prn[12], sid = -1; int n = 0, group = tsys; uint16_t pd, hd, vd;
    if (nf < 18) return GPS_E_MALFORMED;
    mode = f_uint(f[2]); if (mode < 1 || mode > 3) return GPS_E_FIELD;
    for (int i = 0; i < 12; i++) if (*f[3 + i]) { int32_t p = f_uint(f[3 + i]); if (p <= 0 || p > 999) return GPS_E_FIELD; prn[n++] = p; }
    if (get_dop(f[15], &pd) || get_dop(f[16], &hd) || get_dop(f[17], &vd)) return GPS_E_FIELD;
    if (nf > 18 && *f[18]) { sid = hexv(f[18][0]); if (sid < 0 || f[18][1]) return GPS_E_FIELD; }     /* NMEA 4.10 system id */
    if (group == GSYS_N) {
        static const uint8_t bysid[7] = { GSYS_N, GSYS_GPS, GSYS_GLO, GSYS_GAL, GSYS_BDS, GSYS_QZS, GSYS_NAV };
        if (sid >= 1 && sid <= 6) group = bysid[sid];
        else if (n) group = prn_sys(GSYS_N, prn[0]);    /* before 4.10: one GNGSA per system, told apart by the number range */
    }
    gps.fix_mode = (uint8_t)mode; gps.pdop = pd; gps.hdop = hd; gps.vdop = vd;
    if (mode == 1 && !n) { gps.n_used = 0; return GPS_T_GSA; }
    if (group == GSYS_N) return GPS_T_GSA;              /* combined talker, no satellites, no id: nothing to replace */
    {   /* replace this group's entries */
        int k = 0;
        for (int i = 0; i < gps.n_used; i++) if (gps.used[i].group != group) gps.used[k++] = gps.used[i];
        for (int i = 0; i < n && k < GPS_MAX_USED; i++) {
            gps.used[k].prn = (uint16_t)prn[i]; gps.used[k].group = (uint8_t)group;
            gps.used[k].sys = (uint8_t)prn_sys(group, prn[i]); k++;      /* as the GSV entries: SBAS / QZSS numbers inside a GPS sentence */
        }
        gps.n_used = (uint8_t)k;
    }
    return GPS_T_GSA;
}

/* GSV: a cycle (messages 1..total of one talker) is collected and replaces that talker's satellites when complete */
#define STAGE 36
static struct gps_sat stage[STAGE];
static int s_gsv(char **f, int nf, int tsys)
{
    int32_t tot, no, cnt; int group = tsys == GSYS_N ? GSYS_GPS : tsys, nt;
    struct gps_sat tmp[4];
    if (nf < 4) return GPS_E_MALFORMED;
    tot = f_uint(f[1]); no = f_uint(f[2]); cnt = f_uint(f[3]);
    if (tot < 1 || tot > 9 || no < 1 || no > tot || cnt < 0) return GPS_E_FIELD;
    nt = (nf - 4) / 4; if (nt > 4) nt = 4;              /* (nf - 4) % 4 == 1: trailing signal id of NMEA 4.10, not used */
    for (int i = 0; i < nt; i++) {
        char **q = f + 4 + 4 * i; int32_t p = f_uint(q[0]), el = -1, az = GPS_NONE16, sn = 255;
        if (p <= 0 || p > 999) { if (!*q[0]) { tmp[i].prn = 0; continue; } return GPS_E_FIELD; }
        if (*q[1] && ((el = f_uint(q[1])) < 0 || el > 90)) return GPS_E_FIELD;
        if (*q[2] && ((az = f_uint(q[2])) < 0 || az > 359)) { if (az != 360) return GPS_E_FIELD; az = 0; }
        if (*q[3] && ((sn = f_uint(q[3])) < 0 || sn > 99)) return GPS_E_FIELD;
        tmp[i].prn = (uint16_t)p; tmp[i].el = (int8_t)el; tmp[i].az = (uint16_t)az; tmp[i].snr = (uint8_t)sn;
        tmp[i].group = (uint8_t)group; tmp[i].sys = (uint8_t)prn_sys(group, p);
    }
    if (no == 1) { st_n = 0; st_group = (uint8_t)group; st_next = 1; }
    if (st_group != group || st_next != no) { st_group = 0xFF; return GPS_T_GSV; }     /* a message of the cycle was lost: wait for the next cycle */
    for (int i = 0; i < nt; i++) if (tmp[i].prn && st_n < STAGE) stage[st_n++] = tmp[i];
    st_next++;
    if (no == tot) {
        int k = 0;
        for (int i = 0; i < gps.n_sat; i++) if (gps.sat[i].group != group) gps.sat[k++] = gps.sat[i];
        for (int i = 0; i < st_n && k < GPS_MAX_SATS; i++) gps.sat[k++] = stage[i];
        gps.n_sat = (uint8_t)k; st_group = 0xFF;
    }
    return GPS_T_GSV;
}

static int s_vtg(char **f, int nf, uint32_t now)
{
    int32_t co = 0, kn = 0, kmh = 0; int hc = 0, hk = 0, hm = 0;
    if (nf < 9) return GPS_E_MALFORMED;
    if (*f[1]) { if (f_fixed(f[1], 2, &co) || co < 0 || co > 36000) return GPS_E_FIELD; hc = 1; }
    if (*f[5]) { if (f_fixed(f[5], 2, &kn) || kn < 0) return GPS_E_FIELD; hk = 1; }
    if (*f[7]) { if (f_fixed(f[7], 2, &kmh) || kmh < 0) return GPS_E_FIELD; hm = 1; }
    if (hc) gps.course_cdeg = (uint32_t)co;
    if (hk) { gps.speed_ckn = (uint32_t)kn; gps.sog_valid = 1; }
    if (hm) { gps.speed_ckmh = (uint32_t)kmh; gps.t_vtg_ms = now ? now : 1; }
    else if (hk) gps.speed_ckmh = (uint32_t)kn * 463u / 250u;
    return GPS_T_VTG;
}

static int s_zda(char **f, int nf, uint32_t now)
{
    struct tod t; int32_t d, m, y;
    if (nf < 5) return GPS_E_MALFORMED;
    if (get_tod(f[1], &t)) return GPS_E_FIELD;
    if (!*f[2] && !*f[3] && !*f[4]) { put_tod(&t, now); return GPS_T_ZDA; }
    d = f_uint(f[2]); m = f_uint(f[3]); y = f_uint(f[4]);
    if (d < 0 || m < 0 || y < 0 || !date_ok(y, m, d)) return GPS_E_FIELD;
    put_tod(&t, now);
    gps.year = (uint16_t)y; gps.mon = (uint8_t)m; gps.day = (uint8_t)d; gps.have_date = 1; gps.date_src = 'Z';
    return GPS_T_ZDA;
}

static int s_gll(char **f, int nf, uint32_t now)
{
    struct tod t; int32_t la, lo; int hp;
    if (nf < 7) return GPS_E_MALFORMED;
    if (get_pos(f + 1, &la, &lo, &hp) || get_tod(f[5], &t)) return GPS_E_FIELD;
    if (f[6][0] != 'A' && f[6][0] != 'V') return GPS_E_FIELD;
    put_tod(&t, now);                                   /* position: GGA and RMC carry it with more detail */
    return GPS_T_GLL;
}

int gps_nmea_line(const char *line, uint32_t now)
{
    static char buf[GPS_LINE_MAX + 1];
    char *f[NF]; int n = (int)strlen(line), star = -1, nf = 0, r, h1, h2; uint8_t x = 0;
    if (n > GPS_LINE_MAX) { gps.n_malformed++; return GPS_E_LONG; }
    if (line[0] != '$') return GPS_E_NOTNMEA;
    for (int i = 1; i < n; i++) { if (line[i] == '*') { star = i; break; } x ^= (uint8_t)line[i]; }
    for (int i = 1; i <= 5; i++) {
        char c = i < n ? line[i] : 0;
        if (!((c >= 'A' && c <= 'Z') || isdig(c))) { gps.n_malformed++; return GPS_E_MALFORMED; }
    }
    if (n > 6 && line[6] != ',' && line[6] != '*') { gps.n_malformed++; return GPS_E_MALFORMED; }
    if (n == 6) { gps.n_malformed++; return GPS_E_MALFORMED; }
    if (star < 0 || star + 3 != n || (h1 = hexv(line[star + 1])) < 0 || (h2 = hexv(line[star + 2])) < 0 || (h1 << 4 | h2) != x) { gps.n_cksum++; return GPS_E_CKSUM; }
    memcpy(buf, line + 1, (size_t)(star - 1)); buf[star - 1] = 0;
    f[nf++] = buf;
    for (char *p = buf; *p; p++) if (*p == ',') { *p = 0; if (nf < NF) f[nf++] = p + 1; else { gps.n_malformed++; return GPS_E_MALFORMED; } }
    {
        const char *a = f[0] + 2; int ts = talker_sys(f[0]);
        if (a[0] == 'G' && a[1] == 'G' && a[2] == 'A') r = s_gga(f, nf, now);
        else if (a[0] == 'R' && a[1] == 'M' && a[2] == 'C') r = s_rmc(f, nf, now);
        else if (a[0] == 'G' && a[1] == 'S' && a[2] == 'A') r = s_gsa(f, nf, ts);
        else if (a[0] == 'G' && a[1] == 'S' && a[2] == 'V') r = s_gsv(f, nf, ts);
        else if (a[0] == 'V' && a[1] == 'T' && a[2] == 'G') r = s_vtg(f, nf, now);
        else if (a[0] == 'Z' && a[1] == 'D' && a[2] == 'A') r = s_zda(f, nf, now);
        else if (a[0] == 'G' && a[1] == 'L' && a[2] == 'L') r = s_gll(f, nf, now);
        else r = GPS_T_OTHER;
    }
    if (r < 0) { gps.n_malformed++; return r; }
    gps.n_ok++; gps.n_type[r]++; gps.t_any_ms = now;
    return r;
}

const char *gps_nmea_result(int r)
{
    static const char *const t[8] = { "ok GGA", "ok RMC", "ok GSA", "ok GSV", "ok VTG", "ok ZDA", "ok GLL", "ok other (checksum good, type not used)" };
    switch (r) {
    case GPS_E_NOTNMEA: return "rejected (not NMEA: no $ at the start)";
    case GPS_E_CKSUM: return "rejected (checksum missing or wrong)";
    case GPS_E_LONG: return "rejected (too long)";
    case GPS_E_MALFORMED: return "rejected (malformed: address or number of fields)";
    case GPS_E_FIELD: return "rejected (a field is not plausible)";
    }
    return (r >= 0 && r < 8) ? t[r] : "?";
}

/* ---- built-in vectors (tests gpsparse / gpsloc: run on the radio as well, no hardware needed) ---- */
static int feed_ck(const char *body)                    /* adds $ and the checksum */
{
    char b[GPS_LINE_MAX + 8]; uint8_t x = 0; int n = 0;
    b[n++] = '$';
    for (; *body && n < GPS_LINE_MAX; body++) { b[n++] = *body; x ^= (uint8_t)*body; }
    snprintf_(b + n, 8, "*%02x", x);
    return gps_nmea_line(b, ms_now());
}
int gps_selftest_parse(char *msg, int cap)
{
    static const char *const v[] = {
        "GNGGA,101112.00,4808.8000,N,01136.5000,E,1,14,0.7,519.0,M,46.0,M,,",
        "GNRMC,101112.00,A,4808.8000,N,01136.5000,E,7.5,10.0,150726,,,A,V",
        "GNRMC,101113.00,A,4808.8000,N,01136.5000,E,7.5,10.0,150726,,,A,V",
        "GNGSA,A,3,02,05,07,,,,,,,,,,1.2,0.7,1.0,1", "GNGSA,A,3,65,66,,,,,,,,,,,1.2,0.7,1.0,2",
        "GPGSV,2,1,05,02,15,000,32,05,22,037,37,07,29,074,42,09,36,111,32", "GPGSV,2,2,05,13,43,148,",
        "GLGSV,1,1,02,65,40,100,30,66,50,120,35", "GNVTG,10.0,T,,M,7.5,N,13.9,K,A", "GNZDA,101113.00,15,07,2026,00,00" };
    static struct gps_state keep;
    int n = 0, r, used = 0; char loc[9];
    keep = gps;                                         /* the live state comes back at the end */
    gps_nmea_reset();
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++, n++)
        if ((r = feed_ck(v[i])) < 0) { snprintf_(msg, cap, "vector %u refused: %s", i, gps_nmea_result(r)); gps = keep; st_group = 0xFF; return -1; }
    for (int i = 0; i < gps.n_sat; i++) used += gps_sat_used(&gps.sat[i]);
    gps_locator(gps.lat_e7, gps.lon_e7, loc);
    r = 0;
    if (gps.lat_e7 != 481466666 || gps.lon_e7 != 116083333 || !gps.pos_valid) r = 1;
    else if (gps.alt_dm != 5190 || gps.geoid_dm != 460 || gps.quality != 1 || gps.used_gga != 14) r = 2;
    else if (gps.fix_mode != 3 || gps.pdop != 120 || gps.hdop != 70 || gps.vdop != 100) r = 3;
    else if (gps.n_sat != 7 || used != 5 || gps.sat[4].snr != 255 || gps.sat[5].sys != GSYS_GLO) r = 4;
    else if (gps.speed_ckn != 750 || gps.speed_ckmh != 1390 || gps.course_cdeg != 1000) r = 5;
    else if (gps.year != 2026 || gps.mon != 7 || gps.day != 15 || gps.hh != 10 || gps.mm != 11 || gps.ss != 13) r = 6;
    else if (gps_time_invalid(ms_now()) || gps.streak != 2) r = 7;
    else if (!streq(loc, "JN58TD25")) r = 8;
    else if (gps_nmea_line("$GPGGA,101112.00,4808.8000,N,01136.5000,E,1,14,0.7,519.0,M,46.0,M,,*00", 0) != GPS_E_CKSUM) r = 9;
    else if (gps_nmea_line("$GPGGA,101112.00,4808.8000,N,01136.5000,E,1,14,0.7,519.0,M,46.0,M,,", 0) != GPS_E_CKSUM) r = 10;
    else if (feed_ck("GPRMC,101112.00,A,4861.0000,N,01136.5000,E,7.5,10.0,150726,,,A") != GPS_E_FIELD || gps.lat_e7 != 481466666) r = 11;
    else if (feed_ck("GPZDA,101113.00,30,02,2026,00,00") != GPS_E_FIELD || gps_epoch(2026, 7, 15, 10, 11, 13) != 837425473u) r = 12;
    n += 4;
    gps = keep; st_group = 0xFF;
    if (r) { snprintf_(msg, cap, "check %d failed after the vectors (parser state differs from the expected values)", r); return -1; }
    snprintf_(msg, cap, "%d sentences: position, altitude, DOP, 7 satellites / 5 used, speed, UTC, time rule, 4 refusals", n);
    return 0;
}
int gps_selftest_loc(char *msg, int cap)
{
    static const struct { int32_t la, lo; const char *loc; } v[] = {
        { 522297000, 210122000, "KO02MF" }, { 481466600, 116083300, "JN58TD" }, { -349100000, -562116600, "GF15VC" }, { 389200000, -770650000, "FM18LW" },
        { -412833300, 1747450000, "RE78IR" }, { 0, 0, "JJ00AA" }, { -900000000, -1800000000, "AA00AA" }, { 900000000, 1800000000, "RR99XX" }, { -100, -100, "II99XX" } };
    char loc[9]; int y, mo, d, h, mi, s, wd;
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++) {
        gps_locator(v[i].la, v[i].lo, loc);
        if (memcmp(loc, v[i].loc, 6)) { snprintf_(msg, cap, "vector %u: %s, expected %s", i, loc, v[i].loc); return -1; }
    }
    gps_civil(gps_epoch(2025, 12, 31, 23, 59, 59) + 1u, &y, &mo, &d, &h, &mi, &s, &wd);
    if (y != 2026 || mo != 1 || d != 1 || h || mi || s || wd != 4) { snprintf_(msg, cap, "calendar: 2025-12-31 23:59:59 + 1 s = %d-%d-%d wd %d", y, mo, d, wd); return -1; }
    gps_civil(gps_epoch(2028, 2, 29, 12, 0, 0), &y, &mo, &d, &h, &mi, &s, &wd);
    if (y != 2028 || mo != 2 || d != 29 || wd != 2) { snprintf_(msg, cap, "calendar: 2028-02-29 = %d-%d-%d wd %d", y, mo, d, wd); return -1; }
    snprintf_(msg, cap, "%u locator vectors (6 characters checked, 8 computed), calendar over a year end and a leap day", (unsigned)(sizeof v / sizeof v[0]));
    return 0;
}
