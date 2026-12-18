/* open705 - host test signal generators (gen.h). GPL-3. Uses libm (host only). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gen.h"

void sig_init(struct sig *s, double fs) { memset(s, 0, sizeof *s); s->fs = fs; }
void sig_free(struct sig *s) { free(s->x); memset(s, 0, sizeof *s); }
void sig_push(struct sig *s, float v)
{
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 65536; s->x = realloc(s->x, s->cap * sizeof *s->x); }
    s->x[s->n++] = v;
}
void sig_silence(struct sig *s, double seconds) { size_t k = (size_t)(seconds * s->fs); while (k--) sig_push(s, 0.0f); }
static uint32_t rs;
static double urand(void) { rs = rs * 1664525u + 1013904223u; return ((rs >> 8) + 0.5) / 16777216.0; }
static double grand(void) { double u = urand(), v = urand(); return sqrt(-2.0 * log(u)) * cos(2 * M_PI * v); }
void sig_awgn(struct sig *s, double srms, double snr_db, uint32_t seed)
{
    /* noise power in 2500 Hz = signal power / snr; real white noise of variance v has density v / (fs / 2) */
    double pn = srms * srms / pow(10.0, snr_db / 10.0), v = pn * (s->fs / 2.0) / 2500.0, sd = sqrt(v);
    rs = seed ? seed : 1;
    for (size_t i = 0; i < s->n; i++) s->x[i] += (float)(sd * grand());
}
double sig_rms(const struct sig *s, size_t a, size_t b)
{
    double e = 0; if (b > s->n) b = s->n; if (b <= a) return 0;
    for (size_t i = a; i < b; i++) e += (double)s->x[i] * s->x[i];
    return sqrt(e / (double)(b - a));
}
void sig_to_s16(const struct sig *s, int16_t *out, double ps)
{
    double m = 1e-12;
    for (size_t i = 0; i < s->n; i++) if (fabs(s->x[i]) > m) m = fabs(s->x[i]);
    for (size_t i = 0; i < s->n; i++) { double v = s->x[i] / m * ps * 32767.0; out[i] = (int16_t)lrint(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }
}
int sig_write_wav(const struct sig *s, const char *path, double ps)
{
    FILE *f = fopen(path, "wb"); int16_t *b; uint32_t n = (uint32_t)s->n, fs = (uint32_t)s->fs, v;
    if (!f) return -1;
    b = malloc(s->n * 2 + 2); sig_to_s16(s, b, ps);
    fwrite("RIFF", 1, 4, f); v = 36 + n * 2; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); { uint16_t a[2] = { 1, 1 }; fwrite(a, 2, 2, f); }
    fwrite(&fs, 4, 1, f); v = fs * 2; fwrite(&v, 4, 1, f); { uint16_t a[2] = { 2, 16 }; fwrite(a, 2, 2, f); }
    fwrite("data", 1, 4, f); v = n * 2; fwrite(&v, 4, 1, f); fwrite(b, 2, n, f);
    free(b); fclose(f); return 0;
}

