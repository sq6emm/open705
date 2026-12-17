/* open705 diagnostic firmware 0.8J - `touch log on|off`: the raw touch controller at 25 Hz on the console, for the owner's
 * experiment (single / second contact, pressure). IC41 = UC6528, an ADS7846-style serial part (main/probes/panel/touch.h, SM p78 / p85):
 * X = 0xD0, Y = 0x90 as stock; Z1 = 0xB0 and Z2 = 0xC0 are the ADS7846 pressure conversions, NOT used by stock: probed read-only
 * (a conversion command only, nothing is written to the part). A Z conversion counts as answered when the part raises BUSY for it
 * as for X / Y; otherwise the line says "no Z". The bit-bang is a copy of main/probes/panel/touch.c convert() (static there). */
#include "diag.h"
#include "touch.h"
#include "m_ui.h"

#define CLK 0x0010u
#define DIN 0x0020u
#define DOUT 0x0040u
#define CS  0x0400u
#define BUSY 0x0800u
#define SET(m) (REG32(GPIO_PSR(3)) = ((uint32_t)(m) << 16) | (m))
#define CLR(m) (REG32(GPIO_PSR(3)) = (uint32_t)(m) << 16)
#define PIN(m) ((REG16(GPIO_PPR(3)) & (m)) != 0)

int touch_log_on;
uint32_t touch_log_lines;                   /* lines printed (tests) */
static void clock(void) { pr_delay_us(2); SET(CLK); pr_delay_us(2); CLR(CLK); }
static uint16_t conv(uint8_t cmd, int *busy)
{
    uint16_t v = 0; int i;
    CLR(CS);
    pr_delay_us(2);
    for (i = 7; i >= 0; i--) { if (cmd >> i & 1) SET(DIN); else CLR(DIN); clock(); }
    CLR(DIN);
    for (i = 0; i < 50 && !PIN(BUSY); i++) pr_delay_us(2);
    *busy = i < 50;
    clock();
    for (i = 0; i < 50 && PIN(BUSY); i++) pr_delay_us(2);
    for (i = 0; i < 12; i++) { pr_delay_us(2); SET(CLK); v = (uint16_t)(v << 1 | PIN(DOUT)); pr_delay_us(2); CLR(CLK); }
    SET(CS);
    return v;
}
void m_touch_log_poll(void)
{
    static uint32_t t_last;
    uint32_t t = ms_now();
    uint16_t rx = 0, ry = 0;
    int pen, x = -1, y = -1;
    if (!touch_log_on || !ui_lcd_ok || t - t_last < 40u) return;
    t_last = t;
    pen = touch_pen();
    if (pen && touch_read(&rx, &ry) == 0) {
        int b1 = 0, b2 = 0, bx = 0; uint16_t z1, z2;
        touch_to_screen(rx, ry, &x, &y);
        (void)conv(0xD0, &bx);                                      /* (did X raise BUSY: the reference for Z) */
        z1 = conv(0xB0, &b1); z2 = conv(0xC0, &b2);
        if (bx && b1 && b2) dprintf("touch: t=%u pen=1 x=%d y=%d raw %u %u z1=%u z2=%u", t, x, y, rx, ry, z1, z2);
        else if (!bx) dprintf("touch: t=%u pen=1 x=%d y=%d raw %u %u z1=%u z2=%u (no BUSY on any conversion)", t, x, y, rx, ry, z1, z2);
        else dprintf("touch: t=%u pen=1 x=%d y=%d raw %u %u no Z", t, x, y, rx, ry);
    } else dprintf("touch: t=%u pen=0", t);
    touch_log_lines++;
}
void m_touch_cmd(char *arg)
{
    while (arg && *arg == ' ') arg++;
    if (arg && (streq(arg, "log on") || streq(arg, "log off"))) {
        touch_log_on = streq(arg, "log on");
        dprintf("touch: log %s (25 lines a second: t ms, pen, x y, raw 12-bit X Y, z1 z2 if IC41 answers 0xB0 / 0xC0)", touch_log_on ? "on" : "off");
    } else dprintf("usage: touch log on|off");
}
