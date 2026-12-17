# IC-705 IF-DSP (ADSP-21478) board support for the example programs (tools/sharc/sasm.py syntax):
# register addresses, the board set-up as Icom's DSP program 3.06 leaves it (read back with the
# DSP debugger: tools/diag/dsp_iop_dump.py), the AK4951 speaker codec over TWI, and the link to the
# main CPU (SPIB slave on RSPI3, HSK0 / HSK1 handshake, version replies).
# docs/CUSTOM_DSP.md explains every value. An application defines:
#   app_cmd   called for every command word from the CPU (R3 = word, R6 = opcode); RTS
#   HSK1_TICKS  link_poll calls after which HSK1 goes high (boot handshake)
# and calls board_init, link_init, then link_poll periodically (every <= 20 us) from an ISR.

# ---- IOP registers (HWR appendix A; addresses as sharc_iop.c / the hwtest programs) ----------
.equ SYSCTL, 0x30024
.equ PMCTL, 0x2000
.equ SPICTL, 0x1000
.equ SPIDMAC, 0x1084
.equ SPICTLB, 0x2800
.equ SPISTATB, 0x2802
.equ TXSPIB, 0x2803
.equ IISPIB, 0x2880
.equ IMSPIB, 0x2881
.equ CSPIB, 0x2882
.equ CPSPIB, 0x2883
.equ SPIDMACB, 0x2884
.equ SPCTL2, 0x400
.equ TXSP2A, 0x460
.equ TXSP2B, 0x462
.equ SPCTL4, 0x800
.equ RXSP4A, 0x861
.equ TWIDIV, 0x4400
.equ TWIMITR, 0x4404
.equ TWIMCTL, 0x4414
.equ TWIMADDR, 0x441C
.equ TWIIRPTL, 0x4420
.equ TXTWI8, 0x4480
.equ SRU_CLK0, 0x2430
.equ SRU_DAT0, 0x2440
.equ SRU_FS0, 0x2450
.equ SRU_PIN0, 0x2460
.equ SRU_PBEN0, 0x2478
.equ SRU2_INPUT0, 0x1C00
.equ SRU2_PIN0, 0x1C10
.equ SRU2_PBEN0, 0x1C20
# ---- MODE1 / FLAGS bits --------------------------------------------------------------------
.equ IRPTEN, 0x1000
.equ HSK1, 0x04                 # FLAG1 value (AMI DATA1 -> CPU P7_7): boot handshake
.equ HSK0, 0x10                 # FLAG2 value (AMI DATA2 -> CPU P7_6): link "word ready"
# FLAGS at start: FLAG0 (PSVS) input; FLAG1 HSK1 low, FLAG2 HSK0 low, FLAG3 RTD high, FLAG4 TXFS
# low, FLAG5 RXTHRUS / 6 SCS_DAC / 7 SCS_ADC high, FLAG8 RBT_CS_IF high, FLAG9 SCS_ATT low,
# FLAG10 RXATTS low, FLAG11 PDN_CODEC1 / FLAG12 PDN_CODEC2 high (codecs running), FLAG13 AFOS high,
# FLAG14 DACTLS low, FLAG15 input (Icom's steady state 0x2FEBFEFD with HSK0 and HSK1 low)
.equ FLAGS_INIT, 0x2FEBFEE9

# ---- data (block 1, normal words) -----------------------------------------------------------
.equ CMDTAB, 0xB2000            # the last command word per opcode (256 words)
.equ LK, 0xB2100                # link state
.equ LK_RP, LK + 0              # ring read index
.equ LK_REQ, LK + 1             # 80000000 seen: a word was requested
.equ LK_IDPEND, LK + 2          # an identity reply waits (sent without a request: HSK0 high)
.equ LK_IDCNT, LK + 3           # frames until the identity reply is ready
.equ LK_IDWORD, LK + 4
.equ LK_SENTID, LK + 5          # the loaded word is the identity reply
.equ LK_STATUS, LK + 6          # the status word sent on a request (class 1: S-meter)
.equ LK_TICKS, LK + 7           # link_poll calls (HSK1 boot handshake)
.equ LK_NFR, LK + 8             # frames received
.equ RING, 0xB2200              # SPIB receive DMA ring, 64 words; its TCB at RING + 64
.equ RINGTCB, RING + 64

