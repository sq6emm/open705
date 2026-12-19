"""Train the open705 CW reader (Student, model.py) on EMMdecoder's feature shards (nn/data*/shard_*.npz: x [N, 500, 32]
float16 = normalised 25 Hz strips at 50 frames/s, text), CPU only. Derived from EMMdecoder nn/train.py (owner's code):
the same augmentation (strip shift +-2 bins, time stretch 0.6-1.6x) and the same streaming recipe (--stream: chains
of chunks with the GRU state carried across, 15 % of the chains reset), CTC loss.

    python train.py OUT --data /emm/nn/data:60,/emm/nn/data_rs5:40,... [--hidden 192 --layers 2 --c1 16 --c2 32]

Recipe recorded in OUT/recipe.json (arguments, shard lists, seed): rerunning it gives the same network (single thread
order aside). Checkpoints: OUT/student.pt (best streaming CER on the validation chunks), OUT/last.pt.
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import sys
import time

import numpy as np
import torch
from torch import nn

from model import Student, decode, encode


def cer(ref: str, hyp: str) -> int:
    d = list(range(len(hyp) + 1))
    for i, r in enumerate(ref, 1):
        prev, d[0] = d[0], i
        for j, h in enumerate(hyp, 1):
            prev, d[j] = d[j], min(d[j] + 1, d[j - 1] + 1, prev + (r != h))
    return d[-1]


def load(files, rep=1):
    xs, ts = [], []
    for f in files:
        z = np.load(f)
        x = np.round((np.clip(z["x"].astype(np.float32), -1, 2) + 1) * 85).astype(np.uint8)
        for _ in range(rep):
            xs.append(x)
            ts.extend(str(t) for t in z["text"])
    return np.concatenate(xs), ts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--data", required=True, help="dir:nshards[:repeat],... (the first nshards shards of each dir)")
    ap.add_argument("--steps", type=int, default=20000)
    ap.add_argument("--batch", type=int, default=32)
    ap.add_argument("--stream", type=int, default=3)
    ap.add_argument("--reset", type=float, default=0.15)
    ap.add_argument("--lr", type=float, default=2e-3)
    ap.add_argument("--hidden", type=int, default=192)
    ap.add_argument("--layers", type=int, default=2)
    ap.add_argument("--c1", type=int, default=16)
    ap.add_argument("--c2", type=int, default=32)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--threads", type=int, default=12)
    ap.add_argument("--eval-every", type=int, default=1000)
    ap.add_argument("--init", default="")
    ap.add_argument("--teacher", default="", help="EMMdecoder reader checkpoint (nn/model/reader.pt): per-frame distillation")
    ap.add_argument("--alpha", type=float, default=0.5, help="weight of the distillation term (the rest: CTC)")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    torch.set_num_threads(a.threads)
    dev = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    if dev.type == "cuda":
        torch.cuda.set_per_process_memory_fraction(0.5)     # (the GPU is shared: at most half of it)
    trf, vaf = [], []
    for spec in a.data.split(","):
        p = spec.split(":")
        d, n, rep = p[0], int(p[1]), int(p[2]) if len(p) > 2 else 1
        fs = sorted(glob.glob(f"{d}/shard_*.npz"))[:n]
        val = fs[::20] if len(fs) >= 10 else fs[-1:] if len(fs) >= 2 else []
        trf += [(f, rep) for f in fs if f not in val]
        vaf += val
    json.dump(dict(args=vars(a), train=trf, val=vaf, generator="EMMdecoder nn/gen.py shards (as on disk 2026-10)"),
              open(f"{a.out}/recipe.json", "w"), indent=1)
    t0 = time.time()
    xs, ts = [], []
    for f, rep in trf:
        x, t = load([f], rep)
        xs.append(x); ts += t
    xtr = torch.from_numpy(np.concatenate(xs)); del xs
    xva, tva = load(vaf)
    xva = torch.from_numpy(xva[:2400]).float() / 85.0 - 1.0
    tva = tva[:2400]
    print(f"train {len(ts)} chunks ({xtr.numel() / 1e9:.1f} GB), val {len(tva)}, load {time.time() - t0:.0f} s", flush=True)
    ytr = [encode(t) for t in ts]
    L = max(1, max(len(y) for y in ytr))
    ytr_g = torch.zeros((len(ytr), L), dtype=torch.long)
    for i, y in enumerate(ytr):
        ytr_g[i, :len(y)] = torch.tensor(y, dtype=torch.long)
    ltr = torch.tensor([len(y) for y in ytr], dtype=torch.long)
    torch.manual_seed(a.seed)
    rng = np.random.default_rng(a.seed)
    net = Student(k=xtr.shape[2], c1=a.c1, c2=a.c2, hidden=a.hidden, layers=a.layers).to(dev)
    if a.init:
        net.load_state_dict(torch.load(a.init, map_location=dev)["state"])
    print("parameters", sum(p.numel() for p in net.parameters()), flush=True)
    teacher = None
    if a.teacher:                                  # (EMMdecoder nn/model.py, the owner's code: imported from its own directory)
        import importlib.util
        sys.path.insert(0, os.path.dirname(a.teacher.rstrip("/")) + "/..")
        spec = importlib.util.spec_from_file_location("emm_model", os.path.join(os.path.dirname(a.teacher), "..", "model.py"))
        em = importlib.util.module_from_spec(spec); spec.loader.exec_module(em)
        tck = torch.load(a.teacher, map_location=dev)
        teacher = em.Reader(hidden=tck.get("hidden", 256), layers=tck.get("layers", 2)).to(dev)
        teacher.load_state_dict(tck["state"]); teacher.eval().requires_grad_(False)
        print("teacher", a.teacher, sum(p.numel() for p in teacher.parameters()), "parameters", flush=True)
    opt = torch.optim.AdamW(net.parameters(), lr=a.lr, weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, a.lr, total_steps=a.steps, pct_start=0.05)
    ctc = nn.CTCLoss(blank=0, zero_infinity=True)
    best, log, tl, t1 = 9.0, [], 0.0, time.time()
    for step in range(a.steps):
        net.train()
        idx_all = torch.from_numpy(rng.integers(0, len(ytr), (a.batch, a.stream)))
        state = tstate = None
        opt.zero_grad(set_to_none=True)
        lt = 0.0
        for k in range(a.stream):
            idx = idx_all[:, k]
            x = xtr[idx].to(dev).float() / 85.0 - 1.0
            sh = int(rng.integers(-2, 3))
            if sh:
                x = torch.roll(x, sh, dims=2)
            f = float(rng.choice([0.6, 0.75, 0.9, 1.0, 1.0, 1.15, 1.35, 1.6]))
            if abs(f - 1.0) > 0.03:
                x = nn.functional.interpolate(x.transpose(1, 2), size=int(round(x.shape[1] * f)), mode="linear",
                                              align_corners=False).transpose(1, 2)
            if state is not None:
                keep = torch.from_numpy((rng.random(a.batch) >= a.reset).astype(np.float32)).to(dev)
                state = state.detach() * keep[None, :, None]
            logits, state = net(x, state)
            if teacher is not None:
                with torch.no_grad(), torch.autocast(dev.type, dtype=torch.bfloat16, enabled=dev.type == "cuda"):
                    if tstate is not None:
                        tstate = tstate * keep[None, :, None]
                    tl_, tstate = teacher(x, tstate)
                tstate = tstate.float()
                tp = tl_.float().log_softmax(-1)
            lp = logits.log_softmax(-1).transpose(0, 1)
            il = torch.full((a.batch,), lp.shape[0], dtype=torch.long, device=dev)
            loss = ctc(lp, ytr_g[idx].to(dev), il, ltr[idx].to(dev))
            if teacher is not None:
                kl = (tp.exp() * (tp - logits.log_softmax(-1))).sum(-1).mean()
                loss = (1.0 - a.alpha) * loss + a.alpha * kl
            loss = loss / a.stream
            loss.backward()
            lt += float(loss.detach())
        gn = nn.utils.clip_grad_norm_(net.parameters(), 1.0)
        if torch.isfinite(gn):
            opt.step()
        sched.step()
        tl += lt
        if (step + 1) % 100 == 0:
            print(f"step {step + 1}: loss {tl / 100:.3f}  {(time.time() - t1) / 100:.2f} s/step", flush=True)
            tl, t1 = 0.0, time.time()
        if (step + 1) % a.eval_every == 0 or step + 1 == a.steps:
            net.eval()
            errs = chars = 0
            errs_s = chars_s = 0
            with torch.no_grad():
                for b in range(0, len(tva), 400):
                    lg, _ = net(xva[b:b + 400].to(dev))
                    for i, ids in enumerate(lg.argmax(-1).cpu().numpy()):
                        ref = tva[b + i].upper()
                        errs += cer(ref, decode(ids)); chars += max(len(ref), 1)
                # streaming: chains of 6 chunks, the state carried, chunks 2..6 scored
                n = 6; g = len(tva) // n; st = None
                xv = xva[:g * n].view(g, n, xva.shape[1], xva.shape[2])
                for k in range(n):
                    lg, st = net(xv[:, k].to(dev), st)
                    if k == 0:
                        continue
                    for i, ids in enumerate(lg.argmax(-1).cpu().numpy()):
                        ref = tva[i * n + k].upper()
                        errs_s += cer(ref, decode(ids)); chars_s += max(len(ref), 1)
            c, cs = errs / chars, errs_s / chars_s
            log.append(dict(step=step + 1, cer=c, cer_stream=cs, t=time.time() - t0))
            print(f"eval step {step + 1}: CER {100 * c:.1f} %, streaming {100 * cs:.1f} %", flush=True)
            ck = {"state": net.state_dict(), "cfg": net.cfg, "step": step + 1, "cer_stream": cs}
            torch.save(ck, f"{a.out}/last.pt")
            if cs < best:
                best = cs
                torch.save(ck, f"{a.out}/student.pt")
            json.dump(log, open(f"{a.out}/log.json", "w"), indent=1)
    print(f"best streaming CER {100 * best:.1f} %")


if __name__ == "__main__":
    main()
