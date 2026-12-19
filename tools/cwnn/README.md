# tools/cwnn - the neural CW reader of open705

The CW decoder `dg_start(DG_CW, 0)` (the default since 2026-12-18; `digi cw neural`, DIGI screen: tap the
CW label to toggle, stored as settings key `dgcw`) runs `main/firmware/dg/cwnn*.c`. The classic decoder
(`main/digi` digi_cw) stays: `dg_start(DG_CW, 1)`, `digi cw classic`, `dgcw=classic`.

What it is: the network path of the owner's EMMdecoder (`/data/claude/EMMdecoder`, emm/nnread.py and
nn/features.py; his own code) ported to C for one 4 kHz zone at 8 kS/s, with a small student network
trained on EMMdecoder's own training shards (nn/data*). See the header of `main/firmware/dg/cwnn.c` for the
pipeline and for what is not ported (EMM's classic ear, fusion, consensus, whitening of wide strips).

## Files

| file | what |
|---|---|
| `model.py` | the student: 4 x conv 3x3 (16, 16, 32, 32 channels) + BN + ReLU, frequency pooling, projection, LayerNorm, GRU 2 x 128, CTC over EMM's vocabulary (66 tokens) - 240 k parameters |
| `train.py` | training (CUDA if there is a GPU, else CPU): EMM's augmentation (strip shift, time stretch) and streaming recipe (chains of chunks, GRU state carried, 15 % reset); optional per-frame distillation from EMM's reader (`--teacher`) |
| `export.py` | BatchNorm folded, int8 per row -> `main/firmware/dg/cwnn_w.c` (blob "CWN1") + a test vector |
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
