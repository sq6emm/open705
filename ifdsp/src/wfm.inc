# src/wfm.inc: the second FPGA stream DFR_WFM (SPORT4 B), ICOM's ADC-overload rule, WFM audio and WFM S-meter
# (hook contract: head of dsp_rx.asm). Memory 0xB7800..0xB7BFF. Evidence: ICOM_FINDINGS.md 0b, 3, 8.4, 10.2.
#
# HARDWARE
#   DFR_WFM is DAI_P06 (ball M11) <- FPGA ball C2 [C p81 480 455 200 80 (R, DFR_WFM line at the ball M11 row),
#   C p83 700 160 200 50 (R533 22 ohm to DIFFIO_L3p)], M11 = DAI_P06 [D ds21478 ball table]. board_init already routes
#   SPORT4_DB_I = DAI_PB06 (SRU_DAT1 = 0x05012189, bits 29..24 = 5 = PB06, HWR table A-77 / Figure A-68), the pin as an
#   input (SRU_PBEN1 = 0x01000000: PBEN06_I bits 5..0 = 0 = LOW, HWR Figure A-87 / table A-114) and the SPORT
#   clock / frame of both channels is the one of channel A (BCLK, FRM); ICOM's SPCTL4 = 0x4189F0 [I 12d70d] has the same
#   mode bits as ours (SLEN 31, OPMODE, DIFS, bit 16 L_FIRST).
#   SPCTL4 = 0x800: bit 24 SPEN_B enables channel B, bits 28..27 DXS_B = buffer status (00 empty, 10 partly, 11 full),
#   RXSP4B = 0x863 [D HWR table A-84 (SPCTLx bit descriptions), register list RXSP4B 0x863]. Bit 22 FS_BOTH is "internally
#   set for both enabled channels" in I2S [D HWR A-84], so it is not written (ICOM writes it: 0x4189F0).
#
# A / B ALIGNMENT
#   Both channels are enabled in ONE write of SPCTL4 (dsp_rx.asm start), so they start at the same frame sync and shift
#   one word each per slot: one RXSP4A word and one RXSP4B word per slot. sp4_isr reads the B word in the same visit as
#   the A word (wfm_rxb): slot 0 (the first word of the frame = L = the left channel, SPCTL bit 16 L_FIRST = 1 [D HWR A-84
#   bit 16]) is kept in WF_B0, slot 1 is read and dropped. Reading RXSP4B while it is empty would hang the core (BHD = 0),
#   so DXS_B is tested first; if B is empty at slot 0, WF_B0 = 0 (B delivers nothing: no overload, WFM audio = silence).
#   The A stream is never touched by B: its interrupt, its DXS_A test and its words are as before.
#   ICOM's "slot 0" is the first word of the frame in its DMA buffers (ICOM_FINDINGS 0b); ours is the first word read
#   after the frame sync, the left word, XQ_RAW: the same slot [I 12d6fb: SPCTL bit 16 set, I2S] [G: that the FPGA puts the
#   side channels in the first word is ICOM's code, not measured].
#
# HOOKS
#   wfm_init    nothing to do (all state is in .data)
#   wfm_cmd     word 00: bit 22 rising edge (receive on) -> the overload test is off for 0x18 blocks [I 126336..126350];
#               word 22: the WFM filter states are cleared
#   wfm_rxb     (sp4_isr, per A word; R1 = LR in, preserves R0, R1) reads the B word
#   wfm_frame   every received frame, first in s_rx: side channel of DFR_RXIF slot 0, block work, WFM audio
#               -> R4 = DM(DEMOD); F0 = the WFM audio when R4 = 4 (the caller jumps to s_vol)
#   wfm_ovf     -> R5 = 0x80000000 when the overload word has bit 31 (class 9), plus 0x0C000000 (mode class 11) in WFM
#   wfm_field   -> R4 = S-meter field of the WFM law (not clamped to 1023 below 0: the caller clamps)
# A "block" is ICOM's unit of 4 frames (one DMA interrupt per 4 frames, ICOM_FINDINGS 0b): the overload test, the
# start mute and the 7-block window are counted per block, frame phase 0 is the first frame of a block (b2948 index 0).
.equ RXSP4B, 0x863              # [D HWR register list: RXSP4B 0x863]
.equ WF, 0xB7800
.equ WF_B0, WF + 0              # raw DFR_WFM slot-0 word of this frame (low byte = overload indication)
.equ WF_NIB, WF + 1             # ICOM b29b5: the 24-bit level number assembled from the nibbles
.equ WF_L, WF + 2               # ICOM b2954: level L = number x 2^-24 (float), latched by nibble index >= 6
.equ WF_PH, WF + 3              # frame phase 0..3 (0 = first frame of a block)
.equ WF_MUTE, WF + 4            # ICOM b29b2: blocks left of the start mute (0x18 after receive on)
.equ WF_PREV, WF + 5            # ICOM b2cae: word 00 bit 22 as of the last word 00
.equ WF_WC, WF + 6              # ICOM b2d29: blocks since the last publication (0..6)
.equ WF_LAT, WF + 7             # ICOM b2d2a: overload seen in this window
.equ WF_OVF, WF + 8             # bit 31 of the class-1 word: 0x80000000 / 0 (the last window's latch)
.equ WF_NOVF, WF + 9            # test counters since receive on: detections (a block whose frame 0 had the byte 0xFF)
.equ WF_BLKN, WF + 10           # and blocks
.equ WF_ST, WF + 0x10           # WFM filter states, 7 sections x (s0, s1)
.equ WF_TAB, WF + 0x20          # WFM filter sections, 7 x (gain, k0, k1, k2, k3)
.equ WF_SPENB, 0x01000000       # SPCTL4 bit 24 SPEN_B (dsp_rx.asm start); tools/wfmcheck.py builds a variant with 0
.equ WF_START, 0x18             # blocks of start mute after receive on [I 126350]

