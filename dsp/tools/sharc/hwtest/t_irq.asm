# Interrupt inputs and exceptions (the FLAG0-3 balls are not connected on the IC-705, SM p.81:
# the IRQ stimulus here is what another board would drive): IRQ0 on the FLAG0 pin, edge-sensitive (SYSCTL.IRQ0EN, MODE2.IRQ0E);
# IRQ1 level-sensitive (repeats while the pin is low); PICR software interrupt (selection 11111);
# MODE2.IIRAE -> IICDI + STKYx.IIRA; PC stack full -> SOVFI.
# (HWR rev 1.1 A-5 table A-2, 24-28; PGR rev 2.4 4-121, A-7 table A-2, 7-25, table B-2; HWR 2-5)
.equ RES, 0xC0000
.equ SYSCTL, 0x30024
.equ PICR0, 0x2200
.run -n 120000 --wait --at 1:pin:1:0 --at 3000:pin:0:1 --at 6000:pin:0:0 --at 9000:pin:0:1 --at 12000:pin:0:0 --at 40000:pin:1:1
.vector 10, isr_irq0
.vector 9, isr_irq1
.vector 13, isr_p2
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: PLLM 20 / PLLD 2 = the 705's 245.76 MHz (reset: x16)
    R10 = 0;  R9 = 0;  R7 = 0;  R11 = 1
    BIT SET MODE2 1                             # IRQ0E: edge-sensitive (before IRQ0EN: in level
                                                # mode the low pin would request at once)
    R0 = (1 << 16) | 4;      DM(SYSCTL) = R0    # IRQ0EN: FLAG0 pin = IRQ0; IIVT (bit 2) kept = 1 (vectors in RAM, PGR A-14)
    BIT SET IMASK 0x2600                        # IRQ0I (10), IRQ1I (9), P2I (13)
    BIT SET MODE1 0x1000                        # IRPTEN
    LCNTR = 14000, DO d1 UNTIL LCE
d1: NOP
    DM(RES + 0) = R10                           # two falling edges at 6000 and 12000
    # IRQ1 level-sensitive: FLAG1 is low until cycle 40000
    R0 = (1 << 16) | (1 << 17) | 4;   DM(SYSCTL) = R0
    LCNTR = 14000, DO d2 UNTIL LCE
d2: NOP
    DM(RES + 1) = R9
    LCNTR = 26000, DO d3 UNTIL LCE
d3: NOP
    DM(RES + 2) = R9
    R12 = R9
    LCNTR = 2000, DO d4 UNTIL LCE
d4: NOP
    R0 = R9 - R12;     DM(RES + 3) = R0
    # PICR software interrupt: P2I field = 11111 (logic high)
    R0 = DM(PICR0);  R1 = 0x1F << 10;  R0 = R0 OR R1;  DM(PICR0) = R0
    NOP; NOP; NOP
    DM(RES + 4) = R7
    # IIRAE: any core access to an IOP register raises IICDI and sets STKYx.IIRA
    BIT CLR MODE1 0x1000
    BIT SET MODE2 0x100000
    R0 = DM(PICR0)
    BIT CLR MODE2 0x100000
    R0 = STKYX;        DM(RES + 5) = R0
    R0 = IRPTL;        DM(RES + 6) = R0
    # PC stack full: 29 nested calls
    R0 = 30
rec: R0 = R0 - 1
    IF NE CALL rec
    R0 = IRPTL;        DM(RES + 7) = R0
    R0 = STKYX;        DM(RES + 8) = R0
    IDLE

isr_irq0:
    R10 = R10 + R11
    RTI
isr_irq1:
    R9 = R9 + R11
    RTI
isr_p2:
    R7 = R7 + R11
    R0 = DM(PICR0);  R1 = 0x1F << 10;  R1 = NOT R1;  R0 = R0 AND R1;  DM(PICR0) = R0   # acknowledge
    RTI

.check IRQ0 edge-sensitive: one interrupt per falling edge, 0, 2 @ PGR 4-121 + HWR A-5 IRQ0EN
.checkrange IRQ1 level-sensitive: repeats while the pin is low, 1, 20, 100000 @ PGR 4-121
.checkrange IRQ1 still requesting, 2, 40, 100000 @ PGR 4-121
.check IRQ1 stops once the pin is high (count unchanged), 3, 0, 0 @ PGR 4-121
.check PICR selection 11111 = software interrupt on P2I, 4, 1 @ HWR 2-5 + A-15 table A-6
.check IIRAE: STKYx.IIRA, 5, 0x80000, 0x80000 @ PGR 7-25 + A-7 table A-2
.check IIRAE: IICDI latched, 6, 0x4, 0x4 @ PGR 7-25 + table B-2
.check PC stack full: SOVFI latched, 7, 0x8, 0x8 @ PGR table B-2
.check PC stack full: STKYx.PCFL, 8, 0x200000, 0x200000 @ PGR A STKYx
