#!/usr/bin/env python3
"""S-meter calibration pipeline (docs/SMETER_CAL.md "Method"). Runs in the tools container, no dependencies.

    python3 tools/smeter_fit.py fit   <log> [<log> ...] [--json out.json]        fits + PRE / PRE2 / ATT + floor, per frequency
    python3 tools/smeter_fit.py table <log> [<log> ...] [--write]                the firmware table (rx.c + app/meter.c between the
                                                                                 SMCAL-BEGIN / SMCAL-END markers; --write = in place)
    python3 tools/smeter_fit.py check <log> [<log> ...]                          replays every measured point through the table that is
                                                                                 IN THE SOURCES now: max error per row / band

Log lines (tools/bench/smcal.py):
    <f> USB <conf> ant <dBm> dBm (HP <set>): fw <dBm> dBm raw <raw> [PRE n ATT n]       conf = off | pre | pre2 | att
    <f> USB <conf> ant off: fw <dBm> dBm raw <raw> (floor)
Model (as the firmware): dBm = raw / 5.175 + OFF(row) - PRE(row) [- PRE2(row) with P.AMP2 instead] + ATT(row), tenths of a dB.
Per frequency and configuration the linear region is raw 30..480, the compressed top dropped (a point whose residual to the
straight-line fit is below -1 dB is dropped from the top, one above +1 dB from the bottom - the noise floor lifts it, more with P.AMP -
until none is; then the same bottom rule against the fixed-slope line); OFF = the mean of dBm - raw / 5.175 over the kept
points (the firmware's fixed slope), the fitted slope is reported. PRE = OFF(off) - OFF(pre), PRE2 = OFF(off) - OFF(pre2),
ATT = OFF(att) - OFF(off) - the deltas need no absolute level (valid wherever the HP path is suspect).
Rows: the RF front end's own row edges (main/firmware/rtcore/rfpath.c rows[].lo, + the 200-400 MHz receive gap); a row takes the
mean of the frequencies measured in it, else it is interpolated (log f) from the nearest measured rows of the same path class
(HF < 60 MHz, 4 m 60-74.8, 74.8-108, 108-137, 137-200 / 400-470 MHz). OFF of rows >= 150 MHz keeps the 2026-12-09 direct
calibration (SMC_C1209) unless --uhf-new: the HP->pad path of later sessions read UHF ~17 dB low."""
import json, math, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SLOPE = 5.175
RAW_LO, RAW_HI = 30, 480
LINE = re.compile(r"^(\d+) USB (\S+) ant (-?\d+(?:\.\d+)?) dBm \(HP [^)]*\): fw (-?[\d.]+) dBm raw (\d+)")
FLOOR = re.compile(r"^(\d+) USB (\S+) ant off: fw (-?[\d.]+) dBm raw (\d+) \(floor\)")
SRC = {"meas": 0, "interp": 1, "1209": 2}
# 2026-12-09 direct calibration (docs/SMETER_CAL.md table, HP straight into the socket): OFF dBm for the rows >= 150 MHz
OFF_1209 = [(137000000, 200000000, -123.90), (400000000, 470000001, -119.06)]
UHF_KEEP_HZ = 150000000                     # rows from here up keep OFF_1209 (coordinator 2026-12-20: the later HP->pad path is suspect there)
UHF_TAG = "vuhf"                            # 20261220v81: a log whose name has this (smcal_v72_vuhf_tone) is THE source of every point >= UHF_KEEP_HZ:
                                            # the >= 150 MHz points of the other logs are dropped (their tone sat at the USB filter edge: TCXO
                                            # -4.2 ppm, REFV never driven before v78) and those rows take its OFF (as --uhf-new)
PRE_MIN_HZ = 100000                         # = main/firmware/api/o705api.h O705_PRE_MIN_HZ: no P.AMP below it, its points are fitted but not checked


def uhf_source(paths):
    return any(UHF_TAG in os.path.basename(p) for p in paths)


