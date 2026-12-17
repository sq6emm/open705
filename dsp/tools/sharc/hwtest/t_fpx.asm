# Arithmetic exception interrupts and the unaligned long-word check.
# FIXI / FLTOI / FLTUI / FLTII (PGR table B-2 numbers 33-36, IMASK bits 23-26 table A-12; ALU and
# multiplier sources tables 3-10 / 3-11 p.3-43): latched when a computation sets its sticky bit
# (AOS/MOS, AVS/MVS, AUS/MUS, AIS/MIS) from 0 to 1; a set sticky bit hides a reoccurrence until the
# program clears it (PGR A-21); masked, the IRPTL bit is still latched. A float multiply overflow
# sets MVS, not MOS (PGR 11 "Fn = Fx * Fy": MVS sticky, MOS no effect).
# U64MAE: an odd normal-word address with LW sets STKYx.U64MA and latches IICDI (PGR 7-25, A-7).
.equ RES, 0xC0000
.run -n 20000
.vector 33, isr_fix
.vector 34, isr_ovf
.vector 35, isr_unf
.vector 36, isr_inv
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: 245.76 MHz
    R10 = 0;  R11 = 1;  R12 = 0;  R13 = 0;  R14 = 0
    BIT CLR STKYX 0x3E7                     # AUS AVS AOS AIS MOS MVS MUS MIS
    BIT SET IMASK 0x07800000                # FIXI FLTOI FLTUI FLTII
    BIT SET MODE1 0x1000                    # IRPTEN
    R0 = 0x7FFFFFFF;  R1 = 1
    R2 = R0 + R1;  NOP;  NOP                # fixed-point overflow: AOS 0 -> 1, FIXI
    R2 = R0 + R1;  NOP;  NOP                # AOS still set: no second FIXI
    DM(RES + 0) = R10
    BIT CLR STKYX 4                         # the ISR's job (PGR 3-43 listing 3-7)
    R2 = R0 + R1;  NOP;  NOP
    DM(RES + 1) = R10
    F3 = 0x7F7FFFFF;  F4 = F3 + F3;  NOP;  NOP      # float overflow: AVS, FLTOI
    F5 = 0x1E3CE508;  F6 = F5 * F5;  NOP;  NOP      # 1e-20 squared, denormal: MUS, FLTUI
    F7 = 0x7F800000;  F8 = F7 - F7;  NOP;  NOP      # inf - inf: AIS, FLTII
    DM(RES + 2) = R12;  DM(RES + 3) = R13;  DM(RES + 4) = R14
    F9 = F3 * F3;  NOP;  NOP                        # float multiply overflow: MVS 0 -> 1, FLTOI again
    R0 = STKYX;  DM(RES + 5) = R0
    DM(RES + 6) = R12
    # masked: the IRPTL bit is latched, nothing is taken
    BIT CLR IMASK 0x07800000
    BIT CLR STKYX 4
    R0 = 0x7FFFFFFF
    R2 = R0 + R1;  NOP;  NOP
    R0 = IRPTL;  DM(RES + 7) = R0
    DM(RES + 8) = R10
    BIT CLR IRPTL 0x00800000
    # the program's own write of a sticky bit raises nothing
    BIT CLR STKYX 4
    BIT SET IMASK 0x00800000
    BIT SET STKYX 4;  NOP;  NOP
    DM(RES + 9) = R10
    R0 = IRPTL;  DM(RES + 10) = R0
    BIT CLR IMASK 0x07800000
    # U64MAE
    R0 = STKYX;  DM(RES + 11) = R0
    BIT SET MODE2 0x200000
    R2 = 5;  R3 = 6
    DM(0x92002) = R2 (LW)                   # even address: aligned
    R0 = STKYX;  DM(RES + 12) = R0
    R0 = IRPTL;  DM(RES + 13) = R0
    DM(0x92003) = R2 (LW)                   # odd address: unaligned
    R0 = STKYX;  DM(RES + 14) = R0
    R0 = IRPTL;  DM(RES + 15) = R0
    BIT CLR MODE2 0x200000
    BIT CLR STKYX 0x100000
    R4 = DM(0x92003) (LW)                   # U64MAE off: no flag
    R0 = STKYX;  DM(RES + 16) = R0
    # underflow below the denormal range (the exact result's exponent < -126, rounded to 0)
    BIT CLR STKYX 0x3E7
    F5 = 1e-30;  F6 = F5 * F5               # 1e-60: MU, MUS
    R0 = ASTATX;  DM(RES + 17) = R0
    R0 = STKYX;  DM(RES + 18) = R0
    BIT CLR STKYX 0x3E7
    R7 = 0;  F6 = F7 * F5                   # a zero input: no underflow
    R0 = ASTATX;  DM(RES + 19) = R0
    R0 = STKYX;  DM(RES + 20) = R0
    BIT CLR STKYX 0x3E7
    F5 = 1.0;  R1 = -200;  F6 = SCALB F5 BY R1     # 2^-200: AZ, AUS
    R0 = STKYX;  DM(RES + 21) = R0
    IDLE

