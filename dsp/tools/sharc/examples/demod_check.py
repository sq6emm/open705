#!/usr/bin/env python3
"""Standalone check of dsp_radio.asm's demodulators on the SHARC model, without QEMU: sharc_run
boots build/dsp_radio_ic553.bin (HLE), its CPU model sends the mode word (--cmds), a complex
tone at OFFSET Hz is fed into DFR_RXIF (SPORT4 A), and the speaker net DAX_DET1 L (SPORT2 B) is
analysed: the strongest audio frequency and how much of the power it holds.

    demod_check.py [--run PATH] [--case MODE:OFFSET:WANT ...]     (run in rza1h-dev)

Exit 1 when a case's strongest frequency is not WANT (+/- 30 Hz) or holds < 50 % of the power.
Default cases: USB +1000 -> 1000, USB +1700 -> 1700, LSB -1200 -> 1200, CW 0 -> 600 (beat note),
CW +200 -> 800, pass-through mode +1000 -> 1000."""
import argparse
import math
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
MODES = {"usb": 0x00, "lsb": 0x01, "cw": 0x02, "cwr": 0x03, "am": 0x0A, "fm": 0x0C, "thru": 0x05}


def build(out):
    src = os.path.join(TREE, "qemu-machine/src")
    subprocess.check_call(["gcc", "-O2", "-w", "-I" + src, "-o", out, os.path.join(HERE, "..", "sharc_run.c"),
                           os.path.join(src, "sharc_core.c"), os.path.join(src, "sharc_iop.c"), "-lm"])


def goertzel(x, hz, fs=48000):
    w = 2 * math.cos(2 * math.pi * hz / fs)
    s1 = s2 = 0.0
    n = len(x)
    for i, v in enumerate(x):
        s = v * (0.5 - 0.5 * math.cos(2 * math.pi * i / n)) + w * s1 - s2
        s2, s1 = s1, s
    return (s1 * s1 + s2 * s2 - w * s1 * s2) / (n * n / 16) / 2      # ~ amplitude^2 / 2 of a sine


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run")
    ap.add_argument("--case", action="append")
    ap.add_argument("--db", type=float, default=-40)
    a = ap.parse_args()
    run = a.run
    if not run:
        run = os.path.join(tempfile.mkdtemp(), "sharc_run")
        build(run)
    img = os.path.join(HERE, "build", "dsp_radio_ic553.bin")
    cases = a.case or ["usb:1000:1000", "usb:1700:1700", "lsb:-1200:1200", "lsb:-500:500", "cw:0:600",
                       "cw:200:800", "cwr:0:600", "thru:1000:1000"]
    bad = 0
    for c in cases:
        mode, off, want = c.split(":")
        off, want = float(off), float(want)
        dump = tempfile.mktemp()
        # the mode word, then AF 255 and squelch open (the defaults are AF 128 / open)
        cmds = "%08x,50000080,01000800" % (0x22000013 | (MODES[mode] << 16))
        # the tone is exp(j 2 pi off t) (sharc_run: L = Q = sin, R = I = cos; off < 0 = below)
        args = [run, "--image", img, "--cpu", "--cmds", cmds, "--tone", "%g:%g" % (off, a.db),
                "--txdump", "5:" + dump, "-n", str(int(245.76e6 * 0.5)), "-q"]
        r = subprocess.run(args, capture_output=True, text=True)
        d = open(dump, "rb").read()
        os.unlink(dump)
        w = struct.unpack("<%di" % (len(d) // 4), d)
        x = [v / 2.0 ** 31 for v in w[0::2]][-9600:]          # L, the last 0.2 s
        tot = sum(v * v for v in x) / max(len(x), 1)
        best = max(((goertzel(x, f), f) for f in range(100, 4001, 10)), default=(0, 0))
        frac = best[0] / tot if tot else 0
        ok = abs(best[1] - want) <= 30 and frac >= 0.5
        bad += not ok
        print("%s %-5s %+6.0f Hz -> strongest %4d Hz, %3.0f %% of %.1f dBFS (want %d)" % (
            "PASS" if ok else "FAIL", mode, off, best[1], 100 * frac, 10 * math.log10(tot + 1e-30), want))
        if r.returncode:
            print(r.stdout[-2000:], r.stderr[-2000:])
    print("RESULT %s" % ("PASS" if not bad else "FAIL"))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
