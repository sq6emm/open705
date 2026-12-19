#!/usr/bin/env python3
"""Fixtures of the JTTY suite fw-jtty (emu/fw/test_fw_jtty.py).  Runs in a container after main/digi/tools/jtty_xcheck.sh and
`test_jtty emufix /o/jtty` (which write out/digi/jtty/emu_jtty_<name>.s16 = 8 kS/s audio + .dec = the host decodes, DEC lines,
and for the WSJT-X captures the rjtty decodes, REF lines):

    docker run --rm --user $(id -u):$(id -g) -v "$PWD":/w -w /w python:3-slim python3 -I emu/fw/jttygen.py

writes emu/fw/fixtures/dec3_jtty_<name>.s16.gz and emu/fw/fixtures/jtty.json (the fixtures.json format of digigen.py: one
"period" = the whole stream, which the suite plays in a loop; host = the host build's decodes, t = the message start in the
stream, s; ref = the texts WSJT-X v3.2.0-rc1's own decoder found in the same captures)."""
import gzip, json, os, re

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(ROOT, "out", "digi", "jtty"); FIX = os.path.join(HERE, "fixtures")
DG_JTTY = 21
meta = {}
for name in ("own", "ref"):
    raw = open(os.path.join(SRC, "emu_jtty_%s.s16" % name), "rb").read()
    host, ref = [], []
    for ln in open(os.path.join(SRC, "emu_jtty_%s.dec" % name)):
        p = ln.split()
        if not p: continue
        if p[0] == "DEC":
            host.append(dict(freq=float(p[1]), snr=float(p[2]), t=float(p[3]), frames=int(p[4]), complete=int(p[5]),
                             text=re.search(r"\|(.*)\|", ln)[1]))
        elif p[0] == "REF":
            ref.append(" ".join(p[3:]))
    fx = "dec3_jtty_" + name
    with open(os.path.join(FIX, fx + ".s16.gz"), "wb") as f: f.write(gzip.compress(raw, mtime=0))
    ms = len(raw) // 2 // 8
    meta[fx] = dict(mode="jtty", dg_mode=DG_JTTY, dg_sub=0, period_ms=ms, capture_ms=ms, pre_ms=0, host=host, ref=ref)
    if ref: assert sorted(h["text"] for h in host) == sorted(ref), (name, host, ref)
json.dump(meta, open(os.path.join(FIX, "jtty.json"), "w"), indent=1, sort_keys=True)
print("jtty.json: %d fixtures" % len(meta))
