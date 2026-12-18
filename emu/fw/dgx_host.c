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
    return 0;
}
