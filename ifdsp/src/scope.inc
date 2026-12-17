# src/scope.inc: panorama frames for the CPU (docs/UI_DESIGN.md section 4), 2026-12-09. RECEIVE side only, no pin, no SPORT.
#   command 6C rr ss aa: rr rate 0 off / 1 10 / 2 20 / 3 30 frames a second, ss span 0..3 = 48 / 24 / 12 / 6 kHz (decimation 1 / 2 /
#   4 / 8 by block averaging of the complex baseband), aa average 0..8 (exponential power average over aa frames; 0 / 1 = none).
#   frame (reply class C, sent unsolicited when ready and the link idle, HSK0 high for the whole frame): `Cs qq 3C ff`
#   (s span, qq sequence, 60 words, ff bit 0 ADC overload, bit 1 averaging), then 60 words of 4 bins, MSB first = lower frequency.
#   bin = (dBFS + 160) x 2 clipped to 0..255, bin 120 = the dial (DC of the complex baseband); 240 bins = max-hold groups of the
#   1024-point FFT (Blackman-Harris 4-term window; a full-scale complex tone = 0 dBFS).
# Work split (the main loop is polled, a 48 kHz frame has 5120 cycles): sc_tap (every sample, ~25 instructions while capturing)
# fills the capture buffer; sc_work (main loop, idle path, one slice of ~300..700 instructions per call) does window, FFT stages
# (16 butterflies a slice), power / average, the 240 bins, then the frame. Memory 0xB8000..0xB9FFF (tables: rx_tables.inc).
.equ SC, 0xB8000
.equ SC_RATE, SC + 0
.equ SC_SPAN, SC + 1
.equ SC_AVG, SC + 2
.equ SC_ST, SC + 3              # 0 off, 1 capture, 2 window, 3 FFT, 4 power, 5 bins, 6 send, 7 wait for the next frame time,
                                # 8 frame on the link
.equ SC_N, SC + 4
.equ SC_DC, SC + 5
.equ SC_AI, SC + 6
.equ SC_AQ, SC + 7
.equ SC_TIM, SC + 8
.equ SC_SEQ, SC + 9
.equ SC_S, SC + 10
.equ SC_B, SC + 11
.equ SC_FIRST, SC + 12
.equ SC_INT, SC + 13
.equ SC_D, SC + 14
.equ SC_AINV, SC + 15           # 1 / average (float)
.equ SC_DINV, SC + 16           # 1 / decimation (float)
.equ SC_NFR, SC + 17            # frames sent
.equ SC_BINS, SC_CAP + 4       # (21C) the 240 bin bytes go straight into the frame block (after the 4 header bytes). Until 21B
                                # they were at SC + 0x20..0x10F, overlapping the group table SC_GRP (0xB8100..): from the
                                # second frame on the first 16 output bins used corrupted group bounds (radio: left-edge spikes)
.equ SC_CAP, 0xB8200            # 1024 complex samples (re, im); also the 244-byte transmit block of a frame
# SC_BUF 0xB8A00: FFT work buffer (re, im interleaved; rx_tables.inc)
.equ SC_POW, 0xB9200            # 1024 powers (averaged)
.equ SC_MARK, 0x80              # LK_BN while a frame is on the link
# (22) the wide scope (span codes 4..8, docs/WIDE_SCOPE.md 4-5): the same steps on a 2048-point FFT of the FPGA scope link
.equ SC_WIDE, SC + 18           # 1: span 4..8
.equ SC_NF, SC + 19             # FFT size 1024 / 2048
.equ SC_LOG, SC + 20            # 10 / 11
.equ SC_MASK, SC + 21
.equ SC_PRING, SC + 22          # capture / ring base
.equ SC_PBUF, SC + 23
.equ SC_PPOW, SC + 24
.equ SC_PWIN, SC + 25
.equ SC_PCOS, SC + 26
.equ SC_PBR, SC + 27
.equ SC_PGRP, SC + 28
.equ SC_C2, SC + 29             # float
.equ SC_PEQ, SC + 30            # equalisation row (wide) or 0
.equ SC_RST, SC + 31            # ring index of the first sample of the FFT
.equ SC_RW, SC + 32             # ring write index
.equ SC_RCNT, SC + 33           # samples written since the last trigger / gap
.equ SC_LR3, SC + 34            # SPORT3 A: 1 = the L word is held
.equ SC_L3, SC + 35
.equ SC_B1, SC + 36             # SPORT4 B slot 1 (R) of this frame (wfm.inc wfm_rxb)
.equ SC_DRN, SC + 37            # 1: drain SPORT3 A first (entry to the wide mode)
.equ SC_NTRG, SC + 38           # triggers seen (wide)
.equ SC_TXW, SC + 40            # (23a) 1: a wide span (4..8) shows the TRANSMIT monitor: the narrow 1024-point path on the 48 kHz transmit
                                #   output, its bins placed on the wide axis (TW_GRP); 0: as set by sc_cmd (was SC_PSIN of 22C..24B)
.equ SC_FR, SC + 39             # (23a) 1: tx.inc queued a transmit frame since sc_work last ran a slice while transmitting
.equ SC_ANN, SC + 42            # (23C) 1: the frame is announced (HSK0 high, SPIB still RECEIVING) until the CPU reads (FFFFFFFF)
.equ SC_TXF, SC + 46            # (23Y) 1: this capture took samples of the transmit output (frame flag bit 3)
.equ SC_ANT0, SC + 43           # (23C) EMUCLK of the announcement
.equ SC_NRD, SC + 45            # (24C) SPORT3 A words this call may still read (sct_w): bounded, so a SPORT3 A that never runs empty
                                # (radio 2026-12-10, 24B, span 4: link and audio wedged until a reboot) cannot hold the core in sample
