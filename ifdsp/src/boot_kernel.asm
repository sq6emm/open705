# SPI-slave boot kernel for the IC-705 IF-DSP (ADSP-21478), written for tools/sharc/sasm.py.
# src/boot_kernel.asm = tools/sharc/examples/boot_kernel.asm (kept as copied, provenance) with ONE change,
# 2026-12-07: SYSCTL = 0x600000 is written before the first FLAGS write, so that FLAG2 really is the
# DATA2 ball = HSK0. Evidence: [C] service manual p.81 (crop 120 350 200 135): the FLAG2 ball E14 is
# not connected (X), FLAG1 B13 and FLAG3 C12 likewise; HSK0 is on DATA2 (ball A13, R217; crop 365 252 140 100).
# [D] ADSP-214xx hardware reference rev 1.1 p.24-30 table 24-15 and p.A-6: SYSCTL bits 23..21 EPDATA =
# 011 puts FLAG7-0 on DATA7-0 and FLAG15-8 on ADDR7-0; SYSCTL is 0 after reset (register list p.A-268: 0x30024, reset 0x0),
# i.e. the AMI pins are address / data pins until this write. [I] ICOM's kernel does the same as its
# first call: 8C005 CALL 8C095: BIT SET FLAGS 0x20, SYSCTL |= 0x600000 (kernel words 8C095..8C098).
# Side effect, same as ICOM's kernel: ADDR0 (= RBT_CS_IF, also the slave select DPI_P04) stops being an
# address output ([D] data sheet rev. E table 11 p.16: ADDR pins "High-Z / driven low (boot)") and
# becomes the FLAG8 input; the kernel never drives it. See ifdsp/CONVERTERS.md section 5.
# build.sh passes this file to mkldr.py with --kernel for every program.
# This is our own kernel, not ADI's: tools/sharc/mkldr.py puts it at the head of every .ldr it
# builds (the first 256 x 48-bit words of the stream).
#
# How the board boots the DSP (docs/CUSTOM_DSP.md section 4, sharc.md section 3):
#   - BOOT_CFG2-0 = 000: SPI slave boot. The main CPU reads IC553 region 1 (0x40008..) over RSPI4,
#     the FPGA (route 1) passes the flash output to the SHARC's SPI slave pins, LSB first.
#   - The boot ROM DMAs the first 384 words (this kernel, 256 instructions) to 0x8C000, waits in
#     IDLE for the SPI interrupt and returns (RTI from the P1I vector) to 0x8C004.
#   - The kernel reads the rest of the stream: TAG / COUNT / ADDRESS block headers and their
#     payloads, by SPI receive DMA (the words that arrived meanwhile wait in the DMA FIFO), and
#     paces the CPU with HSK0 (FLAG2): low = busy, the CPU stops clocking the flash.
#   - FINAL_INIT (tag 0) carries the application's interrupt vector table, 256 instructions for
#     0x8C000. It overwrites this kernel, so the routine that loads it runs from 0x8C0F0..0x8C0FF:
#     mkldr.py copies the same words into the application's table, the DMA rewrites them with
#     themselves. Then it jumps to the application's reset vector 0x8C004.
# Block tags (r1ldr.py / fwimg.py): 0 FINAL_INIT, 1 ZERO_LDATA, 2 ZERO_L48, 3 INIT_L16,
# 4 INIT_L32, 5 INIT_L48 (48-bit words packed 3 u32 per 2 words, start address even).
# Reserved for the kernel: DM 0xE3FF8..0xE3FFF (block header buffer), DM 0xE3FF0..0xE3FF7 (KSNAP: the registers the boot
# ROM left, kept for the program), PM 0x8C0F0..0x8C0FF.
.equ SPIDMAC, 0x1084
.equ IISPI, 0x1080
.equ IMSPI, 0x1081
.equ CSPI, 0x1082
.equ PMCTL, 0x2000
.equ SYSCTL, 0x30024
.equ HDR, 0xE3FF8
.equ KSNAP, 0xE3FF0             # 8 words: MODE1 IMASK IRPTL LIRPTL IMASKP MODE2 STKYX PMCTL at kernel entry (board.inc KSNAP)
.equ KSNAP2, 0xE3FE8            # SYSCTL at kernel entry (O705RX09P bit V)
.equ FIN, 0x8C0F0
.equ IRPTEN, 0x1000
.equ HSK0, 0x10                 # FLAGS bit 4 = FLAG2 value (AMI DATA2, CPU P7_6)

