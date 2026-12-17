# Module RADIO: the operator application (diag 0.7)

Files: `m_radio.c`, `m_radio.h`. Tests: `emu/diag/test_m_radio.py` (suite `diag-m_radio`). Console `radio ...`. LCD page RADIO.

State 2026-12-08: **emulator only**. Not yet run on :8099 or on the radio.

**RECEIVE ONLY.** RADIO controls the receiver through the receiver module (`mif_*`, m_ifdsp.c). That module's receive guard is
the only way a word reaches the IF-DSP. The front end goes through `rfp_*` (rf_path.c: receive frames only) and the FPGA
source through m_boot.c. The file has no transmit function and calls none. The page's TX button only shows
"TX disabled" (test `tx_disabled` also checks the source for transmit identifiers). Every transmit guard of the image is
unchanged.

## 0. Operator UI 0.8 (phase 1 of docs/UI_DESIGN.md) - supersedes the page layout of section 1

The page is `m_radio_ui.c` and uses the whole screen. ui.c draws no title, status line or diag strip on it, and every touch
goes to the page: RE-RUN ALL lives only on the diagnostic pages. Layout, top to bottom:
- status bar: VFO, band, mode, filter, AGC, PRE / ATT / NB / NR / MUTE flags, and "RX/-" (tap = "TX disabled");
- 7-segment frequency (tap a digit = tuning step 10 Hz .. 1 MHz, a bar marks it), "VFO A/B", "MHz";
- the other VFO and the step (5 s: a message);
- S-meter scale, bar with peak hold (1 s), and "S-meter Sx  >AF n  RF n  SQL n" (`>` = the knob function; a tap cycles it);
- ten keys, 92 x 58 / 62 px (about 18 x 12 mm), in two rows. Tap = the function shown on the key; hold 0.6 s = the dim
  "(..)" function.

| key | tap | hold |
|---|---|---|
| BAND | band grid (15 bands; tap = go; the band in use = its next stack register; header / BACK = back) | next stack register |
| MODE / FILTER / STEP | next | previous |
| MUTE | MUTE on / off | - |
| A/B | swap VFO A / B | A=B |
| AGC | FAST -> MID -> SLOW -> OFF | OFF |
| PRE/ATT | pre-amplifier | attenuator |
| NB/NR | NB | NR |
| MENU | menu | receiver off (on) |

With the receiver off, every key except MENU starts it.

Knobs:
- main dial: tune (`dialdiv` / menu "Dial speed");
- DIAL-B (AF/RF-SQL): adjusts the knob function. AF 1 per count, RF / SQL 4 per count; push cycles AF -> RF -> SQL; it
  goes back to AF after 10 s idle;
- DIAL-C (MULTI): band down / up, 4 counts per band; in the grid or the menu it moves the selection. MULTI push: STEP, or
  apply in an overlay.

Band stack registers: 3 per band, preset to phone / FT8 / CW. The register in use keeps the band's last frequency, mode and
filter.

