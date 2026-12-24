# CW keyer: KEY jack, keyer, side tone, practice mode (design + first version)

Status 2026-12-09: **design + diag first version (practice only). TX is BANNED: nothing here transmits.**
Code: `main/diag/cw_keyer.[ch]` (portable keyer core, meant to move unchanged into `main/firmware/rtcore/`), `main/diag/m_cw.[ch]`
(diag module: sampling, side tone, console, settings file), `main/diag/m_cw_rows.h` (test row `cwkeyer`),
one call each in `main/diag/main.c` / `main/diag/plat.c` / `main/diag/tests.c`, `mif_set_tone_level()` in `main/diag/m_ifdsp.[ch]`.
Tests: `main/diag/host/run_cw_tests.sh` (host unit tests, Docker gcc:13), `emu/diag/test_m_cw.py` (emulator rig).
`main/firmware/` is still the M0 skeleton (no receiver, no DSP link), so the first version lives in diag (task rule).

Evidence tags as elsewhere: [SM pNN] = service manual page (read with `tools/smview.sh`), [RE] = stock firmware
decompilation (local RE notes, not published), [I] = `dsp/ICOM_FINDINGS.md`, [EMU] = emulation only.

---

## 1. Hardware (verified in the service manual)

### 1.1 KEY jack and the path to the CPU

| Item | Fact | Source |
|---|---|---|
| Jack | J51 `[KEY]`, 3.5 mm stereo, CONNECT board. **Tip = DOT** (also the straight key), **ring = DASH**, sleeve = ground. The tip contact has a switch contact, not connected (×). | [SM p88] crop `out/sm/p88_20_360_440_160_250-88.png` |
| Jack filtering | EP51 / EP52 ferrite beads MMZ1608Y102BT in series, C51 / C52 0.01 µF to ground at the jack | [SM p88] |
| To MAIN | CONNECT J1 pin 8 DOT, pin 9 DASH (pin 13 KEY and 14 START are the TUNER jack) -> MAIN J52 pin 7 DOT, pin 6 DASH | [SM p88], [SM p80] |
| Protection / pull-up | MAIN 1/8 (CONNECT sheet): dual diode D151 (DOT) / D152 (DASH), LRB706F; pull-ups R151 / R152 2.2 kΩ to **3R3V**; series R153 / R154 2.2 kΩ -> nets **SKYS** (dot) / **DSHK** (dash). Drawn: one diode from ground to the node, one between the node and the jack line (cathode toward the jack): a closed contact pulls the node to about one diode drop; the jack line is not driven by the radio. | [SM p80] crops `p80_30_620_660_200_300`, `p80_470_690_160_70_600` |
| Filter at the CPU | C803 0.01 µF on SKYS, C802 0.01 µF on DSHK (C801 0.1 µF on BTVIN_) to ground: with the 2.2 kΩ series resistor a 22 µs RC. **No contact debounce in hardware** (µs, not ms): debounce is software. | [SM p85] crop `p85_220_620_340_110_300` |
| CPU pins | **SKYS = ball AB19, P1_12 = AN4; DSHK = ball Y18, P1_13 = AN5** of the main CPU (RZ/A1H ADC). | [SM p85] word positions (label / ball / port rows 241-248 pt) |
| Sub-CPU / DSP | **Neither.** SKYS / DSHK go only to the main CPU (MAIN 8/8 sheet, analog group with PHOTOL, IDL, FORL, REFL, MUDL, BTVIN). The sub-CPU protocol has no key bits (`sub/subfw/PROTOCOL.md`: "Not on the sub-CPU at all ... PTT / SEND / key jacks"). The IF-DSP only gets keying as command-word bits from the main CPU. | [SM p85], [SM p77 block diagram: SKYS/DASHK into the main-CPU "A/D port IN"] |
| Levels | 10-bit ADC: closed < 373, open ≥ 920 (≈ 3.0 V of 3.3 V). Between them stock decodes **four resistor-ladder levels** (412-514, 576-669, 700-781, 809-880) on each line: an external keypad on the KEY jack (stock: keyer memory buttons). | [RE] `FUN_2008de40` |

