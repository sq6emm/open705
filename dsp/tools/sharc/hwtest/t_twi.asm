# TWI master (HWR rev 1.1 ch. 22, A-248..A-259) with the board's AK4951 (IC251 on SCL/SDAT =
# DPI_P13/P14, I2C address 0x12, CAD0 = 0: SM p.81, AK4951 datasheet 8.12 "Serial control
# interface" p.71-73): write a register, read it back (address write + repeated transfer), NAK of an
# address nobody answers, bus not routed, transfer time from TWIMITR / TWIDIV.
.equ RES, 0xC0000
.equ TWIDIV, 0x4400
.equ TWIMITR, 0x4404
.equ TWIMCTL, 0x4414
.equ TWIMSTAT, 0x4418
.equ TWIMADDR, 0x441C
.equ TWIIRPTL, 0x4420
.equ TWIFIFOSTAT, 0x442C
.equ TXTWI8, 0x4480
.equ RXTWI8, 0x4488
.equ SRU2_PBEN2, 0x1C22
.equ MCOM, 0x10
.equ MERR, 0x20
.run -n 3000000
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: PLLM 20 / PLLD 2 = the 705's 245.76 MHz (reset: x16)
    R13 = 0
    R0 = 0x925000;      DM(SRU2_PBEN2) = R0     # pin 13 = TWI_CLK_PBEN_O, pin 14 = TWI_DATA_PBEN_O
    R0 = 0x80 | 12;     DM(TWIMITR) = R0        # TWIEN, PRESCALE 12 (PCLK 122.88 MHz -> 10.24 MHz)
    R0 = (50 << 8) | 50;   DM(TWIDIV) = R0      # CLKHI 50, CLKLO 50: 100 ticks per bit
    R0 = 0x12;          DM(TWIMADDR) = R0
    # write AK4951 register 0x13 (DVL) = 0x30
    R0 = 0x13;          DM(TXTWI8) = R0
    R0 = 0x30;          DM(TXTWI8) = R0
    R8 = EMUCLK
    R0 = 1 | (2 << 6);  DM(TWIMCTL) = R0        # MEN, DCNT 2, transmit
    R1 = MCOM | MERR;   CALL wait
    R9 = EMUCLK
    R0 = R9 - R8;       DM(RES + 7) = R0
    R0 = DM(TWIMCTL);   DM(RES + 0) = R0
    R0 = DM(TWIIRPTL);  DM(RES + 1) = R0
    R0 = 0xFF;          DM(TWIIRPTL) = R0
    # read it back: register address (DCNT 1), then a 1-byte receive
    R0 = 0x13;          DM(TXTWI8) = R0
    R0 = 1 | (1 << 6);  DM(TWIMCTL) = R0
    R1 = MCOM | MERR;   CALL wait
    R0 = 0xFF;          DM(TWIIRPTL) = R0
    R0 = 1 | 4 | (1 << 6);  DM(TWIMCTL) = R0    # MDIR receive
    R1 = MCOM | MERR;   CALL wait
    R0 = DM(TWIFIFOSTAT);  DM(RES + 3) = R0
    R0 = DM(RXTWI8);    DM(RES + 2) = R0
    R0 = 0xFF;          DM(TWIIRPTL) = R0
    # nobody at 0x18: address NAK
    R0 = 0x18;          DM(TWIMADDR) = R0
    R0 = 0;             DM(TXTWI8) = R0
    R0 = 1 | (1 << 6);  DM(TWIMCTL) = R0
    R1 = MCOM | MERR;   CALL wait
    R0 = DM(TWIMSTAT);  DM(RES + 4) = R0
    R0 = DM(TWIIRPTL);  DM(RES + 5) = R0
    R0 = 0xFF;          DM(TWIIRPTL) = R0
    R0 = 0x3E;          DM(TWIMSTAT) = R0       # RW1C
    # TWI pins not routed (SRU2_PBEN2 = 0): no device can answer
    R0 = 0;             DM(SRU2_PBEN2) = R0
    R0 = 0x12;          DM(TWIMADDR) = R0
    R0 = 0x13;          DM(TXTWI8) = R0
    R0 = 1 | (1 << 6);  DM(TWIMCTL) = R0
    R1 = MCOM | MERR;   CALL wait
    R0 = DM(TWIMSTAT);  DM(RES + 6) = R0
    BIT CLR MODE1 0x1000
    IDLE

wait:
    R5 = 1000000
wl: R0 = DM(TWIIRPTL);  R0 = R0 AND R1;  R5 = R5 - 1;  IF EQ RTS
    COMP(R0, R13);  IF EQ JUMP wl
    RTS

.check MEN clears itself and DCNT counted down to 0, 0, 0, 0x3FC1 @ HWR A-251 table A-131
.check write completes with MCOM only, 1, 0x10, 0x30 @ HWR A-257 table A-137
.check AK4951 register read back, 2, 0x30 @ AK4951 datasheet p.72-73 I2C read (address 0010010)
.check RX FIFO held one byte (TWIRXS = 01), 3, 0x4, 0xC @ HWR A-256 table A-136
.check address NAK: TWIANAK, 4, 0x4, 0x4 @ HWR A-252 table A-132
.check address NAK: MERR, 5, 0x20, 0x30 @ HWR A-257 table A-137
.check no TWI pins routed: address NAK, 6, 0x4, 0x4 @ HWR A-246 group C + SM p.81
.checkrange write time: address + 2 data bytes (3 x 9 bits + START + STOP at 100 ticks of 24 CCLK), 7, 67000, 70500 @ HWR A-249 TWIMITR TWIDIV
