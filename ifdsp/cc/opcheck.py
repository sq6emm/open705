#!/usr/bin/env python3
"""Cross-check of the raw words g21k2sasm.py emits: every '.op WORD  # source' line of a converted
file is disassembled with tools/sharc/sdis.py (an independent decoder that mirrors the emulator
core) and printed next to the g21k source text, one line per distinct shape."""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "sharc"))
import sdis

seen = {}
for line in open(sys.argv[1]):
    m = re.match(r"\s*\.op (0x[0-9A-F]+)\s+# (.*)", line)
    if m:
        shape = re.sub(r"\d+", "N", m.group(2))
        seen.setdefault(shape, (m.group(2), sdis.dis(int(m.group(1), 16), 1, 0)))
for shape in sorted(seen):
    print("%-40s -> %s" % seen[shape])
print("%d distinct raw forms" % len(seen))
