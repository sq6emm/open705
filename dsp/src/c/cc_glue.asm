# Glue between the hand-written 48 kHz interrupt code and g21k-compiled C (tools/sharc/sasm.py syntax).
# Included at the END of every variant (out/ifdsp/rx/c_code.inc, written by cc/ccbuild.sh), after
# src/dsp_rx.asm, followed by the converted C (g21k2sasm.py output, `cc_dm_end` is defined at its end).
# The contract (what is saved, set, restored, who may clobber what) is cc/README.md section 8.
#
#   cc_init     called once from `start` (interrupts off). C_RECALC = 0: returns at once, touches nothing.
#               Otherwise: L0..L15 = 0, M5 = 0, M6 = 1, M7 = -1, M13 = 0, M14 = 1, M15 = -1 (the
#               constants g21k's code assumes; the kernel uses none of these registers, ccheck.py
#               verifies it in the sources) and fills the unused part of the C stack with CC_FILL
#               so that a test can read the high-water mark.
#   recalc_c    JUMPed to from `recalc` (src/dsp_rx.asm) when C_RECALC != 0; ends in RTS to `frame`
#               exactly like recalc_asm. Saves R0, R2 (frame needs them), MODE1, I6, I7 in CC_SV, sets
#               the C modes (MODE1 bits cleared, RND32 untouched), switches to the C stack, calls _cc_recalc with g21k's call protocol, and
#               restores all of it. Kernel invariants R13 = 0 and M1 = 1 hold throughout: the C code
#               is compiled with -mreserved=r13,m1 (ccbuild.sh), so it never writes them.
# Memory plan, block 2 normal words: 0xC1000..0xC1007 CC_SV (glue save area), 0xC1008.. C data
# (cc_dm_start .. cc_dm_end - 1), then the free stack area (filled with CC_FILL) up to CC_STACK_TOP.
.equ CC_SV, 0xC1000
.equ CC_DM, 0xC1008                 # first C data word (the --dm argument of g21k2sasm.py)
.equ CC_STACK_TOP, 0xC2FFF          # the stack grows down from here
.equ CC_FILL, 0xA5A5A5A5            # stack fill pattern (high-water mark = lowest word that differs)
.equ CC_MODE1_CLR, 0x0120E003       # CBUFEN | PEYEN | TRUNC | SSE | ALUSAT | BR0 | BR8  (g21k's assumptions;
                                    # all 0 in the kernel today, MODE1 = 0x1000 = IRPTEN only: a no-op, but a safeguard)
# RND32 (bit 16) is deliberately NOT set: it keeps the kernel's value (reset value 0 = round to 40 bit, PGR A-5), so
# that float code of recalc.c is the same operation sequence under the same mode as recalc_asm. The emulator rounds
# to 32 bit always and cannot tell. Float C code that needs IEEE single semantics must set RND32 here (cc/README.md 8).

cc_init:
    R0 = C_RECALC
    COMP(R0, R13)
    IF EQ RTS                       # C not used in this variant: leave every register and mode alone
    L0 = 0;  L1 = 0;  L2 = 0;  L3 = 0;  L4 = 0;  L5 = 0;  L6 = 0;  L7 = 0
    L8 = 0;  L9 = 0;  L10 = 0;  L11 = 0;  L12 = 0;  L13 = 0;  L14 = 0;  L15 = 0
    M5 = 0;  M6 = 1;  M7 = -1
    M13 = 0;  M14 = 1;  M15 = -1
    I4 = cc_dm_end                  # fill cc_dm_end .. CC_STACK_TOP (software loop: init only)
    R0 = CC_FILL
    R1 = CC_STACK_TOP + 1 - cc_dm_end
cc_fl:
    R1 = R1 - 1, DM(I4, M6) = R0
    IF NE JUMP cc_fl
    RTS

recalc_c:
    DM(CC_SV) = R0                  # frame needs R0 and R2 after app_cmd
    DM(CC_SV + 1) = R2
    R4 = MODE1
    DM(CC_SV + 2) = R4
    DM(CC_SV + 3) = I6              # the kernel does not use I6 / I7 today; saved for future kernels
    DM(CC_SV + 4) = I7
    BIT CLR MODE1 CC_MODE1_CLR      # MODE1 effect latency is one cycle (PGR A-31): the next instructions
                                    # up to the first C float / integer operation do not depend on it
    I7 = CC_STACK_TOP
    I6 = I7
    R4 = cc_ret - 1                 # g21k returns to (saved word + 1): push cc_ret - 1 instead of
    R2 = I6                         # reading PC in a delay slot; the rest is g21k's call sequence
    JUMP _cc_recalc (DB)
    DM(I7, M7) = R2                 # old frame pointer
    DM(I7, M7) = R4                 # return address - 1
cc_ret:
    R4 = DM(CC_SV + 2)
    MODE1 = R4
    I6 = DM(CC_SV + 3)
    I7 = DM(CC_SV + 4)
    R0 = DM(CC_SV)
    R2 = DM(CC_SV + 1)
    RTS
.data CC_SV
.zero 8
