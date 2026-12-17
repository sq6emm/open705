/* open705 bootloader - raw-write policy for the debug monitor (memory pokes, gdb M/X packets).
 *
 * ALWAYS refused:
 *   0x18000000-0x1FFFFFFF  SPIBSC0/1 XIP windows (flash is written only by the flash commands)
 *   0x40000000-0x7FFFFFFF  the RZ/A1H mirror of 0x00000000-0x3FFFFFFF (XIP window at 0x58000000,
 *                          on-chip RAM at 0x60000000, SPIBSC registers at 0x7FEFA000). The stock
 *                          firmware never uses it; denied as a whole rather than block by block.
 * Refused unless the session is unlocked (`token` prints this session's token):
 *   0x3FEFA000-0x3FEFBFFF  SPIBSC0/1 control registers (flash mode, manual commands)
 *   0xFCFEE000-0xFCFEEFFF  RIIC0-3 (EEPROMs IC705/IC706 = calibration, RTC, MAX14656, BQ25703A)
 *   0xE8008800-0xE8008FFF  SCIF3 (sub-CPU STM32 link: SCTXD/SCRXD)
 *   0xE8010000-0xE80101FF  USB0 controller (the debug link itself)
 *   0xFCFE3000-0xFCFE7FFF  all port registers (PWRS P7_15, SCRES, RF/PA/charger control lines)
 *   0xFCFE0000-0xFCFE0FFF  CPG / WDT / standby control (clocks, module stop, reset)
 *   0xFCFF1800-0xFCFF18FF  deep-standby control
 *   0xE800C800-0xE800EFFF  RSPI0-4, 0x800 each: RSPI4 = 0xE800E800 (FPGA / IF-DSP / DV-DSP / WLAN flashes)
 *   0x20000000-0x200FFFFF  the bootloader itself, its stacks and the resident boot loader
 * Everything else (user RAM 0x20100000-0x209FFFFF, other peripherals) is writable. */
#include "svc.h"

uint32_t session_token;
static const struct { uint32_t lo, hi; } locked[] = {
    {0x3FEFA000u, 0x3FEFBFFFu}, {0xFCFEE000u, 0xFCFEEFFFu}, {0xE8008800u, 0xE8008FFFu},
    {0xE8010000u, 0xE80101FFu}, {0xFCFE3000u, 0xFCFE7FFFu}, {0xFCFE0000u, 0xFCFE0FFFu},
    {0xFCFF1800u, 0xFCFF18FFu}, {0xE800C800u, 0xE800EFFFu}, {0x20000000u, 0x200FFFFFu},
};

void sec_init(void)
{
    uint32_t x = ccnt_read() ^ 0x705A5A5Au;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    session_token = x ? x : 0x1u;
}

int sec_token_ok(const char *tok)
{
    char want[9];
    snprintf_(want, sizeof want, "%08x", session_token);
    if (!tok) return 0;
    for (int i = 0; i < 9; i++) {
        char c = tok[i];
        if (c >= 'A' && c <= 'F') c = (char)(c + 32);
        if (c != want[i]) return 0;
    }
    return 1;
}

int addr_write_allowed(uint32_t a, uint32_t n, int unlocked)
{
    uint32_t e;
    if (n == 0) return 1;
    e = a + n - 1;
    if (e < a) return 0;                                           /* wraps */
    if (a <= 0x1FFFFFFFu && e >= 0x18000000u) return 0;            /* XIP window: never */
    if (a <= 0x7FFFFFFFu && e >= 0x40000000u) return 0;            /* mirror of the low 1 GiB: never */
    for (unsigned i = 0; i < sizeof locked / sizeof locked[0]; i++)
        if (a <= locked[i].hi && e >= locked[i].lo) return unlocked ? 1 : 0;
    return 1;
}
