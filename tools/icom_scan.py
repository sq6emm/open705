#!/usr/bin/env python3
"""icom_scan.py - is any byte sequence of ICOM's left in the open705 bootloader?

    python3 -I tools/icom_scan.py [--min 16] [--json out.json] <bootloader region image> [<boot.sym> <svc.sym>]
    python3 -I tools/icom_scan.py --control <any binary> ...      (false-positive check on code known to be our own)

What is scanned (the code the radio runs, not the compressed file):
  start code   block 0 of the region image: vectors + XIP part (flash 0x000-0x3FF) and the RAM part
               (flash 0x800-0x...: runs at 0x20004000). The header 0x400-0x447 is ours (format, CRCs).
  body         the bootloader program as the start code puts it into RAM (LZSS-decoded, tools/mkbl.py body_of)
against every ICOM image of the tree (inputs/, the user's own files):
  bootstrap_stock.bin   ICOM's boot stage (stage 0 + loader)
  dump1.bin             the radio's flash dump, whole (its block 0 = bootstrap_stock.bin), and the
                        LZSS-decoded main images of both slots
  705E140.dat           the decoded main domain, its main image LZSS-decoded, the sub-CPU parts, both
                        component groups as stored
Method: every window of --min bytes (default 16 = four ARM instructions) at EVERY byte offset of the
bootloader is looked up in every ICOM image at every byte offset; hits are extended to the longest
common run and merged. A window made of fewer than 4 different byte values (FF / 00 fill, a run of
one constant) is not counted: such windows match everywhere and carry no code.

Why 16 bytes, and why classes: both ICOM's firmware and ours are GCC output for ARM, so short runs
match by coincidence - function epilogue + next prologue (`pop {r4-r6, pc}; push {r4-r8, lr}`),
`mov r0, #n; bx lr` ladders of a switch, ChaN FatFs (which ICOM's firmware contains too), hex-digit
strings. The control run (--control on the product firmware or the diagnostics image, code that never
saw ICOM's) gives dozens of such runs of 16..48 bytes. A plain byte threshold would therefore have to
be about 50 bytes to be quiet on independent code - too coarse for the 56-byte pwrk_poll loop of 0.2.
So the threshold stays at 16 bytes and every run is CLASSIFIED; ALLOWED classes:
  vectors      8 x E59FF018 (`ldr pc, [pc, #0x18]`) at the start of block 0 and of the body: the ARM
               exception-vector idiom; the form ICOM's SD updater and `blupdate` check for
  icom_id      body +0x40..+0x5F: the radio's model key + "SX4075 Vx.xx" tag (format data ICOM's
               updater requires; extracted from the user's .dat at build time)
  public       a published constant table (symbol listed in PUBLIC_TABLES: MD5 sine table, SHA-256
               round constants, CRC-32 tables, hex-digit strings)
  fatfs        inside the object code of ChaN FatFs (main/bootloader/core/fatfs, BSD-style licence; ICOM ships it too)
  text         printable ASCII / NUL only: string literals (generic English, the radio's key labels = RE data)
  idiom        every whole instruction word of the run is one of the trivial forms any compiler emits:
               push / pop, ldm / stm on sp, bx lr, mov / mvn #imm, mov rd, rm, cmp / cmn / tst #imm,
               b / bl / b<cond>, add / sub sp, ldr / str [sp, #imm], add rd, sp, #imm, CP15 mrc / mcr,
               dsb / dmb / isb. Such a run contains no algorithm of anyone's.
In the START CODE only the vectors are allowed (it is small, hand-written + C, and it is where 0.2 had
ICOM's instructions). Everything else is a FINDING; exit code 1 when there is one."""
import argparse, bisect, hashlib, json, os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress
from ic_rza1_repack import _find_md5_region
import mkbl

