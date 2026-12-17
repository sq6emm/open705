# M_TXMOD - modulated transmit (`main/diag/m_txmod.c`)

Module `m_txmod` gives the transmit module (`m_tx.c`, `M_TX.md`) what a real transmission needs per mode: the IF-DSP
words of USB / LSB / CW / AM / FM (RTTY: derived, see 9), a modulation source (microphone through the DSP, or audio made by
the main CPU: test tone, two-tone, WAV file from the card), the CW key, the FM repeater tone. Everything that makes
transmit safe stays where it was and is not repeated here: arm word, power control, time-out, every protection and
automatic-off rule, the fail-closed sub-CPU gate, the receive <-> transmit hand-over (`M_TX.md` 14).

Evidence marks: **[S]** read from / executed in ICOM's firmware 1.40 (`inputs/705E140.dat`, addresses of the loaded
image), **[O]** observed on the wire of the stock firmware running in the QEMU machine (`705-qemu/docs/research/dsp_mock.md`
9), **[P]** measured on ICOM's DSP program run in the stand-alone SHARC runner, **[D]** derived, not observed.
Nothing here has been run on a radio, and nothing by this module's author on the QEMU machine.

## 1. Console

All commands are sub-commands of `tx` (so the rule "any console line that is not `tx ...` ends transmit" covers them).

