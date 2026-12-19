# src/wide.inc: wide IQ pass-through (docs/BANDWIDTH.md; hook contract: head of dsp_rx.asm). Memory 0xB77F0..0xB77FF.
#
# The FPGA (OWN20W and later) can put a continuous wide IQ stream on its scope links, and can take wide transmit
# samples from DFX_TXIF. The IF-DSP does not process these words: the DAI routes them from pin to pin, so the
# stream costs no core time (nothing runs per frame; the words are sub-functions of 7E, so no other command word
# passes an extra test either - tools/cosim.py txpoll stall60 leaves no room for one) and cannot slip a word:
#   word 7E 57 0m oo (our extension opcode; the CPU sends it beside the FPGA's own word AB mm gg oo): m bits 1..0 = receive mode
#     0  off: DCX_LAN = SPORT6 A, DCX_FMT = SPORT6 B as board_init set them (the IQ stream of src/iqout.inc)
#     1  DCX_LAN (DAI_P05, to the CPU's SSIRxD5) repeats DFR_SCIF (DAI_P07)
#     2, 3  and DCX_FMT (DAI_P10, SSIRxD3) repeats DFR_WFM (DAI_P06); SPORT4 B's own data input is tied LOW
#           meanwhile, so src/wfm.inc reads zero words: the samples are never taken for ICOM's overload side
#           channel or for WFM audio
#     oo bit 6 = acknowledge wanted
#   word 7E 58 A5 3C (beside the FPGA's AC 01 gg 3C), only where TX_ENABLE = 1 (dsp_rx ignores it): DFX_TXIF (DAI_P03) repeats
#     DCR_PLAY (DAI_P09, the CPU's SSITxD0) - the CPU feeds the FPGA's wide up-converter, this program's transmit
#     words do not reach the FPGA. The argument A53C is a key: any other 7E 58 word puts DFX_TXIF back to SPORT2 A
#     (a damaged or random word can only switch the route OFF). Always acknowledged.
#   acknowledge: reply FE 57 tr vv ('W'; t = transmit route 0 / 1, r = receive mode 0..3, vv = WD_VERSION),
#     queued like an identity reply (ext_cmd in dsp_rx.asm). A program without this file never answers.
# Nets and pins [C SM p.81: DAI_P01 DFR_RXIF, P02 DCX_REC, P03 DFX_TXIF, P05 DCX_LAN, P06 DFR_WFM, P07 DFR_SCIF,
# P09 DCR_PLAY, P10 DCX_FMT; SM p.85: P2_6 DCX_LAN, P7_10 DCX_FMT, P2_11 DCR_PLAY]. SRU fields:
#   pin sources, group D [D HWR table A-79: 0x05 DAI_PB06_O, 0x06 DAI_PB07_O, 0x08 DAI_PB09_O, 0x18 SPORT2_DA_O,
#     0x2C SPORT6_DA_O, 0x2D SPORT6_DB_O]: SRU_PIN0 bits 20..14 = DAI_P03, SRU_PIN1 bits 6..0 = DAI_P05,
#     SRU_PIN2 bits 13..7 = DAI_P10 (7 bits per pin, four pins per register). The pin buffers of P03 / P05 / P10
#     are enabled by board_init (SRU_PBEN0 / 1 fields = HIGH) and stay so;
#   serial data inputs, group B [D HWR table A-77: 0x05 DAI_PB06_O, 0x3E LOW]: SRU_DAT1 bits 29..24 = SPORT4_DB_I
#     (board_init: 0x05012189).
# The scope words on DFR_SCIF are samples too: the CPU keeps the panorama on the narrow spans (6C span codes 0..3,
# taken from DFR_RXIF) while the wide stream runs.
.equ WD, 0xB77F0                # (0xB7100..0xB769F is tx.inc MDLB; wfm.inc starts at 0xB7800)
.equ WDM, WD + 0                # receive mode 0..3
.equ WDT, WD + 1                # transmit route 0 / 1
.equ WD_VERSION, 1
.equ WD_TXKEY, 0xA53C           # 16 bits: tools/fuzzcheck.py sends 7E words with random sub-functions and arguments

.data WD
.zero 16

wd_cmd:                         # from ext_cmd (dsp_rx.asm): a 7E word, R4 = its sub-function (not 00 / 04), R3 = word;
                                # preserves R0, R2, R3, R6. No other command word comes here: nothing is added to their path
    R5 = 0x57
    COMP(R4, R5)
    IF EQ JUMP wd_rx
    R5 = 0x58
    COMP(R4, R5)
    IF EQ JUMP wd_tx
    JUMP tn_cmd                 # (25W) any other sub-function: the receive tone squelch 7E 0B (src/tone.inc; it returns for the rest)
wd_rx:
    R4 = LSHIFT R3 BY -8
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
    R9 = DM(SRU_DAT0 + 1)       # SPORT4_DB_I: bits 29..24
    R10 = 0xC0FFFFFF
    R9 = R9 AND R10
    R8 = 0x2D << 7              # SPORT6_DB_O
    R10 = 0x05 << 24            # DAI_PB06_O = DFR_WFM
    R5 = 2
    COMP(R4, R5)
    IF LT JUMP wd_b
    R8 = 0x05 << 7              # DAI_PB06_O = DFR_WFM
    R10 = 0x3E << 24            # LOW: SPORT4 B receives zero words
wd_b:
    R7 = R7 OR R8
    DM(SRU_PIN0 + 2) = R7
    R9 = R9 OR R10
    DM(SRU_DAT0 + 1) = R9
    R5 = 0x40
    R5 = R3 AND R5
    COMP(R5, R13)
    IF EQ RTS
    JUMP wd_ack
wd_tx:
    R5 = TX_ENABLE
    COMP(R5, R13)
    IF EQ RTS                   # receive-only program: the word is nothing
    R7 = DM(SRU_PIN0)           # DAI_P03 = DFX_TXIF: bits 20..14
    R8 = 0xFFE03FFF
    R7 = R7 AND R8
    R8 = 0x18 << 14             # SPORT2_DA_O
    R9 = 0
    R4 = 0xFFFF
    R4 = R3 AND R4
    R5 = WD_TXKEY
    COMP(R4, R5)
    IF NE JUMP wd_t
    R8 = 0x08 << 14             # DAI_PB09_O = DCR_PLAY
    R9 = 1
wd_t:
    R7 = R7 OR R8
    DM(SRU_PIN0) = R7
    DM(WDT) = R9
wd_ack:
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
