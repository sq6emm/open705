/* open705 product firmware - UTC for the application (docs/M3_PLAN.md WP2, owner: agent M3-B; 20261218: the time sources, docs/API.md 19). GPL-3.
 *
 * The base lives in api.c (api_utc_base {unix_s, ms, source, quality, at_ms}); api_utc_get() extrapolates it with the RT-core's ms
 * clock. Sources and their quality (0..100):
 *   RTC      10   the RX8130 on RIIC1 (0x32), READ ONLY through main/drivers/i2c.c (i2c_read; i2c_write would refuse the charger anyway
 *                 and is never called here). The RTC counts whole seconds and may hold local time (stock keeps local time,
 *                 main/diag/m_gps.c cfg_tz): UTC = RTC - utc_off minutes (setting utc_off, RAM only, default 0). Seeded at the SECONDS
 *                 EDGE: after confirm() the time registers are read every 5 ms until the seconds register changes; that instant is
 *                 .000 (+-3 ms + one I2C read). Only while the base is unknown or the RTC's: re-seeded every hour then, and at a
 *                 utc_off change.
 *   MANUAL   50   TIME_SET (the operator; always taken)
 *   DECODES  80   TIME_SET from the FT8 decode-dt servo (main/firmware/dg/dg_time.c); only with timesrc auto / rtc
 *   GPS     100   gps_inc.c: the RMC time of a valid fix, held at the first byte of the receiver's sentence burst
 *   NTP     <=90  ntp.c: SNTP over the WLAN station (quality 90, less for a long round trip)
 *   DCF77 / ECZAS   TIME_OFFER from the application's long-wave decoders (dg_lf.c; quality as offered, 85 for a confirmed fix)
 * The selector (key timesrc, MENU > Time > Source):
 *   auto     an offer becomes the base when its quality is >= the effective quality of the base's source; a source that has not
 *            offered for longer than its hold (GPS 10 s, NTP 3 h, DCF77 / e-CzasPL 25 h, the servo 1 h) counts as 30 only, so a
 *            lost GPS fix hands over to NTP, NTP (no WLAN) to the last long-wave fix, all of them in the end to whatever comes.
 *   gps | ntp | dcf77 | eczas   only that source (plus the RTC seed before it ever came, and MANUAL)
 *   rtc      the RTC (and MANUAL / the servo) only
 * Every offer is recorded (age, offset against the clock it met, quality, used or not) for the status keys timegps / timentp /
 * timedcf / timeecz / timestat (MENU > Time) and the console (`utc`, `time`). 1 Hz: the base is moved to "now" (unix_s / ms
 * re-computed, at_ms = now) so the extrapolation interval stays short. Nothing is read from the I2C bus before confirm()
 * (test_fw_boot common: no RIIC access before it), nothing is ever written to it. */
#include "rt.h"
#include "api.h"
#include "i2c.h"
#include "timesrc.h"

#define RTC_ADDR   0x32u
#define UNIX_2000  946684800u
#define UNIX_2025  1735689600u
#define SEED_STEP  5u                               /* ms between reads while looking for the seconds edge */
#define SEED_MAX   2500u                            /* ms from the first read: no seconds edge seen closely (5 ms) = the RTC does not count */
#define RESEED_MS  3600000u
#define STALE_Q    30

static struct {
    int16_t off_min;                                /* minutes the RTC is ahead of UTC */
    uint8_t seeding, seeded, have_first, sec0, fail_said;
    uint32_t t_seed0, t_last_read, t_edge, t_1hz, reads, fails, seeds, rtc_unix;
    int last_err;
} U;

/* per source: the last offer */
static struct usrc {
    uint8_t have, q, used;                          /* used: the last offer became the base */
    uint32_t t;                                     /* ms_now() of the last offer */
    int32_t off_ms;                                 /* offered minus the clock it met (ms; +-2^31 clipped) */
    uint32_t n, n_used;
    char note[32];
} S[O705_UTC_NSRC];
struct utc_cfg utc_cfg;
static const char *const src_names[O705_UTC_NSRC] = { "none", "RTC", "manual", "decodes", "GPS", "NTP", "DCF77", "e-CzasPL" };
const char *utc_src_name(int src) { return src >= 0 && src < O705_UTC_NSRC ? src_names[src] : "?"; }
static const char *const mode_key[TS_NMODE] = { "auto", "gps", "ntp", "dcf77", "eczas", "rtc" };

