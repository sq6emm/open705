# src/tx.inc: transmit path (hook contract: head of dsp_rx.asm). Memory 0xB3000..0xB3FFF. Radio images 23A / 23B (TX_ENABLE = 1) since
# 2026-12-09 (owner: own code transmits, into the dummy load); before that simulation only. Refresh rule: a transmission ends
# TX_REFRESH (1.0 s) after the last word 00 and stays off until the next word 00 (txcheck safety).
# Everything here is behind TX_ENABLE (a run-time constant of the variant top file): with TX_ENABLE = 0 the hooks
# return at once, SPORT2 A / 0 A / 3 B / 5 B are never enabled, FLAG4 / 5 / 10 are never written, LK_STATUS / LK_CL0 are
# never touched and TONE_ST stays 0.0 (variant dsp_rx, the radio candidate; tools/txcheck.py group safety).
#
# KEYING AND LEVELS (ICOM's program 3.06, ICOM_FINDINGS.md 11; addresses [I 12xxxx] are short-word addresses in r1_306.lst)
#   word 00 bit 23 (with bit 22 = 0): transmit state. The word-00 handler raises TXFS, clears RXATTS / RXTHRUS on EVERY word with
#       bit 23 [I 126391..126397] (tx_cmd -> tx_raise); the transmit chain runs from the next frame on [I 12eb63]. Bits 23 and 22
#       together: ICOM raises TXFS and its receive chain drops it again in its first block [I 12d0d3]; we NEVER transmit then:
#       TXREQ = bit 23 AND NOT bit 22, nothing is raised. [decision]
#   word 00 bit 4: RF output ramp in SSB / AM / FM / RTTY (and our carrier modes): up 9.47e-4 per sample (AM 1.145e-4), down 2.6e-3
#       or, when the hold-off is over, 5.95e-3 [I 12e4d4..12e52b], after a hold-off of 490 blocks (4 frames) following every
#       change of word 22 bits 3..0 (and after power-up: b8d02 starts at 0xFF) [I 12e4fb..12e50e]. CW / CW-R: no ramp.
#   word 00 bit 16: CW carrier key, 0.37733 x envelope, rise step table b8d88 / b8d90 by word 22 bits 5..4 (and word 13 low 24
#       bits >= 0xB69E0 for the rise) [I 12edc6..12ee00]; class-0 bit 15 = envelope above 0 [I 12e57d, 12ee5e].
#   final level: modulator output x ramp x 0.70795 [I 12e53c], then x 0.99 x 2^31, truncated, low 8 bits cleared [I 125973..].
#   audio soft start: gain 0 -> 1 by 1/240 per sample at the start of a transmission [I 12e5cf].
#   bit 23 falling: ICOM's chain stops, the buffers are zeroed [I 12e90a] (no ramp: the CPU lowers bit 4 first). TXFS stays high
#       until the receive chain (bit 22 = 1) runs its attenuator routine [I 12d0d3]; we drop it in the first frame with bit 22 = 1,
#       at the latest after DROP_FRAMES [G, safety], and keep the receiver zeroed for 24 blocks = 96 frames [I 1258cd, b29b2 = 0x18].
#   bit 23 / 22 changes also send the DAC / ADC power words: src/conv.inc (CONV_ENABLE = 1 only), DAC first [I 126306..].
# DATA FLOW (48 kHz frames, one tx_sample call per frame from the SPORT4 interrupt)
#   sources   mm = 0 (7E 02 00 xx, default): ICOM's mix [I 128f0b, 11.5]: (MIC1 x mute bit 2 + DCR_PLAY R x byte1 / 128) x byte0 / 128 +
#             USB MOD x law(byte2) x (mute bit 1), all x 4 [I 128ecb] (MIC1 = IC251 SDTO SPORT3 B R slot, USB MOD = IC301 SDTO SPORT0 A R
#             slot [C docs/ref/ak4951.md 1]; law = 10^(0.02 v - 2) / 10^(0.01 v - 1), v = word 58 byte 2). mm = 1: DCR_PLAY L (SPORT5 B)
#             as audio, unity. mm = 2: DCR_PLAY as baseband IQ (L = Q, R = I) straight into the limiter.
#   audio     soft start -> [speech compressor, word 40] -> SSB / AM: band pass (4th order Butterworth high pass x 4th order low pass,
#             SSB per the TX bandwidth bits of word 22, AM 200..2800 [G]); FM (codes 0B / 0C): ICOM's high pass (4 sections, 0 dB above
#             80 Hz) and pre-emphasis (6 dB / octave, 0 dB at 1 kHz, steep low pass at 3.7 kHz) from ICOM's coefficient sets [I 12e610 /
#             12e7ed, data b8cda / b8cee]; then + CTCSS tone (word 00 bit 20, word 61, 0.1 / 0.1397 in FM-N) [I 12ea91, 12f64f] and + DTCS
#             (word 00 bit 19, code in word 61 bits 8..0 / 9, 134.8 bit/s, +-0.1) [I 12f41d, 12f48a]
#   modulator class from word 22 bits 23..16 [I 126536..126663]: USB / LSB = polyphase all-pass Hilbert pair (I + jQ keeps +f; the side
#             band sign of ICOM's modulator 12f270 could not be derived: [G]), CW / CW-R = carrier at 0 Hz keyed by word 00 bit 16,
#             RTTY / RTTY-R = FSK (mark at 0 Hz, space one shift below / above, word 00 bit 15) [G amplitude], AM = 0.5 (1 + m x)
#             [I 12ecc2: b8d82 = 0.5], FM = 0.37733 exp(j phi) [I 12ee75: 0x3ec18937], 5 kHz / FM-N 2.5 kHz at |x| = 1 [I 0x3e555553 /
#             0x3dd55553 x half turns], DV and "bit 21 in an audio mode" = plain carrier [G], every other code = no output
#   limiter   |z| <= 0.999 (drive units; 16-sample look-ahead gain smoother + hard per-sample bound) [G; ICOM's ALC is 12e629]
#   output    TXSP2A: L (first word) = Q, R = I (23: fpga/SPEC.md 4.2, ICOM run; 22 and before wrote I first), 24 bit left-justified
#   status    class 2 COMP meter [I 12f15b], class-0 bits 25 / 15 / 5 / 4 in LK_CL0, side tone -> DM(TONE_ST)
# Evidence tags: [C] schematic / [D] data sheet / [I] ICOM's program 3.06 / [G] guess.
# Registers: tx_cmd keeps R0 R2 R3 R6 (so it uses no F0 F2 F3 F6 either); tx_sample may use R0..R12, R14, R15, I1 I2 I4 I5, M4.

.equ TXD, 0xB3000
# ---- configuration (set by tx_recalc from CMDTAB) ------------------------------------------------------------------
.equ TXST, TXD + 0              # 0 receiving, 2 transmitting, 4 after the transmission (TXFS drop, receiver zeroed)
.equ TXREQ, TXD + 1             # word 00 bit 23 and not bit 22
.equ TXCNT, TXD + 2
.equ KEYB, TXD + 3              # CW key (word 00 bit 16), tune carrier (bit 21 in an audio mode), DV
.equ MODEC, TXD + 4             # 0 USB, 1 LSB, 2 CW, 3 RTTY, 4 AM, 5 FM, 6 carrier, 7 no output
.equ CARLEV, TXD + 5            # carrier amplitude (float): 1.0, AM 0.5
.equ DEVK, TXD + 6              # FM peak deviation in phase units per frame (float): 5000 Hz or 2500 Hz x 2^32 / 48000
.equ HPLP, TXD + 7              # address of the band-pass set
.equ GM, TXD + 8                # MIC factor (float)
.equ GU, TXD + 9                # USB MOD factor
.equ GD, TXD + 10               # CPU audio factor (7E 02 01)
.equ TXMM, TXD + 11             # 7E 02 mm xx: mm
.equ TXXX, TXD + 12             #              xx
.equ COMPON, TXD + 13
.equ COMPL, TXD + 14            # compressor maximum gain (float)
.equ SPACE, TXD + 15            # word 00 bit 15
.equ RTGT, TXD + 16             # RTTY frequency step wanted (float, signed phase units)
.equ STST, TXD + 17             # side-tone phase step
.equ STLEV, TXD + 18            # side-tone amplitude 6.0 x trunc(0.7 x word 50 byte 1) / 255 (float)
.equ MONL, TXD + 19             # monitor level (float)
.equ TXFSAV, TXD + 20           # FLAGS bits of TXFS / RXTHRUS / RXATTS before the transmission
.equ TXFLG, TXD + 21            # 1: TXFS was raised by the word-00 handler and not yet dropped
.equ SWAPIQ, TXD + 22           # xx bit 1: slot order Q, I on the wire (test aid; default = ICOM's I, Q)
.equ CONJ, TXD + 23             # xx bit 0: output conjugated (Q negated)
.equ SSBS, TXD + 24             # +1.0 USB, -1.0 LSB (float)
.equ GP, TXD + 25               # DCR_PLAY R factor (float)
.equ CTON, TXD + 26             # word 00 bit 20: CTCSS encoder on
.equ CTSTEP, TXD + 27           # CTCSS phase step per 48 kHz frame (2^32 = one turn)
.equ CTAMP, TXD + 28            # CTCSS level (float)
.equ STSTEP, TXD + 29           # side-tone envelope step per 48 kHz frame (float)
.equ CWUP, TXD + 30             # CW envelope rise step per sample (float)
.equ CWDN, TXD + 31             # CW envelope fall step per sample (float)
.equ RUP, TXD + 32              # RF ramp up step per sample (float)
.equ FMPRE, TXD + 33            # 1: FM pre-emphasis in the audio path
.equ ALCMX, TXD + 0x24          # (23) limiter ceiling |z| (drive units): SSB 0.37733 (PEP = the CW carrier), else 0.999 (AM as stock)
.equ ALCMX2, TXD + 0x25         # its square
.equ TXTO, TXD + 0x30           # (23) 1: the refresh time-out ended the transmission; no transmit until the next word 00
.equ TXNTO, TXD + 0x31          # (23) time-outs so far
.equ STLEVU, TXD + 0x26         # (23E) side-tone amplitude of the word-51 mixer (USB AF): 6.0 x trunc(0.7 x word 51 byte 1) / 255
.equ TONE_U, TXD + 0x27         # (23E) side-tone sample for the USB AF output (float), x STLEVU; board.inc usb_out adds it (word 01 bit 15)
.equ TXATT, TXD + 0x28          # (23G) 7E 05 00 LL: output factor 10^(-LL / 20), LL = 0..60 dB (float)
.equ TXATTON, TXD + 0x29        # (23G) 1 while LL != 0 (LL = 0: the factor is not applied at all: outputs bit for bit as before)
.equ TQN, TXD + 0xC0            # (23I) words waiting for SPORT2 A (DFX_TXIF); the core never writes into a full buffer (a write there holds
.equ TQ, TXD + 0xC1             #       the core until the SPORT shifts: forever without its clock - radio 2026-12-10, 23H keyed: link dead)
.equ TQDROP, TXD + 0xC9         # (23I) words dropped (queue full)
.equ TQSTK, TXD + 0xCA          # (23I) transmit frames in a row with >= 4 words still waiting
.equ TXERR, TXD + 0xCB          # (23I) 1: the transmission was ended because SPORT2 A did not take its words (no SCLK / FS from the FPGA)
.equ TQOUT, TXD + 0xCC          # (23K) words written to TXSP2A since the key
.equ TQPRG, TXD + 0xCD          # (23K) TQOUT at the previous transmit frame (the watchdog's progress test)
.equ TQKEYF, TXD + 0xCE         # (23K) transmit frames since the key
.equ TQOUT1, TXD + 0xCF         # (23K) TQOUT 48 frames (1 ms) after the key
.equ TQSP2, TXD + 0xD0          # (23K) SPCTL2 read back 1 ms after the key (status bits included)
.equ TQSRU, TXD + 0xD1          # (23K) SRU_CLK0, SRU_FS0, SRU_PIN0, SRU_PBEN0 read back at the key (4 words)
.equ TQNMAX, TXD + 0xD5         # (23K) largest TQN seen in this key
.equ TQSP2K, TXD + 0xD6         # (23K) SPCTL2 read back right after the key's enable write
.equ SP3BN, TXD + 0xD8          # (23M) words read from RXSP3B (the microphone codec IC251 SDTO) since power-up
.equ MICPK, TXD + 0xD9          # (23M) largest |IN_MIC| since the key (float)
.equ MICPK0, TXD + 0xDA         # (23M) largest |IN_MIC| since power-up (float)
.equ TTPH, TXD + 0xDB           # (23M) phase of the internal test tone (7E 02 03 xx)
.equ SP3AN, TXD + 0xDC          # (23O) words drained from RXSP3A by tx_rdmic (scope link not in use) since power-up
.equ SP3K1, TXD + 0xDD          # (23O) SPCTL3 1 ms after the key
.equ SP3HIST, TXD + 0xDE        # (23O) SPCTL3 bits 31..26 (DXS_A, DERR_A, DXS_B, DERR_B) ORed over every frame since power-up
.equ R3RAW, TXD + 0xE0          # (23Q) the last 8 raw RXSP3B words: word number n (SP3BN before it was read) at R3RAW + (n & 7)
.equ R3SNAP, TXD + 0xE8         # (23Q) R3RAW copied oldest first when debug word E000004E is read (4E..55 then agree with each other)
.equ R3SNN, TXD + 0xF0          # (23Q) SP3BN at that copy (debug word E0000058): R3SNAP[k] is word number R3SNN - 8 + k
.equ MICMEAN, TXD + 0xF1        # (23Q) IN_MIC mean, exponential over 24000 frames = 0.5 s (float)
.equ MICMS, TXD + 0xF2          # (23Q) IN_MIC mean square, likewise (float; RMS = its square root)
# (23S) microphone conditioning (persistent, cleared only by tx_init; the AGC words are reset at every key in tx_begin):
#   DC block on IN_MIC: one-pole high pass, -3 dB at 100 Hz, unity at Nyquist: y = a y' + (1 + a) / 2 (x - x'), a = exp(-2 pi 100 / 48000).
#   IN_MICH (the filtered sample) replaces IN_MIC in ICOM's mix; IN_MIC (raw), its mean / mean square (E56 / E57), the peaks (E1C / E1D)
#   and the VOX detector stay on the RAW sample (E56 keeps showing the codec's DC).
#   Peak limiter / AGC into the modulator (only for the mic mix, 7E 02 00 xx; mm = 1 / 2 / 3 untouched: the test tone is bit for bit as 23Q):
#   after the band pass / FM filters, before CTCSS / DTCS and the modulator: env = max(|x|, env) with a 10 ms hold, then x 0.99993056 per
#   frame (300 ms release); gain = min(1, T / env), so |out| <= T always (instant attack). T = -3 dB of the modulator's full scale:
#   SSB 0.70795 x 0.37733 = 0.26713 (0.37733 = the SSB PEP ceiling ALCMX; since 23U 0.63096 x 0.37733 = 0.23808, -4 dB), AM / FM 0.70795 (AM m = 0.71, FM 0.71 x the rated deviation).
.equ HPX1, TXD + 0xF3           # (23S) previous raw IN_MIC (the high pass's x')
.equ IN_MICH, TXD + 0xF4        # (23S) IN_MIC after the DC block (float)
.equ HPMEAN, TXD + 0xF5         # (23S) IN_MICH mean, exponential over ~0.5 s (debug word E0000059; ~0 when the DC block works)
.equ AGENV, TXD + 0xF6          # (23S) limiter peak envelope (float)
.equ AGHLD, TXD + 0xF7          # (23S) hold frames left
.equ AGG, TXD + 0xF8            # (23S) limiter gain now (float, 1.0 = no reduction; debug word E000005B)
.equ AGGMIN, TXD + 0xF9         # (23S) lowest limiter gain since the key (float; debug word E000005C = the largest gain reduction)
.equ MODMS, TXD + 0xFA          # (23S) modulator input mean square re the mode's full scale (SSB 0.37733, AM / FM 1.0), ~0.5 s (E000005A)
.equ AG_HOLD, 480               # (23S) 10 ms
# (23U) SSB transmit band limit after the limiter, start-of-key microphone blank (owner decision 2026-12-14: SSB 2.1 - 2.4 kHz wide;
#   radio v19: the codec peak was 1.000 in the first 300 ms after EVERY key, the limiter then held up to 17.6 dB of reduction):
#   - SSB (class 0 / 1), mic mix only (7E 02 00 xx): after the 23S limiter a 7th-order elliptic low pass (gen_tx_tables.py TXLPF: 0.2 dB
#     ripple, edge 2400 or 2100 Hz, <= -54 dB at 3 kHz, <= -60 dB from 3.5 kHz). The low cut stays ICOM's word-22 band pass (100 Hz
#     4th-order Butterworth with the product's word 22 = xx xx 13). Its pass band peaks at 0 dB, so it never raises what the limiter set;
#     its ringing is covered by the 3 dB between the limiter target T and the ceiling ALCMX (txcheck txbw: lowest ALC bound E5F).
#     Selected by OUR extension word 7E 06 mm bb: bb = 0x15 (21) -> 2100 Hz, 0 -> off (23S behaviour), anything else -> 2400 Hz (the
#     default from tx_init); mm = the blank in 10 ms steps, 0..20 (larger = 20; default 5 = 50 ms; 0 = neither blank nor rise, as 23S).
#   - Blank: the DC-blocked microphone term of ICOM's mix is 0 for BLKZ frames after the key (tx_begin), then rises linearly over
#     BL_RAMP (10 ms). The fw switches the mic supply (MICBS = IC261) on 0.6 ms before the key word; the step, the PTT click and the
#     codec's clipping all fall into the blank instead of setting the limiter's envelope. VOX / E1C / E56 / E57 stay on the raw sample.
#   - Debug: E5D = largest raw |IN_MIC| after the blank (BLKN >= BLKZ), E5E = BLKZ << 16 | TBHZ, E5F = the lowest bound ceiling / |z|
#     of tx_alc since the key (1.0 = the after-modulator limiter never acted: the low pass did not push the envelope over the ceiling).
#   The 7E 02 01 / 02 / 03 paths pass neither the blank's ramp end nor the low pass differently: the test tone replaces the mix after the
#   blank, and the low pass sits in the TXMM = 0 branch only (DFX_TXIF of 7E 02 03 bit for bit as 23Q / 23S).
.equ TBSET, TXD + 0xFB          # (23U) TXLPF set address (TXLPF = 2400 Hz, TXLPF21 = 2100 Hz) or 0 = no low pass
.equ TBHZ, TXD + 0xFC           # (23U) its upper edge in Hz, 0 = off (debug word E000005E bits 15..0)
.equ BLKZ, TXD + 0xFD           # (23U) blank length in frames (7E 06 mm: mm x 480)
.equ BLKN, TXD + 0xFE           # (23U) frames since the key, counted by the mix up to BLKZ + BL_RAMP
.equ BLKE, TXD + 0xFF           # (23U) BLKZ + BL_RAMP, or 0 when BLKZ = 0 (7E 06 00 xx: neither blank nor rise)
.equ MICPKB, TXD + 0x111        # (23U) largest |IN_MIC| (raw) since the blank ended (float; debug word E000005D)
.equ ALCRMIN, TXD + 0x112       # (23U) lowest tx_alc bound ceiling / |z| since the key (float, 1.0 = never acted; debug word E000005F)
.equ LPST, TXD + 0x114          # (23U) low-pass states, 8 words (TXD + 0x114 .. 0x11B; TXMODETAB ends at 0x110, the VOX block starts at 0x120)
# (23W) codec headroom, noise gate, mic-release mute, equalizer (radio v20: E5D 1.000 at every over although the voice RMS was -19..-21
#   dBFS: a whistle that loud peaks at -16 dBFS. The full-scale event is the mic PTT RELEASE: the IC-705 detects the mic PTT by Q251 on the
#   MIC conductor itself [C SM p81: J251 -> EP253 -> R263 2.2k bias / R265 -> Q251, C252 1 uF -> IC251 RIN1], so pressing / releasing
#   it is a DC step on the audio. The press falls into the 23U blank; the release reaches the DSP for >= 50 ms (the fw's MIC_DEB_OFF
#   debounce) before the un-key word: codec clipped, limiter -18 dB, a click at the end of every over):
#   - IC251 02 = 04 (MGAIN +12 dB, 23U +18 dB, ICOM +21 dB): 6 dB more ADC headroom; make-up x 2.0 (MKUP, +6.02 dB) on the DC-blocked
#     sample in floating point, in front of everything else of the mic term: the drive into the modulator is the 23U drive. Float from
#     the codec word to tx_alc: no fixed-point stage can overflow; the only fixed-point conversion is DFX_TXIF after tx_alc's bound.
#   - Noise gate (7E 07 tt ff bit 0, default on, tt = 50): detector = |mic x MKUP|, peak envelope with a 20 ms decay; open at >= -tt dBFS,
#     closed below -(tt + 6) dBFS (hysteresis); gain 1.0 open / -15 dB (0.17783) closed, opening with a 1 ms time constant, closing
#     with 50 ms. The limiter never boosts (gain = min(1, T / env)) and the compressor is off (word 40 = 4007BDEF), so a silent mic's
#     residue (radio v20: +188..253 Hz, -50 dBc, 50 Hz harmonics on the mic line / supply, below -60 dBFS at the codec) is what the
#     gate takes 15 dB off.
#   - Mic-release mute (7E 07 tt ff bit 1): the fw sends it at the raw PTT release edge; the mic term ramps to 0 in 2 ms and stays 0;
#     bit 1 clear ramps back (contact bounce). Cleared at every key. E5D (MICPKB) is not updated while it is set.
#   - TX equalizer (7E 08, TEQ block of dsp_rx.asm): 3 sections on the mic term after the make-up and the gate, before the mic gain,
#     the blank, ICOM's band pass, the limiter and the SSB low pass: those still bound the level and the band. Never the 7E 02 03 test
#     tone (it replaces the mix), never USB MOD / DCR_PLAY (digi audio flat), never CW (own path).
# MKUP = 2.0 (23W) the make-up factor (an immediate in tx_run)
.equ GTON, 0xB3340              # (23W) 1: the noise gate acts (7E 07 ff bit 0)
.equ GTTT, 0xB3341              # (23W) tt in effect (30..80)
.equ GTTHR, 0xB3342             # (23W) 10^(-tt / 20) (float)
.equ GTTHR2, 0xB3343            # (23W) GTTHR / 2 (float): the close threshold
.equ GTENV, 0xB3344             # (23W) detector envelope (float; debug word E0000061)
.equ GTG, 0xB3345               # (23W) gate gain now (float; debug word E0000060)
.equ GTOPEN, 0xB3346            # (23W) 1 open
.equ MMUTE, 0xB3347             # (23W) 1: mic-release mute (7E 07 ff bit 1)
.equ MMG, 0xB3348               # (23W) its ramp gain (float, 1.0 = open)
.equ GTW, 0xB3349               # (23W) the 7E 07 low 16 bits in effect (tt << 8 | ff; debug word E0000063)
# GT_DEPTH = 0.17782794 (23W) -15 dB (an immediate in tx_gate)
# (23Y) adaptive start-of-key blank, transmit monitor on the panorama (radio v21: with the fixed 50 ms blank E5D read 0.999 even on a
#   console key with nobody at the microphone, the limiter then pumped (-22 dB, 300 ms release): 0 Hz -35 dBc, opposite side band
#   -56 dBc; `tx blank 200` gave E5D 0.366, 0 Hz -48 dBc and 6 dB more talk power - the codec input settles in well over 50 ms):
#   - 7E 06 mm bb, mm bit 7 = ADAPTIVE: the mic term stays 0 from the key until the codec input has SETTLED - |raw - DC0| < 0.5 and
#     |DC-blocked| < 0.5 (raw codec scale, -6 dBFS: no clipping, no edge left; voice at +12 dB MGAIN peaks <= 0.35) for BL_SETL frames
#     (10 ms) in a row - but at least mm bits 6..0 x 10 ms (at least BL_MIN = 20 ms) and at most BL_MAXF (250 ms); then the 23U 10 ms
#     rise. DC0 = the raw mean MICMEAN at the key (the codec's own DC: C252 couples the mic AC). mm bit 7 clear: the 23U fixed blank
#     (max = min = mm x 10 ms) through the same code. Default (tx_init) 7E 06 82 18: adaptive, minimum 20 ms, 2400 Hz.
#   - At the end of the blank (both kinds): the limiter's envelope / hold / gain from rest (AGENV 0, AGG = AGGMIN = 1.0: nothing from
#     before the end can hold the gain down; E5C = since the blank) and the DC block's output state 0 (its x' stays: no step).
#   - A 7E 06 while transmitting changes the configuration only (from the next key): 23U set BLKZ / BLKE at once, so a longer blank
#     sent while keyed blanked the running over again.
#   - Debug E64 = BLUSED (frames blanked in this key, bit 30 adaptive, bit 31 ended by the maximum; 0 while still blanking), E65 = BLPK
#     (largest |raw - DC0| during the blank: the size of the key-up transient), E66 = TXSCN (scope samples taken from the transmit
#     baseband since power-up).
#   - Panorama while transmitting (scope.inc sc_tap): TXST = 2 -> the capture takes z = I + jQ of THIS program's transmit output
#     (TXZI / TXZQ, stored at tz_nc right before DFX_TXIF: the same L = Q / R = I order as DFR_RXIF, USB at +f) instead of the
#     receiver's XI_RAW / XQ_RAW: the same 1024-point FFT, decimation and bin axis (bin 120 = the carrier = the dial), frame flag bit 3.
.equ BLAD, 0xB3350              # (23Y) 1: adaptive blank configured (7E 06 mm bit 7)
.equ BLWT, 0xB3351              # (23Y) 1: this key's blank waits for the codec input to settle (its end not found yet)
.equ BLQN, 0xB3352              # (23Y) frames in a row with the input settled
.equ BLCMIN, 0xB3353            # (23Y) configured minimum (adaptive) / fixed length, frames
.equ BLCMAX, 0xB3354            # (23Y) configured maximum: BL_MAXF (adaptive) / = BLCMIN (fixed); 0 = no blank
.equ BLDC0, 0xB3355             # (23Y) MICMEAN at the key (float)
.equ BLPK, 0xB3356              # (23Y) largest |raw - DC0| during the blank (float; debug word E0000065)
.equ BLUSED, 0xB3357            # (23Y) debug word E0000064 (see above)
.equ TXZI, 0xB3358              # (23Y) the last transmit output I / Q (float, re the 24-bit word range) for the panorama
.equ TXZQ, 0xB3359
.equ TXSCN, 0xB335A             # (23Y) debug word E0000066
# (23a, product v23) the block's last free words (cleared by tx_init with the rest of 0xB3300..0xB335F):
.equ RAMPS, 0xB335B             # (23a) the RF ramp as applied (float): falling = smoothstep(RAMP) (no corner at either end), rising = RAMP
.equ TQEMP, 0xB335C             # (23a) debug word E0000067: the largest gap between two transmit frames' DFX_TXIF words in this key, core cycles
                                #   (bits 29..0; 5120 = one frame, ~10240 = a frame late), bit 31 = DERR_A (SPORT2 A underflow), (25K) bit 30 = DERR_B (SPORT2 B, the speaker, ran empty: with FS_BOTH that frame of DFX_TXIF went out as 0) seen in this key
