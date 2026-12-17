# IC-705: free FPGA and DSP tools — status as of 2026-11-19

Research only (no touching the hardware, no purchases, no toolchain downloads).
Licensing facts checked online on 2026-11-19. Confidence tags:
**[SM]** = read directly from the schematic in the IC-705 service manual (PDF pages 81, 83, 84, 85; local copy, not published),
**[FW]** = from the DSP/FPGA flash image `dsp.image.bin` of the decoded stock firmware 705E140 and from `DSP705_RE.md` (local RE notes, not published),
**[WEB]** = internet source (URL alongside), **[H]** = hypothesis / indirect inference, **[?]** = not confirmed.

## 0. Short answer

- **FPGA (Intel/Altera Cyclone 10 LP 10CL025): YES, fully free.** Quartus Prime Lite (no licence)
  supports this family; the device has no bitstream encryption. There is no open toolchain (place&route/bitstream)
  for this family.
- **TI TMS320C5517 DSP: YES, free**, but only with the older CCS 12.x (CCS 20 dropped C55x). The C5500 compiler
  is free, with no further development.
- **ADI ADSP-21478 DSP (SHARC): there is NO permanently free toolchain.** CrossCore Embedded Studio = paid
  licence, free only as a 90-day evaluation. No open SHARC compiler/assembler.
- **The tools are not the bottleneck.** What blocks us is the lack of ICOM's sources (the bitstream and the SHARC program are black boxes)
  and the lack of a broken-out JTAG. Only writing a NEW design is realistic, not editing the existing one.

## 1. Which devices and how they are loaded

| Device | Reference | Exact type | Confidence |
|---|---|---|---|
| FPGA | IC521 | **10CL025ZU256I8G** — Cyclone 10 LP, ~25k LE, UBGA-256, "Z" variant with a 1.0 V core (net `FPGA1R0V`), industrial, speed grade 8 | [SM] |
| IF-DSP | IC202 | **ADSP-21478BBCZ** (SHARC, floating point, BGA) | [SM] |
| DV-DSP | IC602 | **TMS320C5517AZCHA20** (C55x, fixed point, 200 MHz) | [SM] |
| DSP/FPGA flash | IC553 | **IS25LP016D** — 16 Mbit SPI NOR, one shared by the FPGA and both DSPs | [SM] |
| Main CPU | — | R7S721001VCBG (RZ/A1H), own flash IS25LP128F | [SM] |

The project notes were confirmed as to the device types; the schematic adds the exact variants/packages.

### Contents of the IC553 flash (= `dsp.image.bin`, 2 MB) [FW]

| Region | Range | Contents |
|---|---|---|
| 0 | 0x000000–0x03FFFF | C5517: TI boot table `09AA` (2nd-stage loader + DV application "1.41") — plain C55x code |
| 1 | 0x040000–0x07FFFF | SHARC program "3.06" — unrecognised format (packed/encoded) |
| 2 | 0x080000–0x17FFFF | DSP data "3.00" — packed |
| 3 | 0x180000–0x1FFFFF | FPGA bitstream "3.00", 348 820 bytes used |

The flash is programmed by the main CPU from the update `.dat` file (SD updater, RBT/RSPI4 bus) [FW].

### FPGA configuration — NEW findings from the schematic

- **Passive Serial mode, not Active Serial.** The FPGA's `ASDO` and `nCSO` pins are unconnected (crosses), so the FPGA
  cannot read the flash by itself. `MSEL0 = MSEL1 = GND`; `MSEL2` goes to a net I did not trace [?]
  (000 or 100 — both variants are PS). [SM p. 83]
- **The configuration lines go to the main CPU** [SM p. 83 and 85]:
  `nCONFIG` = `RBT_CFG` → P2_2, `nSTATUS` = `RBT_ST` → P2_3, `CONF_DONE` = `RBT_BT` → P2_7 (plus LED DS521
  via Q521), `DCLK` = `RBT_CK` → P4_0, `DATA0` = `RBT_DI` → P4_3, `RBT_CS` → P4_1, `RBT_DO` → P4_2.
  `RBT_CFG` has a 100 k resistor to ground (R582).
- IC553 flash: `SCK` = `RBT_CK`, `SI` = `RBT_DO`; `SO` and `CE#` are drawn in the PDF without a legible net —
  the names imply `RBT_DI` / `RBT_CS` [H].
- The bitstream in region 3 is stored with **the bit order within each byte reversed** (0x56 instead of the sync
  0x6A) and preceded by 32 bytes of 0xFF [FW]. This fits the trick "SPI flash output (MSB first) fed directly
  to `DATA0`, shared clock" [H]. A size of 348 820 B against about 718 kB for an uncompressed 10CL025 image
  (figure from memory, to be verified in the handbook [?]) means a **compressed bitstream** [H].
