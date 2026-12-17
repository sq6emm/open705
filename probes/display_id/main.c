/* probe display_id - step 0 of the UI bring-up: look, do not touch.
 *
 *   go 0x20100000        a0 = 0: read-only register snapshot (ports 3..11, clocks). No pin, rail or
 *                                peripheral is changed. Proves the probe runtime on hardware.
 *   go 0x20100000 1      a0 = 1: additionally switch on the INPUT BUFFERS (PIBC) of five input pins
 *                                for a moment, print their levels, switch the buffers off again:
 *                                SCACK P7_9, SCRXD P5_4 (sub-CPU alive?), TWPIRQ P3_12, TWBUSY P3_11,
 *                                TWDRX P3_6. Still no output is driven.
 * Pin names: IC-705_SM.pdf p85 (MAIN UNIT 6/8). */
#include "probe.h"

const char probe_name[] = "display_id";
const uint32_t probe_default_seconds = 20;
const uint8_t probe_any_clock = 1;      /* this probe reports FRQCR: it must run with any value */

static const struct { uint8_t port, bit; const char *name, *expect; } pins[] = {
    { 7, 15, "PWRS    switched rails", "0 (SVC keeps the radio's RF/PA/DSP rails off)" },
    { 8, 15, "LCD_PWS LCD + backlight supply", "0" },
    { 6,  7, "LCD_ON  panel DISP", "0" },
    { 7, 13, "UPWS    USB hub rail", "1 (the console you are reading)" },
    { 11, 3, "SDPWS   SD card rail", "1" },
    { 10, 3, "PWRDS   power LED", "blinks" },
    { 10, 7, "SCRES   sub-CPU reset", "input (R938 pull-up: sub-CPU runs)" },
    { 7, 11, "SCTRG   sub-CPU request", "input (R937 pull-up)" },
    { 4,  9, "SCTXS   sub-CPU TX request", "input (R939 pull-DOWN)" },
};

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    (void)a2; (void)a3;
    if (a0 > 1) { pr_printf("display_id: a0 must be 0 or 1"); return PR_E_ARG; }
    pr_wdt_off();                       /* nothing is switched here: a fault must be reported, not followed by a reset */
    pr_printf("== display_id: register snapshot (nothing is changed) ==");
    pr_printf("clocks: FRQCR %04x FRQCR2 %04x (boot stage: 7035 -> CPU 384, P1 64, P0 32 MHz)", REG16(0xFCFE0010u), REG16(0xFCFE0014u));
    pr_printf("module stop: STBCR3 %02x (bit3 MTU2)  STBCR4 %02x (bit4 SCIF3)  STBCR9 %02x (bit1 VDC5 ch0)",
              REG8(0xFCFE0420u), REG8(0xFCFE0424u), REG8(0xFCFE0438u));
    pr_printf("port   P    PM   PMC  PFC  PFCE PFCAE PIBC PPR");
    for (unsigned n = 3; n <= 11; n++) {
        pr_printf("P%-2u  %04x %04x %04x %04x %04x %04x  %04x %04x", n, REG16(GPIO_P(n)), REG16(GPIO_PM(n)), REG16(GPIO_PMC(n)),
                  REG16(GPIO_PFC(n)), REG16(GPIO_PFCE(n)), REG16(GPIO_PFCAE(n)), REG16(GPIO_PIBC(n)), REG16(GPIO_PPR(n)));
        pr_poll();
    }
    for (unsigned i = 0; i < sizeof pins / sizeof pins[0]; i++) {
        unsigned m = 1u << pins[i].bit, p = pins[i].port;
        int out = !(REG16(GPIO_PM(p)) & m) && !(REG16(GPIO_PMC(p)) & m);
        int buf = (REG16(GPIO_PIBC(p)) & m) != 0;          /* without its input buffer a pin reads 0 */
        pr_printf("P%2u_%-2u %-30s %s %s  expected: %s", p, pins[i].bit, pins[i].name, out ? "OUTPUT" : "input ",
                  out ? ((REG16(GPIO_P(p)) & m) ? "1" : "0") : !buf ? "-" : (REG16(GPIO_PPR(p)) & m) ? "1" : "0", pins[i].expect);
    }
    if (!(REG8(0xFCFE0438u) & 0x02u))
        pr_printf("VDC5 ch0 is clocked: PANEL_CLK %04x GR2_FLM2 %08x TCON_TIM %08x", REG16(0xFCFF7A98u), REG32(0xFCFF770Cu), REG32(0xFCFF7984u));
    else pr_printf("VDC5 ch0 clock is stopped (expected before the first display_lcd run)");
    if (a0 == 1) {
        uint16_t i3 = REG16(GPIO_PIBC(3)), i5 = REG16(GPIO_PIBC(5)), i7 = REG16(GPIO_PIBC(7));
        uint16_t p3, p5, p7;
        REG16(GPIO_PIBC(3)) = i3 | 0x1840u; REG16(GPIO_PIBC(5)) = i5 | 0x0010u; REG16(GPIO_PIBC(7)) = i7 | 0x0200u;
        pr_delay_us(2000);
        p3 = REG16(GPIO_PPR(3)); p5 = REG16(GPIO_PPR(5)); p7 = REG16(GPIO_PPR(7));
        REG16(GPIO_PIBC(3)) = i3; REG16(GPIO_PIBC(5)) = i5; REG16(GPIO_PIBC(7)) = i7;
        pr_printf("== input levels (buffers were on for 2 ms, now restored) ==");
        pr_sdlog("SCACK P7_9 = %u  (1 = sub-CPU IC901 runs and is ready for a request)", !!(p7 & 0x0200u));
        pr_sdlog("SCRXD P5_4 = %u  (1 = idle; 0 = sub-CPU has a report waiting)", !!(p5 & 0x0010u));
        pr_printf("TWPIRQ P3_12 = %u  TWBUSY P3_11 = %u  TWDRX P3_6 = %u  (touch controller is unpowered now: 0 0 0 expected)",
                  !!(p3 & 0x1000u), !!(p3 & 0x0800u), !!(p3 & 0x0040u));
    }
    pr_printf("[POWER] key P8_7: %s", pr_power_key() ? "pressed" : "released");
    return PR_OK;
}
