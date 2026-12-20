# open705 diagnostic firmware (first firmware-main)

Bare-metal image for the IC-705 main CPU (RZ/A1H). Linked and loaded at 0x20100000, packed as
`out/open705_diag.fwm` (256-byte "O705FWM1" header + payload, `tools/fwmpack.py`). It runs every known
hardware function served by the main CPU and reports PASS / FAIL / SKIP per function on the LCD, the
USB CDC console and `\DIAG\REPORT.TXT` (driver trace: `\DIAG\LOG.TXT`).

**Nothing here has run on a radio.** Version 0.2 ran on the project's QEMU machine (started from flash by the open
bootloader 0.2: 34 PASS, 2 FAIL that are QEMU model limits and are WARN since 0.3). Everything else is evidence
from the Unicorn harness (`emu/diag/`), whose device models were written from the QEMU device sources.

    scripts/build_diag.sh                          # Docker; prints the md5 of out/open705_diag.fwm (always a clean build)
    scripts/test_all.sh diag                       # the 19 suites of emu/diag/ in parallel; logs in out/test_all/
    scripts/dk.sh t python3 emu/diag/test_diag.py  # one suite by hand (test_subdiag: ~12 min)

Shared code comes from the bootloader's tree unchanged (`main/bootloader/core/`, `main/probes/`); the two files kept in the
diagnostics' own variant are in `main/diag/lib/` (see `lib/README.md`). The sub-CPU firmware embedded for
`subflash diag` (`sub_diag_image.bin`) is built from `sub/`; `tools/sync_sub_image.sh` checks that the
two are the same and `tools/sync_sub_image.sh --update` refreshes the copy here after a change in `sub/`.

## Start and console
Entry = load address, ARM state; any mode (it masks IRQ/FIQ itself and sets its own stacks), so both the
bootloader hand-over and the monitor's `go 0x20100000` work. r0: bit 0 = no automatic run, bit 1 = quick
(short RAM/CRC and delays); the bootloader passes 0 = automatic full run. Interrupts stay masked; everything
is polled. The watchdog runs only while the PWRS rail is on. `reboot` = watchdog reset.

Commands: `help`, `list`, `run all`, `run <name>|<group>`, `report`, `watch keys|touch|adc|accel|gps|knobs`,
`tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR`, `tx-disarm`, `page`, `log`, `logv on|off`, `ver`, `reboot`,
and the receive path (0.6): `band`, `bpf`, `lpf`, `preamp`, `att`, `rfpath`, `rfoff` (section "Receive path").
Every command ends with a `=DONE` line. POWER short = next page, held 2 s = POWER OFF (since 2026-12-08, owner's
request; `power: POWER key held 2 s - switching off`, then m_power's rules: charge-while-off when a source charges the
pack, else deep standby - M_POWER.md 6). A long press while a console command blocks the main loop (`subflash`, `ic553`,
`fpga` / `dsp load`, a watch view ...) is refused with a console line, never acted on in the middle of a job; during a
test run the run ends first (as Ctrl-C), then the radio goes off. Touch buttons RE-RUN ALL / NEXT PAGE (RE-RUN ALL is
now only the touch button and `run all`). `ifdsp on` / `ifdsp freq` select the band row themselves (M_IFDSP.md 6). A test that never returned (watchdog reset) is reported FAIL at the next start and
the automatic run is skipped once.