Docs cross-check: `docs/HW_INVENTORY.md` row "KEY jack" (SKYS AN4 P1_12, DSHK AN5 P1_13, <373 / ≥920, FUN_2008de40)
agrees. `docs/UI_PHYSICAL_KEYS.md` row 22 says "SKYS/DSHK AN4/AN5, EKEY": **EKEY is not the morse key** - it is the
TUNER jack's KEY line (J52 pin 2 "KEY" -> D161 / R162 -> inverter IC161 SN74LVC3G04 -> EKEY, P4_13) [SM p80 right part,
crop `p80_640_600_460_200_250`], used by an external antenna tuner (AH-705) - a naming trap worth keeping in mind.
`docs/PROBES.md` has no key probe; `main/diag/t_adc.c` `t_jacks` reads AN4 / AN5 (display only).

### 1.2 Mic connector

J251 `[MIC]` (MAIN 2/8 IF-DSP sheet) [SM p81, crop `p81_790_105_400_130_250`]: mic audio with bias, **PTT detected as
a DC change on the mic line** (Q251 "PTT CTRL" in the block diagram [SM p77], net MICPTT -> P5_5, ball C10 [SM p85]),
and the UP / DN keys as a resistor ladder on MUDL (AN6) per `main/diag/t_adc.c` / [SM p81] net list (the MUDL path from the
jack pin was not traced to the end). **No separate CW key line.** Stock can use the mic UP / DN keys as a paddle
("mic up/down keyer"): `FUN_2005fd28` merges bits of `DAT_200601f8+4` into the paddle byte when setting `+0x6b6` is 1
or 2 [RE, inferred - the setting name is from the ICOM manual, not from the code].

### 1.3 Stock firmware (how ICOM reads the key)

- `FUN_2008de40` [RE]: reads the two AN4 / AN5 results (ADC data block `+0x50`), classifies each (closed / 4 keypad
  levels / open / undefined), **debounce = two equal consecutive samples** (bytes `[0]/[1]` -> `[6]/[7]`); the keypad
  class is re-evaluated only every 4th call. Called from `FUN_2008e118`, the input group of the operate main loop
  `FUN_200d4f00`, which runs one pass each time a tick counter (`DAT_200d5778`) reached 2 - **the keyer runs in the
  main loop paced by a timer tick, not in an interrupt**. The tick period was not traced (open, 11).
- `FUN_2008dd18` / `FUN_2008de0c`: the debounced dot / dash for the keyer, with a source select (setting `>> 4`).
- `FUN_2005fe7c` (same main loop) = the keyer; `FUN_2005fd28` builds the paddle byte (bit 7 dot / tip, bit 6 dash only
  when `+0x6b5` != 0), `FUN_2005fc30` applies **paddle reverse** (`+0x6b4`: swaps bits 7 / 6) and the **key type**
  `+0x6b5` (0 straight: tip only; 1 bug: dash by hand; 2 paddle) [RE, field meanings inferred from the bit logic +
  the ICOM manual's KEYER menu: key type, paddle polarity, dot/dash ratio, rise time, mic up/down keyer].
- Side tone [I sections 4.1, 4.3, 5, 8]: IF-DSP **word 00 bit 21** = key for the SIDE TONE (envelope with rise time from
  word 22 bits 5..4 = 2 / 4 / 6 / 8 ms), **word 43 bits 14..8** = pitch 300 + 5 × field Hz (same value is the CW pitch
  reference), **word 50 / 51 / 52 byte 1** = side-tone level per output (× 0.7 / 255), mixed BEFORE the AF level law,
  switched by word 01 bit 12, **not gated by transmit** (so it sounds in receive too: practice / break-in-off monitor).
  Word 00 bit 16 is the key of the transmit carrier. Whether ICOM's CPU really sends bit 21 in receive for practice
  is open [I "Still open"].

---

## 2. Input sampling and debounce

- **Product (RT-core):** the OSTM0 1 kHz IRQ of `docs/PRODUCT_FW_PLAN.md` 2.4 samples AN4 / AN5 (two single
  conversions, ~6 µs each at CKS 2 [EMU model timing], or one 1-4 group scan started by the tick and read on the next),
  classifies them with the stock thresholds, runs `cw_step()` and, for transmit, the TX state machine (6). Everything is
  in the IRQ: no main-loop latency between the paddle and the key.
- **Debounce:** time based, per line: a change counts once the raw level was stable `cwdebounce` ms (0..10, default 2).
  Independent of the sample rate. A keypad / undefined level keeps the line's last state (a moving contact passes the
  undefined band). Press AND release are delayed by the same amount, so element timing is unaffected.
- **Closed at start:** a line that reads closed when the keyer starts (power-up, `cw on`, a mode change) is ignored
  until it has been seen open once. Protects against a mono plug in the jack (ring = sleeve -> endless dashes) and a
  key held down at power-up. Shown in `cw status`.
