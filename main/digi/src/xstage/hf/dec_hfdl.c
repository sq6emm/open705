/* SPDX-License-Identifier: GPL-3.0-or-later
 * dec_hfdl.c - HFDL (ARINC 635) receiver on 8 kS/s USB audio (digi_x.h, staged: not in src/modes/dec_x.c yet).
 *
 * Air interface as dumphfdl (szpajder/dumphfdl bb7234bd, GPL-3; main/digi/PROVENANCE.md "HFDL") receives it: 1800 Bd PSK on a
 * carrier 1440 Hz above the USB dial.  A frame: prekey (448 symbols), A, A (127-bit sequence, BPSK), M1 (127 bits: one of 8 shifts
 * of a 127-bit sequence = the data rate and slot length), M2 (15), 9 x T (15-bit training), then 72 (single slot) or 168 (double
 * slot) segments of 30 data symbols + 15 T.  Data: BPSK 300 / 600, QPSK 1200, 8PSK 1800 bit/s (liquid-dsp's Gray maps), each
 * symbol turned by pi where the 120-symbol scrambler sequence has a 1; the coded bits through a 40-row block interleaver (column
 * shift 17 / 23); rate 1/2 K = 7 code (libfec viterbi27: polynomials 0x6d, 0x4f), at 300 bit/s every coded bit sent twice.
 * PDUs (octets LSB first): SPDU (squitter, 66 octets), MPDU up / down with LPDUs (logon / logoff / unnumbered data), HFNPDUs
 * (performance data, frequency data, system table, enveloped data = ACARS); every header and LPDU has an FCS (CRC-16/X-25).
 *
 * Own code.  Receiver: the audio mixed down by 1440 Hz; a root-raised-cosine (alpha 0.35, +-4 symbols) matched filter evaluated
 * at any time through a 64-phase table: a 5400 S/s grid (3 samples / symbol) for the search, then the exact symbol times of an
 * acquired frame.  Search: A correlated in four 32-symbol pieces (non-coherent sum: +-28 Hz), confirmed by the second A.
 * Frequency from the pieces' phase steps, refined over A1 -> A2; the channel from A, then from every 15-symbol T (linear
 * interpolation across the 30 data symbols between two T, a first-order frequency loop on the T phases, the noise variance from
 * the T residuals); max-log LLRs; deinterleaver in closed form; Viterbi with packed decisions in budget-sized pieces.  Not done:
 * an adaptive equalizer (dumphfdl has a 15-tap LMS: our receiver assumes a flat channel per T interval), timing tracking (the
 * symbol clock is the radio's: < 0.05 symbol over a double slot at 10 ppm), the system-table reassembly, ACARS multi-block
 * reassembly and the ACARS BCS (not checked), CPDLC / ADS-C contents (lines show the ACARS text as sent).
 * Lines (<= 43 characters): "HFDL SQ GS7 Shannon, Ireland", "HFDL SQ GS7 11384 8942" (frequencies in use, kHz),
 * "HFDL UP GS7>AC23", "HFDL DN AC23>GS7", "LOGON CONFIRM 4CA1B2 AC23", "PERF BA0123 51.470N 0.461W 12:34:56",
 * "ACARS .G-EUPT H1 2 M01A BA0123" then the text in pieces of 43.  snr_db = in 2500 Hz from the T, freq_hz = the carrier,
 * quality = M1 correlation (%), aux = bit rate, flags = M1 index (0..3 single, 4..7 double slot).
 * CPU (emulated A9, tools/ref/hfdl/icount.sh): 3.4 M instructions per s of audio with ten 1800 bit/s frames a minute (~1.8 %
 * at 192 MIPS); a step stays within its budget (HF_*_MS).  Cross-check with dumphfdl: tools/ref/hfdl/xcheck.sh. */
#include <stdint.h>
#include <string.h>
#include "digi.h"
#include "digi_math.h"
#include "digi_x.h"

/* ------------------------------------------------------------------------------------------------------------ tables */
/* dumphfdl hfdl.c (hfdlref --probe): A in transmit order, M1's base sequence (shifts below), T, the descrambler (liquid-dsp
 * msequence, 15 bits, 120 symbols) */
const uint8_t hfdl_tab_A[127] = {
    0,1,0,1,1,0,1,1,1,0,1,1,1,1,0,0,0,1,1,1,0,1,0,0,0,1,0,1,0,1,1,1,0,0,0,0,0,0,1,1,1,1,0,1,1,0,0,1,1,0,0,0,1,0,0,1,0,0,1,1,1,0,
    0,1,1,1,1,1,0,0,1,0,0,0,0,0,1,0,0,0,1,1,0,1,0,1,0,1,0,0,1,1,0,1,1,0,1,0,0,1,0,1,0,0,0,0,1,0,1,1,0,0,0,0,1,1,0,0,1,0,1,1,1,1,
    1,1,1 };
const uint8_t hfdl_tab_M1[127] = {
    0,1,1,1,0,1,1,0,1,1,1,1,0,1,0,0,0,1,0,1,1,0,0,1,0,1,1,1,1,1,0,0,0,1,0,0,0,0,0,0,1,1,0,0,1,1,0,1,1,0,0,0,1,1,1,0,0,1,1,1,0,1,
    0,1,1,1,0,0,0,0,1,0,0,1,1,0,0,0,0,0,1,0,1,0,1,0,1,1,0,1,0,0,1,0,0,1,0,1,0,0,1,1,1,1,0,0,1,0,0,0,1,1,0,1,0,1,0,0,0,0,1,1,1,1,
    1,1,1 };
const uint8_t hfdl_tab_mshift[8] = { 72, 82, 113, 123, 61, 103, 93, 9 };
const uint8_t hfdl_tab_T[15] = { 0,0,0,1,0,0,1,1,0,1,0,1,1,1,1 };
const uint8_t hfdl_tab_scr[120] = {
    0,0,0,1,0,0,1,1,0,0,0,1,1,0,1,1,1,1,0,0,0,1,0,0,0,0,1,0,0,1,0,1,0,0,0,0,1,1,1,1,1,0,0,0,1,1,0,0,0,0,0,1,0,1,0,1,1,1,1,0,
    1,1,1,1,1,1,0,0,1,1,0,1,0,1,1,0,1,0,1,0,1,1,1,0,1,1,0,0,1,0,0,1,1,0,0,1,0,1,1,0,1,1,1,0,0,0,1,0,0,0,1,1,0,1,1,0,1,0,0,0 };

/* data rate per M1 index: bits / symbol, segments, code rate 1/n, interleaver column shift */
static const uint8_t HR_AR[8] = { 1, 1, 2, 3, 1, 1, 2, 3 }, HR_CR[8] = { 4, 2, 2, 2, 4, 2, 2, 2 }, HR_SH[8] = { 17, 17, 17, 17, 23, 23, 23, 23 };
static const uint8_t HR_SEG[8] = { 72, 72, 72, 72, 168, 168, 168, 168 };
int hfdl_rate(int m1, int *arity, int *segs, int *code_rate)
{
    if (m1 < 0 || m1 > 7) return -1;
    *arity = HR_AR[m1]; *segs = HR_SEG[m1]; *code_rate = HR_CR[m1];
    return 1800 * HR_AR[m1] / HR_CR[m1] * 30 / 45;
}

