/* open705 product firmware - DSC receiver (Digital Selective Calling, ITU-R M.493-11; dg_dec.h). GPL-3, own code from the
 * Recommendation's text.
 *
 * Signal: 10-unit characters - 7 information bits, least significant first, then the number of B (binary 0) elements among them in
 * 3 bits, most significant first; Y = binary 1 = the LOWER frequency, B = binary 0 = the higher (M.493 1.1.1, 1.4). MF/HF: 100 Bd,
 * 1700 +- 85 Hz in the audio of an SSB receiver whose dial is 1.7 kHz below the assigned frequency (Y 1615, B 1785 Hz);
 * VHF channel 70: FM, 1200 Bd, Y 1300 / B 2100 Hz. A call: dot pattern, phasing (DX: symbol 125 six times, RX: 111 .. 104 - DX
 * and RX characters alternate), the information characters each sent twice: DX[6 + k] and RX[8 + k] (four characters between,
 * M.493 1.2.1), format specifier (twice), [address], [category], self-identification, messages, EOS (117 / 122 / 127), ECC
 * (the even vertical parity of the information characters: one format specifier, the content, one EOS; M.493 10.2).
 * Receiver: dec_fsk.c bits -> phasing found by character recognition (DX RX DX or RX DX RX, M.493 3.3) -> DX / RX collected,
 * each information character from DX when its check bits are right, else from RX -> parsed at the ECC -> lines:
 *   "<format> [<address>] <category> fm <self-id MMSI>" and the content ("SINKING 51-07N 016-58E 12:34Z", telecommands ...),
 *   " ECC!" appended when the ECC does not match (quality 1 = ECC right). */
#include <stdint.h>
#include <string.h>
#include "dg_dec.h"

#define NMAX 96                             /* DX / RX characters of one call kept */
#define BADC 0xFF

struct dsc {
    struct dec_io io;
    int vhf;
    struct fskdem fd;
    struct fmdisc fm;
    float dcf, lvl;                         /* (VHF: the discriminator's slow average removed) */
    uint32_t hist;                          /* the last bits, newest at bit 0 */
    int sync, t, nbits, bad_run;            /* sync: collecting; t: next on-air character slot (even DX, odd RX); bits of the char */
    uint8_t dx[NMAX], rx[NMAX];
    uint32_t calls, eccbad;
    float freq;
};

uint32_t dsc_bytes(int sub) { return sub == 0 || sub == 1 ? (uint32_t)sizeof(struct dsc) : 0u; }

static int ones(uint32_t x) { int n = 0; while (x) { n += (int)(x & 1u); x >>= 1; } return n; }
/* the 10 bits ending at bit 0 of h (the first sent is bit 9): the symbol, or -1 when the check bits do not match */
static int chr(uint32_t h)
{
    int v = 0, chk = 0;
    for (int i = 0; i < 7; i++) v |= (int)((h >> (9 - i)) & 1u) << i;
    for (int i = 7; i < 10; i++) chk = (chk << 1) | (int)((h >> (9 - i)) & 1u);
    return chk == 7 - ones((uint32_t)v) ? v : -1;
}

static void bit_in(void *u, int bit, float soft);
int dsc_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io)
{
    struct dsc *d = (struct dsc *)mem;
    if ((sub != 0 && sub != 1) || bytes < sizeof *d) return -1;
    memset(d, 0, sizeof *d);
    d->io = *io; d->vhf = sub;
    if (sub) fskdem_init(&d->fd, (float)DEC_IQ_FS, 1700.0f, 1200.0f, 0.5f, bit_in, d);
    else fskdem_init(&d->fd, (float)DEC_FS, 1700.0f, 100.0f, 0.5f, bit_in, d);
    fskdem_dev(&d->fd, sub ? 400.0f : 85.0f);
    d->freq = 1700.0f;
    return 0;
}

/* ---- names */
static const char *fmt_name(int f)
{
    switch (f) { case 102: return "AREA"; case 112: return "DISTRESS"; case 114: return "GROUP"; case 116: return "ALL SHIPS";
                 case 120: return "INDIV"; case 123: return "INDIV-AUTO"; default: return 0; }
}
static const char *cat_name(int c)
{
    switch (c) { case 100: return "RTN"; case 108: return "SAFETY"; case 110: return "URGENCY"; case 112: return "DISTRESS"; default: return "CAT?"; }
}
static const char *const NATURE[13] = { "FIRE", "FLOODING", "COLLISION", "GROUNDING", "LISTING", "SINKING", "ADRIFT", "UNDESIGNATED",
                                        "ABANDONING", "PIRACY", "MOB", "?", "EPIRB" };
