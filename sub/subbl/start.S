/* open705 sub-CPU bootloader (subbl) - fixed-address parts of the 8 KiB boot region 0x08000000..0x08001FFF.
 * Every address in this file is an interface fixed by the radio: by the application images (ICOM 1.20 and
 * open705 2.x), by the stub uploaded by ICOM's main firmware, or by the main-CPU side. See docs/SUB_BOOTLOADER.md.
 *
 *   0x08000000  vector table, the same words every IC-705 boot region has: SP 0x20002000, reset 0x08000E71,
 *               exception n (2..47) -> 0x08002001 + 10 * (n - 2) (the application's exception slots).
 *               Pages 0 and 1 (0x0000..0x00FF) are therefore never rewritten by a boot-region replacement.
 *   0x08000100  ABI: memcmp-like compare (r0, r1, r2 bytes) -> 0 equal / 1 different     (ICOM application 1.20)
 *   0x080007BC  updater entry from an application (thumb, never returns)                 (both applications)
 *   0x080008D4  ABI: SPI1 DR + SR read (flush)                                           (ICOM application 1.20)
 *   0x080008F0  ABI: board GPIO / EXTI13 set-up                                           (ICOM application 1.20)
 *   0x08000A58  ABI: TIM2 backlight PWM set-up, ends with interrupts enabled              (ICOM application 1.20)
 *   0x08000E70  reset entry (the vector above): jump to the reset core (slot A or B)
 *   0x08000EF8  "0.00-000"   version text, *(0x0800FFF4) of ICOM application 1.20 points here
 *   0x08000F04  "CTCSS AGC"  key text, *(0x08001FFC) points here (updater key 0x1E)
 *   0x08000F4C  "Icom Inc"   *(0x0800FFFC) of every application points here = "application valid"
 *   0x08001E00  the updater's own vector table (VTOR while the updater runs)
 *   0x08001FC0  descriptor (magic, version, core slot, boot path page mask, CRC-32), filled by tools/mkbl.py
 *   0x08001FFC  pointer to the key text
 */
    .syntax unified
    .cpu cortex-m0plus
    .thumb

    .section .vectors, "a"
    .word 0x20002000
    .word 0x08000E71
    .set n, 2
    .rept 46
    .word 0x08002001 + 10 * (n - 2)
    .set n, n + 1
    .endr

/* 8-byte veneers at the ABI addresses: r0..r2 are arguments, r3 is free (AAPCS) */
    .macro veneer name, target
    .section \name, "ax"
    .thumb_func
    ldr  r3, 1f
    bx   r3
    .balign 4
1:  .word \target
    .endm

    veneer .abi_cmp,  abi_cmp
    veneer .abi_spi,  abi_spi_flush
    veneer .abi_gpio, abi_gpio_init
    veneer .abi_tim2, abi_tim2_init

    .section .updent, "ax"
    .thumb_func
    .global upd_entry
upd_entry:
    ldr  r0, 1f
    bx   r0
    .balign 4
1:  .word upd_from_app

/* 0x08000E70: the reset vector of pages 0/1 lands here. The rest of the page (0x0E00..0x0E7F) stays erased. */
    .section .xjump, "ax"
    .thumb_func
xjump:
    ldr  r0, 1f
    bx   r0
    .balign 4
1:  .word core_reset

    .section .cver, "a"
    .ascii "0.00-000"
    .section .ckey, "a"
    .asciz "CTCSS AGC"
    .section .cmark, "a"
    .ascii "Icom Inc"
    .section .keyptr, "a"
    .word 0x08000F04

    .section .desc, "a"
    .word 0x4253374F            /* "O7SB" */
    .hword 0x0100               /* bootloader version 1.00 */
    .byte  CORE_SLOT_CHAR       /* 'A' or 'B' */
    .byte  0
    .word  0, 0                 /* boot path page mask (64 bits), tools/mkbl.py */
    .ascii "subbl v1.00\0"         /* 12 bytes: the CRC word follows at 0x1FDC */
    .word  0                    /* 0x1FDC: CRC-32 of 0x0000..0x1FFF with this word 0, tools/mkbl.py */

/* the updater's vector table: every exception = reset into the updater */
    .section .uvec, "a"
    .word 0x20002000
    .word core_reset
    .rept 46
    .word upd_fault
    .endr

/* ---- reset core (section .core: everything the way from reset to the application needs) ---- */
    .section .core, "ax"
/* void core_jump_app(void): fresh stack, call the application entry 0x0800220C in thread mode with interrupts
 * enabled, as ICOM's boot block does (no interrupt is enabled in the NVIC at this point) */
    .thumb_func
    .global core_jump_app
core_jump_app:
    ldr  r0, =0x20002000
    msr  msp, r0
    cpsie i
    ldr  r0, =0x0800220D
    blx  r0
    ldr  r0, =core_app_returned
    bx   r0
    .ltorg

/* void upd_from_app(void): entry 0x080007BC. Fresh stack, then C. */
    .section .text.upd_from_app, "ax"
    .thumb_func
    .global upd_from_app
upd_from_app:
    cpsid i
    ldr  r0, =0x20002000
    mov  sp, r0
    ldr  r0, =upd_from_app_c
    bx   r0
    .ltorg
