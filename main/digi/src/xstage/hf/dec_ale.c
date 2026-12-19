/* SPDX-License-Identifier: GPL-3.0-or-later
 * dec_ale.c - 2G ALE (MIL-STD-188-141B Appendix A / FED-STD-1045) receiver on 8 kS/s USB audio (digi_x.h).
 *
 * Air interface: 8-FSK, tones 750 .. 2500 Hz in 250 Hz steps, Gray coded (symbol 000 750 Hz, 001 1000,
 * 011 1250, 010 1500, 110 1750, 111 2000, 101 2250, 100 2500 Hz; 3 bits a symbol, MSB first; cross-checked with gr-ale), 125 symbols/s (8 ms = 64 samples:
 * the tones are orthogonal over one symbol).  A word = 24 bits: preamble (3) + three 7-bit characters.  Each 12-bit half is
 * Golay(24,12) encoded (systematic, generator x^11 + x^9 + x^7 + x^6 + x^5 + x + 1 plus an even overall parity bit as the LSB of
 * the 12 check bits), the check bits of the second half inverted; the two codewords are interleaved bit by bit (A23 B23 A22 ... B0)
 * plus a stuff bit = 49 bits, sent three times = 147 bits = 49 symbols = 392 ms (Tw).  Receiver: votes 2 of 3, de-interleaves,
 * corrects up to 3 errors per half.  Preambles: 0 DATA, 1 THRU, 2 TO, 3 TWAS, 4 FROM, 5 TIS, 6 CMD, 7 REP (the values of LinuxALE /
 * gr-ale, GPL-3).  Characters: ASCII-38 (A-Z 0-9 @ ?) in addresses, ASCII-64 (0x20 .. 0x5F) after CMD.
 *
 * Own code.  Demodulator: the 8 tone DFTs over the last 64 samples every 8 samples (8 symbol phases, each its own symbol stream);
 * at every symbol of every phase the last 49 symbols are tried as a word; a new word is acquired with <= 1 corrected error per half
 * and <= 6 split votes, words one Tw after an accepted one with <= 3 errors and <= 20 split votes; the best phase of a word wins.
 * Frames: TO / TIS / TWAS / CMD / THRU / FROM start an address (or command) field, DATA continues it, REP starts a repeat of the
 * previous field type; repeats of the same field collapse; '@' fill characters are dropped.  A frame ends 2 Tw after its last
 * word: one line "ALE TWAS SQ6EMM" (sounding), "ALE TO XYZ TIS ABC" (call), "ALE TO XYZ CMD AMD HELLO TIS ABC" (with an AMD
 * message).  Line: snr_db = tone SNR in 2500 Hz (the mean over the frame's words), quality = 100 - 4 x (corrected errors + split
 * votes / 4) of the best word, aux = words in the frame.  CPU: about 2.5 M flops/s for the DFTs (~1 % of the A9). */
#include <stdint.h>
#include <string.h>
#include "digi.h"
#include "digi_math.h"
#include "digi_x.h"

#define AL_N      64u                  /* samples per symbol */
#define AL_HOP    8u                   /* phases */
#define AL_RING   4096u
#define AL_SYMS   64u                  /* symbol history per phase (>= 49, power of two) */
#define AL_TW     (49u * AL_N)         /* samples per word */
#define AL_MAXF   6
#define AL_FLD    40
#define GRAY(k)   ((k) ^ ((k) >> 1))   /* tone index (0 = 750 Hz) -> its 3-bit symbol (MIL-STD-188-141 App. A, gr-ale) */

static const char *const AL_PRE[8] = { "DATA", "THRU", "TO", "TWAS", "FROM", "TIS", "CMD", "REP" };
enum { P_DATA = 0, P_THRU, P_TO, P_TWAS, P_FROM, P_TIS, P_CMD, P_REP };

