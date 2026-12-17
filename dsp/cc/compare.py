#!/usr/bin/env python3
"""Run prog.bin in sharc_run, read fir_out / sm_out (addresses from cprog.map) and compare with
the host run (ref.txt): integers bit-exact, floats bit-exact or within 1 ulp of float32."""
import re
import struct
import subprocess
import sys

t, runner = sys.argv[1], sys.argv[2]
sym = {}
for line in open(t + "/cprog.map"):
    n, a, s = line.split()
    sym[n] = (int(a, 16), int(s))
lst = [line.split()[0] for line in open(t + "/prog.lst")]
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "sharc"))
import sasm
asm = sasm.Asm().run(open(t + "/prog.asm").read(), t)
halt = asm.sym["cc_halt"]
dw = ["%x:%x" % (0xC0000, 2)] + ["%x:%x" % sym[n] for n in ("_fir_out", "_sm_out", "_ex_out")]
out = subprocess.run([runner, "--prog", t + "/prog.bin", "-q", "-n", "20000000", "--stop-pc", hex(halt),
                      "--dw", ",".join(dw)], capture_output=True, text=True).stdout
open(t + "/run.txt", "w").write(out)
mem = {}
for line in out.splitlines():
    m = re.match(r"DW ([0-9a-f]+):(.*)", line)
    if m:
        mem[int(m.group(1), 16)] = [int(x, 16) for x in m.group(2).split()]
ins = re.search(r"(\d+) insns|insns[ =:]+(\d+)", out)
ref = {"fir_out": {}, "sm_out": {}, "ex_out": {}}
for line in open(t + "/ref.txt"):
    f = line.split()
    ref[f[0]][int(f[1])] = int(f[2], 16)
bad = 0
ex = mem.get(0xC0000, [None, None])
ok = ex[0] == 0x1234 and ex[1] == asm.sym["cc_stack_top"]
print("%s main returned %s, I7 after return %s (want 00001234, %08x)" %
      ("PASS" if ok else "FAIL", *("%08x" % v if v is not None else None for v in ex), asm.sym["cc_stack_top"]))
bad += not ok
got = mem.get(sym["_sm_out"][0], [])
nb = sum(1 for k, v in ref["sm_out"].items() if k >= len(got) or got[k] != v)
print("%s state machine / integer: %d of %d words identical to the host" %
      ("PASS" if nb == 0 else "FAIL", len(ref["sm_out"]) - nb, len(ref["sm_out"])))
print("     sm_out = " + " ".join("%08x" % v for v in got))
bad += nb != 0
got = mem.get(sym["_ex_out"][0], [])
diff = [k for k, v in ref["ex_out"].items() if k >= len(got) or got[k] != v]
print("%s other constructs: %d of %d words identical to the host%s" %
      ("PASS" if not diff else "FAIL", len(ref["ex_out"]) - len(diff), len(ref["ex_out"]),
       "".join(" [%d: got %08x want %08x]" % (k, got[k], ref["ex_out"][k]) for k in diff[:8])))
bad += bool(diff)
got = mem.get(sym["_fir_out"][0], [])
exact = ulp1 = worse = 0
maxerr = 0.0
for k, v in ref["fir_out"].items():
    g = got[k] if k < len(got) else None
    if g == v:
        exact += 1
        continue
    fg, fv = (struct.unpack("<f", struct.pack("<I", x))[0] for x in (g or 0, v))
    maxerr = max(maxerr, abs(fg - fv))
    if g is not None and abs(g - v) <= 1:
        ulp1 += 1
    else:
        worse += 1
print("%s FIR: %d samples, %d bit-exact, %d within 1 ulp, %d worse (max abs error %g)" %
      ("PASS" if worse == 0 else "FAIL", len(ref["fir_out"]), exact, ulp1, worse, maxerr))
print("     fir_out[0..9] = " + " ".join("%g" % struct.unpack("<f", struct.pack("<I", x))[0] for x in got[:10]))
bad += worse != 0
tail = [l for l in out.splitlines() if not l.startswith("DW")][-6:]
print("     runner: " + " | ".join(tail)[:400])
print("RESULT %s" % ("PASS" if bad == 0 else "FAIL"))
sys.exit(1 if bad else 0)