.equ TQT0, 0xB335F              # (23a) EMUCLK of the previous transmit frame's words
.equ TTPH2, 0xB335D             # (23a) phase of the two-tone's 1900 Hz component (7E 02 03 xx bit 2)
.equ TTSV, 0xB335E              # (23a) the two-tone's 700 Hz sample (float, scratch)
# (25C) mic-release delay line (radio v01: a release thump - the mute word came after the click had been modulated): the mic term after the
#   gate, the EQ, the mic gain and the start-of-key blank / rise is delayed by MDL_N frames (20 ms; 25D: 30 ms) in front of the mic-release mute, so a
#   click that entered before the 7E 07 bit-1 word (the fw sends it from its 1 kHz interrupt) is muted before it leaves the line. The
#   line outputs 0 for its first MDL_N frames of every key (MDLF): nothing from before the key is sent. Voice / USB-audio latency +20 ms (25D: +30 ms).
.equ MDLI, 0xB3360              # (25C) write index 0..MDL_N - 1
.equ MDLF, 0xB3361              # (25C) frames since the key-up, saturating at MDL_N
# (25D, product 20261215v03) PTT-step mute (radio v02: the release thump still -27 dBc although the 7E 07 bit-1 word goes out from the fw's 1 kHz
#   interrupt: the interrupt cannot send while a reply waits (HSK0: panorama frames while transmitting) and the main loop may be in a
#   long UI draw, so the word can come later than the 20 ms line). Detector on the RAW codec sample before the delay line: y = a
#   2-pole 10 Hz low pass of (IN_MIC - PSDC) (the PTT line's DC step through C252 is one-sided for tens of ms; voice is zero-mean: hot
#   speech of the v02 test stays far below; a 100 Hz fundamental at -10 dBFS gives 0.005); |y| >= PS_THR 0.015 (-36.5 dBFS raw) -> PSM = 1: tx_mmute ramps the DELAYED term to 0
#   exactly as for the fw's word (a 0.2 FS step is seen within ~14 ms, a 0.5 FS one within ~5 ms, + the 8 ms ramp < the line's 30 ms - 25D made it 30 ms); held until |y| < PS_THR / 2 for 100 ms
#   (a false trip on a pop: the term comes back) or when the fw lifts its own mute (7E 07 bit 1 1 -> 0), cleared at every key; armed only after
#   the start-of-key blank once a 2-pole 10 Hz low pass of the raw sample moved < 0.004 in 10 ms (a key-up bias still decaying is no step),
#   its value then the DC reference.
#   Debug E68 = 0x80000000 | PSPK x 1000 (15 bits) << 16 | PSN (trips this key).
.equ PSY, 0xB3362              # (25D) the detector's low pass (float)
.equ PSM, 0xB3363              # (25D) 1: PTT-step mute
.equ PSQ, 0xB3364              # (25D) frames in a row below PS_THR / 2 while PSM
.equ PSN, 0xB3365              # (25D) trips in this key
.equ PSPK, 0xB3366             # (25D) largest |y| in this key (float)
.equ PSDC, 0xB3367             # (25D) the detector's DC reference: 1 Hz low pass of IN_MIC, from BLDC0 at the key (float; a DC that differs in
                                #   transmit from the receive mean - MICBS - is absorbed in ~160 ms: no over-long mute)
.equ PSY2, 0xB3368             # (25D) the second pole of the detector's low pass (float)
.equ PSZ1, 0xB3369             # (25D) 2-pole 10 Hz low pass of the raw sample (the arming test), first pole (float)
.equ PSZ2, 0xB336A             # (25D) its second pole
.equ PSZP, 0xB336B             # (25D) PSZ2 10 ms ago
.equ PSCN, 0xB336C             # (25D) frames into the 10 ms block
.equ PSAR, 0xB336D             # (25D) 1: armed (after the blank, once the raw low pass has settled)
# (25I, product 20261215v06) the word-00 refresh (main/firmware/rtcore/tx.c, every dsp_ms; radio v05: a ~5 ms click at every refresh) is a keep-alive
#   only when it repeats the last word 00 exactly and nothing has latched the key off (TXTO / TXERR): TXTO / TXAGE restart, nothing else
#   (no tx_raise FLAGS write, no tx_recalc). Any other word 00 takes the full path as before.
.equ TXW00L, 0xB336E            # (25I) the last word 00 tc_w00 saw (0xFFFFFFFF from tx_init: no word 00 has an opcode FF)
.equ TXW00K, 0xB336F            # (25I) word-00 refreshes taken as keep-alive only (since power-up; cosim txw00)
# (25G, product 20261215v04) SPORT2 A slack (radio v03: broadband spikes ~15/s keyed with the panorama on, ~6/s off; E0000067 bit 31 =
#   DERR_A: the core wrote a frame's words after the SPORT had needed them - the sim, 10-25 % faster than the chip, never did). The frame's
#   words used to reach the 2-word hardware buffer just in time (one frame of slack at most). Now: a 16-word ring (TQR) replaces the 7-word
#   shift queue, every key starts with TQ_PRE extra zero frames in it (+41.7 us of latency: the hardware buffer always holds the frame
#   the SPORT needs next and the ring the one after), and tq_flush also runs at the start of every frame (sample), after the link poll
#   and between panorama work, so the hardware buffer is refilled at least every ~half frame. Instrumented per key (from 1 ms after the key):
.equ TQH, 0xB3370               # (25G) ring read index 0..15 (TQN = words in the ring)
.equ TQACT, 0xB3371             # (25G) 1 from the key's SPORT2 A enable to tx_drop: the slack watch runs
.equ TQSTV, 0xB3372             # (25G) E69 bits 30..16: gaps between two tq_flush calls over 80 % of a frame (the 2-word
                                #   hardware buffer = one frame: a gap over a frame can repeat a word = a click on the air)
.equ TQSPH, 0xB3373             # (25G) E69 bits 15..8: the main-loop phase (PHASE) at the last such event
.equ TQFT0, 0xB3374             # (25G) EMUCLK of the previous tq_flush call
.equ TQFMX, 0xB3375             # (25G) E6A: the longest time between two tq_flush calls in this key (cycles; 5120 = a frame)
.equ TQFPH, 0xB3376             # (25G) E69 bits 7..0: PHASE when TQFMX was set
.equ BZT0, 0xB3377              # (25G) EMUCLK at m_work's start (a frame word seen)
.equ BZMX, 0xB3378              # (25G) E6B: the longest m_work pass in this key (cycles: the frame's sample + link + panorama slice + ...)
.equ BZ80, 0xB3379              # (25G) E6C bits 31..16: m_work passes > 80 % of a frame (4096 cycles) in this key (saturating 0xFFFF)
.equ BZ100, 0xB337A             # (25G) E6C bits 15..0: m_work passes > a frame (5120 cycles)
.equ PHASE, 0xB337B             # (25G) what runs now while transmitting: 1 the frame (tx_run .. the next slice: sample, link, speaker, queue),
                                #   5 the panorama slice (sc_worktx), 6 after it (timer, beats, idle passes)
.equ TQREM, 0xB337C             # (25G) E6D bits 31..16: tq_flush calls that found the ring AND the hardware buffer empty (the frame's words late)
.equ TQNMN, 0xB337D             # (25G) E6D bits 15..0: the fewest words left in the ring right after a frame's words were queued (from 1 ms)
.equ TQR, 0xB3380               # (25G) the ring, 16 words 0xB3380..0xB338F
.equ TQ_RING, 16
.equ TQ_PRE, 2                  # (25G) extra zero frames at every key (+ the first frame tx_begin always queued)
# (25O) Bluetooth headset (docs/BT_HEADSET_PLAN.md 8 step 1, CONTRACT.md 7.1). The module IC1131 is analogue only; its audio is the LEFT
#   I2S channel of codec IC301 [SM p81, p87]: BT AF = DAX_DET2 (SPORT1 A) slot 0 -> IC301 LOUT -> BT_AF; BT MOD = IC301 LIN1 -> SDTO ->
#   SPORT0 A slot 0 (L). Receive (every variant): ICOM's word-52 mixer [I 12922c object 2 b3f68: gate word 01 bit 21, tones bit 22, level
#   word 52 byte 0 law B, fixed factor 4.11; ICOM_FINDINGS 4.4 / 12.1]: slot 0 = (receive audio x gate ramp + bit 22 x (beep x 2.1 x word 52
#   byte 2 / 255 + side tone x 6.0 x trunc(0.7 x word 52 byte 1) / 255)) x 4.11 x law B (smoothed), clipped at 0.999 (board.inc bt_out).
#   Transmit (TX_ENABLE = 1): BT MOD into the mic mix x (word 01 bit 10 ? 0 : 1); word 00 bit 5 = BT MOD replaces MIC1 (tx_run, bt_calc).
#   Block 0xB3390..0xB33AF (free between TQR and TXSIN 0xB3400), cleared by tx_init in EVERY variant.
.equ BTD, 0xB3390
.equ BTRX, BTD + 0              # (25O) the receive audio at the USB AF tap of this frame (float; dsp_rx.asm s_mix)
.equ BTW, BTD + 1               # (25O) the DAX_DET2 slot-0 word, written by usb_out in the NEXT frame (one frame of delay; 0 = silent)
.equ BTGR, BTD + 2              # (25O) the word-52 gate ramp (float, -0.5 .. 1: +1/480 per frame on, -1/240 off; ICOM 128ff9)
.equ BVOL, BTD + 3              # (25O) law B of word 52 byte 0 (float target; LAWB as word 50)
.equ BGL, BTD + 4               # (25O) its smoothed value: BGL += 0.01 (BVOL - BGL) per frame [I 12fa2d]
.equ BTBAMP, BTD + 5            # (25O) beep amplitude of the word-52 mixer: 2.1 x word 52 byte 2 / 255 [I 12a49a, 12a595]
.equ BEEPR, BTD + 6             # (25O) this frame's beep oscillator sample (sin x envelope, before any level), 0.0 while no beep runs
.equ STLEVB, BTD + 7            # (25O) side-tone amplitude of the word-52 mixer: 6.0 x trunc(0.7 x word 52 byte 1) / 255 [I 12a7f0.. vector 2]
.equ TONE_B, BTD + 8            # (25O) side-tone sample x STLEVB (float; tx_stone)
.equ IN_BT, BTD + 9             # (25O) BT MOD, raw (SPORT0 A L slot, float re the 32-bit word)
.equ BTX1, BTD + 10             # (25O) the DC block's x'
.equ IN_BTH, BTD + 11           # (25O) BT MOD after the DC block (one pole, 100 Hz, as HPX1 / IN_MICH)
.equ BTPK, BTD + 12             # (25O) largest |IN_BT| since the last read of debug word E000006E (float)
.equ BTMS, BTD + 13             # (25O) IN_BTH mean square, exponential over 24000 frames = 0.5 s (float; debug word E000006F)
.equ BTN, BTD + 14              # (25O) BT MOD words read from SPORT0 A since power-up (debug word E0000070 bits 30..0)
.equ BTSEL, BTD + 15            # (25O) word 00 bit 5: BT MOD is THE source (MIC1 out of the mix, VOX on BT MOD, no PTT-step mute, SPORT0 A in receive)
.equ BTON, BTD + 16             # (25O) 1: BT MOD is in the transmit mix (word 00 bit 5, or word 01 bit 10 clear)
.equ M1F, BTD + 17              # (25O) the MIC1 factor while BTON: 0.0 with word 00 bit 5 or bit 2, else 1.0 (float)
.equ GMB, BTD + 18              # (25O) the mic gain of the mix while BTON: word 58 byte 0 x 4 / 128 without the word-00 bit-2 zero (float)
.equ BTIDLE, BTD + 19           # (25O) 1: the word-52 mixer is idle (bits 21 / 22 clear, ramp at its floor, slot 0 = 0): bt_out not called; any word 01 clears it
.equ BTG, BTD + 20               # (25Q) the BT MOD gain of the mix (float, 10^(gg / 20), 7E 0A 00 gg, gg 0..30; default 10.0 = +20 dB): IN_BTH x BTG in bt_mix,
                                #   IN_BT x BTG into the VOX detector (word 00 bit 5). Never MIC1. Set in every variant by tx_init (dsp_rx: not changed)
.equ BTGDB, BTD + 21            # (25Q) gg in effect (0..30; debug word E0000071 = 80000000 | gg)
# (25K, product 20261216v01) SPORT2 B slack. Radio 20261215v06 (25I): USB with the 1 kHz test tone or the two-tone, ~5 ms broadband
#   clicks (-34..-45 dBc at +7 kHz) exactly on the RT-core's 200 ms word-00 refresh grid (600 ms with `tx refresh 600`), in v04 / v05 also
#   on every debug read of the monitor batch; TUNE clean on 25I (it clicked on 25G, whose refresh still ran tx_raise + tx_recalc). Cause:
#   SPORT2 carries DFX_TXIF on A AND the speaker (DAX_DET1) on B, and transmits with FS_BOTH (required: 23H without it hung the core). A
#   got its slack in 25G (TQ ring, TQ_PRE); B stayed just in time: the speaker sample of a frame is written at the END of its sample()
#   (after the whole transmit chain), its 2-word hardware buffer = one frame, refilled only by m_work's spk_flush. A link reply (word 00 +
#   E0000012 and the polls; any debug read) delays the next frame's pass; on the chip (E6B 4057 cycles against 2061..2396 in the model)
#   B then runs empty at a frame start, and with FS_BOTH that frame is suppressed on BOTH channels: DFX_TXIF sends 0 (a dropout of the
#   RF envelope = a broadband click) and A's ring keeps the frame (radio: fewest words left 12 against the model's 4; E0000067 bit 31
#   DERR_A clear: A itself never ran empty). The long voice chain (Hilbert pair, band pass, ALC look-ahead) leaves B less time than the
#   RTTY / tune carrier, so TUNE kept enough margin once 25I took tx_recalc off the refresh. Model: sharc_iop.c FS_BOTH transmit
#   coupling (SR_SPORT_FSBTX) + sharc_run --slow (cosim group txslow). Fix: B gets A's slack - at the key one zero frame into its
#   hardware buffer and SPK_PRE zero frames in the speaker queue (SPK_Q, now a 16-word ring), spk_flush also at tx_run and after the panorama
#   slice (as tq_flush); tx_drop restarts the queue empty (its L / R pairing ended with the flush). +SPK_PRE frames of
#   speaker latency while transmitting (62.5 us). E0000067 bit 30 = DERR_B (SPORT2 B ran empty) in this key.
.equ SPK_PRE, 4                 # (25K: 3, one frame more than TQ_PRE: B is fed after A in every frame pass, so it must never run dry before A;
                                #   27E: 4 - cosim txpoll at 60 % stalls ran B dry once (DERR_B, stall seed 2) when the boot stream grew: 27C with
                                #   400 words of padding alone does the same; +20.8 us of speaker latency while transmitting, DFX_TXIF unchanged)
