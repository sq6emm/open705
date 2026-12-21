# open705 bootloader (version 0.7)

Status: **emulation + live QEMU :8099, never on a radio.** 0.3 (build 2236e436080f, image md5 f2d66d1c...) passed the
bootloader suites (`scripts/test_all.sh boot`, 15 suites incl. `boot-xipcache` and `boot-icomscan`) and on :8099 (2026-12-13):
probe `xipcheck` on 0.2, `blupdate` 0.2 -> 0.3 (3 + 1 blocks, window 0.37 s emulated), product firmware v15 started and
confirmed by 0.3, `flash xipcheck`, refusals, Restore ICOM (flash = ICOM 1.41's end state byte for byte), then back to the
owner-mirror (bootloader 0.2 + v15 + sub 2.11) by package A through ICOM's updater. Evidence: out/bl03_live/.
The first upload to a radio is done only with the owner watching.

One bootloader, one firmware-main. The earlier design with two slots / a separate service image is
gone; documents that still describe it are marked obsolete (see docs/STATUS.md).

## Flash map (binding)

| Flash | What | Written by |
|---|---|---|
| `0x000000-0x0FFFFF` | bootloader (1 MiB) | only `blupdate` and Restore ICOM (each with its own token); the first installation is done by ICOM's SD updater |
| `0x0F0000-0x0FFFFF` | state block inside the bootloader region: boot-attempt bits | the bootloader, program-only (bits 1 -> 0), never erased in normal operation |
| `0x100000-0xFFFFFF` | firmware-main (15 MiB) | `fwinstall`, `recovery`, Restore ICOM |
| `0xFF0000-0xFFFFFF` | last block of the firmware-main region, used as scratch by `flash selftest` | selftest (a firmware-main payload can never reach it: maximum payload is 9 MiB, see below) |

Inside the bootloader region (`main/bootloader/start/blhdr.h`, `tools/mkbl.py`):

| Offset | Content |
|---|---|
| `0x000000` | vectors + start code executed in place (`main/bootloader/start/start.S`) |
| `0x000400` | header `struct blhdr` (0x44 bytes): magic `OPEN705B`, format, body offset, body length, CRC-32 of the decompressed body, load address, compressed size, version text, header CRC-32 |
| `0x000444` | CRC-32 of block 0 (this word taken as `FFFFFFFF`): checked by `blupdate` before it writes, not by the start code |
| `0x000800` | the part of the start code that runs from RAM `0x20004000` (`main/bootloader/start/stage.c`, `main/bootloader/start/cpu.S`) |
| `0x004F00` | must stay `FF` (ICOM's updater looks for `SX4075 V0.10-000` here to choose its A/B path) |
| `0x010000` | body = the bootloader program in the format of an ICOM main image: `u32 csz, u32 osz`, LZSS stream |
| `0x0F0000` | state block (above) |

RAM while the bootloader runs: start code stage `0x20004000-0x20004FFF`, bootloader image
`0x20005000-0x2002CFFF` (budget 160 KiB, used about 109 KiB), bss `0x2002D000-0x200DFFFF` (incl. the
480x272 frame buffer), stacks below `0x200E0000`, uploaded code / work area from `0x20100000`.

## Boot flow

1. Start code (block 0): clocks, SPI flash in XIP, header + body CRC check, body to RAM, jump.
   A bad header / body is never started: Power LED 1 s on + N short flashes forever (1 = header, 2 = body).
2. Bootloader: card, flash check, USB console, screen "open705" + the project URL https://github.com/sq6emm/open705 + version + state of
   firmware-main, command file `\OPEN705\CMD.TXT` (if there is one).
3. Decision:
   - POWER (P8_7) held at power-on: LED solid; at 3 s LED fast (10 Hz) = **menu** when released;
     at 10 s LED 2.5 Hz = **install `\recovery.dat`** when released; a short press = normal start.
   - a command in `CMD.TXT` failed -> menu ("the last operation failed", LED code 6);
   - `CMD.TXT` holds `stay-in-the-menu` (written by the firmware's `bootmenu`; since 0.6 a command, before it failed the
     file) -> menu, without a failed operation;
   - firmware-main missing / invalid: `\recovery.dat` of type firmware-main package is installed
     automatically ONCE (the file is renamed to `recovery.done` after success); otherwise menu, LED code 4;
   - three starts of firmware-main in a row without confirmation -> menu, LED code 5;
   - else: firmware-main is started.
4. In the menu the bootloader stays until an item is chosen. If firmware-main is startable and nothing
   happens for 20 minutes (`idle <minutes> | off`) the radio restarts.

## firmware-main

### Package (`.fwm`, `tools/mkfwm.py pack|info`) = what is in flash at `0x100000`

256-byte little-endian header, then the payload:

| Offset | Field |
|---|---|
| 0 | magic `O705FWM1` |
| 8 | header version = 1 |
| 12 | flags = 0 |
| 16 | version text, 32 bytes, NUL padded |
| 48 | load address (RAM) |
| 52 | entry address (ARM, 4-byte aligned, inside the payload) |
| 56 | payload length in bytes |
| 60 | CRC-32 (zlib) of the payload |
| 64 | SHA-256 of the payload |
| 96 | zero (156 bytes) |
| 252 | CRC-32 of header bytes 0..251 |

The payload is copied to RAM and started there. It must lie inside `0x20100000-0x209FFFFF`
(so the maximum payload is 9 MiB). `fwinstall` verifies header, CRC-32 and SHA-256 of the file before
the first write, writes the payload blocks first and the block with the header LAST (a power cut
leaves "no valid firmware-main", never a half-valid one), then verifies CRC-32 + SHA-256 of the flash.

### State at the hand-over (fixed)

SVC mode, ARM state, IRQ and FIQ masked, MMU and caches off, flash in XIP mode, USB detached (pull-up
off, module clock stopped), SD interface off, touch pins released, PWRS never touched (off), watchdog
stopped, `r0 = 0`, `r1 = 0x20004000` (service block), `sp = 0x20A00000`, `lr` = an address that resets
the radio if firmware-main returns.

Display (changed in 0.7, owner decision 2026-12-20: the screen stays lit from the bootloader into
firmware-main): when the display step brought the picture up and the link to the sub-CPU is healthy,
a normal start (`fwm_boot`: power-on, menu item 1, `boot`, `boot force`) leaves it **on**: the start
screen (`starting ...`) is copied to RAM `0x20900000` (480 x 272 RGB565, `LCD_FB_MAIN`, the product
firmware's front buffer) and VDC5 layer 2 scans it; LCD_PWS, LCD_ON, the pixel pins, the panel clock
and VDC5 stay as they are; the SCIF3 link is closed without exit frames, so the sub-CPU stays in mode 2
with the backlight on. Not kept (everything off as before, `display off` state): the display step did
not run or failed, a frame to the sub-CPU broke off, or the payload's RAM range covers `0x20900000`.
firmware-main takes the running display over (`lcd_adopt()` in main/probes/common/lcd.c: VDC5 clocked,
LCD_PWS and LCD_ON driven high, pixel pins on VDC5, panel clock on, layer 2 shown at exactly its own
front buffer) instead of starting it again, and starts it as before when any of that is missing. Every
other exit (reset, uploaded code `go`, `display off`) still switches the display off first. Rescue path:
a firmware-main that never confirms ends in a reset; the reset clears the chip (pins, VDC5), only the
sub-CPU keeps mode 2 and its backlight, and the bootloader's display step starts from there as it
always did (`disp_off("restart")`, then the full start).

### Confirmation contract (exact)

- Before every start the bootloader programs one bit in the state block ("attempt started").
- Service block at RAM `0x20004000`: `"O705BLSV"`, `u32 version = 1`, `u32 attempt` (index of this
  start; `0xFFFFFFFF` = not counted), `u32 streak` (unconfirmed starts in a row before this one),
  `u32 confirm` = address of the confirm function (`0x20004100`), `u32 bl_version` (`0x300` = 0.3; 0.2 wrote `0x200`),
  32 bytes text, CRC-32 of all bytes before it.
- firmware-main confirms a good start by calling `int confirm(void)` at the address in the block
  (ARM code, AAPCS, may be called in SVC mode with any interrupt mask; it masks interrupts itself,
  switches the SPI flash to manual mode, programs one bit, returns to XIP, restores the mask).
  Return: `0` = confirmed now, `1` = was already confirmed, `-1` = no service block, `-2` = this
  start is not counted, `-3` = flash not ready / write protected, `-4` = the bit did not verify.
- The RAM page `0x20004000-0x20004FFF` must be left intact until `confirm` has returned, and nothing
  else may access the SPI flash controller during the call.
- A start that is not confirmed counts as failed. After `FWM_MAX_UNCONFIRMED = 3` failed starts in a
  row the bootloader does not start firmware-main any more and shows the menu (LED code 5).
  `boot force` / menu item 1 start it anyway. Installing a new firmware-main clears the count.

## Menu

Six items; each one is one command, run by the same function whether it comes from the touch screen,
the POWER key, the USB console or `CMD.TXT`. Every selection is logged (`menu: ...`, `action: ...`).

| # | Item | Command | Meaning |
|---|---|---|---|
| 1 | Start firmware | `boot force` | start firmware-main (also after 3 unconfirmed starts) |
| 2 | Install open705 | `recovery` | install `\recovery.dat` when it is an open705 firmware-main package (the bootloader stays) |
| 3 | Restore ICOM | `restoreicom /recovery.dat YES-RESTORE-ICOM` | put ICOM's firmware back; asks for a confirmation first |
| 4 | Check recovery | `recovery dryrun` | verify `\recovery.dat` completely, write nothing |
| 5 | Info | `info` | status page |
| 6 | Reboot | `reboot` | restart the radio |

Items 2, 3 and 4 all work on `\recovery.dat` on the card: item 2 installs it when it is an open705 firmware-main
package, item 3 when it is an original ICOM file (this removes open705). The status line under the header shows which of the two the
file is. The card may be changed while the menu is shown: it is unmounted when pulled and mounted again about
0.3 s after it is pushed in.

- **Touch:** large buttons (2 columns x 3 rows). A touch counts when three samples 10 ms apart lie
  within 12 pixels, once per touch. The confirm dialog has YES and NO; NO lies where the button that
  opened the dialog is, and the touch that opened it cannot answer it. The touch controller is read
  with the stock default calibration (the per-radio values in the EEPROM are not read).
- **POWER key** (works with a dark screen): short press (< 0.8 s) = next item, the LED then flashes the
  item number; hold 1.5 s = select; hold 6 s = restart. In the confirm dialog: hold 1.5 s = YES,
  short press = NO, 20 s without an answer = NO.
- **Console / CMD.TXT:** `menu` (list), `menu <n>`, `menu next`, `menu select`, `menu yes`, `menu no`.

## Console commands (USB console and `\OPEN705\CMD.TXT`)

| Command | Meaning |
|---|---|
| `info` | bootloader, firmware-main, boot attempts, flash, card, USB |
| `log` | print the log (also in `\OPEN705\LOG.TXT`) |
| `menu ...` | the menu from the console (above) |
| `boot [force]` | start firmware-main now |
| `fwinfo [verify]` | installed firmware-main: header, CRC-32, with `verify` SHA-256; boot attempts |
| `fwinstall <file.fwm> [dryrun]` | verify the package, then write firmware-main |
| `recovery [dryrun \| YES-RESTORE-ICOM]` | install `\recovery.dat`; an ICOM file needs the token |
| `restoreicom <icom.dat> dryrun \| YES-RESTORE-ICOM` | put ICOM's firmware back (replaces bootloader + firmware-main) |
| `blupdate <image.bin> [YES-BLUPDATE-<8 hex>]` | replace the bootloader; without the token: verify the file and print the token |
| `reboot` / `reset` | restart the radio |
| `flash id \| regions \| selftest \| xipcheck YES-SCRATCH \| sha256 .. \| read .. \| erase main YES-MAIN-ERASE` | flash information, self-test on the scratch block, the XIP-after-write experiment on the scratch block (0.3, below), erase firmware-main |
| `dump bootloader\|main\|scratch\|all <file>` | flash -> file on the card |
| `sd ls \| del \| sha256 \| get \| put` | files on the card (file transfer over the console: `tools/svcfile.py`) |
| `idle <minutes> \| off` | idle restart in the menu |
| `display \| display off \| display on [level]` | screen |
| `token`, `nonce <id>` | session token for raw writes of the monitor; run a `CMD.TXT` only once |
| `stay-in-the-menu` | in `CMD.TXT` (since 0.6): stay in the menu after the file, also over a `boot` in it (the firmware's `bootmenu`) |
| `ver`, `help` and the memory / GDB commands of the monitor | unchanged (docs/INTEGRATION.md); since 0.3 `ver` prints a second line `build id <64 hex digits>` (the full source hash; the 12-digit id is its prefix) |

## Power LED

| Pattern | Meaning |
|---|---|
| N short flashes every 2 s | status code: 1 = ok, log on the card; 2 = ok, no card log; 3 = flash id not recognised (no flash writes); 4 = firmware-main missing / invalid; 5 = three unconfirmed starts; 6 = the last operation failed |
| solid while POWER is held at power-on | key seen (first 3 s) |
| 10 Hz | POWER held 3 s: the menu will open |
| 2.5 Hz | POWER held 10 s: `\recovery.dat` will be installed |
| 0.9 s on / 0.1 s off | waiting for a confirmation (ICOM file: press POWER again within 5 s; menu dialog) |
| N flashes (0.2 s) + 1.5 s pause | menu: item N is selected |
| 5 Hz | a flash / card operation is running - keep the power on |
| 1 s on + 1 or 2 short, forever | start code: header (1) or body (2) of the bootloader damaged |

## `\recovery.dat`

A file `recovery.dat` in the card's root, typed by its content: (a) a firmware-main package, (b) an
ICOM firmware file. It is never flashed on a normal start. It is flashed
- when POWER is held 10 s at power-on (LED 2.5 Hz), or by the menu / console, or
- automatically, once, when firmware-main is missing / invalid and the file is of type (a).

Type (b) always needs a second confirmation: after the 10 s hold release POWER and press it again
within 5 s (LED 0.9 s on / 0.1 s off), or confirm in the menu, or give `YES-RESTORE-ICOM`.
After a successful installation the file is renamed to `recovery.done`.

## Restore ICOM

`restoreicom <file> dryrun` and `recovery dryrun` verify everything and write nothing. The real run:
the whole file is verified first (container MD5, structure, ICOM boot stage tag, model key), then each
64-KiB block is written only if it differs and verified; the end state is byte for byte what ICOM's
own updater leaves (compared over all 16 MiB in `emu/test_restore.py restore`). The code runs from RAM.

**Order - a deliberate deviation from the owner's wording "block 0 last":**
`0x100000-0x5FFFFF`, `0x600000..` (second copy), `0xC00000..` (fonts), marker block, then block 0,
then `0x010000-0x0FFFFF`, then the marker is cleared. Reason: after block 0 holds ICOM's boot stage,
that stage can already start ICOM's firmware from the copy written before, so the only window in
which a power cut leaves nothing startable is the write of block 0 itself (14 of 16,784 flash
commands in the emulated run; before it our bootloader still starts and the restore can be repeated,
after it ICOM's firmware starts). Writing block 0 last would leave ICOM's region `0x010000-0x0FFFFF`
over our still-present start code for the whole time of 15 block writes. If the owner prefers the
literal order, it is a change of the step list in `main/bootloader/core/icom.c`.

## `blupdate`

`blupdate <file>` checks a 1 MiB bootloader image (`out/open705_bootloader.bin`): size, vectors,
header, block-0 CRC, body decompressed and its CRC, state block empty, model key - and prints the token
`YES-BLUPDATE-<CRC-32 of the file>`. `blupdate <file> <token>` writes `0x010000-0x0FFFFF` first,
block 0 last, compares the region and restarts.

**There is one copy of the bootloader, so this command has a real brick window.** From the first
body block that changes until block 0 is completely written, a power cut leaves a radio that does not
start (the old start code refuses the new body, or block 0 is incomplete) and needs an external flash
programmer. In the emulated run that window is every one of the 300 flash commands of the update
(two body blocks + block 0). Ordinary firmware-main updates never touch the bootloader region.

## Interlocks

- Nothing below `0x100000` is erased or programmed except by `blupdate` and Restore ICOM after their
  token (and the program-only attempt bits in the state block). `fwinstall`, `recovery` with a
  firmware-main package, `flash erase main` and the self-test cannot address it (checked in
  `main/bootloader/core/flash.c` at the lowest level and by the emulator's flash model in every test).
- Flash id must be `9D6018` and the status register must show no block protection and QE set, else no write.
- Before the first write of a session the flash self-test runs on the scratch block `0xFF0000`.

## What the start code does

1. In place: the five register writes of ICOM's reset handler, SCTLR, VBAR, SP, copy the RAM part, jump.
2. From RAM: MMU + caches on, DSFR / IOKEEP, POWER-key check after a wake, port 9 -> SPIBSC0, SPIBSC
   to manual mode, flash QE check, SPIBSC to quad XIP - the same register accesses as ICOM's loader
   (since 0.3 by our own code: see "Bootloader 0.3" below).
3. Ours (memory only): header check -> LZSS `0x18010008` -> `0x20005000` (bounded by csz and osz) ->
   CRC-32 of the RAM copy against the header.
4. Bad header / body: never jumps. Power LED P10_3: 1 s on, then N short flashes (N = 1 header,
   2 body), forever.
5. Good: VBAR = `0x20005000`, D-cache cleaned, MMU/caches/branch prediction off, jump with
   `r0 = 0x4F373035`, `r1 = 0x18000400` (ICOM passes `r0 = 0x20005000`; that is the only difference).

## Bootloader 0.7: what changed against 0.6 (2026-12-19: USB console missing after `bootmenu`)

Only the start of the USB console (`main/bootloader/core/usb/usb0.c`, `usb_known_state()` before `con_init()`'s stock sequence).
Twice on 2026-12-19 the PC did not see the bootloader's console after the firmware's `bootmenu` (a watchdog reset with the
device attached) until the cable was replugged. 0.7 no longer relies on the state the previous stage left:

- module clock on, every USB event off, EP0 and every pipe NAK, status cleared, D+ pull-up off, controller off (USBE, UPLLE,
  SUSPM) - whatever firmware-main, a debugger or our own reset left in the registers;
- still attached at entry (DPRPU set with USB3R3V driven on): D+ off for 400 ms with the hub powered (the hub reports the
  disconnect, the PC drops the old device);
- then UPWS (P7_13) driven low: USB3R3V off until 300 ms after the start of the bootloader (the rail has been off since the
  reset), at least 10 ms, the full 300 ms when the rail was on at entry. The hub and the codec start from a power-on reset; the
  PC sees a new hub and then a new device.

Cost: a normal start reaches the console ~0.1 s later (the console step comes ~0.2 s after the start). The log has one new line,
`usb: entry state SYSCFG0 .. SUSPMODE .. INTENB0 .. STBCR7 .., USB3R3V on|off -> D+ pull-up off N ms, USB3R3V off N ms`.
The firmware side of the same fix (fw 20261219v16, `rtcore/usbcdc.c con_detach()`, called by every `plat_reset`) detaches before
the reset by itself, so the bootloader 0.6 on the radios is enough for `bootmenu` / `reboot`; 0.7 also covers the resets that
do not pass `plat_reset` (the hang detector's watchdog, a debugger, the bootloader's own resets). Tests: `emu/usbmodel/test_usbmon.py
dirty` (entry with firmware-main's controller state: D+ off with the hub powered >= 350 ms, rail off >= 250 ms, new enumeration;
clean entry: rail off until >= 250 ms after the start).

### 0.7 also: the start screen shared with the firmware (owner request 2026-12-20)

Only the screen. The boot screen and the product firmware's splash (fw 20261220v77 on) are one picture: the same logo
(`open705`, Nunito wght 800, 48 px, baseline 96), the same link under it (`https://github.com/sq6emm/open705`, 14 px, baseline
124, secondary colour) and the accent rule (40 x 3 px, y 142), at the same pixels, from power-on until the firmware's receiver
runs. Only the info area below (rows 150..271) says what each stage is doing:

| | bootloader | firmware |
|---|---|---|
| baseline 186, 19 px | `firmware <.fwm version text>` (alarm colour: missing / invalid / did not start 3 times) | `firmware fw <version> <source id>` (the same text as the bootloader's line) |
| baseline 214, 14 px, accent | `starting ...`, `opening the menu`, ... | `SD card ...`, `confirming the start ...`, `receiver starting ...`, ... |
| baseline 258, 14 px, dim | `bootloader 0.7` left, `hold POWER: 3 s menu, 10 s recovery` right | - |

- **One asset, one spec**: `tools/splashgen.py` is the layout spec (positions, palette, fonts) and renders the logo and the link
  once into `main/common/splash_art.h` (generated, committed: 4-bit alpha bitmaps with their colour tables already mixed against
  the background). `main/common/splash.h` `splash_draw_region(fb)` writes every pixel of rows 0..149 from it and nothing else;
  `disp_boot_screen()` (disp.c) and `app_splash()` (main/firmware/app/home.c) draw that region only through this function, so
  the two cannot drift. disp.c checks at compile time that its palette and LCD size are the shared ones.
- **Same LCD on both sides**: 480 x 272 RGB565, rows top-down, no rotation - the VDC5 layer of `main/probes/common/lcd_seq.h`
  that both builds program (the firmware's front buffer 0x20900000, the bootloader's `disp_fb`). The firmware splash uses the
  shared palette, not the theme (`ui_pal`).
- **Fonts**: the bootloader's 48 px title font is gone (the logo is a bitmap now); `big` is wght 700 instead of 750, so both
  bootloader fonts are exactly the firmware's `F_LABEL` / `F_BIG` (`emu/splash/test_splash.py fonts` compares every ASCII
  glyph) and the info lines look the same in both stages. Image 141,596 bytes (0.7 USB: 138,740), inside the budget with the
  16 KiB reserve.
- **No dark gap** (owner decision 2026-12-20): the hand-over leaves the picture lit and firmware-main takes the display over
  (see "State at the hand-over" above). The firmware still holds its splash until the receiver runs (or 20 s); startup stays
  unmuted. The backlight goes from the bootloader's level 40 to the firmware's 60 without going through 0.
- **Hand-over test**: `emu/splash/test_handover.py` (suite `fw-splash`, test `handover`) runs the real boot chain with this
  firmware-main up to the jump, carries what survives a jump on the radio (the LCD ports' GPIO registers, the VDC5 registers,
  STBCR9, the sub-CPU's state, the front buffer RAM) into the firmware rig and runs the firmware to main loop + 1 s. Every frame
  period on both sides: panel visible, backlight not 0, rows 0..149 = splash_art.h; no backlight-0 / standby frame; the firmware
  logs "taken over from the bootloader". Then the rescue path: a fresh chip with the sub-CPU as the firmware left it - the
  bootloader starts its display as always and hands over lit again. PNGs `out/splash/handover_bl.png`, `handover_fw.png`.
- **Tests**: `emu/uimodel/test_display.py splash` (the boot screen in the real boot chain: region = splash_art.h, whole screen =
  golden `emu/splash/golden/bl_splash.png` = host render), `emu/fw/test_fw_boot.py splash` (the firmware splash at main loop +
  0.5 s: region = splash_art.h, whole screen = golden `emu/splash/golden/fw_splash.png` except the firmware line), and
  `emu/splash/test_splash.py` (suite `fw-splash`: runs both, requires rows 0..149 of the two screenshots to be pixel-identical,
  writes `out/splash/compare.png`). `GOLDEN_UPDATE=1` writes the goldens anew.

## Bootloader 0.5: what changed against 0.4 (owner request 2026-12-18: nicer fonts, less information)

Only the screen. Every function stays as it was: the six menu items and their commands, the POWER-key gestures
(3 s / 10 s at power-on, short / 1.5 s / 6 s in the menu), the confirm dialog of Restore ICOM, the recovery paths,
the USB console, LED codes, flash map, `.fwm` format, service block and `confirm()` (only the `bl_version` word says
`0x500`). Version texts `bootloader 0.5` (svc.h, `BL_VERSION_WORD`, scripts/build.sh `BLVER`); `release.conf` and
`prebuilt/` are unchanged (releasing 0.5 is a separate decision).

- **Type and colour**: the 5x7 pixel font is replaced by Nunito (the product firmware's typeface, SIL OFL 1.1),
  anti-aliased 4-bit glyphs in three sizes: 48 px (only the letters of "open705"), 19 px and 14 px. The glyphs are
  made by `tools/fontgen_bl.py` (tools/fontgen.py, the o705-fonttool container) and committed as
  `main/bootloader/core/bl_fonts.h`, so the bootloader build has no font step and the build id covers them. Palette of
  docs/ui_proposal/README.md: background `#0B0F14`, tiles `#18212C`, text `#E8EEF4`, secondary `#93A1B2`, one accent
  `#FFB224` (selection, progress), alarm `#FF5A4F` (faults, Restore ICOM). Image 137,756 bytes (0.4: 119,868), inside
  the 160 KiB budget with the 16 KiB reserve that `boot-display budget` asks for.
- **Boot screen**: `open705` (48 px), the project URL (14 px), a short accent rule, the firmware-main line
  (`firmware <version>`; alarm colour when it is missing / invalid / did not start 3 times), the progress line
  (`starting ...`, `opening the menu`, `installing recovery.dat ...`, ...), and a footer: `bootloader 0.5` on the left,
  `hold POWER: 3 s menu, 10 s recovery` on the right. The build id is gone from the screen (console `ver`, menu Info).
- **Menu**: header `open705` + `bootloader 0.5`, one status line (`firmware <version>` and `recovery.dat: open705
  package | ICOM firmware | unknown file | none`, or `The last operation failed - see 5 Info.`), six rounded buttons
  (2 x 3, 228 x 50 px, the number in grey; the selected one has an accent frame and accent text), one hint line
  `tap a button, or POWER: press = next, hold = select`. Removed from the screen: the line explaining items 2-4 and
  the 6 s restart in the hint (both still work and are documented above).
- **Confirm dialog**: `Restore ICOM firmware?` in the alarm colour, three lines of explanation, NO (selected, where
  the opening button was) and YES (alarm fill) at the same places as before.
- **Info / result page**: unchanged content (the console output of the item, fixed-width 5x7 font = the details page),
  new colours; hint `tap = back to the menu, POWER = next item`.
- Tests: `emu/uimodel/test_display.py` renders the boot screen, the menu (header, buttons, hint, status line), the
  dialog and the result hint on the host from the same bl_fonts.h with the same arithmetic and compares every pixel.
  Screenshots before / after: `out/bl05/before/`, `out/bl05/after/` (build output, not in git).

## Bootloader 0.4: what changed against 0.3 (owner decision 2026-12-17)

Only texts. The boot screen's title line is now `open705` (scale 3, y 28) with the project URL
`https://github.com/sq6emm/open705` under it (scale 2, y 60; 33 characters do not fit the 480 px screen at scale 3);
the author line is gone. The project name is written in lowercase everywhere (menu item `2 Install open705`, the
confirmation dialog, the hint line, the log's start line `==== open705 bootloader 0.4 build ... ====`). Version word
`0x400`. Shipped from release v0.2 on (owner decision 2026-12-17; pinned as
`prebuilt/bootloader/OPEN705_BOOTLOADER_0.4_a08131a6ce15.bin`, `release.conf` `BL_IMAGE`). A radio on 0.3 moves to
0.4 by `blupdate` and then package B, or by the `_UPD_WITH_BL04` package with the token. Note: the installer refuses to put an OLDER
bootloader on a radio, so a radio running 0.4 takes only packages that bundle 0.4 or later.

## Bootloader 0.3: what changed against 0.2 (owner decision 2026-12-13: no ICOM code at all)

Everything else is bit-for-bit the 0.2 contract: flash map, `.fwm` format, service block layout and
`confirm()` (main/bootloader/core/blsvc.c unchanged; only the `bl_version` word says `0x300`), menu, `recovery.dat`,
Restore ICOM, `blupdate` (0.2 accepts a 0.3 image and the other way round), image format
(`tools/mkbl.py`), vectors. The installer of a release that bundles 0.2 refuses to run on a 0.3 radio
("package bootloader is OLDER", main/installer/main.c) - release packages must bundle 0.3 from now on.

### Start code: own code only

| 0.2 | 0.3 |
|---|---|
| `cache_setway` = ICOM's routine (the ARM reference loop, byte-identical, 172 bytes) | `dcache_all()` in `main/bootloader/start/stage.c`, own C written from the ARM ARM description (CLIDR / CSSELR / CCSIDR fields, set/way operand format, B4.2.1); same order of the set/way operations (sets high->low, ways high->low), so the CP15 trace is unchanged |
| `pwrk_poll` = ICOM's compiled loop (counter on the stack, 56 bytes) "so that the time is the same" | `pwrk_still_down()`: own loop, counter in a register, explicit bound = at most `0x4E000` pin reads (the sample count is RE data), the first high sample ends it. On the radio the GPIO read dominates each sample, so the window is close to the stock one; the trace (number and order of reads) is identical |
| CP15 helpers as separate functions in ICOM's order (60 bytes identical) | inline functions (`main/bootloader/start/cp15.h`), placed by the compiler |
| reset handler: ICOM's instruction pattern | a table `{register, value, width}` walked by one loop, one SCTLR mask, one shared exception park |
| port 9 / SPIBSC sequences as statements, literal pools in ICOM's order | the register sequences are tables of `{register, op, keep, set}` (RE data: what is written) run by one interpreter `run_ops()` (ours: how) |

`emu/test_bootloader.py bl_reg_trace` still requires the peripheral reads/writes and the CP15 writes of
our start code to equal ICOM's stage in the same emulator (4 scenarios).

**Scan** (`tools/icom_scan.py`, report `out/icom_scan_bl03.json`): every 16-byte window, at every byte
offset, of the start code (block 0) and of the DECOMPRESSED body, against every ICOM image in inputs/
(bootstrap_stock.bin, dump1.bin whole + both LZSS-decoded main images, 705E140.dat decoded main domain +
LZSS-decoded main image + sub-CPU parts + both component groups). Start code: nothing but the ARM vector
idiom. Body: only allowed classes - vectors, the ICOM ID block at +0x40 (format data), public tables
(MD5 sine table, MD5 initial state), ChaN FatFs code, ASCII text, compiler idioms (runs made only of
push/pop, mov #imm, bx lr, b, cmp #imm, ...). Why 16 bytes with classes and not a bigger plain
threshold: both images are GCC output for ARM, and code that never saw ICOM's (the product firmware,
the diagnostics image: `--control`) already shows dozens of 16..48-byte coincidences of that kind; a
plain threshold quiet on them would have to be about 50 bytes and would have missed 0.2's 56-byte
`pwrk_poll` loop in parts. Positive control: the same scan of 0.2 (`out/icom_scan_bl02.json`) finds
exactly the reviewed items (cache_setway 172, CP15 helpers 40 + 72, pwrk_poll 21 + 59, reset handler
47 + 25, two literal pools 16 + 20) and nothing else.

### XIP view after a flash write

0.2's `blupdate` failed on the radio 10 times in a row at block 0x010000 with "verify (XIP) mismatch"
although the manual-mode read-back passed (docs/STATUS.md; docs/REVIEW_RELEASE_FABLE.md B5). Between the
CPU and the flash there are two caches: the SPIBSC read cache (DRCR.RBE on, DRCR.RCF = 1 flushes it) and
the CPU's L1 D-cache (off in the bootloader: MMU + D-cache off, so XIP data reads are not cacheable; the
L2 controller is never enabled). Hypothesis: `enter_manual()` reads XIP 0x18010000 as its dummy read with
DRCR = 0 and that read-cache entry survives the RCF flush of `leave_manual()`.

Fix (`main/bootloader/core/flash.c fl_xip_refresh`, used before every XIP look at flash that manual mode has just
changed: block compare, header erase check, state word): RCF flush, then 64 KiB of ANOTHER block
(8 MiB away) streamed through XIP - this replaces every entry of a read cache of up to 64 KiB whatever its
flush behaviour - RCF again, then the CPU's D-cache lines of the range if the D-cache is on. If the XIP
view still differs it is refreshed once more and the result logged (`flash: 0x...: XIP view ...`), so a
stale view is reported as such; the manual-mode read-back (03) stays the primary check. Cost: a few ms per
block.

**`flash xipcheck YES-SCRATCH`** (main/bootloader/core/xipchk.c; 0.3) and the **probe `xipcheck`** (the same code for a
radio still on 0.2: `main/probes/xipcheck`, built against the kept 0.2 build `build/stale_bl02_70f2a8882957`)
prove or kill the hypothesis on the scratch block 0xFF0000 only (unused: flash map above, all FF in the
factory dump inputs/dump1.bin, ICOM's "user opening picture" area that Restore ICOM erases; a firmware-main
payload ends at 0xA00100 at most). Four writes, then the original content back:
round 1 = 0.2's order with the dummy read at the block's own start (= the situation of 0x010000): look at
the first 32 bytes only, again after one more RCF, then the whole block, then the first 32 bytes again;
round 2 = the same + the 0.3 refresh; round 3 = 0.2's order with 0.2's dummy address (its selftest passed
on the radio); round 4 = the 0.3 order. Verdict line: `CONFIRMED` / `NOT REPRODUCED` / `OTHER` + two
summary lines with every count. Writes go through the running bootloader's own `ll_erase` /
`ll_program` and its write window (nothing outside 0xFF0000 can be addressed); flash id / status are
checked first.

Emulator: the flash model has no read cache, so `svcemu.Machine.enable_xip_sticky()` adds the
hypothesis as a model (the dummy-read line ignores RCF and keeps its old bytes until 32 other lines are
read). `emu/test_xipcache.py`: with the model, 0.2 updating itself fails exactly as the radio did (10 x
block 0x010000, block 1 new, block 0 old), 0.3 updates itself cleanly, `flash xipcheck` and the 0.2 probe
say CONFIRMED; without the model they say NOT REPRODUCED; 0.2 -> `blupdate` -> 0.3 -> firmware-main
starts and confirms.

(The sections from here on describe the start code and the first installation in detail.)

## Register writes, in order (source: `inputs/bootstrap_stock.bin`, disassembled)

In place (stock reset handler `0x1800008C`):

| # | Stock addr | Register | Access |
|---|---|---|---|
| 1 | `0x1800008C` | `0x3FFFFF80` | 32-bit write 1, read back |
| 2 | `0x1800009C` | FRQCR `0xFCFE0010` | 16-bit write `0x7035`, 32-bit read back |
| 3 | `0x180000AC` | FRQCR2 `0xFCFE0014` | 16-bit write `0x0001`, read back |
| 4 | `0x180000BC` | SYSCR3 `0xFCFE0408` | 8-bit write `0x0F`, read back |
| 5 | `0x180000CC` | `0xFCFF1800` | 8-bit write `0x02`, read back |
| 6 | `0x180000DC` | SCTLR | clear V, I, C, M, Z |
| 7 | `0x1800003C` | VBAR | `0x18000000` |
| 8 | `0x18000100` | SP | `0x2084B000` |
| 9 | `0x1800004C` | - | copy loader to `0x20004000` (stock 0x9BC bytes from flash `0x4000`; ours from `0x800`) |

From RAM (stock loader, entry `0x20004840`):

| # | Stock addr | What |
|---|---|---|
| 10 | `0x20004738` | L1 table at `0x20000000`: all fault; `0x180..0x1BF` = `0x8DC06`; `0x200..0x209` = `0x85C06`; `0x3FE` = `0xC12`; `0xFCF..0xFFF` = `0xC12`; TTBR0 = `0x20000009`; DACR = 1 |
| 11 | `0x200046EC..` | TLBIALL; ICIALLU; D-cache invalidate by set/way; BPIALL |
| 12 | `0x200046D0` | SCTLR: clear bits 28 and 1, set bit 29 and M; then set I + C; then set Z |
| 13 | `0x20004848` | DSFR `0xFCFF1808` bit 15 -> byte at `0x20004F20`; if set: clear bit 15, read back |
| 14 | `0x20004888` | if DSFR bit 10: PIBC8 `0xFCFE7020` \|= 0x80; poll PPR8 `0xFCFE3220` bit 7 up to `0x4E000` times; if low all the time: P10 `0xFCFE3028` \|= 8, PM10 `0xFCFE3328` &= ~8 |
| 15 | `0x20004914` | wait CMNSR `0x3FEFA048` bit 0 |
| 16 | `0x200040AC` | port 9 bits 2..7: PIBC9 clear, PBDC9 clear, PM9 set, PMC9 clear, PIPC9 clear, PBDC9 = F0, PFC9 set, PFCE9 clear, PFCAE9 clear, PIPC9 set, PMC9 set |
| 17 | `0x20004168` | CMNCR = (CMNCR & `0xFE000C87`) \| `0x017F7320`; SSLDR &= `0xFFF8F8F8`; SPBCR = (.. & ~`0xFF03`) \| `0x200`; `[+0x50]` = `0xA508`; `[+0x68]` = `0xA5000000` |
| 18 | `0x200041CC` | DRCR \|= `0x01000000`; DRCR \|= `0x200`; read DRCR; DRCR = 0; read `0x18010000` until CMNSR.0; DREAR = 1; CMNCR = `0x81FFF320`; SPBCR as above |
| 19 | `0x200042A4` | flash RDSR (05); only if QE (bit 6) is clear: WREN (06), wait WEL, WRSR (01) `0x40`, wait WIP |
| 20 | `0x20004428` | CMNCR &= `0x7F7F7FFC`; DRCR \|= `0x200`; SPBCR = .. \| `0x100`; DRCR = (.. & `0xFFF0FEFE`) \| `0x000F0101`; DRCMR = .. \| `0x00EB0000`; DRENR = (.. & `0x0CCC200F`) \| `0x0202C700`; DREAR &= ~`0x00FF0007`; DRDMCR = (.. & ~`0x30007`) \| `0x20005`; DRDRENR &= ~`0x111` |
| 21 | `0x20004944` | stock: slot A/B by marker + LZSS. **Ours: header, LZSS of the one body, CRC-32** (no peripheral access) |
| 22 | `0x20004948` | VBAR = `0x20005000` |
| 23 | `0x2000494C` | D-cache clean by set/way |
| 24 | `0x20004950` | SCTLR: clear I, C, M, Z; DSB; ISB |
| 25 | `0x20004970` | SP back to `0x2084B000`, jump `0x20005000` |

`emu/test_bootloader.py` `bl_reg_trace` runs ICOM's stage and ours in the same emulator and requires
the sequences of all peripheral reads/writes and all CP15 writes to be identical (four scenarios:
cold start, wake by POWER with the key held / released, flash without QE).

Not in ICOM's stage and therefore not in ours: bus state controller, any port other than 8.7 / 9.2-7
/ 10.3, watchdog, standby control registers, L2 cache enable.

## Installation by ICOM's SD updater: release package A

Since 2026-12-13 the first installation is **package A** of a release (`out/release/<ver>/OPEN705_<ver>.dat`,
`tools/build_release.sh`, docs/RELEASE_PACKAGES.md): an ICOM update container built from scratch whose body is
[this bootloader's 1 MiB region][the open705 installer as a firmware-main package]. ICOM's updater takes the
untagged path (no tag at 0x4F00; decompile `705/notes_qemu/fwmap/decomp/part_006.c:5759`, model
`tools/install_regions.py model_untagged()`): erase block `0xBF0000`, flash `0x000000-0x0FFFFF` <- the bootloader,
flash `0x100000..` <- the installer, MD5 compared; the sub-CPU group and both component groups are empty. The
bootloader then starts the installer like any firmware-main; it puts in the open sub-CPU firmware and the product
firmware-main and restarts. Run through ICOM 1.41's real updater on :8099 (docs/RELEASE_PACKAGES.md "Tests");
never on a radio.

**Since release v0.5: two steps** (docs/RELEASE_PACKAGES.md "Two-step install"). The full installer no longer fits ICOM's
range 2 (0x110000 bytes), so package A carries the bootloader and a small **step-1 installer**; the full installer
(package B) comes from the card. The bootloader itself is unchanged (0.7 cacc77cd0dfa): step 2 uses its existing rule
"firmware-main missing -> install `\recovery.dat` automatically, once" (Boot flow, step 3).

The user's steps, exactly:
1. Copy the CONTENT of the release folder `sdcard/` (Japanese radio: `sdcard_JA/`) to the card (FAT32). That puts two
   files there: `recovery.dat` in the card root (= `OPEN705_<ver>_UPD.dat`, package B) and
   `IC-705/OPEN705_<ver>_EU.dat` (J: `IC-705/OPEN705_<ver>_JA.dat`, package A).
2. On the radio (stock ICOM 1.40 / 1.41): MENU > SET > SD Card > Firmware Update, two warning pages YES, backup as you
   like, choose `OPEN705_<ver>_EU` (J: `_JA`) in the file list, HOLD YES.
3. Wait (about 2 minutes, LED blinking fast = do not switch off). The screen shows, in order: ICOM's "Updating MAIN CPU
   firmware"; our boot screen; the step-1 installer ("1 checking the package", "2 checking the radio", "3 looking for
   package B", "found: release <ver>", "STEP 1 DONE - restarting"); our boot screen ("installing recovery.dat ...");
   the full installer (steps 1-7); open705.

If `recovery.dat` is missing or unusable, the step-1 installer writes nothing and the radio stops in this bootloader
menu ("The last operation failed"; the reason is only in `\OPEN705\INSTALL.TXT`, not on the screen). Copy `OPEN705_<ver>_UPD.dat` to the card root as
`recovery.dat`, then choose **2 Install open705** and, after its result page, **1 Start firmware** - or switch the radio off and on, which starts the step-1 installer
again. The step-1 installer also accepts the release file under its own name (`OPEN705_<ver>_UPD.dat`, J:
`OPEN705_<ver>_JA_UPD.dat`) in the card root or in `IC-705`, and renames it to `recovery.dat` itself.

**Obsolete:** `out/open705_install.dat` (`tools/mkbl.py`): the official `705E140.dat` with block 0 and the main
image replaced and everything from body `0x262000` on left as ICOM's bytes (aux table, graphics, fonts at
`0xC00000`, sub-CPU and component groups). It carries ICOM's data bodies and left no firmware-main; do not use it.
`tools/mkbl.py` still writes it as a by-product of `scripts/build.sh`.
