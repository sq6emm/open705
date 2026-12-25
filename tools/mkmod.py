#!/usr/bin/env python3
"""open705 loadable modules (docs/MODULES.md, main/modules/include/o705mod.h): build / pack / check.

    mkmod.py module   <mod.elf> <out.MOD>                 ELF linked at 0 with -q -> raw image + relocations -> "O705MODZ"
    mkmod.py manifest <out.c> <a.MOD> ...                  the manifest compiled into the resident image (name, sizes, SHA-256)
    mkmod.py payload  <fw.bin> <out.bin> <a.MOD> ... [NAME=data.bin ...]   firmware-main payload = resident image, 4 KiB pad,
                                                           "O705MDIR" (20261225: + data entries "O705DAT1", e.g. model weights)
    mkmod.py sha-h    <out.h> NAME=data.bin ...            a header with each data file's size and SHA-256 (a module that reads
                                                           a data entry checks it against these: the manifest pins the module)
    mkmod.py info     <file.MOD | payload.bin | file.fwm>

Everything is deterministic (no time stamps): the same ELF gives the same bytes. Relocation rule: R_ARM_ABS32 / TARGET1 /
ABS32_NOI against a symbol defined in the module = one table entry (word += load base); PC-relative branch / call / PREL31 /
REL32 types inside the module need nothing; any other type (MOVW / MOVT, GOT, TLS, ...) or a reference to an undefined symbol
stops the build."""
import hashlib, struct, sys, zlib

MOD_MAGIC, MODZ_MAGIC, MDIR_MAGIC, DAT_MAGIC = b"O705MOD1", b"O705MODZ", b"O705MDIR", b"O705DAT1"
ABI = 1
CHUNK = 8192
HDR = 128
NAME = 12
PAYLOAD_MAX = 0x209E0000 - 0x20100000      # the bootloader copies the payload to 0x20100000; 0x209E0000 = the no-init crumbs

R_ABS = {2, 38, 55}                         # ABS32, TARGET1, ABS32_NOI
R_PCREL = {0, 1, 3, 10, 28, 29, 30, 40, 42, 51, 102, 103}   # NONE PC24 REL32 THM_CALL CALL JUMP24 THM_JUMP24 V4BX PREL31 THM_JUMP19 THM_JUMP11 THM_JUMP8


