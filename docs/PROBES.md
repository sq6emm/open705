# Probes: RAM blobs for the first hardware sessions

> **Wording note (2026-12-06):** this document was written when the code that hosts the probes was called the
> "service image (SVC)" and lived in a second flash slot. Read "SVC" / "service image" as **the open705 bootloader**
> and `\SVC\` as `\OPEN705\`; slot A/B and "POWER 5 s" no longer exist (docs/BOOTLOADER.md). The probe descriptions themselves are unchanged.

## Summary

Probes are small programs loaded into RAM by the SVC monitor (`wb` + `go`) that each check one
piece of the radio's hardware under our own code. **No probe writes the flash, the calibration
EEPROMs or the bootloader, and none can key the transmitter.** Status: built and checked
only in emulation, never run on the radio.

UI probes (display, backlight, front panel) - order for the first session:

| Step | Command | What it does | What it switches on |
|---|---|---|---|
| 1 | `display_id`, `go 0x20100000` | register reads only; proof that the probe environment works on the hardware | nothing |
| 2 | `display_id`, `go 0x20100000 1` | levels of the SCACK/SCRXD lines (is the sub-CPU alive) | input buffers of 5 pins for 2 ms |
| 3 | `display_lcd`, `go 0x20100000 0` | test picture on the LCD (stock VDC5 sequence), **no backlight** | LCD_PWS (P8_15), LCD_ON (P6_7) |
| 4 | `display_lcd`, `go 0x20100000 1` | the same + backlight: frames `FB A4 A4 FE` (sub-CPU wake) and `FC 00 00 LL FE` | as above + SCIF3 link to the sub-CPU |
| 5 | `panel`, `go 0x20100000 0` | touch + [POWER] key, events on the console and the screen | LCD_PWS |
| 6 | `panel`, `go 0x20100000 1` | + link to the sub-CPU (backlight, reports) | as above |
| 7 | `panel`, `go 0x20100000 2` | + **PWRS** (after typing the word `PWRS`): 16 keys, 3 encoders, main dial. **Only after an independent verification of the sub-CPU firmware analysis** (section 0) | switched rails of the whole radio |

Key findings from the schematic and the stock code:

- **A picture on the LCD does not need PWRS.** The LCD and the backlight converter input are powered by a separate
  switch LCD_PWS (P8_15) from the hold rails H3R3V/H5R3V. Steps 1-6 switch on no RF/PA/FPGA/DSP rail,
  so transmitting in them is physically impossible.
- **The backlight is controlled by the sub-CPU (IC901, STM32), not the main CPU** - frames over SCIF3 are needed.
  The sub-CPU firmware has been disassembled: after reset it sleeps (everything off), the frame `FB A4 A4 FE`
  wakes it into mode 2, in which **neither the transmit gate nor the PLL handling runs** - the TXS/VTXS/UTXS lines
  can only rise in mode 0 (frame `FB A1`), which the probe cannot send. The probe sends
  only frames from the allow-list (A4, A3 = back to standby, backlight, report requests,
  stock key-ladder thresholds); everything else is refused in code.
  **Caution, stated plainly:** the statement "mode 2 has no transmit gate" comes from one analysis of the firmware
  image; it has not been independently verified or measured. The state "PWRS on + sub-CPU in
  mode 2" (step 7) **is not a stock state**: in its operate path stock sends `FB A1` a few
  milliseconds after PWRS. Therefore step 7 switches PWRS on only if, in the same run, the sub-CPU
  accepted the A4 frame and answered with the identity `120E00101E00` (the analysed firmware).
- **Touch and [POWER] are read directly by the main CPU** (touch: bit-bang on port 3, chip IC41 powered
  from LCD_PWS). **Keys** go through the sub-CPU (resistor ladders), **encoders and the main dial**
  through main-CPU GPIOs - but their pull-up resistors are on the 3R3V/5VA rail, so they only work
  with PWRS. That is why step 7 is separate and requires confirmation.
- Before PWRS, step 7 sets the pins exactly as the stock port configuration FUN_2011c458 does
  (one common set for all probes: serial bus of the registers/DACs low, RESL low,
  DSP resets low, SCTXS low = no TX request, WLAN/BT off). **The drain supply of the
  final transistors (Q945) is present whenever DC or the battery is connected - regardless
  of PWRS**, and the bias path (IC131 → IC916) has no TXS gate of its own. The PA is therefore protected by: RESL low
  (bias DAC in reset), no DPSTB/DMSTB strobes (the pins stay inputs) and SCTXS low.
  Connect a dummy load for step 7.
- Exit from every probe: the `q` key on the console, [POWER] held for 2 s, or the time limit. The probe
  then switches everything off in reverse order. **Do not hold [POWER] for 5 s or longer:** then the service
  image writes the boot marker and starts the second slot (an SVC function, not a probe function) - release
  the key after 2-3 s. If a probe hangs or crashes, the watchdog resets it after ~0.13 s (all
  pins return to inputs, the rails go down, the bootloader starts the marked slot). No step that can
  switch on PWRS will run without the watchdog (`a2 = 1` → `bad00002`), and with PWRS on the
  watchdog is never stopped: the SD log is written only after the rails are off, and the
  console cannot block the probe.
- **Before a session: enter SVC with the cold T2 toggle** (battery + DC + USB disconnected, LED dark
  + 10 s) - it is the only way that also resets the sub-CPU (which is powered whenever the radio has
  power). After a warm restart the sub-CPU can be in any mode.

Unknowns that only the hardware will settle are in the "Unknowns" section below; each one lists its
symptom and the next step.

---

## 0. Verdict per probe step (after review round 2, 2026-11-20)

Emulation and static review only; nothing here has run on the radio. "Ready" = may be run in the
first hardware session in the order of the session lists below, with the stated precondition.
Precondition for every row: service image entered by the cold T2 toggle; never hold [POWER] 5 s.

| Probe / step | Switches | Verdict | Condition / remaining risk |
|---|---|---|---|
| `display_id` 0, 1 | nothing (PIBC of 5 inputs for 2 ms in step 1) | ready | none |
| `display_lcd` 0 | LCD_PWS, LCD_ON, VDC5 | ready | none |
| `display_lcd` 1 | + sub-CPU link: wake (mode 2), backlight, report requests, standby | ready | no PWRS; a frame broken off mid-way = mandatory power cycle (printed) |
| `panel` 0 | LCD_PWS, touch pins | ready | none |
| `panel` 1 | + sub-CPU link, identity read | ready | as `display_lcd` 1 |
| `panel` 2 | + **PWRS** with the sub-CPU in mode 2 | **only after independent sub-CPU firmware verification** | "PWRS on + sub-CPU mode 2" is not a stock state, and "mode 2 has no TX gate" comes from a single, unverified analysis of the sub-CPU firmware. The code gates (watchdog, wake accepted, identity `120E00101E00` in the same run, SCTXS read low on the pin) are in place and tested, but they do not make that analysis right. Do not run before a second, independent analysis confirms it |
| `fpga_cfg` 0 / `dsp_boot` 0 / step 9 | nothing / clean-up | ready | none |
| `fpga_cfg` 1 | PWRS, IC553 read | ready | dummy load; sub-CPU never addressed |
| `fpga_cfg` 2, 3 | + FPGA configuration | ready | dummy load; DS521 must go dark at CONF_DONE |
| `dsp_boot` 1 | + C5517, SHARC boot, identity words | ready | dummy load; IF-DSP running without parameters (a state stock only passes through); boot loop bounded (B1) |
| `audio_capture` 0-3 | receivers only; boots like `dsp_boot` 1 when needed | ready | as `dsp_boot` 1 when it boots |
| `audio_tone` 1, 2 | + SSIF0 transmitter (left slot only, right slot zero on the wire) | ready | as `dsp_boot` 1 when it boots |
| `audio_tone` 3, `rx_tune` 1-4 | + guarded receive words on the IF-DSP link | ready | as `dsp_boot` 1; what the IF-DSP does with a word is known from the CPU side only (stock order, stock values) |

**Exception (2026-12-13): probe `xipcheck` writes flash** - the scratch block 0xFF0000 only, through the
running bootloader's own `ll_erase` / `ll_program` and its write window, after the word `SCRATCH` is typed.
It is the XIP-after-write experiment of bootloader 0.3's `flash xipcheck` (main/bootloader/core/xipchk.c) for a radio that
still runs bootloader 0.2; built against the kept 0.2 build (`build/stale_bl02_70f2a8882957/probes/xipcheck.bin`).
See docs/BOOTLOADER.md "XIP view after a flash write". Every other probe keeps the rule "never flash".

## 1. How a probe is built, loaded and run (all probes)

A probe is a directory `main/probes/<name>/` with a `probe.mk` and C sources. `scripts/build.sh` (Docker on the
build host) links each one with `main/probes/common/` to `build/probes/<name>.bin`, load and entry address
`0x20100000` (start of the monitor's user RAM). A probe is tied to the SVC build it was compiled
with: at entry it compares a CRC-32 of the service image's read-only part with the value recorded at
build time and returns `bad00001` without touching anything if they differ. **Build the image and
the probes together and install that image.**

On the PC (after copying `build/probes/*.bin` from the build host):

    tools/gdbtool/svc705.py put display_id.bin 0x20100000     # upload, CRC-checked by the monitor
    tools/gdbtool/svc705.py console                           # Ctrl-] quits
    svc> go 0x20100000 <a0> <a1> <a2> <a3>

| Argument | Meaning |
|---|---|
| `a0` | step / mode of the probe (0 = its safest step) |
| `a1` | time limit in seconds (0 = the probe's default) |
| `a2` | options; bit 0 (value 1) = do not start the hardware watchdog |
| `a3` | probe-specific |

**Precondition for every session: enter the service image by the cold T2 toggle** (battery, DC and
USB removed, LED dark + 10 s; `docs/INSTALL.md`). That is the only start that also power-cycles the
sub-CPU IC901, which is on the hold rail and keeps its mode (and whatever a previous run or the
stock firmware left in it) across every reset of the main CPU, also across a watchdog reset.

**Service image 1.1 and probes.** The image now shows its own boot screen: LCD on, sub-CPU in mode 2,
backlight 40 (`docs/INSTALL.md` section 3a). `go` (and gdb `continue` / `step`) switches all of that
off before the uploaded code gets control - backlight 0, `FB A3 A3 FE`, LCD power off, pins released,
logged as `display: off (uploaded code starts ...)` - so every probe still starts from the state it
was written for, and the PWRS steps do not run with a sub-CPU the image left awake (one exception: after `a frame broke
off mid-way` in the log no exit frame can be sent - power-cycle the radio before any probe, as the log says). After the probe
the screen stays off; `display on` brings it back. Tested: `emu/uimodel/test_display.py` (`go`).
The frame buffer of the image is in its own bss (`disp_fb`), not at the probes' 0x20900000.

A probe runs only at its link address: loaded anywhere else, its first instructions compare the
running address with the linked one and return `bad00002` before a single absolute access. It also
checks the clock tree (FRQCR 7035, FRQCR2 0001: P1 = 64 MHz is behind every bit rate) and returns
`bad00004` with nothing touched if it differs (`display_id` is exempt: it reports the value).

Every probe prints `probe <name> build <id>: start ...` (the id is a hash of the probe sources) and `probe <name>: end, result <code> (...), stopped by: <reason>`,
then the monitor prints `=RET r0=<code> r1=<address of the probe's RAM log>`. Those two lines also go
to `\SVC\LOG.TXT`. Result codes: `00000000` ok, `bad00001` wrong SVC build, `bad00002` bad argument,
`bad00003` confirmation not given, `bad00004` a hardware check failed (see the lines above it).

Ways out, always available: `q`, ESC or Ctrl-C on the console; [POWER] held 2 s; the time limit. In
all three cases the probe runs its own clean-up (everything off in reverse order, pins back to
inputs; VDC5 keeps its module clock and register values, with the panel clock off) and returns to `svc>`.

**Do not keep [POWER] pressed for 5 s.** The probe leaves at 2 s, but the key is still the service
image's own exit: if it is still held 5 s after it was pressed, the service image writes the boot
marker (main flash) and resets into the other slot when the key is released. To end a probe with
the key: hold it for 2-3 s and let go. `q` has no such side effect.

Watchdog: while probe code runs, the on-chip WDT is armed (P0/16384, about 131 ms, overflow =
internal reset; register values of the stock reset routine FUN_200780b4). A probe that hangs is
reset: all port pins become inputs, so every rail the probe had switched on drops, and the boot
stage starts the marked slot again. A CPU fault inside a probe is reported by the monitor
(`FAULT ... in uploaded code`, possibly cut short) and followed by the same reset 0.13 s later.
Rule in the probe code: the watchdog is fed only from waits that have their own bound (time or
count).

Two service-image calls can block for longer than the watchdog period: a line to the SD log, and a
console write when the host does not read (the service image gives up after 0.5 s). How the runtime
(`main/probes/common/probe.c`) deals with them depends on PWRS:

- **PWRS off:** the watchdog is stopped around those two calls. A fault or stall inside them is
  then not covered - with no switched rail on.
- **PWRS on** (from just before `rails_pwrs_on()` raises the pin until it is low again): the
  watchdog is **never stopped**. Lines for the SD log are kept in RAM (with their time, `@<ms>`)
  and written after the rails are off. A console line is written only when it fits into the
  service image's transmit queue as a whole - then the call cannot wait; otherwise the line is
  skipped on the console, counted (`(N console lines were skipped ...)` after the rails are off)
  and still in the RAM log. Any stall or fault therefore ends in the watchdog reset = rails off.

`a2 = 1` (no watchdog) exists for the case that the watchdog itself misbehaves on hardware. **Every
step that can switch PWRS refuses it** (`bad00002`, nothing switched): `panel` 2, `fpga_cfg` 1-3,
`dsp_boot` 1, and the audio / rx probes when they would have to boot the FPGA / DSPs. The time limit
is capped at 600 s while PWRS is on. `display_id` switches nothing and always runs without the
watchdog, so that a fault in it is reported in full.

Shared code in `main/probes/common/`: `probe.h` (runtime), `lcd.h` (LCD + frame-buffer text), `subcpu.h`
(sub-CPU link with a frame allow-list), `rails.h` (PWRS with the one stock idle pin set that every
PWRS step of every probe uses).

---

## 2. UI probes: display, backlight, front panel

Scope: `main/probes/display_id`, `main/probes/display_lcd`, `main/probes/panel`, models and tests in `emu/uimodel/`.
Sources: `IC-705_SM.pdf` ("SM pNN" = PDF page) and the stock application E 1.40 (function addresses
are RAM addresses of the main image).

### 2.1 Hardware facts

| Item | Fact | Source |
|---|---|---|
| LCD supply | `LCD_PWS` = P8_15, high = on (R17 100k pull-down). Q11/Q13 switch H3R3V to LCD3R3V (panel VDD, touch controller IC41, light sensor); Q12/Q14 switch H5R3V to the input of the backlight boost IC21. Both are hold rails: **no PWRS needed** | SM p78, p80, p85; stock P8 = 0x8000 / PM8 = 0x3FFF in FUN_2011c458 |
| Panel on | `LCD_ON` = P6_7 = panel DISP, high = on (R22 100k pull-down) | SM p78, p85; stock PSR6 = 0x00800080 in FUN_201995bc |
| Pixel bus | 16-bit RGB565, parallel: P6_8..15 (B3..B7, G2..G4), P10_8..15 (R7..R3, G7..G5), P11_12..15 (DE, HSYNC, VSYNC, CLK). No reset pin, no SPI/I2C to the panel | SM p78, p85; stock pin writes in FUN_201995bc |
| Panel module | DS1 M9-2367TXW-1; resolution not in the manual. Stock programs 480 x 272 active in 531 x 288, panel clock P1/7 = 9.14 MHz (59.8 Hz) | SM parts list; stock FUN_2019971c, FUN_20199058 |
| VDC5 | channel 0, graphics layer 2, RGB565, stride 960, read swap 6; stock frame buffer 0x208AE000 | stock FUN_2019971c / FUN_20199058 / FUN_2019931c (run in the emulator, `emu/uimodel/stockref.py`) |
| Backlight | IC21 TPS61160A, CTRL = `BKLV` (R91 100k pull-down) = **sub-CPU IC901 pin PA15** (TIM2 PWM, 38.5 kHz, duty = level / 416). No main-CPU pin can switch it | SM p78, p86; sub-CPU firmware 0x080049C6 |
| Backlight command | command struct bytes 0-1 of the sub-CPU = level, big-endian, 0 (off) .. 100. The probe sends both bytes: `FC 00 00 LL FE`; stock sends only the bytes that changed (level 40 from 0: `FC 01 28 FE`, composed by the stock code in the emulator) | stock FUN_20061bfc, FUN_20121c88 |
| Sub-CPU | STM32L051 on H3R3V (hold rail): powered whenever the radio has power. NRST = `SCRES` = P10_7 with a 10k pull-up. It owns BKLV, the 16 front keys, **TXS / VTXS / UTXS** (PC6/7/8, each pulled down), the PLL bus and metering ADCs | SM p86 |
| Sub-CPU modes | after reset: **standby** (STOP mode, all outputs low, backlight 0 %, frames stored but not applied). `FB A4 A4 FE` -> **mode 2**: backlight, key scan and reports work; the transmit gate and the PLL/FPGA handler do not run. `FB A1 A1 FE` -> mode 0 (transmit gate + PLL armed). `FB A3 A3 FE` -> standby. `FB A2 A2 FE` (mode 0 only) -> firmware updater. **Source: one analysis of the firmware image, not verified independently, not measured** | sub-CPU application ("aux2" of 705E140.dat) 0x0800220C, 0x08004138, 0x08004276 |
| What stock sends | A4 in its start-up / stand-by path only (FUN_20120bdc, from FUN_20121d5c, FUN_20078644, FUN_200788c4). In its **operate path it sends `FB A1`** (FUN_20120960(0) through FUN_20120b50, called from FUN_2007b168 / FUN_2006c2bc) a few milliseconds after PWRS went high, not A4 first. **"PWRS on with the sub-CPU in mode 2" is therefore not a stock state** | stock decompilation |
| What can raise TXS/VTXS/UTXS | only all of: mode 0, command byte 0x0D bit 0 (PLL init), a frequency in bytes 6..0x0A, byte 0x0B bit 0, and SCTXS (main P4_9) high | sub-CPU firmware 0x0800361E, 0x080035AC |
| Sub-CPU link | SCIF3 clock-synchronous, main = clock master, 2 Mbit/s (SCSMR 0x80, SCBRR 7). SCSCK P5_2, SCTXD P5_3, SCRXD P5_4, SCTRG P7_11 (request, idle high), SCACK P7_9 (ready). Frames `FC <offset> <data> FE`, bytes >= FB escaped as `FF 0x`; commands `FB cc cc FE` | SM p85, p86; stock FUN_20120ec4, FUN_2006b350, FUN_2006b4e8, FUN_2012081c |
| Touch | 4-wire resistive panel on IC41 (UC6528, ADS7846-style), read by the **main CPU** with bit-banged GPIO: TWCS P3_10, TWDCLC P3_4, TWDTX P3_5, TWDRX P3_6, TWBUSY P3_11, TWPIRQ P3_12 (0 = touched). Commands 0xD0 (X), 0x90 (Y), 12 bit. IC41 is on LCD3R3V | SM p78, p85; stock FUN_2008f5c4, FUN_2008e524 |
| Touch calibration | stock defaults 0xE76/0x19D (X), 0xD09/0x28B (Y), both axes inverted; per-radio values live in the EEPROM (not read by the probes) | stock 0x20380474, FUN_2008d4f8 |
| [POWER] | P8_7, direct GPIO, 0 = pressed | SM p78; stock FUN_2008b064 |
| Front keys | 16 keys on resistor ladders KI0..KI3 + XFC into the sub-CPU; report bytes 0x33/0x34, 1 = pressed. Ladder pull-ups R901..R904 are on **3R3V (PWRS)**. The sub-CPU decodes a ladder only after the main CPU has sent the thresholds `E6 CC B9 8D 74 48 35 19` (command bytes 0x0E..0x15); raw ladder values are in report bytes 0x1F..0x26 | SM p78, p86; stock table 0x202da0a6, thresholds FUN_201211b4 (0x20121220..), sub-CPU 0x08004714 |
| Small encoders | DIAL-A P8_0/1, DIAL-B P8_8/9, DIAL-C P8_10/11, direct GPIO; pull-ups R142..R147 on **3R3V (PWRS)** | SM p78, p80, p85; stock FUN_2008e2f0 |
| Main dial | P10_0/1 into MTU2 channel 1 phase counting (TMDR_1 = 4, TCNT_1 = count); encoder powered from **5VA (PWRS)** | SM p78, p80; stock FUN_2008cd54 |
| PWRS | P7_15, R806 100k pull-down. Enables 5R3V, 5VA, 3R3V, 3R3VA (IC351), 2R8VA (IC353), 1R2V, 1R8V, REF3R3V, IC417, the FPGA rails and the PA unit's 5 V regulator IC151. **Not switched by PWRS: the drain supply of the final transistors (Q945), live whenever DC or the battery is connected** | SM p80-p83, p85, p94 |

Key bits (report byte 0x33 bit 0..7, then 0x34 bit 0..7): PBT push, MULTI push, RIT/dTX, MENU,
AF/RF-SQL push, CALL/DR, VOX/BK-IN, FUNCTION, M.SCOPE, QUICK, EXIT, SPEECH/LOCK, AUTOTUNE/RX>CS, SCAN,
MPAD, XFC.

### 2.2 What each rail or line powers, and why no step can transmit

| Switched on by | Powers | RF-relevant? |
|---|---|---|
| `LCD_PWS` (display_lcd 0-1, panel 0-2) | LCD logic, touch controller, light sensor, backlight boost input | no |
| `LCD_ON` | panel DISP pin | no |
| SCIF3 link to the sub-CPU (display_lcd 1, panel 1-2) | nothing; it is a data link to a chip that is always powered | indirectly: the sub-CPU drives TXS/VTXS/UTXS. See below |
| `PWRS` (panel step 2 only, typed confirmation) | RF unit supply, PA-unit 5 V regulator (bias op-amps, pre-driver switch), FPGA, IF-DSP, DV-DSP, codec, reference oscillator, DACs, encoder and key pull-ups | yes: this is the supply of the whole signal path |

Why the transmitter cannot be keyed:

1. Steps without PWRS: the PA unit's 5 V regulator IC151 (enable = PWRS), the pre-driver supply
   switch Q916, the bias op-amps IC916, the FPGA and both DSPs have no supply (SM p80, p93, p94).
   Whatever the sub-CPU did with TXS, there is no RF source and no bias. (The drain supply of the
   final transistors Q945 is present all the same - it does not depend on PWRS; without bias and
   drive nothing flows.)
   With PWRS on, the supply argument is gone and the bias path IC131 (bias DAC) -> IC916 has no TXS
   gate of its own. What protects the PA then: **RESL low** (bias DAC in reset), **DPSTB / DMSTB
   never strobed** (the pins stay inputs, as stock has them at that point) and **SCTXS low**.
2. The sub-CPU is only ever put into its mode 2 (`FB A4`), in which its firmware does not run the
   transmit gate at all; TXS/VTXS/UTXS need mode 0 (`FB A1`) plus four further conditions (table
   above). `sub_tx()` in `main/probes/common/subcpu.c` transmits only: `FB A4 A4 FE`, `FB A3 A3 FE`,
   `FC 00 00 LL FE` (LL <= 100, the stock maximum), `FC 0B 0C FE`, `FC 0C 3F FE`, `FC 0D 02 FE`
   (report requests with the TX-request and PLL-init bits zero) and `FC 0E E6 CC B9 8D 74 48 35 19 FE`
   (stock key thresholds). Everything else is refused in code: `FB A1`, `FB A2`, command bytes
   2..0x0A (LED/BT lines, IF offset, frequency) and any other value. The emulator's sub-CPU model
   flags any other frame as a test failure.
   The identity request: stock asks with command byte 0x0D = `03` inside a whole-struct frame
   (FUN_201211b4); bit 0 of that value is the PLL-init bit, which no probe sends, so only the
   identity bit goes out (`02`). The earlier `FC 0D 0A FE` also set bit 3 (raw key-ladder values),
   a bit stock never sets: removed, and with it the raw ladder read-out.
   Honest limits of this point: the mode-2 statement is one analysis (see the table), and with PWRS
   on the sub-CPU is in a mode stock does not combine with PWRS.
3. Panel step 2 (PWRS). Two gates first: the step refuses to run without the watchdog, and it
   raises PWRS only if, **in the same run**, the wake frame was accepted and the sub-CPU answered
   the identity request with `120E00101E00` - otherwise `PWRS REFUSED`, `bad00004`, nothing on the
   switched rails touched. Then `rails_pwrs_on()` drives the ONE stock idle pin set that all probes
   share (table in `main/probes/common/rails.h`, each level = what the stock port set-up FUN_2011c458
   writes): MDAT, MCK, RFSTB, PASTB low (serial bus of all shift registers and DACs idle), RESL low
   (bias DAC and RF/PA logic in reset), DRESD, DRESDD, DSP_PD low (DSPs in reset), nCONFIG low
   (FPGA in reset), SCTXS low (no TX request; read back on the pin - if it does not read low, PWRS
   is refused), TRAS low (SEND output idle), RXS/VRXS/URXS low, WLAN and Bluetooth power / reset
   low, the DSP link pins at their stock idle levels, P1_2..5 and PSC high as stock has them, PSVS
   high together with PWRS. The FPGA stays unconfigured and the DSPs stay in reset: no RF is
   generated anywhere.
4. Never driven by any UI probe (the emulator fails a test if one is): SCRES, the EEPROM I2C pins
   (P1_0/1), DMSTB/DPSTB, HIZS, the GPS power and reset pins, the battery data lines, the
   serial-flash pins. Driven only at their stock idle level, and only by the PWRS step: the WLAN /
   BT power and reset pins (low), P1_2..5 (high = released; a static level, never clocked) and PSC
   (high). The probes contain no RIIC, RSPI or SPIBSC access at all.

Residual risk in panel step 2, stated plainly: the statements about the sub-CPU come from ONE
reading and emulation of its firmware image as shipped in 705E140.dat. They were not verified by a
second, independent analysis and not by a measurement. The identity check makes sure the radio's
sub-CPU reports the analysed version; it does not make the analysis right. And the combination
"PWRS on + sub-CPU in mode 2" does not occur in stock operation (stock sends `FB A1` within
milliseconds of PWRS). Each TX line has a pull-down, the bias DAC is in reset and its strobes are
inputs - those hold independently of the sub-CPU. **Dummy load for step 2; watch the supply
current; end at once if the TX LED lights.**

If a frame to the sub-CPU breaks off mid-way (`SCIF3 transmit flag timeout` after the first byte),
the probe sends nothing more in that run - no exit frames either, a following frame could be
appended to the partial one - ends a PWRS run at once and prints `MANDATORY: remove battery + DC +
USB, wait for the dark LED + 10 s`. Do exactly that before anything else (also before starting the
stock firmware).

### 2.3 First session: exact commands

Before: SVC installed and running from slot B, USB console open, external DC supply. Copy
`build/probes/display_id.bin`, `display_lcd.bin`, `panel.bin` to the PC. `<put X>` below means
`tools/gdbtool/svc705.py put X.bin 0x20100000`.

**Step 1 - `display_id`, read only**

    <put display_id>
    svc> go 0x20100000

Expected (values of the emulator; the port table shows what the service image left):

    probe display_id: start a0=0 a1=0 a2=0 a3=0 (limit 20 s, watchdog on)
    == display_id: register snapshot (nothing is changed) ==
    clocks: FRQCR 7035 FRQCR2 0001 (boot stage: 7035 -> CPU 384, P1 64, P0 32 MHz)
    module stop: STBCR3 ff (bit3 MTU2)  STBCR4 ff (bit4 SCIF3)  STBCR9 ff (bit1 VDC5 ch0)
    port   P    PM   PMC  PFC  PFCE PFCAE PIBC PPR
    P7   2000 dfff 0000 0000 0000 0000  0000 2000
    ...
    P 7_15 PWRS    switched rails         input  -  expected: 0 (SVC keeps the radio's RF/PA/DSP rails off)
    P 7_13 UPWS    USB hub rail           OUTPUT 1  expected: 1 (the console you are reading)
    ...
    probe display_id: end, result 00000000 (ok), stopped by: done
    =RET r0=00000000 r1=20101xxx

| Result | Meaning |
|---|---|
| the lines above, `=RET r0=00000000` | the probe runtime works on hardware: entry, SVC binding, console from uploaded code, return (the watchdog is first used in step 3) |
| `=RET r0=bad00001`, no other output | the probe was built against another SVC build: rebuild both, reinstall |
| `FRQCR` not 7035 | the clock tree is not what the probes assume (P1 = 64 MHz is behind the 2 Mbit/s link and the 9.14 MHz panel clock): stop here |
| `FAULT dabt in uploaded code` | a register address aborts on real hardware; the line before it tells which read |

**Step 2 - `display_id` with input levels**

    svc> go 0x20100000 1

Adds:

    == input levels (buffers were on for 2 ms, now restored) ==
    SCACK P7_9 = 1  (1 = sub-CPU IC901 runs and is ready for a request)
    SCRXD P5_4 = 1  (1 = idle; 0 = sub-CPU has a report waiting)
    TWPIRQ P3_12 = 0  TWBUSY P3_11 = 0  TWDRX P3_6 = 0  (touch controller is unpowered now: 0 0 0 expected)

| Result | Meaning |
|---|---|
| SCACK 1, SCRXD 1 | sub-CPU alive and idle: the link steps can be tried |
| SCACK 0 | unexpected: the sub-CPU firmware holds SCACK high in standby. The link steps will report `SCACK (P7_9) not high` and send nothing. Note it and continue with step 3 |
| SCRXD 0 | the sub-CPU already wants to be read; harmless, step 4 reads it |

**Step 3 - `display_lcd` step 0: picture, no backlight**

    <put display_lcd>
    svc> go 0x20100000 0

Expected:

    display_lcd: LCD_PWS (P8_15) on - LCD3R3V + backlight converter input
    display_lcd: VDC5 running, LCD_ON (P6_7) high, frame buffer 20900000
    VDC5: PANEL_CLK 3107 TCON_TIM 01090000 GR2_FLM2 20900000 GR2_FLM6 01df1800 GR2_AB1 00000003
    step 0: no backlight - look at the panel under a strong lamp, at an angle
    picture is on. keys: p = pattern, q = end ([POWER] 2 s also ends)

The picture (`docs/evidence/ui/ui_display_lcd_step1.png` shows it with backlight): eight colour bars
(white, yellow, cyan, green, magenta, red, blue, black), text, red/green/blue/grey ramps with their
names, a one-pixel white frame on all four edges, corner squares red (top left), green (top right),
blue (bottom left), yellow (bottom right). Without backlight a transmissive panel shows it only
faintly under a strong lamp; that is enough to see whether there is a stable picture. It stays for
60 s (or `go 0x20100000 0 300` for 5 minutes); `q` ends.

| Result | Meaning |
|---|---|
| faint stable picture | VDC5, pins, panel timing and LCD power are right |
| `VDC5 sequence stopped at step 3` + `result bad00004` | the module-clock acknowledge (0xFCFE0044 bit 5) did not clear: the stock callback's CPG handshake behaves differently on hardware; nothing else was switched |
| USB drops shortly after `go`, the radio restarts | the watchdog fired (this is the first step that uses it): repeat with `go 0x20100000 0 0 1` (no watchdog) and report which line was the last |
| nothing visible at all | cannot be judged without backlight: go on to step 4 |
| picture rolls, tears or is shifted | panel timing: note what is seen (the frame and the corner squares tell which edge is wrong) |

**Step 4 - `display_lcd` step 1: backlight through the sub-CPU**

    svc> go 0x20100000 1 0 0 40

Expected in addition (values after the colon are those of the emulator's sub-CPU model):

    sub-CPU link open: SCACK 1 SCRXD 1 (1 1 = idle and ready)
    wake frame FB A4 A4 FE: ok
    backlight frame FC 00 00 28 FE: ok
    sub-CPU report: 3 bytes at +33
    sub-CPU key bytes 00 00, status 00
    sub-CPU report: 39 bytes at +00
    sub-CPU identity '120E00101E00' (E 1.40 ships 120E00101E00), matrix .. .. ..
    sub-CPU key ladders raw KI0..KI3: 0 0 0 0 (0 = unpowered: their pull-ups are on the PWRS rail)
    sub-CPU report: 12 bytes at +27
    sub-CPU analog: ALC . VDL . THML . BTSENC . VIN ... TEMP ... (10-bit raw)

`+` and `-` change the level in steps of 10 (0..100; 100 = 24 % PWM duty = the stock maximum). At the
end the probe sends level 0 and `FB A3 A3 FE` (sub-CPU back to standby, its state after reset).

| Result | Meaning |
|---|---|
| screen lights up with the test picture, reports printed | LCD + backlight + sub-CPU link work. Check: colours in the named order (if red and blue are swapped or the ramps are banded, the colour/byte order differs), white frame visible on all four edges |
| `wake frame ...: SCACK (P7_9) not high` | the sub-CPU did not signal ready; nothing was sent. See step 2 |
| `...: SCACK did not go low after SCTRG` | the sub-CPU did not answer the request line within 16 ms (its firmware answers from STOP mode on the SCTRG edge) |
| frames `ok`, `no report from the sub-CPU`, dark | bytes go out but the sub-CPU does not act on them: clock polarity/phase or bit order of the link (the sub-CPU's SPI is CPOL 1, CPHA 1, LSB first). `result bad00004` |
| reports printed, but dark | the sub-CPU is in mode 2 and has the level; the fault is between its PA15 and the LED string (or the level is too low to see: press `+`) |
| identity other than `120E00101E00` | another sub-CPU firmware version than the one analysed: stop before step 7 and report |
| picture mirrored or upside down | note it; the scan direction is a panel property the stock code may compensate in drawing |

**Step 5 - `panel` step 0: touch and [POWER]**

    <put panel>
    svc> go 0x20100000 0

    panel: LCD_PWS on, picture running, touch controller pins ready (PENIRQ 1)
    running: touch the screen; q = end
    EV touch down raw 2824 2846 -> x 100 y 50
    EV touch up
    EV [POWER] pressed
    EV [POWER] released

Touch the four corners and the centre. The probe prints the raw 12-bit pair and the position from
the stock default calibration, and draws a magenta dot there (visible when the backlight is on:
steps 6, 7).

| Result | Meaning |
|---|---|
| `touch down raw X Y` with X, Y changing with the finger position | touch controller, pins and bit-bang protocol work |
| x/y a few tens of pixels off | expected: the per-radio calibration (EEPROM) is not used |
| x or y runs the wrong way | axis orientation differs from the stock default mapping in `touch_to_screen()` |
| `(no BUSY pulse)` after an event | IC41 does not pulse BUSY as an ADS7846 does; the values may still be right |
| raw values 0 0 or 4095 4095 | the controller does not answer: supply (LCD_PWS) or the pin assignment |
| no `touch down` at all | TWPIRQ never goes low: no pull-up on the line inside IC41 with this command set, or wrong pin |

**Step 6 - `panel` step 1: with the sub-CPU link**

    svc> go 0x20100000 1 0 0 40

Adds the wake frame, the backlight, one identity request (`FC 0D 02 FE`) and report polling (analog
values, key bytes in turn, twice a second):

    sub-CPU identity '120E00101E00' (analysed firmware: 120E00101E00)
    EV sub-CPU report 3 bytes at +33, key bytes 00 00

Note the identity: panel step 2 refuses PWRS unless it is exactly `120E00101E00`.
The key ladders are not powered in this step: key bytes 00 00 (the thresholds are
not sent in this step, otherwise unpowered ladders would decode as four held keys), and pressing
keys does nothing. That is expected. The touch dots are now visible.

**Step 7 - `panel` step 2: PWRS, keys, encoders, main dial**

**Not in the first session: only after an independent verification of the sub-CPU firmware
analysis (section 0).** When that is done: connect a dummy load. The step reads the identity again in
the same run and raises PWRS only after the wake frame was accepted and the answer is
`120E00101E00`. Then:

    svc> go 0x20100000 2 0 0 40
    Type PWRS + Enter within 30 s:  PWRS

    panel: switching PWRS ON now (control pins in the stock idle state first)
    panel: PWRS ON (switched rails up, control pins in the stock idle state)
    key-ladder thresholds (stock E6 CC B9 8D 74 48 35 19): ok
    EV key MENU pressed
    EV key MENU released
    EV DIAL-A (P8_0/1) + -> 1
    EV main dial 7 -> count 7

Press every key once, turn each knob both ways, turn the main dial. The screen shows the counters.
`q` ends: PWRS goes off first, the pins are released 100 ms later.

| Result | Meaning |
|---|---|
| key events with the right names | key path through the sub-CPU works; a wrong name = the bit table differs |
| no `key` event for any key with PWRS on | the 3R3V rail did not come up, or the sub-CPU does not decode the ladders: stop. (The raw ladder read-out needed command bit 3, which stock never sets: removed) |
| a knob counts 4 per detent, or direction reversed | encoder resolution / phase: note it per knob |
| `main dial` events | MTU2 phase counting on P10_0/1 works |
| current draw on the DC supply rises by more than the stock receive current, PA heatsink warms up, TX LED lights | **end at once with `q` or pull the DC plug** and report: something on the switched rails is active that should not be |
| relays click when PWRS comes on | note it; RESL low should hold the relay drivers in reset |

After any step, `svc705.py get 0x20900000 261120 fb.bin` and
`python3 emu/uimodel/fb2png.py fb.bin fb.png` give the frame buffer as a PNG (what the panel should
have shown).

### 2.4 Unknowns that only hardware can answer

| # | Unknown | Symptom if the assumption is wrong | Next step |
|---|---|---|---|
| U1 | Link electrical details: clock polarity/phase and bit order of SCIF3 in synchronous mode against the sub-CPU's SPI (CPOL 1, CPHA 1, LSB first), handshake latencies (firmware: SCACK low within one loop pass after SCTRG low; the probe waits 16 ms) | frames `ok` but no reports / `SCACK did not go low` | scope on SCSCK/SCTXD/SCACK |
| U2 | Is the sub-CPU firmware in the radio the analysed one (1.01, identity `120E00101E00`)? Its behaviour (mode 2 without transmit gate, backlight from bytes 0-1) is taken from the image in 705E140.dat | another identity string in step 4, or dark screen with reports | stop before step 7; dump and analyse |
| U3 | Scan direction, colour order and exact position of the picture | mirrored / swapped colours / shifted frame | the test picture is built to show each of these |
| U4 | STBREQ/STBACK pair at 0xFCFE0034 / 0xFCFE0044 (bit 5) as used by the stock VDC5 callback | `VDC5 sequence stopped at step 3` | register dump with `md.b 0xfcfe0030 0x20` |
| U5 | LCD power-down order (the probe's own: DISP low, 40 ms, layer off, clock off, pins released, LCD_PWS off) | a flash or a slowly fading picture at exit | cosmetic; adjust the delays |
| U6 | Touch controller details: BUSY pulse, PENIRQ pull-up, settle time, axis orientation | see step 5 table | adjust `main/probes/panel/touch.c` |
| U7 | Real ladder voltages per key against the stock thresholds; whether a partial write of command bytes 0x0E..0x15 is enough for the key decoder (firmware reading says yes) | `ladder KIn raw` events without `key` events in step 7 | the raw values are printed for exactly this |
| U8 | Encoder count per detent and direction; whether the pull-ups make P8 inputs readable without further set-up | missing or doubled encoder events | adjust the decode table |
| U9 | TXS/VTXS/UTXS really low with the sub-CPU in mode 2 and PWRS on (firmware: outputs low, gate not running) | TX LED / current draw in step 7 | measure TXS (J51-20) with a scope before or during step 7 if in doubt |
| U10 | Current drawn by an unconfigured FPGA and DSPs held in reset for minutes | radio warms up in step 7 | keep step 7 short the first time (`go 0x20100000 2 30`) |
| U11 | Real timing of the watchdog feed (D-cache off) | USB drops, radio restarts during a probe | `a2 = 1`, report the last line printed |

### 2.5 Risk per probe

| Probe / step | Writes | Worst case | Brick / damage |
|---|---|---|---|
| `display_id` 0 | no port, rail or peripheral register (runtime only: USB break-in interrupt masked in the GIC for the run, LED, two lines to the SD log, WDT stopped) | a fault message | none |
| `display_id` 1 | PIBC bits of 5 input pins for 2 ms | as above | none |
| `display_lcd` 0 | LCD_PWS, LCD_ON, LCD pin functions, VDC5, STBCR9 | wrong picture; panel driven with stock timing only | none |
| `display_lcd` 1 | + SCIF3, SCTXD/SCSCK/SCTRG, allow-listed frames (wake, backlight, report requests, standby) | after a crash, or a frame that broke off mid-way, the sub-CPU stays in mode 2 with the backlight level until the mandatory power cycle (the watchdog reset drops LCD_PWS, so the LEDs are off anyway) | none; no RF possible without PWRS (no bias, no RF source). "Mode 2 has no transmit gate" is from one unverified analysis and is not relied on here |
| `panel` 0 | as display_lcd 0 + touch pins | none | none |
| `panel` 1 | as display_lcd 1 | as display_lcd 1 | none |
| `panel` 2 | + PWRS with the stock idle pin state, MTU2 ch1, P8/P10 input set-up, stock key thresholds to the sub-CPU | switched rails on for the run time with FPGA/DSP unconfigured and the sub-CPU in mode 2 (not a stock state); see U9, U10 | **run only after an independent verification of the sub-CPU firmware analysis** (section 0); then: dummy load, end at once if the TX LED lights |

No probe contains code that accesses the SPI flash controller, RIIC (EEPROMs, RTC, charger), RSPI,
the boot stage or slot data; the emulator tests assert that the flash model sees no command during
any probe.

### 2.6 Emulation evidence

`emu/uimodel/` holds register-level models (ports with a safety policy, CPG, watchdog, VDC5 + panel
picture, SCIF3 + sub-CPU, touch controller, encoders, MTU2) and `test_ui.py`. `scripts/run_tests.sh` runs
it after the SVC tests. The stock application from the user's own `inputs/705E140.dat` is used as the
reference in the same harness (`stockfw.py`: its scatter-loader is run, then single stock functions
are called with every register access recorded).

| Test | Proves |
|---|---|
| `stockref` | `main/probes/common/lcd_seq.h` equals a fresh extraction of the stock LCD sequence (166 read-modify-write steps with masks) |
| `id` | display_id step 0 writes no port register except the LED; step 1 only PIBC, restored |
| `lcd0` | VDC5 registers, write order and LCD pin functions identical to stock, for registers resetting to 0 and to all-ones; picture pixels; no sub-CPU contact; everything released |
| `lcd1` | wake, backlight, three reports decoded, level follows + / -, standby frame last; only allow-listed frames |
| `lcdargs` | bad arguments switch nothing; a second run on a VDC5 left configured by the first gives the stock state again; a sub-CPU found already awake is handled |
| `lcddead` | a sub-CPU that never raises SCACK: no byte is clocked out, SCTRG is never driven low, result `bad00004`, clean exit |
| `panel0` | touch conversions 0xD0/0x90 decoded to the pressed position, [POWER] events, exit by [POWER] 2 s |
| `panel1` | link without PWRS: identity read, key bytes 00 00, no phantom keys, backlight 0 + standby at the end |
| `panel2` | PWRS refused without the word, with the word typed before the question, and with `a2 = 1`; with it: the shared stock idle set in place before PWRS, thresholds only after PWRS, keys (decoded by the model with the firmware's threshold rule), encoders, dial; PWRS off before release |
| `panelid` | PWRS refused (`bad00004`, PWRS never on, no idle pin touched) when the sub-CPU reports another identity, no identity, or did not accept the wake frame |
| `txbreak` | a frame that breaks off after its first byte (display_lcd 1, panel 2 with PWRS on): no further frame - no exit frames either - the mandatory power-cycle text, PWRS off at once |
| `wdt` | a hung and a crashed probe are reset within one watchdog period, also with PWRS on (panel 2: rails on until the reset) |
| `mismatch` | wrong SVC build: `bad00001`, nothing touched |
| `stockreplay` | the stock port set-up gives the idle state `rails.c` copies; stock's own transmit/receive routines work against the sub-CPU model; the probe's SCIF3 init and transmit register sequences equal stock's; the frames stock composes (A4, A1, A3, `FC 0C 3F FE`, `FC 02 04 FE`, backlight, the whole struct with the key thresholds) are captured from its DMA buffer; stock's module-stop bits, main-dial set-up and touch command tables (0xD0 / 0x90) equal the probe's |

Evidence of the last run: `docs/evidence/ui/` (`ui_evidence.txt`, `test_ui.txt`, PNGs of the emulated
panel). The models are written from the schematic and the stock code; they do not prove the
hardware. The sub-CPU model follows the disassembly of the sub-CPU's own firmware (modes, backlight,
report groups, key-threshold rule) and the main-CPU side of the protocol.

---

## FPGA / DSP probes: `fpga_cfg`, `dsp_boot`

Background, stock sequences with function addresses and schematic pages, the rail analysis and the
emulation: `docs/DSP_FPGA_BOOT.md`. Shared code: `main/probes/dsp_common/dspfpga.h` (header-only).

**In short:** `fpga_cfg` checks the IC553 flash (read only: ID, headers, region CRCs) and
configures the FPGA with the stock Passive Serial sequence; `dsp_boot` does the same and then starts the C5517
and the SHARC until they answer with their versions. Every step except step 0 switches on the **PWRS** rails - after
the word `PWRS` is typed, and the configuration/boot after a second word (`FPGA` / `DSP`). Nothing is
written (the only flash commands in the code are 0x03 and 0x9F), the transmit request line SCTXS is
held low, nothing is sent to the sub-CPU. Exit: `q`, [POWER] 2 s or the time limit - the probe
itself resets the FPGA/DSPs and switches the rails off. A dummy load is recommended.

### What needs which rail

IC553, the FPGA and both DSPs are all behind PWRS (SM p80, p81, p83, p84): even the JEDEC ID read
needs it. Only step 0 works without. The pin state set before PWRS rises and the reasons why it
cannot transmit are in `docs/DSP_FPGA_BOOT.md` section 4 (it is the state of `main/probes/common/rails.c`
plus: FPGA nCONFIG low, WLAN and Bluetooth power/reset low, SEND output low).

### Steps (`go 0x20100000 <step> <seconds> <options> <a3>`)

| Probe | Step | Words to type | What it does | Switched |
|---|---|---|---|---|
| `fpga_cfg` | 0 | - | pin report (PWRS, nCONFIG, nSTATUS, CONF_DONE, SCEN, resets, HSK0/1, SCTXS) | nothing |
| `fpga_cfg` | 1 | `PWRS` | IC553: JEDEC ID, first 16 bytes of the four regions, CRC-32 + used length of each region (about 2 s) | PWRS for the run |
| `fpga_cfg` | 2 | `PWRS`, `FPGA` | ID + headers, then the stock Passive Serial configuration from IC553 (READ 0x180008, the CPU only clocks); prints CONF_DONE, byte count, CRC of what the flash sent; holds the configured FPGA with a report every 2 s | PWRS, nCONFIG |
| `fpga_cfg` | 3 | `PWRS`, `FPGA` | as 2, bitstream from a RAM image at `<a3>` (default 0x20800000), bit-banged on P4_0/P4_3 with IC553 deselected | PWRS, nCONFIG |
| `dsp_boot` | 0 | - | pin report | nothing |
| `dsp_boot` | 1 | `PWRS`, `DSP` | ID + headers, FPGA configuration, C5517 start + version request on RSPI0, SHARC boot (0x40000 bytes from 0x40008 with HSK0 flow control, HSK1), six identity words on RSPI3; hold with reports | PWRS, nCONFIG, DRESD, DRESDD |
| both | 9 | - | clean-up only: resets asserted, PWRS off, pins back to inputs (e.g. after the monitor's `reset` cut a run short; switches nothing on, so it also runs with options bit 0) | everything off |

`<options>`: bit 0 no watchdog - **refused (`bad00002`) by every step except 0 and 9**; bit 1 no hold
phase; bits 8..23 = time limit in seconds counted from the last typed word (0 = default 60 s / 90 s;
e.g. `0x12c00` = 300 s hold; at most 600 s). The limit cannot run out while the probe waits for a
word (each word has its own 60 s). `dsp_boot` `<a3>`: bit 0 skip the C5517, bit 1 skip the SHARC
(refused with `bad00002` unless options bit 1 is set too: a configured FPGA without the IF-DSP is
not a state to hold), bit 2 skip the identity words.

The SHARC boot loop is bounded on every path: 10 s in total from the first word, at most 0x40000
counted bytes plus 0x4000 words clocked after an HSK0 pause (uncounted, as in the stock ISR), at
most 2 s per HSK0 pause; `q`, [POWER] and the time limit are polled every 256 words and once per
millisecond inside a pause. The watchdog is fed only from those bounded waits. A SHARC that never
lets the stream finish therefore ends with `SHARC NOT started` and the rails off.

### First session, in this order

On the PC, next to the radio's own official file:

    main/probes/dsp_common/dspprobe.py expect 705E140.dat          # what steps 1 and 2 should print
    tools/gdbtool/svc705.py put build/probes/fpga_cfg.bin 0x20100000
    tools/gdbtool/svc705.py console

1. `go 0x20100000 0` - expect `PWRS=off` and all lines 0: proves the probe runs; nothing switched.
2. `go 0x20100000 1`, type `PWRS`. Expect

       IC553 JEDEC ID 9d6015 = IS25LP016D
       IC553 region 0 000000+040000 crc32 7635f2fc used 40000
       IC553 region 1 040000+040000 crc32 71d52029 used 233e4
       IC553 region 2 080000+100000 crc32 330b2fd8 used cd048
       IC553 region 3 180000+080000 crc32 eb7a7e41 used 55294

   (values of 705E 1.40; a radio whose DSP parts were last written by another release shows other
   CRCs for regions 0/1 and other tags - the updater only rewrites a region when its version differs).
   The `rails on:` report should read `nSTATUS=0 CONF_DONE=0` (FPGA held in reset) and shows SCEN and
   the HSK lines with the DSPs in reset. **Stop here if the ID is not `9d6015`.**
3. `go 0x20100000 2`, type `PWRS`, then `FPGA`. Expect
   `fpga: CONF_DONE=1 after 348816 bytes in ... ms, crc32 <as printed by dspprobe.py expect --clocked 348816>`,
   then `after config: ... nCONFIG=1 nSTATUS=1 CONF_DONE=1`. The LED DS521 on the MAIN unit (driven
   through Q521 from CONF_DONE, SM p83) is **lit while CONF_DONE is LOW** - from PWRS on until the
   configuration succeeds - and goes dark when CONF_DONE rises. Lit after the `CONF_DONE=1` line =
   the readback and the LED disagree: end the run. End the hold with `q`.
4. Upload `dsp_boot.bin` the same way; `go 0x20100000 1`, type `PWRS`, then `DSP`. Expect (emulator output):

       dv: version frame after 21 ms: DV DSP "1.41" (stock expects 1.41), DSP_REQ=0
       sharc: reset released, HSK0=1 HSK1=1; clocking the boot stream
       sharc: 233d0 bytes clocked in 73 ms, 2 HSK0 pauses, stream NOT complete, HSK1 went low (boot accepted)
       sharc: HSK1 high after boot select 2 = stock's "IF-DSP started" condition (HSK0=0)
       ifdsp: e0000000 -> f0333036  DSP program (a) = "3.06" +0
       ...
       summary: FPGA configured, C5517 answered, SHARC started, identity words 6/6

   The numbers in the `sharc:` lines and the raw `dv:` dumps are model assumptions; the real ones
   are exactly what this step is for (`docs/DSP_FPGA_BOOT.md` section 8). A failed part does not stop
   the others; the probe always ends with FPGA and DSPs in reset and PWRS off.

Step 3 of `fpga_cfg` is a fallback (and the way to try an own bitstream later):
`dspprobe.py mkimg 705E140.dat fpga.img`, `svc705.py put fpga.img 0x20800000`, `go 0x20100000 3`.
The service image has no command that loads an SD file into RAM yet; a file on the card has to go
through the PC (`sd get`, then `put`).

Everything printed is also in the probe's RAM log (address in `r1` of the `=RET` line) and the
lines marked for it in `\SVC\LOG.TXT`.

### Risk per probe

| Probe / step | What could go wrong | Why it is not a brick or damage path |
|---|---|---|
| any, step 0 | nothing | reads port registers only |
| `fpga_cfg` 1 | IC553 does not answer | reported, nothing else tried, rails off. Flash opcodes other than 0x03 / 0x9F do not exist in the code |
| `fpga_cfg` 2, `dsp_boot` 1 | FPGA does not reach CONF_DONE, a DSP does not answer | reported; FPGA/DSPs back to reset, rails off. The images are the ones already in the radio, loaded the way stock loads them at every power-on; nothing persists after the probe |
| `fpga_cfg` 3 | a wrong bitstream configures the FPGA | image CRC checked before a pin moves; a foreign bitstream fails the FPGA's own CRC (nSTATUS falls) and the probe stops. A *valid but different* design is the user's responsibility: only the stock bitstream from the own .dat is recommended |
| all with PWRS | rails stay on | every exit path ends in `df_rails_off()`; every wait is bounded; a hang or fault is ended by the watchdog reset (pins become inputs, PWRS drops). Options bit 0 (no watchdog) is refused by every step that switches PWRS, and while PWRS is on the watchdog is never stopped (no SD write, no blocking console write until the rails are off) |
| all with PWRS | transmit | SCTXS held low and read back before PWRS; the sub-CPU (owner of TXS/VTXS/UTXS) is never addressed; bias DACs and RF shift registers in reset; no parameter word to the IF-DSP. Residual: a running IF-DSP without parameters is a state stock only passes through - dummy load for `dsp_boot` |
| battery | drain | rails on for at most the time limit; use external DC |

### Emulation evidence

`emu/dspfpga/test_dspfpga.py` (in `run_tests.sh`): 20 tests, incl. the stock firmware's own loaders
executed in the same board model and compared with the probe event by event (34/34 equal). Added in
the review round: `idle_set` (the compiled idle pin table = what stock FUN_2011c458 leaves on the
pins, all in place on the PWRS edge; SCTXS stuck high on the wire refuses PWRS), `boot_bounded`
(SHARC holding HSK0 low twice after every word / 0.4 s after every word: ends by its own bound, by
`q`, by [POWER] and by a 5 s limit, rails off, watchdog gaps < 30 ms), `rails_quiet` (no SD call and
no watchdog stop while PWRS is on, deferred lines written afterwards; a host that stops reading
cannot stall a 60 s hold), `no_wdt_refused` (options bit 0: `bad00002`, PWRS never on), `wdt_pwrs`
(a hang and a crash in the hold phase with FPGA + both DSPs running: watchdog reset within 131 ms,
PWRS off), `entry_checks` (loaded at another address: `bad00002` before any access; FRQCR other than
7035: `bad00004`, nothing touched; probe name + build in the start line; 600 s cap; skip-SHARC with
hold refused; HSK1 low before the first word is not a boot; 512 bytes of DCLK after CONF_DONE).
The SCTXS wire is modelled with its R939 pull-down.
Evidence: `docs/evidence/dspfpga_tests.txt`, `docs/evidence/dspfpga_trace_compare.txt`, and the full
console text + model trace of the three session steps in `docs/evidence/dspfpga_console.txt`.
A dry run of any step: `scripts/dk.sh dsp python3 emu/dspfpga/run_probe.py dsp_boot 1`.

---

## 4. Audio and receive probes: audio_capture, audio_tone, rx_tune

Background, every register value and the command words: `docs/RX_CONTROL.md`. Sources:
`main/probes/audio_capture/`, `main/probes/audio_tone/`, `main/probes/rx_tune/`, shared code `main/probes/audio_common/`
(`aud.c` SSIF + DMAC, `dsplink.c` IF-DSP command link + receive word set + guard, `boot.h` FPGA/DSP
boot through the code of `main/probes/dsp_boot`).

### 4.1 What they need and how they get it

All three work on the audio link between the IF-DSP and the main CPU, so they need the switched
rails on, the FPGA configured and the IF-DSP running. `main/probes/dsp_boot` switches everything off when
it returns, therefore each audio probe **looks first** (is there a 48 kHz word clock on P2_9?) and,
if not, offers to run the same boot itself: it prints what it will do and waits for the typed words
`PWRS` and then `DSP` (the confirmations of dsp_boot; any other input = nothing switched, result
`bad00004`). At its end it switches the rails off again (`df_rails_off()`), also after an error or
a quit key. Options bit 4 (`a2 = 0x10`) = never boot, fail instead. Mode 0 of every probe never
switches anything.

Run `fpga_cfg` and `dsp_boot` on their own first (section "FPGA / DSP probes" above, `docs/DSP_FPGA_BOOT.md`); the audio
probes add nothing to those steps and are pointless before they work.

### 4.2 The probes

| Probe / mode (`a0`) | What happens | `a3` |
|---|---|---|
| `audio_capture 0` | BCLK, FRM, DCX_REC watched as plain inputs for 100 ms: edge counts, FRM rate. Only the input buffers of P2_8..P2_10 are switched on and restored | - |
| `audio_capture 1` / `2` / `3` | one DMA transfer of DCX_REC (SSIF0) / DCX_LAN (SSIF3) / DCX_FMT (SSIF5) into RAM; per slot: min, max, mean, RMS, zero crossings (tone estimate), OR / AND of all words (data width, stuck bits); SSIF overrun flag; a 48 kHz 16-bit stereo WAV image at `0x20200000` | capture ms, 100..12000 (default 2000) |
| `audio_tone 0` | clock check, prints the plan, drives nothing | level |
| `audio_tone 1` / `2` | 1 kHz / 400 Hz for 2 s (100 ms fades) + 100 ms silence on the **left** slot of DCR_PLAY (P2_11), 8 kHz samples in every 6th frame as the stock playback pump writes them; DCX_REC recorded meanwhile (WAV at `0x20400000`) | peak in 16-bit units, default 328 (-40 dBFS), **refused above 4096 (-18 dBFS)** |
| `audio_tone 3` | as 1, after the receive word sequence (USB, 7.074 MHz, AF gate open, volume from `a2` bits 8..15, default 0x10, refused above 0x40); gate closed and volume 0 afterwards | level |
| `rx_tune 0` | dry run: prints the words for USB on that frequency | frequency Hz |
| `rx_tune 1`..`4` | USB / LSB / CW / AM: identity request (ends cleanly if the DSP does not answer), receive sequence, then once per second the level of DCX_REC (100 ms block) and the DSP's reply words; keys `u d` +-1 kHz, `U D` +-100 Hz, `+ -` volume, `m` mute, `q` end. On exit: gate closed, volume 0 | frequency Hz, 30000..24999999 (default 7074000) |

**rx_tune does not switch the RF path** (band-pass filters, relays, antenna): no station will be
heard, only the noise of the ADC chain. It tests the IF-DSP half of receiving; the RF half is
described, not executed (`docs/RX_CONTROL.md` section 5).

Fetching a recording on the PC:

    tools/gdbtool/svc705.py get 0x20200000 <len printed by the probe> rec.wav
    tools/svcfile.py put rec.wav /SVC/REC.WAV            # optional copy on the SD card

### 4.3 Suggested order in the first session (after fpga_cfg and dsp_boot worked)

    svc> go 0x20100000 0                     audio_capture: expect "no 48 kHz word clock" (nothing is running)
    svc> go 0x20100000 1 0 0 2000            audio_capture: PWRS, DSP; first look at the three streams' numbers
    (repeat with 2 and 3, fetch the WAVs)
    svc> go 0x20100000 1                     audio_tone: tone on the wire; probably silent (AF gate closed)
    svc> go 0x20100000 3                     audio_tone: tone with the DSP receive set-up, volume 0x10
    svc> go 0x20100000 0 0 0 7074000         rx_tune: dry run, read the words
    svc> go 0x20100000 1 120 0 7074000       rx_tune: USB; watch rms / replies, try + - m u d

What to write down: FRM rate, the OR / AND words of each stream, whether anything is audible in
`audio_tone 3` and at which volume, the reply words `rx_tune` prints, whether the DCX_REC level
changes with mute / volume / retuning.

### 4.4 Everything these probes touch

| Register / pin | Probe | Why it is safe |
|---|---|---|
| PIBC2 bits 8..10 (input buffers of BCLK, FRM, DCX_REC) | all (clock check) | inputs; restored |
| port 2 function registers, bits 8, 9, 10 (+6 for LAN): PBDC, PFC, PFCE, PFCAE, PIPC, PMC | capture, tone, rx_tune | SSIF0/3 inputs; back to port inputs at the end |
| P2_11 as SSITxD0 output (PMC, PM2.11) | audio_tone only | drives DCR_PLAY into an IF-DSP input (22R series); left slot only, right slot zero; input again at the end |
| port 7 function registers bit 10 (P7_10 = SSIRxD5) | capture mode 3 | input. Read-modify-write of the port-7 function registers with a one-bit mask; the port-7 data / direction registers (PWRS, DRESD, DSP_PD) are not written |
| STBCR11 bits 5, 2, 0; STBCR8 bit 1; SCUX SWRSR / SSIPMD | capture, tone, rx_tune | module clocks of SSIF0/3/5 and SCUX; stock values; SSIF clocks stopped again |
| SSIF0 / 3 / 5, DMAC channels 3, 4, 8, 12, their DMARS halves | capture, tone, rx_tune | stock values; one-shot transfers (no REN/RSW) that end by themselves |
| port 3 function registers bits 0..3 (RSPI3), STBCR10 bit 4, RSPI3 | rx_tune, tone mode 3 | the IF-DSP command link; only guarded words (below); pins back to port inputs, module stopped |
| PIBC7 bit 6 (input buffer of HSK0) | rx_tune, tone mode 3 | input; restored |
| everything `main/probes/dsp_boot` touches (PWRS rails, FPGA configuration pins, RSPI4 read of IC553, RSPI0, resets) | all, only when they boot | that probe's code, unchanged, with its confirmations; see its section |

Not touched by any of them: P6 (MCK / MDAT / RFSTB / DMSTB / PASTB / DPSTB), RESL (P10_6), RXS / VRXS /
URXS (kept low by the boot code), SCTXS (P4_9, kept low by the boot code), TRAS, SCIF3 and the
sub-CPU, RIIC, SPIBSC, the watchdog set-up of the runtime, USB.

### 4.5 Risk per probe

| Probe | Brick | Damage | Transmit |
|---|---|---|---|
| `audio_capture` | none: RAM only, no flash or EEPROM code | none: enables receivers and input pins only | none: sends nothing to anybody |
| `audio_tone` 1 / 2 | none | speaker / ears: level capped at -18 dBFS in code and the DSP's AF gate is normally closed. P2_11 drives a DSP input | the right slot of DCR_PLAY is the modulator feed: it is zero in every frame (checked before the transfer starts, asserted in the tests). Nothing can key: no word on the command link |
| `audio_tone` 3, `rx_tune` | none | speaker volume capped at 0x40 of 0xFF (stock default 0x33); starts at 0x10 | the only path would be word 00 bit 23 on the command link: `dl_send()` refuses that word and 19 other transmit / flash / boot-select words (test `guard_refuses_tx_words`). SCTXS stays low, the sub-CPU (the only device that can raise TXS / VTXS / UTXS) is never addressed, PA bias DACs stay in reset (RESL low) |
| the boot inside them | as `dsp_boot`: IC553 is only read | as `dsp_boot` | as `dsp_boot` |

Residual risk that the code cannot remove: what the IF-DSP program does with a word is known from
the CPU side only. The words sent are the ones the stock firmware sends in receive, in its order.

### 4.6 Emulation evidence

`emu/audiomodel/`: `hw.py` (SSIF0/3/5, DMAC with one-shot and ping-pong register sets, SCUX, the
clock / data side of the link), `ifdsp.py` (RSPI3 + a behavioural IF-DSP: HSK0, poll / reply,
identity, per-opcode latches, a carrier "on the air"), `stockrun.py` (runs functions of the stock
application from the user's `inputs/705E140.dat` against the same models), `rig.py` (service image +
console + models; optionally the FPGA / DSP board model of `emu/dspfpga`), `test_audio.py`
(`scripts/run_tests.sh` runs it; log `out/test_audio.log`).

| Test | Proves |
|---|---|
| `stock_audio_reference` | the stock audio bring-up FUN_200ff40c runs against the models (237 register writes = the table in RX_CONTROL.md 2.1); the stock receive pump decodes the model's 1 kHz tone; the stock transmit pump sends silence; stock stop values |
| `stock_link_reference` | the stock link driver (set-up, queue, timer / SPRI handlers called as functions) sends a word, polls, reads a reply and decodes the identity "3.06" against the IF-DSP model without a protocol error |
| `probe_no_dsp` | no clocks: all three probes end with `bad00004`, no peripheral register written, only PIBC2 touched; a declined boot offer switches nothing |
| `probe_capture` | SSIF0 / SSIF3 / SSIF5 captures: frame count, tone frequency and amplitude, left / right not swapped, WAV header; every SSIF / SCUX / DMA value is one the stock driver writes (documented differences: SSIF0 receive-only uses the stock SSIF3/5 values; one-shot DMA = stock CHCFG without REN/RSW); pins, clocks, channels released |
| `probe_tone` | level above the cap refused; mode 0 drives nothing; 1 kHz at the requested peak on the 8 kHz grid of the left slot, fades, **right slot zero on the wire in all frames**, also with the start shifted to 4 other instants of the frame clock (the model itself is checked first: a channel enabled in the wrong half of a frame does put the first word into the right slot); both DMA channels armed before and enabled right after the 10th word-select edge in the stock order (ch 3 RX0, ch 4 TX0 - the order stock FUN_200ff160 produces when executed; the review's "TX first" does not match stock); mode 3 sends the receive words and ends muted |
| `probe_rx_tune` | dry run sends nothing; out-of-range frequency, mode, volume refused; the whole word sequence for USB on 14.100 MHz compared with the stock trace FILE `docs/evidence/stock_rspi3_trace_705E140.txt` (62 command words; documented substitutions only: no beep, own volume, no non-receive words; `00400106` never sent); unmute + retune keeps the AF gate open; frequency word; the model's carrier is heard at 1 kHz on 7.073 MHz USB and disappears after the +1 kHz key; no word with the transmit bit; muted on exit; RSPI3 set-up identical to stock FUN_20119304; link released |
| `guard_refuses_tx_words` | `dl_allowed()` executed in the emulated CPU: 20 transmit / keying / boot-select / flash words refused, 8 receive words accepted |
| `boot_then_probe` | on the board model of `emu/dspfpga` (rails off, FPGA unconfigured): each probe boots FPGA + DSPs with the typed confirmations, does its work with the hardware watchdog on (feed gaps checked by that model), switches the rails off, all pins released, no violation of that model's pin policy |
| `boot_refusals_and_typing` | no watchdog: boot not offered (`bad00002`); declined offer: `bad00003`, nothing switched; 40 s per typed word with a 30 s limit still boots and works (the limit restarts for the questions and after the last word); a word never typed: `bad00003` after its 60 s |
| `boot_bounded` | the B1 scenario for each audio probe: SHARC holding HSK0 low twice after every word / 0.4 s after every word, 5 s limit, `q`, [POWER]: rails off within the bound, watchdog fed, pins released |

Every I/O write of a probe outside its own peripherals is checked against the allow-list in
`rig.py` (the table in 4.4); anything else fails the test. The models are written from the stock
code and the schematic: they prove that the probes do what the stock drivers do, not that the
hardware answers as modelled. The IF-DSP's behaviour in particular (reply timing, audio) is a model.

### 4.7 Unknowns that only hardware can answer

See `docs/RX_CONTROL.md` section 7. The three that decide the next step: is there audio on DCX_REC
after the receive sequence; is the tone of `audio_tone 3` audible (AFOS raised by the DSP); does the
DCX_REC level react to the frequency word at all.
- Emulation evidence of the last run: `docs/evidence/audio/test_audio.txt` (SVC build id 231a7241f099 unchanged; totals of the review round in `docs/evidence/review2_run_tests.txt`).