.equ BZ_80, 4096
.equ MDLB, 0xB7100              # (25C) the line, MDL_N words (0xB7100..0xB769F; free block-1 words 0xB7100..0xB77FF between conv.inc and wfm.inc)
.equ MDL_N, 1440                # (25D: 30 ms, the PTT-step detector's time; 25C: 960 = 20 ms) 48 kHz frames
.equ MDL_R, 240                 # (25C) then a 5 ms linear rise on its output (frames)
.equ BL_MIN, 960                # (23Y) 20 ms
.equ BL_MAXF, 12000             # (23Y) 250 ms
.equ BL_SETL, 480               # (23Y) 10 ms settled in a row
.equ BL_RAMP, 480               # (23U) 10 ms
.equ BL_DEF, 2400               # (23U) 50 ms
.equ TQ_STUCK, 480              # (23I) 10 ms of a backlog: SPORT2 A is not clocked -> leave the transmission (`fpga dbg` stops BCLK a few ms: tolerated, words dropped)
.equ TXAGE, TXD + 0x3F          # (23) frames of transmission since the last word 00
# persistent state (not cleared at the start of a transmission)
.equ HOLDL, TXD + 0x38          # last word 22 bits 3..0 [I b8d02], initial 0xFF
.equ STPH, TXD + 0x39           # side-tone phase
.equ STENV, TXD + 0x3A          # side-tone envelope (float)
.equ TXTAIL, TXD + 0x3B         # frames since the end of the transmission
.equ TXRXZ, TXD + 0x3C          # frames of zeroed receiver left
.equ HOLDN, TXD + 0x3D          # hold-off blocks left [I b8d03]
.equ DTLAST, TXD + 0x3E         # word 61 bits 9..0 the DTCS counters were last reset for [I 12f48a: b92fb = b92fc = 0]
.equ DTON, TXD + 0x22           # word 00 bit 19: DTCS encoder on [I 12f420]
.equ DTCODE, TXD + 0x23         # the 23-bit (23,12) Golay code word [I 12f48a]
.equ DTBIT, TXD + 0x49          # bit being sent 0..22, LSB first [I b92fb]
.equ DTCNT, TXD + 0x55          # frames of this bit: 4 x 89 = 356 per bit (89 blocks of 4 frames at 12 kHz) [I 12f430: 0x59]
.equ DTST, TXD + 0x79           # slewed level (float) [I b9300]
# ---- dynamic state (cleared at the start of a transmission: TXD + 0x40 .. 0x7F and 0xB0 .. 0xBF) ---------------------
.equ CWENV, TXD + 0x40          # CW envelope (float) [I b8d94]
.equ RAMP, TXD + 0x41           # RF ramp (float) [I b8cff]
.equ ALCG, TXD + 0x42           # limiter gain (float)
.equ DIDX, TXD + 0x43           # look-ahead ring index
.equ CENV, TXD + 0x44           # compressor envelope
.equ CGAV, TXD + 0x45           # compressor gain, averaged (float)
.equ FPH, TXD + 0x46            # FM phase
.equ RPH, TXD + 0x47            # RTTY phase
.equ RCUR, TXD + 0x48           # RTTY step, smoothed (float)
.equ QDEL, TXD + 0x4A           # Q path delay (one sample)
.equ IN_MIC, TXD + 0x4B
.equ IN_USB, TXD + 0x4C
.equ IN_PL, TXD + 0x4D
.equ IN_PR, TXD + 0x4E
.equ MONS, TXD + 0x4F           # audio for the monitor
.equ RMODE, TXD + 0x50          # last word 22 byte 2 [I b8d01]
.equ TXMT, TXD + 0x51           # frames since the last status word
.equ TXX, TXD + 0x52
.equ TXY, TXD + 0x53
.equ SOFTG, TXD + 0x54          # audio soft-start gain (float) [I b8cd6]
.equ BLKC, TXD + 0x56           # frame in the block 0..3
.equ CTPH, TXD + 0x57           # CTCSS phase
.equ BQST, TXD + 0x58           # band-pass states, 8 words
.equ HSTI, TXD + 0x60           # Hilbert I path states, 12 words
.equ HSTQ, TXD + 0x6C           # Q path
.equ HOLDE, TXD + 0x78          # hold-off value valid for this block
.equ FMHS, TXD + 0xB0           # FM high pass states, 8 words
.equ FMPS, TXD + 0xB8           # FM pre-emphasis states, 8 words
.equ DLI, TXD + 0x80            # look-ahead rings, 16 words each (not cleared)
.equ DLQ, TXD + 0x90
.equ DLR, TXD + 0xA0
.equ TXMODETAB, TXD + 0x100     # class (bits 3..0) of the TX mode code 00..10 + flags (bit 4 FM-N, bit 5 RTTY-R, bit 6 no pre-emphasis)
# VOX (persistent) [I 12f6a8, 12f703, 12f87d]
.equ VXC0, TXD + 0x120          # attack threshold [I b9c90]
.equ VXC1, TXD + 0x121          # anti-VOX threshold [I b9c91]
.equ VXC2, TXD + 0x122          # release threshold [I b9c92]
.equ VXOFF, TXD + 0x123         # VOX forced off (word 57 byte 2 = 0xFF) [I b9c93]
.equ VXAEN, TXD + 0x124         # anti-VOX also clears bit 5 (word 57 byte 1 = 0xFF) [I b9c94]
.equ VXCNT, TXD + 0x125         # window counter, 0x60 [I b9c97]
.equ VXPK2, TXD + 0x126         # VOX peak of the window [I b9c98]
.equ VXS, TXD + 0x127           # smoothed level [I b9c99]
.equ VXAPK, TXD + 0x128         # anti-VOX peak [I b9ca6]
.equ VXBC, TXD + 0x129          # frame in the block
.equ VXBLK, TXD + 0x12A         # this frame is a block frame (set by tx_vox, cleared by tx_avox)
.equ VXXP, TXD + 0x12B          # filter states
.equ VXY1, TXD + 0x12C
.equ VXY2, TXD + 0x12D

.equ TX_REFRESH, 48000         # (23) a transmission ends 1.0 s (48 kHz frames) after the last word 00 [own safety rule, CPU re-sends]
.equ DROP_FRAMES, 48            # TXFS is dropped at the latest this many frames after the end of the transmission [G]
.equ RXZ_FRAMES, 96             # receiver input zeroed after the TXFS drop: 24 blocks [I 1258cd, b29b2 = 0x18]
.equ T_SPCTL0, 0xC00            # [D hwr.txt appendix A, register list]
.equ T_SPCTL3, 0x401
.equ T_SPCTL5, 0x801
.equ T_RXSP0A, 0xC61
.equ T_RXSP3B, 0x467
.equ T_RXSP5B, 0x867
.equ T_FLG_TXFS, 0x100          # FLAG4 value bit: TXFS [C p81 B8 DATA4; I 126391 sets it]
.equ T_FLG_THRU, 0x400          # FLAG5: RXTHRUS [I 126397 clears it]
.equ T_FLG_ATT, 0x100000        # FLAG10: RXATTS [I 126394 clears it]
# final factor 0.70087 = 0.70795 [I 12e53c] x 0.99 [I 125973: 0x4efd70a4 = 0.99 x 2^31]

.data TXMODETAB
.word 0x00, 0x01, 0x02, 0x02, 0x03, 0x23, 7, 7, 7, 7, 0x04, 0x15, 0x05, 0x45, 7, 7, 0x06

tx_init:                        # interrupts off, once
    CALL ap_init                # (27A) the CPU audio paths off (src/apath.inc), every variant
    R0 = 0xFFFFFFFF             # (25I) no word 00 seen yet: the first one takes the full path
    DM(TXW00L) = R0
    DM(TXW00K) = R13
    DM(TQN) = R13               # (23I) every variant: tq_flush (main loop) finds nothing to write
    DM(STENV) = R13             # (23E) the receive side tone runs in every variant (TX_ENABLE = 0 too): its state from zero
    DM(STPH) = R13
    DM(TONE_ST) = R13
    DM(TONE_U) = R13
    I4 = BTD                    # (25O) the Bluetooth block 0xB3390 .. 0xB33AF from zero in every variant (before st_calc: STLEVB): DAX_DET2
    LCNTR = 16, DO ti_b UNTIL LCE   # slot 0 silent, BT MOD out of the mix, SPORT0 A off in receive
    DM(I4, M1) = R13
ti_b:
    DM(I4, M1) = R13
    R0 = 20                     # (25Q) the BT MOD gain: +20 dB until a 7E 0A (radio 20261216v06: the headset at LIN1 ~ -41 dBFS RMS)
    DM(BTGDB) = R0
    F0 = 10.0
    DM(BTG) = F0
    CALL st_calc
    I4 = TEQ                   # (23W) both equalizer blocks and the gate block (0xB3300 .. 0xB334F) from zero: equalizers off (bypass)
    LCNTR = 48, DO ti_q UNTIL LCE   # (23Y) and the blank / transmit-scope block 0xB3350 .. 0xB335F
    DM(I4, M1) = R13
ti_q:
    DM(I4, M1) = R13
    R0 = 0x294A                 # (23Y) the equalizer words in effect start as "off, 0 / 0 / 0 dB" (23W: 0 = index 0 in every field, which
    DM(TEQ + 0x19) = R0         # E62 showed as -10 / -10 / -10 dB: the fw sends 7E 09 only when the RX EQ is on, radio v21 "RX off
    DM(REQ + 0x19) = R0         # -10/-10/-10"); off is still off (TEQ / REQ + 0x18 = 0: not run, bit exact)
    I4 = TQH                    # (25G) the slack block 0xB3370 .. 0xB338F (ring, watch, PHASE) from zero in every variant
    LCNTR = 16, DO ti_g UNTIL LCE
    DM(I4, M1) = R13
ti_g:
    DM(I4, M1) = R13
    R0 = TX_ENABLE
    COMP(R0, R13)
    IF EQ RTS
    I4 = TXD
    LCNTR = 128, DO ti_z UNTIL LCE      # two words per pass: TXD .. TXD + 0xFF (not TXMODETAB at + 0x100)
    DM(I4, M1) = R13
ti_z:
    DM(I4, M1) = R13
    I4 = VXC0
    LCNTR = 16, DO ti_v UNTIL LCE       # the VOX block, TXD + 0x120 .. 0x13F
    DM(I4, M1) = R13
ti_v:
    DM(I4, M1) = R13
    F0 = 1.0
    DM(CARLEV) = F0
    DM(COMPL) = F0
    DM(SSBS) = F0
    DM(ALCG) = F0
    DM(CGAV) = F0
    DM(AGG) = F0                # (23S) limiter gain 1.0 until the first key
    DM(AGGMIN) = F0
    DM(MDLI) = R13              # (25C) the mic delay line: index 0, empty
    DM(MDLF) = R13
    DM(PSY) = R13               # (25D) the PTT-step detector at rest
    DM(PSY2) = R13
    DM(PSM) = R13
    DM(PSQ) = R13
    DM(PSN) = R13
    DM(PSPK) = R13
    DM(PSDC) = R13
    DM(PSZ1) = R13
    DM(PSZ2) = R13
    DM(PSZP) = R13
    DM(PSCN) = R13
    DM(PSAR) = R13
    DM(ALCRMIN) = F0            # (23U) (outside the cleared TXD .. TXD + 0xFF block: every word set here)
    DM(MICPKB) = R13
    F0 = 1.0
    DM(MMG) = F0                # (23W) no mic-release mute; the gate on at -50 dBFS until a 7E 07 word (7E 07 32 01)
    R3 = 0x7E073201
    CALL tc_gate
    R3 = 0x7E068218             # (23Y) until a 7E 06 word: SSB low pass 2400 Hz, ADAPTIVE blank (minimum 20 ms, maximum 250 ms)
    CALL tc_bw                  # (23U: fixed 50 ms); sets BLKZ / BLKE, the low pass, lp_clr
    R0 = DM(BLKE)
    DM(BLKN) = R0               # (no blank in progress before the first key)
    R0 = 255
    DM(HOLDL) = R0              # [I b8d02 = 0xFF: the first transmission after power-up always gets the 490-block hold-off]
    R0 = 0x60
    DM(VXCNT) = R0
    # (23M) SPORT3 B (IC251 SDTO, the microphone) is switched on together with A in dsp_rx.asm start (ICOM's order); it stays on: the
    # VOX detector listens to the microphone all the time [I 128f70 runs every block]
    CALL tx_recalc
    RTS

# ---- command words -----------------------------------------------------------------------------------------------
tx_cmd:                         # R3 = word, R6 = opcode; preserve R0, R2, R3, R6
    R4 = 0x22                   # (23E) the side tone's words, in every variant: 22 (rise), 43 (pitch), 50 / 51 (levels)
    COMP(R6, R4)
    IF EQ CALL st_calc
    R4 = 0x43
    COMP(R6, R4)
    IF EQ CALL st_calc
    R4 = 0x50
    COMP(R6, R4)
    IF EQ CALL st_calc
    R4 = 0x51
    COMP(R6, R4)
    IF EQ CALL st_calc
    R4 = 0x52                   # (25O) word 52 byte 1: the side-tone level of the Bluetooth output
    COMP(R6, R4)
    IF EQ CALL st_calc
    R4 = 0x7E                   # (23W) 7E 09: the receive equalizer, in every variant (TX_ENABLE = 0 too)
    COMP(R6, R4)
    IF NE JUMP tcm_ne
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    R5 = 9
    COMP(R4, R5)
    IF NE JUMP tcm_ne
    I5 = REQ
    R8 = RXEQHS
    JUMP eq_set
tcm_ne:
    R4 = TX_ENABLE
    COMP(R4, R13)
    IF EQ RTS
    R4 = 0x7E
    COMP(R6, R4)
    IF EQ JUMP tc_ext
    R4 = 0x00
    COMP(R6, R4)
    IF EQ CALL bt_calc          # (25O) word 00 bit 5 / word 01 bit 10: the Bluetooth microphone's place in the mix (no tx_recalc: no click)
    R4 = 0x00
    COMP(R6, R4)
    IF EQ JUMP tc_w00
    R4 = 0x01
    COMP(R6, R4)
    IF EQ JUMP bt_calc
    R4 = 0x13
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x22
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x40
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x42
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x43
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x50
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x57
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x58
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x59
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    R4 = 0x61
    COMP(R6, R4)
    IF EQ JUMP tx_recalc
    RTS
tc_w00:                         # the word-00 handler [I 12636d]: bit 23 (and not 22): TXFS high, RXATTS / RXTHRUS low on every new word
    R4 = DM(TXTO)               # (25I) a latched stop (time-out, TXERR) or a word unlike the last one: the full path below
    R5 = DM(TXERR)
    R4 = R4 OR R5
    DM(TXTO) = R13              # (23) every word 00 is the CPU's refresh: the time-out restarts, a timed-out key may come back
    DM(TXAGE) = R13
    R5 = DM(TXW00L)
    DM(TXW00L) = R3
    COMP(R4, R13)
    IF NE JUMP tcw_new
    COMP(R3, R5)
    IF NE JUMP tcw_new
    R4 = DM(TXW00K)             # (25I) the same word again: a keep-alive only (TXREQ, TXFS and every derived setting already follow it)
    R4 = R4 + 1
    DM(TXW00K) = R4
    RTS
tcw_new:
    R4 = LSHIFT R3 BY -23
    R5 = LSHIFT R3 BY -22
    R7 = 1
    R4 = R4 AND R7
    R5 = R5 AND R7
    R5 = R5 XOR R7
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ JUMP tc_unk
    R5 = DM(TXERR)              # (23I) SPORT2 A stuck: no transmission (no TXFS) until the CPU un-keys (a word 00 without bit 23)
    COMP(R5, R13)
    IF NE JUMP tx_recalc
    CALL tx_raise
    JUMP tx_recalc
tc_unk:
    DM(TXERR) = R13             # (23I) un-keyed: a new key may try again
    JUMP tx_recalc
tc_ext:                         # 7E 02 mm xx: transmit data source (CONTRACT.md 6)
    R4 = LSHIFT R3 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    R5 = 5
    COMP(R4, R5)
    IF EQ JUMP tc_att
    R5 = 6
    COMP(R4, R5)
    IF EQ JUMP tc_bw
    R5 = 7
    COMP(R4, R5)
    IF EQ JUMP tc_gate          # (23W) 7E 07 tt ff: noise gate / mic-release mute
    R5 = 0x0A
    COMP(R4, R5)
    IF EQ JUMP tc_btg           # (25Q) 7E 0A 00 gg: the BT MOD gain
    R5 = 0x0C
    COMP(R4, R5)
    IF EQ JUMP ap_cmd           # (27A) 7E 0C 00 0m: the microphone to DCX_REC (src/apath.inc)
    R5 = 0x0D
    COMP(R4, R5)
    IF EQ JUMP ap_cmd           # (27A) 7E 0D 00 vv: DCR_PLAY to the speaker / the receiver muted
    R5 = 8
    COMP(R4, R5)
    IF NE JUMP tce_n8
    I5 = TEQ                    # (23W) 7E 08: the transmit equalizer
    R8 = TXEQHS
    JUMP eq_set
tce_n8:
    R5 = 2
    COMP(R4, R5)
    IF NE JUMP cs_cmd            # (27E) any other sub-function: 7E 0E (CESSB, src/cessb.inc; it returns for the rest)
    R4 = LSHIFT R3 BY -8
    R5 = 0xFF
    R4 = R4 AND R5
    DM(TXMM) = R4
    R4 = R3 AND R5
    DM(TXXX) = R4
    JUMP tx_recalc

tc_btg:                         # (25Q) 7E 0A 00 gg: BT MOD gain gg dB, 0..30 (larger = 30), 1 dB steps; default (tx_init) 20. CONTRACT.md 7.1.
    R5 = 0xFF                   #   BTG = 10^(gg / 20) = 31.6227766 x 2^((gg - 30) x log2(10) / 20) (xf_exp2 takes x <= 0). Takes effect at
    R4 = R3 AND R5              #   once (no tx_recalc, no click: the gain of one term of the mix). TX_ENABLE = 1 only (tcm_ne). Keeps R0 R2 R3 R6
    R5 = 30
    R4 = MIN(R4, R5)
    DM(BTGDB) = R4
    R4 = R4 - R5
    F4 = FLOAT R4
    F5 = 0.1660964047           # log2(10) / 20
    F4 = F4 * F5
    CALL xf_exp2                # (src/rxfeat.inc; clobbers F5, F7, R10)
    F5 = 31.6227766
    F4 = F4 * F5
    DM(BTG) = F4
    RTS

tq_put2:                        # (23I) R1 = L word (Q), R2 = R word (I) -> the queue, then as much of it as SPORT2 A has room for (never
    R4 = DM(TQN)                # a write into a full buffer). (25G) A 16-word ring at TQR (read index TQH, TQN words): ring full (> 14
    R5 = 14                     # words): both dropped (counted). Uses R4, R5, I4.
    COMP(R4, R5)
    IF GT JUMP tq_drp
    R5 = DM(TQH)
    R4 = R4 + R5
    R5 = 15
    R4 = R4 AND R5
    R5 = TQR
    R5 = R4 + R5
    I4 = R5                     # [11] the address into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = R1
    R4 = R4 + 1
    R5 = 15
    R4 = R4 AND R5
    R5 = TQR
    R5 = R4 + R5
    I4 = R5
    NOP
    NOP
    DM(0, I4) = R2
    R4 = DM(TQN)
    R5 = 2
    R4 = R4 + R5
    DM(TQN) = R4
    JUMP tq_flush
tq_drp:
    R4 = DM(TQDROP)
    R4 = R4 + 1
    DM(TQDROP) = R4
tq_flush:                       # (23I) main loop too (dsp_rx.asm): words from the queue while the buffer is not full (DXS_A != 11). Uses R4, R5,
    R4 = TX_ENABLE              # I4. (receive-only variants: never a TXSP2A access)
    COMP(R4, R13)
    IF EQ RTS
    R4 = DM(TQACT)              # (25G) the slack watch, from 1 ms after the key. The hardware buffer holds 2 words = one frame: SPORT2 A
    COMP(R4, R13)               # can only repeat a word (DERR_A, a click on the air) if two calls are more than a frame apart or the ring
    IF EQ JUMP tqf_q            # is empty when the buffer is: TQFMX = the longest gap (PHASE then: TQFPH), TQSTV = gaps over 80 % of a
    R4 = DM(TQKEYF)             # frame (PHASE at the last: TQSPH), TQREM = calls finding ring AND buffer empty (the words came late)
    R5 = 48
    COMP(R4, R5)
    IF LT JUMP tqf_w1
    R4 = EMUCLK
    R5 = DM(TQFT0)
    R5 = R4 - R5
    R4 = DM(TQFMX)
    COMP(R5, R4)
    IF LE JUMP tqf_w0
    DM(TQFMX) = R5
    R4 = DM(PHASE)
    DM(TQFPH) = R4
tqf_w0:
    R4 = BZ_80
    COMP(R5, R4)
    IF LE JUMP tqf_w2
    R4 = DM(TQSTV)
    R4 = R4 + 1
    R5 = 0x7FFF
    R4 = MIN(R4, R5)
    DM(TQSTV) = R4
    R4 = DM(PHASE)
    DM(TQSPH) = R4
tqf_w2:
    R4 = DM(TQN)
    COMP(R4, R13)
    IF NE JUMP tqf_w1
    R4 = DM(SPCTL2)
    R5 = 0xC0000000             # DXS_A = 00: empty
    R4 = R4 AND R5
    COMP(R4, R13)
    IF NE JUMP tqf_w1
    R4 = DM(TQREM)
    R4 = R4 + 1
    R5 = 0xFFFF
    R4 = MIN(R4, R5)
    DM(TQREM) = R4
tqf_w1:
    R4 = EMUCLK
    DM(TQFT0) = R4
tqf_q:
    R4 = DM(TQN)
    COMP(R4, R13)
    IF LE RTS
    R5 = DM(SPCTL2)
    R4 = 0xC0000000             # DXS_A
    R5 = R5 AND R4
    COMP(R5, R4)
    IF EQ RTS
    R4 = DM(TQH)
    R5 = TQR
    R5 = R4 + R5
    I4 = R5
    NOP
    NOP
    R5 = DM(0, I4)
    DM(TXSP2A) = R5
    R5 = DM(TQOUT)              # (23K)
    R5 = R5 + 1
    DM(TQOUT) = R5
    R4 = R4 + 1
    R5 = 15
    R4 = R4 AND R5
    DM(TQH) = R4
    R4 = DM(TQN)
    R4 = R4 - 1
    DM(TQN) = R4
    JUMP tqf_q

