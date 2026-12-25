#!/usr/bin/env python3
"""open705 - decode on the emulated Cortex-A9 with the harness image (tools/rade/arm/harness.c), the exact target code (NEON kernels,
the firmware's flags; docs/FREEDV_RADE.md phase 2 quality check):
    decode.py <image dir> <in.iq> <out.s16> <out_feat.f32>     RX: complex float32 IQ at 8 kS/s -> rade_rx -> features -> FARGAN
    decode.py <image dir> <in.f32> <out.s16> <out_feat.f32>    the vocoder alone: features (36 floats a frame) -> FARGAN
    decode.py <image dir> <in.s16> <out.iq> <out_feat.f32>     TX: speech int16 16 kS/s -> LPCNet features -> rade_tx -> IQ (+ EOO)
Speech out: int16 at 16 kS/s.  (Docker only: tools/rade/arm.sh decode, tools/rade/quality.sh)"""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run as R

B, src, out, feat = sys.argv[1:5]
img = open(B + "/rade_arm.bin", "rb").read(); sym = R.load_sym(B + "/rade_arm.sym")
data = open(src, "rb").read()
d, n, per = (2, len(data) // 4, 100.0 * 36) if src.endswith(".f32") else (1, len(data) // 2, 16000.0) if src.endswith(".s16") else (0, len(data) // 8, 8000.0)
if len(data) > R.OUT_ADDR - R.IN_ADDR: raise SystemExit("input too long")
t0 = time.time()
r = R.run(img, sym, d, data, n, 200000, 0)
open(out, "wb").write(r["out"])
open(feat, "wb").write(r["feat"].tobytes())
tot = sum(sum(v) for v in r["per"].values())
print("%s: %.1f s of signal, %d feature frames, %d speech samples, rx calls %d (in sync %d), %.1f M insn a second of signal, %.0f s"
      % (os.path.basename(src), n / per, r["n_feat"], r["n_out"], r["rx_calls"], r["sync"], tot / (n / per) / 1e6, time.time() - t0))