.equ SC_NCOL, SC + 44           # (23C) command words taken during an announcement (each would have been lost by 22A..23B)
.equ SC_WK, SC + 41             # (22C) 1 while a frame is being computed (states 2..6): sc_work's one-word test
.equ WR_RING, 0xE0000           # 2048 complex (block 3; tables at 0xE2800.., rx_tables.inc)
# WR_BUF 0xE1000: the wide FFT work buffer (re, im interleaved; rx_tables.inc)
.equ WR_POW, 0xE2000
.equ SPCTL3, 0x401
.equ RXSP3A, 0x465
.data SC
.zero 0x30

sc_cmd:                         # x_cmd hook: R3 = word, R6 = opcode; keeps R0, R2, R3, R6
    R4 = 0x6C
    COMP(R6, R4)
    IF NE RTS
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    R7 = 3
    R4 = MIN(R4, R7)
    DM(SC_RATE) = R4
    R7 = LSHIFT R3 BY -8
    R7 = R7 AND R5
    R8 = 8                      # (22) 4..8: the wide scope of the FPGA (OWN15)
    R7 = MIN(R7, R8)
    DM(SC_SPAN) = R7
    R8 = R3 AND R5
    R9 = 8
    R8 = MIN(R8, R9)
    DM(SC_AVG) = R8
    DM(SC_TXW) = R13            # (23a) sc_tap decides anew (a 6C while the transmit monitor shows on a wide span)
    CALL sc_mode                # (22) FFT size, buffers, tables of narrow (0..3) or wide (4..8); keeps R4, R5, R7, R8
    R9 = 4
    R9 = MIN(R7, R9)
    R10 = 3
    R9 = MIN(R9, R10)           # narrow decimation only (span 0..3)
    R10 = 1                     # decimation 2^span, its reciprocal
    R9 = LSHIFT R10 BY R9
    DM(SC_D) = R9
    F10 = FLOAT R9
    F11 = RECIPS F10
    F12 = 2.0
    F7 = F10 * F11
    F7 = F12 - F7
    F11 = F11 * F7
    F7 = F10 * F11
    F7 = F12 - F7
    F11 = F11 * F7
    DM(SC_DINV) = F11
    R9 = 1                      # 1 / max(avg, 1)
    R9 = MAX(R8, R9)
    F10 = FLOAT R9
    F11 = RECIPS F10
    F7 = F10 * F11
    F7 = F12 - F7
    F11 = F11 * F7
    F7 = F10 * F11
    F7 = F12 - F7
    F11 = F11 * F7
    DM(SC_AINV) = F11
    R9 = 4800                   # frame interval in 48 kHz frames: 10 / 20 / 30 per s
    R10 = 2
    COMP(R4, R10)
    IF LT JUMP scc1
    R9 = 2400
    IF EQ JUMP scc1
    R9 = 1600
scc1:
    DM(SC_INT) = R9
    DM(SC_TIM) = R9             # the first frame starts at once
    DM(SC_N) = R13
    DM(SC_DC) = R13
    DM(SC_AI) = R13
    DM(SC_AQ) = R13
    R9 = 1
    DM(SC_FIRST) = R9
    R9 = 7                      # wait (the next sample starts the capture)
    COMP(R4, R13)
    IF EQ R9 = PASS R13         # rate 0: off
    R10 = DM(SC_ST)             # a frame on the link keeps going (lp_tx ends it); its state stays 8 until then (sc_idle)
    R11 = 8
    COMP(R10, R11)
    IF EQ RTS
    DM(SC_ST) = R9
    DM(SC_WK) = R13             # (22C) a frame being computed is dropped
    RTS

sc_mode:                        # R7 = span: the parameters of the narrow (1024, DFR_RXIF) or wide (2048, scope link) path
    R9 = 4
    COMP(R7, R9)
    IF GE JUMP scm_w
    DM(SC_WIDE) = R13
    R9 = 1024
    DM(SC_NF) = R9
    R9 = 10
    DM(SC_LOG) = R9
    R9 = 1023
    DM(SC_MASK) = R9
    R9 = SC_CAP
    DM(SC_PRING) = R9
    R9 = SC_BUF
    DM(SC_PBUF) = R9
    R9 = SC_POW
    DM(SC_PPOW) = R9
    R9 = SC_WIN
    DM(SC_PWIN) = R9
    R9 = SC_COS
    DM(SC_PCOS) = R9
    R9 = SC_BR
    DM(SC_PBR) = R9
    R9 = SC_GRP
    DM(SC_PGRP) = R9
    F9 = 217.3963
    DM(SC_C2) = F9
    DM(SC_PEQ) = R13
    DM(SC_RST) = R13
    RTS
