/* open705 boot-region writer (BBW): start-up as an application image, started by whichever boot region is in
 * place (ICOM's boot block or the open705 bootloader). Their vector tables send exception n to
 * 0x08002000 + 10 * (n - 2); every slot here resets the CPU (the job is restartable at any point). */
    .syntax unified
    .cpu cortex-m0plus
    .thumb

    .section .stubs, "ax"
    .set n, 0
    .rept 46
    .org 10 * n
    b   bbw_fault
    .set n, n + 1
    .endr

    .org 0x1CC
    .thumb_func
    .global bbw_fault
bbw_fault:
    ldr  r0, =0xE000ED0C
    ldr  r1, =0x05FA0004
    str  r1, [r0]
1:  b    1b
    .ltorg

    .org 0x20C
    .global bbw_entry
    .thumb_func
bbw_entry:
    cpsid i
    ldr  r0, =0x20002000
    mov  sp, r0
    bl   bbw_main
2:  b    2b
    .ltorg

    .section .fwver, "a"
    .global bbw_version_zero, bbw_version_text
bbw_version_zero: .ascii "0.00-000"
bbw_version_text: .ascii "BBW1.00 "
