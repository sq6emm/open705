#include "touch.h"

#define CLK 0x0010u
#define DIN 0x0020u
#define DOUT 0x0040u
#define CS  0x0400u
#define BUSY 0x0800u
#define PEN 0x1000u
#define SET(m) (REG32(GPIO_PSR(3)) = ((uint32_t)(m) << 16) | (m))
#define CLR(m) (REG32(GPIO_PSR(3)) = (uint32_t)(m) << 16)
#define PIN(m) ((REG16(GPIO_PPR(3)) & (m)) != 0)

uint8_t touch_busy_seen;
static uint16_t convert(uint8_t cmd);

void touch_open(void)
{
    /* stock port set-up FUN_2011c458 for these pins: P3 = 0x0402 (CS high, clock and data low),
     * PM3 outputs 4, 5, 10, PIBC3 with 6, 11, 12 */
    REG32(GPIO_PSR(3)) = ((uint32_t)(CS | CLK | DIN) << 16) | CS;
    REG16(GPIO_PM(3)) = REG16(GPIO_PM(3)) & (uint16_t)~(CS | CLK | DIN);
    REG16(GPIO_PIBC(3)) = REG16(GPIO_PIBC(3)) | (DOUT | BUSY | PEN);
    (void)convert(0x90);                            /* ADS7846-style parts enable PENIRQ after a conversion with PD = 00 */
}

void touch_close(void)
{
    CLR(CLK | DIN | CS);                            /* no level left on an unpowered chip */
    REG16(GPIO_PM(3)) = REG16(GPIO_PM(3)) | (CS | CLK | DIN);
    REG16(GPIO_PIBC(3)) = REG16(GPIO_PIBC(3)) & (uint16_t)~(DOUT | BUSY | PEN);
}

int touch_pen(void) { return !PIN(PEN); }

static void clock(void) { pr_delay_us(2); SET(CLK); pr_delay_us(2); CLR(CLK); }

static uint16_t convert(uint8_t cmd)
{
    uint16_t v = 0;
    int i;
    CLR(CS);
    pr_delay_us(2);
    for (i = 7; i >= 0; i--) { if (cmd >> i & 1) SET(DIN); else CLR(DIN); clock(); }
    CLR(DIN);
    for (i = 0; i < 50 && !PIN(BUSY); i++) pr_delay_us(2);         /* stock: wait for BUSY, one clock, wait for !BUSY */
    touch_busy_seen = i < 50;
    clock();
    for (i = 0; i < 50 && PIN(BUSY); i++) pr_delay_us(2);
    for (i = 0; i < 12; i++) {                                    /* stock: clock high, sample, clock low */
        pr_delay_us(2); SET(CLK);
        v = (uint16_t)(v << 1 | PIN(DOUT));
        pr_delay_us(2); CLR(CLK);
    }
    SET(CS);
    return v;
}

int touch_read(uint16_t *rx, uint16_t *ry)
{
    pr_delay_us(300);                               /* stock: ~0.3 ms settle before a pair */
    *rx = convert(0xD0);
    pr_delay_us(300);
    *ry = convert(0x90);
    return touch_pen() ? 0 : -1;
}

/* ICOM's raw -> pixel conversion (main firmware 1.40, re-derived from the code, no ICOM code used): FUN_2008d4f8 (X),
 * FUN_2008d5b0 (Y), both through the table interpolation FUN_20126ec0. The table t[0..7] (stock at 0x20380474) holds the raws
 * of four calibration points 25 px INSIDE the edges: x 25 / 454 (pixel table 0x202e557a), y 25 / 246 (0x202e557e):
 *   left  X edge raw (x 25):  t[0] at Y raw t[7] (bottom), t[1] at Y raw t[5] (top)  - by the Y raw, held outside t[7]..t[5]
 *   right X edge raw (x 454): t[2] at Y raw t[6],          t[3] at Y raw t[4]
 *   top    Y edge raw (y 25):  t[4] at X raw t[3] (right),  t[5] at X raw t[1] (left) - by the X raw, held outside t[3]..t[1]
 *   bottom Y edge raw (y 246): t[6] at X raw t[2],          t[7] at X raw t[0]
 * then r = 25 + (rx - right) * 429 / (left - right) extrapolated beyond the points, x = 479 - r (both axes inverted), and
 * likewise y = 271 - (25 + (ry - bottom) * 221 / (top - bottom)); r clamped to 0..479 / 0..271. */
const uint16_t touch_cal_stock[8] = { 0xE76, 0xE79, 0x19D, 0x1A2, 0xD09, 0xD17, 0x28B, 0x28F };   /* FUN_2008d034's defaults */

static int interp2(int v, int x0, int x1, int y0, int y1, int hold)    /* FUN_20126ec0 for a 2-point table (x0 < x1) */
{
    int dx = x1 - x0, dy = y1 - y0, d;
    if (hold) { if (v < x0) return y0; if (v >= x1) return y1; }
    if (dx <= 0) return y0;
    while (v < x0) { x0 -= dx; y0 -= dy; }                             /* (stock: below the table, whole steps back) */
    d = v - x0;
    y0 += dy < 0 ? -((-dy * d) / dx) : dy * d / dx;
    return y0 < 0 ? 0 : y0 > 0xFFFF ? 0xFFFF : y0;
}

void touch_to_screen_cal(const uint16_t *t, uint16_t rx, uint16_t ry, int *x, int *y)
{
    int l = interp2(ry, t[7], t[5], t[0], t[1], 1), r = interp2(ry, t[6], t[4], t[2], t[3], 1);
    int tp = interp2(rx, t[3], t[1], t[4], t[5], 1), b = interp2(rx, t[2], t[0], t[6], t[7], 1);
    int vx = interp2(rx, r, l, 25, 454, 0), vy = interp2(ry, b, tp, 25, 246, 0);
    *x = 479 - (vx > 479 ? 479 : vx);
    *y = 271 - (vy > 271 ? 271 : vy);
}

void touch_to_screen(uint16_t rx, uint16_t ry, int *x, int *y) { touch_to_screen_cal(touch_cal_stock, rx, ry, x, y); }

int touch_cal_parse(const uint8_t *b, uint16_t *t)     /* FUN_2008d034: the 16 EEPROM bytes (0x3FF30) as u16 LE b[0..7] */
{
    uint16_t v[8]; int i;
    for (i = 0; i < 8; i++) v[i] = (uint16_t)(b[2 * i] | b[2 * i + 1] << 8);
    for (i = 0; i < 8; i++) {                                          /* b0 b1 b3 b4: 0x800..0xFFF; b2 b5 b6 b7: < 0x800 */
        int hi = i == 0 || i == 1 || i == 3 || i == 4;
        if (hi ? (v[i] < 0x800u || v[i] > 0xFFFu) : v[i] >= 0x800u) return 0;
    }
    t[0] = v[4]; t[1] = v[0]; t[2] = v[6]; t[3] = v[2]; t[4] = v[3]; t[5] = v[1]; t[6] = v[7]; t[7] = v[5];
    return 1;
}
