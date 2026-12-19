/* test_hfdl.c - host tests of the HFDL receiver (dec_hfdl.c; digi_x.h).
 * Usage: test_hfdl [name ...] (default: all but the sweeps and xcheck_gen).  Built by main/digi/src/xstage/hf/build_hfdl.sh (gcc:13).
 *
 * The transmitter here is our own (ARINC 635 frame as dumphfdl's receiver expects it, the tables of dec_hfdl.c): prekey, A, A,
 * M1, M2, 9 x T, then 72 / 168 segments of 30 data + 15 T symbols at 1800 Bd, root-raised-cosine (alpha 0.35) pulses on a 1440 Hz
 * carrier in the USB audio (8 kS/s).  Reference vectors: the output of tools/ref/hfdl/hfdlref --probe (dumphfdl bb7234bd compiled
 * with liquid-dsp 1.7.0); xcheck_gen writes the same signals as 16 kS/s complex baseband for hfdlref (tools/ref/hfdl/xcheck.sh). */
#include "th.h"
#include "digi_x.h"
#include <complex.h>

/* ---------------------------------------------------------------------------------------------------- dec_hfdl.c */
extern const digi_xmode_t digi_xmode_hfdl;
extern const uint8_t hfdl_tab_A[127], hfdl_tab_M1[127], hfdl_tab_T[15], hfdl_tab_scr[120], hfdl_tab_mshift[8];
void hfdl_conv_encode(const uint8_t *in, uint32_t n, uint8_t *out);
uint32_t hfdl_viterbi_work(uint32_t n);
int32_t hfdl_viterbi(const int16_t *soft, uint32_t n, int end_zero, uint8_t *out, void *work, uint32_t work_bytes);
uint16_t hfdl_fcs(const uint8_t *buf, uint32_t len);
int hfdl_rate(int m1, int *arity, int *segs, int *code_rate);
uint32_t hfdl_deint_perm(int m1, uint16_t *perm);
void hfdl_psk_point(int arity, unsigned idx, float *re, float *im);
int hfdl_pdu_lines(const uint8_t *pdu, uint32_t len, int m1, const digi_result_t *tmpl, digi_result_fn fn, void *user);
const char *hfdl_gs_name(int id);
uint32_t hfdl_gs_freq_khz(int id, int i);
uint32_t hfdl_dial_khz(int i);
extern void (*hfdl_pdu_tap)(const uint8_t *pdu, uint32_t len, int m1);

static th_results_t res;
static uint8_t state[1024 * 1024] __attribute__((aligned(8)));

static int only(int argc, char **argv, const char *name)
{
    if (argc < 2) return !strstr(name, "sweep") && !strstr(name, "xcheck");
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], name)) return 1;
    return 0;
}
static int bitstr_eq(const uint8_t *b, int n, const char *s)
{
    if ((int)strlen(s) != n) return 0;
    for (int i = 0; i < n; i++) if (b[i] != (uint8_t)(s[i] - '0')) return 0;
    return 1;
}

