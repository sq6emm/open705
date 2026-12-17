# src/iqout.inc: IQ stream to the main CPU (hook contract: head of dsp_rx.asm). Memory 0xB6000..0xB6FFF.
# Format, modes, discovery and the CPU-side receiver: CONTRACT_IQ.md (workspace iq). Summary:
#   word 7E 01 mm xx : mm = 0 off, 1 raw 48 kS/s, 2 decimated 12 kS/s (FIR, 4500 Hz pass band), 3 channel-filtered u at
#                      48 kS/s; FF = query (class-F reply FE 49 vm sc); xx = stream 0 DCX_FMT (SPORT6 B, default),
#                      1 DCX_LAN (SPORT6 A), 2 DCX_REC (SPORT7 B). Other values are ignored.
#   mode 0: the SPORT is disabled (SPCTL = 0), nothing is sent. Mode 1 / 3: one 48 kHz frame per frame, L = Q word,
#   R = I word, 24 bit left-justified, low byte = tag (L: sequence n, R: ~n bits 7..2 | TX << 1 | kind).
#   Mode 2: groups of four frames = 8 words: HDR (A5 seq16 00), INFO (5A vm ff 00), Q, I, 0, 0, 0, 0.
# Sources of the SPORT values: SPCTL6 / SPCTL7 at 0x4800 / 0x4801 and TXSP6A / TXSP6B / TXSP7B at 0x4860 / 0x4862 /
# 0x4866 [D HWR rev 1.1 appendix A, register list]; the control word is the one dsp_rx uses for SPORT2 B (0x030189F0:
# SPEN, SPTRAN, 32-bit slots, I2S) with BHD (bit 23, buffer hang disable: a write to a full transmit buffer
# overwrites instead of stalling the core) added; A channel: SPEN_A = bit 0 [D HWR A-84, model sharc_iop.c].
# Clock / frame / data routing of SPORT6 / 7 is board_init's (ICOM's SRU values, sharc.md 5) [I].
.equ IQ_CAP, 1                  # capability bit 2 of the extension query (1 once the stream exists)
.equ IQ_VERSION, 1
.equ IQ_SETTLE, 20              # mode 2: groups flagged SETTLING (the 81-tap window is full from group 20 on)

.equ IQRD, 0xB6000
.equ IQM, IQRD + 0              # mode 0..3
.equ IQS, IQRD + 1              # stream 0..2
.equ IQSEQ, IQRD + 2            # modes 1 / 3: frame counter; mode 2: group counter
.equ IQPH, IQRD + 3             # mode 2: frame of the group 0..3
.equ IQP, IQRD + 4              # mode 2: write position in the delay lines, counts down 80 .. 0
.equ IQQW, IQRD + 5             # mode 2: the Q word of the group, computed in frame 0, sent in frame 1
.equ IQSET, IQRD + 6            # mode 2: groups still flagged SETTLING
.equ IQPH3, IQRD + 7            # mode 3: own mixer phase (the receiver's NCO 1 is not stepped while muted)
.equ IQUR, IQRD + 8             # mode 3: temporaries
.equ IQZI, IQRD + 9
.equ IQSPC, IQRD + 10           # SPCTL address of the running stream
.equ IQTXA, IQRD + 11           # TXSP address of the running stream
.equ IQLC, IQRD + 12            # mode 3: the filter class (COEFP) the states IQ3SI / IQ3SQ belong to; a change clears them
.equ IQSTAB, IQRD + 0x40        # per stream: SPCTL address, TXSP address, SPCTL value
.equ IQBI, 0xB6200              # mode 2 delay line I: 162 words (every sample twice: position p and p + 81)
.equ IQBQ, 0xB6300              # mode 2 delay line Q
.equ IQQRP, IQRD + 13           # (25M) output queue: read pointer (address in IQQ; = IQQWP: empty)
.equ IQQWP, IQRD + 14           # (25M) output queue: write pointer (address)
.equ IQDROP, IQRD + 15          # (25M) words dropped: the queue was full
.equ IQQ, 0xB6080               # (25M) the output queue: a ring of 32 words at a 32-word boundary (address bit 5 clear: +1 then BCLR 5 wraps)
.equ IQMASK, 0xB60A0            # (25M) the running stream's DXS bits "buffer full" in its SPCTL (B: 0x18000000, A: 0xC0000000)
.equ IQ_PRE, 3                  # (25M) zero frames queued at every stream start: slack for frames handled back to back
.equ IQ3SI, 0xB6400             # mode 3 biquad states I / Q (8 words each, as BQS_I / BQS_Q)
.equ IQ3SQ, 0xB6408

