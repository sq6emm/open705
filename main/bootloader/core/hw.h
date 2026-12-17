/* open705 bootloader - RZ/A1H (R7S721001) register map subset used by the service image.
 * Every address here is either HW-proven by the A/B boot stage (emu/bootsel705_asm.py),
 * taken from the stock firmware (see docs/HW_FACTS.md) or from the IC-705 service manual. */
#ifndef HW_H
#define HW_H
#include <stdint.h>

#define REG8(a)  (*(volatile uint8_t  *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG32(a) (*(volatile uint32_t *)(a))

/* ---- GPIO (port n) ---- */
#define GPIO_P(n)     (0xFCFE3000u + 4u * (n))
#define GPIO_PSR(n)   (0xFCFE3100u + 4u * (n))
#define GPIO_PPR(n)   (0xFCFE3200u + 4u * (n))
#define GPIO_PM(n)    (0xFCFE3300u + 4u * (n))
#define GPIO_PMC(n)   (0xFCFE3400u + 4u * (n))
#define GPIO_PFC(n)   (0xFCFE3500u + 4u * (n))
#define GPIO_PFCE(n)  (0xFCFE3600u + 4u * (n))
#define GPIO_PFCAE(n) (0xFCFE3A00u + 4u * (n))
#define GPIO_PIBC(n)  (0xFCFE7000u + 4u * (n))
#define GPIO_PBDC(n)  (0xFCFE7100u + 4u * (n))
#define GPIO_PIPC(n)  (0xFCFE7200u + 4u * (n))

/* Board pins (IC-705 SM p85 MAIN UNIT 6/8, p78 DISPLAY UNIT, p87 MAIN UNIT 8/8) */
#define LED_PORT   10u          /* P10_3 = PWRDS -> Q81 -> DS81 "Power" LED (indicator only) */
#define LED_BIT    (1u << 3)
#define PWRK_PORT  8u           /* P8_7 = PWRK, S102 [POWER] to GND, low = pressed */
#define PWRK_BIT   (1u << 7)
#define UPWS_PORT  7u           /* P7_13 = UPWS: USB3R3V rail for hub IC1221 + codec (high = on) */
#define UPWS_BIT   (1u << 13)
#define SDPWS_PORT 11u          /* P11_3 = SDPWS: SD3R3V card rail (high = on) */
#define SDPWS_BIT  (1u << 3)
#define SDCD_BIT   (1u << 4)    /* P11_4 = SD_CD, low = card present (pull-up on SD3R3V) */
/* NEVER driven by SVC: P7_15 = PWRS (switched rails / RF / PA), SCRES (P10_7), SCTXS (P4_9).
 * Display side (main/bootloader/core/disp.c, pins and sources in main/probes/common/lcd.h + subcpu.h): LCD_PWS P8_15, LCD_ON P6_7,
 * pixel bus P6_8..15 / P10_8..15 / P11_12..15, sub-CPU link SCIF3 P5_2..4 + SCTRG P7_11 / SCACK P7_9. */

/* ---- CPG / WDT ---- */
#define WDT_WTCSR  0xFCFE0000u
#define WDT_WTCNT  0xFCFE0002u
#define WDT_WRCSR  0xFCFE0004u
#define CPG_STBCR(n_addr) (n_addr)
#define DSFR       0xFCFF1808u

/* ---- SPIBSC0 ---- */
#define SPIBSC     0x3FEFA000u
#define SB_CMNCR   (SPIBSC + 0x00)
#define SB_SSLDR   (SPIBSC + 0x04)
#define SB_SPBCR   (SPIBSC + 0x08)
#define SB_DRCR    (SPIBSC + 0x0C)
#define SB_DRCMR   (SPIBSC + 0x10)
#define SB_DREAR   (SPIBSC + 0x14)
#define SB_DROPR   (SPIBSC + 0x18)
#define SB_DRENR   (SPIBSC + 0x1C)
#define SB_SMCR    (SPIBSC + 0x20)
#define SB_SMCMR   (SPIBSC + 0x24)
#define SB_SMADR   (SPIBSC + 0x28)
#define SB_SMOPR   (SPIBSC + 0x2C)
#define SB_SMENR   (SPIBSC + 0x30)
#define SB_SMRDR0  (SPIBSC + 0x38)
#define SB_SMWDR0  (SPIBSC + 0x40)
#define SB_CMNSR   (SPIBSC + 0x48)
#define SB_DRDMCR  (SPIBSC + 0x58)
#define SB_DRDRENR (SPIBSC + 0x5C)

#define XIP_BASE   0x18000000u
#define FLASH_SIZE 0x01000000u

/* ---- memory map of the SVC image (see link.ld / docs/RAM_MAP.md) ---- */
#define RAM_BASE   0x20000000u
#define RAM_END    0x20A00000u
#define USER_BASE  0x20100000u      /* free for uploaded code / gdb programs / staging */
#define USER_END   0x209F0000u
#define USER_STACK 0x20A00000u      /* debuggee stack grows down from the top of on-chip RAM */

#endif