bz_watch:                       # (25G) main loop, at the end of a frame pass (m_work): its length while transmitting, from 1 ms after the key:
    R4 = TX_ENABLE              # the longest (BZMX, E6B) and the passes over 80 % / 100 % of a frame (BZ80 / BZ100, E6C). Uses R4, R5.
    COMP(R4, R13)
    IF EQ RTS
    R4 = DM(TQACT)
    COMP(R4, R13)
    IF EQ RTS
    R4 = DM(TQKEYF)
    R5 = 48
    COMP(R4, R5)
    IF LT RTS
    R4 = EMUCLK
    R5 = DM(BZT0)
    R4 = R4 - R5
    R5 = DM(BZMX)
    R5 = MAX(R4, R5)
    DM(BZMX) = R5
    R5 = BZ_80
    COMP(R4, R5)
    IF LE RTS
    R5 = DM(BZ80)
    R5 = R5 + 1
    DM(BZ80) = R5
    R5 = 5120
    COMP(R4, R5)
    IF LE RTS
    R5 = DM(BZ100)
    R5 = R5 + 1
    DM(BZ100) = R5
    RTS

tc_att:                         # (23G) 7E 05 00 LL: attenuation of every transmit output after the modulators (first own-code TX tests at
    R4 = 0xFF                   # very low drive), LL = 0..60 dB (larger values = 60); 7E 00 reply bit 15 reports it (dsp_rx.asm ext_cmd)
    R4 = R3 AND R4
    R5 = 60
    R4 = MIN(R4, R5)
    DM(TXATTON) = R13
    F7 = 1.0                    # (not F4: that is R4 = LL)
    DM(TXATT) = F7
    COMP(R4, R13)
    IF EQ RTS
    F4 = FLOAT R4
    F5 = -0.1660964047          # -log2(10) / 20
    F4 = F4 * F5
    CALL xf_exp2                # 2^F4 (src/rxfeat.inc; keeps R0 R2 R3 R6)
    DM(TXATT) = F4
    R4 = 1
    DM(TXATTON) = R4
    RTS

tc_bw:                          # (23U) 7E 06 mm bb: SSB low pass after the limiter (bb: 0x15 -> 2100 Hz, 0 -> off, else 2400 Hz) and the
    R4 = LSHIFT R3 BY -8        # start-of-key blank: (23Y) mm bit 7 = adaptive, bits 6..0 x 10 ms (0..20) = its minimum (at least 20 ms;
    R5 = 0xFF                   # maximum 250 ms) or, bit 7 clear, the fixed blank of 23U. Keeps R0, R2, R3, R6
    R4 = R4 AND R5
    R9 = LSHIFT R4 BY -7
    DM(BLAD) = R9
    R5 = 0x7F
    R4 = R4 AND R5
    R5 = 20
    R4 = MIN(R4, R5)
    R5 = LSHIFT R4 BY 9         # mm x 480 = mm x 512 - mm x 32
    R4 = LSHIFT R4 BY 5
    R4 = R5 - R4
    R5 = PASS R4                # fixed: maximum = minimum (0: no blank, no rise: 23S)
    COMP(R9, R13)
    IF EQ JUMP tcb_f
    R5 = BL_MIN                 # adaptive: at least 20 ms, at most 250 ms
    R4 = MAX(R4, R5)
    R5 = BL_MAXF
tcb_f:
    DM(BLCMIN) = R4
    DM(BLCMAX) = R5
    R7 = DM(TXST)               # (23Y) transmitting: the configuration only, the running key keeps its blank (23U changed BLKZ / BLKE
    R8 = 2                      # at once: a longer blank sent while keyed blanked the over again)
    COMP(R7, R8)
    IF EQ JUMP tcb_k
    DM(BLKZ) = R4
    R7 = BL_RAMP                # the end of the rise (an upper bound while adaptive); no blank: 0 (no rise either)
    R7 = R5 + R7
    COMP(R5, R13)
    IF EQ R7 = PASS R13
    DM(BLKE) = R7
tcb_k:
    R5 = 0xFF
    R4 = R3 AND R5
    R5 = TXLPF
    R7 = 2400
    R8 = 0x15
    COMP(R4, R8)
    IF NE JUMP tcb_1
    R5 = TXLPF21
    R7 = 2100
tcb_1:
    COMP(R4, R13)
    IF NE JUMP tcb_2
    R5 = 0
    R7 = 0
tcb_2:
    DM(TBSET) = R5
    DM(TBHZ) = R7
    JUMP lp_clr

tc_gate:                        # (23W) 7E 07 tt ff: tt = gate threshold -tt dBFS after the make-up (0 -> 50, else 30..80), ff bit 0 gate on,
    R4 = LSHIFT R3 BY -8        # bit 1 mic-release mute. Keeps R0, R2, R3, R6
    R5 = 0xFF
    R4 = R4 AND R5
    R7 = 50
    COMP(R4, R13)
    IF EQ R4 = PASS R7
    R7 = 30
    R4 = MAX(R4, R7)
    R7 = 80
    R4 = MIN(R4, R7)
    DM(GTTT) = R4
    R7 = R3 AND R5
    R8 = LSHIFT R4 BY 8
    R8 = R8 OR R7
    DM(GTW) = R8
    R8 = 1
    R9 = R7 AND R8
    DM(GTON) = R9
    R9 = DM(MMUTE)              # (25D) the fw lifts its mute (bit 1 1 -> 0: the PTT line read pressed again for 20 ms): the PTT-step mute too,
    R5 = LSHIFT R7 BY -1        #   the detector from rest, re-armed once the raw low pass has settled
    R5 = R5 AND R8
    COMP(R5, R9)
    IF GE JUMP tcg_nu
    DM(PSM) = R13
    DM(PSQ) = R13
    DM(PSY) = R13
    DM(PSY2) = R13
    DM(PSAR) = R13              #   not armed until the raw low pass has settled again (txcheck gate 6: a DC that just dropped)
    DM(PSCN) = R13
    R5 = DM(PSZ2)
    DM(PSZP) = R5
tcg_nu:
    R9 = LSHIFT R7 BY -1
    R9 = R9 AND R8
    DM(MMUTE) = R9
    F4 = FLOAT R4
    F5 = -0.1660964047          # -log2(10) / 20
    F4 = F4 * F5
    CALL xf_exp2                # 2^F4 = 10^(-tt / 20) (src/rxfeat.inc; keeps R0 R2 R3 R6)
    DM(GTTHR) = F4
    F5 = 0.5                    # closes 6 dB lower (hysteresis)
    F4 = F4 * F5
    DM(GTTHR2) = F4
    RTS

eq_set:                         # (23W) 7E 08 / 7E 09 hh ll: I5 = the block (TEQ / REQ), R8 = its high-shelf table, R3 = the word. Bits 15 on,
    R12 = I5                    # 14..10 / 9..5 / 4..0 = low / mid / high gain + 10 (0..20, larger = 20). Keeps R0, R2, R3, R6
    R9 = DM(0x18, I5)           # was it running (its states are then live)
    DM(0x18, I5) = R13          # bypass while the sections change (every hook runs in the one interrupt: belt and braces)
    R4 = 0xFFFF
    R4 = R3 AND R4
    DM(0x19, I5) = R4
    R10 = 0                     # bands that are not 0 dB
    R4 = LSHIFT R3 BY -10       # low shelf
    R11 = TXEQLS
    CALL eq_row
    R4 = LSHIFT R3 BY -5        # peak
    R11 = TXEQPK
    CALL eq_row
    R4 = PASS R3                # high shelf
    R11 = PASS R8
    CALL eq_row
    I5 = R12
    R4 = LSHIFT R3 BY -15
    R5 = 1
    R4 = R4 AND R5
    COMP(R4, R13)
    IF EQ RTS                   # off: stays bypassed
    COMP(R10, R13)
    IF EQ RTS                   # all three 0 dB: bypassed (bit exact)
    COMP(R9, R13)
    IF NE JUMP eqs_on
    I4 = R12                    # from bypass to running: the states from rest
    MODIFY(I4, 0x10)
    NOP
    NOP
    LCNTR = 3, DO eqs_z UNTIL LCE
    DM(I4, M1) = R13
eqs_z:
    DM(I4, M1) = R13
eqs_on:
    R4 = 1
    DM(0x18, I5) = R4
    RTS
eq_row:                         # R4 >> = the index in bits 4..0, R11 = table; the row -> DM(I5, ...) (5 words, I5 advances); R10 + 1 if not 0 dB
    R5 = 31
    R4 = R4 AND R5
    R5 = 20
    R4 = MIN(R4, R5)
    R5 = 10
    COMP(R4, R5)
    IF EQ JUMP eqr_1
    R10 = R10 + 1
eqr_1:
    R5 = LSHIFT R4 BY 2
    R4 = R5 + R4
    R4 = R4 + R11
    I4 = R4
    NOP
    NOP
    LCNTR = 5, DO eqr_c UNTIL LCE
    F4 = DM(I4, M1)
eqr_c:
    DM(I5, M1) = F4
    RTS

bl_set:                         # (23Y) one blank frame while its end is not found (tx_run, R4 = BLKN after the count): the settle test, and
    F8 = DM(IN_MIC)             # the end. Uses R5, R7, R8 (= F8), F5, F6; R4 kept
    F5 = DM(BLDC0)
    F8 = F8 - F5
    F8 = ABS F8                 # |raw - DC0|
    F5 = DM(BLPK)
    F5 = MAX(F5, F8)
    DM(BLPK) = F5
    F5 = DM(IN_MICH)            # |DC-blocked| (what the band pass and the limiter would get, before the make-up)
    F5 = ABS F5
    F5 = MAX(F5, F8)
    F6 = 0.5                    # -6 dBFS of the codec word
    R7 = DM(BLQN)
    R7 = R7 + 1
    COMP(F5, F6)
    IF GE R7 = PASS R13
    DM(BLQN) = R7
    R5 = DM(BLCMAX)
    COMP(R4, R5)
    IF GE JUMP bls_mx
    R5 = DM(BLCMIN)
    COMP(R4, R5)
    IF LT RTS
    R5 = BL_SETL
    COMP(R7, R5)
    IF LT RTS
    R8 = 0                      # settled
    JUMP bls_e
bls_mx:
    R8 = DM(BLAD)               # the maximum (adaptive: bit 31; fixed: the normal end)
    R8 = LSHIFT R8 BY 31
bls_e:
    DM(BLKZ) = R4               # the rise starts here (this frame still 0)
    R5 = BL_RAMP
    R5 = R4 + R5
    DM(BLKE) = R5
    DM(BLWT) = R13
    R5 = DM(BLAD)
    R5 = LSHIFT R5 BY 30
    R8 = R8 OR R5
    R8 = R8 OR R4
    DM(BLUSED) = R8
    DM(AGENV) = R13             # the limiter from rest: nothing from before the end can hold its gain down (E5C counts from here)
    DM(AGHLD) = R13
    F5 = 1.0
    DM(AGG) = F5
    DM(AGGMIN) = F5
    DM(IN_MICH) = R13           # the DC block's output state from 0 (x' stays: the next output is (1 + a) / 2 (x - x'), no step)
    RTS

lp_clr:                         # (23U) the low pass's 8 state words to 0 (uses I4)
    I4 = LPST
    LCNTR = 4, DO lpc_z UNTIL LCE
    DM(I4, M1) = R13
lpc_z:
    DM(I4, M1) = R13
    RTS

tx_raise:                       # TXFS high, RXATTS low, RXTHRUS low [I 126391 / 126394 / 126397]; the first time: remember the lines
    R4 = DM(TXFLG)
    COMP(R4, R13)
    IF NE JUMP tra_1
    R4 = FLAGS
    R5 = T_FLG_TXFS | T_FLG_THRU | T_FLG_ATT
    R4 = R4 AND R5
    DM(TXFSAV) = R4
    R4 = 1
    DM(TXFLG) = R4
tra_1:
    BIT SET FLAGS T_FLG_TXFS
    BIT CLR FLAGS T_FLG_ATT
    BIT CLR FLAGS T_FLG_THRU
    RTS

tx_recalc:                      # all derived settings from CMDTAB; keeps R0 R2 R3 R6
    R4 = DM(CMDTAB + 0x00)      # ---- word 00
    R7 = 1
    R5 = LSHIFT R4 BY -23
    R5 = R5 AND R7
    R8 = LSHIFT R4 BY -22
    R8 = R8 AND R7
    R8 = R8 XOR R7
    R5 = R5 AND R8              # transmit = bit 23 and not bit 22
    R8 = DM(TXTO)               # (23) and not timed out since the last word 00
    COMP(R8, R13)
    IF NE R5 = PASS R13
    R8 = DM(TXERR)              # (23I) and SPORT2 A not found stuck in this key
    COMP(R8, R13)
    IF NE R5 = PASS R13
    DM(TXREQ) = R5
    R14 = LSHIFT R4 BY -21      # bit 21: tune carrier (audio modes)
    R14 = R14 AND R7
    R1 = LSHIFT R4 BY -16       # bit 16: CW key
    R1 = R1 AND R7
    R5 = LSHIFT R4 BY -15       # bit 15: RTTY space
    R5 = R5 AND R7
    DM(SPACE) = R5
    R5 = LSHIFT R4 BY -20       # bit 20: CTCSS
    R5 = R5 AND R7
    DM(CTON) = R5
    R5 = LSHIFT R4 BY -19       # bit 19: DTCS
    R5 = R5 AND R7
    DM(DTON) = R5
    R10 = LSHIFT R4 BY -2       # bit 2: MIC muted
    R10 = R10 AND R7
    R11 = LSHIFT R4 BY -1       # bit 1: USB MOD muted
    R11 = R11 AND R7
    R4 = DM(CMDTAB + 0x22)      # ---- word 22: TX mode and TX bandwidth
    R5 = LSHIFT R4 BY -16
    R8 = 0xFF
    R5 = R5 AND R8
    R9 = 7                      # no output unless the table says so
    R8 = 0x11
    COMP(R5, R8)
    IF GE JUMP tr_m
    I4 = R5
    MODIFY(I4, TXMODETAB)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    R9 = DM(0, I4)
    MODIFY(I4, -(TXMODETAB))
tr_m:
    R8 = 0xF
    R12 = R9 AND R8             # class
    R8 = LSHIFT R9 BY -4        # flags: bit 0 narrow FM, bit 1 RTTY-R, bit 2 no pre-emphasis
    R15 = R8
    R8 = 0xC                    # band-pass set: hp = bits 3..2, lp = bits 1..0
    R5 = R4 AND R8
    R5 = LSHIFT R5 BY -2        # hp
    R8 = 3
    R8 = R4 AND R8              # lp
    R9 = 4
    COMP(R12, R9)
    IF NE JUMP tr_nam
    R5 = 1                      # AM: 200 .. 2800
    R8 = 2
tr_nam:
    R9 = 5
    COMP(R12, R9)
    IF NE JUMP tr_nfm
    R5 = 2                      # FM: unused (the FM path has ICOM's filters)
    R8 = 4
tr_nfm:
    R9 = R5 + R5
    R9 = R9 + R9
    R9 = R9 + R5                # 5 hp
    R9 = R9 + R8                # set = 5 hp + lp
    R5 = LSHIFT R9 BY 4
    R9 = LSHIFT R9 BY 2
    R9 = R9 + R5                # 20 x set
    R5 = TXBQ
    R9 = R9 + R5
    DM(HPLP) = R9
    R5 = 0                      # FM pre-emphasis: class 5 and not flag 4
    R9 = 5
    COMP(R12, R9)
    IF NE JUMP tr_np
    R9 = 4
    R9 = R15 AND R9
    COMP(R9, R13)
    IF NE JUMP tr_np
    R5 = 1
tr_np:
    DM(FMPRE) = R5
    R5 = 0x3a783e10             # ramp up step 9.47e-4 per sample, AM 1.145e-4 [I 12e4d4 / 12e4d7]
    R9 = 4
    COMP(R12, R9)
    IF NE JUMP tr_nru
    R5 = 0x38f00f01
tr_nru:
    DM(RUP) = R5
    # ---- effective class, key
    R8 = 2
    COMP(R12, R8)
    IF EQ JUMP tr_cw            # CW: key = bit 16
    R8 = 6
    COMP(R12, R8)
    IF EQ JUMP tr_dv
    R8 = 7
    COMP(R12, R8)
    IF EQ JUMP tr_nk
    COMP(R14, R13)              # an audio mode: bit 21 = the tune carrier [G]
    IF EQ JUMP tr_nk
    F8 = 0.37733                # (23) at ICOM's carrier level (CW / FM / RTTY all use 0x3ec18937 [I 12edfb, 12eeea, 12efd5]); was 1.0 [G]
    R9 = 4
    COMP(R12, R9)
    F7 = 0.5
    IF EQ F8 = PASS F7
    DM(CARLEV) = F8
    R12 = 6
    JUMP tr_k
tr_cw:
    R14 = PASS R1
    JUMP tr_k
tr_dv:
    R14 = 1
    F8 = 0.37733                # (23) as the tune carrier; was 1.0 [G]
    DM(CARLEV) = F8
    JUMP tr_k
tr_nk:
    R14 = PASS R13
tr_k:
    DM(KEYB) = R14
    DM(MODEC) = R12
    F8 = 0.999                  # (23) limiter ceiling: USB / LSB (class 0 / 1) at ICOM's carrier level 0.37733 [I 12efd5] = 0.2645 of the
    F7 = 0.37733                # word range (coordinator 2026-12-09: SSB PEP = CW carrier power until ICOM's ALC 12e629 is decoded)
    R9 = 1
    COMP(R12, R9)
    IF LE F8 = PASS F7
    DM(ALCMX) = F8
    F8 = F8 * F8
    DM(ALCMX2) = F8
    R8 = 1                      # flags
    R9 = R15 AND R8             # FM-N
    F5 = 447392426.0            # 5 kHz = 5000 x 2^32 / 48000 phase units
    F7 = 223696213.0
    COMP(R9, R13)
    IF NE F5 = PASS F7
    DM(DEVK) = F5
    F5 = 0.1                    # CTCSS level: 0.1, FM-N 0.13970 [I 12f696 / 12f69c: 0x3e0f5c29 when the mode code is 0B]
    F7 = 0.13970
    COMP(R9, R13)
    IF NE F5 = PASS F7
    DM(CTAMP) = F5
    F5 = 1.0                    # SSB side band sign: LSB -1
    F7 = -1.0
    R9 = 1
    COMP(R12, R9)
    IF EQ F5 = PASS F7
    DM(SSBS) = F5
    # ---- word 22 bits 5..4 (rise times), word 13 (CW rise table) ---------------------------------------------------
    R4 = DM(CMDTAB + 0x22)
    R4 = LSHIFT R4 BY -4
    R5 = 3
    R4 = R4 AND R5              # index
    I4 = R4
    MODIFY(I4, TXSTRISE)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)# side tone: step per 8 kHz sample -> per frame
    MODIFY(I4, -(TXSTRISE))
    F7 = 0.16666667
    F5 = F5 * F7
    DM(STSTEP) = F5
    MODIFY(I4, TXCWRF + 8)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)# CW fall step
    MODIFY(I4, -(TXCWRF + 8))
    DM(CWDN) = F5
    R5 = DM(CMDTAB + 0x13)      # word 13 low 24 bits >= 0xB69E0: the second rise table [I 12edc6]
    R7 = 0xFFFFFF
    R5 = R5 AND R7
    R7 = 0xB69E0
    R8 = 0
    COMP(R5, R7)
    IF LT JUMP tr_t0
    R8 = 4
tr_t0:
    R8 = R8 + R4
    I4 = R8
    MODIFY(I4, TXCWRF)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)# CW rise step
    MODIFY(I4, -(TXCWRF))
    DM(CWUP) = F5
    # ---- word 42 / 00: RTTY space step = +- shift x 5 Hz, only while the space bit is set
    R4 = DM(CMDTAB + 0x42)
    R5 = 0x1FF
    R4 = R4 AND R5
    F4 = FLOAT R4
    F5 = 447392.4265            # 5 Hz in phase units
    F4 = F4 * F5
    F5 = -1.0                   # RTTY: space below the mark, RTTY-R above
    F7 = 1.0
    R8 = 2
    R9 = R15 AND R8
    COMP(R9, R13)
    IF NE F5 = PASS F7
    F4 = F4 * F5
    R5 = DM(SPACE)
    COMP(R5, R13)
    IF EQ F4 = PASS F13
    DM(RTGT) = F4
    # ---- word 22 / 7E 02 / 58: source factors
    R4 = DM(TXMM)
    R5 = 1
    COMP(R4, R5)
    IF EQ JUMP tr_mm1
    R5 = 2
    COMP(R4, R5)
    IF EQ JUMP tr_mm2
    R4 = DM(CMDTAB + 0x58)
    R5 = 0xFF
    R7 = R4 AND R5              # byte 0: mic gain, linear byte / 128 [I 128c17], x 4 [I 128ecb]
    F7 = FLOAT R7
    F5 = 0.03125                # 4 / 128
    F7 = F7 * F5
    F8 = PASS F7                # kept for the DCR_PLAY factor
    DM(GMB) = F7                # (25O) the gain of a mix with BT MOD in it: word 00 bit 2 mutes MIC1 only (M1F, bt_calc), so GM is not
    R5 = DM(BTON)               #   zeroed by bit 2 while BTON (bt_calc keeps GM in step when BTON changes)
    COMP(R5, R13)
    IF NE JUMP tr_gmb
    COMP(R10, R13)
    IF NE F7 = PASS F13
tr_gmb:
    DM(GM) = F7
    R5 = 0xFF
    R7 = LSHIFT R4 BY -8
    R7 = R7 AND R5              # byte 1: DCR_PLAY slot 1 (R), byte1 / 128 x byte0 / 128 x 4 [I 128c30]
    F7 = FLOAT R7
    F5 = 0.0078125              # 1 / 128
    F7 = F7 * F5
    F7 = F7 * F8
    DM(GP) = F7
    R5 = 0xFF
    R7 = LSHIFT R4 BY -16
    R7 = R7 AND R5              # byte 2: USB MOD (MIC2 slot 1) x law [I 128dd8] x 4
    I4 = R7
    MODIFY(I4, TXLAW)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F7 = DM(0, I4)
    MODIFY(I4, -(TXLAW))
    F5 = 4.0
    F7 = F7 * F5
    COMP(R11, R13)
    IF NE F7 = PASS F13
    DM(GU) = F7
    DM(GD) = F13
    JUMP tr_cp
