# M_BT - Bluetooth module driver (`main/diag/m_bt.c`, console `bt ...`, test group `m_bt`)

Host-side driver for the IC-705 Bluetooth module IC1131 = HRM1016 (Bluetooth 4.2, Icom firmware on a
Qualcomm/CSR audio SoC) as ICOM's main firmware 1.40 drives it over SCIF4.

**Evidence level: emulation only.** Nothing here has run on a radio or on the shared QEMU machine. The Unicorn
harness model (`emu/diag/models/m_bt_model.py`) is a port of the QEMU model `bt_hrm1016.c`, which itself was
written from the same stock firmware; so the tests prove "driver matches the stock host side and the QEMU
model", not "driver matches a real module". Confidence per item is given below.

## 1. Sources

| what | where |
|---|---|
| stock main firmware 1.40 image | a local copy of the stock image (not published), loaded at 0x20005000 |
| decompile corpus | local decompile corpus, not published (`fw.py func <addr>`); table-called functions it lacks were disassembled (objdump) |
| request builders (one per command) | 0x20016140 .. 0x20016df8, scheduler FUN_20016e40 (round-robin over 37 request bits at 0x20380096..9A) |
| request setters (arguments) | 0x20015b3c .. 0x2001607c |
| receive framing / event parser | FUN_20015a74 / 0x20014c3c.. (Ghidra: FUN_20015a1c); event bits at 0x2038009B..9F |
| escape / unescape | FUN_20016278 / FUN_20014b98 |
| state machine | interpreter FUN_20012c28; global table 0x202d8cc8; per-state tables via 0x202d8d2c (72 states); state byte 0x2038006F, timer 0x2038133C |
| SCIF4 set-up, pins | FUN_2001454c, FUN_200147d8, FUN_200148a4 |
| QEMU model | `qemu-machine/src/bt_hrm1016.c` of the IC-705 QEMU machine (a separate tree, not published), page `live_view.py` (Bluetooth row, TCP 50710-50712) |
| wiring | service manual p.85 / p.87 as quoted in the QEMU model header |

## 2. Hardware lines

| line | pin | use |
|---|---|---|
| BTPWS | P4_10 out | high = module supply on |
| BTRST | P4_11 out | low = reset |
| BT_TXD / BT_RXD | P7_1 / P7_2, function 4 | SCIF4, 8N1, no flow control, BRR 25 (as the existing `bt` test) |
| CPU_DEMP | P5_7 out | high = CPU ready for data. Stock writes it high at SCIF4 set-up (PSR5 0x00800080) and low while its 4-slot DV-data ring is full. The driver holds it high |
| BT_DEMP | P5_8 in | high = module ready for data: stock sends data frames (`81`, CI-V) only then; the driver does the same |
| BTPTT | P5_6 in | headset PTT button (shown by `bt status`) |
| BT_TEST / BTHOP | sub-CPU PH0 / PH1 | **not driven by this driver.** Stock changes the two sub-CPU output bits around the supply: bit 3 cleared and bit 4 set after BTPWS goes high (0x20010b68), both cleared at power-down (0x20010d84). The sub-CPU frame allow-list is not this module's file; effect on the module unknown (open question 1) |

## 3. Frame format (confidence: high - builders, parser and QEMU model agree)

`FE F1 <cmd> <payload> FD`, both directions, no checksum, no length. Receiver (stock): `FE` (re)starts a frame, `FD`
ends it, at most 0x92 bytes in between. Binary fields (addresses, class of device, `81` data) carry bytes >= 0xFA
as `FF 0x` (low nibble); strings (names, PIN, version) are raw, at most 16 bytes, not terminated.
A frame whose first byte is not `F1` is serial data of the connected data device: `FE FE <CI-V ..> FD`.
A frame starting `EE` is forwarded by stock to another byte stream (FUN_2002d5cc channel 2): meaning unknown.

## 4. Requests (CPU -> module)

"Used" = a caller of the request setter exists in firmware 1.40. Confidence: H = seen in stock sequences and
answered by the QEMU model; M = stock sequence clear, meaning inferred; L = builder exists, never used / meaning unknown.

