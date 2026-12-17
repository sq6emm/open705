# AK4951 IC251 record path as on the board: a 1 kHz tone of 0.05 V peak on RIN1 (the MIC jack
# input, SM p.81) -> MIC-Amp -> ADC -> HPF1 -> (programmable filters) -> SDTO = DAR_MIC1 = DAI_P19,
# read by SPORT3 B (I2S, 32-bit slots on the FPGA's BCLK / FRM like Icom's program). The program
# measures the R / L peaks of the received words and the ADC initialisation time.
# Expected peak: 0.05 V x MGAIN / (0.9 x 2.3 Vpp / 2) of full scale (AK p.15 note 13, Table 24).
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
.equ SRU_CLK0, 0x2430
.equ SRU_FS0, 0x2450
.equ SRU_DAT1, 0x2441
.equ SPCTL3, 0x401
.equ RXSP3B, 0x467
.equ MCOM, 0x10
.equ MERR, 0x20
.run -n 400000000 --ak --ain 251:RIN1:1000:0.05
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: 245.76 MHz
    R13 = 0
    R12 = 0x18000000                        # SPCTL DXS_B
    R0 = 0x06318C63;   DM(SRU_CLK0) = R0     # SPORT clocks = DAI_PB04 (BCLK)
    R0 = 0x1AD6B5AD;   DM(SRU_FS0) = R0      # SPORT FS = DAI_PB14 (FRM)
    R0 = 18 << 12;     DM(SRU_DAT1) = R0     # SPORT3_DB_I = DAI_PB19 (DAR_MIC1)
    R0 = (1 << 24) | (31 << 4) | 0x800 | (1 << 16);  DM(SPCTL3) = R0   # B on, 32 bit, I2S, L first
    R0 = 0x925000;     DM(SRU2_PBEN2) = R0   # TWI on SCL/SDAT (IC251)
    R0 = 0x80 | 12;    DM(TWIMITR) = R0
    R0 = (13 << 8) | 13;  DM(TWIDIV) = R0    # ~390 kHz
    R0 = 0x12;         DM(TWIMADDR) = R0
    R4 = 0;  R8 = 0;  CALL twi_wr           # dummy command (AK p.36)
    R4 = 0x05;  R8 = 0x5B;  CALL twi_wr     # I2S (DIF 11), as Icom
    R4 = 0x1D;  R8 = 0x02;  CALL twi_wr     # PFSDO = 0: SDTO = ADC + HPF1
    # A: PMVCM + PMADL + PMADR, MGAIN default +18 dB: init cycle 1059/fs, then the tone
    R4 = 0x00;  R8 = 0x43;  CALL twi_wr
    R11 = 0