.data WF
.zero 16
.data WF_ST
.zero 14
# ICOM's coefficient sets (DM b4c18 -> state b4b42: 4 sections, b4c3c -> b4b4c: 2, b4c04 -> b4b38: 1; read from
# the extracted block 127_INIT_L32_0b4bfc.bin (local RE notes, not published), bit patterns as in ICOM's DM) in the order of the
# chain [I 12be01..12be2e]. Section = gain (the object's gain on its first section, 1.0 on the others: x 1.0 is exact),
# k0 k1 k2 k3 of filter 128877: w = x + k0 s0 + k1 s1, y = w + k2 s0 + k3 s1, s0 <- s1, s1 <- w.
.data WF_TAB
.word 0x3d8ac2f9, 0xbf5e0901, 0xbf692a2f, 0x3f800000, 0x3fc06699     # b4c18 gain 0.06775, sections b4c08..
.word 0x3f800000, 0xbf197069, 0xbf32a9ba, 0x3f800000, 0x3fce6951
.word 0x3f800000, 0xbe969927, 0xbecfef9e, 0x3f800000, 0x3ffc961c
.word 0x3f800000, 0xbd2ed159, 0xbe1b66f2, 0x3f800000, 0x3fe6e52e
.word 0x3f761660, 0xbf7faa58, 0x3fffd4b7, 0x3f800000, 0xbfffffef     # b4c3c gain 0.96128, sections b4c34..
.word 0x3f800000, 0xbf7dcf50, 0x3ffee68e, 0x3f800000, 0xc0000000
.word 0x3e201cb4, 0x80000000, 0x3f2ff1a6, 0x00000000, 0x3f800000     # b4c04 gain 0.15636, section b4c00..

wfm_init:
    RTS

# ---- command words -------------------------------------------------------------------------------
wfm_cmd:                        # R3 = word, R6 = opcode; preserves R0, R2, R3, R6
    COMP(R6, R13)
    IF NE JUMP wc_22
    R4 = LSHIFT R3 BY -22       # word 00 bit 22 = receive on
    R5 = 1
    R4 = R4 AND R5
    R5 = DM(WF_PREV)
    DM(WF_PREV) = R4
    R5 = R4 - R5
    IF LE RTS                   # only a rising edge starts the mute [I 126336..126350]
    R5 = WF_START
    DM(WF_MUTE) = R5
    DM(WF_NOVF) = R13
    DM(WF_BLKN) = R13
    RTS
wc_22:
    R4 = 0x22
    COMP(R6, R4)
    IF NE RTS
    I1 = WF_ST                  # a new mode word: the filters start from zero
    LCNTR = 7, DO wc_z UNTIL LCE
    DM(I1, M1) = R13
