/* open705 bootloader - the routine firmware-main calls to CONFIRM that it started (docs/BOOTLOADER.md,
 * "firmware-main contract").
 *
 * The bootloader copies this code to RAM 0x20004100 before the hand-over and puts its address into
 * the service block at 0x20004000 (struct blsvc, fwm.c). It is self-contained and position
 * independent: one function, no calls, no data, constants only (the Makefile checks that the object
 * has no undefined symbol and no data section).
 *
 * What it does: clears ONE bit in the bootloader's state block (flash 0x0F8000 + attempt/32*4, bit
 * attempt%32) with one 4-byte page program - the same SPIBSC0 register sequences as main/bootloader/core/flash.c.
 * IRQ + FIQ are masked while it runs and the SPI flash is back in quad XIP read mode when it returns.
 * The caller must not execute from the flash window while it runs (firmware-main runs from RAM) and
 * must have the SPIBSC0 registers (0x3FEFA000) and the flash window (0x18000000) reachable.
 *
 * int confirm(void):  0 = confirmed now, 1 = was already confirmed, <0 = not confirmed
 *                     (-1 no service block, -2 this start was not counted, -3 flash did not answer, -4 read-back) */
#include <stdint.h>

#define R32(a)   (*(volatile uint32_t *)(a))
#define SB       0x3FEFA000u
#define CMNCR    R32(SB + 0x00)
#define SPBCR    R32(SB + 0x08)
#define DRCR     R32(SB + 0x0C)
#define DRCMR    R32(SB + 0x10)
#define DREAR    R32(SB + 0x14)
#define DRENR    R32(SB + 0x1C)
#define SMCR     R32(SB + 0x20)
#define SMCMR    R32(SB + 0x24)
#define SMADR    R32(SB + 0x28)
#define SMENR    R32(SB + 0x30)
#define SMRDR0   R32(SB + 0x38)
#define SMWDR0   R32(SB + 0x40)
#define CMNSR    R32(SB + 0x48)
#define DRDMCR   R32(SB + 0x58)
#define DRDRENR  R32(SB + 0x5C)

#define TEND()   do { uint32_t c_ = 2000000u; while (!(CMNSR & 1u) && c_--) { } } while (0)
#define RDSR(v)  do { SMCMR = 0x05u << 16; SMENR = 0x4000u; SMCR = 0x101u; TEND(); SMENR = 8u; SMCR = 5u; TEND(); (v) = SMRDR0 & 0xFFu; } while (0)

__attribute__((section(".blsvc"), used, noinline))
int blsvc_confirm(void)
{
    const volatile uint32_t *b = (const volatile uint32_t *)0x20004000u;
    uint32_t cpsr, att, addr, bit, sr, cap, got;
    int r = 0;

    if (b[0] != 0x3530374Fu || b[1] != 0x56534C42u) return -1;         /* "O705BLSV" */
    att = b[3];
    if (att >= 0x40000u) return -2;
    addr = 0x000F8000u + (att >> 5) * 4u;
    bit = 1u << (att & 31u);
    if (!(R32(0x18000000u + addr) & bit)) return 1;

    __asm__ volatile("mrs %0, cpsr\n\tcpsid aif" : "=r"(cpsr));
    /* XIP -> manual mode (stock loader 0x200041CC) */
    DRCR = DRCR | 0x01000000u;
    DRCR = DRCR | 0x200u;
    (void)DRCR;
    DRCR = 0;
    cap = 2000000u;
    do { (void)R32(0x18010000u); } while ((CMNSR & 1u) != 1u && cap--);
    DREAR = 1;
    CMNCR = 0x81FFF320u;
    SPBCR = (SPBCR & ~0xFF03u) | 0x200u;

    SMCMR = 0x06u << 16; SMENR = 0x4000u; SMCR = 1u; TEND();          /* WREN */
    cap = 1000u;
    do { RDSR(sr); } while (!(sr & 2u) && cap--);
    if (!(sr & 2u)) r = -3;
    if (!r) {                                                          /* page program, 4 bytes: only `bit` becomes 0 */
        SMCMR = 0x02u << 16; SMADR = addr; SMENR = 0x4700u; SMCR = 0x101u; TEND();
        SMENR = 0xFu; SMWDR0 = ~bit; SMCR = 3u; TEND();
        cap = 2000000u;
        do { RDSR(sr); } while ((sr & 1u) && cap--);
        if (sr & 1u) r = -3;
    }
    if (!r) {                                                          /* read the word back (03) */
        SMCMR = 0x03u << 16; SMADR = addr; SMENR = 0x4700u; SMCR = 0x101u; TEND();
        SMENR = 0xFu; SMCR = 5u; TEND();
        got = SMRDR0;
        if (got & bit) r = -4;
    }
    /* manual -> quad XIP (stock FUN_20068f50) + read-cache flush */
    CMNCR = CMNCR & 0x7F7F7FFCu;
    (void)CMNCR;
    DRCR = DRCR | 0x200u;
    SPBCR = (SPBCR & ~0xFF03u) | 0x100u;
    DRCR = (DRCR & 0xFFF0FEFEu) | 0x000F0101u;
    DRCMR = (DRCMR & ~0x00FF0000u) | 0x00EB0000u;
    DRENR = (DRENR & 0x0CCC200Fu) | 0x0202C700u;
    DREAR = DREAR & ~0x00FF0000u & ~7u;
    DRDMCR = (DRDMCR & ~0x00030007u) | 0x00020005u;
    DRDRENR = DRDRENR & ~0x111u;
    DRCR = DRCR | 0x200u;
    __asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr));
    return r;
}