/* ----------------------------------------------------------------------------------------------------- tables */
static void t_hfdl_tables(void)
{
    /* hfdlref --probe (dumphfdl hfdl.c with liquid-dsp 1.7.0): A and M1 (shift 72) in transmit order, the descrambler */
    CHECK(bitstr_eq(hfdl_tab_A, 127, "0101101110111100011101000101011100000011110110011000100100111001111100100000100011010101001101101001010000101100001100101111111"), "A");
    { uint8_t m[127]; for (int i = 0; i < 127; i++) m[i] = hfdl_tab_M1[(hfdl_tab_mshift[0] + i) % 127];
      CHECK(bitstr_eq(m, 127, "0110000010101011010010010100111100100011010100001111111011101101111010001011001011111000100000011001101100011100111010111000010"), "M1 shift 0"); }
    CHECK(bitstr_eq(hfdl_tab_scr, 120, "000100110001101111000100001001010000111110001100000101011110111111001101011010101110110010011001011011100010001101101000"), "scrambler");
    CHECK(bitstr_eq(hfdl_tab_T, 15, "000100110101111"), "T");
    /* the deinterleaver: pop index -> push index, FNV-1a of the whole permutation as hfdlref prints it */
    { static uint16_t p[15120]; static const struct { int m1; uint32_t n, fnv; uint16_t first[12]; } dv[2] = {
        { 0, 2160, 0x7979d055u, { 0, 369, 738, 1107, 1476, 2125, 334, 703, 1072, 1721, 2090, 299 } },
        { 4, 5040, 0xb13cd915u, { 0, 4689, 4338, 3987, 3636, 2605, 2254, 1903, 1552, 521, 170, 4859 } } };
      for (int k = 0; k < 2; k++) {
          uint32_t n = hfdl_deint_perm(dv[k].m1, p), h = 2166136261u; int ok = n == dv[k].n;
          for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
          for (int i = 0; i < 12; i++) ok &= p[i] == dv[k].first[i];
          CHECK(ok && h == dv[k].fnv, "deinterleaver M1 %d: n %u fnv %08x", dv[k].m1, n, h);
      }
      CHECK(hfdl_deint_perm(3, p) == 6480 && hfdl_deint_perm(7, p) == 15120, "deinterleaver sizes"); }
    /* liquid-dsp's PSK maps (symbol index -> point; the index's MSB is the first bit) */
    { static const float q4[4][2] = { { 1, 0 }, { 0, 1 }, { 0, -1 }, { -1, 0 } };
      static const float q8[8][2] = { { 1, 0 }, { .7071068f, .7071068f }, { -.7071068f, .7071068f }, { 0, 1 }, { .7071068f, -.7071068f }, { 0, -1 }, { -1, 0 }, { -.7071068f, -.7071068f } };
      int ok = 1; float re, im;
      hfdl_psk_point(1, 0, &re, &im); ok &= fabsf(re - 1) < 1e-5f && fabsf(im) < 1e-5f;
      hfdl_psk_point(1, 1, &re, &im); ok &= fabsf(re + 1) < 1e-5f && fabsf(im) < 1e-5f;
      for (int i = 0; i < 4; i++) { hfdl_psk_point(2, (unsigned)i, &re, &im); ok &= fabsf(re - q4[i][0]) < 1e-5f && fabsf(im - q4[i][1]) < 1e-5f; }
      for (int i = 0; i < 8; i++) { hfdl_psk_point(3, (unsigned)i, &re, &im); ok &= fabsf(re - q8[i][0]) < 1e-5f && fabsf(im - q8[i][1]) < 1e-5f; }
      CHECK(ok, "PSK maps"); }
    /* FCS: CRC-16/X-25 (dumphfdl crc.c crc16_ccitt(.., 0xFFFF) ^ 0xFFFF), check value of "123456789" */
    CHECK(hfdl_fcs((const uint8_t *)"123456789", 9) == 0x906Eu, "fcs %04x", hfdl_fcs((const uint8_t *)"123456789", 9));
    /* rates */
    { int a, s, c, ok = 1; static const int want[8][3] = { { 1, 72, 4 }, { 1, 72, 2 }, { 2, 72, 2 }, { 3, 72, 2 }, { 1, 168, 4 }, { 1, 168, 2 }, { 2, 168, 2 }, { 3, 168, 2 } };
      for (int m = 0; m < 8; m++) { ok &= hfdl_rate(m, &a, &s, &c) == (int)(1800 * a / c * 30 / 45); ok &= a == want[m][0] && s == want[m][1] && c == want[m][2]; }
      CHECK(ok && hfdl_rate(8, &a, &s, &c) < 0, "rates"); }
    /* ground stations (dumphfdl etc/systable.conf version 52) */
    CHECK(!strcmp(hfdl_gs_name(7), "Shannon, Ireland") && hfdl_gs_freq_khz(7, 0) == 11384 && hfdl_gs_freq_khz(7, 7) == 2998 && !hfdl_gs_freq_khz(7, 8),
          "gs 7 %s", hfdl_gs_name(7));
    CHECK(!strcmp(hfdl_gs_name(17), "Canarias, Spain") && !hfdl_gs_name(12) && hfdl_gs_freq_khz(9, 18) == 2944, "gs table");
    { uint32_t prev = 0, n = 0, f; int ok = 1; for (int i = 0; (f = hfdl_dial_khz(i)); i++) { ok &= f > prev; prev = f; n++; }
      CHECK(ok && n > 60 && hfdl_dial_khz(0) == 2941 && prev == 21997, "dial list: %u, ascending", n); }
}

/* the K = 7 code: libfec's viterbi27 (dumphfdl): polynomials 0x6d then 0x4f on the register with the newest bit as the LSB */
static void t_hfdl_viterbi(void)
{
    enum { N = 1000 };
    static uint8_t in[N + 6], cw[2 * (N + 6)], out[N + 6]; static int16_t soft[2 * (N + 6)];
    static uint8_t work[(N + 6) * 64 + 1024] __attribute__((aligned(8)));
    th_rng_t r; th_seed(&r, 99);
    memset(in, 0, sizeof in); in[0] = 1; hfdl_conv_encode(in, 7, cw);
    { static const uint8_t g0[7] = { 1, 0, 1, 1, 0, 1, 1 }, g1[7] = { 1, 1, 1, 1, 0, 0, 1 }; int ok = 1;
      for (int i = 0; i < 7; i++) ok &= cw[2 * i] == g0[i] && cw[2 * i + 1] == g1[i];
      CHECK(ok, "impulse response 0x6d / 0x4f"); }
    CHECK(hfdl_viterbi_work(7560) <= 7566u * 8u + 1024u, "packed decisions: work %u", hfdl_viterbi_work(7560));
    for (int snr = 0; snr < 2; snr++) {
        double ebn0 = 3.0 + 2.0 * snr, sig = sqrt(1.0 / (2.0 * 0.5 * pow(10.0, ebn0 / 10.0)));
        long err = 0, bits = 0;
        for (int blk = 0; blk < 20; blk++) {
            for (int i = 0; i < N; i++) in[i] = th_uniform(&r) < 0.5;
            for (int i = N; i < N + 6; i++) in[i] = 0;
            hfdl_conv_encode(in, N + 6, cw);
            for (int i = 0; i < 2 * (N + 6); i++) { double y = (cw[i] ? -1.0 : 1.0) + sig * th_gauss(&r), q = y * 40.0; soft[i] = (int16_t)(q > 127 ? 127 : q < -127 ? -127 : q); }
            CHECK(hfdl_viterbi(soft, N + 6, snr, out, work, sizeof work) >= 0, "viterbi rc");
            for (int i = 0; i < N; i++) err += out[i] != in[i];
            bits += N;
        }
        printf("  hfdl viterbi Eb/N0 %.1f dB: BER %.5f\n", ebn0, (double)err / bits);
        if (ebn0 >= 4.9) CHECK((double)err / bits < 1e-3, "BER %.5f at %.1f dB", (double)err / bits, ebn0);
    }
}

