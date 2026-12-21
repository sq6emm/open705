#!/usr/bin/env python3
"""open705 - the map pack MAP.PAK from rendered raster tiles (the fast pipeline, tools/maps/mkmap-pm.sh; docs/APRS.md 5.2).

    pmpack.py pack --region europe:-25,34,45,72:6-11 --region poland:14.07,49.0,24.15,54.84:12-14 \\
                   --server http://open705-mappk-r0:8080 [--server ...] --out out/maps/MAP.PAK
    pmpack.py preview MAP.PAK --at 51.11,17.03 --zoom 14 --out wroclaw_z14.png [--tiles 3]

`pack` asks the tile renderers (tileserver-gl, style /styles/<region>/<z>/<x>/<y>.png = 256 px Web Mercator tiles) for every tile of
every region, maps each pixel to the 4-bit palette of tools/maps/mkmap.py (a 32768-entry RGB555 -> index lookup table, nearest
colour), and writes one pack in the format of main/firmware/app/map.c: header + palette, the index sorted by (z << 24 | x, y), raw
deflate tiles. Tiles with nothing but land are left out (the radio draws a missing tile as plain land, as mkmap.py packs do);
identical tiles (the open sea, a forest, ...) are stored once and every index entry of them points at that one blob (map.c only
follows the offset / length of an entry, nothing ties a blob to one entry). The index is written first, right after the header: the
radio binary-searches it on the card, so it stays in the first clusters of the file.
`preview` draws tiles of a pack back to PNG with the pack's own RGB565 palette (what the radio shows; a missing tile = plain land + the
tile grid, as map.c draws it).
Region spec: NAME:W,S,E,N:ZMIN-ZMAX (degrees, the bbox order of pmtiles extract). A tile in two regions is taken from the later one.
Map data (C) OpenStreetMap contributors, ODbL 1.0 - the radio shows the attribution on the map. GPL-3 (open705)."""
import argparse, hashlib, http.client, json, os, shutil, struct, sys, time, urllib.parse, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkmap                                                    # the palette, the projection, the pack header

TILE_BYTES = 32768
ZMAX_BYTES = 65536                                              # map.c: a compressed tile larger than this is an error
LAND = mkmap.LAND

# ---------------------------------------------------------------- regions and the tiles they need
def parse_region(spec):
    try:
        name, bb, zr = spec.split(":")
        w, s, e, n = (float(v) for v in bb.split(","))
        z0, z1 = mkmap.parse_zoom(zr)
    except ValueError:
        raise SystemExit("bad region %r (want NAME:W,S,E,N:ZMIN-ZMAX)" % spec)
    if not (name.isidentifier() and -180 <= w < e <= 180 and -85.06 <= s < n <= 85.06 and 0 <= z0 <= z1 <= 18):
        raise SystemExit("bad region %r" % spec)
    return dict(name=name, bbox=(w, s, e, n), zmin=z0, zmax=z1)

def region_tiles(r):
    w, s, e, n = r["bbox"]
    for z in range(r["zmin"], r["zmax"] + 1):
        x0, y0, x1, y1 = mkmap.tile_range((s, w, n, e), z)
        m = (1 << z) - 1
        for x in range(max(0, x0), min(m, x1) + 1):
            for y in range(max(0, y0), min(m, y1) + 1):
                yield z, x, y

# ---------------------------------------------------------------- pixels -> palette (the worker side)
def build_lut():
    """RGB555 (r >> 3 << 10 | g >> 3 << 5 | b >> 3) -> the nearest palette index 0..14 (15 = magenta is never made; the second white,
    11 = HALO, equals 4 and so is never chosen: the radio shows the same colour)"""
    import numpy as np
    v = (np.arange(32, dtype=np.int32) << 3) + 4
    r, g, b = np.meshgrid(v, v, v, indexing="ij")
    rgb = np.stack([r, g, b], -1).reshape(-1, 3)
    pal = np.array(mkmap.RGB[:15], dtype=np.int32)
    d = ((rgb[:, None, :] - pal[None]) ** 2).sum(-1)
    return d.argmin(-1).astype(np.uint8)

def to_indices(png, lut):
    """PNG bytes -> 256 x 256 palette indices (numpy uint8)"""
    import io
    import numpy as np
    from PIL import Image
    a = np.asarray(Image.open(io.BytesIO(png)).convert("RGB"), dtype=np.uint16)
    if a.shape != (256, 256, 3): raise ValueError("tile is %s, want 256 x 256" % (a.shape,))
    return lut[(a[:, :, 0] >> 3) << 10 | (a[:, :, 1] >> 3) << 5 | (a[:, :, 2] >> 3)]

def pack_pixels(idx):
    """256 x 256 indices -> the 32768 tile bytes of map.c (two a byte, the high nibble = the left pixel, rows top down)"""
    return ((idx[:, 0::2] << 4) | idx[:, 1::2]).astype("uint8").tobytes()

