open705 20261223v01 (v0.9) - TEST RELEASE for an ICOM IC-705 running ICOM firmware 1.40 or 1.41
=====================================================================================

What it is
----------
open705 is an independent, open firmware for the IC-705 (GPL-3, no ICOM code). It replaces ICOM's main firmware,
the sub-CPU firmware and the FPGA / IF-DSP programs with its own. It is EXPERIMENTAL: a test release for people who
want to try it and report what they see. You can go back to ICOM's original firmware at any time (see "Going back") -
EXCEPT on Japanese radios (version ...-J00): read "Japanese radios" below before anything else.

THE RISK - read before you start
--------------------------------
* While ICOM's own updater writes the first few seconds of the package, a power cut leaves a radio that does not
  start, and only an external SPI flash programmer can fix it (CH341A clip on the main flash IC704). Use a CHARGED
  battery AND a DC supply, and do not touch the radio during the update.
* At every other moment an interruption is repaired by the radio itself (the installer restarts, or the safety copy
  \recovery.dat on the card is installed automatically).
* ICOM's calibration data in the radio's EEPROM is never written. open705 keeps its own settings in a separate,
  unused EEPROM area; before its first write it saves a backup of that area to the card (\OPEN705\EEPORIG.BIN).
* You use it at your own risk.

What you need
-------------
* IC-705 with ICOM firmware 1.40 or 1.41.
* An SDHC card formatted FAT32 (a card formatted by the radio is fine).
* Charged battery pack + DC supply.
* For the way back: ICOM's official file 705E141.dat (from ICOM's website).

Installing (about 4 minutes) - two files, one ICOM update
---------------------------------------------------------
1. Copy the CONTENT of the folder  sdcard/  of this release to the card (Japanese radio: sdcard_JA/ - read README.txt
   first). That puts two files there:
     recovery.dat                          in the card ROOT (= OPEN705_20261223v01_UPD.dat, the main package)
     IC-705/OPEN705_20261223v01_EU.dat     in the folder IC-705 (where ICOM's updater looks)
   Replace an older recovery.dat if there is one.
2. On the radio: MENU > SET > SD Card > Firmware Update.
   Two warning pages: scroll, YES. "Make a backup on the SD Card first?": as you like.
   In the file list choose  OPEN705_20261223v01_EU , then HOLD the YES button on "Do you want to start updating?"
   (a short tap does nothing). ICOM's updater shows "Updating MAIN CPU firmware" and restarts.
3. The radio then continues by itself, LED blinking fast = do NOT switch off:
   - the small step-1 installer checks recovery.dat ("3 looking for package B", "found: release 20261223v01",
     "STEP 1 DONE - restarting");
   - the bootloader installs recovery.dat;
   - the installer screen with steps 1-7 writes the open sub-CPU firmware (about 30 s) and the open705 firmware,
     then restarts into open705.
   If it stops with "package B (recovery.dat) not on the card", recovery.dat was missing: copy it as in 1 and
   choose  2 Install open705 , then  1 Start firmware  (or simply switch the radio off and on).
   The installers' log is on the card:  \OPEN705\INSTALL.TXT .
Tested on the emulator with ICOM 1.41's real updater (E: install, way back to ICOM, update from v0.7; install without
recovery.dat in the automatic tests; J 1.41: install with a sub-CPU backup and with the consent file, way back to ICOM).

New in 20261223v01 (v0.9)
-------------------------
* METER screen: the face uses the screen's own background colour in every theme, without a frame (v0.8: black face).
  The other items below came with v0.8 (20261222v99).
* Auto power off: MENU > System > Auto power off = OFF (default), 30, 60, 90 or 120 min. A minute before the end the
  screen counts down; any key or touch cancels. Never while transmitting or while an APRS beacon is due.
* Backlight timer: MENU > Display > Backlight timer = OFF (default), 15 s, 30 s, 1, 3 or 5 min; then the backlight dims.
  The first key, touch or dial turn on a dimmed screen only lights it (PTT, the CW paddle and POWER always act).
