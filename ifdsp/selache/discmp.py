#!/usr/bin/env python3
"""Disassemble Selache's machine code with OUR sdis.py and compare with Selache's own text.
Input: output of `seldump -ns '<section>' file.doj` (address, hex word, text). ISA words are 12 hex
digits at consecutive addresses; VISA instructions are 4 / 8 / 12 hex digits (1..3 parcels).
    discmp.py SDIS_DIR (isa|visa) dump.txt [...]
Prints one line per instruction: ok / DIFF / UNKNOWN, and a summary by shape."""
import re
import sys
import collections

sys.path.insert(0, sys.argv[1])
import sdis

mode = sys.argv[2]
REG = r"\b([RF]1?\d|[IMLB]1?\d)\b"


def num(m):
    s = m.group(0)
    v = int(s, 16) if "x" in s.lower() else int(s)
    return str(v & 0xFFFFFFFF)


def norm(t):
    t = t.upper().split(";")[0]
    t = re.sub(r"\bF(1?\d)\b", r"R\1", t)                   # F / R name the same register
    t = re.sub(r"[A-Z_.][A-Z0-9_.]*\.(?![A-Z0-9])", "0", t)  # unresolved symbol -> 0
    t = re.sub(r"-?\s*0X[0-9A-F]+|-?\b\d+\b", num, t)
    return re.sub(r"\s+", "", t)


def shape(t):
    t = re.sub(r"-?0x[0-9A-Fa-f]+|-?\b\d+\b", "N", t)
    return re.sub(REG, lambda m: m.group(1)[0], t.upper())


tot = collections.Counter()
bad = collections.defaultdict(list)
for fn in [a for a in sys.argv[3:] if a != "-v"]:
    for line in open(fn):
        m = re.match(r"\s+([0-9a-f]{8})\s+([0-9a-f]{4,12})\s+(.*)$", line)
        if not m:
            continue
        pc, hx, text = int(m.group(1), 16), m.group(2), m.group(3).strip()
        n = len(hx) // 4
        op = int(hx, 16) << (48 - 4 * len(hx))
        try:
            ours = sdis.dis(op, 1 if mode == "isa" else n, pc + (0x8C100 if mode == "isa" else 0x124000))
        except Exception as e:                               # decoder gave up
            ours = "EXC %s" % e
        a, b = norm(text), norm(ours)
        if ours.startswith("EXC") or "?" in ours or ours.lower().startswith((".op", "unk", "illegal")):
            st = "UNKNOWN"
        elif a == b:
            st = "ok"
        else:
            st = "DIFF"
        tot[st] += 1
        if st != "ok":
            bad[(st, shape(text))].append((fn.split("/")[-1], pc, hx, text, ours))
        if "-v" in sys.argv:
            print("%-7s %06x %-12s %-40s | %s" % (st, pc, hx, text, ours))
print("total %d: %s" % (sum(tot.values()), dict(tot)))
for (st, sh), lst in sorted(bad.items(), key=lambda kv: -len(kv[1])):
    f, pc, hx, text, ours = lst[0]
    print("%-7s x%-3d %-34s e.g. %s %s  sel: %-30s ours: %s" % (st, len(lst), sh, f, hx, text, ours))