def deflate(raw):
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    return c.compress(raw) + c.flush()

_W = {}
def _winit(servers, lut_bytes):
    import numpy as np
    _W["lut"] = np.frombuffer(lut_bytes, dtype=np.uint8)
    _W["servers"] = [urllib.parse.urlsplit(s) for s in servers]
    _W["conn"] = None
    _W["n"] = 0

def _get(path):
    for attempt in range(6):
        try:
            if _W["conn"] is None:
                u = _W["servers"][(os.getpid() + attempt) % len(_W["servers"])]
                _W["conn"] = http.client.HTTPConnection(u.hostname, u.port or 80, timeout=120)
            _W["conn"].request("GET", path)
            r = _W["conn"].getresponse(); body = r.read()
            if r.status == 200: return body
            err = "HTTP %d" % r.status
        except (OSError, http.client.HTTPException) as e:
            err = repr(e)
        try: _W["conn"].close()
        except Exception: pass
        _W["conn"] = None
        time.sleep(0.5 * (attempt + 1))
    raise RuntimeError("tile %s: %s" % (path, err))

def _work(job):
    """[(region, z, x, y)] -> [(z, x, y, None (land only) | (sha1, deflated))]"""
    out = []
    for reg, z, x, y in job:
        idx = to_indices(_get("/styles/%s/%d/%d/%d.png" % (reg, z, x, y)), _W["lut"])
        if not idx.any(): out.append((z, x, y, None)); continue          # LAND = 0 everywhere
        raw = pack_pixels(idx)
        out.append((z, x, y, (hashlib.sha1(raw).digest(), deflate(raw))))
    return out

# ---------------------------------------------------------------- the pack writer (pure Python: the emulator tests use it too)
class PackWriter:
    """add(z, x, y, digest, blob) in any order; identical digests share one blob; close() writes header + sorted index + blobs.
    The blobs go to `path + '.data'` first (the index size is known only at the end), then are copied behind the index."""
    def __init__(self, path):
        self.path = path; self.tmp = path + ".data"
        os.makedirs(os.path.dirname(os.path.abspath(path)) or ".", exist_ok=True)
        self.f = open(self.tmp, "wb"); self.off = 0
        self.ent = {}; self.blobs = {}; self.unique_bytes = 0
    def add(self, z, x, y, digest, blob):
        if len(blob) > ZMAX_BYTES: raise ValueError("tile %d/%d/%d: %d bytes compressed > %d (map.c)" % (z, x, y, len(blob), ZMAX_BYTES))
        loc = self.blobs.get(digest)
        if loc is None:
            loc = (self.off, len(blob)); self.blobs[digest] = loc
            self.f.write(blob); self.off += len(blob); self.unique_bytes += len(blob)
        self.ent[((z << 24) | x, y)] = loc
    def close(self, zmin, zmax):
        self.f.close()
        keys = sorted(self.ent)
        base = 64 + 16 * len(keys)
        if not keys: raise SystemExit("pmpack: no tiles to write")
        if base + self.off > 0xFFFFFFFF: raise SystemExit("pmpack: the pack would be %d bytes: over the u32 offsets / the FAT32 4 GiB limit" % (base + self.off))
        idx = bytearray(16 * len(keys))
        for i, k in enumerate(keys):
            off, ln = self.ent[k]
            struct.pack_into("<IIII", idx, 16 * i, k[0], k[1], base + off, ln)
        with open(self.path, "wb") as f:
            f.write(mkmap.pack_header(len(keys), zmin, zmax)); f.write(idx)
            with open(self.tmp, "rb") as d: shutil.copyfileobj(d, f, 1 << 22)
        os.remove(self.tmp)
        return base + self.off

