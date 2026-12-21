#!/usr/bin/env python3
"""open705 - offline map packs for the radio's MAP screen (docs/APRS.md 5), made from OpenStreetMap DATA (never from tile servers).

    tools/maps/mkmap.sh <extract.osm.pbf | .osm> --center LAT,LON --radius KM [--zoom 6-14] [--out out/maps/MAP.PAK]
    python3 tools/maps/mkmap.py <file.osm> --bbox S,W,N,E --zoom 11-13 --out MAP.PAK          (an .osm XML extract: no other tool)
    python3 tools/maps/mkmap.py --estimate --center 51.1,17.03 --radius 50 --zoom 6-14       (tiles and card space, nothing made)

Input: an OSM XML file (.osm) - e.g. what `osmium extract` / `osmium tags-filter` / `osmium cat` make of a Geofabrik .osm.pbf
(mkmap.sh does that in its container, tools/maps/Dockerfile). Pure Python 3 + zlib, no other module: the same pack bytes everywhere.
Style (4-bit palette, 256 x 256 Web Mercator tiles, z / x / y as the slippy maps): land, water areas + rivers, built-up areas, woods /
parks, minor / major roads (major with a casing), motorways, railways, coastline as a line, place names (city / town from zoom 8,
village from 11, suburb / hamlet from 13) in a 5 x 7 pixel font (letters folded to A-Z: the radio's map is a sketch, not a cartography).
Output: one pack, \\OPEN705\\MAPS\\MAP.PAK on the card (format: main/firmware/app/map.c): header, palette, sorted index, raw-deflate tiles.
Empty tiles (land only) are left out: the radio draws a missing tile as plain land.
Licence of the result: (C) OpenStreetMap contributors, ODbL 1.0 (https://www.openstreetmap.org/copyright): the radio shows it on the map. """
import math, os, struct, sys, zlib
import xml.etree.ElementTree as ET

RGB = [(232, 228, 218), (156, 192, 226), (214, 206, 196), (190, 214, 170), (255, 255, 255), (176, 140, 90), (250, 214, 140),
       (226, 120, 90), (110, 110, 110), (190, 150, 190), (30, 30, 30), (255, 255, 255), (100, 140, 190), (200, 200, 200), (0, 0, 0), (255, 0, 255)]
LAND, WATER, BUILT, GREEN, MINOR, CASING, MAJOR, MOTORWAY, RAIL, BORDER, TEXT, HALO, COAST = range(13)
def rgb565(c): return ((c[0] & 0xF8) << 8) | ((c[1] & 0xFC) << 3) | (c[2] >> 3)

# ---------------------------------------------------------------- a 5 x 7 font (A-Z, 0-9, space, - .)
FONT = {
 'A': "01110 10001 10001 11111 10001 10001 10001", 'B': "11110 10001 10001 11110 10001 10001 11110", 'C': "01110 10001 10000 10000 10000 10001 01110",
 'D': "11110 10001 10001 10001 10001 10001 11110", 'E': "11111 10000 10000 11110 10000 10000 11111", 'F': "11111 10000 10000 11110 10000 10000 10000",
 'G': "01110 10001 10000 10111 10001 10001 01111", 'H': "10001 10001 10001 11111 10001 10001 10001", 'I': "01110 00100 00100 00100 00100 00100 01110",
 'J': "00111 00010 00010 00010 00010 10010 01100", 'K': "10001 10010 10100 11000 10100 10010 10001", 'L': "10000 10000 10000 10000 10000 10000 11111",
 'M': "10001 11011 10101 10101 10001 10001 10001", 'N': "10001 10001 11001 10101 10011 10001 10001", 'O': "01110 10001 10001 10001 10001 10001 01110",
 'P': "11110 10001 10001 11110 10000 10000 10000", 'Q': "01110 10001 10001 10001 10101 10010 01101", 'R': "11110 10001 10001 11110 10100 10010 10001",
 'S': "01111 10000 10000 01110 00001 00001 11110", 'T': "11111 00100 00100 00100 00100 00100 00100", 'U': "10001 10001 10001 10001 10001 10001 01110",
 'V': "10001 10001 10001 10001 10001 01010 00100", 'W': "10001 10001 10001 10101 10101 10101 01010", 'X': "10001 10001 01010 00100 01010 10001 10001",
 'Y': "10001 10001 01010 00100 00100 00100 00100", 'Z': "11111 00001 00010 00100 01000 10000 11111",
 '0': "01110 10001 10011 10101 11001 10001 01110", '1': "00100 01100 00100 00100 00100 00100 01110", '2': "01110 10001 00001 00010 00100 01000 11111",
 '3': "11111 00010 00100 00010 00001 10001 01110", '4': "00010 00110 01010 10010 11111 00010 00010", '5': "11111 10000 11110 00001 00001 10001 01110",
 '6': "00110 01000 10000 11110 10001 10001 01110", '7': "11111 00001 00010 00100 01000 01000 01000", '8': "01110 10001 10001 01110 10001 10001 01110",
 '9': "01110 10001 10001 01111 00001 00010 01100", '-': "00000 00000 00000 11111 00000 00000 00000", '.': "00000 00000 00000 00000 00000 01100 01100",
 ' ': "00000 00000 00000 00000 00000 00000 00000"}
