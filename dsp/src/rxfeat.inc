# src/rxfeat.inc: receive features of dsp_rx (hook contract: head of dsp_rx.asm). Memory 0xB4000..0xB5FFF.
# Tables: src/gen_rxf_tables.py -> rxf_tables.inc (AGCDT AGCHT NBGT HPT DET PREFF PREFA).
#
# What is switched by what (firmware-main's words, main/diag/m_ifdsp.c build(), M_IFDSP.md section 4):
#   word 00 bit 8   AGC on (0: AGC off = fixed base gain, state 0)   bit 9 restart (one shot)   bit 7 hold without effect
#                   bit 14 NB     bit 13 NR     bit 12 auto notch   bit 6 manual notch
#   word 23         bits 15..8 RF gain = ICOM's step attenuator (below), bits 3..0 AGC index 0..15
#   word 24         NB: bits 19..16 depth, 15..8 width, 7..0 level            word 25 manual notch   word 46 NR level 0..15
#   word 02         bits 9..8 speaker route -> AFOS pin: high only while the route is 1 [I 126274 .. 127b34]
# OUR extension word 7E 03 xx xx (receive feature switches, the low 16 bits replace all of them), default RXF_EXT_DEFAULT:
#   bit 0  FM de-emphasis (rxf_fm)            bit 1  (no effect: the route word always drives AFOS)   bit 2  noise words in AM too
#   bit 3  ADC-overload flag (class 9)        bit 4  real noise detector for the FM / AM noise byte (else the old level rule)
# Tags: [I] ICOM 3.06 (short-word address), [G] own choice / guess, [C] schematic, [D] data sheet.
#
# ---- RF gain [I 124a31..124a3e, 124fa5, 12d0be, 125016..12504e] ------------------------------------------------------------------
# ICOM's RF gain is NOT a limit on the AGC gain: word 23 bits 15..8 = rr gives the LOWER LIMIT of the hardware step attenuator,
# steps = trunc((255 - rr) x 0.48235) = 0..123, 0.5 dB per step (IC-705: up to 61.5 dB in front of the ADC). Its automatic level
# loop [I 124f34, called at 12b0f8] raises the value above that limit when the input is strong (rf_level below), and the value
# v = max(limit, automatic) goes to the attenuator through 12d0be: byte (v, or v - 60 from 60 on), SCS_ATT strobe, RXATTS /
# RXTHRUS (pad) switching. Here:
#   CONV_ENABLE = 1  the value goes to the audited bit-banged routine conv_att (src/conv.inc) when it changes, nothing else;
#   CONV_ENABLE = 0  (the radio variant) the same attenuation is applied DIGITALLY, 10^(-0.025 steps), in front of the noise
#                    blanker, the filter, the AGC and the meter (rxf_pre). This is reported: bit 6 of the capability byte of the
#                    7E 00 reply (dsp_rx.asm ext_cmd) and bit 0 of RFG_STATE. The digital version cannot protect the ADC and has
#                    the 24-bit input resolution only: that is the nature of the fall-back.
# ---- AGC: ICOM's loop A [I 124a8d, 124a2c, 124ba6, 124b3e..124b82, 124a76, 127cde, 127cdb; ICOM_FINDINGS 8.1 .. 8.3] -------------
# Per block of 4 frames (1/12000 s) on the post-gain samples: detector e = x[n-1]^2 + x[n]^2 (smoothed 0.02 per frame in the AM
# class, 1.0 = not at all otherwise), target = max(0, e / 2 - 0.14); state rises by 0.004 x min(target - state, 2.0) (AM class:
# 0.0003 x min(.., 1.0)); in the release (state >= target) the first 480 blocks after the last attack (0 in CW, mode codes 02 / 03
# [I 126714]) use the slowest pair, then state -= (state - target) a + b clamped at 0 (a, b = table AGCAB[word 23 bits 3..0], ICOM's
# 16 pairs of DM 0xB2816); gain = base x 10^(-60 state) (the code squares the value of 124a76 at 124b8f: 600 dB per unit of state
# in power, 1200 dB in amplitude - ICOM_FINDINGS 8.3 says 30 / 600; the squaring is read from the code and agrees with the meter law
# of loop B, which measured 5.08 steps per dB on the radio), moved linearly over the 4 samples of the next block (step = 1/4 of
# the difference); the audio is the sample of 24 frames ago (look-ahead 0.5 ms) x gain x 0.9448. The detector sees the UNDELAYED
# sample x gain. The peak follower of 124b72..124b82 (x 0.995 per block) is written only there and starts at 0: it never acts,
# and is not implemented. AGC off (word 00 bit 8 = 0), restart (bit 9, 144 frames) and hold (word 01 bit 0, unless word 00 bit 7):
# state, detector and previous square zeroed, gain = base [I 124ab1, 124bc6, 1263cb..1263ea, 124f01, 12b0ae].
# The detector measures |u|^2 of the complex baseband (dsp_rx.asm rxf_upw hook): at ICOM's IF of 12 kHz = fs / 4 the sum of two
# adjacent squares of the real IF is the same envelope power, which on audio samples would be a rippling value. Level: a steady tone
# above the threshold comes out at sqrt(2 (0.14 + state)) x 0.9448 = 0.50 .. 0.63.
# BASE gain [G]: ICOM's is 312.243 x (word 27 byte 1) on ICOM's own input scale [I 127c88]; ours (AGCBASE, gen_rxf_tables.py) puts
# the threshold where the earlier AGC's knee was with word 27 = 0x4A (RXG = 1.0): a tone of -90.3 dBFS.
# S-meter extras: ADC-overload flag (class 9 = bit 31 of the class-1 word, dsp_mock.md 3), threshold 0.9 full scale [G].
# Route [I 0x126274]: route = word 02 bits 9..8 (0x129078: FEXT 8:2); on a change ICOM runs one of four AK4951 set-ups, each
#   starting with AFOS (FLAG13, 0x4000000) low: route 0 -> 0x127a21, 1 -> 0x127aa8 (the only one that ends with AFOS high,
#   0x127b34: internal speaker), 2 -> 0x127b3f and 3 -> 0x127bc6 (AFOS stays low: audio on the jack outputs, I2C address 0x12 /
#   0x18 by 0xb2d2c). Route 1 also selects other constants than 2 / 3 at 0x129078 (0.70 / 0.96) and 0x129291 (3.0 / 4.08) [I],
#   a limiter / gain pair for the speaker. Here: AFOS = (route == 1), always (board_init leaves it low: ICOM's default word 02 is
#   02000000 = route 0); the codec's per-route register writes are NOT done (one output, the set-up of board.inc).

.equ RXF_EXT_DEFAULT, 0x14      # power-up value of 7E 03: bit 4 (real noise detector), bit 2 (noise words in AM too, as ICOM)

