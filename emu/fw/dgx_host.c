/* open705 - host runner of the own stream decoders (main/firmware/dg/dgx*.c), for development and the host references.
 *   docker run --rm -v "$PWD":/w -w /w gcc:13 sh -c 'gcc -O2 -Imain/firmware/dg -Imain/digi/include -Imain/digi/src/core \
 *       emu/fw/dgx_host.c main/firmware/dg/dgx*.c main/digi/src/core/digi_math.c -lm -o out/dgx/host && out/dgx/host rtty 0 x.wav'
 * Input: a 16-bit mono WAV (8 kS/s audio) or, for acars, a 16-bit stereo WAV (I, Q at 12 kS/s). One line per result:
 *   text|snr|freq|aux|quality */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dgx.h"

int dgx_fmt(char *o, int cap, const char *fmt, ...)
{
    va_list ap; int n;
    if (cap <= 0) return 0;
    va_start(ap, fmt); n = vsnprintf(o, (size_t)cap, fmt, ap); va_end(ap);
    return n < 0 ? 0 : n >= cap ? cap - 1 : n;
}

static void out(void *u, const digi_result_t *r)
{
    (void)u;
    printf("%s|%+.1f|%.1f|%d|%d\n", r->text, (double)r->snr_db, (double)r->freq_hz, (int)r->aux, (int)r->quality);
}

int main(int argc, char **argv)
{
    static int16_t x[1 << 24];
    static union dgx_any u;
    FILE *f;
    uint32_t n, i, step = 400;
    int sub;
    if (argc < 4) { fprintf(stderr, "usage: host rtty|navtex|acars|psk|sstv sub file.wav\n"); return 2; }
    sub = atoi(argv[2]);
    f = fopen(argv[3], "rb");
    if (!f) return 2;
    fseek(f, 44, SEEK_SET);
    n = (uint32_t)fread(x, 2, sizeof x / 2, f); fclose(f);
    if (!strcmp(argv[1], "rtty")) {
        dgx_rtty_t *d = &u.rtty;
        if (dgx_rtty_init(d, sub, out, 0)) return 3;
        for (i = 0; i < n; i += step) dgx_rtty_feed(d, x + i, n - i < step ? n - i : step);
        dgx_text_flush(&d->tx, out, 0, 0);
        fprintf(stderr, "chars %u frame_err %u locked %u fc %.1f snr %.1f\n", d->chars, d->frame_err, d->f.locked, (double)d->f.fc, (double)d->f.snr_db);
    } else if (!strcmp(argv[1], "navtex")) {
        dgx_navtex_t *d = &u.navtex; char l[2048];
        if (dgx_navtex_init(d, sub, out, 0)) return 3;
        for (i = 0; i < n; i += step) dgx_navtex_feed(d, x + i, n - i < step ? n - i : step);
        dgx_text_flush(&d->tx, out, 0, 0);
        dgx_navtex_list(d, l, sizeof l);
        fprintf(stderr, "chars %u errs %u msgs %u repeats %u synced %u inv %u fc %.1f snr %.1f\nlist:\n%s\n", d->chars, d->errs, d->msgs, d->repeats,
                d->synced, d->inv, (double)d->f.fc, (double)d->f.snr_db, l);
    }
    else if (!strcmp(argv[1], "psk")) {
        dgx_psk_t *d = &u.psk;
        if (dgx_psk_init(d, sub, out, 0)) return 3;
        for (i = 0; i < n; i += step) dgx_psk_feed(d, x + i, n - i < step ? n - i : step);
        dgx_text_flush(&d->tx, out, 0, 0);
        fprintf(stderr, "chars %u locked %u f %.2f snr %.1f q %.2f\n", d->chars, d->locked, (double)d->f, (double)d->snr_db, (double)d->q);
    }
    else if (!strcmp(argv[1], "acars")) {
        /* a stereo 12 kS/s WAV = I, Q; any other rate (acarsdec's test.wav: 4 channels of AM audio at 12500 Hz): channel `sub`
         * resampled to 12 kS/s (linear) and put on a carrier (I = 1 + audio, Q = 0) */
        static int32_t iq[2 * 4096];
        dgx_acars_t *d = &u.acars;
        uint8_t hd[44]; uint32_t ch, rate, k = 0;
        f = fopen(argv[3], "rb"); if (!f || fread(hd, 1, 44, f) != 44) return 2; fclose(f);
        ch = hd[22] | hd[23] << 8; rate = hd[24] | hd[25] << 8 | (uint32_t)hd[26] << 16;
        dgx_acars_init(d, out, 0);
        if (ch == 2 && rate == 12000) {
            for (i = 0; i + 1 < n; i += 2) { iq[2 * k] = x[i] * 1000; iq[2 * k + 1] = x[i + 1] * 1000; if (++k == 4096) { dgx_acars_feed(d, iq, k); k = 0; } }
        } else {
            uint32_t frames = n / ch; double pos = 0.0, stepr = (double)rate / 12000.0;
            for (; pos + 1.0 < frames; pos += stepr) {
                uint32_t p = (uint32_t)pos; double fr = pos - p;
                double a = x[p * ch + (uint32_t)sub] * (1.0 - fr) + x[(p + 1) * ch + (uint32_t)sub] * fr;
                iq[2 * k] = (int32_t)(1.0e8 + a * 1500.0); iq[2 * k + 1] = 0;
                if (++k == 4096) { dgx_acars_feed(d, iq, k); k = 0; }
            }
        }
        if (k) dgx_acars_feed(d, iq, k);
        fprintf(stderr, "msgs %u crc_bad %u fixed %u (channels %u rate %u)\n", d->msgs, d->crc_bad, d->fixed, ch, rate);
    }
    return 0;
}
