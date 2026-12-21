/* open705 product firmware - the radio's calibration block, READ ONLY (EEPROM logical 0x3FD00..0x3FE93, 0x194 bytes: ICOM's
 * adjust block, never written by anything of ours - docs/EEPROM_PRODUCT_SETTINGS.md). The receive path takes the tuned-filter
 * voltages VUT1V / VUT2V / TRAPV from it (rfpath.c, as main/diag/rf_path.c with main/diag/m_tx.c mtx_cal_get()): this radio's block when it
 * reads plausible, else the stock defaults below (found on the radio 2026-12-07: with the defaults the UHF tuned filter sat
 * about 15 dB off). The block is read once, through i2c_read() of main/drivers/i2c.c (reads only: i2c_write() refuses channel 0).
 * The default table is data re-derived from the stock image (owner decision D2), as main/diag/m_tx_tab.c generates it. */
#include "rt.h"
#include "i2c.h"
#include "rfpath.h"
#include "touch.h"

static const uint8_t cal_default[CAL_SIZE] = {
    0x3d, 0x00, 0xfc, 0x00, 0x2e, 0x02, 0x39, 0x00, 0xf9, 0x00, 0x28, 0x02, 0x75, 0x00, 0xd5, 0x00,   /* 000 */
    0x07, 0x02, 0x6f, 0x00, 0xc3, 0x00, 0xf4, 0x01, 0x00, 0x00, 0x47, 0x00, 0x7c, 0x00, 0xd1, 0x00,   /* 010 */
    0x36, 0x01, 0xff, 0x01, 0xf4, 0x02, 0x00, 0x00, 0x47, 0x00, 0x7c, 0x00, 0xd1, 0x00, 0x36, 0x01,   /* 020 */
    0xff, 0x01, 0xf4, 0x02, 0x00, 0x00, 0x47, 0x00, 0x7c, 0x00, 0xd1, 0x00, 0x36, 0x01, 0xff, 0x01,   /* 030 */
    0xf4, 0x02, 0x00, 0x00, 0x47, 0x00, 0x7c, 0x00, 0xd1, 0x00, 0x36, 0x01, 0xff, 0x01, 0xf4, 0x02,   /* 040 */
    0x00, 0x00, 0x48, 0x00, 0x7c, 0x00, 0xd6, 0x00, 0x36, 0x01, 0x0c, 0x02, 0xf6, 0x02, 0x00, 0x00,   /* 050 */
    0x1e, 0x3f, 0x66, 0x93, 0xd7, 0xd7, 0x00, 0x00, 0x1e, 0x3f, 0x66, 0x93, 0xd7, 0xd7, 0x00, 0x00,   /* 060 */
    0x1e, 0x3f, 0x66, 0x93, 0xd7, 0xd7, 0x00, 0x00, 0x1e, 0x3f, 0x66, 0x93, 0xd7, 0xd7, 0x00, 0x00,   /* 070 */
    0x1e, 0x40, 0x66, 0x96, 0xd7, 0xd7, 0x80, 0x00, 0x00, 0x7a, 0x01, 0x00, 0x00, 0x7a, 0x01, 0x00,   /* 080 */
    0x00, 0x7a, 0x01, 0x00, 0x00, 0x7a, 0x01, 0x00, 0x00, 0x7a, 0x01, 0x29, 0x01, 0x29, 0x01, 0x29,   /* 090 */
    0x01, 0x29, 0x01, 0x29, 0x01, 0xf4, 0x02, 0x02, 0x00, 0xc6, 0x02, 0x75, 0x03, 0xf4, 0x02, 0x02,   /* 0a0 */
    0x00, 0xc6, 0x02, 0x75, 0x03, 0xf4, 0x02, 0x02, 0x00, 0xc6, 0x02, 0x75, 0x03, 0xf4, 0x02, 0x02,   /* 0b0 */
    0x00, 0xc6, 0x02, 0x75, 0x03, 0xf6, 0x02, 0x10, 0x00, 0x86, 0x02, 0x79, 0x03, 0x4c, 0x76, 0xaf,   /* 0c0 */
    0x3c, 0x6a, 0x95, 0x43, 0x68, 0x85, 0x3f, 0x66, 0x7a, 0x33, 0x61, 0x6e, 0x37, 0x61, 0x99, 0x36,   /* 0d0 */
    0x61, 0x6c, 0x37, 0x62, 0x6f, 0x33, 0x61, 0x6e, 0x39, 0x62, 0x70, 0x4c, 0x76, 0xaf, 0x37, 0x61,   /* 0e0 */
    0x99, 0x39, 0x62, 0x70, 0x37, 0x61, 0x99, 0x4c, 0x76, 0xaf, 0x37, 0x61, 0x99, 0x39, 0x62, 0x70,   /* 0f0 */
    0x4c, 0x76, 0xaf, 0x37, 0x61, 0x99, 0x39, 0x62, 0x70, 0x39, 0x62, 0x70, 0x4a, 0x37, 0x20, 0x38,   /* 100 */
    0x31, 0x26, 0x72, 0x37, 0x2d, 0x68, 0x41, 0x2d, 0xff, 0x00, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x06,   /* 110 */
    0x06, 0x06, 0x06, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x66,   /* 120 */
    0x66, 0x66, 0x66, 0x78, 0x6e, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x00, 0x00, 0xe8, 0x02, 0xd7, 0xd7,   /* 130 */
    0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7, 0xd7,   /* 140 */
    0xd7, 0xd7, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02,   /* 150 */
    0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02, 0xf4, 0x02,   /* 160 */
    0xf4, 0x02, 0xf6, 0x02, 0xf6, 0x02, 0xf6, 0x02, 0x00, 0x00, 0x0b, 0x00, 0x4a, 0x00, 0x9e, 0x1e,   /* 170 */
    0xb9, 0x77, 0xfd, 0xcd, 0x90, 0x68, 0xb9, 0x8a, 0xea, 0xc6, 0xc4, 0xa3, 0x8e, 0x41, 0x35, 0x44,   /* 180 */
    0x44, 0x44, 0x44, 0x44,   /* 190 */
};