.data IQRD
.zero 16
.data IQMASK
.word 0x18000000
.data IQSTAB
.word 0x4800, 0x4862, 0x038189F0    # 0 DCX_FMT = SPORT6 B (DAI_P10)
.word 0x4800, 0x4860, 0x028189F1    # 1 DCX_LAN = SPORT6 A (DAI_P05)
.word 0x4801, 0x4866, 0x038189F0    # 2 DCX_REC = SPORT7 B (DAI_P02)

iq_init:
    R1 = IQQ                    # (25M) the output queue empty
    DM(IQQRP) = R1
    DM(IQQWP) = R1
    RTS

# ---- command word 7E 01 mm xx --------------------------------------------------------------------
iq_cmd:                         # R3 = word, R6 = opcode; preserve R0, R2, R3, R6
    R4 = 0x7E
    COMP(R6, R4)
    IF NE RTS
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    R5 = 1
    COMP(R4, R5)
    IF NE RTS
    R4 = LSHIFT R3 BY -8
    R5 = 0xFF
    R4 = R4 AND R5              # mm
    COMP(R4, R5)
    IF EQ JUMP iqc_q
    R5 = 3
    COMP(R4, R5)
    IF GT RTS                   # not a mode: ignored
    R5 = 0xFF
    R7 = R3 AND R5              # xx
    R5 = 2
    COMP(R7, R5)
    IF GT RTS                   # not a stream: ignored
    R5 = DM(IQM)
    COMP(R5, R13)
    IF EQ JUMP iqc_n
    I4 = DM(IQSPC)
    DM(0, I4) = R13             # the running stream: SPCTL = 0 (SPORT off, buffers flushed)
iqc_n:
    R5 = IQQ                    # (25M) the queue of the old stream goes with it
    DM(IQQRP) = R5
    DM(IQQWP) = R5
    DM(IQM) = R4
    DM(IQS) = R7
    COMP(R4, R13)
    IF EQ RTS                   # mode 0: nothing is sent
    DM(IQSEQ) = R13
    DM(IQPH) = R13
    DM(IQP) = R13
    DM(IQPH3) = R13
    DM(IQQW) = R13
    R5 = IQ_SETTLE
    DM(IQSET) = R5
    I4 = IQBI                   # delay lines and mode 3 states cleared: 162 + 16 words
    I5 = IQBQ
    LCNTR = 162, DO iqc_z UNTIL LCE
    DM(I4, M1) = R13
iqc_z:
    DM(I5, M1) = R13
    I4 = IQ3SI
    I5 = IQ3SQ
    LCNTR = 8, DO iqc_y UNTIL LCE
    DM(I4, M1) = R13
