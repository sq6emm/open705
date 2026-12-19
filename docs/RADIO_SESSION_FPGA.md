# Radio session 2026-12-19: the unified FPGA / IF-DSP firmware 20261219v07

One firmware with ONE FPGA image and ONE IF-DSP program for every FPGA / DSP-dependent feature built on 2026-12-19:
WFM + RDS, the wide IQ stream (96 / 192 / 384 kS/s) and wide transmit samples, DVB-S receive with H.264 pictures (DATV),
the DV-DSP (C5517) coprocessor, and (DSP only, no screen yet) the PMR446 receive tone squelch. **Antenna connected,
receive only**, unless the owner decides otherwise at the radio (then only into the dummy load / Siglent, step 9).

| Item | Value |
|---|---|
| Firmware (radio image) | `out/fw/OPEN705_20261219v07.FWM` of branch `worktree-agent-a183743e59f06f14f`, md5 02f9ef2c6ef6ae18683c89cce11be815 (source id e87b2a5cddb4), 1 842 524 bytes (image 88 %, BSS 87 % of 2 MiB) |
| FPGA (built in) | **OWN22AT** 396 896 bytes, crc32 **9565d86d**, VERSION **46441708** (`fpga/STATUS.md`) |
| IF-DSP (built in) | **25W** 131 424 bytes, crc32 **c6861a06** (25U + `src/wide.inc` + the tone squelch 7E 0B) |
| DV-DSP program (built in) | O705DV13.BIN 2 874 bytes, crc32 b9f8ed31 (program 1.3: 122.8 MHz, replies start A5 5A; dvdsp.c of DV branch e21661f: link capped at 8 Mbit/s + retry - radio run 4 there: boot 212 ms, 0 errors up to 8 Mbit/s) |
| Rollback | `out/install_v48.FWM` in the main checkout (/data/claude/open705) = fw 20261218v48 (OWN19T + 25U) |

New against v48 on the wire: the DV boot buffer words are now **AD / AE** (they were AB / AC in OWN21E, which the wide IQ
path also used). The DV agent's `docs/DVDSP.md` 7.3 / 7.5 still speak of OWN21E (VERSION 46441608): with this image `dvdsp diag` shows 46441708.

Everything this session runs is in the firmware image in flash (FPGA, IF-DSP and DV-DSP programs, the H.264 module compressed inside it): nothing is loaded from the SD card (owner rule 2026-12-19: no application code on the card); the card is only the install medium.

Write down for every step: time, what was shown, the console answer (copy the text), and the supply current where asked.

## 0. Before

1. Bench supply on, note the idle current with the radio OFF (should be ~0).
2. Speaker volume moderate (the radio starts unmuted). Antenna on the HF/50 MHz socket for steps 3-4, the V/UHF one for 5-6
   (as for the v48 reference readings).
3. The rollback file `out/install_v48.FWM` is on the card or ready to copy (section 11).

## 1. Install

Install `OPEN705_20261219v07.FWM` the way v48 was installed (single firmware-main: card root `\recovery.dat` + bootloader
menu item 2, or `fwinstall` on the bootloader console). Only firmware-main changes; bootloader and sub-CPU stay.

## 2. Boot log: image names and CRCs

After the splash, on the product console (`log` / the boot log):

