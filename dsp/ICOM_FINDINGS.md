# What ICOM's IF-DSP program 3.06 does with the command words (read from its code)

Status: complete (night of 2026-12-07). Sections are in question order; 0 and 0b are the common
ground (dispatcher, word storage, sample frame). The three lists (resolved / still open / corrections)
are at the end.

Everything here is tagged **[I]**: read in a local disassembly listing of ICOM image 3.06, `r1_306.lst` (local RE notes, not published)
(addresses = short-word addresses without the `sw:00` prefix) and in the initialised data blocks of the
same image (extracted blocks `r1blocks/*_INIT_L32_<addr>.bin`, local RE notes, not published; little-endian 32-bit words;
"DM b2816" = data address 0xB2816). Nothing was run; nothing was measured on a radio. Confidence per item:
**sure** (the instructions were read and are unambiguous), **likely** (read, but a part of the path was not
followed to its end), **not found**.

The listing and the extracted data blocks are local reverse-engineering material and are not part of this
repository; only the facts read from them (addresses, register values, table values, timings) are given here.

Notation: a bit field is written `p:l` (a field of `l` bits starting at bit `p`; "extract" / "deposit"
as with the SHARC FEXT / FDEP operations). In the compiled code M5 = 0, M6 = 1, M7 = -1 are constant
modify registers, and a call passes its arguments in R4, R8, R12 and returns the result in R0 / F0.

## 0. The dispatcher, the handler table and where the words are kept (corrects our documents)

- **Handler table: DM 0xB2AFA + opcode** (256 entries), not 0xB2C02. `125c41`: the opcode (word bits 31..24)
  indexes the table at 0xB2AFA and the code jumps indirectly to the address found there. **sure**
- The last accepted word of each opcode is kept in a **packed** block at DM 0xB2C02 (NOT indexed by the
  opcode), the value before it in a second block 0x14A lower (0xB2AB8...):

  | word | DM | word | DM | word | DM | word | DM |
  |---|---|---|---|---|---|---|---|
  | 00 | b2c02 | 20 | b2c0a | 40 | b2c13 | 50 | b2c1e |
  | 01 | b2c03 | 21 | b2c0b | 41 | b2c14 | 51 | b2c1f |
  | 02 | b2c04 | 22 | b2c0c | 42 | b2c15 | 52 | b2c20 |
  | 10 | b2c05 / b2c06 | 23 | b2c0d | 43 | b2c16 | 57 | b2c21 |
  | 11 | b2c07 | 24 | b2c0e | 44 | b2c17 | 58 | b2c22 |
  | 12 | b2c08 | 25 | b2c0f | 45 / 48 | b2c18 | 59 | b2c23 |
  | 13 | b2c09 | 27 | b2c10 | 46 | b2c19 | 61 | b2c24 |
  | | | 30 | b2c11 | 47 | b2c1a | 62 | b2c25 |
  | | | 31 | b2c12 | | | 6B | b2c26 |
  | | | | | | | 70 | b2c27 |
  | | | | | | | 71 | b2c28 |
  | | | | | | | E0 | b2c2a |

  (from the handlers `125b2a`..`125c2c`, `12636d`..`1270d4` and the default block `12606a`). The status
  words to the CPU follow at b2c2b..b2c3c (section 10). **sure**
- Handlers (table dump): 00 `12636d`, 01 `125c2c`, 02 `126415`, 10 `125bfd`, 11 `125bcf`, 12 `12645e`,
  13 `125bc0`, 20 `126474`, 21 `1264b9`, 22 `126502`, 23 `126c8a`, 24 `126ca0`, 25 `126cb6`, 27 `125bb1`,
  30 `126cd6`, 31 `126cec`, 40 `126d29`, 41 `125ba2`, 42 `126d54`, 43 `125b93`, 44 `126dd7`, 45 and 48
  `126fa6`, 46 `126fff`, 47 `125b84`, 50 `125b75`, 51 `125b66`, 52 `125b57`, 57 `127025`, 58 `125b48`,
  59 `125b39`, 61 `12703b`, 62 `127090`, 6B `1270a6`, 70 `125b2a`, 71 `1270d4`, 80 `125b1e`, E0 `1259fd`.
  **Every other opcode (218 entries) points to `125c3b`, which only returns.** **sure**
- Words whose handler only stores the word (the value is used elsewhere, by the signal path): 01, 13, 27,
  41, 43, 47, 50, 51, 52, 58, 59, 70.
- Defaults at start (`12606a`): 01 = `01000000`, 02 = `02000000`, 22 = `22FFFFFF` (so the first real word
  22 always counts as a change of both modes), 30 = `30000500`, 31 = `3100CB33`, 40 = `40005555`,
  20 and 21 = FFFFFFFF ("none"), all others `oo000000`. `125ebd` then pushes these defaults through the
  normal command queue, so every handler runs once with its default.
- The command queue (`125e17`, queue object at 0xB2BFA, get `12a9bf`, empty test `12aa0b`): words are
  taken one by one and dispatched, **except opcodes 20, 21 and 25**: these are only remembered
  (20 and 21 in ONE slot b2ca7, 25 in b2ca9) and dispatched after the queue has run empty, each only if
  it differs from the one dispatched before (b2ca8 / b2caa). `125e3c` compares the
  opcode with 0x21: opcode 0x20 -> word stored in b2ca7 (`125ead`); 0x21 -> the same slot; 0x25 ->
  stored in b2ca9 (`125e4c`). **sure**

## 0b. The sample frame: which SPORT word goes where (needed by 11, 12 and 3)

- SPORT set-up `12d6fb`..`12d76a` (register values): SPCTL0 (0xc00) = 0x4189f0 (receive), SPCTL1 and
  SPCTL2 = 0x24189f0 (transmit), SPCTL3..5 receive, SPCTL6, 7 transmit; chain pointers CPSP0A (0xc43) =
  0x386f5, CPSP1A (0xc4b) = 0x386f9, CPSP2A (0x443) = 0x386fd, CPSP2B (0x447) = 0x38701, 3A = 0x38705,
  3B = 0x38709, 4A (0x843) = 0x3870d, 4B (0x847) = 0x38711, 5A = 0x38715, 5B = 0x38719,
  6A (0x4843) = 0x3871d, 6B (0x4847) = 0x38721, 7A = 0x38725, 7B = 0x38729 (register addresses
  [D HWR register list: CPSP2A 0x443, CPSP2B 0x447, CPSP4A 0x843, CPSP4B 0x847, CPSP6A 0x4843, CPSP6B
  0x4847]). TCBs at DM b86f2.. (dump): each `{next, count 8, modify 1, buffer}`; buffers of **8 words =
  4 frames x 2 slots**: 0A b87aa, 1A b87ea, 2A b87fa, 2B b8802, 3A b87ba, 3B b87c2, 4A b87ca, 4B b87d2,
  5A b87da, 5B b87e2, 6A b880a, 6B b8812, 7A b881a, 7B b8822. **sure**
- So ICOM's program works in **blocks of 4 frames** (one DMA interrupt per 4 frames; every "per sample"
  loop in the signal path runs 4 times). Block routine `1256f9`: copies the 7 receive buffers to
  b872a.. and the staged transmit buffers b876a.. to the DMA buffers (`12576a`, `125783`). **sure**
- Input conversion (`1257ab`..`12580f`): word AND 0xFFFFFF00, float, x 2^-31 (constant 0x30000000):

  | stream (net) | slot 0 -> | slot 1 -> |
  |---|---|---|
  | SPORT4A DFR_RXIF | b2940[4] | b2944[4] |
  | SPORT4B DFR_WFM | b2950[4]; **low byte / 255 -> b2948[4]** (`1257df`: bits 7..0, x 1/255) | not read |
  | SPORT3B DAR_MIC1 (IC251) | not read | b2959[4] |
  | SPORT0A DAR_MIC2 (IC301) | b2961[4] | b295d[4] |
  | SPORT5A DDR_DVO | b294c[4] | b2969[4] |
  | SPORT5B DCR_PLAY | b2955[4] | b2965[4] |
  | SPORT3A DFR_SCIF | read as raw words by the scope routine `12c055` (from buffer b873a) | |

- **The low byte of DFR_RXIF slot 0 is a side channel from the FPGA** (`125820`..`12584f`): bits 7..4 =
  nibble index, bits 3..0 = nibble; index 0..5 deposit the nibble at bit `20 - 4 x index` of DM b29b5
  (a 24-bit number, index 0 = top nibble); any index >= 6 latches `b2954 = float(b29b5) x 2^-24`. b2954
  is used as the signal LEVEL in WFM (section 3). **sure** for the mechanism; what the FPGA puts there
  is not in this code.
- **The low byte of DFR_WFM slot 0 = 0xFF is the ADC-overload indication** (`1272db`: `b2948 > 0.999`
  and not hold (word 01 bit 0) and not in the 24-block start mute -> b2d2a = 1; every 6 blocks bit 31
  of the class-1 status word b2c2e is set from it, `127314`). **sure** (section 10.2)
- Output conversion (`125973`..`1259ea`): float x 0.99 x 2^31 (constant 0x4efd70a4), truncate, AND 0xFFFFFF00:

  | stream (net) | slot 0 <- | slot 1 <- |
  |---|---|---|
  | SPORT2B DAX_DET1 (IC251, speaker) | b296d | **0** (`1259a8`) |
  | SPORT1A DAX_DET2 (IC301: USB / BT) | b2975 | b2971 |
  | SPORT2A DFX_TXIF | b2991 | b2995 |
  | SPORT6A DCX_LAN | b2981 | b297d |
  | SPORT6B DCX_FMT | b2989 | b2985 **as a raw integer word, not scaled** (`1259c2`) |
  | SPORT7A DDX_DVI | b298d | b299d |
  | SPORT7B DCX_REC | b2979 | b2999 |

  A +/-0.999 clipper (`12567f`) runs on b2971, b2975, b2979, b297d, b2981, b2989, b2999 (`1258f8`..
  `125937`), not on the speaker, the TX IF or the DV stream. **sure**
- **PSVS (FLAG0, input)**: `125852` tests FLAG0 (bit 0 of FLAGS): high -> the normal output conversion; low ->
  all output words are written as zero, `12d7c3`, `12f860`, `1274af` are called once and b29ad = 0 (the
  block loop then skips the input conversion, `125791`). So PSVS low = "power save / stand-by" requested
  by the CPU. **likely** (the called routines were not read).
- Order inside one block (`1258c3`..`12593e`): overload test `1272db`; receive chain `12ae93`; microphone
  chain `128f0b`; transmit chain `12eb51`; output mixer `1294db`; scope `12c055`; clippers; **then** the
  command / status work `126f28` (queue, handlers, status reply, `126306`). **sure**

## 1. Word 22: which byte is which

**Bits 15..8 = RECEIVE mode, bits 23..16 = TRANSMIT mode.** **sure** (DM b8cfe, which bits 23..16
select, is called by the transmit chain at `12ebcd`, section 11.3).

- `126502` (handler) compares bits 15..8 of the new word with those of the stored word; if different,
  `126546` re-initialises (`12b283`, `12b2ab`), then jumps through a 25-entry table at DM b2cb2,
  indexed by bits 15..8 (codes >= 0x19 take the default), = the receive set-ups (below).
- Then (`12651c`) bits 23..16 are compared with the old bits 23..16; if different, a jump through a
  17-entry table at DM b2ccb (codes >= 0x11 take the default) that only stores a routine address in
  DM b8cfe: 00 / 01 -> `12f270`; 02 / 03 -> `12eda2`; 04 / 05 -> `12ef7f`; 0A -> `12ecc2`;
  0B / 0C / 0D / 10 -> `12ee75`; 06..09, 0E, 0F and >= 11 -> `12f270`.
