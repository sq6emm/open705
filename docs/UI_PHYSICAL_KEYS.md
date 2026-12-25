# IC-705 physical keys and knobs (authoritative list)

The firmware binds each physical key to the function its printed label names. Labels below are taken from the
front-panel drawing in the service manual, not from notes. Written 2026-12-09, read-only research (no radio access).

## Sources

- SM = the IC-705 service manual `IC-705_SM.pdf` (a local copy, not published), viewed with `tools/smview.sh` (PDF page numbers; the printed page is in brackets).
  - p22 [5-4] "Front panel operation verification": drawing of the whole front panel, all printed key/knob labels. Same drawing on p20 [5-2].
  - p18 [4-1] "Side panel": both sides carry only jacks ([SEND/ALC], [TUNER], [DC 13.8 V], [KEY], [MIC]/[SP]) and the microSD slot. No keys.
  - p77 block diagram "FRONT UNIT / PUSH-SWs": key names per ladder net, knob names per encoder net ([TWIN PBT] PUSH(DIALAK), [AF/RF/SQL] PUSH(DIALBK), [MULTI] PUSH(DIALCK), [DIAL] MAINDAK/MAINDBK).
  - p78 [11-1] DISPLAY UNIT schematic: S101..S109 with names, ladder resistors, J121/J131/J141 (DIAL-A/B/C), J151 "TO SW", J161 main dial.
  - p75 wiring diagram: J151 goes to the "SW BOARD (included in the front panel assembly)", lines KI1 and KI2 only. The SW BOARD schematic is not in the SM.
  - p79 [11-2] DIAL-A/B/C units (encoder S1 with push contact); p46/p47 parts lists (S101..S109 LS8J2M-T push switches; key pads "3-KEY" and "6-KEY"; encoders RE1107CM1-V03-5391 on A/B, -4673 on C).
  - p85 main CPU: MAINDAK/MAINDBK = P10_0/P10_1, PWRK = P8_7, DIALAA/AB = P8_0/P8_1, DIALBA/BB = P8_8/P8_9, DIALCA/CB = P8_10/P8_11.
  - p86 sub-CPU: KI0 = PA0, KI1 = PA1, KI2 = PC4, KI3 = PC5, XFCK = PC15.
- Code: `main/drivers/subcpu.c:43` (`sub_key_names`), `main/diag/t_sub.c:84` (`sub_keys`), `main/diag/t_sub.c:209-214` (`knobs_enc`, `knobs_dial`),
  `main/diag/m_radio_ui.c:30-32, 386-435` (RADIO UI), `main/diag/plat.c:138-152` + `main/diag/ui.c:132-133` + `main/diag/main.c:166` (POWER),
  `sub/subfw/main.c:48-87` (`keys_scan`, `status_scan`: ladder code -> bit). Docs: `docs/HW_INVENTORY.md` §2/§4, `sub/PARITY.md`.

Ladder decode (sub-CPU, `keys_scan`): the lowest series resistance gives code 1. KI0: code 1..3 -> bits 0..2; KI1: 1..4 -> bits 3..6;
KI2: 1..4 -> bits 7..10; KI3: 1..4 -> bits 11..14; XFC (PC15 low) -> bit 15. The SM resistor chains on p78 give the same order for
every key on the DISPLAY UNIT (KI0: DIALAK 0 Ω, DIALCK 2.2k, RIT 2.2k+4.7k; KI1: DIALBK 2.2k, CALL +4.7k, VOX +15k; KI3: SPEECH 0 Ω,
AUTOTUNE 2.2k, SCAN +4.7k, MPAD +15k). MENU (KI1 code 1) and FUNCTION / M.SCOPE / QUICK / EXIT (KI2) sit on the SW BOARD, whose
schematic is missing: their bit positions come from the stock-firmware key table only.