## Tests (order of `run all`)
| name | group | what it does |
|---|---|---|
| clock | core | OSTM0 vs MTU2 ch 2 (P0/64) vs CPU cycle counter: ratios 64 and 12.00 |
| wdt | core | watchdog as interval timer (no reset): 4 overflows of 2.048 ms measured with OSTM0 |
| ram | core | address-in-address + inverse over all RAM the image does not occupy (0x20005000 up) |
| qspi | core | JEDEC id, status (QE), CRC of the first 1 MiB, firmware-main header + payload CRC; read-only |
| eeprom | i2c | RIIC0 0x50..0x53: ACK + 16 bytes each; `i2c_write()` refuses this bus |
| sd | core | card identify, FAT, 4 KiB file written and read back |
| usb | core | USB0 controller state, VBUS |
| lcd | ui | colour bars (visual), frame-buffer read-back, VDC5 running |
| touch | ui | one conversion of the touch controller (BUSY pulse), pen state |
| light | ui | light sensor on AN0 |
| leds | ui | P10_3 / P10_2 / P10_5 one after the other (visual), latch read-back |
| pwrkey | ui | POWER key level |
| supply | adc | DCIN, BTDET, /VBUS pins, BTVIN (AN7) |
| adc | adc | AN0..AN7 single conversions |
| rtc | i2c | RX8130 time read; 1 Hz update on /IRQ = IRQ0 (polled). Writes register 0x1E (UIE) and restores it |
| charger | i2c | BQ25703A ids 0x40/0x78, status, ADC bytes, CHG_OK, PROCHOT; read-only (writes refused) |
| usbdet | i2c | MAX14656 ACK + first registers (expected id value is not documented) |
| accel | i2c | KX123 WHO_AM_I 0x20, data-ready on IRQ4, XYZ plausibility |
| subid, subbl, subana, subspk | sub | stock sub-CPU in mode 2: identity, backlight ramp, six analog values, EXTSPK |
| rails | rails | latches of UPWS/SDPWS/LCD_PWS/LCD_ON; PWRS on/off with the key-ladder pull-up voltage as read-back |
| keys, knobs | panel | (PWRS) raw ladders + key bitmap; encoder lines + main dial counter (MTU2 ch 1) |
| jacks | rf | TCON, EKEY, SEND-in, mic PTT, key jack (AN4/5), mic U/D (AN6): inputs only |
| plllock | rf | UNLK line, read only (the PLL is not programmed) |
| gps | radio | power-up, `@GSTP`, `@GVI` version, `@GSP`, NMEA checksum count, power-down |
| wlan | radio | CC3120 power-up, init-complete message, device version, power-down; no connect/scan |
| bt | radio | power-up frame `FE F1 15`, version `0F`, power-down; radio enable `01 01` never sent |
| fpgaid, fpga | dsp | (PWRS) config flash id (read-only); passive-serial load, CONF_DONE, nCONFIG low again |
| ifdsp, dvdsp | dsp | (PWRS) IF-DSP boot + six identity words; DV-DSP version frame |
| beep | dsp | (PWRS) receive-only DSP set-up, beep on 150 ms at reduced level, off, 48 kHz FRM measured |
| rfbus | rf | (PWRS) RF/PA shift registers with RESL LOW (outputs off): frames clocked, every edge read back |
| bands | rf | (PWRS) receive path: all 29 band-table rows with the stock RX frames and relay pulses, RESL high, then `rfoff` |
| txreq, txseq, txcarrier | tx | only after `tx-arm`; never in `run all` (see below) |
| sdident, sdself, sdgpio, sdled, sdadc, sdinputs, sdpll, sdfpga | subdiag | the FD commands 01-05, 07, 10-14 of the open sub-CPU diagnostic firmware; SKIP while the sub-CPU runs ICOM's |
| sdee | subdiag | FD 06 + 02: one sub-CPU EEPROM counter write; `run subdiag` / `run sdee` only, not in `run all` |
| txgate | tx | open sub-CPU firmware only: FD 20/21/22 gate logic (refusals, 20 ms window, TX_OFF), ends with TX off. (The continuous gate of 2.00, FD 30/31, is used by `tx on`: M_TX.md section 5) |

Rails other than PWRS are in use by the image itself (console, SD, LCD), so they are reported, not toggled.

### Receive path (0.6): `band`, `bpf`, `lpf`, `preamp`, `att`, `rfpath`, `rfoff`
Bit map, sources, confidence and the frames of every row: **`main/diag/RF_PATH.md`**. Code: `main/diag/rf_path.c`.

    band 7.074          stock receive frames of the row that holds 7.074 MHz (a decimal point = MHz)
    band 6              table row 6 (a plain number 0..28 = row)
    bpf B0..B8|vhf|uhf  band-pass select bits only (vhf = VUF2 108-200, uhf = VUF3 400-470; also vuf1|vuf2|vuf3)
    lpf L1..L7|none     low-pass relay only: old one reset, 4 ms, new one set
    preamp off|1|2      HF: P.AMP 1 / 2; rows 25-28: the one V/UHF pre-amplifier
    att on|off          HF attenuator (rows 25-28: stock keeps HATONS set, no change)
    rfpath              frames on the chains, pins, relays, and the selection in the words of the emulator's decoder
    rfoff               idle: chains zero, RESL low, DAC selects released, RXS/VRXS/URXS low, PWRS given back

