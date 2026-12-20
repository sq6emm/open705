# dsp-dv: our own program for the DV-DSP (IC602, TMS320C5517)

Phase 1 of using the DV-DSP as a coprocessor (docs/DVDSP.md). Nothing of ICOM's DV program is used or needed.

| File | What |
|---|---|
| `dvapp.py` | the program (boot, PLL 196.608 MHz, McSPI slave link, HELLO / ECHO / BUSY / TIME / SLEEP / CLOCK, code self-check), written with the own assembler; `--out DIR` writes `dvapp.bin` (09AA boot image) + `dvapp.json` |
| `tools/c55x/c55asm.py`, `c55x_opcodes.txt` | table-driven C55x assembler (copy, unmodified) |
| `tools/lstcheck.py` | checks the model's disassembly against what `dvapp.py` emitted, and that every row is one ICOM's TI-compiled program uses |
| `qemu-machine/src/c55x_*` | C55x core + C5517 peripheral model (copy, unmodified) |
| `sim/dvsim.c` | runner: boots an image like the ROM from the FPGA buffer, McSPI / GPIO line protocol on stdin / stdout, `--dis` |
| `build.sh` | Docker (gcc:13) build -> `build/dvdsp/{dvapp.bin,dvapp.json,dvapp.lst,dvsim}`; `--install` -> `main/firmware/images/O705DV13.BIN`; checks that copy is identical |
| `PROVENANCE.sha256` | SHA-256 of the copied files (`sha256sum -c PROVENANCE.sha256` in this directory) |

Provenance: `qemu-machine/src/` and `tools/c55x/` are copies from the project's emulator repository (705-qemu,
`qemu-machine/src`, `tools/c55x`, copied 2026-12-19), the source of truth; GPL-2.0-or-later there. Tests:
`emu/dvdsp/test_dvdsp_sim.py` (suite fw-dvsim), `emu/fw/test_fw_dvdsp.py` (fw-dvdsp), `fpga/sim/test_dvboot.py`.