def parse(paths):
    pts, floors = {}, {}
    import gzip
    only_tag = uhf_source(paths)
    for p in paths:
        drop_uhf = only_tag and UHF_TAG not in os.path.basename(p)
        for l in (gzip.open(p, "rt") if p.endswith(".gz") else open(p)):
            m = LINE.match(l.strip())
            if m:
                f, conf, dbm, raw = int(m[1]), m[2], float(m[3]), int(m[5])
                if drop_uhf and f >= UHF_KEEP_HZ: continue
                pts.setdefault((f, conf), []).append((dbm, raw)); continue
            m = FLOOR.match(l.strip())
            if m and not (drop_uhf and int(m[1]) >= UHF_KEEP_HZ): floors[(int(m[1]), m[2])] = (float(m[3]), int(m[4]))
    return pts, floors


def linfit(xy):
    n = len(xy); sx = sum(x for x, y in xy); sy = sum(y for x, y in xy)
    sxx = sum(x * x for x, y in xy); sxy = sum(x * y for x, y in xy)
    d = n * sxx - sx * sx
    if n < 2 or d == 0: return None, None
    a = (n * sxy - sx * sy) / d
    return a, (sy - a * sx) / n


def fit_one(data):
    """-> dict(off, slope, err, n, dropped) for one (f, conf), None when there is no linear region"""
    lin = sorted((d, r) for d, r in data if RAW_LO <= r <= RAW_HI)
    dropped = 0
    while len(lin) >= 4:
        a, b = linfit([(d, r) for d, r in lin])               # raw = a * dBm + b
        if a is None or a <= 0: return None
        top, bot = lin[-1], lin[0]
        if (top[1] - (a * top[0] + b)) / a < -1.0: lin.pop(); dropped += 1; continue          # the compressed top
        if (bot[1] - (a * bot[0] + b)) / a > 1.0: lin.pop(0); dropped += 1; continue          # the bottom lifted by the noise floor
        break
    if len(lin) < 4: return None
    # 20261220v81: the same floor rule against the FIRMWARE's line (fixed slope): a bottom point more than 1 dB below it is lifted by
    # the noise floor too (400 MHz P.AMP: raw 41 / 57 read -1.1 / -1.2 dB at slope 5.175, inside 1 dB of the fitted 5.135)
    while len(lin) >= 4:
        off = sum(d - r / SLOPE for d, r in lin) / len(lin)
        if lin[0][0] - (lin[0][1] / SLOPE + off) < -1.0: lin.pop(0); dropped += 1; continue
        break
    if len(lin) < 4: return None
    a, b = linfit(lin)
    off = sum(d - r / SLOPE for d, r in lin) / len(lin)
    err = max(abs(d - (r / SLOPE + off)) for d, r in lin)
    return dict(off=round(off, 2), slope=round(a, 3), err=round(err, 2), n=len(lin), dropped=dropped,
                lo=lin[0][0], hi=lin[-1][0])


def fit_all(paths):
    pts, floors = parse(paths)
    out = {}
    for (f, conf), data in sorted(pts.items()):
        r = fit_one(data)
        if r: out.setdefault(f, {})[conf] = r
    for f, d in out.items():
        o = d.get("off")
        for conf, key, sign in (("pre", "pre", 1), ("pre2", "pre2", 1), ("att", "att", -1)):
            if o and conf in d: d[key + "_db"] = round(sign * (o["off"] - d[conf]["off"]), 2)
        fl = floors.get((f, "off"))
        if fl: d["floor_dbm"], d["floor_raw"] = fl
        if f >= UHF_KEEP_HZ and uhf_source(paths): d["uhf_new"] = True
    return out


def rf_rows():
    """row edges of the RF front end: rfpath.c rows[].lo + 470 MHz, the 200..400 MHz gap as a row of its own"""
    src = open(os.path.join(ROOT, "main", "firmware", "rtcore", "rfpath.c")).read()
    los = [int(m) for m in re.findall(r"^\s*\{\s*(\d+)u,\s*\d+,\s*0x", src, re.M)]
    edges = sorted(set(los + [200000000, 470000001]))
    return [(edges[i], edges[i + 1]) for i in range(len(edges) - 1)]


def path_class(f):
    return 0 if f < 60000000 else 1 if f < 74800000 else 2 if f < 108000000 else 3 if f < 137000000 else 4


def interp(f, pts):
    """log-f interpolation of [(f, v)] (nearest value outside the measured span)"""
    pts = sorted(pts)
    if f <= pts[0][0]: return pts[0][1]
    if f >= pts[-1][0]: return pts[-1][1]
    for (f0, v0), (f1, v1) in zip(pts, pts[1:]):
        if f0 <= f <= f1:
            t = (math.log(f) - math.log(f0)) / (math.log(f1) - math.log(f0))
            return v0 + t * (v1 - v0)


