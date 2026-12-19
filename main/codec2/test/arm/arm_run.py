#!/usr/bin/env python3
"""The FreeDV reference cases on the emulated target (docs/FREEDV.md "Reference comparison", "CPU"): runs the harness image
(main/codec2/test/arm/arm_main.c, built by its Makefile with the firmware's flags) under Unicorn (Cortex-A9 model, svc705-tools:1)
on every case of build/c2ref/cases/LIST and writes cases/<case>/arm.{out,log,txt} in the formats of upstream freedv_tx / freedv_rx,
so ref_cmp.sh compares them with upstream like the host variants. Also the CPU and memory figures: build/c2ref/arm_perf.txt.

    python3 main/codec2/test/arm/arm_run.py [case ...]        (ARM_RUNFAST=0: FPSCR FZ / DN off; default on = as the firmware)

Instructions are counted in slices of SLICE (exact to the slice) between two frame_mark() calls = one freedv_rx / freedv_tx call
each. Time = instructions x 2 cycles at 384 MHz (192 MIPS), the project's convention for the A9 (main/digi/INTEGRATION.md 4, the
fw rig's CYC_PER_INSN = 2): an estimate, not a measurement on the radio."""
import os, struct, sys, time
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UcError
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_CPSR, UC_CPU_ARM_CORTEX_A9

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))
B = os.path.join(ROOT, "build", "c2ref")
SLICE = 1000
MIPS = 192.0
IN_ADDR, OUT_ADDR, FR_ADDR = 0x20600000, 0x20780000, 0x20900000
MODES = {"700D": 0, "700E": 1, "1600": 2}
FREC = struct.Struct("<9i3f")


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def ratio(a, b):
    if b == 0:
        return " -nan"
    return "%5.4f" % f32(f32(float(a)) / f32(float(b)))


def run(img, sym, name, d, mode, opts, runfast, prof=None):
    data = open(os.path.join(B, "cases", name, "in.raw"), "rb").read()
    n_in = len(data) // 2
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
    uc.mem_map(0x20000000, 0x00A00000)
    uc.mem_write(0x20100000, img)
    uc.mem_write(IN_ADDR, data)
    tf = 1 if "--testframes" in opts else 0
    clip = int(opts[opts.index("--clip") + 1]) if "--clip" in opts else 0
    job = struct.pack("<8I", 1 if d == "tx" else 0, MODES[mode], tf, clip, 1, 400, n_in, runfast)
    uc.mem_write(sym["job"], job)
    marks = []
    st = {"slices": 0}
    uc.hook_add(UC_HOOK_CODE, lambda u, a, s, x: marks.append(st["slices"]), begin=sym["frame_mark"], end=sym["frame_mark"])
    pc, done = sym["_start"], sym["done"]
    while True:
        try:
            uc.emu_start(pc, 0xFFFFFFF0, count=SLICE)
        except UcError as e:
            raise SystemExit("%s: emulation fault at pc=%#x: %s" % (name, uc.reg_read(UC_ARM_REG_PC), e))
        st["slices"] += 1
        if prof is not None: prof.append(uc.reg_read(UC_ARM_REG_PC))
        pc = uc.reg_read(UC_ARM_REG_PC)
        if done <= pc < done + 8:
            break
        if uc.reg_read(UC_ARM_REG_CPSR) & 0x20:
            pc |= 1
        if st["slices"] > 3000000:
            raise SystemExit("%s: gave up" % name)
    raw = bytes(uc.mem_read(sym["job"], 8 * 4 + 9 * 4 + 256 + 96))
    (n_out, frames, heap_peak, stack_peak, txt_n, rc, heap_arena, allocs, fails) = struct.unpack_from("<9I", raw, 32)
    txt = raw[68:68 + txt_n]
    fail = raw[68 + 256:].split(b"\0")[0].decode()
    if rc:
        raise SystemExit("%s: harness rc %d %s" % (name, rc, fail))
    out = bytes(uc.mem_read(OUT_ADDR, n_out * 2))
    c = os.path.join(B, "cases", name)
    open(os.path.join(c, "arm.out"), "wb").write(out)
    open(os.path.join(c, "arm.txt"), "wb").write(txt)
    log = []
    last = None
    if d == "rx":
        for i in range(frames):
            r = FREC.unpack(bytes(uc.mem_read(FR_ADDR + i * FREC.size, FREC.size)))
            sync, nin, errs, bits, errs_c, bits_c, pk, pke, rxs, snr, clk, foff = r
            log.append("frame: %d  sync: %d  nin: %d snr: %3.2f dB  bit errors: %d clock_off: %6.2f foff: %5.2f" %
                       (i + 1, sync, nin, snr, errs, clk, foff))
            last = r
        log.append("frames decoded: %d  output speech samples: %d" % (frames, n_out))
        if tf and last:
            sync, nin, errs, bits, errs_c, bits_c, pk, pke = last[:8]
            log.append("BER......: %s  Tbits: %8d  Terrs: %8d" % (ratio(errs, bits), bits, errs))
            if mode in ("700D", "700E"):
                log.append("Coded BER: %s  Tbits: %8d  Terrs: %8d" % (ratio(errs_c, bits_c), bits_c, errs_c))
                log.append("Coded PER: %s  Tpkts: %8d  Tpers: %8d" % (ratio(pke, pk), pk, pke))
    open(os.path.join(c, "arm.log"), "w").write("".join(l + "\n" for l in log))
    per = [(marks[i + 1] - marks[i]) * SLICE for i in range(len(marks) - 1)]
    return dict(frames=frames, per=per, heap=heap_peak, arena=heap_arena, stack=stack_peak, allocs=allocs, fails=fails, n_in=n_in)