/* ------------------------------------------------------------------------------------------------- PDU builders */
static uint32_t fcs_put(uint8_t *b, uint32_t n) { uint16_t c = hfdl_fcs(b, n); b[n] = (uint8_t)c; b[n + 1] = (uint8_t)(c >> 8); return n + 2; }
static uint8_t odd(char c) { uint8_t v = (uint8_t)c & 0x7F, p = 1; for (int i = 0; i < 7; i++) p ^= (v >> i) & 1; return (uint8_t)(v | (p << 7)); }
static uint32_t coord20(double deg) { return (uint32_t)(int32_t)lround(deg * (double)0x7ffff / 180.0) & 0xFFFFFu; }
static uint8_t rev8(uint8_t v) { uint8_t r = 0; for (int i = 0; i < 8; i++) r |= (uint8_t)(((v >> i) & 1) << (7 - i)); return r; }
static void icao_put(uint8_t *b, uint32_t icao) { for (int i = 0; i < 3; i++) b[i] = rev8((uint8_t)(icao >> (8 * (2 - i)))); }

/* SPDU (66 octets): gs id, systable version, the frequencies in use of three stations */
static uint32_t spdu(uint8_t *b, int gs, uint32_t f0, int gs1, uint32_t f1, int gs2, uint32_t f2)
{
    memset(b, 0, 66);
    b[0] = 0x00 | (1u << 2);                          /* SPDU, version 1 */
    b[1] = (uint8_t)(gs | 0x80);                      /* UTC synced */
    b[2] = 0x34; b[3] = 0x52;
    b[52] = 0x03; b[53] = 52; b[54] = (uint8_t)((f0 & 0xF) << 4); b[55] = (uint8_t)(f0 >> 4); b[56] = (uint8_t)(f0 >> 12);
    b[57] = (uint8_t)gs1; b[58] = (uint8_t)f1; b[59] = (uint8_t)(f1 >> 8); b[60] = (uint8_t)(((f1 >> 16) & 0xF) | ((gs2 & 0xF) << 4));
    b[61] = (uint8_t)(((gs2 >> 4) & 7) | ((f2 & 0xF) << 4)); b[62] = (uint8_t)(f2 >> 4); b[63] = (uint8_t)(f2 >> 12);
    return fcs_put(b, 64);
}
/* ACARS in an enveloped-data HFNPDU: SOH mode reg ack label blk STX [msgno flight] text ETX bcs bcs DEL (odd parity) */
static uint32_t acars(uint8_t *b, int down, const char *reg, const char *label, char blk, const char *msgno, const char *flt, const char *text)
{
    uint32_t n = 0; char r[8];
    snprintf(r, sizeof r, "%7s", reg);
    b[n++] = 0xFF; b[n++] = 0xFF; b[n++] = 0x01; b[n++] = odd('2');
    for (int i = 0; i < 7; i++) b[n++] = odd(r[i]);
    b[n++] = odd(0x15); b[n++] = odd(label[0]); b[n++] = odd(label[1]); b[n++] = odd(blk); b[n++] = odd(0x02);
    if (down) { for (int i = 0; i < 4; i++) b[n++] = odd(msgno[i]); for (int i = 0; i < 6; i++) b[n++] = odd(flt[i]); }
    for (const char *p = text; *p; p++) b[n++] = odd(*p);
    b[n++] = odd(0x03); b[n++] = 0x5A; b[n++] = 0xA5; b[n++] = 0x7F;
    return n;
}
static uint32_t lpdu_ud(uint8_t *b, const uint8_t *hfnpdu, uint32_t n) { b[0] = 0x0D; memcpy(b + 1, hfnpdu, n); return fcs_put(b, n + 1); }
/* uplink MPDU, one aircraft, the LPDUs given */
static uint32_t mpdu_up(uint8_t *b, int gs, int ac, int nl, const uint8_t *const *l, const uint32_t *ln)
{
    uint32_t n = 0;
    b[n++] = 0x01; b[n++] = (uint8_t)(gs | 0x80); b[n++] = (uint8_t)ac; b[n++] = (uint8_t)(nl << 4);
    for (int i = 0; i < nl; i++) b[n++] = (uint8_t)(ln[i] - 1);
    n = fcs_put(b, n);
    for (int i = 0; i < nl; i++) { memcpy(b + n, l[i], ln[i]); n += ln[i]; }
    return n;
}
static uint32_t mpdu_down(uint8_t *b, int gs, int ac, int nl, const uint8_t *const *l, const uint32_t *ln)
{
    uint32_t n = 0;
    b[n++] = (uint8_t)(0x03 | (nl << 2)); b[n++] = (uint8_t)gs; b[n++] = (uint8_t)ac; b[n++] = 0x12; b[n++] = 0x00; b[n++] = 0x00;
    for (int i = 0; i < nl; i++) b[n++] = (uint8_t)(ln[i] - 1);
    n = fcs_put(b, n);
    for (int i = 0; i < nl; i++) { memcpy(b + n, l[i], ln[i]); n += ln[i]; }
    return n;
}
static uint32_t perf(uint8_t *b, const char *flt, double lat, double lon, int h, int m, int s)
{
    uint32_t la = coord20(lat), lo = coord20(lon), t = (uint32_t)(h * 3600 + m * 60 + s) / 2u;
    memset(b, 0, 47);
    b[0] = 0xFF; b[1] = 0xD1; memcpy(b + 2, flt, 6);
    b[8] = (uint8_t)la; b[9] = (uint8_t)(la >> 8); b[10] = (uint8_t)(((la >> 16) & 0xF) | ((lo & 0xF) << 4)); b[11] = (uint8_t)(lo >> 4); b[12] = (uint8_t)(lo >> 12);
    b[13] = (uint8_t)t; b[14] = (uint8_t)(t >> 8); b[15] = 1; b[17] = 7; b[18] = 2;
    return 47;
}
static uint32_t logon_confirm(uint8_t *b, uint32_t icao, int ac) { b[0] = 0x9F; icao_put(b + 1, icao); b[4] = (uint8_t)ac; b[5] = b[6] = b[7] = 0; return fcs_put(b, 8); }

