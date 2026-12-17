# AK4951 control interface on the board (IC251 on SCL/SDAT = DPI_P13/P14, address 0010010,
# AK4951EN; PDN = PDN_CODEC1 = AMI ADDR3 = FLAG11 with SYSCTL EPDATA = 011): power-up reset and
# the dummy command, register defaults, read-only bits, address auto-increment / roll-over,
# current address read, PDN reset. AK4951 datasheet 014008541-E-01 ("AK p.N"), qemu-machine/src/
# ak4951.c, sharc_run --ak.
.equ RES, 0xC0000
.equ TWIDIV, 0x4400
.equ TWIMITR, 0x4404
.equ TWIMCTL, 0x4414
.equ TWIMSTAT, 0x4418
.equ TWIMADDR, 0x441C
.equ TWIIRPTL, 0x4420
.equ TWIFIFOCTL, 0x4428
.equ TXTWI8, 0x4480
.equ RXTWI8, 0x4488
.equ SRU2_PBEN2, 0x1C22
.equ SYSCTL, 0x30024
.equ MCOM, 0x10
.equ MERR, 0x20
.run -n 20000000 --ak
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: 245.76 MHz as the 705
    R13 = 0
    R0 = DM(SYSCTL);  R1 = 0x600000;  R0 = R0 OR R1;  DM(SYSCTL) = R0   # EPDATA = 011: FLAG15-0 on the AMI pins
    R0 = 0x925000;      DM(SRU2_PBEN2) = R0     # SCL/SDAT on DPI_P13/P14 (IC251)
    R0 = 0x80 | 12;     DM(TWIMITR) = R0
    R0 = (50 << 8) | 50;   DM(TWIDIV) = R0
    R0 = 0x12;          DM(TWIMADDR) = R0
    # 1. power-up: the first command is the dummy command, not acknowledged
    R4 = 0;  R8 = 0;  CALL twi_wr;  DM(RES + 0) = R0
    # 2. after it the part answers: device information and defaults
    R4 = 0x31;  CALL twi_rd;  DM(RES + 1) = R0
    R4 = 0x02;  CALL twi_rd;  DM(RES + 2) = R0
    R4 = 0x05;  CALL twi_rd;  DM(RES + 3) = R0
    R4 = 0x07;  CALL twi_rd;  DM(RES + 4) = R0
    R4 = 0x0C;  CALL twi_rd;  DM(RES + 5) = R0
    R4 = 0x1D;  CALL twi_rd;  DM(RES + 6) = R0
    R4 = 0x1E;  CALL twi_rd;  DM(RES + 7) = R0
    R4 = 0x21;  CALL twi_rd;  DM(RES + 8) = R0
    R4 = 0x10;  CALL twi_rd;  DM(RES + 9) = R0
    # 3. read-only bits
    R4 = 0x00;  R8 = 0xFF;  CALL twi_wr
    R4 = 0x00;  CALL twi_rd;  DM(RES + 10) = R0
    R4 = 0x31;  R8 = 0x00;  CALL twi_wr
    R4 = 0x31;  CALL twi_rd;  DM(RES + 11) = R0
    R4 = 0x07;  R8 = 0xFF;  CALL twi_wr
    R4 = 0x07;  CALL twi_rd;  DM(RES + 12) = R0
    R4 = 0x00;  R8 = 0x00;  CALL twi_wr
    # 4. auto-increment and roll-over after 4FH: read 4FH, 00H in one transfer, then a current
    #    address read gives 01H
    R4 = 0x4F;  R8 = 0x5A;  CALL twi_wr
    R4 = 0x01;  R8 = 0x01;  CALL twi_wr
    R4 = 0x4F;  CALL twi_setaddr
    R0 = 0xFF;  DM(TWIIRPTL) = R0
    R0 = 1 | 4 | (2 << 6);  DM(TWIMCTL) = R0    # receive 2 bytes
    R1 = MCOM | MERR;  CALL wait
    R0 = DM(RXTWI8);  DM(RES + 13) = R0
    R0 = DM(RXTWI8);  DM(RES + 14) = R0
    R0 = 0xFF;  DM(TWIIRPTL) = R0
    R0 = 1 | 4 | (1 << 6);  DM(TWIMCTL) = R0    # current address read
    R1 = MCOM | MERR;  CALL wait
    R0 = DM(RXTWI8);  DM(RES + 15) = R0
    # 5. PDN: FLAG11 low resets the registers; the part does not answer; after PDN high the
    #    dummy command again, then the defaults
    R4 = 0x02;  R8 = 0x07;  CALL twi_wr
    R4 = 0x02;  CALL twi_rd;  DM(RES + 16) = R0
    BIT SET FLAGS 0x400000                      # FLG11 = 1 before the output enable
    BIT SET FLAGS 0x800000                      # FLG11O
    BIT CLR FLAGS 0x400000                      # PDN_CODEC1 low
    R4 = 0x02;  CALL twi_setaddr;  R0 = DM(TWIMSTAT);  DM(RES + 17) = R0
    BIT SET FLAGS 0x400000                      # PDN_CODEC1 high
    R4 = 0;  R8 = 0;  CALL twi_wr;  DM(RES + 18) = R0
    R4 = 0x02;  CALL twi_rd;  DM(RES + 19) = R0
    R4 = 0x01;  CALL twi_rd;  DM(RES + 20) = R0
    BIT CLR MODE1 0x1000
    IDLE