scm_w:
    R9 = 1
    DM(SC_WIDE) = R9
    DM(SC_DRN) = R9
    DM(SC_LR3) = R13
    DM(SC_RW) = R13
    DM(SC_RCNT) = R13
    R9 = 2048
    DM(SC_NF) = R9
    R9 = 11
    DM(SC_LOG) = R9
    R9 = 2047
    DM(SC_MASK) = R9
    R9 = WR_RING
    DM(SC_PRING) = R9
    R9 = WR_BUF
    DM(SC_PBUF) = R9
    R9 = WR_POW
    DM(SC_PPOW) = R9
    R9 = WR_WIN
    DM(SC_PWIN) = R9
    R9 = WR_COS
    DM(SC_PCOS) = R9
    R9 = WR_BR
    DM(SC_PBR) = R9
    R9 = R7                     # (23a) the group table of the code: WR_GRPS + 241 (span - 4) (the bins over the usable span)
    R10 = 4
    R9 = R9 - R10
    R10 = LSHIFT R9 BY 8        # x 256 - x 16 + x 1 = x 241
    R11 = LSHIFT R9 BY 4
    R10 = R10 - R11
    R10 = R10 + R9
    R11 = WR_GRPS
    R10 = R10 + R11
    DM(SC_PGRP) = R10
    F9 = 205.3551               # C2 of the 2048-point window (src/gen_rx_tables.py WR_C2X1000)
    DM(SC_C2) = F9
    R9 = R7                     # equalisation row of the span: WR_EQ + 240 (span - 4)
    R10 = 4
    R9 = R9 - R10
    R10 = LSHIFT R9 BY 8        # x 256 - x 16 = x 240
    R11 = LSHIFT R9 BY 4
    R10 = R10 - R11
    R11 = WR_EQ
    R10 = R10 + R11
    DM(SC_PEQ) = R10
    RTS

sc_txmon:                       # (23a) R7 = 1: the transmit monitor on the wide span SC_SPAN; 0: back to the wide receive path. Not while a
    R6 = DM(SC_ST)              # frame is announced (6) or on the link (8): the next sample tries again. Uses R4..R11.
    R5 = 6
    COMP(R6, R5)
    IF EQ RTS
    R5 = 8
    COMP(R6, R5)
    IF EQ RTS
    DM(SC_TXW) = R7
    COMP(R7, R13)
    IF EQ JUMP stx_rx
    R7 = 0                      # the narrow parameters (1024 points, SC_ tables), then the wide axis of the code and no decimation
    CALL sc_mode
    R9 = DM(SC_SPAN)
    R10 = 4
    R9 = R9 - R10
    R10 = LSHIFT R9 BY 8
    R11 = LSHIFT R9 BY 4
    R10 = R10 - R11
    R10 = R10 + R9
    R11 = TW_GRP
    R10 = R10 + R11
    DM(SC_PGRP) = R10
    R9 = 1
    DM(SC_D) = R9
    F9 = 1.0
    DM(SC_DINV) = F9
    JUMP stx_rs
stx_rx:
    R7 = DM(SC_SPAN)
    CALL sc_mode                # the wide receive path of the code (SC_WIDE = 1, drain SPORT3 A first)
    R9 = 8                      # (sc_cmd's narrow decimation for a code >= 4: 2^3; unused by the wide path)
    DM(SC_D) = R9
    F9 = 0.125
    DM(SC_DINV) = F9
stx_rs:                         # the frame starts anew: no half capture, the average from the next frame
    DM(SC_TXF) = R13
    DM(SC_N) = R13
    DM(SC_DC) = R13
    DM(SC_AI) = R13
    DM(SC_AQ) = R13
    DM(SC_WK) = R13
    R9 = 1
    DM(SC_FIRST) = R9
    R9 = DM(SC_INT)
    DM(SC_TIM) = R9
    R9 = 7
    R10 = DM(SC_RATE)
    COMP(R10, R13)
    IF EQ R9 = PASS R13
    DM(SC_ST) = R9
    RTS

sc_tap:                         # every received sample (sample, first): XI_RAW / XQ_RAW
    R4 = DM(SC_ST)
    COMP(R4, R13)
    IF EQ RTS
    R5 = TX_ENABLE              # (23a) a wide span while transmitting: the transmit monitor on the wide axis (owner: the transmitted
    COMP(R5, R13)               # signal at every span). sc_txmon switches between the wide receive path and it
    IF EQ JUMP sct0
    R5 = DM(SC_SPAN)
    R6 = 4
    COMP(R5, R6)
    IF LT JUMP sct0
    R5 = DM(TXST)
    R6 = 2
    R7 = 0
    R8 = 1
    COMP(R5, R6)
    IF EQ R7 = PASS R8
    R6 = DM(SC_TXW)
    COMP(R6, R7)
    IF EQ JUMP sct0
    CALL sc_txmon
    R4 = DM(SC_ST)
    COMP(R4, R13)
    IF EQ RTS
sct0:
    R5 = DM(SC_WIDE)
    COMP(R5, R13)
    IF NE JUMP sct_w
    R5 = DM(SC_TIM)
    R5 = R5 + 1
    DM(SC_TIM) = R5
    R6 = 7
    COMP(R4, R6)
    IF NE JUMP sct1
    R6 = DM(SC_INT)
    COMP(R5, R6)
    IF LT RTS
    DM(SC_TIM) = R13            # the frame time starts with the capture
    DM(SC_TXF) = R13            # (23Y) receiver input until sc_tap sees a transmission
    R4 = 1
    DM(SC_ST) = R4