FOLD = {'ą': 'A', 'ć': 'C', 'ę': 'E', 'ł': 'L', 'ń': 'N', 'ó': 'O', 'ś': 'S', 'ź': 'Z', 'ż': 'Z', 'ä': 'A', 'ö': 'O', 'ü': 'U', 'ß': 'S', 'é': 'E',
        'è': 'E', 'á': 'A', 'í': 'I', 'ú': 'U', 'č': 'C', 'š': 'S', 'ž': 'Z', 'ř': 'R', 'ě': 'E', 'ý': 'Y', 'ů': 'U', 'ť': 'T', 'ď': 'D', 'ň': 'N'}
def fold(t):
    out = []
    for ch in t:
        u = FOLD.get(ch.lower()) or ch.upper()
        out.append(u if u in FONT else (" " if not u.isalnum() else ""))
    return "".join(out)

# ---------------------------------------------------------------- projection
def world(lat, lon, z):
    s = math.sin(math.radians(max(-85.0511, min(85.0511, lat))))
    n = 256.0 * (1 << z)
    return (lon + 180.0) / 360.0 * n, (0.5 - math.log((1 + s) / (1 - s)) / (4 * math.pi)) * n
def tile_range(bbox, z):
    s, w, n, e = bbox
    x0, y0 = world(n, w, z); x1, y1 = world(s, e, z)
    return int(x0 // 256), int(y0 // 256), int(x1 // 256), int(y1 // 256)

# ---------------------------------------------------------------- OSM XML
def load_osm(path):
    nodes, ways, places = {}, [], []
    for ev, el in ET.iterparse(path, events=("end",)):
        if el.tag == "node":
            nid = el.get("id"); lat, lon = float(el.get("lat")), float(el.get("lon")); nodes[nid] = (lat, lon)
            tags = {t.get("k"): t.get("v") for t in el.findall("tag")}
            if tags.get("place") in ("city", "town", "village", "suburb", "hamlet") and tags.get("name"): places.append((lat, lon, tags["place"], tags["name"]))
            el.clear()
        elif el.tag == "way":
            refs = [nd.get("ref") for nd in el.findall("nd")]
            tags = {t.get("k"): t.get("v") for t in el.findall("tag")}
            k = classify(tags)
            if k: ways.append((k, refs))
            el.clear()
    out = []
    for k, refs in ways:
        pts = [nodes[r] for r in refs if r in nodes]
        if len(pts) >= 2: out.append((k, pts))
    return out, places

ROADS = {"motorway": "motorway", "trunk": "motorway", "motorway_link": "major", "trunk_link": "major", "primary": "major", "primary_link": "major",
         "secondary": "major", "secondary_link": "major", "tertiary": "minor", "tertiary_link": "minor", "unclassified": "minor", "residential": "minor",
         "living_street": "minor", "service": "minor_z14", "road": "minor"}
def classify(t):
    if t.get("natural") == "coastline": return "coast"
    if t.get("natural") == "water" or t.get("waterway") == "riverbank" or t.get("landuse") in ("reservoir", "basin") or t.get("water"): return "water"
    if t.get("waterway") in ("river", "canal"): return "river"
    if t.get("waterway") == "stream": return "stream"
    if t.get("landuse") in ("residential", "commercial", "industrial", "retail") or t.get("place") in ("city", "town"): return "built"
    if t.get("landuse") in ("forest", "meadow", "grass", "recreation_ground") or t.get("natural") == "wood" or t.get("leisure") in ("park", "nature_reserve"): return "green"
    if t.get("railway") in ("rail", "light_rail", "narrow_gauge") and t.get("service") is None: return "rail"
    if t.get("highway") in ROADS: return ROADS[t["highway"]]
    return None

# ---------------------------------------------------------------- the rasterizer (one 256 x 256 tile, palette indices)
class Tile:
    def __init__(self): self.p = bytearray([LAND]) * 65536; self.used = False
    def fill(self, poly, c):                                  # even-odd scanline fill, pixel centres
        ys = [y for x, y in poly]
        y0, y1 = max(0, int(math.floor(min(ys)))), min(255, int(math.ceil(max(ys))))
        n = len(poly)
        for y in range(y0, y1 + 1):
            yc = y + 0.5; xs = []
            for i in range(n):
                xa, ya = poly[i]; xb, yb = poly[(i + 1) % n]
                if (ya <= yc) != (yb <= yc): xs.append(xa + (yc - ya) * (xb - xa) / (yb - ya))
            xs.sort()
            for i in range(0, len(xs) - 1, 2):
                a, b = max(0, int(math.ceil(xs[i] - 0.5))), min(255, int(math.floor(xs[i + 1] - 0.5)))
                if a <= b: self.p[y * 256 + a:y * 256 + b + 1] = bytes([c]) * (b - a + 1); self.used = True
    def line(self, pts, w, c):                                # pixels within w / 2 of a segment
        r = w / 2.0
        for (xa, ya), (xb, yb) in zip(pts, pts[1:]):
            if max(xa, xb) < -r or min(xa, xb) > 256 + r or max(ya, yb) < -r or min(ya, yb) > 256 + r: continue
            dx, dy = xb - xa, yb - ya; L2 = dx * dx + dy * dy or 1e-9
            for y in range(max(0, int(min(ya, yb) - r)), min(255, int(max(ya, yb) + r)) + 1):
                for x in range(max(0, int(min(xa, xb) - r)), min(255, int(max(xa, xb) + r)) + 1):
                    px, py = x + 0.5 - xa, y + 0.5 - ya
                    t = max(0.0, min(1.0, (px * dx + py * dy) / L2))
                    ex, ey = px - t * dx, py - t * dy
                    if ex * ex + ey * ey <= r * r: self.p[y * 256 + x] = c; self.used = True
    def text(self, x, y, s, c=TEXT, halo=HALO):
        s = fold(s)[:20]; W = 6 * len(s) - 1; x0, y0 = int(x - W / 2), int(y - 3)
        for pass_, col in ((0, halo), (1, c)):
            for i, ch in enumerate(s):
                rows = FONT.get(ch, FONT[' ']).split()
                for ry, row in enumerate(rows):
                    for rx, bit in enumerate(row):
                        if bit != '1': continue
                        for ox, oy in (((-1, 0), (1, 0), (0, -1), (0, 1)) if pass_ == 0 else ((0, 0),)):
                            px, py = x0 + 6 * i + rx + ox, y0 + ry + oy
                            if 0 <= px < 256 and 0 <= py < 256: self.p[py * 256 + px] = col; self.used = True
    def packed(self):
        p = self.p
        return bytes((p[i] << 4) | p[i + 1] for i in range(0, 65536, 2))

def widths(z):
    k = max(0.6, 1.0 + (z - 12) * 0.5)
    return dict(motorway=3.5 * k, major=2.6 * k, minor=1.2 * k if z >= 12 else 0, minor_z14=1.0 * k if z >= 14 else 0, rail=1.0 * k if z >= 9 else 0,
                river=2.2 * k if z >= 8 else 0, stream=0.9 * k if z >= 13 else 0, coast=1.2)

def render(z, tx, ty, feats, places):
    t = Tile(); ox, oy = tx * 256, ty * 256; w = widths(z)
    proj = {}
    def pts(f):
        k = id(f)
        if k not in proj: proj[k] = [(world(a, b, z)[0] - ox, world(a, b, z)[1] - oy) for a, b in f[1]]
        return proj[k]
    order = (("built", "fill", BUILT), ("green", "fill", GREEN), ("water", "fill", WATER), ("river", "line", WATER), ("stream", "line", WATER),
             ("coast", "line", COAST), ("rail", "line", RAIL), ("minor_z14", "line", MINOR), ("minor", "line", MINOR), ("major", "case", MAJOR), ("motorway", "case", MOTORWAY))
    for kind, how, col in order:
        if how != "fill" and not w.get(kind): continue
        if kind in ("built", "green") and z < 9: continue
        for f in feats:
            if f[0] != kind: continue
            p = pts(f)
            xs = [a for a, b in p]; ys = [b for a, b in p]
            if max(xs) < -8 or min(xs) > 264 or max(ys) < -8 or min(ys) > 264: continue
            if how == "fill":
                if len(p) >= 3: t.fill(p, col)
            elif how == "case": t.line(p, w[kind] + 1.6, CASING); t.line(p, w[kind], col)
            else: t.line(p, w[kind], col)
    for lat, lon, kind, name in places:
        if (kind in ("city", "town") and z >= 8) or (kind == "village" and z >= 11) or (kind in ("suburb", "hamlet") and z >= 13):
            x, y = world(lat, lon, z)
            if -60 < x - ox < 316 and -10 < y - oy < 266: t.text(x - ox, y - oy, name)
    return t

def parse_zoom(s):
    a, _, b = s.partition("-"); return int(a), int(b or a)
def bbox_of(center, radius_km):
    lat, lon = center; d = radius_km / 111.32
    return (lat - d, lon - d / max(0.05, math.cos(math.radians(lat))), lat + d, lon + d / max(0.05, math.cos(math.radians(lat))))

def pack_header(ntiles, zmin, zmax, idx_off=64):
    """the 64-byte pack header (main/firmware/app/map.c): magic, tiles, index offset, zoom range, 256 px, flags 0, the RGB565 palette
    (shared with tools/maps/pmpack.py)"""
    hdr = bytearray(64); hdr[0:8] = b"O7MAP1\0\0"
    struct.pack_into("<IIBBHI", hdr, 8, ntiles, idx_off, zmin, zmax, 256, 0)
    for i, c in enumerate(RGB): struct.pack_into("<H", hdr, 32 + 2 * i, rgb565(c))
    return hdr

def write_pack(path, tiles, zmin, zmax):
    """tiles: {(z, x, y): packed 32768 bytes} -> the pack (main/firmware/app/map.c)"""
    keys = sorted(tiles, key=lambda k: ((k[0] << 24) | k[1], k[2]))
    blobs = []; off = 64 + 16 * len(keys); idx = bytearray()
    for k in keys:
        c = zlib.compressobj(9, zlib.DEFLATED, -15); b = c.compress(tiles[k]) + c.flush()
        idx += struct.pack("<IIII", (k[0] << 24) | k[1], k[2], off, len(b)); blobs.append(b); off += len(b)
    hdr = pack_header(len(keys), zmin, zmax)
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "wb") as f:
        f.write(hdr); f.write(idx)
        for b in blobs: f.write(b)
    return off