ca: CALL frame;  R11 = R11 + 1;  R0 = PASS R3;  IF EQ JUMP ca
    DM(RES + 0) = R11
    R9 = 200;  CALL peaks;  DM(RES + 1) = R10;  DM(RES + 2) = R14
    # B: PMADL = 0 (mono R): both channels carry Rch (AK Table 21)
    R4 = 0x00;  R8 = 0x42;  CALL twi_wr
    R9 = 100;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 3) = R10;  DM(RES + 4) = R14
    # C: MGAIN +30 dB (1010): 1.53 x full scale, the ADC clips
    R4 = 0x02;  R8 = 0x42;  CALL twi_wr
    R9 = 100;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 5) = R10
    # D: back to +18 dB; programmable filter block on, IVOL -6 dB (81H), SDTO from it
    R4 = 0x02;  R8 = 0x06;  CALL twi_wr
    R4 = 0x0D;  R8 = 0x81;  CALL twi_wr     # IVL (IVOLC = 1: both), written with PMPFIL = 0
    R4 = 0x1D;  R8 = 0x03;  CALL twi_wr     # PFSDO = 1, ADCPF = 1
    R4 = 0x00;  R8 = 0xC2;  CALL twi_wr     # PMPFIL
    R9 = 100;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 6) = R10
    # E: HPF2 fc = 2 kHz (A = 0x1C47, B = 0x2772 = -0.76732): a 1 kHz tone x 0.4456
    R4 = 0x0D;  R8 = 0x91;  CALL twi_wr     # IVOL 0 dB (soft transition 16 x 4/fs)
    R4 = 0x1E;  R8 = 0x47;  CALL twi_wr
    R4 = 0x1F;  R8 = 0x1C;  CALL twi_wr
    R4 = 0x20;  R8 = 0x72;  CALL twi_wr
    R4 = 0x21;  R8 = 0x27;  CALL twi_wr
    R4 = 0x1C;  R8 = 0x01;  CALL twi_wr     # HPF
    R9 = 200;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 7) = R10
    # F: HPF2 off, EQ2 as a notch at 1 kHz (K = -1, fb 200 Hz): A = -106, B = 16034, C = -7980
    R4 = 0x1C;  R8 = 0x00;  CALL twi_wr
    R4 = 0x38;  R8 = 0x96;  CALL twi_wr
    R4 = 0x39;  R8 = 0xFF;  CALL twi_wr
    R4 = 0x3A;  R8 = 0xA2;  CALL twi_wr
    R4 = 0x3B;  R8 = 0x3E;  CALL twi_wr
    R4 = 0x3C;  R8 = 0xD4;  CALL twi_wr
    R4 = 0x3D;  R8 = 0xE0;  CALL twi_wr
    R4 = 0x30;  R8 = 0x02;  CALL twi_wr     # EQ2
    R9 = 2000;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 8) = R10
    # F2: EQ2 as a peak (K = +1: A = +106): x 2 at 1 kHz; then the common gain EQ2G 20H
    #     (EQG_DATA 131 / 256) through EQC2: x (1 + 0.5117)
    R4 = 0x30;  R8 = 0x00;  CALL twi_wr
    R4 = 0x38;  R8 = 0x6A;  CALL twi_wr
    R4 = 0x39;  R8 = 0x00;  CALL twi_wr
    R4 = 0x30;  R8 = 0x02;  CALL twi_wr
    R9 = 2000;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 14) = R10
    R4 = 0x16;  R8 = 0x80;  CALL twi_wr     # EQ2G 20H, EQ2T 256/fs
    R4 = 0x15;  R8 = 0x02;  CALL twi_wr     # EQC2
    R9 = 600;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 15) = R10
    # G: EQ off; MGR FFH (x 255/128, +5.99 dB): 0.7645 FS = -2.33 dBFS; ALC on (LMTH 000:
    #    limiter -2.5 dBFS, recovery counter reset -4.1 dBFS), REF +6 dB
    R4 = 0x30;  R8 = 0x00;  CALL twi_wr
    R4 = 0x0C;  R8 = 0xA1;  CALL twi_wr     # REF +6 dB
    R4 = 0x11;  R8 = 0xFF;  CALL twi_wr     # MGR (Rch sensitivity correction)
    R4 = 0x0B;  R8 = 0x20;  CALL twi_wr     # ALC
    R9 = 12000;  CALL frames
    R9 = 400;  CALL peaks;  DM(RES + 9) = R10
    R4 = 0x0F;  CALL twi_rd;  DM(RES + 10) = R0   # VOL during ALC
    # H: ALC off, MGR 80H; CM1-0 = 01 (384 fs) with the board's 256 fs MCKI: no audio
    R4 = 0x0B;  R8 = 0x00;  CALL twi_wr
    R4 = 0x11;  R8 = 0x80;  CALL twi_wr
    R4 = 0x06;  R8 = 0x4B;  CALL twi_wr
    R9 = 100;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 11) = R10
    R4 = 0x06;  R8 = 0x0B;  CALL twi_wr
    R9 = 100;  CALL frames
    R9 = 200;  CALL peaks;  DM(RES + 12) = R10
    # I: ADRST1-0 = 11: init cycle 135/fs after PMADL/R rise again
    R4 = 0x00;  R8 = 0xC0;  CALL twi_wr
    R4 = 0x09;  R8 = 0xC0;  CALL twi_wr
    R9 = 60;  CALL frames                   # the delay lines run empty
    R4 = 0x00;  R8 = 0xC3;  CALL twi_wr
    R11 = 0
ci: CALL frame;  R11 = R11 + 1;  R0 = PASS R3;  IF EQ JUMP ci
    DM(RES + 13) = R11
    BIT CLR MODE1 0x1000
    IDLE

# one frame: R2 = L, R3 = R of DAR_MIC1
frame:
fw1: R0 = DM(SPCTL3);  R0 = R0 AND R12;  COMP(R0, R13);  IF EQ JUMP fw1
    R2 = DM(RXSP3B)
fw2: R0 = DM(SPCTL3);  R0 = R0 AND R12;  COMP(R0, R13);  IF EQ JUMP fw2
    R3 = DM(RXSP3B)
    RTS

