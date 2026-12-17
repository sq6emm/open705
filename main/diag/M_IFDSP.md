# Module m_ifdsp: IF-DSP + FPGA signal chain in RECEIVE

Files: `main/diag/m_ifdsp.c`, `m_ifdsp.h` (API), `m_ifdsp_rows.h` (test rows), `main/drivers/ifdsp.c` (the command link: word sender + resend insurance, block the DSP has, status poll, scope
frame reader, 7E 00 query, PLL-lock wait / watch; M1.2), `main/drivers/dspfpga.c` (bring-up entry points `mif_bringup` / `mif_teardown`), tests `emu/diag/test_m_ifdsp.py`. Console prefix `ifdsp`, test group `m_ifdsp`.

State before this module: FPGA configured, SHARC booted with ICOM's DSP image, identity read, one beep
(tests `fpga`, `ifdsp`, `beep`). This module adds the receiver control: everything the main CPU sends to make the
DSP receive, as ICOM's firmware 705E 1.40 does it. Verified in emulation only (see section 9).

Confidence marks: **V** value seen on the wire from ICOM's firmware (boot trace or live stepping in QEMU);
**C** read from the decompiled stock code; **D** derived from C for a setting that was not seen on the wire;
**A** assumption; **R** replicated from stock without knowing the meaning.

## 1. Sources

| what | where |
|---|---|
| boot trace of the stock firmware, every RSPI3 word | `docs/evidence/stock_rspi3_trace_705E140.txt` |
| word builder (settings -> 27 words) | stock `FUN_2011b120` (0x2011b120, 3900 bytes), state struct `st` = 0x203E1B30, word table 0x204987C0 |
| sender of changed words | `FUN_2011977c` |
| mode code / notch / reply unpack | `FUN_20119bbc`, `FUN_20119bf8`, `FUN_2011e024` |
| mode tables | 0x2030C02D (word 22 code per mode), 0x2030C038 (rows: base mode, flags) |
| words stepped per control over CI-V with ICOM's firmware | `dsp_mock.md` 4, 8, 10.1 (local RE notes, not published) |
| earlier write-up of the receive words | `docs/RX_CONTROL.md` |
| FPGA tuning word rule | stock sub-CPU firmware 0x0800247A; open sub firmware command FD 14 (`main/drivers/sub_diag.h`) |

## 2. Link

RSPI3 (P3_0 clock, P3_1 select, P3_2 MOSI, P3_3 MISO), 2 Mbit/s, mode 0, 32-bit words MSB first, opcode in the top
byte. HSK0 (P7_6) high = a reply word waits; the CPU writes a command only while HSK0 is low and reads (clocking
`FFFFFFFF`) when it is high. Status poll: `80000000`, then HSK0 rises within some tens of us and the reply is read.
Reply class = top nibble. [V, C]

| reply | content | use |
|---|---|---|
| class 1 | bits 25..16 S-meter level (10 bit); bits 27..26 = 2: noise word, bits 15..8 sequence, 7..0 noise level | S-meter, FM squelch [C, V] |
| class 9 | class 1 with bit 31 = ADC overload | OVF [C] |
| class F | identity: `E0000000 \| record << 1 \| half` -> `F0 'c' 'c' 'c'` (program 3.06 / 1.12, FPGA 3.00 / 1.01, data 3.00 / 1.00) | version [V] |
| class 0, 2, 7, 8 | flags, TX meter, CW auto-tune offset, unknown | not used here |

## 3. Start-up sequence (what `ifdsp on` sends) [V: identical to the trace except where noted]

1. FPGA configuration and SHARC boot (`main/drivers/dspfpga.c`; boot-select words `02000030 02000090 020000A0`).
2. Default block, 27 words: `00000000 01000200 020000A0 11000000 13000000 20000000 22000000 2300FF00 24000000
   25000000 27000000 4007BDEF 41000000 42000000 43000000 44000000 45000000 46000000 50000000 51000000 52000000
   57000000 58000000 59000000 61000000 62000000 71000000`.
3. Identity requests `E0000002 E0000003 E0000000 E0000001 E0000004 E0000005`.
4. `12000000 30000500 3100CB33` [R: spectrum-scope words], `020001A0`, `01000201`, `01001201` [R].
5. FPGA tuning word through the sub-CPU (section 6; not on RSPI3).
6. Operate block = the words of the block that differ from the defaults, in table order; for 14.100 MHz USB FIL2:
   `00400306 020001A4 130226C8 2082986C 22000013 2300FF07 24078080 27004A00 4201C222 43003C00 45800000 50808033
   51808064 52808033 572B2B00`, then `30000502` [R].
