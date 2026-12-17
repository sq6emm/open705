#!/usr/bin/env python3
"""Pack / check an open705 firmware-main image (.fwm) for the open bootloader.

    fwmpack.py <payload.bin> <out.fwm> [--version TEXT] [--load 0x20100000] [--entry ADDR]
    fwmpack.py --check <file.fwm>

Layout on flash at 0x100000 (little-endian), 256-byte header then the uncompressed payload:
  +0   magic "O705FWM1"         +8  u32 header version = 1     +12 u32 flags = 0
  +16  char version[32] (NUL padded)
  +48  u32 load_addr            +52 u32 entry                  +56 u32 payload length
  +60  u32 CRC32 (IEEE / zlib) of the payload                  +64 SHA-256 of the payload (32 bytes)
  +96..+251 zero                +252 u32 CRC32 of header bytes 0..251
The output depends only on the payload bytes and the arguments (no time stamp): reproducible."""
import hashlib, struct, sys, zlib

MAGIC = b"O705FWM1"
HDR = 256


def pack(payload, version, load=0x20100000, entry=None):
    entry = load if entry is None else entry
    v = version.encode("ascii")
    if len(v) > 31: raise SystemExit("version text longer than 31 characters")
    if not load <= entry < load + len(payload): raise SystemExit("entry outside the payload")
    h = bytearray(HDR)
    h[0:8] = MAGIC
    struct.pack_into("<II", h, 8, 1, 0)
    h[16:16 + len(v)] = v
    struct.pack_into("<IIII", h, 48, load, entry, len(payload), zlib.crc32(payload) & 0xFFFFFFFF)
    h[64:96] = hashlib.sha256(payload).digest()
    struct.pack_into("<I", h, 252, zlib.crc32(bytes(h[:252])) & 0xFFFFFFFF)
    return bytes(h) + payload


def check(img):
    """-> dict of header fields; raises ValueError with the reason when the image is not valid"""
    if len(img) < HDR or img[:8] != MAGIC: raise ValueError("no O705FWM1 magic")
    ver, flags = struct.unpack_from("<II", img, 8)
    load, entry, ln, crc = struct.unpack_from("<IIII", img, 48)
    if ver != 1: raise ValueError("header version %d" % ver)
    if struct.unpack_from("<I", img, 252)[0] != zlib.crc32(img[:252]) & 0xFFFFFFFF: raise ValueError("header CRC")
    if any(img[96:252]): raise ValueError("reserved header bytes not zero")
    p = img[HDR:HDR + ln]
    if len(p) != ln: raise ValueError("payload truncated")
    if zlib.crc32(p) & 0xFFFFFFFF != crc: raise ValueError("payload CRC")
    if hashlib.sha256(p).digest() != img[64:96]: raise ValueError("payload SHA-256")
    return dict(version=img[16:48].rstrip(b"\0").decode("ascii", "replace"), flags=flags, load=load, entry=entry, length=ln, crc=crc,
                sha256=img[64:96].hex())


def main(a):
    if a and a[0] == "--check":
        img = open(a[1], "rb").read()
        try: f = check(img)
        except ValueError as e: raise SystemExit("INVALID: %s" % e)
        print("ok: version %r load 0x%08x entry 0x%08x length %d crc %08x sha256 %s" % (f["version"], f["load"], f["entry"], f["length"], f["crc"], f["sha256"]))
        print("md5 %s  %s (%d bytes)" % (hashlib.md5(img).hexdigest(), a[1], len(img)))
        return
    if len(a) < 2: raise SystemExit(__doc__)
    src, dst, rest = a[0], a[1], a[2:]
    opt = dict(version="", load="0x20100000", entry=None)
    while rest:
        k = rest.pop(0)
        if k not in ("--version", "--load", "--entry") or not rest: raise SystemExit(__doc__)
        opt[k[2:]] = rest.pop(0)
    payload = open(src, "rb").read()
    out = pack(payload, opt["version"], int(opt["load"], 0), None if opt["entry"] is None else int(opt["entry"], 0))
    check(out)
    open(dst, "wb").write(out)
    print("fwm: %s: payload %d bytes, load %s, version %r" % (dst, len(payload), opt["load"], opt["version"]))
    print("md5 %s  %s (%d bytes)" % (hashlib.md5(out).hexdigest(), dst, len(out)))


if __name__ == "__main__":
    main(sys.argv[1:])
