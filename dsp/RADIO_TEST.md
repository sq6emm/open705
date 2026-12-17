# TX-safety allowance since 22: SPCTL3 = 0x000189F1 (SPORT3 A receiver for the scope link)

tools/txcheck.py `safety` forbids every access of the receive images to the SPORTs of the transmit side (TXSP2A, SPCTL0 / 5,
RXSP0A / 3B / 5B ...). Since 22 it allows exactly ONE write of SPCTL3 (0x401) whose value has SPTRAN (bit 25) = 0, SPEN_B (bit 24)
= 0 and SPEN_A (bit 0) = 1; dsp_rx writes 0x000189F1 once (check: `SPCTL3 w1 = 000189f1`). Bits ([D] HWR rev 1.1 table A-84,
SPCTLx, p.A-160..A-165): 0 SPEN_A = 1 (channel A on), 2..1 DTYPE = 00, 3 LSBF = 0, 8..4 SLEN = 11111 (32 bits), 11 OPMODE = 1 (I2S),
15 = 1, 16 L_FIRST = 1, 17..23 = 0 (no DMA, no chaining, no FS_BOTH, BHD = 0), 24 SPEN_B = 0, 25 SPTRAN = 0, 31..26 = 0.
Why it cannot transmit: SPTRAN = 0 "receive on both channels A and B ... the TXSPxA and TXSPxB buffers are inactive" (A-165): the
SPORT never drives a data line in this direction, whatever the SRU routes; channel B (the microphone input of tx.inc) stays off;
nothing in dsp_rx writes TXSP3A / B, SPTRAN or SPCTL3 again (IOP report: one write). SPORT3 A carries DFR_SCIF from the FPGA
(the scope link) INTO the DSP; the RF / DAC / TXFS rules of the safety group are unchanged and pass.

# O705RX23Y / 23Z (TX: adaptive start-of-key blank, transmit monitor on the panorama, EQ start words), prepared 2026-12-14, NOT run on the radio

**Use 23Y** (dsp_trxconv; built into product 20261214v22). 23Z = dsp_trx. Both = 23W / 23X + the changes below; 23W / 23X stay as delivered
(23W radio-tested with v21).

| File | CRC32 | Size | Allow-list line |
|---|---|---|---|
| O705RX23Y.LDR | 8b79e0eb | 111880 | `{ 0x8B79E0EBu, 111880u, ... }` |
| O705RX23Z.LDR | cb0b1cd9 | 111880 | `{ 0xCB0B1CD9u, 111880u, ... }` |

Full check.sh on 23Y / 23Z: 122 steps PASS, 0 FAIL in one run (new: cosim txscope; txcheck blank / gate / eq / budget cases).

**Why (radio v21, USB 7.074 MHz 10 %, whistle, Siglent RBW 30 Hz):** with the fixed 50 ms blank E5D 1.000, limiter -22 dB, 0 Hz -35 dBc, opposite
side band -56 dBc, 2nd harmonic -55 dBc, whistle -28.2 dBm; `tx blank 200`: E5D 0.366, -15.7 dB, 0 Hz -48 dBc, -68 dBc, -61 dBc, -22.4 dBm (+6 dB). A
silent console key also gave E5D 0.999 after 50 ms. The transient comes from MICBS: it switches the microphone's SUPPLY contact (J251 contact 5
via IC261 / Q261 / D264 / EP252, SM p81) at the key; the MIC bias (3R3V -> R261 -> Q252 -> R263) and the PTT detector (R262 / Q251) do not use it.

**Changes (src/tx.inc, src/scope.inc, src/board.inc, src/iq_hook.h):**
1. 7E 06 mm bit 7 = ADAPTIVE blank (default `7E 06 82 18`): the mic term stays 0 until |raw - its mean at the key| < 0.5 and |DC-blocked| < 0.5
   for 10 ms in a row, at least 20 ms, at most 250 ms, then the 10 ms rise. Bit 7 clear = the 23U fixed blank (unchanged RF).
2. At the end of every blank: the limiter (envelope, hold, gain, lowest gain) and the DC block's output state from rest.
3. A 7E 06 while transmitting applies from the next key (23U: at once).
4. The equalizer words in effect start as 294A (off, 0 / 0 / 0 dB): `tx status` "RX off 0/0/0 dB" (23W: -10/-10/-10).
5. The narrow panorama (6C, spans 0..3) shows the transmit output while keyed (x 1/32, frame flag bit 3, bin 120 = the carrier; USB to the
   right of the dial); no frame is announced while a debug / identity answer waits. Wide spans unchanged (FPGA scope link).
6. Cost: USB mic 1512 instructions per transmit frame, with the panorama at 30 frames/s 1747 (limit 2500); receiving 1181 / 1217 (limit 1250).

**New debug words** (`dsp word 0xE00000kk`, then `0x80000000`; transmit images):

| kk | Content |
|---|---|
| 64 | blank used in this key: frames (bits 29..0; /48 = ms; 0 while still blanking), bit 30 adaptive, bit 31 ended by the 250 ms maximum |
| 65 | largest \|raw mic - its mean at the key\| during the blank (float bits): the key-up transient (1.0 = the codec clipped) |
| 66 | panorama samples taken from the transmit output since power-up |

**Model results:** see docs/TX_OWN.md 10.2 (bias step 4 FS / 60 ms: blank 136.9 ms, E5D 0.43, E5C 1.0, tone at full level; fixed 50 ms on the
same input: E5D 1.000; first syllable 30 ms after the key passes as without a blank; gate never attenuates a -30 dBFS whistle; cosim
txscope: keyed USB tone in bin 125 = 229, LSB bin 115, the other side band 64 dB lower, the receive station back in bin 135 after the un-key).

**Expected on the radio** (product v22 = 23Y built in; USB 7.074 MHz, power 10 %, Siglent via the 50 dB pad, RBW 30 Hz max hold):
1. `tx key 6 tone`: unchanged (7.074972 MHz about -21 dBm, carrier / LSB > 65 dB down) - the test tone is bit for bit 23W.
2. TX enable with the receiver in USB: the log shows "tx: MICBS 255 in receive (TX enabled in a voice mode ...)" (no key needed). Silent console key
   `tx key 3`, then `tx status`: the new line "blank used x ms adaptive (E64 ...), key-up transient y FS (E65); MICBS ...".
   Expected with MICBS held: **E65 well below 1.0** (a few hundredths: no supply step) and the blank **about 20 ms**; **E5D far below 1.000**;
   `tx status` "MICBS held (TX enabled, voice mode)".
   If E65 still reads ~1.0 on every key, the transient is not MICBS (see below). (MICBS switches in receive at TX enable / a mode change:
   key a second later.) Then E64 tells how long the adaptive blank needed
   (up to 250 ms; "ended by the 250 ms max" = it never settled - report E65 / E64).
3. Whistle as on 2026-12-14 (default blank, NO `tx blank 200`): **E5D < 0.5**, E5C a few dB at most (v21 -22 dB), RF whistle about **-22 dBm**
   (the v21 `tx blank 200` level, +6 dB over v21 default), **0 Hz <= -48 dBc, opposite side band <= -65 dBc, 2nd harmonic <= -60 dBc**.
4. Speech, speaking right at the key: the first syllable is on the air (blank ~20 ms + 10 ms rise); E64 about 20..40 ms.
5. Gate during a whistle: `tx status` E60 0.00 dB beside E61 > -50 dBFS (both from one poll now). A reading of E60 between -15 and 0 dB
   comes with E61 below -56 dBFS (a pause).
6. `tx status` EQ line: "EQ TX off 0/0/0 dB RX off 0/0/0 dB (E62)".
7. Scope (SCOPE screen or the home strip, span 48 / 24 / 12 / 6 kHz): `tx key 6 tone` in USB -> a line 1 kHz RIGHT of the centre (bin 125 on
   48 kHz) on the spectrum and the waterfall, about -45 dBFS on the scope scale; LSB -> 1 kHz left; speech -> the 0.1..2.4 kHz band right of
   the centre (USB). After the un-key the receive spectrum returns within ~0.1 s. Wide spans (205 kHz .. 6.45 MHz) and CW / TUNE: no frames
   while keyed (as v21). `tx status`: "TX scope frames n" grows while keyed.
8. CW / TUNE unchanged (no 7E 06..08, MICBS 0 in CW).

# O705RX23W / 23X (TX: codec -6 dB + make-up, noise gate, mic-release mute, TX / RX equalizer), prepared 2026-12-14, NOT run on the radio

**Use 23W** (dsp_trxconv; built into product 20261214v21). 23X = dsp_trx. Both = 23U / 23V + the changes below; 23U / 23V stay as delivered
(23U radio-tested with v20).

| File | CRC32 | Size | Allow-list line |
|---|---|---|---|
| O705RX23W.LDR | c6077d6f | 111076 | `{ 0xC6077D6Fu, 111076u, ... }` |
| O705RX23X.LDR | 9a8c88da | 111076 | `{ 0x9A8C88DAu, 111076u, ... }` |

Full check.sh on 23W / 23X: 121 steps PASS, 0 FAIL in one run (new steps tx_gate, tx_eq).

**Why (radio v20 + 23U, USB 7.074 MHz, 10 %, Siglent RBW 30 Hz):** E5D (raw codec peak after the blank) 1.000 in whistle AND speech while the raw RMS
(E57) was only -19..-21 dBFS: a whistle that loud peaks at about -16 dBFS, so the full-scale event is not the voice. The IC-705 senses the mic PTT
on the MIC conductor itself (SM p81: J251 -> EP253 -> R263 2.2k bias / R265 -> Q251 2SA1832 -> MICPTT; C252 1 uF -> IC251 RIN1): pressing and
releasing the PTT is a DC step on the audio. The press falls into the 23U blank; the release reaches the DSP for >= 50 ms (the fw's release
debounce MIC_DEB_OFF) before the un-key word: codec clipped (E5D 1.000), limiter max reduction 17.7..19.7 dB (E5C), a click at the end of every
over. Silent-mic key: a residual +188..253 Hz -71 dBm (-50 dBc): the limiter never boosts (gain = min(1, T / env)), the compressor is off
(word 40 = 4007BDEF), so it is audio on the mic line (50 Hz harmonics 200 / 250 Hz, mic bias / supply), passed by the 100 Hz high pass.

**Changes (src/tx.inc, src/board.inc, src/dsp_rx.asm, src/gen_tx_tables.py):**
1. IC251 02 = 04 (MGAIN +12 dB; 23U +18, ICOM +21), 84 in the speaker-on list: 6 dB more ADC headroom. AK4951 has no other analogue gain:
   ALC (0BH) off at its reset value, IVOL 0 dB (91H), programmable filters off (ICOM's list). Make-up x 2.0 (+6.02 dB) in floating point on the
   DC-blocked sample, first thing in the mic term: the drive into the modulator is the 23U drive (mic gain 25 % unchanged). The chain is IEEE float
   from the codec word to tx_alc; the only fixed-point conversion is DFX_TXIF after tx_alc's bound: nothing can overflow (txcheck gate: raw full
   scale = 2.0 after the make-up, mic gain 255, TX EQ +10 dB everywhere: |z| under the ceiling, E5F 1.0, no DFX_TXIF word at the end stops).
   VOX sees the make-up level too (its thresholds keep their meaning). E1C / E56 / E57 / E5D (raw) read 6 dB lower than 23U.
2. Noise gate on the mic term (7E 07 tt ff bit 0, default ON, threshold -50 dBFS after the make-up): -15 dB when closed, open with 1 ms,
   close with 50 ms, 6 dB hysteresis, 20 ms detector decay; an open gate multiplies by exactly 1.0.
3. Mic-release mute (7E 07 bit 1): the product sends it at the RAW mic PTT release edge; the mic term ramps to 0 in 2 ms; E5D stops recording.
4. TX equalizer (7E 08): low shelf 200 Hz, peak 1 kHz (Q 1), high shelf 2 kHz, -10..+10 dB in 1 dB steps; on the mic term after the make-up and
   the gate, BEFORE the limiter and the SSB low pass (they still bound level and band). Not on the 7E 02 03 test tone, 7E 02 01 / 02, USB MOD, CW.
5. RX equalizer (7E 09, every variant): low shelf 200 Hz, peak 1 kHz, high shelf 2.5 kHz on the speaker / phones audio after the USB AF tap
   (digi decoders flat), not on the transmit monitor. EQ off or all 0 dB = not run (bit exact).
6. Cost: USB from the microphone 1509 instructions per transmit frame (gate + TX EQ +10/+10/+10 and RX EQ on: 1553; 23U 1462; limit 2500 of
   5120); receiving with the RX EQ on 1217 instructions (receive limit raised 1200 -> 1250 for the EQ: 24 % of the 5120-cycle frame).

**New debug words** (`dsp word 0xE00000kk`, then `0x80000000`; transmit images only):

| kk | Content |
|---|---|
| 60 | gate gain now (float bits): 1.0 open, 0.1778 = -15 dB closed |
| 61 | gate detector envelope re full scale after the make-up (float bits): 20 log10 = the silence / voice level in dBFS |
| 62 | RX EQ word << 16 \| TX EQ word as in effect (bit 15 on, 14..10 / 9..5 / 4..0 = gain + 10) |
| 63 | the 7E 07 word in effect (tt << 8 \| ff): `3201` = gate on at -50 dBFS, `3203` = also muted after the PTT release |

**Model results (txcheck gate / eq):** make-up: a jack tone that 23U's codec put at -40 dBFS gives the 23U RF level (within the codec model's
0.3 dB) and E57 6 dB lower. 200 Hz hum at -60 dBFS: -15.0 dB with the gate, E60 -15.0 dB, E61 about -60 dBFS; -30 dBFS speech level untouched
(E60 1.0); tone onset at the gate-off level within 10 ms; 400 ms after the voice E60 -15 dB; a -53 dBFS tail keeps it open (hysteresis). Release
mute: RF <= -60 dB re the tone within 20 ms although a raw 0.99 FS step follows, E5D keeps the voice peak. TX EQ: flat / off bit for bit; +-10 dB
per band within 0.5 dB of the RBJ design (100 Hz .. 2.3 kHz); +10/+10/+10 over-driven: max |z| under the SSB ceiling, E5F 1.0; SSB mask with
the high shelf +10: 3.0 kHz <= -40 dB, 3.5 / 4.0 kHz <= -50 dB re 1.2 kHz; test tone sha256 = 23Q; 7E 02 01 bit for bit. RX EQ: flat / off bit
for bit (dsp_rx and dsp_trx), USB AF (DAX_DET2) bit for bit with +10/+10/+10, speaker within 0.5 dB of the design.

**Expected on the radio** (product v21 = 23W built in; USB 7.074 MHz, power 10 %, Siglent via the 50 dB pad, RBW 30 Hz max hold):
1. `tx key 6 tone`: unchanged (7.074972 MHz about -21 dBm, carrier / LSB > 65 dB down) - the test tone is bit for bit 23U.
2. Silent mic, mic PTT held: `tx status` gate line: E60 **-15.0 dB** (closed), E61 = the silence level (expected -60..-75 dBFS; it was the
   +188..253 Hz residue); the residue on the Siglent **15 dB lower than v20: about -86 dBm (-65 dBc)** or in the noise. If E61 reads above
   -50 dBFS with nobody speaking the gate stays open: `tx gate 45` (or 40) and repeat.
3. Whistle as on 2026-12-14: RF tone as v20 (-28 dBm at 10 %); E57 about -25 dBFS (v20 -19, the codec 6 dB lower); **E5D about 0.05..0.1**
   (v20 1.000), E5C only a few dB (v20 -17.7..-19.7 dB), E60 0.00 dB while whistling; `tx status` shows "mic release mute sent" once per over.
4. Speech: E5A as v20 (about -16..-20 dBFS at 25 %), E57 about -25..-27 dBFS, **E5D clearly below 1.000 (about 0.15..0.35)**, E5C a few dB on
   loud syllables only; no click at the end of the over (the release mute). Envelope mask as v20 (<= -40 dB at 3 kHz).
   If E5D still reads 1.000: the clipping is elsewhere (check the "release mute sent" count first; then `tx blank 100`).
4a. Release check: key with the mic PTT, stay silent, release: the Siglent max hold shows no wide-band burst at the release (v20: limiter -18 dB).
5. TX EQ with a known step: a steady 1 kHz tone into the mic (whistle or a phone tone generator) with the RF at least 10 dB below PEP and
   E5C 0.00 dB (`tx micgain` down if needed). Note the RF level with `tx eq off`; `tx eq 0 6 0` -> +6.0 dB (+-0.5), `tx eq 0 -10 0` -> -10.0 dB,
   `tx eq 0 10 0` -> +10 dB or limited at the PEP point (E5C then < 0 dB, never above the v20 whistle level: the limiter holds);
   `tx eq 10 0 0` at 1 kHz -> +0.0 dB (low shelf: +9.3 dB at 100 Hz, +5 dB at 200 Hz), `tx eq 0 0 10` -> +0.7 dB at 1 kHz (high shelf: +5 dB at 2 kHz, +6.6 dB at 2.4 kHz). E62 shows
   the word (`0000aa0a` for 0 / +6 / 0). `tx eq off` -> the v20 level exactly.