ROOT = os.path.dirname(HERE)
IN = os.path.join(ROOT, "inputs")
# symbols of public constant tables (nm names; static tables show up as local symbols)
PUBLIC_TABLES = {"md5_T", "T", "K", "sha256_K", "crc_table", "crc32_tab", "cvt1", "cvt2", "uc437", "uc850", "uc852",
                 "oem2uni", "uni2oem", "ExCvt", "Tbl", "cp_code", "cp_table"}
# published constants that a compiler puts into literal pools (no symbol of their own)
PUBLIC_BYTES = [struct.pack("<4I", 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476),          # MD5 initial state (RFC 1321)
                struct.pack("<8I", 0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19)]   # SHA-256 (FIPS 180-4)


def low_entropy(w):
    return len(set(w)) < 4


def decode_dat(raw):
    key, _ = derive_key(raw)
    start, iv, _ = find_start(raw, key)
    da = _find_md5_region(raw, start)
    if da is None or hashlib.md5(raw[start:da]).digest() != raw[da:da + 16]: raise ValueError("container MD5")
    return autokey_decode(raw[start:da], start, key, iv)[0]


def lz_main(img, off):
    csz, osz = struct.unpack_from("<II", img, off)
    if not (8 < csz < len(img) - off and 0x80 <= osz < 0x1000000): return None
    try: return lzss_decompress(img[off + 8:off + 8 + csz], osz)[0]
    except Exception: return None


def icom_blobs():
    """[(name, bytes)] - every ICOM image the scan compares against"""
    # (inputs/bootstrap_705ab.bin is not used: it is bootstrap_stock.bin with the project's own A/B code patched in;
    #  its ICOM bytes are byte-identical to bootstrap_stock.bin, its other bytes are ours)
    out = []
    p = os.path.join(IN, "bootstrap_stock.bin")
    if os.path.exists(p): out.append(("bootstrap_stock.bin", open(p, "rb").read()))
    p = os.path.join(IN, "dump1.bin")
    if os.path.exists(p):
        d = open(p, "rb").read()
        out.append(("dump1.bin", d))
        for name, off in (("dump1.bin slot A main (LZSS-decoded)", 0x010000), ("dump1.bin slot B main (LZSS-decoded)", 0x600000)):
            m = lz_main(d, off)
            if m: out.append((name, m))
    p = os.path.join(IN, "705E140.dat")
    if os.path.exists(p):
        raw = open(p, "rb").read()
        body = decode_dat(raw)
        out.append(("705E140.dat main domain (decoded)", body))
        m = lz_main(body, 0x10000)
        if m: out.append(("705E140.dat main image (LZSS-decoded)", m))
        try:
            import dat_aux
            a1, a2 = dat_aux.extract(raw)
            out += [("705E140.dat sub-CPU stub", a1), ("705E140.dat sub-CPU image", a2)]
        except Exception as e:
            print("note: sub-CPU parts not extracted: %s" % e, file=sys.stderr)
        s1, d1, s2, d2, lc, _, ld, _ = struct.unpack_from("<8I", raw, 0x44)
        o = 0x64 + struct.unpack_from("<I", raw, 0x38)[0] + 16 + s1 + s2 + 16
        out += [("705E140.dat component group 1 (stored)", raw[o:o + lc]), ("705E140.dat component group 2 (stored)", raw[o + lc + 16:o + lc + 16 + ld])]
    return out


def load_syms(path):
    s = []
    if path and os.path.exists(path):
        for line in open(path):
            p = line.split()
            if len(p) == 3 and p[1] in "tTrRdDbB": s.append((int(p[0], 16), p[2]))
    s.sort()
    return s


def sym_at(syms, addr):
    i = bisect.bisect_right([a for a, _ in syms], addr) - 1
    return "%s+0x%x" % (syms[i][1], addr - syms[i][0]) if i >= 0 else "?"


