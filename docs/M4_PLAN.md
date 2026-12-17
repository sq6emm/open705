# M4 plan: CI-V / USB / WLAN API (night 2026-12-15/16)

Condensed from the planning agent's report. PRODUCT_FW_PLAN §7 M4 is the parent document.

## Facts

- **USB:** main/firmware/rtcore/usbcon.c includes main/diag/lib/usb0.c (polled, FS, one CDC ACM on pipes 1/2/6). No composite, no IAD, no isochronous.
  - USB audio is the separate PCM2901 codec on hub port 4; our IF-DSP already sends RX audio to it (R.usb_af=1).
  - TX USB MOD is muted (word 58 byte 2 = 0 in tx.c).
- **emu/usbmodel:** maps any endpoint to any pipe. host.py assumes EP1/EP2 and interface 0.
- **API:**
  - LEASE is h_notimpl, and rt_event() feeds only api_app.
  - SETTINGS_PUT writes the EEPROM block, so external ports must be refused it.
  - **SAFETY HOLE:** main/firmware/app/radio.c:442 sends TX_HEARTBEAT whenever rad_tx_st==2 && !rad_tx_src. The RT-core must tie the PTT lease to the port that keyed.
- **WLAN:** main/diag/m_wlan.c is self-contained.
  - Its static power_off() clashes with rt.h, so the including file must not include rt.h.
  - wlan_connect() blocks until DHCP is done.
  - m_wlan_app.c refuses the SD card while PWRS is on.
  - Emulator model: emu/diag/models/cc3120_net.py.
  - On the radio only power-up and the version read have run.
- **BT:** main/diag/m_bt.c, emulator only. SPP carries FE FE..FD = native CI-V, but needs pairing. Stretch goal.

## USB decision

- **Composite:** 2 x CDC ACM with IAD, device class EF/02/01.
  - Function 0 (interfaces 0/1) = the service console as now.
  - Function 1 (interfaces 2/3) = the data port. The first byte of each session picks the protocol: 0xFE = CI-V, 0x7E = framed API. A session ends when DTR drops.
- Change bcdDevice to 0x0200 (VID:PID 1209:0705 is shared with the bootloader).
- **Fallback:** the console command `civ on` switches function 0 to the CI-V/API engine until DTR drops.

## Step 0 (coordinator)

- main/firmware/rtcore/ext.h:
  - `struct ext_link{name, up, read, write, space}`
  - `struct ext_sess{link, proto, api_port*, lease_until, keyed, last_rx, policy}`
  - ext_open/ext_cmd/ext_event/ext_poll, civ_rx/civ_poll, usbcdc_read/write/space/connected(fn), usbcdc_rts(fn)
- Stubs, Makefile, test_all lines (fw-usb2, fw-civ, fw-ext, fw-wlan). API 0.7.
- Append-only edits to rtcore.c, o705api.h, console.c and API.md (shared with M3).

## WP-A: USB composite + CI-V engine

**Files:** main/firmware/rtcore/usbcdc.c (fork of usb0.c; main/diag and main/bootloader/core unchanged), usbcon.c, civ.c, emu/usbmodel/host.py (backward-compatible defaults), test_fw_usb2.py, test_fw_civ.py.

**USB:**
- Pipes: 1 = EP1 OUT, 2 = EP2 IN, 6 = EP3 INT (function 0); 3 = EP4 OUT, 4 = EP5 IN, 7 = EP6 INT (function 1).
- The configuration descriptor is about 141 B, sent over EP0 in several packets.
- CDC requests are routed by wIndex.

**CI-V** (address A4, any controller address, no echo, transceive off):

| Command | Function |
|---|---|
| 03/05 | read / set frequency |
| 04/06 | read / set mode |
| 1A 06 | data mode |
| 25 00 / 26 00 | selected VFO frequency / mode |
| 1C 00 | PTT |
| 15 02 | S-meter (S9 = 0120, S9+60 = 0241) |
| 15 11 / 12 / 15 | PO / SWR / Vd |
| 14 0A | RF power (RAM, clamped, default 10 %) |
| 19 00 | ID |
| 0F | split off |
| 07 00 | VFO A |
| anything else | FA |

**PTT:**
- 1C 00 01 → TX_ARM, then PTT(on, 500 ms). FB/FA after the ACK.
- Heartbeat every 150 ms only while the link is up (DTR / TCP), the lease is held, the last CI-V byte came less than 15 s ago, and PTT is wanted.
- 1C 00 00 → PTT off, then TX_ABORT after 200 ms.

