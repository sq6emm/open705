#!/usr/bin/env python3
"""RDS through our IF-DSP program in WFM (20261218; FPGA OWN19 puts the RDS baseband on DFR_RXIF in WFM, fpga/rtl/wfm_rx.v).

    rdscheck.py --group GROUP [--image IMG] [--run RUNNER]       (run in rza1h-dev, see check.sh)

The FPGA's part is checked bit-exact against its model in fpga/sim (test_chains.py wfm_rds, test_rds.py). Here: what the IF-DSP does
with that signal. This script makes an RDS baseband as the FPGA delivers it (57 kHz at 0 Hz, 48 kS/s complex, -28 dBFS = 3 kHz
injection, a carrier phase, 0.2 Hz frequency error, noise) with its OWN encoder (check words computed here, independent of
main/digi), feeds it into DFR_RXIF (runner stimulus file:), sets the receiver to WFM (22 0F 0F 13) and the IQ stream to mode 2
(7E 01 02 00), captures DCX_FMT, deframes it as the CPU does (tools/iqcheck.py Rx12) and runs the firmware's RDS decoder
(main/digi/src/modes/digi_rds.c, compiled here as tools/rdsdec.c) on the 12 kS/s pairs.

Groups:
  decode   PI, PTY, TP, PS, RadioText and clock time decoded from the DSP's stream, no bad block after sync
  budget   instructions per frame in WFM with and without the IQ stream (limit iqcheck BUDGET_MAX)
Exit 1 when a check fails."""
import argparse
import math
import os
import random
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import iqcheck as iq                                # noqa: E402
import rxcheck as rc                                # noqa: E402

ROOT = os.path.dirname(os.path.dirname(HERE))
DIGI = os.path.join(ROOT, "main", "digi")
WFM = rc.mode_words("WFM", 1)
IQ2 = 0x7E010200
PI, PTY, TP = 0x3201, 10, 1
PS = "OPEN705 "
RT = "open705 RDS via the IF-DSP mode-2 stream"
CT = (61392, 21, 45, 2)                             # MJD 2026-12-18, 21:45 UTC, +1 h


# ---- an RDS encoder of its own ----------------------------------------------------------------------------------------------
OFS = {"A": 0x0FC, "B": 0x198, "C": 0x168, "Cp": 0x350, "D": 0x1B4}


def check10(info):
    """info(x) x^10 mod g(x), g = x^10 + x^8 + x^7 + x^5 + x^4 + x^3 + 1 (IEC 62106 B.1), by long division"""
    v = info << 10
    for b in range(25, 9, -1):
        if v >> b & 1:
            v ^= 0x5B9 << (b - 10)
    return v & 0x3FF


def block(info, ofs):
    return [(info << 10 | (check10(info) ^ OFS[ofs])) >> k & 1 for k in range(25, -1, -1)]


def group(b, c, d):
    return block(PI, "A") + block(b, "B") + block(c, "C") + block(d, "D")


