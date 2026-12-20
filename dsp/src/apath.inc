# src/apath.inc: (27A) the two CPU audio paths of the main CPU's rtcore/apath.c (FreeDV receive + transmit, DATV audio, APRS audio,
# any CPU-side voice feature). Hook contract: head of dsp_rx.asm. Memory 0xB7700..0xB773F (free block-1 words between the FM
# high-pass state 0xB76F2 and wide.inc 0xB77F0). OUR extension words (opcode 7E, none of them ICOM's), TX_ENABLE = 1 variants only
# (dsp_trx / dsp_trxconv, the product images; dsp_rx / dsp_conv ignore both words: the TX-safety contract of src/tx.inc - SPORT5 B
# is never enabled there). CONTRACT.md 7 and 7.2, tools/apathcheck.py (check.sh step 18).
#
#   7E 0C 00 0m   MICROPHONE -> CPU. m bit 0 = on. While on, SPORT7 B (DCX_REC, DAI_P02 -> the CPU's SSIRxD0, SSIF0 receive) sends one
#                 frame per 48 kHz frame, BOTH slots = the same sample (a slipped L / R pairing cannot swap it away; the CPU reads R):
#                 receiving: 0; transmitting (TXST = 2, every voice source 7E 02 00 / 01 / 03, not 02 = IQ and not CW): the
#                 microphone term of the transmit chain AFTER the make-up, the BT MOD mix, the noise gate, the transmit equalizer, the
#                 microphone gain (word 58 byte 0 x 4 / 128; 0 with word 00 bit 2 unless BT MOD is in the mix - the mic mix's own
#                 gain even when the source is 7E 02 01, where the modulator does not take the microphone), the start-of-key blank, the
#                 30 ms delay line, the PTT-step and mic-release mutes - i.e. before USB MOD / DCR_PLAY are added and before the soft start,
#                 compressor, band pass, limiter and modulator - then an 8th-order Butterworth low pass (the receiver's class 30 of BQC:
#                 -3 dB 3000 Hz, -6 dB 3212 Hz, -20 dB at 4 kHz, -35 dB at 5 kHz, -48 dB at 6 kHz) so that the CPU may DECIMATE by taking
#                 every (48000 / rate)-th frame (8 / 12 / 16 / 24 kS/s) without an own filter; full scale 1.0 (clipped at +-0.999), 24-bit
#                 words, low byte 0. With 7E 02 01 (the CPU's audio is the modulation) the microphone term is taken for this tap and then
#                 0 for the modulator, as before; with 7E 02 00 the modulator gets the same microphone term as without the tap.
#                 m = 0: SPORT7 B off (SPCTL7 = 0). The IQ stream on DCX_REC (7E 01 mm 02) has the line: while it runs, 7E 0C does
#                 not touch SPORT7 and sends nothing. Latency mic -> DCX_REC: the 30 ms delay line + 1 frame (+ ~0.3 ms group delay).
#   7E 0D 00 vv   CPU -> SPEAKER / PHONES / BT HEADSET in receive. vv bit 0 = PLAY: DCR_PLAY L (SPORT5 B, the CPU's SSITxD0) x 0.5 (int16
#                 full scale = the receiver's own nominal level 0.50 of a steady SSB tone, ICOM's AGC level) is ADDED to the receive
#                 audio after the AF gate (word 01 bit 11; the CPU audio is not squelched) after the receive equalizer and the
#                 tone vector (beep / side tone; MUTE keeps it), before the fixed factor, level law B of word 50 (= the AF control) and the limiters -
#                 the speaker / phones net DAX_DET1 - and to the Bluetooth headset's audio (word-52 mixer, word 01 bit 21 gate, law B of
#                 word 52). USB AF (DAX_DET2 slot 1, the PC's digi programs) and the IQ stream stay the receiver's (unchanged).
#                 A frame without a DCR_PLAY word plays 0 (underrun = silence); the low byte of the word is masked (24 bit, as stock).
#                 vv bit 1 = MUTE: the receiver's own audio (the demodulator, after the AF gate) is 0 on the speaker / phones and BT
#                 paths - with or without PLAY; USB AF stays. Receive only: while transmitting nothing here acts (the monitor as
#                 before); a KEY-UP clears PLAY (the CPU's SSITxD0 stops during a transmission: the CPU sends 7E 0D again after it,
#                 MUTE is kept). Latency DCR_PLAY -> DAX_DET1: 1 frame (the word read in frame n is in frame n's speaker sample).
#                 vv = 0: SPORT5 B off in receive, exactly the receive path without this file (bit for bit).
# Cost: NONE with both words off (the hook is bt_ap behind the existing BTIDLE test of s_tone: ap_any holds BTIDLE 0 while a word is on);
# tools/apathcheck.py group budget for the rest.
.equ AP, 0xB7700
.equ AP_MR, AP + 0              # 7E 0C bit 0: the microphone tap on
.equ AP_PL, AP + 1              # 7E 0D bit 0: playback on
.equ AP_MU, AP + 2              # 7E 0D bit 1: the receiver's audio muted
.equ AP_ON, AP + 3              # AP_PL OR AP_MU (the one test in s_mix)
.equ AP_N5, AP + 4              # SPORT5 B words read in receive since it was enabled here (counted from 1: odd = an L slot; E000007E)
.equ AP_TAPW, AP + 5            # the DCX_REC word of the last transmit frame (after the low pass, 24 bit); 0 when not transmitting
.equ AP_SV, AP + 6              # F0 saved over the low pass
.equ AP_LPD, AP + 7             # 1: the low-pass states hold samples of a key (cleared once when receiving again)
.equ AP_W0C, AP + 8             # the last 7E 0C word / 7E 0D word in effect (readback E000007C)
.equ AP_W0D, AP + 9
.equ AP_DROP, AP + 10           # DCX_REC frames not written (buffer full) since power-up (E000007D)
.equ AP_ALL, AP + 11            # AP_MR OR AP_ON: bt_ap works every frame (s_tone calls it while BTIDLE is 0)
.equ AP_F1, AP + 12             # the tone vector of the frame (F1 at bt_ap)
.equ AP_LPS, AP + 0x10          # the low pass's 4 x (s1, s2), 0xB7710..0xB7717
.equ AP_SPCTL7, 0x4801          # [D HWR appendix A]: SPCTL7 / TXSP7B (as src/iqout.inc IQSTAB row 2)
.equ AP_TXSP7B, 0x4866
.equ AP_SP7ON, 0x038189F0       # SPEN_B, SPTRAN, SLEN 32, I2S, BHD (src/iqout.inc IQSTAB row 2: the same control word)
.equ AP_LPF, BQC + 30 * 20      # the receiver's low-pass class 30 (-6 dB half width 3212 Hz; src/gen_rx_tables.py HALFW)

