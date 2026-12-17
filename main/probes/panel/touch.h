/* probe panel - resistive touch controller IC41 (UC6528, ADS7846-style serial interface), read by
 * the main CPU with bit-banged GPIO exactly like stock (driver FUN_2008f5c4 / FUN_2008e524):
 *   TWCS P3_10 (out, low = selected), TWDCLC P3_4 (out), TWDTX P3_5 (out), TWDRX P3_6 (in),
 *   TWBUSY P3_11 (in), TWPIRQ P3_12 (in, 0 = touched)   - IC-705_SM.pdf p78, p85
 *   command 0xD0 = X, 0x90 = Y (12 bit, differential, power-down between conversions): stock plays
 *   the first five command bits from the tables 0x202e55bc / 0x202e55ec and clocks three zero bits,
 *   waits for BUSY high, one clock, waits for BUSY low, then 12 x (clock high, sample TWDRX, clock low)
 * IC41 is powered from LCD3R3V: LCD_PWS must be on. Calibration: ICOM's conversion (touch.c touch_to_screen_cal: calibration
 * points 25 px inside the edges, the edge raws interpolated by the other axis). touch_to_screen() uses the stock DEFAULT table
 * (0x20380474); the product firmware passes this radio's table from the EEPROM (main/firmware/rtcore/cal.c, touch_cal_parse); the probes,
 * diag and svc never touch the EEPROMs. */
#ifndef TOUCH_H
#define TOUCH_H
#include "probe.h"
void touch_open(void);
void touch_close(void);
int  touch_pen(void);                               /* 1 = touched */
int  touch_read(uint16_t *rx, uint16_t *ry);        /* raw 12-bit pair; 0 ok, -1 pen lifted meanwhile */
void touch_to_screen(uint16_t rx, uint16_t ry, int *x, int *y);                          /* the stock default table */
void touch_to_screen_cal(const uint16_t *t, uint16_t rx, uint16_t ry, int *x, int *y);   /* table t[8] */
int  touch_cal_parse(const uint8_t *b, uint16_t *t);  /* 16 EEPROM bytes -> t[8]; 0 = not valid (ICOM's ranges) */
extern const uint16_t touch_cal_stock[8];
extern uint8_t touch_busy_seen;                     /* BUSY pulse observed during the last conversion */
#endif