typedef struct { uint8_t type; uint8_t n; char txt[AL_FLD]; } al_field_t;
typedef struct {
    digi_x_cfg_t cfg;
    int16_t  ring[AL_RING]; uint32_t rd, wr;
    float    x[AL_N]; uint32_t xpos;            /* the last 64 samples (circular) */
    uint32_t nsamp;                             /* samples processed */
    float    wc[8][AL_N], ws[8][AL_N];          /* tone DFT tables (cos, -sin) by absolute sample index mod 64 */
    uint8_t  sym[AL_HOP][AL_SYMS]; uint32_t nsym[AL_HOP];
    float    sp[AL_HOP][AL_SYMS], np_[AL_HOP][AL_SYMS];   /* tone power / mean other-tone power of each symbol */
    float    lb[AL_HOP][AL_SYMS][3];             /* soft bits of each symbol: max log power over tones with the bit 0 minus with 1 */
    uint16_t gtab[4096];                        /* Golay check bits of 12 data bits */
    uint16_t etab[4096];                        /* syndrome -> data correction (bits 0..11) | weight << 12, 0xF000 = uncorrectable */
    /* word acceptance */
    uint32_t last_t; uint8_t have_last;
    uint32_t pend_t; uint32_t pend_w; int pend_score; uint8_t have_pend; float pend_snr;
    /* frame */
    al_field_t f[AL_MAXF]; int nf; int cur;     /* cur: field being filled (-1 none) */
    uint8_t  last_type;
    uint32_t frame_last_t; int words; int best_score; float snr_sum;
    uint32_t lines, words_total;
} al_t;

static uint32_t golay_par(uint32_t d)                   /* check bits: (d(x) x^11 mod g) << 1 | even parity */
{
    uint32_t r = 0, w;
    const uint32_t g = (1u << 11) | (1u << 9) | (1u << 7) | (1u << 6) | (1u << 5) | (1u << 1) | 1u;
    for (int i = 11; i >= 0; i--) {                     /* d(x) x^11 mod g(x) bit-serially, d bit i = x^i, MSB first */
        uint32_t fb = ((d >> i) & 1u) ^ ((r >> 10) & 1u);
        r = (r << 1) & 0x7FFu;
        if (fb) r ^= g & 0x7FFu;
    }
    w = 0;
    for (uint32_t v = d | (r << 12); v; v >>= 1) w += v & 1u;
    return (r << 1) | (w & 1u);
}
static void golay_tables(al_t *s)
{
    for (uint32_t d = 0; d < 4096u; d++) s->gtab[d] = (uint16_t)golay_par(d);
    for (uint32_t i = 0; i < 4096u; i++) s->etab[i] = 0xF000u;
    s->etab[0] = 0;
    /* every error pattern of weight 1 .. 3 (distance 8: their syndromes are distinct); a bit index -1 = none */
    for (int a = 0; a < 24; a++) for (int b = a; b < 24; b++) for (int c = b; c < 24; c++) {
        uint32_t e = (1u << a) | (1u << b) | (1u << c), ed = e >> 12, syn = (e & 0xFFFu) ^ s->gtab[ed];
        uint32_t w = 1u + (b > a) + (c > b);
        if (b == a && c > b) continue;                  /* (weight 2 is counted as a < b = c; a = b < c is the same pattern) */
        if ((s->etab[syn] & 0xF000u) == 0xF000u || (s->etab[syn] >> 12) > w) s->etab[syn] = (uint16_t)(ed | (w << 12));
    }
}
static int golay_dec(const al_t *s, uint32_t cw, uint32_t *d)   /* 24-bit codeword (data << 12 | check) -> errors, -1 uncorrectable */
{
    uint32_t dd = cw >> 12, syn = (cw & 0xFFFu) ^ s->gtab[dd], e = s->etab[syn];
    if ((e & 0xF000u) == 0xF000u) return -1;
    *d = dd ^ (e & 0xFFFu);
    return (int)(e >> 12);
}

