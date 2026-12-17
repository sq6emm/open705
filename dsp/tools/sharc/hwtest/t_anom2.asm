# ADSP-21478 cycle-level core silicon anomalies (anomaly list NR004019I rev I, all revisions):
# 15000005 (p.4) loop register loads from memory fail on a DMA block conflict, 15000023 (p.13)
# VISA three-column DM accesses after a DAG2 indirect delayed branch, 15000024 (p.14) writes to
# internal VISA code space. The models' fixed outcomes are in sharc_core.c (a5_fail, a23_*,
# a24_*). VISA code is assembled with .visa (each instruction in its 48-bit form).
.equ RES, 0xC0000
.equ THR, 0x3C00
.equ IER, 0x3C01
.equ LCR, 0x3C03
.equ RXCTL, 0x3E04
.equ RXSTAT, 0x3E05
.equ TXCTL, 0x3F04
.equ SRU2_INPUT1, 0x1C01
.equ SYSCTL, 0x30024
.equ K, 8000
.run -n 3000000
# 48-bit word 0x112233445566 at normal-word address 0xC0180 (block 2 shorts 0x480..0x482, lowest
# column = bits 15..0): a PX load gives PX2 = 0x11223344, a 40-bit load R = 0x11223344
.half 0x180480, 0x5566, 0x3344, 0x1122
.data 0xC0100
.word 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: 245.76 MHz
    R13 = 0
    # ================= 15000005 =================
    # arrays of K words 2 followed by a 1 in block 2 (0xC1000) and block 3 (0xE1000)
    R2 = 2;  R3 = 1;  M0 = 1
    I0 = 0xC1000
    LCNTR = K, DO i1 UNTIL LCE
i1: DM(I0, M0) = R2
    DM(I0, M0) = R3
    I0 = 0xE1000
    LCNTR = K, DO i2 UNTIL LCE
i2: DM(I0, M0) = R2
    DM(I0, M0) = R3
    # UART0 8N1, divisor 4, looped back through SRU2: a character every 1280 cycles
    R0 = 0x80;  DM(LCR) = R0;  R0 = 4;  DM(THR) = R0;  R0 = 0;  DM(IER) = R0;  R0 = 3;  DM(LCR) = R0
    R0 = 0x1AC04C00;   DM(SRU2_INPUT1) = R0
    # (a) CURLCNTR = DM(I0, M0) every cycle from block 2 while the UART DMA moves words in block 2:
    #     the loop count stays 1 at the first conflict and the loop ends early
    CALL udma
    I0 = 0xC1000
    LCNTR = 3, DO d1 UNTIL LCE
d1: CURLCNTR = DM(I0, M0)
    R0 = I0;  R1 = 0xC1000;  R0 = R0 - R1;  DM(RES + 0) = R0
    CALL uwait
    # (b) the same from block 3 (no conflict): K + 1 loads
    CALL udma
    I0 = 0xE1000
    LCNTR = 3, DO d2 UNTIL LCE
d2: CURLCNTR = DM(I0, M0)
    R0 = I0;  R1 = 0xE1000;  R0 = R0 - R1;  DM(RES + 1) = R0
    CALL uwait
    # (c) the workaround: through a data register, block 2
    CALL udma
    I0 = 0xC1000
    LCNTR = 3, DO d3 UNTIL LCE
    R4 = DM(I0, M0)
d3: CURLCNTR = R4
    R0 = I0;  R1 = 0xC1000;  R0 = R0 - R1;  DM(RES + 2) = R0
    CALL uwait
    # (d) block 2 without DMA
    I0 = 0xC1000
    LCNTR = 3, DO d4 UNTIL LCE
d4: CURLCNTR = DM(I0, M0)
    R0 = I0;  R1 = 0xC1000;  R0 = R0 - R1;  DM(RES + 3) = R0
    # ================= 15000023 =================
    I1 = 0xC0180;  M1 = 0;  I9 = 0xC0180;  M9 = 0;  M8 = 0
    # (a) scenario 2: PX = DM(I1, M1) in the first slot of JUMP (M8, I8) (DB): fails, PX kept
    PX2 = 0x0BAD0BAD;  I8 = v23a_t
    JUMP v23a
r23a:
    R0 = PX2;  DM(RES + 10) = R0
    # (b) the same load in the second slot (workaround 1)
    PX2 = 0x0BAD0BAD;  I8 = v23b_t
    JUMP v23b
r23b:
    R0 = PX2;  DM(RES + 11) = R0
    # (c) PM bus: PX = PM(I9, M9) in the first slot (workaround 4)
    PX2 = 0x0BAD0BAD;  I8 = v23c_t
    JUMP v23c
r23c:
    R0 = PX2;  DM(RES + 12) = R0
    # (d) PC-relative JUMP (PC, 9) (DB): not affected
    PX2 = 0x0BAD0BAD
    JUMP v23d
