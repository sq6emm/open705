/* open705 - time module, part 1: NTP packet layer (RFC 4330 SNTP v4 client rules), timestamp and offset arithmetic,
 * built-in vectors. No hardware access, no network: this is what the automatic run tests (`ntpself`).
 *
 * Packet (48 bytes, big-endian): LI/VN/Mode, Stratum, Poll, Precision, Root Delay (16.16 s), Root Dispersion (16.16 s),
 * Reference ID, Reference / Origin / Receive / Transmit timestamps (32.32 s since 1900-01-01, era 0).
 * Era: the seconds wrap on 2036-02-07 06:28:16 UTC. RFC 4330 section 3: a timestamp with the top bit clear is
 * taken as era 1 (2036..2104), with the top bit set as era 0 (1968..2036). */
#include "diag.h"
#include "m_ntp.h"
#include "m_gps.h"

#define NTP_1970 2208988800u

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

int64_t ntp_ts_us(const uint8_t *p)
{
    uint32_t sec = be32(p), frac = be32(p + 4);
    int64_t s = (int64_t)sec - (int64_t)NTP_1970;
    if (!(sec & 0x80000000u)) s += (int64_t)1 << 32;
    return s * 1000000 + (int64_t)(((uint64_t)frac * 1000000u) >> 32);
}

void ntp_request(uint8_t pkt[48], const uint8_t xmt[8])
{
    memset(pkt, 0, 48);
    pkt[0] = 0x23;                              /* LI 0, VN 4, mode 3 (client) */
    memcpy(pkt + 40, xmt, 8);                   /* the server copies this into the origin field of its answer */
}

static uint32_t short_us(const uint8_t *p)      /* 16.16 seconds -> us, saturated */
{
    uint64_t v = ((uint64_t)be32(p) * 1000000u) >> 16;
    return v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)v;
}

int ntp_check(const uint8_t *p, int n, const uint8_t xmt[8], struct ntp_reply *r)
{
    static const uint8_t zero[8];
    memset(r, 0, sizeof *r);
    if (n < 48) return NTP_E_SHORT;
    r->li = p[0] >> 6; r->vn = (p[0] >> 3) & 7; r->mode = p[0] & 7;
    r->stratum = p[1]; r->poll = (int8_t)p[2]; r->precision = (int8_t)p[3];
    r->root_delay_us = short_us(p + 4); r->root_disp_us = short_us(p + 8);
    memcpy(r->refid, p + 12, 4);
    if (r->mode != 4) return NTP_E_MODE;
    if (r->vn == 0) return NTP_E_VERSION;
    if (memcmp(p + 24, xmt, 8)) return NTP_E_ORIGIN;            /* not the answer to this request (old, duplicate or forged) */
    if (!memcmp(p + 40, zero, 8)) return NTP_E_ZERO;
    if (r->stratum == 0) return NTP_E_KOD;                      /* kiss-o'-death: the code is in refid; no retry */
    if (r->li == 3) return NTP_E_UNSYNC;
    if (r->stratum > 15) return NTP_E_STRATUM;
    r->rx_us = ntp_ts_us(p + 32); r->tx_us = ntp_ts_us(p + 40);
    return 0;
}

/* offset = ((T2 - T1) + (T3 - T4)) / 2, delay = (T4 - T1) - (T3 - T2); T1, T4 local clock, T2, T3 server clock */
void ntp_offset_delay(int64_t t1, int64_t t2, int64_t t3, int64_t t4, int64_t *offset, int64_t *delay)
{
    int64_t d = (t4 - t1) - (t3 - t2);
    *offset = ((t2 - t1) + (t3 - t4)) / 2;
    *delay = d < 0 ? 0 : d;
}

