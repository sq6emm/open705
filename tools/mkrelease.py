#!/usr/bin/env python3
"""Build the two open705 release packages (docs/RELEASE_PACKAGES.md). Run by tools/build_release.sh inside the tools container.

    mkrelease.py bundle <ver> <fw.fwm> <bootloader.bin> <sub.bin> <sub_ver_hex> <out_bundle.bin> [--allow-bl-update]
    mkrelease.py pack   <ver> <inst.bin> <bundle.bin> <icom_ref.dat> <outdir> [--allow-bl-update]
    mkrelease.py check  <outdir>/<A.dat> <outdir>/<B.dat> [<icom_ref.dat>] [--allow-bl-update]

bundle  the parts the installer carries (main/installer/pkg.h): bootloader region image (trailing FF trimmed), product firmware-main
        (.fwm as built), open sub-CPU application (0x2000..0xFFFF), GPL-3 notice. Firmware-main and sub-CPU are stored
        deflate-compressed (PKG_T_DEFL, "DFL1" + osz + raw deflate stream, since 20261218; before: PKG_T_LZSS; the installer decodes them
        into RAM) so that package B fits the verified package A layout (size rule below).
        --allow-bl-update sets PKG_F_BL_UPDATE ("bootloader update allowed"); never in a normal release - even then the
        installer writes the bootloader only with \\OPEN705\\ALLOW_BL.TXT = the package's bootloader build id on the card.
        pack / check refuse a package with the flag unless they are given --allow-bl-update too.
pack    package B = the installer as a firmware-main package (O705FWM1, tools/fwmpack.py): OPEN705_<ver>_UPD.dat
        package A = an ICOM SD-update container (format of ICOM's 705Exxx.dat, built from scratch) whose body is
        [our bootloader region 0x000000-0x0FFFFF][package B]. ICOM's updater takes its untagged path (no "SX4075 V0.10-000"
        at body 0x4F00, tools/install_regions.py model_untagged()): flash 0x000000.. <- body[0:0x100000],
        flash aux_off = 0x100000.. <- package B. No sub-CPU group, no component groups (lengths 0): ICOM's updater
        touches nothing else as long as the radio's component versions equal the header's (copied from the reference
        file; see the doc "Package A - what ICOM's updater does").
        SIZE RULE: package A has ALWAYS main_len 0x210000 / aux_off 0x100000 / aux_len 0x110000 (the layout ICOM's
        updater ran with on the emulator, 33 blocks; package B padded with FF). A package B larger than 0x110000 bytes is
        a hard error (docs/RELEASE_PACKAGES.md "Size rule") - never a bigger layout.
        The reference .dat (the user's official 705E140.dat) is read for its header FORMAT fields (version texts,
        layout words) and its 2-byte trailer only; none of its body, aux, sub-CPU or component bytes is copied.
check   every rule the packages must meet, re-decoded from the files alone (also run by pack)."""
import hashlib, json, math, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress
from ic_rza1_repack import autokey_encode, _find_md5_region, lzss_compress
import fwmpack, mkbl

