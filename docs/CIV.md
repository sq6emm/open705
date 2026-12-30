# CI-V in open705 (firmware 20261223v04)

This file lists every CI-V command and subcommand of the stock IC-705 and says what open705 does with it.
It also describes the open705 extension (command `7F`): transverter bands and the identify probe.

The engine is `main/firmware/rtcore/civ.c`. Its hooks into the application are in `main/firmware/api/civhook.h`,
which also holds the extension's command bytes. Tests: `emu/fw/test_fw_civ.py` (suite fw-civ),
plus `civ_full` in `emu/fw/test_fw_bt.py` and `emu/fw/test_fw_wlan.py`.

Sources (page numbers are the printed numbers on the pages):

- **[RG]** Icom, *IC-705 CI-V Reference Guide* (2020, 29 PDF pages; the printed page number is the PDF page minus 1).
  Command table pp. 3-15, command formats pp. 16-27.
- **[BM]** Icom, *IC-705 Basic Manual* (version 7): SET mode, pp. 8-16 (Connectors > CI-V), 8-22 (Bluetooth Set > Data Device Set),
  8-24 and 8-25 (WLAN Set > Remote Settings), 13-2 ([microUSB] port functions).
- **[AM]** Icom, *IC-705 Advanced Manual* (1a): p. 9-1 "About USB SEND/Keying" (two virtual COM ports),
  p. 10-1 (Bluetooth data device), p. 11-1 (RS-BA1 remote control over WLAN). The Advanced Manual has no command table;
  it points to [RG].

The [RG] text was extracted inside Docker (poppler-utils in the image `o705-ocr:1`). No ICOM file is part of the repository.

## 1. Interfaces

The stock IC-705 offers CI-V on three interfaces. It has no wired CI-V jack (no REMOTE jack; [BM] 13-2 lists CI-V only on the [microUSB] port).
open705 runs **one** engine for every interface. Each transport is an `ext.h` session (`rtcore/extport.c`).
The first byte `FE` of a session selects CI-V. Each session has its own receive and transceive state (`struct civ_st`).
The control lease (one controlling session at a time) and the transmit ownership are the `extport.c` rules, the same on every port.
A transceive frame goes to every CI-V session that is open at that moment.

