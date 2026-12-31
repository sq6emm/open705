# src/board.inc: board set-up and CPU link of OUR programs (dsp_rx). Started 2026-12-07 as a copy of
# tools/sharc/examples/ic705_dsp.inc (which stays as copied; dsp_min / dsp_radio still use it and are
# NOT to be put on a radio). Changes against the copy, with the evidence, are listed in
# dsp/CONVERTERS.md section 5 and marked "[own]" below:
#   - no DPI pin of the primary SPI (P01..P04) is ever driven; SRU2_PIN2 sources are LOW (TWI open drain)
#   - RBT_CS_IF (FLAG8 on ADDR0) is an input until the main CPU has sent word 02 with boot select 2
#   - both codecs are brought up in ICOM's order, AFOS (TPA0211 SHUTDOWN, low = off) is raised last
#   - the link listens before HSK1 goes low; board_init calls link_init itself
#   - HSK1 goes high in ICOM's order: in the handler of the first word 02 whose bits 5..4 = 2 [I 126415..126453],
#     after the converter list when CONV_ENABLE = 1 (hsk1_chk); not after a count of polls (2026-12-08, package link)
#   - status replies are blocks as ICOM builds them [I 125c85]: the changed classes 0, 7, F, A first, then the main
#     word; HSK0 drops after the CPU read the changed words and one main word [I 125c5b, 126f47]; no HSK0 without a
#     poll word (ICOM raises it only in answer to 80000000)
#   - the link is also polled from the core timer until the FPGA's frame clock has been seen (tmr_isr)
# Tags: [C] schematic crop (service manual page), [D] data sheet / hardware reference (HWR = ADSP-214xx
# hardware reference rev 1.1), [I] ICOM's program 3.06 (address in the short-word listing), [G] guess.
#
# IC-705 IF-DSP (ADSP-21478) board support for the example programs (tools/sharc/sasm.py syntax):
# register addresses, the board set-up as Icom's DSP program 3.06 leaves it (read back with the
# DSP debugger: tools/diag/dsp_iop_dump.py), the AK4951 speaker codec over TWI, and the link to the
# main CPU (SPIB slave on RSPI3, HSK0 / HSK1 handshake, version replies).
# docs/CUSTOM_DSP.md explains every value. An application defines:
#   app_cmd   called for every command word from the CPU (R3 = word, R6 = opcode); RTS
# and calls board_init (which calls link_init), then link_poll periodically (every <= 20 us) from an ISR (the SPORT4
# frame interrupt; the core timer interrupt of this file does it too while no frame clock has been seen).
# (HSK1_TICKS of dsp_rx.asm is no longer used.)

# ---- IOP registers (HWR appendix A; addresses as sharc_iop.c / the hwtest programs) ----------
.equ SYSCTL, 0x30024
.equ PMCTL, 0x2000
.equ SPICTL, 0x1000
.equ SPIDMAC, 0x1084
.equ SPICTLB, 0x2800
.equ SPISTATB, 0x2802
.equ SPIFLGB, 0x2801
.equ SPIBAUDB, 0x2805
.equ TXSPIB, 0x2803
.equ IISPIB, 0x2880
.equ IMSPIB, 0x2881
.equ CSPIB, 0x2882
.equ CPSPIB, 0x2883
.equ SPIDMACB, 0x2884
.equ SPCTL1, 0xC01             # (19) SPORT1 (block 0xC00: SPCTL0 0xC00; TXSP0A 0xC60, RXSP0A 0xC61, ... TXSP1A 0xC64)
.equ TXSP1A, 0xC64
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
.equ TWIFIFOCTL, 0x4428
.equ TXTWI8, 0x4480
.equ SRU_CLK0, 0x2430
.equ SRU_DAT0, 0x2440
.equ SRU_FS0, 0x2450
.equ SRU_PIN0, 0x2460
.equ SRU_PBEN0, 0x2478
.equ SRU2_INPUT0, 0x1C00
.equ SRU2_PIN0, 0x1C10
.equ SRU2_PBEN0, 0x1C20
.equ SRU2_BUS1_IN1, 0x1CF02CC7  # SRU2_INPUT1: TWI clock / data in = DPI_PB13 / PB14 (IC251) [I 12dbbd]
.equ SRU2_BUS2_IN1, 0x16C02CC7  #              TWI clock / data in = DPI_PB10 / PB11 (IC301) [I 12db51]
# ---- MODE1 / FLAGS bits --------------------------------------------------------------------
.equ IRPTEN, 0x1000
.equ HSK1, 0x04                 # FLAG1 value (AMI DATA1 -> CPU P7_7): boot handshake
.equ HSK0, 0x10                 # FLAG2 value (AMI DATA2 -> CPU P7_6): link "word ready"
# FLAGS (value bit 2n, output enable bit 2n + 1). First write [own], against ICOM's steady 0x2FEBFEFD:
#   FLAG0 PSVS input; FLAG1 HSK1 out HIGH and FLAG2 HSK0 out HIGH during the start-up, as ICOM's 127647 / 12764a (enables)
#   + 127671 / 127674 (BIT SET FLAGS 0x4, 0x10); HSK0 drops at the end of the link set-up [I 12605f], HSK1 at the end of
#   board_init's link part [I 128bbe BIT CLR FLAGS 0x4] (R331 / R332 220 k pull-ups [C p81 960 470 130 110]);
#   FLAG3 RTD out high; FLAG4 TXFS out low;
#   THE FLAGS RULES OF THE SILICON (radio 2026-12-08: O705RX03A left HSK1 high, `dsp load` FAILED "HSK0 stayed low for 2 s
#   (HSK1 high), 0xb810 bytes, 1 pauses"; reproduced bit-exactly by the runner's FLAGS pin model, sharc_core.c): [D] SHARC
#   programming reference rev 2.4 p.A-12/A-13 and p.4-89: the value bit of an INPUT flag reads its pin (the old
#   `BIT SET FLAGS F_HSK1_OE` read FLG1 = 1 through R332 and wrote it back: HSK1 became an output HIGH), and a write cannot
#   change a flag's direction and give it a value in the same instruction. So every pin that becomes an output starts at
#   its pin level and gets its value from a SECOND write (board_init writes FLAGS_INIT twice; ICOM: enables 127644..12766e,
#   values 127671..127698). The pin levels: AMI DATA / ADDR balls have internal pull-ups [D data sheet rev. E table 11
#   "(ipu)"], AFOS has R204 4.7 k to GND [C p81 140 380 110 60]; so TXFS, SCS_ATT, RXATTS, PDN_CODEC1/2 and DACTLS are high
#   for the one instruction between the two writes (ICOM: about 15 instructions).
#   FLAG5 RXTHRUS out high; FLAG6 SCS_DAC out high, FLAG7 SCS_ADC out high (ICOM's idle: selects are
#   pulled low only inside a transfer [I 12d2e3 / 12d32f, 12d10a / 12d178]);
#   FLAG8 RBT_CS_IF INPUT (see rbt_cs below); FLAG9 SCS_ATT out LOW: that IS ICOM's idle level, the
#   line is a latch strobe pulsed high after the data byte [I 12d0be: 12d0ef send, 12d0f6 high, 12d0fd
#   low; start value 127689]; FLAG10 RXATTS out low; FLAG11 PDN_CODEC1 / FLAG12 PDN_CODEC2 out LOW
#   (codecs in power-down, as ICOM starts [I 12768f, 127692]); FLAG13 AFOS out LOW = amplifier shut
#   down ([D] TPA0211 SLOS275E pin table p.3 "shutdown mode when held low", 9.4.1; [I 127695]);
#   FLAG14 DACTLS out low (ICOM never raises it [I 127698 is its only write]); FLAG15 input.
.equ FLAGS_INIT, 0x2AA9FEFD
.equ F_HSK1_OE, 0x8
.equ F_CS8, 0x10000             # FLAG8 value (RBT_CS_IF)
.equ F_CS8_OE, 0x20000
.equ F_PDN1, 0x400000           # FLAG11 value
.equ F_PDN2, 0x1000000          # FLAG12 value
.equ F_AFOS, 0x4000000          # FLAG13 value

# ---- data (block 1, normal words) -----------------------------------------------------------
.equ CMDTAB, 0xB2000            # the last command word per opcode (256 words)
.equ LK, 0xB2100                # link state
.equ LK_RP, LK + 0              # ring read index
.equ LK_REQ, LK + 1             # (not used any more)
.equ LK_IDPEND, LK + 2          # (not used any more)
.equ LK_IDCNT, LK + 3           # nonzero: the class-F word LK_IDWORD has changed (identity query, opcode 7E); sent in the next reply block
.equ LK_IDWORD, LK + 4          # the class-F word
.equ LK_SENTID, LK + 5          # (not used any more)
.equ LK_STATUS, LK + 6          # the main word of a reply: class 1 (receive; S-meter) or class 2 (transmit, tx.inc)
.equ LK_TICKS, LK + 7           # link_poll calls
.equ LK_NFR, LK + 8             # frames received
.equ LK_INIT, LK + 9            # board_init progress: 1 pins, 2 link + HSK1 low, 3 IC301, 4 IC251, 5 AFOS high
# status classes published by the modules (link status API; ICOM_FINDINGS 10): the block of a reply holds the words whose
# content changed, in the order class 0, 7, F, (6), A, then the main word
.equ LK_CL0, LK + 10            # class-0 word 0x00xxxxxx (bit 25 side tone, 15 TX envelope, 6 beep, 5 VOX, 4 anti-VOX)
.equ LK_CLA, LK + 11            # class-A word 0xA00000vv
.equ LK_CLASEQ, LK + 12         # incremented by the writer of LK_CLA whenever it writes a new value
.equ LK_CL7, LK + 13            # class-7 word (CW auto tune), LK_CL7SEQ = LK + 14 its counter
.equ LK_CL7SEQ, LK + 14
# the link's own variables (block 1, 0xB2110..0xB213F; IDTAB follows at 0xB2180)
.equ LKX, LK + 0x10
.equ LK_BN, LKX + 0             # words of the reply block that is waiting for the CPU (0 = none: HSK0 low)
.equ LK_BI, LKX + 1             # index in the block of the word loaded into TXSPIB
.equ LK_SENT0, LKX + 2          # class-0 word as last sent
.equ LK_SENTA, LKX + 3          # LK_CLASEQ as last sent
.equ LK_SENT7, LKX + 4          # LK_CL7SEQ as last sent
.equ LK_H1PEND, LKX + 5         # the first word 02 with boot select 2 was seen: HSK1 goes high as soon as the converter list is done
.equ LK_H1DONE, LKX + 6         # HSK1 has been raised (ICOM: the one-shot flag b2cb1 is cleared)
.equ LK_TMRLAST, LKX + 7        # LK_TICKS after the last timer interrupt's link_poll
.equ LK_TMRALIVE, LKX + 8       # timer interrupts that found the frame interrupt calling link_poll
.equ LK_H1WAIT, LKX + 9         # core-timer ticks (50 us) since HSK1 was armed and is still waiting for the converter list
.equ LK_ACC, LKX + 12          # link_poll: the bytes of the word being received (WL 8), MSB first
.equ LK_NB, LKX + 13           # link_poll: bytes in LK_ACC (0..3)
.equ LK_TB, LKX + 24           # link_poll: EMUCLK when the last byte was taken
.equ LK_RESYNC, LKX + 25       # broken words dropped by the resynchronisation (0xB2129)
.equ LK_GAP, 245760             # (16) 1 ms (was 15 us): the radio's CPU can leave more than 15 us between the bytes of one word
                                # (15A: identity word 4 of 6 lost); a broken word is still dropped long before the next word
.equ TXB, 0xB2140              # the 40-byte transmit block of a reply (one byte per word, 0xB2140..0xB2167)
.equ LK_CS8LOW, LKX + 11      # 0xB211B: route-2 words that found RBT_CS_IF reading LOW, so FLAG8 was NOT made an output (rbt_cs)
.equ LK_H1ST, LKX + 10         # HSK1 state for the 7E 04 query: 0 not armed, 1 waiting, 2 raised normally, 3 raised by the timeout
.equ H1_TMO_TICKS, 10000        # 0.5 s: the converter list (frame interrupt) did not finish -> HSK1 high anyway, state 3. The firmware
                                # waits 2 s for HSK1 (m_boot_glue.h:199); the list itself takes about 1 ms (CONVERTERS.md 9.5)
.equ LK_BLK, LKX + 16           # the reply block: at most 5 changed words + the main word
.equ RING, 0xB2200              # SPIB receive DMA ring, 256 entries = 256 bytes = 64 command words (WL 8, 2026-12-08 night)
.equ RINGN, 256
.equ RINGTCB, 0xB2170           # its TCB (4 words, 0xB2170..0xB2173; RING + 256 is RD of dsp_rx.asm)

.data CMDTAB
.zero 256
.data LK
.word 0, 0, 0, 0, 0, 0, 0x10000000, 0, 0, 0, 0, 0xA0000000, 0, 0x70000000, 0
.data LKX
.zero 32
.equ AKTAB2, 0xB21A0            # IC301: dummy, then ICOM's list (docs/ref/ak4951.md 1)
.data AKTAB2
.word 0x00, 0x00, 0x00, 0xC7, 0x01, 0x01, 0x02, 0x80, 0x01, 0x03, 0x03, 0x00, 0x04, 0x24, 0x05, 0x5B
.word 0x06, 0x0B, 0x07, 0x00, 0x0D, 0x91, 0x0E, 0x91, 0x12, 0x80, 0x13, 0x18, 0x14, 0x18, 0xFF
.equ TWLOGN, 0xB803C            # (23M) codec register writes logged (TWI), and their entries: 0xB8040.. (40); free words between the
.equ TWLOGR, 0xB803D            #       scope state (SC .. SC + 0x2F) and its group table (0xB8100)
.equ TWLOGV, 0xB803E
.equ TWLOG, 0xB8040
.equ AKTAB1, 0xB21C0            # IC251: dummy, list, 1B = 00, the four repeated writes
.data AKTAB1
# (23Q) 00 = C2 instead of ICOM's C3 (and C6 instead of C7 below): PMADL = 0, PMADR = 1 = mono ADC, "ADC Lch data = ADC Rch data
# = Rch input signal" [AK4951 datasheet p.39 Table 21]: the microphone (RIN1, SM p.81) in BOTH slots of SDTO, so the core reader
# cannot pick the open LIN1 by a slot mix-up (radio 23O: IN_MIC peak 0.999999 with nobody at the microphone). ICOM reads SPORT3 B
# by DMA, whose start fixes the slot order; we read by core
# (23U) 02 = 06 instead of ICOM's 07 (and 86 instead of 87 below): MGAIN3-0 = 0110 = +18 dB instead of 0111 = +21 dB [AK4951 02H
# Signal Select 1: SLPSN MGAIN3 DACS MPSEL PMMP MGAIN2 MGAIN1 MGAIN0; p.15 note 14: 0110 = +18 dB, 3 dB steps]: 3 dB more headroom at
# the ADC (radio v19: codec peak 1.000; a whistle at -7.5 dBFS RMS = -4.5 dBFS peak). The transmit drive drops 3 dB with it
# (word 58 / MENU > Mic gain unchanged), E1C / E56 / E57 read 3 dB lower for the same voice, the VOX thresholds act 3 dB later.
# (23W) 02 = 04 (and 84 below): MGAIN3-0 = 0100 = +12 dB [AK4951 p.15: 0..+30 dB in 3 dB steps, 0110 = +18 dB (note 14), so 0100 =
# +12 dB]: 6 dB more ADC headroom than 23U, made up digitally (x 2.0 in tx.inc tx_run, float): the drive into the modulator stays the
# 23U drive; E1C / E56 / E57 / E5D read 6 dB lower than 23U for the same voice. No other analogue gain stage: ALC (0BH) stays at its
# reset value (ALC off), IVOL 0DH / 0EH = 91H = 0 dB, the programmable filters off (ICOM's list, docs/ref/ak4951.md 1).
.word 0x00, 0x00, 0x00, 0xC2, 0x01, 0x01, 0x02, 0x04, 0x03, 0x00, 0x04, 0x04, 0x05, 0x5B, 0x06, 0x0B
.word 0x07, 0x00, 0x0D, 0x91, 0x0E, 0x91, 0x12, 0x80, 0x13, 0x18, 0x14, 0x18, 0x1B, 0x00
.word 0x00, 0xC2, 0x01, 0x01, 0x02, 0x04, 0x04, 0x04, 0xFF
.equ AKTABS, 0xB21F0            # IC251 speaker on
.data AKTABS
.word 0x00, 0xC6, 0x01, 0x01, 0x02, 0x84, 0x01, 0x03, 0x04, 0xE4, 0xFF
# (26A) The OTHER board variant: ICOM's program reads FLAG11 (PDN_CODEC1) and FLAG12 (PDN_CODEC2) as inputs before driving them
# [I 127603: SYSCTL |= 0x600000, 100 loop passes, FLAGS bit 22 -> b2d2c, bit 24 -> b2d2d]. High = an AK4951 at TWI 0x12 (the
# service manual's part); LOW = another codec at TWI 0x18 with ICOM's own register lists below - by its registers a TI
# TLV320AIC3x-family part (page 0: 01 = 80 software reset, 07 codec data path, 09 I2S 24 bit, 0F / 10 ADC PGA, 13 / 16 line inputs to
# the ADCs, 25 / 26 DAC power and output drivers, 2B / 2C DAC volumes, 2F / 36 / 3D / 47 DAC routing, 33 / 3A / 41 / 48 the four
# output levels) [D, not checked against a TI data sheet]. A radio of that variant was silent on 25S (owner's report 2026-12-18:
# a friend's IC-705 on release v0.3, "no sound from the speakers"). The lists are ICOM's, value for value [I]; the one change is
# the ADC PGA 0F / 10 = 18 (+12 dB) instead of 2A (+21 dB), as our AK list keeps +12 dB with the x 2.0 make-up of tx.inc (23W).
.equ TITAB2, 0xB8070            # IC301, the 0x18 variant [I 127950..1279f1]: no dummy, no reset (ICOM sends none)
.data TITAB2
.word 0x07, 0x0A, 0x09, 0x20, 0x0E, 0x80, 0x0F, 0x00, 0x10, 0x00, 0x13, 0x04, 0x16, 0x04, 0x25, 0xE0
.word 0x26, 0x10, 0x2B, 0x00, 0x2C, 0x00, 0x36, 0x80, 0x3A, 0x2F, 0x47, 0x80, 0x48, 0x0F, 0xFF
.equ TITAB1, 0xB8090            # IC251, the 0x18 variant [I 1277a0..127883], after 00 = 00 (page 0) and 01 = 80 (software reset) from board_init
.data TITAB1
.word 0x07, 0x0A, 0x09, 0x20, 0x0E, 0x80, 0x0F, 0x18, 0x10, 0x18, 0x13, 0x00, 0x16, 0x04, 0x25, 0x20
.word 0x26, 0x10, 0x2A, 0x4C, 0x2B, 0x00, 0x2F, 0x80, 0x33, 0x06, 0x36, 0x80, 0x3A, 0x06, 0x3D, 0x80
.word 0x41, 0x06, 0x47, 0x80, 0x48, 0x06, 0xFF
.equ TITABS, 0xB80C0            # IC251 speaker on (word 02 route 1), the 0x18 variant [I 127afa..127b2d]
.data TITABS
.word 0x25, 0xA0, 0x33, 0x06, 0x3A, 0x6F, 0x41, 0x06, 0x48, 0x6F, 0xFF
.equ BRDV, 0xB80CC              # (26A) the straps as read at power-up: bit 0 FLAG11 (IC251 AK4951), bit 1 FLAG12 (IC301 AK4951)
                                # (debug word E0000073 = 80000000 | BRDV)