def table(fits, uhf_new=None):
    if uhf_new is None: uhf_new = any(d.get("uhf_new") for d in fits.values())   # (a UHF_TAG log given: its OFF for the rows >= 150 MHz)
    rows = []
    spans = []
    for lo, hi in rf_rows():
        if lo >= 200000000 and hi <= 400000000: continue        # (the receive gap: o705_rx_ok refuses it - no row of its own needed)
        inside = sorted(f for f in fits if lo <= f < hi)
        # several measured frequencies in one front-end row (row 0 = 30 kHz .. 1.6 MHz: the LF roll-off): one sub-row each, split at
        # the geometric mean of neighbours - the front end's own edges stay edges
        cuts = [lo] + [int(math.sqrt(a * b)) for a, b in zip(inside, inside[1:])] + [hi]
        for k in range(len(cuts) - 1): spans.append((cuts[k], cuts[k + 1]))
    for lo, hi in spans:
        inside = [f for f in fits if lo <= f < hi]
        cls = path_class(lo)
        row = dict(lo=lo, hi=hi, freqs=inside)
        for key, getter in (("off", lambda d: d.get("off", {}).get("off")), ("pre", lambda d: d.get("pre_db")),
                            ("pre2", lambda d: d.get("pre2_db")), ("att", lambda d: d.get("att_db"))):
            vals = [getter(fits[f]) for f in inside if getter(fits[f]) is not None]
            if vals: row[key] = sum(vals) / len(vals); row[key + "_src"] = "meas"; continue
            same = [(f, getter(d)) for f, d in fits.items() if path_class(f) == cls and getter(d) is not None]
            if not same: same = [(f, getter(d)) for f, d in fits.items() if getter(d) is not None]
            row[key] = interp(math.sqrt(lo * min(hi, 470000000)), same) if same else 0.0; row[key + "_src"] = "interp"
        if lo >= 74800000: row["att"] = 0.0; row["att_src"] = "none"  # (no attenuator on the V/UHF path)
        if not uhf_new and (min(inside) if inside else lo) >= UHF_KEEP_HZ:   # (by the frequencies measured in the row)
            for a, b, v in OFF_1209:
                if a <= lo < b: row["off"] = v; row["off_src"] = "1209"
        rows.append(row)
    # neighbours that came out the same in every column (the 2026-12-09 OFF rows): one row
    merged = []
    for r in rows:
        key = lambda x: (round(x["off"] * 10), round(x["pre"] * 10), round(x["pre2"] * 10), round(x["att"] * 10), x["off_src"])
        if merged and key(merged[-1]) == key(r): merged[-1]["hi"] = r["hi"]; merged[-1]["freqs"] += r["freqs"]
        else: merged.append(r)
    return merged


def c_rows(rows):
    out = []
    for i, r in enumerate(rows):
        hi = "0xFFFFFFFFu" if i == len(rows) - 1 else "%10du" % r["hi"]
        src = r["off_src"]
        what = ("%s" % ", ".join("%.6g MHz" % (f / 1e6) for f in r["freqs"])) if r["freqs"] else "no point"
        out.append("    { %s, %5d, %4d, %4d, %4d, SMC_%s },   /* %.4g-%.4g MHz: %s%s */" % (
            hi, round(r["off"] * 10), round(r["pre"] * 10), round(r["pre2"] * 10), round(r["att"] * 10),
            {"meas": "MEAS", "interp": "INTERP", "1209": "C1209"}[src], r["lo"] / 1e6, min(r["hi"], 470000000) / 1e6, what,
            "" if src == "meas" else " (OFF %s)" % src))
    return "\n".join(out)


MARK_A, MARK_B = "/* SMCAL-BEGIN (tools/smeter_fit.py table) */", "/* SMCAL-END */"
TARGETS = [os.path.join(ROOT, "main", "firmware", "rtcore", "rx.c"), os.path.join(ROOT, "main", "firmware", "app", "meter.c")]


def write(rows):
    body = c_rows(rows)
    for p in TARGETS:
        s = open(p).read()
        a, b = s.index(MARK_A) + len(MARK_A), s.index(MARK_B)
        s = s[:a] + "\n" + body + "\n    " + s[b:]
        open(p, "w").write(s)


