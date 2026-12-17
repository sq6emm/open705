# Module time: NTP over WLAN, chrony-style client, one time-source selector (`main/diag/m_ntp*.c`)

Status: **emulation only** (Unicorn rig, `emu/diag/test_m_ntp.py`). Never run on a radio, never run on the
shared QEMU machine by this module's author. Both network modes are **clients only**: nothing listens on
UDP 123, nothing is served.

The radio has three ways to get the time: the GPS receiver, a plain NTP (SNTP) client over WLAN, and a
chrony-style client (several servers + GPS as a reference clock, disciplined software clock). One setting says
which of them sets the RTC by itself.

## Files

| file | content |
|---|---|
| `main/diag/m_ntp.h` | interface of the whole module |
| `main/diag/m_ntp_pkt.c` | NTP packet layer (RFC 4330), timestamp / era / offset arithmetic, built-in vectors (test `ntpself`) |
| `main/diag/m_ntp.c` | software clock, one request / answer over the WLAN module's UDP sockets, server names, SNTP client (`ntp ...`), RTC writing, time-source record, the selector, `time status` |
| `main/diag/m_ntp_chrony.c` | chrony-style client and the `time ...` console |
| `main/diag/m_time_lf.c` | the long-wave sources DCF77 / e-CzasPL in the selector: when a run starts, who may write, `time lf ...` |
| `main/diag/m_ntp_rows.h` | test-table rows, group `m_ntp` |
| `emu/diag/test_m_ntp.py`, `emu/diag/models/ntp_srv.py` | rig tests and the NTP server model behind the WLAN model |

## The selector: `time source off|gps|ntp|chrony|auto [ntp|chrony]` and `time source dcf77|eczas`

| setting | who sets the RTC by itself | RTC tag (RAM register 20h) |
|---|---|---|
| `off` (default) | nobody; only typed commands (`gps rtc set`, `ntp sync`, `time makestep`, `time save`) | - |
| `gps` | the GPS module: when its time is valid, then checked once a minute, corrected from 2 s (the existing `gps rtc auto` path, unchanged) | CC |
| `ntp` | the SNTP client: one query every `ntp auto` interval while the WLAN link is up | AA |
| `chrony` | the chrony-style client, from its disciplined clock (servers + GPS as one more reference) | AA |
| `auto` | GPS while its time is valid, otherwise the SNTP client. The SNTP client keeps asking but leaves the RTC alone while GPS is valid ("RTC left to GPS") | CC / AA |
| `auto chrony` | the chrony-style client is the only writer; GPS is its preferred reference while valid, the servers take over when the fix is lost | AA |

- "GPS time valid" is the GPS module's own rule (`gps_time_invalid()`: receiver running, RMC with a valid date,
  not stale).
