/* probe display_lcd - LCD picture from own code, then the backlight.
 *
 *   go 0x20100000 0 [seconds]     step 0: LCD_PWS (P8_15) + LCD_ON (P6_7) + VDC5 with the stock
 *                                 register sequence, test pattern in the RAM frame buffer.
 *                                 NO backlight (it belongs to the sub-CPU) and no contact with the
 *                                 sub-CPU: the picture is visible only as a faint image under a
 *                                 strong lamp. PWRS stays off.
 *   go 0x20100000 1 [seconds] 0 [level]
 *                                 step 1: step 0 + backlight through the sub-CPU over SCIF3:
 *                                 FB A4 A4 FE (wake it into its mode 2, the mode without transmit
 *                                 gate and PLL handler), FC 00 00 LL FE (level 1..100, default 40),
 *                                 then identity / analog / key reports are requested and printed.
 *                                 At the end: level 0 and FB A3 A3 FE (sub-CPU back to standby).
 * While it runs: + / - change the backlight (step 1), p redraws the pattern, q ends.
 * At the end everything is switched off again in reverse order and all pins are inputs.
 * RF safety: PWRS (P7_15) is never touched; with the switched rails off there is no supply for the
 * PA unit's 5 V regulator, the pre-driver, the FPGA or the DSPs (SM p80, p93, p94), and the sub-CPU
 * is only ever put into the mode in which its firmware cannot raise TXS/VTXS/UTXS (subcpu.h). */
#include "probe.h"
#include "lcd.h"
#include "subcpu.h"

const char probe_name[] = "display_lcd";
const uint32_t probe_default_seconds = 60;

static uint8_t rep[SUB_REPLY];
static int rx_fail;                         /* consecutive failed reads; at 5 the probe stops reading reports */

static void show_report(int n)
{
    int off = sub_last_offset;
    if (off < SUB_R_KI && off + n > SUB_R_IDENT + 11) {
        char id[13];
        for (int i = 0; i < 12; i++) id[i] = (rep[SUB_R_IDENT + i] >= 0x20 && rep[SUB_R_IDENT + i] < 0x7F) ? (char)rep[SUB_R_IDENT + i] : '.';
        id[12] = 0;
        pr_sdlog("sub-CPU identity '%s' (E 1.40 ships 120E00101E00), matrix %02x %02x %02x", id, rep[0], rep[1], rep[2]);
    }
    if (off <= SUB_R_KI && off + n >= SUB_R_KI + 8)
        pr_printf("sub-CPU key ladders raw KI0..KI3: %u %u %u %u (0 = unpowered: their pull-ups are on the PWRS rail)",
                  sub_val(rep, SUB_R_KI), sub_val(rep, SUB_R_KI + 2), sub_val(rep, SUB_R_KI + 4), sub_val(rep, SUB_R_KI + 6));
    if (off <= SUB_R_ANALOG && off + n >= SUB_R_ANALOG + 12)
        pr_sdlog("sub-CPU analog: ALC %u VDL %u THML %u BTSENC %u VIN %u TEMP %u (10-bit raw)", sub_val(rep, 0x27), sub_val(rep, 0x29),
                 sub_val(rep, 0x2B), sub_val(rep, 0x2D), sub_val(rep, 0x2F), sub_val(rep, 0x31));
    if (off <= SUB_R_KEYS && off + n >= SUB_R_KEYS + 2)
        pr_printf("sub-CPU key bytes %02x %02x, status %02x", rep[SUB_R_KEYS], rep[SUB_R_KEYS + 1], rep[SUB_R_STATUS]);
}