## WP-B: external ports, lease, TX ownership, framed API

**Files:** main/firmware/rtcore/extport.c (own .rings section), rtcore.c (hooks), o705api.h (append), console.c (civ on, ext status), docs/API.md §14, tools/o705client.py, test_fw_ext.py.

**Rules:**
- Without a lease only HELLO, CAPS_GET, PING, SETTINGS_GET, LEASE, PTT off and TX_ABORT are accepted.
- LEASE(ctrl=1, ttl 500..10000) gives control to ONE session; a second gets EBUSY.
- The lease is lost on ttl expiry, DTR drop, USB unconfigured, VBUS gone, TCP close or WLAN loss. If that session keyed, TX_ABORT goes out.
- EDENIED from outside: SETTINGS_PUT, POWER_OFF, REBOOT_BL, SUB_UPDATE, LCD_FLIP, BACKLIGHT.
- **TX ownership:** the port whose PTT on was accepted owns TX. A HEARTBEAT or PTT on from any other port, including the app, gets ESTATE.
- **Framing:** 7E | hdr | payload | CRC-16/CCITT-FALSE LE | 7E, with 7D escapes.

## WP-C: WLAN station + TCP; BT stretch

**Files:**
- main/firmware/rtcore/wlan_inc.c: includes main/diag/m_wlan.c, non-blocking join, TCP service; no rt.h.
- wlansvc.c: join with back-off 10/30/60 s, listen on port 50705, one client; the first byte picks CI-V or API.
- wlancfg.c: **MENU > WLAN** (owner 2026-12-16, decision D1: every setting in the MENU, none in a file - WLAN.TXT and BT.TXT
  are gone). Settings-store keys (EEPROM block S, eepcfg.c), loaded after eepcfg_init and after every SETTINGS_PUT of one:
  - `wlan=0|1` (default 0: module never powered), `wlanssid` (1..32 printable), `wlanpass` (1..63 printable), `wlansec=open|wep|wpa2`
    (default wpa2), `wlanport` (default 50705), `wlanctrl=0|1` (default 0 = read only), `wlanptt=0|1` (default 0; needs wlanctrl)
  - `wlanstat` (read only, not stored): the live state for the menu's Status row ("joined QEMU-AP, IP 192.168.1.70")
  - the passphrase stays in the store (the old wipe-after-join made a WPA2 network impossible to re-join after a loss: fixed,
    a lost link now backs off and joins again). SETTINGS_GET answers `wlanpass=***`; never logged, console shows `***`.
  - a change applies at once (wlansvc_apply): off = module powered down; new SSID / password / security = join again; new port =
    listen again; new control / PTT = the session's policy.
- sd.c: no WLAN / BT file any more. test_fw_wlan.py (settings by SETTINGS_PUT; cases apply, menu, budget).

**BT stretch:** bt_inc.c including m_bt.c; console bt on/off/discoverable (RAM only); **MENU > Bluetooth** keys `bt`, `btname`
(1..16 printable), `btpin` (1..16 digits; `***` in SETTINGS_GET, never logged), `btctrl`, `btptt` (default 0 = read only), `btstat`
(read only); applied at once (on / off / 13 name / policy). test_fw_bt.py (cases apply, menu).

**Settings budget (block S payload <= 1008 bytes):** every application key at its longest + the WLAN / BT keys at their longest
(SSID 32, password 63, BT name 16, PIN 16) = **1004 bytes** (measured by fw-wlan/budget): 4 bytes spare. The WLAN keys take at
most 171 bytes, the BT keys 69. Any new key needs room first (the four `xvtr` lines at 300 GHz take 224 of it).

## Cross-team

- tx.c owner: USB MOD level (word 58 byte 2) in data modes when keyed from an external session; PTT source EXT.

## Safety

- TX only through TX_ARM / PTT / HEARTBEAT, heartbeat ≤ 1000 ms enforced in the timer IRQ.
- TX enable only on the radio, off at power-on.
- An operator key or the mic PTT always stops TX.
- No EEPROM, QSPI or charger path from outside; no SD writes.

## Radio checklist

1. Two ACM ports plus USB Audio CODEC; the console still on ACM0.
2. rigctl -m 3085 on ACM1: f / F / m / M / l STRENGTH.
3. WSJT-X receives FT8 through the PCM2901.
4. CAT PTT into the dummy load; pulling the cable un-keys within 1 s.
5. WLAN join and DHCP; TCP CI-V; stall under 1.5 s.