/* liquid-dsp PSK maps: symbol index (first bit = MSB) is the Gray code of the phase step k: point = exp(j 2 pi k / M) */
void hfdl_psk_point(int arity, unsigned idx, float *re, float *im)
{
    unsigned m = 1u << arity, k = idx & (m - 1u), g = k;
    for (unsigned s = 1; s < (unsigned)arity; s <<= 1) g ^= g >> s;    /* inverse Gray: k with gray(k) = idx */
    if (arity == 1) g = k;
    { uint32_t ph = (uint32_t)(((uint64_t)g << 32) >> arity); float s, c; dm_sincos_u32(ph, &s, &c); *re = c; *im = s; }
}

/* the deinterleaver (dumphfdl hfdl.c): 40 rows; push i writes (i mod 40, (i / 40 - shift i) mod cols), pop walks the rows by 9 and
 * the columns by 1.  hfdl_deint_perm: perm[pop index] = push index (= the received bit's position) */
#define HD_ROWS 40u
typedef struct { uint32_t cols, shift, inv, n; } hd_geo_t;
static uint32_t inv_mod(uint32_t a, uint32_t m)        /* a^-1 mod m (gcd 1) */
{
    int32_t t = 0, nt = 1, r = (int32_t)m, nr = (int32_t)(a % m);
    while (nr) { int32_t q = r / nr, x = t - q * nt; t = nt; nt = x; x = r - q * nr; r = nr; nr = x; }
    return (uint32_t)(t < 0 ? t + (int32_t)m : t);
}
static void hd_geo(int m1, hd_geo_t *g)
{
    g->n = (uint32_t)HR_SEG[m1] * 30u * HR_AR[m1]; g->cols = g->n / HD_ROWS; g->shift = HR_SH[m1];
    g->inv = inv_mod((1u + g->cols * 64u - (40u * g->shift) % g->cols) % g->cols, g->cols);
}
static uint32_t hd_push_index(const hd_geo_t *g, uint32_t row, uint32_t col)
{
    uint32_t q = ((col + g->shift * row) % g->cols) * g->inv % g->cols;
    return q * HD_ROWS + row;
}
uint32_t hfdl_deint_perm(int m1, uint16_t *perm)
{
    hd_geo_t g; uint32_t row = 0, col = 0;
    if (m1 < 0 || m1 > 7) return 0;
    hd_geo(m1, &g);
    for (uint32_t k = 0; k < g.n; k++) {
        perm[k] = (uint16_t)hd_push_index(&g, row, col);
        row = (row + 9u) % HD_ROWS; if (!row) col++;
    }
    return g.n;
}

/* FCS: CRC-16/X-25 (dumphfdl crc.c crc16_ccitt(buf, len, 0xFFFF) ^ 0xFFFF; sent LSB first) */
uint16_t hfdl_fcs(const uint8_t *buf, uint32_t len)
{
    uint32_t c = 0xFFFFu;
    for (uint32_t i = 0; i < len; i++) { c ^= buf[i]; for (int b = 0; b < 8; b++) c = (c & 1u) ? (c >> 1) ^ 0x8408u : c >> 1; }
    return (uint16_t)(c ^ 0xFFFFu);
}
static int fcs_ok(const uint8_t *b, uint32_t n) { uint16_t c = hfdl_fcs(b, n); return b[n] == (uint8_t)c && b[n + 1] == (uint8_t)(c >> 8); }

/* ------------------------------------------------------------------------------------------------- K = 7 code, Viterbi */
#define HV_NS 64
#define HV_PA 0x6Du                      /* libfec V27POLYA / V27POLYB: the first / second coded bit */
#define HV_PB 0x4Fu
static int parity7(uint32_t v) { v &= 0x7Fu; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return (int)(v & 1u); }

/* n data bits (0/1) -> 2n coded bits; the register starts at 0 (end it with 6 zero bits to finish in state 0) */
void hfdl_conv_encode(const uint8_t *in, uint32_t n, uint8_t *out)
{
    uint32_t sr = 0;
    for (uint32_t i = 0; i < n; i++) {
        sr = ((sr << 1) | (in[i] & 1u)) & 0x7Fu;
        out[2 * i] = (uint8_t)parity7(sr & HV_PA); out[2 * i + 1] = (uint8_t)parity7(sr & HV_PB);
    }
}

typedef struct { int32_t m[2][HV_NS]; uint32_t i; } hv_t;   /* path metrics: m[i & 1] current */
static uint8_t hv_bi[HV_NS / 2];          /* butterfly i (old states i, i + 32 -> new 2i, 2i + 1): expected bits of (i, 0), A << 1 | B */
static void hv_tables(void)
{
    for (uint32_t i = 0; i < HV_NS / 2; i++) hv_bi[i] = (uint8_t)(parity7((2u * i) & HV_PA) << 1 | parity7((2u * i) & HV_PB));
}
static void hv_init(hv_t *v) { hv_tables(); for (int s = 0; s < HV_NS; s++) v->m[0][s] = s ? 1 << 20 : 0; v->i = 0; }
/* soft: pairs, > 0 = bit 0 more likely (clipped to +-127); dec: one 64-bit word per step (bit ns set = new state ns came from
 * old state (ns >> 1) | 32).  Both polynomials tap the newest and the oldest bit, so the branches (i, 1) and (i + 32, 0) are
 * the complement of (i, 0): one branch metric per butterfly. */
static void hv_run(hv_t *v, const int16_t *soft, uint32_t steps, uint64_t *dec)
{
    for (uint32_t k = 0; k < steps; k++, v->i++) {
        const int32_t *m = v->m[v->i & 1u];
        int32_t *nm = v->m[(v->i + 1u) & 1u];
        int32_t a = soft[2 * v->i], b = soft[2 * v->i + 1], bmv[4];
        uint32_t d0 = 0, d1 = 0;
        a = a > 127 ? 127 : a < -127 ? -127 : a;
        b = b > 127 ? 127 : b < -127 ? -127 : b;
        bmv[0] = -a - b; bmv[1] = -a + b; bmv[2] = a - b; bmv[3] = a + b;   /* cost of (i, 0): + a where A is expected 1 ... */
        for (uint32_t i = 0; i < 16u; i++) {
            int32_t bm = bmv[hv_bi[i]], x = m[i], y = m[i + 32u];
            int32_t c0 = x + bm, c1 = y - bm, e0 = x - bm, e1 = y + bm;
            uint32_t q0 = c1 < c0, q1 = e1 < e0;
            nm[2u * i] = q0 ? c1 : c0; nm[2u * i + 1u] = q1 ? e1 : e0;
            d0 |= (q0 | q1 << 1) << (2u * i);
        }
        for (uint32_t i = 16u; i < 32u; i++) {
            int32_t bm = bmv[hv_bi[i]], x = m[i], y = m[i + 32u];
            int32_t c0 = x + bm, c1 = y - bm, e0 = x - bm, e1 = y + bm;
            uint32_t q0 = c1 < c0, q1 = e1 < e0;
            nm[2u * i] = q0 ? c1 : c0; nm[2u * i + 1u] = q1 ? e1 : e0;
            d1 |= (q0 | q1 << 1) << (2u * i - 32u);
        }
        if (!(v->i & 31u)) { int32_t mn = nm[0]; for (int s = 1; s < HV_NS; s++) if (nm[s] < mn) mn = nm[s]; for (int s = 0; s < HV_NS; s++) nm[s] -= mn; }
        dec[v->i] = (uint64_t)d1 << 32 | d0;
    }
}
/* bits out[0 .. n-1] (or packed LSB first when packed); returns the end metric above the best state's */
static int32_t hv_trace(const hv_t *v, const uint64_t *dec, uint32_t n, int end_zero, uint8_t *out, int packed)
{
    const int32_t *m = v->m[v->i & 1u];
    uint32_t st = 0; int32_t best = m[0], mn = m[0];
    for (uint32_t s = 1; s < HV_NS; s++) if (m[s] < mn) mn = m[s];
    if (!end_zero) for (uint32_t s = 1; s < HV_NS; s++) if (m[s] < best) { best = m[s]; st = s; }
    if (packed) memset(out, 0, (n + 7u) / 8u);
    for (uint32_t i = n; i-- > 0; ) {
        uint32_t w = st < 32u ? (uint32_t)dec[i] : (uint32_t)(dec[i] >> 32);
        if (packed) out[i >> 3] |= (uint8_t)((st & 1u) << (i & 7u)); else out[i] = (uint8_t)(st & 1u);
        st = (st >> 1) | ((w >> (st & 31u)) & 1u ? 32u : 0u);
    }
    return best - mn;
}
/* work bytes of hfdl_viterbi for n data bits */
uint32_t hfdl_viterbi_work(uint32_t n) { return n * 8u + 8u; }
/* soft input: 2n values, > 0 = bit 0 more likely (any scale, clipped to +-127 inside); out: n bits; end_zero: the block was
 * flushed (traceback from state 0).  Returns the best path metric (smaller = better) or -1 (work too small). */
