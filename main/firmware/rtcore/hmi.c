/* open705 product firmware - display and backlight (PRODUCT_FW_PLAN 4.1 step 4). The RT-core owns VDC5 (main/probes/common/
 * lcd.c, unchanged) and the backlight, which the sub-CPU drives (main/drivers/subcpu.c: wake = FB A4 A4 FE, level = FC 00 00 n FE).
 * The order is the one of main/diag/ui.c ui_init(). */
#include "rt.h"
#include "lcd.h"
#include "subcpu.h"
#include "tx.h"

#define BL_LEVEL 60
int hmi_lcd_ok, hmi_sub_ok;

/* main/drivers/subcpu.c asks its owner about frames beyond its own allow-list (diag: armed transmit tests). The product
 * allows none: the allow-list of subcpu.c is all there is. */
/* v09: the RX / TX LED next to the main dial is the sub-CPU's (command struct byte 02 bit 0 = RX LED PA11, bit 1 = TX LED PA12; docs/HW_INVENTORY.md,
 * sub/subfw/main.c outputs_apply): the product may send exactly FC 02 00 FE (off) and FC 02 01 FE (RX, green). Never bit 1 (TX).
 * 20261216 (charge manager, power.c): bit 2 = TEMP_PWS (PB2 -> Q921 feeds the battery NTC divider, SM p86; stock command byte 02 bit 2):
 * once the manager asked for it, every byte-02 frame of the product keeps it - FC 02 04 FE / FC 02 05 FE as well. Still never bit 1. */
int diag_tx_frame_ok(const uint8_t *f, int n) { return (n == 4 && f[0] == 0xFC && f[1] == 0x02 && (f[2] & ~0x05u) == 0 && f[3] == 0xFE) || tx_frame_ok(f, n); }   /* M2: + the frames of a running transmission (tx.c) */
static uint8_t b02;                         /* what the product last wrote to byte 02 (bit 0 RX LED, bit 2 TEMP_PWS) */
static int b02_send(uint8_t v)
{
    uint8_t fr[4] = { 0xFC, 0x02, v, 0xFE };
    if (!hmi_sub_ok || sub_link_dead()) return -1;
    if (sub_tx(fr, 4) != SUB_OK) return -1;
    b02 = v;
    return 0;
}
int hmi_rx_led(int on) { return b02_send((uint8_t)((b02 & 0x04u) | (on ? 0x01u : 0x00u))); }
int hmi_temp_pws(int on) { return b02_send((uint8_t)((b02 & 0x01u) | (on ? 0x04u : 0x00u))); }

/* 20261220v77 (owner decision 2026-12-20: the screen stays lit from the bootloader into this image): bootloader 0.7 hands the display
 * over running - its start screen (the same as app_splash's top, main/common/splash.h) already in the front buffer LCD_FB_ADDR, VDC5
 * scanning it, LCD power / LCD_ON / pixel pins on, the sub-CPU in mode 2 with the backlight on. lcd_adopt() takes that over (no
 * lcd_start, no black fill: no dark frame); anything else (an older bootloader, its display step skipped, a cold start) = the full
 * start as before. The sub-CPU side is always done again: wake (harmless in mode 2) + this image's backlight level. */
int hmi_adopted;
int hmi_init(void)
{
    int r;
    if (lcd_adopt()) hmi_adopted = 1;
    else {
        lcd_power(1);
        delay_ms(20);
        r = lcd_start();
        if (r) { log_printf("hmi: LCD start failed at step %d (VDC5 acknowledge timeout)", r); lcd_power(0); return -1; }
        lcd_fill(C_BLACK);
    }
    hmi_lcd_ok = 1;
    sub_open();
    r = sub_wake();
    if (r == SUB_OK) r = sub_backlight(BL_LEVEL);
    hmi_sub_ok = r == SUB_OK;
    log_printf("hmi: LCD running (%s), sub-CPU mode 2 + backlight %d: %s", hmi_adopted ? "taken over from the bootloader, picture kept" : "started",
               BL_LEVEL, sub_err(r));
    return 0;
}
