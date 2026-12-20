/* open705 - the reference trim REFV: main CPU P8_14, alternative function 6 = PWM1G (PWM timer channel 1, output G) -> R411 18k,
 * R412 100k to REF3R3V, R413 47k to ground, C413..C415 -> VCONT of X411, the 64.512 MHz TCXO every synthesizer, ADC and DAC clock
 * comes from (IC-705 SM p.82). Re-implemented from RE data of the stock main firmware 1.41 (no ICOM code): FUN_2011b394 at power-on
 * (operate-init FUN_2007b168, after the rails / PLL bring-up) with the user setting "REF Adjust" (set-mode table entry 105, u16
 * 0..511), which a full reset initializes from the REF OSC word of the adjust block +0x118 (FUN_2009f6d8 id 0x69); FUN_2011b458
 * rewrites only PWBFR_1G when the value changes. No temperature or other compensation in stock. Notes: docs/STATUS.md, docs/HW_INVENTORY.md.
 *
 * Safety: REF3R3V is a PWRS rail - the images drive REFV only while PWRS is on (refosc_apply after rails_pwrs_on); rails_pwrs_off()
 * calls refosc_release() before PWRS drops (weak hook in main/probes/common/rails.c). */
#ifndef REFOSC_H
#define REFOSC_H
#include <stdint.h>
#define REFOSC_STEPS     512u           /* PWCYR_1 = 0x1FF: period 512 counts */
#define REFOSC_CAL_OFF   0x118u         /* REF OSC, u16 little endian, in the calibration (adjust) block at EEPROM logical 0x3FD00 */
#define REFOSC_ROM_DUTY  255u           /* the value of ICOM's ROM default adjust block (stock uses it when the block is not valid) */
#define REFOSC_PPB_STEP  18             /* ppb per duty step: measured 2026-12-20, +-30 %, refine with a TX carrier on the Siglent.
                                         * (HP-referenced, out/refab_432.txt / out/edges_refstock.txt: `ref ppm 0.3` = +7 steps moved
                                         * the 432 MHz USB passband centre +50 Hz = ~0.12 ppm, 50 Hz resolution; the first estimate,
                                         * 46 = 4.12 mV/step x ~11 ppm/V, was ~2.5x too big) */
int      refosc_cal_duty(const uint8_t *cal, int *from_cal);  /* the duty the calibration block asks for: +0x118 when < 512, else 255 */
void     refosc_apply(unsigned duty);   /* the stock set-up (FUN_2011b394), or only the duty if it already runs (FUN_2011b458) */
void     refosc_release(void);          /* REFV back to a port input (reset state, Hi-Z), counter stopped */
int      refosc_on(void);               /* 1 = the PWM drives REFV */
unsigned refosc_duty(void);             /* PWBFR_1G as programmed (the last refosc_apply) */
uint32_t refosc_applies(void);          /* set-ups since start (console / tests) */
#endif