- **diag first version:** no timer IRQ exists in diag; `m_cw_sample()` runs from `bg_poll()` at most once per ms
  (microsecond clock from the PMU cycle counter). `cw status` reports the largest gap between two samples. Emulator:
  ~1.4 kHz, largest gap 2.2 ms [EMU]; live :8099 during console commands up to 27.7 ms.
  **Zero cost while off:** bg_poll calls `m_cw_sample()` only while the flag `cw_sampling` is set (`cw on`); no ADC
  conversion, no SD access and no main-loop work happens before the first `cw` line (`\OPEN705\CW.CFG` is read then).
  Reason (2026-12-09, after the 08L merge): an unconditional call in bg_poll (a few instructions per pass) was enough to
  change the emulated timing of `m_lftime/fw_eczas_sync` (a frame decoded as 2042 with 3 repaired symbols, one more
  "waits for agreement"). That test is timing-sensitive by itself: with the unconditional call it passed or failed
  with the length of the build id. With the flag it passes for both ids tried.

## 3. Keyer modes and timing

Core: `main/diag/cw_keyer.c`, no hardware, no globals; time in µs; element ends are **absolute deadlines** (a late sample
processes every phase that ended; no drift; host test `late`: 7 ms sampling, 20th dot still on the 2u grid).

| Setting | Range | Default | Meaning |
|---|---|---|---|
| mode | straight, bug, iambic-a, iambic-b, ultimatic | iambic-b | |
| speed | 5..50 WPM, step 1 | 20 | PARIS: dot unit u = 1200 / wpm ms |
| weight | 25..75 %, step 1 | 50 | dot mark = u × w / 50; every space after an element = 2u − dot mark |
| ratio | 2.8..4.5, step 0.1 (stored 28..45) | 3.0 | dash mark = u × ratio + (dot mark − u) (ICOM's "dot/dash ratio") |
| reverse | off / on | off | paddle reverse (paddle modes) |
| dot memory / dash memory | off / on | on / on | below; ultimatic always remembers |
| debounce | 0..10 ms | 2 | section 2 |

Definitions (tested in `main/diag/host/cw_keyer_test.c`):
- **Straight:** key = tip, debounced. The ring is ignored (stock: key type 0 uses bit 7 only).
- **Bug:** dot paddle = automatic dots (repeat while held, each completed); dash paddle = key by hand for as long as held.
- **Iambic:** from idle the first closed paddle starts at once (both in one sample: dot first). The paddles are watched
  for the whole element period (mark + following space). The OPPOSITE element is latched when its paddle is **newly
  closed** during the period and its memory is on (A and B), or **closed at any time** during the period (B only:
  Curtis B). At the end of the space: latched -> opposite; both closed -> opposite (alternation); else the closed
  paddle; else idle. Result: a squeeze released during an element ends after it in **A** (".-"), gives one more
  opposite element in **B** (".-.") - host test `squeeze` at 13 / 20 / 30 / 45 WPM, emulator test `iambic_ab`.
- **Ultimatic** (John Kaye, W6SRY, QST February 1953 and April 1955): a closing paddle promises one element of its
  own type, in the order the contacts happened, one promise per type at a time, so the dot / dash memory switches do
  not apply here (the memories are the mode). With nothing promised the element just sent repeats while its paddle
  stays closed; releasing one paddle reverts to the other. Host test `ultimatic`, row test `cwkeyer` in `main/diag/m_cw.c`.
- Character / word spacing is the operator's (no automatic character space; possible later setting).
- Later: Farnsworth spacing, automatic character space, "key-down limit" (TX: 6).

## 4. Side tone

### 4.1 What the DSPs do with the stock words

| Path | ICOM's IF-DSP program | our IF-DSP 22B (radio now, TX_ENABLE 0) | our 23A / 23B (TX_ENABLE 1, simulation) |
|---|---|---|---|
| word 00 bit 21 + word 43 + word 50 byte 1 (shaped side tone) | yes [I 4.1] | **no**: `tx_stone` runs only with TX_ENABLE = 1; TONE_ST stays 0.0 (`dsp/src/dsp_rx.asm` hook contract, `src/tx.inc` `tx_stone`) | yes, also in receive |
| word 44 beep (on / off, 10 Hz steps, level word 50 byte 2) | yes [I 4.2] | yes (`c_beep`) | yes |
| main-CPU receive guard | **refuses word 00 bit 21** (`main/diag/m_ifdsp.c` `mif_allowed`: mask 0x00B98418; `main/probes/audio_common/dsplink.c` allows it) | | |

Owner rule 2026-12-09: no ICOM code runs; the radio runs IF-DSP 22B. So the only side tone that works on the
radio today is the **beep oscillator, word 44** - the diag first version uses it:
- key down: `44 tt 00 00`, tt = pitch / 10 (pitch 300..900 Hz in 10 Hz steps); key up: `44 00 00 00` (1.25 ms fade
  [I 4.2]). Attack is instant (no ramp: a soft click at each key-down) - acceptable for practice, not for later.
- level: words 50 / 52 bytes 2, 1 × `cwlevel` % (`mif_set_tone_level`, only while practice runs; 100 % again on
  `cw off`). The beep is added before the AF law, so the side tone follows the AF knob (as stock's beep).
- words go through the receiver's own link (`mif_raw`, receive guard) from the main loop only (bg_poll can run inside
  a link transfer). Emulator: side-tone lag max 1.0 ms, mean 0.95 ms with an idle main loop [EMU]; with the RADIO page
  and scope frames the main loop is slower: measure on the radio (`cw status`: lag max / mean) - open 11.

### 4.2 DSP change for the IF-DSP agent (specification)

1. Make the side-tone generator independent of TX_ENABLE: run `tx_stone` (word 00 bit 21 key, word 43 pitch 300 + 5 ×
   bits 14..8 Hz, word 50 / 51 / 52 byte 1 level × 0.7 / 255, envelope steps of word 22 bits 5..4 = 2 / 4 / 6 / 8 ms,
   class-0 bit 25) in **every** variant, receive included, with the tone vector switched by word 01 bit 12 as today.
   Nothing else of `tx.inc` may run with TX_ENABLE = 0 (no TXREQ, no DAC words, no TXFS). Bit 21 must stay a side-tone
   key only while bit 23 is clear; in 23A / 23B "bit 21 in an audio mode = tune carrier" applies only while
   transmitting (bit 23) - keep it that way and add a test that bit 21 in receive never touches DFX_TXIF / TXFS.
2. Report it in the identity / capability word (e.g. a "side tone in receive" bit next to TX_ENABLE in `FE 4F`), so the
   CPU can choose word 00 bit 21 or fall back to word 44.
3. Tests: tone at the pitch of word 43 on the speaker slot; rise / fall per word 22 bits 5..4; level per byte 1;
   silence with bit 21 clear; no transmit side effect.
4. CPU side (after 1-3, an owner decision because it touches the TX guard): `mif_allowed` lets word 00 bit 21 through
   **only with bit 23 clear and only to a program that reports the capability**; `m_cw` then keys bit 21 in the
   receiver's word 00 (block value + bit, the block itself unchanged) and sends word 43 with the side-tone pitch
   (note: word 43 is also the CW auto-tune reference; the product should keep ONE CW pitch setting for BFO + side
   tone, as ICOM does).

## 5. QSK / semi break-in (later, with TX)

- Settings: break-in off / semi / full (QSK); semi break-in delay 2.0..13.0 dots (ICOM-like, step 0.1; stored 20..130),
  default 7.5; key-down-to-RF delay (the T/R switching time of the relays / PIN switches, measured on the radio, not a
  setting), TX rise time 2 / 4 / 6 / 8 ms (word 22 bits 5..4).
- Semi: first key-down -> TX state machine "keyed" request; RF appears after the T/R delay (the first element is
  delayed, not shortened: the keyer's element queue is held while the sequencer switches); TX held until no key-down
  for the delay; then RX.
- Full QSK: RX between elements; needs the RX/TX switching time on the real hardware (PIN diodes / relays per band,
  SM p93-95) - open, may be impossible on bands with relay switching.
- While banned: break-in is "off" and only the side tone sounds.

## 6. TX path (only through the RT-core TX state machine)

- The keyer output becomes a **request** to `rtcore/tx.c` (M2), never a GPIO or DSP word by itself. The state machine
  owns: the ban flag (RT-core constant / Service setting, no API), band edges (630 m lowest), the PTT lease + heartbeat
  (≤ 1000 ms; for CW the keyer is inside the RT-core, so the heartbeat is the app's "CW armed" lease), interlocks
  (VD, THML, SWR, Id, PLL unlock, sub-CPU keep-alive), the TX timeout and a **key-down limit** (continuous key down
  > 30 s = stuck key -> unkey + fault).
- Words: word 00 bit 23 (transmit) + bit 16 (CW key) from the state machine; bit 21 (side tone) from the keyer while
  break-in is off or for the monitor. The receive guard is relaxed only inside `tx.c`.
- **Key-word timing (product v21):** the keyer's edges are time-stamped in the 1 kHz IRQ (`cw.c`), and since v21 the same IRQ also
  SENDS the due key word (`tx.c cw_pump`, from `tx_irq`): word 00 with / without bit 16 at the edge's tick (+ the break-in delay,
  the spacing kept). It stands back only while the main loop is inside an IF-DSP link transfer of its own (`tx_link_main`: `put()`,
  the debug-word reads of the 200 ms refresh / monitor, `rx_cw_level`, `rx restart`) or a reply waits (HSK0 high); the main loop's
  pump (`rtcore_poll`, `tx_poll`, the UI's `api_sample`) then sends it at its next call. Before v21 only the main loop sent the
  words: its passes and the UI draws left 2..9 ms between calls, every element 52..70 ms instead of 60 at 20 wpm (fw-tx/breakin
  failed with 70.3 ms; it depended on the boot timing). `tx status`: "CW keys n (m by the timer)". The emulator's GIC model
  (`emu/fw/gicfw.py`) takes a pending tick at the next cycle-counter read instead of only between execution chunks (a busy wait
  of one chunk held it back by up to 5 ms; silicon takes it within microseconds).
- diag: `m_cw.h` has a hook `cw_tx_hook(down)`, called only when registered AND `tx_armed`. **Nothing in diag registers
  it**; the TX ban stands and m_txmod (ICOM-chain TX) is not connected to the KEY jack. While the key is down the
  screen shows **"TX disabled - practice"** (RADIO message line via `rad_say`, status line via `ui_status`).

## 7. Memory keyer (later)

- 8 message slots of up to 70 characters (`cwmsg1..8=` text; `*` = contest serial, `^` = serial incremented after
  sending), serial number 1..9999 with cut numbers (0 -> T, 9 -> N, optional), repeat interval 1..60 s.
- Sent by the same element generator (text -> elements), so timing, side tone and TX gating are identical; any paddle
  press aborts a message.
- Triggers: touch buttons, and the **external keypad on the KEY jack** (the four ladder levels of 1.1; `m_cw` counts
  level changes already). Which level is which button and the ladder resistor values need a check with an ICOM
  keypad (open 11).

## 8. Settings (EEPROM set + MENU)

Product: stored in the open705 EEPROM block (`docs/EEPROM_SETTINGS_NOTES.md` 3: `key=value` lines; owner decision D3:
EEPROM only). diag: `\OPEN705\CW.CFG` (same keys, written atomically by `cw save`: CW.TMP, read back, CW.BAK).
MENU group **"CW / Keyer"**, editors per the menu's kinds (K_ENUM list, K_INT range + step, K_BOOL):

| Key | Menu label | Editor | Values | Default |
|---|---|---|---|---|
| `cwmode` | Key type | enum | `straight` Straight, `bug` Bug, `iambic-a` Paddle iambic A, `iambic-b` Paddle iambic B, `ultimatic` Paddle ultimatic | iambic-b |
| `cwwpm` | Speed | int | 5..50 WPM, step 1 | 20 |
| `cwweight` | Weight | int | 25..75 %, step 1 | 50 |
| `cwratio` | Dot/dash ratio | int (shown /10) | 28..45 = 1:1:2.8..1:1:4.5, step 1 | 30 |
| `cwrev` | Paddle polarity | enum | `0` Normal, `1` Reverse | 0 |
| `cwdotmem` | Dot memory | bool | 0 / 1 | 1 |
| `cwdashmem` | Dash memory | bool | 0 / 1 | 1 |
| `cwdebounce` | Debounce | int | 0..10 ms, step 1 | 2 |
| `cwpitch` | Side tone pitch | int | 300..900 Hz, step 10 (beep path; 5 with the word-43 path) | 600 |
| `cwlevel` | Side tone level | int | 0..100 %, step 1 | 60 |
| `cwecho` | Show sent text | bool | 0 / 1 | 0 |
| `cwpractice` | Practice at power-on | bool | 0 / 1 | 0 (product only; diag stores it but never starts practice by itself) |
| `cwrise` (later) | Rise time | enum | 2, 4, 6, 8 ms (word 22 bits 5..4) | 4 |
| `cwbkin` (later) | Break-in | enum | `off`, `semi`, `full` | off |
| `cwbkdelay` (later) | Break-in delay | int | 20..130 = 2.0..13.0 dots | 75 |
| `cwmic` (later) | Mic UP/DN keyer | enum | `off`, `paddle`, `straight` (stock +0x6b6 = 1 / 2, inferred) | off |
| `cwmsg1`..`cwmsg8` (later) | Messages | text | up to 70 characters | empty |

"Transmit" stays a read-only line "TX disabled - practice" while the ban stands.

## 9. CW decoder hooks

- **Sent text:** decoded from the keyer's own key output (`cw_dec_feed()` in `cw_keyer.c`: mark > 2u = dash, key-up
  > 2u ends a character, > 5u a word; u = the keyer's unit). No DSP needed. diag: `cw text`, `cw status`, `cw echo on`
  (console). Product: a "sent" line in the CW screen, and the same characters into the QSO log / memory-keyer editor.
- **Received text:** `main/digi/`'s CW decoders on the receive IQ / audio stream (M3). While the key is down (practice or
  TX), the decoder's input should be marked "own transmission" so it does not decode the side tone (the side tone is
  mixed only into the speaker outputs, not into DCX_FMT / IQ, per [I 4.3]: mixers 0..2 only; check with the M3 stream).
- Hook API (product): `cw_event(kind, data)` from the RT-core to the app ring: KEY_DOWN / KEY_UP with timestamps,
  CHAR_SENT(c), KEYPAD(n); the app decides what to show.

## 10. diag first version: what exists

Console `cw` (not ended by / does not end module RADIO):

    cw on | off | status | text [clear] | adc | save | load
    cw mode straight|bug|iambic-a|iambic-b | wpm 5..50 | weight 25..75 | ratio 2.8..4.5 | reverse on|off
    cw mem dot|dash on|off | debounce 0..10 | pitch 300..900 | level 0..100 | echo on|off | boot on|off

Practice: `radio on 7030000 cw` (or `ifdsp on ... cw`) then `cw on`; key -> side tone (word 44) through the running
receiver; receiver off -> keyer runs, no side tone, said so. Test row `run cwkeyer` (keyer core on the target CPU,
simulated time; TF_NOAUTO: `run all` keeps its row count).

Tests:
- `main/diag/host/run_cw_tests.sh`: 10 groups, 369 checks, ASan + UBSan, **10/10 pass**: speeds (5, 13, 20, 35, 50 WPM,
  A and B: dot = u, dash = 3u, start grid without drift), squeeze A / B (13, 20, 30, 45 WPM; "C" held squeeze),
  dot / dash memory on / off, weight / ratio, bug, straight with contact bounce, reverse, closed-at-start block,
  late sampling, ADC classes, decoder ("CQ DE SP6", "H5" from paddles).
- `emu/diag/test_m_cw.py` (rig with modelled key lines AN4 / AN5 and the dsprig IF-DSP): **6/6 pass** [EMU]: `row`,
  `no_receiver`, `sidetone` (20 WPM: 10 beeps 58.6-60.8 ms, period 119.6-120.7 ms, word 44 3C, word 50 level × 60 %,
  restored on `cw off`, no TX word), `iambic_ab` (A ".-", B ".-.", straight 249.5 ms for a 250 ms press, ring ignored),
  `settings`, `blocked_line`.

## 11. Open questions (need the radio or more RE)

1. KEY jack levels on the real radio: AN4 / AN5 open and closed values with a real key / paddle (expect ~1023 / <100);
   the diode drop makes "closed" ≈ 0.3-0.6 V -> 90..190 counts. `cw adc` shows them.
2. Contact bounce of the owner's key / paddle: is 2 ms enough? (`cw debounce`.)
3. The external keypad: ladder resistor values and level -> button mapping (needs an ICOM keypad or its schematic).
4. Side-tone lag on the radio with the RADIO page + scope running (`cw status` lag max / mean; the diag main loop has
   scope frames of several ms). If it is audible: send the side-tone words from inside the scope frame reader's
   bg_poll gaps (needs a link-busy flag in m_ifdsp) or wait for the OSTM tick of the product.
5. Stock keyer tick period (`DAT_200d5778` increment) and the stock speed / ratio tables (not traced).
6. Whether ICOM's CPU sends word 00 bit 21 in receive (practice) - [I] open; irrelevant once our DSP does 4.2.
7. The mic UP / DN keyer (`+0x6b6`): which ladder levels are dot / dash.
8. T/R switching times per band for semi break-in / QSK (only with TX allowed).
