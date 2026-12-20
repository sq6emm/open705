/* open705 product firmware - MMU flat map + L1 D-cache for the decoders (docs/M3_PLAN.md blocker 2, WP1).
 *
 * One flat 4096 x 1 MiB section table (VA = PA), enabled ONCE after confirm() has returned (main.c loop_pass), never before:
 * a start that dies in this step still counts as confirmed, but the bootloader's contract (nothing cached, 0x20000000-0x20004FFF
 * untouched before confirm) holds. L2 (PL310) stays off.
 *   0x200         module arena 0x20010000-0x200FFFFF   normal write-back write-allocate (20261219, rtcore/mod.c)
 *   0x201, 0x202  IMAGE (code, rodata, data)          normal write-back write-allocate (0x85C06, the bootloader's RAM attribute)
 *   0x207, 0x208  digi arena (libdigi .bss + decoders) normal write-back write-allocate
 *   0x205 (4 KiB pages)  the UI's .fastbss 0x20560000.. and .fastfb 0x205C0000.. (link.ld) write-back, the rest strongly ordered (20261220v17)
 *   0x209 (4 KiB pages)  the LCD back buffer 0x20940000-0x2097FFFF (20261219v14) and the stacks 0x209F0000-0x209FFFFF (20261220v17)
 *                        write-back; the front buffer, the no-init crumbs (0x209E0000) and the rest strongly ordered
 *   0x203, 0x204  BSS                                 normal write-back (20261220v18; the page tables live in .rings)
 *   everything else                                  strongly ordered (as with the MMU off): the API / IQ rings (DMA),
 *                                                    the LCD front buffer, the no-init crumbs, peripherals, the SPI flash window
 * Strongly ordered is mapped WITHOUT XN (0xC02): nothing executes there on the radio, but the emulator's call stubs live at
 * 0x209E0000. Nothing DMA-reads or -writes the two cached ranges (fw has no DMA into IMAGE; the IQ DMA writes the RING range).
 * Build switch MMU=0 (main/firmware/Makefile -DMMU_ENABLE=0): never enabled - the M2 behaviour. Console / tests: mmu_on(), mmu_sctlr. */
#include "rt.h"

#ifndef MMU_ENABLE
#define MMU_ENABLE 1
#endif
#define SEC_SO 0x00000C02u                  /* section, AP = 11, TEX 000 C 0 B 0 = strongly ordered */
#define SEC_WB 0x00085C06u                  /* section, AP = 11, TEX 101 C 0 B 1 = normal WB-WA inner + outer (main/bootloader/start/stage.c secs[]) */

static uint32_t mmu_tt[4096] __attribute__((aligned(16384), section(".rings")));   /* (20261220v18: in .rings - strongly ordered for the non-cacheable table walks, now that .bss is cached; filled whole by table_fill) */
static int mmu_enabled;
uint32_t mmu_sctlr, mmu_enable_us;          /* SCTLR after the switch, cycles of the switch / 384 (tests, console) */

#define MRC(op1, crn, crm, op2, v) __asm__ volatile("mrc p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 : "=r"(v))
#define MCR(op1, crn, crm, op2, v) __asm__ volatile("mcr p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 :: "r"(v) : "memory")
#define DSB() __asm__ volatile("dsb" ::: "memory")
#define ISB() __asm__ volatile("isb" ::: "memory")

/* invalidate every data / unified cache level up to the Level of Coherency by set / way (ARM ARM B4.2.1; the same procedure
 * as main/bootloader/start/stage.c, written again here): the A9's L1 D-cache content is UNKNOWN until invalidated */
static void dcache_invalidate_all(void)
{
    uint32_t clidr, loc;
    MRC(1, c0, c0, 1, clidr);
    loc = (clidr >> 24) & 7u;
    for (uint32_t lv = 0; lv < loc; lv++) {
        uint32_t ccsidr, ctype = (clidr >> (3u * lv)) & 7u, l, ways, sets, a;
        if (ctype < 2u) continue;
        MCR(2, c0, c0, 0, lv << 1); ISB();
        MRC(1, c0, c0, 0, ccsidr);
        l = (ccsidr & 7u) + 4u; ways = (ccsidr >> 3) & 0x3FFu; sets = (ccsidr >> 13) & 0x7FFFu;
        a = ways ? (uint32_t)__builtin_clz(ways) : 0u;
        for (int32_t s = (int32_t)sets; s >= 0; s--)
            for (int32_t w = (int32_t)ways; w >= 0; w--)
                MCR(0, c7, c6, 2, ((uint32_t)w << a) | ((uint32_t)s << l) | (lv << 1));       /* DCISW */
    }
    DSB();
}

/* 20261219v14: the MiB 0x209 in 4 KiB pages (a coarse table): the application's LCD BACK buffer (O705_LCD_BACK 0x20940000-0x2097FFFF)
 * normal write-back - only the CPU touches it (the app's gfx_present writes it, rtcore.c h_lcd_flip copies it to the front buffer); the
 * rest of the MiB strongly ordered as before (the FRONT buffer 0x20900000, which the VDC5 scans; the no-init crumbs; the stacks).
 * Radio v57: every present wrote 130 rows to strongly ordered RAM and h_lcd_flip read them back from it (5.9 ms a 3D panel). */
