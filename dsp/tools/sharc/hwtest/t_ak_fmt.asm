# AK4951 IC251: audio interface format and clock modes against the board's clocks (MCKI = MCLK
# 12.288 MHz = 256 fs, BICK = BCLK 64 fs, LRCK = FRM 48 kHz from the FPGA [SM p.81]); the DSP
# sends DC words L = +0.5 FS, R = -0.25 FS on SPORT2 B in I2S (32-bit slots, L first). A wrong
# setting gives wrong or no audio on LOUT (pin 20) / ROUT (pin 19), as on the chip.
.equ TWIDIV, 0x4400
.equ TWIMITR, 0x4404
.equ TWIMCTL, 0x4414
.equ TWIMSTAT, 0x4418
.equ TWIMADDR, 0x441C
.equ TWIIRPTL, 0x4420
.equ TWIFIFOCTL, 0x4428
.equ TXTWI8, 0x4480
.equ SRU2_PBEN2, 0x1C22
.equ SRU_CLK0, 0x2430
.equ SRU_FS0, 0x2450
.equ SRU_DAT1, 0x2441
.equ SRU_PIN3, 0x2463
.equ SRU_PBEN2, 0x247A
.equ SPCTL2, 0x400
.equ SPCTL3, 0x401
.equ TXSP2B, 0x462
.equ RXSP3B, 0x467
.equ MCOM, 0x10
.equ MERR, 0x20
.run -n 400000000 --ak
.run --akwin i2s:251:01=03:200:400 --akwin msb:251:05=5A:100:200 --akwin lsb24:251:05=58:100:200
.run --akwin lock:251:01=07:40:90 --akwin pll:251:01=07:150:300 --akwin pll32:251:05=2B:60:150
.run --akwin ms:251:01=0B:60:150 --akwin fs32:251:06=0A:60:150 --akwin back:251:06=0B:150:250
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0
    R13 = 0
    R12 = 0x18000000
    R0 = 0x06318C63;   DM(SRU_CLK0) = R0
    R0 = 0x1AD6B5AD;   DM(SRU_FS0) = R0
    R0 = 18 << 12;     DM(SRU_DAT1) = R0
    R0 = 0x19;         DM(SRU_PIN3) = R0
    R0 = 1 << 12;      DM(SRU_PBEN2) = R0
    R0 = (1 << 24) | (31 << 4) | 0x800 | (1 << 16);  DM(SPCTL3) = R0
    R6 = 0x40000000
    R7 = 0xE0000000
    R0 = (1 << 24) | (31 << 4) | 0x800 | (1 << 16) | (1 << 25);  DM(SPCTL2) = R0
    DM(TXSP2B) = R6;  DM(TXSP2B) = R7
    R0 = 0x925000;     DM(SRU2_PBEN2) = R0
    R0 = 0x80 | 12;    DM(TWIMITR) = R0
    R0 = (13 << 8) | 13;  DM(TWIDIV) = R0
    R0 = 0x12;         DM(TWIMADDR) = R0
    R4 = 0;  R8 = 0;  CALL twi_wr           # dummy command
    R4 = 0x05;  R8 = 0x5B;  CALL twi_wr     # EXT slave, DIF 11 (I2S)
    R4 = 0x04;  R8 = 0x24;  CALL twi_wr
    R4 = 0x02;  R8 = 0x80;  CALL twi_wr
    R4 = 0x00;  R8 = 0x44;  CALL twi_wr
    R4 = 0x01;  R8 = 0x03;  CALL twi_wr     # [i2s]
    R9 = 450;  CALL frames
    R4 = 0x05;  R8 = 0x5A;  CALL twi_wr     # DIF 10: MSB justified against the SPORT's I2S [msb]
    R9 = 250;  CALL frames
    R4 = 0x05;  R8 = 0x58;  CALL twi_wr     # DIF 00: SDTI 24-bit LSB justified [lsb24]
    R9 = 250;  CALL frames
    R4 = 0x05;  R8 = 0x3B;  CALL twi_wr     # PLL3-0 0011 (BICK 64 fs), DIF 11
    R4 = 0x01;  R8 = 0x07;  CALL twi_wr     # PMPLL: PLL slave mode [lock, pll]
    R9 = 350;  CALL frames
    R4 = 0x05;  R8 = 0x2B;  CALL twi_wr     # PLL3-0 0010 (BICK 32 fs): wrong [pll32]
    R9 = 200;  CALL frames
    R4 = 0x05;  R8 = 0x5B;  CALL twi_wr
    R4 = 0x01;  R8 = 0x0B;  CALL twi_wr     # PMPLL 0, M/S 1: EXT master mode [ms]
    R9 = 200;  CALL frames
    R4 = 0x01;  R8 = 0x03;  CALL twi_wr
    R4 = 0x06;  R8 = 0x0A;  CALL twi_wr     # FS3-0 1010 (32 kHz) with LRCK 48 kHz [fs32]
    R9 = 200;  CALL frames
    R4 = 0x06;  R8 = 0x0B;  CALL twi_wr     # FS 48 kHz again [back]
    R9 = 300;  CALL frames
    BIT CLR MODE1 0x1000
    IDLE