* On the battery pack alone the voltmeter shows the pack voltage ("Vbat"), on DC the jack voltage ("Vin").
* New screens in the home screen's style: SCOPE, ANALOG and DUAL; new METER screen with an analog needle meter
  (S / Po / SWR / ALC, peak needle in MENU > Meters > Peak needle, off by default).
* M.SCOPE (short press) steps through the view screens: MAIN -> SCOPE -> METER -> ANALOG -> DUAL -> MAIN. Held: DIGI.
* No MENU softkey on any screen: the MENU key opens MENU everywhere, EXIT returns.
* Transverter number fields use a numeric keypad; the profile name keeps the case you type.
* MOTION / LEVEL: roll and pitch now use the radio's own axes (about 0 / 0 when the radio stands normally).
* S-meter: below the detector's floor it shows the measured level (no "<=" any more), corrected for P.AMP and ATT.
* Po meter: a measured correction table for every transmit band (v98). It reads about 20 % LOW at the moment (see
  "Known issues" in the release notes).
* Band plan Japan (MENU > Receiver > Band plan); it is the default on radios installed from the JA packages.
* Console: `idle` (timers), `rf ovr` (receive-filter experiment, RAM only), `ui` (screen timing).
* Bootloader 0.7 and sub-CPU firmware 2.12 are the same as in v0.5 - v0.7.

New in 20261222v93 (v0.7)
-------------------------
* Band plan for the transmit warning: MENU > Receiver > Band plan = IARU R1 (Europe, Africa; default), IARU R2
  (Americas) or IARU R3 (Asia, Pacific). It changes only the warnings (the colour of the frequency, the warning at
  key-up), nothing is blocked; the transmit limits below do not depend on it. An update from v0.6 keeps R1.
* All messages on the radio are in English. The R1 warning now reads "TX outside the IARU R1 amateur bands".
* Bootloader 0.7 and sub-CPU firmware 2.12 are the same as in v0.5 and v0.6.

New in 20261222v92 (v0.6)
-------------------------
* Settings are stored in a compact form in the EEPROM (only what differs from the defaults, short keys). The frequency /
  mode store gets the pages that are freed: on the maintainer's radio 10 slots instead of 2, so each page is written
  about 5 times less often. The first start of v92 converts the stored settings by itself; every setting keeps its value.
* Going back to v0.5 or older: the older firmware does not understand the compact settings and starts with its default
  settings (nothing is lost in the EEPROM; details in the release notes).
* Bootloader 0.7 and sub-CPU firmware 2.12 are the same as in v0.5.

Updating from v0.7, v0.6 or v0.5 (bootloader 0.7)
-------------------------------------------------
Copy OPEN705_20261223v01_UPD.dat to the card ROOT as  recovery.dat . Switch the radio on while holding POWER for 3 s
(or console command  bootmenu ) = the open705 bootloader menu; choose  2 Install open705 , then  1 Start firmware .
The sub-CPU firmware is the same, so only the open705 firmware is written.

New in 20261221v91 (v0.5)
-------------------------
* Install from ICOM's firmware in two steps (above): the firmware outgrew what ICOM's updater writes in one go.
  Still two files and one ICOM update.
* Bootloader 0.7: the USB console appears again after `bootmenu` without replugging the cable; one start screen from
  power-on until the receiver runs (the screen stays lit from the bootloader into the firmware).
* The operating state (frequency, mode, filter, MUTE, transverter band, PMR channel) survives power-off and every
  restart (reboot / bootmenu). Frequency and mode are stored about 2 s after the last change, band stacks after about
  a minute, and everything at power-off (POWER key). A power loss without the POWER key keeps what was stored last.
* 4 m: a start on 50-70 MHz with the PLL not locking now restarts the PLL by itself (it stayed "HELD" before).
* Field use on battery: LOW BATTERY warning and power-off on the pack alone (state saved first), HI VOLTAGE warning
  for a DC supply above ICOM's window, TX power limit on battery.
* SD card: faster (4-bit high speed, fast seek), streamed upload over USB (tools/svcfile.py put: about 455 kB/s
  measured, a 1.06 GB map pack in 41 minutes); a card swapped while the radio runs is mounted again (until v90 it
  needed a restart); long uploads no longer trigger a watchdog reset.