wc_z:
    DM(I1, M1) = R13
    RTS

# ---- SPORT4 B ------------------------------------------------------------------------------------
wfm_rxb:                        # R1 = LR (0: slot 0 comes), R0 = the A word: both preserved
    R2 = DM(SPCTL4)
    R3 = 0x18000000             # DXS_B
    R2 = R2 AND R3
    IF NE JUMP wb_rd
    COMP(R1, R13)
    IF NE RTS                   # slot 1, empty: nothing
    DM(WF_B0) = R13             # slot 0, empty: B delivers nothing
    RTS
wb_rd:
    R2 = DM(RXSP4B)
    DM(SC_B1) = R2              # (22) slot 1 = DFR_WFM R: the third word of the wide-scope link (src/scope.inc sct_w)
    COMP(R1, R13)
    IF NE RTS                   # slot 1: read to keep B in step, not used (ICOM reads only slot 0)
    DM(WF_B0) = R2
    RTS

# ---- every received frame -------------------------------------------------------------------------
wfm_frame:
    # 1. FPGA level channel: low byte of DFR_RXIF slot 0 = the first word of the frame = XQ_RAW [I 125820..12584f].
    # ICOM tracks it in every mode but only WFM uses it; here it is tracked in WFM only (saves ~20 instructions per frame
    # elsewhere; a new WFM mode word gets the number within 8 frames)
    R4 = DM(DEMOD)
    R5 = 4
    COMP(R4, R5)
    IF NE JUMP wf_blk
    R0 = DM(XQ_RAW)
    R1 = 0xF0
    R2 = R0 AND R1
    R2 = LSHIFT R2 BY -4        # nibble index
    R3 = 6
    COMP(R2, R3)
    IF GE JUMP wf_latch         # index >= 6: latch
    R1 = 0xF
    R1 = R0 AND R1              # nibble
    R2 = LSHIFT R2 BY 2         # 4 x index
    R3 = 20
    R3 = R3 - R2                # bit position of the nibble: 20 - 4 x index
    R4 = 0xF
    R4 = LSHIFT R4 BY R3
    R4 = NOT R4
    R5 = DM(WF_NIB)
    R5 = R5 AND R4
    R1 = LSHIFT R1 BY R3
    R5 = R5 OR R1
    DM(WF_NIB) = R5
    JUMP wf_blk
wf_latch:                       # (labels are case-insensitive: a label wf_lat would be the .equ WF_LAT)
    R5 = DM(WF_NIB)
    R6 = -24
    F5 = FLOAT R5 BY R6         # L = number x 2^-24
    DM(WF_L) = F5
    # 2. block work (every 4th frame): overload test, start mute, 7-block window [I 1272db..12731d, 1258cd]
wf_blk:
    R0 = DM(WF_PH)
    R0 = R0 + 1
    R1 = 3
    R0 = R0 AND R1
    DM(WF_PH) = R0
    IF NE JUMP wf_aud
    R0 = DM(WF_BLKN)
    R0 = R0 + 1
    DM(WF_BLKN) = R0
    R0 = DM(WF_MUTE)
    COMP(R0, R13)
    IF GT JUMP wf_mut           # in the start mute: no test
    R0 = DM(WF_B0)              # first frame of the block: the overload byte
    R1 = 0xFF
    R0 = R0 AND R1
    COMP(R0, R1)
    IF NE JUMP wf_win           # 0.99905 < byte / 255: only 0xFF
    R2 = DM(HOLD)               # hold (word 01 bit 0): no test
    COMP(R2, R13)
    IF NE JUMP wf_win
    R2 = 1
    DM(WF_LAT) = R2
    R2 = DM(WF_NOVF)
    R2 = R2 + 1
    DM(WF_NOVF) = R2
    JUMP wf_win
wf_mut:
    R0 = R0 - 1
    DM(WF_MUTE) = R0
wf_win:
    R0 = DM(WF_WC)
    R1 = 6
    COMP(R0, R1)
    IF GE JUMP wf_pub
    R0 = R0 + 1
    DM(WF_WC) = R0
    JUMP wf_aud
wf_pub:                         # 7th block: bit 31 of the status word := latch; counter and latch cleared
    R2 = DM(WF_LAT)
    R3 = PASS R13
    COMP(R2, R13)
    IF EQ JUMP wf_pu
    R3 = 0x80000000
