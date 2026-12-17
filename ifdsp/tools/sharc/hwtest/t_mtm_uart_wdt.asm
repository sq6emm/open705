# MTM DMA (HWR rev 1.1 ch. 6, A-65), UART0 in SRU2 loop-back (HWR ch. 21, A-232..A-242),
# watchdog (HWR ch. 20, A-112..A-115).
.equ RES, 0xC0000
.equ MTMCTL, 0x2C01
.equ IMMTMW, 0x2C0E
.equ IMMTMR, 0x2C0F
.equ IIMTMW, 0x2C10
.equ IIMTMR, 0x2C11
.equ CMTMW, 0x2C16
.equ CMTMR, 0x2C17
.equ THR, 0x3C00
.equ IER, 0x3C01
.equ IIR, 0x3C02
.equ LCR, 0x3C03
.equ LSR, 0x3C05
.equ RXCTL, 0x3E04
.equ TXCTL, 0x3F04
.equ SRU2_INPUT1, 0x1C01
.equ DPI_IRPTL, 0x1C32
.equ DPI_IMASK_RE, 0x1C35
.equ WDTCTL, 0x5400
.equ WDTCURCNT, 0x5401
.equ WDTTRIP, 0x5402
.equ WDTCNT, 0x5403
.equ WDTSTATUS, 0x5404
.equ WDTUNLOCK, 0x5405
.equ WDTCLKSEL, 0x5408
.run -n 600000
.data 0xC0100
.word 0x11111111, 0x22222222, 0x33333333, 0x44444444, 0x55555555, 0x66666666, 0x77777777, 0x88888888
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: PLLM 20 / PLLD 2 = the 705's 245.76 MHz (reset: x16)
    R13 = 0
    # ---- MTM: 8 words 0xC0100.. -> 0xC0200..
    R0 = 0xC0100;  DM(IIMTMR) = R0
    R0 = 0xC0200;  DM(IIMTMW) = R0
    R0 = 1;        DM(IMMTMR) = R0;  DM(IMMTMW) = R0
    R0 = 8;        DM(CMTMR) = R0;   DM(CMTMW) = R0
    R0 = 2;        DM(MTMCTL) = R0                  # MTMFLUSH
    R0 = 1;        DM(MTMCTL) = R0                  # MTMDEN
    R0 = DM(MTMCTL);   DM(RES + 0) = R0
    LCNTR = 200, DO d1 UNTIL LCE
d1: NOP
    R0 = DM(MTMCTL);   DM(RES + 1) = R0
    R0 = DM(0xC0200);  DM(RES + 2) = R0
    R0 = DM(0xC0207);  DM(RES + 3) = R0
    R0 = DM(IIMTMR);   DM(RES + 4) = R0
    R0 = IRPTL;        DM(RES + 5) = R0
    # ---- UART0: divisor 1, 8N1, UART0_RX_I = UART0_TX_O
    R0 = 0x80;     DM(LCR) = R0                     # DLAB
    R0 = 1;        DM(THR) = R0                     # DLL
    R0 = 0;        DM(IER) = R0                     # DLH
    R0 = 3;        DM(LCR) = R0
    R0 = 0x1AC04C00;   DM(SRU2_INPUT1) = R0         # UART0_RX_I (14-10) = 0x13
    R0 = 4;        DM(DPI_IMASK_RE) = R0            # DPI_INT2 = UART RX
    R0 = 1;        DM(IER) = R0                     # receive interrupt
    R0 = 1;        DM(TXCTL) = R0;  DM(RXCTL) = R0
    R8 = EMUCLK
    R0 = 0x5A;     DM(THR) = R0
    R0 = DM(LSR);  DM(RES + 6) = R0
    R5 = 100000
u1: R0 = DM(LSR);  R1 = 1;  R0 = R0 AND R1;  R5 = R5 - 1;  IF EQ JUMP u1e
    COMP(R0, R13);  IF EQ JUMP u1
u1e: R9 = EMUCLK
    R0 = R9 - R8;  DM(RES + 7) = R0
    R0 = DM(IIR);  DM(RES + 8) = R0
    R0 = DM(DPI_IRPTL);  DM(RES + 9) = R0
    R0 = DM(THR);  DM(RES + 10) = R0
    R0 = DM(LSR);  DM(RES + 11) = R0
    R0 = 2;        DM(LCR) = R0                     # 7 data bits
    R0 = 0xFF;     DM(THR) = R0
    R5 = 100000
