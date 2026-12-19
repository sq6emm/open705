# src/tone.inc: tone module of the FM receiver (hook contract: head of dsp_rx.asm). Memory 0xB7C00..0xB7FFF, prefix TN_.
# Runs in every variant (it only reads the demodulator and writes the class-A status word); the capability bit 5 of the
# reply to 7E 00 says that it is present.
#
# WHAT ICOM'S DSP DOES (read from r1_306.lst, see tools/tonecheck.py for the tests):
#   * The FM demodulator 12b55e (called from 12b190) is a phase-locked loop: phase detector, loop filter (object b49a7,
#     call 12b6e9), one sin / cos pair per sample. The loop filter output of the last sample of a block is kept in the
#     stack frame (12b6f0: DM(-0xf,I6) = R0) and every 24th block (counter b4a8e, 12b761..12b76c) it is written as
#     class-A status word: bits 7..0 = min(|v| x 765.11, 255) (12b76f..12b79d: 0x443f471a, 0x437f0000), counter b2c37 + 1.
#     v is the PLL's instantaneous frequency in rad / sample: 765.11 = 48000 / (2 pi x 9.98): one count = 10 Hz, full scale
#     255 = 2.55 kHz. So class A is the (rectified) demodulated frequency, a sample of |audio + carrier offset| every 2 ms,
#     NOT the output of a tone detector. [I for the arithmetic; v = loop filter output: likely]
#   * There is no CTCSS decision in the DSP: nothing in the receive chain compares a tone level with a threshold. The tone
#     related receive code is a bank of 7 filter sets on the FM discriminator audio (12b85d, selected at 12b8b9 by word 61
#     bits 23..16 through the table b4cba, or set 5 when word 00 bit 17 is set; output buffer b4c52 -> the stream to the CPU,
#     12acd1 x 0.625) = a tone-frequency dependent filter in the data stream; whether the CPU closes the squelch from it
#     (word 01 bit 11 is the gate) is the CPU's business. This module therefore only REPORTS (class A) and does not gate.
#   * Word 00 bits 18 / 17 (extra FM audio filter, filter set 5) and the filter bank itself are NOT implemented here: the
#     bank was not decoded to the end (coefficients b4bac.., 7 sets), tone_rx leaves the audio unchanged.
#
# tone_rx: F0 = FM discriminator sample (0.30 at 5 kHz deviation = dphi x 0.4584, dphi in rad / sample) -> F0 unchanged.
# Every 96 frames (24 blocks of 4 frames, [I 12b761]) LK_CLA = 0xA0000000 | min(trunc(|dphi| x 765.11), 255) and LK_CLASEQ + 1.
# Uses R4..R7, F4..F7 only while the tone squelch is off (7E 0B kind 0); its detector below uses R1..R12 and I4.
#
# (PMR, 25Y / 25Z) RECEIVE TONE SQUELCH - OUR extension word 7E 0B hh ll (not ICOM's; every variant), dsp/CONTRACT.md section 7:
#   payload bits 15..12 kind: 0 off (default: everything above bit for bit as before), 1 CTCSS, 2 DCS normal, 3 DCS inverted, other = off;
#   bits 8..0: CTCSS = the tone index of ICOM's table TXCTCSS (word 61 bits 23..16: 0..50 = 67.0 .. 254.1 Hz, index 24 = 150.0 Hz; > 50 =
#   off), DCS = the 9-bit code (3 octal digits, word 61 bits 8..0): the 23-bit word = 1 0 0 + code and the Golay (23,12) parity 0xC75 in
#   bits 22..12, computed as src/tx.inc does, all 23 bits inverted for kind 3. A new 7E 0B starts the detector from rest, closed.
# Effect in FM demodulation only (DEMOD = 2): the speaker's AF gate (dsp_rx.asm s_neq: tn_gate) and the Bluetooth receive gate (board.inc
#   bt_out: tn_btg) stay closed unless the tone / code is detected - AND word 01 bit 11 / bit 21 as before. The 300 Hz high-pass of the FM
#   audio is unchanged (the tone is not heard). The USB AF tap (digi decoders) is not gated.
# Report: class-A word bit 8 = the tone squelch is active (kind != 0; the word is only written in FM), bit 9 = matched; on every change of
#   bit 9 the word is written at once (LK_CLASEQ + 1), besides the 96-frame word of ICOM's above.
# Detector (tone_rx, every FM frame while kind != 0; F0 unchanged):
#   the discriminator averaged over 16 frames (3 kHz; nulls at 3, 6 .. kHz), a 2nd-order Butterworth low pass 300 Hz at 3 kHz (DF2T: b0 = b2 =
#   K^2 n, b1 = 2 b0, a1 = 2 (K^2 - 1) n, a2 = (1 - sqrt2 K + K^2) n, K = tan(pi 300 / 3000), n = 1 / (1 + sqrt2 K + K^2)), every second output
#   = one sample x at 1500 Hz, less its slow mean (one pole, 1/512 a sample: carrier offset and DCS's DC). Units: 0.30 = 5 kHz, 6.0e-5 a Hz of deviation.
#   CTCSS: two Goertzel filters, coefficient 2 cos(w), w = 2 pi f / 1500 = 8 pi x TXCTCSS[index] (TXCTCSS = f / 6000), cos by its Taylor
#   series to x^8 (w <= 1.07 at 254.1 Hz: error < 1e-6, 1e-4 Hz); each 600 samples (0.4 s, bins 2.5 Hz wide), the second one half a window later: a
#   decision every 0.2 s on P = |X|^2 and S = sum x^2 of the window: P / (300 S) = the tone's share of the power (1.0 = the tone alone),
#   P / 90000 = A^2 (A = the tone's amplitude). Opens at share >= 0.35 and A >= 0.009 (150 Hz deviation), stays open at share >= 0.1 and
#   A >= 0.006 (100 Hz); one failed decision closes. An adjacent tone (67.0 / 69.3: 0.92 bins) leaks < 0.01 of its power into the bin.
#   DCS: slicer at 0 (a 1 = negative deviation: src/tx.inc tx_dtcs sends the NEGATED level), a bit clock of 134.4 / 1500 a sample whose phase
#   moves 0.15 of its error towards every transition (DPLL), the bit taken at phase 0.5 into a 23-bit register (LSB first). The register
#   equal to the word twice within 600 samples (0.4 s; the word repeats every 23 bits = 256 samples) opens; 750 samples (0.5 s) without
#   an equal register close.
# Cost: about 10 instructions a frame + 25 every 16th + about 60 every 32nd frame, 3 with kind 0 (tools/tonecheck.py tsqlbudget).