md5 = lambda b: hashlib.md5(b).hexdigest()
sha = lambda b: hashlib.sha256(b).hexdigest()
crc = lambda b: zlib.crc32(bytes(b)) & 0xFFFFFFFF
STOCK_DAT_MD5 = "2c9c1d7f3fc80ef173e01d841cd1248a"            # 705E140.dat: the only reference the decompile and the emulator runs use
PKG_MAGIC, PKG_HDR_LEN = b"O705PKG1", 512
T_BOOTLOADER, T_FWMAIN, T_SUBAPP, T_NOTICE = 1, 2, 3, 4
BL_MIN = 0x200
PKG_F_BL_UPDATE = 0x1                                         # main/installer/pkg.h: "bootloader update allowed" - off in a normal release
PKG_FLAGS_KNOWN = PKG_F_BL_UPDATE
PKG_T_LZSS, PKG_LZ_MAGIC, PKG_PART_MAX = 0x8000, b"LZS1", 0x400000   # main/installer/pkg.h: part stored LZSS-compressed
PKG_T_DEFL, PKG_DF_MAGIC = 0x4000, b"DFL1"                   # main/installer/pkg.h: part stored as raw deflate (since 20261218)
PKG_T_COMP = PKG_T_LZSS | PKG_T_DEFL
LZ_TYPES = (T_FWMAIN, T_SUBAPP, T_BOOTLOADER)                # the parts stored compressed (the installer decodes them; BOOTLDR since 20261217v01)
# deflate since 20261218: the firmware outgrew package B's limit with LZSS (1167360 > 0x110000 bytes). zlib level 9,
# window 2^15, memLevel 9, default strategy - the zlib of the pinned build image (ci/Dockerfile), so releases reproduce.
DEFL_ARGS = (9, zlib.DEFLATED, -15, 9, zlib.Z_DEFAULT_STRATEGY)
# Package A layout ICOM's updater was verified with (emulator T5b v14/v15/v17, docs/RELEASE_PACKAGES.md "Size rule"):
# main_len 0x210000 = range 1 0x000000-0x0FFFFF (bootloader region) + range 2 0x100000-0x20FFFF (package B), 33 blocks.
# Package A ALWAYS uses exactly this layout (package B padded with FF); a package B larger than ICOM_AUX_LEN is refused.
ICOM_MAIN_LEN, ICOM_AUX_LEN = 0x210000, 0x110000
BL_CHECK_LEN = 0xF0000                                        # bootloader console `flash sha256 0 0xF0000`: region without the state block
ICOM_DOMAIN_START, ICOM_KEY = 0x64, 0x19
REGION = 0x100000
TAG = b"SX4075 V0.10-000"
# the statement about ICOM code (the installer carries it too). Since bootloader 0.3 (owner decision 2026-12-13, no ICOM code;
# tools/icom_scan.py clean on start code + decompressed body) it is "no ICOM code"; ICOM_MATCH_LIMITS below enforce it.
ICOM_STATEMENT = ("Contains no ICOM code. It uses RE-derived data tables and the header format of ICOM's SD update file "
                  "(docs/RELEASE_PACKAGES.md).")
NOTICE = """open705 release {ver}

Open firmware for the ICOM IC-705: bootloader, firmware-main (product firmware), sub-CPU firmware, FPGA and IF-DSP
images built from the open705 sources. """ + ICOM_STATEMENT + """ No ICOM firmware, DSP, FPGA or loader code and no
ICOM data bodies are included; the package only uses the file FORMAT of ICOM's SD update (package A) so that ICOM's own
updater can install it. RE data (band / PLL tables): docs/RELEASE_PACKAGES.md "No ICOM code - what the scan finds".

Copyright (C) 2026 open705 authors (Dawid SQ6EMM).
This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
License version 3 as published by the Free Software Foundation. This program is distributed in the hope that it will
be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
PURPOSE. See the GNU General Public License (LICENSE-GPL-3.txt next to this package, https://www.gnu.org/licenses/).
Fonts: Nunito, SIL Open Font License 1.1. FatFs: its own BSD-style licence.
Corresponding source: the open705 source tree, source ids listed below.

parts:
{parts}
"""


def pkg_header(ver, model_key, parts, flags=0):
    """parts: list of (name, type, off, data, arg0, arg1, arg2) -> 512-byte header"""
    h = bytearray(PKG_HDR_LEN)
    h[0:8] = PKG_MAGIC
    struct.pack_into("<II", h, 8, PKG_HDR_LEN, len(parts))
    v = ver.encode(); assert len(v) < 32; h[16:16 + len(v)] = v
    h[48:54] = b"IC-705"
    h[64:80] = model_key
    struct.pack_into("<II", h, 80, BL_MIN, flags)
    for i, (name, typ, off, data, a0, a1, a2) in enumerate(parts):
        o = 128 + 64 * i
        h[o:o + len(name)] = name.encode()
        struct.pack_into("<HHIII", h, o + 8, typ, a2, off, len(data), crc(data))
        h[o + 24:o + 56] = hashlib.sha256(data).digest()
        struct.pack_into("<II", h, o + 56, a0, a1)
    struct.pack_into("<I", h, 88, crc(h))
    return bytes(h)


def lz_encode(data):
    """a PKG_T_LZSS part: "LZS1", u32 osz, LZSS stream (main/installer/pkg.h); round trip checked here"""
    s = PKG_LZ_MAGIC + struct.pack("<I", len(data)) + lzss_compress(data)
    assert lz_decode(s) == data, "LZSS round trip"
    return s