u2: R0 = DM(LSR);  R1 = 1;  R0 = R0 AND R1;  R5 = R5 - 1;  IF EQ JUMP u2e
    COMP(R0, R13);  IF EQ JUMP u2
u2e: R0 = DM(THR);  DM(RES + 12) = R0
    # ---- watchdog
    R0 = 1;        DM(WDTCTL) = R0                  # locked: expires
    R0 = DM(WDTSTATUS);  DM(RES + 13) = R0
    R0 = 3;        DM(WDTSTATUS) = R0               # RW1C
    R0 = 0xAD21AD21;   DM(WDTUNLOCK) = R0
    R0 = 1;        DM(WDTCLKSEL) = R0               # internal RC oscillator
    R0 = 1000;     DM(WDTCNT) = R0
    R0 = 1;        DM(WDTCTL) = R0
    R0 = 0;        DM(WDTUNLOCK) = R0               # lock
    R0 = DM(WDTCTL);    DM(RES + 14) = R0
    R1 = DM(WDTCURCNT)
    LCNTR = 12300, DO d2 UNTIL LCE
d2: NOP
    R2 = DM(WDTCURCNT)
    R0 = R1 - R2;  DM(RES + 15) = R0
    R0 = DM(WDTSTATUS);  DM(RES + 16) = R0
    LCNTR = 60000, DO d3 UNTIL LCE
d3: NOP
    LCNTR = 60000, DO d4 UNTIL LCE
d4: NOP
    R0 = DM(WDTSTATUS);  DM(RES + 17) = R0
    R0 = DM(WDTTRIP);    DM(RES + 18) = R0
    BIT CLR MODE1 0x1000
    IDLE

.check MTM: MTMDEN set, both DMA channels active, 0, 0x30001, 0x30003 @ HWR A-65 figure A-31
.check MTM: channels idle after the block, 1, 0x1, 0x30003 @ HWR 6-4
.check MTM: first word copied, 2, 0x11111111 @ HWR 6-3
.check MTM: last word copied, 3, 0x88888888 @ HWR 6-3
.check MTM: read index advanced by count x modify, 4, 0xC0108, 0xFFFFF @ HWR 6-3 (19-bit index)
.check MTMI on P15I (IRPTL bit 18), 5, 0x40000, 0x40000 @ HWR 6-5 + A-14 table A-6 + PGR table B-2
.check UART: THR moved to the shifter (THRE 1 TEMT 0), 6, 0x20, 0x61 @ HWR A-239 table A-124
.checkrange UART: 10 bits at PCLK div 16 per bit, 7, 300, 420 @ HWR 21 baud = PCLK / (16 x divisor)
.check UART: IIR = receive data available, 8, 0x4, 0xF @ HWR A-241 table A-126
.check UART RX event on DPI_INT2, 9, 0x4, 0x4 @ HWR 2-7 table 2-2 + A-19 figure A-9
.check UART: loop-back byte received, 10, 0x5A @ HWR 21 + A-246 SRU2 group A UART0_TX_O
.check UART: LSR after the RBR read (DR clear, THRE, TEMT), 11, 0x60, 0x61 @ HWR A-239
.check UART: 7 data bits (WLS = 10), 12, 0x7F @ HWR A-238 table A-123
.check WDT: write without unlock expires (WDT_ERR), 13, 0x2, 0x2 @ HWR A-112 WDTCTL / table A-69
.check WDT: WDTCTL reads 1 when enabled, 14, 0x1 @ HWR A-112
.checkrange WDT: WDTCURCNT counts down at the RC clock (2 MHz typ.), 15, 90, 110 @ HWR A-113 + 20 (RC 2 MHz typical)
.check WDT: not expired yet, 16, 0, 3 @ HWR A-112
.check WDT: expired after WDTCNT ticks (roll-over + error), 17, 0x3, 0x3 @ HWR A-112 table A-69
.check WDT: trip counter counts both expiries (locked write + count), 18, 0x20, 0xF0 @ HWR A-114 table A-70