tr_mm1:
    DM(GM) = F13
    DM(GMB) = F13               # (25O)
    DM(GU) = F13
    DM(GP) = F13
    F7 = 1.0
    DM(GD) = F7
    JUMP tr_cp
tr_mm2:
    DM(GM) = F13
    DM(GMB) = F13
    DM(GU) = F13
    DM(GP) = F13
    DM(GD) = F13
tr_cp:
    R4 = DM(TXXX)
    R5 = 1
    R7 = R4 AND R5
    DM(CONJ) = R7
    R7 = LSHIFT R4 BY -1
    R7 = R7 AND R5
    DM(SWAPIQ) = R7
    # ---- word 40: compressor
    R4 = DM(CMDTAB + 0x40)
    R4 = LSHIFT R4 BY -20
    R5 = 0xF
    R4 = R4 AND R5
    R5 = 10
    R4 = MIN(R4, R5)
    R5 = 1
    COMP(R4, R13)
    IF EQ R5 = PASS R13
    DM(COMPON) = R5
    I4 = R4
    MODIFY(I4, TXGMAX)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)
    MODIFY(I4, -(TXGMAX))
    DM(COMPL) = F5
    # ---- word 43: CW pitch 300 + 5 pp Hz; word 50 byte 1 side-tone level; word 59 monitor level
    R4 = DM(CMDTAB + 0x43)
    R4 = LSHIFT R4 BY -8
    R5 = 0x7F
    R4 = R4 AND R5
    R5 = R4 + R4
    R5 = R5 + R5
    R5 = R5 + R4                # 5 pp
    R4 = 300
    R5 = R5 + R4
    F4 = FLOAT R5
    F5 = 89478.4853             # 2^32 / 48000
    F4 = F4 * F5
    R4 = FIX F4
    DM(STST) = R4
    R4 = DM(CMDTAB + 0x50)      # side tone amplitude: 6.0 [I 12a58f] x trunc(0.7 x byte) / 255 [I 12a7f0..12a805]
    R4 = LSHIFT R4 BY -8
    R5 = 0xFF
    R4 = R4 AND R5
    F4 = FLOAT R4
    F5 = 0.7
    F4 = F4 * F5
    R4 = TRUNC F4
    F4 = FLOAT R4
    F5 = 0.023529412            # 6 / 255
    F4 = F4 * F5
    DM(STLEV) = F4
    R4 = DM(CMDTAB + 0x59)      # monitor: byte 0 / 255 x 2 [I 12ec0c, 12eaf7: 12fc30, 12eb26]
    R5 = 0xFF
    R4 = R4 AND R5
    F4 = FLOAT R4
    F5 = 0.0078431373           # 2 / 255
    F4 = F4 * F5
    DM(MONL) = F4
    # ---- word 61 bits 8..0: the DTCS code word: 12 data bits = 1 0 0 + the 9 bit code (bit 11 set), Golay (23,12) parity from x^11 + x^10 + x^6 + x^5 +
    # x^4 + x^2 + 1 = 0xC75 in bits 22..12, all 23 bits inverted when bit 9 is set [I 12f48a..12f4f9]; a new word 61 restarts the bit counters
    R4 = DM(CMDTAB + 0x61)
    R5 = 0x3FF
    R7 = R4 AND R5
    R8 = DM(DTLAST)
    COMP(R7, R8)
    IF EQ JUMP td_same
    DM(DTLAST) = R7
    DM(DTCNT) = R13
    DM(DTBIT) = R13
td_same:
    R5 = 0x1FF
    R1 = R4 AND R5
    R5 = 0x800
    R1 = R1 OR R5
    R9 = PASS R1                # the 12 data bits
    R12 = 0xC75
    R10 = 0x800
    LCNTR = 11, DO td_l UNTIL LCE
    R5 = R1 AND R10
    COMP(R5, R13)
    IF NE R1 = R1 XOR R12
td_l:
    R1 = R1 + R1
    R5 = R1 AND R10
    COMP(R5, R13)
    IF NE R1 = R1 XOR R12       # the 12th step has no shift
    R1 = LSHIFT R1 BY 12
    R1 = R1 OR R9
    R5 = LSHIFT R4 BY -9
    R7 = 1
    R5 = R5 AND R7
    COMP(R5, R13)
    IF NE R1 = NOT R1
    DM(DTCODE) = R1
    # ---- word 61: CTCSS tone index (bits 23..16, at most 51) [I 12f403]
    R4 = DM(CMDTAB + 0x61)
    R4 = LSHIFT R4 BY -16
    R5 = 0xFF
    R4 = R4 AND R5
    R5 = 51
    R4 = MIN(R4, R5)
    I4 = R4
    MODIFY(I4, TXCTCSS)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F4 = DM(0, I4)# half turns per 12 kHz sample = f / 6000 -> turns per 48 kHz frame = value / 8
    MODIFY(I4, -(TXCTCSS))
    F5 = 536870912.0            # 2^32 / 8
    F4 = F4 * F5
    R4 = FIX F4
    DM(CTSTEP) = R4
    # ---- word 57: VOX thresholds [I 12f703]
    R4 = DM(CMDTAB + 0x57)
    R5 = 0xFF
    R9 = LSHIFT R4 BY -8
    R9 = R9 AND R5              # byte 1
    R8 = LSHIFT R4 BY -16
    R8 = R8 AND R5              # byte 2
    F11 = FLOAT R9              # anti-VOX threshold x 24 [I 12f703..12f753]; this routine keeps R0 R2 R3 R6
    R7 = 6
    COMP(R9, R7)
    IF LT JUMP tv_a0
    R7 = 43
    COMP(R9, R7)
    IF GE JUMP tv_a2
    R1 = 0x38f29fa1
    R12 = 0x3a3bc918
    JUMP tv_a3
tv_a2:
    R1 = 0x389ab88f
    R12 = 0x3b2510c6
tv_a3:
    F11 = F11 * F1
    F11 = F11 + F12
    JUMP tv_a4
tv_a0:
    R11 = 0x3ab8e069
tv_a4:
    F12 = 24.0
    F11 = F11 * F12
    DM(VXC1) = F11
    F1 = FLOAT R8               # VOX level [I 12f741..12f769]
    R7 = 0xAB
    COMP(R8, R7)
    IF GE JUMP tv_b2
    R11 = 0x3a4309e9
    R12 = 0x3a8c4027
    F11 = F1 * F11
    F11 = F11 + F12
    JUMP tv_b3
tv_b2:
    R11 = 0x3c2a7798
    R12 = 0x3fd39a94
    F11 = F1 * F11
    F11 = F11 - F12
tv_b3:
    F1 = 0.99999
    F1 = MIN(F11, F1)
    F11 = 1.65
    F11 = F11 * F1
    DM(VXC0) = F11
    F11 = 1.485
    F11 = F11 * F1
    DM(VXC2) = F11
    R7 = 0
    R11 = 0xFF
    R12 = 1
    COMP(R8, R11)
    IF EQ R7 = PASS R12
    DM(VXOFF) = R7
    R7 = 0
    COMP(R9, R11)
    IF EQ R7 = PASS R12
    DM(VXAEN) = R7
    RTS

# ---- one frame ----------------------------------------------------------------------------------------------------
tx_sample:                      # -> R4 = 0: receiving; R4 != 0: transmitting / after it, F0 = TX monitor sample (word 59)
    R0 = TX_ENABLE
    COMP(R0, R13)
    IF NE JUMP txs_on
    CALL tx_stone               # (23E) TX_ENABLE = 0: the side tone only (word 00 bit 21), nothing else of the transmit path
    JUMP tx_none
txs_on:
    CALL tx_rdmic               # microphone (SPORT3 B R slot) every frame: the VOX detector never sleeps
    CALL tx_vox                 # class-0 bit 5
    CALL tx_stone               # side tone -> TONE_ST, class-0 bit 25
    R4 = DM(TXST)
    COMP(R4, R13)
    IF NE JUMP tx_run
    R4 = DM(BTSEL)              # (25O) receiving, word 00 bit 5: BT MOD (SPORT0 A L) read in receive too (VOX - one frame late -, level words
    COMP(R4, R13)               #   E6E / E6F); not on the transmit path (frame budget). bt_calc switches SPORT0 A off when the bit goes
    IF NE CALL bt_rd
    R5 = DM(TXREQ)
    COMP(R5, R13)
    IF NE JUMP tx_begin
    R5 = DM(TXFLG)              # TXFS up without a transmission (bit 23 shorter than a frame, or bit 22 set as well): drop it
    COMP(R5, R13)
    IF NE JUMP tx_cut
tx_none:
    R4 = PASS R13
    RTS

tx_begin:                       # bit 23 seen while receiving (the word handler has raised TXFS)
    R0 = DM(TXFLG)
    COMP(R0, R13)
    IF NE JUMP tb_f
    CALL tx_raise
tb_f:
    CALL ap_key                 # (27A) a key-up clears the playback of 7E 0D (src/apath.inc)
    I4 = TXD + 0x40             # filter states, rings, ramps: all cleared (two words per pass: TXD + 0x40 .. 0xBF)
    LCNTR = 64, DO tb_z UNTIL LCE
    DM(I4, M1) = R13
tb_z:
    DM(I4, M1) = R13
    F0 = 1.0
    DM(ALCG) = F0
    DM(CGAV) = F0
    DM(AGG) = F0                # (23S) limiter: no reduction at the key, envelope from zero (the first peak sets it)
    DM(AGGMIN) = F0
    DM(AGENV) = R13
    DM(AGHLD) = R13
    DM(MODMS) = R13
    DM(ALCRMIN) = F0            # (23U) per key: the ALC bound record, the blank counter, the after-blank peak, the low pass from rest
    DM(BLKN) = R13
    DM(MICPKB) = R13
    R4 = DM(BLCMIN)             # (23Y) this key's blank from the configuration: BLKZ = the minimum (fixed: the length), BLKE = an upper
    DM(BLKZ) = R4               # bound until the end is found (bl_set), BLWT = 1 unless there is no blank at all
    R5 = DM(BLCMAX)
    R7 = BL_RAMP
    R7 = R5 + R7
    R8 = 1
    COMP(R5, R13)
    IF EQ R7 = PASS R13
    COMP(R5, R13)
    IF EQ R8 = PASS R13
    DM(BLKE) = R7
    DM(BLWT) = R8
    DM(BLQN) = R13
    DM(BLPK) = R13
    DM(BLUSED) = R13
    F4 = DM(MICMEAN)            # the codec's own DC (raw mean over ~0.5 s of receive)
    DM(BLDC0) = F4
    DM(TXZI) = R13
    DM(TXZQ) = R13
    CALL lp_clr
    DM(GTENV) = R13             # (23W) per key: the gate closed, its envelope from 0; no mic-release mute (bit 1 of the 7E 07 word cleared)
    DM(GTOPEN) = R13
    F0 = 0.17782794
    DM(GTG) = F0
    DM(MMUTE) = R13
    F0 = 1.0
    DM(MMG) = F0
    DM(MDLF) = R13              # (25C) the mic delay line sends 0 until it holds MDL_N frames of this key
    DM(PSY) = R13               # (25D) per key: the PTT-step detector at rest, no PTT-step mute
    DM(PSY2) = R13
    DM(PSM) = R13
    DM(PSQ) = R13
    DM(PSN) = R13
    DM(PSPK) = R13
    F4 = DM(BLDC0)              # (25D) the DC reference from the receive mean
    DM(PSDC) = F4
    DM(PSZ1) = F4               # (25D) the arming low pass from the receive mean, not armed
    DM(PSZ2) = F4
    DM(PSZP) = F4
    DM(PSCN) = R13
    DM(PSAR) = R13
    R4 = DM(GTW)
    R5 = 0xFFFD
    R4 = R4 AND R5
    DM(GTW) = R4
    R0 = 0x024189F0             # (23K) as ICOM: first the configuration with both channels off (0x024189F0 = ICOM's SPCTL2 [I 12d701]),
    DM(SPCTL2) = R0             # then both enables in one write [I 12d790..12d797: |= SPEN_A | SPEN_B (+ its DMA bits)]
    R0 = 0x034189F1             # SPORT2 A on: SPCTL2 as written in start (B, 32-bit I2S transmit) + SPEN_A [D hwr.txt 23084] + (23I) FS_BOTH (bit 22):
                                # "Reserved (=1) if both channels" in I2S [D HWR table 11-9]; ICOM's SPCTL2 = 0x024189F0 has it. 23H enabled A
                                # beside B without it - keyed, the core hung in the next TXSP2A write (radio 2026-12-10)
    DM(SPCTL2) = R0
    DM(TXSP2B) = R13            # (25K) SPORT2 B (the speaker) gets A's slack: with FS_BOTH an EMPTY B at a frame start suppresses the whole
    DM(TXSP2B) = R13            # SPORT2 frame, DFX_TXIF included (see SPK_PRE). The enable write above flushed B: one zero frame into its
    DM(SPK_H) = R13             # hardware buffer at once, SPK_PRE more in the speaker ring; the old queue (its L / R pairing ended with the
    I4 = SPK_Q                  # flush) is dropped. (27E) SPK_PRE = 4: a loop of 8 zero words (25K: 3 frames, six stores) - the same six
    LCNTR = SPK_PRE, DO tb_sq UNTIL LCE   #   instructions, so every routine after this keeps its address
    DM(I4, M1) = R13
tb_sq:
    DM(I4, M1) = R13
    NOP
    NOP
    R0 = 2 * SPK_PRE
    DM(SPK_N) = R0
    R0 = 0x000189F1             # IC301 SDTO: SPORT0 A
    DM(T_SPCTL0) = R0
    R0 = 0x010189F0             # DCR_PLAY: SPORT5 B
    DM(T_SPCTL5) = R0
    DM(TQN) = R13               # (23I) the first frame: two zero words (Q, I), through the queue
    DM(TQH) = R13               # (25G) the ring from its start, the slack watch of this key from zero
    DM(TQSTV) = R13
    DM(TQSPH) = R13
    DM(TQFMX) = R13
    DM(TQFPH) = R13
    DM(BZMX) = R13
    DM(BZ80) = R13
    DM(BZ100) = R13
    DM(TQREM) = R13
    R1 = 0xFFFF
    DM(TQNMN) = R1
    R1 = EMUCLK
    DM(TQFT0) = R1
    DM(TQACT) = M1
    DM(TQSTK) = R13
    DM(TQOUT) = R13             # (23K) key-time diagnostics (debug words E0000013..1A)
    DM(MICPK) = R13             # (23M)
    DM(TQPRG) = R13
    DM(TQKEYF) = R13
    DM(TQOUT1) = R13
    DM(TQSP2) = R13
    DM(TQNMAX) = R13
    DM(TQEMP) = R13             # (23a) per key
    R1 = DM(SPCTL2)
    DM(TQSP2K) = R1
    R1 = DM(0x2430)             # SRU_CLK0 (SPORT0..5 clock), SRU_FS0, SRU_PIN0 (DAI_P01..P04 sources), SRU_PBEN0
    DM(TQSRU) = R1
    R1 = DM(0x2450)
    DM(TQSRU + 1) = R1
    R1 = DM(0x2460)
    DM(TQSRU + 2) = R1
    R1 = DM(0x2478)
    DM(TQSRU + 3) = R1
    R1 = 0
    R2 = 0
    CALL tq_put2
    R1 = 0                      # (25G) TQ_PRE more zero frames: the SPORT is always a frame or two ahead of the core
    R2 = 0
    CALL tq_put2
    R1 = 0
    R2 = 0
    CALL tq_put2
    R0 = 0x20000000             # class 2 status word, COMP meter 0
    DM(LK_STATUS) = R0
    R0 = 2
    DM(TXST) = R0
    R4 = 1
    F0 = PASS F13
    RTS

tx_stop:                        # bit 23 fell (or 22 rose): the chain stops, zero words [I 12e90a], class 1 status, SPORT0 A / 5 B off
    DM(TXZI) = R13              # (23Y)
    DM(TXZQ) = R13
    R1 = 0
    R2 = 0
    CALL tq_put2
    R4 = DM(LK_CL0)
    R4 = BCLR R4 BY 15
    DM(LK_CL0) = R4
    DM(T_SPCTL0) = R13
    DM(T_SPCTL5) = R13
    R0 = 0x10000000
    DM(LK_STATUS) = R0
    R0 = 4
    DM(TXST) = R0
    DM(TXTAIL) = R13
    DM(TXRXZ) = R13
    R4 = 1
    F0 = PASS F13
    RTS

tx_cut:                         # TXFS dropped without a transmission
    CALL tx_drop
    R0 = RXZ_FRAMES
    DM(TXRXZ) = R0
    R0 = 4
    DM(TXST) = R0
    R4 = 1
    F0 = PASS F13
    RTS

tx_drop:                        # SPORT2 A off (flushes its buffer), TXFS low, the other two lines back as they were [I 12d0d3..12d0e6]
    DM(TQN) = R13               # (23I) nothing waits any more
    DM(TQACT) = R13             # (25G) the slack watch stops (its values stay for the debug words until the next key)
    DM(TQH) = R13
    R0 = 0x020189F0             # (23K) both channels off first (ICOM clears the enables before a new configuration [I 12d7df..12d7e6]),
    DM(SPCTL2) = R0             # then B alone again with the receive value of start (dsp_rx.asm)
    R0 = 0x030189F0
    DM(SPCTL2) = R0
    DM(SPK_N) = R13             # (25K) the flush ended the speaker queue's L / R pairing (25K keeps it filled while transmitting): a fresh
    DM(TXSP2B) = R13            # zero frame into B, the queue from empty (an odd queue left here would swap the speaker's L / R for good)
    DM(TXSP2B) = R13
    BIT CLR FLAGS T_FLG_TXFS
    R0 = DM(TXFSAV)
    R1 = T_FLG_THRU
    R1 = R0 AND R1
    COMP(R1, R13)
    IF EQ JUMP td_1
    BIT SET FLAGS T_FLG_THRU
td_1:
    R1 = T_FLG_ATT
    R1 = R0 AND R1
    COMP(R1, R13)
    IF EQ JUMP td_2
    BIT SET FLAGS T_FLG_ATT
td_2:
    DM(TXFLG) = R13
    RTS

tx_run:
    R7 = EMUCLK                 # (25G) transmitting: the frame pass starts here (bz_watch measures to the end of the panorama slice), PHASE 1 =
    DM(BZT0) = R7               # the frame, and SPORT2 A refilled before this frame's work (the long stretch: link, slice, sample up to tz_w)
    R7 = 1
    DM(PHASE) = R7
    CALL tq_flush
    CALL spk_flush              # (25K) and SPORT2 B (the speaker) as well: with FS_BOTH its empty buffer stops DFX_TXIF too (SPK_PRE)
    R4 = DM(TXST)
    R7 = 2
    COMP(R4, R7)
    IF NE JUMP tx_tail
    R5 = DM(TXREQ)
    COMP(R5, R13)
    IF EQ JUMP tx_stop
    R5 = DM(TXAGE)              # (23) refresh time-out: no word 00 for TX_REFRESH frames -> stop, latched until the next word 00
    R5 = R5 + 1
    DM(TXAGE) = R5
    R7 = TX_REFRESH
    COMP(R5, R7)
    IF LT JUMP tr_age
    R5 = 1
    DM(TXTO) = R5
    DM(TXREQ) = R13
    R5 = DM(TXNTO)
    R5 = R5 + 1
    DM(TXNTO) = R5
    JUMP tx_stop
tr_age:
    CALL tx_inputs
    R4 = DM(BLKC)               # per block (4 frames): word 22 changes, hold-off [I 12e4ac is called once per block]
    COMP(R4, R13)
    IF NE JUMP tr_nb
    CALL tx_block
tr_nb:
    R4 = DM(BLKC)
    R4 = R4 + 1
    R5 = 3
    R4 = R4 AND R5
    DM(BLKC) = R4
    R4 = DM(TXMT)               # status every 480 frames
    R4 = R4 + 1
    DM(TXMT) = R4
    R5 = 480
    COMP(R4, R5)
    IF LT JUMP tr_ns
    DM(TXMT) = R13
    CALL tx_meter
tr_ns:
    R4 = DM(MODEC)
    R5 = 2
    COMP(R4, R5)
    IF NE JUMP tr_nocw
    CALL tx_cw                  # CW: envelope x 0.37733 on slot 0, slot 1 = 0, no ramp, no limiter [I 12eda2]
    F1 = PASS F13
    DM(MONS) = F13
    JUMP tz_out
tr_nocw:
    CALL tx_ramp                # F2 = RF ramp (word 00 bit 4)
    R4 = DM(TXMM)               # ---- source
    R5 = 2
    COMP(R4, R5)
    IF EQ JUMP tz_iq
    F0 = DM(IN_MICH)            # (23S) the DC-blocked microphone (was IN_MIC: the codec's DC 0.017 FS went into the mix)
    F1 = 2.0                    # (23W) make-up for the codec's mic amp 6 dB lower (+12 dB): the 23U drive; float, cannot overflow
    F0 = F0 * F1
    R4 = DM(BTON)               # (25O) BT MOD in the mix (word 00 bit 5, or word 01 bit 10 clear): MIC1 x M1F + BT MOD, then the same chain;
    COMP(R4, R13)               #   BTON = 0: exactly the chain before 25O
    IF NE CALL bt_mix
    CALL tx_gate                # (23W) noise gate, mic-release mute
    R4 = DM(TEQ + 0x18)         # (23W) transmit equalizer (7E 08), the mic term only; off / all 0 dB: not run (bit exact)
    COMP(R4, R13)
    IF EQ JUMP tr_neq
    I1 = TEQ
    I2 = TEQ + 0x10
    CALL bq3
