# Guide: going back to ICOM 1.41, then installing an open705 release

You do everything yourself: the SD card in a computer, and on the radio the touch screen and the POWER key.
This guide is for a radio that already runs open705 with the open705 bootloader (0.3 or newer; releases since v0.5 carry 0.7). It first returns the radio
to ICOM firmware 1.41 (Part 1), then installs an open705 release package with ICOM's own updater (Part 2).
In the file names below, `<version>` is the release version (scheme `YYYYMMDDvNN`).

## Which files: E or J radio

ICOM builds the IC-705 firmware in two families, and every release of open705 has packages for both
(`docs/REGIONS.md`). Look at the radio's version screen (ICOM: MENU > SET > Others > Information > Version):

| Version text of the main CPU | Family | Package A (ICOM's updater) | Package B (`recovery.dat`) | ICOM file for the way back |
|---|---|---|---|---|
| ends in `-E00` (all export versions: Europe, USA, ...) | **EU** | `OPEN705_<version>_EU.dat` | `OPEN705_<version>_UPD.dat` = `sdcard/recovery.dat` | `705E140.dat` / `705E141.dat` |
| ends in `-J00` (Japan) | **JA** | `OPEN705_<version>_JA.dat` | `OPEN705_<version>_JA_UPD.dat` = `sdcard_JA/recovery.dat` | `705J140.dat` / `705J141.dat` |

A file of the other family does no harm: ICOM's updater answers "Illegal Data" before it writes anything, and the
open705 installer and bootloader refuse it ("another radio model"). **Japanese radios: read "Japanese radios (JA)"
at the end first** - nothing of open705 has run on a J radio yet, and a J install destroys the radio's original sub-CPU
firmware for good, because it cannot be backed up.

Keep the names of package A as they are, or shorter: ICOM's updater does not list files with long names (found on
the emulator with ICOM J 1.40: names longer than 23 characters before `.dat` are not shown, `docs/RELEASE_PACKAGES.md` "File names").

## Files

| File | Where from | md5 |
|---|---|---|
| ICOM 1.41 | the official ICOM firmware file `705E141.dat` (J radios: `705J141.dat`, md5 `ed3093d8ac3239e442031782efe4ca7b`) | `642ea98f39d280e3c921c85694407039` |
| open705, package for ICOM's updater (package A) | `OPEN705_<version>_EU.dat` (J: `..._JA.dat`) from the release | see the release's md5 list |
| open705, repair file (package B, `OPEN705_<version>_UPD.dat`, J: `..._JA_UPD.dat`) | `sdcard/recovery.dat` (J: `sdcard_JA/recovery.dat`) from the release | see the release's md5 list |

Power the whole time: **a charged battery and the DC supply connected**.

---

## Part 1: restore ICOM 1.41 (about 3 minutes)

### 1.1 The card, in the computer
1. Copy `705E141.dat` to the **root folder** of the card.
2. Rename it to **`recovery.dat`**. If the card already has a `recovery.dat`, replace it.
3. Eject the card safely and put it into the radio.

### 1.2 The bootloader menu
1. Radio **off**.
2. Press and **hold POWER**. After about 3 s the LED starts blinking fast (10 Hz); **release** then.
3. The open705 bootloader menu appears on the screen. In the top line, check for **`recovery.dat: ICOM firmware`**.
   - If you see "none" or "unknown file", the file has the wrong name or is in the wrong place. Choose 6 Reboot or switch the radio off and fix the card.

### 1.3 Restore ICOM
1. Touch the **"3 Restore ICOM"** button.
   - Without touch: a short press of POWER moves to the next item, holding it 1.5 s selects it.
2. The question **"Restore ICOM firmware?"** appears. Touch **YES**. YES is **on the right**, deliberately not where the button that opened the question was.
   - Without touch: hold POWER 1.5 s.
