/* open705 diagnostic firmware - group ui: LCD colour bars, touch controller, the three LEDs, POWER key */
#include "diag.h"
#include "lcd.h"
#include "touch.h"

int t_lcd(struct tctx *c)
{
    static const struct { int x, y; uint16_t v; } px[] = { { 30, 40, C_WHITE }, { 90, 40, C_YELLOW }, { 330, 40, C_RED }, { 390, 40, C_BLUE }, { 0, 0, C_WHITE }, { 479, 271, C_WHITE } };
    if (!ui_lcd_ok) return t_fail(c, "VDC5 / panel start failed at start-up (see log)");
    ui_hold = 1;
    lcd_test_pattern("Open705 diagnostics: LCD test");
    wait_ms((boot_flags & BF_QUICK) ? 100 : 2000);
    ui_hold = 0;
    for (unsigned i = 0; i < sizeof px / sizeof px[0]; i++)
        if (LCD_FB[px[i].y * LCD_W + px[i].x] != px[i].v) return t_fail(c, "frame buffer read-back differs at %d,%d", px[i].x, px[i].y);
    if (!(REG16(0xFCFF7A98u) & 0x0100u)) return t_fail(c, "panel clock is not enabled");
    if (!(REG16(GPIO_P(6)) & 0x0080u)) return t_fail(c, "LCD_ON (P6_7) is not high");
    return t_pass(c, "8 bars + ramps + 1-pixel frame shown (visual check), VDC5 running, backlight %s", ui_sub_ok ? "on" : "OFF (sub-CPU link)");
}

int t_touch(struct tctx *c)
{
    uint16_t rx = 0, ry = 0; int pen, x, y;
    if (!ui_lcd_ok) return t_skip(c, "LCD3R3V (LCD_PWS) is off: IC41 has no supply");
    pen = touch_pen();
    touch_read(&rx, &ry);
    if (!touch_busy_seen) return t_fail(c, "no BUSY pulse from IC41 during a conversion (PENIRQ %d, raw %03x %03x)", pen, rx, ry);
    if (!pen) return t_pass(c, "controller answers (BUSY pulse), pen up, raw %03x %03x", rx, ry);
    touch_to_screen(rx, ry, &x, &y);
    return t_pass(c, "controller answers, pen DOWN at %d,%d (raw %03x %03x)", x, y, rx, ry);
}

/* PWRDS P10_3 green, STBYDS P10_2 orange, BATTDS P10_5 charge: each one on for a moment, latch read back */
int t_leds(struct tctx *c)
{
    static const uint16_t bit[3] = { 0x0008, 0x0004, 0x0020 };
    uint16_t pm = REG16(GPIO_PM(10));
    int ms = (boot_flags & BF_QUICK) ? 20 : 400, bad = 0;
    extern int diag_led_mode;
    diag_led_mode = 3;
    for (int i = 0; i < 3 && !bad; i++) {
        REG32(GPIO_PSR(10)) = 0x002C0000u | bit[i];                     /* this one on, the other two off */
        REG16(GPIO_PM(10)) = REG16(GPIO_PM(10)) & (uint16_t)~0x002Cu;
        delay_us(1000);
        if ((REG16(GPIO_P(10)) & 0x002Cu) != bit[i] || (REG16(GPIO_PM(10)) & 0x002Cu)) bad = i + 1;
        for (uint32_t t0 = ms_now(); ms_now() - t0 < (uint32_t)ms; ) { con_poll(); out_pump(); delay_us(200); }
    }
    REG32(GPIO_PSR(10)) = 0x002C0008u;
    REG16(GPIO_PM(10)) = (uint16_t)((REG16(GPIO_PM(10)) & ~0x002Cu) | (pm & 0x0024u));   /* orange / charge LED pins back to what they were */
    diag_led_mode = 1;
    if (bad) return t_fail(c, "LED %d: port latch does not read back (P10 %04x PM10 %04x)", bad, REG16(GPIO_P(10)), REG16(GPIO_PM(10)));
    return t_pass(c, "Power (P10_3), standby (P10_2), charge (P10_5) lit one after the other (visual check)");
}

int t_pwrkey(struct tctx *c)
{
    int lo = 0, hi = 0;
    for (int i = 0; i < 50; i++) { if (pwrk_pressed()) lo++; else hi++; delay_us(1000); }
    if (lo && hi) return t_pass(c, "P8_7 changed during the test (%d ms pressed of 50)", lo);
    return t_pass(c, "P8_7 reads %s (press it: watch keys)", lo ? "LOW = pressed for the whole test" : "high = released");
}