.equ RF, 0xB4000
.equ F_AGC, RF + 0              # word 00 bit 8
.equ F_NB, RF + 1               # bit 14
.equ F_NR, RF + 2               # bit 13
.equ F_ANF, RF + 3              # bit 12
.equ F_MN, RF + 4               # bit 6
.equ X_DEEMP, RF + 5            # 7E 03 bits
.equ X_ROUTE, RF + 6            # (unused since the route word always drives AFOS)
.equ X_AMNZ, RF + 7
.equ X_OVF, RF + 8
.equ X_NOISE, RF + 9
.equ NB_AVG, RF + 13
.equ NB_K, RF + 14              # threshold = K x mean
.equ NB_CNT, RF + 15
.equ NB_W, RF + 16
.equ NB_G, RF + 17
.equ NB_HI, RF + 18
.equ NB_HQ, RF + 19
.equ OVF_L, RF + 20
.equ MN_B1, RF + 21             # manual notch (1 + b1 z^-1 + z^-2) / (1 + a1 z^-1 + a2 z^-2)
.equ MN_A1, RF + 22
.equ MN_A2, RF + 23
.equ MN_S1, RF + 24
.equ MN_S2, RF + 25
.equ NR_MIX, RF + 26
.equ DE_Y, RF + 27
.equ PN, RF + 28                # averaged power of the high-band noise detector
.equ NZ_S1, RF + 29
.equ NZ_S2, RF + 30
.equ MN_OK, RF + 31             # word 25 gives a frequency inside the audio band
.equ F_MNE, RF + 32             # manual notch effective: F_MN and MN_OK
.equ RFG_STATE, RF + 0x21       # RF gain state word: bit 0 digital fall-back, bit 1 hardware attenuator driven, 15..8 steps in use
                                #   (digital: the attenuation; hardware: the value given to conv_att), 23..16 the automatic part
.equ RFG_STEPS, RF + 0x22       # steps of the RF-gain limit (word 23 bits 15..8)
.equ RFG_GAIN, RF + 0x23        # digital fall-back: 10^(-0.025 steps), else 1.0
.equ RFG_MC, RF + 0x24          # meter compensation, power factor 10^(0.05 (v - limit)) 16 blocks ago [I 125016..12504e], 1.0 in the fall-back
.equ RFG_LAST, RF + 0x25        # last value handed to conv_att
.equ RFG_AUTO, RF + 0x26        # automatic steps of the level loop
.equ LV_CNT, RF + 0x27          # frames of the level block so far
.equ LV_P, RF + 0x28            # sum of squares of the block
.equ LV_L, RF + 0x29            # b2896: smoothed level
.equ LV_A2, RF + 0x2A           # b28a2: required attenuation in dB
.equ LV_A3, RF + 0x2B           # b28a3: its peak hold
.equ LV_A4, RF + 0x2C           # b28a4: hang counter
.equ LV_RI, RF + 0x2D           # b2899: ring index
.equ LV_VH, RF + 0x2E           # b280d: value sent 16 blocks ago
.equ LV_ON, RF + 0x2F           # 1 after the first call (b2898)
.equ AG, RF + 0x200             # the AGC (loop A)
.equ AG_S, AG + 0               # state
.equ AG_D, AG + 1               # smoothed detector
.equ AG_SQ, AG + 2              # previous square
.equ AG_C, AG + 3               # frame of the block
.equ AG_HC, AG + 4              # hang counter (blocks since the last attack)
.equ AG_G, AG + 5               # current gain
.equ AG_STEP, AG + 6            # gain step per frame
.equ AG_CLS, AG + 7             # class: 0, 1 = AM
.equ AG_HL, AG + 8              # hang length in blocks
.equ AG_A, AG + 9               # release a / b of the index
.equ AG_B, AG + 10
.equ AG_RS, AG + 11             # restart: frames left
.equ AG_DI, AG + 12             # delay line index
.equ AG_CS, AG + 13             # detector smoothing of the class
.equ AG_LIM, AG + 14            # attack limit
.equ AG_ATC, AG + 15            # attack coefficient
.equ AG_THR, AG + 16            # threshold
.equ AG_PW, AG + 17             # |u|^2 of this frame (rxf_upw)
.equ AG_B7, AG + 18             # word 00 bit 7
.equ AG_SA, AG + 19             # the slowest pair (index 15), hang
.equ AG_SB, AG + 20
.equ NB_T, AG + 0x34            # NB averaging coefficient t and 1 - t (word 24 bits 15..8)
.equ NB_T1, AG + 0x35
.equ NR_LV, AG + 0x36           # word 46 bits 3..0
.equ NR_MD, AG + 0x37           # RX mode code (word 22 bits 15..8)
.equ NZ_N, AG + 0x32            # noise value: samples above 0.35 so far / frames of the window of 96
.equ NZ_C, AG + 0x33
.equ AG_T0, AG + 0x30           # rxf_pre's F0 / F1 while the level loop runs
.equ AG_T1, AG + 0x31
.equ AG_DLY, AG + 0x40          # 24-frame delay line
.equ LV, RF + 0x280             # level loop rings: v and limit of the last 16 blocks
.equ LV_RV, LV + 0
.equ LV_RL, LV + 0x10
.equ RESTART_FRAMES, 144        # word 00 bit 9: 36 blocks of 4 frames [I 1263cb]
.equ LMS_NR, RF + 0x30          # LMS blocks: p, NT, -S, RING, D, HBASE, WBASE, MU
.equ LMS_ANF, RF + 0x40
.equ NR_H, RF + 0x400           # history rings (2 x RING words) and weights
.equ NR_W, RF + 0x600
.equ ANF_H, RF + 0x800
.equ ANF_W, RF + 0x1000

.data LMS_NR                    # NR: 48 taps spaced 4 samples (span 192 + delay 32 = 224 <= ring 256), line enhancer
.word 0, 48, -4, 256, 32, NR_H, NR_W
.float 0.16                     # step: xf_nrmu sets it by RX mode and level (ICOM: 0.08 / 0.16 / 0.25 / 0.35 [I 129c46..129c77, 129999])
.data LMS_ANF                   # auto notch: 64 taps spaced 8 (span 512 + 32 <= ring 1024)
.word 0, 64, -8, 1024, 32, ANF_H, ANF_W
.float 0.02                     # ICOM's step of the auto notch is 0.05 [I 129c02..129c23] x 0.4 [G] for our 64-tap filter (as the NR's factor 0.125);
                                # ICOM's leak 0.99999 is not implemented (time constant 2 s)

rxf_init:
    I1 = RF                     # the flags and states start at zero (RAM is not known to be); the LMS blocks at RF + 0x30 are .data
    LCNTR = 0x30, DO xi_z0 UNTIL LCE
xi_z0: DM(I1, M1) = R13
    I1 = AG                     # the AGC and the level loop (0x200 .. 0x2FF) likewise
    LCNTR = 0x100, DO xi_z1 UNTIL LCE
xi_z1: DM(I1, M1) = R13
    R4 = 1
    DM(F_AGC) = R4
    F4 = 1.0
    DM(RFG_GAIN) = F4
    DM(RFG_MC) = F4
    F4 = DM(AGCBASE)
    DM(AG_G) = F4               # the gain starts at the base gain [I 127cab]
    F4 = DM(AGCAB + 30)         # the slowest pair: the hang's release [I 124b4e: b2834 / b2835]
    DM(AG_SA) = F4
    F4 = DM(AGCAB + 31)
    DM(AG_SB) = F4
    R4 = 1
    DM(LV_ON) = R4              # b2898 = 1: the level loop clears its smoothed level at the first call
    F4 = DM(LVT + 8)            # b28a2 / b28a3 start values
    DM(LV_A2) = F4
    F4 = DM(LVT + 9)
    DM(LV_A3) = F4
    R4 = 100                    # b27e6 = 100 [I 124ee5]
    DM(AG_HC) = R4
    R4 = PASS R13               # class 0, hang 480 blocks: the mode word has not arrived
    CALL xf_mode
    R4 = 2                      # start-up value before any word 23: index 2 [I 124ecf]
    CALL xf_idx
    R3 = 0x24078080             # NB menu defaults
    CALL xc_24
    R3 = 0x46000008
    CALL xc_46
    R4 = RXF_EXT_DEFAULT
    CALL xf_ext
    I1 = NR_H                   # the rings and weights start at zero (RAM is not known to be)
    LCNTR = 0xD00, DO xi_z UNTIL LCE
