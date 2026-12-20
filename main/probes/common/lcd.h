/* open705 probes - LCD (IC-705 DISPLAY UNIT DS1, 480x272 parallel RGB565 on VDC5 channel 0).
 *
 * Hardware (IC-705_SM.pdf, PDF pages): LCD_PWS = P8_15 (high = on, R17 100k pull-down) switches
 * H3R3V -> LCD3R3V (Q11/Q13: panel VDD, touch controller IC41, light sensor) and H5R3V -> input of
 * the backlight boost IC21 (Q12/Q14) - SM p78, p85. Both sources are HOLD rails: the picture needs
 * no PWRS. LCD_ON = P6_7 = panel DISP (high = on, R22 100k pull-down). Pixel bus: P6_8..15 (B3..B7,
 * G2..G4), P10_8..15 (R7..R3, G7..G5), P11_12..15 (DE, HSYNC, VSYNC, CLK) - SM p85, p78.
 * The backlight (IC21 CTRL = BKLV) is driven by the sub-CPU IC901 (PA15), not by the main CPU:
 * see subcpu.h.
 * Register sequence: lcd_seq.h, taken step by step from the stock start-up (FUN_2019971c,
 * FUN_20199058, FUN_2019931c). Panel timing as stock programs it: 531 x 288 total, 480 x 272 active
 * at (35, 12), panel clock P1/7 = 9.14 MHz (59.8 Hz). */
#ifndef LCD_PROBE_H
#define LCD_PROBE_H
#include "probe.h"

#define LCD_W 480
#define LCD_H 272
#ifndef LCD_FB_ADDR                             /* main/bootloader/core/disp.c compiles lcd.c into the service image with its own buffer */
#define LCD_FB_ADDR 0x20900000u                 /* 261,120 bytes of user RAM (probe.ld) */
#endif
#define LCD_FB ((uint16_t *)LCD_FB_ADDR)
#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define C_BLACK 0x0000
#define C_WHITE 0xFFFF
#define C_RED   0xF800
#define C_GREEN 0x07E0
#define C_BLUE  0x001F
#define C_YELLOW 0xFFE0
#define C_CYAN  0x07FF
#define C_MAGENTA 0xF81F
#define C_GREY  0x8410
#define LCD_COLS 40                             /* text cell 12 x 16 (5x7 font, doubled) */
#define LCD_ROWS 17

void lcd_power(int on);                         /* LCD_PWS (P8_15) */
int  lcd_start(void);                           /* pins, LCD_ON, VDC5: stock sequence; 0 ok, <0 = step that timed out */
void lcd_stop(void);                            /* LCD_ON low, panel clock off, pins back to inputs (own sequence);
                                                   VDC5 keeps its module clock and register values */
int  lcd_running(void);
/* bootloader 0.7 / fw 20261220v77 (owner 2026-12-20: the screen stays lit from the bootloader into firmware-main): the bootloader copies
 * its picture to LCD_FB_MAIN (the product firmware's front buffer), lets layer 2 scan it (lcd_scan_from) and leaves LCD power, LCD_ON,
 * the pixel pins and VDC5 running; firmware-main takes the running display over with lcd_adopt() instead of starting it again. */
#define LCD_FB_MAIN 0x20900000u
void lcd_scan_from(uint32_t fb);                /* layer 2 reads this frame buffer from the next frame on (same geometry) */
int  lcd_adopt(void);                           /* 1 = VDC5 already scans LCD_FB_ADDR with LCD power, LCD_ON, pixel pins and panel
                                                 * clock on: taken over as running (no lcd_start); 0 = start it as usual */
void lcd_fill(uint16_t c);
void lcd_rect(int x, int y, int w, int h, uint16_t c);
void lcd_pixel(int x, int y, uint16_t c);
void lcd_text(int col, int row, uint16_t fg, uint16_t bg, const char *s);
void lcd_printf(int col, int row, uint16_t fg, uint16_t bg, const char *fmt, ...);   /* pads the rest of the row */
void lcd_test_pattern(const char *title);
#endif