/* ---- Olivia / Contestia: fldigi 4.2.13 src/include/jalocha/pj_mfsk.h (GPL-3), MFSK_Encoder::EncodeBlock and MFSK_Modulator::Send */
static void ifht(int *d, int n)
{
    for (int st = n / 2; st; st /= 2)
        for (int p = 0; p < n; p += 2 * st)
            for (int q = p; q - p < st; q++) { int a = d[q], b = d[q + st]; d[q] = a - b; d[q + st] = a + b; }
}
void gen_olivia(struct sig *s, int sub, const char *text, double centre, uint32_t seed)
{
    static const int BPS[5] = { 3, 4, 5, 3, 4 }, BW[5] = { 250, 500, 1000, 500, 1000 };
    int ct = (sub & 0x10) != 0, bps = BPS[sub & 7], bw = BW[sub & 7], spb = ct ? 32 : 64;
    int sl = 1 << (bps + 7 - (bw == 250 ? 1 : bw == 500 ? 2 : 3)), t = sl / 2, mask = sl - 1, shift = ct ? 5 : 13;
    uint64_t scr = ct ? 0xEDB88320ull : 0xE257E6D0291574ECull;
    double fcm = (centre - bw / 2.0) / 500.0;
    int first = (int)((sl / 16) * fcm) + 1, len = (int)strlen(text), nblk = (len + bps - 1) / bps;
    double *cosT = malloc(sizeof(double) * sl), *tap = calloc(sl, sizeof(double));
    int tp = 0, phase = 0;
    rs = seed ? seed : 7;
    for (int i = 0; i < sl; i++) cosT[i] = cos(2 * M_PI * i / sl);
    for (int bl = 0; bl < nblk + 1; bl++) {                 /* (one extra NUL block flushes the overlap) */
        uint8_t out[64] = { 0 };
        for (int fb = 0; fb < bps; fb++) {
            int k = bl * bps + fb, c = k < len ? (uint8_t)text[k] : 0, buf[64];
            if (ct) {
                if (c >= 'a' && c <= 'z') c += 'A' - 'a';
                if (c == ' ') c = 59; else if (c == '\r') c = 60; else if (c == '\n') c = 0;
                else if (c >= 33 && c <= 90) c -= 32; else if (c == 8) c = 61; else if (c == 0) c = 0; else c = '?' - 32;
            } else c &= (spb << 1) - 1;
            memset(buf, 0, sizeof buf);
            if (c < spb) buf[c] = 1; else buf[c - spb] = -1;
            ifht(buf, spb);
            {   int cb = (fb * shift) & (spb - 1);
                for (int tb = 0; tb < spb; tb++) { if ((scr >> cb) & 1u) buf[tb] = -buf[tb]; cb = (cb + 1) & (spb - 1); } }
            for (int tb = 0, rot = 0; tb < spb; tb++) {
                if (buf[tb] < 0) { int b = fb + rot; if (b >= bps) b -= bps; out[tb] |= (uint8_t)(1u << b); }
                if (++rot >= bps) rot -= bps;
            }
        }
        for (int tb = 0; tb < spb; tb++) {
            int sym = out[tb] ^ (out[tb] >> 1), f = first + 2 * sym;
            phase = (phase + f * (t / 2 - sl / 2)) & mask;
            for (int i = 0, p = phase, q = tp; i < sl; i++) { tap[q] += cosT[p] * (1.0 - cosT[i]); p = (p + f) & mask; q = (q + 1) & mask; }
            phase = (phase + f * (t / 2 + sl / 2)) & mask;
            phase = (phase + ((urand() < 0.5) ? -sl / 4 : sl / 4)) & mask;
            for (int i = 0; i < t; i++) { sig_push(s, (float)(tap[tp] * 0.25)); tap[tp] = 0; tp = (tp + 1) & mask; }
        }
    }
    free(cosT); free(tap);
}

/* ---- MFSK16 / MFSK32: fldigi 4.2.13 src/mfsk/mfsk.cxx sendchar / sendbit / sendsymbol, interleave.cxx (FWD), the varicode of
 * dec_mfsk.c (fldigi mfskvaricode.cxx) */