int32_t hfdl_viterbi(const int16_t *soft, uint32_t n, int end_zero, uint8_t *out, void *work, uint32_t work_bytes)
{
    hv_t v; uint64_t *dec = (uint64_t *)(((uintptr_t)work + 7u) & ~(uintptr_t)7u);
    if (work_bytes < hfdl_viterbi_work(n)) return -1;
    hv_init(&v); hv_run(&v, soft, n, dec);
    return hv_trace(&v, dec, n, end_zero, out, 0);
}

/* ------------------------------------------------------------------------------------------------- ground stations */
/* dumphfdl etc/systable.conf version 52 (the HFDL system table as the ground stations broadcast it): id, name, frequencies in
 * kHz in table order (an SPDU's "frequencies in use" bit i = entry i) */
typedef struct { uint8_t id; const char *name; uint16_t f[19]; } hgs_t;
static const hgs_t HGS[] = {
    { 1, "San Francisco, California", { 21934, 17919, 13276, 11327, 10081, 8927, 6559, 5508 } },
    { 2, "Molokai, Hawaii", { 21937, 17919, 13324, 13312, 13276, 11348, 11312, 10027, 8936, 8912, 6565, 5514 } },
    { 3, "Reykjavik, Iceland", { 17985, 15025, 11184, 8977, 6712, 5720, 3900 } },
    { 4, "Riverhead, New York", { 21931, 17919, 13276, 11387, 8912, 6661, 5652 } },
    { 5, "Auckland, New Zealand", { 17916, 13351, 10084, 8921, 6535, 5583 } },
    { 6, "Hat Yai, Thailand", { 21949, 17928, 13270, 10066, 8825, 6535, 5655 } },
    { 7, "Shannon, Ireland", { 11384, 10081, 8942, 8843, 6532, 5547, 3455, 2998 } },
    { 8, "Johannesburg, South Africa", { 21949, 17922, 13321, 11321, 8834, 5529, 4681, 3016 } },
    { 9, "Barrow, Alaska", { 21937, 21928, 17934, 17919, 11354, 10093, 10027, 8936, 8927, 6646, 5544, 5538, 5529, 4687, 4654, 3497, 3007, 2992, 2944 } },
    { 10, "Muan, South Korea", { 21931, 17958, 13342, 10060, 8939, 6619, 5502, 2941 } },
    { 11, "Albrook, Panama", { 17901, 13264, 10063, 8894, 6589, 5589 } },
    { 13, "Santa Cruz, Bolivia", { 21997, 17916, 13315, 11318, 8957, 6628, 4660 } },
    { 14, "Krasnoyarsk, Russia", { 21990, 17912, 13321, 10087, 8886, 6596, 5622 } },
    { 15, "Al Muharraq, Bahrain", { 21982, 17967, 13312, 10030, 8885, 6646, 5544, 2986 } },
    { 16, "Agana, Guam", { 21928, 17919, 13312, 11306, 8927, 6652, 5451 } },
    { 17, "Canarias, Spain", { 21955, 17928, 13303, 11348, 8948, 6529 } },
};
#define HGS_N (sizeof HGS / sizeof HGS[0])
static const hgs_t *gs_find(int id) { for (unsigned i = 0; i < HGS_N; i++) if (HGS[i].id == id) return &HGS[i]; return 0; }
const char *hfdl_gs_name(int id) { const hgs_t *g = gs_find(id); return g ? g->name : 0; }
uint32_t hfdl_gs_freq_khz(int id, int i) { const hgs_t *g = gs_find(id); return g && i >= 0 && i < 19 ? g->f[i] : 0; }
/* every HFDL frequency of the table, ascending (i = 0 ..; 0 past the end): the dials for BAND / the channel picker */
uint32_t hfdl_dial_khz(int i)
{
    uint32_t prev = 0;
    for (int k = 0; k <= i; k++) {
        uint32_t best = 0xFFFFFFFFu;
        for (unsigned s = 0; s < HGS_N; s++) for (int j = 0; j < 19; j++) { uint32_t f = HGS[s].f[j]; if (f > prev && f < best) best = f; }
        if (best == 0xFFFFFFFFu) return 0;
        prev = best;
    }
    return prev;
}

/* ------------------------------------------------------------------------------------------------- PDU -> lines */
typedef struct { digi_result_t r; digi_result_fn fn; void *user; int n; } hl_t;
typedef struct { char *p; int n; } sb_t;                     /* text builder into r.text */
static void sb_c(sb_t *s, char c) { if (s->n < 43) s->p[s->n++] = c; s->p[s->n] = 0; }
static void sb_s(sb_t *s, const char *t) { while (*t) sb_c(s, *t++); }
static void sb_u(sb_t *s, uint32_t v, int w) { char d[12]; int k = 0; do { d[k++] = (char)('0' + v % 10u); v /= 10u; } while (v || k < w); while (k) sb_c(s, d[--k]); }
static void sb_hex(sb_t *s, uint32_t v, int w) { for (int i = w - 1; i >= 0; i--) sb_c(s, "0123456789ABCDEF"[(v >> (4 * i)) & 15u]); }
static void sb_deg(sb_t *s, int32_t c20, char pos, char neg)  /* 20-bit signed coordinate x 180 / 0x7ffff, "51.470N" */
{
    int32_t r = (c20 & 0x80000) ? c20 - 0x100000 : c20;
    int64_t md = ((int64_t)(r < 0 ? -r : r) * 180000 + 0x7ffff / 2) / 0x7ffff;   /* millidegrees */
    sb_u(s, (uint32_t)(md / 1000), 1); sb_c(s, '.'); sb_u(s, (uint32_t)(md % 1000), 3); sb_c(s, r < 0 ? neg : pos);
}
static sb_t hl_begin(hl_t *h) { sb_t s; s.p = h->r.text; s.n = 0; s.p[0] = 0; return s; }
static void hl_emit(hl_t *h) { if (h->r.text[0]) { h->fn(h->user, &h->r); h->n++; } }
static void hl_text(hl_t *h, const char *t) { sb_t s = hl_begin(h); sb_s(&s, t); hl_emit(h); }

