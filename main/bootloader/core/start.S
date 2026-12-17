/* open705 bootloader - reset code, exception entry, setjmp/longjmp, cycle counter.
 * Entry state (the bootloader's start code main/bootloader/start/stage.c; the same as ICOM's loader 0x20004840 tail):
 * ARM state, SVC mode, IRQ/FIQ masked, MMU + D/I caches + branch prediction OFF, VBAR = 0x20005000,
 * SPIBSC0 in quad XIP read mode, SP = boot loader stack (replaced here at once). */
    .syntax unified
    .arm
    .section .vectors, "ax"
    .global _start
_start:
    ldr pc, [pc, #0x18]         /* 8 x e59ff018: byte-identical to the stock image vectors */
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    .word reset_h, undef_h, svc_h, pabt_h, dabt_h, rsvd_h, irq_h, fiq_h      /* +0x20 */
    /* +0x40: 16-byte model key + 16-byte "SX4075 Vx.xx-Xxx" tag. The stock SD updater LZSS-decodes
     * the first 0x80 bytes of the main image and refuses the file unless these match the radio
     * (stock FUN_2006c... pre-flight -> FUN_2002f2f0 / FUN_20078004). Extracted from the official
     * .dat at build time (build/icom_hdr.bin), never stored in this repository. */
    .global icom_id
icom_id:
    .incbin "icom_hdr.bin"
    /* +0x60: descriptor (fixed offsets, used by tools and uploaded code) */
    .ascii "O705BL\0\0"         /* +0x60 magic */
    .word  BL_VERSION_WORD      /* +0x68 */
    .word  0                    /* +0x6c reserved */
    .word  __image_end          /* +0x70 */
    .word  0, 0, 0              /* +0x74 reserved */

    .text
reset_h:
    cpsid aif, #0x13
    mov   r4, r0                        /* hand-over registers of the start code: r0 = 0x4F373035, */
    mov   r5, r1                        /* r1 = the header in flash block 0; kept for svc_main */
    ldr   r0, =_start
    mcr   p15, #0, r0, c12, c0, #0      /* VBAR */
    mrc   p15, #0, r0, c1, c0, #0
    bic   r0, r0, #0x2000               /* V = 0: vectors at VBAR */
    bic   r0, r0, #0x5                  /* MMU, D-cache stay off */
    mcr   p15, #0, r0, c1, c0, #0
    isb
    cps   #0x17
    ldr   sp, =__stack_abt
    cps   #0x1b
    ldr   sp, =__stack_und
    cps   #0x12
    ldr   sp, =__stack_irq
    cps   #0x11
    ldr   sp, =__stack_fiq
    cps   #0x1f
    ldr   sp, =USER_STACK_TOP
    cps   #0x13
    ldr   sp, =__stack_svc
    ldr   r0, =__bss_start
    ldr   r1, =__bss_end
    mov   r2, #0
1:  cmp   r0, r1
    strlo r2, [r0], #4
    blo   1b
    ldr   r0, =boot_arg
    str   r4, [r0]
    str   r5, [r0, #4]
    /* I-cache + branch prediction only (no MMU, no D-cache in v1) */
    mov   r0, #0
    mcr   p15, #0, r0, c7, c5, #0       /* ICIALLU */
    mcr   p15, #0, r0, c7, c5, #6       /* BPIALL */
    isb
    mrc   p15, #0, r0, c1, c0, #0
    orr   r0, r0, #0x1800               /* I + Z */
    mcr   p15, #0, r0, c1, c0, #0
    isb
    /* PMU cycle counter: enable, divider off, count always (same setup as the boot stage) */
    mrc   p15, #0, r0, c9, c12, #0
    bic   r0, r0, #0x28
    orr   r0, r0, #1
    mcr   p15, #0, r0, c9, c12, #0
    mov   r0, #0x80000000
    mcr   p15, #0, r0, c9, c12, #1
    isb
    bl    svc_main
    b     .

    .equ USER_STACK_TOP, 0x20A00000

/* void fwm_jump(uint32_t entry, uint32_t r1): the hand-over to firmware-main (fwm.c, docs/BOOTLOADER.md).
 * ARM state, SVC mode, IRQ + FIQ + async aborts masked, MMU + D-cache + I-cache + branch prediction
 * off (caches invalidated), sp = top of the on-chip RAM, r0 = 0, r1 = service block, r2 = r3 = 0,
 * lr = plat_reset_now (a firmware-main that returns causes a reset). */
    .global fwm_jump
fwm_jump:
    cpsid aif, #0x13
    mov   r4, r0
    mov   r5, r1
    mrc   p15, #0, r0, c1, c0, #0
    bic   r0, r0, #0x1800               /* I, Z off */
    bic   r0, r0, #0x5                  /* M, C are off already */
    mcr   p15, #0, r0, c1, c0, #0
    isb
    mov   r0, #0
    mcr   p15, #0, r0, c7, c5, #0       /* ICIALLU */
    mcr   p15, #0, r0, c7, c5, #6       /* BPIALL */
    dsb
    isb
    ldr   sp, =USER_STACK_TOP
    ldr   lr, =plat_reset_now
    mov   r0, #0
    mov   r1, r5
    mov   r2, #0
    mov   r3, #0
    bx    r4
    .ltorg

    .global ccnt_read, ccnt_ret
ccnt_read:
    mrc   p15, #0, r0, c9, c13, #0
ccnt_ret:
    bx    lr

    .global icache_flush
icache_flush:
    mov   r0, #0
    mcr   p15, #0, r0, c7, c5, #0
    mcr   p15, #0, r0, c7, c5, #6
    dsb
    isb
    bx    lr

    .global read_dfsr, read_dfar, read_ifsr, read_ifar
read_dfsr: mrc p15, #0, r0, c5, c0, #0
    bx lr
read_dfar: mrc p15, #0, r0, c6, c0, #0
    bx lr
read_ifsr: mrc p15, #0, r0, c5, c0, #1
    bx lr
read_ifar: mrc p15, #0, r0, c6, c0, #2
    bx lr

/* ---------------- exceptions ----------------
 * All registers of the interrupted context go to the single static frame exc_regs
 * (r0-r12, sp, lr, pc, cpsr = 17 words), then fault_c(&exc_regs, kind) decides. */
    .macro EXC name, kind, adj_arm, adj_thumb, stack
\name:
    ldr   sp, =\stack
    stmfd sp!, {r0, r1}
    mrs   r1, spsr
    tst   r1, #0x20
    subeq lr, lr, #\adj_arm
    subne lr, lr, #\adj_thumb
    mov   r0, #\kind
    b     exc_common
    .endm

    EXC undef_h, 1, 4, 2, __stack_und
    EXC svc_h,   2, 4, 2, __stack_svc_exc
    EXC pabt_h,  3, 4, 4, __stack_abt
    EXC dabt_h,  4, 8, 8, __stack_abt
    EXC rsvd_h,  5, 4, 4, __stack_abt
    EXC irq_h,   6, 4, 4, __stack_irq
    EXC fiq_h,   7, 4, 4, __stack_fiq

exc_common:
    stmfd sp!, {r0}                     /* kind */
    ldr   r0, =exc_regs
    str   lr, [r0, #60]
    str   r1, [r0, #64]
    add   r1, r0, #8
    stmia r1, {r2-r12}
    ldmfd sp!, {r4}                     /* kind */
    ldmfd sp!, {r2, r3}                 /* original r0, r1 */
    str   r2, [r0, #0]
    str   r3, [r0, #4]
    ldr   r1, [r0, #64]
    and   r2, r1, #0x1f
    cmp   r2, #0x10
    moveq r2, #0x1f
    mrs   r3, cpsr
    and   r5, r3, #0x1f
    cmp   r5, r2
    beq   1f                            /* fault inside the same mode: banked sp/lr are gone */
    bic   r5, r3, #0x1f
    orr   r5, r5, r2
    msr   cpsr_c, r5
    mov   r6, sp
    mov   r7, lr
    msr   cpsr_c, r3
    str   r6, [r0, #52]
    str   r7, [r0, #56]
1:  mov   r1, r4
    bl    fault_c
    /* fall through: resume the (possibly modified) frame */
    .global exc_resume
exc_resume:
    ldr   r0, =exc_regs
    ldr   r1, [r0, #64]
    msr   spsr_cxsf, r1
    and   r2, r1, #0x1f
    cmp   r2, #0x10
    moveq r2, #0x1f
    mrs   r3, cpsr
    and   r5, r3, #0x1f
    cmp   r5, r2
    beq   1f
    bic   r5, r3, #0x1f
    orr   r5, r5, r2
    ldr   r6, [r0, #52]
    ldr   r7, [r0, #56]
    msr   cpsr_c, r5
    mov   sp, r6
    mov   lr, r7
    msr   cpsr_c, r3
1:  ldr   lr, [r0, #60]
    ldmia r0, {r0-r12}
    movs  pc, lr

/* the SVC exception (return trampoline of uploaded code) arrives on the monitor's own SVC stack
 * while the monitor's frames are still live below the setjmp point -> use a separate small stack */
    .section .bss
    .balign 8
    .space 1024
__stack_svc_exc:
    .text

    .global user_return
user_return:                            /* uploaded code returns here (lr) -> back to the monitor */
    svc   #0x705

/* int svc_setjmp(uint32_t jb[12]); void svc_longjmp(uint32_t jb[12], int v) - also switches mode */
    .global svc_setjmp, svc_longjmp
svc_setjmp:
    mrs   r1, cpsr
    stmia r0, {r1, r4-r11, sp, lr}
    mov   r0, #0
    bx    lr
svc_longjmp:
    ldr   r2, [r0]
    msr   cpsr_c, r2
    ldmia r0, {r2, r4-r11, sp, lr}
    movs  r0, r1
    moveq r0, #1
    bx    lr
    .ltorg
