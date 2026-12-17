#!/usr/bin/env python3
"""The few FORMAT bytes of ICOM's IC-705 SD update file (705Exxx.dat) that open705 images must carry, as RE-derived
data constants - so that no build step needs ICOM's own file (owner 2026-12-17: the build must not need 705E140.dat).

Nothing here is ICOM code: 90 bytes of format fields, read once from the official 705E140.dat
(md5 2c9c1d7f3fc80ef173e01d841cd1248a) and checked against it whenever that file is present (`check`, emu tests).

  ID_HDR      32 bytes at +0x40 of the main image: 16-byte model key + "SX4075 Vx.xx-Xxx" tag. ICOM's SD updater
              LZSS-decodes the first 0x80 bytes of the main image and refuses the file unless they match the radio
              (main/bootloader/core/start.S `icom_id`; was build/icom_hdr.bin <- tools/extract_hdr.py <- 705E140.dat).
  DAT_HEAD    container header [0:0x38]: magic word + the version texts the updater compares with the radio's
              components + layout words (tools/mkrelease.py make_container; the layout words at 0x38.. are ours).
  DAT_TRAILER the 2-byte trailer after the four MD5 digests.

    icom_format.py hdr <out.bin>        write ID_HDR (svc build: build/icom_hdr.bin)
    icom_format.py check <705E140.dat>  prove the constants equal the official file's bytes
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

assert len(ID_HDR) == 0x20 and len(DAT_HEAD) == 0x38 and len(DAT_TRAILER) == 2


def id_hdr_from_dat(raw):
    """ID_HDR as decoded from an official .dat (the former tools/extract_hdr.py)"""
    sys.path.insert(0, __file__.rsplit("/", 1)[0])
    from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress, BOOTSTRAP
    key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    body, _ = autokey_decode(raw[start:start + 0x20000], start, key, iv)
    head, _ = lzss_decompress(body[BOOTSTRAP + 8:], 0x80)
    assert head[:8] == bytes.fromhex("18f09fe518f09fe5") and head[0x50:0x56] == b"SX4075", head[0x40:0x60]
    return bytes(head[0x40:0x60])


def check(raw):
    """-> list of differences between the constants and the official file (empty = equal)"""
    bad = []
    if hashlib.md5(raw).hexdigest() != STOCK_DAT_MD5: bad.append("not the official 705E140.dat (md5)")
    if raw[:0x38] != DAT_HEAD: bad.append("DAT_HEAD differs")
    if raw[-2:] != DAT_TRAILER: bad.append("DAT_TRAILER differs")
    if id_hdr_from_dat(raw) != ID_HDR: bad.append("ID_HDR differs")
    return bad


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "hdr":
        open(sys.argv[2], "wb").write(ID_HDR); print("icom header:", ID_HDR)
    elif len(sys.argv) == 3 and sys.argv[1] == "check":
        bad = check(open(sys.argv[2], "rb").read())
        print("PASS icom_format: ID_HDR, DAT_HEAD, DAT_TRAILER = %s" % sys.argv[2] if not bad else "FAIL icom_format: " + "; ".join(bad))
        sys.exit(1 if bad else 0)
    else:
        raise SystemExit(__doc__)