7. AF gate: `01841651` (hold), at 25 MHz and above the wait for PLL lock (section 4, word 01), `01841650`, `01841E50`.

Differences to the trace, both intended: `27004A00` is added (the trace was made with a blank adjust block, where
the RX total gain byte stays 00 and the DSP is deaf: section 4, word 27); the power-on beep `44320000` .. `44000000`
is not sent. Bit 9 of word 00 (`00400306`) is set only in the first word 00 after a start; the block keeps `00400106`.

## 4. The parameter block

Table order = sending order. Slot 5 is word 20 or 21, whichever the filter needs; the DSP uses the one sent last.

| op | layout | values | conf. |
|---|---|---|---|
| 00 | function bits: 22 receive on, 14 NB, 13 NR, 12 auto notch, 11 RTTY, 9 first word after start, 8 AGC on, 6 manual notch, 2 + 1 always set in receive | base `00400106`; NB `00404106`, NR `00402106`, ANF `00401106`, MN `00400146`, AGC off `00400006`, RTTY `00400906` | V |
| 00 | never sent here: 23 transmit, 21 keyer, 20 / 19 TX tone, 16 CW key, 15 FSK key, 10 modulation routing, 4 TX modulation, 3 tone key. Not used: 18 / 17 (FM tone squelch / tone scan), 7 (set by stock under `st+0x3B8`, `0x3BD`, `0x31F & 0x3B7`: not traced), 5 (`st+0x331`), 0 (`st+0x64` bit 8) | | C |
| 01 | `0x01840040` + kept bits; bit 11 = AF gate open (squelch open); bit 0 = receiver HOLD: set around every change and while the synthesizer is unlocked, cleared once tuned and locked - on every band. While it is set ICOM's DSP program reports S-meter level 0 / noise 0 and gives no audio | `01841E50` open, `01841650` closed, `01841651` hold (stock from the first band change on: `01845E50` / `01845650` / `01845651`, bit 14 - not sent here, 8.3) | V |
| 02 | `0x02000000 \| route << 8 \| 0xA0 \| below 25 MHz << 2 \| (CW, RTTY, FM, WFM, DV) << 1 \| AM`; route 1 = internal speaker, 2 / 3 with a plug in the SP jack; bits 7, 5, 4 = the FPGA's boot-select field, must stay `A0` | USB `020001A4`, CW / RTTY / FM `..A6`, AM `..A5`; above 25 MHz bit 2 clear | V (HF), C |
| 11 | BFO offset, 13 bit signed, Hz: CW +pitch, CW-R -pitch, RTTY +mark, RTTY-R -(mark + shift), else 0 | `11000258`, `11001DA8`, `1100084D`, `11001709` | V |
| 13 | dial frequency / 100 Hz (below 100 Hz nothing reaches the DSP) | 14.1 MHz `130226C8` | V |
| 20 | pass-band edges: `shape << 23 \| normal << 22 \| ((lo + 8000) / 25) << 9 \| hi / 25`; edges = audio Hz from the carrier point; shape 1 = SOFT; normal = 1 in LSB, CW, RTTY (the row's base mode), 0 in USB, CW-R, RTTY-R, AM | USB FIL1/2/3 `20828078 2082986C 2082B060`; CW 1.2 k `2042983C`, CW-R `2002983C`; RTTY 2.4 k `2042D088`, RTTY-R `2002D088`; AM `200118B4 20019078 2002083C` | V; LSB `20C2986C` D |
| 21 | narrow filter (<= 500 Hz): `(centre / 5) << 11 \| shape << 10 \| normal << 9 \| width / 50` | RTTY FIL2 `210DD20A` V; SSB `21096001..0A` V; CW 500 / 250 Hz `2103C20A` / `2103C205` | D for CW (see 8.2) |
| 21 | FM: `(width - 500) / 500 + 10` | 15 / 10 / 7 kHz `21000027 2100001D 21000017` | V |
| 22 | `22 TXmode RXmode 13`; codes LSB 01, USB 00, CW 02, CW-R 03, RTTY 04, RTTY-R 05, AM 0A, FM 0C (FIL1) / 0B (FIL2, FIL3), WFM 0F, DV 10; low byte 19 with DATA mode | `22000013` | V, C |
| 23 | `2300 rr ii`: rr RF gain, ii AGC time-constant index 0..12 = 0.1 0.2 0.3 0.5 0.8 1.2 1.6 2.0 2.5 3.0 4.0 5.0 6.0 s (index sent only with word 00 bit 8) | SSB FAST / MID / SLOW 02 / 07 / 0C; CW MID 03; AM MID 0B; FM 00 | V |
| 23 | CW and RTTY FAST / SLOW 00 / 05, RTTY MID 03, AM FAST / SLOW 09 / 0C | | A (operating manual defaults; AM SLOW is 7 s there, the index for it is not known) |
| 24 | NB: `24 0d ww ll` depth, width, level | `24078080` | V |
| 25 | manual notch `sign << 23 \| (2 - width) << 16 \| abs(v)`, v in 5 Hz = step x (pos - 128) + centre; SSB / RTTY centre 300 step 4, CW centre pitch / 5, AM step 8; pos 0 counts as 1; sign and step inverted on the normal side; sent only while the manual notch is on | pos 0 / 64 / 128 / 255 `258100D0 2501002C 2501012C 25010328` | V, C |
| 27 | `27 00 gg 00` RX total gain, a linear factor in the DSP: 00 = deaf. Stock default rows: HF 4A (P.AMP 37), 25-75 MHz 38 (31), VHF 72 (37), UHF 68 (41) | `27004A00` | C, V |
| 40 | `4007BDEF` | | R |
| 41 | `41000000` (RX audio HPF / LPF, 5 bit each) | | R |
| 42 | `(st+0x398) << 23 \| RTTY: 8 << 18 \| ((mark - 1000) / 5) << 9 \| shift / 5` | `4201C222`, RTTY `4221C222` | V |
| 43 | `43 00 pp 00`, pp = (CW pitch - 300) / 5 | `43003C00` | V |
| 44 | beep: `44 tt 0000`, 00 = off | `44320000` | V |
| 45 | `45800000` (speech) | | R |
| 46 | NR level 0..15; sent only while NR is on | `46000008` | V |
| 50 | `50 bb ss aa`: aa AF gain 0..255; bb / ss beep and side-tone level, 80 up to AF 96, then 65 @128, 41 @160, 2F @192, 2B @224, 28 @255 (interpolated between) | `50808033` | V |
| 51 | `51808064` | | R |
| 52 | second audio output, as word 50 | `52808033` | V |
| 57 | `572B2B00` | | R |
| 58, 59 | TX audio levels: always `58000000 59000000` here | | R |
| 61, 62, 71 | tone squelch / DTCS and others: `61000000 62000000 71000000` | | R |

Sequences:
- **Mode change**: `01841651`, the changed words, `01841650`, then the gate word - the same on every band [D: the
  hold first; V: the release]. Stock at 145 MHz: `01845650 020001A2 21000027 01845651 220C0C13 2300FF00`, 5 ms later
  `01845650` (gate closed first, the hold bit only before words 22 / 23).
- **Retune**: word 01 with bit 0 set, word 13 (and 02 / 27 when the 25 MHz or a gain-band edge is crossed), the
  FPGA tuning word, the gate word again [C, `RX_CONTROL.md`]. Stock at 145 MHz: `01845E51`, LMX2571 writes, FPGA word,
  RF / PA frames, D/A, relay pulse, `01845E50` about 4.7 ms after the hold [V]. At 25 MHz and above every retune takes
  the hold (also inside one 100 Hz step: the sub-CPU reprograms the synthesizer).
- **PLL lock (25 MHz and above, where stock looks at UNLK = P0_4, high = LMX2571 locked)**: after tuning (start, retune,
  mode change, unmute, return from transmit) the hold word stays until `pll_locked()` (plat.c, shared with the transmit
  module) reads locked, at most 300 ms [own bound, as M_TX]. Locked: `..50`, gate word. Not locked: the receiver stays
  HELD - word 01 = gate decision + bit 0 - and says so (`ifdsp on` / `freq` / `mode` / `unmute`: a `HELD: PLL not locked`
  line instead of "AF gate open"; `ifdsp status`: `HELD (PLL not locked)` instead of `on`, and the state of the lock line;
  `ifdsp smeter`: `- HELD: PLL not locked`; API `mif_held()`).
- **Lock supervision** (`m_ifdsp_poll()` in the main loop, and every status poll): UNLK low for 3 ms -> word 01 with
  bit 0, once (stock sends only `..51`); locked again -> the gate word without it, once (stock: only `..50`). One console
  line each. While held the squelch decision is not taken (the DSP reports 0 / 0): it stays as it was. Below 25 MHz the
  line is not looked at [V: stock rule, M_TX].
- **Mute**: `01841651 50000000 52000000`; unmute: words 50 / 52, `01841650`, gate word.
- **Stop**: mute, RSPI3 off, FPGA and DSP in reset, rails given back.

## 5. S-meter and squelch

The DSP only measures. `ifdsp smeter` polls twice and shows the 10-bit level, the meter scale 0..255 (120 = S9,
241 = S9 + 60 dB) and the noise sample. The scale uses the calibration rows of the band (adjust block +0x00, S0 / S9 /
S9+60 raw) from `mtx_cal_get()` (m_tx.c, since 2026-12-07): **this radio's block from the settings EEPROM** (logical
0x3FD00, read once, read only) when it reads plausible, else the stock defaults `mtx_cal_default[]`: HF 61 / 252 /
558, 50M 57 / 249 / 552, VHF 117 / 213 / 519, UHF 111 / 195 / 500; linear between the points as on HF [C: the rows;
A: band edges 25 / 75 / 300 MHz = those of the RX total-gain byte]. Limits of that accessor (review 2026-12-08, not
changed): the plausibility test looks at the transmit rows only, so a block with sound transmit rows and damaged
receive rows is used as it is (a non-monotonic S-meter row gives scale 0, never a fault); one failed EEPROM read
means defaults until the image restarts. Stock calibration levels: S9 = -73 dBm on HF / 50M,
-97 dBm on VHF and UHF with the pre-amplifier (UHF without it: -87 dBm). Shared emulator before this change, HF rows
on every band: 145 MHz -97 dBm raw 222 = "S8", 433 MHz -87 dBm raw 202 = "S7"; with the band's rows 222 -> scale 124
= S9+2, 202 -> scale 123 = S9+1. While the receiver is held (word 01 bit 0) the level is 0 on every band.