xi_z: DM(I1, M1) = R13
    RTS

rxf_cmd:                        # R3 = word, R6 = opcode; preserve R0, R2, R3, R6
    R4 = 0x00
    COMP(R6, R4)
    IF EQ JUMP xc_00
    R4 = 0x23
    COMP(R6, R4)
    IF EQ JUMP xc_23
    R4 = 0x24
    COMP(R6, R4)
    IF EQ JUMP xc_24
    R4 = 0x25
    COMP(R6, R4)
    IF EQ JUMP xf_mn
    R4 = 0x22
    COMP(R6, R4)
    IF EQ JUMP xc_22
    R4 = 0x46
    COMP(R6, R4)
    IF EQ JUMP xc_46
    R4 = 0x02
    COMP(R6, R4)
    IF EQ JUMP xc_02
    R4 = 0x7E
    COMP(R6, R4)
    IF EQ JUMP xc_7e
    RTS

xc_22:                          # mode word: the AGC's class and hang, and the manual notch's side (normal / reverse)
    R4 = LSHIFT R3 BY -8
    R5 = 0xFF
    R4 = R4 AND R5              # RX mode code
    DM(NR_MD) = R4
    CALL xf_mode
    CALL xf_nrmu                # the NR step depends on the mode
    JUMP xf_mn

xf_mode:                        # R4 = RX mode code: AGC class (AM 0A = 1, as the handler 12681a sets b2836) and hang [I 126587, 126714]
    R7 = PASS R13
    R8 = 1
    R5 = 0x0A
    COMP(R4, R5)
    IF EQ R7 = PASS R8
    R9 = 480                    # hang: b283a = 0x1E0 blocks in every mode except CW (02 / 03) [I 126587]
    R5 = 2
    COMP(R4, R5)
    IF EQ R9 = PASS R13
    R5 = 3
    COMP(R4, R5)
    IF EQ R9 = PASS R13
    DM(AG_HL) = R9
    DM(AG_CLS) = R7
    I4 = R7
    MODIFY(I4, AGCCL)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)# detector smoothing [I 124ac6: b284c / b2850]
    MODIFY(I4, -(AGCCL))
    DM(AG_CS) = F5
    MODIFY(I4, AGCCL + 2)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)# attack limit [b2854]
    MODIFY(I4, -(AGCCL + 2))
    DM(AG_LIM) = F5
    MODIFY(I4, AGCCL + 4)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)# attack coefficient [b2858]
    MODIFY(I4, -(AGCCL + 4))
    DM(AG_ATC) = F5
    MODIFY(I4, AGCCL + 6)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)# threshold [b2848]
    MODIFY(I4, -(AGCCL + 6))
    DM(AG_THR) = F5
    RTS

xc_00:                          # function bits
    R5 = 1
    R4 = LSHIFT R3 BY -7
    R4 = R4 AND R5
    DM(AG_B7) = R4              # bit 7: hold does not stop the AGC [I 124bc0]
    R4 = LSHIFT R3 BY -9
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ JUMP xc_00a
    R4 = RESTART_FRAMES         # bit 9: one-shot restart [I 1263cb]: 3 ms of zeroed samples, then the states cleared
    DM(AG_RS) = R4
    CALL xf_clr                 # (and now as well: the delayed audio and the filters' tails would come out at the base gain, a burst)
    R5 = 1
xc_00a:
    R4 = LSHIFT R3 BY -8
    R4 = R4 AND R5
    DM(F_AGC) = R4
    R4 = LSHIFT R3 BY -14
    R4 = R4 AND R5
    R7 = DM(F_NB)
    COMP(R4, R7)
    IF EQ JUMP xc_00b
    DM(NB_AVG) = R13            # bit 14 changed: the blanker's running average starts again from 0 [I 1298fc .. 129904]
xc_00b:
    DM(F_NB) = R4
    R4 = LSHIFT R3 BY -13
    R4 = R4 AND R5
    DM(F_NR) = R4
    R4 = LSHIFT R3 BY -12
    R4 = R4 AND R5
    DM(F_ANF) = R4
    R4 = LSHIFT R3 BY -6
    R4 = R4 AND R5
    DM(F_MN) = R4
    JUMP xf_mne

xc_23:                          # bits 15..8 RF gain (step attenuator limit), bits 3..0 AGC index
    R4 = LSHIFT R3 BY -8
    R5 = 0xFF
    R4 = R4 AND R5
    R5 = 255
    R4 = R5 - R4                # 255 - rr
    F4 = FLOAT R4
    R5 = 0x3EF6F6F9             # 0.482353 [I 124a38]
    F4 = F4 * F5
    R4 = TRUNC F4               # steps 0..123 [I 124a3c]
    DM(RFG_STEPS) = R4
    CALL xf_rfg
    R4 = 15
    R4 = R3 AND R4
xf_idx:                         # R4 = index (bits 3..0 only) -> a, b of the release [I 124a5c]
    R5 = 15
    R4 = R4 AND R5
    R4 = R4 + R4
    I4 = R4
    MODIFY(I4, AGCAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)
    MODIFY(I4, -(AGCAB))
    DM(AG_A) = F5
    MODIFY(I4, AGCAB + 1)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)
    MODIFY(I4, -(AGCAB + 1))
    DM(AG_B) = F5
    RTS

# ---- RF gain: the value v = max(limit, automatic) to the hardware or to the digital fall-back -------------------------------
xf_rfg:                         # clobbers R1, R4, R5, R7 .. R10, R12 (not R0, R2, R3, R6)
    R12 = DM(RFG_STEPS)
    R4 = DM(RFG_AUTO)
    R12 = MAX(R12, R4)          # v [I 124fa5]
    R8 = CONV_ENABLE
    COMP(R8, R13)
    IF NE JUMP xr_hw
    F4 = FLOAT R12              # fall-back: 10^(-0.025 v) = 2^(-0.0830482 v)
    F5 = -0.0830482024
    F4 = F4 * F5
    CALL xf_exp2
    DM(RFG_GAIN) = F4
    R4 = LSHIFT R12 BY 8
    R5 = 1
    R4 = R4 OR R5
    DM(RFG_STATE) = R4
    RTS
xr_hw:                          # the attenuator is driven (conv.inc), only when the value changes [I 124fae .. 125060]
    R4 = LSHIFT R12 BY 8
    R5 = DM(RFG_AUTO)
    R5 = LSHIFT R5 BY 16
    R4 = R4 OR R5
    R5 = 2
    R4 = R4 OR R5
    DM(RFG_STATE) = R4
    R7 = DM(RFG_LAST)
    COMP(R12, R7)
    IF EQ RTS
    DM(RFG_LAST) = R12
    R4 = PASS R12
    JUMP conv_att               # R4 = value; conv_att queues it and returns