/* ---- calendar (days since 1970-01-01, proleptic Gregorian; H. Hinnant's days_from_civil) */
static int32_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
void utc_civil(uint32_t unix_s, int *y, int *mo, int *d, int *h, int *mi, int *s)   /* (also rec.c: the file names) */
{
    int32_t z = (int32_t)(unix_s / 86400u) + 719468, era = z / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    uint32_t r = unix_s % 86400u;
    *d = doy - (153 * mp + 2) / 5 + 1; *mo = mp < 10 ? mp + 3 : mp - 9; *y = yoe + era * 400 + (*mo <= 2);
    *h = (int)(r / 3600u); *mi = (int)(r / 60u % 60u); *s = (int)(r % 60u);
}
static int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }

/* the RTC's time registers 10h..16h -> unix seconds as the RTC counts (local or UTC); 0 = read, <0 = I2C error, -100 = not a time */
static int rtc_read(uint32_t *e)
{
    uint8_t t[7]; int r;
    i2c_open(1); r = i2c_read(1, RTC_ADDR, 0x10, 1, t, 7); i2c_close(1);
    U.reads++;
    if (r) { U.fails++; U.last_err = r; return r; }
    t[0] &= 0x7F; t[1] &= 0x7F; t[2] &= 0x3F; t[4] &= 0x3F; t[5] &= 0x1F;
    for (int i = 0; i < 7; i++) if (i != 3 && ((t[i] & 15) > 9 || (t[i] >> 4) > 9)) { U.fails++; U.last_err = -100; return -100; }
    if (unbcd(t[5]) < 1 || unbcd(t[5]) > 12 || unbcd(t[4]) < 1 || unbcd(t[4]) > 31 || unbcd(t[2]) > 23 || unbcd(t[1]) > 59 || unbcd(t[0]) > 59) { U.fails++; U.last_err = -100; return -100; }
    *e = (uint32_t)days_from_civil(2000 + unbcd(t[6]), unbcd(t[5]), unbcd(t[4])) * 86400u + (uint32_t)(unbcd(t[2]) * 3600 + unbcd(t[1]) * 60 + unbcd(t[0]));
    return 0;
}
static void base_set(uint32_t unix_s, uint16_t ms, uint32_t at, uint8_t src, uint8_t q)
{
    api_utc_base.source = O705_UTC_NONE;            /* (invalid while it changes: api_utc_get re-reads) */
    api_utc_base.unix_s = unix_s; api_utc_base.ms = ms; api_utc_base.at_ms = at; api_utc_base.quality = q;
    api_utc_base.source = src;
}
/* the base's UTC at the ms clock `now`, in ms since 1970 (0 = unknown) */
static int64_t base_at(uint32_t now)
{
    if (api_utc_base.source == O705_UTC_NONE) return 0;
    return (int64_t)api_utc_base.unix_s * 1000 + api_utc_base.ms + (int32_t)(now - api_utc_base.at_ms);
}