tr_neq:
    F1 = DM(GM)                 # ((25O) with BT MOD in the mix GM = word 58 byte 0 x 4 / 128 without the bit-2 zero: tx_recalc, bt_calc)
    R4 = DM(AP_MR)              # (27A) the microphone tap (7E 0C): with a source other than the mic mix, the mic mix's own gain (src/apath.inc)
    COMP(R4, R13)
    IF NE CALL ap_gmc
    F0 = F0 * F1
    R4 = DM(BLKN)               # (23U) start-of-key blank: the microphone term 0 for BLKZ frames, then a 10 ms linear rise
    R6 = DM(BLKE)               # (0 with mm = 0: no blank and no rise at all, exactly 23S)
    COMP(R4, R6)
    IF GE JUMP tr_nbl
    R4 = R4 + 1
    DM(BLKN) = R4
    R7 = DM(BLWT)               # (23Y) the end not found yet (adaptive: the codec input not settled; fixed: BLKN < the length)
    COMP(R7, R13)
    IF EQ JUMP tr_blr
    CALL bl_set
    F0 = PASS F13
    JUMP tr_nbl
tr_blr:
    R5 = DM(BLKZ)
    R4 = R4 - R5                # frames into the rise (<= 0: still blank)
    F1 = FLOAT R4
    F2 = 0.0020833333           # 1 / BL_RAMP
    F1 = F1 * F2
    F1 = MAX(F1, F13)
    F0 = F0 * F1
tr_nbl:
    CALL tx_pstep               # (25D) the PTT-step detector on the raw codec sample (before the line: its 30 ms are the lookahead)
    CALL tx_mdly                # (25C) the mic delay line (25D: 30 ms), then the mic-release mute on its output
    CALL tx_mmute
    R4 = DM(AP_MQ)              # (27A) the microphone term -> DCX_REC (7E 0C); 0 for the modulator unless the source is the mic mix;
    COMP(R4, R13)               #   (27C) or the recorder: the modulation sum (src/apath.inc ap_tsel; both off: the 3 instructions of 27A)
    IF NE CALL ap_tsel
    F2 = DM(IN_USB)
    F3 = DM(GU)
    F2 = F2 * F3
    F0 = F0 + F2
    F2 = DM(IN_PL)
    F3 = DM(GD)
    F2 = F2 * F3
    F0 = F0 + F2
    F2 = DM(IN_PR)
    F3 = DM(GP)
    F2 = F2 * F3
    F0 = F0 + F2
    R4 = DM(TXMM)               # (23M) 7E 02 03 xx: DEBUG source, an internal 1 kHz tone of 0.25 instead of every input (USB: the RF
    R5 = 3                      # 1 kHz above the carrier; |z| = 0.25 x 0.70087 = 0.175, under the SSB ceiling 0.2645) - proves
    COMP(R4, R5)                # modulator -> DFX_TXIF -> FPGA -> RF without the microphone
    IF NE JUMP tr_ntt
    R4 = DM(TXXX)               # (23a) 7E 02 03 xx bit 2: TWO-TONE 700 + 1900 Hz, 0.125 each (-6 dB each: PEP = the 1 kHz tone's 0.25)
    R5 = 4
    R4 = R4 AND R5
    COMP(R4, R13)
    IF NE JUMP tr_tt2
    R10 = DM(TTPH)
    R9 = 89478485               # 1000 x 2^32 / 48000
    R10 = R10 + R9
    DM(TTPH) = R10
    CALL tx_nco                 # F12 = sin
    F0 = 0.25
    F0 = F0 * F12
    JUMP tr_ntt
tr_tt2:
    R10 = DM(TTPH)
    R9 = 62634940               # 700 x 2^32 / 48000
    R10 = R10 + R9
    DM(TTPH) = R10
    CALL tx_nco
    F0 = 0.125
    F0 = F0 * F12
    DM(TTSV) = F0
    R10 = DM(TTPH2)
    R9 = 170009122              # 1900 x 2^32 / 48000
    R10 = R10 + R9
    DM(TTPH2) = R10
    CALL tx_nco
    F0 = 0.125
    F0 = F0 * F12
    F1 = DM(TTSV)
    F0 = F0 + F1
tr_ntt:
    F1 = DM(SOFTG)              # audio soft start: +1/240 per sample up to 1.0 [I 12e5cf]
    F2 = 0.0041666667
    F1 = F1 + F2
    F2 = 1.0
    F1 = MIN(F1, F2)
    DM(SOFTG) = F1
    F0 = F0 * F1
    CALL tx_comp                # speech compressor
    R4 = DM(MODEC)
    R5 = 5
    COMP(R4, R5)
    IF EQ JUMP tr_fmf
    I1 = DM(HPLP)               # band pass
    I2 = BQST
    CALL bq4
    JUMP tr_cta
tr_fmf:                         # FM: ICOM's high pass, then the pre-emphasis [I 12e610, 12e7ed]
    I1 = TXFMHP
    I2 = FMHS
    CALL bq4
    R4 = DM(FMPRE)
    COMP(R4, R13)
    IF EQ JUMP tr_cta
    I1 = TXFMPE
    I2 = FMPS
    CALL bq4
tr_cta:                         # (23S) peak limiter / AGC into the modulator, the mic mix only (TXMM = 0); see AGENV at the head
    R4 = DM(TXMM)
    COMP(R4, R13)
    IF NE JUMP tr_ctm
    F4 = ABS F0
    F5 = DM(AGENV)
    COMP(F4, F5)
    IF LT JUMP lm_rl
    F5 = PASS F4                # a new peak: envelope = |x|, hold again
    R6 = AG_HOLD
    DM(AGHLD) = R6
    JUMP lm_st
lm_rl:
    R6 = DM(AGHLD)
    R6 = R6 - 1
    IF LT JUMP lm_dc
    DM(AGHLD) = R6              # holding: envelope unchanged
    JUMP lm_g
lm_dc:
    F6 = 0.99993056             # exp(-1 / (0.3 s x 48000)): 300 ms release
    F5 = F5 * F6
lm_st:
    DM(AGENV) = F5
lm_g:
    R7 = DM(MODEC)              # target: SSB (class 0 / 1) -4 dB of the PEP ceiling (23U; 23S: -3 dB), else -3 dB of 1.0
    R8 = 1
    COMP(R7, R8)
    F6 = 0.70795
    F7 = DM(CSLT)               # (23U) 0.23808 = 0.63096 x 0.37733: 1 dB more room for the low pass's ringing + the analytic envelope (txcheck txbw: E5F); (27E) + the CESSB level while CESSB runs (src/cessb.inc)
    IF LE F6 = PASS F7
    F7 = 1.0
    COMP(F5, F6)
    IF LE JUMP lm_one
    F7 = RECIPS F5              # 1 / env, two Newton steps
    F8 = 2.0
    F4 = F5 * F7
    F4 = F8 - F4
    F7 = F7 * F4
    F4 = F5 * F7
    F4 = F8 - F4
    F7 = F7 * F4
    F7 = F7 * F6                # T / env (< 1)
lm_one:
    F0 = F0 * F7
    DM(AGG) = F7
    F4 = DM(AGGMIN)
    F4 = MIN(F4, F7)
    DM(AGGMIN) = F4
    R7 = DM(MODEC)              # (23U) SSB: the steep low pass AFTER the limiter (TXLPF set of 7E 06, 0 = none); the limiter's splatter and
    R8 = 1                      # whatever the 2900 Hz band pass let through end here
    COMP(R7, R8)
    IF GT JUMP lm_nlp
    R8 = DM(TBSET)
    COMP(R8, R13)
    IF EQ JUMP lm_nlp
    I1 = R8
    I2 = LPST
    CALL bq4
lm_nlp:
    R7 = DM(MODEC)              # modulator input mean square re the mode's full scale (E000005A)
    R8 = 1
    COMP(R7, R8)
    F4 = 1.0
    F5 = 2.6501995              # 1 / 0.37733
    IF LE F4 = PASS F5
    F4 = F4 * F0
    F4 = F4 * F4
    F5 = DM(MODMS)
    F4 = F4 - F5
    F6 = 4.1666667e-5           # 1 / 24000
    F4 = F4 * F6
    F5 = F5 + F4
    DM(MODMS) = F5
tr_ctm:
    DM(MONS) = F0
    R4 = DM(CTON)               # CTCSS tone added to the audio [I 12ea91: 12f64f]
    COMP(R4, R13)
    IF EQ JUMP tr_dtc
    R10 = DM(CTPH)
    R9 = DM(CTSTEP)
    R10 = R10 + R9
    DM(CTPH) = R10
    F4 = F0
    CALL tx_nco
    F0 = PASS F4
    F4 = DM(CTAMP)
    F12 = F12 * F4
    F0 = F0 + F12
tr_dtc:
    R4 = DM(DTON)               # DTCS tone added to the audio [I 12ea91: 12f41d]
    COMP(R4, R13)
    IF NE CALL tx_dtcs
tr_mod:
    R4 = DM(MODEC)              # ---- modulator
    R5 = 2
    COMP(R4, R5)
    IF LT JUMP tm_ssb
    R5 = 3
    COMP(R4, R5)
    IF EQ JUMP tm_rtty
    R5 = 4
    COMP(R4, R5)
    IF EQ JUMP tm_am
    R5 = 5
    COMP(R4, R5)
    IF EQ JUMP tm_fm
    R5 = 6
    COMP(R4, R5)
    IF EQ JUMP tm_car
    DM(MONS) = F13              # 7: no output
    F0 = PASS F13
    F1 = PASS F13
    JUMP tz_alc
tz_iq:                          # mm = 2: DCR_PLAY is the baseband (L = Q, R = I)
    F0 = DM(IN_PR)
    F1 = DM(IN_PL)
    DM(MONS) = F13
    JUMP tz_alc
tm_ssb:                         # polyphase all-pass Hilbert pair: I = chain 0 (x), Q = chain 1 (x) delayed by one sample
    DM(TXX) = F0
    I1 = TXAPC
    I2 = HSTI
    CALL tx_hil
    DM(TXY) = F0
    F0 = DM(TXX)
    I1 = TXAPC + 5
    I2 = HSTQ
    CALL tx_hil
    F1 = DM(QDEL)
    DM(QDEL) = F0
    F2 = DM(SSBS)
    F1 = F1 * F2
    F0 = DM(TXY)
    JUMP tz_alc
tm_car:                         # plain carrier: level CARLEV while KEYB (through the ramp)
    F0 = DM(CARLEV)
    R7 = DM(KEYB)
    COMP(R7, R13)
    IF EQ F0 = PASS F13
    F1 = PASS F13
    DM(MONS) = F13
    JUMP tz_alc
tm_am:                          # 0.5 (1 + m x), |m x| <= 1 [I 12ecc2: b8d82 = 0.5]
    F1 = 1.0
    F0 = CLIP F0 BY F1
    F0 = F0 + F1
    F1 = 0.5
    F0 = F0 * F1
    F1 = PASS F13
    JUMP tz_alc
tm_fm:                          # 0.37733 exp(j phi), phi += x DEVK, |x| <= 1
    F1 = 1.0
    F0 = CLIP F0 BY F1
    F1 = DM(DEVK)
    F0 = F0 * F1
    R7 = FIX F0
    R8 = DM(FPH)
    R8 = R8 + R7
    DM(FPH) = R8
    R10 = PASS R8
    CALL tx_nco
    F1 = 0.37733                # [I 12ee75: R13 = 0x3ec18937]
    F0 = F11 * F1
    F1 = F12 * F1
    JUMP tz_alc
tm_rtty:                        # FSK: the frequency step follows RTGT through a one-pole smoother (1/32)
    F4 = DM(RTGT)
    F5 = DM(RCUR)
    F6 = F4 - F5
    F7 = 0.03125
    F6 = F6 * F7
    F5 = F5 + F6
    DM(RCUR) = F5
    R7 = FIX F5
    R8 = DM(RPH)
    R8 = R8 + R7
    DM(RPH) = R8
    R10 = PASS R8
    CALL tx_nco
    F7 = 0.37733                # (23) ICOM's RTTY carrier amplitude 0x3ec18937 [I 12efd5] (was 1.0 [G]: 8.5 dB too high)
    F0 = F11 * F7
    F1 = F12 * F7
    DM(MONS) = F13
tz_alc:
    CALL cs_alc                 # (27E) CESSB when it runs (src/cessb.inc), then the limiter tx_alc, 16 frames late
    F5 = DM(RAMPS)              # (23a: the shaped ramp) RF ramp x 0.70795 x 0.99 [I 12e4ac, 12e53c]
    F6 = 0.70087
    F5 = F5 * F6
    F0 = F0 * F5
    F1 = F1 * F5
tz_out:
    R7 = DM(TXATTON)            # (23G) 7E 05: the output attenuation, only when set (0 dB: nothing is multiplied)
    COMP(R7, R13)
    IF EQ JUMP tz_an
    F7 = DM(TXATT)
    F0 = F0 * F7
    F1 = F1 * F7
tz_an:
    R7 = DM(CONJ)
    COMP(R7, R13)
    IF EQ JUMP tz_nc
    F1 = -F1
tz_nc:
    DM(TXZI) = F0               # (23Y) the panorama's transmit source (scope.inc sc_tap): exactly what goes to DFX_TXIF, z = I + jQ
    DM(TXZQ) = F1
    R8 = 31
    R0 = TRUNC F0 BY R8         # I (truncated, as ICOM's)
    R1 = TRUNC F1 BY R8         # Q
    R2 = 0xFFFFFF00
    R0 = R0 AND R2
    R1 = R1 AND R2
    R7 = DM(SWAPIQ)
    COMP(R7, R13)
    IF EQ JUMP tz_w
    R2 = PASS R0
    R0 = PASS R1
    R1 = PASS R2
tz_w:
    R4 = EMUCLK                 # (23a) slack watch (debug E0000067): the largest time between two transmit frames' DFX_TXIF words in this key
    R7 = DM(TQT0)               # (core cycles; a frame = 5120: a gap of 2 x 5120 means a frame came out a whole frame late), after the first
    DM(TQT0) = R4               # 1 ms; bit 31 = DERR_A (SPORT2 A underflow: the last word went out again - a glitch on the air) in this key
    R4 = R4 - R7
    R7 = DM(TQKEYF)
    R8 = 48
    COMP(R7, R8)
    IF LT JUMP tz_w1
    R7 = DM(TQEMP)
    R8 = 0x3FFFFFFF              # (25K) bits 29..0 the gap, 30 DERR_B, 31 DERR_A
    R9 = R7 AND R8
    R9 = MAX(R9, R4)
    R8 = 0xC0000000
    R7 = R7 AND R8
    R7 = R7 OR R9
    R4 = DM(SPCTL2)
    R8 = 0x04000000             # (25K) DERR_B: SPORT2 B (the speaker) ran empty - with FS_BOTH that frame's DFX_TXIF went out as 0 -> bit 30
    R8 = R4 AND R8
    COMP(R8, R13)
    IF EQ JUMP tz_wb
    R8 = 0x40000000
    R7 = R7 OR R8
tz_wb:
    R8 = 0x20000000             # DERR_A
    R4 = R4 AND R8
    COMP(R4, R13)
    IF EQ JUMP tz_w0
    R8 = 0x80000000
    R7 = R7 OR R8
tz_w0:
    DM(TQEMP) = R7
tz_w1:
    DM(SC_FR) = M1              # (23a) a transmit frame was just queued: sc_work may take ONE slice now (scope.inc)
    R2 = PASS R0                # (23) L = Q first, then R = I: ICOM's program on the link (fpga/SPEC.md 4.2, run 2026-11-23: a USB
    CALL tq_put2                # 1 kHz tone comes out as R + jL at +1000 Hz), the same order as DFR_RXIF (L = Q, R = I, proven on the radio)
    R4 = DM(TQKEYF)             # (23K) diagnostics: frames since the key; at 48 (1 ms) the words out so far and SPCTL2
    R4 = R4 + 1
    DM(TQKEYF) = R4
    R7 = 48
    COMP(R4, R7)
    IF NE JUMP tz_k1
    R4 = DM(TQOUT)
    DM(TQOUT1) = R4
    R4 = DM(SPCTL2)
    DM(TQSP2) = R4
    R4 = DM(T_SPCTL3)           # (23O)
    DM(SP3K1) = R4
tz_k1:
    R4 = DM(TQN)
    R7 = DM(TQNMAX)
    R7 = MAX(R4, R7)
    DM(TQNMAX) = R7
    R7 = DM(TQKEYF)             # (25G) the fewest words left in the ring after a frame was queued (from 1 ms after the key)
    R8 = 48
    COMP(R7, R8)
    IF LT JUMP tz_k2
    R7 = DM(TQNMN)
    R7 = MIN(R4, R7)
    DM(TQNMN) = R7
tz_k2:
    # (23K) watchdog on PROGRESS: a frame with >= 4 words waiting and not one word out since the previous frame counts; any word
    # out restarts the count. (23I counted every frame with a backlog: a SPORT that started a few frames late kept a standing
    # backlog of 4..6 words for good while shifting 2 a frame - radio 2026-12-13, 23J: TXERR after 10 ms, E0000012 01000001)
    R5 = DM(TQSTK)
    R5 = R5 + 1
    R8 = DM(TQOUT)
    R9 = DM(TQPRG)
    DM(TQPRG) = R8
    COMP(R8, R9)
    IF NE R5 = PASS R13
    R7 = 4
    COMP(R4, R7)
    IF LT R5 = PASS R13
    DM(TQSTK) = R5
    R7 = TQ_STUCK
    COMP(R5, R7)
    IF LT JUMP tz_ok
    R4 = 1                      # leave the transmission, latched like the refresh time-out until the next word 00
    DM(TXERR) = R4
    DM(TXTO) = R4
    DM(TXREQ) = R13
    JUMP tx_stop
tz_ok:
    F0 = DM(MONS)               # TX monitor: word 59 byte 0 / 255 x 2 [I 12ec0c]
    F4 = DM(MONL)
    F0 = F0 * F4
    F4 = 0.9
    F0 = CLIP F0 BY F4
    R4 = 1
    RTS

tx_tail:                        # after the transmission: zero words until TXFS is dropped, then the receiver stays zeroed for 24 blocks
    R5 = DM(TXREQ)
    COMP(R5, R13)
    IF EQ JUMP tl_go
    R5 = DM(TXFLG)              # a new transmission while the tail runs
    COMP(R5, R13)
    IF EQ CALL tx_raise
    DM(TXST) = R13
    JUMP tl_end
tl_go:
    R5 = DM(TXFLG)
    COMP(R5, R13)
    IF EQ JUMP tl_rx
    R1 = 0
    R2 = 0
    CALL tq_put2
    R4 = DM(TXTAIL)
    R4 = R4 + 1
    DM(TXTAIL) = R4
    R5 = DM(CMDTAB + 0x00)      # the first frame with bit 22 set drops TXFS [I 12d0d3 in the receive chain], at the latest after DROP_FRAMES [G]
    R5 = LSHIFT R5 BY -22
    R7 = 1
    R5 = R5 AND R7
    COMP(R5, R13)
    IF NE JUMP tl_drop
    R5 = DROP_FRAMES
    COMP(R4, R5)
    IF LT JUMP tl_end
tl_drop:
    CALL tx_drop
    R0 = RXZ_FRAMES
    DM(TXRXZ) = R0
    JUMP tl_end
tl_rx:
    R4 = DM(TXRXZ)
    R4 = R4 - 1
    DM(TXRXZ) = R4
    IF GT JUMP tl_end
    DM(TXST) = R13
    CALL tx_recalc              # the words that came in meanwhile
    R4 = PASS R13
    F0 = PASS F13
    RTS
tl_end:
    R4 = 1
    F0 = PASS F13
    RTS

# ---- helpers ------------------------------------------------------------------------------------------------------
tx_block:                       # once per block of 4 frames [I 12e4ac: hold-off and mode watch]
    R4 = DM(CMDTAB + 0x22)
    R5 = 0xF
    R5 = R4 AND R5              # word 22 bits 3..2 and 1..0 combined [I 12e4fb..12e504]
    R7 = DM(HOLDL)
    COMP(R5, R7)
    IF EQ JUMP txb_a
    DM(HOLDL) = R5
    R7 = 490                    # 0x1EA [I 12e50c]
    DM(HOLDN) = R7
txb_a:
    R5 = LSHIFT R4 BY -16       # TX mode code changed: ramp restarts at 0 [I 12e4eb..12e4f8]
    R7 = 0xFF
    R5 = R5 AND R7
    R7 = DM(RMODE)
    COMP(R5, R7)
    IF EQ JUMP txb_b
    DM(RMODE) = R5
    DM(RAMP) = R13
txb_b:
    R7 = DM(HOLDN)              # this block's ramp uses the value before the decrement [I 12e514..12e51c]
    DM(HOLDE) = R7
    COMP(R7, R13)
    IF LE RTS
    R7 = R7 - 1
    DM(HOLDN) = R7
    RTS

tx_ramp:                        # RF output ramp, one step per sample [I 12e52b..12e570]: F2 = ramp; class-0 bit 15
    R4 = DM(CMDTAB + 0x00)
    R4 = LSHIFT R4 BY -4
    R5 = 1
    R4 = R4 AND R5              # bit 4
    R7 = DM(HOLDE)
    F2 = DM(RAMP)
    COMP(R4, R13)
    IF EQ JUMP rp_dn
    COMP(R7, R13)
    IF NE JUMP rp_dn
    F3 = DM(RUP)
    F4 = 1.0
    F5 = F4 - F3
    COMP(F5, F2)
    IF LT JUMP rp_one
    F2 = F2 + F3
    JUMP rp_st