/* the test PDU sets: 0 SPDU, 1 uplink (logon confirm + ACARS), 2 downlink (perf data + ACARS) */
static uint32_t pdu_set(int k, uint8_t *b)
{
    static uint8_t l0[200], l1[200], h[200];
    const uint8_t *l[2] = { l0, l1 }; uint32_t ln[2];
    if (k == 0) return spdu(b, 7, 0x15u, 3, 0x41u, 17, 0x05u);
    if (k == 1) {
        ln[0] = logon_confirm(l0, 0x4CA1B2u, 23);
        ln[1] = lpdu_ud(l1, h, acars(h, 0, ".EI-DEO", "H1", 'A', 0, 0, "REQ POS"));
        return mpdu_up(b, 7, 23, 2, l, ln);
    }
    ln[0] = lpdu_ud(l0, h, perf(h, "BA0123", 51.47, -0.461, 12, 34, 56));
    ln[1] = lpdu_ud(l1, h, acars(h, 1, ".G-EUPT", "H1", '2', "M01A", "BA0123", "POS N51470W000461,LAMSO,1234,350"));
    return mpdu_down(b, 7, 23, 2, l, ln);
}
static const char *const pdu_want[3][8] = {
    { "HFDL SQ GS7 Shannon, Ireland", "HFDL SQ GS7 11384 8942 6532", "HFDL SQ GS3 17985 3900", "HFDL SQ GS17 21955 13303", 0 },
    { "HFDL UP GS7>AC23", "LOGON CONFIRM 4CA1B2 AC23", "ACARS .EI-DEO H1 A", "REQ POS", 0 },
    { "HFDL DN AC23>GS7", "PERF BA0123 51.470N 0.461W 12:34:56", "ACARS .G-EUPT H1 2 M01A BA0123", "POS N51470W000461,LAMSO,1234,350", 0 },
};
static int want_all(int k, int *missing)
{
    int ok = 1; *missing = -1;
    for (int i = 0; pdu_want[k][i]; i++) if (th_find(&res, pdu_want[k][i]) < 0) { ok = 0; if (*missing < 0) *missing = i; }
    return ok;
}

