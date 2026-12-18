/* open705 product firmware - POCSAG pager receiver (ITU-R M.584; dg_dec.h). GPL-3, own code.
 *
 * Signal: direct FSK on an FM channel, +-4.5 kHz, NRZ, 512 / 1200 / 2400 Bd (all three decoded at once from the channel's IQ:
 * the FM discriminator of dec_fsk.c, integrate and dump, a DPLL each); either polarity (found from the sync codeword).
 * Preamble 1010..., then batches: the sync codeword 0x7CD215D8 and 8 frames of 2 codewords. Codeword (32 bit, MSB first): bit 31
 * 0 = address (bits 30..13 the address' upper 18 bits - the lower 3 = the frame -, bits 12..11 the function 0..3) / 1 = message
 * (bits 30..11, 20 data bits), bits 10..1 BCH(31,21) check (x^10 + x^9 + x^8 + x^6 + x^5 + x^3 + 1), bit 0 even parity; idle
 * 0x7A89C197. Numeric: 4-bit BCD sent LSB first ("0123456789*U -)("); alphanumeric: 7-bit ASCII sent LSB first. Up to two bit
 * errors a codeword are corrected (syndrome search). Lines: "<address> F<f> N: 0123..." / "<address> F<f> A: text" (function 0 =
 * numeric, 3 = alphanumeric, 1 / 2 by the content), "<address> F<f> TONE" (no message), longer text continued on more lines. */
#include <stdint.h>
#include <string.h>
#include "dg_dec.h"

#define SYNC  0x7CD215D8u
#define IDLE  0x7A89C197u
#define MAXB  1600                          /* data bits of one message kept (80 message codewords) */

struct prate {
    struct fskdem fd;
    uint32_t sr, cw;
    int state, inv, ncw, nbits;             /* state 0 hunting, 1 in a batch (ncw codewords of 16 taken, nbits of the next) */
    int have, func, nd, errs;
    uint32_t addr;
    uint8_t data[MAXB / 8];
    struct pocsag *top;
    uint16_t baud;
};
struct pocsag {
    struct dec_io io;
    struct prate r[3];
    uint32_t msgs, cws, fixed, bad;
};

uint32_t pocsag_bytes(int sub) { return sub >= 0 && sub <= 3 ? (uint32_t)sizeof(struct pocsag) : 0u; }

