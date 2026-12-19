# tools/cwnn - the neural CW reader of open705

The CW decoder `dg_start(DG_CW, 0)` (the default since 2026-12-18; `digi cw neural`, DIGI screen: hold the
CW label to toggle, stored as settings key `dgcw`) runs `main/modules/cwnn/cwnn*.c`. The classic decoder
(`main/digi` digi_cw) stays: `dg_start(DG_CW, 1)`, `digi cw classic`, `dgcw=classic`.

What it is: the network path of the owner's EMMdecoder (`/data/claude/EMMdecoder`, emm/nnread.py and
nn/features.py; his own code) ported to C for one 4 kHz zone at 8 kS/s, with a small student network
trained on EMMdecoder's own training shards (nn/data*). See the header of `main/modules/cwnn/cwnn.c` for the
pipeline and for what is not ported (EMM's classic ear, fusion, consensus, whitening of wide strips).

## Files

| file | what |
|---|---|
| `model.py` | the student: 4 x conv 3x3 (16, 16, 32, 32 channels) + BN + ReLU, frequency pooling, projection, LayerNorm, GRU 2 x 128, CTC over EMM's vocabulary (66 tokens) - 240 k parameters |
| `train.py` | training (CUDA if there is a GPU, else CPU): EMM's augmentation (strip shift, time stretch) and streaming recipe (chains of chunks, GRU state carried, 15 % reset); optional per-frame distillation from EMM's reader (`--teacher`) |
| `export.py` | BatchNorm folded, int8 per row -> `main/modules/cwnn/cwnn_w.c` (blob "CWN1") + a test vector |
| `test_features.py` | the firmware front end (8 kS/s) against EMM's nn/features.py (12 kS/s) on a recording |
| `bench/` | host builds (`build.sh`: out/cwnn/cw_nn, out/cwnn/cw_classic), the benchmark driver (`run_bench.py` -> `res_<name>.json` for EMM's `tools/compare/score.py`), `score_dev.py` (dev split only: tuning), `diff_units.py`, `eval_ckpt.sh` (export + build + vector check + benchmark + score) |
| `arm/` | instruction counts on the emulated A9 with the firmware's flags (`build.sh`, `icount.py`) |
| `Dockerfile` | CPU image (torch, numpy, scipy) for export / benchmark |

## Reproduce the weights

Data: EMMdecoder's shards as they are on disk (nn/data*/shard_*.npz, made by its nn/gen.py from MorseFun
plus its pseudo-labelled real recordings); the first N shards of each directory, every 20th of them kept
for validation (`recipe.json` in the run directory lists every file).

    D=/emm/nn
    docker run -d --gpus all --name o705-cwnn-train --label owner=claude --user $(id -u):$(id -g) -e HOME=/tmp \
      -v /data/claude/EMMdecoder/nn:/emm/nn:ro -v $PWD/tools/cwnn:/w:ro -v /data/claude/open705-cwnn/runs:/runs -w /w \
      pytorch/pytorch:2.8.0-cuda12.8-cudnn9-runtime python train.py /runs/s128 \
      --data $D/data:100,$D/data_mix3:30,$D/data_neg:15,$D/data_real:2:5,$D/data_df6na:1:5,$D/data_ic9700:1:5,$D/data_rs5:60,$D/data_rs4:30,$D/data_mix2:40,$D/data_aur:30,$D/data_aurw:15,$D/data_rs3:20,$D/data_rs2:15 \
      --steps 30000 --batch 128 --eval-every 2000 --threads 4 --hidden 128 --layers 2 --c1 16 --c2 32 --seed 1
    (then the distilled fine-tune: --init /runs/s128/student.pt --teacher /emm/nn/model/reader.pt --alpha 0.5 --lr 1e-3 --steps 24000 --seed 2, into /runs/s128kd)
    tools/cwnn/bench/eval_ckpt.sh /data/claude/open705-cwnn/runs/<run>/student.pt <name>

The GPU run (RTX 5070 Ti, memory capped at half) takes 0.12 s a step (0.25 with the teacher); CPU only it works, much slower.

The shipped weights (`cwnn_w.c`): run s128kd (the CTC run s128, 30000 steps, streaming validation CER 23.4 %, then
24000 steps distilled from EMM's reader, 22.3 %). Against s128 on the dev split: readings 36 % vs 33 %, text on 6 vs 2 of
32 dev fragments without CW; s128 also merged words at 30 WPM (fw-digi cw: "JO81VVV"), s128kd did not.

## Benchmark (2026-12-19)

EMMdecoder's comparison set (tools/compare/units.py + units_hf.py, scored by its tools/compare/score.py); ours at
8 kS/s through the firmware's code on the host (`bench/run_bench.py`); fldigi, DeepCW and EMM rows are EMMdecoder's
own result files (13 X 2026; DeepCW is AGPL: a reference only, nothing of it is in open705). Release rules tuned
on the dev split only.

| decoder | rain dev / test | invents | HF letters | rain: calls (files) | aurora: calls (files) | HF: calls (files) |
|---|---|---|---|---|---|---|
| open705 classic (digi_cw) | 23 / 31 % | 3/66 | 63 % | 4 (2/21) | 55 (29/62) | 213 (34/40) |
| open705 neural (this) | 36 / 34 % | 12/66 | 83 % | 12 (7/21) | 67 (27/62) | 302 (38/40) |
| EMM network (reference, PC) | 46 / 57 % | 5/66 | 71 % | 20 (10/21) | 107 (40/62) | 306 (38/40) |
| EMM choice (reference, PC) | 46 / 57 % | 5/66 | 69 % | 20 (9/21) | 103 (37/62) | 312 (38/40) |
| DeepCW (reference) | 12 / 15 % | 11/66 | 59 % | 1 (1/21) | 2 (2/62) | 165 (31/40) |
| fldigi | 27 / 34 % | 59/66 | 51 % | 4 (2/21) | 29 (17/62) | 117 (25/40) |

CER against SNR (HF units, MorseFun's measured SNR of the scored station; `bench/cer_snr.py`):

| CER | < 0 dB (10) | 0..5 (17) | 5..10 (3) | 10..15 (4) | > 15 (6) |
|---|---|---|---|---|---|
| open705 classic | 54 % | 42 % | 14 % | 21 % | 15 % |
| open705 neural | 21 % | 19 % | 10 % | 13 % | 11 % |
| DeepCW | 51 % | 39 % | 35 % | 38 % | 36 % |
| fldigi | 61 % | 56 % | 26 % | 39 % | 28 % |

CPU (`arm/icount.py`: instructions on the emulated A9 with the firmware's flags, at the project's convention of
2 cycles an instruction at 384 MHz - an estimate, not a measurement on the radio): one station 28.6 M instructions
a second without the long scan (14.9 %), 47.4 M/s with it (24.7 %, 126 s HF recording, the first 30 s of faster
long scans included); two stations 69.6 M/s (36 %). The longest cwnn_step call: 1.4 M instructions (7 ms).
Memory: 240 k int8 weights = 253 KB in the image; 1.25 MB of the decoder arena (ring of 33 s of spectra 535 KB,
long-scan band powers 390 KB + envelopes 96 KB, convolution weights in float 68 KB).
The emulator's own clock (`digi` console: "cpu ... %") is not a CPU measure: virtual time there advances per timer read.

## Skimmer (2026-12-19)

Rows per signal, the cheap channels (one classic digi_cw per tone the neural reader does not read), CW spots and the
RBN telnet port: docs/RBN.md. Instruction counts of a cheap channel: `arm/icount.py <bin> <sym> <audio> <channels> 256`
(flags 0x100 = classic channels only): 3.4 M instructions a second each (1.8 % of the A9); 8 channels 27.5 M/s (14.3 %).
Spots on the comparison set: `bench/spots_score.py` (0 spots on the 66 fragments without CW).