#define PG_SO 0x00000032u                   /* small page, AP = 11, TEX 000 C 0 B 0 = strongly ordered */
#define PG_WB 0x00000176u                   /* small page, AP = 11, TEX 101 C 0 B 1 = normal WB-WA (as SEC_WB) */
static uint32_t mmu_l2_209[256] __attribute__((aligned(1024), section(".rings")));   /* (as mmu_tt) */
static uint32_t mmu_l2_205[256] __attribute__((aligned(1024), section(".rings")));   /* 20261220v17: the MiB 0x205 in 4 KiB pages (as mmu_tt) */
extern uint8_t __fastbss_start[], __fastbss_end[], __fastfb_start[], __fastfb_end[];
static void table_fill(void)
{
    for (uint32_t i = 0; i < 4096u; i++) mmu_tt[i] = (i << 20) | SEC_SO;
    for (uint32_t p = 0; p < 256u; p++) {
        uint32_t a = 0x20900000u + (p << 12);
        mmu_l2_209[p] = a | ((a >= O705_LCD_BACK && a < O705_LCD_BACK + 0x40000u) || a >= 0x209F0000u ? PG_WB : PG_SO);   /* (20261220v17: + the stacks 0x209F0000-0x209FFFFF: no DMA uses a stack buffer - the only DMA is the IQ / TX-audio rings) */
    }
    mmu_tt[0x209u] = (uint32_t)mmu_l2_209 | 0x1u;                  /* coarse page table, domain 0 */
    for (uint32_t p = 0; p < 256u; p++) {                           /* 20261220v17: the MiB 0x205 - the UI's .fastbss / .fastfb (link.ld) write-back,
                                                                     * the rings (and their DMA buffers), the TX / RX audio and the rest strongly ordered */
        uint32_t a = 0x20500000u + (p << 12);
        int fast = (a >= ((uint32_t)__fastbss_start & ~0xFFFu) && a < (uint32_t)__fastbss_end) || (a >= ((uint32_t)__fastfb_start & ~0xFFFu) && a < (uint32_t)__fastfb_end);
        mmu_l2_205[p] = a | (fast ? PG_WB : PG_SO);
    }
    mmu_tt[0x205u] = (uint32_t)mmu_l2_205 | 0x1u;
    mmu_tt[0x200u] = (0x200u << 20) | SEC_WB;                     /* 20261219: the module arena 0x20010000-0x200FFFFF (rtcore/mod.c; the bootloader page below it is not used after confirm) */
    for (uint32_t i = 0x201u; i <= 0x202u; i++) mmu_tt[i] = (i << 20) | SEC_WB;
    for (uint32_t i = 0x207u; i <= 0x208u; i++) mmu_tt[i] = (i << 20) | SEC_WB;
    for (uint32_t i = 0x203u; i <= 0x204u; i++) mmu_tt[i] = (i << 20) | SEC_WB;   /* 20261220v18: .bss write-back (nothing in it is a DMA buffer: the DMA
                                                                     * buffers are in .rings and the IQ area; the page tables moved to .rings) */
}

void mmu_after_confirm(void)
{
    uint32_t cpsr, v, c0;
    if (!MMU_ENABLE || mmu_enabled || !boot_confirmed()) return;
    mmu_enabled = 1;
    c0 = ccnt_read();
    table_fill();
    __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr)); __asm__ volatile("cpsid if" ::: "memory");     /* (the 1 kHz tick) */
    DSB();
    dcache_invalidate_all();
    v = 0; MCR(0, c8, c7, 0, v);            /* TLBIALL */
    MCR(0, c7, c5, 0, v);                   /* ICIALLU */
    MCR(0, c7, c5, 6, v);                   /* BPIALL */
    DSB(); ISB();
    MCR(0, c2, c0, 2, v);                   /* TTBCR = 0: TTBR0 only, 16 KiB table */
    v = (uint32_t)mmu_tt; MCR(0, c2, c0, 0, v);     /* TTBR0: non-cacheable walks */
    v = 1; MCR(0, c3, c0, 0, v);            /* DACR: domain 0 client (the AP bits apply) */
    ISB();
    MRC(0, c1, c0, 0, v);
    v |= 0x1u | 0x4u | 0x800u | 0x1000u;    /* M, C (+ Z, I already on) */
    MCR(0, c1, c0, 0, v);
    ISB();
    MRC(0, c1, c0, 0, mmu_sctlr);
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
    mmu_enable_us = (ccnt_read() - c0) / (CPU_HZ / 1000000u);
    log_printf("mmu: flat map on, D-cache on (IMAGE 0x201-0x202 + BSS 0x203-0x204 + arena 0x207-0x208 + the UI buffers (0x205 pages) + LCD back buffer + stacks write-back, the rest strongly ordered), SCTLR %08x, %u us",
               mmu_sctlr, mmu_enable_us);
}
int mmu_on(void) { return mmu_enabled; }
/* 20261219 (rtcore/mod.c): code written by the CPU becomes executable - D-cache clean to the point of unification, I-cache +
 * branch predictor invalidated (also right with the MMU / D-cache off: the I-cache is on from start.S) */
void mmu_sync_code(uint32_t a, uint32_t n)
{
    for (uint32_t p = a & ~31u; p < a + n; p += 32u) MCR(0, c7, c11, 1, p);       /* DCCMVAU */
    DSB();
    MCR(0, c7, c5, 0, 0u);                  /* ICIALLU */
    MCR(0, c7, c5, 6, 0u);                  /* BPIALL */
    DSB(); ISB();
}