.equ TN, 0xB7C00
.equ TN_CNT, TN + 0             # frames since the last class-A word
.equ TN_KIND, TN + 1            # (PMR) 7E 0B kind: 0 off, 1 CTCSS, 2 DCS normal, 3 DCS inverted
.equ TN_COEF, TN + 2            # CTCSS: the Goertzel coefficient 2 cos(w) (float)
.equ TN_DCW, TN + 3             # DCS: the 23-bit word to find
.equ TN_OPEN, TN + 4            # 1 = the tone / code is detected
.equ TN_FL, TN + 5              # class-A bits: 0x100 active | 0x200 matched (0 while off)
.equ TN_LP1, TN + 6             # low pass state s1, s2 (float)
.equ TN_LP2, TN + 7
.equ TN_ACC, TN + 8             # sum of the low pass output over the 32 frames of one 1500 Hz sample (float)
.equ TN_DC, TN + 9              # frames in TN_ACC
.equ TN_DM, TN + 10             # the slow mean of the 1500 Hz samples (float)
.equ TN_HALF, TN + 11           # 3 kHz samples: 1 = the next one is a 1500 Hz sample
.equ TN_GA, TN + 16             # Goertzel A: s1, s2 (float), samples in the window, sum x^2 (float)
.equ TN_GB, TN + 20             # Goertzel B: the same, started half a window later
.equ TN_DPH, TN + 24            # DCS bit clock phase 0..1 (float)
.equ TN_DPREV, TN + 25          # DCS: the last slicer output 0 / 1
.equ TN_DREG, TN + 26           # DCS: the last 23 bits (the newest in bit 22)
.equ TN_DAGE, TN + 27           # DCS: 1500 Hz samples since the register last equalled the word (30000 = never)
.equ TN_DBP, TN + 28            # the last CTCSS decision's P and S (float; debug, --dw)
.equ TN_DBS, TN + 29
.data TN
.word 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
.word 0, 0, 300, 0, 0, 0, 0, 0, 0, 0, 0, 30000, 0, 0