# 2^x for x <= 0 (x > -126): F4 -> F4; clobbers F5, F7, R10 (nothing else). n = trunc(x) toward zero, f = x - n in (-1, 0],
# 2^f = 2^(f + 0.5) 2^-0.5 = exp(z) / sqrt 2 with z = (f + 0.5) ln 2, |z| <= 0.3466, Taylor degree 6 (error 1.2e-7); scaled by 2^n.
xf_exp2:
    R10 = TRUNC F4
    F5 = FLOAT R10
    F5 = F4 - F5                # f
    F7 = 0.5
    F5 = F5 + F7
    F7 = 0.693147181
    F5 = F5 * F7                # z
    F4 = 0.00138888889          # 1 / 720
    F4 = F4 * F5
    F7 = 0.00833333333          # 1 / 120
    F4 = F4 + F7
    F4 = F4 * F5
    F7 = 0.0416666667
    F4 = F4 + F7
    F4 = F4 * F5
    F7 = 0.166666667
    F4 = F4 + F7
    F4 = F4 * F5
    F7 = 0.5
    F4 = F4 + F7
    F4 = F4 * F5
    F7 = 1.0
    F4 = F4 + F7
    F4 = F4 * F5
    F4 = F4 + F7                # exp(z)
    F7 = 0.707106781
    F4 = F4 * F7
    F4 = SCALB F4 BY R10
    RTS

xc_24:                          # NB [I 126ca0 -> 129742]: bits 19..16 depth, 15..8 width, 7..0 level (keeps R0, R2, R3, R6)
    R4 = 0xFF
    R4 = R3 AND R4
    R5 = 255
    R4 = R5 - R4
    F4 = FLOAT R4
    F5 = 0.0156862745           # 4 / 255
    F4 = F4 * F5
    F5 = 3.0
    F4 = F4 + F5                # threshold factor (255 - ll) x 4/255 + 3.0 = 7.0 .. 3.0 times the average [I 12975c .. 12976e]
    DM(NB_K) = F4
    R4 = LSHIFT R3 BY -8
    R5 = 0xFF
    R4 = R4 AND R5              # ww: the tables of 1297b3
    I4 = R4
    MODIFY(I4, NBWT)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R5 = DM(0, I4)# blank length trunc(5 p + 2)
    MODIFY(I4, -(NBWT))
    DM(NB_W) = R5
    MODIFY(I4, NBTT)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)# averaging coefficient t = 2 / (1 + 96 p), and 1 - t
    MODIFY(I4, -(NBTT))
    DM(NB_T) = F5
    F7 = 1.0
    F7 = F7 - F5
    DM(NB_T1) = F7
    R4 = LSHIFT R3 BY -16
    R5 = 15
    R4 = R4 AND R5
    R5 = 9
    COMP(R4, R5)
    IF GT RTS                   # depth 10 .. 15 would read variables behind ICOM's table: ignored here
    I4 = R4
    MODIFY(I4, NBGT)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F4 = DM(0, I4)# -10 dB x (d + 1), 9 = 0
    MODIFY(I4, -(NBGT))
    DM(NB_G) = F4
    RTS

xc_46:                          # NR level 0..15 [I 126fff -> 129999]: share of the enhanced signal = 1 - ICOM's unprocessed share
    R4 = 15
    R4 = R3 AND R4
    DM(NR_LV) = R4
    I4 = R4
    MODIFY(I4, NRMX)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F4 = DM(0, I4)
    MODIFY(I4, -(NRMX))
    DM(NR_MIX) = F4
    JUMP xf_nrmu

xf_nrmu:                        # the NR filter's step by RX mode and level [I 129c46..129c77, 1299ae..129a3e]; clobbers R4, R5, F8
    F8 = 0.16
    R4 = DM(NR_MD)
    R5 = 2
    COMP(R4, R5)
    IF LT JUMP xn_m1
    R5 = 5
    COMP(R4, R5)
    IF GT JUMP xn_m1
    F8 = 0.08                   # CW, CW-R, RTTY, RTTY-R: 32 taps and 0.08 in ICOM
xn_m1:
    R4 = DM(NR_LV)
    R5 = 12
    COMP(R4, R5)
    IF LT JUMP xn_m2
    F8 = 0.25
    R5 = 14
    COMP(R4, R5)
    IF LT JUMP xn_m2
    F8 = 0.35
xn_m2:
    F9 = 0.125                  # [G] structure factor: ICOM's 8 / 32-tap filter has ICOM's step; our 48-tap line enhancer needs 1/8 of it
    F8 = F8 * F9                # (the earlier tuned 0.02 is ICOM's 0.16 x 0.125; with ICOM's absolute steps the SNR gain falls to +0.1 .. 1.9 dB)
    DM(LMS_NR + 7) = F8
    RTS

xc_02:                          # speaker route (word 02 bits 9..8) -> AFOS high only while the route is 1 [I 126274, 127b34]
    R4 = LSHIFT R3 BY -8
    R5 = 3
    R4 = R4 AND R5
    R5 = 1
    COMP(R4, R5)
    IF EQ JUMP xc_afon
    BIT CLR FLAGS F_AFOS
    RTS
xc_afon:
    BIT SET FLAGS F_AFOS
    RTS

xc_7e:                          # 7E 03 xx xx: the feature switches
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    R5 = 3
    COMP(R4, R5)
    IF NE RTS
    R4 = 0xFFFF
    R4 = R3 AND R4
xf_ext:                         # R4 = switches
    R5 = 1
    R7 = R4 AND R5
    DM(X_DEEMP) = R7
    R7 = LSHIFT R4 BY -1
    R7 = R7 AND R5
    DM(X_ROUTE) = R7
    R7 = LSHIFT R4 BY -2
    R7 = R7 AND R5
    DM(X_AMNZ) = R7
    R7 = LSHIFT R4 BY -3
    R7 = R7 AND R5
    DM(X_OVF) = R7
    R7 = LSHIFT R4 BY -4
    R7 = R7 AND R5
    DM(X_NOISE) = R7
    RTS

# ---- manual notch coefficients: words 25 and 22 ------------------------------------------------------
# word 25 = sign << 23 | (2 - width) << 16 | |v|, v = frequency / 5 Hz; bit 23 is "neg xor normal side" (main/diag/m_ifdsp.c
# w_notch: step and sign invert on the normal side, LSB / CW / RTTY), so neg = bit 23 xor normal side, and a negative
# frequency is not in the audio band: no notch. Width code 0 / 1 / 2 = 40 / 80 / 160 Hz (-3 dB) [G: dsp_mock.md 10.3].
xf_mn:
    R4 = DM(CMDTAB + 0x25)
    R5 = LSHIFT R4 BY -23
    R7 = 1
    R5 = R5 AND R7              # bit 23
    R8 = DM(CMDTAB + 0x22)
    R8 = LSHIFT R8 BY -8
    R9 = 0xFF
    R8 = R8 AND R9              # RX mode code
    R9 = 0                      # normal side: LSB 01, CW 02, RTTY 04
    COMP(R8, R7)
    IF EQ R9 = PASS R7
    R10 = 2
    COMP(R8, R10)
    IF EQ R9 = PASS R7
    R10 = 4
    COMP(R8, R10)
    IF EQ R9 = PASS R7
    R5 = R5 XOR R9              # neg
    R10 = 0x3FF
    R9 = R4 AND R10             # v: only bits 9..0 are read, clamped at 1020 [I 1295ba, 1295c7]
    R10 = 1020
    R9 = MIN(R9, R10)
    DM(MN_S1) = R13
    DM(MN_S2) = R13
    R10 = PASS R13
    COMP(R5, R13)
    IF NE JUMP xm_set           # negative: not in the band
    COMP(R9, R13)
    IF EQ JUMP xm_set
    R10 = 1
    F5 = FLOAT R9               # R6 is the opcode: F6 is not used in this routine
    F10 = 6.5449847e-4          # 2 pi 5 / 48000
    F5 = F5 * F10               # w0 (<= 0.67 rad)
    F10 = F5 * F5               # y = w0^2
    F7 = 2.48015873e-5          # cos w0 = 1 + y (-1/2 + y (1/24 + y (-1/720 + y / 40320)))
    F7 = F7 * F10
    F8 = -1.38888889e-3
    F7 = F7 + F8
    F7 = F7 * F10
    F8 = 4.16666667e-2
    F7 = F7 + F8
    F7 = F7 * F10
    F8 = -0.5
    F7 = F7 + F8
    F7 = F7 * F10
    F8 = 1.0
    F7 = F7 + F8                # cos w0
    F8 = -2.0
    F8 = F8 * F7                # b1 = -2 cos
    DM(MN_B1) = F8
    R11 = LSHIFT R4 BY -16
    R12 = 3
    R11 = R11 AND R12           # width code
    R12 = 2
    R11 = MIN(R11, R12)
    R12 = 40
    R11 = LSHIFT R12 BY R11     # 40 << code Hz
    F11 = FLOAT R11
    F12 = 6.5449847e-5          # pi / 48000
    F11 = F11 * F12
    F12 = 1.0
    F11 = F12 - F11             # r
    F8 = F8 * F11               # a1 = -2 r cos
    DM(MN_A1) = F8
    F11 = F11 * F11
    DM(MN_A2) = F11
