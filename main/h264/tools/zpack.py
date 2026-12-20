#!/usr/bin/env python3
"""zpack.py - compress the DATV video module image for the firmware (main/h264/vdm.h; unpacked by main/firmware/rtcore/inflate.c).
open705, GPL-3.0-or-later.

    zpack.py <vdm.bin> <out.z>

Output: 16-byte header (magic b"VDMZ", raw length, CRC-32 of the raw image (zlib.crc32), compressed length; little endian) followed
by the image as raw deflate (RFC 1951, no zlib header), level 9."""
import struct, sys, zlib

raw = open(sys.argv[1], "rb").read()
c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
z = c.compress(raw) + c.flush()
open(sys.argv[2], "wb").write(b"VDMZ" + struct.pack("<III", len(raw), zlib.crc32(raw) & 0xFFFFFFFF, len(z)) + z)
print("zpack: %s %d -> %d bytes (%.0f %%)" % (sys.argv[1], len(raw), len(z), 100.0 * len(z) / max(1, len(raw))))
