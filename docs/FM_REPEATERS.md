# FM, repeaters and memory channels (GitHub issue #8)

Firmware 20261225v21 and later. Code: `main/firmware/rtcore/vfo.c` (duplex), `main/firmware/rtcore/rx.c` (FM noise squelch),
`main/firmware/rtcore/memch.c` (memory channels), `main/firmware/rtcore/civ.c` (CI-V), `main/firmware/app/fmrep.c` (MENU),
`main/firmware/app/pmr.c` (FM tones). Tests: `emu/fw/test_fw_fm.py` (suite fw-fm).

All the settings are in **MENU > Receiver > FM / repeater / memories** (the last row of MENU > Receiver). The FM tone rows
(FM tone mode, FM tone, DTCS code, DTCS polarity) stay in MENU > Receiver, as before.

## 1. Duplex (repeater shift)

| MENU row | Values | Stored |
|---|---|---|
| Duplex | Simplex / DUP- (TX below) / DUP+ (TX above) | yes (`dupdir`) |
| Offset now (kHz) | the offset in use, 0.000 .. 99.999 MHz, typed in kHz | it is stored as the offset of the band group the dial is in |
| Reverse (RX on input) | off / ON | no: off at every power-on |
| Transmit at | the transmit frequency now (read only) | - |
| Offset HF (kHz) | default 100 kHz (10 m FM) | yes (`dupofshf`) |
| Offset 50 / 70 MHz (kHz) | default 600 kHz (6 m; 4 m uses the same row) | yes (`dupofs50`) |
| Offset 144 MHz (kHz) | default 600 kHz | yes (`dupofs144`) |
| Offset 430 MHz (kHz) | default 7600 kHz | yes (`dupofs430`) |

- The defaults are the IARU Region 1 repeater offsets. In another region, set the band rows once (Japan 430 MHz: 5000 kHz,
  USA 70 cm: 5000 kHz, UK 6 m: 500 kHz).
- The band groups are: below 30 MHz = HF, 30 .. 100 MHz = 50 / 70 MHz, 100 .. 300 MHz = 144 MHz, above = 430 MHz.
  When the dial moves into another group, "Offset now" takes that group's offset. A memory channel brings its own offset.
- Duplex works in **FM and FM-D only**, and never together with split. In the other modes the radio transmits on the dial.
  Setting a duplex switches split off, as on the stock radio.
- With DUP- the radio transmits on dial - offset, with DUP+ on dial + offset. It receives on the dial.
  With Reverse ON it receives on the repeater input (dial -/+ offset) and transmits on the dial.
- XFC held listens on the transmit frequency, as for split (the stock "check the repeater input").
- The PMR446 screen is always simplex (no duplex, no reverse on the PMR channels); the duplex comes back when the screen is left.
- **TX safety:** the transmitter takes the transmit frequency at every key-up (`vfo_tx_hz()`), so every guard judges the
  frequency it really transmits on: TX enable, the power setting, the airband lock (108 .. 137 MHz), the PMR446 lock, the receive
  gap, the out-of-band warning. Example (tested): 137.300 MHz FM with DUP- 600 kHz would transmit on 136.700 MHz = airband, so
  the key-up is refused while "Airband TX" is locked.
- RT-core keys (RAM, sent by the application): `duplex=0 | -<Hz> | +<Hz>`, `duprev=0|1`. Console: `vfo` (the second line is the duplex).

## 2. Squelch

- The SQL level (the AF/RF/SQL knob, CI-V 14 03) is the S-meter squelch of every mode, as before.
- **MENU > ... > FM squelch**: `S-meter (all modes)` (default) or `noise (FM detector)` (stored: `fmsqltype`).
  With "noise", in FM the squelch opens when the IF-DSP's FM noise word (0 = fully quieted .. 81 = no signal; dsp/CONTRACT.md)
  is below `81 - SQL x 80 / 255`, and closes 4 counts above that (hysteresis). Without a noise word, and in the other modes, the
  S-meter squelch is used. RT-core key `fmsql=0|1` (RAM).
- The default stays "S-meter" because the noise word of our IF-DSP (27A, with the real FM noise detector of 7E 03 bit 4) has not
  been measured on the radio yet. In 20261217v12 the noise byte read 0 on noise and on a carrier alike (an older DSP image).
  It is "off by default, can be switched on" until the radio test below confirms it.

## 3. Tones

