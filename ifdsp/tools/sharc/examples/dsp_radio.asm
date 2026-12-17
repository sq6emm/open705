# A small receiver for the IC-705 IF-DSP (ADSP-21478), tools/sharc/sasm.py syntax.
# Everything dsp_min.asm does (boot handshake, link, version replies), plus audio:
#   DFR_RXIF (the FPGA's receive IF: complex baseband around the dial, 48 kHz, L = Q, R = I,
#   24 bits left-justified in 32-bit I2S slots) on SPORT4 A from DAI_P01
#     -> demodulator chosen by the CPU's mode word (opcode 0x22 bits 23..16):
#        USB 00 / LSB 01: Weaver SSB (shift by -/+1500 Hz, 1.5 kHz low pass, shift back, real part)
#        CW 02 / CW-R 03: no shift, 1.5 kHz low pass, then the carrier at +/-600 Hz (the beat note)
#        AM 0A / 0B: envelope |z| of the low-passed baseband (RSQRTS + Newton), DC removed
#        FM 0C / 0D, DV 10: phase discriminator on the full 48 kHz band (RECIPS + Newton)
#        anything else: the I channel as it comes (IF pass-through)
#     -> AGC (attack ~1.3 ms, decay ~0.4 s), AF level from opcode 0x50 (byte 0, squared), muted
#        while the CPU's squelch bit (opcode 0x01 bit 11) is 0
#     -> DAX_DET1 (SPORT2 B to DAI_P13, I2S L) -> AK4951 IC251 -> speaker (the page's audio).
#   S-meter: the IF power, averaged, as the class-1 status word (field 25..16, 253 = S9 = -73 dBm
#   on HF with the emulator's DDC gain; dsp_mock.md 3), every 10 ms.
# One interrupt per 48 kHz frame (SPORT4 receive buffer not empty, P8I), IDLE in between.
# Build: tools/sharc/examples/build.sh  ->  build/dsp_radio.ldr
.equ HSK1_TICKS, 4800           # SPORT4 interrupts: ~0.1 s

# ---- state (block 1) --------------------------------------------------------------------------
.equ RD, 0xB2300
.equ XQ_RAW, RD + 0
.equ XI_RAW, RD + 1
.equ LR, RD + 2                 # 0: the next word is L (Q)
.equ PH1, RD + 3                # NCO 1 phase / step (32-bit, 2^32 = 48 kHz)
.equ ST1, RD + 4
.equ PH2, RD + 5
.equ ST2, RD + 6
.equ DEMOD, RD + 7              # 0 SSB / CW, 1 AM, 2 FM, 3 pass-through
.equ VOL, RD + 8
.equ MUTE, RD + 9
.equ PAVG, RD + 10
.equ ENV, RD + 11
.equ DCAVG, RD + 12
.equ FMPI, RD + 13
.equ FMPQ, RD + 14
.equ SMCNT, RD + 15
.equ UR, RD + 16
.equ ZI, RD + 17
.equ SMSEQ, RD + 18
.equ BQC, 0xB2340               # radio_tables.inc: 4 x (b0 b1 b2 a1 a2)
.equ BQS_I, 0xB2360             # biquad states s1 s2 x 4, I and Q
.equ BQS_Q, 0xB2368
.equ COSTAB, 0xB2400            # radio_tables.inc: cos(2 pi k / 256)

.data RD
.word 0, 0, 0, 0, 0x08000000, 0, 0x08000000, 0
.float 0.25, 1.0, 1.0e-12, 1.0e-4, 0.0, 0.0, 0.0
.word 0, 0, 0, 0
.data BQS_I
.zero 16

.vector 19, sp4_isr             # P8I = SPORT4 (PICR reset default, HWR table A-6)
.org 0x8C100
.entry start
start:
    CALL board_init
    CALL link_init
    M1 = 1
    R0 = 0x030189F0             # SPORT2: SPEN_B, SPTRAN, SLEN 32, I2S, as Icom's bits 15/16
    DM(SPCTL2) = R0
    DM(TXSP2B) = R13            # two words in the buffer for the first frame
    DM(TXSP2B) = R13
    R0 = 0x000189F1             # SPORT4: SPEN_A, receive, SLEN 32, I2S
    DM(SPCTL4) = R0
    BIT SET LIRPTL 0x1000       # P8I unmasked (LIRPTL bit 12)
    BIT SET MODE1 IRPTEN
