# open705 RT-core <-> application API (version 0.6, draft for owner review)

Date: 2026-12-09. Milestone M0, part 2 of docs/PRODUCT_FW_PLAN.md (§2; ARCH_LINUX_SPLIT §7 phase P0).
Machine-readable half: `main/firmware/api/o705api.h`. The two change together; when they disagree, the header is wrong and gets fixed.
M1 status (2026-12-10): the in-chip transport is live (`main/firmware/api/ring.c`, `main/firmware/api/api.c`; the M0 call shim `rt_api.h` is gone):
the application sends every command with `api_cmd()` and takes ACKs and events with `api_event()`; `rtcore_poll()` empties the
command rings in the same main loop (`main/firmware/rtcore/rtcore.c`). Implemented: session, receiver, LCD_FLIP / BACKLIGHT / LED,
REBOOT_BL, SETTINGS_GET / PUT, the TX refusals, and since 0.3 (M1.5, §8) the scope stream, SET_CW, panel key / knob / touch events and EV_POWER;
ENOTIMPL: LEASE, STREAM_* other than scope, BEEP, POWER_OFF, TIME_SET, SETTINGS_EXPORT / IMPORT,
SUB_UPDATE. **The radio image never writes the EEPROM** (build switch `EEP_WRITE_ENABLE=0`, §6.5).

## 1. Layers

| Layer | Directory | Owns | May include |
|---|---|---|---|
| RT-core | `main/firmware/rtcore/` + `main/drivers/` | every pin, bus, DMA, the LCD controller and backlight, the TX state machine and interlocks, the settings store in the EEPROM | anything |
| Application | `main/firmware/app/` | screens, MENU, settings *values*, meters' physics, decoders' glue | `main/firmware/api/*.h` and its own headers only |
| API | `main/firmware/api/` | `o705api.h` (this document), `ring.h` / `ring.c` (the ring), `api.h` / `api.c` (the in-chip transport) | `<stdint.h>` |

`main/firmware/Makefile` target `boundary` fails the build when a file under `main/firmware/app/` includes anything else or uses a register
macro (`REG8/16/32`) or a peripheral address. Diagnostics (`main/diag/`) is the service image and is not bound by this API.

## 2. Version

`O705API_VERSION` = major << 8 | minor, now **0.3** (0.x = draft; 0.2 = M1 rings, 0.3 = M1.5 UI additions, §8). Minor: messages added. Major: a struct or ID changed
meaning. `HELLO` carries the sender's version; a peer with another major gets `ACK(O705_EVERSION)` for everything except
`HELLO` and `CAPS_GET`. The product's build text (header version text, `rt_version()`) is `fw <YYYYMMDDvNN> <12-hex id>`,
first release `20261209v01` (owner decision D5).

## 3. Rules no message can change

1. The TX ban flag, the standard-band table (v19: a WARNING only - TX at any tunable frequency, owner 2026-12-14) and the protection thresholds are RT-core
   constants or RT-core-owned settings. No `SET_*` message exists for them. Lifting the ban is an owner setting in the
   service menu, not an API call.
2. PTT is a lease: `PTT.heartbeat_ms` ≤ 1000 (else `EINVAL`); a missing `TX_HEARTBEAT` drops TX from the RT-core's timer
   IRQ (M2), not from the main loop. `TX_ABORT` is never refused.
3. Every command gets exactly one `ACK(seq, status, detail)`. Unknown type → `EUNKNOWN`; wrong length or a field outside
   its declared range → `EINVAL`. Neither ever faults the RT-core (fuzz test `fw-api`, PRODUCT_FW_PLAN §5.1).
4. There is **no** raw EEPROM write, QSPI write or charger write message. Charger values come only from the gated power
   manager (main/diag/M_POWER.md §1, `power_charger_write_allowed()` inside `i2c_write()`). Settings reach the EEPROM only through
   `SETTINGS_PUT` (§6).
5. In-chip, the application holds a permanent local lease; external transports (M4) need `LEASE` for control messages
   (`ENOLEASE` otherwise) and lose it when the heartbeat, the USB cable or the WLAN link goes.

## 4. Messages

Header (`struct o705_hdr`, 8 bytes, little-endian): `u16 len` (whole message, 8..256), `u16 type`, `u32 seq`.
Type bit 15 set = RT-core → application. Payload structs are packed, fixed size, asserted in the header.

### 4.1 Commands (application → RT-core)

| ID | Name | Payload | Milestone | Answer / notes |
|---|---|---|---|---|
| 0x0001 | HELLO | `o705_hello` (api_version, role, build[32]) | M1 | ACK + `EV_HELLO` |
| 0x0002 | CAPS_GET | – | M1 | ACK + `EV_CAPS` (rx range, `O705_CAP_RX/TX/EEPCFG`) |
| 0x0003 | LEASE | `o705_lease` (ctrl, ttl_ms) | M4 | external transports only |
| 0x0004 | PING | – | M1 | ACK |
| 0x0101 | SET_FREQ | `o705_set_freq` (vfo, hz) | M1 | band follows the frequency (RT-core owns the band table); `ERANGE` outside coverage |
| 0x0102 | SET_MODE | `o705_set_mode` (mode, filter 1..3) | M1 | |
| 0x0103 | SET_PBT | `o705_set_pbt` (width_hz, shift_hz) | M1 | |
| 0x0104..0x010C | SET_AGC / NB / NR / ATT / PREAMP / SQL / AF / RF / MUTE | `o705_set_u8` | M1 | the RT-core starts with AF 0 + MUTE; the application sends its start AF / MUTE before RX_START (v06 default: AF 51, unmuted) |
| 0x0110 / 0x0111 | RX_START / RX_STOP | – | M1 | RF bring-up (PLAN §4.1 step 8), progress in `EV_STATE.rx` |
| 0x0201 / 0x0202 | STREAM_OPEN / STREAM_CLOSE | `o705_stream_open` (kind, ring_id, format, rate) / ring id | M1 scope + RX audio, M2 TX audio, M3 IQ | `ESTATE` while RX is not running |
| 0x0301 | TX_ARM | `o705_tx_arm` (band, power_max, mode) | M2 | `EDENIED` + `o705_tx_reason` in `detail` |
| 0x0302 | PTT | `o705_ptt` (on, heartbeat_ms ≤ 1000) | M2 | |
| 0x0303 / 0x0304 | TX_HEARTBEAT / TX_ABORT | – | M2 | |
| 0x0401 | LCD_FLIP | `o705_lcd_flip` (rect) | M1 | the app draws into its back buffer; the RT-core copies / flips |
| 0x0402..0x0404 | BACKLIGHT / LED / BEEP | `o705_set_u8` / `o705_led` / `o705_beep` | M1 (BEEP later) | |
| 0x0501 / 0x0502 | POWER_OFF / REBOOT_BL | – | M1 | state saved first / watchdog reset into the bootloader |
| 0x0503 | TIME_SET | `o705_time` | M3 | |
| 0x0504 / 0x0505 | SETTINGS_GET / SETTINGS_PUT | `o705_setting` ("key=value") | M1 | §6 |
| 0x0506 / 0x0507 | SETTINGS_EXPORT / SETTINGS_IMPORT | `o705_path` | M1 | optional `\OPEN705\RADIO.CFG` copy (§6.3) |
| 0x0508 | SUB_UPDATE | `o705_sub_update` (confirm token) | M1 | guarded updater, never the boot block |

TX refusal reasons (`enum o705_tx_reason`): `BAN`, `BAND`, `UNLOCK`, `VD`, `THML`, `SWR`, `ID`, `TIMEOUT`, `SUBCPU`,
`NOLEASE`, `FAULT`.

### 4.2 Events (RT-core → application)

| ID | Name | Payload | Rate |
|---|---|---|---|
| 0x8000 | ACK | `o705_ack` (seq, status, detail) | one per command |
| 0x8001 / 0x8002 | EV_HELLO / EV_CAPS | `o705_hello` / `o705_caps` | answers |
| 0x8010..0x8012 | EV_KEY / EV_KNOB / EV_TOUCH | `o705_key` (code, press/hold/release) / `o705_knob` (id, delta) / `o705_touch` | on input |
| 0x8020 | EV_METER | `o705_meter` (S raw, dBm×10, PO, SWR, ALC, Id, Vd, Vin, Iin, THML) | 8-20 Hz |
| 0x8021 | EV_STATE | `o705_state` (rx state, band row, mode, vfo, hz, flags, filter, why) | on change |
| 0x8022 | EV_TX_STATE | `o705_tx_state` (off/armed/on, reason, ban, flags (v19): bit 0 outside the standard bands, bit 1 below 1.8 MHz = no LPF - warnings only) | on change (M2) |
| 0x8023 | EV_FAULT | `o705_fault` (code, pc, addr) | on fault / at start for the previous start's fault |
| 0x8024 | EV_POWER | `o705_power` (source, pack, level, charge, vin) | 1 Hz |
| 0x8025 | EV_GPS | `o705_gps` | 1 Hz (M3) |
| 0x8026 | EV_STREAM_XRUN | ring id | on overrun |
| 0x8027 | EV_SETTING | `o705_setting` | answer to SETTINGS_GET |
| 0x8028 | EV_BOOT | `o705_boot` (confirm result, settings source, card, bootloader version + text) | once the card and the settings are known, again when confirm() has returned (M1) |

`o705_state.rx` (`enum o705_rx`): `NOT_STARTED`, `STARTING`, `RUNNING`, `HELD` (PLL unlocked hold ≥ 25 MHz), `UNLOCKED`,
`FAILED` (then `o705_state.why`, `enum o705_rx_why`: image, rails, FPGA, IF-DSP, link, RF path, sub-CPU). `band_row` = index in
the RT-core's band list (630 m = 0 .. 70 cm = 14, 0xFF outside the amateur bands); `flags` = `O705_ST_*` (MUTED, PRE1 / PRE2,
ATT, TUNED, SQL_OPEN, NB, NR, AGC << 8). `o705_meter.dbm_x10` is the calibrated level of docs/SMETER_CAL.md; `s_raw` below
`O705_SM_FLOOR_RAW` (30) is the noise floor (shown "<"). The application starts the receiver (RX_START) when EV_BOOT
reports confirm()'s result (PRODUCT_FW_PLAN 4.1 steps 7-8): an RF failure is a screen line, never a failed start. The
application keeps its splash up until the receiver reports RUNNING / HELD (or the start failed, or 20 s passed) and only then
draws its home screen (20261215v06, owner 2026-12-15). The RT-core alone starts with AF 0 and MUTE until SET_MUTE 0 / SET_AF;
the application sends its start audio ahead of RX_START: since 20261215v06 by default `bootmute=0` = `af=` (51) and `mute=`
(0), i.e. audible from the start; `bootmute=1` = AF 0 + MUTE (the night rule). MUTE = AF 0 and the AF gate closed; the
S-meter goes on.

### 4.3 Status codes (`ACK.status`)

| Code | Name | Meaning |
|---|---|---|
| 0 | OK | done |
| 1 | EINVAL | malformed (length, field outside its declared range) |
| 2 | EUNKNOWN | unknown type |
| 3 | EVERSION | other major version |
| 4 | ERANGE | valid field, value outside what the radio can do |
| 5 | ESTATE | not possible in this state |
| 6 | EBUSY | an operation of the same kind is still running |
| 7 | ENOLEASE | control message without the lease (external transports) |
| 8 | EDENIED | refused by an RT-core rule (TX ban, write outside the settings block, ...) |
| 9 | EIO | hardware / bus / card error |
| 10 | ETIMEOUT | |
| 11 | ENOSPC | settings block or ring full |
| 12 | ENOTIMPL | known message, not implemented in this release |

## 5. Transports

### 5.1 In-chip (M1)

Single-producer / single-consumer rings (`struct o705_ring`, 32-byte header + `n_slots` × 256-byte slots) in the area
0x20500000-0x206FFFFF (PLAN §1.5, uncached once the MMU is on): one command ring, one event ring, one ring per stream.
`head` is written only by the producer, `tail` only by the consumer; empty = `head == tail`, full = `head - tail ==
n_slots` (the producer counts `drops` and, for streams, raises `EV_STREAM_XRUN`). M1 runs both sides in the same main
loop (`api_cmd()` → ring, `rtcore_poll()`); the OSTM 1 kHz tick (before M2) moves the TX interlocks into the IRQ without
changing the API.

M1 implementation (`main/firmware/api/ring.c`, `api.c`, `main/firmware/rtcore/rtcore.c`): `n_slots` must be a power of two (the counters wrap at
2^32), slots of 256 bytes; the producer writes the slot, then `head` (DMB between), the consumer reads the slot, then moves
`tail`. Two pairs in section `.rings` at 0x20500000: the application's (`api_app_cmd` 16 slots / `api_app_ev` 32) and a second
local client's (`api_aux_cmd` / `api_aux_ev`; the emulator suites drive the RT-core through it, with the same checks).
An ACK goes back on the event ring of the pair the command came from; the other events go to the application only. A slot
whose length field is outside 8..256 is taken and answered `EINVAL` with its seq; a full event ring counts a drop
(`rt_ev_drops`), it never blocks. LCD: the application draws RGB565 into its back buffer at `O705_LCD_BACK` (0x20940000,
rows of 480) and sends `LCD_FLIP(rect)`; the RT-core copies that rectangle into the controller's front buffer.

### 5.2 External (M4)

The same messages, framed: `0x7E`, header + payload, CRC-16/CCITT over both, over the second USB CDC function and
over CC3120 TCP. A CI-V gateway maps a subset (frequency, mode, PTT through the lease) for WSJT-X / fldigi.

## 6. Settings (owner decision D3, 2026-12-09)

Evidence and full design: **docs/EEPROM_PRODUCT_SETTINGS.md** (every EEPROM access of stock 1.40, checked against 1.41;
restore analysis; record format; wear budget; I2C rules). This section is the API's part of it.

### 6.1 Where

**Settings live only in the radio's EEPROM, in a free block of open705's own.** Not on the SD card.

| Item | Value |
|---|---|
| Free range | stock 1.40 / 1.41 never accesses logical **0x3D470..0x3FB3F** (EEPROM_PRODUCT_SETTINGS §1.5, conditions in §1.4 C) |
| S, settings block | logical **0x3E800..0x3F7FF**: copy A on device **0x51** (IC705), copy B on device **0x53** (IC706), memory **0xF400..0xFBFF** each = 8 physical 256-byte pages per copy (20261216v04, owner-approved: 2 KiB; 0x3E800..0x3EFFF / 0xF400..0xF7FF = 1 KiB before - a copy of that era loads unchanged, its length is in the header) |
| V, state block | gone in 20261216v04 (never enabled): S took its memory 0xF800..0xFBFF |
| Header | `struct o705_eep_cfg_hdr`, 16 bytes: magic "O7CF", version 1 (unchanged by the 2 KiB block), flags (bit 0 = "eeporig saved"), payload length (≤ 2032; ≤ 1008 before 20261216v04), sequence (+1 per commit, serial arithmetic), CRC-32 (zlib) over header bytes 0..11 + payload; bytes after the payload 0xFF |
| S payload | the RADIO.CFG text: ASCII `key=value\n` lines, first line `cfgver=1`, unknown keys kept; key set in EEPROM_PRODUCT_SETTINGS §4.3 |
| Commit (S) | nothing when the text is unchanged; else into the **other** copy with sequence + 1, payload pages first, header page last, every page read back; a failed page stops the commit and the old copy stays current. Power-cut safe |
| Reading | the valid copy with the higher sequence; a copy that cannot be read is "unknown", never "empty" (then: "settings unreadable", no write); neither valid → built-in defaults + banner |
| Writer | ONE static routine in the RT-core settings store (`eep_blk_write`): devices 0x51 / 0x53 only, aligned 256-byte pages only, S (0xF400..0xFBFF since v04) only, settings commit only; static asserts against calibration, chip-ID, TRV7 and the stock range. `i2c_write()` keeps refusing channel 0 and devices 0x50..0x57 for every other caller |
| Wear | whole 256-byte pages (one cycle each, 10⁶ cycles); S at most 32 commits per power-up (a commit writes only the pages that differ, page 0 always); no write below the battery threshold or while TX is active |
| Never written | ICOM's adjust / calibration block 0x3FD00..0x3FE93; the chip-ID block 0x3FF80..0x3FFFF (a mismatch makes ICOM rewrite the calibration); the owner's TRV7 record 0x3E000..0x3E06F; everything ICOM uses (0x00000..0x3D46F, 0x3FB40..0x3FFFF) |

Constants in `o705api.h` (v04: the V constants `O705_EEP_ST_*`, `O705_EEP_MEM_ST` are gone): `O705_EEP_CFG_LO/HI`, `O705_EEP_DEV_A/B`, `O705_EEP_MEM_CFG`,
`O705_EEP_PAGE`, `O705_EEP_CFG_COPY` (0x800 since v04), `O705_EEP_CFG_MAGIC`,
`O705_EEP_STOCK_FREE_LO/HI`, `O705_EEP_ICOM_CAL_LO/HI`, `O705_EEP_ICOM_ID_LO/HI`, `O705_EEP_TRV7_LO/HI`; the header
asserts at compile time that S lies inside the stock-free range and clear of every ICOM / TRV7 record.

### 6.2 How the application uses it

`SETTINGS_GET("key")` → `EV_SETTING("key=value")`; `SETTINGS_PUT("key=value")` → ACK (`ENOSPC` when the 2032-byte (20261216v04; 1008 before)
payload would overflow, `EBUSY` after 32 commits in one power-up: kept in RAM until the next start). Keys owned by the
RT-core (charger manager on/off and pack type, `dialdiv`, M4: the WLAN keys `wlan*` and the Bluetooth keys `bt*` - sections 16 / 17) are checked there (secrets: `wlanpass` / `btpin` are answered `***` by `SETTINGS_GET`; `wlanstat` / `btstat` are read-only live values, never stored); the TX-ban state and the protection
thresholds are read-only (`EDENIED`) and never stored as writable keys. Every other key is application data that the
RT-core stores without interpreting it. The operating state (VFO A/B, band stacks, last AF) is in S too since 20261218v25, as LAZY keys
committed seldom (section 21); block V never came.

### 6.3 RADIO.CFG

`\OPEN705\RADIO.CFG` on the SD card is **only an optional export / import**: `SETTINGS_EXPORT` copies the block's text to
the file, `SETTINGS_IMPORT` copies the file's lines into the block after a confirm screen. The radio never needs the file
and never reads it at start (M0 only notes whether it exists).

### 6.4 Restore and the gate before the first write

- **Restore ICOM alone returns the radio to stock in behaviour** (EEPROM_PRODUCT_SETTINGS §2-§3): stock never reads the
  block, so its content is harmless; ICOM's updater and Restore ICOM leave the EEPROM alone; stock main rewrites the
  sub-CPU application at its first start. Erasing the block is **not** required.
- For a byte-exact stock EEPROM: before the first-ever write the RT-core saves S and V of both chips (4 KiB) to
  `\OPEN705\EEPORIG.BIN` and stores their CRC-32 as key `eeporig`; "Full restore to ICOM" offers writing them back
  (0xFF without the file) as an optional step before Restore ICOM.
- Gate for M1 (before any write): unit tests of `eep_blk_write` refusals (device, address, length, alignment); the
  canary run on :8099 under stock 1.40 (block filled with a pattern; boot, resets, SD save/load, CI-V clone; block
  unchanged, RIIC trace never addresses it); commit and power-cut tests; then a read-only dump of 0x3E000..0x3F7FF on
  the radio (factory content, TRV7) before the first write.

### 6.5 The store in M1 (`main/firmware/rtcore/eepcfg.c`) and the build switch `EEP_WRITE_ENABLE`