6. RX EQ: a steady carrier giving a 1 kHz beat in USB, speaker / phones: `rx eq 0 10 0` -> 10 dB louder (by ear or a phone SPL app),
   `rx eq 0 -10 0` -> 10 dB quieter; WSJT-X / the decoders on USB audio see NO change (the USB AF level stays the same, bit for bit).
7. AM / FM by voice: as v20 plus the gate / EQ (AM m <= 0.71, FM <= 3.5 kHz deviation still hold).

# O705RX23U / 23V (TX: SSB low pass 2400 / 2100 Hz after the limiter, start-of-key mic blank, codec mic amp -3 dB), prepared 2026-12-14, NOT run on the radio

**Use 23U** (dsp_trxconv; built into product 20261214v20). 23V = dsp_trx. Both = 23S / 23T + the changes below; 23S / 23T stay as delivered
(23S radio-tested with v19).

| File | CRC32 | Size | Allow-list line |
|---|---|---|---|
| O705RX23U.LDR | 12936d7e | 107944 | `{ 0x12936D7Eu, 107944u, ... }` |
| O705RX23V.LDR | f7867cab | 107944 | `{ 0xF7867CABu, 107944u, ... }` |

Full check.sh on 23U / 23V: 119 steps PASS, 0 FAIL in one run (new steps tx_txbw, tx_blank).

**Why (radio v19 + 23S, USB 7.074 MHz, 10 %, Siglent RBW 30 Hz):** owner decision: SSB TX 2.1 - 2.4 kHz wide, not 2.9 kHz (speech -18 dB at
2.9 kHz, -26 at 3.5, -29 at 4 kHz re the 190 Hz peak; the only edge was ICOM's 2900 Hz band pass IN FRONT of the limiter). The codec peak
E1C was 1.000 in the first 300 ms after every key, the limiter's max reduction 12.5..17.6 dB: the mic supply (MICBS, switched by the
RT-core 0.6 ms before the key word, stock order) / PTT step clips IC251 at +21 dB, the DC block passes its edge into the limiter, whose
300 ms release then holds the first ~0.6 s of the over down (docs/TX_OWN.md 8.1; reproduced in txcheck blank).

**Changes (src/tx.inc, src/board.inc, src/gen_tx_tables.py):**
1. SSB low pass AFTER the 23S limiter, USB / LSB with the mic mix only (7E 02 00 xx): 7th-order elliptic, 0.2 dB ripple, 60 dB stop band,
   4 biquads. 2400 Hz: stop band from 3029 Hz, -54 dB at 3.0 kHz, <= -60 dB from 3.5 kHz. 2100 Hz: stop band from 2654 Hz, -66 dB at
   3.0 kHz. Pass-band peak exactly 0 dB. The low cut stays ICOM's word-22 high pass (100 Hz with the product's word 22 = .. .. 13).
2. SSB limiter target -4 dB of the PEP ceiling (0.23808; 23S: -3 dB, 0.26713): room for the low pass's ringing and the analytic envelope -
   the after-modulator ceiling limiter (tx_alc) never acts in any txbw over-drive case (E5F = 1.0).
3. Extension word **7E 06 mm bb**: bb 15 -> 2100 Hz, 00 -> no low pass, else (product 18) -> 2400 Hz; mm = blank in 10 ms steps (0..20).
   Defaults until the first 7E 06: 2400 Hz, 50 ms. Product v20 sends 7E 06 05 18 (or 05 15) with every voice key-up.
4. Start-of-key blank: the DC-blocked mic term of the mix = 0 for mm x 10 ms after the key, then a 10 ms linear rise (all voice modes);
   mm = 0: neither (= 23S). E1C / E1D / E56 / E57 / VOX stay on the raw sample.
5. IC251 02 = 06 (MGAIN +18 dB) instead of 07 (+21 dB), 86 instead of 87 in the speaker-on list: 3 dB ADC headroom; the drive and the raw
   mic words are 3 dB lower for the same voice (not compensated; MENU > Mic gain 25 % unchanged).
6. 7E 02 01 / 02 / 03 untouched: the internal test tone's DFX_TXIF is bit for bit 23Q / 23S (txcheck limiter sha256, USB / LSB / AM / FM).
7. Cost: USB from the microphone 1462 instructions per transmit frame (worst transmit case, over-driven USB, 1499; 23S 1360; limit 2500 of 5120 cycles).

**New debug words** (`dsp word 0xE00000kk`, then `0x80000000`):

| kk | Content |
|---|---|
| 5D | largest raw \|IN_MIC\| since the blank ended (float bits; 0 until then) - the codec peak WITHOUT the key-up |
| 5E | BLKZ (blank in frames, 48 per ms) << 16 \| the SSB low pass's edge in Hz (0 = off): `0960 0960` = 50 ms, 2400 Hz |
| 5F | lowest after-modulator ALC bound ceiling / \|z\| since the key (float bits; 1.0 = the ceiling limiter never acted) |