- `rx: images: open705 FPGA OWN22AT 396896 bytes crc32 9565d86d, open705 IF-DSP 25W 131424 bytes crc32 c6861a06 (built in, checked)`
- `rx: codec board variant: ...` as before (the owner's radio: the AK4951 straps 1 / 1).
- `ver`: fw 20261219v07 and its source id.
- `dvdsp diag` (reads the FPGA debug words over A9, the DV-DSP stays in reset): "VERSION **46441708**" = OWN22A.
- If the images line names anything else, or the receiver does not start ("HELD", no audio, no S-meter): stop, copy the log,
  roll back (section 11).

## 3. HF receive (S-meter as before)

v48 reference (owner's antenna, same day): 7.074 MHz noise **-105 dBm**, 14.074 MHz signals **~-90 dBm**.

1. 7.074 USB: S-meter / dBm reading on the noise; audio normal (FT8 tones audible in the evening).
2. 14.074 USB: readings on the FT8 signals.
3. Waterfall / scope: normal spans 48 kHz and a wide span (e.g. 500 kHz) - both draw.
4. Expected: same readings as v48 within 1-2 dB (nothing in the narrow receive path changed; the FPGA's receive DDC is the
   OWN19T one, the IF-DSP's receive code is 25U's).

## 4. VHF / UHF receive

v48 reference: 145.500 MHz **~-86 dBm**.

1. 145.500 FM: reading, squelch opens and closes as before.
2. 433.500 FM (or a local repeater / PMR-adjacent channel): reading; note it (no v48 reference).
3. FM audio clean (no rasp) at 145 and 433 MHz.

## 5. WFM broadcast + RDS

1. MODE WFM, tune a strong local FM broadcast station (88-108 MHz).
2. Audio clean, stereo not expected (mono WFM).
3. Home screen B: within ~10 s the two rows right of the S-meter show the station name (PS) and RadioText.
4. Console `rds`: PI, PTY, PS, RT, CT (clock time), `blocks good / bad`, eye in dB. Copy the whole answer.
5. Retune to a second station: the old name disappears, the new one comes ("rds: retuned ...").
6. If no RDS: `rds` output + the station frequency; the audio must still be fine (RDS uses its own FPGA path).

## 6. Wide IQ stream (`iqw`)

Receiver running on any band (e.g. back on 7.074 USB):

1. `iqw` -> closed.
2. `iqw open 1` (96 kS/s 16 bit): "open"; `iqw stat` twice a few seconds apart: frames / samples rising, 0 lost, marker seen.
3. `iqw check` (pattern or level check as the console prints it); `iqw close` -> closed; the scope / audio carry on.
4. Same for `iqw open 2` (192 kS/s) and `iqw open 3` (384 kS/s 8 bit), each closed again.
5. While a stream is open the panorama stays on the narrow spans (by design); after `iqw close` the wide spans work again.
6. A refusal "no marker" means the FPGA or DSP did not route the stream: copy `iqw stat` + `dvdsp diag`.

## 7. DV-DSP coprocessor (`dvdsp`) and supply current

The owner's bench supply reads 232-241 mA of jitter in receive: **average 30 s per state** (read the display every few
seconds and average, or use its averaging) and write the figure down.

1. `dvdsp status` -> off. **Current A (DV-DSP in reset)**, 30 s.
2. `dvdsp diag` -> VERSION **46441708**, route, RBT_CK_DV rises 0 after a cold start.
3. `dvdsp on`. Expected: "up: 'open705-dv 1.3 20261219' ... (verified in the FPGA)" and "REQ start signature: H@~200ms L@+1ms
   H@+4ms". If the console shows nothing: `dvdsp last` (and `log`). Otherwise the answer names the stage ("never started" / "stuck before the PLL lock wait" / "died at the switch to
   the PLL" / "alive at the PLL clock, stuck after it" / "blink code N"): copy it and a `dvdsp diag`, then `dvdsp off`.
4. If up: **Current B (DV-DSP idle, running)**, 30 s.
5. `dvdsp ping` (round trip), `dvdsp bench 4096 20` (radio run 4 on the DV branch: ~190 kB/s, 0 errors at 8 Mbit/s; the rate is capped at 8).
6. `dvdsp busy 15000` -> **Current C (DV-DSP busy, MAC loop)** during the 15 s; then `dvdsp status`: about 1.84e9 cycles in
   about 15000 ms (= 122.8 MHz).
7. `dvdsp sleep` -> **Current D (sleep)**, 30 s; `dvdsp wake`, `dvdsp ping`.
8. `dvdsp off` -> **Current E (reset again)**, 30 s - should match A.
9. Receive audio and S-meter unchanged through all of it.

## 8. DATV (only if a DVB-S transmitter is available)

Only with a DVB-S (RB-TV) signal on the air (e.g. a local amateur TV transmitter, 2 m / 70 cm, 125-333 kS/s):
MENU > Receiver > "DATV (digital TV) screen", or `datv rx <symbols/s> [12|23|34|56|78]`. Expected: lock flags, MER, the
service name; with H.264 the picture on the screen. `datv stat` / `datv video stat`, then `datv stop`. Without a signal:
skip (the emulator suites cover it).

## 9. TX (only if the owner switches to the dummy load / Siglent)

Transmit only into the 50 W 30 dB pad -> Siglent RF IN (or a dummy load), minimum power first, as on 2026-12-09 .. 12-15.
`tx` refuses unless the running pair is OWN22AT + 25W (9565d86d / c6861a06). Check SSB / CW / FM briefly at minimum power;
the wide transmit-sample path (`AC` word) is NOT part of this session.

## 10. After

`log` copy, `ver`, `dvdsp diag` once more; note anything odd (audio, screen, temperature).

## 11. Rollback

Reinstall **fw 20261218v48**: `out/install_v48.FWM` from the main checkout (/data/claude/open705/out/install_v48.FWM), the same
way as step 1. Its boot log must show `open705 FPGA OWN19T 391842 bytes crc32 de6d816b, open705 IF-DSP 25U 129000 bytes crc32
1f87abe6`. The bootloader and the sub-CPU firmware were not touched by v07, so nothing else needs restoring.