static uint32_t icao(const uint8_t *b)                       /* dumphfdl parse_icao_hex: the three octets bit-reversed */
{
    uint32_t r = 0;
    for (int i = 0; i < 3; i++) { uint8_t v = b[i], x = 0; for (int k = 0; k < 8; k++) x |= (uint8_t)(((v >> k) & 1u) << (7 - k)); r |= (uint32_t)x << (8 * (2 - i)); }
    return r;
}

/* ACARS (after SOH): mode, registration (7), ack, label (2), block id, [STX [msg no (4), flight (6) on downlinks] text] ETX|ETB */
static void acars_lines(hl_t *h, const uint8_t *b, uint32_t n, int down)
{
    char c[260]; uint32_t k = 0, m = n < sizeof c ? n : sizeof c - 1, t;
    sb_t s;
    for (uint32_t i = 0; i < m; i++) c[i] = (char)(b[i] & 0x7F);
    if (m < 12) return;
    s = hl_begin(h); sb_s(&s, "ACARS ");
    for (k = 1; k < 8 && c[k] == ' '; k++) ;
    for (; k < 8; k++) sb_c(&s, c[k]);
    sb_c(&s, ' '); sb_c(&s, c[9]); sb_c(&s, c[10]); sb_c(&s, ' '); sb_c(&s, c[11]);
    t = 12;
    if (t < m && c[t] == 0x02) {
        t++;
        if (down && t + 10 <= m) {
            sb_c(&s, ' '); for (int i = 0; i < 4; i++) sb_c(&s, c[t + i]);
            sb_c(&s, ' '); for (int i = 4; i < 10; i++) if (c[t + i] != ' ') sb_c(&s, c[t + i]);
            t += 10;
        }
    } else t = m;
    hl_emit(h);
    s = hl_begin(h);
    for (; t < m && c[t] != 0x03 && c[t] != 0x17; t++) {
        char ch = c[t];
        if (ch == '\r' || ch == '\n') { hl_emit(h); s = hl_begin(h); continue; }
        if (ch < 0x20 || ch > 0x7E) ch = '.';
        if (s.n >= 43) { hl_emit(h); s = hl_begin(h); }
        sb_c(&s, ch);
    }
    hl_emit(h);
}

static void time_hms(sb_t *s, uint32_t t2) { uint32_t t = 2u * t2; sb_u(s, t / 3600u % 24u, 2); sb_c(s, ':'); sb_u(s, t / 60u % 60u, 2); sb_c(s, ':'); sb_u(s, t % 60u, 2); }
static void hfnpdu_lines(hl_t *h, const uint8_t *b, uint32_t n, int down)
{
    sb_t s;
    if (n < 2 || b[0] != 0xFF) return;
    switch (b[1]) {
    case 0xFF: if (n > 3 && b[2] == 0x01) acars_lines(h, b + 3, n - 3, down); return;
    case 0xD1: case 0xD5: {                                  /* performance / frequency data */
        if (n < (b[1] == 0xD1 ? 47u : 15u)) return;
        s = hl_begin(h); sb_s(&s, b[1] == 0xD1 ? "PERF " : "FREQ ");
        for (int i = 2; i < 8; i++) if (b[i] != ' ' && b[i] >= 0x20 && b[i] < 0x7F) sb_c(&s, (char)b[i]);
        sb_c(&s, ' ');
        sb_deg(&s, (int32_t)(b[8] | b[9] << 8 | (b[10] & 0xF) << 16), 'N', 'S'); sb_c(&s, ' ');
        sb_deg(&s, (int32_t)((b[10] & 0xF0) >> 4 | b[11] << 4 | b[12] << 12), 'E', 'W'); sb_c(&s, ' ');
        time_hms(&s, (uint32_t)(b[13] | b[14] << 8));
        hl_emit(h); return; }
    case 0xD0:
        if (n < 5) return;
        s = hl_begin(h); sb_s(&s, "SYSTABLE v"); sb_u(&s, (uint32_t)(b[3] >> 4 | b[4] << 4), 1); sb_c(&s, ' ');
        sb_u(&s, (b[2] & 0xFu) + 1u, 1); sb_c(&s, '/'); sb_u(&s, (b[2] >> 4) + 1u, 1); hl_emit(h); return;
    case 0xD2: hl_text(h, "SYSTABLE REQUEST"); return;
    case 0xDE: hl_text(h, "DELAYED ECHO"); return;
    default: return;
    }
}

static void lpdu_lines(hl_t *h, const uint8_t *b, uint32_t n, int down)
{
    sb_t s; const char *what = 0;
    if (n < 3 || !fcs_ok(b, n - 2)) { hl_text(h, "LPDU FCS error"); return; }
    n -= 2;
    switch (b[0]) {
    case 0x0D: case 0x1D: hfnpdu_lines(h, b + 1, n - 1, down); return;
    case 0x9F: case 0x5F:
        if (n < 8) return;
        s = hl_begin(h); sb_s(&s, b[0] == 0x9F ? "LOGON CONFIRM " : "LOGON RESUME CONFIRM ");
        sb_hex(&s, icao(b + 1), 6); sb_s(&s, " AC"); sb_u(&s, b[4], 1); hl_emit(h); return;
    case 0x8F: what = "LOGON REQ "; break;
    case 0xBF: what = "LOGON REQ DLS "; break;
    case 0x4F: what = "LOGON RESUME "; break;
    case 0x3F: what = "LOGOFF "; break;
    case 0x2F: what = "LOGON DENIED "; break;
    default: return;
    }
    if (n < 4) return;
    s = hl_begin(h); sb_s(&s, what); sb_hex(&s, icao(b + 1), 6); hl_emit(h);
}

/* SPDU / MPDU octets -> lines; returns the lines emitted, -1 when the header FCS fails */
int hfdl_pdu_lines(const uint8_t *b, uint32_t len, int m1, const digi_result_t *tmpl, digi_result_fn fn, void *user)
{
    hl_t h; sb_t s;
    (void)m1;
    h.r = *tmpl; h.fn = fn; h.user = user; h.n = 0;
    if (len < 3) return -1;
    if (!(b[0] & 1)) {                                       /* SPDU */
        uint32_t f[3]; int id[3];
        if (len < 66 || !fcs_ok(b, 64)) return -1;
        id[0] = b[1] & 0x7F; f[0] = (uint32_t)(b[54] >> 4 | b[55] << 4 | b[56] << 12);
        id[1] = b[57] & 0x7F; f[1] = (uint32_t)(b[58] | b[59] << 8 | (b[60] & 0xF) << 16);
        id[2] = (b[60] >> 4) | ((b[61] & 7) << 4); f[2] = (uint32_t)(b[61] >> 4 | b[62] << 4 | b[63] << 12);
        s = hl_begin(&h); sb_s(&s, "HFDL SQ GS"); sb_u(&s, (uint32_t)id[0], 1);
        if (hfdl_gs_name(id[0])) { sb_c(&s, ' '); sb_s(&s, hfdl_gs_name(id[0])); }
        hl_emit(&h);
        for (int g = 0; g < 3; g++) {
            if (!id[g] || !f[g]) continue;
            s = hl_begin(&h); sb_s(&s, "HFDL SQ GS"); sb_u(&s, (uint32_t)id[g], 1);
            for (int i = 0; i < 20; i++) if ((f[g] >> i) & 1u) {
                uint32_t k = hfdl_gs_freq_khz(id[g], i);
                if (s.n > 37) break;
                sb_c(&s, ' '); if (k) sb_u(&s, k, 1); else { sb_c(&s, '#'); sb_u(&s, (uint32_t)i, 1); }
            }
            hl_emit(&h);
        }
        return h.n;
    }
    if (b[0] & 2) {                                          /* downlink MPDU */
        uint32_t nl = (b[0] >> 2) & 0xFu, hdr = 6u + nl, p;
        if (len < hdr + 2u || !fcs_ok(b, hdr)) return -1;
        s = hl_begin(&h); sb_s(&s, "HFDL DN AC"); sb_u(&s, b[2], 1); sb_s(&s, ">GS"); sb_u(&s, b[1] & 0x7Fu, 1); hl_emit(&h);
        p = hdr + 2u;
        for (uint32_t i = 0; i < nl; i++) { uint32_t l = b[6 + i] + 1u; if (p + l > len) break; lpdu_lines(&h, b + p, l, 1); p += l; }
        return h.n;
    }
    {                                                        /* uplink MPDU */
        uint32_t nac = ((b[0] & 0x70u) >> 4) + 1u, hdr = 2, p;
        for (uint32_t i = 0; i < nac; i++) { if (len < hdr + 2u) return -1; hdr += 2u + (b[hdr + 1] >> 4); }
        if (len < hdr + 2u || !fcs_ok(b, hdr)) return -1;
        p = hdr + 2u;
        for (uint32_t a = 0, q = 2; a < nac; a++) {
            uint32_t ac = b[q], nl = b[q + 1] >> 4;
            s = hl_begin(&h); sb_s(&s, "HFDL UP GS"); sb_u(&s, b[1] & 0x7Fu, 1); sb_s(&s, ">AC"); sb_u(&s, ac, 1); hl_emit(&h);
            for (uint32_t i = 0; i < nl; i++) { uint32_t l = b[q + 2 + i] + 1u; if (p + l > len) break; lpdu_lines(&h, b + p, l, 0); p += l; }
            q += 2u + nl;
        }
        return h.n;
    }
}

