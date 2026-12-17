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
# Uses R4..R7, F4..F7 only.

.equ TN, 0xB7C00
.equ TN_CNT, TN + 0             # frames since the last class-A word
.data TN
.word 0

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
    DM(LK_CLA) = R5
    R6 = DM(LK_CLASEQ)
    R6 = R6 + 1
    DM(LK_CLASEQ) = R6
    R4 = 0
tn_st:
    DM(TN_CNT) = R4
    RTS