| cmd | payload | meaning | reply | used | conf. | `bt` command |
|---|---|---|---|---|---|---|
| 00 | - | prepare power-down | 00 st | yes | H | `down` |
| 01 | 01 / 00 | radio enable / disable | 01 st | yes | H | `on`, `off` |
| 02 | 00 headsets / 01 data devices | inquiry | 02 per device, 03 at the end | yes | H | `search headset|data` |
| 04 | - | cancel inquiry | 03 | yes | H | `search stop`, Ctrl-C |
| 05 | bd6e cod3e | pair with a found device | 06 (auth request) and/or 05 (result) | yes | H | `pair` |
| 06 | answer [pin] | auth answer: 00 accept (+ PIN digits, raw), 01 reject (stock adds "0" when refusing a PIN) | 05 | yes | H | `accept`, `reject`, `pin` |
| 07 | profile bd6e tail | connect. profile: 0 HFP, 1 HSP, 2 data (SPP), 4 list type 3; tail 03 from the menu, 01 from auto-connect | 07, then event 16 (+ 1F) | yes | H (profile names M) | `connect` |
| 08 | 00 x bd6e | disconnect; x = 0 headset, 1 data, 3 list type 3 | 08, then 17 (+ 20) | yes | H | `disconnect` |
| 09 | b | Icom headset setting 1 (settings byte 0x446) = **One-Touch PTT** (corrected 2026-12-16, docs/BT_HEADSET_PLAN.md 2: FUN_201094E0 reads 0x446 == 1 as one-touch; Power Save is 0x445 and never goes to the module) | none awaited | yes | M | `hs powersave` (console name kept; it sends 09 = One-Touch PTT) |
| 0A | b | Icom headset setting 2 (0x447) = **PTT Beep** (corrected 2026-12-16: the manual's Icom-headset item order One-Touch PTT, PTT Beep, Custom Key Beep) | none | yes | M (I) | `hs onetouch` (console name kept; it sends 0A = PTT Beep) |
| 0B | - | sent once after an internal flag (0x2001262c) | ? | yes | L | `raw 0b` |
| 0C | - | paired list | 0C per record, or `0C 00 00` | yes | H | `list` |
| 0D | bd6e | delete a pairing | 0D st f | yes | H | `delete` |
| 0E | 00 / 01 | last connected headset / data device | 0E st f [bd6e] | yes | H | `last` |
| 0F | - | module info (16 bytes, starts with the firmware version) | 0F | yes | H | `info` |
| 10 | - | initialize (forget pairings); stock sends `01 00` first | 10 a b | yes | H | `init FORGET-PAIRINGS` |
| 11 | - | ? | 11 a b | no | L | `raw 11` |
| 12 | - | local address, class, name | 12 | yes | H | `name`, `info` |
| 13 | name (raw, <= 16) | set local name; stock default "ICOM BT(IC-705)" | 13 a b | yes | H | `name <text>` |
| 14 | - | ? | 14 a | no | L | `raw 14` |
| 18 | a b c 00 | the three headset settings at once, answer to event 18 | none | yes | M | `hs send` (automatic in `up`) |
| 1A | bd6e | headset audio link: sent when audio is needed again (FUN_20012904) | 1A st f bd6e | yes | M | `audio on` |
| 1B | bd6e | headset audio link off / power save (FUN_200126e0) | 1B st [bd6e] | yes | M | `audio off` |
| 1C, 1D | bd6e b | ? | ? | no | L | `raw` |
| 24 | b | Icom headset setting 3 (0x448) = **Custom Key Beep** (inferred, corrected 2026-12-16: the third item of the manual's list) | none | yes | M (I) | `hs pttbeep` (console name kept; it sends 24 = Custom Key Beep) |
| 25, 26 | b | ? (next to 24: further headset settings?) | ? | no | L | `raw` |
| 27 | - | version string | 27 str | no (state 7 waits for it, never asked) | H (QEMU answers) | `raw 27` |
| 28 | 01 / 00 | pairing reception on / off ("<<Pairing Reception>>") = discoverable | 28 b | yes | H | `discoverable` |
| 29 | - | ? | 29 st [16 bytes] | no | L | `raw 29` |
| 35 | b | sent when stock's transmit / audio state flag changes (FUN_20012a0c); b = !flag | ? | yes | L | `txstate` |
| 80 | 00 / 01 | serial port function: 00 when "DV Data" is selected, 01 when leaving it | ? | yes | M | `serial` |
| 81 | data (escaped, <= 30) | DV data to the data device (only while BT_DEMP is high) | - | yes | M | `dv <text>` |
| 83, 84 | - | sent after `80 00` (buffer resets?) | ? | yes | L | `serial dv` |
| 85 | 00 / 01 | CI-V echo back off / on | ? | yes | M | `serial civ|echo` |

`bd6e` / `cod3e` = 6-byte address / 3-byte class (little endian), escaped.

## 5. Events (module -> CPU)

| cmd | payload (as the stock parser reads it) | meaning | conf. |
|---|---|---|---|
| 00 | st | reply to 00 | H |
| 01 | st | reply to 01 | H |
| 02 | bd6e cod3e name | inquiry result (stock keeps 10) | H |
| 03 | b | inquiry ended (01 = cancelled, QEMU) | H |
| 05 | res f bd6e cod3 x ext name | pairing result, res 00 = paired | H |
| 06 | bd6e type passkey | auth request: type 0 PIN wanted, 1 numeric comparison (confirm), 2 passkey shown (stock answers `06 00`) | H (types from the state table: states 24 / 27 / 30) |
| 07 | st f bd6e [profile] | connect result | H |
| 08 | st [bd6e] | disconnect result. **QEMU sends one more 00 after the address; the stock parser (0x20015548) wants FD there and would drop the frame.** The driver accepts both | H |
| 0C | idx n type bd6e cod3e hfp hsp x x ext name, or `00 00` | paired list record idx of n; the record with idx = n is the last. type 0 headset (Icom if the name starts "ICOM BT-"), 1 data device, 2 / 3 further kinds (stock kinds 3 / 4) | H |
| 0D | st f | delete result | H |
| 0E | st f [bd6e] | last device of the slot, st 01 = none | H |
| 0F | 16 bytes | module info; stock shows the first 4 characters as "Bluetooth" version | H |
| 10, 11, 13 | a b | replies | H (10, 13) / L (11) |
| 12 | bd6e cod3(raw) x ext name | local address, class, name | H |
| 14 | a | ? | L |
| 15 | b | module started (sent 150 ms after reset in QEMU) | H |
| 16 | bd6e type | connected; type 00 headset, 02 data (QEMU) | H |
| 17 | bd6e type reason | disconnected (stock compares reason with 0x15) | H |
| 18 | - | module asks for the settings; stock answers with request 18 | H |
| 19 | bd6e b | kept by stock only for an Icom headset (FUN_20011e34): headset state, probably battery | L |
| 1A | st f bd6e | reply to 1A | M |
| 1B | st [bd6e] | reply to 1B | M |
| 1E, 21, 22 | bd6e b | ? (parsed and stored, no reader found) | L |
| 1F / 20 | bd6e | data (serial) link up / down | H |
| 23 | bd6e b b | ? | L |
| 27 | str | version | H |
| 28 | b | reply to 28 | H |
| 29 | st [16 bytes] | ? | L |
| 82 | data | DV data from the data device (stock: 4 x 60 bytes, CPU_DEMP low while full) | M |

The driver prints unknown events as `bt: event <cmd> <hex>`.

## 6. Stock sequences (state table) and what the driver does

Timer values are in stock ticks; the tick length was not measured, the driver uses its own bounds.

**Power-up** (states 0-16; `bt up`, replicated except the last two steps):
BTRST low -> BTPWS high, 4 ticks -> (sub-CPU bits) -> BTRST high, SCIF4 set-up, 375 ticks -> wait `15` -> wait `18`
(125 ticks; then `18 a b c 00` with the three settings; on time-out nothing is sent) -> `0F` -> `12` -> `0E 00` ->
`0E 01` -> `0C` (records collected) -> on first start `13 "ICOM BT(IC-705)"` (not done by the driver: `bt name`) ->
**`01 01`** (not done by `bt up`: `bt on`).

**Power-down** (states 17-19; `bt down`): `00`, wait for its reply (250 ticks), BTPWS low, BTRST low, SCIF4 off.

**Inquiry** (state 35): `02 t`, results `02`, end `03` (20000 ticks), cancel `04`.

**Pairing** (states 22-30): `05 bd cod` (22500 ticks) -> `06` auth request -> `06 00 <pin>` / `06 00` / `06 01` ->
`05` result -> `0C` again. With pairing reception on (`28 01`, state 47) the request arrives unasked.

**Connect / disconnect** (states 33 / 43): `07 p bd 03` (8750 ticks) -> `07`, events `16`, `1F`;
`08 00 x bd` -> `08`, events `17`, `20`. Auto-connect (setting 0x442) uses tail `01` and the last devices of `0E`.

**Initialize** (states 68-69): `01 00` -> `10`.

**Serial port function** (FUN_20012024, replicated from stock): DV Data: `80 00`, `83`, `84`; leaving DV Data: `80 01`;
echo back: `85 01` when switched on, `85 00` when switched off again.

**Data channel**: with the data link up the module passes `FE FE .. FD` frames both ways (CI-V in stock).

## 7. Console over the serial channel (`bt console on`)

Not a stock function. Console output (everything that goes to the USB console) is also sent to the data device as
`FE FE <text, at most 48 bytes> FD` frames - the only shape both the stock transmit path and the QEMU model pass.
Input: the content of each `FE FE .. FD` frame is typed into the console and ended with CR; bytes outside a frame
(a terminal on the emulator's TCP port) are taken as plain typing. Bytes >= 0xFA cannot be carried (shown as `?`).
Ctrl-C does not work over this channel. The console is switched off when the data link drops.
**Whoever is connected as data device can then run every console command** (including `subflash` and `tx-arm`): the
console is off after every start, needs `bt console on` typed on the USB console, and a device gets a data link
only after a pairing that was confirmed with `bt accept` / `bt pin`.

## 8. Commands

    bt up | down | status | info          bt on | off                 bt name [text] | discoverable on|off
    bt search headset|data|stop           bt pair <n|bd>              bt accept | reject | pin <digits>
    bt list | last | delete <n|bd>        bt connect <n|bd> [hfp|hsp|spp]   bt disconnect <n|bd>
    bt send <text> | console on|off       bt audio on|off             bt hs [powersave|onetouch|pttbeep on|off | send]
    bt txstate 0|1 | serial civ|echo|dv | dv <text> | init FORGET-PAIRINGS | raw <hex..> | mon on|off

`<n>` = number in the last `bt search` (for `pair`) or `bt list` (others). Asynchronous events are printed as
`bt: event ...`. `bt mon on` traces every module frame (`bt> ..` / `bt< ..`).

Firmware tests: `btinfo` (group m_bt, part of `run all`: power-up, 15 / 18, 0F, 12, 0E, 0C, `00`, power off; the
radio is never enabled) and `btradio` (TF_NOAUTO, only `run btradio` / `run m_bt`: `01 01`, `28 01`, `28 00`,
`01 00`). The old `bt` test of group radio is unchanged.

## 9. Behaviour inside the image

* `m_bt_poll()` runs from `bg_poll()` and does nothing while the driver is off. While up it reads SCIF4 (16-byte
  FIFO, 130 us per byte): anything that keeps `bg_poll()` away for more than 2 ms during module traffic loses bytes
  on a real radio (overrun is cleared, the parser resynchronises on the next FE; test `coexist`).
* The module is taken away by: the old `bt` test, every PWRS test (the stock idle pin set drives BTPWS low), the
  fault path. The driver sees BTPWS / BTRST / STBCR4 at the next poll, prints one line and is "off".
  So Bluetooth and the PWRS tests cannot be used together in this image.
* Settings (`bt hs`) live in RAM only.

## 10. Open questions / not verified

1. BT_TEST / BTHOP via the sub-CPU (stock sets bit 4 while the module is on): not sent. Unknown whether the real
   module needs it (QEMU does not).
2. Everything marked M / L above; in particular 09 / 0A / 24 names, 1A / 1B direction, 35, 80-85, 0B, events 19-23.
3. Whether the real module passes bytes that are not `FE FE .. FD` framed on the serial link (console framing
   assumes it does not).
4. Tick length of the stock timer, hence the real time-outs.
5. Module replies to requests the QEMU model does not answer (09, 0A, 18, 24, 35, 80-85): the driver never waits for one.
6. Class-of-device bytes >= 0xFA: stock reads the class raw in events 05 / 12 and unescaped in 02 / 0C; the driver
   unescapes in all but 12.
7. Headset audio itself (BT_AF / BTMOD through IC1003) is analogue routing outside this module.
8. QEMU: event 08 layout differs from what stock parses (section 5); the BT_DEMP level as read from PPR5 on the
   QEMU machine was not checked (the driver refuses data frames while it reads low).
