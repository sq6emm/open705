open705 20261217v01 - TEST RELEASE for an ICOM IC-705 running ICOM firmware 1.40 or 1.41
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
1. Copy  OPEN705_20261217v01.dat  into the folder  IC-705  on the card (the folder where ICOM's updater looks).
   Also copy the content of the folder  sdcard/  of this release to the card ROOT (the file recovery.dat: the repair
   file if anything is interrupted).
2. On the radio: MENU > SET > SD Card > Firmware Update.
   Two warning pages: scroll, YES. "Make a backup on the SD Card first?": as you like.
   In the file list choose  OPEN705_20261217v01 , then HOLD the YES button on "Do you want to start updating?"
   (a short tap does nothing). ICOM's updater shows "Updating MAIN CPU firmware" and restarts.
3. The radio then starts the open705 installer by itself: screen with steps 1-7, LED blinking fast = do NOT switch
   off. It writes the open sub-CPU firmware (about 30 s) and the open705 firmware, then restarts into open705.
   The installer's log is on the card:  \OPEN705\INSTALL.TXT .
Tested on the emulator with ICOM 1.41's real updater (install, way back to ICOM, install again, update).

After the installation - good to know
-------------------------------------
* TRANSMIT IS ENABLED AT POWER-ON in this test release. Have an antenna or a dummy load connected before you press
  PTT or touch "TX" (top right corner: tap = transmit on / off, hold = TUNE carrier).
  MENU > Receiver > TX enable = off disables it until the next power-on. Transmit time-out: 180 s.
* Keys: MENU opens the menu; M.SCOPE: scope; M.SCOPE held: the DIGI decoder screen (FT8 / FT4 / WSPR / JT / Q65 /
  PI4 / CW; MODE cycles the decoder, BAND steps the band); AF/RF-SQL held: MUTE.
* All settings are in MENU and are stored in the radio (also WLAN and Bluetooth). Text fields use a touch keyboard.
* WLAN: MENU > WLAN, Mode "station" (Search networks, pick one, password) or "access point" (SSID "IC-705",
  address 192.168.59.1). TCP port 50705: CI-V (hamlib model 3085) and the open705 API; read only unless
  "TCP control" is on.
* USB: two serial ports - the service console (115200 8N1: ver, status, log, help) and CI-V / API.
* Bluetooth: CI-V over the serial profile; headsets (HFP) under MENU > Bluetooth > Headset - headset audio works,
  headset PTT and mic gain are new and experimental.
* Battery charging (new in this release, so far tested on the emulator only): while the radio is switched ON;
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

Files: OPEN705_20261217v01.dat (install from ICOM's firmware), OPEN705_20261217v01_UPD.dat (update a radio that
already runs open705 with bootloader 0.3: card root as recovery.dat, bootloader menu item 2), sdcard/recovery.dat
(the same file), MD5SUMS / SHA256SUMS, README.txt (technical details), NOTICE.txt, LICENSE-GPL-3.txt.
