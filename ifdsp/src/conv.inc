# src/conv.inc: bit-banged converter set-up (hook contract: head of dsp_rx.asm). Memory 0xB7000..0xB70FF.
# Compiled in every variant, RUNS ONLY WHEN CONV_ENABLE = 1 (variant dsp_conv = radio image B, RADIO_TEST.md; not yet run on a radio).
# Full description, guards and tests: CONVERTERS_IMPL.md. Tags as in CONVERTERS.md: [C] schematic, [D] data
# sheet / hardware reference (HWR rev 1.1), [I] ICOM's program 3.06 (short-word address in
# the local listing r1_306.lst, RE notes not published), [G] guess.
#
# What it does: sends ICOM's converter set-up on the wires DPI_P01 (RBT_DO_IF, data) and DPI_P03 (RBT_CK_IF,
# clock) by switching their SRU2 pin source between the constants LOW and HIGH and their pin enable between
# LOW (input) and HIGH (driven) [D HWR tables A-113 / A-114, p. A-213..A-220; registers SRU2_PIN0 / SRU2_PBEN0 =
# fields of 6 bits, P01 at bit 0, P03 at bit 12, figures A-125 / A-128]. The chip selects are FLAGS bits
# exactly as ICOM's [I 12d10a / 12cba6 ADC, 12d2e3 / 12cb9b DAC, 12d0ac / 12cbb1 attenuator strobe]. The SPI
# peripheral (SPICTL, SPIFLG, SPIBAUD, TXSPI, SPIDMAC) is never touched, DPI_P02 / P04 never driven, FLAG8
# (RBT_CS_IF) never written. ICOM's mode: clock idles low, data changes while the clock is low, sampled on
# the rising edge, MSB first (CPHASE 0, CLKPL 0) [I 12cef5, D HWR A-223..A-225 via CONVERTERS.md 2.1].
#
# Guards (each tested by tools/pincheck.py group conv):
#   1. CONV_ENABLE = 0: conv_init / conv_tick / conv_cmd / conv_att return after one constant test.
#   2. Nothing starts, and a running sequence is aborted, unless the CPU's last word 02 (CMDTAB[2]) has
#      bits 5..4 = 2 (FPGA route 2) AND the FLAGS register reads back FLAG8 as an output (bit 17) with value
#      high (bit 16). Abort = selects raised (ADC, DAC), pins released (sources LOW, enables LOW = inputs),
#      error code in CV_ERR, the job dropped (the init list restarts from its first word on the next
#      route-2 state).
#   3. DPI_P01 / P03 are driven only between cv_pins_on and cv_pins_off (which also run in conv_leave, before rbt_cs releases FLAG8), which only the jobs call: from the
#      opening of a word to its end (select raised / strobe done), never between words. The clock is low
#      whenever the pins are enabled or released and whenever a tick ends; data changes only while the
#      clock is low (three writes per bit: data with the clock low, clock high, clock low).
#   4. Only constants are written to the SRU2 registers (0 / 0x1001 / 0x1000 / 1) and only these FLAGS
#      immediates appear: CV_F_ADC, CV_F_DAC, CV_F_ATT (selects / strobe), CV_F_RXATTS, CV_F_RXTHRU (conv_att).
#      tools/pincheck.py audits this source text.
#   5. An attenuator job (conv_att) never starts while transmitting (TX_ENABLE = 1 only): it waits until the DAC-off word is out
#      and tx_sample reports receive again (cv_att_tx).
# Frame cost: one tick sends at most CV_BPT bits (8, like ICOM's byte transfers) -> about CV_BPT * 3 * CV_DLY
# cycles; idle = a handful of instructions (3 with CONV_ENABLE = 0).

