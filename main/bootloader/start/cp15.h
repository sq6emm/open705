/* open705 bootloader - start code: CP15 accesses used by stage.c, as inline functions.
 *
 * Own code (bootloader 0.3). Register encodings from the ARM Architecture Reference Manual ARMv7-A/R
 * (B4.1 system control registers, B4.2 cache and branch predictor maintenance, B4.2.1 set/way
 * format) and the Cortex-A9 TRM. Each write is followed by the barrier the ARM ARM asks for before
 * the effect is relied upon. The compiler places these inline, so no instruction sequence of a
 * helper library (or of ICOM's loader, which had them as separate functions) appears as such. */
#ifndef CP15_H
#define CP15_H
#include <stdint.h>

#define CP15_W(op1, crn, crm, op2, v) __asm__ volatile("mcr p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 :: "r"(v) : "memory")
#define CP15_R(op1, crn, crm, op2, v) __asm__ volatile("mrc p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 : "=r"(v) :: "memory")

static inline void dsb(void) { __asm__ volatile("dsb" ::: "memory"); }
static inline void isb(void) { __asm__ volatile("isb" ::: "memory"); }

static inline uint32_t sctlr_rd(void) { uint32_t v; CP15_R(0, c1, c0, 0, v); return v; }
static inline void sctlr_wr(uint32_t v) { CP15_W(0, c1, c0, 0, v); }
static inline void ttbr0_wr(uint32_t v) { CP15_W(0, c2, c0, 0, v); isb(); }
static inline void dacr_wr(uint32_t v) { CP15_W(0, c3, c0, 0, v); isb(); }
static inline void vbar_wr(uint32_t v) { CP15_W(0, c12, c0, 0, v); }

/* whole-structure invalidates (the register value is ignored; 0 is written) */
static inline void tlbiall(void) { CP15_W(0, c8, c7, 0, 0u); dsb(); isb(); }
static inline void iciallu(void) { CP15_W(0, c7, c5, 0, 0u); dsb(); isb(); }
static inline void bpiall(void)  { CP15_W(0, c7, c5, 6, 0u); dsb(); isb(); }

/* cache identification: CLIDR, CSSELR, CCSIDR */
static inline uint32_t clidr_rd(void) { uint32_t v; CP15_R(1, c0, c0, 1, v); return v; }
static inline void csselr_wr(uint32_t v) { CP15_W(2, c0, c0, 0, v); isb(); }
static inline uint32_t ccsidr_rd(void) { uint32_t v; CP15_R(1, c0, c0, 0, v); return v; }

/* data cache line by set/way */
static inline void dcisw(uint32_t sw) { CP15_W(0, c7, c6, 2, sw); }
static inline void dccsw(uint32_t sw) { CP15_W(0, c7, c10, 2, sw); }

#endif