- **Conclusion [H, strong evidence from the schematic]:** the FPGA is configured by the **main CPU** (it releases `nCONFIG`, issues
  a READ command from 0x180008 to the flash and clocks it; the data flows from the flash straight into the FPGA). Only the configured FPGA
  has the nets `RBT_CS/CK/DO/DI`, `RBT_*_IF` (SHARC) and `RBT_*_DV` (C5517) on its ordinary I/O pins, i.e. it
  **mediates the boot of both DSPs from the same flash**.
- **Discrepancy with the earlier notes — to be resolved:** `OPTION_C_PROBE_PLAN.md` and
  `FROM_SCRATCH_FEASIBILITY.md` (local RE notes, not published) assume [G] that "the DSP/FPGA boot by themselves, the CPU does not load them", and
  `DSP705_RE.md` states [C] that the only caller of `FUN_2006a218` (RSPI4) is the updater. The schematic
  contradicts this for the FPGA: without a master on `nCONFIG`/`DCLK` the FPGA will not configure. We need to find in the stock firmware
  (bootstrap/loader/main) the code that drives P2_2/P2_3/P2_7 and P4_0..P4_3 — this is **important for open705**:
  our own main-CPU firmware probably has to perform this sequence itself, otherwise the FPGA and both DSPs will not come up.
  I have not verified this in the code.

### DSP boot

- **C5517:** the ROM bootloader reads the `09AA` table from 0x000000, then the 2nd-stage loader loads the application [FW].
  Its SPI (`RBT_*_DV`) passes through the FPGA [SM p. 83/84].
- **SHARC:** `BOOT_CFG0` and `BOOT_CFG1` pulled down to ground with 47 k (R213, R205) [SM p. 81]; `BOOT_CFG2` not
  traced [?]. Per the ADSP-2147x documentation, `BOOT_CFG = 000` is **SPI slave** boot [H] — i.e. something (the FPGA,
  or the C5517 through the FPGA) feeds it the program over `RBT_*_IF`. Exactly who — unresolved [?].

### JTAG / access points [SM]

- **FPGA:** JTAG is NOT brought out to a connector. `TCK` pulled down to ground with 1 k (R554), `TDI`/`TMS` pulled up with
  100 k (R555/R556), all through 74LVC2G17 buffers (IC551, IC552); `TDO` ends at a buffer output.
  The access point is the pins of these buffers (SOT-363), not the BGA balls. I did not check for physical pads on the PCB [?].
- **SHARC:** the nets `DSTCK/DSTDI/DSTDO/DSTMS/DSTRST/EMU` exist, `DSTRST` pulled down to ground with 4.7 k (R211);
  on the schematic they do not end at any connector [?] (possibly unpopulated pads).
- **C5517:** nets `DV_TCK/TDI/TDO/TMS/TRST/EMU0/EMU1`, `TRST` 4.7 k to ground, `EMU0/1` 4.7 k to 3.3 V
  (typical arrangement for a TI header); I did not find where they end [?].
- **Simplest access without JTAG:** the IC553 flash itself (SOIC, programmable through the SD updater or with a clip) —
  a new bitstream/DSP code can simply be placed in the flash regions.

## 2. Toolchains for each device

### 2a. FPGA — Cyclone 10 LP 10CL025

| Tool | Free? | Supports 10CL025? | Source |
|---|---|---|---|
| **Quartus Prime Lite 25.1** (Windows/Linux) | Yes, no licence | **Yes** — the download page has the device file `cyclone10lp-25.1std…qdz`; Lite lists Cyclone 10 LP among its families | https://www.altera.com/downloads/fpga-development-tools/quartus-prime-lite-current , https://docs.altera.com/v/u/U5vVurN97DhllluQpTNR2w , https://www.intel.com/content/www/us/en/docs/programmable/683593 |
| Quartus Prime Standard / Pro | Paid (Pro does not support C10 LP) | Standard: yes | as above |
| **Yosys** (`synth_intel -family cyclone10lp`) | Open source | **Synthesis** only (experimental); place&route and bitstream still in Quartus | https://yosyshq.readthedocs.io/projects/yosys/en/stable/cmd/index_techlibs_intel.html |
| nextpnr + Mistral | Open source | **No** — Mistral covers Cyclone V | https://github.com/YosysHQ/nextpnr , https://github.com/Ravenslofty/mistral |
| IceStorm / Trellis / Apicula / openXC7 / F4PGA | Open source | No (these are Lattice / Gowin / Xilinx) | — |
| **openFPGALoader** (Apache-2.0) | Open source | Yes per the compatibility list (10CL025: SRAM and SPI flash); also has a USB-Blaster passive serial mode | https://github.com/trabucayre/openFPGALoader , https://trabucayre.github.io/openFPGALoader/compatibility/fpga.html |
| Quartus Programmer + USB-Blaster (clones cost a few dollars) | Programmer free | Yes | Quartus download page |

