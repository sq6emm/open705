# Module GPS/GNSS (`m_gps*.c`)

Driver for the IC-705's built-in receiver IC181 (QEMU model comment: "GSU-141A, Sony GNSS"; the command set is
Sony's `@` set), NMEA parser, position / time / satellite state, Maidenhead locator, RTC from GPS time, LCD
page GPS, track log on the SD card.

**Nothing here has run on a radio.** Evidence is the Unicorn harness (`emu/diag/test_m_gps.py`, receiver model
`emu/diag/models/gps.py` = port of the shared QEMU model) plus the stock firmware analysis quoted below
(image 705E140, base 0x20005000, decompile corpus: local RE notes, not published).

    scripts/build_diag.sh
    scripts/dk.sh test python3 emu/diag/test_m_gps.py        # 14 tests

## Files
| file | content |
|---|---|
| `m_gps.h` | state structure `struct gps_state gps`, API |
| `m_gps_nmea.c` | parser, state, time-validity rule, locator, calendar, built-in vectors. No hardware access |
| `m_gps.c` | SCIF2 receive pump + line cutter, `@` commands, start / stop / power save, RTC, track log, console `gps ...`, tests |
| `m_gps_page.c` | LCD page GPS |
| `m_gps_rows.h` | rows of the test table (group `m_gps`) |
| `emu/diag/test_m_gps.py` | emulation tests |

Supply, reset, pins and UART set-up are `gps_on()` / `gps_off()` of `t_radio.c`, unchanged: GPSPWS P11_1,
GPS_RST P11_2 (low = reset), PSC P11_0 (driven high; function unknown), SCIF2 on P4_14 / P4_15 function 7,
115200 8N1 (SCBRR 16).

## Receiver commands
Format: `@<text>\r\n`; answer `[<NAME>] Done\r\n`, a data line may precede it. The driver takes any line that
contains `Done` as the acknowledge and any line that contains `Err` as a refusal; a line that starts with `[`
must carry the name of the command that is waiting (a late answer to an earlier command is ignored).

### Found in the stock image (all of them)
Command strings 0x2035d6e8..0x2035d75f, pointer table 0x2030c0b0 (index = command number of the builder
FUN_20123254), expected replies 0x2030c173..0x2030c21c, reply index map 0x2030c164.