static void t_hfdl_pdu(void)
{
    static uint8_t b[1024]; digi_result_t t; int miss = -1;
    memset(&t, 0, sizeof t);
    for (int k = 0; k < 3; k++) {
        uint32_t n = pdu_set(k, b);
        res.n = 0;
        int rc = hfdl_pdu_lines(b, n, 3, &t, th_collect, &res);
        CHECK(rc > 0 && want_all(k, &miss), "pdu set %d: rc %d, missing '%s' (got %d: '%s' '%s')", k, rc, miss >= 0 ? pdu_want[k][miss] : "",
              res.n, res.n ? res.r[0].text : "", res.n > 1 ? res.r[1].text : "");
        b[3] ^= 0x10; res.n = 0;
        CHECK(hfdl_pdu_lines(b, n, 3, &t, th_collect, &res) <= 0 && res.n == 0, "pdu set %d with a bad header FCS: %d lines", k, res.n);
    }
    /* a long ACARS text: split into lines of at most 43 characters */
    { static uint8_t l0[400], h[400]; const uint8_t *l[1] = { l0 }; uint32_t ln[1]; char txt[200];
      for (int i = 0; i < 120; i++) txt[i] = (char)('A' + i % 26);
      txt[120] = 0;
      ln[0] = lpdu_ud(l0, h, acars(h, 0, ".EI-DEO", "C1", 'B', 0, 0, txt));
      uint32_t n = mpdu_up(b, 7, 5, 1, l, ln); res.n = 0;
      hfdl_pdu_lines(b, n, 3, &t, th_collect, &res);
      int ok = res.n == 5;
      for (int i = 0; i < res.n; i++) ok &= strlen(res.r[i].text) <= 43;
      CHECK(ok && !strncmp(res.r[2].text, "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQ", 43), "long text: %d lines", res.n); }
}

/* ------------------------------------------------------------------------------------------------- the transmitter */
#define FS 8000.0
#define BAUD 1800.0
#define NSYM_MAX (448 + 531 + 168 * 45)
/* symbols of one frame: PDU octets (LSB first), M1 index */
static int tx_frame(const uint8_t *pdu, uint32_t len, int m1, float complex *sym)
{
    static uint8_t bits[7568], coded[15120 + 16], tx[15120]; static uint16_t perm[15120];
    int ar, segs, cr, n = 0;
    if (hfdl_rate(m1, &ar, &segs, &cr) < 0) return -1;
    uint32_t ncod = (uint32_t)segs * 30u * (uint32_t)ar, nb = ncod / (uint32_t)cr;
    if (len * 8u > nb) return -1;
    memset(bits, 0, sizeof bits);
    for (uint32_t i = 0; i < len * 8u; i++) bits[i] = (pdu[i >> 3] >> (i & 7)) & 1u;
    hfdl_conv_encode(bits, nb, coded);
    if (cr == 4) for (int i = (int)(ncod / 2) - 1; i >= 0; i--) coded[2 * i] = coded[2 * i + 1] = coded[i];
    hfdl_deint_perm(m1, perm);
    for (uint32_t k = 0; k < ncod; k++) tx[perm[k]] = coded[k];
    for (int i = 0; i < 448; i++) sym[n++] = hfdl_tab_scr[i % 120] ? -1.0f : 1.0f;                  /* prekey (content: our choice) */
    for (int r = 0; r < 2; r++) for (int i = 0; i < 127; i++) sym[n++] = hfdl_tab_A[i] ? -1.0f : 1.0f;
    for (int i = 0; i < 127; i++) sym[n++] = hfdl_tab_M1[(hfdl_tab_mshift[m1] + i) % 127] ? -1.0f : 1.0f;
    for (int i = 0; i < 15; i++) sym[n++] = hfdl_tab_M1[(hfdl_tab_mshift[m1] + i) % 127] ? -1.0f : 1.0f;   /* M2 */
    for (int r = 0; r < 9; r++) for (int i = 0; i < 15; i++) sym[n++] = hfdl_tab_T[i] ? -1.0f : 1.0f;
    for (int s = 0, d = 0; s < segs; s++) {
        for (int i = 0; i < 30; i++, d++) {
            unsigned idx = 0; float re, im;
            for (int b = 0; b < ar; b++) idx = (idx << 1) | tx[d * ar + b];
            hfdl_psk_point(ar, idx, &re, &im);
            if (hfdl_tab_scr[d % 120]) { re = -re; im = -im; }
            sym[n++] = re + I * im;
        }
        for (int i = 0; i < 15; i++) sym[n++] = hfdl_tab_T[i] ? -1.0f : 1.0f;
    }
    return n;
}
static double rrc(double t, double a)       /* t in symbols, unit peak-free root raised cosine */
{
    if (fabs(t) < 1e-9) return 1.0 - a + 4.0 * a / M_PI;
    if (fabs(fabs(4.0 * a * t) - 1.0) < 1e-9) return a / sqrt(2.0) * ((1 + 2 / M_PI) * sin(M_PI / (4 * a)) + (1 - 2 / M_PI) * cos(M_PI / (4 * a)));
    return (sin(M_PI * t * (1 - a)) + 4 * a * t * cos(M_PI * t * (1 + a))) / (M_PI * t * (1 - 16 * a * a * t * t));
}
/* add a frame to the real audio x (n samples): starting at t0 s, carrier 1440 + df Hz, amplitude for snr_db in 2500 Hz given the
 * noise sigma; returns the frame's end time */