xm_set:
    DM(MN_OK) = R10
xf_mne:                         # F_MNE = F_MN and MN_OK and not F_ANF: the manual notch runs only while the auto notch is off [I 1296dd..129704]
    R4 = DM(F_MN)
    R5 = DM(MN_OK)
    R4 = R4 AND R5
    R5 = DM(F_ANF)
    R7 = 1
    R5 = R5 XOR R7
    R4 = R4 AND R5
    DM(F_MNE) = R4
    RTS

# ---- rxf_pre: ADC-overload flag, noise blanker ------------------------------------------------------------
# NB [G]: m = |xi| + |xq| against K x its running mean (K = 8 .. 2 from the level byte); a sample above it starts a
# blank of `width` samples in which the output is the last good sample, leaking the input by the depth gain. The mean is
# fed with min(m, K mean), so strong impulses do not lift it and a step of the signal level is followed within ~100 samples.
rxf_pre:                        # F0 = xi, F1 = xq in / out: restart, RF gain (digital fall-back), level loop, ADC overload, NB
    R4 = DM(AG_RS)
    COMP(R4, R13)
    IF LE JUMP xp_gain
    F0 = PASS F13               # word 00 bit 9: 144 frames of zeroed samples [I 12b0ae], then the states are cleared [I 12b283]
    F1 = PASS F13
    R4 = R4 - 1
    DM(AG_RS) = R4
    IF NE RTS
    JUMP xf_clr
xp_gain:
    F2 = DM(RFG_GAIN)           # CONV_ENABLE = 0: the RF gain's attenuation, digitally (1.0 when the hardware does it)
    F0 = F0 * F2
    F1 = F1 * F2
    R4 = CONV_ENABLE
    COMP(R4, R13)
    IF EQ JUMP xp_ovf0
    DM(AG_T0) = F0              # the level loop uses every register
    DM(AG_T1) = F1
    CALL rf_level               # CONV_ENABLE = 1: ICOM's automatic level loop on the raw input (the attenuator is then real)
    F0 = DM(AG_T0)
    F1 = DM(AG_T1)
xp_ovf0:
    R4 = DM(X_OVF)
    COMP(R4, R13)
    IF EQ JUMP xp_nb
    R4 = DM(XI_RAW)
    R4 = ABS R4
    R5 = DM(XQ_RAW)
    R5 = ABS R5
    R4 = MAX(R4, R5)
    R5 = 0x73333333             # 0.9 full scale [G]
    COMP(R4, R5)
    IF LT JUMP xp_nb
    R4 = 1
    DM(OVF_L) = R4
xp_nb:
    R4 = DM(F_NB)
    COMP(R4, R13)
    IF EQ RTS
    F2 = ABS F0                 # ICOM's blanker [I 1298f2 .. 129942]: a = |f| (here |xi| + |xq|, ICOM's detector filter b426b is not known [G]),
    F3 = ABS F1                 # avg = t a + (1 - t) avg every sample, a hit when avg x K < a starts a blank of `width` samples,
    F2 = F2 + F3                # in which the sample is multiplied by the depth gain
    F3 = DM(NB_AVG)
    F4 = DM(NB_T)
    F4 = F4 * F2
    F5 = DM(NB_T1)
    F5 = F5 * F3
    F3 = F4 + F5
    DM(NB_AVG) = F3
    F4 = DM(NB_K)
    F4 = F3 * F4                # avg x K
    R5 = DM(NB_CNT)
    COMP(F4, F2)
    IF GE JUMP xp_nohit
    R5 = DM(NB_W)               # a hit (re)starts the blank
xp_nohit:
    COMP(R5, R13)
    IF LE RTS
    R5 = R5 - 1
    DM(NB_CNT) = R5
    F6 = DM(NB_G)
    F0 = F0 * F6
    F1 = F1 * F6
    RTS

# ---- rxf_upw / rxf_agc: ICOM's loop A (head of this file) ---------------------------------------------------------
rxf_upw:                        # F2 = |u|^2 of this frame in (dsp_rx.asm, before pavg_upd) -> F2 = the meter's power; clobbers F3
    F3 = 0.5                    # the AGC's square: ICOM's real IF x of amplitude A at fs / 4 has x[n-1]^2 + x[n]^2 = A^2, the sum of
    F3 = F3 * F2                # two frames of 0.5 |u|^2 here (mean of the squares of a real signal of amplitude A = A^2 / 2)
    DM(AG_PW) = F3              # the AGC detector's input (raw)
    F3 = DM(RFG_MC)             # the meter alone is compensated for the automatic part of the attenuator [I 125016..12504e]
    F2 = F2 * F3
    RTS

rxf_agc:                        # F0 = demodulated sample (F1 = the old detector input, not used) -> F0 = sample after the AGC
    R4 = DM(AG_DI)              # the 24-frame delay line [I 127ce2]: the output is the sample of 24 frames ago
    I4 = R4
    MODIFY(I4, AG_DLY)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F2 = DM(0, I4)
    MODIFY(I4, -(AG_DLY))
    MODIFY(I4, AG_DLY)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = F0
    MODIFY(I4, -(AG_DLY))
    R4 = R4 + 1
    R5 = 24
    COMP(R4, R5)
    IF GE R4 = PASS R13
    DM(AG_DI) = R4
    F3 = DM(AG_G)               # this frame's gain
    F5 = F2 * F3
    R6 = 0x3F71DBEA             # 0.9448 [I 127cdb]
    F5 = F5 * F6                # output
    F7 = F3 * F3                # detector: e = sq[n - 1] + sq[n], sq = |u|^2 x gain^2 (the undelayed sample after the gain)
    F8 = DM(AG_PW)
    F7 = F7 * F8
    F8 = DM(AG_SQ)
    DM(AG_SQ) = F7
    F7 = F7 + F8
    F8 = DM(AG_D)               # smoothing: d += (e - d) x 1.0 / 0.02 [I 124ad5..124aff]
    F7 = F7 - F8
    F9 = DM(AG_CS)
    F7 = F7 * F9
    F8 = F8 + F7
    DM(AG_D) = F8
    F9 = DM(AG_STEP)            # the gain moves linearly to the block's target [I 127cde]
    F3 = F3 + F9
    DM(AG_G) = F3
    F0 = PASS F5
    R2 = DM(DEMOD)
    R3 = 1
    COMP(R2, R3)
    IF NE JUMP xg_nz
    R2 = DM(X_AMNZ)             # AM: the noise value is counted on the demodulated audio after the AGC (ICOM: after the gain)
    COMP(R2, R13)
    IF EQ JUMP xg_nz
    CALL xf_hp