| line | meaning |
|---|---|
| `tx mode [auto\|carrier\|usb\|lsb\|cw\|cwr\|am\|fm\|rtty\|rttyr]` | `auto` (default): the receiver's mode while the receiver is on (WFM / DV refused), else the adjust-mode carrier of `M_TX.md`. `carrier`: always that carrier (the behaviour before this module). A named mode: that mode, FIL2 (FM: FIL1), also from receive. |
| `tx mic` | source = microphone (default). Codec -> IF-DSP, nothing from the main CPU. MICBS 255 while transmitting. |
| `tx tone <50..3400 Hz> [peak]` | source = one tone made by the main CPU (peak 1..32767, default 8192) |
| `tx two <Hz> <Hz> [peak]` | source = two equal tones, `peak` = peak of the sum |
| `tx wav <file.wav>` | source = a WAV file (16-bit PCM, 8 / 16 / 24 / 48 kHz, mono or stereo -> 8 kHz mono, module AUDIO's loader). Loaded when typed, with the switched rails off; transmit ends by itself at the end of the file. |
| `tx micgain <0..255>` | word 58 byte 0 (default 128, ICOM's default) |
| `tx moni <0..255>` | monitor level, word 59 (0 = off, default); with it word 01 bit 11 stays set in transmit |
| `tx ctcss <Hz>\|off` | repeater tone for FM: one of ICOM's 50 tones (`88.5`, `100`, ...) |
| `tx cw "TEXT" [wpm]` | only while transmitting in CW: keys the text (5..60 wpm, default 20) |
| `tx key down\|up` | only while transmitting in CW: the key by hand |
| `tx mod` | the settings; while transmitting also the words, the stream counters and the key |

Settings are refused while transmitting ("refused: transmitting; tx off first"); `tx cw` / `tx key` are refused unless
transmit is on in CW. `tx on` / `tx off` / `tx power` / `tx freq` / `tx timeout` / `tx status` are unchanged.
CW has no break-in here: `tx on` puts the radio into transmit with the key up (no RF), the key words then make the
carrier, and transmit stays on until `tx off`, the time-out or any automatic-off rule.

## 2. What ICOM's firmware does

One builder makes all IF-DSP command words: **FUN_2011b120** [S] (27-word table at 0x204987C0, settings struct `st` =
0x203E1B30). The transmit-relevant inputs:

* T/R sequencer byte 0x20380BD2: bit 4 = transmit (word 00 bit 23, else bit 22), bit 2 = modulation on (word 00 bit 4).
  The sequencer sends word 00 twice at key-up - state 2 (transmit, no modulation), about 4 ms later state 3 - and in the
  reverse order at un-key [S][O: `00400902` -> `00800902` -> `00800912` in the adjust mode].
* **FUN_20060b84** [S] (modulation source) writes, from the mode and the MOD-input setting: `st+0x332` MIC muted (word 00
  bit 2), `st+0x333` USB MOD muted (bit 1), `st+0x335` (bit 10; 1 in every transmit case), `st+0x324` mic gain (word 58
  byte 0), `st+0x32B` USB MOD level (byte 2), `st+0x36D` level of the CPU's own audio stream (byte 1), and the stream
  gate (FUN_200ffd10 -> byte 0x20380875).

Word 00 [S]: 23 TX, 22 RX, 21 carrier on (keyer / tune, `st+0x368`), 20 tone encoder, 19 DTCS, 16 CW key (0x20380B39,
FUN_2011b7e4), 15 RTTY space (0x20380B3A), 14 NB, 13 NR, 12 ANF, 11 RTTY, 10 `st+0x335`, 9 first word after a DSP start,
8 AGC on, 6 notch, 4 modulation on, 2 MIC muted, 1 USB MOD muted.

Per mode, executed in the test harness (FUN_20060b84 then FUN_2011b120 with the stock default settings, AGC on, TX
bandwidth WIDE) and equal to the observed words [O] where those exist:

| mode | word 22 | 00 state 2 | 00 state 3 | word 58 | source |
|---|---|---|---|---|---|
| USB, MOD = MIC | `22000013` | `00800102` | `00800512` | `58000080` | microphone; stream gate 0 [S][O: VOX] |
| LSB, MOD = MIC | `22010113` | same | same | same | |
| AM | `220A0A13` | same | same | same | |
| FM (FIL1; FIL2 = `220B0B13`) | `220C0C13` | same | same | same | with a repeater tone bit 20 in both words (`00900102` / `00900512`) and word 61 [S][O: `00900510`] |
| voice TX memory in any voice mode | as the mode | `00800106` | `00800516` | `58008080` | CPU's audio; stream gate 1 [S] |
| CW / CW-R | `22020213` / `22030313` | `00800106` | `00800516`, key down `00A10516` | `58000000` | key words [S][O: 60 ms dots at 20 wpm] |
| RTTY | `22040413` | `00800906` | `00800D16` | `58000000` | mark; space = bit 15 [S] |

(The low bytes of word 22 are the receive filter's; the exact values the tests compare are the builder's for the
frequency and filter in use. `00800510` in [O] is the same word with MOD = MIC,USB.)

Other words [S]: 59 = monitor level in byte 0 when MONI is on (0x20380B95 bit 2), and word 01 bit 11 then stays set in
transmit; 61 bits 23..16 = repeater tone number: index in the tone list at 0x20307D54 (50 tones, 67.0 .. 254.1 Hz),
mapped by FUN_20119b98 (index >= 24 -> +1: the DSP's list has one more entry); 40 bits 23..20 compressor (0 = off),
19..10 transmit tone controls; 57 VOX; 43 CW pitch; 22 low byte bits 3..0 SSB transmit bandwidth.

**MICBS** [S]: FUN_2011b538 writes IC111 DA4 = 0xFF or 0 from `st+0x360`; the live notes have "MICBS on" in transmit.
No microphone source select in the main CPU was found: the microphone goes codec IC251 -> DAR_MIC1 -> IF-DSP, the main
CPU only sets the mute bits and the gain.

**ALC**: an analog loop (POCV set point against the forward detector); the main CPU does nothing per mode. Not found:
a CW rise-time word, a side-tone level word (pitch = word 43, level probably word 50 byte 1 [D]), a deviation word (FM /
FM-N is the mode code 0C / 0B).

## 3. The audio slot question (M_AUDIO.md, question 2) - settled

The main CPU sends one stereo stream to the IF-DSP (DCR_PLAY: SSIF0 transmit, DMAC channel 4, 48 kHz, 32-bit words).

* The stock pump **FUN_200ffe2c** [S] fills each frame's **word 0** with playback (`(u16)sample << 16`, 8 kHz
  zero-stuffed x6) and **word 1** with transmit audio selected by the gate 0x20380875: 0 = zero, 1 = the 8 kHz voice-TX-
  memory ring as `sample x 0x10000` zero-stuffed x6, 2 = the 48 kHz network ring.
* ICOM's DSP program [P], given a 1 kHz tone in one slot of its DCR_PLAY receiver:
  * second slot of the frame: reaches the transmit IF output only in transmit with the modulation bits (`0080051x`), with
    a level proportional to **word 58 byte 1** (0x80: -8.9 dBFS, 0x40: -14.9, 0: silent); the mute bits 2 / 1 do not gate
    it; in receive it does nothing;
  * first slot: speaker playback in receive (and, about 19 dB lower, still on the speaker in transmit); never on the
    transmit IF.

So: **word 0 (LEFT) = playback, word 1 (RIGHT) = transmit modulation**, scaled by word 58 byte 1. `M_AUDIO.md`'s
playback in word 0 is right; the earlier QEMU note "playback seen on R" was that machine's slot counter (its SSIF model
has no L/R tag: 5.2).

Limits of [P]: one mode and frequency (USB 14.1 MHz); L / R are the runner's slot parity; bits 4 and 10 were not
separated. On hardware the alignment word 0 -> LEFT rests on the stock start sequence that `aud.c` copies (dummy write,
ten FRM edges, then SETEN); that is checked in the Unicorn rig only.

Consequence used as a safety property: the DSP ignores the modulation slot unless it is in transmit, the modulation bits
are set **and** word 58 byte 1 is non-zero - three things only `m_txmod` sets, and only for a CPU source.

## 4. What the module sends

`tx on` (m_tx.c `start()`) asks `mtxm_begin()`: carrier mode -> the old path, untouched. Otherwise:

1. Block: from receive in `auto` the receiver's own block (nothing of receive is re-sent); else `mif_words(hz, mode, fil)`
   of module IFDSP (tested against the stock builder there), sent as the difference to what the DSP holds. Word 01: AF
   gate closed (bit 11 only with `tx moni`).
2. Word 00, state 2: `00800000 | (receive word 00 & 0x79E1) | mute`, mute = `02` with the microphone in a voice mode,
   `06` otherwise; `| 0x100000` in FM with `tx ctcss`. Then, if different from the block: word 58 (`58000000 | micgain` microphone, `58008000 | micgain` CPU
   source, `58000000` CW / RTTY), word 59, word 61.
3. 4 ms later word 00, state 3: state 2 `| 0x410`.
4. MICBS (IC111 DA4) = 255 with the microphone in a voice mode, else 0.
5. Un-key: key up and stream stopped first, then state 2, the stock sequence of `M_TX.md` 2.4, the receive word 00, and
   words 58 / 59 / 61 / 01 back to the block's values. From receive the receiver then gets its session back as before.

The tests compare these words with the stock routines' output for every mode and source (8).

## 5. The CPU's audio

Only in a voice mode with source tone / two-tone / WAV, only between the state-3 word and the un-key:
SSIF0 + DMAC channels 3 / 4 exactly as module AUDIO starts them (same `aud.c` calls, 2400-frame ping-pong sets, the
receive direction drained and dropped). Each set: **word 1** of every sixth frame = `sample << 16` (8 kHz), all other
words of the modulation slot zero, **word 0 never written** (playback slot zero in every frame). The pump runs from
`bg_poll` (`mtxm_pump`). If a set is missed or the clocks stop, the stream is stopped and started again (counter in
`tx mod`); a stream that cannot start is reported and transmit goes on without modulation. End of a WAV file ->
`tx: OFF (modulation source ended: end of the WAV file)`.

The modulation slot is zero whenever the module is not modulating because the stream does not exist then: the SSIF
transmitter is off and P2_11 is an input. Module AUDIO stays excluded during transmit (`audio_open()` refuses) - the
stream above is the only user of DCR_PLAY in transmit. The WAV samples live in module AUDIO's play buffer (0x20500000);
`tx on` checks a checksum and refuses if something else used the buffer since `tx wav`.

Level: full scale of the slot at word 58 byte 1 = 0x80 gave -8.9 dBFS at the DSP's transmit IF output [P]; what peak
gives full power on a radio is not known. The default peak 8192 is a cautious quarter scale; the ALC loop limits the
peak power in any case.

## 6. CW

Key down = word 00 state 3 `| 0x00210000` (bits 21 + 16), key up = state 3 again - the two words stock alternates [O].
`tx cw` uses PARIS timing: dot = 1200 / wpm ms; dash 3, gap inside a character 1, between characters 3, between words 7
dots. Edges are scheduled from the CPU cycle counter without accumulating error and sent from `bg_poll`; a console line
or a display update can delay a single edge (in the emulation tests the worst error is below 1.5 ms). Characters:
letters, digits, `/ ? . , = -`; others are skipped. The side tone is made by the DSP (pitch word 43 of the block); with
the AF gate closed it is not heard unless `tx moni` is set [D]. No sub-CPU change was needed: the key is a DSP word,
the KEY jack is not used.

## 7. Safety summary

* Unarmed: `tx on` is refused before this module is asked; `tx cw` / `tx key` need a running CW transmission.
* `mtxm_unkey()` (key up, stream off) is the first step of `stop()` for every reason; with a protection ("fast") it comes
  directly after SCTXS goes low, so the fail-safe order of `M_TX.md` is unchanged. The fault path (`m_tx_abort`) stops
  the DMA / SSIF by register writes and sends nothing.
* Nothing in this module writes a transmit pin, the RF / PA bus (except the MICBS value through `m_tx.c`) or the sub-CPU.

## 8. Tests - `emu/diag/test_m_txmod.py` (suite `diag-m_txmod`)

Reference = ICOM's routines executed on the official image (FUN_20060b84 + FUN_2011b120 per scenario, tone list
0x20307D54 + FUN_20119b98), independent of `m_txmod.c`.