static double add_frame(double *x, uint32_t nx, const uint8_t *pdu, uint32_t len, int m1, double t0, double df, double snr_db, double sigma, double ph)
{
    static float complex sym[NSYM_MAX];
    int ns = tx_frame(pdu, len, m1, sym);
    double sps = FS / BAUD, fc = 1440.0 + df;
    /* analytic power of sum_j s_j p(t - jT) with |s| = 1: (1/T) int p^2 = sps * mean(p^2 per sample); sum over the pulse */
    double e = 0; for (int k = -27; k <= 27; k++) { double p = rrc(k / sps, 0.35); e += p * p; }
    double pw_real = 0.5 * e / sps * sps / sps;                /* real carrier: half; per sample: e / sps (samples per symbol) */
    double noise_2500 = sigma * sigma * 2500.0 / (FS / 2.0);
    double amp = sqrt(noise_2500 * pow(10.0, snr_db / 10.0) / (0.5 * e / sps));
    (void)pw_real;
    if (ns < 0) return -1;
    for (int j = 0; j < ns; j++) {
        double tj = t0 + j / BAUD; long c = lround(tj * FS);
        for (long n = c - 30; n <= c + 30; n++) {
            if (n < 0 || n >= (long)nx) continue;
            double t = n / FS, p = rrc((t - tj) * BAUD, 0.35), w = 2 * M_PI * fc * t + ph;
            x[n] += amp * p * (crealf(sym[j]) * cos(w) - cimagf(sym[j]) * sin(w));
        }
    }
    return t0 + ns / BAUD;
}
static int16_t *to_s16(const double *x, uint32_t n)
{
    int16_t *o = malloc(n * sizeof *o);
    for (uint32_t i = 0; i < n; i++) { double v = x[i]; o[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : lround(v)); }
    return o;
}
static void add_noise(double *x, uint32_t n, double sigma, th_rng_t *r) { for (uint32_t i = 0; i < n; i++) x[i] += sigma * th_gauss(r); }

static uint32_t run_dec(const int16_t *x, uint32_t n, double *cpu_s)
{
    digi_x_cfg_t c; double t0;
    memset(&c, 0, sizeof c); c.on_result = th_collect; c.user = &res;
    res.n = 0;
    CHECK(digi_xmode_hfdl.state_bytes <= sizeof state, "hfdl state %u", digi_xmode_hfdl.state_bytes);
    CHECK(digi_xmode_hfdl.init(state, &c) == 0, "hfdl init");
    t0 = th_now();
    for (uint32_t i = 0; i < n; i += 400) {
        uint32_t k = n - i < 400 ? n - i : 400;
        digi_xmode_hfdl.feed_audio(state, x + i, k);
        for (int g = 0; g < 1000 && digi_xmode_hfdl.step(state, 5000) == DIGI_BUSY; g++) ;
    }
    for (int g = 0; g < 1000 && digi_xmode_hfdl.step(state, 5000) == DIGI_BUSY; g++) ;
    if (cpu_s) *cpu_s = th_now() - t0;
    return (uint32_t)res.n;
}

/* one scene: frames of set k (k = -1: the three sets in turn) at rate m1, snr, df; returns frames fully decoded */
static int scene(int m1, int nfr, double snr, double df, uint64_t seed, int verbose)
{
    static uint8_t b[1024]; th_rng_t r; double sigma = 300.0, t = 0.7; int got = 0;
    uint32_t nx = (uint32_t)(FS * (1.0 + nfr * (m1 >= 4 ? 4.6 : 2.6) + 1.0));
    double *x = calloc(nx, sizeof *x);
    int sets[8];
    th_seed(&r, seed);
    for (int f = 0; f < nfr; f++) {
        int k = f % 3; uint32_t n = pdu_set(k, b); sets[f] = k;
        if (m1 == 0 && k == 2) { k = 1; n = pdu_set(1, b); sets[f] = 1; }   /* 300 bps single slot: 67 octets */
        t = add_frame(x, nx, b, n, m1, t + th_uniform(&r) * 0.05, df, snr, sigma, th_uniform(&r) * 6.283) + 0.05;
    }
    add_noise(x, nx, sigma, &r);
    int16_t *s = to_s16(x, nx); free(x);
    run_dec(s, nx, 0); free(s);
    for (int k = 0; k < 3; k++) {          /* frames of set k decoded: the fewest occurrences of any of its lines */
        int nk = 0, occ = 1 << 20;
        for (int f = 0; f < nfr; f++) nk += sets[f] == k;
        if (!nk) continue;
        for (int i = 0; pdu_want[k][i]; i++) { int c = 0; for (int j = 0; j < res.n; j++) c += !strcmp(res.r[j].text, pdu_want[k][i]); if (c < occ) occ = c; }
        got += occ < nk ? occ : nk;
        if (occ < nk && verbose) printf("    m1 %d snr %.0f df %.0f: set %d decoded %d of %d\n", m1, snr, df, k, occ, nk);
    }
    return got;
}

