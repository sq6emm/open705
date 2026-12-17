# M3 plan: digital modes in the product firmware (night 2026-12-15/16)

Condensed from the planning agent's report. PRODUCT_FW_PLAN §7 M3 is the parent document.

## Facts today

- **main/digi/ library:** ready (all modes, deframer, 32-bit front end, digi_mem, encoders). It builds softfp+NEON (main/digi/tools/arm_build.sh); arena at most 1.27 MiB, 2 MiB planned.
- **main/firmware/:**
  - start.S turns MMU and D-cache off and has no FPU enable.
  - The Makefile is all -mfloat-abi=soft.
  - The boundary check allows only api+ui headers in app/.
  - The arena 0x20700000-0x208FFFFF is a comment in link.ld only.
  - The 1 kHz IRQ (irq_entry saves r0-r3, r12, lr) means NO VFP code may be reachable from tick.c/tx.c.
- **No IQ to the CPU:**
  - rx.c rx_allowed() passes only 7E 09; 7E 00/01 are refused.
  - No SSIF/DMA driver in fw. main/probes/audio_common/aud.c (in through main/drivers/dsp_aud_inc.c) supports SSIF5 AUD_SRC_FMT, DMA ch 12, SSIPMD_CIM 0x4101, 24-bit DWL.
  - IF-DSP iqout.inc has IQ_CAP=1 in every variant including 25I. Mode 2 costs the DSP 11.4 % (peak 14.9 %).
  - The CPU side has never run on the radio.
- **No UTC in fw:**
  - TIME_SET goes to h_notimpl. lay.c B_UTC calls m_gps_rtc_read, which returns -1.
  - In diag: RTC RX8130 on RIIC1 at 0x32 (1 s resolution, may hold local time; cfg_tz). GPS on SCIF2.
- **Emulator:** the fw rig sits on the diag rig (SSIF 0/3/5 + DMAC models in m_audio_rig.py). The DSP model answers 7E words. CYC_PER_INSN=8.

## Blockers, in the order to remove them

1. **FPU:** CPACR, FPEXC.EN, FPSCR FZ+DN in start.S before fw_entry. Keep fw objects soft with the nofp libgcc. Add a build check that tick.o and tx.o contain no VFP instructions.
2. **MMU and D-cache:**
   - A flat 4096 x 1 MiB section table: strongly ordered 0xC12 everywhere, write-back 0x85C06 only for IMAGE 0x201/0x202 and the arena 0x207/0x208.
   - BSS, RING (DMA), LCD and 0x200 stay uncached.
   - The table goes in BSS, 16 KiB aligned. Copy the sequence from main/bootloader/start/stage.c:83-95.
   - Enable it ONLY after confirm(). L2 stays off. MMU=0 build fallback.
3. **IQ over SSIF5:** the highest risk. Open points:
   - justification (DIGI_DFR_F_RJ24) and the Q sign (DIGI_FE_F_CONJ);
   - the SSIF5 clock from the SSIF0 pins;
   - DSP slack.
   
   Add the console `iq stat` (words/s, lock, lost, level) on the radio BEFORE any decoder.
4. **UTC:** seed from the RTC (seconds edge, offset setting), then a decode-dt servo (median of 3 or more decodes, TIME_SET with source "decodes"). GPS later.
5. **CPU budget:** the DIGI screen has no 3D scope; adaptive step budget (at least 5 ms per pass).

## Work packages (exclusive file ownership)

