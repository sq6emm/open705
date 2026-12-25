# main/rade - provenance of the vendored RADE code

FreeDV RADE (the Radio Autoencoder, V1 and V2) is investigated for open705 in docs/FREEDV_RADE.md. This directory holds the
upstream code the radio benchmark (`fdv bench rade`, module RADEB, main/modules/radeb) runs: the parts of rade_c and of the
Opus 1.6.1 neural vocoders that the RADE receive and transmit chains spend their time in. **No model weights are vendored**: the
benchmark fills arrays of the real shapes (`gen/`) with pseudo-random values. A real RADE port would add the weights.

## Upstream

| What | Where from | Licence |
|---|---|---|
| `rade_c/src/*` (25 files) | rade_c, github.com/freedv/rade_c, commit `9d7a950dd6139d3a054a57a98aa19fae52471f6c` (2026-12-17, "Merge pull request #44"), copied 2026-12-24 unchanged | BSD-2-Clause (`rade_c/LICENSE`, Copyright (c) 2026 Peter B Marks); `rade_dec.c`, `rade_enc.c`, `rade_core.h` carry the BSD-style notice of Amazon (Jan Buethe), as upstream |
| `opus/include/*`, `opus/celt/*`, `opus/dnn/*` (53 files) | Opus **1.6.1** release tarball `downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz`, sha256 `6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1` (the tarball rade_c pins in `cmake/BuildOpus.cmake`), unchanged except `opus/dnn/nnet.c` (below) | BSD-3-Clause (`opus/COPYING`, Xiph.Org, Skype, Octasic, Jean-Marc Valin, ..., Amazon) |
| `gen/*_shapes.c` | made by `tools/rade/mkshapes.py` from the upstream generated model data files `rade_c/src/rade_dec_data.c`, `rade_enc_data.c`, `rade_dec_v2_data.c`, `rade_enc_v2_data.c` (rade_c commit above) and Opus 1.6.1 `dnn/fargan_data.c`, `dnn/pitchdnn_data.c`: each array's name, type and size (NOT its values) and the model's `init_*()` function copied verbatim; the source file's sha256 is in each header | as their source files: BSD-2-Clause (rade_c) / BSD-3-Clause (Opus) |
| `gen/rade_shapes.h`, `port/config.h`, `port/rade_rt.c`, `rade.mk` | open705 | GPL-3.0-or-later |

The radae repository (github.com/drowe67/radae, the Python reference and the training of the models, BSD-2-Clause, Copyright
(c) 2024 drowe67) is used only by `tools/rade/loss.sh` (its `loss.py`, at rade_c's `RADAE_REF`
`b007911b81ccc665b0550a52d09eaea4339172cc`) and is not copied. rade_c's model data files say "Auto generated from checkpoint
checkpoint_epoch_100.pth" and carry no notice of their own: they come under rade_c's licence (BSD-2-Clause).

BSD-2-Clause and BSD-3-Clause code may be combined into the GPL-3.0-or-later firmware image; the notices are kept in the files and
listed in NOTICE (binary distribution: "reproduce the above copyright notice ... in the documentation").

## What was taken

- rade_c: the V1 acquisition (`rade_acq.c`), OFDM modem (`rade_ofdm.c`), DSP helpers (`rade_dsp.c`), band-pass (`rade_bpf.c`), the
  V1 / V2 neural encoders and decoders (`rade_enc.c`, `rade_dec.c`, `rade_enc_v2.c`, `rade_dec_v2.c`) and the headers they include,
  plus `rade_api.h` (the `RADE_COMP` type). Not taken: the receivers' / transmitters' state machines (`rade_rx*.c`, `rade_tx*.c`),
  the V2 modem and frame sync, the API layer, the tools and tests, the weight data files.
- Opus: FARGAN (`dnn/fargan.c`), the LPCNet feature analysis (`dnn/lpcnet_enc.c`, `freq.c`, `burg.c`, `lpcnet_tables.c`,
  `pitchdnn.c`), the network layers (`nnet.c`, `nnet_default.c` with `vec_neon.h`, `parse_lpcnet_weights.c`) and the CELT helpers
  they use (`celt/kiss_fft.c`, `pitch.c`, `celt_lpc.c`, `mathops.c`, `entcode.c`), with the headers those files include.

## Changes

