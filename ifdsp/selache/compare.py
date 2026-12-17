#!/usr/bin/env python3
"""Run prog.bin (sel2sht.py) in sharc_run, read fir_out / sm_out / ex_out (sparse: every 4th word)
and compare with the host run (ref.txt). Same criteria as ifdsp/cc/compare.py.
    compare.py DIR RUNNER"""
import re
import struct
import subprocess
import sys

t, runner = sys.argv[1], sys.argv[2]
sym = {}
for line in open(t + "/prog.map"):
    ad, n = line.split()
    sym[n] = int(ad, 16)
want = {"fir_out.": 64, "sm_out.": 16, "ex_out.": 40}
dw = ["c0000:2"] + ["%x:%x" % (sym[n], 4 * k) for n, k in want.items()]
cmd = [runner, "--prog", t + "/prog.bin", "-q", "-n", "20000000", "--stop-pc", hex(sym["cc_halt"]), "--dw", ",".join(dw)]
out = subprocess.run(cmd + sys.argv[3:], capture_output=True, text=True)
out = out.stdout + out.stderr
open(t + "/run.txt", "w").write(out)
mem = {}
for line in out.splitlines():
    m = re.match(r"DW ([0-9a-f]+):(.*)", line)
    if m:
        mem[int(m.group(1), 16)] = [int(x, 16) for x in m.group(2).split()]
ref = {"fir_out": {}, "sm_out": {}, "ex_out": {}}
for line in open(t + "/ref.txt"):
    f = line.split()
    ref[f[0]][int(f[1])] = int(f[2], 16)
bad = 0
ex = mem.get(0xC0000, [None, None])
ok = ex[0] == 0x1234
print("%s main returned %s, I7 after return %s" % ("PASS" if ok else "FAIL", *("%08x" % v if v is not None else None for v in ex)))
bad += not ok
for name, title in (("sm_out", "state machine / integer"), ("ex_out", "other constructs"), ("fir_out", "FIR (bit-exact)")):
    got = mem.get(sym[name + "."], [])[::4]
    diff = [k for k, v in ref[name].items() if k >= len(got) or got[k] != v]
    print("%s %s: %d of %d words identical to the host%s" %
          ("PASS" if not diff else "FAIL", title, len(ref[name]) - len(diff), len(ref[name]),
           "".join(" [%d: got %s want %08x]" % (k, "%08x" % got[k] if k < len(got) else None, ref[name][k]) for k in diff[:6])))
    bad += bool(diff)
got = mem.get(sym["fir_out."], [])[::4]
print("     fir_out[0..9] = " + " ".join("%g" % struct.unpack("<f", struct.pack("<I", x))[0] for x in got[:10]))
tail = [l for l in out.splitlines() if not l.startswith("DW")][-8:]
print("     runner: " + " | ".join(tail)[:600])
print("RESULT %s" % ("PASS" if bad == 0 else "FAIL"))
sys.exit(1 if bad else 0)
