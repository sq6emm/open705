#!/usr/bin/env python3
"""mkbl.py <raw 0x08000000.. binary> <slot A|B> <out>: finish the sub-CPU bootloader image (8 KiB).

Checks the fixed addresses everything else relies on, that the pages ICOM's boot block needs on its way to
the application carry nothing but veneers and the compatibility texts, fills in the boot path page mask and
the CRC-32 of the descriptor (0x08001FC0) and writes exactly 0x2000 bytes. The output depends only on the input."""
import struct, sys, zlib

PAGE = 128
SLOT = {'A': (0x0A80, 5), 'B': (0x0180, 5)}          # reset core: first byte, pages
X_PAGE = 0x0E00 // PAGE                              # page 28: holds the reset entry 0x08000E70
ICOM_PATH = {0, 1, 2, 16, 17, 26, 27, 28, 29, 30}    # ICOM's boot block, reset -> application (emu/test_subbl.py traces it)


def vector_table():
    words = [0x20002000, 0x08000E71] + [0x08002001 + 10 * (n - 2) for n in range(2, 48)]
    return struct.pack('<48I', *words) + bytes(0x40)


def path_mask(slot):
    first, n = SLOT[slot]
    pages = {0, 1, X_PAGE} | set(range(first // PAGE, first // PAGE + n))
    return sum(1 << p for p in pages), pages


def finish(raw, slot):
    img = bytearray(raw)
    assert len(img) == 0x2000, 'boot region image must be 0x2000 bytes, got %#x' % len(img)
    assert img[:0x100] == vector_table(), 'pages 0/1 must be the fixed vector table'
    assert img[0xEF8:0xF00] == b'0.00-000'
    assert img[0xF04:0xF0E] == b'CTCSS AGC\0'
    assert img[0xF4C:0xF54] == b'Icom Inc'
    assert struct.unpack_from('<I', img, 0x1FFC)[0] == 0x08000F04
    for a in (0x100, 0x7BC, 0x8D4, 0x8F0, 0xA58, 0xE70):                 # ldr rX, [pc, #0]; bx rX; .word target
        op, bx, tgt = struct.unpack_from('<HHI', img, a)
        assert op & 0xF8FF == 0x4800 and bx & 0xFF87 == 0x4700, 'no veneer at %#x' % a
        assert 0x08000000 < tgt < 0x08002000 and tgt & 1, 'veneer target at %#x' % a
    assert not any(img[0xE00:0xE70]) and not any(img[0xE78:0xE80]), 'page 0x0E00 must be empty but for the reset jump'
    allowed = {(0x100, 8), (0x8D4, 8), (0x8F0, 8), (0xEF8, 8), (0xF04, 10), (0xF4C, 8)}
    for p in ICOM_PATH - {0, 1, X_PAGE}:
        chunk = bytearray(img[p * PAGE:(p + 1) * PAGE])
        for a, n in allowed:
            if p * PAGE <= a < (p + 1) * PAGE:
                chunk[a - p * PAGE:a - p * PAGE + n] = bytes(n)
        assert not any(chunk), 'page %d (ICOM boot path) holds bootloader code or data' % p
    first, n = SLOT[slot]
    tgt = struct.unpack_from('<I', img, 0xE74)[0]
    assert first <= (tgt & ~1) - 0x08000000 < first + n * PAGE, 'reset jump does not go to core slot %s' % slot
    assert img[0x1FC0:0x1FC4] == b'O7SB' and img[0x1FC6] == ord(slot), 'descriptor'
    mask, pages = path_mask(slot)
    struct.pack_into('<Q', img, 0x1FC8, mask)
    struct.pack_into('<I', img, 0x1FDC, 0)
    struct.pack_into('<I', img, 0x1FDC, zlib.crc32(bytes(img)) & 0xFFFFFFFF)
    assert not (pages & ICOM_PATH) - {0, 1, X_PAGE}, 'boot paths of ICOM and this bootloader share a page'
    return bytes(img), pages


if __name__ == '__main__':
    raw = open(sys.argv[1], 'rb').read()
    img, pages = finish(raw, sys.argv[2])
    open(sys.argv[3], 'wb').write(img)
    used = sum(1 for p in range(64) if any(img[p * PAGE:(p + 1) * PAGE]))
    print('%s: slot %s, boot path pages %s, %d of 64 pages used, crc %08x' %
          (sys.argv[3], sys.argv[2], sorted(pages), used, zlib.crc32(img) & 0xFFFFFFFF))
