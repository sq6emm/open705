/* SPDX-License-Identifier: GPL-3.0-or-later
 * jttymsg.c - the JTTY source grammar (receive side): one 34-bit source word -> its canonical text.  Port of WSJT-X v3.2.0-rc1
 * lib/jtty/jtty_source_codec.f90 (unpack_jtty_atom, render_jtty_atom, standard_call), jtty_mod.f90 (the alphabet) and the parts
 * of lib/77bit/packjt77.f90 they use (unpack28 of a standard call, callok, chkcall, the ARRL / RAC section table); normative text:
 * lib/jtty/jtty_source_encoding.txt.  (C) Joe Taylor K1JT and the WSJT-X development group, GPL-3.0-or-later.  Freestanding. */
#include <stdint.h>
#include "jttydec.h"

static const char ALPHA[65] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ +-./?!\"#$%,&*()_'=[]{}<>|:;";
static const char B36[37] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char *const SEC[86] = {
    "AB", "AK", "AL", "AR", "AZ", "BC", "CO", "CT", "DE", "EB", "EMA", "ENY", "EPA", "EWA", "GA", "GH", "IA", "ID", "IL", "IN",
    "KS", "KY", "LA", "LAX", "NS", "MB", "MDC", "ME", "MI", "MN", "MO", "MS", "MT", "NC", "ND", "NE", "NFL", "NH", "NL", "NLI",
    "NM", "NNJ", "NNY", "TER", "NTX", "NV", "OH", "OK", "ONE", "ONN", "ONS", "OR", "ORG", "PAC", "PR", "QC", "RI", "SB", "SC", "SCV",
    "SD", "SDG", "SF", "SFL", "SJV", "SK", "SNJ", "STX", "SV", "TN", "UT", "VA", "VI", "VT", "WCF", "WI", "WMA", "WNY", "WPA", "WTX",
    "WV", "WWA", "WY", "DX", "PE", "NB" };
static const char *const CONTROL[18] = { "AGN?", "CALL?", "AGN CALL", "NR?", "AGN NR", "EXCH?", "STATE?", "SECTION?", "ZONE?", "GRID?",
                                          "RPRT?", "QSL TU", "TU", "QRZ?", "QSO B4", "WAIT", "NIL?", "OK?" };

char jtty_char(int i) { return i >= 0 && i < 64 ? ALPHA[i] : '#'; }

