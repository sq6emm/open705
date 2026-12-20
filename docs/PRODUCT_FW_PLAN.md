# Implementation Plan: open705 product firmware (firmware-main)

Date: 2026-12-09. Status: **plan only.** No code was changed and nothing ran on the radio or on an emulator for this plan.
Inputs read: docs/ARCH_LINUX_SPLIT.md, docs/BOOTLOADER.md, docs/STATUS.md (entries up to the first real TX of 2026-12-09), docs/MORNING_2026-12-09.md, docs/UI_LAYOUT_FORMAT.md, docs/UI_PHYSICAL_KEYS.md, docs/EEPROM_SETTINGS_NOTES.md, main/diag/README.md, main/diag/M_RADIO.md, main/diag/M_POWER.md, main/diag/M_TX.md §9, main/diag/main.c, main/diag/Makefile, main/diag/link.ld, main/digi/MEMORY_PLAN.md, fpga/STATUS.md (guessed balls), test_all.sh.

## Summary

- **Structure:** a new `main/firmware/` tree with three layers. `main/firmware/rtcore/` is the only code that touches the hardware, together with the TX interlocks. `main/firmware/app/` is the RADIO UI, menu, settings, meters and decoders. `main/firmware/api/` is the messages and rings from ARCH_LINUX_SPLIT §4. Drivers go into a shared `main/drivers/`, used by both `main/firmware/` and `main/diag/`, without copying. Tests, `subflash`, `ic553`, `fpga disc`, `peek`/`dbg` and the whole `m_tx` on the ICOM chain stay only in the service image.
- **Diagnostics:** `main/diag/` stays as the **service image** (`SERVICE.FWM`). Stage 1: switching via `fwinstall` from the card, with no bootloader change. Stage 2: a bootloader command that runs the image from SD in RAM without flashing (needs `blupdate`, so only with the owner present). The product also has a hidden service menu, read-only.
- **Start:** no console, everything in MENU. The FPGA and DSP images are embedded in the `.fwm` (CRC). Settings live on SD (`RADIO.CFG` + `STATE.CFG`, atomic write). The EEPROM is not written until the owner decides otherwise. `confirm()` happens after 2 s of main-loop operation.
- **Milestones:** M0 is the tree split with no behaviour change. M1 is RX-only; the condition is no ICOM code, i.e. ADC configuration from our FPGA. M2 is TX on our FPGA/DSP with interlocks on the timer interrupt and a guard in the sub-CPU. M3 is the digital decoders (needs MMU and cache). M4 is the CI-V/USB/WLAN API.
- **Risks:** ADC configuration without ICOM, guessed DAC balls for TX, the move from polling to interrupts, a full return to stock including the sub-CPU, MMU/cache for the decoders.

---

## 0. Where we start (facts from the tree)

| Part | State on the radio (2026-12-09) | Source |
|---|---|---|
| firmware-main | diag 0.8, **DIAG08K** (build c145dbe32015, md5 ecee3766...): RADIO app with autostart, layout-file UI, settings menu with atomic RADIO.CFG write-back, calibrated S-meter, scope/waterfall, PBT, meters | STATUS.md 1018-1028 |
| sub-CPU | our 2.11 | MORNING_2026-12-09 |
| FPGA | OWN15 (3a1d3870), loaded from SD into RAM (passive serial); IC553 still holds ICOM's bitstream | STATUS.md 1028, M_RADIO §4 |
| IF-DSP | our 22B (f133bbca), loaded from SD | STATUS.md 1028 |
| Bootloader | 0.2: one firmware-main at 0x100000, payload ≤ 9 MiB in RAM 0x20100000, `confirm()`, 3 unconfirmed starts send the radio to the menu, Restore ICOM | BOOTLOADER.md |
| RX dependency on ICOM | **every first RADIO start primes the AD9266 with ICOM's FPGA and DSP program from IC553 (`adcprime=1`)** | M_RADIO §4 "ADC priming" |
| TX | only `m_tx`/`m_txmod` on ICOM's FPGA/DSP; first real carrier 2026-12-09, after which the owner banned ICOM code. Our FPGA has `TX_EN = 0`; our DSP has `dsp_rx` (TX inert) and `dsp_trx` (emulator only) | STATUS.md 1030, fpga/STATUS.md, dsp/STATUS.md 78 |
| Execution model | single polled main loop, **IRQ/FIQ masked**, MMU and D-cache off, watchdog only while PWRS is on | main/diag/README.md "Start", MEMORY_PLAN §2 |
| Size | image ~0.55 MiB, bss 1.36 MiB (mostly test stores) | MEMORY_PLAN §2 |
| Tests | 21 diag suites (m_radio 42/42), 13 bootloader, 9 sub; live :8099 "report 56/0" | test_all.sh, STATUS.md |

### Owner rules the plan must satisfy (binding)

- R-ICOM: no ICOM code from now on. That covers ICOM's FPGA bitstream, ICOM's SHARC program and the `m_tx` chain on them.
- R-RESTORE: flashing an original ICOM `.dat` must return the whole radio to stock.
- R-TX: the TX ban stands until the owner lifts it. 630 m (472-479 kHz) is the lowest TX band.
- R-TEST: test on QEMU first, and only on the main live emulator :8099 (no private copies). The owner watches the first real upload of anything new. When the owner is away, uploads are allowed but the TX ban still stands.
- R-BOOT: the bootloader and the POWER-key menu are never overwritten by firmware-main. Only `blupdate` and Restore ICOM write below 0x100000.
- Night: the speaker stays muted at night (AF default 0 at power-on). Superseded by the owner 2026-12-15: the radio starts
  UNMUTED by default (20261215v06: `bootmute=0`, start AF `af=` 51 = the stock 0x33); the night rule is the setting
  MENU > Audio > Start muted (`bootmute=1`).

