# AK4951 playback paths as on the board: SPORT2 B -> DAI_P13 = DAX_DET1 -> IC251 SDTI, SPORT1 A ->
# DAI_P12 = DAX_DET2 -> IC301 SDTI (I2S, 32-bit slots, L first, like Icom's program); the words
# are DC: L = +0.5 FS, R = -0.25 FS. sharc_run --akwin measures the codec pins (volts, AC part):
# IC251 pin 20 SPP/LOUT (-> IC271 -> speaker amp), pin 19 SPN/ROUT; IC301 pin 20 LOUT (BT_AF),
# pin 19 ROUT (USB_AF) [SM p.81]. Line out 0 dBFS = 2.26 Vpp at LVCM gain 0 dB [AK p.16].
.equ RES, 0xC0000
.equ TWIDIV, 0x4400
.equ TWIMITR, 0x4404
.equ TWIMCTL, 0x4414
.equ TWIMSTAT, 0x4418
.equ TWIMADDR, 0x441C
.equ TWIIRPTL, 0x4420
.equ TWIFIFOCTL, 0x4428
.equ TXTWI8, 0x4480
.equ SRU2_PBEN1, 0x1C21
.equ SRU2_PBEN2, 0x1C22
.equ SRU_CLK0, 0x2430
.equ SRU_FS0, 0x2450
.equ SRU_DAT1, 0x2441
.equ SRU_PIN2, 0x2462
.equ SRU_PIN3, 0x2463
.equ SRU_PBEN2, 0x247A
.equ SPCTL1, 0xC01
.equ SPCTL2, 0x400
.equ SPCTL3, 0x401
.equ TXSP1A, 0xC64
.equ TXSP2B, 0x462
.equ RXSP3B, 0x467
.equ MCOM, 0x10
.equ MERR, 0x20
.run -n 400000000 --ak
.run --akwin lo0:251:01=03:200:400 --akwin lo4:251:04=E4:50:150 --akwin dv6:251:13=24:100:200
.run --akwin smh:251:07=34:300:310 --akwin sme:251:07=34:760:800 --akwin um:251:07=14:760:800
.run --akwin mono:251:04=E7:100:150 --akwin spk:251:01=02:100:150 --akwin off:251:00=40:50:150
.run --akwin ic301:301:01=03:200:400
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: 245.76 MHz
    R13 = 0
    R12 = 0x18000000                        # SPCTL DXS_B
    R0 = 0x06318C63;   DM(SRU_CLK0) = R0     # SPORT clocks = DAI_PB04 (BCLK)
    R0 = 0x1AD6B5AD;   DM(SRU_FS0) = R0      # SPORT FS = DAI_PB14 (FRM)
    R0 = 18 << 12;     DM(SRU_DAT1) = R0     # SPORT3_DB_I = DAI_PB19 (DAR_MIC1): frame pacing
    R0 = 0x19;         DM(SRU_PIN3) = R0     # DAI_PB13_I = SPORT2_DB_O (DAX_DET1)
    R0 = 0x16 << 21;   DM(SRU_PIN2) = R0     # DAI_PB12_I = SPORT1_DA_O (DAX_DET2)
    R0 = (1 << 6) | (1 << 12);  DM(SRU_PBEN2) = R0   # pins 12, 13 driven
    R0 = (1 << 24) | (31 << 4) | 0x800 | (1 << 16);  DM(SPCTL3) = R0
    R6 = 0x40000000                         # L = +0.5 FS
    R7 = 0xE0000000                         # R = -0.25 FS
    R0 = (1 << 24) | (31 << 4) | 0x800 | (1 << 16) | (1 << 25);  DM(SPCTL2) = R0
    R0 = 1 | (31 << 4) | 0x800 | (1 << 16) | (1 << 25);  DM(SPCTL1) = R0
    DM(TXSP2B) = R6;  DM(TXSP2B) = R7;  DM(TXSP1A) = R6;  DM(TXSP1A) = R7
    R0 = 0x80 | 12;    DM(TWIMITR) = R0
    R0 = (13 << 8) | 13;  DM(TWIDIV) = R0
    R0 = 0x12;         DM(TWIMADDR) = R0
    CALL bus251
    R4 = 0;  R8 = 0;  CALL twi_wr           # dummy command
    R4 = 0x05;  R8 = 0x5B;  CALL twi_wr     # I2S
    R4 = 0x04;  R8 = 0x24;  CALL twi_wr     # DACL, LVCM 00 (0 dB, 1.3 V)
    R4 = 0x02;  R8 = 0x80;  CALL twi_wr     # SLPSN
    R4 = 0x00;  R8 = 0x44;  CALL twi_wr     # PMVCM, PMDAC
    R4 = 0x01;  R8 = 0x03;  CALL twi_wr     # PMSL, LOSEL: stereo line out      [lo0]
    R9 = 450;  CALL frames
    R4 = 0x04;  R8 = 0xE4;  CALL twi_wr     # LVCM 11: +4 dB                      [lo4]
    R9 = 200;  CALL frames
    R4 = 0x13;  R8 = 0x24;  CALL twi_wr     # DVL 24H: -6 dB (DVOLC: both)        [dv6]
    R9 = 250;  CALL frames
    R4 = 0x07;  R8 = 0x34;  CALL twi_wr     # SMUTE                               [smh, sme]
    R9 = 900;  CALL frames
    R4 = 0x07;  R8 = 0x14;  CALL twi_wr     # SMUTE off                           [um]
    R9 = 900;  CALL frames
    R4 = 0x04;  R8 = 0xE7;  CALL twi_wr     # MONO 11: (L+R)/2                    [mono]
    R9 = 200;  CALL frames
    R4 = 0x04;  R8 = 0xE4;  CALL twi_wr
    R4 = 0x02;  R8 = 0xA0;  CALL twi_wr     # SLPSN, DACS
    R4 = 0x01;  R8 = 0x02;  CALL twi_wr     # LOSEL 0: speaker amp, SPKG 00       [spk]
    R9 = 200;  CALL frames
    R4 = 0x00;  R8 = 0x40;  CALL twi_wr     # PMDAC off                           [off]
    R9 = 200;  CALL frames
    CALL bus301
    R4 = 0;  R8 = 0;  CALL twi_wr           # IC301: dummy command
    R4 = 0x05;  R8 = 0x5B;  CALL twi_wr
    R4 = 0x04;  R8 = 0x24;  CALL twi_wr
    R4 = 0x02;  R8 = 0x80;  CALL twi_wr
    R4 = 0x00;  R8 = 0x44;  CALL twi_wr
    R4 = 0x01;  R8 = 0x03;  CALL twi_wr     #                                     [ic301]
    R9 = 450;  CALL frames
    BIT CLR MODE1 0x1000
    IDLE