static void t_hfdl_frames(void)
{
    for (int m1 = 0; m1 < 8; m1++) {
        int got = scene(m1, 3, 25.0, 3.0, 100 + (uint64_t)m1, 1);
        CHECK(got == 3, "rate %d clean: %d/3 frames (%d lines)", m1, got, res.n);
    }
    CHECK(scene(3, 3, 25.0, -22.0, 7, 1) == 3, "1800 bps at -22 Hz");
    CHECK(scene(2, 3, 25.0, 25.0, 8, 1) == 3, "1200 bps at +25 Hz");
}
/* SNR in 2500 Hz where every rate decodes (4 frames each, 3 needed) */
static const double hard_snr[8] = { -1.0, 0.0, 3.0, 7.0, -1.0, 0.0, 3.0, 7.0 };
static void t_hfdl_hard(void)
{
    for (int m1 = 0; m1 < 8; m1++) {
        int got = scene(m1, 4, hard_snr[m1], m1 & 1 ? 9.0 : -6.0, 300 + (uint64_t)m1, 1);
        CHECK(got >= 3, "rate %d at %.0f dB: %d/4", m1, hard_snr[m1], got);
    }
}
static void t_hfdl_sweep(void)
{
    for (int m1 = 0; m1 < 8; m1++) {
        printf("  rate %d:", m1);
        for (double snr = -8; snr <= 12; snr += 2) { int g = 0; for (int k = 0; k < 3; k++) g += scene(m1, 3, snr, 4.0, 1000 + (uint64_t)(snr * 10) + (uint64_t)k * 7, 0); printf(" %+.0f:%d/9", snr, g); fflush(stdout); }
        printf("\n");
    }
}
static void t_hfdl_false(void)
{
    th_rng_t r; uint32_t nx = (uint32_t)(FS * 180.0); double *x = calloc(nx, sizeof *x);
    th_seed(&r, 4);
    add_noise(x, nx, 300.0, &r);
    for (uint32_t i = 0; i < nx; i++) x[i] += 2000.0 * sin(2 * M_PI * 1440.0 * i / FS) * (i % 16000 < 8000);   /* keyed carrier on the HFDL tone */
    int16_t *s = to_s16(x, nx); free(x);
    run_dec(s, nx, 0); free(s);
    CHECK(res.n == 0, "hfdl on noise + keyed carrier 180 s: %d lines ('%s')", res.n, res.n ? res.r[0].text : "");
}
static void t_hfdl_cpu(void)
{
    th_rng_t r; double cpu; uint32_t nx = (uint32_t)(FS * 60.0); double *x = calloc(nx, sizeof *x);
    static uint8_t b[1024]; double t = 1.0;
    th_seed(&r, 5);
    for (int f = 0; f < 10; f++) { uint32_t n = pdu_set(2, b); t = add_frame(x, nx, b, n, f & 1 ? 7 : 3, t, 2.0, 15.0, 300.0, 0.3) + 2.0; }
    add_noise(x, nx, 300.0, &r);
    int16_t *s = to_s16(x, nx); free(x);
    { FILE *f = fopen("/o/host_hfdl/hfdl_cpu.s16", "wb"); if (f) { fwrite(s, 2, nx, f); fclose(f); } }   /* (tools/ref/hfdl/icount.sh) */
    run_dec(s, nx, &cpu); free(s);
    printf("  hfdl: %.2f ms host CPU per s of audio (60 s, 10 frames 1800 bps S/D), state %u bytes, %d lines\n", cpu * 1000.0 / 60.0, digi_xmode_hfdl.state_bytes, res.n);
    CHECK(res.n >= 30, "cpu scene decoded %d lines", res.n);
}

