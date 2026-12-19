# PMR446 and FM tones (20261218)

open705 has a PMR446 screen for listening to PMR446 radios, and FM tone settings for amateur repeaters.

## Legal note

PMR446 transmission is licence-free in the EU only with type-approved handhelds that have an integral antenna and at most
0.5 W ERP. The IC-705 is not such a radio, so open705 supports PMR446 **receive only**:

- The RT-core refuses every transmission between 446.000 and 446.200 MHz. This covers every source: the screen's TX / TUNE keys,
  CALL, the mic PTT, the headset PTT, CI-V / WLAN / Bluetooth / USB clients, CW break-in, the service console, and the transmit
  frequency of split / dTX. The reason given is `TX blocked: PMR446 - MENU > Receiver > PMR446 TX to unlock (not legal with
  this radio in the EU)` (`O705_TXR_BAND`). The screen shows `TX disabled: PMR446 (MENU > Receiver)`.
- **MENU > Receiver > PMR446 TX** (stored key `pmrtx`, default off; sent as the RT-core's RAM key `txpmr`) unlocks it. This is the
  operator's own decision and responsibility. When unlocked:
  - the power on those frequencies is capped at 5 % (0.5 W of 10 W), whatever RF power is set;
  - every key-up shows the warning `PMR446 0.5 W: not legal in the EU`. EV_TX_STATE carries the flag `O705_TXF_PMR`, and the log
    has `tx: WARNING ... PMR446 (txpmr=1): power capped at 0.5 W - NOT legal with this radio in the EU`.

The code is `pmr_gate()` / `pmr_pct()` in `main/firmware/rtcore/tx.c`. It is kept separate from the airband block (`txair`) of
the SEND-jack work, so the two merge as two independent checks in `ready()`.

## The PMR screen (`main/firmware/app/pmr.c`, `main/firmware/ui/PMR.LAY`)

**Entry:** the **PMR** tile on the MODE sheet (tile 11, the free 12th place of the 4 x 3 grid; MULTI reaches it too). The MODE
sheet was chosen over the BAND sheet for two reasons:
- PMR is an operating mode with its own screen, not a band with stack registers;
- the BAND sheet's 15 tiles are all amateur bands, with no free place.

**Exit:** EXIT / BACK returns to the screen the sheet was opened from. The frequency, mode, filter and squelch of before come
back, and the FM tones of MENU > Receiver (FM tone rows) apply again. Going to MENU and back keeps the PMR screen as it was.

| What | How |
|---|---|
| Channels | 1..16, 446.00625 + (n - 1) x 12.5 kHz (446.00625 .. 446.19375 MHz). FM narrow: FIL2, FM-N deviation |
| Channel up / down | main dial, MULTI, CH- / CH+ keys. One channel per step; there is no free tuning |
| Tone of a channel | TONE- / TONE+ (or a tap on the tone line). TONE+ held = the next group: OFF -> CTCSS 1 -> DCS 023N -> DCS 023I -> OFF; TONE- held = the other way |
| Shown as | `CH 5`, `446.05625 MHz`, `CTCSS 11 (97.4 Hz)`, `DCS 023N` / `DCS 023I`, `no tone` |
| Tones | the 38 standard PMR CTCSS tones (1 = 67.0 .. 38 = 250.3 Hz) and the 83 standard DCS codes, normal (N) or inverted (I) |
| RX / TX | `RX`, `RX TSQL` (tone squelch on), `BUSY` (squelch open and, with a tone, the tone heard), `TX` |
| S-meter | the meter widget |
| Squelch | SQL key (or the line): the next preset 0 / 10 / 20 / 40 / 60 / 90 (default 20). The AF/RF/SQL knob works too |
| Scan | the SCAN key on the screen, or the physical SCAN key. It steps through the channels every 400 ms and stops on a busy one (`SCAN stopped: CH 5 busy`). A channel change stops the scan |
| Message line | the last action, or TX blocked |

The channel's tone works both ways, as on PMR radios:
- receive: the speaker opens only on that tone / code;
- transmit (only when unlocked): the tone is sent.

### Stored keys (application keys of the settings store)

| Key | Value |
|---|---|
| `pmrch` | 1..16. A **lazy** key (`rtcore/eepcfg.c` `lazy_key`, as `rstate`): a dial step does not start an EEPROM commit; it is committed within 10 minutes, with any other commit, or at power-off |
| `pmrtones` | 16 comma-separated tokens, one per channel: `0`, `c<Hz x 10>` (a PMR tone, e.g. `c974`), `d<ooo>n` / `d<ooo>i` |
| `pmrsql` | 0..255, the PMR squelch |
| `pmrtx` | 0 / 1, MENU > Receiver > PMR446 TX (managed key; sent to the RT-core as `txpmr`: a stored key may not have the RT-core key's name, SETTINGS_GET would answer the RT-core's RAM value) |

**rstate (merge note):** the operating state `rstate` (`app/radio.c`, docs/API.md 21) holds the VFO. While the PMR screen is
shown, the VFO is on a PMR channel. On EXIT the VFO of before comes back, so `rstate` normally holds the non-PMR state. To
make "the radio comes back in PMR mode after power-off" work, add a field `pmr=<0|ch>` to `rstate`:
- `rad_state_text()` writes `pmr_on ? pmr_ch : 0`;
- `rad_state_key()` calls `ui_go(SC_PMR)` once the receiver runs when it is not 0.

`pmrch` can then stay as the remembered channel.

## FM tones of the normal screens (MENU > Receiver (FM tone rows))

The stock TONE / TSQL / DTCS of FM, for amateur repeaters:

| Item | Key | Choices |
|---|---|---|
| Tone mode | `fmtmode` | OFF, TONE (encode only), TSQL (encode + decode), DTCS (encode + decode) |
| Tone | `fmtone` | ICOM's 50 CTCSS tones 67.0 .. 254.1 Hz (stored as Hz x 10, default 88.5) |
| DTCS code | `fmdcs` | the 104 DTCS codes (stored `023`) |
| DTCS polarity | `fmdcsp` | normal (`n`) / inverted (`i`) |

These are sent as the RT-core keys `txtone` / `rxtone` whenever the PMR screen is not shown. The RT-core and the IF-DSP use them
in FM only.

## RT-core keys (RAM; docs/API.md 22)

| Key | Value | Effect |
|---|---|---|
| `txpmr` | 0 / 1 | PMR446 transmit blocked (0, the default at every power-on) / unlocked. Setting 0 while armed or keyed on a channel un-keys it |
| `txtone` | token | at every FM key-up: CTCSS = word 61 bits 23..16 the table index + word 00 bit 20; DCS = word 61 bits 8..0 the code (bit 9 = inverted) + word 00 bit 19. These are the IF-DSP's own encoders (`dsp/src/tx.inc`). The receive word 61 comes back at the un-key |
| `rxtone` | token | our IF-DSP's `7E 0B` word (dsp/CONTRACT.md): bits 15..12 kind (1 CTCSS, 2 DCS N, 3 DCS I), bits 8..0 the CTCSS index or the DCS code. It is sent at every receiver start and at once on a change. EV_STATE flags: `O705_ST_TSQL` (0x0800) while a tone is set in FM, `O705_ST_TONE` (0x1000) while it is heard (class-A word bit 9) |

Token syntax (`rtcore/tone.c`):
- `0` = no tone;
- `c<Hz x 10>` = one of the 51 tones of the IF-DSP's table (`c670` .. `c2541`; ICOM's 50 + 150.0 at index 24);
- `d<ooo>n` / `d<ooo>i` = any three octal digits.

