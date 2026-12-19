"""Character error rate against SNR on the HF units of EMMdecoder's comparison set (MorseFun, known text, 2-5 stations
in the band; SNR = the generator's measured SNR of the scored station): CER = 1 - EMM's char_acc (edit distance /
length), per SNR bin.     python -I cer_snr.py CMP_DIR EMM_DIR name [name ...]"""
import json
import os
import sys

sys.path.insert(0, os.path.join(sys.argv[2], "tools"))
from mf_bench import char_acc  # noqa: E402

cmp_dir = sys.argv[1]
index = [u for u in json.load(open(os.path.join(cmp_dir, "index.json"))) if u["set"] == "hf"]
bins = [(-99, 0), (0, 5), (5, 10), (10, 15), (15, 99)]
print("%-18s" % "CER % / SNR dB" + "".join("%11s" % ("%+d..%+d" % b if abs(b[0]) < 99 and abs(b[1]) < 99 else ("<%+d" % b[1] if b[0] < -50 else ">%+d" % b[0])) for b in bins))
print("%-18s" % "units" + "".join("%11d" % sum(1 for u in index if lo <= (u.get("snr") or 0) < hi) for lo, hi in bins))
for name in sys.argv[3:]:
    res = json.load(open(os.path.join(cmp_dir, f"res_{name}.json")))
    row = []
    for lo, hi in bins:
        v = [1.0 - (char_acc(u["text"], res.get(u["id"], "")) or 0.0) for u in index if lo <= (u.get("snr") or 0) < hi]
        row.append("%10.0f%%" % (100 * sum(v) / len(v)) if v else "%11s" % "-")
    print("%-18s" % name + "".join(row))
