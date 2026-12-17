# ADSP-21478 core silicon anomalies (anomaly list NR004019I rev I, all silicon revisions).
# 15000010 (p.5): after "Ia = MODIFY|BITREV (Ib, Mx)" with Ia != Ib, "INSTR3: <memory load |
#   register load> = Ia" stores the old Ia. Modelled for type 7 Ia = MODIFY(Ib, Mc) (the register
#   form): the next instruction's ureg reads of Ia see the old value, as an address Ia is forwarded.
#   Also for Ia = BITREV(Ib, data32), the only enhanced BITREV (type 19). Not for the type 19
#   immediate MODIFY: Icom's program relies on reading Ia right after an immediate MODIFY on
#   the radio's silicon (see sharc_core.c x_t7e).
# 15000002 (p.3): RTI (DB) / JUMP (CI) (DB) leaving an IRQx / core timer ISR may fail to pop
#   ASTATx, ASTATy and MODE1 from the status stack. The model's fixed outcome: no pop (the ISR's
#   ASTAT stays, the entry stays on the status stack: SSEM clear). Without (DB) the pop works.
.equ RES, 0xC0000
.run -n 40000
.vector 4, isr_tmr
.data 0xC0108
.word 0x5A5A
.data 0xC0200
.word 0x1111
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: 245.76 MHz
    # ---- 15000010 ----
    I0 = 0x100;  I1 = 0x200;  M0 = 4;  M1 = 8;  L0 = 0;  L1 = 0
    I1 = MODIFY(I0, 8)                      # type 19, I1 = 0x108 (not affected in the model)
    R0 = I1
    R1 = I1
    DM(RES + 0) = R0;  DM(RES + 1) = R1
    I1 = 0x200
    I1 = MODIFY(I0, M0)                     # type 7, I1 = 0x104
    R0 = I1
    R1 = I1
    DM(RES + 2) = R0;  DM(RES + 3) = R1
    I1 = 0x200
    I1 = BITREV(I0, 0)                      # type 19 enhanced BITREV: latched like type 7 (0x00800000)
    R0 = I1
    R1 = I1
    DM(RES + 4) = R0;  DM(RES + 5) = R1
    I1 = 0x200
    I1 = MODIFY(I0, M1)
    NOP                                     # the workaround: one instruction in between
    R0 = I1
    DM(RES + 6) = R0
    I1 = 0x200
    I1 = MODIFY(I0, M1)
    I1 = 0x300                              # the next instruction writes Ia: its value stays
    R0 = I1
    DM(RES + 7) = R0
    I0 = 0x100
    I0 = MODIFY(I0, M1)                     # Ia == Ib: not affected
    R0 = I0
    DM(RES + 8) = R0
    I0 = 0xC0100;  I1 = 0xC0200;  M5 = 0
    I1 = MODIFY(I0, M1)
    R0 = DM(I1, M5)                         # Ia as an address: forwarded (the new Ia)
    DM(RES + 15) = R0
    # ---- 15000002 ----
    R9 = 0;  R11 = 1
    BIT SET IMASK 0x10                      # TMZHI
    BIT SET MODE1 0x1000                    # IRPTEN
    TPERIOD = 0x7FFFFFFF
    R0 = 1;  R1 = R0 + R0                   # AZ = 0
    TCOUNT = 20;  BIT SET MODE2 0x20        # TIMEN
    LCNTR = 100, DO w1 UNTIL LCE
w1: NOP
    R0 = ASTATX;  DM(RES + 9) = R0
    R0 = STKYX;  DM(RES + 10) = R0
    .op (0x17 << 40) | (1 << 36)            # POP STS (type 20): drop the entry the RTI (DB) left
    R9 = 1
    R0 = 1;  R1 = R0 + R0
    TCOUNT = 20;  BIT SET MODE2 0x20
    LCNTR = 100, DO w2 UNTIL LCE
w2: NOP
    R0 = ASTATX;  DM(RES + 11) = R0
    R0 = STKYX;  DM(RES + 12) = R0
    R9 = 2
    R0 = 1;  R1 = R0 + R0
    TCOUNT = 20;  BIT SET MODE2 0x20
spin:
    JUMP spin
after_ci:
    R0 = ASTATX;  DM(RES + 13) = R0
    R0 = STKYX;  DM(RES + 14) = R0
    IDLE

isr_tmr:
    BIT CLR MODE2 0x20                      # timer off
    R4 = PASS R9
    IF EQ JUMP v0
    R4 = R9 - R11
    IF EQ JUMP v1
    R5 = R5 - R5                            # AZ = 1
    .op (0x06 << 40) | (31 << 33) | (1 << 26) | (1 << 24) | after_ci    # JUMP after_ci (DB) (CI)
    NOP
    NOP
v0: R5 = R5 - R5
    RTI (DB)
    NOP
    NOP
v1: R5 = R5 - R5
    RTI

.check 15000010: type 19 immediate MODIFY: next instruction sees the new Ia (Icom relies on it), 0, 0x108 @ AN 15000010 + Icom DSP 3.06 [C]
.check 15000010: type 19 MODIFY result one instruction later, 1, 0x108 @ AN 15000010 + PGR 9 type 19
.check 15000010: type 7 Ia = MODIFY(Ib, Mc), next sees the old Ia, 2, 0x200 @ AN 15000010 p.5
.check 15000010: type 7 result one instruction later, 3, 0x104 @ AN 15000010 + PGR 9 type 7
.check 15000010: Ia = BITREV(Ib, data32) (the only enhanced BITREV): next sees the old Ia, 4, 0x200 @ AN 15000010 p.5 (BITREV named; PGR 6-14)
.check 15000010: BITREV result one instruction later, 5, 0x00800000 @ AN 15000010 + PGR 6 BITREV
.check 15000010: workaround (one instruction between) gives the result, 6, 0x108 @ AN 15000010 workaround
.check 15000010: a write to Ia by the next instruction wins, 7, 0x300 @ AN 15000010 (model choice)
.check 15000010: Ia == Ib is not affected, 8, 0x108 @ AN 15000010 (only when Ia and Ib differ)
.check 15000010: Ia as the address of the next access is the new Ia, 15, 0x5A5A @ AN 15000010 (model choice: the anomaly names transfers only)
.check 15000002: RTI (DB) from the timer ISR leaves the ISR's ASTAT (AZ), 9, 1, 1 @ AN 15000002 p.3 (model choice: no pop)
.check 15000002: RTI (DB): the status stack keeps the entry (SSEM clear), 10, 0, 0x1000000 @ AN 15000002 p.3 (model choice)
.check 15000002: plain RTI restores ASTAT, 11, 0, 1 @ PGR 4 status stack + AN 15000002 workaround
.check 15000002: plain RTI pops the status stack (SSEM set), 12, 0x1000000, 0x1000000 @ PGR A STKYx bit 24
.check 15000002: JUMP (CI) (DB) leaves the ISR's ASTAT, 13, 1, 1 @ AN 15000002 p.3 (model choice: no pop)
.check 15000002: JUMP (CI) (DB): status stack entry left, 14, 0, 0x1000000 @ AN 15000002 p.3 (model choice)