r23d:
    R0 = PX2;  DM(RES + 13) = R0
    # (e) DM(I1, M1) = PX in the first slot: the store fails (memory keeps its word)
    PX2 = 0x0CAFE0CA;  PX1 = 0;  I8 = v23e_t
    JUMP v23e
r23e:
    PX = DM(I1, M1)
    R0 = PX2;  DM(RES + 14) = R0
    # (f) the same branch and load in ISA code: not affected (VISA only)
    PX2 = 0x0BAD0BAD;  I8 = r23f
    .op (0x08 << 40) | (31 << 33) | (1 << 26)        # JUMP (M8, I8) (DB)
    PX = DM(I1, M1)
    NOP
r23f:
    R0 = PX2;  DM(RES + 15) = R0
    # (g) scenario 1: a 40-bit load (SYSCTL.IMDW2) in the first slot: R0 kept
    R0 = DM(SYSCTL);  R1 = 0x800;  R0 = R0 OR R1;  DM(SYSCTL) = R0
    NOP
    R5 = 0x77;  I8 = v23g_t
    JUMP v23g
r23g:
    NOP                                 # (R5: stored once IMDW2 is clear again)
    R8 = DM(I1, M1)                     # the same 40-bit load outside the slot
    # (h) scenario 3: RFRAME (I6 = DM(0, I6)) in the first slot with IMDW2: I6 kept
    I6 = 0xC0180;  I8 = v23h_t
    JUMP v23h
r23h:
    R6 = I6;  R7 = I7
    R0 = DM(SYSCTL);  R1 = 0x800;  R0 = R0 XOR R1;  DM(SYSCTL) = R0
    NOP
    DM(RES + 16) = R5
    DM(RES + 17) = R8;  DM(RES + 18) = R6;  DM(RES + 19) = R7
    # ================= 15000024 =================
    # (a) the anomaly's example: a write into the next VISA instruction is not seen
    JUMP v24a
r24a:
    DM(RES + 30) = R1
    # (b) workaround 1: two writes to another (non-VISA) location of the block
    JUMP v24b
r24b:
    DM(RES + 31) = R1
    # (c) one such write is not enough (the FIFO holds two)
    JUMP v24c
r24c:
    DM(RES + 32) = R1
    # (d) workaround 2: two cycles without access to block 0 (code in block 1)
    JUMP v24d
r24d:
    DM(RES + 33) = R1
    # (e) the patched instruction runs again later: the write has completed
    JUMP v24e
r24e:
    DM(RES + 34) = R1
    # (f) ISA (48-bit) code: the fetch checks the write FIFO
    R0 = 0;  DM(0x125801) = R0          # bits 31..16 of the type 17 word at 0x8C800
    CALL isa24
    DM(RES + 35) = R1
    IDLE

udma:   # UART TX DMA of 8 words from 0xC0100, RX DMA to 0xC0200 (block 2)
    R0 = 0;  DM(TXCTL) = R0;  DM(RXCTL) = R0
    R0 = 0xC0200;  DM(0x3E00) = R0;  R0 = 1;  DM(0x3E01) = R0;  R0 = 8;  DM(0x3E02) = R0
    R0 = 0xC0100;  DM(0x3F00) = R0;  R0 = 1;  DM(0x3F01) = R0;  R0 = 8;  DM(0x3F02) = R0
    R0 = 3;  DM(RXCTL) = R0
    R0 = 3;  DM(TXCTL) = R0
    RTS
uwait:  # until the RX DMA has stored its 8 words
    R0 = DM(RXSTAT);  R1 = 2;  R0 = R0 AND R1;  COMP(R0, R13);  IF NE JUMP uwait
    RTS

.org 0x8C800
isa24:
    R1 = 0xABCDEF12
    RTS

# ---- VISA code, block 0 (short words 0x12D000..) ----
.visa 0x12D000
v23a:
    .op (0x08 << 40) | (31 << 33) | (1 << 26)        # JUMP (M8, I8) (DB)
    PX = DM(I1, M1)
    NOP
v23a_t:
    JUMP r23a
v23b:
    .op (0x08 << 40) | (31 << 33) | (1 << 26)
    NOP
    PX = DM(I1, M1)
v23b_t:
    JUMP r23b
v23c:
    .op (0x08 << 40) | (31 << 33) | (1 << 26)
    PX = PM(I9, M9)
    NOP
v23c_t:
    JUMP r23c
v23d:
    .op (0x09 << 40) | (31 << 33) | (9 << 27) | (1 << 26)    # JUMP (PC, 9) (DB)
    PX = DM(I1, M1)
    NOP
    JUMP r23d
v23e:
    .op (0x08 << 40) | (31 << 33) | (1 << 26)
    DM(I1, M1) = PX
    NOP