Notes:
- One Intel document (the C10 LP evaluation kit User Guide) claims that the family is supported only by the Standard
  edition — this contradicts the Lite download page and the editions table; I treat Lite as supporting it, but
  only the device list in an installed Quartus will finally confirm it [?].
  https://www.intel.com/content/www/us/en/docs/programmable/683580/current/installing-the-software.html
- **Bitstream encryption:** Cyclone 10 LP does not have it (Altera staff on the forum; Intel's "Configuration
  Features" table has a wrong mark here) — consistent with ICOM's bitstream being in the clear.
  https://community.altera.com/discussions/fpga-device/cyclone-10lp-bitstream-encryption/311132
- I found no open project documenting the Cyclone IV E / 10 LP bitstream format [?].
- To put a finished `.rbf` into ICOM's flash we would have to reproduce their region format (8 B version tag,
  32×0xFF, bytes with reversed bits, compression enabled) — simple, but untested [H].

### 2b. ADSP-21478 SHARC

| Tool | Status | Source |
|---|---|---|
| **CrossCore Embedded Studio** (currently 3.0.3, June 2025) | **Paid.** Full licence bought from ADI/a distributor (perpetual support + one year of updates, then a subscription of ~20% of the price). Free **90-day evaluation** with full functionality. Historical price USD 995 (2013) — I did not confirm the current one [?]. ADSP-21478 is on the supported list. | https://ez.analog.com/dsp/software-and-development-tools/cces/w/documents/5330/crosscore-embedded-studio-getting-started , https://www.macnica.co.jp/en/business/semiconductor/support/faqs/analog_devices/135852/ , https://www.analog.com/jp/cces , https://bdti.com/node/663 , https://download.analog.com/tools/CrossCoreEmbeddedStudio/Releases/Release_3.0.3/CrossCoreEmbeddedStudio_3.0.3_Release_Notes.pdf |
| What happens after 90 days | I did not establish whether a limited mode remains [?] | — |
| VisualDSP++ 5.1.x | Older, paid (per-architecture licence), last releases around 2013; superseded by CCES | https://www.analog.com/VisualDSP , https://download.analog.com/tools/VisualDSP++5.1/VisualDSP_5.1.0_Release_Notes.pdf |
| Open SHARC compiler/assembler (GCC/LLVM) | **I found none** [?] | — |
| **ICE-1000** / ICE-2000 emulator (JTAG) | Paid hardware: ICE-1000 about USD 165–250 depending on the distributor; requires CCES | https://octopart.com/part/analog-devices/ADZS-ICE-1000 , https://www.digikey.ch/en/products/detail/analog-devices-inc/ADZS-ICE-1000/5175780 |
| Boot image | CCES's `elfloader` generates an LDR stream (here: SPI slave boot). ICOM's region 1 does NOT look like a plain LDR [FW] | `DSP705_RE.md` (local RE notes, not published) |

The analog.com/ez.analog.com pages could not be fetched directly today (timeouts); the above is based on
search results and indirect sources — the CCES licence terms should be confirmed with ADI before any decision.

### 2c. TI TMS320C5517

| Tool | Status | Source |
|---|---|---|
| **Code Composer Studio** | Free ("There is no license fee associated with Code Composer Studio"). **CCS 20 (Theia) does NOT support C55x** — **CCS 12.x** must be used (12.8.1 is the last Eclipse-based release, still downloadable). | https://software-dl.ti.com/ccs/esd/documents/users_guide_ccs_20.5.0/ccs_faqs.html , https://software-dl.ti.com/ccs/esd/CCSv20 |
| **C5500 CGT 4.4.x compiler** (cl55, asm, linker, `hex55`) | Free, bundled with CCS 12; no plans for further releases. The standalone download is sometimes behind an export form and archive links may not work. | https://www.ti.com/tool/TI-CGT , https://e2e.ti.com/support/tools/code-composer-studio-group/ccs/f/code-composer-studio-forum/726385/compiler-tms320c5545-cgt-for-c55x---has-development-completely-stopped |
| Boot image | `hex55 -boot -v5505 …` produces the `09AA` table; the format is described in app note SPRABP1 "Using the TMS320C5517 Bootloader" | https://ti.com/lit/pdf/sprabp1 |
| XDS probes (XDS100v2, XDS110, XDS200) | Paid hardware, cheap in the XDS100/XDS110 class; C55x support by a specific probe must be checked in TI's list [?] | https://www.ti.com/tool/TMDSEMU110-U , https://software-dl.ti.com/ccs/esd/documents/xdsdebugprobes/emu_xds110.html |
| Open tools | radare2 disassembles C55x (already used in the project); no open compiler [?] | `DSP705_RE.md` (local RE notes, not published) |