ap_init:                        # every variant, from tx_init (block-1 RAM is not zero at power-up)
    I4 = AP
    LCNTR = 12, DO api_z UNTIL LCE
    DM(I4, M1) = R13
api_z:
    DM(I4, M1) = R13
    RTS

ap_cmd:                         # from tc_ext (src/tx.inc, TX_ENABLE = 1 only): R4 = the sub-function 0C / 0D, R3 = the word; keeps R0 R2 R3 R6
    R5 = 0x0C
    COMP(R4, R5)
    IF NE JUMP apc_d
    DM(AP_W0C) = R3
    R5 = 1
    R5 = R3 AND R5
    DM(AP_MR) = R5
    CALL ap_any
    R7 = DM(IQM)                # the IQ stream on DCX_REC (7E 01 mm 02) has the line: SPORT7 is not touched
    COMP(R7, R13)
    IF EQ JUMP apc_c1
    R7 = DM(IQS)
    R8 = 2
    COMP(R7, R8)
    IF EQ RTS
apc_c1:
    R7 = AP_SP7ON
    COMP(R5, R13)
    IF EQ R7 = PASS R13
    DM(AP_SPCTL7) = R7          # on: the first words with the next frame (ap_rec); off: SPORT7 off, its buffer flushed
    DM(AP_TAPW) = R13
    RTS
apc_d:
    R5 = 0x0D
    COMP(R4, R5)
    IF NE RTS
    DM(AP_W0D) = R3
    R5 = 1
    R7 = R3 AND R5
    DM(AP_PL) = R7
    R5 = 2
    R8 = R3 AND R5
    R5 = 1
    COMP(R8, R13)
    IF NE R8 = PASS R5
    DM(AP_MU) = R8
    R8 = R8 OR R7
    DM(AP_ON) = R8
    CALL ap_any
    COMP(R7, R13)               # PLAY off while receiving: SPORT5 B off again (transmitting: tx_begin / tx_stop own SPCTL5)
    IF NE RTS
    R7 = DM(TXST)
    COMP(R7, R13)
    IF NE RTS
    DM(T_SPCTL5) = R13
    RTS

