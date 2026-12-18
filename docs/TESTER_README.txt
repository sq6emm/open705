open705 20261218v24 - TEST RELEASE for an ICOM IC-705 running ICOM firmware 1.40 or 1.41
=====================================================================================

What it is
----------
open705 is an independent, open firmware for the IC-705 (GPL-3, no ICOM code). It replaces ICOM's main firmware,
the sub-CPU firmware and the FPGA / IF-DSP programs with its own. It is EXPERIMENTAL: a test release for people who
want to try it and report what they see. You can go back to ICOM's original firmware at any time (see "Going back").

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

Installing (about 3 minutes)
----------------------------
1. Copy  OPEN705_20261218v24.dat  into the folder  IC-705  on the card (the folder where ICOM's updater looks).
   Also copy the content of the folder  sdcard/  of this release to the card ROOT (the file recovery.dat: the repair
   file if anything is interrupted).
2. On the radio: MENU > SET > SD Card > Firmware Update.
   Two warning pages: scroll, YES. "Make a backup on the SD Card first?": as you like.
   In the file list choose  OPEN705_20261218v24 , then HOLD the YES button on "Do you want to start updating?"
   (a short tap does nothing). ICOM's updater shows "Updating MAIN CPU firmware" and restarts.
3. The radio then starts the open705 installer by itself: screen with steps 1-7, LED blinking fast = do NOT switch
   off. It writes the open sub-CPU firmware (about 30 s) and the open705 firmware, then restarts into open705.
   The installer's log is on the card:  \OPEN705\INSTALL.TXT .
Tested on the emulator with ICOM 1.41's real updater (install, way back to ICOM, install again, update).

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

Updating from v0.3 (bootloader 0.5)
-----------------------------------
The update package (OPEN705_20261218v24_UPD.dat) refuses a radio on bootloader 0.5 before writing anything. Either
update the bootloader first with `blupdate` and OPEN705_BOOTLOADER_0.6_2a2864e62388.bin (steps in README.txt), then
install the update package; or install OPEN705_20261218v24_UPD_WITH_BL06.dat with the token file \OPEN705\ALLOW_BL.TXT
on the card (see README.txt). Both rewrite the bootloader, of which there is one copy: DC supply + charged battery,
and do not switch off while it is written. Installing package A through ICOM's updater (from stock ICOM firmware)
needs none of this.

After the installation - good to know
-------------------------------------
* TRANSMIT IS ENABLED AT POWER-ON in this test release. Have an antenna or a dummy load connected before you press
  PTT or touch "TX" (top right corner: tap = transmit on / off, hold = TUNE carrier).
  MENU > Receiver > TX enable = off disables it until the next power-on. Transmit time-out: 180 s.
* Keys: MENU opens the menu; M.SCOPE: scope; M.SCOPE held: the DIGI decoder screen (FT8 / FT4 / WSPR / JT / Q65 /
  PI4 / CW; MODE opens the decoder menu, BAND steps the band); AF/RF-SQL held: MUTE.
* All settings are in MENU and are stored in the radio (also WLAN and Bluetooth). Text fields use a touch keyboard.
* WLAN: MENU > WLAN, Mode "station" (Search networks, pick one, password) or "access point" (SSID "IC-705",
  address 192.168.59.1). TCP port 50705: CI-V (hamlib model 3085) and the open705 API (control always allowed).
  TCP port 50706: the service console (the same commands as on USB), e.g. `nc <radio address> 50706`.
* USB: two serial ports - the service console (115200 8N1: ver, status, log, help) and CI-V / API.
* Bluetooth: CI-V over the serial profile; headsets (HFP) under MENU > Bluetooth > Headset - headset audio works,
  headset PTT and mic gain are new and experimental.
* SEND jack ([ALC/SEND]): keys an amplifier while transmitting; shorting it to ground transmits; TX delay for amplifier
  relays (MENU > Receiver: SEND output, SEND input, TX delay HF / 50 / 144 / 430 MHz). New, checked in the emulator only.
* Airband: transmit on 108-137 MHz is blocked (MENU > Receiver > Airband TX unlocks it).
* Settings such as frequency, mode and filter are not yet kept over power-off (next on the list).
* Battery charging (so far tested on the emulator only): while the radio is switched ON;
  MENU > System > Charger shows the state. It does not charge while the radio is off.

What to test and how to report
------------------------------
Receive on your bands (S-meter, audio, filters, scope), the digital decoders, transmit into a dummy load (power,
SWR, modulation), WLAN / USB CI-V with your software, the touch screen, charging. Please report what you did, what
you expected and what happened, with the card file \OPEN705\INSTALL.TXT and the output of the console command
`log` (first USB serial port).

Going back to ICOM's firmware
-----------------------------
1. Copy ICOM's 705E141.dat to the card ROOT and rename it to  recovery.dat .
2. Switch the radio on while holding POWER for 3 s (the LED changes from solid to fast) = the open705 bootloader menu.
3. Menu item 3 "Restore ICOM", confirm YES. The bootloader writes ICOM's complete firmware back (about 2 minutes);
   ICOM's firmware then starts and puts its own sub-CPU firmware back by itself. Done: the radio is stock again and
   ICOM's own updater works as before.
Shortcut instead of 2-3: hold POWER 10 s at power-on, release, press POWER again within 5 s.

Files: OPEN705_20261218v24.dat (install from ICOM's firmware), OPEN705_20261218v24_UPD.dat (update a radio that
already runs open705 with bootloader 0.6: card root as recovery.dat, bootloader menu item 2), sdcard/recovery.dat
(the same file), MD5SUMS / SHA256SUMS, README.txt (technical details), NOTICE.txt, LICENSE-GPL-3.txt.