- `EEP_WRITE_ENABLE=0` (default; **every image that may go to the radio**, `out/fw/OPEN705_<ver>.FWM`): the store is RAM only,
  starting from the built-in text `cfgver=1`. The EEPROM block is neither read nor written; the raw write path is not compiled
  in. `SETTINGS_PUT` keeps the value in RAM and answers `OK` with `detail` 1 ("RAM only"); the log says "EEPROM write disabled
  in this build". `CAPS` has no `O705_CAP_EEPCFG`; `EV_BOOT.settings_src` = defaults.
- `EEP_WRITE_ENABLE=1` (`out/fw/OPEN705_<ver>_EEPW_EMU_NOT_FOR_RADIO.FWM`, version text `fwEEPW ...`, emulator only until the
  coordinator enables EEPROM writes): block S exactly as §6.1 / EEPROM_PRODUCT_SETTINGS §4-5 - both copies read at start, the
  one writer `eep_blk_write()` (0x51 / 0x53, whole aligned pages of 0xF400..0xFBFF (v04), inside a commit only; refusals counted),
  payload pages first, page 0 last, every page read back, ACK polling ≤ 10 ms; `EEPORIG.BIN` + `eeporig=` before the first
  write (no card, a write error or an existing different file = no EEPROM write, `EIO`); 32 commits per power-up (`EBUSY`);
  `ENOSPC` over 2032 bytes (v04); read-only keys (`cfgver`, `eeporig`, `txban`, `swrlimit`, `vdlimit`, `thmllimit`, `idlimit`)
  `EDENIED`; `dialdiv` 1..8 (`ERANGE`). (Block V was never written; v04 gave its memory to S.)
- The application asks for its keys (M1.5: the 35 managed keys of main/firmware/app/menu.c: `bl`, `theme`, `home`, `af`, `bootmute`, `dialdiv`, scope, meter, transverter and CW keys) with `SETTINGS_GET` when the first `EV_BOOT` arrives, and puts them all with `SETTINGS_PUT` when the menu is left with a change (RAM only in this build).

## 7. The M0 call shim (`main/firmware/api/rt_api.h`): removed in M1

Every call of the shim became its message: `rt_boot_info()` → `EV_BOOT`, `rt_rx_state()` → `EV_STATE`, `rt_key_event()` →
`EV_KEY`, `rt_last_fault()` → `EV_FAULT`, `rt_version()` → `EV_HELLO.build`, `rt_text()` / `rt_clear()` / `rt_bar()` →
the application's own drawing into its back buffer (`main/firmware/app/gfx.c`) + `LCD_FLIP`.

## 8. Version 0.3 (M1.5, 2026-12-10): what the operator UI needed

Minor version: messages and fields added, nothing changed meaning (the only touched field, `o705_power.rsv`, was reserved).
The application (main/firmware/app) reaches the radio only through these; `make boundary` still checks it.