Squelch is decided on the CPU and reaches the DSP only as word 01 bit 11 [C]. The stock decision function
(`FUN_20062300`) and its thresholds were not traced: the rule here is this module's own. `ifdsp sql <level> [noise]`:
gate closed while the scale is below `level`, or (AM / FM / WFM / DV) while the noise sample is at or above `noise`.
The decision is taken on every `smeter` / `watch` / `sql`; there is no background task (integration: call
`mif_service()` from the main loop, about every 20 ms).

## 6. Frequency: FPGA tuning word

The FPGA's down-converter is tuned by the SUB-CPU (wires PA8 / PA9 / PA10), not over RSPI3. Word = 30 bit, Hz:
below 25 MHz the dial frequency, from 25 MHz on `f mod 1 MHz + 25 162 000` (stock sub firmware 0x0800247A) [C].
- Open sub-CPU firmware (identity `O705..`): `ifdsp on` / `ifdsp freq` send `FD 14 <Hz, 4 bytes>`; the answer is the
  word, shown as `FPGA tuning word xxxxxxxx`. Version 2.00 and later (asked with `FD 01` before each tuning): `FD 15`
  instead - the same word AND the first local oscillator (LMX2571, started if needed; needed from 25 MHz up), as
  ICOM's firmware does both in its operate mode (test `freq_open2`).
