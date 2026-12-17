# GP timers (HWR rev 1.1 ch. 17, A-264..A-267), SRU2 routing and the DPI interrupt controller
# (HWR 2-6, A-19, A-246): timer 1 PWM_OUT drives TIMER0_I (WDTH_CAP measures it back) and
# MISCB0 -> DPI_INT5 (rising edges latch DPI_IRPTL, read clears it).
.equ RES, 0xC0000
.equ TMSTAT, 0x1400
.equ TM0CTL, 0x1401
.equ TM0CNT, 0x1402
.equ TM0PRD, 0x1403
.equ TM0W, 0x1404
.equ TM1CTL, 0x1409
.equ TM1CNT, 0x140A
.equ TM1PRD, 0x140B
.equ TM1W, 0x140C
.equ SRU2_INPUT2, 0x1C02
.equ SRU2_INPUT4, 0x1C04
.equ DPI_IRPTL, 0x1C32
.equ DPI_IMASK_RE, 0x1C35
.equ PWM_OUT, 1
.equ WDTH_CAP, 2
.equ EXT_CLK, 3
.equ PULSE, 4
.equ PRDCNT, 8
.equ IRQEN, 0x10
.run -n 300000
.org 0x8C100
start:
    R0 = 0x14;  DM(0x2000) = R0             # PMCTL: PLLM 20 / PLLD 2 = the 705's 245.76 MHz (reset: x16)
    # invalid PWM_OUT setting: width 0 -> TIM0OVF + TIM0IRQ, the timer does not run
    R0 = PWM_OUT | PRDCNT | IRQEN;   DM(TM0CTL) = R0
    R0 = 100;   DM(TM0PRD) = R0
    R0 = 0;     DM(TM0W) = R0
    R0 = 0x100; DM(TMSTAT) = R0
    R0 = DM(TMSTAT);   DM(RES + 0) = R0
    R0 = 0x1;   DM(TMSTAT) = R0                      # RW1C TIM0IRQ
    R0 = DM(TMSTAT);   DM(RES + 1) = R0
    # timer 1 PWM_OUT 100 / 30, timer 0 WDTH_CAP on TIMER1_O
    R0 = 0x11;          DM(SRU2_INPUT2) = R0         # TIMER0_I = TIMER1_O (group A 0x11)
    R0 = 0x11 << 15;    DM(SRU2_INPUT4) = R0         # MISCB0_I = TIMER1_O
    R0 = 1 << 5;        DM(DPI_IMASK_RE) = R0        # DPI_INT5 on rising edges
    R0 = WDTH_CAP | PULSE | PRDCNT | IRQEN;   DM(TM0CTL) = R0
    R0 = PWM_OUT | PULSE | PRDCNT | IRQEN;    DM(TM1CTL) = R0
    R0 = 100;   DM(TM1PRD) = R0
    R0 = 30;    DM(TM1W) = R0
    R0 = 0x100; DM(TMSTAT) = R0                      # TIM0EN
    R0 = 0x400; DM(TMSTAT) = R0                      # TIM1EN
    R0 = DM(TMSTAT);   DM(RES + 2) = R0
    R1 = DM(TM1CNT)
    LCNTR = 3000, DO d1 UNTIL LCE
d1: NOP
    R0 = DM(TM0PRD);   DM(RES + 3) = R0
    R0 = DM(TM0W);     DM(RES + 4) = R0
    R0 = DM(TMSTAT);   DM(RES + 5) = R0
    R0 = LIRPTL;       DM(RES + 6) = R0
    R0 = IRPTL;        DM(RES + 7) = R0
    R0 = DM(DPI_IRPTL);   DM(RES + 8) = R0
    R0 = DM(DPI_IRPTL);   DM(RES + 9) = R0
    R2 = DM(TM1CNT)
    R0 = R1 - R2;      DM(RES + 10) = R1             # (TM1CNT sample)
    # single pulse (PRDCNT = 0): one width, TIM0IRQ, the timer disables itself
    R0 = 0x203;        DM(TMSTAT) = R0               # TIM0DIS, clear both IRQs
    R0 = PWM_OUT | PULSE | IRQEN;   DM(TM0CTL) = R0
    R0 = 50;    DM(TM0PRD) = R0
    R0 = 20;    DM(TM0W) = R0
    R0 = 0x100; DM(TMSTAT) = R0
    R0 = DM(TMSTAT);   DM(RES + 11) = R0
    LCNTR = 400, DO d2 UNTIL LCE
d2: NOP
    R0 = DM(TMSTAT);   DM(RES + 12) = R0
    # EXT_CLK: timer 0 counts TIMER1_O rising edges, interrupt after PRD + 1 edges
    R0 = 0x200;  DM(TMSTAT) = R0
    R0 = 0x3;    DM(TMSTAT) = R0
    R0 = EXT_CLK | IRQEN;   DM(TM0CTL) = R0
    R0 = 4;      DM(TM0PRD) = R0
    R0 = 0x100;  DM(TMSTAT) = R0
    LCNTR = 500, DO d3 UNTIL LCE
d3: NOP
    R0 = DM(TMSTAT);   DM(RES + 13) = R0             # 2-3 edges so far: no IRQ yet
    LCNTR = 2000, DO d4 UNTIL LCE
d4: NOP
    R0 = DM(TMSTAT);   DM(RES + 14) = R0
    BIT CLR MODE1 0x1000
    IDLE

.check invalid width: TIM0OVF and TIM0IRQ, timer stays off, 0, 0x11, 0x311 @ HWR 17-8 PWM_OUT
.check TIM0IRQ is RW1C (TIM0OVF stays), 1, 0x10, 0x311 @ HWR A-267 table A-140
.check both timers enabled: TIMxEN and TIMxDIS read 1, 2, 0xF00, 0xF00 @ HWR A-266 TMSTAT
.check WDTH_CAP period of the PWM = TM1PRD, 3, 100 @ HWR 17-13 WDTH_CAP
.check WDTH_CAP width = TM1W, 4, 30 @ HWR 17-13 WDTH_CAP
.check TIM0IRQ and TIM1IRQ latched, 5, 0x3, 0x3 @ HWR A-267
.check GPTMR1I -> P10I (LIRPTL bit 4), 6, 0x10, 0x10 @ HWR A-14 table A-6
.check GPTMR0I -> P2I (IRPTL bit 13), 7, 0x2000, 0x2000 @ HWR A-14 table A-6
.check DPI_INT5 latched from a MISCB0 rising edge, 8, 0x20, 0x20 @ HWR 2-9 + A-19 figure A-9
.check DPI_IRPTL clears on read, 9, 0 @ HWR A-19 table A-8 (ROC)
.check single pulse running, 11, 0x300, 0x300 @ HWR 17-11
.check single pulse: TIM0IRQ, then disabled, 12, 0x1, 0x301 @ HWR 17-11 single-pulse generation
.check EXT_CLK: no interrupt before PRD + 1 edges, 13, 0x0, 0x1 @ HWR 17-15 EXT_CLK
.check EXT_CLK: interrupt at count 0xFFFFFFFE, 14, 0x1, 0x1 @ HWR 17-15 EXT_CLK
