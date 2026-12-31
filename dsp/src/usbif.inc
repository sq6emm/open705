# USB IF output.  The 129-tap Q18 prototype coefficients are represented exactly
# as floats; only one component is filtered on each frame of the 12 kHz mixer.
.equ UIF, 0xB6500
.equ UIF_MODE, UIF + 0
.equ UIF_ACTIVE, UIF + 1
.equ UIF_POS, UIF + 2
.equ UIF_PHASE, UIF + 3
.equ UIF_AF, UIF + 4
.equ UIF_ENV, UIF + 5
.equ UIF_GAIN, UIF + 6
.equ UIF_ABSI, UIF + 7
.equ UIF_COEF, 0xB6540
.equ UIF_I, 0xB6600
.equ UIF_Q, 0xB6800
.equ UIF_TAPS, 129

.data UIF
.zero 8
.data UIF_COEF
.word 0x00000000, 0x00000000, 0x36800000, 0x00000000, 0xB7A00000, 0xB6800000, 0x38300000, 0x37C00000
.word 0xB8980000, 0xB8880000, 0x38D00000, 0x39100000, 0xB8E00000, 0xB97C0000, 0x38A80000, 0x39C20000
.word 0x00000000, 0xBA060000, 0xB9240000, 0x3A290000, 0x39D40000, 0xBA410000, 0xBA440000, 0x3A410000
.word 0x3A9B8000, 0xBA1B0000, 0xBADD0000, 0x39860000, 0x3B100000, 0x39A80000, 0xBB2D4000, 0xBA990000
.word 0x3B400000, 0x3B158000, 0xBB400000, 0xBB6DC000, 0x3B254000, 0x3BA82000, 0xBACF0000, 0xBBD9E000
.word 0x00000000, 0x3C031000, 0x3B160000, 0xBC12B000, 0xBBAE0000, 0x3C174000, 0x3C13D000, 0xBC0BB000
.word 0xBC5A6000, 0x3BD46000, 0x3C93E800, 0xBB310000, 0xBCBC4000, 0xBB5B8000, 0x3CE41000, 0x3C4CA000
.word 0xBD047800, 0xBCD80800, 0x3D144800, 0x3D49D400, 0xBD206C00, 0xBDC6FC00, 0x3D281000, 0x3EA16C00
.word 0x3EEAAA80, 0x3EA16C00, 0x3D281000, 0xBDC6FC00, 0xBD206C00, 0x3D49D400, 0x3D144800, 0xBCD80800
.word 0xBD047800, 0x3C4CA000, 0x3CE41000, 0xBB5B8000, 0xBCBC4000, 0xBB310000, 0x3C93E800, 0x3BD46000
.word 0xBC5A6000, 0xBC0BB000, 0x3C13D000, 0x3C174000, 0xBBAE0000, 0xBC12B000, 0x3B160000, 0x3C031000
.word 0x00000000, 0xBBD9E000, 0xBACF0000, 0x3BA82000, 0x3B254000, 0xBB6DC000, 0xBB400000, 0x3B158000
.word 0x3B400000, 0xBA990000, 0xBB2D4000, 0x39A80000, 0x3B100000, 0x39860000, 0xBADD0000, 0xBA1B0000
.word 0x3A9B8000, 0x3A410000, 0xBA440000, 0xBA410000, 0x39D40000, 0x3A290000, 0xB9240000, 0xBA060000
.word 0x00000000, 0x39C20000, 0x38A80000, 0xB97C0000, 0xB8E00000, 0x39100000, 0x38D00000, 0xB8880000
.word 0xB8980000, 0x37C00000, 0x38300000, 0xB6800000, 0xB7A00000, 0x00000000, 0x36800000, 0x00000000
.word 0x00000000

uif_cmd:                        # 7E 0F 00 mm, mm = 0 AF / 1 IF
    R4 = 0x7E
    COMP(R6, R4)
    IF NE RTS
    R4 = LSHIFT R3 BY -8
    R5 = 0xFFFF
    R4 = R4 AND R5
    R5 = 0x0F00
    COMP(R4, R5)
    IF NE RTS
    R5 = 0xFF
    R4 = R3 AND R5
    R5 = 1
    COMP(R4, R5)
    IF GT RTS
    DM(UIF_MODE) = R4
    DM(UIF_ACTIVE) = R13
    RTS

uif_sample:                     # F0 = AF in, USB sample out; R13 / M1 preserved
    R4 = DM(UIF_MODE)
    COMP(R4, R13)
    IF EQ RTS
    R4 = DM(TXF)
    COMP(R4, R13)
    IF EQ JUMP uif_receive
    DM(TONE_U) = R13
    JUMP uif_silent
