# Module WLAN: CC3120 host driver (`main/diag/m_wlan*.c`)

Host-side driver for the TI CC3120MOD network processor (IC1101, RSPI1) in the open705 diagnostic firmware:
scan, station connect (open / WPA2 passphrase, profile from the SD card), DHCP read-back, access-point role,
TCP / UDP sockets, DNS lookup, HTTP GET to a file on the SD card, and a TCP console that carries the firmware
console. The SimpleLink host protocol is implemented here from scratch; no TI source is in the tree.

**Nothing here has run on a radio or against a real CC3120.** All evidence is the Unicorn harness
(`emu/diag/test_m_wlan.py`) against `emu/diag/models/cc3120_net.py`, a port of the WLAN / socket part of the shared
emulator's device (`qemu-machine/src/cc3120.c`). It has not been run on the shared QEMU machine either.

## Files

| file | content |
|---|---|
| `main/diag/m_wlan.h` | driver API, error codes, `struct wl_info wl` |
| `main/diag/m_wlan.c` | pins + RSPI1, transport, events, device start / stop / restart, scan, connect, AP role, sockets, DNS |
| `main/diag/m_wlan_app.h`, `m_wlan_app.c` | profile file, `wlan_http_get()`, TCP console service |
| `main/diag/m_wlan_cmd.c` | console command `wlan ...`, firmware tests of group `m_wlan` |
| `main/diag/m_wlan_rows.h` | the five rows of the test table |
| `emu/diag/models/cc3120_net.py` | harness model (network simulated inside the harness) |
| `emu/diag/test_m_wlan.py` | 13 emulation tests |

Registration lines in existing files are listed at the end.

## Console

    wlan on | off | status | scan | profile | ip | disconnect
    wlan connect [<ssid> [<passphrase>]]          no arguments: \OPEN705\WLAN.TXT
    wlan mode [sta|ap]                            stored mode: `wlan on` joins the stored network / starts the stored AP
    wlan ap on [<ssid> [<passphrase> [<channel>]]] | ap off | ap max <1..4>
    wlan dns <name>
    wlan tcp <host> <port> <text>                 connect, send text + CRLF, print the first answer, close
    wlan udp <host> <port> <text>                 one datagram, wait 2 s for an answer
    wlan listen <port> [<seconds>]                accept one TCP connection, echo what it sends first, close
    wlan udplisten <port> [<seconds>]             wait for one datagram
    wlan http <http://host[:port]/path> <file>    GET to a file on the card, prints length and SHA-256
    wlan console on [<port>] | console off        TCP console, default port 2323

Every line starts with `wlan: `; a failure is `wlan: FAILED: <what>: <text> (<code>)`. Ctrl-C ends a wait.
`run m_wlan` runs the firmware tests `wlstart wlscan wlsta wlnet wlap`. They are `TF_NOAUTO`: they switch the
2.4 GHz radio on and need an access point, so `run all` does not include them. The old test `wlan` (group radio,
power-up + version only) is unchanged; it reports SKIP while this driver has the module powered.

### Profile file `\OPEN705\WLAN.TXT`

Read at run time, `key=value` lines, `#` comments, blanks around key and value ignored. A file larger than
1023 bytes or a value longer than its field (SSID 32, passphrase 64, key 64, URL 127) is an error, nothing is cut:

    ssid=...            station network
    pass=...            passphrase (also passphrase= / psk=); none = open network
    security=open|wpa2  optional; default wpa2 when pass= is present
    ap_ssid=...  ap_pass=...  ap_channel=N     for `wlan ap on` without arguments
    ap_max_sta=1..4     stations the access point admits (default 1 as stock; `wlan ap max <n>` writes it)
    mode=sta|ap         `wlan on` comes up as station / access point (`wlan mode sta|ap` writes it)
    time_source=...  ntp_server=...            written by `time source` / `ntp server` (M_NTP.md)
    console_key=...     8 to 64 characters; the TCP console asks for it first
    url=http://...      used by the firmware test wlnet