v23e_t:
    JUMP r23e
v23g:
    .op (0x08 << 40) | (31 << 33) | (1 << 26)
    R5 = DM(I1, M1)
    NOP
v23g_t:
    JUMP r23g
v23h:
    .op (0x08 << 40) | (31 << 33) | (1 << 26)
    .op 0x19 << 40                                    # RFRAME
    NOP
v23h_t:
    JUMP r23h

# each 15000024 case patches parcel 1 of "R1 = 0xABCDEF12" (0x0F01 0xABCD 0xEF12) to 0: the
# instruction then reads R1 = 0x0000EF12
.visa 0x12E000
v24a:
    R0 = 0
    DM(t24a + 1) = R0
t24a:
    R1 = 0xABCDEF12
    JUMP r24a
.visa 0x12E040
v24b:
    R0 = 0
    DM(t24b + 1) = R0
    DM(0x12E800) = R0
    DM(0x12E800) = R0
t24b:
    R1 = 0xABCDEF12
    JUMP r24b
.visa 0x12E080
v24c:
    R0 = 0
    DM(t24c + 1) = R0
    DM(0x12E800) = R0
t24c:
    R1 = 0xABCDEF12
    JUMP r24c
.visa 0x12E0C0
v24d:
    R0 = 0
    DM(t24d + 1) = R0
    CALL blk1
t24d:
    R1 = 0xABCDEF12
    JUMP r24d
.visa 0x12E100
v24e:
    R0 = 0
    DM(t24e + 1) = R0
    LCNTR = 2, DO t24e UNTIL LCE
t24e:
    R1 = 0xABCDEF12
    JUMP r24e
.visa 0x16C000                          # block 1
blk1:
    NOP
    NOP
    RTS

.checkrange 15000005: CURLCNTR = DM in block 2 with UART DMA in block 2 ends the loop early, 0, 1, 7999 @ AN 15000005 p.4 (model: the conflicting load is lost)
.check 15000005: the same loads from block 3 (no conflict) all take effect, 1, 8001 @ AN 15000005 workaround 1
.check 15000005: workaround 2 (load a data register, then CURLCNTR = R), 2, 8001 @ AN 15000005 workaround 2
.check 15000005: block 2 without DMA, 3, 8001 @ PGR 3 loop counter (no conflict)
.check 15000023: scenario 2: PX = DM in the first slot of a VISA JUMP (M8, I8) (DB) fails, 10, 0x0BAD0BAD @ AN 15000023 p.13 (model: always fails, register kept)
.check 15000023: the load in the second slot works (workaround 1), 11, 0x11223344 @ AN 15000023 workaround 1
.check 15000023: a PM-bus load (I9) in the first slot works (workaround 4), 12, 0x11223344 @ AN 15000023 workaround 4
.check 15000023: a PC-relative delayed branch is not affected, 13, 0x11223344 @ AN 15000023 ("nor PC-relative branch instructions")
.check 15000023: DM(I1, M1) = PX in the first slot fails (memory kept), 14, 0x11223344 @ AN 15000023 p.13 scenario 2 (model: store lost)
.check 15000023: the same sequence in ISA code is not affected, 15, 0x11223344 @ AN 15000023 ("When in VISA mode")
.check 15000023: scenario 1: 40-bit load (IMDW2) in the first slot fails (register kept), 16, 0x77 @ AN 15000023 p.13 scenario 1 (model)
.check 15000023: the same 40-bit load outside the slot, 17, 0x11223344 @ PGR 7 extended-precision normal word
.check 15000023: scenario 3: RFRAME in the first slot with IMDW2 keeps I6, 18, 0xC0180 @ AN 15000023 p.13 scenario 3 (model)
.check 15000023: RFRAME in the first slot still sets I7 = I6, 19, 0xC0180 @ PGR 9 RFRAME
.check 15000024: write into the next VISA instruction: the old instruction runs, 30, 0xABCDEF12 @ AN 15000024 p.14 example
.check 15000024: two writes to a non-VISA location of the block in between (workaround 1), 31, 0xEF12 @ AN 15000024 workaround 1
.check 15000024: one write in between is not enough (two-deep write FIFO), 32, 0xABCDEF12 @ AN 15000024 ("one of the two most recent writes")
.check 15000024: a call into block 1 code (block 0 idle two cycles, workaround 2), 33, 0xEF12 @ AN 15000024 workaround 2
.check 15000024: a loop in the block runs the patched instruction twice: still the old word (the write stays pending), 34, 0xABCDEF12 @ AN 15000024 ("subsequent execution ... may fail"; model: no block write or idle cycle in between)
.check 15000024: ISA (48-bit) code is not affected, 35, 0xEF12 @ AN 15000024 ("VISA instruction fetch mechanism")
