/* open705 sub diagnostic firmware - start-up for ICOM's boot block.
 * The boot block's vector table (0x08000000) sends exception n to 0x08002000 + 10 * (n - 2)
 * (46 slots of 10 bytes) and starts the application with "bl 0x0800220C" in thread mode. */
    .syntax unified
    .cpu cortex-m0plus
    .thumb

    .section .stubs, "ax"
    .set n, 0
    .rept 46
    .org 10 * n
    b   via_table               /* only reached while VTOR still points at the boot block */
    .set n, n + 1
    .endr

    .org 0x1CC
    .thumb_func
via_table:
    mrs  r0, ipsr
    lsls r0, r0, #2
    ldr  r1, =__vectors
    ldr  r0, [r1, r0]
    bx   r0
    .ltorg

    .org 0x20C
    .global app_entry
    .thumb_func
app_entry:
    cpsid i
    ldr  r0, =0x20001C00        /* stack below the keep words */
    mov  sp, r0
    ldr  r0, =0xE000ED08        /* VTOR -> our own table */
    ldr  r1, =__vectors
    str  r1, [r0]
    /* keep words 0x20001C00 / 04 (main.c reset_now): r6 = 1 if they ask for the updater; then cleared */
    ldr  r1, =0x20001C00
    ldr  r0, [r1]
    ldr  r2, [r1, #4]
    movs r6, #0
    ldr  r3, =0x55504454
    cmp  r0, r3
    bne  0f
    mvns r3, r3
    cmp  r2, r3
    bne  0f
    movs r6, #1
0:  movs r0, #0
    str  r0, [r1]
    str  r0, [r1, #4]
    /* RAM test 0x20000000..0x20001BFF (data, bss, stack): AA.., 55.., then address-in-address;
     * r4 = 0 or failing address | 1 */
    ldr  r1, =0x20000000
    ldr  r2, =0x20001C00
    ldr  r3, =0xAAAAAAAA
    mvns r5, r3
1:  str  r3, [r1]
    ldr  r0, [r1]
    cmp  r0, r3
    bne  3f
    str  r5, [r1]
    ldr  r0, [r1]
    cmp  r0, r5
    bne  3f
    str  r1, [r1]
    adds r1, #4
    cmp  r1, r2
    blo  1b
    ldr  r1, =0x20000000
    movs r4, #0
2:  ldr  r0, [r1]
    cmp  r0, r1
    bne  3f
    str  r4, [r1]
    adds r1, #4
    cmp  r1, r2
    blo  2b
    b    4f
3:  movs r4, #1
    orrs r4, r1
4:  ldr  r0, =__data_load
    ldr  r1, =__data
    ldr  r2, =__edata
5:  cmp  r1, r2
    bhs  6f
    ldr  r3, [r0]
    str  r3, [r1]
    adds r0, #4
    adds r1, #4
    b    5b
6:  ldr  r1, =__bss
    ldr  r2, =__ebss
    movs r3, #0
7:  cmp  r1, r2
    bhs  8f
    str  r3, [r1]
    adds r1, #4
    b    7b
8:  mov  r0, r4
    mov  r1, r6
    bl   main
9:  b    9b
    .ltorg

/* void boot_updater(void): hand the CPU to the boot block's updater (0x080007BC), never returns */
    .section .text.boot_updater, "ax"
    .global boot_updater
    .thumb_func
boot_updater:
    cpsid i
    ldr  r0, =0xE000ED08
    ldr  r1, =0x08000000
    str  r1, [r0]
    ldr  r0, =0x20002000
    mov  sp, r0
    ldr  r0, =0x080007BD
    blx  r0
    ldr  r0, =0xE000ED0C        /* should it ever return: system reset */
    ldr  r1, =0x05FA0004
    str  r1, [r0]
1:  b    1b
    .ltorg