/* ---- the selector */
static uint32_t hold_ms(int src)
{
    switch (src) {
    case O705_UTC_GPS: return 10000u;
    case O705_UTC_NTP: return 3u * 3600000u;
    case O705_UTC_DCF77: case O705_UTC_ECZAS: return 25u * 3600000u;
    case O705_UTC_DECODES: return 3600000u;
    default: return 0xFFFFFFFFu;                    /* RTC, MANUAL: never stale */
    }
}
static int eff_q(int src, uint32_t now)             /* the quality the base's source still deserves */
{
    if (src == O705_UTC_NONE) return 0;
    if (src == O705_UTC_RTC) return 10;
    if (!S[src].have) return api_utc_base.quality;
    if (now - S[src].t > hold_ms(src)) return STALE_Q < api_utc_base.quality ? STALE_Q : api_utc_base.quality;
    return api_utc_base.quality;
}
static int mode_src(int mode)
{
    switch (mode) {
    case TS_GPS: return O705_UTC_GPS;
    case TS_NTP: return O705_UTC_NTP;
    case TS_DCF77: return O705_UTC_DCF77;
    case TS_ECZAS: return O705_UTC_ECZAS;
    default: return O705_UTC_NONE;
    }
}
static int allowed(int src, int q, uint32_t now)
{
    int cur = api_utc_base.source, m = utc_cfg.mode;
    if (src == O705_UTC_MANUAL) return 1;
    if (src == O705_UTC_DECODES) return (m == TS_AUTO || m == TS_RTC) && q >= eff_q(cur, now);
    if (m == TS_RTC) return 0;
    if (m != TS_AUTO) return src == mode_src(m);
    return src == cur || q >= eff_q(cur, now);
}
int utc_offer(int src, uint32_t unix_s, uint16_t ms, uint32_t at_ms, int quality, const char *note)
{
    uint32_t now = ms_now();
    int64_t t, b;
    struct usrc *x;
    if (src <= O705_UTC_RTC || src >= O705_UTC_NSRC || ms > 999u || unix_s < UNIX_2025 || quality < 1 || quality > 100) return 0;
    x = &S[src];
    t = (int64_t)unix_s * 1000 + ms + (int32_t)(now - at_ms);           /* the offered UTC now */
    b = base_at(now);
    x->have = 1; x->q = (uint8_t)quality; x->t = now; x->n++;
    x->off_ms = !b ? 0 : t - b > 2000000000 ? 2000000000 : t - b < -2000000000 ? -2000000000 : (int32_t)(t - b);
    if (note) snprintf_(x->note, sizeof x->note, "%s", note); else x->note[0] = 0;
    x->used = (uint8_t)allowed(src, quality, now);
    if (!x->used) return 0;
    x->n_used++;
    if (api_utc_base.source != src || x->n_used == 1 || x->off_ms > 500 || x->off_ms < -500)
        log_printf("utc: %s q%d now the time (%s%d ms against %s%s%s)", src_names[src], quality, x->off_ms < 0 ? "-" : "+",
                   x->off_ms < 0 ? -x->off_ms : x->off_ms, src_names[api_utc_base.source], note && note[0] ? ", " : "", note ? note : "");
    base_set((uint32_t)(t / 1000), (uint16_t)(t % 1000), now, (uint8_t)src, (uint8_t)quality);
    return 1;
}