**Model results (txcheck txbw / blank):** the low pass alone (on / off ratio) within 0.05 dB of the design, ripple <= 0.2 dB, 3.0 kHz
-54 / -66 dB, >= 3.5 kHz <= -60 dB; the whole chain re 1200 Hz >= -1.5 dB up to the edge (ICOM's 2900 Hz band pass: -1.0 dB at 2400).
Over-drive (whistle + 2nd harmonic at gain 128, odd harmonics and white-noise bursts at gain 255): highest bin 3.0..3.5 kHz and 3.5..12 kHz
far below -40 / -50 dB re in band, E5F 1.0, max |z| below the ceiling (23S behaviour for contrast: noise bursts -9 / -12 dB out of band).
Key-up step 0.99 FS until key + 25 ms: E1C 1.0, E5D = the tone (0.0316), E5C 1.0, the tone at full level after 50 ms (no blank: E5C
-23 dB, the tone 19.9 dB down). Second key: the RF zero run 2400 frames longer (4800 for mm = 10), then a 10 ms rise.

**Expected on the radio** (product v20 = 23U built in; USB 7.074 MHz, power 10 %, Siglent via the 50 dB pad, RBW 30 Hz max hold):
1. `tx key 6 tone`: unchanged (+1 kHz at about -21 dBm as v19, carrier / LSB > 65 dB down) - the tone path is bit for bit 23S.
2. `tx status` while keyed: `SSB TX filter 100-2400 Hz, blank 50 ms (E5E)`. Silence: E5D about 0.002..0.01 (codec noise / hum),
   E1C may still read up to 1.000 (it includes the key-up); E5C 0.00 dB; E5F 0.00 dB.
3. Whistle as on 2026-12-14: the RF tone about 1 dB below v19 (-24.5 dBm; limiter target -4 dB); **E5D clearly below 1.000** (else
   the clipping is in the voice itself: lower the mic gain or the codec further); 2nd audio harmonic and 0 Hz better than v19's -37.5 / -49 dBc;
   E5F 0.00 dB.
4. Speech: envelope re the peak **<= -40 dB at 3.0 kHz and <= -50 dB at 3.5 / 4.0 kHz** (v19: -18 / -26 / -29 dB at 2.9 / 3.5 / 4.0 kHz);
   flat to ~2.3 kHz. `tx bw 2100`: the edge moves to 2.1 kHz (-60 dB at 2.7 kHz and above). E5C during speech now only a few dB
   (no key-up step); E5A 3 dB lower than v19 for the same voice (the codec 3 dB lower) - raise `tx micgain` (e.g. 35 %) if the
   speech drive is too low.
5. The first syllable right after the PTT is no longer held down (v19: up to 17 dB for ~0.6 s); about 50 ms of speech after the key is
   lost to the blank (`tx blank 30` shortens it, `tx blank 100` if E5D still shows a key-up peak).
6. AM / FM by voice: as v19, plus the blank.

# O705RX23S / 23T (TX: microphone DC block + peak limiter into the modulator), prepared 2026-12-14, NOT run on the radio

**Use 23S** (dsp_trxconv; built into product v19). 23T = dsp_trx. Both = 23Q / 23R + the changes below; 23Q / 23R stay as delivered.

| File | CRC32 | Size | Allow-list line |
|---|---|---|---|
| O705RX23S.LDR | 7fe538cb | 107136 | `{ 0x7FE538CBu, 107136u, ... }` |
| O705RX23T.LDR | 52e37fdf | 107136 | `{ 0x52E37FDFu, 107136u, ... }` |

Full check.sh on 23S / 23T: 117 steps PASS, 0 FAIL in one run (2026-12-14) (new step tx_limiter).

**Why (owner whistle test, product v18 + 23Q, USB 7.074 MHz, 10 %):** carrier -40 dBc, opposite side band -55 dBc, 2nd / 3rd audio
harmonic -34 / -47 dBc; raw mic RMS -7.5 dBFS, peak 1.000, mic gain 0x80 (x 4). The model shows the codec DC (0.0172 FS) does NOT reach
the RF in 23Q (every voice mode has a high pass in front of the modulator: carrier -126 dB with a DC on the mic, group mic). The
over-drive does: the whistle came ~16 dB over the SSB PEP point into the modulator, and the complex-envelope limiter after the
modulator (tx_alc) took all of it - envelope limiting of a tone plus its 2nd harmonic puts 3rd-order products at exactly 0 Hz and at
3 f (docs/TX_OWN.md 7.1).

**Changes (src/tx.inc, src/board.inc):**
1. DC block on IN_MIC, one pole at 100 Hz, unity at Nyquist; runs every frame. IN_MICH (filtered) goes into ICOM's mix; VOX, E1C / E1D and
   E56 / E57 stay on the RAW sample.
2. Peak limiter / AGC, mic mix only (7E 02 00 xx), after the band pass / FM filters, before CTCSS / DTCS and the modulator: env =
   max(|x|, env), 10 ms hold, 300 ms release; gain = min(1, T / env); |audio| <= T always. T = -3 dB of the mode's full scale: SSB
   0.26713 (= 0.70795 x the PEP ceiling 0.37733), AM 0.70795 (m = 0.71), FM / FM-N 0.70795 x the rated deviation (3.54 / 1.77 kHz).
3. 7E 02 01 / 02 / 03 untouched: the internal 1 kHz test tone is bit for bit as 23Q (txcheck limiter: sha256 of the first 26000
   DFX_TXIF words, USB / LSB / AM / FM, with and without a -0.5 dBFS mic tone).
4. Cost: 99 instructions more in the code; USB from the microphone 1360 instructions per transmit frame (26.6 % of 5120 cycles, limit 2500).

**New debug words** (`dsp word 0xE00000kk`, then `0x80000000`; float bits):

| kk | Content |
|---|---|
| 59 | IN_MICH mean (after the DC block), exponential over 0.5 s: ~0 when the DC block works (E56 still shows the codec's DC) |
| 5A | modulator input mean square re the mode's full scale (SSB 0.37733, AM / FM 1.0), 0.5 s, updated while keyed (mic mix): RMS dBFS = 10 log10 |
| 5B | limiter gain now (1.0 = no reduction) |
| 5C | lowest limiter gain since the key (= the largest reduction); 1.0 at every key |

**Model results (txcheck group limiter):** DC 0.0172 / 0.5 FS on the mic: USB / LSB |z| exactly 0, AM carrier flat, FM no offset,
E59 ~2e-4 of the DC, E5A 0. Full-scale sine (-0.1 dBFS, gain 128 and 255, 300 Hz / 1 kHz): SSB tone 0.1873 = the target, max |z| 0.188
(the ceiling limiter 0.2645 never acts), THD -74..-96 dB; AM m = 0.709; FM 3540 Hz, FM-N 1770 Hz; E5B = T / input within 1 %.

**Expected on the radio** (product v19 = 23S built in; USB 7.074 MHz, power 10 %, Siglent via the 50 dB pad, RBW 30 Hz max hold):
1. `tx key 6 tone`: the same as v17 / v18 - +1 kHz at about -30.6 dBm, carrier and LSB > 65 dB down (the tone path is unchanged).
2. Silence (mic PTT, nobody speaking): `tx status` E56 about 0.0175 (raw DC as v18), **E59 about 0.0000x**, E5C 1.0 (0.00 dB, the
   limiter never acted), E5A about -50..-60 dBFS.
3. Whistle at the same level as on 2026-12-14 with the v19 default mic gain 25 %: the RF tone about -21 dBm again (PEP limited) or a
   little lower; **2nd harmonic and the 0 Hz "carrier" much lower than -34 / -40 dBc** (target: better than -45 dBc; if the 2nd
   harmonic stays, it is in the codec / mic chain itself = raw peak 1.000: then lower the codec mic amp, not the DSP gain);
   `tx status` max reduction (E5C) about -5..-12 dB, mod. input RMS (E5A) about -6..-7 dBFS.
4. Normal speech at 25 %: E5A about -15..-10 dBFS, E5C a few dB; adjust with `tx micgain` until E5C shows a few dB on the loud
   syllables only.
5. AM / FM by voice: AM never over-modulates (m <= 0.71), FM peak deviation <= 3.5 kHz (FM-N 1.8 kHz).

# O705RX23Q / 23R (TX: microphone format / slot), prepared 2026-12-13, NOT run on the radio

**Use 23Q** (dsp_trxconv). 23R = dsp_trx. Both keep 23O's SPORT3 A drain.

| File | CRC32 | Size | Allow-list line |
|---|---|---|---|
| O705RX23Q.LDR | e695e681 | 106536 | `{ 0xE695E681u, 106536u, ... }` |
| O705RX23R.LDR | 5cadc5e8 | 106536 | `{ 0x5CADC5E8u, 106536u, ... }` |

Full check.sh on 23Q / 23R: 116 steps PASS, 0 FAIL in one run (new step tx_mic; pin_audio now expects IC251 00 = c2).

**Radio 23O.** With nobody at the microphone, 1C / 1D = 3F7FFFFE (0.999999). A raw word 7FFFFFxx gives that value.

**Format check (all the same as stock 3.06, so the format is not the fault):**
- AK4951 05 = 5B: DIF1-0 = 11 = I2S, both directions [AK4951 datasheet p.38, Table 20]. EXT slave.
- SPCTL3 = 0x4189F0 then +SPEN: SLEN 31 (32-bit slot), OPMODE 1 (I2S, 1-bit delay done by the SPORT), L_FIRST, FS_BOTH. ICOM writes the same 0x4189F0 (sw:0012d70a), then ORs 0x13C0001 (DMA + enables, sw:0012d79a).
- ICOM reads SPORT3 B by chained DMA (CPSP3B 0x44F = TCB b8709: 8 words at b87c2, IM 1). It copies the buffer, then converts the ODD words, which are the R slot (every second word, from offset 0x19; sw:001257bf). The conversion (sw:001257b1..b3) masks the low 8 bits (AND 0xFFFFFF00), converts to float and scales by 2^-31 (constant 0x30000000). 23O did FLOAT BY -31 without the mask. That gives the same value to within 2^-23, so it is not the cause; 23Q now masks as stock does.
- **DC high-pass:** stock has none in this conversion. The codec's HPF1 is off (1B = 00, as ICOM writes it). So 23Q adds none.

**Cause (reproduced in the model).** The codec ran stereo (00 = C3: PMADL + PMADR). L = LIN1, an open pin (CP255, SM p.81); R = RIN1, the microphone. 23O read exactly two words per frame and took the second. A frame with only one word waiting moves that pairing onto L for good. The new model option SR_SPORT_SLIP=3:1:4000 (one SPORT3 B word lost) does this. A full-scale level on LIN1 then gives:
- raw words `09cfc000 7fffff00 0ab5d400 7fffff00 ...`;
- IN_MIC mean 0.95;
- a carrier only, no microphone audio.

That matches the radio.

**Fix:**
1. Codec mono ADC: 00 = C2 (and C6 for speaker-on) instead of C3 / C7. PMADL = 0, PMADR = 1 gives "Lch data = Rch data = Rch input signal" [AK4951 datasheet p.39, Table 21], so both slots carry RIN1. This is the only codec write that differs from ICOM.
2. The reader reads every waiting word (up to 3). It keeps the newest R-slot word (odd word number, as stock does); with no word waiting it keeps the previous sample.

With the fix, all three model cases (clean, LIN1 at +FS, LIN1 at +FS plus a lost word) transmit the 1 kHz microphone tone within 0.00 dB of the reference, with the carrier at -126 dB. The old stereo setting fails the lost-word case, as on the radio. This is the new txcheck group `mic`, which is in check.sh.

**New debug words** (`dsp word 0xE00000kk`, then `0x80000000`):

| kk | Content |
|---|---|
| 4E | Read it FIRST: it snapshots the ring and returns the oldest of the last 8 raw RXSP3B words |
| 4F..55 | The other 7 words of the snapshot, oldest to newest (no low-byte mask) |
| 56 | IN_MIC mean, float bits, exponential over 0.5 s |
| 57 | IN_MIC mean square, float bits; RMS = sqrt |
| 58 | N = SP3BN at the snapshot |

Word 4E + k is word number N - 8 + k. Its slot is (N + k) & 1: 0 = L (LIN1), 1 = R (RIN1, the microphone). The reader takes slot 1.

**What to expect with nobody at the microphone:**
- the raw words are small (for example FFFFF3xx / 00000Axx);
- L and R pairs are almost equal (mono);
- 56 is about 0;
- 57 is tiny (below 1e-6 for -60 dBFS);
- 1C / 1D are no longer 0.99999.

**Diagnosis from the words:**
- Words 7FFFFFxx / 800000xx on one slot only would mean the pairing or a slot fault.
- Words 7FFFFFxx on both slots while the microphone is silent would mean a 1-bit shift (I2S delay mismatch). A negative sample shifted right with a 0 on top reads near +full scale. This is not expected, since SPCTL3 and 05 equal stock.

# O705RX23O / 23P (TX: microphone fix), prepared 2026-12-13, NOT run on the radio

**Use 23O** (dsp_trxconv). 23P = dsp_trx.

Full check.sh on 23O / 23P: 115 steps PASS, 0 FAIL in one run.

The ccheck `audio` comparison (assembly vs C recalc) now starts the signal after the set-up words. In CW it accepts a BFO NCO started one frame apart, with equal level and the same line; the recalc results themselves are still compared word for word by `equiv`.

## Radio, 23M

- The test tone worked: SSB is clean (opposite sideband and carrier > 65 dB down).
- The microphone: 1E = 2 RXSP3B words in all; SPCTL3 = E54189F1.

**Reading SPCTL3 = E54189F1 (HWR SPCTLx bits):**
- 31..30 DXS_A = 11: A full;
- 29 DERR_A = 1;
- 28..27 DXS_B = 00: B empty;
- 26 DERR_B = 1;
- control part 0x4189F1 = FS_BOTH, SPEN_B, SPEN_A, I2S, 32 bits.

So the reader tested the right bits (B status = bits 28..27), and the enable sequence was right (bit 24 SPEN_B, bit 0 SPEN_A). Your hypothesis (b) was it.

**Cause.** With FS_BOTH (needed with both channels in I2S, as ICOM sets it), the two channels move together. SPORT3 A (DFR_SCIF, the wide scope's link) was never read outside the wide scope, so its buffer was full after the first frame. From then on neither channel took a word: B got its 2 words, then nothing, and both error bits are set.

**Model.** New behaviour of the runner, always on: receive with FS_BOTH, both channels on, core reads — a full buffer on either channel stops both, and DERR_A / DERR_B are set (sticky).

| Image | RXSP3B words | TX output |
|---|---|---|
| 23M (rebuilt from its LDR) | 2, as on the radio | 0 |
| 23O | 51014 in 0.5 s | SSB at 0.2645 |

**Fix.** Every frame, tx_rdmic reads and drops up to 3 SPORT3 A words whenever the wide scope does not use A (scope off or a narrow span); in the wide scope sct_w reads A. The "drain both channels every frame" mode is therefore the default whenever A is not in use.

## New debug words

| kk | value |
|---|---|
| 4B | RXSP3A words drained since power-up (about 96000 a second) |
| 4C | SPCTL3 1 ms after the key (want DXS_B not stuck, DXS_A not 11) |
| 4D | SPCTL3 bits 31..26 ORed over every frame since power-up (the error history; DERR bits from the first frames before the drain began may show) |

**Codec log result field.**
- 23M: the low byte was TWIIRPTL & 0x30, so the possible values were 00 (wait ran out), 10 (TWIMCOM done), 20 (TWIMERR), 30 (both).
- 23O: the low byte is the whole TWIIRPTL low byte (bit 4 = 0x10 TWIMCOM done, bit 5 = 0x20 TWIMERR error, other bits as the hardware sets them), and bit 8 = the wait ran out.
- Entry format: reg << 24 \| value << 16 \| (bit 8) \| TWIIRPTL low byte.
- Please print the raw low 16 bits instead of a decoded word; the value 23M sent can be read off the same way.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX23O.LDR | 106068 | `dab908f7` | `{ 0xDAB908F7u, 106068u, "open705 dsp_trxconv 23O" }` |
| O705RX23P.LDR | 106068 | `f76ec319` | `{ 0xF76EC319u, 106068u, "open705 dsp_trx 23P" }` |

# O705RX23M / 23N (TX: microphone path debug), prepared 2026-12-13, NOT run on the radio

**Use 23M** (dsp_trxconv). 23N = dsp_trx.

Full check.sh on 23M / 23N: 115 steps PASS, 0 FAIL in one run. The cosim `retune` test now re-sends the last gate word at its end: the CPU model's 16-word drain can end a put BUSY, and the firmware never does.

Radio, product v15 + 23K: SSB with the microphone gave no RF; the voice detector was never on and the COMP meter stayed 0. Carrier, CW and TUNE were fine. So the microphone samples never reached the modulator.

## Mic path, checked against the service manual and ICOM 3.06

**Board (SM p.81, crop of IC251, `tools/smview.sh crop 81 640 150 360 160`).** AK4951 IC251 pin 6 RIN1/DMCLK goes through C252 1 µF to EP253, the MIC line. The other pins:
- pin 7 LIN1/DMDAT: test point CP255;
- MPWR1 / MPWR2 / LIN2 / RIN2: CP256 / CP251 / CP252 / CP253;
- pin 12 SDTO = DAR_MIC1 via R257;
- pin 13 LRCK = FRM, pin 14 BICK = BCLK, pin 15 MCKI = MCLK.

The codec therefore runs on the same BCLK / FRM as SPORT4. The mic bias comes from IC261, switched by MICBS from the CPU, not by the DSP.

**Codec registers.** Our IC251 list (board.inc AKTAB1) is ICOM's write for write [docs/ref/ak4951.md 1]:
- 00 = C3: PMPFIL, PMVCM, PMADR, PMADL;
- 02 = 07: MGAIN +21 dB;
- 03 = 00: INL = LIN1, INR = RIN1, single-ended (MDIF 0), so the mic is the R channel, as on the board;
- speaker on later: 00 = C7.

**Routing.** SRU_DAT1 = 0x05012189: SPORT3_DB_I = code 18 = DAI_P19 = DAR_MIC1. SRU_PBEN3: P19 = 0 = input. Both match ICOM (docs/ref/sharc.md 5).

**Differences from ICOM, all fixed in 23M:**
1. **How the transmit inputs were read.** 23K read SPCTL3 / RXSP3B (and SPORT0 A, 5 B) through I4 / I5 = the IOP addresses 0x401 / 0x467 with M4. A DAG access with a small I value failed on this silicon before (10P: `DM(imm, I4)` with a small I4). 23M reads these registers with absolute addresses, as ICOM does.
2. **SPORT3 set-up.** ICOM: SPCTL3 = 0x4189F0 with FS_BOTH and both channels off [I 12d70a], then both enables in one write [I 12d790..]. 23K wrote B alone in tx_init and ORed A in later, without FS_BOTH. 23M (TX images): 0x004189F0, then 0x014189F1. The receive images still write only 0x000189F1 (TX-safety contract).
3. **Data transfer.** ICOM feeds SPORT3 by chained DMA; ours reads by core with the buffer status checked first (no core hang).

## Debug words (`dsp word 0xE00000kk`, then `0x80000000`)

| kk | value |
|---|---|
| 1C | largest \|IN_MIC\| since the key (float bits; a whistle should give > 0.01; model with a -20 dBFS tone 3DCCCCD0 = 0.1) |
| 1D | largest \|IN_MIC\| since power-up (float bits) |
| 1E | words read from RXSP3B since power-up (about 96000 a second while the codec delivers) |
| 1F | SPCTL3 now (want …4189F1; bits 28..27 DXS_B, 26 DERR_B) |
| 20 | SRU_DAT1 (want 05012189) |
| 21 | SRU_PBEN3 (want 0101F79B) |
| 22 | codec register writes logged (39 = both codecs complete) |
| 23 .. 49 | log entry n = kk - 0x23 |

Log entry format: reg << 24 \| value << 16 \| TWI result (10 = done, 20 = not acknowledged, 00 = timed out). The dummy command (entries 23 and 0x23 + 15) is expected not to be acknowledged on silicon.

**Reading the result.**
- 1E growing and 1C / 1D 0: the codec sends silence. Check the bias, MICBS, the ADC power, and the log for NAKs on IC251 writes.
- 1E not growing: SPORT3 B receives nothing (clock or enable).
- 1C > 0 but still no RF: the modulator or what follows.

## Test tone (DEBUG, transmit images only)

7E 02 03 00 (mm = 3) replaces every TX audio input with an internal 1 kHz tone of 0.25. In USB that is RF 1 kHz above the carrier at |z| = 0.175 of full scale, under the SSB ceiling. 7E 02 00 00 goes back to the normal sources.

It proves the SSB modulator → FPGA → RF chain without the microphone. txcheck `data`: +1000 Hz at 0.1752, image -64 dB, a mic tone -128 dB.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX23M.LDR | 105780 | `c52ccd63` | `{ 0xC52CCD63u, 105780u, "open705 dsp_trxconv 23M" }` |
| O705RX23N.LDR | 105780 | `85190440` | `{ 0x85190440u, 105780u, "open705 dsp_trx 23N" }` |

# O705RX23K / 23L (TX debug, SPORT2 A), prepared 2026-12-13, NOT run on the radio

**Use 23K** (dsp_trxconv, with the converter set-up of B). 23L is the same program as dsp_trx.

Full check.sh on 23K / 23L: 115 steps PASS, 0 FAIL in one run.

## Radio 2026-12-13, 23J: TXERR after 10 ms, E0000012 = 01000001, no RF

**Likely cause: 23J's watchdog itself.** It counted frames with a backlog of 4 or more words in the queue, not frames without progress. If SPORT2 A starts shifting a couple of frames after its enable, the queue keeps a standing backlog of 4..6 words for good while 2 words a frame go out. The watchdog then ends a working transmission after 10 ms.

Model (new runner variable `SR_SPORT_LATE=sport:frames`, channel A shifts nothing in its first n enabled frames):

| Late start | 23J (rebuilt from its LDR) | 23K |
|---|---|---|
| 1 frame | runs | runs |
| 2 frames | TXERR after 10 ms (TXFS 215.2..226.3 ms) | key held to the end |
| 4 frames | TXERR, 2 drops | key held to the end |

This matches the radio log. Since 23J's TXERR ended every key after 10 ms, the missing RF does not show whether SPORT2 A shifts.

**Routing, compared with ICOM 3.06 (FUN_sw_0012d949 and the fields replayed in docs/ref/sharc.md 5) and with our SRU writes in board.inc:**
- every SPORT clock = DAI_P04: SRU_CLK0 = 0x06318C63, all six 5-bit fields = 3;
- every SPORT frame sync = DAI_P14: SRU_FS0 fields = 0x0D;
- DAI_P03 pin source = SPORT2 DA (code 24) in SRU_PIN0 = 0x04C61794;
- the P03 pin buffer is driven: SRU_PBEN0 field = 1.

So SPORT2 A gets the same BCLK / FRM as the working SPORT4 A.

**Stock SPORT2 sequence.**
- SPCTL2 = 0x024189F0 with SPEN off [I 12d701..12d707].
- Then SPEN_A, SPEN_B and the chained DMA bits in one OR [I 12d790..12d797: |= 0x13C0001].
- Off: AND 0xFEC3FFFE [I 12d7df..12d7e6].
- Stock feeds both channels by chained DMA and keeps them running.

**23K now does the same with core writes:**
- At the key: SPCTL2 = 0x024189F0 (both off), then 0x034189F1 (both enables, FS_BOTH).
- At the drop: 0x020189F0, then the receive value 0x030189F0.
- The receive images keep SPORT2 A off (the TX-safety contract).

**New watchdog.** Counts only frames with a backlog of 4 or more and not one word written since the previous frame, 480 frames in a row. An unclocked SPORT2 still ends the key after 10 ms.

**Key-time debug words (read with `dsp word 0xE00000kk` then `0x80000000`):**

| kk | value |
|---|---|
| 12 | TXERR << 24 \| words dropped |
| 13 | SPCTL2 read back right after the key's enable write (want …4189F1 plus the status bits) |
| 14 | SPCTL2 read back 1 ms (48 frames) later: DXS_A in bits 31..30 |
| 15 | words written to TXSP2A in that first ms (about 96 if A shifts 2 a frame; the model gives 90) |
| 16 | words written since the key |
| 17 | SRU_CLK0 read back at the key |
| 18 | SRU_FS0 |
| 19 | SRU_PIN0 |
| 1A | SRU_PBEN0 |
| 1B | largest backlog << 16 \| frames without progress |

**Reading the result.**
- Word 15 / 16 growing by about 2 per frame: SPORT2 A shifts. If RF is then still missing, the cause is after DFX_TXIF.
- Words 15 / 16 near 0 with DXS_A full in word 14: A really does not shift.

**Tests.** txcheck `safety`: unclocked SPORT2 (TXERR, no hang), late start (no TXERR, carrier 0.2645 to the un-key), un-key clears TXERR.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX23K.LDR | 105144 | `2d8a136f` | `{ 0x2D8A136Fu, 105144u, "open705 dsp_trxconv 23K" }` |
| O705RX23L.LDR | 105144 | `2aed5de7` | `{ 0x2AED5DE7u, 105144u, "open705 dsp_trx 23L" }` |

# O705RX24C / 24D (receive) and O705RX23I / 23J (transmit), prepared 2026-12-10, NOT run on the radio

Three radio failures are fixed in all four images. The lost-word fix (frame announcement, 23C) stays.

Full check.sh: 115 steps PASS, 0 FAIL in one run. New in it: cosim `wedge`; `retune` with seeds until words race; txcheck `safety` with SPORT2 unclocked.

## 3. Wide span wedged the DSP (24B + OWN18, 6C020401: link and audio dead until a reboot)

**Cause.** sct_w read SPORT3 A (DFR_SCIF) with two unbounded loops inside sample: the entry drain, and "read while a word waits". A receive buffer that never runs empty keeps the core there for good:
- no link poll, so the 6C words are not taken and HSK0 stays as it was;
- no samples, so no audio.

**Model.** New runner variable `SR_SPORT_RXSTUCK=mask` (those receive buffers always hold a word). cosim group `wedge`: span 4 at 20 frames/s with SPORT3 stuck.
- 24B (rebuilt from its LDR): the polls are not answered, there are 0 status words, and USB AF ends at -240 dBFS.
- 24D: every poll answered, 7E 00 -> FE4F01AD, USB AF -31 dBFS.

**Fix.** The drain reads at most 16 words; the capture loop at most 6 words a call (2 a frame normally). Words beyond that are left to the SPORT.

## 1. Scope bins all 0xFF (24B on the radio, header and sequence correct)

**The model does not reproduce it.** I tried two things that could make the model behave like silicon:
- RAM filled with NaN before the program loads (new runner variable `SR_RAMFILL=7FC00000`): 24B-equivalent code still drew a correct scope.
- MISO idling high while SPIEN is off (new model behaviour): no change.

**What the signature points to.** The header and sequence arrive correctly, so the link carries the frame. Every bin being 0xFF is what FIX of a NaN power gives (low byte FF); one NaN in the FFT reaches all 240 groups. A MISO idling high would have spoiled the header too.

**The change I suspect.** Between 22B (worked on the radio) and 24B, the scope's compute path changed in 22C, and 22C never ran on the radio:
- split-complex buffer and sine tables in block 2;
- data moved over the PM bus with type-1 dual moves.

The exact silicon mechanism is not known.

**What 24C/24D and 23I/23J do.**
- They run the 22A / 22B window / FFT / power / bin steps again, with the 22A tables (interleaved buffers, bit-reversal offsets, nothing in block 2 for the narrow scope).
- The 22C steps are kept in src/scope_fft22c.inc (not included).
- The announcement no longer writes TXSPIB: with SENDZ the CPU's first read gets 0 anyway.
- The wide scope costs about 9.8 % of the core again, the 22A figure.

**Two radio checks would help:**
- 10P index 2/4: SYSCTL at kernel entry, to see whether IMDW2 (block 2 as 40-bit) is set;
- whether the wide scope of 22B ever looked right (its EQ table is in block 2).

**Speaker debug words.** E000000A "speaker samples written" is a stale counter, never incremented since the speaker queue of 20, so it always reads 0. E000000B = speaker samples dropped with the queue full: a few hundred over the uptime, from the longest frames.

## 2. Keyed: the DSP stops serving the link (23H + OWN18T)

**Reproduced in the model.**
- New runner variable `SR_SPORT_NOCLK=mask`: those SPORTs get no clock.
- A core write into such a SPORT's full transmit buffer (BHD = 0) now stops the core and prints `CORE HANG`.
- 23H, keyed with SPORT2 unclocked: `CORE HANG ... SPORT2A at pc 08d324`, and the link dead.

**Cause found in our SPCTL2.** 23H enabled SPORT2 A beside B in I2S mode without FS_BOTH (bit 22). The HWR (table 11-9) marks that bit "Reserved (=1) if both channels", and ICOM's SPCTL2 = 0x024189F0 has it set. The transmit images now write 0x034189F1 when they key.

**The core can no longer hang on DFX_TXIF.**
- Every TXSP2A word goes through an 8-word queue (tq_put2 / tq_flush, also flushed from the main loop) and is written only while DXS_A shows room. A full queue drops both words of a frame (counted).
- A backlog of 4 or more words for 480 frames (10 ms) ends the transmission: TXERR = 1, TXFS low, and TXSP2A is no longer written.
- Re-sending the key word does not bring it back; an un-key word (word 00 without bit 23) clears TXERR.
- Debug word E0000012 = TXERR << 24 | words dropped.
- The 10 ms threshold tolerates the few ms of BCLK stop that `fpga dbg` causes while keyed.

**Tests (txcheck `safety`, both with SPORT2 unclocked).**
- Keyed: no core hang; TXERR = 1; TXFS 215.23..226.25 ms; the 7E 00 query at 650 ms answered.
- Keyed then un-keyed: TXERR cleared, about 2730 receive status words in the run.

**Routing.** The SRU routing of SPORT2 (clock DAI_P04, frame DAI_P14, A out on DAI_P03 with the pin driven) is ICOM's word for word (board.inc).

**FPGA agent's recommendation.** Keep SPORT2 A enabled all the time and send zeros in receive, as stock does. I did not follow it: the receive images keep SPORT2 A off, which is the TX-safety contract (the dsp_rx safety test checks that SPCTL2 is written once with 0x030189F0).

## Regression test

cosim `retune` now runs seeds until at least 3 words have raced a frame start. On 24C, seed 1 alone raced 0 times, which made the single-seed test pass without testing anything.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX24C.LDR | 104568 | `9603f532` | `{ 0x9603F532u, 104568u, "open705 dsp_rx 24C" }` |
| O705RX24D.LDR | 104568 | `c56bcd3c` | `{ 0xC56BCD3Cu, 104568u, "open705 dsp_conv 24D" }` |
| O705RX23I.LDR | 104568 | `fed1971c` | `{ 0xFED1971Cu, 104568u, "open705 dsp_trx 23I" }` |
| O705RX23J.LDR | 104568 | `adb9af12` | `{ 0xADB9AF12u, 104568u, "open705 dsp_trxconv 23J" }` |

# O705RX23G / 23H (TX images + output attenuation word 7E 05), prepared 2026-12-09, NOT run on the radio

23G / 23H = 23E / 23F + word **7E 05 00 LL**: LL = 0..60 dB (larger values are taken as 60) of attenuation on EVERY transmit output (carrier, CW, SSB, AM, FM, data), applied after the modulators. The final stage multiplies by 10^(-LL / 20).

**Default.** LL = 0: the factor is not applied at all (TXATTON = 0).

**Full check.sh on 23G / 23H.** 114 steps PASS, 0 FAIL.

**Capability.** 7E 00 reply bit 15 (FE 4F 81 E7 in 23G / 23H; bit 15 is 0 in the receive-only images).

**txcheck `att`.**
- LL = 32 on the stock RTTY-mark carrier gives |z| = 0.006643 = 0.2645 x 10^(-32/20) (0.000 dB off). LL = 12 is exact as well; LL = 0x63 is clamped to 60 dB (0.002 dB off).
- LL = 20 gives -20.000 dB in USB, CW, AM and FM.
- LL = 0 is bit-exact: 7E050014 followed by 7E050000 gives DFX_TXIF bit for bit equal to 7E050000 sent twice, with the same word timing, in all four modes.
- CW without any 7E 05 word against 7E050000: bit for bit equal over the common length.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX23G.LDR | 110504 | `926e4e24` | `{ 0x926E4E24u, 110504u, "open705 dsp_trx 23G" }` |
| O705RX23H.LDR | 110504 | `eeb42580` | `{ 0xEEB42580u, 110504u, "open705 dsp_trxconv 23H" }` |

# O705RX24A / 24B (RECEIVE ONLY, for normal use), prepared 2026-12-09, NOT run on the radio

Full check.sh on 24A / 24B (with 24A / 24B as the cosim radio images): 113 steps PASS, 0 FAIL.

24A / 24B = variants dsp_rx / dsp_conv (TX_ENABLE = 0, as 22B), built from the same sources as 23E / 23F: the frame announcement (23C fix: no command word lost to a scope frame) and the CW side tone in receive.

**Which image when.** The radio runs 24B for receive; 23F is only for transmit tests.

**The transmit code is inert in these images:**
- No TXREQ, no SPORT2 A / 0 A / 5 B, no TXFS, no DAC words.
- txcheck `safety`: dsp_rx with transmit words gives no DFX_TXIF word and never drives TXFS high; reply classes contain no 2; capability bits 1 (transmit) and 3 clear.
- The only part of tx.inc that runs is the side tone (word 00 bit 21: txcheck `stone`).

Capability: FE4F01E5 (24A).

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX24A.LDR | 110348 | `5dba5a20` | `{ 0x5DBA5A20u, 110348u, "open705 dsp_rx 24A" }` |
| O705RX24B.LDR | 110348 | `a1f782b1` | `{ 0xA1F782B1u, 110348u, "open705 dsp_conv 24B" }` |

# O705RX23E / 23F (23C / 23D + CW side tone in receive), prepared 2026-12-09, NOT run on the radio

23E / 23F = 23C / 23D + the receive-mode CW side tone (docs/CW_KEYER.md 4.2), in every variant (dsp_rx with TX_ENABLE = 0 as well). Use 23F.

**Keying and settings.**
- Keyed by word 00 bit 21; bit 23 does not need to be set, and the tone is not gated by transmit.
- Pitch from word 43: 300 + 5 x bits 14..8 Hz.
- Linear envelope from word 22 bits 5..4: 2 / 4 / 6 / 8 ms.
- Levels from byte 1 of word 50 (speaker, tone switch word 01 bit 12) and of word 51 (USB AF, tone switch word 01 bit 15), each 6.0 x trunc(0.7 x byte) / 255, as ICOM's mixer vectors.
- Word 52's output (DAX_DET2 slot 0) is not driven by our program, so it has no side tone.
- Class-0 bit 25 is set while the tone sounds.
- Cost while idle (key up, envelope 0): 10 instructions per frame. This keeps the iqcheck budget, mode 3, within 1280.

**Capability.** Bit 7 of the 7E 00 reply (FE 4F 01 cc) means "side tone in receive". dsp_rx answers FE4F01E5, dsp_trx FE4F01E7.

**Tests (txcheck `stone`, both images).**
- pitch 600 / 700 / 500 Hz;
- levels within 0.3 dB of ICOM's law;
- envelope 10-90 % = 0.8 x the word-22 time;
- silent after the key;
- USB AF tone through word 51;
- not keyed = speaker and USB AF bit for bit unchanged;
- in dsp_trx, bit 21 in receive (USB / CW / AM / FM, mic tone present) gives no DFX_TXIF word and never raises TXFS.

The dsp_rx safety test now allows the side tone's 7 words in TXD, TONE_ST and LK_CL0 bit 25; everything else of tx.inc must stay zero.

Full check.sh on 23E / 23F: 113 steps PASS, 0 FAIL in one run. This includes `retune` (the 23C fix) and `stone`.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX23E.LDR | 110348 | `490ebef1` | `{ 0x490EBEF1u, 110348u, "open705 dsp_trx 23E" }` |
| O705RX23F.LDR | 110348 | `b5436660` | `{ 0xB5436660u, 110348u, "open705 dsp_trxconv 23F" }` |

# O705RX23C / 23D (fix: receiver held after quick retunes), prepared 2026-12-09, NOT run on the radio

**Radio, 22B + OWN17.** After many retunes with the scope on, the USB AF went digitally silent and the S-meter read 0, while the FPGA was alive. A reboot cleared it.

**Cause.** A command word was lost on the link:
- The DSP started a scope frame (SPI to transmit DMA, HSK0 high) in the gap between the CPU's HSK0-low test and the CPU's word.
- The word was therefore clocked into the transmit DMA and lost.
- When the lost word was the release word of a retune (01xxxx50 after the hold 01xxxx51), the DSP stayed held: S-meter 0 while held, USB AF ramped to zero.
- The CPU never re-sends an unchanged word, so the state latched.

**Reproduced in the model.** New cosim op `putd`: the CPU's latency between its HSK0 test and its word, 5..600 us. With 150 retunes and the scope at 30 frames/s, 23B lost 3 words, CMDTAB word 01 stayed 01845E51, and USB AF ended at -240 dBFS.

**Fix (src/scope.inc, board.inc).**
- A frame is now ANNOUNCED: HSK0 goes high while the SPI keeps receiving, and TXSPIB = 0, so the CPU's first read gets 00000000, which is class 0 and ignored.
- The frame goes out (sc_go) when the CPU's read word FFFFFFFF arrives.
- A racing command word is received normally. SC_NCOL counts these; there were 14 in the test, and none was lost.
- A reply of the link, or 100 ms without a read, ends the announcement.

**Regression test.** cosim `retune` (check.sh step 13) checks that 15 words raced a frame start, that the DSP's last word per opcode equals the CPU's, and that USB AF is alive at the end.

**Full check.** 108 steps PASS on the first run. The 4 fuzz steps failed only because the announcement writes TXSPIB, which the fuzz baseline (quiet run) had never seen. The scope was added to the baseline's feature words, and those 4 steps were re-run: all PASS.

**CPU-side note.** The CPU model's drain reads 16 words while a frame has 61, so a few model puts end BUSY. The firmware reads frames whole (scope_frame), so this is a limit of the model only.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX23C.LDR | 109880 | `efcf9bd7` | `{ 0xEFCF9BD7u, 109880u, "open705 dsp_trx 23C" }` |
| O705RX23D.LDR | 109880 | `890c9995` | `{ 0x890C9995u, 109880u, "open705 dsp_trxconv 23D" }` |

# O705RX23A / 23B (TRANSMIT: own code), prepared 2026-12-09, NOT run on the radio

The owner decided on 2026-12-09 that no ICOM code is used and that our IF-DSP transmits. TX tests go only into the 50 W 30 dB load with the Siglent.

**What 23 is.**
- 23A / 23B = 22C / 22D with TX_ENABLE = 1: 23A is variant dsp_trx, 23B is dsp_trxconv. Receive needs B, so use B for transmit too.
- The transmit path is src/tx.inc, until now simulation only (txcheck ssb / cw / am / fm / data / alc / switch / keying / ctcss / vox / budget / safety).
- Key: word 00 bit 23 = 1 AND bit 22 = 0.
- Modulator: chosen by word 22 bits 23..16.
- Levels: words 58 / 59 / 7E 02; CW keying from word 00 bit 16; RTTY mark / space from bit 15; RF ramp from bit 4.
- TXFS goes high with the key word and drops at the latest 48 frames after un-key.

**Wire format (DFX_TXIF = SPORT2 A).**
- I2S, 48 kHz, 24 bits left-justified.
- L (first word) = Q, R = I, as ICOM's program on the link (fpga/SPEC.md 4.2: a USB tone is R + jL at +f) and as DFR_RXIF. 22 and earlier wrote I first.
- Carriers (CW, RTTY mark, FM, tune / DV) |z| = 0.37733 x 0.70087 = 0.2645 of the word range (ICOM 0x3EC18937 at 12edfb / 12eeea / 12efd5). RTTY and tune were at 1.0 x 0.70087 before 23.
- SSB / data limiter ceiling = 0.2645 too (PEP = CW carrier power, coordinator's decision).
- AM as stock: 0.5 x (1 + m x) x 0.70087, so peaks reach 0.70. The FPGA DUC gets headroom up to 0.75 FS per component.

**Refresh rule (new).**
- A transmission ends TX_REFRESH = 1.0 s after the last word 00.
- It stays off until the next word 00, whatever other words arrive.
- The CPU re-sends its current word 00 (e.g. 00800912) at least once a second; every 200 ms is recommended.

**First carrier (stock adjust-mode RTTY words, M_TX.md 7).**
- Words: 22040413, 4221c222, 58000000, then key 00800902, 00800912 (+ refresh); un-key 00800902, 00400902.
- Model: steady carrier |z| = 0.2645.
- Rise 10-90 % 17.6 ms (ramp 9.47e-4 per sample, after the 41 ms hold-off of the first key); fall 2.8 ms.
- CW: rise 5.8 ms, fall 3.2 ms.

**Safety (txcheck `safety`, transmit only under these exact conditions).** Full check.sh: 111 steps PASS, 0 FAIL. Checked on dsp_trx:
- not keyed: speaker output bit-identical to dsp_rx in USB / LSB / CW (the signal starts after the set-up words); no DFX_TXIF word; TXFS never high.
  A command word can take effect one frame later in dsp_trx: its extra work moves the polled link. A burst of words with a signal already present can therefore leave the receiver states slightly different. The audio arithmetic itself is the same;
- bits 23 and 22 together: nothing;
- keyed and refreshed every 200 ms: one transmission, TXFS 215.2 .. 1425.1 ms for key 215 / un-key 1420-1425;
- not refreshed: TXFS dropped 1001.0 ms after the last word 00; words 22 / 58 do not bring it back; a new word 00 keys again.

The dsp_rx negative tests (never transmits) are kept.

**CPU.** Worst transmit case 1184 instructions per frame = 23.1 % of the core (txcheck budget). Memory: tx.inc 0xB3000..0xB3FFF.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX23A.LDR | 109664 | `05d2e566` | `{ 0x05D2E566u, 109664u, "open705 dsp_trx 23A" }` |
| O705RX23B.LDR | 109664 | `19950b89` | `{ 0x19950B89u, 109664u, "open705 dsp_trxconv 23B" }` |

# O705RX22C / 22D (22A / 22B with a faster panorama), prepared 2026-12-09, NOT run on the radio

22C / 22D = 22A / 22B with the scope's window / FFT / power / bin steps and the wide capture rewritten for speed (src/scope.inc):
- hardware loops (LCNTR from a register only: anomaly 15000005);
- DAG post-modify;
- multiplier || ALU multifunction plus type-1 dual moves. These forms were checked bit for bit against the same encodings in ICOM 3.06: 180 compute+load, 85 compute+store, 5 type-1, 2 mul||alu, 0 differences.

The FFT buffer is split. Real parts are in block 1 / 3 (SC_BUF / WR_BUF); imaginary parts and the new sine tables are in block 2 (0xC0000..0xC0BFF, 0xC3600..0xC3D00). Every dual access therefore reaches two blocks (no conflict stall, PGR 7-20).

The radix-2 butterfly takes 6 instructions, software-pipelined, with slices of up to 128 butterflies. Every value is computed with 22A's operations in 22A's order:
- the model's bins and powers equal 22A's bit for bit (wide spans 8 / 4, averaging 0 / 2 / 4; narrow span 0);
- the speaker audio is unchanged.

R13 stays 0. The scope uses I0 I1-I5 I9-I11 and M0 M2 M3 M8-M10, which nothing else uses.

The 21478 has an FFT accelerator (ds21478 rev E: "FIR, IIR, FFT Accelerator: Yes"; "radix-2 complex/real input, complex output FFTs with no core intervention"). It is not used here: a 2048-point FFT needs its repeat mode with twiddle passes by the core, and that untested peripheral would be a new silicon risk.

CPU, wide scope at 30 frames/s (rxcheck scope): 1123 instructions per frame against 969 without = 3.0 % of the core (22A: 9.8 %). What remains is mostly the per-sample capture of the scope link (~1.4 %) and the FFT (~1.1 %).

Full check.sh: 109 steps PASS, 0 FAIL.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX22C.LDR | 109496 | `4e59d98f` | `{ 0x4E59D98Fu, 109496u, "open705 dsp_rx 22C" }` |
| O705RX22D.LDR | 109496 | `124ecfd6` | `{ 0x124ECFD6u, 109496u, "open705 dsp_conv 22D" }` |

# O705RX22A / 22B (wide scope for FPGA OWN15), prepared 2026-12-09, NOT run on the radio

22 = 21C / 21D + span codes 4..8 (docs/WIDE_SCOPE.md 4-5): SPORT3 A (DFR_SCIF) switched on as a receiver; per frame SP3A L / R +
SP4B R are unpacked into two complex 24-bit samples (sc_unpack of fpga/model/ic705model.py), filler skipped, data into a 2048-sample
ring (block 3); on a trigger with >= 2048 fresh samples and the rate due (30 triggers/s -> 10 / 20 / 30 frames/s): Blackman-Harris,
2048-point FFT, power / average, 240 max-hold bins over the full fs (8.53 FFT bins each, bin 120 = centre), + the DDC-droop
correction of the span (CIC5/21 x CIC10/D, or CIC5/10 for span 8; -20 log10 |H| capped at 12 dB), then the usual frame with s = 4..8
and flags bit 2 = wide path. Narrow spans 0..3 unchanged. dB scale: 24-bit full scale = 0 dBFS (calibrate once against the narrow
scope with a tone, docs/WIDE_SCOPE.md 5.4).
Model (cosim `scopew`, OWN15 packing as stimulus): -60 dBFS tone at +50 kHz span 5 -> bin 143 = 203; -900 kHz span 8 -> bin 86 = 202;
+20 kHz span 4 -> bin 143 = 203 (want 200 + correction); speaker audio bit for bit unchanged with the wide scope on.
CPU: 1474 instructions per frame with the wide scope at 30 frames/s against 973 without: the wide scope costs 9.8 % of the core
(the FPGA agent's 2 % assumes a faster FFT; the 214xx FFT accelerator or a radix-4 / SIMD kernel would cut it).

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX22A.LDR | 102948 | `35834df0` | `{ 0x35834DF0u, 102948u, "open705 dsp_rx 22A" }` |
| O705RX22B.LDR | 102948 | `f133bbca` | `{ 0xF133BBCAu, 102948u, "open705 dsp_conv 22B" }` |

# O705RX21C / 21D (panorama fixes), prepared 2026-12-09, NOT run on the radio

Radio 21B: spikes in the lowest ~15 bins at every span from the second frame on. Cause: the bin bytes (SC + 0x20..0x10F) overlapped
the group table SC_GRP (0xB8100..), so writing bins 224..239 overwrote the bounds of bins 0..15. Fix: the bins go straight into the
frame block (SC_CAP + 4). Second fix found by the stronger model test: a frame ended (back to receive) on "DMA count 0", up to a word
before the CPU had clocked the last bin word; now 8 pad bytes and ICOM's reply rule 252 - CSPIB >= 4 x 61 + 5 plus SPIF.
Model: 10 / 7 frames over 0.4 s at span 48 / 24 kHz, peak 240 at bin 135 / 150, edge bins <= 19 in every frame; check.sh 108 PASS.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX21C.LDR (dsp_rx) | 75380 | `f73d5091` | `{ 0xF73D5091u, 75380u, "open705 dsp_rx 21C" }` |
| O705RX21D.LDR (dsp_conv) | 75380 | `3b6c8736` | `{ 0x3B6C8736u, 75380u, "open705 dsp_conv 21D" }` |

# O705RX21A / 21B (panorama frames), prepared 2026-12-09, NOT run on the radio

21 = 20 + the panorama of docs/UI_DESIGN.md 4 (src/scope.inc): command `6C rr ss aa` (rate 0 off / 10 / 20 / 30 frames/s, span
0..3 = 48 / 24 / 12 / 6 kHz by block-average decimation, average 0..8 = exponential over aa frames), frame `Cs qq 3C ff` + 60 words
of 4 bins (MSB = lower frequency), bin = (dBFS + 160) x 2 clipped 0..255, bin 120 = the dial, 1024-point FFT, Blackman-Harris
4-term, 240 max-hold groups. Sent unsolicited when the link is idle, HSK0 high for the whole frame (244 bytes by transmit DMA);
back to receive when the last byte has left the SPI (CSPIB 0, DMA FIFO empty, SPIF) or after 100 ms. The FFT runs in slices in the
polled main loop's idle time (window, 10 stages x 32 slices of 16 butterflies, power, bins); capture ~25 instructions a sample.
Model (check.sh 13 cosim `scope`, 8 rxcheck `scope`): a -40 dBFS tone at +3 kHz peaks in bin 135 at 240 (span 48 kHz) and in
bin 150 at 240 (span 24 kHz); the speaker audio is bit for bit the same with the scope on (20 fps / span 0 / avg 4 and 30 fps /
span 3 / avg 4); average load with the scope at 30 fps 1193 instructions per frame (23 %, receive path ~970).
Known limit: a command word the CPU sends in the ~5 us between its HSK0-low test and the frame's HSK0 rise is lost (the link is in
transmit then); firmware-main repeats its words, the scope words are idempotent.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX21A.LDR | 75404 | `6bdb574f` | `{ 0x6BDB574Fu, 75404u, "open705 dsp_rx 21A" }` |
| O705RX21B.LDR | 75404 | `15f18e43` | `{ 0x15F18E43u, 75404u, "open705 dsp_conv 21B" }` |

# O705RX20A / 20B (filter widths as stock), prepared 2026-12-09, NOT run on the radio

Radio (19B + OWN14, out/radio2/meas_filters.txt): SSB FIL2 ~2.8 k, FIL3 ~2.1 k, CW FIL2 ~680 Hz, wider than stock. Cause: the pass
band words give the stock -6 dB width, but recalc picked the first of only 11 Butterworth classes whose -3 dB cut-off was >= 0.95 x
the half width, so the -6 dB width came out 5..25 % wider (2.4 k -> class 1200 -3 dB -> 2.52 k at -6 dB; the coarse classes add more).
Fix (src/gen_rx_tables.py, recalc): 38 classes indexed by their -6 dB half width h (fc = h / 3^(1/16)), 25..250 Hz apart; recalc picks
the first class with h_i >= h. AM / FM keep their old -3 dB cut-offs (h x 1.0703 onto classes 1606 / 3212 / 3747 / 4817 / 5352 /
8028). Speaker: a 4-frame queue instead of dropping a sample after a long frame.
Model (-6 dB points, 25 Hz grid, tone sweep with the firmware's words): USB FIL1 0..3000 Hz, FIL2 325..2675 (2.35 k), FIL3 625..2375
(1.75 k); CW FIL1 1.15 k, FIL2 480 Hz, FIL3 240 Hz (stock 3.0 / 2.4 / 1.8 k, 1.2 k / 500 / 250; the grid shows one step less).

Variable width / passband shift for the UI (no new command needed): word 20 = 0x20000000 | (((lo + 8000) / 25) << 9) | (hi / 25),
lo / hi = the -6 dB edges in Hz of audio (USB sense; set bit 22 for LSB = mirrored), 25 Hz steps, -8000 <= lo < hi <= 12775. Width =
hi - lo, shift (PBT / IF shift) = move lo and hi together. The DSP centres the window at (lo + hi) / 2 and picks the next class
>= (hi - lo) / 2 (classes: 50 75 100 125 150 200 250 300 ... 600 700 ... 1500 1606 1700 1800 2000 2250 2500 3000 3212 3500 ... Hz half
width). CW narrow: word 21 = centre / 5 in bits 23..11 and width code W (h = 25 W, W <= 10).

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX20A.LDR | 61228 | `21d43277` | `{ 0x21D43277u, 61228u, "open705 dsp_rx 20A" }` |
| O705RX20B.LDR | 61228 | `c017d615` | `{ 0xC017D615u, 61228u, "open705 dsp_conv 20B" }` |

# O705RX19A / 19B (USB AF), prepared 2026-12-09, NOT run

18B received on the radio like ICOM's 3.06 (S-meter identical over 7 / 14 / 144 MHz). 19 = 18 + USB AF:
- SPORT1 A = DAX_DET2 to the USB / BT codec IC301 [I ICOM_FINDINGS 0b: output table, SPORT1A slot 0 <- b2975, slot 1 <- b2971];
  SPCTL1 (0xC01) = 0x020189F1 (transmit, SLEN 32, I2S, SPEN_A; ICOM 0x24189f0 at 12d6fb with DMA); data written by the core
  (TXSP1A 0xC64), never waiting on a full buffer (drops counted at DM 0xB2496). Clock / frame / data pin routing and pin enables:
  ICOM's SRU values as in board_init (unchanged; read from ICOM's run).
- slot 1 = receiver audio x word 01 bit 14 (USB AF on; ramp 10 ms up / 5 ms down as ICOM's 128ff9) x level law of word 51 byte 0
  [I 12fc91] x 0.2265 [I 1292e4]; slot 0 (word 52 channel, word 01 bits 21 / 22) = 0. Speaker path unchanged (word 50).
- Model: USB slot 1 rms 0.74 for a -40 dBFS tone with word 51 = C0; speaker unchanged.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX19A.LDR | 58584 | `7fe90e75` | `{ 0x7FE90E75u, 58584u, "open705 dsp_rx 19A" }` |
| O705RX19B.LDR | 58584 | `357b5a7d` | `{ 0x357B5A7Du, 58584u, "open705 dsp_conv 19B" }` |

Procedure: cold start, `fpga load icom`, `dsp load O705RX19B.LDR LOAD-OWN-IMAGE keep`, `ifdsp on 7074000 usb 2`, `ifdsp af 0`,
`audio usb on`, signal -50 dBm at 7.0755 MHz, measure USB audio (1.5 kHz tone expected).

# O705RX18A / 18B, prepared 2026-12-09, NOT run

**17A on the radio**: `dsp load` OK (program 3.06 / FPGA 3.00 / data 3.00); receive: S-meter raw 6 / 7 with or without a -50 dBm
carrier, OVF set, USB audio digital silence. That is what step 5 of the plan below predicts for image A: A sends no converter
words, so the AD9266 that ICOM's program sets up over SPI [I 12d195] stays in its pin-mode default (possibly power-down) and
DFR_RXIF carries no IF. OVF = bit 31 of our S-meter word (wfm.inc overload rule: DFR_WFM slot-0 low byte 0xFF = idle-high lines).
USB audio: image A drives only DAX_DET1 (speaker codec IC251 via SPORT2 B); the USB codec IC301 audio path is not implemented,
silence there is expected - listen to the speaker. Next: image B (CONV_ENABLE = 1: ICOM's ADC / DAC words after word 02 route 2).

**18A / 18B** = 17 + debug words through the identity query: `dsp word 0xE00000kk` (kk = 06..11), then `dsp word 0x80000000`
twice (the first reply word may be the S-meter word 1xxxxxxx): 06 SPORT4 A words read, 07 / 08 last Q / I word,
09 RXON<<16 | DEMOD<<8 | frame seen, 0A speaker samples written, 0B dropped, 0C SPCTL4 (model 010189f1), 0D SPCTL2 (1b0189f0),
0E DFR_WFM slot-0 word, 0F CV_INITD<<8 | CV_ERR, 10 PAVG float bits, 11 the S-meter word.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX18A.LDR | 57164 | `3f765ce1` | `{ 0x3F765CE1u, 57164u, "open705 dsp_rx 18A" }` |
| O705RX18B.LDR | 57164 | `082bc990` | `{ 0x082BC990u, 57164u, "open705 dsp_conv 18B" }` |

Procedure: cold start, `fpga load icom`, `dsp load O705RX18B.LDR LOAD-OWN-IMAGE keep` (expect OK; HSK1 after the list),
`ifdsp on 7074000 usb 2`, -50 dBm at 7.0755 MHz, `ifdsp smeter`, listen on the SPEAKER; then the debug words 06, 07, 08, 0E, 0F.

# O705RX17A / 17B and O705RX17P, prepared 2026-12-09, NOT run

**16 on the radio**: 16A identity 4 of 6 "no reply"; 16P loop alive. In the model the same 4th query (E0000003) needs THREE polls
(two read 00000000 first): the DSP goes back to receive on the bare count (0x28 - CSPIB) >= 4 n + 9, which is borderline for an
identity block; with a slightly different DMA prefetch on silicon the next query / polls are lost. ICOM also requires SPISTATB bit 0
(SPIF, between SPI frames) before switching [I 125c70..125c76]; 17 does that too.
**17P** = 17A with the A image's link (replies ON) + counters; 3 s after HSK1 high it stops and reports on **HSK1** (not HSK0), 10P
frame format, indices: 0 a5c, 1 words decoded, 2 bytes taken, 3 polls, 4 returns to receive, 5 reply timeouts, 6 resyncs,
7 LK_BN<<8 | LK_NB<<4 | IDCNT, 8/9 last word bits 31..20 / 19..8, 10/11 the word before, 12 SPIDMACB 15..4, 13 CSPIB,
14 IISPIB - ring, 15 SPISTATB.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX17A.LDR | 56660 | `ac1a42b4` | `{ 0xAC1A42B4u, 56660u, "open705 dsp_rx 17A" }` |
| O705RX17B.LDR | 56660 | `6da441fa` | `{ 0x6DA441FAu, 56660u, "open705 dsp_conv 17B" }` |
| O705RX17P.LDR | 56660 | `b5d69ba6` | `{ 0xB5D69BA6u, 56660u, "open705 probe 17P" }` |

Procedure: `fpga load icom`; `dsp load O705RX17A.LDR LOAD-OWN-IMAGE keep` (expect OK, 306 / 300 / 300), then `ifdsp on 7074000
usb 2`, beep, signal. If FAILED: `dsp release`, cold start, `fpga load icom`, `dsp load O705RX17P.LDR LOAD-OWN-IMAGE keep`, wait
5 s, `dsp pins 2000` twice (decode the HSK1 frames), `dsp release`.

# O705RX16A / 16B (fix candidate) and 16P, prepared 2026-12-09, NOT run

**15A on the radio**: HSK1 high, identity words 1..3 answered, word 4 "no reply". Afterwards HSK0 = 0 and `dsp word` shows no edge:
that is normal for a COMMAND word (a reply needs a poll), so 15A may be alive. No blocking access is left in the receive path:
SPORT2 B guarded (15), SPORT2 A / IQ streams only with transmit / IQ enabled, TWI waits bounded, no DMA-status wait outside the
kernel. Two link weak points that the model never hits:
- the resynchronisation dropped a word whose bytes came more than 15 us apart (LK_GAP); the radio's CPU can be slower between the
  bytes of one word: a lost identity query = "no reply". Now 1 ms.
- a reply the CPU never finishes reading kept the link in transmit for good; now back to receive after 20 ms (counted in DM 0xB2433).
16P = 16A + 15P's heartbeat (HSK0 toggles every 4096 main-loop passes; replies off): tells "alive" if 16A still fails.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX16A.LDR | 55608 | `a11d2e27` | `{ 0xA11D2E27u, 55608u, "open705 dsp_rx 16A" }` |
| O705RX16B.LDR | 55608 | `8a3d19fd` | `{ 0x8A3D19FDu, 55608u, "open705 dsp_conv 16B" }` |
| O705RX16P.LDR | 55608 | `a5974f1b` | `{ 0xA5974F1Bu, 55608u, "open705 probe 16P" }` |

Procedure: `fpga load icom`; `dsp load O705RX16A.LDR LOAD-OWN-IMAGE keep` (expect OK 306 / 300 / 300); `ifdsp on 7074000 usb 2`,
`ifdsp raw 0x7e040000`, beep, signal. If FAILED: `dsp release`, cold start, `fpga load icom`, `dsp load O705RX16P.LDR
LOAD-OWN-IMAGE keep`, `dsp pins 2000` (edges = loop alive), `dsp release`.

# O705RX15A / 15B (fix candidate) and O705RX15P, prepared 2026-12-09, NOT run

**14 on the radio**: 14A (no interrupts) reached HSK1 low (start-up complete, 1 pause = board_init's HSK0 drop) and never took
020000A0; 14P (same start-up, link polled, sample chain never run) worked, and its phase 1 showed SFT0I vectored through slot 38
(index 12 = 300): interrupt vectoring itself works. The only code 14A runs that 13P / 14P never ran is the sample chain, and in
it the speaker write `DM(TXSP2B) = ...` twice per frame: a write into a FULL SPORT transmit buffer holds the core until the SPORT
shifts ([D] HWR 11-44). If SPORT2 B does not shift (clock / frame sync from ICOM's FPGA not as assumed), the first full buffer
stops the core for good: 14A (polled), 13A / 08A (inside the frame interrupt), 06P (likewise) - one cause for all of them.
**15A / 15B**: the speaker write only when DXS_B is not full (else the sample is dropped, counted in DM 0xB2435).
**15P** (PROBE = 6) = 15A + stage pulses + HSK0 toggling every 4096 main-loop passes (edges = loop alive with the sample chain).

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX15A.LDR | 55536 | `1f1d63c8` | `{ 0x1F1D63C8u, 55536u, "open705 dsp_rx 15A" }` |
| O705RX15B.LDR | 55536 | `de718df4` | `{ 0xDE718DF4u, 55536u, "open705 dsp_conv 15B" }` |
| O705RX15P.LDR | 55536 | `5a67f062` | `{ 0x5A67F062u, 55536u, "open705 probe 15P" }` |

Procedure: `fpga load icom`; `dsp load O705RX15A.LDR LOAD-OWN-IMAGE keep` (expect OK, 306 / 300 / 300); then `ifdsp on 7074000
usb 2`, `ifdsp raw 0x7e040000`, beep, signal. If no audio although OK: SPORT2 B does not shift (speaker path) - next step. FAILED:
`dsp release`, cold start, `dsp load O705RX15P.LDR LOAD-OWN-IMAGE keep`, `dsp pins 2000`, `dsp word 0x020000a0`, `dsp pins 2000`,
`dsp release`.

# O705RX14A / 14B (receive, polled, fix candidate) and O705RX14P (interrupt probe), prepared 2026-12-09, NOT run

**13 on the radio**: 13P's polled link works (HSK1 high, 020000A0 decoded, HSK0 reply); 13A died at MODE1 IRPTEN as 08A did.
Every image that enabled an interrupt died there (06P, 08P, 13A) although the vector table reads back correctly (index 1 bit 7)
and IIVT = 1 (bits 6, 5); not even the handlers' first instruction ran (08P marks). ICOM's program takes no interrupt in normal
work either (only P14I PSVS and CB7I unmasked [I 128bac, 130d76]) and polls in its main loop [I 128bc9].

**14A / 14B**: no interrupt at all. The main loop polls the SPORT4 receive buffer (the former frame-interrupt body sp4_isr,
returning by RTS), the link (link_pollf, at least every 64 idle passes, ~3 us) and the core-timer latch (tmr_poll: converter
timeout of 14B). Model budget: worst 810 instructions per frame (15.8 %), all features 40.9 %; check.sh green (104). The runner's
INSNS leaves out idle passes (src/iq_hook.h idle_insns, 12 instructions each, counted by the program in DM 0xB243F).

**14P**: 13P's report; `dsp word 0x02000030` raises the phase (index 12 bits 11..9): 1 SFT0I by software, handler inside vector
slot 38; 2 + SFT1I, slot 39 = JUMP to a far handler; 3 + TMZHI (tmr_isr); 4 + P8I (sp4_ent). Interrupts only in a window of the
report's wait loop. Index 12 bits: 8 slot handler ran, 7 far handler ran, 6 tmr_isr entered, 5 sp4_ent entered. Model at phase 4:
9e0. The phase where the frames stop tells which interrupt kills it (slot reached at all? the JUMP? the real handlers?).

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX14A.LDR | 55368 | `0b4e9030` | `{ 0x0B4E9030u, 55368u, "open705 dsp_rx 14A" }` |
| O705RX14B.LDR | 55368 | `2183c4ac` | `{ 0x2183C4ACu, 55368u, "open705 dsp_conv 14B" }` |
| O705RX14P.LDR | 55368 | `8df16952` | `{ 0x8DF16952u, 55368u, "open705 probe 14P" }` |

Procedure: 14A FIRST (the owner's goal): `fpga load icom`; `dsp load O705RX14A.LDR LOAD-OWN-IMAGE keep` (expect OK, program 306 /
FPGA 300 / data 300); then the plan below (steps 3..10 with 14A / 14B: `ifdsp on 7074000 usb 2`, `ifdsp raw 0x7e040000` ->
fe430240, beep, signal). FAILED: `dsp pins 300`, `dsp status`, `dsp release`. Then 14P: cold start, `fpga load icom`,
`dsp load O705RX14P.LDR LOAD-OWN-IMAGE keep`, `dsp pins 2000`, then 4 x (`dsp word 0x02000030`, `dsp pins 2000`), `dsp release`.

# O705RX13P (probe) and 13A / 13B (fix candidate), prepared 2026-12-09 after the 12P radio run, NOT run

**12P on the radio** (`out/radio2/dsp_12P_probe.txt`, `_frames.txt`): IISPIB = 000000, CSPIB = 000, CPSPIB = 032173 (the value we
wrote; the model reloads it as 0b2173 from the TCB), SPIDMACB = 003013 = enables 0x13, SPIS (13..12) = 11 = DMA FIFO full,
SPIDMAS = 0 = DMA idle, no error; SPISTATB 085 -> 0b5 after 020000A0 (+ ROVF, RXS: bytes arrive and overflow); bytes taken 0,
words 0, ring bytes 64 / 0x = never written. So the pins, SPIB and the CPU work; the receive DMA never ran: with only CP written,
silicon does not load the TCB at enable (II = C = 0, idle). ICOM writes II, IM, C of the first block itself, then CP, then the
enable [I 12ccd3..12cce6]; the chain only reloads at the end of a block. The model loads the TCB at enable (sharc_iop.c
spi_slave_dma_start / dma_load_tcb) - a model gap.

**13A / 13B / 13P** = 12 + `IISPIB = RING - 0x80000, IMSPIB = 1, CSPIB = 256` before CPSPIB and SPIDMACB in lk_rx_arm (the only
chained DMA in the sources). 13P report as 12P. Expected after `dsp word 0x020000a0` (model): 2:204 3:032 4:0fc ... 12:004 13:020
15:001, index 1 bit 1 = 1, and HSK1 high: `dsp load` itself may now pass HSK1 (then fail at identity: probe).

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX13P.LDR | 54516 | `ec84d69f` | `{ 0xEC84D69Fu, 54516u, "open705 probe 13P" }` |
| O705RX13A.LDR | 54516 | `f72920b5` | `{ 0xF72920B5u, 54516u, "open705 dsp_rx 13A" }` |
| O705RX13B.LDR | 54516 | `ab14d32b` | `{ 0xAB14D32Bu, 54516u, "open705 dsp_conv 13B" }` |

Procedure: `fpga load icom`; `dsp load O705RX13P.LDR LOAD-OWN-IMAGE keep`; `dsp pins 2000`; `dsp word 0x020000a0`;
`dsp pins 2000`; `dsp status`; `dsp release`. If 13P shows index 12 = 004, 15 = 001 and HSK1 high: cold start, `fpga load icom`,
`dsp load O705RX13A.LDR LOAD-OWN-IMAGE keep` (expect OK and program 306 / FPGA 300 / data 300); FAILED: `dsp pins 300`, `dsp release`.

# O705RX12P (probe) and 12A / 12B, prepared 2026-12-09 after the 11P radio run, NOT run

**11P on the radio** (`out/radio2/dsp_11P_*.txt`): idx 1 = bfd, idx 14 = 700, idx 12 = 000, idx 13 = e30, HSK1 never high.
- idx 14: the old `DM(imm, Ix)` form fails for reads and writes (bits 11, 7 = 0); the address-in-I forms work, with and without a
  gap (bits 10, 9), and so does 11A's form (bit 8). So it is the form, not a missing DAG-load stall.
- idx 1 vs model ffb: bit 2 = 1 = the SPORT4 (P8I) latch WAS seen: ICOM's FPGA delivers frames. Bit 1 = 0 = HSK1 not raised.
  Bit 0 = 1 = IISPIB differs from the armed ring start.
- idx 12 = 000: (IISPIB - ring) mod 256 = 0 and no word decoded; idx 13 = e30: byte E3 at ring + 255, word bytes pending 0.
  So no byte of 020000A0 reached the ring (4 would give 040); the readback differs from the start by a multiple of 256 or by an
  address form. idx 5 / 6 / 15 (IMASK at entry 003 / 001, PMCTL now 014) are as in the model.
- 11A would not raise HSK1 either: do not load it.

**12A / 12B** = 11 + SPIB receive arm exactly as ICOM: `SPIDMACB = 0x82` before SPIEN [I 12cd2f], TCB's CP word in memory = the
full address as ICOM's TCB [I DM b86e2 = 000b86e5; ours had address - 0x80000].
**12P** = 12A + the report with indices 2..13, 15 replaced by the SPIB registers (raw IOP reads):

| k | value |
|---|---|
| 2 / 3 | IISPIB bits 11..0 / 23..12 (armed: 0x32200; + bytes received) |
| 4 | CSPIB 11..0 (armed 0x100, counts down) |
| 5 / 6 | CPSPIB 11..0 / 23..12 |
| 7 / 8 | SPIDMACB 11..0 / 23..12 (status, errors) |
| 9 | SPISTATB 11..0 |
| 10 / 11 | SPICTLB 11..0 / 23..12 (armed 0x4206) |
| 12 | bytes link_poll took (PR_PEND) |
| 13 | ring byte 0 << 4 + ring byte 1 >> 4 (after 020000A0: 020) |
| 14 | memory-form tests (as 11P) |
| 15 | words decoded (LK_NFR) |

Model after 020000A0 (4 bytes): `2:204 3:032 4:0fc 5:173 6:0b2 7:013 8:008 9:001 10:206 11:004 12:004 13:020 14:f80 15:001`.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX12P.LDR | 54480 | `bfa453b1` | `{ 0xBFA453B1u, 54480u, "open705 probe 12P" }` |
| O705RX12A.LDR | 54480 | `f65696a2` | `{ 0xF65696A2u, 54480u, "open705 dsp_rx 12A" }` |
| O705RX12B.LDR | 54480 | `507623e1` | `{ 0x507623E1u, 54480u, "open705 dsp_conv 12B" }` |

Procedure: `fpga load icom`; `dsp load O705RX12P.LDR LOAD-OWN-IMAGE keep`; `dsp pins 2000` (diag 06Z: all edges) BEFORE any word;
`dsp word 0x020000a0`; `dsp pins 2000`; `dsp word 0x020000a0` again; `dsp pins 2000`; `dsp status`; `dsp release`. If `dsp load`
prints OK at HSK1 (the arm change alone fixed it): note it, then cold start and `dsp load O705RX12A.LDR LOAD-OWN-IMAGE keep`.

# O705RX11P (probe) and O705RX11A / 11B (fix candidate), prepared 2026-12-09 after the 10P radio run, NOT run

**10P on the radio** (`out/radio2/dsp_10P_probe.txt`, `dsp_10P_frames.txt`): 8 pauses, frames with clean timing but 8 of 16 bits.
- 8 bits: the bit loop was `LCNTR = 16, DO p10_b; CALL p10_bit; p10_b: NOP`. A CALL among the last three instructions of a loop
  decrements the counter twice ([D] PGR rev 2.4 p.4-55 "Restrictions on Ending Loops", p.4-74 RTS (LR)); the model does not do
  that. Not a memory symptom. Only the two 10P loops had it (all DO loops of the sources scanned).
- Index 1 = 1011 (bits 11..8): absolute write/read OK, **DM(imm, I4) read with a small I4 FAILS**, DM(I4, M4) write OK, DMA-loaded
  .data OK. That is the form of 09P's phase table (`DM(P8_TAB, I4)`) and of the link's ring read `R3 = DM(RING, I4)`, CMDTAB, IDTAB,
  the reply block, the NCO table and most module tables: why no image since 05 ever decoded 020000A0 / raised HSK1. ICOM never uses
  the form with a large immediate base: its I register holds the address, the immediate is a small offset.
- Index 11 = 0101: STKYX bits 27..24 at entry = SSEM + LSEM set = as the model (nothing wrong).

**11A / 11B** = 10 with all 55 `DM(base, Ix)` sites rewritten as `MODIFY(Ix, base); NOP; NOP; DM(0, Ix); MODIFY(Ix, -base)`
(the address in the I register as ICOM; the NOPs also cover a missing DAG-load interlock, in case that is the cause). Interrupt
set-up as 08A (which was never tested).

**11P** = 11A + the 10P report with the loops fixed (register counters, no DO loop around a CALL): 16 bits per frame. Index 14 is
replaced by the memory-form tests: 11 `DM(imm, I4)` with I4 = 0 after 3 NOPs; 10 `DM(0, I4)` with the address in I4 and no gap;
9 the same after 3 NOPs; 8 the 11A form; 7 a write `DM(imm, I4)` with I4 = 0. Model: index 1 = ffb, 14 = f80. On the radio, bit 10
= 0 / 1 tells whether 11A's form needs the NOPs; 11 / 7 tell whether a gap alone repairs the old form. Index 1 bit 1 / index 12 /
index 13 show whether 020000A0 now reaches the link (polled, no interrupt).

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX11P.LDR | 54000 | `9d338685` | `{ 0x9D338685u, 54000u, "open705 probe 11P" }` |
| O705RX11A.LDR | 54000 | `de70aa4b` | `{ 0xDE70AA4Bu, 54000u, "open705 dsp_rx 11A" }` |
| O705RX11B.LDR | 54000 | `06b17f16` | `{ 0x06B17F16u, 54000u, "open705 dsp_conv 11B" }` |

Procedure: `fpga load icom`; `dsp load O705RX11P.LDR LOAD-OWN-IMAGE keep` — if the link now works, this may even print OK HSK1
high (then an identity failure: expected); `dsp pins 300` about 20 times (or 2000 with the diag change); `dsp word 0x020000a0`;
`dsp pins 300` a few times; `dsp status`; `dsp release`. Then, only if index 14 bit 8 = 1 and HSK1 went high: cold start,
`fpga load icom`, `dsp load O705RX11A.LDR LOAD-OWN-IMAGE keep` (expect OK and the identity words); if it fails `dsp pins 300`,
`dsp release`.

# O705RX10P (probe), prepared 2026-12-09 after the 09P radio run, NOT run

**09P on the radio** (`out/radio2/dsp_09P_probe.txt`): 8 pauses (all stages); afterwards HSK0 toggles every ~13-15 us, uniformly, in
every phase; HSK1 stays low, also after `dsp word 0x020000a0`.
- The toggle is p9_main itself: HSK0 is written only by `BIT CLR / SET FLAGS HSK0` on the parity of the phase index, once per phase
  change. One edge per main-loop pass means the phase length it READ back, `R3 = DM(P8_TAB, I4)`, was <= one pass (~3600 cycles) or
  negative, although p9_frame WROTE 245760 / 73728 / ... there with `DM(I4, M4)`. Not a routing: HSK1 (DATA1) is static, FLAG2 is
  not on the SRU / DAI, and the period is the loop's. Not EMUCLK: the stage pulses timed with it worked (2 more stages than 08P =
  0x5dc more bytes clocked, ~0.5 ms high each). Not the stage code (runs only before HSK1 low).
- The polled link reads the SPIB ring with the same form, `R3 = DM(RING, I4)`: 020000A0 not decoded either. One fault (a memory
  access form or block-1 data that does not round-trip on silicon) explains both; it may also be why 05..07 never raised HSK1.

**10P** (variant dsp_probe10, PROBE = 4, receive only): 8 stage pulses as 09P, HSK1 low, never an interrupt. The report uses only
registers, immediate constants and the EMUCLK waits. Frame: sync LOW 5 ms, HIGH 1 ms, 16 bits MSB first (LOW 1 ms = 0, 3 ms = 1,
then HIGH 1 ms), then ~20 ms HIGH while the link is polled 400 times. Bits 15..12 = index k (+1 per frame), 11..0 = value:

| k | value |
|---|---|
| 0 | a5c (decode check) |
| 1 | self-tests: 11 absolute write/read, 10 `DM(imm, I4)` read, 9 `DM(I4, M4)` write, 8 DMA-loaded .data (IDTAB[0]), 7 vector slots 4 / 19, 6 IIVT at entry, 5 IIVT now, 4 TCOUNT counts, 3 TMZHI latch, 2 P8I latch, 1 HSK1 raised by the link, 0 SPIB DMA moved |
| 2 / 4 | SYSCTL at kernel entry bits 11..0 / 23..12 (IMDW0..2 = bits 9..11) |
| 3 | SYSCTL now bits 11..0 |
| 5 / 6 | IMASK at entry 11..0 / 23..12 |
| 7 / 8 / 9 | IMASKP / LIRPTL / MODE1 at entry, bits 11..0 |
| 10 | MODE2 at entry bits 15..4 |
| 11 | STKYX at entry bits 27..16 |
| 12 | SPIB ring bytes received << 4, plus frames decoded (low 4 bits) |
| 13 | last ring byte << 4, plus bytes pending in the word (low 4 bits) |
| 14 / 15 | PMCTL at entry / now, bits 11..0 |

Model (check.sh 13, cosim probe10): `0:a5c 1:ffb 2:004 3:004 4:000 5:003 6:001 7:000 8:000 9:000 10:000 11:540 12:041 13:a00 14:010 15:014`.
A frame is 34 edges, 70..110 ms. `dsp pins` prints only the first 64 edges, so one capture shows 1..2 frames: repeat `dsp pins 300`
until all 16 indices were seen (about 20 times), or with the diag change below `dsp pins 2000` once.

Diag change that would help (main/diag/m_boot.c edges_print): print all stored edges (`i < n && i < max`, drop the `i < 64u` limit),
same format, six per line; 512 stored edges = ~15 frames of 10P per capture.

| File | Size | CRC-32 | allow-list line |
|---|---|---|---|
| O705RX10P.LDR | 52380 | `b3b39be6` | `{ 0xB3B39BE6u, 52380u, "open705 probe 10P" }` |

O705RX10A / 10B exist only for check.sh (do NOT load). 09P / 09A / 09B and older stay as they are.

Procedure: `fpga load icom`; `dsp load O705RX10P.LDR LOAD-OWN-IMAGE keep` (expect 8 pauses, FAILED HSK1, KEPT); `dsp pins 2000`
(or 20 x `dsp pins 300`); `dsp word 0x020000a0`; `dsp pins 2000` again (index 1 bit 1 / index 12 / 13 show what the link saw);
`dsp status`; `dsp release`.

# O705RX09P (probe), prepared 2026-12-08 night after the 08P radio run, NOT run

**08P on the radio** (`out/radio2/dsp_08P_probe.txt`): `FAILED ... HSK1 not high within 2 s of boot select 2, 0xe468 bytes, 6 pauses`;
`dsp pins` 300 / 1000 / 300 ms: HSK0 = 1, HSK1 = 0, 0 edges; `dsp word 0x020000a0`: 0 edges.
- Pauses: the loader (main/diag/m_boot_glue.h mb_sharc_ram) counts every HSK0 low it samples before HSK1 low. Our kernel drops HSK0 only
  for zero-fill blocks, and the stream has none (tags 5 / 4 only); 06P's single pause was board_init's HSK0 drop, which 08P skips.
  So 6 pauses = all six 08P stages, the last one directly before `p8_arm`, then HSK1 low (seen).
- After HSK1 low 08P executes only `BIT SET MODE1 IRPTEN; JUMP p8_main` and p8_main's loop, whose first frame needs nothing but
  EMUCLK (which worked for the stage pulses). No frame and HSK0 = 1: control left the loop at the interrupt window and never came
  back, and the handler's first instruction (`CALL p8_mark_in`, HSK0 low) did not run in the last interrupt taken. With 06P (not one
  link_poll after PR_ON) the interrupt vectoring itself fails: the vector reached is not ours (IIVT / IVT base / table content),
  or [less likely] our handlers ran at most 4 times and then hung. 08A / 08B would fail the same way: do not load them.

**09P** (variant dsp_probe9, PROBE = 3; TX_ENABLE = 0, CONV_ENABLE = 0):
- Stage pulses ("N pauses"): 1 entry, 2 core_init, 3 pll_init, 4 pins / link / timer, 5 codecs, 6 module inits, 7 SPORT2 / SPORT4 on +
  P8I mask, 8 last step before HSK1 low. Expected 8.
- After HSK1 low NO interrupt is enabled (phase A): the main loop polls the link itself (020000A0 -> HSK1 high, so `dsp load` may
  even pass HSK1 and then fail at the identity step: expected) and the TMZHI / P8I latches, and sends frames from its own EMUCLK count.
- `dsp word 0x02000030` -> phase B: MODE1 IRPTEN in the loop's window, only the core timer. Again -> phase C: + SPORT4 (P8I).
  Entering B / C re-arms the marks (the first 4 interrupts hold HSK0 low inside their handler).
- Frame: sync LOW 1000 us (CCLK = 245.76 MHz x 1000 us / width), HIGH 300 us, 14 bits LOW 100 us = 0 / 300 us = 1 (+ HIGH 200 us),
  HIGH 15 ms. Bits: T timer latch (A) / timer interrupts (B, C); F P8I latch (A) / frame interrupts; C TCOUNT counts; B SPIB bytes;
  H HSK1 raised by the link; Q1 Q0 phase (00 A, 01 B, 10 C); V IIVT = 1 at kernel entry; W IIVT = 1 now; I vector slots 4 and 19
  read back as JUMP tmr_isr / sp4_ent; P L M S as 08P. Model (bits written T F C B H Q1 Q0 V W I P L M S, '-' = 0): A `TFCBH--VWI--M-`, B `T-CBH-QVWI--M-` (Q0), C `TFCBHQ-VWI--M-` (Q1)
  (check.sh 13, cosim group probe9).
- Frames stop after a `dsp word 0x02000030`: that phase's interrupt kills the program (HSK0 = 0: inside our handler; 1: not ours).

| File | Size | CRC-32 | allow-list line | SHA-256 |
|---|---|---|---|---|
| O705RX09P.LDR | 50820 | `c316a847` | `{ 0xC316A847u, 50820u, "open705 probe 09P" }` | `fbc4cbb674d96bd45ff493602bdded2df2845077bd0930ad32ac3e5d2f66addb` |
| O705RX09A.LDR (dsp_rx, = 08A + stage calls; do NOT load before 09P is understood) | 50820 | `5f27e3c4` | `{ 0x5F27E3C4u, 50820u, "open705 dsp_rx 09A" }` | `b3c142b5ccbf21a046c8e82e0983f96c03984df94c4f1f8fd788ef21f4ffa1fd` |

Procedure: `fpga load icom`; `dsp load O705RX09P.LDR LOAD-OWN-IMAGE keep` (note pauses); `dsp pins 300`; `dsp word 0x020000a0`;
`dsp pins 300`; `dsp word 0x02000030` (phase B); `dsp pins 300`; `dsp word 0x02000030` (phase C); `dsp pins 300`; `dsp status`;
`dsp release`.

# O705RX08P (probe) and O705RX08A / 08B (fix candidate), prepared 2026-12-08 night, NOT run

**Why**: 06P on the radio (`out/radio2/dsp_06P_probe.txt`, `dsp_06P_probe2.txt`, ICOM's FPGA): stream taken, HSK1 low, then
`dsp pins` 300 / 1000 ms = 0 edges, HSK0 = HSK1 = 0, also after `dsp word 0x020000a0`: hypothesis H1 below (dead / hung right
after HSK1 low). The model gives the heartbeat, so the model differs from silicon in what it does not cover. Comparison with
ICOM's 3.06 [I `r1_306.lst` (local RE notes, not published); its kernel = the first 384 words of `r1_306.ldr`]:

| Item | ICOM | ours until 07 | 08 |
|---|---|---|---|
| IMASK / IRPTL at kernel start | cleared [I kernel 8C006, 8C007] | kept what the boot ROM left (model: P1I mask only) | cleared; ROM state saved (KSNAP 0xE3FF0) |
| LIRPTL / IMASKP / IRPTL at program start | cleared [I 130d25..130d29] | never written (`BIT SET` on top of the ROM's) | cleared (board.inc core_init) |
| cache | flushed before the vector table DMA [I 8C08C] and at start [I 130d1c..130d22] | never | both |
| L registers, MODE1, MMASK | L0..L15 = 0, MODE1 / MMASK set [I 130d3a..130d73] | ROM's | L = 0, MODE1 = 0, MMASK = 0x200000 |
| PLL | anomaly-15000020 bypass sequence [I 1274fe..1275c4], kernel never writes PMCTL | `PMCTL = 0x14` without bypass, in the kernel AND board_init ([D] HWR 1.1 p.23-7: bypass "must be used" for a VCO change) | ICOM's sequence (pll_init); kernel no PMCTL |
| first interrupt | only P14I (DPI); everything else polled in the main loop [I 128bac, 128bc9] | timer TMZHI (slot 4) + SPORT4 P8I (slot 19), IDLE main | unchanged (vectors checked: slot 4 = 0x8C010, 19 = 0x8C04C = ICOM's VEC_TMZHI / VEC_P8I) |

Most likely cause (not proven): interrupt state left by the boot ROM. With NESTM = 0 one stale IMASKP bit stops every interrupt
for good; stale IMASK / LIRPTL masks with latched sources are serviced first. Second: the core clock after a PMCTL write without
bypass is undefined. 08P tells which; 08A has every ICOM step.

Not covered by the model: the boot ROM's leftover registers (the model resets them to 0, except IMASK P1I), PLL lock / a PMCTL
write outside bypass (fixed 245.76 MHz), RAM contents before loading (model: 0), stale cache entries, IOP read stalls,
SPORT buffer-status latency and hangs, the FPGA's real frame rate before route 2.

## Files (`out/ifdsp/radio/`, card `\DIAG\`; 06P / 07A / 07B left as they are)

| File | Variant | Size | CRC-32 | allow-list line | SHA-256 |
|---|---|---|---|---|---|
| O705RX08P.LDR | dsp_probe8 (PROBE = 2) | 49524 | `e902b8d3` | `{ 0xE902B8D3u, 49524u, "open705 probe 08P" }` | `1e834ada293706efe5708f933e2caa659ae011e176dcdd3651d225d596e3a5b3` |
| O705RX08A.LDR | dsp_rx | 49524 | `e555f6b0` | `{ 0xE555F6B0u, 49524u, "open705 dsp_rx 08A" }` | `004da4437e5916e2513be3290c4f0fb28c593d718f1df6736152ad21e384682a` |
| O705RX08B.LDR | dsp_conv | 49524 | `894d30a6` | `{ 0x894D30A6u, 49524u, "open705 dsp_conv 08B" }` | `950f68db8b2938ab442fde858e77554325e5ce5cd821e042bfe0e0b100277592` |

check.sh change: tools/rxcheck.py now anchors its frame clock to the runner's end cycle (`CYCLES=`): the bypass time of
pll_init made the model's run end later than `-n` said. Safety as 06/07: TX_ENABLE = 0, CONV_ENABLE = 0 in 08A / 08P, receive only, check.sh green (step 7 includes dsp_probe8).

## 08P: what HSK0 says

Before HSK1 low, one HSK0 LOW pulse (500 us, then 500 us high; longer if the clock is slower) per stage reached. `dsp load` counts
each as a pause, so **"N pauses" in its line = the last stage reached**:

| N | stage done |
|---|---|
| 1 | the program was entered (kernel jump, vector table) |
| 2 | core_init (IRPTL / LIRPTL / IMASKP / IMASK cleared, cache flushed) |
| 3 | pll_init (PLL 245.76 MHz) |
| 4 | board pins, SPIB link, core timer |
| 5 | both codecs (TWI) |
| 6 | module inits, SPORT2 / SPORT4 on: then HSK1 low and MODE1 IRPTEN |

N < 6 with "HSK1 stayed high": hung in stage N + 1. "HSK0 stayed low for 2 s" with N pauses: stuck inside pulse N (EMUCLK not
counting). Model: `OK HSK1 high after boot select 2 (..., 6 pauses)`.

After HSK1 low the main loop (no IDLE) sends a frame about every 19 ms, idle level HIGH: sync LOW 1000 us, HIGH 300 us, then 8
bits, each LOW 100 us (0) or 300 us (1) + HIGH 200 us, then HIGH 15 ms. Measured sync width W: CCLK = 245.76 MHz x 1000 us / W
(the bit widths scale the same way). Bits in order:

| bit | 1 means |
|---|---|
| T | core-timer interrupts were taken since the last frame |
| F | SPORT4 frame interrupts were taken since the last frame |
| C | TCOUNT counts |
| B | SPIB bytes arrived (e.g. after `dsp word 0x020000a0`) |
| P | IMASKP != 0 when the kernel started (left by the boot ROM) |
| L | an unmasked interrupt was latched when the kernel started |
| M | IMASK != 0 when the kernel started |
| S | a PC / status / loop stack was not empty when the kernel started |

Model, ICOM-like clock: `TFCB--M-`; without frame clock `T-CB--M-` (check.sh 13, cosim group probe8).
No frames: HSK0 = 0 = died inside its first interrupt (the first 4 interrupts hold HSK0 low); HSK0 = 1 = main loop stopped outside.
P / L / M / S = 1 marks what 03..07 started with.

## Procedure (owner present, receive only, ICOM's FPGA as for 06P)

1. `fpga load icom`
2. `dsp load O705RX08P.LDR LOAD-OWN-IMAGE keep`: note the whole line (pauses, OK / FAILED). After HSK1 low the probe does not
   raise HSK0 for replies, so a FAILED identity step after "HSK1 high" is expected.
3. `dsp pins 300`, then `dsp pins 1000` (first 64 edges are printed with times).
4. `dsp word 0x020000a0`, then `dsp pins 300` (B should become 1, HSK1 high if not already).
5. `dsp status`, `dsp release`.
6. Only if 08P shows T = 1 (or F = 1) and HSK1 high: cold start, `fpga load icom`, `dsp load O705RX08A.LDR LOAD-OWN-IMAGE keep`.
   Expect `OK ... IF-DSP runs: program 306, FPGA 300, data 300`; if FAILED: `dsp pins 1000`, `dsp status`, `dsp release`.
   Then the plan below (steps 3..10, with 08A / 08B in place of 06A / 06B).

# Radio test of dsp_rx: images O705RX06A / O705RX06B, prepared 2026-12-08 (night), NOT run

**Why 06 (2026-12-08 night)**: O705RX05A on the radio (`out/radio2/dsp_05A.txt`): `b858 bytes ..., 1 HSK0 pauses, HSK1 went low
(boot accepted)`, then `FAILED: IF-DSP boot: HSK1 not high within 2 s of boot select 2, 0xb858 bytes, 1 pauses`. 05 reached the
end of its start-up with interrupts on, but the word `020000A0` never arrived. Cause: the CPU link's word length.
- The CPU's RSPI3 runs SPCMD0 = 0xE70C (ICOM fw FUN_20119304, `main/probes/dsp_common/dspfpga.h:412`, docs/DSP_FPGA_BOOT.md 3.5):
  8-bit frames, SSLKP = 0, so SSL = DSPCS is negated after every byte.
- Pins [C SM p81 crop 390 600 110 170, port symbols crop 900 560 200 50]: DSPCS = DPI_P06 (ball L4), DSPCK = DPI_P05 (K3),
  DSPR = DPI_P08 (L3), DSPX = DPI_P07. They go straight to the main-unit CPU sheet.
- A SHARC SPI slave resets its SPI logic on its slave select ([D] HWR rev 1.1 p.A-225, SPIEN). Our SPICTLB 0x4306 had WL = 32
  bits, so no word ever completed.
- ICOM runs SPIB with WL = 8 and flips its one SPIB DMA channel between receive and transmit [I r1_306.lst]:
  - receive, 12cd1c + 12cccc: SPICTLB 0x80206 + SPIEN; SPIFLGB = 0, SPIBAUDB = 0; a 40-byte chained receive DMA
    (SPIDMACB 0x13); then HSK0 low (12605f / 126fa0);
  - reply, 12cdb3 + 12cd63: SPICTLB 0x40202 + SPIEN; 40 bytes of transmit DMA from b2c66, ten words MSB first; HSK0 high
    (126f72); back to receive when (0x28 - CSPIB) >= 4 n + 9 (125c5b).
06 does the same in src/board.inc:
- `lk_rx_arm` (receive) and `f_req` (transmit block) mirror ICOM's two set-ups; the ring is 256 bytes and `link_poll` joins
  4 bytes into a word;
- resynchronisation: a partial word older than 15 us with no new byte is dropped (counted in LK_RESYNC 0xB2129);
- the ring restarts at every switch back to receive.
The runner now gives DSPCS a frame per byte (sharc_iop.c; `--spib-cs-word` / SHARC_SPIB_CS_WORD=1 keeps the old framing, used
only for the example programs dsp_min / dsp_radio). The co-simulation replays 05A to exactly the radio line, as for 03A and 04A.
06A / 06B give `OK HSK1 high after boot select 2 (0xba68 boot bytes, 1 pauses)`, the six identity words, `7E 00` = `fe4f0165`
and `7E 04` = `fe430240` (A).
If 06 fails too, see "Diag instrumentation" at the end of this file.

## History: 05

**Why 05 (2026-12-08 late evening)**: O705RX04A on the radio (warm, ICOM FPGA, diag b7bef6820a52, `out/radio2/dsp_04A.txt`):
`b81c bytes clocked ..., 0 HSK0 pauses, HSK1 went low (boot accepted)`, then `FAILED: IF-DSP boot: HSK1 not high within 2 s of
boot select 2, 0xb81c bytes, 0 pauses`. Cause: both the kernel and board_init wrote `SYSCTL = 0x600000`, an absolute write.
That clears SYSCTL bit 2 IIVT. IIVT is 1 after reset in every valid boot mode ([D] PGR rev 2.4 table A-14 p.A-45; HWR rev
1.1 p.4-17). With IIVT = 0 the vector table is in the internal ROM, so none of 04's interrupt handlers ran. The core timer
and the frame interrupt never called link_poll, so the word `020000A0` waiting in the SPIB DMA ring was never handled and
HSK1 never rose. ICOM keeps the bit with a read-modify-write (its kernel 8C095: SYSCTL |= 0x600000).
What ICOM does between HSK1 low and HSK1 high [I r1_306.lst]:
- start-up 128b50: 1274fe PLL, 127603 flags, 1279fe codecs, 12606a link (its 125ebd ends with 12605f HSK0 low), 124ecf ...
- 128bac IMASK 0x20000, 128baf MODE1 IRPTEN.
- 128bb7: interrupt(0x19 = DPI, 128bf6). DPI_IMASK 0x40 = MISCB1 = DPI_P12 = PSVS (SRU2_INPUT4 0xD00000, [D] HWR table
  A-112). The handler re-runs the PLL routine 1274fe and the SPORT set-up 12d773. It is not part of the boot handshake.
- 128bbe clears FLAGS 0x4 (HSK1 low), the last step. Then the main loop 128bc9.
- The SPIB word 02 with bits 5..4 = 2 reaches handler 126414. While the one-shot flag b2cb1 is set it runs 12cde1 (flash
  tags), 1273d0 (ADC list), 12d195, 12d34c, then 126453 sets FLAGS 0x4 (HSK1 high).
So ICOM waits for nothing but the word 02 itself.
05 = 04 plus:
- SYSCTL by read-modify-write in the kernel and in board_init.
- HSK1 low moved to the very end of the start-up, after MODE1 IRPTEN, as ICOM does (src/dsp_rx.asm).
- The review fix: rbt_cs makes FLAG8 an output only if the pin reads high; a refusal is counted in LK_CS8LOW 0xB211B.
The runner models IIVT: the SYSCTL reset value is 4, and an interrupt taken with IIVT = 0 runs none of the program's code.
The co-simulation replays 04A and gives exactly the radio's line (cosim boot "model = silicon", next to 03A).
05A / 05B give `OK HSK1 high after boot select 2 (0xb858 boot bytes, 1 pauses)`.

## History: 04

**Why 04 (2026-12-08)**: O705RX03A on the radio (warm, diag b7bef6820a52): `dsp load: FAILED: IF-DSP boot: HSK0 stayed low
for 2 s (HSK1 high), 0xb810 bytes, 1 pauses`. Cause: the SHARC FLAGS rules. The value bit of an INPUT flag reads its pin,
and a write cannot change a flag's direction and its value in one instruction ([D] SHARC programming reference rev 2.4
p.A-12/A-13, p.4-89). 03's `BIT SET FLAGS F_HSK1_OE` read FLG1 = 1 (R332 220 k pull-up, [C] SM p81 crop 960 470 130 110;
HSK1 = ball A12 DATA1 via R218, crop 410 250 60 100) and so made HSK1 an output HIGH for good. The kernel and stream were
fine: all 0xb810 bytes went in, board_init's FLAGS write pulled HSK0 low (the one pause), and HSK1 never went low.
04 follows ICOM's start-up [I 127644..127698, 12605f, 128bbe]: FLAGS_INIT is written twice (directions, then values) with
HSK1 and HSK0 driven HIGH, HSK0 is dropped after the link set-up and HSK1 by a value write (`BIT CLR FLAGS HSK1`).
rbt_cs and the kernel also give direction and value in separate writes. The runner now models these rules (sharc_core.c
FLAGS pin model, default on; `--no-flagpins` = the old model). The co-simulation replays 03A and gives exactly the radio's
line (`check.sh` 13, cosim boot "model = silicon"); 04A / 04B get `stream accepted`. Side finding: under the same rules
03A's single FLAGS write left TXFS, SCS_ATT, RXATTS, PDN_CODEC1/2 and DACTLS at their pin level (internal pull-ups: HIGH)
for its whole ~2 s life. Nothing was transmitted: TXFS only switches IC441 (NJG1650) VCTL3, and no TX DAC, PA or TX rail
was set up. In 04 those lines are at the pin level for at most 8 core cycles between the two writes; ICOM's start-up has
about 15 instructions. TXFS has R441 1 k + C441 1 nF = 1 us in front of VCTL3 ([C] SM p82 crop 100 600 160 90).

Only with the owner present. Receive only in both images (TX_ENABLE = 0, no compiled C): transmit words are ignored, the
primary SPI is never enabled, DPI_P02 / P04 are never driven, RBT_CS_IF (FLAG8) is only ever driven high (`check.sh` steps 7,
9, 12 `tx_safety`, 14 fuzz). They have run only in the standalone runner and the co-simulation of firmware-main's link, never
with firmware-main on the live emulator: do that first if the morning allows (project rule).

**Order: test A first. Only if A gives no reception (step 5: level 0 / noise only, no tone), test B.**

## The files

| Item | A | B |
|---|---|---|
| File (card `\DIAG\`) | `out/ifdsp/radio/O705RX06A.LDR` | `out/ifdsp/radio/O705RX06B.LDR` |
| Variant | `dsp_rx`, CONV_ENABLE = 0 | `dsp_conv`, CONV_ENABLE = 1 |
| Size (`dsp load` reports the same) | 47720 bytes | 47720 bytes |
| CRC-32 (zlib, as `dsp load` prints it) | `da6a3d39`; allow-list `{ 0xDA6A3D39u, 47720u, "open705 dsp_rx 06A" }` | `6425142c`; allow-list `{ 0x6425142Cu, 47720u, "open705 dsp_conv 06B" }` |
| SHA-256 | `ece8232ae235f6e6c63a87fd4e854d7b79830c3036558180342d59f54bf3bcbb` | `a9da771b5d0d21cda515d945a3ccf6d6493303232f2ad98c6c5a39dfc5ed45c4` |
| `dsp load` boot line (co-simulation) | `0xba68 boot bytes, 1 pauses` | `0xba68 boot bytes, 1 pauses` |
| 7E 00 reply | `fe4f0165` | `fe4f012d` |
| 7E 04 reply after a normal start (new) | `fe430240` | `fe430258` |

Format: bytes of IC553 from 0x040008 (no 8-digit tag), every stream word bit-reversed, big-endian; offset 0. Made by
`./docker.sh build sh build.sh` (`tools/mkradio.py`). Any rebuild gives other CRCs: take them from `out/ifdsp/radio/*.txt`.
O705RX04A / 04B and 05A / 05B (still in `radio/`, left untouched; the co-simulation replays 04A's and 05A's radio lines) and
O705RX01 / O705RX02 / O705RX03A / O705RX03B are OBSOLETE (moved to `radio/stale/`): delete them from the card (03A stays in
`stale/` because the co-simulation replays its radio failure).

**The one difference between A and B**: the build constant CONV_ENABLE (the two generated top files differ in that line only;
11 of 11780 stream words differ, checked by `cosim.py` group boot). With it B, after the CPU's word `020000A0` (FPGA route 2) and
with FLAG8 read back high, bit-bangs on RBT_DO_IF / RBT_CK_IF (DPI_P01 / P03 via SRU2 constants, about 2 MHz, MSB first, clock
idle low): attenuator byte `00` + SCS_ATT strobe; ICOM's 12 AD9266 words `000800 000901 000B00 000D00 001000 001481 001500 001600
001700 002A01 010101 00FF01`, SCS_ADC (FLAG7) low around each; AD9706 words `0001 0200`, SCS_DAC (FLAG6) low; then `000800
00FF01` when word 00 bit 22 (receive on) is set; HSK1 rises only after the list (ICOM's order). At run time the RF gain / level
loop drives the step attenuator (byte + strobe, RXATTS / RXTHRUS) instead of A's digital fall-back. Every register value was
re-checked in the AD9266 / AD970x data sheets (CONVERTERS.md 10). B differs from ICOM's moment in two points: the attenuator
byte 0 goes out in route 2 (ICOM: before HSK1 low) and the flash tags are not read. If the list cannot finish (no FPGA frame
clock), B raises HSK1 after 0.5 s anyway and `7E 04` answers `fe4303..` (state 3).

## Plan (console of firmware-main; commands as in `main/diag/m_boot.c`, `main/diag/M_IFDSP.md` 7)

| # | Step | Expected | Abort if |
|---|---|---|---|
| 0 | Dummy load or receive antenna only; bench supply with current reading; `ic553 backup`, note its CRC-32 | `OK \DIAG\IC553.BIN 2097152 bytes` | backup fails: stop, nothing else today |
| 1 | Baseline with ICOM's program: `dsp load icom`, `ifdsp on 7074000 usb 2`, signal generator -73 dBm, `ifdsp smeter`, `ifdsp beep`, note supply current and the S-meter value; also -53 dBm; `ifdsp off` | identity 3.06, audio, level near 252, beep | baseline itself does not work: stop |
| 2A | COLD start (power off / on: no ICOM setting survives in the converters). `dsp load O705RX06A.LDR LOAD-OWN-IMAGE` | `47720 bytes of stream, crc32 da6a3d39: NOT in the built-in list`, `confirmation word given`, `OK SPI-slave boot from RAM: IF-DSP runs: program 306, FPGA 300, data 300` | other size / CRC (wrong file); `RBT_DI read low` (stream not sent, safe); `FAILED`: `dsp load icom`, stop, keep the log |
| 3 | `ifdsp on 7074000 usb 2`; watch the supply current; `ifdsp raw 0x7e040000` if the console shows replies | link answers, current within 50 mA of step 1; reply `fe430240` (bit 6 = FPGA frame clock seen) | current higher, heat or smell, HSK1 timeout: `ifdsp off` |
| 4 | `ifdsp beep`, `ifdsp af 80` | beep in the speaker (IC251, TPA0211, AFOS work); no pop louder than ICOM's | continuous loud noise: `ifdsp off` |
| 5 | Generator -73 dBm, then -53 dBm at 7074.0 + 1 kHz: `ifdsp smeter`, listen | EITHER a 1 kHz tone and the level rising by about 100 per 20 dB OR level 0 / noise only (an AD9266 never selected stays in pin mode; its SDIO/PDWN pin level decides power-down, SCLK/DFS the format [D AD9266 p.26]). Both are RESULTS. Note the S-meter values against step 1 | - |
| 6 | Optional: `ifdsp raw 0x7e000000` (`fe4f0165`), modes `ifdsp mode cw`, `am`, `fm`, `ifdsp agc slow` | mode changes audible | link stops answering: `ifdsp off` |
| 7 | ONLY IF step 5 gave no reception: `ifdsp off`, COLD start again, `dsp load O705RX06B.LDR LOAD-OWN-IMAGE` | `47720 bytes of stream, crc32 6425142c`, then `OK ... IF-DSP runs` (HSK1 about 40 ms after `020000A0`; if about 0.5 s: the list did not run, see 7E 04) | as 2A |
| 8 | B: `ifdsp on 7074000 usb 2`, `ifdsp raw 0x7e040000`, then steps 4 and 5 | reply `fe430258` (normal, list sent, receive on sent, frame clock seen); `fe4303..` = HSK1 by timeout, `..x1..x3` in the low bits = converter error 1 FLAG8 / 2 route / 3 attenuator value. Reception now = the converter words were what A lacked | as 3 |
| 9 | B: generator -33 dBm (strong), `ifdsp smeter`; RF gain down and up | the S-meter stays sane, no distortion; supply current steady (the attenuator is switched by the level loop) | as 3 |
| 10 | End: `ifdsp off`, `dsp load icom`, `ifdsp on` (ICOM's program runs as in step 1), `ic553 backup` again | same CRC-32 as in step 0 = the flash is untouched | CRC differs: stop using the radio, restore from the step-0 backup |

Optional instead of B (needs a DSP reload while PWRS stays on; ask the diag agent): WARM start of A behind ICOM's program in
receive (ICOM sets the converters, A reloaded): reception there but not in step 5 confirms the same conclusion without B.
If ICOM was last in "receive off" or transmit, the ADC keeps register 08 = 01 (power-down) through a warm start [D].

General abort criteria: supply current above the ICOM baseline by more than 100 mA; anything hot; a console line with FAILED /
fault; no answer on the link for 2 s; any sign of transmission (there must be none: TXFS stays low).
After any abort: `ifdsp off`, `dsp load icom`, power cycle, check that ICOM's program boots.

## What the test tells about the open [G] items (CONTRACT.md 9.4)

| [G] item | Dependence of A / B | What the test reveals |
|---|---|---|
| TX side-band sign | none (receive only) | nothing |
| S-meter anchor (S9 = 253 at -62.2 dBFS), AGC base gain | only the numbers / loudness | step 5 against step 1 at -73 / -53 dBm: the offset to ICOM's level |
| Which stream the level loop reads, scale 0.7526 | A: digital attenuation only; B: the real attenuator | step 9 (B): attenuator words at strong signals vs ICOM's meter behaviour |
| Low bytes of the FPGA words, DFR_WFM scale, WFM start | masked low byte (8 bits of resolution at most) | clean audio in step 5; WFM only if `mode wfm` is tried |
| When the FPGA starts the frame clock, SPIB prefetch, boot rate | link works without the frame clock (core timer); B's list needs it, bounded by the 0.5 s timeout | `dsp load` boot line, HSK1 timing, `7E 04` bit 6 and HSK1 state |
| FM audio level, FM noise high pass 0.35 | none for SSB | step 6 `mode fm` with an FM signal: loudness against SSB, squelch noise byte |
| NR / auto-notch factors, NB detector | none (off by default) | nothing unless switched on |

Not part of this test: transmit (`dsp_trx`), the IQ stream on the CPU side, C code.

## Diag instrumentation if 06 also fails (proposal for the diag agent; NOT implemented here, main/diag/ is another agent's)

Today a failed `dsp load` puts the DSP back into reset at once, so nothing can be seen after the 2 s.

1. `dsp load <file> LOAD-OWN-IMAGE keep`: in `main/diag/m_boot_glue.h` `mb_sharc_ram()` (and its caller `dsp_ifboot`,
   `main/diag/t_dsp.c:255-264`), on a failure after "boot accepted" leave DRESD high, PWRS on and the FPGA configured. Record
   that state, so that `dsp release` or the end of the session restores reset and rails. Only the reset at the failure
   path changes.
2. `dsp pins <ms>`: sample P7_6 (HSK0) and P7_7 (HSK1) every 10 us for <ms> ms and print the edges with times. Read only,
   using the existing `pin(7, P7_HSK0 / P7_HSK1)`.
3. `dsp word <hex>`: send one word on RSPI3 with `df_mux`'s own frame path, i.e. `df_rspi3_setup()` + the existing word
   send, with no HSK0 check. Then sample HSK0 / HSK1 for 5 ms. Restrict it to the receive-safe words that `mif_allowed`
   already accepts.
With 1 + 2 the DSP side can be read without a new image. If needed, an instrumented 06 variant could toggle HSK0 once per
SPIB byte taken by link_poll and hold HSK1 low forever. It would show over `dsp pins` whether bytes arrive at all: no edges
= no SPIB clock / select at the SHARC; edges in fours = words arrive but are not decoded.

## Probe image O705RX06P (2026-12-08 night, after 06A failed like 05A) - receive only, diagnostics

| File | Size | CRC-32 | SHA-256 |
|---|---|---|---|
| `out/ifdsp/radio/O705RX06P.LDR` (variant dsp_probe = 07A + PROBE = 1) | 47924 | `4d902de0` (allow-list `{ 0x4D902DE0u, 47924u, "open705 probe 06P" }`) | `a8b2b11a50c0808388201622bbd65a16a3b48b3d9d6060b085f7365c328652c3` |

Safety: the same checks as A pass (check.sh 7 `spi_master_off_dsp_probe`; TX_ENABLE = 0, CONV_ENABLE = 0, FLAG8 only high).
The radio-tested 06A (da6a3d39) was overwritten by a rebuild; the rebuild was moved to `radio/stale/*.rebuilt-NOT-the-radio-file`.
The same sources without the probe are now **O705RX07A / 07B** (ddc1dcab / 3bfe8a01, 47924 bytes): 06 + inactive probe hooks +
CPSPIB written without bit 19 (PCI), as ICOM's 0x386e5.

Behaviour of 06P (`src/board.inc` pr_tick):
- HSK1 works exactly as in 06A/07A: low as the last start-up step, high on the first word 02 with route 2.
- HSK0 is only a diagnostic output after HSK1 low. It no longer does the reply handshake, so do not send 80000000 to it.
  - Heartbeat: every 4096 link polls, HSK0 toggles on 8 consecutive polls (8 edges).
  - Edge spacing 20.8 us = the SPORT4 frame interrupt polls (FPGA FRM / BCLK run), burst every ~85 ms.
  - Edge spacing 50 us = only the core timer polls (no frame clock), burst every ~205 ms.
  - Outside bursts: one edge per byte the SPIB receive DMA delivered, at most one per poll, so a word = 4 edges >= 20.8 / 50 us
    apart, within about 0.2 ms.
Model (check.sh 13, cosim probe): 5 bursts in 450 ms at 20.8 us, 2 bursts at 50.1 us without the frame clock, 4 edges for each of
`7E000000` and `22001300` sent without HSK0 check.

Procedure (diag additions being made by the diag agent): `dsp load O705RX06P.LDR LOAD-OWN-IMAGE keep`, then `dsp pins 1000`,
then `dsp word 7E000000` (sample 5 ms; NOT 80000000), `dsp word 22001300`, `dsp word 020000A0`, then `dsp pins 1000` again.

| Hypothesis | `dsp pins 1000` after the load | `dsp word XXXXXXXX` (5 ms) |
|---|---|---|
| H1 the program is dead / hung after HSK1 low (crash in the first interrupt, IVT, PLL ...) | NO HSK0 edges at all; HSK1 low | nothing |
| H2 alive, only the core timer runs (no FPGA frame clock / SPORT4 interrupt) | bursts of 8 edges 50 us apart every ~205 ms | as H3 / H4 |
| H3 alive, frame interrupt runs, the SPIB receives NOTHING (pins / SRU2 / SPI mode / DMA) | bursts 20.8 us apart every ~85 ms | no edges besides a burst |
| H4 bytes arrive and words are joined | bursts | 4 edges per word; `020000A0` -> HSK1 goes high (dsp load would have passed: then the CPU side of `dsp load` differs) |
| H5 bytes arrive but not 4 per word (CS held over the word, overflow, a different word length on the wire) | bursts | 1, 2, 3 or >4 edges per word; HSK1 stays low on `020000A0` |
| H6 bytes arrive 4 per word but the word is not decoded (byte order / alignment) | bursts | 4 edges, HSK1 stays low on `020000A0` |
| H7 the program restarts / resets (e.g. watchdog, RSTI) | bursts stop and HSK1 rises (pull-up) or HSK1 goes high-low | - |
Note: the heartbeat starts only after HSK1 low (PR_ON), so the stream part of `dsp load` sees 06P exactly like 07A; `df_mux`
(020000A0) does not look at HSK0.
