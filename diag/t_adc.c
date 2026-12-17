/* open705 diagnostic firmware - main ADC AN0..AN7, light sensor, supply-sense pins, jack inputs, PLL lock line */
#include "diag.h"

#define ADC    0xE8005800u
#define ADCSR  (ADC + 0x60)
#define STBCR3 0xFCFE0420u
#define STBCR6 0xFCFE042Cu
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }

void adc_open(void)
{
    REG8(STBCR3) = REG8(STBCR3) & (uint8_t)~0x02u; (void)REG8(STBCR3);
    REG8(STBCR6) = REG8(STBCR6) & (uint8_t)~0x80u; (void)REG8(STBCR6);
    rmw16(GPIO_PFC(1), 0xFF00, 0); rmw16(GPIO_PFCE(1), 0xFF00, 0); rmw16(GPIO_PFCAE(1), 0xFF00, 0);
    rmw16(GPIO_PMC(1), 0, 0xFF00);                          /* P1_8..15 = AN0..7 (function 1) */
}
int adc_read(int ch)                                        /* 10-bit value, -1 = conversion did not finish */
{
    uint32_t t0 = ccnt_read(), cap = 200000;
    REG16(ADCSR) = (uint16_t)(0x2000u | (2u << 6) | (unsigned)ch);
    while (!(REG16(ADCSR) & 0x8000u)) if (ccnt_read() - t0 > CPU_HZ / 100 || !cap--) { REG16(ADCSR) = 0; return -1; }
    REG16(ADCSR) = REG16(ADCSR) & 0x7FFFu;
    return REG16(ADC + 2u * (unsigned)ch) >> 6;
}

int t_adc(struct tctx *c)
{
    int v[8];
    adc_open();
    for (int i = 0; i < 8; i++) if ((v[i] = adc_read(i)) < 0) return t_fail(c, "AN%d: conversion did not finish (ADF never set)", i);
    return t_pass(c, "PHOTOL %d IDL %d FORL %d REFL %d SKYS %d DSHK %d MUDL %d BTVIN %d", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
}

int t_light(struct tctx *c)
{
    int v;
    if (!ui_lcd_ok) return t_skip(c, "LCD3R3V (LCD_PWS) is off: the sensor has no supply");
    adc_open();
    if ((v = adc_read(0)) < 0) return t_fail(c, "AN0: conversion did not finish");
    return t_pass(c, "BH1620 on AN0 = %d / 1023 (cover the sensor: watch adc)", v);
}

/* DCIN P7_8 (low = DC present), BTDET P5_9 (low = pack present), /VBUS P3_9 (low = USB), BTVIN AN7 = 0.359 x VBAT.
 * Which sources are there is the set-up's business, not a fault: each is shown as present / absent. BTVIN is the
 * voltage at the battery terminal, so without a pack ~0 is a normal reading (the QEMU machine's default is DC only:
 * BTDET high, AN7 = 0). Only "no source at all" fails. */
int t_supply(struct tctx *c)
{
    int dc, bt, vb, v, mv;
    REG16(GPIO_PIBC(7)) = REG16(GPIO_PIBC(7)) | 0x0100u; REG16(GPIO_PIBC(5)) = REG16(GPIO_PIBC(5)) | 0x0200u; REG16(GPIO_PIBC(3)) = REG16(GPIO_PIBC(3)) | 0x0200u;
    dc = !(REG16(GPIO_PPR(7)) & 0x0100u); bt = !(REG16(GPIO_PPR(5)) & 0x0200u); vb = !(REG16(GPIO_PPR(3)) & 0x0200u);
    adc_open(); v = adc_read(7);
    mv = v < 0 ? -1 : (int)((uint32_t)v * 3300u / 1023u * 1000u / 359u);
    if (!dc && !bt && !vb) return t_fail(c, "no supply source reads present (DCIN, BTDET, /VBUS all high) although the CPU runs");
    return t_pass(c, "DC %s, battery %s, USB VBUS %s, BTVIN %d (~%d mV%s)", dc ? "present" : "absent", bt ? "present" : "absent",
                  vb ? "present" : "absent", v, mv, bt ? "" : ", no pack");
}

/* tuner jack TCON P1_6 / EKEY P4_13 (ESTA stays at its idle level), SEND jack SENI P5_1 (TRAS stays low),
 * mic PTT P5_5, KEY jack AN4/AN5, mic UP/DN AN6. Display only: nothing here is routed to transmit. */
int t_jacks(struct tctx *c)
{
    int tcon, ekey, seni, ptt, k1, k2, mu;
    REG16(GPIO_PIBC(1)) = REG16(GPIO_PIBC(1)) | 0x0040u; REG16(GPIO_PIBC(4)) = REG16(GPIO_PIBC(4)) | 0x2000u; REG16(GPIO_PIBC(5)) = REG16(GPIO_PIBC(5)) | 0x0022u;
    tcon = (REG16(GPIO_PPR(1)) >> 6) & 1; ekey = (REG16(GPIO_PPR(4)) >> 13) & 1; seni = (REG16(GPIO_PPR(5)) >> 1) & 1; ptt = (REG16(GPIO_PPR(5)) >> 5) & 1;
    adc_open(); k1 = adc_read(4); k2 = adc_read(5); mu = adc_read(6);
    if (k1 < 0 || k2 < 0 || mu < 0) return t_fail(c, "ADC conversion did not finish");
    if ((REG16(GPIO_P(5)) & 1u) && !(REG16(GPIO_PM(5)) & 1u)) return t_fail(c, "TRAS (P5_0) is driven high");
    return t_pass(c, "TCON %d EKEY %d SEND-in %d PTT %d, key dot %d dash %d (>=920 open), mic U/D %d%s", tcon, ekey, seni, ptt, k1, k2, mu,
                  (k1 < 373 || k2 < 373) ? " - key contact CLOSED" : "");
}

/* V/UHF PLL lock line UNLK P0_4 (high = locked). The synthesiser belongs to the sub-CPU and is not started
 * by this firmware, so only the line itself is read. */
int t_plllock(struct tctx *c)
{
    int v = (REG16(GPIO_PPR(0)) >> 4) & 1;
    return t_pass(c, "UNLK (P0_4) reads %d (%s); the LMX2571 is not programmed in mode 2", v, v ? "locked" : "not locked - expected, PLL idle");
}
