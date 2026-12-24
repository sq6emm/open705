#!/usr/bin/env python3
"""RADE on the emulated Cortex-A9 (docs/FREEDV_RADE.md): runs the harness image (tools/rade/arm/harness.c) under Unicorn
(svc705-tools:1, via tools/rade/arm.sh run) on the host reference vectors and prints, per stage, instructions per call and the CPU
share of real time at the project's convention of 2 cycles an instruction at 384 MHz = 192 MIPS (main/digi/INTEGRATION.md 4).
QEMU / Unicorn is NOT cycle-accurate: no caches, no memory wait states, no NEON pipeline model. The instruction counts are exact
(to SLICE per mark); the time is an estimate whose real value comes from the benchmark on the radio (`fdv bench`).

    run.py [--v 1|2] [--dir rx|tx|both] [--secs S] [--slice N]
Also a functional check: the features / speech / IQ against the host build of the same upstream code (tolerance, not bit-exact:
the host uses SSE / AVX kernels and glibc's maths, the target NEON and our libm)."""
import argparse, array, math, os, struct, sys, time
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UcError
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_CPSR, UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_SP, UC_CPU_ARM_CORTEX_A9

MIPS = 192.0
PROF = None
IN_ADDR, OUT_ADDR, FEAT_ADDR = 0x22000000, 0x23000000, 0x23800000
NAMES = {1: "modem + neural codec (rade_rx / rade_tx call)", 2: "vocoder frame (FARGAN synth / LPCNet analysis, 10 ms)",
         3: "FARGAN priming (once)"}


def load_sym(p):
    sym = {}
    for line in open(p):
        f = line.split()
        if len(f) >= 3:
            sym[f[-1]] = int(f[0], 16)
    return sym