static const char *tc1_name(int c)
{
    switch (c) { case 100: return "F3E/G3E"; case 101: return "F3E DUPLEX"; case 103: return "POLLING"; case 104: return "UNABLE";
                 case 105: return "END OF CALL"; case 106: return "DATA"; case 109: return "J3E TP"; case 110: return "DIST ACK";
                 case 112: return "DIST RELAY"; case 113: return "FEC"; case 115: return "ARQ"; case 118: return "TEST";
                 case 121: return "POS UPDATE"; case 126: return "-"; default: return "TC?"; }
}
static const char *eos_name(int c) { return c == 117 ? "ACK RQ" : c == 122 ? "ACK BQ" : "EOS"; }

/* text helpers (no libc printf in the decoders) */
static void put(char *o, int *n, const char *s) { while (*s && *n < 39) o[(*n)++] = *s++; o[*n] = 0; }
static void put2(char *o, int *n, int v) { char t[3] = { (char)('0' + v / 10 % 10), (char)('0' + v % 10), 0 }; put(o, n, t); }
static void putd(char *o, int *n, int v) { char t[2] = { (char)('0' + v), 0 }; put(o, n, t); }
/* digits of k characters from info[i] (2 each, 00..99; a bad character = "??") into dg[] */
static int digits(const uint8_t *info, int i, int k, char *dg)
{
    int okk = 1;
    for (int j = 0; j < k; j++) {
        int c = info[i + j];
        if (c > 99) { dg[2 * j] = dg[2 * j + 1] = '?'; okk = 0; } else { dg[2 * j] = (char)('0' + c / 10); dg[2 * j + 1] = (char)('0' + c % 10); }
    }
    dg[2 * k] = 0;
    return okk;
}
static void put_mmsi(char *o, int *n, const uint8_t *info, int i) { char dg[11]; digits(info, i, 5, dg); dg[9] = 0; put(o, n, dg); }
static void put_pos(char *o, int *n, const uint8_t *info, int i)
{
    char dg[11], t[24]; int q;
    digits(info, i, 5, dg);
    if (!strcmp(dg, "9999999999")) { put(o, n, "POS ?"); return; }
    q = dg[0] - '0';
    t[0] = dg[1]; t[1] = dg[2]; t[2] = '-'; t[3] = dg[3]; t[4] = dg[4]; t[5] = (q == 2 || q == 3) ? 'S' : 'N'; t[6] = ' ';
    t[7] = dg[5]; t[8] = dg[6]; t[9] = dg[7]; t[10] = '-'; t[11] = dg[8]; t[12] = dg[9]; t[13] = (q == 1 || q == 3) ? 'W' : 'E'; t[14] = 0;
    put(o, n, t);
}
static void put_time(char *o, int *n, const uint8_t *info, int i)
{
    char dg[5]; digits(info, i, 2, dg);
    if (!strcmp(dg, "8888")) { put(o, n, "--:--"); return; }
    { char t[7] = { dg[0], dg[1], ':', dg[2], dg[3], 'Z', 0 }; put(o, n, t); }
}

/* the information characters info[0 .. ni) (EOS at ie, ECC ecc): two lines */
static void emit_call(struct dsc *d, const uint8_t *info, int ni, int ie, int ecc)
{
    char a[40], b[40]; int na = 0, nb = 0, i = 2, f = info[0], cat = 0, x = 0, ok;
    float snr = 0;
    for (int k = 0; k <= ie; k++) if (k != 1) x ^= info[k];    /* one format specifier, the content, one EOS */
    ok = ecc >= 0 && ecc == x;
    a[0] = b[0] = 0;
    put(a, &na, fmt_name(f) ? fmt_name(f) : "FMT?");
    if (f == 120 || f == 123 || f == 114 || f == 102) {
        put(a, &na, " ");
        if (f == 102) { char dg[11]; digits(info, i, 5, dg); put(a, &na, "AREA "); put(a, &na, dg); } else put_mmsi(a, &na, info, i);
        i += 5;
    }
    if (f != 112) { cat = info[i++]; put(a, &na, " "); put(a, &na, cat_name(cat)); }
    put(a, &na, " fm "); put_mmsi(a, &na, info, i); i += 5;
    if (f == 112) {                                          /* distress alert: nature, position, time, subsequent communication */
        int nat = info[i];
        put(b, &nb, nat >= 100 && nat <= 112 ? NATURE[nat - 100] : "NATURE?"); put(b, &nb, " ");
        put_pos(b, &nb, info, i + 1); put(b, &nb, " "); put_time(b, &nb, info, i + 6);
        if (i + 7 < ie) { put(b, &nb, " "); put(b, &nb, info[i + 7] == 113 ? "FEC" : "TP"); }
    } else if (i < ie) {
        int t1 = info[i], t2 = i + 1 < ie ? info[i + 1] : 126;
        if ((t1 == 112 || t1 == 110) && i + 7 <= ie) {      /* distress relay / acknowledgement: the vessel in distress */
            put(b, &nb, tc1_name(t1)); put(b, &nb, " "); put_mmsi(b, &nb, info, i + 1);
            if (i + 6 < ie) { int nat = info[i + 6]; put(b, &nb, " "); put(b, &nb, nat >= 100 && nat <= 112 ? NATURE[nat - 100] : "?"); }
        } else {
            put(b, &nb, tc1_name(t1));
            if (t2 != 126) { put(b, &nb, " "); put(b, &nb, tc1_name(t2)); }
            for (int k = i + 2; k < ie && nb < 34; k++) { put(b, &nb, k == i + 2 ? " " : ""); if (info[k] <= 99) put2(b, &nb, info[k]); else put(b, &nb, "??"); }
        }
        put(b, &nb, " "); put(b, &nb, eos_name(info[ie]));
    }
    if (!ok) put(nb ? b : a, nb ? &nb : &na, " ECC!");
    d->calls++; if (!ok) d->eccbad++;
    (void)putd;
    d->io.emit(d->io.user, a, d->freq, snr, ok, f);
    if (nb) d->io.emit(d->io.user, b, d->freq, snr, ok, f);
}