## 3. How FPGAs are programmed today (briefly)

- **Languages:** Verilog/SystemVerilog and VHDL are still the standard. Newer HDLs that generate Verilog: Chisel (Scala),
  SpinalHDL (Scala), Amaranth (Python), also Bluespec, Clash. HLS (C/C++ → RTL: Vitis HLS, Intel HLS,
  the open Bambu) mainly for DSP/algorithms.
- **Flow:** RTL → simulation (Verilator, GHDL, Icarus, cocotb, Questa/ModelSim) → synthesis → place & route →
  timing analysis → bitstream → upload.
- **Vendor tools (free editions):** Altera Quartus Prime Lite; AMD Vivado Standard (ISE WebPACK for
  old devices); Lattice Radiant/Diamond (free licence), Gowin EDA Education, Efinix Efinity, Microchip
  Libero. They usually cover small and mid-size devices.
- **Open flow:** Yosys + nextpnr with the IceStorm (iCE40), Trellis (ECP5), Apicula (Gowin), Mistral
  (Cyclone V), openXC7/F4PGA (Xilinx 7 series) databases. Fully mature mainly for Lattice and Gowin.
- **Configuration:** an SRAM FPGA is loaded after every power-up — from its own SPI flash (Active Serial / Master
  SPI), by a processor (Passive Serial / Slave SPI — as in the IC-705) or via JTAG. Devices with internal
  flash (MAX 10, MachXO) start by themselves.
- **Security:** newer/more expensive families have AES encryption and bitstream authentication with the key in
  eFuse or battery-backed. Cheap families (Cyclone IV/10 LP, iCE40) do not.

## 4. Practical assessment for the IC-705

What blocks us, despite the free tools:

1. **No ICOM sources.** A bitstream is a configuration of LUTs and routing; for Cyclone 10 LP there is no
   documented format nor a tool to recover the netlist, and even a netlist of ~25k LE with DDC/DUC and
   filters is not editable HDL. "Fixing" ICOM's design is practically infeasible.
2. **SHARC:** the image has unrecognised packing, the toolchain is paid, and that is where demodulation, filters, AGC,
   NR/NB and TX modulation live.
3. **All or nothing.** The FPGA mediates the boot of both DSPs and (probably) the clocks, ADC/DAC and TX
   keying. Our own bitstream must also reproduce this "glue" function, otherwise the DSPs will not start [H].
4. **The pinout** must be recovered from the schematic (SM p. 83: all 10CL025 banks are drawn with net
   names — feasible, labour-intensive). I/O standards and bank voltages also from the schematic.
5. **Hardware risk:** the FPGA drives the TX/DAC chain; a faulty design may transmit out of band or drive the PA
   without ALC/protection. Tests only into a dummy load, preferably with the PA disconnected.
6. **No JTAG on a connector** — debugging (SignalTap) would require soldering to the IC551/IC552 buffers.

What is realistic (from easiest):

- **C5517:** writing our own code is feasible entirely for free (CCS 12 + `hex55`, region 0 in the clear,
  `09AA` format known). But that is only the DV/AMBE path.
- **A new, minimal FPGA design from scratch** in Quartus Lite based on the pinout from the schematic — technically
  feasible and free tool-wise; upload through flash region 3, without JTAG. Sensible only together with
  our own DSP code, because ICOM's FPGA↔SHARC protocols are unknown.
- **Own SHARC code:** requires a CCES licence (or the 90-day evaluation) and the SPORT/DAI wiring from the schematic.
- **Recovery after a mistake:** the IC553 flash can be restored with the SD updater (as long as the main CPU works) or with a clip.

What would be needed before any attempt: (a) clarify in the stock code who configures the FPGA and how
(pins P2_2/P2_3/P2_7, P4_0..P4_3) — this question also concerns open705 itself; (b) a full FPGA pin table from the
schematic; (c) a logic analyser on `RBT_*` and `RBT_*_IF` during start-up; (d) a copy of the IC553 flash (we have it
as `dsp.image.bin`).

## 5. What could not be confirmed

- The current CCES price and behaviour after the evaluation expires; ADI's pages did not respond.
- The level of `MSEL2` and `BOOT_CFG2`; where the JTAG nets of both DSPs physically go; the flash's `SO`/`CE#` connections.
- Which stock code configures the FPGA (only an inference from the schematic, not from disassembly).
- The size of the uncompressed 10CL025 bitstream is given from memory.
- C55x support by a specific XDS110 probe; 10CL025 support in openFPGALoader known from the list, not from a test.
