# Provenance and licences

Nothing was downloaded for this library. Everything below was copied from trees that already exist on
the build machine in the owner's local work area (the owner's own work; paths below such as `p6_apps/digi` are relative to that
work area and are not published), or was written new in `main/digi/`.

## Copied from the owner's trees

| Files in `main/digi/` | Source | Licence (SPDX header of the file) | Changes |
|---|---|---|---|
| `src/owner/ft8dec.[ch]` | `p6_apps/digi` | MIT | 10 added lines marked `digi:` (keep-alive poll points in long loops); stage 2 (agent ft8, 2026-12-08): `ft8dec.c` 888 added or changed lines and 14 original lines changed against `out/digi/ft8dec.c.orig`, `ft8dec.h` 35 added lines, every block marked `digi:` - new fine stage written here (per-candidate downconversion, Costas sync with coherent time/frequency refinement, 1/2/3-symbol metrics, guarded OSD, a-priori decoding, in-place subtraction, plausibility class of a payload, profile table, `ft8_decode_ex`); the multi-symbol metric and the a-priori idea follow the published description of the WSJT-X FT8 decoder, no code copied. `ft8_decode()` and the legacy profile give the same decodes as before (off-air 1271 of 1489, unchanged) |
| `src/owner/wsprdec.[ch]` | `p6_apps/digi` | GPL-3.0-or-later (port of WSJT-X `wsprd`, K1JT / K9AN) | 14 added lines marked `digi:` (keep-alive poll points; subtraction polls every 256 samples instead of 4096). Stage 2 (speed, 2026-12-08), blocks marked `digi:`: 512-point FFT by `digi_fft` instead of the scalar radix-2; tone tables and symbol correlations of `sync_and_demod` / `noncoh_detect` by `ds_rot4` / `ds_corr4_s16` (same bits as the scalar loops); coarse search with the square roots and band rows taken out of the inner loop (same sums, same order); noise percentile by quickselect instead of a full sort; subtraction FIR by `ds_dot2`; a poll per `k0`. Texts, SNR, frequency and dt unchanged on 72 scenes + 3 captures (`out/digi/perf_same_before.txt` / `perf_same_after.txt`); pre-change file: `out/digi/wsprdec.c.stage1` |
| `src/owner/jt4dec.[ch]`, `jt4enc.[ch]`, `jt72msg.[ch]`, `fano232.[ch]` | `p6_apps/digi` | GPL-3.0-or-later (derived from WSJT-X) | `jt4dec.c`, stage 2 (2026-12-08), 4 places marked `digi:`: the radix-2 FFT stages are replaced by `digi_fft_br` (radix 4), its table in the place of the old twiddle tables. Spectrum values differ in the last bits; texts, SNR, frequency, dt unchanged on 108 scenes (A, G) + 3 captures (`out/digi/perf_same_*.txt`); pre-change file `out/digi/jt4dec.c.stage1`. The other files: none |
| `src/owner/wsprenc.[ch]`, `msg77.[ch]`, `ft8enc.[ch]`, `q65enc.[ch]`, `digi_util.[ch]` | `p6_apps/digi` | GPL-3.0-or-later (derived from WSJT-X; Q65 QRA code (C) Nico Palermo IV3NWV) | none |
| `src/owner/pi4dec.[ch]` | `p6_apps/digi` | GPL-3.0-or-later: the licence of the owner's stand-alone PI4 decoder repository (`pi4decoder`); the SPDX line was added 2026-12-08 (the files had none) | stage 2 (2026-12-08), 5 places marked `digi:`: FFT stages by `digi_fft_br` (radix 4), abort poll every 8 search steps instead of 16. Texts, SNR, frequency, dt unchanged on 72 scenes + 2 captures (`out/digi/perf_same_*.txt`); pre-change file `out/digi/pi4dec.c.stage1` |
| `src/owner/pi4enc.[ch]`, `txsynth.[ch]` | `p6_apps/digi` | MIT | none |
| `src/owner/ft8/ft8/*` (constants, crc, message, text, encode, decode.h, debug.h) | vendored copy in `p6_apps/digi/ft8` of kgoba/ft8_lib, commit 9fec6ca39886edbf96f4f5e71edc76da5074e871, see `src/owner/ft8/UPSTREAM` and `LICENSE` | MIT, (c) 2018 Karlis Goba | none |
| `src/owner/ft8/ft8_port.[ch]` | `p6_apps/digi/ft8` | owner's port layer | none |
| `src/modes/digi_lft_ecz_frame.[ch]`, `digi_lft_ecz_tk.[ch]`, `digi_lft_ecz_cfg.h` | open705 `main/diag/` copies of sq6emm/eCzasPL-TimeReceiver225kHz (`ref_eczas_dcf/repo`, commit cf12b5d) | MIT, (c) 2024 e-CzasPL | see the file headers |

