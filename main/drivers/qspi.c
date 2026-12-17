/* open705 diagnostic firmware - SPIBSC0 / IS25LP128F, READ-ONLY. The mode switch and the two frame
 * helpers are copies from main/bootloader/core/flash.c (enter_manual, leave_manual, rd_bytes); the programming half
 * of that file is deliberately NOT part of this image: the only flash commands that exist here are
 * 9F (RDID) and 05 (RDSR). */
#include "diag.h"

static int in_manual;
static int wait_tend(void)
{
    uint32_t t0 = ccnt_read(), cap = 2000000;
    while (!(REG32(SB_CMNSR) & 1)) {
        if (ccnt_read() - t0 > CPU_HZ / 10 || !cap--) return -1;
    }
    return 0;
}
static void enter_manual(void)
{
    uint32_t v, cap = 2000000;
    v = REG32(SB_DRCR); REG32(SB_DRCR) = (v & ~0x01000000u) | 0x01000000u;
    v = REG32(SB_DRCR); REG32(SB_DRCR) = (v & ~0x200u) | 0x200u;
    (void)REG32(SB_DRCR);
    REG32(SB_DRCR) = 0;
    do { (void)REG32(XIP_BASE + 0x10000u); } while ((REG32(SB_CMNSR) & 1) != 1 && cap--);
    REG32(SB_DREAR) = 1;
    REG32(SB_CMNCR) = 0x81FFF320u;
    REG32(SB_SPBCR) = (REG32(SB_SPBCR) & ~0xFF03u) | 0x200u;
    in_manual = 1;
}
static void leave_manual(void)
{
    REG32(SB_CMNCR) = REG32(SB_CMNCR) & 0x7F7F7FFCu;
    (void)REG32(SB_CMNCR);
    REG32(SB_DRCR) = (REG32(SB_DRCR) & ~0x200u) | 0x200u;
    REG32(SB_SPBCR) = (REG32(SB_SPBCR) & ~0xFF03u) | 0x100u;
    REG32(SB_DRCR) = (REG32(SB_DRCR) & 0xFFF0FEFEu) | 0x000F0101u;
    REG32(SB_DRCMR) = (REG32(SB_DRCMR) & ~0x00FF0000u) | 0x00EB0000u;
    REG32(SB_DRENR) = (REG32(SB_DRENR) & 0x0CCC200Fu) | 0x0202C700u;
    REG32(SB_DREAR) = REG32(SB_DREAR) & ~0x00FF0000u & ~7u;
    REG32(SB_DRDMCR) = (REG32(SB_DRDMCR) & ~0x00030007u) | 0x00020005u;
    REG32(SB_DRDRENR) = REG32(SB_DRDRENR) & ~0x111u;
    REG32(SB_DRCR) = REG32(SB_DRCR) | 0x200u;
    in_manual = 0;
}
void qspi_force_xip(void) { if (in_manual) leave_manual(); }

static int rd_bytes(uint32_t cmd, uint8_t *out, int n)
{
    REG32(SB_SMCMR) = cmd << 16; REG32(SB_SMENR) = 0x4000; REG32(SB_SMCR) = 0x101;
    if (wait_tend()) return -1;
    for (int i = 0; i < n; i++) {
        REG32(SB_SMENR) = 8; REG32(SB_SMCR) = (i == n - 1) ? 5 : 0x105;
        if (wait_tend()) return -1;
        out[i] = (uint8_t)REG32(SB_SMRDR0);
    }
    return 0;
}

int qspi_probe(uint32_t *id, uint32_t *sr)
{
    uint8_t b[3], s = 0; int r;
    enter_manual();
    r = rd_bytes(0x9F, b, 3);
    if (!r) r = rd_bytes(0x05, &s, 1);
    leave_manual();
    *id = (uint32_t)b[0] << 16 | (uint32_t)b[1] << 8 | b[2];
    *sr = s;
    return r;
}