def cycle():
    base = TP << 10 | PTY << 5
    bits = []
    for s in range(4):
        bits += group(base | s, 0xE0CD, ord(PS[2 * s]) << 8 | ord(PS[2 * s + 1]))
    t = (RT + "\r").ljust(4 * ((len(RT) + 4) // 4))
    for s in range(len(t) // 4):
        p = t[4 * s:4 * s + 4]
        bits += group(0x2000 | base | s, ord(p[0]) << 8 | ord(p[1]), ord(p[2]) << 8 | ord(p[3]))
    mjd, h, m, off = CT
    bits += group(0x4000 | base | (mjd >> 15) & 3, (mjd & 0x7FFF) << 1 | (h >> 4) & 1, (h & 15) << 12 | m << 6 | off)
    return bits


def baseband(secs, amp=0.04, noise_dbfs=-60.0, phase=1.1, df=0.2, seed=5):
    """bi-phase, differentially coded, low pass 2.4 kHz (41-tap Hamming sinc), at 48 kS/s: list of (I, Q) floats"""
    bits = []
    while len(bits) * 48000 / 1187.5 < secs * 48000 + 100:
        bits += cycle()
    n = int(secs * 48000)
    x, e, last = [0.0] * n, 0, -1
    for i in range(n):
        tb = i * 1187.5 / 48000.0
        k = int(tb)
        while last < k:
            last += 1
            e ^= bits[last]
        x[i] = (1.0 if e else -1.0) * (1.0 if tb - k < 0.5 else -1.0)
    nt = 41
    h = []
    for k in range(nt):
        t = k - (nt - 1) / 2.0
        w = 0.54 - 0.46 * math.cos(2 * math.pi * k / (nt - 1))
        h.append(w * (2 * 2400 / 48000.0 if t == 0 else math.sin(2 * math.pi * 2400 / 48000.0 * t) / (math.pi * t)))
    s = sum(h)
    h = [v / s for v in h]
    rng = random.Random(seed)
    sig = 10 ** (noise_dbfs / 20) / math.sqrt(2)
    out = []
    for i in range(n):
        y = 0.0
        for k in range(nt):
            if i >= k:
                y += h[k] * x[i - k]
        p = phase + 2 * math.pi * df * i / 48000.0
        out.append((amp * y * math.cos(p) + sig * rng.gauss(0, 1), amp * y * math.sin(p) + sig * rng.gauss(0, 1)))
    return out


def write_f32(path, pairs):
    with open(path, "wb") as f:
        for a, b in pairs:
            f.write(struct.pack("<ff", a, b))


def build_dec():
    exe = os.path.join(iq.OUT, "rdsdec")
    src = [os.path.join(HERE, "rdsdec.c"), os.path.join(DIGI, "src", "modes", "digi_rds.c"), os.path.join(DIGI, "src", "core", "digi_math.c")]
    subprocess.run(["gcc", "-O2", "-std=gnu11", "-I", os.path.join(DIGI, "include"), "-I", os.path.join(DIGI, "src", "core"), "-o", exe] + src
                   + ["-lm"], check=True)
    return exe


# ---- groups ---------------------------------------------------------------------------------------------------------------
def group_decode():
    fd, stim = tempfile.mkstemp(prefix="rds_", suffix=".f32")
    os.close(fd)
    secs = 3.6
    write_f32(stim, baseband(secs))
    res = iq.run(iq="file:" + stim, cmds=WFM + [IQ2], secs=secs)
    os.unlink(stim)
    smp, ev = iq.m2_samples(res)
    s = [x for x in smp if not (x[1] & 2)]
    iq.check(len(s) > 12000 * (secs - 0.6), "decode", "mode-2 stream in WFM: %d settled pairs at 12 kS/s, events %s" % (len(s), ev[:3]))
    fd, raw = tempfile.mkstemp(prefix="rds_", suffix=".i32")
    os.close(fd)
    with open(raw, "wb") as f:
        for x in s:
            f.write(struct.pack("<ii", max(-2 ** 31, min(2 ** 31 - 1, int(round(x[3] * 2 ** 31)))),
                                max(-2 ** 31, min(2 ** 31 - 1, int(round(x[4] * 2 ** 31))))))
    out = subprocess.run([build_dec(), raw], capture_output=True, text=True).stdout
    os.unlink(raw)
    kv = dict(l.split("=", 1) for l in out.splitlines() if "=" in l)
    print("INFO rdsdec: " + "  ".join("%s=%s" % (k, kv.get(k)) for k in ("sync", "groups", "ok", "bad", "eye", "pi", "pty", "ps", "rt", "ct")))
    iq.check(kv.get("have_pi") == "1" and kv.get("pi") == "%04X" % PI, "decode", "PI %s (want %04X)" % (kv.get("pi"), PI))
    iq.check(kv.get("pty") == str(PTY) and kv.get("tp") == str(TP), "decode", "PTY %s TP %s" % (kv.get("pty"), kv.get("tp")))
    iq.check(kv.get("ps_full") == "1" and kv.get("ps") == PS, "decode", "PS '%s' (want '%s')" % (kv.get("ps"), PS))
    iq.check(kv.get("rt") == RT, "decode", "RadioText '%s'" % kv.get("rt"))
    iq.check(kv.get("ct", "").startswith("1 2026-12-18 21:45 +2"), "decode", "clock time %s" % kv.get("ct"))
    iq.check(int(kv.get("bad", "99")) <= 2 and int(kv.get("groups", "0")) >= 25, "decode",
             "%s groups, %s good / %s bad blocks" % (kv.get("groups"), kv.get("ok"), kv.get("bad")))


def group_budget():
    fd, stim = tempfile.mkstemp(prefix="rds_", suffix=".f32")
    os.close(fd)
    write_f32(stim, baseband(0.8))
    per = {}
    for name, cmds in (("WFM", WFM), ("WFM + IQ mode 2", WFM + [IQ2])):
        a = iq.run(iq="file:" + stim, cmds=cmds, secs=0.4)
        b = iq.run(iq="file:" + stim, cmds=cmds, secs=0.8)
        per[name] = (b["insns"] - a["insns"]) / max(b["frames"] - a["frames"], 1)
        iq.check(per[name] <= iq.BUDGET_MAX, "budget", "%s: %.1f instructions per frame = %.1f %% of 5120 (limit %d)" %
                 (name, per[name], per[name] / 51.2, iq.BUDGET_MAX))
    os.unlink(stim)
    print("INFO the RDS path costs the IF-DSP the IQ stream only: %+.1f instructions per frame" % (per["WFM + IQ mode 2"] - per["WFM"]))


GROUPS = {"decode": group_decode, "budget": group_budget}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", required=True, choices=list(GROUPS) + ["all"])
    ap.add_argument("--image")
    ap.add_argument("--run")
    a = ap.parse_args()
    if a.image:
        iq.IMAGE = a.image
    if a.run:
        iq.RUNNER = a.run
    rc_ = 0
    for g in (list(GROUPS) if a.group == "all" else [a.group]):
        iq.COUNT["pass"] = iq.COUNT["fail"] = 0
        GROUPS[g]()
        print("RESULT %s %s (%d pass, %d fail)" % (g, "PASS" if not iq.COUNT["fail"] else "FAIL", iq.COUNT["pass"], iq.COUNT["fail"]))
        rc_ |= 1 if iq.COUNT["fail"] else 0
    sys.exit(rc_)


if __name__ == "__main__":
    main()