rp_one:
    F2 = PASS F4
    JUMP rp_st
rp_dn:                          # (23a) always 2.6e-3 = 8 ms (ICOM: 5.95e-3 = 3.5 ms once the hold-off is over [I 12e52b..12e531]) and
    R8 = 0x3b2aaaaa             # applied as smoothstep(RAMP) = r^2 (3 - 2 r): an S-shaped fall without a corner at 1 or 0 (radio v22: a
    F2 = F2 - F8                # "peak" on the analyzer at the un-key = the linear 3.5 ms fall cut by the T/R switch)
    F2 = MAX(F2, F13)
    DM(RAMP) = F2
    F4 = F2 + F2
    F5 = 3.0
    F4 = F5 - F4
    F4 = F4 * F2
    F4 = F4 * F2
    DM(RAMPS) = F4
    JUMP rp_cl
rp_st:
    DM(RAMP) = F2
    DM(RAMPS) = F2
rp_cl:
    R4 = DM(LK_CL0)             # class-0 bit 15 while the ramp is above 0 [I 12e574..12e580]
    R5 = BCLR R4 BY 15
    R7 = BSET R4 BY 15
    COMP(F2, F13)
    IF GT R5 = PASS R7
    DM(LK_CL0) = R5
    RTS

tx_cw:                          # CW: envelope (linear steps, word 22 bits 5..4) x 0.37733 -> F0; class-0 bit 15 [I 12eda2..12ee64]
    F2 = DM(CWENV)
    R4 = DM(KEYB)
    COMP(R4, R13)
    IF EQ JUMP cw_dn
    F3 = DM(CWUP)
    F4 = 0.9999999
    F5 = F4 - F3
    COMP(F2, F5)
    IF GE JUMP cw_one
    F2 = F2 + F3
    JUMP cw_st
cw_one:
    F2 = PASS F4
    JUMP cw_st
cw_dn:
    F3 = DM(CWDN)
    F2 = F2 - F3
    F2 = MAX(F2, F13)
cw_st:
    DM(CWENV) = F2
    R4 = DM(LK_CL0)
    R5 = BCLR R4 BY 15
    R7 = BSET R4 BY 15
    COMP(F2, F13)
    IF GT R5 = PASS R7
    DM(LK_CL0) = R5
    F1 = 0.37733                # [I 12ee02: 0x3ec18937]
    F0 = F2 * F1
    F1 = 0.70087                # x 0.70795 x 0.99
    F0 = F0 * F1
    RTS

tx_stone:                       # side tone: pitch word 43, level word 50 byte 1, keyed by word 00 bit 21 [I 12a53b..12a58f, 12a60c];
    R4 = DM(CMDTAB + 0x00)      # envelope in linear steps by word 22 bits 5..4 (2 / 4 / 6 / 8 ms); TONE_ST = the sample, class-0 bit 25
    R4 = LSHIFT R4 BY -21
    R5 = 1
    R4 = R4 AND R5
    F2 = DM(STENV)
    F3 = DM(STSTEP)
    COMP(R4, R13)
    IF NE JUMP st_up
    COMP(F2, F13)               # (23E) key up and the envelope at 0: nothing sounds (it runs every frame in every variant now:
    IF GT JUMP st_dn            # 10 instructions instead of ~40 while idle; +0.0 added = the audio unchanged)
    DM(TONE_ST) = R13
    DM(TONE_U) = R13
    RTS                         # ((25O) TONE_B: 0.0 already, from the last frame with the envelope at 0)
st_up:
    F2 = F2 + F3
    F4 = 1.0
    F2 = MIN(F2, F4)
    JUMP st_c
st_dn:
    F2 = F2 - F3
    F2 = MAX(F2, F13)
st_c:
    DM(STENV) = F2
    R4 = DM(LK_CL0)
    R5 = BCLR R4 BY 25
    R7 = BSET R4 BY 25
    COMP(F2, F13)
    IF GT R5 = PASS R7
    DM(LK_CL0) = R5
    R10 = DM(STPH)
    R9 = DM(STST)
    R10 = R10 + R9
    DM(STPH) = R10
    CALL tx_nco
    F0 = F12 * F2
    F4 = DM(STLEVU)             # (23E) the word-51 mixer's share (USB AF) [I 12a7f0..: vector 1, p2 = trunc(0.7 x word 51 byte 1)]
    F4 = F0 * F4
    DM(TONE_U) = F4
    F4 = DM(STLEVB)             # (25O) the word-52 mixer's share (Bluetooth AF; board.inc bt_out adds it with word 01 bit 22)
    F4 = F0 * F4
    DM(TONE_B) = F4
    F4 = DM(STLEV)
    F0 = F0 * F4
    DM(TONE_ST) = F0
    RTS

st_calc:                        # (23E) the side tone's settings from CMDTAB, in every variant (as tx_recalc computes them for TX_ENABLE = 1):
    R4 = DM(CMDTAB + 0x22)      # STSTEP (word 22 bits 5..4: 2 / 4 / 6 / 8 ms), STST (word 43: 300 + 5 x bits 14..8 Hz), STLEV / STLEVU
    R4 = LSHIFT R4 BY -4        # (words 50 / 51 byte 1: 6.0 x trunc(0.7 x byte) / 255 [I 12a58f, 12a7f0..12a805]). Keeps R0 R2 R3 R6.
    R5 = 3
    R4 = R4 AND R5
    I4 = R4
    MODIFY(I4, TXSTRISE)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F5 = DM(0, I4)
    MODIFY(I4, -(TXSTRISE))
    F7 = 0.16666667
    F5 = F5 * F7
    DM(STSTEP) = F5
    R4 = DM(CMDTAB + 0x43)
    R4 = LSHIFT R4 BY -8
    R5 = 0x7F
    R4 = R4 AND R5
    R5 = R4 + R4
    R5 = R5 + R5
    R5 = R5 + R4
    R4 = 300
    R5 = R5 + R4
    F4 = FLOAT R5
    F5 = 89478.4853
    F4 = F4 * F5
    R4 = FIX F4
    DM(STST) = R4
    R4 = DM(CMDTAB + 0x50)
    CALL st_lev
    DM(STLEV) = F4
    R4 = DM(CMDTAB + 0x51)
    CALL st_lev
    DM(STLEVU) = F4
    R4 = DM(CMDTAB + 0x52)      # (25O) the word-52 mixer's share (Bluetooth AF) [I 12a7f0..: vector 2, p2 = trunc(0.7 x word 52 byte 1)]
    CALL st_lev
    DM(STLEVB) = F4
    RTS
bt_calc:                        # (25O) word 00 bit 5 (BT MOD replaces MIC1), word 01 bit 10 (BT MOD muted), word 00 bit 2 (MIC1 muted) ->
    R4 = DM(CMDTAB + 0x00)      #   BTSEL, BTON, M1F (CONTRACT.md 7.1). Keeps R0 R2 R3 R6; uses R4, R5, R7, F8. Variants with TX_ENABLE = 1 only
    R5 = LSHIFT R4 BY -5
    R7 = 1
    R5 = R5 AND R7
    DM(BTSEL) = R5
    COMP(R5, R13)               # bit 5 clear in receive: SPORT0 A off again if bt_rd had turned it on (only a word that finds it on writes)
    IF NE JUMP btc_s
    R4 = DM(TXST)
    COMP(R4, R13)
    IF NE JUMP btc_s
    R4 = DM(T_SPCTL0)
    R4 = R4 AND R7
    IF EQ JUMP btc_s
    DM(T_SPCTL0) = R13
btc_s:
    R4 = DM(CMDTAB + 0x00)
    F8 = 1.0                    # M1F: 0.0 with bit 5 (BT MOD replaces MIC1) or bit 2 (MIC1 muted [I 128f43])
    R4 = LSHIFT R4 BY -2
    R4 = R4 OR R5
    R4 = R4 AND R7
    IF NE F8 = PASS F13
    DM(M1F) = F8
    R4 = DM(CMDTAB + 0x01)      # BTON = bit 5 OR NOT word 01 bit 10 [I 128f5a: bit 10 = 1 multiplies the BT MOD term by 0]
    R4 = LSHIFT R4 BY -10
    R4 = R4 AND R7
    R4 = R4 XOR R7
    R4 = R4 OR R5
    DM(BTON) = R4
    F8 = DM(GMB)                # GM: ungated while BTON, else zero with word 00 bit 2 (as tx_recalc)
    COMP(R4, R13)
    IF NE JUMP btc_g
    R4 = DM(CMDTAB + 0x00)
    R4 = LSHIFT R4 BY -2
    R4 = R4 AND R7
    IF NE F8 = PASS F13
btc_g:
    DM(GM) = F8
    RTS
st_lev:                        # R4 = word -> F4 = 6.0 x trunc(0.7 x byte 1) / 255
    R4 = LSHIFT R4 BY -8
    R5 = 0xFF
    R4 = R4 AND R5
    F4 = FLOAT R4
    F5 = 0.7
    F4 = F4 * F5
    R4 = TRUNC F4
    F4 = FLOAT R4
    F5 = 0.023529412
    F4 = F4 * F5
    RTS

tx_dtcs:                        # F0 = audio in / out: + the DTCS signal [I 12f41d]: 23 bits LSB first, 89 blocks (356 frames) per bit, bit 1 = target +0.1,
    R7 = DM(DTCNT)              # bit 0 = -0.1, the level slews by 4.6e-3 per block (1.15e-3 per frame) [I 12f461: 0x3b961de4], the output is the NEGATED level.
    R7 = R7 + 1                 # (F0 preserved; uses R7..R11, F8..F12)
    R8 = 356
    COMP(R7, R8)
    IF LT JUMP dt_c
    R7 = 0
    R9 = DM(DTBIT)
    R9 = R9 + 1
    R8 = 23
    COMP(R9, R8)
    IF LT JUMP dt_b
    R9 = 0
dt_b:
    DM(DTBIT) = R9
dt_c:
    DM(DTCNT) = R7
    R9 = DM(DTBIT)
    R9 = -R9
    R10 = DM(DTCODE)
    R10 = LSHIFT R10 BY R9
    R11 = 1
    R10 = R10 AND R11
    F11 = 0.1                   # target [I 12f451: 0x3dcccccd / 0xbdcccccd]
    COMP(R10, R13)
    IF EQ F11 = -F11
    F10 = DM(DTST)
    F12 = F11 - F10
    F9 = 0.00115
    F12 = CLIP F12 BY F9
    F10 = F10 + F12
    DM(DTST) = F10
    F10 = -F10
    F0 = F0 + F10
    RTS

tx_rdmic:                       # IC251 SDTO, SPORT3 B: L (LIN1, not connected), R = RIN1 = the microphone [I AKTAB1 in board.inc]
    R0 = DM(T_SPCTL3)           # (23O) status history (debug word E000004D)
    R1 = 0xFC000000
    R0 = R0 AND R1
    R1 = DM(SP3HIST)
    R0 = R0 OR R1
    DM(SP3HIST) = R0
    # (23O) SPORT3 A (DFR_SCIF, the wide scope's link) runs beside B with FS_BOTH: a full A buffer stops BOTH channels (radio 23M:
    # SPCTL3 = E54189F1 = A full + DERR_A, B empty + DERR_B, 2 B words in all). Whenever the wide scope does not read A (sct_w), its
    # words are read here and dropped, every frame.
    R0 = DM(SC_WIDE)
    COMP(R0, R13)
    IF EQ JUMP rdm_d
    R0 = DM(SC_ST)
    COMP(R0, R13)
    IF NE JUMP rdm_b
rdm_d:
    CALL rd3a
    CALL rd3a
    CALL rd3a
rdm_b:
    # (23Q) every word that waits is read (up to 3); the newest R-slot word (odd word number, as stock 3.06 takes the odd words of
    # its SPORT3 B DMA buffer: sw:001257bf DM(0x19, I0), I0 += 2) is the sample; none: the previous sample is kept. 23O read
    # exactly two words per frame; a frame with one word waiting shifted that pairing onto the L slot (LIN1, open, SM p.81) for
    # good. With the codec's mono ADC (board.inc AKTAB1: 00 = C2) L carries the microphone too, so even a slipped pairing is right
    F4 = DM(IN_MIC)
    CALL rd3b
    CALL rd3b
    CALL rd3b
    DM(IN_MIC) = F4
    F5 = DM(HPX1)               # (23S) DC block: y = a y' + (1 + a) / 2 (x - x'), a = exp(-2 pi 100 / 48000) (see HPX1 at the head)
    DM(HPX1) = F4
    F6 = F4 - F5
    F7 = 0.99349765             # (1 + a) / 2
    F6 = F6 * F7
    F5 = DM(IN_MICH)
    F7 = 0.98699531             # a
    F5 = F5 * F7
    F5 = F5 + F6
    DM(IN_MICH) = F5
    F6 = DM(HPMEAN)             # (23S) its mean over ~0.5 s (debug word E0000059)
    F5 = F5 - F6
    F7 = 4.1666667e-5
    F5 = F5 * F7
    F6 = F6 + F5
    DM(HPMEAN) = F6
    F5 = DM(MICMEAN)            # (23Q) mean and mean square over ~0.5 s (debug words E0000056 / 57) - of the RAW sample
    F6 = F4 - F5
    F7 = 4.1666667e-5           # 1 / 24000
    F6 = F6 * F7
    F5 = F5 + F6
    DM(MICMEAN) = F5
    F5 = F4 * F4
    F6 = DM(MICMS)
    F5 = F5 - F6
    F5 = F5 * F7
    F6 = F6 + F5
    DM(MICMS) = F6
    F5 = ABS F4                 # (23M) peaks for the debug words E000001C / 1D
    F6 = DM(MICPK)
    F6 = MAX(F6, F5)
    DM(MICPK) = F6
    F6 = DM(MICPK0)
    F6 = MAX(F6, F5)
    DM(MICPK0) = F6
    R7 = DM(TXST)               # (23U) transmitting and the blank over: the after-blank peak (debug word E000005D)
    R8 = 2
    COMP(R7, R8)
    IF NE RTS
    R7 = DM(BLWT)               # (23Y) the adaptive blank still waiting: not after the blank yet
    COMP(R7, R13)
    IF NE RTS
    R7 = DM(BLKN)
    R8 = DM(BLKZ)
    COMP(R7, R8)
    IF LT RTS
    R7 = DM(MMUTE)              # (23W) and not after the mic PTT release (its step is not the voice)
    COMP(R7, R13)
    IF NE RTS
    F6 = DM(MICPKB)
    F6 = MAX(F6, F5)
    DM(MICPKB) = F6
    RTS
rd3a:                           # (23O) one word of SPORT3 A dropped when one waits; counts SP3AN (uses R0, R1, R4)
    R0 = DM(T_SPCTL3)
    R1 = 0xC0000000             # DXS_A
    R0 = R0 AND R1
    IF EQ RTS
    R4 = DM(RXSP3A)
    R1 = DM(SP3AN)
    R1 = R1 + 1
    DM(SP3AN) = R1
    RTS
rd3b:                           # (23Q) one word of SPORT3 B when one waits; an R-slot word (odd word number) -> F4, else F4 unchanged;
    R0 = DM(T_SPCTL3)           # counts SP3BN, keeps the raw word in R3RAW (uses R0, R1, R4, R8, I4)
    R1 = 0x18000000             # DXS_B [D hwr.txt 23088]
    R0 = R0 AND R1
    IF EQ RTS
    R0 = DM(T_RXSP3B)
    R1 = DM(SP3BN)
    R8 = 7
    R8 = R1 AND R8
    I4 = R8
    MODIFY(I4, R3RAW)
    NOP
    NOP
    DM(0, I4) = R0
    R8 = R1 + 1
    DM(SP3BN) = R8
    R8 = 1
    R8 = R1 AND R8              # word number even = the L slot: not the sample
    IF EQ RTS
    R1 = 0xFFFFFF00             # (23Q) as stock 3.06 (sw:001257b1..b3: R2 AND 0xFFFFFF00, FLOAT, * 2^-31): the 24-bit sample only
    R4 = R0 AND R1
    R8 = -31
    F4 = FLOAT R4 BY R8
    RTS
rdf:
    R8 = -31
    F4 = FLOAT R4 BY R8
    RTS
rd0a:                           # (23M) SPORT0 A (IC301 SDTO: L = BT MOD, R = USB MOD)
    R0 = DM(T_SPCTL0)
    R1 = 0xC0000000             # DXS_A
    R4 = PASS R13               # (before the AND: PASS sets the flags too)
    R0 = R0 AND R1
    IF EQ JUMP rdf
    R4 = DM(T_RXSP0A)
    JUMP rdf
rd5b:                           # (23M) SPORT5 B (DCR_PLAY)
    R0 = DM(T_SPCTL5)
    R1 = 0x18000000
    R4 = PASS R13               # (before the AND: PASS sets the flags too)
    R0 = R0 AND R1
    IF EQ JUMP rdf
    R4 = DM(T_RXSP5B)
    JUMP rdf

rd0l:                           # (25O) the L slot of SPORT0 A (BT MOD): as rd0a, and a word actually read is counted in BTN
    R0 = DM(T_SPCTL0)
    R1 = 0xC0000000             # DXS_A
    R4 = PASS R13
    R0 = R0 AND R1
    IF EQ JUMP rdf
    R4 = DM(BTN)
    R4 = R4 + 1
    DM(BTN) = R4
    R4 = DM(T_RXSP0A)
    JUMP rdf
bt_rd:                          # (25O) every frame (TX_ENABLE = 1), receiving only (transmitting: tx_inputs reads SPORT0 A; tx_begin / tx_stop
    R4 = DM(TXST)               #   own SPCTL0 then): SPORT0 A runs in receive while word 00 bit 5 (BTSEL) is set: VOX on BT MOD, the level
    COMP(R4, R13)               #   words E6E / E6F. Bit 5 clear (also with word 01 bit 10 clear, e.g. ICOM's start-up 01001201): SPCTL0 0 in
                                #   receive as before 25O (bit 10 alone mixes BT MOD only into a transmission; VOX stays on MIC1)
    IF NE RTS
    R4 = DM(T_SPCTL0)
    R5 = 1                      # SPEN_A
    R4 = R4 AND R5
    R5 = DM(BTSEL)
    COMP(R5, R13)
    IF NE JUMP brd_on
    COMP(R4, R13)
    IF EQ RTS
    DM(T_SPCTL0) = R13          # bit 5 cleared: SPORT0 A off again in receive (as after a transmission)
    RTS
brd_on:
    COMP(R4, R13)
    IF NE JUMP brd_rd
    R4 = 0x000189F1             # IC301 SDTO: SPORT0 A, as tx_begin (the first words come with the next frame)
    DM(T_SPCTL0) = R4
    RTS
brd_rd:
    CALL rd0l                   # L: BT MOD
    CALL bt_proc
    CALL rd0a                   # R: USB MOD, not used in receive (read so that the L / R pairing holds)
    RTS
bt_proc:                        # (25O) F4 = the raw BT MOD sample: DC block, peak, mean square. Uses R5 / F5..F7
    DM(IN_BT) = F4
    F5 = ABS F4
    F6 = DM(BTPK)
    F6 = MAX(F6, F5)
    DM(BTPK) = F6
    F5 = DM(BTX1)               # DC block: y = a y' + (1 + a) / 2 (x - x'), a = exp(-2 pi 100 / 48000) (as IN_MICH)
    DM(BTX1) = F4
    F6 = F4 - F5
    F7 = 0.99349765
    F6 = F6 * F7
    F5 = DM(IN_BTH)
    F7 = 0.98699531
    F5 = F5 * F7
    F5 = F5 + F6
    DM(IN_BTH) = F5
    F5 = F5 * F5                # mean square of the DC-blocked signal over ~0.5 s
    F6 = DM(BTMS)
    F5 = F5 - F6
    F7 = 4.1666667e-5
    F5 = F5 * F7
    F6 = F6 + F5
    DM(BTMS) = F6
    RTS
bt_mix:                         # (25O) F0 = MIC1 x 2.0 (the make-up) in -> F0 = MIC1 x 2.0 x M1F + BT MOD (DC-blocked) x BTG (25Q; 25O: x 1.0). Uses F4, F5
    F4 = DM(M1F)
    F0 = F0 * F4
    F5 = DM(IN_BTH)
    F4 = DM(BTG)                # (25Q) the BT MOD gain (7E 0A); MIC1 is not touched
    F5 = F5 * F4
    F0 = F0 + F5
    RTS

tx_inputs:                      # the other two receive buffers: one L / R pair each, read only when the SPORT has data
    R4 = DM(BTON)               # (25O) BT MOD in the mix: counted, into IN_BT / IN_BTH (txi_b); else read and dropped as before 25O
    COMP(R4, R13)
    IF NE JUMP txi_b
    CALL rd0a                   # L: BT MOD   ((23M) absolute addresses, as tx_rdmic)
txi_r:
    CALL rd0a                   # R: USB MOD
    DM(IN_USB) = F4
    CALL rd5b
    DM(IN_PL) = F4              # L
    CALL rd5b
    DM(IN_PR) = F4              # R
    RTS
txi_b:                          # (25O) BTON: the L word counted and processed (DC block, peak, mean square)
    CALL rd0l
    CALL bt_proc
    JUMP txi_r

tx_rd1:                         # I4 = SPCTLx, I5 = RXSPxy, R1 = DXS mask -> F4 = sample (0 when the buffer is empty)
    M4 = 0
    R0 = DM(I4, M4)
    R0 = R0 AND R1
    R4 = PASS R13
    COMP(R0, R13)
    IF EQ RTS
    R4 = DM(I5, M4)
    R8 = -31
    F4 = FLOAT R4 BY R8
    RTS

