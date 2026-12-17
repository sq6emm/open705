#!/usr/bin/env python3
"""Package the service image as an SD-installable IC-705 .dat (and the raw slot images).

    python3 tools/mkdat.py build/svc.bin inputs/705E140.dat inputs/bootstrap_705ab.bin out/

The container is the official 705E140.dat with exactly two things replaced:
  * body[0x00000:0x10000]  the A/B boot stage (byte-exact, md5 6194af1b...), as in all our builds
  * body[0x10000:0x262000] main LZSS stream = the service image (csz/osz header, FF fill)
Aux table + graphics at their fixed slot offsets and the shared tail body[0x600000:] stay
byte-identical to the official file; the container MD5 is re-sealed. Decoder/repacker are copies of
the proven tools from the 705 RE tree (tools/icom_rza1_decode.py, tools/ic_rza1_repack.py).

Checks done here (all must pass, else no file is written):
  * boot-stage slot_valid() model (csz/osz bounds + LZSS token walk)
  * stock SD-updater pre-flight model: tag "SX4075 V0.10-000" at body 0x4F00 (-> normal A/B path),
    first 0x80 bytes of the main image LZSS-decode to: model key at +0x40 equal to the official
    image's, version text at +0x58 >= "3.33-000"; container MD5 valid
  * re-decode: boot stage, image, untouched regions
"""
import hashlib, json, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress, BOOTSTRAP
from ic_rza1_repack import repack, _find_md5_region

AB_BOOT_MD5 = "6194af1bd0dd5d554b6526cf36b2088d"
STOCK_MD5 = "2c9c1d7f3fc80ef173e01d841cd1248a"
SLOT_LEN, AUX_OFF = 0x5F0000, 0x252000
CSZ_MAX, OSZ_MIN, OSZ_MAX = AUX_OFF - 8, 0x1000, 0x37B000
TAG = b"SX4075 V0.10-000"
md5 = lambda b: hashlib.md5(b).hexdigest()
sha = lambda b: hashlib.sha256(b).hexdigest()


def decode(raw):
    key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    da = _find_md5_region(raw, start)
    assert hashlib.md5(raw[start:da]).digest() == raw[da:da + 16], "container MD5"
    body, _ = autokey_decode(raw[start:da], start, key, iv)
    return body, start, da


def lz_count(buf, pos, osz, cap):
    p = pos; out = 0; end = pos + cap
    while out < osz:
        if p > end: return None
        flags = buf[p] | 0xFF00; p += 1
        while True:
            if flags & 1: p += 1; out += 1
            else: out += (buf[p + 1] & 0xF) + 3; p += 2
            if out >= osz: break
            flags >>= 1
            if not flags & 0x100: break
    return p - pos


def slot_valid(slot):
    csz, osz = struct.unpack_from("<II", slot, 0)
    if not (8 <= csz <= CSZ_MAX) or not (OSZ_MIN <= osz <= OSZ_MAX): return False
    u = lz_count(slot, 8, osz, csz)
    return u is not None and csz - 7 <= u <= csz


def main(svc_bin, dat, boot_path, outdir):
    os.makedirs(outdir, exist_ok=True)
    raw = open(dat, "rb").read(); boot = open(boot_path, "rb").read(); img = open(svc_bin, "rb").read()
    assert md5(raw) == STOCK_MD5, "base must be the official 705E140.dat"
    assert md5(boot) == AB_BOOT_MD5, "boot stage is not the current A/B stage"
    img += b"\0" * (-len(img) % 4)
    img += b"\0" * max(0, OSZ_MIN - len(img))
    sbody, start, da = decode(raw)
    smain, _ = lzss_decompress(sbody[BOOTSTRAP + 8:], struct.unpack_from("<I", sbody, BOOTSTRAP + 4)[0])
    assert img[:0x20] == smain[:0x20], "vector block differs from the stock form"
    assert img[0x40:0x60] == smain[0x40:0x60], "Icom ID header missing in the image"
    out = repack(raw, img, new_bootstrap=boot)
    body, s2, d2 = decode(out)
    assert (s2, d2) == (start, da) and len(out) == len(raw)
    assert out[:start] == raw[:start] and out[da + 16:] == raw[da + 16:]
    assert body[:BOOTSTRAP] == boot and body[0x4F00:0x4F10] == TAG
    slot = body[BOOTSTRAP:BOOTSTRAP + SLOT_LEN]; sslot = sbody[BOOTSTRAP:BOOTSTRAP + SLOT_LEN]
    csz, osz = struct.unpack_from("<II", slot, 0)
    assert osz == len(img) and slot_valid(slot) and slot_valid(sslot)
    dec, used = lzss_decompress(slot[8:8 + csz], osz)
    assert dec == img
    assert all(b == 0xFF for b in slot[8 + csz:AUX_OFF]) and slot[AUX_OFF:] == sslot[AUX_OFF:]
    assert body[BOOTSTRAP + SLOT_LEN:] == sbody[BOOTSTRAP + SLOT_LEN:]
    head, _ = lzss_decompress(slot[8:], 0x80)                    # what the stock updater pre-flight sees
    assert head[0x40:0x50] == smain[0x40:0x50] and head[0x58:0x60] >= b"3.33-000"
    name = "705_SVC_v1.dat"
    files = {name: out, "svc_slotB.bin": slot, "slot_705E140.bin": sslot}
    for n, b in files.items(): open(os.path.join(outdir, n), "wb").write(b)
    diff_blocks = [hex(0x10000 + i) for i in range(0, SLOT_LEN, 0x10000) if slot[i:i + 0x10000] != sslot[i:i + 0x10000]]
    man = dict(
        files={n: dict(md5=md5(b), sha256=sha(b), size=len(b)) for n, b in files.items()},
        base=dict(file=os.path.basename(dat), md5=md5(raw)), boot_stage_md5=md5(body[:BOOTSTRAP]),
        svc=dict(image_bytes=len(open(svc_bin, "rb").read()), osz=hex(osz), csz=hex(csz), image_sha256=sha(img)),
        slot_blocks_differing_from_705E140=diff_blocks,
        checks=["container MD5", "boot stage byte-exact", "slot_valid", "updater pre-flight (tag, model key, version)",
                "aux/graphics/shared tail identical to 705E140"],
    )
    open(os.path.join(outdir, "manifest.json"), "w").write(json.dumps(man, indent=2) + "\n")
    print(json.dumps(man, indent=2))


if __name__ == "__main__":
    main(*sys.argv[1:5])