# R9 frames
frames:
    CALL frame
    R9 = R9 - 1
    IF NE JUMP frames
    RTS

# R9 frames: R10 = max |R|, R14 = max |L| (32-bit words, sample << 8)
peaks:
    R10 = 0;  R14 = 0
pk: CALL frame
    R0 = ABS R3;  R10 = MAX(R10, R0)
    R0 = ABS R2;  R14 = MAX(R14, R0)
    R9 = R9 - 1
    IF NE JUMP pk
    RTS

# write R8 to register R4 while the frames go on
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

# random address read of R4 -> R0
twi_rd:
    R0 = 0x13;  DM(TWIFIFOCTL) = R0
    R0 = 0x10;  DM(TWIFIFOCTL) = R0
    R0 = 0xFF;  DM(TWIIRPTL) = R0
    DM(TXTWI8) = R4
    R0 = 1 | (1 << 6);  DM(TWIMCTL) = R0
tr1: CALL frame
    R0 = DM(TWIIRPTL);  R1 = MCOM | MERR;  R0 = R0 AND R1;  COMP(R0, R13);  IF EQ JUMP tr1
    R0 = 0xFF;  DM(TWIIRPTL) = R0
    R0 = 1 | 4 | (1 << 6);  DM(TWIMCTL) = R0
tr2: CALL frame
    R0 = DM(TWIIRPTL);  R1 = MCOM | MERR;  R0 = R0 AND R1;  COMP(R0, R13);  IF EQ JUMP tr2
    R0 = DM(RXTWI8)
    RTS

.checkrange ADC initialisation 1059/fs (ADRST 00) + group delay 17/fs until the first sample, 0, 1070, 1090 @ AK p.37 Table 19 + p.19 GD
.checkrange MGAIN +18 dB: 0.05 V -> 0.3837 FS peak (+-1.5 %), 1, 0x30BD0000, 0x31AF0000 @ AK p.15 note 13 + Table 24
.checkrange Lch (LIN1 open on the board) silent, 2, 0, 0x100 @ SM p.81 + AK Table 21
.checkrange mono (PMADL 0, PMADR 1): R, 3, 0x30BD0000, 0x31AF0000 @ AK Table 21
.checkrange mono: L carries the R input, 4, 0x30BD0000, 0x31AF0000 @ AK Table 21
.checkrange MGAIN +30 dB: the ADC output clips at full scale, 5, 0x7FFF0000, 0x7FFFFF00 @ AK Table 24 + p.15
.checkrange IVOL 81H (-6.0 dB) in the filter block: 0.1923 FS, 6, 0x18600000, 0x18E50000 @ AK Table 46 + p.44 Figure 36
.checkrange HPF2 fc 2 kHz (F1A/F1B per the formula): 1 kHz x 0.4456 = 0.1710 FS, 7, 0x15A00000, 0x16200000 @ AK p.48 (1) + p.52 note 40
.checkrange EQ2 notch at 1 kHz (K = -1): below 2 % of 0.3837 FS, 8, 0, 0x00FB0000 @ AK p.51 (5)
.checkrange EQ2 peak (K = +1): 1 kHz x 2 = 0.768 FS, 14, 0x60E50000, 0x63D70000 @ AK p.51 (5) H = 1 + h2
.checkrange EQ2 with the common gain EQ2G 20H (EQC2): x (1 + 131/256) = 0.581 FS, 15, 0x49360000, 0x4B850000 @ AK p.52 Figure 42 + Table 33
.checkrange ALC limiter at -2.5 dBFS (16 steps of 0.02548 dB), no recovery above -4.1 dBFS: 0.62..0.75 FS, 9, 0x4F000000, 0x5FF00000 @ AK p.55 Table 36/37 + p.56
.checkrange VOL during ALC (A0H = 0 dB, 0.75 dB steps): -1.5 .. 0 dB, 10, 0x9C, 0x9F @ AK p.57 Table 43
.checkrange CM1-0 = 01 (MCKI 384 fs) with the board's 12.288 MHz = 256 fs: no ADC data, 11, 0, 0 @ AK p.34 Table 12
.checkrange CM1-0 = 00 again: the tone is back (0.3837 FS), 12, 0x30BD0000, 0x31AF0000 @ AK Table 12
.checkrange ADRST1-0 = 11: initialisation 135/fs + 17/fs + 4/fs (filter block), 13, 150, 170 @ AK Table 19 + p.19