def lz_decode(s):
    """main/installer/policy.c pkg_part_get(): exactly osz bytes from exactly the whole stream, else ValueError"""
    if len(s) < 9 or s[:4] != PKG_LZ_MAGIC: raise ValueError("compressed part header")
    osz = struct.unpack_from("<I", s, 4)[0]
    if not 0 < osz <= PKG_PART_MAX: raise ValueError("compressed part size")
    try: out, used = lzss_decompress(s[8:], osz)
    except IndexError: raise ValueError("compressed part: stream ends inside an item")
    if len(out) != osz or used != len(s) - 8: raise ValueError("compressed part does not decompress to its length")
    return out


def df_encode(data):
    """a PKG_T_DEFL part: "DFL1", u32 osz, raw deflate stream (main/installer/pkg.h); round trip checked here"""
    c = zlib.compressobj(*DEFL_ARGS)
    s = PKG_DF_MAGIC + struct.pack("<I", len(data)) + c.compress(data) + c.flush()
    assert df_decode(s) == data, "deflate round trip"
    return s


def df_decode(s):
    """main/installer/policy.c pkg_part_get() with PKG_T_DEFL: exactly osz bytes, the final block ending exactly at the
    end of the part (no byte left over), else ValueError"""
    if len(s) < 9 or s[:4] != PKG_DF_MAGIC: raise ValueError("compressed part header")
    osz = struct.unpack_from("<I", s, 4)[0]
    if not 0 < osz <= PKG_PART_MAX: raise ValueError("compressed part size")
    d = zlib.decompressobj(-15)
    try: out = d.decompress(s[8:], osz + 1)
    except zlib.error as e: raise ValueError("compressed part: %s" % e)
    if not d.eof or d.unused_data or d.unconsumed_tail or len(out) != osz: raise ValueError("compressed part does not decompress to its length")
    return out


def part_decode(s, comp):
    """the content of a stored part: comp = "deflate", "lzss" or None (stored as is)"""
    return df_decode(s) if comp == "deflate" else lz_decode(s) if comp == "lzss" else s


def parse_bundle(b):
    """-> dict; raises ValueError (the installer's step-1 rules, main/installer/policy.c pkg_check)"""
    if len(b) < PKG_HDR_LEN or b[:8] != PKG_MAGIC: raise ValueError("bundle magic / length")
    hl, n = struct.unpack_from("<II", b, 8)
    h = bytearray(b[:PKG_HDR_LEN]); want = struct.unpack_from("<I", h, 88)[0]; struct.pack_into("<I", h, 88, 0)
    if hl != PKG_HDR_LEN or not 3 <= n <= 6 or crc(h) != want: raise ValueError("bundle header")
    if 0 not in b[16:48] or 0 not in b[48:64]: raise ValueError("bundle header texts without NUL")
    d = dict(version=b[16:48].split(b"\0")[0].decode(), model=b[48:64].split(b"\0")[0].decode(), model_key=b[64:80],
             bl_min=struct.unpack_from("<I", b, 80)[0], flags=struct.unpack_from("<I", b, 84)[0], parts={})
    for i in range(n):
        o = 128 + 64 * i
        name = b[o:o + 8].rstrip(b"\0").decode(errors="replace"); typ, ver, off, ln, c = struct.unpack_from("<HHIII", b, o + 8)
        if off < PKG_HDR_LEN or off % 16 or not 0 < ln <= 0x400000 or off + ln > len(b): raise ValueError("part table damaged (%s)" % name)
        if typ & PKG_T_COMP == PKG_T_COMP: raise ValueError("part %s with two compression flags" % name)
        comp = "deflate" if typ & PKG_T_DEFL else "lzss" if typ & PKG_T_LZSS else None; typ &= ~PKG_T_COMP
        if comp and (typ not in LZ_TYPES or ln < 9 or b[off:off + 4] != (PKG_DF_MAGIC if comp == "deflate" else PKG_LZ_MAGIC)
                     or not 0 < struct.unpack_from("<I", b, off + 4)[0] <= PKG_PART_MAX):
            raise ValueError("compressed part %s damaged" % name)
        if typ in d["parts"] and 1 <= typ <= 4: raise ValueError("part type %d twice" % typ)
        stored = b[off:off + ln]
        if crc(stored) != c or hashlib.sha256(stored).digest() != b[o + 24:o + 56]: raise ValueError("part %s damaged" % name)
        data = part_decode(stored, comp)
        d["parts"][typ] = dict(name=name, data=data, stored=stored, comp=comp, ver=ver, args=struct.unpack_from("<II", b, o + 56))
    if any(t not in d["parts"] for t in (T_BOOTLOADER, T_FWMAIN, T_SUBAPP)): raise ValueError("package incomplete")
    return d