.equ CV, 0xB7000
.equ CV_STATE, CV + 0           # 0 idle, 1 a word is open (pins may be driven)
.equ CV_ERR, CV + 1             # last error: 1 FLAG8 not an output high, 2 route left, 3 bad attenuator value (sticky)
.equ CV_NW, CV + 2              # words sent completely
.equ CV_INITD, CV + 3           # 1 when the init list has been sent completely
.equ CV_RXL, CV + 4             # receive state (word 00 bit 22) the converters were last set to
.equ CV_TXL, CV + 5             # transmit state (word 00 bit 23), only with TX_ENABLE = 1
.equ CV_ATTQ, CV + 6            # 1: an attenuator value waits (conv_att)
.equ CV_ATTV, CV + 7            # its value
.equ CV_PTR, CV + 8             # address of the current table entry
.equ CV_LEFT, CV + 9            # entries left in the list, the current one included
.equ CV_BITS, CV + 10           # bits left in the current word
.equ CV_VAL, CV + 11            # the word, left-aligned (bit 31 = next bit)
.equ CV_SEL, CV + 12            # select code of the current entry: 0 none, 1 SCS_ADC, 2 SCS_DAC
.equ CV_STB, CV + 13            # 1: SCS_ATT strobe after the word
.equ CV_JOB, CV + 14            # 1 init list, 2 receive on / off, 3 transmit on / off, 4 attenuator
.equ CV_ARG, CV + 15            # the wanted receive / transmit state of the job
.equ CV_PH, CV + 16             # 0: the next tick opens the entry, 1: its bits are being shifted
.equ CV_DIRTY, CV + 17          # 1: something may have changed (word 00 / 02, conv_att, end of a job): the idle tick must look; 0: idle costs 9 instructions
.equ CV_NVAR, 18
.equ CV_TAB, 0xB7040            # the entries: select code, strobe, bits, value (4 words each)

.equ CV_BPT, 8                  # bits per frame (ICOM sends bytes; one byte per frame here)
.equ CV_DLYN, 18                # delay loop passes: 2 instructions each; see CONVERTERS_IMPL.md for the measured cycles [G: ICOM's half period]
.equ CV_PBEN_ON, 0x1001         # SRU2_PBEN0: P01 (bit 0) and P03 (bit 12) = HIGH = pin driven [D HWR A-114, A-128]
.equ CV_CLK_HI, 0x1000          # SRU2_PIN0: P03 source = HIGH (bit 12); P01 source = the data bit (0 LOW / 1 HIGH) [D HWR A-113, A-125]
.equ CV_F_ADC, 0x4000           # FLAG7 value = SCS_ADC [I 12cba6 / 12d10a]
.equ CV_F_DAC, 0x1000           # FLAG6 value = SCS_DAC [I 12cb9b / 12d2e3]
.equ CV_F_ATT, 0x40000          # FLAG9 value = SCS_ATT strobe [I 12cbb1 / 12d0ac]
.equ CV_F_RXATTS, 0x100000      # FLAG10 value = RXATTS [I 12d0d6 / 12d0df]
.equ CV_F_RXTHRU, 0x400         # FLAG5 value = RXTHRUS [I 12d0d9 / 12d0e6]
.equ CV_F8_BOTH, 0x30000        # FLAG8: value bit 16 and output enable bit 17 (read back only)
.equ CV_CMD00, CMDTAB + 0
.equ CV_CMD02, CMDTAB + 2

# entry lists
.equ CV_E_INIT, CV_TAB
.equ CV_N_INIT, 15
.equ CV_E_RXON, CV_TAB + 4 * 15
.equ CV_E_RXOFF, CV_TAB + 4 * 17
.equ CV_E_TXON, CV_TAB + 4 * 19
.equ CV_E_TXOFF, CV_TAB + 4 * 20
.equ CV_E_ATT, CV_TAB + 4 * 21  # RAM entry of conv_att

.data CV
.zero 17
.word 1                        # CV_DIRTY: the first tick looks
.data CV_TAB
# attenuator byte 0 then the SCS_ATT strobe, no select [I 12d0be via 124ef4 / 128b7a, v = 0]
.word 0, 1, 8, 0x00
# "ADC" words, SCS_ADC low around each [I 12d195 list, sent by 12d11c]
.word 1, 0, 24, 0x000800
.word 1, 0, 24, 0x000901
.word 1, 0, 24, 0x000B00
.word 1, 0, 24, 0x000D00
.word 1, 0, 24, 0x001000
.word 1, 0, 24, 0x001481
.word 1, 0, 24, 0x001500
.word 1, 0, 24, 0x001600
.word 1, 0, 24, 0x001700
.word 1, 0, 24, 0x002A01
.word 1, 0, 24, 0x010101
.word 1, 0, 24, 0x00FF01
# "DAC" words, SCS_DAC low around each [I 12d34c via 12644c: R4 = M6 (1), 0x200]
.word 2, 0, 16, 0x0001
.word 2, 0, 16, 0x0200
# receive on / off [I 12d292 / 12d241], words as 12d11c
.word 1, 0, 24, 0x000800
.word 1, 0, 24, 0x00FF01
.word 1, 0, 24, 0x000801
.word 1, 0, 24, 0x00FF01
# transmit on / off [I 12d3e3 / 12d39c]
.word 2, 0, 16, 0x0001
.word 2, 0, 16, 0x000F
# conv_att's entry: value written at the start of the job
.word 0, 1, 8, 0x00