Label notation: "A / B" = B printed as a second line or in a box on the key; "above:" = printed on the panel above the key;
"■X■" = printed reversed (white on black). The meaning of secondary labels (hold vs. mode-dependent) is ICOM convention and is
not stated in the SM: marked "(conv.)".

## Table

Keys and knobs with no label in the SM are marked UNVERIFIED. "Now" = what `main/diag/m_radio_ui.c` (RADIO page) does today.

| # | Printed label(s), exact | Position (p22) | Firmware input | Now (RADIO UI) | Recommended action | SM | Verified |
|---|---|---|---|---|---|---|---|
| 1 | `TWIN PBT` (above knob); push: no label | left column, top knob | turn: DIAL-A, DIALAA/AB, P8_0/1, `knobs_enc` bits 1:0; push: DIALAK -> KI0 code 1, key bit 0 | turn = PBT shift or width (`rad_pbt_knob`); push = toggle SHIFT/WIDTH | turn = twin PBT; push = PBT1/PBT2 (shift/width) toggle, OK as is; PBT clear on hold not available yet | p22, p77, p78, p85 | yes |
| 2 | `POWER` (LED left of it) | left column, below TWIN PBT | PWRK, P8_7 on the main CPU, low = pressed (`pwrk_pressed`, plat.c:138) | short (30-1500 ms) = next diag page (`ui_next_page`); held 2 s = power off | short: nothing (or backlight wake); hold = power off | p22, p77, p78 S102, p85 | yes |
| 3 | `VOX`; above: `BK-IN` | left column, left of the VOX/CALL pair | KI1 code 4, bit 6 | nothing | TX disabled (inert) | p22, p77, p78 S101 | yes |
| 4 | `CALL`; above: `■DR■` | left column, right of the pair | KI1 code 3, bit 5 (EV code 0x15) | nothing | **v04 (20261215v04): MOX** - press = transmit in the receiver's mode, press again = receive (TX enable and every interlock apply; owner request: CALL is how TX is keyed for tests); DR (hold) not available yet | p22, p77, p78 S103 | yes |
| 5 | `AF/RF/SQL` (above knob); push: no label | left column, bottom knob | turn: DIAL-B, DIALBA/BB, P8_8/9, bits 3:2; push: DIALBK -> KI1 code 2, bit 4 | turn = AF, RF or SQL (`rad_knob`); push = cycle AF -> RF -> SQL (back to AF after 10 s idle) | as now (matches the label) | p22, p77, p78, p85 | yes |
| 6 | `⊙MULTI` + `■CLR■` (above knob) | right of the LCD, top knob | turn: DIAL-C, DIALCA/CB, P8_10/11, bits 5:4 (4 counts a step); push: DIALCK -> KI0 code 2, bit 1 | turn = band down/up; SCOPE view: span; overlays: selection. push = STEP cycle; SCOPE view: widest span; overlays: apply | push = MULTI function menu, turn = value of the selected item (overlays: selection, as now); 20261218: with RIT or ΔTX on (pop-up closed) turn = the RIT / ΔTX shift, 10 Hz a detent; CLR (hold) = the shift 0 | p22, p77, p78, p85 | yes |
| 7 | `RIT` / `/ΔTX` | right column, 1st key | KI0 code 3, bit 2 | nothing | 20261218: push = RIT on / off; hold = ΔTX on / off (API 0.9, docs/API.md 19) | p22, p77, p78 S104 | yes |
| 8 | `XFC` | right column, 2nd | XFCK, sub PC15 low, bit 15 (not a ladder) | nothing | 20261218: held = listen on the transmit frequency (split: the main dial tunes the transmit VFO; simplex: the dial without RIT, squelch open), released = back (PRESS / RELEASE, receive only) | p22, p77, p78 S105, p86 | yes |
| 9 | `MPAD` | right column, 3rd | KI3 code 4, bit 14 | nothing | MPAD (memo pad) not available yet | p22, p77, p78 S106 | yes |
| 10 | `SCAN` | right column, 4th | KI3 code 3, bit 13 | nothing | SCAN not available yet | p22, p77, p78 S107 | yes |
| 11 | `MENU` | bottom row, 1st | KI1 code 1, bit 3 | nothing (touch key MENU opens the menu overlay) | MENU: open the menu overlay (exists: `rad_overlay = 2`) | p22, p77 | label yes; bit from stock FW (SW BOARD schematic missing) |
| 12 | `FUNCTION` | bottom row, 2nd | KI2 code 1, bit 7 | nothing | FUNCTION screen not available yet | p22, p77 | label yes; bit from stock FW |
| 13 | `M.SCOPE` | bottom row, 3rd | KI2 code 2, bit 8 | nothing (touch key SCOPE toggles the SCOPE view) | M.SCOPE: main <-> SCOPE view (exists) | p22, p77 | label yes; bit from stock FW |
| 14 | `QUICK` | bottom row, 4th | KI2 code 3, bit 9 | nothing | QUICK menu not available yet | p22, p20, p77 | label yes; bit from stock FW |
| 15 | `EXIT` | bottom row, 5th | KI2 code 4, bit 10 | nothing | EXIT: close the overlay / back from SCOPE view (exists via touch) | p22, p20, p77 | label yes; bit from stock FW |
| 16 | `AUTOTUNE` / boxed `RX→CS` (schematic: `[AUTOTUNE/RX>CS]` p78, `[A.TUNE/RX>CS]` p77) | bottom right, 1st | KI3 code 2, bit 12 | nothing | AUTOTUNE (CW/AM receive auto-tune, not an antenna tuner) not available yet; RX→CS (hold, conv., D-STAR) not available yet | p22, p77, p78 S108 | yes |
| 17 | `SPEECH` / boxed key icon (schematic: `[SPEECH/LOCK]`) | bottom right, 2nd | KI3 code 1, bit 11 | nothing | SPEECH not available yet; key icon = LOCK (hold, conv.) not available yet | p22, p77, p78 S109 | yes |
| 18 | main dial: no printed label (SM text: `[MAIN DIAL]` p20, `[DIAL]` p77) | lower right, large knob | MAINDAK/MAINDBK, P10_0/1, MTU2 ch1 phase counting, `knobs_dial` | tune by the step (main view only) | tune | p22, p20, p77, p78 J161, p85 | yes |
| 19 | Mic PTT (HM-243, on the microphone) | MIC jack, right side | MICPTT P5_5 (per HW_INVENTORY), active high | not read on the RADIO page (INPUTS page shows it) | TX disabled (inert): show "TX disabled" (`rad_tx_pressed`) | p18 ("Microphone/PTT input"), p77 | PTT line yes; mic key labels UNVERIFIED - needs owner photo |
| 20 | Mic keys A / B / UP / DN (HM-243) | on the microphone | MUDL ADC AN6 ladder, sampled every 5 ms by `rtcore/mickey.c` (30 ms debounce; UP 312-397, DN 509-597 from the stock reader; A / B measured on the owner's HM-243; open line >= 900) | EV_KEY `O705_KEY_MICUP` / `MICDN` / `MICA` / `MICB` | UP / DN: frequency up / down by the step, held = repeat after 0.5 s at 50 steps/s (MENU > Receiver > Mic UP/DN speed: Fast) or 25 steps/s (Slow). A / B: the function set in MENU > Receiver > Mic key A / Mic key B (Off, VFO A/B, MUTE, Band up, Band down, Mode, Filter, Tuning step, P.AMP, ATT, NB, NR, AGC; defaults A = VFO A/B, B = MUTE). No mic key acts while transmitting or while the mic PTT is pressed; a key down at power-on is ignored until released. Console `mic [clear]`: the line and the levels held | p18 ("Key input signal from HM-243"), p77 MUDL | UP / DN: the stock reader's windows (RE); A / B: measured on the owner's radio |
| 21 | Top panel: no keys | top | - | - | - | no top view in SM | UNVERIFIED - needs owner photo |
| 22 | Side panels: no keys (jacks only; KEY jack paddle/straight key, TUNER start, SEND are inputs, not keys) | left / right | SKYS/DSHK AN4/AN5, EKEY, SENI | not used | TX disabled (inert) | p18 | yes |

Not panel keys: S701 on p85 (push switch next to the IC703 voltage detector, main unit, internal); LEDs `TX/RX`, `CHARGING` (p22, p78 DS101/DS111).

## Differences between the current code and the printed labels

1. **MULTI turn = band down/up** (`m_radio_ui.c:406-416`). The label is MULTI (multi-function) with CLR; band has no physical key
   on the IC-705 (band is a touch/menu function). Mismatch.
2. **MULTI push = STEP cycle** (`m_radio_ui.c:425-430`). Label MULTI: push should open the MULTI function menu. Mismatch. Hold (CLR) does nothing.
3. **POWER short press = next diag page** (`ui.c:132`), also on the RADIO page, so a short POWER press leaves the radio UI. The label says
   POWER only. Mismatch (hold 2 s = power off matches).
4. **13 labelled keys do nothing on the RADIO page**: MENU, FUNCTION, M.SCOPE, QUICK, EXIT, RIT/ΔTX, XFC, MPAD, SCAN, AUTOTUNE, SPEECH,
   VOX, CALL. MENU, M.SCOPE and EXIT have working touch equivalents and can be bound now.
5. **Bug that blocks binding bits 8-15**: `keys_prev` is `uint8_t` and stores `w & 0xFF` (`m_radio_ui.c:46, 424`), so M.SCOPE, QUICK, EXIT,
   SPEECH, AUTOTUNE, SCAN, MPAD and XFC would give a new "edge" on every 100 ms poll while held. Must become `uint16_t` before those keys are bound.
   Hold (secondary) functions need press-time tracking per bit; there is none yet.
6. **Mic PTT is not read on the RADIO page.** Correct for the TX ban, but it should show "TX disabled" like the touch TX element.
7. **Names in code/docs differ from the print** (cosmetic, but the UI must show the printed text):
   `sub_key_names` (`subcpu.c:44-45`) uses `PBT-push` (print: TWIN PBT), `MULTI-push` (print adds CLR), `RIT/dTX` (print: RIT /ΔTX),
   `AF/RF-SQL-push` (print: AF/RF/SQL), `AUTOTUNE/RX>CS` (print: AUTOTUNE + boxed RX→CS), `SPEECH/LOCK` (print: SPEECH + key icon);
   `docs/HW_INVENTORY.md` line 51 calls DIAL-B "AF/RF" and line 225 lists the bits as "RIT, AF/RF push, AUTOTUNE, SPEECH". The SM itself is
   inconsistent: p77 `[A.TUNE/RX>CS]` vs p78 `[AUTOTUNE/RX>CS]`; the panel print (p22) says AUTOTUNE.
8. TWIN PBT push = SHIFT/WIDTH toggle and AF/RF/SQL push = AF/RF/SQL cycle match their labels; the main dial matches.

## Product firmware (`main/firmware/app`, v24, 2026-12-14)

The table above describes the diag RADIO UI (`main/diag/m_radio_ui.c`). The product firmware binds the keys in `main/firmware/app/input.c`
(`pkeys[16]`). The codes are `O705_EV_KEY` = 0x10 + bit (PRESS / HOLD at 600 ms / RELEASE). A short press acts on RELEASE, a long
press on HOLD. Since v24 the bindings are:

| Key | Code | Short | Long |
|---|---|---|---|
| TWIN PBT push | 0x10 | SHIFT / WIDTH | PBT clear |
| MULTI push | 0x11 | list screens (BAND, MENU, GROUP, EDIT, CHOICE): apply; FUNCTION: run the selected tile; MAIN / ANALOG / DUAL / SCOPE: the MULTI pop-up (open, next row, closed after the last row) | CLR: not available yet |
| MULTI turn | knob 1 | list screens: selection; FUNCTION: tile selection; home / SCOPE: pop-up open = the selected row's value in place; pop-up closed = tunes the VFO by the MULTI step (20261215v02: Auto = 10 x the VFO step, or 1 / 5 / 10 / 100 kHz in MENU > Receiver > MULTI step; snapped to that grid; a turn never opens the pop-up) | - |
| MENU | 0x13 | MENU | MENU as well (20261216v05, owner decision 2026-12-16: holding MENU only opens the menu; the v04 hold = receiver off / on is reverted; receiver off / on: MENU > Receiver) |
| FUNCTION | 0x17 | the FUNCTION tiles (`FUNC.LAY`); FUNCTION again = back | same |
| M.SCOPE | 0x18 | v97: cycles the view screens MAIN -> SCOPE -> METER -> ANALOG -> DUAL -> MAIN (from the one shown to the next; SCOPE skipped while the panorama is off), the screen's name shown as a message. From any other screen: SCOPE (the panorama started first, as v23; the message says why if it cannot start). Before v97: SCOPE <-> home | the DIGI screen (M3); again = home |
| QUICK | 0x19 | the QUICK list (the GROUP screen on a fixed list of items); QUICK again = back | same |
| EXIT | 0x1A | closes the MULTI pop-up, else back | same |

Details:

- **FUNCTION tiles.** There are 10 tiles, each acting on one tap:
  - P.AMP, ATT, NB, NR;
  - AGC (next);
  - FILTER (next);
  - MUTE;
  - VFO A/B;
  - SCOPE 2D/3D;
  - EQ (opens MENU > Equalizer).

  A tile that is on is highlighted. The tile selected with MULTI is marked. The main dial does not tune on this screen.
- **QUICK items.** They are taken from `menu.c` and edited with the usual CHOICE / EDIT screens:
  - RF power;
  - Mic gain;
  - TX bandwidth;
  - Mic noise gate;
  - TX EQ;
  - RX EQ;
  - AGC;
  - Span;
  - REF;
  - TX enable.
- **MULTI pop-up (`MPOP.LAY`).** It is drawn over the screen like the knob popup.
  - On the home screens it shows RF power, Mic gain, Filter (FIL1..3) and AGC.
  - On SCOPE it shows Span, REF and 2D/3D.
  - EXIT, a touch (which does nothing else) or 1.5 s without MULTI close it (20261215v03; 10 s before).
  - 20261215v02: only a MULTI push opens it (a turn with it closed tunes). The time-out (10 s in v02, 1.5 s from v03) is checked every main-loop pass (not only when the overlay is drawn); console `scope ui` shows the pop-up state and its open / close / time-out counters.
  - Changes are kept like menu changes: RADIO.CFG when the pop-up closes.
- **Wide spans.** Since v24 the spans 100 kHz .. 2 MHz are ordinary choices. The `widespan` test setting and its menu item are gone
  (owner 2026-12-14).

## v04 (20261215v04): stopping a transmission

The owner reported that on the radio, with 20261215v03, an accidental touch on the 44 px TX key started TUNE and it could not be stopped. These rules now apply in every transmit state:

- **Starting TUNE from the screen:** the TX key must be held for 1 s. The TX key is 50 px wide, in the top-right corner (x 430..479).
- **Stopping:** any of the following ends the transmission at once (PTT off plus TX_ABORT, repeated every 200 ms until the RT-core reports it off):
  - a touch anywhere on the screen, the TX key included. This does not apply to mic-PTT voice;
  - any panel key. The press that stops does nothing else;
  - the POWER key. The RT-core un-keys on the press itself;
  - a mic PTT press or release.
- **Heartbeat:** the application sends it only while it wants the transmission. A stop that does not arrive can no longer keep the lease alive.
- **TUNE limit:** TUNE lasts at most 10 s in the RT-core, whatever keyed it.
