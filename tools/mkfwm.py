#!/usr/bin/env python3
"""Pack / check an Open705 firmware-main package (.fwm).

    python3 tools/mkfwm.py pack <payload.bin> <out.fwm> --version "<text>" [--load 0x20100000] [--entry 0x...]
    python3 tools/mkfwm.py info <file.fwm>

A .fwm file is exactly what the bootloader stores at flash 0x100000: a 256-byte header followed by the
uncompressed payload (docs/BOOTLOADER.md, "firmware-main format"). Header, little-endian:
    +0   magic "O705FWM1"          +8   u32 header version = 1     +12  u32 flags = 0
    +16  char version[32] (NUL padded, printable ASCII, at most 31 characters)
    +48  u32 load_addr             +52  u32 entry                  +56  u32 payload length
    +60  u32 CRC-32 (zlib) of the payload      +64  u8 SHA-256[32] of the payload
    +96  zeros                     +252 u32 CRC-32 of header bytes 0..251
Rules checked by the bootloader (and here): load_addr and entry multiples of 4; the payload lies inside
RAM 0x20100000-0x209FFFFF; entry inside the payload; payload 8 bytes .. 15 MiB - 256."""
import hashlib, struct, sys, zlib

MAGIC = b"O705FWM1"
HDR_LEN = 256
FLASH_OFF, REGION_LEN = 0x100000, 0xF00000
LOAD_LO, LOAD_HI = 0x20100000, 0x20A00000
crc = lambda b: zlib.crc32(bytes(b)) & 0xFFFFFFFF


def header(payload, version, load=LOAD_LO, entry=None, hver=1, flags=0):
    v = version.encode("ascii")
    if not 0 < len(v) < 32 or any(c < 0x20 or c > 0x7E for c in v): raise ValueError("version text: 1..31 printable ASCII characters")
    entry = load if entry is None else entry
    h = MAGIC + struct.pack("<II", hver, flags) + v.ljust(32, b"\0") + struct.pack("<IIII", load, entry, len(payload), crc(payload)) + hashlib.sha256(bytes(payload)).digest()
    h = h.ljust(252, b"\0")
    return h + struct.pack("<I", crc(h))


def pack(payload, version, load=LOAD_LO, entry=None):
    payload = bytes(payload)
    payload += b"\0" * (-len(payload) % 4)
    img = header(payload, version, load, entry) + payload
    parse(img)
    return img


def parse(img):
    """-> dict of the header fields; raises ValueError for everything the bootloader refuses"""
    if len(img) < HDR_LEN or img[:8] != MAGIC: raise ValueError("no firmware-main header (magic)")
    if struct.unpack_from("<I", img, 252)[0] != crc(img[:252]): raise ValueError("header CRC")
    hver, flags = struct.unpack_from("<II", img, 8)
    load, entry, n, pcrc = struct.unpack_from("<IIII", img, 48)
    ver = img[16:48].split(b"\0")[0]
    if hver != 1: raise ValueError("unknown header version")
    if flags != 0: raise ValueError("unknown flags")
    if not 0 < len(ver) < 32 or any(c < 0x20 or c > 0x7E for c in ver) or any(img[16 + len(ver):48]): raise ValueError("version text")
    if n < 8 or n > REGION_LEN - HDR_LEN: raise ValueError("payload length")
    if load & 3 or load < LOAD_LO or load >= LOAD_HI or n > LOAD_HI - load: raise ValueError("load address outside 0x20100000-0x209FFFFF")
    if entry & 3 or entry < load or entry >= load + n: raise ValueError("entry address outside the payload")
    if any(img[96:252]): raise ValueError("reserved header bytes not zero")
    if len(img) != HDR_LEN + n: raise ValueError("file length does not match the header")
    p = img[HDR_LEN:]
    if crc(p) != pcrc: raise ValueError("payload CRC-32")
    if hashlib.sha256(p).digest() != img[64:96]: raise ValueError("payload SHA-256")
    return dict(version=ver.decode(), load=load, entry=entry, length=n, crc32=pcrc, sha256=img[64:96].hex())


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) >= 2 and a[0] == "info":
        d = parse(open(a[1], "rb").read())
        print("\n".join("%-8s %s" % (k, hex(v) if isinstance(v, int) else v) for k, v in d.items()))
    elif len(a) >= 3 and a[0] == "pack":
        opt = dict(zip(a[3::2], a[4::2]))
        img = pack(open(a[1], "rb").read(), opt.get("--version", "firmware-main"), int(opt.get("--load", "0x20100000"), 0),
                   int(opt["--entry"], 0) if "--entry" in opt else None)
        open(a[2], "wb").write(img)
        print("%s: %d bytes, %s" % (a[2], len(img), parse(img)))
    else:
        sys.exit(__doc__)
