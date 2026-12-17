# SPORTs on the board through the DAI SRU (HWR A-123..A-150; nets SM p.81 / sharc.md 5):
# clocks from the FPGA (BCLK = DAI_P04, FRM = DAI_P14, 48 kHz), I2S 24-bit words.
# SPORT5A transmits on DAI_P03 (the DFX_TXIF net, which Icom drives from SPORT2A): the board net
# gets SPORT5's words because SRU_PIN0 / SRU_PBEN0 say so. SPORT0A receives DAI_P01 (DFR_RXIF).
.equ RES, 0xC0000
.equ SRU_CLK0, 0x2430
.equ SRU_DAT0, 0x2440
.equ SRU_FS0, 0x2450
.equ SRU_PIN0, 0x2460
.equ SRU_PBEN0, 0x2478
.equ SPCTL0, 0xC00
.equ SPCTL5, 0x801
.equ TXSP5A, 0x864
.equ RXSP0A, 0xC61
.equ I2S, 0x800
.equ SPTRAN, 0x2000000
.run -n 200000 --feed 8:12345600,ABCDEF00,80000100,7FFFFF00
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: PLLM 20 / PLLD 2 = the 705's 245.76 MHz (reset: x16)
    R13 = 0
    R12 = 0xC0000000
    R0 = 0x06318C63;   DM(SRU_CLK0) = R0     # every SPORT clock from DAI_PB04 (group A code 3)
    R0 = 0x1AD6B5AD;   DM(SRU_FS0) = R0      # every SPORT FS from DAI_PB14 (group C code 0xD)
    R0 = 0x1E << 14;   DM(SRU_PIN0) = R0     # DAI_PB03_I = SPORT5_DA_O (group D 0x1E)
    R0 = 1 << 12;      DM(SRU_PBEN0) = R0    # pin 3 driven (HIGH), pins 1, 2, 4, 5 inputs
    R0 = 0;            DM(SRU_DAT0) = R0     # SPORT0_DA_I = DAI_PB01_O (group B code 0)
    R0 = 1 | (23 << 4) | I2S | SPTRAN;   DM(SPCTL5) = R0
    R0 = 0x123456;     DM(TXSP5A) = R0
    R0 = 0xABCDEF;     DM(TXSP5A) = R0
    R0 = 1 | (23 << 4) | I2S;            DM(SPCTL0) = R0
    CALL rxwait;  R0 = DM(RXSP0A);  DM(RES + 0) = R0
    CALL rxwait;  R0 = DM(RXSP0A);  DM(RES + 1) = R0
    CALL rxwait;  R0 = DM(RXSP0A);  DM(RES + 2) = R0
    CALL rxwait;  R0 = DM(RXSP0A);  DM(RES + 3) = R0
    BIT CLR MODE1 0x1000
    IDLE

rxwait:
    R5 = 100000
rw: R0 = DM(SPCTL0);  R0 = R0 AND R12;  R5 = R5 - 1;  IF EQ RTS
    COMP(R0, R13);  IF EQ JUMP rw
    RTS

.checktx SPORT5A word 1 on the DFX_TXIF pin (I2S 24 bits left-aligned in the slot), 4, 0, 0x12345600 @ HWR A-140 group D + SM p.81 DAI_P03
.checktx SPORT5A word 2 on the DFX_TXIF pin, 4, 1, 0xABCDEF00 @ HWR A-140 group D
.check RX from DAI_P01 (DFR_RXIF) right-justified, 0, 0x123456 @ HWR A-128 group B + 11-42
.check RX word 2, 1, 0xABCDEF @ HWR A-128 group B
.check RX word 3 (I2S: zero fill, no sign extension), 2, 0x800001 @ HWR A-160 (DTYPE reserved in I2S)
.check RX word 4, 3, 0x7FFFFF @ HWR A-160
