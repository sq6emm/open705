/* Test firmware-main for the emulator tests (emu/test_fwm.py). Position independent, entry = first word.
 * It records the state it was entered in at RAM 0x20900000 and then behaves as the parameter word says:
 *   0 confirm (bootloader service routine), then loop      1 watchdog reset at once (never confirms)
 *   2 undefined instruction before setting any vectors     3 return to lr
 *   4 confirm, then watchdog reset                         5 loop without confirming */
    .syntax unified
    .arm
    .text
    .global _start
_start:
    b     go
    .ascii "PARM"
param:
    .word 0
go:
    ldr   r6, =0x20900000
    str   r0, [r6, #0]
    str   r1, [r6, #4]
    mrs   r2, cpsr
    str   r2, [r6, #8]
    mrc   p15, #0, r2, c1, c0, #0
    str   r2, [r6, #12]
    str   sp, [r6, #16]
    str   lr, [r6, #20]
    mov   r2, #0
    str   r2, [r6, #24]
    str   r2, [r6, #32]
    str   r2, [r6, #36]
    ldr   r2, =0x454E5452           /* "RTNE": entered */
    str   r2, [r6, #28]
    mov   r7, r1
    ldr   r5, param
    cmp   r5, #1
    beq   wdt
    cmp   r5, #2
    beq   undef
    cmp   r5, #3
    bxeq  lr
    cmp   r5, #5
    beq   loop
    ldr   r2, [r7, #20]             /* struct blsvc.confirm */
    blx   r2
    str   r0, [r6, #24]
    ldr   r2, =0x434F4E46           /* "FNOC": confirm returned */
    str   r2, [r6, #32]
    cmp   r5, #4
    beq   wdt
loop:
    ldr   r2, [r6, #36]
    add   r2, r2, #1
    str   r2, [r6, #36]
    b     loop
wdt:
    ldr   r0, =0xFCFE0000
    ldr   r1, =0x5A5F
    strh  r1, [r0, #4]
    ldr   r1, =0x5AFE
    strh  r1, [r0, #2]
    ldr   r1, =0xA55F
    strh  r1, [r0, #0]
    ldr   r1, =0xA57F
    strh  r1, [r0, #0]
1:  b     1b
undef:
    .word 0xE7F000F0
    b     undef
    .ltorg
