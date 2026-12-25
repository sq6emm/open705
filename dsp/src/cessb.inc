# src/cessb.inc: (27E / 27F, GitHub issue 12) CESSB - Controlled Envelope SSB for the voice transmit chain (hook contract: head of
# dsp_rx.asm). OUR extension word 7E 0E mm dd (none of ICOM's), TX_ENABLE = 1 variants only (dsp_rx / dsp_conv: tc_ext never runs).
# Memory: the state block CSD 0xB39D0..0xB39EF, the rings CSRI 0xB3902..0xB3989 / CSRQ 0xB3D58..0xB3DDF, the gain points CSPR / CSMR
# 0xB398A..0xB39B9 (free words of tx.inc's block between TXSIN's end 0xB3901 and TXBQ 0xB3A00, and between TXLPF21's end 0xB3D57 and
# TXFMHP 0xB3E00), the window TXCSH 0xB3EA0..0xB3EAF (gen_tx_tables.py). CONTRACT.md 7.3, docs/TX_OWN.md 7, tools/txcheck.py group cessb.
#
# WHAT IT DOES (voice USB / LSB with the microphone mix only; off by default, can be switched on):
#   - The complex baseband z = I + jQ of the Hilbert modulator (before tx_alc, the RF ramp, 7E 05 and DFX_TXIF) goes through a look-ahead
#     delay of CS_D = (CS_K + 1) x CS_B = 136 frames (2.83 ms) and is multiplied by ONE smooth gain g(n), I and Q alike (the side band's
#     phase structure kept: no phase modulation of the envelope). g never lets |z| exceed C = 0.9999 x ALCMX (the SSB ceiling 0.37733):
#       r_b  = min(1, C / max |z| over block b of CS_B = 8 frames)                (the bound each block needs)
#       P[b] = min(r_{b-1}, r_b)                                                    (a gain point at every block boundary)
#       M[b] = min(P[b .. b + CS_K - 1])                                            (erosion over CS_K = 16 points: 2.67 ms)
#       G[b] = sum_s h_s M[b - s], h = Hann, CS_K taps, sum h <= 1 (TXCSH)          (smoothing: the gain-reduction window)
#     and g ramps linearly from G[c - 1] to G[c] over the samples of block c - 1. Every M[b - s] covers the point P[c] (s = 0 .. CS_K - 1), so
#     G[c] <= P[c] <= r_{c-1} and G[c - 1] <= r_{c-1}: the ramp over block c - 1 stays below its own bound - the peak is taken down BEFORE it
#     arrives, over a raised-cosine-like window of ~5 ms (2.67 ms erosion + 2.67 ms Hann edges), never clipped. Feed-forward: no loop, no
#     limit cycle (a steady tone gets a constant gain). tx_alc stays behind it as the last-resort backstop; with CESSB it never acts (E5F 1.0).
#   - The 23S peak limiter in front (tr_cta, -4 dB of the ceiling) would keep every peak away from this stage: while CESSB runs its SSB target
#     CSLT is 0.23808 x 10^(level / 20) (level 1..12 dB, default 6 = +2 dB over the ceiling), slewed with a 10 ms time constant (a level change
#     while keyed is no step); else exactly the 23U target 0.23808 (the immediate tr_cta had: CESSB off = bit for bit as 27C / 27D).
#   - Applies only while: this key latched CESSB on (7E 0E mm bit 0 at the key's first frame - a 7E 0E while transmitting changes the level
#     at once but on / off from the NEXT key), the modulator is USB / LSB (MODEC 0 / 1), the source is the mic mix (7E 02 00, TXMM 0: never
#     7E 02 01 / 02 / 03, the test tones) and word 00 bit 1 is set (USB MOD muted: the voice word, never the USB-D / LSB-D data word). Any
#     other frame: tx_alc on the undelayed z as before, the default target. CW never comes here (tz_out direct), nor AM / FM / RTTY / DV.
#   - Cost: off 3 instructions a frame (tz_alc -> cs_alc); on about +80 a frame on average (txcheck budget). Latency +136 frames = 2.83 ms on the
#     microphone path while it runs (the start-of-key blank is >= 20 ms: the first 2.83 ms of an over are inside it).
# Readbacks: E000007F the gain now (float bits, 1.0 = none), E0000080 the lowest gain point since the key (float bits), E0000081 = 80000000 |
# running in this key << 9 | configured on << 8 | level dB (0 in TX_ENABLE = 0 images; bit 31 = this image has CESSB: the CPU's test).
# Hooks: cs_init (from ap_init, every variant), cs_cmd (from tc_ext), cs_alc (tz_alc), cs_dbg (board.inc p18_dbg). None of them changes
# the length of the code before it (the call sites replace an instruction each): every routine of 27C keeps its address.
.equ CSD, 0xB39D0
.equ CSCF, CSD + 0              # 7E 0E mm bit 0: configured on
.equ CSLV, CSD + 1              # the level in dB in effect (1..12)
.equ CSACT, CSD + 2             # 1: CESSB runs in this key (CSCF latched at the key's first frame through tz_alc)
.equ CSGATE, CSD + 3            # CSCF OR CSACT: cs_alc's first test (0: tx_alc exactly as before)
.equ CSLT, CSD + 4              # tr_cta's SSB target (float): 0.23808 unless CESSB runs (tx.inc tr_cta reads it)
.equ CSLTT, CSD + 5             # its value while CESSB runs: 0.23808 x 10^(level / 20)
.equ CSIX, CSD + 6              # ring index 0 .. CS_D - 1
.equ CSBC, CSD + 7              # frame in the block 0 .. CS_B - 1
.equ CSBM, CSD + 8              # largest |z|^2 of the block so far (float)
.equ CSRP, CSD + 9              # the previous block's bound r (float)
.equ CSPW, CSD + 10             # CSPR write index
.equ CSMW, CSD + 11             # CSMR write index
.equ CSG, CSD + 12              # the gain of the output now (float; debug word E000007F)
.equ CSGD, CSD + 13             # its step per frame (float)
.equ CSGL, CSD + 14             # the last gain point G (float)
.equ CSGMIN, CSD + 15           # the lowest gain point since the key (float; debug word E0000080)
.equ CSX0, CSD + 16             # scratch: the frame's output I / Q over the block work
.equ CSX1, CSD + 17
.equ CSW, CSD + 18              # the low 16 bits of the last 7E 0E
.equ CSON, CSD + 19             # 1: this frame went through CESSB
.equ CSRI, 0xB3902              # the I ring, CS_D words
.equ CSPR, 0xB398A              # the points P, CS_K words (a ring, read in any order: a minimum)
.equ CSMR, 0xB399A              # the eroded points M, 2 x CS_K words (each written at w and w + CS_K: the last CS_K in time order from w)
.equ CSRQ, 0xB3D58              # the Q ring, CS_D words
.equ CS_B, 8                    # frames per block (= gain point)
.equ CS_K, 16                   # points per window (= gen_tx_tables.py CS_K, TXCSH)
.equ CS_D, 136                  # (CS_K + 1) x CS_B: the look-ahead delay in frames