/* ------------------------------------------------------------------------------------------------- the receiver */
#define HF_IN_RING   8192u              /* audio from feed() */
#define HF_CR        32768u             /* mixed complex audio, 4.1 s */
#define HF_RR        2048u              /* the 5400 S/s search grid */
#define HF_NPH       64u                /* matched-filter phases */
#define HF_NT        36u                /* taps: samples floor(t) - 17 .. floor(t) + 18 */
#define HF_A1        (3u * 126u)        /* grid samples from A1's first to last symbol */
#define HF_TH1       0.16f              /* A metric (pieces): acquire */
#define HF_TH2       0.12f              /* the second A */
#define HF_MAXBITS   7560u
#define HF_MAXCOD    15120u
#define HF_LLR       3.0f               /* LLR -> soft scale */
/* work per ms of step() budget on the A9 (192 MIPS, tools/ref/hfdl/icount.sh): grid samples, frame symbols, Viterbi bits */
#define HF_GRID_MS   600u
#define HF_SYM_MS    300u
#define HF_VIT_MS    140u

enum { S_SEARCH = 0, S_FRAME, S_DECODE };
typedef struct {
    digi_x_cfg_t cfg;
    int16_t  in[HF_IN_RING]; uint32_t in_rd, in_wr;
    float    cre[HF_CR], cim[HF_CR]; uint32_t ns;               /* mixed samples written (absolute count) */
    float    mf[HF_NPH][HF_NT];
    float    mixc[50], mixs[50];
    /* search grid */
    float    rre[HF_RR], rim[HF_RR]; uint32_t rr_n[HF_RR]; uint8_t rr_r[HF_RR];
    float    rm[HF_RR];                                         /* A metric per grid sample (as A1 start) */
    float    ee[3], ee2[3], pr[3], pi[3]; uint32_t ek[3]; uint8_t ev[3];   /* the gate's running sums per chain (k mod 3) */
    uint32_t gk, gn, gr;                                       /* next grid sample: index, time n + r / 27 */
    uint32_t sk;                                               /* next A1 candidate to test */
    int      peak; uint32_t pk; float pv;                      /* candidate peak */
    int      state;
    /* frame */
    uint32_t t0n; float t0f;                                   /* A1 symbol 0 time (input samples) */
    uint32_t j;                                                /* next symbol */
    float    ab_re[254], ab_im[254];                           /* A1 A2 (then M1: first 127) */
    float    hr, hi, h2;                                       /* channel (derotated domain), |h|^2 average */
    uint32_t ph, w;                                            /* derotation phase / step (2^32 = one turn) */
    float    wf;                                               /* step, radians / symbol */
    float    sig2;                                             /* noise variance */
    float    pr_re[15], pr_im[15];                             /* the T being received */
    float    hb_re, hb_im; uint32_t hb_c;                      /* the previous T's channel, its centre symbol */
    float    seg_re[30], seg_im[30];
    int      m1, ar, segs, cr; float q_m1, ferr, snr_acc; uint32_t snr_n;
    uint32_t dsym;                                             /* data symbols so far */
    uint32_t nsoft;
    int32_t  drow, dcol, dcols;                                 /* the deinterleaver's push cursor (dumphfdl's order), columns */
    int16_t  vin[HF_MAXCOD];
    uint64_t dec[HF_MAXBITS];
    hv_t     v; uint32_t nbits;
    uint8_t  pdu[HF_MAXBITS / 8u + 1u];
    uint32_t frames, bad;
} hf_t;

void (*hfdl_pdu_tap)(const uint8_t *pdu, uint32_t len, int m1);   /* (tests) every frame's octets after the Viterbi */

static float rrc(float t)                                      /* t in symbols, alpha 0.35 */
{
    const float a = 0.35f, pi = 3.14159265f;
    float x = 4.0f * a * t;
    if (dm_fabsf(t) < 1e-6f) return 1.0f - a + 4.0f * a / pi;
    if (dm_fabsf(dm_fabsf(x) - 1.0f) < 1e-4f)
        return a / 1.41421356f * ((1.0f + 2.0f / pi) * dm_sinf(pi / (4.0f * a)) + (1.0f - 2.0f / pi) * dm_cosf(pi / (4.0f * a)));
    return (dm_sinf(pi * t * (1.0f - a)) + x * dm_cosf(pi * t * (1.0f + a))) / (pi * t * (1.0f - x * x));
}

static int hf_init(void *st, const digi_x_cfg_t *cfg)
{
    hf_t *s = (hf_t *)st;
    memset(s, 0, sizeof *s);
    s->cfg = *cfg;
    for (uint32_t p = 0; p < HF_NPH; p++) {
        float sum = 0.0f;
        for (uint32_t k = 0; k < HF_NT; k++) { s->mf[p][k] = rrc(((float)k - 17.0f - (float)p / (float)HF_NPH) * (1800.0f / 8000.0f)); sum += s->mf[p][k]; }
        for (uint32_t k = 0; k < HF_NT; k++) s->mf[p][k] /= sum;
    }
    for (int i = 0; i < 50; i++) { float sn, c; dm_sincos_u32((uint32_t)((uint64_t)(50u - (uint32_t)(9 * i) % 50u) % 50u * 0x100000000ull / 50u), &sn, &c); s->mixc[i] = c; s->mixs[i] = sn; }
    hv_tables();
    s->gk = 0; s->gn = 0; s->gr = 0; s->sk = 0;
    return 0;
}

static void hf_feed(void *st, const int16_t *x, uint32_t n)
{
    hf_t *s = (hf_t *)st;
    for (uint32_t i = 0; i < n; i++) {
        if (s->in_wr - s->in_rd >= HF_IN_RING) s->in_rd++;      /* overrun: the oldest goes */
        s->in[s->in_wr++ & (HF_IN_RING - 1u)] = x[i];
    }
}

