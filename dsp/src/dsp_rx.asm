# Receiver for the IC-705 IF-DSP (ADSP-21478), tools/sharc/sasm.py syntax: successor of
# tools/sharc/examples/dsp_radio.asm (which stays as copied) that obeys the receive command words
# firmware-main actually sends (main/diag/m_ifdsp.c, main/diag/M_IFDSP.md section 4). RECEIVE ONLY.
#   DFR_RXIF (complex baseband around the dial, 48 kHz, L = Q, R = I, 24 bit left-justified in 32-bit
#   I2S slots) on SPORT4 A from DAI_P01, x gain of word 27
#     -> z = x exp(-j ph1)                      ph1 step: window centre (words 20 / 21, 22, 11)
#     -> u = 8th-order Butterworth low pass of z, one of 11 classes (cut-off = half width of the window)
#     -> demodulator from word 22 (RX mode byte, bits 15..8):
#          USB 00 / RTTY-R 05, LSB 01 / RTTY 04   y = Re(u exp(j ph2)) (Weaver SSB)
#          CW 02 / CW-R 03                       the same, window centre moved by the BFO of word 11
#          AM 0A                                 |u| less its mean; AGC on the carrier
#          FM 0B 0C 10                           phase discriminator on u; no AGC (level = deviation)
#          WFM 0F and every other code           muted
#     -> SSB: audio AGC, gain limited by the RF gain (word 23)
#     -> the speaker mixer, ICOM's output object 0 [I 12922c, 1290c4, 128ff9, 12fd3f, 129067]:
#          audio x AF gate ramp (word 01 bit 11: 10 ms up, 5 ms down) + switch (word 01 bit 12) x tone vector (beep of word 44 / 50 byte 2
#          + the side tone DM(TONE_ST) of src/tx.inc), x fixed factor (3.0 route 1, else 4.11), x level law B of word 50 byte 0
#          (smoothed 0.01 per sample), limiter 0.9615 (0.7026 route 1) and 0.999, x 0.99
#     -> DAX_DET1 (SPORT2 B to DAI_P13, I2S L) -> AK4951 IC251 -> speaker.
#   Receiver audio level in front of the mixer: ICOM's AGC output, 0.50 peak for a steady SSB tone [I 127cdb: 0.53 x 0.9448]; package rxb's
#   AGC delivers it (the AGC of before: 0.30). AM (full modulation) and FM (5 kHz deviation) are scaled here to the same 0.50 [G].
#   The hold bit (word 01 bit 0) zeroes the receiver INPUT [I 12b09c, 12b209]; after the release 10 ms of silence and a 10 ms fade-in
#   [I 12b0ce..12b0ed, 1263c0]; the tones go on. Word 00 bit 22 = 0: receive off [I 12aeb0]; bit 7: hold ineffective, release at once.
#   S-meter: power of u (the in-band level), averaged, 10-bit class-1 status word every 10 ms; 0 while held (unless word 00 bit 7) or with
#   the AGC off (word 00 bit 8 = 0); bits 27..26 = the mode class of word 22 in every mode.
# One interrupt per 48 kHz frame (SPORT4 receive buffer not empty, P8I), IDLE in between.
# Build: build.sh makes a top file per variant (out/ifdsp/rx/top_<variant>.asm) that defines the build
# flags, includes the generated tables (rx_tables.inc: COSTAB BQC CLS20 LAWB RFTAB NCLS) and then this file:
#   TX_ENABLE    1: the transmit path of src/tx.inc may run (variant dsp_trx; simulation only).
#                0: transmit words are ignored, SPORT2 A is never enabled, TXFS never raised (dsp_rx)
#   CONV_ENABLE  1: the bit-banged converter set-up of src/conv.inc may run. 0 (default): never called
#   C_RECALC     1: recalc is the g21k-compiled C version (src/c/), 0: the assembly version below,
#                2: the assembly version, but the C runtime is initialised (cc_init): test reference of ccheck.py
#
# MODULES (one file each, included at the end; every hook exists as a stub from the start):
#   src/rxfeat.inc   receive features: rxf_init, rxf_cmd, rxf_pre, rxf_agc, rxf_fm, rxf_af, rxf_noise
#   src/tx.inc       transmit path:    tx_init, tx_cmd, tx_sample
#   src/iqout.inc    IQ to the CPU:    iq_init, iq_cmd, iq_tap
#   src/wide.inc     wide IQ:          wd_cmd (7E 57 / 7E 58: DAI pin-to-pin routes; nothing per frame); memory 0xB77F0..0xB77FF
#   src/conv.inc     converters:       conv_init, conv_cmd, conv_tick
#   src/wfm.inc      DFR_WFM (SPORT4 B): wfm_init, wfm_cmd, wfm_rxb, wfm_frame (side channels, ADC overload, WFM audio),
#                    wfm_ovf (replaces rxf_ovf: ICOM's overload rule), wfm_field (WFM S-meter); memory 0xB7800..0xB7BFF
# Hook contract. Everything runs in the one interrupt (sp4_isr), so hooks are never re-entered.
#   Always preserved by a hook: R13 (= 0, also +0.0), M1 (= 1). Free for a hook: R0..R12, R14, R15,
#   I1, I2, I4, I5, M4, unless listed as input / output below. No hook may enable interrupts, IDLE or loop
#   for more than a few hundred instructions (5120 core cycles per 48 kHz frame, all modules together).
#   x_init            called once from start, interrupts off, after board_init (pins, link, codecs)
#   x_cmd             called for EVERY command word from the CPU: R3 = word, R6 = opcode (bits 31..24);
#                     must preserve R0, R2, R3, R6. The last word per opcode is in CMDTAB[opcode] already
#   iq_tap            every frame, first: the raw receive words are in DM(XI_RAW) / DM(XQ_RAW) (int32,
#                     24 bits left-justified, I and Q). Nothing to preserve but R13 / M1
#   conv_tick         every frame, first. Nothing to preserve but R13 / M1
#   tx_sample         every frame. Returns R4 = 0: receiving, the receive chain runs. R4 != 0: transmitting (and
#                     the 24 blocks after TXFS fell, receiver input zeroed [I 1258cd]), F0 = the TX MONITOR sample only
#                     (word 59 byte 0 / 255 x 2 [I 12ec0c], |F0| < 0.9): it REPLACES the receiver audio in front of the
#                     speaker mixer (it gets the tone vector, the fixed factor, level law B and the limiter like receiver
#                     audio, not the gate ramp); the receive chain and the S-meter word are skipped, the AF gate ramp
#                     restarts from 0 after the transmission. Every frame while TX_ENABLE = 1 (also receiving) it writes
#                     the side-tone sample to DM(TONE_ST) (float, already x trunc(0.7 x word 50 byte 1) / 255; 0.0 when
#                     silent): the speaker mixer adds it BEFORE the AF level law, switched by word 01 bit 12 [I 12a588].
#                     It also keeps class-0 bits 25 / 15 / 5 in DM(LK_CL0) (side tone, TX envelope, VOX voice)
#   tx_avox           after the speaker sample is final (F0, preserved): anti-VOX detector, class-0 bit 4 (src/tx.inc)
#   tone_rx           in the FM discriminator path, F0 = discriminator sample in / out unchanged: class-A word
#                     0xA00000vv in DM(LK_CLA), DM(LK_CLASEQ) + 1 every 96 frames (src/tone.inc); (25Y) + the receive tone squelch
#                     detector of 7E 0B (tn_cmd from ext_cmd, tn_gate in s_neq; clobbers R1..R12, I4 while it is on)
#   rxf_pre           F0 = xi, F1 = xq (after the word-27 gain) in / out: noise blanker
#   rxf_agc           F0 = demodulated sample, F1 = detector input (SSB: |y|, AM: the carrier) -> F0 =
#                     sample after the AGC. DM(DEMOD) = 0 SSB / CW, 1 AM
#   rxf_fm            F0 = FM discriminator output (0.30 at 5 kHz deviation) in / out: de-emphasis, noise detector
#   rxf_af            F0 = audio of any mode before the AF level law, in / out: notches, noise reduction
#   rxf_noise         every 10 ms in FM (and AM when rxf_nz says so): R4 = unclamped S-meter field -> R6 = noise byte 0..81; preserve R4
#   rxf_nz            -> R7 != 0: this mode sends noise-sample words (FM; AM with 7E 03 bit 2); clobbers R5
#   rxf_ovf           -> R5 = 0x80000000 if an ADC overload was seen since the last S-meter word (class 9), else 0
# Memory (block 1, normal words): 0xB2000..0xB2CFF this file + board.inc + tables; 0xB3000..0xB3FFF tx.inc;
#   0xB4000..0xB5FFF rxfeat.inc; 0xB6000..0xB6FFF iqout.inc; 0xB7000..0xB70FF conv.inc; 0xB7C00..0xB7FFF tone.inc; C data / stack
#   0xC1000..0xC2FFF (block 2).
# OUR extension word (not ICOM's): 7E ss xx xx, ss = sub-function: 00 query -> class-F style reply
#   FE 4F vv cc ('O', version vv = EXT_VERSION, cc = capability bits: 0 receive features, 1 transmit
#   compiled in and enabled, 2 IQ stream to the CPU, 3 converter set-up enabled, 4 C control code,
#   5 tone module (src/tone.inc: class-A word));
#   01 IQ stream (iqout.inc), 02 transmit data source (tx.inc), 03 receive options (rxfeat.inc), 04 start-up / converter
#   status query -> FE 43 hh cc (ext_st below). CONTRACT.md sections 6, 7.
.equ HSK1_TICKS, 4800           # SPORT4 interrupts: ~0.1 s
.equ EXT_VERSION, 1