bus251:
    R0 = 0;  DM(SRU2_PBEN1) = R0
    R0 = 0x925000;  DM(SRU2_PBEN2) = R0     # SCL/SDAT on DPI_P13/P14
    RTS
bus301:
    R0 = 0x24;  DM(SRU2_PBEN2) = R0         # SDAT2 on DPI_P11
    R0 = 0x25 << 24;  DM(SRU2_PBEN1) = R0   # SCL2 on DPI_P10
    RTS

# one frame: wait for the DAR_MIC1 slots, then the next DAC words on both codecs
frame:
fw1: R0 = DM(SPCTL3);  R0 = R0 AND R12;  COMP(R0, R13);  IF EQ JUMP fw1
    R2 = DM(RXSP3B)
fw2: R0 = DM(SPCTL3);  R0 = R0 AND R12;  COMP(R0, R13);  IF EQ JUMP fw2
    R3 = DM(RXSP3B)
    DM(TXSP2B) = R6;  DM(TXSP2B) = R7
    DM(TXSP1A) = R6;  DM(TXSP1A) = R7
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

.checkak line out L: +0.5 FS x 1.13 V = 0.565 V, lo0, P20, mean, 0.5622, 0.5678 @ AK p.16 + Table 60 (LVCM 00 0 dB)
.checkak line out R: -0.25 FS = -0.2825 V, lo0, P19, mean, -0.2839, -0.2811 @ AK p.16 + Table 60
.checkak LVCM 11 (+4 dB): 0.8955 V, lo4, P20, mean, 0.8910, 0.9000 @ AK Table 60
.checkak DVL 24H (-6.0 dB): 0.4488 V, dv6, P20, mean, 0.4466, 0.4510 @ AK Table 51
.checkak soft mute after 300/fs: -39..-41 dB on the way down (4/fs per 0.5 dB step, GD 29/fs), smh, P20, mean, 0.0065, 0.0110 @ AK p.62 Figure 46 + Table 52
.checkak soft mute complete after 168 x 4/fs, sme, P20, max, 0, 0 @ AK p.62 Table 52
.checkak soft mute released: back to DVL within the same time, um, P20, mean, 0.4466, 0.4510 @ AK p.62 (3)
.checkak MONO 11: (L + R)/2 on LOUT, mono, P20, mean, 0.1116, 0.1128 @ AK Table 50
.checkak MONO 11: (L + R)/2 on ROUT, mono, P19, mean, 0.1116, 0.1128 @ AK Table 50
.checkak speaker amp SPKG 00: (L+R)/2 x 3.37 Vpp / 2, SPP = +half of the BTL output, spk, P20, mean, 0.0525, 0.0531 @ AK p.66 Table 57
.checkak speaker amp: SPN = -half, spk, P19, mean, -0.0531, -0.0525 @ AK p.66 Table 57
.checkak PMDAC off: no output, off, P20, max, 0, 0 @ AK p.79 PMDAC
.checkak IC301 LOUT (BT_AF): 0.565 V, ic301, P20, mean, 0.5622, 0.5678 @ AK p.16 + SM p.81 (IC301 pin 20 -> BT_AF)
.checkak IC301 ROUT (USB_AF): -0.2825 V, ic301, P19, mean, -0.2839, -0.2811 @ AK p.16 + SM p.81 (IC301 pin 19 -> USB_AF)
