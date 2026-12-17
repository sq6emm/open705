/* open705 diagnostic firmware - live views: watch keys|touch|adc|accel|gps|knobs
 * One line on the console whenever the shown values change (at most 5 per second) and the same line
 * on the LCD. Ends on any console key, Ctrl-C, a long POWER press, or after 120 s. */
#include "diag.h"
#include "lcd.h"
#include "touch.h"
#include "subcpu.h"
#include "i2c.h"

int  sub_ladders(unsigned v[4]);
int  sub_keys(unsigned *word);
void knobs_open(void); void knobs_close(void); unsigned knobs_enc(void); int knobs_dial(void);
void adc_open(void); int adc_read(int ch);
void gps_on(void); void gps_off(void); const char *gps_line(uint32_t ms); int gps_cmd(const char *cmd, char *data, int dmax, uint32_t ms);
extern int key_ev_short, key_ev_long;

static char last[100];
static int rows;
static void show(const char *fmt, ...)
{
    char b[100]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, sizeof b, fmt, ap); va_end(ap);
    if (streq(b, last)) return;
    snprintf_(last, sizeof last, "%s", b);
    dprintf("%s", b);
    if (ui_lcd_ok) { lcd_printf(0, 2 + rows % 12, C_WHITE, C_BLACK, "%s", b); rows++; lcd_printf(0, 2 + rows % 12, C_GREY, C_BLACK, "--"); }
}
/* 0.5: a touch ends the view too (the console client may be gone): a NEW touch, seen in two looks 30 ms apart;
 * in `watch touch` only a touch in the bottom strip (the two buttons' area) ends it. */
static uint8_t touch_view, pen_was, pen_armed;
static uint32_t pen_t;
static int touch_end(void)
{
    uint32_t t = ms_now();
    if (!ui_lcd_ok || t - pen_t < 30) return 0;
    pen_t = t;
    if (!touch_pen()) { pen_armed = 1; pen_was = 0; return 0; }
    if (!pen_armed) return 0;                                   /* still the touch that was down when the view started */
    if (touch_view) {
        uint16_t rx, ry; int x, y;
        if (touch_read(&rx, &ry)) return 0;
        touch_to_screen(rx, ry, &x, &y);
        if (y < 236) { pen_was = 0; return 0; }
    }
    if (!pen_was) { pen_was = 1; return 0; }
    ui_touch_swallow();
    return 1;
}
static int stop(uint32_t t0)
{
    bg_poll();
    if (con_getc() >= 0 || abort_req() || key_ev_long || ms_now() - t0 > 120000u || touch_end()) { key_ev_long = 0; abort_clear(); return 1; }
    return 0;
}