# ---- state (block 1) --------------------------------------------------------------------------
.equ RD, 0xB2300
.equ XQ_RAW, RD + 0
.equ XI_RAW, RD + 1
.equ LR, RD + 2                 # 0: the next word is L (Q)
.equ PH1, RD + 3                # NCO 1 phase / step (32-bit, 2^32 = 48 kHz)
.equ ST1, RD + 4
.equ PH2, RD + 5
.equ ST2, RD + 6
.equ DEMOD, RD + 7              # 0 SSB / CW, 1 AM, 2 FM, 3 muted, 4 WFM (audio from DFR_WFM, src/wfm.inc)
.equ VOL, RD + 8               # AF level law B target of word 50 byte 0 (LAWB), the mixer smooths it into GL
.equ MUTEG, RD + 9              # AF gate ramp variable: +1/480 per frame while open (to 1), -1/240 while closed (to -0.5); gain = max(it, 0)
.equ PAVG, RD + 10              # averaged power of u
.equ ENV, RD + 11
.equ DCAVG, RD + 12
.equ FMPI, RD + 13
.equ FMPQ, RD + 14
.equ FMHP1, 0xB76F0           # (25S) the FM 300 Hz high-pass state (s1, s2): free block-1 words after BQF (0xB76B0..0xB76EB)
.equ FMHP2, 0xB76F1
.equ FMD, 0xB76F2             # (25S) the FM noise detector's input of this sample (the old asin value)
.equ SMCNT, RD + 15
.equ UR, RD + 16
.equ ZI, RD + 17
.equ SMSEQ, RD + 18
.equ MUTET, RD + 19             # AF gate: 1.0 open (word 01 bit 11), 0.0 closed; the hold bit does not act on it
.equ HOLD, RD + 20              # word 01 bit 0
.equ RXG, RD + 21               # word 27 byte 1 / 74
.equ GMAX, RD + 22              # unused since the RF gain is the step attenuator (src/rxfeat.inc); the word stays (tools/ccheck.py)
.equ COEFP, RD + 23             # address of the selected low-pass class
.equ BPH, RD + 24               # beep NCO
.equ BST, RD + 25
.equ BLEV, RD + 26              # beep level (word 50 byte 2 / 255)
.equ BON, RD + 27               # beep oscillator running (word 44 pitch != 0 and not yet faded out)
.equ BAMP, RD + 28              # 2.1 x BLEV: the beep amplitude before the mixer [I 12a595: x 2.1; 12a49a: byte / 255]
.equ LASTFIL, RD + 29           # opcode of the last pass band word: 0x20 / 0x21 / 0
.equ TXF, RD + 30               # tx_sample's answer for this frame (!= 0: transmitting)
.equ TONE_ST, RD + 31           # side-tone sample of this frame (float), written by tx.inc every frame (23E: in every variant, word 00 bit 21); already x trunc(0.7 x word 50 bits 15..8) / 255; added to the tone vector BEFORE the AF level law
# (23W) equalizer blocks (TX: src/tx.inc, the microphone term; RX: s_mix, the speaker audio only), words 0xB3300..0xB333F (tx.inc's
# memory, free; every variant). Per block: 3 sections b0 b1 b2 a1 a2 (+0 .. +14, the rows of TXEQLS / TXEQPK / TXEQHS or RXEQHS picked
# by the 7E 08 / 7E 09 word), 6 state words (+0x10 .. +0x15), +0x18 = 1 when it runs (on and not all three 0 dB: else an exact bypass),
# +0x19 = the 16-bit word in effect (debug word E0000062)
.equ TEQ, 0xB3300
.equ REQ, 0xB3320
.equ PREV20, RD + 32            # the last word 20 / 21 acted on (a word equal to it does nothing [I 126477, 1264bc]); 0xFFFFFFFF = none
.equ PREV21, RD + 33
.equ FADE, RD + 34              # unmute fade variable after a hold [I b4911]: -1.0 at hold, + FSTEP per frame to 1.0; < 0: input zeroed
.equ FSTEP, RD + 35             # 1/480 (10 ms) or 1.0 with word 00 bit 7 [I 1263c0, b490e]
.equ MCLS, RD + 36              # status word bits 27..26 (mode class of word 22), already shifted
.equ RXON, RD + 37              # word 00 bit 22: receive on [I 12aeb0]; default 0 = ICOM's default word 00000000 [I 12606a]
.equ HZERO, RD + 38             # the hold zeroes the receiver: word 01 bit 0 and not word 00 bit 7
.equ BENV, RD + 39              # beep envelope 1.0 .. 0.0 [I b4510 + 4: -1 .. 0]
.equ BEST, RD + 40              # envelope fall per frame: 0 steady, 0.1 / 6 while fading out [I 12fb0f: 0.1 per 8 kHz sample]
.equ BTM, RD + 41               # click timer, starts at -1.0 [I 12fb0d]
.equ BTINC, RD + 42             # timer step per frame: 0 (continuous) or 0.0625 / 6 (click: 2 ms) [I 126ddc]
.equ GL, RD + 43                # the level gain, smoothed: GL += 0.01 (VOL - GL) per frame [I 12fa2d]
.equ FIXF, RD + 44              # speaker fixed factor: 3.0 when word 02 bits 9..8 = 1, else 4.11 [I 129291..12929f]
.equ LIM, RD + 45               # speaker limiter: 0.7026 route 1, else 0.9615 [I 129078..129086]
.equ TSW, RD + 46               # word 01 bit 12: the tone vector goes to the speaker [I 1292b1]
.equ LASTC, RD + 47             # the filter class (COEFP) the biquad states belong to: a change clears them (s_run)
.equ BQS_I, 0xB2340             # biquad states s1 s2 x 4, I and Q
.equ BQS_Q, 0xB2348

.data RD
.word 0, 0, 0, 0, 0x08000000, 0, 0x08000000, 0
.float 0.0, 0.0, 1.0e-12, 1.0e-6, 0.0, 0.0, 0.0
.word 0, 0, 0, 0
.float 0.0
.word 0
.float 1.0, 10000.0
.word BQC + 440, 0, 0          # (20) class 22 = -6 dB half width 1500 Hz (was class 5 of the old table)
.float 0.0
.word 0
.float 0.0
.word 0, 0
.float 0.0
.word 0xFFFFFFFF, 0xFFFFFFFF
.float 1.0, 0.0020833333
.word 0, 0, 0
.float 0.0, 0.0, -1.0, 0.0, 0.0, 4.11, 0.9615
.word 0, 0
.data BQS_I
.zero 16

.vector 19, sp4_ent             # P8I = SPORT4 (PICR reset default, HWR table A-6)
.org 0x8C098                    # (14P) SFT0I vector slot 38: the whole handler inside the slot (src/board.inc p14_*)
    DM(P14_S0) = M1
    RTI
.org 0x8C100
.entry start
start:
    R0 = 1                      # PROBE = 2 (O705RX08P) only: HSK0 stage pulse 1 = the program was entered (src/board.inc p8_stage)
    CALL p8_stage
    R0 = 0                      # the boot stream is over: the SPI slave stops listening (the loader clocks ff words until HSK1
    DM(SPIDMAC) = R0            # low; until 07 board_init did this, now pll_init's bypass time comes first)
    DM(SPICTL) = R0             # SPIEN = 0, SPIMS = 0: never a master (check.sh step 7)
    CALL core_init              # IRPTL / LIRPTL / IMASKP / IMASK cleared, cache flushed, L registers 0, MODE1 known [I 130d1c]
    R0 = 2
    CALL p8_stage
    CALL pll_init               # PMCTL by ICOM's bypass sequence (anomaly 15000020) [I 1274fe]
    R0 = 3
    CALL p8_stage
    CALL board_init             # pins, link_init, HSK0 low, both codecs, AFOS last (src/board.inc); HSK1 low below
    R0 = 5
    CALL p8_stage
    M1 = 1
    CALL rxf_init
    CALL tx_init
    CALL iq_init
    CALL conv_init
    CALL wfm_init
    CALL cc_init                # src/c/cc_glue.asm: returns at once unless C_RECALC
    R0 = 6                      # stage pulse 6 (PROBE >= 2): the module inits returned
    CALL p8_stage
    R0 = 0x030189F0             # SPORT2: SPEN_B, SPTRAN, SLEN 32, I2S, as Icom's bits 15/16
    DM(SPCTL2) = R0
    DM(TXSP2B) = R13            # two words in the buffer for the first frame
    DM(TXSP2B) = R13
    DM(FMHP1) = R13             # (25S) the FM high-pass from rest (block-1 RAM is not zero at power-up)
    DM(FMHP2) = R13
    R0 = 0x020189F1             # (19) SPORT1 A = DAX_DET2 to the USB / BT codec IC301: transmit, SLEN 32, I2S, SPEN_A [I 12d6fb:
    DM(SPCTL1) = R0             # SPCTL1 0x24189f0 with DMA; ours core-driven]; clock / frame / data pin as ICOM's SRU (board_init)
    DM(TXSP1A) = R13
    DM(TXSP1A) = R13
    R0 = 0x000189F1 | WF_SPENB  # SPORT4: SPEN_A + SPEN_B (DFR_WFM, src/wfm.inc), receive, SLEN 32, I2S
    DM(SPCTL4) = R0
    R0 = 0x000189F1             # (22) SPORT3 A: DFR_SCIF (the FPGA's scope link), receive, SLEN 32, I2S; read only by the wide scope
    R1 = TX_ENABLE              # (src/scope.inc sct_w), never waited for. Receive-only images: this one write (TX-safety contract).
    COMP(R1, R13)               # (23M) transmit images: + SPORT3 B (IC251 SDTO = the microphone) as ICOM: the configuration with both
    IF EQ JUMP st_sp3           # channels off, FS_BOTH (bit 22, "=1 if both channels" in I2S [D HWR table 11-9]) as ICOM's 0x4189F0
    R0 = 0x004189F0             # [I 12d70a], then both enables in one write [I 12d790..12d79e]. 23K wrote B alone in tx_init and ORed
    DM(SPCTL3) = R0             # A in here later, without FS_BOTH: on the radio the microphone audio never arrived
    R0 = 0x014189F1
