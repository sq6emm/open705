# Clocking, identification, SPI / SPIB timing and slave transmit, UART anomaly and DMA.
# Sources: ADSP-21477/78/79 datasheet rev E (DS) p.25-27 (PLL, CLK_CFG, tCORERST), HWR rev 1.1
# (REVPID table 24-17, SPI ch. 16 / A-115, UART ch. 21, DAI SIC ch. 2), anomaly list NR004019I
# rev I (AN) 15000029.
.equ RES, 0xC0000
.equ PMCTL, 0x2000
.equ SPICTL, 0x1000
.equ SPISTAT, 0x1002
.equ TXSPI, 0x1003
.equ RXSPI, 0x1004
.equ SPIBAUD, 0x1005
.equ SPICTLB, 0x2800
.equ SPISTATB, 0x2802
.equ TXSPIB, 0x2803
.equ RXSPIB, 0x2804
.equ SPIBAUDB, 0x2805
.equ THR, 0x3C00
.equ IER, 0x3C01
.equ LCR, 0x3C03
.equ LSR, 0x3C05
.equ RXCTL, 0x3E04
.equ RXSTAT, 0x3E05
.equ TXCTL, 0x3F04
.equ TXSTAT, 0x3F05
.equ SRU2_INPUT1, 0x1C01
.equ SRU_EXT_MISCB, 0x2471
.equ DAI_IRPTL_L, 0x2489
.equ DAI_IMASK_RE, 0x2481
.run -n 3000000 --at 1500000:spis:CAFEBABE --at 1520000:spis:01234567
.data 0xC0100
.word 0x41, 0x42, 0x43
.org 0x8C100
start:
    R13 = 0
    R0 = DM(0x30026);  DM(RES + 0) = R0          # REVPID
    R0 = DM(0x20FF);   DM(RES + 1) = R0          # ROMID
    # ---- CCLK per FRM period (DAI_INT22 = DAI_PB14_O, the FPGA's 48 kHz frame)
    R0 = 0x0D;         DM(SRU_EXT_MISCB) = R0    # DAI_INT_22_I = DAI_PB14_O (group E 0xD)
    R0 = 1 << 22;      DM(DAI_IMASK_RE) = R0
    CALL frame;  CALL frame;  DM(RES + 2) = R1   # reset clock: CLK_CFG = 10 -> x16
    R0 = 0x14;         DM(PMCTL) = R0            # PLLM 20
    CALL frame;  CALL frame;  DM(RES + 3) = R1
    R0 = 0x8014;       DM(PMCTL) = R0            # PLLBP: CCLK = CLKIN
    CALL frame;  CALL frame;  DM(RES + 4) = R1
    R0 = 0x14;         DM(PMCTL) = R0
    R0 = DM(DAI_IRPTL_L)                         # (clear)
    R0 = LIRPTL;       DM(RES + 5) = R0          # DAILI = P12I (LIRPTL bit 6)
    # ---- SPI master, core transfer: 8 bits at SPIBAUD BAUDR 4 = 32 CCLK per bit
    R0 = 8;            DM(SPIBAUD) = R0
    R0 = 0x5201;       DM(SPICTL) = R0           # SPIEN, MS, MSBF, WL 8, TIMOD 01
    R8 = EMUCLK
    R0 = 0xA5;         DM(TXSPI) = R0
    R0 = DM(SPISTAT);  DM(RES + 6) = R0          # SPIF clear while shifting
s1: R0 = DM(SPISTAT);  R1 = 1;  R0 = R0 AND R1;  COMP(R0, R13);  IF EQ JUMP s1
    R9 = EMUCLK
    R0 = R9 - R8;      DM(RES + 7) = R0
    R0 = DM(RXSPI);    DM(RES + 8) = R0          # no chip select: MISO high
    # ---- SPIB master (nothing drives MISO on the 705)
    R0 = 8;            DM(SPIBAUDB) = R0
    R0 = 0x5201;       DM(SPICTLB) = R0
    R0 = 0x3C;         DM(TXSPIB) = R0
s2: R0 = DM(SPISTATB);  R1 = 1;  R0 = R0 AND R1;  COMP(R0, R13);  IF EQ JUMP s2
    R0 = DM(RXSPIB);   DM(RES + 9) = R0
    # ---- UART: stop bit 14 PCLK short with divisor >= 3 (AN 15000029)
    R0 = 0x80;  DM(LCR) = R0;  R0 = 4;  DM(THR) = R0;  R0 = 0;  DM(IER) = R0;  R0 = 3;  DM(LCR) = R0
    R0 = 0x1AC04C00;   DM(SRU2_INPUT1) = R0      # UART0_RX_I = UART0_TX_O
    R0 = 1;  DM(TXCTL) = R0;  DM(RXCTL) = R0
    R8 = EMUCLK
    R0 = 0x11;         DM(THR) = R0
u1: R0 = DM(LSR);  R1 = 1;  R0 = R0 AND R1;  COMP(R0, R13);  IF EQ JUMP u1
    R9 = EMUCLK
    R0 = R9 - R8;      DM(RES + 10) = R0
    R0 = DM(THR)
    R0 = 0x80;  DM(LCR) = R0;  R0 = 2;  DM(THR) = R0;  R0 = 3;  DM(LCR) = R0
    R8 = EMUCLK
    R0 = 0x22;         DM(THR) = R0
