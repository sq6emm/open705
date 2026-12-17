#!/usr/bin/env python3
"""mkimage.py <raw 0x08002000.. binary> <out>: application image of the sub diagnostic firmware.

Checks what ICOM's boot block relies on, fills in the CRC-32 the self test compares against
(0x0800FFF0, over 0x08002000..0x0800FFEF) and writes exactly 0xE000 bytes (0x08002000..0x0800FFFF).
The output depends only on the input bytes."""
import struct, sys, zlib

raw = bytearray(open(sys.argv[1], 'rb').read())
assert len(raw) == 0xE000, 'image must cover 0x08002000..0x0800FFFF, got %#x bytes' % len(raw)
crc0, ver0, ver, mark = struct.unpack_from('<4I', raw, 0xDFF0)
assert crc0 == 0
assert mark == 0x08000F4C, 'word at 0x0800FFFC must point at "Icom Inc" in the boot block'
for name, p in (('0xFFF4', ver0), ('0xFFF8', ver)):
    assert 0x08002000 <= p < 0x0800FFE8, '%s pointer outside the image' % name
z = bytes(raw[ver0 - 0x08002000:ver0 - 0x08002000 + 8])
assert z == b'0.00-000', 'version text at *(0x0800FFF4) must parse to 0, is %r' % z
for n in range(46):                                   # exception slots the boot block's vectors use
    op = struct.unpack_from('<H', raw, 10 * n)[0]
    assert op & 0xF800 == 0xE000, 'slot %d is not a branch' % n
assert raw[0x20C:0x20E] == bytes([0x72, 0xB6]), 'entry at 0x0800220C must start with cpsid i'
struct.pack_into('<I', raw, 0xDFF0, zlib.crc32(bytes(raw[:0xDFF0])) & 0xFFFFFFFF)
open(sys.argv[2], 'wb').write(raw)
used = max(i for i in range(0xDFF0) if raw[i]) + 1
print('%s: %d bytes used of %d, crc %08x' % (sys.argv[2], used, 0xDFF0, struct.unpack_from('<I', raw, 0xDFF0)[0]))
