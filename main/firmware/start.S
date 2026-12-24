/* open705 product firmware (firmware-main, main/firmware/) - entry, vectors, exception entry, setjmp/longjmp, time base.
 * Started from main/diag/start.S (itself the main/bootloader/core/start.S exception mechanism); differences: magic "O705MAIN",
 * entry function fw_entry(r0). Same register sequence otherwise (I-cache + branch prediction on, PMU counter on).
 * Boot sequence step 1 of docs/PRODUCT_FW_PLAN.md 4.1: stacks, vectors, bss, IRQ/FIQ off. The MMU flat map with
 * the image cached comes with M1/M3 (MEMORY_PLAN 4); in M0 the MMU and the D-cache stay off, as in diag.
 *
 * Entry (hand-over contract of the open bootloader, docs/BOOTLOADER.md "State at the hand-over"):
 * ARM state, SVC mode, IRQ+FIQ masked, MMU + caches off, r0 = 0, r1 = 0x20004000 (service block),
 * sp = 0x20A00000 (not used: every stack is set here before the first push).
 * Nothing in 0x20000000-0x20004FFF is written by this file: bss and stacks lie above 0x20300000. */
    .syntax unified
    .arm
    .section .head, "ax"
    .global _start
_start:
    b     reset_h                       /* +0x00: entry = load address */
    .ascii "O705MAIN"                   /* +0x04 */
    .word  __image_end                  /* +0x0C */
    .word  __bss_end                    /* +0x10 */
    .word  0, 0, 0                      /* -> vectors at +0x20 (VBAR needs 32-byte alignment) */
    .global vectors
