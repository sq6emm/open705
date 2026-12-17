/* open705 probe entry. The monitor enters at the load address in ARM state, SYS mode,
 * r0-r3 = the `go` arguments, lr = its return stub. */
    .section .probe_head, "ax"
    .arm
    .global _start
_start:
    b       1f
    .ascii  "O705PROBE\0\0\0"               /* +4: magic (12 bytes) */
    .word   __probe_image_end, __probe_bss_end
1:  push    {r4-r12, lr}                    /* 10 words: sp stays 8-byte aligned for the C code */
    adr     r4, _start                      /* where the code runs ... */
    ldr     r5, =_start                     /* ... and where it was linked: everything below is absolute */
    cmp     r4, r5
    ldrne   r0, =0xBAD00002                 /* loaded somewhere else: refuse before a single absolute access */
    movne   r1, #0
    popne   {r4-r12, pc}
    ldr     r4, =__probe_bss_start
    ldr     r5, =__probe_bss_end
    mov     r6, #0
2:  cmp     r4, r5
    strlo   r6, [r4], #4
    blo     2b
    bl      pr_start                        /* r0-r3 untouched */
    pop     {r4-r12, pc}

    .global pr_irq_mask, pr_irq_restore
pr_irq_mask:                                /* returns the old CPSR, masks IRQ + FIQ */
    mrs     r0, cpsr
    cpsid   if
    bx      lr
pr_irq_restore:
    msr     cpsr_c, r0
    bx      lr
    .ltorg