cs_init:                        # every variant, from ap_init (tx_init): the block from zero, CESSB off, level 6 dB (7E 0E 00 06)
    I4 = CSD
    LCNTR = 16, DO csi_z UNTIL LCE
    DM(I4, M1) = R13
csi_z:
    DM(I4, M1) = R13
    F4 = 1.0
    DM(CSG) = F4
    DM(CSGL) = F4
    DM(CSGMIN) = F4
    DM(CSRP) = F4
    R3 = 0x7E0E0006
    CALL cs_set
    F4 = 0.23808                # (TXST is not cleared yet here: the 23U target set in any case)
    DM(CSLT) = F4
    RTS

cs_cmd:                         # from tc_ext (src/tx.inc, TX_ENABLE = 1 only) for the sub-functions it does not take: R4 = it, R3 = the word.
    R5 = 0x0E                   #   Keeps R0 R2 R3 R6
    COMP(R4, R5)
    IF NE RTS
cs_set:                         # 7E 0E mm dd: mm bit 0 on (the next key; while keyed the running key keeps its state), dd = level dB (0 -> 6, > 12 -> 12)
    R5 = 0xFFFF
    R4 = R3 AND R5
    DM(CSW) = R4
    R4 = LSHIFT R3 BY -8
    R5 = 1
    R4 = R4 AND R5
    DM(CSCF) = R4
    R7 = DM(CSACT)
    R7 = R7 OR R4
    DM(CSGATE) = R7
    R5 = 0xFF
    R4 = R3 AND R5
    R5 = 6
    COMP(R4, R13)
    IF EQ R4 = PASS R5
    R5 = 12
    R4 = MIN(R4, R5)
    DM(CSLV) = R4
    R4 = R4 - R5                # 0.23808 x 10^(dd / 20) = 0.947813 x 2^((dd - 12) x log2(10) / 20) (xf_exp2 takes x <= 0)
    F4 = FLOAT R4
    F5 = 0.1660964047
    F4 = F4 * F5
    CALL xf_exp2                # (src/rxfeat.inc; clobbers F5, F7, R10; keeps R0 R2 R3 R6)
    F5 = 0.94781336
    F4 = F4 * F5
    DM(CSLTT) = F4
    R7 = DM(TXST)               # keyed: tr_cta's target follows in cs_alc (slewed); receiving: the 23U target until the next key latches
    R5 = 2
    COMP(R7, R5)
    IF EQ RTS
    F4 = 0.23808
    DM(CSLT) = F4
    RTS