void utc_init(void) { api_utc_base.source = O705_UTC_NONE; memset(&U, 0, sizeof U); memset(S, 0, sizeof S); }
int utc_set(const struct o705_time *t)
{
    uint8_t q;
    if (t->ms > 999u || (t->source != O705_UTC_MANUAL && t->source != O705_UTC_DECODES)) return O705_EINVAL;
    q = t->source == O705_UTC_MANUAL ? 50u : 80u;
    S[t->source].have = 1; S[t->source].q = q; S[t->source].t = ms_now(); S[t->source].n++; S[t->source].note[0] = 0;
    { int64_t b = base_at(ms_now()), v = (int64_t)t->unix_s * 1000 + t->ms; S[t->source].off_ms = !b ? 0 : (int32_t)(v - b > 2000000000 ? 2000000000 : v - b < -2000000000 ? -2000000000 : v - b); }
    S[t->source].used = (uint8_t)allowed(t->source, q, ms_now());
    if (!S[t->source].used) return O705_OK;         /* (recorded; a better source holds the time: the servo's correction is not wanted) */
    S[t->source].n_used++;
    base_set(t->unix_s, t->ms, ms_now(), t->source, q);
    return O705_OK;
}
int utc_offer_msg(const struct o705_time_offer *o)  /* TIME_OFFER (rtcore.c) */
{
    if (o->ms > 999u || (o->source != O705_UTC_DCF77 && o->source != O705_UTC_ECZAS) || o->quality < 1 || o->quality > 100 || o->unix_s < UNIX_2025) return O705_EINVAL;
    utc_offer(o->source, o->unix_s, o->ms, o->at_ms, o->quality, "long wave");
    return O705_OK;
}
static void seed_start(void) { U.seeding = 1; U.have_first = 0; U.t_seed0 = U.t_last_read = ms_now(); }
static void seed_poll(uint32_t now)
{
    uint32_t e, prev = U.t_last_read; int r;
    if (now - U.t_last_read < SEED_STEP && U.have_first) return;
    now = ms_now(); U.t_last_read = now;           /* (the time registers are latched at the read's START: just after this) */
    if ((r = rtc_read(&e)) != 0) {
        U.seeding = 0;
        if (!U.fail_said) { U.fail_said = 1; log_printf("utc: RTC not read (%s): no RTC time", r == -100 ? "not a valid BCD time" : i2c_err(r)); }
        return;
    }
    if (!U.have_first) { U.have_first = 1; U.sec0 = (uint8_t)(e % 60u); U.rtc_unix = e; U.t_seed0 = now; return; }   /* (timed from the first read) */
    if ((uint8_t)(e % 60u) != U.sec0 && now - prev > 3u * SEED_STEP) U.sec0 = (uint8_t)(e % 60u);   /* (the main loop was away: edge not seen closely, wait for the next) */
    if ((uint8_t)(e % 60u) == U.sec0) {
        if (now - U.t_seed0 > SEED_MAX) { U.seeding = 0; log_printf("utc: the RTC's seconds did not change in %u ms: not used", SEED_MAX); }
        return;
    }
    /* the edge: between the previous read and this one; this read is the later bound (taken as .000) */
    U.seeding = 0; U.seeded = 1; U.seeds++; U.rtc_unix = e; U.t_edge = now;
    if (api_utc_base.source == O705_UTC_NONE || api_utc_base.source == O705_UTC_RTC) {
        base_set(e - (uint32_t)((int32_t)U.off_min * 60), 0, now, O705_UTC_RTC, 10u);
        if (U.seeds == 1) log_printf("utc: from the RTC (seconds edge), offset %d min", U.off_min);
    }
}
void utc_poll(void)
{
    uint32_t now = ms_now();
    if (!boot_confirmed()) return;                  /* (no RIIC access before confirm) */
    if (U.seeding) { seed_poll(now); return; }
    if (!U.seeds && !U.fail_said && !U.t_seed0) seed_start();
    else if (U.seeded && api_utc_base.source == O705_UTC_RTC && now - U.t_edge >= RESEED_MS) seed_start();
    if (now - U.t_1hz >= 1000u && api_utc_base.source != O705_UTC_NONE) {   /* 1 Hz: the base moved to now */
        uint32_t el = now - api_utc_base.at_ms, tot = api_utc_base.ms + el;
        U.t_1hz = now;
        base_set(api_utc_base.unix_s + tot / 1000u, (uint16_t)(tot % 1000u), now, api_utc_base.source, api_utc_base.quality);
    }
}
static int parse_i(const char *s, int *v)
{
    int neg = 0, x = 0, n = 0;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9' && n < 6) { x = x * 10 + (*s++ - '0'); n++; }
    if (!n || *s) return -1;
    *v = neg ? -x : x;
    return 0;
}
static void off_changed(int16_t old)
{
    if (api_utc_base.source == O705_UTC_RTC)        /* the same RTC instant, another zone */
        base_set(api_utc_base.unix_s + (uint32_t)((int32_t)old * 60) - (uint32_t)((int32_t)U.off_min * 60), api_utc_base.ms, api_utc_base.at_ms, O705_UTC_RTC, api_utc_base.quality);
}
int utc_setting(const char *kv, int put_, char *out, int cap)
{
    int v; int16_t old;
    if (strncmp(kv, "utc_off", 7) || (kv[7] != '=' && kv[7])) return 0;
    if (!put_) { snprintf_(out, cap, "utc_off=%d", U.off_min); return 1; }
    if (kv[7] != '=' || parse_i(kv + 8, &v) || v < -1440 || v > 1440) return -O705_ERANGE;
    old = U.off_min; U.off_min = (int16_t)v; off_changed(old);
    return 1;
}