frame:
fw1: R0 = DM(SPCTL3);  R0 = R0 AND R12;  COMP(R0, R13);  IF EQ JUMP fw1
    R2 = DM(RXSP3B)
fw2: R0 = DM(SPCTL3);  R0 = R0 AND R12;  COMP(R0, R13);  IF EQ JUMP fw2
    R3 = DM(RXSP3B)
    DM(TXSP2B) = R6;  DM(TXSP2B) = R7
    RTS

frames:
    CALL frame
    R9 = R9 - 1
    IF NE JUMP frames
    RTS

twi_wr:
    R0 = 0x11;  DM(TWIFIFOCTL) = R0
    R0 = 0x10;  DM(TWIFIFOCTL) = R0
    R0 = 0x3E;  DM(TWIMSTAT) = R0
    R0 = 0xFF;  DM(TWIIRPTL) = R0
    DM(TXTWI8) = R4
    DM(TXTWI8) = R8
    R0 = 1 | (2 << 6);  DM(TWIMCTL) = R0
tw: CALL frame
    R0 = DM(TWIIRPTL);  R1 = MCOM | MERR;  R0 = R0 AND R1;  COMP(R0, R13);  IF EQ JUMP tw
    RTS

.checkak EXT slave, I2S on both sides: LOUT = +0.5 FS = 0.565 V, i2s, P20, mean, 0.5622, 0.5678 @ AK p.34 Table 12/13 + p.38 Table 20
.checkak EXT slave, I2S: ROUT = -0.2825 V, i2s, P19, mean, -0.2839, -0.2811 @ AK p.38 Table 20
.checkak DIF 10 (MSB justified, Lch = LRCK high) against I2S words: Lch = the R slot one bit early = +0.875 FS, msb, P20, mean, 0.9839, 0.9937 @ AK p.38-39 Figure 29/30 + HWR 11 I2S L_FIRST
.checkak DIF 10: Rch = the L slot one bit early = +0.25 FS, msb, P19, mean, 0.2811, 0.2839 @ AK p.38-39 Figure 29/30
.checkak DIF 00 (SDTI 24-bit LSB justified): the low bits of the slots = 0, lsb24, P20, max, 0, 0 @ AK p.38 Figure 27
.checkak PLL slave (BICK 64 fs reference): no output until the PLL locks (2 ms), lock, P20, max, 0, 0 @ AK p.30 Table 6 + p.98
.checkak PLL slave locked: LOUT 0.565 V, pll, P20, mean, 0.5622, 0.5678 @ AK p.33 + Table 9
.checkak PLL3-0 = 0010 (32 fs) with the board's 64 fs BICK: no audio, pll32, P20, max, 0, 0 @ AK Table 6
.checkak M/S = 1: the codec would drive LRCK / BICK against the FPGA: no audio [G], ms, P20, max, 0, 0 @ AK p.29 Table 4 + SM p.81 (BCLK / FRM from the FPGA)
.checkak FS3-0 = 32 kHz with 256 fs MCKI = 48 kHz LRCK: no audio [G], fs32, P20, max, 0, 0 @ AK p.34 Table 12/13
.checkak FS 48 kHz again: LOUT 0.565 V, back, P20, mean, 0.5622, 0.5678 @ AK Table 13