.org 0x8C004
    JUMP kstart                 # RSTI: the boot ROM returns here
    JUMP kstart                 # 0x8C005 (an HLE boot would start here)
.org 0x8C030
    RTI                         # P1I (SPIHI): the ROM's end-of-kernel interrupt
.org 0x8C034
kstart:
    # 2026-12-08 night (08A / 08P, after 06P showed no life at all after HSK1 low): what the boot ROM left behind is kept
    # for the program (KSNAP, 8 words; O705RX08P reports it on HSK0), then IMASK / IRPTL are cleared as ICOM's kernel does
    # [I kernel 8C005..8C007: CALL 8C095 (DB) with IMASK = 0, IRPTL = 0 in its delay slots]. Until 07 the ROM's IMASK (at
    # least P1I, its SPI vector) and its latches went straight into the program. The bare PMCTL write (PLLM 20 without
    # bypass) is gone: [D] HWR rev 1.1 p.23-7 "Bypass mode must be used if any runtime VCO clock change is required",
    # anomaly 15000020; ICOM's kernel never touches PMCTL, its program runs the anomaly sequence [I 1274fe] - so does
    # ours now (board.inc pll_init).
    DM(KSNAP + 0) = MODE1
    DM(KSNAP + 1) = IMASK
    DM(KSNAP + 2) = IRPTL
    DM(KSNAP + 3) = LIRPTL
    DM(KSNAP + 4) = IMASKP
    DM(KSNAP + 5) = MODE2
    DM(KSNAP + 6) = STKYX
    BIT CLR MODE1 IRPTEN        # the kernel polls
    IMASK = 0                   # [I kernel 8C006]
    IRPTL = 0                   # [I kernel 8C007]
    R0 = DM(PMCTL)
    DM(KSNAP + 7) = R0
    R0 = DM(SYSCTL)             # (09P) SYSCTL as the ROM left it: IIVT = bit 2
    DM(KSNAP2) = R0
    R0 = DM(SYSCTL)             # read-modify-write as ICOM's kernel (8C095: SYSCTL |= 0x600000): keep IIVT (bit 2, 1 after
    R1 = 0x600000               # reset in every valid boot mode, [D] PGR rev 2.4 table A-14; HWR rev 1.1 p.4-17) = vectors in
    R0 = R0 OR R1               # RAM 0x8C000. The old absolute write 0x600000 cleared it: radio 2026-12-08, 04A never ran a
    DM(SYSCTL) = R0             # handler (HSK1 not high after 020000A0). EPDATA = 011: FLAG2 = ball DATA2 = HSK0
    BIT SET FLAGS 0x20          # FLAG2 output: starts at its pin level, high (R331) [I ICOM's kernel 8C095: the same]
    BIT SET FLAGS 0x10          # value high in a second write: ready for the stream ([D] PGR rev 2.4 p.A-12: direction
                                # and value never in one instruction; 2026-12-08, was BIT SET FLAGS 0x30)
    R13 = 0
    R12 = 0xFF
    R7 = 0x8000                 # SPIDMAC.SPIDMAS: the DMA is busy
    R6 = 1
    M6 = 1
next:
    R4 = HDR
    R5 = 3
    CALL rxdma                  # TAG, COUNT, ADDRESS
    R0 = DM(HDR)
    R5 = DM(HDR + 1)
    R4 = DM(HDR + 2)
    R0 = R0 AND R12
    COMP(R0, R13)
    IF EQ JUMP final
    R1 = 4
    COMP(R0, R1)
    IF EQ JUMP l32
    R1 = 5
    COMP(R0, R1)
    IF EQ JUMP l48
    R1 = 1
    COMP(R0, R1)
    IF EQ JUMP z32
    R1 = 3
    COMP(R0, R1)
    IF EQ JUMP l16
    R1 = 2
    COMP(R0, R1)
    IF EQ JUMP z48