static int al_init(void *st, const digi_x_cfg_t *cfg)
{
    al_t *s = (al_t *)st;
    if (!s || !cfg) return DIGI_ERR_ARG;
    memset(s, 0, sizeof *s);
    s->cfg = *cfg; s->cur = -1;
    for (int k = 0; k < 8; k++)
        for (uint32_t n = 0; n < AL_N; n++) {
            float sn, cs;
            dm_sincos_u32((uint32_t)((6u + 2u * (uint32_t)k) * n) << 26, &sn, &cs);   /* bin 6 + 2k of 64: 750 + 250 k Hz */
            s->wc[k][n] = cs; s->ws[k][n] = -sn;
        }
    golay_tables(s);
    return 0;
}
static void al_feed(void *st, const int16_t *x, uint32_t n)
{
    al_t *s = (al_t *)st;
    for (uint32_t i = 0; i < n; i++) {
        if (s->wr - s->rd >= AL_RING) s->rd++;
        s->ring[s->wr++ & (AL_RING - 1u)] = x[i];
    }
}

static int valid38(int c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '@' || c == '?'; }
static int valid64(int c) { return c >= 0x20 && c <= 0x5F; }

static void emit(al_t *s)
{
    digi_result_t r; int k = 0;
    memset(&r, 0, sizeof r);
    r.mode = DIGI_X;
    memcpy(r.text, "ALE", 3); k = 3;
    for (int i = 0; i < s->nf && k < (int)sizeof r.text - 2; i++) {
        const char *t = AL_PRE[s->f[i].type];
        r.text[k++] = ' ';
        while (*t && k < (int)sizeof r.text - 1) r.text[k++] = *t++;
        if (s->f[i].n && k < (int)sizeof r.text - 1) r.text[k++] = ' ';
        for (int j = 0; j < s->f[i].n && k < (int)sizeof r.text - 1; j++) r.text[k++] = s->f[i].txt[j];
    }
    r.text[k] = 0;
    r.snr_db = s->words ? s->snr_sum / (float)s->words : 0.0f;
    r.quality = (int16_t)s->best_score; r.aux = s->words;
    s->lines++;
    if (s->nf && s->words >= 2 && s->cfg.on_result) s->cfg.on_result(s->cfg.user, &r);   /* (ALE never sends a lone word) */
    s->nf = 0; s->cur = -1; s->words = 0; s->best_score = 0; s->snr_sum = 0.0f; s->last_type = 0xFF;
}
static void field_close(al_t *s)
{
    al_field_t *f;
    int n;
    if (s->cur < 0) return;
    f = &s->f[s->cur];
    n = 0;                                              /* '@' fill out (addresses) */
    if (f->type != P_CMD) { for (int j = 0; j < f->n; j++) if (f->txt[j] != '@') f->txt[n++] = f->txt[j]; f->n = (uint8_t)n; }
    else { while (f->n && f->txt[f->n - 1] == ' ') f->n--; }
    for (int i = 0; i < s->cur; i++)                    /* a repeat of an earlier field: dropped */
        if (s->f[i].type == f->type && s->f[i].n == f->n && !memcmp(s->f[i].txt, f->txt, f->n)) { s->nf = s->cur; break; }
    s->cur = -1;
}
static void field_open(al_t *s, int type)
{
    field_close(s);
    if (s->nf >= AL_MAXF) return;
    s->cur = s->nf++;
    s->f[s->cur].type = (uint8_t)type; s->f[s->cur].n = 0;
}
static void word(al_t *s, uint32_t w, int score, float snr)
{
    int pre = (int)(w >> 21) & 7, ch[3] = { (int)(w >> 14) & 0x7F, (int)(w >> 7) & 0x7F, (int)w & 0x7F };
    int txt = s->cur >= 0 && s->f[s->cur].type == P_CMD;
    if (pre == P_DATA || pre == P_REP) {
        if (s->last_type == 0xFF) return;               /* (no field to continue) */
        if (pre == P_REP) field_open(s, s->last_type);
    } else {
        field_open(s, pre); s->last_type = (uint8_t)pre; txt = pre == P_CMD;
    }
    for (int i = 0; i < 3; i++) {
        if (!(txt ? valid64(ch[i]) : valid38(ch[i]))) continue;
        if (s->cur >= 0 && s->f[s->cur].n < AL_FLD) s->f[s->cur].txt[s->f[s->cur].n++] = (char)ch[i];
    }
    s->words++; s->words_total++; s->snr_sum += snr;
    if (score > s->best_score) s->best_score = score;
    s->frame_last_t = s->nsamp;
}