sct1:
    R6 = 1
    COMP(R4, R6)
    IF NE RTS
    R6 = TX_ENABLE              # (23Y) transmitting (transmit images only: dsp_rx never clears the transmit block): this program's
    COMP(R6, R13)               # transmit output z (tx.inc tz_nc), the same axis (bin 120 = the carrier)
    IF EQ JUMP sct_rx
    R5 = DM(TXST)
    R6 = 2
    COMP(R5, R6)
    IF EQ JUMP sct_tx
sct_rx:
    R8 = -31
    R7 = 0xFFFFFF00
    R5 = DM(XI_RAW)
    R5 = R5 AND R7
    F5 = FLOAT R5 BY R8
    R6 = DM(XQ_RAW)
    R6 = R6 AND R7
    F6 = FLOAT R6 BY R8
sct_ac:
    F7 = DM(SC_AI)
    F7 = F7 + F5
    DM(SC_AI) = F7
    F8 = DM(SC_AQ)
    F8 = F8 + F6
    DM(SC_AQ) = F8
    R9 = DM(SC_DC)
    R9 = R9 + 1
    R10 = DM(SC_D)
    COMP(R9, R10)
    IF GE JUMP sct2
    DM(SC_DC) = R9
    RTS
sct2:
    DM(SC_DC) = R13
    F10 = DM(SC_DINV)
    F7 = F7 * F10
    F8 = F8 * F10
    DM(SC_AI) = R13
    DM(SC_AQ) = R13
    R9 = DM(SC_N)
    R10 = R9 + R9
    R11 = SC_CAP
    R10 = R10 + R11
    I4 = R10
    DM(0, I4) = F7              # re = I
    DM(1, I4) = F8              # im = Q
    R9 = R9 + 1
    DM(SC_N) = R9
    R10 = 1024
    COMP(R9, R10)
    IF LT RTS
    DM(SC_B) = R13
    R4 = 2
    DM(SC_ST) = R4
    DM(SC_WK) = M1              # (22C) a frame to compute
    RTS
sct_tx:                         # (23Y) the transmit monitor, 30.1 dB down (x 1/32): the SSB PEP ceiling |z| 0.2645 (-11.5 dBFS) shows at
    F7 = 0.03125                # -41.6 dBFS = bin 237 (the bins clip at 255 = -32.5 dBFS: without it every voice peak would be flat-topped);
    F5 = DM(TXZI)               # flag bit 3 of this frame, count (E0000066)
    F5 = F5 * F7
    F6 = DM(TXZQ)
    F6 = F6 * F7
    R9 = 1
    DM(SC_TXF) = R9
    R9 = DM(TXSCN)
    R9 = R9 + 1
    DM(TXSCN) = R9
    JUMP sct_ac

sct_w:                          # (22) wide: every frame (R slot): SPORT3 A L / R + SPORT4 B R (SC_B1) = two complex samples
    R5 = DM(SC_TIM)
    R5 = R5 + 1
    DM(SC_TIM) = R5
    R14 = 0xC0000000            # SPCTL3 receive status (A)
    R5 = DM(SC_DRN)
    COMP(R5, R13)
    IF EQ JUMP stw_go
    DM(SC_DRN) = R13            # entry: drop what waits (unknown slot order), from the next frame on L, R in step with SPORT4
    R12 = 16                    # (24C) at most 16 words: a SPORT that never runs empty must not hold the core here
stw0:
    R5 = DM(SPCTL3)
    R5 = R5 AND R14
    IF EQ RTS
    R5 = DM(RXSP3A)
    R12 = R12 - 1
    IF EQ RTS
    JUMP stw0
stw_go:                         # (22C) the state of the call in registers (22A kept it in memory word by word): R15 = 1 while the
    R15 = DM(SC_LR3)            # L word of a pair is held (R6); R0 = 0x7FFFFF, R1 = ST - 2, R2 = -23, R3 = WR_RING, R4 = 2047
    R6 = DM(SC_L3)
    R0 = 0x7FFFFF
    R1 = DM(SC_ST)
    R10 = 2
    R1 = R1 - R10
    R2 = -23
    R3 = WR_RING
    R4 = 2047
    R12 = 6                     # (24C) at most 6 words a call (2 a frame normally): never an endless loop in sample
    DM(SC_NRD) = R12
stw1:
    R5 = DM(SPCTL3)             # read only what waits (an empty buffer would hold the core)
    R5 = R5 AND R14
    IF EQ JUMP stw9
    R12 = DM(SC_NRD)
    R12 = R12 - 1
    IF LT JUMP stw9
    DM(SC_NRD) = R12
    R5 = DM(RXSP3A)
    R15 = PASS R15
    IF NE JUMP stw2
    R6 = PASS R5
    R15 = 1
    JUMP stw1
stw9:
    DM(SC_LR3) = R15
    DM(SC_L3) = R6
    RTS
stw2:
    R15 = PASS R13              # R6 = SP3A L, R5 = SP3A R, R7 = SP4B R  [docs/WIDE_SCOPE.md 5; model/ic705model.py sc_unpack]
    R7 = DM(SC_B1)
    R8 = ASHIFT R6 BY -8        # x0 = Q0
    R9 = ASHIFT R5 BY -8        # y0 = I0
    CALL stw_q
    R8 = ASHIFT R7 BY -8        # x1 = Q1
    R9 = 0xFF                   # y1 = L[7:0] R[7:0] B[7:0]
    R10 = R6 AND R9
    R10 = LSHIFT R10 BY 16
    R11 = R5 AND R9
    R11 = LSHIFT R11 BY 8
    R10 = R10 OR R11
    R11 = R7 AND R9
    R10 = R10 OR R11
    R10 = LSHIFT R10 BY 8
    R9 = ASHIFT R10 BY -8
    CALL stw_q
    JUMP stw1