def parts_of(img, boot_syms, svc_syms):
    """[(part name, bytes, base address for symbols, symbols, [(lo, hi, class) allowed ranges])]"""
    h = mkbl.parse(img)
    b0 = bytearray(img[:0x10000])
    b0[0x400:0x448] = b"\xff" * 0x48                         # our header + block-0 CRC: format data of ours
    last = max(i for i in range(len(b0)) if b0[i] != 0xFF) + 1
    body = mkbl.body_of(img)
    def addr0(o): return (0x18000000 + o) if o < 0x800 else (0x20004000 + o - 0x800)
    return [("start code (block 0)", bytes(b0[:last]), addr0, boot_syms, [(0, 0x20, "vectors")]),
            ("body (decompressed)", body, lambda o: 0x20005000 + o, svc_syms, [(0, 0x20, "vectors"), (0x40, 0x60, "icom_id")])], h


def scan(data, blobs, n):
    """maximal runs [lo, hi) of data that equal some ICOM image, each >= n bytes: [(lo, hi, blob name, blob offset)]"""
    idx = {}
    for i in range(len(data) - n + 1):
        w = data[i:i + n]
        if not low_entropy(w): idx.setdefault(w, []).append(i)
    best = {}                                                  # data offset -> (run end, blob, blob offset)
    for name, b in blobs:
        for j in range(len(b) - n + 1):
            offs = idx.get(b[j:j + n])
            if not offs: continue
            for i in offs:
                k = n
                while i + k < len(data) and j + k < len(b) and data[i + k] == b[j + k]: k += 1
                if i not in best or best[i][0] < i + k: best[i] = (i + k, name, j)
    runs = []
    for i in sorted(best):
        hi, name, j = best[i]
        if runs and i < runs[-1][1]:
            if hi > runs[-1][1]: runs[-1][1] = hi
            continue
        runs.append([i, hi, name, j])
    return runs


def map_ranges(path, needle):
    """[(lo, hi)] of the input sections of objects whose path contains needle (GNU ld map file)"""
    out, pend = [], None
    if not path or not os.path.exists(path): return out
    for line in open(path):
        p = line.split()
        if len(p) == 1 and p[0].startswith("."): pend = p[0]; continue
        if len(p) == 4 and p[0].startswith(".") and p[1].startswith("0x"): p = p[1:]
        elif not (pend and len(p) == 3 and p[0].startswith("0x")): pend = None; continue
        pend = None
        try: a, n = int(p[0], 16), int(p[1], 16)
        except ValueError: continue
        if a and n and needle in p[2]: out.append((a, a + n))
    return out


def trivial_insn(w):
    """an instruction any compiler emits in any program: no algorithm in it"""
    return (w == 0xE12FFF1E                                   # bx lr
            or (w & 0x0FFF0000) in (0x092D0000, 0x08BD0000)   # push / pop (stmdb sp! / ldmia sp!)
            or (w & 0x0E5F0000) in (0x080D0000, 0x081D0000)   # other ldm / stm on sp
            or (w & 0x0FE00000) in (0x03A00000, 0x03E00000)   # mov / mvn rd, #imm
            or (w & 0x0FEF0FF0) == 0x01A00000                 # mov rd, rm
            or (w & 0x0FFFFFD0) == 0x012FFF10                 # bx rm / blx rm
            or (w & 0x0FF0F000) in (0x03500000, 0x03700000, 0x03100000)   # cmp / cmn / tst rn, #imm
            or (w & 0x0E000000) == 0x0A000000                 # b / bl / b<cond>
            or (w & 0x0FFFF000) in (0x028DD000, 0x024DD000)   # add / sub sp, sp, #imm
            or (w & 0x0E5F0000) in (0x041D0000, 0x040D0000)   # ldr / str rt, [sp, #imm]
            or (w & 0x0FFF0000) == 0x028D0000                 # add rd, sp, #imm
            or (w & 0x0F000F10) == 0x0E000F10                 # mrc / mcr p15
            or (w & 0xFFFFFFF0) in (0xF57FF040, 0xF57FF050, 0xF57FF060))   # dsb / dmb / isb


