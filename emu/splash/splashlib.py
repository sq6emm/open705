"""The shared start screen (main/common/splash.h, layout spec tools/splashgen.py) seen from the tests: the generated header
main/common/splash_art.h read back, the shared region rendered on the host with the same arithmetic as splash_draw_region(),
PNG in / out (no Pillow in the tools container) and the region comparison used by
emu/uimodel/test_display.py `splash`, emu/fw/test_fw_boot.py `splash` and emu/splash/test_splash.py."""
import os, re, struct, zlib

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
ART = os.path.join(ROOT, "main", "common", "splash_art.h")
GOLDEN = os.path.join(HERE, "golden")
OUT = os.path.join(ROOT, "out", "splash")
UPDATE = os.environ.get("GOLDEN_UPDATE") == "1"
_art = {}


def art():
    """-> dict: the SPLASH_* numbers (without the prefix) + 'bm': [(x, y, w, h, lut[16], bits)]"""
    if not _art:
        src = open(ART).read()
        for k, v in re.findall(r"#define SPLASH_(\w+)\s+(0x[0-9A-Fa-f]+|\d+)", src): _art[k] = int(v, 0)
        _art["RULE_C"] = _art[re.search(r"#define SPLASH_RULE_C\s+SPLASH_(\w+)", src).group(1)]
        bits = {n: bytes(int(v, 16) for v in re.findall(r"0x([0-9a-f]{2})", b))
                for n, b in re.findall(r"splash_(\w+)_bits\[\d+\] = \{(.*?)\n\};", src, re.S)}
        _art["bm"] = [(int(x), int(y), int(w), int(h), [int(v, 16) for v in lut.split(",")], bits[n])
                      for x, y, w, h, lut, n in re.findall(r"\{ (\d+), (\d+), (\d+), (\d+), \{ ([^}]*) \}, splash_(\w+)_bits \}", src)]
        assert len(_art["bm"]) == _art["NBM"] == 2, "splash_art.h: %d bitmaps" % len(_art["bm"])
    return _art


def region565():
    """rows 0 .. REGION_H-1 as splash_draw_region() writes them (RGB565 values)"""
    a = art()
    W = a["W"]
    p = [[a["BG"]] * W for _ in range(a["REGION_H"])]
    for x, y, w, h, lut, bits in a["bm"]:
        for j in range(h):
            for i in range(w):
                k = j * w + i
                v = (bits[k >> 1] >> (0 if k & 1 else 4)) & 15
                if v: p[y + j][x + i] = lut[v]
    for j in range(a["RULE_H"]):
        for i in range(a["RULE_W"]): p[a["RULE_Y"] + j][a["RULE_X"] + i] = a["RULE_C"]
    return p


def rgb(p): return ((p >> 11) * 255 // 31, (p >> 5 & 63) * 255 // 63, (p & 31) * 255 // 31)   # as uimodel/board.py framebuffer() widens


def region_rgb():
    if "rgb" not in _art: _art["rgb"] = [[rgb(v) for v in row] for row in region565()]
    return _art["rgb"]


def write_png(path, w, h, rows):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    raw = b"".join(b"\0" + bytes(c for px in row for c in px) for row in rows)
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    tmp = "%s.%d.tmp" % (path, os.getpid())                          # (atomic: several suites write out/splash/ and read it back)
    with open(tmp, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
    os.replace(tmp, path)


def read_png(path):
    """8-bit RGB / RGBA, not interlaced -> (w, h, rows of (r, g, b))"""
    d = open(path, "rb").read()
    assert d[:8] == b"\x89PNG\r\n\x1a\n", path
    pos, idat, w = 8, b"", 0
    while pos < len(d):
        n, t = struct.unpack(">I4s", d[pos:pos + 8])
        body = d[pos + 8:pos + 8 + n]
        if t == b"IHDR":
            w, h, bd, ct, _, _, il = struct.unpack(">IIBBBBB", body)
            assert bd == 8 and ct in (2, 6) and il == 0, "%s: only 8-bit RGB(A)" % path
            bpp = 3 if ct == 2 else 4
        elif t == b"IDAT": idat += body
        pos += 12 + n
    raw, stride, rows, prev = zlib.decompress(idat), w * bpp, [], bytearray(w * bpp)
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0; b = prev[i]; c = prev[i - bpp] if i >= bpp else 0
            if f == 1: line[i] = (line[i] + a) & 255
            elif f == 2: line[i] = (line[i] + b) & 255
            elif f == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append([tuple(line[i * bpp:i * bpp + 3]) for i in range(w)]); prev = line
    return w, h, rows


def diff_count(a, b, y0=0, y1=None, mask_rows=()):
    """pixels that differ between two pictures (rows of (r, g, b)) in rows y0 .. y1-1 outside mask_rows (ranges)"""
    y1 = len(a) if y1 is None else y1
    return sum(1 for y in range(y0, y1) if not any(lo <= y < hi for lo, hi in mask_rows) for x in range(len(a[y])) if a[y][x] != b[y][x])


def check_region(pix, what):
    """the region of a screenshot against the host render of splash_art.h: [] or a message"""
    n = diff_count(pix, region_rgb(), 0, art()["REGION_H"])
    return ["%s: %d pixels of the shared region (rows 0..%d) differ from main/common/splash_art.h" % (what, n, art()["REGION_H"] - 1)] if n else []


def check_golden(name, pix, mask_rows=()):
    """the whole screenshot against emu/splash/golden/<name>.png, exactly outside mask_rows; GOLDEN_UPDATE=1 writes it"""
    path = os.path.join(GOLDEN, name + ".png")
    if UPDATE:
        write_png(path, len(pix[0]), len(pix), pix); return []
    if not os.path.exists(path): return ["no golden emu/splash/golden/%s.png (GOLDEN_UPDATE=1 writes it)" % name]
    n = diff_count(read_png(path)[2], pix, mask_rows=mask_rows)
    return ["%s: %d pixels differ from emu/splash/golden/%s.png (mask rows %s)" % (name, n, name, list(mask_rows))] if n else []