/* a character of slot t arrived: store; at the ECC (or when the call breaks off) assemble and emit */
static void slot(struct dsc *d, int c)
{
    int t = d->t++;
    if (t & 1) { if (t / 2 < NMAX) d->rx[t / 2] = (uint8_t)(c < 0 ? BADC : c); }
    else if (t / 2 < NMAX) d->dx[t / 2] = (uint8_t)(c < 0 ? BADC : c);
    d->bad_run = c < 0 ? d->bad_run + 1 : 0;
    {   /* the information characters known so far: k with RX[8 + k] received, or DX[6 + k] right */
        uint8_t info[NMAX]; int ni = 0, ie = -1;
        for (int k = 0; 6 + k < NMAX; k++) {
            int dxs = 2 * (6 + k), rxs = 2 * (8 + k) + 1, v = BADC;
            if (dxs >= d->t) break;
            if (d->dx[6 + k] != BADC) v = d->dx[6 + k];
            else if (rxs < d->t) v = d->rx[8 + k];
            else break;                                      /* (DX wrong, RX not yet here) */
            info[ni++] = (uint8_t)v;
            if (ie < 0 && k >= 3 && (v == 117 || v == 122 || v == 127)) ie = k;
            if (ie >= 0 && k > ie && v != info[ie]) {        /* the first character after the EOS(s) that is not the EOS: the ECC */
                emit_call(d, info, ni, ie, v == BADC ? -1 : v);
                d->sync = 0; return;
            }
        }
        if (d->bad_run > 8 || d->t >= 2 * NMAX) {            /* (lost: what we have, no ECC) */
            if (ie >= 0) emit_call(d, info, ni, ie, -1);
            d->sync = 0;
        }
    }
}

static void bit_in(void *u, int bit, float soft)
{
    struct dsc *d = (struct dsc *)u;
    (void)soft;
    bit = !bit;                                              /* the higher tone = B = binary 0 */
    d->hist = (d->hist << 1) | (uint32_t)bit;
    if (d->sync) {
        if (++d->nbits == 10) { d->nbits = 0; slot(d, chr(d->hist & 0x3FFu)); }
        return;
    }
    {   int c0 = chr(d->hist & 0x3FFu), c1 = chr((d->hist >> 10) & 0x3FFu), c2 = chr((d->hist >> 20) & 0x3FFu), j;
        if (c0 == 125 && c2 == 125 && c1 >= 104 && c1 <= 111) {               /* DX(j) RX(j) DX(j + 1) */
            j = 111 - c1;
            memset(d->dx, BADC, sizeof d->dx); memset(d->rx, BADC, sizeof d->rx);
            if (j + 1 < 6) d->dx[j + 1] = 125;
            d->t = 2 * (j + 1) + 1; d->sync = 1; d->nbits = 0; d->bad_run = 0;
        } else if (c1 == 125 && c0 >= 104 && c0 <= 110 && c2 == c0 + 1) {     /* RX(j - 1) DX(j) RX(j) */
            j = 111 - c0;
            memset(d->dx, BADC, sizeof d->dx); memset(d->rx, BADC, sizeof d->rx);
            d->t = 2 * (j + 1); d->sync = 1; d->nbits = 0; d->bad_run = 0;
        }
    }
}

void dsc_audio(void *st, const int16_t *x, uint32_t n)
{
    struct dsc *d = (struct dsc *)st;
    if (d->vhf) return;
    for (uint32_t i = 0; i < n; i++) fskdem_real(&d->fd, (float)x[i] * (1.0f / 32768.0f));
}
void dsc_iq(void *st, const int32_t *iq, uint32_t npairs)
{
    struct dsc *d = (struct dsc *)st;
    if (!d->vhf) return;
    for (uint32_t i = 0; i < npairs; i++) {
        float f = fmdisc(&d->fm, (float)iq[2 * i], (float)iq[2 * i + 1]);
        d->dcf += (f - d->dcf) * 0.0005f;                    /* (a carrier offset: the discriminator's mean) */
        fskdem_real(&d->fd, (f - d->dcf) * (1.0f / 4096.0f));
    }
}