conv_init:
    R0 = CONV_ENABLE
    COMP(R0, R13)
    IF EQ RTS
    R0 = 0                      # the variables start from zero even if the loader did not write them
    I4 = CV
    R2 = CV_NVAR
cvi: DM(I4, M1) = R0
    R2 = R2 - 1
    IF NE JUMP cvi
    R0 = 1
    DM(CV_DIRTY) = R0
    RTS

# command word hook. Nothing to do for level-based jobs (the tick reads word 00 / 02 itself); a word 02 that
# leaves route 2 is handled by conv_leave (called by rbt_cs BEFORE it releases FLAG8). Preserves R0, R2, R3, R6.
conv_cmd:
    R1 = CONV_ENABLE
    COMP(R1, R13)
    IF EQ RTS
    COMP(R6, R13)
    IF EQ JUMP cv_setdirty         # word 00 (receive / transmit on)
    R1 = 2
    COMP(R6, R1)
    IF NE RTS
    R1 = 1
    DM(CV_DIRTY) = R1           # word 02 (route)
    R1 = LSHIFT R3 BY -4        # the same test as in rbt_cs: not route 2 -> stop a running sequence now
    R4 = 3
    R1 = R1 AND R4
    R4 = 2
    COMP(R1, R4)
    IF NE JUMP conv_leave
    RTS

cv_setdirty:
    R1 = 1
    DM(CV_DIRTY) = R1
    RTS

# conv_leave: a word 02 selecting another route than 2 arrived. Called by rbt_cs (src/board.inc) before it
# releases FLAG8, and by conv_cmd. If a sequence is running: abort (selects raised, pins released, error 2).
# Clobbers R7 only (R1 / R4 are free at both call sites); preserves R0, R2, R3, R6.
conv_leave:
    R7 = CONV_ENABLE
    COMP(R7, R13)
    IF EQ RTS
    R7 = DM(CV_STATE)
    COMP(R7, R13)
    IF EQ RTS
    R7 = 2
    JUMP cv_abort

# conv_att: R4 = attenuator value v (0..315): queued; the byte (v if v < 60, else v - 60) and the RF switches
# (v < 60: RXATTS low, RXTHRUS high; v >= 60: RXATTS high, RXTHRUS low) are sent when the routine is idle,
# route 2 holds and FLAG8 reads high [I 12d0be: 12d0c5..12d0e6, then the byte and the strobe 12d0eb..12d0fd = 12cef5 / 12cbb1 /
# 12d0ac in the same order: switches, byte, strobe]. TXFS (FLAG4), which ICOM clears there [I 12d0d3 / 12d0df: "TXFS low on
# the first receive block after transmit"], is NOT touched here: it belongs to package tx (src/tx.inc, tx_sample must lower it in
# its own receive path); conv_att does the rest of 12d0be. The only caller is src/rxfeat.inc (xf_rfg: RF gain word 23 and the
# automatic level loop, CONV_ENABLE = 1), and only when the value changes (ICOM: 124fa5..125060). Clobbers R1, R4, R5; preserves
# R0, R2, R3, R6. A job cut by an abort is queued again; the end of the init list sends a wanted non-zero value again.
conv_att:
    R1 = CONV_ENABLE
    COMP(R1, R13)
    IF EQ RTS
    COMP(R4, R13)
    IF LT JUMP cv_att_bad
    R5 = 316
    COMP(R4, R5)
    IF GE JUMP cv_att_bad
    DM(CV_ATTV) = R4
    R1 = 1
    DM(CV_ATTQ) = R1
    DM(CV_DIRTY) = R1
    RTS
