#!/usr/bin/env python3
"""A bootloader region image for another ICOM firmware family (docs/REGIONS.md): the SAME bootloader build with only the
32-byte ICOM ID block at body +0x40 replaced (model key + version text, tools/icom_format.py FAMILY). Start code, version
text, build id and every other body byte stay; the body is re-compressed and the header / block-0 CRCs re-computed with
tools/mkbl.py's own pack(). rekey(rekey(img, "JA"), "EU") == img for the pinned images (emu/test_regions.py).

The key decides which radios accept the image: ICOM's SD updater compares it with the running ICOM firmware's key
(package A), the installer with the key of the bootloader in flash (package B), Restore ICOM with the key of the .dat.
mkbl.py stays unchanged (it is hashed into the bootloader build id).

    python3 tools/blrekey.py <bootloader_region.bin> <out.bin> EU|JA
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkbl, icom_format as F


def rekey(img, family):
    """-> the 1 MiB region image whose body carries FAMILY[family]'s ID block (ValueError if img is not a valid region)"""
    h = mkbl.parse(img)
    body = bytearray(mkbl.body_of(img))
    if body[0x50:0x56] != b"SX4075" or F.family_of_key(body[0x40:0x50]) is None:
        raise ValueError("no known ICOM ID block at body +0x40: %r" % bytes(body[0x40:0x60]))
    body[0x40:0x60] = F.FAMILY[family]["id_hdr"]
    boot = bytearray(img[:mkbl.BODY_OFF])
    boot[mkbl.HDR_OFF:mkbl.B0CRC_OFF + 4] = b"\xff" * (mkbl.B0CRC_OFF + 4 - mkbl.HDR_OFF)   # mkbl.block0 writes header + CRC again
    out = mkbl.pack(bytes(boot), bytes(body), h["version"])
    assert mkbl.body_of(out)[0x40:0x60] == F.FAMILY[family]["id_hdr"]
    return out


if __name__ == "__main__":
    if len(sys.argv) != 4 or sys.argv[3] not in F.FAMILY: raise SystemExit(__doc__)
    out = rekey(open(sys.argv[1], "rb").read(), sys.argv[3])
    open(sys.argv[2], "wb").write(out)
    print("bootloader %s -> %s: %s, ID block %r" % (sys.argv[1], sys.argv[2], mkbl.parse(out)["version"], F.FAMILY[sys.argv[3]]["id_hdr"]))