The first of these after idle takes PWRS (stock idle pin set + watchdog guard, as the `rfbus` test), sends the stock
power-on sequence (chains zero, DMSTB / DPSTB high, RESL high, every relay reset for 30 ms) and then the selection.
`band` always starts from pre-amplifier and attenuator off. The selection **stays** (PWRS on, outputs enabled) until
`rfoff`; any `run ...`, RE-RUN ALL, `reboot` and a CPU fault end it first. While it is on, log / report lines for the SD
card are queued (as on the INPUTS page). Every command prints the frames and a line `RX-BPF: ... | LPF: ... | TX: ... |
preamp: ... | HF ATT: ...` in the format of the shared emulator's `filters` string, so the two can be compared.
No transmit function: no DAC word, no SCTXS / TRAS, no sub-CPU frame; frames with TXIFS, HFTXFS or the HTX set coil are
refused in `rf_bus.c`. The TX drive-filter selects (TXF1S..3S, VTXFS, UTXFS) are part of the stock receive frames and are
sent as stock sends them.

### Group tx
`txreq`: sub-CPU mode 0 + frequency + TX bit, SCTXS stays low. `txseq`: RXS low, 3.5 ms, SCTXS high, back.
`txcarrier`: both together with all 16 DAC channels written 0 - **no RF is produced**: the RF-chain TX word,
bias/drive DAC values, the DSP carrier word and TRAS are not documented, so the test stops there and says so.
The frame `FC 1A 01 FE` (TX enable byte) is an ASSUMPTION: the stock frame that writes it was never captured.
`tx_all_off()` runs on every exit and from the fault path (`safe_state()`).