typedef struct { char *s; int n, cap; } sb_t;
static void put(sb_t *b, const char *t) { while (*t && b->n < b->cap - 1) b->s[b->n++] = *t++; b->s[b->n] = 0; }
static void putc1(sb_t *b, char c) { char t[2] = { c, 0 }; put(b, t); }
static void put_uint(sb_t *b, uint32_t v, int mind)                  /* decimal, at least mind digits */
{
    char t[12]; int k = 0;
    do { t[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k < mind) t[k++] = '0';
    while (k) putc1(b, t[--k]);
}
static uint32_t bits(uint64_t w, int first, int n)                   /* 1-based bits first .. first + n - 1 of the 34 */
{
    return (uint32_t)((w >> (34 - (first + n - 1))) & ((1ull << n) - 1u));
}
static int is_dig(char c) { return c >= '0' && c <= '9'; }
static int is_let(char c) { return c >= 'A' && c <= 'Z'; }
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int callok(const char *w)                                     /* packjt77 callok */
{
    int n = slen(w), i0, nlp = 0, ns;
    if (n < 3 || w[0] == 'Q') return 0;
    for (i0 = n - 1; i0 >= 0 && !is_dig(w[i0]); i0--) { }
    i0++;                                                             /* 1-based call-area position */
    if (i0 != 2 && i0 != 3) return 0;
    for (int i = 0; i < i0 - 1; i++) { if (!is_dig(w[i]) && !is_let(w[i])) return 0; nlp += is_let(w[i]); }
    if (!nlp) return 0;
    ns = n - i0;
    if (ns < 1 || ns > 3) return 0;
    for (int i = i0; i < n; i++) if (!is_let(w[i])) return 0;
    return 1;
}
static int chkcall(const char *w)                                    /* chkcall for a call without '/' */
{
    int n = slen(w), i1 = 0, nl = 0;
    if (n > 6 || n < 1) return 0;
    if (!is_let(w[0]) && !(n > 1 && is_let(w[1]))) return 0;
    if (w[0] == 'Q') return 0;
    if (n > 1 && is_dig(w[1])) i1 = 2;
    if (n > 2 && is_dig(w[2])) i1 = 3;
    if (!i1 || i1 == n) return 0;
    for (int i = i1; i < n; i++) { if (!is_let(w[i])) return 0; nl++; }
    return nl >= 1 && nl <= 3;
}
/* unpack28 of a standard call (the token and hash ranges are no JTTY call) + the JTTY standard_call rules */
static int call28(uint32_t n28, char out[8])
{
    const uint32_t NTOKENS = 2063592u, MAX22 = 4194304u;
    static const char C1[38] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ", C4[28] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    char c6[6]; int k = 0, j = 0;
    uint32_t n;
    if (n28 < NTOKENS + MAX22) return 0;
    n = n28 - NTOKENS - MAX22;
    if (n / 7085880u >= 37u) return 0;
    c6[0] = C1[n / 7085880u]; n %= 7085880u;
    c6[1] = B36[n / 196830u]; n %= 196830u;
    c6[2] = (char)('0' + n / 19683u); n %= 19683u;
    c6[3] = C4[n / 729u]; n %= 729u;
    c6[4] = C4[n / 27u];
    c6[5] = C4[n % 27u];
    while (j < 6 && c6[j] == ' ') j++;
    for (; j < 6; j++) out[k++] = c6[j];
    while (k > 0 && out[k - 1] == ' ') k--;
    out[k] = 0;
    for (int i = 0; i < k; i++) if (out[i] == ' ') return 0;          /* a blank inside: QU1RK */
    if (!callok(out) || !chkcall(out)) return 0;
    for (int i = 0; i < k; i++) if (!is_dig(out[i]) && !is_let(out[i])) return 0;
    return 1;
}
static void b36(uint32_t v, int n, char *t)
{
    for (int i = n - 1; i >= 0; i--) { t[i] = B36[v % 36u]; v /= 36u; }
    t[n] = 0;
}
static int num_ok(uint32_t kind, uint32_t v)
{
    if (kind > 7u || v > 131071u) return 0;
    if (kind == 1u) return v >= 1u && v <= 40u;
    if (kind == 2u) return v >= 1u && v <= 90u;
    if (kind == 6u) return v <= 9999u;
    return 1;
}
static void num_text(sb_t *b, uint32_t kind, uint32_t v)
{
    if (kind == 0u) put_uint(b, v, 3);                                /* serial: at least three digits */
    else if (kind == 1u || kind == 2u || kind == 5u) put_uint(b, v, 2);
    else if (kind == 6u) put_uint(b, v, 4);
    else put_uint(b, v, 1);
}

int jtty_unpack34(uint64_t w, char *text, int cap, int *is_text5, int *eom)
{
    sb_t b = { text, 0, cap };
    uint32_t i2, top30;
    if (cap < 1) return 0;
    text[0] = 0;
    if (is_text5) *is_text5 = 0;
    if (bits(w, 33, 1)) return 0;                                    /* the reserved bit */
    if (!bits(w, 1, 32)) return 0;                                   /* the all-zero sentinel */
    top30 = bits(w, 1, 30); i2 = bits(w, 31, 2);
    if (i2 <= 1u) {
        uint32_t n28 = bits(w, 1, 28), n2 = bits(w, 29, 2), act;
        char call[8];
        if (i2 == 1u && n2 > 1u) return 0;
        if (!call28(n28, call)) return 0;
        act = i2 == 0u ? n2 : n2 + 4u;
        if (act == 0u) { put(&b, "CQ "); put(&b, call); put(&b, " CQ"); }
        else if (act == 1u) put(&b, call);
        else if (act == 2u) { put(&b, "TU "); put(&b, call); put(&b, " CQ"); }
        else if (act == 3u) { put(&b, call); put(&b, " TU"); }
        else if (act == 4u) { put(&b, call); put(&b, " AGN?"); }
        else { put(&b, "TU NOW "); put(&b, call); }
    } else if (i2 == 2u) {
        uint32_t fam = top30 & 7u, body = top30 >> 3;                  /* body bit 26 = its first bit */
#define BB(pos, n) ((body >> (pos)) & ((1u << (n)) - 1u))
        if (fam == 0u) {                                              /* EXCH_NUM role1 kind4 value17 zero5 */
            uint32_t role = BB(26, 1), kind = BB(22, 4), v = BB(5, 17);
            if (BB(0, 5) || !num_ok(kind, v)) return 0;
            if (role) put(&b, "599 ");
            num_text(&b, kind, v);
        } else if (fam == 1u) {                                       /* EXCH_LOC role1 kind4 length1 token16 zero5 */
            uint32_t role = BB(26, 1), kind = BB(22, 4), n = BB(21, 1) + 2u, tok = BB(5, 16);
            char t[4];
            if (BB(0, 5) || kind > 4u || tok >= (n == 2u ? 1296u : 46656u) || (n == 3u && tok < 1296u)) return 0;
            b36(tok, (int)n, t);
            if (role) put(&b, "599 ");
            put(&b, t);
        } else if (fam == 2u) {                                       /* EXCH_PAIR schema3 pair_data23 zero1 */
            uint32_t schema = BB(24, 3), pd = BB(1, 23);
            if (BB(0, 1)) return 0;
            if (schema == 0u) {                                       /* ZONE_LOC3 zone6 length1 token16 */
                uint32_t zone = (pd >> 17) & 63u, n = ((pd >> 16) & 1u) + 2u, tok = pd & 0xFFFFu;
                char t[4];
                if (zone < 1u || zone > 40u || tok >= (n == 2u ? 1296u : 46656u) || (n == 3u && tok < 1296u)) return 0;
                b36(tok, (int)n, t);
                put(&b, "599 "); put_uint(&b, zone, 2); put(&b, " "); put(&b, t);
            } else if (schema == 1u) {                                /* CLASS_SECTION count6 class3 section7 zero7 */
                uint32_t cnt = (pd >> 17) & 63u, cls = (pd >> 14) & 7u, sec = (pd >> 7) & 127u;
                if (cnt < 1u || cnt > 32u || cls > 5u || sec < 1u || sec > 86u || (pd & 127u)) return 0;
                put_uint(&b, cnt, 1); putc1(&b, (char)('A' + cls)); put(&b, " "); put(&b, SEC[sec - 1u]);
            } else return 0;
        } else if (fam == 3u) {                                       /* EXCH_NUM_TIME role1 serial14 minute11 zero1 */
            uint32_t role = BB(26, 1), ser = BB(12, 14), min = BB(1, 11);
            if (BB(0, 1) || min > 1439u) return 0;
            if (role) put(&b, "599 ");
            put_uint(&b, ser, 3); put(&b, " "); put_uint(&b, min / 60u, 2); put_uint(&b, min % 60u, 2);
        } else if (fam == 4u) {                                       /* MISC subtype4 data23 */
            uint32_t sub = BB(23, 4), d = BB(0, 23);
            if (sub == 0u) {                                          /* CONTROL phrase7 zero16 */
                uint32_t ph = (d >> 16) & 127u;
                if ((d & 0xFFFFu) || ph > 17u) return 0;
                put(&b, CONTROL[ph]);
            } else if (sub == 1u) {                                   /* GRID4 role1 grid15 zero7 */
                uint32_t role = (d >> 22) & 1u, g = (d >> 7) & 0x7FFFu;
                char t[5];
                if ((d & 127u) || g >= 32400u) return 0;
                t[3] = (char)('0' + g % 10u); g /= 10u; t[2] = (char)('0' + g % 10u); g /= 10u;
                t[1] = (char)('A' + g % 18u); t[0] = (char)('A' + g / 18u); t[4] = 0;
                if (role) put(&b, "599 ");
                put(&b, t);
            } else return 0;
        } else return 0;                                              /* 101 / 110 reserved, 111 guard */
#undef BB
    } else {                                                          /* TEXT5 */
        for (int i = 0; i < 5; i++) putc1(&b, ALPHA[(top30 >> (6 * (4 - i))) & 63u]);
        if (is_text5) *is_text5 = 1;
    }
    if (eom) *eom = (int)bits(w, 34, 1);
    return 1;
}