| test | guarantees |
|---|---|
| `unarmed` | nothing unarmed / while off; bad arguments refused; settings refused while transmitting |
| `legacy` | default without receiver and `tx mode carrier`: the old words exactly, no frame on DCR_PLAY |
| `words` | USB / LSB / AM / FM with CPU source and with microphone, CW, CW-R, RTTY: words 00 (state 2, 3), 22, 58, 59, 61 = stock; stream runs exactly when stock's gate is 1; MICBS; un-key words; all off after |
| `slot` | tone and two-tone: samples in word 1 only, stock format, right frequencies and level; playback slot zero; no frame after `tx off`; microphone: no stream |
| `wav` | file sent sample for sample, automatic off at its end, stereo 16 kHz reduced, overwritten buffer refused |
| `cw` | no carrier before the key; `CQ TEST` at 20 wpm decoded from the key words, element timing, 12 wpm, manual key, time-out with the key down |
| `fm_tone` | bit 20 + word 61 = stock for 88.5 / 100.0 Hz, monitor words, all 50 tones against the stock list |
| `autooff` | time-out, other console line (`audio ...`), page change, protection, `tx off`, console gone: stream and key end with the un-key |
| `handover` | from receive in the receiver's mode (USB tone, FM microphone): no boot, stock words, receiver block not re-sent, receive restored; `tx mode carrier` from receive; WFM receiver refused |