tone_rx:
    R4 = DM(TN_CNT)
    R4 = R4 + 1
    R5 = 96
    COMP(R4, R5)
    IF LT JUMP tn_st
    F4 = ABS F0
    F5 = 1669.1                 # 765.11 / 0.4584: |dphi| x 765.11
    F4 = F4 * F5
    F5 = 255.0
    F4 = MIN(F4, F5)
    R5 = TRUNC F4               # ICOM: TRUNC [I 12b78d]
    R6 = 0xA0000000
    R5 = R5 OR R6
    R6 = DM(TN_FL)              # (PMR) bits 9..8 of the tone squelch (0 while off)
    R5 = R5 OR R6
    DM(LK_CLA) = R5
    R6 = DM(LK_CLASEQ)
    R6 = R6 + 1
    DM(LK_CLASEQ) = R6
    R4 = 0
tn_st:
    DM(TN_CNT) = R4
    R4 = DM(TN_KIND)            # (PMR) the tone squelch detector; nothing more while off
    COMP(R4, R13)
    IF EQ RTS
    # the detector may use R1..R12, I4 (nothing of the FM path is live in them here: the caller reloads all after tone_rx); F0 is kept
    F7 = DM(TN_ACC)             # 16 frames averaged = a sample at 3 kHz
    F7 = F7 + F0
    R4 = DM(TN_DC)
    R4 = R4 + 1
    R5 = 16
    COMP(R4, R5)
    IF GE JUMP tn_d3
    DM(TN_ACC) = F7
    DM(TN_DC) = R4
    RTS
tn_d3:                          # 3 kHz: the 300 Hz low pass (DF2T); every second output = a sample at 1500 Hz
    DM(TN_ACC) = R13
    DM(TN_DC) = R13
    F5 = 0.0625
    F7 = F7 * F5
    F4 = DM(TN_LP1)
    F5 = 6.745527389e-02
    F6 = F5 * F7
    F6 = F6 + F4                # y = b0 x + s1
    F8 = 1.349105478e-01
    F8 = F8 * F7
    F4 = DM(TN_LP2)
    F8 = F8 + F4
    F4 = -1.142980503e+00
    F4 = F4 * F6
    F8 = F8 - F4
    DM(TN_LP1) = F8             # s1 = b1 x - a1 y + s2
    F8 = F5 * F7
    F4 = 4.128015981e-01
    F4 = F4 * F6
    F8 = F8 - F4
    DM(TN_LP2) = F8             # s2 = b2 x - a2 y
    R4 = DM(TN_HALF)
    R5 = 1
    R4 = R4 XOR R5
    DM(TN_HALF) = R4
    COMP(R4, R13)
    IF NE RTS
    F7 = PASS F6
tn_dec:                         # one sample at 1500 Hz
    F4 = DM(TN_DM)
    F5 = F7 - F4
    F6 = 0.001953125
    F5 = F5 * F6
    F4 = F4 + F5
    DM(TN_DM) = F4
    F7 = F7 - F4                # x' = the sample less its slow mean (kept in F7 through tn_gz)
    R4 = DM(TN_KIND)
    R5 = 1
    COMP(R4, R5)
    IF NE JUMP tn_dcs
    I4 = TN_GA
    CALL tn_gz
    I4 = TN_GB
    CALL tn_gz
    RTS

tn_gz:                          # one Goertzel step, I4 = its state; F7 = x' (kept); uses R1..R6, R8..R10
    F1 = DM(0, I4)
    F2 = DM(1, I4)
    F3 = DM(TN_COEF)
    F4 = F3 * F1
    F4 = F4 - F2
    F4 = F4 + F7                # s0 = x + c s1 - s2
    DM(1, I4) = F1
    DM(0, I4) = F4
    F5 = DM(3, I4)
    F6 = F7 * F7
    F5 = F5 + F6
    DM(3, I4) = F5
    R6 = DM(2, I4)
    R6 = R6 + 1
    R8 = 600
    COMP(R6, R8)
    IF GE JUMP tg_d
    DM(2, I4) = R6
    RTS