### Decisions needed from the owner before M1 (D-list)

- **D1 (blocker).** ADC priming uses ICOM's FPGA and DSP. Under R-ICOM, M1 needs our FPGA to configure the AD9266 itself (fpga/STATUS.md: CSB on P2 is still a guess; the pass-11 test is to be done with the owner present). Options:
  - (a) M1 waits for that;
  - (b) M1 ships with priming as a single, documented, time-limited exception (`adcprime` ships off by default and is enabled only by a service setting).
  - Recommendation: (a), with (b) only if the owner explicitly allows it.
- **D2.** The RX band frames, relay timing and protection thresholds in `rf_path.c` / `rf_bus.c` / M_TX §9 are **data and sequences re-derived from ICOM's firmware**, re-implemented in our code; no ICOM code runs. Is that allowed under R-ICOM? Recommendation: yes. They describe the hardware and there is no other source.
- **D3.** Where settings are stored: SD only (recommended for M1), or also an EEPROM block (EEPROM_SETTINGS_NOTES §3). The EEPROM option affects R-RESTORE (see §6.5).
- **D4.** Licence: Q65 and the other GPL-3 decoders make the product image GPL-3 (accepted 2026-12-08). Releases ship the source and the licence texts.
- **D5.** Product name and version scheme (proposal in §6).

---

## 1. Product firmware structure

### 1.1 Tree

```
main/drivers/            hardware drivers shared by main/firmware/ and main/diag/ (moved from main/diag/, not copied)
main/firmware/
  rtcore/       RT-core: owns every pin, bus and DMA; TX state machine + interlocks; stream rings
  app/          operator application: RADIO screens, MENU, settings, meters, scope, decoders glue
  api/          o705api.h (message IDs, structs, error codes, version), ring.c, in-chip transport
  ui/           *.LAY / THEME_*.PAL (moved from main/diag/ui/)
  images/       embedded FPGA .rbf and IF-DSP .ldr chosen for the release (+ manifest with CRCs)
  start.S, link.ld, Makefile, main.c (boot sequence + main loop only)
main/diag/           becomes the SERVICE image: test runner, console commands, debug pages; links main/drivers/
main/digi/           unchanged library; linked into main/firmware/app from M3
emu/fw/         product suites (see §5)
```

Why `main/drivers/` and not "fw uses diag files": every module in diag today carries test hooks and console code, and `main/bootloader/core/` must not change because that changes the bootloader's build id (STATUS.md "One source tree"). Moving the hardware parts into `main/drivers/` once, with `main/diag/Makefile` VPATH updated and diag's own md5 re-proven equivalent (same method as STATUS.md "Proof that the code is the same"), keeps a single copy of each driver.

### 1.2 What becomes an RT-core driver (`main/drivers/` + `main/firmware/rtcore/`)

