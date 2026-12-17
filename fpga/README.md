# Open FPGA design for IC521 (Cyclone 10 LP 10CL025ZU256I8G) of the IC-705

An open receive/transmit signal path for the IC-705's FPGA: ADC capture, three digital
down-converters (receiver, band scope with a run-time decimation, wide FM with its own
discriminator), the TX up-converter, the FP-link tuning receiver, the serial clocks (MCLK from a
PLL) and the links to the IF-DSP in the format Icom's DSP program reads, and the SPI routing the
CPU selects for the DSP boots. Interface contract and
every assumption: `SPEC.md` (tags [C] confirmed / [G] guessed; since
the schematic audit of 2026-12-07 also [L] read from the board layout, [R] recalled data-sheet
fact and [D] read in a saved manufacturer's document, and corrected board statements cite the service-manual crop they were checked on).

## State in open705

- **Origin:** copied on **2026-12-07** from the project owner's earlier work,
  a local FPGA work tree (sources of 2026-11-22, not published); `SPEC.md` is
  `docs/research/fpga_design_spec.md` of the 705-qemu emulator tree, unchanged. Paths such as
  `docs/research/*.md`, `re/notes/*`, `tools/diag/*` inside SPEC.md and the test comments refer to
  that 705-qemu tree, not to open705.
- **Nothing of this design has ever been loaded into a radio**: not into the FPGA's RAM, not into
  the flash. It has only been simulated and fitted. Many ball assignments are guesses (STATUS.md).
- Changed for open705 (RTL, test benches, models and .sdc of the full design are byte-identical to
  the source; its .qsf got the configuration-scheme lines on 2026-12-07, see below):
  `sim/rsim.sh` and `quartus/build.sh` now run local Docker containers (`--network none`, no ssh,
  no rsync); `sim/simlib.py` and `sim/run_all.sh` take the output directory from `IC705_SIM_OUT`.
  Generated files go to `out/fpga/` of the project (`sim/`, `qbuild/`, `reports/`), never into
  `fpga/`.
- Re-verified here on 2026-12-07: 70/70 checks + table check PASS; Quartus fit 16 057 LE, timing
  met, .rbf 338 521 bytes, byte-identical to the 2026-11-22 build. **After the schematic audit of
  the same day** (`SCHEMATIC_AUDIT.md`) the full design's `quartus/ic705_fpga.qsf` states
  `CYCLONEIII_CONFIGURATION_SCHEME "PASSIVE SERIAL"` and reserves DATA0 / DATA1 / FLASH_nCE as
  inputs: before, the fit made DCLK (ball H1 = RBT_CK) an output driving ground after
  configuration. No RTL or pin assignment changed; the fit is now 16 062 LE, timing met, .rbf
  336 672 bytes (CRC-32 cc7b5535), and `quartus/build.sh` ends with a configuration-pin check
  (`check_pins.py --full`). Details, the confirmed/guessed list and the next milestones: `STATUS.md`.
- **M2 (2026-12-07): a second top level, the "listen-only pin-discovery" bitstream**
  (`rtl_m2/ic705_disc_top.v`, own sources in `rtl_m2/`, own project `quartus/ic705_disc.*`,
  `quartus/build_disc.sh`, test `sim/test_disc.py`). It drives no ball except FRM during a read
  frame and exists to find the hidden balls on the real radio. Everything about it:
  `M2_DISCOVERY.md`. The full design's logic is unchanged by it. Revised after the audit: **27**
  hidden balls are observed (N1, bank 2, was missing; channel 60), and the four DC-DC sync balls
  and NASBS are plain inputs without the FPGA's weak pull-up, because the board has 100k
  pull-downs on them (service manual p.80, p.81, p.83, p.86; crops in M2_DISCOVERY 2.3).
- Corrections of board facts from the audit (details and crops in `SPEC.md` 0, 1, 3): the crossed
  IO ball of bank 1 is B1, not F1; bank 6 has 10 unconnected balls; B7 is printed
  DIFFIO_T9p/DATA4; DSPCS is CPU P3_1; DCCLK2_N feeds IC501 + IC502, DCCLK2_P feeds IC41 + IC201,
  DCCLK1_P feeds IC2 + IC3, DCCLK1_N feeds IC1; SCEN has the pull-up R826 at the CPU; FRM has six
  load pins on five parts and the FPGA is its only driver only while DRESD / DRESDD are held low
  and CPU P2_9 is an input; AMS also drives the gate of Q1054; the block diagram shows one bus ADC
  -> FPGA, one bus FPGA -> ADC and two single lines FPGA -> ADC; the board layout of the FPGA area
  is on p.61 / 63 / 65 (IC401, IC471, R491..R493, R478 / R479, R521..R525), not on pp.8-10.
- The DAC bit order is recorded as two hypotheses (SPEC 3): the .qsf's guess and the order read
  from the layout p.61. The .qsf was not changed on the layout reading.
- The "Synthesis" table below is the **first** version (9 801 LE, no PLL); the current numbers are
  in SPEC.md section 9 and STATUS.md.

**Status: simulation and synthesis only. Nothing here may be written to a real radio.** Many ball
assignments are our assumptions; the DSP-link formats, MCLK and the boot routing follow Icom's
code since the 2026-11-22 revision (review finding #4, spec section 4), with the remaining guesses
listed in spec section 8.

## Layout

| Path | What |
|---|---|
| `rtl/ic705_params.vh` | every rate, width and constant (the one header) |
| `rtl/ic705_fpga_top.v` | pad-level top: SM net names, tri-states, power-on reset |
| `rtl/ic705_core.v` | the design without pads (simulation / co-simulation entry point) |
| `rtl/adc_capture.v` | AD9266 interleaved DDR capture on DCO + gray-code FIFO into clk_sys |
| `rtl/nco.v` | 32-bit phase, 1024-entry quarter-wave ROM + first-order Taylor correction, 18-bit sin/cos |
| `rtl/cic_dec.v`, `rtl/fir_dec.v`, `rtl/ddc.v` | CIC5 decimator (rounded output), time-shared compensating FIR, DDC |
| `rtl/cic_var.v`, `rtl/scope_ddc.v`, `rtl/scope_link.v` | scope: CIC5 /21 + serial CIC10 /D (D from opcode 0x31), shift ROM `sc_shift.hex`; burst/stream sender with trigger/filler pairs |
| `rtl/fm_disc.v`, `rtl/wfm_rx.v` | WFM: serial CORDIC discriminator, 15 kHz audio FIR /8 (`coef_wa.hex`), level |
| `rtl/mclk_gen.v` | MCLK = clk_sys x 4/21 = 12.288 MHz (ALTPLL under `IC705_SYNTH`, a fractional divider in simulation) |
| `rtl/fir_int.v`, `rtl/cic_int.v`, `rtl/duc.v` | polyphase FIR x8, CIC5 x168, NCO mixer -> 12-bit DAC |
| `rtl/fplink_rx.v`, `rtl/hz2inc.v` | sub-CPU USART1 sync receiver; Hz -> phase increment (bit-serial) |
| `rtl/cmd_snoop.v` | listens to the CPU's RSPI3 words (0x00 TX, 0x02 FPGA control, 0x12 scope offset, 0x13 dial, 0x22 mode, 0x30/0x31 scope) |
| `rtl/dcsync.v`, `sim/tb_dcsync.sv`, `sim/test_dcsync.py` | DC-DC sync outputs (static low after reset; run-time divider limited to each converter's range) and their test |
| `DATASHEET_CHECK.md`, `docs/datasheets/` | the data-sheet check of 2026-12-07 and the documents it read |
| `rtl/timing.v`, `rtl/dsp_links.v` | FRM/BCLK; the I2S frame of DFR_RXIF/SCIF/WFM out (status nibbles, scope pairs, WFM audio) and DFX_TXIF in |
| `rtl/boot_ctrl.v` | SPI router selected by the CPU's control word: CPU-driven IF-DSP boot (flash SO -> SHARC SPI slave), SHARC master <-> flash, DV-DSP <-> flash, AD9266 SPI bridge |
| `rtl/*.hex` | ROMs, generated by `model/gen_tables.py` |
| `model/ic705model.py` | bit-accurate numpy reference of every arithmetic block |
| `model/gen_tables.py` | NCO table + FIR design (least squares with inverse-CIC passband), `--check` |
| `sim/` | Verilator test benches (`tb_*.sv`), Python tests (`test_*.py`), `run_all.sh`, `rsim.sh` |
| `quartus/` | `.qpf/.qsf/.sdc`, `build.sh` (output in `out/fpga/`; ends with `check_pins.py --full`: passive serial, DCLK / DATA0 not driven) |
| `rtl_m2/`, `model/m2_*.py`, `model/gen_m2.py`, `quartus/ic705_disc.*`, `quartus/build_disc.sh`, `quartus/check_pins.py`, `sim/tb_disc.sv`, `sim/test_disc.py` | M2 discovery bitstream (`M2_DISCOVERY.md`) |
| `cosim/` | co-simulation interface design (below) |

## Signal path (all in clk_sys = 64.512 MHz, one ADC sample per clock)

```
AD9266 --8 DDR pins + DCO--> adc_capture --FIFO--> x[n] 16 bit
   x[n] --+-- DDC rx : NCO(FP word) -> CIC5 /168 -> FIR 256 /8 -> 48 kS/s IQ 24 -> DFR_RXIF L = Q | status, R = I
          +-- scope  : NCO(FP + op 0x12) -> CIC5 /21 -> CIC10 /D -> 3.072 MHz / D IQ 24
          |            -> FIFO 2048 -> pairs (x = Q, y = I) + trigger/filler -> DFR_SCIF L/R + DFR_WFM R
          +-- WFM    : NCO(FP word) -> CIC5 /42 -> FIR 128 /4 -> 384 kS/s -> CORDIC dphase
                       -> FIR 256 /8 -> 48 kS/s audio 24 | level 8 -> DFR_WFM L
DFX_TXIF (I2S 48 kS/s, L = Q, R = I, 24 bit, x4) -> FIR 256 x8 -> CIC5 x168 -> I cos - Q sin -> AD9706
FP_CLK/FP_TXD/FP_STB -> 32-bit word -> Hz -> phase increment (all NCOs; TX uses the same word)
RSPI3 snoop: 02 00 00 xx -> SPI routing mode (boot_ctrl), 0x30/0x31 -> scope hidden/restart/D
```

Clocks: FRM = fs/1344 = 48 kHz, BCLK = fs/21 = 3.072 MHz (2 x 32-bit slots per frame on every
link), MCLK = fs x 4/21 = 12.288 MHz = 256 FRM from one PLL (the AK4951 codecs run in EXT slave
mode with MCKI = 256 fs; the SHARC's PMCTL gives CCLK = 20 x MCLK = 245.76 MHz; spec 4.1),
The DC-DC sync outputs DCCLK1_P/N and DCCLK2_P/N are static low after reset (`rtl/dcsync.v`); a
command word 0xA7 can switch each to a clock inside its converters' range (about 1 MHz on DCCLK1,
about 3 MHz on DCCLK2; SPEC 4.1, DATASHEET_CHECK 7).

## Tests (Verilator 5.020 in Docker)

`fpga/sim/rsim.sh sim/run_all.sh` runs everything in a local container of the
`q705fpga-dev:1` image (Ubuntu 24.04: Verilator, Icarus, numpy, scipy) with the project mounted at
`/work`; `OPEN705_TAG` picks the container name, output goes to `out/fpga/sim/`. Results 2026-11-22: **70/70 checks PASS** plus
the table/parameter check.

The checks of `test_top.py` and `test_chains.py` are written against the evidence (Icom's CPU
and DSP code, the AK4951 and ADSP-214xx manuals), not against this design's own earlier
choices. Run against the pre-fix RTL (`bf603a1`, through a port-only adapter), 15 of the 20
top-level checks fail: MCLK 32.256 MHz = 672 x FRM; the FPGA drives the flash bus the CPU is
clocking (1878 clk of contention) and the SHARC receives the FPGA's own stream from 0x040000
instead of the CPU's read from 0x040008; the SHARC's region-2 read never reaches the flash;
DFR_RXIF tone at -1000 Hz (L = I); no status nibbles; no WFM audio or level; no scope trigger;
DFX_TXIF read as L = I (the carrier on the wrong sideband, 7.0678 MHz) and 12 dB low.
`test_chains.py` does not build against it (no scope/WFM chain) and `test_duc.py` fails the
bit-exact and level checks.

| Test | Checks |
|---|---|
| `test_units.py` | NCO bit-exact at 4 frequencies, SFDR 122-129 dBc (Kaiser-30 window, 16k points); the 14 FP-link frames captured from the emulator (`RZA1H_DEBUG=fplink`, stock sub firmware) decoded and converted to the exact model increment; a 24-bit frame rejected; hz2inc error <= 0.98 LSB (0.015 Hz) |
| `test_ddc.py` | RX and WFM DDC bit-exact vs the model (399 / 599 outputs); wanted-tone level within 0.12 dB of the CIC gain; FIR-alias rejection 97.5 / 102.6 dB (rx / wfm); image rejection 116.6 / 105.3 dB; stopband tone 116.6 / 106.1 dB down; other spurs >= 96.6 dB down; passband flatness (model) 0.008 / 0.001 dB |
| `test_chains.py` | scope chain bit-exact vs the model at D = 30, 1, 307 (spans 50 / 1000 / 5 kHz); the tone lands where the DSP's fs = 3.072 MHz / D puts it; level within 0.01 dB of CIC5/21 x D^10 / 2^round(10 log2 D) (the residual the DSP removes: +0.41 / 0 / -2.28 dB). WFM chain (CORDIC discriminator + audio FIR) bit-exact; 1 kHz at 75 kHz deviation gives 0.500 FS, H2/H3 -93 / -104 dB; a carrier 20 kHz off gives DC 0.1334 FS (expect 0.1333); level byte 196 |
| `test_duc.py` | DAC stream bit-exact vs the model (161 k words, latency 57 clk) with the x4 input scaling; carrier level within 0.2 dB; opposite sideband 114 dB down; FIR images 98 dB, CIC images 99 dB down; SFDR 70.5 dBc (12-bit DAC quantisation) |
| `test_top.py` | whole core through its pins with the board around it: FP-link frame `00 6b f0 d0` -> increment; MCLK = 255.9 x FRM = 12.2880 MHz, BCLK = 64 x FRM; boot (1,0): the CPU reads 0x040008, the FPGA never drives the flash (0 clk) and the SHARC slave receives those bytes; (2,1): the SHARC master reads 0x080010 through the FPGA; DFR_RXIF +1000 Hz with I = R / Q = L at -12.29 dBFS (expect -12.27), image 114 dB; status nibble cycle and its word = the WFM level; DFR_WFM L DC 0.00667 FS for a +1 kHz carrier, level 201; scope: triggers every period, 512 contiguous samples then filler (shortened period, same ratio), no data aliasing a control pair, tone at -2400 Hz at fs = 102.4 kHz, level -17.97 dBFS (expect -17.89); DFX_TXIF decode L = Q / R = I, DAC carrier at +6 kHz, |z| 0.249 -> -9.14 dBFS (expect -8.66, not bin-centred) |

Spectral specs that need long runs (passband sweeps) are measured on the model, which the RTL
matches bit for bit on the same inputs.

## Synthesis (Quartus Prime Lite 25.1std, `quartus/build.sh`)

Device 10CL025ZU256I8G (1.0 V core, speed grade 8), 0 errors:

| Resource | Used |
|---|---|
| Logic elements | 9 801 / 24 624 (40 %) |
| Registers | 8 333 |
| Embedded multipliers (9-bit elements) | 64 / 132 (48 %) = 32 18x18 |
| M9K | 18 / 66 (120 704 bits) |
| PLLs | 0 / 4 |
| Pins | 61 / 151 |
| Compressed .rbf | 300 132 bytes (stock region 3 bitstream: 348 812; budget 512 KiB - 8) |

Timing, all corners met (multicorner worst setup slack 4.00 ns, hold 0.23 ns): clk64 Fmax
**86.97 MHz** (slow 1.0 V 100 C) / 95.09 MHz (slow -40 C) against the 64.512 MHz requirement;
the ADC capture (centre-aligned DDR constraints, AD9266 DCO delay assumed) has 5.4 ns setup slack.

## Co-simulation hook (design only)

Goal: let `qemu-machine/src/fake_fpga.c` run this HDL instead of its behavioural model.
Verilate `ic705_core` into a C++ library with a C ABI (`cosim/ic705_cosim.h`):

```c
typedef struct ic705_cosim ic705_cosim;
ic705_cosim *ic705_cosim_new(const char *hexdir);          /* loads the ROM .hex files */
void ic705_cosim_free(ic705_cosim *);
/* Advance n clk_sys cycles. adc[] = n ADC samples (16-bit two's complement, already
 * de-interleaved: the library drives adc_dco/adc_d itself); dac[] receives n DAC words. */
void ic705_cosim_run(ic705_cosim *, const int16_t *adc, uint16_t *dac, size_t n);
/* Pin-level events from the CPUs, applied at the next cycle boundary. */
void ic705_cosim_fplink_word(ic705_cosim *, uint32_t word);    /* bit-bangs FP_CLK/TXD/STB */
void ic705_cosim_dsp_word(ic705_cosim *, uint32_t word);       /* bit-bangs DSPCS/DSPCK/DSPR */
/* Link words per frame since the last call (the library's I2S decoders): RXIF L/R, SCIF L/R,
 * WFM L/R, exactly what the SHARC model's SPORT4 A / 3 A / 4 B receive. */
size_t ic705_cosim_frames(ic705_cosim *, uint32_t (*w)[6], size_t max);
void ic705_cosim_txif(ic705_cosim *, const uint32_t (*w)[2], size_t n);  /* DFX_TXIF L, R */
```

Integration plan for `fake_fpga.c`: the RF scene (`rfscene.c`) renders the antenna signal at
64.512 MS/s real (the ADC's view, after the HF front end) in blocks of 1344 samples (one FRM
frame); each block goes through `ic705_cosim_run`, and the frame words replace what `sharc.c`
synthesises for SPORT4 A/3 A/4 B (`sh_if_fill`, `sh_scope_fill`, `sh_wfm_fill`) when Icom's DSP
runs, or the IQ that `rxdsp.c` synthesises for the mock; `fplink_stb()` in `rz_a1h.c` calls
`ic705_cosim_fplink_word`, and the RSPI3 device (`rspi2.c`) mirrors each command word to
`ic705_cosim_dsp_word`. Cost: Verilator runs this core at roughly 1-3 M cycles/s per thread,
i.e. 20-60x slower than real time, so the hook is for offline verification runs (icount mode),
not the live view. A lighter option is to link only `model/ic705model.py`'s C equivalent; the
bit-exact tests make the two interchangeable.

## Rebuild

```
fpga/sim/rsim.sh "python3 model/gen_tables.py"   # ROMs (scipy, in the container); --check verifies
fpga/sim/rsim.sh sim/run_all.sh                  # all tests, output in out/fpga/sim/
fpga/quartus/build.sh                            # Quartus fit + timing in out/fpga/qbuild/, summaries + configuration-pin check in out/fpga/reports/
fpga/quartus/build_disc.sh                       # M2 discovery top: fit, pin-direction check (27 hidden balls plain inputs), .rbf in out/fpga/qbuild_disc/
fpga/sim/rsim.sh "python3 model/gen_m2.py"       # regenerate the M2 top and .qsf after editing model/m2_map.py (--check, --table, --stock)
```
