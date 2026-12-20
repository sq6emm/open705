/* open705 - the reference trim REFV (P8_14 = PWM1G) exactly as the stock main firmware sets it up; see refosc.h for the sources.
 *
 * Stock FUN_2011b394(duty), register by register (RE of 705 1.41, re-written here):
 *   STBCR3 (0xFCFE0420)  bit 0 cleared                    PWM timer module on (byte read-modify-write, FUN_20367e20)
 *   PFC8   bit 14 set,  PFCE8 bit 14 cleared,  PFCAE8 bit 14 set   -> alternative function 6 (PWM1G)
 *   PIPC8  bit 14 set,  then PMC8 bit 14 set               the pin to the peripheral (last: no glitch as a port pin)
 *   PWPR_1   0xFCFF50E4 (byte) = 0                         polarity
 *   PWCR_1   0xFCFF50E0 (byte) = 0                         counter stopped, clock select 0
 *   PWCYR_1  0xFCFF50E6 (u16)  = 0x1FF                     period 512 counts
 *   PWBFR_1G 0xFCFF50EE (u16)  = duty
 *   0xFCFF5006 (byte)          = 0xF7                      (written by stock; not identified in our notes - copied as is)
 *   PWCR_1 bit 3 set (byte read-modify-write)              counter start
 * Stock FUN_2011b458: when the value changed, only PWBFR_1G = duty. */
#include "rails.h"
#include "refosc.h"

#define STBCR3     0xFCFE0420u
#define PWM_R06    0xFCFF5006u
#define PWCR_1     0xFCFF50E0u
#define PWPR_1     0xFCFF50E4u
#define PWCYR_1    0xFCFF50E6u
#define PWBFR_1G   0xFCFF50EEu
#define REFV_BIT   0x4000u              /* P8_14 */

static unsigned cur;
static int running;
static uint32_t applies;

static void rmw8(uint32_t a, uint8_t clr, uint8_t set) { REG8(a) = (uint8_t)((REG8(a) & (uint8_t)~clr) | set); }
static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }

int refosc_cal_duty(const uint8_t *cal, int *from_cal)
{
    unsigned v = cal ? (unsigned)cal[REFOSC_CAL_OFF] | (unsigned)cal[REFOSC_CAL_OFF + 1] << 8 : 0xFFFFu;
    int ok = v < REFOSC_STEPS;
    if (from_cal) *from_cal = ok;
    return (int)(ok ? v : REFOSC_ROM_DUTY);
}

void refosc_apply(unsigned duty)
{
    if (duty >= REFOSC_STEPS) duty = REFOSC_STEPS - 1u;
    if (running) {                                          /* FUN_2011b458 */
        if (duty != cur) REG16(PWBFR_1G) = (uint16_t)duty;
        cur = duty;
        return;
    }
    rmw8(STBCR3, 0x01u, 0); (void)REG8(STBCR3);             /* module on (the dummy read: the write has taken effect) */
    rmw16(GPIO_PFC(8), REFV_BIT, REFV_BIT);
    rmw16(GPIO_PFCE(8), REFV_BIT, 0);
    rmw16(GPIO_PFCAE(8), REFV_BIT, REFV_BIT);
    rmw16(GPIO_PIPC(8), REFV_BIT, REFV_BIT);
    rmw16(GPIO_PMC(8), REFV_BIT, REFV_BIT);
    REG8(PWPR_1) = 0;
    REG8(PWCR_1) = 0;
    REG16(PWCYR_1) = (uint16_t)(REFOSC_STEPS - 1u);
    REG16(PWBFR_1G) = (uint16_t)duty;
    REG8(PWM_R06) = 0xF7u;
    rmw8(PWCR_1, 0x08u, 0x08u);                             /* counter start */
    cur = duty; running = 1; applies++;
}

void refosc_release(void)
{
    if (!running) return;
    rmw16(GPIO_PMC(8), REFV_BIT, 0);                        /* port mode first: PM8 bit 14 is 1 (input) as after reset */
    rmw16(GPIO_PIPC(8), REFV_BIT, 0);
    rmw16(GPIO_PFC(8), REFV_BIT, 0);
    rmw16(GPIO_PFCAE(8), REFV_BIT, 0);
    rmw8(PWCR_1, 0x08u, 0);                                 /* counter stopped (the module stays on) */
    running = 0;
}

int refosc_on(void) { return running; }
unsigned refosc_duty(void) { return cur; }
uint32_t refosc_applies(void) { return applies; }
