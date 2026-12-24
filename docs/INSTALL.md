# Installing open705 (current design, 2026-12-13)

The complete open705 software (bootloader, product firmware-main with its FPGA / IF-DSP images, open sub-CPU firmware)
comes as **one file per install path**, built by `tools/build_release.sh` into `out/release/<version>/`. The owner
instructions, the format, the power-cut windows, the restore rule and the test results are in
**docs/RELEASE_PACKAGES.md**; this page is the short version.

| Radio runs | File | How |
|---|---|---|
| ICOM firmware 1.40 / 1.41 (stock) | `OPEN705_<ver>.dat` (package A) | card folder `IC-705`, ICOM's MENU > SET > SD Card > Firmware Update; the radio restarts into the open705 installer, which adds the sub-CPU firmware and the product firmware by itself |
| open705 (bootloader 0.2) | `OPEN705_<ver>_UPD.dat` (package B) | card root as `recovery.dat`, bootloader menu item 2 then item 1 (or POWER 10 s at power-on); updates sub-CPU firmware, bootloader and firmware-main where they differ |
| open705, back to stock | official `705E140.dat` / `705E141.dat` | card root as `recovery.dat`, bootloader menu item 3 Restore ICOM; ICOM's firmware then re-flashes its own sub-CPU application |

Status (2026-12-13): package B and the stock path (ICOM's own updater on the emulated radio) were run on the live
QEMU emulator :8099 (docs/RELEASE_PACKAGES.md "Tests"). **Package A has never been run through ICOM's updater on a
real radio.** The owner's radio already runs open705 (bootloader 0.2 70f2a8882957, sub-CPU firmware 2.11), so its
next install is package B, where only firmware-main differs.

## Before an installation

1. A full flash dump of the radio exists off the radio (`inputs/dump1.bin`), and the CH341A clip is at hand.
2. Full battery and DC supply. Windows in which a power cut leaves a radio that does not start: ICOM's updater
   writing our bootloader region (package A, a few seconds), the installer's bootloader step (only when the
   bootloader differs), `blupdate`, Restore ICOM's block-0 write (docs/RELEASE_PACKAGES.md "Power-cut windows").
3. Keep the official ICOM file on the card (`IC-705/705E141/705E141.dat` or `705E140.dat`) for the way back.

## Everyday use after installation

- Update: package B as `\recovery.dat`, menu item 2 + item 1, or POWER 10 s at power-on.
- Update over WLAN (fw 20261224v01 and later): MENU > System > Firmware update - Check for releases, pick the Release, Install. The
  radio downloads its family's package B from GitHub Releases, checks SHA-256 and size, writes it as `\recovery.dat` + a
  `\OPEN705\CMD.TXT` and restarts into the bootloader, which installs it as above (docs/OTA.md; emulator-verified only).
- A single firmware-main (`.fwm`, e.g. the diagnostics image): `\recovery.dat` the same way, or `fwinstall <file>` on
  the bootloader console. This does not touch the sub-CPU or the bootloader.
- Force the menu: hold POWER 3 s at power-on (LED goes from solid to fast), or `bootmenu` on the product console.
- Card files: `\OPEN705\LOG.TXT` (bootloader log), `\OPEN705\INSTALL.TXT` (installer log), `\OPEN705\CMD.TXT`
  (commands, renamed to `CMD.DONE` / `CMD.ERR`), `\OPEN705\NODISPLAY` (keep the bootloader screen off).

---

# OBSOLETE - the bootloader-only installer `out/open705_install.dat` (2026-12-06/07)

Replaced by the release packages above. Kept for its history: `out/open705_install.dat` was ICOM's official
`705E140.dat` container with our block 0 and bootloader body in place of ICOM's boot stage and main image, everything
else of ICOM's file (aux table, graphics, fonts, the sub-CPU group and both component groups) left in. It is **not
to be used**: it carries ICOM's data bodies, and it left no valid firmware-main (the bootloader stayed in its menu,
LED code 4, until a firmware-main was installed). It was run through ICOM's 1.40 updater on :8099 twice (2026-12-06).
How the owner's radio got bootloader 0.2 f5c44c9332cd before the 2026-12-07 session is not recorded in this tree;
70f2a8882957 was then installed with `blupdate` over USB (docs/STATUS.md).
---

