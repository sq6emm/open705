# ifdsp: working base for our own IF-DSP program (ADSP-21478, IC202)

Set up 2026-12-07. Goal: an own SHARC program that replaces ICOM's IF-DSP program entirely.
Offline only: nothing here has run on a radio. Companion files: `CONTRACT.md` (what firmware-main
expects against what the example programs do), `STATUS.md` (what runs, gaps, next steps, safety
rules).

## Own sources (2026-12-07, later)

| File | What |
|---|---|
| `src/dsp_rx.asm`, `src/gen_rx_tables.py` | the receiver that obeys firmware-main's receive command words (CONTRACT.md 1.5, 4, 5); tables (filter classes, AF / RF laws, cosine) are generated into `out/ifdsp/rx/rx_tables.inc` |
| `src/board.inc`, `src/boot_kernel.asm` | own copies of `ic705_dsp.inc` and `boot_kernel.asm` with the pin, codec-order and SYSCTL corrections of the schematic audit (STATUS.md, CONVERTERS.md 5); `build.sh` uses the kernel for all three programs, dsp_rx includes `board.inc` |
| `src/pin_hook.h`, `tools/pincheck.py` | `--pinlog` option of the patched runner copy (every FLAGS change with cycle and SYSCTL) and the pin-state checks of `check.sh` step 9 |
| `CONVERTERS.md` | what ICOM's program sends to the hidden ADC / DAC / attenuator over the primary SPI, options for us, measurements needed |
| `docs/datasheets/` | TPA0211 (TI SLOS275E, downloaded 2026-12-07) |
| `src/iq_hook.h` | `--iq` option (AM, FM, multi-tone receive IF); `build.sh` compiles a patched COPY of `sharc_run.c` to `out/ifdsp/sharc_run_iq`, the copied original is untouched |
| `tools/rxcheck.py` | the checks: groups modes, demod, gate, levels, filters, smeter, budget (`check.sh` step 8); `--image tools/sharc/examples/build/dsp_radio_ic553.bin` runs them against the old program (they fail there: 12 / 16 / 6 / 25 / 18 / 5 cases) |

Outputs: `out/ifdsp/rx/` (`dsp_rx.ldr`, `dsp_rx_r1.bin`, `dsp_rx_ic553.bin`, `rx_tables.inc`).

## Provenance

Everything under `tools/sharc/`, `scripts/`, `qemu-machine/src/` and `docs/ref/` is an unmodified
copy (exception since 2026-12-07: `docs/ref/sharc.md`, `sharc_core.md`, `ak4951.md` carry dated
corrections from the schematic audit) (same relative paths, modification times kept) from the emulator repository
(a local checkout of the 705-qemu emulator), commit `6c34fb9589fa2fb621f9f52b8de8d28e64be7c29` (2026-12-06), copied
2026-12-07. That repository stays the source of truth; `PROVENANCE.sha256` holds the SHA-256 of
every copied file (`sha256sum -c PROVENANCE.sha256`, run in `ifdsp/`, shows what has been changed here since).
The tree layout is kept so that the tools' relative paths work without edits.

| Here | From (705-qemu) | What |
|---|---|---|
| `tools/sharc/sasm.py`, `sdis.py` | `tools/sharc/` | assembler (48-bit ISA) and disassembler (ISA + VISA) |
| `tools/sharc/mkldr.py`, `r1ldr.py` | `tools/sharc/` | loader-stream builder; parser of the IC553 region-1 format |
| `scripts/fwimg.py` | `scripts/` | `ldr_parse` (stream check used by mkldr.py); the rest of the file is unused here |
| `tools/sharc/examples/` | `tools/sharc/examples/` | `boot_kernel.asm` (own SPI-slave boot kernel), `ic705_dsp.inc` (board set-up + CPU link), `dsp_min.asm`, `dsp_radio.asm`, `gen_tables.py`, `demod_check.py`, `build.sh` (original build script, not used: it wants a stock image) |
| `tools/sharc/sharc_run.c`, `hwc.h` | `tools/sharc/` | standalone instruction-level runner |
| `qemu-machine/src/sharc_core.[ch]`, `sharc_iop.[ch]`, `ak4951.[ch]`, `sharc_scif.h`, `sharc_seeds.h` | `qemu-machine/src/` | SHARC core, IOP/peripheral model, AK4951 codec model: all the runner needs |
| `tools/sharc/sdis_check.py`, `sharc_hw.py`, `hwtest/` (22 programs + `fft_ref.py`), `test_core.py` | `tools/sharc/` | checks: asm/disasm round trip, bare-metal peripheral programs, core instruction tests |
| `docs/ref/` | `docs/CUSTOM_DSP.md`, `docs/research/{sharc,sharc_core,sharc_chip_status,ak4951,dsp_mock}.md` | reference notes (read `CUSTOM_DSP.md` first) |