ap_any:                         # AP_ALL = AP_MR OR AP_ON; while it is set, BTIDLE is held 0 so that s_tone calls bt_ap every frame.
    R9 = DM(AP_MR)              #   Uses R9, R10
    R10 = DM(AP_ON)
    R9 = R9 OR R10
    DM(AP_ALL) = R9
    COMP(R9, R13)
    IF EQ RTS
    DM(BTIDLE) = R13
    RTS

ap_key:                         # from tx_begin: a key-up clears PLAY (the CPU's DCR_PLAY stream is the transmitter's now); MUTE stays
    DM(AP_PL) = R13
    R4 = DM(AP_MU)
    DM(AP_ON) = R4
    JUMP ap_any

# ---- every frame while 7E 0C is on: one DCX_REC frame (from bt_ap, after tx_sample: the tap of this frame) ------------------
ap_rec:                         # uses R4, R5, R8, R9, I4 (F0 = R0 and F1 = R1 kept: called from s_tone through bt_ap)
    R4 = DM(IQS)
    R5 = 2
    COMP(R4, R5)
    IF EQ JUMP apr_iq
apr_go:
    R4 = DM(AP_LPD)             # the tap ran in a frame of this key (ap_tap): still transmitting?
    COMP(R4, R13)
    IF NE JUMP apr_k
apr_w:
    R4 = DM(AP_TAPW)
    R8 = DM(AP_SPCTL7)
    R9 = 0x18000000             # DXS_B: 11 = full (BHD: a write to a full buffer overwrites, the core never waits; both slots carry
    R8 = R8 AND R9              #   the same sample, so an overwrite cannot swap them)
    COMP(R8, R9)
    IF EQ JUMP apr_dr
    DM(AP_TXSP7B) = R4          # L
    DM(AP_TXSP7B) = R4          # R: the same sample
    RTS
apr_dr:
    R8 = DM(AP_DROP)
    R8 = R8 + 1
    DM(AP_DROP) = R8
    RTS
apr_iq:
    R4 = DM(IQM)                # the IQ stream on DCX_REC (7E 01 mm 02) has the line
    COMP(R4, R13)
    IF EQ JUMP apr_go
    RTS
apr_k:
    R4 = DM(TXST)
    COMP(R4, R5)
    IF EQ JUMP apr_w
    DM(AP_LPD) = R13            # not transmitting any more: the word 0, the low pass from rest for the next key
    DM(AP_TAPW) = R13
    I4 = AP_LPS
    LCNTR = 4, DO apr_cl UNTIL LCE
    DM(I4, M1) = R13
apr_cl:
    DM(I4, M1) = R13
    JUMP apr_w

# ---- transmitting, 7E 0C on: the tap (from tx_run, after the mic-release mute) --------------------------------------------------
ap_gmc:                         # F1 = GM in -> F1 = the mic mix's gain while the source is not the mic mix (7E 02 01 / 03): word 58
    R4 = DM(TXMM)               # byte 0 x 4 / 128, 0 with word 00 bit 2 unless BTON (as tx_recalc / bt_calc set GM for 7E 02 00).
    COMP(R4, R13)               # Uses R4, R5, R7, F5; keeps F0
    IF EQ RTS
    R4 = DM(CMDTAB + 0x58)
    R5 = 0xFF
    R4 = R4 AND R5
    F1 = FLOAT R4
    F5 = 0.03125                # 4 / 128
    F1 = F1 * F5
    R4 = DM(BTON)
    COMP(R4, R13)
    IF NE RTS
    R4 = DM(CMDTAB + 0x00)
    R4 = LSHIFT R4 BY -2
    R7 = 1
    R4 = R4 AND R7
    IF NE F1 = PASS F13
    RTS