- At any moment at most one of them writes: `gps_rtc_auto` (the GPS module's writer) is on only for `gps` and
  `auto`; the SNTP automatic queries run only for `ntp` and `auto`; the chrony-style engine runs only for
  `chrony` and `auto chrony`. `auto` without a network part given keeps the last one (`time source chrony`
  makes it chrony, `time source ntp` makes it ntp).
- With no usable source nothing is written: the RTC keeps the time (`time status`: `active now: none (...)`).
- Typed commands always write (`gps rtc set`, `ntp sync`); `ntp sync` is refused while the chrony-style client
  runs (it owns the clock), `ntp query` works everywhere and writes nothing.
- Stored as `time_source=off|gps|ntp|chrony|auto|auto-chrony` in `\OPEN705\WLAN.TXT` (the line is rewritten,
  everything else in the file is kept) and applied at the next start: from the main loop when the card is
  mounted, at the latest at the first `ntp` / `time` command.
- The older switches still work and move the selector: `gps rtc auto on` = `time source gps`, `gps rtc auto off`
  = `off` (from `auto`: the network part alone); `ntp auto on [<min>]` = `time source ntp` (and sets the
  interval), `ntp auto off` = `off` (from `auto`: `gps`). They do not write the file.
- `time status` shows the setting, who is active now, who set the RTC last, how long ago, the correction at that
  moment (new minus old RTC time, whole seconds: the RTC has no finer reading; for NTP the detail text also has
  the measured offset in ms), write counts per source, RTC time and the software clock.
- `gps status` (line `gps rtc:`) and `ntp status` show the last writer too (`source GPS (RMC), 12 s ago`).

### Long-wave sources: `time source dcf77|eczas`, `time lf ...` (`m_time_lf.c`)

DCF77 (77.5 kHz) and e-CzasPL (225 kHz) are decoded by module m_lftime (M_LFTIME.md) from the receiver's audio. In
the selector they are **on-demand sources**: nothing is received all the time; a *run* borrows the receiver (tuned
to the time signal, decoded in the background), sets the RTC and gives the receiver back as it was.

| setting | who sets the RTC by itself |
|---|---|
| `time source dcf77` / `time source eczas` | that long-wave signal alone (GPS writer off, no SNTP queries, chrony-style client stopped): one run 5 s after it is selected, then one every interval |
| `time source auto` | as before: GPS, otherwise the SNTP client. Long-wave is **not** used |
| `time source auto` + `time lf dcf77\|eczas [hours]` | long-wave is the last fallback: a run every interval, started only at a moment when neither GPS (time valid) nor the network (WLAN link up) can set the RTC |
| `time source auto chrony` | one writer, the chrony-style client: `time lf` is not used (said by `time lf`) |

```
time lf                               the fallback setting, the interval, counts
time lf dcf77|eczas|off [<hours>]     fallback source for `auto` and the interval, 1..168 h (default 24 h; the interval
                                      also applies to `time source dcf77|eczas`); stored as time_lf=dcf77,24
time lf sync [dcf77|eczas] [force]    typed: one run now (the selected / fallback source if none is named)
```

Rules (decided here):
- **The operator comes first.** A run the selector starts by itself begins only while the receiver is idle:
  receiver off, no audio session, no band path up, no transmission, no `lftime` decoding. Otherwise it is
  **deferred** and looked at again every minute (`time status`: `run DEFERRED: the receiver is on`).
- Any console line other than `time ...` / `lftime ...` ends a run in progress before that command runs (receiver
  given back; the run counts as deferred and starts again after a minute if the receiver is idle then).
  `time status` and `lftime status` can be used to watch a run. RE-RUN ALL ends it too.
- **One writer.** When a run has confirmed the time, it sets the RTC only if this source may still write at that
  moment: the selection did not change, and in `auto` there is still no valid GPS time and no WLAN link. Otherwise
  the result is `ok, RTC left alone ... RTC left to GPS` and the next run is one interval later.
- Typed commands always write, as everywhere: `time lf sync` (background, watch with `time status`) and
  `lftime sync dcf77|eczas` (blocking). `time lf sync` is **refused** while the receiver is in use by the operator;
  `time lf sync ... force` borrows it and gives it back word for word. Never while transmitting (refused with and
  without `force`). `lftime sync` always borrows (its old behaviour).
- After a run: RTC set or left alone -> next run one interval later; time-out / receiver could not be set ->
  15 minutes later; ended by the operator -> one minute later.
- Run time-outs: e-CzasPL 120 s (a clean signal confirms in 9 to 12 s), DCF77 300 s (two consecutive minutes:
  2 to 3 min, plus up to 40 s if the receiver's gain has to be searched, M_LFTIME.md 5a).
- Every RTC write of these sources is in the one record: tag AA, `m_time_source_note(TSRC_DCF77 | TSRC_ECZAS,
  detail, ...)` - also for the typed `lftime sync`. The software clock of this module is stepped to the decoded time
  unless the chrony-style client runs (it owns the clock).
- `time_source=dcf77|eczas` and `time_lf=<dcf77|eczas|off>,<hours>` in `\OPEN705\WLAN.TXT`, applied at the next start.

`time status` lists every source with its last result:
```
time: source GPS: time not valid: receiver off; last: none
time: source NTP: no WLAN link; last: none
time: source chrony: not running; last: none
time: source DCF77: on demand; not used by itself (time source dcf77 | time lf dcf77 | time lf sync dcf77); last run: none
time: source e-CzasPL: on demand; next run in 86389 s; last run: RTC set 11 s ago: RTC set, time confirmed after 11.4 s; RTC set 11 s ago (three agreeing frames after 11.4 s, C/N0 59 dB-Hz)
```

UTC offset: one value for everything, `gps tz <min>` = `ntp offset <min>` (minutes the RTC is ahead of UTC,
-840..840, RAM only as before). The RTC is written through the GPS module's existing path (RX8130, registers
10h..16h + tag in 20h). Tag AA is what the stock setter writes for a source other than RMC (read from the
decompilation, not checked against a radio).

## SNTP client: `ntp ...`

    ntp status
    ntp server <name|ip>[:port]      default pool.ntp.org, port 123; stored as ntp_server= in \OPEN705\WLAN.TXT
    ntp sync                         one query (3 attempts, 2 s each); sets the software clock and the RTC
    ntp query                        the same, nothing written
    ntp auto on [<1..1440 min>] | ntp auto off      = time source ntp / off; default 60 min
    ntp offset <minutes>             = gps tz

Protocol rules (RFC 4330):

- request: 48 bytes, LI 0, version 4, mode 3, everything zero except the transmit timestamp, which is a number
  made for this one request (not the time). The answer must carry it as its origin timestamp.
- an answer is used only if it comes from the address and port asked, is at least 48 bytes, mode 4, version not
  0, origin = our number, transmit timestamp not zero. Anything else is ignored and the wait goes on (counted,
  the reason of the last one is shown).
- final answers, no retry: stratum 0 = kiss-o'-death (code shown), leap indicator 3 (not synchronised),
  stratum above 15.
- era: a timestamp with the top bit clear is taken as era 1 (2036-02-07 .. 2104), with it set as era 0. Dates
  outside 2024..2099 are refused (the RTC holds 2000..2099).
- offset = ((T2 - T1) + (T3 - T4)) / 2, delay = (T4 - T1) - (T3 - T2); T1 / T4 from the software clock, whose
  resolution is the firmware's 1 ms tick.
- `ntp sync`: the clock is stepped by the offset, the RTC is written at the next full second (waits up to 1 s).
- automatic queries: first one 5 s after the link is up, then every interval; never two within 15 s; one
  attempt per query; after a failure 1, 2, 4 .. 64 min; kiss code RATE doubles the interval, any other kiss
  code stops the automatic queries until the selector or `ntp auto` is set again.
- server name: resolved by the WLAN module's DNS client (`wlan_dns`, 5 s) at every query.
- DHCP NTP option (42): **not available**. The CC3120 host interface gives address, gateway and DNS only
  (event 0x1825 / NetCfgGet); neither this driver nor the QEMU model exposes option 42.
- the request number is not cryptographically random (cycle counter, ms tick, module MAC, message counter
  mixed): good against stale and stray answers, not against an attacker on the path who can read the request.
  No authentication (no NTS, no symmetric keys).

### Access-point mode

When the WLAN module is our own access point there is no upstream network and no name service. Every time
client (SNTP and chrony-style) then accepts a server only if it is an **address inside the AP's subnet**
(192.168.59.0/24 as configured, i.e. a station that joined and runs an NTP server) and not the radio's own
address. Anything else is refused before any packet or DNS query is sent:

    ntp: FAILED: access point mode has no upstream network: the server must be an address inside 192.168.59.0 mask 255.255.255.0 (ntp server <ip>), not 'pool.ntp.org'

## Chrony-style client: `time ...`

Own implementation of the published behaviour; no chrony code was used.

    time sources | time stats | time tracking
    time server add <name|ip>[:port] | time server del <name|n> | time server list     up to 4; server 1 is the SNTP server
    time poll <min> <max>            log2 seconds, 4..10; default 6 10 (64 s .. 1024 s)
    time prefer gps|ntp              default gps
    time gpsoffset <ms>              added to the GPS sentence time (default 0)
    time makestep <ms> <limit>       default 1000 3; limit -1 = always, 0 = never
    time makestep                    step to the reference now
    time rtcsync <s>                 default 660
    time save                        RTC + drift file now

- **Software clock**: UTC = raw + correction. raw = RTC at first use (minus the UTC offset) + the ms tick.
  correction(t) = steps + frequency x elapsed + slew in progress. Nothing else in the firmware is changed by
  it; the RTC is written from it.
- **Sources**: up to 4 NTP servers and the GPS receiver. Servers: a burst of 4 requests 2 s apart at start (and
  after an outage), then one per poll interval starting at min; after 4 good answers in a row the interval
  doubles up to max; an unreachable server (8 misses) is backed off towards max and its name is looked up
  again; RATE lengthens its interval, another kiss code takes it out (`d`). One request per pass of the main
  loop, 1 s time-out (the main loop waits that long for a silent server). GPS: the time of the last RMC
  sentence against the clock at its arrival, every 16 s, dispersion taken as 200 ms.
- **Sample filter**: the last 8 samples per source, each stored as "source - raw clock". Offset of the source =
  the sample with the lowest delay, moved to now with the source's slope. A sample further from that prediction
  than 4 x its root distance (at least 10 ms) is ignored once; the second such sample in a row restarts the
  source's history (the source or the tick jumped).
- **Statistics** (`time stats`): straight line through the samples: frequency (ppm), residual standard
  deviation, skew = deviation / span. The frequency is used only from 60 s span and at most 10 ppm skew.
  8-bit reach register and last-answer age in `time sources`.
- **Selection**: each usable source (reach not 0, last sample not older than 8 poll intervals, GPS valid) gives
  the interval offset +/- root distance (delay/2 + root delay/2 + root dispersion + 1 ms + deviation + 15 ppm
  x age). The point covered by most intervals wins if more than half of the usable sources cover it; sources
  that do not cover it are falsetickers (`x`). No majority (for instance two sources that disagree): no
  reference. Among the agreeing ones (`+`): GPS if `prefer gps` and valid, otherwise the smallest root
  distance (`*`).
- **Discipline**, at every new sample of the reference (or a change of reference): frequency := the reference's
  slope; offset: stepped if at least the makestep threshold and fewer clock updates than the limit so far,
  otherwise slewed at 83333 ppm (1/12 s per second).
- **RTC** (`rtcsync`): written from the disciplined clock at the first synchronisation, after every step,
  every 660 s while synchronised, and at power-off / `reboot` (`m_time_shutdown()`). Not written in hold-over.
- **Drift file** `\OPEN705\DRIFT.TXT`: `<ppm> <skew ppm>` (the layout chrony uses), written hourly while a
  measured frequency exists, at power-off / `reboot`, and by `time save`; read at start and applied until the
  sources give a frequency of their own.
- **Hold-over**: no usable source -> the clock runs on with the last frequency (measured or from the drift
  file); `time tracking` says so; polls go on at the backed-off interval. WLAN off or no link counts as failed
  polls without sending anything.

### Differences from real chrony

No NTS, no symmetric-key authentication; no hardware or kernel timestamping (1 ms tick, timestamps taken in
the polled main loop); no interleaved mode; no server or peer role, no `allow`, no command socket (`chronyc`);
no source combining (one reference; the others only vote); no pools (`pool` directive: a name is one source,
resolved to one address); fixed 8-sample history and a plain least-squares line instead of chrony's adaptive,
weighted regression and its poll-adjustment heuristics; no leap-second handling (the leap indicator is only
checked for 3); no temperature compensation; `makestep` and `rtcsync` semantics are similar but the RTC is
simply set (no RTC drift tracking, no `rtcfile`); the drift file holds the tick's frequency error relative to
the sources, there is no kernel frequency to steer. Slew rate fixed at 83333 ppm. IPv4 only.

## Tests

Firmware, group `m_ntp`: `ntpself` (packet / era / offset vectors, no hardware, part of `run all`), `ntpsync`
(one query over WLAN, nothing written; TF_NOAUTO: nothing in the automatic run transmits on WLAN).

Rig (`scripts/dk.sh t python3 -u emu/diag/test_m_ntp.py [name ...]`, suite `diag-m_ntp` of `test_all.sh`):
`selftest`, `sync`, `name`, `reject`, `timeout`, `wlan_down`, `era`, `auto`, `gps_coexist`, `selector`,
`selector_lf` (the long-wave words, profile lines, source lines, a run that cannot start; the runs with a signal are
`fw_time_*` of `emu/diag/test_m_lftime.py`), `chrony_select`, `chrony_drift`, `chrony_step`, `chrony_holdover`, `chrony_gps`, `ap_rule`. The server model
answers through the WLAN model's UDP layer with configurable offset, frequency error, delays, stratum and
faults (silent, wrong origin, mode 5, wrong source, short, zero transmit, kiss codes, LI 3).

## On the shared QEMU machine (expected, not run)

The QEMU CC3120 model bridges guest sockets to the QEMU process's host sockets (`host-net`, default on).
Station mode: gateway 192.168.1.1 and the radio's own address map to the container's 127.0.0.1 (same port),
another 192.168.1.N maps to 127.0.0.N, any other address goes out through the container's network; names go
through `dns-override` or the container's resolver. So either of these makes a server reachable:

1. an NTP responder inside the emulator's container on 127.0.0.1, unprivileged port, e.g. UDP 10123
   (`tools/netmock/t_ntp.py` of the emulator tree has such a responder), then `ntp server 192.168.1.1:10123`;
2. real outbound UDP 123 + DNS from the container (not checked), then the default `pool.ntp.org` or an address.

| console line | expected |
|---|---|
| `wlan on`, `wlan connect QEMU-AP anything` | `connected to 'QEMU-AP' ..., ip 192.168.1.70 ...` |
| `ntp server 192.168.1.1:10123` | `ntp: server 192.168.1.1 port 10123 (stored in \OPEN705\WLAN.TXT)` (or `not stored: no card`) |
| `ntp query` | `ntp: 192.168.1.1:10123 stratum N, offset +S.mmm s, delay D ms, attempt 1`, `ntp: RTC not written (query only; ntp sync sets it)` |
| `ntp sync` | the same first line, then `ntp: RTC set to <date time> (UTC +0 min) from NTP`; `ntp status` -> `time source: NTP (...)` |
| no responder | after 6 s `ntp: FAILED: no answer from 192.168.1.1:10123; 3 attempts, 2 s each` |
| `time source ntp`, `ntp auto on 1` | a query 5 s later and then every minute; `ntp status`: `auto on, every 1 min, next query in N s` |
| `time source chrony`, after about 15 s `time sources` | `time: ^* 192.168.1.1:10123 ... 2 6 017 ...`; `time tracking`: `reference: 192.168.1.1 (stratum N)`, `state: synchronised` |
| `time status` | `time: time source chrony (...)`, `active now: chrony ...`, `RTC last set by chrony (first synchronisation, reference 192.168.1.1) N s ago, ...` |
| `time source eczas` (RF scene with the e-CzasPL signal on 225 kHz), 20 s later `time status` | `time: time source eczas (only the long-wave time signal e-CzasPL sets the RTC: a run of the receiver when it is idle), every 24 h; ...`; then `active now: e-CzasPL (on demand, ...)`, `RTC last set by e-CzasPL (three agreeing frames after 1x.x s, C/N0 nn dB-Hz) N s ago`, `source e-CzasPL: on demand; next run in 863xx s; last run: RTC set N s ago: RTC set, time confirmed after 1x.x s` |
| `time source dcf77` (scene with DCF77 on 77.5 kHz), `lftime status` after 30 s, `time status` after 4 min | `lftime: gain: AGC fast (0.1 s), RF nnn - found by search: ...`, `second marks: found, depth 8x %`; then `RTC last set by DCF77 (two consecutive minutes after 1xx.x s, marks nn %, RF nnn)` |
| `time source auto`, `time lf eczas 6`, no GPS fix, WLAN off | `time: long-wave fallback eczas, interval 6 h; ...`; 5 s later a run; `active now: e-CzasPL (long-wave fallback: ...)`. With a GPS fix or the WLAN link up: `source e-CzasPL: on demand; fallback not needed now: GPS can set the RTC` |
| `ifdsp on 7074000 usb 2`, `time lf sync eczas` / `time lf sync eczas force` | `time: long-wave run REFUSED: the receiver is on - the operator comes first (...)` / `time: long-wave run of eczas started (forced): ...`, afterwards `ifdsp status` shows 7074000 Hz USB FIL2 again |
| `wlan mode ap` (or `wlan ap on <ssid> <pass>`), `ntp sync` | `ntp: FAILED: access point mode has no upstream network: ...` |
| AP mode, QOM `ap-client` set, responder on the container's 127.0.0.1:10123, `ntp server 192.168.59.10:10123`, `ntp sync` | as the station case (the QEMU model maps the first AP client's address to 127.0.0.1) |