Secrets: the passphrases and the console key are never printed or logged (`********`), the file buffer, the
command descriptor and the transmit buffer are cleared after use. A passphrase typed on the command line is
visible once, in the echo of the typed line (console only, not in the RAM log or on the card); use the file.

## Two modes: station and access point

    wlan mode            show the stored mode
    wlan mode sta|ap     store it (mode= in \OPEN705\WLAN.TXT, the line is rewritten, the rest of the file is kept) and,
                         if the driver is on, switch now: role change + module restart, then the stored network is
                         joined (sta: ssid=, pass=, security=) or the stored access point is started (ap: ap_ssid=,
                         ap_pass=, ap_channel=, ap_max_sta=)

- `wlan on` with `mode=` in the file comes up in that mode by itself: station = joins the stored network,
  access point = starts the stored AP. Without a `mode=` line `wlan on` only starts the driver, as before.
- `wlan status` shows `wlan: mode sta|ap (mode= in \OPEN705\WLAN.TXT)` or `mode not set`, and in the AP role
  the stations with their addresses and the admitted maximum.
- In the AP role `wlan connect` is refused (`station role needed (wlan mode sta, or wlan ap off)`).
- `mode=ap` without `ap_ssid=`: `wlan on` says so and leaves the module in the role it has.
- Station join / address / leave in the AP role are logged (`wlan: station <mac> joined`, `... has address
  <ip>`, `... left`; `log`, or live with `logv on`).
- Sockets work the same in both modes: the TCP console, `wlan tcp|udp|listen` and the time clients reach a
  station that joined our AP by its leased address. Name lookup and anything outside the AP's subnet do not
  exist in AP mode (the time clients refuse such servers, M_NTP.md).

### Access point as stock

`wlan ap on` / `wlan mode ap` configure the module the way ICOM's firmware does before it starts its access
point (FUN_2024f34c / FUN_2024f0dc of the stock image; all values take effect at the module restart):

| setting | command on the wire | value | stock |
|---|---|---|---|
| DHCP server pool | NetAppSet 0x9C0B, app 2, option 0, 12 bytes {lease, first, last} | 4096 s, 192.168.59.10 .. 192.168.59.19 | same |
| SSID / security / passphrase / hidden / channel | WlanSet 0x8CB5, id 0, options 0 / 6 / 7 / 4 / 3 | from the command or the file; WPA2 or open; not hidden | SSID, WPA2 and passphrase from the radio's settings, hidden 0, channel 1 |
| station ageing | WlanSet id 0, option 0x1A, u16 | 60 | same |
| maximum stations | WlanSet id 0, option 0x13, u8 | 1; `wlan ap max <1..4>` / `ap_max_sta=` | 1 |
| AP TX power | WlanSet id 1, option 0x0B, u8 | 0 (full power) | same |
| AP address | NetCfgSet 0x8432, id 8, option 4, 16 bytes {ip, mask, gateway, dns} | 192.168.59.1 / 255.255.255.0, gateway = dns = itself | same |