tx_nco:                         # R10 = phase (2^32 = one turn) -> F11 = cos, F12 = sin, linear interpolation in TXSIN
    R9 = LSHIFT R10 BY -22
    I4 = R9
    R11 = LSHIFT R10 BY 10
    R11 = LSHIFT R11 BY -11     # 21 bit fraction
    R12 = -21
    F9 = FLOAT R11 BY R12
    MODIFY(I4, TXSIN + 256)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F11 = DM(0, I4)
    MODIFY(I4, -(TXSIN + 256))
    MODIFY(I4, TXSIN + 257)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F10 = DM(0, I4)
    MODIFY(I4, -(TXSIN + 257))
    F10 = F10 - F11
    F10 = F10 * F9
    F11 = F11 + F10
    MODIFY(I4, TXSIN)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F12 = DM(0, I4)
    MODIFY(I4, -(TXSIN))
    MODIFY(I4, TXSIN + 1)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F10 = DM(0, I4)
    MODIFY(I4, -(TXSIN + 1))
    F10 = F10 - F12
    F10 = F10 * F9
    F12 = F12 + F10
    RTS

tx_hil:                         # F0 = x, I1 -> 5 all-pass coefficients, I2 -> 12 state words -> F0 = chain output
    F1 = DM(1, I2)              # v0[n-2]
    F4 = DM(0, I2)
    DM(1, I2) = F4
    DM(0, I2) = F0
    MODIFY(I2, 2)
    LCNTR = 5, DO th_e UNTIL LCE
    F4 = DM(I1, M1)             # a
    F5 = DM(1, I2)              # v_k[n-2]
    F6 = F0 + F5
    F6 = F6 * F4
    F6 = F6 - F1                # y = a (v_{k-1}[n] + v_k[n-2]) - v_{k-1}[n-2]
    F7 = DM(0, I2)
    DM(1, I2) = F7
    DM(0, I2) = F6
    F1 = PASS F5
    F0 = PASS F6
th_e:
    MODIFY(I2, 2)
    RTS

tx_gate:                        # (23W) F0 = the mic term after the make-up, in / out: noise gate (7E 07 bit 0) and mic-release mute (bit 1).
    F4 = ABS F0                 # Uses R4..R8 / F4..F8. The envelope runs whether the gate is on or not (E0000061 = the silence level)
    F5 = DM(GTENV)
    F6 = 0.99895884             # exp(-1 / 960): 20 ms decay
    F5 = F5 * F6
    F5 = MAX(F5, F4)
    DM(GTENV) = F5
    R4 = DM(GTON)
    COMP(R4, R13)
    IF EQ RTS                   # (25C: the mic-release mute is tx_mmute now, after the delay line)
    R9 = DM(GTOPEN)              # (R9: F4..F8 are the float work registers here)
    F6 = DM(GTTHR)
    COMP(F5, F6)
    IF GE JUMP tg_op
    F6 = DM(GTTHR2)
    COMP(F5, F6)
    IF LT R9 = PASS R13         # below the close threshold: closed; between the two: unchanged
    JUMP tg_st
tg_op:
    R9 = 1
tg_st:
    DM(GTOPEN) = R9
    F6 = 0.17782794             # closed: -15 dB, approached with 50 ms
    F7 = 4.1657987e-4           # 1 - exp(-1 / 2400)
    F8 = 1.0                    # open: 1.0, approached with 1 ms
    F4 = 0.020617
    COMP(R9, R13)
    IF NE F6 = PASS F8
    COMP(R9, R13)               # (PASS set the flags)
    IF NE F7 = PASS F4
    F8 = DM(GTG)
    F4 = F6 - F8
    F4 = F4 * F7
    F8 = F8 + F4
    F4 = 0.99999                # within 1e-5 of open: exactly 1.0 (an open gate passes the sample bit for bit)
    F5 = 1.0
    COMP(F8, F4)
    IF GE F8 = PASS F5
    DM(GTG) = F8
    F0 = F0 * F8
    RTS

tx_mmute:                       # (25C) F0 = the delayed mic term in / out: the mic-release mute (7E 07 bit 1). Uses R4..R7 / F4..F7
tg_mu:
    R4 = DM(MMUTE)              # mic-release mute: (23a) 8 ms S-shaped ramp to 0 (23W: 2 ms linear; radio v22 heard a click) and back
    R5 = DM(PSM)                # (25D) or the PTT-step detector's mute (the same ramp)
    R4 = R4 OR R5
    F5 = DM(MMG)                # when the bit is cleared; MMG runs linearly, the sample takes smoothstep(MMG)
    F6 = 0.0026041667           # 1 / 384
    COMP(R4, R13)
    IF NE JUMP tg_m1
    F7 = 1.0
    COMP(F5, F7)
    IF GE RTS                   # not muted and fully open: the sample is untouched
    F5 = F5 + F6
    F5 = MIN(F5, F7)
    JUMP tg_m2
tg_m1:
    F5 = F5 - F6
    F5 = MAX(F5, F13)
tg_m2:
    DM(MMG) = F5
    F6 = F5 + F5
    F7 = 3.0
    F6 = F7 - F6
    F6 = F6 * F5
    F6 = F6 * F5
    F0 = F0 * F6
    RTS

tx_pstep:                       # (25D) the PTT-step detector (see PSY). F0 kept. Uses R4..R7 / F4..F7
    F4 = DM(IN_MIC)             # z = 2-pole 10 Hz low pass of the raw sample (always): the arming test
    F6 = 0.0013081
    F5 = DM(PSZ1)
    F7 = F4 - F5
    F7 = F7 * F6
    F5 = F5 + F7
    DM(PSZ1) = F5
    F7 = DM(PSZ2)
    F5 = F5 - F7
    F5 = F5 * F6
    F5 = F5 + F7
    DM(PSZ2) = F5
    R4 = DM(PSAR)
    COMP(R4, R13)
    IF NE JUMP tps_arm
    R4 = DM(PSCN)               # not armed yet: every 10 ms, armed once the start-of-key blank is over and z moved < 0.004 in the last 10 ms
    R4 = R4 + 1                 # (a key-up bias that still decays after the blank - txcheck blank: 4 FS, tau 60 ms - is not a PTT step)
    R6 = 480
    COMP(R4, R6)
    IF LT JUMP tps_cn
    R4 = 0
    F7 = DM(PSZP)
    DM(PSZP) = F5
    F7 = F5 - F7
    F7 = ABS F7
    F6 = 0.004
    COMP(F7, F6)
    IF GE JUMP tps_cn
    R6 = DM(BLKN)
    R7 = DM(BLKE)
    COMP(R6, R7)
    IF LT JUMP tps_cn
    R6 = 1
    DM(PSAR) = R6
    DM(PSDC) = F5               # the DC reference = the settled low pass
    DM(PSY) = R13
    DM(PSY2) = R13
tps_cn:
    DM(PSCN) = R4
    RTS
tps_arm:
    F4 = DM(IN_MIC)             # (R4 = F4 held PSAR)
    F7 = 1.309e-4               # 1 - exp(-2 pi 1 / 48000): the DC reference follows at 1 Hz
    F5 = DM(PSDC)
    F6 = F4 - F5
    F6 = F6 * F7
    F5 = F5 + F6
    DM(PSDC) = F5
    F4 = F4 - F5                # the raw sample re its slow DC
    F6 = 0.0013081              # 1 - exp(-2 pi 10 / 48000): 10 Hz, two poles (sudden voice / hum onsets: a short one-sided half cycle)
    F5 = DM(PSY)
    F4 = F4 - F5
    F4 = F4 * F6
    F5 = F5 + F4
    DM(PSY) = F5
    F4 = DM(PSY2)
    F5 = F5 - F4
    F5 = F5 * F6
    F5 = F5 + F4
    DM(PSY2) = F5
    F5 = ABS F5
    F6 = DM(PSPK)
    F6 = MAX(F6, F5)
    DM(PSPK) = F6
    F6 = 0.015                  # PS_THR (-36.5 dBFS raw; hot speech / pops / a -10 dBFS 100 Hz fundamental of the v03 test peak <= 0.009)
    COMP(F5, F6)
    IF LT JUMP tps_lo
    R4 = DM(PSM)
    COMP(R4, R13)
    IF NE JUMP tps_hold
    R4 = DM(BTSEL)              # (25O) no PTT-step mute while BT MOD is THE source (word 00 bit 5): the wired mic's PTT step is not in
    COMP(R4, R13)               #   its audio (no trip either)
    IF NE JUMP tps_hold
    R4 = 1
    DM(PSM) = R4
    R4 = DM(PSN)
    R4 = R4 + 1
    DM(PSN) = R4
tps_hold:
    DM(PSQ) = R13
    RTS
tps_lo:
    R4 = DM(PSM)
    COMP(R4, R13)
    IF EQ RTS
    F6 = 0.0075                 # PS_THR / 2
    COMP(F5, F6)
    IF GE JUMP tps_hold
    R4 = DM(PSQ)
    R4 = R4 + 1
    DM(PSQ) = R4
    R5 = 4800                   # 100 ms
    COMP(R4, R5)
    IF LT RTS
    DM(PSM) = R13
    DM(PSQ) = R13
    RTS

tx_mdly:                        # (25C) F0 = the mic term in / out: delayed by MDL_N frames (0 for the first MDL_N frames of a key, then a MDL_R rise). Uses R4..R7 / F4..F7, I4
    R4 = DM(MDLI)
    I4 = R4
    MODIFY(I4, MDLB)            # (the base into the I register: 10P)
    F6 = DM(0, I4)              # the sample written MDL_N frames ago
    DM(0, I4) = F0
    R4 = R4 + 1
    R5 = MDL_N
    COMP(R4, R5)
    IF GE R4 = PASS R13
    DM(MDLI) = R4
    R4 = DM(MDLF)               # frames since the key: < MDL_N 0 (still filling: nothing from before the key), then a 5 ms linear rise
    R5 = MDL_N + MDL_R          # (the line's first output must not be a step when the start-of-key blank is off, 7E 06 00 xx)
    COMP(R4, R5)
    IF GE JUMP tmd_ok
    R7 = R4 + 1                 # (R7: F6 holds the sample)
    DM(MDLF) = R7
    R5 = MDL_N
    R4 = R4 - R5                # frames into the rise (< 0: filling)
    F4 = FLOAT R4
    F5 = 0.0041666667           # 1 / MDL_R
    F4 = F4 * F5
    F4 = MAX(F4, F13)
    F6 = F6 * F4
tmd_ok:
    F0 = PASS F6
    RTS

tx_comp:                        # F0 = audio in / out; speech compressor, level from word 40
    R4 = DM(COMPON)
    COMP(R4, R13)
    IF EQ RTS
    F1 = ABS F0
    F2 = DM(CENV)
    COMP(F1, F2)
    IF LT JUMP tcp_d
    F3 = F1 - F2
    F4 = 0.25
    F3 = F3 * F4
    F2 = F2 + F3
    JUMP tcp_e
tcp_d:
    F4 = 0.9998                 # 100 ms release
    F2 = F2 * F4
tcp_e:
    F4 = 1.0e-4
    F2 = MAX(F2, F4)
    DM(CENV) = F2
    F3 = RECIPS F2
    F8 = 2.0
    F5 = F2 * F3
    F5 = F8 - F5
    F3 = F3 * F5
    F5 = F2 * F3
    F5 = F8 - F5
    F3 = F3 * F5                # 1 / env
    F4 = 0.786                  # peaks levelled to 0.55 of full drive [G]
    F3 = F3 * F4
    F4 = DM(COMPL)
    F3 = MIN(F3, F4)
    F5 = DM(CGAV)
    F6 = F3 - F5
    F7 = 0.00390625
    F6 = F6 * F7
    F5 = F5 + F6
    DM(CGAV) = F5
    F0 = F0 * F3
    RTS

tx_alc:                         # F0 = zi, F1 = zq (drive units, 1.0 = full) -> limited, 16 frames late; |z| <= 0.999
    F2 = F0 * F0
    F3 = F1 * F1
    F2 = F2 + F3
    F4 = 1.0
    F5 = DM(ALCMX2)             # (23) ceiling^2 (was 0.999^2 for every mode)
    COMP(F2, F5)
    IF LE JUMP ta_ok
    F9 = RSQRTS F2              # seed, then three Newton steps y = y (1.5 - 0.5 m y^2)
    F10 = 0.5
    F11 = 1.5
    F12 = F2 * F10              # 0.5 m
    F14 = F9 * F9
    F14 = F14 * F12
    F14 = F11 - F14
    F9 = F9 * F14
    F14 = F9 * F9
    F14 = F14 * F12
    F14 = F11 - F14
    F9 = F9 * F14
    F14 = F9 * F9
    F14 = F14 * F12
    F14 = F11 - F14
    F9 = F9 * F14
    F10 = DM(ALCMX)
    F4 = F9 * F10               # r = ceiling / |z|
ta_ok:
    F5 = DM(ALCRMIN)            # (23U) the lowest bound since the key (debug word E000005F): < 1.0 = this limiter had to act
    F5 = MIN(F5, F4)
    DM(ALCRMIN) = F5
    F5 = DM(ALCG)
    COMP(F4, F5)
    IF GE JUMP ta_rel
    F6 = F4 - F5                # attack 1/4 per frame
    F7 = 0.25
    F6 = F6 * F7
    F5 = F5 + F6
    JUMP ta_g
ta_rel:
    F6 = 1.0
    F6 = F6 - F5                # release 1/4800 per frame (100 ms)
    F7 = 0.00020833333
    F6 = F6 * F7
    F5 = F5 + F6
    F6 = 1.0
    F5 = MIN(F5, F6)
ta_g:
    DM(ALCG) = F5
    R9 = DM(DIDX)
    I4 = R9
    MODIFY(I4, DLI)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F6 = DM(0, I4)
    MODIFY(I4, -(DLI))
    MODIFY(I4, DLQ)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F7 = DM(0, I4)
    MODIFY(I4, -(DLQ))
    MODIFY(I4, DLR)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    F8 = DM(0, I4)
    MODIFY(I4, -(DLR))
    MODIFY(I4, DLI)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = F0
    MODIFY(I4, -(DLI))
    MODIFY(I4, DLQ)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = F1
    MODIFY(I4, -(DLQ))
    MODIFY(I4, DLR)       # [11] base into the I register: DM(base, Ix) with a small Ix fails on silicon (10P)
    NOP
    NOP
    DM(0, I4) = F4
    MODIFY(I4, -(DLR))
    R9 = R9 + 1
    R10 = 15
    R9 = R9 AND R10
    DM(DIDX) = R9
    F5 = MIN(F5, F8)            # smoothed gain, never above the bound of this very sample
    F0 = F6 * F5
    F1 = F7 * F5
    RTS

tx_meter:                       # class 2 status word: COMP meter = 8.5 counts per dB of compressor gain
    F2 = DM(CGAV)
    F3 = 1.0
    F2 = MAX(F2, F3)
    R4 = LOGB F2
    R5 = MANT F2
    R5 = LSHIFT R5 BY -1
    R6 = -30
    F5 = FLOAT R5 BY R6
    F6 = 1.0
    F5 = F5 - F6                # m = 0 .. 1
    F6 = F6 - F5
    F6 = F6 * F5
    F7 = 0.3466
    F6 = F6 * F7
    F5 = F5 + F6                # log2 (1 + m)
    F4 = FLOAT R4
    F4 = F4 + F5                # log2 gain
    F6 = 51.17                  # 8.5 x 6.0206
    F4 = F4 * F6
    R4 = FIX F4
    R5 = 255
    R4 = MIN(R4, R5)
    R4 = MAX(R4, R13)
    R4 = LSHIFT R4 BY 16
    R5 = 0x20000000
    R4 = R4 OR R5
    DM(LK_STATUS) = R4
    RTS

# ---- VOX [I 12f87d (voice detector, called from the microphone mixer 128f70 once per block), 12f6a8 (anti-VOX, from the output mixer
# 129511), 12f703 (thresholds of word 57)] ------------------------------------------------------------------------------------
# What lives where: the DSP only measures. Class-0 bit 5 = "voice detected" (smoothed window peak of the high-passed microphone above
# the attack threshold, below the release threshold: off), bit 4 = "anti-VOX trip" (window peak of the speaker signal above
# a threshold; with word 57 byte 1 = 0xFF it also clears bit 5). The DECISION to key (send word 00 with bit 23, the VOX delay
# of word 57 bits 1..0) is the main CPU's: nothing in the DSP sets word 00 bit 23 or a transmit state. [I: no write path from these
# routines to anything but b2c2c]. Windows of 96 blocks (0x60); one call per block = one call every 4th frame here [I]; the
# detector input is the microphone sample of that frame (no decimation filter: [G], ICOM's 128cf7.. were not read); ICOM's detector
# filter (b9326, two one-pole sections from DM b9c9a: gain 0.41720167, 0.81704932 / -1 and 0.081584118 / +1 [I b9ca2]) is
# implemented as it stands (its sample rate, 12 kHz if per block, is a guess).
tx_vox:
    R4 = DM(VXBC)
    R5 = R4 + 1
    R6 = 3
    R5 = R5 AND R6
    DM(VXBC) = R5
    COMP(R4, R13)
    IF NE RTS
    R4 = 1
    DM(VXBLK) = R4
    R4 = DM(BTSEL)              # (25O) word 00 bit 5: the detector runs on BT MOD (raw, x 1.0, not muted by bit 2) [I 128f65, likely]
    COMP(R4, R13)
    IF EQ JUMP vx_mic
    F0 = DM(IN_BT)
    F1 = DM(BTG)                # (25Q) the BT MOD gain (7E 0A) as in the mix: VOX keeps its thresholds against the voice it modulates
    F0 = F0 * F1
    JUMP vx_in
vx_mic:
    F0 = DM(IN_MIC)
    F1 = 2.0                    # (23W) the make-up: VOX keeps its thresholds against the voice (the codec is 6 dB lower since 23W)
    F0 = F0 * F1
    R4 = DM(CMDTAB + 0x00)      # word 00 bit 2: microphone muted [I 128f43]
    R4 = LSHIFT R4 BY -2
    R5 = 1
    R4 = R4 AND R5
    COMP(R4, R13)
    IF NE F0 = PASS F13
vx_in:
    F1 = DM(VXXP)               # section 1: y1 = 0.81705 y1' + x - x'
    DM(VXXP) = F0
    F2 = DM(VXY1)
    F3 = 0.81704932
    F3 = F3 * F2
    F4 = F0 - F1
    F3 = F3 + F4                # y1
    DM(VXY1) = F3
    F4 = DM(VXY2)               # section 2: y2 = 0.081584 y2' + y1 + y1'
    F5 = 0.081584118
    F4 = F4 * F5
    F4 = F4 + F3
    F4 = F4 + F2
    DM(VXY2) = F4
    F1 = 0.41720167
    F1 = F1 * F4
    F1 = ABS F1
    R4 = DM(VXCNT)
    COMP(R4, R13)
    IF EQ JUMP vx_dec
    F2 = DM(VXPK2)
    COMP(F2, F1)
    IF GE RTS
    DM(VXPK2) = F1
    RTS
vx_dec:                         # end of the window [I 12f8c3..12f912]
    F1 = DM(VXPK2)
    F2 = DM(VXS)
    F3 = 0.95
    F2 = F2 * F3
    F3 = 0.05
    F1 = F1 * F3
    F2 = F2 + F1
    DM(VXS) = F2
    R4 = DM(LK_CL0)
    R5 = LSHIFT R4 BY -5
    R7 = 1
    R5 = R5 AND R7
    COMP(R5, R13)
    IF NE JUMP vx_on
    F3 = DM(VXC0)
    COMP(F3, F2)
    IF GE JUMP vx_f
    R4 = BSET R4 BY 5
    JUMP vx_f
vx_on:
    F3 = DM(VXC2)
    COMP(F2, F3)
    IF GE JUMP vx_f
    R4 = BCLR R4 BY 5
vx_f:
    R5 = DM(VXOFF)
    COMP(R5, R13)
    IF EQ JUMP vx_w
    R4 = BCLR R4 BY 5
vx_w:
    DM(LK_CL0) = R4
    DM(VXPK2) = R13
    RTS

tx_avox:                        # called by the speaker mixer with F0 = the speaker sample (preserved) [I 12f6a8]
    R4 = TX_ENABLE
    COMP(R4, R13)
    IF EQ RTS
    R4 = DM(VXBLK)
    COMP(R4, R13)
    IF EQ RTS
    DM(VXBLK) = R13
    F4 = ABS F0                 # (F4 = R4, F5 = R5, F6 = R6: the counter is in R8, the flag in R7)
    R8 = DM(VXCNT)
    F5 = DM(VXAPK)
    COMP(R8, R13)
    IF EQ JUMP av_dec
    COMP(F5, F4)
    IF GE JUMP av_c
    DM(VXAPK) = F4
av_c:
    R8 = R8 - 1
    DM(VXCNT) = R8
    RTS
av_dec:                         # window over: trip when the peak is above the threshold [I 12f6c9..12f6fa]
    F6 = DM(VXC1)
    R8 = DM(LK_CL0)
    COMP(F6, F5)
    IF GE JUMP av_no
    R8 = BSET R8 BY 4
    R7 = DM(VXAEN)
    COMP(R7, R13)
    IF EQ JUMP av_w
    R8 = BCLR R8 BY 5
    JUMP av_w
av_no:
    R8 = BCLR R8 BY 4
av_w:
    DM(LK_CL0) = R8
    DM(VXAPK) = R13
    R8 = 0x60
    DM(VXCNT) = R8
    RTS