vectors:
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
    ldr pc, [pc, #0x18]
#if TX_BUILD
    .word reset_h, undef_h, svc_h, pabt_h, dabt_h, rsvd_h, irq_entry, fiq_h
#else
    .word reset_h, undef_h, svc_h, pabt_h, dabt_h, rsvd_h, irq_h, fiq_h
#endif

    .text
reset_h:
    cpsid aif, #0x13
    mov   r8, r0                        /* boot flags */
    mov   r9, r1                        /* bootloader service block (or anything, from `go`) */
    adr   r4, _start_ref                /* refuse to run anywhere but the link address */
    ldr   r5, =_start_ref
    cmp   r4, r5
1:  bne   1b
    ldr   r0, =vectors
    mcr   p15, #0, r0, c12, c0, #0      /* VBAR */
    mrc   p15, #0, r0, c1, c0, #0
    bic   r0, r0, #0x2000               /* V = 0 */
    bic   r0, r0, #0x5                  /* MMU, D-cache off */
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
    ldr   sp, =__stack_sys
    cps   #0x13
    ldr   sp, =__stack_svc
    ldr   r0, =__bss_start
    ldr   r1, =__bss_end
    mov   r2, #0
2:  cmp   r0, r1
    strlo r2, [r0], #4
    blo   2b
    ldr   r0, =__fastbss_start          /* 20261219v14: the UI's cached buffers (main/firmware/link.ld .fastbss) */
    ldr   r1, =__fastbss_end
4:  cmp   r0, r1
    strlo r2, [r0], #4
    blo   4b
    ldr   r0, =__fastfb_start           /* 20261220v17: the gfx canvas (link.ld .fastfb) */
    ldr   r1, =__fastfb_end
5:  cmp   r0, r1
    strlo r2, [r0], #4
    blo   5b
    ldr   r0, =__arena_bss_start       /* M3: the digi library's .bss lives in the arena (main/firmware/link.ld) */
    ldr   r1, =__arena_bss_end
3:  cmp   r0, r1
    strlo r2, [r0], #4
    blo   3b
    mov   r0, #0
    mcr   p15, #0, r0, c7, c5, #0       /* ICIALLU */
    mcr   p15, #0, r0, c7, c5, #6       /* BPIALL */
    isb
    mrc   p15, #0, r0, c1, c0, #0
    orr   r0, r0, #0x1800               /* I-cache + branch prediction */
    mcr   p15, #0, r0, c1, c0, #0
    isb
    mrc   p15, #0, r0, c9, c12, #0      /* PMU cycle counter: enable, divider off */
    bic   r0, r0, #0x28
    orr   r0, r0, #1
    mcr   p15, #0, r0, c9, c12, #0
    mov   r0, #0x80000000
    mcr   p15, #0, r0, c9, c12, #1
    isb
    /* M3: VFPv3-D32 + NEON on (main/digi/INTEGRATION.md 2): CPACR cp10/cp11 full access, FPEXC.EN, FPSCR FZ + DN ("RunFast").
     * Only main/firmware/dg + main/digi/ are built softfp+NEON; tick.o / tx.o / the IRQ path stay VFP-free (main/firmware/Makefile vfpcheck), so the
     * 1 kHz IRQ entry saves no VFP state. */
    mrc   p15, #0, r0, c1, c0, #2
    orr   r0, r0, #0x00f00000
    mcr   p15, #0, r0, c1, c0, #2
    isb
    mov   r0, #0x40000000
    .fpu  neon
    vmsr  fpexc, r0
    vmrs  r0, fpscr
    orr   r0, r0, #0x03000000
    vmsr  fpscr, r0
    ldr   r0, =boot_r1
    str   r9, [r0]
    mov   r0, r8
    bl    fw_entry
    b     .
_start_ref:
    .ltorg

    .global ccnt_read, ccnt_ret, api_cycles
/* Time base. ccnt_read() returns a free-running count in units of 1/384 MHz, as every delay in the reused
 * sources expects, but derived from OSTM1 (free-running on P0 = 32 MHz, x12): the PMU cycle counter is not
 * a clock on every platform (QEMU counts it at 1 GHz of virtual time, a real core stops it in WFI).
 * The 32-bit product is accumulated from OSTM differences so it wraps cleanly. Fallback to the PMU
 * counter when OSTM1 does not count (timebase_init() in plat.c sets ccnt_use_pmu). IRQs are masked. */
ccnt_read:
api_cycles:                             /* 20261219: the same counter for the application (api.h api_cycles: profiling, app/view.c) */
    ldr   r2, =ccnt_state
    ldr   r3, [r2, #8]                  /* ccnt_use_pmu */
    cmp   r3, #0
    bne   1f
    ldr   r1, =0xFCFEC404               /* OSTM1 CNT */
    ldr   r0, [r1]
    ldr   r3, [r2]                      /* last CNT */
    str   r0, [r2]
    sub   r0, r0, r3
    add   r0, r0, r0, lsl #1
    ldr   r3, [r2, #4]                  /* accumulated count */
    add   r0, r3, r0, lsl #2
    str   r0, [r2, #4]
    b     ccnt_ret
1:  mrc   p15, #0, r0, c9, c13, #0
ccnt_ret:
    bx    lr
    .ltorg
    .global pmu_read
pmu_read:
    mrc   p15, #0, r0, c9, c13, #0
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

/* M2 (TX_BUILD=1): the 1 kHz tick (rtcore/tick.c irq_c); IRQ mode, no nesting, AAPCS stack alignment kept */
    .global irq_entry
irq_entry:
    sub   lr, lr, #4
    push  {r0-r3, r12, lr}
#if TX_BUILD                                /* (the installer builds this file with TX_BUILD=0 and no tick.c) */
    ldr   r0, =irq_pc                   /* 20261218: the interrupted PC (rtcore/tick.c hang_tick) */
    str   lr, [r0]
#endif
    mrs   r0, spsr
    push  {r0, r1}
    bl    irq_c
    pop   {r0, r1}
    msr   spsr_cxsf, r0
    ldm   sp!, {r0-r3, r12, pc}^

/* ---------------- exceptions (main/bootloader/core/start.S) ---------------- */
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
    stmfd sp!, {r0}
    ldr   r0, =exc_regs
    str   lr, [r0, #60]
    str   r1, [r0, #64]
    add   r1, r0, #8
    stmia r1, {r2-r12}
    ldmfd sp!, {r4}
    ldmfd sp!, {r2, r3}
    str   r2, [r0, #0]
    str   r3, [r0, #4]
    ldr   r1, [r0, #64]
    and   r2, r1, #0x1f
    cmp   r2, #0x10
    moveq r2, #0x1f
    mrs   r3, cpsr
    and   r5, r3, #0x1f
    cmp   r5, r2
    beq   1f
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

    .section .bss
    .balign 8
    .space 1024
__stack_svc_exc:
    .text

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

/* 20261224v02: the code labels above typed as ARM functions. rtcore/ota.c is built Thumb-2 (Makefile); the linker turns a Thumb BL
 * into BLX only for a symbol of type FUNC - an untyped (NOTYPE) label was called as Thumb code (data abort at ccnt_read's caller,
 * fw-ota list). The types change nothing for ARM callers. */
    .type ccnt_read, %function
    .type ccnt_ret, %function
    .type api_cycles, %function
    .type pmu_read, %function
    .type icache_flush, %function
    .type read_dfsr, %function
    .type read_dfar, %function
    .type read_ifsr, %function
    .type read_ifar, %function
    .type irq_entry, %function
    .type exc_resume, %function
    .type svc_setjmp, %function
    .type svc_longjmp, %function