main:
    IDLE
    JUMP main

sp4_isr:                        # every word in the SPORT4 receive buffer: L = Q, then R = I
    R0 = DM(SPCTL4)
    R1 = 0xC0000000             # DXS_A: receive buffer status
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ JUMP isrx
    R0 = DM(RXSP4A)
    R1 = DM(LR)
    COMP(R1, R13)
    IF NE JUMP isr_r
    DM(XQ_RAW) = R0
    R1 = 1
    DM(LR) = R1
    JUMP sp4_isr
isr_r:
    DM(XI_RAW) = R0
    DM(LR) = R13
    CALL sample
    JUMP sp4_isr
isrx:
    CALL link_poll
    RTI

sample:                         # one complex sample in XI_RAW / XQ_RAW -> one speaker sample
    R8 = -31
    R0 = DM(XI_RAW)
    F0 = FLOAT R0 BY R8         # xi in [-1, 1)
    R1 = DM(XQ_RAW)
    F1 = FLOAT R1 BY R8         # xq
    F2 = F0 * F0                # IF power for the S-meter, averaged over 256 samples
    F3 = F1 * F1
    F2 = F2 + F3
    F3 = DM(PAVG)
    F2 = F2 - F3
    F4 = 0.00390625
    F2 = F2 * F4
    F3 = F3 + F2
    DM(PAVG) = F3
    R4 = DM(DEMOD)
    R5 = 2
    COMP(R4, R5)
    IF EQ JUMP s_fm
    R5 = 3
    COMP(R4, R5)
    IF EQ JUMP s_agc            # pass-through: F0 = xi
    R10 = DM(PH1)               # z = x * exp(-j ph1)
    CALL nco
    R9 = DM(ST1)
    R10 = R10 + R9
    DM(PH1) = R10
    F2 = F0 * F11
    F3 = F1 * F12
    F2 = F2 + F3                # zr = xi cos + xq sin
    F3 = F1 * F11
    F4 = F0 * F12
    F3 = F3 - F4                # zi = xq cos - xi sin
    DM(ZI) = F3
    F0 = PASS F2
    I1 = BQC
    I2 = BQS_I
    CALL bq4                    # 1.5 kHz low pass of zr
    DM(UR) = F0
    F0 = DM(ZI)
    I1 = BQC
    I2 = BQS_Q
    CALL bq4                    # and of zi
    F1 = PASS F0                # ui
    F0 = DM(UR)                 # ur
    R4 = DM(DEMOD)
    COMP(R4, R13)
    IF NE JUMP s_am
    R10 = DM(PH2)               # SSB / CW: y = Re(u exp(j ph2)) = ur cos - ui sin
    CALL nco
    R9 = DM(ST2)
    R10 = R10 + R9
    DM(PH2) = R10
    F2 = F0 * F11
    F3 = F1 * F12
    F0 = F2 - F3
    JUMP s_agc
s_am:                           # AM: |u| = m * rsqrt(m), m = ur^2 + ui^2; then the DC removed
    F2 = F0 * F0
    F3 = F1 * F1
    F2 = F2 + F3
    F3 = 1.0e-30
    F2 = F2 + F3
    F4 = RSQRTS F2              # seed, then r = r (1.5 - 0.5 m r^2) twice
    F7 = 0.5
    F8 = 1.5
    F5 = F4 * F4
    F5 = F5 * F2
    F5 = F5 * F7
    F5 = F8 - F5
    F4 = F4 * F5
    F5 = F4 * F4
    F5 = F5 * F2
    F5 = F5 * F7
    F5 = F8 - F5
    F4 = F4 * F5
    F0 = F2 * F4                # |u|
    F3 = DM(DCAVG)
    F2 = F0 - F3
    F4 = 0.0009765625
    F2 = F2 * F4
    F3 = F3 + F2
    DM(DCAVG) = F3
    F0 = F0 - F3
    JUMP s_agc