cs_alc:                         # from tz_alc (src/tx.inc) instead of tx_alc: F0 = zi, F1 = zq (every modulator but CW) -> CESSB when it runs
    R4 = DM(CSGATE)             #   -> tx_alc. Uses what tx_alc uses (F2..F12, F14, I4) and I5, R6
    COMP(R4, R13)
    IF EQ JUMP tx_alc           # neither configured nor running: tx_alc exactly as before (3 instructions)
    R4 = DM(TQKEYF)             # the key's first frame: this key's CESSB from the configuration, everything from rest
    COMP(R4, R13)
    IF EQ CALL cs_key
    DM(CSON) = R13
    R4 = DM(CSACT)
    COMP(R4, R13)
    IF EQ JUMP tx_alc
    R4 = DM(MODEC)              # every frame: voice SSB only - USB / LSB, the mic mix (7E 02 00), word 00 bit 1 (USB MOD muted: not USB-D)
    R5 = 1
    COMP(R4, R5)
    IF GT JUMP cs_na
    R4 = DM(TXMM)
    COMP(R4, R13)
    IF NE JUMP cs_na
    R4 = DM(CMDTAB + 0x00)
    R5 = 2
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ JUMP cs_na
    R4 = 1
    DM(CSON) = R4
    F4 = DM(CSLT)               # tr_cta's target slews to the level's (10 ms): no step of the drive
    F5 = DM(CSLTT)
    F5 = F5 - F4
    F6 = 0.0020833333
    F5 = F5 * F6
    F4 = F4 + F5
    DM(CSLT) = F4
    F2 = F0 * F0                # |z|^2 of the newest sample -> the block's largest
    F3 = F1 * F1
    F2 = F2 + F3
    F3 = DM(CSBM)
    F3 = MAX(F3, F2)
    DM(CSBM) = F3
    R4 = DM(CSIX)               # the rings: out the sample of CS_D frames ago, this one in
    R5 = CSRI
    R5 = R5 + R4
    R6 = CSRQ
    R6 = R6 + R4
    I4 = R5
    I5 = R6
    NOP
    NOP
    F6 = DM(0, I4)
    F7 = DM(0, I5)
    DM(0, I4) = F0
    DM(0, I5) = F1
    R4 = R4 + 1
    R5 = CS_D
    COMP(R4, R5)
    IF GE R4 = PASS R13
    DM(CSIX) = R4
    F4 = DM(CSG)                # its gain: the ramp from the previous gain point to the next
    F0 = F6 * F4
    F1 = F7 * F4
    F5 = DM(CSGD)
    F4 = F4 + F5
    DM(CSG) = F4
    R4 = DM(CSBC)
    R4 = R4 + 1
    R5 = CS_B
    COMP(R4, R5)
    IF GE JUMP cs_blk
    DM(CSBC) = R4
    JUMP tx_alc
cs_na:
    F4 = 0.23808                # not voice SSB in this frame: the 23U target, z as without CESSB
    DM(CSLT) = F4
    JUMP tx_alc

cs_blk:                         # every CS_B frames: the gain point CS_K blocks back
    DM(CSBC) = R13
    DM(CSX0) = F0
    DM(CSX1) = F1
    F2 = DM(CSBM)               # r = min(1, C / max |z|), C = 0.9999 x the ceiling (float rounding of the ramp and the window sum)
    DM(CSBM) = R13
    F4 = 1.0
    F5 = DM(ALCMX2)
    F6 = 0.99980001
    F5 = F5 * F6
    COMP(F2, F5)
    IF LE JUMP csb_r
    F9 = RSQRTS F2              # seed, then three Newton steps y = y (1.5 - 0.5 m y^2) (as tx_alc)
    F10 = 0.5
    F11 = 1.5
    F12 = F2 * F10
    F14 = F9 * F9
    F14 = F14 * F12
    F14 = F11 - F14
    F9 = F9 * F14
    F14 = F9 * F9
    F14 = F14 * F12
    F14 = F11 - F14
    F9 = F9 * F14
    F14 = F9 * F9
    F14 = F14 * F12
    F14 = F11 - F14
    F9 = F9 * F14
    F10 = DM(ALCMX)
    F11 = 0.9999
    F10 = F10 * F11
    F4 = F9 * F10