static uint8_t cal[CAL_SIZE];
static const uint8_t *C = cal_default;
static uint8_t cal_read, cal_eeprom;

static unsigned c16(const uint8_t *c, unsigned o) { return c[o] | (unsigned)c[o + 1] << 8; }
static int plausible(const uint8_t *c)             /* main/diag/m_tx.c cal_plausible() */
{
    for (int g = 0; g < 5; g++) {
        unsigned prev = 0, c0 = c16(c, 0xA5 + 8 * g);
        for (int k = 1; k < 7; k++) { unsigned v = c16(c, 0x18 + 14 * g + 2 * k); if (v <= prev || v > 1023u) return 0; prev = v; }
        for (int k = 3; k < 7; k++) if (c[0x5E + 8 * g + k] < c[0x5E + 8 * g + k - 1]) return 0;
        if (!c[0x5E + 8 * g + 6] || !c0 || c0 > 1023u || c16(c, 0xAB + 8 * g) * c0 <= c16(c, 0xA9 + 8 * g) * c16(c, 0xA7 + 8 * g)) return 0;
    }
    return 1;
}
/* 20261216v04: the touch panel's calibration as ICOM reads it (main firmware FUN_2008d034): 16 bytes at logical 0x3FF30, used
 * only when 0x3FF40 holds "SX4075 V0.10-000" and every value is in its range (main/probes/panel/touch.c touch_cal_parse), else the
 * stock defaults. Read once, in the same bus session as the block above (before any settings commit: eepcfg calls cal_get()). */