Own files (written here, 2026-12-07): `docker.sh`, `build.sh`, `check.sh`, `tools/mkic553.py`,
`README.md`, `CONTRACT.md`, `STATUS.md`, `PROVENANCE.sha256`.

### The runner: copied, not mounted

`sharc_run` builds outside the QEMU tree from 10 files (1.2 MiB of source in all): it includes only
`sharc_core.h`, `sharc_iop.h`, `ak4951.h`, `sharc_scif.h`, `sharc_seeds.h` and libc. So the
sources were copied and the build needs no mount of the emulator tree.

Deliberately NOT copied:
- `qemu-machine/src/sharc_aot.inc` (6.5 MiB): ahead-of-time translated hot blocks of ICOM's DSP
  program, i.e. derived from ICOM's image. `sharc_core.c` includes it only if present; the build
  here also passes `-DSHARC_NO_AOT`. Cost: none for our programs (interpreter only).
- any `dsp.image.bin` / IC553 image / region dump of ICOM's. `tools/mkic553.py` builds the test
  images from our stream alone (0xFF elsewhere, region 2 blank).
- `qemu-machine/src/sharc.c` (the QEMU device with the DSP debugger, QOM `/machine/dspdbg`): it
  needs QEMU. The debugger therefore exists only in the emulator; here the runner's own options
  serve (`-t` trace, `--pc`, `--dw`, `--watch`, `--stop-pc`, `--memdump`).
- `tools/tests/sharc_dsp_tools.py`, `sharc_custom_dsp.py`, `sharc_dbg.py`: they need the QEMU
  test harness or QEMU itself. `check.sh` repeats the steps of `sharc_dsp_tools.py`.
- profiling / AOT / fuzz / differential-test tools (`aot_*.sh`, `prof_*.py`, `rc_fuzz.*`,
  `difftest/` (fetches MAME sources from the network), `ghidra/`, `mame_dasm/`, `remote_*.sh`).

## Use (Docker only; nothing is installed on the host)

    ./docker.sh build sh build.sh     # tables, .ldr, region-1 files, test images, sharc_run
    ./docker.sh check sh check.sh     # all checks; summary lines "CHECK <step> PASS|FAIL"

`docker.sh` runs `rza1h-dev:latest` (an image that already exists on this host and that the
705-qemu tree uses for these tools: gcc 13.3, Python 3.12) with `--rm --network none --user
uid:gid --label owner=claude`, name `open705-ifdsp-<task>`, and mounts only
the repository root at `/work`. No image was built.

Outputs:
- `tools/sharc/examples/build/`: `radio_tables.inc`, `dsp_*.ldr`, `dsp_*_r1.bin`, `dsp_*_ic553.bin`
- `out/ifdsp/`: `sharc_run`, copies of `.ldr` and `_r1.bin`, `check.log`