iqc_y:
    DM(I5, M1) = R13
    R8 = R7 + R7                # stream table row = 3 x xx
    R8 = R8 + R7
    I4 = R8
    MODIFY(I4, IQSTAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R9 = DM(0, I4)
    MODIFY(I4, -(IQSTAB))
    MODIFY(I4, IQSTAB + 1)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R10 = DM(0, I4)
    MODIFY(I4, -(IQSTAB + 1))
    MODIFY(I4, IQSTAB + 2)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R11 = DM(0, I4)
    MODIFY(I4, -(IQSTAB + 2))
    DM(IQSPC) = R9
    DM(IQTXA) = R10
    I5 = R9
    DM(0, I5) = R11             # SPORT on: the first words come from the queue (25M), flushed by the next iq_tap / main loop
    R8 = 0x18000000             # (25M) DXS_B "full" for a B channel, DXS_A for an A channel (SPEN_A, bit 0, in the control word)
    R9 = 1
    R9 = R11 AND R9
    COMP(R9, R13)
    IF EQ JUMP iqc_m
    R8 = 0xC0000000
iqc_m:
    DM(IQMASK) = R8
    I4 = IQQ                    # (25M) IQ_PRE zero frames in the queue (the SPORT's own buffer was flushed by the enable write)
    LCNTR = 2 * IQ_PRE, DO iqc_p UNTIL LCE
iqc_p:
    DM(I4, M1) = R13
    R8 = IQQ
    DM(IQQRP) = R8
    R8 = IQQ + 2 * IQ_PRE
    DM(IQQWP) = R8
    RTS
iqc_q:                          # 7E 01 FF xx: class-F reply FE 49 vm sc (v = version, m = mode, s = stream, c = modes available)
    R4 = DM(IQM)
    R5 = LSHIFT R4 BY 8
    R7 = DM(IQS)
    R8 = LSHIFT R7 BY 4
    R5 = R5 OR R8
    R9 = 0xFE490007 | (IQ_VERSION << 12)
    R5 = R5 OR R9
    DM(LK_IDWORD) = R5          # answered like an identity reply (see ext_cmd in dsp_rx.asm)
    R4 = 3
    DM(LK_IDCNT) = R4
    RTS

# ---- every frame ---------------------------------------------------------------------------------
iq_tap:                         # DM(XI_RAW), DM(XQ_RAW) = this frame's receive words
    R0 = DM(IQM)
    COMP(R0, R13)
    IF EQ RTS                   # mode 0
    R1 = 2
    COMP(R0, R1)
    IF EQ JUMP iqt2
    R5 = DM(XI_RAW)             # modes 1 and 3: L = Q word, R = I word, low byte = tag
    R4 = DM(XQ_RAW)
    R1 = 3
    COMP(R0, R1)
    IF NE JUMP iqt1
    CALL iq_u                   # R4 = ui word, R5 = ur word
iqt1:
    R6 = DM(IQSEQ)
    R7 = 0xFFFFFF00
    R4 = R4 AND R7
    R5 = R5 AND R7
    R8 = 0xFF
    R9 = R6 AND R8
    R4 = R4 OR R9               # Q low byte = n
    R9 = NOT R6
    R8 = 0xFC
    R9 = R9 AND R8              # I low byte bits 7..2 = ~n
    R5 = R5 OR R9
    R9 = DM(TXF)                # bit 1: transmitting (tx_sample's answer of the previous frame)
    COMP(R9, R13)
    IF EQ JUMP iqt1a
    R9 = 2
    R5 = R5 OR R9
iqt1a:
    R0 = DM(IQM)                # bit 0: kind, 1 = u (mode 3)
    R1 = 3
    COMP(R0, R1)
    IF NE JUMP iqt1b
    R9 = 1
    R5 = R5 OR R9
iqt1b:
    R6 = R6 + 1
    DM(IQSEQ) = R6
    JUMP iq_put                 # (25M) L, R through the queue

iqt2:                           # mode 2: the newest sample into both delay lines (p counts down, written at p and p + 81)
    R2 = IQ_NTAP - 1
    R1 = DM(IQP)
    R1 = R1 - 1
    IF LT R1 = PASS R2
    DM(IQP) = R1
    I4 = R1
    R8 = -31
    R4 = DM(XQ_RAW)
    F4 = FLOAT R4 BY R8
    MODIFY(I4, IQBQ)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = F4
    MODIFY(I4, -(IQBQ))
    MODIFY(I4, IQBQ + IQ_NTAP)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = F4
    MODIFY(I4, -(IQBQ + IQ_NTAP))
    R4 = DM(XI_RAW)
    F4 = FLOAT R4 BY R8
    MODIFY(I4, IQBI)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = F4
    MODIFY(I4, -(IQBI))
    MODIFY(I4, IQBI + IQ_NTAP)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = F4
    MODIFY(I4, -(IQBI + IQ_NTAP))
    R2 = DM(IQPH)
    COMP(R2, R13)
    IF EQ JUMP iqs_c0
    R3 = 1
    COMP(R2, R3)
    IF EQ JUMP iqs_c1
    R4 = PASS R13               # frames 2, 3: zero words
    R5 = PASS R13
    JUMP iqs_out
iqs_c0:                         # frame 0: Q = FIR over the window ending at this frame; send HDR and INFO
    I1 = IQCOEF
    R1 = DM(IQP)
    R4 = IQBQ
    R4 = R4 + R1
    I2 = R4
    CALL iq_fir
    CALL iq_word
    DM(IQQW) = R4
    R6 = DM(IQSEQ)
    R7 = 0xFFFF
    R6 = R6 AND R7
    R6 = LSHIFT R6 BY 8
    R4 = 0xA5000000
    R4 = R4 OR R6               # HDR = A5 seq16 00
    R5 = 0x5A000000 | (IQ_VERSION << 20) | (2 << 16)
    R6 = DM(TXF)
    COMP(R6, R13)
    IF EQ JUMP iqs_c0a
    R6 = 0x100                  # flag bit 8: transmitting
    R5 = R5 OR R6
iqs_c0a:
    R7 = DM(IQSET)
    COMP(R7, R13)
    IF EQ JUMP iqs_out
    R7 = R7 - 1
    DM(IQSET) = R7
    R6 = 0x200                  # flag bit 9: filter settling after the start
    R5 = R5 OR R6
    JUMP iqs_out
iqs_c1:                         # frame 1: I = FIR over the same window (one sample further back); send Q and I
    I1 = IQCOEF
    R1 = DM(IQP)
    R4 = IQBI + 1
    R4 = R4 + R1
    I2 = R4
    CALL iq_fir
    CALL iq_word
    R5 = PASS R4
    R4 = DM(IQQW)
iqs_out:
    CALL iq_put                 # (25M) L, R through the queue (uses R1, R2, I4)
    R2 = DM(IQPH)
    R2 = R2 + 1
    R3 = 4
    COMP(R2, R3)
    IF LT JUMP iqs_s
    R2 = PASS R13
    R6 = DM(IQSEQ)
    R6 = R6 + 1
    DM(IQSEQ) = R6
iqs_s:
    DM(IQPH) = R2
    RTS

# ---- (25M) the output queue. Radio 2026-12-15 (25K, CPU 20261216v01f): every other frame of the stream was lost and the frame between
# was junk. sp4_isr handles all SPORT4 words waiting, so after a long main-loop pass two frames run back to back and iq_tap wrote 4 words
# into the 2-word transmit buffer; with BHD the 3rd and 4th overwrote the last entry ([L(n), R(n+1)] went out: the mode 1 tags), and the
# next frame found the buffer empty. As the speaker (SPK_Q) and DFX_TXIF (TQ): a 32-word ring, the buffer filled only while its DXS
# bits say "not full", from iq_tap and from the main loop (iq_flush beside spk_flush); IQ_PRE zero frames of slack at every start.
iq_put:                         # R4 = L, R5 = R into the queue, then into the buffer as far as it has room; uses R1, R2, I4
    R1 = DM(IQQRP)              # the usual case first: queue empty and room in the buffer -> straight in (as the speaker's)
    R2 = DM(IQQWP)
    COMP(R1, R2)
    IF NE JUMP iqp_q            # words wait: behind them
    I4 = DM(IQSPC)
    R1 = DM(0, I4)
    R2 = DM(IQMASK)
    R1 = R1 AND R2
    COMP(R1, R2)
    IF EQ JUMP iqp_q0           # full: both into the (empty) queue
    I4 = DM(IQTXA)
    DM(0, I4) = R4
    I4 = DM(IQSPC)
    R1 = DM(0, I4)
    R1 = R1 AND R2
    COMP(R1, R2)
    IF EQ JUMP iqp_r            # full now: R waits in the queue
    I4 = DM(IQTXA)
    DM(0, I4) = R5
    RTS
iqp_r:                          # R waits: the queue was empty
    R1 = DM(IQQRP)
    R2 = PASS R1
    I4 = R2
    DM(0, I4) = R5
    R2 = R2 + 1
    R2 = BCLR R2 BY 5
    DM(IQQWP) = R2
    RTS
iqp_q0:                         # both wait: the queue was empty
    R1 = DM(IQQRP)
    R2 = PASS R1
iqp_q:                          # R1 = read, R2 = write pointer: L and R appended (a full ring drops the pair), then the flush
    I4 = R2
    DM(0, I4) = R4
    R2 = R2 + 1
    R2 = BCLR R2 BY 5
    COMP(R2, R1)
    IF EQ JUMP iqp_drop
    I4 = R2
    DM(0, I4) = R5
    R2 = R2 + 1
    R2 = BCLR R2 BY 5
    COMP(R2, R1)
    IF EQ JUMP iqp_drop
    DM(IQQWP) = R2
    JUMP iq_flush
iqp_drop:                       # (the write pointer stays: the words written past it are not in the queue)
    R1 = DM(IQDROP)
    R2 = 2
    R1 = R1 + R2
    DM(IQDROP) = R1
    RTS

iq_flush:                       # queue -> the running stream's transmit buffer while it is not full; uses R1, R2, I4
    R1 = DM(IQQRP)
    R2 = DM(IQQWP)
    COMP(R1, R2)
    IF EQ RTS
iqf_l:
    I4 = DM(IQSPC)
    R2 = DM(0, I4)              # SPCTL6 / 7 with its DXS status bits
    R1 = DM(IQMASK)
    R2 = R2 AND R1
    COMP(R2, R1)
    IF EQ RTS                   # full: the next call
    R1 = DM(IQQRP)
    I4 = R1
    R2 = DM(0, I4)
    I4 = DM(IQTXA)
    DM(0, I4) = R2
    R1 = R1 + 1
    R1 = BCLR R1 BY 5
    DM(IQQRP) = R1
    R2 = DM(IQQWP)
    COMP(R1, R2)
    IF NE JUMP iqf_l
    RTS

iq_bq4:                         # (25M) bq4 of dsp_rx.asm in bq3's form (parallel moves: 11 instructions a section instead of 19, the same
    M4 = -1                     # operations in the same order): F0 through 4 biquads, I1 -> b0 b1 b2 a1 a2, I2 -> s1 s2; uses F4..F9, M4
    LCNTR = 4, DO iqbe UNTIL LCE
    F4 = DM(I1, M1)                         # b0
    F5 = F4 * F0, F6 = DM(I2, M1)           # b0 x; s1 (I2 -> s2)
    F7 = F5 + F6, F4 = DM(I1, M1)           # y = b0 x + s1; b1
    F5 = F4 * F0, F6 = DM(I2, M4)           # b1 x; s2 (I2 -> s1)
    F5 = F5 + F6, F4 = DM(I1, M1)           # b1 x + s2; b2
    F8 = F4 * F0, F4 = DM(I1, M1)           # b2 x; a1
    F9 = F4 * F7, F4 = DM(I1, M1)           # a1 y; a2
    F5 = F5 - F9                            # s1 = b1 x + s2 - a1 y
    F9 = F4 * F7, DM(I2, M1) = F5           # a2 y; s1 stored (I2 -> s2)
    F8 = F8 - F9                            # s2 = b2 x - a2 y
iqbe:
    F0 = PASS F7, DM(I2, M1) = F8           # the next section's input; s2 stored (I2 -> the next s1)
    RTS

iq_fir:                         # F8 = sum of IQ_NTAP products: I1 -> coefficients, I2 -> samples (newest first)
    F8 = PASS F13               # (25M) 2 instructions a tap (multiply of tap k with the add of tap k - 1 and the next load): the same
    F12 = PASS F13              # products added in the same order as the 4-instruction loop before; -157 instructions a call (the queue's cost)
    F0 = DM(I1, M1)
    F4 = DM(I2, M1)
    LCNTR = IQ_NTAP - 1, DO iqfe UNTIL LCE
    F12 = F0 * F4, F8 = F8 + F12, F0 = DM(I1, M1)
iqfe:
    F4 = DM(I2, M1)
    F12 = F0 * F4, F8 = F8 + F12
    F8 = F8 + F12
    RTS

iq_word:                        # F8 (full scale = 1.0) -> R4 = 32-bit word, clipped just below full scale
    F4 = 0.9999999
    F8 = CLIP F8 BY F4
    R7 = 31
    R4 = FIX F8 BY R7
    RTS

iq_u:                           # mode 3: u = low pass (class of the receiver, DM(COEFP)) of x exp(-j phase), own copies of the
    R8 = -31                    # mixer phase and the filter states; the receiver's step DM(ST1) and class are used. -> R4 = ui, R5 = ur
    R0 = DM(XI_RAW)
    F0 = FLOAT R0 BY R8
    R1 = DM(XQ_RAW)
    F1 = FLOAT R1 BY R8
    R10 = DM(IQPH3)
    CALL nco
    R9 = DM(ST1)
    R10 = R10 + R9
    DM(IQPH3) = R10
    F2 = F0 * F11
    F3 = F1 * F12
    F2 = F2 + F3                # zr = xi cos + xq sin
    F3 = F1 * F11
    F4 = F0 * F12
    F3 = F3 - F4                # zi = xq cos - xi sin
    DM(IQZI) = F3
    R4 = DM(COEFP)              # another filter class: start it from rest (as s_run of dsp_rx.asm does)
    R5 = DM(IQLC)
    COMP(R4, R5)
    IF EQ JUMP iqu_1
    DM(IQLC) = R4
    I4 = IQ3SI
    LCNTR = 8, DO iqu_c UNTIL LCE
    DM(I4, M1) = R13
iqu_c:
    DM(I4, M1) = R13
iqu_1:
    F0 = PASS F2
    I1 = DM(COEFP)
    I2 = IQ3SI
    CALL iq_bq4
    DM(IQUR) = F0
    F0 = DM(IQZI)
    I1 = DM(COEFP)
    I2 = IQ3SQ
    CALL iq_bq4
    F1 = PASS F0                # ui
    F0 = DM(IQUR)               # ur
    F4 = 0.9999999
    F0 = CLIP F0 BY F4
    F1 = CLIP F1 BY F4
    R8 = 31
    R5 = FIX F0 BY R8
    R4 = FIX F1 BY R8
    RTS