- **Bits 7..0 (`13` in firmware-main's word) are not read by the handler but ARE used elsewhere, all on
  the transmit / side-tone side**: **bits 5..4 = CW rise-time index** (`12a538`: field 4:2 ->
  table DM b450c = 0.0625, 0.03125, 0.020833, 0.015625 per 8 kHz tone sample = 2 / 4 / 6 / 8 ms; the
  same field in the CW modulator, `12edcf`); **bits 3..2 and 1..0** are read at `12f1dd` / `12f1e0`
  (transmit audio filter; `dsp_mock.md` 9: SSB TX low cut / high cut) and at `12e4fb`, where a change
  mutes the transmitter for 490 blocks; bits 7..6 are not read. So `13` = rise time 4 ms + TX filter 3.
  Receive does not depend on byte 0. **sure** for the fields, names from `dsp_mock.md`.

Receive set-ups (table DM b2cb2; each stores the demodulator routine in DM b490c, a "class" in b2836 and
b2af8, a constant in b2af7, and bits 27..26 of the class-1 status word b2c2e):

| RX code | entry | demodulator b490c | b2836 | b2af7 | status bits 27..26 | other |
|---|---|---|---|---|---|---|
| 00, 01 | `126683`, `1266c3` | `12bedc` (SSB) | 0 | 5000 | 00 | hang count b283a = 0x1E0 |
| 02, 03 | `126703`, `126746` | `12bedc` | 0 | 5000 | 00 | b283a = 0 |
| 04, 05 | `126789`, `1267d3` | `12bedc` | 0 | 5000 | 01 | calls `12e1d6`; audio hook b8a23 = `12e2b1` (others `12e1ce`) |
| 0A | `12681d` | `12b2bb` (AM) | 1 | 8100 | 10 | |
| 0B, 0C | `12686e`, `1268bf` | `12ba10` (FM) | 0 | 4000 | 10 | b2af8 = 0 |
| 0F | `126910` | **not changed** | 0 | 15000 | 11 | b2af8 = 0; see section 3 |
| 10 | `12694e` | `12ba10` (FM) | 0 | 4000 | 10 | b4910 = 1, b4c5a = 1.5586, b4c6f = 0x348 or 0 by word 01 bit 3 |
| 11, 12, 13 | `1269b3`.. | `12b560` (+ `12b4aa`) | 1 | 8100 | 10 | a second AM-class demodulator |
| 14..18 | `126abe`.. | `12ba10` (FM) | 0 | 4000 | 10 | b4910 = 1, b4c5a = 17.35 / 16.85 / 11.24 / 11.24 / 11.24 |
| 06..09, 0D, 0E, >= 19 | `126593` | `12bedc` (SSB) | 0 | 5000 | 00 | the default = the USB set-up |

So for ICOM **0D is not FM on receive** (it falls into the SSB default; on transmit 0D is FM), and codes
11..18 exist (not sent by firmware-main; this code base is shared with other ICOM receivers).

## 2. Words 20 and 21

**"The one sent last wins" is right, twice over.** **sure**

1. Queue level: 20 and 21 share one pending slot, only the last one of a burst is dispatched (section 0).
2. Handler level: handler 20 ends by writing -1 to b2c0b (`1264b0`: the stored word 21 becomes
   FFFFFFFF), handler 21 by writing -1 to b2c0a (`1264f6`). Both design routines write the SAME
   coefficient block (b2dfc, descriptor b2df8, filter object b2dee, `128aa4`), which the receive chain
   runs as one IIR cascade (`1286ed`: `128877` per sample, input x 0.1, output x 10; the FM-class
   demodulator `12ba10` uses `124738` instead).
3. A word equal to the stored one does nothing (`126477`, `1264bc`).

There is **no other pass-band word**: the handler table (section 0) has nothing for twin PBT or IF
shift; only 11 (BFO), 20, 21 and 25 (notch) shape the receive pass band. PBT / IF shift therefore reach
the DSP only as changed edges, folded in by the main CPU (as `dsp_mock.md` 10.1 observed). **sure**

### Word 20 (`126474` -> `127e84`, then `128645`)  **sure** for the fields

- **A = bits 17..9, B = bits 8..0** (`127eb8`: field 9:9; `127ebe`: field 0:9).
  `128657..128661` uses `0x140 - A` and `B` as the two edge distances, so **lo = 25 x (A - 320) Hz,
  hi = 25 x B Hz** (from the carrier point): CONTRACT.md 4.7 has it right (the 10-bit / 8-bit split of
  `dsp_mock.md` 10.1 is not what the code does).
- Width `25 x (B - A + 320)` Hz goes to b3d96 (`127ec1..127ede`).
- The filter is DESIGNED from the two edges by polynomials (no list of fixed filters): width <= 3600 Hz
  -> `128059` (6 sections), wider -> `127ef8` (4 + 4 sections; the AM widths).
- **Bit 23** selects another design routine (`127ee8`: branch to `128178` when set) = the other
  shape. Which of the two is "sharp" is not visible in the code (`dsp_mock.md`: bit 23 = SOFT).
- **Bit 22** is a sign (`128067`, `1280bb`: factor -1.0 when set, +1.0 when clear) on the odd coefficients:
  the mirrored (lower-side) pass band.
- If bit 22 or bit 23 differs from the previous word 20 (or there was none) the filter state is
  cleared (`126487..1264a0`: argument 1 -> `12879b`).
- `128645`: the audio low-pass limit b3d97 becomes
  `max(4000, 100 + max(500, 25 x max(min(B, 320), 320 - A)))` Hz.

### Word 21 (`1264b9` -> `128313`)  **sure** for the fields

- **W = bits 5..0** (`128341`), **C = bits 23..11, signed 13 bits** (`12834d`: field 11:13, sign-extended),
  **bit 10** and **bit 9** flags.
- Width in Hz (b3d96; `128611..128624`, `128353..12835f`): W <= 10: `50 x W`; 11..39:
  `500 x (W - 10) + 500` (= CONTRACT.md 4.7's FM formula); >= 40: `5000 x (W - 39) + 15000`.
- **W <= 10 (narrow form)**: a band-pass of 50..500 Hz centred at **5 x C Hz**, 8 or 12 sections,
  designed from polynomial tables in three centre ranges: C <= 230 (`1284a5`), 231..350 (`12843d`),
  > 350 (`12837b`). **Bit 9** = sign of the odd coefficients (`1284ce`; mirrored / lower side; set in
  firmware-main's RTTY word `210DD20A`). **Bit 10** (only looked at when C <= 230) selects a second
  table set and shifts C by -10 (`1284a8..1284bc`): an alternative shape in the CW range. A change of
  bit 9 or bit 10 clears the filter state (`1264d2..1264e3`).
- **W > 10 (FM form)**: C and the flags are ignored; only three filters exist (`128559..128609`):
  W <= 23 -> set 2, 24..29 -> set 1, >= 30 -> set 0 (firmware-main's 0x17 / 0x1D / 0x27 = 7 / 10 /
  15 kHz), 6 sections copied from DM b3cd8 + 0x18 x set, plus the FM parameters b4c4f / b4c57 / b4c59.
- After word 21 the audio low-pass limit is fixed at 4000 Hz (`1264f4`).

**SSB with word 21** (`21096001`..`2109600A`): the handler does not look at the mode. It is the same
narrow band-pass as CW narrow: 50..500 Hz wide, centred at 5 x 300 = 1500 Hz, from the middle table
range. So CONTRACT.md's treatment ("like CW narrow: centre / width") is what ICOM does.

## 3. WFM (0F) and DV (10)

- **WFM uses the second stream, DFR_WFM (SPORT4 B) slot 0, and it arrives already demodulated.** Receive
  chain `12b090`: when word 22 bits 15..8 = 0x0F it branches to `12b228`, which calls `12bdd9` with
  input b2950 and output b4896: per sample three cascaded filters (`128877` with states b4b42, b4b4c, b4b38; coefficient
  sets b4c18, b4c3c, b4c04), x 2, into the normal demodulated-audio buffer b4896; then the common audio
  tail (`12acaf`, `129c8d`, ...). The RX IF samples (b2940 / b2944) are not demodulated in this mode and
  the AGC / NB / notch stages (`12490e`..`127c4d`) are skipped. So the FPGA (or what feeds DFR_WFM) is the
  FM demodulator; the DSP only filters. **sure**
- WFM S-meter: from the FPGA's level number b2954 (side channel of 0b), not from the IF samples:
  `12be01`: `(b2954 + 1e-7) x float(word 27 bits 15..8) x b283c`, `124412` (log), x 103.68 + 363.575, max 0
  -> `1249fa` (the 10-bit field of the status word; minus 10 when word 00 bit 7 is set). And b2954 x
  0.4467 feeds the attenuator loop `124f34` (`12b235`..`12b248`). **sure** (see section 6: word 27
  byte 1 enters here as a plain multiplier, the byte value itself.)
- The mode entry `126910` sets status bits 27..26 = 11, b2af7 = 15000 (audio low-pass 15 kHz + 300),
  b2af8 = 0. **sure**
- **DV (10)**: the IF stream DFR_RXIF, FM demodulator `12ba10` with b4910 = 1. The discriminator output
  goes to the DV DSP on DDX_DVI (both slots, x -0.7854, `12bc3d`); the receiver audio is then taken from
  **DDR_DVO slot 0** (b294c) x b4c5a = 1.5586 (`12bc68`..`12bd07`), after a start mute b4c6f = 0x348
  blocks when word 01 bit 3 was 0 at the mode change (`126988`..`1269ad`). Codes 14..18 are the same
  with gains 17.35 / 16.85 / 11.24. On transmit, DDR_DVO slot 1 (b2969) is read by the FM modulator
  (`12ef42`). **sure** for the streams; the DV DSP's part is outside this program.

## 4. Words 50 / 51 / 52 (levels), word 44 (beep), the tone sources and the output mixer

Frame structure first (needed for every time constant below): `1256c5` runs once per block of **4 samples**
and calls, in this order, the receive chain `12ae93`, the transmit audio `128f0b`, the transmit chain
`12eb51` and the tone / output mixer `1294db`. The mixer is called unconditionally (no test of hold or of
any gate in front of it). sure.

### 4.1 Tone sources (`12a663` -> `12a50b`), generated at 8 kHz and interpolated by 6

`12a663` produces a new tone sample on 2 of every 3 blocks (counter b451c, `12a6c7`) =
2 samples per 12 output samples, and four interpolation filters (`12880b`, objects b44e0, b44f4, b44fe,
b44ea) expand them to four 4-sample vectors. The phase steps are frequency x 1.25e-4 (0x3903126f = 1 /
8000), which fits 8 kHz against a 48 kHz output rate. likely (rate inferred from these two numbers).

| source vector | made from | amplitude before the level byte |
|---|---|---|
| +0 "beep" | oscillator object b4510 (word 44), `12a595`: `12fb73`, then x 2.1 (0x40066666) | 2.1 |
| +4 | buffer b2955 through filter b44ea (`12a72a`); producer of b2955 not followed | - |
| +8 "side tone" | oscillator b44d5 at the word-43 pitch x key envelope b4518 x 6.0 (`12a588`..`12a58f`: oscillator x b4518 x 6.0, constant 0x40c00000) | 6.0 |
| +0xc "voice" | `12ca14` (integer sample from the play stream of words 45 / 48) x 3.338e-4 (0x39aefdf4) | - |

Key envelope (`12a53b`..`12a572`): **bit 21 of word 00 is the CW key**: 1 -> b4518 += step (limit 1.0),
0 -> b4518 -= step (limit 0); the step is the table entry DM b450c + (word 22 bits 5..4) = 0.0625, 0.03125, 0.020833,
0.015625 per 8 kHz sample = **rise time 2 / 4 / 6 / 8 ms**. So byte 0 of word 22 (firmware-main's `13`)
is used: bits 5..4 = CW rise-time index (`13` -> 1 -> 4 ms). The same field is read by the CW transmit
modulator (`12edcf`); bits 3..2 and 1..0 of word 22 are read at `12f1dd` / `12f1e0` (transmit side, not
followed here: section 11.4). Bit 25 of the status word b2c2c mirrors the key envelope (`12a560`..`12a57b`). sure.

### 4.2 Word 44 (beep), handler `126dd7`

- bits 23..16 `tt`: frequency = tt x 10 Hz (`126dea`..`126dfb`: converted to float, x 10.0, x 1.25e-4), written as
  the phase step of object b4510 by `12fafe`. tt = 0 (step < 1e-6) starts the fade-out: envelope step +0.1
  per 8 kHz sample = 1.25 ms (`12fb0f`: 0.1 into object field 5); a non-zero tt sets the envelope to full at
  once (`12fb1f`: -1.0; the envelope runs -1..0 and multiplies the sine, `12fc00`).
- bits 15..8: 0 -> increment 0 = continuous tone; **non-zero -> increment 0.0625** (`126ddc`..`126de8`), stored in
  the object's field 2 = increment of a timer that starts at -1.0 (`12fb0b` / `12fb0d`); when the timer
  passes 0 the fade-out starts by itself (`12fb7e`..`12fb8e`). 16 generator samples = **2 ms: a click**,
  not a beep. firmware-main sends this byte as 00 (continuous, ended by `44000000`). sure.
- bits 7..0: not read.

### 4.3 Level bytes of words 50 / 51 / 52: LEVELS, linear, byte / 255 (not attenuations)

`12a7cb` builds five tone-mix vectors with `12a49a`, which computes
`out = (p0 x beep + p1 x src4 + p2 x side tone + p3 x voice) / 255` (`12a4c2`: 0x3b808081 = 1 / 255;
`12a4db`..`12a4f6`). Parameters (`12a7f0`..`12a8cd`):

| vector | used by output | p0 (beep) | p1 | p2 (side tone) | p3 (voice) |
|---|---|---|---|---|---|
| 0 | speaker mixer | word 50 bits 23..16 | 255 | trunc(0.7 x word 50 bits 15..8) | word 45 bits 7..0 |
| 1 | word-51 mixer | word 51 bits 23..16 | 255 | trunc(0.7 x word 51 bits 15..8) | word 45 bits 7..0 x (word 01 bit 18) |
| 2 | word-52 mixer | word 52 bits 23..16 | 255 | trunc(0.7 x word 52 bits 15..8) | word 45 bits 7..0 x (word 01 bit 23) |
| 3 | mixer 3 | 0 | 0 | 255 x (word 00 bit 23, transmit) | word 45 bits 7..0 x (word 01 bit 16) |
| 4 | (to the transmit side, not followed) | 0 | 0 | as 3 | word 45 bits 7..0 x (word 01 bit 18) |

(0.7 = 0x3f333333 at `12a805`.) So **bytes 2 and 1 of words 50, 51 AND 52 are beep and side-tone levels
of three separate outputs**; 0 = silent, 255 = full. sure.

### 4.4 The output mixers (`12922c`, six objects of 0x1C words, core `1290c4`)

Per object: gate with ramp (`128ff9`: on: +1 / 120 per block = **10 ms rise**; off: -1 / 60 per block =
5 ms fall, the ramp variable runs on to -0.5, output 0 while <= 0), then `+ sw x tone vector`
(`12911d`..`12912c`), then a fixed factor (field 8), then the level law, then (speaker only) a limiter.

| object | gate = word 01 bit | tone switch = word 01 bit | level byte | law | fixed factor | output slot |
|---|---|---|---|---|---|---|
| 0 b3f30 speaker | **11** | **12** | word 50 bits 7..0 | B | 3.0 when word 02 bits 9..8 = 1, else 4.11 (`129291`..`12929f`) | b296d -> frame offset 0x18 |
| 1 b3f4c | **14** (bit 13 selects the other input vector) | **15** | word 51 bits 7..0 | A | 0.2264 | b2971 -> offset 0x01 |
| 2 b3f68 | **21** | **22** | word 52 bits 7..0 | B | 4.11 | b2975 -> offset 0x00 |
| 3 b3f84 | **9** | always on | none | - (filter b3f90) | 1.0 | b2979 -> offset 0x38 |
| 4 b3fa0 | **6** | off | none | - | 1.0 | b297d -> offset 0x21 |
| 5 b3fbc | **6** | **17** | none | - (filter b3fc8, coefficients chosen by word 71) | 1.0 | b2981 -> offset 0x20 |

(flags written at `1292a2`..`1293c5`, constants at `1293f7`..`1294d1`.) "Frame offset" = position in the
8 x 8-word transmit frame filled at `125973`..`1259ea` (step 2 per sample, so +0 / +1 are the two slots of
one line): 0x00 / 0x01, 0x10 / 0x11 (b2991 / b2995), 0x18 (speaker) / 0x19 (written 0), 0x20 / 0x21,
0x28 / 0x29 (0x29 is copied as a raw integer, not scaled), 0x30 / 0x31, 0x38 / 0x39; every float is
multiplied by 0x4efd70a4 = 2.126e9 (0.99 x 2^31). Which SPORT line each 8-word group is: section 0b (read there from the DMA set-up, and it
confirms this reading): the groups are the transmit lines in order 1A, 1B, 2A, 2B, 6A, 6B, 7A, 7B
(group 0x18 slot 0 = DAX_DET1 left = speaker fits; group 0x10 = the I / Q pair of DFX_TXIF; 0x29 raw =
scope data on DCX_FMT). If so: **word 52 -> DAX_DET2 slot 0 and word 51 -> DAX_DET2 slot 1 (codec IC301),
mixer 3 -> DCX_REC slot 0, mixers 5 / 4 -> DCX_LAN slots 0 / 1.** sure together with section 0b.

Law B (words 50 and 52 byte 0), `12fd3f`, v = 0..255, x = v / 255:

    v <= 1            : 0
    2 <= v <= 187     : g = 0.03 x + 1.8 x^3     (0x38f6b949 = 0.03 / 255, 0x3be74db5 = 1.8 / 255; min(x, ...) never bites below 187)
    v > 187           : g = 0.7319 + (v - 187) x 5 / 255     (0x3f3b5ba3, 0x3ca0a0a1)   -> 2.065 at 255

Law A (word 51 byte 0), `12fc91`: `g = 10^(0.02 v - 2)` for v < 100, `10^(0.01 v - 1)` for v >= 100
(0x3ca3d70a, 2.0; 0x3c23d70a, 1.0; `130b6b` with base 10.0): 0 -> 0.01 (-40 dB, **never 0**), 100 -> 1.0,
255 -> 35.5; 0.4 dB per step below 100, 0.2 dB above. Both laws are smoothed per sample by `12fa2d`
(`g += 0.01 x (target - g)`, coefficients 0.99 / 0.01). sure.

Speaker limiter (`129067`, only object 0): clip at +/- 0.9615 (0x3f7624dd), or +/- 0.7026 (0x3f33dd98)
when word 02 bits 9..8 = 1 (`129078`..`129086`: an "== 1" test), then `1245b6` and `12567f`
(a second hard limit at +/- 0.9990). This is why the measured AF law of `dsp_mock.md` 8.2 flattens above AF
160: the measured points 16..160 are 1.47 x law B to within 1 %, the points 192 / 224 / 255 sit on the limiter.

Consequences for the beep (answers the "level or attenuation" question and decision 7 of CONTRACT.md):
- beep in the speaker = `2.1 x sin x (word 50 byte 2 / 255) x (word 01 bit 12) x factor x lawB(AF byte)`,
  limited. **The beep is scaled by the AF byte** (it is added before the law) - that is why firmware-main
  lowers byte 2 as AF rises - and it needs **bit 12 of word 01**, not bit 11. It does not depend on the
  gate bit 11 and not on hold (the mixer runs unconditionally, hold acts on the receiver input, section 7).
  With AF byte <= 1 there is no beep.

## 5. Word 43 (CW pitch)

**Field: bits 14..8 (7 bits); pitch = 300 Hz + 5 Hz x field.** `12a60c`: field 8:7 of b2c16, converted to float,
x 5.0 (0x40a00000), + 300.0 (0x43960000), x 1.25e-4 -> phase step of the side-tone oscillator
b44d5 (`12fb2a`). `43003C00` = 600 Hz. Bits 23..16 and 7..0 are never read (the only readers of b2c16 are
`1255de`, `1255ff`, `12a528`, `12a60c`). The `pitch / 10 in bits 23..16` reading of `dsp_mock.md` 138 is
wrong; `M_IFDSP.md` 83 is right. sure.

Used for two things:
1. the **side-tone oscillator** (above; keyed by word 00 bit 21, level = byte 1 of words 50 / 51 / 52);
2. the reference of a **frequency measurement** `125445` (called in the receive chain at `12b177`, active
   only when **word 01 bit 1** = 1, `1254b0`): RX mode 02 -> b28f3 = pitch, sign +1, limit 511 (`1255ff`);
   mode 03 -> pitch, sign -1 (`1255de`); other modes -> 0, limit 8191 (`1254cc`). Its result goes to the
   class-7 status word b2c34 (bits 13..0 value, bit 15 flag, change counter b2c33; `12558f`..`1255ab`).
   This looks like CW auto tune; firmware-main does not set bit 1.

**Not used for the receive BFO**: the beat note comes only from word 11 (`125bcf`: 13-bit signed x 1 / 48000
-> b490d). sure (no other reader of b2c16).

## 6. Word 27 (RX total gain)

Only **bits 15..8** are read (`127c74`, `127dad`, `12be39`, `125176`: all extract field 8:8). The byte
g is a **linear factor of the gain stage inside the AGC loop**; there is no "unity" value:

- `127c4d` (SSB / CW / AM chain, called at `12b146` after the filter): `b2de2 = g x 312.243` (0x439c1f20)
  and `b2de3 = g x 3122.43` (0x454326e8) (`127c7e`..`127c93`). Stage 1: samples x b2dcf, where the target
  b2dce = `F0 x b2de2` and F0 is the AGC factor returned by `124a8d` (`127cff`..`127d12`); the gain moves
  to its target in 4 steps of 1 / 4 per block (`127cde`: 0x3e800000). Stage 2: the same with b2de3 and
  `124bdd` (`127d58`..`127d63`).
- `127d8e` (called at `12b06e`): the same factor 312.243 x g for a second path (b2de8, detector `124d58`).
- `12be36` (the WFM routine `12bdd9`): g x level x b283c -> logarithm -> `1249fa` (S-meter field).
- g = 0 gives gain 0 = deaf (as observed). For 0x4A: 23 106 (87 dB) in stage 1.

The S-meter routine `1249fa` is called from inside stage 2 (`124ced` in `124bdd`) and from the WFM
routine, i.e. on a level that already contains the factor g: the meter moves 20 log10(g ratio) with the
byte (0x4A -> 0x37 = -2.6 dB). likely (the meter arithmetic itself is section 8.4).
The front-end level loop `124f34` (attenuator, called at `12b0f8`) works on the input before this factor.

Our "unity = 0x4A" is therefore only a calibration choice; the code has a plain product `g x constant`.
Word 6B (`1270a6` -> `125163`) temporarily forces the byte to 0x80, sets bits 8 and 7 of word 00 and
restores both afterwards (`125131`..`125143`): a measuring mode with the class-8 reply b2c36.

## 7. Word 01: every bit that is tested

| bit | where | effect | confidence |
|---|---|---|---|
| 0 hold | `12b09c` (receive chain): with bit 0 = 1 and word 00 bit 7 = 0 -> `12b209`: the 4 input I / Q samples are replaced by 0 and the fade variable b4911 = -1.0; `124ab7`, `124c04`, `124d8c` (the three AGC detectors): AGC state zeroed; `1272ec`: the bit-31 flag of the class-1 status word (level above 0.999) is not raised; `12af55` / `12af5d`: hold edge detection for a 240-sample delay line | receiver silent and meter fed with zeros. After release: b4911 rises by b490e = 1 / 480 per sample (`1263c0`: 0x3b088889; 1.0 = at once when word 00 bit 7 is set): **10 ms of silence, then a 10 ms linear fade-in** (`12b0ce`..`12b0ed`). The tone mixer is not touched: **beep and side tone continue during hold** | sure |
| 1 | `1254b0` | enables the frequency measurement of section 5 (class-7 reply) | sure |
| 2 | `12f951` (in `12f938`) | enables a detector fed through filter b9cba; not followed | not decoded |
| 3 | `126988` (DV set-up of word 22) | 0 -> b4c6f = 0x348, 1 -> 0 | sure (meaning of b4c6f not followed) |
| 5 | `12af73` | tested in the hold-edge logic of the receive chain (b492a, ramp b4927); not followed | not decoded |
| 6 | `12938e`, `1293b0` | gate of output mixers 4 and 5 (frame offsets 0x21 and 0x20) | sure |
| 9 | `129374` | gate of output mixer 3 (frame offset 0x38) | sure |
| 10 | `128f5a` (transmit audio `128f0b`) | 1 -> the audio source read from b2961 is multiplied by 0 (0 -> by 1) | sure for the test; source: MIC2 slot 0, section 11.5 |
| 11 | `1292a5` | **gate of the receiver audio into the speaker** (10 ms up, 5 ms down); also `1262c9`: with word 00 bit 22 set and bit 11 = 0 the audio band limit of `126274` is forced to 4000 + 300 | sure |
| 12 | `1292b1` | **tone vector 0 (beep, side tone, voice) into the speaker** | sure |
| 13, 14, 15 | `1292f4`..`129309` | word-51 output: input select, gate, tones | sure |
| 16 | `12a848` | voice source into tone vector 3 | sure |
| 17 | `1293b7` | tones into output mixer 5 | sure |
| 18 | `12a838` | voice source into tone vectors 1 and 4 | sure |
| 21, 22 | `129325`, `129330` | word-52 output: gate, tones | sure |
| 23 | `12a82c` | voice source into tone vector 2 (word-52 output) | sure |
| 4, 7, 8, 19, 20, 24.. | - | **no reader found** (every load of b2c03 in the listing was checked; the previous-value copies b2ab9 / b2aba have no bit tests either) | sure for "not tested via b2c03" |

firmware-main's `01841E50` = bits 23, 18, 12, 11, 10, 9, 6, 4: voice source for the word-52 and word-51
outputs, tones into the speaker, speaker gate open, b2961 transmit source off, mixers 3 / 4 / 5 open; bit 4
does nothing in 3.06. `01000201` / `01001201` (start): hold + mixer 3, then + tones to the speaker.

S-meter under hold and gate: the gate (bit 11) is only the speaker mixer's switch, it does not touch the
meter. Hold zeroes the receiver input, so the level detector decays to its floor (how the class-1 field
is forced to 0 and the sequence byte frozen: section 10).

## 8. Word 23, the AGC, and every bit of word 00

### 8.1 Word 23 (`126c8a` stores it at b2c0d and calls `124a2c`)  **sure**

- **Bits 3..0 = AGC time-constant index 0..15** (only 4 bits: `124a5c` copies the pair at
  DM b2816 + 2 x index to b280a / b280b).
  Table DM b2816 (16 pairs, float): **a** = proportional release coefficient, **b** = linear release
  step, both per processing block (one block = 4 frames = 1 / 12000 s at 48 kHz frames, 8.3):

  | idx | a | b | idx | a | b |
  |---|---|---|---|---|---|
  | 0 | 4.1e-4 | 1.5e-5 | 8 | 1.6e-5 | 5.8e-7 |
  | 1 | 2.0e-4 | 7.3e-6 | 9 | 1.4e-5 | 4.9e-7 |
  | 2 | 1.4e-4 | 4.9e-6 | 10 | 1.0e-5 | 3.6e-7 |
  | 3 | 8.1e-5 | 2.9e-6 | 11 | 8.1e-6 | 2.9e-7 |
  | 4 | 5.1e-5 | 1.8e-6 | 12 | 6.8e-6 | 2.4e-7 |
  | 5 | 3.4e-5 | 1.2e-6 | 13 | 5.8e-6 | 2.1e-7 |
  | 6 | 2.5e-5 | 9.1e-7 | 14 | 5.1e-6 | 1.8e-7 |
  | 7 | 2.0e-5 | 7.3e-7 | 15 | 4.1e-6 | 1.5e-7 |

  With the times firmware-main's index stands for (0.1, 0.2, 0.3, 0.5, 0.8, 1.2, 1.6, 2.0, 2.5, 3.0,
  4.0, 5.0, 6.0 s for 0..12, `dsp_mock.md` 10.1) the table is **a = 4.0e-5 / T, b = 1.47e-6 / T** (T in
  seconds); 13 / 14 / 15 continue with about 7 / 8 / 10 s. Before any word 23: a = 4.0e-5, b = 5.0e-6
  (initial b280a / b280b); the start-up routine `124ecf` loads index 2.
- **Bits 15..8 = RF gain rr.** `124a31..124a3e`: `b280e = trunc((255 - rr) x 0.48235)` = 0..123, the
  **lower limit of the hardware step attenuator** (`124fa5`: the attenuator request is raised to at least b280e -> b283d ->
  `12d0be`, the attenuator routine of CONVERTERS.md 2.2). So ICOM's RF gain is not a limit on the AGC
  gain: it is attenuation in front of the ADC. One step = **0.5 dB** (`125019..12502d`: the
  compensation is `10^(0.025 x steps)`; and `12d0be` switches the fixed pad at 60 steps, which the
  audit computed as about 30 dB): rr = 0 gives 61.5 dB. **likely** for the dB value.
  The meter compensation b283c (8.4) covers only the part of the attenuation ABOVE the RF-gain limit,
  so in the DSP a lower RF gain lowers the meter reading; any "floor lifting" would be on the CPU side.
  A second value `b280c = (255 - rr) x 0.0025390625` is computed and never read.
- Bits 7..4 and 23..16 are not read.

### 8.2 The AGC-off bit and the restart bit of word 00  **sure**

- **Bit 8 = AGC on** (1 = on). All three level loops start with a test of word 00 bit 8 and branch
  to their "off" branch when it is 0 (`124ab1`, `124bfe`, `124d83`): the state is zeroed, the gain stays
  at its base value `312.243 x (word 27 byte 1)`. firmware-main's `00400106` has bit 8 set.
- With bit 8 = 0 the **S-meter field is forced to 0** (`124d35..124d55`: `b2c2e AND 0xfc00ffff`): ICOM's
  meter is derived from an AGC loop state (8.4), there is no separate detector.
- **Bit 9 = one-shot "restart"** (`1263cb..1263ea`): `b2837 = 1; b4c58 = 1.0; b2838 = 0x24`, then the bit
  is cleared in the stored word. While b2838 counts down (36 blocks = 3 ms, `124f01`) the loops stay in
  their off branch and the receiver samples are zeroed (`12b0ae..12b0b6`, `12b1eb`); at the end
  `12b283` clears the filter / notch states. firmware-main's first word `00400306` uses it.
- The same handler part (`1263ba`): bit 7 selects the unmute ramp step b490e = 1.0 (bit 7 set) or
  1 / 480 per sample (10 ms).

### 8.3 Attack, hang, release (loop "A" `124a8d`, the one that makes the audio gain)

**sure** for the arithmetic, **likely** for the readings in dB and ms (they assume 48 kHz frames).

The receive chain `FUN_12ae93` runs once per block of 4 frames (section 0b), i.e. 12000 times a second;
consistent with the noise word (24 blocks = 2 ms, section 10). Per block, on the 4 samples AFTER the
gain (a feedback loop; `127cdf..127cff`):

- detector: `e = x[n-1]^2 + x[n]^2` (smoothing coefficient 1.0 for class 0; 0.02 for class 1 = the AM
  family; tables b284c / b2850), `target = max(0, e / 2 - 0.14)` (b2848 = 0.14);
- **attack** (`124ba6`, target > state): `state += 0.004 x min(target - state, 2.0)` (class 0; class 1:
  `0.0003 x min(.., 1.0)`; tables b2854 / b2858); the hang counter is cleared;
- **hang** (`124b3e..124b54`): for the first b283a blocks after the last attack the release uses the
  slowest pair (index 15: `state -= (state - target) x 4.1e-6 + 1.5e-7`). b283a = 0x1E0 = 480 blocks
  = **40 ms** in every mode except CW (02 / 03), where it is 0 (`126714`). So the hang is a fixed 40 ms
  of near-hold, not a setting;
- **release** (`124b55`): `state -= (state - target) x a + b` per block, clamped at 0;
- a peak follower (`124b72..124b82`: b2845 x 0.995 per block) keeps the value used for the gain from
  falling faster than 0.5 % per block;
- **gain** (`124a76`): `10^(-30 x state)` (`130b6b` with base 10.0), times the base gain
  `312.243 x (word 27 byte 1)` (`127c88`), moved to the new value linearly over the 4 samples (`127cde`:
  step = difference x 0.25). In dB: gain reduction = 600 dB x state, so the release is **exponential
  with time constant 1 / (12000 a) = 2.08 T plus a linear 600 x 12000 x b = 10.6 dB / T per second**,
  and the attack is at most 4.8 dB per block (0.083 ms);
- the audio is taken from a 24-sample delay line (`127ce2`: length 0x18), so the gain leads the
  signal by 0.5 ms, and is multiplied by 0.9448 (`127cdb`);
- equilibrium: `e / 2 = 0.14 + state`: an output amplitude of about 0.53 at the threshold, rising to
  about 0.78 (+3.4 dB) for a signal 100 dB above it.

Hold (word 01 bit 0) with word 00 bit 7 clear takes the off branch as well (`124abc..124abf`, `124bc0`).
A third loop of the same form ("C", `124d58`, constants b2882..b2895) runs in `127d8e` on the I / Q
pair before the noise blanker and the filter (base gain again `312.243 x byte`, `127dc7`); with bit 7
set its release is a fixed 3 % per block (`124e73`). Which demodulators take their input from that path
was not followed.

### 8.4 S-meter law (loop "B" `124bdd`, called at `127d58` on the same 4 filtered samples)  **sure**

- Same detector, thresholds and release as loop A (constants b2866..b2879), **but the gain is squared**:
  `124cca` multiplies the gain by b283c and then by itself, so `g = 3122.43 x byte27 x b283c x 10^(-60 x state)`
  (`127c8b`: 0x454326e8 = 3122.43). b283c = `10^(0.05 x (attenuator steps - RF-gain limit))`
  (`125016..12504e`) puts the automatic part of the step attenuator back.
- **Field = (sum of the state over 9 blocks) x 691.2** (`124ca4..124ce8`: counter > 8,
  factor 0x442ccccd = 691.2), clamped to 0..0x3FF (`1249fa`), minus 10 when word 00 bit 7 is set. With the
  gain law: **field = 103.68 x log10(input amplitude x 3122.43 x byte27 x b283c / output amplitude)
  = 5.184 steps per dB**, and 0 below the loop threshold (`dsp_mock.md` measured 5.08: agrees).
  For byte27 = 0x4A: field 0 at about -113 dBFS, field 253 (S9) at about -63 dBFS of this stage's input
  (output amplitude 0.53..0.6; **likely**, by calculation).
- The field goes to bits 25..16 of BOTH the class-1 word b2c2e and the class-8 word b2c36
  (`124a12..124a23`), every 9 blocks = 0.75 ms.
- **Word 27 byte 1 is a linear amplitude factor** here: +103.68 x log10(byte ratio) steps
  (0x4A -> 0x37 = -13.4 steps = -2.6 dB). There is no "unity" value (section 6).
- WFM (RX code 0F) uses another law, `12be36..12be60`: `field = 103.68 x log10(byte27 x L x b283c +
  1e-10) + 363.575` (clamped at 0), L = DM b2954 = the 24-bit level the FPGA sends in the low byte of
  DFR_RXIF slot 0 (section 0b).

### 8.5 Word 00: every bit that the program reads

| bit | meaning | where | confidence |
|---|---|---|---|
| 23 | transmit: TXFS / RXATTS / RXTHRUS, DAC power word, transmit chain, class-2 instead of class-1 status (section 11) | `12637d`, `126306`, `12eb63`, `125d31` | sure |
| 22 | receive on: ADC power word; with 0 the receive chain outputs zeros. Must be 0 while bit 23 is 1 (11.1) | `126336`, `12aeb0`, `1262c0` | sure |
| 21 | key down for the SIDE TONE: raises the keying envelope b4518, sets class-0 bit 25 | `12a543..12a57b` | sure |
| 20 | CTCSS encoder on (tone from word 61) | `12f659` | likely |
| 19 | DTCS encoder on (23-bit code, 89 samples per bit) | `12f420` | likely |
| 18, 17 | FM receive: an extra audio filter b4b0d when either is set (`12bd23..12bd2c`); bit 17 also picks coefficient set 5 instead of the word-61 tone index for the tone detector (`12b8b9`) | | likely |
| 16 | CW key for the TRANSMIT carrier (CW modulator `12eda2`); also read by the scope code | `12edd5`, `12c35d`, `12c6fa` | sure for the modulator |
| 15 | RTTY transmit: mark / space (word 42: mark = 1000 + 5 x bits 17..9, shift = 5 x bits 8..0) | `12efbd` | likely |
| 14 | noise blanker on | `1298f5` | sure (section 9) |
| 13, 12 | NR on, auto notch on (handed to `129bd4` as bits 31 / 30 of its argument) | `12636d..12638f` | sure (section 9) |
| 11 | RTTY: DCX_FMT slot 0 carries the filtered RTTY audio instead of the FM discriminator (12.2) | `12acd4` | likely |
| 10 | read by the SSB / AM transmit routine | `12e6f7` | not followed |
| 9 | one-shot AGC restart (cleared by the handler) | `1263cb` | sure |
| 8 | AGC on | 8.2 | sure |
| 7 | hold (word 01 bit 0) does NOT stop the receiver, AGC and meter; unmute ramp immediate instead of 10 ms; S-meter field minus 10; loop C fixed release. Set and restored by the opcode-6B measuring mode (`12516d`, `125113`) | `1263ba`, `1249fd`, `12b0a8`, `124bc0` | sure for the effects |
| 6 | manual notch on (runs only if bit 6 = 1 and bit 12 = 0) | `1296e7..129704` | sure |
| 5 | transmit-audio source select (MIC2 slot 0 instead of MIC1), and a x 0.73 factor in `1294ff` | `128f65`, `129502` | likely |
| 4 | transmit output ramp up / down in SSB, AM, FM, RTTY (11.1); class-0 bit 15 while it is up | `12e51f..12e580` | sure |
| 3 | transmit-audio processor `12f572` (else word 62 bit 4 -> `12f5a4`) | `128e7b` | likely |
| 2, 1 | mute MIC1 / mute MIC2 slot 1 in the transmit-audio mixer `128f0b` | `128f43`, `128fad` | sure |
| 0 | enables a fixed tone generator in the transmit path (`12f607`, returns 0 when clear) | `12f60f` | likely |

Bits 31..24 are the opcode. No other bit is read.

## 9. Words 24 (NB), 25 (manual notch), 46 (NR) and their switches in word 00

### Switches (word 00, DM b2c02)

| bit | meaning | evidence | confidence |
|---|---|---|---|
| 14 | NB on | `1298f5`: the blanker (`1298c2`, called from `12b11a`) extracts bit 14; when it is 0 the four input samples are copied to the output unchanged (`129945`, copy at `12994f..129956`) | sure |
| 13 | NR on | handler `12636d`: bit 13 -> bit 31 of the argument of `129bd4` (bit extracted and shifted to bit 31) | sure |
| 12 | auto notch on | bit 12 -> bit 30 of the same argument (`126377`: bit extracted and deposited at bit 30) | sure |
| 6 | manual notch on, **only while bit 12 (auto notch) is 0** | `1296dd`: bit 6 = 0 -> copy; bit 6 = 1 -> `129701`, which tests bit 12: set -> copy; else the 3-biquad filter `12880b` with object b3fda | sure |

`129bd4` (run by the word-00 handler when bits 13 / 12 changed, and by the word-22 handler on every
receive-mode change) sets up one adaptive (LMS) filter for the four cases:

| bits 13 / 12 | b44bd | set-up | b44be |
|---|---|---|---|
| 0 / 0 | 0 (off) | - | 24000.0 |
| NR only | 1 (`129b35`) | b42b4 = 1; taps b42b6 = 0x20 and step b44bb = 0.08 when the RX mode (word 22 bits 15..8) is 02, 03, 04 or 05, else 8 taps and 0.16 (`129c46`..`129c77`); then the NR level `129999` | 6000.0 |
| ANF only | 1 (`129b35`) | b42b4 = 0, 0x20 taps, step b44ba = b44bb = 0.05, leak b44bc = 0.99999 (`129c02`..`129c23`) | 6000.0 |
| both | M4 (`129a47`, the combined variant) | step b44bb = 0.16, then the NR level | 6000.0 |

b44be is the audio low-pass limit that `126274` compares with the filter's upper edge (section 2).

### Word 46 (NR), handler `126fff` -> `129999`

Only **bits 3..0** are read (`127002`: field 0:4; `12999c` the same on b2c19); the routine runs
only when these four bits changed. A 16-entry jump table (DM b44bf) sets b42b5, a factor the input sample
is multiplied with before it is added to the filter output (`129ede`) = the share of the unprocessed signal:

| level | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9..11 | 12, 13 | 14, 15 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| b42b5 | 1.0 | 0.75 | 0.625 | 0.5 | 0.375 | 0.25 | 0.1875 | 0.125 | 0.0625 | 0 | 0 | 0 |
| step b44ba | (b44bb: 0.16 / 0.08) | | | | | | | | | same | **0.25** | **0.35** |

(`1299ae`..`129a3e`.) Confidence: sure for the fields and the table; likely for "share of the unprocessed
signal" (one use site read, `129ede`; the others `12a044`, `12a2c9`, `12a439` not followed).

### Word 24 (NB), handler `126ca0` -> `129742`: `24 0d ww ll`

| field | use | law |
|---|---|---|
| bits 7..0 `ll` level | threshold factor b4280 | `(255 - ll) x 0.015686 (= 4 / 255) + 3.0` (`12975c`..`12976e`): **ll = 255 -> 3.0, ll = 0 -> 7.0** times the running average |
| bits 15..8 `ww` width | index 0..255 into two tables built at start by `1297b3` | b4166 = blanking length in samples = `trunc(5 x p + 2)`, p = 10^(ww / 128 - 1): **2 (ww = 0) .. 51 (ww = 255) samples; 0x80 -> 7**; b4283 = averaging coefficient t = `2 / (1 + 96 p)`, b4282 = 1 - t (`129786`..`129794`; generator `1297ef`..`129815`: i x 0.0078125 - 1, power `130b6b` with base 10.0, x 5 + 2, x 48, division `1243dc`) |
| bits 19..16 `d` depth | index into DM b4276 -> b4284 = gain during the blanking | 0.3162, 0.1, 0.03162, 0.01, 0.003162, 0.001, 3.16e-4, 1e-4, 3.16e-5, **0** for d = 0..9 = -10 dB x (d + 1), d = 9 = full blanking. The table has 10 entries; d = 10..15 would read the variables behind it (b4280..b4285): do not send |
| bits 23..20 | not read | |

Each field is applied only when it changed against a private copy (b42ab, b42aa, b42ac, all 0xFFFF at start).
The blanker itself (`1298f2`..`129942`, 4 samples per call, per sample): detector input through the small
filter object b426b (`128877`); `a = |f|`; `avg = t x a + (1 - t) x avg` (`129931`..`129933`, avg in
b42ae); `if avg x b4280 < a: count = b4166` (`129934`..`129937`); `if count > 0: count -= 1; sample *=
b4284` (`129939`..`12993e`). The average is reset to 0 when bit 14 of word 00 changes (`1298fc`..`129904`).
Confidence: sure (fields, tables, loop); the meaning of p in milliseconds is not derived (4 samples per
call; the sample rate of this stage was not followed).

### Word 25 (manual notch), handler `126cb6` -> `129597` (only when the word changed; also deferred by
the command queue, see section 0)

| field | use |
|---|---|
| bit 23 | sign: 1 -> factor -1.0, 0 -> +1.0 (`1295af`..`1295b8`) |
| bits 9..0 | magnitude m, **only 10 bits are read** (`1295ba`: field 0:10), clamped to 1020 = 0x3FC (`1295c7`) |
| bits 17..16 | width class w = min(field, 2) (`1295bd`, `1295d3`): selects one of three coefficient sets (w = 0: tables b3ff4 / b4000 / b400c, w = 1: b4018 / b4024 / b4030, w = 2: b403c / b4048 / b4054) and a gain b3fe5 = DM b4060[w] = 0.9408 / 0.9078 / 0.8714 |
| other bits | not read |

`x = sign x m + 1020` (0..2040). Three biquads; each of the three coefficients per biquad is a cubic
polynomial in x (`129607`..`129635`, coefficients in the tables above; written to the filter object
b3fe4 as -A(x), -B(x), 1.0, C(x)). Evaluated by hand from the table values for w = 0: the pole radius
term A is constant 0.9125 (r = 0.955), B(1020) = 0 and B(0) = -1.184, B(2040) = +1.18, i.e. the notch sits at
a quarter of the sample rate for m = 0 and moves by about 1.04e-4 x fs per unit. With fs = 48 kHz that is
**12 kHz +/- 5 Hz x m, range +/- 5.1 kHz** - consistent with firmware-main's "5 Hz units" (`M_IFDSP.md` 78).
So the notch works on the signal while it is centred at 12 kHz (the IF inside the DSP), not on the audio.
Confidence: sure for the fields, the clamp and the three width sets; likely for "5 Hz per unit at 12 kHz"
(numeric evaluation of one coefficient set by hand, fs = 48 kHz assumed); which side of 12 kHz is "+" in
audio terms depends on the mixing scheme (section 2).
dsp_mock.md 472 says "bits 15..0 frequency / 5 Hz": ICOM reads bits 9..0 only.

## 10. Status words to the CPU

### 10.1 How a reply is built  **sure**

- The poll word (opcode 80, `125b1e`) sets b2af5 = b2af6 = 1. At the end of the block the main loop
  (`126f28`) calls `125c85`, which fills a block of **ten 32-bit words** (40 bytes, MSB first:
  `125d8e..125daf`, buffer b2c66, `12cd63` with length 0x28) and raises HSK0 (`126f72`:
  sets FLAGS bit 4).
- Order in the block (`125c9d..125d25`): class 0 if its counter b2c2b OR the word b2c2c changed since
  the last reply; then class 7, class F, class 6, class A, each only if its counter (b2c33, b2c3b,
  b2c31, b2c37) changed; **the rest of the ten words is the "main" word, repeated**: class 2 (b2c30)
  when word 00 bit 23 is set, else class 1 (b2c2e) (`125d2e..125d43`); the class-8 word b2c36 instead
  while the opcode-6B function is active (b28aa, `125e01`).
- So nothing is "produced at a rate" towards the CPU: every poll returns the current words. The
  internal update rates are given below (block = 1 / 12000 s).

### 10.2 Class 1 (b2c2e, initial `10000000`)  **sure**

| bits | content | where | updated every |
|---|---|---|---|
| 31 | ADC overload; makes the class nibble 9. Raised when the low byte of DFR_WFM slot 0 (first frame of the block) is 0xFF (`1257d7..1257e9`: byte x 1 / 255 -> b2948; `1272e5`: > 0.99905), not during hold (word 01 bit 0), not during the first 0x18 blocks after "receive on" (b29b2). Latched in b2d2a; copied into the word and cleared every 7th block (`1272f8..12731d`) | `1272db` | 0.58 ms |
| 27..26 | mode class from word 22: 00 SSB / CW, 01 RTTY, 10 AM / FM / DV (and codes 11..18), 11 WFM | section 1 | word 22 |
| 25..16 | S-meter field (8.4); 0 in hold (unless word 00 bit 7), with AGC off, during the restart | `1249fa` | 0.75 ms |
| 15..8 | AM / FM / DV: **sequence number**, +1 per noise measurement, modulo 256 (`12b9cb..12b9e1`). RTTY: tuning value 1 = `min(b89f7, 1.0) x 255` (`12e3f6..12e415`) | `12b9c4`, `12e401` | 2 ms; RTTY 0x2D0 blocks = 60 ms |
| 7..0 | AM / FM / DV: **noise value** = (number of samples, of the last 96, whose high-passed demodulator output exceeds 0.35 in magnitude) x 2.2 in FM-class modes, x 1.1 otherwise, truncated (`12b95b..12b9d2`: filter b4a9d, compared with 0x3eb33333; factor 0x400ccccd if b490b holds the FM demodulator `12ba10`, else 0x3f8ccccd; every 0x18 blocks). RTTY: tuning value 2 = `min(b89f8, 1.0) x 255` | same | same |

In SSB / CW the word carries only the meter (bits 15..0 keep their last content; `12e224` clears them
on entering RTTY). The noise detector is a real one (high-pass + threshold count) and runs in AM too.

### 10.3 Class 2 (b2c30, initial `20000000`)  **sure** for the field, **likely** for its name

Only ONE field is ever written: **bits 23..16 = clamp(trunc(170 x log10(x)), 0, 255)** (`12f15b..12f17a`,
0x432a0000 = 170) in the speech-compressor routine `12f097` (word 40 bits 23..20 = compressor level,
128-sample peak window): the **COMP meter**, 8.5 steps per dB of gain reduction. Po / SWR / ALC / Id /
Vd are not in any DSP status word: they must be the main CPU's own readings.

### 10.4 Class 0 (b2c2c, initial `00000000`)  bits **sure**, names **likely**

| bit | set / cleared at | meaning |
|---|---|---|
| 25 | `12a560..12a57b` | key envelope up (word 00 bit 21): side tone active |
| 15 | `12e574..12e580` (output ramp, word 00 bit 4), `12ee59..12ee64` (CW envelope) | transmit envelope above 0 |
| 13 | `12f9d8..12f9f8` (level b9cd5 >= 0.5) | not identified |
| 8 | `12a5d4..12a5f1` (from b86c0) | voice player (words 45 / 48) active |
| 6 | `12a5b3` (result of `12fc1d` on the beep oscillator b4510) | beep running |
| 5 | `12f8cf..12f912`: smoothed level (0.95 / 0.05 one-pole) above b9c90 sets it, below b9c92 clears it, b9c93 forces it clear | **VOX: voice detected** (`dsp_mock.md` 9 has the same from the CPU side) |
| 4 | `12f6c9..12f6f7`: level above b9c91 sets it (0x60-block hold); with b9c94 set the same code clears bit 5 | **anti-VOX trip** |

The thresholds b9c90..b9c94 belong to word 57 (`127025` -> `12f703`); not decoded. The word is sent
whenever it changes (10.1).

### 10.5 Other classes

- **Class 7** (b2c34, counter b2c33; `125568..1255ab`): bits 13..0 = a measured audio frequency, bit 15 =
  a flag (b28f1); every 0x18 blocks, only while **word 01 bit 1** is set (section 5): CW auto tune.
- **Class A** (b2c38, counter b2c37; `12b76f..12b79d`): bits 7..0 = `min(|v| x 765.11, 255)`, every 0x18
  blocks, written in the FM-class demodulator code; sent on every poll in those modes because the
  counter always moves. What v is: **not found**.
- **Class 6** (b2c32): never written after start-up, so never sent.
- **Class 8** (b2c36): the same S-meter field plus state bits of the opcode-6B function; sent instead of
  class 1 only while that function runs.
- **Class F** (b2c3c): identity replies (`1259fd`).
- **There is no separate class 9**: 9 = class 1 with bit 31.

## 11. Transmit

### 11.1 What word 00 bit 23 does, in order

1. **In the handler itself** (`12636d`, run from the queue at the end of a block): bit 23 is tested;
   if set: `126391` sets FLAGS bit 8 = 0x100 (**TXFS = FLAG4 high**), `126394` clears FLAGS 0x100000
   (**RXATTS = FLAG10 low**), `126397` clears FLAGS 0x400 (**RXTHRUS = FLAG5 low**),
   `12639c` writes -1 to b283d ("attenuator value unknown", forces the attenuator routine to run again
   after transmit). No attenuator byte is sent. This is done on EVERY word 00 with bit 23 set, not only on
   the change. (FLAG bit positions: FLGn = bit 2n, as used by the start-up code at `12767a`, which clears
   FLAGS 0x100 = TXFS low, and CONVERTERS.md.) **sure**
2. Same handler, after it: NR / auto-notch set-up `129bd4` if bits 13 / 12 changed, AGC bits (8, 7, 9).
3. After the queue is empty and the status reply is prepared, still in the same block, `126f7d` calls
   `126306`: bit 23 against b2cad: 0 -> 1 `12d3e3` (**DAC word `00 01`**), 1 -> 0 `12d39c` (DAC word
   `00 0F`); then bit 22 against b2cae: 0 -> 1 `b9ca5 = b29b2 = 0x18` and `12d292` (ADC on), 1 -> 0
   `12d241` (ADC off). **sure**
   So: **TXFS high first, DAC power-up some hundred instructions later in the same block; no timed delay
   between them, none before the first TX sample.**
4. From the next block on the transmit chain `12eb51` runs (`12eb63`: tests word 00 bit 23); its
   first pass after reception resets the transmit state (`12e96b`, flag b8d12) and the audio gain starts
   at 0 and rises by 1/240 per sample (`12e5cf`: step constant 0x3b888889, state b8cd6, limit 1.0).
5. **The RF output is NOT keyed by bit 23.** In SSB / AM / FM / RTTY the final stage `12e4ac` multiplies
   I and Q by a ramp b8cff that rises only while **word 00 bit 4** is set (tested at `12e51f`) and
   a 490-block hold-off b8d03 is over; it falls when bit 4 is clear. Step up per sample 9.47e-4 (about
   1056 samples), in AM (TX code 0A) 1.145e-4 (`12e4d4`/`12e4d7`); step down 2.6e-3, or 5.95e-3 when the
   hold-off counter is 0. In CW (TX code 02, 03) this ramp is bypassed and the carrier is keyed by
   **word 00 bit 16** inside the CW modulator (tested at `12edd2`; rise step from the table
   b8d88 indexed by **word 22 bits 5..4** (`12edcf`) and by "word 13 >= 0xB69E0" (`12edc6`..`12edde`):
   3.8e-3, 2.85e-3, 1.9e-3, 1.43e-3 / 2.54e-3, 2.28e-3, 1.9e-3, 1.43e-3 per sample; fall step table b8d90:
   1.04e-2, 5.2e-3, 3.47e-3, 2.6e-3). **sure** for the code; the names "PTT" / "key" are our reading.
   Bit 15 of the status word b2c2c is set while the ramp / CW envelope is above 0 (`12e57d`, `12ee5e`).
6. **Back to receive**: nothing in the handler touches the flags when bit 23 is 0. TXFS goes low only in
   the attenuator routine `12d0be` (`12d0d3` / `12d0df` clear FLAGS 0x100, then RXATTS / RXTHRUS by the
   value, the attenuator byte and the SCS_ATT strobe), which is called from `124f34` <- the receive chain
   `12ae93` (`12b0f8`, `12b248`), and that chain runs only while **word 00 bit 22** is set (`12aeb0`).
   Because b283d was set to -1, the first receive block after transmit always calls it (`124faa`..
   `125060`). Order on TX -> RX with a word `bit 23 = 0, bit 22 = 1`: DAC off word, ADC on word (end of
   the block that took the command), then in the next block TXFS low + RF switches + attenuator byte;
   the RX IF input is zeroed for 0x18 = 24 blocks (b29b2, `1258cd`). **sure**
7. Consequence: **bits 23 and 22 must not be set together**. With both set the receive chain runs, finds
   b283d = -1 and drops TXFS in the first block. ICOM's CPU therefore must send transmit as
   `bit 23 = 1, bit 22 = 0`. **likely** (follows from the code; the CPU side was not read).

Other word 00 bits seen on the way (section 8.5): bit 2 = mute MIC1 (`128f43`), bit 1 =
mute MIC2 slot 1 (`128fad`), bit 5 = VOX / TX-audio source select MIC2 slot 0 instead of MIC1 (`128f65`,
`129502`), bit 3 = TX audio processor `12f572` (else word 62 bit 4 -> `12f5a4`) (`128e78`), bit 11 =
DCX_FMT slot 0 source (section 12), bits 13 / 12 -> `129bd4` (NR / notch set-ups), bit 7 with hold.

### 11.2 What `129bd4` and `12b283` are

- `129bd4(R4)`: R4 bit 31 = word 00 bit 13, bit 30 = word 00 bit 12 (`12636d`..`12637a`). Four set-ups
  of the noise-reduction / auto-notch block (`129a47`, `129b35`, the word-46 routine `129999`; constants
  b44ba.. and "b44be = 6000 or 24000"). Not transmit-related (section 9). **likely**
- `12b283`: clears receive state: `129722`, `128627`, filter states b4c5b, b4c65 (`12879b`); `12b2ab`
  clears b4c70. Called on a change of the RX mode, of word 00 bit 8 and from `124f1b`. **sure**

### 11.3 The transmit chain `12eb51` (arguments: b2928 TX audio, b292c)

`12e5cf` soft start -> `12e01b` (state b8ca6) -> `12e610` filter (b8a56) -> `12e7ed` -> `12e835` ->
`12ea91` -> **`12ebcd`: indirect jump through the routine address held in DM b8cfe**, with arguments
b8cca (audio), b8cce and b8cd2 (the two outputs) -> `12e4ac` with arguments b8cce, b8cd2 and the
outputs b2991, b2995.
So **DM b8cfe is the transmit modulator pointer** and word 22 bits 23..16 are the TRANSMIT mode: **sure**.
The stages between were not read (compressor, TX filter per word 61 / 62, ALC: **not found / not read**).

### 11.4 The TX stream on SPORT2 A (DFX_TXIF)

- **Slot 0 = first modulator output (b8cce -> b2991), slot 1 = second (b8cd2 -> b2995)**, 4 complex
  samples per block, i.e. one I / Q pair per frame at the frame rate of FRM. **sure**
- Slot 0 is the in-phase part: the CW modulator `12eda2` writes the keyed envelope x 0.378 to the first
  output and **0.0 to the second** (`12ee02` stores 0 to the second output). So the IF is at
  zero frequency: a CW carrier is DC on slot 0. **sure**. The side-band sense (sign of Q for USB) was not
  derived (`12f270` not read): **not found**.
- Scaling: modulator output x ramp x **0.70795** (`12e53c`, constant 0x3f353bf0), then x 0.99 x 2^31,
  truncated, low 8 bits cleared (24 bits left-justified in the 32-bit slot). CW key-down = 0.378 x 0.708
  = 0.268 of full scale. No clipper on these two buffers. **sure**
- While not transmitting `12e90a` writes zeros to b2991 / b2995 (and to b2930.., b2934..). **sure**
- `12e4ac` also watches **word 22 bits 3..0** (`12e4fb`: bits 3..2 and 1..0 combined): a change loads the
  hold-off b8d03 = 0x1EA = 490 blocks, during which the ramp of 11.1.5 stays down. So word 22 byte 0
  (`13` from firmware-main) is: **bits 5..4 = CW rise-time index (1), bits 3..0 = a value whose change
  mutes the transmitter for 490 blocks (3)**; bits 7..6 not read. **sure** for the code; the meaning of
  the low nibble on the CPU side is not known.

### 11.5 Microphone chain `128f0b` and word 58

`audio = [ (MIC1 x soft-mute by word 02 bit 12 x (word 00 bit 2 ? 0 : 1)  +  MIC2 slot 0 x (word 01 bit
10 ? 0 : 1)) + PLAY slot 1 x byte1 / 128 ] x byte0 / 128  +  MIC2 slot 1 x (word 00 bit 1 ? 0 : 1) x
law(byte2)`, then the processor of word 00 bit 3 / word 62 bit 4, then x 4 (`128ecb`) into b2928.

- **Word 58 byte 0 (bits 7..0): linear, byte / 128** (`128c17`: bits 7..0, x 0x3c000000 = 1/128);
  unity = 0x80. **sure**
- Word 58 byte 1 (bits 15..8): the same law on DCR_PLAY slot 1 (`128c30`). **sure**
- Word 58 byte 2 (bits 23..16): on MIC2 slot 1, `128dd8`: byte < 100: 10^(0.02 x byte - 2); byte >= 100:
  10^(0.01 x byte - 1) (0 dB at 100; `130b6b` = power with base 10.0). **sure**
- Which codec input is which (MIC2 slot 0 / 1 = BT / USB MOD of IC301, PLAY = CPU audio): from
  `ak4951.md`, not from this code. The filters `128cf7`, `128d56`, `128d97`, `128e37` were not read.
- DCX_REC slot 1 (b2999) = this TX audio x 3.1623 (`128fd2`). **sure**

### 11.6 Word 59 (monitor) and the other transmit words

- **Word 59 byte 0**: `12ec0c` reads bits 7..0 of b2c23 -> `12eaf7` (in b2930, out b2934):
  smoothed gain = **byte / 255** (`12fc30`, `0x3b808081`), output x 2 (`12eb26`). b2934 goes into the
  output mixer (section 12). Linear, no table. **sure**
- 40 (`126d29`): bits 23..20 -> b8cfd = 10^(0.1 x nibble) (via `130b6b`). Use not followed. **likely**
- 42 (`126d54`): RTTY: bits 21..18 index an 8-entry table (copied from b2cdc) -> b8a24; bits 17..9 and
  8..0 are two 9-bit values (mark / shift), a change calls `12e237`; bit 23 halves the receive tone
  filter output (`12e430`). Bits 8..0 also pick the DCX_FMT filter (section 12). **likely**
- 44: see section 4. 45 / 48 (`126fa6`, one variable b2c18): bits 21..8 a 14-bit value -> `12c8c5`
  when 0, else `12c981(value, 2 x bit 23 + bit 22)`; scope-side routines (12c7xx..12c9xx). **likely**
- 47 (`125b84`): stored only (b2c1a). 57 (`127025` -> `12f703`), 61 (`12703b`: bits 23..16 -> `12f403`,
  bits 8..0 / bit 9 -> `12f48a`), 62 (`127090` -> `12f502`; bit 4 read at `128e81`): transmit audio
  filter / processor settings in the 12f4xx..12f7xx block; **not read**.

## 12. The streams to the CPU and word 02

### 12.1 Output mixer `12922c` (called from `1294db`): six channels, each `1290c4(inputs, struct, out)`

| out buffer -> stream | struct | source enables (word 01 bits) | level word | fixed gain |
|---|---|---|---|---|
| b296d -> DAX_DET1 slot 0 (speaker codec) | b3f30 | **bit 11** (b3f31), **bit 12** (b3f32) | **word 50 byte 0** (b3f3a), law `12fd3f` | 3.0 if word 02 bits 9..8 = 1, else 4.11 (`129291`..`12929f`); limiter `129067` (+/-0.7026 if bits 9..8 = 1, else 0.9615) |
| b2971 -> DAX_DET2 slot 1 | b3f4c | **bits 13, 14, 15** (b3f4c..4e) | **word 51 byte 0** (b3f55), law `12fc91` | 0.2265 |
| b2975 -> DAX_DET2 slot 0 | b3f68 | **bits 21, 22** (b3f69, b3f6a) | **word 52 byte 0** (b3f72), law `12fd3f` | 4.11 |
| b2979 -> **DCX_REC slot 0** | b3f84 | **bit 9** (b3f85) | none | 1.0 |
| b297d -> **DCX_LAN slot 1** | b3fa0 | **bit 6** (b3fa1) | none | 1.0 |
| b2981 -> **DCX_LAN slot 0** | b3fbc | **bit 6** (b3fbd), **bit 17** (b3fbe) | none | 1.0 |

Evidence: `1292a2` copies word 01 (b2c03) bit 11 to b3f31; `1292b1` bit 12 to b3f32;
`1292bc` word 50 (b2c1e) bits 7..0 to b3f3a; `1292f4`/`1292fc`/`129304` bits 0xd, 0xe, 0xf;
`1292e4` word 51 (b2c1f) -> b3f55; `129325` bit 0x15, `129330` bit 0x16; `12933c` word 52 (b2c20) -> b3f72;
`129374` bit 9; `129391`, `1293b0` bit 6; `1293b7` bit 0x11. **sure** for the bits, the level words
and the stream each channel feeds. Each enable is a ramp, not a switch (`128ff9`: +1/120 per block up
to 1, -1/60 per block down to -0.5; the source is silent while the ramp is <= 0), so an enable takes
effect after up to 60 blocks and a disable is a 60..180-block fade. **sure**

Which signal each enable bit switches (receiver audio, TX monitor b2934, beep, DCR_PLAY slot 0, DV
voice...) was only partly followed: the inputs are RX buffers b291c / b2920 / b2924, TX-side buffers
b292c / b2930 / b2934 and a list built by `12a7cb` (contains DCR_PLAY slot 0, b2955, `12a72d`). From
firmware-main's use, bit 11 is the receiver audio to the speaker. **not found** for the rest.

Level laws (target gain, then smoothed by `12fa2d`):
- `12fd3f` (words 50 and 52, byte v): v <= 1: 0; v <= 187: `min(v / 255, 1.1765e-4 v + 7.0588e-3 v
  (v / 255)^2)` = 0.03 x + 1.8 x^3 with x = v / 255; v > 187: 0.73187 + (v - 187) / 51 (2.065 at 255).
  (`12fd3f`..`12fd79`; constants 0x38f6b949, 0x3be74db5, 0x3ca0a0a1, 0x3f3b5ba3.) **sure**
- `12fc91` (word 51): v < 100: 10^(0.02 v - 2); v >= 100: 10^(0.01 v - 1). **sure**

So: **50 byte 0 = speaker (IC251), 52 byte 0 = IC301 channel of slot 0, 51 byte 0 = IC301 channel of
slot 1**; which of USB AF / BT AF is slot 0 or 1 is a codec / schematic question (`ak4951.md`), not in
this code.

### 12.2 The three streams to the CPU

- **DCX_LAN (SPORT6 A)**: two mixer channels (slot 0 with word 01 bits 6 and 17, slot 1 with bit 6),
  unity gain, no level word, clipped at +/-0.999. Audio at the frame rate. **sure** (sources: see above)
- **DCX_REC (SPORT7 B)**: slot 0 = mixer channel enabled by word 01 bit 9; slot 1 = transmit audio
  (b2928) x 3.1623, always (`128fcf`..`128fe4`). **sure**
- **DCX_FMT (SPORT6 B)**: slot 0 = b2989, written by `12acaf` (from the receive chain, `12b190`):
  word 00 bit 11 = 0: FM discriminator buffer b4c52 x 0.625; bit 11 = 1: buffer b4d32 (from the SSB
  demodulator, `12bf14`) through one of three filters chosen by word 42 bits 8..0 (<= 0x28: b488b,
  <= 0x55: b4881, else b4877), x 1.25 (`12acd1`..`12ad3b`) - i.e. the signal for the CPU's RTTY / data
  decoder. Slot 1 = b2985 = raw integer words produced by the scope routine `12c055` (`12c13c`) from
  DFR_SCIF (word 30 bit 2 switches it). **likely** (routines read in part)
- DDX_DVI (to the DV DSP): both slots = FM discriminator x -0.7854, clipped (`12bc3d`..`12bc61`), in
  every FM-class mode.

### 12.3 Word 02

Bits read by the DSP: **9..8, 5..4, 12; nothing else** (all references to b2c04: `126274`, `126419`,
`128c50`, `129075`, `129287`). **Bits 3..0 (and 7..6) are not read.** **sure**

- **Bits 5..4** (handler `126415`): only while the one-shot flag b2cb1 is 1 (initial value 1) and the
  field equals 2 (`126428`): flash tags, ADC list, DAC pair, `126453` sets FLAGS 0x4
  (HSK1 high), flag cleared. Later words 02 are only stored. **sure**
- **Bits 9..8** (`126274`, polled in the background loop `128bc9`; acts on a change against b2cab). Every
  case starts by clearing FLAGS 0x4000000 (**AFOS low**), selects the IC251 bus (`12dbbd`) and writes
  codec registers with `1275cd(reg, value)` (list for the AK4951 variant, b2d2c != 0, TWI address 0x12):

  | bits 9..8 | routine | registers | AFOS afterwards |
  |---|---|---|---|
  | 0 | `127a21` | 00 = C3, 01 = 01, 02 = 07, 04 = 04 | **low** |
  | 1 | `127aa8` | 00 = C7, 01 = 01, 02 = 87, 01 = 03, 04 = E4 | **high** (`127b34` sets FLAGS 0x4000000) |
  | 2 | `127b3f` | 00 = C7, 01 = 30, 02 = 07, 04 = 05 | **low** |
  | 3 | `127bc6` | 00 = C7, 01 = 10, 02 = 07, 04 = 05 | **low** |

  So only route 1 runs the speaker amplifier; routes 2 and 3 use codec outputs that do not need IC273
  (01 = 30 / 10: by the register these are the headphone amplifier bits, see `ak4951.md`); route 0 is
  everything off. Route 1 also lowers the speaker channel gain to 3.0 and the limiter to 0.70 (12.1).
  (A second register list for another codec type at TWI address 0x18, registers 25, 33, 3A, 41, 48, is
  used when b2d2c = 0.) **sure** for the writes and AFOS; the register meanings are [D], not checked here.

#### 12.3a The 0x18 codec board variant (read 2026-12-18 for 25U; a friend's IC-705 was silent on release v0.3)

- **Straps** (`127603`): SYSCTL bit 20 cleared, SYSCTL |= 0x600000, a 100-pass loop, then FLAGS bit 22 (FLAG11 = PDN_CODEC1)
  -> b2d2c, bit 24 (FLAG12 = PDN_CODEC2) -> b2d2d, both read while the pins are still inputs; only then the FLAGS directions /
  values of `127644..12769b`. 1 = AK4951 at TWI 0x12, 0 = the other codec at TWI 0x18. b2d2c is read by `1276db` (IC251 init) and
  the four route routines; b2d2d only by `127890` (IC301 init). **sure**
- **IC301, 0x18** (`127950..1279f1`, no dummy, no reset): 07 = 0A, 09 = 20, 0E = 80, 0F = 00, 10 = 00, 13 = 04, 16 = 04, 25 = E0,
  26 = 10, 2B = 00, 2C = 00, 36 = 80, 3A = 2F, 47 = 80, 48 = 0F. **sure**
- **IC251, 0x18** (`1277a0..127883`): 00 = 00, 01 = 80, 07 = 0A, 09 = 20, 0E = 80, 0F = 2A, 10 = 2A, 13 = 00, 16 = 04, 25 = 20,
  26 = 10, 2A = 4C, 2B = 00, 2F = 80, 33 = 06, 36 = 80, 3A = 06, 3D = 80, 41 = 06, 47 = 80, 48 = 06. **sure**
- **Routes, 0x18** (IC251): 0 `127a68`: 25 = 20, 33 = 06, 3A = 06, 41 = 06, 48 = 06 (AFOS low); 1 `127afa`: 25 = A0, 33 = 06,
  3A = 6F, 41 = 06, 48 = 6F, then AFOS high; 2 `127b86`: 25 = A0, 33 = 3F, 3A = 06, 41 = 3F, 48 = 06; 3 `127c0d`: 25 = A0, 33 = 3F,
  3A = 06, 41 = 06, 48 = 06. **sure**
- No other codec write exists in the program (every call of `1275cd` and every TWIMADDR write lies in `1276db..127c4d`); the SPORT
  set-up does not depend on b2d2c / b2d2d. **sure**
- By its registers the 0x18 part is a TI TLV320AIC3x-family codec (page select 00, software reset 01 bit 7, codec data path 07,
  I2S / 24 bit 09, ADC PGA 0F / 10, line inputs 13 / 16, DAC power 25, DAC volumes 2B / 2C, routing 2F / 36 / 3D / 47, output
  levels 33 / 3A / 41 / 48: HPLOUT / HPLCOM / HPROUT / HPRCOM). [D] from memory of the family's register map, not checked against a
  TI data sheet; nothing on the service manual's drawing shows this part.
- Ours (25U, `src/board.inc`): the same lists; IC251's ADC PGA 18 (+12 dB, as our AK list) instead of 2A; ~1 ms after the reset;
  the route-1 list once at init (our firmware always selects route 1); the straps in BRDV, debug word E0000073.
- The same routine then recomputes the audio low-pass (`1247bd`) from min(b2af7, b44be, b3d97) + 300 Hz;
  with receive on (word 00 bit 22) and the AF gate closed (word 01 bit 11 = 0) it uses 4000 Hz
  (`1262bd`..`1262d3`). **likely**
- **Bit 12**: soft mute of MIC1 in the transmit audio (`128c53`, ramp 1/24 per block, 0x348 = 840-block
  delay). **likely**

## 13. Opcode 7E and unknown opcodes (answered first because it is short)

**Opcode 7E is not handled**: table entry 0xB2B78 = `125c3b` = an empty function (`125c3b`: restore
frame, return). The word is not stored anywhere, nothing is answered. In 70..7F only 70 (`125b2a`: store
at b2c27, previous at b2add) and 71 (`1270d4`: bits 2..0 select one of five coefficient sets, see
section 9) have handlers. An unknown opcode is dropped silently. **sure**
Opcode 80 (`125b1e`) is the status poll: it sets the two "reply wanted" variables b2af5 / b2af6 = 1.
Opcode E0 (`1259fd`) is the identity request.

## Resolved

1. Word 22: RX = bits 15..8, TX = bits 23..16; byte 0 = CW rise time (5..4) + TX filter (3..0). (1)
2. Words 20 / 21: last one wins (queue slot + mutual invalidation + one coefficient block); field
   layouts; no separate PBT / IF-shift word; SSB with word 21 = narrow band-pass at 1500 Hz. (2)
3. WFM = already-demodulated audio on DFR_WFM slot 0, meter from the FPGA level side channel; DV =
   discriminator to DDX_DVI, audio back on DDR_DVO slot 0. (3)
4. Words 50 / 51 / 52: bytes 2 / 1 are levels (byte / 255) of beep / side tone per output; byte 0 laws;
   which mixer each feeds; beep before the AF law, gated by word 01 bit 12. (4)
5. Word 43: bits 14..8, 300 + 5 x field Hz; side tone and CW auto tune only. (5)
6. Word 27: linear amplitude factor (x 312.243 audio, x 3122.43 meter); only byte 1. (6)
7. Word 01: every tested bit (bits 2 and 5 seen but not decoded; bit 4 has no reader). (7)
8. Word 23 table, AGC attack / hang / release, AGC-off bit 8, restart bit 9, every bit of word 00. (8)
9. Words 24, 25, 46 field layouts and tables. (9)
10. Status: 10-word reply block; class 1, 2, 0 layouts; class 9 = bit 31 of class 1. (10)
11. Transmit flag / DAC sequence, TX stream slot order and scaling, words 58 / 59 laws. (11)
12. Output mixer and the streams, word 02 bits 9..8 and AFOS. (12)
13. Opcode 7E and every unknown opcode: ignored without any effect. (13)

## Still open: needs the radio or the main-CPU side

- The frame rate behind "block = 4 frames" (every time in ms here assumes 48 kHz frames).
- Which of the two design routines of word 20 bit 23 is SHARP; what bit 10 of word 21 is on the CPU side.
- RF gain: whether the CPU lifts the meter floor itself (the DSP only attenuates and does not
  compensate that part); the 0.5 dB step and the 30 dB pad against the real part.
- S-meter absolute calibration (the stage gains in front of loop B were not followed).
- Side-band sign of the TX I / Q pair; absolute TX level (CW carrier = 0.268 of full scale) against power.
- What the FPGA really puts into the low bytes (level nibbles on DFR_RXIF, 0xFF on DFR_WFM).
- Which IC301 channel (DAX_DET2 slot 0 / 1 = words 52 / 51) is USB audio and which Bluetooth; which
  source each word-01 enable bit other than 11 / 12 switches.
- Whether ICOM's CPU sends transmit as bit 23 = 1, bit 22 = 0, bit 4 = PTT, bit 16 = key, bit 21 = side tone.
- Not read in the code: words 57, 61, 62 (VOX, tone, TX audio settings), 40 (use of the value), 10, 12,
  30, 31, 45 / 48, 47, 6B, 70, 71; class A's value; class-0 bit 13; word 01 bits 2 and 5; word 00 bits
  10, 5, 3, 0 in detail; the notch's 5 Hz scale (rests on fs = 48 kHz and one hand-evaluated set).

## Corrections that CONTRACT.md / CONVERTERS.md / dsp_rx.asm should make

Documents:
1. CONVERTERS.md 2.3 item 4 and wherever "the word table is at 0xB2C02 + opcode" is said: the HANDLER
   table is DM 0xB2AFA + opcode; the stored words are a packed block at 0xB2C02 (table in section 0;
   word 22 is b2c0c, word 23 b2c0d, word 50 b2c1e, word 01 b2c03). The word-00 handler is `12636d`
   (`126306` is the DAC / ADC power routine run from the main loop), the word-02 handler `126415`.
2. CONVERTERS.md 2.2 rows 1, 3, 5: TXFS / RXATTS / RXTHRUS are also written by the word-00 handler
   (`126391..126397`); one attenuator step = 0.5 dB, the value comes from the level loop and is never
   below `(255 - RF gain) x 0.48235`; PSVS (FLAG0) low = all outputs zeroed.
3. CONTRACT.md 5.1: settled, dsp_rx is right (RX = bits 15..8). Add: byte 0 is not a constant.
   Table 1.3 row 22: ICOM treats RX 0D and every unknown code as SSB (dsp_rx mutes them: our choice).
4. CONTRACT.md 5.2 / 4.7: settled as written; add bit 23 (other shape), bit 22 (mirror) of word 20,
   bits 9 (mirror) / 10 of word 21, W >= 40 form, the three FM filters (W <= 23, <= 29, else).
5. CONTRACT.md 5.3: WFM is not FM on the IF stream (keep it muted until DFR_WFM slot 0 is handled:
   three filters, x 2); DV audio comes back from the DV DSP.
6. CONTRACT.md 5.4 / 4.4: levels, byte / 255, for words 50, 51 and 52 alike; beep = 2.1 x sine x level,
   added BEFORE the AF law, switched by word 01 bit 12; side tone x 0.7, keyed by word 00 bit 21.
   4.3: ICOM's AF law is `0.03 x + 1.8 x^3` up to 187, linear above, x 3.0 (route 1) or 4.11, clip at
   0.9615 (0.7026 route 1); AF 0 and 1 silent. Word 51 byte 0 is a dB law that never mutes.
7. CONTRACT.md 5.5: word 43 = bits 14..8, 300 + 5 x field (fix `dsp_mock.md` lines 138 / 159).
8. CONTRACT.md 5.6 / 4.6: no unity in ICOM's code; 0x4A = 1.0 stays our calibration choice.
9. CONTRACT.md 5.7 / 4.2: ICOM's tones DO continue during hold (dsp_rx is right). Gate ramp is 10 ms up /
   5 ms down; after hold 10 ms silence + 10 ms fade-in; the meter is also 0 with AGC off.
10. CONTRACT.md 4.5: ICOM's RF gain is the step attenuator (up to 61.5 dB in front of the ADC), not a
    limit on the AGC gain. Without the attenuator the nearest equivalent is an input attenuation of
    `0.5 dB x trunc((255 - rr) x 0.48235)` in front of AGC and meter.
11. CONTRACT.md 4.8 / 1.4: slope 103.68 per decade = 5.184 steps per dB; AM has noise words too;
    noise value = threshold count x 2.2 (FM) / 1.1 (AM) per 2 ms with a sequence byte; class 9 = bit 31,
    from the low byte of DFR_WFM slot 0; a reply is a block of ten words.
12. CONTRACT.md 1.3 row 02 / 1.4 AFOS: only bits 9..8 = 1 runs the speaker amplifier (AFOS high);
    0, 2, 3 keep it shut down. Bits 3..0 are not read by the DSP.
13. `dsp_mock.md` 10.1: word 20 is 9 + 9 bits; word 25 uses bits 9..0 only.

dsp_rx.asm (receive):
1. Mask the low 8 bits of every input word (they carry side channels); overload bit 31 from the DFR_WFM
   low byte.
2. AGC: index = word 23 bits 3..0 with a = 4.0e-5 / T, b = 1.47e-6 / T per 1 / 12000 s; 40 ms hang
   (none in CW); AGC off = word 00 bit 8 clear (fixed gain, meter 0); bit 9 = restart with 3 ms mute.
3. Word 01: bit 12 switches the tones into the speaker; ramp 10 / 5 ms; hold release 10 + 10 ms; honour
   word 00 bit 7 (hold without effect) if the 6B mode is ever used.
4. Beep before the AF factor; AF law per document item 6; word 44 bits 15..8 != 0 = 2 ms click.
5. Word 21: bit 9 = mirrored pass band; word 20 bit 22 likewise (already used as "normal").
6. Word 25 magnitude = bits 9..0, clamp 1020; word 24 depth d > 9 must not be used; word 46 bits 3..0.
7. AFOS from word 02 bits 9..8 == 1.
8. Our extension opcode 7E is safe: ICOM's program drops it. (70 and 71 are taken; 72..7F are free.)

Transmit (for dsp_trx): word 00 bit 23 without bit 22; output ramp on bit 4; CW carrier on bit 16; side
tone on bit 21; I on slot 0, Q on slot 1 of SPORT2 A at zero IF, x 0.708, 24 bits; mic gain byte / 128;
monitor byte / 255 x 2; TXFS is dropped by the first receive block, not by the handler.