3. The bootloader writes the ICOM firmware for about **2 minutes**. Do not switch the radio off and do not disconnect power.
4. The radio restarts by itself into **ICOM 1.41**. ICOM restores its own sub-CPU firmware, so it may show an update screen and restart once more.
5. Check the version: MENU > SET > Others > Information > Version. It must be **1.41**.

**Shortcut instead of 1.2-1.3:** at power-on hold POWER **10 s**, until the LED blinks slower (2.5 Hz). Release, and within **5 s** press POWER once more.

Notes:
- Under ICOM the speaker is not muted.
- The calibration in the EEPROM stays untouched. The open705 settings and the `\OPEN705` folder on the card stay; ICOM ignores them.

---

## Part 2: install open705 with ICOM's updater (about 3 minutes)

### 2.1 The card, in the computer
Since release v0.5 the install has two steps (`docs/RELEASE_PACKAGES.md` "Two-step install"): package A brings the
bootloader and a small step-1 installer, and `recovery.dat` (package B) brings the rest. You still copy two files
and run ICOM's update once.

1. Copy the **content** of the release folder `sdcard/` (J radio: `sdcard_JA/`) to the card. That puts
   `OPEN705_<version>_EU.dat` (J: `..._JA.dat`) into the **`IC-705`** folder, which is where ICOM's updater looks, and
   **`recovery.dat`** into the card root. Replace any old `recovery.dat` there, such as the ICOM file from Part 1.
   - Doing it by hand: `OPEN705_<version>_EU.dat` into `IC-705`, and `OPEN705_<version>_UPD.dat` (J: `..._JA_UPD.dat`)
     into the root, renamed to `recovery.dat`.
   - `recovery.dat` is required: it is the second step, and it is also the repair file if the installation is
     interrupted.
2. Eject the card and put it into the radio.

### 2.2 The update in ICOM's menu
1. MENU > SET > SD Card > **Firmware Update**.
2. Two warning pages: scroll and choose **YES**.
3. "Make a backup on the SD Card first?": either answer, usually **NO**.
4. In the file list choose **`OPEN705_<version>_EU`** (J: `..._JA`).
5. At "Do you want to start updating?" **HOLD YES**. A short tap does nothing.
6. ICOM's updater shows "Updating MAIN CPU firmware". **These few seconds are the only really risky part:** a power loss now needs an SPI programmer. Do not touch the radio or the cables.

### 2.3 The open705 installer (by itself, about 2 minutes)
1. After the restart the **step-1 installer** appears: "1 checking the package", "2 checking the radio", "3 looking for
   package B", "found: release <version>", then "STEP 1 DONE - restarting". The LED blinks fast. **Do not switch the radio off.**
2. The bootloader then installs `recovery.dat` by itself, and the **installer screen with steps 1-7** appears. It
   writes the sub-CPU firmware and the open705 firmware of the release, then starts open705. ICOM's updater has
   already written the bootloader.
3. If the step-1 installer reports "package B (recovery.dat) not on the card", or the radio shows the bootloader menu, copy `recovery.dat`
   as described in 2.1, choose **"2 Install open705"**, and after its result page **"1 Start firmware"**. Switching the radio off and on instead also works. Nothing has
   been written beyond ICOM's update at that point.

### 2.4 After open705 starts
- **The speaker plays**, because it is not muted by default. Mute it by holding AF/RF-SQL.
- **Transmit is enabled from the start.** An antenna or a dummy load (e.g. an attenuator pad into a spectrum analyzer) must be connected before PTT.
  - Touching "TX" in the top right corner toggles transmit; holding it gives a TUNE carrier.
- **open705 settings** (WLAN, BT) may return to their defaults. The touch calibration stays, because it is in ICOM's EEPROM.
- **Checks** (open705 console):
  - `ver` and the installer log `\OPEN705\INSTALL.TXT`;
  - the first battery charge (`charger`: CHARGING LED, about 192 mA, VBAT rising to 8.32 V).

---

