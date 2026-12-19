"""open705 CW benchmark driver: runs a host-built decoder (out/cwnn/cw_classic, out/cwnn/cw_nn) on every unit of
EMMdecoder's comparison set (tools/compare/units.py + units_hf.py: out/compare/raw/*.wav, raw_hf/*.wav, index.json;
12 kS/s) and writes CMP/res_<name>.json ({unit id: text}) for EMMdecoder's tools/compare/score.py.

The audio is resampled to 8 kS/s (what the radio's decoder gets from the IQ front end, main/firmware/dg/dg.c).
The decoders search the station themselves (like EMM and CW Skimmer). On the HF units (MorseFun, 2-5 stations in the
band) only the text of results within 60 Hz of the scored station's tone counts (as score.py does for EMM: the other
stations are another QSO, not a reading error).

    python -I run_bench.py BIN NAME UNITS_DIR CMP_DIR [jobs] [extra args for BIN]
"""
import json
import os
import subprocess
import sys
import tempfile
import wave
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from scipy.signal import resample_poly


def read12(path):
    with wave.open(path) as w:
        assert w.getframerate() == 12000 and w.getsampwidth() == 2
        x = np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, w.getnchannels())[:, 0]
    return x.astype(np.float64)


def run(binary, extra, u, path, tmp):
    x = resample_poly(read12(path), 2, 3)
    raw = os.path.join(tmp, u["id"] + ".s16")
    np.clip(np.round(x), -32768, 32767).astype("<i2").tofile(raw)
    out = subprocess.run([binary, raw] + extra, capture_output=True, text=True, timeout=3600).stdout
    os.unlink(raw)
    words, spots = [], []
    for ln in out.splitlines():
        if ln.startswith("#SPOT "):
            spots.append(ln.split()[2])
            continue
        p = ln.split(" ", 3)
        if len(p) < 4:
            continue
        f = float(p[1])
        if u["set"] == "hf" and abs(f - u["tone"]) > 60:
            continue
        words.append(p[3].replace("_", " "))
    return u["id"], " ".join("".join(words).split()), spots


def main():
    binary, name, units, cmp_dir = sys.argv[1:5]
    jobs = int(sys.argv[5]) if len(sys.argv) > 5 else 8
    extra = sys.argv[6:]
    index = json.load(open(os.path.join(cmp_dir, "index.json")))
    todo = []
    for u in index:
        p = os.path.join(units, "raw_hf" if u["set"] == "hf" else "raw", u["id"] + ".wav")
        if os.path.exists(p):
            todo.append((u, p))
    res, spots = {}, {}
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(jobs) as ex:
        for k, t, sp in ex.map(lambda a: run(binary, extra, a[0], a[1], tmp), todo):
            res[k] = t
            spots[k] = sp
    json.dump(res, open(os.path.join(cmp_dir, f"res_{name}.json"), "w"), indent=0, ensure_ascii=False)
    json.dump(spots, open(os.path.join(cmp_dir, f"spots_{name}.json"), "w"), indent=0)   # (not res_*: score.py reads every res_*.json)
    print(name, len(res), "units")


if __name__ == "__main__":
    main()