.data RINGTCB                   # chained DMA TCB (HWR 2 "TCB"): next CP, C, IM, II; CP -> II
.word RINGTCB + 3, RINGN, 1, RING & 0x7FFFF     # (12) CP as ICOM keeps it in its TCB: the full address [I DM b86e2: 000b86e5]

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
    # (no PMCTL write here any more: start runs core_init and pll_init first, 2026-12-08 night)
    R0 = DM(SYSCTL)             # pin multiplexing as Icom: FLAG0-15 on the AMI pins, by read-modify-write [I kernel 8C095]:
    R1 = 0x600000               # IIVT (bit 2) must stay 1, else every interrupt vectors into the internal ROM ([D] PGR rev
    R0 = R0 OR R1               # 2.4 table A-14). The absolute write 0x600000 of 03 / 04 cleared it: on the radio 04A's
    DM(SYSCTL) = R0             # link was never polled and HSK1 never rose after 020000A0 (2026-12-08 evening)
    # (26A) the board straps, before FLAGS_INIT makes PDN_CODEC1 / 2 outputs: they are still inputs here (FLAGS after reset), at
    # the level the board gives them (AK4951 variant: the AMI pins' internal pull-ups, no resistor drawn [C SM p.81]; the 0x18
    # variant: low). ICOM waits 100 loop passes after ITS SYSCTL write [I 127610..12763f]; ours was written by boot_kernel.asm at the
    # kernel's entry, milliseconds before (the pins are FLAG inputs since then), so a few passes only - board_init's length moves the
    # frame in which later words are taken (tools/btcheck.py group same, tools/cosim.py txpoll stall60 margins).
    R2 = 10
bs1: R2 = R2 - 1
    IF NE JUMP bs1
    R0 = FLAGS
    R13 = 0
    R4 = PASS R13
    R3 = 1
    R2 = F_PDN1
    R2 = R0 AND R2
    COMP(R2, R13)
    IF NE R4 = PASS R3
    R5 = PASS R13
    R3 = 2
    R2 = F_PDN2
    R2 = R0 AND R2
    COMP(R2, R13)
    IF NE R5 = PASS R3
    R4 = R4 OR R5
    DM(BRDV) = R4
    R0 = FLAGS_INIT
    FLAGS = R0                  # 1st write: the directions (a pin that becomes an output starts at its pin level)
    FLAGS = R0                  # 2nd write: the values (PGR p.A-12: never direction and value in one instruction)
    R13 = 0
    # (SPIDMAC = 0, SPICTL = 0: the boot SPI off is now the first step of start, src/dsp_rx.asm)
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
    # DPI routing (SRU2, HWR A-213..A-220: 6-bit fields, PINx = pin source (group B, table A-113),
    # PBENx = pin enable (group C, table A-114: 0 LOW = input, 1 HIGH = driven)) [own]:
    #   P01 RBT_DO_IF, P02 RBT_DI_IF, P03 RBT_CK_IF, P04 RBT_CS_IF: source LOW, enable LOW = inputs.
    #     (The copy had ICOM's master set-up 0x189D7556 / 0x0004C001 = P01 SPI_MOSI_O enable HIGH,
    #     P03 SPI_CLK_O enable SPICLK_PBEN_O, P04 FLAG8_O enable HIGH [I 12d897].) The pins are held by
    #     the internal pull-ups, 26..63 k ([D] data sheet rev. E table 11 p.17 "DPI_P14-1 I/O/T (ipu)", note p.16).
    #   P05 DSPCK in, P06 DSPCS in, P07 DSPX = SPIB_MISO_O driven (enable HIGH), P08 DSPR in,
    #   P09 not connected (reset default), P10 / P11 SCL2 / SDAT2 and P13 / P14 SCL / SDAT: source LOW,
    #     enable = TWI_CLK_PBEN_O / TWI_DATA_PBEN_O of the selected bus only (open drain, HWR A-217:
    #     "the DPI input pins used for TWI data and clock should be connected to logic level 0";
    #     the copy left SRU2_PIN2 at its reset value 0x00450000 = TIMER0_O / TIMER1_O on P13 / P14),
    #   P12 PSVS in.
    R0 = 0x00921462
    DM(SRU2_INPUT0) = R0
    R0 = SRU2_BUS1_IN1
    DM(SRU2_INPUT0 + 1) = R0
    R0 = 0x00D00000
    DM(SRU2_INPUT0 + 4) = R0
    DM(SRU2_PBEN0) = R13        # P01..P05 inputs: first the enables, then the sources
    DM(SRU2_PIN0) = R13
    R0 = 0x004DB719
    DM(SRU2_PIN0 + 1) = R0
    DM(SRU2_PIN0 + 2) = R13
    R0 = 0x00200040
    DM(SRU2_PBEN0 + 1) = R0
    DM(SRU2_PBEN0 + 2) = R13    # no TWI bus selected yet
    R0 = 1
    DM(LK_INIT) = R0
    # the link first, then HSK1 low: the CPU answers HSK1 low with word 020000A0 (boot select 2), which
    # must find the SPIB slave listening (it waits in the DMA ring until the first link_poll)
    CALL link_init
    R0 = 4                      # PROBE = 2 (O705RX08P): stage pulse 4 = pins, link and core timer set up
    CALL p8_stage
    R0 = PROBE
    R1 = 2
    COMP(R0, R1)
    IF LT JUMP bi_h0
    R1 = 7
    COMP(R0, R1)
    IF NE JUMP bi_nh0           # PROBE 2..6: HSK0 is the probe's (stays high until its status frames)
bi_h0:
    BIT CLR FLAGS HSK0          # HSK0 low: no reply waiting, the CPU may write [I 12605f, end of ICOM's link set-up]
bi_nh0:
    # (HSK1 low is NOT here any more: the program's start drops it after MODE1 IRPTEN, as ICOM 128bbe - src/dsp_rx.asm. It is
    # a value write; `BIT SET FLAGS F_HSK1_OE` drove it HIGH on silicon, radio 2026-12-08.)
    R0 = 2
    DM(LK_INIT) = R0
    # Codecs in ICOM's order [I 1279fe: 127890 IC301, then 1276db IC251; register lists docs/ref/ak4951.md
    # section 1]: PDN low since the FLAGS write; PDN high; dummy command 00 = 00 (not acknowledged);
    # registers. AK4951 I2C 0x12 on both buses. The waits are [G] (2 x 60000 loop passes, about 1 ms).
    R0 = 0x6464
    DM(TWIDIV) = R0
    R0 = 0x94
    DM(TWIMITR) = R0            # TWIEN, prescale 20
    R0 = 0x12
    DM(TWIMADDR) = R0
    CALL bwait
    DM(TWLOGN) = R13            # (23M) the codec write log starts empty
    # IC301 (USB / Bluetooth codec) on SCL2 / SDAT2 = DPI_P10 / P11
    R0 = SRU2_BUS2_IN1
    DM(SRU2_INPUT0 + 1) = R0
    R0 = 0x25200040             # PBEN10 = TWI_CLK_PBEN_O (P07 stays HIGH)
    DM(SRU2_PBEN0 + 1) = R0
    R0 = 0x00000024             # PBEN11 = TWI_DATA_PBEN_O; P13 / P14 inputs
    DM(SRU2_PBEN0 + 2) = R0
    BIT SET FLAGS F_PDN2
    CALL bwait
    R0 = DM(BRDV)               # (26A) bit 1: IC301 is an AK4951 (strap FLAG12 high); else ICOM's 0x18 list [I 12789a]
    R1 = 2
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ JUMP bi_t2
    I4 = AKTAB2
    CALL twi_tab
    JUMP bi_c2
bi_t2:
    R0 = 0x18
    DM(TWIMADDR) = R0
    I4 = TITAB2
    CALL twi_tab
bi_c2:
    R0 = 3
    DM(LK_INIT) = R0
    # IC251 (speaker / microphone codec) on SCL / SDAT = DPI_P13 / P14; this bus stays selected
    R0 = 0x00200040
    DM(SRU2_PBEN0 + 1) = R0
    R0 = 0x00925000             # PBEN13 = TWI_CLK_PBEN_O, PBEN14 = TWI_DATA_PBEN_O; P11 input
    DM(SRU2_PBEN0 + 2) = R0
    R0 = SRU2_BUS1_IN1
    DM(SRU2_INPUT0 + 1) = R0
    R0 = 0x12                   # (26A) the AK4951 address again (IC301 may have been the 0x18 part)
    DM(TWIMADDR) = R0
    BIT SET FLAGS F_PDN1
    CALL bwait
    R0 = DM(BRDV)               # (26A) bit 0: IC251 is an AK4951 (strap FLAG11 high); else ICOM's 0x18 lists [I 1276ea]
    R1 = 1
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ JUMP bi_t1
    I4 = AKTAB1
    CALL twi_tab
    R0 = 4
    DM(LK_INIT) = R0
    # speaker on, ICOM's order [I 127aa8: AFOS low, 00 = C7, 01 = 01, 02 = 87, 01 = 03, 04 = E4, then
    # 127b34 AFOS high]; the amplifier leaves shutdown only after both codecs and the output path are set
    I4 = AKTABS
    CALL twi_tab
    JUMP bi_c1
bi_t1:                          # (26A) the 0x18 codec: page 0, software reset, ICOM's list, then ICOM's route-1 list (speaker on)
    R0 = 0x18
    DM(TWIMADDR) = R0
    R0 = 0x00
    R1 = 0x00
    CALL twi_wr
    R0 = 0x01
    R1 = 0x80
    CALL twi_wr
    CALL bwait                  # (ours: ~1 ms after the software reset; ICOM writes on at once)
    I4 = TITAB1
    CALL twi_tab
    R0 = 4
    DM(LK_INIT) = R0
    I4 = TITABS
    CALL twi_tab
bi_c1:
    # (no AFOS high here: ICOM's default word 02 is 02000000 = route 0 = amplifier shut down; rxfeat.inc xc_02 raises it
    # when the CPU's word 02 selects route 1 [I 126274, 127b34])
    R0 = 5
    DM(LK_INIT) = R0
    RTS

bwait:                          # about 1 ms at 245.76 MHz [G]
    R2 = 60000
bw1: R2 = R2 - 1
    IF NE JUMP bw1
    RTS

twi_tab:                        # register / value pairs from I4 until a register byte 0xFF
    M4 = 1
tt1: R0 = DM(I4, M4)
    R1 = 0xFF
    COMP(R0, R1)
    IF EQ RTS
    R1 = DM(I4, M4)
    CALL twi_wr
    JUMP tt1

twi_wr:                         # AK4951 register R0 = R1 (TWI master write, 2 bytes)
    DM(TWLOGR) = R0             # (23M) register / value for the log entry below
    DM(TWLOGV) = R1
    R2 = 1                      # flush the transmit FIFO first: a transfer that was not acknowledged
    DM(TWIFIFOCTL) = R2         # (the dummy command) leaves its bytes there (HWR A-256 TWITXFLUSH) [own]
    DM(TWIFIFOCTL) = R13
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
    R1 = 0xFF                   # (23O) the log keeps the whole TWIIRPTL low byte (bit 4 TWIMCOM done, bit 5 TWIMERR error, ...) and bit 8 =
    R0 = DM(TWIIRPTL)           # the wait ran out; 23M kept only TWIIRPTL & 0x30
    R0 = R0 AND R1
    COMP(R2, R13)
    IF NE JUMP twx0
    R1 = 0x100
    R0 = R0 OR R1
twx0:
    R1 = DM(TWLOGN)             # (23M) log: reg << 24 | value << 16 | (23O) bit 8 wait ran out | TWIIRPTL low byte (0x10 MCOM done, 0x20 MERR
    R2 = 48                     # acknowledged, 0 = timed out), first 48 writes (debug words E0000023..4A, (26A) 74..7B; count E0000022)
    COMP(R1, R2)
    IF GE JUMP twx1
    R2 = DM(TWLOGR)
    R2 = LSHIFT R2 BY 24
    R0 = R0 OR R2
    R2 = DM(TWLOGV)
    R2 = LSHIFT R2 BY 16
    R0 = R0 OR R2
    I5 = R1
    MODIFY(I5, TWLOG)           # [11] base into the I register (I4 is twi_tab's pointer)
    NOP
    NOP
    DM(0, I5) = R0
    R1 = R1 + 1
    DM(TWLOGN) = R1
twx1:
    R0 = 0xFF
    DM(TWIIRPTL) = R0
    RTS

# ---- link to the main CPU: SPIB slave, 8-BIT words as ICOM, receive by chained DMA into RING ------
# The CPU (fw 1.40 FUN_20118e68 / FUN_2011913c, dsp_mock.md 2): writes a command word only while
# HSK0 is low; to read, it sends 0x80000000 and waits for HSK0 high, then clocks the word out with
# a 0xFFFFFFFF frame. A queued identity reply raises HSK0 by itself.
# 8-bit words (2026-12-08 night, radio: 05A with WL = 32 never took 020000A0): the CPU's RSPI3 sends a word as four 8-bit frames
# and negates SSL = DSPCS after each (SPCMD0 0xE70C, SSLKP = 0: docs/DSP_FPGA_BOOT.md 3.5, diag main/probes/dsp_common/dspfpga.h:412);
# DSPCS = DPI_P06 ball L4, DSPCK = DPI_P05 K3, DSPR = DPI_P08 L3, DSPX = DPI_P07 [C SM p81 crop 390 600 110 170; port symbols crop
# 900 560 200 50]; a slave select resets the SPI logic [D HWR rev 1.1 p.A-225], so only WL = 8 works. ICOM [I r1_306.lst]:
#   receive  12cd1c: SPICTLB &= ~SPIEN, SPIFLGB = 0, SPICTLB = 0x80206 (TIMOD DMA, SENDZ, WL 8, MSBF, RXFLSH), SPIDMACB = 0x82,
#            SPIBAUDB = 0, SPIFLGB = 0, SPICTLB |= SPIEN; 12cccc: II = buffer b2c3e, IM 1, C = 0x28 bytes, CP (chain to itself),
#            SPIDMACB = 0x13 (SPIDEN | SPIRCV | SPICHEN), RXFLSH cleared; then HSK0 low (12605f / 126fa0)
#   reply    12cdb3: SPICTLB &= ~SPIEN, SPIFLGB = 0, SPICTLB = 0x40202 (TIMOD DMA, WL 8, MSBF, TXFLSH), SPIDMACB = 0x80, SPIBAUDB = 0,
#            SPIEN; 12cd63: 40 bytes from b2c66 (ten 32-bit words, MSB first, the main word repeated), SPIDMACB |= 0x11, TXFLSH
#            cleared; HSK0 high (126f72); back to receive when (0x28 - CSPIB) >= 4 n + 9 (125c5b), then HSK0 low (126fa0)
# One ring entry = one byte (in bits 7..0); link_poll joins four into a word. Every switch back to receive restarts the ring and
# the byte count (realigned to a word boundary at each reply, as ICOM restarts its 40-byte block).
link_init:
    CALL lk_rx_arm
    # Core timer: the link must not depend on the FPGA's frame clock (the SPORT4 interrupt). The command words wait in the
    # DMA ring in any case; the timer interrupt TMZHI calls link_poll every 12288 core cycles = 50 us (TPERIOD + 1 cycles
    # between interrupts [D pgr.txt:9767]) until it has seen the frame interrupt call link_poll 8 times, then it switches
    # itself off (tmr_isr) unless HSK1 waits for the converter list (CONV_ENABLE = 1: it then also counts the 0.5 s timeout).
    # Open (review 2026-12-08, MEDIUM): if the frame clock stops AFTER the timer switched off, nothing polls the link any more. Registers [D programming
    # reference ADSP-2136x/2137x/214xx rev 2.4, pgr.txt]: table 5-1 p.5-4 :9884 (TMZHI / TMZLI), TIMEN = MODE2 bit 5 :23606,
    # TMZHI = IMASK / IRPTL bit 4 :25033, its IVT entry = offset 0x10 = slot 4 :26053, NESTM :6187. The interrupt is taken
    # only after board_init (MODE1 IRPTEN is set by start); NESTM = 0 after reset, so the timer and frame interrupts never overlap.
    R0 = 12287
    TPERIOD = R0
    TCOUNT = R0
    BIT SET IMASK 0x10          # TMZHI
    BIT SET MODE2 0x20          # TIMEN
    RTS