### Sub-CPU firmware: `subflash` (never part of `run all`)
`subflash check` reports the embedded image, the identity and (open firmware) version + flash CRC; it writes nothing.
`subflash diag REPLACE-SUB-FIRMWARE` installs the embedded open sub-CPU diagnostic firmware (`main/diag/sub_diag_image.bin`,
built from `sub/` of this tree), `subflash icom <path.dat> REPLACE-SUB-FIRMWARE [openstub]` puts ICOM's application back
from an official firmware file on the SD card (default: with ICOM's own RAM stub from that file). Both go through ICOM's
boot block updater (`main/drivers/subprog.c`); only 0x2000-0xFFFF is programmed (checked in `subflash.c` and again in
`subprog.c`), the boot block is never written. Without the exact word nothing is sent. The same on the LCD page
SUB-CPU (buttons CHECK / INSTALL DIAG / RESTORE ICOM = `\DIAG\SUB.DAT`; the two installs need a second touch within 5 s).
After a failure the text says whether the application is still there; if not, the boot block updater stays reachable
and the same command is run again. `subflash guard` shows the range rule refusing out-of-range jobs (no traffic).
The sub-CPU link accepts and sends FD frames only when the identity read in this session starts with "O705".
Emulation: `emu/diag/test_subdiag.py` (main firmware against the real boot block + application in `emu/diag/subemu`).

### Never done by this image
EEPROM writes, charger writes, flash program/erase of any flash (except the sub-CPU application by `subflash`), SCTXS/TRAS high or DMSTB/DPSTB driven
LOW outside group tx (0.6: both are held HIGH = inactive while the receive path has RESL high), ESTA low, RESL high outside
group tx and the receive path, a DAC word outside group tx, sub-CPU frames outside the allow-list
(`main/drivers/subcpu.c`), HIZS / SCRES (except inside `subflash`) / MD_BOOT2 / WLAN-flash pins, REFV other than as PWM1G while PWRS is on (20261220v77: `m_ref.c` sets the
stock reference trim whenever PWRS rises, `ref` on the console). The harness flags each as a violation.

### UNKNOWN - not tested (listed after every `run all`)
fan/thermal actuator, fuel gauge (BAT_TX/RX), HIZS, PSVS, SCEN, MD_BOOT2, USB_INT, REFV trim (set, its effect not measured), PCM2901.
(Closed 2026-12-08, `sub/PARITY.md`: sub-CPU report bytes 0x0F-0x1E are always zero in ICOM's application
(0x0800328C); command bytes 0x16-0x19 do not exist - its command struct is 22 bytes and a higher offset drops the frame.)

## Sources reused
Unchanged, compiled in: `main/bootloader/core/{util,sha256,sdhi,diskio}.c`, `main/bootloader/core/fatfs`, `main/bootloader/core/usb/usb0.c` (by inclusion),
`main/probes/common/{lcd,rails}.c`, `main/probes/panel/touch.c`, `main/probes/dsp_boot/main.c` + `dsp_common/dspfpga.h`,
`main/probes/audio_common/{dsplink,aud}.c` (by inclusion).
Copied and changed: `main/drivers/subcpu.c` (from `main/probes/common/subcpu.c`: allow-list also takes `FC 0D 08 FE` and,
in an armed tx test only, the frames `diag_tx_frame_ok()` accepts); `main/drivers/qspi.c` (read-only part of
`main/bootloader/core/flash.c`); `main/diag/start.S` (from `main/bootloader/core/start.S`). New from the notes: `main/drivers/rf_bus.c` (RX_CONTROL 5.2).

Since milestone M0 of the product firmware (docs/PRODUCT_FW_PLAN.md 1.2, 2026-12-09/10) the hardware drivers live in
`../drivers/` (main/drivers/), shared with the product firmware `../firmware/`: `bootconf.c`, `qspi.c`, `subcpu.c` + `sub_diag.h`, `subprog*.{c,h}`
+ `subprog_stub_blob.h`, `rf_bus.{c,h}`, `i2c.{c,h}`, `dsp_link_inc.c`, `dsp_aud_inc.c` (moved, not copied; the paths
`main/diag/<file>` above mean `main/drivers/<file>` now). `Makefile` compiles them exactly as before (VPATH / -I../drivers, link order by
file name); proof: the tree after the move built with DIAG08L's ids gives DIAG08L byte for byte (md5 05e4e82c...).

## Changes in 0.2 / 0.3
- **Time base**: every delay comes from OSTM1 (free-running, P0 = 32 MHz, scaled to 384 MHz units in `ccnt_read()`,
  start.S); the PMU cycle counter is only a fallback and `clock` reports its ratio as information (QEMU: 31.25).
- **RIIC**: `i2c.c` follows the stock driver's register order. On a controller that shows TDRE it uses ICSR2 flags only
  (radio, QEMU RIIC2). If TDRE never appears after START (QEMU's legacy engine on RIIC0/1) it reads the pending RIIC
  requests from the GIC distributor with nothing enabled - an accommodation for that model only.
- **rails**: second read-back of PWRS through FPGA nSTATUS (P2_3); ladders that stay at 1023 are named in the text.
- **Pin read-back** (`rf_bus.c`): PPR with PBDC; if PPR does not follow outputs that are known high (QEMU), lines are
  judged on the latch and the result says `pins n/a`.
- **dsp group**: image sources are decided from the flash region heads, not from the JEDEC id; the DSP link reads
  pending replies before sending, as stock does.
- **WARN** (0.3): fourth result state = the function works, one check is not conclusive here; counted separately
  (`run N done: a PASS, b FAIL, c SKIP, d WARN`). Used by `fpgaid` (READ serves all four regions but RDID is not
  answered: QEMU's IC553 has no RDID; a real IS25LP016D always answers) and `beep` (all words accepted, identity good,
  frame clock at exactly 2 x 48 kHz: QEMU clocks P2_9 at a fixed 96 kHz). Any other deviation is still FAIL.
- **Boot confirmation** (0.3, `bootconf.c`): bootloader 0.2 passes r1 = 0x20004000 = service block ("O705BLSV", CRC-32);
  `diag_confirm_boot()` calls the block's `confirm()` once, right after the console is up and before anything uses the
  SPI flash controller; the result is a report line, the bootloader text is on the LCD title line and in `report`.
  No valid block (monitor `go`): skipped. The page 0x20004000-0x20004FFF is never written (RAM test starts at 0x20005000).
- `watch accel` draws a tilt box on the LCD; `subid` accepts an open sub-CPU firmware (identity "O705...").

## Changes in 0.4

- **`subflash icom <path>` failed with "FatFs error 1: card not readable"** and left the SD side dead until a reboot
  (`run sd`: "create SDTEST.BIN: FatFs error 1"). Cause: `subflash.c` used FatFs without `fsg.h`, so its `f_open` /
  `f_lseek` / `f_read` did not arm the 20 s call deadline of `main/bootloader/core/diskio.c`; with the last SD call more than 20 s ago the
  first sector read hit the stale deadline and latched `fs_timed_out`. Fixed by the include. Emulation test `realpath`
  (`emu/diag/test_subdiag.py`): 1 GiB FAT32 card with 4 KiB clusters, `/IC-705/705E140/705E140.dat` (12279020 bytes,
  fragmented), 25 s pause before each command; a missing file leaves the card usable.
- **Stale sub-CPU identity** after `subflash diag` (sdident FAIL "FD 01 says O705D1, report says 120E00101E00"): the
  `subdiag` tests now request the identity again at the start of every test instead of using a cached one.
- Result texts of `sdinputs`, `sdpll`, `sdfpga`, `txgate` shortened to at most 95 characters. `sdinputs` now reads
  `KI <4 ladders> keys <bitmap> XFC SPK IN4-9 <VIN TEMP ALC BT VDL THML>`.

## Changes in 0.5

- **SD card re-detection** (`out.c`: `sd_poll`, `sd_use`, `sd_drop`). The idle loop watches the SDHI card-detect bits
  (SD_INFO1 bit 5 level, bit 3 / 4 removal / insertion latches). Removal: one log line, the mount, the two output
  files and the latched FatFs time-out are dropped. Insertion: one log line; 0.5 s later the idle loop makes one
  attempt to initialise, mount and re-open `\DIAG\LOG.TXT` / `REPORT.TXT` (queued lines go to the new card).
  Every SD user (`run sd`, `subflash icom`, the file writer) calls `sd_use()` first; it also re-initialises when the
  last transfer failed or timed out (card state unknown). `sd` retries once after such a failure. Without a card
  `sd` is SKIP "no card in the slot" at once. If a card works at start-up while card-detect reads "absent",
  card-detect is ignored for the session (logged). No change in `main/bootloader/core/`.
- **LCD page INPUTS** (`inputs.c`; the page after SUB-CPU - since the merge GPS follows it in the cycle; NEXT PAGE / POWER short / console `page inputs`, `page <n>`): live
  key bitmap + names, the four ladders, POWER key, encoders A/B/C and main dial (counts since the page was
  entered), touch position and pen state, PTT / SEND-in / TCON / EKEY levels, key dot / dash and mic U/D (ADC).
  Only changed rows are redrawn. PWRS is taken when the page is entered and released when it is left (same
  `rails_get` / `rails_put` and watchdog guard as `knobs` and `watch`). A console command, RE-RUN ALL and a fault
  suspend the page (PWRS off for their duration); the main loop brings it back. While the page is shown nothing
  is written to the SD card (rails on), the lines are queued. A short POWER press still means "next page".
- `watch ...` also ends on a touch (new touch, anywhere; in `watch touch` only in the bottom button strip).

## Changes in 0.6

- **Receive path** (`rf_path.c`, `RF_PATH.md`): commands `band <MHz>|<row>`, `bpf`, `lpf`, `preamp`, `att`, `rfpath`, `rfoff`
  and test `bands` (group rf, part of `run all`). All 29 rows of the stock band table; frames,
  their order and the relay pulse timing are those of the stock routines, which the emulation tests execute from the
  user's 705E 1.40 file and compare frame by frame (`emu/diag/stockrf.py`, tests `band_*`, `preamp_att`, `bpf_lpf`,
  `rfoff*`, `bands` in `emu/diag/test_rf.py`).
- **RESL is raised for the first time outside group tx** - by the receive path only, with DMSTB / DPSTB driven high and
  read back first (the order is safer than stock's; see RF_PATH.md section 5). `rf_bus.c`: `rfb_outputs_on/off`,
  `rfb_reopen`, `rfb_rx_rf`, `rfb_rx_pa`. The harness policy changed with it (`emu/diag/rfrig.py`, `rig.py`): RESL high
  outside tx is a violation unless both selects are driven high; a select driven low, a DAC word, TXIFS / HFTXFS on
  enabled outputs, the HTX set coil, a coil energised for more than 100 ms, set + reset coil of one relay together are
  violations. Three older assertions "RESL never high during `run all` / `run rf`" were replaced by "low again at the end".
- The stock DAC words after RESL (set-up `009` / `FFC` / `FFF`, zero to 16 channels) are **not** sent: the DACs stay in
  their reset state and are never selected.
- `rfbus` is unchanged (RESL low) and now starts from `rfoff`, like every test.
- Renamed for the merge into the main tree (clash with `main/bootloader/core/svc.h` names there): `led_mode` -> `diag_led_mode`,
  `key_since` -> `diag_key_since`. No behaviour change.

## Merged tree `open705_all` (still 0.6)

(Since 2026-12-06 this is `main/diag/` + `emu/diag/` of the one open705 tree, next to the bootloader and the
sub-CPU firmware (`sub/`); `open705_all` and `open705_sub` were the work trees before. Where sources and documents
say `open705_sub` (the former sub-CPU work tree), read `sub/`. Source comments were left as they are: some of them
are text inside the image.)

One tree from three: diagnostics 0.6 with the modules bt, dvdsp, ifdsp, wlan, gps, power, tx and the open sub-CPU firmware 2.00
(`open705_mod_subtx`), the harness / test fixes of `open705_merge` (`emu/svcemu.py` `Machine.call()` runs the callee in its own
instruction set and reports a call that does not return; `test_subdiag.py` `call_thumb`, page expectations of `lcd`; the duplicated
unreachable `subflash` line in `main.c`), and the module AUDIO of `open705_mod_audio` (`M_AUDIO.md`; console `audio ...`, group
`m_audio`, LCD page AUDIO, `emu/diag/m_audio_rig.py`, `test_m_audio.py`).

LCD pages of the merged firmware (ui.c): the NEXT PAGE cycle is result pages, SUB-CPU, INPUTS, GPS (= INPUTS + 1), then the
first page again. Outside the cycle, each with a page number of its own and entered only by its command: POWER = INPUTS + 2
(`power page`), TX = INPUTS + 3 (`tx page`), AUDIO = INPUTS + 4 (`audio on` / `page audio`). NEXT PAGE / POWER short on any
of the three leads to the first page; `page <n>` addresses the pages of the cycle only.

Decided while merging (details and tests in the module documents):
- **Audio and the IF-DSP receiver** (M_AUDIO.md 9, M_IFDSP.md 7): with `ifdsp on ...` the audio module uses the receiver's DSP
  session and changes only its own bits through the receiver module (`audio vol` = the receiver's AF setting, `audio mute` =
  bit 11 of its word 01, `audio route` = bits 9:8 of its word 02; `audio tone / play / rec / meter` send no command word at all).
  Without the receiver it boots the DSP for itself as before - now through `m_audio_glue.h` at the end of `t_dsp.c` instead of
  a second copy of that file.
- **Audio and transmit** (M_AUDIO.md 10): never together. No audio session while the transmit module is on, `tx on` closes one,
  an `audio ...` line that arrives during transmit is refused; the transmit-modulation slot of DCR_PLAY is zero in every frame.
- **Modulated transmit** (module TXMOD, `m_txmod.c`, `M_TXMOD.md`; suite `diag-m_txmod`): `tx mode | mic | tone | two | wav |
  micgain | moni | ctcss | cw | key | mod`. USB / LSB / CW / AM / FM with the stock IF-DSP words, modulation from the microphone
  or from the main CPU in the transmit-modulation slot of DCR_PLAY (a stream owned by this module, only while keyed), CW key
  words. Default `tx mode auto`: the receiver's mode while the receiver is on, else the adjust-mode carrier as before.
- **Time** (module time, `m_ntp*.c` + `m_time_lf.c`, `M_NTP.md`; suite `diag-m_ntp`): `ntp ...` (SNTP client over WLAN), `time ...`
  (chrony-style client, the one selector `time source off|gps|ntp|chrony|auto|dcf77|eczas`, `time lf ...`, `time status` with
  all five sources). One writer of the RTC at any moment; `gps rtc auto` and `ntp auto` are aliases of the selector;
  `m_time_shutdown()` before `reboot` and deep standby. The RTC path and the UTC offset are the GPS module's
  (`m_gps_rtc_read / _write`, `m_gps_tz`).
- **Screenshot over the console** (`m_shot.c`, `SHOT.md`, `tools/screenshot705.py`; suite `diag-m_shot`): `screenshot usb` sends the
  picture the LCD controller scans out (frame buffer and format read from the VDC5 registers) as a BMP in base64 with length and
  CRC-32; `screenshot [<file>]` writes it to the card (`\OPEN705\SHOTnnnn.BMP`); `screenshot info` prints the registers; alias `shot`.
  The line does not end a running audio session, time-signal decoding or the INPUTS page.
- **WLAN modes** (M_WLAN.md "Two modes"): `wlan mode sta|ap` (stored, `wlan on` comes up in it), the access point set up as
  stock does (192.168.59.1 / 24, DHCP .10 - .19, one station; `wlan ap max <1..4>`).
- **Long-wave time signals** (module m_lftime, `m_lftime*.c`, `M_LFTIME.md`; suite `diag-m_lftime`): `lftime sync|start|stop|
  status|delay|gain` - DCF77 77.5 kHz and e-CzasPL 225 kHz decoded from the receiver's audio (`audio_sink_set()` tap of module
  AUDIO), the receiver borrowed and given back (`mif_save / mif_restore` - the way back goes through the receiver's hold and
  lock wait as a retune does -, `rfp_save / rfp_restore`). In the selector they are on-demand sources: a run only while the
  receiver is idle, the operator comes first (M_NTP.md "Long-wave sources").
- **DCF77 at the IF-DSP's audio level** (M_LFTIME.md 5a): ICOM's DSP program holds the tone on DCX_REC at -6 dBFS peak and
  passes the second marks with AGC slow (measured on the DSP program). The decoder overflowed a 32-bit sum above -7.4 dBFS
  ("second marks not found, depth 0 %", carrier "-24 dBFS" on the shared emulator): fixed. The gain search (RF gain down with
  the fastest AGC until the marks are there, then the same with AGC off, judged by the marks alone) is kept for a receiver that
  would remove the marks; it does not start on ICOM's DSP program with AGC slow.
- `fw.c`: a CPU fault inside a test also resets the audio session state (`audio_fault_reset()`).

## Changes in 0.7

- **Module RADIO** (`m_radio.c`, `M_RADIO.md`; suite `diag-m_radio`): the operator application, RECEIVE ONLY.
  - LCD page RADIO (`radio on` / `page radio`): big frequency, band / mode / filter / step, S-meter bar (8 readings a
    second), AF + MUTE, PRE / ATT, and a TX button that only says "TX disabled".
  - Main dial tunes by 10 Hz / 100 Hz / 1 kHz / 10 kHz (STEP button, MULTI push). DIAL-B sets the AF (default 10, already
    in the first operate block). AF/RF-SQL push = MUTE (AF 0 + AF gate closed; the S-meter keeps working).
  - Bands 630 m (472-479 kHz) .. 70 cm with a memory per band in RAM.
  - Console `radio on|off|status|cfg|freq|band|mode|fil|step|af|mute|unmute|pre|att`.
  - Power-on start from `\OPEN705\RADIO.CFG` (`autostart`, `runall`, `freq`, `mode`, `fil`, `af`, `mute`, `step`,
    `dialdiv`, `usbaf`, `fpga` + `fpgacrc`: an own FPGA only with its CRC or from the built-in own list, otherwise ICOM's
    from IC553). USB AF (word 01 bit 14) is on by default.
  - m_boot: own list `allow_own` = open705 fpga r9 (`OWN10.RBF`, 20d6ee67, 358482 bytes) and r8 (`OWN9.RBF`, 1364aedf).
    `fpga opt` gain decode: XOR 1 for r9 (by CRC), XOR 2 before. `fpga load` takes it without
    `LOAD-OWN-IMAGE`; `fpga disc` and `ic553 extract` still count only ICOM's image.
  - Console lines other than RADIO's own and read-only ones end RADIO first; `run ...`, RE-RUN ALL, a long POWER press
    and a fault do the same.
- New calls, no copies: `mif_start_with` / `mif_error` / `mif_s_text` (m_ifdsp), `rfp_set_preamp` / `rfp_set_att` /
  `rfp_att` (rf_path; `preamp` / `att` use them, same frames), `m_boot_fpga_auto` (m_boot; shares the trial with `fpga load`).
