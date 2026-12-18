# src/wide.inc: wide IQ pass-through (docs/BANDWIDTH.md; hook contract: head of dsp_rx.asm). Memory 0xB77F0..0xB77FF.
#
# The FPGA (OWN19 and later) can put a continuous wide IQ stream on its scope links, and can take wide transmit
# samples from DFX_TXIF. The IF-DSP does not process these words: the DAI routes them from pin to pin, so the
# stream costs no core time and cannot slip a word:
#   word AB mm gg oo (the FPGA snoops the same word): mm bits 1..0 = receive mode
#     0  off: DCX_LAN = SPORT6 A, DCX_FMT = SPORT6 B as board_init set them (the IQ stream of src/iqout.inc)
#     1  DCX_LAN (DAI_P05, to the CPU's SSIRxD5) repeats DFR_SCIF (DAI_P07)
#     2, 3  and DCX_FMT (DAI_P10, SSIRxD3) repeats DFR_WFM (DAI_P06)
#   word AC mm gg 00: mm = 1: DFX_TXIF (DAI_P03, to the FPGA) repeats DCR_PLAY (DAI_P09, the CPU's SSITxD0);
#     anything else: DFX_TXIF = SPORT2 A (this program's transmit output)
#   oo bit 6 of AB / bit 6 of the low byte of AC = acknowledge: reply FE 57 tr vv ('W'; t = transmit mode 0 / 1,
#     r = receive mode 0..3, vv = WD_VERSION), queued like an identity reply (ext_cmd in dsp_rx.asm). A program
#     without this file never answers: the CPU then knows that the pins are not switched.
# Nets and pins [C SM p.81: DAI_P01 DFR_RXIF, P02 DCX_REC, P03 DFX_TXIF, P05 DCX_LAN, P06 DFR_WFM, P07 DFR_SCIF,
# P09 DCR_PLAY, P10 DCX_FMT; SM p.85: P2_6 DCX_LAN, P7_10 DCX_FMT, P2_11 DCR_PLAY]. SRU pin source fields (group D)
# [D HWR table A-79: 0x05 DAI_PB06_O, 0x06 DAI_PB07_O, 0x08 DAI_PB09_O, 0x18 SPORT2_DA_O, 0x2C SPORT6_DA_O,
# 0x2D SPORT6_DB_O]: SRU_PIN0 bits 20..14 = DAI_P03, SRU_PIN1 bits 6..0 = DAI_P05, SRU_PIN2 bits 13..7 = DAI_P10
# (7 bits per pin, four pins per register). The pin buffers of P03 / P05 / P10 are enabled by board_init
# (SRU_PBEN0 / 1 fields = HIGH) and stay so.
# While receive mode 2 / 3 runs, DFR_WFM carries samples, not ICOM's side channels: wd_b0 clears the word that
# src/wfm.inc reads (no overload flag, no WFM audio). The scope words on DFR_SCIF are samples too: the CPU keeps
# the panorama on the narrow spans (6C span codes 0..3, taken from DFR_RXIF) while the wide stream runs.
.equ WD, 0xB77F0                # (0xB7100..0xB769F is tx.inc MDLB; wfm.inc starts at 0xB7800)
.equ WDM, WD + 0                # receive mode 0..3
.equ WDT, WD + 1                # transmit sample mode 0 / 1
.equ WD_VERSION, 1

.data WD
.zero 16

wd_cmd:                         # R3 = word, R6 = opcode; preserves R0, R2, R3, R6
    R4 = 0xAB
    COMP(R6, R4)
    IF EQ JUMP wd_rx
    R4 = 0xAC
    COMP(R6, R4)
    IF EQ JUMP wd_tx
    RTS
wd_rx:
    R4 = LSHIFT R3 BY -16
    R5 = 3
    R4 = R4 AND R5              # mm
    DM(WDM) = R4
    R7 = DM(SRU_PIN0 + 1)       # DAI_P05 = DCX_LAN: bits 6..0
    R8 = 0xFFFFFF80
    R7 = R7 AND R8
    R8 = 0x2C                   # SPORT6_DA_O
    COMP(R4, R13)
    IF EQ JUMP wd_a
    R8 = 0x06                   # DAI_PB07_O = DFR_SCIF
wd_a:
    R7 = R7 OR R8
    DM(SRU_PIN0 + 1) = R7
    R7 = DM(SRU_PIN0 + 2)       # DAI_P10 = DCX_FMT: bits 13..7
    R8 = 0xFFFFC07F
    R7 = R7 AND R8
    R8 = 0x2D << 7              # SPORT6_DB_O
    R5 = 2
    COMP(R4, R5)
    IF LT JUMP wd_b
    R8 = 0x05 << 7              # DAI_PB06_O = DFR_WFM
wd_b:
    R7 = R7 OR R8
    DM(SRU_PIN0 + 2) = R7
    JUMP wd_ack
wd_tx:
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5              # mm
    R7 = DM(SRU_PIN0)           # DAI_P03 = DFX_TXIF: bits 20..14
    R8 = 0xFFE03FFF
    R7 = R7 AND R8
    R8 = 0x18 << 14             # SPORT2_DA_O
    R9 = 0
    R5 = 1
    COMP(R4, R5)
    IF NE JUMP wd_t
    R8 = 0x08 << 14             # DAI_PB09_O = DCR_PLAY
    R9 = 1
wd_t:
    R7 = R7 OR R8
    DM(SRU_PIN0) = R7
    DM(WDT) = R9
wd_ack:
    R5 = 0x40
    R5 = R3 AND R5
    COMP(R5, R13)
    IF EQ RTS
    R4 = DM(WDT)
    R4 = LSHIFT R4 BY 12
    R5 = DM(WDM)
    R5 = LSHIFT R5 BY 8
    R4 = R4 OR R5
    R5 = 0xFE570000 | WD_VERSION
    R4 = R4 OR R5
    DM(LK_IDWORD) = R4          # answered like an identity reply (ext_cmd in dsp_rx.asm)
    R4 = 3
    DM(LK_IDCNT) = R4
    RTS

wd_b0:                          # after wfm_rxb (sp4_isr): preserves R0, R1
    R2 = DM(WDM)
    R3 = 2
    COMP(R2, R3)
    IF LT RTS
    DM(WF_B0) = R13             # DFR_WFM carries wide IQ samples: no side channel
    RTS