static void w_keys(uint32_t t0)
{
    unsigned v[4], w = 0;
    if (!ui_sub_ok) { dprintf("watch keys: sub-CPU link is not up"); return; }
    if (!rails_get()) { dprintf("watch keys: PWRS refused"); return; }
    sub_key_thresholds();
    while (!stop(t0)) {
        char names[40]; int n = 0;
        if (sub_ladders(v) || sub_keys(&w)) { show("sub-CPU does not answer"); wait_ms(200); continue; }
        names[0] = 0;
        for (int k = 0; k < 16; k++) if (w >> k & 1) n += snprintf_(names + n, (int)sizeof names - n, " %s", sub_key_names[k]);
        show("keys %04x%s  ladders %u %u %u %u  POWER %s", w, names, v[0] / 16, v[1] / 16, v[2] / 16, v[3] / 16, pwrk_pressed() ? "down" : "up");
        wait_ms(100);
    }
    rails_put();
}
static void w_touch(uint32_t t0)
{
    if (!ui_lcd_ok) { dprintf("watch touch: LCD supply is off"); return; }
    while (!stop(t0)) {
        uint16_t rx, ry; int x, y;
        if (touch_pen() && touch_read(&rx, &ry) == 0) {
            touch_to_screen(rx, ry, &x, &y);
            show("touch x %d y %d (raw %03x %03x)", x / 4 * 4, y / 4 * 4, rx, ry);
            if (x >= 0 && x < LCD_W && y >= 0 && y < LCD_H) lcd_rect(x > 1 ? x - 1 : 0, y > 1 ? y - 1 : 0, 3, 3, C_YELLOW);
        } else show("touch: pen up");
        wait_ms(50);
    }
}
static void w_adc(uint32_t t0)
{
    adc_open();
    while (!stop(t0)) {
        int v[8];
        for (int i = 0; i < 8; i++) v[i] = adc_read(i) / 8 * 8;
        show("AN0 light %d  AN1 %d  AN2 %d  AN3 %d  key %d %d  micU/D %d  BTVIN %d", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        wait_ms(200);
    }
}
static void w_accel(uint32_t t0)
{
    uint8_t d[6], v;
    if (!rails_get()) { dprintf("watch accel: PWRS refused"); return; }     /* the KX123 and its pull-ups hang on the switched 3R3V */
    i2c_open(2);
    v = 0x00; i2c_write(2, 0x1F, 0x18, &v, 1);
    v = 0x02; i2c_write(2, 0x1F, 0x1B, &v, 1);
    v = 0xC0; i2c_write(2, 0x1F, 0x18, &v, 1);
    int px = -1, py = -1;
    if (ui_lcd_ok) {                                    /* tilt view: 120 x 120 box = +-1 g, the dot is the X/Y acceleration */
        lcd_rect(340, 60, 122, 122, C_GREY); lcd_rect(341, 61, 120, 120, C_BLACK);
        lcd_printf(43, 12, C_GREY, C_BLACK, "X/Y +-1 g");
    }
    while (!stop(t0)) {
        int r = i2c_read(2, 0x1F, 0x06, 1, d, 6);
        if (r) show("KX123: %s", i2c_err(r));
        else {
            int x = (int16_t)(d[0] | d[1] << 8), y = (int16_t)(d[2] | d[3] << 8), z = (int16_t)(d[4] | d[5] << 8);
            show("accel x %d y %d z %d mg", x * 1000 / 16384 / 20 * 20, y * 1000 / 16384 / 20 * 20, z * 1000 / 16384 / 20 * 20);
            if (ui_lcd_ok) {
                int nx = 401 + x * 56 / 16384, ny = 121 - y * 56 / 16384;
                nx = nx < 343 ? 343 : nx > 457 ? 457 : nx; ny = ny < 63 ? 63 : ny > 177 ? 177 : ny;
                if (nx != px || ny != py) {
                    if (px >= 0) lcd_rect(px - 2, py - 2, 5, 5, C_BLACK);
                    lcd_rect(401, 61, 1, 120, C_GREY); lcd_rect(341, 121, 120, 1, C_GREY);
                    lcd_rect(nx - 2, ny - 2, 5, 5, z < 0 ? C_RED : C_GREEN);        /* red = upside down */
                    px = nx; py = ny;
                }
            }
        }
        wait_ms(100);
    }
    v = 0x00; i2c_write(2, 0x1F, 0x18, &v, 1);
    i2c_close(2);
    rails_put();
}
static void w_gps(uint32_t t0)
{
    const char *l;
    gps_on();
    wait_ms((boot_flags & BF_QUICK) ? 20 : 600);
    if (!gps_cmd("GSTP", 0, 0, 1000) || !gps_cmd("GSOP 1 1000 0", 0, 0, 1000) || !gps_cmd("GSP", 0, 0, 1000)) dprintf("watch gps: module does not answer");
    else while (!stop(t0)) {
        if ((l = gps_line(200)) == 0 || l[0] != '$') continue;
        if (l[3] == 'G' && l[4] == 'G' && l[5] == 'A') show("%s", l);       /* position fix */
        else if (l[3] == 'R' && l[4] == 'M' && l[5] == 'C') show("%s", l);  /* time / date */
    }
    gps_cmd("GSTP", 0, 0, 500);
    gps_off();
}
static void w_knobs(uint32_t t0)
{
    static const int8_t q[16] = { 0, 1, -1, 0, -1, 0, 0, 1, 1, 0, 0, -1, 0, -1, 1, 0 };
    unsigned prev; int cnt[3] = { 0, 0, 0 }; uint32_t tshow = 0;
    if (!rails_get()) { dprintf("watch knobs: PWRS refused"); return; }
    knobs_open();
    prev = knobs_enc();
    while (!stop(t0)) {
        unsigned e = knobs_enc();
        for (int i = 0; i < 3; i++) cnt[i] += q[((prev >> 2 * i & 3) << 2) | (e >> 2 * i & 3)];
        prev = e;
        if (ms_now() - tshow >= 200) { tshow = ms_now(); show("encoder A %d  B %d  C %d  main dial %d", cnt[0], cnt[1], cnt[2], knobs_dial()); }
        delay_us(200);
    }
    knobs_close();
    rails_put();
}

void watch_cmd(const char *what)
{
    static const struct { const char *n; void (*f)(uint32_t); } v[] = {
        { "keys", w_keys }, { "touch", w_touch }, { "adc", w_adc }, { "accel", w_accel }, { "gps", w_gps }, { "knobs", w_knobs } };
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++) if (streq(what, v[i].n)) {
        dprintf("watch %s - any key or a touch ends it", what);
        touch_view = streq(what, "touch"); pen_was = 0; pen_armed = 0; pen_t = ms_now();
        last[0] = 0; rows = 0;
        if (ui_lcd_ok) { lcd_fill(C_BLACK); lcd_printf(0, 0, C_WHITE, RGB(0, 0, 160), "watch %s: key/POWER 2s/%s ends", what, touch_view ? "touch bottom" : "touch"); }
        ui_hold = 1;
        while (con_getc() >= 0) { }
        v[i].f(ms_now());
        ui_hold = 0;
        if (ui_lcd_ok) lcd_fill(C_BLACK);
        ui_redraw();
        dprintf("watch %s ended", what);
        return;
    }
    dprintf("watch what? keys | touch | adc | accel | gps | knobs");
}
