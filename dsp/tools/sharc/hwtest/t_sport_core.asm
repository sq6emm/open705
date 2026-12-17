# SPORT core-driven transfers, formats and errors (HWR rev 1.1 ch. 11, A-157..A-173):
# SPORT0 master transmitter -> SPORT1 receiver through the SPL loopback, 16-bit words with sign
# extension; DXS buffer status; underflow -> DERR, SPERRCTL / SPERRSTAT / SPERRI, RW1C;
# SPORT2 -> 3 with PACK; SPORT4 -> 5 with LSBF (8 bits).
.equ RES, 0xC0000
.equ SPCTL0, 0xC00
.equ SPCTL1, 0xC01
.equ DIV0, 0xC02
.equ SPMCTL1, 0xC17
.equ SPERRCTL0, 0xC18
.equ TXSP0A, 0xC60
.equ RXSP1A, 0xC65
.equ SPERRSTAT, 0x2300
.equ SPEN, 1
.equ SEXT, 2
.equ LSBF, 8
.equ PACK, 0x200
.equ ICLK, 0x400
.equ IFS, 0x4000
.equ DIFS, 0x8000
.equ SPTRAN, 0x2000000
.equ SPL, 0x1000
.run -n 400000
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: PLLM 20 / PLLD 2 = the 705's 245.76 MHz (reset: x16)
    R13 = 0
    R12 = 0xC0000000                        # DXS_A mask
    R0 = 2 | (31 << 16);   DM(DIV0) = R0    # SCLK = PCLK/8, FS every 32 SCLK (HWR 11-10)
    R0 = SPL;              DM(SPMCTL1) = R0
    R0 = SPEN | (15 << 4) | SEXT;          DM(SPCTL1) = R0
    R0 = 1;                DM(SPERRCTL0) = R0                # DERRA_EN
    R0 = SPEN | (15 << 4) | ICLK | IFS | DIFS | SPTRAN;     DM(SPCTL0) = R0
    R0 = 0x9876;           DM(TXSP0A) = R0
    R0 = 0x1234;           DM(TXSP0A) = R0
    R0 = DM(SPCTL0);       DM(RES + 0) = R0                  # two words queued: DXS_A = 11
    R0 = LIRPTL;           DM(RES + 1) = R0                  # SP0I (P6I, LIRPTL bit 0)
    CALL rxwait
    R0 = DM(RXSP1A);       DM(RES + 2) = R0
    CALL rxwait
    R0 = DM(RXSP1A);       DM(RES + 3) = R0
    R0 = IRPTL;            DM(RES + 12) = R0                 # SP1I = P3I (IRPTL bit 14)
    # the transmitter runs dry: FS keeps coming (DIFS = 1) -> underflow
    LCNTR = 2000, DO dly UNTIL LCE
dly: NOP
    R0 = DM(SPCTL0);       DM(RES + 4) = R0
    R0 = DM(SPERRSTAT);    DM(RES + 5) = R0
    R0 = IRPTL;            DM(RES + 6) = R0
    R0 = DM(SPERRCTL0);    DM(RES + 7) = R0
    R0 = 0x11;             DM(SPERRCTL0) = R0                # RW1C DERRA_STAT, keep DERRA_EN
    R0 = DM(SPCTL0);       DM(RES + 8) = R0
    R0 = DM(SPERRCTL0);    DM(RES + 9) = R0

    # PACK: SPORT2 -> SPORT3, 16-bit slots, one 32-bit word each side (HWR 11-43)
    R0 = 2 | (31 << 16);   DM(0x402) = R0
    R0 = SPL;              DM(0x417) = R0
    R0 = SPEN | (15 << 4) | PACK;          DM(0x401) = R0
    R0 = SPEN | (15 << 4) | PACK | ICLK | IFS | DIFS | SPTRAN;   DM(0x400) = R0
    R0 = 0xAAAA5555;       DM(0x460) = R0
    R1 = 0x465
    CALL rxwait3
    R0 = DM(0x465);        DM(RES + 10) = R0

    # LSBF: SPORT4 transmits LSB first, SPORT5 receives MSB first, 8 bits (HWR A-160)
    R0 = 2 | (31 << 16);   DM(0x802) = R0
    R0 = SPL;              DM(0x817) = R0
    R0 = SPEN | (7 << 4);  DM(0x801) = R0
    R0 = SPEN | (7 << 4) | LSBF | ICLK | IFS | DIFS | SPTRAN;   DM(0x800) = R0
    R0 = 0x03;             DM(0x860) = R0
    R5 = 100000
w5: R0 = DM(0x801);  R0 = R0 AND R12;  R5 = R5 - 1;  IF EQ JUMP done
    COMP(R0, R13);  IF EQ JUMP w5
    R0 = DM(0x865);        DM(RES + 11) = R0
done:
    BIT CLR MODE1 0x1000
    IDLE

rxwait:
    R5 = 100000
rw1: R0 = DM(SPCTL1);  R0 = R0 AND R12;  R5 = R5 - 1;  IF EQ RTS
    COMP(R0, R13);  IF EQ JUMP rw1
    RTS
rxwait3:
    R5 = 100000
rw3: R0 = DM(0x401);  R0 = R0 AND R12;  R5 = R5 - 1;  IF EQ RTS
    COMP(R0, R13);  IF EQ JUMP rw3
    RTS

.check TX buffer full after two writes (DXS_A = 11), 0, 0xC0000000, 0xC0000000 @ HWR A-165 table A-84
.check core TX interrupt when the shifter takes a word (SP0I = P6I), 1, 1, 1 @ HWR 11-43 + A-14 table A-6
.check 16-bit word right-justified and sign-extended (DTYPE 01), 2, 0xFFFF9876 @ HWR A-160 table A-84
.check second word in order, 3, 0x1234 @ HWR 11-42 buffers
.check RX interrupt latched (SP1I = P3I), 12, 0x4000, 0x4000 @ HWR 11-53 + A-14
.check transmit underflow sets DERR_A, 4, 0x20000000, 0x20000000 @ HWR A-165 table A-84
.check SPERRSTAT SP0_DERRA, 5, 1, 0x00FF00FF @ HWR A-173 figure A-100
.check SPERRI latched in IRPTL (bit 5), 6, 0x20, 0x20 @ HWR 11-54 + PGR table B-2
.check SPERRCTL0 DERRA_STAT, 7, 0x11 @ HWR A-172 table A-87
.check RW1C of DERRA_STAT clears SPEN_A and DERR_A, 8, 0, 0x20000001 @ HWR 11-57 + A-160
.check DERRA_STAT cleared by RW1C, 9, 0x01 @ HWR A-172 table A-87
.check PACK: two 16-bit slots packed into one word, 10, 0xAAAA5555 @ HWR 11-43 buffer packing
.check LSBF transmit vs MSB-first receive reverses the 8 bits, 11, 0xC0 @ HWR A-160 table A-84