Not done although stock does it: device name (URN "IC-705"), explicit NetAppStart of the DHCP server and mDNS
(the module's defaults are relied on), country code. Whether a real module starts its DHCP server without the
explicit NetAppStart is not known; the rig and QEMU models do.
A maximum other than 1 is not something the stock firmware ever sets; the CC3120 documents up to 4 stations.

## Driver design

Polled and single-threaded like the rest of the image. A caller that waits pumps the module's messages itself
(`wl_pump()`): if WI_IRQ (P2_5) is high one message is read and routed, either to the command that waits for
that response opcode or to `wl_event()`, which keeps link state, AP stations and per-socket state (connect result,
accept result, received data, close). `wlan_bg()` (one line in `bg_poll()`) does the same in the background
while the driver is on, so events and the TCP console are served during long tests; it never runs inside a driver
call (`in_drv` / `in_bg`), and a console command or test entry clears those flags (a CPU fault may leave them set).
If the supply pins are found low (fault path `periph_all_off()`), the driver marks itself off without traffic.
A response that does not come within its limit marks the module as failed (`wlan off`, `wlan on`).

Blocking model for sockets: one `sl_Recv` / `sl_Accept` is left pending in the module per socket; the answer is an
event whenever it comes. `wsock_recv(.., 0)` and `wsock_accept(.., 0)` therefore poll without traffic.
Flow control: `TxPoolCnt` of every message header; with 1 or 0 left nothing is sent, a cheap `sl_NetCfgGet`
brings a fresh count, and after 2 s the send fails with `WL_E_TXPOOL`.

Pins, RSPI1 register values and power sequence are the stock firmware's (as in `t_radio.c`): WI_PWS P2_0,
WI_NHIB P2_1, WI_NRESET P2_4, WI_IRQ P2_5 input, RSPI1 on P4_4..7 function 2, SPBR 1 (16 Mbit/s), SPCMD0 0x0700;
reset low + supply on, 5 ms, reset high, 25 ms, nHIB high. Bytes go out up to 8 at a time through SPTX and are
collected by the SPBFDR receive count (stock uses DMA instead).

## Protocol (as implemented)

Transport, SPI, short sync words:

    host -> NWP : 21 43 34 12 | opcode u16 | len u16 | descriptor + payload, zero-padded to 4
    NWP -> host : WI_IRQ high; host writes 65 87 78 56, then clocks FF and reads
                  sync BA DC CD AB | opcode u16 | len u16 | TxPoolCnt u8, DevStatus u8, 6 bytes | payload (len - 8)

The receiver searches the sync word byte by byte (at most 1024 bytes), ignores bit 7 of bytes 0, 1, 3 and a
sequence number in the low bits of byte 0 (TI: N2H_SYNC_SPI_BUGS_MASK, SEQ_NUM_EXISTS) and accepts it repeated.
Response opcode = command opcode & 0x7FFF. All values little-endian except socket port / address (network order).

| opcode | command | descriptor | response / events |
|---|---|---|---|
| 0008 | InitComplete event | | {i32 Status 11111111 STA / 33333333 AP / 55555555 P2P, ChipId, MoreData} |
| 8473 | sl_Stop | {u16 timeout ms = 100, pad} | 0473 status, then event 0073 |
| 8466 / 8433 / 8CB6 | DeviceGet / NetCfgGet / WlanGet | {u16 status, id, option, len} | same header + data. Version: id 1 opt 12, 20 bytes. MAC: NetCfg id 2. Address: NetCfg id 7 (STA, option = 1 DHCP) / 8 (AP): {ip, mask, gw, dns} |
| 8CB5 | WlanSet | header + value | status. AP (id 0): 0 SSID, 3 channel, 4 hidden, 6 security type, 7 passphrase |
| 8CB4 | WlanSetMode | {mode 0 STA / 2 AP, pad3} | status; effective after a restart |
| 8C86 | WlanPolicySet | {type 0x20 scan, pad, option 1/0, len} + u32 interval | status |
| 8C8C | WlanGetNetworkList | {index, count, pad2} | {i16 count or error, pad} + 44-byte entries {Ssid[32], Bssid[6], SsidLen, Rssi i8, SecurityInfo u16 (bits 8..10: WEP/WPA/WPA2), Channel, pad} |
| 8C80 | WlanConnect | {SecType 0 open / 2 WPA2, SsidLen, Bssid[6] = 0, PasswordLen} + ssid + key | status; events 0880 connected {SsidLen, Ssid[32], Bssid[6], pad}, 0881 disconnected {.., reason}, 1825 IPv4 acquired {ip, gw, dns} |
| 8C81 | WlanDisconnect | - | status |
| 9C20 | NetAppDnsGetHostByName | {u16 len, family 2, pad} + name | status; event 1820 {i16 status, pad, u32 ip} |
| 9401 | Socket | {domain 2, type 1 TCP / 2 UDP, protocol 0, pad} | {i16 status, sd} |
| 9402 | Close | {sd, pad3} | status; event 1010 {status, sd} (waited 0.5 s, optional) |
| 9404 / 9406 | Bind / Connect | {u16 0, sd, 0x20, port BE, u16 0, addr BE} | {status, sd}; Connect: event 1006 {status, sd} |
| 9405 | Listen | {sd, backlog, pad2} | status |
| 9403 | Accept | {sd, family 2, pad2} | status; event 1003 {i16 new sd, sd, family, port BE, pad, addr BE} |
| 940A / 940B | Recv / RecvFrom | {u16 max 1400, sd, flags} | no response; event 100A {i16 len, sd, pad} + data / 100B {.., port, pad, addr} + data; 0 = closed (TCP) |
| 940C / 940D | Send / SendTo | {u16 len, sd, flags [, port, pad, addr]} + data | none; event 100E on failure |
| 082E / 082F, 182C / 182D | AP events | | station added / removed {Mac[6]}, DHCP leased / released {ip, Mac[6]} |
| 0063, 000C | events | | dummy (TxPoolCnt only); device abort (driver marks the module failed) |

Two transport rules from TI's host driver (CC3100 driver as vendored by MicroPython v1.8, drivers/cc3100/src/driver.c and
inc/socket.h, read 2026-12-24), both broken before fw 20261224v04 and seen on the radio as `-30003` at the first socket after
a join, then no command answered until the module was given up (`-30007`):
- **Alignment tail**: the module sends whole 32-bit words. If the sync word starts `s` bytes after a word boundary
  (s = 1..3, the module was not ready at once), the host clocks `4 - s` more bytes after the payload
  (`_SlDrvRxHdrRead` returns them as `*pAlignSize`). Left behind, they come out at the next CNYS, which the module then misses.
