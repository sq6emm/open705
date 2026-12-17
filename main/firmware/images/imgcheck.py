#!/usr/bin/env python3
"""main/firmware/Makefile `imgcheck`: every built-in image (main/firmware/images/MANIFEST) must have its listed length, CRC-32 and md5."""
import hashlib, os, sys, zlib
here = os.path.dirname(os.path.abspath(__file__)); bad = 0
for l in open(os.path.join(here, "MANIFEST")):
    if l.startswith("#") or not l.strip(): continue
    f, n, c, m = l.split()[:4]
    d = open(os.path.join(here, f), "rb").read()
    good = len(d) == int(n) and "%08x" % zlib.crc32(d) == c and hashlib.md5(d).hexdigest() == m
    bad |= not good
    print("imgcheck: %-14s %s" % (f, "ok %s %s" % (c, m) if good else "MISMATCH: %d bytes crc32 %08x md5 %s" % (len(d), zlib.crc32(d), hashlib.md5(d).hexdigest())))
sys.exit(1 if bad else 0)