stw_q:                          # R8 = x = Q, R9 = y = I (signed 24 bit): trigger / filler / sample into the ring (keeps R0..R7, R14,
    R10 = ASHIFT R8 BY -31      # R15). (22C) One test for both special values: x XOR sign(x) = 0x7FFFFF <=> x = 0x7FFFFF or -0x800000
    R10 = R10 XOR R8
    COMP(R10, R0)
    IF EQ JUMP stq_s
stq_w:
    R1 = PASS R1                # ST = 2: no write while the window step reads the ring
    IF EQ JUMP stq_z
    R10 = DM(SC_RW)
    R11 = R10 + R10
    R11 = R11 + R3
    I4 = R11
    F11 = FLOAT R9 BY R2
    F9 = FLOAT R8 BY R2, DM(I4, M1) = F11       # re = I
    R10 = R10 + 1, DM(I4, M1) = F9              # im = Q
    R10 = R10 AND R4
    DM(SC_RW) = R10
    R10 = DM(SC_RCNT)
    R10 = R10 + 1
    DM(SC_RCNT) = R10
    RTS
stq_z:
    DM(SC_RCNT) = R13
    RTS
stq_s:                          # x = 0x7FFFFF or -0x800000
    COMP(R8, R9)
    IF NE JUMP stq_w            # y differs: an ordinary sample
    R8 = PASS R8
    IF LT RTS                   # filler (-0x800000, -0x800000)
    CALL stp_trg                # trigger (0x7FFFFF, 0x7FFFFF)
    R1 = DM(SC_ST)              # it may have started the window step
    R10 = 2
    R1 = R1 - R10
    RTS
stp_trg:                        # the 2048 samples before it are a burst: take it when the rate allows and nothing is busy
    R10 = DM(SC_NTRG)
    R10 = R10 + 1
    DM(SC_NTRG) = R10
    R10 = DM(SC_RCNT)
    DM(SC_RCNT) = R13
    R11 = 2048
    COMP(R10, R11)
    IF LT RTS
    R10 = DM(SC_ST)
    R11 = 7
    COMP(R10, R11)
    IF NE RTS
    R10 = DM(SC_TIM)            # rate: 30 triggers a second; accept when TIM >= INT - 400, then TIM -= INT (10 / 20 / 30 per s)
    R11 = DM(SC_INT)
    R12 = 400
    R12 = R11 - R12
    COMP(R10, R12)
    IF LT RTS
    R10 = R10 - R11
    R10 = MAX(R10, R13)
    DM(SC_TIM) = R10
    R10 = DM(SC_RW)             # the oldest of the 2048 = the next write position
    DM(SC_RST) = R10
    DM(SC_B) = R13
    R10 = 2
    DM(SC_ST) = R10
    DM(SC_TXF) = R13            # (23a) a receive burst: flag bit 3 clear (a transmit monitor frame before it left it set)
    DM(SC_WK) = M1              # (22C) a frame to compute
    RTS

sc_worktx:                      # (23a) main loop, work path (dsp_rx.asm m_work): sc_work only while transmitting (receive: as before, idle
    R0 = TX_ENABLE              # path only)
    COMP(R0, R13)
    IF EQ RTS
    R0 = DM(TXST)
    R1 = 2
    COMP(R0, R1)
    IF NE RTS
    R0 = 5                      # (25G) PHASE 5: the slice; then SPORT2 A refilled, PHASE 6 (timer / beats) and the frame pass length (tx.inc)
    DM(PHASE) = R0
    CALL sc_work
    CALL tq_flush
    CALL spk_flush              # (25K) SPORT2 B too (FS_BOTH: src/tx.inc SPK_PRE)
    CALL iq_flush               # (25M) the IQ stream's queue
    R0 = 6
    DM(PHASE) = R0
    JUMP bz_watch
sc_work:                        # main loop (idle path): one slice of the frame work
    R0 = DM(SC_WK)              # (22C) one test while there is nothing to compute (states 0 / 1 / 7 / 8)
    R0 = PASS R0
    IF EQ RTS
    R0 = TX_ENABLE              # (23a) transmitting: at most ONE slice per transmit frame, right after the frame was queued (tx.inc tz_w
    COMP(R0, R13)               # sets SC_FR) - the slice never sits between a frame's arrival and its DFX_TXIF words, and never two in a
    IF EQ JUMP sw_go            # row (radio v22: a broadband floor at -42 dBc with the transmit panorama on; E0000067 watches the slack)
    R0 = DM(TXST)
    R1 = 2
    COMP(R0, R1)
    IF NE JUMP sw_go
    R0 = DM(SC_FR)
    COMP(R0, R13)
    IF EQ RTS
    DM(SC_FR) = R13
sw_go:
    R0 = DM(SC_ST)
    R1 = 2
    COMP(R0, R1)
    IF EQ JUMP sw_win
    R1 = 3
    COMP(R0, R1)
    IF EQ JUMP sw_fft
    R1 = 4
    COMP(R0, R1)
    IF EQ JUMP sw_pow
    R1 = 5
    COMP(R0, R1)
    IF EQ JUMP sw_bin
    R1 = 6
    COMP(R0, R1)
    IF EQ JUMP sw_send
    RTS

