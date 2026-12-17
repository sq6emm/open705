#!/usr/bin/env python3
"""Frame buffer dump -> PNG (plain Python, runs on the PC).

After a display probe has returned, its frame buffer is still in the radio's RAM:
    tools/gdbtool/svc705.py get 0x20900000 261120 fb.bin
    python3 emu/uimodel/fb2png.py fb.bin fb.png
The PNG is what the LCD should have shown (480x272 RGB565, little-endian words, 960 bytes per line):
compare it with the panel to judge colour order, mirroring and the position of the picture."""
import struct, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from board import write_png

if __name__ == "__main__":
    if len(sys.argv) != 3: sys.exit(__doc__)
    d = open(sys.argv[1], "rb").read()
    if len(d) < 480 * 272 * 2: sys.exit("need %d bytes, got %d" % (480 * 272 * 2, len(d)))
    rows = []
    for y in range(272):
        line = struct.unpack_from("<480H", d, y * 960)
        rows.append([((p >> 11) * 255 // 31, (p >> 5 & 63) * 255 // 63, (p & 31) * 255 // 31) for p in line])
    write_png(sys.argv[2], 480, 272, rows)
    print("%s written" % sys.argv[2])