| Function | diag sources today | Product driver | Notes / changes |
|---|---|---|---|
| CPU start, time base, faults, watchdog, safe state | `start.S`, `plat.c`, `fw.c` (`safe_state`, panic/setjmp), `bootconf.c` | `main/drivers/plat.c`, `main/drivers/fault.c`, `rtcore/boot.c` | Watchdog in RUN always (not only with PWRS). `safe_state()` is the single exit of every fault |
| QSPI read-only (header/version info) | `qspi.c` | `main/drivers/qspi_ro.c` | Product never programs QSPI. Only the bootloader's `confirm()` writes |
| RF path (RX frames, BPF/LPF, preamp/att, RESL rules) | `rf_bus.c`, `rf_path.c` (+ `RF_PATH.md`) | `main/drivers/rf_bus.c`, `rtcore/rfpath.c` | Keep the `rf_bus.c` refusals (TXIFS/HFTXFS/HTX coil). TX frames come only in M2, through `rtcore/tx.c` |
| FPGA load + FP link (tuning word) | `m_boot.c` (fpga part), `t_dsp.c` helpers, `main/probes/dsp_boot` | `main/drivers/fpga.c` | Load **only from the embedded image** (CRC-checked). Remove the IC553/ICOM source from the product build |
| IF-DSP boot + word link + replies/frames | `m_boot.c` (dsp part), `dsp_link_inc.c`, `m_ifdsp.c` (driver half: boot, words, hold, PLL-lock wait ≥ 25 MHz, status poll, scope frame reader) | `main/drivers/ifdsp.c`, `rtcore/rx.c` | Split `m_ifdsp.c`: the driver goes to rtcore, the policy (mode/filter/AGC choice) goes to app through the API |
| ADC (AD9266) set-up | none of our own (ICOM DSP primes it) | `rtcore/adc.c` via our FPGA | **D1 blocker** |
| Sub-CPU link (SCIF3 + SCTRG/SCACK, allow-list, identity, keys, analog report, backlight, standby) | `subcpu.c`, parts of `t_sub.c` (`sub_keys`, `knobs_*`) | `main/drivers/subcpu.c`, `rtcore/panel.c` | Frame allow-list kept. Add a keep-alive frame for the M2 TX guard |
| Sub-CPU update | `subflash.c`, `subprog*.c` | `rtcore/subupd.c` (from M1, behind a confirm screen) | Only 0x2000-0xFFFF, never the boot block (as today). Needed for releases that require a matching sub version (§6.3) |
| Power: sensing, gated charger, charge-while-off, deep standby, low battery | `m_power.c` (+ the gate in `i2c.c`) | `main/drivers/charger.c`, `rtcore/power.c` | **All M_POWER §1 rules carried over unchanged**: no charger write while the manager is off; `power_charger_write_allowed()` inside `i2c_write()`; ICOM's values only; HIZS/PSVS/BAT_* never driven; "no temperature, no charge". Open question: should the product start with the manager ON (needed for charging during operation)? M_POWER §6 wake rules apply |
| I2C buses (EEPROM read-only, RTC, charger, accel, MAX14656) | `i2c.c` | `main/drivers/i2c.c` | The EEPROM bus stays write-refused (D3) |
| Audio (SSIF DMA, USB AF gate, beep, AF words) | `m_audio.c`, `m_audio_dsp.c`, `dsp_aud_inc.c`, `main/probes/audio_common` | `main/drivers/ssif.c`, `rtcore/audio.c` | RX audio and IQ go into stream rings (§2). WAV play/record stays in service |
| SD card + FAT + log | `main/bootloader/core/sdhi.c`, `main/bootloader/core/diskio.c`, `main/bootloader/core/fatfs`, `out.c` (`sd_use`, `sd_poll`, hot-plug) | used as is + `main/drivers/sdlog.c` | The rule "no SD writes while the switched rails are on" (diag, INPUTS page) must be re-checked: the product writes settings with PWRS on. **Verify on the radio** (§9) |
| USB CDC console | `lib/usb0.c` via `con_inc.c` | `main/drivers/usbcdc.c` | M1: one CDC with a small read-mostly console. M4: second CDC function for the binary API |
| Keys, knobs, touch, POWER key | `plat.c` (PWRK), `t_sub.c` knobs (MTU2 ch1, P8/P10 encoders), `main/probes/panel/touch.c`, sub-CPU ladder keys | `rtcore/input.c` → `KEY`/`KNOB`/`TOUCH` events | Encoders are sampled from the timer tick (today they are also sampled while frames are drawn: M_RADIO 0.8E) |
| LCD | `main/probes/common/lcd.c` (VDC5), backlight via the sub-CPU | `main/drivers/lcd.c` | RT-core owns VDC5 and backlight. The app draws into its back buffer and asks for a flip (`LCD_SURFACE`). `m_gfx.c` drawing stays in the app |
| GPS / RTC | `m_gps.c`, `m_gps_nmea.c`, RTC parts | `main/drivers/gps.c` (UART), `main/drivers/rtc.c` | Time selection (`m_ntp*`, `m_time_lf.c`) is app-level, from M3 |
| WLAN CC3120 / BT HRM1016 | `m_wlan*.c`, `m_bt.c` | `main/drivers/cc3120.c`, `main/drivers/bt.c` | M4 only. The drivers stay in service until then |
| TX chain (new) | **not** `m_tx*.c` / `m_txmod.c` (ICOM chain, frozen) | `rtcore/tx.c` | Written new for our FPGA/DSP in M2. Reuses only the protection rules of M_TX §9 (thresholds as data, D2) |

### 1.3 Application layer (`main/firmware/app/`)

From diag: `m_radio.c` (control part, through the API instead of `mif_*`/`rfp_*` calls), `m_radio_ui.c`, `m_radio_view.c`, `m_ui_lay.c`, `m_settings.c`, `m_meter.c` (needle physics), `m_gfx.c`, `m_aa.c`, `m_font.c`, layouts and themes, and the S-meter calibration table (`smcal[]` from `m_meter.c`, docs/SMETER_CAL.md). Later: `main/digi/` (M3) and the time module (M3).

What is removed from the app when it moves:
- console coupling (`hooks_and_exec`, `diag_exec` autostart typing `radio on`): the app sends API commands directly;
- the "a console line ends RADIO" logic (M_RADIO §3, 0.8C deny-list): in the product the console never takes the hardware away from the app;
- the diag strip, RE-RUN ALL and "Diagnostics" menu tile pages (they become the hidden service menu, §3);
- the `adcprime`, `restart`, raw-0 retry and `keys=` bisect aids. They are only kept, as rtcore start rules, if the radio still needs them after D1.

### 1.4 Diagnostics-only (stay in `main/diag/` = service image)

Test runner and all `t_*.c` and `tests.c`; `inputs.c` (INPUTS page); `t_watch.c`; `m_dbg.c` (`peek`, `dbg`, `i2c` raw, `blmenu`); `m_touchlog.c`; `t_subdiag.c` (FD commands); `ic553 backup/extract`; `fpga disc|dbg|opt|dcdc|adcreplay`; `dsp word|pins|load … keep`; `m_dvdsp*.c` (DV-DSP, until a D-STAR milestone exists); `m_audio_cmd.c`/`m_audio_wav.c`/`m_audio_page.c`; `m_tx*.c`/`m_txmod.c` (ICOM chain; frozen and never built into the product); `prshim.c`; `subflash` console commands (the product has its own guarded updater); `m_shot.c` (also linked into the product, read-only, as a developer aid: screenshots are needed for UI tests and owner reports).