- ICOM's sub-CPU firmware tunes only in its operate mode (`FB A1` + frequency bytes), which also starts the PLL and
  arms the transmit gate. This module does not enter it: the console says `FPGA tuning word NOT sent: ...`, the DSP
  words are sent all the same, test `mifrx` ends WARN.
- `mif_tune_hook` lets another module (PLL / front end) supply the tuning path.

Above 25 MHz the receiver also needs the first local oscillator and the front-end switching; those are other
modules. This module sends only the DSP side for those bands (word 02 bit 2, word 27) and keeps the receiver held
(word 01 bit 0) until the lock detector says that the oscillator is there.

Pre-amplifier: the gain byte of word 27 follows the receive path's `preamp` (and `band`, which switches it off) -
`rf_path.c` calls `mif_set_preamp()`, and `ifdsp on` takes the state of a path that is already up. Stock trace on V/UHF:
`27007200` -> `27003700` (VHF), `27006800` -> `27004100` (UHF). `ifdsp pre <0|1>` still sets the byte alone. The stock
P.AMP 2 bytes of HF / 50 MHz are not implemented: `preamp 2` uses the P.AMP 1 byte.

RF front end (2026-12-08, radio finding: `ifdsp on` alone left the front-end shift registers IC152..IC156 - service
manual p89, loaded by the main CPU over RFSTB / MDAT / MCK with RESL, p85 - at idle, and the receiver heard nothing until
`band` was typed). `ifdsp on <f>` and `ifdsp freq <f>` (API: `mif_start(own_rails = 1)`, `mif_set_freq()`) now select
the band row of f themselves through `rfp_tune()` (rf_path.c): exactly the frames, relay pulses, RXS / VRXS / URXS,
IC131 tuned-filter words and word 27 of `band <MHz>`, but **only when the row changes**; inside the row only the
tuned-filter D/A words follow f (no RF / PA frame, no coil pulse; pre-amplifier, attenuator and `bpf` / `lpf` overrides
stay). A row change switches the pre-amplifier off as `band` does, and word 27 goes with the same retune. The console
says `ifdsp: RF front end: band row N selected|kept for <Hz> (as `band`): <filters>`, or `NOT set (...)` (the receiver
still starts, deaf), or `lent to the transmit module`. A path that `ifdsp on` brought up from idle is given back by
`ifdsp off` (`RF front end back to idle`); a path that `band` brought up stays. Test runs (`own_rails = 0`) and
`mif_restore()` do not touch the front end (m_lftime restores its own saved selection). Rig: test_m_rxtx.py
`ifdsp_band` (0.475 / 1.9 / 3.6 / 7.074 / 14.1 / 28.5 / 50.1 / 145 / 433 MHz: bus events, chains, relays, pins, D/A and
word 27 equal those of `band`). Receive only: `rfp_tune()` goes through the same `rfb_rx_*()` guards as `band`.