- **Socket byte**: bits 0..3 are the socket index, bits 4..7 may be set (`BSD_SOCKET_ID_MASK 0x0F`, "Index using the
  LBS 4 bits"). The driver keeps the whole byte as the handle and sends it back in commands; its own table and the events
  are matched by `sd & 0x0F`.
The emulator model has both (`sync_noise` of 1..3 bytes now ends with the tail; `sd_hi`); tests `m_wlan/robust`, `fw-time ntp_nwp`.

Sequences:
- **start**: power-up, wait WI_IRQ (1.5 s), read until InitComplete, version, MAC.
- **stop**: sl_Stop, wait for 0073 (1 s, optional), nHIB + nRESET low, 200 ms, supply off, pins inputs.
- **restart** (role change): sl_Stop, nHIB low 50 ms, nHIB high, InitComplete.
- **scan**: scan policy on (10 s interval), GetNetworkList every 300 ms until it returns entries (an error
  status or an empty list means "still scanning") or 4 s are over, scan policy off.
- **connect**: WlanConnect, wait for 1825 (15 s). 0881 first = refused (reason shown; 15 is what the emulator
  gives for a wrong key). Time-out or Ctrl-C: WlanDisconnect, so the module stops trying. Then NetCfgGet 7.
- **AP on**: SetMode 2 if needed, WlanSet SSID / security / passphrase / hidden 0 / channel, restart, wait
  for 1825 (the AP's own address), NetCfgGet 8. **AP off**: SetMode 0, restart.
- **HTTP GET**: name lookup, TCP connect, `GET <path> HTTP/1.0` with Host / Connection: close, header up to
  1535 bytes, status must be 200, body to the file (missing directories are created) until Content-Length or,
  without one, until the server closes. The body is written to `<file>.PART` and renamed when complete, so a
  failure leaves no partial file and keeps an earlier file of that name. No TLS, no redirects, no chunked
  encoding. SHA-256 of the body is returned (for a later firmware download check).

### Persistent state in the module

The CC3120 keeps role, AP settings, profiles and policies in its own flash. This driver never adds or deletes
profiles and never changes the connection policy; `wlan connect` uses sl_WlanConnect, which is not stored.
It does write: the role (`ap on` / `ap off`, test `wlap`; `ap off` and the test put the station role back), the
AP SSID / security / passphrase / channel, the AP address, DHCP pool, station ageing, TX power and maximum
stations (the values stock writes, except a maximum changed with `wlan ap max`), and the scan policy (switched off again after a scan). The stock
firmware sets role, AP parameters and scan policy itself whenever it starts WLAN (FUN_2024f34c), so this is
expected to be harmless for a later return to ICOM's firmware, but that has not been tried.
With the stock connection policy and stored profiles, a real module may join the owner's network by itself
right after `wlan on`; the driver then simply shows that link.

### TCP console

`wlan console on [port]`: one listening socket, one client at a time. Everything written to the console queue
(`cq_put()` in out.c, one added line) is copied into a 32 KiB ring and sent by the background service; a client
that is too slow loses the newest text. Input is collected into lines (CR, LF, CR LF, CR NUL; telnet IAC
sequences are dropped; Ctrl-C is passed on) and handed to the console input as a complete line (one added
line in `bg_poll()`), so USB and network console share the command interpreter and both see all output.

A network client may run only what is on an allow-list (`allowed()` in m_wlan_app.c): `help ? list report log ver
page`, `wlan status`, `wlan ip`, and `run <test or group>` except `tx...` (transmit tests), `wl...` / `wlan` /
`m_wlan` / `radio` (they would cut or reconfigure the link the session runs on) and `subdiag` / `sdee`. Everything
else is answered `refused`, including `tx-arm`, `subflash`, `reboot`, `watch` and any command added later. One line
is handed over at a time; the next is accepted after the `=DONE` of the previous one (`busy` until then), so lines
cannot be cut and joined. Ctrl-C is always passed on.

Key: `wlan console on [port]` starts only if the profile file has `console_key=` with 8 to 64 characters; the
first line of a session must be that key (not echoed, compared over the full length), a client has 10 s to send
it, a wrong key closes the connection and nobody is accepted for the next 3 s. `wlan console on [port] open`
starts the service without a key on purpose: **then anyone on the same network can run the allowed commands.**
There is no encryption either way (the key crosses the network in clear text). The service is off until it is
switched on from USB, and stops with the link.

Known limits: a line half-typed on USB and not yet finished with Enter is joined with the next network line
(both consoles feed one line buffer in main.c). No idle time-out for a client that has given the key; it holds
the single slot until it closes. While the service talks to the module from `bg_poll()` (accept, close, a full
transmit pool, a module that stops answering) the caller is held for up to 0.5 s, in the worst case 5 s.

## Emulation

Rig tests added with the two modes: `mode` (stored mode, `wlan on` in either mode, switching both ways, restart), `ap_stock`
(every access-point setting on the wire, `wlan ap max`), `ap_client` (a station joins, lease, status, TCP console and UDP
with it, leaves).

`emu/diag/models/cc3120_net.py` (`Cc3120Net`) extends the tree's transport model with the QEMU device's commands,
events, delays (association 0.5 s, address 1.5 s, wrong key: disconnect reason 15 after 2 s, AP address 0.1 s,
station 0.3 s / lease 0.8 s) and property names (`ssid security passphrase extra_ssids ip netmask gateway dns
rssi_neg channel ap_present`, `ap_client_set()`, `ap_up`, `ap_info()`). The network is simulated: `tcp_servers`,
`udp_servers`, `hosts`, `net_connect()`, `udp_inject()`. `errors` collects what a real module would not accept
(unaligned length, second recv / accept on a socket, command before InitComplete was read, unknown opcode); every
test requires it to stay empty. Options the QEMU device does not have: `scan_eagain`, `txpool`, `sync_seq`,
`sync_noise`, `double_sync`, `close_event`, and a misbehaving module: `scan_lie`, `accept_lie`, `recv_lie`.
Everything the module, a TCP peer or the profile file delivers is length-checked (test `hostile`); SSIDs from
the air are printed with unprintable bytes as `?`.

    scripts/build_diag.sh
    scripts/dk.sh test python3 emu/diag/test_m_wlan.py      # onoff scan connect profile ap tcp udp dns http console robust hostile fwtests

### On the shared QEMU machine (expected, not run)

`/machine/cc3120` defaults: AP `QEMU-AP`, WPA2, any passphrase accepted (`passphrase=""`), 192.168.1.70/24,
gateway and DNS 192.168.1.1; `host-net` bridges sockets to the host.

| console line | expected |
|---|---|
| `wlan on` | `wlan: on, role STA, chip 00000004, fw 2.0.0.0, phy 2.2.0.7, nwp 3.17.0.4, mac 00:90:c7:70:05:01` |
| `wlan scan` | `scan: 1 networks`, row `'QEMU-AP'  ch 6  -45 dBm  WPA2` (more with `extra-ssids`) |
| `wlan connect QEMU-AP anything` | after about 1.5 s `connected to 'QEMU-AP' ..., ip 192.168.1.70 mask 255.255.255.0 gw 192.168.1.1 dns 192.168.1.1 (dhcp)`; QOM `connected` and `ip-acquired` true. With `passphrase` set and a wrong key: `FAILED ... (reason 15: wrong passphrase?)` after 2 s |
| `wlan dns <name>` | host lookup or `dns-override`; failure -161 |
| `wlan tcp 192.168.1.1 <port> hello` | the gateway address is the host's loopback: a listener on 127.0.0.1:<port> gets `hello\r\n` |
| `wlan http http://192.168.1.1:8000/f.bin /OPEN705/F.BIN` | file from a web server on the host's 127.0.0.1:8000, length + SHA-256 printed |
| `wlan console on 2323 open` | host port 127.0.0.1:(2323 + `port-offset`) accepts `nc` / telnet; banner, `diag> `, allowed commands (`ver`, `list`, `run pwrkey` ...); with `console_key=` on the card and without `open`: `key: ` first |
| `wlan ap on O705 <8+ chars> 6` | QOM `ap-up` true, `ap-info`: `role=2 up=1 ssid=O705 sec=2 ch=6 ... ip=192.168.59.1 dhcp=192.168.59.10-192.168.59.19 ... max=1`; console: `wlan: access point 'O705' up, channel 6, WPA2 (passphrase ********), ip 192.168.59.1 mask 255.255.255.0, 1 station at most`. Setting QOM `ap-client` (a MAC, e.g. `02:00:00:70:05:0a`; `/nw?path=cc3120&prop=ap-client&val=...` of live_view.py) makes the model send station-added after 0.3 s and the lease after 0.8 s: `wlan status` shows `1 stations (at most 1)` and `wlan: station 02:00:00:70:05:0a ip 192.168.59.10`; clearing it removes the station |
| `wlan mode ap` with `ap_ssid=` / `ap_pass=` on the card | `wlan: mode ap (stored in \OPEN705\WLAN.TXT)`, then the access-point line above; `wlan off`, `wlan on` -> AP again without typing |
| `wlan mode sta` with `ssid=` / `pass=` on the card | `wlan: mode sta (stored ...)`, `wlan: station role restored`, `wlan: connecting to ...`, `wlan: connected to 'QEMU-AP' ...` |
| AP mode, client set, `wlan console on 2323 open`, `wlan udp 192.168.59.10 9000 hi` | traffic to and from the first AP client is the container's 127.0.0.1 (second client: 127.0.0.2) |
| `wlan ap off`, `wlan off` | role 0 after the restart; module stopped, pins low |

If the QEMU module's flash file holds role 2 from an earlier stock run, `wlan on` reports `role AP`; `wlan ap off`
puts it back. A flash file with stored profiles and connection policy AUTO makes the module connect by itself.

## Sources and confidence

| topic | source | confidence |
|---|---|---|
| pins, RSPI1 set-up, power sequence | stock FUN_20251824, FUN_2024ee5c, FUN_2024eec8; SM p.85/87 (HW_INVENTORY) | high for values; the driver's 8-byte bursts and SPBFDR polling are new (stock: DMA) |
| sync words, header, descriptor layouts, opcodes, event layouts | QEMU `cc3120.c`, which was written against the stock firmware's own SimpleLink driver (0x2024e000.., command table 0x2033d954) and runs it; TI's published SimpleLink host-driver interface from memory | high for what QEMU exercises with stock; medium for commands stock does not use the same way (Recv with a pending-forever model, WlanConnect without profiles) |
| sync-word tolerance (bit mask, sequence number, repeat), alignment tail, socket byte mask | TI host driver (CC3100 driver.c / socket.h as vendored by MicroPython v1.8), read 2026-12-24; this driver accepts any sequence number where TI requires its own TxSeqNum | high |
| TxPoolCnt flow control, InitComplete status values, GetNetworkList "try again" | TI host driver behaviour, from memory, not re-checked against a source in this tree | medium |
| AP parameter ids and order | stock FUN_2024f34c / FUN_2024f0dc | high for ids 0, 3, 4, 6, 7; stock also sets 0x1A, 0x13 (max stations 1), TX power, its own AP address and DHCP pool, which this driver leaves at the module's values |
| HTTP, console service | own design | tested in emulation only |

## Open questions / not verified

1. Real hardware: nothing. In particular WI_IRQ as a polled level (stock uses the interrupt, GIC 445), nCS toggling
   per byte with SPCMD0 0x0700 in 8-byte bursts, and the 16 Mbit/s rate without DMA.
2. The shared QEMU machine: not run there (only the main session operates it). The harness model is a port of its
   device; differences in host-socket behaviour (bind errors, real DNS, partial sends) are untested.
3. `sl_Stop` timeout semantics (100 ms sent; stock value not looked up) and whether a real module needs more than
   50 ms hibernate for a restart.
4. Whether a real module answers a non-zero status to a second `sl_Recv` on a busy socket, and its limit on
   pending operations; the driver keeps one recv / accept per socket.
5. UDP `connect`, `select`, socket options, TLS sockets, IPv6, P2P, WEP keys, enterprise security, static station
   address, mDNS / HTTP server of the module: not implemented.
6. Disconnect reason codes: only 15 (emulator's wrong-key case) and 2 are annotated.
7. A link loss marks all sockets closed on the host side; QEMU also frees them in the module, a real module may
   not, so `wsock_close()` still sends the close (an "unknown socket" answer is accepted).
8. HTTP: HTTP/1.0 only; servers that insist on chunked encoding or redirect to https fail with a clear message.
9. Stock firmware start after this driver changed role / AP settings: expected fine (see above), not tried.
10. Test `wlap` brings the AP up for about a second with a WPA2 passphrase made from timer values and the MAC
    (no random source in the image): guessable in principle, and it stays stored in the module as the AP
    passphrase until `wlan ap on` or the stock firmware writes another one.
11. An independent review of the C files was done once and its findings fixed (bounds on module-supplied
    counts and socket numbers, console allow-list and key rules, receive time limit, download to .PART);
    the fixes were not reviewed again.

## Registration lines in existing files

- `main/diag/main.c`: `#include "m_wlan.h"`; one help line (`wlan on|off|...`); `else if (streq(line, "wlan")) wlan_cmd(arg);`
- `main/diag/plat.c`: `#include "m_wlan.h"`; in `bg_poll()`: `n = wlan_con_merge(c, n, (int)sizeof c);` and `wlan_bg();`
- `main/diag/out.c`: prototype `void wlan_con_tee(const char *s, uint32_t n);`; in `cq_put()`: `wlan_con_tee(s, n);`
- `main/diag/t_radio.c`: `#include "m_wlan.h"`; first line of `t_wlan()`: `if (wlan_active()) return t_skip(...)`
- `main/diag/tests.c`: `#include "m_wlan_rows.h"` twice (prototypes, table rows)
- `main/diag/Makefile`: none (`$(wildcard *.c)`); version not bumped.