def f32s(b):
    a = array.array("f"); a.frombytes(b[:len(b) // 4 * 4]); return a


def s16s(b):
    a = array.array("h"); a.frombytes(b[:len(b) // 2 * 2]); return a


def snr_db(ref, x):
    n = min(len(ref), len(x))
    if n == 0: return float("nan"), 0
    e = sum((ref[i] - x[i]) ** 2 for i in range(n)); s = sum(ref[i] ** 2 for i in range(n))
    return (99.0 if e == 0 else 10 * math.log10(s / e)) if s else float("nan"), n


def run(img, sym, d, inp, n_in, slice_n, fmax):
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
    uc.mem_map(0x20000000, 0x04000000)
    uc.mem_write(0x20100000, img)
    uc.mem_write(IN_ADDR, inp)
    uc.mem_write(sym["job"], struct.pack("<4I", d, n_in, 1, fmax))
    marks = []
    st = {"s": 0}
    uc.hook_add(UC_HOOK_CODE, lambda u, a, s, x: marks.append((st["s"], u.reg_read(UC_ARM_REG_R0))), begin=sym["stage"], end=sym["stage"])
    pc, done = sym["_start"], sym["done"]
    while True:
        try:
            uc.emu_start(pc, 0xFFFFFFF0, count=slice_n)
        except UcError as e:
            raise SystemExit("emulation fault at pc=%#x lr=%#x sp=%#x last slice start %#x (%d marks): %s" % (uc.reg_read(UC_ARM_REG_PC), uc.reg_read(UC_ARM_REG_LR), uc.reg_read(UC_ARM_REG_SP), pc, len(marks), e))
        st["s"] += 1
        if PROF is not None: PROF.append((uc.reg_read(UC_ARM_REG_PC), marks[-1][1] if marks else 0))
        pc = uc.reg_read(UC_ARM_REG_PC)
        if done <= pc < done + 8: break
        if uc.reg_read(UC_ARM_REG_CPSR) & 0x20: pc |= 1
    raw = bytes(uc.mem_read(sym["job"], 4 * 13 + 4 + 96))
    (n_out, n_feat, rx_calls, rx_valid, sync_calls, heap_peak, stack_peak, rc, state_bytes) = struct.unpack_from("<9I", raw, 16)
    snr = struct.unpack_from("<f", raw, 52)[0]
    if rc: raise SystemExit("harness rc %d %s" % (rc, raw[56:].split(b"\0")[0].decode()))
    per = {}
    for i in range(1, len(marks)):
        per.setdefault(marks[i][1], []).append((marks[i][0] - marks[i - 1][0]) * slice_n)
    feat = f32s(bytes(uc.mem_read(FEAT_ADDR, n_feat * 36 * 4)))
    out = bytes(uc.mem_read(OUT_ADDR, n_out * (2 if d == 0 else 8)))
    return dict(per=per, n_out=n_out, n_feat=n_feat, rx_calls=rx_calls, rx_valid=rx_valid, sync=sync_calls, heap=heap_peak,
                stack=stack_peak, state=state_bytes, feat=feat, out=out)


def profile(sym, top=25):
    """--prof: where the slices ended, by function (the PC sampled every SLICE instructions)"""
    import bisect
    if not PROF: return
    fa = sorted((a, n) for n, a in sym.items() if 0x20100000 <= a < 0x21900000)
    keys = [a for a, n in fa]; h = {}
    for pc, _ in PROF:
        i = bisect.bisect_right(keys, pc & ~1) - 1; fn = fa[i][1] if i >= 0 else "?"; h[fn] = h.get(fn, 0) + 1
    for fn, k in sorted(h.items(), key=lambda x: -x[1])[:top]: print("   %5.1f %%  %s" % (k * 100.0 / len(PROF), fn))
    del PROF[:]


def report(tag, r, secs):
    tot = 0
    print("%s: %.2f s of signal" % (tag, secs))
    for k in sorted(r["per"]):
        v = r["per"][k]; s = sum(v); tot += s
        print("  stage %d %-55s calls %5d  insn/call avg %9d max %9d  = %7.2f ms avg at 192 MIPS  %6.1f %% of real time"
              % (k, NAMES.get(k, "?"), len(v), s // len(v), max(v), s / len(v) / MIPS / 1e3, s / MIPS / 1e6 / secs * 100))
    if 1 in r["per"]: print("  stage 1 per call, M insn: " + " ".join("%.1f" % (x / 1e6) for x in r["per"][1]))
    print("  TOTAL %.1f M insn per second of signal = %.1f %% of the A9 at 2 cycles / insn (384 MHz); heap peak %d B, stack peak %d B, state %d B"
          % (tot / secs / 1e6, tot / MIPS / 1e6 / secs * 100, r["heap"], r["stack"], r["state"]))
    return tot / MIPS / 1e6 / secs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--v", default="1"); ap.add_argument("--dir", default="both")
    ap.add_argument("--secs", type=float, default=3.0); ap.add_argument("--slice", type=int, default=2000); ap.add_argument("--prof", action="store_true"); ap.add_argument("--tag", default="")
    a = ap.parse_args()
    global PROF
    if a.prof: PROF = []
    B = "/out/v%s%s" % (a.v, a.tag)
    img = open(B + "/rade_arm.bin", "rb").read(); sym = load_sym(B + "/rade_arm.sym")
    print("image %s: %d bytes (all weight tables of V%s, float + int8, + FARGAN / LPCNet)" % (B, len(img), a.v))
    if a.dir in ("rx", "both"):
        iq = open("/ref/tx%s.iq" % a.v, "rb").read()
        n = min(len(iq) // 8, int(a.secs * 8000))
        t0 = time.time(); r = run(img, sym, 0, iq[:n * 8], n, a.slice, 0)
        report("RADE V%s RX (IQ -> rade_rx -> FARGAN)" % a.v, r, n / 8000.0); profile(sym)
        print("  rx calls %d, in sync %d, valid outputs %d, feature frames %d, speech samples %d  (%.0f s emulation)"
              % (r["rx_calls"], r["sync"], r["rx_valid"], r["n_feat"], r["n_out"], time.time() - t0))
        hf = f32s(open("/ref/feat_rx%s.f32" % a.v, "rb").read()); hs = s16s(open("/ref/out%s.s16" % a.v, "rb").read())
        fs, fn = snr_db(hf, r["feat"]); ss, sn = snr_db(hs, s16s(r["out"]))
        print("  vs host: features SNR %.1f dB over %d values; speech SNR %.1f dB over %d samples" % (fs, fn, ss, sn))
    if a.dir in ("tx", "both"):
        sp = open("/ref/in16k.s16", "rb").read()
        n = min(len(sp) // 2, int(a.secs * 16000))
        t0 = time.time(); r = run(img, sym, 1, sp[:n * 2], n, a.slice, 0)
        report("RADE V%s TX (speech -> LPCNet features -> rade_tx)" % a.v, r, n / 16000.0); profile(sym)
        hf = f32s(open("/ref/feat_in.f32", "rb").read()); hq = f32s(open("/ref/tx%s.iq" % a.v, "rb").read())
        fs, fn = snr_db(hf, r["feat"]); qs, qn = snr_db(hq, f32s(r["out"])[: -2 * 0 or None])
        print("  feature frames %d, IQ samples %d (%.0f s emulation)" % (r["n_feat"], r["n_out"], time.time() - t0))
        print("  vs host: features SNR %.1f dB over %d values; modem IQ SNR %.1f dB over %d values (the host's run continues past our end: compared up to ours, EOO excluded by length)" % (fs, fn, qs, qn))


if __name__ == "__main__":
    main()