/* the matched filter at time n + f (0 <= f < 1): taps k0 .. k0 + nt - 1 of the 36 (the samples n - 17 + k); the frame's
 * symbols take all 36 (+-4 symbols), the search grid the middle 20 (+-2.2 symbols: enough to find A) */
static void mf_at_n(const hf_t *s, uint32_t n, float f, uint32_t k0, uint32_t nt, float *re, float *im)
{
    uint32_t p = (uint32_t)(f * (float)HF_NPH + 0.5f);
    float ar = 0.0f, ai = 0.0f;
    if (p >= HF_NPH) { p -= HF_NPH; n++; }
    const float *h = s->mf[p] + k0;
    uint32_t b = (n - 17u + k0) & (HF_CR - 1u);
    if (b + nt <= HF_CR) {
        const float *xr = s->cre + b, *xi = s->cim + b;
        for (uint32_t k = 0; k < nt; k++) { ar += h[k] * xr[k]; ai += h[k] * xi[k]; }
    } else
        for (uint32_t k = 0; k < nt; k++) { uint32_t i = (b + k) & (HF_CR - 1u); ar += h[k] * s->cre[i]; ai += h[k] * s->cim[i]; }
    *re = ar; *im = ai;
}
static void mf_at(const hf_t *s, uint32_t n, float f, float *re, float *im) { mf_at_n(s, n, f, 0, HF_NT, re, im); }

/* the A metric of grid sample k as A1's first symbol: four pieces, sum |piece|^2 / (energy x 32); e = the energy of the 127
 * samples (a_energy, or the running sums of a_metric_run) */
static float a_energy(const hf_t *s, uint32_t k)
{
    float e = 0.0f;
    for (uint32_t j = 0; j < 127u; j++) { uint32_t i = (k + 3u * j) & (HF_RR - 1u); e += s->rre[i] * s->rre[i] + s->rim[i] * s->rim[i]; }
    return e;
}
static float a_metric(const hf_t *s, uint32_t k, float e)
{
    static const uint8_t seg[5] = { 0, 32, 64, 96, 127 };
    float m = 0.0f;
    for (int g = 0; g < 4; g++) {
        float cr = 0.0f, ci = 0.0f;
        for (uint32_t j = seg[g]; j < seg[g + 1]; j++) {
            uint32_t i = (k + 3u * j) & (HF_RR - 1u);
            if (hfdl_tab_A[j]) { cr -= s->rre[i]; ci -= s->rim[i]; } else { cr += s->rre[i]; ci += s->rim[i]; }
        }
        m += cr * cr + ci * ci;
    }
    return e > 0.0f ? m / (e * 32.0f) : 0.0f;
}
/* the candidates in order.  A gate first: A1 and A2 are the same 127 symbols, so the delay-and-correlate sum
 * P = sum r[k + 3j] conj(r[k + 3j + 381]) is large there whatever the frequency; |P|^2 / (E1 E2) (E1, E2 the two windows'
 * energies) is ~1/127 on noise.  P, E1, E2 are running sums per chain (k mod 3), recomputed exactly every 256 grid samples; the
 * A correlation itself (127 additions) runs only where the gate opens (steady tones open it too: the correlation rejects them). */
#define HF_GATE 0.04f
static float r2(const hf_t *s, uint32_t a) { a &= HF_RR - 1u; return s->rre[a] * s->rre[a] + s->rim[a] * s->rim[a]; }
static void dc_term(const hf_t *s, uint32_t a, float *pr, float *pi_)
{
    uint32_t x = a & (HF_RR - 1u), y = (a + 381u) & (HF_RR - 1u);
    *pr = s->rre[x] * s->rre[y] + s->rim[x] * s->rim[y]; *pi_ = s->rim[x] * s->rre[y] - s->rre[x] * s->rim[y];
}
static float a_metric_run(hf_t *s, uint32_t k)
{
    uint32_t c = k % 3u;
    float g, tr, ti;
    if (s->ev[c] && s->ek[c] + 3u == k && (k >> 8) == (s->ek[c] >> 8)) {
        s->ee[c] += r2(s, k + 378u) - r2(s, k - 3u);
        s->ee2[c] += r2(s, k + 759u) - r2(s, k + 378u);
        dc_term(s, k + 378u, &tr, &ti); s->pr[c] += tr; s->pi[c] += ti;
        dc_term(s, k - 3u, &tr, &ti); s->pr[c] -= tr; s->pi[c] -= ti;
    } else {
        s->ee[c] = a_energy(s, k); s->ee2[c] = a_energy(s, k + 381u); s->pr[c] = s->pi[c] = 0.0f;
        for (uint32_t j = 0; j < 127u; j++) { dc_term(s, k + 3u * j, &tr, &ti); s->pr[c] += tr; s->pi[c] += ti; }
    }
    s->ek[c] = k; s->ev[c] = 1;
    g = s->pr[c] * s->pr[c] + s->pi[c] * s->pi[c];
    if (!(g > HF_GATE * s->ee[c] * s->ee2[c])) return 0.0f;
    return a_metric(s, k, s->ee[c]);
}

static void cmul_conj(float ar, float ai, float br, float bi, float *r, float *i) { *r = ar * br + ai * bi; *i = ai * br - ar * bi; }   /* a * conj(b) */
static uint32_t rad2u(float w)              /* radians (any) -> 2^32 turns */
{
    float t = w * (1.0f / 6.28318531f);
    t -= dm_floorf(t + 0.5f);
    return (uint32_t)(int32_t)(t * 4294967296.0f);
}

static void sym_time(const hf_t *s, uint32_t j, uint32_t *n, float *f)
{
    uint32_t q = 40u * j / 9u, r = 40u * j % 9u;
    float fr = s->t0f + (float)r / 9.0f;
    *n = s->t0n + q; if (fr >= 1.0f) { fr -= 1.0f; (*n)++; }
    *f = fr;
}

static void frame_abort(hf_t *s) { s->state = S_SEARCH; s->peak = 0; }

/* the channel / noise from one T block (derotated symbols), the frequency loop */
static void probe(hf_t *s, uint32_t centre)
{
    float hr = 0.0f, hi = 0.0f, e = 0.0f;
    for (int i = 0; i < 15; i++) { float t = hfdl_tab_T[i] ? -1.0f : 1.0f; hr += t * s->pr_re[i]; hi += t * s->pr_im[i]; }
    hr *= (1.0f / 15.0f); hi *= (1.0f / 15.0f);
    for (int i = 0; i < 15; i++) { float t = hfdl_tab_T[i] ? -1.0f : 1.0f, dr = s->pr_re[i] - t * hr, di = s->pr_im[i] - t * hi; e += dr * dr + di * di; }
    e *= (1.0f / 14.0f);
    s->sig2 = 0.85f * s->sig2 + 0.15f * e;
    {
        float cr, ci, d; cmul_conj(hr, hi, s->hb_re, s->hb_im, &cr, &ci);
        d = dm_atan2f(ci, cr) / (float)(centre - s->hb_c);
        s->wf += 0.5f * d; s->w = rad2u(s->wf);
    }
    s->hb_re = hr; s->hb_im = hi; s->hb_c = centre;
    s->snr_acc += (hr * hr + hi * hi) / (s->sig2 > 1e-20f ? s->sig2 : 1e-20f); s->snr_n++;
}

/* one soft bit in arrival order: dumphfdl's push walk (row + 1, column - shift); the cell (row, col) is read by the pop walk (rows
 * by 9, columns by 1 every 40) as pop index 40 col + 9 row mod 40 (9 = 9^-1 mod 40): stored there directly, as Viterbi input (rate
 * 1/4: the two copies of a coded bit are pop indices 2i, 2i + 1: summed) */
