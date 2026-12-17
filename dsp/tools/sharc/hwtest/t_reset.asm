# IOP reset values and read-only bits (HWR rev 1.1 appendix B register list, A-8, A-14)
.equ RES, 0xC0000
.run -n 20000 --at 0:psvs:1
.org 0x8C100
start:
    R0 = DM(0x2200);  DM(RES + 0) = R0     # PICR0
    R0 = DM(0x2201);  DM(RES + 1) = R0     # PICR1
    R0 = DM(0x2202);  DM(RES + 2) = R0     # PICR2
    R0 = DM(0x2203);  DM(RES + 3) = R0     # PICR3
    R0 = DM(0x1000);  DM(RES + 4) = R0     # SPICTL
    R0 = DM(0x1001);  DM(RES + 5) = R0     # SPIFLG
    R0 = DM(0x2800);  DM(RES + 6) = R0     # SPICTLB
    R0 = DM(0x2430);  DM(RES + 7) = R0     # SRU_CLK0
    R0 = DM(0x2478);  DM(RES + 8) = R0     # SRU_PBEN0
    R0 = DM(0x1C22);  DM(RES + 9) = R0     # SRU2_PBEN2
    R0 = DM(0x2000);  DM(RES + 10) = R0    # PMCTL (CLK_CFG strap)
    R0 = DM(0x3C05);  DM(RES + 11) = R0    # UART0LSR
    R0 = DM(0x3C02);  DM(RES + 12) = R0    # UART0IIR
    R0 = DM(0x2498);  DM(RES + 13) = R0    # SRCRAT0
    R0 = DM(0x24A9);  DM(RES + 14) = R0    # DIRSTAT
    R0 = DM(0x3001);  DM(RES + 15) = R0    # PWMSTAT0
    R0 = DM(0x300F);  DM(RES + 16) = R0    # PWMPOL0
    R0 = DM(0x1400);  DM(RES + 17) = R0    # TMSTAT
    R0 = DM(0x2300);  DM(RES + 18) = R0    # SPERRSTAT
    R0 = DM(0x1C31);  DM(RES + 19) = R0    # DPI_PIN_STAT (PSVS high: all 14 pins high)
    R0 = DM(0x24B9);  DM(RES + 20) = R0    # DAI_PIN_STAT
    R0 = DM(0xC00);   DM(RES + 21) = R0    # SPCTL0
    # read-only bits: CRAT in PMCTL, SPERRSTAT, DXS/DERR in SPCTL0, UART0LSR
    R1 = 0xFFFFFFFF
    DM(0x2300) = R1
    R0 = DM(0x2300);  DM(RES + 22) = R0
    R1 = 0x00008014                        # PLLM 20, PLLBP: the IC-705's first PLL write
    DM(0x2000) = R1
    R0 = DM(0x2000);  DM(RES + 23) = R0
    R1 = 0xFC000000
    DM(0xC00) = R1
    R0 = DM(0xC00);   DM(RES + 24) = R0
    R1 = 0
    DM(0x3C05) = R1
    R0 = DM(0x3C05);  DM(RES + 25) = R0
    BIT CLR MODE1 0x1000
    IDLE

.check PICR0 reset, 0, 0x0A418820 @ HWR A-14 table A-6 / appendix B
.check PICR1 reset, 1, 0x16A4A0E6 @ HWR appendix B
.check PICR2 reset, 2, 0x2307B9AC @ HWR appendix B
.check PICR3 reset, 3, 0x00000012 @ HWR appendix B
.check SPICTL reset, 4, 0x400 @ HWR appendix B
.check SPIFLG reset, 5, 0xF80 @ HWR appendix B
.check SPICTLB reset, 6, 0x400 @ HWR appendix B
.check SRU_CLK0 reset, 7, 0x252630C2 @ HWR appendix B
.check SRU_PBEN0 reset, 8, 0x0E2482CA @ HWR appendix B
.check SRU2_PBEN2 reset, 9, 0x00185964 @ HWR appendix B
.check PMCTL reset PLLM 16 CRAT 10 (CLK_CFG1 = 1 R208 / CLK_CFG0 = 0), 10, 0x00020010 @ HWR A-8 table A-3 + SM p.81 straps
.check UART0LSR reset THRE TEMT, 11, 0x60 @ HWR appendix B
.check UART0IIR reset no interrupt, 12, 0x1 @ HWR appendix B
.check SRCRAT0 reset, 13, 0x80008000 @ HWR appendix B
.check DIRSTAT reset, 14, 0x20 @ HWR appendix B
.check PWMSTAT0 reset, 15, 0x9 @ HWR appendix B
.check PWMPOL0 reset, 16, 0xFF @ HWR appendix B
.check TMSTAT reset, 17, 0 @ HWR appendix B
.check SPERRSTAT reset, 18, 0 @ HWR appendix B
.check DPI_PIN_STAT all high, 19, 0x3FFF @ HWR appendix B
.check DAI_PIN_STAT reset, 20, 0x000FFFFF @ HWR appendix B
.check SPCTL0 reset, 21, 0 @ HWR appendix B
.check SPERRSTAT is read-only, 22, 0 @ HWR A-173 figure A-100 (RO)
.check PMCTL CRAT read-only DIVEN self-clearing, 23, 0x00028014 @ HWR A-8 table A-3
.check SPCTL DXS/DERR read-only (empty buffers), 24, 0 @ HWR A-165 table A-84
.check UART0LSR read-only, 25, 0x60 @ HWR A-239 table A-124 (RO)