| ID / item | Name | Payload | Notes |
|---|---|---|---|
| 0x0120 | SET_CW | `o705_cw` (mode, wpm, weight, ratio, reverse, debounce_ms, practice, level_pct, pitch_hz, dot_mem, dash_mem) | the keyer core runs in the RT-core (`main/firmware/rtcore/cw.c` + `cw_keyer.c`, KEY jack AN4 / AN5, docs/CW_KEYER.md); practice = side tone only, never a transmitter. Side tone = the IF-DSP's own (word 00 bit 21, alone) only while the running program reports 7E 00 capability bit 7 (`O705_CAP_STONE`), else the beep oscillator (word 44); level = words 50 / 52 x level / 100. EINVAL outside the `cw_cfg_check` ranges, pitch 300..900 |
| 0x0201 | STREAM_OPEN scope | `o705_stream_open` kind 1, ring_id `O705_RING_SCOPE` (1), format `O705_SCOPE_FMT_240` (1), rate 10 / 20 / 30 frames a second | ESTATE while RX is not running; a second OPEN changes the rate; RX_STOP closes it (EV_STATE flag `O705_ST_SCOPE`). v22: while keyed in a voice mode on a narrow span (0..3) the stream carries the TRANSMIT monitor (IF-DSP 23Y: the transmit output on the same bin axis, bin 120 = the carrier; `o705_scope_frame.flags` bit 3 set); CW / TUNE and the wide spans: no frames while keyed |
| 0x0202 | STREAM_CLOSE | `o705_set_u8` ring id 1 | |
| 0x0203 | SCOPE_CFG | `o705_scope_cfg` (span 0..8, avg 0..8) | kept while closed; ERANGE for span > 5 above 25 MHz (the IF window, SM p76) |
| 0x8029 | EV_SCOPE | `o705_scope_frame` (seq, span, flags, nbins 240, bins[240]) | only in the scope stream ring (`api_scope`, 8 slots, section .rings), read with `api_stream_get(O705_RING_SCOPE, ...)`; a full ring drops the frame and raises EV_STREAM_XRUN(1) at most once a second. The RT-core reads the class-C replies of our IF-DSP program (main/drivers/ifdsp.c) and sends word 6C again when no frame came for 1 s |
| 0x802A | EV_CW | `o705_cw_ev` (key, ch, practice, tone 0 / 1 beep / 2 DSP) | on a key change or a decoded character |
| EV_KEY codes | | `O705_KEY_POWER` 1 (as 0.2: PRESS on a short release, HOLD at 2 s); `O705_KEY_PANEL` 0x10 + bit of the sub-CPU key bitmap (docs/UI_PHYSICAL_KEYS.md) | panel keys: PRESS on the down edge, HOLD once at `O705_KEY_HOLD_MS` (600), RELEASE on the up edge. Read 10 times a second, only while PWRS is held (the ladders' pull-ups are on the switched 3R3V) |
| EV_KNOB | | ids MAIN (steps = counts / `dialdiv`, the RT-core's key), MULTI (detents of 4 counts), AF (DIAL-B counts), PBT = 4 (DIAL-A counts, new) | sent at most every 20 ms with what was gathered; encoders sampled every pass, from bg_poll and from `api_sample()` |
| EV_TOUCH | | `o705_touch` x, y in screen pixels; down 1 = pressed / moved (25 a second while down), 0 = released | main/probes/panel/touch.c, the stock default calibration |
| EV_POWER | | `o705_power`: vin_mv (DC jack) and **vd_mv** (PA supply VDL; was `rsv`) from the sub-CPU analog report every 2 s, read only; level_pct 0xFF = unknown | **Iin is not given**: it needs a charger register write (ADCOption), which only the gated charge manager may do (not in the product yet): `o705_meter.iin_ma` = `O705_NA16` (0xFFFF), the UI shows "Iin --" |
| CAPS flags | | `O705_CAP_SCOPE` 0x08, `O705_CAP_STONE` 0x10 (known once RX runs: ask again), `O705_CAP_PANEL` 0x20, `O705_CAP_CW` 0x40; `n_streams` 1 | |
| api.h | `api_time_ms()`, `api_sample()`, `api_lcd_back()`, `api_stream_get()` | | the RT-core writes its millisecond time into `api_clock_ms` every pass and every bounded wait; `api_sample()` calls the RT-core's registered encoder sampler (the UI calls it inside long drawing loops: no quadrature edge lost while a 3D frame is drawn); `api_cmd()` no longer uses up a seq when the ring is full |

The application keeps a 64-entry command queue in front of the 16-slot command ring (`app_cmd()`, main/firmware/app/home.c) and sends its
screen updates as LCD_FLIP rectangles from a dirty list (main/firmware/app/gfx.c: it draws into its own canvas, composes the finished rectangle
plus the knob popup's overlay into the back buffer, then flips: no flicker, nothing half-drawn reaches the panel).

### 8.1 v08 additions (same version 0.3)
- `POWER_OFF` is implemented: ACK, then deep standby (main/firmware/rtcore/power.c, main/diag/m_power.c deep_standby without the charger manager:
  POWER key the only wake source, every port-mode pin an input, watchdog stopped, sub-CPU standby). The application sends it when POWER
  is held 2 s; the console has `poweroff`.
- `EV_FAULT` code `O705_FAULT_RX_RESTART` (0x0100): the RT-core's RX health watchdog restarted the receiver (addr = reason: 1 scope frames
  stopped for 2 s, 2 reply flood > 4000 words a second, 3 the 6C word refused 3 times, 4 console `rx restart`; pc = the start's status).
  At most one restart in 20 s and 3 automatic ones per power-up.
- RT-core setting key `widespan` (0 / 1, default 0): scope spans 4..8 (the wide path) are refused (ERANGE) unless it is 1.

## 9. Version 0.4 (M2, 2026-12-13): transmit (`main/firmware/rtcore/tx.c`, `tick.c`; build switch `TX_BUILD`)

`TX_BUILD=1` (default of main/firmware/Makefile): the transmitter, the 1 kHz OSTM0 interrupt (GIC 134, the only interrupt enabled) and the (v12: IF-DSP **23K** 2d8a136f, 105144 B, instead of 23J below)
transmit pair **OWN18T (618af177) + IF-DSP 23J (adb9af12)** built in instead of OWN18 + 24D (the pair receives as the RX pair: no
reload for transmit). `TX_BUILD=0`: the M1 behaviour (every TX request `EDENIED` + `BAN`, interrupts masked, OWN18 + 24D).

| Item | Meaning |
|---|---|
| `txenable=0/1` (SETTINGS_PUT / GET) | RT-core key, **RAM only, 0 at every power-on**; the owner sets it in MENU. 0 = every TX_ARM / PTT refused `EDENIED` + `BAN`; setting 0 while transmitting un-keys (`BAN`) |
| `txtimeout=1..600` | transmit time-out in s (default 180), RT-core key, RAM only |
| TX_ARM | `o705_tx_arm`: band edges (v19: informational only - TX at ANY tunable frequency, owner 2026-12-14; until v18 the receive frequency had to lie inside them AND inside a ham band), power 0..100 % (DRIV / POCV as main/diag/m_tx.c), `mode` = `O705_TXMODE_TUNE` (0xFE, the carrier) - other modes `ERANGE` in this step; `rsv[0]` = CW break-in delay x 10 ms (later). Checks: txenable, receiver running on the TX pair (v19: no band check), open sub-CPU firmware >= 2.00, 7E 00 caps bit 1. While ON a second TX_ARM changes the power only |
| PTT(on, heartbeat_ms 1..1000) | on: key-up (all checks again, 7E 00 polled, analog report, PLL lock >= 25 MHz, sub-CPU hold FD 30); the lease = heartbeat_ms, renewed by PTT on / TX_HEARTBEAT. off: un-key to ARMED. Refused: `EDENIED` + reason |
| TX_HEARTBEAT | renews the lease (`ESTATE` when not ON) |
| TX_ABORT | never refused: un-key, OFF, reason `ABORT` |
| EV_TX_STATE | `o705_tx_state` state 0 off / 1 armed / 2 on, reason, ban (= TX not enabled), flags (v19: O705_TXF_OUTBAND 01 outside the standard bands, O705_TXF_NOLPF 02 below 1.8 MHz, O705_TXF_PMR 04, O705_TXF_PAPROT 08, O705_TXF_NOBIAS 10 (20261228: keyed with PA bias 0 / 0 = no RF output); warnings, never a refusal: TX at any tunable frequency, owner 2026-12-14), on every change |
| EV_METER while ON | po_x10w, swr_x100, alc, id_ma, vd_mv, thml (raw) at 10 Hz from FORL / REFL / IDL and the FD 31 answers; s_raw 0 |
| reasons | + `DSP` 12 (no transmit caps, TXERR, IF-DSP silent, a key word not taken), `STATE` 13 (not armed / receiver not running), `ABORT` 14 |
| receive commands while the transmitter holds the IF-DSP | `ESTATE` (RX_STOP: un-key first, then stop) |
| `O705_KEY_MICPTT` 0x30 | EV_KEY of the microphone PTT line (reserved; sampled in a later step) |
| CAPS | `O705_CAP_TX` in a TX_BUILD=1 image |

Interlocks run in the 1 kHz interrupt and act with the main loop stalled (single PSR writes: SCTXS low, receive supplies on;
the main loop then finishes the stock un-key and reports the reason): time-out, lease, sub-CPU silent (no FD 31 answer 350 ms),
thermistor / temperature level 3, PA supply, IF-DSP TXERR / silent (E0000012 every 200 ms, 700 ms), PLL unlock >= 25 MHz 3 ms,
SWR (rho >= 511 or REFL >= 900) and Id (>= 3 A), 3 samples 2 ms apart. DSP words: the stock adjust-mode carrier (DIAG08S),
scope off during the transmission and open again after, whole reply blocks drained before a word, every key word checked,
refresh = the wanted key word 00800912 every 200 ms, no word 00 without bit 23 while keyed unless un-keying.

## 10. Version 0.5 (M2 step 2, 2026-12-13, product v12): modes, CW keying, mic PTT, the application's transmit UI

Transmit pair now **OWN18T (618af177) + IF-DSP 23K (2d8a136f, 105144 B)** (23J's false TXERR watchdog fixed, stock SPORT2 enable
sequence; TXERR semantics unchanged).

| Item | Meaning |
|---|---|
| TX_ARM `mode` | `O705_TXMODE_TUNE` or `O705_MODE_USB / LSB / CW / CWR / AM / FM`; RTTY / WFM / DV / data `ERANGE`. A mode must equal the receiver's mode (else `EDENIED` + `STATE`); a SET_MODE to another mode while ARMED = OFF + `STATE` (arm again) |
| words of a mode (from receive, main/diag/M_TXMOD.md 2 / 4, m_txmod.c `auto`) | the receiver's block stays; word 22 = `22 cc cc 13` (USB 00, LSB 01, CW 02, CW-R 03, AM 0A, FM 0C / 0B as the receiver), word 01 with the AF gate (bit 11) closed; word 00 state 2 = `00800000 | (rx word 00 & 79E1) | 02` (voice) / `06` (CW), word 58 = `58000080` (voice: mic gain 128) / `58000000` (CW) right after state 2, state 3 = state 2 `| 410` 4 ms later (stock, AGC on: USB `00800102 / 00800512`, CW `00800106 / 00800516`); MICBS (DM D/A channel 4) 255 in a voice mode (v22: already from the ARM in a voice mode and held across the overs, written in receive by a short bus loan, channel 4 only; 0 when disarmed / TX disabled / armed in CW or TUNE); un-key: (CW key up), state 2, the receive word 00 (bit 9 clear), then the receiver's words 58 / 01 / 22 back. The refresh every 200 ms sends the current word 00 (the TXERR poll E0000012 goes on) |
| CW keying | the KEY jack is sampled in the 1 kHz interrupt (TX_BUILD=1; cw.c `cw_irq`), the keyer (iambic / ultimatic / bug / straight, SET_CW) runs there; every change of its output is queued with its time; the main loop and the UI's `api_sample()` turn the queue into key words: down = state 3 `| 00210000` (`00A10516`), up = state 3 (`00800516`). Element timing exact in the queue; the word itself leaves with the main loop's latency (emulation: each element 60 +- 10 ms at 20 wpm, mean +- 3 ms) |
| CW semi break-in | TX_ARM CW / CWR with `rsv[0]` = delay x 10 ms (> 0): while ARMED, the paddle keys the transmitter (full key-up, all checks); the first element starts after the key-up (~180 ms in the emulator) and the rest keep their spacing (the queue is replayed with that delay); `rsv[0]` x 10 ms after the last element: un-keyed back to ARMED. Lease: **TX_HEARTBEAT while ARMED with break-in renews an armed lease of 1000 ms** (else `ESTATE` as before); without it the paddle keys nothing; a break-in transmission's PTT lease is 1000 ms, renewed by TX_HEARTBEAT |
| `o705_ptt.rsv` | the PTT source: `O705_PTT_SRC_SCREEN` 0, `O705_PTT_SRC_MIC` 1 (> 1 `EINVAL`). MIC: refused (`STATE`) unless the debounced mic PTT is pressed; the RT-core un-keys (to ARMED) when it is released, whatever the application does |
| `O705_KEY_MICPTT` 0x30 (EV_KEY) | live: MICPTT P5_5, **high = pressed** (SM p81: Q251 2SA1832 collector -> MICPTT, R264 47 k to ground; docs/HW_INVENTORY.md "active high"; the 0.4 header comment "low = pressed" was wrong), sampled in the 1 kHz interrupt, 20 ms debounce; PRESS / RELEASE; a line that reads pressed at power-on is ignored until it has been seen released |
| TX LED | unchanged from step 1: FC 02 06 FE (sub-CPU mode 0) at the key-up = red, FC 02 01 FE (mode 2) after the un-key = green |

The application (main/firmware/app, v12): status-bar key **TX** on MAIN / ANALOG / DUAL / SCOPE (tap = transmit in the receiver's mode / back
to receive, hold = TUNE; red box "TX" / "TUNE" while ON, dim while TX is not enabled); MENU > Receiver: **TX enable** (the RT-core's
`txenable`, never stored, off at every power-on), **RF power** (`txpower`, 0..100 %, default 10, stored), **TX time-out**
(`txtimeout`, RT-core, RAM), **Transmit** (state / reason, read only); MENU > CW keyer: **Break-in (semi)** (`cwbkin`, 0 = off
(PTT only, default), else x 10 ms). Every transmission is PTT(on, 500 ms) renewed by TX_HEARTBEAT every 150 ms from the application's
loop; mic PTT = PTT(source mic) on EV_KEY MICPTT PRESS, PTT off on RELEASE; with break-in on in CW the application keeps the RT-core
ARMED in CW and heartbeats it. The meter widget shows Po while ON (when S was shown), with Po / SWR / ALC (raw 0..1023 as %) / Id
from EV_METER; the S-meter keeps its last value during TX. Refusals and drops: "TX disabled: <reason>" / "TX off: <reason>" on the
message line. Tuning / mode / filter changes are ignored while ON. VOX / BK-IN and dTX keys: "not available yet".

## 11. Version 0.6 (product v13, 2026-12-13): the S-meter below the raw floor (PAVG)

| Item | Meaning |
|---|---|
| source | our IF-DSP program's debug word `E0000010` = PAVG (IEEE float, power), read by rx.c at the meter rate (8 Hz) with `ifd_dbg_raw` (replies drained first; the answer is the first word of the next block; an answer whose top nibble is not 2 / 3 - a status, flags or scope word came first - is skipped). Never while the transmitter holds the IF-DSP (rx_poll does not run then), never while held. No answer (ICOM's program, an image without the word): the M1 rule stays |
| radio fit (7.074 MHz, 24D, HP 8642B, out/radio2/pavg_cal.txt) | 10 log10(PAVG) = 0.97 x dBm - 3.7 (PRE off), +-0.7 dB from -115 to -80 dBm; PRE on gave the same PAVG; floor about -121 dBm |
| mapping | level = 10 log10(PAVG) / 0.97 + offset; offset per band row (630 m .. 70 cm, outside) x PRE / ATT, start 3.7 / 0.97 dB (+ 20 dB with ATT), self-calibrated where both detectors are valid (raw >= 40, level <= -80 dBm, PAVG >= its floor + 10 dB, both readings steady within 0.5 / 1 dB): offset += (S_cal - level) / 16 per reading. 10 log10 in integer (exponent + 64-entry log2 table; no float in the image). PAVG smoothed 1/4 a reading, steps over 3 dB taken at once; its floor = the running minimum, rising 0.08 dB/s |
| EV_METER | below raw 30: `dbm_x10` = the PAVG level (never above the raw floor's reading), `s_raw` bit 15 `O705_SM_EXT`; below the PAVG floor + 3 dB: that value with bit 14 `O705_SM_LE` (shown "<="). `s_raw & O705_SM_RAW_MASK` = the raw detector. From raw 30 up: the raw calibration as before, no flag |
| application | the S text, the dBm text and the needle use `dbm_x10`; "<=" from `O705_SM_LE` (with EXT) or raw < 30 (without). Squelch stays on the raw calibration |
| console `status` | `; PAVG <dB> floor <dB>, offset <dB> (row r st s, n cal), shown <dBm> (PAVG) (<=) (reads, not taken)` |

### 11.1 Service console `tx` (v13, for remote tests on the radio)

`tx enable on|off` (= MENU TX enable, RAM), `tx power <0..100>`, `tx tune <1..10 s>` (carrier, stops by itself), `tx mode
usb|lsb|cw|am|fm` (sets the receiver's mode too: a mode transmits only from receive in it) + `tx key <1..10 s>` (CW: the key held
down), `tx off`, `tx status` (state, TX enable, last console result and the RT-core's reason, Po / SWR / ALC / Id / Vd / THML, the last
16 words 00 with their ms, the `tx` describe lines). The console is one more API client inside the RT-core (main/firmware/rtcore/tx.c
tx_console / tx_con_poll): TX_ARM (band = the ham band of the receive frequency), PTT(on, 500 ms) renewed by TX_HEARTBEAT every 150 ms
from the main loop until the time is over, then PTT off - through tx_command / tx_setting / rx_command, so TX enable, every check and
every interlock apply; a stalled main loop loses the lease in the timer interrupt. Test fw-tx/console.

## 12. Product v15 (2026-12-13, API version unchanged 0.6): mic gain, microphone monitor, mic PTT debounce

| Item | Meaning |
|---|---|
| `txmicgain=0..100` (SETTINGS_PUT / GET) | RT-core key, RAM, default 25 (v19; 50 until v18): word 58 byte 0 = round(pct x 255 / 100) (25 % = `0x40`, 50 % = `0x80` = v14's fixed value; 100 % = `0xFF`). A change while transmitting in a voice mode sends the new word 58 at once. The application stores its own key `micgain` (MENU > Receiver > **Mic gain**) and sends `txmicgain` at start and on every change. Console: `tx micgain <0..100>` |
| voice key-up | `7E 02 00 00` first (IF-DSP transmit source = ICOM's mix: microphone x word 58 byte 0 / 128 unless word 00 bit 2, USB MOD x byte 2 unless bit 1; dsp/CONTRACT.md 7 - the DSP's own default, now explicit), then the words of 10 unchanged (USB `00800102`, `580000xx`, `00800512`) |
| microphone monitor | the 200 ms refresh reads the IF-DSP's class-0 flags (bit 5 voice detector on the microphone, bit 15 RF ramp > 0) and the class-2 COMP meter that come with the E0000012 answer: `tx status` line `tx: mic: gain .., DSP voice det. ON/off (on Nx), RF ramp seen / not seen, COMP ..; polls .. flags .. meter ..; PTT edges .., early rel. held ..`, the same text in one log line after every voice transmission. Class-0 words arrive only when the flags change |
| mic PTT | press: stable 20 ms; release: stable **50 ms**; the line is not judged for **150 ms** after the key-up / un-key switching (MICBS = IC261 on / off, supplies); a mic-keyed transmission lasts at least **250 ms** (an earlier release is acted on then, logged "held to the minimum key time"). Tests fw-tx/mic_bounce, fw-tx/micgain |
| v16: `tx tone on|off` (console) | only while keyed in a voice mode: `7E 02 03 00` = the IF-DSP's internal 1 kHz test tone as the TX source (23O), off = `7E 02 00 00`; switched off before the un-key word (after an interlock right after it). Transmit pair IF-DSP now **23O** (dab908f7, 106068 B). The mic monitor also reads the 23O debug words E000001C (mic peak since the key, float) / E000001E (SPORT3 B words) while keyed in a voice mode (like E0000012: read only, our program only) |
| v17: `tx key <s> tone` (console) | keys the voice mode of `tx mode` with `7E 02 03 00` (test tone) as the source from the key-up (sent in place of `7E 02 00 00` before the mode words; one key-up only; refused in CW); `7E 02 00 00` at the un-key, also after a failed key-up. Mic monitor: E000001C read at key + 300 ms = "mic peak 0-300 ms", later readings above it = "NEW MAX after 300 ms" (value, time, count), voice-detector polls after 300 ms; 23O has no RMS word (docs/TX_OWN.md 6) |
| 20261227: `tx play <file.WAV>` (console only) | a mono 16-bit PCM WAV (8 / 12 / 16 / 24 / 48 kHz) from `\OPEN705\REC` for one key in the console mode (USB / LSB only; TX enable on; 1..10 s = the file + 1 s, the end of the file un-keys). The samples go to the IF-DSP microphone mix: DCR_PLAY R (L = 0) x word 58 byte 1 / 128 x the mic gain (byte 1 = 0x80 for this key only), the source stays `7E 02 00 00`, so the band pass, the limiter, the SSB low pass and CESSB (`7E 0E`) act on it as on the microphone. A full-scale sample = a microphone input of 0.5 FS (the x 2.0 make-up of MIC1 is not applied to it): a WAV at -26 dBFS RMS with mic gain 100 % (byte 0 0xFF) = the CESSB model fixture (-20 dBFS at the codec, mic gain 25 %). The live microphone stays in the mix. Not a MENU item, not an application call: a measurement path (rtcore/rec.c rec_txplay, rtcore/txa.c txa_mix_*). Test fw-rec/txplay |
| v18: IF-DSP 23Q, mic level | transmit pair IF-DSP now **23Q** (e695e681, 106536 B); the mic monitor also reads E0000056 (IN_MIC mean) / E0000057 (mean square, ~0.5 s): `tx status` and the un-key log show "mic mean, RMS, dBFS" |
| v17: 630 m cap (REMOVED in v19) | v17 / v18 capped the power below 1 MHz to 25 %; v19 (owner 2026-12-14): no cap, no "630 m TX" menu item - below 1.8 MHz EV_TX_STATE flags O705_TXF_NOLPF (the radio has no low-pass there, docs/TX_OWN.md 5), outside the standard bands O705_TXF_OUTBAND: warnings only |

## 13. Product v21 (2026-12-14, API version unchanged 0.6): mic noise gate, TX / RX equalizer, mic-release mute (IF-DSP 23W)

RT-core keys are RAM only (SETTINGS_PUT / GET); the application stores its OWN keys in the settings store (EEPROM block S; RAM in the
EEP_WRITE_ENABLE=0 radio image) and sends the RT-core keys at start and on every change - as `ssbbw` -> `txbw` in v20. The two names
differ on purpose: a key the RT-core answers itself never reaches the store. IF-DSP words: dsp/CONTRACT.md 7.

| Item | Meaning |
|---|---|
| v20: `txbw=2100\|2400`, `txblank=auto\|0..200` | RT-core keys (RAM; defaults 2400 / auto (v22; 50 ms fixed in v20 / v21)): IF-DSP `7E 06 mm bb` (SSB low pass after the limiter, start-of-key mic blank; v22 auto = mm bit 7: IF-DSP 23Y blanks until the codec input settled, minimum 20 ms, maximum 250 ms; a number = the fixed blank of 23U). Application key `ssbbw` (MENU > Receiver > TX bandwidth). Console `tx bw`, `tx blank auto\|<ms>` |
| `txgate=0\|1`, `txgthr=30..80` | RT-core keys (RAM; defaults 1 / 50): the IF-DSP mic noise gate `7E 07 tt ff` (tt = threshold in -dBFS after the DSP's x2 make-up gain, ff bit 0 = on; depth 15 dB). Sent with every voice key-up after `7E 06`, at once while keyed. Application key `micgate` (MENU > Equalizer > Mic noise gate, default on). Console `tx gate on\|off\|<30..80>` (no argument: shows) |
| `txeq=on,L,M,H` | RT-core key (RAM; default `0,0,0,0`): on 0\|1, L / M / H -10..+10 dB = the transmit equalizer `7E 08 hh ll` (payload bit 15 on, bits 14..10 low shelf 200 Hz, 9..5 peak 1 kHz, 4..0 high shelf 2 kHz; index = dB + 10; off: bit 15 = 0, e.g. `7E 08 29 4A`). Microphone term only (never the `7E 02 03` test tone, USB MOD or CW). Sent with every voice key-up after `7E 07`, at once while keyed. Application keys `eqtx` (0\|1), `eqtxl`, `eqtxm`, `eqtxh` (-10..+10). Console `tx eq <L> <M> <H>` (sets and turns on), `tx eq on\|off`, `tx eq` (shows) |
| `rxeq=on,L,M,H` | RT-core key (RAM; default `0,0,0,0`): the receive equalizer `7E 09 hh ll` (same payload; low shelf 200 Hz, peak 1 kHz, high shelf 2.5 kHz) on the speaker / phones audio only - not the USB AF, IQ or decoder paths. The receive guard lets exactly `7E 09` through. Sent at every receiver start when on, and at once on a change (a change while the transmitter holds the IF-DSP goes out when it gives it back). Application keys `eqrx`, `eqrxl`, `eqrxm`, `eqrxh`. Console `rx eq <L> <M> <H>\|on\|off` (no argument: shows) |
| MENU > **Equalizer** | the 11th menu tile: page 1 TX EQ (mic) on / off, TX low 200 Hz, TX mid 1 kHz, TX high 2 kHz (-10..+10 dB, 1 dB steps), Mic noise gate; page 2 RX EQ (speaker) on / off, RX low 200 Hz, RX mid 1 kHz, RX high 2.5 kHz |
| voice key-up (v21) | `7E 02 00 00` (or `7E 02 03 00`), `7E 06 mm bb`, `7E 07 tt ff`, `7E 08 hh ll`, then word 22 / 01, the key words, word 58. Default: `7E 06 05 18`, `7E 07 32 01`, `7E 08 29 4A`. CW / TUNE: none of the 7E 06..08 words |
| mic-release mute | the mic PTT is sensed on the MIC audio conductor itself (SM p81: J251 -> R263 / R265 -> Q251; C252 -> IC251 RIN1), so a release is a full-scale step on the audio. When the RAW MICPTT line reads released while keyed by the mic in a voice mode (outside the 150 ms switching window), the main loop sends `7E 07 tt (ff \| 2)` (the DSP mutes the mic term in 2 ms) within a few ms - before the 50 ms release debounce and the un-key; a bounce back to pressed sends `7E 07 tt ff` again. Logged once per over: "tx: mic PTT line released (raw): mic muted in the IF-DSP ...". Tests fw-tx/mic_relmute |
| monitor (v21) | the 200 ms refresh (voice) also reads E0000060 (gate gain, every poll), E0000061 (gate detector, odd polls), E0000062 (RX << 16 \| TX EQ payload) and E0000063 (7E 07 in effect) (even polls): `tx status` / un-key log line `gate ON thr -50 dBFS (E63 3201): gain 0.00 dB (E60), detector -40.00 dBFS (E61); EQ TX off 0/0/0 dB RX off 0/0/0 dB (E62); release mute N` (N = mutes in this over). Tests fw-tx/gate_eq, fw-ui/menu_eq |

## 14. M3 (2026-12-15, docs/M3_PLAN.md WP0; API version still 0.6 until the release bumps it to 0.7): IQ stream, UTC, decoders

| Item | Rule |
|---|---|
| `STREAM_OPEN` IQ | `{kind 3 (O705_STREAM_IQ), ring_id 2 (O705_RING_IQ), format 2 (O705_IQ_FMT_MODE2), rate 12000}`. EINVAL for any other ring / format / rate; ESTATE while RX is not running (or the transmitter holds the IF-DSP); ENOTIMPL when the running IF-DSP program does not report 7E 00 capability bit 2. `STREAM_CLOSE(2)` closes it. Implementation `main/firmware/rtcore/iq.c` (WP2) |
| IQ ring | NOT slot based: `struct o705_iqring` (128 bytes: magic "7OIQ", set_words 4800, n_sets 16, fmt, head_set, tail_set, lost_sets, epoch, words_total, rate, t_ms[16]) at `O705_IQ_AREA` 0x20600000 (uncached), followed by 16 sets of 4800 32-bit words exactly as the SSIF5 DMA wrote them (IF-DSP CONTRACT 6.3.2 mode 2 groups of 8 words; the consumer deframes with `digi_dfr_feed`). Producer RT-core, consumer the application (`api_iq_ring()`, writes `tail_set` only); a consumer 16 sets behind loses the oldest (`lost_sets`); `epoch` +1 at every stream (re)start |
| `O705_CAP_IQ` 0x0080 | CAPS flag: the running program offers the IQ stream |
| `TIME_SET` | `o705_time {unix_s, ms 0..999, source, rsv}`; source 2 MANUAL or 3 DECODES (the decode-dt servo), else EINVAL. `main/firmware/rtcore/utc.c` |
| `api_utc_get(struct o705_utc *)` | `{unix_s, ms, source (0 none, 1 RTC, 2 manual, 3 decodes, 4 GPS), quality 0..100}`; 1 = known. The RT-core keeps a base (`api_utc_base`), the call extrapolates it with the RT-core ms clock (no RT-core call) |
| `main/firmware/dg/dg.h` | the decoders' interface for the UI: `dg_start(mode, sub)`, `dg_stop`, `dg_poll` (main loop), `dg_lines(out, max, since_seq)` with `struct dg_line {utc_s, snr, dt_cs, audio_hz, rf_hz, mode, text[40], seq}`, `dg_status`, `dg_wf_take(row[256])`, `dg_console`, `dg_fault`, `dg_band_dial(mode, band_row)`. main/firmware/dg and main/digi/ are built softfp + NEON; app/ may include dg.h; dg/ includes only api/ + main/digi/ headers (`make boundary`); tick.o / tx.o must stay VFP-free (`make vfpcheck`) |
| console | `digi [stat] \| ft8\|ft4\|wspr\|jt4\|pi4\|q65\|cw\|rtty\|navtex\|acars\|psk31\|sstv\|wefax [sub] \| off \| lines [n] \| msgs`, `iq stat`, `utc` (20261218: the own decoders and `digi msgs`, section 22) |

### 14.1 M3 platform and UI (WP1)

| Item | Rule |
|---|---|
| FPU | `main/firmware/start.S`: CPACR cp10/cp11, FPEXC.EN, FPSCR FZ + DN before `fw_entry`. Only `main/firmware/dg` + `main/digi/` are softfp + NEON; `make vfpcheck` keeps tick.o / tx.o / tx_tab.o VFP-free (the 1 kHz IRQ saves no VFP state) |
| MMU / D-cache | `main/firmware/rtcore/mmu.c`: once, after `confirm()` returned. Flat 1 MiB sections: IMAGE 0x201-0x202 and the arena 0x207-0x208 write-back (0x85C06), everything else strongly ordered (0xC02, as with the MMU off: BSS, the rings / IQ ring / DMA, LCD buffers, stacks, peripherals). L2 off. Build `MMU=0`: never enabled. Log line `mmu: flat map on ...`, symbols `mmu_sctlr`, `mmu_enable_us` |
| arena | `main/firmware/link.ld` region ARENA 0x20700000-0x208FFFFF: the library's .bss (zeroed by start.S) then `__dg_arena_start` .. `__dg_arena_end` for the decoders. `make sizecheck`: IMAGE and BSS under 90 %, arena >= 1.5 MiB |
| `api_time_us()` | the RT-core's free-running microseconds (`rt_us_now`, wraps at 2^32): `digi_set_clock` |
| decoder faults | a CPU fault while `dg_in_poll` is set and the faulting mode is SVC: `dg_fault()`, the main loop continues after `dg_poll` (`fault.c` `dg_poll_guarded`, counter `dg_faults`); every other fault keeps the reset rule |
| `digi selftest` | 1024-point NEON FFT check + its time in us |
| DIGI screen | `ui/DIGI.LAY`, `app/dgview.c`: header (mode, dial, decoder state, UTC + source), the decode list (`deco` widget, newest at the bottom, CQ rows highlighted), message line, waterfall strip (`wfall`, 0..4 kHz), keys BACK MODE BAND CLR TIME MENU. Entry: M.SCOPE held (again = home) or `tap=screen:DIGI`. Entering starts FT8 (the default) with USB on the band's FT8 dial; leaving to a home screen / SCOPE stops the decoder. Golden `emu/fw/golden/digi.png` (fw-ui/digi) |

## 15. M4 WP-A / WP-B (2026-12-16): external ports, lease, TX ownership, framed API, CI-V (main/firmware/rtcore/ext.h, extport.c, civ.c, usbcdc.c, usbcon.c; tests fw-ext, fw-civ, fw-usb2)

API version unchanged 0.6 (no message or struct changed; LEASE is now answered on external ports). Reference client `tools/o705client.py`.

| Item | Rule |
|---|---|
| USB | composite device 1209:0705, class EF/02/01 (IAD), bcdDevice 0x0200; 2 x CDC ACM: function 0 (interfaces 0/1, EP3 int, EP1 OUT, EP2 IN) = the service console as before, function 1 (interfaces 2/3, EP6 int, EP4 OUT, EP5 IN) = the data port. Configuration descriptor 141 bytes. Line coding and DTR / RTS per function (wIndex). Function 1 session = configured and DTR high; RTS is reported but never keys |
| session | `ext_open(link, policy)` once per transport (`usb1`, `con`, `tcp`, `bt`; at most 4). The first byte picks the protocol: 0xFE CI-V, 0x7E framed API, anything else = refused until the link drops. A session ends on DTR drop, USB unconfigured / VBUS gone, TCP close, WLAN loss (`ext_close`) |
| framing | `7E | o705_hdr + payload | CRC-16/CCITT-FALSE LE | 7E`; CRC poly 0x1021, init 0xFFFF, not reflected, over header + payload; 0x7E / 0x7D inside as `7D, b ^ 0x20`. Bad CRC or size outside 10..258 bytes: dropped, no ACK. A good frame whose `hdr.len` differs from its size: ACK(EINVAL). ACKs and events go back framed the same way |
| events | every event the application gets (EV_STATE, EV_METER, EV_TX_STATE, EV_POWER, EV_KEY ...) is copied to each API session after its HELLO with our major; a full session ring drops (counted), it never blocks |
| without the lease | only HELLO, CAPS_GET, PING, SETTINGS_GET, LEASE, PTT(on = 0) and TX_ABORT; everything else ENOLEASE |
| LEASE | `o705_lease {ctrl, ttl_ms}`: ctrl 1 with ttl 500..10000 (else EINVAL) gives control to ONE session (another gets EBUSY; a read-only policy EDENIED); every command of the holder renews it for ttl_ms; ctrl 0 gives it back. Lost on ttl expiry and at the session end; TX_ABORT then if that session keyed / armed. In-chip ports: LEASE stays ENOTIMPL (the application's permanent local lease) |
| EDENIED from outside | SETTINGS_PUT / EXPORT / IMPORT, POWER_OFF, REBOOT_BL, SUB_UPDATE, LCD_FLIP, BACKLIGHT, LED, BEEP, STREAM_OPEN / CLOSE, SCOPE_CFG, SET_CW: no EEPROM, QSPI, SD or charger path, nothing of the application's screen / streams |
| TX ownership | every port; the in-chip application and aux ports count as ONE local owner (the application keeps heartbeating a transmission it or the aux client keyed, as in M2): the port whose PTT(on) was accepted owns the transmission while it is ON; TX_HEARTBEAT, PTT(on) and TX_ARM from any other port get ESTATE (detail TXR_STATE). PTT(off) and TX_ABORT are never refused: a panel key, the touch screen or the mic PTT always stops an external transmission. This closes the heartbeat hole of main/firmware/app/radio.c (the application heartbeats any transmission it did not key) |
| CI-V | **20261223v04: the complete inventory against the stock IC-705, the settings civaddr / civtrv / civecho / btecho / civxvrf / civdgpush and the open705 extension 7F (identify, TRV, decodes) are in docs/CIV.md** (it supersedes this row where they differ: transceive is now ON by default, echo back and the address are settings). Before 20261223v04: address A4, any controller, no echo, transceive off: 03/05, 04/06, 1A 06, 25 00 / 01, 26 00 / 01, 1C 00, 15 02/11/12/15, 14 0A, 19 00, 0F (0.9: split), 07 (0.9: 00 / 01 / B0 / A0), 21 00 / 01 / 02 (0.9: RIT / dTX, section 19), else FA (table in `main/firmware/rtcore/civ.c`). Control commands take the lease implicitly (15 s, renewed by every frame to A4). PTT: TX_ARM (the receiver's mode, power from 14 0A, default 10 %) + PTT(on, 500 ms), heartbeat every 150 ms only while the link is up, the lease held, the last CI-V byte < 15 s old and PTT wanted; 1C 00 00 = PTT off + TX_ABORT 200 ms later. TX must be enabled on the radio (MENU, RAM only, off at power-on): else FA |
| TX sources (tx.c) | Stored RT-core keys `modvoice` and `moddata` select MIC (`0`) or USB (`1`) independently for voice and data modes; defaults are MIC and USB respectively. MENU > Receiver and CI-V SET items 0118 / 0119 share these settings. WLAN and simultaneous MIC+USB are not implemented. Selection is latched at key-up; a change during TX applies on the next key-up. USB MOD gain is `txusbmod` (0..100, RAM, default 50). Internal transmit streams retain their own source selection; `tx play` uses the microphone mix. `O705_PTT_SRC_EXT` 2 = `o705_ptt.rsv` of every PTT from an external session (extport.c rewrites it; > 2 EINVAL) |
| USB-D profile (20261218) | `O705_MODE_USBD` (11) / `O705_MODE_LSBD` (10) = SET_MODE (API, CI-V `06` + `1A 06 01 ff`, `26 00 01 01 ff`, the MODE sheet's USB-D tile, the DIGI screen). Receive: USB / LSB demodulation (the same IF-DSP mode words; the filter = the command's, the UI picks FIL1 = 0..3000 Hz) with the data profile: AGC FAST, NB off, NR off by default. Entering a data mode puts the operator's AGC / NB / NR aside, leaving (any non-data mode) gives them back; SET_AGC / NB / NR while in a data mode change the data profile (RAM). EV_STATE shows the values in effect. Transmit (tx.c, key-up and changes while keyed): `7E 06 mm 00` (no 2100 / 2400 Hz SSB low pass: word 22's 100..2900 Hz band pass only), `7E 07 tt` with the gate bit clear, `7E 08` equalizer off; `txbw` / `txgate` / `txeq` are kept and sent again at the next voice key. The speech compressor is off in every mode (word 40 = `4007BDEF`); the IF-DSP's peak limiter of source 00 stays (it bounds the level only). The chosen data source is MIC or USB; WLAN and BT transmit audio are not available in data modes. AM-D / FM-D use the same TX data-processing policy. |
| console | `civ on` (function 0 becomes a CI-V / API port until DTR drops after a session; a non-protocol byte gives the console back at once), `ext status` (sessions, lease, TX owner, counters) |

## 16. M4 WP-C (2026-12-16): WLAN station / access point + TCP port (main/firmware/rtcore/wlancfg.c, wlan_inc.c, wlansvc.c; tests emu/fw/test_fw_wlan.py)

The same session engine as USB function 1 (section 15 / `ext.h`): one TCP client = one `ext_sess` named `tcp`; its first byte picks
CI-V (0xFE) or the framed API (0x7E). Nothing here adds a message.

| Item | Rule |
|---|---|
| settings | **MENU > WLAN** (owner decision D1, 2026-12-16: every setting in the MENU, no file; `\OPEN705\WLAN.TXT` is no longer read). Settings-store keys (section 6), checked by the RT-core on `SETTINGS_PUT` (a bad value: `ERANGE`, nothing stored): `wlan=0\|1` (default 0 = the CC3120 is never powered), `wlanssid` (1..32 printable ASCII), `wlanpass` (1..63 printable ASCII), `wlansec=open\|wep\|wpa2` (default wpa2), `wlanport` (1..65535, default 50705), `wlanctrl=0\|1` (default 0), `wlanptt=0\|1` (default 0; needs wlanctrl=1). `wlanstat` is read only (`EDENIED`), never stored: `SETTINGS_GET` answers the live state (`off`, `waits for the receiver`, `joining <ssid>`, `retry in N s: <why>`, `joined <ssid>, IP a.b.c.d[, client]`). wlan=1 without an SSID (or without a password for WEP / WPA2, or a WPA2 password under 8 characters) = off with the reason |
| apply | every `SETTINGS_PUT` of a WLAN key is stored, loaded again and applied at the next pass: off = client ended, module powered down; on = WAIT; another SSID / password / security = client ended, join again (500 ms later); another port = listening again; another control / PTT = the session's policy (a lease it may no longer hold is dropped) |
| mode, access point, scan (20261216v04) | `wlan=0\|1\|2`: 0 off (the module never powered), 1 station (as before: a stored `wlan=1` keeps working), 2 access point. **Access point keys** (separate from the station's: switching the mode loses nothing): `wlanapssid` (1..32 printable ASCII, default `IC-705`), `wlanappass` (WPA2: 8..63 printable ASCII, or empty = none; anything else `ERANGE`; `SETTINGS_GET` answers `***`, never logged), `wlanapsec=open\|wpa2` (default wpa2; the CC3120's access point has no WPA3), `wlanapch` (1..13, default 6). wlan=2 with wpa2 and no password = off with the reason. The AP: address 192.168.59.1/24 (ICOM's), the module's DHCP server gives .10-.19, one station (stock's limit), the same TCP port service; `wlanstat` = `AP <ssid>, IP 192.168.59.1[, client]`. The module's role follows the mode: at every power-up in AP mode the AP settings are written and the module restarted (in steps); in station mode a module left in the AP role is set back to station (one restart). A mode change or another AP setting in AP mode = client ended, module powered down and up again. **Scan** (not stored): `SETTINGS_PUT wlanscan=1` starts a scan, station mode only (else `ESTATE`); with an incomplete station profile the module is powered for it (state IDLE, down again 60 s after the scan when nothing is picked). `SETTINGS_GET wlanscan` = `busy`, the count, an empty value (none yet), `failed: <why>` or `station mode only`; `wlanscan0` .. `wlanscan11` = `rssi,open\|wep\|wpa2,ssid` (strongest first, one entry per SSID, hidden networks left out; `wlanscan<n>` PUT = `EDENIED`). A scan while joined leaves the link and the TCP client alone |
| passphrase | kept in the settings store (a lost link is joined again after the back-off, WPA2 too). Never logged or printed: `SETTINGS_GET wlanpass` answers `wlanpass=***` (or `wlanpass=` when none), `wlan status` shows `password ***`; the connect command's buffers are wiped after each join |
| start | after the receiver runs (or 20 s after confirm() when it does not); power-up in steps, never a wait in the main loop |
| join | back-off 10 s, 30 s, 60 s, 60 s ... between attempts (AP refused = wrong key, or no address in 20 s); a success resets it |
| policy | (owner 2026-12-18) control ALWAYS on: `EXT_POL_CTRL` for every TCP session; `wlanctrl` is still accepted in `SETTINGS_PUT` (old stores) but ignored, MENU > WLAN has no "TCP control" row any more; `wlanptt=1`: `EXT_POL_CIVPTT` (CI-V 1C 00 01 may key) |
| one client | a second connection is accepted and closed at once |
| service console (20261218) | TCP port **50706** (fixed), beside `wlanport`: the USB service console's commands (`ver`, `status`, `log`, `dsp codec`, `bootmenu`, ...; answers end with `=DONE` and the prompt `fw> `), one client (a second is closed at once), no echo (use `nc` / telnet line mode), CR LF = one line end, telnet negotiation skipped; listening while the WLAN is UP; `civ on` refused there (it turns the USB port over); no password - anyone who reaches the radio's address can use it (the WLAN's own WPA2 is the protection). The bootloader console (`blupdate`) stays USB only |
| session end | client closed, TCP error, WLAN link lost, module error: `ext_close()` at once (lease gone, TX_ABORT when that session keyed) |
| console | `wlan status`: state, SSID, security, `password ***\|none` (never the key), IP / gateway, RSSI, port, client, policy, counters, the longest `wlansvc_poll()` pass |
| menu | MENU > WLAN (12th tile; v04: Mode off / station / access point, then the rows of the mode only - station: Search networks (the scan list: SSID, RSSI, security; a pick sets the network, a secured one opens the password editor), SSID, Password, Security; access point: AP SSID, AP password (under 8 characters refused in the menu), AP security, AP channel; both: TCP port, TCP control, CI-V PTT; Status always). Before v04: WLAN on/off, SSID, Password (editor starts empty, shown `*` except the character at the cursor; OK with nothing typed = unchanged), Security, TCP port, TCP control, CI-V PTT, Status (`SETTINGS_GET wlanstat` each second while shown). A change is sent at OK (or when the menu is left) |

## 17. M4 BT (2026-12-16): Bluetooth SPP data link as a CI-V session (main/firmware/rtcore/btcfg.c, bt_inc.c, btsvc.c; tests emu/fw/test_fw_bt.py)

The HRM1016 (IC1131, SCIF4) driven by main/diag/m_bt.c (included, unchanged) behind a non-blocking layer. A paired data device opening
its serial (SPP) link = one `ext_sess` named `bt`. The module carries only `FE FE .. FD` frames on that channel, so the session is
CI-V (the framed API, 0x7E, cannot pass). Nothing here adds a message. Emulator only (m_bt_model = the QEMU model); never run on a radio.

| Item | Rule |
|---|---|
| settings | **MENU > Bluetooth** (owner decision D1; `\OPEN705\BT.TXT` is no longer read). Settings-store keys, checked on `SETTINGS_PUT` (`ERANGE`): `bt=0\|1` (default 0 = the module is never powered; SCIF4 and its pins untouched), `btname` (1..16 printable; sent as 13 only when the module's name differs; empty = the module's own), `btpin` (1..16 digits, legacy PIN pairing; `SETTINGS_GET` answers `btpin=***`, never logged or printed), `btctrl=0\|1` (default 0), `btptt=0\|1` (default 0; needs btctrl=1). `btstat` read only (`EDENIED`): `off`, `waits for the receiver`, `module starting`, `<name>, ready, N paired[, pairing on]`, `<name>, link from <addr>`, `retry: <why>`. A change applies at once: bt=0 -> 01 00, 00, supply off; bt=1 -> WAIT; a new name while READY -> 13 + 12 (after the data link, if one is up); control / PTT -> the session's policy. Menu: MENU > Bluetooth (13th tile): Bluetooth, Name, PIN (masked editor, digits), Control, CI-V PTT, Status |
| start | after the receiver runs (PWRS on drives BTPWS low) or 20 s after confirm(); power-up in steps (15, 18 answered), then 0F, 12, 0C, [13, 12], 01 01 radio on, 28 00 pairing reception off. No answer in 500 ms / no start-up frame in 1 s: module off, back-off 10 s, 30 s, 60 s. Never sent: 10 (erase pairings), 0D (delete), module updates |
| pairing | only inside a window opened on the service console: `bt discoverable [on]` = 28 01 for 120 s (then 28 00; `bt discoverable off` closes it). Numeric comparison / passkey notification -> 06 00; PIN request -> 06 00 <btpin> (refused without one); outside the window every request -> 06 01 |
| session | event 1F (data link up) -> the link is up; 20 (link down), 17 of the data device, an unasked 15 (module restarted) or the supply taken away -> `ext_close()` at once (lease gone, TX_ABORT when this session keyed). Policy: `btctrl=0` read only (CI-V set / PTT -> FA); `btctrl=1` `EXT_POL_CTRL`; `btptt=1` `EXT_POL_CIVPTT` |
| data path | receive: frames split in the main loop (FE F1 = module event, FE FE = data) into a 1 KiB ring; transmit: a 1 KiB ring into the SCIF FIFO as far as it has room, a frame starts only while BT_DEMP is high, a module request never splits a data frame |
| console | `bt status` (state, version, name, address, radio, pairing reception + time left, paired count, link + peer, policy, `pin ***\|none`, counters, the longest `btsvc_poll()` pass), `bt on` / `bt off` (RAM only: until the next start; off = 01 00, 00, supply off), `bt discoverable [on\|off]` |

### 17.2 Version 0.7 (product 20261216v05): the Bluetooth headset (docs/BT_HEADSET_PLAN.md 8; main/firmware/rtcore/btsvc.c, btcfg.c, bt_inc.c, tx.c, rx.c; main/firmware/app/menu.c, radio.c; tests emu/fw/test_fw_bt.py hs_*)

| Item | Rule |
|---|---|
| new IDs | `O705_PTT_SRC_BT` = 3 (o705_ptt.rsv; 4 and up EINVAL); `O705_KEY_BTPTT` = 0x31 (EV_KEY PRESS / RELEASE). An external session can never claim source BT (extport.c rewrites 0, 1 and 3 to EXT). |
| headset PTT | BTPTT = IC1131 pin 6 PIO[6] (R1138 100 k pull-down, SM p87) -> CPU ball A9 = P5_6 (SM p85), high = pressed. Sampled in the 1 kHz interrupt (20 ms debounce) only while a headset is connected; ignored until seen low after the connect. Mode (bthsptt): level (held) or one-touch (each press toggles; auto = one-touch for a third-party headset, level for an ICOM one). The RT-core sends EV_KEY BTPTT PRESS while it asks for transmit, RELEASE when it stops; the application keys with PTT(source BT) exactly as with the mic (TX_ARM + PTT + heartbeat, every interlock). PTT(source BT) is EDENIED (STATE) unless the headset PTT asks; the RT-core un-keys when it stops asking, when the headset goes (main loop at the 17 event, and the 1 kHz interrupt drops the RF at once), and at the hard time-out min(bthstot, txtimeout). A one-touch ON not keyed within 1.5 s, or a transmission that ended by itself, resets the toggle. |
| TX audio | keyed by the headset in a voice mode: word 00 bits 5 (BT MOD instead of MIC1) + 2 (MIC1 muted), word 01 bit 10 cleared (BT MOD not muted), bit 21 cleared; any other source: as before (bit 10 set). |
| RX audio | rx.c gate() (the only builder of word 01): headset audio on = bit 22 (tones) set, bit 21 = the speaker gate's value (squelch open, not muted, not held); Headset Only also clears bit 11. Word 52 byte 0 = the headset level (bthslvl %, x 255 / 100; 0 while muted) in Headset Only, the AF in Headset & Speaker. |
| keys (stored) | `bthsauto=0\|1` (1), `bthsaf=0\|1\|2` (1: off / headset only / headset + speaker), `bthslvl=0..100` (40), `bthsmic=0..30` (20: the headset mic gain in dB = the IF-DSP's `7E 0A 00 gg`, 25Q; sent by rx.c while a headset is on and by tx.c at every key-up by the headset - 20261216v07), `bthsptt=0..3` (1: off / auto / level / one-touch), `bthstot=10..600` (180), `bthsidle=0..60` (0 = never). ERANGE outside. |
| actions (not stored) | `bthsscan=1` (02 00), `bthspick=<n>` (05 bd cod -> 06 00 for that address -> 07 00 bd 03, HSP 07 01 as the fall-back), `bthsconn=1` (the first paired headset of 0C, else 0E 00), `bthsdisc=1` (08 00 00 bd). ESTATE before READY, EBUSY while another headset step runs. |
| read only | `bthsstat` (status line), `bthsscan` (`busy` / count / ``), `bthsscan<n>` (`name,AA:BB:CC:DD:EE:FF`); a PUT of them is EDENIED. |
| audio link | 1A bd at the connect and on activity (receive audio through the gate, the headset PTT, a transmission); 1B bd after bthsidle s without activity. Auto-connect at every module start: 0E 00 -> 07 00 bd 01 (one retry after 30 s). Never sent: 10, 0D. |

## 18. Version 0.8 (2026-12-16, the gated charge manager; main/firmware/rtcore/power.c, hmi.c, main/drivers/i2c.c gate; main/firmware/app/radio.c, menu.c; tests emu/fw/test_fw_power.py chg_*)

Owner decision 2026-12-16: yes, port the charge manager - main/diag/m_power.c's charge manager ported to the RT-core. Minor version: EV_POWER grew,
nothing changed meaning (the first 8 bytes are as in 0.3; a peer that reads only those sees `charge` / `source` / `pack` / `level_pct` filled now).

| Item | Rule |
|---|---|
| `o705_power` (32 bytes) | + `iin_ma` (BQ25703A ADC IIN, 50 mA steps; valid with a supply while the manager runs), `ibat_ma` (ADC IDCHG on the pack alone, 256 mA steps), `ichg_ma` (ADC ICHG while charging, 64 mA steps), `ichg_set_ma` (ICOM's programmed current, 0 = not charging), `pack_mv` (BTVIN AN7 x 8.986 mV), `vbat_mv` (charger ADC VBAT), `temp_raw` (sub-CPU TEMP 10 bit, RISES with the temperature, 1023 = divider not fed), `hold` (`O705_PWH_*`), `chg_min` / `limit_min` (charge clock / ICOM's limit, minutes), `temp_state` (0 ok, 1 cold, 2 hot, 3 not fed, 0xFF no report); 20261221: `flags` (`O705_PWF_LOWBAT` 1 = low battery, ICOM powers off after 30 s; `O705_PWF_HIVOLT` 2 = DC above 15.86 V, warning only), `lowbat_s` (seconds left before the low-battery power-off, 0xFF none); every reading `O705_NA16` when not valid |
| `charge` | `enum o705_charge`: OFF 0 (manager not running), IDLE, WAIT (a guard: `hold`), PRE (64 mA below 5.85 V), FAST, FULL, TIMEOUT (latched until the source or the pack goes), FAULT (failed writes / lost settings) |
| `source` / `pack` | 0 none, 1..4 USB class (MAX14656, ICOM's table 0x202da1d8), 5 DC / 0 none, 1 low, 2 pack |
| rate | about once a second after confirm() and at every change; before confirm() after each sub-CPU report (Vin / Vd as 0.3) |
| no new command | there is still no charger write message: only the RT-core's manager writes the charger, through the i2c_write() gate (its own write step + ICOM's values only). The service console's `charger [status] \| events \| on \| off \| tick <min>` is the only control (RAM only) |
| UI | "Iin" on the status bar = `iin_ma` ("Iin 0.25A"; "Ibat~0.3A" on the pack alone); MENU > System > Charger = one line ("FAST 0.19A, 8.10V, temp ok", "FULL, 8.32V", "wait: hot", "stopped: time limit", "fault: charger", "off") |

## 19. Version 0.9 (20261218): UTC sources - GPS, NTP, DCF77, e-CzasPL (main/firmware/rtcore/utc.c, gps_inc.c, ntp.c; main/firmware/dg/dg_lf.c; main/firmware/app/timesync.c, menu.c; tests emu/fw/test_fw_time.py)

| source | `o705_utc.source` | quality | where | when |
|---|---|---|---|---|
| RTC (RX8130, read only) | 1 RTC | 10 | rtcore/utc.c | seed at start while nothing better is there |
| MANUAL (TIME_SET) | 2 | 50 | rtcore/utc.c | always taken |
| DECODES (TIME_SET, FT8 servo) | 3 | 80 | dg/dg_time.c | timesrc auto / rtc, and only when no fresher better source holds the time |
| GPS | 4 | 100 | rtcore/gps_inc.c (main/diag/m_gps_nmea.c by inclusion) | gpson=1; every RMC of a valid fix, held at the first byte of the second's sentence burst (receiver output delay not measured: 0) |
| NTP | 5 | 90 (delay <= 100 ms), 80 (<= 500 ms), 60 | rtcore/ntp.c | WLAN station joined; 3 s after the link, every 64 s for the first 4 answers, then every 1024 s; ntpsync=1 at once |
| DCF77 / e-CzasPL | 6 / 7 | 85 (accuracy < 1 ms), 80, 70 | dg/dg_lf.c through **TIME_OFFER** | MENU > Time > "... sync now" (app/timesync.c): VFO kept, receiver at carrier - 100 Hz USB, given back after the fix / time-out (300 s / 120 s) / a transmit request |

**TIME_OFFER** (0x0509, `o705_time_offer {unix_s, ms, source, quality, at_ms}`, 12 bytes): "UTC was unix_s.ms at the RT-core's ms clock
at_ms". Sources DCF77 / ECZAS only, quality 1..100, unix_s >= 2025, else EINVAL. ACK OK also when the selector does not take it (it is
recorded for the status keys).

**Selector** (`timesrc`): `auto` (default) takes an offer whose quality is >= the effective quality of the base's source; a source that
has not offered within its hold (GPS 10 s, NTP 3 h, DCF77 / e-CzasPL 25 h, the servo 1 h) counts as 30. `gps|ntp|dcf77|eczas`: only that
source (+ the RTC seed before it, + MANUAL). `rtc`: the RTC, MANUAL and the servo only.

Keys (RT-core, settings store): `timesrc=auto|gps|ntp|dcf77|eczas|rtc`, `gpson=0|1` (default 0: the receiver is never powered), `ntpsrv=<host
or address, 1..48 of A-Z a-z 0-9 . ->` (default pool.ntp.org). Live, read only (EDENIED on PUT): `timestat` (selector, source, quality, UTC),
`timegps`, `timentp`, `timedcf`, `timeecz` (the source's state; age of the last offer, its offset against the clock it met, quality,
IN USE). Action: `ntpsync=1` (ESTATE unless timesrc is auto / ntp). Console: `time` (= `utc`: everything), `time lf dcf77|eczas|stop|status`,
`utc source <mode>` (RAM), `utc ntp`.

GPS hardware (service manual p.85): GPS_TXD P4_14, GPS_RXD P4_15 (SCIF2, function 7, 115200 Bd), GPS_RST P11_2, GPSPWS P11_1, PSC P11_0.
Not done: an automatic daily long-wave sync; the RTC is not written by any source (read only, as before).

### 19.4 Spot reporting: PSKReporter and WSPRnet (20261218; main/firmware/rtcore/spot.c, wlan_inc.c; main/firmware/app/menu.c MENU > Spots; tests fw-digi spot_psk / spot_wspr, fw-wlan spot_menu / spot_gps)

The radio's own decodes (dg.h line ring: FT8, FT4, JT4, Q65, PI4, WSPR; never CW) go to PSKReporter (`pskrep=1`) and the WSPR decodes to
WSPRnet (`wsprnet=1`) over the WLAN station, from the main loop (never waiting for the network). Reporting needs: the service on, a valid
`mycall`, a locator, the station joined with an address, the UTC known, a line with a dial (rf_hz != 0). Lines that come while that is not
so are passed over. The station reported is the transmitting one ("CQ [DX|..] CALL [GRID]" -> CALL, "CALL1 CALL2 GRID|report|RR73|RRR|73"
-> CALL2, "CALL1 CALL2 R GRID", JT4 / PI4 "CALL GRID" / "CALL", WSPR types 1 / 2 / 3); hashed `<...>`, free text and our own call never.

Keys (RT-core, settings store; MENU > Spots):

| key | values | default |
|---|---|---|
| `mycall` | 3..12 of A-Z 0-9 /, a part with a digit and a letter that ends in a letter; stored in capitals; "" = not set | "" |
| `mygrid` | `auto` (or "") = the 6-character square of the GPS fix (gpson=1, a valid fix, recomputed every pass: a move into another square = the new locator in the next receiver record); or a manual 4 / 6-character Maidenhead locator (A-R A-R 0-9 0-9 [A-X A-X], stored AA00aa), which wins over GPS | `auto` |
| `pskrep` | 0 / 1 | 0 |
| `wsprnet` | 0 / 1 | 0 |

Bad values: ERANGE. Live, read only (EDENIED on PUT): `spotloc` ("JO81lc (manual)", "KO02mf (GPS)", "none: GPS has no fix (mygrid=auto)"),
`spotstat` (one short line per service: "PSK 5 sent, 0 queued; WSPRnet off", or why not: "off", "no call (My call)", "no locator: GPS has
no fix", "no WLAN link"). Console: `spot` / `spot stat` (the receiver, the locator in use and its source, per service: state, address,
spots sent, datagrams, queued, dropped, last send, next timed send, failures, the last error), `spot send` (send what is queued now).

**PSKReporter** (https://pskreporter.info/pskdev.html): UDP to `report.pskreporter.info:4739` (looked up; again after an hour or a
failure), one source socket. Datagram = IPFIX: header `00 0A`, length (u16), export time (u32 unix), sequence (u32, the sender records
sent before), random id (u32, once per power-up); in the first three datagrams and then once an hour the receiver options template
`00 03 00 24 99 92 00 03 00 01 80 02 FF FF 00 00 76 8F 80 04 FF FF 00 00 76 8F 80 08 FF FF 00 00 76 8F 00 00` and the sender template
(variant D) `00 02 00 44 99 93 00 08 80 01 FF FF 00 00 76 8F 80 05 00 04 00 00 76 8F 80 06 00 01 00 00 76 8F 80 07 00 01 00 00 76 8F
80 0A FF FF 00 00 76 8F 80 0B 00 01 00 00 76 8F 80 03 FF FF 00 00 76 8F 00 96 00 04`; then the receiver set `99 92 len` {receiverCallsign,
receiverLocator, decodingSoftware "open705 <fw>"} and the sender set `99 93 len` with records {senderCallsign, frequency u32 Hz (dial +
audio), sNR i8, iMD i8 = 0, mode "FT8|FT4|JT4|Q65|PI4|WSPR", informationSource u8 = 1, senderLocator ("" when unknown), flowStartSeconds
u32 = the decode period's start}; strings length-prefixed (1 byte), each set null-padded to 4 bytes, a datagram at most 1400 bytes (the
module's limit; the rest waits). One datagram every 5 minutes at most on a timer not aligned to the clock (the first 2..5 minutes after
the reporter became active, from the random id), earlier only when the queue fills a datagram; an empty queue sends nothing. A call once
per hour per band (128-entry table of call + MHz) and never twice within 5 minutes; a queued spot gets the locator of a later decode.
Failures back off 15 s, 30 s, 60 s, then 5 min.

**WSPRnet** (format of WSJT-X 2.x Network/wsprnet.cpp): one `POST /post/ HTTP/1.1` per spot to `wsprnet.org:80` (Host, User-Agent,
Content-Type application/x-www-form-urlencoded, Content-Length, Connection: close), body
`function=wspr&date=YYMMDD&time=HHMM&sig=<dB>&dt=<s, 1 decimal>&drift=0&tqrg=<MHz, 6 decimals>&tcall=&tgrid=&dbm=&version=open705-<fw>&rcall=&rgrid=&rqrg=<dial MHz>&mode=2`
(url-encoded; the decoder gives no drift). Queue of 32, sent one after another as they come; the answer's status line: 200 = sent; no
answer in 10 s, a refused connection or 5xx: tried again after the back-off (15 s, 30 s, 60 s, 5 min, the name looked up again from the
second failure); another status drops that spot. Connect, send and the answer each in steps of the main loop (wlan_inc.c
`wli_tcp_open`, `wli_connect_start`, `wli_connect_poll`: sl_Connect sent, its event looked for later). No `wsprstat` ("no spot")
reports. `wli_dns_start` answers WLI_E_BUSY while another client's lookup (NTP / spots) is in flight (one answer slot in the driver).

## 20. Version 0.9 (20261218), continued: split, RIT / dTX, XFC (main/firmware/rtcore/vfo.c, rx.c, tx.c, civ.c; main/firmware/app/radio.c, input.c, menu.c; tests fw-civ split_* / rigctl_net, fw-tx split_*, fw-rx rit, fw-input rit_xfc_keys)

Owner 2026-12-18: "split, RIT / dTX and XFC". Minor version: one command and one event added; `o705_set_freq.vfo` 1, `o705_set_mode.rsv[0]` 1 and
`o705_state.vfo` bits 1..7 were unused (0) before.

The stock IC-705 model (Basic manual 2-1, 2-7, 4-2, 4-10, 4-11; the CI-V reference: 07, 0F, 21, 25, 26):

| Item | Rule |
|---|---|
| the VFO pair | the receiver (rx.c) keeps the SELECTED VFO = the dial (SET_FREQ / SET_MODE with vfo 0, EV_STATE hz / mode / filter); vfo.c keeps the UNSELECTED one (frequency, mode, filter) and which letter (A / B) is selected. Selecting the other letter exchanges the receiver with the unselected VFO; the VFOs start as the receiver (7.074 MHz USB FIL2); nothing of it is stored |
| split | receive on the selected VFO, transmit on the unselected one |
| the shift | ONE shift for RIT and dTX (as stock), -9999..+9999 Hz. RIT on = the receiver at dial + shift; dTX on = the transmitter at its VFO + shift. The dial (EV_STATE.hz, CI-V 03 / 25 00) never moves |
| XFC | while held the receiver listens on the transmit frequency (split: the unselected VFO; simplex: the dial = the stock RIT monitor, + the shift with dTX) |
| transmit | `vfo_tx_hz()` at every key-up (PTT, mic PTT, CI-V 1C, CW semi break-in, the console): the sub-CPU's frequency frames (PLL + FPGA tuning word in mode 0), the IF-DSP's word 13 (and the range bit of word 02) of the TX frequency while keyed, the band row (relays / LPF / D/A) of the TX frequency; give_back() restores the receiver's words and retunes the receiver to where it listens (`rx_tuned_hz()`). Every interlock, the lease, the time-out and the out-of-band WARNING (now of the TX frequency, EV_TX_STATE flags) unchanged. The mode stays the receiver's (TX_ARM mode = the receiver's mode): a different mode on the transmit VFO is NOT used (cross-mode split not supported) |
| `O705_MSG_VFO_OP` 0x0130 | `o705_vfo_op {op, v, rsv[2], val}`: SELECT (v 0 A / 1 B), SWAP (exchange A and B, the selection stays), EQUAL (the unselected = the selected), SPLIT / RIT / DTX (v 0 / 1), SHIFT (val -9999..9999 Hz, else ERANGE), XFC (v 1 held / 0 released), QSPLIT (the unselected = the selected + val, -9999000..9999000 Hz, split on). EINVAL: v > 1, v / val where the op has none, unknown op. While the transmitter holds the IF-DSP every op but XFC = ESTATE (detail STATE) |
| SET_FREQ vfo 1 / SET_MODE rsv[0] 1 | the unselected VFO (no retune unless XFC is held in split); ESTATE while keyed (as every receive command) |
| `O705_EV_VFO` 0x802B | `o705_vfo` (20 bytes): sel, flags (`O705_SV_*` without the count), umode / ufilter / uhz (the unselected VFO), shift_hz, gen, rx_hz (where the receiver listens), tx_hz (where the transmitter keys); on every change and after every EV_STATE. External API sessions get it; the in-chip application does not need it |
| `o705_state.vfo` | `O705_SV_B` 0x01 (VFO B selected), `SPLIT` 0x02, `RIT` 0x04, `DTX` 0x08, `XFC` 0x10, bits 5..7 = a change count of the unselected VFO / the shift |
| SETTINGS_GET `vfo` | `vfo=<uhz>,<umode>,<ufilter>,<shift>,<tx_hz>,<rx_hz>,<bits>` (read only; SETTINGS_PUT `vfo` = EDENIED): what the application asks when the count in EV_STATE.vfo moved |
| CI-V | 07 (alone FB; 00 / 01 select A / B; B0 exchange; A0 equalize), 0F (read 00 / 01; set 00 / 01), 25 00 / 01 (read / set the selected / unselected VFO), 26 00 / 01 (read mm dd ff; set mm [dd [ff]], a filter left out = the VFO's own), 21 00 (the shift: 3 bytes 10 Hz\|1 Hz, 1 kHz\|100 Hz BCD, 00 + / 01 -), 21 01 (RIT), 21 02 (dTX). 1C 00 01 with split transmits on the unselected VFO. Real hamlib 4.6.2 `rigctl -m 3085` (the WSJT-X back end, `scripts/civ_rigctl_net.sh`): F, M PKTUSB, S 1 VFOB, I 14076000, X PKTUSB, T 1 / T 0 all RPRT 0, keyed at 14.076 MHz (hamlib uses 0F 01, 25 01, 26 01, 1C 00) |
| console | `vfo`: the selection, both VFOs, split / RIT / dTX / shift / XFC, the receive and transmit frequency |
| application | RIT key = RIT on / off, held = dTX on / off; MULTI turned while RIT or dTX is on (pop-up closed) = the shift, 10 Hz a detent; MULTI held (CLR) = the shift 0; XFC held = listen on the transmit frequency (split: the main dial tunes the transmit VFO; simplex: the squelch open too); QUICK and MENU > Receiver: SPLIT (on / off), Quick split (VFO B = the dial + SPLIT offset, split on), SPLIT offset (kHz, stored key `splitofs`, default 0, stock -9999..9999 kHz), RIT, dTX, RIT / dTX shift. The home screen (home.c / lay.c, being redesigned) shows them only while on: `rad_split`, `rad_rit` / `rad_dtx` with `rad_rit_text()` ("RIT +0.12"), `rad_xfc`, the TX frequency `rad_tx_hz` when it is not the dial (ui.h) |
| not done | cross-mode split (the transmitter keys in the receiver's mode), SPLIT LOCK (the product has no dial lock yet), duplex (0F 10..12), the FUNCTION screen's SPLIT tile (lay.c), the 1 Hz RIT step (fine tuning) |

## 21. Product 20261218v25 (API version unchanged 0.9): the operating state over power-off (main/firmware/rtcore/eepcfg.c, power.c, console.c; main/firmware/app/radio.c, menu.c, home.c; tests emu/fw/test_fw_state.py, suite fw-state)

Owner 2026-12-18: "the radio does not save its settings at power-off; after restart it starts on 7 MHz again; it should remember its
state". No new message: two application keys of a new class in the settings store (block S, section 6).

| Item | Rule |
|---|---|
| lazy keys | `rstate` and `rstk0`..`rstk99` (the application uses `rstk0`..`rstk14`). `SETTINGS_PUT` of one changes the RAM text (ACK OK, `GET` gives it at once) but starts **no** commit and is never `EBUSY` |
| when they reach the EEPROM | (a) 10 minutes after the first lazy change not yet committed (`eepcfg_poll`, unkeyed, after confirm(); not counted against the 32 commits of a power-up - at most 6 an hour by construction); (b) with any normal commit (the same text); (c) at power-off: `power_off()` gives a transmission back, calls the application's `app_state_save()` (weak hook) and then `eepcfg_flush(1000)` - synchronous, one bus step at a time with the watchdog fed, past the 32-commit cap (reserved), never before confirm(), bounded (one page + the header ~0.1 s, all 8 pages ~0.4 s on the emulated bus; cut by the bound = the old copy stays current). Logged `eepcfg: power-off flush: committed (0) in N ms` / `nothing to commit` / `FAILED` |
| battery out / power loss | there is no flush: the last commit comes back. Since fw 20261221v87 `rstate` and `pmrch` are HOT keys: a change is in the hot ring (docs/EEPROM_PRODUCT_SETTINGS.md 4.2, block H) about 1.5 s after the last change (at the latest 5 s after the first while the dial keeps turning), so at most that is lost; the band stacks `rstk<band>` stay lazy (60 s after the last change, v85). The settings of the MENU are committed 0.5 s after the change as before |
| `rstate` | `v1;a=<hz>,<mode>,<fil>;b=<hz>,<mode>,<fil>;sel=a\|b;split=0\|1;step=<Hz>;af=<0..255>;fv=<0..3>;fd=<1..3>` - VFO A and B (frequency 30 kHz..470 MHz, mode `lsb usb cw cwr rtty rttyr am fm wfm usbd`, filter 1..3), the selected VFO, split, the tuning step (10 / 100 / 1000 / 10000 / 100000 / 1000000), the AF level, USB-D's filter memory (`fv` the voice mode's filter kept while in USB-D, 0 none; `fd` USB-D's own). Example `rstate=v1;a=14074000,usbd,1;b=10136000,cw,2;sel=a;split=0;step=1000;af=77;fv=2;fd=1` |
| `rstk<band>` | `<pos>;<hz>,<mode>,<fil>;<hz>,<mode>,<fil>;<hz>,<mode>,<fil>` - the band's three stack registers and the one in use (band 0 = 630 m .. 14 = 70 cm, the application's band table); only for a band that differs from the built-in stacks |
| not kept (owner rules) | TX enable (its own rule: `txboot`), RIT / dTX / XFC and the shift (start clear), MUTE (start unmuted, `bootmute`) |
| the application | puts a changed key at the next 250 ms check (v87; 2 s after it was first seen before; RAM only, the store commits it later) and at power-off through the hook. At the first `EV_BOOT` it asks for `rstk0..14` then `rstate` (after the managed keys: its step and AF win over `step` / `af`); the receiver starts once `rstate` is answered (at most 3 s): the RT-core gets VFO A as the dial, VFO B as the unselected VFO, then SELECT B / SPLIT when stored, before RX_START. Every field is checked (range, mode, filter, version, nothing after `fd`); a missing / malformed / other-version `rstate` = today's defaults (7.074 MHz USB FIL2, VFO A, 100 Hz), a malformed `rstk` = that band's built-in registers. Log: `state: restored 14.074000 USB-D FIL1 (VFO A)` or `state: none stored - defaults (...)` / `state: not restored (<field>) - defaults (...)` |
| console | `state`: the stored `rstate`, the number of `rstk` keys, the last change and whether it is pending (the 10-min commit due in N s), the last commit (age, sequence, result) and the commits of this power-up; `state save`: the application's state now, then a commit at once (counted against the 32 as a normal one) |
| wear | typical operating hour: at most 6 lazy commits (only while the state changes) + the MENU's own commits + 1 at power-off; a commit writes only the pages that differ (the changed lines move to the end of the text: usually 1-2 payload pages + page 0), and the copies alternate. At 6 commits an hour, 10 hours a day, each copy's pages see ~30 cycles a day: 10⁶ cycles last far beyond the radio's life |

## 22. Transverter bands (fw 20261218v30; main/firmware/app/xvtr.c, menu.c, radio.c, lay.c, dgview.c; main/firmware/dg/; rtcore/spot.c; tests fw-ui xvtr_kbd, fw-input xvtr_band, fw-tx xvtr_tx)

Owner 2026-12-18: "frequency entry in MENU > Transverters from the keyboard, not +/-", "no lower range - only IF and TRV RF", "TX delay
up to 500 ms, minimum 10 ms", then "full transverter operation; transverters are additional BANDS". No API message changed (API 0.9).

| Item | Rule |
|---|---|
| stored line | application keys `xvtr1`..`xvtr4` = `v2,<name>,<if_kHz>,<rf_kHz>,<lo_error_Hz>,<txdelay_ms>,<power_mW>`, e.g. `xvtr1=v2,10G,144000,10368000,-150,300,3000`. Only this format is written. The old 6-field line `<name>,<rf_from_kHz>,<rf_to_kHz>,<if_kHz>,<lo_error_Hz>,<power_mW>` still loads: RF = the old RF from, RF to dropped, TX delay 0. A line out of range (IF 0..470000, RF 0..300000000, LO error -99999..99999, TX delay 0 or 10..500, power 0..10000) is ignored |
| MENU > Transverters | Profile, Name, Radio IF (kHz), Transverter RF (kHz), LO (kHz) (derived, read only: RF - IF, or IF - RF for a low-side setup), LO error (Hz), TX delay (ms), Power limit (mW), Transmit (read only), Profile screen. Every number is typed on the on-screen keyboard (KBD.LAY, the digits page, the current value; `-` only for the LO error); OK checks the range (refused: the message, the keyboard stays: not a number, out of range, TX delay 1..9 = "TX delay: 0 (off) or 10..500 ms", RF = IF); CANCEL / EXIT keep the old value. The profile screen (XVTR.LAY) shows Name, Radio IF, Transverter RF, LO (derived), LO error, TX delay, Transmit, Power limit; `xvtr.edit:F`: 0 name, 1 IF, 2 RF, 3 LO error, 4 TX delay, 5 power |
| a band | a profile with IF and RF set, IF != RF and the IF a frequency of the radio (30 kHz .. 470 MHz). The BAND sheet has 19 tiles: the radio's 15, then one per profile that is a band (`<name>\|<RF MHz> <mode>`; an unused profile has no tile); MULTI on the sheet and `band.next` / `band.prev` step through the radio's bands and these |
| active | selecting a TRV band activates it (one at a time): the radio tunes the IF and the band keeps its own register (the IF dial, mode, filter; first use: the IF, USB). Every frequency the operator sees is the RF: `rad_disp_hz()` = IF dial + offset (home screen digits and status row "A 10G", "TRV 10G" marker of home screen B, ANALOG / DUAL / SCOPE digits, scope edges, the BAND tile, the DIGI header "10368.174.00 TRV"). Tuning steps move the IF and so the RF by the step. A typed frequency (FREQ entry) is the RF: tuned as its IF, refused with "IF outside the radio" when the IF would leave 30 kHz .. 470 MHz. Selecting a normal band leaves it (offset 0, the radio's own band stack register). The DIGI screen's BAND key steps the radio's own bands only (it leaves a TRV band) |
| the offset | RF above IF (RF = IF + LO): offset = (RF - IF) x 1000 + LO error; RF below IF (RF = IF - LO): offset = (RF - IF) x 1000 - LO error. LO error = how far the transverter's real LO is ABOVE its nominal value, in Hz (+150: a signal on IF dial f is at f + nominal LO + 150 Hz on a high-side transverter). Sideband-inverting conversions (the LO above the RF) are not supported |
| transmit | allowed on an active TRV band (no fixed TX inhibit any more). The RF power sent with TX_ARM is min(MENU > RF power %, power limit mW / 100): the IC-705's power setting is % of the 10 W scale, so 1 % = 100 mW nominal (granularity 100 mW, rounded down; the real power follows the calibration's curve and is lower on the battery's 5 W, never higher). Power limit 0 (a new profile's default) = "TRV <name>: power limit 0 = TX inhibited"; 1..99 mW = refused ("< minimum 100 mW": 1 % is the radio's lowest step). CW semi break-in is not armed while the limit inhibits TX. Every other source too (fw 20261218v49): the application sets the RT-core's live key `txcapx` with the TRV band - the cap in % (power limit mW / 100, at most 100) or `block` for a limit below 100 mW - and `txcapx=0` when the band is left; the RT-core applies min(power, cap) to EVERY key-up (CI-V 1C, USB / WLAN / BT sessions, the mic PTT, SEND input, the console) and refuses every key-up while `block` (EDENIED `O705_TXR_BAND`, CI-V FA, "TX blocked: transverter profile power limit 0"). Test fw-civ ptt_xvtr_cap |
| TX delay | the active profile's TX delay goes to the RT-core as SETTINGS_PUT `txdelayx=<ms>` (0 or 10..500, live) on activation and on a change, `txdelayx=0` when the TRV band is left (the RT-core applies it to every key-up since fw 20261218v45, section 24); a refused PUT (an older RT-core without the key) is logged once. `xvtr_txdelay_ms()` gives it to the application |
| decoders / spots | the DIGI decoders' dial (`dg_set_dial`, now 64 bit like `dg_line.rf_hz` and `dg_status.dial_hz`) is the RF dial while a TRV band is active: the decode lines and WSPRnet spots carry the real RF (e.g. 10368.174 MHz + audio). PSKReporter's frequency field is u32: lines above 4 294 967 295 Hz are not sent to PSKReporter (WSPRnet only) |
| CI-V | CI-V (USB / WLAN / Bluetooth) keeps reporting and setting the radio's own frequency, the IF: WSJT-X / hamlib then show 144.174 MHz, not 10368.174 MHz (set the transverter offset in the PC program) |
| persistence | `xvtr_active()` (-1 none) / `xvtr_activate(p)` (ui.h) are the hooks for the radio state persistence (`rstate`): store the active profile with the state, call `xvtr_activate(p)` after the profiles are loaded at start (not connected in this change) |

## 23. Product 20261218v44 (API version unchanged 0.9 + one in-chip message): more decoders on the DIGI screen (main/firmware/dg/dgx*.c, dg.c, dg.h; main/firmware/app/dgview.c, ui/DGMODE.LAY, ui/DGIMG.LAY; main/firmware/rtcore/imgsave.c; tests fw-digi rtty* navtex* acars* psk* sstv_* wefax, fw-ui digi_x)

Owner 2026-12-18: RTTY, SSTV, ACARS "and other useful ones" in the DIGI screen. Own code (GPL-3, `dgx.h`; the pattern:
main/digi/INTEGRATION.md 7a). All receive only.

| mode (`dg.h`) | `dg_start` sub | input | the radio (DIGI screen) | lines |
|---|---|---|---|---|
| `DG_RTTY` 14 | profile 0 45.45 Bd / 170 Hz, 1 50 / 170, 2 50 / 850, 3 75 / 170; + 8 = reverse (mark the lower tone) | 8 kS/s audio | USB-D, the band's RTTY dial (3.580 7.040 10.140 14.080 18.100 21.080 24.920 28.080 MHz; signals 0 .. 3 kHz above); header label tap = next profile, hold = reverse | the text (CR / LF, 38 characters, 2 s idle); aux = baud x 100 |
| `DG_NAVTEX` 15 | 0 NAVTEX, 1 SITOR-B (text only); + 8 reverse | 8 kS/s audio | USB-D 1700 Hz below the carrier (518 / 490 / 4209.5 kHz: BAND = the next); label = NAVTEX / SITOR-B | "ZCZC SA42 navigational warning", the text, "NNNN SA42 66 ch 0 err"; a repeat of an id received with < 4 % errors: "(repeat)" and not shown (B3B4 = 00 always) |
| `DG_ACARS` 16 | 0 | 12 kS/s IQ (AM) | AM, 131.725 (BAND: 131.525 131.825 131.550 129.125 130.025 130.450 MHz) | "D-AIRA LH1234 H1 M12A" (downlink: registration, flight, label, message number) / "G-EUPT _d A up" (uplink), then the text; aux = the label (2 characters); only blocks whose BCS checks (one parity error corrected by it) |
| `DG_PSK31` 17 | 0 PSK31, 1 PSK63, 2 PSK125 | 8 kS/s audio | USB-D, the PSK dial (1.838 3.580 7.040 10.142 14.070 18.097 21.070 24.920 28.120 50.290 144.138 MHz); label = next rate | the text of the strongest signal 300 .. 3000 Hz (AFC); aux = baud x 100 |
| `DG_SSTV` 18 | + 0x10 (`DG_SSTV_LSB`) = LSB | 12 kS/s IQ (FM tones) | the calling frequency (3.735 7.165 LSB; 14.230 21.340 28.680 50.510 144.500 USB-D); the picture view DGIMG | "SSTV Martin M1 (VIS 44)", "SSTV Martin M1 done, 256 rows"; aux = the VIS code. Modes: Martin M1 / M2, Scottie S1 / S2 / DX, Robot 36 / 72, PD90 / PD120 / PD180 |
| `DG_WEFAX` 19 | bit 0 = IOC 288 when free-running (the start tone says it otherwise); + 0x10 LSB | 12 kS/s IQ | USB-D 1.9 kHz below the assigned frequency: DWD Pinneberg 3855 / 7880 / 13882.5 kHz, Northwood 2618.5 / 4610 / 8040 / 11086.5 kHz (BAND); the picture view | "WEFAX start IOC 576", "WEFAX phasing", "WEFAX picture", "WEFAX done, n lines (stop tone)" |

| Item | Rule |
|---|---|
| `dg.h` additions | `dg_chan_dial(mode, i)` (NAVTEX / ACARS / WEFAX channel list), `dg_navtex_dial(carrier)`, `dg_wefax_dial(assigned)`, `dg_sstv_lsb(dial)`, `struct dg_image` + `dg_image(&im)` (the picture: RGB565 `px`, `w`, `h`, `rows` received, `done`, `busy`, `seq`, `changed`, `title`), `dg_image_clear()` |
| `O705_MSG_IMG_SAVE` 0x050A | `o705_img_save {addr, w, h, prefix[8]}` (16 bytes): RGB565 at addr (the decoder arena 0x20700000..0x208FFFFF only) -> `\OPEN705\IMG\<prefix><nnnn>.BMP` (24 bit, bottom-up; nnnn the first free 0001..9999), written by `rtcore/imgsave.c` 4 rows a main-loop pass (emulator: longest pass 7.9 ms). ACK OK = started, EBUSY a save running, ESTATE no card, EINVAL. Refused to external sessions (EDENIED: it carries an address). Log `img: saved /OPEN705/IMG/SSTV0001.BMP (320x256, 1234 ms)`. `dg.c` sends it when a picture is done |
| DIGI picker (DGMODE.LAY) | one paged picker (10 tiles a page, the MORE key `dg.page` = the next page): page 1 FT8 FT4 WSPR JT4 PI4 / Q65 CW OLIVIA CONTESTIA MFSK, page 2 DSC POCSAG AX.25 RTTY NAVTEX / ACARS PSK SSTV WEFAX; the mode numbers follow the continuous decoders of dg_dec.c (`DG_OLIVIA` 8 .. `DG_AX25` 13) |
| picture view (DGIMG.LAY) | the DIGI header, the picture scaled to fit (a `deco` widget with `rows=300`), the message line, keys BACK MODE BAND CLR TIME MENU; CLR = forget the picture (not while one comes in); the header label = the line list (and back). Golden `digi_picture` |
| console | `digi rtty [0..3, +8]`, `digi navtex [0\|1]`, `digi acars`, `digi psk31 [0..2]`, `digi sstv [16]`, `digi wefax [0\|1]`; `digi msgs` = the NAVTEX message list (id, subject, characters, errors, times seen, age) |
| spots | never: `rtcore/spot.c` reports only FT8 FT4 WSPR JT4 PI4 Q65 lines (`mode_name()`); RTTY / PSK lines with a call could be reported later |
| not done | APRS (another agent: RX + TX + maps), QPSK31, a waterfall click to pick the PSK / RTTY signal (the strongest is taken), SSTV free-run without a VIS, WEFAX 60 / 90 LPM and slant correction, the AM / FM / LSB IQ centre on the radio (assumed = the dial) |
## 24. Product 20261218v45 (API version unchanged 0.9; branch build v29): the [ALC/SEND] jack - SEND output (amplifier keying), SEND input (PTT), TX delay (main/firmware/rtcore/tx.c, tick.c, rtcore.c, console.c; main/firmware/app/radio.c, input.c, menu.c; tests fw-tx send_*, fw-civ ptt_send, fw-settings send_keys)

Hardware (SM p77 jack, p80 / p88 circuit, p85 balls A11 / B11; docs/HW_INVENTORY.md 53): the jack's tip is the net TXIO, the ring EALC
(analog ALC from the amplifier, no firmware part).

| Item | Rule |
|---|---|
| SEND output | TRAS = P5_0 output, HIGH = SEND closed to ground (R32 1 k -> Q31 + Q32 LN2306 -> TXIO to GND). With `sendout=1` it goes high at every key-up from any source (PTT, mic PTT, CI-V 1C, Bluetooth headset, TUNE, CW semi break-in, the console) BEFORE the sub-CPU's TX request, the T/R switch (SCTXS, the transmit RF / PA frames) and the drive D/A words; low only after the drive is 0 and SCTXS is low at the un-key. Never high otherwise: low at power-up (rails.c idle set), in receive, after a failed key-up, a time-out, TX_ABORT, an interlock (the 1 kHz interrupt drops a TRAS left high with the transmitter idle, and 20 ms after an interlock drop), tx_safe(). |
| TX delay | the minimum time from SEND closed to the TX request (amplifier relays; stock TX DELAY). Per band group of the TX frequency: HF (< 45 MHz) `txdelayhf`, 50 MHz (< 100 MHz) `txdelay50`, 144 MHz (< 300 MHz) `txdelay144`, 430 MHz `txdelay430`; each 0 (OFF) / 10 / 15 / 20 / 25 / 30 ms. `txdelayx` (the active transverter profile's, 0 or 10..500 ms, set by the application) replaces the band's when not 0. With a delay, key_up() closes SEND right after its refusal checks and makes the set-up (analog report, sub-CPU mode 0, IF-DSP words, bias D/A - nothing that transmits, about 135 ms in the emulator) inside the delay; if the delay is not over then, the PTT / break-in is answered OK and the rest (TX request, T/R switch, drive) follows from tx_poll / tx_send_hook() once it is (a state, never a wait; the RT-core is ON for CI-V / the external sessions, EV_TX_STATE ON comes with the RF). So a delay shorter than the set-up adds no key-up latency (PTT -> RF as with OFF; SEND -> RF about 175 ms in the emulator, 40 ms with OFF); txdelayx 300 = RF about 340 ms after SEND. PTT off / TX_ABORT / TX disabled / the POWER key / the lease lost during the delay = cancelled: the receiver given back as after a failed key-up, TRAS low, nothing transmitted, one log line. TX_ARM during the delay sets the power for the key-up (no drive word before it). |
| HM-243 keys (20261225) | MUDL = AN6 ladder, `rtcore/mickey.c`: a level held 30 ms in a key's window = PRESS of `O705_KEY_MICUP` 0x33 / `MICDN` 0x34 / `MICA` 0x35 / `MICB` 0x36, another class held 30 ms = RELEASE. UP / DN: HOLD after 500 ms, then every 20 ms (`micud=1`, default) or 40 ms (`micud=0`); `o705_key.rsv` of a HOLD = the steps it stands for (1..100, the repeats due when a main-loop pass was longer). A / B: one HOLD at `O705_KEY_HOLD_MS`. Nothing is sent while the transmitter holds the radio or the mic PTT is pressed (a key down then is swallowed until released); a key down at power-on is ignored until the line was seen open (>= 900). Keys: `micud=0\|1` (RT-core, ERANGE otherwise), `mica` / `micb` = 0..12 (the application: Off, VFO A/B, MUTE, Band up, Band down, Mode, Filter, Tuning step, P.AMP, ATT, NB, NR, AGC; defaults 1 and 2). Console `mic [clear]`. Tests fw-mic |
| SEND input | SENI = P5_1 input, HIGH = TXIO pulled to ground (R172 2.2 k pull-up, D171, Q172, R176 100 k). With `sendin=1`: sampled in the 1 kHz interrupt, 20 ms press / 50 ms release debounce; closed at power-up = ignored until seen open; NOT judged while our own TRAS pulls TXIO low (SENI reads high during every transmission we key) nor 30 ms after it. A debounced press = `O705_KEY_SEND` 0x32 PRESS, open = RELEASE. The application keys with PTT(source `O705_PTT_SRC_SEND` = 4) exactly as with the mic PTT (TX_ARM + PTT + heartbeat, TX enable, every interlock, txtimeout); PTT(source SEND) is EDENIED (STATE) unless the jack is closed; the RT-core un-keys when it opens (one log line per SEND key and un-key). While SEND keys, TRAS is not driven (the switch holds the line). An external session cannot claim source SEND (extport.c rewrites it to EXT). PTT source 5 and up: EINVAL. |
| keys (stored, block S) | `sendout=0\|1` (1), `sendin=0\|1` (1), `txdelayhf`, `txdelay50`, `txdelay144`, `txdelay430` `=0\|10\|15\|20\|25\|30` (0). SETTINGS_PUT checks (ERANGE otherwise), stores, loads at once; SETTINGS_GET gives the values in use (the defaults when none is stored). |
| key (RAM) | `txdelayx=0\|10..500` (0): never stored, 0 at power-up. 20261219: `txcapx=0\|1..100\|block` (0): the transverter power cap for every key-up (min(power, cap)), `block` = every key-up refused ("TX blocked: transverter profile power limit 0"); never stored, 0 at power-up; the application sets it with the TRV band (section 22) |
| console | `tx send` (also `send`, and the end of `tx status`): sendout / sendin / the four delays / txdelayx, TRAS level, SENI raw and debounced (ignored while TRAS is ours, not yet seen open), the last key-up's delay and its band group, the source, SEND keys and cancelled key-ups. |
| application | MENU > Receiver: SEND output, SEND input, TX delay HF / 50 MHz / 144 MHz / 430 MHz (OFF, 10 .. 30 ms; touch + MULTI), sent at OK. EV_KEY SEND -> rad_send_ptt (as the headset PTT: a press keys or stops a transmission keyed by something else; the release stops only its own). |
| verified only in the emulator | the levels on the radio (TRAS high = SEND to ground, SENI high when grounded) follow the service manual and stock 1.40's PM5 / live test; the emulator models SENI = the external switch OR our TRAS. |

### 24.1 The aviation band and the transmit class of a frequency (20261218v29, owner 2026-12-18)

| Item | Rule |
|---|---|
| gate | the RT-core's `ready()` (TX_ARM and every key-up: mic PTT, CI-V 1C, Bluetooth, TUNE, CW break-in, SEND input, the console) refuses a TX frequency (`vfo_tx_hz()`) of 108.000-137.000 MHz unless `txair=1`: EDENIED with `O705_TXR_BAND` (detail 2), the log / `tx status` reason "TX blocked: aviation band 108-137 MHz - MENU > Receiver > Airband TX to unlock"; CI-V 1C 00 01 answers FA. Also refused: outside the radio's range 30 kHz .. 470 MHz. Everywhere else the v19 rule stays (outside the amateur bands = a warning only). |
| key | `txair=0\|1` (stored in block S, default 0 = blocked). MENU > Receiver > Airband TX (the transmit rows: after TX enable, RF power, Mic gain, TX bandwidth, TX time-out). |
| class | `o705_tx_freq_class(hz, air_unlocked)` in `api/o705api.h` (static inline, with the one table `o705_hamb[]` the RT-core's gate and warning flags use): `O705_TXC_HAM` 0 = TX allowed inside a standard amateur band, `O705_TXC_OUTSIDE` 1 = TX allowed outside them (the warning case), `O705_TXC_NONE` 2 = TX not possible (the aviation band while locked, no transmit filter 200..390 MHz, outside 30 kHz .. 470 MHz). The application calls `rad_tx_class(hz)` (app/radio.c: the function with its copy of txair, loaded / sent by menu.c) for the frequency's colour - pass the radio's transmit frequency (`rad_tx_hz`), not a transverter's display frequency. Console: `tx class <Hz>`. |
| band plan | 20261222v93: stored key `region=1\|2\|3\|4` (1 = IARU R1 + Poland, the table of v19; 2 = IARU R2; 3 = IARU R3; 4 = Japan (2026-12-22); SETTINGS_PUT of anything else ERANGE; MENU > Receiver > Band plan; no stored key = the default: 4 when the bootloader that started the image is J-keyed, else 1 - SETTINGS_GET returns the value in effect) chooses the table the warning uses: `O705_TXF_OUTBAND`, `O705_TXC_HAM` / `O705_TXC_OUTSIDE`, `tx class`. `o705_tx_freq_class_r(hz, air, region)` takes it; `o705_tx_freq_class(hz, air)` = region 1 as before. The hard limits below do not depend on it. Edges and sources: `docs/BANDPLANS.md`. |
| no TX filter path | 20261219 (owner: "the filter cuts it"): above 200 MHz and below 390 MHz the radio has no transmit filter; 20261221: also 37.000 .. 49.999999 MHz (both drive filters notch the 38.85 MHz IF, SM p.91; radio 2026-12-20: 0 W at 40 / 45 MHz; docs/TX_OWN.md 11.1): class 2, refused by the gate for every source with `O705_TXR_BAND` and "TX blocked: no TX filter for <f> MHz" (`o705_notxf_of()`, `O705_NOTXF_LO_HZ` / `O705_NOTXF_HI_HZ`). Verified in the service manual (PDF pages): RF UNIT (3/3) p.91 drive filters TXf 0.03~24.99 / 25~49.99 / 50~470 MHz, TX 0.03~25 / 25~75 MHz, the V/UHF exciter TXf 74.8~200 MHz (L413..L415) and TXf 390~470 MHz (FI421 / FI422); block diagram p.76; FILTER UNIT p.95 the HF low-pass bank 0.03~2 .. 21.45~33 MHz; PA-A UNIT (1/3) p.92 50M/70M (33~75 MHz). Below 1.8 MHz the 0.03~2 MHz low-pass is there but passes the 2nd harmonic: `O705_TXF_NOLPF` stays a warning (class 1 / 0 by band, owner 2026-12-14). Outside the amateur bands with a filter path: class 1 (warning) as before. Tests fw-civ ptt_nofilter, fw-tx airband |

## 25. Product 20261218v48 (API version unchanged 0.9): the receive ranges, the PLL lock wait without blocking (main/firmware/api/o705api.h, ring.c; rtcore/rx.c, vfo.c, rtcore.c; drivers/ifdsp.c; app/radio.c, lay.c, xvtr.c; tests fw-rx retune_burst, fw-input rx_gap, fw-civ rx_gap)

Owner bug 2026-12-19 (radio on v45 / v46): fast 100 kHz tuning down from 400 MHz slowed the whole UI, the S-meter showed HELD, the
frequency grey - `rx: HELD (PLL not locked), 343800000 Hz FM`: the radio had been tuned into 200-400 MHz.

| Item | Rule |
|---|---|
| receive ranges | 30 kHz .. 199.999999 MHz and 400 .. 470 MHz, as stock: `o705_rx_ok(hz)` / `o705_rx_clamp(v)` in `api/o705api.h` (`O705_RX_LO_HZ`, `O705_RX_GAP_LO_HZ`, `O705_RX_GAP_HI_HZ`, `O705_RX_HI_HZ`), the one table for both layers. Service manual (PDF pages): block diagram p.76 receive paths 0~25, 25~75, "RX:75~225MHz", "RX:400~470MHz"; PA-A UNIT (2/3) p.93 receive band-pass filters 74.8~108, 108~200 (D1111..D1116), 400~470 MHz (D1151..D1156); no receive filter 200..400 MHz and the LMX2571 does not lock there (the radio: HELD at 343.8 MHz) |
| RT-core | SET_FREQ (VFO A and B) outside the ranges = ERANGE, so CI-V 05 / 00 / 25 answer FA; the RIT / dTX / quick-split results are clamped to the nearer edge of the gap (`tuned()`, vfo.c `clamp_hz`) |
| application | the dial / MULTI (VFO A, and VFO B with XFC in split) step across the gap to the other side on the step's grid (400.000 MHz - 100 kHz = 199.900 MHz, 199.9 + 0.1 = 400.000 MHz); `rad_set_freq` refuses a frequency in the gap ("<f> MHz: no receive 200-400 MHz": a typed frequency, a scope tap, the console `freq`); a stored state in the gap is not restored; a transverter IF must be receivable |
| lock wait | the receiver's PLL lock wait no longer blocks the main loop: after a retune at 25 MHz and above the hold (word 01 bit 0) stays and rx_poll's lock watch releases it when UNLK reads locked; after 300 ms unlocked: EV_STATE HELD and the log "rx: HELD: PLL not locked within 300 ms at <Hz> Hz" (the same audible behaviour and time-out as before; the state shown in the wait stays RUNNING). The transmitter's own lock waits (key-up, the receiver given back after TX) stay blocking: only around a transmission, no RF before lock |
| tune requests | a SET_FREQ (VFO A) followed in the ring by another one is answered OK and not applied (only the newest is tuned: `rt_freq_coalesced`); one SET_FREQ is applied a main-loop pass, the rest of the ring waits for the next pass. Emulator, 30 steps of 100 kHz at 430 MHz with the PLL never locking: the RT-core's part of a pass <= 15 ms (it was 300 ms a lock wait, 2.5 s for the burst), the whole pass <= 40 ms (the application's redraw of the new frequency ~22 ms) |

## 26. Product 20261218v35 (merged in 20261218v56; API version unchanged 0.9, additions): the transmit sample stream, receive audio (reserved), file read, EV_GPS, APRS keys (main/firmware/rtcore/txa.c, tx.c, sd.c, gps_inc.c; main/firmware/app/aprs.c; docs/APRS.md; tests emu/fw/test_fw_aprs.py)

Generic paths for every signal the main CPU makes or plays: APRS / D-PRS now, FreeDV (Codec2 + OFDM) next.

### 26.1 Transmit: the CPU's samples into the IF-DSP's modulator (`O705_STREAM_TX_AUDIO`)

| Item | Rule |
|---|---|
| STREAM_OPEN | `{ kind O705_STREAM_TX_AUDIO, ring_id O705_RING_TXA (3), format, rsv bit 0 = keep, rate }`: rate 8000 / 12000 / 16000 / 24000 / 48000 (EINVAL otherwise), ESTATE while it streams. Resets the ring (head = tail = eos = 0) unless keep = 1 with the same format and rate. From then on EVERY key-up in a voice mode (USB, LSB, AM, FM and the data modes) takes its modulation from the ring instead of the microphone, until STREAM_CLOSE(O705_RING_TXA) (ESTATE while streaming: the stream of a transmission ends with its un-key) |
| ring | `struct o705_txaring` at `O705_TXA_AREA` 0x20580000 (64-byte header + 65536 int16, uncached): the application writes `data[head % n]` then `head`, sets `eos = 1` after the last sample of a transmission; the RT-core moves `tail` and counts `played`, `underruns`, `sets`, `restarts`; `keyed` = 1 while it streams |
| `O705_TXA_FMT_AUDIO` (1) | int16 PCM = the audio of the mode's normal modulator: IF-DSP source `7E 02 01 00` (DCR_PLAY L, unity: 32767 = full drive = the microphone path's full scale; the mode's band pass / pre-emphasis / limiter apply). For SSB (FreeDV), AM, FM voice. Level control: the samples' amplitude (the application scales) |
| `O705_TXA_FMT_FMFREQ` (2) | int16 = the instantaneous frequency in Hz; FM only (a key-up in another mode is refused, STATE): the RT-core integrates it into z = 0.37733 exp(j phi) (the IF-DSP's FM carrier: the TX power setting holds) and sends it as baseband IQ (`7E 02 02 00`: limiter and RF ramp only) - DC coupled, exact deviation: AFSK, GMSK, FSK |
| rate conversion | linear interpolation to the 48 kS/s DCR_PLAY frames (SSIF0 transmit, DMA channel 4, two 100 ms register sets) |
| underrun rule | an empty ring while keyed sends silence (AUDIO 0, FMFREQ 0 Hz = the plain carrier) and counts `underruns`; an empty ring with `eos` set UN-KEYS by itself once the last set has gone out (EV_TX_STATE back to ARMED, reason 0): a burst ends without a PTT off |
| key-up / un-key | the source word before the mode words; the stream starts with the modulation-on word (state 3) and stops first thing in the un-key; the source goes back to `7E 02 00 00` after the RF ramp. The IQ stream's SSIF3 is paused before SSIF0 is reconfigured (iq.c resumes it after the un-key) |
| gates | every transmit rule applies unchanged: txenable, TX_ARM / PTT / lease heartbeat, the time-out, the interlocks, the band rules |
| log | `txa: transmit stream open ...`, `txa: streaming to the IF-DSP ...`, `txa: stream stopped: N samples played, N underruns ...`, `tx: the transmit stream ended (eos): un-keyed` |

### 26.2 Receive audio from the CPU to the speaker / phones (`O705_STREAM_RX_AUDIO`) - reserved

`O705_RING_RXA` (4), area `O705_RXA_AREA` 0x205B0000 (64 KiB): STREAM_OPEN kind RX_AUDIO is answered ENOTIMPL in this release. The
planned contract (for the FreeDV receiver): int16 8 kS/s mono, the same ring discipline as 22.1 (head / tail / eos), the RT-core plays
it into DCR_PLAY L (the IF-DSP's playback slot, as ICOM's voice memory playback; dsp/CONTRACT.md: the IF-DSP program must add it to
the speaker path, which dsp_rx does not do yet) and asks the IF-DSP to mute the demodulated audio while the stream is open; an
underrun plays silence. Needs: an IF-DSP word (playback on / demod mute) and SSIF0 transmit in receive (today only while keyed).

### 26.3 Read-only files for the application (`api_file_read`, `api_file_size`)

`int api_file_read(const char *path, uint32_t off, void *buf, uint32_t n)`: bytes read (0 at the end), -1 no card, -2 no such file,
-3 read error; `api_file_size(path)`. Synchronous, main loop only (FatFs is not re-entrant), never writes. The RT-core keeps the last
file open. Used by the map (`/OPEN705/MAPS/MAP.PAK`).

### 26.4 EV_GPS (`O705_EV_GPS` 0x8025, `struct o705_gps`, 24 bytes)

Once a second while the GPS receiver (MENU > Time > GPS receiver) has a position not older than 5 s; one event with `fix` = 0 when it
is lost: fix, sats, course (deg, 0xFFFF unknown), unix_s (0), lat_e7 / lon_e7, speed (0.1 km/h), altitude (m).

### 26.5 Application memory

`O705_APP_AREA` 0x2064C000 .. 0x206FFFFF (720 KiB, uncached, after the IQ ring): the application's scratch (the map's tile cache).

### 26.6 Settings keys of APRS (stored by the application; docs/APRS.md 2)

`aprs`, `aprstx`, `aprscall`, `aprssym`, `aprscmt`, `aprspath`, `aprsint`, `aprspos`, `aprslat`, `aprslon`, `aprsfreq`, `dprs`,
`dprsr1`, `dprsr2`.

### 26.7 The CPU PCM paths for FreeDV (`main/firmware/rtcore/apath.h`, implemented in `rtcore/apath.c`)

The FreeDV agent's interface (branch 5aa9414), RT-core side, main loop only:

| Call | Implementation |
|---|---|
| `apath_tx_write(s, n, rate)`, `apath_tx_space(rate)` | the transmit sample stream (22.1), format AUDIO at `rate` (8 / 12 / 16 / 24 / 48 kS/s), x2 = +6 dB saturating (FreeDV peaks at -6 dBFS); keys nothing: the first write of a voice transmission already ON opens the stream and switches that transmission's source to it (`tx_stream_join`: `7E 02 01 00` mid-over), the stream closes itself at the un-key (the next microphone key-up is the microphone). Back-pressure: at most 2048 samples queued; underrun = silence. Tested: fw-aprs/apath_tx |
| `apath_mic_read(s, max, rate)` | CPU side done: the R slot of DCX_REC (received anyway while the stream runs), averaged to `rate`. **Missing in the IF-DSP (25U): the microphone (IN_MICH, after the DC block) on DCX_REC R while keyed** - proposed extension word `7E 0B 01 00` (mic to DCX_REC R on / `00` off); until then the samples are not the microphone (`apath_mic_ok()` = 0) |
| `apath_rx_play(s, n, rate)`, `apath_rx_mute(on)` | **Missing**: needs DCR_PLAY L mixed into the speaker path in receive and the demodulator muted (IF-DSP word, e.g. `7E 0C 01 00` playback on + demod mute) and SSIF0 transmit in receive (22.2). Today: taken and dropped (counted `apath_rx_dropped`, logged once); the mute flag is kept |

## 27. Product 20261218v39 (merged in 20261218v57; API version unchanged 0.9): PMR446, FM tones, receive tone squelch (main/firmware/rtcore/tx.c, rx.c, tone.c, eepcfg.c, main/drivers/ifdsp.c; main/firmware/app/pmr.c, radio.c, menu.c, lay.c, input.c; docs/PMR.md; tests fw-tx pmr_*, fw-input pmr_screen, fw-ui pmr)

| Item | |
|---|---|
| `txpmr=0/1` | RT-core key, RAM, 0 at every power-on (the application sends its stored `pmrtx`). 0 = every TX_ARM / key-up whose TX frequency (vfo_tx_hz: split / dTX included) lies in 446.000 .. 446.200 MHz is refused `EDENIED` + `O705_TXR_BAND` ("TX blocked: PMR446 - MENU > Receiver > PMR446 TX to unlock (not legal with this radio in the EU)"); 1 = keyed with the power capped at 5 % and `O705_TXF_PMR` |
| `O705_TXF_PMR` 0x04 | o705_tx_state.flags: the TX frequency is a PMR446 channel (only seen keyed with txpmr=1, or armed / tuned there) |
| `txtone=<token>` | RT-core key, RAM, default `0`: the tone of every FM key-up (word 61 + word 00 bit 20 CTCSS / bit 19 DCS). Tokens: `0`, `c<Hz x 10>` (the IF-DSP's 51 tones incl. 150.0, `c670` .. `c2541`), `d<ooo>n` / `d<ooo>i` (DCS, three octal digits); else `ERANGE` |
| `rxtone=<token>` | RT-core key, RAM, default `0`: the receive tone squelch, IF-DSP `7E 0B` (kind << 12 \| index / code; dsp/CONTRACT.md); the receive guard passes exactly `7E 0B` with kind 0..3 |
| `duplex=0\|-<Hz>\|+<Hz>` | 20261225 (issue #8, rtcore/vfo.c; docs/FM_REPEATERS.md): RT-core key, RAM, default `0`: the repeater duplex. In FM / FM-D without split the transmitter keys on dial - / + the offset (1 Hz .. 99.999999 MHz); every TX guard judges that frequency (`vfo_tx_hz()`). The application sends it (MENU > Receiver > FM / repeater / memories, a memory recall, CI-V 0F / 0D); else `ERANGE` |
| `duprev=0\|1` | 20261225: RT-core key, RAM, default `0`: duplex reverse - the receiver listens on the repeater input (dial - / + the offset), the transmitter keys on the dial |
| `fmsql=0\|1` | 20261225 (rtcore/rx.c): RT-core key, RAM, default `0`: 1 = the FM noise squelch (the IF-DSP's noise word: open below 81 - SQL x 80 / 255, 4 counts hysteresis); 0 = the S-meter squelch in FM too (the other modes always) |
| `mem<NN>`, `memsel`, `memio`, `memstat` | 20261225 (rtcore/memch.c): the memory channels 00..99 (RAM + `\OPEN705\MEMORY.CSV`, never the settings store): `mem<NN>=<Hz>,<mode>,<filter>,<dup 0/1/2>,<offset Hz>,<tone mode 0..3>,<tone x10>,<TSQL tone x10>,<DTCS ooo>,<n\|i>,<name>` (empty = empty channel; a PUT of an empty value clears it); `memsel` the CI-V selected channel; `memio=load\|save` the card now (`ESTATE` without a card, `EIO` on a card error); `memstat` (read only) `<used>,<changes>,<text>`. The application gets EV_SETTING `memgo=<NN>,<record>` for a CI-V recall |
| `O705_ST_TSQL` 0x0800, `O705_ST_TONE` 0x1000 | o705_state.flags: a receive tone is set and the mode is FM / the tone or code is heard (the IF-DSP's class-A word bit 9, now read by main/drivers/ifdsp.c: `ifd.m.cla`) |
| application keys | `pmrch` (LAZY, as `rstate`), `pmrtones`, `pmrsql`, `pmrtx`, `fmtmode`, `fmtone`, `fmdcs`, `fmdcsp` (docs/PMR.md) |

## 28. Product 20261219v15 (API version unchanged 0.9): MIC gain per mode and per source (main/firmware/rtcore/tx.c, rtcore.c, civ.c, main.c; main/firmware/app/radio.c, menu.c; tests fw-settings mic_slots / mic_migrate, fw-tx micgain_modes / micgain_bt, fw-civ micgain, fw-input mic_slot_ui)

Six MIC gain slots replace the single value of 12: source (the radio's own mic = MIC1, the hand mic or the built-in one; the Bluetooth
headset = BT MOD, summed before the same word 58 byte 0 gain) x mode (SSB = USB / LSB, AM, FM). Data modes use the corresponding
microphone slot when MIC is selected, or USB MOD when USB is selected. CW, RTTY, DV and WFM have no slot of their own (they count
as SSB for the current slot).

| Item | Meaning |
|---|---|
| keys (stored, RT-core) | `micssb`, `micam`, `micfm` (the mic), `micbtssb`, `micbtam`, `micbtfm` (the headset) = 0..100 %, block S. SETTINGS_PUT checked (anything else ERANGE, nothing stored), GET = the live value. Default: the old single value - the application's stored key `micgain` (v15..20261219v14) when there is one, else 25. A slot not stored keeps following `micgain`; the key `micgain` itself is no longer written (the application dropped it) |
| key-up | With MIC selected, word 58 byte 0 = round(slot x 255 / 100) of the keyed mode's slot (00 / 01 SSB, 0A AM, 0B / 0C FM). In voice mode a headset PTT uses BT MOD and the headset slot; other keys and data modes use the radio mic slot. USB selection uses the USB MOD gain instead. |
| current slot | keyed: the keyed one; else the receiver's mode and the headset (connected = BT). `txmicgain=0..100` (SETTINGS_PUT, the console `tx micgain`, MENU / QUICK / the MULTI pop-up, CI-V 14 0B) sets and STORES the current slot (while keyed in a voice mode word 58 goes at once, as before); GET = its value |
| `txmicslot` (GET, read only: PUT EDENIED) | `mic\|bt,ssb\|am\|fm,<0..100>`, the current slot. The RT-core also sends it to the application as an EV_SETTING by itself on every change (mode, headset connected / gone, a value set from anywhere); never to the external sessions |
| CI-V `14 0B` | read `0000..0255` = the current slot as word 58 byte 0 (25 % = `0064`); set `14 0B hh ll` 0000..0255 -> round(v x 100 / 255) % into the current slot (stored), FB; over 0255, bad BCD, another length, no control lease -> FA |
| UI | the MENU > Receiver / QUICK / pop-up row is named after the slot it sets: `Mic SSB`, `Mic AM`, `Mic FM`, `Mic BT SSB`, `Mic BT AM`, `Mic BT FM` (was `Mic gain`); its value `NN %`. MENU > Bluetooth > Headset > Mic gain (dB) (`bthsmic`, the IF-DSP's BT MOD pre-gain 7E 0A) is unchanged and separate |

## 29. Product 20261219v12 (merged in 20261220) (API version unchanged 0.9, additions): the transmit sample stream and the CPU audio paths (main/firmware/rtcore/txa.c, apath.c, apath.h, tx.c, rx.c, iq.c; IF-DSP 27A, dsp/CONTRACT.md 7.2; tests emu/fw/test_fw_apath.py suite fw-apath, dsp/tools/apathcheck.py)

The transmit sample stream of the APRS branch (15f22c8, its docs/API.md 22.1: `O705_STREAM_TX_AUDIO`, `O705_RING_TXA`, `struct o705_txaring`
at `O705_TXA_AREA`, formats AUDIO / FMFREQ, `7E 02 01 00` / `7E 02 02 00`) is merged as it was; `O705_RING_RXA` / `O705_RXA_AREA` stay reserved
(STREAM_OPEN RX_AUDIO is not implemented: the RT-core's own callers use rtcore/apath.h). The four FreeDV calls of `rtcore/apath.h` are all real:

| Call | Implementation |
|---|---|
| capability | the IF-DSP's debug word `E000007C` bit 31 (27A; no `7E 00` bit is free), read once per IF-DSP image in receive after the first apath call (FreeDV calls `apath_rx_mute` first; a transmission that starts before it gets no microphone) - nothing is asked while apath is not used (`apath` console line) |
| `apath_tx_write`, `apath_tx_space` | the transmit stream, format AUDIO at the rate (8 / 12 / 16 / 24 / 48 kS/s), x 2 saturating, at most 2048 samples queued; keys nothing: a voice transmission already keyed joins (`7E 02 01 00` mid-over), nothing is opened outside a transmission |
| `apath_mic_read`, `apath_mic_ok` | the first call of a keyed voice transmission joins it as above and sends `7E 0C 00 01`: the IF-DSP puts its microphone term (after the mic gain, low-passed at 3 kHz) on DCX_REC; SSIF0 receives it with the stream, every (48000 / rate)-th frame is taken (R slot >> 16). `7E 0C 00 00` after the un-key. Without the capability: silence, `apath_mic_ok()` = 0. Latency 30 ms (the DSP's delay line) + the 100 ms DMA sets |
| `apath_rx_play` | receive: a ring of at most 2048 samples (the return value = taken); the playback starts once 100 ms wait (or 100 ms after the first sample): SSIF0 transmit in receive (50 ms register sets, linear interpolation to 48 kS/s, underrun = 0) and `7E 0D 00 01` (+ bit 1 when muted); 400 ms without samples: `7E 0D 00 0x` without bit 0, then SSIF0 off. With the IQ stream running, only SSIF0's own registers, P2_10 / P2_11 and DMA channels 3 / 4 are touched (no SCUX reset); iq.c keeps the shared clock pins / SSIF0 clock while the playback runs. While transmitting or without the capability: taken and dropped (`apath_rx_dropped`). A key-up stops the playback (the IF-DSP clears its bit itself) |
| `apath_rx_mute` | `7E 0D` bit 1: the receiver's own audio muted on the speaker / phones / BT headset (USB AF stays); kept over transmissions and receiver restarts (sent again) |
| console | `apath`: capability, counters, the 7E 0D word in effect |

## 30. Product 20261220v79 (API version unchanged 0.9, additions): the accelerometer and the GPS screen (main/firmware/rtcore/accel.c, gps_inc.c, utc.c, rtcore.c, console.c; main/firmware/app/motion.c, gnssview.c; ui/MOTION.LAY, GPS.LAY; tests emu/fw/test_fw_motion.py suite fw-motion, emu/fw/test_fw_gnss.py suite fw-gnss, fw-ui motion / gps, fw-input motion_gps_touch)

| Item | Meaning |
|---|---|
| `MSG_ACCEL` 0x0405 | `o705_set_u8` op: 0 stand-by, 1 run, 2 zero (the low-passed vector now = level, stored as `accelzero=x,y,z` mg in block S), 3 forget the zero (`accelzero=` empty), 4 get; anything else EINVAL. Every valid op answers `EV_ACCEL` 0x802C (`struct o705_accel`, 44 bytes) to the port that asked, before the ACK. Zero while not running: ESTATE |
| holders | the chip runs while somebody holds it: the application (the MOTION screen: run on entering, stand-by on leaving to any screen), the console (`accel on` / `accel off`), an external client (op 1 / 0 on its port). No holder: CNTL1 = 0 (stand-by - also its state after power-up: stock never wakes it) and RIIC2 stopped |
| hardware | IC753 KX123 (SM p.85): SCL = MO_SCL P1_4 (B17), SDA = MO_SDA P1_5 (C16) = RIIC2, 4.7 k R756 / R757 to 3R3V, ADDR + nCS on 3R3V = address 0x1F, INT1 = MO_INT P7_12 (M1), 100 k pull-down R759, TRIG grounded (R758), INT2 to CP751 only; supply 3R3V (from the PA-A unit, p.94 J101 pin 32 -> p.80 J51 pin 9; the regulator not traced) |
| configuration | ODCNTL 0x02 (50 Hz), INC1 0x30 (INT1 on, active high, latched), INC4 0x10 (data ready on INT1), CNTL1 0xE0 (PC1, high resolution, DRDYE, +-2 g); a sample (06h..0Bh) on P7_12 high, or every 20 ms if the pin stays low for 200 ms (`O705_ACC_F_DRDY` clear) |
| bus | a non-blocking RIIC2 state machine: each main-loop pass advances it while the flags allow, at most 40 us for one flag, at most 400 us a call; a flag missing 20 ms = a bus error (RIIC internal reset); 5 in a row = FAILED |
| values | low-pass 1/4 a sample (~70 ms), pitch = atan2(X, sqrt(Y^2 + Z^2)), roll = atan2(Y, Z), relative to the zero; tilt = the angle to the zero's vertical; MOVED = the fast and a slow (1/32) low-pass > 40 mg apart, SHAKEN = a sample > 300 mg off the fast one, each held 2 s. The axes are the chip's own: how IC753 sits on the board was not checked |
| `MSG_GNSS` 0x0406 | `o705_set_u8` op: 0 release, 1 hold, 4 get; else EINVAL. Answers `EV_GNSS` 0x802D (`struct o705_gnss`, 79 bytes). A hold powers the receiver with MENU > Time > GPS receiver off (`gpson=0`); such a receiver is NOT offered to the UTC selector. The GPS screen holds it while it or the MENU over it is shown |
| `o705_gnss` | state, fix 2D / 3D, used (GSA) / in view (GSV) in all and per system (GPS, SBAS, GLONASS, Galileo, BeiDou, QZSS, NavIC), HDOP / PDOP / VDOP, position, altitude, speed / course, the receiver's UTC date / time, the 6-character locator, time to first fix (from the start command), the @GNS mask in use |
| `gpssys` (stored, RT-core) | `gps` (default, @GNS 0x09 = GPS + QZSS L1C/A, the stock value) / `gps+glo` (0x0B) / `gps+glo+sbas` (0x0F) - the bits stock sets from its own settings (main/diag/M_GPS.md); anything else ERANGE. Changed while running: @GSTP, 500 ms, @GNS, @GSP (the stock order of a setting change). Galileo / BeiDou bits are only remembered from Sony's list, not verified: not offered |
| in-chip reads | `api_accel_get`, `api_accel_trace` (the low-passed X / Y / Z at 25 Hz, 128 samples = 5.1 s), `api_accel_seq`; `api_gnss_get`, `api_gnss_sats` (`struct o705_gnss_sat`: prn, az, el, snr, system, used), `api_gnss_seq` |
| console | `accel [on\|off\|zero\|clear]` (WHO_AM_I, X / Y / Z in g, pitch / roll / tilt, rate, DRDY or time-out, samples, errors, MOVED / SHAKEN, the longest driver step); `gps [sats]` (the receiver's line, the screen state, per-system counts, TTFF, the mask; `sats`: one line per satellite `G05 el 62 az 132 snr 45 used`) |

## 31. Product 20261222v94 (API version unchanged 0.9, additions): auto power-off, backlight timer, `tx pocorr` (main/firmware/app/idle.c, menu.c, home.c, radio.c, aprs.c; rtcore/eepcfg_keys.h, console.c, tx.c; tests fw-power idle_* / apo_*, fw-settings idle_keys, fw-ui idle_menu, fw-console idle, fw-tx po_corr / po_table)

| item | meaning |
|---|---|
| `apo` | stored key (application, short code `Ap`, default 0 = OFF, omitted from the stored text): minutes of no operator activity before the radio switches itself off, 0 \| 30 \| 60 \| 90 \| 120 (ICOM's list). MENU > System > Auto power off. |
| `bltimer` | stored key (short code `Bb`, default 0 = OFF): seconds of no operator activity before the backlight dims to level 1, 0 \| 15 \| 30 \| 60 \| 180 \| 300. MENU > Display > Backlight timer. Any key / touch / knob wakes it; the waking event does not act (PTT keys, the CW paddle and POWER held 2 s always act). |
| activity | keys, POWER, PTT inputs, knobs, touch, CW paddle, any transmission = operator activity (both timers). A client that changes the radio's state (CI-V / API / console: frequency, mode, filter, MUTE, P.AMP, ATT, NB, NR, AGC, VFO bits, AF / RF / SQL) restarts the power-off timer only. Reads are nothing. Never a power-off while transmitting or while an APRS beacon is configured to go out by itself. |
| power-off | 60 s before the end the screen is lit and the message line counts down "Auto power off in N s - touch to cancel"; at the end `POWER_OFF` (the POWER-held path: state and settings flushed). No beep (BEEP is not implemented). |
| console | `idle` shows the state; `idle bl <s>` / `idle apo <s>` = RAM-only overrides in seconds (bench test, never stored, cleared by `idle off` or a restart); `idle wake`. SETTINGS_PUT of `apo` / `bltimer` stays EDENIED from outside sessions. |
| `tx pocorr` | read only: the Po meter correction table (display only), each point as x<factor at 10 %>/<factor at 100 %> (v98: two anchors, linear in the raw power), and which band rows have no measurement (x1.000). |
| `tx pocorr on\|off` | 20261228v02 (issue 16): the bench correction on / off = setting txpocorr (0 or 1, default 0; the application stores "pocorr", MENU > Meters > Po bench correction). Off: the meter and `tx status` show the raw Po of the radio's own calibration table. |

Voltmeter rule (20261222v94, application): the "Vin" meter / `B_VD` value shows the supply that feeds the radio. EV_POWER `source` 5 (DC at the jack) = the jack (`vin_mv`, label "Vin"); otherwise (pack alone, USB) the pack: `pack_mv` (BTVIN, main ADC AN7, 8.986 mV a count, stock FUN_2000df34), else the charger ADC `vbat_mv`, label "Vbat". `EV_POWER.vin_mv` itself stays the raw DC-jack reading (the sub-CPU's VIN residue, about 0.5 V on the pack alone). CI-V 15 15 and `EV_METER.vd_mv` are the PA supply VDL, which on the pack IS the battery voltage: unchanged. The ~4 % VIN scale is untouched (docs/STATUS.md v94, part C).

## 32. Product 20261224v01 (API version unchanged 0.9, additions): the online update from GitHub Releases (main/firmware/rtcore/ota.c, wlan_inc.c, power.c, sd.c, tx.c, rtcore.c, console.c; main/firmware/app/menu.c MENU > System > Firmware update; docs/OTA.md; tests emu/fw/test_fw_ota.py suite fw-ota)

The radio reads the release list of `sq6emm/open705` over the WLAN station (HTTPS, TLS by the CC3120 with pinned roots), downloads
the picked release's package B for its own family, verifies size and SHA-256 and installs it through the bootloader's recovery path
(`\recovery.dat` + `\OPEN705\CMD.TXT`, then a reset). No key is stored; all are the RT-core's:

| key | access | values |
|---|---|---|
| `otacheck` | PUT | `1` = read the release list (ESTATE while a download runs, EDENIED the family unknown) |
| `otalist` | GET | `busy`, the number of releases (<= 10), "" never checked, or why not (text) |
| `otarel<n>` | GET | `<tag>,<fw>,<date>,<flags>,<update bytes>,<bootloader bytes>,<bl x.y>`; flags `I` installed, `N` newer, `O` older, `P` pre-release, `X` no package for this radio, `B` a package with the bootloader |
| `otapick` | PUT / GET | the release index; `-1` none; ERANGE without a list / out of range; a pick sets `otavar=upd` |
| `otavar` | PUT / GET | `upd` (default) / `bl` (EDENIED: the release has no bootloader package of this family) |
| `otaget` | PUT | `1` = download + install (EDENIED: a precondition, `otastat` says which); `0` = cancel the download |
| `otastat` | GET | one line: `downloading 45 % (930 of 2017 kB)`, `failed: SHA-256 mismatch: refused, file deleted`, ... |
| `otafam` | GET | `EU`, `JA`, `unknown` (the family of the starting bootloader, boot.c) |

While a download / the install runs the transmitter refuses TX_ARM and PTT (EDENIED, detail TXR_STATE, log "a firmware update is
running"). Console: `ota [stat] | check | list | get <tag> [bl] | cancel | ca [del]`.

## 33. Product 20261225v31 (API version unchanged 0.9, additions): the tape recorder, GitHub issue 7 (main/firmware/rtcore/rec.c, txa.c, apath.c, rx.c, iq.c, sd.c, power.c, rtcore.c, console.c, utc.c, eepcfg_keys.h; main/firmware/app/recui.c, menu.c, lay.c; IF-DSP 27C, dsp/CONTRACT.md 7.2; tests emu/fw/test_fw_rec.py suite fw-rec, dsp/tools/apathcheck.py group recorder)

The heard and the sent audio into WAV files on the SD card, and their playback to the speaker. Source: DCX_REC with the IF-DSP 27C
recorder bit (7E 0C 00 02): receiving the receive audio the speaker mixer gets BEFORE the AF level (the AF knob and MUTE do not change
the recording), keyed the modulation (the microphone after its gain, USB MOD, the CPU's stream of DIGI / FreeDV; CW keyed = silence).
`\OPEN705\REC\YYYYMMDD_HHMMSS.WAV` (the radio's UTC at the start; `REC_nnnn.WAV` while the time is unknown), PCM 16-bit MONO 12000 Hz
(the 48 kHz frame / 4; the IF-DSP's class-33 low pass, -35 dB at 7.5 kHz, is the anti-alias filter; 24 kB/s = 86 MB an hour), receive
and transmit in one file in time order; every key-up / un-key is a `cue ` point with a LIST / adtl label `TX` / `RX` after the data
(at most 64 a file). The header is rewritten and the file synced every 5 s, so a file cut short by a pulled card or a dead battery is
valid up to then; every power-off and every reset of our own closes it completely (power.c state_flush). Playback: a mono 16-bit PCM
WAV (8 / 12 / 16 / 24 / 48 kHz) from `\OPEN705\REC` to the speaker / phones / BT headset (apath_rx_play: the volume follows AF), the
receiver muted meanwhile, receive only (a key-up stops it). There is NO transmission of a recording.

| key | access | values |
|---|---|---|
| `rec` | PUT | `1` = start (ESTATE no card; the state then says why it did not start: no card, card full (< 4 MiB free), receiver off, the IF-DSP has no recorder), `0` = stop (the rest written, the file closed) |
| `recstat` | GET | one line: `REC 0:01:23 20261225_101112.WAV`, `PLAY 0:00:12 / 0:01:00 <name>`, `idle: <why>` (`stopped`, `SD card removed`, `SD card full or write error`, `done`, ...) |
| `recsplit` | PUT / GET, stored | `0` (one file), `10`, `30` (default), `60`: a new file every so many minutes, seamless (also before 2 GiB) |
| `rectx` | PUT / GET, stored | `1` (default) transmissions recorded, `0` left out (RX only; the cue pair marks the join) |
| `play` | PUT | `<name>` in `\OPEN705\REC` = play it (EBUSY recording / playing, ESTATE no card / receiver off / keyed, ERANGE no such file, EINVAL not a mono 16-bit PCM WAV at those rates), `0` = stop |
| `reclist` | PUT / GET | PUT `1` = read the directory again; GET = the number listed (the 12 newest by name) |
| `recfile<n>` | GET | `<name>,<bytes>`, "" past the list |

MENU > Audio > Recorder: Record (tap: start / stop; also the last row of the QUICK list), Status, Record TX, Split files, Recordings (the
list: Stop playback, then the files - a tap plays one, a tap on the one playing stops it). While recording / playing the home screens'
indicator row shows `REC 0:01:23` / `PLAY 0:00:12` first. Console: `rec [stat] | start | stop | ls`, `play <name> | stop`.

## 34. Product 20261225v50 (API version unchanged 0.9, additions): CESSB, GitHub issue 12 (main/firmware/rtcore/tx.c, images.c, eepcfg_keys.h; main/firmware/app/radio.c, menu.c, ui.h; IF-DSP 27E, dsp/CONTRACT.md 7.3, docs/TX_OWN.md 12; tests emu/fw/test_fw_tx.py cessb / data_mode, dsp/tools/txcheck.py group cessb)

CESSB (Controlled Envelope SSB): the IF-DSP shapes the complex envelope after its SSB modulator with a smooth look-ahead gain, so the
speech peaks may be driven over the SSB ceiling without the envelope ever crossing it - several dB more mean talk power at the same PEP.
Off by default, can be switched on. Voice USB / LSB with the microphone only: in AM / FM, USB-D / LSB-D, with the test tone or the CPU's
transmit stream (`7E 02 01 / 02`) the RT-core sends it switched off whatever the setting says, and the IF-DSP checks the same itself.

| key | access | values |
|---|---|---|
| `txcessb` | PUT / GET, RT-core (RAM) | `0` off, `1` on (default since 20261227v02). Sent to the IF-DSP as `7E 0E mm dd` (mm bit 0) with every voice key-up after `7E 08`, and at once while keyed (the IF-DSP takes on / off from the next key) |
| `txcessbl` | PUT / GET, RT-core (RAM) | the level in dB, `1`..`12`, default `6`: how far the speech is driven over the ceiling (the 23S limiter's target raised by it). While keyed the IF-DSP takes it at once, slewed over 10 ms |
| `cessb` | application key, stored (code `Ce`) | `0` / `1`: MENU > Receiver > CESSB (right after TX bandwidth); the application sends `txcessb` at start and on every change |
| `cessblvl` | application key, stored (code `Cd`) | `1`..`12`: MENU > Receiver > CESSB level (dB); sends `txcessbl` |

Console: `tx cessb` (shows), `tx cessb on|off`, `tx cessb <1..12>` (the level). `tx status` has the line "CESSB ON, level 6 dB (txcessb /
txcessbl; 7E 0E 01 06, voice USB / LSB only); IF-DSP RUNNING this key, on, 6 dB (E81): gain now -x.xx dB (E7F), max reduction -y.yy dB
since the key (E80)" - the IF-DSP words E000007F (the gain now), E0000080 (the lowest gain since the key), E0000081 (80000000 | running
<< 9 | on << 8 | level; 0 = an IF-DSP without CESSB) read on demand. The voice key-up word order is now `7E 02 00 00` (or `7E 02 03 00`),
`7E 06`, `7E 07`, `7E 08`, `7E 0E`, word 22 / 01, the key words, word 58. The transmit pair is OWN22AT + IF-DSP 27E (crc32 8710a103,
134992 bytes). Added mic-to-RF latency while CESSB runs: 2.83 ms.
