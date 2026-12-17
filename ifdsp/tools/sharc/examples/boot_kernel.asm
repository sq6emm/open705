# SPI-slave boot kernel for the IC-705 IF-DSP (ADSP-21478), written for tools/sharc/sasm.py.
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
# Reserved for the kernel: DM 0xE3FF8..0xE3FFF (block header buffer), PM 0x8C0F0..0x8C0FF.
.equ SPIDMAC, 0x1084
.equ IISPI, 0x1080
.equ IMSPI, 0x1081
.equ CSPI, 0x1082
.equ PMCTL, 0x2000
.equ HDR, 0xE3FF8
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
    BIT CLR MODE1 IRPTEN        # the kernel polls
    R0 = 0x14
    DM(PMCTL) = R0              # PLLM 20, PLLD /2: 245.76 MHz from MCLK 12.288 MHz
    BIT SET FLAGS 0x30          # FLAG2 output, high: ready for the stream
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