# (24C) The 22A / 22B steps: the 22C fast version (src/scope_fft22c.inc) gave all bins 0xFF on the radio.
sw_win:                         # 32 points: BUF[bitrev(k)] = RING[(RST + k) & MASK] x WIN[k]
    R2 = DM(SC_B)
    R3 = 32
    R12 = DM(SC_MASK)
    R14 = DM(SC_RST)
sww1:
    R4 = R2 + R14
    R4 = R4 AND R12
    R4 = R4 + R4
    R5 = DM(SC_PRING)
    R5 = R5 + R4
    I1 = R5
    R5 = DM(SC_PWIN)
    R5 = R5 + R2
    I2 = R5
    F6 = DM(0, I2)
    F7 = DM(0, I1)
    F8 = DM(1, I1)
    F7 = F7 * F6
    F8 = F8 * F6
    R5 = DM(SC_PBR)
    R5 = R5 + R2
    I2 = R5
    R9 = DM(0, I2)              # 2 x bitrev(k)
    R5 = DM(SC_PBUF)
    R9 = R9 + R5
    I4 = R9
    DM(0, I4) = F7
    DM(1, I4) = F8
    R2 = R2 + 1
    R3 = R3 - 1
    IF NE JUMP sww1
    DM(SC_B) = R2
    R3 = DM(SC_NF)
    COMP(R2, R3)
    IF LT RTS
    DM(SC_B) = R13
    DM(SC_S) = R13
    R4 = 3
    DM(SC_ST) = R4
    RTS

sw_fft:                         # 16 butterflies of stage s (radix 2, decimation in time, data in bit-reversed order)
    R10 = DM(SC_S)              # s
    R11 = 1
    R11 = LSHIFT R11 BY R10     # half = 2^s
    R12 = R11 - 1               # mask
    R14 = DM(SC_LOG)
    R14 = R14 - 1
    R14 = R14 - R10             # twiddle shift LOG - 1 - s
    R15 = -R10                  # >> s
    R2 = DM(SC_B)
    R3 = 16
swf1:
    R4 = LSHIFT R2 BY R15       # group
    R5 = R10 + 1
    R4 = LSHIFT R4 BY R5        # group x 2 half
    R6 = R2 AND R12             # pos
    R4 = R4 + R6                # i
    R5 = R4 + R11               # j
    R6 = LSHIFT R6 BY R14       # k = pos << (LOG - 1 - s), 0..NF/2 - 1
    R9 = DM(SC_PCOS)
    R7 = R9 + R6
    I1 = R7
    F8 = DM(0, I1)              # wr = cos
    R7 = DM(SC_NF)
    R7 = LSHIFT R7 BY -2        # NF / 4
    R7 = R6 - R7
    R7 = ABS R7
    R7 = R7 + R9
    I1 = R7
    F9 = DM(0, I1)              # sin = cos(|k - NF/4|): W = wr - j sin
    R7 = DM(SC_PBUF)
    R4 = R4 + R4
    R4 = R4 + R7
    I2 = R4                     # &x[i]
    R5 = R5 + R5
    R5 = R5 + R7
    I4 = R5                     # &x[j]
    F0 = DM(0, I4)              # xr
    F1 = DM(1, I4)              # xi
    F4 = F8 * F0                # tr = wr xr + sin xi
    F5 = F9 * F1
    F4 = F4 + F5
    F5 = F8 * F1                # ti = wr xi - sin xr
    F6 = F9 * F0
    F5 = F5 - F6
    F0 = DM(0, I2)
    F1 = DM(1, I2)
    F6 = F0 - F4
    DM(0, I4) = F6
    F6 = F1 - F5
    DM(1, I4) = F6
    F6 = F0 + F4
    DM(0, I2) = F6
    F6 = F1 + F5
    DM(1, I2) = F6
    R2 = R2 + 1
    R3 = R3 - 1
    IF NE JUMP swf1
    DM(SC_B) = R2
    R3 = DM(SC_NF)
    R3 = LSHIFT R3 BY -1        # NF / 2 butterflies a stage
    COMP(R2, R3)
    IF LT RTS
    DM(SC_B) = R13
    R10 = R10 + 1
    DM(SC_S) = R10
    R3 = DM(SC_LOG)
    COMP(R10, R3)
    IF LT RTS
    R4 = 4
    DM(SC_ST) = R4
    RTS

sw_pow:                         # 32 bins: P = re^2 + im^2, POW = P (first frame / no averaging) or POW + (P - POW) / avg
    R2 = DM(SC_B)
    R3 = 32
    F10 = DM(SC_AINV)
    R11 = DM(SC_FIRST)
swp1:
    R4 = R2 + R2
    R5 = DM(SC_PBUF)
    R4 = R4 + R5
    I1 = R4
    F0 = DM(0, I1)
    F1 = DM(1, I1)
    F0 = F0 * F0
    F1 = F1 * F1
    F0 = F0 + F1
    R5 = DM(SC_PPOW)
    R5 = R5 + R2
    I2 = R5
    COMP(R11, R13)
    IF NE JUMP swp2
    F1 = DM(0, I2)
    F0 = F0 - F1
    F0 = F0 * F10
    F0 = F0 + F1