uif_receive:
    R4 = DM(DEMOD)
    R5 = 4
    COMP(R4, R5)
    IF EQ JUMP uif_wfm
    R4 = DM(RXON)
    COMP(R4, R13)
    IF EQ JUMP uif_silent
    R4 = DM(HZERO)
    COMP(R4, R13)
    IF NE JUMP uif_silent
    F4 = DM(FADE)
    COMP(F4, F13)
    IF LE JUMP uif_silent
    R4 = DM(UIF_ACTIVE)
    COMP(R4, R13)
    IF NE JUMP uif_run
    I4 = UIF_I
    I5 = UIF_Q
    LCNTR = 2 * UIF_TAPS, DO uif_clear UNTIL LCE
    DM(I4, M1) = R13
uif_clear:
    DM(I5, M1) = R13
    R4 = 1
    DM(UIF_ACTIVE) = R4
    DM(UIF_POS) = R13
    DM(UIF_PHASE) = R13
    DM(UIF_ENV) = R13
uif_run:
    R1 = DM(UIF_POS)
    R1 = R1 - 1
    IF GE JUMP uif_pos_ok
    R1 = UIF_TAPS - 1
uif_pos_ok:
    DM(UIF_POS) = R1
    R8 = -31
    R2 = 0xFFFFFF00
    R4 = DM(XI_RAW)
    R4 = R4 AND R2
    F4 = FLOAT R4 BY R8
    F5 = ABS F4
    DM(UIF_ABSI) = F5
    R5 = UIF_I
    R5 = R5 + R1
    I4 = R5
    NOP
    NOP
    DM(0, I4) = F4
    MODIFY(I4, UIF_TAPS)
    NOP
    NOP
    DM(0, I4) = F4
    R4 = DM(XQ_RAW)
    R4 = R4 AND R2
    F4 = FLOAT R4 BY R8
    R5 = UIF_Q
    R5 = R5 + R1
    I4 = R5
    NOP
    NOP
    DM(0, I4) = F4
    MODIFY(I4, UIF_TAPS)
    NOP
    NOP
    DM(0, I4) = F4
    F4 = ABS F4
    F5 = DM(UIF_ABSI)
    F4 = MAX(F4, F5)
    F5 = DM(UIF_ENV)
    F6 = 0.99993056             # broadband peak detector, 300 ms release
    F5 = F5 * F6
    F5 = MAX(F5, F4)
    DM(UIF_ENV) = F5
    F6 = 0.0000091552734375     # 0.3 / 32768: bound gain on silence
    F5 = MAX(F5, F6)
    F7 = RECIPS F5
    F8 = 2.0
    F6 = F5 * F7
    F6 = F8 - F6
    F7 = F7 * F6
    F6 = F5 * F7
    F6 = F8 - F6
    F7 = F7 * F6
    F6 = 0.3
    F7 = F7 * F6
    DM(UIF_GAIN) = F7
    R4 = DM(UIF_PHASE)
    R5 = 1
    R5 = R4 AND R5
    COMP(R5, R13)
    IF EQ JUMP uif_use_i
    R5 = UIF_Q
    JUMP uif_fir
uif_use_i:
    R5 = UIF_I
uif_fir:
    R5 = R5 + R1
    I2 = R5
    I1 = UIF_COEF
    F8 = PASS F13
    F12 = PASS F13
    F0 = DM(I1, M1)
    F4 = DM(I2, M1)
    LCNTR = UIF_TAPS - 1, DO uif_fend UNTIL LCE
    F12 = F0 * F4, F8 = F8 + F12, F0 = DM(I1, M1)
uif_fend:
    F4 = DM(I2, M1)
    F12 = F0 * F4, F8 = F8 + F12
    F8 = F8 + F12
    R4 = DM(UIF_PHASE)
    R5 = 1
    COMP(R4, R5)
    IF EQ F8 = -F8
    R5 = 2
    COMP(R4, R5)
    IF EQ F8 = -F8
    R4 = R4 + 1
    R5 = 3
    R4 = R4 AND R5
    DM(UIF_PHASE) = R4
    F4 = DM(UIF_GAIN)
    F8 = F8 * F4
    F4 = DM(RXG)
    F8 = F8 * F4
    F4 = DM(FADE)
    F0 = F8 * F4
    RTS
uif_wfm:
    DM(UIF_ACTIVE) = R13
    RTS
uif_silent:
    DM(UIF_ACTIVE) = R13
    F0 = PASS F13
    RTS
