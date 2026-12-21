#!/usr/bin/env python3
"""Tests of the fast map pipeline's packer (tools/maps/pmpack.py) against the reading rules of main/firmware/app/map.c.

    docker run --rm -v $PWD:/work -w /work o705-mappk:1 python3 -I tools/maps/test/test_pmpack.py              (the unit tests)
    docker run --rm -v $PWD:/work -w /work o705-mappk:1 python3 -I tools/maps/test/test_pmpack.py --pack P     (check a pack)

`check_pack` is the oracle: it reads a pack the way map.c does (map_open: magic, tile size 256 at bytes 18..19, ntiles > 0,
zmin <= zmax <= 18; find: the same int32 binary search over 16-byte entries comparing (z << 24 | x, y); map_tile: length <= 64 KiB,
raw inflate to exactly 32768 bytes) plus what map.c silently assumes (the index sorted with unique keys, inside the file, every blob
inside the file, x / y inside the zoom, the file under 4 GiB). Every entry must be found by the binary search; every distinct blob is
inflated once. The unit tests make packs with PackWriter (dedup, out-of-order adds, a land-only tile left out) and check the palette
lookup table and the region tile ranges."""
import io, os, struct, sys, tempfile, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); MAPS = os.path.dirname(HERE)
sys.path.insert(0, MAPS)
import mkmap, pmpack

def check_pack(path, full=True):
    """-> (problems, info). map.c's rules first, then the structure."""
    bad = []; size = os.path.getsize(path)
    with open(path, "rb") as f:
        h = f.read(64)
        if len(h) != 64 or h[:6] != b"O7MAP1" or h[18] != 0 or h[19] != 1: return ["map_open: header rejected (magic / tile size)"], {}
        n, io_, zmin, zmax = struct.unpack_from("<II", h, 8) + (h[16], h[17])
        if not (n > 0 and zmax >= zmin and zmax <= 18): return ["map_open: BAD pack: n %d zoom %d..%d" % (n, zmin, zmax)], {}
        flags, = struct.unpack_from("<I", h, 20)
        if h[6:8] != b"\0\0" or flags != 0 or h[24:32] != bytes(8): bad.append("header: magic tail / flags / reserved not zero")
        if h[32:64] != bytes(mkmap.pack_header(1, 0, 0)[32:64]): bad.append("palette differs from tools/maps/mkmap.py RGB")
        if size > 0xFFFFFFFF: bad.append("file %d bytes: over u32 offsets / FAT32" % size)
        if io_ < 64 or io_ + 16 * n > size: return bad + ["index at %d x %d outside the file (%d)" % (io_, n, size)], {}
        f.seek(io_); idx = f.read(16 * n)
        ents = [struct.unpack_from("<IIII", idx, 16 * i) for i in range(n)]
        keys = [(e[0], e[1]) for e in ents]
        if any(keys[i] >= keys[i + 1] for i in range(n - 1)): bad.append("index not strictly sorted by (z << 24 | x, y)")
        per_z = {}; blobs = {}
        for zx, y, off, ln in ents:
            z, x = zx >> 24, zx & 0xFFFFFF
            per_z[z] = per_z.get(z, 0) + 1
            if not (zmin <= z <= zmax and x < (1 << z) and y < (1 << z)): bad.append("entry %d/%d/%d outside the zoom / pack range" % (z, x, y)); break
            if ln == 0 or ln > 65536: bad.append("entry %d/%d/%d: length %d (map.c: <= 65536)" % (z, x, y, ln)); break
            if off < io_ + 16 * n or off + ln > size: bad.append("entry %d/%d/%d: blob %d+%d outside the data" % (z, x, y, off, ln)); break
            blobs[(off, ln)] = blobs.get((off, ln), 0) + 1
        def find(zx, y):                                    # map.c find(), the same int32 arithmetic and comparisons
            lo, hi, steps = 0, n - 1, 0
            while lo <= hi:
                m = (lo + hi) // 2; steps += 1
                a, b, off, ln = struct.unpack_from("<IIII", idx, 16 * m)
                if a == zx and b == y: return (off, ln), steps
                if a < zx or (a == zx and b < y): lo = m + 1
                else: hi = m - 1
            return None, steps
        maxsteps = 0
        if not bad:
            for zx, y, off, ln in ents:
                r, st = find(zx, y); maxsteps = max(maxsteps, st)
                if r != (off, ln): bad.append("find(%x, %d) -> %s, want %s" % (zx, y, r, (off, ln))); break
        if full and not bad:
            for (off, ln) in sorted(blobs):
                f.seek(off); d = zlib.decompressobj(-15); raw = d.decompress(f.read(ln), 32769)
                if len(raw) != 32768 or not d.eof or d.unconsumed_tail:
                    bad.append("blob at %d+%d: inflates to %d bytes (want 32768, complete)" % (off, ln, len(raw))); break
    info = dict(n=n, zmin=zmin, zmax=zmax, size=size, per_z=per_z, unique=len(blobs), max_steps=maxsteps, index_bytes=16 * n)
    return bad, info

# ---------------------------------------------------------------- unit tests
def tile_of(c, mark=None):
    import numpy as np
    a = np.full((256, 256), c, dtype=np.uint8)
    if mark is not None: a[mark % 256, :] = 10
    return a