xg_nz:
    R4 = DM(AG_C)
    R4 = R4 + 1
    R5 = 4
    COMP(R4, R5)
    IF LT JUMP xg_cnt
    DM(AG_C) = R13
    JUMP xg_blk                 # the block is complete: the state machine (returns to the caller of rxf_agc)
xg_cnt:
    DM(AG_C) = R4
    RTS

xg_blk:                         # [I 124a8d..124b8f] keeps F0; clobbers F1..F9, R2, R4, R5, R10, I4
    R2 = DM(F_AGC)              # AGC off (word 00 bit 8): state zeroed, base gain [I 124ab1]
    COMP(R2, R13)
    IF EQ JUMP xb_off
    R2 = DM(AG_RS)              # restart in progress [I 124aa8: b2838 > 0]
    COMP(R2, R13)
    IF GT JUMP xb_off
    R2 = DM(HOLD)               # hold zeroes the state unless word 00 bit 7 [I 124ab7..124abf, 124bc0]
    COMP(R2, R13)
    IF EQ JUMP xb_on
    R2 = DM(AG_B7)
    COMP(R2, R13)
    IF EQ JUMP xb_off
xb_on:
    F1 = DM(AG_S)
    F2 = DM(AG_D)
    F3 = 0.5
    F2 = F2 * F3
    F3 = DM(AG_THR)
    F2 = F2 - F3                # target = max(0, d / 2 - 0.14) [I 124b24..124b26]
    F2 = MAX(F2, F13)
    COMP(F1, F2)
    IF GE JUMP xb_rel
    F2 = F2 - F1                # attack [I 124ba6]: state += coefficient x min(target - state, limit); the hang counter is cleared
    F3 = DM(AG_LIM)
    F2 = MIN(F2, F3)
    F3 = DM(AG_ATC)
    F2 = F2 * F3
    F1 = F1 + F2
    DM(AG_HC) = R13
    JUMP xb_gain
xb_rel:
    F2 = F1 - F2                # release: state - target >= 0
    R4 = DM(AG_HC)
    R5 = DM(AG_HL)
    COMP(R4, R5)
    IF GE JUMP xb_nor
    R4 = R4 + 1                 # hang [I 124b3e..124b54]: the slowest pair for the first b283a blocks after the last attack
    DM(AG_HC) = R4
    F3 = DM(AG_SA)
    F4 = DM(AG_SB)
    JUMP xb_sub
xb_nor:
    F3 = DM(AG_A)               # [I 124b55]: state -= (state - target) a + b
    F4 = DM(AG_B)
xb_sub:
    F2 = F2 * F3
    F1 = F1 - F2
    F1 = F1 - F4
    F1 = MAX(F1, F13)           # clamped at 0 [I 124b5e]
    JUMP xb_gain
xb_off:
    F1 = PASS F13
    DM(AG_D) = R13
    DM(AG_SQ) = R13
xb_gain:
    DM(AG_S) = F1
    F5 = -199.3156857           # gain = base x 10^(-60 state) = base x 2^(-199.3157 state) [I 124a76, squared at 124b8f]
    F4 = F1 * F5
    CALL xf_exp2
    F5 = DM(AGCBASE)
    F4 = F4 * F5
    F5 = DM(AG_G)
    F4 = F4 - F5
    F5 = 0.25
    F4 = F4 * F5                # a quarter of the difference per frame [I 127cde]
    DM(AG_STEP) = F4
    RTS

xf_clr:                         # end of the restart [I 124f1b -> 12b283]: filter / notch states, AGC and detector memories cleared
    I1 = BQS_I
    LCNTR = 16, DO xk_b UNTIL LCE
xk_b: DM(I1, M1) = R13
    I1 = AG_DLY
    LCNTR = 24, DO xk_d UNTIL LCE
xk_d: DM(I1, M1) = R13
    DM(AG_S) = R13
    DM(AG_D) = R13
    DM(AG_SQ) = R13
    DM(MN_S1) = R13
    DM(MN_S2) = R13
    DM(DE_Y) = R13
    DM(NZ_S1) = R13
    DM(NZ_S2) = R13
    DM(NB_CNT) = R13
    DM(DCAVG) = R13
    DM(FMPI) = R13
    DM(FMPQ) = R13
    DM(NB_AVG) = R13
    I1 = NR_H                   # the adaptive filters (NR and auto notch): histories and weights
    LCNTR = 0xD00, DO xk_h UNTIL LCE
xk_h: DM(I1, M1) = R13
    DM(LMS_NR) = R13
    DM(LMS_ANF) = R13
    RTS

# ---- the level loop of the attenuator [I 124f34 .. 1250ec]: CONV_ENABLE = 1 only ----------------------------------------------------
# Every block: P = sum of the squares of 4 input samples (x 0.7526 [I 12b0c5]; which of ICOM's two streams this is, is not known:
# the I word of the frame here [G]); smoothed with c1 (class 0: 1, class 1 = AM: 0.01) and leaked with c2 (0 / 0.99999988);
# Q = smoothed / reference (0.2685 / 0.1074); outside 0.5 .. 1 the required attenuation b28a2 = 0.5 dB x (the value of 16 blocks
# ago) + 10 log10 Q; peak hold b28a3 (falls 0.02 dB per block after 120 blocks within 3 dB of it); automatic steps =
# trunc(2 x b28a3) <= 123. The value to the attenuator is max(limit, automatic) (xf_rfg); the meter's compensation follows.
rf_level:
    R4 = DM(XI_RAW)
    R5 = 0xFFFFFF00             # the low byte is a side channel [I 1257ab]
    R4 = R4 AND R5
    R8 = -31
    F4 = FLOAT R4 BY R8
    R5 = 0x3F406A5D             # 0.7526 [I 12b0c5]
    F4 = F4 * F5
    F4 = F4 * F4
    F5 = DM(LV_P)
    F5 = F5 + F4
    DM(LV_P) = F5
    R4 = DM(LV_CNT)
    R4 = R4 + 1
    R5 = 4
    COMP(R4, R5)
    IF LT JUMP rl_cnt
    DM(LV_CNT) = R13
    JUMP lv_blk
rl_cnt:
    DM(LV_CNT) = R4
    RTS

lv_blk:
    F2 = DM(LV_P)
    DM(LV_P) = R13
    F0 = DM(LV_L)
    R4 = DM(LV_ON)              # b2898: the first call clears the smoothed level [I 124f3f..124f4d]
    COMP(R4, R13)
    IF EQ JUMP lb_go
    DM(LV_ON) = R13
    F0 = PASS F13