/* the last 49 symbols of phase p as a word: 0 = a word (w, errors, split votes) */
static int try_word(const al_t *s, int p, uint32_t *w, int *err, int *split, float *snr)
{
    uint8_t b[147], v[49]; float L[147];
    uint32_t A = 0, B = 0, da, db, base = s->nsym[p] - 49u;
    int ea, eb, sp = 0;
    float ps = 0.0f, pn = 0.0f;
    for (uint32_t j = 0, q = 0; j < 49u; j++) {
        uint32_t k = (base + j) & (AL_SYMS - 1u);
        uint8_t y = s->sym[p][k];
        for (int t = 0; t < 3; t++) { L[q] = s->lb[p][k][t]; b[q++] = (uint8_t)((y >> (2 - t)) & 1u); }
        ps += s->sp[p][k]; pn += s->np_[p][k];
    }
    for (int i = 0; i < 49; i++) {                      /* soft vote: the sum of the three copies' metrics; split = the copies disagree */
        int c = b[i] + b[i + 49] + b[i + 98];
        v[i] = L[i] + L[i + 49] + L[i + 98] < 0.0f; sp += c == 1 || c == 2;
    }
    for (int i = 0; i < 48; i += 2) { A = (A << 1) | v[i]; B = (B << 1) | v[i + 1]; }
    B ^= 0xFFFu;
    if ((ea = golay_dec(s, A, &da)) < 0 || (eb = golay_dec(s, B, &db)) < 0) return -1;
    *w = (da << 12) | db; *err = ea > eb ? ea : eb; *split = sp;
    /* SNR in 2500 Hz: (tone power - noise per bin) / noise per bin x 125 Hz / 2500 */
    *snr = pn > 0.0f && ps > pn ? 10.0f * dm_log10f((ps - pn) / pn * (125.0f / 2500.0f)) : -30.0f;
    return 0;
}
static int chars_ok(uint32_t w)
{
    int pre = (int)(w >> 21) & 7;
    for (int i = 0; i < 3; i++) {                       /* DATA / REP may continue a command: ASCII-64 */
        int c = (int)(w >> (14 - 7 * i)) & 0x7F;
        if (pre == P_CMD || pre == P_DATA || pre == P_REP ? !valid64(c) : !valid38(c)) return 0;
    }
    return 1;
}