1. `opus/dnn/nnet.c`: `MAX_CONV_INPUTS_ALL` 2048 instead of `IMAX(DRED_MAX_CONV_INPUTS, 1024)` - the same edit rade_c's own build
   makes (`cmake/PatchOpus.cmake`): RADE's decoders feed up to 1792 inputs into a convolution layer (V1 1408), more than the scratch
   buffer Opus sizes for its own models. Without it the V1 decoder overflows the stack (seen in the A9 harness: a wild return address).

Build: `rade.mk` (the firmware's softfp + NEON flags, the codec2 port's freestanding headers, libm and heap, `-DUSE_WEIGHTS_FILE` so
that no compiled-in weight table is referenced).

## Phase 2 (20261225, docs/FREEDV_RADE.md section 11)

| What | Where from | Licence |
|---|---|---|
| `rade_c/src/rade_rx_v2.c/.h`, `rade_tx_v2.c/.h`, `rade_v2_ofdm.c/.h`, `rade_sync.c/.h`, `rade_sync_data.h` | rade_c commit `9d7a950` (as above), copied 2026-12-25 unchanged | BSD-2-Clause (Copyright (C) 2025 David Rowe, as upstream) |
| `gen/radesync_shapes.c` | `tools/rade/mkshapes.py` from rade_c `src/rade_sync_data.c` (shapes only) | BSD-2-Clause |
| `mini/fargan_mini_data.h`, `mini/fargan_mini_init.c`, `mini/fargan_mini.bin` | made by `tools/rade/fargan_q8.py convert` from ezDV `tools/rade_models/fargan_data.c` (github.com/tmiw/ezDV PR #62, branch `rade-v2`, head `4b93260209f438e441b5493d3a7b2229100a1e79`, file sha256 `0b0c14be38aa048e...`): the quarter-width FARGAN Mooneer Salem (tmiw) trained for ezDV, float; quantised here to Opus's own int8 format with Opus 1.6.1's export rules (the tool's `check` reproduces rade_c's own int8 tables bit for bit, 25 layers) | the weights: GPL-3.0 (the ezDV firmware's licence; the PR is open, not merged); the init function is generated from the layer list |
| `mini/fargan_mini.c`, `mini/fargan_mini.h`, `mini/fargan_mini_blob.S`, `port/rade_rt.c` (weight pointers) | open705 | GPL-3.0-or-later |

The mini-FARGAN is Opus's `dnn/fargan.c` compiled a second time (`mini/fargan_mini.c` includes it unchanged) with the smaller sizes and
renamed global functions. rade_c's V2 receiver / transmitter read their weight tables through pointers (`rade.mk` RADE_WDEFS: the
names `radedecv2_arrays`, `radesync_arrays`, `radeencv2_arrays` are defined to `(*o705_*_w)`), so those files stay unchanged too.

### The product module RADE (20261225, docs/FREEDV_RADE.md section 12)

| What | Where from | Licence |
|---|---|---|
| `weights/radedec_v2.bin` (sha256 `39b472c1...28f7`), `weights/radeenc_v2.bin` (`2308a92d...4521`), `weights/radesync.bin` (`dfea864c...5e36`) | rade_c `9d7a950` `src/rade_dec_v2_data.c`, `rade_enc_v2_data.c`, `rade_sync_data.c` as Opus weight blobs, int8 build (the float copies of the quantised layers left out, as Opus's DISABLE_DEBUG_FLOAT build): `tools/rade/fargan_q8.py blob <data.c> <out.bin> --int8` - deterministic | BSD-2-Clause (rade_c README "Licence": the trained models are David Rowe's, the weight files under rade_c's licence) |
| `weights/pitchdnn.bin` (`b4603d51...9dda8`) | Opus 1.6.1 `dnn/pitchdnn_data.c`, the same way | BSD-3-Clause |
| `mini/fargan_mini_core.c` | Opus 1.6.1 `dnn/fargan.c` with one change: `skip_cat` sized to the layers instead of 10000 floats (40 KB of stack; ezDV PR #62 makes the same change) | BSD-3-Clause |

radedec_v2.bin and radeenc_v2.bin are data entries RADEDEC / RADEENC of the module directory (tools/mkmod.py payload NAME=file);
module RADE checks the SHA-256 of what it copies against the values compiled into it (tools/mkmod.py sha-h from the same files).
