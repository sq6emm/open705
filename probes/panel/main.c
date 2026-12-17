/* probe panel - touch panel, keys, encoders, [POWER]: events on the USB console and on the LCD.
 *
 *   go 0x20100000 0 [seconds]     step 0: LCD picture (no backlight) + touch panel + [POWER] key.
 *                                 Uses LCD_PWS only. No sub-CPU contact, PWRS off.
 *   go 0x20100000 1 [seconds] 0 [level]
 *                                 step 1: step 0 + sub-CPU link: wake it into its mode 2 (FB A4 A4 FE),
 *                                 backlight (level 1..100, default 40), identity, reports: key bytes,
 *                                 analog values. The key ladders and the encoders are NOT powered in
 *                                 this step (their pull-ups are on the switched 3R3V rail): key bytes
 *                                 00 00 (no thresholds are sent). PWRS off.
 *   go 0x20100000 2 [seconds] 0 [level]
 *                                 step 2: step 1 + PWRS ON (asks for the word PWRS). PWRS is raised only
 *                                 if, in this very run, the wake frame was accepted AND the sub-CPU
 *                                 answered with the identity 120E00101E00 (the analysed firmware);
 *                                 otherwise bad00004 with PWRS never switched. Refused without the
 *                                 watchdog. The switched rails come up with every control pin in the stock
 *                                 idle state (common/rails.h), then the stock key thresholds go to the
 *                                 sub-CPU. Now the 16 keys, the three small
 *                                 encoders (P8_0/1, P8_8/9, P8_10/11) and the main dial
 *                                 (P10_0/1, MTU2 channel 1 phase counting as stock FUN_2008cd54) work.
 * q / ESC on the console or [POWER] held 2 s ends; everything is switched off in reverse order.
 * A sub-CPU frame that breaks off mid-way ends the run at once (PWRS off) and no further frame is sent:
 * see common/subcpu.h (power removal required afterwards).
 * While PWRS is on: nothing is written to the SD card, the watchdog is never stopped (common/probe.c). */
#include "probe.h"
#include "lcd.h"
#include "subcpu.h"
#include "rails.h"
#include "touch.h"

const char probe_name[] = "panel";
const uint32_t probe_default_seconds = 120;

#define STBCR3   0xFCFE0420u    /* bit 3 = MTU2 module stop */
#define TSTR     0xFCFF0280u
#define TMDR_1   0xFCFF0381u
#define TCNT_1   0xFCFF0386u
#define ENC_BITS 0x0F03u        /* P8_0/1 DIAL-A, P8_8/9 DIAL-B, P8_10/11 DIAL-C */

static int events, ev_row;
static void event(const char *fmt, ...)
{
    char b[120]; va_list ap;
    va_start(ap, fmt); pr_vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    pr_printf("EV %s", b);
    lcd_printf(0, 9 + ev_row, C_WHITE, C_BLACK, "%s", b);
    ev_row = (ev_row + 1) % 8;
    lcd_printf(0, 9 + ev_row, C_GREY, C_BLACK, "%s", "");
    events++;
}

static void dial_open(void)
{
    REG16(GPIO_PFC(10)) = REG16(GPIO_PFC(10)) | 3u;
    REG16(GPIO_PMC(10)) = REG16(GPIO_PMC(10)) | 3u;
    REG16(GPIO_PIPC(10)) = REG16(GPIO_PIPC(10)) | 3u;
    REG8(STBCR3) = REG8(STBCR3) & (uint8_t)~0x08u; (void)REG8(STBCR3);
    REG8(TMDR_1) = 4;                               /* phase counting mode 1 */
    REG16(TCNT_1) = 0;
    REG8(TSTR) = REG8(TSTR) | 0x02u;
}
static void dial_close(void)
{
    REG8(TSTR) = REG8(TSTR) & (uint8_t)~0x02u;
    REG8(TMDR_1) = 0;
    REG8(STBCR3) = REG8(STBCR3) | 0x08u; (void)REG8(STBCR3);
    REG16(GPIO_PMC(10)) = REG16(GPIO_PMC(10)) & (uint16_t)~3u;
    REG16(GPIO_PIPC(10)) = REG16(GPIO_PIPC(10)) & (uint16_t)~3u;
    REG16(GPIO_PFC(10)) = REG16(GPIO_PFC(10)) & (uint16_t)~3u;
}

