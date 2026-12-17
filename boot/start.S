/* open705 bootloader - start code, part executed in place from flash offset 0.
 *
 * The hardware writes below are the ones ICOM's stage makes in its reset handler (RE data from
 * inputs/bootstrap_stock.bin 0x1800008C..0x1800010C: same registers, values, order, access widths,
 * same 32-bit read-back after each write) - see docs/BOOTLOADER.md. The code is our own
 * (bootloader 0.3): the five clock / system writes come from a table walked by one loop, SCTLR is
 * changed with one mask. Nothing is added. */
#include "blhdr.h"
    .syntax unified
    .arm
    .section .vectors, "ax"
    .global _start
_start:                             /* ldr pc, [pc, #0x18] x 8: the form `blupdate` and the installer check */
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    .word reset, park, park, park, park, park, park, park

    .section .xip, "ax"
/* reset-time writes: { register, value, width in bytes }, each followed by a 32-bit read of the register */
init_tab:
    .word 0x3FFFFF80, 0x0001, 4     /* 0x1800008C */
    .word 0xFCFE0010, 0x7035, 2     /* 0x1800009C: FRQCR */
    .word 0xFCFE0014, 0x0001, 2     /* 0x180000AC: FRQCR2 */
    .word 0xFCFE0408, 0x000F, 1     /* 0x180000BC: SYSCR3 */
    .word 0xFCFF1800, 0x0002, 1     /* 0x180000CC */
init_end:

reset:
    adr   r8, init_tab
    adr   r9, init_end
2:  ldmia r8!, {r4, r5, r6}
    cmp   r6, #4
    streq r5, [r4]
    cmp   r6, #2
    strheq r5, [r4]
    cmp   r6, #1
    strbeq r5, [r4]
    ldr   r7, [r4]                  /* read back */
    cmp   r8, r9
    bne   2b
    mrc   p15, #0, r10, c1, c0, #0  /* 0x180000DC: SCTLR: V (13), I (12), Z (11), C (2), M (0) off */
    ldr   r11, =0x00003805
    bic   r10, r10, r11
    mcr   p15, #0, r10, c1, c0, #0
    ldr   r10, =_start              /* 0x1800003C: VBAR = start of this code */
    mcr   p15, #0, r10, c12, c0, #0
    ldr   sp, =BL_STACK_TOP         /* 0x18000100 */
    ldr   r4, =__stage_start        /* 0x1800004C: RAM part to its RAM address, word by word */
    ldr   r5, =__stage_end
    ldr   r6, =__stage_load
3:  cmp   r4, r5
    ldrcc r7, [r6], #4
    strcc r7, [r4], #4
    bcc   3b
    ldr   pc, =stage_entry          /* 0x18000144 */
park:                               /* every other exception: stay here (as ICOM's stage does) */
    b     park
    .ltorg
