/* open705 diagnostic firmware - clock / timer cross-check and the watchdog in interval mode.
 * OSTM0 (free-running, P0) against MTU2 channel 2 (P0/64) against the PMU cycle counter (CPU clock).
 * Registers: RZ/A1H hardware manual as used by the QEMU machine's hwtest (t_ostm, t_mtu2, t_wdt). */
#include "diag.h"

#define STBCR3 0xFCFE0420u
#define STBCR5 0xFCFE0428u
#define OSTM0  0xFCFEC000u
#define MTU    0xFCFF0000u
uint32_t pmu_read(void);
extern uint32_t ccnt_state[3];
uint32_t ostm_now(void) { return REG32(OSTM0 + 0x04); }
void ostm_start(void)
{
    REG8(STBCR5) = REG8(STBCR5) & (uint8_t)~0x02u; (void)REG8(STBCR5);
    REG8(OSTM0 + 0x18) = 1;                 /* TT: stop (CTL is writable only while stopped) */
    REG8(OSTM0 + 0x20) = 2;                 /* free-running, no interrupt at start */
    REG8(OSTM0 + 0x14) = 1;                 /* TS */
}
void ostm_stop(void) { REG8(OSTM0 + 0x18) = 1; REG8(STBCR5) = REG8(STBCR5) | 0x02u; (void)REG8(STBCR5); }

int t_clock(struct tctx *c)
{
    uint32_t o0, o1, c0, c1, m = 0, ratio_cpu, ratio_mtu, cap = 20000000u;
    uint16_t last, now;
    uint8_t tstr;
    ostm_start();
    REG8(STBCR3) = REG8(STBCR3) & (uint8_t)~0x08u; (void)REG8(STBCR3);
    tstr = REG8(MTU + 0x280);
    REG8(MTU + 0x280) = tstr & (uint8_t)~0x04u;
    REG8(MTU + 0x000) = 0x03;               /* TCR_2: P0/64, no clear */
    REG8(MTU + 0x001) = 0x00;               /* TMDR_2: normal */
    REG16(MTU + 0x006) = 0;
    o0 = ostm_now(); c0 = pmu_read();
    REG8(MTU + 0x280) = (tstr & (uint8_t)~0x04u) | 0x04u;
    last = 0;
    while ((o1 = ostm_now()) - o0 < 640000u) {              /* 20 ms of P0 */
        now = REG16(MTU + 0x006);
        m += (uint16_t)(now - last); last = now;
        if (!cap--) break;                                  /* OSTM dead: counted bound */
    }
    c1 = pmu_read();
    now = REG16(MTU + 0x006); m += (uint16_t)(now - last);
    REG8(MTU + 0x280) = tstr & (uint8_t)~0x04u;
    ostm_stop();
    if (o1 - o0 < 640000u) return t_fail(c, "OSTM0 does not count (%u counts while 20 million loops ran)", o1 - o0);
    if (!m) return t_fail(c, "MTU2 channel 2 does not count (OSTM0 ok)");
    ratio_mtu = (o1 - o0) / (m ? m : 1);
    ratio_cpu = (uint32_t)(((uint64_t)(c1 - c0) * 100u) / (o1 - o0));
    if (ratio_mtu < 62 || ratio_mtu > 66) return t_fail(c, "OSTM0/MTU2 = %u, expected 64 (both from P0)", ratio_mtu);
    if (ccnt_state[2]) return t_fail(c, "OSTM1 does not count: time base fell back to the CPU counter (CPU/P0 = %u.%02u)", ratio_cpu / 100, ratio_cpu % 100);
    /* the CPU cycle counter is information only: 12.00 on the radio (384 / 32 MHz); emulators count it differently */
    return t_pass(c, "OSTM0/MTU2 = %u (64), time base OSTM1; CPU counter/P0 = %u.%02u (radio: 12.00), FRQCR %04x", ratio_mtu, ratio_cpu / 100, ratio_cpu % 100,
                  REG16(0xFCFE0010u));
}

/* watchdog as interval timer (WT/IT = 0: overflow sets IOVF, no reset), clock P0/256 -> 2.048 ms */
int t_wdt(struct tctx *c)
{
    uint32_t o0, dt = 0, cap;
    int n = 0;
    if (wdt_guard_on()) return t_skip(c, "watchdog is guarding PWRS right now");
    ostm_start();
    REG16(WDT_WTCSR) = 0xA51B;              /* stopped, interval mode, CKS = 3 */
    REG16(WDT_WTCNT) = 0x5A00;
    o0 = ostm_now();
    REG16(WDT_WTCSR) = 0xA53B;              /* TME */
    for (cap = 2000000; cap && n < 4; cap--) {
        if (REG8(WDT_WTCSR) & 0x80u) { n++; REG16(WDT_WTCSR) = 0xA53B; }       /* IOVF: clear, keep running */
        if (ostm_now() - o0 > 3200000u) break;                                  /* 100 ms bound */
    }
    dt = ostm_now() - o0;
    REG16(WDT_WTCSR) = 0xA51B;
    REG16(WDT_WTCSR) = 0xA55F;              /* back to the stopped stock setting */
    ostm_stop();
    if (n < 4) return t_fail(c, "only %d interval overflows in %u us (IOVF never set?)", n, dt / 32);
    dt /= 4;                                /* P0 counts per interval; nominal 65536 */
    /* CKS = 3: the radio counts P0/64 (491.5 us per overflow, measured 509 us on 2026-12-07); the QEMU model P0/256 (2048 us) */
    if (dt >= 14700 && dt <= 17500) return t_pass(c, "interval mode: 4 overflows, %u us each (492 nominal: P0/64), WRCSR %02x", dt / 32, REG8(WDT_WRCSR));
    if (dt < 52000 || dt > 79000) return t_fail(c, "interval %u us, expected 492 us (radio) or 2048 us (emulator model)", dt / 32);
    return t_pass(c, "interval mode: 4 overflows, %u us each (2048 = emulator model; the radio gives 492), WRCSR %02x", dt / 32, REG8(WDT_WRCSR));
}