csb_r:
    F5 = DM(CSRP)
    DM(CSRP) = F4
    F8 = MIN(F4, F5)            # P = the bound of both blocks next to this boundary (F8: R4 / F4 are one register)
    R4 = DM(CSPW)
    R5 = CSPR
    R5 = R5 + R4
    I4 = R5
    R4 = R4 + 1
    R5 = CS_K - 1
    R4 = R4 AND R5
    DM(CSPW) = R4
    DM(0, I4) = F8
    I4 = CSPR                   # M = the lowest of the last CS_K points (erosion)
    NOP
    NOP
    F9 = DM(I4, M1)
    LCNTR = CS_K - 1, DO csb_m UNTIL LCE
    F6 = DM(I4, M1)
csb_m:
    F9 = MIN(F9, F6)
    R4 = DM(CSMW)               # M into its ring twice (w, w + CS_K): the last CS_K values in time order from CSMR + the new w
    R5 = CSMR
    R5 = R5 + R4
    I4 = R5
    R4 = R4 + 1
    R7 = CS_K - 1
    R4 = R4 AND R7
    DM(CSMW) = R4
    DM(0, I4) = F9
    DM(CS_K, I4) = F9
    R5 = CSMR
    R5 = R5 + R4
    I4 = R5
    I5 = TXCSH
    NOP
    NOP
    F8 = PASS F13               # G = the window over the last CS_K values of M
    LCNTR = CS_K, DO csb_f UNTIL LCE
    F6 = DM(I4, M1)
    F7 = DM(I5, M1)
    F6 = F6 * F7
csb_f:
    F8 = F8 + F6
    F4 = DM(CSGL)               # the next CS_B outputs ramp from the previous point to this one
    DM(CSG) = F4
    F5 = F8 - F4
    F6 = 0.125                  # 1 / CS_B
    F5 = F5 * F6
    DM(CSGD) = F5
    DM(CSGL) = F8
    F4 = DM(CSGMIN)
    F4 = MIN(F4, F8)
    DM(CSGMIN) = F4
    F0 = DM(CSX0)
    F1 = DM(CSX1)
    JUMP tx_alc

cs_key:                         # the key's first frame through tz_alc (TQKEYF = 0): CSACT = the configuration; rings 0, points / gains 1.0
    R4 = DM(CSCF)               #   Uses R4, F4, I4
    DM(CSACT) = R4
    DM(CSGATE) = R4
    F5 = 0.23808                # (F5: R4 holds the configuration)
    COMP(R4, R13)
    IF EQ JUMP csk_t
    F5 = DM(CSLTT)
csk_t:
    DM(CSLT) = F5
    I4 = CSRI
    LCNTR = CS_D, DO csk_i UNTIL LCE
csk_i:
    DM(I4, M1) = R13
    I4 = CSRQ
    LCNTR = CS_D, DO csk_q UNTIL LCE
csk_q:
    DM(I4, M1) = R13
    F4 = 1.0
    I4 = CSPR                   # CSPR + CSMR: 3 x CS_K words
    LCNTR = 3 * CS_K, DO csk_p UNTIL LCE
csk_p:
    DM(I4, M1) = F4
    DM(CSIX) = R13
    DM(CSBC) = R13
    DM(CSBM) = R13
    DM(CSPW) = R13
    DM(CSMW) = R13
    DM(CSGD) = R13
    DM(CSRP) = F4
    DM(CSG) = F4
    DM(CSGL) = F4
    DM(CSGMIN) = F4
    RTS

cs_dbg:                         # from p18_dbg (src/board.inc dm45): R5 = kk - 0x74 -> E000007F / 80 / 81, any other kk 0. Uses R7
    R7 = TX_ENABLE
    COMP(R7, R13)
    IF EQ JUMP dm_z
    R7 = 11
    COMP(R5, R7)
    IF NE JUMP csd_1
    R5 = DM(CSG)
    RTS
csd_1:
    R7 = 12
    COMP(R5, R7)
    IF NE JUMP csd_2
    R5 = DM(CSGMIN)
    RTS
csd_2:
    R7 = 13
    COMP(R5, R7)
    IF NE JUMP dm_z
    R5 = DM(CSACT)
    R5 = LSHIFT R5 BY 9
    R7 = DM(CSCF)
    R7 = LSHIFT R7 BY 8
    R5 = R5 OR R7
    R7 = DM(CSLV)
    R5 = R5 OR R7
    R7 = 0x80000000
    R5 = R5 OR R7
    RTS