Rig extension (`ModPa` in the test file, nothing else changed): the PA model's carrier rule per mode - CW follows word 00
bits 21 + 16, RTTY / AM / FM carrier, SSB power only from modulation = peak of the modulation-slot samples of the last
20 ms x word 58 byte 1 / 0x80 (full drive at peak 8192), or a test-set microphone level x word 58 byte 0 / 0x80 when
bit 2 is clear. The gating is what [P] shows; the level law is the model's own.

## 9. Not known / not verified

* Nothing was run on a radio or on the QEMU machine by this module's author.
* Slot alignment on hardware (3). If the first DMA word went out in the other slot, the tone would be in the playback
  slot: no modulation, and a quiet tone in the speaker path - not a safety problem, but no RF in SSB.
* The mute bits of the state-2 word and the words 58 with a CPU source are the stock values for a voice TX memory; that
  case was executed in the harness, not traced on the wire.
* `tx mode rtty` is the builder's output [S] for mark only; no FSK keying is implemented and RTTY outside the adjust
  mode was not traced.
* MICBS: the condition behind `st+0x360` was not followed; 255 in transmit with the microphone is from the live note.
* Level of the zero-stuffed 8 kHz stream after the DSP's interpolator on a radio; CW rise time and side-tone level;
  AM / FM / CW were not run on the DSP program in the runner.