.data CMDTAB
.zero 256
.data LK
.word 0, 0, 0, 0, 0, 0, 0x10000000, 0, 0
.data RINGTCB                   # chained DMA TCB (HWR 2 "TCB"): next CP, C, IM, II; CP -> II
.word (RINGTCB + 3) & 0x7FFFF, 64, 1, RING & 0x7FFFF

# Version replies to the CPU's identity query 0xE0000000 | record << 1 | half (dsp_mock.md 2):
# class F, three ASCII characters in bytes 2..0, the value of the 4th in bits 27..24. The CPU
# compares the even halves (DSP Program 3.06, FPGA 3.00, DSP Data 3.00: what the stock main firmware
# expects) and shows the odd halves on SET > Others > Information > Version: "0.01" here marks
# custom DSP firmware ("1.12" is Icom's).
.equ IDTAB, 0xB2180
.data IDTAB
.word 0xF0333036, 0xF0303031    # DSP Program "3060" / "0010"
.word 0xF0333030, 0xF0313031    # FPGA "3000" / "1010"
.word 0xF0333030, 0xF0313030    # DSP Data "3000" / "1000"

# ---- board set-up ----------------------------------------------------------------------------
board_init:
    BIT CLR MODE1 IRPTEN
    R0 = 0x14
    DM(PMCTL) = R0              # 245.76 MHz (CLKIN = MCLK 12.288 MHz x 20)
    R0 = 0x600004               # pin multiplexing as Icom: FLAG0-15 on the AMI pins; bit 2 IIVT kept at its reset value 1
    DM(SYSCTL) = R0             # (vectors in RAM; [D] PGR table A-14) - open705 2026-12-08, was 0x600000 (vectors in ROM)
    R0 = FLAGS_INIT
    FLAGS = R0
    R13 = 0
    DM(SPIDMAC) = R13           # the boot stream is over: the SPI slave stops listening
    DM(SPICTL) = R13
    # DAI routing (SRU, HWR A-123..): every SPORT clock = DAI_P04 (BCLK), frame = DAI_P14 (FRM)
    # from the FPGA; SPORT4A data in = DAI_P01 (DFR_RXIF); SPORT2B data out = DAI_P13 (DAX_DET1,
    # speaker codec IC251) with the pin driven; the other nets as Icom (sharc.md 5)
    R0 = 0x06318C63
    DM(SRU_CLK0) = R0
    R0 = 0x3DEF7863
    DM(SRU_CLK0 + 5) = R0
    R0 = 0x0814404A
    DM(SRU_DAT0) = R0
    R0 = 0x05012189
    DM(SRU_DAT0 + 1) = R0
    R0 = 0x00000207
    DM(SRU_DAT0 + 2) = R0
    R0 = 0x1AD6B5AD
    DM(SRU_FS0) = R0
    R0 = 0x000001AD
    DM(SRU_FS0 + 4) = R0
    R0 = 0x04C61794
    DM(SRU_PIN0) = R0
    R0 = 0x04E84BAC
    DM(SRU_PIN0 + 1) = R0
    R0 = 0x02C69698
    DM(SRU_PIN0 + 2) = R0
    R0 = 0x03A71499
    DM(SRU_PIN0 + 3) = R0
    R0 = 0x05C94F9E
    DM(SRU_PIN0 + 4) = R0
    R0 = 0x01001040
    DM(SRU_PBEN0) = R0
    R0 = 0x01000000
    DM(SRU_PBEN0 + 1) = R0
    R0 = 0x1A001040
    DM(SRU_PBEN0 + 2) = R0
    R0 = 0x0101F79B
    DM(SRU_PBEN0 + 3) = R0
    # DPI routing (SRU2, HWR A-246..): SPI on DPI_P01-04 (IC553 via the FPGA), SPIB slave on
    # P05-P08 (the CPU link: CLK P05, DS P06, MISO P07 driven, MOSI P08), PSVS on P12, TWI on
    # P13/P14 (IC251 bus selected); Icom's values
    R0 = 0x00921462
    DM(SRU2_INPUT0) = R0
    R0 = 0x1CF02CC7
    DM(SRU2_INPUT0 + 1) = R0
    R0 = 0x00D00000
    DM(SRU2_INPUT0 + 4) = R0
    R0 = 0x189D7556
    DM(SRU2_PIN0) = R0
    R0 = 0x004DB719
    DM(SRU2_PIN0 + 1) = R0
    R0 = 0x0004C001
    DM(SRU2_PBEN0) = R0
    R0 = 0x00200040
    DM(SRU2_PBEN0 + 1) = R0
    R0 = 0x00925000
    DM(SRU2_PBEN0 + 2) = R0     # DPI_P13 / P14 = TWI clock / data (IC251)
    # AK4951 IC251 (speaker), I2C 0x12, as Icom's program sets it (AK4951 datasheet: 00h power
    # management 1 = PMDAC, PMADL/R, PMVCM, PMPFIL; 01h = speaker / line out power; 05h/06h =
    # PLL from MCKI, fs 48 kHz; 0Dh/0Eh input volume 0 dB; 13h/14h output volume 0 dB)
    R0 = 0x6464
    DM(TWIDIV) = R0
    R0 = 0x94
    DM(TWIMITR) = R0            # TWIEN, prescale 20
    R0 = 0x12
    DM(TWIMADDR) = R0
    R0 = 0x00
    R1 = 0xC3
    CALL twi_wr
    R0 = 0x01
    R1 = 0x01
    CALL twi_wr
    R0 = 0x02
    R1 = 0x07
    CALL twi_wr
    R0 = 0x04
    R1 = 0x04
    CALL twi_wr
    R0 = 0x05
    R1 = 0x5B
    CALL twi_wr
    R0 = 0x06
    R1 = 0x0B
    CALL twi_wr
    R0 = 0x0D
    R1 = 0x91
    CALL twi_wr
    R0 = 0x0E
    R1 = 0x91
    CALL twi_wr
    R0 = 0x12
    R1 = 0x80
    CALL twi_wr
    R0 = 0x13
    R1 = 0x18
    CALL twi_wr
    R0 = 0x14
    R1 = 0x18
    CALL twi_wr
    R0 = 0x00
    R1 = 0xC7
    CALL twi_wr
    R0 = 0x02
    R1 = 0x87
    CALL twi_wr
    R0 = 0x01
    R1 = 0x03
    CALL twi_wr
    R0 = 0x04
    R1 = 0xE4
    CALL twi_wr
    RTS

