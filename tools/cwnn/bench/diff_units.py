"""Per-unit comparison on the dev split (never the test split): human text, EMM network text, ours.
    python -I diff_units.py CMP_DIR EMM_DIR res_name [set=human]"""
import json
import os
import re
import sys

sys.path.insert(0, os.path.join(sys.argv[2], "tools"))
from score_human import frac  # noqa: E402

cmp_dir, emm, name = sys.argv[1:4]
want = sys.argv[4] if len(sys.argv) > 4 else "human"
index = json.load(open(os.path.join(cmp_dir, "index.json")))
mine = json.load(open(os.path.join(cmp_dir, f"res_{name}.json")))
rows = {os.path.splitext(r["plik"])[0]: r for r in json.load(open(os.path.join(cmp_dir, "emm", "wyniki.json")))}
split = {}
for ln in open(os.path.join(emm, "tests", "podzial.tsv")):
    c = ln.split()
    if len(c) >= 2:
        split[c[0]] = c[1]
part = lambda f: split.get(f) or split.get(re.sub(r"__\d{2}$", "", f)) or "?"  # noqa: E731
tot = [0, 0, 0]
for u in index:
    if u["set"] != want or (want == "human" and (u["kind"] != "cw" or part(u["id"]) != "dev")):
        continue
    r = rows.get(u["id"], {})
    e = " ".join(w["slowo"] for w in sorted(r.get("slowa_czas_nn", []), key=lambda w: w["od"]))
    m = mine.get(u["id"], "")
    fe, fm = (frac(u["human"], e), frac(u["human"], m)) if want == "human" else (0, 0)
    tot[0] += fe; tot[1] += fm; tot[2] += 1
    print(f"{u['id'][:44]:44s} tone {u.get('tone')} EMM {fe:.2f} ours {fm:.2f}\n   human: {u.get('human', u.get('calls'))}\n   EMM:   {e[:150]}\n   ours:  {m[:150]}")
print("mean EMM %.3f ours %.3f over %d" % (tot[0] / max(tot[2], 1), tot[1] / max(tot[2], 1), tot[2]))
