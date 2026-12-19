"""Skimmer spots on EMMdecoder's comparison set (spots_<name>.json of run_bench.py; the host build of dg/cwnn_rows.c makes them as
the firmware does): spots on fragments without CW (all of them false), and on the units whose calls are known whether the spotted
call is one of them (HF: the calls in the MorseFun text; rain / aurora from the internet: the authors' calls; human readings: the
calls in the operator's text, "?" letters as wildcards).      python -I spots_score.py CMP_DIR EMM_DIR name"""
import json
import os
import re
import sys

sys.path.insert(0, os.path.join(sys.argv[2], "tools"))
from score_human import NONCW  # noqa: E402

cmp_dir, name = sys.argv[1], sys.argv[3]
index = json.load(open(os.path.join(cmp_dir, "index.json")))
spots = json.load(open(os.path.join(cmp_dir, f"spots_{name}.json")))
CALL = re.compile(r"^(?:[A-Z]{1,2}|[A-Z][0-9]|[0-9][A-Z])[0-9][A-Z]{1,4}(?:/[A-Z0-9]{1,3})?$")
tot = dict(units=0, spots=0, noncw_units=0, noncw_spots=0, noncw_units_with=0, known=0, right=0, wrong=[])
for u in index:
    sp = spots.get(u["id"], [])
    tot["units"] += 1; tot["spots"] += len(sp)
    if u["set"] == "human" and u["kind"] in NONCW:
        tot["noncw_units"] += 1; tot["noncw_spots"] += len(sp); tot["noncw_units_with"] += bool(sp)
        tot["wrong"] += [(u["id"], c) for c in sp]
        continue
    if u["set"] == "hf":
        truth = {w for w in re.split(r"[^A-Z0-9/]+", u["text"].upper()) if CALL.match(w)}
    elif u["set"] == "human":
        truth = set(u["human"].upper().split())
    else:
        truth = set(u.get("calls", []))
    for c in sp:
        tot["known"] += 1
        ok = c in truth or any(len(t) == len(c) and all(a == b or a == "?" for a, b in zip(t, c)) for t in truth)
        tot["right"] += ok
        if not ok: tot["wrong"].append((u["id"], c))
print(json.dumps({k: v for k, v in tot.items() if k != "wrong"}))
print("wrong:", tot["wrong"][:40])
