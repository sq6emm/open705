#!/usr/bin/env python3
"""imgtool.py - read-only crops of board photos (Pillow, no network).
  info <src>...                         size of each photo
  ov   <src> <out> [maxdim]             downscaled overview (EXIF orientation applied, metadata dropped)
  crop <src> <out> x y w h [scale] [rot] [enh]   crop in oriented full-res pixels; scale factor, rotation deg CCW, enh=1 autocontrast+sharpen
  grid <src> <outprefix> nx ny [maxdim] overlapping grid of crops, each downscaled to maxdim
"""
import sys
from PIL import Image, ImageOps, ImageFilter
Image.MAX_IMAGE_PIXELS = None
def load(p):
    return ImageOps.exif_transpose(Image.open(p)).convert("RGB")
def save(im, out):
    im.save(out, quality=92)  # new image object: no EXIF carried over
c = sys.argv[1]
if c == "info":
    for p in sys.argv[2:]:
        im = load(p); print(p, im.size)
elif c == "ov":
    im = load(sys.argv[2]); m = int(sys.argv[4]) if len(sys.argv) > 4 else 1600
    im.thumbnail((m, m), Image.LANCZOS); save(im, sys.argv[3])
elif c == "crop":
    im = load(sys.argv[2]); x, y, w, h = map(int, sys.argv[4:8])
    sc = float(sys.argv[8]) if len(sys.argv) > 8 else 1.0
    rot = float(sys.argv[9]) if len(sys.argv) > 9 else 0
    enh = len(sys.argv) > 10 and sys.argv[10] == "1"
    t = im.crop((x, y, x + w, y + h))
    if rot: t = t.rotate(rot, expand=True, resample=Image.BICUBIC)
    if sc != 1.0: t = t.resize((int(t.width * sc), int(t.height * sc)), Image.LANCZOS)
    if enh:
        t = ImageOps.autocontrast(t, cutoff=0.5); t = t.filter(ImageFilter.UnsharpMask(radius=2, percent=160, threshold=2))
    save(t, sys.argv[3])
elif c == "grid":
    im = load(sys.argv[2]); nx, ny = int(sys.argv[4]), int(sys.argv[5]); m = int(sys.argv[6]) if len(sys.argv) > 6 else 1500
    W, H = im.size; cw, ch = int(W / nx * 1.15), int(H / ny * 1.15)
    for j in range(ny):
        for i in range(nx):
            x = min(int(i * W / nx), W - cw); y = min(int(j * H / ny), H - ch)
            t = im.crop((x, y, x + cw, y + ch)); t.thumbnail((m, m), Image.LANCZOS)
            save(t, "%s_g%d%d_x%d_y%d.jpg" % (sys.argv[3], j, i, x, y))
            print("g%d%d x=%d y=%d w=%d h=%d" % (j, i, x, y, cw, ch))