def estimate(bbox, zmin, zmax, kb_per_tile=(1.0, 6.0)):
    tot = 0; rows = []
    for z in range(zmin, zmax + 1):
        x0, y0, x1, y1 = tile_range(bbox, z); n = (x1 - x0 + 1) * (y1 - y0 + 1); tot += n
        rows.append((z, n, n * kb_per_tile[0], n * kb_per_tile[1]))
    return rows, tot

def main(argv):
    import argparse
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("osm", nargs="?")
    ap.add_argument("--center"); ap.add_argument("--radius", type=float, default=30.0); ap.add_argument("--bbox")
    ap.add_argument("--zoom", default="6-14"); ap.add_argument("--out", default="out/maps/MAP.PAK")
    ap.add_argument("--estimate", action="store_true"); ap.add_argument("--keep-empty", action="store_true")
    a = ap.parse_args(argv)
    zmin, zmax = parse_zoom(a.zoom)
    if not 0 <= zmin <= zmax <= 18: sys.exit("zoom 0..18")
    if a.bbox: bbox = tuple(float(v) for v in a.bbox.split(","))
    elif a.center: bbox = bbox_of(tuple(float(v) for v in a.center.split(",")), a.radius)
    else: sys.exit("--center LAT,LON (with --radius KM) or --bbox S,W,N,E")
    rows, tot = estimate(bbox, zmin, zmax)
    if a.estimate or not a.osm:
        print("zoom  tiles   card space (1 .. 6 KiB a tile)")
        for z, n, lo, hi in rows: print("%4d %7d   %8.1f .. %8.1f KiB" % (z, n, lo, hi))
        print("total %d tiles, at most %.1f MiB (land-only tiles are left out)" % (tot, rows and sum(r[3] for r in rows) / 1024))
        return 0
    feats, places = load_osm(a.osm)
    print("mkmap: %s: %d ways, %d places, bbox %s, zoom %d..%d, %d tiles to render" % (a.osm, len(feats), len(places), ",".join("%.4f" % v for v in bbox), zmin, zmax, tot))
    tiles = {}; empty = 0
    for z in range(zmin, zmax + 1):
        x0, y0, x1, y1 = tile_range(bbox, z)
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                t = render(z, x, y, feats, places)
                if t.used or a.keep_empty: tiles[(z, x, y)] = t.packed()
                else: empty += 1
        print("  z%d: %d tiles so far" % (z, len(tiles)))
    size = write_pack(a.out, tiles, zmin, zmax)
    print("mkmap: %s: %d tiles (%d empty left out), %d bytes (%.1f MiB). Copy it to the card as \\OPEN705\\MAPS\\MAP.PAK" % (a.out, len(tiles), empty, size, size / 1048576.0))
    print("mkmap: map data (C) OpenStreetMap contributors, ODbL 1.0")
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