s_fm:                           # FM: (xi' xq - xq' xi) / (xi^2 + xq^2), ' = the previous sample
    F2 = DM(FMPI)
    F3 = DM(FMPQ)
    DM(FMPI) = F0
    DM(FMPQ) = F1
    F4 = F2 * F1
    F5 = F3 * F0
    F4 = F4 - F5
    F5 = F0 * F0
    F6 = F1 * F1
    F5 = F5 + F6
    F6 = 1.0e-30
    F5 = F5 + F6
    F6 = RECIPS F5              # seed, then r = r (2 - d r) twice
    F8 = 2.0
    F7 = F5 * F6
    F7 = F8 - F7
    F6 = F6 * F7
    F7 = F5 * F6
    F7 = F8 - F7
    F6 = F6 * F7
    F0 = F4 * F6
s_agc:                          # AGC: env follows |y| (attack 1/64 per sample, decay 0.99995)
    F1 = ABS F0
    F2 = DM(ENV)
    COMP(F1, F2)
    IF LT JUMP s_dec
    F3 = F1 - F2
    F4 = 0.015625
    F3 = F3 * F4
    F2 = F2 + F3
    JUMP s_env
s_dec:
    F4 = 0.99995
    F2 = F2 * F4
s_env:
    F4 = 1.0e-6
    F2 = MAX(F2, F4)
    DM(ENV) = F2
    F3 = RECIPS F2              # gain = 0.25 / env
    F8 = 2.0
    F5 = F2 * F3
    F5 = F8 - F5
    F3 = F3 * F5
    F5 = F2 * F3
    F5 = F8 - F5
    F3 = F3 * F5
    F4 = 0.25
    F3 = F3 * F4
    F0 = F0 * F3
    F4 = DM(VOL)
    F0 = F0 * F4
    F4 = DM(MUTE)
    F0 = F0 * F4
    F4 = 0.95
    F0 = CLIP F0 BY F4
    R8 = 31
    R0 = FIX F0 BY R8
    DM(TXSP2B) = R0             # L: the speaker (Icom's program uses L too)
    DM(TXSP2B) = R13            # R
    R4 = DM(SMCNT)              # S-meter every 480 samples (10 ms)
    R4 = R4 + 1
    DM(SMCNT) = R4
    R5 = 480
    COMP(R4, R5)
    IF LT RTS
    DM(SMCNT) = R13
    F2 = DM(PAVG)               # field = 473.8 + 10.687 log2(P), log2 from LOGB + MANT
    F3 = 1.0e-20
    F2 = F2 + F3
    R4 = LOGB F2
    R5 = MANT F2                # 1.31 unsigned: 1.0 .. 2.0
    R5 = LSHIFT R5 BY -1
    R6 = -30
    F5 = FLOAT R5 BY R6
    F6 = 1.0
    F5 = F5 - F6
    F4 = FLOAT R4
    F4 = F4 + F5
    F6 = 10.687
    F4 = F4 * F6
    F6 = 473.8
    F4 = F4 + F6
    R4 = FIX F4
    R4 = MAX(R4, R13)
    R5 = 1023
    R4 = MIN(R4, R5)
    R6 = 0                      # FM / DV: a noise-sample word (bits 27..26 = 2) for the CPU's
    R7 = DM(DEMOD)              # noise squelch: byte 0 = noise 81 (no signal) .. 0 (quieted), byte
    R5 = 2                      # 1 = sample sequence, 5 per 10 ms (500/s, as Icom's program)
    COMP(R7, R5)
    IF NE JUMP sm_w
    R6 = 97                     # noise = clamp(3 (97 - field), 0, 81): quieted above ~-120 dBm
    R6 = R6 - R4
    R7 = R6 + R6
    R6 = R7 + R6
    R6 = MAX(R6, R13)
    R7 = 81
    R6 = MIN(R6, R7)
    R7 = DM(SMSEQ)
    R8 = 5
    R7 = R7 + R8
    R8 = 255
    R7 = R7 AND R8
    DM(SMSEQ) = R7
    R7 = LSHIFT R7 BY 8
    R6 = R6 OR R7
    R7 = 0x08000000
    R6 = R6 OR R7
sm_w:
    R4 = LSHIFT R4 BY 16
    R5 = 0x10000000
    R4 = R4 OR R5
    R4 = R4 OR R6
    DM(LK_STATUS) = R4          # class 1: S-meter (the CPU reads it with its next request)
    RTS