The unmodified originals of the two patched decoders are kept for comparison in
`out/digi/ft8dec.c.orig` and `wsprdec.c.orig`.

Robustness fixes found by `test/fuzz_all.c` (2026-12-07/08), each one line marked `digi: (agent rob, fuzz finding)`,
in addition to the modifications listed in the table: `src/owner/wsprenc.c` 4 lines (number overflow in `w_atoi`,
`call6[6]` write in `w_pack_call`, power range in `w_pack_grid4_power`, call length in `w_pack_prefix`);
`src/owner/wsprdec.c` 2 lines (NaN-safe symbol clamp, work-area alignment check);
`src/modes/digi_lft_ecz_frame.c` 1 line (`* 32768` instead of `<< 15` on a negative value).
`src/core/digi_pdec.c` (rewritten), `test/test_robust.c`, `test/fuzz_all.c`, `tools/fuzz.sh`: written new, nothing copied.
Fuzz findings fixed 2026-12-08 (takeover agent, sanitizer run of 00:07): `src/owner/wsprdec.c` 2 lines marked `digi:` (a negative
`npoints` in `wspr_decode_iq` / `wspr_decode_iq16` wrote before `W.idat`, ASan heap overflow); `src/owner/wsprenc.c` 1 line
(prefix longer than 3 characters overflowed `37^n`; WSJT-X `packpfx` has `character*3 pfx`); new code: `digi_fe.c` (NaN /
out-of-range float -> int in `q16`, NaN centre), `digi_math.c` (NaN in `sc`, `dm_expf`), `digi_tx.c` (inf / NaN `bt`,
`ramp_s`), `digi_cw_tx.c` (inf sample rate, unclamped audio), `q65dec.c` (negative search edge cast to unsigned).

## Written new in `main/digi/`