Menu (left third = -, else +): Backlight (5..100 %, also the level m_power's power save returns to), Theme DAY / NIGHT
(red on black, backlight 10 %), Dial speed 1/1..1/8, AF limit, S-meter rate, Panel keys, USB audio, Receiver on / off,
Diagnostics (to the result pages), Transmit (DISABLED). AGC / RF / SQL / NB / NR are kept across RADIO's own restarts.

New RADIO.CFG keys (old ones unchanged): `night=0|1`, `bl=1..100`, `aflimit=1..255`, `agc=off|fast|mid|slow`, and `step=`
now also 100000 / 1000000. Tests: `vfo_ab`, `band_grid`, `digit_step`, `agc_nb_nr_knob`, `menu_theme`; the others were
adapted. Screenshots: `out/radio_ui_*.png`.

### 0.8C additions
- **Console lines and RADIO:**
  - Commands that change hardware RADIO depends on end it first, as before: `run`, `band` / `bpf` / `lpf` / `preamp` /
    `att` / `rfoff`, `tx`, `tx-arm`, `subflash`, `dv`, `wlan`, `gps`, `i2c`, `dbg`, `blmenu`, `peek`, `ntp`, `time`,
    `lftime`, `power`, `ic553`, `fpga`, `dsp`, `reboot`, `watch`, `bt`.
  - Exceptions: a second word `status` (read only), and `fpga dbg|opt|dcdc|adcreplay`, which need the running receiver.
  - Every other line keeps RADIO: `ver` / `version`, `log`, `report`, typos. Radio finding 2026-12-09: `version` ended the
    receiver.
  - `ifdsp`: status / smeter / words keep it; any other `ifdsp` line ends it, and the page stays with "RADIO off".
- **Panorama (phase 2 of docs/UI_DESIGN.md, emulator only):**
  - entry: MENU > Scope, `radio scope on|off|span|rate`;
  - only with our own IF-DSP program; word 6C, reply class C frames (UI_DESIGN.md 4); test `scope`.

### 0.8V: IF-DSP 23O / 23P (SPORT3 A drained: the microphone)

- Allow-list 23O dab908f7 (dsp_trxconv) / 23P f76ec319 (dsp_trx), 106068 bytes. TX pairs: OWN18T + 23O (first), 23M, 23K.
- `tx peek`:
  - the codec log result is printed raw (low 16 bits: bit 8 = the wait ran out, bit 4 = done, bit 5 = error);
  - new words E000004B (SPORT3 A words drained), 4C (SPCTL3 1 ms after the key) and 4D (SPCTL3 bits 31..26 ORed over all frames).
- The own_* tests run on the 23O pair.

### 0.8U: IF-DSP 23M / 23N (microphone path), the voice key, `tx tone on|off`

- Allow-list 23M c52ccd63 (dsp_trxconv) / 23N 85190440 (dsp_trx), 105780 bytes. TX pairs: OWN18T + 23M (first), and OWN18T + 23K
  (kept).
- Voice modes on the own chain (`tx mode usb|lsb|am|fm`): 7E 02 00 00 (normal TX sources, i.e. the microphone) before the key,
  as the product (main/firmware/rtcore/tx.c). USB gives the stock words 00800102 / 58000080 / 00800512 and MICBS 255.
- `tx tone on|off` while keyed in a voice mode: 7E 02 03 00 = the IF-DSP's internal 1 kHz test tone (0.25) as the TX source,
  7E 02 00 00 = back to normal. It is switched off at the un-key, and refused when not keyed or in carrier mode.
  `tx tone <Hz>` is still m_txmod's CPU tone.
- `tx peek` while keyed also prints E000001C..22:
  - the largest |IN_MIC| since the key / since power-up, as decimals;
  - the RXSP3B word count;
  - SPCTL3, SRU_DAT1, SRU_PBEN3;
  - the codec writes logged;
  - the codec log E0000023..49 decoded (reg = value: done / NAK / timeout; IC251 from entry 15).
  The key word is sent again every 4 words.
- Test m_rxtx `own_voice`; the own_* tests run on the 23M pair.

### 0.8T: IF-DSP 23K / 23L, the TX pair OWN18T + 23K, key-time debug words

- Allow-list 23K 2d8a136f (dsp_trxconv) and 23L 2aed5de7 (dsp_trx), 105144 bytes each. TX pair OWN18T + 23K; 23J is refused.
- 23K: the stock SPORT2 sequence, and a watchdog that counts only frames without progress. TXERR (E0000012 bit 24) still
  means transmit OFF.
- `tx peek` while keyed also prints E0000013..1B: SPCTL2 after the enable and 1 ms later, the words written in the first
  1 ms and since the key, the SRU readbacks, and the largest backlog / frames without progress. The key word 00800912 is
  sent again between them and at the end, so sampling keeps the key.
- Test m_rxtx `own_busy_link` checks the nine words in `tx peek` and the key words during it.

### 0.8S: the key holds (radio, DIAG08R + OWN18T + 23J: no RF, `tx peek` "word 00 sent last 00400902")

- Likely cause: RADIO's panorama kept the DSP posting 61-word scope frames during the take-over, and RADIO no longer reads
  them while the receiver is lent. mtx_dsp_word() read 16 words, then gave up (DL_E_BUSY after 2 ms), so the key words could
  be dropped unseen. The refresh re-sent the last word TAKEN, the take-over's 00400902.
- Fixes:
  - the panorama off (6C000000) before the own-chain take-over (RADIO resumes it 1 s after `tx off`);
  - mtx_dsp_word() drains a whole reply block (128 words, 500 us per word);
  - 7E050020 and both key words are checked: not taken = transmit OFF with the reason;
  - the refresh sends the WANTED key word (mtx_w00_want);
  - while keyed, a word 00 without bit 23 is BLOCKED unless stop() is un-keying (mtx_unkeying);
  - every word-00 attempt is logged (ms, word, taken / busy / BLOCKED). `tx peek` prints the log, then sends the key word
    again at once.
- Carrier sequence on the own chain (the DSP agent's list): the take-over block 020001A6, 13.., 210DD20A, 22040413,
  4221C222, 58000000, 01841650, 00400902; then 7E050020; 00800902; 4 ms; 00800912; refresh every 200 ms. Word 22 is never
  re-sent while keyed. Un-key: 00800902, 00400902, 7E050000.
- Test m_rxtx `own_busy_link` (a 61-word block after 7E050020 and after 00800902).

### 0.8R: IF-DSP 24C / 24D / 23I / 23J, the TX pair OWN18T + 23J, TXERR

- Allow-list: 24C 9603f532 / 24D c56bcd3c (receive) and 23I fed1971c / 23J adb9af12 (transmit), 104568 bytes each.
- TX pair: OWN18T + 23J. 23J fixes the keyed core stall: FS_BOTH, non-blocking TX writes, and TXERR ends the transmission
  after 10 ms of backlog. 23H / 23F are superseded.
- Debug word E0000012 = TXERR << 24 | TX words dropped, read with the new drv helper ifd_dbg_raw():
  - shown by `tx peek`;
  - asked every 200 ms while keyed on the own chain. TXERR means transmit OFF with "IF-DSP TXERR: TX SPORT stalled 10 ms
    (E0000012 ...)" and SCTXS low.
- Test m_rxtx `own_txerr`. own_chain / own_idle / own_takeover now run on the 23J pair.

### 0.8Q: own transmit chain fixes after the first radio test (2026-12-10, DIAG08P + OWN18T + 23H into the pad)

- **`tx` lines keep RADIO** (`tx`, `tx-arm` are no longer in RADIO's end list): `tx on` takes the running receiver over
  (mif_lend, no reload). While m_tx has it, m_radio_poll leaves the receiver alone (no retune, scope read, S-meter poll).
  Tests: m_radio `tx_keeps_radio`, m_rxtx `own_takeover`.
- **`tx on` from idle on the own pair** starts the pair as a receiver exactly as RADIO does (mif_start_with: FPGA + SHARC
  from RAM, the default block, six identities, 7E 00 polled, the operate block, tuned, released) and takes it over;
  `tx off` switches that receiver off again. The radio showed that the old path (m_tx_dsp_boot: one identity, then the
  stock words) keyed the RF side with an IF-DSP that answered nothing.
- **Never key with a silent DSP:** right before the take-over, 7E 00 is asked again (polled, mif_caps_now). No answer, or
  bit 1 (transmit) clear, means refused: no SCTXS, no word 00 with bit 23. Test m_rxtx `own_idle`.
- **`tx mindrive`** uses the caps read by start(), so 7E050020 goes out when bit 15 is present (the radio showed "no DSP part"
  because the transmit path had no caps).
- Rig: m_rxtx `pair_session` loads the pair from the card for real. The forged OWN18T stream (the real CRC / length) runs on
  the pin-level FPGA model with the behaviour of its working design. The real 23H runs on the SHARC model, which answers
  7E 00 the silicon way (queue_id).

### 0.8M: own transmit chain (emulator only), side tone, lost-word insurance

- **Allow-lists:** IF-DSP 23C / 23D (scope frames announced: no command word lost at a frame start), 23E / 23F (+ CW side
  tone in receive), 24A / 24B (the normal receive images: frame announce + side tone, TX inert, FE4F01E5; 24B = dsp_conv)
  and 23G / 23H (TX test images: + TX attenuation word 7E 05, FE4F81E7). Lengths and CRCs checked against out/ifdsp/radio.
- **Lost-word insurance (m_ifdsp put(), m_tx_dsp mtx_dsp_word()):** HSK0 high right after our word (in the 30 us gap; a
  reply needs W = 50 us) means a scope frame started under it. Programs before 23C lost such a word (a lost release word
  01xxxx50 latched "held"). The frame is read and the word sent once more. Counted in `ifdsp status` ("N sent again",
  mif_resent / mtx_resent). Test `word_resend`.
- **Capability query:** at every receiver start, only on our program, `7E 00 00 00` → `FE 4F vv cc`; the low 16 bits
  (vv cc) are kept (mif_dsp_caps). ICOM's program is never asked (it ignores opcode 7E anyway, CONTRACT.md 7). Bits used:
  1 transmit, 7 side tone in receive, 15 (top bit of vv) the TX attenuation word 7E 05.
- **7E 05 00 LL** (TX attenuation 0..60 dB): the receive guard lets it through only to our program reporting bit 15; every
  other 7E word stays refused. Test `txatt_23h`.
- **CW side tone of our IF-DSP:**
  - `ifdsp stone on|off` (OFF at every start, not stored: the owner decides; the line keeps RADIO).
  - With it on, our program running and cc bit 7, the receive guard lets word 00 bit 21 ALONE through (bit 23 and the
    rest of the transmit set never).
  - m_cw practice keys it instead of the beep (word 44); otherwise the beep as before. Turning it off while keyed
    takes bit 21 back.
  - Test `stone_23f`.
- **Own transmit chain (m_tx; owner 2026-12-09: no ICOM code):**
  - `tx on` keys only when the FPGA and IF-DSP sources are an allow-listed TX pair (m_boot.c tx_pairs: OWN18T 618af177 +
    23H eeb42580, lengths too; 23F is superseded). ICOM's images and every other pair are refused; so is a program whose 7E 00 cc lacks
    bit 1.
  - From the running receiver on that pair there is no reload; from idle m_tx_dsp_boot boots the pair from RAM.
  - Word 00 is sent again every 200 ms while keyed (23x ends a transmission 1.0 s after the last word 00).
  - `tx chain icom` (console only, never stored, announced at every start) keeps the stock sequence on ICOM's images
    for the emulation tests of it. The default is `own`.
  - All protections and `tx-arm` are unchanged.
  - Tests: m_rxtx `own_chain`, m_radio `rx_own18t` (23F receives as 23E; OWN18T loads as OWN18, no priming; the rig's
    own-FPGA model does not run the IF-DSP, so the pair is compared in two halves).
- **`tx mindrive on|off`:** the lowest RF power step (DRIV / POCV of power 0), plus the IF-DSP carrier 32 dB down
  (`7E 05 00 20`, set back to 0 at un-key). The DSP part is used only when the program reports bit 15 (23G / 23H).
- **`fpga aa aa002000|aa006000`:** our FPGA's DAC sample order for the FPGA agent's DAC-order test. Allowed only with our
  bitstream, the receiver on, and an IF-DSP reporting bit 15. AA is in `dsp word`'s refused set.

### 0.8L: supply readout, honest

- What the hardware measures (SM p94 / p93 / p86 / p85):
  - **Iin:** the BQ25703A input current IIN, through the existing gated charge-manager path (no new charger write, never the
    EEPROM calibration block). 50 mA steps; "--" when there is no source or the manager / ADC is not running.
  - **Ibat~:** the coarse IDCHG, on the battery alone.
  - **Vin:** the DC jack voltage (renamed from "Vd").
  - **Vd:** VDL, the PA supply, from the sub-CPU (the 330k/68k divider, as VIN).
- Meters Vin / Vd / Iin; binds `vin` / `vd` / `iin`; the status bar shows "13.8V Iin 0.40A".
- Test: `supply` (the emulator's charger model got an `iin_ma` input).
- **Waterfalls coloured by strength:**
  - colour map `classic` (black, dark blue, blue, cyan, green, yellow, orange, red, white), `mono` or `theme`; NIGHT always
    uses a red map;
  - mapped over the display range REF .. REF + 30/45/60/75 dB (`range=`, MENU > Scope); the 2D trace height uses the same range.
- **3D as a surface**, drawn back to front:
  - each line filled down to its baseline with a dark tint and outlined in its level colour, darkened with age;
  - 3-tap smoothing and linear interpolation between bins;
  - perspective with 0.85 geometric spacing and 60 % width at the back;
  - 12 lines;
  - 36 ms a frame in the emulator, ~14 frames/s. The scope may now draw for up to 2/3 of the time.
- IF-DSP 22C / 22D are in the allow-list.
- Test: `scope_look`.
- **Owner's MAIN feedback:**
  - the meter strip's left label is the meter's value;
  - ">AF" is replaced by the `knob` bind ("AF 22", lit after use);
  - a knob popup (POPUP.LAY: name, value, rounded bar) appears while AF/RF/SQL/PBT turn.
  - Tests: `meter_label`, `popup`.
- **Settings editor by type:** CHOICE window for enumerations, on/off and images; −/+ with auto-repeat for ranges (test
  `menu_theme`).
- **Allow-lists:** IF-DSP 23A/23B and FPGA OWN17/OWN17T added for RECEIVE use.
  - OWN17/17T set up the ADC themselves, so priming is skipped and `radio prime` is refused.
  - m_tx still refuses every SD-loaded image: transmit stays off; the TX enablement asked for is not done (the owner's TX ban).
- The needle physics run only while RADIO is on or shown. Running them all the time made the timing-sensitive `chrony_drift`
  test fail.
- **Night rule (`bootmute=`):**
  - The setting is MENU > Audio "Start muted", default ON.
  - ON: AF 0 + MUTE at power-on and at autostart, whatever af= / mute= say, also without a RADIO.CFG. cfg_apply() is the
    only place it happens.
  - OFF: the stored af= / mute= apply.
  - It is shown by `radio cfg` and saved with the menu.
  - Test: `bootmute`. Test sessions without card files reset AF 10 / unmuted after boot (test_m_radio.new(); `night=True` keeps
    the rule).
- **FPGA OWN18 (047e888d, 370173 B) / OWN18T (618af177, 386152 B):** in the allow-list; like OWN17, no ADC priming, and
  `radio prime` is refused.
- **`fpga dcdc`:**
  - accepts a7553815 (DCCLK1 64.512 MHz / 56 = 1.152 MHz, OWN18's reset default; DATASHEET_CHECK items 9–10);
  - on `ifdsp off`, mb_dcdc_restore() sends the image's default: a7553815 for OWN18/18T, a7553615 for OWN17 and older.
    a7000000 (static low = power save) caused the 478 Hz sidebands. Nothing is sent when the word is already at the default.
  - Tests: m_boot `fpga_dcdc`, `own18_allow`.
- text_rows() builds into a scratch buffer and copies it in one step, so a reader (the tests) never sees half-built rows.

### 0.8K: fonts, anti-aliasing, no flicker, scope speeds, wide spans

- **Fonts:** Nunito (OFL) at 4-bit alpha from FreeType at build time; descenders on the common baseline; tabular digits. The
  7-segment digits stay as `seg_*`.
- **Anti-aliased drawing** (`m_aa.c`), with an AA on/off switch. 3D frame time in the emulator: 23 ms with AA off, 30 ms with
  it on.
- **No flicker:** a RAM back buffer, and finished rectangles copied in one pass (`m_gfx.c`; test `noflicker`).
- **Scope:** a smoothed live trace; history lines at a SPEED, each the average or peak of its frames; 14 3D lines coloured by
  level.
- **Wide spans:** codes 4..8, with bins and edges at fs; up to code 5 above 25 MHz. IF-DSP 22A/22B and FPGA OWN15 are in the
  allow-lists.
- **Scope strip bug from 08I** ("needs our IF-DSP" while 21D ran): the text now follows `own_dsp()`. `scopeauto=1` starts the
  strip scope.
- **New tests:** `fonts`, `aa`, `noflicker`, `scope_speed`, `scope_auto`, `wide_span`.

### 0.8J: every setting in the MENU, RADIO.CFG written back; touch log

- `m_settings.c`: groups -> items -> editor (touch + MULTI); docs/UI_LAYOUT_FORMAT.md "The settings menu".
- Atomic write-back with RADIO.BAK; owner lines kept; a card error is never taken for "no file".
- Transverter profiles are editable (`xvtr1..4=`); the S-meter calibration table is a read-only view; the IF-DSP / FPGA image
  choice is CRC-checked.
- `touch log on|off` (`m_touchlog.c`): pen, x y and raw X Y at 25 Hz. z1 / z2 come from the ADS7846 commands 0xB0 / 0xC0,
  probed read-only; "no Z" when IC41 does not raise BUSY for them.
- Tests: `settings` (round-trip, .BAK, kept lines, refused image), `touch_log`, `menu_theme` (new navigation).

### 0.8I: screens from layout files, the owner's templates, 3D waterfall, physical keys by their print

- **Screens are data** (`docs/UI_LAYOUT_FORMAT.md`):
  - code: `m_ui_lay.c` (parser, binds, actions, `ui` console), `m_radio_view.c` (widget renderers), `m_font.c` (5x7 glyphs at any pixel and scale);
  - screens MAIN / SCOPE / ANALOG / DUAL / BAND / MENU / XVTR / FREQ come from `main/diag/ui/*.LAY` (built in), and `\OPEN705\UI\*.LAY` replace them unless a file has an error;
  - themes DAY / NIGHT / PHOSPHOR / AMBER (`THEME_*.PAL`);
  - only changed widgets are redrawn;
  - the old overlays (band grid, menu) are screens now; `rad_overlay` stays as the screen number for the tests.
- **Templates halved:** 01 Main, 02 Dual (SUB = VFO B), 03 Band, 04 Menu, 05 Xvtr (shown; editing comes with the 0.8J menu), 06 FreqEntry, L1 Analog, S1 Scope first.
- **3D waterfall** (`scope.3d`, SCOPE held, menu, `scope3d=`):
  - draws the last 20 traces, offset upwards and narrowed in perspective, fading with age;
  - removes hidden lines with a per-column horizon drawn front to back;
  - clears each column only where the last frame drew;
  - avoids per-pixel divides.
- **Frame budget:** a frame is drawn only when drawing takes at most half the time. `radio scope time` prints the frame time.
- **Physical keys** (docs/UI_PHYSICAL_KEYS.md) do what is printed on them, and layouts cannot rebind them:
  - MENU, EXIT and M.SCOPE do their function;
  - the other printed functions say "not available yet"; VOX, BK-IN and dTX say "TX disabled";
  - MULTI no longer steps bands or the step: band up/down is on the BAND screen or `radio band up|down`; the step is on STEP or a digit tap;
  - POWER short no longer leaves the RADIO page.
- Tests: `view_08i`, `layouts`, `phys_keys`, plus the earlier ones adapted to the new geometry.

### 0.8H: calibrated S-meter, IARU Region 1 (docs/SMETER_CAL.md)
- **Calibration table:** `m_meter.c` `smcal[]`, 14 rows by upper frequency edge (100 k / 300 k / 1 M / 2.5 M / 5 M / 8.5 M / 12 M /
  17 M / 24 M / 30 M / 60 M / 100 M / 300 M / above), each with OFF / PRE / ATT in tenths of a dB.
- **Conversion:** dBm = raw / 5.175 + OFF - PRE (pre-amplifier on) + ATT (attenuator on; none on V/UHF), integer.
- **Noise floor:** below raw 30 the floor value is used and marked `<` (`<S3`, `<-105dBm`), not extrapolated.
- **Text:** IARU R1: S9 = -73 dBm below 30 MHz, -93 dBm from 30 MHz up, 6 dB an S-unit, above S9 `S9+n` in dB (nearest unit / dB).
- **Needle / bar:** driven by the calibrated dBm on the same scale (S0 = S9 - 54 dB at 0, S9 at 120, S9+60 at 241 of 255), so
  the S labels stay; on V/UHF the same S scale is anchored at -93 dBm.
- **dBm readout:** menu "S-meter dBm", RADIO.CFG `smeterdbm=1`, `radio smeter dbm|nodbm`. The page row reads
  `S9+10 -63dBm`; `radio status` always gives `S-meter S9+10 -62.6 dBm IARU R1 (raw, row)`.
- **Unit tests through the firmware's own code:** `radio smeter calc <Hz> <raw> [pre] [att]`, `radio smeter text <Hz> <dBm>`.
  Test `smeter_cal`: every row edge, the PRE / ATT terms (incl. 70 kHz PRE -2.7 and no ATT on V/UHF), the floor, the text at
  -121 / -73 / -53 / -13 dBm (HF) and -141 / -93 dBm (VHF), the 30 MHz switch, the scale, `radio status`, the page, the
  RADIO.CFG key.
- Note: the rig's DSP model has its own raw law (253 + 5.08 (dBm + 73)), so in the emulator a "-73 dBm" station reads S9+10.
  On the radio the table is the measured one.

### 0.8G: meters with a mechanical movement (docs/UI_DESIGN.md 2a)
- **Model:** `m_meter.c` / `m_meter.h`, one needle model for S / Po / SWR / ALC / COMP / Id / Vd: mass-spring-damper, fixed
  100 Hz steps (`rad_meter_physics()` every main-loop pass), presets FAST / ANALOG / SLOW.
- **Self-test:** `radio meter test [preset]` prints the model's own step response; test `meter_step` checks rise, overshoot
  and settling.
- **Display:**
  - BAR, whose tip is the needle, or NEEDLE on an arc (partial redraw, 30 / s);
  - a tap on the meter cycles the meters;
  - menu "Meter", "Meter speed", "Po PEP".
- **Console / RADIO.CFG:**
  - `radio meterdyn`, `radio meterstyle`, `radio metersel`;
  - `radio meterval <Po|SWR|ALC|COMP|Id|Vd> <value>` (test values: nothing transmits);
  - RADIO.CFG `meterdyn=`, `meterstyle=`, `pep=`.
- **Sources:** Vd is live from m_power (VIN).
- Test `meter_live`: the live S-meter step at 8 readings a second, the tap cycle, test values, needle style, the RADIO.CFG
  keys. Screenshots `out/radio_ui_meter_*.png`.

### 0.8F: scope reference level, EXIT key, edge clip (radio findings with 21B)
- **Automatic reference.** The bottom of the spectrum and the first colour of the waterfall = the median of the bins,
  smoothed (1/8 a frame), minus 6 dB. The noise shows a few pixels high and dark blue whatever its level (on the radio it
  had been below the fixed -130 dBFS floor: black).
- **REF:** an offset in dB. SPAN held cycles 0 / +10 / +20 / -10; menu "Scope REF" moves it in 5 dB steps; row 2 shows it.
- **EXIT key:** the last scope key reads `EXIT / scope` on the normal key colour. "off" on green had read as "the scope is
  off".
- **Edge clip:** the first 16 bins (the 21B frames' left-edge garbage, reported to the IF-DSP agent) are replaced by the
  median until the DSP is fixed. Menu "Scope edge" sets 0 / 4 / 8 / 16 / 32. Menu "Scope rate" sets 10 / 20 / 30 frames/s.
- Test `scope_ref`; screenshot `out/radio_ui_scope_ref.png`.
- **O705RX21C / 21D** (f73d5091 / 3b6c8736, 75380 bytes) are in the own allow-list. The IF-DSP agent fixed the edge garbage
  (a memory overlap), so the edge clip is "auto": 16 bins only with 21A / 21B as the source, none otherwise; the menu can force
  0..32.
- 21C / D send 8 pad bytes after the 61 frame words and keep HSK0 high until they are clocked. The frame reader clocks up to two
  more words while HSK0 stays high (100 us each). A real reply there (class 1 / 9 / C) is handled, anything else is dropped
  (`mif_scope_pad_words`). With 21A / B, HSK0 falls and nothing more is read.
- The rig model sends the pads (21B form: `scope_pad = 0`). Test `scope` checks two pads a frame were read by the reader and
  the S-meter still works.

### 0.8E: panorama zoom with one touch and the knob

The panel is 4-wire resistive and IC41 is an ADS7843-type controller, so a pinch is impossible (docs/TOUCH_MULTITOUCH.md).
In the scope view:
- MULTI = zoom: the span narrows clockwise, centred on the receive frequency; MULTI push = the widest span (48 kHz). Bands
  stay on the BAND key.
- On the spectrum / waterfall:
  - short tap = tune there, snapped to the step;
  - a second tap within 400 ms and 32 px = zoom in one step around it (the first tap tuned there);
  - held still for 400 ms ("zoom: drag up = in, down = out"), then dragged = one step per 24 px.
- Resistive-panel handling:
  - ui.c passes every 40 ms sample of a stroke (`m_radio_move`);
  - a sample jumping more than 40 px from the last accepted one is dropped;
  - the tap position averages the samples without the first and the last;
  - the scope area is 480 x 158 px and the keys are at least 32 px.
- The knobs are also sampled while a frame is read and drawn, so no MULTI edge is lost.
- Test `scope_zoom`.
- Own allow-list: O705RX21A 6bdb574f and 21B 15f18e43 (75404 bytes, panorama frames; dsp/RADIO_TEST.md). With 21B as the
  source the scope gate opens; the frame format is checked against that file (`6C rr ss aa`, `Cs qq 3C ff` + 60 words).
- With the scope on and no frame for 1 s, the word 6C is sent again: the 21A/B note says a word sent in the ~5 us before a
  frame's HSK0 rise is lost, and the scope words are idempotent.
- Test `autostart_dsp21` (the real file: gates, 6C020001, the resend, 6C000000).

### 0.8D additions
- Allow-list `allow_dsp_own`: O705RX20A 21d43277 and O705RX20B c017d615 (61228 bytes; filter widths as stock). RADIO.CFG
  `dsp=\DIAG\O705RX20B.LDR dspcrc=c017d615` passes every gate: format, CRC in the list, trial boot. Test `autostart_dsp20`
  uses the real file.
- **WIDTH / SHIFT (PBT)** on the PBT knob (DIAL-A):
  - turning = SHIFT, 25 Hz a count; PBT push switches to WIDTH, 50 Hz a count;
  - word 20 = the -6 dB edges lo..hi in 25 Hz steps (dsp/RADIO_TEST.md), from the filter's stock edges (SSB FIL1/2/3
    0..3000 / 300..2700 / 650..2400, AM ±4500 / ±3000 / ±1500);
  - SSB and AM only; CW (word 21) and FM later;
  - MODE / FILTER / band changes go back to the filter's edges, and a restart keeps the setting;
  - row 5 shows `W<width> S<shift>`, `>` marks what the knob adjusts;
  - console `radio width <Hz, 0 = filter>`, `radio shift <-2000..2000>`;
  - test `pbt`.

## 1. Page

The RADIO page is number INPUTS + 5 and is not in the NEXT PAGE cycle. `radio on`, autostart and `page radio` open it.
NEXT PAGE and POWER short leave it, and the receiver keeps running. The page holds:

- row 1: `RADIO <band> <mode> FIL<n>  step <s>`; the band shows `--` outside the band list
- rows 2-4: the frequency as 7-segment digits, `MHz.kHz.Hz` (grey while HELD = PLL not locked)
- `S-meter S9+10 ####....`: `mif_service()` runs 8 times a second (the stock scale: 120 = S9). While the receiver is held
  the row says `HELD (PLL not locked)`. For the first 3 s after a start, a reading of 0 shows `S-meter (settling)`:
  on the radio, ICOM's DSP reports 0 for 1-2 s after `ifdsp on`
- `AF n/255  MUTE on|off`, `PRE on|off  ATT on|off`, and a message row (HELD, errors, `TX disabled (receive only)`)
- touch buttons, row A: BAND- BAND+ MODE FIL STEP MUTE; row B: AF- AF+ PRE ATT TX OFF. With the receiver off, the OFF
  button reads ON and starts it. The bottom strip RE-RUN ALL | NEXT PAGE works as on every page.

Knobs and keys, with the encoder lines and dial counter of test `knobs` / page INPUTS (`knobs_*` in t_sub.c). They are
opened only while the page is shown and the receiver is on: their pull-ups are on the switched 3R3V, which the receiver
holds.

| input | function |
|---|---|
| main dial (MTU2 ch 1) | tune by the step. A step lands on the step grid. `dialdiv` counts = one step |
| DIAL-B (P8_8 DIALBA / P8_9 DIALBB, SM p85 balls V2 / V3; J131 "DIAL-B", SM p78) | AF, 1 per quadrature count, 0..255. That DIAL-B is the AF/RF knob comes from the stock code (`knobs_enc` comment, docs/PROBES.md: FUN_2008e2f0), not from the schematic: **check on the radio** |
| MULTI push (sub-CPU key bit 1) | step 10 Hz -> 100 Hz -> 1 kHz -> 10 kHz -> 10 Hz |
| AF/RF-SQL push (key bit 4) | MUTE on / off |

- **MUTE**: AF 0 (words 50 / 52 with AF 0) and the AF gate closed (`mif_audio_gate`, word 01 bit 11). It does not use the
  receiver hold, so the S-meter keeps working. The AF setting is kept and comes back on unmute. AF changes while muted
  send nothing.
- **AF default is low**: 10, or `af=` of RADIO.CFG. It is already in the first operate block (`mif_start_with`): the stock
  0x33 is never sent.
- **PRE / ATT**: `rfp_set_preamp` (P.AMP 1 on / off; word 27 follows as with `preamp`) and `rfp_set_att`. A band-row
  change switches both off, as `band` does, and the page shows this.

## 2. Bands (IARU region 1 edges; default frequency / mode)

630m 472-479 kHz (474.2 USB), 160m (1.850 LSB), 80m (3.700 LSB), 60m (5.357 USB), 40m (7.100 LSB), 30m (10.136 USB),
20m (14.200 USB), 17m (18.130 USB), 15m (21.200 USB), 12m (24.940 USB), 10m (28.500 USB), 6m 50-52 (50.150 USB),
4m 70-70.5 (70.200 USB), 2m 144-146 (145.500 FM), 70cm 430-440 (433.500 FM).

- BAND+ / BAND- wrap around the list.
- Each band keeps its last frequency, mode and filter in RAM. The memory is lost at power off.
- From a frequency outside every band, BAND+ goes to the next band up and BAND- to the next band down.
- Mode cycle: LSB -> USB -> CW -> AM -> FM. FIL cycles FIL1..3.
- Tuning: 30 kHz .. 470 MHz (the receiver module's range).

## 3. Console

```
radio on [Hz | MHz with a point] [lsb|usb|cw|am|fm]   start (default: the last frequency / mode, at power-on the cfg's), page shown
radio off | status | cfg                              cfg: the keys in use (the file is read again only with PWRS off)
radio freq <Hz|MHz> | band up|down|<name> | mode <m> | fil <1-3> | step <10|100|1000|10000>
radio af <0-255> | mute | unmute | pre on|off | att on|off | tx (= "TX disabled")
radio meter <0-10> | keys on|off                       S-meter readings a second / sub-CPU key requests (bisect aids)
page radio
```

A console line that is not RADIO's own and does not only read ends RADIO first (`radio: ended for ...`): receiver off,
rails given back. This is how the other modules work too. Lines that keep RADIO: `radio`, `ifdsp status|smeter|words`,
`audio`, `screenshot` / `shot`, `ver`, `help`, `list`, `report`, `log`, `logv`, `rfpath`, `page`, `power status`. Any
other `ifdsp` line, which would change the receiver behind RADIO's back, ends RADIO. The page stays and shows "RADIO off". So `run ...`
never starts with RADIO on. RE-RUN ALL ends RADIO before the run, and so do a long POWER press and a CPU fault. After
`ifdsp off` (or a lost receiver) RADIO shows "RADIO off". A receiver started with `ifdsp on` is stopped by `radio on`,
which starts its own. The ON button never takes over a receiver that another module (ifdsp, audio, lftime) is using.
An autostart skips itself if the receiver or PWRS is already in use. A RADIO.CFG read starts again from the defaults
of every key. A file longer than 1023 bytes is cut at its last complete line.

## 4. \OPEN705\RADIO.CFG

The file is read once at power-on, after the SD card and before the automatic test run (PWRS off). Format: one
`key=value` per line; `#` or `;` starts a comment. An unknown key or a bad value gets a console line and is ignored.

| key | default | meaning |
|---|---|---|
| `autostart=0\|1` | 0 | start RADIO at power-on. Only when the boot allows the automatic run: the bootloader's r0 = 0, no crumb of a test that reset the chip, not the charge-only boot. It starts 0.5 s into the main loop |
| `runall=0\|1` | 1 | 0 = no automatic test run at power-on (`run all` / RE-RUN ALL still work) |
| `freq=` | 7074000 | Hz, or MHz with a point |
| `mode=` | usb | lsb usb cw am fm |
| `fil=` | 2 | 1..3 |
| `af=` | 10 | 0..255 |
| `mute=0\|1` | 0 | start muted |
| `usbaf=0\|1` | 1 | receiver audio to the USB codec (word 01 bit 14, = `audio usb on`) for PC digital modes. `audio usb off` switches it off for the session |
| `step=` | 100 | 10 / 100 / 1000 / 10000 Hz |
| `meter=` | 8 | S-meter readings a second while the page is shown (0..10; 0 = no status poll on RSPI3) |
| `adcprime=0\|1` | 1 | with an own FPGA source: one 2 s start on ICOM's FPGA + DSP before the first RADIO start after power-on (ADC set-up) |
| `restart=0\|1` | 1 | about 3 s after the autostart's start (or any start that primed), restart the receiver once with the same settings: "radio: post-priming restart". On the radio (07E) the first start after power-on / priming is degraded (S8, SINAD 39.6 dB); every later one is good |
| `keys=0\|1` | 1 | sub-CPU key requests of the page (MULTI / AF push); 0 = no sub-CPU traffic from RADIO |
| `dialdiv=` | 1 | main dial counts per step (1..64). To be set from the radio's counts per turn (page INPUTS) |
| `fpga=<file>` | - | own FPGA bitstream for the autostart (`\DIAG\OWN8.RBF`, same name rules as `fpga load`) |
| `fpgacrc=<hex>` | - | CRC-32 the file must have |
| `dsp=<file>` | - | own IF-DSP program for the autostart (`\DIAG\O705RX19B.LDR`); the `dsp load` path, after the FPGA. Built-in own list: 19B 357b5a7d, 19A 7fe90e75 (58584 bytes); else only with a matching `dspcrc=` |
| `dspcrc=<hex>` | - | CRC-32 the program must have |

With `fpga=`, the autostart goes through `m_boot_fpga_auto()` (m_boot.c): the same guards, format check and CRC-32 as
`fpga load`. Instead of the confirmation word, a bitstream that is not in the built-in lists is taken only if its CRC-32
equals `fpgacrc=`. The lists are ICOM's 82eb6ea3, and own bitstreams proven on the radio: `allow_own` in m_boot.c, today
open705 fpga r9 = `\DIAG\OWN10.RBF`, 358482 bytes, crc32 20d6ee67, VERSION 46440908 (S-meter calibrated to ICOM: S9+23
at -50 dBm on HF; SINAD about 61 dB; DC-DC sync on by default), and r8 = `OWN9.RBF` 1364aedf. `fpga load OWN10.RBF` needs
no confirmation word either; `fpga disc` still does. It then becomes the FPGA boot source (trial configuration as
`fpga load`). In every other case (no `fpgacrc`, wrong CRC, missing file, format, failed trial) the source stays ICOM's
FPGA from IC553, a line says why, and the receiver starts all the same. `radio on` from the console never loads a file:
it uses whatever source `fpga load` has set.

Example:
```
autostart=1
runall=0
af=10
usbaf=1
fpga=\DIAG\OWN10.RBF
fpgacrc=20d6ee67
```

### Autostart = the console path (DIAG07B, radio finding of DIAG07A)

On the radio, DIAG07A's autostart came up deaf (S0 on every band) while a typed `radio on` worked. The cause:
- The autostart ran 0.5 s into the main loop, before anything had read the sub-CPU's identity (`runall=0` skips the
  tests that read it; the power manager reads it only later).
- With no identity, `tune()` (m_ifdsp) gave up, so the FPGA got no tuning word. The emulator reproduces this with a
  sub-CPU model that answers the identity only after 3 s (test `autostart_same`, red on 07A).

Since 07B:
- The autostart asks for the identity itself, up to 12 times 300 ms apart.
- It then types `radio on <freq> <mode>` through main.c's `diag_exec()`, with every hook of a console line. The test
  compares its RSPI3 words with a typed `radio on`: they are identical.
- Safety net: while the receiver has no FPGA tuning word, the poll tunes again every 2 s.
- `radio status` says `tuned: FPGA word xxxxxxxx` or `NOT tuned: <why>`.

### Level 22 dB low under RADIO compared with `ifdsp on` (DIAG07A, radio): open

In emulation, the RSPI3 words of `radio on` and `ifdsp on` + `audio usb on` differ only in AF (words 50 / 52). While its
page is shown, RADIO adds three things: sub-CPU key requests `FC 0B 0C` every 200 ms (plus `FC 0E` thresholds once),
status polls `80000000` 8 times a second, and the main dial / encoder pins (MTU2 ch 1, P10_0 / P10_1 = MAINDAK /
MAINDBK, SM p85). Each can be switched off on the radio to find which one costs the level:
`radio meter 0`, `radio keys off`, `radio af 51`, and leaving the page (NEXT PAGE: no polls, keys or dial pins at all).

### ADC priming and the deaf-start check (DIAG07C, radio 2026-12-09)

**Cause of the low and deaf starts.** ICOM's SHARC program writes the AD9266 ADC's registers over SPI at each DSP boot,
with SCS_ADC as its chip select. Our FPGA does not pass that select yet (its ball is unknown). So on our FPGA alone the ADC
stays in pin mode, at a low or undefined level: S0..S9+1 and SINAD 44 dB. Once configured, the ADC keeps its setting.

**Fix: prime with ICOM's FPGA first.** One start on ICOM's FPGA, then on ours, gives S9+15..17 and SINAD 57-58.6 dB
(3 of 3 cycles, `out/radio2/workaround_icom_first.txt`). So, when the FPGA source is an own bitstream and `adcprime=1`
(the default), the first RADIO start after power-on does this first:
1. ICOM's FPGA + DSP from IC553, receiver on at the start frequency with AF 0 and muted, for 2 s;
2. receiver off;
3. FPGA source back to the own bitstream (it stays in RAM, only the source pointer changes);
4. the normal start.

This covers the autostart and a typed `radio on`. `radio prime` runs the priming on demand. `adcprime=0` skips it. Lines:
`radio: ADC priming: ...`, `radio: ADC priming done ...`.

**Deaf-start check.** If the S-meter reads raw 0 for 5 s with the receiver on (not held, S-meter on), RADIO logs it and
restarts the receiver once per start, primed again on an own FPGA. Tests: `adcprime`, `raw0_retry`.

With an IF-DSP program from the card, the ADC priming also runs (07E). It always uses ICOM's FPGA and ICOM's DSP program
from IC553; both RAM sources are restored afterwards. `radio status` names the IF-DSP source.

### ADC supply = PWRS: RADIO holds the rail (DIAG07G)

On the radio, 07F's levels varied from one start to the next. The schematic explains why:
- The RX ADC BLOCK is fed by 1R8VA from IC417 (LP5907MFX). Its IN = 3R3V and its EN is tied to IN, so 1R8VA follows
  3R3V (SM p82).
- 3R3V comes from IC41 (DC-DC), which PWRS enables (block diagram SM p76, MAIN UNIT; also IC31 / IC501 / IC201 / IC502
  / IC351 / IC411).
- So every PWRS off powers the AD9266 down, and it loses the SPI set-up ICOM's DSP wrote at the priming. Until 07F, every
  `mif_stop` inside RADIO (after the priming, the post-priming restart, the raw-0 restart) gave PWRS back.

Since 07G, RADIO takes its own PWRS reference (`rails_get`, with the watchdog guard as always) at its start, before the
priming. It keeps it across the priming, the own start, the post-priming restart and the raw-0 restart. Only the FPGA / DSP
are reset in between. It gives the reference back when RADIO ends: `radio off`, the OFF button, a console line that ends
it, power off, or a lost receiver. A fault drops it in safe_state. A start that finds PWRS off primes again, because the
ADC lost its set-up. `radio prime` alone, with RADIO off, does not keep PWRS afterwards; `radio on` primes by itself.
Test: `rail_hold`.

## 5. Interfaces added for this module (no copies)

- m_ifdsp: `mif_start_with(hz, mode, fil, af, own_rails)` (`mif_start` = fil 2, stock AF), `mif_error()`, `mif_s_text()`.
- rf_path: `rfp_set_preamp()`, `rfp_set_att()`, `rfp_att()`. `preamp` / `att` now use the same two helpers, with the same
  frames and output.
- m_boot: `m_boot_fpga_auto()`. `fpga load` and it share `fpga_use()` (the trial and its lines, unchanged).

## 6. Tests (emu/diag/test_m_radio.py, 14; 07B: `autostart_same`, `poll_switches`; 07C: `adcprime`, `raw0_retry`)

`on_off` (start, low AF from the first word, page, S-meter rate 5-10.5/s, status, off, argument checks, MHz form), `dial`,
`band` (the whole list with the words 13 / 22 and the FPGA tuning word, memory, wrap, out of band), `mode_fil`, `af_mute`
(encoder B, buttons, MUTE keeps the S-meter, keys), `pre_att`, `tx_disabled`, `console_and_runs` (whitelist, `run sd`,
`ifdsp off`, ON / OFF button, `band` ends RADIO, RE-RUN ALL from the page with the whole run done), `autostart` (cfg
keys, runall=0, mute=1, autostart=0, boot flag no-auto), `autostart_fpga` (own bitstream with a matching / wrong / missing
fpgacrc). In this rig, `run all` gives the same FAILs as without RADIO: beep FRM, and sd* because of the FD 14-only
sub-CPU model.

## 7. Open points for the radio

Counts per detent of DIAL-B and of the main dial (`dialdiv`), which knob DIAL-B really is, and touch alignment of the
buttons. At V/UHF each retune waits for the PLL lock (at most 300 ms, m_ifdsp), so the dial is slower there while the
synthesizer is unlocked.