st_sp3:
    DM(SPCTL3) = R0
    BIT SET LIRPTL 0x1000       # P8I unmasked (LIRPTL bit 12)
    R0 = 7                      # stage pulse 7 (PROBE >= 2): SPORT2 / SPORT4 enabled, P8I unmasked
    CALL p8_stage
    R0 = PROBE                  # (decided while the interrupts are still off: no flag of ours is live across one)
    R1 = 2
    COMP(R0, R1)
    IF EQ JUMP st_p8
    R1 = 5
    COMP(R0, R1)
    IF EQ JUMP st_p14           # PROBE = 5 (O705RX14P): polled link + interrupts one at a time on request (src/board.inc p14_*)
    R1 = 4
    COMP(R0, R1)
    IF EQ JUMP st_p10           # PROBE = 4 (O705RX10P): slow serial report, never an interrupt (src/board.inc p10_main)
    R1 = 2
    COMP(R0, R1)
    IF GT JUMP st_p9            # PROBE = 3 (O705RX09P): no interrupt until the owner asks for it (src/board.inc p9_main)
    # (14) NO interrupt: the radio (08P .. 13A) dies at the first one, whatever the vector table holds; ICOM's program takes none in
    # normal work either (only P14I / CB7I unmasked [I 128bac, 130d76]) and polls everything from its main loop [I 128bc9]. Ours
    # does the same now: the main loop polls the SPORT4 receive buffer (the old frame-interrupt body, sp4_isr, returns by RTS when
    # POLLED is set) and the core-timer latch (tmr_poll); the link is polled at the end of every pass (link_pollf, bounded).
    DM(POLLED) = M1
    BIT CLR IMASK 0x10          # nothing unmasked (MODE1 IRPTEN is never set in the receive images)
    BIT CLR LIRPTL 0x1000
    BIT CLR FLAGS HSK1          # HSK1 low = "the program runs" [I 128bbe]; the CPU's 020000A0 is taken by the polled link
    DM(PR_ON) = M1              # PROBE = 1 only: HSK0 diagnostics from now on (src/board.inc pr_tick)
    R0 = 0x1D1E000C             # IDLE_MAGIC: an idle pass below is 12 instructions (the runner's INSNS leaves them out:
    DM(IDLE_MAGIC) = R0         # src/iq_hook.h idle_insns; check.sh budgets keep counting work only)
main:                           # idle pass: 12 instructions; the link and the timer latch at least every 64 idle passes (~3 us)
    R0 = DM(SPCTL4)             # (PROBE = 6, O705RX15P: p15_beat toggles HSK0 every 4096 work / link passes, see board.inc)
    R1 = 0xC0000000             # DXS_A: a SPORT4 word waiting
    R0 = R0 AND R1
    COMP(R0, R13)
    IF NE JUMP m_work
    R0 = DM(IDLE_N)
    R0 = R0 + 1
    DM(IDLE_N) = R0
    R1 = 63
    R0 = R0 AND R1
    COMP(R0, R13)
    IF NE JUMP main
    CALL link_pollf
    CALL spk_flush
    CALL usb_flush
    CALL tq_flush               # (23I) DFX_TXIF words waiting (src/tx.inc; returns at once unless TX_ENABLE and words wait)
    CALL sc_work                # (21) one slice of the panorama frame (src/scope.inc)
    CALL tmr_poll
    CALL p15_beat
    CALL p17_chk
    JUMP main
m_work:
    CALL sp4_isr                # every SPORT4 word waiting, then link_pollf (isrx), RTS (POLLED)
    CALL spk_flush              # (20) the speaker queue
    CALL usb_flush
    CALL iq_flush               # (25M) the IQ stream's queue (src/iqout.inc)
    CALL tq_flush               # (23I) the DFX_TXIF queue
    CALL sc_worktx              # (23a) transmitting: the panorama's one slice of this frame right after its DFX_TXIF words (src/scope.inc)
    CALL tmr_poll
    CALL p15_beat
    CALL p17_chk
    JUMP main
st_p8:                          # PROBE = 2 (O705RX08P): stage pulse 8, then the same two steps, then the status-frame loop
    R0 = 8
    CALL p8_stage
    CALL p8_arm
    BIT CLR FLAGS HSK1          # here BEFORE the interrupts: the loader stops counting HSK0 pauses at HSK1 low, so the marks of
    BIT SET MODE1 IRPTEN        # the first interrupts never add to the 6 (the CPU's 020000A0 waits in the SPIB ring meanwhile)
    JUMP p8_main

st_p9:                          # PROBE = 3: stage pulse 8, HSK1 low with MODE1 IRPTEN still OFF, then the polled frame loop
    R0 = 8
    CALL p8_stage
    CALL p9_arm
    BIT CLR FLAGS HSK1
    JUMP p9_main

st_p14:                         # PROBE = 5: stage pulse 8, nothing unmasked, HSK1 low, the 10P report loop with p14 phases
    R0 = 8
    CALL p8_stage
    BIT CLR IMASK 0x10
    BIT CLR LIRPTL 0x1000
    BIT CLR FLAGS HSK1
    JUMP p10_main

st_p10:                         # PROBE = 4: stage pulse 8, HSK1 low, MODE1 IRPTEN never set
    R0 = 8
    CALL p8_stage
    BIT CLR FLAGS HSK1
    JUMP p10_main

sp4_ent:                        # P8I entry: O705RX08P's interrupt mark and the frame-interrupt counter (status bit F)
    CALL p8_mark_in
    R0 = DM(P8_SPN)
    R0 = R0 + 1
    DM(P8_SPN) = R0
sp4_isr:                        # every word in the SPORT4 receive buffer: L = Q, then R = I
    R0 = DM(SPCTL4)
    R1 = 0xC0000000             # DXS_A: receive buffer status
    R0 = R0 AND R1
    COMP(R0, R13)
    IF EQ JUMP isrx
    R0 = DM(RXSP4A)
    DM(LK_TMRALIVE) = M1        # (14) a frame word arrived = frame clock seen (7E 04 bit 6); was counted by tmr_isr
    R2 = DM(P18_NW)             # (18) words read (debug word E0000006)
    R2 = R2 + 1
    DM(P18_NW) = R2
    R1 = DM(LR)
    CALL wfm_rxb                # the B word of this slot (src/wfm.inc); keeps R0, R1
    COMP(R1, R13)
    IF NE JUMP isr_r
    DM(XQ_RAW) = R0
    R1 = 1
    DM(LR) = R1
    JUMP sp4_isr
isr_r:
    DM(XI_RAW) = R0
    DM(LR) = R13
    # (25S) the speaker queue FIRST, then the frame's work. SPORT2 B's hardware buffer holds one frame (2 words) and is emptied at
    # every frame clock; it was refilled only at the END of sample() (the frame's own words, or the queue behind them). On the chip
    # (slower than the model) a frame whose start was delayed by the previous one's tail - the S-meter every 480 frames is AFTER
    # the speaker write - reached that write after the next frame clock: B ran empty (SPCTL2 DERR_B), the queue kept one frame
    # more, and with the queue full every such slip dropped a frame (SPK_DROP). Radio 20261217v03 (25Q): ~110 slips + drops a
    # second, steady, whatever the CPU did - a pure tone (the CW side tone) came out rasping. Flushing here refills B as soon as
    # the frame is seen, from the slack the queue holds; radio 20261217v05: 0 drops a second (was ~110). Model cost +6
    # instructions a frame (the queue is empty in the model: no call). Tried and dropped: a flush per link
    # byte (+9) or after every link command word (+2) - no change on the radio. Receive only (TXF: the last frame transmitted):
    # while transmitting B is fed after A on purpose (src/tx.inc SPK_PRE; with FS_BOTH, B ahead of A let a late frame's A run
    # empty: cosim txpoll span0+stall60).
    R1 = DM(SPK_N)
    R2 = DM(TXF)
    COMP(R2, R13)
    IF NE R1 = PASS R13
    COMP(R1, R13)
    IF NE CALL spk_flush
    CALL sample
    JUMP sp4_isr
isrx:
    CALL link_pollf             # the CPU link, bounded per frame (src/board.inc, link_poll)
    CALL p8_mark_out
    R0 = DM(POLLED)             # (14) called from the main loop: return to it
    COMP(R0, R13)
    IF NE RTS
    RTI

# ---- one complex sample -> one speaker sample ----------------------------------------------------
sample:
    CALL conv_tick              # converter set-up state machine (src/conv.inc; returns at once unless CONV_ENABLE)
    CALL iq_tap                 # IQ stream to the CPU (src/iqout.inc)
    CALL sc_tap                 # (21) panorama capture (src/scope.inc)
    CALL tx_sample              # transmit path (src/tx.inc): R4 != 0 = transmitting, F0 = speaker sample
    DM(TXF) = R4
    COMP(R4, R13)
    IF EQ JUMP s_rx
    DM(MUTEG) = R13             # the receiver audio ramps up from 0 after the transmission
    JUMP s_mix                  # F0 = the monitor sample
s_rx:
    CALL wfm_frame              # DFR_WFM / level channel / overload (src/wfm.inc): R4 = DEMOD, WFM audio in F0
    R5 = DM(RXON)               # word 00 bit 22 = 0: the receive chain outputs zeros [I 12aeb0]
    COMP(R5, R13)
    IF NE JUMP s_on
    F0 = PASS F13
    JUMP s_mix
s_on:
    R5 = 4
    COMP(R4, R5)
    IF NE JUMP s_if
    R5 = DM(HZERO)              # WFM: the audio is ready (no demodulator, AGC, notch); silent while held
    COMP(R5, R13)
    IF NE F0 = PASS F13
    JUMP s_mix
s_if:
    R8 = -31
    R2 = 0xFFFFFF00             # the low byte of every FPGA word is a side channel (nibbles / overload): masked [I 1257ab..12580f]
    R0 = DM(XI_RAW)
    R0 = R0 AND R2
    F0 = FLOAT R0 BY R8         # xi in [-1, 1)
    R1 = DM(XQ_RAW)
    R1 = R1 AND R2
    F1 = FLOAT R1 BY R8         # xq
    F2 = DM(RXG)                # word 27: a linear factor in front of everything
    F0 = F0 * F2
    F1 = F1 * F2
    R4 = DM(HZERO)              # hold: the input is zero and the fade variable -1.0 [I 12b09c, 12b209]
    COMP(R4, R13)
    IF NE JUMP s_hz
    F4 = DM(FADE)               # after the hold: zero while the variable is < 0, then the linear fade-in [I 12b0ce..12b0ed]
    F5 = 1.0
    COMP(F4, F5)
    IF GE JUMP s_fd
    F6 = DM(FSTEP)
    F4 = F4 + F6
    F4 = MIN(F4, F5)
    DM(FADE) = F4
    COMP(F4, F13)
    IF LT JUMP s_hz0
    F0 = F0 * F4
    F1 = F1 * F4
    JUMP s_fd
