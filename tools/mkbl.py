#!/usr/bin/env python3
"""Pack the open705 bootloader: the 1 MiB flash region image and the SD-installable .dat.

    python3 tools/mkbl.py build/boot.bin build/svc.bin inputs/705E140.dat out/ "<version text>"

  out/open705_bootloader.bin   flash 0x000000-0x0FFFFF (1 MiB):
        0x000000  start code (build/boot.bin: vectors, XIP part, RAM part at 0x800)
        0x000400  header: magic, version text, body length, CRC-32, ... (struct blhdr, main/bootloader/start/blhdr.h)
        0x010000  body in the format of an ICOM main image: u32 csz, u32 osz, LZSS stream
        0x0F0000  state block (boot-attempt bits of firmware-main): 0xFF in the image
        rest      0xFF
  out/open705_install.dat      the official 705E140.dat container with
        body[0x000000:0x010000] = block 0 of the image above (OUR start code - no ICOM boot stage,
                                  no "SX4075 V0.10-000" tag at 0x4F00)
        body[0x010000:0x262000] = the body (csz, osz, LZSS stream, FF fill)
        everything else (aux table + graphics from 0x262000, shared images body[0x600000:]) byte-identical
        to the official file; container MD5 re-sealed.  => body[0:0x100000] == open705_bootloader.bin
  The .dat is built with the project's existing packaging code (tools/ic_rza1_repack.py). What ICOM's updater does with it: tools/install_regions.py model_untagged(), docs/BOOTLOADER.md.

The body must carry the ICOM ID block at +0x40 (model key + version text): ICOM's updater LZSS-decodes
the first 0x80 bytes of the main image and refuses the file otherwise (docs/HW_FACTS.md)."""
import hashlib, json, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress, ARM_VECTORS
from ic_rza1_repack import repack, lzss_compress, autokey_encode, _find_md5_region

# ---- flash map (binding, owner): bootloader 1 MiB at 0, firmware-main the remaining 15 MiB ----
REGION_OFF, REGION_LEN = 0x000000, 0x100000
MAIN_OFF, MAIN_LEN = 0x100000, 0xF00000
FLASH_LEN = 0x1000000
# ---- layout inside the bootloader region (main/bootloader/start/blhdr.h) ----
HDR_OFF, HDR_LEN = 0x400, 0x44
B0CRC_OFF = 0x444                   # u32 CRC-32 of block 0 (this word taken as FFFFFFFF): start code + header, for `blupdate`
STAGE_OFF = 0x800
BODY_OFF = 0x10000                  # u32 csz, u32 osz, stream
STREAM_OFF = BODY_OFF + 8
STATE_OFF = 0x0F0000                # last 64 KiB block of the region: boot-attempt bits, must stay erased in the image
CSZ_MAX = STATE_OFF - BODY_OFF - 8
OSZ_MIN, OSZ_MAX = 0x1000, 0x37B000
LOAD = 0x20005000
MAGIC = b"OPEN705B"
FMT = 1
ICOM_TAG = b"SX4075 V0.10-000"      # must NOT be at block-0 offset 0x4F00 (it selects the updater's A/B path)
STOCK_DAT_MD5 = "2c9c1d7f3fc80ef173e01d841cd1248a"
md5 = lambda b: hashlib.md5(b).hexdigest()
sha = lambda b: hashlib.sha256(b).hexdigest()
crc = lambda b: zlib.crc32(bytes(b)) & 0xFFFFFFFF


def header(body_len, body_crc, version, body_csz=1, body_off=BODY_OFF, load=LOAD, fmt=FMT):
    v = version.encode("ascii")
    if len(v) > 31: raise ValueError("version text longer than 31 characters")
    h = MAGIC + struct.pack("<IIIIII", fmt, body_off, body_len, body_crc, load, body_csz) + v.ljust(32, b"\0")
    assert len(h) == 0x40
    return h + struct.pack("<I", crc(h))


def pad_body(body):
    """the image as it is decompressed to RAM: padded to 4 bytes and to the minimum the stock tools accept"""
    body = bytes(body)
    if not body: raise ValueError("empty body")
    body += b"\0" * (-len(body) % 4)
    body += b"\0" * max(0, OSZ_MIN - len(body))
    return body