tg_d:                           # end of the window: P = s1^2 + s2^2 - c s1 s2, S = sum x^2
    F8 = F4 * F4
    F9 = F1 * F1
    F8 = F8 + F9
    F9 = F4 * F1
    F9 = F9 * F3
    F8 = F8 - F9
    DM(0, I4) = R13
    DM(1, I4) = R13
    DM(2, I4) = R13
    DM(3, I4) = R13
    DM(TN_DBP) = F8
    DM(TN_DBS) = F5
    R6 = DM(TN_OPEN)
    F9 = 105.0                  # closed: P >= 0.35 x 300 S
    F10 = 7.29                  # and P >= (0.009 x 300)^2 (A >= 150 Hz)
    COMP(R6, R13)
    IF EQ JUMP tg_t
    F9 = 30.0                   # open: P >= 0.1 x 300 S
    F10 = 3.24                  # and A >= 100 Hz
tg_t:
    F9 = F9 * F5
    R6 = PASS R13
    COMP(F8, F9)
    IF LT JUMP tn_set
    COMP(F8, F10)
    IF LT JUMP tn_set
    R6 = 1
    JUMP tn_set

tn_dcs:                         # F7 = x'
    R12 = -1                    # the decision of this sample: -1 none, 0 close, 1 open
    R5 = DM(TN_DAGE)
    R5 = R5 + 1
    R6 = 30000
    R5 = MIN(R5, R6)
    DM(TN_DAGE) = R5
    R4 = PASS R13
    R5 = 1
    COMP(F7, F13)
    IF LT R4 = PASS R5          # the slicer: a 1 = negative deviation
    F5 = DM(TN_DPH)
    F6 = 0.0896                 # 134.4 / 1500
    F8 = F5 + F6
    F9 = 0.5
    COMP(F5, F9)
    IF GE JUMP td_nc
    COMP(F8, F9)
    IF LT JUMP td_nc
    R7 = DM(TN_DREG)            # the bit centre: the bit into the register
    R7 = LSHIFT R7 BY -1
    R9 = 0x400000
    COMP(R4, R13)
    IF NE R7 = R7 OR R9
    DM(TN_DREG) = R7
    R9 = DM(TN_DCW)
    COMP(R7, R9)
    IF NE JUMP td_nc
    R10 = DM(TN_DAGE)
    DM(TN_DAGE) = R13
    R11 = 600
    R9 = 1
    COMP(R10, R11)
    IF LT R12 = PASS R9         # the second word within 0.4 s: open
td_nc:
    F11 = 1.0
    COMP(F8, F11)
    IF GE F8 = F8 - F11
    R6 = DM(TN_DPREV)
    DM(TN_DPREV) = R4
    COMP(R4, R6)
    IF EQ JUMP td_nt
    F9 = 0.0448                 # a transition: it lies half a sample before this one on average; the phase there should be 0
    F10 = F8 - F9
    F9 = 0.5
    COMP(F10, F9)
    IF GE F10 = F10 - F11
    F9 = -0.5
    COMP(F10, F9)
    IF LT F10 = F10 + F11
    F9 = 0.15
    F10 = F10 * F9
    F8 = F8 - F10
    COMP(F8, F13)
    IF LT F8 = F8 + F11
    COMP(F8, F11)
    IF GE F8 = F8 - F11
td_nt:
    DM(TN_DPH) = F8
    R6 = PASS R12
    COMP(R12, R13)
    IF GT JUMP tn_set
    R5 = DM(TN_DAGE)
    R6 = 750
    COMP(R5, R6)
    IF LE RTS
    R6 = PASS R13               # 0.5 s without the word: closed
    JUMP tn_set

tn_set:                         # R6 = the new decision 0 / 1: on a change TN_OPEN, TN_FL and the class-A word at once (uses R4, R5, R9)
    R4 = DM(TN_OPEN)
    COMP(R4, R6)
    IF EQ RTS
    DM(TN_OPEN) = R6
    R4 = LSHIFT R6 BY 9
    R5 = 0x100
    R4 = R4 OR R5
    DM(TN_FL) = R4
    R5 = DM(LK_CLA)
    R9 = 0xFFFFFCFF
    R5 = R5 AND R9
    R5 = R5 OR R4
    DM(LK_CLA) = R5
    R5 = DM(LK_CLASEQ)
    R5 = R5 + 1
    DM(LK_CLASEQ) = R5
    RTS

