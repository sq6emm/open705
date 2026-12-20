/* open705 probes - LCD bring-up and a small frame-buffer text/graphics layer (see lcd.h) */
#include "lcd.h"

struct lcd_step { uint32_t addr, mask, val; uint8_t op; };
#include "lcd_seq.h"

#define GR2_FLM2   0xFCFF770Cu
#define PANEL_CLK  0xFCFF7A98u      /* 16 bit: bit 8 = PANEL_ICKEN */
#define GR2_UPDATE 0xFCFF7700u
#define GR2_FLM_RD 0xFCFF7704u
#define GR2_AB1    0xFCFF7720u

static uint8_t running;
int lcd_running(void) { return running; }

void lcd_power(int on)
{
    if (on) {
        REG32(GPIO_PSR(8)) = 0x80008000u;                               /* P8_15 = 1 */
        REG16(GPIO_PM(8)) = REG16(GPIO_PM(8)) & (uint16_t)~0x8000u;      /* output */
    } else {
        REG32(GPIO_PSR(8)) = 0x80000000u;
        REG16(GPIO_PM(8)) = REG16(GPIO_PM(8)) | 0x8000u;                 /* input again: R17 holds it low */
    }
}

static int run_seq(const struct lcd_step *s, unsigned n)
{
    for (unsigned i = 0; i < n; i++, s++) {
        unsigned size = s->op & 7u;
        uint32_t v;
        if (s->op & 0x80u) {                                            /* acknowledge loop of the stock callback */
            uint32_t t0 = pr_ms();
            while (REG8(s->addr) & s->mask) { pr_wdt_feed(); if (pr_ms() - t0 > 50u) return -(int)(i + 1); }
            continue;
        }
        v = s->addr == GR2_FLM2 ? LCD_FB_ADDR : s->val;
        if (size == 1)      REG8(s->addr)  = (uint8_t)((s->mask == 0xFFu ? 0 : (REG8(s->addr) & ~s->mask)) | v);
        else if (size == 2) REG16(s->addr) = (uint16_t)((s->mask == 0xFFFFu ? 0 : (REG16(s->addr) & ~s->mask)) | v);
        else                REG32(s->addr) = (s->mask == 0xFFFFFFFFu ? 0 : (REG32(s->addr) & ~s->mask)) | v;
        if (s->addr == 0xFCFE0438u) (void)REG8(s->addr);               /* stock: dummy read after STBCR9 */
        pr_wdt_feed();
    }
    return 0;
}
#define RUN(t) run_seq(t, sizeof t / sizeof t[0])

int lcd_start(void)
{
    int r;
    /* LCD_ON is an output that stock drives low from its port set-up (FUN_2011c458: P6 = 0,
     * PM6 = 0x0058) until the PSR6 write inside the sequence raises it */
    REG32(GPIO_PSR(6)) = 0x00800000u;
    REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) & (uint16_t)~0x0080u;
    if ((r = RUN(lcd_seq_init)) != 0) return r;
    if ((r = RUN(lcd_seq_layer)) != 0) return r - 1000;
    if ((r = RUN(lcd_seq_start)) != 0) return r - 2000;
    running = 1;
    return 0;
}

/* Own power-down order (the stock one was not extracted): DISP low, two frames with clocks still
 * running, layer off, panel clock off, pixel pins back to their reset state (inputs). */