### 1.5 Memory map (product, `main/firmware/link.ld`)

Keep the bootloader contract (0x20000000-0x20004FFF untouched until `confirm` returns; payload inside 0x20100000-0x209FFFFF). Proposal, final numbers from the M0 link map:

| Range | Use |
|---|---|
| 0x20100000-0x202FFFFF | image (code, rodata, embedded FPGA ~335 KB and DSP ~75 KB, fonts) |
| 0x20300000-0x204FFFFF | bss (no test stores) |
| 0x20500000-0x206FFFFF | API rings + stream rings (uncached), audio DMA |
| 0x20700000-0x208FFFFF | digi arena, cached (MEMORY_PLAN §3/§4), from M3 |
| 0x20900000-0x209DFFFF | LCD front buffer + app back buffer |
| 0x209E0000-0x209FFFFF | no-init crumbs, stacks (IRQ stack now needed) |

---

## 2. RT-core ↔ app API (from ARCH_LINUX_SPLIT §4)

### 2.1 Deliverable

`docs/API.md` + `main/firmware/api/o705api.h` (ARCH §7 phase P0). One message set and three transports: in-chip (M1), USB CDC (M4), and WLAN TCP (M4).

### 2.2 Message set (M1 subset marked *)

- Session: `HELLO(api_version)`*, `CAPS?`*, `LEASE(ctrl, ttl_ms)` (M4; in-chip the app holds a permanent local lease).
- Receiver: `SET_FREQ(vfo, Hz)`*, `SET_MODE(mode, filter)`*, `SET_PBT(width, shift)`*, `SET_AGC`*, `SET_NB/NR`*, `SET_ATT/PREAMP`*, `SET_SQL`*, `SET_AF/RF`*, `SET_MUTE`*, `SELECT_BAND` (implicit from the frequency; the RT-core owns the band table).
- Streams: `STREAM_OPEN(kind, rate, format, ring_id)`, `STREAM_CLOSE`. Kinds: scope* (class-C frames), RX audio, IQ (M3), TX audio (M2).
- Transmit (M2): `TX_ARM(band, power_max, mode)`, `PTT(on, heartbeat_ms)`, `TX_HEARTBEAT`, `TX_ABORT`. Refusal reasons: `BAN`, `BAND`, `UNLOCK`, `VD`, `THML`, `SWR`, `ID`, `TIMEOUT`, `SUBCPU`, `NOLEASE`.
- HMI: `LCD_FLIP(rect)`*, `BACKLIGHT(level)`*, `LED`*, `BEEP`.
- System: `POWER_OFF`*, `REBOOT_TO_BOOTLOADER`*, `TIME_SET`, `SETTINGS_GET/PUT`* (RT-core-owned keys only: charger manager on/off, `dialdiv`), `SUB_UPDATE(confirm_token)`.
- Events (RT-core → app): `KEY`*, `KNOB`*, `TOUCH`*, `METER(S raw, dBm, PO, SWR, ALC, Id, Vd, Vin, Iin, THML)`* at 8-20 Hz, `STATE`* (rx/held/unlocked, band row, freq, mode), `TX_STATE`, `FAULT(code)`*, `POWER(source, pack, level, charge state)`*, `GPS(fix, time)`, `STREAM_XRUN(id)`*.

### 2.3 Rules carried by the API (not negotiable by any message)

- The TX ban flag, band edges (lowest TX band 630 m) and the protection thresholds are RT-core constants or RT-core-owned settings. No `SET_*` exists for them.
- PTT is a lease with a heartbeat of ≤ 1000 ms; a missing heartbeat drops TX in the timer IRQ.
- Every command gets `ACK(seq, status)`. Unknown or invalid messages give `ACK(…, EINVAL)` and never a fault.
- EEPROM writes, QSPI writes and charger writes have no API at all (charger values come only from the gated manager).

### 2.4 Execution model change (required by M2, started in M1)

- M1: rtcore functions are called by the app through a thin in-chip shim (`api_cmd()` puts a message in the command ring; `rtcore_poll()` runs in the same loop). This proves the boundary with no timing change.
- Before M2: OSTM0 periodic IRQ at 1 kHz (GIC) for the TX state machine, interlocks, heartbeat, encoder sampling and meter sampling. Everything else stays polled. **Risk:** the bit-banged touch, the SCIF3 handshake and SPI word timing in today's code assume no interrupts. Each driver is audited and each critical section is marked.
- Static boundary check (CI): no file under `main/firmware/app/` includes `main/drivers/*.h`, `main/bootloader/core/hw.h` or register macros (`REG8/16/32`). A grep in the Makefile fails the build if one does.

---

## 3. How diagnostics stay available