wf_pu:
    DM(WF_OVF) = R3
    DM(WF_LAT) = R13
    DM(WF_WC) = R13
    # 3. WFM audio [I 12bdd9]
wf_aud:
    R4 = DM(DEMOD)
    R5 = 4
    COMP(R4, R5)
    IF NE RTS
    R0 = DM(WF_B0)
    R1 = -0x100
    R0 = R0 AND R1
    R8 = -31
    F0 = FLOAT R0 BY R8         # slot 0 x 2^-31, low byte masked
    I1 = WF_TAB
    I2 = WF_ST
    LCNTR = 7, DO wf_s UNTIL LCE
    F4 = DM(I1, M1)             # gain (1.0 except on the first section of a filter)
    F0 = F0 * F4
    F4 = DM(I1, M1)             # k0
    F5 = DM(0, I2)              # s0
    F6 = DM(1, I2)              # s1
    F7 = F4 * F5
    F8 = F0 + F7
    F4 = DM(I1, M1)             # k1
    F7 = F4 * F6
    F8 = F8 + F7                # w
    F4 = DM(I1, M1)             # k2
    F7 = F4 * F5
    F9 = F8 + F7
    F4 = DM(I1, M1)             # k3
    F7 = F4 * F6
    F0 = F9 + F7                # y
    DM(0, I2) = F6
    DM(1, I2) = F8
wf_s:
    MODIFY(I2, 2)
    F0 = F0 + F0                # x 2
    R4 = 4                      # R4 was clobbered by the filter: the caller wants DEMOD
    RTS

# ---- status word bits ----------------------------------------------------------------------------
wfm_ovf:                        # -> R5 = bit 31 (ADC overload, ICOM latch) | 0x0C000000 in WFM (mode class 11 [I 126910]);
    R5 = DM(WF_OVF)             # preserves R4 (the status word being built)
    R6 = DM(DEMOD)
    R7 = 4
    COMP(R6, R7)
    IF NE RTS
    R7 = 0x0C000000
    R5 = R5 OR R7
    RTS

# ---- S-meter [I 12be01..12be60, 1249fa] -------------------------------------------------------
wfm_field:                      # -> R4 = field; clobbers R0..R3 R5..R7 F0..F7
    R0 = DM(CMDTAB + 0x27)      # word 27 byte 1 as a plain multiplier [I 12be36]
    R0 = LSHIFT R0 BY -8
    R1 = 0xFF
    R0 = R0 AND R1
    F0 = FLOAT R0
    F1 = DM(WF_L)
    F2 = 1.0e-7
    F1 = F1 + F2
    F0 = F0 * F1                # x b283c = 1.0: the step attenuator is not driven
    F2 = 1.0e-10
    F2 = F0 + F2                # always > 0
    R4 = LOGB F2                # log2 x = exponent + log2(1 + m), m = mantissa - 1
    R5 = MANT F2
    R5 = LSHIFT R5 BY -1
    R6 = -30
    F5 = FLOAT R5 BY R6
    F6 = 1.0
    F5 = F5 - F6                # m = 0 .. 1
    F6 = F6 - F5                # log2(1 + m) = m + m (1 - m) (0.420865 - 0.156386 m), error <= 0.0011 (0.033 field steps)
    F6 = F6 * F5
    F7 = -0.156386
    F7 = F7 * F5
    F2 = 0.420865
    F7 = F7 + F2
    F6 = F6 * F7
    F5 = F5 + F6
    F4 = FLOAT R4
    F4 = F4 + F5                # log2 x
    F6 = 31.21079               # 103.68 / log2(10) = 103.68 x log10(2)
    F4 = F4 * F6
    F6 = 363.575
    F4 = F4 + F6
    F6 = 0.0
    F4 = MAX(F4, F6)            # 12be5e: >= 0
    R4 = TRUNC F4               # 1249fa: TRUNC
    R5 = DM(CMDTAB)             # word 00 bit 7: minus 10, not below 0
    R6 = 0x80
    R5 = R5 AND R6
    R6 = PASS R13               # the caller's noise byte stays 0
    COMP(R5, R13)
    IF EQ RTS
    R5 = 10
    R4 = R4 - R5
    R4 = MAX(R4, R13)
    RTS