| # | text | used by this driver | meaning | confidence |
|---|---|---|---|---|
| 1 | `GSTP` | start-up, `gps stop`, `gps off`, before a setting | stop positioning | high (name, use before every setting and before power-off) |
| 2 | `GVI` | start-up | version: the line before `[GVI] Done`, text up to the first comma (stock keeps 9 characters, shows 5) | high |
| 3 | `GSOP 1 1000 0` | start-up, `gps rate <ms>` | operating mode 1, fix interval in ms, 0 | text high; meaning of the 1st and 3rd number from Sony's public documents as I remember them (normal mode / sleep time), not checked |
| 4 | `GSBA 1` | start-up | unknown | text high, meaning unknown |
| 5 | `GNS 0x<hh>` | start-up, `gps sys` | satellite systems. Stock value: `0x09`, `| 2` if setting byte cfg+0x725, `| 4` if cfg+0x724, or `| 0x20` if FUN_2009843c() != 0 | text + stock bits high; bit names (below) medium |
| 6 | `BSSL 0x000040EF` | start-up | NMEA sentence mask. Matches the stock dispatcher's list (GGA GLL GSA GSV RMC VTG ZDA + QSM) if bit 0..7 = GGA GLL GSA GSV GNS RMC VTG ZDA and bit 14 = QZQSM | medium (consistent, not proven per bit) |
| 7 | `ABPT 60` | start-up | unknown (name suggests: automatic backup period) | text high, meaning low |
| 8 | `ABUP 1` | start-up | unknown (name suggests: automatic backup on) | text high, meaning low |
| 9 | `AEPS 1` | start-up | unknown | text high, meaning unknown |
| 10 | `GTIM <yyyy> <m> <d> <h> <m> <s>` | start-up (if the RTC date is 2024..2079), `gps time` | time assistance in UTC, numbers without leading zeros (builder case 9: RTC minus the UTC offset setting) | high for the format. Stock sends it only when the byte at 0x20380780 is non-zero; what sets that byte is not traced - this driver's condition is its own |
| 11 | `PSPM 0x1` | start-up | unknown (name suggests a power-save mode). Stock accepts a bare `Done` for it | text high, meaning unknown |
| 12 | `GSP` | start (`hot`), after a setting, power-save wake | start positioning (stock's normal start) | high |
| 13 | `GCD` | start (`cold`) | start, used by stock instead of GSP when the byte at 0x2038077f is set (cold start by name) | medium-high |
| 14 | `BUP` | `gps off`, power-save sleep | backup; stock sends it after GSTP before the supply goes off | high for the use |

### Not in the stock image
| text | where | source | confidence |
|---|---|---|---|
| `GSW` | `gps start warm`, `gps on warm` | Sony's public command list, from memory | **unverified**; the emulators acknowledge any command, so the tests prove only that it is sent |
| anything | `gps raw <text>` | - | the user's responsibility; e.g. `GSR` (hot start) and `GPPS 1` (1PPS output) exist in Sony's list as I remember it |

`@GNS` bit names used by `gps sys` (bit 0 GPS, 1 GLONASS, 2 SBAS, 3 QZSS L1C/A, 5 QZSS L1S, 6 BeiDou, 7 Galileo):
bits 0 and 3 are always set by stock (GPS + QZSS fits), 0x20 is set where FUN_2009843c() says so and the sentence
mask asks for the QZSS message sentence, which fits L1S; the rest is from memory of Sony's list. Which stock
setting drives bit 1 and bit 2 was not traced to a menu item. The hex digits are sent in upper case; the stock
case for A..F is not known (its values 0x09 / 0x0B / 0x0D / 0x0F / 0x29 would show it only for B, D, F).

### Sequences (stock: FUN_2011e22c, states 2..0x1b; shutdown FUN_20123714)
* **Start** (`gps on`, page GPS, `gpsinit`): supply + reset release, 600 ms (stock 550 ticks), `GSTP` (one repeat
  after 500 ms), `GVI`, `GSOP 1 <rate> 0`, `GSBA 1`, `BSSL 0x000040EF`, `ABPT 60`, `ABUP 1`, `AEPS 1`, [`GTIM ...`],
  `PSPM 0x1`, 500 ms, `GNS 0x<mask>`, `GSP` (or `GCD` / `GSW`). Same order as stock. Difference: stock waits up
  to 5000 ticks for each reply and then sends the same command again, for ever; the driver waits 1 s, goes on and
  reports how many commands were acknowledged. No reply to `GSTP` = "module silent", supply off again.
* **Setting change** (`gps sys`, `gps rate`): `GSTP`, 500 ms, the setting, `GSP` - the stock order for a
  changed constellation (state 0x1c.., then 0xc, 0xd, 0x1a).
* **Off**: `GSTP`, `BUP` (5 s each, as stock), supply off, pins back to inputs.
* **Power save** (`gps psave`): the stock firmware has no receiver sleep command; it stops the receiver, sends
  `BUP`, switches the supply off and starts again later (FUN_20123cc0). Stock numbers: awake 3000 ticks, off
  600 / 1200 / 2400 / 4800 ticks (table 0x2030c0ec) for the settings 1..4, setting 5 steps through them.
  `gps psave stock <1|2|4|8>` uses 300 s on and 1 / 2 / 4 / 8 min off: that reads the tick as 100 ms, which is an
  **inference** from the menu values of the manual, not a measured tick. The stock condition FUN_202139ac()
  (when not to sleep) is not traced; the driver sleeps on time alone.
* **1PPS**: no PPS line from the receiver to the main CPU is known (notes: "no PPS was established"); nothing
  implemented. **Almanac / ephemeris upload**: no such command in the stock image; assistance is `GTIM` plus the
  receiver's own backup (`ABUP`, `BUP`).

## Parser
`$` + 5 address characters + fields + `*hh`, at most 100 characters. The checksum is required (stock's helper
FUN_20215bf8 also accepts a sentence without one). A sentence is validated completely before anything is
stored. GGA, RMC, GSA, GSV, VTG, ZDA, GLL are used, everything else with a good checksum is counted as "other".
Talker ids GP GL GA GB BD GQ QZ GI GN. Satellites: table of 64, one GSV cycle of a talker replaces that
talker's entries when its last message arrived; "used" comes from GSA (system from the talker, from the NMEA 4.10
system id, or from the number range 33..64 SBAS / 65..96 GLONASS / 193..202 QZSS). Units: degrees * 1e7,
0.1 m, 0.01 kn, 0.01 km/h, 0.01 degree, DOP * 100. No floating point.
Known limits: two GSV cycles of the same talker for different signals (NMEA 4.10 signal id) replace each other;
GLL only supplies the time; BeiDou numbers above 200 inside a GN/GP sentence without a system id are taken as QZSS up to 202.