| Interface | Stock IC-705 | open705 | Settings (MENU) | Tested |
|---|---|---|---|---|
| USB virtual COM | USB (A) "IC-705 Serial Port A (CI-V)" = CI-V; USB (B) = RTTY decode / DV data / weather / GPS out ([BM] 8-16, [AM] 9-1) | **Supported.** USB CDC function 1 (the data port, `usb1`) = CI-V or the framed API. Function 0 is the service console; `civ on` moves the console port to the engine as well (`con`). Policy: control + CI-V PTT always (the cable is the operator's). | MENU > System > CI-V address, CI-V transceive, CI-V USB echo back | fw-civ (all cases; the USB host model on ACM1) |
| Bluetooth SPP (data device) | SET > Bluetooth Set > Data Device Set > Serialport Function: CI-V (Echo Back OFF) default, CI-V (Echo Back ON), DV Data ([BM] 8-22, [AM] 10-1) | **Supported.** A paired data device opening its SPP link = session `bt` (`rtcore/btsvc.c`). Read only by default; MENU > Bluetooth > Control and CI-V PTT open control and keying. DV Data over SPP: not in open705. | MENU > Bluetooth > Control, CI-V PTT, CI-V echo back | fw-bt civ_full (7F 00, 1A 05 0131, 7F 01, transceive over SPP, echo back), pair_civ, ctrl |
| WLAN | SET > WLAN Set > Remote Settings: Network Control, Control Port (UDP) 50001, Serial Port (UDP) 50002, Audio Port (UDP) 50003, Network User1/2, Internet Access Line ([BM] 8-24, 8-25): the RS-BA1 / RS-MS3 protocol, CI-V carried inside it | **Different transport.** open705 carries raw CI-V frames on its own TCP port (MENU > WLAN > TCP port, default 50705; `rtcore/wlansvc.c`). **The Icom UDP network protocol (RS-BA1 login, tokens, the 50001 / 50002 / 50003 streams, audio) is NOT implemented**, so RS-BA1, RS-MS3W / RS-MS3A and wfview's network mode cannot connect. Reason: it is a separate session protocol with login, keep-alive, sequence and retransmit handling and an audio stream; that is a subsystem of its own, not part of this change. Programs that can use a TCP serial port (hamlib `rigctl -m 3085 -r host:port`, WSJT-X via hamlib "network" or a virtual COM bridge) work. | MENU > WLAN > TCP port, CI-V PTT | fw-wlan civ_full (7F 00, 1A 05 0131, 7F 01, transceive over TCP), readonly, civptt_off; fw-civ rigctl_net (real hamlib 4.6.2 over TCP, optional) |
| Console fallback | (no stock equivalent) | `civ on` on the service console port | as USB | fw-civ sets (framed API on the fallback) |

**Echo back.** The stock radio has "CI-V USB Echo Back" for USB (default OFF) and "CI-V (Echo Back ON / OFF)" for the Bluetooth serial port.
When echo back is on, every complete frame received is sent back before its answer. open705: key `civecho` (USB and the console fallback), key `btecho` (Bluetooth).
Both are off by default and can be switched on. The stock radio has no echo setting for the network, and neither does open705's TCP port.

**Settings the stock IC-705 does not have:** a CI-V baud rate (USB is a virtual port, so there is none) and a "CI-V USB -> REMOTE transceive address"
(that item is on radios with a REMOTE jack, not on the IC-705). [BM] 8-16 lists only CI-V Address, CI-V Transceive and CI-V USB Echo Back.

## 2. Settings

Every setting is a settings-store key held by the RT-core (`rtcore/civ.c` `civ_cfg_*`). Each one is shown in MENU and is in the
application's network / console key list (`app/menu.c` `net_int`, `net_keys`). Each one can be read with SETTINGS_GET and set with
SETTINGS_PUT on the console, from the application and from the aux client.

| Key | Values (default) | MENU row | Stock item |
|---|---|---|---|
| `civaddr` | 1..223 = 01h..DFh (164 = A4h) | System > CI-V address (shown `A4h`) | SET > Connectors > CI-V > CI-V Address |
| `civtrv` | 0 / 1 (1) | System > CI-V transceive | ... > CI-V Transceive (default ON); also `1A 05 0131` |
| `civecho` | 0 / 1 (0) | System > CI-V USB echo back | ... > CI-V USB Echo Back (default OFF); also `1A 05 0132` |
| `btecho` | 0 / 1 (0) | Bluetooth > CI-V echo back | Bluetooth Set > Data Device Set > Serialport Function |
| `civxvrf` | 0 IF / 1 RF (1) | Transverters > CI-V frequency | (open705 only); also `7F 03`. A saved IF choice remains in effect. |
| `civdgpush` | 0 / 1 (0) | System > CI-V decode push | (open705 only): new decode lines sent unsolicited (6.4) |

## 3. Frame rules

- Frames are `FE FE <to> <from> <cmd> [sub] [data] FD`. A longer preamble is accepted. `FC` (jam) drops the frame.
  The engine takes frames addressed to `civaddr` and frames addressed to `00`. Every other frame is ignored. Any controller address is answered.
- Answers echo the command, the subcommand and the sub-extension bytes exactly, as hamlib's `icom_frame_matches_cmd` expects.
  OK = `FB`, NG = `FA`.
- **Every command open705 does not support gets `FA`**, as on the stock radio. Every refused value also gets `FA`. Values are never clamped.
  20261223v04 also changed `14 0A` with a value above 0255: it was clamped to 0255 before and now gets FA.
- A read is the command with no data. A write is the same command with data.
- A write needs the control lease. The session takes the lease implicitly (15 s, renewed by every frame to the radio). A write gets FA while another session holds the lease, or when the session's policy is read only.
- A write of a setting (`1A 05`, `10`, `14 09 / 0C / 19`, `16 47`, the FM tones, the TRV profiles) is applied and stored like the same change made in MENU.
  It goes into the open705 settings block only. ICOM's calibration and chip-ID blocks are never written.
  The application is told about RT-core keys (EV_SETTING), so MENU shows the new value at once.
- Frequencies are 5 BCD bytes, little-endian pairs, 1 Hz. From 10 GHz on, 6 bytes are sent (the IC-905 convention).
  On the IC-705 this happens only with `civxvrf` = RF on a TRV band. 4-, 5- and 6-byte frequencies are accepted on `00`, `05` and `25`.
- **CI-V transceive** (`civtrv`, stock default ON). After every pass the engine compares the RT-core's frequency and mode with what it last reported to that session.
  A change sends `FE FE 00 <civaddr> 00 <freq> FD` and / or `FE FE 00 <civaddr> 01 <mode> <filter> FD` to every CI-V session.
  The session's own change is not sent back to it: for 400 ms after one of its accepted commands, changes are not sent to that session.
  A change made on another port inside that window is not sent to that session either.
  When the TRV band changes, the report waits until the dial has moved (1 s at most). This avoids a bogus RF made of the new offset and the old dial.
  `7F 01` (TRV band change) is sent to every port, the one that sent the command included.
- `00` / `01` sent **by the controller** set the frequency / mode with no reply. This is the stock behaviour for transceive frames.

## 4. Command table

Status: **S** = supported (read and write where the stock radio has both), **R** = supported, read only,
**FA** = answered FA (the reason is in the table or in the legend below).

FA reasons:

- **MEM**: open705 has 100 memory channels 00..99 (memory group 00 only, rtcore/memch.c, `\OPEN705\MEMORY.CSV`; docs/FM_REPEATERS.md), but no memory MODE (a channel is recalled into the VFO), no call channels, no other memory groups and no memory scan.
- **SCAN**: open705 has no scan functions.
- **DUP**: open705 has repeater duplex (DUP- / DUP+ / the offset, FM only; 20261225, docs/FM_REPEATERS.md), but no auto repeater and no DV repeater simplex (RPS).
- **SPEECH**: open705 has no voice synthesizer.
- **DV**: open705 decodes D-STAR voice headers for display, but it has no D-STAR operation. There is no DV transmit, call-sign memory, repeater list, DR, auto reply, DV data, D-PRS transmit or GPS logger.
- **NOFN**: the stock function does not exist in open705 (for example VOX, speech compressor, monitor, manual / auto notch, twin peak filter, IF filter shape, voice TX memory, keyer memories, antenna tuner, SD recorder).
- **SCOPE**: CI-V scope waveform output (`27 00`) and the stock scope settings are not implemented. open705's scope runs on its own stream (framed API STREAM_OPEN scope) with its own settings (MENU > Scope).
- **NOMAP**: open705 has the function, but not in a form that maps onto the stock value without inventing a scale. The note says what differs.
- **API**: denied by the external API rules (`rtcore/ext.h`): the application's own actions (power off) are not taken from outside.

| Cmd | Sub | Stock function [RG page] | open705 | How / reason |
|---|---|---|---|---|
| 00 | - | transceive frequency [3, 16] | S | sent on a change (see 3); from the controller: set frequency, no reply |
| 01 | - | transceive mode [3, 16] | S | sent on a change; from the controller: set mode (filter optional, default FIL1), no reply |
| 02 | - | read the band edge frequencies [3, 16] | FA | NOMAP: open705 has a 15-band table and transmits at any tunable frequency (a warning outside the region's bands). The stock "band edge" answer has no counterpart. |
| 03 | - | read the operating frequency [3, 16] | R | RT-core dial; RF on a TRV band with `civxvrf` = 1 |
| 04 | - | read the operating mode [3, 16] | R | mode + filter 01..03 |
| 05 | - | set the operating frequency [3, 16] | S | SET_FREQ; RF mode automatically selects a matching transverter and converts RF to IF; FA for an ambiguous profile or unreceivable IF |
| 06 | - | set the operating mode [3, 16] | S | SET_MODE; the filter optional (the mode's own); clears the data mode |
| 07 | (none) | select the VFO mode [3] | S | FB (open705 is always in VFO mode) |
| 07 | 00 / 01 | select VFO A / B [3] | S | VFO_OP SELECT |
| 07 | A0 | equalize VFO A and B [3] | S | VFO_OP EQUAL |
| 07 | B0 | exchange VFO A and B [3] | S | VFO_OP SWAP |
| 08 | (none), 0000..0099, A0 xxxx | memory mode, channel, group [3] | S | 20261225: 08 alone FB (open705 stays in VFO mode); 08 0000..0099 selects the channel and recalls a used one into the VFO (frequency, mode, duplex, tones); 08 A0 0000 FB (group 00), other groups FA |
| 09 / 0A / 0B | - | memory write / copy to VFO / clear [3] | S | 20261225: 09 = the VFO (frequency, mode, filter, duplex + offset, tone mode, tone, DTCS) into the selected channel, its name kept; 0A recalls it; 0B clears it; saved to MEMORY.CSV 2 s later |
| 0C / 0D | - | read / send the duplex offset [3, 16] | S | 20261225: the offset in use (MENU > Receiver > FM / repeater > Offset now), 3 bytes 0.0001..9.9999 MHz; a write is stored as the band group's offset; open705 keeps kHz (a 100 Hz digit != 0 FA) |
| 0E | 00, 01, 02, 03, 12, 13, 22, 23, 24, A1..A7, D0, D3 | scan control, dF span, scan resume [3] | FA | SCAN |
| 0E | B0, B1, B2 | select channels [3] | FA | SCAN (no memory scan) |
| 0F | (none) | read split / duplex [3] | R | 01 split on, else 11 DUP- / 12 DUP+ while a duplex is set, else 00 |
| 0F | 00 / 01 | split OFF / ON [3] | S | VFO_OP SPLIT |
| 0F | 10 / 11 / 12 | simplex / DUP- / DUP+ [3] | S | 20261225: MENU > Receiver > FM / repeater > Duplex (stored); split goes off; applied in FM / FM-D only (rtcore/vfo.c) |
| 10 | 00..13 | tuning step [3] | S | MENU > Receiver > Tuning step. Codes 00 (10 Hz), 01 (100 Hz), 03 (1 kHz), 08 (10 kHz) and 13 (100 kHz) are open705 steps. The other codes get FA: open705 has no 500 Hz, 5 / 6.25 / 8.33 / 9 / 12.5 / 20 / 25 / 50 kHz steps. Its 1 MHz step has no stock code (the read gets FA). |
| 11 | (none), 00, 20 | attenuator [3] | S | FA above 74.8 MHz (no attenuator there, as stock) |
| 13 | 00 / 01 / 02 | speech [3] | FA | SPEECH |
| 14 | 01 / 02 / 03 | AF / RF gain / squelch [3] | S | SET_AF / SET_RF / SET_SQL 0..255 |
| 14 | 06 | NR level [3] | FA | NOMAP: open705's NR level (1..15) is set by the application; the RT-core state reports only on / off, so a read is not possible |
| 14 | 07 / 08 | TWIN PBT 1 / 2 [3] | FA | NOMAP: open705's PBT is width + shift (SET_PBT), not two knob positions |
| 14 | 09 | CW pitch [4] | S | MENU > CW keyer > Pitch: 0000 = 300 Hz, 0128 = 600 Hz, 0255 = 900 Hz, 5 Hz steps |
| 14 | 0A | RF power [4] | S | the session's own RF power for CI-V PTT (RAM, default 0026 = 10 %); on a TRV band the profile limit caps it |
| 14 | 0B | MIC gain [4] | S | the current MIC gain slot (mode + source), stored |
| 14 | 0C | keying speed [4] | S | MENU > CW keyer > Speed: 0000 = 6 WPM .. 0255 = 48 WPM. open705's 5 and 49..50 WPM read as the ends. |
| 14 | 0D | notch position [4] | FA | NOFN (no manual notch) |
| 14 | 0E | COMP level [4] | FA | NOFN (no speech compressor) |
| 14 | 0F | break-in delay [4] | FA | NOMAP: open705's semi break-in delay is in 10 ms steps (MENU > CW keyer > Break-in), not in dots |
| 14 | 12 | NB level [4] | FA | NOMAP: as 14 06 (NB level 1..10, on / off only in the state) |
| 14 | 15 | monitor level [4] | FA | NOFN |
| 14 | 16 / 17 | VOX / anti-VOX gain [4] | FA | NOFN |
| 14 | 19 | LCD backlight [4] | S | MENU > Display > Backlight; only the MENU levels 5, 10, 20, 40, 60, 100 % are taken (0013, 0026, 0051, 0102, 0153, 0255); other values get FA |
| 15 | 01 | squelch status [4] | R | 00 closed / 01 open (EV_STATE squelch) |
| 15 | 02 | S-meter [4] | R | 0000..0241, IARU R1 (S9 = -73 dBm HF / -93 dBm from 30 MHz) |
| 15 | 05 | various squelch status [4] | R | open = squelch open and (no tone squelch, or the tone heard) |
| 15 | 07 | OVF status [4] | FA | NOMAP: the RT-core has no ADC overflow indicator in its state |
| 15 | 11 / 12 | Po / SWR [4] | R | while keyed, 0000 in receive |
| 15 | 13 | ALC [4] | R | while keyed: the EV_METER raw ALC 0..1023 scaled to 0000..0120 (uncalibrated against the stock meter) |
| 15 | 14 | COMP meter [4] | FA | NOFN |
| 15 | 15 | Vd [4] | R | 0013 = 10 V .. 0241 = 16 V |
| 15 | 16 | Id [4] | R | 0121 = 2 A, 0241 = 4 A (EV_METER) |
| 16 | 02 | preamp [4] | S | 00 / 01 / 02 |
| 16 | 12 | AGC [4] | S | 01 FAST / 02 MID / 03 SLOW; 00 = AGC OFF is an open705 extension |
| 16 | 22 / 40 | NB / NR [4] | S | on = the UI key's levels (NB 5, NR 8) |
| 16 | 41 | auto notch [4] | FA | NOFN |
| 16 | 42 / 43 / 4B | repeater tone / TSQL / DTCS [4] | S | MENU > Receiver > FM tone mode (01 = that mode, 00 = off if it was that mode). The tone squelch decode is the IF-DSP's (27A, 7E 0B). |
| 16 | 44 / 45 / 46 | compressor / monitor / VOX [4] | FA | NOFN |
| 16 | 47 | BK-IN [4] | S | 00 off / 01 semi (MENU > CW keyer > Break-in; on = 300 ms); 02 full break-in FA (NOFN) |
| 16 | 48 / 4F / 56 / 57 | manual notch, twin peak, filter shape, notch width [4] | FA | NOFN |
| 16 | 50 | dial lock [4] | FA | NOFN (no dial lock function in open705's MENU) |
| 16 | 58 | SSB TX bandwidth WIDE / MID / NAR [4] | FA | NOMAP: open705 has one SSB TX bandwidth, 2.1 or 2.4 kHz (MENU > Receiver > TX bandwidth) |
| 16 | 5B | DSQL / CSQL [4] | FA | DV |
| 16 | 5C | GPS TX mode [4] | FA | DV (no D-PRS / NMEA transmit) |
| 16 | 5D | tone squelch function [4] | S | 00 OFF, 01 TONE, 02 TSQL, 03 DTCS; 06..09 (split TX / RX tone modes) FA (NOFN) |
| 17 | - | send CW messages [4, 16] | FA | NOFN: the RT-core keyer has no text sender in this version |
| 18 | 00 / 01 | power OFF / ON [4] | FA | API: power off is the application's action only. Power on cannot be received with the CPU off. |
| 19 | 00 | transceiver ID [5] | R | `civaddr` |
| 1A | 00 | memory contents [5, 17] | S | 20261225: group 0000, channels 0000..0099; read = the RG layout (115 bytes: split / select 00, the receive block twice, the name), blank = FF; write the same (split ON FA, the second block not kept, no call signs / DV squelch), FF = clear |
| 1A | 01 | band stacking register [5, 18] | FA | NOMAP: open705's band stacks (3 registers per band) use another band list (15 bands incl. 630 m and 4 m) and hold no memory-content fields; not mapped in this version |
| 1A | 02 | keyer memory [5, 19] | FA | NOFN (no keyer memories) |
| 1A | 03 | IF filter width [5, 19] | FA | NOMAP: FIL1..3 have fixed widths per mode; there is no per-filter width setting over the API |
| 1A | 04 | AGC time constant [5, 19] | FA | NOMAP: AGC FAST / MID / SLOW presets, no time constant |
| 1A | 05 | SET items [5-14] | see section 5 | 21 of 360 items supported, 339 FA |
| 1A | 06 | data mode with filter [14, 21] | S | USB-D / LSB-D / AM-D / FM-D |
| 1A | 07 / 08 | NTP access, NTP result [14] | FA | NOMAP: MENU > Time > NTP: sync now is an action without a stock-form status |
| 1A | 09 | OVF indicator [14] | FA | NOMAP (as 15 07) |
| 1A | 0A | share pictures [14] | FA | DV |
| 1A | 0B | power supply type [14] | R | 00 external (DC jack or USB supply), 01 the battery pack alone |
| 1B | 00 / 01 | repeater tone / TSQL tone frequency [14, 21] | S | MENU > Receiver > FM tone. open705 has ONE tone for TONE and TSQL: both read the same, and a write sets it. Only the 50 Icom tones are taken. |
| 1B | 02 | DTCS code and polarity [14, 21] | S | MENU > Receiver > DTCS code / polarity; one polarity for TX and RX (a write with different TX / RX polarities gets FA) |
| 1B | 07 | CSQL code [14] | FA | DV |
| 1C | 00 | TX / RX [14] | S | PTT: TX_ARM + PTT with the 150 ms heartbeat; needs CI-V PTT on the port (USB always); FA when the RT-core refuses (TX disabled, airband, TRV limit 0, ...) |
| 1C | 01 | antenna tuner [14] | FA | NOFN (no internal tuner; an external tuner is not controlled over CI-V) |
| 1C | 02 | XFC [14] | S | VFO_OP XFC (released when the session ends) |
| 1C | 03 | read the transmit frequency [14, 16] | R | vfo_tx_hz() (split / dTX included); RF with `civxvrf` = 1 on a TRV band |
| 1E | 00 / 01 / 02 / 03 | TX band count / edges, user TX bands [14, 16] | FA | NOMAP: open705 transmits at any tunable frequency, with a warning outside the region's amateur bands. It has no TX band edges, and no user TX bands. |
| 1F | 00 / 01 / 02 | MY call / UR R1 R2 / TX message [14, 22] | FA | DV |
| 20 | 00..04 xx | DV RX call signs / message / status / GPS / D-PRS output [14, 22-25] | FA | DV |
| 21 | 00 | RIT frequency [14, 25] | S | the RIT / dTX shift -9.999..+9.999 kHz |
| 21 | 01 / 02 | RIT / dTX on [14] | S | |
| 22 | 00, 01 00, 01, 02..05 | DV TX data, DV RX data, DV set items [15] | FA | DV |
| 23 | 00 | read the position [15, 25] | FA | NOMAP: GNSS position is on the framed API (EV_GNSS); the stock format is not mapped in this version |
| 23 | 01 | GPS select [15] | S | as 1A 05 0281 (03 Manual FA) |
| 23 | 02 | manual position [15] | FA | NOFN |
| 24 | 00 00 / 01 | TX output power output for transceive [15] | FA | NOFN |
| 25 | 00 / 01 | selected / unselected VFO frequency [15, 26] | S | 5- or 6-byte frequency; RF with `civxvrf` = 1 on a TRV band |
| 26 | 00 / 01 | selected / unselected VFO mode, data, filter [15, 26] | S | |
| 27 | 00, 10..1E | scope data and settings [15, 26-27] | FA | SCOPE |
| 28 | 00 | voice TX memory [15] | FA | NOFN |
| 7F | .. | (not an Icom command) | S | the open705 extension, section 6 |

Counts for section 4, one row per command / subcommand group as listed:

- 34 rows supported (S), 13 rows read only (R), 46 rows answered FA, plus the 1A 05 row (section 5);
- the 46 FA rows by reason: NOMAP 14, NOFN 15, DV 7, MEM 4, DUP 2, SCAN 1, SPEECH 1, SCOPE 1, API 1.

## 5. `1A 05` SET items (0001..0362; the guide has no items 0040 and 0122)

The format is `1A 05 <hi> <lo>` (the item number as 2 BCD bytes). A read has no data. A write has the data. A write gets FB / FA, and a read returns the value with the same 4 bytes in front.
**Supported: 21 items** (0034, 0038, 0039, 0041, 0042, 0043, 0046, 0116, 0131, 0132, 0136, 0142, 0165, 0166, 0168, 0170, 0249, 0252, 0254, 0255, 0281): 19 read and write, 2 read only (0165, 0166). 0170 takes only +00:00.
**FA: 339 items.** Every item below that is not marked S or R gets FA.

| Item(s) | Stock item [RG page] | open705 | How / reason |
|---|---|---|---|
| 0001..0016 | Tone Control RX: SSB / AM / FM / DV / WFM / CW / RTTY HPF/LPF, bass, treble [5] | FA | NOMAP: open705 has one 3-band RX equalizer (MENU > Equalizer), not per-mode HPF / LPF / bass / treble |
| 0017, 0018, 0023..0028 | Tone Control TX: SSB / AM / FM / DV bass, treble [5] | FA | NOMAP: one 3-band TX equalizer |
| 0019..0022 | TBW: SSB wide / mid / narrow, SSB-D [5, 19] | FA | NOMAP: one SSB TX bandwidth 2.1 / 2.4 kHz |
| 0029..0033 | beep level, limit, confirmation, home CH, band edge [5] | FA | NOFN (no beeps) |
| 0034 | Auto Power OFF [5] | **S** | MENU > System > Auto power off: 00 OFF, 01 30, 02 60, 03 90, 04 120 min |
| 0035 | Power Save [5] | FA | NOFN |
| 0036, 0037 | Max TX power battery / DC [5] | FA | NOMAP: the power limit follows the supply automatically (charge manager); no user maximum |
| 0038, 0039, 0041, 0042 | TX Delay HF / 50 / 144 / 430 MHz [5, 6] | **S** | MENU > Receiver > TX delay ...: 00 OFF, 01 10, 02 15, 03 20, 04 25, 05 30 ms (keys txdelayhf / 50 / 144 / 430) |
| 0043 | Time-Out Timer [6] | **S** | key txtimeout (RAM in open705: 1..600 s): 01 3 min, 02 5 min, 03 10 min; 00 OFF, 04 20 min and 05 30 min get FA (open705's maximum is 10 min, and OFF does not exist) |
| 0044 | PTT Lock [6] | FA | NOFN |
| 0045 | Quick SPLIT on / off [6] | FA | NOMAP: open705's quick split is an action (MENU > Receiver > Quick split), not a switch |
| 0046 | SPLIT Offset [6, 19] | **S** | MENU > Receiver > SPLIT offset, -9.999..+9.999 MHz in 1 kHz steps (the 100 Hz digit must be 0) |
| 0047 | SPLIT LOCK [6] | FA | NOFN |
| 0048 | Tuner (PTT Start) [6] | FA | NOFN |
| 0049 | Auto Repeater [6] | FA | DUP |
| 0050..0052 | RTTY mark, shift, keying polarity [6] | FA | NOFN (RTTY transmit / FSK keying not in open705; the RTTY decoder has its own settings on the DIGI screen) |
| 0053..0062 | SPEECH language ... level, [SPEECH/LOCK] switch [6] | FA | SPEECH |
| 0063 | Lock Function [6] | FA | NOFN |
| 0064 | Memo Pad quantity [6] | FA | NOFN |
| 0065 | MAIN DIAL Auto TS [6] | FA | NOFN |
| 0066 | MIC Up/Down speed [6] | FA | NOFN |
| 0067, 0068 | [NOTCH] switch SSB / AM [6] | FA | NOFN |
| 0069 | SSB/CW synchronous tuning [6] | FA | NOFN |
| 0070 | CW normal side [6] | FA | NOFN (CW-R is a mode of its own) |
| 0071, 0072 | Charging (power ON), USB power input [6] | FA | NOMAP: the charge manager decides from the source (MENU > System > Charger shows it) |
| 0073 | Power OFF setting (remote) [6] | FA | API |
| 0074..0084 | Remote MIC key [A] [B] [UP] [DN], mode select SSB / CW / RTTY / AM / FM / DV / WFM [6, 7, 20] | FA | NOFN |
| 0085, 0086 | keyboard type, full keyboard layout [7] | FA | NOFN |
| 0087, 0088 | screen capture switch, file type [7] | FA | NOFN |
| 0089 | REF adjust [7] | FA | NOMAP: open705's frequency reference is its own calibration (MENU > Calibration), not a percentage |
| 0090..0102 | DV set: standby beep, auto reply, DV data TX, fast data, GPS speed, TX delay, digital monitor, repeater set, auto detect, RX record, BK, EMR, EMR AF [7] | FA | DV |
| 0103..0106 | QSO / RX log, CSV format [7] | FA | NOFN |
| 0107, 0108 | SP jack function, phones level [7] | FA | NOFN |
| 0109..0113 | USB AF/IF output select, AF level, AF SQL, beep / speech, IF level [7] | FA | NOMAP: open705's USB audio path has no AF / IF selection and no separate output level setting |
| 0114, 0115 | WLAN AF/IF output, AF SQL [7] | FA | NOFN (no WLAN audio: RS-BA1 protocol not implemented, section 1) |
| 0116 | MOD Input > USB MOD level [8] | **S** | key txusbmod (RAM): 0000..0255 = 0..100 % |
| 0117 | WLAN MOD level [8] | FA | NOFN (as 0114) |
| 0118, 0119 | DATA OFF MOD, DATA MOD source [8] | FA | NOMAP: the data modes always modulate from USB, the voice modes from the microphone (no source choice) |
| 0120, 0121, 0123, 0124 | SEND output HF / 50 / 144 / 430 [8] | FA | NOMAP: open705 has one SEND output switch for every band (MENU > Receiver > SEND output) |
| 0125..0127 | USB SEND, USB keying CW / RTTY (DTR / RTS) [8] | FA | NOFN: open705 keys only by CI-V `1C 00` and the API, never by DTR / RTS (Linux raises RTS at open) |
| 0128..0130 | external keypad voice / keyer / RTTY [8] | FA | NOFN |
| 0131 | CI-V Transceive [8] | **S** | key civtrv (MENU > System > CI-V transceive) |
| 0132 | CI-V USB Echo Back [8] | **S** | key civecho (MENU > System > CI-V USB echo back) |
| 0133, 0134 | USB (B) function, GPS out [8] | FA | NOMAP: USB function 0 is open705's service console |
| 0135 | MIC jack 8 V output [8] | FA | NOFN |
| 0136 | LCD Backlight [8] | **S** | as 14 19 |
| 0137..0140 | backlight auto adjust, screen saver battery / DC, screen OFF switch [8] | FA | NOMAP: open705 has a backlight timer in seconds (MENU > Display > Backlight timer), not the stock choices |
| 0141 | RX LED [8] | FA | NOFN |
| 0142 | Meter Peak Hold [8] | **S** | MENU > Meters > Peak needle (METER) |
| 0143, 0144 | memory name, group name popup [8] | FA | MEM |
| 0145..0152 | RX call sign / position / picture displays, DV RX backlight, TX call sign display [9] | FA | DV |
| 0153..0155 | scroll speed, opening message, power ON check [9] | FA | NOFN |
| 0156..0162 | display units: lat / long, altitude, speed, temperature, pressure, rainfall, wind [9] | FA | NOFN |
| 0163, 0164 | display / system language [9] | FA | NOFN (open705 is English only) |
| 0165 | Date [9] | **R** | UTC from open705's time sources: `20 26 12 23` = 2026-12-23. A write gets FA, because the time comes from GPS / NTP / DCF77 / e-CzasPL / RTC (MENU > Time) and there is no manual setting. |
| 0166 | Time [9] | **R** | UTC `hh mm`; a write gets FA (as 0165) |
| 0167 | NTP function [9] | FA | NOMAP: MENU > Time > Source (auto / GPS / NTP / DCF77 / e-CzasPL / RTC) is a choice, not an NTP switch |
| 0168 | NTP Server Address [9, 18] | **S** | MENU > Time > NTP server (key ntpsrv): ASCII up to 48 characters (stock 64); "pool.ntp.org" when none is set |
| 0169 | GPS Time Correct [9] | FA | NOMAP (as 0167) |
| 0170 | UTC Offset [9, 20] | **S** | open705 runs on UTC: reads `00 00 00`, takes `00 00 00` / `00 00 01` (+/- 00:00), anything else FA |
| 0171, 0172 | SD card CSV format [9] | FA | NOFN |
| 0173..0187 | scope during TX, max hold, center type, marker, VBW, averaging, waveform type / colours, waterfall display / speed / size / peak colour / marker [9, 10] | FA | SCOPE |
| 0188..0238 | scope fixed edges (17 ranges x 3) [10, 20] | FA | SCOPE |
| 0239..0242 | audio scope FFT waveform, colour, waterfall, oscilloscope colour [11] | FA | NOFN |
| 0243..0245 | voice TX level, auto monitor, repeat time [11] | FA | NOFN |
| 0246..0248 | keyer number style, count up trigger, present number [11] | FA | NOFN (no keyer memories / contest number) |
| 0249 | Side Tone Level [11] | **S** | MENU > CW keyer > Level: 0000..0255 = 0..100 % |
| 0250 | side tone level limit [11] | FA | NOFN |
| 0251 | keyer repeat time [11] | FA | NOFN |
| 0252 | Dot/Dash Ratio [11] | **S** | MENU > CW keyer > Dot / dash ratio: 28..45 |
| 0253 | rise time [11] | FA | NOFN |
| 0254 | Paddle Polarity [11] | **S** | MENU > CW keyer > Paddle reverse |
| 0255 | Key Type [11] | **S** | MENU > CW keyer > Keyer mode: 00 straight, 01 bug, 02 paddle (= iambic A or B; a write of 02 keeps the iambic mode, from straight / bug it sets iambic B) |
| 0256 | MIC up/down keyer [11] | FA | NOFN |
| 0257..0268 | RTTY decode FFT scope, USOS, new line, font colours, decode log [11] | FA | NOMAP: the DIGI screen's RTTY decoder has its own settings |
| 0269..0274 | recorder / player [11] | FA | NOFN |
| 0275..0280 | scan speed, resume, timers, main dial [11, 12] | FA | SCAN |
| 0281 | GPS Select [12] | **S** | MENU > Time > GPS receiver (key gpson): 00 OFF, 01 ON; 02 Manual FA |
| 0282..0285 | GPS options SBAS, GLONASS, power save, satellite info out [12] | FA | NOFN |
| 0286 | manual position [12, 21] | FA | NOFN |
| 0287..0338 | GPS TX mode, D-PRS position / object / item / weather fields [12, 13] | FA | DV |
| 0339..0345 | NMEA sentences, GPS message [13] | FA | DV |
| 0346, 0347 | GPS alarm area [13, 21] | FA | NOFN |
| 0348..0353 | GPS logger [13] | FA | NOFN |
| 0354 | GPS auto TX [13] | FA | DV |
| 0355 | DTMF speed [13] | FA | NOFN |
| 0356..0358 | NB level, depth, width [13] | FA | NOMAP: the NB has a level 1..10 set by the application (MENU / the NB key), not level / depth / width |
| 0359, 0360 | VOX delay, voice delay [14] | FA | NOFN |
| 0361 | call sign / name display [14] | FA | DV |
| 0362 | compass direction [14] | FA | NOFN |
| other numbers | (not in the guide: 0000, 0040, 0122, 0363 and up, or not BCD) | FA | not a stock item |

## 6. The open705 extension: command `7F`

### 6.1 Why `7F`

The command byte must not collide with a stock command, now or later. The [RG] command table uses 00..28 and no other bytes. Icom's newer radios add 29 (VFO-targeted commands) and stay below 30, as far as we know.
**This file does not check the IC-905 or IC-7760 reference guides.** No copy of them was available, so the Hamlib review should confirm 7F against those lists.
FA..FE are framing codes and can never be commands. `7F` is far from Icom's range and below FA..FE, and it is a single byte that Hamlib can send as `cmd` with `subcmd`.
A stock IC-705 answers FA, so the identify command doubles as a probe: a backend can detect open705 without affecting stock users.
All bytes live in `main/firmware/api/civhook.h` (`CIV_X_*`), so the extension can move after the Hamlib review.

Conventions, chosen to fit Hamlib's `struct cmdparams` and Icom habits:

- the reply always repeats `7F <sub> [<sub-ext>]`, a read is the command without data, and a write is the same with data;
- frequencies are **6 bytes, little-endian BCD, 1 Hz** (as `03` / `05`, IC-905 length);
- levels and counts are big-endian BCD (as `14 xx`);
- a signed value is a BCD magnitude (little-endian pairs, as `21 00`) followed by a sign byte `00` + / `01` -;
- a profile number is 1 byte BCD `01..04`; the field number is a fixed sub-extension byte;
- text is fixed-length ASCII, space padded, 0x20..0x7E only (never `FD` / `FE` / `FC`);
- every refused write gets FA. Nothing is clamped. A write needs the control lease. No TRV write or band change is taken while transmitting.

### 6.2 Commands

| Bytes | Read reply / write data | Meaning |
|---|---|---|
| `7F 00` | `7F 00` + `open705` (7 ASCII) + firmware version (11 ASCII, `YYYYMMDDvNN`) + protocol version (1 byte BCD, `01`) + capabilities (1 byte) | identify / probe (read only). Capability bits: 0 = TRV profiles and bands, 1 = IF / RF frequency switch, 2 = 6-byte frequencies from 10 GHz, 3 = CI-V transceive, 4 = the decodes (6.4). This version sends `1F`. |
| `7F 01` | `bb`: 1 byte BCD, `00` = no TRV band (the radio's own bands), `01..04` = profile 1..4 | the active TRV band. Writing `01..04` activates that band, as the BAND sheet does: the band's own register, first use = the profile's IF in USB. Writing `00` leaves to the radio's own band last used. FA: the profile is not a band (unset, IF = RF, IF outside the radio), a number above 04, or transmitting. The change is sent as a transceive frame to every port, this one included. |
| `7F 02` | 6 bytes LE BCD Hz | the TRV RF frequency, i.e. the displayed frequency = IF dial + offset (`xvtr_offset_hz`: (RF - IF) x 1000 +/- LO error). Writing converts it with `xvtr_rf_to_if`. FA when no TRV band is active, or when the IF would be outside the radio (or in its receive gap). |
| `7F 03` | `00` IF / `01` RF | "CI-V frequency on TRV" (key `civxvrf`, MENU > Transverters > CI-V frequency). Default `01`: on an active TRV band, `00`, `03`, `05`, `25 00 / 01` and `1C 03` use RF, with 6 bytes from 10 GHz. `00` uses the radio's IF and disables automatic selection. |
| `7F 04 pp ff` | the field's data (below) | one field of profile `pp` (`01..04`): read without data, write with data |
| `7F 05 pp` | `vv` + name + IF + RF + LO error + TX delay + power (31 bytes: the fields 06, 00..05 in this order) | the whole profile (read only) |

In RF mode, selected-VFO writes (`00`, `05`, `25 00`) match a configured profile's RF reference to the requested frequency's amateur band,
using MENU > Receiver > Band plan. A unique match selects the profile and tunes the corresponding IF, including LO error; a receivable
native frequency with no profile match leaves the transverter. A matching profile takes precedence over a native band. Multiple matching
profiles or an unreceivable IF are refused. An unselected-VFO write (`25 01`) uses the active profile and does not change bands. Outside
the selection ranges, an active transverter still accepts RF values that convert to a receivable IF, as before. Band changes are refused
while TX is armed or transmitting, or while application commands are pending; the client may retry. The power cap and TX delay are applied before the
next CI-V command can key the transmitter.

The existing regional warning tables supply the bands through 470 MHz. Additional matching ranges in MHz are 222-225 and 902-928
(R2 only), 1240-1300, 2300-2450 (R1/R3/Japan; R2: 2300-2310 and 2390-2450), 3300-3500 (R1/R2), 5650-5925, 10000-10500,
24000-24250, 47000-47200, 75500-81000, 119980-120020, 142000-149000 and 241000-250000. These ranges select profiles only; they
are not authorization to transmit, and national allocations can differ. The region tables for the higher bands are approximations,
not a substitute for checking the operator's national allocations.

Profile fields (`ff`). The checks are the ones MENU > Transverters makes:

| ff | Field | Data | Range |
|---|---|---|---|
| 00 | name | 9 ASCII bytes, space padded | `A-Z a-z 0-9 space - / .`, at least 1 character |
| 01 | radio IF | 6 bytes LE BCD Hz, whole kHz | 0 (unused) .. 470 MHz; IF must not equal the RF |
| 02 | transverter RF | 6 bytes LE BCD Hz, whole kHz | 0 .. 300 GHz; RF must not equal the IF |
| 03 | LO error | 3 bytes LE BCD Hz + sign | -99999 .. +99999 Hz |
| 04 | TX delay | 2 bytes BE BCD ms | 0 (off) or 10 .. 500 |
| 05 | power limit | 3 bytes BE BCD mW | 0 (TX inhibited) .. 10000; below 100 mW = refused at the key-up |
| 06 | valid | 1 byte `00` / `01` (read only) | 01 = the profile is a band now (`xvtr_ok`) |

Examples, profile 1 = "10G": IF 144 MHz, RF 10368 MHz, LO error +150 Hz, TX delay 50 ms, limit 300 mW. All are fw-civ goldens.

```
FE FE A4 E0 7F 04 01 00 31 30 47 20 20 20 20 20 20 FD          name "10G"           -> FE FE E0 A4 FB FD
FE FE A4 E0 7F 04 01 01 00 00 00 44 01 00 FD                   IF 144.000000 MHz    -> FB
FE FE A4 E0 7F 04 01 02 00 00 00 68 03 01 FD                   RF 10368.000000 MHz  -> FB
FE FE A4 E0 7F 04 01 03 50 01 00 00 FD                         LO error +150 Hz     -> FB
FE FE A4 E0 7F 04 01 04 00 50 FD                               TX delay 50 ms       -> FB
FE FE A4 E0 7F 04 01 05 00 03 00 FD                            limit 300 mW         -> FB
FE FE A4 E0 7F 05 01 FD  -> FE FE E0 A4 7F 05 01 01 31 30 47 20 20 20 20 20 20 00 00 00 44 01 00 00 00 00 68 03 01 50 01 00 00 00 50 00 03 00 FD
FE FE A4 E0 7F 01 01 FD                                        activate profile 1   -> FB
FE FE A4 E0 7F 02 FD     -> FE FE E0 A4 7F 02 50 01 00 68 03 01 FD                  RF 10368.000150 MHz
FE FE A4 E0 7F 03 01 FD                                        CI-V frequency = RF  -> FB
FE FE A4 E0 03 FD        -> FE FE E0 A4 03 50 01 00 68 03 01 FD                     (6 bytes)
FE FE A4 E0 05 50 01 10 68 03 01 FD                            RF 10368.100150      -> FB, the dial at 144.100000 MHz
FE FE A4 E0 7F 01 00 FD                                        leave the TRV band   -> FB
FE FE A4 E0 7F 00 FD     -> FE FE E0 A4 7F 00 6F 70 65 6E 37 30 35 32 30 32 36 31 32 32 33 76 30 34 01 1F FD   ("open705" "20261223v04")
```

### 6.3 Transmit safety on a TRV band

CI-V PTT (`1C 00 01`) on an active TRV band is capped by the profile's power limit, on every interface. The application sends `txcapx` (the limit as % of 10 W, 1 % = 100 mW, rounded down) with the band.
The RT-core applies it at **every** key-up from any source (`rtcore/tx.c` `key_up`). Limit 0 sends `txcapx=block`, and the key-up is refused ("TX blocked: transverter profile power limit 0"), so `1C 00 01` gets FA.
A profile write or a band change while transmitting gets FA. Tests: fw-civ `ptt_xvtr_cap` (profile set by the application) and `trv_ptt` (profile written and activated by CI-V).
The latter checks: keyed at 3 % with `14 0A 0255`, the write while keyed refused, limit 0 then FA with nothing transmitted, `txcapx=0` after leaving.

### 6.4 Decodes: `7F 10` .. `7F 13`

These commands read what open705's decoders produced (`main/firmware/dg/dg.h`): the line ring of the running decoder
(FT8, FT4, WSPR, JT4, PI4, Q65, CW, Olivia, Contestia, MFSK, DSC, POCSAG, AX.25, RTTY, NAVTEX, ACARS, PSK31, JS8, JTTY, SELCAL, ALE,
and SSTV / WEFAX status), the CW skimmer spots and RDS. They work on every CI-V interface. They only read; the decoder is still
chosen on the DIGI screen. Capability bit 4 of `7F 00` says they are there.

Conventions:

- a **sequence number** is 4 bytes of big-endian BCD (8 digits, counted modulo 100000000; the first line is 00000001);
- the **UTC** is `hh mm ss`, 3 BCD bytes (`99 99 99` = the time was not known);
- **SNR** is 1 BCD byte of dB magnitude (capped at 99) + a sign byte (`00` +, `01` -); **dt** is 2 bytes of BE BCD in 0.01 s + a sign byte;
- the **audio frequency** is 2 bytes of BE BCD in Hz; the **RF** is 6 bytes of LE BCD in Hz. On a TRV band the decoders count from the transverter RF;
  with the CI-V frequency switch at IF (`7F 03` = 00) the RF is given as the radio's IF, as all CI-V frequencies are;
- **text** is printable ASCII 0x20..0x7E only. Any other byte (the CI-V codes FC / FD / FE and everything from 0x80 up) is sent as `?` (3F). Fixed-length text fields are padded with spaces;
- the **mode id** is 1 BCD byte, the decoder number (`enum dg_mode`): 00 off, 01 FT8, 02 FT4, 03 WSPR, 04 JT4, 05 PI4, 06 Q65, 07 CW, 08 Olivia,
  09 Contestia, 10 MFSK, 11 DSC, 12 POCSAG, 13 AX.25, 14 RTTY, 15 NAVTEX, 16 ACARS, 17 PSK31, 18 SSTV, 19 WEFAX, 20 JS8, 21 JTTY, 22 SELCAL, 23 ALE;
- the longest frame is a line with 40 text characters: 4 + 25 + 40 + 1 = **70 bytes**.

| Bytes | Reply | Meaning |
|---|---|---|
| `7F 10` | `7F 10 <state> <mode> <sub> <newest 4> <oldest 4> <held 1 BCD> <IQ lost 4 BE BCD> <name 8 ASCII>` (22 data bytes) | the decoder status. `state` is 00 off, 01 waiting for IQ, 02 waiting for the time, 03 running, 04 fault. `sub` is the submode byte of `dg_start` (raw: the FT8 profile, JT4 A..G, Q65 `period << 4 | submode`, JS8 0..3). `held` is the number of lines in the ring now (it holds 64). `IQ lost` counts the IQ sets lost (ring + deframer). |
| `7F 11 <since 4> <max 1>` | up to `max` line frames, then the end frame | the lines with a sequence number above `since`, oldest first. `max` is BCD 01..16, anything else gets FA. `since` = 00000000 means from the oldest line held. FA when `since` + 1 is older than the oldest line held: those lines were overwritten, so read `7F 10` for the oldest and start again from there. The radio sends only what fits in the port's buffer now. The end frame says how many were sent, and the client asks again from the last sequence number it got. |
| line frame | `7F 11 01 <seq 4> <hhmmss 3> <mode> <snr> <sign> <dt 2> <sign> <audio 2> <rf 6> <len 1 BCD> <text len bytes>` | one decode |
| end frame | `7F 11 00 <count 1 BCD> <newest 4> <oldest 4>` | after the line frames, always |
| `7F 12 <since 4> <max 1>` | spot frames, then `7F 12 00 <count> <newest> <oldest>` | the CW skimmer spots (the ring holds 32), as `7F 11` |
| spot frame | `7F 12 01 <seq 4> <hhmmss 3> <rf 6> <snr> <sign> <wpm 1 BCD> <keyword 8 ASCII> <call 12 ASCII>` (39 data bytes) | one spot: the keyword is CQ, TEST, FD, SS, NA, UP, NCDXF or BEACON (as RBN). The skimmer keeps the RF in 32 bits, so spots above 4.29 GHz (a TRV band) are wrong. |
| `7F 13` | `7F 13 <decoding> <sync> <PI 4 ASCII hex, ---- = none> <PS 8 ASCII> <RadioText 64 ASCII>` (80 data bytes) | RDS in WFM |
| `7F 14` | FA | APRS is not offered here. The APRS receiver hands each frame once to its single consumer, the APRS station list (`aprs_rx_take`), so a CI-V reader would take frames away from the APRS screen. A non-destructive copy is a change of the APRS module, not of this one. |
| (unsolicited) | `FE FE 00 <civaddr> 7F 11 01 ...` | **decode push**, key `civdgpush` (MENU > System > CI-V decode push; off by default, can be switched on). With push on, every CI-V session gets each new line as a line frame addressed to `00`. It starts with the lines that come after the moment push was switched on (or after the session started), with no backlog. A line waits while the port's buffer is full. |
| SSTV / WEFAX | (`7F 10` only) | the picture is not sent over CI-V. `7F 10` shows that the decoder runs. |

Example: FT8, dial 14.074 MHz, line 3 "CQ DL1ABC JO62" at 12:01:30 UTC, SNR -12 dB, dt +0.3 s, 1234 Hz:

```
FE FE A4 E0 7F 11 00 00 00 02 01 FD                                         lines after 2, at most 1
-> FE FE E0 A4 7F 11 01 00 00 00 03 12 01 30 01 12 01 00 30 00 12 34 34 52 07 14 00 00 14
   43 51 20 44 4C 31 41 42 43 20 4A 4F 36 32 FD                              line 3
-> FE FE E0 A4 7F 11 00 01 00 00 00 03 00 00 00 01 FD                       end: 1 sent, newest 3, oldest 1
```

Tests: fw-civ `dg_cmds` (no decoder: the status, end frames only, FA cases, RDS idle, 7F 14 FA, `civdgpush` default) and fw-digi `civ_decodes`.
The latter runs real FT8 decodes of the fixtures ft8a + ft8b over the USB data port: the pushed lines, then 7F 10, then 7F 11 field by field against the image's own `=DIGI` lines.
fw-digi `civ_spots` checks a real CW skimmer spot "CQ ... DL1ABC" read with 7F 12.

## 7. hamlib

hamlib's IC-705 backend (rig 3085) works against this engine unchanged. The recorded 4.5.4 open / poll sequence (fw-civ `hamlib_sequence`) gives the same answers: `1A 03` and the bare `18` still get FA.
Real `rigctl` runs in fw-civ `rigctl` (4.5.4, optional, needs the image `open705-m4core-hamlib:1`) and `rigctl_net` (4.6.2 over TCP, `scripts/civ_rigctl_net.sh`).
Transceive is on by default, as on the stock radio. hamlib skips the unsolicited frames (`icom_is_async_frame`).
A program that cannot handle them can switch transceive off in MENU > System > CI-V transceive or with `1A 05 0131 00`.