isr_fix:
    R10 = R10 + R11
    RTI
isr_ovf:
    R12 = R12 + R11
    RTI
isr_unf:
    R13 = R13 + R11
    RTI
isr_inv:
    R14 = R14 + R11
    RTI

.check FIXI on the AOS 0->1 edge, once while AOS stays set, 0, 1 @ PGR table B-2 + A-21
.check FIXI again after the program cleared AOS, 1, 2 @ PGR A-21 + 3-43 listing 3-7
.check FLTOI from an ALU float overflow (AVS), 2, 1 @ PGR table B-2 + table 3-10
.check FLTUI from a multiplier float underflow (MUS), 3, 1 @ PGR table B-2 + table 3-11
.check FLTII from an invalid ALU float operation (AIS), 4, 1 @ PGR table B-2 + table 3-10
.check float multiply overflow sets MVS and not MOS, 5, 0x80, 0xC0 @ PGR 11 Fn = Fx * Fy + 24050
.check FLTOI again on the MVS edge (AVS was already set), 6, 2 @ PGR table B-2 + A-21
.check masked: FIXI latched in IRPTL (bit 23), 7, 0x00800000, 0x00800000 @ PGR table A-12
.check masked: not taken, 8, 2 @ PGR table A-12
.check a program write of STKYx.AOS raises nothing (count), 9, 2 @ PGR A-21 (model choice: exceptions only)
.check a program write of STKYx.AOS raises nothing (IRPTL), 10, 0, 0x00800000 @ PGR A-21 (model choice)
.check U64MA clear before, 11, 0, 0x100000 @ PGR A STKYx bit 20
.check LW at an even normal-word address: no U64MA, 12, 0, 0x100000 @ PGR 7-25
.check LW at an even normal-word address: no IICDI, 13, 0, 0x4 @ PGR 7-25
.check LW at an odd normal-word address: STKYx.U64MA, 14, 0x100000, 0x100000 @ PGR 7-25 + A STKYx bit 20
.check LW at an odd normal-word address: IICDI latched, 15, 0x4, 0x4 @ PGR 7-25 + table B-2
.check U64MAE off: odd LW leaves U64MA clear, 16, 0, 0x100000 @ PGR A-7 table A-2 MODE2 bit 21
.check float multiply rounded to zero from non-zero inputs: MU, 17, 0x100, 0x100 @ PGR 11-57 Fn = Fx * Fy (MU: unbiased exponent < -126)
.check float multiply rounded to zero from non-zero inputs: MUS, 18, 0x100, 0x100 @ PGR 11-57 STKY MUS
.check float multiply with a zero input: no MU, 19, 0, 0x100 @ PGR 11-57
.check float multiply with a zero input: no MUS, 20, 0, 0x100 @ PGR 11-57
.check SCALB below the denormal range: AUS, 21, 1, 1 @ PGR 11-34 Fn = SCALB Fx BY Ry (AZ: denormal; AUS)