def block0(boot_bin, body, stream, version):
    if len(boot_bin) > BODY_OFF: raise ValueError("start code (%d bytes) does not fit block 0" % len(boot_bin))
    if len(boot_bin) < STAGE_OFF or boot_bin[:8] != ARM_VECTORS: raise ValueError("start code does not begin with the vector table")
    if any(b != 0xFF for b in boot_bin[HDR_OFF:B0CRC_OFF + 4]): raise ValueError("start code overlaps the header area at 0x%x" % HDR_OFF)
    b = bytearray(boot_bin.ljust(BODY_OFF, b"\xff"))
    b[HDR_OFF:HDR_OFF + HDR_LEN] = header(len(body), crc(body), version, len(stream))
    if ICOM_TAG in b or b[0x4F00:0x4F10] != b"\xff" * 16: raise ValueError("block 0 must not carry anything at 0x4F00 (ICOM A/B tag position)")
    struct.pack_into("<I", b, B0CRC_OFF, crc(b))       # CRC-32 of block 0 with this word = FFFFFFFF: checked by `blupdate`, not by the start code
    return bytes(b)


def block0_crc_ok(img):
    b = bytearray(img[:BODY_OFF]); got = struct.unpack_from("<I", b, B0CRC_OFF)[0]
    b[B0CRC_OFF:B0CRC_OFF + 4] = b"\xff" * 4
    return got == crc(b)


def pack(boot_bin, body, version):
    """-> the 1 MiB bootloader region image"""
    body = pad_body(body)
    if len(body) > OSZ_MAX: raise ValueError("body too large (%d bytes decompressed)" % len(body))
    stream = lzss_compress(body)
    if len(stream) > CSZ_MAX: raise ValueError("body too large (%d bytes compressed, limit %d)" % (len(stream), CSZ_MAX))
    img = block0(boot_bin, body, stream, version) + struct.pack("<II", len(stream), len(body)) + stream
    img = img.ljust(REGION_LEN, b"\xff")
    assert len(img) == REGION_LEN and img[STATE_OFF:] == b"\xff" * (REGION_LEN - STATE_OFF)
    parse(img)
    return img


def parse(img):
    """header of a bootloader region image (raises ValueError if the image would be refused by the start code)"""
    h = img[HDR_OFF:HDR_OFF + HDR_LEN]
    fmt, body_off, body_len, body_crc, load, csz = struct.unpack_from("<IIIIII", h, 8)
    d = dict(magic_ok=h[:8] == MAGIC, fmt=fmt, body_off=body_off, body_len=body_len, body_crc=body_crc, load=load, body_csz=csz,
             version=h[0x20:0x40].split(b"\0")[0].decode("ascii", "replace"), hdr_crc_ok=struct.unpack_from("<I", h, 0x40)[0] == crc(h[:0x40]))
    if not d["magic_ok"] or not d["hdr_crc_ok"]: raise ValueError("header magic / header CRC")
    if fmt != FMT or body_off != BODY_OFF or load != LOAD or not 0 < body_len <= OSZ_MAX or not 0 < csz <= CSZ_MAX: raise ValueError("header fields out of range")
    if struct.unpack_from("<II", img, BODY_OFF) != (csz, body_len): raise ValueError("csz/osz at 0x%x do not match the header" % BODY_OFF)
    body, used = lzss_decompress(img[STREAM_OFF:STREAM_OFF + csz], body_len)
    d["body_crc_ok"] = len(body) == body_len and crc(body) == body_crc
    d["block0_crc_ok"] = block0_crc_ok(img)
    if not d["block0_crc_ok"]: raise ValueError("block 0 CRC")
    if not d["body_crc_ok"]: raise ValueError("body CRC")
    d["body"] = None
    del d["body"]
    return d


def body_of(img):
    h = parse(img)
    return lzss_decompress(img[STREAM_OFF:STREAM_OFF + h["body_csz"]], h["body_len"])[0]


