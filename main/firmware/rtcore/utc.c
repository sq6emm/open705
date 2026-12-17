/* open705 product firmware - UTC for the application (docs/M3_PLAN.md WP2, owner: agent M3-B). GPL-3.
 *
 * The base lives in api.c (api_utc_base {unix_s, ms, source, quality, at_ms}); api_utc_get() extrapolates it with the RT-core's ms
 * clock. Sources, best last wins until the next one:
 *   RTC      the RX8130 on RIIC1 (0x32), READ ONLY through main/drivers/i2c.c (i2c_read; i2c_write would refuse the charger anyway and is never
 *            called here). The RTC counts whole seconds and may hold local time (stock keeps local time, main/diag/m_gps.c cfg_tz): UTC =
 *            RTC - utc_off minutes (setting utc_off, RAM only, default 0). Seeded at the SECONDS EDGE: after confirm() the time
 *            registers are read every 5 ms until the seconds register changes; that instant is .000 (+-3 ms + one I2C read). Quality 10.
 *            Re-seeded every hour while the RTC is the source (the ms clock and the RTC crystal drift apart), and at a utc_off change.
 *   MANUAL / DECODES   TIME_SET (quality 50 / 80); the RTC never overrides them.
 * 1 Hz: the base is moved to "now" (unix_s / ms re-computed, at_ms = now) so the extrapolation interval stays short. Nothing is
 * read from the I2C bus before confirm() (test_fw_boot common: no RIIC access before it), nothing is ever written to it. */
#include "rt.h"
#include "api.h"
#include "i2c.h"

#define RTC_ADDR   0x32u
#define UNIX_2000  946684800u
#define SEED_STEP  5u                               /* ms between reads while looking for the seconds edge */
#define SEED_MAX   2500u                            /* ms from the first read: no seconds edge seen closely (5 ms) = the RTC does not count */
#define RESEED_MS  3600000u

static struct {
    int16_t off_min;                                /* minutes the RTC is ahead of UTC */
    uint8_t seeding, seeded, have_first, sec0, fail_said;
    uint32_t t_seed0, t_last_read, t_edge, t_1hz, reads, fails, seeds, rtc_unix;
    int last_err;
} U;

/* ---- calendar (days since 1970-01-01, proleptic Gregorian; H. Hinnant's days_from_civil) */
static int32_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static void civil(uint32_t unix_s, int *y, int *mo, int *d, int *h, int *mi, int *s)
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

void utc_init(void) { api_utc_base.source = O705_UTC_NONE; memset(&U, 0, sizeof U); }
int utc_set(const struct o705_time *t)
{
    if (t->ms > 999u || (t->source != O705_UTC_MANUAL && t->source != O705_UTC_DECODES)) return O705_EINVAL;
    base_set(t->unix_s, t->ms, ms_now(), t->source, t->source == O705_UTC_MANUAL ? 50u : 80u);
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
int utc_console(const char *args, char *o, int cap)
{
    struct o705_utc u; int n = 0, y, mo, d, h, mi, s;
    static const char *const src[] = { "none", "RTC", "manual", "decodes", "GPS" };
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
    } else if (*args) return snprintf_(o, cap, "utc: usage: utc | utc off <min> | utc rtc (seed again from the RTC) | utc set <unix s>");
    if (!api_utc_get(&u)) n += snprintf_(o + n, cap - n, "utc: unknown");
    else {
        civil(u.unix_s, &y, &mo, &d, &h, &mi, &s);
        n += snprintf_(o + n, cap - n, "utc: %04d-%02d-%02d %02d:%02d:%02d.%03u UTC (unix %u), source %s quality %u", y, mo, d, h, mi, s, u.ms, u.unix_s,
                       u.source < 5 ? src[u.source] : "?", u.quality);
    }
    n += snprintf_(o + n, cap - n, "\nutc: RTC (RX8130, RIIC1 0x32, read only): %s", U.seeding ? "seeding (waiting for the seconds edge)" : U.seeded ? "seeded" : U.fail_said ? "not usable" : "not read yet");
    if (U.seeded) {
        civil(U.rtc_unix, &y, &mo, &d, &h, &mi, &s);
        n += snprintf_(o + n, cap - n, ", last edge %04d-%02d-%02d %02d:%02d:%02d RTC time %u ms ago", y, mo, d, h, mi, s, ms_now() - U.t_edge);
    }
    n += snprintf_(o + n, cap - n, ", offset %d min (utc_off), %u reads %u failed%s%s, %u seeds", U.off_min, U.reads, U.fails,
                   U.fails ? ", last: " : "", U.fails ? (U.last_err == -100 ? "not a valid BCD time" : i2c_err(U.last_err)) : "", U.seeds);
    return n;
}
