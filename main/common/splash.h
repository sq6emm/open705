/* open705 - the start screen shared by the bootloader (main/bootloader/core/disp.c) and the product firmware
 * (main/firmware/app/home.c). Owner request 2026-12-20: from power-on through the bootloader into the firmware the operator sees
 * ONE picture until the receiver runs - the same logo, the same link under it, at the same places; only the info area below
 * (rows SPLASH_REGION_H ..) says what each stage is doing.
 *
 * The layout spec, the colours and the bitmaps are tools/splashgen.py -> splash_art.h (generated, committed). The top of the
 * screen is drawn ONLY by splash_draw_region() below, in both builds, so it cannot drift; emu/splash/test_splash.py requires the
 * region of the bootloader's and the firmware's emulator screenshots to be pixel-identical (and equal to the goldens).
 *
 * fb = a 480 x 272 RGB565 frame (stride 480, rows top-down: the VDC5 layer both builds program). The function writes every
 * pixel of rows 0 .. SPLASH_REGION_H-1 and nothing else. Needs uint8_t / uint16_t / int16_t from the includer. */
#ifndef O705_SPLASH_H
#define O705_SPLASH_H
#include "splash_art.h"

static inline void splash_draw_region(uint16_t *fb)
{
    for (int i = 0; i < SPLASH_W * SPLASH_REGION_H; i++) fb[i] = SPLASH_BG;
    for (int n = 0; n < SPLASH_NBM; n++) {
        const struct splash_bm *b = &splash_bm[n];
        for (int j = 0; j < b->h; j++) {
            uint16_t *row = fb + (b->y + j) * SPLASH_W + b->x;
            for (int i = 0; i < b->w; i++) {
                int k = j * b->w + i, a = (b->bits[k >> 1] >> ((k & 1) ? 0 : 4)) & 15;
                if (a) row[i] = b->lut[a];
            }
        }
    }
    for (int j = 0; j < SPLASH_RULE_H; j++)
        for (int i = 0; i < SPLASH_RULE_W; i++) fb[(SPLASH_RULE_Y + j) * SPLASH_W + SPLASH_RULE_X + i] = SPLASH_RULE_C;
}
#endif