static void deint_push(hf_t *s, int v)
{
    uint32_t k = 40u * (uint32_t)s->dcol + (9u * (uint32_t)s->drow) % 40u;
    if (s->cr == 4) s->vin[k >> 1] = (int16_t)(s->vin[k >> 1] + v); else s->vin[k] = (int16_t)v;
    s->nsoft++;
    if (++s->drow == (int32_t)HD_ROWS) { s->drow = 0; s->dcol++; }
    s->dcol -= HR_SH[s->m1]; if (s->dcol < 0) s->dcol += s->dcols;
}

/* 30 data symbols between the T before (hb_*, saved in a, b) and the one just received: soft bits */
static void data_segment(hf_t *s, float br, float bi, float ar_, float ai_)
{
    uint32_t M = 1u << s->ar; float pr[8], pi_[8];
    for (uint32_t k = 0; k < M; k++) hfdl_psk_point(s->ar, k, &pr[k], &pi_[k]);
    float sc = 2.0f / (s->sig2 > 1e-20f ? s->sig2 : 1e-20f) * HF_LLR;
    for (int i = 0; i < 30; i++, s->dsym++) {
        float w = ((float)i + 8.0f) / 45.0f, hr = br + (ar_ - br) * w, hi = bi + (ai_ - bi) * w, yr, yi;
        float zr = s->seg_re[i], zi = s->seg_im[i];
        if (hfdl_tab_scr[s->dsym % 120u]) { zr = -zr; zi = -zi; }
        cmul_conj(zr, zi, hr, hi, &yr, &yi);                   /* y = z conj(h) */
        float c[8];
        for (uint32_t k = 0; k < M; k++) c[k] = yr * pr[k] + yi * pi_[k];
        for (int b = s->ar - 1; b >= 0; b--) {                 /* MSB (the first bit) first */
            float m0 = -1e30f, m1 = -1e30f;
            for (uint32_t k = 0; k < M; k++) { if ((k >> b) & 1u) { if (c[k] > m1) m1 = c[k]; } else if (c[k] > m0) m0 = c[k]; }
            float l = (m0 - m1) * sc;
            int v = l > 127.0f ? 127 : l < -127.0f ? -127 : dm_iround(l);
            deint_push(s, v);
        }
    }
}

static void frame_start_decode(hf_t *s)
{
    uint32_t n = (uint32_t)s->segs * 30u * (uint32_t)s->ar;
    if (s->nsoft != n) { frame_abort(s); return; }
    s->nbits = n / (uint32_t)s->cr;
    hv_init(&s->v);
    s->state = S_DECODE;
}

static void frame_finish(hf_t *s)
{
    digi_result_t t; int rc; uint32_t no = (s->nbits + 7u) / 8u;
    hv_trace(&s->v, s->dec, s->nbits, 0, s->pdu, 1);
    if (hfdl_pdu_tap) hfdl_pdu_tap(s->pdu, no, s->m1);
    memset(&t, 0, sizeof t);
    t.mode = DIGI_X; t.freq_hz = 1440.0f + s->ferr; t.quality = (int16_t)(s->q_m1 * 100.0f + 0.5f);
    t.aux = 1800 * s->ar / s->cr * 30 / 45; t.flags = (uint8_t)s->m1;
    { float es = s->snr_n ? s->snr_acc / (float)s->snr_n : 0.0f; t.snr_db = 10.0f * dm_log10f(es * (1800.0f / 2500.0f) + 1e-6f); }
    rc = hfdl_pdu_lines(s->pdu, no, s->m1, &t, s->cfg.on_result, s->cfg.user);
    if (rc < 0) s->bad++; else s->frames++;
    s->state = S_SEARCH; s->peak = 0;
}

/* A1 + A2 received: frequency, channel; 0 = go on, -1 = not a frame */
static int after_a(hf_t *s)
{
    static const uint8_t seg[9] = { 0, 32, 64, 96, 127, 159, 191, 223, 254 };
    float cr[8], ci[8], sr = 0.0f, si = 0.0f, w1, w2;
    for (int g = 0; g < 8; g++) {
        float a = 0.0f, b = 0.0f;
        for (uint32_t j = seg[g]; j < seg[g + 1]; j++) { float t = hfdl_tab_A[j % 127u] ? -1.0f : 1.0f; a += t * s->ab_re[j]; b += t * s->ab_im[j]; }
        cr[g] = a; ci[g] = b;
    }
    for (int g = 0; g < 7; g++) { float r, i; cmul_conj(cr[g + 1], ci[g + 1], cr[g], ci[g], &r, &i); sr += r; si += i; }
    w1 = dm_atan2f(si, sr) / 31.75f;
    /* refine: A1 vs A2 coherent, derotated by w1 */
    {
        float c1r = 0, c1i = 0, c2r = 0, c2i = 0, r, i;
        for (uint32_t j = 0; j < 254u; j++) {
            float sn, c, t = hfdl_tab_A[j % 127u] ? -1.0f : 1.0f, zr, zi;
            dm_sincos_u32(rad2u(-w1 * (float)j), &sn, &c);
            zr = s->ab_re[j] * c - s->ab_im[j] * sn; zi = s->ab_re[j] * sn + s->ab_im[j] * c;
            if (j < 127u) { c1r += t * zr; c1i += t * zi; } else { c2r += t * zr; c2i += t * zi; }
        }
        cmul_conj(c2r, c2i, c1r, c1i, &r, &i);
        w2 = w1 + dm_atan2f(i, r) / 127.0f;
    }
    /* derotate A1 A2 by w2: the channel, the noise */
    {
        float hr = 0, hi = 0, e = 0, e2 = 0;
        for (uint32_t j = 0; j < 254u; j++) {
            float sn, c, zr, zi;
            dm_sincos_u32(rad2u(-w2 * (float)j), &sn, &c);
            zr = s->ab_re[j] * c - s->ab_im[j] * sn; zi = s->ab_re[j] * sn + s->ab_im[j] * c;
            s->ab_re[j] = zr; s->ab_im[j] = zi;
            float t = hfdl_tab_A[j % 127u] ? -1.0f : 1.0f; hr += t * zr; hi += t * zi; e2 += zr * zr + zi * zi;
        }
        hr /= 254.0f; hi /= 254.0f;
        for (uint32_t j = 0; j < 254u; j++) { float t = hfdl_tab_A[j % 127u] ? -1.0f : 1.0f, dr = s->ab_re[j] - t * hr, di = s->ab_im[j] - t * hi; e += dr * dr + di * di; }
        e /= 253.0f;
        if (hr * hr + hi * hi < 0.5f * e2 / 254.0f * 0.2f) return -1;      /* (coherence far too low) */
        s->hr = hr; s->hi = hi; s->sig2 = e; s->hb_re = hr; s->hb_im = hi; s->hb_c = 127u;
    }
    s->wf = w2; s->w = rad2u(w2); s->ph = rad2u(w2 * 254.0f);
    s->ferr = w2 * 1800.0f / 6.28318531f;
    return 0;
}

