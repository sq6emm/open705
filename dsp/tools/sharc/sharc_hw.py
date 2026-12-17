#!/usr/bin/env python3
"""Bare-metal ADSP-21478 peripheral tests: assemble tools/sharc/hwtest/t_*.asm with sasm.py,
run each on the standalone model (tools/sharc/sharc_run --prog, same sharc_core.c /
sharc_iop.c as QEMU), compare the result words the program stored at DM 0xC0000.. (and the
board-net words, register dump) with the .check lines, which cite the manual page they come
from. Run it inside the rza1h-dev container (python3 + gcc), e.g. on the build host:

  docker run --rm --network none -v TREE:/qm -w /qm rza1h-dev:latest \
      python3 -I tools/sharc/sharc_hw.py --build [-k NAME] [-v]

--build compiles sharc_run from qemu-machine/src into /tmp first (else --run PATH).
Output: "PASS [TAG] name" / "FAIL [TAG] name got .. want .." per check, "RESULT PASS|FAIL".
"""
import argparse
import glob
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import sasm  # noqa: E402

RESULTS = 0xC0000


def build(out):
    src = os.path.join(TREE, "qemu-machine/src")
    cmd = ["gcc", "-O2", "-w", "-I" + src, "-o", out, os.path.join(HERE, "sharc_run.c"),
           os.path.join(src, "sharc_core.c"), os.path.join(src, "sharc_iop.c"),
           os.path.join(src, "ak4951.c"), "-lm"]
    subprocess.check_call(cmd)


def run_test(path, run, verbose):
    asm = sasm.Asm().run(open(path).read())
    nslots = 1 + max([c[2] for c in asm.checks if c[0] in ("mem", "range")] + [0])
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as f:
        f.write(asm.binary())
        fn = f.name
    args = [run, "--prog", fn, "-q", "--dw", "%x:%x" % (RESULTS, nslots)]
    extra = list(asm.runargs)
    if "-n" not in extra:
        extra = ["-n", "2000000"] + extra
    env = dict(os.environ, SHARC_IOP_REPORT2="1")
    try:
        out = subprocess.run(args + extra, capture_output=True, text=True, env=env, timeout=300).stdout
    finally:
        os.unlink(fn)
    if verbose:
        print(out)
    words = []
    for line in out.splitlines():
        if line.startswith("DW %05x:" % RESULTS):
            words = [int(x, 16) for x in line.split(":", 1)[1].split()]
    tx = {}
    for line in out.splitlines():
        m = re.match(r"TXSTREAM SP(\d)([AB]) words \d+ .* first: (.*)", line)
        if m:
            tx[int(m.group(1)) * 2 + (m.group(2) == "B")] = [int(x, 16) for x in m.group(3).split()]
    akw = {}
    for line in out.splitlines():
        m = re.match(r"AKWIN (\S+) (\S+) n (\S+) rms (\S+) mean (\S+) min (\S+) max (\S+)", line)
        if m:
            akw[(m.group(1), m.group(2))] = dict(zip(("n", "rms", "mean", "min", "max"),
                                                     map(float, m.groups()[2:])))
    name = os.path.splitext(os.path.basename(path))[0]
    fails = 0
    for c in asm.checks:
        kind, cname, src = c[0], c[1], c[-1]
        tag = re.match(r"\w+", src).group(0) if src else "HWR"
        ref = src[len(tag):].strip()
        label = "%s: %s%s" % (name, cname, " (%s)" % ref if ref else "")
        if kind == "mem":
            _, _, slot, exp, mask, _ = c
            got = words[slot] if slot < len(words) else None
            ok = got is not None and (got & mask) == exp
            detail = "got %s want %08x mask %08x" % ("%08x" % got if got is not None else None, exp, mask)
        elif kind == "range":
            _, _, slot, lo, hi, _ = c
            got = words[slot] if slot < len(words) else None
            ok = got is not None and lo <= got <= hi
            detail = "got %s want %u..%u" % (got, lo, hi)
        elif kind == "ak":
            _, _, win, pin, stat, lo, hi, _ = c
            got = akw.get((win, {"LOUT": "P20", "SPP": "P20", "ROUT": "P19", "SPN": "P19"}.get(pin, pin)),
                          {}).get(stat)
            ok = got is not None and lo <= got <= hi
            detail = "got %s want %g..%g" % (got, lo, hi)
        else:
            _, _, net, idx, exp, _ = c
            seq = tx.get(net, [])
            got = seq[idx] if idx < len(seq) else None
            ok = got == exp
            detail = "got %s want %08x" % ("%08x" % got if got is not None else None, exp)
        print("%s [%s] %s%s" % ("PASS" if ok else "FAIL", tag, label, "" if ok else " -- " + detail))
        fails += not ok
    return len(asm.checks), fails


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", action="store_true")
    ap.add_argument("--run", default=os.path.join(HERE, "sharc_run"))
    ap.add_argument("-k", default="")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    run = a.run
    if a.build:
        run = os.path.join(tempfile.gettempdir(), "sharc_run_hw")
        build(run)
    total = bad = 0
    for path in sorted(glob.glob(os.path.join(HERE, "hwtest", "t_*.asm"))):
        if a.k and a.k not in path:
            continue
        try:
            n, f = run_test(path, run, a.v)
        except sasm.AsmError as e:
            print("FAIL [ASM] %s: %s" % (os.path.basename(path), e))
            n, f = 1, 1
        total += n
        bad += f
    print("%d checks, %d failed" % (total, bad))
    print("RESULT %s" % ("PASS" if bad == 0 and total else "FAIL"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