ap_tap:                         # F0 = the microphone term in -> AP_TAPW = it through the low pass; F0 out: unchanged with 7E 02 00, else 0.
    DM(AP_SV) = F0              # Uses R4, R5, F4..F9, I1, I2, M4
    I1 = AP_LPF
    I2 = AP_LPS
    M4 = -1                     # 4 sections in dsp_rx.asm bq3's form (parallel moves, 11 instructions a section; bq4's arithmetic)
    LCNTR = 4, DO apt_e UNTIL LCE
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
apt_e:
    F0 = PASS F7, DM(I2, M1) = F8           # the next section's input; s2 stored (I2 -> the next s1)
    F4 = 0.999
    F0 = CLIP F0 BY F4
    R5 = 31
    R4 = FIX F0 BY R5
    R5 = 0xFFFFFF00             # 24-bit word, low byte 0
    R4 = R4 AND R5
    DM(AP_TAPW) = R4
    DM(AP_LPD) = M1
    F0 = DM(AP_SV)
    R4 = DM(TXMM)
    COMP(R4, R13)
    IF NE F0 = PASS F13
    RTS

# ---- receiving, 7E 0D on: from bt_ap (s_tone, after the AF gate and the tone vector), F0 = the speaker sample in / out, F1 = tones -
bt_ap:                          # (dsp_rx.asm s_tone, while BTIDLE = 0) F0 = the speaker sample so far (receiver audio after the AF gate + the
    R4 = DM(AP_ALL)             #   tone vector when word 01 bit 12), F1 = the tone vector. Nothing of ours on: straight on to bt_out
    COMP(R4, R13)
    IF EQ JUMP bt_out
    R4 = DM(TXF)                # receive frames only: the playback / the mute (transmitting: the monitor as before)
    COMP(R4, R13)
    IF NE JUMP bta_r
    R4 = DM(AP_ON)
    COMP(R4, R13)
    IF NE CALL ap_rx
bta_r:
    R4 = DM(AP_MR)              # every frame: one DCX_REC frame
    COMP(R4, R13)
    IF NE CALL ap_rec
    CALL bt_out                 # (the BT headset's slot from BTRX, which ap_rx set; bt_out may set BTIDLE when the headset is idle:
    DM(BTIDLE) = R13            #   held 0 while we are on - ap_any)
    RTS
ap_rx:                          # uses R1, R4, R5, R8, F4, F5 (F0 = R0 is the mixer's sample: the SPORT is read into R1 only)
    R4 = DM(AP_MU)
    COMP(R4, R13)
    IF EQ JUMP apx_nm
    F0 = PASS F13               # the demodulator muted on the speaker / phones and on the BT headset path; the tone vector stays
    R4 = DM(TSW)
    COMP(R4, R13)
    IF NE F0 = PASS F1
    DM(BTRX) = R13
apx_nm:
    R4 = DM(AP_PL)
    COMP(R4, R13)
    IF EQ RTS
    R4 = DM(T_SPCTL5)
    COMP(R4, R13)
    IF NE JUMP apx_rd
    R4 = 0x010189F0             # SPORT5 B on (DCR_PLAY: receive, SLEN 32, I2S, SPEN_B - the value of tx_begin); words from the next frame
    DM(T_SPCTL5) = R4
    DM(AP_N5) = R13
    RTS
apx_rd:
    R8 = PASS R13               # the L word of this frame (0 = none: silence)
    R5 = 0x18000000             # DXS_B
    R4 = DM(T_SPCTL5)
    R4 = R4 AND R5
    IF EQ JUMP apx_m
    R1 = DM(T_RXSP5B)           # the first word waiting
    R4 = DM(AP_N5)
    R4 = R4 + 1
    DM(AP_N5) = R4
    R5 = 1
    R4 = R4 AND R5              # counted from 1: odd = an L slot
    IF NE R8 = PASS R1
    R5 = 0x18000000
    R4 = DM(T_SPCTL5)
    R4 = R4 AND R5
    IF EQ JUMP apx_m
    R1 = DM(T_RXSP5B)           # the second (a frame has two)
    R4 = DM(AP_N5)
    R4 = R4 + 1
    DM(AP_N5) = R4
    R5 = 1
    R4 = R4 AND R5
    IF NE R8 = PASS R1
apx_m:
    R4 = 0xFFFFFF00
    R8 = R8 AND R4
    R4 = -31
    F4 = FLOAT R8 BY R4
    F5 = 0.5
    F4 = F4 * F5
    F0 = F0 + F4
    F5 = DM(BTRX)
    F5 = F5 + F4
    DM(BTRX) = F5
    RTS