static void symbol(al_t *s, int p, const float *pw)
{
    int best = 0; float tot = 0.0f;
    uint32_t k = s->nsym[p] & (AL_SYMS - 1u);
    for (int i = 0; i < 8; i++) { tot += pw[i]; if (pw[i] > pw[best]) best = i; }
    s->sym[p][k] = (uint8_t)GRAY(best); s->sp[p][k] = pw[best]; s->np_[p][k] = (tot - pw[best]) / 7.0f;
    for (int t = 0; t < 3; t++) {
        float m0 = 0.0f, m1 = 0.0f;
        for (int i = 0; i < 8; i++) { if ((GRAY(i) >> (2 - t)) & 1) { if (pw[i] > m1) m1 = pw[i]; } else if (pw[i] > m0) m0 = pw[i]; }
        s->lb[p][k][t] = dm_fast_log2f(m0 + 1e-12f) - dm_fast_log2f(m1 + 1e-12f);
    }
    s->nsym[p]++;
    if (s->nsym[p] < 49u) return;
    {
        uint32_t w; int err, sp; float snr;
        uint32_t d = s->nsamp - s->last_t, rm = d;
        int expect = 0;
        if (s->have_last) {                             /* the words of a frame follow each other every Tw exactly (+- 2 phases) */
            if (d < AL_TW - 16u) return;                /* inside the accepted word */
            while (rm >= AL_TW) rm -= AL_TW;            /* (no divider: a few subtractions per symbol) */
            expect = d < 4u * AL_TW && (rm <= 16u || rm >= AL_TW - 16u);
        }
        if (try_word(s, p, &w, &err, &sp, &snr)) return;
        if (!chars_ok(w)) return;
        if (expect ? (err > 3 || sp > 24) : (err > 1 || sp > 8)) return;
        {
            int score = 100 - 4 * (err + sp / 4);
            if (s->have_pend && s->nsamp - s->pend_t < 3u * AL_HOP) {
                if (score > s->pend_score) { s->pend_w = w; s->pend_score = score; s->pend_t = s->nsamp; s->pend_snr = snr; }
            } else if (!s->have_pend) {
                s->have_pend = 1; s->pend_w = w; s->pend_score = score; s->pend_t = s->nsamp; s->pend_snr = snr;
            }
        }
    }
}

static void sample(al_t *s, float xv)
{
    s->x[s->xpos] = xv; s->xpos = (s->xpos + 1u) & (AL_N - 1u);
    s->nsamp++;
    if (!(s->nsamp & (AL_HOP - 1u))) {                  /* a symbol of phase (nsamp / 8) mod 8 ends here */
        float pw[8];
        int p = (int)((s->nsamp >> 3) & (AL_HOP - 1u));
        for (int k = 0; k < 8; k++) {
            float re = 0.0f, im = 0.0f;
            const float *c = s->wc[k], *sn = s->ws[k];
            /* x[(xpos + n) & 63] is the sample of absolute index nsamp - 64 + n: the table runs on the absolute index */
            uint32_t a = (s->nsamp - AL_N) & (AL_N - 1u);
            for (uint32_t n = 0; n < AL_N; n++) { float v = s->x[(s->xpos + n) & (AL_N - 1u)]; uint32_t m = (a + n) & (AL_N - 1u); re += v * c[m]; im += v * sn[m]; }
            pw[k] = re * re + im * im;
        }
        symbol(s, p, pw);
    }
    if (s->have_pend && s->nsamp - s->pend_t >= 3u * AL_HOP) {             /* the best phase of a word: accept it */
        s->have_pend = 0; s->last_t = s->pend_t; s->have_last = 1;
        word(s, s->pend_w, s->pend_score, s->pend_snr);
    }
    if (s->words && s->nsamp - s->frame_last_t > 2u * AL_TW + AL_TW / 2u) { field_close(s); emit(s); s->have_last = 0; }
}

static int al_step(void *st, uint32_t budget_us)
{
    al_t *s = (al_t *)st;
    uint32_t n = (budget_us / 1000u + 1u) * 1024u;      /* ~1 ms per 1024 samples on the A9 */
    while (n-- && s->rd != s->wr) sample(s, (float)s->ring[s->rd++ & (AL_RING - 1u)] * (1.0f / 32768.0f));
    return s->rd != s->wr ? DIGI_BUSY : DIGI_IDLE;
}

const digi_xmode_t digi_xmode_ale = {
    .name = "ale", .input = DIGI_X_AUDIO, .nsub = 1, .iq_rate_min = 0, .state_bytes = sizeof(al_t),
    .init = al_init, .feed_iq = 0, .feed_audio = al_feed, .step = al_step,
};
/* (tests) the encoder side of the Golay code */
uint32_t ale_golay_check(uint32_t d) { return golay_par(d & 0xFFFu); }