- TX CTCSS encoder (ICOM's 50 tones), RX tone squelch (CTCSS decode), DTCS encode / decode (the 104 codes, normal or inverted)
  were already in place (20261218): our own IF-DSP code (`dsp/src/tone.inc`, `dsp/src/tx.inc`), MENU > Receiver > FM tone mode /
  FM tone / DTCS code / DTCS polarity, CI-V 16 42 / 43 / 4B / 5D and 1B 00 / 01 / 02.
- 20261225: the old message "Tone squelch not available yet (needs the new IF-DSP)" is gone (IF-DSP 27A has the tone squelch).
- **Tone scan** (MENU > ... > Tone scan, tap = start / stop): FM only. It steps the receive tone through ICOM's 50 CTCSS tones
  (DTCS tone mode: the 104 codes, normal polarity), 0.6 s per tone (the detector opens 170 .. 335 ms after the tone starts). It
  only moves on while a signal opens the squelch. It stops on the tone that opens the tone squelch and makes it the FM tone
  (or the DTCS code, stored). After 3 rounds without a tone: "no tone found". A transmission, another mode or the PMR screen
  stops it. The tone mode is not changed.
- One tone for TONE and TSQL, one DTCS polarity for TX and RX (as before).

## 4. Memory channels

- 100 channels **00..99** (the stock numbers of memory group 00). Each holds: frequency, mode + filter, duplex and offset, tone
  mode (OFF / TONE / TSQL / DTCS), the repeater tone, the TSQL tone, the DTCS code and polarity, a name of up to 16 characters.
- **Where they are stored: the SD card, `\OPEN705\MEMORY.CSV`, in CHIRP's generic CSV columns.**
  Why not the EEPROM settings block: block S is 2 KiB for all settings (docs/EEPROM_PRODUCT_SETTINGS.md). 100 channels need about
  4 KiB even packed, and the hot ring of the operating state needs the free pages. The SD card has room, and the file in CHIRP's
  format can be edited on a PC (CHIRP, a spread sheet) and copied back. The table is in RAM. It is read from the card at start
  (as soon as a card is mounted) and with "Load MEMORY.CSV". Every change (MENU Store / Delete, CI-V 09 / 0B / 1A 00) is written
  back 2 s after the last one. Without a card the channels last until power-off ("Memories" says so).
- MENU rows: **Recall memory**, **Store to memory**, **Delete memory**: lists of the 100 channels
  (`07 GB3WR 145.7750 FM -0.600 T88.5`, `08 (empty)`); pick a row, then OK. **Name for Store**: the name the next Store writes
  (empty = the channel keeps its name). **Load MEMORY.CSV**, **Save MEMORY.CSV**, **Memories** (count and the last card result).
- Recall = the channel goes into the VFO (open705 has no memory mode): mode, filter, frequency, duplex and offset, tone mode,
  tone, DTCS code and polarity (the tone keys are stored like a MENU change). Reverse goes off.
- CI-V: 08, 09, 0A, 0B, 1A 00 (docs/CIV.md). Console: `mem` (list), `mem load`, `mem save`.
- RT-core keys: `mem<NN>` (`<Hz>,<mode>,<filter>,<dup 0/1/2>,<offset Hz>,<tone mode>,<tone x10>,<TSQL tone x10>,<DTCS octal>,<n|i>,<name>`;
  empty = empty channel), `memsel`, `memio=load|save`, `memstat` (read only).

### 4.1 The CSV file

Header (the first line with a `Frequency` column; the columns are found by name, in any order, extra columns are ignored):

```
Location,Name,Frequency,Duplex,Offset,Tone,rToneFreq,cToneFreq,DtcsCode,DtcsPolarity,RxDtcsCode,CrossMode,Mode,TStep,Skip,Power,Comment,URCALL,RPT1CALL,RPT2CALL,DVCODE
0,GB3WR,145.775000,-,0.600000,Tone,88.5,88.5,023,NN,023,Tone->Tone,FM,5.00,,,,,,,
```

| Column | Read as |
|---|---|
| Location | the channel 0..99; empty, out of range or taken: the first free channel |
| Name | up to 16 printable characters (`,` and `"` dropped); a quoted name may contain commas |
| Frequency | MHz (`145.775000`), must be a receivable frequency |
| Duplex / Offset | `+` / `-` with the offset in MHz; `split` with the TX frequency in Offset (stored as DUP- / DUP+); `off` (CHIRP's TX inhibit) and empty = simplex |
| Tone | `Tone` = TONE (rToneFreq), `TSQL` = TSQL (cToneFreq), `DTCS` = DTCS; `Cross` = TONE (the encoder only) |
| rToneFreq / cToneFreq | Hz (`88.5`), one of ICOM's 50 tones |
| DtcsCode / DtcsPolarity | 3 octal digits; the first letter (the TX polarity) `N` / `R` |
| Mode | FM (FIL1), NFM (FIL2), WFM, AM, NAM, USB, LSB, CW, CWR, RTTY, RTTYR, DIG (USB-D). DV, DMR, P25 and the other digital voice modes are skipped |

At most 100 channels are taken; the rest of a longer file is counted as skipped. "Save MEMORY.CSV" writes the same columns
(TStep 5.00, Power empty).

### 4.2 A database of repeaters

open705 downloads nothing by itself (no new network service). To load a repeater list:

1. Make a CHIRP CSV file of the repeaters you want, at most 100. Either
   - in CHIRP: File > New, then Radio > Query data source > RepeaterBook (or another source), then File > Save As > CSV; or
   - on repeaterbook.com: search the area, then export the result as a "CHIRP" CSV file; or
   - any spread sheet with the columns above (Location, Name, Frequency, Duplex, Offset, Tone, rToneFreq, cToneFreq, DtcsCode,
     DtcsPolarity, Mode).
2. Copy it to the SD card as `\OPEN705\MEMORY.CSV` (keep a copy: the radio rewrites the file after every change).
3. Put the card in the radio. The channels are read at the next start, or at once with MENU > Receiver > FM / repeater /
   memories > Load MEMORY.CSV. "Memories" shows how many lines were taken, skipped (other modes, more than 100) or bad.

## 5. Not done (and why)

- **No memory mode, call channels or memory groups 01..99, no memory / tone / repeater scan of the channels**: the channels are
  recalled into the VFO. CI-V 08 alone answers FB, 0E (scan) stays FA.
- **No auto repeater, no RPS (DV repeater simplex)**: not asked for, and the IC-705's auto repeater is a US-only feature.
- **Split tones (TONE / TSQL / DTCS mixed, CI-V 16 5D 06..09) and separate TX / RX DTCS polarities**: the application has one tone
  and one polarity (as before 20261225); CHIRP's Cross mode is read as TONE.
- **The noise squelch is not the default**: it needs a radio measurement of the IF-DSP's noise word first (section 2).
- **DCS tone scan uses normal polarity only** (104 codes x 0.6 s = about 1 minute a round).
- **No download of repeater lists in the radio**: it would need a new network service (an HTTPS client for RepeaterBook's API,
  an API key) that the WLAN / OTA design does not have; the CSV path above does the same job.
