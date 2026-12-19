/* open705 product firmware - RTTY receiver (dgx.h). GPL-3.0-or-later, own implementation.
 *
 * Signal: two-tone FSK (dgx_fsk.c: search, AFC, demodulator), asynchronous ITA2 (ITU-T S.1): start bit (space), 5 data bits LSB
 * first (mark = 1), stop bit(s) (mark; 1.5 by convention, 1 to 2 accepted). Profiles: 45.45 Bd / 170 Hz (the amateur standard),
 * 50 / 170, 50 / 850 (DWD and other weather / press stations), 75 / 170. Mark = the upper tone on the USB-D dial (the higher RF
 * frequency: the standard); DGX_RTTY_REV: the lower (an LSB / reversed station).
 * UART: a mark -> space edge of the decision starts a character; each bit = the mean decision over its middle half (the sliding
 * correlator's output is one bit late by half a bit at the edge, so the middle of bit k is (k + 0.5) bits after the edge seen);
 * start must be space and stop mark, else the character is dropped (framing error). LTRS / FIGS shifts, unshift on space.
 * Output: dgx_text (a line at CR / LF, at 38 characters on a word boundary, or 2 s after the last character); freq = the tone
 * midpoint (audio Hz), snr in 2500 Hz from the spectrum, aux = the baud rate x 100. */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

#define FS      DGX_FSK_FS
#define MODE_ID 0x40

static const char ltrs[32] = { 0, 'E', '\n', 'A', ' ', 'S', 'I', 'U', '\r', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
                               'T', 'Z', 'L', 'W', 'H', 'Y', 'P', 'Q', 'O', 'B', 'G', 0, 'M', 'X', 'V', 0 };
/* ITA2 figures; the positions ITA2 leaves to national use as US-TTY has them: F '!', H '#', G '&', D (WRU) '$'; bell: nothing */
static const char figs[32] = { 0, '3', '\n', '-', ' ', '\'', '8', '7', '\r', '$', '4', 0, ',', '!', ':', '(',
                               '5', '+', ')', '2', '#', '6', '0', '1', '9', '?', '&', 0, '.', '/', '=', 0 };
static const struct { float baud, shift; } prof[DGX_RTTY_NPROF] = { { 45.45f, 170.0f }, { 50.0f, 170.0f }, { 50.0f, 850.0f }, { 75.0f, 170.0f } };

static void put_char(dgx_rtty_t *d, uint32_t code)
{
    char c;
    if (code == 31u) { d->figs = 0; return; }
    if (code == 27u) { d->figs = 1; return; }
    if (code == 4u) d->figs = 0;                                 /* unshift on space */
    c = d->figs ? figs[code] : ltrs[code];
    if (!c) return;
    d->chars++;
    d->tx.freq = d->f.fc; d->tx.snr = d->f.snr_db;
    dgx_text_put(&d->tx, c, d->on_result, d->user, MODE_ID);
}

static void uart(void *ctx, float v)
{
    dgx_rtty_t *d = ctx;
    float L = FS / d->f.baud, t;
    if (v == 0.0f) { d->st = 0; return; }                        /* squelched */
    if (d->st == 0) {                                            /* idle: wait for mark, then the edge into space */
        if (v > 0.0f) d->st = 1;
        return;
    }
    if (d->st == 1) {
        if (v < 0.0f) { d->st = 2; d->cnt = 0.0f; d->bits = 0; d->nb = 0; d->bacc = 0.0f; d->bn = 0; }
        return;
    }
    d->cnt += 1.0f;
    t = d->cnt / L - (float)d->nb;                               /* position inside bit nb, 0..1 */
    if (t >= 0.25f && t < 0.75f) { d->bacc += v; d->bn++; }
    if (t >= 0.75f && d->bn) {                                   /* bit nb decided */
        int one = d->bacc > 0.0f;
        if (d->nb == 0) { if (one) { d->st = 1; return; } }     /* not a start bit: wait for the next edge */
        else if (d->nb <= 5) d->bits |= (uint8_t)(one << (d->nb - 1));
        else {                                                   /* stop */
            if (one) put_char(d, d->bits); else d->frame_err++;
            d->st = one ? 1 : 0;
            return;
        }
        d->nb++; d->bacc = 0.0f; d->bn = 0;
    }
}
static void on_lock(void *ctx) { dgx_rtty_t *d = ctx; d->st = 0; d->figs = 0; }
static void on_unlock(void *ctx) { dgx_rtty_t *d = ctx; dgx_text_flush(&d->tx, d->on_result, d->user, MODE_ID); }

int dgx_rtty_init(dgx_rtty_t *d, int sub, digi_result_fn fn, void *user)
{
    int p = sub & 7;
    if (p >= DGX_RTTY_NPROF || (sub & ~0x0F)) return DIGI_ERR_ARG;
    memset(d, 0, sizeof *d);
    dgx_fsk_init(&d->f, prof[p].baud, prof[p].shift, (sub & DGX_RTTY_REV) != 0);
    d->f.on_v = uart; d->f.on_lock = on_lock; d->f.on_unlock = on_unlock; d->f.ctx = d;
    d->on_result = fn; d->user = user;
    d->tx.aux = (int32_t)(prof[p].baud * 100.0f + 0.5f);
    return 0;
}

void dgx_rtty_feed(dgx_rtty_t *d, const int16_t *x, uint32_t n)
{
    dgx_fsk_feed(&d->f, x, n);
    dgx_text_tick(&d->tx, n, 16000u, d->on_result, d->user, MODE_ID);   /* (2 s at 8 kS/s) */
}