static int quad(unsigned prev, unsigned now)        /* 2-bit A/B states -> -1, 0, +1 */
{
    static const int8_t t[16] = { 0, 1, -1, 0, -1, 0, 0, 1, 1, 0, 0, -1, 0, -1, 1, 0 };
    return t[(prev << 2 | now) & 15];
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    static uint8_t rep[SUB_REPLY];
    static const char *const enc_name[3] = { "DIAL-A (P8_0/1)", "DIAL-B (P8_8/9)", "DIAL-C (P8_10/11)" };
    uint8_t raw[0x78];
    uint16_t keys = 0, last_dial = 0, rx, ry;
    int level = a3 ? (int)a3 : 40, r, n, nraw, link = 0, pwrs = 0, pen = 0, pwr = 0, enc[3] = { 0, 0, 0 }, x, y, have_keys = 0;
    unsigned ep[3] = { 0, 0, 0 }, e8, link_fail = 0, req_n = 0;
    int rx_fail = 0, touch_on = 0, wake_ok = 0, id_ok = 0;
    char id[13] = "";
    uint32_t result = PR_OK, t_req = 0, t_stat = 0, t_lcd = 0, touches = 0;

    if (a0 > 2 || a3 > 100) { pr_printf("panel: a0 = 0, 1 or 2; a3 = backlight level 1..100"); return PR_E_ARG; }
    if (a0 == 2 && (a2 & 1u)) { pr_printf("panel: step 2 (PWRS) does not run without the watchdog (a2 bit 0)"); return PR_E_ARG; }
    if (a0 == 2) {
        pr_printf("Step 2 switches PWRS (P7_15) ON: 3R3V/5VA/1R2V/1R8V rails, RF unit, FPGA, DSPs and the PA");
        pr_printf("unit's 5 V regulator get power. Control pins are put into the stock idle state first");
        pr_printf("(serial bus low, RESL low, DSP resets low, no TX request). Nothing is configured or keyed.");
        pr_printf("Dummy load or antenna connected is good practice. Type PWRS + Enter within 30 s:");
        if (!pr_confirm("PWRS", 30)) return PR_E_NOCONF;
    }

    lcd_power(1);
    pr_delay_ms(100);
    lcd_fill(C_BLACK);
    lcd_text(0, 0, C_YELLOW, C_BLACK, "open705 panel probe");
    lcd_printf(20, 0, C_GREY, C_BLACK, "step %u", a0);
    if ((r = lcd_start()) != 0) { pr_sdlog("panel: VDC5 sequence stopped at step %d", -r); result = PR_E_HW; goto out; }
    touch_open(); touch_on = 1;
    pr_sdlog("panel: LCD_PWS on, picture running, touch controller pins ready (PENIRQ %u)", !touch_pen());
    if (a0 >= 1) {
        sub_open(); link = 1;
        pr_printf("sub-CPU link open: SCACK %u SCRXD %u", sub_ack(), sub_rxd());
        r = sub_wake();
        wake_ok = r == SUB_OK;
        pr_sdlog("wake frame FB A4 A4 FE: %s", sub_err(r));
        r = sub_backlight(level);
        pr_sdlog("backlight %d: %s", level, sub_err(r));
        r = sub_read_ident(rep, id, 300);                           /* asked and answered in THIS run */
        id_ok = r == 1;
        if (id_ok) pr_sdlog("sub-CPU identity '%s' (analysed firmware: " SUB_IDENT_E140 ")", id);
        else pr_sdlog("sub-CPU identity: %s", r < 0 ? sub_err(r) : "no identity report within 300 ms");
    }
    if (a0 == 2) {
        int same = id_ok;
        for (int i = 0; same && i < 12; i++) if (id[i] != SUB_IDENT_E140[i]) same = 0;
        if (!wake_ok || !same || sub_link_dead()) {
            pr_sdlog("panel: PWRS REFUSED - %s. Nothing on the switched rails was touched.", !wake_ok ? "the wake frame was not accepted" :
                     !id_ok ? "the sub-CPU did not report its identity" : !same ? "the sub-CPU is not the analysed firmware" : "the sub-CPU link broke");
            result = PR_E_HW;
            goto out;
        }
        pr_sdlog("panel: switching PWRS ON now (control pins in the stock idle state first)");   /* last SD line until PWRS is off */
        if (!rails_pwrs_on()) { result = PR_E_HW; goto out; }
        pwrs = 1;
        pr_printf("panel: PWRS ON (switched rails up, control pins in the stock idle state)");
        pr_delay_ms(50);
        REG16(GPIO_PIBC(8)) = REG16(GPIO_PIBC(8)) | ENC_BITS;
        dial_open();
        pr_delay_ms(5);
        e8 = REG16(GPIO_PPR(8));
        ep[0] = e8 & 3u; ep[1] = (e8 >> 8) & 3u; ep[2] = (e8 >> 10) & 3u;
        last_dial = REG16(TCNT_1);
        /* the ladders are powered now: give the sub-CPU the stock thresholds so that it decodes keys
         * (with unpowered ladders they would read as four held keys, so step 1 leaves them unset) */
        r = sub_key_thresholds();
        pr_printf("key-ladder thresholds (stock E6 CC B9 8D 74 48 35 19): %s", sub_err(r));
    }
    pr_printf("running: touch the screen%s; q = end", pwrs ? ", press keys, turn the knobs and the dial" : "");
    lcd_text(0, 1, C_CYAN, C_BLACK, "touch:");
    lcd_text(0, 8, C_GREY, C_BLACK, "--- events ---");

    while (!pr_poll()) {
        uint32_t t = pr_ms();
        int c = pr_getc();
        if (link && sub_link_dead()) { pr_printf("sub-CPU link broke mid-frame: ending the run"); result = PR_E_HW; break; }
        /* [POWER]: direct GPIO, 0 = pressed (stock FUN_2008b064) */
        if (pr_power_key() != pwr) { pwr = !pwr; event("[POWER] %s", pwr ? "pressed" : "released"); }
        /* touch */
        if (touch_pen()) {
            if (touch_read(&rx, &ry) == 0) {
                touch_to_screen(rx, ry, &x, &y);
                if (!pen) { pen = 1; touches++; event("touch down raw %u %u -> x %d y %d%s", rx, ry, x, y, touch_busy_seen ? "" : " (no BUSY pulse)"); }
                lcd_printf(7, 1, C_WHITE, C_BLACK, "raw %4u %4u  xy %3d %3d", rx, ry, x, y);
                lcd_rect(x - 2, y - 2, 5, 5, C_MAGENTA);
            }
        } else if (pen) { pen = 0; event("touch up"); }
        /* sub-CPU: ask for a report twice a second, read whenever it raises its request */
        if (link) {
            if (c == '+' || c == '-') {
                level += c == '+' ? 10 : -10; level = level < 0 ? 0 : level > 100 ? 100 : level;
                pr_printf("backlight %d: %s", level, sub_err(sub_backlight(level)));
            }
            if (t - t_req >= 500u && link_fail < 5) {       /* analog values, key bytes in turn */
                t_req = t;
                r = req_n % 2 == 0 ? sub_request_analog() : sub_request_keys();
                req_n++;
                if (r) {
                    event("sub-CPU request failed: %s", sub_err(r));
                    if (++link_fail == 5) event("5 failed requests: no more requests in this run");
                } else link_fail = 0;
            }
            if (!sub_rxd() && rx_fail < 5) {
                n = sub_rx(rep, 0, raw, &nraw, sizeof raw);
                if (n <= 0 && ++rx_fail == 5) event("5 failed reads in a row: no more reads in this run");
                if (n > 0) {
                    int off = sub_last_offset;
                    rx_fail = 0;
                    if (off <= SUB_R_KEYS && off + n >= SUB_R_KEYS + 2) {
                        uint16_t k = (uint16_t)(rep[SUB_R_KEYS] | rep[SUB_R_KEYS + 1] << 8);
                        if (!have_keys) {
                            have_keys = 1;
                            event("sub-CPU report %d bytes at +%02x, key bytes %02x %02x", n, off, rep[SUB_R_KEYS], rep[SUB_R_KEYS + 1]);
                            keys = k;
                        }
                        for (int i = 0; i < 16; i++)
                            if ((k ^ keys) >> i & 1) event("key %s %s", sub_key_names[i], k >> i & 1 ? "pressed" : "released");
                        keys = k;
                    }
                    lcd_printf(0, 3, C_GREEN, C_BLACK, "keys %02x %02x  sub-CPU %s", rep[SUB_R_KEYS], rep[SUB_R_KEYS + 1], id);
                    lcd_printf(0, 4, C_GREEN, C_BLACK, "VIN raw %u  TEMP raw %u", sub_val(rep, 0x2F), sub_val(rep, 0x31));
                } else if (n < 0) event("sub-CPU read: %s (%d raw bytes)", sub_err(n), nraw);
            }
        }
        /* encoders + main dial (only meaningful with PWRS) */
        if (pwrs) {
            uint16_t d = REG16(TCNT_1);
            e8 = REG16(GPIO_PPR(8));
            unsigned now[3] = { e8 & 3u, (e8 >> 8) & 3u, (e8 >> 10) & 3u };
            for (int i = 0; i < 3; i++) {
                int s = quad(ep[i], now[i]);
                ep[i] = now[i];
                if (s) { enc[i] += s; event("%s %s -> %d", enc_name[i], s > 0 ? "+" : "-", enc[i]); }
            }
            if (d != last_dial) {
                if (t - t_stat >= 100u || (uint16_t)(d - last_dial + 8u) > 16u) {
                    event("main dial %d -> count %u", (int16_t)(d - last_dial), d);
                    last_dial = d; t_stat = t;
                }
            }
            if (t - t_lcd >= 100u) lcd_printf(0, 5, C_CYAN, C_BLACK, "dial %5u  A %4d  B %4d  C %4d", d, enc[0], enc[1], enc[2]);
        }
        if (t - t_lcd >= 100u) {
            t_lcd = t;
            lcd_printf(0, 6, C_GREY, C_BLACK, "POWER %s  events %d  t %u s", pwr ? "DOWN" : "up  ", events, t / 1000u);
        }
    }
out:
    if (pwrs) {
        dial_close();
        REG16(GPIO_PIBC(8)) = REG16(GPIO_PIBC(8)) & (uint16_t)~ENC_BITS;
        rails_pwrs_off();
        pr_rails(0);                                                /* pins released: deferred SD-log lines are written now */
        pr_sdlog("panel: PWRS off");
    }
    if (link) { if (sub_shutdown() != SUB_OK) result = PR_E_HW; sub_close(); }
    if (touch_on) touch_close();
    lcd_stop();
    lcd_power(0);
    pr_sdlog("panel: %d events (%u touches); LCD off, LCD_PWS off, pins released", events, touches);
    return result;
}