cv_att_bad:
    R1 = 3
    DM(CV_ERR) = R1
    RTS

# every frame, first
conv_tick:
    R0 = CONV_ENABLE
    COMP(R0, R13)
    IF EQ RTS                   # guard 1: the whole routine is off
    R0 = DM(CV_STATE)
    COMP(R0, R13)
    IF NE JUMP cv_busy
    R0 = DM(CV_DIRTY)           # idle and nothing has changed since the last look: 9 instructions in all
    COMP(R0, R13)
    IF EQ RTS
    CALL cv_route               # something may have changed: anything to do? only in route 2
    COMP(R0, R13)
    IF NE JUMP cv_clean
    R0 = DM(CV_INITD)
    COMP(R0, R13)
    IF EQ JUMP cv_w_init
    R1 = 1
    R0 = TX_ENABLE              # ICOM's order after a word 00: the transmit bit first (DAC word 00 01 / 00 0F), then the receive bit
    COMP(R0, R13)               # (ADC words) [I 126f7d -> 126306: 12d3e3 / 12d39c, then 12d292 / 12d241]
    IF EQ JUMP cv_notx
    R4 = DM(CV_CMD00)           # transmit = word 00 bit 23 and not bit 22, only in a TX build (tx.inc never transmits with both set)
    R5 = LSHIFT R4 BY -22
    R5 = R5 AND R1
    R5 = R5 XOR R1
    R4 = LSHIFT R4 BY -23
    R4 = R4 AND R1
    R4 = R4 AND R5
    R0 = DM(CV_TXL)
    COMP(R0, R4)
    IF NE JUMP cv_w_tx
cv_notx:
    R4 = DM(CV_CMD00)           # receive on = word 00 bit 22
    R4 = LSHIFT R4 BY -22
    R4 = R4 AND R1
    R0 = DM(CV_RXL)
    COMP(R0, R4)
    IF NE JUMP cv_w_rx
    R0 = DM(CV_ATTQ)
    COMP(R0, R13)
    IF NE JUMP cv_att_tx
cv_clean:
    DM(CV_DIRTY) = R13          # nothing to do until the next word 00 / 02 or conv_att
    RTS

cv_w_init:                      # job 1: the init list
    R0 = CV_E_INIT
    R1 = CV_N_INIT
    R2 = 1
    R3 = 0
    JUMP cv_start
cv_w_rx:                        # job 2: R4 = wanted state
    R0 = CV_E_RXOFF
    COMP(R4, R13)
    IF EQ JUMP cv_w_rx1
    R0 = CV_E_RXON
cv_w_rx1:
    R1 = 2
    R2 = 2
    R3 = PASS R4
    JUMP cv_start
cv_w_tx:                        # job 3: R4 = wanted state
    R0 = CV_E_TXOFF
    COMP(R4, R13)
    IF EQ JUMP cv_w_tx1
    R0 = CV_E_TXON
cv_w_tx1:
    R1 = 1
    R2 = 3
    R3 = PASS R4
    JUMP cv_start
cv_att_tx:                      # an attenuator value waits: held back while transmitting [own, review 2026-12-08] - its job also
                                # moves RXATTS / RXTHRUS, which the transmit path owns then. Transmitting = the DAC-on state was sent
                                # (CV_TXL; equal to word 00's transmit state here) or tx_sample still reports TX (DM(TXF): also the
                                # 24 blocks after TXFS fell). CV_DIRTY stays set: the next frame looks again. TX_ENABLE = 0: never
    R0 = TX_ENABLE
    COMP(R0, R13)
    IF EQ JUMP cv_w_att
    R0 = DM(CV_TXL)
    COMP(R0, R13)
    IF NE RTS
    R0 = DM(TXF)
    COMP(R0, R13)
    IF NE RTS
cv_w_att:                       # job 4
    R0 = CV_E_ATT
    R1 = 1
    R2 = 4
    R3 = 0