/* read every report the sub-CPU offers within wait_ms; -> number of reports */
static int drain(uint32_t wait_ms)
{
    uint8_t raw[0x78];
    int nraw, n, got = 0;
    uint32_t t0 = pr_ms();
    do {
        if (!sub_rxd() && rx_fail < 5) {
            n = sub_rx(rep, 0, raw, &nraw, sizeof raw);
            if (n > 0) { got++; rx_fail = 0; pr_printf("sub-CPU report: %d bytes at +%02x", n, sub_last_offset); show_report(n); }
            else {
                pr_printf("sub-CPU read: %s (%d raw bytes)", n ? sub_err(n) : "request withdrawn", nraw);
                if (++rx_fail == 5) pr_printf("5 failed reads in a row: no more reads in this run");
            }
        }
        pr_poll();
        pr_delay_us(200);
    } while (pr_ms() - t0 < wait_ms);
    return got;
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    int level = a3 ? (int)a3 : 40, r, link = 0, reports = 0;
    rx_fail = 0;
    uint32_t result = PR_OK;
    (void)a2;
    if (a0 > 1 || a3 > 100) { pr_printf("display_lcd: a0 = 0 or 1; a3 = backlight level 1..100"); return PR_E_ARG; }
    pr_sdlog("display_lcd: LCD_PWS (P8_15) on - LCD3R3V + backlight converter input");
    lcd_power(1);
    pr_delay_ms(100);
    lcd_test_pattern("open705 display probe");
    r = lcd_start();
    if (r) { pr_sdlog("display_lcd: VDC5 sequence stopped at step %d (clock acknowledge timeout)", -r); result = PR_E_HW; goto out; }
    pr_sdlog("display_lcd: VDC5 running, LCD_ON (P6_7) high, frame buffer %08x", LCD_FB_ADDR);
    pr_printf("VDC5: PANEL_CLK %04x TCON_TIM %08x GR2_FLM2 %08x GR2_FLM6 %08x GR2_AB1 %08x",
              REG16(0xFCFF7A98u), REG32(0xFCFF7984u), REG32(0xFCFF770Cu), REG32(0xFCFF771Cu), REG32(0xFCFF7720u));
    if (a0 == 1) {
        sub_open(); link = 1;
        pr_printf("sub-CPU link open: SCACK %u SCRXD %u (1 1 = idle and ready)", sub_ack(), sub_rxd());
        r = sub_wake();
        pr_sdlog("wake frame FB A4 A4 FE: %s", sub_err(r));
        if (r) result = PR_E_HW;
        r = sub_backlight(level);
        pr_sdlog("backlight frame FC 00 00 %02x FE: %s", level, sub_err(r));
        if (r) result = PR_E_HW;
        reports += drain(20);                               /* after a wake the sub-CPU offers keys + status by itself */
        if ((r = sub_request_ident()) != 0) pr_printf("identity request: %s", sub_err(r));
        reports += drain(20);
        if ((r = sub_request_analog()) != 0) pr_printf("analog request: %s", sub_err(r));
        reports += drain(20);
        if (!reports) { pr_sdlog("no report from the sub-CPU (frames were %s)", result ? "NOT accepted" : "accepted"); result = PR_E_HW; }
    } else pr_printf("step 0: no backlight - look at the panel under a strong lamp, at an angle");
    pr_printf("picture is on. keys: %sp = pattern, q = end ([POWER] 2 s also ends)", a0 ? "+ / - = backlight, " : "");
    while (!pr_poll()) {
        int c = pr_getc();
        if (c == 'p') lcd_test_pattern("open705 display probe");
        if (link && (c == '+' || c == '-')) {
            level += c == '+' ? 10 : -10;
            if (level < 0) level = 0;
            if (level > 100) level = 100;
            r = sub_backlight(level);
            pr_printf("backlight %d: %s", level, sub_err(r));
            lcd_printf(1, 16, C_WHITE, C_BLACK, "backlight %d", level);
        }
        if (link && !sub_rxd()) drain(0);                   /* the sub-CPU asks to be read (stock FUN_201215b4) */
        pr_delay_us(1000);
    }
out:
    if (link) {
        if (sub_shutdown() != SUB_OK) result = PR_E_HW;
        sub_close();
    }
    lcd_stop();
    lcd_power(0);
    pr_sdlog("display_lcd: LCD off, LCD_PWS off, all pins released");
    return result;
}