lb_go:
    R7 = DM(AG_CLS)
    I4 = R7
    F1 = F2 - F0
    MODIFY(I4, LVT)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F3 = DM(0, I4)# c1 (rising and falling alike: the two tables of ICOM are equal)
    MODIFY(I4, -(LVT))
    F1 = F1 * F3
    F9 = F0 + F1                # smoothed power
    MODIFY(I4, LVT + 4)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F3 = DM(0, I4)# c2
    MODIFY(I4, -(LVT + 4))
    F3 = F9 * F3
    DM(LV_L) = F3
    R4 = DM(AG_RS)              # restart or AGC off: no automatic attenuation, level cleared [I 124f90..124fa2]
    COMP(R4, R13)
    IF GT JUMP lb_off
    R4 = DM(F_AGC)
    COMP(R4, R13)
    IF EQ JUMP lb_off
    MODIFY(I4, LVT + 6)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F4 = DM(0, I4)# reference
    MODIFY(I4, -(LVT + 6))
    F5 = RECIPS F4              # Q = smoothed / reference, reciprocal by two Newton steps
    F6 = F4 * F5
    F7 = 2.0
    F6 = F7 - F6
    F5 = F5 * F6
    F6 = F4 * F5
    F6 = F7 - F6
    F5 = F5 * F6
    F8 = F9 * F5                # Q
    F6 = 1.0
    COMP(F8, F6)
    IF GT JUMP lb_upd
    F7 = 0.5
    COMP(F8, F7)
    IF GE JUMP lb_peak          # 0.5 <= Q <= 1: b28a2 stays [I 12507a..125085]
lb_upd:
    F4 = 1.0e-10
    F4 = F4 + F8
    CALL xf_log2
    F5 = 3.0102999566           # 10 log10 = 3.0103 log2
    F4 = F4 * F5
    R7 = DM(LV_VH)              # (F4 and R4 are the same register)
    F6 = FLOAT R7
    F7 = 0.5
    F6 = F6 * F7
    F4 = F4 + F6
    DM(LV_A2) = F4
lb_peak:
    F1 = DM(LV_A3)
    F2 = DM(LV_A2)
    COMP(F1, F2)
    IF GE JUMP lb_p1
    F1 = PASS F2
    DM(LV_A3) = F1
lb_p1:
    F3 = 3.0
    F3 = F1 - F3
    COMP(F3, F2)
    IF GE JUMP lb_p2
    R4 = 120                    # within 3 dB of the peak: the hang counter restarts [I 12509d]
    DM(LV_A4) = R4
lb_p2:
    R4 = DM(LV_A4)
    R4 = R4 - 1
    DM(LV_A4) = R4
    IF GT JUMP lb_p3
    F1 = DM(LV_A3)
    F3 = 0.02
    F1 = F1 - F3
    DM(LV_A3) = F1
lb_p3:
    F1 = DM(LV_A3)
    COMP(F1, F13)
    IF GE JUMP lb_p4
    F1 = PASS F13
    DM(LV_A3) = R13
lb_p4:
    F1 = F1 + F1
    R4 = TRUNC F1
    R5 = 123
    R4 = MIN(R4, R5)            # at most 123 steps = 61.5 dB [I 1250c8]
    JUMP lb_set
lb_off:
    DM(LV_L) = R13
    R4 = PASS R13
lb_set:
    DM(RFG_AUTO) = R4
    CALL xf_rfg                 # v = max(limit, automatic): to conv_att when it changed
    R4 = DM(LV_RI)              # the ring of the last 16 values [I 124fb6 .. 125013]
    I4 = R4
    R5 = DM(RFG_STEPS)
    MODIFY(I4, LV_RL)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = R5
    MODIFY(I4, -(LV_RL))
    MODIFY(I4, LV_RV)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = R12# v (xf_rfg leaves it in R12)
    MODIFY(I4, -(LV_RV))
    R4 = R4 + 1
    R5 = 16
    COMP(R4, R5)
    IF LT JUMP lb_r
    R4 = PASS R13
lb_r:
    DM(LV_RI) = R4
    I4 = R4
    MODIFY(I4, LV_RV)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R7 = DM(0, I4)# the oldest entry: the value in force 16 blocks ago
    MODIFY(I4, -(LV_RV))
    MODIFY(I4, LV_RL)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R8 = DM(0, I4)
    MODIFY(I4, -(LV_RL))
    DM(LV_VH) = R7
    R7 = R7 - R8                # v - limit >= 0: the automatic part
    F4 = FLOAT R7
    F5 = -0.1660964047          # -0.05 log2(10): the meter's power compensation b283c = 10^(0.05 (v - limit)) [I 125016..12504e]
    F4 = F4 * F5
    CALL xf_exp2
    F5 = RECIPS F4
    F6 = F4 * F5
    F7 = 2.0
    F6 = F7 - F6
    F5 = F5 * F6
    F6 = F4 * F5
    F6 = F7 - F6
    F5 = F5 * F6
    DM(RFG_MC) = F5
    RTS

xf_log2:                        # F4 > 0 -> F4 = log2 (error 0.0075); clobbers F5 .. F7, R8 .. R10
    R8 = LOGB F4
    R9 = MANT F4
    R9 = LSHIFT R9 BY -1
    R10 = -30
    F5 = FLOAT R9 BY R10
    F6 = 1.0
    F5 = F5 - F6                # m = 0 .. 1
    F6 = F6 - F5
    F6 = F6 * F5
    F7 = 0.3466
    F6 = F6 * F7
    F5 = F5 + F6                # log2 (1 + m)
    F4 = FLOAT R8
    F4 = F4 + F5
    RTS

# ---- noise value: F0 -> PN (2nd-order high pass at 3 kHz [G: ICOM's filter b4a9d is not known], then ICOM's count); keeps F0, F1 --
xf_hp:
    F5 = DM(HPT + 0)
    F6 = F5 * F0
    F7 = DM(NZ_S1)
    F7 = F7 + F6                # y = b0 x + s1
    F5 = DM(HPT + 1)
    F5 = F5 * F0
    F6 = DM(NZ_S2)
    F5 = F5 + F6
    F8 = DM(HPT + 3)
    F8 = F8 * F7
    F5 = F5 - F8
    DM(NZ_S1) = F5
    F5 = DM(HPT + 2)
    F5 = F5 * F0
    F8 = DM(HPT + 4)
    F8 = F8 * F7
    F5 = F5 - F8
    DM(NZ_S2) = F5
    F8 = ABS F7                 # ICOM's noise value [I 12b95b .. 12b9d2]: of the last 96 samples (24 blocks) the number whose
    R9 = 0x3EB33333             # high-passed demodulator output exceeds 0.35 in magnitude [I 12b95b: 0x3eb33333] ...
    COMP(F8, F9)
    IF LE JUMP xh_nc
    R10 = DM(NZ_N)
    R10 = R10 + 1
    DM(NZ_N) = R10
xh_nc:
    R10 = DM(NZ_C)
    R10 = R10 + 1
    R11 = 96
    COMP(R10, R11)
    IF LT JUMP xh_st
    R10 = DM(NZ_N)              # ... x 2.2 in FM-class modes, x 1.1 otherwise [I 12b99b .. 12b9b9], truncated
    F8 = FLOAT R10
    R9 = 0x3F8CCCCD
    R11 = DM(DEMOD)
    R10 = 2
    COMP(R11, R10)
    IF NE JUMP xh_k
    R9 = 0x400CCCCD