* Many more receivers and decoders since v0.4: PMR446 (receive only), WFM with RDS, DATV (DVB-S), FreeDV, APRS /
  D-PRS with an offline map, RTTY, NAVTEX, ACARS, PSK, SSTV, WEFAX, Olivia, Contestia, MFSK, DSC, POCSAG, AX.25,
  JS8, JTTY, SELCAL, ALE, a CW skimmer. The full list is in the release notes on GitHub.
* Known in v0.5: with a long settings text only 2 EEPROM slots are left for the frequency / mode store (more wear on
  them). Fixed in v0.6.

New in 20261218v24 (v0.4)
-------------------------
* Second audio codec: some IC-705s have a different IF-DSP audio codec (TI TLV320 family) - on v0.3 they had no sound.
  The firmware now detects the board and sets up the codec fitted. If you had no sound on v0.3, please send the output
  of the console command  dsp codec  (first USB serial port) and tell what you hear (speaker, phones, USB audio).
* FT8 / DIGI: the radio could freeze at the first decode in the DIGI screen - fixed. The watchdog now really restarts a
  hung radio and the console `log` shows where it stood.
* USB-D (data mode): a tile in the MODE menu, and WSJT-X "Mode: Data/Pkt" over CI-V. Wide filter, AGC fast, NB / NR
  off; transmit audio from USB only (microphone muted), no SSB low-pass, gate or TX equalizer.
* Spots: DIGI decodes to PSKReporter (and WSPR to WSPRnet) over WLAN station mode. MENU > Spots: your call (typed by
  hand), your locator (empty = 6 characters from GPS), PSKReporter / WSPRnet switches (both off by default).
* The MODE key and the mode chip open the mode menu on every screen (in DIGI: the decoder menu).
* WLAN: the service console on TCP port 50706; control over TCP port 50705 is always on.
* Bootloader 0.6: after the console command `bootmenu` the menu no longer shows "The last operation failed".

Updating from v0.4 (bootloader 0.6) or older
---------------------------------------------
The update package (OPEN705_20261223v01_UPD.dat) refuses a radio on bootloader 0.6 or older before writing anything.
Either update the bootloader first with `blupdate` and OPEN705_BOOTLOADER_0.7_cacc77cd0dfa.bin (steps in README.txt),
then install the update package; or install OPEN705_20261223v01_UPD_WITH_BL07.dat with the token file
\OPEN705\ALLOW_BL.TXT on the card (see README.txt). Both rewrite the bootloader, of which there is one copy: DC supply +
charged battery, and do not switch off while it is written. Installing from stock ICOM firmware (above) needs none of
this.

After the installation - good to know
-------------------------------------
* TRANSMIT IS ENABLED AT POWER-ON in this test release. Have an antenna or a dummy load connected before you press
  PTT or touch "TX" (top right corner: tap = transmit on / off, hold = TUNE carrier).
  MENU > Receiver > TX enable = off disables it until the next power-on. Transmit time-out: 180 s.
* Keys: MENU opens the menu; M.SCOPE: the next view screen (MAIN, SCOPE, METER, ANALOG, DUAL); M.SCOPE held: the
  DIGI decoder screen (FT8 / FT4 / WSPR / JT / Q65 / PI4 / CW; MODE opens the decoder menu, BAND steps the band);
  AF/RF-SQL held: MUTE.
* All settings are in MENU and are stored in the radio (also WLAN and Bluetooth). Text fields use a touch keyboard.
* WLAN: MENU > WLAN, Mode "station" (Search networks, pick one, password) or "access point" (SSID "IC-705",
  address 192.168.59.1). TCP port 50705: CI-V (hamlib model 3085) and the open705 API (control always allowed).
  TCP port 50706: the service console (the same commands as on USB), e.g. `nc <radio address> 50706`.
* USB: two serial ports - the service console (115200 8N1: ver, status, log, help) and CI-V / API.
* Bluetooth: CI-V over the serial profile; headsets (HFP) under MENU > Bluetooth > Headset - headset audio works,
  headset PTT and mic gain are new and experimental.