/* ---- the settings (docs/API.md 19): timesrc / ntpsrv / gpson stored; timestat / timegps / timentp / timedcf / timeecz live;
 * ntpsync=1 an action */
static int keyis(const char *kv, const char *k, const char **v)
{
    int i = 0;
    while (k[i] && kv[i] == k[i]) i++;
    if (k[i] || kv[i] != '=') return 0;
    *v = kv + i + 1;
    return 1;
}
static int mode_of(const char *v) { for (int i = 0; i < TS_NMODE; i++) if (streq(v, mode_key[i])) return i; return -1; }
static int host_ok(const char *v)                   /* a host name or a dotted address: 1..48 of A-Z a-z 0-9 . - */
{
    int n = 0;
    for (; v[n]; n++) if (!((v[n] >= 'a' && v[n] <= 'z') || (v[n] >= 'A' && v[n] <= 'Z') || (v[n] >= '0' && v[n] <= '9') || v[n] == '.' || v[n] == '-')) return 0;
    return n >= 1 && n <= NTP_SERVER_MAX;
}
int utc_cfg_check(const char *kv)
{
    const char *v;
    if (keyis(kv, "timesrc", &v)) return mode_of(v) >= 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "ntpsrv", &v)) return !v[0] || host_ok(v) ? 1 : -O705_ERANGE;          /* (empty = the default) */
    if (keyis(kv, "gpson", &v)) return (v[0] == '0' || v[0] == '1') && !v[1] ? 1 : -O705_ERANGE;
    if (keyis(kv, "gpssys", &v)) return !v[0] || streq(v, "gps") || streq(v, "gps+glo") || streq(v, "gps+glo+sbas") ? 1 : -O705_ERANGE;   /* 20261220: the @GNS mask */
    if (keyis(kv, "ntpsync", &v)) return streq(v, "1") ? 2 : -O705_ERANGE;
    if (keyis(kv, "timestat", &v) || keyis(kv, "timegps", &v) || keyis(kv, "timentp", &v) || keyis(kv, "timedcf", &v) || keyis(kv, "timeecz", &v))
        return -O705_EDENIED;                       /* (read only) */
    return 0;
}
int utc_cfg_action(const char *kv)
{
    if (!strncmp(kv, "ntpsync=", 8)) {
        if (utc_cfg.mode != TS_AUTO && utc_cfg.mode != TS_NTP) return O705_ESTATE;
        ntp_kick(); return O705_OK;
    }
    return O705_EINVAL;
}
static void ago_text(char *o, int cap, uint32_t ms)
{
    uint32_t s = ms / 1000u;
    if (s < 120u) snprintf_(o, cap, "%u s", s);
    else if (s < 7200u) snprintf_(o, cap, "%u min", s / 60u);
    else snprintf_(o, cap, "%u h", s / 3600u);
}
/* one source's line: "<state>; 12 s ago +3 ms q100 IN USE" */
static int src_text(int src, char *o, int cap)
{
    struct usrc *x = &S[src];
    int n = 0;
    char a[16];
    if (src == O705_UTC_GPS) n = gps_stat(o, cap);
    else if (src == O705_UTC_NTP) n = ntp_stat(o, cap);
    else if (!x->have) n = snprintf_(o, cap, "not received (MENU > Time > Sync)");
    if (x->have && n < cap) {
        uint32_t a_off = (uint32_t)(x->off_ms < 0 ? -x->off_ms : x->off_ms);
        ago_text(a, sizeof a, ms_now() - x->t);
        n += snprintf_(o + n, cap - n, "%s%s ago, ", n ? "; " : "", a);
        if (a_off >= 2000000000u) n += snprintf_(o + n, cap - n, "%s>23 days", x->off_ms < 0 ? "-" : "+");   /* (clipped: the clock it met was far off) */
        else if (a_off < 10000u) n += snprintf_(o + n, cap - n, "%s%u ms", x->off_ms < 0 ? "-" : "+", a_off);
        else n += snprintf_(o + n, cap - n, "%s%u s", x->off_ms < 0 ? "-" : "+", a_off / 1000u);
        n += snprintf_(o + n, cap - n, " q%u%s", x->q, api_utc_base.source == src ? " IN USE" : x->used ? "" : " (not used)");
    }
    return n;
}
static int stat_text(char *o, int cap)              /* timestat: "auto: GPS q100 06:12:33 UTC" */
{
    struct o705_utc u;
    if (!api_utc_get(&u)) return snprintf_(o, cap, "%s: no time yet", mode_key[utc_cfg.mode % TS_NMODE]);
    return snprintf_(o, cap, "%s: %s q%u, %02u:%02u:%02u UTC", mode_key[utc_cfg.mode % TS_NMODE], utc_src_name(u.source), u.quality,
                     u.unix_s / 3600u % 24u, u.unix_s / 60u % 60u, u.unix_s % 60u);
}
int utc_cfg_get(char *kv, int cap)
{
    static const char *const live[5] = { "timestat", "timegps", "timentp", "timedcf", "timeecz" };
    static const uint8_t src[5] = { 0, O705_UTC_GPS, O705_UTC_NTP, O705_UTC_DCF77, O705_UTC_ECZAS };
    for (int i = 0; i < 5; i++) {
        int n;
        if (!streq(kv, live[i])) continue;
        n = snprintf_(kv, cap, "%s=", live[i]);
        if (i) src_text(src[i], kv + n, cap - n); else stat_text(kv + n, cap - n);
        return 1;
    }
    return 0;
}
static const char *value(struct o705_setting *s, const char *k)    /* the stored value of k ("" when none) */
{
    int n = 0;
    memset(s, 0, sizeof *s);
    while (k[n] && n < 31) { s->kv[n] = k[n]; n++; }
    eepcfg_get(s);
    return s->kv + n + 1;
}
void utc_cfg_load(void)
{
    struct utc_cfg *c = &utc_cfg;
    struct o705_setting s;
    const char *v; int m;
    char old[NTP_SERVER_MAX + 1];
    memcpy(old, c->ntp_server, sizeof old);
    c->gen++; c->loaded = 1;
    v = value(&s, "timesrc"); m = mode_of(v); c->mode = (uint8_t)(m >= 0 ? m : TS_AUTO);
    v = value(&s, "gpson"); c->gps_on = streq(v, "1");
    v = value(&s, "gpssys"); c->gns = streq(v, "gps+glo") ? 0x0B : streq(v, "gps+glo+sbas") ? 0x0F : 0x09;   /* 20261220 (M_GPS.md: stock 0x09, | 2 GLONASS, | 4 SBAS) */
    v = value(&s, "ntpsrv"); snprintf_(c->ntp_server, sizeof c->ntp_server, "%s", host_ok(v) ? v : NTP_SERVER_DEFAULT);
    if (!streq(old, c->ntp_server) && old[0]) ntp_kick();
    log_printf("utc: settings: source %s, GPS receiver %s, NTP server %s", mode_key[c->mode], c->gps_on ? "on" : "off", c->ntp_server);
}