void lcd_stop(void)
{
    REG32(GPIO_PSR(6)) = 0x00800000u;                                   /* LCD_ON low */
    if (running) {                                                      /* VDC5 is clocked only after lcd_start() */
        pr_delay_us(40000);
        REG32(GR2_AB1) = REG32(GR2_AB1) & ~3u;                          /* graphics 2: not displayed */
        REG32(GR2_FLM_RD) = REG32(GR2_FLM_RD) & ~1u;                    /* frame buffer read off */
        REG32(GR2_UPDATE) = REG32(GR2_UPDATE) | 0x111u;
        pr_delay_us(20000);
        REG16(PANEL_CLK) = REG16(PANEL_CLK) & (uint16_t)~0x0100u;       /* panel clock off */
    }
    REG16(GPIO_PMC(6))  = REG16(GPIO_PMC(6))  & 0x00FFu;  REG16(GPIO_PIPC(6))  = REG16(GPIO_PIPC(6))  & 0x00FFu;
    REG16(GPIO_PFCAE(6)) = REG16(GPIO_PFCAE(6)) & 0x00FFu; REG16(GPIO_PFC(6))  = REG16(GPIO_PFC(6))   & 0x00FFu;
    REG16(GPIO_PMC(10)) = REG16(GPIO_PMC(10)) & 0x00FFu;  REG16(GPIO_PIPC(10)) = REG16(GPIO_PIPC(10)) & 0x00FFu;
    REG16(GPIO_PFCAE(10)) = REG16(GPIO_PFCAE(10)) & 0x00FFu;
    REG16(GPIO_PMC(11)) = REG16(GPIO_PMC(11)) & 0x0FFFu;  REG16(GPIO_PIPC(11)) = REG16(GPIO_PIPC(11)) & 0x0FFFu;
    REG16(GPIO_PFCAE(11)) = REG16(GPIO_PFCAE(11)) & 0x0FFFu;
    REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) | 0xFF00u;                    /* as GPIO they are inputs, whatever was there before */
    REG16(GPIO_PM(10)) = REG16(GPIO_PM(10)) | 0xFF00u;
    REG16(GPIO_PM(11)) = REG16(GPIO_PM(11)) | 0xF000u;
    REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) | 0x0080u;                    /* LCD_ON pin: input, R22 holds it low */
    running = 0;
}

/* The hand-over without a dark gap (bootloader 0.7 / fw 20261220v77, see lcd.h). lcd_scan_from: the new start address with the update
 * bits lcd_stop uses (the frame-buffer read registers are taken at the next vertical sync: both buffers hold the same picture then).
 * lcd_adopt: only when everything lcd_start would leave behind is there - VDC5 clocked (STBCR9 bit 1 clear, checked BEFORE any VDC5
 * register is read), LCD_PWS and LCD_ON driven high, the pixel pins on their LCD function, panel clock on, layer 2 shown and reading
 * exactly LCD_FB_ADDR; anything else (a cold start, a bootloader without a picture, another stage's buffer) = 0, start as usual. */
void lcd_scan_from(uint32_t fb)
{
    REG32(GR2_FLM2) = fb;
    REG32(GR2_UPDATE) = REG32(GR2_UPDATE) | 0x111u;
}
int lcd_adopt(void)
{
    if (REG8(0xFCFE0438u) & 0x02u) return 0;                                                      /* STBCR9: VDC5 ch0 clock stopped */
    if ((REG16(GPIO_PM(8)) & 0x8000u) || !(REG16(GPIO_P(8)) & 0x8000u)) return 0;                 /* LCD_PWS */
    if ((REG16(GPIO_PM(6)) & 0x0080u) || !(REG16(GPIO_P(6)) & 0x0080u)) return 0;                 /* LCD_ON */
    if ((REG16(GPIO_PMC(6)) & 0xFF00u) != 0xFF00u || (REG16(GPIO_PMC(10)) & 0xFF00u) != 0xFF00u || (REG16(GPIO_PMC(11)) & 0xF000u) != 0xF000u) return 0;
    if (!(REG16(PANEL_CLK) & 0x0100u) || !(REG32(GR2_FLM_RD) & 1u) || !(REG32(GR2_AB1) & 3u) || REG32(GR2_FLM2) != LCD_FB_ADDR) return 0;
    running = 1;
    return 1;
}

/* ---- frame buffer ---- */
void lcd_pixel(int x, int y, uint16_t c) { if ((unsigned)x < LCD_W && (unsigned)y < LCD_H) LCD_FB[y * LCD_W + x] = c; }
void lcd_rect(int x, int y, int w, int h, uint16_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    for (int j = 0; j < h; j++) {
        uint16_t *p = LCD_FB + (y + j) * LCD_W + x;
        for (int i = 0; i < w; i++) p[i] = c;
        if (!(j & 15)) pr_wdt_feed();
    }
}
void lcd_fill(uint16_t c) { lcd_rect(0, 0, LCD_W, LCD_H, c); }

/* classic 5x7 ASCII font, 5 column bytes per glyph, bit 0 = top row */
static const uint8_t font[95][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},{0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E},{0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
    {0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},{0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},
    {0x38,0x44,0x44,0x48,0x7F},{0x38,0x54,0x54,0x54,0x18},{0x08,0x7E,0x09,0x01,0x02},{0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x44,0x3D,0x00},{0x7F,0x10,0x28,0x44,0x00},
    {0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},{0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},
    {0x7C,0x14,0x14,0x14,0x08},{0x08,0x14,0x14,0x18,0x7C},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},{0x3C,0x40,0x30,0x40,0x3C},
    {0x44,0x28,0x10,0x28,0x44},{0x0C,0x50,0x50,0x50,0x3C},{0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},
    {0x00,0x00,0x7F,0x00,0x00},{0x00,0x41,0x36,0x08,0x00},{0x10,0x08,0x08,0x10,0x08},
};