s_hz:
    F4 = -1.0
    DM(FADE) = F4
s_hz0:
    F0 = PASS F13
    F1 = PASS F13
s_fd:
    CALL rxf_pre                # noise blanker (src/rxfeat.inc)
    R4 = DM(DEMOD)
    R5 = 3
    COMP(R4, R5)
    IF NE JUMP s_run
    F2 = F0 * F0                # muted: the meter still reads the IF power
    F3 = F1 * F1
    F2 = F2 + F3
    CALL pavg_upd
    F0 = PASS F13               # R13 = 0 = +0.0
    JUMP s_mix
s_run:
    R4 = DM(COEFP)              # another filter class: the states of the old one would ring through the new coefficients
    R5 = DM(LASTC)              # (found by the command fuzz: 10 ms at full scale after a class change under signal);
    COMP(R4, R5)                # start the new filter from rest, as ICOM clears its filter state on a shape change
    IF EQ JUMP s_run1           # [I 126487..1264a0 -> 12879b]
    DM(LASTC) = R4
    I4 = BQS_I
    LCNTR = 8, DO s_clr UNTIL LCE
    DM(I4, M1) = R13
s_clr:
    DM(I4, M1) = R13
s_run1:
    R10 = DM(PH1)               # z = x * exp(-j ph1)
    CALL nco
    R9 = DM(ST1)
    R10 = R10 + R9
    DM(PH1) = R10
    F2 = F0 * F11
    F3 = F1 * F12
    F2 = F2 + F3                # zr = xi cos + xq sin
    F3 = F1 * F11
    F4 = F0 * F12
    F3 = F3 - F4                # zi = xq cos - xi sin
    DM(ZI) = F3
    F0 = PASS F2
    I1 = DM(COEFP)
    I2 = BQS_I
    CALL bq4                    # low pass of zr
    DM(UR) = F0
    F0 = DM(ZI)
    I1 = DM(COEFP)
    I2 = BQS_Q
    CALL bq4                    # and of zi
    F1 = PASS F0                # ui
    F0 = DM(UR)                 # ur
    F2 = F0 * F0                # in-band power |u|^2 for the S-meter
    F3 = F1 * F1
    F2 = F2 + F3
    CALL rxf_upw                # AGC detector input |u|^2; F2 = the meter's power (compensated for the automatic attenuator)
    CALL pavg_upd
    R4 = DM(DEMOD)
    COMP(R4, R13)
    IF NE JUMP s_am
    R10 = DM(PH2)               # SSB / CW: y = Re(u exp(j ph2)) = ur cos - ui sin
    CALL nco
    R9 = DM(ST2)
    R10 = R10 + R9
    DM(PH2) = R10
    F2 = F0 * F11
    F3 = F1 * F12
    F0 = F2 - F3
    F1 = ABS F0                 # AGC detector input: |y|
    JUMP s_agc
s_am:
    R5 = 1
    COMP(R4, R5)
    IF NE JUMP s_fm
    F2 = F0 * F0                # AM: |u| = m * rsqrt(m), m = ur^2 + ui^2; then the DC removed
    F3 = F1 * F1
    F2 = F2 + F3
    F3 = 1.0e-30
    F2 = F2 + F3
    F4 = RSQRTS F2              # seed, then r = r (1.5 - 0.5 m r^2) twice
    F7 = 0.5
    F8 = 1.5
    F5 = F4 * F4
    F5 = F5 * F2
    F5 = F5 * F7
    F5 = F8 - F5
    F4 = F4 * F5
    F5 = F4 * F4
    F5 = F5 * F2
    F5 = F5 * F7
    F5 = F8 - F5
    F4 = F4 * F5
    F0 = F2 * F4                # |u|
    F3 = DM(DCAVG)
    F2 = F0 - F3
    F4 = 0.0009765625
    F2 = F2 * F4
    F3 = F3 + F2
    DM(DCAVG) = F3
    F0 = F0 - F3
    F1 = PASS F3                # AGC detector input: the carrier (mean of |u|)
    JUMP s_agc
s_fm:                           # FM: dphi = atan2(y, x) of z z'*, ' = the previous sample (25S, 20261217v11)
    # (25S) atan2 instead of asin(y / |z|^2): the old s divided by the CURRENT power only, so s = (|z'| / |z|) sin(dphi) grew without
    # bound when |z| dipped (noise, fading, multipath) and the cubic asin series turned it into spikes of thousands; past the limiter
    # every one was a full-scale click whatever the volume - radio 20261217v10 on noise: 8179 clipped USB AF samples in 8 s, the
    # energy at 46..62 Hz (owner: "FM farts, even at volume 1"; a clean carrier was quiet). atan2 is bounded (|dphi| <= pi) and needs
    # no amplitude at all: t = min / max of |x|, |y|, atan(t) by a 9th-order odd polynomial (error 1.2e-5 rad), then the octant.
    F2 = DM(FMPI)
    F3 = DM(FMPQ)
    DM(FMPI) = F0
    DM(FMPQ) = F1
    F4 = F2 * F1
    F5 = F3 * F0
    F4 = F4 - F5                # y = Im(z z'*)
    F5 = F2 * F0
    F6 = F3 * F1
    F5 = F5 + F6                # x = Re(z z'*)
    # the noise detector's input stays the old asin(y / |z|^2) x 0.4584, computed in the same order as before 25S: ICOM's noise value
    # (rxf_noise: HP-filtered samples above 0.35) is calibrated on its spikes - pure noise reads >= 80 (FIL1) - and the noise byte, the
    # FM squelch and the gate tests stay bit for bit; only the AUDIO takes the bounded atan2 below
    F2 = F0 * F0
    F3 = F1 * F1
    F2 = F2 + F3
    F3 = 1.0e-30
    F2 = F2 + F3
    F6 = RECIPS F2              # seed, then r = r (2 - d r) twice
    F8 = 2.0
    F7 = F2 * F6
    F7 = F8 - F7
    F6 = F6 * F7
    F7 = F2 * F6
    F7 = F8 - F7
    F6 = F6 * F7
    F2 = F4 * F6                # s
    F3 = F2 * F2
    F7 = 0.075
    F7 = F7 * F3
    F8 = 0.1666667
    F7 = F7 + F8
    F7 = F7 * F3
    F8 = 1.0
    F7 = F7 + F8
    F2 = F2 * F7
    F8 = 0.4584
    F2 = F2 * F8
    DM(FMD) = F2
    F6 = ABS F4
    F7 = ABS F5
    F2 = MIN(F6, F7)
    F3 = MAX(F6, F7)
    F8 = 1.0e-30
    F3 = F3 + F8
    F8 = RECIPS F3              # seed, then r = r (2 - d r) twice
    F0 = 2.0
    F1 = F3 * F8
    F1 = F0 - F1
    F8 = F8 * F1
    F1 = F3 * F8
    F1 = F0 - F1
    F8 = F8 * F1
    F2 = F2 * F8                # t = min / max, 0..1
    F3 = F2 * F2
    F1 = 0.0208351
    F1 = F1 * F3
    F8 = -0.0851330
    F1 = F1 + F8
    F1 = F1 * F3
    F8 = 0.1801410
    F1 = F1 + F8
    F1 = F1 * F3
    F8 = -0.3302995
    F1 = F1 + F8
    F1 = F1 * F3
    F8 = 0.9998660
    F1 = F1 + F8
    F1 = F1 * F2                # atan(t)
    COMP(F6, F7)
    IF LE JUMP s_fa1
    F8 = 1.5707963
    F1 = F8 - F1                # |y| > |x|: pi / 2 - atan(|x| / |y|)
s_fa1:
    COMP(F5, F13)
    IF GE JUMP s_fa2
    F8 = 3.1415927
    F1 = F8 - F1                # x < 0: the left half plane
s_fa2:
    COMP(F4, F13)
    IF GE JUMP s_fa3
    F1 = -F1
s_fa3:
    F4 = 0.4584                 # 5 kHz deviation = 0.30 (0.30 / (2 pi 5000 / 48000)) into rxf_fm (its contract)
    F0 = F1 * F4
    CALL tone_rx                # class-A word (|instantaneous frequency| / 10 Hz) and tone hook (src/tone.inc)
    R4 = DM(X_NOISE)            # (25S) the noise detector on the old value (above), then the de-emphasis on the atan2 audio
    COMP(R4, R13)
    IF EQ JUMP s_fn
    F1 = PASS F0                # (xf_hp keeps F1..F4)
    F0 = DM(FMD)
    CALL xf_hp
    F0 = PASS F1
s_fn:
    CALL xm_de                  # de-emphasis (src/rxfeat.inc rxf_fm's second half)
    # (25S) 300 Hz high-pass, 2nd-order Butterworth (DF2T), after the de-emphasis: below the voice band (CTCSS, the de-emphasis' +13 dB
    # at DC on noise bursts = the "farting"); FM / DV audio only. b0 = b2 = 0.97261, b1 = -1.94523, a1 = -1.94448, a2 = 0.94598
    F5 = DM(FMHP1)
    F4 = 9.726138985e-01
    F6 = F4 * F0
    F6 = F6 + F5                # y = b0 x + s1
    F5 = -1.945227797e+00
    F5 = F5 * F0
    F7 = DM(FMHP2)
    F5 = F5 + F7
    F7 = -1.944477658e+00
    F7 = F7 * F6
    F5 = F5 - F7                # s1 = b1 x - a1 y + s2
    DM(FMHP1) = F5
    F5 = F4 * F0
    F7 = 9.459779362e-01
    F7 = F7 * F6
    F5 = F5 - F7                # s2 = b2 x - a2 y
    DM(FMHP2) = F5
    F0 = PASS F6
    F4 = 1.6666667              # FM: 0.50 in front of the speaker mixer, ICOM's receiver audio level [G: ICOM's FM level was not read]
    F0 = F0 * F4
    JUMP s_af
s_agc:                          # F0 = signal, F1 = detector input
    CALL rxf_agc                # AGC, ICOM's loop A (src/rxfeat.inc): 0.50 at the knee for SSB / CW and for the AM carrier (audio 0.50 x m)