/* ------------------------------------------------------------------------------------------- cross-check files */
/* USB audio -> complex baseband (Hilbert, 129 taps) -> 16 kS/s (x2, 97-tap low-pass) cf32, for hfdlref (dumphfdl) */
static void write_cf32(const char *path, const int16_t *x, uint32_t n)
{
    enum { HL = 64, UL = 48 };
    double hh[2 * HL + 1], hu[2 * UL + 1];
    for (int k = -HL; k <= HL; k++) { double w = 0.54 + 0.46 * cos(M_PI * k / HL); hh[k + HL] = (k & 1) ? 2.0 / (M_PI * k) * w : 0.0; }
    for (int k = -UL; k <= UL; k++) { double w = 0.42 + 0.5 * cos(M_PI * k / UL) + 0.08 * cos(2 * M_PI * k / UL); hu[k + UL] = (k ? sin(M_PI * k / 2.0) / (M_PI * k / 2.0) : 1.0) * w; }
    double complex *z = calloc(n, sizeof *z);
    for (long i = 0; i < (long)n; i++) {
        double q = 0; for (int k = -HL; k <= HL; k++) { long j = i - k; if (j >= 0 && j < (long)n) q += hh[k + HL] * x[j]; }
        z[i] = (x[i] + I * q) / 32768.0;
    }
    FILE *f = fopen(path, "wb");
    for (long m = 0; m < 2 * (long)n; m++) {
        double complex v = 0;
        for (int k = -UL; k <= UL; k++) { long j = m - k; if (j >= 0 && !(j & 1) && j / 2 < (long)n) v += hu[k + UL] * z[j / 2]; }
        float o[2] = { (float)creal(v), (float)cimag(v) };
        fwrite(o, sizeof o, 1, f);
    }
    fclose(f); free(z);
}
static FILE *tapf;
static void tap_hex(const uint8_t *p, uint32_t len, int m1) { if (tapf) { fprintf(tapf, "OURS m1=%d len=%u ", m1, len); for (uint32_t i = 0; i < len; i++) fprintf(tapf, "%02x", p[i]); fprintf(tapf, "\n"); } }
/* /o/host_hfdl/xc/<case>.cf32 + <case>.want (the transmitted PDU octets, padded to the frame) + <case>.ours (our decoder's PDUs) */
static void t_hfdl_xcheck_gen(void)
{
    static const struct { const char *name; int m1; double snr, df; } xc[] = {
        { "r300s", 0, 12, 2 }, { "r600s", 1, 12, -3 }, { "r1200s", 2, 15, 4 }, { "r1800s", 3, 20, -1 },
        { "r300d", 4, 12, 0 }, { "r600d", 5, 12, 5 }, { "r1200d", 6, 15, -4 }, { "r1800d", 7, 20, 1 },
        { "hard1800s", 3, 13, 6 }, { "hard600s", 1, 4, -5 },
        { "weak1800s", 3, 6, 3 }, { "weak1200s", 2, 2, -3 }, { "weak600s", 1, -1, 2 }, { "weak300s", 0, -3, -2 },
    };
    static uint8_t b[1024]; char path[128];
    if (system("mkdir -p /o/host_hfdl/xc")) { }
    for (unsigned c = 0; c < sizeof xc / sizeof xc[0]; c++) {
        th_rng_t r; int ar, segs, cr; uint32_t nx = (uint32_t)(FS * (xc[c].m1 >= 4 ? 7.0 : 4.5)); double *x = calloc(nx, sizeof *x);
        int k = xc[c].m1 == 0 || xc[c].m1 == 4 ? (xc[c].m1 ? 1 : 0) : 2;
        uint32_t n = pdu_set(k, b);
        th_seed(&r, 4242 + c);
        add_frame(x, nx, b, n, xc[c].m1, 1.0, xc[c].df, xc[c].snr, 300.0, 1.0);
        add_noise(x, nx, 300.0, &r);
        int16_t *s = to_s16(x, nx); free(x);
        snprintf(path, sizeof path, "/o/host_hfdl/xc/%s.cf32", xc[c].name); write_cf32(path, s, nx);
        snprintf(path, sizeof path, "/o/host_hfdl/xc/%s.want", xc[c].name);
        FILE *f = fopen(path, "w");
        hfdl_rate(xc[c].m1, &ar, &segs, &cr);
        uint32_t nb = (uint32_t)(segs * 30 * ar / cr), no = (nb + 7) / 8;
        fprintf(f, "%u ", n);
        for (uint32_t i = 0; i < no; i++) fprintf(f, "%02x", i < n ? b[i] : 0);
        fprintf(f, "\n"); fclose(f);
        snprintf(path, sizeof path, "/o/host_hfdl/xc/%s.ours", xc[c].name);
        tapf = fopen(path, "w"); hfdl_pdu_tap = tap_hex;
        run_dec(s, nx, 0);
        hfdl_pdu_tap = 0; fclose(tapf); tapf = 0; free(s);
        printf("  xcheck %s: rate %d, %d lines\n", xc[c].name, xc[c].m1, res.n);
    }
}

int main(int argc, char **argv)
{
    if (only(argc, argv, "hfdl_tables")) t_hfdl_tables();
    if (only(argc, argv, "hfdl_viterbi")) t_hfdl_viterbi();
    if (only(argc, argv, "hfdl_pdu")) t_hfdl_pdu();
    if (only(argc, argv, "hfdl_frames")) t_hfdl_frames();
    if (only(argc, argv, "hfdl_hard")) t_hfdl_hard();
    if (only(argc, argv, "hfdl_false")) t_hfdl_false();
    if (only(argc, argv, "hfdl_cpu")) t_hfdl_cpu();
    if (only(argc, argv, "hfdl_sweep")) t_hfdl_sweep();
    if (only(argc, argv, "hfdl_xcheck_gen")) t_hfdl_xcheck_gen();
    return th_summary("test_hfdl");
}