`include/*.h`, `src/core/*` (math, FFT, front end / resamplers, waterfall, queue, period-decoder engine
with the coroutine switch, encoder wrappers and the GFSK/MFSK modulator), `src/modes/digi_{ft8,wspr,jt4,pi4}.c`
(glue), `src/modes/ft4dec.[ch]` + `digi_ft4.c` (FT4 decoder: LDPC BP / OSD / CRC / hash table / FFT adapted
from the owner's MIT `ft8dec.c`; search, coherent sync, metrics and subtraction new), `src/modes/digi_cw*.c`
(CW decoder and keyer), `src/modes/digi_dcf77.c`, `digi_eczas.c`, `digi_lft_common.c` (LF time receivers;
the DCF77 phase-code and the IQ front ends are new, frame logic follows the owner's sources named above),
`test/*`, `tools/*`. The 32-bit IQ front end in `src/core/digi_fe.c` (Kaiser-window designs computed at init),
`include/digi_mem.h`, `src/core/digi_mem.c`, `test/test_fe32.c`, `test/test_mem.c`: written new, nothing copied.
`include/digi_deframe.h`, `src/core/digi_deframe.c`, `test/test_deframe.c` (IF-DSP IQ stream receiver, 2026-12-08): written
new from `dsp/CONTRACT.md` section 6 (the contract's own pseudo-code `rx12` and `tools/iqcheck.py` were read as the
specification); MIT. The Q65 plausibility check of 2026-12-08 (`q65_plausible`, which called `ft8_msg_class`) was
removed the same day; see "Q65 message unpacking" below for what replaced it.

### Q65 decoder (`src/modes/q65dec.[ch]`, `q65dec_tab.h`, `digi_q65.c`): GPL-3.0-or-later

Not new work: a C port. Chain of origin, all read from trees on this machine, nothing downloaded:

| Part | Ported from | Origin and licence |
|---|---|---|
| structure of the decoder (sync comb, per-candidate extraction, b90 sweep, SNR), `q65dec.c` | the owner's Rust decoder "q65beacon" v4, `p6_apps/q65/decoder_patches/705/lib.rs` (Q65-60D only; generalised here to 15 / 30 / 60 s and A..E) | owner's code, GPL-3.0-or-later (SPDX header) |
| belief propagation over QRA(15,65) / GF(64), MAP decision, CRC-12, puncturing | `.../705/bp.rs`, itself the message passing of the Rust crate **mfsk-core** (`fec::qra`, `Q65Codec`) | mfsk-core 0.10.1 (origin: section "mfsk-core 0.10.1" below), GPL-3.0-or-later. mfsk-core in turn ports WSJT-X `lib/qra/qracodes/qracodes.c` and `lib/qra/q65/q65.c`, (c) 2016 / 2020 Nico Palermo IV3NWV, Microtelecom Srl (file headers), GPL-3.0-or-later |
| fast-fading (Lorentzian) metric, Es/No scaling | `.../705/mfsk-core_fast_fading.rs` (the owner's patch of mfsk-core's port of `q65_intrinsics_fastfading`) | WSJT-X `lib/qra/q65/q65.c`, Nico Palermo IV3NWV / Joe Taylor K1JT, GPL-3.0-or-later |
| code tables and Lorentzian tap tables, `q65dec_tab.h` | generated (values unchanged, `int` narrowed to `uint8_t` / `float`) from `jt4dec/wsjtx/lib/qra/q65/qra15_65_64_irr_e23.c` and `fadenlorentz.c` | (C) 2020 Nico Palermo IV3NWV (qracodes project, part of WSJT-X), GPL-3.0-or-later |
| b90 sweep limits (`ibwa`, `ibwb`), SNR estimate (`q65_snr`), smoothing count of the spread-signal sync | read from `jt4dec/wsjtx/lib/q65_decode.f90`, `lib/qra/q65/q65.f90` | WSJT-X (Joe Taylor K1JT and the WSJT development group; these two files carry no header of their own, WSJT-X as a whole is GPL-3.0-or-later) |
| mixed-radix FFT butterflies (radix 2, 3, 4, 5) | `.../705/fft.rs`, written after kiss_fft | kiss_fft by Mark Borgerding, BSD-3-Clause (algorithm layout only; no kiss_fft file was copied) |
| 77-bit message unpacking | calls `ftx_message_decode` of the vendored ft8_lib (table above) | MIT |

#### mfsk-core 0.10.1 - where it came from (checked 2026-12-08)

- What: the Rust crate `mfsk-core` 0.10.1 from crates.io (`source = "registry+https://github.com/rust-lang/crates.io-index"`).
  `Cargo.toml`: `license = "GPL-3.0-or-later"`, `repository = "https://github.com/jl1nie/mfsk-core"`, **no `authors`
  field**; the crate archive contains **no LICENSE file** (the README links one in the repository). The author is
  therefore known only as the GitHub account `jl1nie` (the README describes tests with an IC-705; JL1NIE has the form of a
  Japanese amateur callsign - not verified). `.cargo_vcs_info.json`: git commit `291f909fea6d507bd4144631e860d028d4d0711c`,
  path `mfsk-core`.
- Archive SHA-256 `84326ff4728ae29c4af37065106dd1d6d754791560eaa2d0669aa8ff7c1a25e3` (computed here), identical in:
  `codex705_features/mfsk-core-0.10.1.crate` (owner root, 2026-11-03 12:13 UTC) and
  `q65run/cargo/registry/cache/index.crates.io-1949cf8c6b5b557f/mfsk-core-0.10.1.crate` (2026-11-14), and
  equal to the `checksum` in the owner's Q65 wrapper lock file `propagation-project/decoders/q65/Cargo.lock`
  line 42, which pins this version. Unpacked copies: `codex705_features/mfsk-core-0.10.1`,
  `q65run/cargo/registry/src/.../mfsk-core-0.10.1`, and copies under `q65port*/mfsk-core`.
- When / who: downloaded on **2026-11-03 12:13 UTC** by the agent "Codex" for a resource audit
  (`codex705_features/AGENT_CHANNEL.md` entries of 2026-11-03 12:13 and 12:17, `DECODER_FEASIBILITY.md`
  lines 10-16), again by cargo on 2026-11-14 (q65run). The owner's Rust Q65 decoder (`p6_apps/q65/decoder_patches`)
  patches it.
- This library contains no file of the crate: the belief propagation in `q65dec.c` is a C port of the owner's `bp.rs`,
  which is the crate's message passing (`fec::qra`); the crate itself was not read for the port beyond what the owner's
  files contain.
- **Nothing was downloaded during the night of 2026-12-07/08** as far as the file system shows: no `.crate`, `.tar.gz`,
  `.tgz`, `.zip` or `.whl` in the local work area is newer than 2026-12-07 12:00; the Docker images used (`gcc:13`, created
  2026-12-05; `svc705-tools:1`, tagged 2026-12-05 21:52) predate the night; no script in `main/digi/tools` or `out/digi`
  fetches anything. Network traffic itself was not logged, so this is file-system evidence, not proof.

New in the C port: the generalisation to the other periods and sub-modes, the work-area carving, the poll points,
the three additions listed in the head comment of `q65dec.c` (narrow b90 steps for B..E, off-grid retry, smoothed
sync candidates), the glue and the tests (`test/test_q65.c`, `test/sweep_q65.c`).

Published protocol descriptions used (no code taken): PI4 (rudius.net/oz2m/ngnb/pi4.htm), DCF77 (PTB
description of the time code and of the 512-chip pseudo-random phase code), FT4/FT8 protocol paper
(Franke, Somerville, Taylor, QEX 2020).

### Q65 message unpacking (`src/modes/q65msg.[ch]`, 2026-12-08): GPL-3.0-or-later

C port of WSJT-X `lib/77bit/packjt77.f90` (read in `jt4dec/wsjtx`): `unpack77` (all types: 0.0, 0.1,
0.3, 0.4, 0.5, 0.6, 1, 2, 3, 4, 5), `unpack28`, `callok`, `to_grid4` / `to_grid6` / `to_grid`, `unpacktext77`,
`ihashcall`, `save_hash_call` and the ARRL section / RTTY multiplier tables; (C) Joe Taylor K1JT and the WSJT-X
development group, GPL-3.0-or-later. New: the single 32-entry call table, `q65_calls_learn`, the acceptance test in
`q65dec.c` (`accept_word`, measured in `out/digi/q65_gate.txt`). The test vectors in `test/test_q65.c` ("types") were
produced offline by WSJT-X's own `pack77` / `unpack77`, compiled with gfortran in `gcc:13` from copies of
`packjt77.f90`, `packjt.f90`, `pfx.f90`, `chkcall.f90`, `fmtmsg.f90`, `deg2grid.f90`, `grid2deg.f90` in
`out/digi/q65ref/` (driver `ref77.f90`, inputs `msgs.txt`, `msgs2.txt`); none of these is part of the library.

JS8 (2026-12-18, decoders group 3): `src/modes/js8dec.[ch]`, `js8msg.c`, `digi_js8.c` written new (GPL-3.0-or-later); the
air-interface constants (Costas sets, symbol lengths, start delays, CRC-12 0xc06 xor 42, no Gray code) follow JS8Call
`lib/js8/genjs8.f90` / `JS8.cpp` / `commons.h`; `js8msg.c` is a port of JS8Call `varicode.cpp` / `decodedtext.cpp` / `jsc.cpp`
(unpack side only). `src/modes/js8_tab.h` is generated by `tools/gen_js8_tab.py` from JS8Call `lib/ft8/ldpc_174_87_params.f90`,
`lib/ft8/bpdecode174.f90` and the first 8192 words of `jsc_map.cpp` (rarer JSC words print as `#`). JS8Call: GPL-3,
js8call/js8call commit a7ff1be0b389d287fdc56e2ea0d06962aa68127d. Reference checks (not part of the library):
`tools/ref/js8ref/` builds JS8Call's own encoder / decoder / Varicode in a container; `tools/js8_vectors.sh` writes
`test/js8_vectors.inc` (frames, tones, texts), `tools/js8_xcheck.sh` decodes the same captures with both decoders.

JTTY (2026-12-19): `src/modes/jttydec.[ch]`, `jttytbcc.c`, `jttymsg.c`, `digi_jtty.c` are a C port of the JTTY receiver of WSJT-X
v3.2.0-rc1 (GPL-3.0-or-later; github.com/WSJTX/wsjtx tag `v3.2.0-rc1` = commit 567ad29ce6abf3d4a44f181cdbc7ceba0d73e5f4):
`lib/jtty/jtty_mdecode.f90` (the multi-signal search, sticky-sync retry, subtraction, retro sweeps, message assembly),
`jtty_peakup.f90`, `subtract_jtty.f90`, `gen_jttywave.f90`, `gen_syncwave.f90`, `jtty_payload_correlators.f90`,
`jtty_tbcc_decoder.f90` + `jtty_tbcc_list_decoder.f90` (the list-WAVA decoder: survivor keys, tie-breaks, pruning, candidate order
as upstream), `tbcc.f90` (encoder, CRC-12), `jtty_source_codec.f90` / `jtty_mod.f90` (unpack and render; the alphabet), and from
`lib/77bit/packjt77.f90` / `packjt77_grammar.f90` unpack28 for standard calls, callok, the ARRL / RAC section table, plus
`lib/chkcall.f90` and `lib/gfsk_pulse.f90`. Changes: 8 kS/s input mixed down and decimated to 1 kS/s complex (WSJT-X: a 6 kS/s
analytic chunk), a 1024-point sync FFT (0.977 Hz bins) on a 4 ms time grid (WSJT-X 2 ms), the sync surface stored as 16 bits (the top of the float
pattern), the TBCC survivor lists merged instead of insertion-sorted (the same lists) and the best four words kept instead of a
sorted pool (the same order), the subtraction low pass as a direct convolution, no TBCC run for a candidate inside the span of a
frame already decoded on the same frequency; the dials are the JTTY entries of WSJT-X v3.2.0-rc1 `models/FrequencyList.cpp`. Reference checks (not part of
the library or any image): `tools/ref/jttyref/` builds WSJT-X's own `sjtty` (encoder + channel) and `rjtty` (decoder) from the
unchanged sources in a container; `tools/jtty_xcheck.sh` decodes the same sjtty captures with both (`test_jtty ref`); the emulator
fixtures `emu/fw/fixtures/dec3_jtty_ref.s16.gz` are three of those captures (resampled to 8 kS/s).

## Licence

**Owner decision 2026-12-08: GPL-3.0-or-later is accepted for WSPR, JT4, PI4 and Q65; the library and every firmware
image that links it are GPL-3.0-or-later as a whole.** The GPL-3.0-or-later parts are: the WSPR decoder and encoder,
the JT4 decoder and encoder (+ `jt72msg`, `fano232`), the PI4 decoder (the owner's GPL-3.0-or-later repository; the
PI4 encoder `pi4enc` is new MIT code), the Q65 decoder (`q65dec`, `q65msg`, `digi_q65.c`) and encoder,
`msg77` / `ft8enc`, `digi_util`, the glue files `digi_wspr.c`, `digi_jt4.c`, `digi_q65.c`, `digi_tx.c`. Files written new for the library keep their own MIT headers (core, FT8 glue +
ft8_lib, FT4, CW, DCF77, e-CzasPL, the front ends); MIT code may be combined into a GPL-3 work, so nothing has to
change in them. A build without the GPL parts (`DIGI_MODES` in `tools/arm_build.sh`: FT8, FT4, CW, DCF77, e-CzasPL
and the core) would be MIT-only; it is not the configuration in use.

## CW decoder, stage 2 (2026-12-08)

`src/modes/digi_cw.c`, `include/digi_cw.h`, `test/cw_common.h`, `test/sweep_cw.c`, `test/dbg_cw.c` and the new
cases in `test/test_cw.c` are new code written for this library (MIT); nothing was copied or translated from
another decoder. The decoder uses no dictionary, callsign list or language model. The off-air recordings under
`EMMdecoder` are read by the tests only (mounted read-only, skipped when absent); none is part of
this tree.

## Speed work, stage 2 (2026-12-08)

Written new for this library (MIT), nothing copied or downloaded: `src/core/digi_simd.h` (vector kernels, NEON
intrinsics + plain C), `src/core/digi_fft.c` (rewritten: radix-4 decimation-in-time FFT, textbook algorithm),
the fast-math additions in `src/core/digi_math.h` and their tables `src/core/digi_math_tab.inc` (generated by
`test/gen_tables.c` from libm values on the host), the rewritten `src/modes/ft4dec.c` (same provenance as before:
BP / OSD / CRC / hash table adapted from the owner's MIT `ft8dec.c`), `test/simd_check.h`, `test/simd_expect.inc`
(generated: `test_core simd-print`), `test/cap_dec.c`, `test/same_pm.c`, `tools/perf_*.sh`, `tools/perf_hist.py`.
The changes to the owner's GPL decoders are listed in the table at the top. Pre-change copies of the files this
stage rewrote or patched: `out/digi/{ft4dec.c,ft4dec.h,wsprdec.c,jt4dec.c,pi4dec.c}.stage1`.

## HFDL (2026-12-19, staged: `src/xstage/hf/dec_hfdl.c`, not in any build yet)

Own code (GPL-3.0-or-later), written against dumphfdl (Tomasz Lemiech, szpajder/dumphfdl, GPL-3.0-or-later; `spdu.c`
GPL-2.0-or-later) commit `bb7234bdf12ff1ca5f1dc99a5710555f968c4e6e`, fetched from github.com in a container with the owner's
approval of 2026-12-19. Taken from it (facts of the air interface and of its PDU formats, re-expressed): the frame layout
(prekey 448, A 127 x 2, M1 127, M2 15, 9 T, 72 / 168 segments of 30 + 15), the A, M1 and T sequences and the eight M1 shifts,
the 1440 Hz carrier offset, the rate table (arity, code rate, interleaver column shift 17 / 23), the deinterleaver walk
(40 rows, pop rows by 9), the K = 7 polynomials (its bundled libfec viterbi27, Phil Karn, LGPL: 0x6d / 0x4f) and the bit order
(octets LSB first), the FCS (CRC-16/X-25 as its `crc16_ccitt(.., 0xFFFF) ^ 0xFFFF`), the MPDU / SPDU / LPDU / HFNPDU field
positions (`mpdu.c`, `spdu.c`, `lpdu.c`, `hfnpdu.c`, `util.c` parse_icao_hex / parse_coordinate), and the ground-station table
`etc/systable.conf` version 52 (names, frequencies). Values that depend on liquid-dsp (the 120-symbol descrambler sequence,
the PSK4 / PSK8 Gray maps) were dumped by `tools/ref/hfdl/hfdlref --probe` (dumphfdl's `hfdl.c` with Debian's liquid-dsp
1.7.0) and are tables in `dec_hfdl.c`. No dumphfdl code is compiled into open705's decoder: the demodulator (matched
filter, search, channel / frequency estimation from A and T, LLRs, closed-form deinterleaver, Viterbi, line formatting) is
own work. `tools/ref/hfdl/` builds dumphfdl's physical layer unchanged in a container for the cross-check (`xcheck.sh`);
libacars (dumphfdl's PDU / ACARS layer) is not packaged in Debian / Ubuntu and was not fetched, so ACARS text is parsed by
our own code after ARINC 618 (mode, registration, label, block id, message number, flight id) without the BCS check.