swp2:
    DM(0, I2) = F0
    R2 = R2 + 1
    R3 = R3 - 1
    IF NE JUMP swp1
    DM(SC_B) = R2
    R3 = DM(SC_NF)
    COMP(R2, R3)
    IF LT RTS
    DM(SC_FIRST) = R13
    DM(SC_B) = R13
    R4 = 5
    DM(SC_ST) = R4
    RTS

sw_bin:                         # 8 output bins: max of their FFT bins, value = 6.0206 log2(P) + C2, clipped 0..255
    R2 = DM(SC_B)               # j
    R3 = 8
    R15 = 48                    # (23a) and at most 48 FFT bins + output bins a slice (8 narrow bins = 8 x 4..5 + 8): a transmit-monitor bin on
                                #   span 8 covers 178 FFT bins - 8 of them made one slice ~7000 instructions, longer than a frame (SPORT2 underflow)
swb1:
    R4 = DM(SC_PGRP)
    R4 = R4 + R2
    I1 = R4
    R5 = DM(0, I1)              # lo
    R6 = DM(1, I1)              # hi
    R4 = R6 - R5                # (23a) the budget
    R15 = R15 - R4
    R15 = R15 - 1
    F7 = 1.0e-30
    R12 = DM(SC_MASK)
    R14 = DM(SC_PPOW)
    COMP(R5, R6)                # (23a) an empty group (the transmit monitor on a wide span, outside +-24 kHz): the floor, bin 0
    IF GE JUMP swb_e
swb2:
    R8 = R5 AND R12             # FFT index (negative frequencies wrap)
    R9 = PASS R14
    R8 = R8 + R9
    I2 = R8
    F9 = DM(0, I2)
    F7 = MAX(F7, F9)
    R5 = R5 + 1
    COMP(R5, R6)
    IF LT JUMP swb2
swb_e:
    R8 = LOGB F7                # log2 P = e + log2(m), m in [1, 2)
    R9 = -R8
    F9 = SCALB F7 BY R9
    F10 = -0.34484843           # log2(m) ~ -0.34485 m^2 + 2.02467 m - 1.67488 (error < 0.005)
    F10 = F10 * F9
    F11 = 2.02466578
    F10 = F10 + F11
    F10 = F10 * F9
    F11 = -1.67487759
    F10 = F10 + F11
    F11 = FLOAT R8
    F10 = F10 + F11
    F11 = 6.0206
    F10 = F10 * F11
    F11 = DM(SC_C2)             # C2 = 6.0206 log2(1 / sum(w)^2) + 320 (src/gen_rx_tables.py SC_C2X1000 / WR_C2X1000)
    F10 = F10 + F11
    R11 = DM(SC_PEQ)            # (22) wide: + the span's DDC-droop correction (0.5 dB units)
    COMP(R11, R13)
    IF EQ JUMP swb3
    R11 = R11 + R2
    I2 = R11
    R11 = DM(0, I2)
    F11 = FLOAT R11
    F10 = F10 + F11
swb3:
    F11 = 0.0
    F10 = MAX(F10, F11)
    F11 = 255.0
    F10 = MIN(F10, F11)
    R10 = FIX F10
    R11 = SC_BINS
    R11 = R11 + R2
    I4 = R11
    DM(0, I4) = R10
    R2 = R2 + 1
    R4 = 240
    COMP(R2, R4)
    IF GE JUMP swb_x
    R3 = R3 - 1
    IF EQ JUMP swb_x
    R15 = PASS R15
    IF GT JUMP swb1
swb_x:
    DM(SC_B) = R2
    R3 = 240
    COMP(R2, R3)
    IF LT RTS
    R4 = 6
    DM(SC_ST) = R4
    RTS

sw_send:                        # (23C) announce the frame: HSK0 high with the SPI still receiving; it goes out at the CPU's first read
    R4 = DM(SC_ANN)             # (sc_go, from the link). 22A..23B switched to transmit at once: a word the CPU had decided to send
    COMP(R4, R13)               # just before (HSK0 low when it looked, then its gap of >= 5 us) was clocked into the transmit DMA and
    IF NE JUMP sws_ann          # lost - on the radio a release word 01xxxx50 after a retune: the receiver stayed held (USB AF zero,
    R4 = DM(LK_BN)              # S-meter 0) until a reboot. Now such a word lands in the receive ring as every other one.
    COMP(R4, R13)
    IF NE RTS
    R4 = DM(LK_NB)
    COMP(R4, R13)
    IF NE RTS
    R4 = DM(LK_IDCNT)           # (23Y) an identity / 7E / debug answer waits for the CPU's next poll: no announcement before it went out
    COMP(R4, R13)               # (the transmitter reads debug words while the panorama runs: the first word it polls must be its answer)
    IF NE RTS
    R4 = DM(IISPIB)             # bytes in the ring not yet taken
    R5 = RING & 0x7FFFF
    R4 = R4 - R5
    R5 = RINGN - 1
    R4 = R4 AND R5
    R5 = DM(LK_RP)
    COMP(R4, R5)
    IF NE RTS
    R0 = SC_CAP                 # the 244-byte block: header, then the bins
    I1 = R0
    M4 = 1
    R1 = DM(SC_SPAN)
    R2 = 0xC0
    R1 = R1 OR R2
    DM(I1, M4) = R1
    R1 = DM(SC_SEQ)
    R2 = 0xFF
    R1 = R1 AND R2
    DM(I1, M4) = R1
    R1 = 0x3C
    DM(I1, M4) = R1
    R1 = 0                      # flags: bit 0 ADC overload (wfm.inc), bit 1 averaging
    R2 = DM(WF_OVF)
    COMP(R2, R13)
    IF EQ JUMP sws1
    R1 = 1