def classify(lo, hi, data, allowed, addr, syms, lib_ranges, start_code):
    for a, b, c in allowed:
        if a - 4 <= lo and hi <= b: return c          # (a run may start in the last byte of the word before)
    if start_code: return None
    names = {sym_at(syms, addr(o)).split("+")[0] for o in range(lo, hi, 4)}
    if names and names <= PUBLIC_TABLES: return "public"
    if any(data[lo:hi] in p for p in PUBLIC_BYTES): return "public"
    if any(a <= addr(lo) and addr(hi - 1) < b for a, b in lib_ranges): return "fatfs"
    if all(32 <= c < 127 or c in (0, 9, 10, 13) for c in data[lo:hi]): return "text"
    a0 = (lo + 3) & ~3
    words = [struct.unpack_from("<I", data, o)[0] for o in range(a0, hi - 3, 4)]
    if len(words) >= 3 and all(trivial_insn(w) for w in words): return "idiom"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image"); ap.add_argument("boot_sym", nargs="?"); ap.add_argument("svc_sym", nargs="?"); ap.add_argument("svc_map", nargs="?")
    ap.add_argument("--min", type=int, default=16); ap.add_argument("--json"); ap.add_argument("--control", action="store_true")
    a = ap.parse_args()
    blobs = icom_blobs()
    print("ICOM images: " + ", ".join("%s (%d bytes)" % (nm, len(b)) for nm, b in blobs))
    img = open(a.image, "rb").read()
    lib = map_ranges(a.svc_map, "/fatfs/")
    if a.control:
        parts = [("control " + os.path.basename(a.image), img, lambda o: o, [], [])]
        info = {}
    else:
        parts, h = parts_of(img, load_syms(a.boot_sym), load_syms(a.svc_sym))
        info = dict(version=h["version"], md5=hashlib.md5(img).hexdigest(), sha256=hashlib.sha256(img).hexdigest())
        print("image %s: '%s' md5 %s sha256 %s" % (a.image, h["version"], info["md5"], info["sha256"]))
    rep = dict(image=a.image, min_len=a.min, **info, parts=[])
    findings = 0
    for name, data, addr, syms, allowed in parts:
        runs = scan(data, blobs, a.min)
        pr = dict(part=name, bytes=len(data), matches=[])
        for lo, hi, bn, bo in runs:
            c = classify(lo, hi, data, allowed, addr, syms, lib, name.startswith("start code"))
            if c is None: findings += 1
            pr["matches"].append(dict(off=hex(lo), len=hi - lo, addr=hex(addr(lo)), sym=sym_at(syms, addr(lo)) if syms else "",
                                      icom=bn, icom_off=hex(bo), cls=c or "FINDING", hex=data[lo:min(hi, lo + 24)].hex()))
        rep["parts"].append(pr)
        print("%s: %d bytes, %d runs of >= %d bytes equal to ICOM data" % (name, len(data), len(runs), a.min))
        for m in pr["matches"]:
            print("  %-8s +%-7s %4d bytes  %-28s = %s +%s  %s" % (m["cls"], m["off"][2:], m["len"], m["sym"][:28], m["icom"], m["icom_off"][2:], m["hex"]))
    rep["findings"] = findings
    cnt = {}
    for pr in rep["parts"]:
        for m in pr["matches"]: cnt[m["cls"]] = cnt.get(m["cls"], 0) + 1
    rep["classes"] = cnt
    print("classes: " + ", ".join("%s %d" % kv for kv in sorted(cnt.items())))
    print("TOTAL icom_scan: %s (%d finding%s at >= %d bytes; allowed: vectors, icom_id, public, fatfs, text, idiom - start code: vectors only)"
          % ("CLEAN" if not findings else "ICOM BYTES FOUND", findings, "" if findings == 1 else "s", a.min))
    if a.json:
        with open(a.json, "w") as f: json.dump(rep, f, indent=1)
    sys.exit(1 if findings else 0)


if __name__ == "__main__":
    main()