u2: R0 = DM(LSR);  R1 = 1;  R0 = R0 AND R1;  COMP(R0, R13);  IF EQ JUMP u2
    R9 = EMUCLK
    R0 = R9 - R8;      DM(RES + 11) = R0
    R0 = DM(THR)
    # ---- UART DMA: 3 words out of 0xC0100, back in through the loop-back to 0xC0200
    R0 = 0xC0200;  DM(0x3E00) = R0;  R0 = 1;  DM(0x3E01) = R0;  R0 = 3;  DM(0x3E02) = R0
    R0 = 0xC0100;  DM(0x3F00) = R0;  R0 = 1;  DM(0x3F01) = R0;  R0 = 3;  DM(0x3F02) = R0
    R0 = 3;  DM(RXCTL) = R0                      # UARTEN | UARTDEN
    R0 = 3;  DM(TXCTL) = R0
    R0 = DM(TXSTAT);   DM(RES + 12) = R0
u3: R0 = DM(RXSTAT);  R1 = 2;  R0 = R0 AND R1;  COMP(R0, R13);  IF NE JUMP u3
    R0 = DM(0xC0200);  DM(RES + 13) = R0
    R0 = DM(0xC0202);  DM(RES + 14) = R0
    R0 = DM(TXSTAT);   DM(RES + 15) = R0
    # ---- SPI slave transmit: TXSPI goes out with the host's first word, then an underflow
    R0 = 0;            DM(SPICTL) = R0
    R0 = 0x4301;       DM(SPICTL) = R0           # SPIEN, slave, MSBF, WL 32, TIMOD 01
    R0 = 0x12345678;   DM(TXSPI) = R0
    R0 = DM(SPISTAT);  DM(RES + 16) = R0         # TXS
w1: R0 = EMUCLK;  R1 = 1540000;  COMP(R0, R1);  IF LT JUMP w1
    R0 = DM(SPISTAT);  DM(RES + 17) = R0         # TXS gone, RXS, TUNF after the 2nd word
    R0 = DM(RXSPI);    DM(RES + 18) = R0
    BIT CLR MODE1 0x1000
    IDLE

# R1 = loop passes until DAI_IRPTL_L latches a FRM edge (reading it clears it)
frame:
    R1 = 0
f1: R1 = R1 + 1
    R0 = DM(DAI_IRPTL_L)
    COMP(R0, R13)
    IF EQ JUMP f1
    RTS

.check REVPID: PROCID 0111 (2147x), SIREV 0, 0, 0x07 @ HWR table 24-17 + AN p.1
.check ROMID: silicon 0.2 (ROMID 0001), 1, 0x01 @ AN p.1 (board revision assumed)
.checkrange loop passes per 48 kHz frame at the reset clock (16 x 12.288 MHz; branch stall cycles not scaled), 2, 640, 790 @ DS p.21 CLK_CFG1-0 = 10 (16:1) + SM p.81 R208
.checkrange the same at PLLM 20 (245.76 MHz: 6-cycle loop = 5120 / 6 per frame), 3, 800, 900 @ DS p.25 fCCLK = 2 PLLM fINPUT / PLLD
.checkrange the same in PLL bypass (CCLK = CLKIN 12.288 MHz: 1/20), 4, 40, 80 @ DS p.25 figure 4 bypass
.check FRM edges reach DAI_INT22 -> DAILI (P12I, LIRPTL bit 6), 5, 0x40, 0x40 @ HWR 2-8 + A-145 SRU_EXT_MISCB
.check SPI: SPIF clear while the word shifts, 6, 0, 1 @ HWR A-118 SPISTAT
.checkrange SPI: 8 bits at PCLK / (4 BAUDR) = 256 CCLK, 7, 256, 300 @ HWR 16 master baud rate
.check SPI: no device selected reads MISO high, 8, 0xFF @ SM p.81 (FPGA RBT lines, pull-ups) [G]
.check SPIB master: MISO undriven on the 705 reads high, 9, 0xFF @ SM p.81 DSPX is a DSP output
.checkrange UART divisor 4: 10 bits minus 14 PCLK of stop bit (1280 - 28), 10, 1252, 1290 @ AN 15000029
.checkrange UART divisor 2: full stop bit (640), 11, 640, 680 @ AN 15000029 (divisors 1, 2 unaffected)
.check UART TX DMA running (UARTDMASTAT), 12, 0x2, 0x2 @ HWR A-242 table A-127
.check UART DMA: first word looped back into memory, 13, 0x41 @ HWR 21 DMA transfers
.check UART DMA: third word, 14, 0x43 @ HWR 21 DMA transfers
.check UART TX DMA done, 15, 0x0, 0x2 @ HWR A-242 table A-127
.check SPI slave: TXSPI queued (TXS), 16, 0x8, 0x8 @ HWR A-118
.check SPI slave: TXS taken; 2nd word: TUNF, and ROVF (RXSPI not read), 17, 0x34, 0x3C @ HWR A-118 TUNF ROVF
.check SPI slave: GM = 0 keeps the first host word in RXSPI, 18, 0xCAFEBABE @ HWR A-115 GM