## 7. API and console

API: `m_ifdsp.h` (`mif_start`, `mif_stop`, `mif_set_freq / mode / filter / passband / narrow / shape / af / rf / agc /
nb / nr / anf / notch / squelch / route / preamp`, `mif_mute`, `mif_beep`, `mif_service`, `mif_raw`, `mif_words`).
Every setter changes the settings, rebuilds the block and sends the words that changed.

For the module AUDIO (M_AUDIO.md section 9) - while the receiver is on, that module opens no DSP session of its own and
composes no word; it reads and changes the audio settings here, so the block stays what the DSP has:
`mif_audio_get(&af, &route, &closed, &ident)` (the running receiver's AF setting, route, audio mute, program identity),
`mif_set_af()` (= `audio vol`: words 50 / 52 with the stock beep / side-tone bytes for that AF setting), `mif_set_route()`
(= `audio route`: bits 9:8 of word 02), `mif_raw()` (beep word 44, voice words 45) and `mif_audio_gate(closed)` (new =
`audio mute`): bit 11 of word 01 is held closed until released, whatever the squelch decides - `gate_word()` is the one
place that composes word 01, so mode changes, retunes and `mif_service()` keep it closed and keep bit 0 (hold while unlocked) as it is.
`ifdsp smeter` then shows `AF gate closed (audio mute on)`. `mif_start()` clears it. `ifdsp mute` (words 50 / 52 zero, word 01
held) is independent of it and wins.

```
ifdsp on [hz] [mode] [fil]      RF front end on the band row of hz (section 6), FPGA + DSP boot, start-up as section 3
                                (default 7074000 usb 2); holds PWRS until off
ifdsp off | status | words [hz] [mode] [fil]        (words: prints the operate block, touches no hardware)
ifdsp freq <hz> | mode <lsb|usb|cw|cwr|rtty|rttyr|am|fm|wfm|dv> [1-3] | fil <1-3>
ifdsp bw <lo> <hi> | nar <centre> <width> | shape <sharp|soft>
ifdsp af <0-255> | rf <0-255> | agc <off|fast|mid|slow|0-12> | sql <0-255> [noise 0-255]
ifdsp nb <on|off> [0-255] | nr <on|off> [0-15] | anf <on|off> | notch <on|off> [0-255] [wide|mid|nar]
ifdsp spk <1-3> | pre <0|1> | mute | unmute | beep [tone] [ms] | smeter | watch [s] | raw <word>
```
Tests: `run m_ifdsp` = `mifrx` (start, S-meter, squelch gate, stop) and `mifctl` (every mode and filter, every
control, a band walk; identity and status poll still answered). `mifrx` is not part of `run all` (TF_NOAUTO): it
needs a DSP that answers status polls and a path for the FPGA tuning word; without the tuning word it ends WARN,
without a status reply FAIL. `mifctl` is part of `run all`.

Receive guard (`mif_allowed`, the only way a word reaches the wire): word 00 without the transmit / keying bits,
word 02 only with the boot-select field at `A0`, word 22 only with TX mode = RX mode, word 40 only `4007BDEF`,
words 58 / 59 only zero, no other opcode than those of section 4 plus 12 / 30 / 31 / E0.

Transmit (M_TX.md 14): `tx on` takes the running receiver over (`mif_lend`: gate closed, session kept, no boot) and
`tx off` / every automatic off gives it back (`mif_return`: the whole block again through the guard, tuning word, at
25 MHz and above the wait for lock, gate decision as before - or HELD, said in the `tx: back in receive` line). In
between every call of this module answers `MIF_E_BUSY` and the lock supervision rests (the transmit module has its own).

A test of group `dsp` run while the receiver is on resets FPGA and DSP; the next `ifdsp` command says
`the receiver was lost`, releases the rails and sends nothing. Tests of group `m_ifdsp` take a console receiver over
and leave it off.

## 8. Open questions and unknowns

1. Stock's computation of the pass-band edges (filter width + twin PBT + IF shift -> word 20 / 21; struct at
   0x203E213C) was not found. `ifdsp bw` / `nar` take the edges directly; PBT has to be turned into edges by the caller.
