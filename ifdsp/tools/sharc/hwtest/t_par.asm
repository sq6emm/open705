# sasm.py forms added for the DSP examples (2026-11-23), executed on the model: multifunction
# multiply + add / subtract, type 1 (compute + DM and PM loads in one instruction: the compute
# reads the registers before the loads), type 3 with a compute (a store takes the register's
# value before the compute), shift immediates, FLOAT / FIX with a scale, RECIPS seed, LCNTR =
# ureg, float immediates and .float data (PGR ch. 4 "Instruction Set Types", 11-12; values from
# the PGR's definitions of each operation).
.equ RES, 0xC0000
.equ DATA, 0xC0100
.equ DATA2, 0xC0110
.data DATA
.float 7.0, 0.0
.data DATA2
.float 9.0, 0.0
.org 0x8C100
start:
    R0 = 0x14
    DM(0x2000) = R0
    F0 = 2.0
    F4 = 3.0
    F8 = 10.0
    F12 = 1.5
    F1 = F0 * F4, F9 = F8 + F12
    DM(RES + 0) = F1
    DM(RES + 1) = F9
    F2 = F0 * F4, F10 = F8 - F12
    DM(RES + 2) = F2
    DM(RES + 3) = F10
    I0 = DATA
    M0 = 1
    I8 = DATA2
    M8 = 1
    F8 = F0 * F4, F12 = F8 + F12, F0 = DM(I0, M0), F4 = PM(I8, M8)
    DM(RES + 4) = F8
    DM(RES + 5) = F12
    DM(RES + 6) = F0
    DM(RES + 7) = F4
    R0 = I0
    DM(RES + 8) = R0
    R0 = I8
    DM(RES + 9) = R0
    I1 = RES + 10
    M1 = 1
    F5 = 4.0
    F2 = 1.25
    F5 = F2 + F2, DM(I1, M1) = F5
    DM(RES + 11) = F5
    R1 = 0xF0
    R2 = LSHIFT R1 BY -4
    DM(RES + 12) = R2
    R2 = ASHIFT R1 BY 24
    R2 = ASHIFT R2 BY -28
    DM(RES + 13) = R2
    R2 = FEXT R1 BY 4:4
    DM(RES + 14) = R2
    R2 = BSET R1 BY 0
    DM(RES + 15) = R2
    R8 = -31
    R9 = 31
    R1 = 0x40000000
    F2 = FLOAT R1 BY R8
    DM(RES + 16) = F2
    R3 = FIX F2 BY R9
    DM(RES + 17) = R3
    F2 = 4.0
    F3 = RECIPS F2
    DM(RES + 18) = F3
    R5 = 5
    R6 = 0
    LCNTR = R5, DO lp UNTIL LCE
lp: R6 = R6 + 1
    DM(RES + 19) = R6
    F2 = -0.75
    F3 = ABS F2
    DM(RES + 20) = F3
    F4 = 0.5
    F3 = CLIP F3 BY F4
    DM(RES + 21) = F3
    BIT CLR MODE1 0x1000
    IDLE

.check multifunction Fm = Fx * Fy (2 x 3), 0, 0x40C00000 @ PGR 12 multifunction 0x18
.check multifunction Fa = Fx + Fy (10 + 1.5), 1, 0x41380000 @ PGR 12 multifunction 0x18
.check multifunction Fm = Fx * Fy with subtract, 2, 0x40C00000 @ PGR 12 multifunction 0x19
.check multifunction Fa = Fx - Fy (10 - 1.5), 3, 0x41080000 @ PGR 12 multifunction 0x19
.check type 1: the multiply uses F0 / F4 before the loads (6.0), 4, 0x40C00000 @ PGR 4 type 1
.check type 1: the add uses F8 before the multiply (10 + 1.5), 5, 0x41380000 @ PGR 4 type 1
.check type 1: DM(I0, M0) load (7.0), 6, 0x40E00000 @ PGR 4 type 1
.check type 1: PM(I8, M8) load (9.0), 7, 0x41100000 @ PGR 4 type 1
.check type 1: I0 post-modified, 8, 0xC0101 @ PGR 6 post-modify
.check type 1: I8 post-modified, 9, 0xC0111 @ PGR 6 post-modify
.check type 3 + compute: the store takes F5 before the compute (4.0), 10, 0x40800000 @ PGR 4 type 3
.check type 3 + compute: F5 = 1.25 + 1.25, 11, 0x40200000 @ PGR 4 type 3
.check LSHIFT by immediate -4, 12, 0xF @ PGR 12 shifter immediate
.check ASHIFT by immediate (sign kept), 13, 0xFFFFFFFF @ PGR 12 shifter immediate
.check FEXT 4:4, 14, 0xF @ PGR 12 FEXT
.check BSET by immediate, 15, 0xF1 @ PGR 12 BSET
.check FLOAT 0x40000000 BY -31 = 0.5, 16, 0x3F000000 @ PGR 11 FLOAT by
.check FIX 0.5 BY 31, 17, 0x40000000 @ PGR 11 FIX by
.checkrange RECIPS 4.0 seed ~ 0.25, 18, 0x3E7F0000, 0x3E810000 @ PGR 11 RECIPS
.check LCNTR = R5 loop runs 5 times, 19, 5 @ PGR 4 type 12 ureg form
.check ABS -0.75, 20, 0x3F400000 @ PGR 11 ABS
.check CLIP 0.75 BY 0.5, 21, 0x3F000000 @ PGR 11 CLIP