tn_cmd:                         # (PMR) 7E 0B hh ll: the tone squelch (head of this file). Jumped to from dsp_rx.asm ext_cmd for a 7E word with
                                # sub-function R4 != 00 / 04 (no cost for any other word); keeps R0, R2, R3, R6
    R5 = 0x0B
    COMP(R4, R5)
    IF NE RTS
    R4 = LSHIFT R3 BY -12
    R5 = 0xF
    R4 = R4 AND R5              # kind
    R7 = 0x1FF
    R7 = R3 AND R7              # index / code
    R5 = 3
    COMP(R4, R5)
    IF GT JUMP tc_off
    R5 = 1
    COMP(R4, R5)
    IF NE JUMP tc_dcs
    R5 = 50
    COMP(R7, R5)
    IF GT JUMP tc_off
    I4 = R7
    MODIFY(I4, TXCTCSS)         # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F8 = DM(0, I4)              # f / 6000
    F9 = 25.132741229           # 8 pi: w = 2 pi f / 1500 = 8 pi x (f / 6000)
    F8 = F8 * F9
    F8 = F8 * F8                # w^2
    F9 = 2.48015873e-05         # cos w = 1 - w^2 / 2 + w^4 / 24 - w^6 / 720 + w^8 / 40320
    F9 = F9 * F8
    F10 = -1.388888889e-03
    F9 = F9 + F10
    F9 = F9 * F8
    F10 = 4.166666667e-02
    F9 = F9 + F10
    F9 = F9 * F8
    F10 = -0.5
    F9 = F9 + F10
    F9 = F9 * F8
    F10 = 1.0
    F9 = F9 + F10
    F9 = F9 + F9
    DM(TN_COEF) = F9
    JUMP tc_st
tc_off:
    R4 = PASS R13
    JUMP tc_st
tc_dcs:
    COMP(R4, R13)
    IF EQ JUMP tc_st
    R5 = 0x800                  # the DCS word as src/tx.inc builds it (td_l)
    R1 = R7 OR R5
    R9 = PASS R1                # the 12 data bits
    R12 = 0xC75
    R10 = 0x800
    LCNTR = 11, DO tc_l UNTIL LCE
    R5 = R1 AND R10
    COMP(R5, R13)
    IF NE R1 = R1 XOR R12
tc_l:
    R1 = R1 + R1
    R5 = R1 AND R10
    COMP(R5, R13)
    IF NE R1 = R1 XOR R12
    R1 = LSHIFT R1 BY 12
    R1 = R1 OR R9
    R5 = 3
    COMP(R4, R5)
    IF EQ R1 = NOT R1
    R5 = 0x7FFFFF
    R1 = R1 AND R5
    DM(TN_DCW) = R1
tc_st:
    DM(TN_KIND) = R4
    R5 = PASS R13
    R9 = 0x100
    COMP(R4, R13)
    IF NE R5 = PASS R9
    DM(TN_FL) = R5
    DM(TN_OPEN) = R13
    DM(TN_LP1) = R13
    DM(TN_LP2) = R13
    DM(TN_ACC) = R13
    DM(TN_DC) = R13
    DM(TN_DM) = R13
    DM(TN_HALF) = R13
    I4 = TN_GA
    LCNTR = 4, DO tc_z UNTIL LCE
    DM(I4, M1) = R13
tc_z:
    DM(I4, M1) = R13
    R5 = 300
    DM(TN_GB + 2) = R5          # B decides half a window after A
    DM(TN_DPH) = R13
    DM(TN_DPREV) = R13
    DM(TN_DREG) = R13
    R5 = 30000
    DM(TN_DAGE) = R5
    RTS

tn_gate:                        # (PMR) dsp_rx.asm s_neq: F5 = the AF gate target DM(MUTET), 0.0 while the tone squelch holds it (uses R4, R7)
    F5 = DM(MUTET)
    R4 = DM(TN_KIND)
    COMP(R4, R13)
    IF EQ RTS
    R4 = DM(DEMOD)
    R7 = 2
    COMP(R4, R7)
    IF NE RTS
    R4 = DM(TN_OPEN)
    COMP(R4, R13)
    IF EQ F5 = PASS F13
    RTS

tn_btg:                         # (PMR) board.inc bt_out: R5 = 0 while the tone squelch holds the headset's receive audio (uses R7, R8)
    R5 = 1
    R7 = DM(TN_KIND)
    COMP(R7, R13)
    IF EQ RTS
    R7 = DM(DEMOD)
    R8 = 2
    COMP(R7, R8)
    IF NE RTS
    R5 = DM(TN_OPEN)
    RTS
