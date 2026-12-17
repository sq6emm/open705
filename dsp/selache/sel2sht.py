#!/usr/bin/env python3
"""EXPERIMENT: minimal linker for ISA-mode (48-bit) Selache objects -> SHT1 load file of sharc_run.
Code sections go to consecutive 48-bit words from --code; data sections to the "sparse byte
model" (see fix2147x.py) from --data: byte k of a section sits at word address base + k (sign-
extended byte), and where k % 4 == 0 the little-endian 32-bit word instead. Relocations handled:
0x0b (24-bit code address), 0x0c (32-bit immediate), and 32-bit data words; others stop.
    sel2sht.py -o prog.bin --map prog.map [--code 0x8C100] [--data 0xC1000] first.doj more.doj ..."""
import argparse
import struct
import sys

ap = argparse.ArgumentParser()
ap.add_argument("objs", nargs="+")
ap.add_argument("-o", required=True)
ap.add_argument("--map", required=True)
ap.add_argument("--code", type=lambda s: int(s, 0), default=0x8C100)
ap.add_argument("--data", type=lambda s: int(s, 0), default=0xC1000)
ap.add_argument("--entry", default="start")
a = ap.parse_args()


def cstr(b, o):
    return b[o:b.index(b"\0", o)].decode()


objs = []
pc, dp = a.code, a.data
glob = {}
for fn in a.objs:
    b = open(fn, "rb").read()
    shoff, = struct.unpack_from("<I", b, 32)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", b, 46)
    sh = [struct.unpack_from("<10I", b, shoff + i * shentsize) for i in range(shnum)]
    names = [cstr(b, sh[shstrndx][4] + s[0]) for s in sh]
    place = {}
    for i, s in enumerate(sh):
        if s[1] != 1 or names[i] == ".sel_place" or s[5] == 0:
            continue
        if s[2] & 4:                                     # code: 6 bytes big-endian per word
            if s[5] % 6:
                sys.exit("%s %s: not ISA code (size %d)" % (fn, names[i], s[5]))
            place[i] = ("c", pc)
            pc += s[5] // 6
        else:
            dp = (dp + 3) & ~3
            place[i] = ("d", dp)
            dp += (s[5] + 3) & ~3
    symsec = next(i for i, s in enumerate(sh) if s[1] == 2)
    strt = sh[sh[symsec][6]][4]
    syms = []
    for k in range(sh[symsec][5] // 16):
        nm, val, size, info, other, shndx = struct.unpack_from("<IIIBBH", b, sh[symsec][4] + 16 * k)
        name = cstr(b, strt + nm)
        addr = place[shndx][1] + val if shndx in place else None
        syms.append((name, addr, info >> 4, shndx))
        if (info >> 4) in (1, 2) and addr is not None:
            if name in glob and (info >> 4) == 1:
                sys.exit("duplicate global " + name)
            glob.setdefault(name, addr)
    objs.append((fn, b, sh, names, place, syms))

code, data, mp = {}, {}, {}
for fn, b, sh, names, place, syms in objs:
    for name, addr, bind, shndx in syms:
        if name and addr is not None and (not name.startswith(".L") or bind):
            mp[name if bind else "%s@%s" % (name, fn.split("/")[-1])] = addr
    img = {i: bytearray(b[sh[i][4]:sh[i][4] + sh[i][5]]) for i in place}
    for i, s in enumerate(sh):
        if s[1] != 4 or s[7] not in place:
            continue
        kind, base = place[s[7]]
        for k in range(s[5] // 12):
            off, info, add = struct.unpack_from("<IIi", b, s[4] + 12 * k)
            name, addr, bind, shndx = syms[info >> 8]
            if addr is None:
                if name not in glob:
                    sys.exit("%s: undefined symbol %s" % (fn, name))
                addr = glob[name]
            v, ty, d = (addr + add) & 0xFFFFFFFF, info & 0xFF, img[s[7]]
            if kind == "c" and ty == 0x0B:
                d[6 * off + 3:6 * off + 6] = struct.pack(">I", v & 0xFFFFFF)[1:]
            elif kind == "c" and ty == 0x0C:
                d[6 * off + 2:6 * off + 6] = struct.pack(">I", v)
            elif kind == "d" and ty in (0x01, 0x0C, 0x0D, 0x15, 0x1A):
                d[off:off + 4] = struct.pack("<I", v)
            else:
                sys.exit("%s %s: relocation type 0x%x at %d not handled" % (fn, names[s[7]], ty, off))
    for i, (kind, base) in place.items():
        d = img[i]
        if kind == "c":
            for k in range(len(d) // 6):
                code[base + k] = int.from_bytes(d[6 * k:6 * k + 6], "big")
        else:
            d += bytes(-len(d) % 4)
            for k in range(len(d)):
                data[base + k] = struct.unpack_from("<I", d, k)[0] if k % 4 == 0 else \
                    struct.unpack("<I", struct.pack("<i", d[k] - 256 if d[k] > 127 else d[k]))[0]


def runs(m, kind, pack):
    out, ad = b"", sorted(m)
    i = 0
    while i < len(ad):
        j = i
        while j + 1 < len(ad) and ad[j + 1] == ad[j] + 1:
            j += 1
        out += struct.pack("<III", kind, ad[i], j - i + 1) + b"".join(pack(m[x]) for x in ad[i:j + 1])
        i = j + 1
    return out


out = b"SHT1" + struct.pack("<I", glob[a.entry])
out += runs(code, 48, lambda w: struct.pack("<Q", w)[:6]) + runs(data, 32, lambda w: struct.pack("<I", w))
open(a.o, "wb").write(out)
with open(a.map, "w") as f:
    for n, ad in sorted(mp.items(), key=lambda kv: kv[1]):
        f.write("%06x %s\n" % (ad, n))
print("linked: %d code words 0x%X..0x%X, data (sparse) 0x%X..0x%X (%d used words)" %
      (len(code), a.code, pc - 1, a.data, dp - 1, len(data)))