def bundle_rules(b, allow_bl_update=False):
    """release rules on a parsed bundle: no unknown flag; "bootloader update allowed" only when asked for explicitly"""
    assert not b["flags"] & ~PKG_FLAGS_KNOWN, "unknown package flags %x" % b["flags"]
    assert allow_bl_update or not b["flags"] & PKG_F_BL_UPDATE, \
        "package allows a bootloader update (PKG_F_BL_UPDATE) - not in a normal release (--allow-bl-update)"


def cmd_bundle(ver, fwm_path, bl_path, sub_path, sub_ver, out, allow_bl_update=False):
    rd = lambda p: open(p, "rb").read()
    fwm, bl, sub = rd(fwm_path), rd(bl_path), rd(sub_path)
    f = fwmpack.check(fwm)
    if ver not in f["version"]: raise SystemExit("firmware-main version %r does not contain the release version %s" % (f["version"], ver))
    h = mkbl.parse(bl)                                         # every check the start code / blupdate make
    body = mkbl.body_of(bl)
    model_key = body[0x40:0x50]
    if len(sub) != 0xE000: raise SystemExit("sub-CPU image must cover 0x2000-0xFFFF (0xE000 bytes), got %d" % len(sub))
    sub_crc = struct.unpack_from("<I", sub, 0xDFF0)[0]
    if crc(sub[:0xDFF0]) != sub_crc: raise SystemExit("sub-CPU image: CRC word at 0xFFF0 does not match")
    trimmed = bl.rstrip(b"\xff"); trimmed += b"\xff" * (-len(trimmed) % 4)
    srcid = f["version"].split()[-1]
    parts_txt = "\n".join([
        "  bootloader      %s (md5 %s of the 1 MiB region)" % (h["version"], md5(bl)),
        "  firmware-main   %s (md5 %s)" % (f["version"], md5(fwm)),
        "  sub-CPU fw      %x.%02x crc %08x (md5 %s)" % (sub_ver >> 8, sub_ver & 0xFF, sub_crc, md5(sub)),
        "  firmware-main source id %s; bootloader build id %s" % (srcid, h["version"].split()[-1]),
        "  bootloader update by the installer: %s" % ("ALLOWED (needs \\OPEN705\\ALLOW_BL.TXT = the build id)" if allow_bl_update else "not allowed"),
        "  pre-install check on the bootloader console: flash sha256 0 0xF0000 = %s" % sha(bl.ljust(REGION, b"\xff")[:BL_CHECK_LEN])])
    notice = NOTICE.format(ver=ver, parts=parts_txt).encode()
    blobs = [("BOOTLDR", T_BOOTLOADER, trimmed, REGION, 0, 0x200), ("FWMAIN", T_FWMAIN, fwm, 0, 0, 0),
             ("SUBAPP", T_SUBAPP, sub, 0x2000, sub_crc, sub_ver), ("NOTICE", T_NOTICE, notice, 0, 0, 0)]
    off, data, parts = PKG_HDR_LEN, b"", []
    for name, typ, blob, a0, a1, a2 in blobs:
        if typ in LZ_TYPES: blob, typ = df_encode(blob), typ | PKG_T_DEFL   # (compressed since 20261215v06, deflate since 20261218: package B within ICOM_AUX_LEN)
        parts.append((name, typ, off, blob, a0, a1, a2))
        pad = blob + b"\0" * (-len(blob) % 16)
        data += pad; off += len(pad)
    out_b = pkg_header(ver, model_key, parts, PKG_F_BL_UPDATE if allow_bl_update else 0) + data
    bundle_rules(parse_bundle(out_b), allow_bl_update)
    open(out, "wb").write(out_b)
    print("bundle %s: %d bytes, model key %r, bootloader %r, fw %r, sub %x.%02x" % (out, len(out_b), model_key, h["version"], f["version"], sub_ver >> 8, sub_ver & 0xFF))