cv_start:                       # R0 = first entry, R1 = entries, R2 = job, R3 = arg: guard 2, then open
    R5 = FLAGS                  # FLAG8 must read back as an output (bit 17) with value high (bit 16)
    R6 = CV_F8_BOTH
    R5 = R5 AND R6
    COMP(R5, R6)
    IF NE JUMP cv_f8bad
    DM(CV_PTR) = R0
    DM(CV_LEFT) = R1
    DM(CV_JOB) = R2
    DM(CV_ARG) = R3
    DM(CV_PH) = R13
    R5 = 1
    DM(CV_STATE) = R5
    R5 = 4
    COMP(R2, R5)
    IF NE JUMP cv_open
    R4 = DM(CV_ATTV)            # job 4: the value, the RF switches, the entry
    DM(CV_ATTQ) = R13
    R5 = 60
    COMP(R4, R5)
    IF LT JUMP cv_att_lo
    R4 = R4 - R5
    BIT SET FLAGS CV_F_RXATTS   # v >= 60: RXATTS high, RXTHRUS low [I 12d0d6, 12d0d9]
    BIT CLR FLAGS CV_F_RXTHRU
    JUMP cv_att_ent
cv_att_lo:
    BIT CLR FLAGS CV_F_RXATTS   # v < 60: RXATTS low, RXTHRUS high [I 12d0e2, 12d0e6]
    BIT SET FLAGS CV_F_RXTHRU
cv_att_ent:
    DM(CV_E_ATT + 3) = R4
    JUMP cv_open
cv_f8bad:
    R1 = 1
    DM(CV_ERR) = R1
    RTS

cv_route:                       # R0 = 0 if the last word 02 selects FPGA route 2 (bits 5..4 = 2), else non-zero
    R0 = DM(CV_CMD02)
    R0 = LSHIFT R0 BY -4
    R1 = 3
    R0 = R0 AND R1
    R1 = 2
    R0 = R0 XOR R1
    RTS

cv_busy:                        # a word is open: guards first, every tick
    CALL cv_route
    COMP(R0, R13)
    IF NE JUMP cv_a_route
    R5 = FLAGS
    R6 = CV_F8_BOTH
    R5 = R5 AND R6
    COMP(R5, R6)
    IF NE JUMP cv_a_f8
    R0 = DM(CV_PH)
    COMP(R0, R13)
    IF NE JUMP cv_shift
cv_open:                        # open the entry at CV_PTR: values, pins, select
    R0 = DM(CV_PTR)
    I4 = R0
    R0 = DM(I4, M1)             # select code
    DM(CV_SEL) = R0
    R0 = DM(I4, M1)             # strobe
    DM(CV_STB) = R0
    R2 = DM(I4, M1)             # bits
    DM(CV_BITS) = R2
    R3 = DM(I4, M1)             # value, left-aligned
    R4 = 32
    R4 = R4 - R2
    R3 = LSHIFT R3 BY R4
    DM(CV_VAL) = R3
    CALL cv_pins_on
    R0 = DM(CV_SEL)
    R1 = 1
    COMP(R0, R1)
    IF NE JUMP cv_o_dac
    BIT CLR FLAGS CV_F_ADC      # SCS_ADC low [I 12d10a]
    JUMP cv_o_sel
cv_o_dac:
    R1 = 2
    COMP(R0, R1)
    IF NE JUMP cv_o_sel
    BIT CLR FLAGS CV_F_DAC      # SCS_DAC low [I 12d2e3]
cv_o_sel:
    CALL cv_dly                 # select low -> first clock edge
    R0 = 1
    DM(CV_PH) = R0
cv_shift:                       # up to CV_BPT bits, MSB first: data (clock low), clock high, clock low
    R4 = DM(CV_VAL)
    R5 = DM(CV_BITS)
    R6 = CV_BPT
    R6 = MIN(R6, R5)
    R5 = R5 - R6
    DM(CV_BITS) = R5
    R15 = CV_CLK_HI
cv_bit:
    R1 = LSHIFT R4 BY -31       # the data bit: PIN0 field of P01 = 0 LOW / 1 HIGH, the clock field stays LOW
    R4 = LSHIFT R4 BY 1
    DM(SRU2_PIN0) = R1
    CALL cv_dly
    R2 = R1 OR R15
    DM(SRU2_PIN0) = R2          # clock high: the device samples
    CALL cv_dly
    DM(SRU2_PIN0) = R1          # clock low again, data still the same
    CALL cv_dly
    R6 = R6 - 1
    IF NE JUMP cv_bit
    DM(CV_VAL) = R4
    COMP(R5, R13)
    IF NE RTS                   # more bits: the next frame (clock low, pins stay driven, select stays low)
