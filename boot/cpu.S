/* open705 bootloader - start code, RAM part: the few pieces that cannot be written in C.
 *
 * Bootloader 0.3: no ICOM instruction sequences any more. The set/way cache loop, the POWER-key poll
 * and the CP15 helpers of 0.2 (byte-identical to ICOM's loader) are gone; they are now own C code in
 * stage.c / cp15.h (docs/BOOTLOADER.md "Start code: own code only"). What is left here is ours:
 * the entry, the hand-over and the PMU cycle counter of the "damaged image" LED signal. */
#include "blhdr.h"
    .syntax unified
    .arm
    .section .stage.entry, "ax"
    .global stage_entry
stage_entry:
    bl    stage_main                /* never returns */
1:  b     1b

    .text
/* Leave for the body: our stack top, r0 = BL_HANDOFF, r1 = address of struct blhdr (both set by the
 * caller), branch to the body's first instruction. */
    .global jump_body
jump_body:
    ldr   r3, =BL_LOAD
    ldr   sp, =BL_STACK_TOP
    bx    r3

/* PMU cycle counter - used ONLY by the "damaged image" LED signal (never on the way to the body).
 * Same setup as the A/B boot stage's pmu_init (emu/bootsel705_asm.py, hardware-proven). */
    .global pmu_init, ccnt, ccnt_ret
pmu_init:
    mrc   p15, #0, r0, c9, c12, #0
    bic   r0, r0, #0x28
    orr   r0, r0, #1
    mcr   p15, #0, r0, c9, c12, #0
    mov   r0, #0x80000000
    mcr   p15, #0, r0, c9, c12, #1
    isb
    bx    lr
ccnt:
    mrc   p15, #0, r0, c9, c13, #0
ccnt_ret:
    bx    lr
    .ltorg