## Time validity rule (RTC)
`gps_time_invalid()` = 0 only if: a date and a time were received; year 2024..2079; the last RMC has status A;
two RMC epochs in a row (1..10 s apart) had status A; the last RMC is not older than 2.5 s. (Stock: RMC needs
two observations as well - FUN_20211c10 - and status V did not publish in the notes' fixture; stock has no
year limit.) `gps rtc set` writes at once after the next RMC; `gps rtc auto on` sets when the rule holds and
the RTC differs by 2 s or more, checked once a minute.
Written: RX8130 (RIIC1, 0x32) registers 10h..16h in one transfer and the tag 0xCC in the RTC RAM register 20h -
what the stock setter FUN_200e4698 writes for an RMC source (0xAA for ZDA). The meaning of the tag to the stock
firmware is not known.
The stock firmware keeps **local** time in the RTC (UTC + its offset setting). This image has no settings
store: `gps tz <minutes>` (RAM only, default 0 = UTC). After going back to ICOM's firmware its clock therefore
shows UTC until its own GPS time correction runs.
Accuracy: the second is written when the RMC sentence has been received and parsed, so the RTC is late by the
receiver's output delay plus the sentence time (unknown for this receiver; stock subtracts
length * 10000 / 115200 ms and waits for a second boundary - not done here). Whether writing the seconds
register restarts the RX8130's sub-second counter is not checked.

## Console
`gps` alone prints the usage. Every line ends with `=DONE` as all commands.

    gps on [hot|cold|warm]      gps off
    gps start [hot|cold|warm]   gps stop
    gps status                  gps sats                 gps loc [<lat> <lon>]
    gps sys <gps glo sbas qzss qzl1s bds gal | 0xNN>     gps rate <100..2000>
    gps time                    gps raw <text>
    gps psave <on s> <off s> | stock <1|2|4|8> | off
    gps rtc                     gps rtc set              gps rtc auto on|off      gps tz <min>
    gps log on gpx [s] | on nmea | off
    gps page                    gps feed <sentence>      gps reset

`run gps` and `watch gps` are the old test and view, unchanged; when they (or `run radio`, `run all`) power
the receiver, the driver gives it up ("receiver taken by a test") and does not come back by itself, except
while the page GPS is shown. Tests: `run m_gps` = `gpsparse`, `gpsloc`, `gpsinit` (flag TF_NOAUTO: not in
`run all`).

## LCD page GPS
Last page of the NEXT PAGE cycle (INPUTS + 1; NEXT PAGE from it leads to the first page. POWER, TX and AUDIO have the numbers
after it and are outside the cycle). Rows: fix state + driver state + version; UTC + valid / not valid; latitude,
longitude; locator (8 characters), altitude; speed (kn, km/h), course; satellites used / in view, HDOP; RTC auto
and log state; power save; 20 signal bars (48 px = 50 dB-Hz, green = used for the fix, yellow = in view),
satellite numbers, system letters (G GPS, S SBAS, R GLONASS, E Galileo, C BeiDou, J QZSS, I NavIC).
The page starts the receiver if it is off and switches it off when the page is left, unless it was started
from the console or a log is open. `gps off` is obeyed while the page is shown (row 1 says so) until `gps on`
or until the page is entered again. No receiver: "GPS receiver off: module silent", next attempt after 15 s
(each attempt blocks the main loop for about 2.5 s).