s_af:
    CALL rxf_af                 # notches, noise reduction (src/rxfeat.inc)
s_mix:                          # F0 = audio in front of ICOM's speaker mixer: receiver (ICOM level 0.50), or the transmit monitor
    DM(BTRX) = F0               # (25O) the same audio for the Bluetooth output (word-52 mixer, board.inc bt_out)
    R4 = DM(UIF_MODE)
    COMP(R4, R13)
    IF EQ JUMP s_usb_af
    DM(UIF_AF) = F0
    CALL uif_sample
    CALL usb_out                # (19) DAX_DET2 slot 1 (USB AF): F0 x word 01 bit 14 x law of word 51; keeps F0
    F0 = DM(UIF_AF)
    JUMP s_usb_done
s_usb_af:
    CALL usb_out
s_usb_done:
    R4 = DM(TXF)
    COMP(R4, R13)
    IF NE JUMP s_tone           # monitor: no gate ramp (the ramp stays 0 during the transmission)
    R4 = DM(REQ + 0x18)         # (23W) receive equalizer (7E 09): the speaker / phones audio only - AFTER the USB AF tap (digi decoders,
    COMP(R4, R13)               #   WSJT and the IQ stream stay flat), not the transmit monitor; off / all 0 dB = not run at all (bit exact)
    IF EQ JUMP s_neq
    I1 = REQ
    I2 = REQ + 0x10
    CALL bq3
s_neq:
    CALL tn_gate                # (PMR) F5 = DM(MUTET), 0.0 while the tone squelch (7E 0B, src/tone.inc) holds the gate. AF gate [I 128ff9]: +1/120 per block (10 ms) up to 1, -1/60 per block (5 ms) down to -0.5; 0 while <= 0
    F6 = DM(MUTEG)
    COMP(F5, F13)
    IF EQ JUMP s_gdn
    F7 = 0.0020833333
    F6 = F6 + F7
    F7 = 1.0
    F6 = MIN(F6, F7)
    JUMP s_gst
s_gdn:
    F7 = 0.0041666667
    F6 = F6 - F7
    F7 = -0.5
    F6 = MAX(F6, F7)
s_gst:
    DM(MUTEG) = F6
    F6 = MAX(F6, F13)
    F0 = F0 * F6
s_tone:                         # tone vector = beep + side tone, added when word 01 bit 12 is set; never gated, held or muted [I 1292b1]
    R4 = DM(BON)
    COMP(R4, R13)
    IF EQ JUMP s_nob
    F2 = DM(BTM)                # click timer from -1.0: above 0 the fade-out starts by itself [I 12fb73..12fb8e]
    F3 = DM(BTINC)
    F2 = F2 + F3
    DM(BTM) = F2
    COMP(F2, F13)
    IF LE JUMP s_bt1
    F3 = 0.0166666667           # 0.1 per sample of the generator at 8 kHz = 1.25 ms [I 12fb0f]
    DM(BEST) = F3
s_bt1:
    F5 = DM(BENV)
    F4 = DM(BEST)
    F5 = F5 - F4
    COMP(F5, F13)
    IF GT JUMP s_bt2
    DM(BON) = R13               # faded out: the oscillator is cleared [I 12fbc5..12fbd3]
    DM(BENV) = R13
    DM(BEST) = R13
    CALL cl0_beep_off
    JUMP s_nob
s_bt2:
    DM(BENV) = F5
    R10 = DM(BPH)
    R9 = DM(BST)
    R10 = R10 + R9
    DM(BPH) = R10
    CALL nco                    # F12 = sin
    F4 = F12 * F5               # (25O) the oscillator sample before any level: the word-52 mixer takes it with its own level (bt_out)
    DM(BEEPR) = F4
    F4 = DM(BAMP)
    F4 = F4 * F5
    F1 = F12 * F4
    JUMP s_bt3
s_nob:
    F1 = PASS F13
s_bt3:
    F2 = DM(TONE_ST)
    F1 = F1 + F2
    R4 = DM(TSW)
    COMP(R4, R13)
    IF NE F0 = F0 + F1
    R4 = DM(BTIDLE)             # (25O) DAX_DET2 slot 0 (Bluetooth AF) for the next frame: word 01 bits 21 / 22, word 52; keeps F0. Idle (the
    COMP(R4, R13)               #   stock bits, slot 0 = 0): 3 instructions
    IF EQ CALL bt_ap            # (27A) bt_out, behind the CPU audio paths while any of them is on (src/apath.inc: BTIDLE is held 0 then;
                                #   no instruction more a frame while they are off)
    F1 = DM(FIXF)               # fixed factor, then level law B of word 50 byte 0, smoothed per sample [I 12fa2d: 0.99 / 0.01]
    F0 = F0 * F1
    F2 = DM(VOL)
    F3 = DM(GL)
    F2 = F2 - F3
    F4 = 0.01
    F2 = F2 * F4
    F3 = F3 + F2
    DM(GL) = F3
    F0 = F0 * F3
    F4 = DM(LIM)                # limiter [I 129067], then the second hard limit [I 1245b6, 12567f]
    F0 = CLIP F0 BY F4
    F4 = 0.999
    F0 = CLIP F0 BY F4
    F4 = 0.99                   # the output conversion: x 0.99 x 2^31 [I 125973..1259ea]
    F0 = F0 * F4
    CALL tx_avox                # anti-VOX detector on the speaker sample (src/tx.inc; returns at once unless TX_ENABLE)
    R8 = 31
    R0 = FIX F0 BY R8
    # (15) a write into a FULL transmit buffer holds the core until the SPORT shifts ([D] HWR 11-44 "core processor hang"): if
    # SPORT2 B is not clocked (or slower), the polled main loop - and with it the link - would stop for good. 14A on the radio:
    # start-up complete (HSK1 low), then 020000A0 never taken. Now the buffer status is read first; a full buffer drops the
    # sample (counted in SPK_DROP), the core never waits.
    # (20) and a full buffer no longer loses the sample: L and R go into a queue (SPK_Q; 25K: a 16-word ring) that spk_flush empties into
    # the buffer whenever it has room (here and from the main loop); only a full queue drops (SPK_DROP). A frame that took longer
    # than 20.8 us (a recalc) followed by two frames back to back had dropped a sample since 15.
    R1 = DM(SPK_N)              # the usual case first: queue empty and room in the buffer -> straight in
    COMP(R1, R13)
    IF NE JUMP spk_qd
    R1 = DM(SPCTL2)
    R2 = 0x18000000             # DXS_B: 11 = full
    R1 = R1 AND R2
    COMP(R1, R2)
    IF EQ JUMP spk_q0
    DM(TXSP2B) = R0
    R1 = DM(SPCTL2)
    R1 = R1 AND R2
    COMP(R1, R2)
    IF EQ JUMP spk_r1
    DM(TXSP2B) = R13
    JUMP spk_ok
spk_r1:                         # L went out, R waits in the queue
    DM(SPK_H) = R13
    DM(SPK_Q) = R13
    R1 = 1
    DM(SPK_N) = R1
    JUMP spk_ok
spk_q0:
    R1 = 0
spk_qd:                         # (25K) the 16-word ring (board.inc spk_flush): L at (SPK_H + SPK_N) & 15, R after it
    R2 = 14
    COMP(R1, R2)
    IF GT JUMP spk_full
    R2 = DM(SPK_H)
    R1 = R1 + R2
    R2 = 15
    R1 = R1 AND R2
    I4 = R1
    MODIFY(I4, SPK_Q)
    NOP
    NOP
    DM(0, I4) = R0              # L: the speaker (Icom's program uses L too)
    R1 = R1 + 1
    R1 = R1 AND R2
    I4 = R1
    MODIFY(I4, SPK_Q)
    NOP
    NOP
    DM(0, I4) = R13             # R
    R1 = DM(SPK_N)
    R2 = 2
    R1 = R1 + R2
    DM(SPK_N) = R1
    CALL spk_flush              # (25K) and into the buffer at once, as tq_put2 does for A (FS_BOTH: an empty B stops DFX_TXIF too)
    JUMP spk_ok
spk_full:
    R1 = DM(SPK_DROP)
    R1 = R1 + 1
    DM(SPK_DROP) = R1
spk_ok:
    R4 = DM(TXF)                # transmitting: no S-meter word (tx.inc writes the status word)
    COMP(R4, R13)
    IF NE RTS
    R4 = DM(SMCNT)              # S-meter every 480 samples (10 ms)
    R4 = R4 + 1
    DM(SMCNT) = R4
    R5 = 480
    COMP(R4, R5)
    IF LT RTS
    DM(SMCNT) = R13
    F2 = DM(PAVG)               # field = 575.44 + 15.6054 log2(P) = 103.68 steps per decade of amplitude = 5.184 per dB [I 124ca4..124ce8,
                                # 124cca: field = 691.2 x sum of the loop state, gain squared]; S9 = 253 at -62.2 dBFS [G: our absolute anchor]
    F3 = 1.0e-20
    F2 = F2 + F3
    R4 = LOGB F2
    R5 = MANT F2                # 1.31 unsigned: 1.0 .. 2.0
    R5 = LSHIFT R5 BY -1
    R6 = -30
    F5 = FLOAT R5 BY R6
    F6 = 1.0
    F5 = F5 - F6                # m = 0 .. 1
    F6 = F6 - F5
    F6 = F6 * F5
    F7 = 0.3466
    F6 = F6 * F7
    F5 = F5 + F6                # log2(1 + m) to 0.0075
    F4 = FLOAT R4
    F4 = F4 + F5
    F6 = 15.6054
    F4 = F4 * F6
    F6 = 575.4448
    F4 = F4 + F6
    R4 = FIX F4                 # unclamped
    R6 = 0                      # FM / DV: a noise-sample word (bits 27..26 = 2) for the CPU's noise
    CALL rxf_nz                 # squelch: byte 0 = noise 81 (no signal) .. 0 (quieted), byte 1 = sample
    COMP(R7, R13)               # sequence, 5 per 10 ms (500/s, as Icom's program); R7 != 0: this mode has them
    IF EQ JUMP sm_c             # (FM; AM with 7E 03 bit 2: src/rxfeat.inc)
    CALL rxf_noise              # R4 = field -> R6 = noise byte (src/rxfeat.inc)