def read_table():
    """the table as the sources have it now (rx.c): [(hi, off, pre, pre2, att, src)]"""
    s = open(TARGETS[0]).read()
    s = s[s.index(MARK_A):s.index(MARK_B)]
    rows = []
    for m in re.finditer(r"\{\s*(0x[0-9A-Fa-f]+u|\d+u),\s*(-?\d+),\s*(-?\d+),\s*(-?\d+),\s*(-?\d+),\s*SMC_(\w+)\s*\}", s):
        rows.append((int(m[1].rstrip("u"), 0), int(m[2]), int(m[3]), int(m[4]), int(m[5]), m[6]))
    return rows


def check(paths):
    """every measured point in the linear region through the table: error per row (tenths of a dB as the firmware computes)"""
    pts, _ = parse(paths)
    tab = read_table()
    def row(f):
        i = 0
        while f >= tab[i][0] and i < len(tab) - 1: i += 1
        return i
    res = {}
    for (f, conf), data in sorted(pts.items()):
        r = fit_one(data)
        if not r or (conf in ("pre", "pre2") and f < PRE_MIN_HZ): continue     # (the P.AMP lockout: the firmware never reads with it there)
        i = row(f); hi, off, pre, pre2, att, src = tab[i]
        errs = []
        for d, raw in data:
            if not (RAW_LO <= raw <= RAW_HI and r["lo"] <= d <= r["hi"]): continue
            v = raw * 10000 // 5175 + off - (pre if conf == "pre" else pre2 if conf == "pre2" else 0) + (att if conf == "att" else 0)
            errs.append(v / 10.0 - d)
        if errs:
            k = "%d" % i
            e = res.setdefault(k, dict(row=i, hi=hi, src=src, freqs=set(), max_err=0.0, max_err_rel=0.0, worst=""))
            e["freqs"].add(f)
            m = max(abs(x) for x in errs)
            if m > e["max_err"]: e["max_err"] = m; e["worst"] = "%.6g MHz %s" % (f / 1e6, conf)
            mean = sum(errs) / len(errs)                          # (the shape only: what PRE / ATT and the slope add, any level offset aside)
            e["max_err_rel"] = max(e["max_err_rel"], max(abs(x - mean) for x in errs))
    for e in res.values(): e["freqs"] = sorted(e["freqs"]); e["max_err"] = round(e["max_err"], 2); e["max_err_rel"] = round(e["max_err_rel"], 2)
    return [res[k] for k in sorted(res, key=int)]


if __name__ == "__main__":
    args = sys.argv[1:]
    if not args: print(__doc__); sys.exit(2)
    cmd = args.pop(0); flags = [a for a in args if a.startswith("--")]; files = [a for a in args if not a.startswith("--")]
    if cmd == "fit":
        fits = fit_all(files)
        for f in sorted(fits):
            d = fits[f]; o = d.get("off", {})
            print("%10d  OFF %7s  slope %5s  err %4s  PRE %5s  PRE2 %5s  ATT %5s  floor %s" % (
                f, o.get("off", "-"), o.get("slope", "-"), o.get("err", "-"), d.get("pre_db", "-"), d.get("pre2_db", "-"), d.get("att_db", "-"),
                d.get("floor_dbm", "-")))
        for fl in flags:
            if fl.startswith("--json="): json.dump(fits, open(fl[7:], "w"), indent=1, sort_keys=True)
    elif cmd == "table":
        rows = table(fit_all(files), uhf_new=True if "--uhf-new" in flags else None)
        print(c_rows(rows))
        if "--write" in flags: write(rows); print("written: %s" % ", ".join(os.path.relpath(p, ROOT) for p in TARGETS))
    elif cmd == "check":
        out = check(files)
        for e in out:
            print("row %2d  < %10d  %-6s  max err %5.2f dB  (shape %5.2f dB, worst %s)  %s" % (e["row"], e["hi"], e["src"], e["max_err"], e["max_err_rel"],
                                                                         e["worst"], ", ".join("%.6g" % (f / 1e6) for f in e["freqs"])))
        bad = [e for e in out if e["src"] == "MEAS" and e["max_err"] > 1.0]
        print("rows over 1 dB (measured OFF): %s" % ([e["row"] for e in bad] or "none"))
        sys.exit(1 if bad else 0)
    else: print(__doc__); sys.exit(2)