static int ones(uint32_t x) { x = x - ((x >> 1) & 0x55555555u); x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u); return (int)((((x + (x >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24); }
static int cw_ok(uint32_t cw)
{
    uint32_t r = cw >> 1;                                   /* bits 31..1: 31 bits, the BCH codeword */
    for (int i = 30; i >= 10; i--) if (r & (1u << i)) r ^= 0x769u << (i - 10);
    return r == 0 && !(ones(cw) & 1);
}
/* 0 = right, 1 / 2 = corrected that many bits, -1 = not correctable */
static int cw_fix(uint32_t *cw)
{
    if (cw_ok(*cw)) return 0;
    for (int i = 0; i < 32; i++) if (cw_ok(*cw ^ (1u << i))) { *cw ^= 1u << i; return 1; }
    for (int i = 0; i < 32; i++) for (int j = i + 1; j < 32; j++) if (cw_ok(*cw ^ (1u << i) ^ (1u << j))) { *cw ^= (1u << i) | (1u << j); return 2; }
    return -1;
}

static int bitat(const struct prate *p, int i) { return (p->data[i >> 3] >> (7 - (i & 7))) & 1; }
static void emit_msg(struct prate *p)
{
    struct pocsag *t = p->top;
    char l[48], txt[MAXB / 4 + 2]; int n = 0, nt = 0, alpha, k;
    if (!p->have) return;
    p->have = 0;
    alpha = p->func == 3;
    if (p->func == 1 || p->func == 2) {                     /* by the content: alphanumeric when it reads as text */
        int pr = 0, tot = 0;
        for (int i = 0; i + 7 <= p->nd; i += 7) { int c = 0; for (k = 0; k < 7; k++) c |= bitat(p, i + k) << k; if (!c) break; tot++; pr += (c >= 32 && c < 127) || c == 10 || c == 13; }
        alpha = tot > 0 && pr * 10 >= tot * 9;
    }
    if (alpha) {
        for (int i = 0; i + 7 <= p->nd; i += 7) {
            int c = 0; for (k = 0; k < 7; k++) c |= bitat(p, i + k) << k;
            if (c == 0 || c == 3 || c == 4) break;           /* NUL / ETX / EOT */
            if (c == 10 || c == 13) c = ' ';
            if (c >= 32 && c < 127 && nt < (int)sizeof txt - 1) txt[nt++] = (char)c;
        }
    } else {
        static const char NUM[17] = "0123456789*U -)(";
        for (int i = 0; i + 4 <= p->nd; i += 4) {
            int c = bitat(p, i) | bitat(p, i + 1) << 1 | bitat(p, i + 2) << 2 | bitat(p, i + 3) << 3;
            if (nt < (int)sizeof txt - 1) txt[nt++] = NUM[c];
        }
        while (nt && txt[nt - 1] == ' ') nt--;               /* (the fill of the last codeword: spaces, 0xC) */
    }
    txt[nt] = 0;
    {   uint32_t a = p->addr, d = 1000000u;                 /* "<address> F<f> X: " */
        while (d > a && d > 1) d /= 10;
        for (; d; d /= 10) l[n++] = (char)('0' + a / d % 10);
        l[n++] = ' '; l[n++] = 'F'; l[n++] = (char)('0' + p->func); l[n++] = ' ';
        if (!p->nd) { memcpy(l + n, "TONE", 5); n += 4; }
        else { l[n++] = alpha ? 'A' : 'N'; l[n++] = ':'; l[n++] = ' '; }
    }
    t->msgs++;
    {   int i = 0, first = 1;
        do {                                                /* the first line after the header, the rest in 39-character lines */
            int room = 39 - n;
            while (room > 0 && i < nt) { l[n++] = txt[i++]; room--; }
            l[n] = 0;
            if (p->errs && i >= nt && n <= 37) { l[n++] = ' '; l[n++] = '?'; l[n] = 0; }   /* (a codeword could not be corrected) */
            t->io.emit(t->io.user, l, (float)p->baud, 0.0f, p->errs ? 0 : 1, (int)p->addr);
            n = 0; first = 0;
        } while (i < nt);
        (void)first;
    }
}

static void codeword(struct prate *p, uint32_t cw, int frame)
{
    struct pocsag *t = p->top;
    int fx = cw_fix(&cw);
    t->cws++;
    if (fx > 0) t->fixed++;
    if (fx < 0) {
        t->bad++;
        if (p->have) {                                       /* (inside a message: 20 bits lost, marked) */
            p->errs++;
            for (int k = 0; k < 20 && p->nd < MAXB; k++, p->nd++) p->data[p->nd >> 3] &= (uint8_t)~(0x80u >> (p->nd & 7));
        }
        return;
    }
    if (cw == IDLE) { emit_msg(p); return; }
    if (!(cw & 0x80000000u)) {                               /* an address */
        emit_msg(p);
        p->have = 1; p->nd = 0; p->errs = 0;
        p->addr = ((cw >> 13) & 0x3FFFFu) << 3 | (uint32_t)frame;
        p->func = (int)((cw >> 11) & 3u);
        return;
    }
    if (p->have)
        for (int k = 19; k >= 0 && p->nd < MAXB; k--, p->nd++) {
            uint8_t m = (uint8_t)(0x80u >> (p->nd & 7));
            if ((cw >> (11 + k)) & 1u) p->data[p->nd >> 3] |= m; else p->data[p->nd >> 3] &= (uint8_t)~m;
        }
}

static void rbit(void *u, int bit, float soft)
{
    struct prate *p = (struct prate *)u;
    (void)soft;
    p->sr = (p->sr << 1) | (uint32_t)(bit != 0);
    if (p->state == 0) {
        if (ones(p->sr ^ SYNC) <= 2) { p->inv = 0; p->state = 1; p->ncw = 0; p->nbits = 0; }
        else if (ones(p->sr ^ ~SYNC) <= 2) { p->inv = 1; p->state = 1; p->ncw = 0; p->nbits = 0; }
        return;
    }
    if (++p->nbits < 32) return;
    p->nbits = 0;
    {   uint32_t cw = p->inv ? ~p->sr : p->sr;
        if (p->ncw == 16) {                                  /* the next batch's sync codeword, or the end of the transmission */
            if (ones(cw ^ SYNC) <= 3) { p->ncw = 0; return; }
            emit_msg(p); p->state = 0; return;
        }
        codeword(p, cw, p->ncw / 2);
        p->ncw++;
    }
}

int pocsag_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io)
{
    static const uint16_t BAUD[3] = { 512, 1200, 2400 };
    struct pocsag *s = (struct pocsag *)mem;
    if (sub < 0 || sub > 3 || bytes < sizeof *s) return -1;
    memset(s, 0, sizeof *s);
    s->io = *io;
    for (int i = 0; i < 3; i++) {
        struct prate *p = &s->r[i];
        p->top = s; p->baud = BAUD[i];
        fskdem_init(&p->fd, (float)DEC_IQ_FS, 0.0f, (float)BAUD[i], 0.0f, rbit, p);
        p->fd.box = 1;                                       /* (the IQ FIR is the filter: a boxcar would null +-4.5 kHz) */
        p->fd.th = 0.6f;                                     /* (rad / sample: half of 4.5 kHz at 12 kS/s is 1.18) */
        if (sub && sub != i + 1) p->fd.bit = 0;              /* sub 1..3: one rate only */
    }
    return 0;
}

void pocsag_iq(void *st, const int32_t *iq, uint32_t npairs)
{
    struct pocsag *s = (struct pocsag *)st;
    for (uint32_t i = 0; i < npairs; i++) {
        float re = (float)iq[2 * i], im = (float)iq[2 * i + 1];
        for (int k = 0; k < 3; k++) if (s->r[k].fd.bit) fskdem_cplx(&s->r[k].fd, re, im);
    }
}
void pocsag_audio(void *st, const int16_t *x, uint32_t n) { (void)st; (void)x; (void)n; }
