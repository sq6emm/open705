# RADE V2 receive: vendored sources

From ezDV (github.com/tmiw/ezDV, pull request 62, commit 4b93260):

- `rade_v2/` RADE V2 receiver, rade_c 23c3746 with ezDV's changes: BSD 2-Clause, `rade_v2/LICENSE`
- `opus_dnn/` the parts of Opus' DNN code FARGAN needs, Opus 940d4e5a with ezDV's changes: BSD 3-Clause, `opus_dnn/COPYING`
- `data/RADEW.bin` the receive part (decoder, sync, quarter-width FARGAN) of `firmware/models/q8_models.bin`, cut by `tools/rade/mkrx.py`,
  which also writes `main/modules/rade/q8_layers_rx.c`. The quarter-width FARGAN was trained for ezDV (firmware: GPL-3.0)
- `data/RADESIG.bin` a RADE V2 signal made on a PC from a FreeDV sample recording, int16, 8 kS/s, for the speed test

Only files the module RADE compiles are here, unchanged. `main/modules/rade/nnet_q8.c` is ezDV's with the hook for the NEON kernel.
