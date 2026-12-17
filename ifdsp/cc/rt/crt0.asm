# crt0 for g21k-compiled C on the ADSP-21478 (tools/sharc/sasm.py syntax).
# Sets what g21k's code assumes (config/21k/21k.h, 21k.c of g21k 3.3.4; switches -mxrtrts
# -mxregparm -mxdmstack = its defaults) and calls _main:
#   I7 stack pointer (DM, grows down, points at the next free word), I6 frame pointer
#   M5 = 0, M6 = +1, M7 = -1 (DAG1)   M13 = 0, M14 = +1, M15 = -1 (DAG2)     fixed, never saved
#   L0..L15 = 0 (no circular addressing), MODE1: RND32 set (C float is 32 bit), TRUNC clear
#   (round to nearest; g21k's own float->int sequence relies on FIX rounding), ALUSAT clear
#   (C integers wrap), PEYEN clear (no SIMD), BR0 / BR8 clear, CBUFEN clear.
# Include it first (it sets .org), then the converted C (g21k2sasm.py output).
# A program with its own start-up calls cc_init (below) once and then uses the CALL_C sequence.
.equ CC_STACK_TOP, 0xC2FFF          # block 2 normal words; C data starts at --dm (0xC1000)
.equ CC_EXIT, 0xC0000               # main's return value, then I7 (must equal CC_STACK_TOP)
.equ CC_MODE1_CLR, 0x0120E003       # CBUFEN | PEYEN | TRUNC | SSE | ALUSAT | BR0 | BR8
.equ CC_MODE1_SET, 0x00010000       # RND32

.org 0x8C100
cc_start:
    CALL cc_init
    I7 = CC_STACK_TOP
    I6 = I7
    R2 = I6                         # the call sequence g21k itself emits:
    I6 = I7                         #   old frame pointer in R2, new frame = stack pointer
    JUMP _main (DB)                 #   delayed jump; the two slots push R2 and the PC of the
    DM(I7, M7) = R2                 #   second slot: the callee returns to that PC + 1 with
    DM(I7, M7) = PC                 #   JUMP (M14, I12) after I12 = DM(-1, I6)
_exit:                              # g21k ends a function named main with JUMP _exit (R0 = value,
    DM(CC_EXIT) = R0                #   I6 / I7 already restored) instead of a return
    DM(CC_EXIT + 1) = I7
cc_halt:
    IDLE
    JUMP cc_halt

cc_init:                            # registers and modes C code relies on; RTS
    BIT CLR MODE1 CC_MODE1_CLR
    BIT SET MODE1 CC_MODE1_SET
    L0 = 0;  L1 = 0;  L2 = 0;  L3 = 0;  L4 = 0;  L5 = 0;  L6 = 0;  L7 = 0
    L8 = 0;  L9 = 0;  L10 = 0;  L11 = 0;  L12 = 0;  L13 = 0;  L14 = 0;  L15 = 0
    M5 = 0;  M6 = 1;  M7 = -1
    M13 = 0;  M14 = 1;  M15 = -1
    RTS
