#!/usr/bin/env python3
"""mkbbw.py: assemble a boot-region writer (BBW) application image with its job.

  mkbbw.py <bbw code 0xE000 bytes> <old region 8 KiB> <new region 8 KiB> <out>

The old region O is what the sub-CPU holds now (the main CPU reads it back through the open stub and picks
the reference image whose CRC-32 matches: ICOM's boot block from the user's .dat, or an open705 bootloader).
Boot path page masks: an open705 bootloader carries its own (descriptor 0x1FC0); ICOM's boot block is known by
its CRC-32. This is the reference for the main-CPU side, which builds the same image at run time (ICOM's boot
block may not be part of any open705 package). Importable: build(code, old, new) -> bytes."""
import struct, sys, zlib

PAGE, NPAGE, XP = 128, 64, 28
ICOM_PATH = (0, 1, 2, 16, 17, 26, 27, 28, 29, 30)     # reset -> application, traced in emu/test_subbl.py
ICOM_BOOT_CRCS = {0x0F92C1C0}                          # IC-705 sub boot block "0.00-000" (radio + 705E140.dat)
JOB, NEW = 0xC000 - 0x2000, 0xC200 - 0x2000            # offsets in the 0xE000-byte application image


class JobError(Exception):
    pass


def crc(b):
    return zlib.crc32(bytes(b)) & 0xFFFFFFFF


def region_mask(img):
    """boot path page mask of a boot region image, or JobError"""
    if len(img) != 0x2000:
        raise JobError('region must be 0x2000 bytes')
    if img[0x1FC0:0x1FC4] == b'O7SB':
        z = bytearray(img)
        struct.pack_into('<I', z, 0x1FDC, 0)
        if crc(z) != struct.unpack_from('<I', img, 0x1FDC)[0]:
            raise JobError('open705 bootloader descriptor CRC wrong')
        return struct.unpack_from('<Q', img, 0x1FC8)[0]
    if crc(img) in ICOM_BOOT_CRCS:
        return sum(1 << p for p in ICOM_PATH)
    raise JobError('unknown boot region (crc %08x)' % crc(img))


def build(code, old, new):
    if len(code) != 0xE000:
        raise JobError('BBW code image must be 0xE000 bytes')
    mo, mn = region_mask(old), region_mask(new)
    both = mo & mn & ~((1 << 0) | (1 << 1) | (1 << XP))
    if both:
        raise JobError('boot paths share pages %s' % [p for p in range(NPAGE) if both >> p & 1])
    if not (mo >> XP & 1 and mn >> XP & 1):
        raise JobError('a boot path does not go through page %d' % XP)
    if old[:0x100] != new[:0x100]:
        raise JobError('vector table pages differ')
    img = bytearray(code)
    if any(img[JOB:NEW + 0x2000]) or any(img[0xDFF0 - 0:0xDFF4]):
        raise JobError('code image has data in the job area or a CRC already')
    job = struct.pack('<II QQ II', 0x5742374F, 1, mo, mn, crc(new), crc(old))
    job += b''.join(struct.pack('<I', crc(old[p * PAGE:(p + 1) * PAGE])) for p in range(NPAGE))
    img[JOB:JOB + len(job)] = job
    img[NEW:NEW + 0x2000] = new
    struct.pack_into('<I', img, 0xDFF0, crc(img[:0xDFF0]))
    return bytes(img)


if __name__ == '__main__':
    code, old, new = (open(f, 'rb').read() for f in sys.argv[1:4])
    try:
        out = build(code, old, new)
    except JobError as e:
        sys.exit('mkbbw: %s' % e)
    open(sys.argv[4], 'wb').write(out)
    print('%s: job %08x -> %08x, crc %08x' % (sys.argv[4], crc(old), crc(new), struct.unpack_from('<I', out, 0xDFF0)[0]))
