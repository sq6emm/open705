# SPI mode fault / multimaster error (HWR rev 1.1 16-32, SPISTAT A-118 MME, SPIDMAC A-116 SPIMME):
# an enabled master whose SPI_DS_I is low; ISSEN enables the detection.
.equ RES, 0xC0000
.run -n 20000
.org 0x8C100
start:
    R0 = 0x00020062;  DM(0x1C00) = R0            # SRU2_INPUT0: SPI_DS_I = LOW (code 0)
    R0 = 0x5201;      DM(0x1000) = R0            # master without ISSEN
    R0 = DM(0x1002);  DM(RES + 0) = R0
    R0 = 0;           DM(0x1000) = R0
    R0 = 0x5211;      DM(0x1000) = R0            # master with ISSEN
    R0 = DM(0x1002);  DM(RES + 1) = R0
    R0 = DM(0x1084);  DM(RES + 2) = R0
    R0 = IRPTL;       DM(RES + 3) = R0
    R0 = 2;           DM(0x1002) = R0            # RW1C
    R0 = DM(0x1002);  DM(RES + 4) = R0
    BIT CLR MODE1 0x1000
    IDLE

.check no ISSEN: no multimaster error, 0, 0, 2 @ HWR A-115 ISSEN
.check ISSEN and SPI_DS_I low: SPISTAT.MME, 1, 2, 2 @ HWR 16-32 + A-118
.check SPIDMAC.SPIMME, 2, 0x800, 0x800 @ HWR A-116
.check SPI interrupt (SPIHI = P1I, IRPTL bit 12), 3, 0x1000, 0x1000 @ HWR 16-32 + A-14 table A-6
.check MME is RW1C, 4, 0, 2 @ HWR A-118
