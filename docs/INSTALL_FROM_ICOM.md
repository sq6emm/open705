# Guide: going back to ICOM 1.41, then installing an open705 release

You do everything yourself: the SD card in a computer, and on the radio the touch screen and the POWER key.
This guide is for a radio that already runs open705 with the open705 bootloader (0.3). It first returns the radio
to ICOM firmware 1.41 (Part 1), then installs an open705 release package with ICOM's own updater (Part 2).
In the file names below, `<version>` is the release version (scheme `YYYYMMDDvNN`).

## Files

| File | Where from | md5 |
|---|---|---|
| ICOM 1.41 | the official ICOM firmware file `705E141.dat` | `642ea98f39d280e3c921c85694407039` |
| open705, package for ICOM's updater (package A) | `OPEN705_<version>.dat` from the release | see the release's md5 list |
| open705, repair file (package B, `OPEN705_<version>_UPD.dat`) | `sdcard/recovery.dat` from the release | see the release's md5 list |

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
3. The open705 bootloader menu appears on the screen. In the top line, check for **`recovery.dat: ICOM file`**.
   - If you see "none" or "unknown file", the file has the wrong name or is in the wrong place. Choose 6 Reboot or switch the radio off and fix the card.

### 1.3 Restore ICOM
1. Touch the **"3 Restore ICOM"** button.
   - Without touch: a short press of POWER moves to the next item, holding it 1.5 s selects it.
2. The question **"RESTORE ICOM ?"** appears. Touch **YES**. YES is **on the right**, deliberately not where the button that opened the question was.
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
1. Copy `OPEN705_<version>.dat` into the **`IC-705`** folder on the card. That is where ICOM's updater looks; a card formatted by the radio has this folder.
2. **Replace** `recovery.dat` in the card root with the release's `sdcard/recovery.dat`.
   - Important: at this point the ICOM file is there. The open705 repair file is needed in case the installation is interrupted.
3. Eject the card and put it into the radio.

### 2.2 The update in ICOM's menu
1. MENU > SET > SD Card > **Firmware Update**.
2. Two warning pages: scroll and choose **YES**.
3. "Make a backup on the SD Card first?": either answer, usually **NO**.
4. In the file list choose **`OPEN705_<version>`**.
5. At "Do you want to start updating?" **HOLD YES**. A short tap does nothing.
6. ICOM's updater shows "Updating MAIN CPU firmware". **These few seconds are the only really risky part:** a power loss now needs an SPI programmer. Do not touch the radio or the cables.

### 2.3 The open705 installer (by itself, 1-2 minutes)
1. After the restart the installer screen with steps 1-7 appears, and the LED blinks fast. **Do not switch the radio off.**
2. The installer writes the open705 bootloader, the sub-CPU firmware and the open705 firmware of the release (for 20261217v01: bootloader 0.3 and sub-CPU 2.11), then starts open705.
3. If the installer is interrupted or shows the bootloader menu, choose **"2 Install open705"**. It uses `recovery.dat` from the card.

### 2.4 After open705 starts
- **The speaker plays**, because it is not muted by default. Mute it by holding AF/RF-SQL.
- **Transmit is enabled from the start.** An antenna or a dummy load (e.g. an attenuator pad into a spectrum analyzer) must be connected before PTT.
  - Touching "TX" in the top right corner toggles transmit; holding it gives a TUNE carrier.
- **open705 settings** (WLAN, BT) may return to their defaults. The touch calibration stays, because it is in ICOM's EEPROM.
- **Checks** (open705 console):
  - `ver` and the installer log `\OPEN705\INSTALL.TXT`;
  - the first battery charge (`charger`: CHARGING LED, about 192 mA, VBAT rising to 8.32 V).