def main():
    img = open(os.path.join(B, "arm", "fdv_arm.bin"), "rb").read()
    sym = {}
    for line in open(os.path.join(B, "arm", "fdv_arm.sym")):
        p = line.split()
        if len(p) == 3:
            sym[p[2]] = int(p[0], 16)
    runfast = int(os.environ.get("ARM_RUNFAST", "1"))
    want = set(sys.argv[1:])
    lines = []
    for l in open(os.path.join(B, "cases", "LIST")):
        p = l.split()
        name, d, mode, opts = p[0], p[1], p[2], p[3:]
        if want and name not in want:
            continue
        t0 = time.time()
        prof = [] if os.environ.get("ARM_PROF") else None
        r = run(img, sym, name, d, mode, [o for o in opts if o != "-"], runfast, prof)
        per = r["per"]
        secs = r["n_in"] / 8000.0
        tot = sum(per)
        cpu = tot / MIPS / 1e6 / secs * 100.0 if secs else 0
        s = ("%-18s %s frames %4d  insn/frame avg %8d max %8d  = %6.2f ms avg %6.2f ms max at 192 MIPS  CPU %5.1f %% of real time  "
             "heap peak %7d  stack peak %6d  allocs %d fails %d  (%.0f s)" %
             (name, mode, r["frames"], tot // max(len(per), 1), max(per) if per else 0, tot / max(len(per), 1) / MIPS / 1e3,
              (max(per) if per else 0) / MIPS / 1e3, cpu, r["heap"], r["stack"], r["allocs"], r["fails"], time.time() - t0))
        print(s, flush=True)
        if os.environ.get("ARM_FRAMES"): print("   per frame ms: " + " ".join("%.1f" % (x / MIPS / 1e3) for x in per), flush=True)
        lines.append(s)
        if prof:                                    # ARM_PROF=1: where the slices ended, by function (top 15)
            import bisect
            fa = sorted((a, n) for n, a in sym.items() if 0x20100000 <= a < 0x20300000)
            keys = [a for a, n in fa]; h = {}
            for pc in prof:
                i = bisect.bisect_right(keys, pc & ~1) - 1; fn = fa[i][1] if i >= 0 else "?"; h[fn] = h.get(fn, 0) + 1
            for fn, k in sorted(h.items(), key=lambda x: -x[1])[:15]: print("   %5.1f %%  %s" % (k * 100.0 / len(prof), fn))
    open(os.path.join(B, "arm_perf.txt"), "w").write("".join(l + "\n" for l in lines))


if __name__ == "__main__":
    main()