# write R8 to register R4; R0 = TWIMSTAT after the transfer
twi_wr:
    R0 = 0x11;  DM(TWIFIFOCTL) = R0         # flush the TX FIFO (a NAKed transfer leaves bytes)
    R0 = 0x10;  DM(TWIFIFOCTL) = R0
    R0 = 0x3E;  DM(TWIMSTAT) = R0
    R0 = 0xFF;  DM(TWIIRPTL) = R0
    DM(TXTWI8) = R4
    DM(TXTWI8) = R8
    R0 = 1 | (2 << 6);  DM(TWIMCTL) = R0
    R1 = MCOM | MERR;  CALL wait
    R0 = DM(TWIMSTAT)
    RTS

# register address phase only (DCNT 1)
twi_setaddr:
    R0 = 0x11;  DM(TWIFIFOCTL) = R0
    R0 = 0x10;  DM(TWIFIFOCTL) = R0
    R0 = 0x3E;  DM(TWIMSTAT) = R0
    R0 = 0xFF;  DM(TWIIRPTL) = R0
    DM(TXTWI8) = R4
    R0 = 1 | (1 << 6);  DM(TWIMCTL) = R0
    R1 = MCOM | MERR;  CALL wait
    RTS

# random address read of register R4 -> R0
twi_rd:
    CALL twi_setaddr
    R0 = 0x12;  DM(TWIFIFOCTL) = R0         # flush RX
    R0 = 0x10;  DM(TWIFIFOCTL) = R0
    R0 = 0xFF;  DM(TWIIRPTL) = R0
    R0 = 1 | 4 | (1 << 6);  DM(TWIMCTL) = R0
    R1 = MCOM | MERR;  CALL wait
    R0 = DM(RXTWI8)
    RTS

wait:
    R5 = 1000000
wl: R0 = DM(TWIIRPTL);  R0 = R0 AND R1;  R5 = R5 - 1;  IF EQ RTS
    COMP(R0, R13);  IF EQ JUMP wl
    RTS

.check dummy command after power-up: address not acknowledged (TWIANAK), 0, 0x4, 0x4 @ AK p.36 Figure 24/25 + HWR A-252
.check device information 31H = C1H (AK4951 rev C), 1, 0xC1 @ AK p.91
.check default 02H = 06H (MGAIN +18 dB), 2, 0x06 @ AK p.81
.check default 05H = 52H (PLL3-0 0101, DIF 10), 3, 0x52 @ AK p.82
.check default 07H = 14H (DVOLC, IVOLC), 4, 0x14 @ AK p.83
.check default 0CH = E1H (REF +30 dB), 5, 0xE1 @ AK p.85
.check default 1DH = 03H (PFSDO, ADCPF), 6, 0x03 @ AK p.89
.check default HPF2 F1A low byte 1EH = B0H (0x1FB0), 7, 0xB0 @ AK p.90
.check default HPF2 F1B high byte 21H = 20H (0x209F), 8, 0x20 @ AK p.90
.check reserved 10H reads 80H, 9, 0x80 @ AK p.77
.check 00H written FFH: bits 4-3 read only (0), 10, 0xE7 @ AK p.79
.check 31H is read only, 11, 0xC1 @ AK p.91
.check 07H written FFH: THDET / bits 3,1,0 read only, 12, 0xB4 @ AK p.83
.check 2-byte read from 4FH: 4FH, 13, 0x5A @ AK p.73
.check then rolls over to 00H, 14, 0x00 @ AK p.73 (roll over after 4FH)
.check current address read continues at 01H, 15, 0x01 @ AK p.73 2-1
.check 02H written 07H before the PDN reset, 16, 0x07 @ AK p.81
.check PDN low: the part does not answer (TWIANAK), 17, 0x4, 0x4 @ AK p.36 + p.78 note 49 + SM p.81 PDN_CODEC1
.check PDN high: the dummy command again (TWIANAK), 18, 0x4, 0x4 @ AK p.36
.check PDN reset brought 02H back to its default 06H, 19, 0x06 @ AK p.78 note 49
.check PDN reset brought 01H back to 00H, 20, 0x00 @ AK p.80