sm_c:
    R5 = DM(DEMOD)
    R7 = 4
    COMP(R5, R7)
    IF NE JUMP sm_nw
    CALL wfm_field              # WFM: ICOM's law from the FPGA level number, bit 7 included (src/wfm.inc)
    R7 = DM(CMDTAB)
    R8 = 1
    JUMP sm_n7
sm_nw:
    R7 = DM(CMDTAB)             # word 00
    R8 = 1
    R5 = LSHIFT R7 BY -7        # bit 7: field minus 10, floor 0 [I 1249fa..124a09]
    R5 = R5 AND R8
    COMP(R5, R13)
    IF EQ JUMP sm_n7
    R5 = 10
    R4 = R4 - R5
sm_n7:
    R4 = MAX(R4, R13)
    R5 = 1023
    R4 = MIN(R4, R5)
    R5 = LSHIFT R7 BY -8        # bit 8 = 0: AGC off, the field is forced to 0 [I 124d35..124d55]
    R5 = R5 AND R8
    COMP(R5, R13)
    IF NE JUMP sm_n8
    R4 = PASS R13
sm_n8:
    R7 = DM(HZERO)              # held (word 01 bit 0, unless word 00 bit 7): level 0, noise 0, sequence stands still
    COMP(R7, R13)
    IF EQ JUMP sm_n
    R4 = PASS R13
    R6 = PASS R13
sm_n:
    CALL rxf_nz
    COMP(R7, R13)
    IF EQ JUMP sm_w
    R7 = DM(SMSEQ)
    R5 = DM(HZERO)
    COMP(R5, R13)
    IF NE JUMP sm_q
    R8 = 5
    R7 = R7 + R8
    R8 = 255
    R7 = R7 AND R8
    DM(SMSEQ) = R7
sm_q:
    R7 = LSHIFT R7 BY 8
    R6 = R6 OR R7
sm_w:
    R4 = LSHIFT R4 BY 16
    R5 = 0x10000000
    R4 = R4 OR R5
    R4 = R4 OR R6
    R5 = DM(MCLS)               # bits 27..26: the mode class of word 22 in every mode [I 126683..126910, ICOM_FINDINGS 10.2]
    R4 = R4 OR R5
    CALL wfm_ovf                # R5 = 0x80000000 while ICOM's overload latch is set (class 9; src/wfm.inc), else 0
    R4 = R4 OR R5
    DM(LK_STATUS) = R4          # class 1: S-meter (the CPU reads it with its next request)
    RTS

cl0_beep_on:                    # class-0 word bit 6 = beep running [I 12a5b3]; only this bit is ours (Link status API of src/board.inc)
    R4 = DM(LK_CL0)
    R5 = 0x40
    R4 = R4 OR R5
    DM(LK_CL0) = R4
    RTS
cl0_beep_off:
    R4 = DM(LK_CL0)
    R5 = 0xFFFFFFBF
    R4 = R4 AND R5
    DM(LK_CL0) = R4
    RTS

pavg_upd:                       # PAVG += (F2 - PAVG) / 256; F2 = instantaneous power; clobbers F2 F3 F4
    F3 = DM(PAVG)
    F2 = F2 - F3
    F4 = 0.00390625
    F2 = F2 * F4
    F3 = F3 + F2
    DM(PAVG) = F3
    RTS