* SEND jack ([ALC/SEND]): keys an amplifier while transmitting; shorting it to ground transmits; TX delay for amplifier
  relays (MENU > Receiver: SEND output, SEND input, TX delay HF / 50 / 144 / 430 MHz). New, checked in the emulator only.
* Transmit limits: no transmit at 37.000-49.999 MHz and 200-390 MHz (hardware; cannot be changed); 60-69.99 MHz power
  capped for the PA's safety. Off by default, can be unlocked in MENU: airband 108-137 MHz (MENU > Receiver > Airband TX)
  and PMR446 (MENU > Receiver > PMR446 TX; then capped at 0.5 W with a warning).
* Battery charging (so far tested on the emulator only): while the radio is switched ON, and (from fw 20261225v60) also
  while it is OFF with DC or USB connected (screen dark, CHARGE LED on while charging; a short POWER press starts the
  radio, POWER held 2 s switches it off without charging). MENU > System > Charger shows the state while on.

Japanese radios (version screen ...-J00, packages ..._JA)
---------------------------------------------------------
* EXPERIMENTAL: open705 has never run on real Japanese hardware, only on an emulator.
* THERE IS NO WAY BACK TO STOCK. The original sub-CPU firmware is erased; it cannot be backed up (the radio cannot be
  read) and ICOM's J update files do not contain it. "Restore ICOM" brings back ICOM's main firmware only. "Going back"
  below is for the EU family.
* The install can stop with an EMPTY sub-CPU (dark screen, unusable radio) if the Japanese sub-CPU boot block differs
  from the European one. Nobody has seen one, and it can only be checked after the erase.
* Therefore the installer refuses at step 4 and shows the "Sub-CPU identity". Up to here Restore ICOM with 705J141.dat still
  returns the radio to stock. To go on, write the text file \OPEN705\BACKUP\NO_BACKUP.TXT with exactly two lines, the
  second one as shown on YOUR screen, then bootloader menu 1 Start firmware:
     I ACCEPT THAT THE ORIGINAL SUB-CPU FIRMWARE IS LOST FOREVER
     <the 12 characters after "Sub-CPU identity:" on your screen>
* If the screen says "THE SUB-CPU IS EMPTY NOW": do NOT use Restore ICOM, keep the card and send us
  \OPEN705\BACKUP\SUB_BOOT_*.BIN and \OPEN705\INSTALL.TXT.
* The transmit warning uses the Japan band plan by default on a J radio (MENU > Receiver > Band plan; warning only,
  your licence decides where you may transmit).

What to test and how to report
------------------------------
Receive on your bands (S-meter, audio, filters, scope), the digital decoders, transmit into a dummy load (power,
SWR, modulation), WLAN / USB CI-V with your software, the touch screen, charging. Please report what you did, what
you expected and what happened, with the card file \OPEN705\INSTALL.TXT and the output of the console command
`log` (first USB serial port).

Going back to ICOM's firmware (EU family)
-----------------------------------------
1. Copy ICOM's 705E141.dat to the card ROOT and rename it to  recovery.dat .
2. Switch the radio on while holding POWER for 3 s (the LED changes from solid to fast) = the open705 bootloader menu.
3. Menu item 3 "Restore ICOM", confirm YES. The bootloader writes ICOM's complete firmware back (about 2 minutes);
   ICOM's firmware then starts and puts its own sub-CPU firmware back by itself. Done: the radio is stock again and
   ICOM's own updater works as before.
Shortcut instead of 2-3: hold POWER 10 s at power-on, release, press POWER again within 5 s.

Files: sdcard/ (the card for the install from ICOM's firmware: recovery.dat + IC-705/OPEN705_20261223v01_EU.dat),
OPEN705_20261223v01_EU.dat (step 1, for ICOM's updater), OPEN705_20261223v01_UPD.dat (step 2 = recovery.dat; alone it
updates a radio that already runs open705 with bootloader 0.7: card root as recovery.dat, bootloader menu item 2), the
same for Japanese radios (_JA, sdcard_JA/), MD5SUMS / SHA256SUMS, README.txt (technical details), NOTICE.txt,
LICENSE-GPL-3.txt.