xh_k:
    F8 = F8 * F9
    R10 = TRUNC F8
    DM(PN) = R10                # the noise value (low byte of the class-1 word)
    DM(NZ_N) = R13
    R10 = PASS R13
xh_st:
    DM(NZ_C) = R10
    RTS

# ---- rxf_fm: noise detector input and de-emphasis ---------------------------------------------------------------
# de-emphasis: one pole, tau = 750 us, unity gain at 1 kHz (DET: a, K) [G]: the usual NBFM figure; 6 dB per octave
# through the voice band (300 Hz .. 3 kHz) against a phase-modulated transmitter's pre-emphasis; the corner is 212 Hz.
rxf_fm:                         # F0 = discriminator output in / out
    R4 = DM(X_NOISE)
    COMP(R4, R13)
    IF EQ JUMP xm_de
    CALL xf_hp
xm_de:
    R4 = DM(X_DEEMP)
    COMP(R4, R13)
    IF EQ RTS
    F2 = DM(DE_Y)
    F3 = F0 - F2
    F4 = DM(DET + 0)
    F3 = F3 * F4
    F2 = F2 + F3
    DM(DE_Y) = F2
    F4 = DM(DET + 1)
    F0 = F2 * F4
    RTS

# ---- rxf_af: manual notch, auto notch (LMS error), noise reduction (LMS prediction) -----------------------------
rxf_af:                         # F0 = audio in / out
    R4 = DM(F_MNE)
    COMP(R4, R13)
    IF EQ JUMP xa_anf
    F2 = DM(MN_S1)              # y = x + s1; s1 = b1 x - a1 y + s2; s2 = x - a2 y
    F3 = DM(MN_S2)
    F4 = F0 + F2                # y
    F5 = DM(MN_B1)
    F5 = F5 * F0
    F5 = F5 + F3
    F6 = DM(MN_A1)
    F6 = F6 * F4
    F5 = F5 - F6
    DM(MN_S1) = F5
    F6 = DM(MN_A2)
    F6 = F6 * F4
    F5 = F0 - F6
    DM(MN_S2) = F5
    F0 = PASS F4
xa_anf:
    R4 = DM(F_ANF)
    COMP(R4, R13)
    IF EQ JUMP xa_nr
    I4 = LMS_ANF
    CALL xf_lms
    F0 = PASS F2                # the error: the predictable (carrier) part removed
xa_nr:
    R4 = DM(F_NR)
    COMP(R4, R13)
    IF EQ RTS
    I4 = LMS_NR
    CALL xf_lms
    F4 = DM(NR_MIX)
    F5 = F1 - F0
    F5 = F5 * F4
    F0 = F0 + F5                # (1 - m) x + m y
    RTS

# NLMS line enhancer. I4 = block; F0 = x (kept) -> F1 = y = prediction of x from the delayed taps, F2 = e = x - y.
# taps: x[n - 1 - D - S k], k = 0 .. NT - 1 on a doubled ring (every sample is stored at p and p + RING: the window is linear)
xf_lms:
    R12 = DM(0, I4)             # p: index of the newest sample
    R11 = DM(3, I4)             # RING
    R10 = DM(4, I4)             # D
    R9 = DM(5, I4)              # history base
    R8 = R9 + R12
    R8 = R8 + R11
    R8 = R8 - R10               # address of the first tap
    R7 = DM(2, I4)              # -S
    M4 = R7
    R14 = PASS R8
    R15 = DM(6, I4)             # weights
    I1 = R8
    I2 = R15
    R7 = DM(1, I4)              # NT
    F1 = PASS F13
    F2 = PASS F13
    LCNTR = R7, DO xl_p UNTIL LCE
    F4 = DM(I2, M1)
    F5 = DM(I1, M4)
    F6 = F4 * F5
    F1 = F1 + F6                # y
    F6 = F5 * F5
xl_p: F2 = F2 + F6              # power of the taps
    F8 = 0.01                   # regularisation (was 1e-10): with the ring still empty (the filter just switched on, or the 3 ms of silence
    F8 = F8 + F2                # of a restart) the tap power is that of one or two taps and mu e x / P made the weights jump by tens
    F2 = F0 - F1                # e
    F3 = RECIPS F8              # 1 / (P + eps), two Newton steps
    F4 = F8 * F3
    F5 = 2.0
    F4 = F5 - F4
    F3 = F3 * F4
    F4 = F8 * F3
    F4 = F5 - F4
    F3 = F3 * F4
    F4 = DM(7, I4)              # mu
    F4 = F4 * F2
    F9 = F4 * F3                # g = mu e / P
    I1 = R14
    I2 = R15
    R7 = DM(1, I4)
    LCNTR = R7, DO xl_u UNTIL LCE
    F4 = DM(0, I2)
    F5 = DM(I1, M4)
    F6 = F5 * F9
    F4 = F4 + F6
xl_u: DM(I2, M1) = F4
    R12 = DM(0, I4)             # push x
    R12 = R12 + 1
    R11 = DM(3, I4)
    R8 = R11 - 1
    R12 = R12 AND R8
    DM(0, I4) = R12
    R9 = DM(5, I4)
    R8 = R9 + R12
    I1 = R8
    DM(0, I1) = F0
    R8 = R8 + R11
    I1 = R8
    DM(0, I1) = F0
    RTS

# ---- rxf_noise: the squelch's noise byte every 10 ms; R4 = field in (kept) -> R6 = byte -------------------------------------
# ICOM's noise value [I 12b95b .. 12b9d2; ICOM_FINDINGS 10.2]: the number of the last 96 samples whose high-passed demodulator
# output exceeds 0.35 in magnitude, x 2.2 in FM-class modes, x 1.1 otherwise (AM, DV ...), truncated: 0 .. 211. It is measured in
# xf_hp (FM: rxf_fm, AM: after the AGC, rxf_agc, 7E 03 bit 2 = default on) and read here (PN); the sequence byte and the word are
# dsp_rx.asm's. The old rule (noise = clamp(2 (30 - field), 0, 81)) stays for FM with 7E 03 bit 4 clear.
rxf_noise:
    R0 = DM(DEMOD)
    R1 = 1
    COMP(R0, R1)
    IF EQ JUMP xn_real
    R6 = DM(X_NOISE)
    COMP(R6, R13)
    IF NE JUMP xn_real
    R6 = 30                     # the old rule: noise = clamp(2 (30 - field), 0, 81)
    R6 = R6 - R4
    R7 = R6 + R6
    R6 = MAX(R7, R13)
    R7 = 81
    R6 = MIN(R6, R7)
    RTS
xn_real:
    R6 = DM(PN)
    RTS

# ---- hooks for the S-meter word (dsp_rx.asm sm block) -----------------------------------------------------------
rxf_nz:                         # -> R7 != 0: this mode sends noise-sample words (FM; AM with 7E 03 bit 2); clobbers R5
    R7 = DM(DEMOD)
    R5 = 2
    COMP(R7, R5)
    IF EQ JUMP xz_y
    R5 = 1
    COMP(R7, R5)
    IF NE JUMP xz_n
    R7 = DM(X_AMNZ)
    RTS
xz_n:
    R7 = PASS R13
    RTS
xz_y:
    R7 = 1
    RTS

rxf_ovf:                        # -> R5 = 0x80000000 once if an ADC overload was seen since the last word (class 9), else 0
    R5 = DM(OVF_L)
    COMP(R5, R13)
    IF EQ RTS
    DM(OVF_L) = R13
    R5 = 0x80000000
    RTS
