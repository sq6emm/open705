/* open705 probes - PWRS (P7_15), the switched rails of the radio, and the ONE "stock idle" pin set
 * every probe step puts in place before PWRS rises (panel step 2, fpga_cfg, dsp_boot, the audio probes).
 *
 * PWRS high enables (IC-705_SM.pdf p80-p83, p94): 5R3V (Q21/Q22), 5VA (IC31), 3R3V (IC41),
 * 3R3VA (IC351), 2R8VA (IC353), 1R2V (IC201, IF-DSP core), 1R8V (IC501), REF3R3V (IC411), IC417,
 * the FPGA core/aux rails and the PA unit's 5 V regulator IC151. That is the supply of the RF unit,
 * the PA unit's bias and pre-driver circuits, FPGA, DSPs and codec - and of the pull-ups of the three
 * small encoders, the main dial (5VA) and the key ladders (3R3V).
 * NOT switched by PWRS: the drain supply of the final transistors (Q945) - it is live whenever DC or
 * the battery is connected. What keeps the PA dark with PWRS on is listed below (RESL, strobes, SCTXS).
 *
 * The idle set = what the stock power-on port set-up FUN_2011c458(0) (705E 1.40) writes to the pins
 * that face parts on the switched rails, pin for pin (emu/uimodel/test_ui.py `stockreplay` and
 * emu/dspfpga/test_dspfpga.py `idle_set` run the stock function and compare every entry):
 *   port  outputs  high    pins (stock P / PM value of the port)
 *   P1    0x003C   0x003C  P1_2..P1_5 (P1_2/3 = RTC / charger I2C lines), high = bus released (stock P1 |= 0x3C, PM1 = 0xFFC0).
 *                          Static level only: no RIIC, no clocking; P1_0 / P1_1 (EEPROM bus) are not touched
 *   P2    0x7817   0x7000  WI_PWS, WI_NHIB, WI_NRST low (WLAN off + in reset), RBT_CFG = FPGA nCONFIG low,
 *                          DCR_PLAY low, DSP_CK / DSP_STB / DSP_SO high               (stock P2 = 0x7000, PM2 = 0x87E8)
 *   P3    0xE007   0x0002  DSPCK low, DSPCS HIGH, DSPR low, RXS / VRXS / URXS low     (stock P3 = 0x0402, PM3 = 0x1BC8;
 *                          the touch pins P3_4/5/10 of that value belong to panel/touch.c)
 *   P4    0x1F00   0x1000  DRESDD low (C5517 reset), SCTXS LOW (no TX request to the sub-CPU; also R939 pull-down),
 *                          BTPWS, BTRST low (Bluetooth off), ESTA high                (stock P4 = 0x1000, PM4 = 0xE0FF)
 *   P5    0x0001   0       TRAS low (SEND output of the accessory connector idle)     (stock P5 = 0x0008, PM5 = 0x07F6;
 *                          SCTXD P5_3 belongs to common/subcpu.c)
 *   P6    0x0027   0       MDAT, MCK, RFSTB, PASTB low: serial bus of every RF / PA shift register and DAC idle.
 *                          DMSTB (P6_3) and DPSTB (P6_6) stay INPUTS as in stock (PM6 = 0x0058): no strobe can occur
 *   P7    0x4020   0       DSP_PD low, DRESD low (SHARC reset)                        (stock P7 = 0x8808, PM7 = 0x17D7)
 *   P10   0x0040   0       RESL low: RF / PA unit logic and the bias DAC held in reset (stock P10 = 0x0008, PM10 = 0x0083)
 *   P11   0x0001   0x0001  PSC high                                                   (stock P11 = 0x0001, PM11 = 0x0EF0)
 *   then  P7_15 PWRS = 1 and P7_3 PSVS = 1 in one register write (stock P7 = 0x8808; PSVS: net to the supply
 *   section, SM p85 - its exact function is not traced, the stock level is copied).
 * Stock pins of FUN_2011c458 that are NOT part of the set, and why: LCD pins (P6_7..15, P10_8..15, P8_14/15:
 * common/lcd.c), touch pins (panel/touch.c), sub-CPU link P5_3 / P7_11 (common/subcpu.c; as inputs their pull-ups
 * R933..R937 give the stock level), LED P10_3, SD P11_3.., UPWS P7_13 ([POWER], SD, USB: the service image's),
 * GPS power / reset P11_1 / P11_2 (inputs here; stock drives them low).
 *
 * Why this state cannot transmit (PWRS on):
 *   - RESL low: the bias DAC IC131 (-> bias op-amps IC916, a path without a TXS gate) is in reset;
 *   - DPSTB / DMSTB are never driven: no word can be latched into a bias or main DAC;
 *   - SCTXS low: the sub-CPU, owner of TXS / VTXS / UTXS, gets no TX request (the pin is read back
 *     through its input buffer before PWRS rises);
 *   - no RF source: FPGA unconfigured, DSPs in reset, until a probe step starts them on purpose.
 * rails_pwrs_on() refuses without the hardware watchdog. rails_pwrs_off() drops PWRS first, releases
 * the pins that were driven high in the same instant (inputs: nothing feeds an unpowered part), keeps
 * the low ones low for another 100 ms and releases them then. */
#ifndef RAILS_H
#define RAILS_H
#include "probe.h"
struct rails_idle { uint8_t port; uint16_t out, high; };
extern const struct rails_idle rails_idle_set[];
extern const unsigned rails_idle_n;
int  rails_pwrs_on(void);           /* 1 = PWRS is on; 0 = refused (no watchdog / SCTXS not low), everything released again */
void rails_pwrs_off(void);
int  rails_pwrs_is_on(void);        /* reads the P7_15 output latch + direction */
#endif