# ---------------------------------------------------------------- package A: the ICOM update container
def icom_ref_format(ref):
    """header FORMAT fields of the reference file: [0:0x38] (magic + version texts + layout words) and the 2-byte trailer"""
    if md5(ref) != STOCK_DAT_MD5: raise SystemExit("reference must be the official 705E140.dat (md5 %s)" % STOCK_DAT_MD5)
    return ref[:0x38], ref[-2:]


def make_container(ref, body):
    head, trailer = icom_ref_format(ref)
    h = bytearray(head) + bytearray(0x64 - 0x38)
    main_len = len(body); aux_off = REGION; aux_len = main_len - REGION
    if (main_len, aux_len) != (ICOM_MAIN_LEN, ICOM_AUX_LEN):           # never a layout ICOM's updater was not verified with
        raise SystemExit("package A layout main_len %#x / aux_len %#x is not the verified %#x / %#x" % (main_len, aux_len, ICOM_MAIN_LEN, ICOM_AUX_LEN))
    struct.pack_into("<III", h, 0x38, main_len, aux_off, aux_len)  # 0x44..0x63: sub-CPU group and both component groups: 0
    iv = sum(h[4:12]) & 0xFF                                     # updater: autokey state = (sum of the main version text, 0x4B)
    dom = autokey_encode(body, ICOM_DOMAIN_START, ICOM_KEY, iv)
    empty = hashlib.md5(b"").digest()
    return bytes(h) + dom + hashlib.md5(dom).digest() + empty + empty + empty + trailer


def decode_container(raw):
    key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    da = _find_md5_region(raw, start)
    if da is None or hashlib.md5(raw[start:da]).digest() != raw[da:da + 16]: raise ValueError("container MD5")
    return autokey_decode(raw[start:da], start, key, iv)[0], start, da, key


def size_rule(len_b):
    """package B must fit range 2 of the verified package A layout (ICOM_AUX_LEN); refused otherwise - never a bigger A"""
    if len_b > ICOM_AUX_LEN:
        raise SystemExit("package B is %d bytes, %d more than ICOM's verified aux_len %#x (%d): package A would need main_len > %#x, "
                         "a layout ICOM's updater was never verified with - refused (docs/RELEASE_PACKAGES.md \"Size rule\")"
                         % (len_b, len_b - ICOM_AUX_LEN, ICOM_AUX_LEN, ICOM_AUX_LEN, ICOM_MAIN_LEN))
    return ICOM_AUX_LEN - len_b


def cmd_pack(ver, inst_path, bundle_path, ref_path, outdir, allow_bl_update=False):
    inst, bundle, ref = open(inst_path, "rb").read(), open(bundle_path, "rb").read(), open(ref_path, "rb").read()
    b = parse_bundle(bundle); bundle_rules(b, allow_bl_update)
    if b["version"] != ver: raise SystemExit("bundle version %s != %s" % (b["version"], ver))
    if inst.find(bundle) < 0: raise SystemExit("the installer image does not carry this bundle")
    pkg_b = fwmpack.pack(inst, "OPEN705 %s installer" % ver)
    fwmpack.check(pkg_b)
    size_rule(len(pkg_b))
    region = b["parts"][T_BOOTLOADER]["data"].ljust(REGION, b"\xff")
    body = (region + pkg_b).ljust(ICOM_MAIN_LEN, b"\xff")       # always the verified layout: range 2 = 0x100000-0x20FFFF
    pkg_a = make_container(ref, body)
    os.makedirs(outdir, exist_ok=True)
    na, nb = "OPEN705_%s.dat" % ver, "OPEN705_%s_UPD.dat" % ver
    ta, tb = os.path.join(outdir, ".check_" + na), os.path.join(outdir, ".check_" + nb)
    open(ta, "wb").write(pkg_a); open(tb, "wb").write(pkg_b)
    try: rep = cmd_check(ta, tb, ref_path, allow_bl_update)                      # the files get their names only when every check passed
    except BaseException:
        os.unlink(ta); os.unlink(tb); raise
    os.rename(ta, os.path.join(outdir, na)); os.rename(tb, os.path.join(outdir, nb))
    open(os.path.join(outdir, "NOTICE.txt"), "wb").write(b["parts"][T_NOTICE]["data"])
    rep["files"] = {n: dict(size=len(x), md5=md5(x), sha256=sha(x)) for n, x in ((na, pkg_a), (nb, pkg_b))}
    open(os.path.join(outdir, "manifest.json"), "w").write(json.dumps(rep, indent=1) + "\n")
    print(json.dumps(rep, indent=1))


