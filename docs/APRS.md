# APRS, D-PRS and the offline maps (firmware 20261218v35)

open705 receives and transmits APRS (AX.25 UI frames, Bell 202 AFSK 1200 bit/s on FM), receives and transmits D-PRS (APRS
positions in the slow data of a D-STAR DV signal - without the voice), keeps a station list and the messages, and shows the
stations on an offline map made from OpenStreetMap data on the SD card. Everything is off by default; transmitting needs MENU >
APRS > Transmit AND the radio's TX enable.

## 1. Use

| What | How |
|---|---|
| APRS screen | the **MPAD** key (again: home). MENU > APRS > APRS screen does the same |
| map | **MPAD held**, or MAP on the APRS screen, or MENU > APRS > Map |
| on / off | MENU > APRS > APRS (receive), Transmit (beacons, messages, acks) |
| frequency | **QSY** on the APRS screen: the APRS frequency (MENU > APRS > Frequency: 144.800 EU, 144.390 US, 145.175 AU, 144.640 CN, 144.660 JP) in FM (narrow) |
| beacon now | **BCN** (held: the D-PRS beacon on the frequency the radio is on) |
| a message | MENU > APRS > Message to / Message text, then Send message: up to 3 tries, 30 s apart, until the ack |
| received messages | **MSGS** on the APRS screen (in / out, `[ack]` / `[...]` / `[no ack]`); a message to my call is shown on the message line and acknowledged (when Transmit is on) |
| a station's details | tap its row (tap again: the list); on the map tap its marker |
| clear | **CLR** (held: the next page of the list) |

The station list shows, newest first: call (an object / item: its name, `via` = the station that sent it), `D` for D-PRS / D-STAR,
the distance and bearing from my position, the age, and the weather / comment / status. Details: position, speed / course /
altitude, the path, the comment, the status, the weather summary (wind, gust, temperature, humidity, pressure, rain), heard count.

Receive runs whenever APRS is on, the receiver runs in FM and neither the DIGI decoders nor a long-wave time sync use the IQ stream
(they have priority; the APRS receiver comes back when they stop). It decodes whatever FM frequency the radio is on.

### 1.1 The map

- Drag = pan; **- / +** and the **MULTI** knob = zoom (the pack's zoom range; 2..16 without a pack); the arrow keys pan by a third
  of the screen; **ME** = centre on my position; a tap on a marker = its details on the map (a tap elsewhere closes them).
- Markers: red = APRS, blue = D-PRS / D-STAR, the call next to them; my position: a green cross.
- Without a pack (or outside it) the map is plain land colour with the tile grid; the markers work the same.
- The attribution "(C) OpenStreetMap contributors" is always drawn in the corner.

## 2. Settings (MENU > APRS; stored keys of the settings store)

| Item | Key | Values (default) |
|---|---|---|
| APRS | `aprs` | 0 / 1 (0) - the receiver |
| Transmit | `aprstx` | 0 / 1 (0) - beacons, messages, acks; the radio's TX enable is needed as well |
| My call-SSID | `aprscall` | e.g. `SQ6EMM-9`; empty = MENU > Spots > My call (`mycall`) without an SSID |
| Symbol | `aprssym` | `/>` car (default), `/-` house, `/[` jogger, `/k` truck, `/b` bike, `/v` van, `/Y` yacht, `/<` motorcycle, `\n` node, `/_` weather |
| Comment | `aprscmt` | up to 40 characters (`open705`) |
| Path | `aprspath` | 0 `WIDE1-1,WIDE2-1` (default), 1 `WIDE1-1`, 2 `WIDE2-2`, 3 `WIDE2-1`, 4 none |
| Beacon | `aprsint` | 0 manual (BCN), 1..6 = every 5 / 10 / 15 / 20 / 30 / 60 min, 7 = smart beaconing (GPS: 30 min at <= 5 km/h, 3 min at >= 90 km/h, in between 180 x 90 / speed s; a turn of 28 deg + 255 / speed after 30 s) |
| Position | `aprspos` | 0 GPS (EV_GPS: MENU > Time > GPS receiver on), 1 fixed |
| Fixed latitude / longitude | `aprslat`, `aprslon` | degrees, e.g. `51.1020`, `17.0380` (negative = S / W) |
| Frequency | `aprsfreq` | 0 144.800 (default), 1 144.390, 2 145.175, 3 144.640, 4 144.660 MHz |
| D-PRS receive | `dprs` | 0 / 1 (0): the D-STAR receiver beside the AFSK one |
| D-STAR RPT1 / RPT2 | `dprsr1`, `dprsr2` | `DIRECT` (default; a repeater call makes the header a repeater header) |
| Status | - | receiving / waiting, frames, FCS errors, stations, frames sent |

The beacon: `<call>>APZ705,<path>:=DDMM.mmN/DDDMM.mmE<sym>[CCC/SSS][/A=nnnnnn] <comment>` (messaging capable `=`; course / speed and
altitude from the GPS when moving). Destination `APZ705` (an APZ = experimental software tocall).

## 3. How it works

### 3.1 Receive path (the IQ stream, not the speaker audio)

The IF-DSP's IQ stream (mode 2: 12 kS/s complex baseband centred on the dial, flat to +-4.5 kHz, -3 dB at 5.6 kHz, dsp/CONTRACT.md
6.3.2) holds the whole 12.5 kHz channel around the dial; with the radio on the APRS frequency the dial IS the FM carrier. The FM
discriminator runs on the main CPU (angle of z[n] z*[n-1]); the receiver's own FM demodulator and squelch are not used. An FM
signal with 3 kHz deviation and 1200 / 2200 Hz tones (Carson 10.4 kHz) fits; D-STAR GMSK (+-1.2 kHz, ~6 kHz) easily.