#include "dg_dec.h"
struct mtx { struct sig *s; int l; double f0, sp, ph; uint32_t shreg; int bitstate; uint32_t bitshreg; uint8_t tab[10][4][4]; };
static void m_symbol(struct mtx *t, uint32_t sym)
{
    double inc;
    sym = (sym ^ (sym >> 1) ^ (sym >> 2) ^ (sym >> 3)) & 15u;   /* fldigi grayencode() = the inverse Gray map */
    inc = 2 * M_PI * (t->f0 + sym * t->sp) / 8000.0;
    for (int i = 0; i < t->l; i++) { sig_push(t->s, (float)cos(t->ph)); t->ph -= inc; if (t->ph < 0) t->ph += 2 * M_PI; }
}
static int par(uint32_t x) { int p = 0; while (x) { p ^= (int)(x & 1u); x >>= 1; } return p; }
static void m_bit(struct mtx *t, int bit)
{
    int data;
    t->shreg = (t->shreg << 1) | (uint32_t)(bit != 0);
    data = par(t->shreg & 0x6Du) | par(t->shreg & 0x4Fu) << 1;
    for (int i = 0; i < 2; i++) {
        t->bitshreg = (t->bitshreg << 1) | (uint32_t)((data >> i) & 1);
        if (++t->bitstate == 4) {
            uint8_t sy[4];
            for (int k = 0; k < 4; k++) sy[k] = (uint8_t)((t->bitshreg >> (3 - k)) & 1u);
            for (int d = 0; d < 10; d++) {
                for (int a = 0; a < 4; a++) { for (int b = 0; b < 3; b++) t->tab[d][a][b] = t->tab[d][a][b + 1]; t->tab[d][a][3] = sy[a]; }
                for (int a = 0; a < 4; a++) sy[a] = t->tab[d][a][4 - a - 1];
            }
            t->bitshreg = 0;
            for (int k = 0; k < 4; k++) t->bitshreg = (t->bitshreg << 1) | sy[k];
            m_symbol(t, t->bitshreg);
            t->bitstate = 0; t->bitshreg = 0;
        }
    }
}
static void m_char(struct mtx *t, int c)
{
    uint32_t v = dd_mfsk_varicode[c & 255]; int n = 0;
    while ((v >> n) > 1) n++;
    for (int k = n; k >= 0; k--) m_bit(t, (int)((v >> k) & 1u));
}
void gen_mfsk(struct sig *s, int sub, const char *text, double centre)
{
    struct mtx t; memset(&t, 0, sizeof t);
    t.s = s; t.l = sub ? 256 : 512; t.sp = 8000.0 / t.l; t.f0 = centre - 7.5 * t.sp;
    for (int i = 0; i < 107 / 3; i++) m_bit(&t, 0);          /* (fldigi TX_STATE_PREAMBLE: a run of zero bits) */
    m_char(&t, 13); m_char(&t, 2); m_char(&t, 13);           /* TX_STATE_START: CR STX CR */
    for (const char *p = text; *p; p++) m_char(&t, (uint8_t)*p);
    m_bit(&t, 1); for (int i = 0; i < 107; i++) m_bit(&t, 0); /* flushtx(preamble) */
}

/* ---- binary FSK helpers */
void gen_fsk(struct sig *s, const uint8_t *bits, int n, double baud, double f1, double f0)
{
    static double ph;
    double spb = s->fs / baud, t = (double)s->n;
    for (int i = 0; i < n; i++) {
        double f = bits[i] ? f1 : f0;
        t += spb;
        while ((double)s->n < t) { sig_push(s, (float)sin(ph)); ph += 2 * M_PI * f / s->fs; if (ph > 2 * M_PI) ph -= 2 * M_PI; }
    }
}
void iq_init(struct iqsig *q) { memset(q, 0, sizeof *q); }
void iq_free(struct iqsig *q) { free(q->x); memset(q, 0, sizeof *q); }
static void iq_push(struct iqsig *q, float i, float qq)
{
    if (q->n + 1 > q->cap) { q->cap = q->cap ? q->cap * 2 : 65536; q->x = realloc(q->x, q->cap * 2 * sizeof(float)); }
    q->x[2 * q->n] = i; q->x[2 * q->n + 1] = qq; q->n++;
}
void iq_silence(struct iqsig *q, double sec) { size_t k = (size_t)(sec * 12000); while (k--) iq_push(q, 0, 0); }
void gen_fm(struct iqsig *q, const struct sig *a, double dev, double off)
{
    static double ph;
    for (size_t i = 0; i < a->n; i++) {
        ph += 2 * M_PI * (off + dev * a->x[i]) / 12000.0;
        if (ph > M_PI) ph -= 2 * M_PI; else if (ph < -M_PI) ph += 2 * M_PI;
        iq_push(q, (float)cos(ph), (float)sin(ph));
    }
}
void iq_awgn(struct iqsig *q, double cnr_db, double bw, uint32_t seed)
{
    /* complex noise of total variance v over 12 kHz: in bw_hz v * bw / 12000; carrier power 1 */
    double v = 1.0 / pow(10.0, cnr_db / 10.0) * 12000.0 / bw, sd = sqrt(v / 2);
    rs = seed ? seed : 1;
    for (size_t i = 0; i < 2 * q->n; i++) q->x[i] += (float)(sd * grand());
}
void iq_to_i32(const struct iqsig *q, int32_t *out, double scale)
{
    for (size_t i = 0; i < 2 * q->n; i++) { double v = q->x[i] * scale; out[i] = (int32_t)(v > 2.1e9 ? 2.1e9 : v < -2.1e9 ? -2.1e9 : v); }
}