sws1:
    R2 = DM(SC_AVG)
    R3 = 2
    COMP(R2, R3)
    IF LT JUMP sws2
    R3 = 2
    R1 = R1 OR R3
sws2:
    R2 = DM(SC_SPAN)            # (22) bit 2: a wide span (4..8) - (23a) by the code: the transmit monitor on a wide span too
    R3 = 4
    COMP(R2, R3)
    IF LT JUMP sws5
    R3 = 4
    R1 = R1 OR R3
sws5:
    R2 = DM(SC_TXF)             # (23Y) bit 3: the transmit monitor (the capture took this program's transmit output)
    COMP(R2, R13)
    IF EQ JUMP sws6
    R3 = 8
    R1 = R1 OR R3
sws6:
    DM(I1, M4) = R1
    # (the 240 bin bytes are already in place: sw_bin wrote them to SC_CAP + 4 ..); 8 pad bytes after them
    R0 = SC_CAP + 244
    I1 = R0
    R3 = 8
sws4:
    DM(I1, M4) = R13
    R3 = R3 - 1
    IF NE JUMP sws4
    # (24C: no TXSPIB write any more: while the SPI receives with SENDZ (lk_rx_arm), the CPU's first read gets 00000000 = class 0)
    R4 = 1
    DM(SC_ANN) = R4
    R4 = EMUCLK
    DM(SC_ANT0) = R4
    R4 = PROBE
    COMP(R4, R13)
    IF NE RTS
    BIT SET FLAGS HSK0
    RTS
sws_ann:                        # announced: a reply of the link took over (sc_idle ends the announcement), or the CPU does not read
    R4 = EMUCLK
    R5 = DM(SC_ANT0)
    R4 = R4 - R5
    R5 = 24576000               # 100 ms: HSK0 low again, the next call announces anew
    COMP(R4, R5)
    IF LT RTS
    DM(SC_ANN) = R13
    R4 = DM(LK_BN)
    COMP(R4, R13)
    IF NE RTS
    R4 = PROBE
    COMP(R4, R13)
    IF NE RTS
    BIT CLR FLAGS HSK0
    RTS

sc_go:                          # (23C) link: the word FFFFFFFF (the CPU reads) while announced -> the frame on the SPI (as 22A..23B
    DM(SC_ANN) = R13            # did at once); HSK0 is high already. Uses R4.
    DM(SPIDMACB) = R13          # the SPI to transmit, as f_req [I 12cdb3 + 12cd63]
    R4 = 0x40202
    DM(SPICTLB) = R4
    DM(SPIFLGB) = R13
    DM(SPIBAUDB) = R13
    R4 = 0x44202
    DM(SPICTLB) = R4
    R4 = SC_CAP & 0x7FFFF
    DM(IISPIB) = R4
    R4 = 1
    DM(IMSPIB) = R4
    R4 = 252                    # (21C) 244 + 8 pad bytes: the end is found as for every reply, moved >= 4 x 61 + 5 (lp_tx, sc_txend)
    DM(CSPIB) = R4
    DM(CPSPIB) = R13
    R4 = 1
    DM(SPIDMACB) = R4
    R4 = 0x4202
    DM(SPICTLB) = R4
    R4 = SC_MARK
    DM(LK_BN) = R4
    R4 = EMUCLK
    DM(LK_TXT0) = R4
    R4 = DM(SC_SEQ)
    R4 = R4 + 1
    DM(SC_SEQ) = R4
    R4 = DM(SC_NFR)
    R4 = R4 + 1
    DM(SC_NFR) = R4
    DM(SC_N) = R13
    R4 = 8                      # the capture buffer holds the frame's bytes: no new capture before the frame has left (sc_idle)
    DM(SC_ST) = R4
    DM(SC_WK) = R13             # (22C) nothing to compute until the next frame
    RTS

sc_txend:                       # lp_tx with LK_BN = SC_MARK: -> R4 != 0 when all 61 words have left the SPI (21C: as ICOM's rule
    R4 = 0                      # for replies, 0x28 - CSPIB >= 4 n + 9 [I 125c5b]: here 252 - CSPIB >= 4 x 61 + 5, and SPIF set
    R5 = DM(CSPIB)              # [I 125c70]); 21A/B ended on "DMA count 0, FIFO empty", up to a word before the CPU had clocked
    R6 = 252                    # the last bin word)
    R5 = R6 - R5
    R6 = 249
    COMP(R5, R6)
    IF LT RTS
    R5 = DM(SPISTATB)
    R6 = 1
    R5 = R5 AND R6
    COMP(R5, R13)
    IF EQ RTS
    R4 = 1
    RTS

sc_idle:                        # f_idle: the link is back to receive; a frame that was on it is over (uses R4, R5)
    DM(SC_ANN) = R13            # (23C) a reply had the link: an announcement made before it is void (sw_send announces anew)
    R4 = DM(SC_ST)
    R5 = 8
    COMP(R4, R5)
    IF NE RTS
    R4 = 7
    R5 = DM(SC_RATE)
    COMP(R5, R13)
    IF EQ R4 = PASS R13
    DM(SC_ST) = R4
    RTS