| Option | How | Pros | Cons |
|---|---|---|---|
| S1: service image by swap (no bootloader change) | `out/release/SERVICE_<ver>.FWM` (= diag build) on the card. MENU > System > Service > "Restart into service image" writes `\OPEN705\CMD.TXT` = `fwinstall \OPEN705\SERVICE.FWM` and reboots. The service image has a "Return to open705" that does the same with `\OPEN705\OPEN705.FWM` | works today (bootloader 0.2 `CMD.TXT` + `fwinstall` are verified on :8099) | two flash rewrites per visit (~1-2 min); if the swap fails, the bootloader menu `recovery` path is the fallback |
| S2: run from RAM (bootloader change) | new bootloader command / menu item `boot ram <file.fwm>`: verify the package, copy it to RAM, start it without flashing and without counting an attempt | no flash wear, seconds | needs `blupdate`, which has a **brick window** (BOOTLOADER.md "blupdate"): owner present, with the external programmer ready |
| S3: hidden service menu inside the product | MENU > System: hold the version line 5 s → Service: read-only pages (versions and CRCs of fw/sub/FPGA/DSP, `power status`, sub identity + analog report, rfpath decode, meters raw, log view, export log + report to SD, screenshot, touch log) | no reboot; enough for most owner questions | must never contain write paths to hardware beyond the product's own |

**Recommendation:** S3 in M1, S1 in M1, and S2 together with the next bootloader update that the owner attends. The service image keeps `subflash`, `ic553`, `fpga disc`, `run all` and the frozen ICOM-chain `tx` module. Its `tx` refuses unless the owner types the arm phrase, and per R-ICOM it should not be used for transmit at all. Recommendation: build the service image with `m_tx` compiled out (`-DNO_ICOM_TX`) from M1 on.

---

## 4. Boot flow and user experience

### 4.1 Sequence (target: home screen < 1.5 s, receiver audio < 4 s after the bootloader hand-over)