hang:                           # unknown tag: stop here (the CPU times out waiting for HSK1)
    IDLE
    JUMP hang

l32:                            # COUNT words to ADDRESS
    CALL rxdma
    JUMP next
l48:                            # COUNT 48-bit words: 3 * ceil(COUNT / 2) u32 into the normal-word alias
    CALL a48
    CALL n48
    CALL rxdma
    JUMP next
l16:                            # COUNT short words: ceil(COUNT / 2) u32 into the normal-word alias
    CALL a16
    R5 = R5 + 1
    R5 = LSHIFT R5 BY -1
    CALL rxdma
    JUMP next
z48:
    CALL a48
    CALL n48
z32:                            # zero fill: HSK0 low while the CPU must wait
    COMP(R5, R13)
    IF EQ JUMP next
    BIT CLR FLAGS HSK0
    I0 = R4
    LCNTR = R5, DO zl UNTIL LCE
zl: DM(I0, M6) = 0
    BIT SET FLAGS HSK0
    JUMP next

n48:                            # R5 = 3 * ceil(R5 / 2)
    R5 = R5 + 1
    R5 = LSHIFT R5 BY -1
    R1 = R5 + R5
    R5 = R1 + R5
    RTS

a48:                            # R4 = normal-word alias of the 48-bit address R4 (even)
    R1 = 0x80000
    R4 = R4 - R1
    R2 = 0x1FFFF
    R2 = R4 AND R2              # word in its block
    R4 = LSHIFT R4 BY -17
    R4 = LSHIFT R4 BY 17        # block * 0x20000
    R3 = R2 + R2
    R2 = R3 + R2                # 3 * word = its first 16-bit column
    R2 = LSHIFT R2 BY -1        # / 2 = normal word
    R4 = R4 + R2
    R4 = R4 + R1
    RTS

a16:                            # R4 = normal-word alias of the short-word address R4 (even)
    R1 = 0x100000
    R4 = R4 - R1
    R2 = 0x3FFFF
    R2 = R4 AND R2
    R2 = LSHIFT R2 BY -1
    R4 = LSHIFT R4 BY -18
    R4 = LSHIFT R4 BY 17
    R4 = R4 + R2
    R1 = 0x80000
    R4 = R4 + R1
    RTS

rxdma:                          # receive R5 words to R4 by SPI DMA, wait until done
    COMP(R5, R13)
    IF EQ RTS
    DM(SPIDMAC) = R13           # SPIDEN off: the next write starts the DMA
    DM(IISPI) = R4
    DM(IMSPI) = R6
    DM(CSPI) = R5
    R0 = 3
    DM(SPIDMAC) = R0            # SPIDEN | SPIRCV (the DMA FIFO goes first)
rw: R0 = DM(SPIDMAC)
    R0 = R0 AND R7
    COMP(R0, R13)
    IF NE JUMP rw
    RTS

final:                          # FINAL_INIT: 384 words = 256 instructions over 0x8C000..0x8C0FF
    FLUSH CACHE                 # the vector table is about to be rewritten under the sequencer [I kernel 8C08C; D PGR 4-86]
    R8 = 0x92000                # 0x8C000 as two-column normal words (the ROM's own target)
    R9 = 1
    R10 = 384
    R11 = 3
    JUMP FIN

.org 0x8C0F0                    # copied into the application's vector table by mkldr.py
fin:
    DM(SPIDMAC) = R13
    DM(IISPI) = R8
    DM(IMSPI) = R9
    DM(CSPI) = R10
    DM(SPIDMAC) = R11
fw: R0 = DM(SPIDMAC)
    R0 = R0 AND R7
    COMP(R0, R13)
    IF NE JUMP fw
    DM(SPIDMAC) = R13
    JUMP 0x8C004                # the application's reset vector
