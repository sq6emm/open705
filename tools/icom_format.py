#!/usr/bin/env python3
"""The few FORMAT bytes of ICOM's IC-705 SD update file (705Exxx.dat / 705Jxxx.dat) that open705 images must carry, as
RE-derived data constants - so that no build step needs ICOM's own file (owner 2026-12-17: the build must not need
705E140.dat; 2026-12-20: the same for the Japanese family, docs/REGIONS.md).

Nothing here is ICOM code: 90 bytes of format fields per firmware family, read once from the official 705E140.dat
(md5 2c9c1d7f3fc80ef173e01d841cd1248a) and 705J140.dat (md5 b605171288db4a74e0992a8f2afcb1c3), and checked against
them whenever those files are present (`check`, emu/test_regions.py).

  ID_HDR      32 bytes at +0x40 of the main image: 16-byte model key + "SX4075 Vx.xx-Xxx" tag. ICOM's SD updater
              LZSS-decodes the first 0x80 bytes of the main image and refuses the file unless the key is the running
              firmware's own (main/bootloader/core/start.S `icom_id`; build/icom_hdr.bin). The key identifies the firmware
              FAMILY: E (all export destinations, Europe / USA / ...) or J (Japan) - docs/REGIONS.md section 1.
  DAT_HEAD    container header [0:0x38]: magic word + the version texts the updater compares with the radio's
              components (tools/mkrelease.py make_container; the layout words at 0x38.. are ours). The J header differs
              from the E one only in byte 0x09 ('J') and in the sub-CPU version text 0x14-0x1B (eight zero bytes:
              J files carry no sub-CPU image).
  DAT_TRAILER the 2-byte trailer after the four MD5 digests (the same in both families).

    icom_format.py hdr <out.bin> [EU|JA]     write the family's ID_HDR (svc build: build/icom_hdr.bin; default EU)
    icom_format.py check <file.dat> [EU|JA]  prove the constants equal the official file's bytes (705E140 / 705J140);
                                             another official file of the family (705E141 / 705J141): family fields only
"""
import hashlib, sys

STOCK_DAT_MD5 = "2c9c1d7f3fc80ef173e01d841cd1248a"

ID_HDR = b"JEBA88IP1BQAY3AV" + b"SX4075 V4.52-E00"

DAT_HEAD = bytes.fromhex(
    "44007755342e35322d453030312e3030"
    "2d303030312e32302d453030312e3431"
    "332e3036332e3030332e303002000000"
    "0202000703110004")

DAT_TRAILER = bytes.fromhex("4075")

# the Japanese family (705J1xx.dat): 705J140.dat, the J counterpart of 705E140.dat
ID_HDR_J = b"Q70RBTXTFUZ0LTF2" + b"SX4075 V4.52-J00"

DAT_HEAD_J = bytes.fromhex(
    "44007755342e35322d4a3030312e3030"
    "2d3030300000000000000000312e3431"
    "332e3036332e3030332e303002000000"
    "0202000703110004")

assert len(ID_HDR) == 0x20 and len(DAT_HEAD) == 0x38 and len(DAT_TRAILER) == 2
assert len(ID_HDR_J) == 0x20 and len(DAT_HEAD_J) == 0x38

FAMILY = {
    "EU": dict(letter="E", id_hdr=ID_HDR, dat_head=DAT_HEAD, trailer=DAT_TRAILER, ref="705E140.dat", ref_md5=STOCK_DAT_MD5),
    "JA": dict(letter="J", id_hdr=ID_HDR_J, dat_head=DAT_HEAD_J, trailer=DAT_TRAILER, ref="705J140.dat",
               ref_md5="b605171288db4a74e0992a8f2afcb1c3"),
}

# official ICOM files the tools and the bootloader know (main/bootloader/core/official_md5.h carries the same MD5s)
KNOWN_ICOM_FILES = [
    dict(name="705E140.dat", family="EU", size=12279020, crc32="fa4739a4", md5="2c9c1d7f3fc80ef173e01d841cd1248a"),
    dict(name="705E141.dat", family="EU", size=12279020, crc32="eca26564", md5="642ea98f39d280e3c921c85694407039"),
    dict(name="705J140.dat", family="JA", size=12259086, crc32="cdffaa3d", md5="b605171288db4a74e0992a8f2afcb1c3"),
    dict(name="705J141.dat", family="JA", size=12259086, crc32="90163999", md5="ed3093d8ac3239e442031782efe4ca7b"),
]


def family_of_key(key):
    """"EU" / "JA" for a 16-byte model key, None for any other"""
    for name, f in FAMILY.items():
        if bytes(key[:16]) == f["id_hdr"][:16]: return name
    return None


def id_hdr_from_dat(raw):
    """ID_HDR as decoded from an official .dat (the former tools/extract_hdr.py)"""
    sys.path.insert(0, __file__.rsplit("/", 1)[0])
    from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress, BOOTSTRAP
    key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    body, _ = autokey_decode(raw[start:start + 0x20000], start, key, iv)
    head, _ = lzss_decompress(body[BOOTSTRAP + 8:], 0x80)
    assert head[:8] == bytes.fromhex("18f09fe518f09fe5") and head[0x50:0x56] == b"SX4075", head[0x40:0x60]
    return bytes(head[0x40:0x60])


def check(raw, family="EU", exact=True):
    """-> list of differences between the family's constants and an official file (empty = equal).
    exact: the file must BE the family's reference (705E140 / 705J140) and every byte must match. Otherwise any file of
    the family: everything but the main version texts (header 0x04-0x0B, ID block tag 0x10-0x1F) must match."""
    f, bad = FAMILY[family], []
    if exact and hashlib.md5(raw).hexdigest() != f["ref_md5"]: bad.append("not the official %s (md5)" % f["ref"])
    keep = lambda b: b[:4] + b[12:] if not exact else b
    if keep(raw[:0x38]) != keep(f["dat_head"]): bad.append("DAT_HEAD differs")
    if raw[-2:] != f["trailer"]: bad.append("DAT_TRAILER differs")
    try: idh = id_hdr_from_dat(raw)
    except Exception as e: idh = b""; bad.append("ID_HDR not decodable (%s)" % e)
    if idh and (idh != f["id_hdr"] if exact else idh[:16] != f["id_hdr"][:16] or idh[16:24] != f["id_hdr"][16:24]
                or idh[29:30] != f["id_hdr"][29:30]):
        bad.append("ID_HDR differs")
    return bad


if __name__ == "__main__":
    a = sys.argv[1:]
    fam = a.pop() if len(a) == 3 and a[2] in FAMILY else "EU"
    if len(a) == 2 and a[0] == "hdr":
        open(a[1], "wb").write(FAMILY[fam]["id_hdr"]); print("icom header (%s):" % fam, FAMILY[fam]["id_hdr"])
    elif len(a) == 2 and a[0] == "check":
        raw = open(a[1], "rb").read()
        exact = hashlib.md5(raw).hexdigest() == FAMILY[fam]["ref_md5"]
        bad = check(raw, fam, exact)
        print("PASS icom_format %s: ID_HDR, DAT_HEAD, DAT_TRAILER = %s%s" % (fam, a[1], "" if exact else " (family fields)")
              if not bad else "FAIL icom_format %s: %s" % (fam, "; ".join(bad)))
        sys.exit(1 if bad else 0)
    else:
        raise SystemExit(__doc__)
