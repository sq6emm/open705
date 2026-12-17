# SPORT companding (G.711), data-dependent frame sync, frame sync error, PCG as the frame clock
# (HWR rev 1.1 ch. 11 "Companding" 11-16, SPCTLx A-160..A-164, 11-11 FSDIV, SPERRCTLx A-172,
# PCG ch. 15 / A-153 tables A-96 / A-97, SRU groups A / C).
.equ RES, 0xC0000
.equ SPCTL0, 0xC00
.equ SPCTL1, 0xC01
.equ DIV0, 0xC02
.equ SPMCTL1, 0xC17
.equ TXSP0A, 0xC60
.equ RXSP1A, 0xC65
.equ SPEN, 1
.equ MULAW, 4
.equ ALAW, 6
.equ ICLK, 0x400
.equ IFS, 0x4000
.equ DIFS, 0x8000
.equ SPTRAN, 0x2000000
.run -n 600000
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0                 # 245.76 MHz
    R13 = 0
    R12 = 0xC0000000
    R0 = 2 | (31 << 16);   DM(DIV0) = R0
    R0 = 0x1000;           DM(SPMCTL1) = R0      # SPL loop-back pair
    # mu-law: 14-bit linear 0x1000 -> 8 bits -> 4191
    R0 = SPEN | (7 << 4) | MULAW;                       DM(SPCTL1) = R0
    R0 = SPEN | (7 << 4) | MULAW | ICLK | IFS | DIFS | SPTRAN;   DM(SPCTL0) = R0
    R0 = 0x1000;  DM(TXSP0A) = R0
    CALL rx;  R0 = DM(RXSP1A);  DM(RES + 0) = R0
    R0 = 0;  DM(SPCTL0) = R0;  DM(SPCTL1) = R0
    # A-law: 13-bit 1000 -> 1008, -1000 -> -1008
    R0 = SPEN | (7 << 4) | ALAW;                        DM(SPCTL1) = R0
    R0 = SPEN | (7 << 4) | ALAW | ICLK | IFS | DIFS | SPTRAN;    DM(SPCTL0) = R0
    R0 = 1000;  DM(TXSP0A) = R0
    R0 = -1000; DM(TXSP0A) = R0
    CALL rx;  R0 = DM(RXSP1A);  DM(RES + 1) = R0
    CALL rx;  R0 = DM(RXSP1A);  DM(RES + 2) = R0
    R0 = 0;  DM(SPCTL0) = R0;  DM(SPCTL1) = R0
    # DIFS = 0: a master transmitter with an empty buffer sends no frame (no underflow)
    R0 = 2 | (31 << 16);   DM(0x402) = R0
    R0 = SPEN | (31 << 4) | ICLK | IFS | SPTRAN;    DM(0x400) = R0
    LCNTR = 4000, DO d1 UNTIL LCE
d1: NOP
    R0 = DM(0x400);  DM(RES + 3) = R0
    R0 = 0x55;       DM(0x460) = R0               # one word: one frame
    LCNTR = 4000, DO d2 UNTIL LCE
d2: NOP
    R0 = DM(0x400);  DM(RES + 4) = R0
    # frame sync error: SLEN 16 > FSDIV 8 with FSERR_EN
    R0 = 2 | (8 << 16);    DM(0x802) = R0
    R0 = 4;                DM(0x818) = R0         # SPERRCTL4 FSERR_EN
    R0 = SPEN | (15 << 4) | ICLK | IFS | DIFS | SPTRAN;   DM(0x800) = R0
    LCNTR = 2000, DO d3 UNTIL LCE
d3: NOP
    R0 = DM(0x818);   DM(RES + 5) = R0
    R0 = DM(0x2300);  DM(RES + 6) = R0
    R0 = IRPTL;       DM(RES + 7) = R0
    # PCG A as SPORT6's clock and frame sync (CLKIN / 256 = 48 kHz)
    R0 = 0x3DEF7800 | 0x1C;   DM(0x2435) = R0     # SRU_CLK5: SPORT6_CLK_I = PCG_CLKA_O
    R0 = 0x3C0 | 0x1C;        DM(0x2454) = R0     # SRU_FS4: SPORT6_FS_I = PCG_FSA_O
    R0 = SPEN | (31 << 4) | SPTRAN;   DM(0x4800) = R0   # slave transmitter, empty buffer
    LCNTR = 12000, DO d4 UNTIL LCE
d4: NOP
    R0 = DM(0x4800);  DM(RES + 8) = R0            # PCG off: no frame, no underflow
    R0 = 4;           DM(0x24C1) = R0             # PCG_CTLA1: CLKDIV 4, CLKIN source
    R0 = 0xC0000000 | 256;   DM(0x24C0) = R0      # PCG_CTLA0: ENCLK, ENFS, FSDIV 256
    LCNTR = 16000, DO d5 UNTIL LCE
d5: NOP
    R0 = DM(0x4800);  DM(RES + 9) = R0
    BIT CLR MODE1 0x1000
    IDLE

rx:
    R5 = 100000
r1: R0 = DM(SPCTL1);  R0 = R0 AND R12;  R5 = R5 - 1;  IF EQ RTS
    COMP(R0, R13);  IF EQ JUMP r1
    RTS

.check mu-law: 0x1000 compressed and expanded = 4191, 0, 0x105F @ HWR 11-16 (CCITT G.711)
.check A-law: 1000 -> 1008, 1, 0x3F0 @ HWR 11-16 (CCITT G.711)
.check A-law: -1000 -> -1008, 2, 0xFFFFFC10 @ HWR 11-16 (CCITT G.711)
.check DIFS = 0: empty buffer, no frame, no DERR, 3, 0, 0x20000000 @ HWR A-162 bit 15 DIFS
.check DIFS = 0: the word went out (buffer empty), still no DERR, 4, 0, 0xE0000000 @ HWR A-162
.check FSERR_STAT with SLEN > FSDIV, 5, 0x44, 0x44 @ HWR 11-11 + A-172 table A-87
.check SPERRSTAT SP4_FSERR, 6, 0x100000, 0x100000 @ HWR A-173 figure A-100
.check SPERRI latched, 7, 0x20, 0x20 @ HWR 11-54 + PGR table B-2
.check SPORT6 on a disabled PCG: no frame, 8, 0, 0x20000000 @ HWR A-153 table A-96 ENFS
.check SPORT6 framed by PCG A: underflow DERR_A, 9, 0x20000000, 0x20000000 @ HWR 15 + A-124 group A 0x1C + A-131 group C 0x1C