twi_wr:                         # AK4951 register R0 = R1 (TWI master write, 2 bytes)
    DM(TXTWI8) = R0
    DM(TXTWI8) = R1
    R0 = 0x81
    DM(TWIMCTL) = R0            # MEN, DCNT 2
    R2 = 200000
    R1 = 0x30                   # MCOM | MERR
tw: R0 = DM(TWIIRPTL)
    R0 = R0 AND R1
    R2 = R2 - 1
    IF EQ JUMP twx
    COMP(R0, R13)
    IF EQ JUMP tw
twx:
    R0 = 0xFF
    DM(TWIIRPTL) = R0
    RTS

# ---- link to the main CPU: SPIB slave, 32-bit words, receive by chained DMA into RING ----------
# The CPU (fw 1.40 FUN_20118e68 / FUN_2011913c, dsp_mock.md 2): writes a command word only while
# HSK0 is low; to read, it sends 0x80000000 and waits for HSK0 high, then clocks the word out with
# a 0xFFFFFFFF frame. A queued identity reply raises HSK0 by itself.
link_init:
    R0 = 0x4306                 # SPIEN, MSBF, WL 32 bits, SENDZ, TIMOD DMA; slave
    DM(SPICTLB) = R0
    R0 = RINGTCB + 3
    DM(CPSPIB) = R0
    R0 = 0x13                   # SPIDEN | SPIRCV | SPICHEN: chained, the TCB points to itself
    DM(SPIDMACB) = R0
    RTS