**WP0, lead, merged first:**
- Files: main/firmware/api/o705api.h, api.h, api.c, docs/API.md, main/firmware/Makefile, main/firmware/main.c, rtcore/rtcore.c, rtcore/console.c, test_all.sh, plus stubs.
- **IQ ring:** O705_RING_IQ=2 at O705_IQ_AREA 0x20600000 (uncached). `struct o705_iqring {magic, set_words=4800, n_sets=16, fmt, head_set, tail_set, lost_sets, epoch, words_total, t_ms[16]}` followed by the data.
- **STREAM_OPEN** `{kind=IQ, ring=2, format=2, rate=12000}`: ENOTIMPL without the FE4F cap bit 2, ESTATE when RX is not running.
- **UTC:** `api_utc_get(struct o705_utc{unix_s, ms, source 0 none / 1 RTC / 2 manual / 3 decodes / 4 GPS, quality})`; TIME_SET implemented.
- **main/firmware/dg/dg.h:** dg_start(mode, sub), dg_stop, dg_poll, dg_lines(out, max, since_seq) with `struct dg_line{utc_s, snr, dt_cs, audio_hz, rf_hz, mode, text[40], seq}`, dg_status, dg_wf_take(row[256]), dg_console, dg_fault, dg_band_dial.
- **Makefile:** main/digi/src/** with -mfpu=neon-vfpv3 -mfloat-abi=softfp -O2 -fbuiltin -fno-math-errno -ffp-contract=off; main/firmware/dg the same. Boundary: app/ may include dg.h; dg/ only api+digi. build_fw.sh hashes main/digi/.

**WP1, agent A, platform then UI:**
- **Platform:** start.S, link.ld, rtcore/mmu.c, plat.c (us_now), fault.c (dg_fault), build_fw.sh, main/firmware/Makefile.
  - The libdigi .bss goes into the arena.
  - Fail the build when IMAGE or BSS is over 90 %.
  - Test test_fw_platform.py: SCTLR M/C/I after confirm, FPU on, NEON FFT self-test (`digi selftest`), all fw suites green with MMU=1.
- **UI:** app/ui.h, lay.c, view.c, menu.c, app/dgview.c, DIGI.LAY, test_fw_ui and its goldens.
  - SC_DIGI: header (UTC+source, mode, frequency), decode list W_DECO, waterfall strip.
  - Keys MODE, BAND (FT8 dials), CLR, TIME.
  - FT8 is the default; starting it sets USB.

**WP2, agent B, IQ and time:**
- Files: rtcore/iq.c, rtcore/rx.c (only B), rtcore/utc.c, emu/fw/iqrig.py, test_fw_iq.py.
- **Guard:** add 7E 00, 7E 01 (mm 0..3/FF, xx 0..2) and 7E 03. NEVER 7E 02 from the RX side.
- **Stream:** SSIF5 DMA ping-pong into the ring. Re-send 7E 01 after rx_restart and bump the epoch.
- **UTC:** RTC through main/drivers/i2c bus 1 (read only), TIME_SET, a 1 Hz update.
- **Accept:** iq stat shows lock and 0 lost over 2 virtual minutes; fw-tx green with the stream running.

**WP3, agent C, decoder glue:**
- Files: main/firmware/dg/dg.c, dg_time.c, dg_console.c, emu/fw/digigen.py, emu/fw/fixtures/, test_fw_digi.py.
- **Chain:** ring → digi_dfr_feed → digi_fe_run32 (DIGI_IN_IQ32_12K) → digi_pdec feed/step(budget) → digi_queue → line ring.
- **Fixtures:** made from out/digi/cap/* or main/digi/test/gen_capture.c, committed under emu/fw/fixtures.
- **Accept:** FT8 decodes equal to host test_ft8 (SNR within 1 dB, dt within 0.1 s); servo corrects 1.5 s; fault → reinit; 10 virtual minutes with no skipped periods.

## Sequence

1. **Radio upload 1:** MMU/FPU + `iq stat`, no decoder.
2. **Radio upload 2:** FT8 screen.
3. **Stretch:** FT4/WSPR/Q65/JT4/PI4/CW.
4. **FT8 TX** (7E 02 01 source, SSIF0 TX DMA): only after RX is accepted, dummy load only.

## Radio measurements

- IQ cap bits, words/s, lost per 10 min, justification, Q sign (HP 8642 at dial +1000 Hz must show at +1000), DC, DSP slack.
- PMU: cycles and instructions with MMU on and off; app_poll_us_max; FT8 decode wall time.
- Off-air 7.074 for 30 min against WSJT-X / PSKReporter: 70 % or more of the decodes, 0 false.
