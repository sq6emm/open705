#!/usr/bin/env python3
"""Run one step of an FPGA/DSP probe in the emulator and show what the console would show, the
model's event trace and its verdict - the dry run of a hardware session.
    python3 emu/dspfpga/run_probe.py fpga_cfg 2        (in the tools container, after scripts/build.sh)
    python3 emu/dspfpga/run_probe.py dsp_boot 1 [options] [skip]
The confirmation words are typed automatically; the hold phase is ended with `q` after its first report.
IC553_IMAGE=<2 MiB dump> uses that file instead of the content decoded from inputs/705E140.dat."""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig

name, step = sys.argv[1], int(sys.argv[2], 0)
opts = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0
a3 = int(sys.argv[4], 0) if len(sys.argv) > 4 else 0
t0 = time.time()
rig.build()
s = rig.Session(); s.load(name)
ans = [("Type PWRS", b"PWRS\r")] if step else []
if step >= 2 and name == "fpga_cfg": ans.append(("Type FPGA", b"FPGA\r"))
if step and name == "dsp_boot": ans.append(("Type DSP", b"DSP\r"))
hold = step >= (2 if name == "fpga_cfg" else 1) and not opts & 2
print(s.go((step, 0, opts, a3), ans, keys_at=("hold: PWRS=on", b"q") if hold else None))
print("---- model trace")
for e in s.board.trace: print("  %-8s %s" % e)
print("---- verdict: violations %r / %r; IC553 commands %s; pins idle %r; watchdog max gap %.1f ms; rails on for %.3f s (virtual); host %.1f s"
      % (s.board.violations, s.m.violations, sorted({"%02x" % c[0] for c in s.board.flash.cmds}), s.pins_idle(), s.board.wdt["gap"] * 1000, s.board.max_rails_s, time.time() - t0))