/* M1 received (in ab_*[0..126], derotated): the rate */
static int after_m1(hf_t *s)
{
    float best = 0.0f, second = 0.0f, nrm = 0.0f; int bi = -1;
    float y[127];
    for (int i = 0; i < 127; i++) { float r, q; cmul_conj(s->ab_re[i], s->ab_im[i], s->hr, s->hi, &r, &q); y[i] = r; nrm += dm_fabsf(r); }
    if (nrm <= 0.0f) return -1;
    for (int m = 0; m < 8; m++) {
        float c = 0.0f;
        for (int i = 0; i < 127; i++) c += hfdl_tab_M1[(hfdl_tab_mshift[m] + i) % 127] ? -y[i] : y[i];
        c /= nrm;
        if (c > best) { second = best; best = c; bi = m; } else if (c > second) second = c;
    }
    if (bi < 0 || best < 0.45f || best - second < 0.2f) return -1;
    s->m1 = bi; hfdl_rate(bi, &s->ar, &s->segs, &s->cr); s->q_m1 = best;
    return 0;
}

/* one symbol of the acquired frame */
static void frame_symbol(hf_t *s, float yr, float yi)
{
    uint32_t j = s->j++;
    float zr = yr, zi = yi;
    if (j < 254u) { s->ab_re[j] = yr; s->ab_im[j] = yi; if (j == 253u && after_a(s)) frame_abort(s); return; }
    { float sn, c; dm_sincos_u32((uint32_t)(0u - s->ph), &sn, &c); zr = yr * c - yi * sn; zi = yr * sn + yi * c; s->ph += s->w; }
    if (j < 381u) { s->ab_re[j - 254u] = zr; s->ab_im[j - 254u] = zi; if (j == 380u && after_m1(s)) frame_abort(s); return; }
    if (j < 396u) return;                                       /* M2 */
    if (j < 531u) {                                             /* 9 T */
        uint32_t k = (j - 396u) % 15u;
        s->pr_re[k] = zr; s->pr_im[k] = zi;
        if (k == 14u) probe(s, j - 7u);
        if (j == 530u) { s->dsym = 0; s->nsoft = 0; s->drow = 0; s->dcol = 0; s->dcols = (int32_t)((uint32_t)s->segs * 30u * (uint32_t)s->ar / HD_ROWS); memset(s->vin, 0, sizeof s->vin); }
        return;
    }
    {
        uint32_t r = (j - 531u) % 45u, sg = (j - 531u) / 45u;
        if (r < 30u) { s->seg_re[r] = zr; s->seg_im[r] = zi; return; }
        s->pr_re[r - 30u] = zr; s->pr_im[r - 30u] = zi;
        if (r == 44u) {
            float br = s->hb_re, bi = s->hb_im;
            probe(s, j - 7u);
            data_segment(s, br, bi, s->hb_re, s->hb_im);
            if (sg + 1u == (uint32_t)s->segs) frame_start_decode(s);
        }
    }
}

static int hf_step(void *st, uint32_t budget_us)
{
    hf_t *s = (hf_t *)st;
    uint32_t units = budget_us / 1000u + 1u;
    int more = 0;
    /* 1. audio -> mixed complex (all of it: O(n)) */
    while (s->in_rd != s->in_wr) {
        float x = (float)s->in[s->in_rd++ & (HF_IN_RING - 1u)] * (1.0f / 32768.0f);
        uint32_t i = s->ns & (HF_CR - 1u), m = s->ns % 50u;
        s->cre[i] = x * s->mixc[m]; s->cim[i] = x * s->mixs[m]; s->ns++;
    }
    if (s->state == S_SEARCH) {
        uint32_t lim = HF_GRID_MS * units;
        /* 2. the search grid (5400 S/s) */
        if (s->ns - s->gn > HF_CR - 4096u) { s->gn = s->ns - 2048u; s->gr = 0; s->sk = s->gk; s->peak = 0; }   /* far behind: skip ahead */
        while (s->gn + 19u < s->ns) {
            uint32_t i = s->gk & (HF_RR - 1u);
            if (!lim--) { more = 1; break; }
            mf_at_n(s, s->gn, (float)s->gr / 27.0f, 8u, 20u, &s->rre[i], &s->rim[i]);
            s->rr_n[i] = s->gn; s->rr_r[i] = (uint8_t)s->gr;
            s->gk++; s->gr += 40u; while (s->gr >= 27u) { s->gr -= 27u; s->gn++; }
        }
        /* 3. A1 candidates, A2 confirmation */
        while (s->state == S_SEARCH && s->sk + 760u < s->gk) {        /* (the gate looks 759 grid samples ahead) */
            uint32_t k = s->sk;
            if (s->gk - k > HF_RR - 8u) { s->sk = s->gk - 761u; s->peak = 0; continue; }
            if (s->peak && k >= s->pk + 3u) {
                uint32_t k2 = s->pk + 381u;
                if (k2 + HF_A1 >= s->gk) break;                 /* (wait for it) */
                float m2 = a_metric(s, k2, a_energy(s, k2));
                s->peak = 0; s->sk = s->pk + 3u;
                if (m2 > HF_TH2) {
                    float mm = s->rm[(s->pk - 1u) & (HF_RR - 1u)], m0 = s->pv, mp = s->rm[(s->pk + 1u) & (HF_RR - 1u)], tau = 0.0f, d = mm - 2.0f * m0 + mp;
                    uint32_t i = s->pk & (HF_RR - 1u), n = s->rr_n[i];
                    float t;
                    if (d < 0.0f) { tau = 0.5f * (mm - mp) / d; if (tau > 0.5f) tau = 0.5f; if (tau < -0.5f) tau = -0.5f; }
                    t = (float)s->rr_r[i] / 27.0f + tau * (40.0f / 27.0f);
                    while (t < 0.0f) { t += 1.0f; n--; }
                    while (t >= 1.0f) { t -= 1.0f; n++; }
                    s->t0n = n; s->t0f = t; s->j = 0; s->state = S_FRAME;
                    s->snr_acc = 0.0f; s->snr_n = 0;
                    more = 1;
                }
                continue;
            }
            float m = a_metric_run(s, k);
            s->rm[k & (HF_RR - 1u)] = m;
            if (m > HF_TH1 && (!s->peak || m > s->pv)) { s->peak = 1; s->pk = k; s->pv = m; }
            s->sk++;
        }
    }
    if (s->state == S_FRAME) {
        uint32_t lim = HF_SYM_MS * units;
        while (s->state == S_FRAME) {
            uint32_t n; float f, yr, yi;
            sym_time(s, s->j, &n, &f);
            if (n + 19u >= s->ns) break;
            if (s->ns - n > HF_CR - 64u) { frame_abort(s); break; }   /* fell behind the ring */
            if (!lim--) { more = 1; break; }
            mf_at(s, n, f, &yr, &yi);
            frame_symbol(s, yr, yi);
        }
        if (s->state != S_FRAME) more = 1;
    }
    if (s->state == S_DECODE) {
        uint32_t k = HF_VIT_MS * units, left = s->nbits - s->v.i;
        if (left) {                                             /* the forward pass in pieces, the traceback in a step of its own */
            if (k > left) k = left;
            hv_run(&s->v, s->vin, k, s->dec);
        } else {
            uint32_t n; float f;
            frame_finish(s);
            sym_time(s, s->j, &n, &f);                          /* search on from the frame's end */
            if (n > s->gn) { s->gn = n; s->gr = 0; s->sk = s->gk; }
        }
        more = 1;
    }
    return more ? DIGI_BUSY : DIGI_IDLE;
}

const digi_xmode_t digi_xmode_hfdl = {
    .name = "hfdl", .input = DIGI_X_AUDIO, .nsub = 1, .iq_rate_min = 0, .state_bytes = sizeof(hf_t),
    .init = hf_init, .feed_iq = 0, .feed_audio = hf_feed, .step = hf_step,
};