Any other value is `ERANGE`.

## Tone squelch in the IF-DSP

The receive detector runs in our IF-DSP (`dsp/src/tone.inc`; images O705RX25Y / 25Z), not on the main CPU:
- The main CPU never sees the demodulated FM audio. It would need the IQ stream and its own FM demodulator.
- The speaker gate in the DSP acts at once, without a 125 ms status-poll round trip.

The DSP keeps the 300 Hz audio high-pass, so the tone is not heard. In FM, the speaker opens only when word 01 bit 11 (the
noise / S-meter squelch) is set AND the tone / code matches; the headset output follows the same rule (bit 21). The USB audio
output is not gated. With kind 0 the audio is bit for bit that of 25U.

Measured in the SHARC model (`dsp/tools/tonecheck.py` groups `tsql`, `dcs`, `tsqlbudget`; FM-N, a 1 kHz tone as voice):

| | Opens | Closes | Stays closed on |
|---|---|---|---|
| CTCSS | 170..335 ms (67.0 / 88.5 / 250.3 Hz at 300 Hz deviation, 254.1 Hz at 500 Hz, also 1 kHz off frequency) | 340..525 ms after the tone stops | the neighbour tones (69.3 / 71.9 vs 67.0 and back, 254.1 vs 250.3, 159.8 vs 162.2), voice only, noise, a tone below 150 Hz deviation |
| DCS | about 430 ms (023 N, 754 N, 023 I on an inverted signal) | about 450 ms | the wrong polarity, 023 vs 025, voice only, CTCSS, noise |

- Limit: CTCSS tones less than about 2 Hz apart are not told apart (ICOM's 150.0 vs 151.4); no such pair is among the 38 PMR
  tones.
- DCS polarity: a 1 bit is a negative deviation, as our own encoder sends it. This is not yet checked against another make of
  radio.
- Cost: about +20 instructions a 48 kHz frame on average (FM-N 1075 -> 1095 of the 5120-cycle budget). The worst frame adds
  about 200, counted from the code. Off, the cost is about 4.

## Tests

- `emu/fw/test_fw_tx.py` `pmr_block`, `pmr_unlock`, `pmr_rxtone`: the TX gate on every channel edge, ARM / TUNE / console / PTT
  after a retune / split, the 5 % cap, the flags, the word-61 / word-00 tone bits, the 7E 0B words, the EV_STATE flags.
- `emu/fw/test_fw_input.py` `pmr_screen`: the screen, dial / MULTI channels, tones, the refused CALL, SQL presets, the busy-stop
  scan, EXIT restoring the state, the stored keys.
- `emu/fw/test_fw_ui.py` golden `pmr`.
- `dsp/tools/tonecheck.py`: the detector.