# OBSOLETE - installation notes of the earlier design (service image "SVC", slots A/B)

Everything below describes software that no longer exists (image `705_SVC_v1.dat`, `\SVC\` folder,
`restoredat`, `boot A|B`, POWER 5 s). It is kept for its hardware observations only. Do not follow it.

# Installing the service image (SVC) - checklist, first session, recovery

**Status: never done on hardware.** Everything below comes from emulation and from the RE of the
stock code. Residual risks are stated in section 5 - read them before starting.

## 1. Pre-install checklist (do every step, in this order)

1. **Card:** an SDHC card formatted **FAT32** (a card formatted by the radio is fine; exFAT is not
   supported). Put on it: the official `705E140.dat`, the **current working build** (`.dat`) and
   `705_SVC_v1.dat` (md5 in `out/manifest.json`).
2. **T2 rehearsal - prove the radio has the A/B boot stage and that the toggle works.**
   Remove **battery AND DC AND USB**. Wait until the LED is dark, then 10 s more. Hold POWER,
   attach the battery, keep holding: after about 3 s the Power LED must **blink at 5 Hz**. Release.
   The radio starts the *other* slot; note which firmware comes up (= which slot is which).
   Repeat once to toggle back. **No blink = STOP**: the radio does not have the A/B stage (or the
   toggle does not work); do not install SVC.
   The **5 Hz blink alone proves that T2 works.** If the firmware in the other slot then hangs or
   does not come up, that says nothing about the toggle: remove battery + DC + USB again, wait for
   the dark LED + 10 s, hold POWER and toggle back.
   Background: `705E4M.dat` (flashed 2026-11-16) carried the **stock** boot stage; every build
   since `705E_20261116v1` carries the A/B stage `6194af1b...`. Only this rehearsal proves which
   one is in the radio now. After any **watchdog reset** (also SVC's `reboot`/`reset`) the toggle
   is blocked until power is really removed (battery + DC + USB).
3. **Make both slots hold the working build:** install the working build with the normal SD update
   **twice** (each update writes the inactive slot). Now it does not matter which slot the SVC
   update overwrites, and the toggle always leads to a working firmware.
   **The working build used here MUST itself carry the A/B boot stage `6194af1b...`:** use a build
   from `705E_20261116v1` or later (e.g. `705E_20261119v6.dat` on the bench). **Never `705E4M.dat`
   and never an official Icom `.dat` at this step** - they carry the stock boot stage and the
   updater would write it over the A/B stage (block 0). Check the file before using it:

       python3 tools/install_regions.py 705E_20261119v6.dat

   Expected output (anything else = do not use the file):

       boot stage in 705E_20261119v6.dat: md5 6194af1bd0dd5d554b6526cf36b2088d
       block 0: not written (same bytes as the A/B boot stage 6194af1b)

   A file with the stock boot stage prints `block 0: WOULD BE REWRITTEN ...` and exits with status 1.
4. **Install SVC:** on **DC with a charged battery, USB unplugged**, run the normal firmware update
   with `705_SVC_v1.dat`.
5. **Read the LED code** (flashes per 2 s) after the update. Since image 1.1 the LCD also shows a boot
   screen about 0.3 s after the image starts: `open705` and the project URL (`https://github.com/sq6emm/open705`; bootloader 0.4), the version line
   (`open705-svc 1.1  build <id>`, the id `ver` / `info` print) and `service image  slot B  LED code N`.
   The screen is an extra: if it stays dark the image may still be running - **the LED code decides**
   (section 3a lists why the screen can be dark). PWRS is never driven; receiver, PA, FPGA and DSPs stay off.
   - 1: all good, image in slot B, SD log running.
   - 2: no SD card / not FAT32 / log not writable (everything else still runs).
   - 3: flash ID is not `9D 60 18` - every flash write is disabled.
   - **4: SVC was loaded from slot A** (the radio ran from B when the update was done). Restore
     commands are refused in this mode. Leave via the T2 toggle, `CMD.TXT` with `reboot B`, or
     POWER 5 s (which selects slot **B** in this mode); then install a firmware (it goes to A),
     then SVC again (it goes to B).
   - solid: POWER seen pressed, or a command file is running. 5 Hz: long operation.
     10 Hz: POWER held >= 5 s - release now to leave.
   - LED never lights: the image did not start - T2 toggle back.

## 2. First session - write order (do not skip ahead)

1. **Observe only:** the console works (`info`) or `\SVC\LOG.TXT` has the expected lines (section 7).
   Then run the USB acceptance check on the PC: `python3 tools/hw_usb_check.py --wait 60 -o usb_check.txt`
   (needs pyserial and access to the port, see `main/bootloader/core/usb/README.md`). It writes only user RAM and tells
   whether the link itself can be trusted (packet tails, 64-byte multiples, a 100 kB transfer checked
   by the radio's CRC). `WARN` on `link` = the D+ pull-up was forced (VBUS0 sense path); `FAIL` =
   do not rely on USB transfers, keep the report and the `usb:` lines of `LOG.TXT`.
2. **Marker:** `boot A`, then `boot B` (erase / program / verify of the marker block - the one
   flash operation the boot stage already does on this hardware). Check `info` after each.
3. **`flash selftest`:** erases, programs (full pages), reads back (03, byte-wise) and XIP-compares
   the 4 blocks of the **picture region** `0xFC0000-0xFFFFFF` with two patterns, then restores the
   original content (kept in RAM and written to `\SVC\PICTURE.BAK` first). These are exactly the
   code paths a slot restore uses and that have never run on hardware. **Every slot-A write
   (`restoredat`, `restore A`, `flash erase|write A`), `selfupdate` and shared-area writes are
   refused until the self-test passed in the current session.**
   **If the self-test fails: stop.** No slot writes. Copy `\SVC\PICTURE.BAK` off the card before
   any retry (the image never overwrites an existing `PICTURE.BAK`: a region still holding a test
   pattern is first restored from it; a genuinely different picture makes it keep the old file as
   `PICTURE.B01...`). Use a small, freshly formatted FAT32 SDHC card: on a large, full or
   fragmented card a long free-cluster search can trip the 20 s limit on a single file operation.
4. **Decoder dry run - zero flash commands:** `restoredat /<working build>.dat md5=<its md5> dryrun`
   for the build that is already in slot A. It runs both MD5 checks and the on-radio decoder,
   compares every block and must answer `OK dryrun: would write 0 of 95 slot-A blocks ...`.
   `dryrun` never erases or programs anything and does not need the self-test
   (`restore A <image> <sha256> dryrun` is the same for raw images). Also run it for the file you
   intend to write, to see how many blocks would change.
5. **Only then, and only if you want it,** a real slot-A write (e.g. `restoredat /705E140.dat`),
   then `reboot A`.

## 3. Power - read this

- **Removing battery + DC is not a power-off while USB is plugged in - unplug USB too.**
- After `reboot A` (a watchdog reset) the cold toggle may not respond until power was fully removed.
- **Never leave the radio in SVC on battery:** the CPU never sleeps and the charger is not managed.
- **Idle timeout:** after 20 minutes without an open console, a command or a key press the image
  **selects the other slot and resets into it** (if that slot is valid) - the normal firmware may
  then come up fully (display, receiver). Type **`idle off` at the start of every long debug
  session** (or `idle <minutes>`; a line in `CMD.TXT` works too; the setting lasts for the session).
- Keep the CH341A on the bench for the first session anyway.

## 3a. The boot screen (image 1.1)

- What is switched: `LCD_PWS` (P8_15: LCD supply + backlight converter input, both from the hold
  rails), `LCD_ON` (P6_7), VDC5 with the stock register sequence, and the sub-CPU link (SCIF3) for the
  backlight: `FB A4 A4 FE` (wake into its mode 2), `FC 00 00 28 FE` (level 40 of 100). Nothing else is
  ever sent; sources and reasoning: `docs/PROBES.md` section 2, `docs/HW_FACTS.md`.
- **Every way out of the image switches it off first** (backlight 0, `FB A3 A3 FE` = sub-CPU back to
  standby, LCD power off; about 0.15 s): `reset`, `reboot`, POWER 5 s, idle timeout. Also before
  uploaded code runs (`go`, gdb): probes start from "LCD off, sub-CPU asleep" as before; `display on`
  brings the screen back afterwards.
- Never fatal: no answer from the sub-CPU, a VDC5 time-out or a CPU fault in the step = `display:
  skipped ...` in the log, everything off again, same LED code, the image carries on.
- Switches: console / `CMD.TXT` command `display off`, `display on [level 1..100]`, `display` (state);
  a file `\SVC\NODISPLAY` on the card keeps the screen off at every start.
- Guard against a start that never ends: `\SVC\DISPLAY.TRY` is written before the LCD is powered and
  deleted after the step. If the radio resets or hangs while the display comes up, the file is still
  there at the next start and the step is skipped (logged) until the file is deleted or `display on`
  succeeds. Without a card there is no such guard - T2 toggle back and report it.
- If the log says `a frame broke off mid-way`: the sub-CPU holds half a frame; nothing more is sent to
  it in that session. Remove battery + DC + USB, wait for the dark LED + 10 s (the cold start).
- The backlight costs battery on top of the CPU; section 3 applies even more.

## 4. Leaving and recovering

Leaving the service image (any of): POWER held 5 s until the LED flickers at 10 Hz, then release
(works during boot steps, command files and long operations; it is refused, and logged, while the
target slot is not valid); `reboot A` on the console or in `\SVC\CMD.TXT`; the idle timeout; the
T2 toggle after a full power removal.

**Recovery of slot A from the official file, no USB needed.** Card root: `705E140.dat`;
`\SVC\CMD.TXT`:

    nonce 20261119-0612
    flash selftest
    restoredat /705E140.dat
    reboot A

Use a **new nonce every time** you write a `CMD.TXT` (e.g. date-time); a file whose nonce is
already recorded in `LOG.TXT` is not executed. The nonce is recorded only when the file completes
**without error**, so a failed file can be corrected and retried with the same nonce.

What happens: file MD5 (built-in official list, or `md5=<hex>` for our own builds) and the
container MD5 are checked; the file is decoded on the radio; **only `0x010000-0x5FFFFF`** is
programmed. Order: the slot's header block is erased first (the slot is invalid from then on),
all other differing blocks are erased + programmed + read back, the header block is programmed
last; then the whole slot is checked (SHA-256 against the decoded image, boot-stage `slot_valid`).
A power cut at any point leaves an *invalid* slot A and SVC in B; the same card finishes the job
at the next start. The shared area `0xC00000..` is compared and only written with
`shared=YES-SHARED-DAT`. `boot`/`reboot`/`reset` in a command file take effect only **after** the
file was renamed to `CMD.DONE` (`CMD.ERR` on failure) or deleted; if it can be neither, they are
dropped (no reboot loop). The optional `nonce <id>` line makes a file run-once by content.
A `CMD.TXT` that is **interrupted** - by the POWER-5 s exit, a power cut or a reset - is *not*
retired and its nonce is not recorded: it runs again from the top at the next start of the service
image (restores resume, finished blocks are skipped). Remove the file from the card if that is not
wanted. The POWER exit is held off while the picture region or the shared area is being written
(those writes finish first); during a slot-A restore it is refused while the slot is invalid.

Raw alternatives: `restore A <slot image> <sha256>`; `flash erase A YES-SLOTA-ERASE`,
`flash write A <file> <sha256> YES-SLOTA-<8 hex>`; `dump <region> <file>`; `sd ls|del|sha256`
(+ `sd get|put`, `flash read` on the console, `tools/svcfile.py`); `selfupdate` (refuses unless
slot B currently holds a service image; its token is shown by the command itself, not in any file).

## 5. Residual risk (plain)

- This is the **first time our own code writes the flash on hardware** outside the marker block.
  The emulator proves the logic, not the SPIBSC/IS25LP128 behaviour; the self-test on the picture
  region is the mitigation, the CH341A the last resort.
- **T2 (cold toggle) is untested on the 705** in this exact form; the rehearsal in step 1.2 is the test.
- If the radio does **not** have the A/B stage, installing any of our `.dat` files rewrites flash
  block 0 (boot stage) through the stock updater - the rehearsal detects that case before it matters.
- The stock updater always writes the inactive slot: an official update done later from A
  overwrites SVC in B *and* puts the stock boot stage back.
- No power-off from SVC; charger behaviour under SVC unknown.

## 6. What an install writes

| Flash region | Written by the stock updater when given `705_SVC_v1.dat` |
|---|---|
| `0x000000-0x00FFFF` boot stage | compared; not written when the radio has the A/B stage (same bytes) |
| the slot the radio is running from | never |
| the other slot (`0x5F0000`) | block-wise where different |
| `0xC00000-0xFBFFFF` shared images | only where different from 705E140 |
| `0xBF0000` marker | flipped to the slot just written |
| `0xFC0000-0xFFFFFF` picture | never |

Model: `tools/install_regions.py`; RE: 705 tree `notes_qemu/BOOTLOADER_RE.md` §9.

## 7. First-boot checklist (`\SVC\LOG.TXT`)

    ==== open705-svc 1.1, built ... ====
    entry ok: vectors/stacks/bss set, I-cache on, MMU+D-cache off, DSFR=.... WRCSR=..
    step: sd
    sd: card-detect present (SD_INFO1=....)
    sd: card ok, N sectors (M MiB)
    sd: FAT mounted, log \SVC\LOG.TXT open
    step: flash
    flash: id 9d6018 IS25LP128 ok, sr 40
    flash: loaded from slot B; A csz ... valid; B csz ... valid
    step: console (usb)
    usb: ...
    con: init ok (0)
    step: register commands
    step: display
    display: LCD_PWS (P8_15) on, stock VDC5 sequence, frame buffer ........
    display: on, backlight 40 of 100 (frames FB A4 A4 FE, FC 00 00 28 FE)
    step: command file
    cmd: no \SVC\CMD.TXT          (or the commands and their results)
    main loop: LED code 1; hold POWER 5 s ... = leave to slot A; idle limit 20 min

- No `LOG.TXT` and LED code 2: the SD path failed before the file could be opened; the log is in
  RAM (`log` on the console). `sd: init FAILED step N`: 1 = CMD0, 2/3/4 = ACMD41, 5 = CMD2,
  6 = CMD3, 7 = CMD9, 8 = CSD/CMD8 mismatch, 9 = CMD7, 10 = CMD16, 11 = ACMD6 (hex = SD_INFO2:SD_INFO1).
  `continuing WITHOUT SD`: a FatFs call exceeded 20 s (corrupt FAT / dying card).
- The log stops after a `step:` line: that step hung (a CPU fault inside a step is logged as
  `FAULT in step ...` and skipped). `step: flash` is the first time the flash leaves XIP (9F/05 only).
- `sr` other than `40`: block-protect set or QE clear - writes stay disabled; report it.
- USB: the PC should first see the TUSB2046 hub and the PCM2901 codec, then a CDC-ACM device
  `1209:0705` (`/dev/ttyACM*`, group `dialout`). Hub but no ACM device = controller/attach problem
  (see the `usb:` lines); nothing at all = `UPWS` / VBUS sense.
