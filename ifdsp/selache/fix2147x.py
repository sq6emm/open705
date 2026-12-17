#!/usr/bin/env python3
"""EXPERIMENT: rewrite selcc's SHARC+ (ADSP-2156x) assembly so that it can run on a word-addressed
ADSP-2147x core, WITHOUT changing the compiler. Model ("sparse byte model"): a SHARC+ byte address
is used as a 21478 word address; a 32-bit object sits at every 4th word, a char at any word.
Memory use of data and stack is 4 x; this is a probe, not a proposal.

What the SHARC+ does in hardware and this script does in text:
  1. `I7=MODIFY (I7,N)(NW)`        SHARC+-only (NW) form        -> `MODIFY (I7,4N)`
  2. `DM (N,Ix)` / `PM (N,Ix)`      word access, offset scaled   -> offset 4N
  3. `... (BWSE)` / `(BW)` loads    byte access (no such thing)  -> word load + FEXT (sign) / AND
  4. `PM (Ix,M14)`                  M14 = 1 scaled to 4          -> M12 (crt0: M12 = 4; M14 stays 1
                                                                    for `JUMP (M14,I12)`)
     `DM (Ix,M6)`, `DM (Ix,M7)`     M6 / M7 = +-1 scaled         -> crt0 sets M6 = 4, M7 = -4
  5. `Mx=Ry` (an element index)     scaled when used             -> shift left 2, load, shift back
  6. compute + offset access whose scaled offset leaves -32..31 -> two instructions (a store first:
     it takes the old register value; a load last)
Not handled (stops): byte / short stores, (SW) accesses, `Mx=DM(..)` of an index, B2W / W2B,
long-word accesses, SIMD.     fix2147x.py in.s out.s"""
import re
import sys

src, dst = sys.argv[1], sys.argv[2]
out = []
stat = {}


def cnt(k):
    stat[k] = stat.get(k, 0) + 1


def scale(m):
    cnt("offset*4")
    v = int(m.group(2), 0) * 4
    return "%s (%s,%s)" % (m.group(1), ("-0x%X" % -v) if v < 0 else "0x%X" % v, m.group(3))


for line in open(src):
    s = line.rstrip("\n")
    t = s.strip()
    if not t or t.startswith((".", "//")) or t.endswith(":"):
        out.append(s)
        continue
    m = re.match(r"(I\d+)\s*=\s*MODIFY\s*\(\s*(I\d+)\s*,\s*(-?\w+)\s*\)\s*\(NW\);", t)
    if m:
        if m.group(1) != m.group(2):
            sys.exit("unhandled: " + t)
        cnt("modify(NW)")
        out.append("    MODIFY (%s,%d);" % (m.group(1), int(m.group(3), 0) * 4))
        continue
    if re.search(r"\((SW|SWSE|LW)\)|B2W|W2B", t):
        sys.exit("unhandled: " + t)
    m = re.match(r"(R\d+)\s*=\s*DM\s*\((-?\w+),(I\d+)\)\s*\((BWSE|BW)\);", t)
    if m:
        cnt("byte load")
        r = m.group(1)
        out.append("    %s=DM (%s,%s);" % (r, m.group(2), m.group(3)))
        out.append("    %s = FEXT %s BY 0:8%s;" % (r, r, " (SE)" if m.group(4) == "BWSE" else ""))
        continue
    if re.search(r"\((BW|BWSE)\)", t):
        sys.exit("unhandled: " + t)
    m = re.match(r"(M\d+)\s*=\s*(R\d+);", t)
    if m:
        cnt("index->M")
        r = m.group(2)
        out += ["    %s = LSHIFT %s BY 2;" % (r, r), "    %s=%s;" % (m.group(1), r), "    %s = ASHIFT %s BY -2;" % (r, r)]
        continue
    t2 = re.sub(r"\b(DM|PM)\s*\(\s*(-?(?:0x[0-9A-Fa-f]+|\d+))\s*,\s*(I\d+)\s*\)", scale, t)
    if re.search(r"PM\s*\(\s*I\d+\s*,\s*M14\s*\)", t2):
        cnt("M14->M12")
        t2 = re.sub(r"(PM\s*\(\s*I\d+\s*,\s*)M14(\s*\))", r"\1M12\2", t2)
    if re.search(r"\b(DM|PM)\s*\(\s*I\d+\s*,\s*M(15|[0-4]|[89]|1[01])\s*\)", t2) and "M0" not in t2:
        sys.exit("unhandled modifier: " + t)
    m = re.match(r"(.*\S)\s*,\s*((?:R\d+\s*=\s*)?(?:DM|PM) \((-?0x[0-9A-Fa-f]+),I\d+\)(?:\s*=\s*R\d+)?);$", t2)
    if m and not -32 <= int(m.group(3), 0) <= 31:      # type 4 has a 6-bit offset: split in two
        cnt("split compute+access")
        store = not m.group(2).startswith("R")
        out += ["    %s;" % (m.group(2) if store else m.group(1)), "    %s;" % (m.group(1) if store else m.group(2))]
        continue
    out.append("    " + t2)
open(dst, "w").write("\n".join(out) + "\n")
print("%s: %s" % (src.split("/")[-1], ", ".join("%s %d" % kv for kv in sorted(stat.items())) or "no change"))