link_poll:                      # take the frames the DMA wrote since the last call
    R4 = DM(LK_TICKS)
    R4 = R4 + 1
    DM(LK_TICKS) = R4
    R5 = HSK1_TICKS
    COMP(R4, R5)
    IF NE JUMP lk1
    BIT SET FLAGS HSK1          # boot handshake: HSK1 low since board_init, now high
lk1:
    R0 = DM(IISPIB)             # where the next frame goes (19-bit address)
    R1 = RING & 0x7FFFF
    R0 = R0 - R1
    R2 = DM(LK_RP)
lp: COMP(R2, R0)
    IF EQ JUMP lpx
    I4 = R2
    R3 = DM(RING, I4)
    CALL frame
    R2 = R2 + 1
    R1 = 63
    R2 = R2 AND R1
    JUMP lp
lpx:
    DM(LK_RP) = R2
    RTS

frame:                          # R3 = one 32-bit frame from the CPU (keeps R0, R2)
    R4 = DM(LK_NFR)
    R4 = R4 + 1
    DM(LK_NFR) = R4
    R5 = 0x80000000
    COMP(R3, R5)
    IF EQ JUMP f_req
    R5 = 0xFFFFFFFF
    COMP(R3, R5)
    IF EQ JUMP f_read
    R6 = LSHIFT R3 BY -24       # a command: CMDTAB[opcode] = word
    I5 = R6
    DM(CMDTAB, I5) = R3
    R5 = 0xE0
    COMP(R6, R5)
    IF EQ JUMP f_id
    CALL app_cmd
    JUMP f_out
f_id:                           # identity: ready for the 3rd frame after the query (the CPU drops
                                # its first 2 reads; fake_dsp.c FAKE_DSP_CMD_LATENCY_FRAMES)
    R5 = 1
    R5 = R3 AND R5              # half
    R6 = LSHIFT R3 BY -1
    R7 = 3
    R6 = R6 AND R7              # record (3 = 2)
    R7 = 2
    R6 = MIN(R6, R7)
    R6 = R6 + R6
    R6 = R6 + R5
    I5 = R6
    R5 = DM(IDTAB, I5)
    DM(LK_IDWORD) = R5
    R5 = 3
    DM(LK_IDCNT) = R5
    JUMP f_out
f_req:
    R4 = 1
    DM(LK_REQ) = R4
    JUMP f_out
f_read:                         # the loaded word went out in this frame
    R4 = DM(LK_SENTID)
    COMP(R4, R13)
    IF NE JUMP f_rid
    JUMP f_rdone
f_rid:
    DM(LK_IDPEND) = R13
f_rdone:
    DM(LK_REQ) = R13
f_out:
    R4 = DM(LK_IDCNT)
    COMP(R4, R13)
    IF EQ JUMP f_o2
    R4 = R4 - 1
    DM(LK_IDCNT) = R4
    IF NE JUMP f_o2
    R4 = 1
    DM(LK_IDPEND) = R4
f_o2:
    R4 = DM(LK_REQ)
    R5 = DM(LK_IDPEND)
    R4 = R4 OR R5
    COMP(R4, R13)
    IF EQ JUMP f_idle
    R6 = DM(LK_STATUS)
    R7 = DM(LK_IDWORD)
    COMP(R5, R13)
    IF NE R6 = PASS R7
    DM(TXSPIB) = R6             # the word for the CPU's next read frame
    DM(LK_SENTID) = R5
    BIT SET FLAGS HSK0
    RTS
f_idle:
    BIT CLR FLAGS HSK0
    R4 = DM(SPICTLB)
    R5 = 0x40000
    R4 = R4 OR R5
    DM(SPICTLB) = R4            # TXFLSH: nothing loaded (SENDZ)
    RTS
