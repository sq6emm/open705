/* open705 product firmware - AX.25 1200 Bd AFSK receiver (Bell 202 on FM; amateur packet, APRS, the AX.25 telemetry of
 * VHF / UHF satellites; dg_dec.h). GPL-3, own code. A small receiver of its own (the APRS / D-PRS work has another; to be
 * merged).
 * Signal: the FM channel's IQ -> FM discriminator (dec_fsk.c) -> AFSK mark 1200 / space 2200 Hz, 1200 Bd (dec_fsk.c tone mode,
 * centre 1700 +- 500) -> NRZI (no change = 1) -> HDLC (flags 0x7E, a 0 after five 1s removed, seven 1s = abort), bytes LSB
 * first -> the FCS (CRC-16-CCITT, reflected, init / final 0xFFFF) -> addresses (6 characters << 1 + SSID; bit 0 of the SSID byte =
 * the last address), control, PID, information.
 * Lines: "SRC>DST,DIGI*,..: df+1234" (df: the carrier offset measured by the discriminator, Hz: the Doppler shift of a satellite
 * - shown, not tracked), then the information field (printable, others as '.') in 39-character lines. Only frames with a
 * right FCS are shown. */
#include <stdint.h>
#include <string.h>
#include "dg_dec.h"

#define MAXF 340                            /* bytes of a frame kept (AX.25 info up to 256 + addresses + FCS) */

struct ax25 {
    struct dec_io io;
    struct fskdem fd;
    struct fmdisc fm;
    float dc;
    int last, ones, nb, n, inframe;
    uint8_t cur;
    uint8_t f[MAXF];
    uint32_t frames, fcsbad;
};

uint32_t ax25_bytes(int sub) { return sub == 0 ? (uint32_t)sizeof(struct ax25) : 0u; }

static uint16_t crc_ccitt(const uint8_t *p, int n)
{
    uint16_t c = 0xFFFFu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (uint16_t)(c & 1u ? (c >> 1) ^ 0x8408u : c >> 1); }
    return (uint16_t)~c;
}

static void put(char *o, int *n, int c) { if (*n < 39) { o[(*n)++] = (char)c; o[*n] = 0; } }
static void frame_done(struct ax25 *a)
{
    char l[40]; int n = 0, i, na;
    if (a->n < 17) return;                                   /* (2 addresses + control + FCS at least) */
    if (crc_ccitt(a->f, a->n - 2) != (uint16_t)(a->f[a->n - 2] | a->f[a->n - 1] << 8)) { a->fcsbad++; return; }
    a->frames++;
    for (na = 0; na < 10 && 7 * na + 6 < a->n - 2; na++) if (a->f[7 * na + 6] & 1u) { na++; break; }
    l[0] = 0;
    for (int k = 0; k < na; k++) {                           /* SRC>DST,DIGI... (address 1 = destination, 2 = source) */
        int ad = k == 0 ? 1 : k == 1 ? 0 : k;
        const uint8_t *p = a->f + 7 * ad;
        int ssid = (p[6] >> 1) & 15;
        if (k == 1) put(l, &n, '>'); else if (k > 1) put(l, &n, ',');
        for (i = 0; i < 6; i++) { int c = p[i] >> 1; if (c != ' ') put(l, &n, c); }
        if (ssid) { put(l, &n, '-'); if (ssid >= 10) put(l, &n, '1'); put(l, &n, '0' + ssid % 10); }
        if (k > 1 && (p[6] & 0x80u)) put(l, &n, '*');
    }
    {   int df = (int)(a->dc + (a->dc < 0 ? -0.5f : 0.5f)), ad = df < 0 ? -df : df, d = 10000;
        put(l, &n, ':'); put(l, &n, ' '); put(l, &n, 'd'); put(l, &n, 'f'); put(l, &n, df < 0 ? '-' : '+');
        while (d > 1 && d > ad) d /= 10;
        for (; d; d /= 10) put(l, &n, '0' + ad / d % 10);
    }
    a->io.emit(a->io.user, l, a->dc, 0.0f, 1, a->n);
    i = 7 * na + 2;                                          /* control, PID: the information field from here */
    n = 0; l[0] = 0;
    for (; i < a->n - 2; i++) {
        int c = a->f[i];
        put(l, &n, c >= 32 && c < 127 ? c : '.');
        if (n == 39) { a->io.emit(a->io.user, l, a->dc, 0.0f, 1, 0); n = 0; l[0] = 0; }
    }
    if (n) a->io.emit(a->io.user, l, a->dc, 0.0f, 1, 0);
}

static void bit_in(void *u, int tone, float soft)
{
    struct ax25 *a = (struct ax25 *)u;
    int b = tone == a->last;                                 /* NRZI: no change = 1 */
    (void)soft;
    a->last = tone;
    if (b) {
        if (++a->ones >= 7) { a->inframe = 0; a->n = 0; }    /* abort / idle */
        else { a->cur = (uint8_t)(a->cur >> 1 | 0x80u); if (++a->nb == 8) goto byte; }
        return;
    }
    if (a->ones == 6) {                                      /* a flag */
        if (a->inframe && a->nb == 7) frame_done(a);         /* (the flag's 0 came after 7 bits of the "byte": a clean end) */
        a->inframe = 1; a->n = 0; a->nb = 0; a->ones = 0;
        return;
    }
    if (a->ones == 5) { a->ones = 0; return; }               /* a stuffed 0 */
    a->ones = 0;
    a->cur = (uint8_t)(a->cur >> 1);
    if (++a->nb < 8) return;
byte:
    a->nb = 0;
    if (a->inframe) { if (a->n < MAXF) a->f[a->n++] = a->cur; else { a->inframe = 0; a->n = 0; } }
}

int ax25_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io)
{
    struct ax25 *a = (struct ax25 *)mem;
    if (sub != 0 || bytes < sizeof *a) return -1;
    memset(a, 0, sizeof *a);
    a->io = *io;
    fskdem_init(&a->fd, (float)DEC_IQ_FS, 1700.0f, 1200.0f, 1.0f, bit_in, a);
    fskdem_dev(&a->fd, 500.0f);
    return 0;
}
void ax25_iq(void *st, const int32_t *iq, uint32_t npairs)
{
    struct ax25 *a = (struct ax25 *)st;
    for (uint32_t i = 0; i < npairs; i++) {
        float f = fmdisc(&a->fm, (float)iq[2 * i], (float)iq[2 * i + 1]);
        a->dc += (f - a->dc) * 0.002f;                       /* the carrier offset (Doppler), ~40 ms */
        fskdem_real(&a->fd, (f - a->dc) * (1.0f / 4096.0f));
    }
}
void ax25_audio(void *st, const int16_t *x, uint32_t n) { (void)st; (void)x; (void)n; }