static void glyph(int col, int row, uint16_t fg, uint16_t bg, char ch)
{
    const uint8_t *g = font[(ch < 0x20 || ch > 0x7E) ? 0 : ch - 0x20];
    int x0 = col * 12, y0 = row * 16;
    if ((unsigned)col >= LCD_COLS || (unsigned)row >= LCD_ROWS) return;
    for (int y = 0; y < 8; y++) {
        uint16_t *p = LCD_FB + (y0 + 2 * y) * LCD_W + x0;
        for (int x = 0; x < 6; x++) {
            uint16_t c = (x < 5 && y < 7 && (g[x] >> y & 1)) ? fg : bg;
            p[2 * x] = p[2 * x + 1] = p[LCD_W + 2 * x] = p[LCD_W + 2 * x + 1] = c;
        }
    }
}
void lcd_text(int col, int row, uint16_t fg, uint16_t bg, const char *s)
{
    while (*s && col < LCD_COLS) glyph(col++, row, fg, bg, *s++);
    pr_wdt_feed();
}
void lcd_printf(int col, int row, uint16_t fg, uint16_t bg, const char *fmt, ...)
{
    char b[LCD_COLS + 1]; va_list ap; int n;
    va_start(ap, fmt); n = pr_vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    while (n < LCD_COLS - col) b[n++] = ' ';
    b[n < LCD_COLS ? n : LCD_COLS] = 0;
    lcd_text(col, row, fg, bg, b);
}

/* Border of single white pixels on all four edges (proves the active area and the porches), 8 colour
 * bars, R/G/B ramps labelled in text (proves the colour order and bit order), corner marks. */
void lcd_test_pattern(const char *title)
{
    static const uint16_t bars[8] = { C_WHITE, C_YELLOW, C_CYAN, C_GREEN, C_MAGENTA, C_RED, C_BLUE, C_BLACK };
    lcd_fill(C_BLACK);
    for (int i = 0; i < 8; i++) lcd_rect(i * 60, 0, 60, 96, bars[i]);
    for (int x = 0; x < 384; x++) {
        int v = x * 255 / 383;
        for (int y = 0; y < 16; y++) {
            LCD_FB[(144 + y) * LCD_W + 84 + x] = RGB(v, 0, 0);
            LCD_FB[(160 + y) * LCD_W + 84 + x] = RGB(0, v, 0);
            LCD_FB[(176 + y) * LCD_W + 84 + x] = RGB(0, 0, v);
            LCD_FB[(192 + y) * LCD_W + 84 + x] = RGB(v, v, v);
        }
        if (!(x & 31)) pr_wdt_feed();
    }
    lcd_text(1, 9, C_RED, C_BLACK, "RED");   lcd_text(1, 10, C_GREEN, C_BLACK, "GREEN");
    lcd_text(1, 11, C_BLUE, C_BLACK, "BLUE"); lcd_text(1, 12, C_WHITE, C_BLACK, "GREY");
    lcd_text(1, 6, C_WHITE, C_BLACK, title);
    lcd_text(1, 7, C_YELLOW, C_BLACK, "480x272 RGB565  VDC5 ch0  stock timing");
    lcd_text(1, 14, C_WHITE, C_BLACK, "white 1-pixel frame on all 4 edges");
    lcd_text(1, 15, C_GREY, C_BLACK, "bars: Wh Ye Cy Gn Mg Rd Bl Bk");
    for (int x = 0; x < LCD_W; x++) { LCD_FB[x] = C_WHITE; LCD_FB[(LCD_H - 1) * LCD_W + x] = C_WHITE; }
    for (int y = 0; y < LCD_H; y++) { LCD_FB[y * LCD_W] = C_WHITE; LCD_FB[y * LCD_W + LCD_W - 1] = C_WHITE; }
    lcd_rect(1, 1, 8, 8, C_RED); lcd_rect(LCD_W - 9, 1, 8, 8, C_GREEN);
    lcd_rect(1, LCD_H - 9, 8, 8, C_BLUE); lcd_rect(LCD_W - 9, LCD_H - 9, 8, 8, C_YELLOW);
    pr_wdt_feed();
}