/* ---- DSC: ITU-R M.493-11 1.1.1 (10-unit code), 1.2.1 (time diversity), 3 (dot pattern, phasing), 10 (ECC) */
static int put_char(uint8_t *b, int n, int max, int v)
{
    int z = 0;
    for (int i = 0; i < 7; i++) { int bit = (v >> i) & 1; z += !bit; if (n < max) b[n++] = (uint8_t)bit; }
    for (int i = 2; i >= 0; i--) if (n < max) b[n++] = (uint8_t)((z >> i) & 1);
    return n;
}
int gen_dsc_bits(uint8_t *b, int max, int fmt, const int *content, int nc, int eos, int dots)
{
    int dx[160], rx[160], nd = 0, nr = 0, n = 0, ecc = fmt ^ eos, L;
    for (int i = 0; i < nc; i++) ecc ^= content[i];
    for (int i = 0; i < 6; i++) dx[nd++] = 125;
    for (int i = 0; i < 8; i++) rx[nr++] = 111 - i;
    dx[nd++] = fmt; dx[nd++] = fmt;
    for (int i = 0; i < nc; i++) dx[nd++] = content[i];
    dx[nd++] = eos; dx[nd++] = eos; dx[nd++] = eos; dx[nd++] = ecc;
    L = nd - 6;
    for (int k = 0; k < L; k++) rx[nr++] = dx[6 + k];          /* RX[8 + k] = DX[6 + k] */
    for (int i = 0; i < dots; i++) if (n < max) b[n++] = (uint8_t)(i & 1);
    for (int t = 0; t < 2 * nr; t++) n = put_char(b, n, max, (t & 1) ? rx[t / 2] : dx[t / 2 < nd ? t / 2 : nd - 1]);
    return n;
}

/* ---- POCSAG: ITU-R M.584 (codewords, BCH(31,21) + even parity, batches of sync + 8 frames x 2) */
static uint32_t bch(uint32_t data21)                         /* data in bits 31..11 -> the full codeword */
{
    uint32_t cw = data21 & 0xFFFFF800u, r = cw >> 1;
    for (int i = 30; i >= 10; i--) if (r & (1u << i)) r ^= 0x769u << (i - 10);
    cw |= (r & 0x3FFu) << 1;
    { uint32_t x = cw; int p = 0; while (x) { p ^= (int)(x & 1u); x >>= 1; } cw |= (uint32_t)p; }
    return cw;
}
int gen_pocsag_bits(uint8_t *b, int max, const struct pmsg *m, int nm)
{
    uint32_t cws[2048]; int nc = 0, n = 0;
    for (int i = 0; i < nm; i++) {
        int frame = (int)(m[i].addr & 7u), nb = 0, k;
        uint8_t bits[1600];
        while (nc % 16 != frame * 2) cws[nc++] = 0x7A89C197u;   /* idle up to the address' frame */
        cws[nc++] = bch((((m[i].addr >> 3) & 0x3FFFFu) << 13) | ((uint32_t)m[i].func << 11));
        for (const char *p = m[i].text; *p; p++) {
            if (m[i].alpha) for (k = 0; k < 7; k++) bits[nb++] = (uint8_t)((*p >> k) & 1);
            else {
                static const char NUM[17] = "0123456789*U -)(";
                int v = (int)(strchr(NUM, *p) ? strchr(NUM, *p) - NUM : 12);
                for (k = 0; k < 4; k++) bits[nb++] = (uint8_t)((v >> k) & 1);
            }
        }
        if (m[i].alpha) for (k = 0; k < 7; k++) bits[nb++] = (uint8_t)((4 >> k) & 1);   /* EOT */
        while (nb % 20) { bits[nb] = m[i].alpha ? 0 : (uint8_t)((nb % 4) == 2 || (nb % 4) == 3); nb++; }   /* (numeric fill: 0xC spaces) */
        for (int j = 0; j < nb; j += 20) { uint32_t d = 0x80000000u; for (k = 0; k < 20; k++) d |= (uint32_t)bits[j + k] << (30 - k); cws[nc++] = bch(d); }
    }
    cws[nc++] = 0x7A89C197u;
    while (nc % 16) cws[nc++] = 0x7A89C197u;
    for (int i = 0; i < 576; i++) if (n < max) b[n++] = (uint8_t)!(i & 1);   /* preamble 1010... */
    for (int i = 0; i < nc; i++) {
        if (i % 16 == 0) for (int k = 31; k >= 0; k--) if (n < max) b[n++] = (uint8_t)((0x7CD215D8u >> k) & 1u);
        for (int k = 31; k >= 0; k--) if (n < max) b[n++] = (uint8_t)((cws[i] >> k) & 1u);
    }
    return n;
}
void gen_nrz(struct sig *s, const uint8_t *bits, int n, double baud, int one_is_low)
{
    double spb = s->fs / baud, t = (double)s->n;
    for (int i = 0; i < n; i++) { float v = (bits[i] ? 1.0f : -1.0f) * (one_is_low ? -1.0f : 1.0f); t += spb; while ((double)s->n < t) sig_push(s, v); }
}