File formats:
- `.ldr`: ADI SPI-slave loader stream as the SHARC receives it, little-endian u32 words: 384
  words boot kernel (256 x 48 bit), blocks `TAG, COUNT, ADDRESS` + payload, `FINAL_INIT` + 384
  words (the program's interrupt vector table).
- `_r1.bin`: the bytes for IC553 from 0x040000, the format of ICOM's region 1: 8 ASCII digits
  (our tag `00010000`; ICOM's is `30601120`), then every stream word bit-reversed, big-endian.
  The main CPU reads from 0x040008, so the tag is never sent to the DSP.
- `_ic553.bin`: 2 MiB input for `sharc_run --image` (region 1 only). It is NOT an image to write
  to a radio: regions 0, 2 and 3 (DV-DSP, DSP data, FPGA bitstream) are blank in it.

Runner examples (inside the container, `R=/work/out/ifdsp/sharc_run`, `B=tools/sharc/examples/build`):

    $R --image $B/dsp_min_ic553.bin --rom-boot --stop-pc 0x8C100 -n 50000000 -q   # real boot path
    $R --image $B/dsp_radio_ic553.bin --cpu --cmds 22000013,500000ff,01000800 \
       --tone 1000:-40 --txdump 5:/tmp/spk.raw -n 122880000 -q                    # USB, 1 kHz tone
    ... --ak --akwin "spk:251:*:14000:23000"                                      # with the codec model

## Results of 2026-12-07 (`out/ifdsp/check.log`)

| Step | Result |
|---|---|
| assemble + package | dsp_min: 1409 words (5636 bytes), 5 blocks; dsp_radio: 2206 words (8824 bytes), 9 blocks; entry 0x8C100; region-1 files read back word for word |
| 1 round trip sasm -> sdis -> sasm | 3182 words, 3178 identical, 4 in forms sasm cannot assemble, 0 mismatches |
| 2 ROM boot through our kernel | 2/2: entry reached, 1409 / 2206 words by DMA, 0 overflows, 0 lost |
| 3 identity replies (CPU-link model) | 8/8 (both programs: `F0333036`, `F0303031`, `F0333030`, `F0333030`) |
| 4 dsp_radio demodulators | 8/8 (USB, LSB, CW, CW-R, pass-through) |
| 5 bare-metal peripheral programs | 344/344 checks in 22 programs |
| 6 core instruction tests | 28/28 |
| 7 primary SPI never a master (own check) | 2/2 |

No failures. One warning appears in step 1: `<string>:1: SyntaxWarning: 'int' object is not
callable` - Python 3.12 compiling a `.check` text fragment that `sasm.py` passes to `eval`; it
does not affect a result. Not covered by any check here: AM and FM demodulation (demod_check.py
has no such case; the QEMU test `sharc_custom_dsp.py` covers them), the S-meter value, AGC
timing, anything with the main firmware of open705 (that pairing needs the emulator).
With the codec model (`--ak`) dsp_radio gives 0.33 V rms on IC251 pin 20 for a -40 dBFS tone at
AF 255; the model's log shows the first I2C write not acknowledged (it acts as the AK4951 "dummy
command") and no `01h = 01`; IC301 is never configured.

## Added 2026-12-08 (night): modules, variants, new checks

| File | What |
|---|---|
| `src/rxfeat.inc`, `src/gen_rxf_tables.py`, `tools/rxfcheck.py` | AGC time constants, NB, NR, notches, FM / AM noise detector, route; `check.sh` step 8b |
| `src/tx.inc`, `src/gen_tx_tables.py`, `tools/txcheck.py` | transmit path (variant dsp_trx, simulation only) and the proof that dsp_rx ignores it; step 12 |
| `src/iqout.inc`, `src/gen_iq_tables.py`, `tools/iqcheck.py` | IQ stream to the main CPU (CONTRACT.md 6); step 11 |
| `src/conv.inc`, `src/pin_hook.h`, `tools/pincheck.py` group `conv` | bit-banged converter set-up, disabled unless CONV_ENABLE (CONVERTERS.md 9); step 9 |
| `src/c/`, `cc/ccbuild.sh`, `tools/ccheck.py` | g21k C control code (`recalc`), variant dsp_rx_c; step 10 |
| `src/iq_hook.h` | runner options `--iq --netin --netdump --tcmd` (stimulus on any net, capture of any net, timed command words) |
| `tools/mkradio.py`, `RADIO_TEST.md` | SD-card file `out/ifdsp/radio/O705RX02.LDR` for firmware-main's `dsp load`, size / CRC-32, test plan |
| `ICOM_FINDINGS.md` | what ICOM's program 3.06 does with each command word, with addresses |
| `docs/datasheets/` | AD9266 rev. B, AN-877 rev. A, AD9704..07 rev. G / D, AD9269, NJG1650HB6, AK4951 (mirrors; provenance in CONVERTERS.md 8.1) |

`out/ifdsp/wk/` holds the work-package copies of that night (scratch; can be deleted).
