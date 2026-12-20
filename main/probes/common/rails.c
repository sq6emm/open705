/* open705 probes - PWRS with the stock idle pin state (see rails.h) */
#include "rails.h"

const struct rails_idle rails_idle_set[] = {
    {  1, 0x003C, 0x003C },     /* P1_2..5 I2C lines released (high) */
    {  2, 0x7817, 0x7000 },     /* WI_PWS, WI_NHIB, nCONFIG, WI_NRST, DCR_PLAY low; DSP_CK, DSP_STB, DSP_SO high */
    {  3, 0xE007, 0x0002 },     /* DSPCK, DSPR, RXS, VRXS, URXS low; DSPCS high */
    {  4, 0x1F00, 0x1000 },     /* DRESDD, SCTXS, BTPWS, BTRST low; ESTA high */
    {  5, 0x0001, 0x0000 },     /* TRAS */
    {  6, 0x0027, 0x0000 },     /* MDAT, MCK, RFSTB, PASTB */
    {  7, 0x4020, 0x0000 },     /* DSP_PD, DRESD */
    { 10, 0x0040, 0x0000 },     /* RESL */
    { 11, 0x0001, 0x0001 },     /* PSC */
    {  0, 0, 0 },               /* end (the tests read the compiled table up to here) */
};
const unsigned rails_idle_n = sizeof rails_idle_set / sizeof rails_idle_set[0] - 1;
#define SCTXS 0x0200u           /* P4_9 */

static void clr16(uint32_t a, uint16_t m) { REG16(a) = REG16(a) & (uint16_t)~m; }
static void set16(uint32_t a, uint16_t m) { REG16(a) = REG16(a) | m; }

int rails_pwrs_is_on(void) { return (REG16(GPIO_P(7)) & 0x8000u) && !(REG16(GPIO_PM(7)) & 0x8000u); }

static void idle_release(void)
{
    for (unsigned i = 0; i < rails_idle_n; i++) set16(GPIO_PM(rails_idle_set[i].port), rails_idle_set[i].out);
}

int rails_pwrs_on(void)
{
    uint16_t pin;
    if (!pr_wdt_enabled()) { pr_printf("PWRS refused: this step does not run without the hardware watchdog (a2 bit 0)"); return 0; }
    /* no SVC call and no wait from here to PWRS: pins driven high must not feed unpowered parts for long */
    for (unsigned i = 0; i < rails_idle_n; i++) {
        const struct rails_idle *p = &rails_idle_set[i];
        clr16(GPIO_PMC(p->port), p->out); clr16(GPIO_PIPC(p->port), p->out); clr16(GPIO_PBDC(p->port), p->out);     /* plain port pins */
        REG32(GPIO_PSR(p->port)) = ((uint32_t)p->out << 16) | p->high;                  /* level first, then direction: no glitch */
        clr16(GPIO_PIBC(p->port), p->out);
        clr16(GPIO_PM(p->port), p->out);
    }
    /* SCTXS: the PIN, not the latch - in bidirectional mode (PBDC) PPR shows the level on the wire of an output */
    set16(GPIO_PBDC(4), SCTXS);
    pr_delay_us(5);
    pin = REG16(GPIO_PPR(4)) & SCTXS;
    clr16(GPIO_PBDC(4), SCTXS);
    if (pin || (REG16(GPIO_PM(4)) & SCTXS) || (REG16(GPIO_P(4)) & SCTXS)) {
        idle_release();
        pr_printf("PWRS refused: SCTXS (P4_9, TX request to the sub-CPU) does not read low while driven low");
        return 0;
    }
    pr_rails(1);                                                                        /* from here: nothing blocks, the watchdog is never stopped */
    clr16(GPIO_PMC(7), 0x8008); clr16(GPIO_PIPC(7), 0x8008); clr16(GPIO_PBDC(7), 0x8008);
    REG32(GPIO_PSR(7)) = 0x80088008u;                                                   /* PWRS = 1, PSVS = 1: one write, as stock */
    clr16(GPIO_PM(7), 0x8008);
    return 1;
}

/* 20261220v77: REFV (P8_14 PWM1G, the TCXO trim; main/drivers/refosc.c) feeds REF3R3V's parts: released before PWRS drops. Weak:
 * an image without refosc.c (the probes) never drives REFV. */
__attribute__((weak)) void refosc_release(void) { }

void rails_pwrs_off(void)
{
    refosc_release();
    REG32(GPIO_PSR(7)) = 0x80080000u;                                                   /* PWRS = 0, PSVS = 0 */
    for (unsigned i = 0; i < rails_idle_n; i++)                                         /* nothing driven high into unpowered parts: */
        set16(GPIO_PM(rails_idle_set[i].port), rails_idle_set[i].high);                 /* the pins that were high are released at once */
    pr_delay_us(100000);                                                                /* bounded; feeds the watchdog */
    set16(GPIO_PM(7), 0x8008);                                                          /* inputs: R806 holds PWRS low */
    idle_release();
    /* the deferred SD-log lines are written by the caller (pr_rails(0)) once ALL its pins are released */
}