def add(pw, z, x, y, a):
    import hashlib
    raw = pmpack.pack_pixels(a); pw.add(z, x, y, hashlib.sha1(raw).digest(), pmpack.deflate(raw))

def t_writer():
    bad = []
    d = tempfile.mkdtemp(); p = os.path.join(d, "MAP.PAK")
    pw = pmpack.PackWriter(p)
    sea = tile_of(mkmap.WATER)
    for x in (9, 3, 7, 1):                                  # out of order, all the same sea tile
        add(pw, 7, x, 40, sea)
    add(pw, 6, 5, 20, tile_of(mkmap.GREEN, 3)); add(pw, 8, 255, 255, tile_of(mkmap.BUILT, 7)); add(pw, 8, 0, 0, sea)
    size = pw.close(6, 8)
    probs, info = check_pack(p)
    bad += probs
    if info.get("n") != 7 or info.get("unique") != 3: bad.append("entries %s unique %s (want 7, 3)" % (info.get("n"), info.get("unique")))
    if os.path.exists(p + ".data"): bad.append("the temporary blob file stayed")
    if size != os.path.getsize(p): bad.append("close() size %d != file %d" % (size, os.path.getsize(p)))
    pk = open(p, "rb").read()
    if pk[:32] != bytes(mkmap.pack_header(7, 6, 8)[:32]): bad.append("header != mkmap.pack_header")
    f, ent, pal, zmin, zmax = pmpack.read_pack(p); f.close()
    if ent[(7, 1, 40)] != ent[(7, 9, 40)] or ent[(7, 1, 40)] != ent[(8, 0, 0)]: bad.append("identical tiles do not share one blob")
    if (7, 2, 40) in ent: bad.append("a tile never added is in the index")
    off, ln = ent[(6, 5, 20)]; raw = zlib.decompress(pk[off:off + ln], -15)
    if raw[0] != (mkmap.GREEN << 4 | mkmap.GREEN) or raw[3 * 128] != (10 << 4 | 10): bad.append("pixel nibbles of 6/5/20 wrong")
    try:
        pw2 = pmpack.PackWriter(os.path.join(d, "X.PAK")); pw2.add(6, 0, 0, b"x", bytes(65537)); bad.append("a > 64 KiB blob was taken")
    except ValueError: pass
    # a broken pack must be refused by the oracle (unsorted index)
    b = bytearray(pk); n = 7
    e0, e1 = bytes(b[64:80]), bytes(b[80:96]); b[64:80], b[80:96] = e1, e0
    open(os.path.join(d, "BAD.PAK"), "wb").write(b)
    if not check_pack(os.path.join(d, "BAD.PAK"))[0]: bad.append("the oracle took an unsorted index")
    return bad

def t_lut():
    import numpy as np
    from PIL import Image
    bad = []
    lut = pmpack.build_lut()
    img = np.zeros((256, 256, 3), dtype=np.uint8)
    for i in range(15): img[:, 16 * i:16 * i + 16] = mkmap.RGB[i]
    img[:, 240:248] = (233, 229, 217)                       # near land
    img[:, 248:256] = (128, 128, 128)                       # an antialiased grey -> rail grey (110)
    buf = io.BytesIO(); Image.fromarray(img).save(buf, "PNG")
    idx = pmpack.to_indices(buf.getvalue(), lut)
    want = [i if i != mkmap.HALO else mkmap.MINOR for i in range(15)]
    got = [int(idx[0, 16 * i]) for i in range(15)]
    if got != want: bad.append("palette colours -> %s, want %s" % (got, want))
    if idx[0, 244] != mkmap.LAND or idx[0, 250] != mkmap.RAIL: bad.append("near colours -> %d %d" % (idx[0, 244], idx[0, 250]))
    if (lut == 15).any(): bad.append("the lookup table makes index 15")
    return bad

def t_regions():
    bad = []
    r = pmpack.parse_region("wro:16.9,51.0,17.2,51.2:10-14")
    tiles = list(pmpack.region_tiles(r))
    rows, tot = mkmap.estimate((51.0, 16.9, 51.2, 17.2), 10, 14)
    if len(tiles) != tot: bad.append("region tiles %d != mkmap.estimate %d" % (len(tiles), tot))
    if len(set(tiles)) != len(tiles): bad.append("duplicate tiles in a region")
    try: pmpack.parse_region("bad:1,2,3:4-5"); bad.append("a bad region spec was taken")
    except SystemExit: pass
    return bad

def main(argv):
    if argv[:1] == ["--pack"]:
        probs, info = check_pack(argv[1])
        print("test_pmpack: %s: %s" % (argv[1], {k: v for k, v in info.items()}))
        for p in probs: print("FAIL", p)
        print("PASS pack" if not probs else "FAIL pack")
        return 1 if probs else 0
    fails = 0
    for name, t in (("writer", t_writer), ("lut", t_lut), ("regions", t_regions)):
        b = t()
        print(("PASS " if not b else "FAIL ") + name + ("" if not b else ": " + "; ".join(b)))
        fails += bool(b)
    return 1 if fails else 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