nco:                            # R10 = phase -> F11 = cos, F12 = sin (top 8 bits index COSTAB);
    R9 = LSHIFT R10 BY -24      # uses R9, I4 (Fn and Rn are the same register: keep the index
    I4 = R9                     # out of R11 / R12, which receive the table values)
    F11 = DM(COSTAB, I4)
    R12 = 64
    R9 = R9 - R12               # sin x = cos(x - pi/2)
    R12 = 255
    R9 = R9 AND R12
    I4 = R9
    F12 = DM(COSTAB, I4)
    RTS

bq4:                            # F0 through 4 biquads (DF II transposed): I1 -> b0 b1 b2 a1 a2,
    LCNTR = 4, DO bqe UNTIL LCE #   I2 -> s1 s2 per section; M1 = 1
    F4 = DM(I1, M1)
    F5 = F4 * F0
    F6 = DM(0, I2)
    F7 = F5 + F6                # y = b0 x + s1
    F4 = DM(I1, M1)
    F5 = F4 * F0
    F6 = DM(1, I2)
    F5 = F5 + F6                # b1 x + s2
    F4 = DM(I1, M1)
    F8 = F4 * F0                # b2 x
    F4 = DM(I1, M1)
    F9 = F4 * F7
    F5 = F5 - F9                # s1 = b1 x + s2 - a1 y
    DM(0, I2) = F5
    F4 = DM(I1, M1)
    F9 = F4 * F7
    F8 = F8 - F9                # s2 = b2 x - a2 y
    DM(1, I2) = F8
    F0 = PASS F7
bqe:
    MODIFY(I2, 2)
    RTS

app_cmd:                        # R3 = command word, R6 = opcode; keep R0 and R2
    R4 = 0x22
    COMP(R6, R4)
    IF EQ JUMP c_mode
    R4 = 0x50
    COMP(R6, R4)
    IF EQ JUMP c_af
    R4 = 0x01
    COMP(R6, R4)
    IF EQ JUMP c_sql
    RTS
c_mode:                         # 22 mm .. ..: the demodulator (dsp_mock.md 4)
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    R7 = 0
    R8 = 0x08000000             # +1500 Hz
    R9 = R8
    COMP(R4, R13)
    IF EQ JUMP c_set            # USB
    R8 = 0xF8000000             # -1500 Hz
    R9 = R8
    R5 = 1
    COMP(R4, R5)
    IF EQ JUMP c_set            # LSB
    R8 = 0
    R9 = 0x03333333             # +600 Hz
    R5 = 2
    COMP(R4, R5)
    IF EQ JUMP c_set            # CW
    R9 = 0xFCCCCCCD             # -600 Hz
    R5 = 3
    COMP(R4, R5)
    IF EQ JUMP c_set            # CW-R
    R7 = 1
    R5 = 0x0A
    COMP(R4, R5)
    IF EQ JUMP c_set            # AM
    R5 = 0x0B
    COMP(R4, R5)
    IF EQ JUMP c_set
    R7 = 2
    R5 = 0x0C
    COMP(R4, R5)
    IF EQ JUMP c_set            # FM
    R5 = 0x0D
    COMP(R4, R5)
    IF EQ JUMP c_set
    R5 = 0x10
    COMP(R4, R5)
    IF EQ JUMP c_set            # DV: the discriminator (no AMBE decoder here)
    R7 = 3                      # other codes: IF pass-through
c_set:
    DM(DEMOD) = R7
    DM(ST1) = R8
    DM(ST2) = R9
    RTS
c_af:                           # 50 aa bb cc: AF level cc 0..255 -> (cc / 255)^2
    R4 = 0xFF
    R4 = R3 AND R4
    F4 = FLOAT R4
    F5 = 0.003921569
    F4 = F4 * F5
    F4 = F4 * F4
    DM(VOL) = F4
    RTS
c_sql:                          # 01 ..: bit 11 = squelch open (AF unmuted)
    R4 = 0x800
    R4 = R3 AND R4
    F5 = 1.0
    COMP(R4, R13)
    IF EQ F5 = PASS F13         # R13 = 0 = +0.0
    DM(MUTE) = F5
    RTS

.include "ic705_dsp.inc"        # board set-up and the CPU link
.include "build/radio_tables.inc"   # generated by gen_tables.py (build.sh)