static const char touch_sig[16] = { 'S', 'X', '4', '0', '7', '5', ' ', 'V', '0', '.', '1', '0', '-', '0', '0', '0' };
static uint16_t touch_t[8];
static const uint16_t *touch_tab = touch_cal_stock;
static uint8_t touch_eeprom;
static int eep_rd(uint32_t l, uint8_t *b, int n)          /* stock FUN_2005c32c: logical -> device address (n within one 64-byte page) */
{
    uint32_t ph = (l & 0x3Fu) + ((l & 0x7Fu) >> 6) * 0x20000u + (l >> 7) * 0x40u;
    return i2c_read(0, (uint8_t)(0x50u + (ph >> 16)), ph & 0xFFFFu, 2, b, n);
}
static void touch_load(int r)
{
    uint8_t sig[16], b[16];
    int i, same = 1;
    if (r == I2C_OK) r = eep_rd(0x3FF40u, sig, 16);
    if (r == I2C_OK) for (i = 0; i < 16; i++) if (sig[i] != (uint8_t)touch_sig[i]) same = 0;
    if (r == I2C_OK && same) r = eep_rd(0x3FF30u, b, 16);
    touch_eeprom = r == I2C_OK && same && touch_cal_parse(b, touch_t);
    touch_tab = touch_eeprom ? touch_t : touch_cal_stock;
    if (touch_eeprom) log_printf("touch: calibration from EEPROM (this radio's) t=%03x %03x %03x %03x %03x %03x %03x %03x",
                                 touch_t[0], touch_t[1], touch_t[2], touch_t[3], touch_t[4], touch_t[5], touch_t[6], touch_t[7]);
    else log_printf("touch: EEPROM calibration not valid - stock defaults (%s)", r != I2C_OK ? "not readable" : !same ? "no SX4075 V0.10-000 at 0x3FF40" : "values out of range");
}
static void load(void)
{
    int r = I2C_OK;
    i2c_open(0);
    for (unsigned o = 0; o < CAL_SIZE && r == I2C_OK; o += 0x40u) {           /* stock FUN_2005c32c: logical -> device address, 64-byte pages */
        uint32_t l = 0x3FD00u + o, ph = (l & 0x3Fu) + ((l & 0x7Fu) >> 6) * 0x20000u + (l >> 7) * 0x40u;
        unsigned n = CAL_SIZE - o > 0x40u ? 0x40u : CAL_SIZE - o;
        r = i2c_read(0, (uint8_t)(0x50u + (ph >> 16)), ph & 0xFFFFu, 2, cal + o, (int)n);
    }
    touch_load(r);                                                          /* (the same bus session) */
    i2c_close(0);
    cal_read = 1;
    if (r == I2C_OK) for (int g = 0; g < 5; g++) { cal[0x18 + 14 * g] = 0; cal[0x19 + 14 * g] = 0; }     /* stock FUN_200068f8: first Po point = 0 */
    cal_eeprom = r == I2C_OK && plausible(cal);
    C = cal_eeprom ? cal : cal_default;
    log_printf("cal: calibration block (EEPROM 0x3FD00, read only): %s", r != I2C_OK ? "not readable - stock defaults" :
               cal_eeprom ? "this radio's, plausible - used" : "blank / not plausible - stock defaults");
}
const uint8_t *cal_get(void) { if (!cal_read) load(); return C; }
int cal_from_eeprom(void) { if (!cal_read) load(); return cal_eeprom; }
const uint16_t *cal_touch(void) { if (!cal_read) load(); return touch_tab; }
int cal_touch_from_eeprom(void) { if (!cal_read) load(); return touch_eeprom; }
/* 20261220v68: 1 = cal group g's drive bytes (+0xCD.. HF, +0xEB.. 50 MHz, +0xF4..0xF6 70 MHz, +0xF7.. 144, +0x100.. 430) still hold ICOM's
 * ROM default = that group's "Drive" / "TX Total Gain" alignment never ran on this radio (the factory skips every 70M item on a version
 * without 4 m, SM p.23 / p.27). Only group 2 (one point, no frequency interpolation) is asked by tx.c; the others are reported by `tx cal`. */
int cal_drive_default(int g)
{
    static const uint16_t first[5] = { 0xCD, 0xEB, 0xF4, 0xF7, 0x100 };    /* (tx.c values(): 3 bytes per sub-band / frequency point) */
    static const uint8_t n[5] = { 30, 9, 3, 9, 12 };
    const uint8_t *c = cal_get();
    if (g < 0 || g > 4) return 0;
    for (unsigned k = 0; k < n[g]; k++) if (c[first[g] + k] != cal_default[first[g] + k]) return 0;
    return 1;
}
/* 20261220v68: 1 = cal group g's PA bias (FIDV +0x124 + g, DIDV +0x129 + g: "FINAL IDV" / "DRIVER IDV", SM p.23) still holds ICOM's ROM
 * default (0 / 0: no gate bias) = the idling-current alignment never ran for that group */
int cal_bias_default(int g)
{
    const uint8_t *c = cal_get();
    return g >= 0 && g <= 4 && c[0x124 + g] == cal_default[0x124 + g] && c[0x129 + g] == cal_default[0x129 + g];
}
/* 20261220v80: 1 = cal group g's Po points (+0x1A + 14 g, 12 bytes: the six FORL counts of 0.1 .. 10 W, as `tx cal` shows them) / power
 * curve (+0x5E + 8 g, 8 bytes) still hold ICOM's ROM default = that group's "TX POWER SET" / "Power" alignment never ran (SM p.27) */
static int same_rom(unsigned off, unsigned n) { const uint8_t *c = cal_get(); for (unsigned k = 0; k < n; k++) if (c[off + k] != cal_default[off + k]) return 0; return 1; }
int cal_po_default(int g) { return g >= 0 && g <= 4 && same_rom(0x1Au + 14u * (unsigned)g, 12u); }
int cal_curve_default(int g) { return g >= 0 && g <= 4 && same_rom(0x5Eu + 8u * (unsigned)g, 8u); }
const uint8_t *cal_rom(void) { return cal_default; }
