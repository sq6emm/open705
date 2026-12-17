# ADSP-21478 internal memory map (data sheet rev E table 4 p.7, 3 Mbit): SRAM at normal words
# 0x92000-0x99FFF (block 0), 0xB2000-0xB9FFF (1), 0xC0000-0xC3FFF (2), 0xE0000-0xE3FFF (3); ROM
# (reserved on the 21478, table 4 note 1) at 0x80000-0x8FFFF / 0xA0000-0xAFFFF; everything else in
# the four blocks reserved. The HWR / PGR define no response to these addresses (PGR 7-3, 7-10;
# the only illegal-access detection is IIRA / U64MA, PGR 7-25): the model ignores writes, reads 0,
# raises nothing, and fetches zero words (NOP) there.
.equ RES, 0xC0000
.run -n 20000
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: 245.76 MHz
    R1 = 0x12345678
    DM(0x9A000) = R1;  R0 = DM(0x9A000);  DM(RES + 0) = R0       # block 0, after the SRAM
    DM(0x80010) = R1;  R0 = DM(0x80010);  DM(RES + 1) = R0       # block 0 ROM
    DM(0x99FFF) = R1;  R0 = DM(0x99FFF);  DM(RES + 2) = R0       # last SRAM word of block 0
    DM(0x91FFF) = R1;  R0 = DM(0x91FFF);  DM(RES + 3) = R0       # block 0, before the SRAM
    DM(0x92000) = R1;  R0 = DM(0x92000);  DM(RES + 4) = R0       # first SRAM word of block 0
    DM(0xB1FFF) = R1;  R0 = DM(0xB1FFF);  DM(RES + 5) = R0       # block 1 reserved
    DM(0xB9FFF) = R1;  R0 = DM(0xB9FFF);  DM(RES + 6) = R0       # block 1 SRAM
    DM(0xA8000) = R1;  R0 = DM(0xA8000);  DM(RES + 7) = R0       # block 1 ROM
    DM(0xC4000) = R1;  R0 = DM(0xC4000);  DM(RES + 8) = R0       # block 2 after the SRAM
    DM(0xE3FFF) = R1;  R0 = DM(0xE3FFF);  DM(RES + 9) = R0       # block 3 last SRAM word
    DM(0xE4000) = R1;  R0 = DM(0xE4000);  DM(RES + 10) = R0      # block 3 reserved
    DM(0x134000) = R1; R0 = DM(0x134000); DM(RES + 11) = R0      # short word alias, reserved
    DM(0x133FFF) = R1; R0 = DM(0x133FFF); DM(RES + 12) = R0      # short word alias, SRAM
    R2 = 0x11111111;  R3 = 0x22222222
    DM(0x4D000) = R2 (LW);  R4 = DM(0x4D000) (LW)                # long word alias, reserved
    DM(RES + 13) = R4;  DM(RES + 14) = R5
    # code fetched from reserved 48-bit space (0xAAAAA-0xABFFF) is zero words: NOPs up to the
    # block 1 SRAM at 0xAC000
    R6 = 0
    JUMP 0xABFF0
back:
    DM(RES + 15) = R6
    R0 = IRPTL;  DM(RES + 16) = R0
    R0 = STKYX;  DM(RES + 17) = R0
    IDLE

.org 0xAC000
    R6 = 0x600D
    JUMP back

.check block 0 reserved (0x9A000) reads 0 after a write, 0, 0 @ DS table 4 p.7
.check block 0 ROM (0x80010) is not writable, 1, 0 @ DS table 4 p.7 + PGR 7-10
.check block 0 SRAM last word 0x99FFF, 2, 0x12345678 @ DS table 4 p.7
.check block 0 reserved before the SRAM (0x91FFF), 3, 0 @ DS table 4 p.7
.check block 0 SRAM first word 0x92000, 4, 0x12345678 @ DS table 4 p.7
.check block 1 reserved (0xB1FFF), 5, 0 @ DS table 4 p.7
.check block 1 SRAM last word 0xB9FFF, 6, 0x12345678 @ DS table 4 p.7
.check block 1 ROM (0xA8000), 7, 0 @ DS table 4 p.7
.check block 2 reserved after the SRAM (0xC4000), 8, 0 @ DS table 4 p.7
.check block 3 SRAM last word 0xE3FFF, 9, 0x12345678 @ DS table 4 p.7
.check block 3 reserved (0xE4000), 10, 0 @ DS table 4 p.7
.check short word 0x134000 (reserved), 11, 0 @ DS table 4 p.7
.check short word 0x133FFF (SRAM), 12, 0x5678 @ DS table 4 p.7
.check long word 0x4D000 (reserved) even word, 13, 0 @ DS table 4 p.7
.check long word 0x4D000 (reserved) odd word, 14, 0 @ DS table 4 p.7
.check fetch through reserved 48-bit space (NOPs) reaches the SRAM, 15, 0x600D @ DS table 4 p.7
.check no interrupt for reserved / ROM accesses (IICDI clear), 16, 0, 0x4 @ PGR 7-25 + table B-2
.check no IIRA / U64MA, 17, 0, 0x180000 @ PGR A STKYx