/* ---- console: `utc` / `time` */
int utc_console(const char *args, char *o, int cap)
{
    struct o705_utc u; int n = 0, y, mo, d, h, mi, s;
    while (*args == ' ') args++;
    if (!strncmp(args, "off", 3)) {
        char kv[24]; const char *a = args + 3; while (*a == ' ') a++;
        snprintf_(kv, sizeof kv, "utc_off=%s", a);
        if (*a && utc_setting(kv, 1, 0, 0) != 1) return snprintf_(o, cap, "utc: usage: utc off <minutes the RTC is ahead of UTC, -1440..1440>");
    } else if (!strcmp(args, "rtc")) {
        if (api_utc_base.source == O705_UTC_MANUAL || api_utc_base.source == O705_UTC_DECODES) api_utc_base.source = O705_UTC_NONE;
        if (boot_confirmed()) { U.fail_said = 0; seed_start(); }
    } else if (!strncmp(args, "set ", 4)) {
        uint32_t v; struct o705_time t = { 0, 0, O705_UTC_MANUAL, 0 };
        if (parse_u32(args + 4, &v) || v < UNIX_2000) return snprintf_(o, cap, "utc: usage: utc set <unix seconds>");
        t.unix_s = v; utc_set(&t);
    } else if (!strncmp(args, "source ", 7)) {     /* RAM only (MENU > Time > Source stores it) */
        int m = mode_of(args + 7);
        if (m < 0) return snprintf_(o, cap, "utc: usage: utc source auto|gps|ntp|dcf77|eczas|rtc");
        utc_cfg.mode = (uint8_t)m;
    } else if (!strcmp(args, "ntp")) ntp_kick();
    else if (*args && strcmp(args, "status")) return snprintf_(o, cap, "utc: usage: utc [status] | utc off <min> | utc rtc (seed again from the RTC) | utc set <unix s> | utc source <mode> | utc ntp (NTP request now)");
    if (!api_utc_get(&u)) n += snprintf_(o + n, cap - n, "utc: unknown");
    else {
        utc_civil(u.unix_s, &y, &mo, &d, &h, &mi, &s);
        n += snprintf_(o + n, cap - n, "utc: %04d-%02d-%02d %02d:%02d:%02d.%03u UTC (unix %u), source %s quality %u", y, mo, d, h, mi, s, u.ms, u.unix_s,
                       utc_src_name(u.source), u.quality);
    }
    n += snprintf_(o + n, cap - n, "\nutc: selector %s (timesrc), GPS receiver %s (gpson), NTP server %s (ntpsrv)", mode_key[utc_cfg.mode % TS_NMODE],
                   utc_cfg.gps_on ? "on" : "off", utc_cfg.ntp_server[0] ? utc_cfg.ntp_server : NTP_SERVER_DEFAULT);
    n += snprintf_(o + n, cap - n, "\nutc: RTC (RX8130, RIIC1 0x32, read only): %s", U.seeding ? "seeding (waiting for the seconds edge)" : U.seeded ? "seeded" : U.fail_said ? "not usable" : "not read yet");
    if (U.seeded) {
        utc_civil(U.rtc_unix, &y, &mo, &d, &h, &mi, &s);
        n += snprintf_(o + n, cap - n, ", last edge %04d-%02d-%02d %02d:%02d:%02d RTC time %u ms ago", y, mo, d, h, mi, s, ms_now() - U.t_edge);
    }
    n += snprintf_(o + n, cap - n, ", offset %d min (utc_off), %u reads %u failed%s%s, %u seeds", U.off_min, U.reads, U.fails,
                   U.fails ? ", last: " : "", U.fails ? (U.last_err == -100 ? "not a valid BCD time" : i2c_err(U.last_err)) : "", U.seeds);
    for (int k = O705_UTC_MANUAL; k < O705_UTC_NSRC && n < cap; k++) {
        if (k != O705_UTC_GPS && k != O705_UTC_NTP && !S[k].have) continue;
        n += snprintf_(o + n, cap - n, "\nutc: %s: ", src_names[k]);
        n += src_text(k, o + n, cap - n);
        if (S[k].have && n < cap) n += snprintf_(o + n, cap - n, " (%u offers, %u used%s%s)", S[k].n, S[k].n_used, S[k].note[0] ? ", " : "", S[k].note);
    }
    if (n < cap) { n += snprintf_(o + n, cap - n, "\n"); n += gps_describe(o + n, cap - n); }
    if (n < cap) { n += snprintf_(o + n, cap - n, "\n"); n += ntp_describe(o + n, cap - n); }
    return n;
}