.vector 4, tmr_isr              # TMZHI
tmr_isr:
    CALL p8_mark_in             # PROBE = 2: HSK0 low inside the first P8_MKN interrupts (src below); else returns
    R0 = DM(P8_TMRN)            # core-timer interrupts taken (O705RX08P status bit T; a plain counter elsewhere)
    R0 = R0 + 1
    DM(P8_TMRN) = R0
    R0 = DM(LK_TICKS)           # link_poll calls so far; LK_TMRLAST = the count after our own previous call
    R1 = DM(LK_TMRLAST)
    COMP(R0, R1)
    IF EQ JUMP tm1              # nobody else called link_poll since: no frame clock (yet)
    R1 = DM(LK_TMRALIVE)
    R1 = R1 + 1
    DM(LK_TMRALIVE) = R1
    R2 = 8
    COMP(R1, R2)
    IF LT JUMP tm1
    R2 = DM(LK_H1PEND)          # ... but not while HSK1 waits: the timer is the clock of its timeout (hsk1_chk)
    COMP(R2, R13)
    IF NE JUMP tm1
    R2 = PROBE                  # PROBE = 2: the timer stays on (its interrupts are status bit T of the probe frames)
    R1 = 2
    COMP(R2, R1)
    IF GE JUMP tm1
    BIT CLR MODE2 0x20          # the frame interrupt carries the link: timer off (hsk1_arm may switch it on again)
tm1:
    R1 = DM(LK_H1PEND)          # HSK1 armed and waiting: one more 50 us tick
    COMP(R1, R13)
    IF EQ JUMP tm2
    R1 = DM(LK_H1WAIT)
    R1 = R1 + 1
    DM(LK_H1WAIT) = R1
tm2:
    CALL link_poll
    R0 = DM(LK_TICKS)
    DM(LK_TMRLAST) = R0
    CALL p8_mark_out
    RTI

# link_poll / link_pollf take the frames the DMA wrote since the last call, but BOUNDED per call [own, fuzz group trx_overrun]: the first
# LK_MINF frames always, more only while less than LK_BUDGET core cycles have passed since the call began (EMUCLK, the core
# cycle counter, "reads ... can be performed in user space" [D pgr.txt:15010..15018]); the rest waits in the ring for the
# next call. Why: each frame runs app_cmd (a word 22 / 50 / 58 ... recalc: 300..900 cycles, a word 00 with the restart bit 9:
# about 4000), and a CPU that sends faster than the wire allows (fuzz spacing 600..40 cycles) put 30..57 frames into ONE call:
# link_poll took 15000..34000 cycles of the frame interrupt (measured, runner + EMUCLK probe), the next samples' SPORT2 A
# words came frames late, the transmitter repeated its last word (SPORT underflows) and DFX_TXIF carried pairs like (Q, Q):
# |z| up to 1.41 x |Q| (fuzz: 0.99 > 0.7). The frame interrupt polls once per 48 kHz frame (5120 cycles); the wire brings at
# most 5120 / 3932 = 1.3 frames in that time (2 Mbit/s, dsplink.c), so LK_MINF = 2 always keeps up with the wire (no command
# word lost to the bound), and a poll that finds at most two frames (at wire rate more only after a late interrupt) runs as
# before. Link work per frame interrupt is at most max(LK_MINF frames, LK_BUDGET + one frame) whatever the arrival rate: no
# more than the wire alone can already cause. The core-timer entry (tmr_isr) is bounded the same way once the frame interrupt
# polls too; before that (no frame clock) it takes every frame: nothing else runs then, it polls only every 12288 cycles.
.equ LK_PT0, LKX + 14           # link_poll: EMUCLK when the call began
.equ LK_PN, LKX + 15            # link_poll: frames taken in this call (negative = unbounded call)
.equ LK_MINF, 2
.equ LK_BUDGET, 2500
link_poll:                      # from the core-timer interrupt (tmr_isr)
    R4 = DM(LK_TICKS)
    R5 = DM(LK_TMRLAST)
    COMP(R4, R5)
    IF NE JUMP link_pollf       # the frame interrupt polled since the last tick: the frame clock runs, bounded as it
    R4 = 0xC0000000             # no frame clock: every frame (the count stays negative)
    JUMP lp0
link_pollf:                     # from the frame interrupt (sp4_isr)
    R4 = 0
lp0:
    DM(LK_PN) = R4
    R4 = EMUCLK
    DM(LK_PT0) = R4
    R4 = DM(LK_TICKS)
    R4 = R4 + 1
    DM(LK_TICKS) = R4
    R4 = PROBE
    COMP(R4, R13)
    IF EQ JUMP lpn
    CALL pr_tick                # probe image only (diagnostics on HSK0)
lpn:
    R4 = DM(LK_BN)
    COMP(R4, R13)
    IF NE JUMP lp_tx            # a reply block is being sent (transmit DMA): nothing to receive
    R0 = DM(IISPIB)             # where the next byte goes (19-bit address)
    R1 = RING & 0x7FFFF
    R0 = R0 - R1
    R1 = RINGN - 1              # II is read between two DMA words: just after the last entry and before the chained
    R0 = R0 AND R1              # TCB reloads it, it reads RING + RINGN; unmasked, the loop below would never end [review 2026-12-08]
    R2 = DM(LK_RP)
    # Resynchronisation [own]: the four bytes of a word leave the CPU's RSPI3 buffer back to back (about 5 us apart), so a word
    # that is still incomplete LK_GAP cycles after its last byte was taken and with no new byte is broken (a lost / extra byte,
    # a short frame): its bytes are dropped (LK_RESYNC counts it) and the next byte starts a new word.
    COMP(R2, R0)
    IF NE JUMP lp
    R4 = DM(LK_NB)
    COMP(R4, R13)
    IF EQ JUMP lp
    R4 = EMUCLK
    R5 = DM(LK_TB)
    R4 = R4 - R5
    R5 = LK_GAP
    COMP(R4, R5)
    IF LT JUMP lp
    DM(LK_NB) = R13
    DM(LK_ACC) = R13
    R4 = DM(LK_RESYNC)
    R4 = R4 + 1
    DM(LK_RESYNC) = R4
lp: COMP(R2, R0)
    IF EQ JUMP lpx
    R4 = DM(LK_NB)              # in the middle of a word: no budget test, take the byte
    COMP(R4, R13)
    IF NE JUMP lpt
    R4 = DM(LK_PN)
    R4 = R4 + 1
    DM(LK_PN) = R4
    R5 = LK_MINF
    COMP(R4, R5)
    IF LE JUMP lpt              # the first LK_MINF frames of a call: always
    R4 = EMUCLK
    R5 = DM(LK_PT0)
    R4 = R4 - R5                # cycles since the call began (modulo 2^32)
    R5 = LK_BUDGET
    COMP(R4, R5)
    IF GE JUMP lpx              # budget spent: the rest stays in the ring (LK_RP points at it)
lpt:
    I4 = R2
    MODIFY(I4, RING)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R3 = DM(0, I4)
    MODIFY(I4, -(RING))
    R2 = R2 + 1
    R1 = RINGN - 1
    R2 = R2 AND R1
    R8 = 0xFF
    R3 = R3 AND R8              # one byte (WL 8)
    R4 = EMUCLK
    DM(LK_TB) = R4
    R4 = DM(PR_PEND)            # probe: one HSK0 edge per byte (pr_tick); a plain counter in the other images
    R4 = R4 + 1
    DM(PR_PEND) = R4
    R4 = DM(LK_ACC)
    R4 = LSHIFT R4 BY 8
    R4 = R4 OR R3
    DM(LK_ACC) = R4
    R5 = DM(LK_NB)
    R5 = R5 + 1
    R6 = 4
    COMP(R5, R6)
    IF LT JUMP lpb
    DM(LK_NB) = R13
    R3 = R4                     # four bytes, MSB first: one 32-bit word
    R4 = DM(SC_ANN)             # (23C) a panorama frame is announced and the CPU reads (FFFFFFFF): the frame goes out now (scope.inc)
    COMP(R4, R13)
    IF EQ JUMP lp_w
    R4 = -1
    COMP(R3, R4)
    IF NE JUMP lp_col
    CALL sc_go
    JUMP hsk1_chk
lp_col:
    R4 = DM(SC_NCOL)            # a command word while announced: taken as every other one (22A..23B lost it)
    R4 = R4 + 1
    DM(SC_NCOL) = R4
lp_w:
    CALL frame
    R4 = DM(LK_BN)
    COMP(R4, R13)
    IF NE JUMP hsk1_chk         # a poll word switched the SPI to transmit: the ring restarts after the reply (lk_rx_arm)
    JUMP lp
lpb:
    DM(LK_NB) = R5
    JUMP lp
lpx:
    DM(LK_RP) = R2
    JUMP hsk1_chk               # (tail call)
# Reply being sent: back to receive when the DMA has moved 4 n + 9 bytes of the 40 (n = LK_BN - 1 changed words) = the changed
# words and one main word are on the wire [I 125c5b; runner SPIB model: the DMA runs 5 bytes ahead of the wire (FIFO + buffer)]
lp_tx:
    R4 = EMUCLK                 # (16) a reply nobody finishes reading must not keep the link deaf: after 20 ms back to receive
    R5 = DM(LK_TXT0)
    R4 = R4 - R5
    R5 = 4915200
    R6 = DM(LK_BN)              # (21) a panorama frame waits up to 100 ms for the CPU (one frame time at 10 frames/s)
    R7 = SC_MARK
    R14 = 24576000
    COMP(R6, R7)
    IF EQ R5 = PASS R14
    COMP(R4, R5)
    IF LT JUMP lpt0
    R4 = DM(LK_TXTO)
    R4 = R4 + 1
    DM(LK_TXTO) = R4
    CALL f_idle
    JUMP hsk1_chk
lpt0:
    R4 = DM(LK_BN)              # (21) a panorama frame on the link: back to receive when it has left the SPI completely
    R5 = SC_MARK
    COMP(R4, R5)
    IF NE JUMP lpt1
    CALL sc_txend
    COMP(R4, R13)
    IF EQ JUMP hsk1_chk
    CALL f_idle
    JUMP hsk1_chk
lpt1:
    R5 = DM(CSPIB)
    R4 = 40
    R4 = R4 - R5                # bytes moved
    R5 = DM(LK_BN)
    R5 = R5 + R5
    R5 = R5 + R5
    R6 = 5
    R5 = R5 + R6                # 4 (n + 1) + 5 = 4 n + 9
    COMP(R4, R5)
    IF LT JUMP hsk1_chk
    R5 = DM(SPISTATB)           # (17) and only between two SPI frames, as ICOM: SPISTATB bit 0 SPIF [I 125c70..125c76]
    R6 = 1
    R5 = R5 AND R6
    COMP(R5, R13)
    IF EQ JUMP hsk1_chk
    CALL f_idle
    JUMP hsk1_chk

# HSK1 high, ICOM's order [I 126415..126453; ICOM_FINDINGS 12.3]: ICOM's handler of word 02 acts only on the first word whose
# bits 5..4 = 2 (one-shot flag b2cb1, initially 1): it sends the flash tags, the ADC list and the DAC pair over its SPI, then
# BIT SET FLAGS 0x4 (HSK1 high) and clears the flag. Ours: the first such word arms LK_H1PEND (frame -> hsk1_arm); HSK1 goes
# high at once with CONV_ENABLE = 0 (the radio variant dsp_rx: our program sends no converter words, there is nothing to wait
# for), and with CONV_ENABLE = 1 as soon as src/conv.inc has sent its init list completely (CV_INITD = 1; the list is the
# counterpart of ICOM's ADC list + DAC pair [I 12d195 / 12d34c]). The firmware waits 2 s for it (m_boot_glue.h:199).
# Bounded wait [own, review 2026-12-08]: the list is sent from the frame interrupt, so without the FPGA's frame clock (or with the
# list aborted again and again, CV_ERR) it never ends. After H1_TMO_TICKS core-timer ticks (0.5 s; the timer runs while HSK1 waits)
# HSK1 rises anyway with state 3 in LK_H1ST (query 7E 04, dsp_rx.asm ext_cmd); the list still runs if the clock starts later.
hsk1_chk:
    R4 = DM(LK_H1PEND)
    COMP(R4, R13)
    IF EQ RTS
    R5 = 2                      # state 2: raised normally
    R4 = CONV_ENABLE
    COMP(R4, R13)
    IF EQ JUMP h1_go
    R4 = DM(CV_INITD)
    COMP(R4, R13)
    IF NE JUMP h1_go
    R4 = DM(LK_H1WAIT)
    R5 = H1_TMO_TICKS
    COMP(R4, R5)
    IF LT RTS
    R5 = 3                      # state 3: raised by the timeout, the converter list is not complete
h1_go:
    DM(LK_H1ST) = R5
    R4 = EMUCLK                 # (17) time of HSK1 high (O705RX17P starts its link report 3 s later)
    DM(P17_H1T) = R4
    BIT SET FLAGS HSK1          # high, for good (the value bit; the pin has been an output since board_init)
    DM(LK_H1PEND) = R13
    R4 = 1
    DM(LK_H1DONE) = R4
    RTS

hsk1_arm:                       # R3 = word 02: the first one with boot select 2 (bits 5..4 = 10) arms HSK1; keeps R0, R2, R3, R6
    R4 = LSHIFT R3 BY -4
    R5 = 3
    R4 = R4 AND R5
    R5 = 2
    COMP(R4, R5)
    IF NE RTS
    R4 = DM(LK_H1DONE)
    COMP(R4, R13)
    IF NE RTS
    R4 = DM(LK_H1PEND)
    COMP(R4, R13)
    IF NE RTS                   # already waiting: the timeout keeps counting from the first such word
    R4 = 1
    DM(LK_H1PEND) = R4
    DM(LK_H1ST) = R4            # state 1: waiting
    DM(LK_H1WAIT) = R13
    R4 = CONV_ENABLE
    COMP(R4, R13)
    IF EQ RTS                   # dsp_rx: HSK1 rises at the end of this link_poll, no timer needed
    BIT SET MODE2 0x20          # the core timer counts the timeout (it may have switched itself off already: frame clock alive)
    RTS

frame:                          # R3 = one 32-bit frame from the CPU (keeps R0, R2)
    R4 = DM(LK_NFR)
    R4 = R4 + 1
    DM(LK_NFR) = R4
    R4 = DM(P17_LAST)           # (17) the last two words (O705RX17P report)
    DM(P17_LAST2) = R4
    DM(P17_LAST) = R3
    R5 = 0x02000030             # O705RX09P (PROBE = 3): `dsp word 0x02000030` = next phase (p9_main); counted in every image
    COMP(R3, R5)
    IF NE JUMP fr_n9
    R4 = DM(P9_REQ)
    R4 = R4 + 1
    DM(P9_REQ) = R4
fr_n9:
    R5 = 0x80000000
    COMP(R3, R5)
    IF EQ JUMP f_req
    R5 = 0xFFFFFFFF
    COMP(R3, R5)
    IF EQ RTS                   # a read frame while receiving: nothing to send (the reply goes out by transmit DMA)
    R6 = LSHIFT R3 BY -24       # a command: CMDTAB[opcode] = word
    I5 = R6
    MODIFY(I5, CMDTAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I5) = R3
    MODIFY(I5, -(CMDTAB))
    R5 = 0xE0
    COMP(R6, R5)
    IF EQ JUMP f_id
    R5 = 0x02
    COMP(R6, R5)
    IF NE JUMP f_app
    CALL rbt_cs
    CALL hsk1_arm
f_app:
    CALL app_cmd
    RTS
f_id:                           # identity query: the class-F word changes, the next reply block starts with it [I 1259fd:
                                # b2c3c / b2c3b; 125c85]. No HSK0 of its own: ICOM raises HSK0 only for a poll word
                                # (b2af5, 126f28); the CPU's dl_identity polls up to 18 times for the class-F word
    R5 = 0xFF                   # (18) E00000kk with kk >= 6: a DEBUG word instead (p18_dbg), read with `dsp word 0x80000000`
    R5 = R3 AND R5
    R7 = 6
    COMP(R5, R7)
    IF LT JUMP fid_n
    R5 = R5 - R7
    CALL p18_dbg
    DM(LK_IDWORD) = R5
    R5 = 1
    DM(LK_IDCNT) = R5
    RTS