## Japanese radios (JA)

Status: built and run on the emulator only (ICOM's J firmware 1.40 and 1.41 on a private QEMU instance with a sub-CPU
that reports `1.20-J00`, `docs/REGIONS.md` sections 6-8). **No J radio has run any part of open705.** Hardware and sub-CPU
firmware of the Japanese version are unknown to the project. The transmit-band warning uses the **Japan** band plan by
default on a radio installed from the JA packages (2026-12-22: the firmware recognises the J-keyed bootloader; MENU > Receiver
> Band plan changes it; `docs/BANDPLANS.md`).

### Why a J radio needs more

ICOM's E firmware puts its own sub-CPU firmware back by itself after Restore ICOM (every E `.dat` carries it). ICOM's
**J files carry no sub-CPU firmware and ICOM's J firmware never re-programs the sub-CPU**. Once open705 replaced it,
only a copy of the radio's own sub-CPU flash can bring it back - and the main CPU can not read it: ICOM's sub-CPU boot
block erases the whole application before any program of ours runs on the sub-CPU.

So the open705 installer replaces the sub-CPU firmware of a J radio (and of any radio whose sub-CPU runs something else
than ICOM's E 1.20 or open705) **only when the card holds a verified copy of it**:

    \OPEN705\BACKUP\SUB_<identity>_<CRC-32>.BIN

- content: the **64 KiB dump of the sub-CPU flash** (STM32L051, 0x08000000-0x0800FFFF, read over SWD; the 57344-byte
  application 0x08002000-0x0800FFFF alone is accepted too, but then the radio's boot block must be one the project knows,
  which a J boot block is not yet);
- `<identity>`: the 12 characters the sub-CPU reports (the installer log names it, e.g. `120J00101J00`);
- `<CRC-32>`: the CRC-32 of the file, 8 hex digits (e.g. `crc32` on Linux, `Get-FileHash` does not do CRC-32).

The installer checks the CRC against the name, that the boot block would start the image, that the identity's version
text (`1.20-J00`) is inside it, and that it is not erased or an open705 image. It writes the name into
`\OPEN705\BACKUP\SUB_ACTIVE.TXT` before it touches the sub-CPU. **Keep a second copy of the backup off the card.**

Without the backup (and without the consent below) the install stops at step 4, before anything but the identity request reached the sub-CPU:
"sub-CPU runs firmware that Restore ICOM cannot put back and the card holds no backup of it - sub-CPU not touched".
The radio then has the open705 bootloader and the installer, and ICOM's untouched sub-CPU firmware: Restore ICOM with
`705J141.dat` (Part 1, with the J file) returns it to stock completely. Such a run is also the safe way to learn the
radio's sub-CPU identity (in `\OPEN705\INSTALL.TXT`).

The sub-CPU boot block must also be a known one: ICOM's E boot block (CRC-32 `0f92c1c0`) or the one inside the radio's
own 64 KiB backup. Another boot block: nothing is programmed, the original application is written back at once from
the backup, and the install stops.

### Installing without a backup: you give the original sub-CPU firmware up for good

A J radio could not be read over SWD (reported 2026-12-21), so the backup above cannot be made today. If you want open705 anyway, you must
say so on the card. **Read this first:**

- **JA is experimental. No part of open705 has ever run on real Japanese hardware.**
- **The original sub-CPU firmware is erased and nobody can bring it back**: not open705, not ICOM's update files. The radio never returns
  to stock. "3 Restore ICOM" brings back ICOM's main firmware only; on the emulator ICOM's J firmware then shows "sub-CPU firmware
  version differs, redo the update" at every start and works after that is closed (HF receive and keys checked, nothing else).
- **The install can leave the sub-CPU empty.** Whether open705 may be written is decided by the sub-CPU's boot block, and that can only
  be read after the old firmware has been erased. Nobody has seen a Japanese boot block. If it is not the known one, the installer stops
  with an empty sub-CPU: dark screen, radio unusable until the project has examined the boot block (below).
- The transmit warning of open705 uses an IARU band plan (Region 1 by default, Region 3 selectable in MENU > Receiver > Band plan),
  not the Japanese national plan: it does not tell you where you may transmit.

The steps:

1. Run the install once without the file. It stops with "Sub-CPU identity: ..." on the screen (also in `\OPEN705\INSTALL.TXT`). Nothing
   has been written to the sub-CPU; Restore ICOM with `705J141.dat` still returns the radio to stock. **This is the last point of return.**
2. On the computer write the text file `\OPEN705\BACKUP\NO_BACKUP.TXT` with exactly two lines, the second one from **your** screen:

       I ACCEPT THAT THE ORIGINAL SUB-CPU FIRMWARE IS LOST FOREVER
       <the 12 characters after "Sub-CPU identity:" on your screen>

   (plain text, capital letters; if the screen says `NONE`, write `NONE`.)
3. Card into the radio, bootloader menu -> **1 Start firmware** (it starts the installer again). It logs your consent, writes the
   sub-CPU firmware and open705, and renames the file to `NO_BACKUP.OLD`. Charged battery and DC supply, do not switch off. After a power
   cut just switch on again with the same card.

An empty or wrong file is refused as if it were not there. If a valid backup is on the card, it is used and this file is ignored. On
radios of the EU family the file has no effect.

### If the sub-CPU was left empty

The screen said "THE SUB-CPU IS EMPTY NOW".

- **Do not use "3 Restore ICOM"**: ICOM's J firmware cannot program the sub-CPU, and the open705 bootloader, the only way to repair it,
  would be gone.
- Keep the card. `\OPEN705\BACKUP\SUB_BOOT_<number>.BIN` is your radio's boot block: send it and `INSTALL.TXT` to the project. A package B that
  knows this boot block finishes the install (as `recovery.dat`, menu 2, then 1).
- The screen can stay dark, because the sub-CPU drives the backlight. The bootloader still works: POWER short = next item, POWER held =
  select (the LED shows the item), or the USB console.
- If the screen says "sub-CPU update failed" and "may be EMPTY now" instead, start the installer again first (menu 1, same card).

### Back to stock on a J radio: two steps (only with a backup)

1. **The sub-CPU first.** Card: the release's `OPEN705_<version>_JA_UPD.dat` as `\recovery.dat`, the backup
   and `SUB_ACTIVE.TXT` in `\OPEN705\BACKUP\` (as the install left them), and a file `\OPEN705\RESTORE_SUB.TXT`
   containing the single line `RESTORE-SUB-CPU`. Bootloader menu -> **2 Install open705** (and 1 Start firmware if the
   menu stays). The installer's restore mode writes the backup back into the sub-CPU (every block read back and
   compared), checks that the sub-CPU now reports the backup's identity, deletes `RESTORE_SUB.TXT`, renames
   `recovery.dat` to `recovery.done`, **erases firmware-main's first block** (so that nothing of open705 but the
   bootloader starts any more) and restarts into the bootloader menu ("firmware missing").
2. **Then ICOM's main firmware:** `705J141.dat` (or `705J140.dat`) as `\recovery.dat`, menu -> **3 Restore ICOM**, YES.
   The J-keyed open705 bootloader accepts only J files.

**Do not use 3 Restore ICOM on a J radio that still runs the open705 sub-CPU firmware** (the bootloader cannot check
this). If it happened: ICOM's J firmware then runs with the open705 sub-CPU firmware; on the emulator it shows "sub-CPU
firmware version differs" at every start and works after that is closed (`docs/REGIONS.md` section 8; HF receive and keys
only were checked). The way out
is the J package A again through ICOM's updater (Part 2 with `..._JA.dat`): the installer sees the open705
sub-CPU, installs, and then step 1 + 2 above work as described, as long as the backup is still on the card.