* A dynamic microphone needs no bias; an electret (HM-243) does - MICBS 255 is ICOM's value, it was not measured.

## 10. Demonstration on the QEMU machine (main session only)

Expectations are from the machine's model sources (`qemu7300/qemu-machine/src/ssif.c`, `fake_dsp_tx.c`, `rz_a1h.c`) and
`705-qemu/scripts/live_view.py` (`/hw`: `tx`, `po`, `det_mw`, `tx_path`, `dac`; `/pa_state`: `po`, `pk`).
After `tx-arm <phrase>`, `tx freq 14100000`, `tx power 100`, `tx timeout 30`:

| lines | `/hw` and audio should show |
|---|---|
| `tx mode usb`, `tx tone 1000`, `tx on` | `tx` true, `tx_path` "ok"; `po` / `det_mw` > 0: the model mixes both slots of DCR_PLAY into its play source and modulates it in transmit (it does not look at word 58 byte 1). Level in the model: peak 8192 = 0.25 -> about 0.6 W PEP at the stock drive; `tx tone 1000 32767` approaches the POCV set point. `/machine/pa` `dsp-tx`: `mode=00 ssb=1 keyed=1 play>0`. |
| `tx two 700 1900 16000`, `tx on` | as above; `po` (mean) about half of `det_mw` (peak) |
| `tx mode usb`, `tx mic`, `tx on` | `po` 0 until the machine's microphone is driven (`/machine/pa` `mic-level` 1.0, `mic-hz`): then power; `dac` shows MICBS (IC111 channel 4) = 255 |
| `tx mode cw`, `tx on`, `tx cw "CQ TEST" 20` | `tx` true, `po` 0 until the text; then `det_mw` at the set power following the key (60 ms dots), `po` flickering; `tx key down` = steady carrier |
| `tx mode am`, `tx tone 400`, `tx on` | carrier at the AM ratio of the set power; `mode=0a` |
| `tx mode fm`, `tx freq 145000000`, `tx ctcss 88.5`, `tx tone 1000`, `tx on` | carrier at the set power; `mode=0c`; words `00900516` / `61080000` in the DSP log (`RZA1H_DEBUG=dsp`) |
| `ifdsp on 14100000 usb`, `band 14.1`, `tx tone 1000`, `tx on`, `tx off` | transmit in the receiver's mode, then "back in receive ... restored" |

Speaker / monitor stream: silent in transmit (AF gate closed). With `tx moni 128` the model's monitor path
(`fake_dsp_tx_monitor_sample`) adds the transmit audio / CW side tone to the speaker stream.

What the machine cannot show: whether the slot is right (its SSIF model has no L / R tag: every SSIFTDR write, the
dummy included, goes into one FIFO; with the DSP program enabled the alignment there is timing luck, with the mock DSP
both slots are summed); the effect of word 58 byte 1 with the mock DSP; real ALC, real audio levels, CW rise shape as
ICOM's DSP makes it (mock: 4 ms, chosen), microphone bias.
