#!/usr/bin/env python3
"""Fixtures of the group-3 decoder suite fw-dec3 (emu/fw/test_fw_dec3.py), JS8 part.  Runs in a container after
main/digi/tools/js8_xcheck.sh (which writes out/digi/js8/<name>.s16 + .txt, ours.txt = the host decoder, ref.txt = JS8Call's):

    docker run --rm --user $(id -u):$(id -g) -v "$PWD":/w -w /w python:3-slim python3 -I emu/fw/dec3gen.py

writes emu/fw/fixtures/dec3_<name>.s16.gz and emu/fw/fixtures/dec3.json (the fixtures.json format of digigen.py: mode, sub, period /
capture / pre ms, host decodes = the host build of the same decoder; ref = the frames JS8Call's decoder found in the same capture)."""
import gzip, json, os, re

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(ROOT, "out", "digi", "js8"); FIX = os.path.join(HERE, "fixtures")
DG_JS8 = 8
SUB = {"Normal": (0, 15000, 15000), "Fast": (1, 10000, 10000), "Turbo": (2, 6000, 6000), "Slow": (3, 30000, 28000)}
PICK = ["js8_Normal", "js8_Fast", "js8_Turbo", "js8_Slow", "js8_Normal_17"]

def decodes(path, tag, key):
    out, cur = {}, None
    for ln in open(path):
        p = ln.split()
        if not p: continue
        if p[0] == tag: cur = p[1]; out.setdefault(cur, []); continue
        if p[0] == "DEC" and cur: out[cur].append(key(ln, p))
    return out

ours = decodes(os.path.join(SRC, "ours.txt"), "CAP", lambda ln, p: dict(
    frame=p[1], snr=float(p[2]), dt=float(p[3]), freq=float(p[4]), text=re.search(r"\|(.*)\|", ln)[1].rstrip()[:39].rstrip()))
ref = decodes(os.path.join(SRC, "ref.txt"), "==", lambda ln, p: p[4])
meta = {}
for name in PICK:
    sub, per, cap = SUB[name.split("_")[1]]
    raw = open(os.path.join(SRC, name + ".s16"), "rb").read()
    fx = "dec3_" + name.lower()
    with open(os.path.join(FIX, fx + ".s16.gz"), "wb") as f: f.write(gzip.compress(raw, mtime=0))
    meta[fx] = dict(mode="js8", dg_mode=DG_JS8, dg_sub=sub, period_ms=per, capture_ms=cap, pre_ms=0,
                    host=[dict(text=d["text"], snr=d["snr"], dt=d["dt"], freq=d["freq"]) for d in ours[name]],
                    frames=[d["frame"] for d in ours[name]], ref_frames=ref.get(name, []))
    assert sorted(meta[fx]["frames"]) == sorted(meta[fx]["ref_frames"]), (name, meta[fx]["frames"], meta[fx]["ref_frames"])
json.dump(meta, open(os.path.join(FIX, "dec3.json"), "w"), indent=1, sort_keys=True)
print("dec3.json: %d fixtures" % len(meta))