cv_close:                       # the last bit is out: wait, raise the select / strobe, release the pins
    CALL cv_dly
    CALL cv_dly
    CALL cv_dly
    CALL cv_dly
    CALL cv_dly
    CALL cv_dly                 # [I 12d16a..: a wait of 32 loop passes before the select goes high]
    R0 = DM(CV_SEL)
    R1 = 1
    COMP(R0, R1)
    IF NE JUMP cv_c_dac
    BIT SET FLAGS CV_F_ADC      # SCS_ADC high [I 12cba6]
    JUMP cv_c_stb
cv_c_dac:
    R1 = 2
    COMP(R0, R1)
    IF NE JUMP cv_c_stb
    BIT SET FLAGS CV_F_DAC      # SCS_DAC high [I 12cb9b]
cv_c_stb:
    R0 = DM(CV_STB)
    COMP(R0, R13)
    IF EQ JUMP cv_c_end
    BIT SET FLAGS CV_F_ATT      # SCS_ATT strobe: high, then low [I 12cbb1, 12d0ac]
    CALL cv_dly
    BIT CLR FLAGS CV_F_ATT
cv_c_end:
    CALL cv_dly
    CALL cv_pins_off            # both pins are inputs again, then the sources LOW
    DM(CV_PH) = R13
    R0 = DM(CV_PTR)
    R1 = 4
    R0 = R0 + R1
    DM(CV_PTR) = R0
    R0 = DM(CV_NW)
    R0 = R0 + 1
    DM(CV_NW) = R0
    R0 = DM(CV_LEFT)
    R0 = R0 - 1
    DM(CV_LEFT) = R0
    IF NE RTS                   # more entries: the next frame
    DM(CV_STATE) = R13          # the list is done: the job's result; look again next frame (word 00 may have changed meanwhile)
    R2 = 1
    DM(CV_DIRTY) = R2
    R0 = DM(CV_JOB)
    R1 = DM(CV_ARG)
    R2 = 1
    COMP(R0, R2)
    IF NE JUMP cv_d_rx
    DM(CV_INITD) = R2
    R0 = DM(CV_ATTV)            # the init list ended with the attenuator at 0 [I 12d0be v = 0]: a wanted value is sent again
    COMP(R0, R13)
    IF EQ RTS
    DM(CV_ATTQ) = R2
    RTS
cv_d_rx:
    R2 = 2
    COMP(R0, R2)
    IF NE JUMP cv_d_tx
    DM(CV_RXL) = R1
    RTS
cv_d_tx:
    R2 = 3
    COMP(R0, R2)
    IF NE RTS
    DM(CV_TXL) = R1
    RTS

cv_a_route:
    R7 = 2
    JUMP cv_abort
cv_a_f8:
    R7 = 1
cv_abort:                       # R7 = error code: selects high, pins released, job dropped
    DM(CV_ERR) = R7
    BIT SET FLAGS CV_F_ADC      # idle levels (a no-op unless the select is low)
    BIT SET FLAGS CV_F_DAC
    CALL cv_pins_off
    DM(CV_PH) = R13
    R7 = DM(CV_JOB)             # an attenuator job that was cut: its value (CV_ATTV) is still wanted, it is queued again
    R1 = 4
    COMP(R7, R1)
    IF NE JUMP cv_ab1
    R1 = 1
    DM(CV_ATTQ) = R1
cv_ab1:
    DM(CV_STATE) = R13
    R7 = 1
    DM(CV_DIRTY) = R7
    RTS

cv_pins_on:                     # the only place that drives the pins: sources LOW first, then the enables
    DM(SRU2_PIN0) = R13
    R0 = CV_PBEN_ON
    DM(SRU2_PBEN0) = R0
    RTS

cv_pins_off:                    # the clock is low here: the enables LOW first (inputs, pull-ups), then the sources LOW
    DM(SRU2_PBEN0) = R13
    DM(SRU2_PIN0) = R13
    RTS

cv_dly:                         # about CV_DLYN * 2 + 4 core cycles [G: ICOM's half period is 40]
    LCNTR = CV_DLYN, DO cv_dl UNTIL LCE
    NOP
cv_dl: NOP
    RTS
conv_end:
