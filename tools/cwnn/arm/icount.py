#!/usr/bin/env python3
"""Instruction count of the neural CW reader on an emulated Cortex-A9 (Unicorn, svc705-tools:1), built with the
firmware's flags (tools/cwnn/arm/build.sh). Counts the instructions between the two icount_mark() calls of
arm_main.c (the whole stream fed as the firmware does it) in slices (exact to SLICE).

    python3 icount.py cwnn_arm.bin cwnn_arm.sym audio.s16 [max_stations] [flags]

Time: Unicorn executes, it does not time. The report turns instructions into a CPU share with the project's
convention (main/digi/tools/icount.py): 2 cycles per instruction at 384 MHz = 192 M instructions a second - an
estimate, not a measurement on the radio (NEON loads / multiply latencies and cache misses are not modelled).
"""
import bisect
import struct
import sys
import time

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UcError
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_CPSR, UC_CPU_ARM_CORTEX_A9

SLICE = 20000
MIPS = 192.0


def main():
    binf, symf, audf = sys.argv[1:4]
    max_st = int(sys.argv[4]) if len(sys.argv) > 4 else 2
    flags = int(sys.argv[5]) if len(sys.argv) > 5 else 0
    sym = {}
    for line in open(symf):
        p = line.split()
        if len(p) == 3:
            sym[p[2]] = int(p[0], 16)
    img = open(binf, "rb").read()
    aud = open(audf, "rb").read()
    if len(aud) > 0x200000:
        aud = aud[:0x200000]
    n = len(aud) // 2
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
    uc.mem_map(0x20000000, 0x00A00000)
    uc.mem_write(0x20100000, img)
    uc.mem_write(0x20700000, aud)
    ja = sym["icount_job"]
    uc.mem_write(ja, struct.pack("<III", n, max_st, flags))
    st = {"slices": 0, "marks": []}
    pcs = {}
    trace = []
    uc.hook_add(UC_HOOK_CODE, lambda u, a, s, d: st["marks"].append(st["slices"]), begin=sym["icount_mark"], end=sym["icount_mark"])
    calls = []
    uc.hook_add(UC_HOOK_CODE, lambda u, a, s, d: calls.append(st["slices"]), begin=sym["icount_call"], end=sym["icount_call"])
    done, pc, t0 = sym["done"], sym["_start"], time.time()
    while True:
        try:
            uc.emu_start(pc, 0xFFFFFFF0, count=SLICE)
        except UcError as e:
            raise SystemExit("emulation fault at pc=%#x after %d slices: %s" % (uc.reg_read(UC_ARM_REG_PC), st["slices"], e))
        st["slices"] += 1
        pc = uc.reg_read(UC_ARM_REG_PC)
        pcs[pc] = pcs.get(pc, 0) + 1
        trace.append(pc)
        if pc == done:
            break
        if uc.reg_read(UC_ARM_REG_CPSR) & 0x20:
            pc |= 1
    raw = bytes(uc.mem_read(ja, 32 + 2048))
    _, _, _, results, stations, net_frames, frames, mem = struct.unpack("<8I", raw[:32])
    text = raw[32:].split(b"\0")[0].decode("ascii", "replace")
    m = st["marks"]
    ins = (m[1] - m[0]) * SLICE if len(m) >= 2 else 0
    secs = n / 8000.0
    print("audio %.1f s, %u frames, %u network frames (%.2f stations on average), %u stations, %u results, memory %u bytes"
          % (secs, frames, net_frames, net_frames / max(frames, 1), stations, results, mem))
    print("instructions %.1f M = %.2f M/s of audio = %.1f %% of the A9 at %.0f MIPS (2 cycles / instruction, 384 MHz); "
          "per network frame %.0f k (all included)" % (ins / 1e6, ins / 1e6 / secs, 100.0 * ins / 1e6 / secs / MIPS, MIPS,
                                                        ins / 1e3 / max(net_frames, 1)))
    print("text:", text[:300])
    mx = max((calls[i + 1] - calls[i] for i in range(0, len(calls) - 1, 2)), default=0)
    if mx:
        i0 = max(range(0, len(calls) - 1, 2), key=lambda i: calls[i + 1] - calls[i])
        seg = {}
        for p in trace[calls[i0]:calls[i0 + 1]]:
            k = bisect.bisect_right([a for a, _ in sorted((a, nm) for nm, a in sym.items() if 0x20100000 <= a < 0x20300000)], p & ~1) - 1
            seg[k] = seg.get(k, 0) + 1
        fl = sorted((a, nm) for nm, a in sym.items() if 0x20100000 <= a < 0x20300000)
        print("the longest call (from %.1f s of audio):" % (calls[i0] * 0), ", ".join("%s %d" % (fl[k][1], c) for k, c in sorted(seg.items(), key=lambda x: -x[1])[:8]))
    print("cwnn_step calls %d, the longest %d slices = %.1f M instructions (%.0f ms at %.0f MIPS)" % (len(calls) // 2, mx, mx * SLICE / 1e6, mx * SLICE / MIPS / 1e3, MIPS))
    funcs = sorted((a, nm) for nm, a in sym.items() if 0x20100000 <= a < 0x20300000)

    prof = {}
    keys = [a for a, _ in funcs]
    for p, c in pcs.items():
        k = bisect.bisect_right(keys, p & ~1) - 1
        if k >= 0:
            prof[funcs[k][1]] = prof.get(funcs[k][1], 0) + c
    tot = sum(prof.values()) or 1
    print("profile (share of %d slice-end samples):" % tot, ", ".join("%s %.0f%%" % (nm, 100.0 * c / tot) for nm, c in sorted(prof.items(), key=lambda x: -x[1])[:12]))
    print("(emulated in %.0f s)" % (time.time() - t0))


if __name__ == "__main__":
    main()