nco:                            # R10 = phase -> F11 = cos, F12 = sin (top 8 bits index COSTAB);
    R9 = LSHIFT R10 BY -24      # uses R9, I4 (Fn and Rn are the same register: keep the index
    I4 = R9                     # out of R11 / R12, which receive the table values)
    MODIFY(I4, COSTAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F11 = DM(0, I4)
    MODIFY(I4, -(COSTAB))
    R12 = 64
    R9 = R9 - R12               # sin x = cos(x - pi/2)
    R12 = 255
    R9 = R9 AND R12
    I4 = R9
    MODIFY(I4, COSTAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F12 = DM(0, I4)
    MODIFY(I4, -(COSTAB))
    RTS

bq4:                            # F0 through 4 biquads (DF II transposed): I1 -> b0 b1 b2 a1 a2,
    LCNTR = 4, DO bqe UNTIL LCE #   I2 -> s1 s2 per section; M1 = 1
    F4 = DM(I1, M1)
    F5 = F4 * F0
    F6 = DM(0, I2)
    F7 = F5 + F6                # y = b0 x + s1
    F4 = DM(I1, M1)
    F5 = F4 * F0
    F6 = DM(1, I2)
    F5 = F5 + F6                # b1 x + s2
    F4 = DM(I1, M1)
    F8 = F4 * F0                # b2 x
    F4 = DM(I1, M1)
    F9 = F4 * F7
    F5 = F5 - F9                # s1 = b1 x + s2 - a1 y
    DM(0, I2) = F5
    F4 = DM(I1, M1)
    F9 = F4 * F7
    F8 = F8 - F9                # s2 = b2 x - a2 y
    DM(1, I2) = F8
    F0 = PASS F7
bqe:
    MODIFY(I2, 2)
    RTS

bq3:                            # (23W) F0 through 3 biquads, the bq4 form and arithmetic (I1 -> b0 b1 b2 a1 a2, I2 -> s1 s2; M1 = 1) with
    M4 = -1                     # parallel moves (11 instructions a section instead of 17): the equalizers. Uses F4..F9, M4
    LCNTR = 3, DO bqe3 UNTIL LCE
    F4 = DM(I1, M1)                         # b0
    F5 = F4 * F0, F6 = DM(I2, M1)           # b0 x; s1 (I2 -> s2)
    F7 = F5 + F6, F4 = DM(I1, M1)           # y = b0 x + s1; b1
    F5 = F4 * F0, F6 = DM(I2, M4)           # b1 x; s2 (I2 -> s1)
    F5 = F5 + F6, F4 = DM(I1, M1)           # b1 x + s2; b2
    F8 = F4 * F0, F4 = DM(I1, M1)           # b2 x; a1
    F9 = F4 * F7, F4 = DM(I1, M1)           # a1 y; a2
    F5 = F5 - F9                            # s1 = b1 x + s2 - a1 y
    F9 = F4 * F7, DM(I2, M1) = F5           # a2 y; s1 stored (I2 -> s2)
    F8 = F8 - F9                            # s2 = b2 x - a2 y
bqe3:
    F0 = PASS F7, DM(I2, M1) = F8           # the next section's input; s2 stored (I2 -> the next s1)
    RTS

# ---- command words -------------------------------------------------------------------------------
# MODETAB[RX mode code]: demodulator in bits 3..0 (0 SSB, 1 AM, 2 FM, 3 muted), SSB kind in bits 7..4
# (0 USB, 1 LSB, 2 CW, 3 CW-R). Codes of main/diag/m_ifdsp.c: LSB 01, USB 00, CW 02, CW-R 03, RTTY 04 (lower side
# band like LSB), RTTY-R 05 (like USB), AM 0A, FM 0C (FIL1) / 0B (FIL2, FIL3), WFM 0F, DV 10.
# ICOM's receive set-ups [I jump table DM b2cb2, ICOM_FINDINGS 1]: 06..09, 0D, 0E and every code >= 19 are the USB set-up [I 126593]
# (not muted; 0D is NOT FM on receive), 11, 12, 13 the AM class [I 1269b3], 14..18 the FM class [I 126abe]. 0F stays muted (package wfm).
# MCLSTAB[code]: bits 27..26 of the class-1 status word, already shifted: 00 SSB / CW, 01 RTTY (04, 05), 10 AM / FM / DV (0A, 0B, 0C, 10,
# 11..18), 11 WFM (0F). Codes >= 19: 00.
.equ MODETAB, 0xB2C00
.data MODETAB
.word 0x00, 0x10, 0x20, 0x30, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 1, 2, 2, 0x00, 0x00
.word 4
.word 2, 1, 1, 1, 2, 2, 2, 2, 2
.equ MCLSTAB, 0xB2C20
.data MCLSTAB
.word 0, 0, 0, 0, 0x04000000, 0x04000000, 0, 0, 0, 0, 0x08000000, 0x08000000, 0x08000000, 0, 0
.word 0x0C000000
.word 0x08000000, 0x08000000, 0x08000000, 0x08000000, 0x08000000, 0x08000000, 0x08000000, 0x08000000, 0x08000000

app_cmd:                        # R3 = command word, R6 = opcode; keep R0, R2, R13
    CALL ext_cmd
    CALL tx_cmd
    CALL rxf_cmd
    CALL iq_cmd
    CALL uif_cmd
    CALL conv_cmd
    CALL wfm_cmd
    CALL sc_cmd                 # (21) 6C rr ss aa: panorama (src/scope.inc)
    R4 = 0x00
    COMP(R6, R4)
    IF EQ JUMP c_00
    R4 = 0x01
    COMP(R6, R4)
    IF EQ JUMP c_gate
    R4 = 0x02
    COMP(R6, R4)
    IF EQ JUMP c_02
    R4 = 0x11
    COMP(R6, R4)
    IF EQ JUMP recalc
    R4 = 0x20
    COMP(R6, R4)
    IF EQ JUMP c_f20
    R4 = 0x21
    COMP(R6, R4)
    IF EQ JUMP c_f21
    R4 = 0x22
    COMP(R6, R4)
    IF EQ JUMP c_22
    R4 = 0x23
    COMP(R6, R4)
    IF EQ JUMP c_rf
    R4 = 0x27
    COMP(R6, R4)
    IF EQ JUMP c_rxg
    R4 = 0x44
    COMP(R6, R4)
    IF EQ JUMP c_beep
    R4 = 0x50
    COMP(R6, R4)
    IF EQ JUMP c_af
    R4 = 0x52
    COMP(R6, R4)
    IF EQ JUMP c_52
    RTS                         # 51 (USB AF: board.inc usb_out reads CMDTAB), 43, 24, 25 ...: stored in CMDTAB only

ext_cmd:                        # our extension word 7E 00 .. ..: version / capability query
    R4 = 0x7E
    COMP(R6, R4)
    IF NE RTS
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    R5 = 4
    COMP(R4, R5)
    IF EQ JUMP ext_st
    COMP(R4, R13)
    IF NE JUMP wd_cmd           # sub-functions 57 / 58: the wide IQ routes (src/wide.inc), 0B: the receive tone squelch (wd_cmd goes on to tn_cmd, src/tone.inc), R4 = the sub-function; others: nothing
    R4 = 0xFE4F0000 | (EXT_VERSION << 8) | 1 | (TX_ENABLE << 1) | (IQ_CAP << 2) | (CONV_ENABLE << 3) | ((C_RECALC & 1) << 4) | 0x20 | ((1 - CONV_ENABLE) << 6) | 0x80 | (TX_ENABLE << 15)
    DM(LK_IDWORD) = R4          # answered like an identity reply: ready at the third frame, HSK0 high
    R4 = 3
    DM(LK_IDCNT) = R4
    RTS
ext_st:                         # 7E 04 xx xx: start-up / converter status, class-F style reply FE 43 hh cc ('C'):
                                # hh = LK_H1ST (0 HSK1 not armed, 1 waiting, 2 raised normally, 3 raised by the timeout);
                                # cc bits 2..0 CV_ERR, 3 CV_INITD, 4 CONV_ENABLE, 5 CV_RXL, 6 frame clock seen (25G: P18_NW > 2 words).
                                # Read only; keeps R0, R2, R3, R6
    R4 = DM(LK_H1ST)
    R7 = 0xFF
    R4 = R4 AND R7
    R4 = LSHIFT R4 BY 8
    R5 = DM(CV_ERR)
    R7 = 7
    R5 = R5 AND R7
    R4 = R4 OR R5
    R7 = 1
    R5 = DM(CV_INITD)
    R5 = R5 AND R7
    R5 = LSHIFT R5 BY 3
    R4 = R4 OR R5
    R5 = DM(CV_RXL)
    R5 = R5 AND R7
    R5 = LSHIFT R5 BY 5
    R4 = R4 OR R5
    R5 = DM(P18_NW)             # (25G) frame clock seen = more SPORT4 A words than the 2 a stopped SPORT still holds from the boot (LK_TMRALIVE
    R7 = 2                      # is set by those 2 too: cosim hsk1 "no frame clock", the main loop took them before the first query)
    COMP(R5, R7)
    IF LE JUMP ext_st1
    R5 = 0x40
    R4 = R4 OR R5
ext_st1:
    R5 = 0xFE430000 | (CONV_ENABLE << 4)
    R4 = R4 OR R5
    DM(LK_IDWORD) = R4
    R4 = 3
    DM(LK_IDCNT) = R4
    RTS

c_00:                           # 00: bit 22 = receive on [I 12aeb0], bit 7 = unmute step 1.0 instead of 1/480 and hold ineffective [I 1263ba..1263c5]
    R4 = LSHIFT R3 BY -22
    R5 = 1
    R4 = R4 AND R5
    DM(RXON) = R4
    R4 = LSHIFT R3 BY -7        # (Fn and Rn are the same register: the flag goes to R7, the step to F8)
    R7 = R4 AND R5
    COMP(R7, R13)
    F8 = 0.0020833333           # 10 ms [I 1263c0: 0x3b088889]
    IF EQ JUMP c_00a
    F8 = 1.0
c_00a:
    DM(FSTEP) = F8
    JUMP upd_hz

upd_hz:                         # HZERO = hold (word 01 bit 0) and not word 00 bit 7 [I 12b09c..12b0ab]; word 00 is in CMDTAB already
    R4 = DM(HOLD)
    R5 = DM(CMDTAB)
    R5 = LSHIFT R5 BY -7
    R7 = 1
    R5 = R5 AND R7
    R4 = R4 AND R7
    COMP(R5, R13)
    IF NE R4 = PASS R13
    DM(HZERO) = R4
    RTS

c_gate:                         # 01: bit 11 = AF gate open (squelch), bit 12 = tones to the speaker, bit 0 = receiver hold
    DM(BTIDLE) = R13            # (25O) bits 21 / 22 may have changed: bt_out runs again
    R4 = 1
    R5 = R3 AND R4
    DM(HOLD) = R5
    R7 = PASS R13               # gate target 0.0 [I 1292a5: the gate is bit 11 only; hold does not act on it]
    R4 = 0x800
    R4 = R3 AND R4
    COMP(R4, R13)
    IF EQ JUMP c_g0
    F7 = 1.0
c_g0:
    DM(MUTET) = R7
    R4 = LSHIFT R3 BY -12       # bit 12: the tone vector into the speaker [I 1292b1]
    R5 = 1
    R4 = R4 AND R5
    DM(TSW) = R4
    JUMP upd_hz

c_02:                           # 02: bits 9..8 = 1 (speaker route 1): fixed factor 3.0 and limiter 0.7026, else 4.11 and 0.9615
    R4 = LSHIFT R3 BY -8        #   [I 129291..12929f, 129078..129086]
    R5 = 3
    R4 = R4 AND R5
    R5 = 1
    COMP(R4, R5)
    F4 = 4.11                   # (the loads do not touch the flags)
    F5 = 0.9615
    IF NE JUMP c_02a
    F4 = 3.0
    F5 = 0.7026
c_02a:
    DM(FIXF) = F4
    DM(LIM) = F5
    RTS

c_22:                           # 22: bits 15..8 = RX mode: status class bits 27..26 from the table, then the demodulator / window
    R4 = LSHIFT R3 BY -8
    R5 = 0xFF
    R4 = R4 AND R5
    R5 = 0x19
    R7 = PASS R13               # codes >= 19: the USB set-up, class 00
    COMP(R4, R5)
    IF GE JUMP c_22a
    I4 = R4
    MODIFY(I4, MCLSTAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R7 = DM(0, I4)
    MODIFY(I4, -(MCLSTAB))
c_22a:
    DM(MCLS) = R7
    JUMP recalc

c_rxg:                          # 27 00 gg 00: a linear factor, 4A = 1.0 (HF default); 00 = deaf
    R4 = LSHIFT R3 BY -8
    R5 = 0xFF
    R4 = R4 AND R5
    F4 = FLOAT R4
    F5 = 0.0135135135
    F4 = F4 * F5
    DM(RXG) = F4
    RTS

c_rf:                           # 23 00 rr ii: RF gain = ICOM's step attenuator, AGC index: all in src/rxfeat.inc (xc_23, via rxf_cmd)
    RTS

c_af:                           # 50 bb ss aa: aa = AF level, law B [I 12fd3f] (LAWB), bb = beep level = byte / 255 x 2.1 [I 12a49a, 12a595]
    R4 = 0xFF
    R4 = R3 AND R4
    I4 = R4
    MODIFY(I4, LAWB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F4 = DM(0, I4)
    MODIFY(I4, -(LAWB))
    DM(VOL) = F4
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    F4 = FLOAT R4
    F5 = 0.003921569
    F4 = F4 * F5
    DM(BLEV) = F4
    F5 = 2.1
    F4 = F4 * F5
    DM(BAMP) = F4
    RTS

c_52:                           # (25O) 52 bb ss aa: the Bluetooth output (DAX_DET2 slot 0, word-52 mixer [I 12933c, 12a7f0..]): aa = level, law B as
    R4 = 0xFF                   #   word 50 (LAWB); bb = beep level byte / 255 x 2.1; ss = side-tone level (tx.inc st_calc -> STLEVB)
    R4 = R3 AND R4
    I4 = R4
    MODIFY(I4, LAWB)
    NOP
    NOP
    F4 = DM(0, I4)
    MODIFY(I4, -(LAWB))
    DM(BVOL) = F4
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    F4 = FLOAT R4
    F5 = 0.003921569
    F4 = F4 * F5
    F5 = 2.1
    F4 = F4 * F5
    DM(BTBAMP) = F4
    RTS

c_beep:                         # 44 tt cc 00 [I 126dd7]: tt = pitch x 10 Hz; tt = 0 starts the fade-out (1.25 ms, [I 12fb0f]); cc != 0: the
    R4 = LSHIFT R3 BY -16       #   fade-out starts by itself after 2 ms = a click [I 126ddc, 12fb0b, 12fb7e]
    R5 = 0xFF
    R4 = R4 AND R5              # tt
    R6 = LSHIFT R3 BY -8
    R6 = R6 AND R5              # cc
    COMP(R6, R13)
    F7 = 0.0104166667           # timer step 0.0625 per 8 kHz sample = 1 / 96 of the 2 ms
    IF EQ F7 = PASS F13
    DM(BTINC) = F7
    F7 = -1.0
    DM(BTM) = F7
    COMP(R4, R13)
    IF EQ JUMP c_bf
    F4 = FLOAT R4
    F5 = 894784.853             # 10 Hz in phase units
    F4 = F4 * F5
    R4 = FIX F4
    DM(BST) = R4
    F5 = 1.0                    # the envelope is full at once [I 12fb1f]
    DM(BENV) = F5
    DM(BEST) = R13
    R4 = 1
    DM(BON) = R4
    JUMP cl0_beep_on            # class-0 bit 6 = running
c_bf:
    R4 = DM(BON)
    COMP(R4, R13)
    IF EQ RTS                   # nothing sounds
    F4 = 0.0166666667
    DM(BEST) = F4
    RTS

c_f20:                          # 20: a word equal to the one acted on does nothing [I 126477]; handler 20 invalidates the stored word 21 [I 1264b0]
    R4 = DM(PREV20)
    COMP(R3, R4)
    IF EQ RTS
    DM(PREV20) = R3
    R4 = 0xFFFFFFFF
    DM(PREV21) = R4
    R4 = 0x20
    DM(LASTFIL) = R4
    JUMP recalc
c_f21:                          # 21: likewise [I 1264bc, 1264f6]
    R4 = DM(PREV21)
    COMP(R3, R4)
    IF EQ RTS
    DM(PREV21) = R3
    R4 = 0xFFFFFFFF
    DM(PREV20) = R4
    R4 = 0x21
    DM(LASTFIL) = R4
    JUMP recalc

recalc:                         # words 11 / 20 / 21 / 22 changed: demodulator, window, NCO steps, filter class
    R4 = C_RECALC               # no conditional assembly: the constant selects the version at run time
    R5 = 1
    COMP(R4, R5)                # 1: g21k-compiled C (src/c/recalc.c via src/c/cc_glue.asm), RTS to frame
    IF EQ JUMP recalc_c         # 0: this assembly version; 2: this one too, but cc_init ran (test reference)
recalc_asm:                     # the reference version
    R4 = DM(CMDTAB + 0x22)      # RX mode = byte 1 (firmware-main sends TX = RX)
    R4 = LSHIFT R4 BY -8
    R5 = 0xFF
    R4 = R4 AND R5
    R7 = 0                      # every code >= 19 is the USB set-up [I 126593]
    R5 = 0x19
    COMP(R4, R5)
    IF GE JUMP rc_m
    I4 = R4
    MODIFY(I4, MODETAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R7 = DM(0, I4)
    MODIFY(I4, -(MODETAB))
rc_m:
    R5 = 0xF
    R10 = R7 AND R5             # demodulator
    R11 = LSHIFT R7 BY -4       # kind
    DM(DEMOD) = R10
    R1 = 3
    COMP(R10, R1)
    IF EQ RTS                   # muted: nothing more
    R8 = 1500                   # window centre c (Hz), default
    R9 = 1500                   # half width h
    R5 = 1
    COMP(R10, R5)
    IF NE JUMP rc_nam
    R8 = 0
    R9 = 4500                   # AM default
rc_nam:
    R5 = 2
    COMP(R10, R5)
    IF NE JUMP rc_nfm
    R8 = 0
    R9 = 5000                   # FM default
rc_nfm:
    R12 = DM(CMDTAB + 0x11)     # BFO, 13 bit signed
    R12 = LSHIFT R12 BY 19
    R12 = ASHIFT R12 BY -19
    COMP(R10, R13)
    IF NE JUMP rc_win
    R5 = 2                      # CW / CW-R default: the window around the beat note
    COMP(R11, R5)
    IF LT JUMP rc_win
    R8 = ABS R12
rc_win:
    R1 = DM(LASTFIL)
    R5 = 0x20
    COMP(R1, R5)
    IF NE JUMP rc_21
    R5 = 2
    COMP(R10, R5)
    IF EQ JUMP rc_cls           # FM has no edges word
    R4 = DM(CMDTAB + 0x20)      # word 20: lo = 25 x bits 17..9 - 8000, hi = 25 x bits 8..0 (Hz)
    COMP(R10, R13)
    IF NE JUMP rc_w20
    R5 = 2
    COMP(R11, R5)
    IF GE JUMP rc_w20           # (CW kinds keep the mode's side: their BFO word carries the sign)
    R11 = LSHIFT R4 BY -22      # SSB: bit 22 = mirrored (lower side) pass band, not the mode code [I 128067, 1280bb; USB and LSB set-ups
    R5 = 1                      # are the same code, I 126683 / 1266c3]
    R11 = R11 AND R5
rc_w20:
    R5 = 0x1FF
    R6 = R4 AND R5
    R1 = 25
    R3 = LSHIFT R6 BY 4         # 25 x = 16 x + 8 x + x
    R14 = LSHIFT R6 BY 3
    R3 = R3 + R14
    R3 = R3 + R6                # hi
    R4 = LSHIFT R4 BY -9
    R4 = R4 AND R5
    R6 = LSHIFT R4 BY 4
    R14 = LSHIFT R4 BY 3
    R6 = R6 + R14
    R6 = R6 + R4
    R4 = 8000
    R6 = R6 - R4                # lo
    COMP(R3, R13)
    IF LE JUMP rc_cls           # hi <= 0: not a pass band (the default block's 20000000)
    COMP(R3, R6)
    IF LE JUMP rc_cls
    R9 = R3 - R6                # width
    R9 = LSHIFT R9 BY -1        # h
    COMP(R10, R13)
    IF NE JUMP rc_cls           # AM keeps c = 0
    R8 = R3 + R6
    R8 = ASHIFT R8 BY -1        # c
    JUMP rc_cls
rc_21:
    R5 = 0x21
    COMP(R1, R5)
    IF NE JUMP rc_cls
    R4 = DM(CMDTAB + 0x21)
    R5 = 0x3F
    R6 = R4 AND R5              # W: width code
    COMP(R6, R13)
    IF EQ JUMP rc_cls
    R5 = 10
    COMP(R6, R5)
    IF GT JUMP rc_fmf           # W > 10: ICOM's FM form [I 128559..128609]: three fixed filters, C and the flags ignored
    R5 = 2
    COMP(R10, R5)
    IF EQ JUMP rc_cls           # FM mode: a narrow band-pass of word 21 means nothing
    COMP(R10, R13)
    IF NE JUMP rc_nar
    R5 = 2
    COMP(R11, R5)
    IF GE JUMP rc_nar           # (CW kinds keep the mode's side)
    R11 = LSHIFT R4 BY -9       # SSB: word 21 bit 9 = mirrored [I 1284ce]
    R5 = 1
    R11 = R11 AND R5
    JUMP rc_nar
rc_fmf:
    R9 = 3500                   # W <= 23: the 7 kHz filter, 24..29 the 10 kHz filter, >= 30 the 15 kHz filter (also for the W >= 40 width form
    R5 = 23                     # 5000 x (W - 39) + 15000 [I 128611..128624]): half widths 3500 / 5000 / 7500 Hz
    COMP(R6, R5)
    IF LE JUMP rc_cls
    R9 = 5000
    R5 = 29
    COMP(R6, R5)
    IF LE JUMP rc_cls
    R9 = 7500
    JUMP rc_cls
rc_nar:                         # SSB / CW / AM narrow (W <= 10): centre = 5 x bits 23..11, width = 50 x W, h = 25 x W [I 1284a5, 12843d, 12837b]
    R5 = 0x1FFF
    R4 = LSHIFT R4 BY -11
    R4 = R4 AND R5              # centre / 5
    R8 = LSHIFT R4 BY 2
    R8 = R8 + R4                # centre
    R9 = LSHIFT R6 BY 4
    R14 = LSHIFT R6 BY 3
    R9 = R9 + R14
    R9 = R9 + R6                # h = 25 x code
rc_cls:
    # (20) AM / FM: h + h/16 + h/128 (x 1.0703): their classes keep the -3 dB cut-off at the half width, as before 20
    COMP(R10, R13)
    IF EQ JUMP rc_c6
    R4 = LSHIFT R9 BY -4
    R5 = LSHIFT R9 BY -7
    R9 = R9 + R4
    R9 = R9 + R5
rc_c6:
    # the first class whose -6 dB half width is >= h: CLS20[i] = 19 x h_i >= 19 h
    R4 = LSHIFT R9 BY 4
    R5 = LSHIFT R9 BY 1
    R4 = R4 + R5
    R4 = R4 + R9                # 19 h
    R1 = 0                      # (20) 38 classes: start the search at class 15 (800 Hz) or 26 (2000 Hz) when h is above them
    R5 = DM(CLS20 + 15)
    COMP(R4, R5)
    IF LE JUMP rc_l
    R1 = 15
    R5 = DM(CLS20 + 26)
    COMP(R4, R5)
    IF LE JUMP rc_l
    R1 = 26
rc_l:
    I4 = R1
    MODIFY(I4, CLS20)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R5 = DM(0, I4)
    MODIFY(I4, -(CLS20))
    COMP(R4, R5)
    IF LE JUMP rc_f
    R1 = R1 + 1
    R5 = NCLS - 1
    COMP(R1, R5)
    IF LT JUMP rc_l
rc_f:
    R4 = LSHIFT R1 BY 4         # 20 words per class
    R5 = LSHIFT R1 BY 2
    R4 = R4 + R5
    R5 = BQC
    R4 = R4 + R5
    R5 = 2                      # (25S) FM / DV: the Bessel classes instead (gen_rx_tables.py BQF: the Butterworth's group-delay
    COMP(R10, R5)               # peak distorted FM, owner 2026-12-17). Class 32 (3747 Hz) = FIL3, 34 (5352) = FIL2, above = FIL1
    IF NE JUMP rc_fc
    R4 = BQF
    R5 = 32
    COMP(R1, R5)
    IF LE JUMP rc_fc
    R4 = BQF + 20
    R5 = 34
    COMP(R1, R5)
    IF LE JUMP rc_fc
    R4 = BQF + 40
rc_fc:
    DM(COEFP) = R4
    # NCO steps: USB (c, c), LSB (-c, -c), CW (c - bfo, c), CW-R (-c - bfo, -c); AM / FM (0, 0)
    R6 = PASS R8                # s1 = c
    R7 = PASS R8                # s2 = c
    COMP(R10, R13)
    IF EQ JUMP rc_k
    R6 = PASS R13
    R7 = PASS R13
    JUMP rc_st
rc_k:
    R5 = 1
    COMP(R11, R5)
    IF NE JUMP rc_k2
    R6 = -R8
    R7 = -R8
    JUMP rc_st
rc_k2:
    R5 = 2
    COMP(R11, R5)
    IF NE JUMP rc_k3
    R6 = R8 - R12
    JUMP rc_st
rc_k3:
    R5 = 3
    COMP(R11, R5)
    IF NE JUMP rc_st
    R6 = -R8
    R6 = R6 - R12
    R7 = -R8
rc_st:
    F4 = FLOAT R6
    F5 = 89478.4853             # 2^32 / 48000
    F4 = F4 * F5
    R6 = FIX F4
    DM(ST1) = R6
    F4 = FLOAT R7
    F4 = F4 * F5
    R7 = FIX F4
    DM(ST2) = R7
    RTS

.include "board.inc"            # board set-up and the CPU link (own copy of ic705_dsp.inc, see its head)
.include "rxfeat.inc"
.include "tx.inc"
.include "iqout.inc"
.include "wide.inc"
.include "conv.inc"
.include "wfm.inc"
.include "tone.inc"
.include "scope.inc"
.include "apath.inc"            # (27A) the CPU audio paths 7E 0C / 7E 0D
.include "cessb.inc"            # (27E) CESSB 7E 0E (GitHub issue 12)
.include "usbif.inc"