int ntp_fmt_s(char *b, int cap, int64_t us)
{
    int neg = us < 0;
    uint64_t ms = (uint64_t)(neg ? -us : us);
    ms = (ms + 500u) / 1000u;
    return snprintf_(b, cap, "%s%u.%03u s", neg ? "-" : "+", (uint32_t)(ms / 1000u), (uint32_t)(ms % 1000u));
}
int ntp_fmt_date(char *b, int cap, int64_t unix_s)
{
    int y, mo, d, h, mi, s, wd;
    if (unix_s < NTP_UNIX_2000 || unix_s - NTP_UNIX_2000 > 0xFFFFFFFFll) return snprintf_(b, cap, "(outside 2000..2136)");
    gps_civil((uint32_t)(unix_s - NTP_UNIX_2000), &y, &mo, &d, &h, &mi, &s, &wd);
    return snprintf_(b, cap, "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, s);
}
uint32_t ntp_isqrt(uint64_t v)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit) { if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1; bit >>= 2; }
    return (uint32_t)r;
}

/* ---- built-in vectors ---- */
static void put_ts(uint8_t *p, uint32_t sec, uint32_t frac)
{
    p[0] = (uint8_t)(sec >> 24); p[1] = (uint8_t)(sec >> 16); p[2] = (uint8_t)(sec >> 8); p[3] = (uint8_t)sec;
    p[4] = (uint8_t)(frac >> 24); p[5] = (uint8_t)(frac >> 16); p[6] = (uint8_t)(frac >> 8); p[7] = (uint8_t)frac;
}
int ntp_selftest(char *msg, int cap)
{
    static const uint8_t xmt[8] = { 0x70, 0x5A, 1, 2, 3, 4, 5, 6 };
    static const struct { uint32_t sec, frac; int64_t us; } tv[] = {
        { 0x83AA7E80u, 0,           0 },                                /* 1970-01-01 00:00:00 */
        { 0xEDDA67C0u, 0x80000000u, 1781524800ll * 1000000 + 500000 },  /* 2026-06-15 12:00:00.5 */
        { 0xFFFFFFFFu, 0xFFFFFFFFu, 2085978495ll * 1000000 + 999999 },  /* last second of era 0: 2036-02-07 06:28:15.99.. */
        { 0x00000000u, 0,           2085978496ll * 1000000 },           /* first second of era 1 */
        { 0x00000005u, 0x40000000u, 2085978501ll * 1000000 + 250000 },
        { 0x7FFFFFFFu, 0,           (2085978496ll + 0x7FFFFFFFll) * 1000000 },   /* 2104: the end of what the rule covers */
        { 0x80000000u, 0,           (int64_t)0x80000000ll * 1000000 - 2208988800ll * 1000000 },  /* 1968: era 0 again */
    };
    uint8_t p[48], q[48], b[8];
    struct ntp_reply r;
    int64_t off, del;
    char t[24];
    int n = 0, e;
#define VFAIL(...) do { snprintf_(msg, cap, __VA_ARGS__); return 1; } while (0)
    /* request */
    ntp_request(p, xmt);
    if (p[0] != 0x23 || memcmp(p + 40, xmt, 8)) VFAIL("request header %02x", p[0]);
    for (int i = 1; i < 40; i++) if (p[i]) VFAIL("request byte %d not zero", i);
    n++;
    /* timestamps and eras */
    for (unsigned i = 0; i < sizeof tv / sizeof tv[0]; i++, n++) {
        put_ts(b, tv[i].sec, tv[i].frac);
        if (ntp_ts_us(b) != tv[i].us) VFAIL("timestamp vector %u (seconds %08x)", i, tv[i].sec);
    }
    ntp_fmt_date(t, sizeof t, 2085978496ll);
    if (strcmp(t, "2036-02-07 06:28:16")) VFAIL("era roll-over date: %s", t);
    n++;
    /* offset and delay: clock 100 ms behind, 30 ms out, 0.2 ms in the server, 10 ms back */
    ntp_offset_delay(0, 130000, 130200, 40200, &off, &del);
    if (off != 110000 || del != 40000) VFAIL("offset/delay vector 1: %d %d", (int)off, (int)del);
    /* the same across the era roll-over, clock 2 s ahead */
    { int64_t base = 2085978495ll * 1000000 + 900000;
      ntp_offset_delay(base + 2000000, base + 20000, base + 20100, base + 2040100, &off, &del);
      if (off != -2000000 || del != 40000) VFAIL("offset/delay vector 2: %d %d", (int)off, (int)del); }
    ntp_offset_delay(1000, 500, 600, 1050, &off, &del);          /* server processing longer than the round trip: delay never negative */
    if (del != 0) VFAIL("negative delay not clamped");
    n += 3;
    ntp_fmt_s(t, sizeof t, -1234567); if (strcmp(t, "-1.235 s")) VFAIL("format: %s", t);
    ntp_fmt_s(t, sizeof t, 14342400012000ll); if (strcmp(t, "+14342400.012 s")) VFAIL("format: %s", t);
    if (ntp_isqrt(1000000) != 1000 || ntp_isqrt(0) != 0 || ntp_isqrt(99) != 9) VFAIL("isqrt");
    n += 3;
    /* answers */
    memset(q, 0, sizeof q);
    q[0] = 0x24; q[1] = 2; q[2] = 6; q[3] = 0xEC; q[6] = 0x02; q[7] = 0x80; q[10] = 0x01; q[11] = 0x40;    /* root delay 2.5/256 s, dispersion 1.25/256 s */
    memcpy(q + 12, "GPS", 4);
    memcpy(q + 24, xmt, 8);
    put_ts(q + 32, 0xEDDA67C0u, 0); put_ts(q + 40, 0xEDDA67C0u, 0x00418937u);       /* + 1 ms */
    e = ntp_check(q, 48, xmt, &r);
    if (e || r.stratum != 2 || r.mode != 4 || r.vn != 4 || r.li || (r.tx_us - r.rx_us) / 2 != 499 || r.root_delay_us != 9765 || r.root_disp_us != 4882 || r.rx_us != 1781524800ll * 1000000)
        VFAIL("good answer: %d stratum %u delay %u disp %u", e, r.stratum, r.root_delay_us, r.root_disp_us);
    n++;
#define CASE(setup, want, name) do { memcpy(p, q, 48); setup; e = ntp_check(p, 48, xmt, &r); if (e != (want)) VFAIL("%s: %d", name, e); n++; } while (0)
    if (ntp_check(q, 47, xmt, &r) != NTP_E_SHORT) VFAIL("short answer accepted");
    n++;
    CASE(p[0] = 0x25, NTP_E_MODE, "mode 5");
    CASE(p[0] = 0x23, NTP_E_MODE, "mode 3");
    CASE(p[0] = 0x04, NTP_E_VERSION, "version 0");
    CASE(p[31] ^= 1, NTP_E_ORIGIN, "origin differs in one bit");
    CASE(memset(p + 24, 0, 8), NTP_E_ORIGIN, "origin zero");
    CASE(memset(p + 40, 0, 8), NTP_E_ZERO, "transmit zero");
    CASE((p[1] = 0, memcpy(p + 12, "RATE", 4)), NTP_E_KOD, "kiss-o'-death");
    CASE(p[0] = 0xE4, NTP_E_UNSYNC, "leap indicator 3");
    CASE(p[1] = 16, NTP_E_STRATUM, "stratum 16");
    CASE((p[0] = 0x1C, p[1] = 15), 0, "version 3, stratum 15");
    CASE((p[1] = 0, p[31] ^= 1), NTP_E_ORIGIN, "kiss-o'-death with a wrong origin is not believed");
#undef CASE
#undef VFAIL
    snprintf_(msg, cap, "%d vectors ok: request, eras 0/1 (2036 roll-over), offset/delay, answer checks", n);
    return 0;
}
