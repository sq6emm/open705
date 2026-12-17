#!/usr/bin/env python3
"""Checks of the tone module (src/tone.inc) in the standalone runner: the FM receiver's class-A status word and the capability bit.

    tonecheck.py [--group GROUP] [--image dsp_rx_ic553.bin] [--trximage dsp_trx_ic553.bin] [--run RUNNER]      (run in rza1h-dev, see check.sh)

What ICOM does (src/tone.inc head; ICOM_FINDINGS.md 10.5): every 24 blocks = 96 frames the FM demodulator publishes
min(|v| x 765.11, 255) in bits 7..0 of the class-A word 0xA00000vv and counts it up; v = the demodulator's instantaneous frequency
in rad / sample (765.11 = 48000 / (2 pi x 9.98): one count = 10 Hz). The module writes the same word into DM(LK_CLA) (0xB210B) and its counter
into DM(LK_CLASEQ) (0xB210C); sending it to the CPU is the link package's job, so the checks read both words with the runner's --dw option.

Groups (one summary line each in check.sh):
  classa   a complex tone at a fixed offset on DFR_RXIF in FM: the word = 0xA0000000 | |offset| / 10 Hz (clipped at 255), the counter runs
           once per 96 frames; no word in SSB / AM; both variants (dsp_rx: the radio candidate, and dsp_trx)
  cap      the reply to 7E 00 carries capability bit 5 (tone module) in both variants
(The hook leaves F0 unchanged: the speaker audio of dsp_rx in FM / USB / AM is bit-identical to the build before this module, checked once by hand
against the previous image, 51026 words each.)
Exit 1 when a check fails."""
import argparse
import math
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(HERE)
OUT = os.path.join(os.path.dirname(TREE), "out", "ifdsp")
RUNNER = os.path.join(OUT, "sharc_run_iq")
IMAGE = os.path.join(OUT, "rx", "dsp_rx_ic553.bin")
TRXIMAGE = os.path.join(OUT, "rx", "dsp_trx_ic553.bin")
CLA, CLASEQ = 0xB210B, 0xB210C
COUNT = {"pass": 0, "fail": 0}


def check(ok, name, detail):
    COUNT["pass" if ok else "fail"] += 1
    print("%s %s: %s" % ("PASS" if ok else "FAIL", name, detail))
    sys.stdout.flush()
    return ok


def run(words, iq, secs, image, dw=("%x:2" % CLA,)):
    args = [RUNNER, "--image", image, "--cpu", "-n", str(int(245.76e6 * secs)), "-q", "--iq", iq,
            "--tcmd", ",".join("%g:%08x" % w for w in words), "--dw", ",".join(dw)]
    r = subprocess.run(args, capture_output=True, text=True)
    dws = {int(m.group(1), 16): [int(x, 16) for x in m.group(2).split()] for m in re.finditer(r"^DW ([0-9a-f]+):((?: [0-9a-f]{8})+)", r.stdout, re.M)}
    caps = [int(m.group(1), 16) for m in re.finditer(r"CPU\s+\d+ hsk0=1 mosi ffffffff miso (fe[0-9a-f]{6})", r.stdout)]
    m = re.search(r"CYCLES=(\d+)", r.stdout)
    return dws, caps, int(m.group(1)) if m else 0


def w22(code):
    return 0x22000000 | code << 16 | code << 8 | 0x13


def expect(f):
    return min(int(abs(2 * math.pi * f / 48000.0) * 765.11), 255)


def group_classa():
    # the FM window is +-5 kHz (src/dsp_rx.asm); an offset f of the carrier gives a constant discriminator output
    offs = [0, 1000, -1000, 1500, -2000, 2400, 2550, 3000]
    for name, img in (("dsp_rx", IMAGE), ("dsp_trx", TRXIMAGE)):
        def one(f):
            return run([(200.0, w22(0x0C))], "t:%d:-30" % f, 0.5, img)
        with ThreadPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 1))) as ex:
            res = list(ex.map(one, offs))
        got = [r[0][CLA][0] for r in res]
        ok = all(g >> 8 == 0xA00000 and abs((g & 0xFF) - expect(f)) <= 1 for g, f in zip(got, offs))
        check(ok, "classa", "%s, FM 0C, complex tone at %s Hz: class-A word %s (want 0xA00000 + min(|f| / 10 Hz, 255) = %s +-1) [I 12b76f..12b79d: 765.11, 255, every 24 blocks]" % (
            name, "/".join(str(f) for f in offs), " ".join("%08X" % g for g in got), " ".join("%d" % expect(f) for f in offs)))
        # the counter: one word per 96 frames from the moment FM is selected (200 ms + the link's delay)
        seq = [r[0][CLA][1] for r in res]
        frames = [r[2] / 5120.0 for r in res]
        want = [(fr - 200.0 * 48.0) / 96.0 for fr in frames]
        check(all(abs(s - w) <= 12 for s, w in zip(seq, want)), "classa", "%s: counter LK_CLASEQ %s after %s frames (one per 96 frames since the mode word: %s +-12)" % (
            name, "/".join(str(s) for s in seq), "/".join("%.0f" % f for f in frames), "/".join("%.0f" % w for w in want)))
    # not in SSB or AM: the word stays at its initial value and the counter at 0
    for name, code, spec in (("USB", 0x00, "t:1000:-30"), ("AM", 0x0A, "am:-30:400:0.5"), ("CW", 0x02, "t:700:-30")):
        d, _, _ = run([(200.0, w22(code))], spec, 0.4, IMAGE)
        check(d[CLA] == [0xA0000000, 0], "classa", "%s: class-A word %08X, counter %d (only the FM demodulator writes it)" % (name, d[CLA][0], d[CLA][1]))


def group_cap():
    for name, img in (("dsp_rx", IMAGE), ("dsp_trx", TRXIMAGE)):
        _, caps, _ = run([(200.0, 0x7E000000)], "t:1000:-40", 0.4, img)
        check(bool(caps) and caps[-1] & 0x20 != 0 and (caps[-1] >> 16 & 0xFF) == 0x4F, "cap", "%s: 7E000000 -> %s (capability bit 5 = tone module present)" % (
            name, "%08X" % caps[-1] if caps else "no reply"))


GROUPS = {"classa": group_classa, "cap": group_cap}


def main():
    global RUNNER, IMAGE, TRXIMAGE
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", default="all", choices=list(GROUPS) + ["all"])
    ap.add_argument("--image")
    ap.add_argument("--trximage")
    ap.add_argument("--run")
    a = ap.parse_args()
    if a.image:
        IMAGE = a.image
    if a.trximage:
        TRXIMAGE = a.trximage
    if a.run:
        RUNNER = a.run
    rc = 0
    for g in ([a.group] if a.group != "all" else list(GROUPS)):
        COUNT["pass"] = COUNT["fail"] = 0
        GROUPS[g]()
        print("RESULT %s %s (%d pass, %d fail)" % (g, "PASS" if not COUNT["fail"] else "FAIL", COUNT["pass"], COUNT["fail"]))
        rc |= 1 if COUNT["fail"] else 0
    sys.exit(rc)


if __name__ == "__main__":
    main()