# ---------------------------------------------------------------- pack
def cmd_pack(a):
    import multiprocessing as mp
    regs = [parse_region(s) for s in a.region]
    jobs = {}
    for r in regs:
        for z, x, y in region_tiles(r): jobs[(z, x, y)] = r["name"]                     # (the later region wins)
    keys = sorted(jobs)
    zmin = min(k[0] for k in keys); zmax = max(k[0] for k in keys)
    per_z = {}
    for k in keys: per_z.setdefault(k[0], [0, 0, 0, 0])[0] += 1                           # [tiles, land only, stored, bytes of new blobs]
    print("pmpack: %d tiles to render, zoom %d..%d, %d renderers, %d workers" % (len(keys), zmin, zmax, len(a.server), a.jobs), flush=True)
    lut = build_lut()
    chunks = [[(jobs[k],) + k for k in keys[i:i + 32]] for i in range(0, len(keys), 32)]
    pw = PackWriter(a.out)
    t0 = time.time(); tl = t0; done = 0
    with mp.Pool(a.jobs, initializer=_winit, initargs=(a.server, lut.tobytes())) as pool:
        for res in pool.imap_unordered(_work, chunks):
            for z, x, y, t in res:
                st = per_z[z]
                if t is None: st[1] += 1; continue
                before = pw.unique_bytes
                pw.add(z, x, y, t[0], t[1]); st[2] += 1; st[3] += pw.unique_bytes - before
            done += len(res)
            if time.time() - tl > 15:
                tl = time.time(); rate = done / (tl - t0)
                print("pmpack: %d / %d tiles, %.0f tiles/s, %.0f MiB, eta %.0f s" % (done, len(keys), rate, pw.off / 2**20, (len(keys) - done) / rate), flush=True)
    t_render = time.time() - t0
    size = pw.close(zmin, zmax)
    stored = len(pw.ent); uniq = len(pw.blobs)
    print("pmpack: %s: %d bytes (%.1f MiB), %d index entries, %d unique tiles (%d shared entries), %d land-only left out, %.0f s (%.0f tiles/s)"
          % (a.out, size, size / 2**20, stored, uniq, stored - uniq, sum(v[1] for v in per_z.values()), t_render, len(keys) / max(t_render, 1e-9)))
    print(" zoom   tiles  land-only   stored  new blob MiB")
    for z in sorted(per_z):
        v = per_z[z]; print(" %4d %7d %10d %8d %13.1f" % (z, v[0], v[1], v[2], v[3] / 2**20))
    stats = dict(out=a.out, bytes=size, entries=stored, unique=uniq, zmin=zmin, zmax=zmax, render_s=round(t_render, 1), regions=a.region,
                 zoom={z: dict(tiles=v[0], land_only=v[1], stored=v[2], new_blob_bytes=v[3]) for z, v in sorted(per_z.items())})
    with open(a.out + ".json", "w") as f: json.dump(stats, f, indent=1)
    print("pmpack: map data (C) OpenStreetMap contributors, ODbL 1.0. Copy it to the card as \\OPEN705\\MAPS\\MAP.PAK")
    return 0

# ---------------------------------------------------------------- preview
def read_pack(path):
    f = open(path, "rb"); h = f.read(64)
    n, io_, zmin, zmax, px = struct.unpack_from("<IIBBH", h, 8)
    pal = struct.unpack_from("<16H", h, 32)
    f.seek(io_); raw = f.read(16 * n)
    ent = {}
    for i in range(n):
        zx, y, off, ln = struct.unpack_from("<IIII", raw, 16 * i)
        ent[(zx >> 24, zx & 0xFFFFFF, y)] = (off, ln)
    return f, ent, pal, zmin, zmax

def rgb888(c): return (((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31)

def cmd_preview(a):
    import numpy as np
    from PIL import Image
    f, ent, pal, zmin, zmax = read_pack(a.pack)
    lat, lon = (float(v) for v in a.at.split(","))
    wx, wy = mkmap.world(lat, lon, a.zoom)
    cx, cy = int(wx // 256), int(wy // 256); h = a.tiles // 2
    lut = np.array([rgb888(c) for c in pal], dtype=np.uint8)
    land = np.array(rgb888(mkmap.rgb565(mkmap.RGB[LAND])), dtype=np.uint8); grid = np.array((190, 186, 176), dtype=np.uint8)
    img = np.zeros((256 * a.tiles, 256 * a.tiles, 3), dtype=np.uint8); found = 0
    for j in range(a.tiles):
        for i in range(a.tiles):
            k = (a.zoom, cx - h + i, cy - h + j); e = ent.get(k)
            sub = img[256 * j:256 * j + 256, 256 * i:256 * i + 256]
            if e is None:
                sub[:] = land; sub[0, :] = grid; sub[:, 0] = grid; continue
            f.seek(e[0]); raw = zlib.decompress(f.read(e[1]), -15)
            b = np.frombuffer(raw, dtype=np.uint8).reshape(256, 128)
            p = np.empty((256, 256), dtype=np.uint8); p[:, 0::2] = b >> 4; p[:, 1::2] = b & 15
            sub[:] = lut[p]; found += 1
    Image.fromarray(img).save(a.out)
    print("pmpack: %s: z%d around %s (tile %d/%d), %d of %d tiles in the pack" % (a.out, a.zoom, a.at, cx, cy, found, a.tiles * a.tiles))
    return 0

def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("pack"); p.add_argument("--region", action="append", required=True); p.add_argument("--server", action="append", required=True)
    p.add_argument("--out", default="out/maps/MAP.PAK"); p.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    q = sp.add_parser("preview"); q.add_argument("pack"); q.add_argument("--at", required=True); q.add_argument("--zoom", type=int, required=True)
    q.add_argument("--out", required=True); q.add_argument("--tiles", type=int, default=3)
    a = ap.parse_args(argv)
    return cmd_pack(a) if a.cmd == "pack" else cmd_preview(a)

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