`main/firmware/dg/aprs_dg.c` is the IQ ring consumer (as dg_lf.c: never beside the DIGI decoders) -> `aprs_modem.c` AFSK demodulator:
DC blocker, two quadrature correlators over one bit (10 samples) at 1200 / 2200 Hz, the normalised decision (|M|^2 - |S|^2) /
(|M|^2 + |S|^2) (independent of the deviation and of +-6 dB tone twist), a 32-bit DPLL at 1200 bit/s, NRZI, HDLC (flags, bit
unstuffing, aborts), CRC-16 X.25 -> `aprs_parse.c` (APRS 1.0.1: positions uncompressed / compressed, with time, CSE/SPD, /A=,
Mic-E incl. altitude and the message codes, objects, items (killed too), status, messages / ack / rej, weather fields, raw NMEA
RMC / GGA, telemetry noted) -> `aprs_db.c` (40 stations, 16 messages; distance / bearing from my position).
Host measurement (emu/fw/aprs_host): a frame decodes at 12 dB carrier-to-noise in 12 kHz every time, 4 of 10 at 8 dB.

### 3.2 Transmit path (the RT-core's transmit sample stream, API 0.9 + 20261218)

The frame (`ax25_encode` -> `hdlc_bits`: 38 flags = 300 ms TXD, the frame + FCS bit-stuffed, 3 flags; NRZI tones) is turned into
the instantaneous frequency of the FM signal (phase-continuous AFSK, +-3 kHz flat deviation, int16 Hz at 48 kS/s: `afsk_tx_run`)
and written into the transmit sample stream ring (`o705_txaring`, format `O705_TXA_FMT_FMFREQ`); the application then keys the
radio as the TX key does (TX_ARM in the receiver's FM, PTT with the lease heartbeat). The RT-core (`rtcore/txa.c`) sends the IF-DSP
source word `7E 02 02 00` (DCR_PLAY is baseband IQ: limiter and RF ramp only, dsp/CONTRACT.md 7) and streams
z = 0.37733 exp(j phi) (the IF-DSP's own FM carrier level: the RF power is the TX power setting) over DCR_PLAY (SSIF0 transmit,
DMA channel 4, 2 x 100 ms register sets); at the end of the samples (eos) it un-keys by itself and the source goes back to
`7E 02 00 00`. Every transmit gate of the RT-core applies unchanged (txenable, the inhibits, the time-out, the lease, the airband
block, ...). The application transmits only on the APRS frequency in FM, not while a packet is being received (DCD 0.5 s), at most
once every 5 s; a queued transmission that cannot go within 60 s is dropped with a message.

### 3.3 Station list and messages

One entry per call (objects / items per name). A message to my call (SSID compared, `-0` = none) is stored once (the sender's retries
are recognised by the id) and acked (`:CALL     :ackNN`). My messages: `{NN}` ids, 3 tries, `acked` / `rej` when the answer comes.

## 4. Tests

| Suite | What |
|---|---|
| `fw-aprs-host` | host build of dg/aprs_*.c + dstar.c (gcc:13): CRC check value, the frame codec, modem loopback (clean, 1.5 kHz offset, 1.8 kHz deviation, 12 dB and 8 dB noise), every parser form, distance / bearing, the list, messages / acks; D-STAR header FEC with 20 bit errors, D-PRS CRC, the whole GMSK transmission through FM IQ into the receiver |
| `fw-aprs-ref` | multimon-ng (GPL-2+, container `o705-decref:1`) decodes the firmware modulator's beacon AND the AFSK the emulated radio put on DCR_PLAY (from fw-aprs/tx_beacon) |
| `fw-aprs` | emulator: rx_list (8 packet types + a noisy one from an independent Python generator through the emulated IQ stream / SSIF3 DMA), tx_beacon (the frame on the wire = the expected one, the source words, un-key at eos, the loopback into the firmware's receiver), msg_ack (the ack of a received message; my message acked), tx_gates (APRS TX off / txenable 0 / off frequency: nothing keyed), dprs (an independent D-STAR stream: header, message, D-PRS position; the firmware's D-PRS beacon looped back), map / map_nopack (goldens `aprs_map`, `aprs_map_nopack`; zoom, drag, MULTI), screen (goldens `aprs_list`, `aprs_details`, `aprs_msgs`), maps_tool (the pack format) |

## 5. Maps: making the pack for your area (one command)

Two makers write the same pack format (5.3): `mkmap.sh` (5.1, pure Python, from a Geofabrik extract; a city and its surroundings) and
`mkmap-pm.sh` (5.2, the fast pipeline: whole countries / continents in minutes).

### 5.1 A small area from OSM data (mkmap.sh)

1. Download ONE OpenStreetMap extract of your region from Geofabrik, e.g. https://download.geofabrik.de/europe/poland/dolnoslaskie-latest.osm.pbf
   (no tile server is ever used: the OSM Foundation's tile usage policy forbids bulk downloads of tile.openstreetmap.org; the tiles
   are rendered here from the OSM data).
2. `tools/maps/mkmap.sh dolnoslaskie-latest.osm.pbf --center 51.10,17.03 --radius 50` (Docker: osmium-tool cuts the area and the
   features, `tools/maps/mkmap.py` renders them) -> `out/maps/MAP.PAK`. Options: `--zoom 6-14` (default), `--bbox S,W,N,E`.
3. Copy it to the card as `\OPEN705\MAPS\MAP.PAK`: in the card reader of a PC, or over USB while the radio runs (product firmware
   20261221v89+): `python3 tools/svcfile.py -p /dev/ttyACM0 put out/maps/MAP.PAK '\OPEN705\MAPS\MAP.PAK'` - streamed `sd put2`, about
   0.6-0.9 MB/s expected (USB full speed through the radio's USB 1.1 hub is the limit; estimate, not yet measured on the radio), the
   radio keeps working meanwhile and the map takes the new pack when the upload is verified. The bootloader's `sd put` (same command,
   it falls back) is stop-and-wait: ~0.2 MB/s with the 20261221 svcfile.py, 59 kB/s before.

`tools/maps/mkmap.sh --estimate --center 51.10,17.03 --radius 50` prints the tiles and the card space; at 51 deg N:

| zoom | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | total |
|---|---|---|---|---|---|---|---|---|---|---|
| tiles, 50 km radius | 2 | 4 | 4 | 9 | 25 | 81 | 289 | 1122 | 4356 | 5892 |
| card space (1..6 KiB a tile) | | | | | | 0.1-0.5 MiB | 0.3-1.7 MiB | 1.1-6.6 MiB | 4.3-25.5 MiB | <= 34.5 MiB |

(A 20 km radius needs about a sixth of that; zoom 15 would quadruple the zoom-14 row.) Tiles with nothing but land are left out.
Rendering is pure Python: a 50 km pack to zoom 14 takes tens of minutes on a PC.

Style (4-bit palette): land, water areas, rivers / canals (streams from z13), built-up areas, woods / parks, minor roads (z12+),
major roads with a casing, motorways / trunks, railways (z9+), the coastline as a line, place names in a 5 x 7 font (city / town
from z8, village z11, suburb / hamlet z13; letters folded to A-Z). Limits: multipolygon relations (big lakes, forests drawn as
relations) and sea areas are not filled; labels may overlap.

### 5.2 Big areas, fast (mkmap-pm.sh)

```
tools/maps/mkmap-pm.sh                                    # the default: Europe z6-11 + Poland z12-14 -> out/maps/MAP.PAK
tools/maps/mkmap-pm.sh --region europe:-25,34,45,72:6-11 --region poland:14.07,49.0,24.15,54.84:12-14 [--out out/maps/MAP.PAK]
```

A region is `NAME:W,S,E,N:ZMIN-ZMAX` (degrees: west, south, east, north; a tile in two regions comes from the later one). Options:
`--out` / `--work` (paths inside the repository; work default `out/maps/work`), `--renderers N` (default 4), `--pool N` (renderers
in each, default 32), `--build YYYYMMDD` (a Protomaps build; default the latest), `--keep` (keep the extracts: a second run reuses
them), `--no-check`. Every step runs in Docker:

1. The latest Protomaps daily planet build (https://build-metadata.protomaps.dev/builds.json; vector tiles made from OSM) is cut per
   region by `protomaps/go-pmtiles extract` over HTTP range requests: only the bbox and the vector zooms ZMIN-1..ZMAX-1 (tileserver-gl
   draws a 256 px tile of zoom z from the vector tiles of zoom z - 1). Europe z6-11: 1.4 GB, Poland z12-14: 0.9 GB.
2. `--renderers` containers of `maptiler/tileserver-gl` draw 256 px PNG tiles in the style `tools/maps/o705-pm.json` (open705's own
   work, the palette of `mkmap.py`: land, water, built-up, green, minor roads from z12, major roads with a casing, motorways, railways
   from z9, borders, place names in Noto Sans).
3. `tools/maps/pmpack.py` (container `tools/maps/Dockerfile.pm`: Python + numpy + Pillow) fetches every tile, maps each pixel to the
   4-bit palette through a 32768-entry RGB555 lookup table (the nearest palette colour), deflates it and writes the pack. Land-only
   tiles are left out (as in 5.1); identical tiles (open sea, plain forest) are stored once, their index entries share the blob.
   The sea is kept (one shared blob + 16 bytes of index a tile), so the coast looks right.
4. `tools/maps/test/test_pmpack.py --pack` checks the pack with the reading rules of `map.c` (header, the binary search finds every
   entry, every blob inflates to 32768 bytes, all offsets inside the file, under 4 GiB).

The extracts and the renderer config are deleted at the end. The default run (473,583 tiles) takes about 7.5 minutes on a 32-core PC
with 4 renderers (about 1,300 tiles a second); the result is about 1.1 GiB, 472,744 tiles of which 349,521 distinct (5.3: the
radio side). `pmpack.py preview MAP.PAK --at LAT,LON --zoom Z --out x.png` draws 3 x 3 tiles of a pack as the radio shows them. Tests: `tools/maps/test/test_pmpack.py` (unit tests, packer container) and
`emu/fw/test_fw_aprs.py map_pm` (the MAP screen on a pack of this writer; `O705_MAP_PAK=<small pack>` runs it on a real one).

### 5.3 The pack on the radio

Pack format (`main/firmware/app/map.c`): `"O7MAP1\0\0"`, u32 tiles, u32 index offset, u8 zmin, u8 zmax, u16 256, u32 flags, the 16
RGB565 palette entries at 32; the index (16 bytes a tile: (z << 24) | x, y, offset, length; sorted); each tile = raw deflate of
256 x 256 4-bit pixels (32768 bytes). Several index entries may point at the same blob (5.2 does that for identical tiles). The
offsets are u32 and the card is FAT32: a pack must stay under 4 GiB.

Zoom: the map zooms over the pack's zmin..zmax everywhere (6..14 for the default 5.2 pack), and no further. Where the pack has no
tile at that zoom (outside Poland at z12-14, land-only tiles, outside every region) the tile is drawn as plain land with the tile
grid; there is no fallback to a scaled-up lower zoom. The markers and the attribution are drawn the same. The radio reads it through the RT-core's read-only file call (`api_file_read`, API 0.9 + 20261218),
binary-searches the index on the card, inflates with the installer's decoder (`main/installer/inflate.c`, shared) and caches 20
decoded tiles in the application scratch RAM (`O705_APP_AREA`).

## 6. D-PRS (D-STAR) - receive and transmit without the voice

open705 does not run ICOM's DV DSP and has no AMBE vocoder: D-STAR VOICE is out of scope. D-PRS needs neither: `dg/dstar.c` is a
GMSK modem and the DV framing on the main CPU.

- Receive: the same FM discriminator on the IQ stream; 4800 bit/s at 2.5 samples a bit (a DPLL nudged by interpolated zero
  crossings, bits read at the interpolated bit centre; bit 1 = the negative deviation); bit sync 1010.. + frame sync
  `111011001010000`; the radio header (660 bits: descrambled x^7 + x^4 + 1, de-interleaved 24 columns of 28 / 27, Viterbi K = 3
  rate 1/2, CRC-16 X.25 checked) -> MY / UR / RPT1 / RPT2; the 96-bit voice frames: the slow-data bytes (XOR 70 4F 93, every 21st
  frame the data sync 55 2D 16 re-aligns the frames) in 6-byte blocks: `0x3n` GPS / D-PRS text (n bytes), `0x40..43` the
  20-character message; the end pattern. Into the station list: the MY call (D-STAR, its UR / RPT path, the message as status),
  `$$CRCxxxx,<TNC2 APRS packet>` lines (CRC checked) as the packet's station (D-PRS), `$GPRMC / $GPGGA` (GPS-A) as the MY call's
  position.
- Transmit (BCN held, MENU > APRS > D-PRS beacon now): header MY = my call (without the SSID), UR = CQCQCQ, RPT1 / RPT2 from the
  settings (DIRECT = simplex), suffix `705`; 42 voice frames (0.84 s) of the standard AMBE silence frame; slow data = my comment
  as the 20-character message + `$$CRCxxxx,<call>>API705,DSTAR*:=<position>...`; GMSK BT 0.5, +-1200 Hz, made as the FM
  instantaneous frequency (10 samples a bit at 48 kS/s) and sent through the same transmit sample stream (DC coupled: no extra
  DSP work was needed). On the frequency the radio is on, in FM.
- **Not verified against ICOM radios**: the JARL document could not be read; the constants and rules are the published ones (OpenDV
  / ircDDBGateway / MMDVM defines), the interleaver and scrambler are written from their description, the D-PRS CRC is assumed to be
  CRC-16 X.25 over the text after the comma. The tests check the firmware against an independent generator in Python written from
  the same rules. Interoperability with an IC-705 / ID-52 in DV mode is the owner's first check.

## 7. Licences and attribution

- All APRS / AX.25 / D-STAR code in `main/firmware/dg/aprs*.c`, `dstar.c`, `app/aprs*.c`, `app/map.c`, `rtcore/txa.c`,
  `tools/maps/` was written for open705 (GPL-3); no code of direwolf or multimon-ng is in the firmware. multimon-ng (GPL-2+) is
  used only as a reference decoder in a test container.
- Map data: (C) OpenStreetMap contributors, ODbL 1.0 (https://www.openstreetmap.org/copyright). The map screen shows the
  attribution; a pack you make is a Produced Work of the OSM database. The test extract `tools/maps/test/tiny.osm` is made up.
- osmium-tool (BSL-1.0) runs in the maps container only.
- The fast pipeline (5.2): the Protomaps basemap builds are vector tiles of OSM data (ODbL; the pack stays a Produced Work with the
  same attribution on the screen). protomaps/go-pmtiles (BSD-3-Clause) and maptiler/tileserver-gl (BSD-2-Clause) run in their
  official images only; the labels are drawn with Noto Sans (SIL OFL 1.1) shipped in the tileserver-gl image. The style
  `tools/maps/o705-pm.json`, `pmpack.py` and `mkmap-pm.sh` are open705's own work (GPL-3).