## Track log
`\GPS\<yyyymmdd>_<hhmmss>.GPX` (GPX 1.1, one `<trkpt>` per RMC with a fix, or every n seconds: lat, lon, ele,
time, fix, sat, hdop) or `.NMEA` (every accepted sentence). `TRACK_nnn` if the receiver's date is not known.
The GPX file is closed properly after every batch (the end tags are rewritten), so it is well-formed at any
moment. Written from the main loop once a second, only while the switched rails are off (rule of `out.c`:
an SD write can exceed the 131 ms watchdog period that guards PWRS); queue 4 KiB, overflow is counted
("dropped"). Card removed or a write error: the log stops, `gps status` says why. File times are the fixed
`get_fattime()` of `main/bootloader/core/diskio.c`.

## What the shared QEMU emulator should show
Its model (`qemu-machine/src/scif.c`, FP705_GPS) acknowledges every command, sends GP-talker GGA GLL GSA GSV RMC
VTG ZDA once a second after a start command, date and time from the host's UTC clock, position from
`/gps?fix=&lat=&lon=&alt=&sats=` of `live_view.py`, speed always 0.

    gps on            -> 12 lines "gps: @... -> Done", "gps: on, version 13196, 12 of 12 commands acknowledged, positioning started (hot start)"
    gps status        -> "gps fix: 3D  quality 1  used 9  view 9 ...", "gps pos: lat 52.229700 N  lon 21.012200 E  alt 110.0 m ... loc KO02MF15",
                         "gps time: utc <host UTC>  valid" (defaults of the model; other values after /gps?lat=..)
    gps sats          -> 9 lines "GPS nn el .. az ... snr .. used"
    gps rtc set       -> "gps rtc: set to <host UTC> (UTC +0 min) from RMC"; `run rtc` then shows that time
    gps page          -> the page of out/m_gps_page.png; /gps?fix=0 -> "GPS NO FIX", position rows "--"
    gps log on gpx    -> "gps: track log /GPS/<date>_<time>.GPX open ..."; gps log off -> "... closed, n points"
    run m_gps         -> gpsparse PASS, gpsloc PASS, gpsinit PASS "version 13196, 12 commands ok, .. sentences (0 bad), fix 3D KO02MF15, ..."

Multi-constellation tables, movement and broken lines cannot come from that model; use `gps feed`.

## Open questions / not verified
* Real receiver: every reply text other than `[..] Done` (error format, start-up banner), timing, whether it
  accepts `GSW`, rates other than 1000 ms (`gps rate` takes 100..2000: above 2 s the time rule could not hold), masks other than stock's.
* **Receive overruns on a radio.** The image is polled with interrupts masked; the SCIF FIFO holds 16 bytes =
  1.4 ms at 115200. The pump runs from `bg_poll`, i.e. from every wait, but an LCD row or an SD sector takes
  longer than that. The emulators hold bytes back instead of losing them, so the tests cannot show the loss
  (the `robust` test only shows that losses are counted and survived). Expect "overrun" counts and refused
  sentences on hardware; the remedy is a receive interrupt, which this image does not have by design.
* Meaning of GSBA, ABPT, ABUP, AEPS, PSPM and of the second / third GSOP number; stock conditions for GTIM and GCD.
* PSC P11_0, a possible 1PPS pin, the receiver part number behind "GSU-141A".
* Driver reaction to the fault path switching the supply off (`periph_all_off`) is coded (supply pin checked
  in every poll) but has no test.
* The stock "manual position", "GPS out" and D-PRS functions are outside this module.