/* ---- AX.25 (v2.2: addresses, UI frame control 0x03 / PID 0xF0, FCS CRC-16-CCITT) in HDLC with NRZI */
static int ax_addr(uint8_t *f, const char *c, int last, int hbit)
{
    int i = 0, ssid = 0; const char *d = strchr(c, '-');
    for (; i < 6 && c[i] && c[i] != '-'; i++) f[i] = (uint8_t)(c[i] << 1);
    for (; i < 6; i++) f[i] = ' ' << 1;
    if (d) ssid = atoi(d + 1);
    f[6] = (uint8_t)(0x60 | ssid << 1 | (last ? 1 : 0) | (hbit ? 0x80 : 0));
    return 7;
}
int gen_ax25_tones(uint8_t *t, int max, const char *src, const char *dst, const char *path, const char *info, int nflags)
{
    uint8_t f[400]; int n = 0, nt = 0, tone = 1, ones = 0;
    char p[64]; const char *digs[8]; int nd = 0;
    snprintf(p, sizeof p, "%s", path);
    for (char *q = strtok(p, ","); q && nd < 8; q = strtok(0, ",")) digs[nd++] = q;
    n += ax_addr(f + n, dst, 0, 0);
    n += ax_addr(f + n, src, nd == 0, 0);
    for (int i = 0; i < nd; i++) n += ax_addr(f + n, digs[i], i == nd - 1, 0);
    f[n++] = 0x03; f[n++] = 0xF0;
    for (const char *q = info; *q; q++) f[n++] = (uint8_t)*q;
    {   uint16_t c = 0xFFFFu; for (int i = 0; i < n; i++) { c ^= f[i]; for (int k = 0; k < 8; k++) c = (uint16_t)(c & 1u ? (c >> 1) ^ 0x8408u : c >> 1); }
        c = (uint16_t)~c; f[n++] = (uint8_t)c; f[n++] = (uint8_t)(c >> 8); }
#define TB(b) do { if (!(b)) tone = !tone; if (nt < max) t[nt++] = (uint8_t)tone; } while (0)
    for (int i = 0; i < nflags; i++) for (int k = 0; k < 8; k++) TB((0x7E >> k) & 1);
    for (int i = 0; i < n; i++)
        for (int k = 0; k < 8; k++) {
            int b = (f[i] >> k) & 1;
            TB(b);
            if (b) { if (++ones == 5) { TB(0); ones = 0; } } else ones = 0;
        }
    for (int i = 0; i < 3; i++) for (int k = 0; k < 8; k++) TB((0x7E >> k) & 1);
#undef TB
    return nt;
}