def icom_windows(ref):
    """48-byte windows (every 4 bytes) of everything ICOM ships in the reference: decoded main domain (boot stage, main
    image decompressed, aux table, fonts / images), the sub-CPU group decompressed, both component groups as stored"""
    import dat_aux
    body, start, da, key = decode_container(ref)
    blobs = [body, lzss_decompress(body[0x10008:], struct.unpack_from("<I", body, 0x10004)[0])[0]]
    a1, a2 = dat_aux.extract(ref); blobs += [a1, a2]
    s1, d1, s2, d2, lc, _, ld, _ = struct.unpack_from("<8I", ref, 0x44)
    o = 0x64 + struct.unpack_from("<I", ref, 0x38)[0] + 16 + s1 + s2 + 16
    blobs += [ref[o:o + lc], ref[o + lc + 16:o + lc + 16 + ld]]
    w = set()
    for x in blobs:
        for i in range(0, len(x) - 48, 4):
            win = x[i:i + 48]
            if len(set(win)) >= 12: w.add(win)
    return w


# public constant tables that any implementation carries (matches inside them are reported, not counted as ICOM data)
PUBLIC_TABLES = {"MD5 T table (RFC 1321)": struct.pack("<64I", *[int(abs(math.sin(i + 1)) * 2 ** 32) & 0xFFFFFFFF for i in range(64)])}


def scan_icom(windows, data, name):
    """byte ranges of data that equal ICOM data (48-byte windows, 4-byte steps, merged); windows lying wholly inside a
    public constant table (PUBLIC_TABLES) are listed apart as public_constants and not counted"""
    pub = []
    for tname, t in PUBLIC_TABLES.items():
        k = data.find(t)
        while k >= 0: pub.append((k, k + len(t), tname)); k = data.find(t, k + 1)
    rs, ps = [], []
    for i in range(0, len(data) - 48, 4):
        if data[i:i + 48] in windows:
            inside = [p for p in pub if p[0] <= i and i + 48 <= p[1]]
            lst = ps if inside else rs
            if lst and i <= lst[-1][1]: lst[-1][1] = i + 48
            else: lst.append([i, i + 48] + ([inside[0][2]] if inside else []))
    return dict(blob=name, bytes_equal_to_icom=sum(r[1] - r[0] for r in rs), ranges=[[hex(r[0]), hex(r[1])] for r in rs],
                public_constants_bytes=sum(p[1] - p[0] for p in ps), public_constants=[[hex(p[0]), hex(p[1]), p[2]] for p in ps])


# Known, reviewed matches (docs/RELEASE_PACKAGES.md "No ICOM code - what the scan finds"): the limit per part and where they may lie.
#   bootloader  0 since bootloader 0.3 (0.2 had 288 bytes in the start code RAM part, main/bootloader/start/cpu.S 0x800..: ICOM loader sequences;
#               a 0.2 bootloader can no longer go into a release - the statement says "no ICOM code")
#   firmware    RE tables (main/firmware/rtcore/tx_tab.c tx_band, hamb; since 20261217v01 also main/firmware/rtcore/cal.c cal_default 404 B, seen by the
#               48-byte scan after the layout moved): stock data tables, allowed as RE data (owner rule 2026-12-09); q65_perm (digi,
#               the public WSJT-X Q65 permutation, 60 B) matching an ICOM index table by coincidence
#   sub-CPU     lo_tab (sub/subfw): PLL LO register table, RE data
#   bootloader body (decompressed)  the body is LZSS-compressed inside the region, so "bootloader" alone cannot see it
#               (review 2026-12-13, 7): scanned decompressed; only public constant tables may match (none counted)
ICOM_MATCH_LIMITS = {"bootloader": (0, 0, 0), "bootloader body (decompressed)": (0, 0, 0),
                     "firmware-main": (0x500, 0, 1 << 24), "sub-CPU": (0x100, 0, 1 << 24),
                     "installer code": (0, 0, 0), "notice": (0, 0, 0), "package A header": (0x64, 0, 0x64)}


