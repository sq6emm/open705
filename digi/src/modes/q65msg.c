/* SPDX-License-Identifier: GPL-3.0-or-later
 * q65msg.c - WSJT-X 77-bit message unpacking with a callsign hash table, see q65msg.h.
 * C port of WSJT-X lib/77bit/packjt77.f90: unpack77 (nrx = 1, no "my call" / "DX call" substitution), unpack28,
 * callok, to_grid4 / to_grid6 / to_grid, unpacktext77, ihashcall, save_hash_call; (C) Joe Taylor K1JT and the WSJT-X
 * development group, GPL-3.0-or-later.  Texts are the ones unpack77 builds (checked against WSJT-X itself:
 * test_q65 "types", vectors from out/digi/q65ref).  Differences: one table of Q65_CALLS_N recent calls instead of
 * WSJT-X's 1000-entry 22-bit list and the direct 10 / 12-bit tables (the most recent call with the hash wins, as
 * there); a message that unpack77 accepts with a blank text (type 3 without exchange, all-zero telemetry) is refused.
 */
#include <string.h>
#include "q65msg.h"

#define NTOKENS  2063592u
#define MAX22    4194304u
#define MAXGRID4 32400u
#define TEXT_MAX 37                 /* WSJT-X's msg is character*37 */

static const char A38[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ/";
static const char A42[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ+-./?";
static const char A37[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char A36[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char A27[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ";

static const char CSEC[86][4] = {
    "AB", "AK", "AL", "AR", "AZ", "BC", "CO", "CT", "DE", "EB", "EMA", "ENY", "EPA", "EWA", "GA", "GH", "IA", "ID",
    "IL", "IN", "KS", "KY", "LA", "LAX", "NS", "MB", "MDC", "ME", "MI", "MN", "MO", "MS", "MT", "NC", "ND", "NE",
    "NFL", "NH", "NL", "NLI", "NM", "NNJ", "NNY", "TER", "NTX", "NV", "OH", "OK", "ONE", "ONN", "ONS", "OR", "ORG",
    "PAC", "PR", "QC", "RI", "SB", "SC", "SCV", "SD", "SDG", "SF", "SFL", "SJV", "SK", "SNJ", "STX", "SV", "TN",
    "UT", "VA", "VI", "VT", "WCF", "WI", "WMA", "WNY", "WPA", "WTX", "WV", "WWA", "WY", "DX", "PE", "NB" };
#define NUSCAN 171
static const char CMULT[65][4] = {                   /* then X01 .. X99 */
    "AL", "AK", "AZ", "AR", "CA", "CO", "CT", "DE", "FL", "GA", "HI", "ID", "IL", "IN", "IA", "KS", "KY", "LA",
    "ME", "MD", "MA", "MI", "MN", "MS", "MO", "MT", "NE", "NV", "NH", "NJ", "NM", "NY", "NC", "ND", "OH", "OK",
    "OR", "PA", "RI", "SC", "SD", "TN", "TX", "UT", "VT", "VA", "WA", "WV", "WI", "WY", "NB", "NS", "QC", "ON",
    "MB", "SK", "AB", "BC", "NWT", "NF", "LB", "NU", "YT", "PEI", "DC" };
static const char CMULT2[7][3] = { "DR", "FR", "GD", "GR", "OV", "ZH", "ZL" };   /* entries 66 .. 72 */

/* ------------------------------------------------------------------------------------------------ helpers */
static uint32_t ubits(const uint8_t *m, int pos, int n)          /* payload bits pos .. pos + n - 1, n <= 32 */
{
    uint32_t v = 0;
    for (int i = pos; i < pos + n; i++) v = (v << 1) | ((uint32_t)(m[i / 6] >> (5 - i % 6)) & 1u);
    return v;
}
static int is_dig(char c) { return c >= '0' && c <= '9'; }
static int is_let(char c) { return c >= 'A' && c <= 'Z'; }
/* the few string functions needed, local: the firmware links no C library (memcpy / memset come from digi_util.c) */
static uint32_t s_strlen(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }
static const char *s_strchr(const char *s, char c) { for (;; s++) { if (*s == c) return s; if (!*s) return 0; } }
static void s_strcpy(char *d, const char *s) { while ((*d++ = *s++) != 0) { } }
static void s_strcat(char *d, const char *s) { s_strcpy(d + s_strlen(d), s); }
static int s_strncmp(const char *a, const char *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) { if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i]; if (!a[i]) return 0; }
    return 0;
}
static uint32_t s_strcspn(const char *s, const char *rej) { uint32_t n = 0; while (s[n] && !s_strchr(rej, s[n])) n++; return n; }

typedef struct { char s[TEXT_MAX + 1]; int n; } sbuf_t;
static void put(sbuf_t *b, const char *s) { while (*s && b->n < TEXT_MAX) b->s[b->n++] = *s++; b->s[b->n] = 0; }
static void putc1(sbuf_t *b, char c) { char t[2] = { c, 0 }; put(b, t); }
static void put_int(sbuf_t *b, uint32_t v, int digits)        /* zero-padded to `digits` */
{
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v || n < digits);
    while (n) putc1(b, t[--n]);
}
/* Fortran i3.2 with the blank of a non-negative value replaced by '+' (the report fields) */
static void put_rpt(sbuf_t *b, int v)
{
    if (v < 0) { putc1(b, '-'); put_int(b, (uint32_t)-v, 2); }
    else if (v < 100) { putc1(b, '+'); put_int(b, (uint32_t)v, 2); }
    else put_int(b, (uint32_t)v, 1);
}
static void trim_copy(char *dst, const char *src, int n)        /* adjustl + trim of n characters */
{
    int a = 0, b = n - 1, k = 0;
    while (a < n && src[a] == ' ') a++;
    while (b >= a && src[b] == ' ') b--;
    for (int i = a; i <= b; i++) dst[k++] = src[i];
    dst[k] = 0;
}

/* --------------------------------------------------------------------------------------------- hash table */
int32_t q65_hash_call(const char *call, int bits)
{
    uint64_t n8 = 0;
    int len = 0;
    if (!call || bits < 1 || bits > 22) return -1;
    while (call[len]) len++;
    if (len > 11) return -1;
    for (int i = 0; i < 11; i++) {                       /* blank-padded to 11 characters */
        char c = i < len ? call[i] : ' ';
        const char *p = s_strchr(A38, c);
        if (!p || !c) return -1;
        n8 = 38u * n8 + (uint64_t)(p - A38);
    }
    return (int32_t)((n8 * 47055833459ull) >> (64 - bits));
}

void q65_calls_init(q65_calls_t *t) { if (t) memset(t, 0, sizeof *t); }

void q65_calls_add(q65_calls_t *t, const char *call)
{
    char c[Q65_CALL_LEN];
    int n = 0;
    if (!t || !call || call[0] == ' ' || !s_strncmp(call, "<...>", 5)) return;
    if (*call == '<') call++;
    while (call[n] && call[n] != '>' && call[n] != ' ' && n < Q65_CALL_LEN - 1) { c[n] = call[n]; n++; }
    if (call[n] && call[n] != '>' && call[n] != ' ') return;            /* longer than 11 characters */
    if (call[n] == ' ') for (int i = n; call[i]; i++) if (call[i] != ' ') return;   /* a blank inside */
    c[n] = 0;
    if (n < 3) return;
    int32_t h = q65_hash_call(c, 22);
    if (h < 0) return;
    uint32_t i = 0;
    while (i < t->n && t->h22[i] != (uint32_t)h) i++;
    if (i == t->n) { if (t->n < Q65_CALLS_N) t->n++; i = t->n - 1u; }  /* new: the oldest drops out when full */
    for (; i > 0; i--) { t->h22[i] = t->h22[i - 1]; memcpy(t->call[i], t->call[i - 1], Q65_CALL_LEN); }
    t->h22[0] = (uint32_t)h;
    memcpy(t->call[0], c, (size_t)n + 1u);
}

/* "<CALL>" of the most recent entry whose 22-bit hash has these top `bits` bits, else "<...>" */
static void lookup(const q65_calls_t *t, uint32_t h, int bits, char *out)
{
    const char *c = "...";
    if (t) for (uint32_t i = 0; i < t->n && i < Q65_CALLS_N; i++) if ((t->h22[i] >> (22 - bits)) == h) { c = t->call[i]; break; }
    int k = 0;
    out[k++] = '<';
    while (*c && k < 12) out[k++] = *c++;
    out[k++] = '>'; out[k] = 0;
}

/* ------------------------------------------------------------------------------------------------- fields */
/* WSJT-X callok: 3+ characters, not Q..., the call-area digit at position 2 or 3, a letter in the prefix, only
 * letters after the digit */
static int callok(const char *w)
{
    int n = (int)s_strlen(w), i0;
    if (n < 3 || w[0] == 'Q') return 0;
    for (i0 = n - 1; i0 >= 0 && !is_dig(w[i0]); i0--) { }
    if (i0 != 1 && i0 != 2) return 0;
    int nlp = 0;
    for (int i = 0; i < i0; i++) nlp += is_let(w[i]);
    if (!nlp) return 0;
    for (int i = i0 + 1; i < n; i++) if (!is_let(w[i])) return 0;
    return 1;
}

/* WSJT-X unpack28: token, hash or standard call -> out (14 bytes).  1 = success. */
static int unpack28(uint32_t n28, const q65_calls_t *t, char *out)
{
    int ok = 1;
    if (n28 < NTOKENS && n28 <= 532443u) {
        if (n28 <= 2u) { s_strcpy(out, n28 == 0 ? "DE" : n28 == 1 ? "QRZ" : "CQ"); return 1; }
        if (n28 <= 1002u) {
            out[0] = 'C'; out[1] = 'Q'; out[2] = '_';
            out[3] = (char)('0' + (n28 - 3u) / 100u); out[4] = (char)('0' + (n28 - 3u) / 10u % 10u); out[5] = (char)('0' + (n28 - 3u) % 10u); out[6] = 0;
            return 1;
        }
        uint32_t n = n28 - 1003u;
        char c4[4] = { A27[n / 19683u], A27[n / 729u % 27u], A27[n / 27u % 27u], A27[n % 27u] };
        s_strcpy(out, "CQ_");
        trim_copy(out + 3, c4, 4);                       /* adjustl; a blank left inside ("CQ_A B") fails */
        if (s_strchr(out + 3, ' ')) { s_strcpy(out, "QU1RK"); return 0; }
        return 1;
    }
    if (n28 < NTOKENS + MAX22) {                         /* 22-bit hash (WSJT-X also lands here for 532444 .. NTOKENS - 1) */
        if (n28 < NTOKENS) { s_strcpy(out, "<...>"); return 1; }
        lookup(t, n28 - NTOKENS, 22, out);
        return 1;
    }
    uint32_t n = n28 - NTOKENS - MAX22;
    char c6[6];
    c6[0] = A37[n / 7085880u]; n %= 7085880u;
    c6[1] = A36[n / 196830u]; n %= 196830u;
    c6[2] = (char)('0' + n / 19683u); n %= 19683u;
    c6[3] = A27[n / 729u]; n %= 729u;
    c6[4] = A27[n / 27u];
    c6[5] = A27[n % 27u];
    trim_copy(out, c6, 6);
    for (int i = 0; out[i]; i++) if (out[i] == ' ') ok = 0;               /* blank inside */
    if (!ok || !callok(out)) { s_strcpy(out, "QU1RK"); return 0; }
    return 1;
}

static int to_grid4(uint32_t n, char *g)
{
    uint32_t j1 = n / 1800u, j2 = n % 1800u / 100u, j3 = n % 100u / 10u, j4 = n % 10u;
    if (j1 > 17u || j2 > 17u) return 0;
    g[0] = (char)('A' + j1); g[1] = (char)('A' + j2); g[2] = (char)('0' + j3); g[3] = (char)('0' + j4); g[4] = 0;
    return 1;
}
static int to_grid6(uint32_t n, char *g)
{
    uint32_t j1 = n / 1036800u, r = n % 1036800u, j2 = r / 57600u; r %= 57600u;
    uint32_t j3 = r / 5760u; r %= 5760u;
    uint32_t j4 = r / 576u; r %= 576u;
    uint32_t j5 = r / 24u, j6 = r % 24u;
    if (j1 > 17u || j2 > 17u) return 0;
    g[0] = (char)('A' + j1); g[1] = (char)('A' + j2); g[2] = (char)('0' + j3); g[3] = (char)('0' + j4);
    g[4] = (char)('A' + j5); g[5] = (char)('A' + j6); g[6] = 0;
    return 1;
}
static int to_grid(uint32_t n, char *g)                  /* 4 or 6 characters (24, 24 = none) */
{
    uint32_t j1 = n / 1125000u, r = n % 1125000u, j2 = r / 62500u; r %= 62500u;
    uint32_t j3 = r / 6250u; r %= 6250u;
    uint32_t j4 = r / 625u; r %= 625u;
    uint32_t j5 = r / 25u, j6 = r % 25u;
    if (j1 > 17u || j2 > 17u) return 0;
    g[0] = (char)('A' + j1); g[1] = (char)('A' + j2); g[2] = (char)('0' + j3); g[3] = (char)('0' + j4); g[4] = 0;
    if (j5 != 24u || j6 != 24u) { g[4] = (char)('A' + j5); g[5] = (char)('A' + j6); g[6] = 0; }
    return 1;
}

/* the 11 characters of a type 4 call (58 bits, base 38), adjustl + trim */
static void c58(const uint8_t *m, char *out)
{
    uint32_t hi = ubits(m, 12, 26), lo = ubits(m, 38, 32);
    char s[11];
    for (int i = 10; i >= 0; i--) {
        uint64_t v = ((uint64_t)hi << 32) | lo, q = v / 38u;
        s[i] = A38[(int)(v - q * 38u)];
        hi = (uint32_t)(q >> 32); lo = (uint32_t)q;
    }
    trim_copy(out, s, 11);
}

static uint32_t wspr_dbm(uint32_t idbm) { return (idbm * 10u + 1u) / 3u; }   /* nint(idbm * 10 / 3.0) */

/* the call of a WSPR-LF type 2 message with its prefix / suffix; 1 = success */
static int wspr_pfx(const char *call, uint32_t npfx, char *out)
{
    char p[4] = { ' ', ' ', ' ', 0 }, q[4];
    if (npfx < 46656u) {
        for (int i = 2; i >= 0; i--) { p[i] = A36[npfx % 36u]; npfx /= 36u; if (!npfx) break; }
        trim_copy(q, p, 3);
        s_strcpy(out, q); s_strcat(out, "/"); s_strcat(out, call);
        return 1;
    }
    npfx -= 46656u;
    if (npfx <= 35u) p[0] = A36[npfx];
    else if (npfx <= 1295u) { p[0] = A36[npfx / 36u]; p[1] = A36[npfx % 36u]; }
    else if (npfx <= 12959u) { p[0] = A36[npfx / 360u]; p[1] = A36[npfx / 10u % 36u]; p[2] = A36[npfx % 10u]; }
    else return 0;
    trim_copy(q, p, 3);
    s_strcpy(out, call); s_strcat(out, "/"); s_strcat(out, q);
    return 1;
}

/* ------------------------------------------------------------------------------------------------ unpack77 */
/* calls: when not 0, receives the complete callsigns of the message (at most 2) for q65_calls_learn */
static int unpack(const uint8_t *m, const q65_calls_t *t, sbuf_t *b, char learn[2][24])
{
    uint32_t i3 = ubits(m, 74, 3), n3 = ubits(m, 71, 3);
    char c1[24] = "", c2[24] = "", c3[24] = "";         /* telemetry: 18 characters; a failed grid conversion leaves a field empty */
    int ok = 1;
    b->n = 0; b->s[0] = 0;
    learn[0][0] = learn[1][0] = 0;
    if (i3 == 0u && n3 == 0u) {                          /* 0.0 free text: 13 characters base 42 */
        uint32_t v[3] = { ubits(m, 0, 7), ubits(m, 7, 32), ubits(m, 39, 32) };
        char s[13];
        for (int i = 12; i >= 0; i--) {
            uint32_t rem = 0;
            for (int q = 0; q < 3; q++) { uint64_t x = ((uint64_t)rem << 32) | v[q]; v[q] = (uint32_t)(x / 42u); rem = (uint32_t)(x % 42u); }
            s[i] = A42[rem];
        }
        trim_copy(c1, s, 13);
        put(b, c1);
    } else if (i3 == 0u && n3 == 1u) {                   /* 0.1 DXpedition: c28 c28 h10 r5 */
        uint32_t na = ubits(m, 0, 28), nb = ubits(m, 28, 28), n10 = ubits(m, 56, 10), n5 = ubits(m, 66, 5);
        if (!unpack28(na, t, c1) || na <= 2u) ok = 0;
        if (!unpack28(nb, t, c2) || nb <= 2u) ok = 0;
        lookup(t, n10, 10, c3);
        put(b, c1); put(b, " RR73; "); put(b, c2); putc1(b, ' '); put(b, c3); putc1(b, ' '); put_rpt(b, 2 * (int)n5 - 30);
        if (na >= NTOKENS + MAX22) s_strcpy(learn[0], c1);
        if (nb >= NTOKENS + MAX22) s_strcpy(learn[1], c2);
    } else if (i3 == 0u && (n3 == 3u || n3 == 4u)) {     /* 0.3 / 0.4 ARRL Field Day: c28 c28 r1 n4 k3 s7 */
        uint32_t na = ubits(m, 0, 28), nb = ubits(m, 28, 28), ir = ubits(m, 56, 1), intx = ubits(m, 57, 4), ncl = ubits(m, 61, 3), isec = ubits(m, 64, 7);
        if (isec > 86u || isec < 1u) { ok = 0; isec = 1u; }
        if (!unpack28(na, t, c1) || na <= 2u) ok = 0;
        if (!unpack28(nb, t, c2) || nb <= 2u) ok = 0;
        uint32_t ntx = intx + 1u + (n3 == 4u ? 16u : 0u);
        put(b, c1); putc1(b, ' '); put(b, c2);
        put(b, ir ? " R " : " ");
        put_int(b, ntx, 1); putc1(b, (char)('A' + ncl)); putc1(b, ' '); put(b, CSEC[isec - 1u]);
        if (na >= NTOKENS + MAX22) s_strcpy(learn[0], c1);
        if (nb >= NTOKENS + MAX22) s_strcpy(learn[1], c2);
    } else if (i3 == 0u && n3 == 5u) {                   /* 0.5 telemetry: 71 bits as 18 hex digits, no leading zeros */
        uint32_t v[3] = { ubits(m, 0, 23), ubits(m, 23, 24), ubits(m, 47, 24) };
        char s[19]; int k = 0;
        for (int q = 0; q < 3; q++) for (int d = 5; d >= 0; d--) s[k++] = "0123456789ABCDEF"[(v[q] >> (4 * d)) & 15u];
        for (k = 0; k < 18 && s[k] == '0'; k++) s[k] = ' ';
        trim_copy(c1, s, 18);
        put(b, c1);
    } else if (i3 == 0u && n3 == 6u) {                   /* 0.6 WSPR-LF types 1 / 2 / 3 */
        uint32_t j48 = ubits(m, 47, 1), j49 = ubits(m, 48, 1), j50 = ubits(m, 49, 1);
        if (j50) {                                       /* type 2: c28 p16 dBm5 */
            uint32_t n28 = ubits(m, 0, 28), npfx = ubits(m, 28, 16), dbm = wspr_dbm(ubits(m, 44, 5));
            if (dbm > 60u) ok = 0;
            if (!unpack28(n28, t, c1)) ok = 0;
            if (!wspr_pfx(c1, npfx, c2)) return -1;
            put(b, c2); putc1(b, ' '); put_int(b, dbm, 1);
            if (ok) s_strcpy(learn[0], c2);
        } else if (!j49) {                               /* type 1: c28 g15 dBm5 */
            uint32_t n28 = ubits(m, 0, 28), ig = ubits(m, 28, 15), dbm = wspr_dbm(ubits(m, 43, 5));
            if (dbm > 60u) ok = 0;
            if (!unpack28(n28, t, c1)) ok = 0;
            if (!to_grid4(ig, c2)) ok = 0;
            put(b, c1); putc1(b, ' '); put(b, c2); putc1(b, ' '); put_int(b, dbm, 1);
            if (ok) s_strcpy(learn[0], c1);
        } else if (!j48) {                               /* type 3: h22 g25 */
            if (!unpack28(ubits(m, 0, 22) + NTOKENS, t, c1)) ok = 0;
            if (!to_grid(ubits(m, 22, 25), c2)) ok = 0;
            put(b, c1); putc1(b, ' '); put(b, c2);
        } else ok = 0;
    } else if (i3 == 0u) {                               /* 0.2, 0.7: not defined */
        ok = 0;
    } else if (i3 == 1u || i3 == 2u) {                   /* standard; type 2 = /P */
        uint32_t na = ubits(m, 0, 28), ipa = ubits(m, 28, 1), nb = ubits(m, 29, 28), ipb = ubits(m, 57, 1), ir = ubits(m, 58, 1), ig = ubits(m, 59, 15);
        if (!unpack28(na, t, c1)) ok = 0;
        if (!unpack28(nb, t, c2)) ok = 0;
        if (!s_strncmp(c1, "CQ_", 3)) c1[2] = ' ';
        const char *sfx = i3 == 1u ? "/R" : "/P";
        /* WSJT-X appends /R or /P to a field of 3+ characters before its first blank (so "QRZ/R", not "CQ 145/R") */
        if (!s_strchr(c1, '<') && s_strcspn(c1, " ") >= 3u && ipa) s_strcat(c1, sfx);
        if (!s_strchr(c2, '<') && s_strcspn(c2, " ") >= 3u && ipb) s_strcat(c2, sfx);
        if (na >= NTOKENS + MAX22) s_strcpy(learn[0], c1);
        if (nb >= NTOKENS + MAX22) s_strcpy(learn[1], c2);
        put(b, c1); putc1(b, ' '); put(b, c2);
        if (ig <= MAXGRID4) {
            if (!to_grid4(ig, c3)) ok = 0;
            put(b, ir ? " R " : " "); put(b, c3);
            if (!s_strncmp(b->s, "CQ ", 3) && ir) ok = 0;
        } else {
            uint32_t irpt = ig - MAXGRID4;
            if (irpt == 2u) put(b, " RRR");
            else if (irpt == 3u) put(b, " RR73");
            else if (irpt == 4u) put(b, " 73");
            else if (irpt >= 5u) {
                int isnr = (int)irpt - 35;
                if (isnr > 50) isnr -= 101;
                put(b, ir ? " R" : " "); put_rpt(b, isnr);
            }
            if (!s_strncmp(b->s, "CQ ", 3) && irpt >= 2u) ok = 0;
        }
    } else if (i3 == 3u) {                               /* ARRL RTTY Roundup: tu1 c28 c28 r1 r3 e13 */
        uint32_t itu = ubits(m, 0, 1), na = ubits(m, 1, 28), nb = ubits(m, 29, 28), ir = ubits(m, 57, 1), irpt = ubits(m, 58, 3), nexch = ubits(m, 61, 13);
        if (!unpack28(na, t, c1)) ok = 0;
        if (!unpack28(nb, t, c2)) ok = 0;
        uint32_t imult = nexch > 8000u ? nexch - 8000u : 0u, nserial = nexch < 8000u ? nexch : 0u;
        char ex[8] = { 0 };
        if (imult >= 1u && imult <= NUSCAN) {
            if (imult <= 65u) s_strcpy(ex, CMULT[imult - 1u]);
            else if (imult <= 72u) s_strcpy(ex, CMULT2[imult - 66u]);
            else { ex[0] = 'X'; ex[1] = (char)('0' + (imult - 72u) / 10u); ex[2] = (char)('0' + (imult - 72u) % 10u); ex[3] = 0; }
        } else if (nserial >= 1u && nserial <= 7999u) {
            for (int i = 3; i >= 0; i--) { ex[i] = (char)('0' + nserial % 10u); nserial /= 10u; }
        }
        if (ex[0]) {
            if (itu) put(b, "TU; ");
            put(b, c1); putc1(b, ' '); put(b, c2); put(b, ir ? " R 5" : " 5"); putc1(b, (char)('0' + irpt + 2u)); put(b, "9 "); put(b, ex);
        }
        if (na >= NTOKENS + MAX22) s_strcpy(learn[0], c1);
        if (nb >= NTOKENS + MAX22) s_strcpy(learn[1], c2);
    } else if (i3 == 4u) {                               /* non-standard call: h12 c58 flip1 r2 cq1 */
        uint32_t n12 = ubits(m, 0, 12), iflip = ubits(m, 70, 1), nrpt = ubits(m, 71, 2), icq = ubits(m, 73, 1);
        c58(m, c3);
        lookup(t, n12, 12, iflip ? c2 : c1);
        s_strcpy(iflip ? c1 : c2, c3);
        {   /* learnt only when it looks like a call (a letter and a digit, no blank inside): any 58 bits are a valid
             * type 4 field, a garbage word must not evict a real call from the small table (review finding) */
            int nl = 0, nd = 0, bl = 0;
            for (int i = 0; c3[i]; i++) { nl += is_let(c3[i]); nd += is_dig(c3[i]); bl += c3[i] == ' '; }
            if (nl && nd && !bl) s_strcpy(learn[0], c3);
        }
        if (!icq) {
            put(b, c1); putc1(b, ' '); put(b, c2);
            put(b, nrpt == 1u ? " RRR" : nrpt == 2u ? " RR73" : nrpt == 3u ? " 73" : "");
        } else { put(b, "CQ "); put(b, c2); }
    } else if (i3 == 5u) {                               /* EU VHF contest: h12 h22 r1 r3 s11 g25 */
        uint32_t n12 = ubits(m, 0, 12), n22 = ubits(m, 12, 22), ir = ubits(m, 34, 1), irpt = ubits(m, 35, 3), iser = ubits(m, 38, 11), ig6 = ubits(m, 49, 25);
        if (ig6 > 18662399u) return -1;
        lookup(t, n12, 12, c1);
        lookup(t, n22, 22, c2);
        if (!to_grid6(ig6, c3)) ok = 0;
        put(b, c1); putc1(b, ' '); put(b, c2); put(b, ir ? " R " : " "); put_int(b, 52u + irpt, 2); put_int(b, iser, 4); putc1(b, ' '); put(b, c3);
    } else ok = 0;                                       /* i3 6, 7: not defined */
    if (!s_strncmp(b->s, "CQ <", 4)) ok = 0;
    while (b->n && b->s[b->n - 1] == ' ') b->s[--b->n] = 0;
    if (!b->n) ok = 0;                                   /* blank */
    return ok ? 0 : -1;
}

int q65_unpack77(const uint8_t msg[13], const q65_calls_t *t, char *text, uint32_t cap)
{
    sbuf_t b; char learn[2][24];
    if (!msg || !text || cap < 2u) return -1;
    if (unpack(msg, t, &b, learn)) return -1;
    uint32_t n = (uint32_t)b.n < cap - 1u ? (uint32_t)b.n : cap - 1u;
    memcpy(text, b.s, n);
    text[n] = 0;
    return 0;
}

void q65_calls_learn(q65_calls_t *t, const uint8_t msg[13])
{
    sbuf_t b; char learn[2][24];
    if (!t || !msg || unpack(msg, t, &b, learn)) return;
    for (int i = 0; i < 2; i++) if (learn[i][0]) q65_calls_add(t, learn[i]);
}