def dat_decode(raw):
    key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    da = _find_md5_region(raw, start)
    if hashlib.md5(raw[start:da]).digest() != raw[da:da + 16]: raise ValueError("container MD5")
    return autokey_decode(raw[start:da], start, key, iv)[0], start, da, key, iv


def make_dat(raw, boot_bin, body, version):
    """-> (install .dat bytes, bootloader region image). raw = the official 705E140.dat"""
    region = pack(boot_bin, body, version)
    img = pad_body(body)
    sbody, start, da, key, iv = dat_decode(raw)
    smain, _ = lzss_decompress(sbody[STREAM_OFF:], struct.unpack_from("<I", sbody, BODY_OFF + 4)[0])
    if img[:0x20] != smain[:0x20]: raise ValueError("vector block of the body differs from the ICOM form")
    if img[0x40:0x60] != smain[0x40:0x60]: raise ValueError("ICOM ID block missing in the body (+0x40)")
    # existing packaging: main image replaced, ICOM block 0 kept ...
    tmp = repack(raw, img)
    tbody, s2, d2, _, _ = dat_decode(tmp)
    assert (s2, d2) == (start, da)
    # ... then block 0 replaced by ours and the container re-sealed (repack() itself only accepts a tagged block 0)
    nbody = region[:BODY_OFF] + tbody[BODY_OFF:]
    dom = autokey_encode(nbody, start, key, iv)
    out = raw[:start] + dom + hashlib.md5(dom).digest() + raw[da + 16:]
    # ---- checks: all must hold or nothing is written ----
    body2, s3, d3, _, _ = dat_decode(out)
    assert len(out) == len(raw) and (s3, d3) == (start, da) and out[:start] == raw[:start] and out[da + 16:] == raw[da + 16:]
    assert body2[:REGION_LEN] == region, "the .dat does not carry the bootloader region image"
    assert body2[0x4F00:0x4F10] != ICOM_TAG
    csz, osz = struct.unpack_from("<II", body2, BODY_OFF)
    assert all(b == 0xFF for b in body2[STREAM_OFF + csz:0x262000]), "FF fill after the stream"
    assert body2[0x262000:] == sbody[0x262000:], "aux table / graphics / shared images must stay the official bytes"
    head, _ = lzss_decompress(body2[STREAM_OFF:], 0x80)          # what the stock updater's pre-flight decodes
    assert head[0x40:0x50] == smain[0x40:0x50] and head[0x58:0x60] >= b"3.33-000", "updater pre-flight (model key, version)"
    return out, region


def main(boot_path, body_path, dat_path, outdir, version):
    os.makedirs(outdir, exist_ok=True)
    rd = lambda p: open(p, "rb").read()
    raw = rd(dat_path)
    if md5(raw) != STOCK_DAT_MD5: raise SystemExit("base must be the official 705E140.dat")
    dat, region = make_dat(raw, rd(boot_path), rd(body_path), version)
    files = {"open705_bootloader.bin": region, "open705_install.dat": dat}
    for n, b in files.items(): open(os.path.join(outdir, n), "wb").write(b)
    h = parse(region)
    man = dict(files={n: dict(md5=md5(b), sha256=sha(b), size=len(b)) for n, b in files.items()},
               header={k: (hex(v) if isinstance(v, int) and not isinstance(v, bool) else v) for k, v in h.items()},
               start_code_bytes=len(rd(boot_path)), body_bytes=len(rd(body_path)),
               body_end_in_flash=hex(STREAM_OFF + h["body_csz"]), free_in_region=REGION_LEN - STREAM_OFF - h["body_csz"],
               base=dict(file=os.path.basename(dat_path), md5=md5(raw)),
               flash_map=dict(bootloader="0x000000-0x0FFFFF", firmware_main="0x100000-0xFFFFFF"))
    open(os.path.join(outdir, "open705_bootloader.json"), "w").write(json.dumps(man, indent=2) + "\n")
    print(json.dumps(man, indent=2))
    print("open705_bootloader.bin md5 %s" % md5(region))
    print("open705_install.dat    md5 %s" % md5(dat))


if __name__ == "__main__":
    main(*sys.argv[1:6])
