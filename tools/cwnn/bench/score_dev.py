"""Tuning score on the DEV split only (the test split is never looked at while tuning): EMMdecoder's measures
(tools/compare/score.py) restricted to the units that tests/podzial.tsv puts in "dev": human readings (mean longest
run found), text invented on dev units without CW; plus the HF set (MorseFun, synthetic, no split) letters and the
aurora calls (internet recordings, no split).

    python -I score_dev.py CMP_DIR EMM_DIR name [name ...]
"""
import json
import os
import re
import sys

emm = sys.argv[2]
sys.path.insert(0, os.path.join(emm, "tools"))
from score_human import NONCW, frac  # noqa: E402
from mf_bench import char_acc  # noqa: E402

cmp_dir = sys.argv[1]
index = json.load(open(os.path.join(cmp_dir, "index.json")))
split = {}
for ln in open(os.path.join(emm, "tests", "podzial.tsv")):
    c = ln.split()
    if len(c) >= 2:
        split[c[0]] = c[1]
part = lambda f: split.get(f) or split.get(re.sub(r"__\d{2}$", "", f)) or "?"  # noqa: E731
print("%-26s %6s %8s %7s %8s" % ("name", "dev", "inv dev", "HF lit", "aurora"))
for name in sys.argv[3:]:
    res = json.load(open(os.path.join(cmp_dir, f"res_{name}.json")))
    acc, inv, hf, au = [], [0, 0], [], [0, 0]
    for u in index:
        t = res.get(u["id"], "")
        if u["set"] == "human" and part(u["id"]) == "dev":
            if u["kind"] in NONCW:
                inv[1] += 1; inv[0] += bool(re.search(r"[A-Z0-9]", t.upper()))
            elif u["kind"] == "cw":
                acc.append(frac(u["human"], t))
        elif u["set"] == "hf":
            hf.append(char_acc(u["text"], t) or 0.0)
        elif u["set"] == "aurora_calls":
            flat = re.sub(r"[^A-Z0-9]", "", " ".join(w for w in t.upper().split() if not w.endswith("?")))
            n = sum(len(re.findall(c, flat)) for c in u.get("calls", []))
            au[0] += n; au[1] += n > 0
    print("%-26s %5.0f%% %4d/%-3d %6.0f%% %4d (%d)" % (name, 100 * sum(acc) / max(len(acc), 1), inv[0], inv[1],
                                                      100 * sum(hf) / max(len(hf), 1), au[0], au[1]))