def installer_has_statement(code):
    return ICOM_STATEMENT.encode() in code and b"56-byte register-poll" not in code and b"contains NO ICOM code" not in code


def cmd_check(a_path, b_path, ref_path=None, allow_bl_update=False):
    """all rules re-checked from the files; raises AssertionError on a violation"""
    import install_regions
    pa, pb = open(a_path, "rb").read(), open(b_path, "rb").read()
    rep = {}
    # package B: a firmware-main package whose payload carries a valid bundle
    fb = fwmpack.check(pb)
    payload = pb[256:]
    k, b = payload.find(PKG_MAGIC), None
    while k >= 0 and b is None:                                  # (the installer code itself holds the magic text once)
        try: b = parse_bundle(payload[k:]) if k % 16 == 0 else None
        except ValueError: b = None
        if b is None: k = payload.find(PKG_MAGIC, k + 1)
    assert b is not None, "B: no bundle in the installer"
    k_bundle = k
    bundle_rules(b, allow_bl_update)
    assert fb["load"] == 0x20100000 and fb["entry"] == 0x20100000 and fb["length"] <= 0x600000, "B: load / size"
    assert b["version"] in fb["version"], "B: header version text"
    fw = b["parts"][T_FWMAIN]["data"]; fwmpack.check(fw)
    bl = b["parts"][T_BOOTLOADER]["data"].ljust(REGION, b"\xff"); mkbl.parse(bl)
    assert mkbl.body_of(bl)[0x40:0x50] == b["model_key"], "B: model key"
    rep["B"] = dict(version=fb["version"], installer_payload=fb["length"], bundle_at=hex(0x20100000 + k), release=b["version"],
                    model=b["model"], model_key=b["model_key"].decode("latin-1"),
                    parts={p["name"]: dict(bytes=len(p["data"]), stored=len(p["stored"]), compression=p["comp"], md5=md5(p["data"]), ver=hex(p["ver"]), args=[hex(x) for x in p["args"]]) for p in b["parts"].values()},
                    package_b_bytes=len(pb), icom_aux_len=hex(ICOM_AUX_LEN), margin_bytes=ICOM_AUX_LEN - len(pb),
                    firmware_main=fwmpack.check(fw)["version"], bootloader=mkbl.parse(bl)["version"], flags=hex(b["flags"]),
                    bootloader_update_allowed=bool(b["flags"] & PKG_F_BL_UPDATE))
    # the read-only pre-install check (docs/RELEASE_PACKAGES.md "Before installing"): bootloader console on the radio
    blv = mkbl.parse(bl)["version"]
    rep["bootloader_check"] = dict(console="flash sha256 0 0xF0000", sha256=sha(bl[:BL_CHECK_LEN]), version=blv,
                                   build_id=blv.split()[-1], md5_region=md5(bl))
    assert installer_has_statement(payload[:k_bundle]) and ICOM_STATEMENT.encode() in b" ".join(b["parts"][T_NOTICE]["data"].split()), \
        "the ICOM statement in the installer / NOTICE"
    # package A: an ICOM container, body = bootloader region + package B, nothing else
    assert pa[:4] == bytes([0x44, 0x00, 0x77, 0x55]), "A: container magic"
    body, start, da, key = decode_container(pa)
    main_len, aux_off, aux_len = struct.unpack_from("<III", pa, 0x38)
    groups = struct.unpack_from("<8I", pa, 0x44)
    assert (start, key) == (ICOM_DOMAIN_START, ICOM_KEY) and da == start + main_len, "A: domain"
    assert len(pb) <= ICOM_AUX_LEN, "B: %d bytes > ICOM's verified aux_len %#x (size rule)" % (len(pb), ICOM_AUX_LEN)
    assert (main_len, aux_off, aux_len) == (ICOM_MAIN_LEN, REGION, ICOM_AUX_LEN), \
        "A: layout %#x / %#x / %#x is not the verified %#x / %#x / %#x" % (main_len, aux_off, aux_len, ICOM_MAIN_LEN, REGION, ICOM_AUX_LEN)
    assert body == (bl + pb).ljust(len(body), b"\xff") and len(body) == ICOM_MAIN_LEN, "A: body is not bootloader region + package B (+ FF to 0x210000)"
    assert groups == (0,) * 8, "A: sub-CPU / component groups must be empty"
    assert len(pa) == 0x64 + main_len + 16 * 4 + 2, "A: length"
    assert pa[da + 16:da + 64] == hashlib.md5(b"").digest() * 3, "A: empty group digests"
    assert body[0x4F00:0x4F10] != TAG, "A: must take ICOM's untagged path"
    head, _ = lzss_decompress(body[0x10008:], 0x80)
    rep["A"] = dict(main_len=hex(main_len), aux_off=hex(aux_off), aux_len=hex(aux_len), domain_md5_ok=True,
                    header_versions=pa[4:0x2C].decode("latin-1"), id_block_seen_by_updater=head[0x40:0x60].decode("latin-1"))
    if ref_path:
        ref = open(ref_path, "rb").read()
        assert pa[:0x38] == ref[:0x38] and pa[-2:] == ref[-2:], "A: header format fields / trailer differ from the reference"
        sbody = decode_container(ref)[0]
        smain = lzss_decompress(sbody[0x10008:], 0x80)[0]
        assert head[0x40:0x50] == smain[0x40:0x50] and head[0x58:0x60] >= b"3.33-000", "A: updater pre-flight (model key / version)"
        # ICOM's updater on a stock radio (model of FUN_2006dab0, untagged path) over the factory flash
        stock = open(os.path.join(os.path.dirname(ref_path), "dump1.bin"), "rb").read() if os.path.exists(os.path.join(os.path.dirname(ref_path), "dump1.bin")) else None
        if stock:
            after, r = install_regions.model_untagged(pa, stock)
            assert after[:REGION] == bl and after[REGION:REGION + len(pb)] == pb, "A: modelled flash"
            assert after[0xBF0000:0xC00000] == b"\xff" * 0x10000 and r["container_md5_ok"]
            end = REGION + ICOM_AUX_LEN
            assert after[end:0xBF0000] == stock[end:0xBF0000] and after[0xC00000:] == stock[0xC00000:], "A: something else written"
            rep["A"]["model_untagged_over_dump1"] = dict(blocks_written=len(r["blocks_written_range1"]) + len(r["blocks_written_range2"]),
                                                         range1=r["range1"], range2=r["range2"], marker=r["marker_block_0xbf0000"])
        w = icom_windows(ref)
        parts = [("bootloader", bl), ("bootloader body (decompressed)", mkbl.body_of(bl)), ("installer code", payload[:k_bundle]),
                 ("firmware-main", fw), ("sub-CPU", b["parts"][T_SUBAPP]["data"]),
                 ("notice", b["parts"][T_NOTICE]["data"]), ("package A header", pa[:0x64])]
        scans = []
        for name, data in parts:
            r = scan_icom(w, data, name)
            lim, lo, hi = ICOM_MATCH_LIMITS[name]
            r["limit"] = lim
            r["within_limit"] = r["bytes_equal_to_icom"] <= lim and all(lo <= int(a, 16) and int(b_, 16) <= hi for a, b_ in r["ranges"])
            assert r["within_limit"], "ICOM data found in %s beyond the reviewed matches: %s" % (name, r)
            scans.append(r)
        # the package A body = bootloader region + package B: covered by the parts above (package B = installer code + bundle)
        rep["icom_match_scan"] = scans
    return rep


if __name__ == "__main__":
    a = sys.argv[1:]
    allow = "--allow-bl-update" in a
    a = [x for x in a if x != "--allow-bl-update"]
    if a and a[0] == "bundle" and len(a) == 7: cmd_bundle(a[1], a[2], a[3], a[4], int(a[5], 16), a[6], allow)
    elif a and a[0] == "pack" and len(a) == 6: cmd_pack(*a[1:], allow_bl_update=allow)
    elif a and a[0] == "check" and len(a) in (3, 4): print(json.dumps(cmd_check(*a[1:], allow_bl_update=allow), indent=1))
    else: raise SystemExit(__doc__)