fid_n:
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
    MODIFY(I5, IDTAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R5 = DM(0, I5)
    MODIFY(I5, -(IDTAB))
    DM(LK_IDWORD) = R5
    R5 = 1
    DM(LK_IDCNT) = R5
    RTS
# The poll word 80000000 [I 125b1e: b2af5 = b2af6 = 1] builds the reply block [I 125c85, 125c9d..125d43]: class 0 if its word
# changed, class 7, class F, (class 6: never written), class A when their counters changed, then the main word (LK_STATUS:
# class 1 or 2); ICOM fills the block up to ten words with the main word, the words the CPU reads are the first ones. HSK0
# goes high with the first word in TXSPIB [I 126f72]. A poll word while a block waits changes nothing (b2af5 stays 1).
f_req:
    R4 = DM(P17_NREQ)           # (17) poll words seen
    R4 = R4 + 1
    DM(P17_NREQ) = R4
    R4 = DM(LK_BN)
    COMP(R4, R13)
    IF NE RTS
    I4 = LK_BLK
    R7 = 0                      # words in the block
    R5 = DM(LK_CL0)
    R6 = DM(LK_SENT0)
    COMP(R5, R6)
    IF EQ JUMP rq7
    DM(LK_SENT0) = R5
    DM(I4, M1) = R5
    R7 = R7 + 1
rq7:
    R5 = DM(LK_CL7SEQ)
    R6 = DM(LK_SENT7)
    COMP(R5, R6)
    IF EQ JUMP rqf
    DM(LK_SENT7) = R5
    R5 = DM(LK_CL7)
    DM(I4, M1) = R5
    R7 = R7 + 1
rqf:
    R5 = DM(LK_IDCNT)
    COMP(R5, R13)
    IF EQ JUMP rqa
    DM(LK_IDCNT) = R13
    R5 = DM(LK_IDWORD)
    DM(I4, M1) = R5
    R7 = R7 + 1
rqa:
    R5 = DM(LK_CLASEQ)
    R6 = DM(LK_SENTA)
    COMP(R5, R6)
    IF EQ JUMP rqm
    DM(LK_SENTA) = R5
    R5 = DM(LK_CLA)
    DM(I4, M1) = R5
    R7 = R7 + 1
rqm:
    R5 = DM(LK_STATUS)
    DM(I4, M1) = R5
    R7 = R7 + 1
    DM(LK_BN) = R7
    DM(LK_BI) = R13
    # the 40-byte transmit block [I 125d8e..125daf, b2c66]: ten words MSB first, the block words, then the main word repeated
    I4 = TXB
    R6 = 0                      # word index
    R8 = 0xFF
rqb:
    R5 = R7 - 1
    R4 = MIN(R6, R5)
    I5 = R4
    MODIFY(I5, LK_BLK)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R5 = DM(0, I5)
    MODIFY(I5, -(LK_BLK))
    R4 = LSHIFT R5 BY -24
    DM(I4, M1) = R4
    R4 = LSHIFT R5 BY -16
    R4 = R4 AND R8
    DM(I4, M1) = R4
    R4 = LSHIFT R5 BY -8
    R4 = R4 AND R8
    DM(I4, M1) = R4
    R4 = R5 AND R8
    DM(I4, M1) = R4
    R6 = R6 + 1
    R4 = 10
    COMP(R6, R4)
    IF LT JUMP rqb
    # the SPI to transmit [I 12cdb3 + 12cd63]: DMA off, SPIEN off, TXFLSH, SPIEN, block, DMA on (transmit), TXFLSH off
    DM(SPIDMACB) = R13
    R4 = 0x40202                # TXFLSH, MSBF, WL 8, TIMOD DMA
    DM(SPICTLB) = R4
    DM(SPIFLGB) = R13
    DM(SPIBAUDB) = R13
    R4 = 0x44202                # + SPIEN
    DM(SPICTLB) = R4
    R4 = TXB & 0x7FFFF
    DM(IISPIB) = R4
    R4 = 1
    DM(IMSPIB) = R4
    R4 = 40
    DM(CSPIB) = R4
    DM(CPSPIB) = R13            # not chained
    R4 = 1                      # SPIDEN, transmit (SPIRCV = 0)
    DM(SPIDMACB) = R4
    R4 = 0x4202                 # TXFLSH off
    DM(SPICTLB) = R4
    R4 = EMUCLK                 # (16) start of the reply, for lp_tx's timeout
    DM(LK_TXT0) = R4
    R4 = PROBE
    COMP(R4, R13)
    IF EQ JUMP fr_hs
    R5 = 7                      # O705RX17P keeps the reply handshake of the A image
    COMP(R4, R5)
    IF NE RTS                   # probe image: HSK0 carries the diagnostics (pr_tick), not the reply handshake
fr_hs:
    BIT SET FLAGS HSK0          # [I 126f72]
    RTS
# The reply goes out by transmit DMA (f_req); link_poll (lp_tx) ends it with ICOM's test (0x28 - CSPIB) >= 4 n + 9 [I 125c5b; n =
# changed classes, DM b2c9a; then 126f8a.. receive again and 126fa0 BIT CLR FLAGS 0x10]. CSPIB counts DMA moves, which run
# 5 bytes ahead of the wire (SPIB_TX_PREFETCH of the runner's SPIB model [G]: 4-deep DMA FIFO + the shift register), so the
# test is true after n + 1 words on the wire: the changed words and ONE main word.
# RBT_CS_IF hand-over [own] (reasoning: dsp/CONVERTERS.md section 5). The net (balls B1 ADDR0 and K2
# DPI_P04 [C p81 365 252 140 100, 370 640 110 130] and a bidirectional FPGA port [C p81 790 676 310 70])
# is driven by us only while the CPU's last word 02 selects FPGA boot route 2 (bits 5..4 = 10), the
# state in which ICOM's program owns the line as the flash select [I 126414: its first SPI use waits
# for exactly this word; 12cfa3 / 12cbbc pull it low / high]. In any other route FLAG8 is an input and
# the FPGA or the pull-ups hold the line. We only ever drive HIGH (flash not selected): the enable only
# when the pin reads high, then the value high; the value is never cleared.
rbt_cs:                         # R3 = word 02; keeps R0, R2, R3, R6
    R4 = LSHIFT R3 BY -4
    R5 = 3
    R4 = R4 AND R5
    R5 = 2
    COMP(R4, R5)
    IF NE JUMP rc_rel
    # A flag that becomes an output starts at the level its pin reads [D PGR rev 2.4 p.A-12; runner FLAGS pin model]: so the
    # enable is set only if FLG8 reads HIGH now (pull-ups; nobody else pulls it low). If it reads low, FLAG8 stays an input,
    # the refusal is counted in LK_CS8LOW and the converter routine of dsp_conv sees FLAG8 not driven (error 1, 7E 04) [review
    # 2026-12-08, MEDIUM 1]. (If FLAG8 is already our output, FLG8 is its value, high, and the enable write changes nothing.)
    # Left: the 2 instructions between this read and the enable write.
    R4 = FLAGS
    R5 = F_CS8
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ JUMP rc_low
    BIT SET FLAGS F_CS8_OE      # output: starts at the pin level just read high; the value of this write is ignored
    BIT SET FLAGS F_CS8         # value high, given by a separate write as the PGR asks (p.A-12 / 4-89); never cleared
    RTS
rc_low:
    R4 = DM(LK_CS8LOW)
    R4 = R4 + 1
    DM(LK_CS8LOW) = R4
    RTS
rc_rel:
    CALL conv_leave             # a running converter sequence stops and releases DPI_P01 / P03 first (src/conv.inc)
    BIT CLR FLAGS F_CS8_OE
    RTS

f_idle:                         # reply sent: receive again, then HSK0 low [I 126f8a: 12cd1c + 12cccc, 126fa0]
    R4 = DM(P17_NIDL)           # (17) returns to receive
    R4 = R4 + 1
    DM(P17_NIDL) = R4
    CALL sc_idle                # (21) a panorama frame is over
    CALL lk_rx_arm
    DM(LK_BN) = R13
    DM(LK_BI) = R13
    R4 = PROBE
    COMP(R4, R13)
    IF EQ JUMP fi_hs
    R5 = 7
    COMP(R4, R5)
    IF NE RTS                   # probe image: HSK0 is pr_tick's
fi_hs:
    BIT CLR FLAGS HSK0
    RTS

# ---- PROBE = 1 (image O705RX06P, receive only, diagnostics; 2026-12-08 night) ------------------------------------------------
# HSK0 is a diagnostic output once the start-up is over (PR_ON, set in dsp_rx.asm after HSK1 low); HSK1 behaves as in 06A.
# Called at the start of every link_poll (core-timer tick, 50 us, and the frame interrupt, 20.8 us, once the FPGA clocks run):
#   - heartbeat: the first 8 polls of every 4096 toggle HSK0 (a burst of 8 edges at the poll period: 50 us = only the core
#     timer polls, 20.8 us = the frame interrupt polls), every ~205 ms (timer) / ~85 ms (frame interrupt)
#   - outside the bursts: one toggle per poll while PR_PEND > 0; link_poll adds 1 per byte the SPIB receive DMA delivered
#     (so a 4-byte word = 4 edges, at least one poll period apart)
.equ PR_ON, LKX + 26
.equ PR_CNT, LKX + 27
.equ PR_PEND, LKX + 28
pr_tick:
    R4 = DM(PR_ON)
    COMP(R4, R13)
    IF EQ RTS
    R4 = PROBE                  # the heartbeat is O705RX06P's (PROBE = 1) only; PROBE = 2 counts bytes in PR_PEND only
    R5 = 1
    COMP(R4, R5)
    IF NE RTS
    R4 = DM(PR_CNT)
    R4 = R4 + 1
    DM(PR_CNT) = R4
    R5 = 4095
    R5 = R4 AND R5
    R6 = 8
    COMP(R5, R6)
    IF LT JUMP pr_tgl
    R5 = DM(PR_PEND)
    COMP(R5, R13)
    IF EQ RTS
    R5 = R5 - 1
    DM(PR_PEND) = R5
pr_tgl:
    BIT TGL FLAGS HSK0
    RTS

lk_rx_arm:                      # SPIB to receive, ICOM's 12cd1c + 12cccc; the ring and the byte count restart (uses R4)
    DM(SPIDMACB) = R13
    R4 = 0x80206                # RXFLSH, MSBF, WL 8, SENDZ, TIMOD DMA (SPIEN off: RX / TX buffers flushed)
    DM(SPICTLB) = R4
    DM(SPIFLGB) = R13
    R4 = 0x82                   # (12) as ICOM [I 12cd2f: SPIDMACB = 0x82, SPIRCV + DMA FIFO flush, before SPIEN]
    DM(SPIDMACB) = R4
    DM(SPIBAUDB) = R13
    R4 = 0x84206                # + SPIEN
    DM(SPICTLB) = R4
    # (13) the first block from the registers, as ICOM [I 12ccd3..12cce0: IISPIB = buffer - 0x80000, IMSPIB = 1, CSPIB = 0x28,
    # then CPSPIB]. 12P on the radio: with only CP written the DMA stayed idle with II = C = 0 (SPIDMACB 0x3013: DMA FIFO full,
    # SPIDMAS 0; SPISTATB ROVF + RXS after 020000A0): the chain is loaded only when the first block ends, not at enable.
    R4 = RING & 0x7FFFF
    DM(IISPIB) = R4
    R4 = 1
    DM(IMSPIB) = R4
    R4 = RINGN
    DM(CSPIB) = R4
    R4 = (RINGTCB + 3) & 0x7FFFF # as ICOM's CP 0x386e5 (12cccc): address - 0x80000, bit 19 (PCI) clear
    DM(CPSPIB) = R4
    R4 = 0x13                   # SPIDEN | SPIRCV | SPICHEN: chained, the TCB points to itself
    DM(SPIDMACB) = R4
    R4 = 0x4206                 # RXFLSH off
    DM(SPICTLB) = R4
    DM(LK_RP) = R13
    DM(LK_NB) = R13
    DM(LK_ACC) = R13
    RTS

# ---- core start-up as ICOM's program, 2026-12-08 night (after O705RX06P: no HSK0 edge at all after HSK1 low) -------------------
# 06P showed: the stream was taken, the start-up ran to its last step (HSK1 low), then neither the core timer nor the frame
# interrupt ever reached link_poll (RADIO_TEST.md H1). ICOM's program [I r1_306.lst] does three things before its first
# interrupt that ours did not do; core_init and pll_init do them now, before board_init:
#   - its kernel clears IMASK and IRPTL [I kernel 8C006 / 8C007] (ours does now too: boot_kernel.asm), its C run-time start clears
#     LIRPTL, IMASKP and IRPTL and flushes the cache [I 130d1c..130d29], zeroes every L register [I 130d3a..130d54] and gives MODE1 /
#     MMASK known values [I 130d6d..130d73]. Ours ran with what the boot ROM left: IMASK bits (at least P1I), LIRPTL masks, IMASKP
#     and MODE1 / MODE2 / L registers unknown - in the model all of them are 0 (sharc_core.c sharc_core_reset), on silicon not
#     necessarily. With NESTM = 0 a single IMASKP bit left set blocks every interrupt for good ([D] PGR rev 2.4 "Interrupt
#     Nesting Mode" p.4-41; the model: sharc_core.c service_interrupt), which is exactly 06P's picture.
#   - its PLL routine [I 1274fe..1275c4] is the anomaly-15000020 sequence ([D] ADSP-2147x anomaly list NR004019I p.9-10): DIVEN,
#     bypass + INDIV, out of bypass, PLLM 20 + bypass, wait, out of bypass, PLLD / EPCKR. Ours (and our kernel) wrote PMCTL = 0x14
#     in one go, without bypass: [D] HWR rev 1.1 p.23-7 "Bypass mode must be used if any runtime VCO clock change is required".
#     The core clock of 03..07 on silicon is therefore unknown (the model always runs 245.76 MHz); O705RX08P measures it.
core_init:
    BIT SET MODE2 0x10          # CADIS, FLUSH CACHE, cache on again [I 130d1c..130d22]
    FLUSH CACHE
    BIT CLR MODE2 0x10
    LIRPTL = 0                  # [I 130d25: LRPTL = 0]
    IMASKP = 0                  # [I 130d27]
    IRPTL = 0                   # [I 130d29]
    IMASK = 0                   # [I kernel 8C006]
    MODE1 = 0                   # IRPTEN, NESTM, SIMD, secondary registers, bit reversal, CBUFEN off: the state the model resets to
    MMASK = 0x200000            # PEYEN cleared on a status push (reset value)
    BIT CLR MODE2 0x380067      # IRQ0-2E, TIMEN, EXTCADIS, CAFRZ, IIRAE, U64MAE ([D] PGR table A-2)
    L0 = 0                      # [I 130d3a..130d54]
    L1 = 0
    L2 = 0
    L3 = 0
    L4 = 0
    L5 = 0
    L6 = 0
    L7 = 0
    L8 = 0
    L9 = 0
    L10 = 0
    L11 = 0
    L12 = 0
    L13 = 0
    L14 = 0
    L15 = 0
    RTS

pll_init:                       # ICOM's 1274fe step by step: CCLK = 12.288 MHz x 2 x 20 / 2 = 245.76 MHz
    R0 = DM(PMCTL)
    R1 = 0xFFFFFF3F             # PLLD = 00 (/2) [I 127506: & ~0xC0]
    R0 = R0 AND R1
    R1 = 0x200                  # + DIVEN [I 12750c: BSET 9]
    R0 = R0 OR R1
    DM(PMCTL) = R0
    R2 = 64
    CALL pl_wait
    R0 = DM(PMCTL)              # (DIVEN reads back as 0)
    R1 = 0xFFFFFDFF
    R0 = R0 AND R1
    R1 = 0x8100                 # PLLBP | INDIV: the first bypass [I 12752c]
    R0 = R0 OR R1
    DM(PMCTL) = R0
    R2 = 2560                   # 5120 CCLK >= 4096 (anomaly 15000020 step 4) [I 12753b: 0x200 passes of a ~10-cycle loop]
    CALL pl_wait
    R0 = DM(PMCTL)
    R1 = 0xFFFF7FFF             # out of bypass [I 12754e]
    R0 = R0 AND R1
    DM(PMCTL) = R0
    R2 = 64
    CALL pl_wait
    R0 = DM(PMCTL)
    R1 = 0xFFFFFEC0             # PLLM and INDIV cleared [I 127569: & -0x140, & ~0x3F by the OR value's field]
    R0 = R0 AND R1
    R1 = 0x8014                 # PLLBP | PLLM 20 [I 12756f]
    R0 = R0 OR R1
    DM(PMCTL) = R0
    R2 = 2560
    CALL pl_wait
    R0 = DM(PMCTL)
    R1 = 0xFFFF7FFF             # out of bypass: VCO 491.52 MHz [I 12758d]
    R0 = R0 AND R1
    DM(PMCTL) = R0
    R2 = 64
    CALL pl_wait
    R0 = DM(PMCTL)
    R1 = 0xFFE3FF3F             # PLLD /2, EPCKR 000 [I 1275a8]
    R0 = R0 AND R1
    DM(PMCTL) = R0
    R2 = 64
    CALL pl_wait
    RTS
pl_wait:                        # R2 passes of 2 instructions
    R2 = R2 - 1
    IF NE JUMP pl_wait
    RTS

# ---- PROBE = 2: image O705RX08P (receive only, diagnostics) ---------------------------------------------------------------------
# Before HSK1 low (interrupts off): p8_stage gives one HSK0 LOW pulse of 500 us (+ 500 us high) per start-up stage reached; the
# loader of `dsp load` counts each as one "HSK0 pause" (m_boot_glue.h mb_sharc_ram), so its line "..., N pauses" = the last stage:
#   1 entry of start (the kernel's jump to the program worked)   2 core_init done   3 pll_init done (PLL at 245.76 MHz)
#   4 board pins, link and core timer set up (board_init)       5 both codecs done (board_init returned)
#   6 module inits, SPORT2 / SPORT4 on, P8I unmasked: the last step before MODE1 IRPTEN
# After HSK1 low: the main loop (no IDLE; interrupts are taken only in its two-NOP window, so no register or ASTAT of its own is
# ever live across an interrupt) sends a status frame on HSK0 about every 19 ms (idle level HIGH):
#   sync LOW 1000 us (nominal at 245.76 MHz: the width measured by `dsp pins` = 1000 us x 245.76 MHz / real CCLK), HIGH 300 us,
#   then 8 bits, each LOW 100 us (0) or 300 us (1) + HIGH 200 us, in this order:
#     T core-timer interrupts were taken since the previous frame       F SPORT4 frame interrupts were taken since the previous frame
#     C TCOUNT is counting (two reads differ)                             B the SPIB receive DMA has delivered bytes (ever)
#     P IMASKP != 0 when the kernel started (left by the boot ROM)        L an unmasked interrupt was latched when the kernel started
#     M IMASK != 0 when the kernel started                                S a PC / status / loop stack was not empty then
#   then HIGH 15 ms.
# p8_mark_in / p8_mark_out: inside the first P8_MKN interrupts (timer or frame) HSK0 is LOW: if the program dies INSIDE its first
# interrupt, `dsp pins` finds HSK0 = 0 and no edges (outside: HSK0 = 1 and no edges).
.equ P8, 0xB2400
.equ P8_TMRN, P8 + 0            # core-timer interrupts taken (all images)
.equ P8_SPN, P8 + 1             # frame interrupts taken (all images)
.equ P8_TMRL, P8 + 2            # their values at the previous frame
.equ P8_SPL, P8 + 3
.equ P8_MK, P8 + 4              # interrupts still to be marked on HSK0
.equ P8_I, P8 + 5               # phase index 0..17 of the status frame
.equ P8_T0, P8 + 6              # EMUCLK at the start of the phase
.equ P8_DUR, P8 + 7             # its length in core cycles
.equ P8_TAB, P8 + 0x10          # 18 phase lengths: even = LOW, odd = HIGH
.equ P8_MKN, 4
.equ KSNAP, 0xE3FF0             # boot_kernel.asm: MODE1 IMASK IRPTL LIRPTL IMASKP MODE2 STKYX PMCTL at kernel entry
.data P8
.zero 0x40

p8_wait:                        # R10 core cycles (EMUCLK); uses R11, R12
    R11 = EMUCLK
pw1:
    R12 = DM(P14_WIN)           # 14P: an interrupt window per pass, the registers of the report kept in memory meanwhile
    COMP(R12, R13)
    IF EQ JUMP pw2
    DM(P14_SV + 0) = R9
    DM(P14_SV + 1) = R10
    DM(P14_SV + 2) = R11
    DM(P14_SV + 3) = R14
    DM(P14_SV + 4) = R15
    BIT SET MODE1 IRPTEN
    NOP
    NOP
    BIT CLR MODE1 IRPTEN
    NOP
    R9 = DM(P14_SV + 0)
    R10 = DM(P14_SV + 1)
    R11 = DM(P14_SV + 2)
    R14 = DM(P14_SV + 3)
    R15 = DM(P14_SV + 4)
pw2:
    R12 = EMUCLK
    R12 = R12 - R11
    COMP(R12, R10)
    IF LT JUMP pw1
    RTS

p8_stage:                       # PROBE = 2: one LOW pulse on HSK0 (interrupts off); uses R10..R12
    R10 = PROBE
    R11 = 2
    COMP(R10, R11)
    IF LT RTS                   # PROBE 2 .. 6 (08P .. 16P); not 7 (17P keeps the A image's HSK0)
    R11 = 7
    COMP(R10, R11)
    IF EQ RTS
    BIT CLR FLAGS HSK0
    R10 = 122880                # 500 us
    CALL p8_wait
    BIT SET FLAGS HSK0
    R10 = 122880
    CALL p8_wait
    RTS

p8_mark_in:                     # interrupt entry (R13 = 0); uses R4
    R4 = DM(P8_MK)
    COMP(R4, R13)
    IF EQ RTS
    BIT CLR FLAGS HSK0
    RTS
p8_mark_out:                    # interrupt exit; uses R4
    R4 = DM(P8_MK)
    COMP(R4, R13)
    IF EQ RTS
    R4 = R4 - 1
    DM(P8_MK) = R4
    BIT SET FLAGS HSK0
    RTS

p8_arm:                         # PROBE = 2, interrupts off, just before MODE1 IRPTEN: marks, first frame 5 ms after
    R0 = P8_MKN
    DM(P8_MK) = R0
    R0 = 17
    DM(P8_I) = R0
    R0 = EMUCLK
    DM(P8_T0) = R0
    R0 = 1228800
    DM(P8_DUR) = R0
    RTS

p8_main:                        # PROBE = 2 main loop (entered with MODE1 IRPTEN set)
    BIT SET MODE1 IRPTEN        # the window: pending interrupts are taken here, nothing of ours is live
    NOP
    NOP
    BIT CLR MODE1 IRPTEN
    NOP
    R0 = EMUCLK
    R1 = DM(P8_T0)
    R0 = R0 - R1
    R1 = DM(P8_DUR)
    COMP(R0, R1)
    IF LT JUMP p8_main
    R1 = DM(P8_T0)              # the next phase starts where this one ended
    R2 = DM(P8_DUR)
    R1 = R1 + R2
    DM(P8_T0) = R1
    R2 = DM(P8_I)
    R2 = R2 + 1
    R3 = 18
    COMP(R2, R3)
    IF LT JUMP p8_ph
    CALL p8_frame
    R2 = 0
p8_ph:
    DM(P8_I) = R2
    I4 = R2
    MODIFY(I4, P8_TAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R3 = DM(0, I4)
    MODIFY(I4, -(P8_TAB))
    DM(P8_DUR) = R3
    R3 = 1
    R3 = R2 AND R3
    COMP(R3, R13)
    IF NE JUMP p8_hi
    BIT CLR FLAGS HSK0
    JUMP p8_main
p8_hi:
    BIT SET FLAGS HSK0
    JUMP p8_main

p8_frame:                       # the 18 phase lengths of the next frame (interrupts off)
    M4 = 1
    I4 = P8_TAB
    R8 = 245760                 # sync LOW 1000 us
    DM(I4, M4) = R8
    R8 = 73728                  # HIGH 300 us
    DM(I4, M4) = R8
    R0 = DM(P8_TMRN)            # T
    R1 = DM(P8_TMRL)
    DM(P8_TMRL) = R0
    R5 = R0 - R1
    CALL p8_bit
    R0 = DM(P8_SPN)             # F
    R1 = DM(P8_SPL)
    DM(P8_SPL) = R0
    R5 = R0 - R1
    CALL p8_bit
    R0 = TCOUNT                 # C
    NOP
    NOP
    NOP
    NOP
    R1 = TCOUNT
    R5 = R0 - R1
    CALL p8_bit
    R5 = DM(PR_PEND)            # B (link_poll adds one per byte; only pr_tick of PROBE = 1 takes it down)
    CALL p8_bit
    R5 = DM(KSNAP + 4)          # P
    CALL p8_bit
    R0 = DM(KSNAP + 2)          # L: IRPTL & IMASK, or LIRPTL latches (bits 9..0) & its masks (bits 19..10)
    R1 = DM(KSNAP + 1)
    R5 = R0 AND R1
    R0 = DM(KSNAP + 3)
    R1 = LSHIFT R0 BY -10
    R0 = R0 AND R1
    R1 = 0x3FF
    R0 = R0 AND R1
    R5 = R5 OR R0
    CALL p8_bit
    R5 = DM(KSNAP + 1)          # M
    CALL p8_bit
    R0 = DM(KSNAP + 6)          # S: PCEM (22), SSEM (24), LSEM (26) not all set
    R1 = 0x05400000
    R0 = R0 AND R1
    R5 = R0 XOR R1
    CALL p8_bit
    R8 = 3686400                # the last HIGH: 15 ms
    DM(P8_TAB + 17) = R8
    RTS
p8_bit:                         # R5 != 0: LOW 300 us, else 100 us; then HIGH 200 us
    R8 = 24576
    COMP(R5, R13)
    IF EQ JUMP pb0
    R8 = 73728
pb0:
    DM(I4, M4) = R8
    R8 = 49152
    DM(I4, M4) = R8
    RTS

# ---- PROBE = 3: image O705RX09P (receive only, diagnostics; after 08P: 8 stages reached? see RADIO_TEST.md) ---------------------
# 08P on the radio: all start-up stages, HSK1 low, then not one frame and HSK0 = 1: the program lost control at MODE1 IRPTEN
# (the first interrupt went somewhere and never came back, before p8_mark_in could run). 09P therefore does NOT enable any
# interrupt after HSK1 low. Phases, switched by the owner with `dsp word 0x02000030` (a boot-select word diag allows):
#   A (0): MODE1 IRPTEN off. The main loop polls the link itself (link_poll: 020000A0 -> HSK1 high) and reads the TMZHI / P8I
#          latches from IRPTL / LIRPTL (T, F), clearing them. Frames come from the main loop's EMUCLK count only.
#   B (1): MODE1 IRPTEN in the main loop's two-NOP window, only TMZHI unmasked (the core timer -> tmr_isr -> link_poll).
#   C (2): + P8I (SPORT4) unmasked.
# Entering B or C arms the HSK0 marks again (the first 4 interrupts hold HSK0 low inside their handler).
# Frame: sync LOW 1000 us, HIGH 300 us, 14 bits (LOW 100 us = 0 / 300 us = 1, HIGH 200 us), HIGH 15 ms:
#   T timer latch seen (A) / timer interrupts (B, C)   F P8I latch seen (A) / frame interrupts (C)   C TCOUNT counts
#   B SPIB bytes ever   H HSK1 raised by the link (020000A0 decoded)   Q1 Q0 phase (00 A, 01 B, 10 C)
#   V IIVT = 1 in SYSCTL at kernel entry   W IIVT = 1 in SYSCTL now   I vector slots 4 / 19 read back = JUMP tmr_isr / sp4_ent
#   P L M S as 08P (IMASKP, latched + unmasked, IMASK, stacks at kernel entry)
.equ P9_PH, P8 + 8
.equ P9_REQ, P8 + 9
.equ P9_REQL, P8 + 10
.equ P9_TL, P8 + 11
.equ P9_FL, P8 + 12
.equ P9_N, 30                   # phases per frame
.equ KSNAP2, 0xE3FE8            # boot_kernel.asm: SYSCTL at kernel entry

p9_arm:                         # interrupts off: P8I masked again, phase A, first frame 5 ms after HSK1 low
    BIT CLR LIRPTL 0x1000
    DM(P9_PH) = R13
    R0 = P9_N - 1
    DM(P8_I) = R0
    R0 = EMUCLK
    DM(P8_T0) = R0
    R0 = 1228800
    DM(P8_DUR) = R0
    RTS

p9_main:
    R0 = DM(P9_PH)
    COMP(R0, R13)
    IF EQ JUMP p9_poll
    BIT SET MODE1 IRPTEN        # phases B / C: the window, as 08P
    NOP
    NOP
    BIT CLR MODE1 IRPTEN
    NOP
    JUMP p9_rq
p9_poll:                        # phase A: no interrupt; the latches and the link by polling
    R0 = IRPTL
    R1 = 0x10                   # TMZHI
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ JUMP pp1
    DM(P9_TL) = M1
    BIT CLR IRPTL 0x400010      # TMZHI, TMZLI
pp1:
    R0 = LIRPTL
    R1 = 4                      # P8I latch
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ JUMP pp2
    DM(P9_FL) = M1
    BIT CLR LIRPTL 0x4
pp2:
    R0 = DM(SPCTL4)             # keep SPORT4 A / B drained (status tested first: no core hang), so the P8I latch keeps coming
    R1 = 0xC0000000
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ JUMP pp3
    R0 = DM(RXSP4A)
pp3:
    R0 = DM(SPCTL4)
    R1 = 0x18000000
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ JUMP pp4
    R0 = DM(RXSP4B)
pp4:
    CALL link_poll
p9_rq:
    R0 = DM(P9_REQ)
    R1 = DM(P9_REQL)
    COMP(R0, R1)
    IF EQ JUMP p9_t
    DM(P9_REQL) = R0
    R1 = DM(P9_PH)
    R1 = R1 + 1
    R2 = 2
    R1 = MIN(R1, R2)
    DM(P9_PH) = R1
    R0 = P8_MKN
    DM(P8_MK) = R0
    COMP(R1, R2)
    IF NE JUMP p9_t
    BIT SET LIRPTL 0x1000       # phase C: P8I unmasked
p9_t:
    R0 = EMUCLK
    R1 = DM(P8_T0)
    R0 = R0 - R1
    R1 = DM(P8_DUR)
    COMP(R0, R1)
    IF LT JUMP p9_main
    R1 = DM(P8_T0)
    R2 = DM(P8_DUR)
    R1 = R1 + R2
    DM(P8_T0) = R1
    R2 = DM(P8_I)
    R2 = R2 + 1
    R3 = P9_N
    COMP(R2, R3)
    IF LT JUMP p9_phs
    CALL p9_frame
    R2 = 0
p9_phs:
    DM(P8_I) = R2
    I4 = R2
    MODIFY(I4, P8_TAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R3 = DM(0, I4)
    MODIFY(I4, -(P8_TAB))
    DM(P8_DUR) = R3
    R3 = 1
    R3 = R2 AND R3
    COMP(R3, R13)
    IF NE JUMP p9_hi
    BIT CLR FLAGS HSK0
    JUMP p9_main
p9_hi:
    BIT SET FLAGS HSK0
    JUMP p9_main

p9_frame:                       # 30 phase lengths (interrupts off)
    M4 = 1
    I4 = P8_TAB
    R8 = 245760
    DM(I4, M4) = R8
    R8 = 73728
    DM(I4, M4) = R8
    R0 = DM(P8_TMRN)            # T: timer interrupts since the last frame, or the polled latch
    R1 = DM(P8_TMRL)
    DM(P8_TMRL) = R0
    R5 = R0 - R1
    R0 = DM(P9_TL)
    R5 = R5 OR R0
    DM(P9_TL) = R13
    CALL p8_bit
    R0 = DM(P8_SPN)             # F
    R1 = DM(P8_SPL)
    DM(P8_SPL) = R0
    R5 = R0 - R1
    R0 = DM(P9_FL)
    R5 = R5 OR R0
    DM(P9_FL) = R13
    CALL p8_bit
    R0 = TCOUNT                 # C
    NOP
    NOP
    NOP
    NOP
    R1 = TCOUNT
    R5 = R0 - R1
    CALL p8_bit
    R5 = DM(PR_PEND)            # B
    CALL p8_bit
    R5 = DM(LK_H1DONE)          # H
    CALL p8_bit
    R0 = DM(P9_PH)              # Q1, Q0
    R1 = 2
    R5 = R0 AND R1
    CALL p8_bit
    R1 = 1
    R5 = R0 AND R1
    CALL p8_bit
    R0 = DM(KSNAP2)             # V
    R1 = 4
    R5 = R0 AND R1
    CALL p8_bit
    R0 = DM(SYSCTL)             # W
    R1 = 4
    R5 = R0 AND R1
    CALL p8_bit
    R5 = 1                      # I: both vector slots read back as built
    PX = PM(0x8C010)
    R0 = PX2
    R1 = 0x063E0008
    COMP(R0, R1)
    IF NE R5 = R5 XOR R5
    R0 = PX1
    R1 = (tmr_isr & 0xFFFF) << 16  # a 48-bit word sits in PX bits 63..16 ([D] PGR fig. 2-2): PX1 = its low 16 bits << 16
    COMP(R0, R1)
    IF NE R5 = R5 XOR R5
    PX = PM(0x8C04C)
    R0 = PX2
    R1 = 0x063E0008
    COMP(R0, R1)
    IF NE R5 = R5 XOR R5
    R0 = PX1
    R1 = (sp4_ent & 0xFFFF) << 16
    COMP(R0, R1)
    IF NE R5 = R5 XOR R5
    CALL p8_bit
    R5 = DM(KSNAP + 4)          # P
    CALL p8_bit
    R0 = DM(KSNAP + 2)          # L
    R1 = DM(KSNAP + 1)
    R5 = R0 AND R1
    R0 = DM(KSNAP + 3)
    R1 = LSHIFT R0 BY -10
    R0 = R0 AND R1
    R1 = 0x3FF
    R0 = R0 AND R1
    R5 = R5 OR R0
    CALL p8_bit
    R5 = DM(KSNAP + 1)          # M
    CALL p8_bit
    R0 = DM(KSNAP + 6)          # S
    R1 = 0x05400000
    R0 = R0 AND R1
    R5 = R0 XOR R1
    CALL p8_bit
    R8 = 3686400
    DM(P8_TAB + P9_N - 1) = R8
    RTS

# ---- PROBE = 4: image O705RX10P (receive only, diagnostics; after 09P: HSK0 toggled once per main-loop pass) --------------------
# 09P on the radio: alive, no interrupts, but its frame scheduler advanced one phase per pass (~15 us): the phase lengths it READ
# from DM(P8_TAB, I4) were not the ones p9_frame WROTE with DM(I4, M4), and the polled link never decoded 020000A0 (link_poll
# reads the SPIB ring with the same form, R3 = DM(RING, I4)). 10P keeps no timing in memory: the report is sent from registers,
# the EMUCLK waits of the stage pulses (proven on the radio) and immediate constants only, and it measures the memory forms.
# After HSK1 low (no interrupt ever): endless frames, idle HSK0 HIGH, ms scale for 10 us sampling:
#   sync LOW 5 ms, HIGH 1 ms, then 16 bits MSB first, each LOW 1 ms (0) / 3 ms (1) + HIGH 1 ms, then HIGH ~20 ms (link polled).
#   bits 15..12 = index k (0..15, +1 per frame), bits 11..0 = value k:
#    0  0xA5C (decode check)
#    1  self-tests: 11 abs write/read  10 DM(imm, I4) read  9 DM(I4, M4) write  8 DMA-loaded .data (IDTAB[0])  7 vector slots 4 / 19
#       6 IIVT at kernel entry  5 IIVT now  4 TCOUNT counts  3 TMZHI latch  2 P8I latch  1 HSK1 raised (link)  0 SPIB DMA moved
#    2 / 4  SYSCTL at kernel entry bits 11..0 / 23..12    3  SYSCTL now bits 11..0 (IMDW0..2 = bits 9..11)
#    5 / 6  IMASK at entry bits 11..0 / 23..12    7  IMASKP at entry 11..0    8  LIRPTL at entry 11..0    9  MODE1 at entry 11..0
#    10 MODE2 at entry 15..4    11 STKYX at entry 27..16    12 SPIB ring bytes (II - RING) & 0xFF << 4 | LK_NFR & 15
#    13 the last ring byte << 4 | LK_NB    14 (11P) memory-form tests (pv_m)    15 PMCTL now 11..0
.equ P10_T, P8 + 0x38           # self-test words (2)

p10_bit:                        # R14 bit 15 -> pulse; R14 <<= 1 (uses R10..R12)
    BIT CLR FLAGS HSK0
    R10 = 245760                # 1 ms
    R11 = 0x8000
    R11 = R14 AND R11
    COMP(R11, R13)
    IF EQ JUMP pb10
    R10 = 737280                # 3 ms
pb10:
    CALL p8_wait
    BIT SET FLAGS HSK0
    R10 = 245760
    CALL p8_wait
    R14 = LSHIFT R14 BY 1
    RTS

p10_main:
    I3 = 0
p10_fr:
    CALL p14_phase              # 14P only (PROBE = 5): the phase asked for with `dsp word 0x02000030`
    CALL p10_val                # R15 = value of index I3 (12 bits)
    R14 = I3
    R14 = LSHIFT R14 BY 12
    R14 = R14 OR R15
    BIT CLR FLAGS HSK0          # sync
    R10 = 1228800
    CALL p8_wait
    BIT SET FLAGS HSK0
    R10 = 245760
    CALL p8_wait
    R9 = 16                     # (11P) a register count, no DO loop: a CALL among the last three instructions of a loop
p10_b:                          # decrements the counter twice ([D] PGR 4-55, 4-74): 10P sent 8 of its 16 bits
    CALL p10_bit
    R9 = R9 - 1
    IF NE JUMP p10_b
    I0 = 400                    # the gap: the link polled (020000A0 -> HSK1 high if the ring reads right); I0 survives the hooks
p10_l:
    CALL link_poll
    MODIFY(I0, -1)
    R0 = I0
    COMP(R0, R13)
    IF NE JUMP p10_l
    R10 = 2457600               # + 10 ms
    CALL p8_wait
    R0 = I3
    R0 = R0 + 1
    R1 = 15
    R0 = R0 AND R1
    I3 = R0
    JUMP p10_fr

p10_val:                        # R15 = value for index I3 (registers, absolute reads, IOP reads only)
    R0 = I3
    R1 = 0xFFF
    R15 = 0xA5C
    COMP(R0, R13)
    IF EQ RTS
    R2 = 1
    COMP(R0, R2)
    IF EQ JUMP pv_t
    R2 = 14
    COMP(R0, R2)
    IF EQ JUMP pv_m
    JUMP p12_val                # (12P) indices 2..13, 15: the SPIB link registers and counters
    R2 = 2
    COMP(R0, R2)
    IF NE JUMP pv3
    R15 = DM(KSNAP2)
    R15 = R15 AND R1
    RTS
pv3:
    R2 = 3
    COMP(R0, R2)
    IF NE JUMP pv4
    R15 = DM(SYSCTL)
    R15 = R15 AND R1
    RTS
pv4:
    R2 = 4
    COMP(R0, R2)
    IF NE JUMP pv5
    R15 = DM(KSNAP2)
    R15 = LSHIFT R15 BY -12
    R15 = R15 AND R1
    RTS
pv5:
    R2 = 5
    COMP(R0, R2)
    IF NE JUMP pv6
    R15 = DM(KSNAP + 1)
    R15 = R15 AND R1
    RTS
pv6:
    R2 = 6
    COMP(R0, R2)
    IF NE JUMP pv7
    R15 = DM(KSNAP + 1)
    R15 = LSHIFT R15 BY -12
    R15 = R15 AND R1
    RTS
pv7:
    R2 = 7
    COMP(R0, R2)
    IF NE JUMP pv8
    R15 = DM(KSNAP + 4)
    R15 = R15 AND R1
    RTS
pv8:
    R2 = 8
    COMP(R0, R2)
    IF NE JUMP pv9
    R15 = DM(KSNAP + 3)
    R15 = R15 AND R1
    RTS
pv9:
    R2 = 9
    COMP(R0, R2)
    IF NE JUMP pv10
    R15 = DM(KSNAP + 0)
    R15 = R15 AND R1
    RTS
pv10:
    R2 = 10
    COMP(R0, R2)
    IF NE JUMP pv11
    R15 = DM(KSNAP + 5)
    R15 = LSHIFT R15 BY -4
    R15 = R15 AND R1
    RTS
pv11:
    R2 = 11
    COMP(R0, R2)
    IF NE JUMP pv12
    R15 = DM(KSNAP + 6)
    R15 = LSHIFT R15 BY -16
    R15 = R15 AND R1
    RTS
pv12:
    R2 = 12
    COMP(R0, R2)
    IF NE JUMP pv13
    R15 = DM(IISPIB)
    R2 = RING & 0x7FFFF
    R15 = R15 - R2
    R2 = 0xFF
    R15 = R15 AND R2
    R15 = LSHIFT R15 BY 4
    R2 = DM(LK_NFR)
    R3 = 15
    R2 = R2 AND R3
    R15 = R15 OR R2
    RTS
pv13:
    R2 = 13
    COMP(R0, R2)
    IF NE JUMP pv14
    R15 = DM(IISPIB)            # the last ring byte, by post-modify read (address = II - 1 in the 19-bit DMA form + 0x80000)
    R2 = RING & 0x7FFFF
    R15 = R15 - R2
    R15 = R15 - 1
    R2 = 0xFF
    R15 = R15 AND R2
    R2 = RING
    R15 = R15 + R2
    I4 = R15
    M4 = 0
    R15 = DM(I4, M4)
    R2 = 0xFF
    R15 = R15 AND R2
    R15 = LSHIFT R15 BY 4
    R2 = DM(LK_NB)
    R3 = 15
    R2 = R2 AND R3
    R15 = R15 OR R2
    RTS
pv14:
    R2 = 14
    COMP(R0, R2)
    IF NE JUMP pv15
    JUMP pv_m                   # (11P) the memory-form tests
pv15:
    R15 = DM(PMCTL)
    R15 = R15 AND R1
    RTS
pv_t:                           # the self-tests -> R15 (bits as listed above)
    R15 = 0
    R4 = 0x12345678             # 11: absolute write / read
    DM(P10_T) = R4
    R5 = DM(P10_T)
    COMP(R4, R5)
    IF NE JUMP t10
    R6 = 0x800
    R15 = R15 OR R6
t10:
    I4 = 0                      # 10: DM(imm, I4) read of the same word
    R5 = DM(P10_T, I4)
    COMP(R4, R5)
    IF NE JUMP t9
    R6 = 0x400
    R15 = R15 OR R6
t9:
    I4 = P10_T + 1              # 9: DM(I4, M4) write, absolute read
    M4 = 1
    R4 = 0x0F1E2D3C
    DM(I4, M4) = R4
    R5 = DM(P10_T + 1)
    COMP(R4, R5)
    IF NE JUMP t8
    R6 = 0x200
    R15 = R15 OR R6
t8:
    R5 = DM(IDTAB)              # 8: a word the kernel's DMA loaded
    R4 = 0xF0333036
    COMP(R4, R5)
    IF NE JUMP t7
    R6 = 0x100
    R15 = R15 OR R6
t7:
    PX = PM(0x8C010)            # 7: vector slots read back
    R4 = PX2
    R5 = 0x063E0008
    COMP(R4, R5)
    IF NE JUMP t6
    R4 = PX1
    R5 = (tmr_isr & 0xFFFF) << 16
    COMP(R4, R5)
    IF NE JUMP t6
    PX = PM(0x8C04C)
    R4 = PX1
    R5 = (sp4_ent & 0xFFFF) << 16
    COMP(R4, R5)
    IF NE JUMP t6
    R6 = 0x80
    R15 = R15 OR R6
t6:
    R4 = DM(KSNAP2)             # 6 / 5: IIVT at entry / now
    R5 = 4
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ JUMP t5
    R6 = 0x40
    R15 = R15 OR R6
t5:
    R4 = DM(SYSCTL)
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ JUMP t4
    R6 = 0x20
    R15 = R15 OR R6
t4:
    R4 = TCOUNT                 # 4
    NOP
    NOP
    NOP
    NOP
    R5 = TCOUNT
    COMP(R4, R5)
    IF EQ JUMP t3
    R6 = 0x10
    R15 = R15 OR R6
t3:
    R4 = IRPTL                  # 3: TMZHI latch (cleared after reading)
    R5 = 0x10
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ JUMP t2
    R6 = 8
    R15 = R15 OR R6
    BIT CLR IRPTL 0x400010
t2:
    R4 = LIRPTL                 # 2: P8I latch
    R5 = 4
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ JUMP t1
    R6 = 4
    R15 = R15 OR R6
    BIT CLR LIRPTL 0x4
t1:
    R4 = DM(LK_H1DONE)          # 1: HSK1 raised by the link
    COMP(R4, R13)
    IF EQ JUMP t0
    R6 = 2
    R15 = R15 OR R6
t0:
    R4 = DM(IISPIB)             # 0: the SPIB DMA moved since lk_rx_arm
    R5 = RING & 0x7FFFF
    COMP(R4, R5)
    IF EQ RTS
    R6 = 1
    R15 = R15 OR R6
    RTS

pv_m:                           # 11P index 14: 11 DM(imm, I4) with I4 = 0 after 3 NOPs; 10 DM(0, I4), I4 = the address, no gap;
    R15 = 0                     # 9 the same after 3 NOPs; 8 the [11] form (MODIFY, NOP, NOP, DM(0, I4)); 7 a write DM(imm, I4),
    R4 = 0x5A3C9617             # I4 = 0, read back absolutely
    DM(P10_T) = R4
    I4 = 0
    NOP
    NOP
    NOP
    R5 = DM(P10_T, I4)
    COMP(R4, R5)
    IF NE JUMP pm10
    R6 = 0x800
    R15 = R15 OR R6
pm10:
    I4 = P10_T
    R5 = DM(0, I4)
    COMP(R4, R5)
    IF NE JUMP pm9
    R6 = 0x400
    R15 = R15 OR R6
pm9:
    I4 = P10_T
    NOP
    NOP
    NOP
    R5 = DM(0, I4)
    COMP(R4, R5)
    IF NE JUMP pm8
    R6 = 0x200
    R15 = R15 OR R6
pm8:
    I4 = 0
    MODIFY(I4, P10_T)
    NOP
    NOP
    R5 = DM(0, I4)
    COMP(R4, R5)
    IF NE JUMP pm7
    R6 = 0x100
    R15 = R15 OR R6
pm7:
    R4 = 0x69C3A51E
    I4 = 0
    NOP
    NOP
    NOP
    DM(P10_T + 1, I4) = R4
    R5 = DM(P10_T + 1)
    COMP(R4, R5)
    IF NE RTS
    R6 = 0x80
    R15 = R15 OR R6
    RTS

# ---- 12P: indices 2..13 and 15 of the 10P / 11P report = the SPIB link as the silicon has it (11P: 020000A0 never reached the
# link: index 12 = 000, index 13 = e30). Raw IOP reads, absolute DM reads only.
#   2 / 3  IISPIB bits 11..0 / 23..12      4  CSPIB 11..0          5 / 6  CPSPIB 11..0 / 23..12
#   7 / 8  SPIDMACB 11..0 / 23..12         9  SPISTATB 11..0       10 / 11  SPICTLB 11..0 / 23..12
#   12  bytes link_poll took (PR_PEND) 11..0     13  RING[0] << 4 | RING[1] >> 4     15  LK_NFR (words decoded) 11..0
p12_val:
    R2 = 2
    COMP(R0, R2)
    IF NE JUMP q3
    R15 = DM(IISPIB)
    JUMP q_lo
q3: R2 = 3
    COMP(R0, R2)
    IF NE JUMP q4
    R15 = DM(IISPIB)
    JUMP q_hi
q4: R2 = 4
    COMP(R0, R2)
    IF NE JUMP q5
    R15 = DM(CSPIB)
    JUMP q_lo
q5: R2 = 5
    COMP(R0, R2)
    IF NE JUMP q6
    R15 = DM(CPSPIB)
    JUMP q_lo
q6: R2 = 6
    COMP(R0, R2)
    IF NE JUMP q7
    R15 = DM(CPSPIB)
    JUMP q_hi
q7: R2 = 7
    COMP(R0, R2)
    IF NE JUMP q8
    R15 = DM(SPIDMACB)
    JUMP q_lo
q8: R2 = 8
    COMP(R0, R2)
    IF NE JUMP q9
    R15 = DM(SPIDMACB)
    JUMP q_hi
q9: R2 = 9
    COMP(R0, R2)
    IF NE JUMP q10
    R15 = DM(SPISTATB)
    JUMP q_lo
q10: R2 = 10
    COMP(R0, R2)
    IF NE JUMP q11
    R15 = DM(SPICTLB)
    JUMP q_lo
q11: R2 = 11
    COMP(R0, R2)
    IF NE JUMP q12
    R15 = DM(SPICTLB)
    JUMP q_hi
q12: R2 = 12
    COMP(R0, R2)
    IF NE JUMP q13
    R2 = PROBE
    R3 = 5
    COMP(R2, R3)
    IF EQ JUMP p14_val
    R15 = DM(PR_PEND)
    JUMP q_lo
q13: R2 = 13
    COMP(R0, R2)
    IF NE JUMP q15
    R15 = DM(RING)
    R2 = 0xFF
    R15 = R15 AND R2
    R15 = LSHIFT R15 BY 4
    R3 = DM(RING + 1)
    R3 = R3 AND R2
    R3 = LSHIFT R3 BY -4
    R15 = R15 OR R3
    RTS
q15: R15 = DM(LK_NFR)
q_lo:
    R15 = R15 AND R1
    RTS
q_hi:
    R15 = LSHIFT R15 BY -12
    R15 = R15 AND R1
    RTS

# ---- (14) the polled main loop's core-timer service (receive images): the latch replaces the TMZHI interrupt -----------------
.equ POLLED, P8 + 0x3A          # 1: sp4_isr was called from the main loop (returns by RTS)
.equ IDLE_MAGIC, P8 + 0x37      # 0x1D1E00nn: idle passes are nn instructions (src/iq_hook.h, model accounting only)
.equ IDLE_N, P8 + 0x3F          # idle passes of the main loop
tmr_poll:
    R0 = IRPTL
    R1 = 0x10
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ RTS
    BIT CLR IRPTL 0x400010      # TMZHI, TMZLI
    R0 = DM(P8_TMRN)
    R0 = R0 + 1
    DM(P8_TMRN) = R0
    R1 = DM(LK_H1PEND)          # HSK1 waiting for the converter list: one more 50 us tick (tmr_isr's tm1)
    COMP(R1, R13)
    IF EQ RTS
    R1 = DM(LK_H1WAIT)
    R1 = R1 + 1
    DM(LK_H1WAIT) = R1
    RTS

# ---- PROBE = 5: image O705RX14P = 13P's report + interrupts one at a time, phase = number of `dsp word 0x02000030` (max 4):
#   0 none (as 13P)   1 SFT0I raised by software each frame, its handler INSIDE vector slot 38 (DM(P14_S0) = M1; RTI)
#   2 + SFT1I, slot 39 = JUMP p14_h1 (a far handler, as every real vector)   3 + TMZHI (tmr_isr, the link's timer)
#   4 + P8I (sp4_ent, the frame interrupt). Interrupts are taken only in the window inside p8_wait.
#   index 12 = 14P status: bits 11..9 phase, 8 slot-38 handler ran, 7 far handler ran, 6 tmr_isr entered, 5 sp4_ent entered
.equ P14_PH, P8 + 0x3B
.equ P14_WIN, P8 + 0x3C
.equ P14_S0, P8 + 0x3D
.equ P14_S1, P8 + 0x3E
.equ P14_SV, P8 + 0x30          # 5 words (P10_T = P8 + 0x38 follows)
p14_phase:
    R0 = PROBE
    R1 = 5
    COMP(R0, R1)
    IF NE RTS
    R0 = DM(P9_REQ)
    R1 = 4
    R0 = MIN(R0, R1)
    DM(P14_PH) = R0
    COMP(R0, R13)
    IF EQ RTS
    DM(P14_WIN) = M1
    BIT SET IMASK 0x10000000    # SFT0I
    BIT SET IRPTL 0x10000000
    R1 = 2
    COMP(R0, R1)
    IF LT RTS
    BIT SET IMASK 0x20000000    # SFT1I
    BIT SET IRPTL 0x20000000
    R1 = 3
    COMP(R0, R1)
    IF LT RTS
    BIT SET IMASK 0x10          # TMZHI
    R1 = 4
    COMP(R0, R1)
    IF LT RTS
pd14:                           # SPORT4 drained first (it overflowed while nobody read it: no new latch otherwise)
    R1 = DM(SPCTL4)
    R2 = 0xD8000000             # DXS_A | DXS_B
    R1 = R1 AND R2
    COMP(R1, R13)
    IF EQ JUMP pd14x
    R1 = DM(SPCTL4)
    R2 = 0xC0000000
    R1 = R1 AND R2
    COMP(R1, R13)
    IF EQ JUMP pd14b
    R1 = DM(RXSP4A)
pd14b:
    R1 = DM(SPCTL4)
    R2 = 0x18000000
    R1 = R1 AND R2
    COMP(R1, R13)
    IF EQ JUMP pd14
    R1 = DM(RXSP4B)
    JUMP pd14
pd14x:
    BIT SET LIRPTL 0x1000       # P8I
    RTS
p14_val:
    R15 = DM(P14_PH)
    R15 = LSHIFT R15 BY 9
    R2 = DM(P14_S0)
    COMP(R2, R13)
    IF EQ JUMP v14a
    R2 = 0x100
    R15 = R15 OR R2
v14a:
    R2 = DM(P14_S1)
    COMP(R2, R13)
    IF EQ JUMP v14b
    R2 = 0x80
    R15 = R15 OR R2
v14b:
    R2 = DM(P8_TMRN)
    COMP(R2, R13)
    IF EQ JUMP v14c
    R2 = 0x40
    R15 = R15 OR R2
v14c:
    R2 = DM(P8_SPN)
    COMP(R2, R13)
    IF EQ RTS
    R2 = 0x20
    R15 = R15 OR R2
    RTS
p14_h1:                         # SFT1I far handler
    DM(P14_S1) = M1
    RTI

.vector 39, p14_h1              # SFT1I

# ---- (15) speaker drops; PROBE = 6: image O705RX15P = 15A's main loop + a heartbeat on HSK0 ------------------------------------
# p15_beat (every work pass and every 64th idle pass): every 4096 calls HSK0 toggles; the stage pulses run as in 08P..14P.
# Edges about every 10..40 ms (frame clock running: ~96 k work passes per s) = the main loop with the sample chain runs; HSK1
# high after 020000A0 = the link works. No edges after HSK1 low = the loop stopped (level: where it was).
.equ SPK_DROP, P8 + 0x35        # speaker samples dropped because SPORT2 B's buffer was full
.equ P15_N, P8 + 0x36
p15_beat:
    R0 = PROBE
    R1 = 6
    COMP(R0, R1)
    IF NE RTS
    R0 = DM(P15_N)
    R0 = R0 + 1
    DM(P15_N) = R0
    R1 = 4095
    R0 = R0 AND R1
    COMP(R0, R13)
    IF NE RTS
    BIT TGL FLAGS HSK0
    RTS

.equ LK_TXT0, P8 + 0x34         # (16) EMUCLK when the reply started (lp_tx timeout)
.equ LK_TXTO, P8 + 0x33         # (16) replies ended by the timeout

# ---- PROBE = 7: image O705RX17P = 17A (link with replies, HSK0 as in the A image) + a post-mortem report on HSK1 ----------------
# 3 s after HSK1 went high the program stops its normal work and sends the 10P frame format on HSK1 (not HSK0) forever:
# sync LOW 5 ms, 16 bits (LOW 1 / 3 ms + HIGH 1 ms), bits 15..12 index, 11..0 value:
#   0 a5c   1 words decoded (LK_NFR)   2 bytes taken (PR_PEND)   3 poll words (f_req calls)   4 returns to receive (f_idle)
#   5 reply timeouts (LK_TXTO)   6 resyncs (LK_RESYNC)   7 LK_BN << 8 | LK_NB << 4 | LK_IDCNT
#   8 / 9 last word bits 31..20 / 19..8   10 / 11 the word before bits 31..20 / 19..8
#   12 SPIDMACB bits 15..4   13 CSPIB   14 (IISPIB - ring) & 0xFFF   15 SPISTATB
.equ P17, 0xB2480                # P17 + 0..15 (P17 + 7: USBG)
.equ P17_H1T, P17 + 0
.equ P17_LAST, P17 + 1
.equ P17_LAST2, P17 + 2
.equ P17_NREQ, P17 + 3
.equ P17_NIDL, P17 + 4
.data P17
.zero 17
.data P17 + 0x16
.zero 1

p17_chk:                        # main loop (PROBE = 7): after LK_H1DONE + 3 s -> the report, for good
    R0 = PROBE
    R1 = 7
    COMP(R0, R1)
    IF NE RTS
    R0 = DM(LK_H1DONE)
    COMP(R0, R13)
    IF EQ RTS
    R0 = EMUCLK
    R1 = DM(P17_H1T)
    R0 = R0 - R1
    R1 = 737280000              # 3 s
    COMP(R0, R1)
    IF LT RTS
    I3 = 0
p17_fr:
    CALL p17_val
    R14 = I3
    R14 = LSHIFT R14 BY 12
    R14 = R14 OR R15
    BIT CLR FLAGS HSK1
    R10 = 1228800
    CALL p8_wait
    BIT SET FLAGS HSK1
    R10 = 245760
    CALL p8_wait
    R9 = 16
p17_b:
    BIT CLR FLAGS HSK1
    R10 = 245760
    R11 = 0x8000
    R11 = R14 AND R11
    COMP(R11, R13)
    IF EQ JUMP p17_b1
    R10 = 737280
p17_b1:
    CALL p8_wait
    BIT SET FLAGS HSK1
    R10 = 245760
    CALL p8_wait
    R14 = LSHIFT R14 BY 1
    R9 = R9 - 1
    IF NE JUMP p17_b
    R10 = 4915200               # 20 ms
    CALL p8_wait
    R0 = I3
    R0 = R0 + 1
    R1 = 15
    R0 = R0 AND R1
    I3 = R0
    JUMP p17_fr

p17_val:                        # R15 = value of index I3
    R0 = I3
    R1 = 0xFFF
    R15 = 0xA5C
    COMP(R0, R13)
    IF EQ RTS
    R2 = 1
    COMP(R0, R2)
    IF NE JUMP pr17_2
    R15 = DM(LK_NFR)
    JUMP pr17_lo
pr17_2: R2 = 2
    COMP(R0, R2)
    IF NE JUMP pr17_3
    R15 = DM(PR_PEND)
    JUMP pr17_lo
pr17_3: R2 = 3
    COMP(R0, R2)
    IF NE JUMP pr17_4
    R15 = DM(P17_NREQ)
    JUMP pr17_lo
pr17_4: R2 = 4
    COMP(R0, R2)
    IF NE JUMP pr17_5
    R15 = DM(P17_NIDL)
    JUMP pr17_lo
pr17_5: R2 = 5
    COMP(R0, R2)
    IF NE JUMP pr17_6
    R15 = DM(LK_TXTO)
    JUMP pr17_lo
pr17_6: R2 = 6
    COMP(R0, R2)
    IF NE JUMP pr17_7
    R15 = DM(LK_RESYNC)
    JUMP pr17_lo
pr17_7: R2 = 7
    COMP(R0, R2)
    IF NE JUMP pr17_8
    R15 = DM(LK_BN)
    R15 = LSHIFT R15 BY 8
    R3 = DM(LK_NB)
    R3 = LSHIFT R3 BY 4
    R15 = R15 OR R3
    R3 = DM(LK_IDCNT)
    R15 = R15 OR R3
    JUMP pr17_lo
pr17_8: R2 = 8
    COMP(R0, R2)
    IF NE JUMP pr17_9
    R15 = DM(P17_LAST)
    R15 = LSHIFT R15 BY -20
    JUMP pr17_lo
pr17_9: R2 = 9
    COMP(R0, R2)
    IF NE JUMP pr17_10
    R15 = DM(P17_LAST)
    R15 = LSHIFT R15 BY -8
    JUMP pr17_lo
pr17_10: R2 = 10
    COMP(R0, R2)
    IF NE JUMP pr17_11
    R15 = DM(P17_LAST2)
    R15 = LSHIFT R15 BY -20
    JUMP pr17_lo
pr17_11: R2 = 11
    COMP(R0, R2)
    IF NE JUMP pr17_12
    R15 = DM(P17_LAST2)
    R15 = LSHIFT R15 BY -8
    JUMP pr17_lo
pr17_12: R2 = 12
    COMP(R0, R2)
    IF NE JUMP pr17_13
    R15 = DM(SPIDMACB)
    R15 = LSHIFT R15 BY -4
    JUMP pr17_lo
pr17_13: R2 = 13
    COMP(R0, R2)
    IF NE JUMP pr17_14
    R15 = DM(CSPIB)
    JUMP pr17_lo
pr17_14: R2 = 14
    COMP(R0, R2)
    IF NE JUMP pr17_15
    R15 = DM(IISPIB)
    R2 = RING & 0x7FFFF
    R15 = R15 - R2
    JUMP pr17_lo
pr17_15: R15 = DM(SPISTATB)
pr17_lo:
    R15 = R15 AND R1
    RTS

# ---- (18) debug words through the identity query: `dsp word 0xE00000kk` (kk = 06..), then `dsp word 0x80000000` -> the reply ----
#   06 SPORT4 A words read     07 last Q word (XQ_RAW)    08 last I word (XI_RAW)    09 RXON << 16 | DEMOD << 8 | LK_TMRALIVE
#   0A speaker samples written 0B speaker samples dropped 0C SPCTL4                  0D SPCTL2
#   0E DFR_WFM slot-0 word (WF_B0)   0F CV_INITD << 8 | CV_ERR   10 PAVG (float bits)   11 LK_STATUS (the S-meter word)
#   12 (23I) TXERR << 24 | DFX_TXIF words dropped (src/tx.inc)   13..1B (23K) SPORT2 A key-time diagnostics (see d13)
#   1C..4A (23M) microphone path and codec write log, 4B..58 (23O / 23Q), 59..5C (23S) DC block / limiter, 5D..5F (23U) blank / SSB low pass / ALC (see d_no)
.equ P18_NW, P17 + 5
.equ P18_NS, P17 + 6
p18_dbg:                        # R5 = k -> R5 = value (uses R7, R8)
    R7 = 0
    COMP(R5, R7)
    IF NE JUMP d1
    R5 = DM(P18_NW)
    RTS
d1: R7 = 1
    COMP(R5, R7)
    IF NE JUMP d2
    R5 = DM(XQ_RAW)
    RTS
d2: R7 = 2
    COMP(R5, R7)
    IF NE JUMP d3
    R5 = DM(XI_RAW)
    RTS
d3: R7 = 3
    COMP(R5, R7)
    IF NE JUMP d4
    R5 = DM(RXON)
    R5 = LSHIFT R5 BY 16
    R7 = DM(DEMOD)
    R7 = LSHIFT R7 BY 8
    R5 = R5 OR R7
    R7 = DM(LK_TMRALIVE)
    R5 = R5 OR R7
    RTS
d4: R7 = 4
    COMP(R5, R7)
    IF NE JUMP d5
    R5 = DM(P18_NS)
    RTS
d5: R7 = 5
    COMP(R5, R7)
    IF NE JUMP d6
    R5 = DM(SPK_DROP)
    RTS
d6: R7 = 6
    COMP(R5, R7)
    IF NE JUMP d7
    R5 = DM(SPCTL4)
    RTS
d7: R7 = 7
    COMP(R5, R7)
    IF NE JUMP d8
    R5 = DM(SPCTL2)
    RTS
d8: R7 = 8
    COMP(R5, R7)
    IF NE JUMP d9
    R5 = DM(WF_B0)
    RTS
d9: R7 = 9
    COMP(R5, R7)
    IF NE JUMP d10
    R5 = DM(CV_INITD)
    R5 = LSHIFT R5 BY 8
    R7 = DM(CV_ERR)
    R5 = R5 OR R7
    RTS
d10: R7 = 10
    COMP(R5, R7)
    IF NE JUMP d11
    R5 = DM(PAVG)
    RTS
d11: R7 = 11
    COMP(R5, R7)
    IF NE JUMP d12
    R5 = DM(LK_STATUS)
    RTS
d12: R7 = 12
    COMP(R5, R7)
    IF NE JUMP d13
    R5 = DM(TXERR)             # (23I) 12 = word E0000012: TXERR << 24 | DFX_TXIF words dropped (queue full), 0 in receive-only images
    R5 = LSHIFT R5 BY 24
    R7 = DM(TQDROP)
    R5 = R5 OR R7
    R7 = TX_ENABLE
    COMP(R7, R13)
    IF EQ R5 = PASS R13
    RTS
d13: R7 = 13                    # (23K) key-time diagnostics of SPORT2 A (src/tx.inc tx_begin / tz_w), words E0000013..E000001B:
    R5 = R5 - R7                #   13 SPCTL2 just after the key's enable   14 SPCTL2 1 ms later   15 words out in that 1 ms   16 words out
    R7 = 8                      #   since the key   17..1A SRU_CLK0 / SRU_FS0 / SRU_PIN0 / SRU_PBEN0 at the key   1B TQNMAX << 16 | TQSTK
    COMP(R5, R7)
    IF GT JUMP d_no
    R7 = 0
    COMP(R5, R7)
    IF NE JUMP d14
    R5 = DM(TQSP2K)
    RTS
d14: R7 = 1
    COMP(R5, R7)
    IF NE JUMP d15
    R5 = DM(TQSP2)
    RTS
d15: R7 = 2
    COMP(R5, R7)
    IF NE JUMP d16
    R5 = DM(TQOUT1)
    RTS
d16: R7 = 3
    COMP(R5, R7)
    IF NE JUMP d17
    R5 = DM(TQOUT)
    RTS
d17: R7 = 4
    COMP(R5, R7)
    IF NE JUMP d18
    R5 = DM(TQSRU)
    RTS
d18: R7 = 5
    COMP(R5, R7)
    IF NE JUMP d19
    R5 = DM(TQSRU + 1)
    RTS
d19: R7 = 6
    COMP(R5, R7)
    IF NE JUMP d20
    R5 = DM(TQSRU + 2)
    RTS
d20: R7 = 7
    COMP(R5, R7)
    IF NE JUMP d21
    R5 = DM(TQSRU + 3)
    RTS
d21: R5 = DM(TQNMAX)
    R5 = LSHIFT R5 BY 16
    R7 = DM(TQSTK)
    R5 = R5 OR R7
    RTS
d_no:                           # R5 = k - 13 here (k = kk - 6)
    R7 = 9                      # (23M) 1C: largest |IN_MIC| since the key (float bits)
    COMP(R5, R7)
    IF NE JUMP dm1
    R5 = DM(MICPK)
    RTS
dm1: R7 = 10                    # 1D: largest |IN_MIC| since power-up (float bits)
    COMP(R5, R7)
    IF NE JUMP dm2
    R5 = DM(MICPK0)
    RTS
dm2: R7 = 11                    # 1E: RXSP3B words read since power-up (microphone codec SDTO)
    COMP(R5, R7)
    IF NE JUMP dm3
    R5 = DM(SP3BN)
    RTS
dm3: R7 = 12                    # 1F: SPCTL3 now (status bits 28..26 = DXS_B / DERR_B)
    COMP(R5, R7)
    IF NE JUMP dm4
    R5 = DM(SPCTL3)
    RTS
dm4: R7 = 13                    # 20: SRU_DAT1 now (bits 17..12 = SPORT3_DB_I source: 18 = DAI_P19 = DAR_MIC1)
    COMP(R5, R7)
    IF NE JUMP dm5
    R5 = DM(SRU_DAT0 + 1)
    RTS
dm5: R7 = 14                    # 21: SRU_PBEN3 now (bits 23..18 = DAI_P19 pin enable: 0 = input)
    COMP(R5, R7)
    IF NE JUMP dm6
    R5 = DM(SRU_PBEN0 + 3)
    RTS
dm6: R7 = 15                    # 22: codec writes logged
    COMP(R5, R7)
    IF NE JUMP dm7
    R5 = DM(TWLOGN)
    RTS
dm7: R7 = 16                    # 23 .. 4A: log entry n = kk - 0x23 (format: twi_wr)
    R5 = R5 - R7
    R7 = 40
    COMP(R5, R7)
    IF GE JUMP dm8
    COMP(R5, R13)
    IF LT JUMP dm_z
    I4 = R5
    MODIFY(I4, TWLOG)
    NOP
    NOP
    R5 = DM(0, I4)
    RTS
dm8: R7 = 40                    # (23O) 4B: RXSP3A words drained   4C: SPCTL3 1 ms after the key   4D: SPCTL3 bits 31..26 ORed since power-up
    COMP(R5, R7)
    IF NE JUMP dm9
    R5 = DM(SP3AN)
    RTS
dm9: R7 = 41
    COMP(R5, R7)
    IF NE JUMP dm10
    R5 = DM(SP3K1)
    RTS
dm10: R7 = 42
    COMP(R5, R7)
    IF NE JUMP dm11
    R5 = DM(SP3HIST)
    RTS
dm11: R7 = 43                   # (23Q) 4E .. 55: the last 8 raw RXSP3B words, oldest first, copied when 4E is read (read 4E first)
    R5 = R5 - R7                #   56: IN_MIC mean   57: IN_MIC mean square (float bits, exponential over ~0.5 s)
    R7 = 8                      #   58: SP3BN at the copy = N: word k of 4E + k is word number N - 8 + k, slot (N + k) & 1 (0 = L, 1 = R)
    COMP(R5, R7)
    IF GE JUMP dm12
    COMP(R5, R13)
    IF NE JUMP dm11r
    R8 = 0
dm11l:
    R7 = DM(SP3BN)
    R7 = R7 + R8
    R5 = 7
    R7 = R7 AND R5
    I4 = R7
    MODIFY(I4, R3RAW)
    NOP
    NOP
    R5 = DM(0, I4)
    I4 = R8
    MODIFY(I4, R3SNAP)
    NOP
    NOP
    DM(0, I4) = R5
    R8 = R8 + 1
    R7 = 8
    COMP(R8, R7)
    IF LT JUMP dm11l
    R5 = DM(SP3BN)
    DM(R3SNN) = R5
    R5 = 0
dm11r:
    I4 = R5
    MODIFY(I4, R3SNAP)
    NOP
    NOP
    R5 = DM(0, I4)
    RTS
dm12: R7 = 8
    COMP(R5, R7)
    IF NE JUMP dm13
    R5 = DM(MICMEAN)
    RTS
dm13: R7 = 9
    COMP(R5, R7)
    IF NE JUMP dm14
    R5 = DM(MICMS)
    RTS
dm14: R7 = 10
    COMP(R5, R7)
    IF NE JUMP dm15
    R5 = DM(R3SNN)
    RTS
dm15: R7 = 11                   # (23S) 59: IN_MICH mean (after the DC block, ~0.5 s)   5A: modulator input mean square re the mode's full
    COMP(R5, R7)                #   scale (~0.5 s, while keyed)   5B: limiter gain now   5C: lowest limiter gain since the key (float bits)
    IF NE JUMP dm16
    R5 = DM(HPMEAN)
    RTS
dm16: R7 = 12
    COMP(R5, R7)
    IF NE JUMP dm17
    R5 = DM(MODMS)
    RTS
dm17: R7 = 13
    COMP(R5, R7)
    IF NE JUMP dm18
    R5 = DM(AGG)
    RTS
dm18: R7 = 14
    COMP(R5, R7)
    IF NE JUMP dm19
    R5 = DM(AGGMIN)
    RTS
dm19: R7 = 15                   # (23U) 5D: largest raw |IN_MIC| since the start-of-key blank ended (float bits)   5E: BLKZ (blank in
    COMP(R5, R7)                #   frames) << 16 | the SSB low pass's upper edge in Hz (0 = off)   5F: lowest tx_alc bound ceiling / |z|
    IF NE JUMP dm20             #   since the key (float bits; 1.0 = the after-modulator limiter never acted)
    R5 = DM(MICPKB)
    RTS
dm20: R7 = 16
    COMP(R5, R7)
    IF NE JUMP dm21
    R5 = DM(BLKZ)
    R5 = LSHIFT R5 BY 16
    R7 = DM(TBHZ)
    R5 = R5 OR R7
    RTS
dm21: R7 = 17
    COMP(R5, R7)
    IF NE JUMP dm22
    R5 = DM(ALCRMIN)
    RTS
dm22: R7 = 18                   # (23W) 60: noise gate gain now (float bits; 1.0 open, 0.17783 closed)   61: gate detector envelope re full
    COMP(R5, R7)                #   scale after the make-up (float bits)   62: RX EQ word << 16 | TX EQ word (as in effect)
    IF NE JUMP dm23             #   63: the 7E 07 word in effect (tt << 8 | ff)
    R5 = DM(GTG)
    RTS
dm23: R7 = 19
    COMP(R5, R7)
    IF NE JUMP dm24
    R5 = DM(GTENV)
    RTS
dm24: R7 = 20
    COMP(R5, R7)
    IF NE JUMP dm25
    R5 = DM(REQ + 0x19)
    R5 = LSHIFT R5 BY 16
    R7 = DM(TEQ + 0x19)
    R5 = R5 OR R7
    RTS
dm25: R7 = 21
    COMP(R5, R7)
    IF NE JUMP dm26
    R5 = DM(GTW)
    RTS
dm26: R7 = 22                   # (23Y) 64: start-of-key blank used in this key: frames (bits 29..0; 0 while still blanking), bit 30 adaptive,
    COMP(R5, R7)                #   bit 31 ended by the 250 ms maximum   65: largest |raw mic - its DC at the key| during the blank (float
    IF NE JUMP dm27             #   bits: the key-up transient)   66: panorama samples taken from the transmit output since power-up
    R5 = DM(BLUSED)
    RTS
dm27: R7 = 23
    COMP(R5, R7)
    IF NE JUMP dm28
    R5 = DM(BLPK)
    RTS
dm28: R7 = 24
    COMP(R5, R7)
    IF NE JUMP dm29
    R5 = DM(TXSCN)
    RTS
dm29: R7 = 25                   # (23a) 67: transmit slack watch (tx.inc TQEMP): frames whose words found SPORT2 A empty, bit 31 DERR_A, (25K) bit 30 DERR_B
    COMP(R5, R7)
    IF NE JUMP dm30
    R5 = DM(TQEMP)
    RTS
dm30: R7 = 26                   # (25D) 68: PTT-step mute (tx.inc tx_pstep): largest |detector| in this key x 1000 (bits 30..16, bit 31 set), trips in this key
    COMP(R5, R7)                #   (bits 15..0)
    IF NE JUMP dm31
    F5 = DM(PSPK)
    F7 = 1000.0
    F5 = F5 * F7
    R5 = FIX F5
    R7 = 32767
    R5 = MIN(R5, R7)
    R5 = LSHIFT R5 BY 16
    R7 = DM(PSN)
    R5 = R5 OR R7
    R7 = 0x80000000             # (bit 31: never mistaken by the fw for a class-0 flags word)
    R5 = R5 OR R7
    RTS
dm31: R7 = 27                   # (25G) 69: SPORT2 A slack watch (tx.inc tq_flush): bit 31 set, bits 30..16 flushes that found the hardware
    COMP(R5, R7)                #   buffer EMPTY in this key (starved: a click on the air), bits 15..8 the main-loop PHASE at the last one,
    IF NE JUMP dm32             #   bits 7..0 the PHASE at the longest time between two flushes
    R5 = DM(TQSTV)
    R5 = LSHIFT R5 BY 16
    R7 = DM(TQSPH)
    R7 = LSHIFT R7 BY 8
    R5 = R5 OR R7
    R7 = DM(TQFPH)
    R5 = R5 OR R7
    R7 = 0x80000000
    R5 = R5 OR R7
    RTS
dm32: R7 = 28                   # (25G) 6A: the longest time between two tq_flush calls in this key, core cycles (5120 = a frame)
    COMP(R5, R7)
    IF NE JUMP dm33
    R5 = DM(TQFMX)
    RTS
dm33: R7 = 29                   # (25G) 6B: the longest main-loop frame pass (m_work) in this key, core cycles
    COMP(R5, R7)
    IF NE JUMP dm34
    R5 = DM(BZMX)
    RTS
dm34: R7 = 30                   # (25G) 6C: frame passes over 80 % of a frame (bits 31..16) and over a whole frame (bits 15..0) in this key
    COMP(R5, R7)
    IF NE JUMP dm35
    R5 = DM(BZ80)
    R7 = 0xFFFF
    R5 = MIN(R5, R7)
    R5 = LSHIFT R5 BY 16
    R7 = DM(BZ100)
    R8 = 0xFFFF
    R7 = MIN(R7, R8)
    R5 = R5 OR R7
    RTS
dm35: R7 = 31                   # (25G) 6D: tq_flush calls finding the ring AND the hardware buffer empty (bits 31..16), the fewest words left in
    COMP(R5, R7)                #   the ring after a frame was queued (bits 15..0; 4 = the TQ_PRE frames intact) in this key
    IF NE JUMP dm36
    R5 = DM(TQREM)
    R5 = LSHIFT R5 BY 16
    R7 = DM(TQNMN)
    R8 = 0xFFFF
    R7 = MIN(R7, R8)
    R5 = R5 OR R7
    RTS
dm36: R7 = 32                   # (25O) 6E: largest |BT MOD| (raw SPORT0 A L, float bits) since the previous read of 6E; the read restarts it
    COMP(R5, R7)
    IF NE JUMP dm37
    R5 = DM(BTPK)
    DM(BTPK) = R13
    RTS
dm37: R7 = 33                   # (25O) 6F: BT MOD mean square after its DC block (float bits, exponential over ~0.5 s; RMS = the root)
    COMP(R5, R7)
    IF NE JUMP dm38
    R5 = DM(BTMS)
    RTS
dm38: R7 = 34                   # (25O) 70: bit 31 = SPORT0 A enabled now, bit 30 = BT MOD in the mix (BTON), bit 29 = BT MOD is THE source
    COMP(R5, R7)                #   (word 00 bit 5), bits 28..0 = BT MOD words read since power-up
    IF NE JUMP dm39
    R5 = DM(BTN)
    R7 = 0x1FFFFFFF
    R5 = R5 AND R7
    R7 = DM(T_SPCTL0)
    R8 = 1
    R7 = R7 AND R8
    R7 = LSHIFT R7 BY 31
    R5 = R5 OR R7
    R7 = DM(BTON)
    R7 = R7 AND R8
    R7 = LSHIFT R7 BY 30
    R5 = R5 OR R7
    R7 = DM(BTSEL)
    R7 = R7 AND R8
    R7 = LSHIFT R7 BY 29
    R5 = R5 OR R7
    RTS
dm39: R7 = 35                   # (25Q) 71: 80000000 | the BT MOD gain in dB in effect (7E 0A 00 gg; 20 until one came; bit 31 = an image with the gain)
    COMP(R5, R7)
    IF NE JUMP dm40
    R5 = DM(BTGDB)
    R7 = 0x80000000
    R5 = R5 OR R7
    RTS
dm40: R7 = 36                   # (25Q) 72: the BT term's mean square at the mix = E6F x BTG^2 (float bits; computed at the read: no frame cost)
    COMP(R5, R7)
    IF NE JUMP dm41
    F5 = DM(BTMS)
    F7 = DM(BTG)
    F7 = F7 * F7
    F5 = F5 * F7
    RTS
dm41: R7 = 37                   # (26A) 73: 80000000 | BRDV, the board straps read at power-up (bit 0 IC251 AK4951, bit 1 IC301 AK4951;
    COMP(R5, R7)                #   a clear bit = ICOM's 0x18 codec variant, programmed with ICOM's lists)
    IF NE JUMP dm42
    R5 = DM(BRDV)
    R7 = 0x80000000
    R5 = R5 OR R7
    RTS
dm42: R7 = 38                   # (26A) 74 .. 7B: codec log entries 40 .. 47 (format: twi_wr; 23 .. 4A are entries 0 .. 39)
    R5 = R5 - R7
    R7 = 8
    COMP(R5, R7)
    IF GE JUMP dm43
    COMP(R5, R13)
    IF LT JUMP dm_z
    R7 = 40
    R5 = R5 + R7
    I4 = R5
    MODIFY(I4, TWLOG)
    NOP
    NOP
    R5 = DM(0, I4)
    RTS
dm43: R7 = 8                    # (27A) 7C: the CPU audio paths (src/apath.inc): bit 31 = this image has them (TX_ENABLE = 1; the CPU's capability test,
    COMP(R5, R7)                #   rtcore/apath.c: no 7E 00 bit is free), bits 23..16 = the 7E 0D word's vv, 7..0 = the 7E 0C word's m; 0 in dsp_rx / dsp_conv
    IF NE JUMP dm44
    R5 = DM(AP_W0D)
    R5 = LSHIFT R5 BY 16
    R7 = 0xFF0000
    R5 = R5 AND R7
    R7 = DM(AP_W0C)
    R8 = 0xFF
    R7 = R7 AND R8
    R5 = R5 OR R7
    R7 = AP_CAPB                # (27C) bits 31 + 30: the paths + the recorder of 7E 0C bit 1 (src/apath.inc; rtcore/apath.c reads bit 30: 27A
    R7 = LSHIFT R7 BY 30        #   answers 0 there). The instruction count of 27A kept: code after it keeps its addresses (cosim txpoll)
    R5 = R5 OR R7
    RTS
dm44: R7 = 9                   # (27A) 7D: DCX_REC frames not written (SPORT7 B buffer full) since power-up (the microphone tap, 7E 0C)
    COMP(R5, R7)
    IF NE JUMP dm45
    R5 = DM(AP_DROP)
    RTS
dm45: R7 = 10                   # (27A) 7E: DCR_PLAY words read in receive since SPORT5 B was last enabled by 7E 0D bit 0
    COMP(R5, R7)
    IF NE JUMP dm46
    R5 = DM(AP_N5)
    RTS
dm46: R7 = 14                   # 82: whole USB output frames dropped by the queue
    COMP(R5, R7)
    IF NE JUMP cs_dbg            # (27E) 7F..81: CESSB (src/cessb.inc; any other kk: 0)
    R5 = DM(USB_DROP)
    RTS
dm_z:
    R5 = 0
    RTS

# ---- (19) USB AF: DAX_DET2 (SPORT1 A, codec IC301) ---------------------------------------------------------------------------
# ICOM's mixer channel b2971 -> DAX_DET2 slot 1 is enabled by word 01 bits 13, 14, 15 and scaled by word 51 byte 0 (law 12fc91 x
# 0.2265) [I 12922c, 1292f4..129304, 1292e4; ICOM_FINDINGS 12.1]; the radio showed word 01 bit 14 alone routes AF to USB
# (out/radio2/usbaf.txt). Ours: receiver audio x (word 01 bit 14) x LAW51[word 51 byte 0], ramp of the gate as 10 ms / 5 ms
# (ICOM's +1/120, -1/60 per block); slot 0 (word 52 channel, bits 21 / 22) = DM(BTW) from bt_out (25O; 0 while both bits are clear).
# The output queue preserves both slots when SPORT1 has room for only one word.
.equ USBG, P17 + 7              # gate ramp of the USB channel (float, -0.5 .. 1)
.equ USB_DROP, P18_NS + 0x10    # (0xB2496)
.equ USB_Q, 0xB6A00             # 32-word ring; one entry stays empty
.equ USB_RP, 0xB6A20
.equ USB_WP, 0xB6A21
.data USB_RP
.word USB_Q, USB_Q
usb_out:                        # F0 in (kept); uses R1, R2, R4..R8, F4..F8, I4
    R4 = DM(CMDTAB + 0x01)
    BTST R4 BY 14               # word 01 bit 14: USB AF on
    F6 = DM(USBG)
    IF SZ JUMP ub_dn
    F7 = 0.0020833333
    F6 = F6 + F7
    F7 = 1.0
    F6 = MIN(F6, F7)
    JUMP ub_st
ub_dn:
    F7 = 0.0041666667
    F6 = F6 - F7
    F7 = -0.5
    F6 = MAX(F6, F7)
ub_st:
    DM(USBG) = F6
    R4 = 0                      # gate closed (ramp <= 0): zeros, without the level law
    COMP(F6, F13)
    IF LE JUMP ub_wr
    R4 = DM(CMDTAB + 0x51)
    R5 = 0xFF
    R4 = R4 AND R5
    I4 = R4
    MODIFY(I4, LAW51)
    NOP
    NOP
    F7 = DM(0, I4)
    F6 = F6 * F7
    F8 = DM(TONE_U)             # (23E) + the side tone of the word-51 mixer when word 01 bit 15 switches the tone vector in [I 1292a2..]
    R5 = DM(CMDTAB + 0x01)      # (0.0 while not keyed: F0 + 0.0 = F0, the receiver audio bit for bit)
    R7 = 0x8000
    R5 = R5 AND R7
    IF EQ F8 = PASS F13
    F8 = F0 + F8
    F4 = F8 * F6
    F7 = 0.999
    F4 = CLIP F4 BY F7
    R8 = 31
    R4 = FIX F4 BY R8
    R5 = 0xFFFFFF00
    R4 = R4 AND R5
ub_wr:
    R5 = DM(BTW)
    R1 = DM(USB_RP)
    R2 = DM(USB_WP)
    COMP(R1, R2)
    IF NE JUMP ub_queue
    R6 = DM(SPCTL1)
    R7 = 0xC0000000
    R6 = R6 AND R7
    COMP(R6, R7)
    IF EQ JUMP ub_queue
    DM(TXSP1A) = R5             # slot 0: Bluetooth AF
    R6 = DM(SPCTL1)
    R6 = R6 AND R7
    COMP(R6, R7)
    IF EQ JUMP ub_right
    DM(TXSP1A) = R4             # slot 1 (R): USB AF
    RTS
ub_right:
    I4 = R2
    DM(0, I4) = R4
    R2 = R2 + 1
    R2 = BCLR R2 BY 5
    DM(USB_WP) = R2
    RTS
ub_queue:                       # enqueue both slots atomically
    I4 = R2
    DM(0, I4) = R5
    R2 = R2 + 1
    R2 = BCLR R2 BY 5
    COMP(R2, R1)
    IF EQ JUMP ub_full
    I4 = R2
    DM(0, I4) = R4
    R2 = R2 + 1
    R2 = BCLR R2 BY 5
    COMP(R2, R1)
    IF EQ JUMP ub_full
    DM(USB_WP) = R2
    JUMP usb_flush
ub_full:
    R6 = DM(USB_DROP)
    R6 = R6 + 1
    DM(USB_DROP) = R6
    RTS

usb_flush:                      # queued words -> SPORT1, never wait
    R1 = DM(USB_RP)
    R2 = DM(USB_WP)
    COMP(R1, R2)
    IF EQ RTS
ub_flush_loop:
    R6 = DM(SPCTL1)
    R7 = 0xC0000000
    R6 = R6 AND R7
    COMP(R6, R7)
    IF EQ RTS
    R1 = DM(USB_RP)
    I4 = R1
    R6 = DM(0, I4)
    DM(TXSP1A) = R6
    R1 = R1 + 1
    R1 = BCLR R1 BY 5
    DM(USB_RP) = R1
    R2 = DM(USB_WP)
    COMP(R1, R2)
    IF NE JUMP ub_flush_loop
    RTS

# ---- (25O) Bluetooth AF: ICOM's word-52 mixer -> DAX_DET2 slot 0 (IC301 LOUT -> BT_AF -> the module's MIC input) ---------------------
# [I 12922c object 2 (b3f68): gate word 01 bit 21 (b3f69), tone switch bit 22 (b3f6a), level word 52 byte 0 law B (b3f72), fixed factor 4.11;
# tone vector 2 = (word 52 byte 2 x beep + trunc(0.7 x word 52 byte 1) x side tone) / 255, 12a7cb; ICOM_FINDINGS 4.3, 4.4, 12.1]:
#   slot 0 = (BTRX x max(ramp, 0) + bit 22 x (BEEPR x BTBAMP + TONE_B)) x 4.11 x BGL, clipped at +-0.999, low byte 0 (as usb_out),
# ramp +1/480 per frame while bit 21 is set (10 ms), -1/240 while clear (5 ms) down to -0.5 [I 128ff9]; BGL follows BVOL by 0.01 per frame
# [I 12fa2d]. BTRX = the audio at the USB AF tap (receiver flat: before the receive equalizer and the speaker gate; the transmit monitor while
# transmitting, as USB AF). Not done: bit 23 (ICOM's voice source into tone vector 2; ours has no voice player). The word goes out in the NEXT
# frame's usb_out (the beep of this frame is made after usb_out): 20.8 us of delay. Bits 21 / 22 clear and the ramp at its floor: slot 0 =
# 0 exactly, as before 25O (fast path, BGL not updated: it catches up within ~2 ms of the 10 ms gate rise).
bt_out:                         # F0 kept; uses R4..R8, F4..F8
    R4 = DM(CMDTAB + 0x01)
    R5 = 0x600000               # bits 22 / 21
    R5 = R4 AND R5
    F6 = DM(BTGR)
    IF NE JUMP bo_go
    F7 = -0.5
    COMP(F6, F7)
    IF GT JUMP bo_go
    R5 = 1                      # idle: BTW is 0 already (written by the pass that brought the ramp to its floor); not called again until
    DM(BTIDLE) = R5             #   a word 01 (dsp_rx.asm c_gate)
    RTS
bo_go:
    R5 = 0x200000               # bit 21: the gate
    R5 = R4 AND R5
    IF EQ JUMP bo_dn
    CALL tn_btg                 # (PMR) and the receive tone squelch (7E 0B, src/tone.inc)
    COMP(R5, R13)
    IF EQ JUMP bo_dn
    F7 = 0.0020833333
    F6 = F6 + F7
    F7 = 1.0
    F6 = MIN(F6, F7)
    JUMP bo_st
bo_dn:
    F7 = 0.0041666667
    F6 = F6 - F7
    F7 = -0.5
    F6 = MAX(F6, F7)
bo_st:
    DM(BTGR) = F6
    F6 = MAX(F6, F13)
    F8 = DM(BTRX)
    F8 = F8 * F6
    R5 = 0x400000               # bit 22: the tone vector (beep, side tone)
    R5 = R4 AND R5
    IF EQ JUMP bo_nt
    F4 = DM(BEEPR)              # (the oscillator sample, or 0.0 while no beep runs: BON)
    R5 = DM(BON)
    COMP(R5, R13)
    IF EQ F4 = PASS F13
    F5 = DM(BTBAMP)
    F4 = F4 * F5
    F5 = DM(TONE_B)
    F4 = F4 + F5
    F8 = F8 + F4
bo_nt:
    F7 = 4.11
    F8 = F8 * F7
    F4 = DM(BVOL)
    F5 = DM(BGL)
    F4 = F4 - F5
    F7 = 0.01
    F4 = F4 * F7
    F5 = F5 + F4
    DM(BGL) = F5
    F8 = F8 * F5
    F7 = 0.999
    F8 = CLIP F8 BY F7
    R7 = 31
    R4 = FIX F8 BY R7
    R5 = 0xFFFFFF00
    R4 = R4 AND R5
    DM(BTW) = R4
    RTS

# ---- (20) speaker queue: SPORT2 B fed without ever waiting and without losing a sample to a late frame -------------------------
# (25K) a 16-word ring (was an 8-word shift queue): transmit images keep SPK_PRE frames in it while keyed (src/tx.inc), and a
# catch-up after a late frame must not overflow it (cosim txpoll span0+stall60: a dropped speaker frame later emptied SPORT2 B)
.equ SPK_N, P17 + 8             # words in the ring (0..16)
.equ SPK_H, P17 + 9             # (25K) ring read index 0..15
.equ SPK_Q, 0xB76A0             # (25K) the ring, 16 words 0xB76A0..0xB76AF (free block-1 words after the mic delay line MDLB)
spk_flush:                      # uses R1, R2, I4
    R1 = DM(SPK_N)
    COMP(R1, R13)
    IF EQ RTS
    R1 = DM(SPCTL2)
    R2 = 0x18000000             # DXS_B: 11 = full
    R1 = R1 AND R2
    COMP(R1, R2)
    IF EQ RTS
    R1 = DM(SPK_H)
    I4 = R1
    MODIFY(I4, SPK_Q)           # (the base into the I register: 10P)
    NOP
    NOP
    R2 = DM(0, I4)
    DM(TXSP2B) = R2
    R1 = R1 + 1
    R2 = 15
    R1 = R1 AND R2
    DM(SPK_H) = R1
    R1 = DM(SPK_N)
    R1 = R1 - 1
    DM(SPK_N) = R1
    JUMP spk_flush
