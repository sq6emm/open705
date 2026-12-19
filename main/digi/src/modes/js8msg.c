/* SPDX-License-Identifier: GPL-3.0-or-later
 * js8msg.c - the text of one JS8 frame, as JS8Call's DecodedText shows it (port of JS8Call varicode.cpp / decodedtext.cpp /
 * jsc.cpp, GPL-3; js8call/js8call a7ff1be0, 2025-12-05).  Strategies in JS8Call's order: fast data (frame bit 4: JSC words),
 * data (first bit 1: Huffman or JSC), heartbeat / CQ (type 000), compound (001) / compound directed (010), directed (011);
 * none applies: the 12 raw characters.  JSC words beyond the first JS8_JSC_N of the dictionary (js8_tab.h) print as '#'. */
#include <stdint.h>
#include "js8dec.h"
#include "js8_tab.h"

static const char A72[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-+";
static const char ALNUM[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ /@";
#define NBASECALL (37u * 36u * 10u * 27u * 27u * 27u)
#define NBASEGRID (180u * 180u)
#define NUSERGRID (NBASEGRID + 10u)
#define NMAXGRID  ((1u << 15) - 1u)

typedef struct { char *p; int n, cap; } sb_t;
static void sb_c(sb_t *b, char c) { if (b->n < b->cap - 1) { b->p[b->n++] = c; b->p[b->n] = 0; } }
static void sb_s(sb_t *b, const char *s) { while (*s) sb_c(b, *s++); }
static void sb_i(sb_t *b, int v) { char t[12]; int k = 0; unsigned u = (unsigned)(v < 0 ? -v : v); if (v < 0) sb_c(b, '-'); do t[k++] = (char)('0' + u % 10u); while ((u /= 10u) && k < 11); while (k) sb_c(b, t[--k]); }

static const char *const CMDS[32] = {   /* directed_cmds.key(value): the first key in QMap (sorted) order of each value */
    " SNR?", " DIT DIT", " NACK", " HEARING?", " GRID?", ">", " STATUS?", " STATUS", " HEARING", " MSG", " MSG TO:", " QUERY",
    " QUERY MSGS", " QUERY CALL", " ACK", " GRID", " INFO?", " INFO", " FB", " HW CPY?", " SK", " RR", " QSL?", " QSL", " CMD",
    " SNR", " NO", " YES", " 73", " HEARTBEAT SNR", " AGN?", " " };
static const char *const CQS[8] = { "CQ CQ CQ", "CQ DX", "CQ QRP", "CQ CONTEST", "CQ FIELD", "CQ FD", "CQ CQ", "CQ" };
static const char *const GROUPS[54] = {   /* basecalls: nbasecall + 1 .. + 54 */
    "<....>", "@ALLCALL", "@JS8NET", "@DX/NA", "@DX/SA", "@DX/EU", "@DX/AS", "@DX/AF", "@DX/OC", "@DX/AN", "@REGION/1", "@REGION/2",
    "@REGION/3", "@GROUP/0", "@GROUP/1", "@GROUP/2", "@GROUP/3", "@GROUP/4", "@GROUP/5", "@GROUP/6", "@GROUP/7", "@GROUP/8", "@GROUP/9",
    "@COMMAND", "@CONTROL", "@NET", "@NTS", "@RESERVE/0", "@RESERVE/1", "@RESERVE/2", "@RESERVE/3", "@RESERVE/4", "@APRSIS", "@RAGCHEW",
    "@JS8", "@EMCOMM", "@ARES", "@MARS", "@AMRRON", "@RACES", "@RAYNET", "@RADAR", "@SKYWARN", "@CQ", "@HB", "@QSO", "@QSOPARTY",
    "@CONTEST", "@FIELDDAY", "@SOTA", "@IOTA", "@POTA", "@QRP", "@QRO" };
/* Huffman table (varicode.cpp hufftable), in QMap key order (the decoder's scan order) */
static const struct { char c; const char *code; } HUFF[] = {
    {' ', "01"}, {'!', "1011000"}, {'"', "1010101"}, {'+', "1100000"}, {'-', "1100001"}, {'.', "1110100"}, {'/', "11101010"},
    {'0', "0010101"}, {'1', "0010001"}, {'2', "0001001"}, {'3', "0000101"}, {'4', "11110101"}, {'5', "0000100"}, {'6', "11110000"},
    {'7', "11101011"}, {'8', "11110001"}, {'9', "11110100"}, {'?', "1011001"}, {'A', "0011"}, {'B', "1111001"}, {'C', "110001"},
    {'D', "111011"}, {'E', "100"}, {'F', "001001"}, {'G', "000101"}, {'H', "00011"}, {'I', "11100"}, {'J', "0010100"}, {'K', "1100100"},
    {'L', "110011"}, {'M', "101011"}, {'N', "10111"}, {'O', "11111"}, {'P', "1111011"}, {'Q', "0010000"}, {'R', "00000"}, {'S', "10100"},
    {'T', "1101"}, {'U', "101101"}, {'V', "1100101"}, {'W', "001011"}, {'X', "1010100"}, {'Y', "000011"}, {'Z', "0001000"} };

static int a72(char c) { for (int i = 0; i < 64; i++) if (A72[i] == c) return i; return -1; }
static uint64_t bits_int(const uint8_t *b, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v = (v << 1) | b[i]; return v; }
static int last_zero(const uint8_t *b, int n) { for (int i = n - 1; i >= 0; i--) if (!b[i]) return i; return -1; }

static void fmt_snr(sb_t *b, int snr)       /* Varicode::formatSNR: "+05", "-12", "" outside +-60 */
{
    if (snr < -60 || snr > 60) return;
    sb_c(b, snr >= 0 ? '+' : '-');
    if (snr < 0) snr = -snr;
    sb_c(b, (char)('0' + snr / 10)); sb_c(b, (char)('0' + snr % 10));
}
static int is_snr_cmd(int cmd) { return cmd == 25 || cmd == 29; }

static void call28(sb_t *b, uint32_t v, int portable)       /* Varicode::unpackCallsign */
{
    char w[8], t[12]; int n = 0, s = 0, e;
    if (v > NBASECALL && v <= NBASECALL + 54u) { sb_s(b, GROUPS[v - NBASECALL - 1u]); return; }
    w[5] = ALNUM[v % 27u + 10u]; v /= 27u; w[4] = ALNUM[v % 27u + 10u]; v /= 27u; w[3] = ALNUM[v % 27u + 10u]; v /= 27u;
    w[2] = ALNUM[v % 10u]; v /= 10u; w[1] = ALNUM[v % 36u]; v /= 36u; w[0] = v < 39u ? ALNUM[v] : '?';
    if (w[0] == '3' && w[1] == 'D' && w[2] == '0') { t[n++] = '3'; t[n++] = 'D'; t[n++] = 'A'; t[n++] = '0'; s = 3; }
    else if (w[0] == 'Q' && w[1] >= 'A' && w[1] <= 'Z') { t[n++] = '3'; t[n++] = 'X'; s = 1; }
    while (s < 6) t[n++] = w[s++];
    for (s = 0; s < n && t[s] == ' '; s++) ;                    /* trimmed */
    for (e = n; e > s && t[e - 1] == ' '; e--) ;
    for (int i = s; i < e; i++) sb_c(b, t[i]);
    if (portable) sb_s(b, "/P");
}
static void alnum50(sb_t *b, uint64_t p)                       /* Varicode::unpackAlphaNumeric50, spaces removed */
{
    char w[11];
    w[10] = ALNUM[p % 38u]; p /= 38u; w[9] = ALNUM[p % 38u]; p /= 38u; w[8] = ALNUM[p % 38u]; p /= 38u;
    w[7] = (p % 2u) ? '/' : ' '; p /= 2u;
    w[6] = ALNUM[p % 38u]; p /= 38u; w[5] = ALNUM[p % 38u]; p /= 38u; w[4] = ALNUM[p % 38u]; p /= 38u;
    w[3] = (p % 2u) ? '/' : ' '; p /= 2u;
    w[2] = ALNUM[p % 38u]; p /= 38u; w[1] = ALNUM[p % 38u]; p /= 38u; w[0] = ALNUM[p % 39u];
    for (int i = 0; i < 11; i++) if (w[i] != ' ') sb_c(b, w[i]);
}
static void grid15(sb_t *b, uint32_t v)                        /* Varicode::unpackGrid (4 characters) */
{
    int dlat, dlong, nlong, nlat;
    if (v > NBASEGRID) return;
    dlat = (int)(v % 180u) - 90; dlong = (int)(v / 180u) * 2 - 180 + 2;
    if (dlong < -180) dlong += 360;
    if (dlong > 180) dlong -= 360;
    nlong = 12 * (180 - dlong); nlat = 24 * (dlat + 90);         /* int(60 (180 - dlong) / 5), int(60 (dlat + 90) / 2.5): exact */
    sb_c(b, (char)('A' + nlong / 240)); sb_c(b, (char)('A' + nlat / 240));
    sb_c(b, (char)('0' + (nlong - 240 * (nlong / 240)) / 24)); sb_c(b, (char)('0' + (nlat - 240 * (nlat / 240)) / 24));
}

static void jsc(sb_t *b, const uint8_t *bits, int count)       /* JSC::decompress ((s,c)-dense code, b = 4, s = 7, c = 9) */
{
    enum { S = 7, C = 9 };
    static const uint32_t base[8] = { 0, 7, 7 + 63, 70 + 567, 637 + 5103, 5740 + 45927, 51667 + 413343, 465010 + 3720087 };
    uint8_t by[24]; int nb = 0, sep[24], ns = 0, si = 0, i = 0;
    while (i < count && nb < 24) {
        if (count - i < 4) break;
        by[nb] = (uint8_t)bits_int(bits + i, 4); i += 4; nb++;
        if (by[nb - 1] < S) {
            if (count - i > 0 && bits[i]) sep[ns++] = nb - 1;
            i += 1;
        }
    }
    for (int start = 0; start < nb; ) {
        uint32_t j = 0; int k = 0;
        while (start + k < nb && by[start + k] >= S) { j = j * C + (uint32_t)(by[start + k] - S); k++; }
        if (j >= 262144u || start + k >= nb) break;
        j = j * S + by[start + k] + base[k];
        if (j >= 262144u) break;
        if (j < JS8_JSC_N) sb_s(b, js8_jsc_str + js8_jsc_off[j]); else sb_c(b, '#');
        if (si < ns && sep[si] == start + k) { sb_c(b, ' '); si++; }
        start += k + 1;
    }
}
static void huff(sb_t *b, const uint8_t *bits, int count)
{
    int pos = 0, found = 1;
    while (pos < count && found) {
        found = 0;
        for (unsigned h = 0; h < sizeof HUFF / sizeof HUFF[0]; h++) {
            const char *c = HUFF[h].code; int L = 0;
            while (c[L] && pos + L < count && bits[pos + L] == (uint8_t)(c[L] - '0')) L++;
            if (!c[L]) { sb_c(b, HUFF[h].c); pos += L; found = 1; }
        }
    }
}

void js8_unpack_text(const char frame[12], int bits3, char *out, int cap)
{
    uint8_t bits[72];
    sb_t b = { out, 0, cap };
    uint64_t v64; uint32_t rem;
    int flag;
    out[0] = 0;
    for (int i = 0; i < 12; i++) {
        int v = a72(frame[i]);
        if (v < 0) { for (int k = 0; k < 12; k++) sb_c(&b, frame[k]); return; }
        for (int k = 0; k < 6; k++) bits[6 * i + k] = (uint8_t)((v >> (5 - k)) & 1);
    }
    v64 = bits_int(bits, 64); rem = (uint32_t)bits_int(bits + 64, 8);
    if (bits3 & 4) {                                            /* fast data: JSC over the bits before the pad (0 then 1s) */
        int n = last_zero(bits, 72);
        jsc(&b, bits, n < 0 ? 72 : n);
        if (b.n) return;
    } else if (bits[0]) {                                       /* data: [1][compressed][payload][0 1 1 ...] */
        const uint8_t *d = bits + 1;                            /* 71 bits */
        int n = last_zero(d, 71);
        if (n > 1) { if (d[0]) jsc(&b, d + 1, n - 1); else huff(&b, d + 1, n - 1); }
        if (b.n) return;
    }
    flag = (int)(v64 >> 61);
    if (!(bits3 & 4) && flag <= 2) {                            /* heartbeat / compound: [3][50][11],[5][3] */
        uint64_t call = (v64 >> 11) & ((1ull << 50) - 1u);
        uint32_t num = (uint32_t)((v64 & 0x7ffu) << 5) | (rem >> 3), bits3i = rem & 7u;
        if (flag == 0) {                                        /* tryUnpackHeartbeat */
            alnum50(&b, call); sb_s(&b, ": ");
            if (num & 0x8000u) { sb_s(&b, "@ALLCALL "); sb_s(&b, CQS[bits3i]); }
            else sb_s(&b, "@HB HEARTBEAT");
            sb_c(&b, ' '); grid15(&b, num & 0x7fffu); sb_c(&b, ' ');
            return;
        }
        alnum50(&b, call);                                      /* tryUnpackCompound */
        if (flag == 1) { sb_s(&b, ": "); return; }
        if (num <= NBASEGRID) { sb_c(&b, ' '); grid15(&b, num); }                         /* (extra_ = " GRID") */
        else if (num >= NUSERGRID && num < NMAXGRID) {
            uint32_t v = num - NUSERGRID; int cmd, n = 0;
            if (v & 0x80u) { n = (int)(v & 0x3fu); cmd = (v & 0x40u) ? 29 : 25; } else cmd = (int)(v & 0x7fu);
            if (cmd < 32) sb_s(&b, CMDS[cmd]);
            if (is_snr_cmd(cmd)) { sb_c(&b, ' '); fmt_snr(&b, n - 31); }
        }
        sb_c(&b, ' ');
        return;
    }
    if (!(bits3 & 4) && flag == 3) {                            /* directed: [3][28][28][5],[2][6] */
        uint32_t from = (uint32_t)(v64 >> 33) & 0x0fffffffu, to = (uint32_t)(v64 >> 5) & 0x0fffffffu, cmd = (uint32_t)(v64 & 31u);
        int extra = (int)(rem % 64u);
        call28(&b, from, (rem >> 7) & 1u); sb_s(&b, ": ");
        call28(&b, to, (rem >> 6) & 1u);
        sb_s(&b, CMDS[cmd]);
        if (extra) { sb_c(&b, ' '); if (is_snr_cmd((int)cmd)) fmt_snr(&b, extra - 31); else sb_i(&b, extra - 31); }
        sb_c(&b, ' ');
        return;
    }
    for (int k = 0; k < 12; k++) sb_c(&b, frame[k]);
}