1. Entry (`start.S`): stacks, vectors, bss. Then MMU flat map with the image cached and the rest uncached (MEMORY_PLAN §4; needed by M3, but worth doing in M1 for UI speed). IRQ off.
2. `plat_init`: time base, LED, watchdog on (kicked from the main loop and checked by the tick).
3. Power decision from DSFR (M_POWER §6): woken by a source and not by the key → **charge-while-off screen**; nothing else is started.
4. LCD + backlight + splash: since 20261220v74 the start screen shared with the bootloader (main/common/splash.h, docs/BOOTLOADER.md "0.7 also: the start screen shared with the firmware": the same logo + link at the same pixels), below it "firmware fw <ver> <id>" and a progress line.
5. SD mount → settings load (`RADIO.CFG`, `STATE.CFG`). Without a card: built-in defaults, an "SD missing: settings not saved" banner, and AF 0.
6. Main loop starts; app home screen from the layouts (built-in, or the card's `\OPEN705\UI\` when `uiset=sd`).
7. **`confirm()` after 2 s of main-loop life**, independent of the RF chain. An RF-chain failure must show an error screen in the product and must not push the radio into the bootloader menu. A crash loop (fault or watchdog before 2 s) still counts toward the bootloader's 3 unconfirmed starts. This is the safety net.
8. RT-core RF bring-up in the background with a status line: PWRS (held for the session: M_RADIO 07G, ADC on 1R8VA ← 3R3V ← PWRS), sub-CPU identity (retry 12 × 300 ms as 07B), FPGA from the embedded image, IF-DSP boot from the embedded image, ADC configuration (D1), tune to the last state. AF fades up from 0 to the stored AF; at night AF stays 0 unless the setting says otherwise.
9. If the sub-CPU version does not match the release manifest: a screen "Sub-CPU firmware x.y required: Update / Later". RX still runs on the old version if the API allows it.

Failure screens show a short code and text plus "Hold POWER 3 s at power-on for the boot menu". There is no automatic test run and no console prompt needed.

### 4.2 Operation (everything on the radio)

- Keys and knobs: printed functions only (UI_PHYSICAL_KEYS.md). POWER short = backlight wake/no-op, hold 2 s = power off (state saved first).
- MENU (m_settings groups) gains:
  - System: firmware/sub/FPGA/DSP versions, "Update sub-CPU", "Restart into service image", "Boot menu" (`REBOOT_TO_BOOTLOADER`), and "Restore ICOM", which only explains the POWER-key procedure and never writes anything;
  - Power: charge manager, pack type, low-battery action, power save;
  - Time;
  - Transmit (M2: power, TX timeout; the TX-ban state is shown and cannot be edited).
- The IF-DSP/FPGA image choice in the menu becomes "Built-in (release)" plus, in Service only, "SD (developer)" with the CRC allow-list.

### 4.3 Settings storage

- Primary: SD, `\OPEN705\RADIO.CFG` (user settings; the existing atomic TMP → BAK → CFG write-back, owner lines kept). New `\OPEN705\STATE.CFG` holds the volatile state: VFO A/B, band stack registers (today RAM only, lost at power-off: M_RADIO §2) and the last AF. It is written on power-off, on low-battery shutdown, and at most once per 60 s while something changed. Writes only happen in the app's idle slot.
- Settings get a schema version (`cfgver=`) so later releases can migrate keys. Unknown keys are kept (as today).
- EEPROM: not written (D3). If the owner later wants card-less settings, use the 0x3E800 block design of EEPROM_SETTINGS_NOTES §3, and add a step that erases it to the full-restore procedure (§6.5).
- QSPI: never written by the product (only `confirm()`).

---

## 5. Test strategy

### 5.1 Emulator suites (Unicorn rig, Docker, `scripts/test_all.sh fw`)

- Reuse `emu/diag/rig.py` and the device models (sub-CPU, DSP `ScopeSharc`, charger with `iin_ma`, touch, LCD, SD). New group `fw` in `test_all.sh`:
  - `fw-boot`: hand-over state; `confirm()` exactly once after 2 s; crash-loop → 3 unconfirmed; no access to 0x20000000-0x20004FFF before `confirm` returns; charge-only boot path; no SD → defaults.
  - `fw-rx`: port the 42 `test_m_radio` cases to API calls; band table and FPGA tuning word for every band; PLL hold ≥ 25 MHz; scope frames.
  - `fw-ui`: layouts, themes, physical keys, pixel goldens of the home/menu/band screens (`m_shot` compares).
  - `fw-settings`: round-trip, BAK, kept lines, card error never treated as "no file", STATE.CFG write rate, schema migration.
  - `fw-power`: the 17 `m_power` cases plus the charger gate under API load.
  - `fw-api`: ring wrap, sequence/ACK, invalid messages, fuzz (random bytes into the command ring never fault), boundary grep.
  - `fw-noicom`: the product image contains no ICOM CRC in any allow-list, never reads IC553 regions for an image, and never loads `SHARC_I`/`FPGA_I`.
  - `fw-tx` (M2): every interlock (ban, band, unlock, Vd, THML, SWR, Id, timeout, heartbeat loss, sub-CPU silence, fault → safe state) tested from the timer IRQ with the main loop deliberately stalled.
- Keep the rig's violation policy (RESL rules, DAC words, coil timing, PWRS without watchdog). The product rig runs with the same `rfrig.py` policy, plus "any TX pin while banned = violation".
- Keep `diag` and `boot` and `sub` groups green in every release (the service image is still shipped).

### 5.2 Live emulator :8099 (the main one only, never private copies)

For every candidate:
1. Install through the bootloader: `sd put`, `fwinstall`, `fwinfo verify`, reboot.
2. Check `confirm` result 0, home screen, band changes, menu save/restore across reboot, power off/on.
3. Service swap S1 there and back.
4. Restore ICOM from `705E140.dat`: ICOM 1.40 starts. Then reinstall `open705_install.dat` → bootloader → `recovery.dat` → product.
5. Screenshots go to `out/live_fw/`.

### 5.3 Radio checklist (per release; the first install of a new milestone with the owner present)

- Before: `fwinfo` of the old image, copy the old `.fwm` to `\OPEN705\PREV.FWM`, and keep `SERVICE.FWM` on the card.
- Boot: time to home screen and to audio; `confirm` OK; splash version = manifest.
- RX: 7.074 USB −73 dBm = S9 ±1 dB; SINAD at −50 dBm ≥ 60 dB HF/50/144 (DIAG08K reference values); band sweep 475 kHz … 432 MHz; PRE/ATT deltas (STATUS.md 955).
- Cold start ×3 with no ICOM priming (M1 gate, D1): level stable within 1 dB.
- Keys/knobs: every printed key; `dialdiv` counts per detent (open since 07); DIAL-B identity (M_RADIO §7).
- Power: charge on DC and USB with the manager on, charge-while-off, low-battery shutdown on a pack, deep standby current, wake by POWER/DC/USB (M_POWER §10 items 2-4).
- SD: settings saved with PWRS on (check §1.2 note), card pulled during save, no-card boot.
- Night rule: AF 0 after power-on unless set.
- TX (M2 only, owner present, dummy load + 30 dB pad + analyzer): every refusal reason provoked; timeout; heartbeat loss; harmonics vs ICOM reference.

---

## 6. Release, versioning and packaging

### 6.1 Versions

- Product: `open705 <MAJOR>.<MINOR>.<PATCH>` (M1 = 1.0.x, M2 = 2.0.x, …) + the 12-hex source build id (same hashing as `build_diag.sh`). The header version text (32 bytes) is `open705 1.0.0 <id>`.
- Service image: `open705-svc <diag version> <id>`.
- Manifest compiled into the image and printed in MENU > System: fw version/id, required sub-CPU version (e.g. 2.11), FPGA CRC (e.g. OWN15 3a1d3870), IF-DSP CRC (22B f133bbca), minimum bootloader `bl_version` (read from the service block, today 0x200).

### 6.2 Artifacts (`./build_release.sh`, Docker, reproducible like `build_diag.sh`)

| File | Use |
|---|---|
| `OPEN705_<ver>.FWM` | product, installable from the bootloader menu as `\recovery.dat`, from `CMD.TXT` `fwinstall`, or from the service image |
| `SERVICE_<ver>.FWM` | diag build without the ICOM TX chain |
| `open705_install.dat` | first install through ICOM's own SD updater (bootloader only, unchanged unless the bootloader changes) |
| `recovery.dat` | copy of `OPEN705_<ver>.FWM`; installed automatically once after the first install |
| `SUB_<ver>.BIN` | embedded in the product too; separate for the record |
| `RELEASE.md` | md5/sha256 of every file, test totals, :8099 log, radio checklist result, licences (GPL-3 + OFL fonts) |

Tools: `tools/fwmpack.py` / `tools/mkfwm.py` (header unchanged: `O705FWM1`, flags 0). A future flag bit could mark "service image" so the bootloader's Info page names it.

### 6.3 Sub-CPU update in releases

The product compares the sub identity/version with the manifest. Update goes through the guarded updater (boot block never written, 0x2000-0xFFFF only, `subprog.c` checks kept) after a confirm screen, with RX stopped. A failure leaves the boot-block updater reachable, and the screen says "repeat update" (as `subflash` does today).

### 6.4 Rollback

`\OPEN705\PREV.FWM` is kept by the installer (the service image or the product's MENU). The bootloader menu "Install open705" with `recovery.dat` = PREV works without any working firmware-main.

### 6.5 Full return to stock (R-RESTORE): what "whole radio" means and how it is met

| Part | Our change | Restore path today | Gap |
|---|---|---|---|
| Main QSPI | bootloader + firmware-main | bootloader Restore ICOM: 16 MiB = ICOM end state (verified in emu and on :8099) | none known; real-radio run pending |
| Sub-CPU application | our 2.11 since 2026-12-08 | service image `subflash icom <705E140.dat>` | **not part of Restore ICOM.** Unknown whether ICOM's own SD updater rewrites the sub-CPU from the .dat. **Verify** (§9). Until then, the documented order is: service image `subflash icom` first, then bootloader Restore ICOM |
| FPGA config flash IC553 | never written (we load into RAM) | none needed | keep the product's "never write IC553" check (`fw-noicom`) |
| EEPROM | never written (D3) | none needed | if D3 changes: add "erase open705 EEPROM block" before Restore |
| IF-DSP / DV-DSP | RAM only | none needed | — |

Proposal: a single "Full restore to ICOM" in the service image that runs `subflash icom` from the card's `.dat`, verifies the ICOM identity, writes `CMD.TXT` with `restoreicom /recovery.dat YES-RESTORE-ICOM`, and reboots. It needs a confirm screen plus the POWER confirmation.

---

## 7. Milestones (each one installable alone, radio usable after each)

### M0: tree split, no behaviour change (emulator + :8099)

1. Create `main/drivers/` and move the driver files listed in §1.2 out of `main/diag/`; update `main/diag/Makefile` VPATH. Gate: diag suites green and DIAG08K behaviour unchanged on :8099 (report 56/0). Risk: medium (big move); mitigate with one commit per driver.
2. `docs/API.md` + `main/firmware/api/o705api.h` (ARCH P0). Gate: owner review.
3. `main/firmware/` skeleton: start.S, link.ld, main loop, boot sequence §4.1 steps 1-7, app home screen showing "RX not started". Gate: `fw-boot` green, :8099 boot + confirm.

### M1: product shell, RX only

1. `rtcore/rx.c` + `main/drivers/ifdsp.c` + `main/drivers/fpga.c` from `m_ifdsp.c`/`m_boot.c`, embedded images only.
2. App ported from `m_radio*.c`, `m_ui_lay.c`, `m_settings.c`, meters, scope, over the API shim.
3. `rtcore/power.c` from `m_power.c` with the gate unchanged; charge-while-off screen.
4. `STATE.CFG`, settings schema, MENU > System and Service (S3), service swap (S1).
5. ADC configured by our FPGA (D1), with no ICOM bitstream or program anywhere in the image.
6. Gate: all `fw` suites green; :8099 checklist; radio checklist §5.3 (RX part) with the owner present for the first install; DIAG08K kept as `SERVICE.FWM` and `PREV`.
- Risk: **High**, because of D1. Medium for the rest.

### M2: TX on our chain (only when the FPGA/DSP TX is ready and the owner lifts the ban for tests)

Prerequisites, each with its own proof:
- FPGA: DAC ball order resolved ("H-design" vs "H-layout", fpga/STATUS.md), `TX_EN` path reviewed, AMS meaning known.
- IF-DSP: the `dsp_trx` variant reviewed and its `tx_safety` test inverted for the armed case.
- Sub-CPU: keep-alive guard (drops TXS/VTXS/UTXS when the main CPU stops; ARCH O4) and a sub-CPU watchdog (missing per OWNER_SESSION known gaps).

Work:
1. OSTM IRQ tick, IRQ-safe drivers (§2.4).
2. `rtcore/tx.c`: state machine off/armed/on; interlocks as in M_TX §9 plus our SWR, Id and sub-silence limits; TX frames through `rf_bus.c` with the refusals relaxed only inside `tx.c`.
3. Po/SWR/ALC/Id meter calibration.
4. App: PTT (mic PTT, SEND, touch TX, VOX later), power setting, TX meters.
5. Gate: `fw-tx` green with the main loop stalled; owner-present dummy-load session (carrier frequency, power steps, harmonics, timeout, every refusal).
- The TX ban flag stays in the image. Lifting it is an owner setting that the API cannot change; the setting is in Service.
- Risk: **High**.

### M3: digital modes and decoders

1. MMU/cache map (MEMORY_PLAN §4) + digi arena; FPU enabled (`softfp`, main/digi/INTEGRATION §2).
2. IQ/audio stream rings; `digi` time-sliced `step(budget)` in the app loop; UTC from GPS/NTP/DCF77/e-CzasPL (ported from `m_ntp*`, `m_lftime*`).
3. Screens: FT8 (default profile), FT4, Q65 (all message types, decision 2026-12-08), WSPR, JT4, PI4, CW decoder.
4. Encoders for TX after M2.
5. Gate: PMU-measured CPU on the radio (ARCH O3), FT4 inside its period, no XRUN for 10 min, off-air decode comparison with WSJT-X.
- Risk: Medium-High (CPU budget).

### M4: CI-V / USB / WLAN API

1. Framed binary API on the second CDC function (ARCH §4.3); host reference client in Docker.
2. CI-V gateway (subset for WSJT-X/fldigi: freq, mode, PTT through the lease).
3. CC3120 TCP transport; BT later.
4. Gate: lease/heartbeat drop when the cable is pulled or WLAN is lost (TX); USB full-speed budget measured; XRUN zero for 10 min.
- Risk: Medium.

Dependencies: M0 → M1 → (M2 ∥ M3 RX-only part) → M4. M3 decoder-TX waits for M2.

---

## 8. Risks and mitigations

| Risk | Level | Mitigation |
|---|---|---|
| ADC (AD9266) cannot be configured without ICOM's DSP (CSB ball guessed P2) | High | FPGA pass-11 test with the owner; SPI bridge in our FPGA or our DSP; D1 decision; keep RX on DIAG08K until it is solved |
| TX on guessed DAC balls / unknown AMS | High | no TX bitstream on the radio before the ball order is proven (bench, scope on DAC pins, `TX_EN` off) |
| Polled → IRQ change breaks bit-banged timing (touch, SCIF3 handshake, SPI words) | Medium-High | introduce the tick in M1 with only a counter; per-driver critical sections; rig timing tests |
| R-RESTORE gap: sub-CPU stays ours after Restore ICOM | Medium | "Full restore" procedure §6.5; verify the ICOM updater's behaviour on :8099 and the radio |
| `confirm()` timing: too early hides crash loops, too late sends good radios to the menu | Medium | confirm after 2 s of main loop, independent of RF; test both cases |
| SD writes with PWRS on (diag avoided them) | Medium | radio test; if a problem exists, buffer the state and write it at power-off with PWRS dropped |
| No card → no settings | Low-Medium | defaults + banner; D3 EEPROM later |
| `main/drivers/` move changes diag behaviour | Medium | equivalence proof by build id (as STATUS.md did) and the full diag suites |
| RAM: image + embedded images + decoders + 2 framebuffers | Low-Medium | link-map check in CI (fail at 90 %); test stores gone from the product |
| CPU for FT4/Q65 with UI and scope | Medium | PMU measurement before M3 commit; scope rate drops while decoding |
| `blupdate` brick window (needed for S2) | Medium | only with the owner and the external programmer; S2 optional |
| Charger rules regress in the port | High impact | `fw-power` = the m_power suite unchanged; the gate stays in `i2c_write()` |

## 9. Must be verified on the radio

1. Our FPGA configures the ADC: cold start ×3, no priming, level and SINAD stable (D1).
2. `confirm()` from the product: result 0, attempt counter cleared; a forced crash loop → bootloader menu after 3.
3. SD write with PWRS on during RX: no audio clicks or spurs, no card errors.
4. Main-dial and DIAL-B counts per detent (`dialdiv`), and which physical knob DIAL-B is.
5. Charge on DC/USB with the manager on in RUN; charge-while-off; DSFR wake flags survive the boot ROM and the bootloader (M_POWER §10.2); deep-standby current.
6. Whether ICOM's SD updater with `705E140.dat` restores the sub-CPU application; the full restore sequence ends with ICOM identity `120E00101E00` and ICOM 1.40 running.
7. Boot time to audio; S-meter calibration unchanged vs DIAG08I verification (±0.2 dB).
8. M2: DAC ball order, AMS, sub-CPU keep-alive drop time, every TX refusal on a dummy load.
9. M3: PMU cycle counts of FT8/FT4/Q65 with UI running.

## 10. Success criteria

- [ ] Power on → home screen and audio with no console, no SD file edits, no ICOM code in the image.
- [ ] Every setting reachable in MENU; settings and band stacks survive power-off.
- [ ] Service image reachable from MENU and back; DIAG08K-level diagnostics still available.
- [ ] Full return to stock documented and proven on :8099 and on the radio.
- [ ] `fw`, `diag`, `boot`, `sub` suites green; :8099 checklist and radio checklist recorded in `RELEASE.md`.
- [ ] M2: no TX path reachable while the ban flag is set; all interlocks fire from the timer IRQ with the main loop stalled.

---

## 11. Owner decisions (2026-12-09)

- **D1:** (a). M1 waits until our FPGA configures the ADC; no ICOM priming in the product.
- **D2:** data from reverse engineering of ICOM's firmware (band frames, relay timing, thresholds) may be used (owner decision 2026-12-09: this is part of the reverse engineering); no ICOM code is run.
- **D3:** settings **only in the EEPROM**, not on the SD card. Constraints: never write ICOM's calibration block; use a free block (EEPROM_SETTINGS_NOTES §3, to be re-verified as unused by ICOM 1.40/1.41); the full-restore procedure must make the radio behave as stock after an ICOM .dat (prove that ICOM firmware ignores or tolerates the block, or erase it as part of "Full restore"). RADIO.CFG on SD becomes an optional export/import only.
- **D4:** GPL-3, sources shipped with releases.
- **D5:** version scheme `YYYYMMDDvNN`, first product release `20261209v01`.
- TX: the ban is lifted for tests into the Siglent through the 50 W 30 dB pad, on our own FPGA/DSP code only.