2. CW narrow: the builder sets bit 9 (`2103C20A`); the one live sample in `dsp_mock.md` is `2103C001` (width 50 Hz,
   bit 9 clear, side band of the sample not recorded). The code was followed.
3. Word 01 bits 14 / 15 / 13 / 10 / 5 / 3 / 1: kept or set by other stock functions. Bit 14 (0x4000): stock sets it from
   the first band change on (`01845E50` where this module sends `01841E50`); meaning unknown, NOT sent here - the
   shared emulator receives on HF, 145 and 433 MHz without it, and the rigs / the stock boot trace have the word without
   it. Bit 0 was read as "1 whenever the receiver is tuned to V/UHF" until 2026-12-06 (an emulator note older than its
   PLL lock model): wrong - it is the receiver hold (section 4), and with it permanently set V/UHF was deaf (shared
   emulator, 145 and 433 MHz FM: `ifdsp raw 0x01841e50` S-meter raw 0 -> 222 with audio, `0x01841e51` back to 0).
   The 300 ms bound of the lock wait and the form of the held word (gate decision + bit 0) are this module's own.
4. Word 00 bit 7, word 02 bit 12 (`st+0x6E`), words 40, 41, 45, 51, 57, 61, 62, 71, 12, 30, 31: replicated values.
5. Stock squelch thresholds and hysteresis; which frequency uses which S-meter row (band edges assumed); the
   radio's own calibration rows (EEPROM) are not used, only the stock defaults.
6. AGC index of AM SLOW; RTTY / CW values come from the operating manual, not from the wire.
7. WFM and DV: only the mode code and the word 02 class are from the code; DV filter widths are FM's (not traced),
   and DV audio comes from the other DSP.
8. RIT, sub-100 Hz steps, RTTY mark / shift other than 2125 / 170, CW pitch other than 600 Hz: the formulas are in the
   code, there is no console command for them.

## 9. Verification status

Emulation only. `emu/diag/test_m_ifdsp.py` runs the firmware in the Unicorn rig with the QEMU-like DSP board of
`dsprig.py` and three models written for this suite: a receiver model that answers status polls from the words it
was sent (a MODEL: S-meter law 253 + 5.08 x (dBm + 73) from `dsp_mock.md` 8), and a behavioural model of the open
sub-CPU firmware's FD 14. Checked there: the start-up word for word against the stock trace, every mode / filter /
control word against the values of section 4, sequences, guard, fault paths, rails off afterwards. The receiver
model reports level 0 / noise 0 while bit 0 of the last word 01 is set (every band) and its V/UHF path gains are FITTED
to the shared emulator's readings (-97 dBm -> 222 at 145 MHz, -87 dBm -> 202 at 433 MHz); UNLK follows a flag of the
sub-CPU model (FD 15 sets it; FD 14 and ICOM's sub firmware in mode 2 do not). Tests `freq` (hold kept without lock,
supervision), `freq_open2` (lock -> release, V/UHF levels), `freq_stocksub`, and `icom_vhf_unlocked` in test_m_rxtx.py.
Not verified: ICOM's DSP program actually demodulating with these words (shared QEMU emulator, live), audio at the
speaker, anything on a real radio.
