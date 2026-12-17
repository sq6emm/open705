/* open705 diagnostic firmware - group i2c: accelerometer KX123 (RIIC2), RTC RX8130 / charger BQ25703A /
 * USB charger detector MAX14656 (RIIC1), settings EEPROMs (RIIC0, read-only). */
#include "diag.h"
#include "i2c.h"

static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
static int irq_take(uint16_t bit)           /* IRQRR edge flag: read as 1, then write 0 */
{
    if (!(REG16(IRQRR) & bit)) return 0;
    REG16(IRQRR) = (uint16_t)~bit;
    return 1;
}

/* ---- KX123: WHO_AM_I, COTR, data-ready on INT1 -> P7_12 = IRQ4, XYZ ---- */
#define KX 0x1F
static int kx_w(uint8_t reg, uint8_t v) { return i2c_write(2, KX, reg, &v, 1); }
int t_accel(struct tctx *c)
{
    uint8_t who = 0, cotr = 0, d[6], ins2 = 0;
    int r, pwrs = 0, got = 0, x, y, z; uint32_t t0, g2;
    i2c_open(2);
    r = i2c_read(2, KX, 0x0F, 1, &who, 1);
    /* Its rail and the pull-ups are the PWRS-switched 3R3V (seen on the radio 2026-12-07: without PWRS both lines read
     * low and the start times out; with PWRS the chip answers, WHO_AM_I 20) - so a timeout asks for PWRS as well. */
    if ((r == I2C_NACK || r == I2C_TIMEOUT) && pwrs_refs == 0) {
        i2c_close(2);
        if (rails_get()) { pwrs = 1; i2c_open(2); r = i2c_read(2, KX, 0x0F, 1, &who, 1); }
    }
    if (r) { i2c_close(2); if (pwrs) rails_put(); return t_fail(c, "KX123 @1F on RIIC2: %s%s", i2c_err(r), pwrs ? " (also with PWRS on)" : ""); }
    i2c_read(2, KX, 0x0C, 1, &cotr, 1);
    r = kx_w(0x18, 0x00);                                   /* CNTL1: standby */
    if (!r) r = kx_w(0x1B, 0x03);                           /* ODCNTL: 100 Hz */
    if (!r) r = kx_w(0x1C, 0x30);                           /* INC1: INT1 enabled, active high, latched */
    if (!r) r = kx_w(0x1F, 0x10);                           /* INC4: data ready -> INT1 */
    /* P7_12 = IRQ4 (function 8), rising edge, flag polled in IRQRR - the CPU interrupt stays masked */
    rmw16(GPIO_PFC(7), 0, 0x1000); rmw16(GPIO_PFCE(7), 0, 0x1000); rmw16(GPIO_PFCAE(7), 0, 0x1000); rmw16(GPIO_PMC(7), 0, 0x1000);
    REG16(ICR1) = (uint16_t)((REG16(ICR1) & ~0x0300u) | 0x0200u);
    irq_take(0x10);
    if (!r) r = kx_w(0x18, 0xE0);                           /* operate, high resolution, DRDY engine, 2 g */
    t0 = ms_now();
    while (!r && ms_now() - t0 < 200 && !got) { got = irq_take(0x10); bg_poll(); }
    if (!r) r = i2c_read(2, KX, 0x13, 1, &ins2, 1);
    if (!r) r = i2c_read(2, KX, 0x06, 1, d, 6);
    kx_w(0x18, 0x00);
    rmw16(GPIO_PMC(7), 0x1000, 0); rmw16(GPIO_PFC(7), 0x1000, 0); rmw16(GPIO_PFCE(7), 0x1000, 0); rmw16(GPIO_PFCAE(7), 0x1000, 0);
    i2c_close(2);
    if (pwrs) rails_put();
    if (r) return t_fail(c, "WHO_AM_I %02x, then: %s", who, i2c_err(r));
    x = (int16_t)(d[0] | d[1] << 8); y = (int16_t)(d[2] | d[3] << 8); z = (int16_t)(d[4] | d[5] << 8);
    g2 = (uint32_t)((x / 16) * (x / 16) + (y / 16) * (y / 16) + (z / 16) * (z / 16));      /* (g * 1024)^2 */
    if (who != 0x20) return t_fail(c, "WHO_AM_I %02x, expected 20 (KX123; 1b = KX122) xyz %d %d %d", who, x, y, z);
    if (!got) return t_fail(c, "WHO_AM_I 20 xyz %d %d %d but no DRDY edge on P7_12/IRQ4 (INS2 %02x)", x, y, z, ins2);
    if (g2 < 512u * 512u || g2 > 1536u * 1536u) return t_fail(c, "WHO 20, DRDY ok, |a| implausible: xyz %d %d %d (16384/g)", x, y, z);
    return t_pass(c, "WHO_AM_I 20 COTR %02x, DRDY on IRQ4, xyz %d %d %d (16384/g)%s", cotr, x, y, z, pwrs ? ", needs PWRS" : "");
}