class Elf:
    def __init__(self, data):
        if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1: raise SystemExit("mkmod: not an ELF32 little-endian file")
        self.d = data
        (self.shoff,) = struct.unpack_from("<I", data, 32)
        self.shentsize, self.shnum, self.shstrndx = struct.unpack_from("<HHH", data, 46)
        self.sh = [struct.unpack_from("<10I", data, self.shoff + i * self.shentsize) for i in range(self.shnum)]
        strtab = self.sh[self.shstrndx]
        self.names = [self._str(strtab[4], s[0]) for s in self.sh]

    def _str(self, off, i):
        e = self.d.index(b"\0", off + i)
        return self.d[off + i:e].decode()

    def section(self, name):
        for i, n in enumerate(self.names):
            if n == name: return i, self.sh[i]
        return None, None

    def symbols(self):
        i, st = self.section(".symtab")
        if st is None: raise SystemExit("mkmod: no .symtab")
        strs = self.sh[st[6]][4]
        out = []
        for k in range(st[5] // 16):
            nm, val, size, info, other, shndx = struct.unpack_from("<IIIBBH", self.d, st[4] + k * 16)
            out.append((self._str(strs, nm), val, size, info, shndx))
        return out


def build_raw(elf_bytes):
    """-> (raw image incl. the relocation table, header dict)"""
    e = Elf(elf_bytes)
    syms = e.symbols()
    by = {s[0]: s for s in syms if s[0]}
    for need in ("o705_mod_hdr", "_mod_image_end", "_mod_bss_start", "_mod_bss_end"):
        if need not in by: raise SystemExit("mkmod: symbol %s missing (main/modules/mod.ld, O705_MODULE)" % need)
    if by["o705_mod_hdr"][1] != 0: raise SystemExit("mkmod: the header is not at address 0")
    img_end, bss0, bss1 = by["_mod_image_end"][1], by["_mod_bss_start"][1], by["_mod_bss_end"][1]
    img = bytearray(img_end)
    alloc = []
    for i, s in enumerate(e.sh):
        name, typ, flags, addr, off, size = e.names[i], s[1], s[2], s[3], s[4], s[5]
        if not flags & 2 or size == 0: continue                    # SHF_ALLOC
        if name.startswith(".init_array") or name.startswith(".fini_array"): raise SystemExit("mkmod: constructors are not run by the loader")
        alloc.append((i, addr, size, typ))
        if typ == 8: continue                                       # NOBITS (.bss)
        if addr + size > img_end: raise SystemExit("mkmod: section %s past _mod_image_end" % name)
        img[addr:addr + size] = e.d[off:off + size]
    relocs = []
    for i, s in enumerate(e.sh):
        if s[1] == 4: raise SystemExit("mkmod: RELA section %s (unexpected for ARM)" % e.names[i])
        if s[1] != 9: continue                                      # SHT_REL
        tgt = s[7]
        if not e.sh[tgt][2] & 2: continue                           # relocations of debug sections
        if e.sh[tgt][1] == 8: continue
        symtab = e.sh[s[6]]
        strs = e.sh[symtab[6]][4]
        for k in range(s[5] // 8):
            r_off, r_info = struct.unpack_from("<II", e.d, s[4] + k * 8)
            typ, si = r_info & 0xFF, r_info >> 8
            nm, val, size, info, other, shndx = struct.unpack_from("<IIIBBH", e.d, symtab[4] + si * 16)
            sname = e._str(strs, nm) if nm else "(section %d)" % shndx
            if typ in R_PCREL:
                if shndx == 0 and si: raise SystemExit("mkmod: undefined symbol %s (a module may not link to the firmware)" % sname)
                continue
            if typ not in R_ABS:
                raise SystemExit("mkmod: relocation type %d at 0x%x (%s) not supported (build modules with -mword-relocations, no PIC)" % (typ, r_off, sname))
            if shndx == 0xFFF1: continue                            # absolute symbol: not moved with the module
            if shndx == 0: raise SystemExit("mkmod: undefined symbol %s (a module may not link to the firmware)" % sname)
            if r_off + 4 > img_end: raise SystemExit("mkmod: ABS32 at 0x%x outside the image" % r_off)
            relocs.append(r_off)
    relocs = sorted(set(relocs))
    for r in relocs:
        if r < HDR and r not in (92, 96, 100): raise SystemExit("mkmod: relocation inside a numeric header field (+%d)" % r)
    h = img[:HDR]
    if h[:8] != MOD_MAGIC: raise SystemExit("mkmod: no O705MOD1 header at 0")
    abi, api_min, hdr_bytes = struct.unpack_from("<HHI", h, 8)
    if abi != ABI or hdr_bytes != HDR: raise SystemExit("mkmod: header ABI %d / size %d (tool: %d / %d)" % (abi, hdr_bytes, ABI, HDR))
    struct.pack_into("<III", img, 48, img_end, bss1 - bss0, len(relocs))
    raw = bytes(img) + b"".join(struct.pack("<I", r) for r in relocs)
    return raw, parse_hdr(raw)


def parse_hdr(raw):
    h = raw[:HDR]
    abi, api_min, hb = struct.unpack_from("<HHI", h, 8)
    img, bss, rn, heap, flags = struct.unpack_from("<5I", h, 48)
    cstr = lambda b: b.split(b"\0")[0].decode()
    return dict(name=cstr(h[16:28]), version=cstr(h[28:48]), abi=abi, api_min=api_min, image=img, bss=bss, relocs=rn, heap=heap,
                flags=flags, deps=[cstr(h[68:80]), cstr(h[80:92])], ram=ram_of(img, bss, rn))


def ram_of(img, bss, rn): return (img + max(bss, rn * 4) + 4095) & ~4095


def pack_modz(raw, name):
    chunks = [raw[i:i + CHUNK] for i in range(0, len(raw), CHUNK)]
    zs = []
    for c in chunks:
        co = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
        z1 = co.compress(c) + co.flush()
        if len(z1) > len(c) * 97 // 100:                   # (hardly compressible, e.g. int8 weights: a stored block, unpacked at memcpy speed)
            co = zlib.compressobj(0, zlib.DEFLATED, -15, 9); z1 = co.compress(c) + co.flush()
        zs.append(z1)
    z = b"".join(struct.pack("<I", len(x)) for x in zs) + b"".join(zs)
    n = name.encode()
    if not n or len(n) >= NAME: raise SystemExit("mkmod: module name %r" % name)
    h = bytearray(80)
    h[0:8] = MODZ_MAGIC; h[8:8 + len(n)] = n
    struct.pack_into("<IIIII", h, 20, len(raw), CHUNK, len(chunks), len(z), zlib.crc32(z) & 0xFFFFFFFF)
    h[40:72] = hashlib.sha256(raw).digest()
    struct.pack_into("<I", h, 76, zlib.crc32(bytes(h[:76])) & 0xFFFFFFFF)
    return bytes(h) + z


def unpack_modz(m):
    """-> (name, raw); raises ValueError"""
    if len(m) < 80 or m[:8] != MODZ_MAGIC: raise ValueError("no O705MODZ magic")
    if struct.unpack_from("<I", m, 76)[0] != zlib.crc32(m[:76]) & 0xFFFFFFFF: raise ValueError("container header CRC")
    raw_n, chunk, nc, zn, zcrc = struct.unpack_from("<5I", m, 20)
    z = m[80:80 + zn]
    if len(z) != zn or zlib.crc32(z) & 0xFFFFFFFF != zcrc: raise ValueError("container data CRC")
    sizes = struct.unpack_from("<%dI" % nc, z, 0)
    p, out = 4 * nc, b""
    for s in sizes:
        out += zlib.decompress(z[p:p + s], -15); p += s
    if len(out) != raw_n: raise ValueError("raw length")
    return m[8:20].split(b"\0")[0].decode(), out


def manifest_c(mods):
    L = ["/* generated by tools/mkmod.py manifest - do not edit. The modules this resident image may run (docs/MODULES.md):",
         " * name, version, raw image bytes, RAM bytes, SHA-256 of the raw image (checked after every unpack). */",
         '#include "mod.h"', "const struct mod_manifest mod_manifest[] = {"]
    for path in mods:
        name, raw = unpack_modz(open(path, "rb").read())
        h = parse_hdr(raw)
        if h["name"] != name: raise SystemExit("mkmod: %s: container name %s, header %s" % (path, name, h["name"]))
        sha = hashlib.sha256(raw).digest()
        L.append('    { "%s", "%s", %du, %du, %du, { %s }, { "%s", "%s" } },' % (name, h["version"], len(raw), h["ram"], h["heap"],
                 ", ".join("0x%02x" % b for b in sha), h["deps"][0], h["deps"][1]))
    L.append("};")
    L.append("const uint32_t mod_manifest_n = %d;" % len(mods))
    return "\n".join(L) + "\n"


def pack_dat(name, data):
    """20261225: a data entry "O705DAT1" (64 bytes: magic, name[12], bytes, SHA-256 of the data, 8 reserved), then the data, stored
    (model weights: int8, deflate cannot shrink them; the reader takes them straight from the XIP window). 64-byte aligned in the
    directory, so the data are too (the weights' records are 64-byte blocks)."""
    if len(name) >= NAME or not name.isupper(): raise SystemExit("mkmod: bad data entry name " + name)
    return DAT_MAGIC + name.encode().ljust(NAME, b"\0") + struct.pack("<I", len(data)) + hashlib.sha256(data).digest() + b"\0" * 8 + data


def mdir(mods):
    ents, blobs, off = [], [], 24 + 20 * len(mods)
    for m in mods:
        if m[:8] not in (MODZ_MAGIC, DAT_MAGIC): raise SystemExit("mkmod: not an O705MODZ / O705DAT1 container")
        name = m[8:20].split(b"\0")[0].decode()
        off = (off + 63) & ~63 if m[:8] == DAT_MAGIC else (off + 15) & ~15
        ents.append((name, off, len(m))); blobs.append((off, m)); off += len(m)
    body = bytearray(off)
    e = b""
    for name, o, n in ents: e += name.encode().ljust(NAME, b"\0") + struct.pack("<II", o, n)
    body[24:24 + len(e)] = e
    for o, m in blobs: body[o:o + len(m)] = m
    body[0:8] = MDIR_MAGIC
    struct.pack_into("<III", body, 8, 1, len(mods), len(body))
    struct.pack_into("<I", body, 20, zlib.crc32(bytes(body[:20]) + e) & 0xFFFFFFFF)
    return bytes(body)


def payload(fw, mods):
    p = fw + b"\0" * ((-len(fw)) % 4096)
    out = p + mdir(mods)
    if len(out) > PAYLOAD_MAX: raise SystemExit("mkmod: payload %d bytes > %d (the bootloader's RAM copy must stay below 0x209E0000)" % (len(out), PAYLOAD_MAX))
    return out


def find_mdir(payload_bytes):
    """-> offset of O705MDIR in a payload (4 KiB aligned), or -1"""
    for o in range(0, len(payload_bytes), 4096):
        if payload_bytes[o:o + 8] == MDIR_MAGIC: return o
    return -1


def parse_mdir(d):
    if d[:8] != MDIR_MAGIC: raise ValueError("no O705MDIR")
    ver, n, nb, hcrc = struct.unpack_from("<4I", d, 8)
    e = d[24:24 + 20 * n]
    if zlib.crc32(d[:20] + e) & 0xFFFFFFFF != hcrc: raise ValueError("directory CRC")
    return [(e[i * 20:i * 20 + NAME].split(b"\0")[0].decode(),) + struct.unpack_from("<II", e, i * 20 + NAME) for i in range(n)]


def main(a):
    if len(a) >= 3 and a[0] == "module":
        raw, h = build_raw(open(a[1], "rb").read())
        out = pack_modz(raw, h["name"])
        open(a[2], "wb").write(out)
        print("mkmod: %s %s: image %d + bss %d bytes, %d relocations, RAM %d, stored %d (%.0f %%)" % (h["name"], h["version"], h["image"], h["bss"],
              h["relocs"], h["ram"], len(out), 100.0 * len(out) / len(raw)))
    elif len(a) >= 2 and a[0] == "manifest":
        open(a[1], "w").write(manifest_c(a[2:]))
    elif len(a) >= 3 and a[0] == "payload":
        fw = open(a[1], "rb").read()
        out = payload(fw, [pack_dat(p.split("=", 1)[0], open(p.split("=", 1)[1], "rb").read()) if "=" in p else open(p, "rb").read() for p in a[3:]])
        open(a[2], "wb").write(out)
        print("mkmod: payload %d bytes = resident %d + module directory %d (%d modules)" % (len(out), len(fw), len(out) - ((len(fw) + 4095) & ~4095), len(a) - 3))
    elif len(a) >= 2 and a[0] == "sha-h":
        L = ["/* GENERATED by tools/mkmod.py sha-h - do not edit: the data entries a module reads (size, SHA-256) */"]
        for p in a[2:]:
            name, f = p.split("=", 1); data = open(f, "rb").read()
            L.append("#define DAT_%s_BYTES %du" % (name, len(data)))
            L.append("#define DAT_%s_SHA256 { %s }" % (name, ", ".join("0x%02x" % b for b in hashlib.sha256(data).digest())))
        open(a[1], "w").write("\n".join(L) + "\n")
    elif len(a) == 2 and a[0] == "info":
        d = open(a[1], "rb").read()
        if d[:8] == MODZ_MAGIC:
            name, raw = unpack_modz(d); print(name, parse_hdr(raw), hashlib.sha256(raw).hexdigest())
        else:
            if d[:8] == b"O705FWM1": d = d[256:]
            o = find_mdir(d)
            if o < 0: raise SystemExit("no module directory")
            print("module directory at payload +0x%x" % o)
            for name, off, ln in parse_mdir(d[o:]):
                if d[o + off:o + off + 8] == DAT_MAGIC:
                    print("  %-11s %-20s stored %7d (data) sha256 %s" % (name, "-", ln - 64, d[o + off + 24:o + off + 56].hex()[:16])); continue
                n2, raw = unpack_modz(d[o:][off:off + ln]); h = parse_hdr(raw)
                print("  %-11s %-20s stored %7d raw %7d RAM %7d relocs %5d sha256 %s" % (name, h["version"], ln, len(raw), h["ram"], h["relocs"], hashlib.sha256(raw).hexdigest()[:16]))
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