GPS in QEMU: as far as the GPS model there gives valid RMC sentences, `time source gps` / `auto` behave as in
the rig; not looked at.

## Not verified / open

- Nothing here ran on hardware. RTC tag AA for a non-RMC source and its meaning for the stock firmware: read
  from the decompilation only.
- Real-network behaviour (packet loss, asymmetric delay, real pool servers, DNS round robin) is not exercised;
  the rig's delays are fixed and symmetric.
- The 1 ms tick's real frequency error and stability (the drift the engine measures) are unknown; in the rig
  the tick is exact and the servers are given an error instead.
- GPS sentence latency on the real receiver is unknown (rig model: about 50 ms); `time gpsoffset` is there
  for it. With `prefer gps` the clock follows the sentence time including that latency.
- The software clock is not used by anything else yet (logs, GPS track): it exists for the time module.
- The network console (`wlan console`) refuses `ntp` and `time` (its allow-list was not extended).
- SD writes (profile line, drift file) are refused while the switched rails are on, as everywhere in this
  image; the setting then stays in RAM and the console says `not stored`.
- `ntp offset` / `gps tz` is RAM only (as before this module).

## Registration lines in existing files

- `main/diag/main.c`: `#include "m_ntp.h"`; one help line; `else if (streq(line, "ntp")) m_ntp_cmd(arg);` and
  `else if (streq(line, "time")) m_time_cmd(arg);`; `m_time_shutdown();` in the `reboot` line; `m_ntp_poll();`
  in the main loop after `m_gps_poll();`
- `main/diag/tests.c`: `#include "m_ntp_rows.h"` twice
- `main/diag/m_gps.c` / `m_gps.h`: wrappers `m_gps_rtc_read/_write/_errtext`, `m_gps_tz/_tz_set`; source note and
  correction in `rtc_set_from_gps()`; `source ...` appended to the `gps rtc:` status line; `gps rtc auto on|off`
  goes through `m_time_alias()`
- `main/diag/m_power.c`: `#include "m_ntp.h"`; `m_time_shutdown();` first thing in `deep_standby()`
- `main/diag/m_wlan_app.c` / `.h`: `wlan_profile_get()` / `wlan_profile_put()` (one value of the profile file)
- `test_all.sh`: suite line `diag-m_ntp`
- `main/diag/Makefile`: none; version not bumped.
