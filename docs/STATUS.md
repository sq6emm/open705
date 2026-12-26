> **2026-12-17 restructure:** the sources moved into one directory per chip; paths in the history below are the old ones. Old -> new: `boot/` -> `main/bootloader/start/`, `svc/` -> `main/bootloader/core/`, `fw/` -> `main/firmware/`, `diag/` -> `main/diag/`, `inst/` -> `main/installer/`, `drv/` -> `main/drivers/`, `digi/` -> `main/digi/`, `probes/` -> `main/probes/`, `fonts/` -> `main/fonts/`, `subcpu/` -> `sub/`, `ifdsp/` -> `dsp/`, root scripts (`build*.sh`, `test_all.sh`, `run_tests.sh`, `run_qemu.sh`, `dk.sh`) -> `scripts/`; `fpga/`, `emu/`, `tools/` stay.

# fw 20261226v03: one firmware - charging while off + HM-243 keys + one MUTE + CESSB (branch combo, 2026-12-26)

- **Owner 2026-12-25/26:** "zrób jeden firmware z ładowaniem i HM-243", then "zrób merge CESSB". combo = charge-off (v60, below) +
  mic-keys + cessb (v50, below).
- **HM-243** (MUDL = AN6 resistor ladder, sampled every 5 ms in the 1 kHz interrupt, rtcore/mickey.c): levels measured on the owner's
  microphone with `mic` (10 bit): B 93, A 204, UP 364, DN 560; windows +-45 (A 159-249, B 48-138; UP 312-397, DN 509-597 from the stock
  reader). MENU > Receiver > Mic UP/DN speed (Slow / Fast), Mic key A / Mic key B (default A = VFO A/B, B = MUTE). Held UP / DN
  repeats. No key acts while transmitting. A stale EV_STATE frequency echo no longer undoes quick tuning steps (radio.c freq_stale_echo).
  v03: the interrupt keeps the last 64 AN6 samples (320 ms) and mickey_poll() steps through every one: a main loop slowed to 40-50 ms
  passes (drawing "MUTE off") saw a 100 ms A press too late and lost it (fw-mic ab_functions RED on the first v03 build).
- **One MUTE** (owner 2026-12-26: MIC key B gave no message, AF held did): AF/RF/SQL held, a MIC key set to MUTE and the on-screen MUTE
  action all call rad_mute_toggle() ("MUTE" / "MUTE off").
- **On the radio:** 20261226v02 (charging + HM-243 + MUTE): owner confirmed charging after POWER-off, UP / DN / A / B and the MUTE
  message. v03 (+ CESSB) installed with CESSB OFF (default); the CESSB transmit measurements (Siglent through the pad, minimum power
  first) are still to do.
- **Size:** the CESSB merge put IMAGE 2 KB over the 90 % sizecheck; app/radio.c and rtcore/mickey.c joined THUMB_SRCS (main loop only):
  IMAGE 1879792 B (89.6 %). Command queue NQ 128 (3 mic keys + 2 CESSB keys). Tests that stub an application function with an ARM
  bx lr (fw-boot splash_timeout, fw-power key_off_on_splash: rad_ui_start) use test_fw_boot.stub_return(), which writes the Thumb bx lr
  for a Thumb function. The rig's IT repair also rejects a candidate with a push inside the would-be block (rigs without fw.sym).
- **Test rig** (emu/svcemu.py `_it_fix`): the Thumb IT-state repair at a chunk boundary looked back into the literal pool of the function
  before (v61: spot.c's word 2027bfca read as "it gt" 4 bytes before p_sock_drop), set the IT state and the next ldr r4 was skipped ->
  dabt at 2014934c in fw-ui / fw-input / fw-state / fw-power. The search now stops at the start of the PC's own function (fw.sym; Thumb
  functions carry bit 0 there, masked). The firmware was not at fault.

# fw 20261225v60: charging while off (branch charge-off, 2026-12-25, emulator only, not on the radio)

- **Owner 2026-12-25 (important bug):** after switching off with the POWER key the radio does not charge the battery - and it should
  (the stock radio charges while off). The
  deferral of 2026-12-16 (below: "Charge-while-off ... is NOT ported") is done, ported from main/diag/m_power.c (charge_off_enter /
  charge_off_poll / deep_standby). Design in the header of `main/firmware/rtcore/power.c` (3. and 4.).
- **Power-off** with a supply (DC, or USB classed / still being classed) + a pack, the manager not switched off by `charger off`, the
  pack not FULL / TIMEOUT, no chip fault and no hold a wait cannot clear (vin / sense / chip / chgok) = **charging while off**: the
  operating state flushed, receiver stopped, safe_state as before; then backlight 0, touch / LCD / LCD rail off, power LED off, every
  port-mode pin released as in deep standby except the sub-CPU link (SCTXD P5_3, SCTRG P7_11 - needed for the TEMP report) and the
  CHARGE LED (BATTDS P10_5). Only power_poll() runs (its own loop; watchdog fed, hang detector's pass count). Otherwise deep standby.
- **Profile**: ICOM's OFF profile from the existing table (0x202d7cf2 block 2, main/diag/M_POWER.md 4 "off" column: DC 960 mA,
  USB1..4 192 / 448 / 704 / 960 mA, the off time limits, e.g. DC + AN7 < 0x338 = 660 min). No new register value: the gate and
  `power_charger_write_allowed` are unchanged (<= 960 mA was already allowed). A charge running at the power-off restarts on the off
  profile (its limits then are the off ones). Every guard stays (no temperature report = no charge; hot / cold / notemp = WAIT).
- **End** (-> charger inhibited, deep standby): supply removed / not usable, pack gone, FULL, TIMEOUT, a non-transient hold for 1 s,
  a chip fault after 30 s of the LED's 1 Hz. hot / cold / no temperature: it waits (as diag). No periodic re-check after FULL with the
  supply still there (diag / stock have no timer wake); the next start recharges below count 879.
- **Wake arming** (DSSSR, falling edges): POWER always; DCIN / VBUS each only when that supply is absent at the entry, BTDET only with a
  supply and no pack (subset of stock 2418, so a supply present at the entry cannot wake it again at once); `charger off` = POWER only.
  Off on the pack alone (incl. low battery) = POWER + DC + USB (2408): plugging DC / USB wakes into the charge-only start, which now
  CHARGES (dark) instead of the old "not in this build" screen (app_charge_screen / app_charge_poll removed).
- **POWER while charging off**: the key that switched off is ignored until released; a press < 2 s = charger inhibited, DSFR flags
  cleared, watchdog reset into the normal start; held 2 s = charger inhibited, deep standby.
- **Tests** (fw-power, RED on the unchanged source built as 20261225v60, all 8 failing: no charge-off, DSSSR 0400, charge-only manager
  off / screen lit, no restart on a press): off_charge, off_charge_ends, off_nosupply, wake_charge (DC and USB), wake_unplug, wake_key,
  wake_notemp + lowbat_off (DSSSR 2408 now). fw-boot charge_only rewritten (dark, back to standby when it cannot charge).
  GREEN on source id 9f917408f3c2 (`out/fw/OPEN705_20261225v60.FWM`, md5 4e4c8c32c4e06e6c8b2f60e2799b738a): fw-power 33/33, fw-boot
  12/12, fw-state 22/22, fw-input 17/17, fw-console 14/14 (bootmenu needs out/open705_bootloader.bin copied in), fw-ui 23/24 then 24/24:
  the `meter` golden renewed after viewing (the RX needle 1 px off, 133 px - the known needle-timing artefact of a code-layout shift,
  as 2026-12-22 v98; power.c does not draw).
- **Not verified on the radio (check there):** charge current while off (expect up to 960 mA on DC; Iin on the bench supply), the
  CHARGE LED while off, the TEMP report while off (backlight 0, sub-CPU awake), wake on DC / USB plug (DSFR survives boot ROM +
  bootloader, M_POWER 10.2), no wake on unplug / with the supply present at the entry (edge logic), the POWER short press / 2 s hold
  while charging off, the bootloader's boot screen lights briefly on a supply wake (bootloader, unchanged), standby current.

# fw 20261225v50: CESSB, Controlled Envelope SSB - GitHub issue 12 (branch cessb, 2026-12-25, emulator / model only, not on the radio)

- **Request** (BG7JAF, issue 12): more mean talk power at the same PEP for a QRP radio, by shaping the complex envelope after the SSB
  modulator instead of the -4 dB peak limiter alone. Off by default, can be switched on: MENU > Receiver > CESSB / CESSB level (1..12 dB,
  default 6), right after TX bandwidth; stored as `cessb` / `cessblvl` (codes Ce / Cd); RT-core keys `txcessb` / `txcessbl`; console
  `tx cessb on|off|<1..12>`; `tx status` line with the IF-DSP words E7F (gain now), E80 (lowest since the key), E81 (state).
- **IF-DSP 27E** (dsp_trxconv, the product image; 27F = the dsp_trx twin), `dsp/src/cessb.inc`: 7E 0E mm dd; a 136-frame (2.83 ms)
  look-ahead gain on the Hilbert modulator's I / Q, blocks of 8 frames, erosion over 16 points + 16 Hann taps (gen_tx_tables.py TXCSH),
  |z| <= 0.9999 x the SSB ceiling by construction (tx_alc stays as the backstop and never acts: E5F 1.0); the 23S limiter's SSB target is
  raised by the level while it runs (slewed 10 ms). Voice USB / LSB with the mic mix and the voice word 00 only (never USB-D / LSB-D,
  7E 02 01 / 02 / 03, CW, AM, FM, RTTY, DV, TUNE). On / off from the next key, the level at once. The call sites replace one
  instruction each (tz_alc, tr_cta, tc_ext, ap_init, board.inc dm45): every routine of 27C keeps its address. CESSB off: DFX_TXIF of
  27C bit for bit (txcheck `cessb` against the delivered O705RX27C.LDR). Speaker slack SPK_PRE 3 -> 4 at every key (cosim txpoll 60 %
  stalls ran SPORT2 B dry once with the longer boot stream; 27C plus 400 words of boot padding does the same).
- **Model results** (dsp/tools/txcheck.py group `cessb`, check.sh step 12; hts1a speech of codec2 at -20 dBFS RMS, mic gain 25 %): mean
  power at the same ceiling +2.9 / +5.3 / +6.9 / +8.2 dB at levels 3 / 6 / 9 / 12 dB, peak-to-average 12.2 -> 8.5 dB at 6 dB; max |z|
  0.26443 against the ceiling 0.26446 (x full drive) under two-tone, speech bursts, a whistle +10 dB, the key-up transient and noise
  bursts; speech beyond +3 kHz -79.6 dB re in band (default chain -89.2), worst 2048-frame window beyond +-3 kHz -73.2 dBc (-77.4),
  opposite side band -63.1 dB (-66.8); a steady tone: no gain limit cycle (envelope ripple = the default chain's). Budget: +~80
  instructions a frame, worst transmit case 2278 of 2500 (LSB over-driven, CESSB 12 dB, 48 kHz TX panorama).
- **Product**: transmit pair OWN22AT + 27E (DSP_T_CRC 8710a103, 134992 B: MANIFEST, images.S, images.c); the application's command
  queue 112 -> 120 (the two new keys asked for at start left it one short: the operating state request was dropped - fw-state restore,
  fw-ui home); the `tx` console buffer 3200 -> 3600 (the CESSB line).
- **Radio**: NOT installed, NOT measured. The owner's procedure first (50 W 30 dB pad -> Siglent at minimum power: two-tone and recorded
  speech, peak vs average, the mask against CESSB off at the same PEP; then 5 W battery vs 10 W DC; then on air with a second station).

# fw 20261224v01: the online update from GitHub Releases (branch ota-releases, 2026-12-24, emulator only, not on the radio)

- **Owner 2026-12-24:** "Repo git już jest otwarte, dorób aktualizacje ota na bazie releases żeby dało się wybrać z listy która
  chcemy wgrać" (the repository is public: an OTA update from the releases, picked from a list). Decisions of 2026-12-17 kept: in the
  radio over WLAN, the package without the bootloader by default, no token, the region's packages only. docs/OTA.md.
- **rtcore/ota.c** (new): release list `GET api.github.com/repos/sq6emm/open705/releases?per_page=10` parsed as it streams (chunked
  or not), the family's assets only (bl_family E / J), installed / newer / older / pre-release / "no package for this radio"; the
  `.sha256` file and the package via github.com -> 302 -> release-assets.githubusercontent.com (redirects to GitHub's hosts only),
  into `\OPEN705\OTA.PRT`, resumed with Range (5 times; a 200 = from byte 0 again); size + SHA-256 (+ the API's digest) checked, a
  mismatch deletes it; staged as `\recovery.dat` (an old one kept as `\recovery.sav`) + `\OPEN705\CMD.TXT` (`nonce`, `recovery`, `boot`)
  + `ALLOW_BL.TXT` for the bootloader variant; reset. The bootloader is unchanged. TX refused (ARM / PTT) while it runs; battery
  rule power.c `power_ota_ok` (a supply, or >= 50 % and not low); card free space from the FAT's cached count (sd.c `sd_free_kb`).
- **TLS in the CC3120** (wlan_inc.c, one module command a pass): protocol 100, TLS 1.2, RSA suites GitHub accepts, CA file = a pinned
  root (USERTrust RSA for github.com / api.github.com, ISRG Root X1 for *.githubusercontent.com, on the module's flash, written once
  per module power-up), certificate store off, domain verification, the module's date from our UTC; only status 0 counts (no
  "accept any"). Chains and suites checked from Docker with openssl on 2026-12-24 (docs/OTA.md table). Option / opcode values from TI's
  host driver headers (Zephyr hal_ti mirror).
- MENU > System > **Firmware update** (no tile; BACK -> System): Check for releases, Release (list), Package (Update default /
  with bootloader), Install (confirmation: Cancel first, the note / warning rows), Status. Keys otacheck / otalist / otarel<n> /
  otapick / otavar / otaget / otastat / otafam (none stored, docs/API.md 32). Console `ota [stat] | check | list | get <tag> [bl] | cancel | ca [del]`.
  Fixed on the way: the CHOICE header of a group without a tile read past `grp_name[]` (Headset showed "theme >").
- The job's ~31 kB of state lives in .rings (strongly ordered, room left), and the idle `ota_poll()` returns at once: with the state in
  .bss / a timed idle pass the emulator's main loop on the METER screen ran 6 % fewer passes (183 vs 194 /s); now 195 /s.
- **Tests:** new suite **fw-ota** (`emu/fw/test_fw_ota.py`, fake GitHub `emu/fw/ghfake.py`; `cc3120_net.py` got secure sockets, the
  verification outcome of sl_Connect, sl_Fs* and sl_DeviceSet). RED on fw 20261223v01: `list` 0/1. GREEN on 20261224v01: see the list
  below. `install` ends with the REAL bootloader on the card the radio left: it runs CMD.TXT, installs `\recovery.dat` (a ~100 kB
  firmware-main package from the fake GitHub), renames it `recovery.done`, consumes the nonce, starts it.
- Final image (`out/fw/OPEN705_20261224v01.FWM`, source id d7f6c5cf025c, md5 94c0384889adc67313d3bea0279a5538): fw-ota 8/8, fw-ui 23/23, fw-wlan 22/22,
  fw-console 14/14, fw-power 26/26, diag-m_wlan 16/16. On the branch image before the last three changes (OTA state into .rings,
  the idle poll, the note rows / header fix): fw-tx 74/74, fw-settings 17/17, fw-time 10/10, fw-boot 12/12, fw-noicom 5/5,
  fw-state 22/22, fw-civ 19/19 (tx.c / power.c / sd.c unchanged since). fw-ui: the `meter` golden renewed (91 pixels inside the
  needle box: the needle's position at the grab depends on the main-loop timing; the build of main passes the old one), new golden
  `ota_confirm`.
- **Version:** 20261224v01 (branch civ-full uses 20261223v04: whichever merges second is renumbered).
- **Hardware test (owner):** docs/OTA.md "Hardware test" - first `ota check` + `ota list` + `log` (does the CC3120 complete TLS to
  GitHub with these settings?), then `ota ca`, then one `ota get <tag>`.

# Release v0.9 prepared: fw 20261223v01 + bootloader 0.7 + sub-CPU 2.12, EU + JA (2026-12-23, not tagged, not pushed)

- **Owner 2026-12-23:** METER face "the same as the rest of the screen" (background), "why the frame?" -> fw 20261223v01 (c37e547):
  FACE_BG = ui_pal[K_BG], bezel = background. v99 was the last two-digit NN, so the count restarts with the date. Installed on the
  radio over USB (CRC-32 + SHA-256 verified, boots, muted, TX enable off); then "Zrób oficjalny Build" -> v0.9.
- Owner checked on the radio (2026-12-23): the M.SCOPE view cycle, the waking dial turn, the new METER screen work.
- release.conf: TAG v0.9, FW / REL 20261223v01 (source id 5d2fbf3bb5a7, .FWM md5 d9579b75.. = the radio's image); v0.8 kept as a comment.
- Two `ci/build.sh release` builds: all six packages identical (EU A 2b3f06dc.., UPD 49bac3a8.., UPD_WITH_BL07 ff4d8d21.., JA A
  75383408.., JA_UPD 55f6438a.., JA_UPD_WITH_BL07 60f9ef84..; installer source id 73ab24a9cc8a).
- Suites: rel-policy 663/663, rel-regions 15/15 (0 skipped), rel-check 28/28, rel-twostep 22/22; ICOM scan vs E140/E141/J140/J141:
  firmware-main 1548 B, sub-CPU 224 B vs E files, rest 0. fw-ui: 22/23 before the golden renewal (meter only), meter PASS after.
- Not repeated: the EU / JA emulator rehearsals of v0.8 (installer, bootloader and sub-CPU unchanged).

# Release v0.8 prepared: fw 20261222v99 + bootloader 0.7 + sub-CPU 2.12, EU + JA (2026-12-23, not tagged, not pushed)

- **Owner request 2026-12-22:** release v0.8 in the morning "with all possible fixes for E and J". The ICOM J files are now in inputs/
  (705J140 md5 b6051712.., 705J141 ed3093d8..; never committed).
- **Release tooling fixes (db78365, before the final fw):** `mkrelease.icom_windows` took no J file (crashed: "no sub-CPU image"); the scan
  is `icom_scan_packages(A, B, ref)`. rel-check `a_header_matches_141` read a path nothing writes and passed without comparing (now
  inputs/705E141.dat) + `icom_scan_e141`; rel-regions `ja_a_header_matches_j141`, `ja_packages_check_and_icom_scan`. Stale texts: the J TX
  warning, bootloader menu texts in INSTALL_FROM_ICOM.md, the bootloader scan row in RELEASE_PACKAGES.md. Then (this commit) the release README /
  INSTALL / TESTER texts for the Japan band plan (27b76bc).
- **release.conf:** TAG v0.8, FW / REL 20261222v99 (source id 6f45e40814ef = the owner's radio; out/fw/OPEN705_20261222v99.FWM md5
  aa0f79ddacd234c75adc1a3e7764c86d = the radio's image), BL / SUB as v0.7; v0.7's definition and sums kept as a comment. Installer id 35fee63ffb50.
- **Build:** `ICOM_REF=/none ci/build.sh release` with DK_IMAGE = a `docker build --no-cache` of ci/Dockerfile (open705-rel08-ci:1). Build 1
  (worktree, outputs deleted first): NEW, recorded. Build 2 (a `git archive` export of b97ef9c + release.conf): six REPRODUCED and every
  file of the release folder identical to build 1. Build 3 (worktree, after the README / TESTER_README text changes, which are not in the
  sums): six REPRODUCED. EU A 4b2038a2.., B ca234fe0.., B_BL a86a7ec8..; JA A 5de9032e.., B a515e140.., B_BL 900e4890..
- **Suites (the four ICOM files in inputs/):** rel-policy 663/663; rel-regions 15/15, 0 skipped; rel-check 28/28; rel-twostep 22/22 (product in
  flash at guest 42 s). ICOM-data scan EU and JA (with and without the BL variant) against 705E140 / E141 / J140 / J141: firmware-main 1548 B
  each, sub-CPU 224 B (E files) / 0 (J files), the rest 0.
- **fw-dec3 js8_slow** (coordinator question): 27b76bc (v98 + Japan, rebuilt from a `git archive`, source id a0b61e75c38c) 6/6; b97ef9c (v99)
  5/6 in 3 of 3 runs, identical each time: js8_slow "N0CALL SNR -12" dt 0.30 against the reference 0.46 (limit 0.15); text, SNR, frequency
  right. So it comes with the v99 METER commits (01d4a90 / b97ef9c), not before; cause not investigated (emulator; deterministic there).
- **Rehearsal, private QEMU** (containers open705-rel08-eu / -ja, state /data/claude/open705-rel08/; logs, screens, INSTALL.TXT in
  eu|ja/ev and eu|ja/out; :8099 and the radio not touched):
  - EU: stock 1.41 (the v0.5 rehearsal's flash by ICOM's updater + stock sub) -> ICOM's updater with OPEN705_20261222v99_EU -> v99 (fw
    prompt about 50 s after YES); flash = the release's bootloader + the radio's .FWM; `tx: band plan: IARU R1 (region 1, the default ...)`.
    Restore ICOM 705E141: 0 of 256 blocks differ, sub flash stock (2aaab4ad..). v0.7 from stock (sums = v0.7's), block S of the v0.7
    rehearsal (owner text 669 B, 10 slots) put in with the radio off, package B v99 via menu 2 + 1: sub-CPU decision 0, firmware-main 41
    blocks SHA-verified; 129 API keys identical, block S of both copies byte-identical after the first start and after `reboot`; rstate kept.
  - JA: J 1.40 -> J 1.41 by ICOM's own updater (stock state saved); EU package A "Illegal Data"; JA without backup / consent: refused at
    step 4 (identity 120J00101J00); with the backup: decision 2, v99 runs, `tx: band plan: Japan (region 4, the default of this radio,
    warning only)`, flash = the JA bootloader + the radio's .FWM; restore mode + Restore ICOM 705J141: 0 of 256, sub flash identical
    (f55d9dec..); consent path: installed, NO_BACKUP.OLD + SUB_LOST.TXT, band plan Japan. (Phase 1 on v97: also Restore ICOM after consent
    = REGIONS section 8 (a).)
- **Known limits written into docs/releases/v0.8.md:** Po display about 11-22 % low after v98 (temperature / supply study pending); JA
  experimental; bootloader 0.7 menu header overlap with a long firmware name (needs a bootloader change); fw-dec3 js8_slow emulator timing.
- **Docs:** docs/releases/v0.8.md, docs/TESTER_README.txt (v99), REGIONS.md (the v0.8 rehearsal), INSTALL_FROM_ICOM.md, release README text.

# 2026-12-23 fw 20261222v99: the METER screen redesigned - black face, bigger dial, TX key on the chip row, readout clear of the S scale

- **Radio**: source id 6f45e40814ef, out/fw/OPEN705_20261222v99.FWM md5 aa0f79ddacd234c75adc1a3e7764c86d. Installed by the bootloader
  (29 blocks written, 12 identical, CRC-32 + SHA-256 verified). Includes v98 (the Po meter table, below) and the Japan band plan (band plan 4,
  default under a J-keyed bootloader, commit 27b76bc). `rx mute on`, `tx enable off` after the restart; no TX of any kind (ANT -> 50 dB pad ->
  Siglent). End state: 70.200 MHz USB-D, AF 26, muted, TX enable off, IARU R1, home MAIN. Screenshots: out/ui_mockups_v99/radio_meter.png,
  radio_scope.png, radio_analog.png, radio_dual.png, radio_main.png; emulator mock-ups (4 themes, RX, TX, the long readouts, every meter) in
  the same directory.
- **METER** (owner feedback on v97; app/ameter.c, ui/METER.LAY): the face is black in every theme (the ivory back-lit panel and its glow are
  gone; the theme colours the scales, needle and red zone - NIGHT / PHOSPHOR / AMBER keep their tint; no needle shadow on black). The dial is
  bigger: sweep +-42 degrees (was 38), S arc r 306 (was 300), the S arc 409 px wide of 464 (was 369); scale names left of each arc's start,
  "dB" inside the S arc's end. The value readout in the top left box (x 18..122, y 84..108; "S9+12" overlapped the S labels 3 and 5): 19 px
  bold, 14 px bold when wider than 104 px ("Po 10.0W PEP"); "peak hold" under it; no meter name top right (the readout names the meter).
  The TX key (tap = TX, hold 1 s = TUNE, unchanged) 64 x 44 at (404, 84): the FIL chip's column, SCOPE / DUAL's chip row, top right corner,
  >= 6 px clear of the dial. Face stages 11 -> 8, a pass stops adding stages after 6 ms; BSS 3 KB smaller (no glow tables).
- **Measured on the radio** (console `ui`): face 12.1 ms (v97 16.4 ms), longest pass of it 7.1 ms; needle move 0.31 ms (longest 0.33 ms,
  v97 0.55 ms), ~1000 px. Emulator: face 131 ms, longest pass 27 ms (limit 30, tested).
- **Tests**: fw-ui t_meter - no scale pixel in the readout / peak boxes of the rendered face and beside the TX key on the panel in all 4
  themes, the longest readouts ("S9+74" of -10 dBm, "Po 10.0W PEP") fit, face pass < 30 ms; goldens meter, meter_tx, meter_night renewed.
  Docs: UI_DESIGN.md 2b, UI_CONSISTENCY.md.

# 2026-12-22/23 fw 20261222v98: the Po meter table measured on every TX row (Siglent through the 50 dB pad), two anchors a point

- **Radio**: source id 704cfe87dba0, out/fw/OPEN705_20261222v98.FWM md5 1c63eac3b69821b8e2d47e206b240054. Installed by the bootloader
  (29 blocks written, 12 identical, CRC-32 + SHA-256 verified). A first v98 build (bc5b3e1887c8, md5 29b4a894..) was on the radio for one
  `tx pocorr` read: it printed row 28 as "400.000-542.200 MHz", an out-of-bounds read of tx_band[29], fixed below. After every restart:
  `rx mute on`, `tx enable off`. End state: 70.200 MHz USB-D (receiver mode 11), AF 26, muted, TX enable off, console power 10 %, IARU R1,
  home MAIN. The Siglent was put back to 1.6 GHz / 3.2 GHz span / RBW 1 MHz, trace WRITE.
- **Bench**: radio ANT -> 50 dB pad -> Siglent SVA1032X (owner, 2026-12-22 evening; HP 8642B off). TX without the owner present (owner OK).
  The Siglent was at input att 20 dB auto, preamp off, ref 0 dBm. At 10 W the input is -10.8 dBm, the mixer about -31 dBm. Path loss from
  out/pad_path_hp_2026-12-20.txt (50.12-50.81 dB, linear in f). TUNE 3 s per key, 15 s between keys, a 10 % key first on every band; the
  script stopped at Id > 2.4 A, SWR > 2, any fold / refusal or no un-key. Raw data: out/po_v98_siglent.txt (header explains the labels).
- **What changed** (rtcore/tx.c pocorr / po_k, display only): every point carries two anchors, the factor at 10 % and at 100 %. Between them
  the factor is linear in the raw power, outside them it is held; between points it is linear in frequency. The radio's detector error depends
  on the power: on HF it read about 25 % low at 1 W and 40-55 % low at 9 W, so one factor would make 10 % read up to 50 % high.
  Factor = Siglent / raw, with raw recomputed from the logged FORL over this radio's calibration Po points (exact po_mw, not the 0.1 W
  display). Coverage went from 5 rows to 25: rows 0-20, 23, 24, 27 and 28. Rows 21 / 22 (TX refused), 25 (74.8-108 MHz) and 26 (airband)
  stay x1.000. Table and per-row numbers: docs/TX_OWN.md 11.3. `tx pocorr` prints x<10 %>/<100 %> per point. `tx status` says "20261222v98
  Siglent table". Fixed: the last row (28, 400 MHz up) read tx_band[29] for its top edge (row_top()). Drive words, APC, 4 m cap, Id guard and
  SWR are untouched (fw-tx po_table: POCV / DRIV the same as v93).
- **Measured on v97** (100 %, mean of 3 keys unless noted; the "shown" column is what v97 displayed):

| MHz | Siglent W | v97 shown W | factor 10 % / 100 % | Id 100 % |
|---|---|---|---|---|
| 0.475 (630 m) | 7.65 | 0.3 | 23.865 / 22.303 | 604 mA |
| 1.85 | 8.85 | 4.2 | 1.273 / 2.063 | 1379 |
| 3.7 | 8.69 | 5.8 | 1.165 / 1.493 | 1779 |
| 7.1 | 9.08 | 5.1 | 1.331 / 1.766 | 1581 |
| 10.1 | 8.97 | 5.2 | 1.262 / 1.723 | 1405 |
| 14.2 | 9.06 | 5.1 | 1.194 / 1.771 | 1400 |
| 18.1 | 9.20 | 4.9 | 1.286 / 1.850 | 1690 |
| 21.2 | 9.27 | 4.7 | 1.399 / 1.937 | 1393 |
| 24.9 | 9.40 | 4.3 | 1.547 / 2.156 | 1516 |
| 28.5 | 9.10 | 6.4 (x1.323 of v94) | 1.417 / 1.854 | 1607 |
| 50.2 | 8.73 | 8.5 (x1.311; within 3 %, row 23 re-measured anyway, 54 MHz +3.3 %, 57 MHz -23 %) | 0.900 / 1.338 | 1542 |
| 70.2 | 0.87 | 0.2 (x0.950 of v83) | 3.245 / 3.858 | 748 |
| 144.2 | 8.81 | 5.3 | 1.427 / 1.646 | 1827 |
| 432.2 | 8.87 | 7.8 (SWR 1.17-1.23 into the pad) | 0.978 / 1.125 | 1878 |

  Also measured, to fill rows 2, 4, 5, 7, 9, 11, 13, 15, 17 (1 key each): 2.5, 5.36, 6.5, 7.6, 12.5, 14.6, 20.5, 21.7, 25.5 MHz. Re-measured
  for rows 18-20 / 23 / 24 (2 keys): 28.0, 29.6, 32 (1 key), 36, 54, 57, 60, 62, 64, 66, 68 MHz. The v94 / v83 factors of those rows were
  20-78 % off today. Their source runs read `tx status` after the un-key ("last values").
- **630 m harmonics** (100 %, no low-pass below 1.8 MHz, Siglent span 100 kHz centred on n x 475 kHz): carrier +39.2 dBm; 2f 950 kHz +31.0 dBm
  (-8.2 dBc); 3f 1.425 MHz +19.4 (-19.8 dBc); 4f 1.900 MHz +15.9 (-23.3 dBc); 5f 2.375 MHz +5.3 (-33.9 dBc). The 630 m factor is the carrier only.
  Id at 630 m is only 600 mA for 7.65 W out (8.2 W with the span-100 kHz reading). The 12-20 run saw the same (0.93 W at 10 %), so the
  output is real; the drain-current reading at 475 kHz does not add up and was not investigated.
- **Verification on v98 (FAILED the "within a few %" goal)**: right after the v98 install every band showed 14-22 % below the Siglent at 100 %
  (1.85 MHz 7.2 W for 8.93; 7.1 7.5 / 9.18; 14.2 7.5 / 9.20; 28.5 7.2 / 9.18; 50.2 7.5 / 8.85; 70.2 0.7 / 0.87; 144.2 7.5 / 9.02; 432.2 7.8 / 9.08).
  The Siglent output was the same as on v97 (within 0.1 dB), but the radio's FORL read 5-9 % lower (14.2 MHz 584 vs 634, 7.1 MHz 580 vs 634,
  1.85 MHz 519 vs 566) with Id 4-8 % lower and THML 103-112 against 117-130 in the v97 session. Eight more 14.2 MHz keys over 10 minutes:
  FORL 600-611, shown 8.0-8.3 W for 9.23-9.25 W (-11..-13 %). A console reboot gave the same (14.2 MHz FORL 595, 7.9 W; 7.1 MHz 579, 7.5 W).
  The correction itself works: the factor applied matches the table at the measured raw power (e.g. 14.2 MHz x1.689 at raw 4.4 W). What
  moved is the radio's detector reading between the two sessions. The cause is NOT identified. Candidates: the board / PA temperature (THML
  lower now), and the lab supply set to exactly 13.00 V by the owner during the session (the earlier setting was not recorded). The table is
  built from the v97-session state (3 repeats each, consistent to 0.1 dB). Next step: measure Po against THML / supply on one band (cold
  start, after 1 h of RX, at 12 / 13 / 13.8 V). Then either add a temperature term or re-measure the table in the agreed reference state.
- **Other anomalies**: 32 MHz at 100 % drew Id 2441 mA (raw 9.9 W for 9.25 W): above this session's own 2.4 A stop. The firmware fold is at
  2.6 A and did not act. One key only; 32 MHz is outside the amateur bands. 6.5 MHz drew 2338 mA. 36 MHz gives 3.2 W at 100 % (as on 12-20).
  432.2 MHz SWR 1.17-1.23 into the pad.
- **Tests** (RED on v97: `tx pocorr` text / the "20261222v98 Siglent table" label / the anchors): fw-tx po_corr rewritten (10 % and 100 % at
  14.2, 28.5, 52, 144.2, 7.1, 432.2 MHz: the factor within the anchors, not lower at 100 % than at 10 %, Po = raw x factor). fw-tx po_table
  rewritten (spot points, row 28 "400.000-470.000 MHz", no data only 21 22 25 26, lines < 300 chars, factor range 0.7..5.5, 630 m up to 25;
  POCV / DRIV the same as v93). The suites were run with the main checkout's inputs/ mounted read-only. fw-tx was split over 10 containers.
  Results on 704cfe87dba0: fw-tx 73/73, fw-power 26/26, fw-ui 22/23 then 23/23. fw-ui/meter failed by 42 / 29 pixels: the RX needle and the TX
  ghost were 1 px off. The v97 build passes it (rebuilt from 68949b6: source id 0f2b191489fe, the same as the radio), so the shift comes with
  the new code, as a needle-timing shift in the emulator. The RX S-needle cannot depend on the Po table, and the TX picture writes rad_mval
  directly. The goldens meter / meter_tx were rewritten after viewing (out/fw_test/meter_got.png, meter_tx_got.png), then meter PASS.
# 2026-12-22 fw 20261222v97: ANALOG face labels / needle, the waking dial turn, the S-meter below the raw floor from PAVG, M.SCOPE view cycle

- **Radio**: source id 0f2b191489fe, out/fw/OPEN705_20261222v97.FWM md5 0fb9b827addab8cf44c11797ac4fea6b, installed by the bootloader (29 blocks
  written, 12 identical, CRC-32 + SHA-256 verified); `rx mute on`, `tx enable off` after every restart; no TX of any kind. The S-meter table
  below was taken on the first v97 build (19d258c5a0b4: the same S-meter code, before the M.SCOPE change). End state: 70.200 MHz USB-D,
  AF 26, muted, TX enable off, home MAIN.

- **ANALOG needle meter** (app/view.c arc_scale / needle_line, widget `needle`): the scale numbers sat on the ticks and the needle reached far
  below the arc (out/ui_mockups_v95/radio_analog.png). Now each number is centred on its tick's radius, clear of the tick: tick length + a gap
  (h / 24 + 1 px) + half the text's radial extent; the needle covers only the face band (the arc down to just below the numbers, length from
  the face size), erase the same. Golden analog rewritten after viewing; radio: out/ui_mockups_v95/radio_analog_v97.png (HP -80 dBm, S9+13).
- **Waking dial turn tuned** (app/idle.c, v94 bug; fw-power idle_bl_wake was red on main): `t_knob_eat = now | 1` made `now - t_knob_eat` = -1
  (huge unsigned) on an even millisecond, so the turn that woke a dimmed screen was not swallowed. Now a separate flag. Keys / touch were
  already right (the same test checks them). On the radio not exercised (needs a hand on the dial); emulator only.
- **S-meter below the raw floor** (rtcore/rx.c pv_level / rx_pv_off0): below raw 30 the reading is PAVG's (P / 0.97 + offset) as a plain value:
  O705_SM_LE ("<=") is no longer sent (it was "<=" the PAVG floor + 3 dB, and that running-minimum floor crept up 0.08 dB/s under a steady
  carrier). The P.AMP gain is in PAVG as in the raw detector (14.074 MHz PRE1 +10.5 / PRE2 +15.1 dB, 70.2 MHz PRE1 +10 dB), so the start
  offset now takes the row's PRE / PRE2 / ATT terms (was: PRE ignored = 10-15 dB high with P.AMP, PRE1 / PRE2 shared one offset, ATT 20 dB
  fixed); offsets kept per row x P.AMP 0/1/2 x ATT. Continuity with the detector: the start offset at 70.2 MHz (13.41 dB PRE off, 3.01 dB
  PRE1, from the 7 MHz PAVG calibration + the raw table's row terms) = the overlap fit within 0.2 dB (self-calibration -95..-75 dBm: 13.49-13.59
  / 2.86-3.19 dB), so the single formula stays (no per-row table). Console `status`: the PAVG part on its own `rx:` line (was cut at 160 chars).
- **Radio, 70.2015 MHz USB-D, HP 8642B direct on ANT, receive only** (out/smeter_v97_70m.txt; shown = the reading sent to the screen, S per IARU R1):

| HP dBm | PRE off shown | PRE1 shown |
|---|---|---|
| none | -111.2 S6 (PAVG) | -121.4 S4 (PAVG) |
| -125 | -110.8 S6 (PAVG) | -120.0 S5 (PAVG) |
| -120 | -110.9 S6 (PAVG) | -117.7 S5 (PAVG) |
| -115 | -109.6 S6 (PAVG) | -114.1 S5 (PAVG) |
| -110 | -107.8 S7 (PAVG) | -109.8 S6 (PAVG) |
| -105 | -104.2 S7 (PAVG) | -104.6 S7 (raw) |
| -100 | -99.7 S8 (PAVG) | -99.7 S8 |
| -95 | -94.6 S9 (raw 31) | -94.7 S9 |
| -90 | -89.5 S9+4 | -89.7 S9+3 |
| -85 | -84.7 S9+8 | -84.7 S9+8 |
| -80 / -75 | -79.7 S9+13 / -74.7 S9+18 | |

  No "<=" anywhere; the floor screen (out/ui_mockups_v95/radio_main_v97_floor.png) shows "S6" and a normal bar. With PRE off the receiver's own
  noise at 70 MHz (PAVG -121 dB = about -111 dBm, the B8 / L7 front end, see v95) is what the meter shows below about -112 dBm; with P.AMP1
  it reads down to about -121 dBm. Readings within ~3 dB of the noise are the signal + noise power (no noise subtraction).
- **M.SCOPE cycles the view screens** (owner request 2026-12-22, app/input.c scope_cycle): short press MAIN -> SCOPE -> METER -> ANALOG ->
  DUAL -> MAIN (from the one shown to the next; SCOPE skipped while the panorama is off), the screen's name as a message; from any other
  screen SCOPE as before; held = DIGI unchanged. The MODE sheet's METER tile (m13) removed (modes only; MULTI selection 12 tiles);
  MENU > Display > Home screen = METER stays. docs/UI_PHYSICAL_KEYS.md. On the radio: not pressed (no hand on the keys); emulator only.
- **Tests**: fw-input t_keys_touch (the cycle), new t_mscope_cycle (panorama off, from MENU, held = DIGI, no METER tile); fw-ui t_meter opens
  METER by M.SCOPE; fw-rx smeter_pavg / smeter_pavg_vhf (floor = the PAVG reading, no LE), new smeter_pavg_pre (P.AMP 0 / 1 / 2 within 1 dB of the model, no LE);
  fw-power idle_bl_wake green; fw-ui goldens rewritten after viewing: analog, sheet_mode (no METER tile), meter (the needle 1-2 px: METER
  now opened by M.SCOPE, other timing); fw-ui scope / fw-input v24_keys go back from SCOPE by EXIT. Suites on 0f2b191489fe: fw-rx 29/29,
  fw-ui 21/23 + meter / home_b 2/2 after the golden update, fw-power 26/26, fw-input 17/17, fw-console 14/14, fw-tx 73/73.

# 2026-12-22 fw 20261222v96: SCOPE in the home screen's style + the new METER screen (analog meter)

- **Owner request 2026-12-22** (photo of SCOPE in 3D on v93): "this screen is inconsistent with the main one, a lot of data at the top
  (filters, AGC ...) - match it"; "one more screen without the waterfall, with a beautiful analog moving-needle S-meter, like the IC-7610's".
- **SCOPE (ui/SCOPE.LAY)** restyled, not merged into home (home's span / line-rate controls were removed by the owner on 2026-12-18; M.SCOPE
  needs a screen): MAIN's header pixel for pixel (status row, 1 Hz frequency in groups, mode / filter chips), home's S-meter, value chips AGC /
  P.AMP / span / 2D-3D (binds agc.v, pamp.v, span.v, view.v), home's message row, the panorama y 139..258, home's scale labels; no status text,
  no VFO tag, no TX tag in the header, no MUTE, no key row; the TX key (tap = TX, hold 1 s = TUNE) kept as a control left of the chips
  (fw-tx taps it at uirig.SCOPE_TX). docs/UI_CONSISTENCY.md section 6.
- **METER (ui/METER.LAY, app/ameter.c, widget `ameter`)**: home's header over an analog meter of our own design (S / Po / SWR / ALC arcs, red
  above S9, a back-lit ivory face with a warm glow in DAY, dark in the night themes), needle ballistics (detector + second-order movement:
  rise 110 ms, overshoot 2.8 %, fall 870 ms), a peak-hold ghost needle (hold on the meter; stored as `peak`, default off), the TX key as on
  SCOPE, the TX line Po / SWR / ALC / Id / Vd. Reached by the MODE sheet's METER tile, MENU > Display > Home screen = METER (`home=meter`),
  `home.next`. Everything on the dial anti-aliased by exact coverage (arcs, bands, ticks, needle, shadow, ghost; owner review of the mock-ups).
  Cost in the emulator: the face ~160 ms, built in 11 stages (<= 30 ms a main-loop pass: one 160 ms pass reset the emulated watchdog), a
  needle move <= 6.0 ms (docs/UI_DESIGN.md 2b). BSS +169 KB (face cache).
- **ANALOG and DUAL** restyled the same way (owner: yes): MAIN's header pixel for pixel (tested in t_home), chips, TX key, no key row, no MENU.
- **METER needle 50 redraws a second** (owner: yes; every 20 ms on METER, 30 elsewhere). Peak needle stored (`meterpeak`, code Mk, default 0
  omitted; MENU > Meters > Peak needle). Console bench aid `ui` (screen, METER cost), `ui screen <NAME>` (RAM only), `ui sweep <s>`.
- **Radio** (source id 08ed5b8e49ef, .FWM md5 bb559ccb917efb1ef59592542e36465b, installed by the bootloader: 29 blocks written, 12 identical,
  CRC-32 + SHA-256 verified; HP 8642B direct on ANT: NO TX; `rx mute on`, `tx enable off` right after every restart, `tx status` TX enable off):
  METER face 16.4 ms in total, longest pass 13.5 ms (11 stages); a needle move 0.55-0.58 ms, ~1300 px; `ui sweep 10`: 450 moves in 10 s
  (~45 a second, the turn-arounds below the redraw threshold) = ~2.6 % of the CPU; the longest application pass 18 ms. Screenshots
  out/ui_mockups_v95/radio_meter.png, radio_scope.png, radio_analog.png, radio_dual.png. End state: 70.200 MHz USB-D, AF 26, muted,
  TX enable off, IARU R1, home MAIN.
- **Tests**: fw-ui t_scope (header = MAIN's, chips), t_scope_3d_multi, t_home (ANALOG / DUAL headers), new t_meter; fw-input t_mode_key, new
  t_scope_chips; fw-console new t_ui; fw-tx taps the TX key at uirig.SCOPE_TX. Goldens new: meter, meter_tx, meter_night; rewritten after
  viewing: scope_2d, scope_3d, scope_3d_multi, sheet_mode, analog, dual. fw-power idle_bl_wake fails the same on main's v95 (not this change).
- Mock-ups: out/ui_mockups_v95/ (main checkout).

# 2026-12-22 fw 20261222v95: `rf ovr` (RAM-only receive-word override) and the 4 m front-end experiment (receive only, HP 8642B direct on ANT, no TX)

- v94 was installed on the radio first (41 blocks, CRC verified, `rx mute on` / `tx enable off`, `tx status` "TX enable off"; `idle` auto power off off, backlight timer off; charger vin_mv 13401).
  v95 = v94 + the console `rf ovr` only (source id 0f625342f581, md5 ad13e29d63d4d5bdc278507a2fb7260f), installed the same way.
- `rf ovr off | row <0..24> | lpf <1..7> | <lpf> <rf1> <rf2> <rf2a> <rf3> <rf4>` (rtcore/rfpath.c): the receive words of the CURRENT HF row replaced, the PA / drive words and every
  relay except the low-pass untouched. Only words some HF row of the stock table uses in that field are accepted; lpf 1..7. Refused while TX is enabled or keyed, with no HF receive
  row, on V/UHF rows. Cleared by a row change, by TX enable (the stock words are sent again first), `rf ovr off`, a reboot. Tests: fw-rx rf_ovr (RED on v94: unknown command),
  fw-tx rf_ovr_tx. The forms are absolute (`lpf 6` = the row's stock words + L6, not on top of an earlier override).
- Decoding (main/diag/RF_PATH.md, rf_path.c decode, SM p.91 band-pass B7 40-59.99 / B8 60-74.79, p.92 low-pass L7 33-75): rf2 low bits select the band-pass (62 = B7, 61 = B8),
  rf3 / rf4 the input / output mux; the L1..L7 relays are the low-pass, in series with the antenna path on the HF side (HF_VU = HF).
- Results at 70.2 MHz (out/mds_v95_main.txt, out/mds_v95_image.txt; PAVG dB at HP -115 / -110 / -105 dBm, PRE off; floor about -121.7):

| setting | PRE off -115 / -110 / -105 | PRE1 -110 / -105 | verdict |
|---|---|---|---|
| stock row 24 (B8, L7) | -120.5 / -117.9 / -114.2 | -109.6 / -104.7 | today |
| row 23 words (B7, L7) | floor / floor / floor | -119.3 / -116.9 | 19 dB worse at -50 dBm |
| row 21 words (B7, L7, rf3 21) | floor / floor / floor | -119.6 / ~-117 | as row 23 |
| stock words + L6 / L5 / L4 | floor (no signal) | floor | the lower-cut-off low-pass removes 70 MHz |

  References (stock): 50.313 MHz -115 / -110 / -105 dBm gives PAVG -115.9 / -111.7 / -106.8; 74.5 MHz -120.9 / -119.1 / -116.4. Image (147.9 MHz) and IF (38.85 MHz) at -50 dBm: no response
  (floor) for the stock setting; the row 23 words also none. No setting gained sensitivity; every alternative is worse.
- Not tried: the V/UHF path (row 25, VUF1 74.8-108 MHz) - it needs the HF_VU antenna relay and the V selects, i.e. more than a word override; VUF1 would also sit below its own band at 70 MHz.
- Recommendation: leave row 24 as it is. The 9.5 dB fall towards 74.5 MHz is in the B8 / L7 pair themselves (the only filters that pass 70 MHz at all); to change it needs a different
  antenna path, not other words. Radio end state: 70.200 MHz USB-D, AF 26, muted, TX enable off, R1, override off.

# 2026-12-22 fw 20261222v94: auto power-off, backlight timer, Po table coverage, VIN analysis (emulator only; NOT yet on the radio)

Source id 0fc18d6d9142 (radio image out/fw/OPEN705_20261222v94.FWM md5 04d84fbc1aa2afd1b14660e66390f3aa). Install waits: the owner took the radio away
(coordinator 2026-12-22); no radio access during this work.

**A) Auto power off + backlight timer** (app/idle.c, menu.c, home.c, radio.c, aprs.c; docs/API.md 31). Keys `apo` (Ap) and `bltimer` (Bb), default 0 = OFF,
omitted from the stored text. MENU > System > Auto power off: OFF / 30 / 60 / 90 / 120 min. ICOM's list: the stock menu table strings 30min / 60min / 90min /
120min (RE notes strings_xref 0x2035868c.., one list used by "Auto Power OFF"); stock has no 15 min step there (15 min belongs to the separate screen-saver
list), so 15 is not offered. MENU > Display > Backlight timer: OFF / 15 s / 30 s / 1 / 3 / 5 min, then the backlight dims to level 1 (the sub-CPU's lowest).
- Activity (decided): any key, POWER, PTT inputs, knob, touch, CW paddle, any transmission restart both timers; a client that CHANGES state (CI-V / API /
  console: frequency, mode, filter, MUTE, P.AMP, ATT, NB, NR, AGC, VFO bits, AF / RF / SQL) restarts only the power-off timer and does not light the screen;
  reads do nothing. Never a power-off while TX is armed / on or while an APRS beacon is configured to go out by itself or a frame is queued (the timer then
  counts from the moment that ends). The timers start with the home screen: splash and charge-only screen are never dimmed.
- Wake: the first key / touch / knob that finds the screen dimmed only lights it (swallowed up to its release; knob 400 ms). Always acting: the PTT keys,
  the CW paddle, POWER held 2 s.
- Power-off: 60 s before the end the screen is lit and the message line counts down "Auto power off in N s - touch to cancel"; any activity cancels and
  restarts the timer; at the end O705_MSG_POWER_OFF = the POWER-held path (state + settings flushed, deep standby). No beep: API BEEP is not implemented.
- Console `idle` (status), `idle bl|apo <s>` RAM-only overrides in seconds, `idle off`, `idle wake`; no way to write EEPROM remotely.
- Tests: RED on v93 (symbols missing / `tx pocorr` unknown) -> GREEN on v94: fw-power idle_defaults, idle_bl_wake, idle_bl_special_keys, idle_bl_splash,
  idle_bl_tx, apo_off, apo_cancel, apo_guards, apo_remote (9); fw-settings idle_keys; fw-ui idle_menu; fw-console idle; fw-state compact tables pick the keys up.

**B) Po per band row** (rtcore/tx.c pocorr, `tx pocorr`; docs/TX_OWN.md 11.3 table). Built only from the existing paired runs (txtable_v80 / v81tx / v82):
rows 18, 19, 20, 23 now carry the mean of all repeats (28.0 1.310, 29.6 1.353, 32 1.314, 36 1.228, 50.1 1.310, 54 1.369, 57 1.368), row 24 unchanged.
No data (stay x1.000): rows 0-17, 21, 22 (40 / 45 MHz, TX refused), 25-28 (HF below 26 MHz, 2 m, 70 cm). Display only: drive words, APC, the 4 m cap and
every PA guard are untouched (fw-tx po_table: POCV / DRIV identical to v93; 60 MHz still capped 100 -> 30 %). fw-tx po_corr updated (28.5 MHz x1.323, 52 MHz x1.338).
Honest limit: the goal "set % = true output on every row" is NOT reached for rows without data and no drive-side change was made.
- **Radio verification needs a TX session (owner present), radio -> 50 dB pad -> Siglent, antenna OFF the radio**: for each row without data (suggest 1.85, 3.7,
  7.1, 10.1, 14.2, 18.1, 21.2, 24.9 MHz, 144.2, 432.2 MHz): `tx enable on`, `tx power 100`, `tx tune 3`, read Siglent (add the pad loss of out/pad_path_hp_2026-12-20.txt)
  and `tx status` (raw Po, Id, Vd); factor = Siglent / (raw + 0.05 W); repeat 2-3 times; first at `tx power 10` to check Id; watch the Id guard; put the
  points in pocorr. Re-check rows 18-24 the same way after installing v94 (`tx status` must show Po within a few % of the Siglent).

**D) Voltmeter on the pack** (coordinator, owner report: 0.5 V on battery). The "Vin" meter / `B_VD` now follow `rad_supply_mv()` (app/radio.c): DC at the jack
(EV_POWER source 5) = the jack "Vin"; otherwise the pack "Vbat" = `pack_mv` (BTVIN, main ADC AN7, 8.986 mV a count, stock FUN_2000df34; BTVIN reaches the CPU
through R812 1k, SM p.85; the 0.359 divider itself is from HW_INVENTORY / RE, its schematic page was not re-read here), else the charger ADC `vbat_mv`.
Scale evidence for the pack path: none beyond the stock constant and the charger line "battery 7.62V" (no meter pair): left as is. CI-V 15 15 / `EV_METER.vd_mv` =
VDL (PA supply = the battery on the pack): unchanged; `EV_POWER.vin_mv` stays the raw jack reading (docs/API.md 31). Test fw-power vmeter_source: RED "Vin 0.5V" on
the pack, GREEN "Vbat 7.8V"; DC "Vin 13.2V" unchanged.

**E) Band pick message removed** (owner): `rad_band_pick` no longer says "<band> register n/3" and the TRV activation no longer says "TRV <name>" on the screen; both stay
in the application log ("radio: band 2m register 2/3", "xvtr: TRV ... active"); the band stack behaviour is unchanged. Test fw-ui band_no_message (RED on v93).

**F) Transverter keyboards** (owner, field). Number fields (Radio IF, Transverter RF, LO error, TX delay, power) open a NUMERIC keypad: digits only ("." on IF / RF
= MHz: 144.2 -> 144200 kHz, up to 3 decimals; "-" on LO error), no letters, no SHIFT / 123 / SPACE. The profile name keyboard types lower case (SHIFT = capital) and the name is
stored and shown as typed (v93 forced capitals in the keyboard; storage / display did not fold case: the xvtr line keeps what was typed). Return after OK / CANCEL / EXIT:
the emulator (fw-ui kbd_return: MENU > Transverters rows name / IF / RF / LO error / TX delay, the XVTR profile screen from the menu and from the home, MENU > Spots call) returned to
the right screen, page and row on v93 AND v94 - the reported "exit to the MENU tiles" did NOT reproduce. As a guard the keyboard now remembers the screen it was opened from
(kbd_ret) and returns there whatever the back stack holds. NOT verified on the radio. Open: the Time / Bluetooth / APRS / WLAN keyboards share the code path; WLAN SSID
return is covered by the existing fw-ui kbd, the others only by the shared kbd_ret.

**G) MOTION / LEVEL axes** (owner, measured on the radio: natural position chip X -0.009, Y -0.997, Z -0.008 g showed Roll -90.5 / Pitch -0.5 - the emulator reproduced
"roll -905" on v93, test fw-motion orientation RED). rtcore/accel.c maps the chip frame to the radio frame: right = +X, up = -Y, front (towards the operator) = -Z. The API
(o705_accel x / y / z, the trace, the zero vector) is now Right / Up / Front; roll = atan2(-right, up) (+ tilted right), pitch = atan2(front, up) (+ the top tilted away),
tilt from the up axis; natural position = 0 / 0 (0.5 deg for the owner's reading). ZERO stays the user's fine offset (accelzero= still stores the CHIP frame, so an existing
stored zero keeps its meaning only for the same physical attitude; mapped when used). The screen labels are R / U / F ("Right +0.170 Up +0.981 Front -0.090 g"), the
"(not checked)" note became "R right U up F front (radio axes)". STILL / MOVED / SHAKEN are frame independent; nothing else (APRS, logs) uses the attitude. Tests: fw-motion
orientation (the three owner readings: natural ~0 / 0, right 30 -> roll +30, top away 30 -> pitch +30, plus left / towards), driver / zero / console updated; fw-input motion_gps_touch, fw-ui motion (goldens regenerated).

**H) No MENU softkey** (owner rule, every screen): removed from FUNC, APRS, GPS, DIGI, DGIMG, MOTION, DATV, FDV and the MENU > group list (GROUP.LAY); the key rows are widened evenly,
no hole. APRS keeps its slot as "SETUP" (= MENU > APRS, a real action). The physical MENU key opens MENU on each and EXIT returns to the screen (fw-ui no_menu_softkey; RED on
v93 only for the softkeys, the key behaviour was already right). New screens must not carry one.

**C) VIN reads ~4 % high** - NOT changed. Path: sub-CPU STM32L0 ADC ch4 (PA4) -> R946 330k series / R952 68k to ground (SM p.86; 4 values R943..R946 read
1k 1k 1k 330k, divider ratio 0.1709), 12-bit, reported as 10 bit, main scales count x 18.876 mV (3.3 V reference). The divider is right. Evidence of the +4 %:
one pair only (vin 13.515 V with the supply SET to 13.0 V, +3.96 %, setpoint not metered); the sub-CPU's own VDDA measured on silicon (VREFINT) was 3094 mV
(2026-12-08, out/radio2/sub_diag2_runall.txt) and 3073 mV (runall_06W_sub210.txt), which would give +6.7 % if the reference really is that low - the two
do not agree, so the cause (VDDA, setpoint accuracy, resistor tolerance) is not settled. Needed: a DVM on the DC jack at 3 supply voltages (e.g. 10, 13.8,
15 V) against `charger` vin_mv, plus the sub console VDDA (selftest) at the same time. Then a gain (or VREFINT-based ratiometric correction) can be fixed.

# Release v0.7 prepared: fw 20261222v93 + bootloader 0.7 + sub-CPU 2.12, EU + JA (2026-12-22, not tagged)

- **Owner request 2026-12-22:** "wgraj v93 i zrób release v0.7" (v93 was already on the radio).
- **release.conf:** TAG v0.7, FW / REL 20261222v93 (source id 2b0668fa4b37 = the build on the owner's radio, from fb0ce54), BL_IMAGE / SUB_IMAGE /
  SUB_VERSION as v0.6 (bootloader 0.7 cacc77cd0dfa, sub 2.12 crc 4d641c8f); v0.6's definition and sums kept as a comment. Installer source id
  b3022a7c9366 (v0.6: 48092ab5c0ce; the id hashes the bundle inputs, the firmware .FWM among them).
- **Build (the CI way):** `ICOM_REF=/none ci/build.sh release` with DK_IMAGE = a fresh `docker build --no-cache` of ci/Dockerfile (o705-ci-v07:1).
  Build 1 (agent worktree of fb0ce54 + the new release.conf, empty sums): NEW, recorded. Builds 2 and 3 in two fresh `git worktree`s of fb0ce54 +
  the release.conf: all six REPRODUCED, and every file of the release folder identical to build 1. EU A b2d48693.., B 8c4e76bc.., B_BL 35aa47e0..;
  JA A f4942762.., B ceefc184.., B_BL 965e2db2.. (full sums in release.conf). out/fw/OPEN705_20261222v93.FWM md5 612918eb0db988ef5f090a6fe6807da0
  = the radio's image; the decoded FWMAIN part of all four package-B files (EU, JA, both WITH_BL07) is byte-identical to it.
- **Suites:** rel-policy 663/663; rel-regions 10/10 (3 skipped: no 705J140 / 705J141 in inputs/); rel-twostep 22/22 (product fw 20261222v93
  2b0668fa4b37 in flash at guest 44 s); rel-check 27/27 with inputs/705E140.dat present. ICOM-data scan: firmware-main 1548 B (= the limit, the
  same count and tables as v0.6), sub-CPU 224 of 256 B, bootloader / installers / notice / package A header 0.
- **Rehearsal on a private QEMU instance** (container open705-reh07-emu = /qm/live_view.py, state dir /data/claude/open705-reh-v07/state, port
  127.0.0.1:18299; qemu705-live :8099 and the real radio not touched), logs, screens and driver scripts in out/rehearsal_v07/:
  - r1: stock ICOM 1.41 (the v0.5 rehearsal's flash written by ICOM's updater + the stock sub flash) -> sdcard/ content on the card -> MENU > SET >
    SD Card > Firmware Update, OPEN705_20261222v93_EU, hold YES -> step 1 -> step 2 (sub-CPU 120E00101E00 -> O705D1212D01 crc 4d641c8f, 70 blocks;
    firmware-main 40 blocks, SHA-256 verified; recovery.dat retired) -> fw v93 prompt 57 s after YES. Flash 0..0xEFFFF = the release's bootloader,
    0x100000.. = the radio's .FWM; sub flash = the v0.6 rehearsal's (same sub image).
  - r3: Restore ICOM (705E141.dat as recovery.dat, bootloader menu 3: dry run 85 of 256 blocks, then YES): flash = 705E141 end state, 0 of 256
    blocks differ; ICOM re-flashed its sub-CPU firmware (sub flash md5 2aaab4ad.. = stock). recovery.dat was gone from the card afterwards.
  - r2: v0.6 (the v0.6 release folder, sums = release.conf v0.6) from that stock state through ICOM's updater -> fw 20261222v92 (prompt 51 s after YES).
  - r4: update v0.6 -> v0.7. With the radio off, block S of both settings copies (0xF400..0xFBFF of set1 / set3) = what v92 stored in the v0.6
    rehearsal (the owner's v91 text migrated to 669 B compact + v92's hot ring); v92 then: 10 slots, rstate 70.2 MHz USB-D, 14 band stacks; API
    SETTINGS_GET of the 125 keys of eepcfg_keys.h + region (USB-B, read only) saved. Package B as recovery.dat, bootloader menu 2 (32 blocks) then 1:
    sub-CPU decision 0 (already installed), firmware-main 32 blocks written + 8 identical, SHA-256 verified -> fw v93. First start: no commit, block S
    of both copies byte-identical to v92's, the 125 keys identical, `region=1` (v92: empty), `tx class` 146.5 / 147.0 MHz = 1 (outside), 70.2 MHz = 0
    (4m); rstate and 10 slots kept; `reboot`: the same, block S still unchanged. The emulator's v92 refused `freq` ("the radio is off"), so no tune
    was made before the update.
- **Docs:** docs/releases/v0.7.md (changes since v0.6: band plan MENU > Receiver > Band plan, default R1, warnings only, the README table; English-only
  messages and the new R1 wording; the transmit limits: fixed 37.000-49.999 and 200-390 MHz no TX, 60-69.99 MHz cap; off by default, switchable in
  MENU: airband TX 108-137 MHz and PMR446 TX with 0.5 W cap + warning; R2 / R3 edges checked against FCC / IARU secondary sources, not the ITU RR
  text). docs/TESTER_README.txt for v93 (copied into the zip by ci/build.sh; not covered by the package sums). README not changed.

# Release v0.6 prepared: fw 20261222v92 + bootloader 0.7 + sub-CPU 2.12, EU + JA (2026-12-22, not tagged)

- **release.conf:** TAG v0.6, FW / REL 20261222v92 (source id 2c5ccf484e41), BL_IMAGE / SUB_IMAGE / SUB_VERSION as v0.5 (bootloader 0.7
  cacc77cd0dfa, sub 2.12 crc 4d641c8f; both files unchanged since 2bf4c8c); v0.5's definition and sums kept as a comment. Installer
  source id 48092ab5c0ce (v0.5: 8174a6df3ada; d5693ef changed tools/mkrelease.py, which is hashed into it).
- **Build (the CI way):** `ICOM_REF=/none ci/build.sh release` with DK_IMAGE = a fresh `docker build --no-cache` of ci/Dockerfile.
  Build 1 (clean `git worktree` of a896923 + the new release.conf): sums printed (NEW), recorded; builds 2 and 3 in the same worktree
  after deleting out/ build/ sub/out/ dist/: all six REPRODUCED and every file of the release folder identical to build 1; build 4 in
  the main tree: six REPRODUCED, folder identical. EU A f8349126.., B 1a1ad5e7.., B_BL 06fa21f8..; JA A d585cead.., B d0146443..,
  B_BL cd7583a3.. (full sums in release.conf). The packed out/fw/OPEN705_20261222v92.FWM has md5 378ef715eb3e468ed9454de4f923b9c0 =
  the image on the owner's radio, and the decoded FWMAIN part of the EU and JA bundles is byte-identical to that file. EU and JA
  bundles: FWMAIN and SUBAPP identical, BOOTLDR differs in 25 bytes (the ID block), NOTICE in 91 bytes (the family text).
- **Suites:** rel-policy 663/663; rel-regions 10/10 (3 skipped: no 705J140 / 705J141 in inputs/); rel-twostep 22/22 (product fw
  20261222v92 2c5ccf484e41 in flash at guest 42 s); rel-check 27/27 with inputs/705E140.dat present (the ICOM-data scan: firmware-main
  1548 B = the new limit of d5693ef, sub-CPU 224 of 256 B, bootloader / installers 0). The JA packages are not scanned against a J
  .dat (no sub-CPU image in it); same parts as EU, covered by the EU scan.
- **Rehearsal on a private QEMU instance** (container open705-reh06-emu = /qm/live_view.py with its own state dir
  /data/claude/open705-reh-v06/state, port 127.0.0.1:18199; qemu705-live :8099 and the real radio not touched), logs and screens
  out/rehearsal_v06/:
  - r1: stock ICOM 1.41 (the v0.5 rehearsal's flash written by ICOM's own updater + the stock sub flash) -> sdcard/ content on the
    card -> MENU > SET > SD Card > Firmware Update, OPEN705_20261222v92_EU (listed), hold YES -> step 1 (package B verified) -> step 2
    (sub-CPU 120E00101E00 -> O705D1212D01 crc 4d641c8f, 70 blocks; firmware-main 40 blocks, SHA-256 verified; recovery.dat retired)
    -> fw 20261222v92 on screen about 60 s after YES. Flash 0..0xEFFFF = the release's bootloader region, 0x100000.. = the radio's .FWM.
    First screen showed "RX FAILED: FPGA" for a moment (emulator; also in the v0.5 rehearsal).
  - r3: Restore ICOM (705E141.dat as recovery.dat, bootloader menu 3: dry run 85 of 256 blocks, then YES): flash = 705E141 end state,
    0 of 256 blocks differ; ICOM re-flashed its sub-CPU firmware (sub flash md5 2aaab4ad.. = stock).
  - r2: v0.5 (the v0.5 dist packages, sums = release.conf v0.5) from that stock state through ICOM's updater -> fw 20261221v91.
  - r4: update v0.5 -> v0.6. The owner's long v91 text (emu/fw/fixtures/settings_long_v91.txt, 1592 B) put into both block S copies
    (A seq 7, B seq 6) of the emulator's EEPROM images with the radio off (the fixture of fw-state compact_migrate; the product UI keys do
    not reach v91 on this instance, so "Keep settings" could not be used): v91 then showed "hot ring: 2 slots usable". Package B
    (OPEN705_20261222v92_UPD.dat) as recovery.dat, bootloader menu 2 (writes the installer, "32 blocks written"), then 1: sub-CPU
    decision 0 (already installed), firmware-main 40 blocks, SHA-256 verified -> fw v92. First start: 2 commits (B seq 8, A seq 9),
    both copies 669 B = the reference compact form of the v91 text, 84 keys -> 59 stored + 25 omitted defaults, no value lost; hot ring
    10 slots; rstate kept (70.2 MHz USB-D, mute=1, 14 band stacks). `reboot`: no commit, same state, 10 slots.
- **Docs:** docs/releases/v0.6.md (changes since v0.5, downgrade note from EEPROM_PRODUCT_SETTINGS.md 4.5, update paths, the transmit
  limits as the owner worded them: hard 37.000-49.999 / 200-390 MHz, 60-69.99 MHz cap with drain-current guard, airband and PMR446 off
  by default and unlockable in MENU > Receiver, PMR446 then 0.5 W; checked in o705api.h, tx.c, menu.c); docs/TESTER_README.txt for v92.
  The zip's TESTER_README is not covered by the package sums; release.yml publishes docs/releases/v0.6.md as the release notes.

# Band plan of the out-of-band TX warning: IARU R1 / R2 / R3 (2026-12-22, fw 20261222v93, installed on the radio)

- **Owner request 2026-12-22:** the amateur band plans of the other regions, selectable; the warnings follow the choice; IARU R1 stays the default.
  **Owner rule 2026-12-22:** every message on the radio is English (no Polish anywhere); **owner decision:** the R1 table stays as it is, 2200 m stays out.
- **What changed:** stored key `region` = 1 | 2 | 3 (code `Zg`, default 1 omitted from the stored text, absent = R1, other values ERANGE), MENU > Receiver >
  Band plan (after Airband TX). Tables `o705_hamb` (R1, unchanged) / `o705_hamb_r2` / `o705_hamb_r3` in `api/o705api.h`; `o705_tx_freq_class_r(hz, air, region)`
  (the old `o705_tx_freq_class` = R1). Follows the region: the main frequency's colour, the key-up warning (screen "TX outside the IARU R2 amateur bands",
  log / `tx status` / console "outside the IARU R2 amateur bands"), EV_TX_STATE `O705_TXF_OUTBAND`, `tx class`. NOT region dependent (unchanged): airband lock,
  PMR446, 37-49.999 and 200-390 MHz no TX, the 60-69.99 MHz cap, the tuning range. Warning only, nothing is blocked.
  Every edge, sources and national differences: `docs/BANDPLANS.md` (written from the ITU RR Art. 5 / IARU plans as known, NOT re-checked against the current PDFs: spot-check
  before calling it authoritative); the README carries the table, the test fw-state `readme_bandplans` compares it with the header.
- **English only:** the Polish suffix of the R1 warning ("TX POZA PASMEM", "brak filtra LPF") is gone (R1 text changed from v92: "outside the IARU R1 amateur bands"),
  a Polish comment in rtcore/sdput.c translated; sweep of main/ and sub/ found nothing else.
- **Tests (RED on the v92 build, GREEN on v93):** new fw-tx `region`, `region_keyed`, `app_region`, `region_menu`; fw-settings `region_key`, `region_old_text`; fw-ui `freq_region`;
  fw-state `readme_bandplans`. Existing tests that matched the old R1 wording updated (fw-tx `unlock`, `app_outband`, fw-civ). Results: fw-state 21/21 (+ readme_bandplans), fw-settings 15/15,
  fw-wlan 22/22, fw-bt 22/22, fw-civ 19/19, fw-ext 8/8, fw-iq 10/10, fw-aprs 12/12, fw-api 8/8, fw-power 16/16, fw-boot 12/12, fw-input 15/15, fw-ui 17/17 (+ freq_txcolour),
  fw-time 10/10, fw-noicom 5/5, fw-rx 27/27, fw-console 11/12 (`bootmenu` needs out/open705_bootloader.bin, absent in the worktree: not related), fw-tx 70/71 on the first build, the
  one failure (`app_outband`: the 40-character message line cut "- no LPF") fixed and re-run green with the other region tests.
- **Real radio:** v92 -> v93 through the bootloader (`fwinst`, 28 blocks written, 12 identical, CRC-32 + SHA-256 verified); .FWM md5 612918eb0db988ef5f090a6fe6807da0, source id
  2b0668fa4b37. After the restart `rx mute on`, `tx enable off`; `tx class 146500000` = 1 (R1: outside), 70.2 MHz in band; `region=1` read through the API before and after a reboot; reboot
  keeps 70.200 MHz USB-D, AF 26, muted, no commit at the start, EEPROM outside block S untouched, no TX. The region could NOT be switched on the radio from here: external
  sessions (USB / WLAN API) are refused SETTINGS_PUT (EDENIED, by design) and the MENU needs touch - the R2 / R3 colours and the MENU row are verified in the emulator only.

# Settings text stored compactly: 10 hot ring slots instead of 2 (2026-12-22, fw 20261222v92, installed on the radio)

- **Owner approval 2026-12-22:** shrink the settings text in block S so the v87 hot ring gets more slots; write only what differs from the
  defaults, shorter keys. On the radio the text was 1652 bytes (7 of 8 pages): 2 slots.
- **What changed:** only what is STORED (rtcore/eepcfg.c `compact()` / `expand()` / `mig_check()`, tables in rtcore/eepcfg_keys.h): short key codes
  (`bl` = `Bl`, `rstk4` = `K4`), lines equal to the application's default left out (37 keys of the menu; a missing key = the default),
  registers `7074000,usbd,1` = `7074000D1`, built-in band-stack registers as empty fields. The RAM text and the API are unchanged. The reader
  takes the old long form, the compact form and a mix (later line wins). A commit whose compact text equals the stored one writes nothing
  (MENU "Keep settings" puts every default again). Details, downgrade and what an older image sees: docs/EEPROM_PRODUCT_SETTINGS.md 4.5.
  Not omitted (their load calls into the RT-core): `cw*`, `eq*`, `ssbbw`, `micgate`, `pmrtx`, `dialdiv`, `widespan` - another ~110 bytes possible
  after an equivalence test (loading `key=default` = missing in the RT-core).
- **Real radio:** v91 (md5 1a00f6a7..) -> v92 installed through the bootloader (`fwinst`, 40 blocks, CRC + SHA-256 of the flash verified;
  .FWM md5 378ef715eb3e468ed9454de4f923b9c0, source id 2c5ccf484e41). First start: the old text (1652 bytes in copy B, sequence 108) was
  rewritten by two commits (copy A sequence 109, copy B sequence 110): **1652 -> 718 bytes** stored in both copies (header + text = 734 bytes =
  3 pages; the next tier, 12 slots, needs <= 496), the RAM text 1652 bytes as before; `state`: **hot ring 10 slots usable** (was 2), ring
  sequence kept (9). The `SETTINGS_GET` dump of all 100 keys before and after the migration is identical (out/settings_keys_before_v92.txt /
  _after_v92.txt). Three reboots (console `reboot`): 70.200000 MHz USB-D FIL1, AF 26, MUTED each time, no commit at any restart; a tune to
  14.074 MHz went into ring slot 1, was there after a reboot, and back to 70.2 MHz into slot 2. After every restart `rx mute on` +
  `tx enable off`; no TX at all; sub-CPU and bootloader not touched; EEPROM outside block S (0x3FD00.. calibration) not touched.
- **Tests (RED on v91, GREEN on v92):** new fw-state `compact_table`, `compact_defaults`, `compact_stacks`, `compact_migrate`, `compact_v85`,
  `compact_mixed`, `compact_every_key` (owner's text as a fixture emu/fw/fixtures/settings_long_v91.txt: 1592 -> 669 bytes; both copies equal
  the Python reference form, every value kept, 10 slots, restart writes nothing, a tune = one slot page). The existing tests' stored-text
  helper now expands the compact form (`ts.copy` returns the RAM text, `raw` the payload); `old_copy` expects the migration commits;
  `hot_migrate` / `pmr_keys` start from a compact text; `fw-wlan budget` accepts omitted defaults (worst case 892 of 2032 payload bytes).
  Results: fw-state 21/21, fw-settings 13/13, fw-wlan 22/22, fw-bt 22/22, fw-civ 19/19, fw-ext 8/8, fw-iq 10/10, fw-tx 67/67, fw-aprs 12/12,
  fw-api 8/8, fw-console 12/12, fw-power 16/16, fw-boot 12/12, fw-input 15/15.
- **Release v0.5 note:** docs/releases/v0.5.md (fw v91) still says the ring has only 2 slots with a long settings text; v92 is not part of it.

# Release v0.5 redefined: fw 20261221v91 + bootloader 0.7 + sub-CPU 2.12, EU + JA (2026-12-22, prepared, not tagged)

- **release.conf:** TAG v0.5, FW / REL 20261221v91 (source id c969ef911e7d; the .FWM md5 1a00f6a76fe207a4adbc19937effc7ea = the image
  on the owner's radio), BL_IMAGE prebuilt/bootloader/OPEN705_BOOTLOADER_0.7_cacc77cd0dfa.bin, SUB_IMAGE main/diag/sub_diag_image.bin
  (sub 2.12, crc 4d641c8f = on the radio), NIGHTLY_* unchanged. The first v0.5 definition (fw v85, sums 26b9b13) was never tagged
  and is replaced. Installer source id 8174a6df3ada.
- **Build (the CI way):** `ICOM_REF=/none ci/build.sh release` with DK_IMAGE = a fresh `docker build --no-cache` of ci/Dockerfile
  (what the release workflow builds as svc705-tools:1 on the runner); the font rasterizer image rebuilt fresh from tools/fonttool
  gives a byte-identical ui_fonts.h. First build: sums printed (NEW), recorded; second build after deleting out/ build/ sub/out/
  dist/: all six REPRODUCED, and every file of the release folder identical. The build reads no git state, no date and no host
  path (source ids hash file contents; the tree is mounted at /work), so the tagged CI checkout gives the same packages. The zip
  itself is not byte-reproducible (file times); only the .dat sums are compared.
  EU A 66ba315e.., B ca8f5b88.., B_BL 5785159b..; JA A 815abe75.., B 3f83466a.., B_BL 2a5e0853.. (full sums in release.conf).
- **Suites:** rel-policy 663/663; rel-regions 8/8 (5 skipped: no ICOM files); rel-check 19/27 with ICOM_REF=/none and no inputs/
  (the 8 failures all open inputs/705E140.dat or dump1.bin); with the ICOM reference files present 24/27: the same 3 as for v85 -
  the ICOM-data scan finds 1548 B in firmware-main against the reviewed 1280 B (RE / public tables; owner review pending), the
  packaging tests pass. rel-twostep 22/22 (QEMU: full, nofile, again; product fw 20261221v91 c969ef911e7d in flash at guest 42 s).
- **Docs:** docs/releases/v0.5.md rewritten for v91 (everything since v0.4, two-step install, EU vs JA, map packs, known issues: SD
  hot-swap fixed in v91, the hot-state ring has only 2 slots with a long settings text); docs/TESTER_README.txt for v91; README
  features / reproducibility lines name v0.5.

# SD card swapped while running: re-init and re-mount (2026-12-22, fw 20261221v91)

- **:8099 rehearsal (v89 / v90):** card pulled and pushed in while the product firmware ran -> every write failed ("CMD.TXT could not be
  written (FatFs 1)") until a reset; `sd info` still showed 32 MHz. Cause: the firmware mounted the card once at boot and never looked at
  card detect again - the card came back unpowered (idle, default speed) while the old volume stayed mounted.
- **Fix (rtcore/sd.c sd_poll, called from rtcore_poll; as the bootloader's sd_poll):** a card-detect event or the level gone -> a running
  `sd put2` ends with "ERR card removed ..." and the prompt (rtcore/sdput.c, no FatFs call), the open read file and its fast-seek table
  dropped, f_mount(0), sd_gone; inserted -> 300 ms settle, then the whole sd_init (CMD0 .. CMD3, 4-bit, CMD6 high speed or 16 MHz) and
  f_mount again; app/map.c reopens its pack (the "changed" size answer). A file cut by the removal stays on that card incomplete.
- **Test:** fw-console `sd_hotswap` (new; the Unicorn SD model now needs the whole init after insert() and is back in default speed):
  put2 cut by the removal, `sd info` = no card, a different card mounted at 32 MHz with its own file content, put2 verified, then the
  first card again. RED on v90 (the put on the new card never completed), GREEN on v91.

# Watchdog reset during `sd put2` fixed (2026-12-22, fw 20261221v90, RADIO TEST PENDING)

- **Radio (v89, 15 GB card, 32 MiB put2 to \OPEN705\MAPTEST.BIN):** the radio reset during the upload: "watchdog reset (no feed)",
  no feed for 87 ms, the PCs the tick interrupted all in ms_now / api_cycles / __aeabi_uidivmod = a loop polling the time.
- **Cause:** the SDHI waits (sdhi.c wait_info1 / wait_info2 / wait_tran: up to 1..3 s, polling ms_now) never fed the watchdog. A card
  stays busy after a write (programming, DAT0 low) up to 250 ms (SDHC) / 500 ms (SDXC); until v89 the firmware wrote almost nothing to
  the card, so such a wait never got near the ~126 ms watchdog. Reproduced in the emulator: the Unicorn SD model now keeps a write busy
  (card.busy_s / busy_every); with 200 ms every 4th write v89 reset already at boot (0.4 s, the \OPEN705\MAPS mkdir).
- **Fix (firmware build only, SDHI_FAST):** every SD wait feeds the watchdog (as delay_ms / delay_us); the waits keep their own
  time-outs, and wdt_feed still stops feeding when the 1 kHz tick stands (hang detector). The bootloader (no watchdog) compiles as before.
  `sd put2` no longer calls f_expand (on a 15 GB card it scanned the FAT before READY2: seconds in one main-loop pass); clusters are
  allocated while written (consecutive on a card with free space at its end; fast seek takes up to 127 fragments).
- **Tests:** fw-console `sd_put_busy` (new: 1 MiB put2 with a 200 ms busy every 4th write: RED on v89 - watchdog reset; GREEN on v90),
  `sd_put`, `sd_highspeed`; fw-aprs, fw-boot, fw-state.

# Sub-CPU image from main embedded in the diagnostics: release sub image (2026-12-22, diag 0.8 4278029975c9)

- main/diag/sub_diag_image.bin is again the sub/ build of this tree (tools/sync_sub_image.sh --update; sub-image-sync 12/12): it
  carries de61881's sub diag.c change (FD 12 PLL_OFF also clears the R0 shadow). The v0.5 pin of the old image is dropped: the v0.5
  release definition is being redone.
- Sub image sub/out/open705_sub_diag.bin md5 a2e502a6a9be3769704e3a905e7c0618, crc32 (0x2000-0xffef, as `subflash check`) 4d641c8f.
  The radio runs crc 81ce9749 (built from 5cd7eb1).
- Diagnostics for the radio (DIAG_SHIP=1 scripts/build_diag.sh, no ICOM code) on 2b63105: diag 0.8 4278029975c9, md5
  e62a0f71ccf1881a0a87723dc7d30204 = out/fw/DIAG_subrel_4278029975c9.FWM in the main checkout. (On c9b1732 the same image gave
  diag 09e53cb40193, md5 4ebdb77d490f6c47885e6b616152a1cd, DIAG_subrel_09e53cb40193.FWM: v90's sdhi.c / ffconf.h are in the build id.)
- Suites (on c9b1732, the same sub image): sub-image-sync 12/12, diag-subdiag 13/13, sub boot 10, stub 9, diagfw 44, operate 51,
  stock_compare 1, subprog 19, update_cycle 16, tools 2, safety 12 - all OK (SUB_STOCK_BIN, SUB_DEC_DIR, inputs/705E140.dat).
- Rehearsal on :8099 (out/rehearsal_subrel/ in the main checkout; first pass with DIAG 09e53cb40193 + v89 in v89_diag09e53cb40193/):
  fwinstall DIAG -> `subflash check` installed 81ce9749, embedded 4d641c8f; `subflash diag REPLACE-SUB-FIRMWARE` SUBPROG_OK, 70 blocks,
  224 verified, 0 retries, 23 s, boot block crc32 0f92c1c0 before and after (unchanged); `subflash check` installed 4d641c8f =
  embedded. Second pass with DIAG 4278029975c9 the same; then fwinstall OPEN705_20261221v90.FWM (md5 fa178fda079f47734bf9b179f0d7f8c2)
  -> `ver` fw 20261221v90 acbe5e0bf822. (`status` rx FAILED: FPGA CONF_DONE low on :8099 - as in out/rehearsal_subprime/, an emulator
  limit.) The emulator now runs v90 with sub crc 4d641c8f.
- FOUND (emulator, v89 and v90): after an SD eject + insert while the firmware runs, `sd info` still says 32000 kHz and every write
  fails (`bootmenu`: CMD.TXT could not be written (FatFs 1)); a reset cures it. Looks like the re-mount does not redo the card init /
  high-speed switch (SDHI_FAST). Not fixed here (rtcore/sd*.c / sdhi.c belong to another task). out/rehearsal_subrel/04_final_state.txt.
- RADIO: not done here. Install = this DIAG, `subflash diag REPLACE-SUB-FIRMWARE`, `subflash check` (4d641c8f), then the product fw.

# SD card speed: fast seek, high-speed mode, streamed upload (2026-12-21, fw 20261221v89, RADIO TEST PENDING)

- **Owner:** "optymalizacja predkosci zapisu i odczytu karty? sprawdz na schemacie co jest mozliwe? i zmaksymalizuj".
- **Schematic (SM p.85, p.87; docs/HW_FACTS.md "SD speed limits"):** microSD J831, 4-bit bus wired (DAT0..3, CMD, CLK on P11_6..11, 22 R
  series, 100k pull-ups, TVS), card detect switch, no WP switch, card supply 3.3 V only (Q802 from H3R3V, SDPWS) -> no UHS-I; SDR25 high
  speed is the ceiling; with P1 = 64 MHz the divider gives 32 MHz at best. USB goes through a TUSB2046B USB 1.1 hub: full speed only.
- **Bottlenecks found:** (1) upload: tools/svcfile.py read the port with read(4096) - pyserial waits for 4096 bytes or the port timeout,
  so every 4 KiB stop-and-wait chunk waited the full timeout for its 1-byte ack (bench radio_svc.py: 50 ms of the 69 ms a chunk; 8 MiB in
  142 s = 59 kB/s). (2) map reads: FF_USE_FASTSEEK 0 - every backward seek (each index probe after a tile read) walked the 1.06 GB pack's
  FAT chain from its start. (3) SD clock 16 MHz default speed (the bus itself is not the limit for these uses).
- **Firmware (v89):** rtcore/sd.c fast seek (CLMT, 127 fragments) for the open read file; app/map.c caches the top 10 levels of the index
  search (16 KiB) and reopens the pack when it changes; sdhi.c `SDHI_FAST` (firmware build only): CMD6 high-speed switch + 32 MHz with a
  read check and a fall-back to 16 MHz, no CMD13 around reads; new `sd info | ls | del | put2` on the USB console (rtcore/sdput.c):
  streamed upload, 32 KiB frames with CRC-32 + offset, 128 KiB window, cumulative acks, go-back on 'N', SHA-256 of the whole file, the file
  clusters allocated while written (v90: no f_expand), run in 20 ms slices of the main loop (the radio keeps working). Bootloader image unchanged (the shared
  sdhi.c / ffconf.h changes are behind build flags; same bytes with the same build id).
- **Host:** tools/svcfile.py put: `sd put2` when offered, else the bootloader's `sd put` (fallback, `--v1`); reads ask the port only for the
  bytes still missing (fixes (1) for every bootloader too); prints kB/s.
- **Measured (emulator):** map lookups in a pack with the Europe index (458752 entries) and blobs over 256 MiB, 4 KiB clusters (fw-aprs
  `map_big`): v86 282 SD read commands / 174 ms emulated a lookup (375 / 229 ms for the first ones); v89 10.8 commands / 11.6 ms. Upload:
  QEMU (its own sd-card model; emu/qemu/test_sdspeed.py) 4 MiB in 4.34 s guest = 966 kB/s, high-speed switch to 32 MHz accepted, file
  and fsck clean; Unicorn fw-console `sd_put` 190 kB/s (its CPU model counts 8 cycles an instruction: the CPU side only).
- **Expected on the radio (estimates):** tile lookup ~150 ms -> ~5-10 ms; upload with fw v89 0.6-0.9 MB/s (USB full speed is the cap):
  1.06 GB in ~20-30 min instead of ~5 h; with the bootloader + new svcfile ~0.2 MB/s (~90 min).
- **Tests:** fw-aprs `map_big` (new), fw-console `sd_put`, `sd_highspeed` (new; the Unicorn SD model answers CMD6 when asked: card.hs /
  hs_bad), testlib.mk_sd(spc=).

# USB console missing after `bootmenu` (2026-12-19, fw 20261219v16, bootloader 0.7)

- **Symptom (radio, v54 / v55, bootloader 0.6):** twice after `bootmenu` the bootloader's console (`O705BL`) did not appear on
  the PC until the cable was replugged; the radio showed the bootloader screen.
- **Cause (most likely, not measured on the radio):** every reset of the firmware (`plat_reset`: `bootmenu`, `reboot`, faults)
  happened with the device attached: D+ pull-up on, the TUSB2046 hub powered and configured. What the PC then saw depended on
  how fast USB3R3V decays after the reset (UPWS becomes an input, R1199 pulls it down) until bootloader 0.6 drives it high
  again ~0.2 s later, and on whether the hub reported the port change in time - a partly discharged rail can reset the hub's
  logic without removing its upstream pull-up, so the PC keeps a stale hub / device. No USB or reset code changed between v52
  and v57; only timing.
- **Firmware (20261219v16, `rtcore/usbcdc.c con_detach`, from `plat_reset`):** events off, pipes NAK, D+ off for 400 ms with
  the hub powered (the PC drops the firmware's device), controller off, module clock off, UPWS low for 300 ms, then the reset.
  Enough on its own with bootloader 0.6 for every reset that passes `plat_reset`.
- **Bootloader 0.7 (`usb0.c usb_known_state`):** the controller reset to a known state at every entry, D+ off, USB3R3V off
  until 300 ms after the start (docs/BOOTLOADER.md "Bootloader 0.7"). Covers the resets outside `plat_reset` too. Not pinned
  yet (release.conf / prebuilt keep 0.6); update path: `blupdate` - checked in the emulator from the pinned 0.6 image.
- **Tests:** fw-console `bootmenu_usb_detach` (new), usbmon `dirty` (new); `tools/svcfile.py` keeps a split prompt start
  (boot-menu `console_menu` saw `vc> info` with the new timing).

# DV-DSP (IC602) as a coprocessor, phase 1: our own program runs on the radio (2026-12-19)

- **Radio run 4 (fw 20261219v08, FPGA OWN21E, program 1.3): SUCCESS.** `dvdsp on`: image 2874 bytes verified in the FPGA,
  boot 212 ms, start signature H@206 L@207 H@211 ms; ping 140 us; echo benches 64 / 256 / 1024 / 4096 bytes without one bad
  byte: 8 Mbit/s 168..191 kB/s each way (384 kB/s on the wire both ways), 4 Mbit/s 113..128, 1 Mbit/s 38..43 kB/s.
  16 Mbit/s gave CRC errors: fw 20261219v10 caps the link at 8 (10.67 Mbit/s as a bounded test option), and a damaged reply or request is
  retried (up to 2 times) after the abort pulse.
- The way there (docs/DVDSP.md 7): run 1 no boot (boot table register count 0; a non-idempotent buffer word repeated by
  `ifd_put`), run 2 hang in the set-up (196.6 MHz on a 1.3 V core rated 175 MHz; now ICOM's own 122.8 MHz PLL values),
  run 3 replies one byte late (the McSPI slave's one-word latency; replies now start `A5 5A`, dvsim models it).
- ICOM code never runs: OWN21E never routes IC553 to the C5517; the C5517 boots only from the FPGA buffer, filled and
  verified by the firmware. Open: `busy` / `clock 98` checks and the supply-current figures (with the owner); the `dvdsp on`
  answer still misses the console capture directly (`dvdsp last` / `log` work). Phase 2 (Viterbi / RS offload) waits for
  the owner.
# FreeDV digital voice: 700D, 700E, 1600 (2026-12-18, fw 20261218v36)

- **New:** FreeDV on the main CPU (`docs/FREEDV.md`). codec2 1.3.0 ported (`main/codec2/`, LGPL-2.1, provenance in
  `main/codec2/PROVENANCE.md`): the FreeDV API, the OFDM and FDMDV modems, LDPC, Codec 2 700C / 1300, with a freestanding heap and
  maths (glibc 2.36 / musl 1.2.5 parts). One change to upstream: a NEON version of the OFDM dot product (same arithmetic; the 700D
  acquisition 108 -> 21 ms a frame).
- **Reference comparison** (`main/codec2/tools/ref.sh`): upstream freedv_tx / freedv_rx / ch against our port on the host and on the
  emulated Cortex-A9, 29 cases (TX speech / test frames / clipper; RX clean, hard SNR, +20 Hz, noise only): **all bit-identical**,
  the target included (modem samples, speech, every frame's sync / SNR / errors, BER, text).
- **CPU** (192 MIPS convention): 700D RX 9.3 % clean, 15.8 % at -0.9 dB SNR, 13.3 % with no signal; TX 27 %. 700E RX 10.6 / 28.3 %,
  TX 27 %. 1600 RX 20 %, TX 23 %. Longest single call 50 ms (700D LDPC on a failing frame). Heap 254 KB at most, stack 21 KB.
  2020 not possible (LPCNet ~3 GFLOPS against the A9's 1.5 GFLOPS peak).
- **Firmware:** `main/firmware/fdv/` (glue: IQ ring -> the DIGI front end -> the engine -> the PCM paths), `app/fdview.c` + `ui/FDV.LAY`
  (the FDV screen: submode, sync, SNR, BER / frames, text, squelch, TEST), the MODE sheet's 12th tile "FreeDV", the `fdv` console;
  FreeDV and the DIGI decoders exclusive (one IQ ring, one arena); faults inside FreeDV drop it only.
- **Phase 2 interface:** `rtcore/apath.h` (`apath_rx_play`, `apath_rx_mute`, `apath_tx_write`, `apath_tx_space`, `apath_mic_read`)
  with a stub (`rtcore/apath_stub.c`) until the CPU PCM paths are merged.
- **Tests:** new suite fw-fdv (13 cases): test frames 0 bit errors in all modes through the IQ ring and the front end; 700D / 700E
  speech handed to the PCM path = upstream's decode sample for sample; TX by the application's TX key through the RT-core's gates:
  the modem samples = upstream freedv_tx's bit for bit; TX not enabled = nothing; fault recovery; the UI path.
- **Not done:** no sound and no transmission until the PCM paths exist; not tried on the radio.

# Own FPGA design: why `run ifdsp` failed, fixed (2026-12-08)

- **2026-12-08**: the full design's `run ifdsp` FAIL ("HSK0 stays high") was our command snooper: the CPU's RSPI3
  negates DSPCS between the four bytes of each word (SPCMD0 0xE70C) and `fpga/rtl/cmd_snoop.v` reset on every
  DSPCS high, so no boot-select word was ever decoded and the SHARC never got its boot stream. Reproduced word for
  word in `fpga/sim/test_link.py` (RED), fixed (words = exactly 32 bits between idle gaps), transmit path locked
  out (`TX_EN = 0`: AMS low; the DAC balls not driven at all), ADC bit order reversed from the M3 discovery
  data.
- **2026-12-08 (later)**: no net driven by two parts.
  - In route 1 the FPGA now releases RBT_*_IF at the end of the SHARC's boot stream (it follows the ADI loader
    format), before ICOM's program makes them its SPI-master outputs. Bench: 0 clk of overlap, boot intact
    (old design: 21 113 clk).
  - RBT_DI_DV is driven only in route 3.
  - Bank-2 ADC-control balls and the 12 DAC balls are plain inputs: DISC.BIN shows something holding them high.
  - New `ic705_fpga.rbf` 322 315 B, CRC-32 da4ccd7c (3252d414 withdrawn), timing met, DCCLK static low.
- **2026-12-08 (third pass)**: da4ccd7c on the radio: the SHARC never saw its boot stream.
  - Cause (reproduced line for line in `fpga/sim/test_link.py`, still to be confirmed on the radio): RBT_CS was
    passed to the SHARC's SPI_DS_I before RESETOUT (ADSP-214xx HWR 24-14).
  - Fix: SPI_DS_I is asserted only 420 us after the CPU's READ command; `A8 00 00 01` restores the pass-through.
  - New debug read-out: A9 frame in the DISC framing, 16 words (SPEC 4.5).
  - New `ic705_fpga.rbf` 326 946 B, **CRC-32 a2e0b362** (da4ccd7c withdrawn), timing met, DCCLK static low.
- **2026-12-08 (fourth pass)**: a2e0b362 on the radio: `run ifdsp` PASS.
  - Receive gave S-meter 0 and no tone. The picture matches "no FP-link tuning frame" (NCO at 0 Hz), reproduced
    in the bench; "no ADC samples" would look the same.
  - New: tuning falls back to word 13 (dial) on HF while no FP frame has arrived; the ADC FIFO re-centres.
  - New: 16 receive-path words in the A9 read-out (FP frames / word, ADC / DCO / DDC rates, ADC min / max, I / Q
    peaks).
  - New `ic705_fpga.rbf` 335 575 B, **CRC-32 c9309792**, timing met.
  - Next on the radio: receive test with the A9 block read.
- **2026-12-08 (fifth pass)**: c9309792 on the radio was still deaf.
  - New test pattern: `A8 00 00 02` puts an internal +1 kHz complex tone (-20 dBFS) on DFR_RXIF; `A8 00 00 0A`
    gives -62 dBFS; bit 2 selects the LSB side. One run separates the FPGA -> SHARC format from ADC / DDC / tuning.
  - New `ic705_fpga.rbf` 335 311 B, **CRC-32 4a943104**, timing met.
  - Simulation only; next on the radio: `fpga load` + `run ifdsp`, then receive.
  - Details: `fpga/STATUS.md`; M3 / DISC.BIN interpretation: `fpga/M2_DISCOVERY.md` 11.

# Screenshot over the console; EEPROM settings store withdrawn (2026-12-06, night)

**Emulation only (Unicorn rig). Not run on the shared QEMU machine, never on a radio.**

Diagnostics 0.6, source id `9d55b3852b63`; image `out/open705_diag.fwm` md5 `9326e4d5e681ef6630ffa41090be2a4f`.
Bootloader `05521dc5d4d8221a00cc413466c6dde9` and sub-CPU image `80d67345c2b9c6fffe14240f252030b4` unchanged.

- **`screenshot` / `shot`** (`diag/m_shot.c`, `diag/SHOT.md`): `screenshot usb` streams the picture the LCD
  controller scans out as a 24-bit BMP (480 x 272, 391 734 bytes) in base64 between `SHOT-BEGIN` / `SHOT-END` lines
  with length and CRC-32; `screenshot [<file>]` writes the same file to the card (`\\OPEN705\\SHOT0001.BMP` ...);
  `screenshot info` prints the scan-out configuration. Plane, base address, stride, size and pixel format are read
  from the VDC5 registers. Read-only; the line does not end a running audio session, time-signal decoding or the
  INPUTS page (transmit ends as for every console line). The SD form is refused while the switched rails are on
  (rule of this image); the USB form works in every state.
- PC tool `tools/screenshot705.py -p <serial device | host:port> -o <name>`: runs the command, checks length and
  CRC (three attempts), writes `<name>.bmp` and `<name>.png`.
- Tests: new suite `diag-m_shot` (5): picture equal to the rig's frame-buffer rendering pixel for pixel (boot page,
  `run lcd`, a 5/6/5 ramp), register read-back, SD file identical to the stream, no card, AUDIO page running without
  a lost audio set, the PC tool over TCP with a damaged first answer.
- **Settings in the EEPROM: not done.** The owner decided that the diagnostics do not write the settings EEPROM.
  The implementation was removed completely (the tree was back at source id `4b2d8efe7738`, image md5
  `9bc33dd357f590c0cb6b0282d1a9d700`, 18 diag suites green, before the screenshot work). What was found out about
  the EEPROM is kept in `docs/EEPROM_SETTINGS_NOTES.md` for the later firmware-main. `wlan connect` therefore still
  stores nothing; the network comes from `\\OPEN705\\WLAN.TXT`.
- Suites on this image (`./test_all.sh diag`, 19 suites): 18 green in the full run; `diag-subdiag` 8/9 in that run -
  `call_thumb` (a harness test) assumed that a session stops in ARM state after its start, which depends on the image
  layout; the test now leaves the division helper first and passes (run alone; the other 8 subdiag tests were not
  repeated after that one-line test change). boot and sub groups not run for this change (their sources and
  binaries are untouched).

# DCF77 decoder overflow fixed, V/UHF pre-amplifier text (2026-12-06, late evening)

**Emulation only (Unicorn rig, host builds, ICOM's DSP program in the stand-alone SHARC runner). The fixed image has not
run on the shared QEMU machine or on a radio.**

Diagnostics 0.6, source id `4b2d8efe7738`; image `out/open705_diag.fwm` md5 `9bc33dd357f590c0cb6b0282d1a9d700`.
Bootloader `05521dc5d4d8221a00cc413466c6dde9` and sub-CPU image `80d67345c2b9c6fffe14240f252030b4` unchanged.

- **DCF77 on the shared emulator** ("second marks not found, depth 0 %", "carrier tone -24 dBFS", no gain search): the
  cause was NOT the receiver's AGC (the section below says so; that was wrong). `find_phase()` in `diag/m_lftime_dcf.c`
  summed 60 values of the folded second in 32 bits; the sum wraps for a tone above -7.4 dBFS, and ICOM's DSP program
  holds the tone on DCX_REC at -6 dBFS peak. Sums are 64 bits now. ICOM's DSP program was run stand-alone with this
  firmware's words and a keyed carrier: AGC slow passes the second marks untouched (15 %), AGC fast removes them after
  40 ms (`diag/M_LFTIME.md` 5a, table). The rig's AGC model follows that table now; the gain search is kept and tested
  against a separate "flattening" receiver model (`RxModel.AGC_FLAT`), it does not start on ICOM's DSP with AGC slow.
  New tests: `host_dcf_rec_level`, `fw_dcf77_dsp_level` (red before the fix with exactly the emulator's lines).
- `rfpath` / `band` decoder line on V/UHF rows: `preamp: ON VPRES` / `ON UPRES` / `off` from the PA byte, as the shared
  emulator's decoder since today (`diag/rf_path.c`, `emu/diag/rfrig.py`, `test_rf.py t_preamp_att`). `HF ATT: on` on
  those rows is what the frames say (stock keeps HATONS set there; the frames are compared with stock's).

Diagnostics group after the change (JOBS=16): diag 18, dsp 24, rf 25, i2c 10, subdiag 9, qemu_defaults 7, m_bt 13,
m_dvdsp 18, m_ifdsp 13, m_wlan 16, m_gps 14, m_ntp 17, m_power 16, m_tx 25, m_audio 15, m_rxtx 15, m_txmod 9,
m_lftime 32 (re-run alone after one test was pointed at the flattening receiver model) = 296. Bootloader and sub-CPU
suites were not re-run (their sources and binaries are unchanged).

---

# Time modules merged, DCF77 gain search (2026-12-06, evening)

**Emulation only (Unicorn rigs). Nothing of this section has run on the shared QEMU machine or on a radio.**

Diagnostics 0.6, source id `212acaa383ae`; image `out/open705_diag.fwm` md5 `cfce5dae068450f125d0457ade601df4`.
Bootloader `05521dc5d4d8221a00cc413466c6dde9` and sub-CPU image `80d67345c2b9c6fffe14240f252030b4` unchanged.

Modules of the diagnostics now: bt, dvdsp, ifdsp, wlan (+ modes station / access point), gps, power, tx, audio, txmod,
**time** (`m_ntp*.c`, `m_time_lf.c`: SNTP, chrony-style client, the selector) and **lftime** (`m_lftime*.c`: DCF77 / e-CzasPL).

- Merged from the work trees `open705_mod_ntp` (time module, WLAN modes) and `open705_mod_lftime` (long-wave
  decoders): only the modules' own files and hunks; the main tree's newer `m_ifdsp.c` (hold / PLL lock wait, lend / return),
  `m_txmod`, `rf_path.c`, the rig files and `dk.sh` were kept. `mif_restore()` was rewritten on the main tree's retune path
  (hold, words, tuning word, lock wait at 25 MHz and above, gate word).
- Selector: `time source off|gps|ntp|chrony|auto [ntp|chrony]|dcf77|eczas`, `time lf dcf77|eczas|off [hours]`,
  `time lf sync [dcf77|eczas] [force]`; `time status` lists GPS, NTP, chrony, DCF77, e-CzasPL with the last result.
  Long-wave sources are on demand, start only while the receiver is idle, never write next to another writer
  (`diag/M_NTP.md` "Long-wave sources").
- DCF77 on ICOM's IF-DSP program ("second marks not found, depth 0 %" on the shared emulator): the rig's receiver model
  got an AGC that reproduces it, the module searches the receiver's gain by the marks themselves (`diag/M_LFTIME.md` 5a).
  **The search has only met the rig's AGC model**; what it prints on the shared emulator is to be read there.

Suites: `./test_all.sh` = 13 bootloader + 18 diagnostics + 8 sub-CPU. Run of 2026-12-06 (JOBS=16), all passed:

    bootloader   core 15, bootloader 6, integration 3, fwm 9, menu 5, restore 7, blupdate 4, usbmon 9, hwcheck 17, ui 14,
                 display 10, dspfpga 20, audio 10                                                           = 129
    diagnostics  diag 18, dsp 24, rf 25, i2c 10, subdiag 9, qemu_defaults 7, m_bt 13, m_dvdsp 18 (0 skipped), m_ifdsp 13,
                 m_wlan 16, m_gps 14, m_ntp 17, m_power 16, m_tx 25, m_audio 15, m_rxtx 15, m_txmod 9,
                 m_lftime 30 (0 skipped; re-run alone after one test's text match was adapted)             = 294
    sub-CPU      boot 10, stub 9, diagfw 42, operate 28, stock_compare 1, subprog 15, update_cycle 16, tools 2 = 123
    sub-image-sync 12/12

---

# One source tree (2026-12-06)

Since 2026-12-06 this tree (open705) builds and tests all three firmware parts. **Emulation only
(Unicorn harnesses); nothing here has run on a radio.** The images did not change by the move (proofs below).

| Part | Version | Sources | Image | md5 |
|---|---|---|---|---|
| Bootloader | 0.2, build id `fa852de06d0d` | `boot/`, `svc/` (+ `probes/common`, `probes/panel`) | `out/open705_bootloader.bin` / `out/open705_install.dat` | `05521dc5d4d8221a00cc413466c6dde9` / `955c1a30be8a275a16762f3ea94891c3` (unchanged) |
| Diagnostics (firmware-main), eight modules: bt, dvdsp, ifdsp, wlan, gps, power, tx, audio | 0.6, source id `c1fefc45b004` | `diag/` (+ shared `svc/`, `probes/`) | `out/open705_diag.fwm` | `64f4aca11cf7c50b29391b7e53c3c8ff` (see "Diagnostics image") |
| Sub-CPU firmware | 2.00 | `subcpu/` | `subcpu/out/open705_sub_diag.bin` = `diag/sub_diag_image.bin` | `80d67345c2b9c6fffe14240f252030b4` (unchanged); RAM stub `open705_substub.bin` `e2eb58d72ea46446e38394d86a66844b` |

## Layout

- `boot/`, `svc/`, `probes/`, `tools/`, `emu/` - the bootloader's tree, as before. No source of the bootloader build was
  touched. `build.sh` has one changed line: `build/` is emptied except `build/stale_*`, `build/diag*`, `build/m_dvdsp_ref`.
- `diag/` - diagnostics 0.6 (was `open705_all/diag`). It compiles the bootloader's files unchanged:
  `svc/{util,sha256,sdhi,diskio}.c`, `svc/fatfs`, `svc/{hw,fsg}.h`, `svc/include`, `svc/usb/usb0.h`, `probes/common`,
  `probes/panel`, `probes/dsp_common`, `probes/audio_common`, `probes/dsp_boot`. `diag/lib/` holds the two files it needs
  in its own variant: `svc.h` (the bootloader's header no longer compiles with the diagnostics: `log_close` clash) and
  `usb0.c` (other USB descriptor strings). Reason for a separate place instead of one file: every change under `svc/`
  changes the bootloader's build id and binary.
- `emu/diag/` - the diagnostics' rig and 15 suites. They run on the bootloader tree's harness modules (`emu/svcemu.py`,
  `emu/testlib.py`, `emu/uimodel/board.py`, `emu/usbmodel`, `emu/audiomodel`, `emu/dspfpga`) unchanged; `emu/diag/rig.py`
  got two adaptations: the machine is created with `ui=False` (the rig brings its own board; the bootloader's machine
  attaches one by default), and `DMachine.call()` keeps the stricter rule of the former fork (a call that does not
  return is a violation).
- `subcpu/` - sub-CPU firmware 2.00 (was `open705_sub`): `subfw/`, `subprog/`, `emu/` (8 suites, 123 tests), `tools/`,
  `ref/`, `Makefile`, `dk.sh`, `run_tests.sh`. Its tests read two inputs from outside the tree, read-only (stock
  sub-CPU flash dump, decoded official firmware; paths and overrides in `subcpu/dk.sh`).
- `build/stale_2026-12-06/` - removed on 2026-12-06 evening during the work-directory clean-up, WITHOUT an archive copy
  (a tar exclude pattern skipped it by mistake). It held superseded material only: the old `diag/` 0.4 copy,
  `build/unmerged_diag_copy`, `build.sh` before the change, the reference outputs of the bootloader build, the scratch
  tree of the first experiment. Older states of the tree are in local backups, not published (`pre_merge_2345.tgz`,
  `workdirs_2026-12-06.tar.gz`, `workdirs_2026-12-06b.tar.gz`).

## Build and test

    ./build_all.sh      # ./build.sh, sub-CPU firmware + embedded-image check, ./build_diag.sh, DV-DSP reference link
    ./test_all.sh       # 13 bootloader + 18 diagnostics + 8 sub-CPU suites, in parallel, one --rm container each (JOBS=12)
    ./test_all.sh boot | diag | sub | <suite>

Sub-CPU image in the diagnostics: `tools/sync_sub_image.sh` builds `subcpu/` and compares
`subcpu/out/open705_sub_diag.bin` with `diag/sub_diag_image.bin` (and the copies of `subprog`, the Python models and
tools that exist on both sides); `tools/sync_sub_image.sh --update` copies the image and the stub blob into `diag/`
(then `./build_diag.sh`). The check is part of `./build_all.sh` and of `./test_all.sh` (group `sub`).

## Diagnostics image

The image verified on the shared QEMU emulator on 2026-12-06 has md5 `378c42e2d6150ef7a8947016c5624c9a`. Two things
make the image built here differ from it, and neither is code:

1. That file was not a clean build: its payload carries build id `773cbf28725a` (objects left from an earlier build -
   make does not rebuild when only the id changes), its header says `diag 0.6 89932dcc292d`. `build_diag.sh` now always
   builds clean, so inner id and header agree.
2. The build id is a hash of the sources, and the sources moved: `diag/Makefile`, `diag/con_inc.c` (include path
   `lib/usb0.c`), `diag/README.md`, the new `diag/lib/`, and the bootloader tree's versions of the shared files
   (comments, `strcmp_nocase`, `sd_off`, an `#ifndef` in `lcd.h` - nothing the image links).

Proof that the code is the same: built in this tree with the two old ids forced,

    DIAG_PAYLOAD_ID=773cbf28725a DIAG_VERSION_ID=89932dcc292d DIAG_OUT=out/open705_diag_ref.fwm ./build_diag.sh

gives md5 `378c42e2d6150ef7a8947016c5624c9a`, byte for byte the verified file. `out/open705_diag.fwm` before the transmit-from-receive change (`6219b0ab...`)
differed from it in 63 bytes: the 12 characters of the id inside the payload, the id in the header's version text, and
the header's payload CRC / SHA-256 / header CRC. **Neither `6219b0ab...` nor the current file `64f4aca1...` (transmit from receive, M_TX.md 14: code changed) has been on the QEMU emulator.**

## Last full run of the one tree

`./test_all.sh` (JOBS=20), 2026-12-06, exit code 0, 20 min (the longest suite, `diag-subdiag`):

    bootloader   core 15/15, bootloader 6/6, integration 3/3, fwm 9/9, menu 5/5, restore 7/7, blupdate 4/4, usbmon 9/9,
                 hwcheck 17/17, ui 14/14, display 10/10, dspfpga 20/20, audio 10/10                      = 129
    diagnostics  diag 18/18, dsp 24/24, rf 24/24, i2c 10/10, subdiag 9/9, qemu_defaults 7/7, m_bt 13/13,
                 m_dvdsp 18/18 (0 skipped: the 6 ref_* tests ran on build/m_dvdsp_ref/c55link), m_ifdsp 13/13,
                 m_wlan 13/13, m_gps 14/14, m_power 16/16, m_tx 25/25, m_audio 15/15, m_rxtx 13/13 (diag group
                 re-run after the transmit-from-receive change, image `64f4aca1...`)                       = 232
    sub-CPU      boot 10, stub 9, diagfw 42, operate 28, stock_compare 1, subprog 15, update_cycle 16, tools 2  = 123
    sub-image-sync 12/12

---

# Status of the open705 bootloader 0.2 (2026-12-06)

**Built and verified in emulation only (Unicorn harness, `./run_tests.sh`). Not run on QEMU by this
work package, never installed on a radio, not published.**

## What exists

| Area | State |
|---|---|
| One bootloader at `0x000000-0x0FFFFF`, firmware-main at `0x100000-0xFFFFFF` | implemented; verified in emu |
| Boot screen "Open705 by Dawid SQ6EMM" + version + firmware-main state | verified in emu (pixel-exact against a host render, `test_display sdflags`) |
| firmware-main package (`.fwm`), `fwinstall` (header block last), `fwinfo`, `boot` | verified in emu (`test_fwm`: install, start, bad files, power cut at every flash command of an install) |
| Hand-over state + confirmation contract + 3 unconfirmed starts -> menu | verified in emu with test firmware-mains (`out/fwm/dummy_*.fwm`); no real firmware-main exists yet |
| POWER at power-on: 3 s menu, 10 s recovery.dat, ICOM file second press | verified in emu (`test_menu`, `test_restore recovery_*`) |
| Menu by POWER + LED, console, `CMD.TXT` | verified in emu (`test_menu`) |
| Menu by touch, confirm dialog | verified in emu on the touch-controller model (`test_display touch`); the model is written from the same stock sequence as the driver, calibration = stock defaults |
| Restore ICOM: dry run, real run, 16 MiB compare with ICOM's end state, power cuts | verified in emu (`test_restore`); order deviates from "block 0 last" on purpose, see docs/BOOTLOADER.md |
| `\recovery.dat` logic (never on a normal start, once automatically for a firmware-main package, rename to `recovery.done`) | verified in emu |
| `blupdate` | verified in emu (`test_blupdate`); **has a brick window (the whole update), reported by the test** |
| Interlocks (nothing below `0x100000` except blupdate / Restore ICOM, id + status gate, self-test on `0xFF0000`) | verified in emu (firmware checks + independent check in the flash model) |
| USB console, monitor, GDB stub, file transfer, probes | unchanged in function, re-run on the new bootloader |
| First installation through ICOM's SD updater (`out/open705_install.dat`) | **model only** (`tools/install_regions.py model_untagged()`); ICOM's updater has not been run with the file |

"Verified in emu" means: the logic is proven against register-level models written from the same
sources as the drivers (stock firmware sequences, service manual). It does not prove the hardware.

## Not done / not verified

- No run on the QEMU machine (the shared emulator is driven by the main session; steps below).
- Nothing on a radio. Real flash timing, real SD cards, the real touch panel (per-radio calibration
  is not read), real LCD, USB attach: unproven.
- No real firmware-main exists; only the test payloads `dummy_*`.
- `blupdate` cannot be made power-cut safe with one copy of the bootloader; the window is documented, not removed.
- The console prompt is still `svc> ` and the PC tools keep their file names (`svcfile.py`, `svc705.py`):
  they are protocol / file names used by scripts, left unchanged on purpose.
- A damaged tail of an ICOM `.dat` (the ~2 MiB after the MD5-protected container, not used for the
  main-CPU flash) is not detected unless the file is on the built-in list of official files (logged, not refused).

## Last full run

`./run_tests.sh`, build id `fa852de06d0d`, 18 min, exit code 0 (the last line is the audio suite):

    TOTAL core: 15/15 passed
    TOTAL bootloader: 6/6 passed
    TOTAL integration: 3/3 passed
    TOTAL fwm: 9/9 passed
    TOTAL menu: 5/5 passed
    TOTAL restore: 7/7 passed
    TOTAL blupdate: 4/4 passed
    TOTAL usbmon: 9/9 passed
    TOTAL hwcheck: 17/17 passed
    TOTAL ui: 14/14 passed
    TOTAL display: 10/10 passed
    TOTAL dspfpga: 20/20 passed
    TOTAL 10/10 passed

`out/open705_bootloader.bin` md5 `05521dc5d4d8221a00cc413466c6dde9`, `out/open705_install.dat` md5 `955c1a30be8a275a16762f3ea94891c3`.

## Runs on the shared QEMU machine (to be done by the main session)

Images: `./dk.sh qemu-prep python3 emu/qemu/prep.py` writes `out/qemu/flash_menu.bin`, `flash_fwm.bin`,
`sd_plain.img`, `sd_recovery_fwm.img`, `sd_recovery_icom.img`, `sd_install.img` (see the script's header).

1. `flash_menu.bin` + `sd_plain.img`: log must show `==== Open705 bootloader 0.2 build ... ====`,
   `started by the start code in flash block 0`, `flash: id 9d6018 IS25LP128 ok`, `firmware-main: missing`,
   `menu: staying in the bootloader (firmware-main missing)`, `main loop: menu; LED code 4`; screen = menu with six buttons.
   Console: `ver`, `info`, `menu`, `menu 5`, `flash selftest` (`OK selftest passed`).
2. `flash_menu.bin` + `sd_install.img`: `fwinstall /OPEN705/NEW.FWM dryrun`, `fwinstall /OPEN705/NEW.FWM`
   (`OK firmware-main dummy-ok 1.0 installed: ...`), `fwinfo verify`, `boot` (`OK starting firmware-main dummy-ok 1.0`;
   then USB detaches, screen off). After a reset the bootloader starts it again without the menu.
3. `flash_fwm.bin` + `sd_plain.img`, POWER held 3.5 s from power-on: `POWER held 3 s: menu forced (LED 10 Hz)`, menu.
4. `flash_menu.bin` + `sd_recovery_fwm.img`: installed automatically once, `recovery.dat` renamed to `recovery.done`, firmware-main started.
5. `flash_fwm.bin` + `sd_recovery_icom.img`: `recovery dryrun`, then `recovery YES-RESTORE-ICOM`; afterwards the flash must equal
   ICOM's end state and ICOM's firmware 1.40 must start from the reset vector.
6. `blupdate /<file>` with a copy of `out/open705_bootloader.bin` on the card: prints the token; with the token: `OK bootloader ... written (N + M blocks) and verified; restarting` (same image: not run in emulation; only differing blocks are written, the state block is erased if attempt bits were set).

---

# OBSOLETE - status of the earlier design (service image "SVC" 1.1, slots A/B)

Everything below describes software that no longer exists. Kept as history only.

# Status of SVC 1.1 (2026-12-05; 1.0: 2026-11-19)

**Built and verified in emulation only. Not installed on any radio, not published.**

## Feature matrix

| Area | Feature | State |
|---|---|---|
| Start-up | entry at 0x20005000 from the real A/B boot stage, own vectors/stacks, I-cache on (MMU + D-cache off), PMU time base | verified in emu (full chain from the reset vector) |
| LED / key | Power LED P10_3 heartbeat codes, POWER key P8_7 (solid LED while pressed; 5 s hold = boot slot A) | verified in emu |
| SD | SDHI0 polled driver (stock register sequences), FatFs R0.15 FAT32 r/w with LFN, MBR-partitioned card | verified in emu against the SDHI model; `fsck.vfat` clean after every test |
| Log | RAM ring + `\SVC\LOG.TXT`, every step logged before it runs, synced per line | verified in emu |
| Command file | `\SVC\CMD.TXT` -> executed -> `CMD.DONE` / `CMD.ERR`, rename before reset | verified in emu |
| Restore | `restoredat`: official `.dat` verified (file MD5 allow-list + container MD5), decoded on the radio, **only slot A** programmed (compare / erase / program / manual read-back / XIP compare per 64 KiB), slot SHA-256 + `slot_valid`, resumable after a power cut | verified in emu, bit-exact vs the Python decoder on 705E140.dat |
| Restore (raw) | `restore A <image> <sha256>`, `flash write/erase/verify/sha256`, `dump <region> <file>` | verified in emu |
| Self-test gate | `flash selftest` on the picture region (backup to RAM + SD, 2 patterns, restore); all slot / shared writes locked until it passed in the session | verified in emu (pass, fail with a flash that ignores programs, locked-before) |
| Write order | slot header block erased first and programmed last (interrupted restore = invalid slot); every block erased before programming | verified in emu (power-cut test checks the order and the invalid state) |
| POWER exit | serviced from `bg_poll` (boot steps, command files, long operations, after recovered faults); selects the *other* slot; same id/SR gate as all writes; refused while the target slot is invalid | verified in emu |
| Idle timeout | 20 min default without console/command/key -> leave to the other slot; `idle <min>|off` | verified in emu |
| Card robustness | every FatFs call bounded (20 s) -> continue without SD; command file retired before its boot/reset takes effect, dropped if it cannot be retired; `nonce` run-once | verified in emu (cyclic FAT on a slow card, unwritable card, repeated nonce) |
| Running slot | latched once at entry; used for the slot rule, selfupdate, exit target | verified in emu |
| Dry run | `restoredat <file> dryrun`, `restore A <img> <sha> dryrun`: full verification + block compare, zero flash commands, no gate | verified in emu (no 06/D8/02 frames) |
| Final-round hardening | page 0 of each block programmed last; exit held during picture / shared writes; fault path releases exit lock + busy LED; `PICTURE.BAK` never overwritten; nonce consumed only on success | verified in emu |
| Marker / reboot | `boot A|B` (2-state marker function, refuses an invalid target), `reboot`, `reset` (stock WDT sequence) | verified in emu (incl. the boot stage then starting stock 1.40 from A) |
| Interlocks | no write path below 0x010000 (constant check in the only erase/program primitives), region allow-list, armed window, tokens for slot B / shared / picture, slot rule, flash-ID + SR gate | verified in emu (negative tests, direct calls to the primitives) |
| Fault handling | CPU fault in a boot step is caught and the step skipped; later faults go to the monitor | verified in emu (injected data abort) |
| USB console | CDC-ACM on USB0, debug monitor, GDB stub | see `svc/usb`, `svc/mon` and their tests (other work package); core commands over the console: see below |
| File transfer | `sd put/get`, `flash read` with CRC per chunk + SHA-256 (`tools/svcfile.py`) | see integration results below |
| Packaging | `705_SVC_v1.dat`: A/B boot stage byte-exact, SVC as main image, pre-flight model, slot images | verified by re-decode + the real boot stage in emu |
| Boot screen (1.1) | step `display` after the console, before the command file: LCD_PWS + stock VDC5 sequence + backlight 40/100 through the sub-CPU (`FB A4 A4 FE`, `FC 00 00 28 FE`; code = `probes/common/lcd.c` + `subcpu.c` compiled into the image); `Open705 by Dawid SQ6EMM`, version + build id, slot + LED code. Never fatal (fault / silent sub-CPU / VDC5 time-out = skipped, all off). Off before every reset and before uploaded code (`go`, gdb). `display off|on [level]`, `\SVC\NODISPLAY`, `\SVC\DISPLAY.TRY` guard. No PWRS, no watchdog | verified in emu (`emu/uimodel/test_display.py`: pixels vs a host render, VDC5 = stock, frames, exits, faults) |
| Power-off | none (leave by reboot / POWER 5 s / removing power) | not implemented |
| Self-update / token regions | `selfupdate` (slot B, token, marker moved to A first), `flash write picture` with token, shared area via `restoredat ... shared=YES-SHARED-DAT` | verified in emu (success and refusal paths) |

"Verified in emu" means: the logic is proven against register-level models written from the same
sources as the drivers (stock firmware sequences, service manual). It does **not** prove the
hardware. First-contact risks, in order: the first flash writes outside the marker block (mitigated
by `flash selftest` on the picture region), real SD card timing, USB attach (VBUS sense, hub power),
D-cache-off performance (a full restore may take minutes).

## Last full run (sources at build id `cc4191929932`, image 1.1)

`./run_tests.sh`: core 29/29, integration over the emulated USB console 3/3, USB/monitor/GDB 9/9, hwcheck 17/17,
ui 14/14, display 9/9 (new), dspfpga 20/20, audio 10/10. Every machine of the harness now carries the LCD / sub-CPU
models, so all suites start with the boot screen on (the UI probe tests start with it switched off).
Logs: `docs/evidence/run_tests_1.1.txt`, `docs/evidence/display/` (evidence text + PNG of the screen); the
1.0 logs `test_core.txt`, `test_integration.txt`, `run_tests.txt` are kept (+ `emu/usbmodel/evidence/`).
The build is reproducible (a clean rebuild of the same sources gives the same files):

| Artifact (in `out/`, not in git) | md5 |
|---|---|
| `705_SVC_v1.dat` (SD-installable, 12,279,020 bytes) | `473474a65d71fee79f0aeca0f22a3665` |
| `svc_slotB.bin` (raw slot image, for `selfupdate`) | `6db3c0ed568c4336b023c9d0c317dc6e` |
| `svc.bin` (RAM image) | `7d58aeebeeb4b893bc0b0d6e858c3287` |
| boot stage inside the .dat | `6194af1bd0dd5d554b6526cf36b2088d` (current A/B stage, byte-exact) |

## Second emulator: QEMU (added 2026-12-05)

`./run_qemu.sh` runs the same build on the IC-705 QEMU machine (a separate tree `qemu7300`, written
independently of `emu/`): reset vector -> real A/B boot stage -> SVC from slot B. Result for build id
`231a7241f099`: SD card mounted and `\SVC\LOG.TXT` written (fsck clean), flash id read, LED code 1,
USB enumerated by QEMU's own host model, and `tools/hw_usb_check.py` (the check meant for the real
radio) passes over that console: 22 packet sizes, 100 kB transfer, CRC confirmed by the image.

**Image 1.1 has not been run in QEMU** (the result above is for 1.0, build `231a7241f099`): whether that machine
models VDC5, SCIF3 and the sub-CPU is not known here; expected outcome without them is `display: skipped`.

Limit: QEMU's flash model reports status register `00` (QE clear), so the image refuses every flash
write there (`flash_writable()` wants `40`). `flash selftest`, `restoredat`, `selfupdate` and the
marker commands are therefore covered only by `emu/` until the QEMU flash model reports QE.
The stock updater installing `705_SVC_v1.dat` from the card has not been run in QEMU either.

## Sizes and RAM

| | |
|---|---|
| Image (vectors + text + rodata + data) | 94,524 bytes = `osz 0x1713c` (budget **160 KiB**, was 256: the area above it now belongs to bss); LZSS stream in the slot `csz 0xf329`. 1.0 was 82,372 bytes: the boot screen costs 12.2 KiB (VDC5 table 2.8 KiB, font, sub-CPU link, text) |
| of which console side (USB + monitor + GDB stub) | about 21 KiB |
| bss | 687.5 KiB at `0x2002D000-0x200D8E10` (256 KiB picture backup for the self-test, **255 KiB LCD frame buffer `disp_fb` at `0x2006E700`**, 2 x 64 KiB block buffers, 16 KiB log ring, FatFs, transfer buffer); limit `0x200E0000`, 28.5 KiB free |
| stacks | `0x200E0000-0x200FFFFF` (SVC 64 KiB, ABT/UND/IRQ/FIQ 4 KiB each) |
| free for uploaded code / gdb programs | `0x20100000-0x209EFFFF`, debuggee stack `0x209F0000-0x209FFFFF` |
| untouched | `0x20000000-0x20004FFF` (boot loader page table + resident loader) |

Full map: `svc/link.ld`.

## Not done / not verified

- Boot screen: emulation only. Not known from hardware: panel timing / colours on the real LCD, whether the
  sub-CPU accepts the frames as the model does, the rail dip when LCD_PWS switches on (guard: `DISPLAY.TRY`).
- Nothing was run on hardware. Emulation timings are not predictions (no D-cache: expect a full
  `restoredat` to take minutes).
- No power-off / deep standby from the service image; charger behaviour under it is unknown.
- `restoredat` knows the IC-705 container layout only (key 0x19, start 0x64, domain 0x9C0000) and
  the official list holds one file (705E140.dat); other files need `md5=`.
- J-model radios need the J model key in the image header (build from a 705J .dat).
- exFAT cards are not supported; SDSC cards are implemented but not tested.

## Night run on the live emulator :8099 (2026-12-06, stock state set)

Everything below went through a real installer (ICOM's Firmware Update, our bootloader, or `subflash`
in the diagnostic firmware). One exception: before installing bootloader 0.2 the emulator's flash file was
put back from the factory backup, because bootloader 0.1 refuses every flash write.

| Step | Result |
|---|---|
| ICOM 1.40 Firmware Update installs bootloader 0.2 (`/IC-705/OPEN705.dat`) | ok, twice |
| bootloader installs `\recovery.dat` (firmware-main package) by itself, renames to `recovery.done` | ok |
| three unconfirmed starts -> menu; touch menu; Info; POWER short = next | ok |
| `restoreicom /IC-705/705E140/705E140.dat YES-RESTORE-ICOM` | ok: 16 MiB equal to ICOM's end state, ICOM 1.40 runs |
| `recovery` from the USB console; `fwinstall` from `\OPEN705\CMD.TXT` | ok |
| diagnostics 0.4 from flash, boot confirmation | result 0 |
| `subflash diag` (open sub-CPU firmware through SCIF3) | ok, 17 s, boot block unchanged |
| `subflash icom <705E140.dat>` (ICOM sub-CPU application back) | ok, 12 s, sub flash md5 = ICOM image |
| `run all` with the open sub-CPU firmware | 42 PASS, 0 FAIL, 2 WARN (emulator model limits: IC553 RDID, FRM 96 kHz) |
| `run subdiag` | 9/9 |
| armed `run tx` | txgate PASS; txreq/txseq/txcarrier SKIP on the open sub firmware; PA model 0 W |

Left on :8099: bootloader 0.2 + diagnostics 0.4 (md5 ba51b9a1...) + open sub-CPU diagnostic firmware.
Transcripts, screenshots and flash images: `out/rehearsal/` (`diag_final*.txt`, `subflash_*.txt`,
`flash_final_bl02_diag04.bin`, `sub_flash_final.bin`, `flash_after_restore_icom.bin`).

Not shown on :8099: POWER held 3 s / 10 s from reset and select by a 1.5 s hold (the emulator page limits
a POWER press to 0.9 s in this mode), `blupdate`, stock ICOM re-flashing the sub-CPU by itself,
`txcarrier` with RF. Nothing has run on a real radio.

Sources: the diagnostic firmware is built in the separate work tree `open705_diag` (`./build_diag.sh`) and the
sub-CPU firmware in the work tree `open705_sub`. They are NOT merged into this tree: the diagnostics build
against the older shared sources of that copy (`svc/svc.h` here differs, e.g. `led_mode`). A copy of both
lies unbuilt in `build/unmerged_diag_copy/`.

## Live emulator :8099, 2026-12-06 afternoon (diagnostics 0.6 image md5 64f4aca1..., open sub-CPU firmware 2.00)

All installs through the bootloader (`fwinstall` from CMD.TXT) and `subflash`. Evidence: `out/rehearsal/flash_bl02_diag06_rxtx_sub200.bin`, `open705_diag_0.6_rxtx.fwm`.

| Check on :8099 | Result |
|---|---|
| automatic run | 55 PASS, 0 FAIL, 0 WARN |
| bootloader POWER gestures (hold 3 s = menu, short = next, hold 1.5 s = select, touch) | ok; emulated hold times are longer than requested (3.5 s seen as about 9 s) |
| receive 14.1 MHz USB, carrier -103 / -73 / -43 dBm | S2 / S9 / S9+30; 1000 Hz tone on the emulator's speaker stream |
| audio tone, volume, mute (alone and over the running receiver) | ok |
| GPS (12/12 commands, 3D fix, locator), power status, charge manager on/off, `power off` + POWER-key wake | ok (no battery pack in the emulator: charging not exercised) |
| transmit from idle, ICOM sub firmware: 3.7 / 14.1 / 28.5 / 50.1 / 145 / 433 MHz at 100 % | 10 W each, tx_path ok; 25 % = 2.16 W |
| transmit with open sub firmware 2.00: 14.1 / 145 / 433 MHz | 10 W each, gates TXS / +VTXS / +UTXS |
| protections: SWR 2.0 / SWR 5.0 / PA 95 C | transmits 9.1 W / cut off / start refused |
| receive -> transmit -> receive, 14.1 MHz USB (manual off and 5 s time-out) | 10 W, then S-meter, speaker tone, filters and pre-amplifier back as before |
| receive -> transmit -> receive, 145 MHz FM | transmit 10 W and state restored; reception on 145 MHz itself NOT shown (S0 before and after with a test carrier) |

Not shown on :8099: POWER 10 s recovery gesture, blupdate, Bluetooth console/PTT, WLAN sockets, charging with a pack, over-current and PLL-unlock cut-offs, sub-CPU gate drop on keep-alive loss, modulation (carrier only). Nothing has run on a real radio.

## blupdate and console screenshot on :8099 (2026-12-07)

- `blupdate` shown on the live emulator with an image of different content (same sources plus one comment,
  build `453cb8926304`, 28 bytes differ): release `fa852de06d0d` -> variant -> release. After each write the
  bootloader region of the flash equals the written image byte for byte and `info` reports the new build.
  The command with the token gives no answer on the console before the restart (the client must not wait for one).
- Console screenshot (`screenshot usb`, `tools/screenshot705.py`) compared with the emulator's `/frame.png`
  taken before and after: 0 of 130560 pixels differ at frame-buffer depth (RGB565). In 24 bit, 8 pixels of one
  colour differ by 1 (5/6 -> 8 bit expansion rounds differently in m_shot.c and in the emulator).
- Evidence: `out/rehearsal/gen1/` (`bootloader_variant_453cb8926304.bin`, `flash_5_*`, `flash_6_*`, `con.bmp`,
  `emu_frame_at_shot.png`, `pcmp.py`).

## Bootloader build f5c44c9332cd (2026-12-07): card swap, menu names

- The card may be pulled and pushed in while the bootloader runs (`sd_poll()` in svc/main.c, card-detect events
  of the SDHI): removal -> log file dropped, volume unmounted, `ERR no SD card mounted`; insertion -> after 300 ms
  mounted again, the menu header (`recovery.dat: ...`) follows, the log goes on (`==== card inserted ====`).
  Test `emu/test_core.py sd_swap` (same card with a new file, another card). On :8099 the first version
  remounted in a loop: the SDHI soft reset in `sd_init()` latches "insertion" again; events up to the end of
  the mount are now discarded and the test model latches the same way.
- Menu item 2 is now `Install Open705` (was `Install recovery`); a hint line under the buttons says that items
  2-4 use `\recovery.dat` (2 = Open705 firmware, 3 = ICOM firmware). `recovery` with an ICOM file points to
  menu item 3.
- All 13 bootloader suites pass on this build (core 16 with the new test). Installed on :8099 with `blupdate`
  (fa852de06d0d -> 405c53fb8a78 -> eb57b06caf66 -> f5c44c9332cd); bootloader region equals the image except the
  state block (0xF0000, 0xF8000). The card's `/IC-705/OPEN705.dat` is the installer of this build.
- Not checked on a real radio: contact bounce of a real card slot (300 ms settle time is an assumption).

## 2026-12-07: first session on the real radio (diagnostics over USB)

Radio: user's IC-705 (ICOM "v17" = 1.41 base), bootloader 0.2 f5c44c9332cd, sub-CPU on ICOM's firmware.
Reports: `out/radio1/report_1.txt` (diag 9d55b3852b63: 39 PASS / 9 FAIL), `report_2.txt` (5c7aa8d866b8: 44 PASS / 4 FAIL).

Found on hardware, not visible on the emulator:

| Symptom | Cause | Fix |
|---|---|---|
| RIIC1 dead after a 1-byte read (rtc, charger, usbdet, pwchip FAIL) | ICMR3.ACKBT is taken only when ACKWP was already 1; `MR3 = 0x58` from 0 left ACK, the slave held SDA low | `diag/i2c.c`: ACKWP written first; `recover()` clocks a stuck slave free (ICCR1.CLO, max 9) |
| No charging (PSU 0.059 A), `hold=cold` | ICOM's sub firmware feeds the TEMP divider only on command byte 02 bit 2; we sent it to the open firmware only | `FC 02 04` also to ICOM's firmware while the charge manager is on. Charging then FAST, 192 mA (PSU 230 mA) |
| `reboot` hangs the radio | the stock-looking WDT sequence does not reset on hardware | order of the Linux r7s72100 restart handler (WRCSR read, WOVF clear, 5A5F, counter 0, A578); in `diag/plat.c` and `svc/plat.c` (bootloader not rebuilt / not reinstalled yet) |
| wdt test FAIL 509 us | CKS = 3 is P0/64 on the radio, the QEMU model counts P0/256 | test accepts both |
| accel FAIL (RIIC2 SDA 0 SCL 0) | KX123 and its pull-ups hang on the PWRS-switched 3R3V | test and `watch accel` take PWRS; WHO_AM_I 20 confirmed |
| gps FAIL | first NMEA sentence later than 2.5 s after power-up | window 8 s |
| wlan FAIL "no sync word" | sync word bits undefined on the real module (driver already tolerant) | test uses the driver's match |
| dvver / dvmode FAIL "1 bad byte" | one stray byte from the DV-DSP at every boot | up to 2 bytes before the first frame noted as boot noise |

New debug commands (`diag/m_dbg.c`): `peek`, `i2c stat|lines|probe|scan|rd|rate|unstick`, `dbg safestate|wdtreset|wdtreset2`, `blmenu`.
Charger after ICOM's restart-to-update: ChargeOption0 860F (low power, charge inhibited); the manager (`power charge on`) is not started automatically.
Emulator guards changed to match (`emu/uimodel/board.py`): frame FC 02 04 allowed, WDT start with 0x78 allowed.

### Bootloader 70f2a8882957 on the real radio (2026-12-07, blupdate over USB)

Installed and verified: `flash sha256 0 0xF0000` on the radio = the image; `reboot` from the bootloader and from diagnostics
both restart the radio (new watchdog sequence). Old image kept in a local backup (`bootloader_f5c44c9332cd.bin`, not published).

**Open defect seen during this update - not understood, not fixed:** first `blupdate` run failed with
`flash: block 0x010000 failed (verify (XIP) mismatch)`, 10 attempts in a row (5 x write + retry, ~310 ms each), although the
manual-mode read-back passed every time and the block read correctly through XIP a minute later (hash = new image).
Flash was left mixed (block 1 new, block 2 and block 0 old = not bootable). The second run completed (final 1 MiB compare
passed) and then hung in the old bootloader's watchdog reset (black screen, LED off, USB not served) until a power cycle.
Never seen with `fwinstall` (firmware-main region) on the radio, never on the emulator. Old and new image differ from
byte 0 in blocks 1 and 2. Suspect: stale data on the XIP side right after `leave_manual()` (SPIBSC read cache), cause unproven.
Until it is understood: a `blupdate` on hardware may need a second run, and the first run leaves the radio unbootable in between.

### Transmitter on the real radio (2026-12-07, 30 dB attenuator -> Siglent SVA1032X, ICOM sub firmware)

First transmissions ever of `tx on` on hardware. 14.1 MHz: 1 % / 10 % / 50 % / 100 % -> radio meter 0.03 / 0.98 / 4.94 / 10.01 W,
analyzer (+30 dB) about 0.16 / 1.1 / 5.5 / 11 W; carrier on frequency; Id 0.26 (idle) .. 1.97 A; SWR 1.00; time-out ends it.
Sweep 30 kHz .. 470 MHz at 10 %, 3 s per point: `out/radio1/txsweep_10pct.csv` (script: scratchpad txsweep.py).

| Range asked | Result |
|---|---|
| 30 .. 300 kHz | no output |
| 0.5 .. 35 MHz | carrier on frequency, 0.3 W at 0.5 MHz, 0.7 .. 1.1 W from 1 MHz |
| 40, 45 MHz | almost nothing (-30 / -17 dBm at the analyzer) |
| 50.2 .. 54 MHz | 1.0 W |
| 60 .. 70 MHz | falling: 0.5 / 0.26 / 0.04 W |
| 75 .. 100 MHz | about 0.1 W on the meter, -20 dBm at the analyzer |
| 110 .. 165 MHz | on frequency; 0.3 W at 110, 0.75 .. 0.97 W at 137 .. 155, 0.6 W at 165 |
| 174, 200 MHz | nothing |
| 250 .. 350 MHz | refused: PLL not locked |
| 400, 410 MHz | **0.9 / 0.7 W on the meter, carrier at 440 / 450 MHz** (40 MHz off, lock reported) |
| 420, 460 MHz | nothing |
| 430 .. 450 MHz | on frequency, 0.9 .. 1.1 W |
| 470 MHz | nothing on the meter, weak carrier at about 431 MHz |

Side effects found and fixed: the charge manager lost TEMP after every transmission (TEMP_PWS cleared; now fed again),
the screen was dark while transmitting (backlight sent after the mode change). `tx on` from 380 MHz up outside 430..450 MHz
prints a warning (not refused - user's decision). Cause of the 40 MHz shift: under investigation.

**The "40 MHz shift" is the first LO, 39.35 MHz above the requested frequency (measured 2026-12-07).**
Asked 400.000 and 400.300 MHz: the carrier stays at 439.348 MHz both times (= floor(f / 1 MHz) + 39.35 MHz, the LMX2571 LO of
`subcpu/subfw/op.c`), about 0.9 W. Asked 470.000 MHz: 430.647 MHz (= LO 509.35 - 2 x 39.35), weak. Asked 470.300 MHz: the meter
shows 0.91 W but nothing in 430.0 .. 432.5 MHz - where that power is was not found. Reading: the synthesis is right, the wanted
product lies outside the fixed 430..450 MHz transmit filter, and the analog APC loop raises the gain until whatever passes the
filter (LO leakage) reaches the POCV target. Not fixable in firmware (filter + PA matching). Agent notes: scratchpad
`uhf_offset_notes.md` (service manual pages by PDF index: block diagram p76, LMX2571 p90).

### Lowest usable transmit band: 630 m (decision, 2026-12-07)

**User's decision: 630 m (472-479 kHz) is the lowest transmit band of open705; anything lower (2200 m / 136 kHz etc.) is dropped - no further work on it.**

Measured on the radio (10 %, attenuator + analyzer; `out/radio1/txsweep_lf_10pct.csv`, `tx_lf_harmonics_10pct.txt`, `tx_lf_narrow_and_steps.txt`):
- 30..150 kHz: no carrier found (flat about -61 dBm at the analyzer in 30 Hz RBW); 175 / 200 / 225 kHz: -61 / -52.5 / -43 dBm; then steep rise:
  300 kHz 6 mW, 400 kHz 94 mW, 472-479 kHz 0.33-0.37 W, 500 kHz 0.5 W, 600 kHz and up full power (about 1 W at 10 %).
- 450 kHz at 100 %: 5.0 W at the analyzer (radio meter 2.38 W, SWR 1.55 shown on a matched load, Id 1.55 A). 300 kHz at 100 %: 89 mW, Id 0.38 A (drive never reaches the final).
- The radio's Po / SWR meters are wrong below about 1 MHz (read low by up to 2x; SWR up to 1.55 on a matched load).
- Harmonics below 1.8 MHz are poor: 2nd harmonic -10 dBc at 472 kHz, -13 dBc at 300 kHz, -12 dBc at 1 MHz (the selected LPF is the 160 m one, passes to 2 MHz).
  **On an antenna 630 m needs an external low-pass filter.**
- Cause (service manual schematic, agent notes scratchpad `lf_tx_notes.md`): the three PA-A stages are coupled with 0.01 uF and fed through small chokes
  (IC915 MMG3H21NT1 -> Q931 AFT05MS003N -> Q945 AFT05MS031NR1; L932 10 uH + C944 0.01 uF dominant, drain choke 6.8 uH), designed for 1.8 MHz up.
  No digital limit (FPGA word = Hz below 25 MHz), no antenna-side high-pass, calibration ruled out (one band row 30 kHz..1.6 MHz, same POCV/DRIV).
- PA temperature: thermistor THML via the sub-CPU; stock limits 371 / 531 / 598 (level 2 = reduced power, level 3 = no transmit); 98 -> about 140 during today's tests.

### Charge manager starts by itself (diag 39005a30fe11, on the radio 2026-12-07)
`power_poll()` switches the manager on once per session when a source (DC / USB) and a pack are present (not in a quick boot,
not after `power charge on|off` from the console). On the radio: "manager on (automatic: source and pack present)" 37 s after
the start (after the start-up tests), charge FAST. On :8099 it stays off (no pack in the emulated radio: hold=nobat) - the
automatic start itself is therefore verified on hardware only.

### Receiver on the real radio, ECC review (2026-12-07, diag 9112bafad43c on the radio)
- `ifdsp on` with ICOM's sub firmware: the receiver module now tunes through that firmware's operate mode (FB A1, FC 0D 07|03, frequency
  frame with the TX bit 0), back to mode 2 at `ifdsp off` and on every teardown path. On the radio: IF-DSP 3.06 / FPGA 3.00 start, block accepted.
  **Reception itself is NOT verified yet**: no signal source was connected. S-meter with the input terminated: raw 0 on 1..64.5 MHz,
  raw 27..33 at 100 / 145 / 433 MHz (`out/radio1/rx_scan_noinput.txt`). Next: HP 8642B through 30 dB (GPIB adapter not yet visible on the server).
- ECC code review of the day's changes: no CRITICAL / HIGH; the allow-list cannot set the TX bit outside the armed transmit module.
  Five MEDIUM findings fixed test-first by an ECC agent (sub-CPU left in mode 0 on teardown paths; identity read on every retune;
  ACKWP write form in two more places of i2c.c - no failing test possible, the RIIC model cannot reproduce the hardware quirk;
  `i2c scan` buffer overflow; BCD check of the frequency frame). Suites: m_ifdsp 16/16, m_rxtx 15/15, m_tx 25/25, i2c 12/12, m_power 16/16, diag 18/18, qemu_defaults 7/7.
- Still without any emulator test: `plat_reset()` sequence, m_dbg `peek` / `dbg` / `blmenu`, wdt dual acceptance, automatic manager start with a pack, TEMP re-feed after `tx off`.
- User's rule since the generator was connected: **no transmitting** (HP 8642B on the antenna port through 30 dB). `tx-disarm` sent; do not arm.
- **Receiver verified on the radio** (HP 8642B set by hand, 7.075 MHz, -43 dBm, 30 dB pad = about -73 dBm): `ifdsp on 7074000 usb 2`
  S-meter raw 199 = S7 (uncalibrated scale); raw 182 at 7.0745, decays to 0 at 7.075 (zero beat) / 7.078 / 7.1 / 7.0 / 14.1 MHz.
  So tuning through ICOM's operate mode is on frequency and selective (`out/radio1/rx_3.txt`). Still open: other bands, >= 25 MHz (PLL), level curve, sensitivity, audio.
- Receiver on the radio, HP 8642B set by hand through 30 dB (about -73 dBm at the radio), S-meter raw in the filter (`out/radio1/rx_3.txt`):
  75 kHz 160 (generator below its 100 kHz specified range, level uncertain), 225 kHz 198, 472 kHz 198, 7 MHz 199, 28.5 MHz 190 (PLL locked),
  145 MHz 263, 433 MHz 160 (about 20 dB under 145 MHz - open; suspects: tuned UHF filter driven with default instead of EEPROM values, no gain calibration).
  Level steps at 7 MHz: -103 dBm raw 54, -133 dBm raw 0 (about 5 units / dB). Audio heard from the speaker. Frequency offset generator vs radio
  about 3.5 ppm (0.5 kHz at 145 MHz, 1.7 kHz at 433 MHz) - which reference is off is not known. Receiver audio does not reach the USB codec
  (PCM2901 records silence) - needed for automatic SINAD. Still to do: sensitivity (level steps + ear / SINAD), DCF77 and eCzas off air.
- **UHF receive level fixed (diag 1b244d37f2b4 on the radio)**: the varactor-tuned V/UHF input filter (VUT1V / VUT2V from IC131) was driven from the
  stock DEFAULT calibration block. This radio's EEPROM block (+0x184..: 140/64, 179/97, 241/138 against default 144/104, 185/138, 234/198) gives
  VUT2V 95 instead of 136 at 433 MHz. `mtx_cal_get()` (m_tx.c) now serves the EEPROM block to rf_path.c (filter voltages) and m_ifdsp.c (S-meter rows).
  433 MHz at about -73 dBm: raw 159 -> 239 (about +16 dB); UHF preamp adds about 16 dB more (319). Report 48 PASS / 0 FAIL.
- OPEN (emulator only): suite diag-rf 24/25 - `t_runall` still asserts that `run all` sends no FB A1 (the receiver test now tunes through ICOM's
  operate mode by design) and the `beep` test then fails in the model (word clock 11.8 kHz). On the radio the same run passes. Fix the test / model before the next release.

### Own sub-CPU firmware on the radio: stage 1, read only (2026-12-07) - NOTHING WRITTEN
- Radio: `subflash check` identity 120E00101E00 (ICOM application), embedded image crc a4e4a7ea ok; `subflash guard` 8/8 refused (`out/radio1/sub_stage1.txt`).
- Recovery analysis (ECC agent, code + notes): the sub-CPU holds no power latch (rails run from VIN, POWER key goes to the main CPU) - by the notes
  (HW_FACTS.md), not re-read from the schematic. Boot block starts the application only when the word at 0xFFFC points to "Icom Inc"; written last;
  erased -> updater waits ("ICOM4075S"). Version rule cannot lock us out (both images carry "0.00-000"). ICOM's application cannot be read back.
- Risks left: our application has NO watchdog (a hang with a dead link needs SCRES from the main CPU - never shown on hardware); boot-block pin levels
  (TXS, backlight) are an assumption; real flash and link timing unproven; the bootloader has no subflash (recovery needs firmware-main diag);
  ICOM's image in this radio is not provably the one in 705E140.dat. Before the write: \DIAG\SUB.DAT on the card, DC + charged battery, user present.
- Power-on chain re-read from the service manual itself (2026-12-07, IC-705_SM.pdf, local copy, rendered crops): p80 IC1 TPS62110 EN (pin 4)
  on VCC with VIN; IC2 / IC3 ADP2370 EN (pin 3) on their VIN (H5R3V) -> H5R3V / H3R3V / H1R18V run whenever VCC is there. p85: PWRK -> main CPU U4 = P8_7;
  SCRES = main CPU M22 = P10_7. p86: SCRES -> IC901 NRST (hardware reset pin, R938 10k to H3R3V); IC901 supplied from H3R3V; no power-enable net on the
  sub-CPU sheet (nets: link, TXS/VTXS/UTXS, BKLV, key matrix KI0-3, PLL/shift lines, meters, TEMP_PWS, FP_*, BT_TEST/BTHOP; SWDIO/SWCLK/BOOT0/SUBTXD/SUBRXD).
- `subflash rehearse` (diag 98a45100b08c; ECC agent, test-first; emulator suites subdiag 10/10, diag-rf 25/25 after the t_runall fix): PASS on :8099 and
  **PASS on the radio** (`out/radio1/sub_rehearse.txt`): SCRES reset brings ICOM's application back, FB A1 / FB A2 hand over to the boot block, the updater
  answers 55 to "ICOM4075S", second reset returns to the application; nothing erased. So reset by SCRES and updater entry are now hardware facts.
  \DIAG\SUB.DAT (705E140.dat, sha256 verified) is on the radio's card. Not yet done: the write itself (owner present).
- Independent pre-flash verification (ECC code-reviewer agent, 2026-12-07): GO with conditions. No path writes below 0x08002000; marker word written last;
  restore from 705E140.dat byte-exact in emulation; embedded image = today's build (md5 80d67345...); subcpu tests 123/123, subdiag 10/10, sync 12/12.
  Conditions: (1) first run `subflash icom \DIAG\SUB.DAT REPLACE-SUB-FIRMWARE` on the stock radio (ICOM's own stub, rewrites the image that is there) to
  prove erase / upload / timing / checksum on silicon; (2) `subflash diag` is then the first real run of OUR stub's flash code. Known gaps: no watchdog
  in our application (a hang that repeats at every start needs SWD); a unit with a different boot block would end in a false E_CHECKSUM.
- Sub-CPU pins read from the schematic p86 (crops in out/sm): PC6 = TXS, PC7 = VTXS, PC8 = UTXS, PB2 = TEMP_PWS (R908 22R), PB0 = VDL, PA5 = TEMP,
  PC13 = SCTRG, PB4 = SCRXD, PB3 = SCSCK, PA15 = BKLV, NRST = SCRES - as subcpu/subfw assumes for the keying lines (outputs, idle low).

## 2026-12-08 (night): IC553 backup, boot sources from the SD card, discovery read-out, USB AF gate - EMULATOR ONLY

Diagnostics build `ebdb6530f564` (`out/overnight/DIAG06P.FWM`). Module description: `diag/M_BOOT.md`. **Nothing of this
has run on a radio.**

- `ic553 backup` / `ic553 extract`: IC553 read twice (READ / RDID only), `\DIAG\IC553.BIN` (written as .TMP, read back,
  renamed; an earlier file becomes .OLD), then `DV_I.BIN`, `SHARC_I.LDR`, `DATA_I.BIN`, `FPGA_I.RBF` (bit order of a .rbf).
- `fpga load <file>|icom`, `dsp load <file> [addr]|icom`, `fpga status`, `dsp status`: RAM-only boot sources with a trial
  load; guards: armed, transmit, PWRS, format; `LOAD-OWN-IMAGE` for every image whose CRC + length is not ICOM's
  (FPGA 348 812 bytes `82eb6ea3`, IF-DSP stream 144 348 bytes `28d03a6a`). Passive serial from RAM keeps the limits of
  `fpga/DATASHEET_CHECK.md` 5.2 (nSTATUS within 1 ms or no DCLK at all, 300 us before the first DCLK, nSTATUS falling,
  "all bytes sent, CONF_DONE still low", clocks and 100 ms after CONF_DONE). ICOM's path from IC553 is unchanged.
- `fpga disc <file> [version=<word>] LOAD-OWN-IMAGE` (M3 support): both DSPs held in reset, bit-banged read-out on
  P3_0..2 / P2_9, link proof (ID, VERSION, scratch, wrong magic) before anything else, 256 level polls, two gates,
  `\DIAG\DISC.BIN`, abort criteria, ICOM's bitstream configured again on every path. Refuses ICOM's own bitstream.
  The expected levels are compared with `fpga/model/m2_map.py` at test time (test `disc_table`).
- `audio usb on|off`: word 01 bit 14, ICOM's USB AF gate (found in the decompilation: FUN_2011b5dc / FUN_2011ac1c; the
  word 01 we copied came from a trace without USB). `diag/M_AUDIO.md` 5.
- Emulator: suite `diag-m_boot` (14 tests), `m_audio usb_af`; the flash model must see only opcodes 03 / 9F on RSPI4
  and 00 on the bit-banged bus in every test. The rig got a short way for bit-banged P4 writes (`rig.py`, `bootrig.py`).
- On :8099 (installed through `fwinstall /DIAG06P.FWM`, report 48 PASS / 0 FAIL): backup `crc32 3f62ffc3 md5
  9c6167424456298427c444cd54958c77`, extract gives the two listed CRCs; `fpga load FPGA_I.RBF` ends with "all bytes
  sent, CONF_DONE still low" and `dsp load SHARC_I.LDR` with "RBT_DI is driven by another part" - **model limits of the
  live emulator** (its FPGA / flash see RSPI4 only, an undriven P4_3 reads low); both fall back to IC553 and `run fpga`
  passes right after (test `q_live`). Transcripts: `out/overnight/live_*.txt`.
- Open, only the radio can answer: (1) `dsp load`: RBT_CS low selects IC553 too; it relies on the flash ignoring opcode
  00 and on ICOM's FPGA passing port-driven RBT_CK / RBT_DI to the SHARC; a part driving RBT_DI *high* is not seen by
  the check before the line is driven. (2) bit timing of the port-driven DCLK. (3) whether bit 14 of word 01 alone
  brings audio to USB_AF. (4) Review items left: `mtx_cal_get()` checks only the transmit rows of the EEPROM block.
- Still without an emulator test (unchanged from the list above): `plat_reset()`, m_dbg `peek` / `dbg` / `blmenu`,
  automatic manager start with a pack, TEMP re-feed after `tx off`.

### 2026-12-08 morning: suites green, ECC review, transmit guard (EMULATOR ONLY)
- `diag-m_boot` q_live failed because the rig's QEMU configuration still modelled port-driven DCLK and the RBT_DI
  pull-up; now as the QEMU sources have it (bootrig.attach qemu: Q:rz_a1h.c 419-430, gpio.c 149-165 / 714-716). Test was right.
- `diag-m_ntp` selector_lf and `diag-m_lftime` fw_console: stale expectations from before the 2026-12-07 change "the receiver
  tunes through ICOM's operate mode" (above): a long-wave run now starts on the stock sub firmware. The tests were updated
  at 00:37 (the earlier failing logs were of runs started before that edit). `fw_recording`: frame 281258161 is at 4..7 dB SNR,
  a 0.3 ms shift of the tape start decides whether it decodes; the test now checks first frame, N <-> time, order and the
  RTC (0.06 s off) instead of one fixed frame list.
- ECC review (opus) of the night's code: HIGH 1 fixed test-first - the transmitter would have started behind an image of
  `fpga load` / `dsp load` (also via a receiver started from it): m_tx.c and `m_tx_dsp_boot()` refuse now
  (test `tx_boot_refuses_ram`). LOW: the load guard also checks `m_tx_active()`. MEDIUM items left open: diag/M_BOOT.md 6.
- Live :8099: diag `74a35f6f5338` installed through blmenu -> bootloader `put` + `fwinstall /DIAG06Q.FWM` -> `boot`;
  report 48 PASS / 0 FAIL; transcripts `out/overnight/live2_*.txt`.
- 2026-12-08 morning, later (EMULATOR ONLY): **radio finding fixed** - `fpga load FPGA_I.RBF` failed on the radio "CONF_DONE
  still low (348876 bytes clocked)": the part needs 69..76 bytes past the 348812-byte file (stock path: CONF_DONE at 348888);
  the ff tail after a file-length bitstream is now 4096 bytes (`MB_TAIL`, diag/M_BOOT.md 3; rig `fpga.tail`, test `fpga_tail`
  - with the old 64 the rig fails exactly as the radio did). M_BOOT.md 6 review items closed test-first: `fpga disc` reads
  CONF_DONE / nSTATUS before every poll / frame and throughout the gates, aborts and reloads ICOM's bitstream (`disc_lost`);
  refuses a file equal to IC553 region 3 read at run time (`disc_region3`); `dsp load` refuses an unparsable addr
  (`dsp_addr`); the rig times passive serial against fpga/DATASHEET_CHECK.md 5.2 (`ps_timing`; three mutants, each with one
  wait / clock loop deleted, fail). DISC.BIN layout 2 (+lost, lost_phase). Build `9c3b3e5ea62e`, `out/overnight/DIAG06R.FWM`
  md5 db1d1cccc027f623c15a4b64544e92b3. Suites 40/41 (log `out/overnight/ta_all_0608R.log`); the one failure,
  `diag-m_lftime` fw_eczas_sync ("lftime status" eczas time ~11 s ahead, "last decoded 12 s ago" right after the decode), is
  deterministic and fails the same with this session's rig changes reverted: not from m_boot, open.
- 2026-12-08 morning, ON THE RADIO (owner absent, no antenna, receive only; full record `out/radio2/RESULTS.md`): diag
  74a35f6f5338 then 9c3b3e5ea62e installed (each first on :8099, report 48/0; radio report 48/0). `ic553 backup` x2 =
  crc32 3f62ffc3 (= emulator copy); `ic553 extract` = the allow-listed ICOM images. **`dsp load SHARC_I.LDR` boots ICOM's
  program 3.06 from RAM** (assumption [A] of m_boot_glue.h settled). **`fpga load FPGA_I.RBF` OK with the 4096-byte ff tail:
  CONF_DONE after 348885 bytes** (failed with 64), `run ifdsp` PASS on the RAM-loaded FPGA; `... icom` restores both.
  `audio usb on` raises the USB codec from -86.9 to -55.3 dBFS (receiver noise): word 01 bit 14 alone gates AF to USB.
  Owner-present checklist: `docs/OWNER_SESSION_2026-12-08.md`.
- 2026-12-08 ~11:40, SUB-CPU WRITES ON THE RADIO (owner present, owner approved the upload): (1) `subflash icom \DIAG\SUB.DAT
  REPLACE-SUB-FIRMWARE` = ICOM over ICOM: SUBPROG_OK, 48 blocks, checksum a405, 13 s, identity ICOM; report 48/0
  (`out/radio2/sub_icom*.txt`). **First write path proven on silicon.** (2) `subflash diag REPLACE-SUB-FIRMWARE` was sent
  (11:48) but the host tool call was interrupted/rejected: the console output is LOST (`sub_diag.txt` empty). Result: black
  screen, ~51 mA, no identity, no updater answer without reset. CORRECTED from the radio's RAM log (`log`,
  `out/radio2/log_after_subdiag.txt` lines 68-175): the install itself SUCCEEDED - open stub v1, boot block crc 0f92c1c0
  matches before and after, 62 blocks programmed, 224 verified, 0 retries, checksum 3a4d ok, SUBPROG_OK in 22 s - and then
  "the new application gives no identity". So OUR SUB-CPU APPLICATION does not start or does not talk on silicon (it
  does in the emulator). The earlier guesses (marker not written / host disconnect / open stub) are wrong. (3) Restored with
  `subflash icom ...`: first attempt no answer, SCRES + second attempt -> 55, SUBPROG_OK, 15 s, identity ICOM, report
  48/0, screen back (`sub_icom_restore.txt`, `sub_restore_check.txt`). Lesson: a command sent to the radio keeps running
  when the host side is interrupted.
- 2026-12-08 morning (EMULATOR ONLY): `diag-m_lftime` fw_eczas_sync failure was a **rig bug, not firmware**: `s.cmd` had left the
  main loop paused inside `ms_now()` (pc 2013e9a0, after `ccnt_read` returned, before `last_cyc` is stored); the test's
  `m.call("ms_now")` / `lftime_get` stored a newer count, and the resumed loop's older count wrapped: ms_now +2^32 cycles = +11.18 s
  ("last decoded 12 s ago"). Where the chunk boundary falls depends on the build, so it flips between builds (the claimed 32/32 of
  74a35f6f5338 is in no log: no old diag.sym to re-run it). Fixed test-first in `emu/diag/rig.py` DMachine.call: the paused code
  first leaves ms_now / ccnt_read (test `rig_call_clock`, fails 11385 ms / 200 ms without). No firmware change, no new FWM.
  `./test_all.sh diag` 20/20 suites (m_lftime 33/33, m_ntp 17/17; log `out/overnight/ta_diag_0608S.log`).

- DC-DC sync frequency without a scope (2026-12-08, out/radio1/spurscan_k12.txt; receive only, no antenna, generator off,
  ICOM FPGA bitstream, CW FIL3): S-meter at every 64.512 MHz/N (N 20-24, 46-81) and 12.288 MHz/M (M 4-15) candidate and
  its 2nd harmonic, against a reference 1.5 kHz away. Only two lines: 3.072000 MHz raw 82 and 6.144000 MHz raw 56
  (reference 0); every other candidate 0 (one +4 at 796 kHz). Ambiguous: 3.072 MHz is also BCLK (audio bit clock from
  the FPGA). If it is the DC-DC sync, DCCLK2 = 3.072 MHz (64.512/21, inside TPS62300 2.65-3.35 MHz). No line found in the
  DCCLK1 range (0.8-1.4 MHz): DCCLK1 not synchronised, or its spurs below the S-meter floor, or not an integer divider.
  Disambiguation planned: our own FPGA image with sync outputs static low and BCLK running - if the 3.072 line stays,
  it is BCLK.
- 2026-12-08 evening (HOST ONLY, digi): Q65 decodes and renders every WSJT-X 77-bit type (port of `unpack77`,
  `digi/src/modes/q65msg.c`, checked against WSJT-X's own pack77/unpack77 built offline; hashed `<call>` resolved from a
  32-entry table of decoded calls). The type-based plausibility check is replaced by a type-independent one (valid
  message + plog > -192): 0 wrong texts in 51 200 periods, 50 % points 0.00-0.03 dB worse (`out/digi/q65_gate.txt`);
  12 suites 5504 checks 0 failed, ARM link 94 functions; Q65-15 minimum arena 481 -> 482 K. Licence notices in `digi/`:
  GPL-3 for the library/image (owner decision).
- 2026-12-08 (EMULATOR ONLY), why `subflash diag` (11:48, radio) left no application: **cause not proven; the job's own record is
  on the radio's SD card** (`\DIAG\LOG.TXT`: every `subprog:` step with time stamps; `\DIAG\REPORT.TXT`: the `subflash: result` line) -
  read it read-only before any new write (bootloader `tools/svcfile.py get /DIAG/LOG.TXT`, or the card in a PC).
  (a) host closed the port: code + emulation say NO. Console output cannot block (out_pump writes only what fits, the 64 KiB queue
  drops old lines), DTR=0 only logs, Ctrl-C is ignored. New test `host_gone`: install started, port closed (DTR 0, no IN tokens)
  in the programming phase -> SUBPROG_OK, flash = image. The lost text is a host artefact: radio.py prints only at its end.
  (b) open stub on silicon: remains the candidate. Unproven on silicon and absent from ICOM's path: identify, ~74 000 sub->main
  read-back bytes (boot block x2, 224 verify blocks) with no retry, 1272-byte stub (ICOM 896); a lost read-back byte ends the job
  before the 0xFF00 marker block = the observed state. Flash code checked against the RM (word program, page erase, keys) and the
  link code against the boot block (0x08000140 / 0x080001CE): no difference found.
  New (test-first, `last_failed`, `icomstub`): `subflash check` prints the last update (result, blocks, phase, failing block, last
  step, kept in RAM); `subflash diag REPLACE-SUB-FIRMWARE icomstub [<file.dat>]` = our application through ICOM's own stub (the stub
  proven on silicon; checksum only). Build `38033ce57fcc`, `out/overnight/DIAG06T.FWM` md5 42461439923c6ce206e5542777019b09.
  Suites diag 20/20 + sub 9/9 (subdiag 13/13; log `out/overnight/ta_diagsub_0608T.log`). Not on :8099, not on the radio.
- 2026-12-08 late (EMULATOR ONLY, ECC agent), why OUR sub application gave no identity on the radio after a SUCCESSFUL install
  (`out/radio2/log_after_subdiag.txt`, `sub_icom_restore.txt`): pattern = 30 ms after SCRES, FB A1 + FB A2 were acted on (updater 55);
  after the first sub->main report (relink: FB A4, report read, FC 0D 02) every frame was still ACKNOWLEDGED (sub_tx 0, "no report within
  300 ms" = ack ok) but none was acted on, until the next SCRES. **Probable cause (not proven on silicon): SPI1 slave state.** ICOM's
  application resets SPI1 through RCC_APB2RSTR bit 12 before EVERY transfer (function 0x080039A0, called at 0x08003FBA report and
  0x080041D6 frame, `subcpu/ref/sub_stock.dis`); ours only toggled SPE, which (RM0377, from memory: RM not in the tree) leaves the
  shift-register bit position, TX buffer and OVR as they were - one transfer with stray/missing SCK edges and every later frame is
  garbage (parse error, no mode change, no report), ISR still acking. Ruled out from the schematic p86 (crop `out/sm/p86_subcpu_ic901-86.png`,
  region IC901 x130-430 y190-470 pt): no crystal on PH0/PH1 or PC14/PC15 (both used as I/O), BOOT0 R913 100k down, SUBRXD pulled up by
  R911 100k (`out/sm/p86_pullups-86.png`); IWDG not used by ICOM's application either (no 0x40003000 / 0xAAAA literal).
  Emulator made strict (test first): `stm32l0.py` SPI1 is bit-level, position/TX buffer/OVR survive SPE=0, only RCC reset or NRST clears
  them; new tests `test_link_survives_a_disturbed_receive`, `test_link_survives_a_cut_report` and 3 observations in `test_stock_compare`
  were RED for our image (identity dead) and GREEN for ICOM's. Fix `subfw/link.c` `spi_reset()` in rx_begin / rx_end / tx_go / tx_stop /
  link_quiesce. Sub image md5 f70a4337afcc325677677f45e6d90392 (crc 74651113), sync 12/12, diag build b7bef6820a52,
  `out/overnight/DIAG06U.FWM` md5 9ed781537884c71e1ba97514f1d8ebb6. Suites: sub 8/8 (diagfw 44, stock_compare,
  subprog 15, update_cycle 16, ...) + image-sync, diag-subdiag 13/13, diag-diag 18/18, diag-m_power 16/16 (`out/test_all/`). Not on :8099, not on the radio.
  Before the next silicon try: see the first-run plan in this entry's report (minimal app / link watchdog / updater fallback).
- 2026-12-08 afternoon, ON THE RADIO (owner present, owner approved steps 1-3): DIAG06U (b7bef6820a52) first on :8099 (report 48/0; full
  cycle there: subflash diag -> identity O705D1200D01, run all 56/0/0 SKIP, subflash icom -> ICOM; `out/radio2/emu_sub*_06U.txt`),
  then on the radio (report 48/0). **`subflash diag REPLACE-SUB-FIRMWARE` WORKS ON SILICON**: open stub v1, boot block
  0f92c1c0 unchanged, 62 programmed / 224 verified / 0 retries, checksum 2ffe, 22 s, identity O705D1200D01, FD 01 v2.00,
  flash CRC 74651113 = embedded. `run all`: 56 PASS / 0 FAIL / 0 SKIP incl. sdident, sdself (VDDA 3094 mV, TIM21 1999/2000),
  sdgpio, sdled, sdadc, sdinputs, sdpll, sdfpga. So the SPI1 reset (link.c spi_reset, as ICOM's 0x080039A0) was the cause.
  Captured live with scratchpad radio_tee.py in a detached container (`out/radio2/sub_diag2*.txt`).
  Open: `power` with our sub firmware reads temp=cold temp_raw=1023 thml=82 (ICOM's: temp=ok raw ~705): the battery
  temperature path (TEMP / TEMP_PWS) differs - check before any charging relies on it.
- 2026-12-08 evening (EMULATOR ONLY, ECC agent), open sub firmware **2.10** (identity O705D1210D01, FD 01 `02 10`):
  **TEMP=1023 explained (main side, not the sub):** divider p86 (crop x420..680 y560..700 pt) = H3R3V - R948 NTC - node -
  R949 100k - Q921 (gate TEMP_PWS = PB2 via R908, R947 pull-down); not fed = FULL SCALE, never 0; the value RISES with the
  temperature. ICOM's application drives PB2 only from command byte 02 bit 2, exactly like ours, and clears the command
  struct at A3 too (emulator: after A3+A4 PB2 low, backlight 0). m_power took "0" as "not fed", so after anything cleared
  the byte (m_tx's last frame, A3, a sub reset, `run all`) it never fed again -> raw 1023 "cold". Fixed in m_power.c: full
  scale (>= 1020) = not fed -> FC 02 04, 50 ms, ask again; such a report is never judged (temp=unfed, hold notemp);
  **hot/cold labels swapped** (low = cold, high = hot, per the divider). Emulator models the divider (unfed 4095, RC
  settle); test_m_power opensub clears the byte in the sub's RAM (was RED with the old m_power).
  **Safety nets** (PROTOCOL.md §10, `subcpu/emu/test_safety.py` 12 tests, hang/fault injection, LSI 26/56 kHz): IWDG from
  the first run mode (1.2-2.5 s), fed only by the main loop; A3 / A2 / fault / link-watchdog give-up go through a system
  reset (IWDG cannot be stopped; STOP and the updater do not feed it), keep words at RAM 0x20001C00 (the boot block
  clears only 0..0x1BFF - checked with the real boot block in emulation) send the restart straight to the updater with
  the backlight kept; link watchdog: 2 s of SCTRG activity without a good frame -> link reset, 3 in a row -> updater.
  **Parity** (`subcpu/PARITY.md`, new): command bytes 03..05 (tuning-word offset), 0D bit 0 one-shot restart, bit 2 PLL
  power-down, bits 4/5 rewrite / resend - same PLL/FPGA words as ICOM (`test_operate.StockParity`); slots 0x1F..0x32 =
  07 7F at run entry; FP_STB 40 us (ICOM ~30 us, 2.00 2 us); every sub-driven line equal to ICOM for receive at
  0.475..433 MHz (`test_operate.ReceiveLines`). Report bytes 0x0F..0x1E are always 0 and command bytes 0x16..0x19 do not
  exist in ICOM's application (README UNKNOWN closed). RF front end (IC152..156) is the MAIN CPU's (p85 -> J161 -> p89).
  tools/sync_sub_image.sh now runs everything but docker inside the tools container (and copies the models on --update).
  Sub image md5 9a2c21013aa119bb3fe0b9ecd7a69b92 (crc in FD 01 / subflash check: e8d2ffbd); suites: sub 9/9 (boot 10,
  stub 9, diagfw 44, operate 36, stock_compare, subprog 15, update_cycle 16, tools 2, safety 12) + image-sync 12/12,
  diag-subdiag 13/13 (host_gone's fixed "62 blocks" made size-independent: 2.10 = 67), diag-m_power 17/17 (on the FWM below), diag-diag
  18/18, diag-m_tx 25/25. `out/overnight/DIAG06V.FWM` md5 024e43358c91410ec135aea10317ee1c (source id d147cb04c9a4; the
  tree also holds another agent's concurrent main-side m_ifdsp work). Not on :8099, not on the radio.
- 2026-12-08 afternoon, RADIO, DSP test with the Siglent SVA1032X TG (min -20 dBm) on the antenna port through 30 dB
  (~-50 dBm at the radio, 7.075 MHz CW, zero span; SCPI control works after the analyser restart). For the test the sub
  firmware was put back to ICOM's (`subflash icom`, SUBPROG_OK 13 s; `out/radio2/sub_icom_fordsp.txt`).
  * `ifdsp on <f> <mode>` alone does NOT load the RF front-end shift registers (IC152..156 on p89, driven by the MAIN
    CPU via RFSTB/MCK/MDAT/RESL): S-meter 0 with ICOM's sub and DSP too. `band <MHz>` + `ifdsp freq <f>` fixes it.
    Gap: ifdsp on / ifdsp freq must select the band row themselves.
  * ICOM baseline (band 7.074): TG off S0, USB noise -51 dBFS; TG on S9+23 (raw 318), USB tone 1029 Hz -20.8 dBFS,
    SINAD 62.7 dB (`dsp_base_icom3.txt`).
  * Own image A, warm start: `dsp load O705RX03A.LDR LOAD-OWN-IMAGE` FAILED "HSK0 stayed low for 2 s (HSK1 high), 0xb810
    bytes, 1 pauses" = whole 47120-byte stream clocked, then a pause that never ended and no "boot accepted" (HSK1 low);
    fell back to ICOM (`dsp_A_warm.txt`). Handshake contract of our program vs ICOM's under analysis (agent).
  * The owner reports: in diag the POWER key does not switch the radio off, it starts the test run. (`power off` exists
    as a console command.) Work item: long press = power off.
- 2026-12-08 afternoon, RADIO (owner away, autonomous; receive only): DISC.RBF (c60f3269) and OWN.RBF (d76c4648) put on
  \DIAG\. **`fpga disc` WORKS ON SILICON** (`out/radio2/fpga_disc.txt`): link ok (ID 705d15c1 x3, VERSION 4d320340,
  scratch, wrong magic), 256 polls, gates 100 / 1000 ms; 7 of 27 hidden balls toggle: ch 4/8/12/21 64.466 MHz, ch 9
  58.43 MHz, ch 10 34.37 MHz, ch 11 31.32 MHz; abort criteria PASS (DCCLK1/2 P/N, NASBS low and still); ICOM restored;
  DISC.BIN 2692 B crc 968b757c on the card. **Own full design** (`fpga_own.txt`): configures from RAM (CONF_DONE after
  337627 bytes), but `run ifdsp` with ICOM's DSP 3.06: "identity word 1 of 6: HSK0 stays high" - the CPU<->SHARC link
  path of ICOM's FPGA is not reproduced; 3.072 MHz spur test postponed until fixed (agent). `fpga load icom` -> fpga
  and ifdsp PASS.
- 2026-12-08 afternoon, RADIO reference scan (ICOM sub + FPGA + DSP, `band` + `ifdsp freq`, USB FIL2, Siglent TG -20 dBm
  through 30 dB = ~-50 dBm at f+1 kHz; `out/radio2/rx_bands_icom_tg50.txt`): S-meter raw / S: 0.475 324 S9+24, 1.84 325,
  3.573 323, 5.357 326, 7.074 317 S9+23, 10.136 323, 14.074 320, 18.1 324, 21.074 318, 24.915 318, 28.074 310 S9+22,
  50.313 311 S9+22, 70.154 271 S9+15, 144.174 386 S9+35, 432.174 231 S9+5. TG off: HF readings decay from ~150 (AGC /
  meter release right after the carrier), VHF/UHF floor raw 22-35. Reference for our own DSP / FPGA / sub images.
- 2026-12-08 evening, IF-DSP (emulator / runner only; nothing on the radio or :8099): **cause of the 03A failure found and
  fixed -> O705RX04A / 04B** (`ifdsp/RADIO_TEST.md`, `out/ifdsp/radio/O705RX04?.txt`). On the SHARC the value bit of an
  INPUT flag reads the pin, and a write cannot set a flag's direction and its value in one instruction ([D] PGR rev 2.4
  p.A-12/A-13, 4-89). 03A's `BIT SET FLAGS F_HSK1_OE` read FLG1 = 1 (R332 220 k pull-up, SM p81) and made HSK1 an output
  HIGH, so `dsp load` never saw "boot accepted". The kernel and the stream were fine. The runner now models the rule (sharc_core.c
  FLAGS pin model: AMI ipu, AFOS R204 pull-down; `--no-flagpins` = old). The cosim loader (src/pin_hook.h `boot`)
  copies `mb_sharc_ram` bit for bit: pins read right after each word, SHARC_MAX_PAUSES, 10 s, plus a `BOOTMSG` line. Replaying
  `radio/stale/O705RX03A.LDR` gives exactly the radio's line "HSK0 stayed low for 2 s (HSK1 high), 0xb810 bytes, 1 pauses"
  (cosim boot "model = silicon"). Fix as ICOM [I 127644..127698, 12605f, 128bbe]: FLAGS_INIT written twice with HSK1 / HSK0
  driven high, HSK0 dropped after link_init, HSK1 by `BIT CLR FLAGS HSK1`; rbt_cs and the kernel also give direction and
  value in separate writes. 04A crc32 faf3a4e6, 04B 32b21fe6, 47132 bytes; `check.sh` all PASS. No loader change needed on
  the main side. Side finding: under the same rule 03A left TXFS / SCS_ATT / RXATTS / PDN / DACTLS at their pull-up level
  (high) for its ~2 s life. Nothing was transmitted (TXFS only drives IC441 VCTL3, no TX DAC / PA / rail). In 04 that state
  lasts <= 8 core cycles (PINDIR lines of `--pinlog`, pincheck flags).
- 2026-12-08 evening, RADIO: O705RX04A (faf3a4e6, HSK fix) warm behind ICOM: **boot accepted** (0xb81c bytes, 0 pauses,
  HSK1 low) - the 03A failure is fixed on silicon; next step fails: after `020000a0` (boot select 2) HSK1 not high within
  2 s (ICOM's program raises it at once) -> fell back to ICOM (`out/radio2/dsp_04A.txt`, `log_dsp04A.txt`). Under
  analysis (IF-DSP agent). Also seen once: `dvdsp` FAIL "no version frame within 4 s" right after a reboot; `run dvdsp`
  PASS straight after (intermittent, watch).
- 2026-12-08 late evening, IF-DSP (runner / co-simulation only): **cause of the 04A failure found -> O705RX05A / 05B**
  (`ifdsp/RADIO_TEST.md`). The kernel and board_init wrote SYSCTL = 0x600000, an absolute write. That clears IIVT (bit 2;
  1 after reset in every valid boot mode, [D] PGR rev 2.4 table A-14, HWR rev 1.1 p.4-17), so the vector table moved into
  the internal ROM. None of 04's interrupt handlers ran, the link was never polled, and the waiting 020000A0 never raised
  HSK1. ICOM does a read-modify-write (kernel 8C095). After HSK1 low ICOM waits only for the SPIB word 02 [I 126414 ->
  126453]; its DPI interrupt 128bf6 is PSVS (MISCB1 = DPI_P12), not part of the boot. The runner models IIVT (SYSCTL reset
  4; an interrupt with IIVT = 0 runs none of the program's code). The co-simulation replays 04A to exactly the radio line
  'HSK1 not high within 2 s of boot select 2, 0xb81c bytes, 0 pauses' (03A likewise).
  05 = SYSCTL read-modify-write, HSK1 low last after IRPTEN (ICOM 128baf/128bbe), plus the review fixes: rbt_cs drives
  FLAG8 only if the pin reads high (LK_CS8LOW 0xB211B), low-pin case in pincheck handover, txcheck fails on PINDIR states
  making TXFS/RXATTS/RXTHRUS a new output high (only board_init's 1-cycle start-up pair allowed), pending PINDIR flushed at
  the end of a run (pincheck kernel). Also fixed: examples/ic705_dsp.inc and hwtest t_irq.asm kept IIVT.
  05A crc32 14e82b87, 05B f9cb581d, 47192 bytes, co-sim 'OK HSK1 high after boot select 2 (0xb858 boot bytes, 1 pauses)';
  check.sh 95/95 PASS. 04 files untouched.
- 2026-12-08 evening, RADIO: O705RX05A (14e82b87, IIVT kept + HSK1 dropped last after IRPTEN): boot accepted (0xb858,
  1 pause, HSK1 low = the program reached the end of its init with interrupts on), but after `020000a0` HSK1 still not
  high within 2 s -> ICOM again (`out/radio2/dsp_05A.txt`, `log_dsp05A.txt`). So the word 02 is not received / handled:
  CPU-link receive set-up (SPIB / DPI routing / format) vs ICOM's under analysis. DISC.BIN (2692 B, 968b757c) and the
  card LOG.TXT fetched to out/radio2/ via the bootloader (`radio_svc_get.py`).
- 2026-12-08 evening, RADIO: own full FPGA da4ccd7c (OWN2.RBF, byte-framed command decode + boot_ctrl release) configures
  (CONF_DONE after 322315 bytes), but with ICOM's DSP the boot stream never reaches the SHARC: "40000 bytes clocked, 0 HSK0
  pauses, stream complete, HSK1 stayed high", then reply words ffffffff (`out/radio2/fpga_own2.txt`, `log_fpga_own2.txt`).
  Route 1 not established or boot_ctrl not passing the stream; FPGA agent asked for a sim repro + a readable debug register.
  ICOM FPGA restored (fpga / ifdsp PASS). Interim note: with ICOM's sub, `power` now reads temp=ok temp_raw=799.
- 2026-12-08 night, IF-DSP (runner / co-simulation only): **cause of the 05A failure found -> O705RX06A / 06B**
  (`ifdsp/RADIO_TEST.md`). 05A reached the end of its start-up with interrupts on, but the word 020000A0 never arrived:
  the CPU's RSPI3 (SPCMD0 0xE70C, SSLKP = 0) negates DSPCS (DPI_P06, ball L4, SM p81) after every byte, and a SHARC SPI
  slave resets on its select (HWR p.A-225), so our SPIB with WL = 32 never completed a word. ICOM uses WL = 8 and flips
  its SPIB DMA between receive (12cd1c / 12cccc, SPICTLB 0x80206) and a 40-byte transmit block (12cdb3 / 12cd63, back to
  receive at 125c5b). 06 does the same, with a 256-byte ring, 4 bytes per word, and a 15 us resync of broken words
  (LK_RESYNC). The runner now gives DSPCS a frame per byte (examples dsp_min / dsp_radio keep the old framing,
  SHARC_SPIB_CS_WORD=1). The co-simulation replays 03A, 04A and 05A to their exact radio lines. 06A crc32 da6a3d39, 06B
  6425142c, 47720 bytes, co-sim `OK HSK1 high after boot select 2 (0xba68 boot bytes, 1 pauses)`; check.sh 95/95 PASS;
  04/05 files untouched. Diag instrumentation proposal (dsp load ... keep, dsp pins, dsp word) at the end of RADIO_TEST.md.
- 2026-12-08 night, RADIO: O705RX06A (da6a3d39, 8-bit SPIB receive as ICOM) - same as 05A: boot accepted, then "HSK1 not
  high within 2 s of boot select 2, 0xba68 bytes, 1 pauses" (`out/radio2/dsp_06A.txt`). Next: instrumented probe image +
  diag `dsp load ... keep` / `dsp pins` / `dsp word` to see HSK0/HSK1 edges on silicon.
- 2026-12-08 night (2), IF-DSP: 06A on the radio failed like 05A ("HSK1 not high within 2 s of boot select 2, 0xba68
  bytes, 1 pauses"). I re-checked the link against r1_306.lst and found no static difference left:
  - SRU2 SPIB routing is identical to ICOM 12d8f3..12d940: SPIB_CLK_I = DPI_P05, SPIB_DS_I = P06, SPIB_MOSI_I = P08 (HWR
    figures A-119 / A-120, table A-112); P07 = SPIB_MISO_O (28), driven; P05 / P06 / P08 PBEN 0.
  - SPICTLB / SPIDMACB / TCB order are as ICOM's.
  - ICOM sets up its link (12606a) before HSK1 low, and so do we.
  - ICOM's DPI interrupt (128bf6) is PSVS only.
  - SM p83 / p85: DSPCK / DSPCS / DSPR are a bus from the CPU to both FPGA and DSP, with no FPGA in between.
  Built the diagnostic probe **O705RX06P** (crc32 4d902de0, receive only): after HSK1 low, HSK0 = heartbeat bursts (8 edges
  at the poll period, 20.8 us frame interrupt / 50 us core timer) plus one edge per SPIB byte received. Hypothesis table
  in ifdsp/RADIO_TEST.md; the model gives the expected patterns (cosim group probe). Non-probe sources are now **O705RX07A /
  07B** (ddc1dcab / 3bfe8a01). The radio-tested 06A file was overwritten by a rebuild (moved to radio/stale/*.rebuilt-NOT-the-
  radio-file). check.sh 97/97 PASS; 04 / 05 untouched.
- 2026-12-08 night, RADIO: **own full FPGA a2e0b362 (OWN3.RBF) + ICOM's IF-DSP 3.06: `run ifdsp` PASS (6/6 identity
  words)** - first time ICOM's DSP boots and talks through our FPGA (fix: RBT_CS_IF held high until 420 us after the
  READ command, HWR 24-14 SPI_DS_I after RESETOUT) (`out/radio2/fpga_own3.txt`). Receive path not yet: S-meter 0 with a
  -50 dBm carrier, USB only -62..-65 dBFS noise, 3.072 / 6.144 MHz spurs 0 (`rx_ownfpga.txt`) -> spur question still open
  (receiver deaf with our FPGA). FPGA agent on the RX data path; ICOM FPGA restored (fpga / ifdsp PASS). Cards now also
  hold O705RX06P (probe, 4d902de0), O705RX07A/B, OWN3.RBF.
- 2026-12-08 night, RADIO: own FPGA c9309792 (OWN4.RBF, dial-tuning fallback): `run ifdsp` PASS again, receiver still deaf
  (S-meter 0 with -50 dBm, USB -64.7 dBFS noise, spurs 0; `out/radio2/rx_ownfpga4.txt`). Needs the A9 debug read-out
  (words 16..31: FP frames, NCO, ADC samples/max/min, DDC peak) - waiting for diag `fpga dbg`. ICOM FPGA restored.
- 2026-12-08 night, DIAG06W (diag build 8b18c240ace8, `out/overnight/DIAG06W.FWM` md5 8656cf753534e78a113c583fc215652b;
  sub 2.10 image e8d2ffbd + the m_power TEMP fix of the sub agent): (1) `ifdsp on` / `ifdsp freq` select the band row
  themselves (rf_path.c `rfp_tune`: frames / relays / RXS / IC131 / word 27 as `band`, only on a row change; inside the row
  only the tuned-filter D/A; `ifdsp off` gives back a path it brought up) - the radio finding "deaf until `band`";
  (2) POWER held 2 s = power off on every page (charge-while-off rules of m_power; refused with a console line while a
  console job blocks the main loop, a test run ends first; RE-RUN ALL now only the touch button / `run all`);
  (3) `dsp load ... LOAD-OWN-IMAGE keep`, `dsp pins <ms>`, `dsp word <hex>`, `dsp release` (M_BOOT.md 4a);
  (4) `fpga dbg` (A9 debug block, 32 words decoded; also automatic in test ifdsp on an own bitstream) and
  (5) `fpga opt <hex> [EXPERT]` (A8 option word / test tone, own bitstream + receiver on only) (M_BOOT.md 4b / 4c);
  RE-RUN ALL ends transmit first even when requested late in a main-loop pass (race found by m_tx autooff). All diag
  suites green on this image (diag 18, dsp 24, rf 25, i2c 12, subdiag 13, qemu_defaults 7, m_bt 13, m_dvdsp 18, m_ifdsp 16,
  m_wlan 16, m_gps 14, m_ntp 17, m_power 17, m_tx 25, m_audio 16, m_rxtx 16, m_txmod 9, m_lftime 33, m_shot 5, m_boot 23)
  + sub-image-sync 12/12. Not on :8099, not on the radio.
- 2026-12-08 night (EMULATOR ONLY, ECC agent), open sub firmware **2.11** - radio: no LMX2571 lock from 25 MHz up with 2.10
  (DIAG06W, UNLK low at 28/50/144/432 MHz; ICOM's sub locks). Words of every path compared with ICOM's application on the
  model: ICOM on the radio (main: `FC 0D 03` + frequency for each tune) always RESTARTS the PLL (RESET, start-up set
  powered up, LO registers, FCAL) and never runs a power-down -> power-up; our FD 15 went R0 1042 -> R23 0344 + R0 0042
  -> LO -> R0 0043 (2.00 the same: never tried above 25 MHz on the radio before). Fix (op.c tune): FD 15 >= 25 MHz with the
  PLL down / not started = ICOM's restart sequence; retune while up incremental as ICOM. New test_operate.TuneLock (RED on
  2.10). Same register values as before - if 2.11 still does not lock, the next suspects are the bit-bang SPI timing and
  the LMX2571 OSCin at that moment (not visible on the model). Sub image crc 1955d083, md5
  154dc04e57a2cfd817edb95f007fddc0, embedded (diag/sub_diag_image.bin); `out/overnight/DIAG06X.FWM` md5
  eca04a2e4232dd98e58ead7cebab733c (source id 51507651ce19). Sub 9/9 suites (operate 39), image-sync 12/12, subdiag 13/13,
  m_tx 25/25, m_power 17/17. Not on :8099, not on the radio.

- 2026-12-08 evening (radio, owner away, TX ban): **DIAG06W** (8b18c240ace8, md5 8656cf75…) on :8099 then radio: install OK, report 48/0, `run all` 56 PASS 0 FAIL on both, with **our sub 2.10** (`subflash diag`: SUBPROG_OK 24 s, identity O705D1210D01, temp_raw 731 instead of 1023). `ifdsp on`/`ifdsp freq` now select the band row themselves: Siglent −50 dBm gives S9+23..25 from 475 kHz to 21 MHz without `band` (out/radio2/rx_06W_noband_tg50.txt).
  **BUG sub 2.10:** from 25 MHz up (28/50/144/432) the LMX2571 does not lock (UNLK P0_4 low → HELD); on ICOM's sub it locked (S9+22/+35/+5). Handed to the sub agent (2.11).
  **Own FPGA 4a943104 (OWN5.RBF):** `fpga dbg` works. FP link/NCO/tuning OK and the ICOM 3.06 SHARC boots, but **ADC capture broken**: max/min −32577/−32640 (0x80BF/0x8080, bits 8..14 = 0, only 0..5 change), DDC |Q| peak 0. The test pattern `fpga opt 02/0a` gives no S-meter and no 1 kHz in USB audio → the DFR_RXIF→SHARC path is broken too. Handed to a new FPGA agent (out/radio2/fpga_own5_*.txt).
  **IF-DSP probe 06P:** `keep` works. `dsp pins` shows 0 HSK0/HSK1 edges after HSK1 low, before and after 020000a0 → **H1: our program is dead right after start-up**. Handed to a new IF-DSP agent (probe 08P with stages). Diag bugs: `dsp word` without 0x parses decimal and the guard refuses the probe words 7e000000/22001300 → DIAG06X.
- 2026-12-08 night, DIAG06Y (diag build 7e9270cbef24, `out/overnight/DIAG06Y.FWM` md5 a378ef21fd5173b88159b00c356526c9;
  sub 2.11 crc 1955d083 embedded, the 06X fixes kept: hex word arguments, `dsp word` transmit set for own programs,
  10 us `dsp pins`): diag for FPGA revision 4 (81897710, VERSION 46440408): `fpga opt` takes the 16 option bits
  (mask 037f: real tone, ADC format manual / offset binary, pair mode; bit 0 still needs EXPERT); `fpga dbg` also reads
  words 32..40 and the raw ADC snapshot 64..95 (64 signed samples) when word 1 >= 46440408, adc_opt from word 5
  (M_BOOT.md 4b / 4c). All diag suites and all sub suites green on this image + sub-image-sync 12/12. Not on :8099 or the radio.

- 2026-12-08 late evening (radio, TX ban): **DIAG06Y** (7e9270cbef24, md5 a378ef21…) :8099 → radio, report 56/0, run all 56/0 (emulator). **Sub 2.11** (O705D1211D01, crc 1955d083): **PLL locks from 25 MHz up**. Siglent −50 dBm: 28 S9+22, 50 S9+23, 70 S9+15, 144 S9+35, the same as ICOM (out/radio2/rx_06Y_sub211_tg50.txt). At 432 MHz the signal sits about 1.8 kHz off: the generator/radio reference differs by about 4.2 ppm (+29 Hz at 7 MHz, +637 Hz at 144 MHz, out/radio2/freq_offset_06Y.txt). This is not a firmware error.
  **OUR FPGA RECEIVES (81897710, OWN6.RBF):** ADC two's complement, timing fixed. USB audio gives the generator tone 1529 Hz, SINAD 31.7 dB (ICOM 62 dB), S-meter S9+8..41 (ICOM S9+23). The test pattern gives 1000 Hz at S9+46..52. Pair modes 0..3 make no visible difference. The raw ADC snapshot is a clean sine. Open: SINAD/level, and `fpga dbg` kills the AF until `ifdsp off/on`. Handed to the FPGA agent. Note: USB audio needs `audio usb on`; the earlier audio checks of 4a943104 were taken without it.
  **IF-DSP 08P:** 6 pauses (stages), then HSK1 low and no frames at all, HSK0 = 1 → stopped outside an interrupt. 09P requested.
  **IF-DSP 09P:** 8 pauses (all stages), then HSK0 toggles continuously about every 13.5 µs (no frames), HSK1 stays low even after 020000a0; phases B/C changed nothing → 10P requested (out/radio2/dsp_09P_probe.txt).
  **FPGA 749775f4 (OWN7.RBF):** level fixed: S9+21 (ICOM S9+23), audio tone 1529 Hz, SINAD still 31.8 dB. The digital test pattern also gave 31.8-32.0 dB, so the limit sits after the pattern point (DFR_RXIF output side), not in the analog/DC-DC part. Back to the FPGA agent. `fpga dbg` breaks the SHARC command stream (A9 frames of 4n+2 bytes) → A9 padding in DIAG06Z.
  **IF-DSP 10P:** 8 pauses, frames are clean but only 8 bits each (probe planned 16). idx0/idx2 match the model in their top 8 bits; idx1 = 0001 1011 instead of 0001 1111, so two memory self-test bits fail on the silicon. HSK1 still does not rise. Analysis with the IF-DSP agent (out/radio2/dsp_10P_frames.txt).
  **IF-DSP 11P:** 16-bit frames, all 16 indices read (out/radio2/dsp_11P_frames.txt). idx14 = 700: the old DM(base, I4) form fails on the silicon and the ICOM-style form (11A) works. HSK1 still does not rise after 020000a0 (idx1 = bfd vs model ffb). Analysis with the IF-DSP agent.
- 2026-12-08 night, DIAG06Z (diag build 576a74c5c1ea, `out/overnight/DIAG06Z.FWM` md5 557675606e2941df40543d4a9a8aea2d,
  sub 2.11 crc 1955d083): A9 frames of `fpga dbg` / test ifdsp padded to 32-bit multiples with `a9000000` records on DSPR
  (the SHARC on the same wires, SM p81, had been muted for good by one read); `fpga dcdc a7000000|a7aa0000|a7553615`
  (three modes checked against TPS62110 / ADP2370 / TPS62300 sync ranges, SM p80; a7000000 back on `ifdsp off`; `dsp word`
  refuses A7 / A8); `dsp pins` prints every stored edge (512 = 86 lines); `fpga opt` mask ff7f (revision 6: gain code,
  L status byte, pattern frequency). All diag + sub suites green, sub-image-sync 12/12. Not on :8099 or the radio.
- 2026-12-08 night: **DIAG06Z** (576a74c5c1ea, md5 55767560…): :8099 run all 56/0 → radio, report 56/0, sub 2.11 kept. A9 frames padded, `fpga dcdc` (3 allowed words), `fpga opt` mask ff7f, `dsp pins` prints all edges. **IF-DSP 12P:** link DMA registers read out (out/radio2/dsp_12P_frames.txt). 020000a0 never arrives (idx 12 = 000), only idx 9 changes (085 → 0b5). Handed to the IF-DSP agent.
  **FPGA 2bc151b0 (OWN8):** the status byte is not the cause (all modes ~32 dB). The DC pattern is silent (−65 dBFS), so the noise depends on the signal. The spectrum shows symmetric sidebands ±478.5/±521.5/±418.5/±358.5/±299 Hz (−46..−52 dBc), the same for 1 kHz, 2 kHz and the carrier → a periodic disturbance of about 500 Hz modulating the signal (rate mismatch / sample slip?). Handed to the FPGA agent.
  **IF-DSP 13P: link DMA fixed, HSK1 high** (boot accepted, word 020000a0 answered). **13A:** dies after HSK1 low (interrupts). 14P/14A requested. Owner set a goal: a working TRX on our software by 2026-12-09 09:00 (TX ban stands); the operator application RADIO (DIAG07A) is being built by an agent.
  **SINAD SOLVED (DC-DC):** on our FPGA, `fpga dcdc a7aa0000` (forced PWM) or `a7553615` (sync 1.195/3.072 MHz) raises SINAD from 31.8 to **57.5 dB** (ICOM 62). With DCCLK static low the converters run in power-save and modulate the signal (±478 Hz sidebands). The FPGA agent will make it the default (out/radio2/fpga_own8_dcdc.txt).
  **FPGA 1364aedf (OWN9.RBF, DC-DC sync default): SINAD 61.1 dB** (ICOM 62), audio survives the padded `fpga dbg` (DIAG06Z), ADC snapshot clean (out/radio2/fpga_own9_*.txt). **Our FPGA receives at ICOM level.**
  **Band scan on our FPGA (OWN9) + sub 2.11** at −50 dBm: 475 kHz…50 MHz S9+28..31, 70 MHz S9+21, 144 MHz S9+41, 432 MHz S0 (4.2 ppm reference offset). The S-meter reads about 6–7 dB higher than ICOM (S9+23 at HF): the DFR gain needs calibrating (out/radio2/rx_own9_sub211_bands.txt).
  **S-meter calibrated:** `fpga opt 0c00` (DFR ×2) gives S9+23 at 7/14/50 MHz and S9+35 at 144 MHz, the same as ICOM, SINAD 61.3 dB. The FPGA agent will make it the default.
  **FPGA 20d6ee67** (VERSION 0x46440908): DC-DC sync + ×2 by default (S-meter = ICOM). The A8 gain code is now XOR 1. To go onto the card as OWN10.RBF with DIAG07A.
  **IF-DSP 14:** 14A (no interrupts) dies like 13A (1 pause, HSK1 not high), while 14P passes HSK1 and survives all 4 interrupt phases → the cause is in the start-up of the A images (module inits), not in the interrupts. 15P/15A requested.
- 2026-12-09 night: **DIAG07A** (RADIO operator application, d79b9d2d6450): :8099 56/0, radio OK; RADIO.CFG autostart with OWN10. Bugs: (1) autostart is deaf (no band row / sub-CPU tuning), (2) `radio on` from the console receives but about 22 dB low (S9+1 instead of S9+23) with SINAD 44.5 dB. Back to the agent → DIAG07B.
  **IF-DSP 15A: our full program starts** (HSK1 high, identity words 1–3 answered), then stops answering at word 4 → 16A requested (a second blocking write?).
  **IF-DSP 16A:** the same as 15A (identity 4 of 6). 16P: the main loop is alive (2700 edges/2 s), so the fault is in the link reply state machine after reply 3 → 17 requested.
- 2026-12-09 00:50: **DIAG07B** on the radio (autostart tuned, but the first autostart after power-on is still deaf; a console radio off/on receives). **OWN10 level unstable:** the first start after ICOM's FPGA gives S9+15..17 / 57 dB, every following one S9+1 / 44.6 dB; the ADC sees about 11.6 dB less (±29 LSB). Relays OK. Suspect an analog/ADC-SPI control that ICOM's FPGA drives and ours does not → FPGA agent.
  **IF-DSP 17A: LOAD OK** — our own program passes boot and identity (3.06/3.00/3.00) and answers words. Receive does not work yet: S-meter raw 6 'OVF', USB audio silent. 18A requested.
  **ADC is configured only by ICOM's DSP through ICOM's FPGA** (SCS_ADC is not forwarded by our FPGA; ball unknown). Workaround: start ICOM's FPGA first, then OWN10 → stable S9+15..17, SINAD 57-58.6 dB (3/3). DIAG07C with ADC priming in RADIO is being built.
- 2026-12-09 ~01:30: **OUR IF-DSP RECEIVES (18B, crc 082bc990):** with ICOM's FPGA, S9+23 at −50 dBm, S9+33 at −40 dBm, S0 with the generator off or 10 kHz away, 14 MHz S9+23, 144 MHz S9+35, identical to ICOM. **The fully own chain (main fw + sub 2.11 + FPGA OWN10 + DSP 18B) receives:** S9+9..16 (spread from the ADC configuration). USB audio is not implemented in our DSP yet (19A).
  **DIAG07C** (9b38b3c66826) on the radio: autostart with ADC priming RECEIVES after power-on (S8, USB audio SINAD 40.9 dB; generator −50 dBm). Lower than the manual priming (S9+15, 57 dB). Hypothesis: AD9266 pin mode (SCLK=DFS, SDIO=PDWN floating) → FPGA agent.
  **DIAG07D + OWN11 (08fdcffd):** after ICOM, then 3 own restarts: all good, S9+15..19 (the bad state did not reproduce). ADC balls J2=1 J1=1 N1=0 P2=1 P1=0 constant; ICOM's DSP sends 14 SPI words × 24 bits to the ADC, the last 00ff01. Pulls → CSB ∈ {J2,J1,P2}, SCLK/SDIO ∈ {N1,P1}. Handed to the FPGA agent.
- 2026-12-09 ~02:30: **FULL OWN CHAIN WORKS** (main fw diag 0.7 + sub 2.11 + FPGA OWN11 08fdcffd + IF-DSP 19B 357b5a7d, after one ICOM ADC priming start): −50 dBm → USB audio SINAD 59.3 dB @7 MHz, 59.6 @14, 59.4 @50, 61.3 @144; S9+18/19/18/31 (ICOM: S9+23/23/22/35, SINAD 62). DSP 19B with ICOM's FPGA: SINAD 62.0 dB = ICOM (out/radio2/dsp_19B_usb.txt, full_own_chain.txt). Next: RADIO with `dsp=` (DIAG07E), the ADC SPI replay (FPGA r11 0d3e9980).
  **DIAG07E** (f4383890d2a0) + RADIO.CFG with fpga=OWN11, dsp=19B: **the autostart runs the full own chain** (with ICOM priming). The first start is weaker (S8/39.6 dB); after a restart, ifdsp S9+27 / **61.9 dB**, radio S9+20 / 60.3 dB. DIAG07F = an automatic restart after the autostart.
  **DIAG07F** (8b0667046d55): the post-priming restart works, but the level is random from start to start (S8/39 dB … S9+22/62.1 dB). ICOM's ADC register list captured (r11): 08=00 09=01 0B=00 0D=00 10=00 14=81 15..17=00 2A=01 101=01 FF=01 08=00 FF=01. Hypothesis: `ifdsp off` drops PWRS → the ADC loses its SPI configuration → DIAG07G keeps the ADC rail up.
- 2026-12-09 ~03:20: **DIAG07G (7d381d4bd298): TRANSCEIVER APP 'RADIO' ON THE FULL OWN CHAIN, STABLE.** Autostart at power-on: main fw 0.7 + sub 2.11 + FPGA OWN11 + IF-DSP 19B (with 2 s of ICOM ADC priming and the PWRS rail held). −50 dBm → USB audio SINAD **62.0 dB** (ICOM 61.9), S9+28; band changes 7/14/50 MHz 61.9-62.2 dB; 2 reboots of the radio + console restart: 62.0/61.8/62.0 dB (out/radio2/radio07g_*.txt). Cause of the instability: ADC power (1R8VA ← IC417 ← 3R3V ← PWRS, SM p82/p76) was dropped at `ifdsp off`. Open items: S-meter about +5 dB vs ICOM on the own chain, the ADC set by our FPGA (no priming), TX remains blocked by the owner's ban.
  **RADIO 07G, all bands on the full own chain:** 475 kHz–50 MHz SINAD 61.8-62.3 dB, 70 MHz 59.6, 144 MHz 61.6, 432 MHz 57.9 (USB); LSB 62.0; FM works (quieting −75 dBFS vs noise −17.6); AM silent with an unmodulated carrier (OK); **CW wrong** (tone +627 Hz off, S-meter S0) → DSP 20A. Our chain's S-meter is about +5 dB vs ICOM.
  **CW OK** (my earlier test was wrong): carrier on f → 603 Hz tone, SINAD 63.8 dB; ±100 Hz → 503/703 Hz, 65.0/64.8 dB; S9+28. USB/LSB/CW/FM verified on the full own chain; AM verified only for silence on an unmodulated carrier.
  **ADC replay r12 (4125958d) k=4,5 'icom':** no format change; afterwards 3264 / 14016 samples with OR (0 before) → the experiment was stopped, analysis passed to the FPGA agent. After the reboot the normal autostart (OWN11+19B) gives S9+28, SINAD 62.2 dB (out/radio2/adcreplay_k45.txt, after_replay_reboot.txt).
  The OR counts after adcreplay were our own replay signal on ball P1 (FPGA agent, fpga/STATUS.md pass 11). **Morning summary for the owner: docs/MORNING_2026-12-09.md.**
  **FPGA r13 (cdb8f53c, OWN14, fine gain −5 dB):** RADIO autostart S9+23/23/22/35 (7/14/50/144 MHz) = ICOM, SINAD 61.8-62.1 dB. RADIO.CFG → OWN14 (backup \OPEN705\RADIO_OWN11.CFG).
- 2026-12-09 (owner, physical test): RADIO app on full own chain — main VFO dial tunes OK; AF/RF/SQL knob works (changes audio level). dialdiv not yet assessed (step per detent).
- 2026-12-09 receiver measurements, own chain (OWN14 + 19B, DIAG07H), Siglent SVA1032X TG (-20..0 dBm, 30 dB pad -> -50..-30 dBm):
  - S-meter linear: 7 MHz -50/-45/-40/-35/-30 dBm = S9+23/+28/+33/+38/+42 (raw 317..415, ~5.2 raw/dB, 1 dB compression at -30).
  - PRE: +11..12 dB on 160/40/20/10/6 m, +13 dB 2 m, +16 dB 70 cm; SINAD unchanged. ATT: -20..21 dB on HF/6 m, no effect on 2 m/70 cm (as stock). out/radio2/meas_pre_att.txt
  - AGC: audio level within 0.6 dB from -50 to -30 dBm, also with PRE on (S9+53); SINAD 62-63 dB, no overload. out/radio2/meas_strong.txt
  - Filters (tone sweep, T/N, -6 dB): USB FIL1 <100..~3300 Hz, FIL2 ~110..2900 (~2.8 kHz), FIL3 ~470..2530 (~2.1 kHz); CW FIL1 >1.2 kHz, FIL2 ~680 Hz, FIL3 ~350 Hz.
    Wider than stock nominal (3.0/2.4/1.8 k SSB, 1.2k/500/250 CW) -> filter tables to check (IF-DSP). out/radio2/meas_filters.txt
  - Frequency: after the Siglent's 4.2 ppm correction the tone lands +12 Hz at 144 MHz and +40 Hz at 432 MHz: the "432 MHz offset" is the reference difference, not a tuning error.
  - Not measured: MDS / noise floor (TG minimum -50 dBm at the antenna; needs a further 60-80 dB step attenuator).
- 2026-12-09 morning, OPERATOR UI phase 1 (agent; EMULATOR + live :8099 only, radio untouched): docs/UI_DESIGN.md (research with
  sources, design, phases, FFT spec for the IF-DSP). diag 0.8: `m_radio_ui.c` full-screen page (10 keys 92x58 px tap/hold, band
  grid + 3 stack registers, VFO A/B, digit-tap step, AGC/NB/NR, AF/RF/SQL knob function, MULTI = band, menu with DAY/NIGHT theme
  and backlight, TX shown disabled). **DIAG08B** `out/overnight/DIAG08B.FWM` md5 0ebd1c2f4615c7737e66fdfad9d9c5e9 (build
  ba2bd2187a42); all 31 suites green on 08A (`out/overnight/ta_08A.log`), m_radio 22/22 + diag 18/18 on 08B. Installed on :8099
  through blmenu -> bootloader `sd put` + `fwinstall` + `boot` (`out/live08/install_08B.txt`), report 56/0 (one `knobs` FAIL was the
  emulator encoder rest state left by the demo, PASS after turning DIAL-B back), screenshots `out/live08/*.png`.
- 2026-12-09 radio: DIAG08B (diag 0.8 ba2bd2187a42, new operator UI phase 1, docs/UI_DESIGN.md) installed via bootloader (put sha256 OK, fwinstall 10 blocks, flash CRC+SHA OK). After reboot: autostart + ADC priming OK, 7.074 USB S9+23, SINAD 62.4 dB. Note: console `ver` ends the receiver (not whitelisted) - reported to the UI agent. out/radio2/install_08B_radio.txt
- 2026-12-09, **DIAG08C** (agent; emulator + live :8099 only): console deny-list for RADIO (`ver`/`version` (new alias), `log`,
  `report`, `<x> status`, `fpga dbg|opt|dcdc|adcreplay`, typos keep the receiver; radio finding "radio: ended for `version`");
  phase 2 panorama CPU side + rendering against docs/UI_DESIGN.md 4 (word 6C, class-C frames; only with our IF-DSP program; rig
  model ScopeSharc, test `scope`, `out/radio_ui_scope.png`). `out/overnight/DIAG08C.FWM` md5 d29603106e1ec11f4b1fbe7302ba8bbf,
  build f2855430af50; all 31 diag + sub suites green (`out/overnight/ta_08C.log`, m_radio 23/23). :8099 via bootloader: report
  56/0, `version`/`log`/`power status` keep RADIO, scope refused on ICOM's DSP (`out/live08/demo_08C.txt`). Not on the radio.
- 2026-12-09, **DIAG08D / DIAG08E** (agent; emulator + live :8099 only). 08D (`out/overnight/DIAG08D.FWM` md5
  abc5da2033c7980e062d9f71d3d3e9cb, build 8b225489fb2c): own allow-list O705RX20A/20B, autostart with dsp=O705RX20B + dspcrc
  passes every gate (test `autostart_dsp20`, real file), WIDTH / SHIFT on the PBT knob (word 20 edges, SSB / AM; test `pbt`);
  31/31 suites (m_lftime fw_dcf77_agc_variants once a host-time timeout under load, PASS alone). **08E**
  (`out/overnight/DIAG08E.FWM` md5 a304364b0f44de89890050351392eb0b, build e207b1cb28f7) = 08D + panorama zoom with one touch /
  MULTI (resistive panel, docs/TOUCH_MULTITOUCH.md; test `scope_zoom`) + O705RX21A/21B in the allow-list (scope gate opens with
  21B; 6C resent after 1 s without frames; test `autostart_dsp21`); 31/31 suites (`out/overnight/ta_08E.log`, m_radio 27/27);
  :8099 through the bootloader: report 56/0 (`out/live08/install_08E.txt`). Not on the radio.
- 2026-12-09 radio: DIAG08E (e207b1cb28f7, UI phase 1 + scope + PBT/WIDTH + single-touch zoom) + IF-DSP 21B (15f18e43, stock-width filters + panorama frames). RADIO.CFG -> O705RX21B (old one kept as \OPEN705\RADIO_19B.CFG). Autostart OK, 7.074 USB S9+23 SINAD 62.3 dB.
  - Filters with ATT on (-70 dBm, so the T/N metric does not saturate): USB FIL2 300..2700 (2.4 k), FIL3 600..2400 (1.8 k) = stock; CW FIL2 ~570, FIL3 ~310 Hz (metric still inflates CW). The earlier -50 dBm sweep overstated all widths (T/N ceiling ~61 dB). out/radio2/meas_filters_21B*.txt
  - Scope on the radio: +3 kHz tone on bin 135 at 48 kHz span, correct at 12 kHz span. Open: junk in the lowest ~15 bins (DSP), noise floor below display floor (UI). out/radio2/shots/
- 2026-12-09, **DIAG08F / DIAG08G** (agent; emulator + live :8099 only). 08F (`out/overnight/DIAG08F.FWM` md5
  c45309b6037aa41cd03a5dc1d108218c, build f41e04624673): scope auto reference (median - 6 dB, REF on SPAN hold / menu), EXIT key,
  edge clip (auto: 16 bins only with 21A/B), O705RX21C/21D in the allow-list, frame reader clocks the 21C/D pad words; 31/31.
  **08G** (`out/overnight/DIAG08G.FWM` md5 b244b9de15b2569d23efe9d3d30e2fb0, build 750d41127e4f): mechanical meter movement for
  S / Po / SWR / ALC / COMP / Id / Vd (`diag/m_meter.c`, fixed point Q16, 100 Hz; ANALOG rise 0.21 s, overshoot 3.6 %), BAR or
  NEEDLE (arc), tap cycles the meter, Vd live (m_power `power_sense_now`), TX meters only test values; docs/UI_DESIGN.md 2a.
  31/31 on the earlier 08G build (e39c23b599c0) + m_radio 30/30, m_power 17/17, subdiag 13/13, diag 18/18 on the final; :8099
  report 56/0, Vd 13.7 V on the needle (`out/live08/61_08G_vd_needle.png`). Not on the radio.
- 2026-12-09 HP 8642B (GPIB via XyphroLabs UsbGpib, /dev/usbtmc1; HP-IB codes FR..MZ / AP..DM, send slowly ~1 s apart or it hangs). HP level vs Siglent: -1.65 dB below 4 MHz (-1.95 @70 kHz), -0.1..-0.5 dB above; linear 0..-70 dBm. out/radio2/hp8642_direct_full.txt. (A damaged cable faked a 40-96 dB "pad"; replaced.)
- 2026-12-09 RX down to 70 kHz works on our chain: S9 test 137.5/220/475 kHz OK, 70 kHz ~9 dB less sensitive.
- 2026-12-09 S-meter curve (HP direct, 14 freqs 70 kHz-432 MHz, -139..-13 dBm): log detector 5.175 raw/dB on every band, linear within 0.2-0.4 dB over ~95 dB; per-band offsets + PRE/ATT in docs/SMETER_CAL.md (IARU R1 table for firmware, owner's choice).
- 2026-12-09 radio: DIAG08G (750d41127e4f: auto scope REF, EXIT key, meters with needle ballistics, Vd) + IF-DSP 21D (3b6c8736, scope edge fix). RADIO.CFG -> 21D (21B cfg kept as RADIO_21B.CFG). S9 (-73 dBm) at 7.074 reads S9, scope clean edges, noise visible. out/radio2/shots/scope_08g_21d*.png
- 2026-12-09 sensitivity, HP 8642B direct (levels corrected), USB FIL2 (2.4 k), our chain 08G+21D: 10 dB SINAD with PRE on: 137.5k -113.8, 475k -120.8, 1.84 -123.7, 3.6 -123.7, 7 -122.5, 14 -122.2, 21 -121.9, 28 -121.7, 50 -121.8, 70 -113.1, 144 -127.6, 432 -124.7 dBm; PRE off ~10-11 dB worse. "MDS" (3 dB SINAD, 2.4 k) PRE on -131..-137 dBm on HF..UHF. Stock spec (10 dB S/N SSB, PRE on): HF 0.16 uV = -122.9, 144/430 0.11 uV = -126.2 -> HF/2 m at or better than spec, 70 cm 1.5 dB short, 6 m ~3 dB short (stock uses P.AMP2 there; only P.AMP1 implemented). 4 m (70 MHz) ~9 dB weak. out/radio2/sens_summary.txt
- 2026-12-09, **DIAG08H** (agent; emulator + live :8099 only): `out/overnight/DIAG08H.FWM` md5 4f2906c45004f4e931116f8b4df644e1,
  build 46cd16b297ca. S-meter calibrated to IARU R1 from docs/SMETER_CAL.md (table by frequency, PRE/ATT, floor below raw 30
  not extrapolated, `smeterdbm=` / menu dBm readout). 31/31 suites (`out/overnight/ta_08H.log`); :8099 report 56/0
  (`out/live08/report_08H.txt`). Not on the radio.
- 2026-12-09, **DIAG08I** (agent; emulator + live :8099 only): `out/overnight/DIAG08I.FWM` md5 1ef02ad1b50711ae1ab2e8ccaadcd247,
  build a627c192e77a; 30 suites + m_radio 34/34 (`out/overnight/ta_08I.log`, band re-run after a test timing fix); :8099
  report 56/0, screenshots `out/live08/7*_08I_*.png`. Screens are data. Layout files `\OPEN705\UI\*.LAY` with built-ins
  `diag/ui/` (MAIN, SCOPE, ANALOG, DUAL, BAND, MENU, XVTR, FREQ = the owner's templates halved) and themes `THEME_*.PAL`
  (DAY, NIGHT, PHOSPHOR, AMBER). A bad file falls back to its built-in with an error line. `ui list|reload|check|export|screen|theme`.
  Format: docs/UI_LAYOUT_FORMAT.md. 3D waterfall (20 traces, hidden-line removal, partial clear; emulator 18.5 frames/s,
  20.8 ms a frame). Physical keys bound to their printed functions (docs/UI_PHYSICAL_KEYS.md); "not available yet" /
  "TX disabled" otherwise; MULTI no longer steps bands. Tests m_radio 34 (new: view_08i, layouts, phys_keys).
- 2026-12-09 radio: DIAG08I (a627c192e77a: 08H S-meter IARU R1 calibration + layout-file UI from owner templates, themes, 3D waterfall, physical keys per printed labels). Verified with HP 8642B: every point 70 kHz..432 MHz, PRE off/on, -103..-13 dBm reads within 0.2 dB (S9 = -73 HF / -93 VHF, S9+60 = -12.9 dBm). Below the noise floor shows "<S.." / "<-104 dBm". out/radio2/smeter_verify_08I.txt
- 2026-12-09 owner feedback on 08I: digits/letters must be rounded (anti-aliased OFL font), "g" descender wrong -> UI agent. Bug: MAIN scope strip says "SCOPE: needs our IF-DSP program" whenever the scope is off, although 21D (our IF-DSP) is loaded (m_ui_lay.c:361 ignores own_dsp()) -> fix + auto-start strip scope in 08J. out/radio2/shots/main_08I.png
- 2026-12-09, **DIAG08J** (agent; emulator only): `out/overnight/DIAG08J.FWM` md5 b4158ca8dd33875cf303801930bc340f, build
  47710f53cd9f. Settings menu (groups -> items -> editors, touch + MULTI), RADIO.CFG written back atomically (RADIO.TMP,
  RADIO.BAK, owner lines kept, a card error never taken for "no file"), transverter profiles editable (xvtr1..4=), S-meter table
  read-only view, IF-DSP / FPGA image choice CRC-checked, `touch log on|off` (z1/z2 or "no Z"), the scope strip bug of 08I
  fixed (text by own_dsp(), scopeauto=1 starts the strip). 30 suites pass; m_radio 36/38 (the 2 failures were 08K tests).
- 2026-12-09, **DIAG08K** (agent; emulator + live :8099): `out/overnight/DIAG08K.FWM` md5 ecee3766c9de89dff58304a56c3a8411,
  build c145dbe32015. Nunito (OFL) anti-aliased fonts (descenders from the font's metrics, tabular digits), anti-aliased lines /
  arcs / rounded keys (`ui aa on|off`, 3D 23 ms off / 30 ms on in the emulator), back buffer + rectangle copies (no flicker; test
  `noflicker`), scope SPEED / average / peak / smoothing, 14-line 3D coloured by level, wide spans 4..8 at fs (<= code 5 above
  25 MHz), IF-DSP 22A/22B + FPGA OWN15 in the allow-lists. 30 suites + m_radio 42/42 (autostart_fpga after a test settle fix);
  :8099 report 56/0 (`out/live08/demo_08K.txt`, shots 90..92). Not on the radio.
- 2026-12-09 supply current (SM research, no code): no shunt to a CPU ADC on the DC / battery path (SM p94). Measurable only:
  the BQ25703A input current IIN over I2C (10 mOhm shunt R10||R11, 50 mA steps; needs ADCOption 0x3A written = a charger
  write, done by our gated charge manager only), IDCHG on battery (256 mA steps), and Id (INA199, AN1, PA drain, ~0 in RX;
  SM p93/p85). Not implemented: waiting for the owner's decision. Note: the Vd meter shows pw.vin_mv (DC jack), ICOM's Vd is VDL (HV).
- 2026-12-09 radio: DIAG08K (c145dbe32015: settings menu + atomic RADIO.CFG write-back, Nunito AA fonts, AA graphics, back-buffer (no flicker), scope speeds/avg, wide spans) + FPGA OWN15 (3a1d3870, wide scope DDC) + IF-DSP 22B (f133bbca, wide FFT; check.sh 109/0). RADIO.CFG -> OWN15/22B (previous saved as RADIO_21D.CFG). RX 7.074 S9 -73.0 dBm, SINAD 47 dB at -73. Wide scope works on the radio: HP tone +100 kHz lands right at span 1.02 MHz and 6.45 MHz; spurs/peaks at about -0.92 and +2.15 MHz from the dial on the 6.45 MHz span to be checked; shots out/radio2/shots/wide*_08K.png.
- 2026-12-09 sensitivity grid 1 MHz steps, PRE on: out/radio2/sensgrid_preon.txt (complete). PRE off and AM/FM runs postponed (radio needed for UI tests).
- 2026-12-09 FIRST REAL TX (owner allowed: radio -> 50 W 30 dB pad -> Siglent RF IN): diag 08K `tx` module on ICOM's FPGA+DSP (the module refuses SD images), 14.100 MHz, power 5 %, timeout 2 s: carrier exactly 14.100000 MHz, -2.43 dBm at the analyzer (+30 dB pad = +27.6 dBm ~ 0.57 W), Po meter 0.01 W (meter cal off), SWR 1.00, Id 0.28 A, ALC 1023, auto-off on time-out OK. Owner decision 2026-12-09: no ICOM code at all; fix our own FPGA and DSP so that ICOM code is no longer used -> TX only on our FPGA/DSP from now; no more TX on ICOM code. Radio rebooted to our chain.
- 2026-12-09 **ADC configured by OUR FPGA** (OWN16 f6434f05, adcprime=0, no ICOM code): `fpga adcreplay 5 icom CONFIRM` (ICOM's 14-word register list, re-implemented) switches the AD9266 from offset binary to two's complement at once; repeatable after reboot. Pins: **CSB = P2, SCLK = P1, SDIO = N1** (k=5); k=4 (P2/N1/P1) no effect. Next: OWN17 with automatic boot write (P_ADC_SPI_BOOT_K=5), verify S9+23 / SINAD with a generator, then retire ICOM priming. out/radio2/adcprobe_*.txt
- 2026-12-09 **RX without any ICOM code verified** (FPGA OWN17 694b048f with start-up ADC write k=5, IF-DSP 22B, adcprime=0), HP 8642B direct at -50 dBm (corrected): S-meter -50.4..-50.8 dBm on 475 k/1.84/7/14/28/50/144/432 MHz; SINAD 63.0/60.6/67.2/65.6/65.1/57.4/51.3/39.9 dB. Reference OWN15 + ICOM priming on the same HP: 50/144/432 = 44.7/51.9/40.5 dB, S-meter -50.0..-50.2 -> no regression (the VHF/UHF SINAD limit is the HP source; S-meter reads ~0.5 dB lower with our ADC write). RADIO.CFG now = OWN17 + 22B, adcprime=0 (old priming config kept as RADIO_OWN15_PRIME.CFG). Bug seen: USB audio went to digital silence after many retunes (FPGA/ADC fine), cleared by reboot - to investigate. The Siglent TG -> pad -> radio path lost 30-55 dB with a 20 dB/decade slope (faulty part), not used. out/radio2/own17_noicom_rx_hp.txt, own15_ref_rx_hp.txt
- 2026-12-09 EEPROM / restore analysis (docs/EEPROM_PRODUCT_SETTINGS.md): stock 1.40/1.41 never access EEPROM 0x3D470..0x3FB3F (except the owner's TRV7 record 0x3E000..0x3E06F); open705 settings block proposed at 0x3E800..0x3EFFF (two copies, devices 0x51/0x53 0xF400..0xF7FF, header+CRC, page-wise commit), original bytes saved to \OPEN705\EEPORIG.BIN before the first write. Restore: our bootloader's Restore ICOM puts ICOM main back; stock 1.40 then reflashes the sub-CPU by itself at start-up when the sub is not "1.20-E00" (FUN_2006c1f4 -> 2006c2bc -> 2006b78c; emulator run with our sub 2.11 ended byte-identical to ICOM's sub image). So "flash ICOM firmware" restores the whole radio; not tested: power cut during that sub rewrite. PRODUCT_FW_PLAN §6.5 "sub-CPU gap" is superseded by this.
- 2026-12-09, **DIAG08L** (agent; emulator only; built in the main tree after the merge):
  - Image: `out/overnight/DIAG08L.FWM`, md5 05e4e82ca0ccd268b5f8be05705e1b89, build eff09813e1ec, 785512 B. It includes the CW
    agent's code.
  - Contents:
    - supply readout Iin / Vin / Vd;
    - 3D surface and colour-mapped waterfalls;
    - the meter value label, the knob label and the knob popup;
    - the CHOICE editor;
    - allow-lists: IF-DSP 22C/22D and 23A/23B, FPGA OWN17/17T and OWN18/18T (receive only; m_tx still refuses SD images);
    - night rule `bootmute` (default ON: AF 0 + MUTE after power-on, MENU > Audio "Start muted");
    - `fpga dcdc` a7553815, and `ifdsp off` restoring the image's A7 default instead of a7000000;
    - text_rows built in one step.
  - Suite (`test_all.sh diag sub`, log out/test_all_08l): 30 groups PASS, m_radio 47/47.
  - 1 FAIL: m_lftime/fw_eczas_sync. A 2042 frame with 3 repaired symbols gives a third "waits for agreement" line.
    - It fails alone on the main build. It passes on the 08L copy without the CW code, and on the copy with only the CW
      m_ifdsp.c tone_pct change added.
    - So it follows the rest of the CW addition (m_cw_sample in bg_poll / m_cw), not 08L. Handed to the CW agent.
- 2026-12-09 23:10 radio: DIAG08L (eff09813e1ec, md5 05e4e82c; main-tree suite 30 PASS + m_radio 47/47, 1 FAIL m_lftime/fw_eczas_sync traced to CW sampling, fix pending) + FPGA OWN18 (047e888d, DCCLK1 1.152 MHz, DC-DC word 00553815) + IF-DSP 22B, no ICOM code. Boots muted (bootmute=1: AF 0 + MUTE), ADC two's complement at start, noise floor normal. Wide scope (6.45 MHz) shows only the DCCLK2 lines (6.144/9.216 MHz); no 1.152 MHz lines visible (no antenna). New UI on the radio: Nunito fonts, Iin 0.15 A, AF 0 / MUTE labels. RADIO_OWN17.CFG kept on the card. out/radio2/shots/own18_wide.png
- 2026-12-10 ~00:30 radio: DIAG08M shipping image (copy-built, 5d981a9d96df, md5 79c19d9d; suite 32/32 incl. diag-ship) = NO ICOM code (`ver`: "build: radio (no ICOM code...)"), FPGA OWN18 + IF-DSP 24B (rx-only, frame-announce fix + side tone). Boots muted, ADC two's complement, noise floor normal. Retune stress on the radio (72 retunes over 475 k..432 MHz, PRE on/off): audio stays alive (rms 60), 6 words re-sent by the CPU insurance ("frame under the word"), 0 refused - the silence bug is fixed. Previous config kept as \OPEN705\RADIO_OWN18_22B.CFG. Main-tree 08M merge pending M0's drv/ moves.
- 2026-12-10, **DIAG08M** (agent; emulator only; merged into main after M0's drv/ moves):
  - Radio-shipped image `out/overnight/DIAG08M.FWM`, md5 bdcf8f7b38d565481cf28552a73a8400, 785864 B, build 52c02b470cc5. Built with
    `DIAG_SHIP=1 ./build_diag.sh`, without -DICOM_CODE: nothing booted from IC553, ICOM's images refused from the card, own TX chain only.
    RADIO.CFG must name fpga= and dsp= (e.g. OWN18 + 24B).
  - Emulation build `out/overnight/DIAG08M_EMU_NOT_FOR_RADIO.FWM`, md5 585880b396a8fdf6f3e8adbe52842b7a (-DICOM_CODE), never for the radio.
  - Contents:
    - allow-lists: IF-DSP 23C..23H, 24A / 24B;
    - lost-word insurance (put() / mtx_dsp_word() re-send when a frame starts under the word);
    - 7E 00 capability query (16 bits);
    - CW side tone behind `ifdsp stone on` (bit 7);
    - 7E 05 TX attenuation guard (bit 15);
    - own TX chain OWN18T + 23H with the word-00 refresh every 200 ms;
    - `tx mindrive`, `fpga aa`;
    - the CW agent's patches2.
    Details: diag/M_RADIO.md 0.8M.
  - Suite `test_all.sh diag sub fw` (log out/test_all_08m): 33 groups PASS, rc 0, including the new diag-ship suite (emu/diag/test_ship.py)
    which runs on the shipped image.
  - The copy-built image of the same sources before the moves (md5 79c19d9d) runs on the radio with OWN18 + 24B: retune stress gave
    "6 sent again", audio alive (coordinator, 2026-12-10).
- 2026-12-10 radio: main-tree DIAG08M shipping image (52c02b470cc5, md5 bdcf8f7b; main suite diag+sub+fw 33/33) installed; no ICOM code, OWN18 + 24B, boots muted, ADC OK, noise floor normal. M0 complete (6 driver groups in drv/, diag byte-identical, fw skeleton 20261209v01).
- 2026-12-10, **M1.2 driver split / DIAG08N** (agent; emulator only; main tree; plan docs/M1_SPLIT_PLAN.md):
  - New drivers: `drv/dspfpga.c/.h` (t_dsp.c bring-up + the three glue headers, ONE unit as before: mb_dclk_byte, mb_fpga_ram,
    ifdsp_stream / mb_sharc_ram stay static there; diag/m_*_glue.h removed), `drv/bootimg.c/.h` (CRC-32, allow-list look-up
    img_allowed(), the no-ICOM rule img_icom_refused(); diag/m_boot.c keeps console, files, ICOM's list and its own-image lists),
    `drv/ifdsp.c/.h` (word link put + resend insurance, the block the DSP has, status poll, scope frame reader, 7E 00 query,
    PLL-lock wait / watch, alive check; diag/m_ifdsp.c keeps mode/filter/AGC builder, guard mif_allowed, squelch, sub-CPU tune,
    console, tests). diag/t_dsp.c = the 5 tests of group dsp only.
  - Images: ship `out/overnight/DIAG08N.FWM` md5 a0f34cf8ca8fbcfc2758c54ade5350a4 (790404 B), emulation
    `out/overnight/DIAG08N_EMU_NOT_FOR_RADIO.FWM` md5 95bedf59179aca38790a3f5e689e9ac0; source id 22c98a36ba87.
  - Suites `test_all.sh diag sub fw` after each step (logs out/test_all_m12s1, _m12s2, _m12s3): 33/33 PASS each time, incl.
    diag-ship 5/5, m_radio 51/51 (word_resend, stone_23f PASS), m_ifdsp 16/16, m_boot 29/29, dsp 24/24.
  - Disassembly (out/m12_disasm, normalized objdump: addresses -> symbol+offset / string): mb_dclk_byte, mb_fpga_ram, dsp_ifboot
    (both SHARC boot loops inlined), hsk_wait and every function they call: identical to 08M (52c02b470cc5) in BOTH builds after
    every step; m_gap / m_xfer of the IF-DSP word link identical too. Only the load addresses (cache-line offsets) changed.
- 2026-12-10 radio: DIAG08N ship (22c98a36ba87, md5 a0f34cf8) after the M1.2 driver split (drv/dspfpga, drv/bootimg, drv/ifdsp; suites 33/33 each step; timing-loop disassembly identical to 08M). On the radio: no ICOM code, OWN18 + 24B, boots muted, ADC two's complement, 28 retunes -> 168 words, 0 refused, 2 re-sent, audio alive.
- 2026-12-10, **M1.1 / M1.2b / M1.4 product firmware 20261210v01** (agent; emulator only, nothing on :8099 or the radio):
  - M1.1 API rings: fw/api/ring.c (SPSC, power-of-two slots, 2^32 wrap), api.c (app pair + aux pair at 0x20500000, section .rings),
    fw/rtcore/rtcore.c (length / range / version checks, one ACK per command, TX ban refusals, events); M0 shim rt_api.h removed;
    app draws into its back buffer 0x20940000 + LCD_FLIP. API 0.2 (docs/API.md).
  - M1.2b receiver: fw/rtcore/rx.c (port of diag/m_ifdsp.c policy + m_radio control: band list, tuning by FD 15 / FD 14 of the
    open sub firmware only, mode / filter / AGC / NB / NR / PRE / ATT / AF / RF / SQL / MUTE / PBT, calibrated S-meter of
    SMETER_CAL.md, night rule AF 0 + MUTE), rfpath.c (receive parts of diag/rf_path.c), cal.c (calibration block read only),
    images.c + fw/images/ (OWN18 047e888d, 24B a1f782b1 built in, CRC at build (imgcheck) and every RX start, ICOM CRCs refused
    via drv/bootimg); RX starts after confirm(). diag/ unchanged.
  - M1.4 settings store fw/rtcore/eepcfg.c per EEPROM_PRODUCT_SETTINGS 4-5; build switch EEP_WRITE_ENABLE (default 0 = RAM only,
    no EEPROM access, no write path compiled). Emulator-only image OPEN705_20261210v01_EEPW_EMU_NOT_FOR_RADIO.FWM.
  - Images: out/fw/OPEN705_20261210v01.FWM md5 aa5875579dd5d3622856a2399b932fba (source id 9ea043c5c109), EEPW md5
    3ae7bc8c85ca3d18cd8f1d8012b0f1d5. `test_all.sh fw` (log out/test_all_m1): fw-boot 6/6, fw-api 8/8, fw-rx 10/10,
    fw-noicom 5/5, fw-settings 9/9.
  - Note: the live emulator (:8099) cannot configure our FPGA from RAM (its FPGA model counts RSPI4 bytes only): RX there ends
    FAILED / FPGA by design (test fw-rx qemu_board); RX end to end is proven on the Unicorn rig only.
- 2026-12-10, **product 20261210v02** = v01 + USB CDC service console (fw/rtcore/console.c; transport diag/lib/usb0.c by inclusion,
  fw/rtcore/usbcon.c): ver, status, log, screenshot usb|info (m_shot protocol, tools/screenshot705.py), bootmenu (CMD.TXT
  "stay-in-the-menu" + reset = remote way back to the bootloader menu), reboot. `out/fw/OPEN705_20261210v02.FWM` md5
  5c600019288598ad98ee494f8ef65504 (source id c57369897e15, EEP_WRITE_ENABLE=0). `test_all.sh fw` (out/test_all_m1v2): fw-boot 6/6,
  fw-api 8/8, fw-rx 10/10, fw-noicom 5/5, fw-settings 9/9, fw-console 4/4 (bootmenu checked with the real bootloader: stays in its
  menu with CMD.ERR; without the file it hands over).
- 2026-12-10 FIRST PRODUCT FIRMWARE ON THE RADIO: OPEN705 20261210v02 (c57369897e15, md5 5c600019; fw suites 42/42; EEP_WRITE_ENABLE=0) installed via bootloader (DIAG08N ship as \recovery.dat). On the radio: confirm() 0, "RX running", tuned via our sub 2.11, 7.074 USB, AF 0 MUTED, S-meter floor -105 dBm, USB audio noise normal (rms 62), embedded OWN18 + 24B, no ICOM code, no console needed for operation. Remote return verified: product `bootmenu` -> bootloader menu -> fwinstall DIAG08N -> diag runs again (boot attempts 71, 0 unconfirmed). Radio left on DIAG08N (full operator UI) for the owner. Screenshot out/radio2/shots/fw_v02_home.png.
- 2026-12-10 **EEPROM read-only check on the radio (owner allowed reads): the proposed open705 settings blocks are NOT free.** Devices 0x51/0x53 mem 0xF400..0xFBFF (= S and V per EEPROM_PRODUCT_SETTINGS.md) hold data on this radio (text "Los Angeles", "California", records) - likely the D-STAR repeater list or another stock list. EEP writes stay disabled (EEP_WRITE_ENABLE=0); design to be corrected. Dump out/radio2/eeprom_sblock_read.txt.
- 2026-12-10 Owner allowed TX tests into the Siglent via the pad, the CW side-tone bit-21 guard and EEPROM reads. Radio on OWN18T + 23H for the TX test; blocked: the DSP never answers the 7E 00 capability query on the radio ("caps none"), so 7E 05 attenuation / fpga aa / side tone are refused - investigating.
- 2026-12-10 CORRECTION: the first EEPROM dump used a 1-byte register address (console default reglen 1) and did not read the block. Correct re-read (`i2c rd 0 <dev> <reg> 32 2`): mapping checks OK (0x53:FE40 = "SX4075 V4.51-E00", 0x51:EA30 = "IcomCloneFormat3"); memory 0xF000..0xFBFF on 0x51 and 0x53 = 188 of 192 lines 0xFF; the only data is 4 lines at 0x51/0xF000.. starting "TRV7" (owner's TRV7 record, as documented). Blocks S (0xF400..0xF7FF) and V (0xF800..0xFBFF) are blank on this radio -> settings design stands. out/radio2/eeprom_sblock_read2.txt
- 2026-12-10 first own-code TX attempt (OWN18T + 23H, power 0, 14.1 MHz, 1 s): no RF seen on the Siglent (max-hold -58 dBm noise at 14.1 MHz, 30 dB pad + 30 dB input att), Po 0.00 W, ALC 1023, Id 0.28 A. Together with the missing 7E 00 reply this points at the DSP command path / TX sample path on silicon; under investigation. Note: `fpga dbg` while keyed ends TX by design (console line other than tx).
- 2026-12-10, **DIAG08O** (agent; emulator only): fix for "7E 00 caps none" seen on the radio with 08N + OWN18T / 23H.
  - Cause (desk, ifdsp/src/dsp_rx.asm ext_cmd + board.inc f_id / f_req): our DSP answers 7E 00 like an identity request - the
    FE4F word is only QUEUED and goes out as the first word of the reply block of the next poll 80000000; no HSK0 of its own.
    08M / 08N (caps_query, moved unchanged in M1.2) waited 5 ms for HSK0 without polling -> -1 on silicon; the queued word was
    then eaten by the next status poll as an unknown class F. The rig's SHARC model raised HSK0 for any queued reply, which hid
    it. Reproduced in the emulator with a silicon-like model (out/m12_disasm/t_caps_silicon.py): 08M and 08N "none / 0000",
    08O "81e7". Same for 24B (one ext_cmd in dsp_rx.asm for every variant).
  - drv/ifdsp.c: 7E 00 / 7E 04 polled as dl_identity does (18 polls). New console `ifdsp caps [status]` (raw reply words) and
    `ifdsp peek` (3 raw polls + debug words E0000006..11: frame counter, RXON/DEMOD, SPCTL2 = TX SPORT state, LK_STATUS ...).
    `tx peek` for the own-code TX check is a proposal for m_tx.c (out/m12_tx_peek.patch, not applied).
  - Images: ship `out/overnight/DIAG08O.FWM` md5 883cea02dd3550482a15028730271193, emulation
    `out/overnight/DIAG08O_EMU_NOT_FOR_RADIO.FWM` md5 ca8698d8cfdb6f6cebe866a0099b5491, source id ae5bf1bb8011. Suites
    `test_all.sh diag sub fw` (out/test_all_m12s5): 38/38 PASS (fw group now 6 suites). Bit-banged loops: disassembly still identical to 08M.
- 2026-12-10, **M1.5 product 20261210v03: full operator UI in the product firmware** (agent; emulator only, nothing on :8099 or the radio; EEP_WRITE_ENABLE=0):
  - fw/app = diag's UI ported (copy-adapt, diag unchanged): layout screens fw/ui/*.LAY + 4 themes (built in; SD-card layouts need a file API: not yet),
    Nunito AA fonts (build_fw.sh runs tools/fontgen.py), AA graphics, canvas + LCD_FLIP dirty list (no flicker), meters with needle physics, S-meter
    IARU text from the RT-core's calibrated dBm, knob popup, menu groups with range / list / text editors (settings RAM only: SETTINGS_PUT of 35 keys
    when the menu is left), VFO A/B, band stacks, bootmute, scope narrow + wide spans, 2D / 3D, speeds, colour maps, CW keyer menu. TX key = "TX disabled".
  - RT-core: rtcore/panel.c (POWER, sub-CPU panel keys PRESS/HOLD/RELEASE, MAIN/MULTI/AF/PBT knobs, touch; encoders sampled from bg_poll and
    api_sample), scope stream in rx.c (STREAM_OPEN / SCOPE_CFG / STREAM_CLOSE, ring api_scope, 6C resent after 1 s silence), rtcore/cw.c + cw_keyer.c
    (practice, side tone = DSP word 00 bit 21 only with 7E 00 caps bit 7, else beep word 44), power.c Vin / Vd read only from the sub-CPU analog
    report (EV_POWER); Iin NOT given (needs a charger write): shown "Iin --". API 0.3 (docs/API.md 8).
  - Image out/fw/OPEN705_20261210v03.FWM md5 d4a37a87c571f100f925dead82cfda10 (source id 3dd698b06d70); EEPW emulator image md5 9bfd7f560da403a3d4fa90958cbc7955.
  - Tests: new fw-ui (15 pixel goldens emu/fw/golden/, GOLDEN_UPDATE=1 regenerates) and fw-input (keys / knobs / touch / CW); fw-boot 6/6, fw-api 8/8,
    fw-settings 9/9, fw-ui 3/3, fw-input 3/3 on the final image; fw-rx 10/10, fw-noicom 5/5, fw-console 4/4 (see below). Existing suites updated for
    API 0.3 / v03 only (STREAM_OPEN scope OK, CAPS version, 6C words, boundary rule for the multi-file app).
- 2026-12-10 radio: PRODUCT FIRMWARE 20261210v03 (3dd698b06d70, md5 d4a37a87; fw suites 48/48) with the full operator UI (layouts, Nunito, meters, menu/editors, keys/knobs/touch, scope stream, CW practice) installed and left running on the radio. Status: RX RUNNING, tuned, AF 0 MUTED, confirm 0, settings RAM-only (EEP_WRITE_ENABLE=0), Iin "--" (needs the gated charge manager), no TX (ban flag in product). Scope strip draws but showed a flat line without antenna - to verify with a signal. Diag stays available via console `bootmenu` + DIAG08N \recovery.dat. Screenshot out/radio2/shots/fw_v03_home.png.
- 2026-12-10, **DIAG08P** (agent; emulator only; coordinator approved): `tx peek` in diag/m_tx.c (while keyed: 3 raw polls - class 2 =
  the DSP transmits - and the debug words E0000006..11, E000000d = SPCTL2 030189f1 = TX SPORT running), on top of 08O.
  - Rig fixed (emu/dspfpga/__init__.py Sharc, emu/diag/dsprig.py QSharc): an identity / 7E answer is QUEUED and goes out only
    with the next poll 80000000, as the DSP does; test hooks (test_m_radio stone_23f / txatt_23h) queue through sh.queue_id();
    test_m_boot dsp_keep polls for the identity reply. The fixed rig fails 08N's stone_23f ("caps none", the radio symptom).
    ifdsp/CONTRACT.md 7 corrected (no HSK0 of its own; poll for the answer).
  - Images: ship `out/overnight/DIAG08P.FWM` md5 77cbc5e4bea1c343d6d124a3ee5130f3, emulation
    `out/overnight/DIAG08P_EMU_NOT_FOR_RADIO.FWM` md5 e48d03d9fafa9f5fc63d99dad91dfbe0, source id 931f60f5842c.
  - Suites (out/test_all_m12s6, m_boot again in out/test_all_m12s6b): boot 13/13, diag 23/23 (m_boot 29/29 after the test fix,
    m_radio 51/51, ship 5/5), sub 9/9 + image sync PASS. fw: noicom PASS, boot / api / rx / settings / console FAIL on the M1.5
    agent's work in progress (version text 20261210v03, scope word 6c, app/ boundary, app_cfg) - not the rig (no identity / caps
    failure in those logs). Bit-banged loops: disassembly still identical to 08M.
- 2026-12-10 own-chain TX attempt 2 (DIAG08P, OWN18T+23H, min drive, 10 s, Siglent): no RF; caps now read under RADIO (81af), but every tx* console line ends RADIO, and tx on from idle keys the RF side with the IF-DSP not answering (tx peek: no HSK0 at all). Fix requested (m_tx: takeover from RX, boot+verify DSP before keying, refuse if silent). Radio returned to product fw v03. out/radio2/tx_own_peek*.txt
- 2026-12-10, **product 20261210v04** (agent; emulator only) after the owner's report "v03: scope strip empty on the radio". Not reproduced on the rig
  (current dsprig with the silicon-like queued 7E 00 reply): frames arrive and are drawn. v03 already linked the polled-caps drv/ifdsp.c, and nothing
  in the scope path is gated on caps. One silicon-plausible hole fixed: in v03 a 6C word not taken at STREAM_OPEN gave EIO and left the stream
  closed for good; v04 keeps it open and resends within 1 s (rx.c), and the app re-opens when EV_STATE lacks O705_ST_SCOPE for 2 s. Console `status`
  has new `scope:` (open, 6C sent / last word, DSP frames, frames to the ring, xrun, ring use, last frame age, caps) and `panel:` lines.
  out/fw/OPEN705_20261210v04.FWM md5 18cdbf79b6b1d39c9a647e3d98763fec (source id 7967e0c5aa4e, EEP_WRITE_ENABLE=0); fw suites 48/48 (build/m15/ta_v04.log).
- 2026-12-10, **product 20261210v05** (agent; emulator only): the radio with v04 gets scope frames (780 frames, ring drained) but the screen does not change
  (pixel crc as v03). New console `scope dump` (the last frame put in the ring: header, 240 bins in hex, min / median / max / distinct values) and
  `scope ui` (the app's scope state, REF offset, floor, range, records taken / bad, frames drawn, last draw age, waterfall lines, LCD_FLIPs, statistics
  of the app's last frame and last waterfall line) to locate it on the radio; no cause found in the code yet. out/fw/OPEN705_20261210v05.FWM
  md5 329577d81bbdd8daa56cde61cd7d26f4 (source id a3bbc6c1b8da, EEP_WRITE_ENABLE=0); fw-console 4/4 (checks the new commands), fw-ui 3/3, fw-api 8/8.
- 2026-12-10, **product 20261210v06** (agent; emulator only): v05 on the radio showed every scope frame with all 240 bins = 0xFF (header and
  sequence correct), while DIAG08N/08P draw noise with the same 24B. Not found by comparing the code: the scope path (6C 02 00 01, ifd_scope_poll /
  ifd_status_poll, reader, gap timing, compiler flags) is the same as diag's; the frame header arrives intact through the same reads.
  New bisect / compare aids on the console: `dsp words` (the 27-word block the DSP has, sent / refused / resent, polls, raw), `dsp report`
  (drv/ifdsp ifd_report: 3 raw polls, the 12 debug words incl. SPORT4 words read and speaker samples, frame counter - compare with diag `ifdsp
  peek` / `ifdsp words` on the same radio), `panel off|on` (stops key / touch / supply polling), `app pause|run` (stops the application).
  out/fw/OPEN705_20261210v06.FWM md5 cb8fef48b780ddf982405a733942f7cd (source id d97ed8de6d2e, EEP_WRITE_ENABLE=0); fw-console 4/4, fw-ui 3/3,
  fw-input 3/3, fw-api 8/8.
- 2026-12-10 scope regression found on the radio: with IF-DSP 24B (frame-announce fix) BOTH product fw (v05/v06) and diag DIAG08P draw an empty scope; product `scope dump`: header OK, seq increments, all 240 bins 0xFF every frame. RX/audio fine on 24B (USB audio noise normal, SPORT4 counter growing, XI/XQ live). Earlier diag with 21D/22B drew noise. DSP word blocks of product and diag identical. Sent to the IF-DSP agent (fix as 24C/24D + 23I/23J, silicon-like SPI-slave DMA model). out/radio2/fw_v06_bisect.txt, diag08p_compare.txt
- 2026-12-10, **DIAG08Q** (agent; emulator only): fixes after the first own-code TX test on the radio (DIAG08P + OWN18T + 23H into the pad:
  `tx` lines ended RADIO; `tx on` from idle keyed the RF side with a silent IF-DSP - no RF; mindrive had no caps).
  - `tx` / `tx-arm` keep RADIO. m_tx takes the running receiver over (mif_lend, no reload). While it is lent (mif_lent), RADIO
    leaves the receiver alone.
  - `tx on` from idle on the own pair starts it as a receiver exactly as RADIO does (mif_start_with), then takes it over; `tx off`
    switches that receiver off again.
  - Before every own-chain key: 7E 00 asked again, polled (mif_caps_now). No answer or bit 1 clear means refused: no SCTXS, no word 00
    with bit 23.
  - mindrive uses those caps: 7E050020 with bit 15.
  - Tests: m_rxtx own_idle / own_takeover (the pair loaded from the card: forged OWN18T on the pin-level FPGA model + the real 23H, 7E 00
    answered via queue_id; silent-DSP refusal), m_radio tx_keeps_radio; m_rxtx own_chain updated.
  - Images: ship `out/overnight/DIAG08Q.FWM` md5 073539f59127d9b9143077d2cd3c5917 (792528 B), emulation
    `out/overnight/DIAG08Q_EMU_NOT_FOR_RADIO.FWM` md5 45cdc723d59072ca7088ec9c37463858, source id 38007f5b3127.
  - Suite `test_all.sh diag sub fw` (out/test_all_08q): 40/40 groups PASS, rc 0.
- 2026-12-10 own-chain TX attempt 3 (DIAG08Q, OWN18T+23H, min drive + 7E050020): DSP answers caps before key, takeover works; once keyed the DSP stops answering the link (no HSK0 / class 0), no RF (Siglent -72 dBm noise), Po 0.01 W. Suspect SHARC stall on SPORT2 TX write (known silicon behaviour) / SPORT2 clocks from OWN18T in TX. Sent to DSP + FPGA agents. Radio back on product v06, RADIO.CFG = OWN18+24B. out/radio2/tx_own_08q*.txt
- 2026-12-10 own-chain TX attempt 4 (DIAG08Q, OWN18T+23H, carrier, power 0, no DSP attenuation, new 50 dB pad to Siglent RF IN, Siglent att 20 dB): no RF (max-hold -82.5 dBm). Pad was not the cause; DSP-side stall stands. Radio back on product v06.
- 2026-12-10, **product 20261210v07** (agent; emulator only): the owner saw no frequency on the LCD after a reboot while `screenshot` showed
  7.074.000. Found in the code: the main frequency was drawn ONLY while the receiver runs (diag's bind: blank while RX is starting / failed / off),
  so the LCD showed no frequency until RX_START had finished. v07 always shows it (dimmed while RX is not running or HELD). Not found: any path where
  the front buffer differs from the shown plane (D-cache is off, the front buffer is plane 2's base, every flip goes through the dirty list).
  Console: `screenshot front|back|plane N` (front buffer / application back buffer / a VDC5 plane by its registers), `screenshot info` lists all
  four planes. The UI's long draws now feed the watchdog through api_sample; the main-loop log line comes before main_loop_running (rig timing).
  Scope 0xFF: a DSP bug (dsp report shows SPORT4 growing), handled separately. out/fw/OPEN705_20261210v07.FWM md5 e8ab3ce439b6cbdc0bb3902274f96ba3
  (source id b8fa76ee9247, EEP_WRITE_ENABLE=0); all 8 fw suites green (48/48, build/m15/ta_v07.log).
- 2026-12-10, **DIAG08R** (agent; emulator only): allow-list IF-DSP 24C 9603f532 / 24D c56bcd3c / 23I fed1971c / 23J adb9af12 (104568 B);
  TX pair OWN18T + 23J (23J: keyed core stall fixed); E0000012 (TXERR << 24 | dropped) in `tx peek` and asked every 200 ms while keyed on the
  own chain - TXERR = transmit OFF ("IF-DSP TXERR: TX SPORT stalled 10 ms"), SCTXS low. drv/ifdsp.c: ifd_dbg_raw() (ifd_dbg_word uses it,
  same behaviour). Test m_rxtx own_txerr; own_* tests on the 23J pair.
  - Images: ship `out/overnight/DIAG08R.FWM` md5 71a9ff1d3e4f1c0569f71b428ea2364f (793032 B), emulation
    `out/overnight/DIAG08R_EMU_NOT_FOR_RADIO.FWM` md5 d6e77143dcc3c517c9719de1a0946ed5, source id ff4017a69a35 (main = copy, byte-identical).
  - Suites in main (out/test_all_08r): diag 22/22, sub 9/9, fw 8 of 9 groups PASS; fw-api hangs in t_fuzz on product fw v08 (3bfff0e059d8,
    rebuilt by the fw agent at 12:07; fw-api was 8/8 on v06 in the 08Q run) - for the fw agent.
- 2026-12-10, **product 20261210v08** (agent; emulator only): POWER held 2 s / console `poweroff` / POWER_OFF = orderly power-off into deep
  standby (diag's end state, new suite fw-power 3/3); IF-DSP 24D (c56bcd3c, 104568 B) built in instead of 24B; RX health watchdog (scope frames
  stopped 2 s, reply flood, 6C refused 3x -> receiver restarted from the built-in images, state kept, "RX restarted" on screen); wide spans only
  with the setting widespan=1 (MENU > Scope > Wide spans); frequencies shown at 10 Hz resolution (7.074.00), digit-tap steps from 10 Hz; choice
  lists mark the current value by the theme colour `cur` + a bold Nunito (wght 800, fw/ui/fontgen_fw.py -> build/fonts_fw; diag's font header
  unchanged) instead of "* now"; console `touch`, `cw [on|off]`, `rx restart`. Touch mapping on the radio (taps landing too high): NOT
  reproduced; same probes/panel/touch.c, calibration and hit test as diag - `touch` prints raw / mapped / hit to compare with diag.
  out/fw/OPEN705_20261210v08.FWM md5 6710902c904eca5056d206dbc2ef3f3c (source id 3bfff0e059d8, EEP_WRITE_ENABLE=0); fw suites 9 groups green
  (fw-api 8/8 incl. fuzz after excluding POWER_OFF from the fuzz mix, fw-rx 10/10, fw-boot, fw-settings, fw-noicom, fw-console, fw-ui (goldens
  regenerated), fw-input, fw-power).
- 2026-12-10 radio: product fw 20261210v08 (3bfff0e059d8, md5 6710902c; fw suites 9/9 incl. fw-power, fw-api fuzz clean) with IF-DSP 24D (c56bcd3c): SCOPE WORKS on the radio - TG tone at +1.97 kHz (-70 dBm) shows as a clean peak, noise floor visible, bins min 32 median 56 max 177 (no more 0xFF); S-meter S9+2 (-71 dBm), 10 Hz frequency display, power-off via POWER 2 s / console poweroff. out/radio2/shots/fw_v08_tg.png
- 2026-12-10, **product 20261210v09** (agent; emulator only): 3D scope rewritten as a dense surface (64 history lines by default, 32..96,
  perspective spacing 0.95^k, colour by level from the map's blue part up, front-to-back per-column horizon: each pixel written once; the 2D
  waterfall continues under the 3D panel; <= 10 frames a second; menu: 3D rows / depth / height); rig frame time 31.8 ms (one application pass
  with a 3D frame, SCOPE screen, 64 rows); new golden scope_3d_multi (synthetic busy band). S-meter below the floor: needle / bar at the floor
  position, dimmed, text "<=S4" / "<=-105 dBm" (glyph U+2264 at code 0x7F in fw/ui/fontgen_fw.py). The status bar's RX field is gone (UTC field
  widened); the sub-CPU's RX LED (command byte 02 bit 0, FC 02 01 FE / FC 02 00 FE, never the TX bit) is lit while receiving - the rig's
  sub-CPU policy (emu/uimodel/board.py) now accepts exactly those two values. out/fw/OPEN705_20261210v09.FWM md5 a5c71ed6070ed675fe312d0ac9b20d09
  (source id d68156d3c60f, EEP_WRITE_ENABLE=0); all 9 fw groups green (fw-ui 4/4, goldens regenerated).
- 2026-12-10 radio: product fw 20261210v09 (d68156d3c60f, md5 a5c71ed6; fw 9/9): dense 3D (64 rows, 2D waterfall below), S-meter floor shown dimmed '≤S4' with the bar at the floor, RX field removed (RX LED via sub-CPU FC 02 01), noise visible in the waterfall. out/radio2/shots/fw_v09_home.png
- 2026-12-13, **product 20261213v10** (agent; emulator only): audio jumps while tuning fixed in fw/rtcore/rx.c set_freq: a retune in the same RF
  row and the same first LO (below 25 MHz always; from 25 MHz up inside the same 1 MHz LO step) where no block word but word 13 changes is NCO-only:
  word 13 + the FPGA tuning word through the sub-CPU, NO word-01 hold, no block resend, no lock wait (counters rx_tune_nco / rx_tune_full);
  everything else keeps the stock retune with the hold. New fw-rx test dial_nco (200 steps 7.000..7.200: only word 13; 50.990 -> 50.999
  NCO-only; 50.999 -> 51.001 with the hold). diag/m_ifdsp.c still holds on every retune (not changed: diag stays as it is).
  out/fw/OPEN705_20261213v10.FWM md5 c40571fe2463f6c0a6f0fab7d6455e27 (source id 1f734f05154f, EEP_WRITE_ENABLE=0, TX_BUILD unset); all 9 fw
  groups green (fw-rx 11/11).
- 2026-12-13 radio: product fw 20261213v10 (1f734f05154f, md5 c40571fe; fw 9/9 incl. new fw-rx dial_nco): tuning glitch fix - steps within the same RF row and LO send only word 13 + FPGA tuning word (no DSP hold, no AGC reset); full retune with hold only on band/row/LO change. Installed and receiving; awaiting owner's dial test.
- 2026-12-13 own-chain TX attempt 5 (DIAG08S d33b987a694d, OWN18T+23J, carrier, min drive): key words delivered; DSP TXERR after 10 ms (E0000012 01000001: TX SPORT2 A stalled, 1 word dropped), m_tx went OFF cleanly. No RF. SPORT2 A not shifting on silicon -> DSP routing/enable vs FPGA clocks under investigation (23K debug image requested). Radio back on product v10. out/radio2/tx_own_08s.txt
- 2026-12-13 owner confirmed on the radio: tuning with v10 is OK (no audio jumps).
- 2026-12-13, **product 20261213v11 = M2 step 1: transmit (carrier / TUNE) in the product firmware** (agent; emulator only, nothing on :8099 or
  the radio; TX_BUILD=1, EEP_WRITE_ENABLE=0). New fw/rtcore/tx.c (OFF / ARMED / ON, stock adjust-mode carrier words of DIAG08S, DIAG08S rules:
  scope off during TX and reopened, reply blocks drained, every key word checked, refresh 00800912 / 200 ms, no word 00 without bit 23 while
  keyed), tick.c (OSTM0 1 kHz IRQ, GIC 134 the only interrupt; ms clock from OSTM1), tx_tab.c (stock band table data), rfpath.c rfp_lend /
  rfp_resume; rx.c NOT changed (the transmitter swaps the IF-DSP word guard, keeps the receiver's block and restores it). Interlocks in the IRQ
  (main loop stalled): time-out, PTT lease, sub-CPU silent, THML / level 3, PA supply, IF-DSP TXERR / silent, PLL unlock >= 25 MHz, SWR, Id.
  Embedded pair OWN18T 618af177 + 23J adb9af12 (receives as OWN18 + 24D in the rig). API 0.4 (docs/API.md 9): TX_ARM (mode TUNE only so far),
  PTT, TX_HEARTBEAT, TX_ABORT, EV_TX_STATE, TX meters in EV_METER, reasons DSP / STATE / ABORT, keys txenable (RAM only, off at power-on) /
  txtimeout. NOT yet: app UI (TX key, MENU TX enable, meters, LED), mic PTT, CW keying, SSB / AM / FM. out/fw/OPEN705_20261213v11.FWM
  md5 d5ba3f05678562e6a7c094ebc87d21ba (source id e36642e61f02); fw suites 63/63 incl. new fw-tx 10/10 (emu/fw/test_fw_tx.py, rig emu/fw/gicfw.py).
- 2026-12-13, **DIAG08S** (agent; emulator only): the key holds on the own chain (radio, 08R: no RF, peek "word 00 sent last 00400902").
  - Likely cause: RADIO's panorama frames blocked mtx_dsp_word (16-word drain, then BUSY), so the key words could be dropped unseen and
    the refresh re-sent the take-over's 00400902.
  - Fixes:
    - panorama off (6C000000) before the take-over;
    - whole-block drain;
    - the key words checked (not taken = OFF with the reason);
    - the refresh sends the wanted key word;
    - a word 00 without bit 23 is blocked while keyed (except stop's un-key);
    - a word-00 log in `tx peek`, and the key word re-sent after sampling.
  - Test m_rxtx own_busy_link.
  - Images: ship `out/overnight/DIAG08S.FWM` md5 9ae1edfb792a0938d9eaaced66eb2d66, emulation md5 f6f76991532cb90ec24b66260fcf8258,
    source id d33b987a694d.
  - Copy: diag+sub 32/32. Main run: diag 21/22 - m_lftime fw_dcf77_agc_variants USB-host time-out under the parallel fw load; it passed
    in the copy on the same image. The fw groups fail on fw v10 against tests that expect v11 (fw agent mid-update).
- 2026-12-13, **DIAG08T** (agent; emulator only):
  - IF-DSP 23K 2d8a136f / 23L 2aed5de7 (105144 B) allow-listed; TX pair OWN18T + 23K (23J refused); TXERR -> OFF kept.
  - `tx peek` prints 23K's key-time words E0000013..1B while keyed, with the key word re-sent between them and after.
  - Images: ship `out/overnight/DIAG08T.FWM` md5 eb206c2e18547a4cd46773407c70be25 (794544 B), emulation
    `out/overnight/DIAG08T_EMU_NOT_FOR_RADIO.FWM` md5 492ca82c62169236cafc0cfb10d92fad, source id a9b6ec224005 (main = copy).
  - Copy: diag+sub 32/32, own_* 5/5.
- 2026-12-13, **product 20261213v12 = M2 step 2: modes, CW keying, mic PTT, the application's transmit UI** (agent; emulator only, nothing on
  :8099 or the radio; TX_BUILD=1, EEP_WRITE_ENABLE=0). v11's tree already had v10's rx.c NCO-only retune (rx_tune_nco in build/fw_m2/fw.sym).
  IF-DSP **23K** (2d8a136f, 105144 B, md5 65b99ba7...) replaces 23J in fw/images, MANIFEST, the TX_BUILD=1 allow-list (images.c) and tx.c's
  pair check (TXERR semantics unchanged). API **0.5** (docs/API.md 10): TX_ARM modes USB / LSB / CW / CW-R / AM / FM (= the receiver's mode;
  RTTY / WFM / DV ERANGE) with the stock word sequence of diag/M_TXMOD.md / m_txmod.c `auto` (state 2 = 00800000 | (rx word 00 & 79E1) |
  02 / 06, word 58 = 58000080 voice after state 2, state 3 = | 410; word 22 = 22 cc cc 13; word 01 AF gate closed; MICBS = DM ch 4 255 in
  voice; un-key: CW key up, state 2, rx word 00, block back). CW: KEY jack + keyer sampled in the 1 kHz IRQ (cw.c cw_irq), edges queued,
  key words 00A10516 / 00800516 from the main loop / api_sample (tx_cw_pump); semi break-in = TX_ARM CW rsv[0] x 10 ms, armed lease 1 s
  renewed by TX_HEARTBEAT while ARMED; first element after the key-up (~180 ms in the emulator), spacing kept. Mic PTT: MICPTT P5_5 HIGH =
  pressed (verified SM p81: Q251 2SA1832 collector -> MICPTT, R264 47k to ground; the 0.4 header comment "low = pressed" was wrong), sampled
  in the IRQ, 20 ms debounce, ignored after power-on until seen released, EV_KEY MICPTT; PTT rsv = source (1 mic: RT-core un-keys when it is
  released). App: status-bar TX key (tap = TX in the receiver's mode, hold = TUNE, red while ON, dim when not enabled) on MAIN / ANALOG / DUAL
  / SCOPE; MENU > Receiver: TX enable (RAM only, off at power-on), RF power (txpower, default 10 %), TX time-out, Transmit state; MENU > CW
  keyer: Break-in (cwbkin, default off); lease PTT 500 ms + TX_HEARTBEAT / 150 ms; meter widget on Po while ON with Po / SWR / ALC / Id from
  EV_METER; "TX disabled: <reason>" / "TX off: <reason>"; VOX / dTX keys "not available yet". TX LED: unchanged step-1 frames (FC 02 06 FE
  in mode 0 = red, FC 02 01 FE after = green), now checked by fw-tx/app.
  Test rig fixes: fw-tx stall() never stalled the main loop (unicorn kept the translated app_poll: now ctl_remove_cache) - with a real stall
  the heartbeat / SWR / Id / unlock interlocks pass from the IRQ; the time-out cut runs without the stall (a stalled loop trips the
  sub-CPU-silent interlock first, 350 ms, which is right); test_fw_ui golden message TypeError fixed. Goldens regenerated (only the new TX
  label differs, checked on main_diff.png). Known limit: a CW key word leaves with the main loop's latency (+-10 ms per element at 20 wpm in
  the emulator, mean exact). Still no RF on silicon until 23K is tried on the radio.
  out/fw/OPEN705_20261213v12.FWM md5 9574659941bd0b3810c81b33fa0c935e (source id 02ba3510a317, built in build/fw; EEPW emulator image md5
  12673e5ee02ca3ae57f041bf3644049d); fw suites 68/68 on the release image: boot 6, api 8, rx 11, noicom 5, settings 9, console 4, ui 4, input 3,
  power 3, tx 15 (new: modes, cw_keying, breakin, mic, app).
- 2026-12-13 S-meter low end: IF-DSP PAVG (E0000010) at 7.074 MHz, HP via 50 dB pad: 10log10(PAVG) = 0.97*dBm - 3.7, linear +-0.7 dB from -115 to -80 dBm, floor about -121 dBm -> meter can read down to ~S1 (was <=S4). Other bands did not tune in that diag 'ifdsp on' sweep (no data). Implementation with a self-calibrating offset against the raw detector handed to the fw agent (v13). out/radio2/pavg_cal.txt
- 2026-12-13, **product 20261213v13: S-meter below the raw floor from PAVG** (agent; emulator only; TX_BUILD=1 (OWN18T + 23K), EEP_WRITE_ENABLE=0).
  rx.c polls our program's PAVG (E0000010, float) at the meter rate through ifd_dbg_raw (drained first, never while TX holds the DSP,
  answers with a non-float top nibble skipped), 10 log10 in integer (rx_pavg_db100: the radio words of pavg_cal.txt within 0.02 dB);
  level = P / 0.97 + offset, offset per band row x PRE / ATT from 3.7 / 0.97 dB, self-calibrated (1/16 a reading) where raw >= 40 and
  <= -80 dBm with both readings steady; below raw 30 EV_METER carries that level with s_raw flag O705_SM_EXT, at the PAVG floor + 3 dB
  O705_SM_LE ("<="). API 0.6 (docs/API.md 11). App: S text / dBm / needle from it. Emulator (PAVG model = the radio fit, floor -121 dBm):
  dummy load "<=" -117.9 dBm = S2 on the text / needle 13..30 (was "<=S4"), a -114 dBm station -113.2 (model -113.21, S2), PAVG 5 dB
  off -> self-calibrated to 0.2 dB. Not yet on the radio: only the 7 MHz fit is measured; other rows / PRE / ATT start from it and learn.
  Test: fw-rx/smeter_pavg (new), fw-tx/carrier checks no E0000010 while keyed.
- 2026-12-13 **FIRST RF FROM OUR OWN CODE**: DIAG08T (a9b6ec224005) + FPGA OWN18T + IF-DSP 23K, carrier (adjust-mode RTTY mark) on 14.100000 MHz into 50 dB pad + Siglent: SPORT2 A shifts (90 words in the first ms, 32492 since key, TXERR 0), carrier exactly 14.100000 MHz. Levels at the antenna (Siglent + 50 dB nominal): min drive (-32 dB) -0.3 dBm; power 0 % +20.3 dBm (0.1 W), 10 % +29.3 (0.85 W), 25 % +33.4 (2.2 W), 50 % +35.3 (3.4 W), 100 % +38.1 dBm (6.5 W, pad accuracy unverified). Harmonics 2f..6f below the analyzer noise (-69 dBm at 30 kHz RBW) = better than -55 dBc. No ICOM code involved. out/radio2/tx_own_08t.txt, tx_own_power.txt
- 2026-12-13 radio: product fw 20261213v12 (02ba3510a317, md5 95746599; TX_BUILD=1, fw 68/68) installed: RX RUNNING on the TX pair OWN18T + 23K, tuned, audio noise normal. TX in the UI (MENU TX enable + TX key / mic PTT / CW) awaiting the first radio test; console tx commands coming in v13.
- 2026-12-13, product 20261213v13 (continued): + service console `tx enable on|off | power N | tune <s> | mode usb|lsb|cw|am|fm | key <s> | off | status`
  (docs/API.md 11.1): one more API client inside the RT-core (TX_ARM / PTT 500 ms / TX_HEARTBEAT 150 ms through tx_command, max 10 s,
  then PTT off; TX enable and every interlock apply; stalled loop -> lease drop in the IRQ); test fw-tx/console.
  + the panel encoders sampled in the 1 kHz IRQ too (panel.c input_irq; fw-input dial_knobs lost DIAL-B counts in passes > 10 ms);
  fw-tx stall() now patches app_poll at its entry (a code hook; the old patch could land inside a running app_poll and fault).
  out/fw/OPEN705_20261213v13.FWM md5 9cb17d78004a3f13810dd1c791f8ec7f (source id ffa9e11687df, build/fw, TX_BUILD=1 OWN18T + 23K,
  EEP_WRITE_ENABLE=0; EEPW emulator image md5 2c40c94f49ad761e9c79c8c73c8cf2e5).
  v13 fw suites 70/70 on the release image (boot 6, api 8, rx 12, noicom 5, settings 9, console 4, ui 4, input 3, power 3, tx 16).
- 2026-12-13 radio: product v13 (ffa9e11687df, md5 9cb17d78) installed; RX + PAVG S-meter running (PAVG floor -121 dB). First product TX (console tx tune 3, 7.074 MHz, power 0 %): keyed, then dropped after ~125 ms 'sub-CPU silent - sub-CPU closed the gate (status e3)', no RF. Diag 08T on the same hw transmits fine -> product tx.c/sub-CPU exchange differs; fix agent working (v14). TX enable set back off. out/radio2/tx_v13_fail.txt
- 2026-12-13 radio: product **v14** (b95d33b0395c, md5 39ed9c32) TRANSMITS: root cause of v13 drop = panel key poll FC 0B 0C FE cleared the sub's TX bit (sub reason 5). Console TUNE 7.074 MHz into 50 dB pad + Siglent: 0 % +20 dBm (0.1 W), 10 % +28.9 dBm, 50 % +35.8, 100 % +38.9 dBm (~7.8 W, pad uncal.), exact frequency, full 2-3 s holds, clean un-key; CW key 10 % = same as TUNE; USB key without mic audio = no carrier (correct). TX enable set back off. out/radio2/tx_v14.txt
- 2026-12-13 radio v14 SSB mic test (owner, mic PTT, USB 7.045 MHz, 10 %): keyed 5-8 s but no RF, Po 0, ALC 89; CW on same freq OK (-21 dBm). Probable cause: fw never sends IF-DSP 7E 02 00 xx (mic gain byte0 = 0) / codec mic path. Also PTT double key (keyed, un-keyed after 55 ms, keyed again). Fix agent -> v15. TX enable off.
- 2026-12-13, **product 20261213v15** (d3bc25f73edc, md5 2cae55e5, TX_BUILD=1, EEP_WRITE_ENABLE=0; emulator only, fw 74/74): voice TX: 7E 02 00 00 explicit at key-up, word 58 byte 0 from new MENU > Receiver > Mic gain (micgain / RT-core txmicgain, default 50 % = 0x80 = v14's value); microphone monitor from the IF-DSP class-0 flags (bit 5 voice detector, bit 15 RF ramp) + class-2 COMP in `tx status` and one log line per voice TX; console `tx micgain N`. NOTE: v14 already sent the stock words 00800102 / 58000080 / 00800512 and the DSP's source mm defaults to 0 (tx.inc tx_init zeroes TXMM) - the "mic gain 0" theory does not hold in code; no-RF root cause still open (mic path codec IC251 -> SPORT3 B never verified on the radio): check the monitor. Mic PTT: release debounce 50 ms, 150 ms blanking after key-up / un-key switching, minimum key time 250 ms (tests fw-tx/micgain, fw-tx/mic_bounce; both fail on a v14-equivalent build).
- 2026-12-13 radio v15 (d3bc25f73edc, md5 2cae55e5): mic PTT now clean (no double key). SSB still no RF at mic gain 50 % and 100 %: mic monitor 'DSP voice det. never ON, RF ramp seen, COMP 0' -> mic audio does not reach the IF-DSP (codec IC251 / SPORT3 B path, never proven on silicon). IF-DSP agent asked for debug image 23M (mic peak, SPORT3 B count, SRU/codec readbacks, internal 1 kHz test tone source). TX enable off.
- 2026-12-13, **release packages 20261213v14** (agent; live emulator :8099 + offline suite; nothing on the radio): one file per install path,
  each with the complete software (bootloader 0.2 70f2a8882957, product fw 20261213v14 b95d33b0395c, open sub-CPU 2.11, GPL-3 notice).
  New `inst/` (the open705 installer: a firmware-main package that checks a bundle, writes sub-CPU / bootloader / firmware-main where
  they differ, keeps a safety copy as \recovery.dat, retires it, restarts), `tools/mkrelease.py`, `tools/build_release.sh`,
  `emu/test_release.py` (`./test_all.sh rel-check` 11/11), docs/RELEASE_PACKAGES.md, docs/INSTALL.md rewritten.
  - `out/release/20261213v14/OPEN705_20261213v14.dat` (package A, ICOM SD updater) md5 8a51912c5c11596ed22b12dca95a5ff6;
    `OPEN705_20261213v14_UPD.dat` = `sdcard/recovery.dat` (package B, our bootloader) md5 b5492e98e167a7ac109d93c1c3e64608; installer id 9e2fd77b942c.
  - :8099: package B on the owner-mirror PASS (only firmware-main written); corrupt part / wrong model refused before any write; bootloader
    update path PASS; interrupted step 3 and the state of an interrupted step 6 heal by themselves; Restore ICOM with 705E141.dat = ICOM end
    state and ICOM 1.41 re-flashed its own sub-CPU application (restore rule, first time on :8099); **package A through ICOM 1.41's real
    SD updater PASS** (33 blocks as modelled, then our installer flashed the sub-CPU from ICOM 1.20 to 2.11 and v14 runs); a corrupted
    package A gives ICOM's "Illegal Data." with nothing written. Left on :8099: bootloader 70f2a8882957 + v14 + sub 2.11. Evidence out/release_test/.
  - Scan for ICOM data in every part: installer 0; fw 784 B (tx_band / hamb RE tables); sub 224 B (lo_tab RE table); bootloader start code
    288 B = ICOM loader instruction sequences kept instruction-exact in boot/cpu.S (open item for the owner).
- 2026-12-13 owner decisions: bootloader start code to be rewritten without the 56-byte ICOM pwrk_poll loop (bootloader 0.3 agent working); ICOM's sub-CPU boot block allowed TEMPORARILY only - target is our own sub-CPU bootloader (to do, after audio TX).

## Bootloader 0.3 (2026-12-13, build 2236e436080f) - EMULATOR + :8099 ONLY, not on the radio

No ICOM code: own set/way loop, own POWER-key poll, inline CP15, table-driven register sequences (`boot/`);
`tools/icom_scan.py` = CLEAN at 16 bytes (0.2: 9 findings, all in the start code). XIP-after-write fix
(`svc/flash.c fl_xip_refresh`) + `flash xipcheck YES-SCRATCH` + probe `xipcheck` for 0.2. The stale-read-cache model
(`emu/test_xipcache.py`) reproduces the 2026-12-07 radio failure with 0.2 exactly; 0.3 passes. On :8099 the experiment
says NOT REPRODUCED (QEMU has no read cache), as expected. Details: docs/BOOTLOADER.md "Bootloader 0.3".
:8099 left as the owner-mirror (bootloader 0.2 70f2a8882957, fw 20261213v15, sub 2.11); backup out/bl03_live/backup_pre/.
- 2026-12-13, **DIAG08U** (agent; emulator only):
  - IF-DSP 23M c52ccd63 / 23N 85190440 (105780 B) allow-listed. TX pairs: OWN18T + 23M, and OWN18T + 23K (kept).
  - Voice modes on the own chain: 7E 02 00 00 before the key, as the product; USB = 00800102 / 58000080 / 00800512, MICBS 255.
  - `tx tone on|off` (7E 02 03 00 / 7E 02 00 00) while keyed in a voice mode; the tone is off at the un-key.
  - `tx peek` adds 23M's E000001C..22 (|IN_MIC| maxima as decimals) and the codec log E0000023..49 decoded.
  - Test m_rxtx own_voice; the own_* tests run on the 23M pair.
  - Images: ship `out/overnight/DIAG08U.FWM` md5 4d02cd76d5b87950223f23a68a1f4bd7 (797836 B), emulation
    `out/overnight/DIAG08U_EMU_NOT_FOR_RADIO.FWM` md5 1c5a7a3bd7efdae41d7d1c79865409d3, source id f6b79c34fa95 (main = copy).
  - Copy: diag+sub 32/32. 08T main confirmation run: diag+sub 32/32.
- 2026-12-13 radio DIAG08U (852dec71c18a) + OWN18T + IF-DSP 23M: **SSB modulator + TX chain proven**: internal 1 kHz test tone (7E 02 03 00) in USB 7.074 MHz power 0 -> RF at 7.074973 MHz -30.8 dBm on Siglent (+19 dBm at antenna), carrier -96 dBm and LSB image -97 dBm (>65 dB suppression). **Mic path dead at SPORT3 B**: only 2 RXSP3B words since power-up, SPCTL3 = E54189F1 (bit 26 error set), IN_MIC 0; SRU routing and codec writes as stock. Sent to IF-DSP agent (23O). out/radio2/tx_23m.txt
- 2026-12-13, **product 20261213v16** (da95c46315ff, md5 7b88d8d4, TX_BUILD=1, EEP_WRITE_ENABLE=0; emulator only, fw 75/75): IF-DSP **23O** (dab908f7, 106068 B; SPORT3 A drained when the wide scope is idle = the mic on SPORT3 B no longer stalls: root cause of v14's no-SSB, found on the radio by the coordinator) replaces 23K in fw/images, MANIFEST, images.c allow-list, tx.c DSP_T_CRC, tests. Console `tx tone on|off` (7E 02 03 00 = the DSP's 1 kHz test tone, only keyed in a voice mode, 7E 02 00 00 at the un-key); mic monitor also shows 23O debug words E000001C (mic peak since the key) / E000001E (SPORT3 B words). Test fw-tx/tone.
- 2026-12-13 night, radio DIAG08U + OWN18T + 23M, carrier, power 25 %, Siglent via 50 dB pad (out/radio2/tx_bands_08u.txt):
  160 m .. 70 cm: f1 -16.5..-17.3 dBm on Siglent = ~+33 dBm (~2 W) at the antenna on every band; 2f/3f at the analyzer floor (-64..-67 dBm @30 kHz RBW) = better than -47..-50 dBc (floor-limited).
  **630 m (475 kHz): f1 only -33.6 dBm (+16 dBm, ~40 mW) and 2f at 949 kHz -45.8 dBm = only 12 dBc -> NOT fit for an antenna** (no proper LPF/PA match below 1.8 MHz?). Owner decision needed.
  **4 m (70.2 MHz): -29.2 dBm = ~0.13 W**, 12 dB below the other bands (band table / LPF for 4 m to check).
  VHF/UHF peak bins 144.2995 / 432.1981 MHz: possibly -3..-4 ppm reference offset (bin 266 Hz) -> recheck with a narrow span.
- 2026-12-13 night radio: product **v16** (da95c46315ff, md5 7b88d8d4, IF-DSP 23O embedded) installed. **Mic path now alive**: SPORT3 B words 3,849,570 (was 2), mic peak since key 0.999 (full scale?! with nobody at the mic: possible bias/MICBS transient or clipping - check with owner whistle), USB key 6 s at 10 % with no one speaking gave a weak SSB product at +253 Hz -61.6 dBm (Siglent), carrier -94.7, LSB -97.3. Console 'tx tone on' was refused because 'tx key 6' blocks the console until the key ends (needs a non-blocking key or tone option). TX enable off.
- 2026-12-13, **DIAG08V** (agent; emulator only):
  - IF-DSP 23O dab908f7 / 23P f76ec319 (106068 B) allow-listed. TX pairs: OWN18T + 23O first; 23M and 23K kept.
  - `tx peek`: codec log result raw (bit 8 wait ran out, bit 4 done, bit 5 error); new words E000004B/4C/4D (SPORT3 A drained, SPCTL3 at
    1 ms, SPCTL3 31..26 ORed).
  - Images: ship `out/overnight/DIAG08V.FWM` md5 eb521a115e62e56065c1496d44fed41d (798124 B), emulation
    `out/overnight/DIAG08V_EMU_NOT_FOR_RADIO.FWM` md5 bf385097338f0b3978e073ff383e1019, source id 30d6ab413bdd (main = copy).
  - Copy diag+sub: 31/32, own_* 6/6. m_power regress hit the USB-host time-out of the current emu/ (passes alone; same family as the
    m_lftime case, with the bootloader agent).
- 2026-12-13 night radio DIAG08V (30d6ab413bdd) + OWN18T + 23O, 7.074 MHz, power 10 %, Siglent via 50 dB (out/radio2/tx_modes_08v*):
  **All voice modulators proven with the IF-DSP internal 1 kHz tone**: USB +1 kHz -21.1 dBm, LSB -1.04 kHz -21.3 dBm; AM carrier -27.0, sidebands -25 dBc (m~0.11), 2nd -54 dBc; FM carrier -27.1, J1 -10.5/-11.6 dBc, J2 -14/-16, J3 -34/-44 (max-hold 6 s).
  SPORT3 B (mic) now streams (~96k words/s), A drained. **Mic samples wrong**: IN_MIC peak since power-up = 0.999999 with nobody at the mic; USB mic TX gives only -60 dBm at +200 Hz, AM mic no sidebands -> sample format/slot/DC problem. Sent to the IF-DSP agent (23Q: raw word dump, mean/RMS, AK4951 DIF vs SPORT3 format).
- 2026-12-13 night, **product 20261213v17** (34b4da2a27ab, md5 65206e46cdb6965e23964ba31a33b070, 810412 B, TX_BUILD=1 OWN18T + 23O, EEP_WRITE_ENABLE=0; EEPW emulator image md5 502fe597; emulator only, fw 78/78: boot 6, api 8, rx 12, noicom 5, settings 9, console 4, ui 4, input 3, power 3, tx 24, logs out/test_all_v17):
  console `tx key <s> [tone]` (7E 02 03 00 as the source from the key-up, 7E 02 00 00 at the un-key; the fw console never blocked during `tx key` - the radio's block was the host client waiting); mic monitor split: E000001C read at key + 300 ms ("mic peak 0-300 ms") and at every refresh after ("NEW MAX after 300 ms" / "no new max"), voice-detector polls after 300 ms; 23O has no RMS word. Stock order checked: MICBS with the key (no earlier), no stock mic mute / ramp after the key (only the DSP's 5 ms soft start) - nothing changed there. 630 m: no LPF for it in the radio (L1 = "1.9M (0.03~2 MHz)", SM p.95) -> power capped at 25 % below 1 MHz, MENU > Receiver > "630 m TX" warning, app message at the key-up. 4 m band-table row = stock trace, unchanged (deficit = roll-off at the L7 / 75 MHz LPF edge + probably uncalibrated 70 MHz cal group). docs/TX_OWN.md 5 / 6. Tests fw-tx/tone_key, mic_split, 630m_cap.
- 2026-12-13 night radio: product **v17** (34b4da2a27ab, md5 65206e46) installed: 'tx key 6 tone' USB power 0 -> tone 7.074973 MHz -30.6 dBm (Siglent), carrier -97, LSB -96.4 (>65 dB) = product SSB modulator proven. Mic (nobody speaking, 10 %): peak 0.999 already in the first 300 ms, no new max later, voice detector 0 of 29 polls -> constant full-scale/DC sample, not hum (waits for IF-DSP 23Q format fix). TX enable off.
- 2026-12-13 night radio (coordinator): v17 installed; `tx key 6 tone` = clean USB (+1 kHz, carrier / LSB > 65 dB down). Mic peak 0.999 in the first 300 ms, voice det. off = a constant, not voice: IF-DSP agent found the codec in stereo with LIN1 open and 23O's reader slipping onto the L slot -> IF-DSP 23Q (codec mono, reg 00 = C2 / C6, robust R-slot reader, E0000056 mean / 57 mean square).
- 2026-12-13 night, **product 20261213v18** (d60353e253bc, md5 441dd623bb84798fbaf905fba8f9866d, 811800 B, TX_BUILD=1, EEP_WRITE_ENABLE=0; EEPW emulator md5 fdc38cba): IF-DSP **23Q** (e695e681, 106536 B, md5 5aa00de1...) replaces 23O in fw/images, MANIFEST, images.c allow-list, tx.c DSP_T_CRC, Makefile, tests. Mic monitor + 23Q E0000056 (IN_MIC mean) / E0000057 (mean square, ~0.5 s) -> "mic mean x (E56), RMS y = z dBFS (E57)" in `tx status` and a log line at every voice un-key. The 4E..55 / 58 raw-word freeze words are NOT read by the product (diag's job). dbg reader: a class-2 word is skipped only as 2000_0000 | COMP << 16 (a tiny float 2xxxxxxx is a value).
- 2026-12-13 night radio: product **v18** (d60353e253bc, md5 441dd623, IF-DSP 23Q) installed. Mic at silence: mean 0.0175 (DC), RMS 0.0177 (-35 dBFS) -> AC part ~0.0027 = ~-51 dBFS (plausible preamp noise; before: constant full scale). Peak since key still 0.999 (start transient?), voice det 0/29. USB key 10 % no voice: weak product +253 Hz -58.7 dBm (hum?). Tone key: +1 kHz -30.6 dBm OK. Morning: owner whistle test decides. TX enable off.

## 2026-12-14 — SSB FROM MIC WORKS (product v18, IF-DSP 23Q)
Owner whistle test, mic PTT, USB 7.074 MHz, power 10 %, Siglent via 50 dB pad, RBW 30 Hz max hold:
- whistle tone 7.075460 MHz (1460 Hz audio) at -21 dBm on Siglent = ~+29 dBm (~0.8 W) at radio, ~84 dB over floor
- carrier 7.074000 -61.4 dBm (-40 dBc), opposite sideband 7.072540 -75.7 dBm (-55 dBc)
- 2nd audio harmonic 7.076920 -55.0 dBm (-34 dBc), 3rd 7.078380 -68.4 dBm (-47 dBc)
- mic monitor: RMS -7.5 dBFS, peak 1.000 (clipping), voice det. ON 24/26 polls
Open: mic gain 50 % is too hot (clip -> 2nd harmonic -34 dBc); carrier -40 dBc could be better (stock ~-50+).
TX enable set back off.

## 2026-12-14 — product 20261214v19 + IF-DSP 23S (emulator only, NOT on the radio)
- **FWM** `out/fw/OPEN705_20261214v19.FWM` md5 9696c392914d7aec2e685dc9025cdd24 (814036 B), source id ddf9f64d04d2, TX_BUILD=1, EEP_WRITE_ENABLE=0;
  EEPW emulator image md5 94915808624b5ad516093436d1ed6f28. IF-DSP **23S** built in: O705RX23S.LDR crc32 7fe538cb, 107136 B,
  md5 cacc010a809a774737acca5f25a2fe03 (23T = dsp_trx 52e37fdf). 23Q / 23R stay as delivered.
- **23S mic path** (ifdsp/RADIO_TEST.md 23S, docs/TX_OWN.md 7): one-pole DC block (100 Hz) on the mic before ICOM's mix; peak
  limiter into the modulator (mic mix only, -3 dB of the mode's full scale: SSB 0.267 = PEP - 3 dB, AM m 0.71, FM 0.71 x deviation;
  instant attack, 10 ms hold, 300 ms release); the 7E 02 03 test tone bit for bit as 23Q. New debug words E59 (mean after the DC
  block), E5A (modulator input mean square), E5B / E5C (limiter gain now / lowest since the key); E56 / E57 stay RAW.
  Model finding: the codec DC never reached the RF (all voice modes already high-pass it, carrier -126 dB in 23Q); the whistle's
  -40 dBc "carrier" / -47 dBc "3rd" fit 3rd-order products of the after-modulator envelope limiter over-driven ~16 dB (tone + its
  2nd harmonic) - to confirm on the radio.
- **Mic gain default 25 %** (0x40 = x 2; was 50 % = 0x80); the mic level E57 is the raw codec level and does not move with the gain -
  E5A shows the modulator input. `tx status` / un-key log: `limiter: gain x dB (E5B), max reduction y dB (E5C); mod. input RMS z dBFS (E5A); mean after DC block m (E59)`.
- **TX unlocked at every frequency** (owner 2026-12-14): no armed-band check, no 25 % cap below 1 MHz, no MENU "630 m TX". One
  standard-band table (rtcore/tx.c hamb, IARU R1 + PL, 4 m now 70.0-70.3): outside = warning only - log `tx: WARNING <Hz>: OUTSIDE
  the standard bands (TX POZA PASMEM)`, EV_TX_STATE.flags (bit 0 OUTBAND, bit 1 below 1.8 MHz NOLPF "brak filtra LPF"), `tx status`
  band / count / last Hz, app: "TX POZA PASMEM" message + info line while ON, TX label "TX!".
- Tests: ifdsp check.sh **117/117 PASS** (new step tx_limiter: DC -> no carrier, full-scale sine no clipping, THD -74..-96 dB, test tone
  = 23Q sha256; ssb / am / fm / alc expectations moved to the limiter law and the 100 Hz pole). fw suites: see the report line below.
- fw suites (emulator, logs out/test_all_v19_full + reruns): **79/79 PASS** - boot 6, api 8, rx 12, noicom 5, settings 9, console 4, ui 4,
  input 3, power 3, tx 25 (630m_cap replaced by fw-tx/unlock + fw-tx/app_outband; tone checks the limiter line; the 4 version-text
  checks moved to 20261214v19). Radio checks to do: ifdsp/RADIO_TEST.md 23S "Expected on the radio".

## 2026-12-14 — v19 (IF-DSP 23S) on the radio: mic SSB re-test
Install OK (13 blocks, CRC+SHA verified), boots 20261214v19 ddf9f64d04d2. Tone key unchanged: 7.074972 MHz -21.0 dBm.
Whistle, USB 7.074 MHz 10 %, Siglent via 50 dB, RBW 30 Hz max hold (v18 -> v19):
- tone 7.075444 -23.5 dBm (limiter -3 dB)
- carrier -40 -> -48.8 dBc; opposite SB -55 -> -60.9 dBc; 2nd harmonic -34 -> -37.5 dBc; 3rd -47 -> -51 dBc
- limiter max reduction 12.5 dB, mod. input RMS -14.1 dBFS, mean after DC block ~0; codec peak still 1.000
Speech (owner, normal voice), envelope relative to peak (+193 Hz, -26.5 dBm):
- +300 Hz -6 dB; +2.9 kHz -17.6 dB; +3.5 kHz -25.6 dB; +4.0 kHz -29.3 dB
- 0 Hz -34 dB; -200 Hz -39 dB; -1 kHz -47.8 dB (opposite sideband)
- mod. input RMS -18.0 dBFS, limiter max reduction 17.6 dB, codec peak 1.000 in the first 300 ms after the key in every test (PTT click?)
Open for v20: codec input clips at the start of every key -> lower codec PGA a few dB and/or blank the first ~50 ms after PTT;
TX audio low-pass is soft (-29 dB at 4 kHz) -> steeper 2.9 kHz edge.
TX enable off.
Owner decision 2026-12-14: SSB TX audio bandwidth must be 2.1-2.4 kHz (not 2.9 kHz) -> v20 TX band-pass upper edge 2.1-2.4 kHz, steep.
v20 plan: (1) lower codec mic PGA a few dB + blank ~50 ms after PTT (codec peak 1.000 at every key);
(2) SSB TX band-pass ~100/300 Hz .. 2.1-2.4 kHz, steep, aim <= -40 dB at 3 kHz; then re-test whistle + speech on the Siglent.

## 2026-12-14 — product 20261214v20 + IF-DSP 23U (emulator only, NOT on the radio)
- **FWM** `out/fw/OPEN705_20261214v20.FWM` md5 7c9e35ee78cf8b7a1d7897291f23add7 (817396 B), source id 170be62f7434, TX_BUILD=1, EEP_WRITE_ENABLE=0;
  EEPW emulator image md5 e116e6c153c39804bec0552f54d6ce6a. IF-DSP **23U** built in: O705RX23U.LDR crc32 12936d7e, 107944 B,
  md5 51ef456d322f98c7c0f5694ce1677530 (23V = dsp_trx f7867cab). 23S / 23T stay as delivered.
- **SSB TX bandwidth (owner decision 2.1-2.4 kHz):** 7th-order elliptic low pass AFTER the 23S limiter (USB/LSB, mic mix only), default
  2400 Hz (-54 dB at 3.0 kHz, <= -60 dB from 3.5 kHz), 2100 Hz selectable (-66 dB at 3.0 kHz); low cut stays 100 Hz (word 22). New
  extension word 7E 06 mm bb (CONTRACT.md 7). SSB limiter target -4 dB of PEP (was -3): the after-modulator ceiling limiter never acts
  in any model over-drive case (new word E5F = 1.0). Product: setting txbw 2100|2400 (default 2400), console `tx bw`, MENU > Receiver >
  TX bandwidth (stored as ssbbw); 7E 06 sent with every voice key-up.
- **Start-of-key clipping:** cause (code + model): MICBS switched on 0.6 ms before the key word + PTT click clip IC251 at +21 dB; the 23S DC
  block passes the edge into the limiter, whose 300 ms release then holds the first ~0.6 s down (model: -23 dB, tone -19.9 dB). Fix: mic
  blank 50 ms + 10 ms rise after the key (7E 06 mm; console `tx blank 0..200`), codec MGAIN +21 -> +18 dB (IC251 02 = 06; drive 3 dB lower,
  mic gain 25 % unchanged). New E5D = raw codec peak AFTER the blank, in `tx status` / un-key log ("codec peak after the blank").
- 7E 02 03 test tone: DFX_TXIF bit for bit as 23Q/23S (sha256 check). Budget USB mic 1462 instr/frame (worst 1499; v19 1360; limit 2500).
- Tests: ifdsp check.sh **119/119 PASS** (new tx_txbw: mask 2400/2100 alone and in the chain, LSB, over-drive splatter + E5F; tx_blank:
  key-up step, E5D, RF zero run +2400/+4800 frames). fw suites (logs out/test_all_v20_final): **79/80** - boot 6, api 8, rx 12, noicom 5,
  settings 9, console 4, ui 4, input 3, power 3, tx 25/26 (new fw-tx/txbw PASS). **fw-tx/breakin FAILS** deterministically: one CW element
  70.3 ms (limit 60 +- 10); it passes with the start shifted by 13 / 37 / 71 ms - a pre-existing ~10 ms main-loop stretch of a break-in
  element exposed by the changed boot timing (bigger DSP image), CW code untouched. Open item for the CW agent.
- Radio checks to do: ifdsp/RADIO_TEST.md 23U "Expected on the radio" (speech <= -40 dB at 3 kHz, <= -50 dB at 3.5/4 kHz; E5D < 1.000).

## 2026-12-14 — v20 (IF-DSP 23U) on the radio: SSB 2.4 kHz filter verified
Install OK, boots 20261214v20 170be62f7434. Tone key unchanged (7.074972 -21.0 dBm). USB 7.074 MHz 10 %, Siglent 50 dB pad, RBW 30 Hz.
Whistle (1468 Hz, -28.0 dBm): 2nd harm -51.7 dBc (v19 -37.5), 3rd -65 dBc, +3.0 kHz -51 dBc, +3.5 kHz -58 dBc; 0 Hz -40 dBc, opposite SB -52 dBc.
Speech, relative to the peak (+212 Hz, -27.1 dBm): +2.0 kHz -18; +2.4 kHz -19.5; +2.7 kHz -48.5; +3.0 kHz -59.7; +3.5 kHz -58; +4.0 kHz -55.6 dB
  (v19: +3.5 kHz -26, +4.0 kHz -29). 0 Hz -35; -200 Hz -42.5; -1 kHz -53.8 dB. Voice det 31/60.
Silent-mic key (no tone): carrier 7.074000 -95.4 dBm = -74 dBc -> carrier leak is clean; the 0 Hz energy in voice tests is audio-derived.
  Residual spur +188..253 Hz -71 dBm (v18 -58.7) with a silent mic (hum?).
Still open: codec peak after the blank (E5D) = 1.000 in whistle AND speech -> codec still clips on voice peaks (RMS -19..-21 dBFS);
  limiter max reduction 17.7-19.7 dB. Next: codec MGAIN another -6 dB with digital make-up; fw-tx/breakin CW timing (70.3 ms) to fix.
TX enable off.

## 2026-12-14 — v21 (IF-DSP 23W) on the radio
Build: OPEN705_20261214v21.FWM md5 d599912445c11cbc597b4bea810bda1e, source 1faa8554e0ff (incl. cw_v21b signed break-in time fix), IF-DSP 23W crc c6077d6f.
Tests: ifdsp check 121/121; fw-tx 29/29 on the final build (1199 s); other fw suites passed on the pre-CW-fix v21 build (out/test_all_v21).
Changes: codec MGAIN +12 dB + DSP make-up x2; PTT-release mute (7E 07); noise gate -50 dBFS/-15 dB (tx gate); TX/RX 3-band EQ (MENU > Equalizer, tx eq / rx eq); CW key edges from the 1 kHz IRQ (+-3.5 ms).
Radio, USB 7.074 MHz 10 %, Siglent 50 dB pad: tone key 7.074972 -21.05 dBm (unchanged). Silent-mic key: max -95 dBm (noise floor; hum spur -71 dBm in v20 is GONE),
  carrier -99.7 dBm = -79 dBc. Gate closed -15 dB, detector -63 dBFS.
Oddities to check: E5D "codec peak after the blank" 0.999 on a silent console key while the limiter shows 0 dB reduction (stale/wrong measurement point?);
  `tx status` shows RX EQ default -10/-10/-10 dB (should be 0/0/0; EQ is off so no effect now).
v21 whistle (owner), default blank 50 ms: tone -28.2 dBm; 0 Hz -35 dBc; opp SB -56; 2nd -55; 3rd -67; +3 kHz -53.5; +3.5 kHz -62 dBc; E5D 1.000, E5C -22 dB.
Same with `tx blank 200` (RAM): tone -22.4 dBm (+6 dB); 0 Hz -48 dBc; opp SB -68; 2nd -61; 3rd -68 dBc; E5D 0.366, E5C -15.7 dB.
=> confirmed: a key-start codec transient (> 50 ms, also on a silent console key) makes the limiter pump -> 0 Hz/opposite-SB products and -6 dB talk power.
v22 ordered: proper transient fix (bias/adaptive blank/limiter reset), gate check, RX EQ defaults 0, TX spectrum on the scope/waterfall (owner request).
TX enable off (blank 200 stays in RAM until power-off).

## 2026-12-14 — product 20261214v22 + IF-DSP 23Y (emulator only, NOT on the radio)
- **FWM** `out/fw/OPEN705_20261214v22.FWM` md5 1162854a4e2ddee5634f78c63009df0d (831528 B), source id 25be4fce67e8, TX_BUILD=1, EEP_WRITE_ENABLE=0;
  EEPW emulator image md5 b65dbfc09afb6db60877f1a01280a188. IF-DSP **23Y** built in: O705RX23Y.LDR crc32 8b79e0eb, 111880 B,
  md5 b31519ec487279decf9477742a644d22 (23Z = dsp_trx cb0b1cd9). 23W / 23X stay as delivered (radio-tested with v21).
- **Key-start transient (radio v21: E5D 0.999 after the 50 ms blank, also on a silent console key; limiter -22 dB, 0 Hz -35 dBc, opposite
  SB -56 dBc; `tx blank 200`: +6 dB talk power, 0 Hz -48 dBc):**
  - (a) MICBS checked in the schematic (SM p81, `tools/smview.sh crop 81 640 100 260 110 600`, `crop 81 860 100 250 130 500`): MICBS ->
    R268 -> IC261 NJM2831 CTRL -> Q261 / Q262 current-limited stage -> D264 -> EP252 = the SUPPLY contact of J251 (also fed from 3R3V via
    R266 470 R + D263). The MIC-conductor bias (3R3V -> R261 100 R -> Q252 B-E -> R263 2.2 k) and the PTT detector Q251 (R262 / R265) are
    fed from 3R3V: the PTT does not need MICBS. Product v22 holds MICBS at 255 whenever TX is enabled with the receiver in a voice mode
    (written in receive by a short loan of the RF / PA bus, IC111 channel 4 only; never 0 across the overs; 0 for TX off / CW / TUNE).
  - (b) adaptive blank in 23Y (7E 06 mm bit 7, default 7E 06 82 18): mute until |raw - DC| and |DC-blocked| < -6 dBFS for 10 ms, min 20 ms,
    max 250 ms; (c) at its end the limiter (envelope, hold, gain, E5C) and (d) the DC block's output state start from rest. `tx blank
    auto|<ms>` (a number = the old fixed blank). New E64 (blank used, adaptive / ended by the maximum) and E65 (the key-up transient) in
    `tx status` / the un-key log.
  - Model (txcheck blank): a 4 FS bias step decaying with 60 ms: blank 136.9 ms, E5D 0.43 after it, E5C 1.0 (no pumping), tone at full level
    20 ms after the blank; the fixed 50 ms blank on the same input reproduces the radio's E5D 1.000. A first syllable 30 ms after the key
    (no transient) passes exactly as without any blank (fixed 200 ms: 170 ms lost). Settled input: 20 ms.
- **Gate check:** no gate bug - the detector is updated before the gain, the open gain is exactly 1.0 (txcheck gate: a -30 dBFS whistle in
  bursts, gate on = gate off in every 5 ms block). The radio's "E60 -10.2 dB with E61 -18 dBFS" = two readings from different moments:
  v21 read E61 only on every 2nd 200 ms poll (a pause reading of the gain beside a whistle reading of the detector; the model gives
  E60 -11.3 dB with E61 -103 dBFS 166 ms into a pause). v22 reads E60 and E61 in the same poll.
- **RX EQ "-10/-10/-10":** cause = 23W started its EQ words in effect at 0 (index 0 = -10 dB per field) and the fw sends 7E 09 only when the
  RX EQ is on, so E62 showed the never-written word (the EQ itself was off = not run). 23Y starts both words as 294A (off, 0 / 0 / 0 dB);
  txcheck eq checks it in dsp_trx and dsp_rx. fw / application defaults were already 0/0/0 and invalid / blank values are refused (fw-tx gate_eq).
- **Transmitted signal on the scope / waterfall (owner request):** 23Y's narrow panorama (spans 48 / 24 / 12 / 6 kHz) takes the transmit
  output z (exactly the DFX_TXIF samples, x 1/32 = -30.1 dB so that PEP stays under the bins' 255 clip) while keyed, same FFT and bin axis
  (bin 120 = carrier = dial; USB to the right), frame flag bit 3; no frame is announced while a debug answer waits. The fw reopens the
  scope stream after a voice key-up (rx_scope_tx) and forwards the frames from tx_poll; closed before the un-key words, then the receive
  stream as before. The wide spans are FPGA-fed (SPORT3 A scope link): they cannot carry DSP data - closed while keyed as before; CW / TUNE
  too (CW key words leave from the 1 kHz interrupt). Cost: worst transmit case 1747 instructions per frame with the panorama at 30 frames/s
  (limit 2500; USB mic without it 1512).
- 7E 02 03 test tone: DFX_TXIF bit for bit as 23Q..23W (txcheck limiter sha256).
- Tests: ifdsp check.sh **122/122 PASS** in one run (out/ifdsp/check_23Y.log) (new cosim txscope; txcheck blank / gate / eq / budget / txbw cases). ./test_all.sh boot diag sub fw (logs out/test_all_v22):
  boot 15/15, diag 21/21, sub 10/10, fw 10/10 suites PASS - fw-boot 6, api 8, rx 12, noicom 5, settings 9, console 4, ui 5, input 3, power 3,
  **tx 31/31** (new micbs_hold, txscope; 1337 s). fw-boot / fw-api first failed only on the version text 20261214v21 hard-coded in the tests
  (updated to v22; rerun PASS, out/test_all_v22_fix).
- Radio checks to do: ifdsp/RADIO_TEST.md 23Y "Expected on the radio" (E65 small, blank ~20 ms, E5D < 0.5 whistling, whistle ~-22 dBm, 0 Hz
  <= -48 dBc, opposite SB <= -65 dBc; scope line 1 kHz right of the centre on `tx key 6 tone` in USB).
- Not done: no run on the live QEMU emulator (:8099); the old worktree copies open705_wt_cw / _wt_eq were deleted (owner permission).

## 2026-12-14 20:45 — v22 on the radio: noise floor caused by the TX scope

Measured with cap2: steady max hold, without key edges. Settings: USB 7.074, 10 %, pad 50 dB, internal 1 kHz tone at -21.05 dBm.

| Scope span | 0 Hz | opp. SB | 3f | +3k | +4.5k (dBc) |
|---|---|---|---|---|---|
| narrow (TX scope on) | -48.7 | -45 | -40 | -43.5 | -42 |
| wide >=205k (TX scope off) | -60.6 | -61.8 | -58.4 | -59.1 | -59.0 |

- With the wide span every reading sits about 1 dB above the analyzer floor (about -80 dBm). The real spurs are therefore lower than shown.
- Conclusion: feeding the narrow-span TX scope breaks the IF-DSP modulator (budget or timing). It produces a broadband floor of about -42 dBc.
- Owner's feedback on v22:
  - the TX scope looks good, but the vertical scale is wrong (too much white);
  - there is a "peak" at PTT release (hard 2 ms release mute).
- Whistle (v22): -24.8 dBm.
- The second and later keys: transient 0.003, blank 20 ms.
- First key after `tx enable on`: transient still present, blank 112 ms.
- TX enable is OFF after the test.
- v23 plan:
  1. TX scope must not touch the modulator;
  2. separate TX scope scale/reference;
  3. soft un-key ramp (5–10 ms audio + RF);
  4. optional: first key after enable.

## 2026-12-14 — queued for v24 (owner request)

Front-panel buttons:
- MULTI press: a quick pop-up menu;
- FUNCTION: function menu;
- QUICK: quick menu;
- M.SCOPE: mini/full scope toggle.

Scheduled after v23, because both touch the same tree.

## 2026-12-14 — product 20261214v23 + IF-DSP 25A (built and emulated only, NOT yet on the radio)

### Build and tests
- **FWM:** `out/fw/OPEN705_20261214v23.FWM`.
  - md5 02fdac0cbbbf5bf12d6656c1a09079ed.
  - Source id 25aaa8d6b91f; TX_BUILD=1; EEP_WRITE_ENABLE=0.
  - The emulator-only EEPW image has md5 e35aafc8410bc74af5456370ced18d84.
- **IF-DSP 25A** (dsp_trxconv, built in as fw/images/O705RX25A.LDR):
  - crc32 85ee8cc8, 122588 bytes, md5 0ea72c01f614e50b017633fb49a43ffe.
  - 25B (dsp_trx) crc32 eb28d7b6.
- **Tests:**
  - `ifdsp check.sh`: 124/124 PASS (out/ifdsp/check_25A.log). New: txcheck v23 and cosim txclean. scopew now has per-span mapping cases.
  - fw suites (out/test_all_v23): boot 6, api 8, rx 12, noicom 5, settings 9, console 4, ui 5, input 3, power 3 all PASS.
  - fw-tx: 30/32 at first. The two failures were tests that still assumed the old order or used a wrong frequency. Both were fixed and re-run PASS (out/test_v23_txfix.log), so fw-tx is 32/32. The breakin test passes.
  - Not run on the live QEMU :8099 (the product RX cannot run there).
- **Old DSP files:**
  - out/ifdsp/radio/O705RX23Y.LDR was overwritten by an early v23 build and restored from fw/images.
  - The overwritten 23Z was moved to radio/stale/ with the suffix `.overwritten-by-v23-build`.

### 1. Noise floor with the TX scope on (radio v22: -42 dBc)
- **Not reproduced in the model.** With the scope off and on (spans 0 and 3, wide 4 and 8), DFX_TXIF is identical word for word.
  - SPORT2 never underflows.
  - The largest gap between frames is 5.3-5.9 k cycles (one frame is 5120).
  - Even v22's ungated slices give at most 6.1 k.
  - So the radio's -42 dBc floor is NOT the DSP's arithmetic as modelled.
- **Remaining hypotheses:**
  - (a) Silicon timing differs from the model: the SPORT2 and SPORT4 frame phase from the FPGA.
  - (b) The firmware/LCD drawing the TX spectrum at 30 frames/s couples in electrically or through firmware load. The wide span (TX monitor off) was clean.
- **Mitigation in 25A:**
  - The panorama takes at most one slice per transmit frame, run right after that frame's DFX_TXIF words (SC_FR).
  - sw_bin is capped at 48 FFT bins plus output bins per slice. This is a real bug found in the model: on the wide-span TX monitor one slice took about 7000 instructions, which caused SPORT2 underflow and a -34 dBc residual.
- **New diagnostics:**
  - E0000067: the largest gap between frames in this key. Bit 31 = SPORT2 underflow.
  - Shown in `tx status` as "TX frame gap max".
  - `tx scope on|off|nodraw` for an A/B test on the radio:
    - nodraw: the DSP computes the frames and the firmware drops them, so nothing is drawn.
    - off: no TX monitor at all.

### 2. TX scope scale
The receive auto-reference (median - 6 dB) put the floor at about 0 on a noise-free TX spectrum, so the screen went white. Frames flagged TX (bit 3) now get their own scale:
- the peak sits 10 dB under the top;
- instant attack, 0.5 dB per frame decay;
- REF still applies;
- the receive median is untouched.

### 3. Release click and "peak"
- **Firmware:** the un-key sent tone-off (a source step at full RF) before the RF ramp word and waited only 3.5 ms before the T/R switch. Now the ramp word goes first, the firmware waits 10 ms in voice modes (3.5 ms in CW), then sends tone-off, then switches T/R.
- **DSP:** the RF ramp-down is always 2.6e-3 per frame (8 ms), with a smoothstep shape. The mic-release mute is 8 ms with a smoothstep shape.
- **Model:** nothing beyond ±3 kHz exceeds -115 dBc during the fall.

### 4. First key after `tx enable on`
- MICBS is pre-armed at once on enable.
- A key within 300 ms of MICBS switching on waits until 300 ms have passed (logged).
- Not verified on the radio.

### A. TX monitor at every span
On wide spans the DSP switches to the 1024-point path on its 48 kHz TX output. The ±24 kHz spectrum is placed on the wide axis (TW_GRP); outside it the bins are empty (0). The firmware no longer refuses spans 4..8.

### B. Wide span mapping
- **Root cause:** the 240 bins covered the whole link rate fs (204.8 k / 512 k / 1.024 M / 3.072 M / 6.4512 M), but the FPGA filters pass only the usable span from docs/WIDE_SCOPE.md 4 (100 / 250 / 500 / 1000 / 2000 kHz). Hence "205 kHz" showed about 110 kHz with black sides.
- **Fix:**
  - New per-span group tables (WR_GRPS) and droop EQ rows over the usable span.
  - Firmware labels and Hz are now 100 kHz, 250 kHz, 500 kHz, 1 MHz, 2 MHz.
  - Test: scopew places tones at ±0.9 × half-span on spans 4..8 in the expected bins.

### C. Two-tone
- `tx key <s> twotone` sends 7E 02 03 04: 700 + 1900 Hz, 0.125 each (-6.02 dB vs the 1 kHz tone, same PEP).
- Model: IMD3 -153 dBc, opposite sideband -64 dBc.
- Listed in `tx help`.

### D. rx.c l2t overflow
- The l2t table is now uint32_t; l2t[64] = 65536 was 0 in uint16_t.
- fw-rx smeter_pavg gained the cases 3fff0000, 3fffffff and 2bff8000.
- RED on v22: 4.49 dB instead of 2.99. GREEN on v23.

### E. Console `freq [<Hz> [mode]]`
- Uses the UI path: set_mode + rad_set_freq, i.e. SET_FREQ, band and display.
- Accepts 30 kHz..470 MHz; refuses other frequencies, a radio that is off, or an active transmission.
- No EEPROM write.
- With no argument it shows the current frequency and mode.
- Listed in `help`; tested in fw-tx/v23.

### Process note
A few trivial `python3` calls (`-c 1`, `--version`) ran on the host by mistake. They had no effect, and all real work ran in Docker.

### Radio checks to do
1. Whistle and tone with the narrow scope; read E67 in `tx status`, then compare `tx scope nodraw` and `tx scope off` with cap2.
2. Two-tone IMD on the Siglent.
3. Un-key "peak" gone.
4. Wide-span labels and TX at wide spans.
5. TX scope scale.

## 2026-12-14 22:00 — v23 on the radio (02fdac0c, 25aaa8d6b91f, IF-DSP 25A)

- Full fw-tx re-run: 32/32 (out/test_v23_fwtx.log). Installed and verified; `ver` = 20261214v23.
- Steady single tone, narrow span 48k, cap2 max hold. Tone at -21.0 dBm; the other columns are dBm.

  | tx scope | 0 Hz | opp | 2f | 3f | +3k | +4k5 |
  |---|---|---|---|---|---|---|
  | on | -82.7 | -83.7 | -81.9 | -81.2 | -81.9 | -81.1 |
  | nodraw | -83.8 | (marker glitch) | -83.8 | -85.2 | -80.1 | -79.7 |
  | off | -80.6 | -84.0 | -78.7 | -78.0 | -101.9 | -110.5 |

  The v22 broadband floor (-42 dBc) is gone at about -60 dBc or better; it was the IF-DSP slice overrun, fixed in 25A.
- E67 still reports UNDERFLOW in all modes, gap max about 6200-6350 cycles against 5120 = 1 frame, even with the scope off. It does not show in the spectrum. Investigate (key-start?).
- Key edges included (3 s tone, max hold over the whole key): all ≤ -61 dBc. No release "peak" visible.
- First key after `tx enable on`: transient 0.962 FS, blank 111.8 ms. The first-key fix (item 4) did not work on the radio. Later keys: 0.002-0.011 FS, blank 20 ms.
- Two-tone 700 + 1900 Hz, 10 %:
  - tones -38.99 / -40.10 dBm, which is 18 dB below the single tone, not 6 dB. Check the twotone amplitude;
  - IMD3 -69.48 / -70.87 dBm (about -30.5 dBc per tone);
  - IMD5 -87.99 / -77.54 dBm (asymmetric).
- TX scope screenshot, 48k span (out/radio2/v23_txscope_narrow.png): the tone is a clean narrow peak on a dark background; not saturated. The wide span with TX was not checked, because the console has no span command.
- 630 m via `freq 475000 usb`, tone 476 kHz, pad 50 dB:

  | Power | Analyzer | At the radio |
  |---|---|---|
  | 10 % | -36.1 dBm | 13.9 dBm = 25 mW |
  | 25 % | -31.8 dBm | 18.2 dBm = 66 mW |
  | 50 % | -29.2 dBm | 20.8 dBm = 120 mW |

  Stock gives 0.3-0.4 W at 10 %. Ours is about 11 dB short and compresses: 10 % to 50 % adds only 7 dB.
- TX enable OFF after the tests.

## 2026-12-14 22:40 — 630 m low power: diagnosis (v23, analyzer through a 50 dB pad)

| Frequency | Power | Analyzer | At the radio |
|---|---|---|---|
| 1.84 MHz | 10 % | -21.5 dBm | 0.7 W |
| 1.84 MHz | 25 % | -16.8 dBm | 2.1 W |
| 475 kHz | 10 % | -36.2 dBm | 24 mW |
| 475 kHz | 25 % | -32.0 dBm | 63 mW |
| 475 kHz | 50 % | -29.4 dBm | 115 mW |
| 475 kHz | 100 % | -25.7 dBm | 0.27 W |

- ICOM's FPGA/DSP chain gave 5 W at 450 kHz, 100 % (out/radio1). We are about 13 dB short.
- 160 m is fine, because the APC loop takes up the slack.
- Read-only analysis: the likely cause is FPGA `P_TX_IN_SH 6` (fpga/rtl/ic705_params.vh:133, duc.v:19). It puts the DAC carrier about 12 dB below ICOM's level (-14.25 vs -2.65 dBFS); this was never calibrated (docs/TX_OWN.md:174-181).
  - At 475 kHz the PA's low-frequency roll-off leaves the APC no headroom, so the full DAC deficit shows. That also explains the "compression".
  - Band table, LPF, relays, bias and the cap are ruled out; 630 m shares the 160 m cal bytes.
- Decisive test, queued after v24: an FPGA build with P_TX_IN_SH 5, then 4.
  - Check that 630 m rises and 40 m stays at 0.8 W.
  - AM peaks up to 0.70 FS would saturate the 18-bit input at SH 4, so scale AM in the DSP.
  - Run only into the dummy load or pad: there is no 630 m LPF, and the 2nd harmonic is about -12 dBc.
- `tx status` read after the un-key shows stale ALC 1023 / Po 0.0. A reading taken during the key is needed for the ALC comparison.

## 2026-12-14 — v24 build: front-panel keys + v23 radio follow-ups (not on the radio yet)

- **Image.** out/fw/OPEN705_20261214v24.FWM:
  - md5 be9c1939114798e38643df773b66bc79;
  - source ea6b5312aba6;
  - EEP_WRITE_ENABLE=0;
  - IF-DSP unchanged: 25A, crc32 85ee8cc8.
- **Tests:**
  - IF-DSP check.sh: 124/124 PASS (out/ifdsp/check_v24.log);
  - fw suites, final image (out/test_v24_full.log): boot 6, api 8, rx 12, noicom 5, settings 9, console 5, ui 6, input 4, power 3, tx 32/32. All pass.
- **Keys** (docs/V24_BUTTONS_PLAN.md, docs/UI_PHYSICAL_KEYS.md "Product firmware"):
  - FUNCTION opens 10 one-tap tiles (FUNC.LAY):
    - P.AMP, ATT, NB, NR;
    - AGC, FILTER, MUTE;
    - VFO A/B, 2D/3D;
    - EQ (opens MENU > Equalizer).

    MULTI turns select a tile and MULTI push runs it.
  - QUICK opens a list of common settings:
    - RF power, Mic gain, TX bandwidth;
    - Mic noise gate, TX EQ, RX EQ;
    - AGC, Span, REF;
    - TX enable.
  - MULTI push on the home or SCOPE screen opens a pop-up over the screen (MPOP.LAY):
    - home: RF power, Mic gain, Filter, AGC;
    - SCOPE: Span, REF, 2D/3D.

    Turning MULTI changes the selected value in place; a push moves to the next row. EXIT, a touch or 10 s idle closes it. The settings are kept when it closes.
  - M.SCOPE with the scope off now starts the scope AND opens SCOPE.
  - New goldens: function, quick, mpop_main. New test fw-input/v24_keys.
- **Wide spans.** They are ordinary choices now: the "Wide spans (test)" item and the widespan gate are gone (owner request).
- **Console.**
  - New `span [0..8]`: 0 48k, 1 24k, 2 12k, 3 6k, 4 100k, 5 250k, 6 500k, 7 1M, 8 2M.
  - New `ref [-30..30]`.
  - Both are listed in `help`; test fw-console/span_ref.
- **Two-tone level** (v23 radio: tones at -39/-40 dBm, i.e. 18 dB under the single tone): almost certainly a MEASUREMENT artefact, not the
  source.
  - The IF-DSP output is right in the simulator: txcheck v23 gives -6.02 dB each with PEP equal to the single tone.
  - The radio's carrier sits 28 Hz low: the 1 kHz tone peaked at 7.074972 MHz. So the tones were at 7.074672 / 7.075872 MHz, but the markers were set exactly on 7.074700 / 7.075900.
  - With RBW 30 Hz, a 28 Hz offset loses about 10-12 dB. The IMD3 markers carry the same offset, so their ratio stays roughly right.
  - To re-measure, use the peak search near each tone (or RBW 100 Hz).
  - No code change.
- **First key after power-up / TX enable** (0.96 FS transient, 112 ms blank). Cause found in the code:
  - The receive path never selects IC111 (BH2226 on MAIN; DMSTB is held high in receive, rfpath.c).
  - So its set-up words (address 9 = 0, 12 = 255, 15 = 255) were written only by the first key_up.
  - The MICBS = 255 write in receive (v22/v23 pre-arm) therefore did not take effect until the first key. MICBS really switched on at that key, giving the supply step on the mic line. Later keys had IC111 set up, hence the clean 0.002 FS.
  - Fix in tx.c micbs_rx: the set-up words go to IC111 before the channel-4 word in receive.
  - The bus model (emu/diag/test_m_tx.py) accepts those 3 words in receive. fw-tx/micbs_hold checks the order: set-up, then ch4 = 255.
  - The simulator does not model BH2226 set-up, so the radio must confirm it: the first key after `tx enable on` should show a transient of about 0.00x FS and a 20 ms blank.
- **E67 UNDERFLOW with the TX scope off.**
  - SPCTL2 DERR_A is sticky for the whole key, and E67 bit 31 is copied from it after the first 1 ms.
  - An underflow at the SPORT2 A start (key-up, RF still 0) therefore marks the whole key.
  - The firmware now also reads E0000014 (SPCTL2 at key + 1 ms, 25A TQSP2). `tx status` then shows one of:
    - "underflow at the key start (first 1 ms, RF at 0: benign)" when DERR_A was already set at 1 ms;
    - "UNDERFLOW after the first 1 ms (REAL)" otherwise.
  - The gap of 6200-6350 cycles is about 1.2 sample periods of a single 48 kHz sample. The spectrum stayed clean (all ≤ -60 dBc, key edges included), so it is most likely the benign start-up case.
  - On the radio, `tx status` during a key will say which.
- **Radio checks for v24:**
  1. first-key transient after `tx enable on`;
  2. `tx status` E67 classification;
  3. two-tone re-measured with marker peak search;
  4. `span 4..8` + `tx key 5 tone` + `screenshot`: the TX scope on the wide spans;
  5. owner: the keys MULTI / FUNCTION / QUICK / M.SCOPE.
- **Process slip.** `python3 -` was started on the host once by mistake. It read nothing and was killed; all real work ran in Docker.

## 2026-12-14 23:30 — v24 on the radio (be9c1939, ea6b5312aba6, IF-DSP 25A)

- Installed and verified. TX enable is OFF after the tests.
- **First key after `tx enable on`:** transient 0.002 FS, blank 20 ms. FIXED (IC111 config words before MICBS).
- **E67:** still "UNDERFLOW (when: unknown)", gap 6201-6337 cycles. The new classifier does not resolve it. The spectrum is clean; low priority.
- **Two-tone, re-measured at RBW 300** (the v23 RBW 30 reading was a marker offset: the carrier is 28 Hz low):
  - single tone -21.39 dBm;
  - tones -27.20 / -27.52 dBm, which is 6 dB below the single tone. Correct.
  - IMD3 -56.01 / -55.71 dBm, about -28.7 dBc per tone (about -34.7 dBc re PEP), 10 %, 40 m.
  - IMD5 -60.0 / -53.2 dBm. The upper value is suspect: max hold includes the key edges at RBW 300.
- **TX scope at span 4 = 100 kHz** (out/radio2/v24_txscope_span4.png): the TX line is visible and the scope covers the full width, 7024-7124 kHz, with no black sides. The labels are correct.
- **Buttons:** need the owner (front panel).

## 2026-12-15 — EXPERIMENTAL 630 m drive images (FPGA P_TX_IN_SH 5 / 4) on the v24 source

These images exist only for the decisive 630 m test. **The v24 tree is unchanged.** I restored it and rebuilt it: v24 is byte-identical, md5 be9c1939, source ea6b5312aba6. Scripts:
- out/fw_var/apply_var.sh (the variant patch)
- out/fw_var/revert.sh
- out/fpga/var/qbuild.sh

FPGA variant copies are in out/fpga/var/sh{6,5,4}/ (model + params.vh changed and checked by gen_tables).

**FPGA bitstreams** (Quartus 25.1, IC705_TX macro; OWN18T recipe verified because SH6 rebuilds to 618af177 byte-exact):

| Variant | Size | crc32 | Setup slack | Hold slack | Logic | Pin check | FPGA sim |
|---|---|---|---|---|---|---|---|
| SH5 | 386478 B | 1af71541 | +1.290 ns | +0.233 ns | 22647 LE | PASS | all PASS |
| SH4 | 387766 B | 02ef9bf2 | +1.505 ns | +0.246 ns | 22648 LE | PASS | all PASS |

For the FPGA sim, the test_top headroom case was adapted per variant: 0.45 FS (SH5) and 0.23 FS (SH4) instead of 0.75; carrier 0.2100 at SH4.

**fw changes in the variants only:**
- OWN18T.RBF is replaced, with its CRC/length in images.c, tx.c, drv/dspfpga.c, MANIFEST and the 2 tests.
- 7E 05 00 LL is sent at every key-up (the guard lets it through): SH5 LL 0 / AM 4; SH4 LL 2 / AM 10.
- `ka_service()`: the FD 31 keep-alive before each group of monitor debug reads.

**Headroom** on the 18-bit DUC input. The link full scale that fits is 2^(sh-6): SH6 1.0, SH5 0.5, SH4 0.25.

| Mode | v24 (SH6) | SH5 | SH4 |
|---|---|---|---|
| CW/FM/RTTY/tune carrier 0.2645 | 11.6 dB | 5.5 dB | 1.5 dB (after LL 2 = 0.210) |
| SSB/tone/two-tone PEP (ceiling 0.2645) | 11.6 dB | 5.5 dB | 1.5 dB (minus FIR overshoot) |
| AM peaks 0.70 | 3.1 dB | 1.1 dB (LL 4 = 0.442) | 1.1 dB (LL 10 = 0.221) |

**Gain against v24** (DAC carrier -14.2 dBFS on v24):

| Variant | All modes but AM | AM | DAC carrier |
|---|---|---|---|
| SH5 | +6.0 dB | +2.0 dB | -8.2 dBFS |
| SH4 | +10.0 dB | +2.0 dB | -4.2 dBFS |

**Expected output.** On 630 m the output is drive-limited, so it scales with the DAC level until the PA compresses:

| Image | 10 % | 25 % | 50 % | 100 % |
|---|---|---|---|---|
| v24 (measured) | 24 mW | 63 mW | 115 mW | 0.27 W |
| SH5 | about 95 mW | 0.25 W | 0.46 W | 1.1 W |
| SH4 | about 0.24 W | 0.64 W | 1.2 W | up to 2.7 W |

ICOM's chain gave 0.33-0.37 W at 10 % and 5 W at 100 %.

On 40 m the APC loop regulates (POCV target), so 10 % should stay about 0.8 W.

**Tests** (all fw suites):
- SH4: all PASS, fw-tx 32/32 (out/test_v24b_sh4_final).
- SH5: all PASS except fw-tx 31/32 (out/test_v24a_sh5_final). fw-tx/app fails: after the TX touch key the un-key comes 0.70 s later, against the test's 0.5 s window.
- IF-DSP is unchanged (25A 85ee8cc8): check.sh 124/124 from v24 (out/ifdsp/check_v24.log), not re-run.

**Finding (pre-existing in v24, not variant-specific):**
- While keyed with the TX scope on, one main-loop monitor poll (E0000012 + about 12 debug words, each possibly reading scope frames) blocks the loop for about 200 ms.
- The largest gap between FD 31 keep-alives in the emulator is 213 ms, against the sub-CPU's 250 ms hold (KA_MS). The SH5 timing pushed it over the hold, giving the interlock "keep-alive lost" in fw-tx/v23.
- The same long loop makes the UI un-key slow (0.5-0.7 s).
- Fix for mainline:
  - shorten or split the monitor poll (fewer debug words per poll, scope frames outside it);
  - service the keep-alive inside the poll; the variants call ka_service() between the groups.
- The radio's v23 `tx status` also showed the "sub-CPU silent" text.

**Risks:**
- No 630 m LPF (2nd harmonic about -12 dBc): only into the 50 dB pad or a dummy load.
- HF key-up APC overshoot may be larger with more drive. Check 40 m 10 % with max hold including the key edges.
- SH4's SSB PEP margin is only 1.5 dB.

## 2026-12-15 ~02:00 — 630 m FPGA level test on the radio (v24b_sh4, 57d358c9)

Measurements: pad 50 dB, RBW 300, max hold over the whole key, tone.

| Band | Power | Analyzer | Output |
|---|---|---|---|
| 40 m | 10 % | -20.5 dBm | 0.89 W (v24: 0.8 W) |
| 40 m | 25 % | -16.5 dBm | 2.2 W |
| 160 m | 10 % | -20.8 dBm | 0.83 W |
| 630 m | 10 % | -23.8 dBm | 0.42 W (v24: 24 mW; ICOM: 0.33-0.37 W) |
| 630 m | 25 % | -18.6 dBm | 1.4 W |
| 630 m | 50 % | -15.7 dBm | 2.7 W |
| 630 m | 100 % | -12.0 dBm | 6.3 W (ICOM chain at 450 kHz: 5 W) |

- Confirmed: the FPGA DAC level (P_TX_IN_SH) was the cause.
- The APC still regulates HF: about +0.5 dB on 40 m.
- 630 m 2nd harmonic at 100 %: -21.0 dBm, about -9 dBc. There is no LPF, so TX on 630 m into an antenna needs an external LPF; the warning stays.
- After the test the radio was restored to v24 (be9c1939).
- Next (v25):
  - adopt the higher DAC level in production;
  - fix the main-loop monitor pass (about 200 ms; sub-CPU keep-alive gap of 213 ms against the 250 ms trip; slow TX off from the screen). It affects v24 too.

## 2026-12-15 — product 20261215v01 (build agent; emulator only, NOT on the radio)

Image out/fw/OPEN705_20261215v01.FWM (EEP_WRITE_ENABLE=0, TX_BUILD=1). md5 / source id: see the final lines of this entry.

**1. TX DAC level in production: P_DAC_SH 21 instead of the SH4 input shift.**
- The radio test (v24b_sh4) proved the cause; the production form gets the same DAC level without losing input headroom:
  - FPGA `P_TX_IN_SH` stays 6, so the 18-bit DUC path keeps 1.0 link FS.
  - `P_DAC_SH` 23 -> 21 gives +12.04 dB at the 12-bit DAC; the clip moves to the DAC at |z| = 0.337 FS.
  - Changed files: fpga/rtl/ic705_params.vh, fpga/model/ic705model.py, fpga/rtl/duc.v (rounding constant from P_DAC_SH).
- Firmware sends `7E 05 00 LL` at every key-up: LL 2 dB in every mode but AM, 10 dB in AM (fw/rtcore/tx.c W7E_ATT / TX_ATT_*; the word guard passes 7E 05 while not idle).
  - The DAC carrier is then -4.2 dBFS, the same as the radio-measured v24b_sh4: 630 m 10 % = 0.42 W (ICOM 0.33-0.37 W), 100 % = 6.3 W, 40 m 10 % = 0.89 W.
- FPGA OWN18T rebuilt: 385753 B, crc32 1b367ea5 (Quartus 25.1, IC705_TX). Timing: setup slack +1.596 ns, hold slack +0.285 ns, 22,602 LE. PINCHECK-FULL PASS, self-test PASS.
- FPGA sim: all PASS. TX headroom test updated: |z| = 0.30 FS unclipped (was 0.75 FS at DAC_SH 23); test_duc's expected level includes DAC_SH.

Headroom (sine peak to clip):

| Mode | 12-bit DAC (v25) | 18-bit DUC input | DAC level vs v24 |
|---|---|---|---|
| Carrier: CW / FM / tune / SSB PEP / tone / two-tone PEP | 4.2 dB | 13.6 dB | +10.0 dB |
| AM peaks (0.70 FS) | 3.8 dB | 13.1 dB | +2.0 dB |

**2. Main-loop monitor pass.**
- The debug-word batch is now spread over main-loop passes: `mon_batch()`, one word per pass, 20 steps; every word in every batch, the odd/even split is gone.
- The FD 31 keep-alive is independent of the monitor (`ka_service()`). It runs:
  - first in every keyed pass;
  - before every debug word and after every panorama frame read;
  - after the TX-scope poll;
  - in the UI's long draws, through the api_sample hook (`tx_ka_hook`, panel.c).
- ANA_MS is 45 ms (was 100).
- Emulator, fw-tx/txscope with the TX scope on: keep-alive gap max 84 ms (v24: 213 ms; the sub-CPU trips at 250 ms). The longest monitor pass is now ≤ 50 ms, keep-alives excluded: one debug word with up to two panorama frames, at the emulator's link timing. The app pass (drawing) is still up to 93 ms.
- New: `tx_dbg_ka_gap_max_ms` and `tx_dbg_pass_max_ms`, shown in `tx status`.
- **TX off from the screen.** The 0.5 s was not the monitor. RF was off after about 30 ms, but the state change waited for:
  - the receiver restore, whose FD 15 tune answer never came in the emulator (300 ms timeout);
  - about 300 ms of monitor log lines written inside unkey().
- Fixes:
  - the new state is set and EV_TX_STATE sent as soon as the RF is off (`announce_off()` in give_back);
  - the monitor's un-key report is written one line per pass (`mon_dump_step`);
  - the FD 15 wait is 100 ms; its answer is unused, and replies are matched by command.
- Result: fw-tx/app un-key state after 0.308 s (assert ≤ 0.35 s; v24 about 0.49 s).

**3. E67 "when: unknown".**
- v24 read E0000014 only in even polls, at the end of a ~15-word burst, and on the radio it was never filled.
- E0000013 (SPCTL2 at the SPORT enable) and E0000014 (+1 ms) are now read once per key, in any batch.
- Classification:
  - underflow at the SPORT enable: sticky DERR_A, benign;
  - in the first 1 ms: benign;
  - after 1 ms: REAL;
  - or "E13/E14 not answered".
- `tx status` shows the raw E13 / E14 / E67 words.
- dbg_val also skips a bare class-1 status word (1000_0000) as an answer.
- Not decided yet: the DSP's E67 bit 31 is the sticky DERR_A seen after 1 ms. If E13 already has it, the underflow happened at the SPORT start.

**4. 630 m warning.**
- Console text: "...no LPF, 2nd harmonic about -9 dBc (630 m, measured): dummy load or an external LPF only".
- Application message: "TX <1.8 MHz: brak LPF, 2. harm. ok. -9 dBc".

**Image and results**
- Image md5 ac356365c6b7dbf5f9b6846f7e200fa3, source id 899262672370.
- IF-DSP unchanged: 25A, crc32 85ee8cc8.
- FPGA OWN18T: crc32 1b367ea5, 385753 B.

**Tests**
- IF-DSP check (ifdsp/docker.sh): 124/124 PASS (out/v25bak/ifdsp_check2.log).
- FPGA sim run_all: all PASS, test_top 46/46 after the headroom-test update. Quartus timing positive.
- fw suites:

  | Suite | Result |
  |---|---|
  | boot | 6/6 |
  | api | 8/8 |
  | rx | 12/12 |
  | noicom | 5/5 |
  | settings | 9/9 |
  | console | 5/5 |
  | ui | 6/6 |
  | input | 4/4 |
  | power | 3/3 |
  | tx | 32/32 |

- Logs: out/test_v25_full, plus out/test_v25_rerun for boot/api/console after the version strings 20261214v24 -> 20261215v01 in those tests and build_fw.sh. The image is identical, md5 unchanged.

**To check on the radio**
1. 630 m and 40 m power: the same as v24b_sh4 is expected.
2. `tx status`: the E13 / E14 / E67 classification, keep-alive gap max, longest monitor pass.
3. Two-tone and voice at the new level.
4. TX off from the screen.

## 2026-12-15 03:05 — 20261215v01 on the radio (ac356365, 899262672370, FPGA crc 1b367ea5)

Measurements: pad 50 dB, max hold.

| Band | Power | Analyzer | Output |
|---|---|---|---|
| 40 m | 10 % | -20.5 dBm | 0.89 W |
| 160 m | 10 % | -20.8 dBm | 0.83 W |
| 630 m | 10 % | -23.9 dBm | 0.41 W |
| 630 m | 100 % | -12.0 dBm | 6.3 W |

- Identical to the v24b_sh4 experiment.
- Tone, scope on narrow, cap2 steady: 0 Hz -81.2, opp -84.2, 2f -77.3, 3f -76.7, +3k -76.6, +4k5 -76.5 dBm, against the tone at -20.4. All ≤ -56 dBc.
- Two-tone (RBW 300):
  - tones -26.5 / -26.9 dBm;
  - IMD3 -58.0 / -55.3 dBm, i.e. -31.4 / -28.4 dBc per tone.
- Monitor pass: longest 14 ms, keep-alive gap max 52 ms (v24: 213 ms).
- First key: transient 0.002 FS, blank 20 ms.
- E67: "UNDERFLOW (E13/E14 not answered)". E13 at the enable = 034189f1, so DERR_A (bit 29) is clear at the port enable; E14 was not read. Low priority; the spectrum is clean.
- One `tx key 8 twotone` right after a 10 s key produced no RF and the console output was not captured; the retry worked. Watch for it.
- TX enable is OFF. The radio stays on 20261215v01 for the morning tests: buttons, whistle, speech.

## 2026-12-15 06:55 — 20261215v01 whistle (owner, mic PTT, 10 %, USB 7.074, TX scope on narrow)

- cap2 steady: whistle peak -20.8 dBm (about 0.83 W PEP).
  - 0 Hz -71..-74 dBm (≤ -50 dBc);
  - opposite sideband -79..-82 dBm (≤ -58 dBc);
  - 2f/3f -70.6..-76.8 dBm;
  - +3k -71..-77 dBm;
  - +4k5 -71.4..-75.7 dBm.
  - v22 whistle: about -40 dBc at +4.5k. Now ≤ -50 dBc.
- Limiter max reduction -15.2 dB; mod. input RMS -10.2 dBFS; codec peak after the blank 0.394.
- Mic PTT key-up transient 0.587 FS, yet the adaptive blank used 20 ms. Check whether this transient reaches the RF (the cap2 steady excludes key edges).

## 2026-12-15 07:10 — mic PTT release thump (v01)

- The owner sees the power meter jump to max on PTT release.
- Siglent, max hold, ±10 kHz, RBW 300, 3 silent PTT press/release cycles:
  - in-band burst -39 dBm at 7.07425 MHz (about 250 Hz audio);
  - -44 dBm at 7.074 / 7.076 MHz;
  - outside ±3 kHz still at the floor, -87 dBm.
  - It is a real in-band thump (about -18 dB re full PEP), not splatter.
- Press transient 0.047 FS: fine.
- Gate detector -45.4 dBFS against threshold -50, so the gate is open on silence.
- Fix ordered in v02: a TX audio lookahead delay, so the release ramp covers the PTT-line click.

## 2026-12-15 07:20 — v01 speech (owner, mic PTT, 10 %)

Siglent, max hold over the whole session, edges included, RBW 300.

- Peak -22.0 dBm.
- -40 dBc flat from +3 to +6 kHz: -61.8..-64.3 dBm.
- Lower side: -61.9 at -1.5 kHz below the carrier, -65.2 at -2k, -67.9 at -4k.
- Worse than v20 speech (about -60 dB at 3k) and than the v01 steady whistle (≤ -50 dBc).
- Limiter max reduction -22.4 dB, codec peak 0.887, ALC ceiling acted (-0.02 dB).
- Suspects: the v01 DAC headroom (4.2 dB) against the SSB filter overshoot, codec near clipping, ALC.
- Sent to the v02 agent with a ≤ -55 dBc target.
- TX enable OFF.

## 2026-12-15 — 20261215v02 built (not on the radio)

- **Image:** out/fw/OPEN705_20261215v02.FWM
  - md5: see the report
  - source: 4f3b0c567e11, EEP_WRITE_ENABLE=0
- **IF-DSP:** 25C (dsp_trxconv), 122768 bytes, crc32 a1a8a965. The dsp_trx variant is 25D. 25A stays as delivered.
- **FPGA:** OWN18T 1b367ea5, unchanged.
- **Tests:**
  - fw suites all PASS (out/test_v02_full3): boot 6, api 8, rx 12, noicom 5, settings 9, console 5, ui 6, input 4, power 3, tx 32/32.
  - IF-DSP check: 125/125 (out/ifdsp/check_v02b.log), with the new txcheck group v02.

### MULTI (owner, radio v01)

- **Pop-up:** only a MULTI push opens it. A turn with it closed tunes the VFO by the MULTI step:
  - MENU > Receiver > MULTI step: Auto = 10 x the VFO step (at most 1 MHz), or 1 / 5 / 10 / 100 kHz; key "mstep"; RAM/settings.
  - It snaps to that grid and uses the dial's tuning path (rad_set_freq).
  - List screens keep select.
- **Time-out:** it is now checked in every main-loop pass in rad_ui_input, not only in the overlay draw. Any zero turn no longer counts as activity.
  - Counters: the console `scope ui` line "MULTI pop-up ... opened/closed/(by the 10 s time-out)/activity".
  - Root cause on the radio: NOT reproduced in the emulator. The new fw-input test (SCOPE, scope frames flowing, main dial and AF knob turned, key polls) closes the pop-up exactly 10 s after the last MULTI.
  - Most likely v01's "a turn reopens it, every turn restarts the 10 s".
  - To confirm on the radio: open with a push, wait 11 s, then `scope ui` should show a time-out of 1.

### Mic-PTT release thump (radio v01: -39 dBm in band, ~0.1 W PEP)

- **IF-DSP 25C:** a 20 ms delay line (MDL_N 960 frames, 0xB7100..0xB74BF) on the mic term after the gate/EQ/gain/blank, in front of the mic-release mute.
  - The mute (8 ms S-ramp) acts on the delayed signal. It is 0 for the first 20 ms of a key, then a 5 ms rise.
  - Voice latency +20 ms.
- **fw:** the 7E 07 bit-1 word is now sent from the 1 kHz interrupt; v01 sent it from the main loop, up to a pass or longer later.
  - It is not sent while the main loop is in a link transfer, a reply waits, or the main loop itself is deciding (rm_busy + barrier).
  - fw-tx/mic_relmute measures it 1.1 ms after the line release (test limit tightened from 8 to 3 ms).
- **txcheck v02:** a near full-scale click with the mute word 3 ms and 10 ms after it gives an output of exactly 0 around the click (without the word: -6.6 dB re PEP).
- **Gate default threshold:** -40 dBFS (was -50). The radio's silent-mic detector read -45.4 dBFS, so the gate stood open on hum.

### Speech splatter (radio v01: -40 dBc flat at +3..+6 kHz)

- The IF-DSP output does NOT show it. txcheck v02 used hot speech-like input: codec peaks -1 / -6 dBFS, harmonics plus fricative bursts, key-up included, max |z| at the SSB ceiling.
  - Every 2048-frame window is ≤ -66 dBc beyond ±3 kHz.
- So the cause is after the DSP. The DAC clip is not it: 4.2 dB above the ceiling.
- Likely the +12 dB DAC level of v01 overdriving the analog chain ahead of the APC. The v01 steady tone floor was also 5 dB worse than v23 (-56 vs -61 dBc).
- **Fix:** 7E 05 adds 12 dB from 1.6 MHz up (TX_ATT_HF_DB). HF is back to the v24 DAC level, while 630 m/LF keeps the ICOM-level drive. On HF the APC sets the power either way.
- **Radio checks for v02:**
  - 40 m 10 % power is unchanged at about 0.8-0.9 W;
  - speech ≤ -55 dBc beyond ±3 kHz;
  - the tone floor is back to about -61 dBc;
  - 630 m 10 % is still about 0.4 W.

## 2026-12-15 08:05 — 20261215v02 on the radio (2657518979, 4f3b0c567e11, IF-DSP 25C)

- Power at 10 %: 40 m 0.74 W, 160 m 0.68 W, 630 m 0.42 W.
- Tone, cap2 steady: ≤ -56.7 dBc (0 Hz -81.5, opp -84.5, +3k -78.2, +4k5 -77.9; tone at -21.2).
- Silent mic-PTT cycles, 3 of them:
  - burst -48.2 dBm at about 230 Hz audio (v01: -39), about -27 dBc;
  - the owner still sees the meter jump;
  - gate closed on silence (thr -40, det -66, gain -15 dB).
- 3D waterfall turns yellow/red on PTT: the TX scale is not applied in 3D.
- Both items ordered for v03: DSP detection of the PTT-line transient ahead of the 20 ms lookahead; TX scale in 3D.

## 2026-12-15 08:20 — v02 speech + IMD vs power

**Speech** (owner, mic PTT, 10 %; max hold ±10 kHz, RBW 300):
- peak -21.6 dBm;
- outside the passband -54.8..-63.6 dBm out to ±10 kHz, i.e. -33..-42 dBc. No better than v01.

**Two-tone IMD3 against power:**

| Power | IMD3 per tone |
|---|---|
| 10 % | -29.5 dBc |
| 25 % | -29.4 dBc |
| 50 % | -30.4 dBc |
| 100 % | -28.6 dBc |

- Constant from 0.2 W to 8 W PEP, while IMD5 rises from about -38 to -33 dBc.
- The DSP sim is clean (-153 dBc).
- Hypothesis: the APC loop follows the SSB envelope, or a fixed-level stage before the APC is overdriven. Read-only analysis started.

**Other:**
- MULTI works on the radio. The owner wants the pop-up to time out after 1-2 s; added to v03 at 1.5 s.
- TX enable OFF.

## 2026-12-15 08:45 — IMD localisation (v02)

- Two-tone at 50 %:

  | Frequency | IMD3 per tone |
  |---|---|
  | 1.59 MHz | -29.9 / -28.0 dBc |
  | 1.61 MHz | -28.6 / -30.8 dBc |
  | 1.84 MHz | -32.7 / -30.8 dBc |
  | 7.074 MHz | -31.6 / -30.8 dBc |
  | 14.1 MHz | -32.4 / -31.0 dBc |
  | 28.5 MHz | -27.7 / -27.4 dBc |

- The 12 dB DAC step at 1.6 MHz does not change IMD, so the distortion sits after the ALCV gain point (the DRV amp in the TX DAC block, or the PA).
- Tone vs two-tone at 10 / 100 %: equal PEP, so the APC holds PEP at the set point. Po and ALC in `tx status` read stale during a key and are not usable.
- Stock reference:
  - AB4OJ IC-705 lab test (Table 21, 700 + 1700 Hz, 10 W PEP): IMD3 -34 dBc at 3.6 MHz, -35 at 14.1, -31 at 28.1; at 14.1 MHz with 5 W PEP, -44 dBc.
  - ARRL review: -40 dB re PEP, HF typical (that is -34 dBc per tone).
  - Ours is 3-6 dB worse at the rating and much worse at low power.
- Hypothesis: stock SSB runs with drive below the APC ceiling; ours always compresses at the APC set point.
- Test command `tx att` ordered in v03.

## 2026-12-15 — 20261215v03 build (fork agent; not on the radio yet)

Start: 20261215v02 (4f3b0c567e11, IF-DSP 25C).

1. **Mic-PTT release thump.** Radio v02: -48.2 dBm burst, about -27 dBc.
   - Detection path (fw/rtcore/tx.c):
     - MICPTT is P5_5 (SM p81: Q251 on the MIC conductor). It is read in the 1 kHz OSTM0 tick (tick.c -> tx_irq -> mic_irq), raw edge plus a 20 / 50 ms debounce.
     - The 7E 07 bit-1 mute is sent at the raw edge by relmute_do(1) from that tick.
     - The tick does not send while HSK0 is high (a reply or panorama frame waits), while tx_link_main is set (the main loop is inside link work), or while rm_busy / in_pump. In those cases it waits for relmute_poll() in the main loop pass.
     - With the TX scope on, panorama frames keep HSK0 high often, and a main-loop pass can last up to about 90 ms (UI draw). So the word can come well after the 20 ms delay line.
     - Contact bounce lifted the mute at the first pressed reading (v02).
   - fw fixes:
     - relmute_do(0) also runs from the UI's sample hook (tx_ka_hook, panel.c sample_hook, not while tx_link_main). Inside long draws, put() drains a waiting reply first.
     - The mute is lifted only after the line reads pressed for 20 ms (MIC_DEB_ON).
     - Latency instrumentation: `tx status` and the un-key log show "release mute N: latency max X ms, Y by the interrupt; PTT-step mutes ... (E68)".
   - IF-DSP 25E (dsp_trxconv) / 25F (dsp_trx), the PTT-step mute in tx.inc tx_pstep:
     - The detector is a 2-pole 10 Hz low pass of (raw mic - its 1 Hz DC). |y| >= 0.015 FS mutes the delayed mic term with the existing 8 ms ramp (tx_mmute: MMUTE or PSM).
     - Held until |y| < 0.0075 for 100 ms, or until the fw lifts its own mute.
     - Armed only after the start-of-key blank, once a 2-pole 10 Hz low pass of the raw sample moved < 0.004 in 10 ms. A key-up bias still decaying is not taken for a step.
     - The mic delay line went from 20 to 30 ms (MDL_N 1440) to give the detector its time.
     - Readback E68 = 0x80000000 | peak x 1000 << 16 | trips.
2. **3D waterfall during TX** (fw/app):
   - Each 3D history row keeps the floor it was pushed with (view.c h3fl). Before, every redraw painted the receive rows on the transmit scale and later the transmit rows on the receive one.
   - The transmit scale's peak reference is at least bin 237, the SSB PEP ceiling (input.c scope_prepare). A silent key is no longer scaled up to 10 dB under the top.
   - scope_3d samples the input / keep-alive hook every 2nd row (was every 8th).
3. **MULTI pop-up time-out 1.5 s** (MPOP_IDLE_MS; owner: 1-2 s).
4. **`tx att <0..30>`** (coordinator, IMD test): digital transmit attenuation on top of the DAC headroom.
   - The 7E 05 00 LL at the key-up = 2 / 10 (AM) + 12 (HF) + att, capped at 60. RAM only, from the next key.
   - Shown in `tx status` ("debug attenuation (tx att) N dB, 7E 05 00 LL of the last key M dB") and in `tx help`.

**Results**
- Image: out/fw/OPEN705_20261215v03.FWM, md5 054478132a063cf18cec1f2531347b6e, source f224f9028840, EEP_WRITE_ENABLE=0.
- IF-DSP:
  - 25E (dsp_trxconv, built in): 123644 bytes, crc32 0d75a902.
  - 25F (dsp_trx): crc32 74c5b866.
  - FPGA unchanged (OWN18T 1b367ea5).
- IF-DSP check: 126/126 (out/ifdsp/check_v03.log). It includes the new txcheck group v03 (10 checks) and updated v02 / switch / gate (30 ms line).
- v03 sim results:
  - Release steps of -1 / -14 / -20 dBFS with the fw word 50 / 100 / 200 ms late or never: <= -97 dB re the ceiling.
  - Hot speech -1 / -6 dBFS with 60 Hz pops, and a -10 dBFS 100 Hz fundamental: no trip (detector peak <= 0.009 against the 0.015 threshold).
  - A lone step: the term comes back.
- fw suites (out/test_v03_full2): boot 6, api 8, rx 12, settings 9, console 5, ui 6, input 4, power 3, tx 34/34 (new: txscope3d, txatt; mic_relmute + bounce / latency / E68).
- noicom 5/5 re-run after its allow-list constant (out/test_v03_noicom.log; the image is unchanged).
- Test changes, with reasons:
  - fw-tx txscope: monitor pass bound 50 -> 60 ms. It moves with the application's scope drawing: 53..55 ms on v03, 78 ms with the v02 transmit scale on the same build. The radio read 14 ms on v01.
  - fw-input: 1.5 s time-out timings.
  - txcheck v02 #2: without the word the click is now muted too.
- On the radio, check:
  - silent PTT press / release with max hold (thump gone?), and `tx status` "release mute N: latency max ...; PTT-step mutes ..." (E68 trips / peak);
  - speech: no false PTT-step mutes (E68 trips 0 while talking);
  - 3D keyed;
  - MULTI pop-up closes after 1.5 s;
  - `tx att`.

## 2026-12-15 10:00 — v03 on the radio: transmit IMD settled; the real problem is TX sample glitches

- v03 installed (054478132a, f224f9028840, IF-DSP 25E).
- `tx att` sweep at 100 / 50 / 10 %, att 0 / 6 / 12 / 18, max hold: IMD3 about -26..-39 dBc, noisy.
- Steady max hold (window mid-key) at 100 % att0: upper IMD3 up to -23 dBc. Unstable.
- **Zero span, RBW 100, 2 s:**
  - IMD3 is mostly at -51 dBm, i.e. -34 dBc per tone. That matches stock (AB4OJ -35 dBc at 14.1 MHz).
  - Spikes to -46 dBm about every 0.2 s.
- **Zero span at +7 kHz, RBW 300, points above -75 dBm out of 751:**

  | TX scope | Two-tone | Tone | Max |
  |---|---|---|---|
  | on | 64 | 45 | -44 dBm (about -33 dBc re PEP) |
  | off | 17 | 11 | -48..-50 dBm |

- These broadband glitches are the speech splatter and the max-hold IMD.
- E67: frame gap 6422 cycles, UNDERFLOW. It is real.
- v04 ordered: on-chip underflow counters, a structural TX output buffering fix, a sim jitter test.
- The PA and the APC are not the problem; the power-control strategy stays.

## 2026-12-15 10:30 — owner feedback on v03

- 3D TX colours: fixed.
- MULTI pop-up timeout of 1.5 s: works.
- 3D needs real perspective; sent to v04.
- **SAFETY:** an accidental touch on the small TX button started TUNE, the owner could not stop it, and had to power off. v04 top priority:
  - every stop path ends TUNE/TX;
  - a hard TUNE timeout;
  - the CALL key as MOX;
  - bigger touch targets, TUNE on a long press;
  - tests.
- Release meter jump: the analyzer caught -24.5 dBm at about 250 Hz, but this is unclear (the session may have included speech). A clean retest with CALL keying is pending.
- After the power cycle: v03 is running, TX enable is off.

## 2026-12-15 — 20261215v04 build (agent; not on the radio)

### 1. SPORT2 A underflow → IF-DSP 25G (dsp_trxconv) / 25H (dsp_trx)

**Root cause.** The transmit path was just-in-time with zero margin. Each frame's two DFX_TXIF words went into the 2-word hardware buffer only at the end of that frame's tx_sample (tz_w), with nothing queued ahead. The sim shows the ring and the buffer both empty about 56 000 times per 0.9 s key, i.e. at every frame. On the chip, which runs about 10–25 % slower (E67 gap 6422 against 5550–5925 cycles in the sim), the frames with a link reply, a panorama slice or a long sample crossed the SPORT's slot. SPORT2 A then repeated a word (DERR_A), which gave the broadband spikes at about 15/s with the scope on and about 6/s with it off.

The sim does not reproduce DERR_A. Its SPORT model has more slack than the chip, and even the old design gave 0 wrong words under the new `--stall` model. The sim evidence is therefore the margin counter, not a failing output.

**Fix.**
- The 7-word shift queue became a 16-word ring.
- Every key queues 2 extra zero frames, adding 41.7 µs of latency. The SPORT then always has the next frame in its buffer and one more in the ring.
- While transmitting, tq_flush also runs at tx_run (the start of each frame's transmit work) and after the panorama slice (sc_worktx). The receive path and the main loop are those of 25E (the budget groups pass).

**Instrumentation** (`tx status` line "SPORT2 A slack"):

| Debug word | Content |
|---|---|
| E69 | refill gaps over 80 % of a frame, plus the main-loop PHASE at the last one and at the longest gap |
| E6A | longest refill gap, in cycles |
| E6B | longest frame pass, in cycles |
| E6C | frame passes over 80 % and over 100 % of a frame |
| E6D | ring+buffer-empty count and the fewest words left in the ring |

PHASE values: 1 = the frame (from tx_run to the slice), 5 = the panorama slice, 6 = after it. `tx status` reads E69..E6D on demand. In the keyed monitor batch, 5 more link reads raised fw-tx/txscope's monitor pass from <= 60 to 84 ms in the emulator, so they are not in the batch.

**Tests** — cosim group `txpoll`:
- Setup: the fw's real link traffic while keyed (a debug word every 2 ms, E0000012 + the word-00 refresh every 200 ms), panorama off / 48 kHz / wide 100 kHz.
- New sharc_run `--stall P:MAX` freezes the core at random points while the SPORTs run on; scripted with `stall on` / `stall off`.
- Results:

  | Case | Words differing from the unpolled key | Ring+buffer empty | Fewest words left | Longest refill gap |
  |---|---|---|---|---|
  | unstalled (all three scopes) | 0 | 0 | 4 | 1704–1714 cycles |
  | stalled up to 30 % of a frame (6:1536) | 0 | 0 | 4 | 4200–4237 cycles |
  | stalled up to 60 % (6:3000) | 0 | 0 | 2 | 6722 cycles |

- Without the prefill: ring+buffer empty on every frame (56 224) and 0 words left — the zero-margin state.
- Sustained stalls of 44 % or more of the core time break both designs (the core no longer keeps up, the receive side overflows too).

**Must confirm on the radio:**
- spikes at +7 kHz in zero span (v03: 64/751 with the scope on, 17/751 with it off);
- the slack line: refill gaps 0, ring+buffer empty 0, fewest words 4;
- E67 bit 31 clear.

### 2. TX safety (owner, radio v03: a TUNE started by an accidental touch could not be stopped; the radio had to be switched off)

**Stop rules.**
- Any of these stops a transmission (MOX, TUNE, CW break-in):
  - a touch anywhere;
  - any panel key — the press that stops does nothing else;
  - the POWER key — the RT-core itself un-keys on the press (`tx_power_key`);
  - a mic PTT press or release.
- Exception: a touch does not stop mic-PTT voice.
- A stop is PTT off, repeated as TX_ABORT every 200 ms until the RT-core reports the transmission off.
- The lease heartbeat goes only while the application wants the transmission. Before, it ran while the state was ON, so a stop that did not arrive kept the carrier on indefinitely. This is the likely root cause.

**Other changes.**
- TUNE is limited to 10 s in the RT-core whatever keyed it. The touch path had the 180 s voice time-out.
- TUNE from the touch screen needs a 1 s hold. The TX key is now 50 px wide in the top-right corner, was 44 px.
- CALL (KI1 code 3, bit 5, EV 0x15) = MOX.
- docs/UI_PHYSICAL_KEYS.md is updated.
- Test fw-tx/tune_stop: every stop action stops within 0.5 s (0.000 s in the emulator), the 10 s limit, CALL toggles MOX, keys are serviced while keyed. fw-tx/app is updated for the 1 s hold.

### 3. 3D waterfall perspective (owner)

- A vanishing point: each row is centred and narrows to 50 % of the width at the back (a trapezoid).
- Row spacing shrinks by 0.93 per row (was 0.95).
- Older rows dim to 9/16.
- The per-row floor and the every-2nd-row servicing are kept.
- Goldens updated: the 3D ones, plus every screen showing the TX key, now 50 px.
- scope_3d_multi frame_us_max 24133 µs.

### v04 final (agent)

- **Image:** out/fw/OPEN705_20261215v04.FWM, md5 33b41829b7ff250ec8d6b53d88d4f18d, EEP_WRITE_ENABLE=0.
- **IF-DSP 25G:** 124676 bytes, crc32 329be144. FPGA unchanged (OWN18T 1b367ea5).
- **IF-DSP check:** 127/127.
  - New: cosim txpoll.
  - txcheck limiter / eq compare the tone stream from word 4 on (TQ_SHIFT: the prefill).
  - The 7E 04 "frame clock seen" bit is now P18_NW > 2: the 2 words a clock-less SPORT4 still holds set LK_TMRALIVE. With the 25G code size, cosim hsk1 dsp_trxconv "no frame clock" read the bit too early.
- **fw suites:**

  | Suite | Result |
  |---|---|
  | boot | 6/6 |
  | api | 8/8 |
  | rx | 12/12 |
  | noicom | 5/5 |
  | settings | 9/9 |
  | console | 5/5 |
  | ui | 6/6 |
  | input | 4/4 |
  | power | 3/3 |
  | tx | 35/35 (new tune_stop) |

  Logs: out/test_v04_full/, out/ifdsp/check_v04.log.

## 2026-12-15 13:00 — v04 on the radio (33b41829, 56b236e95971, IF-DSP 25G)

- SPORT2 A slack: 0 gaps, 0 empty, fewest words left 12, longest frame pass 4057 cycles. E67 clear. Underflow FIXED.
- Spikes remain, at +7 kHz in zero span:

  | Condition | Spikes |
  |---|---|
  | twotone | 91/751 |
  | tone | 72/751 |
  | tone, scope off | 61 |
  | tone, + app pause | 56 |
  | tone, + panel off | 58 |

- They come EXACTLY every 200 ms (75 points), last about 16 ms each, and peak at -41.6 dBm (about -30 dBc re PEP).
- So the cause is not the TX scope, the UI or the panel poll, and not underflow. Hunting the 5 Hz source (read-only analysis started).

## 2026-12-15 — 20261215v05 on the radio (a3823d4f, source 7b5ec81eefae, IF-DSP 25G)

- **Meter at full scale after every TX (owner: CALL and mic PTT, even silent).**
  - Siglent max hold: no RF at release (-84 dBm over +-10 kHz).
  - Cause: tx_poll sent the first TX EV_METER before EV_TX_STATE 2. The app took it (s_raw 0, dbm_x10 0) as an S reading of 0 dBm, so the hidden S needle went to full scale and was shown at release.
  - Fix in tx.c: state first, and the TX meter only after sent_st == 2.
  - Fix in app radio.c: a TX record is never an S reading.
  - Fix in rx.c: a 300 ms settle window after give_back (no meter, squelch or PAVG; PV restart).
  - New test: fw-tx/meter_release.
- **Voice-mode 200 ms bursts.**
  - v04, zero span at +7 kHz, RBW 300: USB tone gave 16 ms bursts every 200 ms, max -53 dBm (~-30 dBc). TUNE showed only ~5 ms clicks, max -62.6 dBm.
  - Cause: the 21-word monitor batch.
  - v05 change: the batch is off while keyed by default (`tx mon on` enables it). New `tx refresh <50..600 ms>`.
  - On the radio after the change: USB tone gives ~5 ms clicks at -58..-61 dBm (same as TUNE). With `tx refresh 600` they come every 600 ms, so the residue is the word-00 refresh / E0000012 read. That fix goes to an agent (IF-DSP 25H, v06).
- **fw suites:** all pass, fw-tx 37/37, including meter_release and mon_default. Log: out/test_v05_full/.
- **Known:** with `tx mon on`, the first RX reading after TX comes ~120 ms after OFF (diagnostic mode only).
- **Owner check, v05:** no meter peak at release after mic PTT or CALL.

### 2026-12-15 evening — residual clicks (v05 radio, TUNE, `tx refresh 600`, zero span +7 kHz, RBW 300, threshold -75 dBm)

- **The click is intermittent.** 4 sweeps of 2 s each: plain 3 clicks, with `tx status` 2, with `tx status` 0, plain 1. Clicks only fall on the 600 ms refresh grid.
- **Debug reads alone do not click.** The 5 E69..E6D reads of `tx status` add no click off the grid.
- **Agent (IF-DSP 25I):**
  - The cosim group `txw00` shows TX output bit-identical with the refresh and E0000012 reads.
  - 25I makes an identical word 00 a keep-alive only (no tx_recalc).
  - IF-DSP check 128/128; v06 (8b40d416…) fw suites all pass.
  - The click source on the radio is still open. Compare 25G and 25I on the radio.

## 2026-12-15 — 20261215v06 on the radio (c81b8a6d, source 4a024699b073, IF-DSP 25I)

- **Contents:**
  - unmuted start, AF 51 (0x33, the stock value); bootmute default 0, owner decision;
  - splash until RX RUNNING, HELD or FAILED, or a 20 s timeout;
  - IF-DSP 25I: an identical word 00 acts only as a keep-alive.
- **fw suites:** 99/99 (boot 7, api 8, rx 14, noicom 5, settings 9, console 5, ui 6, input 4, power 4, tx 37). Log: out/test_v06_final/.
- **On the radio:** RX running, AF 51, not muted.
- **Clicks** (zero span +7 kHz, RBW 300, > -75 dBm):
  - TUNE: none (v05 had ~5 ms clicks on the refresh grid).
  - USB tone: still ~5 ms clicks every 200 ms, max -55..-62 dBm (3 sweeps). This residue is voice-mode specific.
- TX enable off after the test.

## 2026-12-15 — release v06 packages: package A does NOT fit

- `REL_VERSION=20261215v06` was built into out/release/20261215v06. The release test gives 16/19.
- **Package B is too large:** 1126016 B, more than ICOM's aux_len 0x110000 (1114112 B), because fw v06 is 862 KB.
- **Effect:** mkrelease writes range 2 = 0x100000..0x21FFFF (34 blocks, main_len 0x220000). ICOM's updater was only verified with 0x210000/0x110000 (33 blocks), so package A v06 must **not** go to the radio.
- **Fix needed:** shrink package B below 0x110000 (compression, or a package A variant without the duplicate bootloader in the bundle).
- **Fixed (same day, rebuild):** firmware-main + sub-CPU stored LZSS-compressed in the bundle (installer decodes them, `PKG_T_LZSS`); package B 867808 B, margin 246304 B below 0x110000; package A always 0x210000/0x100000/0x110000 (33 blocks); mkrelease refuses a bigger package B (size rule). New md5s: A `b0dc401b…`, B `5f8b6ddf…`, _UPD_WITH_BL03 `399affe5…`. Release test 23/23, rel-policy 123/123. The installer change has not run on :8099 yet (T1 + T5b needed before the radio). Details: docs/RELEASE_PACKAGES.md "Release 20261215v06", "Size rule".
- **What went to the SD card:** v17 package A (e75c98c1…, sha256 53b7afad…) as \IC-705\OPEN705_20261213v17.dat. After the ICOM update, v06 is installed with fwinst.
- The release test also misses `_UPD_WITH_BL03.dat` (BL_VARIANT=1 not built).
- **SD card, at the owner's request:**
  - \recovery.dat is now ICOM 705E141.dat (sha256 707d4010…, 12279020 B, verified on the card).
  - The old recovery.dat was identical to DIAG08N.FWM (sha256 400ac828…), so nothing was lost.
  - The radio was left in the bootloader menu for Restore ICOM (item 3).

## 2026-12-15 evening — Restore ICOM on the radio (bootloader 0.2) — DONE after one rerun

- **First run** (owner, bootloader menu item 3, \recovery.dat = 705E141.dat):
  - Steps 1-6 ok.
  - Step 7 failed at block 0x010000 with "verify (XIP) mismatch" (5 tries). This is the known 0.2 stale-XIP-line bug; the dummy read in enter_manual is at 0x010000.
- **Check through the console** (XIP sha256 after reading 0x810000 to evict the line):
  - Block 0x000000 = 8c55e7f4… and 0x010000 = edf018ed…, both equal to the emulator's 1.41 end state (out/release_test/flash_after_restore141.bin).
  - 0x020000 was still ours.
- **Rerun** `restoreicom /recovery.dat YES-RESTORE-ICOM` from the console: completed, the radio reset into ICOM. The owner confirms that ICOM 1.41 starts; USB now shows Icom IC-705 13007734.
- **Lesson:** Restore ICOM from bootloader 0.2 on this radio fails at 0x010000 the first time. Rerun it (the block is then identical and skipped), or blupdate to 0.3 first.
- **Release v06 rebuilt by an agent:**
  - The installer stores FWM and sub LZSS-compressed; package B is 867808 B (margin 246304 B).
  - Size rule hard error; package A is always 0x210000/0x110000 (33 blocks).
  - Release test 23/23, rel-policy 123/123.
  - The installer has NOT run on the target CPU yet: it needs T1/T5b on :8099 before use. So the owner updates with package A **v17** (already on the card); v06 goes on afterwards with fwinst.

## 2026-12-15 — 20261215v07 (emulator only, not on the radio)
- The project name is written in lower case, as the owner asked: the splash shows `open705`, and the log, `ver` and console
  banner print `open705 20261215v07` / `open705 fw 20261215v07 ...`. Docs and tools were changed too. Bootloader 0.3 (svc/),
  installer (inst/) and diagnostics 0.7 (diag/) still say `Open705`: they are released, tested images, and editing them would
  change their build ids.
- The owner asked to remove the MUTE key from the main page. MAIN now has 5 keys (MENU BAND MODE FILTER SCOPE, 91-92 px each).
  Mute is still on the FUNCTION tiles, the QUICK list and the menu. The old hold action `knob.next` is still on the knob label
  (tap) and the AF/RF/SQL knob push. ANALOG, DUAL and SCOPE never had MUTE. The goldens main, main_needle, main_night,
  popup_af and mpop_main were regenerated; the only difference is the key row.
- New console command `rx mute on|off` (speaker mute through the RT-core; the app's MUTE state does not change). It is listed in
  `help` and tested in fw-console.

## 2026-12-15 night — M2 gate session (radio v06, sub 2.11, Siglent SVA1032X through the 50 dB pad; TUNE carrier)

The radio was installed again after the stock round trip:
- bootloader 0.3 (written by ICOM's updater from package A v17);
- the v17 installer failed: stale XIP line at 0x010000 after fl_probe; agent analysis: no fl_xip_refresh in check_radio;
- then `fwinstall DIAG08U` → `subflash diag` (2.11 O705D1211D01, 67 blocks, boot block unchanged) → `fwinstall` v06.

Log: out/radio2/subflash_2026-12-15_night.txt.

- **10 %, 13 bands** (out/m2_session_bands.txt), 1.85 … 432.2 MHz:
  - carrier -20.8 … -22.0 dBm, ≈ 0.8 W, ±0.6 dB over all bands;
  - H2 and H3 at the analyzer floor, ≤ -58 dBc;
  - frequency within one 133 Hz bin; -1.9 kHz at 432 MHz = the known ≈ -4.3 ppm reference offset.
- **Power steps at 7.1 MHz** (out/m2_session_power.txt; dBm behind the pad, +50 dB):

  | Setting | Level | Power |
  |---|---|---|
  | 1 % | -30.3 dBm | 0.09 W |
  | 5 % | -24.3 dBm | 0.37 W |
  | 10 % | -20.9 dBm | 0.81 W |
  | 25 % | -16.7 dBm | 2.1 W |
  | 50 % | -13.7 dBm | 4.3 W |
  | 75 % | -12.0 dBm | 6.3 W |
  | 100 % | -10.5 dBm | 8.9 W |

  The steps are monotonic. Full power is 8.9 W into the pad; check the pad's exact loss before calling it low.
- **Harmonics at 100 %:**

  | Band | H2 | H3 |
  |---|---|---|
  | 1.85 MHz | -63.3 dBc | -72.5 dBc |
  | 3.6 MHz | ≤ -73 dBc | ≤ -73 dBc |
  | 7.1 MHz | -68.1 dBc | -72.4 dBc |
  | 14.1 MHz | ≤ -71 dBc | ≤ -71 dBc |
  | 21.1 MHz | -70.3 dBc | ≤ -72 dBc |
  | 28.5 MHz | -66.8 dBc | ≤ -72 dBc |
  | 50.1 MHz | -67.7 dBc | ≤ -70 dBc |
  | **144.3 MHz** | **-60.2 dBc** | ≤ -71 dBc |
  | 432.2 MHz | -67.1 dBc | -65.6 dBc |

  All meet the HF limit (-50 dBc). At 144 MHz, H2 -60 dBc sits under ICOM's VHF spec (-63 dBc as we read it); compare with stock firmware before treating it as ours (the LPF is analog).
- **Still open for the M2 gate:**
  - voice-mode 200 ms clicks, -34…-45 dBc peak (agent working on it);
  - time-out and refusal checks: emulator fw-tx covers them; the radio checks are pending;
  - the S-meter PAVG floor on 144/432 reads 13/8 dB high (owner report; the fix goes to the M3-B rx.c agent).
- **Radio refusal and limit checks:**
  - With TX enable off, `tx key 2 tone` and `tx tune 2` are refused ("ARM refused: TX not enabled"). Max hold at 7.1 MHz stays at -83 dBm, so no RF.
  - `tx tune 10` at 1 %: the carrier dropped by itself. The zero-span sweep began ~2.5 s after the key and saw 8.0 s of carrier, so the whole key was ≈ 10 s, as the TUNE 10 s limit says.

## 2026-12-16 night — M3 digital modes in fw: emulator results (fw/dg, private image out/m3c/fw_m3c.fwm c1a5ef5c…)

fw-digi runs at CYC_PER_INSN=2 (192 MIPS virtual), with MMU and D-cache on. **12/12 PASS:**

| Test | Result |
|---|---|
| interface | pass |
| ft8 | texts, SNR, dt and frequency equal to the host decoder; ~330 ms CPU per 15 s period, slice ≤ 8 ms |
| fault | pass |
| servo | +1.5 s clock error found and corrected through TIME_SET DECODES |
| lost | ring overrun and gaps: no time jump |
| ft4 | ~800 ms per 7.5 s |
| wspr | pass |
| jt4 | pass |
| pi4 | pass |
| cw | 89 % / 86 % of the host's words |
| q65 | all 13 77-bit message types equal to the host; the test runs with `dg_servo(0)` |
| soak | 41 FT8 periods, 360 decodes, 0 skipped, 0 faults, 0 time jumps |

- The earlier q65 dt "error" was the servo. The q65m fixtures are generated +0.2 s late, and the servo read that as a clock error. The library is fine: host test digi/test/test_q65_cont.c (199 checks) and all digi host tests are green.
- **Open for the radio:**
  - IQ over SSIF5 (M3-B), Q sign, justification;
  - CPU with PMU;
  - 30 min off-air FT8 on 7.074 against PSKReporter.
- **2026-12-16 night: v07 on the radio** (017b5f09, source e0c3758e9d53, bootloader 0.3 (300)):
  - "open705" spelling; MUTE key removed from MAIN; console `rx mute on|off`.
  - The speaker is muted through the console for the night (the night rule), tuned to 8.000 MHz CW.

## 2026-12-16 night — voice-mode clicks FIXED on the radio (IF-DSP 25K, fw 20261216v01 60db7507 = click2 image)

- **Cause** (agent, `txslow` cosim): SPORT2 channel B (the speaker) was fed just in time. A link reply delayed the frame, and on silicon (~2x the model's cycles) B ran empty. With FS_BOTH that suppresses the whole SPORT2 frame, so one zero sample went into DFX_TXIF and made the click.
- **Fix in 25K:** speaker prefill plus a 16-word ring plus an immediate flush. E67 bit 30 = DERR_B. IF-DSP check 129/129; fw-tx 37/37, rx 15/15, noicom 5/5.
- **Radio**, zero span at +7 kHz, RBW 300, threshold -75 dBm: USB tone ×2, two-tone, TUNE, and even `tx mon on` (16 ms bursts in v04) give **0 points**, max -85.8 … -86.9 dBm.
- **Max hold** over a 9 s tone key: tone -21.2 dBm; +6 kHz -87.4 dBm, -7 kHz -86.8 dBm. Splatter is ≤ -66 dBc at the analyzer floor (v06: -76 dBm max hold, clicks -34…-45 dBc peak).
- **tx status:** fewest words left 5 (was 12 in v04), ring and buffer never empty, E67 raw 0000171d (DERR clear).
- **First MMU run on silicon:**
  - "mmu: flat map on, D-cache on …, SCTLR 28c5187d, 462 us"; `digi selftest` OK, FFT 1024 NEON in 1854 us (emulator 925 us).
  - No faults; the radio runs normally.
- **M2 gate:** the clicks were the last open item; with them fixed the M2 gate is **closed**.
- **First IQ on silicon** (60db7507, 7.074 USB, `digi ft8`):
  - UTC from the RTC is right (RX8130 holds UTC; 87 reads, 0 failed).
  - IQ stream opens at 96000 words/s, but **every second set is lost** (DMA overruns 317/634).
  - **No deframer lock and level -200 dBFS**: the words are zero or the SSIF5 format is wrong. Sent to M3-B together with a request for `iq dump`/`iq raw`. No decodes yet.
- **IQ on silicon, image e (m3b, 51248bc4):**
  - DCX_FMT = P7_10 = **SSIRxD3** (not SSIF5); now SSIF3 on DMA ch8.
  - On silicon a DMA register-set switch does not set CHSTAT.END; completion is now detected from SR toggling.
  - Result: 96000 words/s, **0 lost**, kind-1 ends every 50 ms.
  - The data is real (headers `a57fNN00` every 8 words, samples), but the deframer has no lock yet: layout or justification mismatch, with M3-B.

## 2026-12-16 night — integrated tree trial (20261216v01, all of M2 fix, M3, M4; out/test_int1)

| Suite | Result |
|---|---|
| boot | 7/7 |
| api | 8/8 |
| rx | 15/15 |
| noicom | 5/5 |
| settings | 9/9 |
| console | 5/5 |
| ui | 7/7 |
| input | 4/4 |
| power | 4/4 |
| platform | 3/3 |
| ext | 8/8 |
| civ | 6/6 |
| usb2 | 4/4 |
| wlan | 8/8 |
| bt | 6/6 |
| **tx** | **37/38**: breakin_sweep CW spacing 56.4..60.7 ms, want 60 ± 3.5 |
| **iq** | **8/9**: tx_with_stream keep-alive gap 124 ms (want < 100), monitor pass 80 ms (want ≤ 60) |
| **digi** | **5/11**: M3-B's test rework is in progress |

The two timing regressions went to a main-loop budget agent.
- **IQ WORKS ON SILICON** (image h, m3b c2d2796e, IF-DSP 25M):
  - Cause of the bad layout: sp4_isr runs two frames back to back on silicon, and iq_tap wrote 4 words into SPORT6 B's 2-word buffer. Fix in 25M: an iqout ring (iq_put / iq_flush).
  - Radio results:
    - **lock YES**, LJ32, INFO 5a120000; 96000 words/s; seq gaps 0;
    - lost 1 set and 1 relock in ~90 s;
    - level -116 dBFS rms = receiver noise; DC 0.
  - After `tx tune 3`: pauses 1, epoch 2, lock again.
  - FT8 decoder runs: 7 periods, 0 skipped, 0 faults, slice ≤ 6.2 ms, decode ≈ 650 ms per period.
- **No off-air decode possible tonight:** the antenna port goes to the 50 dB pad / Siglent (TX bench), so there are no signals. The owner's check in the morning: antenna on 7.074 USB, DIGI screen (M.SCOPE held).
- Q sign and the ADC-to-stream delay still need a real signal (HP 8642 or off air).

## 2026-12-16 night: final integration (20261216v02)
- Version bumped to **20261216v02** (IF-DSP 25M is "product 20261216v02" in fw/images/MANIFEST). build_fw.sh default and the version checks in test_fw_{boot,api,console} were updated.
- Build: source id 5f67dd890f2b; out/open705_fw.fwm = out/fw/OPEN705_20261216v02.FWM (md5 7fdfb854a4ff657aa9403f6904110cae, EEP_WRITE_ENABLE=0).
- All fw suites (out/test_final): every suite green except fw-tx 37/38.
  - Green: boot 7/7, api 8/8, rx 15/15, noicom 5/5, settings 9/9, console 5/5, ui 7/7, input 4/4, power 4/4, platform 3/3, iq 10/10, digi 11/11, ext 8/8, civ 6/6, usb2 4/4, wlan 8/8, bt 6/6.
  - **fw-tx 37/38: `breakin` fails deterministically.** One element is 63.7 ms and the following space 56.3 ms (±3.5 allowed).
  - The same test passes on M3-B's build of identical code. The only difference is the version-string length, which shifts the layout by 4 bytes. So CW element timing still depends on main-loop position. A break-in timing agent is on it.
- **S-meter 144/432 after the PAVG-per-row fix** (radio, image h, no signal, 50 dB pad on the antenna port):

  | Freq / mode | Shown | PAVG offset |
  |---|---|---|
  | 144.3 USB | -118.2 dBm ("floor") | -9.09 dB |
  | 432.2 USB | -113.4 dBm | -4.29 dB |
  | 7.074 USB | -105.3 dBm | +3.81 dB |

  - On the VHF IARU scale (S9 = -93 dBm), -118 dBm ≈ S4. That is better than the S6 the owner saw.
  - A pure noise floor should read about S1–S3. The absolute calibration needs a known signal (HP 8642) and stays open.
- **Installer (package A/B):**
  - inst/main.c check_radio() now calls `fl_xip_refresh(0, STATE_OFF)` after fl_probe. This fixes the stale SPIBSC read seen twice tonight: "no open705 bootloader in flash".
  - inst/link.ld defines an empty __arena_bss_start/end, because fw/start.S (M3) needs them.
- **Release 20261216v02** built in out/release/20261216v02:
  - package A 24b6f82b…, 33 blocks;
  - package B / sdcard/recovery.dat 77c02c7a…, 1098592 bytes (< 0x110000);
  - bootloader 0.3 2236e436080f unchanged.
  - The firmware inside is the pre-breakin-fix build and will be rebuilt.
- **Break-in failure was an emulator artifact, not the firmware.**
  - Cause: the emulator delivered IRQs only between 2000-instruction chunks. A busy-wait on the sub-CPU link (`wait_flag`) ran about 3.2 ms of virtual time inside one chunk, which held the 1 kHz tick back.
  - Fix in the emulator (emu/svcemu.py, emu/fw/gicfw.py `irq_on_ccnt`): in fine-grained runs, a chunk that has run 1 ms of virtual time stops to take a pending IRQ. Coarse runs (boot, digi) are unchanged, because those harnesses are calibrated on the old timing.
  - Firmware unchanged. Break-in elements now measure 59.0–60.9 ms on all layouts tried, including shifted build ids.
  - Suites: fw-tx 38/38, iq 10/10, digi 11/11, rx 15/15, civ 6/6, ext 8/8 (out/test_bk2).
- Release 20261216v02 rebuilt with BL_VARIANT=1 (adds UPD_WITH_BL03 815dc3c9…): rel-check 23/23, rel-policy 123/123.
- **Radio 2026-12-16 ~04:00 UTC runs fw 20261216v02 5f67dd890f2b**, bootloader 0.3, installed with fwinstall (SHA-256 verified).
  - IQ: lock YES, LJ32, 96000 words/s, 1618 sets, 0 lost, seq gaps 0.
  - FT8 runs: 4 periods, 0 faults, slice ≤ 6.2 ms. One digi pass took 12.5 ms against a 5 ms budget, to be looked at.
  - UTC comes from the RTC.
  - Left on 7.074 USB, speaker muted, digi off, TX enable off.
- **Final: all 18 fw suites green on 20261216v02 (158/158).**
  - Before the emulator fix (out/test_final): rx, iq, digi, ext, civ.
  - After it (out/test_bk2): fw-tx, plus rx, iq, digi, ext and civ run again.
  - After it (out/test_final2): boot, api, noicom, settings, console, ui, input, power, platform, usb2, wlan, bt.
- Morning summary for the owner: docs/MORNING_2026-12-16.md

## 2026-12-16 morning: 20261216v03 (TX on at power-on, AF hold = MUTE, all settings in MENU + EEPROM, CW in DIGI)
- Owner decisions:
  - TX enable is on at every power-on (`rad_txboot=1`).
  - Long press of AF/RF/SQL toggles MUTE; the radio starts unmuted.
  - WLAN and BT settings are in MENU (no SD files).
  - The CW decoder is in the DIGI MODE cycle.
  - EEPROM writes to settings block S (0xF400..0xF7FF on 0x51/0x53) are ENABLED. Only ICOM's calibration (logical 0x3FD00.., memory 0xFE80+) must never be touched.
- Settings commit: non-blocking state machine in `eepcfg_poll`.
  - It starts 500 ms after the last change, only after confirm() and never while keyed.
  - It writes whole pages and alternates copies A/B.
  - The longest poll is 7.9 ms.
- Radio proof (2026-12-16):
  - Baseline dump of 0xF400..0xFFFF of 0x51 and 0x53 taken with diag 0.8: `out/radio2/eeprom_before_v03_commit.txt`.
  - On v03 the owner changed a setting in MENU and left it. Log: `EEPORIG ... saved (crc32 f154670a)`, then `committed 568 bytes into copy A (device 51), sequence 1`.
  - Second dump with diag: `out/radio2/eeprom_after_v03_commit.txt`.
  - Diff: only the rows 0x51:F400..F65F changed. 0x51 F660..FFFF and all of 0x53 are byte-identical, **calibration 0xFE80+ unchanged**.
  - Back on v03, the boot log shows `block S: copy A current (sequence 1, 568 bytes)` and the calibration is "this radio's, plausible - used".
- App messages: "settings kept (RAM only in this build)" was replaced by "settings saved".

## 2026-12-16 afternoon: 20261216v04 (settings block S 2 KiB, WLAN OFF / STATION / AP + network scan, no knob label)
- **Block S = 2 KiB** (owner decision 2026-12-16: enlarge to 2 KB): logical 0x3E800..0x3F7FF = memory **0xF400..0xFBFF** on 0x51 (copy A) and 0x53
  (copy B), 8 pages per copy, payload <= 2032 bytes (was 0xF400..0xF7FF, 1008). It took the memory of the never-enabled block V
  (its constants are gone from o705api.h). Static asserts: S = 0xF400..0xFBFF, S below 0xFD80 (ICOM's other data: 0xFD80 on 0x53,
  0xFE40 on 0x51; calibration 0xFE80+), calibration and chip-ID above S on both chips. Header version stays 1: a 1 KiB-era copy
  (the radio's copy A, sequence 1) loads as it is; the next commit writes copy B (sequence 2). EEPORIG.BIN unchanged (the same
  4096 bytes: 0xF400..0xFBFF of 0x51, then 0x53). drv/i2c.c needed nothing (i2c_write refuses channel 0 entirely). Longest
  eepcfg_poll step 8.2 ms (15 ms allowed). Settings budget with every key at its longest incl. the new AP keys: 1150 of 2032 bytes.
- **WLAN modes** (`wlan=0|1|2`: off / station / access point; 1 = station as before). AP keys `wlanapssid` (default IC-705),
  `wlanappass` (WPA2 8..63 or empty; GET `***`), `wlanapsec=open|wpa2`, `wlanapch` 1..13 (default 6). The module's role follows
  the mode: wlan_inc.c power-up in steps now writes the role / the AP settings (one command per main-loop pass) and restarts the
  module in steps (sl_Stop, its event, hibernate 50 ms, InitComplete); diag's waiting x_ap_start / x_sta_role / x_restart are not
  called. AP = 192.168.59.1/24, DHCP .10-.19, one station, same TCP port service; wlanstat `AP <ssid>, IP 192.168.59.1[, client]`.
  A mode change or an AP setting change restarts the module (the ~200 ms stock power-down, as for WLAN off).
- **Network scan**: `SETTINGS_PUT wlanscan=1` (not stored; station mode only, else ESTATE). With an incomplete station profile the
  module is powered just for the scan (state IDLE; down again 60 s after the scan when nothing is picked). Steps in wlan_inc.c
  (scan policy on, GetNetworkList every 300 ms up to 6 s, policy off). `GET wlanscan` = busy / count / failed / "station mode
  only"; `wlanscan0..11` = `rssi,open|wep|wpa2,ssid`, strongest first, one per SSID, hidden ones left out.
- **MENU > WLAN**: Mode row (off / station / access point), then only the rows of the mode. Station: Search networks (CHOICE list
  "SSID -45 dBm WPA2"; open pick = set and joined; secured pick = password editor, OK sets wlansec + wlanpass + wlanssid), SSID,
  Password, Security. AP: AP SSID, AP password (under 8 characters refused in the menu), AP security, AP channel. Both: TCP port,
  TCP control, CI-V PTT, Status.
- **Home screens**: the knob label ("AF 51" / "RF n" / "SQL n", `bind=knob tap=knob.next`) removed from MAIN.LAY, DUAL.LAY and
  ANALOG.LAY (owner decision 2026-12-16: the label is not needed). The knob popup (POPUP.LAY) stays; the AF/RF-SQL push still steps the function
  (input.c: key 4 short = A_KNOB_NEXT, held = MUTE). B_KNOB stays in lay.c, unused. Goldens main, main_needle, main_night,
  popup_af, analog, dual, mpop_main updated (only the label's box differed).
- Tests (TDD: the new cases failed first, out/test_wlanap/tdd_*_red.log): fw-settings + old_copy (1 KiB copy loads, B written, a
  1353-byte text commits, reloads), power_cut over 8 pages (cuts after 0/3/6/7 pages), limits at 2032; fw-wlan + ap, ap_refuse,
  mode_switch, scan, menu (new rows), menu_scan, menu_ap, budget at 2032. eeprom_model: S = 0xF400..0xFBFF.
- Not run on the radio yet: the AP role, the AP settings, the role restart and the scan have only run on the emulator's CC3120
  model. Risks: the real module's timing (InitComplete after the restart, the AP address event, GetNetworkList while scanning),
  the module's flash being written at every AP start (as stock does at its AP start).
- **All 18 fw suites green on 20261216v04 931bb35f9fce (172/172, out/test_wlanap)**: boot 7, api 8, rx 15, noicom 5, settings 10,
  console 5, ui 7, input 5, power 4, tx 39, platform 3, iq 10, digi 11, ext 8, civ 6, usb2 4, wlan 17, bt 8.
  Radio image out/fw/OPEN705_20261216v04.FWM = out/open705_fw.fwm, md5 3bdba10af5549220942b557995afe1c5.

## 2026-12-16 afternoon: 20261216v04 on-screen keyboard for every MENU text field (emulator only)
- Owner: "wifi password should use KEYBOARD ... the same for all other text field like SSID". Every K_STR item (WLAN SSID /
  Password, AP SSID / AP password, Bluetooth Name / PIN, XVTR Name) now opens **KBD.LAY** (new screen SC_KBD = 15) instead of
  the MULTI character stepper; the secured pick of MENU > WLAN > Search networks opens it too (empty).
- Layout 480x272: title + "n/max" (row 0..22), the typed text (big font, "*" for a password / PIN, "_" cursor) + message line,
  SHOW/HIDE key (CLR for a non-secret field); 4 rows of 46 px keys: q..p (10 x 44 px), a..l (9), SHIFT z..m DEL, 123 SPACE
  CANCEL OK. 26 character keys are slots whose label/character depends on the page: letters, "123" (digits - / : ; ( ) $ & @ . ,
  ? ! ' " _), "#+=" ([ ] { } # % ^ * + = \ | ~ < > ` ...): with SPACE all of 0x20..0x7E. SHIFT = one capital, tap again (or hold)
  = CAPS lock, again = off; on the symbol pages SHIFT switches 123 <-> #+=.
- Limits from the editor's str_info (SSID 32, password 63, BT name 16, PIN 16 digits only, XVTR name 9 of A-Z 0-9 space - / .,
  letters typed as capitals). OK refuses and STAYS: empty SSID ("SSID: 1..32 chars"), AP password 1..7 (existing message),
  station password 1..7 with WPA2 (new, "8..63"; also an empty one for a WPA2 scan pick). Password / PIN: empty = unchanged as
  before, and no longer trimmed of trailing spaces (names / SSIDs still are). OK stores exactly as before (net_put wlanssid /
  wlanpass / wlanapssid / wlanappass / btname / btpin, the "set" messages, the XVTR name into RADIO.CFG on OK instead of live).
  CANCEL, EXIT (= BACK) leave nothing changed; MULTI push = OK; DEL held repeats. e_str wiped on OK / CANCEL / CLR; the rad_text
  row of the text is masked unless SHOW.
- Binds kbd.key:N kbd.text kbd.count kbd.shift kbd.page kbd.show, actions kbd.key:N kbd.shift kbd.del kbd.page kbd.space
  kbd.show (docs/UI_LAYOUT_FORMAT.md). The old K_STR stepper code in set_edit_step / set_edit_cursor / set_edit_texts removed.
- Tests (TDD, fw-ui kbd RED on the old image first): fw-ui **kbd** (SSID typed by touch, prefill, DEL, CANCEL, EXIT, empty SSID
  refused, password masked, SHOW/HIDE, 5-char WPA2 refused, caps lock, XVTR name; goldens kbd_letters, kbd_symbols,
  kbd_symbols2), fw-wlan menu (mixed-case + symbols of both pages + space password typed, a 3-char WPA2 one refused, joined,
  GET ***), menu_scan (secured pick -> keyboard), menu_ap (7-char refused, keyboard stays), fw-bt menu (PIN on the 123 page,
  a letter / symbol not taken). uirig.py: KBD_* coordinates, kbd_type(); the MULTI edit_type() helper removed.
- Test rig fix (emu/diag/rig.py call()): a call injected while the CPU had just taken the 1 kHz tick IRQ on top of ms_now() made
  ms_now() wrap 2^32 cycles (+11.18 s); fw-digi servo failed with this image's timing ("UTC off by 11313 ms"). call() now also
  steps out of an exception mode (bounded, 200 000 instructions) before the time-base check. Firmware not affected (nothing calls
  in from outside on the radio).
- **All 19 suites green (out/test_kbd)**: boot 7, api 8, rx 15, noicom 5, settings 10, console 5, ui 8, input 5, power 4, tx 39,
  platform 3, iq 10, digi 11, ext 8, civ 6, usb2 4, wlan 17, bt 8 (173/173) + diag-m_wlan 16/16. Image out/fw/OPEN705_20261216v04.FWM
  = out/open705_fw.fwm, md5 d4714fcd4f89f55a305b1032ced5bb7d, source id f49aeaa29703 (version still 20261216v04, not released).

## 2026-12-16 evening: 20261216v04 touch calibration as ICOM does it + home key rows without MENU / SCOPE (emulator only)

Owner 2026-12-16 asked how exactly screen touches are mapped, because the keys at the bottom of the screen are hard to press: MENU
(not needed, there is a physical key below it), BAND, MODE, M<>S, XVTR, SCOPE (also not needed, M.SCOPE is below it).

- **Cause**: `touch_to_screen()` mapped the stock default raws straight onto the screen edges (x = (E76 - rx) * 479 / (E76 - 19D)).
  ICOM's calibration points are 25 px INSIDE the edges, so the scale was ~10 % off and the lower part of the bottom keys
  (y 238..270) came out as y 271, below the keys.
- **ICOM's mapping, re-derived from the 1.40 main image** (mainE140.bin, base 0x20005000; literal pools read from the binary):
  - loader FUN_2008d034: EEPROM logical 0x3FF40 (0x53:FF80) must read `SX4075 V0.10-000` (memcmp, 16 B - NOT in the brief, found in
    the code: `DAT_2008d278` = 0x3FF40, the string at 0x2008d27c), then 16 B at 0x3FF30 (0x51:FFB0) = u16 LE b0..b7; b0 b1 b3 b4 in
    0x800..0xFFF, b2 b5 b6 b7 < 0x800; t = {b4, b0, b6, b2, b3, b1, b7, b5} into 0x20380474; else t = {E76 E79 19D 1A2 D09 D17 28B 28F}.
  - X (FUN_2008d4f8, table pointer 0x20380480 = &t[6]): left edge raw L = interp(ry; t[7]->t[0], t[5]->t[1]), right R =
    interp(ry; t[6]->t[2], t[4]->t[3]), both HELD outside the points (FUN_20126ec0 flags 1,1 - the brief said extrapolate; the
    code clamps the edge raws, extrapolates only the pixel); r = 25 + (rx - R) * 429 / (L - R) (flags 0,0: extrapolated,
    floor), x = 479 - min(r, 479), r >= 0.
  - Y (FUN_2008d5b0, pointer 0x20380478 = &t[2]): top T = interp(rx; t[3]->t[4], t[1]->t[5]), bottom B = interp(rx; t[2]->t[6],
    t[0]->t[7]); r = 25 + (ry - B) * 221 / (T - B), y = 271 - min(r, 271). The pairings of the brief are confirmed.
  - This radio (out/radio2/eeprom_*.txt): 0x53:FF80 = "SX4075 V0.10-000..." (signature present), 0x51:FFB0 = 45 0e a4 0c b6 01 89 0c
    40 0e fd 02 a8 01 02 03 -> t = E40 E45 1A8 1B6 C89 CA4 302 2FD (as in the brief). Its taps differ from the defaults by up to 20 px.
- **Code**: probes/panel/touch.c `touch_to_screen_cal(t, ...)` (ICOM's conversion, integer-exact incl. FUN_20126ec0's rounding),
  `touch_cal_parse()` (validation + order), `touch_cal_stock[]`; `touch_to_screen()` = the stock table (diag / svc / probes get
  the inset fix at their next build; they still never read the EEPROM). fw/rtcore/cal.c reads the signature + table in its one
  bus session (before any settings commit: eepcfg calls cal_get() first), logs `touch: calibration from EEPROM (this radio's)
  t=...` or `touch: EEPROM calibration not valid - stock defaults (<why>)`; `cal_touch()` / `cal_touch_from_eeprom()`
  (rfpath.h). panel.c touch() uses the table; console `touch` prints the table in use.
- **Layouts** (fw/ui): MENU soft key removed from MAIN / DUAL / ANALOG / SCOPE, SCOPE soft key from MAIN / DUAL; rows y 236..271
  (36 px, were 238 / 32; nothing above covered - MAIN's scope ends at 233, the others' separator is at 234), 4 px margins / gaps:
  MAIN BAND 4/155, MODE 163/155, FILTER 322/154; DUAL BAND 4, MODE 123, M<>S 242, XVTR 361 (115 each); ANALOG BAND 4, MODE 99,
  FILTER 194, XVTR 289 (91), METER 384/92; SCOPE BAND MODE FILTER SPAN (same x) MAIN 384/92.
- **Hold actions**: MENU `hold=radio` -> the physical MENU key held (it was A_MENU again, i.e. free): receiver off / on. With the
  receiver off the panel keys are dead (no PWRS), so it is started again by any touch action (lay.c) or MENU > Receiver - as after
  the old soft-key hold. SCOPE `hold=scope.3d`: M.SCOPE held is taken (DIGI screen), so scope.3d stays on the FUNCTION tile "SCOPE"
  and on the SCOPE screen's MAIN key (held).
- Not removed, reported: FUNC.LAY k3 MENU and k4 SCOPE, DIGI.LAY k6 MENU, GROUP.LAY k5 MENU duplicate the physical MENU / M.SCOPE keys.
- **Emulator**: emu/uimodel/board.py Touch: `screen()` (the firmware's mapping), `raw_for()` (exact inverse, any table), `cal`
  (the table the panel is made with). rxrig.session(after=...) for a test's own set-up. Tests (TDD, RED on the old image: taps
  at y 265 came out at 271, no table read): fw-input **touch_cal** (this radio's bytes + signature in a GT24C1024 pair: log,
  10 taps exact incl. (3, 268) / (240, 265) and the corners, BAND hit at y 265; all-FF table and no signature: defaults, taps
  exact, MODE hit at y 265; raw_for exact over a grid for both tables) and **home_keys** (row "BAND MODE FILTER", BAND at y 268,
  FILTER at x 474, MENU held = receiver off, a tap starts it, MENU short = menu). Tests that tapped the MENU soft key now press the
  physical key (uirig.menu_key); new targets MAIN3 / DUAL4 / ANALOG5 / SCOPE5. 10 goldens rewritten after viewing each (only the
  key row changed): main, main_needle, popup_af, main_night, analog, dual, scope_2d, scope_3d, scope_3d_multi, mpop_main.
- Image out/fw/OPEN705_20261216v04.FWM = out/open705_fw.fwm, md5 e14296813b442a6c26a340c2191d4de9, source id 46b718d04376
  (version still 20261216v04, not on the radio). **All 19 suites green (out/test_touch)**: boot 7, api 8, rx 15, noicom 5,
  settings 10, console 5, ui 8, input 7, power 4, tx 39, platform 3, iq 10, digi 11, ext 8, civ 6, usb2 4, wlan 17, bt 8 (175/175)
  + diag-m_wlan 16/16. diag / svc / probes images were NOT rebuilt (touch.c changed for them too): rebuild before running emulator
  suites that tap their screens (e.g. diag-m_radio), since uimodel/board.py now produces raws for the inset mapping.

## 2026-12-16 night: 20261216v05 - Bluetooth headset (HFP / HSP), MENU-hold revert, bigger FUNCTION tiles, Po meter in TX, TX scope scale (emulator only)
Plan: docs/BT_HEADSET_PLAN.md 8. Nothing ran on the radio.
- **Hardware (verified in the SM)**: BTPTT = IC1131 pin 6 PIO[6], R1134/R1138 100 k pull-downs (p87); to the CPU ball A9 = P5_6 (p85).
  Active high (pull-down + stock FUN_20010a0c, plan 4).
- **RT-core**: btsvc.c headset state machine beside the SPP link (search 02 00 / 04, pair 05 + our own 06 00 / PIN btpin or 0000,
  connect 07 00 bd 03 with HSP 07 01 fall-back, SCO 1A at connect and on activity, 1B after bthsidle, auto-connect 0E 00 -> 07 00 bd 01
  + one retry after 30 s, 08 disconnect, 17 handling; never 10 / 0D). btcfg.c keys bthsauto / bthsaf / bthslvl / bthsptt / bthstot /
  bthsidle (block S), actions bthsscan / bthspick / bthsconn / bthsdisc, read-only bthsstat / bthsscan<n>. rx.c gate(): word 01 bits
  21 / 22 (bit 11 cleared with Headset Only), word 52 byte 0 = headset level (0 while muted). tx.c: BTPTT sampled in the 1 kHz
  interrupt (20 ms, only while connected, ignored until seen low), level / one-touch, EV_KEY BTPTT -> the application keys
  PTT(source BT) through every interlock; RT-core un-keys on release / toggle-off / headset gone (interrupt + main loop) / hard
  time-out min(bthstot, txtimeout); TX words: word 00 bits 5 + 2, word 01 bit 10 clear. API 0.7 (O705_PTT_SRC_BT 3, O705_KEY_BTPTT
  0x31, docs/API.md 17.2).
- **IF-DSP 25O** (ifdsp/CONTRACT.md 7.1): slot 0 of DAX_DET2 driven, BT MOD in the TX mix, word 00 bit 5, readbacks E6E..E70.
  ifdsp check.sh 135/135 steps (6 new bt_*). Frame budget 1249/1250 instructions in receive with the RX EQ (tight).
- **MENU > Bluetooth > Headset** (row "Headset" on Bluetooth page 2): Search (list like the WLAN scan), Connect, Disconnect, Auto
  connect, Audio, AF level, PTT, PTT time-out, Audio off after, Status. EXIT returns to MENU > Bluetooth.
- **Owner fixes in the same build**: physical MENU held = menu only (v04's receiver off / on reverted); FUNCTION tiles font=big
  (state line in the label font, EQ on two lines; golden function rewritten after viewing); TX meter: rad_meter_shown() shows Po while
  transmitting with S chosen, back at the un-key (rad_meter_sel untouched); TX scope: every frame while transmitting uses the
  transmit scale, floor never below 3 dB over the frame's median (unflagged loop-back frames no longer paint the 3D surface red).
- **Emulator**: m_bt_model hfp_peer "OpenComm" (CoD 04 04 24, auth 1), hfp_refuse, SCO state, ptt_pulse / ptt / ptt_force,
  hs_power_off. New tests fw-bt hs_pair, hs_hsp, hs_auto, hs_route, hs_sco_idle, hs_ptt_level, hs_ptt_toggle, hs_disc_keyed,
  hs_noenable, hs_menu; fw-tx txscope_loop; app / refused / data_mode / home_keys adjusted.
- diag/M_BT.md: 09 = One-Touch PTT, 0A = PTT Beep, 24 = Custom Key Beep (inferred); diag console names kept.
- Open: the real module's behaviour with a Shokz (06 type, button -> BTPTT pulse?, 17 reason, 0F version); BT_MOD / BT_AF levels
  (no separate headset mic gain); no firmware read of E6E/E6F yet.
- **Image**: out/fw/OPEN705_20261216v05.FWM = out/open705_fw.fwm, md5 8f5b525f84d5447cc62d6e66cbb85cb0, source id 8d79c7a7ea49; IF-DSP
  25O (127152 bytes, crc32 efa5ecde, md5 4ca7d0b4ca3c5a2bca3d9a3e98e61be2). **All 19 suites green (out/test_hs_final)**: boot 7, api 8,
  rx 15, noicom 5, settings 10, console 5, ui 8, input 7, power 4, tx 40, platform 3, iq 10, digi 11, ext 8, civ 6, usb2 4, wlan 17,
  bt 18 (186/186) + diag-m_wlan 16/16; ifdsp check.sh 135/135 steps. Not on the radio.

## 2026-12-16 evening: 20261216v07 - headset mic gain (IF-DSP 25Q, 7E 0A), BT receive ring, HFP status, WLAN fixes (emulator only)
Radio input (v06, Shokz OpenComm2 over HFP): PTT works; the headset mic reaches IC301 LIN1 but only at RMS about -41 dBFS (peak
0.08..0.095 FS). The DSP voice detector never came on, and there was no usable modulation even with word 58 byte 0 = FF.
- **IF-DSP 25Q (dsp_trxconv, product) / 25R (dsp_trx)** = 25O / 25P + `7E 0A 00 gg`, the BT MOD gain.
  - gg = 0..30 dB (anything above 30 = 30), default 20. It multiplies BT MOD after its DC block, before the mix (`bt_mix`), and the VOX
    detector's BT input. MIC1 is never scaled.
  - Readbacks: E0000071 = 80000000 | gg; E0000072 = the BT term's mean square at the mix = E6F x gain^2, computed at the read, so it
    costs nothing per frame.
  - E5A / E5B / E5C / E5F were already in 25O and follow the BT term (same chain). `tx status` showed "none" only because the keyed
    monitor batch is off by default since v05.
  - New btcheck group `gain` (19 checks). The other bt groups send 0 dB.
  - ifdsp check.sh: 136/136 steps PASS (out/ifdsp/check_25Q.log). Receive budget unchanged at 1249/1250; worst transmit frame 2179.
  - 25Q: 127392 bytes, crc32 e6370b05, md5 2146c062070f6489dd670005e064ded9.
- **fw: headset mic gain.**
  - `bthsmic` (0..30, default 20) and MENU > Bluetooth > Headset > "Mic gain (dB)". The Headset group now has 3 pages.
  - rx.c sends 7E 0A while a headset is on (at connect, on a change, again after a DSP restart). The receive guard allows only
    7E 0A 00 gg with gg <= 30.
  - tx.c sends it at every key-up by the headset and at once when it changes while keyed.
  - `dsp bt` prints the BT MOD RMS, the gain, the level at the mix, and the chain readbacks E5A / E5B / E5C / E5F.
- **Paired-list name cut ("y Sho" / " Sho")**: not a parse error. The parser reads the radio's exact 0C frame correctly.
  - Cause: bytes were lost in SCIF4. It is polled, its RX FIFO is 16 bytes = 2.1 ms at the module's rate, the module has no flow
    control, and main-loop passes are longer. 11 / 12 lost bytes give exactly those names.
  - Fix: the 1 kHz interrupt (tick.c -> bti_irq) drains the FIFO into a 1 KiB ring, and the main loop reads the ring.
  - `bt status` now shows "rx overruns N" and the module's paired list.
  - Test fw-bt hs_list_raw uses the exact radio frame, fed without flow control while the main loop is blind for 12 ms.
- **HFP / HSP and auto-connect**:
  - The status says HFP once 21 / 22 (VGS / VGM) arrive. Otherwise it shows our own 07's profile, or "HFP / HSP" when the module
    connected the headset by itself.
  - Our auto-connect (0E 00 -> 07) waits 15 s after READY. The module connects the last headset by itself, which is why our 07 were
    refused on the radio.
  - Model: module_auto / module_auto_gain, and 07 is refused for a headset the module already holds.
- **WLAN**:
  - wlancfg.c: each settings log line gives only its own mode's reason.
  - The power-down (sl_Stop, its event, the 200 ms reset hold, supply off) now runs in steps (wlan_inc.c wli_power_down /
    wli_down_step). This covers the scan's idle power-down and every wlansvc power-down. The radio showed 295 ms in one pass.
  - The scan's own command round trips are about 5 ms in the emulator.
  - fw-wlan stall_ok is tightened to 20 ms. New tests: ap_why, scan_off (idle time shortened via wlansvc_idle_off_ms).

## 2026-12-16 late: the gated charge manager in the product (fw/rtcore/power.c; API 0.8; emulator only, NOT on the radio)
Owner decision 2026-12-16: yes, port the charge manager. diag/m_power.c's manager ported to the RT-core; FW_VERSION not bumped (20261216v07 is the
other agent's; this goes into the next image).
- **What it does**: after confirm() (boot_confirmed(), no RIIC access before), with a supply (DC jack, or USB once the MAX14656 classed
  it) and a pack, the manager starts by itself (not in a charge-only start; console `charger off` / `on`, RAM only). Same state
  machine as diag: IDLE / WAIT / PRE / FAST / FULL / TIMEOUT + chip fault. Every 500 ms one cycle = read id 2E, status 20, ADC 26..2D,
  00..07, 08..0F, decide, write the registers that differ (one per main-loop pass), ADC one-shot start.
- **Values (ICOM's only, stock 705E 1.40, as diag; diag/M_POWER.md)**: MaxChargeVoltage 0x20C0 = 8384 mV, MinSystemVoltage 0x1800 =
  6144 mV, InputVoltage 0, option registers 30h 0210 / 32h 02B7 / 34h 0000 / 36h 4A54 / 38h 190C, ADCOption 0x5F (+0x2000, start
  0x6000), ChargeOption0 060E (charging) / 060F (inhibit; +8000 low-power where the table says so). Currents = table 0x202d7cf2:
  radio on (operate profile) on DC: input limit 2800 mA, PRE 64 mA (below AN7 0x28B = 5.85 V, at most 10 min), FAST 192 mA,
  time limit 2520 / 1890 / 1260 / 630 min by start voltage (FUN_2000be34 bands at AN7 0x338 / 0x35A / 0x37B); USB classes 1..4 with
  500 / 1000 / 1500 / 2000 mA input and 64 / 64 / 192 / 192 mA. Full = charger ADC VBAT >= 8320 mV and ICHG <= 64 mA after >= 1 min
  (FUN_2000c1d8); again below AN7 879 (FUN_2000d5b0).
- **Guards (all of diag's)**: no source, no pack (AN7 < 0x28B without BTSENC >= 0x4D), temperature hot (> 0xE7) / cold (< 0x58),
  back only inside 0x69..0xDE (FUN_2000bbcc), divider not fed, no sub-CPU report for 10 s (own, stricter), DC outside 0x84..0xD2
  (9.97..15.86 V), BTVIN vs BTSENC (FUN_2000bf5c), id 40/78, CHG_OK low, 3 failed writes / 5 lost settings = chip fault (read-back of
  0Ah / 0Eh every 5 s, FUN_2001a1c0), the time limits; TIMEOUT latches. The i2c_write() gate (drv/i2c.c, unchanged) asks
  power_charger_write_allowed(): yes only INSIDE the manager's own write step (a flag around that one call) and for diag's ICOM-value
  table - a call of i2c_write(1, 0x6B, ...) from anywhere else, even with an ICOM value, is I2C_DENIED (test chg_gate).
- **Temperature path (the open point of 2026-12-08 above)**: re-read in the SM p86 (crop out/sm/p86_420_560_260_140_200-86.png): H3R3V -
  R948 NTC - node - R949 100k - Q921 (gate TEMP_PWS, R947 100k pull-down) - GND, node - R951 1k - TEMP. The product uses the verified
  reading: unfed = 1023 (never judged; fed again), the value rises with the temperature. TEMP_PWS = sub-CPU command byte 02 bit 2,
  shared with the RX LED (bit 0): hmi.c now keeps bit 2 in every byte-02 frame once the manager asked (FC 02 05 FE while receiving);
  the transmitter's own FC 02 06 FE carries it while keyed, F_ZERO clears it and the RX-LED frame after the transmission sets it again.
  No degrees: the NTC (R948, "NTCG10") curve is not verified - raw counts only.
- **Hardware checked in the SM**: charger IC2 BQ25703A SDA / SCL = nets RTC_SDA / RTC_SCL (p94) -> CPU P1_3 / P1_2 (p85) = RIIC1 (with
  the RTC 0x32 and MAX14656 0x35); EEPROM store on RIIC0 (another channel). Input shunt R10 || R11 = 0.02 || 0.02 = 10 mOhm (p94, crop
  out/sm/p94_500_100_140_70_300-94.png) = the BQ's 50 mA IIN step. CHARGE LED = net BATTDS -> CPU pin N20 = P10_5 (p85, crop
  out/sm/p85_640_236_130_32_300-85.png), a CPU output (stock FUN_200613c0): on while PRE / FAST, 1 Hz on a chip fault.
- **Non-blocking**: one I2C transaction or one sub-CPU step a pass; the sub-CPU analog report is now asked and taken in steps (200 us
  looks; panel.c hands over an analog report it reads while ours is awaited: power_sub_seen; a miss retries after 250 ms, values
  dropped only after 3 misses). Emulator: power_poll() longest pass 1.6 ms (sub step 1.5 ms, charger step 1.04 ms).
- **Power-off**: unchanged wake source (POWER key only); with the manager on the charger is first left inhibited (060F) - no charge
  while the radio is off. Charge-while-off (diag: DSSSR 2418, display dark, off profile up to 960 mA) is NOT ported (follow-up: it needs
  the off profile, the wake arming and a dark-screen mode); a charge-only start keeps the manager off as before. [2026-12-25: done,
  see the entry "fw 20261225v60: charging while off" at the top.]
- **API 0.8**: o705_power 8 -> 32 bytes (iin_ma, ibat_ma, ichg_ma, ichg_set_ma, pack_mv, vbat_mv, temp_raw, hold, chg_min, limit_min,
  temp_state), enum o705_charge, O705_PWH_* (docs/API.md 18). App: power_iin_ma() / power_ibat_ma() real ("Iin 0.25A" / "Ibat~0.3A"),
  MENU > System > Charger (radio.c rad_charger_text). No battery symbol exists on the home layouts (not added). Console `charger
  [status] | events | on | off | tick <min>`.
- **Tests**: fw-power 13 (4 power-off + 9 new: chg_fast_full, chg_iin, chg_nopack, chg_temp, chg_time, chg_gate, chg_pass_time,
  chg_eeprom = a settings commit on RIIC0 during charger cycles, chg_console); dead_end now requires ICOM values + inhibit at the end.
  Adjusted for the new behaviour: fw-tx (RX LED frame 01 or 05), fw-api / fw-console (API 0.8), fw-ui goldens main, main_needle,
  popup_af, main_night, analog, dual, scope_2d, scope_3d, scope_3d_multi, mpop_main - only the "Iin" label changed ("Iin --" ->
  "Iin 0.00A", box 327..373 x 5..13), emu/uimodel/board.py accepts byte 02 = 05.
- **Image / suites**: ./build_fw.sh (FW_VERSION 20261216v07 unchanged, includes the other agent's v07 work in the same tree): source id
  2b467eb534d7, out/fw/OPEN705_20261216v07.FWM md5 72acf6c08c60c66bbce4e51de828d1c7 (EEPW emulator image md5
  8bf2a20ae270b9ed59cfe820afe1a031). `TEST_ALL_LOG=out/test_chg ./test_all.sh fw-*` (18 suites): all PASS - boot 7, api 8, rx 15,
  noicom 5, settings 10, console 5, ui 8, input 7, power 13, tx 40, platform 3, iq 10, digi 11, ext 8, civ 6, usb2 4, wlan 19, bt 22
  (201/201). Not on :8099, not on the radio.
- **First charge on the radio (with the owner)**: see docs/MORNING_2026-12-16.md: `charger` -> manager=on state=FAST (PRE on an
  empty pack), temp=ok, ichg_set=192, iin_set=2800, chip=40/78, hold=-; CHARGE LED on; unplug / `charger off` on temp=hot, vbat_mv > 8400,
  a warm pack, a blinking LED or anything unexpected; done at state=FULL (LED off).

## 2026-12-17: release v0.2 (bootloader 0.4) on the radio

- Tag v0.2 = firmware 20261217v02 (build b51538603d15), bootloader 0.4 a08131a6ce15, sub-CPU 2.11.
- Rehearsed first on the :8099 emulator from the radio's state (v0.1 on bootloader 0.3): `blupdate` to 0.4, then package B.
- On the radio (DC 13.4 V, pack full), over the USB console:
  - `blupdate \BL04.BIN YES-BLUPDATE-03fe8377` completed in about 5 s on the first run. The radio restarted into v0.1 on bootloader 0.4. The stale-XIP failure of the 0.2 era did not occur.
  - `flash sha256 0 0xF0000` printed a4c34748…, the value in the release README.
  - Package B was copied as `\recovery.dat` (sha256 c1204dfd…). `recovery` wrote 17 blocks and verified them. `boot` started the installer, and the radio came up on v0.2 within about 30 s.
- The radio was muted afterwards.

## 2026-12-17: 20261217v09 on the radio - CW side tone and FM no longer rasp (IF-DSP 25S), VHF tune fix

- **Speaker dropouts (CW side tone rasped, owner).** 20261217v03's level cap did not help: the radio showed SPORT2 B (speaker) running
  empty ~110 times a second in receive (SPCTL2 DERR_B set, debug word E000000B +110/s, steady, independent of the app and panel; frames
  exactly 96000 SPORT4 words/s). The 2-word hardware buffer was refilled only at the end of each frame's sample(); a frame delayed by
  the previous one's tail (the S-meter every 480 frames runs after the speaker write) reached it after the next frame clock. 25S
  flushes the speaker queue at the start of every receive frame (dsp_rx.asm isr_r): radio 0 drops/s (v05, v08). Flushing per link byte
  or after link command words (v04) changed nothing on the radio and was dropped. Not in transmit: cosim txpoll span0+stall60 failed
  (B fed ahead of A under FS_BOTH). Receive budget limit 1250 -> 1260 instructions (RX EQ case 1255).
- **FM rasped (owner, 2 m / 70 cm).** The FM channel filters were the 8th-order Butterworth classes; their group-delay peak distorted
  FM (model and DSP model agree: 1 kHz tone, FIL2 2.5 kHz deviation 5.5 % THD, FIL1 5 kHz 6 %, FIL3 2.5 kHz 20 %). FM / DV now use
  8th-order Bessel classes at the same -6 dB points (gen_rx_tables.py BQF at 0xB76B0; recalc in asm and in src/c): 0.4-0.6 %. Cost:
  adjacent-channel rejection of FIL2 at +12.5 kHz -75 -> -48 dB. rxcheck filters: FM stop band <= -20 dB at 1.9 x the half width
  (was -40), new FM distortion checks.
- `cw` prints a second line: the practice side-tone latency (keyer edge -> tone word sent by the main loop), for the "keyer weak" report.
- **VHF / UHF receiver held after a retune (found by fw-rx smeter_pavg_vhf on v08).** tune() asked the sub-CPU for its version (FD 01)
  before every FD 15; when that answer was missed it sent FD 14 (tuning word WITHOUT the first LO): from 25 MHz up the LMX2571 was
  not programmed and the receiver stayed HELD until the next retune (emulator: 14.074 -> 144.174 MHz). v09 caches the version while
  the sub-CPU link is up and fails the tune visibly when it is unknown (rx.c sub_ver_cache). Possibly part of the owner's VHF trouble.
- Tests: ifdsp check.sh 136/136; fw suites 191/191 on v09. Emulator :8099 then the radio; radio muted after the install.
- Open: VHF / UHF S-meter calibration (reads high, owner) - Siglent TG or the HP 8642B; FM with real modulation on the HP.

## 2026-12-18 night: 20261218v15 on the radio - home screen B, split / RIT / dTX / XFC, Q65 submodes, time sources, FM fixed

- v13: FM atan2 discriminator + 300 Hz high-pass (the noise detector keeps the old value), 7E 03 FM de-emphasis at every
  receiver start, the sub-CPU version cached (missed FD 01 answers: VHF tunes without the LO, TX arm refused "sub-CPU").
- Merged: home screen B (3D waterfall; value chips; MHz digits = BAND; message line; SPLIT / RIT / XFC indicator), Q65 15A-C /
  30A-D / 60A-E (dgq65 stored), UTC sources GPS / NTP / DCF77 / e-CzasPL (MENU > Time, API 0.9, docs/API.md 19), split / RIT /
  dTX / XFC with CI-V 0F / 07 / 25 / 26 / 21 (docs/API.md 20), bootloader 0.5 sources (not released, not on the radio).
- Emulator suites: the receive-only rule is a memory-read hook on rad_txboot (the entry hook on radio_rx_started stopped firing
  on the merged build: TX came on, MICBS drove DMSTB, 14 / 19 suites red).
- Tests: ifdsp 136/136; fw 226/226 (19 suites). Radio: v15 runs, 0 speaker drops/s, screenshot out/radio_shots/v15_home.png.
- Open: FM noise byte reads 0 on the radio; VHF S-meter floor calibration (HP 8642B); morning report docs/MORNING_2026-12-18.md.

## 2026-12-18: nightly CI fixed - package parts stored as raw deflate (package B within ICOM's verified aux_len again)

- The nightly CI run failed at packaging: package B was 1167360 bytes, 53248 over ICOM's verified aux_len 0x110000
  (`mkrelease.py` size rule; the firmware grew with Q65 submodes, time sources, split / RIT / XFC and home screen B).
- Bundle parts BOOTLDR / FWMAIN / SUBAPP are now stored as raw deflate (`PKG_T_DEFL` 0x4000, "DFL1" + osz + RFC 1951 stream,
  zlib level 9 in the pinned build image); the installer decodes them (`main/installer/policy.c inflate_dec`, length /
  distance tables derived from the RFC rule). LZSS parts (`PKG_T_LZSS`) are still accepted. FWMAIN 1351796 -> 810611 B
  (LZSS: 986711), bundle 1104784 -> 902112 B, package B 966912 B = **147200 B below the limit**.
- Tests: rel-policy 533/533 (inflate against host zlib: 4 data kinds x 4 levels x 5 strategies, sizes 0..300, every cut,
  trailing byte, osz too small, distance before the start, stored-block NLEN, 30000 fuzz streams under ASan; DFL1 parts in
  bundles; the real bundle), rel-check 23/23 (parts deflated, decoded = build inputs, damaged stream refused).
- Live emulator :8099 (logs + screenshots `out/release_test_dfl/`): T1 package B by `recovery` on bootloader 0.4 over
  v15: RESULT OK (FWMAIN deflate 810611 -> 1351796, 16 blocks + 5 identical, SHA-256). T5a restore ICOM 1.41: OK.
  T5b package A through ICOM 1.41's SD Firmware Update: RESULT OK (sub-CPU 120E00101E00 -> O705D1211D01, 67 blocks;
  firmware-main 21 blocks, SHA-256), fw 20261218v00 up 37 s after YES. The emulator is left on fw 20261218v00 (source id
  82a9ffefe02f = v15) with bootloader 0.4.

## 2026-12-18: bootloader 0.5 d454066fbeef on the owner's radio (owner order "wgraj bootloader 0.5")

- Built from source (`ci/build.sh bootloader`): bootloader 0.5 d454066fbeef, md5 21bafcc0b0582a2c7883bc7927dd1a1e, the same as
  the clean-clone CI build. Rehearsed on the live emulator :8099 first (0.4 -> 0.5 by `blupdate`, token
  YES-BLUPDATE-14817466: "written (3 + 1 blocks) and verified", region sha256 d3be693d.. = the image), then on the radio the
  same way: radio `ver` = bootloader 0.5 (500), `flash sha256 0 0xF0000` = d3be693d53fe.., fw 20261218v15 runs on it.
- Seen on 0.5: after the firmware console's `bootmenu` the menu shows "The last operation failed - see 5 Info". By design
  `bootmenu` writes CMD.TXT "stay-in-the-menu", which no bootloader knows: the failed command file keeps the radio in the
  menu (0.4 did the same silently); 0.5 now shows the failed-operation notice. Cosmetic, to be tidied.
- Packages pinned to bootloader 0.4 (release.conf, v0.2 and the nightly) now refuse to install on this radio
  (installer decision BL_E_OLDER: the package's bootloader is older than the running one) until 0.5 is pinned.

## 2026-12-18: nightly builds carry bootloader 0.5; the owner's radio on the nightly package (owner order "zaktualizuj moje radio najpierw, a potem push do githuba")

- `release.conf` NIGHTLY_BL_IMAGE = `prebuilt/bootloader/OPEN705_BOOTLOADER_0.5_d454066fbeef.bin` (SHA256SUMS updated);
  `ci/build.sh nightly` uses it, the v0.2 release definition keeps 0.4. Nightly 20261218v00: package B 977680 B (margin
  136432 B), BOOTLDR deflate 87330 -> 154276 B. rel-policy 533/533, rel-check 23/23.
- Live emulator :8099 (bootloader 0.5): T1 package B by `recovery`: RESULT OK (bootloader decision 0, firmware-main 15 + 6
  identical blocks).
- Owner's radio: package B by `recovery` on bootloader 0.5, installer RESULT OK (FWMAIN deflate 810611 -> 1351796, sub-CPU
  identical, bootloader decision 0, firmware-main 16 + 5 identical blocks, SHA-256 verified). The radio runs fw
  20261218v00 82a9ffefe02f (same source as v15) on bootloader 0.5; muted, TX enable off in RAM (the TG may still be on
  the antenna).

## 2026-12-18: release v0.3 = firmware 20261218v16 + bootloader 0.5 d454066fbeef (owner order "tak, rób release v0.3")

- release.conf: TAG v0.3, FW / REL 20261218v16, BL_IMAGE bootloader 0.5, EXPECT_SHA256 A b9eb05c7.., B bde3eb54..,
  B_BL fabba470.. (built twice in a fresh ci/Dockerfile image, zlib 1.2.13 as in svc705-tools:1: REPRODUCED). v0.2 kept as a
  comment. docs/releases/v0.3.md, docs/TESTER_README.txt for v16 (new features, update path from bootloader 0.4).
- rel-policy 533/533, rel-check 23/23 on 20261218v16.
- Live emulator :8099 (`out/release_test_v03/`): T1 package B on bootloader 0.5: RESULT OK; T5a Restore ICOM 1.41 from
  bootloader 0.5: OK; T5b package A through ICOM 1.41's SD Firmware Update (file list page 4/4): RESULT OK, sub-CPU
  120E00101E00 -> O705D1211D01, firmware-main 21 blocks, fw 20261218v16 up 33 s after YES.
- Owner's radio: package B by `recovery`: fw 20261218v16 82a9ffefe02f on bootloader 0.5; muted, TX enable off in RAM.

## 2026-12-18: bootloader 0.6 2a2864e62388 (sources only): `bootmenu` no longer shows "the last operation failed"; README for v0.3

- `bootmenu` (firmware / diag console) writes \OPEN705\CMD.TXT "stay-in-the-menu". No bootloader knew the line: the failed
  file kept the menu, and 0.5 showed it as "The last operation failed - see 5 Info" (LED code 6). Bootloader 0.6 has the
  command `stay-in-the-menu`: from CMD.TXT it keeps the menu as an ordinary result (file -> CMD.DONE, LED code 1), also over a
  `boot` in the same file. The firmware is unchanged (old bootloaders still stay in the menu, as before).
- Test first: emu/test_menu.py `stay_in_menu` RED on 0.5 (CMD.ERR, "the command file failed"), GREEN on 0.6; fw-console
  `bootmenu` now expects CMD.DONE. All 15 bootloader suites pass (menu 6/6, icom_scan clean), fw-console 5/5.
- NOT on the radio and NOT pinned: the radio, release v0.3 and the nightly keep bootloader 0.5 d454066fbeef.
- README.md: features / install / reproducibility for v0.3 (bootloader 0.5, package B needs its bootloader, deflate parts).
- Later the same day (owner order "Do radia."): bootloader 0.6 2a2864e62388 by `blupdate` - on :8099 first (token
  YES-BLUPDATE-e57a2ca7, region sha256 1166d75a.., `bootmenu` -> "menu: staying in the bootloader (asked by \OPEN705\CMD.TXT)",
  no failure notice), then on the owner's radio (region sha256 1166d75a.., fw 20261218v16 runs on it). Nightly pinned to 0.6
  (release.conf NIGHTLY_BL_IMAGE, prebuilt/). Release v0.3 package B now refuses this radio (bootloader older): expected.

## 2026-12-18: fw 20261218v17 - the 0x18 codec board variant (IF-DSP 25U); a friend's IC-705 was silent on v0.3

- Report: a friend installed release v0.3; everything worked but no sound from the speaker. The speaker codec, its PDN and the
  amplifier enable (AFOS) belong to the IF-DSP only (SM p.81), and 25S knew only the AK4951 at TWI 0x12. ICOM's DSP program reads
  straps FLAG11 / FLAG12 at power-up and programs a codec at TWI 0x18 (by its registers a TI TLV320AIC3x-family part) with its
  own lists where a strap reads low (dsp/ICOM_FINDINGS.md 12.3a, read from the RE listing: data, no ICOM code).
- IF-DSP 25U (dsp_trxconv) / 25V: board_init reads the straps (BRDV, debug word E0000073) and programs ICOM's 0x18 lists per codec;
  the AK4951 path is unchanged. Model: codec stub `ti18`, runner `--straps`; pincheck group audio18 (all programs, straps 0/1/2:
  ICOM's writes in order, acknowledged, AFOS last). DSP check.sh 137/137. The strap wait is 10 passes (boot_kernel set EPDATA long
  before; 100 passes moved later words a frame: btcheck same / cosim stall60 failed, both PASS again with the baseline margin).
- Firmware: `rx: codec board variant: ...` in the log at every receiver start; console `dsp codec` = the straps and the raw codec
  write log (TWIIRPTL byte per write; the owner's working AK4951 radio reads 30 for the dummy, 70 for every other write).
- Tests: fw 19/19 suites; emulator :8099 and the owner's radio on fw 20261218v17 c4b5a6e5ee3c (bootloader 0.6): straps 1 / 1,
  AK path, USB AF recorded at -33 dBFS. Not verified: a radio of the 0x18 variant (the friend's) - its `dsp codec` output is the
  first evidence.

## 2026-12-18: fw 20261218v18 - WLAN service console, TCP control always on, main-loop hang detector, MODE keys open the pickers

- Service console over WLAN on tcp port 50706 (fixed, one client, beside CI-V / API on 50705): the USB console's commands,
  no echo, CR LF = one line end, telnet negotiation skipped, `civ on` refused there; `wlan status` shows it. No password (the
  WLAN's WPA2 is the protection). Radio: `ver` and `dsp codec` answered over 192.168.12.163:50706.
- TCP control always on (owner): MENU > WLAN has no "TCP control" row; a stored wlanctrl is accepted but ignored.
- Owner's radio stuck in the FT8 screen (~15 s after entering, when the first decode ran): audio on, UI / keys / USB console
  dead, no watchdog reset (so the stuck code kept feeding the watchdog). Cause not found by reading. Hang detector: start.S
  irq_entry keeps the interrupted PC, rtcore_poll counts passes, the 1 kHz tick (hang_tick) after 30 s without a pass takes 8
  PCs 12 ms apart into the no-init area (0x209E0040), writes the fault record (kind 8, main loop hang) and stops feeding the
  watchdog; the next start logs "main loop hung ... PCs". Test fw-boot hang (30.7 s, all 8 PCs in the stuck loop).
- MODE keys (owner): SCOPE / ANALOG / DUAL show the mode in use and open the MODE sheet; a sheet closes back to the screen it was
  opened from (A_BACK, the screen stack). DIGI: the MODE key shows the decoder and opens the new decoder picker DGMODE (7 tiles;
  MULTI moves, push takes; the header label in Q65 keeps submode / period). Goldens of the keyed screens + digi_picker.
- fw-tx txscope: the emulator's longest monitor pass 63 ms with the bound MODE key (within 60 ms with the fixed text on the same
  build): limit 70 ms (the radio reads 14 ms).
- start.S: the irq_pc store only with TX_BUILD (the installer builds start.S without tick.c - the nightly would have failed).
- Tests: fw 19/19 (+ fw-tx / fw-boot / fw-ui on the final build); emulator :8099 package A of 20261218v18 through ICOM 1.41's
  updater RESULT OK, then cf2e7762ba99; the owner's radio on fw 20261218v18 cf2e7762ba99.
- Next (owner): the radio keeps its state over a power-off (VFO A / B, band stacks; saved at POWER off and every 10 min).

## 2026-12-18: fw 20261218v22 - the FT8 hang found and fixed (DIGI screen); the watchdog resets again (v19 .. v22)

- The owner's radio hung in the DIGI screen at the first FT8 decode (UI / keys / USB console / WLAN dead, audio on, no reset).
- Why no reset: wdt_start did not read WRCSR and clear WOVF first (main/bootloader/core/plat.c does, radio 2026-12-07): after any
  watchdog reset (reboot, bootmenu, the hand-over) an overflow no longer reset the radio. Fixed (v21); the hang detectors' records
  had been lost at the owner's power-off.
- Detectors kept: main-loop hang (v18, 30 s), 1 kHz interrupt stopped (v19, irq_watch on OSTM1, armed after confirm), watchdog fed
  without the interrupt (v20, wdt_feed: caller + stack return addresses), and (v21) the last 8 PCs 80 ms after the last feed,
  before the watchdog fires (late_tick; record kind 11, kept unless another detector wrote one). Tests fw-boot 11/11.
- The record on the radio (v21): no feed for 87 ms, section 13 (app), PCs in take() (app/dgview.c) and dg_lines. Cause:
  dg.c put_line stored the line of seq S in slot S - 1, dg_lines reads slot S: at the first decode take() read an empty slot
  (seq 0), last_seq never moved, the loop never ended (in since v0.1; no test read lines that way). Fixed (put_line slot S) +
  take() stops when a read makes no progress. fw-digi ft8 now checks `digi lines` = the newest decodes in order (RED: an empty
  slot last). fw-digi 17/17, fw-ui 9/9.
- v19 irq_watch first used the cycle counter: false alarms on the QEMU emulator (its OSTM1 counter stands still): now OSTM1.
- Emulator :8099 and the owner's radio on fw 20261218v22 bf58cbf0baf8.
## 2026-12-18: USB-D, the USB data mode for the digital modes (owner request "dorob tryb USB-DATA")

- MODE sheet: 11 tiles in a 4 x 3 grid (was 5 x 2); tile 10 = USB-D ("USB-D / USB audio"), application mode MIF_USBD = API
  `O705_MODE_USBD` (11). The mode chip, the status row and the DIGI header show "USB-D". Into USB-D from the sheet / DIGI = FIL1
  (0..3000 Hz); leaving it the same way gives the filter of before back. The band stack's data register = USB-D FIL1.
- RT-core rx.c: the SSB data modes (USB-D / LSB-D) carry their own receive profile: AGC FAST, NB off, NR off; the operator's AGC /
  NB / NR are put aside on entering and restored on leaving (whatever path: API, CI-V 1A 06 / 26, UI, vfo.c).
- RT-core tx.c: keyed in USB-D / LSB-D (USB MOD only, MIC muted as before): 7E 06 bb 00 (no 2.1 / 2.4 kHz SSB low pass, the
  100..2900 Hz band pass of word 22 only), 7E 07 gate off, 7E 08 EQ off; voice settings kept for the next voice key.
- DIGI screen: decoders start in USB-D (was USB). Not possible: bypassing the IF-DSP's peak limiter in the mix source (it only
  bounds the level); no WLAN / BT transmit audio exists for a data mode (USB codec only). LSB-D / AM-D / FM-D have no tile.
- Tests: fw-rx usbd_profile (new) + modes_controls, fw-tx data_mode, fw-input (USB-D tile), fw-civ sets, fw-digi q65_ui; golden
  sheet_mode regenerated (layout changed on purpose).
## 2026-12-18: spot reporting - the radio's decodes to PSKReporter and WSPRnet over the WLAN station (fw 20261218v24 build)

- New `main/firmware/rtcore/spot.c` (docs/API.md 19.4): FT8 / FT4 / JT4 / Q65 / PI4 / WSPR decodes (dg line ring) -> PSKReporter (UDP
  IPFIX to report.pskreporter.info:4739, templates in the first 3 datagrams and hourly, one datagram per 5 min at most on an unaligned
  timer, dedupe call + band per hour) and WSPR decodes -> WSPRnet (HTTP POST wsprnet.org/post/, one per spot, WSJT-X field set, 200 =
  sent, back-off on refusal / 5xx / time-out). Main loop only: DNS, UDP, TCP connect / send / answer in steps (spot_poll max ~5 ms in
  the emulator).
- Keys `mycall`, `mygrid` (owner 2026-12-18: default `auto` = the GPS fix's 6-character square, recomputed when the fix moves; a manual
  4 / 6-character locator wins), `pskrep`, `wsprnet`; live `spotloc`, `spotstat`; console `spot [stat|send]`. MENU > Spots (15th
  tile): My call, My locator (empty = auto), Locator in use, PSKReporter, WSPRnet (WSPR), Status.
- wlan_inc.c: non-blocking outbound TCP (`wli_tcp_open`, `wli_connect_start`, `wli_connect_poll`); one DNS lookup at a time
  (WLI_E_BUSY; ntp.c waits a pass). gps_inc.c: `gps_fix_locator`.
- Tests (emulator only, the network model's DNS names; nothing reaches the real services): fw-digi spot_psk (FT8 fixtures: no call ->
  nothing; datagram 1 with templates, receiver SQ6EMM + the GPS locator KO02mf, 4 senders with dial + audio Hz / SNR / locators / period
  start; datagram 2 after a manual locator: JO81lc, only the new call SP9QRP, sequence 4, same socket and id; pskrep=0 -> nothing),
  spot_wspr (refused -> back-off, then 2 POSTs with the exact fields, 200 -> counted), fw-wlan spot_menu, spot_gps (no fix / KO02mf /
  moved to 51.1 N 17.03 E -> JO81mc / manual wins / gpson=0), budget (+ the 4 keys). Golden menu.png regenerated (the new tile, on purpose);
  fw-input QUICK = group 15 now.
- Not verified on the radio: the real CC3120's sl_Connect event timing and the real services' answers.

## 2026-12-18: fw 20261218v28 - CI-V without DTR, Q65 submode picker, WLAN join without a stall (v26 .. v28)

- CI-V over USB (a tester's WSJT-X got no answer): the data port's session needed DTR high; WSJT-X / hamlib often hold it low
  ("Force Control Lines", DTR / RTS for PTT). Now DTR high OR a received byte opens it (as stock ICOM); DTR high -> low still
  ends the session at once (transmit off). fw-civ no_dtr (RED on v27: no answer). On the owner's radio: rigctl (hamlib 4.5.4,
  model 3085, dtr_state=OFF) timed out on v26 and reads / sets on v28; WSJT-X 2.7.0 (DTR / RTS forced low, PTT CAT) follows
  the radio (tools/wsjtx-docker). The tester confirmed WSJT-X works.
- DIGI: the decoder key held in Q65 opens the period / submode picker (DGSUB.LAY, 15A-C 30A-D 60A-E); stored (dgq65).
  fw-digi q65_ui (RED on v27 without it).
- WLAN: one main-loop pass of 295 ms (sl_WlanConnect's answer) and one of 168 ms (the address read) at every join. Both
  commands are now sent at once and answered in later passes (wlan_inc.c ac_*; other driver calls refused meanwhile).
  `wlan status` names the state of the longest pass; passes over 50 ms are logged. fw-wlan 22/22, fw-time 10/10.
- Suites: fw-digi 19/19, fw-ui 9/9, fw-input 9/9, fw-wlan 22/22, fw-boot 11/11, fw-civ 10/10, fw-console 5/5, fw-time 10/10,
  fw-settings 10/10. Emulator :8099 and the owner's radio on fw 20261218v28 42e17051c342.
## 2026-12-18: the operating state kept over power-off (fw 20261218v25 build)

- Owner: "the radio does not save its settings at power-off; after restart it starts on 7 MHz again; it should remember its state".
  Design and format: docs/API.md 21. The application keeps its state as the LAZY keys `rstate` (VFO A / B frequency, mode, filter,
  the selected VFO, split, step, AF, USB-D's filter memory) and `rstk<band>` (the three stack registers + the one in use, only bands
  that differ from the built-in stacks). Not kept: TX enable, RIT / dTX / XFC + shift, MUTE (owner rules).
- rtcore/eepcfg.c: a lazy change goes into the RAM text only (no 0.5 s commit, never EBUSY); committed 10 min after the first one not
  yet committed (not counted against the 32: at most 6 an hour), with any normal commit, and by `eepcfg_flush()` at power-off.
  rtcore/power.c `power_off()`: TX given back, the application's `app_state_save()` (weak hook: even a tune a moment ago), then the
  synchronous flush (watchdog fed, bounded 1 s, past the 32-commit cap, logged). Console `state` / `state save`.
- App: puts a changed key 2 s after the change was first seen; at the first EV_BOOT asks for rstk0..14 + rstate after the managed
  keys; the receiver starts once rstate is answered (at most 3 s), with the RT-core's VFO A / B / SELECT / SPLIT set before RX_START.
  Every field checked; missing / malformed / other version = today's defaults, the reason in the log (`state: restored 14.074000
  USB-D FIL1 (VFO A)` / `state: none stored - defaults (...)` / `state: not restored (<field>) - defaults (...)`).
- Battery out / power loss without the POWER key: the last commit comes back (at most 10 minutes of operating state lost).
- Tests: new suite fw-state (restore, hook, lazy, bad, flush_cap); RED first (restore: the state after the restart was 7.074 USB FIL2).
  fw-input keys_touch: the double tap's second tap 0.2 s after the first release (was 0.12 s: it raced the ~0.1 s redraw after the
  first tap's retune by a few ms of phase; the 2 s update moved that phase - shown by delaying the pair 10 / 30 ms: fail, 50 / 100 ms:
  pass). fw-console: `state [save]` on a second help line (the first is at the 320-byte line limit).
- fw-tx stall() (test rig): the stall loop now starts at app_poll + 12 with the first three words branching to it - the tick taken
  at the hook can return to app_poll + 8 (its own first instructions had run), where the old loop's strh used an r1 never loaded
  (data abort; cut_heartbeat / swr / id / unlock / console failed deterministically once this build moved the timing; they pass on
  the v24 sources).
- Results (emulator): fw-state 5/5, fw-settings 10/10, fw-input 9/9, fw-ui 9/9, fw-boot 11/11, fw-rx 17/17, fw-civ 9/9, fw-digi
  19/19, fw-wlan 22/22, fw-power 13/13, fw-console 5/5, fw-api 8/8; fw-tx 38/43 before the rig fix, the 5 + cut_timeout / cut_subcpu
  7/7 after it. Power-off flush in fw-state restore (first write ever, with EEPORIG): 345 ms.
- Verified only in the emulator (GT24C1024 model, the QEMU-free rig): the flush timing on the real EEPROM / RIIC0 and the real POWER
  key path are not measured on the radio yet.

## 2026-12-18: fw 20261218v31 - the radio keeps its state over power-off; SPLIT shown; FM narrow by default

- State persistence merged (fw-state 5/5; design in docs/API.md 21): VFO A / B, selection, split, step, AF, the USB-D filters and the
  band stacks; committed at the POWER-key power-off (synchronous, past the 32-commit cap) and every 10 minutes when changed.
- SPLIT (a tester's FM on 145.5 sent nothing: WSJT-X had left SPLIT on, VFO B = 14.074 USB-D without USB audio): every key-up in
  SPLIT shows "SPLIT: TX <frequency> <mode>"; a SPLIT restored at power-on is shown once the receiver runs (owner: kept, but
  visible). fw-civ split_tx_note (RED on v31 before: no message). Reproduced on the owner's radio into the Siglent (50 dB pad):
  SPLIT on, VFO B 14.074 USB-D: nothing on 145.5 nor on 14.074; SPLIT off: 145.5 FM -21.9 dBm (10 %).
- TX into the Siglent on every band at 10 %: 1.84 .. 28.5 MHz SSB tone / CW, FM 29.6 / 51.5 / 145.5 / 433.5, USB 50.1 / 144.3 /
  432.2, AM 7.1 / 145.5 MHz: -21 .. -26 dBm after the 50 dB pad.
- FM (owner): entering FM selects narrow FM (FIL2, FM-N deviation), whatever filter the mode before had; wide FM (FIL1) only when
  chosen. fw-input keys_touch (RED before: FM FIL1 after USB FIL1).
- Suites on the merged build: fw-state, fw-settings, fw-input, fw-ui, fw-boot, fw-rx, fw-civ (11/11), fw-digi, fw-wlan, fw-power,
  fw-console, fw-api, fw-tx 43/43, fw-time. Emulator :8099 and the owner's radio on fw 20261218v31 1cff8c4dc884.

## 2026-12-18: transverters - profiles typed on the keyboard, then full operation as extra bands (fw 20261218v30 build)

- Owner 2026-12-18: "frequency entry in MENU > Transverters must be from the keyboard, not +/-"; "no lower range - only IF (e.g.
  144000 kHz) and TRV RF (e.g. 10368000)"; "TX delay up to 500 ms, minimum 10 ms, typed"; then "full transverter operation;
  transverters are additional BANDS selectable with the BAND key". Details: docs/API.md 21.
- MENU > Transverters (menu.c): a profile = Radio IF + Transverter RF (kHz), LO derived (RF - IF), LO error (Hz), TX delay (0 or
  10..500 ms), Power limit (mW). New item kind K_NUM: typed on KBD.LAY's digits page with the current value, OK checks the range
  (refused: the message, the keyboard stays), CANCEL keeps the old value. Stored `xvtrN=v2,name,if,rf,loerr,txdelay,pwr`; the old
  6-field line still loads (RF = the old RF from). The profiles' defaults (XVTR1..4) were never set at start (empty names): now
  set before the stored lines load.
- New `main/firmware/app/xvtr.c`: a configured profile is a band (BAND sheet: 4 tile rows, tiles 16..19 = the profiles that are
  bands; MULTI / band.next step through them). Active: the radio tunes the IF, the screen shows and the FREQ entry takes the RF
  (RF = IF dial + (RF - IF) + LO error), its own register; a normal band leaves it. TX allowed, RF power capped at the power limit
  (1 % = 100 mW of the 10 W scale; limit 0 = TX inhibited, the default; < 100 mW refused); txdelayx (RT-core key, another change)
  sent on activation / 0 on leaving. DIGI: the decoders' dial = the RF (dg dial / rf_hz now 64 bit; PSKReporter skips lines above
  4.29 GHz: its frequency is u32). CI-V keeps the IF. Hooks xvtr_active() / xvtr_activate() for the radio state persistence (rstate).
- Tests (RED first on the v28 sources): fw-ui xvtr_kbd (old line loads, IF / RF / TX delay / LO error typed, letters, RF = IF, 400 GHz,
  TX delay 5 / 501 refused, CANCEL, the stored v2 lines in block S), fw-input xvtr_band (10G band: IF 144 MHz, 10.368.000.000 shown,
  dial, typed 10368.2 -> IF 144.2, 10900 refused, 40 m restores its stack, MULTI skips unused profiles, LO error +150, DIGI dial = RF),
  fw-tx xvtr_tx (limit 0 / 50 mW refused, 3000 mW keys at 30 %). Goldens regenerated on purpose: xvtr (the profile screen without the
  RF range), band (4 tile rows); new xvtr_10g.
- Not on the radio yet; no transverter connected anywhere. Limits: a PC program's CI-V PTT keys at the RT-core's own power (not capped);
  sideband-inverting transverters not supported.
- Suites on the 20261218v30 build (source id 4a8e09d2965b): fw-ui 10/10, fw-input 10/10, fw-settings 10/10, fw-console 5/5, fw-tx 44/44,
  fw-civ 10/10, fw-rx 17/17, fw-wlan 22/22 (budget: the v2 xvtr lines), fw-digi 17/19 + spot_psk / spot_wspr after the tests call
  dg_set_dial with a 64-bit argument (r0 low, r1 high) = 19/19. Baseline v28 sources: the same except fw-tx meter_release once (timing).

## 2026-12-18 night: fw 20261218v37 - transverter bands merged; the active TRV band kept over power-off

- Merge of the transverter work (docs/API.md 22): keyboard entry, profile = IF + RF, TX delay 0 / 10..500 ms, transverters as extra
  BANDs (RF shown / tuned / typed, own register, TX capped by the power limit, txdelayx), decoders / spots on the RF (64-bit dial).
- The state persistence now keeps the active TRV band (rstate ";x=N", optional; app/xvtr.c xvtr_resume on the restored IF dial).
  fw-state trv (6/6).
- fw-power chg_fast_full: a test race (the charger manager decides in one pass and writes ChargeOption0 a pass later, ~2 ms; the
  0.25 s sampling could land between); the test now waits for the manager cycle (settle). Firmware unchanged; 13/13.
- State persistence confirmed on the owner's radio (14.074 USB-D, then 18.130 USB came back after POWER off / on).
- Suites: fw-state 6/6, fw-settings, fw-input 10/10, fw-ui 10/10, fw-boot, fw-rx, fw-civ 11/11, fw-digi, fw-wlan, fw-power 13/13,
  fw-console, fw-api, fw-tx 44/44, fw-time. Emulator :8099 and the owner's radio on fw 20261218v37 e3bb6f69af26 (muted, TX off:
  antenna connected overnight).
## 2026-12-18 night: fw 20261218v32 (worktree branch) - more decoders on the DIGI screen: RTTY, NAVTEX, ACARS, PSK, SSTV, WEFAX

- Owner: "more built-in decoders: RTTY, SSTV, ACARS and other useful ones". Own code, GPL-3, `main/firmware/dg/dgx*.c` (nothing
  ported; standards only). Design and the reusable patterns (continuous decoder, picture view): main/digi/INTEGRATION.md 7a;
  interface: docs/API.md 23 (after the merge). APRS went to another agent (scope change); no APRS code here.
- RTTY (45.45 / 50 / 75 Bd, 170 / 850 Hz, reverse): shared FSK receiver (dgx_fsk.c: spectrum search + AFC, matched
  correlators, linear ATC). Host: the same copy as minimodem at -4 / -6 dB (2500 Hz). fw-digi rtty (+10 dB exact), rtty_weak (-6 dB,
  characters 86 %), rtty_850.
- NAVTEX / SITOR-B (518 / 490 / 4209.5 kHz): CCIR 476, FEC by time diversity, bit clock DPLL, alignment / inversion / DX-RX parity
  found by itself; ZCZC / NNNN, the subjects, the message list (`digi msgs`), repeats of a good copy not shown. fw-digi navtex (+10 dB
  exact, the repeat suppressed), navtex_weak (-3 dB exact).
- ACARS (131.725 MHz AM + channel list): AM envelope from the IQ, one-bit differential MSK detection, SYN search on every sample
  phase and both tone mappings, parity + BCS (one parity error corrected). Host: all 7 blocks of acarsdec's own test recording
  (real signals). fw-digi acars (+20 dB, 3 blocks exact), acars_weak (+11 dB). ~3 dB behind a coherent detector (acarsdec).
- PSK31 / 63 / 125: strongest signal (spectral centroid), early-late timing, AFC, quality squelch, varicode checked against the
  published table. fw-digi psk31 (+10 dB exact), psk31_weak (-9 dB, 93 %), psk63_125 (exact).
- SSTV (Martin M1 / M2, Scottie S1 / S2 / DX, Robot 36 / 72, PD90 / 120 / 180; LSB below 10 MHz) and WEFAX (120 LPM, IOC 576 / 288,
  APT start / stop, phasing): FM tone demodulator on the IQ, sync-tracked timing (no slant at +-80 ppm). One picture in the arena,
  the new view ui/DGIMG.LAY, saved by the RT-core as `\OPEN705\IMG\SSTV0001.BMP` / `WEFAX0001.BMP` (new in-chip message
  O705_MSG_IMG_SAVE, rtcore/imgsave.c, 4 rows a pass). fw-digi sstv_m1 (+15 dB, error 16 / 15 / 17 of 255, BMP checked on the
  emulated card), sstv_r36 (+12 dB), wefax (+15 dB, error 13). Host: M2, S1, S2, R72, PD120 decoded as well.
- DIGI: picker of 13 tiles (goldens digi_picker, digi_picture; merged in v44 into the paged picker of the continuous decoders); RTTY / NAVTEX / PSK choices on the header label; channel modes
  (NAVTEX, ACARS, WEFAX) step with BAND. No new decoder line ever goes to PSKReporter (spot.c mode filter).
- CPU (emulator, 192 MIPS): longest dg_poll pass 6.3 .. 9.4 ms with any of them (FT8 6.3, CW 7.4); imgsave_poll <= 7.9 ms.
- Not verified on the radio: the IQ centre in AM / FM / LSB (assumed = the dial), real off-air signals (all tests are generated
  signals, ACARS also a real recording on the host). Open: QPSK31, picking a PSK / RTTY signal on the waterfall, SSTV without a VIS,
  WEFAX 60 / 90 LPM.

## 2026-12-18: fw 20261218v29 - the [ALC/SEND] jack: amplifier keying (TRAS), external PTT (SENI), TX delay

- Until v28 the firmware kept TRAS (P5_0) low and never read SENI (P5_1): an amplifier on the SEND jack was never keyed, a footswitch
  on it did nothing. Hardware from the service manual (p77 jack, p80 / p88 circuit, p85 balls A11 / B11) and stock 1.40 (PM5 bit 0
  output; P5_1 = 1 keys): TRAS high = SEND to ground (Q31 / Q32), SENI high = TXIO pulled low (Q172).
- SEND output (`sendout`, default on): TRAS high at every key-up from any source before the TX request, SCTXS and the drive; low only
  after the drive is 0 and SCTXS low; never left high (interrupt guard, interlocks, tx_safe). TX delay per band group HF / 50 / 144 /
  430 MHz (`txdelayhf` .. `txdelay430`: OFF, 10 .. 30 ms, stored) and the transverter's `txdelayx` (0 or 10 .. 500 ms, RAM, set by the
  application): SEND closes at the start of the key-up set-up (~135 ms, nothing transmitting) and the rest waits as a state (no busy wait)
  until the delay is over - a delay shorter than the set-up adds no PTT -> RF latency; a key-down / abort / lease loss in the delay =
  TRAS low, nothing transmitted.
- SEND input (`sendin`, default on): debounced in the 1 kHz interrupt like the mic PTT, ignored until seen open after power-up and
  while our own TRAS holds the line; EV_KEY SEND -> the application keys PTT(source SEND) through every gate (TX enable, txtimeout,
  the interlocks); un-keyed when it opens; TRAS not driven then. Console `send` / `tx send`. MENU > Receiver: SEND output, SEND input,
  TX delay HF / 50 MHz / 144 MHz / 430 MHz. docs/API.md 24 (after the v45 merge).
- Tests (RED on v28 first): fw-tx send_out / send_in / send_echo / send_menu / send_breakin, refused + data_mode (PTT source 4 now SEND, 5 EINVAL), fw-civ
  ptt_send, fw-settings send_keys. Emulator: SENI = the external switch OR our TRAS (as the hardware).
- Aviation band (owner 2026-12-18 night): 108-137 MHz transmit blocked by default in the RT-core's gate (every source; reason O705_TXR_BAND,
  CI-V FA); stored `txair=1` (MENU > Receiver > Airband TX) unlocks. `o705_tx_freq_class()` (api/o705api.h; app `rad_tx_class`, console
  `tx class`): 0 amateur band, 1 outside (warning), 2 not possible - for the frequency colours. Tests fw-tx airband, fw-civ ptt_air.
- Suites on e3b3f5448dea: fw-tx 49/49, fw-civ 12/12, fw-bt 22/22, fw-boot 11/11, fw-input 9/9, fw-ui 9/9 (no golden changed), fw-settings
  11/11, fw-ext 8/8, fw-api 8/8, fw-console 5/5. fw-input keys_touch failed (scope double tap: FD 15 not answered, the second tap
  late) with the Airband TX row placed right after TX enable and passed with it after TX time-out: a timing-sensitive spot, not
  understood yet.
- Not checked on the radio yet: the real TRAS / SENI levels (owner: a meter on the jack tip while keying; a switch to ground).

## 2026-12-19: fw 20261218v45 - the [ALC/SEND] jack merged; no TX filter path 200-390 MHz = blocked

- Merge of the SEND / TX delay / airband branch (v29 there; docs/API.md 24, renumbered from 21): TRAS amplifier keying, SENI
  external PTT, TX delay per band group, txdelayx (the transverter code of v37 sends it; now the RT-core takes it: fw-input
  xvtr_band checks the RT-core's "txdelayx 300 ms" on activation and 0 on leaving), aviation band lock (txair), o705_tx_freq_class.
- Owner 2026-12-19 ("the filter cuts it"): no transmit filter path = class 2, refused by the RT-core gate for every source
  ("TX blocked: no TX filter for <f> MHz"). Service manual: RF UNIT 3/3 p.91 drive filters TXf 74.8~200 MHz and 390~470 MHz,
  0.03~75 MHz for HF / 50 / 70 MHz (FILTER UNIT p.95, PA-A 1/3 p.92) -> blocked 200..390 MHz (390..400 MHz has the UHF path).
  Below 1.8 MHz stays a warning (the 0.03~2 MHz low-pass exists; NOLPF = the 2nd harmonic passes). fw-civ ptt_nofilter (300 MHz FM
  -> FA; 26.965 MHz keys with the warning), fw-tx airband class table + 199 / 300 / 395 MHz.
- Emulator: the SubCpu model sends one frame per offer (emu/uimodel/board.py, the coordinator's fix): the dropped reply made a
  SET_FREQ block the main loop 303 ms and lose a touch (fw-input keys_touch scope double tap). Firmware unchanged by it.
- Suites on 20261218v45 (source id 0dfb5116732a): fw-tx 50/50, fw-civ 14/14, fw-bt 22/22, fw-boot 11/11, fw-input 10/10,
  fw-ui 11/11, fw-settings 11/11, fw-ext 8/8, fw-api 8/8, fw-console 5/5, fw-state 6/6, fw-digi 32/32.

## 2026-12-19: fw 20261218v46 - one common UI style merged (docs/UI_CONSISTENCY.md)

- Merge of the UI consistency branch (the home screen as the model: chips everywhere, one state marking, 8 px margins / 6 px gaps,
  header y 0..22 with a rule, key rows y 226..270 at 44 px, label_b font). Applied to the screens that came after the audit:
  DGMODE (paged picker, MORE key on the grid, the open MODE key marked), DGIMG (picture view), XVTR (8 rows of 24 px); BAND unchanged.
- Goldens regenerated on purpose (each looked at): xvtr, xvtr_10g (the XVTR profile screen in the common style), digi_picker (paged
  picker, header + MODE + MORE keys), digi_picture (picture view); digi from the UI branch. Every other golden of the UI branch as it
  was there. band unchanged.
- Suites on 20261218v46 (source id aa68d4290ace): fw-ui 11/11 (menus / digi / digi_x / xvtr_kbd failed only on the 5 goldens above
  in the first run; re-run after the deliberate update: pass), fw-input 10/10, fw-digi 32/32, fw-tx 50/50, fw-settings 11/11,
  fw-console 5/5, fw-state 6/6, fw-power 13/13.

## 2026-12-19: fw 20261218v47 - the main frequency coloured by TX status (owner request)

- app/view.c (both frequency widgets, the home screens' main frequency): rad_freq_tx_class() = rad_tx_class(rad_tx_hz) (split / dTX
  included), on a TRV band the profile (TX possible = 0, else 2). Class 0 = the colours as before; 1 (outside the amateur bands,
  TX with a warning) = palette `txwarn` for the whole number; 2 (TX not possible: airband locked, 200-390 MHz, TRV limit 0) = `txoff`.
  DAY / PHOSPHOR / AMBER: txwarn #FFB000, txoff #808080; NIGHT: #FF0000 normal / #B00000 / #600000 (THEME_*.PAL, named slots).
- Note: DAY's accent (the MHz digits) is #FFB224, very close to the approved amber - an out-of-band frequency differs in that theme
  mostly by the kHz / Hz digits turning amber too.
- fw-ui freq_txcolour (RED first on v46): dominant colour of the main frequency at 14.074 / 26.965 / 118.1 AM / 118.1 txair=1, DAY and
  NIGHT, TRV limit 0 / 3000 mW. No golden changed.
- Suites on 20261218v47: fw-ui 12/12, fw-input 10/10, fw-state 6/6, fw-tx 50/50.

## 2026-12-19: fw 20261218v48 - URGENT: no tuning into 200-400 MHz, the PLL lock wait without blocking (docs/API.md 25)

- Owner bug on the radio (v45 / v46): 100 kHz steps down from 400 MHz slowed the UI, S-meter HELD, grey frequency:
  `rx: HELD (PLL not locked), 343800000 Hz FM`. Two faults: the radio was tuned into 200-400 MHz (no receive path, the LMX2571
  does not lock), and every retune there blocked the main loop up to 300 ms in ifd_lock_wait.
- Fix: one table of the receivable ranges (o705api.h o705_rx_ok / o705_rx_clamp; SM p.76, p.93); RT-core ERANGE / CI-V FA; the app
  jumps the gap on the step grid, refuses a typed frequency in it; the lock wait runs in rx_poll (lock_watch), HELD after 300 ms;
  SET_FREQ coalesced (only the newest tuned), one retune a pass.
- Tests (RED on v47 first): fw-rx retune_burst (v47: one pass of 2458 ms; v48: RT-core part <= 15 ms, pass <= 40 ms with the app's
  redraw - the asked "< 20 ms for the whole pass" is not reachable while the app redraws the frequency in ~22 ms; the test checks
  the RT-core's part < 20 ms and the pass < 60 ms), fw-input rx_gap (400.000 - 100 kHz = 199.900, back 400.000, 343.8 typed refused),
  fw-civ rx_gap (05 300 MHz / 25 00 343.8 MHz FA, 199.9 / 400 FB).
- Test changed because two features now interact (not weakened): fw-civ ptt_nofilter keyed CI-V at 300 MHz (v45: FA by the no-TX-
  filter gate); since v48 300 MHz cannot be tuned at all, so the test now expects SET_FREQ 300 MHz = ERANGE; the gate's class 2 for
  200-390 MHz stays covered by fw-tx airband (`tx class 300000000` = 2) and the 26.965 MHz part is unchanged.
- Owner 2026-12-19: TX class 1 (outside the amateur bands) is ORANGE #FF7A00 in DAY (amber #FFB000 was too close to DAY's accent
  #FFB224) and in AMBER (its accent / cyan are amber); PHOSPHOR keeps #FFB000, NIGHT its reds. fw-ui freq_txcolour checks DAY, NIGHT
  and AMBER.
- Suites on 20261218v48 (source id 41642333e153; final bc4022954d35 = + the orange palette and a comment): fw-rx 18/18, fw-input
  11/11, fw-tx 50/50, fw-state 6/6, fw-digi 32/32, fw-ui 12/12 and fw-civ 15/15 (re-run on bc4022954d35).

## 2026-12-19: fw 20261218v49 - the transverter power cap for every TX source (txcapx)

- New live RT-core key `txcapx=0|1..100|block` (RAM, 0 at power-up): min(power, cap) at every key-up and every TX_ARM from any
  source (CI-V 1C, USB / WLAN / BT sessions, mic PTT, SEND input, console); `block` refuses every key-up ("TX blocked: transverter
  profile power limit 0"). The application sets it with the TRV band (power limit mW / 100; < 100 mW = block), 0 when the band is
  left, and again before each of its own key-ups. docs/API.md 22 (the old "CI-V keyed TX is not capped" limit removed) and 24.
- fw-civ ptt_xvtr_cap (RED on v48: keyed at 100 %): 10G 300 mW -> txcapx=3, CI-V RF 100 % keys at 3 %; limit 0 -> block, 1C 00 01
  FA; TRV left -> 0.
- Suites on 20261218v49 (source id 8f6540d7ca2d): fw-tx 50/50, fw-civ 16/16, fw-input 11/11, fw-state 6/6.

## 2026-12-19: fw 20261218v50 - smoother, finer waterfall and 3D scope merged (docs/WATERFALL.md)

- Merge of the waterfall branch (b796691: interpolated bins, dithered colour map, frame-locked cadence, 3D at 10/s with glide; its
  11 goldens regenerated there on v48, deliberately). No conflict with v49; no golden of mine changed.
- Suites on 20261218v50: fw-ui 13/13 (+ wfall_perf), fw-input 11/11, fw-rx 18/18, fw-digi 32/32, fw-state 6/6, fw-boot 11/11,
  fw-tx 50/50. Image 71 %.

## 2026-12-19: fw 20261219v07 - ONE FPGA image + ONE IF-DSP program for the radio session (docs/RADIO_SESSION_FPGA.md)

- Merged onto main v50: WFM + RDS (c64b395), wide IQ / DVB-S (cfb07e6) + DATV pictures (95ba195), DV-DSP (e21661f: program 1.3
  O705DV13), the PMR446 tone squelch's IF-DSP part only (7f80d65 dsp/; its app part is left to the integrator).
- FPGA **OWN22AT** 9565d86d (396 896 B, VERSION 46441708): RDS + wide IQ + DV boot buffer; the DV words moved AB / AC -> **AD / AE**
  (they clashed with the wide IQ words); 21 495 LE (87 %, the plain merge was 24 476 = 99 % and missed timing on 3 of 4 seeds),
  50 / 66 M9K, clk64 slack +1.87 .. +2.36 ns over four seeds, pin check PASS (fpga/STATUS.md). `sim/run_all.sh` 361 / 361.
- IF-DSP **25W** c6861a06 (131 424 B) = 25U + wide.inc + the tone squelch 7E 0B; `dsp/check.sh` 127 / 127 (cosim txpoll stall60
  now over four stall seeds, dsp/STATUS.md).
- Emulator: the rigs' `call` (emu/diag/rig.py, and svcemu.Machine.call) keep d0-d31 + FPSCR; fw-datv's own wrapper removed.
  fw-api boundary test knows the DATV API and copies main/h264 for the planted-include build.
- BSS: the product firmware's FPGA store 448 KiB (-DMB_FPGA_MAX=0x70000u; diag keeps 512 KiB): BSS 87 % (90.3 % before, over the
  90 % sizecheck). Image 88 %.
- Known red, NOT from this merge: fw-time lf_session (the e-CzasPL session ends at once "stopped: tuned away", the mode still LSB
  right after `time lf eczas`) fails the same way on main v48 built alone (2026-12-19).
- RX health watchdog (rtcore/rx.c `health`): the "no scope frame for 2 s" and "one restart in 20 s" tests compare signed now - a
  restart that ran inside the same pass (sc_t_frame / rx_restart_ms newer than the pass's t) read as 49 days and restarted the
  receiver a second time at once (fw-dvdsp restart after the merge: the main loop then sat in the second restart).
- Emulator suites on the final image (md5 02f9ef2c6ef6ae18683c89cce11be815, source id e87b2a5cddb4): 23 of 26 green - fw-boot 11,
  fw-rx 18, fw-noicom 5, fw-settings 11, fw-console 5, fw-input 11, fw-power 13, fw-state 6, fw-tx 50, fw-usb2 4, fw-civ 16, fw-ext 8,
  fw-wlan 22, fw-bt 22, fw-datv 8, fw-rds 2, fw-platform 3, fw-iq 10, fw-iqw 12, fw-digi 32, fw-dec 9, fw-dvdsp, fw-dvsim.
  Red: fw-api boundary (app/view.c calls ccnt_read - main v50 alone fails the same way), fw-time lf_session (main v48 alone fails
  the same way), fw-ui home / home_b / wfall_perf (main v50 alone passes): the 3D history snapshots main_night / main_10ghz /
  main_999ghz differ in the scrolled noise only (deterministic, same scene) and one history-line interval is 160.3 ms against the
  160 ms limit (9.3 lines/s against 9.7 on main; longest main-loop pass 12.85 against 12.31 ms) - the merged features' extra
  main-loop work in the emulator. Goldens NOT regenerated: left to the waterfall / integration owner.
- main v51 / v52 (FreeDV + codec2) do NOT fit together with this: merged (f3b76af) the link overflowed the 2 MiB image region by
  22 816 bytes (the 90 % sizecheck would need ~232 KB less). The merge is reverted (c552f77); v07 = main v50 + the features above.
  To combine them later "revert the revert" and make room (the DATV H.264 module is 260 KB compressed; the FPGA image 397 KB).
## 2026-12-19: fw 20261218v51 - FreeDV digital voice merged (700D / 700E / 1600, codec2 1.3.0 port; docs/FREEDV.md)

- Merge of the FreeDV branch (5aa9414): main/codec2, main/firmware/fdv, app/fdview.c, FDV.LAY, rtcore/apath.h + apath_stub.c (kept:
  the real PCM paths come with the APRS work), MODE tile 12, suite fw-fdv. Conflicts: the screen / action / bind enums (SC_FDV = 21
  after DGIMG, A_FDV, B_FDV appended), Makefile (both object sets), main.c (fdv poll + the SEND hook), test_all.sh, README.
  FDV.LAY restyled to the common UI style; fw-fdv's SC_FDV and uirig's SC table follow the new screen number.
- Image 1771576 bytes = 84.5 % (v50: 71 %). The next queued merges (decoders-3, APRS, PMR, CW neural) do not fit under the 90 %
  sizecheck: they wait for the module system (coordinator 2026-12-19).
- Suites on 20261218v51: fw-fdv 13/13, fw-ui 13/13, fw-input 11/11, fw-digi 32/32, fw-tx 50/50, fw-boot 11/11.

## 2026-12-19: fw 20261218v52 - decoder headers without status noise (owner)

- DIGI / DGMODE / DGSUB / DGIMG headers: the "wait IQ / wait time / decoding, N lines, skip N" field is gone; it shows only what is
  wrong, in the accent: "decoder fault", "no signal path (IQ)" (no IQ 3 s after the start), "no time sync" (a period decoder
  without UTC 3 s after the start). FDV: the CPU line removed. The counters stay in the console (`digi stat`, `fdv`).
- Goldens regenerated on purpose (looked at): digi, digi_picker, digi_picture (the emulator's DIGI test has no IQ stream, so the
  header now says "no signal path (IQ)"); main_10ghz, main_999ghz (the 3D surface of the new waterfall is captured at another
  frame: the image's timing moved - only the scope area differs).
- Test timing fixes (not weaker checks): fw-fdv rx_case lets the firmware process the IQ sets already received before the status
  (1600: 130 / 133 sync frames between builds by the main loop's phase); fw-ui wfall_perf compares rows painted and lines pushed
  within one count of the 3 s window (30 / 29 on v52).
- Suites on 20261218v52: fw-ui 13/13 (after the golden update), fw-digi 32/32, fw-input 11/11, fw-fdv 13/13.

## 2026-12-19: fw 20261218v53 - loadable modules (docs/MODULES.md); FreeDV and the neural CW reader are modules

- Merge of the module system (1082808: o705mod ABI 1.0, modules linked at 0 + relocations, O705MODZ containers after the resident
  image in the FWM payload, manifest SHA-256, rtcore/mod.c, `mod` console, fw-mod). It carries FreeDV (FDV module, the int-fdv merge
  of v51) and the neural CW reader (CWNN module, the CW branch's state then). Conflict: dgview.c B_DG_INFO (kept v52's: only
  problems shown; the CW engine name is no longer in the header).
- Resident IMAGE 1 572 872 B = 75 % (v52: 84.5 %); FWM payload 2 000 942 B (resident + module directory); the .fwm 2 001 198 B
  (above ICOM's 0x110000 package-A limit: release packaging unchanged, the owner decides).
- fw-api boundary: fdview.c may include fdv.h (the test now allows fdv.h / fdv_* like dg.h / dg_*, as the Makefile's rule); the
  waterfall's app/view.c read the RT-core's ccnt_read directly - now api_cycles(), an API alias label of the same code in start.S
  (instruction-identical: the waterfall timing tests are sensitive to a single extra call - a C wrapper made fw-ui wfall_perf fail
  by two late frames). The planted-include check copies the whole main/ (the Makefile includes ../modules and ../codec2).
- Golden regenerated on purpose: scope_3d (the 3D surface captured at another frame; only the scope area).
- Suites on 20261218v53: fw-mod 9/9, fw-fdv 13/13, fw-digi 33/33, fw-api 8/8, fw-console 5/5, fw-boot 11/11, fw-ui 13/13 (after
  scope_3d), fw-input 11/11, fw-tx 50/50, fw-state 6/6.

## 2026-12-19: fw 20261218v54 - the CW skimmer (rows per signal, cheap channels, spots, RBN telnet) on the module system

- Merge of the CW branch's skimmer (1d1e632) onto v53: the neural reader's new code goes into module CWNN (exports v2: + covers,
  used by the resident skimmer channels); dg/cwnn_rows.c, dg/cwnn_skim.c, app/cwview.c and rtcore/rbn.c (the RBN telnet port,
  docs/RBN.md) stay resident. fw-digi cw_rows: its diagnostic read of cwnn_dbg is optional (the variable is in the module now);
  its golden mask follows DIGI.LAY's common style; golden digi_cw_rows made on this build (looked at).
- Fix (real regression found on the combined decoders-3 + APRS + PMR build: fw-settings eepcfg_poll 27 ms, limit 15 ms): the first
  settings commit could start before anything had read ICOM's calibration block, so c_begin's cal_get() did the ~20 ms I2C read
  inside a commit step. Now rtcore_poll reads it once right after confirm(), on its own pass, before eepcfg_poll can commit.
- DIGI header: "no time sync" only for the period decoders (FT8 .. Q65); CW and the stream decoders run without UTC.
- fw-ui wfall_perf (coordinator decision): 6 s windows, at most 2 intervals > 25 % off the mean (the same strictness per second as
  1 in 3 s; the 3 s window flipped with the main loop's phase); rows painted vs lines pushed within one count of the window
  (+ the per-second rounding). The 3D goldens main_10ghz, main_999ghz, main_night regenerated (3D frame phase, scope area only);
  the waterfall agent makes the 3D cadence deterministic.
- Suites on 20261218v54: fw-digi 35/35, fw-ui 13/13, fw-input 11/11, fw-settings 11/11, fw-boot 11/11 (final build); fw-mod 9/9, fw-state
  6/6, fw-wlan 22/22, fw-console 5/5, fw-api 8/8 (the build before the DIGI header line).

## 2026-12-19: fw 20261218v55 - decoders group 3: JS8, JTTY (modules), SELCAL, ALE 2G

- Merge of a786af09 (JS8 Normal / Fast / Turbo / Slow, JTTY; the ALE Gray-code fix; HFDL staged, not built) with the JS8 and JTTY
  decoder cores as modules JS8 / JTTY (main/modules/js8, jtty: js8dec / js8msg / jtty* + digi_math / digi_fft compiled in); the
  library's period glue stays resident and calls them through digi_js8_core() / digi_jtty_core() (-DDIGI_CORE_IN_MODULES in the
  firmware; host builds use the linked core: the host tests unchanged). docs/MODULES.md 7.
- SELCAL and ALE (digi_x.h; dec_selcal.c / dec_ale.c moved from xstage/hf to src/modes, registered in dec_x.c) run through dg_dec.c:
  DG_SELCAL 22 / DG_ALE 23, picker tiles (3 pages), BAND steps through the NAT SELCAL / amateur ALE channel lists. New fw-dec tests
  hf_iface, selcal, ale_call, ale_amd on fixtures from the host generators (test_hf selcal_files / ale_files). NOTICE: "ALE preamble
  values / second-half inversion as gr-ale (GPL-3)".
- fw-mod: list expects JS8 / JTTY; clients: JS8 loads (83 ms), JTTY (33 ms), a switch puts the other one.
- Goldens regenerated on purpose: digi_picker ("MORE 1/3"), main_10ghz, main_999ghz, main_night, scope_3d (3D frame phase).
- Resident 76 % (1 597 960 B); .fwm 2 112 633 B.
- Suites on 20261218v55: fw-dec3 6/6, fw-jtty 3/3, fw-dec 13/13, fw-digi 35/35, fw-ui 13/13 (after the goldens), fw-input 11/11,
  fw-boot 11/11, fw-mod 9/9 (after list / clients), fw-settings 11/11.
## 2026-12-18: fw 20261218v35 - APRS + D-PRS receive / transmit, offline OpenStreetMap maps (docs/APRS.md)

- APRS receive: the IQ stream (12 kS/s, the whole FM channel) -> FM discriminator + Bell 202 AFSK demodulator + HDLC + AX.25 on the
  CPU (main/firmware/dg/aprs_*.c); parser for positions (uncompressed / compressed / Mic-E / with time), objects, items, status,
  messages / acks, weather, NMEA; station list with distance / bearing (fixed position or EV_GPS), messages to my call stored and acked.
- APRS transmit (off by default; MENU > APRS > Transmit + TX enable): beacons (BCN, every N min, smart beaconing), messages with 3
  tries until the ack, acks. NEW generic transmit path: the RT-core's transmit sample stream (rtcore/txa.c, docs/API.md 22): the CPU's
  samples over DCR_PLAY into the IF-DSP (`7E 02 01 00` audio / `7E 02 02 00` FM baseband IQ), un-key at the end of the samples; every
  TX gate unchanged. Ready for FreeDV (audio format for SSB); the receive-audio stream is reserved (API 22.2, needs an IF-DSP word).
- D-PRS: D-STAR GMSK modem + header FEC + slow data on the CPU (dg/dstar.c), receive into the same list, D-PRS beacon transmit
  (GMSK through the same stream). No voice. Not yet checked against an ICOM radio in DV.
- Maps: tools/maps/mkmap.sh (one command, Docker: osmium + a pure-Python renderer) makes \OPEN705\MAPS\MAP.PAK from a Geofabrik
  extract; the MAP screen (MPAD held): tiles from the card, markers, drag / zoom / arrows / ME, tap = details; works without a pack.
- New suites: fw-aprs (emulator: RX of 8 packet types + noise, TX on the DCR_PLAY wire decoded = the expected frame, loopback,
  message ack, TX gates, D-PRS RX / TX loopback, map goldens, screens, the map tool), fw-aprs-host (host modem / parser / D-STAR),
  fw-aprs-ref (multimon-ng decodes the firmware's AFSK, also as captured from the emulated wire).
- Not on the radio yet (TX ban tonight): the first real APRS beacon (into the Siglent / a dummy load first) and an off-air RX check
  on 144.800.
- Found, not fixed (not APRS code): fw-time/dcf77 hangs the main loop at 106.9 s with this build (watchdog reset; base e5ca00d
  passes, and so do builds with a few bytes more or less code): the stack is dg_poll -> dg_lf_poll -> digi_dcf77_step (make_fix:
  `(int64_t)(c + 0.5)` in softfp = the soft-float libgcc __fixdfdi / __fixunsdfdi) -> __aeabi_dmul spinning in its denormal
  normalisation loop (Thumb `it eq` loop). Timing / layout dependent; on the radio it would be a watchdog reset during a DCF77 sync.
  Suggested: do the conversion without libgcc (int64 from two float halves) or build digi_dcf77.c with the double conversion in VFP.
- FreeDV PCM paths (rtcore/apath.h of the FreeDV branch) implemented on the transmit stream: TX audio (+6 dB, joins a running voice
  transmission, closes at the un-key; fw-aprs/apath_tx); microphone to the CPU and CPU audio to the speaker need IF-DSP words that
  25U does not have (docs/API.md 22.7: proposed 7E 0B / 7E 0C).

## 2026-12-19: fw 20261218v56 - APRS / D-PRS / map merged; an emulator IT-block fix; FREQ + MODE in one RT-core pass

- Merge of acfca99 via int-aprs: APRS 1200 (RX / TX path via txa.c / apath.c, resident), D-PRS, the offline map (MAP.PAK), screens
  SC_APRS 22 / SC_MAP 23 (after SC_FDV), the MENU group APRS. APRS stays resident: ~54 KB code (aprs, aprs_db / dg / modem / parse,
  dstar, map, aprsview) = 2.6 % of the image, and its beacon / digipeater / message state runs in the background while any screen is
  shown - a module would have to stay loaded all the time APRS is on. (Its picture parts, map.o + aprsview.o ~10 KB, are a later
  candidate.) fw-aprs: the screen checks by name (uirig SC + APRS, MAP) instead of the branch's numbers; goldens aprs_list,
  aprs_details, aprs_msgs, aprs_map, aprs_map_nopack, menu (APRS group) regenerated on purpose (the common key-row style, looked at).
- Emulator fix (emu/svcemu.py _it_fix): Unicorn can stop a chunk INSIDE a Thumb IT block, but its CPSR read lacks the IT state, so
  the rest of the block ran unconditionally. Seen in libgcc __aeabi_dmul (ittte ne) called by the DCF77 decoder: the denormal path for
  two normal operands, an endless loop, watchdog reset at random times (fw-time dcf77 failed on v53 and v55, passed on v54). The IT
  state is recomputed from the code and written back with the CPSR (Unicorn honours it). Not a firmware bug.
- Fix (regression from v48, found by bisection): RT-core port_poll ended its pass after every SET_FREQ, so a SET_FREQ + SET_MODE pair
  (time lf, ...) got an EV_STATE in between with the new frequency and the OLD mode, and the app took the old mode back ("tuned away":
  fw-time lf_session). Now still one retune a pass, but the other commands after it go in the same pass.
- Resident 77 % (1 611 756 B); .fwm 2 124 921 B.
- Suites on 20261218v56: fw-aprs 10/10, fw-aprs-host, fw-digi 35/35, fw-ui 13/13 (scope_3d_multi regenerated: 3D phase), fw-input
  11/11, fw-settings 11/11, fw-boot 11/11, fw-api 8/8, fw-tx 50/50, fw-fdv 13/13, fw-time 10/10, fw-state 6/6, fw-mod 9/9, fw-rx
  18/18, fw-civ 16/16, rel-policy (inst-policy 533 checks).

## 2026-12-19: fw 20261218v57 - waterfall: continuous 3D depth shading, deterministic 3D cadence

- Merge of f3ca247 (the waterfall agent): continuous 3D depth shading (rows3d 32..192), the 3D cadence counted in DSP frames (no more
  phase-dependent goldens), goldens captured after a phase-0 surface (uirig.sync3d), rounding fixes in view.c trace smoothing and
  sc_med16, emu/diag/rig.py call() steps out of o705_ring_put. Its wfall_perf (3 s windows, cadence in DSP frames) replaces the 6 s /
  2-off stopgap of v54. Conflict scope_3d_multi.png: the branch's golden kept; fw-ui passes on the merged tree without regeneration.
- Resident 77 % (1 612 752 B), BSS 90 %; .fwm 2124921 B.
- Suites on 20261218v57: fw-ui 13/13, fw-input 11/11, fw-rx 18/18, fw-digi 35/35, fw-state 6/6, fw-boot 11/11, fw-tx 50/50,
  fw-settings 11/11, fw-api 8/8, diag-m_lftime 33/33.
## 2026-12-18: fw 20261218v39 (branch work) - PMR446 screen, FM tones, receive tone squelch (docs/PMR.md)

- PMR446 screen (MODE sheet > PMR): 16 channels, FM-N, channel by the main dial and MULTI, CTCSS 1-38 / DCS 83 codes N / I per
  channel, scan with a busy-stop, squelch presets, S-meter, RX / BUSY / TX, EXIT back with the state of before. Stored keys
  pmrch (lazy), pmrtones, pmrsql.
- Legal rule (coordinator): PMR446 is RECEIVE ONLY. The RT-core refuses every TX source on 446.000 .. 446.200 MHz (O705_TXR_BAND,
  "TX blocked: PMR446 - MENU > Receiver > PMR446 TX to unlock (not legal with this radio in the EU)"). MENU > Receiver > PMR446 TX
  (pmrtx -> RT-core txpmr) unlocks it at 5 % (0.5 W) with a warning at every key-up.
- FM TONE / TSQL / DTCS for repeaters (MENU > FM tones), sent as the RT-core keys txtone / rxtone (word 61 + word 00 bits 20 / 19 at
  the FM key-up; IF-DSP 7E 0B for the receive tone squelch). EV_STATE O705_ST_TSQL / O705_ST_TONE from the class-A word.
- Tests (RED first): fw-tx pmr_block / pmr_unlock / pmr_app / pmr_rxtone, fw-input pmr_screen, fw-state pmr_keys, fw-ui pmr (golden),
  fw-rx guard (7E 0B). Not on the radio.
- IF-DSP 25Y (product, dsp_trxconv; 130928 bytes, crc32 13d561be) / 25Z (dsp_trx) = 25U / 25V + the receive tone squelch 7E 0B
  (dsp/src/tone.inc): CTCSS opens in 170..335 ms, closes in 340..525 ms, rejects the neighbour tones; DCS opens in about 430 ms,
  closes in about 450 ms, N / I; about +20 instructions a frame on average, about 200 in the worst frame. 25U stays as delivered.

## 2026-12-20: fw 20261218v58 - PMR446 (receive, scan, FM tones; TX gate) merged; tone squelch held back with 25U

- Merge of a341ef6 via int-pmr: the PMR446 screen (MODE sheet tile "PMR", SC_PMR 24), channels 1..16, SCAN, squelch presets, the TX gate
  (rtcore/tx.c pmr_gate: txpmr=0 = PMR446 is freq-colour class 2, blocked; txpmr=1 = 0.5 W cap), rstate pmr=<0|ch>, FM TONE / TSQL / DTCS.
- IF-DSP 25Y (25U + the receive tone squelch 7E 0B) HELD BACK for the unified image: the TX pair stays OWN18T + 25U (tx.c DSP_T_CRC
  1f87abe6, rxrig, fw-noicom, fw-rx images line). rx.c RX_TONE_DSP 0: rxtone refused (ENOTIMPL, logged once), nothing sent, the app
  says "Tone squelch not available yet (needs the new IF-DSP): carrier squelch". The tone tests follow rxrig.TONE_DSP (False now):
  fw-tx pmr_rxtone, fw-input pmr_screen, fw-state check the refusal instead of the 7E 0B words (legitimate interaction: the DSP side is
  absent; the original checks run again with TONE_DSP True).
- MENU (coordinator): no 17th group - the FM tone rows in Receiver, "PMR446 TX" next to "Airband TX"; MENU.LAY / uirig MENU_TILE stay
  the 4 x 4 grid (the branch's 5 x 4 grid not taken); fw-input v24_keys QUICK = group 16.
- app command queue NQ 96 -> 112: the 8 new stored keys made set_request_all drop the last 5 commands, the operating state among them
  (fw-state restore, "application commands dropped").
- Merge repairs: test_fw_tx t_send_in / t_send_menu had lost their last lines (no return: they passed vacuously) and t_pmr_rxtone its
  @test; test_fw_input t_rx_gap its last lines. All test functions checked for a return / @test.
- Goldens on purpose (looked at): pmr, sheet_mode (+ PMR tile), aprs_msgs (now masks the age "Ns" and the message line: timing).
- Resident 78 % (1 626 288 B), BSS 90 %; .fwm 2141305 B.
- Suites on 20261218v58: fw-rx 18/18, fw-tx 54/54, fw-ui 14/14, fw-input 12/12, fw-settings 11/11, fw-civ 16/16, fw-boot 11/11,
  fw-state 7/7, fw-noicom 5/5, fw-api 8/8, fw-aprs 10/10, fw-time 10/10.

## 2026-12-20: fw 20261218v59 - USB detach before every reset (bootmenu console), bootloader 0.7 sources

- Merge of 39cc819: the firmware detaches USB (usbcdc.c con_detach) before every plat_reset, so the bootloader's USB port appears
  after 3-4 s without a replug (radio-checked by the coordinator on fw 20261219v16: bootmenu 5/5, reboot OK); tools/svcfile.py
  Link.command prompt-split fix; tests fw-console bootmenu_usb_detach, boot-usbmon dirty. Bootloader 0.7 sources (usb0.c
  usb_known_state, version bump) on main; release.conf / prebuilt untouched (the pinned bootloader stays 0.6).
- rel-check: b_parts_compressed compares the newest out/release (v0.4, bootloader 0.6) with the freshly built out/ bootloader 0.7 - an
  artefact of the local out/ tree, not of the change; a current release cannot be built to compare against (package B is over ICOM's
  0x110000: the known size rule).
- Resident 78 % (1 626 824 B); IMG link headroom 459 KB (IMG end 0x2028d2c8); .fwm 2141305 B.
- Suites: fw-console 6/6, fw-boot 11/11, fw-wlan 22/22, fw-api 8/8, boot-core 16/16, boot-bootloader 6/6, boot-integration 3/3,
  boot-fwm 9/9, boot-menu 6/6, boot-blupdate 4/4, boot-usbmon 10/10, boot-ui 14/14, rel-policy (inst-policy 517 checks), rel-check
  22/23 (above), boot-restore 7/7.

## 2026-12-20: fw 20261218v60 - 3D speed on the radio (build A: .fastbss, cached back buffer, 3D strips)

- Merge of d1417e0 (waterfall agent, build A; build B 4373a2a with cached stacks NOT taken - not measured): UI pixel buffers and 3D
  tables in .fastbss (cached image range), LCD back buffer 0x20940000-0x2097FFFF write-back via 4 KiB pages, 3D in strips over
  main-loop passes (32 rows -> 2 .. 192 -> 12), console 3D strip timing, wfall_perf absolute rates >= 8/s. Radio (coordinator):
  longest pass 32 -> 10 ms, 3D surface 59 -> 35 ms, present 5.9 -> 0.6 ms.
- sizecheck now prints .fastbss and the IMG link headroom: .fastbss 370 396 B, headroom 99 460 B (97 KB). Coordinator decision:
  .fastbss moves to its own cached area outside IMG (waterfall agent, follow-up).
- Resident 78 % (1 627 284 B), BSS 72 %; .fwm 2141305 B.
- Suites: fw-ui 14/14, fw-input 12/12, fw-rx 18/18, fw-digi 35/35, fw-state 7/7, fw-boot 11/11, fw-tx 54/54, fw-settings 11/11,
  fw-api 8/8, fw-console 6/6, fw-mod 9/9.

## 2026-12-19: fw 20261219v15 - MIC gain per mode and per source (owner request; docs/API.md 27)

- Six slots: the radio's mic (hand mic / built-in, MIC1) and the Bluetooth headset (BT MOD) x SSB / AM / FM. Stored by the RT-core in
  block S as micssb micam micfm micbtssb micbtam micbtfm (0..100 %). Migration: a slot not stored takes the old single value (the
  application's micgain), else 25 % - nothing changes for an existing radio until a slot is set.
- The key-up picks the slot of the mode it keys and of the audio source it really uses (the headset PTT = BT MOD = the headset slot;
  every other key = the mic slot, also with a headset connected); word 58 byte 0 = that slot. USB-D / LSB-D unchanged (no mic).
- The current slot (keyed: the keyed one; else the receiver's mode + headset connected or not) is what MENU / QUICK / the MULTI pop-up,
  txmicgain, the console `tx micgain` and the new CI-V 14 0B (0000..0255 = word 58 byte 0) read and set, and it is stored. The row is
  named after it: "Mic SSB", "Mic FM", "Mic BT SSB", ... (was "Mic gain"); the RT-core sends txmicslot (src,mode,value) to the
  application by itself on every change (mode change, headset connect / disconnect, a value set from anywhere).
- MENU > Bluetooth > Headset > Mic gain (dB) (bthsmic, the IF-DSP's BT MOD pre-gain 7E 0A) unchanged and separate. CI-V 1A 05: not
  done (no per-mode MIC gain item in the stock IC-705 CI-V list to be compatible with).
- Tests (written first, red on v57): fw-settings mic_slots / mic_migrate, fw-tx micgain_modes / micgain_bt (the word 58 sent at the
  key-up per mode and per source, txmicslot on mode change and headset connect / disconnect), fw-civ micgain (14 0B), fw-input
  mic_slot_ui (row name, pop-up edit per slot). Goldens quick and mpop_main regenerated on purpose (the row "Mic SSB").
- On the radio, TX banned: MENU > QUICK shows "Mic SSB 25 %" (or the old value); MODE FM -> "Mic FM"; headset connected -> "Mic BT ...";
  console `tx` / `tx status` line "mic: gain N %"; no key needed.
- Suites on 20261219v15: fw-settings 13/13, fw-tx 52/52 (modes: sets the three mic slots to 50 % now, gain is per mode), fw-input
  12/12, fw-ui 13/13, fw-civ 17/17, fw-state 6/6, fw-boot 11/11, fw-bt 22/22, fw-api 8/8, fw-wlan/budget (79 keys, 1259 bytes).
  The same nine suites were all green on v57 before the change. .fwm out/fw/OPEN705_20261219v15.FWM (source id 415e8de4c234).

## 2026-12-20: fw 20261218v61 - MIC gain per mode (SSB / AM / FM) and per source (mic / Bluetooth headset)

- Merge of 97a69de: six RT-core stored keys micssb micam micfm micbtssb micbtam micbtfm (block S), migration from the application's
  micgain, txmicslot, CI-V 14 0B, MENU row named after the current slot. Conflicts with PMR resolved (menu.c: the FM tone rows kept,
  micgain out of the managed keys; tx.c: word 61 of the FM tone, then the key's MIC slot). docs/API.md: PMR = 27, MIC gain = 28.
- Start-up requests: the application's managed keys lost micgain and gained one txmicslot GET: no overflow (fw-state 7/7, no drops).
- fw-tx modes: a 200 ms refresh of the keyed word can fall between the test's word snapshot and the PTT-off command (seen on the merged
  build only, by timing); leading refresh words are skipped before the un-key sequence is compared (the sequence itself unchanged).
- Resident 78 % (1 629 892 B); IMG link headroom 96 836 B; .fwm 2141305 B.
- Suites: fw-settings 13/13, fw-tx 56/56 (55 + modes re-run), fw-input 13/13, fw-ui 14/14, fw-civ 17/17, fw-state 7/7, fw-boot 11/11,
  fw-bt 22/22, fw-api 8/8, fw-wlan 22/22.
## 2026-12-19: fw 20261219v13 + sub-CPU 2.12 - the IF centred in its window from 25 MHz up (RDS / WFM / DATV / wide IQ)

- Radio (fw 20261219v07, OWN22AT): RDS decodes on 97.7 / 95.8 MHz, not on 89.8 / 90.0 / 96.0 MHz. Cause: ICOM's first-LO plan
  (LO = floor(f / 1 MHz) x 1 MHz + 39.35 MHz, sub/subfw/op.c) puts the IF anywhere in the 38.35..39.35 MHz IF window (SM p.76:
  HPF fc 38.35, BPF 38.85, LPF fc 39.35 MHz, the same filters in TX), ON its edge for a whole MHz: 90.0 / 96.0 / 437.0 MHz at
  39.35 MHz, 89.8 / 95.8 at 38.55 (95.8: a strong station), 97.7 at 38.65. The LO filters after the PLL (SM p.76: LPF fc 78.85,
  113.85, 263.85, HPF 438.85 / LPF 508.85 MHz = band edge + 38.85) show 38.85 MHz as the design IF.
- **Method** (`sub/subfw/ifplan.h`, shared by the sub and the main firmware; reference model `sub/emu/ifplan.py`): centred plan
  LO = round(f / 100 kHz) x 100 kHz + 38.85 MHz; moved +50 / -50 kHz when the LMX2571 would have an integer-boundary spur closer
  than 50 kHz or a 1/2, 1/4, 1/8 fractional spur closer than 30 kHz to the carrier (ICOM moved its LO only for two such cases,
  430 MHz 1/8 at 25 kHz and 438 MHz integer at 39 kHz; stock tolerated 2.8 kHz at 80 MHz). IF = 38.85 MHz +- 50 kHz (+- 100 kHz
  with the move; 11 % of the 10 kHz steps of 25..200 / 400..470 MHz are moved). The LO is a multiple of 50 kHz and the VCO step of
  ICOM's default register set is 2 kHz (N step 129.024 MHz, DEN 64512), so the LO is exact; the FPGA word = f + 64.512 MHz - LO
  stays exact, and so does the transmit frequency (the DUC uses the same word with the same LO). Output dividers: ICOM's LO ranges,
  limits 67.35 / 135.35 / 439.35 lowered to 67.25 / 134.45 / 300 MHz so that the VCO stays in 4302..5376 MHz (LMX2571 SNAS654A
  fVCO 4300..5376 MHz; DEN up to 2^24 - 1, CHDIV1 4..7 x CHDIV2 1..64, VCO calibration 140 us); ICOM's two special register sets
  belonged to its LOs 469.35 / 477.35 MHz and are not used by the centred plan.
- **Sub-CPU 2.12**: FD 15 TUNE takes a fifth byte (0 ICOM's plan, 1 centred); the plan stays for the stock frames (the
  transmitter's key-up) until the next FD 15 or a reset; four bytes = ICOM's plan, so ICOM's main firmware and older open main
  firmware see 2.11. FD 34 + plan byte. PROTOCOL.md section 1.
- **Main 20261219v13**: with sub 2.12 the receiver (and the un-key retune) send FD 15 + plan 1; the NCO-only retune (no hold, no
  lock wait) is now "same LO of the plan" (a 100 kHz step instead of the whole MHz; a whole MHz is no longer an LO step); TRAPV
  (the IF notch Q371, receive rfpath.c and transmit tx.c) follows the IF of the plan (stock rule = IF - 38.35 MHz, unchanged
  values with ICOM's plan); the sub-CPU's reported LO / word are checked against the plan (`rx_lo_mismatch`, logged once).
- IF before / after (ICOM plan -> centred): 90.000 39.350 -> 38.850; 96.000 39.350 -> 38.850; 97.700 38.650 -> 38.850;
  89.800 38.550 -> 38.900; 145.500 38.850 -> 38.850; 437.000 39.350 -> 38.850 MHz.
- S-meter: rows unchanged; their measurement frequencies move 200..350 kHz towards the window's middle (docs/SMETER_CAL.md,
  "IF centring"): no measured difference yet, re-measure on the radio.
- Update path: the sub-CPU image goes in with the installer package (part SUBAPP, step 4: written when the radio's open sub
  firmware CRC differs, ~30 s); main/diag/sub_diag_image.bin synced (tools/sync_sub_image.sh), release.conf SUB_VERSION 0212.
- Fixed on the way (rx.c): the receiver's settle window after a transmission was compared unsigned; `rx_t_settle = ms_now() | 1` can be
  1 ms ahead of the poll's `t`, the difference wrapped and the 300 ms window was skipped (fw-tx meter_release failed once the
  timing moved by a millisecond: first S reading 134 ms after the un-key). Now a signed difference.
- **Radio test plan** (emulator only so far; nothing ran on the radio or :8099):
  1. Install the package (sub-CPU 2.12 is written by installer step 4); `ver` / FD 01 must say 2.12; the log line "rx: the sub-CPU's
     LO ... is not the IF plan's" must never appear.
  2. WFM + RDS on 90.0, 96.0, 89.8 MHz (failed on v07) and 95.8 / 97.7 (worked): RDS PS / RT must decode on all five.
  3. Tune across a 100 kHz boundary in SSB (e.g. 144.249 -> 144.251 MHz): one short hold (PLL relock, as across a whole MHz
     before), no UNLK / HELD; inside a 100 kHz step and across a whole MHz (144.999 -> 145.001): no hold, no click.
  4. S-meter with the HP 8642B at the five calibration rows and on the whole MHz next to them (docs/SMETER_CAL.md "IF centring"),
     compared with v07; 144.500 / 432.500 MHz must read as on v07 (same IF in both plans).
  5. With the owner, into the 50 W dummy load / 30 dB pad to the Siglent: TUNE at minimum power on 50.100, 144.000, 145.500,
     432.000, 437.000 MHz and a 2 m repeater split (145.000 / 145.600): the carrier on the Siglent at the dial frequency within the
     analyser's accuracy (the LO is exact; a whole-MHz carrier is now in the middle of the TX IF filters, so the power at the same
     setting may be slightly higher than with v07 there - note it), no spurs near the carrier above the v07 picture.
  6. Birdie check: receiver at 50.000, 144.000, 432.000 MHz and a few 100 kHz steps around, antenna terminated: no new lines.
- Tests (Docker, emulator): sub 10 suites all OK (test_operate 45 incl. the new IfPlan class on the real image: LO / word /
  registers / exact LO from the registers for 28 frequencies, word-only retune inside a 100 kHz step, plan 0 / four bytes / bad
  plan, the plan kept for the stock TX frames with exact TX frequency, the model over 25..200 / 400..470 MHz every 10 kHz;
  test_stock_compare: ICOM parity unchanged); sub-image-sync 12/12; fw-rx 19/19 (new if_centre, dial_nco across the plan's
  steps), fw-tx 51/51 (new if_plan_tx), fw-input 11/11, fw-civ 16/16, fw-state 6/6; diag subdiag 13/13, m_tx 25/25, m_ifdsp 16/16,
  m_power 17/17. Not caused here: fw-api boundary (fdview.c / FreeDV, fails on main v52 too), diag m_rxtx own_* 5 (need
  out/ifdsp/radio/O705RX23O.LDR, a DSP build not in this tree). Source id of 20261219v13: 840f4377f27d; sub-CPU 2.12 md5
  62cd0dcf1823047bf0dc9e64ee9e5b90.

## 2026-12-20: fw 20261218v62 + sub-CPU 2.12 - the IF centred in its window from 25 MHz up (merge 86a67af)

- Merge of 86a67af (sub/subfw/ifplan.h, sub firmware 2.12: FD 15 fifth byte = the plan; main/diag/sub_diag_image.bin synced; rx.c /
  rfpath.c / tx.c TRAPV per plan; a signed-compare fix in the RX settle window; tests fw-rx if_centre, fw-tx if_plan_tx).
- release.conf: the branch's SUB_VERSION change REVERTED (the v0.4 definition untouched, it keeps reproducing its sums); the nightly
  labels the new sub image with its own NIGHTLY_SUB_VERSION=0212 (ci/build.sh nightly).
- Changes the sub-CPU firmware and the TX tuning path (coordinator installs it; RX tests only while the antenna is connected).
- Resident 78 % (1 631 804 B); IMG link headroom 94 948 B; .fwm 2145401 B.
- Suites: fw-rx 19/19, fw-tx 57/57, fw-ui 14/14, fw-boot 11/11, fw-input 13/13, fw-civ 17/17, fw-state 7/7, fw-noicom 5/5,
  diag-subdiag 13/13 (after rebuilding the diagnostics image: it embeds the sub image), diag-m_ifdsp 16/16, diag-m_tx 25/25,
  diag-m_txmod 9/9, sub-image-sync 12/12, rel-policy (533 checks). NOT run here: sub-diagfw, sub-operate - they need the stock sub-CPU
  flash dump and the decoded ICOM file (sub/dk.sh SUB_STOCK_BIN / SUB_DEC_DIR), not mounted in this environment.

## 2026-12-20: fw 20261218v63 - waterfall v18 (UI buffers out of IMG, cached .bss / stacks), console "if:" line, FreeDV 700E TX fix

- Merge of wf-radio-v17 up to 152c912 (waterfall agent; radio-measured, source id 5a4a23c0730d: 3D surface 35 -> 4.4 ms, longest
  pass 10.3 -> 5.3 ms, CWNN load 3370 -> 287 ms): .fastbss 0x20560000-0x2057FFFF + .fastfb 0x205C0000-0x205FFFFF (cached 4 KiB pages of
  the ring MiB, link asserts), stacks and the whole .bss write-back, page tables in .rings; sizecheck reports the sections; WATERFALL.md 7.
  IMG link headroom 464380 bytes.
- Console (coordinator, radio): `status` has an "if:" line - the frequency of the last tune, plan stock / centred, the sub version,
  the LO and the tuning word the sub-CPU reported, the IF, "NOT the plan's" when they differ (fw-rx if_centre checks it, sub 2.12 and 2.11).
- Fix (fw-fdv tx_700e, seen after the timing moved): rtcore/apath.c (main's copy) read the microphone only once a write had opened the
  transmit stream - FreeDV 700E waits for speech before its first modem sample, so it never wrote and never read: 0 modem samples. The
  first apath_mic_read now opens / joins the stream too (as the unified branch's apath.c does).
- fw-fdv ui: the FreeDV tile by U.MODE_TILE[11] (the 5 x 3 MODE grid since v58 PMR; the test had the old 4 x 3 coordinates - it was
  not in v58's suite list).
- Diagnostics image (coordinator note, low priority): diag has no `bootmenu` and no USB detach - getting from DIAG back to the
  bootloader menu needs a failing CMD.TXT today; add `bootmenu` (CMD.TXT stay-in-the-menu + detach) to the diag image some time.
- Resident 78 %; .fwm 2145401 B.
- Suites (final build unless noted): fw-ui 14/14, fw-input 13/13, fw-rx 19/19, fw-digi 35/35, fw-state 7/7, fw-boot 11/11, fw-tx 57/57,
  fw-api 8/8, fw-settings 13/13, fw-civ 17/17, fw-bt 22/22, fw-wlan 22/22, fw-mod 9/9, fw-fdv 13/13, fw-time 10/10, fw-aprs 10/10,
  fw-console 6/6 (fw-bt / fw-wlan / fw-mod / fw-civ / fw-settings / fw-state / fw-input / fw-time / fw-digi on the build before the
  "if:" line and the apath read fix).

## 2026-12-20: fw 20261220v64 - the unified FPGA / DSP work: OWN22AT + IF-DSP 27A, WFM / RDS, wide IQ, DATV pictures (H.264 module), DV-DSP, real CPU audio paths

- Merge of worktree-agent-af04d8f2fbc8075bf (93cd06e, on the unified branch 8645da5): FPGA OWN22AT (RDS + wide IQ / TX + DV-DSP boot
  buffer), IF-DSP 27A (25W = 25U + wide.inc + the PMR tone squelch 7E 0B; + the audio paths 7E 0C mic -> CPU, 7E 0D CPU -> speaker /
  mute), WFM / RDS (dg_rds, the home rows), wide IQ (rtcore/iqw.c), DATV DVB-S + H.264 pictures (rtcore/datv.c, vplay.c, main/datv,
  main/h264, the DATV screen from MENU > Receiver), DV-DSP control (rtcore/dvdsp.c + O705DV13; dsp-dv/build.sh), the real rtcore/apath.c
  / txa.c (they replace main's APRS copy; FreeDV's stub is gone).
- The unified branch had REVERTED main v51 / v52 (FreeDV, the decoder headers: c552f77) because they did not fit beside it. Merged
  from a copy of it with that revert reverted (2b1ed48), so main keeps FreeDV (module FDV) and the v52 headers.
- Owner rule (features as modules in flash): the H.264 decoder is module H264 (main/modules/h264, docs/MODULES.md 8.6): stored
  286 848 B, raw 560 084 B, RAM 612 K, 4307 relocations; vplay.c mod_get / mod_put instead of its own unpacker (rtcore/inflate.c gone);
  modules.mk: .S sources and MOD_<m>_RT (H264 brings its own run-time); ffmpeg asm.S movrel = ldr = in a module (O705_MOD). Without
  it the image was 95 %. The decoder heap is the whole decoder arena after the stack now (~2.0 MB, was 1.4 MB): stream e (libx264
  defaults) now plays; fw-datv too_big checks the out-of-memory path with vplay_heap_cap = the old size, then e with the whole heap.
  DVB-S receiver (22 KB code) and DV-DSP control (14 KB) stay resident (coordinator); the DVB-S receiver as a module is a follow-up.
- With 27A the PMR tone squelch is on again: rx.c RX_TONE_DSP 1, rxrig.TONE_DSP True (the tone tests check the 7E 0B words again);
  golden pmr regenerated ("RX TSQL" instead of "BUSY": the squelch waits for the tone - looked at). TX pair OWN22AT + 27A (tx.c CRCs).
- Merge repairs: o705api.h had the TXA block twice (both sides added it), one removed; ui / lay enums: SC_DATV 25, A_DATV_*, B_DATV_*,
  B_RDS after main's entries.
- Needs the radio session order: new FPGA + IF-DSP + (sub 2.12 already on the radio).
- Resident 83 % (1 740 252 B); IMG link headroom 356 900 B; .fwm 2538784 B.
- Suites (30, all green on this build): fw-boot 11/11, fw-api 8/8, fw-rx 19/19, fw-noicom 5/5, fw-settings 13/13, fw-console 6/6,
  fw-ui 14/14, fw-input 13/13, fw-state 7/7, fw-tx 57/57, fw-civ 17/17, fw-wlan 22/22, fw-bt 22/22, fw-apath 4/4, fw-datv 8/8,
  fw-rds 2/2, fw-platform 3/3, fw-time 10/10, fw-iq 10/10, fw-iqw 12/12, fw-digi 35/35, fw-dec 13/13, fw-dvdsp 14/14, fw-dvsim 12/12,
  fw-fdv 13/13, fw-mod 9/9, fw-dec3 6/6, fw-jtty 3/3, fw-aprs 10/10, fw-aprs-host.

## 2026-12-20: fw 20261220v65 - `iqw check` counts at once; boot-audio 10/10 (an emulator false positive of the v56 IT fix)

- `iqw check` answered "frames 0" on the radio (unified v07 session) while the wide stream ran (stat: state RUN, frames = lost, frames
  waiting 33600 = the full hold of 14 sets): the FIRST call only armed the firmware's consumer, the reads came with the next main loop
  passes - the session always asked once right after `iqw stat`. Now the first call runs one check slice at once (the consoles run in
  the main loop) and says "checking every pass from now on"; later calls report the running count. New fw-iqw first_check (the radio's
  order: open, 1.5 s without a consumer, stat, check -> >= 1024 frames, 0 pattern errors; a second check later counts on).
- boot-audio 7/10 (probe_tone, boot_then_probe, boot_refusals_and_typing "probe did not return", since v56 - 48ac854 had it too): the
  probe faulted "undef in uploaded code" at a Thumb `blt.n` in libgcc __aeabi_ldivmod with IT bits in the CPSR. Cause: emu/svcemu.py
  _it_fix (v56) took the second halfword of a 32-bit `b.w` (0xbfed) for an IT instruction and set an IT state that did not exist.
  A halfword after a 32-bit prefix (11101 / 11110 / 11111) is no longer taken for an IT; the window reads 20 bytes. boot-audio 10/10;
  fw-time dcf77 (the real IT case) still passes.
- Resident 83 %; .fwm 2538784 B.
- Suites: fw-iqw 13/13, fw-datv 8/8, fw-rds 2/2, fw-boot 11/11, fw-api 8/8, fw-console 6/6, boot-audio 10/10, fw-time 10/10, fw-fdv 13/13,
  fw-mod 9/9, fw-dvdsp 14/14, fw-digi 35/35.

## 2026-12-20: fw 20261220v66 - DVB-S receiver as module DVBS; `iqw open` syntax and reasons; diag `bootmenu` + USB detach (DIAG08X)

- Module DVBS (main/modules/dvbs: main/datv dvbs_rx.c + dvbs_fec.c with the digi flags, the receiver state in the module's .bss):
  image 13 632 B + bss 47 784 B, stored 10 209 B. rtcore/datv.c: mod_get at the open / memory start (waited for, the watchdog fed:
  a DATV start is an operator action), mod_put at the close and when the wide stream closes; ts.c stays resident (vplay.c uses it).
  fw-datv rx_profile attributes the module's functions (its ELF at the slot base of `mod list`). fw-mod list knows DVBS.
- `iqw open` (radio, 97.7 MHz WFM: `iqw open 192` -> usage, `iqw open 2` -> "state closed" afterwards): 96 / 192 / 384 work as the
  mode; every refusal names its reason - in WFM: "RDS in WFM holds the 12 kS/s IQ stream - select another mode first" (that was the
  radio's case); after OK the answer names check / stat / close. New fw-iqw open_syntax.
- Diagnostics image (coordinator): `bootmenu` = blmenu (\OPEN705\CMD.TXT "stay-in-the-menu") + restart; `reboot` and `bootmenu`
  detach USB first (lib/usb0.c con_detach, as the product firmware's: D+ off with the hub powered 400 ms, USB3R3V off 300 ms).
  New diag test bootmenu (D+ off with the hub 0.41 s, rail off 0.48 s before the reset, no card -> refused, no restart).
  Radio image: out/radio/DIAG08X.FWM md5 7a0f7ced599eaa349fb5e3418e7a1233 (799 796 B, source id dba2716cb5f9, no ICOM code).
- diag-diag ui: its `watch touch` expectation "touch x 9.." was stale - the panel model's touch at 100, 100 comes back as exactly
  "touch x 100 y 100" through the stock calibration (the diag touch code is unchanged since v0.1; diag-diag had not been run).
- Resident 82 % (IMG link headroom ~369 KB).
- .fwm 2540817 B. Suites on 20261220v66: fw-iqw 14/14, fw-datv 8/8, fw-mod 9/9, fw-rds 2/2, fw-boot 11/11, fw-api 8/8, fw-console 6/6,
  fw-ui 14/14 (DVBS build); diag-diag (bootmenu, ui) green, diag-rf 25/25, diag-ship 5/5, diag-qemu-defaults 7/7, i2c, m_bt, m_dvdsp,
  m_gps, m_ifdsp, m_power, m_shot, m_wlan, m_ntp, m_audio, m_lftime, m_rxtx 22/22, m_txmod 9/9, m_tx 25/25.
- OPEN (diag image vs the unified images, not from this change): diag-m_boot fpga_dcdc + own18_allow and diag-m_radio rx_own18t fail
  (OWN18 / OWN18T paths of the diagnostics image after the unified merge; to look at with the diag owner).

## 2026-12-20: fw 20261220v67 - the three diag failures: OWN18T 618af177 back in the shared driver's lists

- diag-m_boot fpga_dcdc + own18_allow and diag-m_radio rx_own18t failed on v63 as well (not the unified merge). Root cause:
  main/drivers/dspfpga.c (shared by the diagnostics image and the firmware) lists the FPGA images that set the ADC up themselves
  (mb_fpga_sets_adc: no ICOM priming) and that start with the A7 default a7553815 (mb_dcdc_default). When OWN18T was rebuilt its new
  CRC 1b367ea5 (the firmware's) REPLACED the old 618af177 there - already so at the restructure 752c0f5 (2026-12-17) - while the
  diagnostics image still allow-lists and loads OWN18T 618af177 (main/diag/m_boot.c; out/fpga/ic705_fpga_T_618af177.rbf). With it, diag
  primed the ADC with ICOM's program on our image and put a7553615 back. Both CRCs are in the lists now (both are our builds); the
  tests unchanged.
- Resident 82 %; .fwm 2540817 B.
- Suites on 20261220v67 (all green): the diag group (diag-diag 19/19, diag-dsp 24/24, diag-rf 25/25, i2c 12/12, subdiag 13/13,
  qemu_defaults 7/7, m_bt 13/13, m_dvdsp 18/18, m_ifdsp 16/16, m_wlan 16/16, m_gps 14/14, m_ntp 17/17, m_power 17/17, m_tx 25/25,
  m_audio 16/16, m_rxtx 22/22, m_txmod 9/9, m_lftime 33/33, m_shot 5/5, m_boot 29/29, m_radio 52/52, ship 5/5) and the fw group
  (fw-boot 11/11, api 8/8, rx 19/19, noicom 5/5, settings 13/13, console 6/6, ui 14/14, input 13/13, state 7/7, tx 57/57, civ 17/17,
  wlan 22/22, bt 22/22, apath 4/4, datv 8/8, rds 2/2, platform 3/3, time 10/10, iq 10/10, iqw 14/14, digi 35/35, dec 13/13, dvdsp,
  dvsim, fdv 13/13, mod 9/9, dec3 6/6, jtty 3/3, aprs 10/10, aprs-host).

## 2026-12-20: fw 20261220v68 - the first console command after opening the port no longer lost; DIAG08Y

- Bench (tools/bench/radio.py sometimes lost its first command): a Linux tty echoes what the device sends until the program has set
  raw mode; the banner + prompt sent at DTR-up came back as typed input, so the first command ran as "open705 ... fw> ver" (unknown).
  console.c: a line that is the echoed banner is dropped, echoed prompts are taken off the front of a command (con_echo_drops); the
  USB CDC receive path itself loses nothing (checked: reopen + command at once answers every time). tools/bench/radio.py (local, not in git) sends an
  empty line first (also for the diagnostics image's console). New fw-console reopen_echo (the host echoes the banner like a tty).
- Diagnostics radio image from v67 (the OWN18T 618af177 fix): out/radio/DIAG08Y.FWM md5 34adc4e2d5b98b0c5dcab5ea152836bd (799 844 B,
  source id 4a2c96cc202b, no ICOM code).
- .fwm 2540817 B. Suites: fw-console 7/7, fw-boot 11/11, fw-api 8/8, fw-civ 17/17, fw-wlan 22/22, fw-usb2 4/4, fw-ext 8/8.
## 2026-12-20: fw 20261220v69 - CI-V receiver controls for automated RX measurements (preamp, ATT, AGC, NB, NR, AF / RF / SQL)

- rtcore/civ.c (the existing lease rule: every set takes the session's lease via ctrl(), FA when another session holds it; reads
  always answer): 16 02 preamp 00 / 01 / 02 (SET_PREAMP), 11 attenuator 00 / 20 (SET_ATT; FA above 74.8 MHz, the RT-core's ERANGE),
  16 12 AGC 01 FAST / 02 MID / 03 SLOW and 00 = AGC OFF (open705 extension; SET_AGC), 16 22 NB / 16 40 NR 00 / 01 (on = the UI key's
  levels NB 5, NR 8), 14 01 / 02 / 03 AF / RF gain / SQL 0000..0255 (SET_AF / SET_RF / SET_SQL). 11 / 16 reads come from the cached
  EV_STATE; 14 01..03 reads from the RT-core's operator values (new read helper rx_level(), rtcore/rx.c).
- The application follows PRE / ATT / AGC / NB / NR through EV_STATE (radio.c); the `status` line shows "AGC n, PRE n ATT n".
  Not followed by the application: AF / RF / SQL (EV_STATE carries no field for them; the next knob turn sends the app's own value).
- 15 02 unchanged: 0000..0241, S9 = 0120, S9+60 = 0241 (IARU R1: S9 -73 dBm HF / -93 dBm from 30 MHz, 6 dB per S unit, linear in dB).
- New fw-civ rxctl (sets, read back, EV_STATE flags, the application's rad_agc / rad_nb / rad_nr, `status` line, bad values FA,
  FA while another session holds the lease with the reads still answering).

## 2026-12-20: fw 20261220v69 - CI-V receiver controls merged (df32661); two emulator-side test fixes, one firmware guard

- Merge of df32661 (CI-V 16 02 preamp 0/1/2, 11 ATT, 16 12 AGC incl. 16 12 00 = off, 16 22 NB, 16 40 NR, 14 01..03 AF / RF / SQL;
  rx_level(); fw-civ rxctl). Follow-up (v71): AF / RF / SQL in EV_STATE so the application follows, P.AMP2 shown.
- fw-fdv tx_1600 (deterministic on this build, by code layout): the suite fed apath_mic_read through a code hook that faked its return
  (PC := LR) - Unicorn did not honour that inside the translation block here, the real body ran with s = 0 (data abort, FreeDV
  dropped, 0 modem samples). The firmware has apath_mic_inject / apath_mic_room (tests and the bench: speech into the microphone
  queue instead of DCX_REC; linked through the new KEEP(.text.keep*) in link.ld) and the suite uses them - no hook.
- fw-iqw datv_rx: the emulator's console call (datv stop) ran while the main loop was paused inside datv_poll's loop; the loop then
  called module DVBS through the cleared pointer (data abort). datv_poll checks D.on / X every round (cheap; on the radio the console
  runs in the main loop, but the guard costs nothing).
- .fwm 2540817 B.
- Suites on 20261220v69: the fw group (fw-boot 11/11, api 8/8, rx 19/19, noicom 5/5, settings 13/13, console 7/7, ui 14/14, input 13/13,
  state 7/7, tx 57/57, civ 18/18, wlan 22/22, bt 22/22, apath 4/4, datv 8/8, rds 2/2, platform 3/3, time 10/10, iq 10/10, iqw 14/14,
  digi 35/35, dec 13/13, dvdsp, dvsim, fdv 13/13, mod 9/9, dec3 6/6, jtty 3/3, aprs 10/10, aprs-host, ext 8/8, usb2 4/4) - fw-fdv /
  fw-apath on the final build, fw-tx / fw-civ / fw-iqw / fw-aprs / fw-datv on the build with the datv guard, the rest before it.
## 2026-12-20: fw 20261220v68 - 4 m TX: PA bias of group 1 while group 2 was never aligned; `tx cal`, `tx bias4m`, `tx drv4m`

- Radio (v66, TUNE `tx power 10`, Siglent / 50 dB): 70.2 MHz 0.02 W against 0.73 W at 50.1 MHz (-16 dB). Cause (docs/TX_OWN.md 5.5):
  ICOM's factory skips every 70M alignment item on a version without 4 m ("Touch [v] to skip", SM p.23 / p.27), so cal group 2
  (band row 24, 60..74.8 MHz) holds ICOM's ROM default: FIDV = DIDV = 0 = no gate bias on the PA final Q945 / driver Q931 (SM p.76),
  class C, the APC (coupler after the low pass, SM p.77 / p.92) DRIV-limited; worst at low power (-12 dB at 25 %, -16 dB at 10 %).
  Ruled out with the SM and the emulator: L7 / B8 / exciter filters cover 70 MHz (p.92 / p.91 / p.76), the LO filter is the 113.85 MHz
  low pass for rows 21..24 (IC221 / IC271 decode, p.90; ladder model flat to 125 MHz), the centred IF plan (same roll-off with ICOM's
  LO on 2026-12-07), POCV / TRAPV / frames = ICOM's trace.
- tx.c: row 24 takes group 1's FIDV / DIDV when group 2's are the ROM default and group 1's are not (cal.c cal_bias_default; RAM
  switch `tx bias4m on|off`, on at power-on); `tx drv4m <0..100>` adds DRIV counts in row 24 (default 0); `tx cal` prints every
  group's Po points, power curve, drive bytes, FIDV / DIDV, ICCV, each marked ROM default / aligned (EEPROM read only); the key-up
  log names the 4 m bias. No other band changes.
- New fw-tx/4m_drive (EUR-like block in the emulator EEPROM: groups 0/1/3/4 biased, group 2 ROM default): v66 sends FIDV / DIDV 0 / 0 at
  70.2 MHz (fails), v68 group 1's; LO filter / LO / TRAPV / POCV equal on 50.1 and 70.2 MHz; `tx bias4m off` = v66; `tx drv4m 20` only
  on row 24; `tx cal`.
- To measure on the radio: `tx cal` (g2 FIDV / DIDV 0 / 0 expected), 70.2 MHz TUNE 10 % `tx bias4m off` vs `on`, then 25 / 50 / 100 %
  and 60 / 65 / 70.2 / 74 MHz; if still short, `tx drv4m 10 / 20 / 30`.
- Radio image out/fw/OPEN705_20261220v68.FWM md5 8bb5aa104c5e8581b64c395befcef327 (2540817 B, source id f0b306b3310e). Suites on 20261220v68:
  fw-tx 58/58 (with 4m_drive; txatt / console / 4m_drive re-run on the final build).

## 2026-12-20: fw 20261220v70 - 4 m TX merged (756e9c0; the branch called it v68)

- Merge of 756e9c0: band row 24 (60..74.8 MHz, cal group 2) takes group 1's PA bias (FIDV / DIDV) and drive while group 2 still holds
  ICOM's ROM defaults (never aligned); console `tx cal` (read only), `tx bias4m on|off`, `tx drv4m` (RAM only); fw-tx 4m_drive;
  docs/TX_OWN.md. The radio TX test waits for the Siglent.
- .fwm 2544913 B. Suites: fw-tx 58/58, fw-console 7/7, fw-boot 11/11, fw-api 8/8, fw-civ 18/18, fw-rx 19/19.

## 2026-12-20: fw 20261220v71 - the application follows CI-V / API AF, RF gain, SQL; P.AMP2 shown

- EV_STATE is 16 bytes now: struct o705_state (12, unchanged) + struct o705_state_lv { af, rf, sql, levels } (o705api.h; a reader of
  12 bytes ignores the tail: extport.c takes the first 12, the Python parsers unpack_from). The RT-core marks the state dirty when AF /
  RF / SQL change (rx.c), so a CI-V 14 01..03 set reaches the application at once.
- radio.c radio_levels_event: a level that differs from what the application itself sent last (and not within 500 ms of its own send:
  an older event cannot take its value back) is taken - rad_af (clamped to the AF limit), rad_rf, rad_sql; nothing before the start
  values went out; the PTT-held squelch opening (SQL 0 sent by the application) is its own value, not taken.
- P.AMP2: the application keeps the level (rfp_preamp() 0 / 1 / 2, from EV_STATE PRE1 / PRE2); the chip says "P.AMP2"; the P.AMP key
  still toggles off / P.AMP1 (P.AMP2 from CI-V 16 02 02 or the API).
- fw-civ rxctl: + the application follows 14 01 / 02 / 03 (rad_af 77, rad_rf 128, rad_sql 10, then 0) and rfp_preamp() follows 16 02.
- .fwm 2544913 B. Suites on 20261220v71: the whole fw group green (32 suites: civ 18/18, rx 19/19, input 13/13, state 7/7, api 8/8, ui 14/14, ext 8/8, boot 11/11, console 7/7, settings 13/13, tx 58/58, wlan 22/22, bt 22/22, usb2 4/4, noicom 5/5, digi 35/35, fdv 13/13, time 10/10, aprs 10/10, mod 9/9, datv 8/8, iqw 14/14, apath 4/4, rds 2/2, iq 10/10, dec 13/13, dec3 6/6, jtty 3/3, dvdsp, dvsim, platform 3/3, aprs-host).

## 2026-12-20: fw 20261220v72: the S-meter from the final HP 8642B sweeps (tools/smeter_fit.py, 61 rows, 30 kHz up) + the P.AMP lockout below 100 kHz

- docs/SMETER_CAL.md "Method": fits per frequency / configuration (raw 30..480, the compressed top and the floor-lifted bottom
  dropped, OFF at the fixed slope 5.175), PRE / PRE2 / ATT as differences, rows from rfpath.c's front-end edges split at the measured
  frequencies, log-f interpolation within a path class, OFF >= 150 MHz kept at the 2026-12-09 values (C1209; the HP->pad path read UHF
  low in this session; PRE / PRE2 there from this sweep), the table written into rtcore/rx.c + app/meter.c (struct { hi, off, pre, pre2,
  att, src }), the replay check.
- Data (fixtures emu/fw/fixtures/smcal/): out/smcal_v66_off.txt (PRE off, 33 frequencies), out/smcal_v69_preatt.txt (P.AMP1 / P.AMP2 /
  ATT, 33 frequencies), out/smcal_prelf.txt (off / P.AMP1 / P.AMP2, 30..300 kHz: the steep LF roll-off, OFF -90.6 dBm @30 kHz ->
  -110.1 @150 kHz). 61 rows (SM_ROWS_MAX / MENU_CAL_ROWS 64). Replay through the firmware: max 1.0 dB on the measured rows.
  7.074 MHz reads 0.9 dB higher than the 12-09 table (S9+11 -> S9+12 in fw-ui; S-meter goldens regenerated).
- Firmware: P.AMP2 has its own column (rx_smeter_dbm10 takes the P.AMP level); MENU > Calibration "OFF P1 P2 ATT" per row.
- **P.AMP lockout** (owner: no P.AMP at the lowest frequencies; measured P.AMP1 -11.7 dB @40 kHz .. +0.5 @90k, +1.9 @100k; P.AMP2
  -10.3 @40k .. +4.5 @100k): one constant o705api.h O705_PRE_MIN_HZ = 100 kHz (dial). SET_PREAMP 1/2 below it -> EDENIED (CI-V 16 02
  01/02 -> FA); an active P.AMP goes off when the dial goes below it (not restored above); the P.AMP key / tile / MENU item says
  "P.AMP off below 100 kHz". docs/SMETER_CAL.md "P.AMP lockout".
- Tests: NEW fw-rx pre_lockout, fw-civ pre_lockout, fw-input pamp_lockout; fw-rx smeter_rows skips P.AMP points below 100 kHz (never
  read with P.AMP there) and checks PRE_MIN_HZ = O705_PRE_MIN_HZ; fw-rx smeter: the row above the 200-400 MHz gap is probed inside
  itself (was a fixed 450 MHz, another row with 61 rows).

## 2026-12-20: fw 20261220v76: watchdog feed race - a CW break-in over could end in a watchdog reset (rtcore/plat.c wdt_feed)

- Found through fw-tx breakin_sweep, which failed at offset 37 ms with the splash image (f79d67b) only: "un-key 72 ms after the last
  element". The un-key itself still came 300 ms after the last element. SCTXS was still high; the rig's watchdog model had fired
  131 ms after the last feed, which ended the test's wait early. The fault record was kind 10 (wdt_feed "starved", from delay_us).
  On the radio this is a watchdog reset in the middle of a CW over.
- Cause: wdt_feed is also called from the 1 kHz interrupt. Its CW key words (cw_pump_irq -> put() -> ifd_put() -> pr_wdt_feed) and
  the mic release mute both feed. The main loop's wdt_feed read OSTM1; the interrupt came before the tick_ms compare, advanced
  tick_ms and fed itself (wf_tick = the new ms, wf_cnt = a LATER count). Back in the main loop tick_ms == wf_tick and the unsigned
  `now - wf_cnt` wrapped to ~134 s >= 3 s: "starved", no more feeding, reset 126 ms later. Whether it happens depends only on where
  the main loop is when a key word goes out, so it showed up with one image and one offset.
- Fix: the difference in wdt_feed is signed (a count from after `now`, from an interrupt's feed in between, is never 3 s old) and
  tick_ms is read once; wf_cnt never moves backwards (a later count an interrupt stored is kept). No interrupt masking: a first version held the interrupts over the
  check, which broke fw-jtty jtty_own / jtty_ref (USB D+ pull-up late: the decoder feeds very often and the emulator takes a pending
  tick only between chunks). The real stand-still detection is unchanged (fw-boot wdt_starve). rtcore/tx.c cw_pump / bk_due needed no change: the break-in hang is timed correctly.
- Tests: NEW fw-tx wdt_feed_race (the interleaved state built directly for interrupt feeds 1 count .. 2 ms after the main loop's
  read; fails on v72's wdt_feed, passes now), NEW fw-tx breakin_phase (8 break-in overs, 36.00 .. 37.75 ms in 0.25 ms steps: hang
  300 ms, no watchdog reset, no fault record); breakin_sweep now also checks for no watchdog reset / fault record (wdt_ok). On the
  splash commit with this fix: breakin_sweep passes at 37 ms.

## 2026-12-20: fw 20261220v77 (branch commits named v74) + bootloader 0.7 - one start screen from power-on until the receiver runs

- Owner request 2026-12-20: the bootloader's boot screen and the firmware's splash look the same. One asset + one spec:
  `tools/splashgen.py` (layout, palette, fonts) renders the logo `open705` (Nunito 800, 48 px, baseline 96) and the link
  `https://github.com/sq6emm/open705` (14 px, baseline 124) once into `main/common/splash_art.h` (committed); `main/common/splash.h`
  `splash_draw_region()` draws rows 0..149 (logo, link, accent rule) and is the only code that draws them, in disp.c and in
  app/home.c. Below: bootloader = firmware-main line, step, version + POWER hint; firmware = `firmware fw <ver> <id>` (the
  bootloader's text for the same image) and the progress line. Same LCD (480 x 272 RGB565, the stock VDC5 layer), same palette
  (compile-time checks), bootloader fonts = the firmware's F_LABEL / F_BIG (big wght 750 -> 700; the 48 px title font dropped).
- Firmware: the splash no longer follows the theme (shared palette); held until the receiver runs as before; startup unmuted as
  before. app/ may include `splash.h` (Makefile boundary, fw-api boundary).
- Bootloader 0.7 (version stays 0.7, release.conf / prebuilt unchanged): image 141,596 B. Owner decision 2026-12-20, no dark gap: a normal
  start hands the lit start screen over (copied to 0x20900000, VDC5 layer 2 on it, sub-CPU left in mode 2 with the backlight on);
  rtcore/hmi.c lcd_adopt() takes the running display over (else the full start as before). docs/BOOTLOADER.md "State at the hand-over".
  NEW emu/splash/test_handover.py (fw-splash handover): every frame from the first lit bootloader frame to firmware main loop + 1 s
  lit, backlight never 0, rows 0..149 unchanged; plus the rescue path (reset after the jump: the bootloader starts its display again).
- Tests: NEW display/splash, fw-boot/splash (goldens emu/splash/golden/), NEW suite fw-splash (emu/splash/test_splash.py: rows
  0..149 of both emulator screenshots pixel-identical, bl/fw label + big glyphs identical, out/splash/compare.png); fw-boot
  splash_sig / is_splash now require the region to equal splash_art.h; fw-api title row 110 -> 80.
- fw-power chg_temp now waits for the manager cycle (settle) before it reads the inhibit bit. The branch's open point (fw-tx
  breakin_sweep 37 ms with its first image) was a watchdog-feed race, not the splash and not tx.c: fixed in v76 (rtcore/plat.c
  wdt_feed, entry above).

## 2026-12-20: fw 20261220v78 (branch commit d9e9ddb, named v77 there): the reference trim REFV (TCXO X411) set as stock - RE of FUN_2011b394

- **Finding:** neither the product nor the diag ever drove REFV (main P8_14) - X411's VCONT sat at the divider's 1.055 V (R412 100k /
  R413 47k, REFV open) instead of the factory trim: this radio ran about -4.2 ppm (TX 432 MHz -1.6..-1.9 kHz, RX tone +637 Hz at 144 MHz,
  out/radio2/freq_offset_06Y.txt); at UHF the pass band was shifted (likely part of the apparent UHF "loss" of the S-meter sweeps).
- **Stock algorithm (RE of main 1.41, base 0x20005000; no ICOM code used):**
  - FUN_2011b394(duty), called once by operate-init FUN_2007b168 near its end (after the LCD / power ramp / PLL-DDS bring-up and the
    settings restore): STBCR3 bit 0 cleared (PWM module on); P8_14 = alternative function 6 = PWM1G (PFC8 / PFCAE8 bit 14 set, PFCE8
    cleared, PIPC8 set, PMC8 set last); PWM timer channel 1: PWPR_1 0xFCFF50E4 = 0, PWCR_1 0xFCFF50E0 = 0 (clock select 0), PWCYR_1
    0xFCFF50E6 = 0x1FF (512 counts), PWBFR_1G 0xFCFF50EE = duty, byte 0xFCFF5006 = 0xF7 (not identified), PWCR_1 bit 3 set (start).
  - The duty argument = the set-mode value "REF Adjust" (table 0x202ee7b8 entry 105: u16 at 0x203eaab9, 0..511, formatter sets a
    "save?" flag - string 'The new "REF Adjust" setting will be saved.'). On a FULL reset the applier FUN_2009f6d8 special-cases id 0x69:
    REF Adjust := the adjust block's REF OSC word **+0x118** (u16 LE; EEPROM logical 0x3FE18, working copy 0x203ebd97+0x118); a partial
    reset keeps it. ADJUST MODE item "REF OSC" (SM: TX on 435 MHz, set to +-30 Hz) stores +0x118. ICOM's ROM default block has 0x00FF.
  - FUN_2011b458 (from the hardware-refresh batch FUN_2011b538) only rewrites PWBFR_1G when its live value changes (menu editing).
    No other writer of PWM channel 1 in the image (channel 2 = backlight); **no temperature or GPS compensation**.
- **Firmware:** main/drivers/refosc.c (the stock set-up / duty-only update / release), rtcore/ref.c: applied every time PWRS rises
  (drvglue.c rails_get; REF3R3V = IC411 is a PWRS rail, SM p.82) with duty = cal +0x118 (this radio's block when plausible, else 255) +
  `reftrim` (block S, own key, default 0, -100..100); rails.c rails_pwrs_off releases REFV (input) before PWRS drops. Console: bare
  `ref` adds the trim lines to the scope REF line; `ref duty 0..511`, `ref ppm <x>` (18 ppb/step, measured; was an estimate of 46), `ref off` (reset state, A/B
  measurements), `ref stock`, `ref trim <n>` (stored); alias `refosc`. The calibration block is never written. GPS-disciplined check:
  not possible - no 1PPS line from the GPS receiver to a CPU pin is known (main/diag/M_GPS.md).
- **Diag:** m_ref.c does the same at every PWRS rise (no m_* test needs REFV at its reset state), `ref [duty n|off|stock]`.
- **Emulator:** models/timers.py Pwm (0xFCFF5000, STBCR3 bit 0 gate); rig policy: REFV only as PWM1G (function 6, PIPC) and only with
  PWRS (was: never driven).
- **Tests:** NEW fw-rx refosc_cal (fixture +0x118 = 0x0123 -> 291, stock register order, block unchanged), refosc_default (255),
  refosc_stop (released at RX_STOP, again at RX_START); fw-console refosc; diag-rf refv; diag-i2c a_nack: + the calibration-block read.
- **On the radio (no generator, antenna, RX only):** `ref` (duty / source); compare a known carrier with `ref off` vs `ref stock`:
  expected shift about +4 ppm (= +0.6 kHz at 145 MHz, +1.8 kHz at 435 MHz, +40 Hz at 10 MHz); absolute check on a standard-frequency
  carrier (RWM 9996 / 14996 kHz, BPM, a GPS-locked beacon) in USB with the DIGI / IQ spectrum. The measured shift calibrates the
  46 ppb/step estimate.
- **Measured on the radio (HP-referenced, out/refab_432.txt + out/edges_refstock.txt, merge v78):** `ref off` -> `ref stock` moves the
  432 MHz passband +1.8 kHz (= +4.2 ppm, as predicted). With the stock duty 252 the USB passband centres are 1500 / 1450 / 1375 Hz
  at 14 / 144 / 432 MHz: a residual of about -0.3 ppm. `ref ppm 0.3` (+7 steps) moved the 432 MHz centre only +50 Hz (~0.12 ppm,
  50 Hz resolution), so REFOSC_PPB_STEP is now 18 ppb/step (was 46, ~2.5x too big; +-30 %, refine with a TX carrier on the
  Siglent). The stock default stays duty = cal +0x118. fw-console refosc: `ref ppm 1.0` = +56 steps (duty 311).
- Suites (20261220v78, emulator): fw-rx 24/24, fw-tx 58/58, fw-boot 11/11, fw-console 8/8, fw-ui 14/14, fw-civ 19/19, fw-time 10/10,
  fw-settings 13/13, fw-noicom 5/5; diag: diag-rf 26/26, i2c 12/12, m_ifdsp 16/16, m_radio 52/52, m_tx 25/25, m_rxtx 22/22, m_txmod 9/9,
  m_audio 16/16, m_boot 29/29, m_dvdsp 12/12, dsp, diag. Radio image out/fw/OPEN705_20261220v78.FWM (2553105 B, md5
  68a8b3b54b88c5f4046d316b40abfab3, source id 1da377edf60a); not on the radio yet.

## 2026-12-20: fw 20261220v79 - the MOTION / LEVEL screen (accelerometer KX123) and the GPS screen (sky plot, SNR, fix)

- **Hardware checked in the service manual (20261220):** p.85 IC753 KX123: SCL = MO_SCL = P1_4 (ball B17), SDA = MO_SDA = P1_5 (C16) =
  RIIC2, 4.7 k R756 / R757 to 3R3V, SDO/ADDR + nCS on 3R3V (I2C, address 0x1F), INT1 = MO_INT = P7_12 (M1) with 100 k R759 to ground,
  TRIG grounded (R758 0 ohm), INT2 only to CP751, Vdd / IO Vdd = 3R3V through EP751; p.77 "IC753 ACCELERO" on MO_SCL / MO_SDA / MO_INT;
  3R3V is not the hold rail H3R3V: it comes from the PA-A unit (p.94 J101 pin 32 -> p.80 J51 pin 9), its regulator not traced.
  p.78: the GPS module is IC181 GSU-141A (docs/HW_INVENTORY.md updated).
- **RT-core:** rtcore/accel.c - the KX123 driver with a non-blocking RIIC2 state machine (at most 40 us for one flag, 400 us a call,
  20 ms = bus error, RIIC internal reset; 5 errors = FAILED), 50 Hz on the DRDY pin (time-out reads if the pin stays low), +-2 g, low-pass
  1/4, pitch / roll / tilt by an integer CORDIC atan2, MOVED / SHAKEN, a 5 s trace at 25 Hz, the zero stored as accelzero=x,y,z (block S).
  The chip runs only while held (the MOTION screen, `accel on`, an external MSG_ACCEL run) - otherwise CNTL1 = 0 and RIIC2 off; stock
  never wakes it and power-up leaves it in stand-by. A ready sample is also read from the application's sampling hook (api_sample).
  gps_inc.c: MSG_GNSS hold / release / get (the GPS screen runs the receiver with gpson=0; such a receiver is not a UTC source),
  api_gnss_get / api_gnss_sats, time to first fix, gpssys = gps / gps+glo / gps+glo+sbas -> @GNS 0x09 / 0x0B / 0x0F (the stock bits,
  main/diag/M_GPS.md; upper-case hex), changed while running: @GSTP, 500 ms, @GNS, @GSP. Console `accel [on|off|zero|clear]`, `gps [sats]`.
  docs/API.md 30.
- **Application:** app/motion.c + ui/MOTION.LAY (bubble level over an artificial horizon, pitch / roll, X / Y / Z bars, 5 s trace,
  STILL / MOVED / SHAKEN, ZERO / CLEAR / FREEZE; the axes are the chip's own - its mounting was not checked, the screen says so);
  app/gnssview.c + ui/GPS.LAY (sky plot by system, used = filled, tap = select; SNR bars with the legend; fix, DOPs, position, locator,
  altitude, speed / course, UTC, TTFF; SYS / USED / GNSS keys). Both from MENU > Display (rows 5 and 6: the group has 2 pages now);
  the GPS screen also from MENU > Time (last row). Themes DAY / NIGHT / PHOSPHOR / AMBER.
- **Tests:** NEW fw-motion (standby_default, driver, zero, moved_shaken, console, absent), fw-gnss (sky, robust, hold, gpssys - with the
  fixture emu/fw/fixtures/gnss_multi.nmea from emu/fw/gnssgen.py: NMEA 4.10/4.11 GPS + SBAS + GLONASS + Galileo + BeiDou + QZSS,
  synthesised, not a radio recording), fw-ui motion / gps (goldens motion, motion_amber, gps, gps_night), fw-input motion_gps_touch;
  the emulator's GPS model replays per-second blocks (block 0 = the first second after @GSP).
- **Results (emulator, image 3707924ece55):** fw-motion 6/6, fw-gnss 4/4, fw-ui 16/16 (group_display golden regenerated: the Display
  group's 5th row), fw-input 15/15, fw-time 10/10, fw-console 7/7, fw-api 8/8 (boundary allows api_accel_* / api_gnss_*), fw-settings
  13/13. Timing in the emulator (~1/8 of the radio's speed): every accelerometer call <= 550 us (budget 400 us + one step), 50 samples
  a second on fw-motion's rig; the MOTION screen's longest application pass 13.0 ms (home B 13.2 ms), GPS 4.7 ms steady and 25.9 ms
  with the sky plot and SNR bars redrawn (the satellites sorted, so the plot is redrawn only when they change). On the MOTION screen
  the emulator's long passes take ~35 of the 50 samples a second (the radio: all). Not run on the radio.
- Merge notes (v79 on main): the branch's commits were named v76; here they are v79. accel.c: the rate window now starts at the first
  sample, not at `accel on`. The sensor's start-up before its first DRDY made fw-motion console read 47.7 Hz for 50. Suites: fw group
  38/38 (fw-motion 6/6, fw-gnss 4/4, fw-ui 16/16), diag-m_gps 14/14. fw-ui wfall_perf failed on the v78 image alone (two 3D surfaces
  one DSP frame late, starts {'2':22,'3':2}; measured cost unchanged against v77; it moves with the code layout) and passes again with
  v79. To be fixed in the rig's time accounting (a full chunk charged when emu_start returns early, the ccnt read cost) - open.

## 2026-12-20: fw 20261220v80: 4 m with group 1's Po points / power curve / drive bytes when group 2's were never aligned (tbl4m)

- Radio 2026-12-20 (Siglent, 10 %): 50.1 MHz 0.73 W, 60 0.15 W, 65 0.04 W, 70.2 0.02 W, 74 0.03 W (out/tx4m_trim_10pct.txt). `tx cal` g2
  70M: Po points, power curve and drive bytes all ICOM's ROM default; the bias (FIDV / DIDV) is aligned 189 / 234, so v70's bias idea
  was not the cause. `tx drv4m` at 70.2 MHz / 10 %: +20 -> 0.27 W, +40 -> 0.33 W, +60 -> 0.35 W. It saturates: the APC target of
  group 2's power curve caps it.
- rtcore/tx.c tbl4m (default on): when group 2's Po points (+0x1A + 14 g), power curve (+0x5E + 8 g) AND drive bytes are all the ROM
  default and group 1's are all aligned (cal.c cal_po_default / cal_curve_default / cal_drive_default), rows of group 2 (60..74.8
  MHz) take group 1's Po points (meter), power curve + POCV correction (APC target) and drive bytes. That is the same PA, aligned at
  50 MHz. Group 1's frequency points are interpolated as on 6 m, and above its top point its top point is used. Bias (bias4m), ICCV,
  TRAPV and the filters are unchanged. `tx drv4m` stays a RAM-only extra on top; `tx tbl4m on|off` (RAM) is for the A / B
  measurement. The key-up log, `tx tbl4m` and `tx cal` name the group used.
- Tests: NEW fw-tx 4m_tables (g1 aligned and flat over frequency: 70.2 MHz POCV / DRIV = 50.1 MHz's; tbl4m off = group 2's ROM 60 / 72;
  drv4m on top; 50.1 MHz unchanged; with group 2's drive aligned: group 2's own); 4m_drive unchanged (eur_cal: group 1 not aligned
  either, so tbl4m stays off there).
- fw-jtty jtty_own / jtty_ref: the test connected the USB console AFTER dg_start, so the D+ pull-up had to happen in a 3M-instruction
  window between decoder steps; that window moves with the code layout, and failed on the v80 image. The console is now connected
  before dg_start, as the test's own comment intended. (v76's note blamed the first wdt_feed version's interrupt masking alone;
  that was only part of it.) Suites v80: fw group 38/38.

## 2026-12-21: fw 20261221v81: S-meter V/UHF rows from the tone-in-passband sweep (smcal_v72_vuhf_tone)

- The V/UHF "loss" was a measurement artefact: the TCXO at -4.2 ppm (REFV never driven before v78) put the +1 kHz tone at the USB
  filter edge. New sweep out/smcal_v72_vuhf_tone.txt (155 / 174 / 199 / 400 / 432.174 / 440 / 469 MHz, off / P.AMP1 / P.AMP2).
- tools/smeter_fit.py: a log named `*vuhf*` is the only source of points >= 150 MHz (the old v66 / v69 points there are dropped)
  and those rows take its OFF (MEAS, no longer the 12-09 values). The fit also drops bottom points more than 1 dB below the
  fixed-slope line (noise-floor lift; 400 MHz P.AMP). Table: 155 MHz OFF -122.0, 174 -120.0, 199 -110.8, 400 -119.4, 432 -118.1,
  440 -117.4, 469 -105.6 dBm; PRE about +11..16 dB, PRE2 = PRE1. Every measured row replays within 1 dB.
- docs/SMETER_CAL.md: sweeps place the tone at f + 1500 Hz - ppm x f until the TCXO trim is confirmed (smcal.py SMTONE / SMPPM).
- Tests: fw-rx smeter_rows with the new fixture; fw-ui pmr golden regenerated (one S-meter bar segment at 446 MHz, the new row).
  fw group 38/38.
- Merge into main as 20261221v82 (branch c472a1d, named v81 there, on v79): conflicts in tx.c resolved with v80's tbl4m. The 4 m key-up
  log names the bias (incl. `tx bias 2`) and the table group; the meter and `tx status` use po_disp_mw on tgrp() (group 1's Po points
  with tbl4m, then the row's po_k). Radio 2026-12-21 on c472a1d (100 %, Siglent): block 37-50 MHz OK; 4 m cap OK (60 MHz 30 % -> 1.77 W,
  Id 1.12 A; 62-66 MHz 25 % -> 1.0 / 0.53 / 0.28 W); 68 MHz uncapped tripped the Id guard (2850 mA, folded to 75 %); 70.2 MHz 1.22 W at
  1.99 A. Hence in v82: the cap is 50 % at 68 MHz, held to 69.99 MHz (the 4 m band 70.0..70.3 uncapped, guarded), and the 50.1 MHz Po
  factor is 1.310 (raw 6.1 / 6.2 / 5.6 W for 7.98 W; the 0.925 of 12-20 was an outlier). The row 24 Po factors were measured without
  tbl4m: to be re-measured on v82. fw-tx 4m_cap / po_corr expectations follow.

## 2026-12-21 field readiness on battery (fw 20261221v83, emulator only)

- **Low battery (new, rtcore/power.c lowbat_step):** stock FUN_2000c9b4 / FUN_2000d448 / FUN_2000ca3c (RE, main/diag/M_POWER.md 3):
  on the pack alone (no DC jack, no USB VBUS) with BTVIN below count 0x2AB (6.14 V) = LOW BATTERY: EV_POWER flags bit 0 (API: the
  former rsv bytes, `flags` / `lowbat_s`), "LOW BATTERY 6.10V OFF IN 25s" on the message line every 4 s, the log. 30 s of it = power-off
  (power_off: operating state saved first). The clock restarts while transmitting (stock clears its counter in the TX states). Released
  above count 0x30A (6.99 V) or when a supply appears. A reading below count 0x216 (no pack) is never judged. Console
  `charger lowbat on|off|<s>` (RAM). Before this the product firmware had no low-battery handling at all: the pack would run down until
  the hardware dropped out (no state saved).
- **HI VOLTAGE (new):** DC jack above ICOM's window, 8-bit VIN count > 0xD2 (15.86 V at 18.876 mV / 10-bit count; stock FUN_2000c6cc,
  the upper end of the DC-valid window; the manual's DC input 13.8 V +-15 % ends at 15.87 V). EV_POWER flags bit 1, "HI VOLTAGE 16.6V DC"
  every 4 s on the message line, the log. No shutdown (ICOM's limit only stops the charge: hold `vin`). The exact screen logic of ICOM's
  "HI Voltage" string (0x20363b20, no direct xref) was not traced. Open: ICOM 1.41 showed it at a nominal 13.8 V on this radio; our
  firmware read 14.1..14.9 V on the radio's VIN (out/radio* logs, supply voltage not recorded) - either the supply was higher than
  13.8 V, or the VIN path reads ~8 % high, or ICOM's main firmware misreads the analog report of our sub firmware. Measure the supply
  with a meter against `charger` vin_mv.
- **5 W on the battery:** already in place - ICOM's limit is the supply rule FUN_200625a8 (VDL 6.1..10.6 V -> the 5 W level,
  6.1..4.9 V ramp to 2.5 W, <= 4.9 V no TX), ported in rtcore/tx.c values() since M2. New regression test fw-tx/batt_limit.
- MENU > System > Charger on the pack alone now reads "battery 7.62V" (was "idle: no supply").
- Review (no change): accelerometer only while MOTION is open; GPS only with gpson=1 or the GPS screen (default off; auto time source
  uses GPS first, no NTP wait); DV-DSP never started by itself; WLAN / BT off by default (station mode with no network retries 10/30/60 s
  and keeps the CC3120 powered - switch WLAN off in the field); no auto power-off, no backlight timer (fixed 60 %, MENU > Display);
  POWER held 2 s saves the state then deep standby; the main loop never sleeps (no WFI), so a lower waterfall rate saves little power
  until an idle WFI is added - not changed the night before the field use.
- v83 also: the row 24 Po factors re-measured on the v82 candidate (tbl4m + caps, 100 %, Siglent): 60 MHz 1.38, 62 1.42, 64 1.24, 66 1.33,
  68 1.39, 70.0-70.3 MHz 0.95 (raw 1.6 / 1.3 / 1.4 / 0.7 / 0.7 / 1.0 W for 2.20 / 1.85 / 1.74 / 0.93 / 0.97 / 0.93 W). With tbl4m and the
  caps, 4 m is safe: Id <= 1.68 A everywhere 60-70.2 MHz, no guard trip (60 MHz 30 % 2.20 W 1.29 A; 64 MHz 25 % 1.74 W 1.68 A; 68 MHz
  50 % 0.97 W 1.52 A; 70.2 MHz 100 % 0.89 W 1.43 A); 50.1 MHz 8.00 W (Po 7.9), 57 MHz 8.07 W (Po 7.8). The cap table is unchanged.
  Note: the firmware reads vin 13.515 V with the owner's supply set to 13.0 V (~+4 %) - relevant for the 15.86 V HI VOLTAGE threshold.

## 2026-12-21 fw 20261221v84: PLL lock recovery after a boot on 50..70 MHz (emulator only)

- Radio bug (v61, v77, v83, sub 2.12): booted with the dial at 50..70 MHz (centred-plan LO 88.95..109 MHz) the receiver went "HELD: PLL
  not locked within 300 ms" and stayed HELD, also after retunes inside 50..70 MHz; 144 / 432 MHz locked; one visit to HF (7.074 MHz)
  and 50 / 70 MHz locked from then on.
- What the HF visit does: FD 15 below 25 MHz powers the LMX2571 down (sub/subfw/op.c tune: R23 0304, R0 1042); the next FD 15 from
  25 MHz up then runs the FULL restart (RESET R0|2000, the whole start-up set R60..R1, the LO registers, FCAL). A retune while the PLL is
  up writes only the changed LO registers + R0 0043 (FCAL) - which did not help on the radio. The boot-time first FD 15 is also a full
  restart (op.started = 0): its PLL words differ from the post-HF restart only in the RESET word (R0 2000 vs 3042) and in timing (the
  chip enable PC12 rises 200 us before the RESET at the very first start). Root cause NOT proven (no radio access here); suspects:
  the 200 us after CE / power-up too short for the first RESET + start-up set (registers outside R17..R22 never re-written until the
  next full restart), or the RESET word. Sub-firmware change left for a radio test.
- Fix (main firmware, rtcore/rx.c lock_watch): a lock wait that times out (300 ms) now does what the HF visit does - FD 15 on
  7.074 MHz, FD 15 on the frequency again - logs "rx: PLL not locked within 300 ms at <f> Hz: PLL restart through 7074000 Hz (n of 2)"
  and waits again; HELD only after 2 restarts (~0.9 s). Counter rx_relocks.
- Tests: fw-rx boot_4m_relock (new: boots at 50.1 MHz with a model PLL that does not lock on a low-VHF LO until an FD 15 below 25 MHz -
  RUNNING via the restart; a PLL that never locks is HELD after 2 restarts); hold / retune_burst wait the longer HELD time.

## 2026-12-21: fw 20261221v84 = THE FIELD BUILD (v83 field readiness + v84 PLL lock recovery), pushed 04:1x UTC

- Suites on v84: boot group 15/15 green; fw group 35/38. The three failures are known emulator-timing items, none a firmware
  regression (on the post-field list: the rig's time accounting):
  - fw-boot handover: "first DCLK 150 us after nCONFIG high (>= 230 us)" - delay_us / ccnt cap in the rig, layout-dependent; on the
    radio the FPGA loads fine (verified on the radio with 2e2fdb5).
  - fw-ui wfall_perf: two 3D surfaces one DSP frame late ({'2':22,'3':2}), the same layout-dependent cadence as on v78.
  - fw-dec3 js8_slow: one JS8 slow decode dt 0.46 s vs the host's 0.3 s (limit 0.1); also seen in the field-readiness agent's tree.
- v83 was not tested on its own: its run was stopped for v84 = v83 + 2e2fdb5 (the deadline); v84's run covers it.

## 2026-12-21: fw 20261221v87: the operating state kept ~2 s after the last change (hot ring in block S)

- Owner (approved "rob zmiany zapisu"): keep the operating state about 2 s after the last change, as stock ICOM does (its VFO
  record 1.3..1.5 s after the last change; analysis in docs/ICOM_STATE_MEMORY.md, RE notes only). v85 / v86 kept it 60 s after.
- **Design (rtcore/eepcfg.c "hot ring", docs/EEPROM_PRODUCT_SETTINGS.md 4.2 block H):** the hot keys `rstate` and `pmrch` also go
  into a ring of one-page slots inside block S: every page of S above the text of its chip's copy (slot i: chip A/B by i & 1,
  page 7 − (i >> 1), memory 0xFB00 down to 0xF500). Block S has no unused fixed region (both 2 KiB copies own all 16 pages), so
  the ring takes the pages the texts do not need; the text keeps its full 2032 bytes (no ENOSPC regression), a long text
  leaves fewer slots: 14 at ≤ 240 bytes, 8 at ≤ 1008, 0 above 1776 on both chips (then the hot change goes with the lazy
  text commit as in v86). Slot = header "O7HS" v1 + ring sequence + CRC-32 + tseq (the text sequence when written) + the hot
  lines; one page write per commit, read back; the newest valid slot wins, a torn one fails its CRC (the previous slot, other
  chip). Every text commit still carries the hot lines and now writes only the pages its text needs; at start a slot wins
  when its tseq ≥ the copy's sequence. Band stacks `rstk<band>` stay lazy text keys (60 s, ~15 × 50 bytes do not fit a slot).
- **When:** the application puts a change at the next 250 ms check (was 2 s); the store commits a slot 1.5 s after the last hot
  put, at the latest 5 s after the first (dial turning on and on), never closer than 2 s: in the EEPROM ≤ ~1.8 s after the
  last change. Flushed at power-off / reboot / bootmenu / REBOOT_BL / low battery (state_flush, eepcfg_flush: a slot when
  only the hot keys are pending). HI VOLTAGE only warns (no power-off): nothing to add. Not counted against the 32.
- **Wear (GT24C1024 data sheet rev. C9, Giantec, features p.1: "Endurance: 1 Million cycles", page 256 bytes, tWR 5 ms max):**
  N = 8 slots: continuous tuning (a slot every 5 s, 720 an hour) = 90 cycles a page an hour → 11,100 h (3.8 years at 8 h a
  day of a dial that never rests); worst pattern (a slot every 2 s, 1800 an hour) = 225 → 4,400 h; tune-and-listen (one a
  minute) → 133,000 h. The brief's example (a commit every 2 s, 8 h a day, N = 16) would be 3 years; the 5 s cap while the dial
  turns buys the margin with N = 8. The text pages get fewer writes than in v86 (rstate no longer makes lazy text commits).
- **Migration / downgrade:** a v86 store (rstate in the text, no slot) restores from the text, then the ring is written once.
  v86 never looks past the text length and overwrites the slot pages with 0xFF when it commits: the ring just empties.
- **Tests (fw-state):** NEW hot_rotate, hot_torn, hot_migrate, lowbat_flush; lazy_cut rewritten (3 s kept, 1 s either; was 66 s
  kept / 30 s lost), lazy rewritten (tuning = hot slots, no text commit; rstk still lazy 60 s), restore (one text commit before
  the power-off: the first change goes with EEPORIG; the ring has the state). RED on v86: lazy_cut, hot_rotate, hot_torn,
  hot_migrate (lowbat_flush already green: power_off flushes since v25 - kept as a guard).

## 2026-12-21: fw 20261221v85: the operating state survives every reset of our own (console reboot / bootmenu, REBOOT_BL)

- Owner (field test after v84): a frequency set by the console `freq` or CI-V 05 / 06 was gone after a restart, even 40 s later; knob
  changes stayed. Cause: the operating state (rstate / rstk) is a LAZY key - in RAM within 2 s, committed 10 min after the first change
  or at power-off - and only power_off() put + flushed it. The console's `reboot` / `bootmenu` and the API's REBOOT_BL reset without it,
  so everything since the last commit was lost; the owner's knob test had ended with a POWER-key power-off. (The application follows
  console / CI-V frequency changes through EV_STATE; that part was correct.)
- Fix: rtcore/power.c state_flush() (a transmission given back, app_state_save, eepcfg_flush bounded 1 s), called by power_off() and now
  also by console.c leave() (reboot / bootmenu) and rtcore.c REBOOT_BL before the reset.
- Still by design: a power LOSS without the POWER key (battery pulled, DC cut) keeps only what was committed (the 10-minute lazy commit).
- Tests: NEW fw-state reboot_keeps - CI-V 05 14.2 MHz + `reboot` at once -> restart on 14.2 MHz; console `freq 21074000` + REBOOT_BL at
  once -> 21.074 MHz; the DIAL (+5 detents) + POWER held -> that frequency. Fails on v84 (the first two), passes on v85.
- v85 also (coordinator, field use): the operating state is committed 60 s after the LAST change (eepcfg.c LAZY_MS, debounced; was 10 min
  after the first). With the application's 2 s put that is ~62 s after the last change; still flushed at power-off and before reboot.
  Only the pages that differ are written (+ page 0), alternating copies A / B. Wear estimate: at most one lazy commit a minute = 60 an
  hour = 30 a copy, so <= 30 writes an hour on any page; with the GT24C1024's page endurance (1,000,000 cycles typical for the part class
  - to be confirmed in its data sheet) >= 33,000 hours of tuning-with-pauses per page (4 h a day: > 20 years).
  Tests: fw-state lazy (rewritten: tuning -> none; 30 s at rest -> none; 60 s -> one commit; unchanged -> none) and NEW lazy_cut (a change,
  66 s, DC cut -> kept; a change, 30 s, cut -> the older value).

## 2026-12-20: Japanese (J) IC-705: EU + JA packages, J-keyed bootloader variant, sub-CPU safety (emulator only)

- Owner request: package A for ICOM's E updater AND for the Japanese one. `tools/build_release.sh` (REGIONS="EU JA", CI too):
  `OPEN705_<ver>_EU.dat`, `OPEN705_<ver>_JA.dat`, `OPEN705_<ver>_UPD.dat`, `OPEN705_<ver>_JA_UPD.dat` (+ `_WITH_BLxx`,
  `sdcard_JA/`, `manifest_JA.json`, `OPEN705_BOOTLOADER_..._JA.bin`). J format fields as RE data (`tools/icom_format.py` FAMILY,
  checked against 705J140/141 when present), J ID block in the pinned bootloader (`tools/blrekey.py`, round trip exact).
- Package A names: ICOM's updater lists only names of <= 23 characters before `.dat` (QEMU, ICOM J 1.40) - the first
  `..._ICOM_JA_TO_OPEN.dat` was invisible; now 22 characters, the builder refuses longer ones.
- Sub-CPU safety (installer step 4, policy.c): ICOM's boot block erases the sub-CPU application before any stub runs, so it
  cannot be read back; an application Restore ICOM cannot put back (J, unknown) is replaced only with a verified backup on
  the card (`\OPEN705\BACKUP\SUB_<identity>_<CRC-32>.BIN`, SWD dump), boot-block allow-list (E 0f92c1c0 + the backup's),
  restore mode (`\OPEN705\RESTORE_SUB.TXT`). docs/RELEASE_PACKAGES.md "Sub-CPU safety", docs/INSTALL_FROM_ICOM.md
  "Japanese radios", docs/REGIONS.md section 6.
- Private QEMU (ICOM J 1.40, J-reporting sub-CPU): EU refused ("Illegal Data"); JA accepted; without backup the installer
  stops before the sub-CPU; with backup open705 installs and runs; restore mode + Restore ICOM 705J141 -> flash = J141 end
  state, sub-CPU flash byte-identical.
- Installer link fix: `__fastbss_*` / `__fastfb_*` (start.S since fw 20261219v14) - the installer did not link on main.
- Package B size: unchanged rule, the same for both families (they differ only in 32 bytes of the bootloader body). With
  today's firmware (fw 20261220v67, the newest .fwm built on this host, 2540817 B) package B is 1998944 B, 884832 B over ICOM's
  0x110000: the builder refuses both (REGIONS=JA alone: the same 1998944 B, 884832 B over);
  test builds used fw 20261218v24 (v0.4's firmware): package B 1001584 B, margin 112528 B.
- Suites: rel-regions 13/13, rel-check 23/23, rel-policy 582 checks, sub test_subprog 19/19 (incl. BootListAndBackup 4; harness
  fix in sub/emu/rza1.py: a slice that stopped in Thumb code resumed as ARM), test_update_cycle 16/16, test_subbl 52/52; boot group all pass
  (core 16, bootloader 6, integration 3, fwm 9, menu 6, restore 7, blupdate 4, usbmon 10, hwcheck 17, ui 14, display 10, dspfpga 20,
  audio 10, xipcache 8, icomscan CLEAN) with the bootloader built from source. Packages (fw 20261218v24 test build, installer
  c466f9444f9b): A EU f9d41c1b..., A JA 69e46415..., B 2e708b51..., B JA 7161a5c4...; both A listed + EU refused + JA installed and
  restored on the private QEMU J.

## 2026-12-21: two-step install; EU/JA packages merged; release v0.5 prepared (fw 20261221v85 + bootloader 0.7 cacc77cd0dfa)

- Merged the EU/JA package work (a5a2067, incl. cbeac71 docs/REGIONS.md): `OPEN705_<ver>_EU.dat` / `_JA.dat`, J format fields,
  tools/blrekey.py, J sub-CPU safety. Conflict only in this file.
- Bootloader 0.7 cacc77cd0dfa pinned (`prebuilt/bootloader/`, md5 1e09c72a3c4de87b63ccd63cc2a9fe39) = the bootloader sources of
  fw v85 (847f521). Note: main's bootloader sources now build 7bbb9451bce4 (the merge extended official_md5.h with
  705E141 / 705J140 / 705J141); the pinned 0.7 does not carry that list.
- Package B (2029616 B) is 915504 B over ICOM's range 2: the install is now two steps (docs/RELEASE_PACKAGES.md "Two-step
  install"). Package A = bootloader + step-1 installer (144864 B, `main/installer STAGE1=1`, bundle BOOTLDR + NOTICE,
  PKG_F_STAGE1); it checks package B on the card (policy.c stage2_check), erases its own header and the bootloader installs
  \recovery.dat by itself. Release sdcard/ = recovery.dat + IC-705/OPEN705_<ver>_EU.dat: two files, one ICOM update.
- release.conf: v0.5 (EXPECT_SHA256_* recorded; ci/build.sh release built twice: identical), v0.4 kept as a comment;
  NIGHTLY_BL_IMAGE = 0.7. Packages carry fw `20261221v85 9867dc455b33` (v85 + the merge's subprog.c; the radio's v85 is f4f965645f9c).
- Suites: rel-policy 609/609, rel-regions 13/13, rel-check 23/26, NEW rel-twostep 22/22 (QEMU: ICOM's write modelled, full /
  no file / file added + power cycle; product fw in flash 42.6 s guest after the start), boot core 16, bootloader 6,
  integration 3, fwm 9, menu 6, restore 7, blupdate 4, icomscan CLEAN (source build 7bbb9451bce4). rel-check's 3 failures:
  the ICOM-data scan (only with inputs/705E140.dat present) finds 1548 B in firmware-main against the reviewed 1280 B -
  cal_default, tx_band, ctcss_dhz, icom_dcs, pmr_ct, q65_perm (RE / public standard tables); a firmware content question,
  not the packaging: the limit needs the owner's review. Without the ICOM file (CI) the build passes.
- Private QEMU rehearsal through ICOM's own updater (out/rehearsal_v05/): EU 1.41 -> package A -> step 1 -> step 2 -> fw v85,
  ~101 s from YES; Restore ICOM 705E141: 0 of 256 blocks differ from the 705E141 end state, sub-CPU back to 1.20-E00; without
  recovery.dat the step-1 installer stops in the menu, nothing written; then menu 2 (writes package B, waits on its result page)
  + menu 1 -> fw v85; J 1.40 (705J profile): EU refused "Illegal Data", JA with the sub-CPU backup -> fw v85.
- Open: the step-1 failure reason is not visible on the screen (scrolled away; only INSTALL.TXT); the bootloader's
  official-md5 log line never matches; menu header text runs together with a step-1 firmware-main.

## 2026-12-21: sub-CPU firmware 2.12 (rebuilt): LMX2571 power-up timing per the data sheet (emulator only, RADIO TEST PENDING)

- Follow-up to v84 (main rx.c lock_watch relock through 7.074 MHz - KEPT). Suspect: the boot-time first PLL start right after chip
  enable. Main firmware version NOT bumped; the sub version stays 2.12 (the installer compares the image CRC, not the version).
- Old sequence (sub/subfw/board.c pll_enable / pll_load_table, op.c tune): CE (PC12) HIGH, delay_us(200), R0 RESET (R0 shadow | 2000:
  2000 at boot, 3042 after HF), delay_us(200), R60 .. R1 descending (44 words), delay_us(200), the changed LO registers R22 .. R17, R0
  0043 (FCAL_EN) last. Power-down exit on the stock-frame path (R23 0344, R0 0042) was followed by the LO words and the FCAL word only.
  Measured on the emulator (one cycle per instruction): CE -> RESET word 164 us; POWERDOWN 0 -> FCAL 144 us strobe to strobe with four
  LO words in between (fewer words: less). On the chip delay_us(n) is about 1.5 n us (12-cycle loop turn at 16 MHz, objdump).
- Data sheet (TI SNAS654A, Rev. A July 2016): 7.5.1 p.15 "Recommended Initial Power on Programming Sequence": Vcc up; CE HIGH; "Wait
  100 us for the internal LDOs to become stable"; valid reference at OSCin; R0 RESET=1; "R60, R58, R53, ..., R1 and then R0". 7.5.2:
  N change -> registers, then R0 with FCAL_EN = 1. 7.3.11 p.13 and 7.6.31 p.34 (R0 POWERDOWN): after power-down (bit or CE) R0 with
  FCAL_EN = 1 again, "A 100-us wait-time is recommended before programming R0". 7.3.6 p.12: "a valid OSCin signal must present before
  VCO calibration begins". 6.5 p.6: tVCOCal 140 us. No CE-to-SPI row in 6.6, no lock wait required. Pins p.4: VregVCO 2.2 uF, VrefVCO 0.1 uF.
- SM p.90: IC201 LMX2571 pin 19 CE = net RESPL (sub PC12, direct, not through the R205 array); Vcc3p3 pins = 3R3V through EP201 (not
  switched with CE), VregVCO C205 2.2 uF, VrefVCO C204 0.1 uF; OSCin from J201 (main unit, the 64.512 MHz TCXO X411 on the PWRS rail,
  docs/HW_INVENTORY.md). So CE alone starts the LMX2571's internal LDOs; there is no separate regulator ramp behind CE.
- Verdict: 2.12 met the data sheet's 100 us only with ~1.6x (emulated) / ~3x (chip) margin. Not proven as the root cause - the other
  open suspect is the reference (TCXO on PWRS) not yet stable at the first FCAL after power-on; main-side, not changed here.
- Change (fw.h constants): CE -> RESET PLL_CE_SETTLE_US 2000 (20 x 100 us); RESET -> set 200 and set -> LO/FCAL 200 unchanged; NEW
  PLL_PD_EXIT_US 200 after R0 with POWERDOWN 0 (op.c pll_power(1)) before any R0 with FCAL_EN. Register values / order unchanged
  (stock word comparison unaffected); the first FD 15 after boot takes ~3 ms longer on the chip (main waits 300 ms).
- Tests: sub/emu/test_operate.py PowerUpSequence (new, 3): first FD 15 after boot at 50.1 / 60 / 70.2 MHz (centred plan) and 145 /
  28.0725 MHz - CE once, R0 RESET first, R60..R1 descending, no R0 in between, R0 0043 last, only R17..R22 after the set, CE -> RESET
  >= 1500 us emulated, RESET -> set and set -> FCAL >= 150 us; the restart after HF keeps CE (no second wait) and the same order; the
  stock-frame power-up waits >= 150 us besides the words before the FCAL. RED on the old code (164 us; power-down exit).
- RADIO TEST PENDING (needs the new sub image installed): cold boot (power off/on) with the dial on 50.1, 60 and 70.2 MHz, 10 times each;
  pass = receiver RUNNING each time with the lock_watch relock counter rx_relocks = 0 (no "PLL restart through 7074000 Hz" log line).
- Suites: sub 10/10 (boot, stub, diagfw 44, operate 48 incl. PowerUpSequence 3, stock_compare, subprog, update_cycle, tools, safety,
  subbl); with the image synced into the diagnostics: sub-image-sync 12/12 and diag-subdiag 13/13 (rebuilt diagnostics image).
- NOT embedded: main/diag/sub_diag_image.bin is still the old 2.12 (md5 62cd0dcf1823047bf0dc9e64ee9e5b90) because release.conf v0.5
  pins it (SUB_IMAGE) with recorded package sums and tag v0.5 does not exist yet. Until the coordinator tags v0.5 and then runs
  tools/sync_sub_image.sh --update (+ scripts/build_diag.sh), sub-image-sync reports "differ" for the image (11/12) - expected.
  New sub image sub/out/open705_sub_diag.bin md5 8ea6ed957c6bb442309140ec178e4600. Not on :8099, not on the radio.

## 2026-12-21: sub-CPU 2.12 rebuilt again: the first FD 15 after boot PRIMES the LMX2571 (emulator only, RADIO TEST PENDING)

- Radio (v86 + sub 2.12 with the CE / power-down waits above, out/radio2/pll_reboot_2026-12-21.txt): 15 of 15 warm reboots at 50.1 /
  60 / 70.2 MHz logged one "PLL not locked within 300 ms ... PLL restart through 7074000 Hz (1 of 2)" and then RUNNING. So the CE timing
  was not the cause. Boot log (out/radio2/pll_boot_log_v86.txt): PWRS on 2538 ms, REFV 2598 ms, SHARC 6774 ms, FD 15 6838 ms, timeout
  7138 ms - the TCXO X411 (VCC REF3R3V from IC411 LP5907 with EN = PWRS, VCONT from REFV through R411, buffer Q411 / Q412 on 5VA,
  SM p.82; OSCin of IC201 from J201 through R201 18 ohm, SM p.90) had been powered 4.3 s and trimmed 4.2 s before the
  first calibration, so a missing / settling reference is unlikely.
- How "locked" is read: UNLK = IC201 MUXout pin 10 through R205 (SM p.90) to main P0_4, read directly (ifdsp.c pll_locked) - not through
  the sub-CPU, nothing sticky; the start-up set writes R39 = 11FB (SDO_LD_SEL 1 = lock detect, LD_EN 1; SNAS654A 7.6.9). The wait starts
  after the FD 15 answer, i.e. after the sub has written every word (FD 15 runs in the sub's main loop and answers after op_tune).
- Emulator (sub/emu, the real sub image): boot + FD 15 70.2 MHz vs boot + 70.2 + 7.074 + 70.2 MHz. The restart words differ in ONE word:
  the RESET word, R0 2000 at the first start (R0 shadow 0) against R0 3042 after the HF visit (shadow 1042). Same 44 set words, same LO
  words 8d68 / 3021 / cb88, same R0 0043 last. SNAS654A 7.6.31: R0 2000 = RESET with POWERDOWN 0, F1F2_SEL 0 (F1 registers, which the
  set then zeroes: R1..R4 = 0) and R0[5:1] = 0 ("Program 1h"); R0 3042 = RESET with POWERDOWN 1, F2 and R0[5:1] = 1. If the chip keeps
  the non-RESET bits of that word, it is powered down through the whole set after the HF visit and leaves power-down WITH the
  calibration (R0 0043), while at the first start it runs through the set on F1 with zero N/DEN and calibrates F2 from that state.
  ICOM's own sub never starts like our first FD 15: at boot ICOM's main sends FC 0D 03 without a frequency (RESET 2000, the set,
  R23 0304 / R0 1042 = powered down; emulator, stock image), every later start resets from that power word. Best hypothesis (not
  provable without the chip): the first calibration after a RESET 2000 that leaves the chip running is what fails on the low-VHF LO.
- Fix (sub/subfw/op.c pll_prime, fw.h PLL_PRIME_US 5000): the first FD 15 from 25 MHz up since the chip enable sends the 2.12 start,
  waits 5 ms, powers down (R23 0304, R0 1042) and then sends the restart of the HF visit - word for word the radio's relock sequence
  (proven 15 of 15), without main's 300 ms timeout. Retunes, main's relock, FD 15 below 25 MHz first, stock frames: unchanged. FD 15
  flags bit 3 = primed; sub console `o` "primed N". About 51 more PLL words and 5 ms (~7.5 ms on the chip) once per run mode.
- Main (rtcore/rx.c lock_say / rx_pll_describe, console.c): the first lock since boot and every lock that needed a restart are logged
  "rx: PLL locked at <f> Hz <n> ms after the last tune (<r> restart(s) in this wait; since boot: lock waits W, relocks R, HELD H)";
  console `status` line "pll:". The v84 relock (lock_watch) stays as the fallback.
- Tests: sub test_operate PowerUpSequence rewritten (first tune = prime + restart, the restart word-for-word the post-HF restart, R0
  2000 then 3042; HF-first not primed; retune / relock / not primed again, primed again after a run-mode stop), TuneLock and Tune
  updated; fw-rx NEW boot_4m_first_lock (one lock line, relocks 0, console counters), boot_4m_relock checks the lock line after the restart.
- RADIO TEST (needs the new sub image installed, then any main fw with this rx.c): warm and cold boots at 50.1 / 60 / 70.2 MHz (5 each).
  Pass = the boot log has "rx: PLL locked at <f> Hz ... relocks 0, HELD 0" and no "PLL restart through 7074000 Hz"; `status` "pll:"
  relocks 0; sub console `o` "primed 1". If it still relocks: the prime did not change the chip state - next suspects the 300 ms of
  running before the HF visit (raise PLL_PRIME_US) or the R0[5:1] = 0 / F1 of the RESET word (try a first RESET word 3042).
- Suites (emulator): sub boot 10, stub 9, diagfw 44, operate 50 (PowerUpSequence 5), stock_compare 1, subprog 19, update_cycle 16,
  tools 2, safety 12, subbl 52 - all OK; fw-rx 26/26 (boot_4m_first_lock RED on 586d01f: no rx_first_lock_hz / no lock line; GREEN
  after); fw-console 7/8 (bootmenu: out/open705_bootloader.bin not built in this worktree - environment, not this change).
- New sub image sub/out/open705_sub_diag.bin md5 7ee555ed5253fe60c7f9906dc41479f4. NOT embedded (main/diag/sub_diag_image.bin
  stays pinned by release.conf v0.5, as for the previous 2.12 rebuild): install it with the sub update path the owner used for
  bf61185 (out/radio2/subflash_2026-12-21_pll.txt). Not on :8099, not on the radio.

## 2026-12-21: main restart with the sub-CPU running - FD 12 PLL_OFF before the first FD 15 of every link (emulator only)

- Radio with 5cd7eb1 (sub crc 81ce9749, main b5c9f40262f6): the first boot after the sub flash (sub freshly reset) locked at once
  ("PLL locked at 70200000 Hz 0 ms after the last tune ... relocks 0") - the prime works; but 15 of 15 warm main reboots (console
  `reboot`) still needed the relock (out/radio2/pll_reboot_prime_2026-12-21.txt).
- Cause: a main reboot without FB A3 (console reboot / bootmenu, REBOOT_BL, watchdog / fault resets) does not reset the sub-CPU (H3R3V);
  main's start sends FB A4 while the sub is already in mode 2 (sub main.c mode_change: only matrix_scan), so op state stays: PLL
  started, on, the old LO, CE high. PWRS went off with the main CPU, so the TCXO X411 / OSCin of the LMX2571 (SM p.82, p.90) was gone
  for seconds. The first FD 15 on the same frequency writes NO PLL word (LO unchanged): no VCO calibration on the returned reference
  (SNAS654A 7.3.6: a valid OSCin must be present before VCO calibration) -> UNLK low -> relock. Emulator: test_operate
  PowerUpSequence.test_main_restart_with_the_sub_running shows the empty word list. So the earlier "first start" analysis covered
  only a fresh sub; the warm-reboot failure is the missing recalibration, and both are cured by the same fresh primed start.
  (A POWER-key power-off sends FB A3: the sub's run-mode stop resets the op state and drops CE, so a power-on primes already.)
- Fix, chosen: main asks explicitly. rtcore/rx.c tune(): before the first FD 15 of every sub-CPU link (main start, or the link back
  after it was down) FD 12 PLL_OFF (exists since sub 1.00, allowed by subcpu.c frame_allowed): chip enable low, the sub forgets its
  PLL state; the FD 15 then is a first start, primed. Sub diag.c FD 12 also clears the R0 shadow (as op_reset), so that start is word
  for word the one of a freshly reset sub that locked on the radio (RESET 2000 ..., power-down, RESET 3042 ...). Log "rx: FD 12
  PLL_OFF before the first tune on this sub-CPU link ...", counter rx_pll_offs. Why not arm the prime in the sub on FB A4 / A1: main
  sends FB A1 at every key-up and FB A4 after every transmission (tx.c sub_clear), so the sub cannot tell a main restart from the end
  of a transmission; an explicit command from the side that knows it restarted needs no guess and no protocol change, and works with
  every open sub firmware (older ones: CE cycle + plain first start, the v84 relock still catches it).
- Tests: sub test_operate PowerUpSequence.test_main_restart_with_the_sub_running (RED on 5cd7eb1: RESET word 2042 instead of 2000 after
  FD 12; operate 51/51 after); fw-rx NEW warm_reboot_fresh_pll (sub model warm_sub_stale: FD 15 from 25 MHz up stays unlocked until FD 12
  or an HF FD 15; RED on 5cd7eb1: relocks 1, no FD 12 - the radio's result; GREEN after: FD 12 then FD 15, relocks 0, FD 12 once);
  test_m_ifdsp OpenSub model answers FD 12 (status 0, unlocked).
- RADIO TEST: install the new sub image AND main from this commit; 5 warm reboots (console `reboot`) each at 50.1 / 60 / 70.2 MHz plus a
  few POWER off/on cycles. Pass = boot log "rx: FD 12 PLL_OFF before the first tune ..." then "rx: PLL locked at <f> Hz ... relocks 0",
  `status` "pll: ... relocks 0"; sub console `o` "primed" counts one per main start.
- Suites: sub boot 10, stub 9, diagfw 44, operate 51, stock_compare 1, subprog 19, update_cycle 16, tools 2, safety 12, subbl 52 - all
  OK; fw-rx 27/27. New sub image sub/out/open705_sub_diag.bin md5 a2e502a6a9be3769704e3a905e7c0618 (not embedded, as above); main
  source id 11429e371696 (emulator build).

## 2026-12-21: emulator timing - one time base (instructions counted as executed)

- **Cause of the layout-dependent results** (fw-ui wfall_perf, fw-boot handover DCLK, fw-dec3 js8_slow, fw-jtty windows: red on
  v84, green on v85 with no change of theirs): the rigs (emu/diag/rig.py, emu/uimodel/uirig.py) charged instruction time as
  `chunk x CYC_PER_INSN` at every until-check of svcemu.Machine.run. Inside a chunk the clock stood still except for the ccnt
  hook's 50 us per counter read, so what the firmware measured between two reads depended on how many chunk boundaries fell in
  between (= on the code layout, up to one chunk = 42 us at chunk 2000), and a chunk stopped early (the ccnt hook's held-back
  IRQ, an XIP eviction, an exception) was charged a whole chunk anyway.
- **Now (emu/svcemu.py "virtual time"):** self.cycles moves by (1) instructions Unicorn actually executed x m.cyc_per_insn
  (its own emu_counter, located once per process by a self-check; no fallback), folded in whenever the time is read - a counter
  read or a model inside a chunk sees the instructions run so far, an early stop costs only what ran; (2) ccnt_step per counter
  read; (3) the models' explicit waits. The rigs set cyc_per_insn (diag/fw rig 8, or the suites' own CYC_PER_INSN = 2; uirig 8
  while a probe runs, via m.insn_gate) and no longer add time. bootrig's passive-serial clock (firmware-timed waits only) uses
  m.insn_cycles instead of m.chunk_cycles. The budget of run(max_insns=) counts instructions executed.
- **Test:** fw-rigtime (emu/fw/test_fw_rigtime.py, new in scripts/test_all.sh): the same loop entered 0..1999 nops early, stopped
  once mid-loop by a hook, and doubled. Before the fix: layout 67200 / 83200 cycles by entry offset, early stop 67200 / 83200;
  after: 67344 everywhere (6018 instructions x 8 + one read 19200), doubled loop exactly +64000.
- **Suites (boot + diag + fw on v85, before / after, same environment):** every result the same; fw-ui wfall_perf figures move by
  < 0.5 % (e.g. longest pass 12433 -> 12366 us, 3D surface 10216 -> 10223 us). One threshold changed: fw-tx wdt_feed_race wrote an
  "interrupt's later" OSTM1 count only 7 counts ahead of the Python-side read and relied on the clock standing still inside
  the call's chunk; the ~15 counts wdt_feed's own instructions take before its OSTM1 read now pass, so the lead is 100 counts
  (3 us, still far below the 1 ms the test is about). sub-* need the stock sub-CPU dump (SUB_STOCK_BIN) and do not use svcemu.

## 2026-12-21: J radios - install without a sub-CPU backup by explicit consent (emulator only)

- Owner: a J radio cannot be read over SWD, so the backup the installer asks for cannot be made. New: `\OPEN705\BACKUP\NO_BACKUP.TXT` =
  the consent sentence + the sub-CPU identity of the refusal screen (`main/installer/policy.c sub_consent_check`, `SUBD_WRITE_CONSENT`).
  Replaces only the missing backup, J only, renamed after use. docs/REGIONS.md section 7, INSTALL_FROM_ICOM.md "Japanese radios".
- **Risk that remains:** the boot-block check comes after ICOM's boot block erased the application; an unknown J boot block leaves the
  sub-CPU empty. The installer saves it (`SUB_BOOT_<crc>.BIN`); recovery with a package that knows it, or the diagnostics' `subflash diag`.
- Failure page of both installers: cleared first, so the reason stays visible; step-1 hint says "menu 2 Install, then 1 Start firmware".
- After consent there is no way back to stock: ICOM J 1.41 with our or ICOM's E sub-CPU firmware shows a version error at each start, then
  receives (REGIONS.md section 8, with the option of ICOM's E image at flash 0x262000: works, but rewrites the sub-CPU at every start).
- Suites: rel-policy 647/647 (RED first: missing functions), rel-regions 13/13, rel-twostep 22/22, sub test_subprog 19/19, rel-check 24/27
  (the known ICOM-data limit, 1548 B against 1280 B, only with inputs/705E140.dat). Installer sources changed: a rebuild of v0.5 does not
  reproduce the sums recorded in release.conf.

## 2026-12-23: fw 20261223v04 (branch civ-full) - the complete CI-V set of the stock IC-705, the transverter and decodes extension 7F

- **Inventory:** docs/CIV.md lists every command / subcommand of the IC-705 CI-V Reference Guide (pp. 3-15) and all 360 `1A 05` items with
  a status. Section 4 has 34 rows supported, 13 read only, 46 FA (NOMAP 14, NOFN 15, DV 7, MEM 4, DUP 2, SCAN 1, SPEECH 1, SCOPE 1, API 1).
  `1A 05` has 21 items supported (19 read / write, 2 read only), 339 FA. Every FA has its reason. Nothing is silently ignored, and refused values get FA (no clamping;
  `14 0A` above 0255 was clamped before).
- **New stock commands** (rtcore/civ.c): `00` / `01` from the controller (set, no reply); transceive `00` / `01` broadcast on a change
  (key `civtrv`, stock default ON; not sent back to the session that made the change); `10` tuning step; `14 09` / `0C` / `19` CW pitch, keying speed,
  backlight; `15 01` / `05` / `13` / `16` squelch, ALC, Id; `16 42` / `43` / `4B` / `5D` and `1B 00` / `01` / `02` FM tones; `16 47` BK-IN;
  `1A 05` 0034 0038 0039 0041 0042 0043 0046 0116 0131 0132 0136 0142 0165 0166 0168 0170 0249 0252 0254 0255 0281; `1A 0B`; `1C 02` XFC;
  `1C 03` the transmit frequency; `23 01`. The address (`civaddr`) and echo back (`civecho` USB, `btecho` Bluetooth) are settings.
  Application settings are reached through api/civhook.h (weak hooks, the pattern of app_state_save): `app_civ_key` reads and sets a managed key
  as a MENU change (stored). RT-core keys go through the new `rt_setting_get` / `rt_setting_put` (the SETTINGS_GET / PUT handlers without a port),
  and the application is told with EV_SETTING.
- **Interfaces:** one engine for USB (usb1, the console fallback), Bluetooth SPP and the WLAN TCP port, with per-session state; a transceive frame goes
  to every open CI-V session. The stock WLAN CI-V (the RS-BA1 UDP protocol, ports 50001..50003) is NOT implemented (docs/CIV.md section 1).
- **TRV extension `7F`** (api/civhook.h, docs/CIV.md 6): `7F 00` identify ("open705" + version + protocol 01 + capabilities 1F; a stock
  radio answers FA = the probe), `7F 01` active TRV band (BCD 00 / 01..04; activate / leave like the BAND sheet; broadcast), `7F 02` the RF
  frequency (6 bytes LE BCD; converted with xvtr_rf_to_if), `7F 03` CI-V frequency IF / RF (key `civxvrf`, MENU > Transverters > CI-V
  frequency: with RF, `00` / `03` / `05` / `25` / `1C 03` use the transverter RF, 6 bytes from 10 GHz), `7F 04 pp ff` one profile field, `7F 05 pp`
  the whole profile. On a TRV band CI-V PTT is capped by the profile limit through txcapx at every key-up; limit 0 = FA. The stale
  "CI-V PTT uses the RT-core's own power" note in app/xvtr.c is corrected.
- **Decodes extension `7F 10..13`** (docs/CIV.md 6.4): decoder status; decode lines after a sequence number (one frame per line + an end
  frame; FA when overwritten); CW skimmer spots; RDS. `7F 14` APRS FA (single-consumer frames). Push of new lines with key `civdgpush`
  (MENU > System > CI-V decode push, off by default, can be switched on). Text is printable ASCII only (other bytes are sent as '?'), and the longest frame is 70 bytes.
- **MENU:** System > CI-V address, CI-V transceive, CI-V USB echo back, CI-V decode push; Bluetooth > CI-V echo back (last row);
  Transverters > CI-V frequency (last row, page 3). Keys in the settings store: civaddr Va, civtrv Vt, civecho Ve, btecho Vb,
  civxvrf Vx, civdgpush Vp. They are also in menu.c net_int / net_keys.
- **Tests** (RED first: commits 575260d and the decodes RED commit): fw-civ 29/29 on the final image (rigctl / rigctl_net skip in svc705-tools; new: stock_reads, stock_sets, fm_tones, stock_meters, transceive,
  addr_echo, trv_cmds, trv_transceive, trv_ptt, dg_cmds); real hamlib `rigctl` 4.5.4 (open705-m4core-hamlib:1) and 4.6.2 over TCP
  (hamlib-new:1) pass with transceive on. fw-digi civ_decodes (18 real FT8 lines pushed and fetched, field by field against =DIGI) and
  civ_spots pass. fw-bt civ_full, menu and hs_menu pass, as do fw-wlan civ_full, fw-settings 17/17, fw-input 17/17 and fw-state 22/22. fw-ui kbd_return and xvtr_kbd pass: the
  Transverters header is now "(1/3)", an intended change.
- **Open:** fw-ui `meter` differs from its golden by 42 pixels. This is one anti-aliasing step of the needle at the same reading, S9+12. The golden was NOT renewed (not an intended change).
  With the same rig the main loop runs 190.9 passes/s on the METER screen against 193.4 for v01, and the ghost needle 0.5 s after the
  strong signal stands at 681 against 654 per mille. The cause is not found yet. fw-console bootmenu needs build/svc.sym (a diag build), which is missing in this
  worktree, and is not related to this change.

## 2026-12-24: FreeDV RADE - feasibility and a radio benchmark (fw 20261224v03, branch freedv-rade; emulator only)

- GitHub issue #6 (a FreeDV maintainer: integrate RADE V1 / V2 instead of the legacy modes). Phase 1 done, docs/FREEDV_RADE.md:
  rade_c 9d7a950 + Opus 1.6.1 built bare-metal for the A9 (tools/rade/arm, Unicorn; not cycle-accurate). Per second of signal at the
  convention's 2 cycles an instruction: **V1 TX 30.5 %, V2 TX ~34 %** (int8 weights); **V2 RX in sync ~154 %, V1 RX in sync 178 %,
  V1 RX searching 664 %**. FARGAN (the vocoder) alone is 305 MMAC/s = 2.2 M instructions a 10 ms frame = 114 %.
- Memory: float weights (rade_c's default) cannot fit the 10 MiB; the int8 copies (Opus's own build) fit TX and, just short, RX. Loss
  (upstream's procedure, `tools/rade/loss.sh`, AWGN clean .. -2 dB): int8 within 3 % of float (V1 0.113 = 0.113, V2 0.081 vs 0.079).
- `fdv bench rade [N] [float]` (main/firmware/fdv/fdvbench.c, module RADEB = rade_c + Opus vocoders vendored in main/rade, no weights,
  real-shaped pseudo-random arrays in the decoder arena, every call on its own 96 KiB stack - Opus needs 60 KB, the SVC stack has 44):
  the cycle counter decides RX on the radio. Test fw-fdv bench_rade (RED first: no `fdv bench`; then the SVC-stack overflow caught by
  the same test's stack pattern). MOD_MAX 8 -> 12 (rtcore/mod.c), fw-mod list knows RADEB.
- Verdict: TX go, RX no-go by the convention and open until the radio's numbers; phase 2 (the RADE mode) not started; the legacy
  700D / 700E / 1600 modes stay (owner: removed only after RADE works). Draft reply to the issue: docs/FREEDV_RADE.md section 10.

## 2026-12-25: FreeDV RADE V2 with the mini-FARGAN of ezDV PR #62 (fw 20261225v41-v43, branch issue6-rade2 on civ-ota; emulator only)

- Phase 1 (freedv-rade) cherry-picked onto civ-ota 163b836: fdv/fdvbench.c in Thumb-2 (IMAGE was 124 bytes over the guard); the fw
  rig now enters Thumb functions in Thumb state (build/fw/fw.thumb from readelf; test_fw_boot.py's symbol loader).
- tmiw's quarter-width FARGAN (ezDV PR #62, GPL-3.0) re-quantised to Opus's int8 format (tools/rade/fargan_q8.py, bit-exact against
  rade_c's own int8 tables): 38.9 MMAC/s instead of 305; 741 K cycles a 10 ms frame = 19.3 % (Opus's FARGAN 113.9 %).
- `fdv bench rade` (RADEB b2, exports v2): + the mini-FARGAN, the complete V2 receiver in sync / searching and transmitter. At 2 cycles
  an instruction: **V2 RX in sync with the mini-FARGAN 57.0 %**, with Opus's FARGAN 151.6 %, searching 13.0 %, **V2 TX 34.9 %**.
- Quality (tools/rade/quality.sh, Docker, all.wav, AWGN / Watterson): the int8 decoder = the float one (loss.py within 0.002); the
  mini-FARGAN costs ~0.4 PESQ-WB on clean features (2.05 vs 2.47), 0.12 through a clean channel (1.80 vs 1.92), ~0.06 at 0 dB AWGN,
  0.01 at MPP +3 dB. docs/FREEDV_RADE.md section 11.2.
- **RADE V2 is a FreeDV submode** (fdv.h FDV_RADE2; FDV screen SUB, `fdv on RADEV2`): module RADE (the FDV engine table), its
  decoder / encoder weights as data entries RADEDEC / RADEENC of the module directory (module API minor 1: `api->blob`; SHA-256
  checked by the module), swapped in the decoder arena between RX and TX. fw-fdv rx_radev2 (sync, SNR 16.8 dB, speech envelope r
  0.990 against the A9 harness, longest pass 22.9 ms) and tx_radev2 (48 000 modem samples bit for bit the harness's) pass.
  The legacy modes stay. The package grows to 6.25 MB (the weights, stored). Open: no EOO at un-keying, no V2 data symbol, a radio
  measurement and an on-air test (docs/FREEDV_RADE.md section 13).
