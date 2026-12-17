#!/usr/bin/env python3
"""Extract the 32-byte Icom ID header (model key + "SX4075 Vx.xx-Xxx") from an official .dat.
The stock SD updater LZSS-decodes the first 0x80 bytes of the main image and compares main[0x40:0x50]
with the radio's model key and main[0x58:0x60] with a minimum version, so the service image must
carry the same 32 bytes at +0x40. They are taken from the user's own official file at build time."""
import struct, sys
sys.path.insert(0, __file__.rsplit("/", 1)[0])
from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress, BOOTSTRAP
raw = open(sys.argv[1], "rb").read()
key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
body, _ = autokey_decode(raw[start:start + 0x20000], start, key, iv)
head, _ = lzss_decompress(body[BOOTSTRAP + 8:], 0x80)
assert head[:8] == bytes.fromhex("18f09fe518f09fe5") and head[0x50:0x56] == b"SX4075", head[0x40:0x60]
open(sys.argv[2], "wb").write(head[0x40:0x60])
print("icom header:", head[0x40:0x60])
