# FIR and IIR accelerators (HWR rev 1.1 ch. 7, TCBs table 3-19 / 3-20, FIRCTL1/2 A-45/46,
# IIRCTL1/2 A-50/51): FIR decimation by RATIO + 1, interpolation with zero stuffing, 32-bit
# fixed point with the 80-bit result as three words; IIR biquad with the state saved back.
# TCBs: 13 words, CPxxx points at the last one (xxCTL2), as the model's validated FIR layout.
.equ RES, 0xC0000
.equ FIRCTL1, 0x5000
.equ CPFIR, 0x501C
.equ IIRCTL1, 0x5200
.equ CPIIR, 0x521C
.run -n 200000
# TCB A: decimation, N 1, W 2, RATIO 1 (M = 2), SRCEN
.data 0xC0300
.word 0, 1, 1, 0xC0400, 0xC0420, 2, 1, 0xC0420, 0xC0410, 4, 1, 0xC0410, 0x22004000
# TCB B: interpolation, N 2, W 4, RATIO 1 (L = 2), SRCEN | UPSAMP
.data 0xC0310
.word 0, 2, 1, 0xC0430, 0xC0450, 4, 1, 0xC0450, 0xC0440, 3, 1, 0xC0440, 0x6200C001
# TCB C: fixed point, N 2, W 1
.data 0xC0320
.word 0, 2, 1, 0xC0460, 0xC0470, 3, 1, 0xC0470, 0xC0468, 2, 1, 0xC0468, 0x00000001
# TCB D: IIR, 1 biquad, W 3
.data 0xC0330
.word 0, 7, 1, 0xC0480, 0xC04A0, 3, 1, 0xC04A0, 0xC0490, 3, 1, 0xC0490, 0x00008000
.data 0xC0400
.word 0x40000000                                        # 2.0
.data 0xC0410
.word 0x3F800000, 0x40000000, 0x40400000, 0x40800000    # 1 2 3 4
.data 0xC0430
.word 0x3F800000, 0x3F800000                            # 1 1
.data 0xC0440
.word 0x41200000, 0x3F800000, 0x40000000                # 10 | 1 2
.data 0xC0460
.word 0xFFFFFFFD, 1                                     # -3, 1
.data 0xC0468
.word 5, 7
.data 0xC0480
.word 0x3F800000, 0, 0x3F000000, 0, 0, 0, 0             # A0 1, A1 0, B1 0.5, A2 0, B2 0, D2, D1
.data 0xC0490
.word 0x3F800000, 0, 0                                  # impulse
.org 0x8C100
start:
    R0 = 0xC030C;  DM(CPFIR) = R0
    R0 = 0x101;    DM(FIRCTL1) = R0
    R0 = 0;        DM(FIRCTL1) = R0
    R0 = DM(0xC0420);  DM(RES + 0) = R0
    R0 = DM(0xC0421);  DM(RES + 1) = R0
    R0 = DM(0xC030B);  DM(RES + 2) = R0                 # IIFIR written back
    R0 = 0xC031C;  DM(CPFIR) = R0
    R0 = 0x101;    DM(FIRCTL1) = R0
    R0 = 0;        DM(FIRCTL1) = R0
    R0 = DM(0xC0450);  DM(RES + 3) = R0
    R0 = DM(0xC0451);  DM(RES + 4) = R0
    R0 = DM(0xC0452);  DM(RES + 5) = R0
    R0 = DM(0xC0453);  DM(RES + 6) = R0
    R0 = 0xC032C;  DM(CPFIR) = R0
    R0 = 0x3101;   DM(FIRCTL1) = R0                     # FIR_FXD, FIR_TC (signed)
    R0 = 0;        DM(FIRCTL1) = R0
    R0 = DM(0xC0470);  DM(RES + 7) = R0
    R0 = DM(0xC0471);  DM(RES + 8) = R0
    R0 = DM(0xC0472);  DM(RES + 9) = R0
    R0 = 0xC033C;  DM(CPIIR) = R0
    R0 = 0x501;    DM(IIRCTL1) = R0                     # IIR_EN, DMAEN, IIR_SS
    R0 = DM(0xC04A0);  DM(RES + 10) = R0
    R0 = DM(0xC04A1);  DM(RES + 11) = R0
    R0 = DM(0xC04A2);  DM(RES + 12) = R0
    R0 = DM(0xC0486);  DM(RES + 13) = R0                # D1 saved
    BIT CLR MODE1 0x1000
    IDLE

.check FIR decimation: y0 = 2 x[0], 0, 0x40000000 @ HWR 7-40 decimation + A-46 RATIO + 1
.check FIR decimation by 2: y1 = 2 x[2], 1, 0x40C00000 @ HWR 7-40 + A-46
.check FIR decimation: II advanced by W x M (circular), 2, 0xC0410, 0xFFFFF @ HWR 7-40 buffer size N - 1 + W M
.check FIR interpolation x2: y0 = x[n], 3, 0x3F800000 @ HWR 7-41 interpolation (L - 1 zeros)
.check FIR interpolation: y1 = x[n], 4, 0x3F800000 @ HWR 7-41
.check FIR interpolation: y2 = x[n+1], 5, 0x40000000 @ HWR 7-41
.check FIR interpolation: y3 = x[n+1], 6, 0x40000000 @ HWR 7-41
.check FIR fixed point signed: LSW of -16, 7, 0xFFFFFFF0 @ HWR 7 fixed-point data format (80-bit, 3 words)
.check FIR fixed point: MSW, 8, 0xFFFFFFFF @ HWR 7 fixed-point data format
.check FIR fixed point: 16-bit overflow word, 9, 0x0000FFFF @ HWR 7 fixed-point data format
.check IIR biquad impulse response: 1, 10, 0x3F800000 @ HWR 7-63 figure 7-10 TDF-II
.check IIR: 0.5, 11, 0x3F000000 @ HWR 7-63 + 7-66 coefficient order (b0 b1 -a1 b2 -a2)
.check IIR: 0.25, 12, 0x3E800000 @ HWR 7-63
.check IIR_SS: the state written back (dk1 = 0.125), 13, 0x3E000000 @ HWR A-50 IIR_SS + 7-68
