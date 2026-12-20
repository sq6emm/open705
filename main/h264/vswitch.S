/* vswitch.S - the context switch of main/h264/vcoro.c (open705, GPL-3.0-or-later, own code).
 * vcoro_switch(save, load): stores the callee-saved state of the running context (r4-r11, sp, lr, d8-d15, FPSCR) at save and
 * continues the one stored at load. AAPCS: r0-r3, r12, d0-d7, d16-d31 are caller-saved, so nothing else needs keeping.
 * 11 words + 8 doublewords = 108 bytes per context (vcoro.h VCORO_CTX_WORDS). */
    .syntax unified
    .arm
    .fpu neon-vfpv3
    .text
    .global vcoro_switch
    .type vcoro_switch, %function
vcoro_switch:
    mov     r2, sp
    stmia   r0!, {r4-r11}
    stmia   r0!, {r2, lr}
    vmrs    r3, fpscr
    str     r3, [r0], #4
    vstmia  r0!, {d8-d15}
    ldmia   r1!, {r4-r11}
    ldmia   r1!, {r2, lr}
    ldr     r3, [r1], #4
    vmsr    fpscr, r3
    vldmia  r1!, {d8-d15}
    mov     sp, r2
    bx      lr
    .size vcoro_switch, . - vcoro_switch

/* first entry of a new context: r4 = the function, r5 = its argument, r6 = the vcoro_t (vcoro_init puts them there) */
    .global vcoro_entry
    .type vcoro_entry, %function
vcoro_entry:
    mov     r0, r5
    blx     r4
    mov     r0, r6
    bl      vcoro_finished              /* never returns */
1:  b       1b
    .size vcoro_entry, . - vcoro_entry
    .section .note.GNU-stack,"",%progbits