/* ---- RTC RX8130: time read, 1 Hz update event on /IRQ -> P8_2 = IRQ0 ---- */
static int bcd_ok(uint8_t v, int max) { return (v & 15) < 10 && (v >> 4) < 10 && (v >> 4) * 10 + (v & 15) <= max; }
int t_rtc(struct tctx *c)
{
    uint8_t t[7], ctl = 0, v, flag = 0;
    int r, got = 0; uint32_t t0;
    i2c_open(1);
    r = i2c_read(1, 0x32, 0x10, 1, t, 7);
    if (r) { i2c_close(1); return t_fail(c, "RX8130 @32 on RIIC1: %s", i2c_err(r)); }
    r = i2c_read(1, 0x32, 0x1E, 1, &ctl, 1);
    rmw16(GPIO_PFC(8), 0x0004, 0); rmw16(GPIO_PFCE(8), 0x0004, 0); rmw16(GPIO_PFCAE(8), 0, 0x0004); rmw16(GPIO_PMC(8), 0, 0x0004);   /* P8_2 fn 5 = IRQ0 */
    REG16(ICR1) = (uint16_t)((REG16(ICR1) & ~0x0003u) | 0x0001u);                           /* falling edge */
    irq_take(1);
    v = ctl | 0x20;                                         /* UIE: the only RTC register this image writes; restored below */
    if (!r) r = i2c_write(1, 0x32, 0x1E, &v, 1);
    t0 = ms_now();
    while (!r && ms_now() - t0 < 1300 && !got && !test_expired()) { got = irq_take(1); bg_poll(); }
    if (!r) i2c_read(1, 0x32, 0x1D, 1, &flag, 1);
    i2c_write(1, 0x32, 0x1E, &ctl, 1);
    rmw16(GPIO_PMC(8), 0x0004, 0); rmw16(GPIO_PFCAE(8), 0x0004, 0);
    i2c_close(1);
    if (r) return t_fail(c, "time read ok, then: %s", i2c_err(r));
    if (!bcd_ok(t[0], 59) || !bcd_ok(t[1], 59) || !bcd_ok(t[2], 23) || !bcd_ok(t[4], 31) || !bcd_ok(t[5], 12) || !bcd_ok(t[6], 99))
        return t_fail(c, "time registers are not BCD: %02x %02x %02x %02x %02x %02x %02x", t[0], t[1], t[2], t[3], t[4], t[5], t[6]);
    if (!got) return t_fail(c, "20%02x-%02x-%02x %02x:%02x:%02x read, but no 1 Hz /IRQ edge on P8_2/IRQ0 in 1.3 s (flag %02x)", t[6], t[5], t[4], t[2], t[1], t[0], flag);
    return t_pass(c, "20%02x-%02x-%02x %02x:%02x:%02x, 1 Hz update on IRQ0 after %u ms", t[6], t[5], t[4], t[2], t[1], t[0], ms_now() - t0);
}

/* ---- charger BQ25703A: IDs and ADC bytes, READ-ONLY ---- */
int t_charger(struct tctx *c)
{
    uint8_t id[2], st[2], adc[8];
    int r, ok, hot;
    i2c_open(1);
    r = i2c_read(1, 0x6B, 0x2E, 1, id, 2);
    if (!r) r = i2c_read(1, 0x6B, 0x20, 1, st, 2);
    if (!r) r = i2c_read(1, 0x6B, 0x26, 1, adc, 8);
    i2c_close(1);
    REG16(GPIO_PIBC(9)) = REG16(GPIO_PIBC(9)) | 3u;
    ok = REG16(GPIO_PPR(9)) & 1; hot = (REG16(GPIO_PPR(9)) >> 1) & 1;
    if (r) return t_fail(c, "BQ25703A @6B on RIIC1: %s", i2c_err(r));
    if (id[0] != 0x40 || id[1] != 0x78) return t_fail(c, "manufacturer %02x device %02x, expected 40 78", id[0], id[1]);
    return t_pass(c, "id 40/78, status %02x%02x, VBUS %u mV VBAT %u mV VSYS %u mV, CHG_OK %d PROCHOT %d", st[1], st[0],
                  adc[1] ? 3200u + 64u * adc[1] : 0u, adc[6] ? 2880u + 64u * adc[6] : 0u, adc[7] ? 2880u + 64u * adc[7] : 0u, ok, hot);
}

/* ---- USB charger detector MAX14656: presence, device id, status (read-only) ---- */
int t_usbdet(struct tctx *c)
{
    uint8_t r0[4];
    int r;
    i2c_open(1);
    r = i2c_read(1, 0x35, 0x00, 1, r0, 4);
    i2c_close(1);
    if (r) return t_fail(c, "MAX14656 @35 on RIIC1: %s", i2c_err(r));
    return t_pass(c, "ACK; device id %02x (expected value not documented), INT %02x %02x, status1 %02x", r0[0], r0[1], r0[2], r0[3]);
}

/* ---- settings / calibration EEPROMs on RIIC0: ACK scan + first 16 bytes of each, READ-ONLY ---- */
int t_eeprom(struct tctx *c)
{
    uint8_t b[16]; int r = 0, n = 0, first_bad = -1; uint32_t sum = 0;
    i2c_open(0);
    for (int a = 0x50; a <= 0x53; a++) {
        r = i2c_read(0, (uint8_t)a, 0, 2, b, 16);
        if (r == I2C_TIMEOUT) break;
        if (r) { if (first_bad < 0) first_bad = a; continue; }
        n++;
        for (int i = 0; i < 16; i++) sum += b[i];
    }
    i2c_close(0);
    if (r == I2C_TIMEOUT) return t_fail(c, "RIIC0: flag timeout (bus stuck, or the controller is not in its polled mode)");
    if (n == 0) return t_fail(c, "no ACK from 50..53 on RIIC0");
    if (n < 4) return t_fail(c, "%d of 4 device addresses ACK (first missing: %02x)", n, first_bad);
    return t_pass(c, "50..53 ACK, 16 bytes read from each (sum %u), nothing written", sum);
}
