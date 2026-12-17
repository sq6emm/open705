#!/usr/bin/env python3
"""Firmware images of the three IC-705 processors for the live page: recognise an uploaded file,
validate it and turn it into what the emulated hardware holds.

  main CPU  RZ/A1H, boots from the QSPI flash IC (IS25LP128F, 16 MiB) at 0x18000000 (XIP, boot
            mode 1). The "fw" region 0x000000-0x5FFFFF is the firmware; 0x600000-0xFFFFFF
            ("cal_keep": calibration, fonts, resources) is per radio and is never replaced.
            Accepted: raw fw .bin (<= 6 MiB, first word = reset vector), a full 16 MiB flash image
            (its fw region is used, cal_keep stays the radio's), ELF32 ARM (PT_LOAD segments by
            physical address in 0x18000000-0x185FFFFF), Intel HEX (same addresses).
  sub CPU   STM32L051R8, 64 KiB program flash at 0x08000000 (aliased at 0 with BOOT0 = 0).
            Accepted: raw .bin (<= 64 KiB, Cortex-M vector table), Intel HEX and ELF32 ARM at
            0x08000000 (or 0). Padded with 0x00, the erased state of STM32L0 flash.
  IF-DSP    ADSP-21478, SPI-slave boot from IC553 (2 MiB serial flash): the main CPU reads region 1
            (0x40000: 8-byte Icom version tag + the boot stream, each 32-bit word stored
            bit-reversed, big-endian) through RSPI4 and the FPGA into the SHARC's SPI slave; the
            program reads region 2 (0x80000) itself. Accepted: a full 2 MiB IC553 image, or an
            ADSP-2147x loader stream (.ldr: binary little-endian 32-bit words as the SHARC
            receives them, ASCII hex one word per line, or a region-1 dump in Icom's stored form)
            which is written into region 1 of the stock image. Every stream is parsed (kernel +
            tagged blocks up to FINAL_INIT, docs/research/sharc.md section 2) before it is used.

Every check returns FwError(message, forceable): forceable errors are plausibility checks (the
page asks before using the file anyway), the others are hard limits of the hardware.
"""
import hashlib
import struct

MAIN_FW_SIZE = 0x600000
MAIN_FLASH_SIZE = 0x1000000
MAIN_BASE = 0x18000000
SUB_FLASH_SIZE = 0x10000
SUB_BASE = 0x08000000
SUB_SRAM = (0x20000000, 0x20002000)          # 8 KiB SRAM of the STM32L051
DSP_IMAGE_SIZE = 0x200000
DSP_R1 = 0x40000                            # region 1 "DSP Program": tag + boot stream
DSP_R1_END = 0x80000
DSP_R2 = 0x80000                            # region 2 "DSP Data"
DSP_TAGS = {0: 'FINAL_INIT', 1: 'ZERO_LDATA', 2: 'ZERO_L48', 3: 'INIT_L16', 4: 'INIT_L32',
            5: 'INIT_L48', 6: 'INIT_L64'}


class FwError(Exception):
    def __init__(self, msg, forceable=False):
        Exception.__init__(self, msg)
        self.forceable = forceable


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def kib(n):
    return "%d bytes" % n if n < 4096 else "%.1f KiB" % (n / 1024) if n < 1 << 20 else \
        "%.2f MiB" % (n / 1048576)


# ---------------------------------------------------------------- containers: ELF, Intel HEX
def is_elf(d):
    return d[:4] == b"\x7fELF"


def elf_segments(d):
    """PT_LOAD segments with file contents of a 32-bit little-endian ARM ELF: [(paddr, bytes)]."""
    if len(d) < 52 or d[4] != 1 or d[5] != 1:
        raise FwError("ELF: only 32-bit little-endian files (ARM) are accepted")
    e_type, e_machine = struct.unpack_from("<HH", d, 16)
    if e_machine != 40:
        raise FwError("ELF: machine %d is not ARM (40)" % e_machine)
    if e_type != 2:
        raise FwError("ELF: not an executable (e_type %d); link it first" % e_type)
    phoff, = struct.unpack_from("<I", d, 28)
    phentsize, phnum = struct.unpack_from("<HH", d, 42)
    segs = []
    for i in range(phnum):
        o = phoff + i * phentsize
        if o + 32 > len(d):
            raise FwError("ELF: program header table truncated")
        p_type, p_off, p_vaddr, p_paddr, p_filesz = struct.unpack_from("<IIIII", d, o)
        if p_type != 1 or p_filesz == 0:
            continue
        if p_off + p_filesz > len(d):
            raise FwError("ELF: segment at 0x%08x runs past the end of the file" % p_paddr)
        segs.append((p_paddr, d[p_off:p_off + p_filesz]))
    if not segs:
        raise FwError("ELF: no loadable segment with contents")
    return segs


def is_ihex(d):
    s = d[:64].lstrip()
    return s[:1] == b":" and all(c in b"0123456789abcdefABCDEF:\r\n" for c in s[1:])


def ihex_segments(d):
    """Intel HEX (records 00-05): [(address, bytes)] merged into contiguous runs."""
    try:
        text = d.decode("ascii")
    except UnicodeDecodeError:
        raise FwError("Intel HEX: not an ASCII file")
    base = 0
    mem = {}
    end = False
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        if line[0] != ":" or len(line) < 11:
            raise FwError("Intel HEX line %d: not a record" % n)
        try:
            rec = bytes.fromhex(line[1:])
        except ValueError:
            raise FwError("Intel HEX line %d: bad hex digits" % n)
        if len(rec) != rec[0] + 5 or sum(rec) & 0xFF:
            raise FwError("Intel HEX line %d: length or checksum wrong" % n)
        cnt, addr, typ, data = rec[0], (rec[1] << 8) | rec[2], rec[3], rec[4:-1]
        if typ == 0:
            a = base + addr
            for i, b in enumerate(data):
                mem[a + i] = b
        elif typ == 1:
            end = True
            break
        elif typ == 2:
            base = int.from_bytes(data, "big") << 4
        elif typ == 4:
            base = int.from_bytes(data, "big") << 16
        elif typ in (3, 5):
            pass                                  # start address: the vector table decides
        else:
            raise FwError("Intel HEX line %d: unknown record type %d" % (n, typ))
    if not end:
        raise FwError("Intel HEX: no end-of-file record (file truncated?)")
    if not mem:
        raise FwError("Intel HEX: no data records")
    segs = []
    for a in sorted(mem):
        if segs and segs[-1][0] + len(segs[-1][1]) == a:
            segs[-1][1].append(mem[a])
        else:
            segs.append((a, bytearray([mem[a]])))
    return [(a, bytes(b)) for a, b in segs]


def place(segs, base, size, fill, what):
    """Lay segments [(addr, bytes)] into a window [base, base + size): image from base up to the
    last byte used, gaps filled. A segment at address < size is taken as an offset (alias)."""
    out = {}
    for a, b in segs:
        off = a - base if base <= a < base + size else a if a < size else None
        if off is None or off + len(b) > size:
            raise FwError("%s: data at 0x%08x-0x%08x lies outside 0x%08x-0x%08x" % (
                what, a, a + len(b) - 1, base, base + size - 1))
        out[off] = b
    if min(out) != 0:
        raise FwError("%s: nothing at 0x%08x, where the processor starts" % (what, base))
    n = max(o + len(b) for o, b in out.items())
    img = bytearray(fill * n)
    for o, b in out.items():
        img[o:o + len(b)] = b
    return bytes(img)


# ---------------------------------------------------------------- main CPU
def _arm_vector(w):
    """the first word is an ARM-state reset vector instruction: B, LDR PC,[PC,#imm], MOV/LDR PC"""
    return ((w >> 24) == 0xEA or (w & 0xFFFFF000) in (0xE59FF000, 0xE51FF000) or
            (w & 0xFFFFF000) == 0xE3A0F000 or w == 0xE1A00000)  # mov pc,#imm; nop


def main_image(d, stock_flash, force=False):
    """-> dict(fw=<bytes for the fw region, <= 6 MiB>, kind, warn=[...])."""
    warn = []
    if not d:
        raise FwError("empty file")
    if is_elf(d):
        fw = place(elf_segments(d), MAIN_BASE, MAIN_FW_SIZE, b"\xff", "ELF")
        kind = "ELF, %d segment(s)" % len(elf_segments(d))
    elif is_ihex(d):
        fw = place(ihex_segments(d), MAIN_BASE, MAIN_FW_SIZE, b"\xff", "Intel HEX")
        kind = "Intel HEX"
    elif len(d) == MAIN_FLASH_SIZE:
        fw = d[:MAIN_FW_SIZE]
        kind = "full 16 MiB flash image (fw region used)"
        if stock_flash is not None and d[MAIN_FW_SIZE:] != stock_flash[MAIN_FW_SIZE:MAIN_FLASH_SIZE]:
            ndiff = sum(1 for o in range(MAIN_FW_SIZE, MAIN_FLASH_SIZE, 4096)
                        if d[o:o + 4096] != stock_flash[o:o + 4096])
            warn.append("the cal_keep region (0x600000-0xFFFFFF) of the uploaded image differs from "
                        "the radio's in %d of 2560 4 KiB sectors: ignored, the radio's own "
                        "cal_keep is kept (it is per-radio and cannot be regenerated)" % ndiff)
    elif len(d) > MAIN_FW_SIZE:
        raise FwError("%s is too big: a firmware fits the 6 MiB fw region (0x000000-0x5FFFFF); "
                      "a full flash image must be exactly 16 MiB" % kib(len(d)))
    elif len(d) == DSP_IMAGE_SIZE and d[DSP_R1:DSP_R1 + 8].isdigit():
        raise FwError("this is an IC553 IF-DSP image (version tag at 0x40000): upload it in the "
                      "IF-DSP slot")
    else:
        fw = d
        kind = "raw firmware"
    if len(fw) < 4:
        raise FwError("image shorter than one word")
    w0 = struct.unpack_from("<I", fw)[0]
    if w0 in (0xFFFFFFFF, 0):
        raise FwError("the first word (reset vector at 0x18000000) is 0x%08x: erased/empty image" % w0)
    if not _arm_vector(w0) and not force:
        sp, rv = struct.unpack_from("<II", fw + bytes(8))
        hint = " It looks like a Cortex-M vector table (sub-CPU image?)." if \
            SUB_SRAM[0] <= sp <= SUB_SRAM[1] and rv & 1 else ""
        raise FwError("the first word 0x%08x at 0x18000000 is not an ARM reset vector (B, LDR PC "
                      "or MOV PC): the CPU leaves reset there in ARM state.%s" % (w0, hint), True)
    if not _arm_vector(w0):
        warn.append("first word 0x%08x is not a usual reset vector (used anyway)" % w0)
    return {"fw": bytes(fw), "kind": kind, "warn": warn}


def main_flash(fw, base_flash):
    """16 MiB flash = fw + 0xFF (erased) up to 6 MiB + cal_keep of base_flash (never replaced)."""
    return fw + b"\xff" * (MAIN_FW_SIZE - len(fw)) + base_flash[MAIN_FW_SIZE:MAIN_FLASH_SIZE]


# ---------------------------------------------------------------- sub CPU
def sub_image(d, force=False):
    """-> dict(img=<64 KiB flash contents>, kind, warn)."""
    warn = []
    if not d:
        raise FwError("empty file")
    if is_elf(d):
        segs = elf_segments(d)
        img = place(segs, SUB_BASE, SUB_FLASH_SIZE, b"\x00", "ELF")
        kind = "ELF, %d segment(s)" % len(segs)
    elif is_ihex(d):
        img = place(ihex_segments(d), SUB_BASE, SUB_FLASH_SIZE, b"\x00", "Intel HEX")
        kind = "Intel HEX"
    elif len(d) > SUB_FLASH_SIZE:
        raise FwError("%s is too big: the STM32L051R8 has 64 KiB of program flash" % kib(len(d)))
    else:
        img = d
        kind = "raw binary"
    if len(img) < 8:
        raise FwError("image shorter than the first two vectors")
    sp, rv = struct.unpack_from("<II", img)
    bad = []
    if not (SUB_SRAM[0] < sp <= SUB_SRAM[1]) or sp & 3:
        bad.append("initial SP 0x%08x is not a word address in the 8 KiB SRAM "
                   "(0x20000004-0x20002000)" % sp)
    pc = rv & ~1
    if not rv & 1:
        bad.append("reset vector 0x%08x has bit 0 clear (Cortex-M0+ runs Thumb only)" % rv)
    if not (SUB_BASE <= pc < SUB_BASE + len(img) or pc < len(img)):
        bad.append("reset vector 0x%08x does not point into the image" % rv)
    if bad and not force:
        raise FwError("not a Cortex-M vector table at 0x08000000: " + "; ".join(bad), True)
    warn += bad
    return {"img": bytes(img) + b"\x00" * (SUB_FLASH_SIZE - len(img)), "kind": kind, "warn": warn}


# ---------------------------------------------------------------- IF-DSP
def rev32(x):
    x = ((x >> 1) & 0x55555555) | ((x & 0x55555555) << 1)
    x = ((x >> 2) & 0x33333333) | ((x & 0x33333333) << 2)
    x = ((x >> 4) & 0x0F0F0F0F) | ((x & 0x0F0F0F0F) << 4)
    x = ((x >> 8) & 0x00FF00FF) | ((x & 0x00FF00FF) << 8)
    return ((x >> 16) | (x << 16)) & 0xFFFFFFFF


def ldr_parse(words):
    """Walk an ADSP-2147x boot stream (256 x 48-bit kernel words = 384 u32, then TAG/COUNT/ADDRESS
    blocks up to FINAL_INIT, as tools/sharc/r1ldr.py). -> (number of u32 used, block count).
    FwError if the words are not such a stream."""
    if len(words) < 384 + 3 + 384:
        raise FwError("too short for a boot kernel + FINAL_INIT (%d words)" % len(words))
    i, nb = 384, 0
    while i + 3 <= len(words):
        tag, cnt, addr = words[i:i + 3]
        t = tag & 0xFF
        if t not in DSP_TAGS or tag >> 16:
            raise FwError("word %d: block tag 0x%08x is not an ADSP-2147x loader tag" % (i, tag))
        i += 3
        nb += 1
        if t == 0:
            if i + 384 > len(words):
                raise FwError("FINAL_INIT block truncated")
            if nb < 2:
                raise FwError("FINAL_INIT right after the kernel: a stream without any program "
                              "block")
            return i + 384, nb
        if cnt > 0x100000 or (t != 0 and addr > 0x1000000):
            raise FwError("word %d: block %s count 0x%x / address 0x%x out of range" % (
                i - 3, DSP_TAGS[t], cnt, addr))
        i += {1: 0, 2: 0, 3: (cnt + 1) // 2, 4: cnt, 5: ((cnt + 1) // 2) * 3,
              6: 2 * cnt}[t]
        if i > len(words):
            raise FwError("block %s at 0x%x runs past the end of the stream" % (DSP_TAGS[t], addr))
    raise FwError("no FINAL_INIT block: the stream ends after %d blocks" % nb)


def dsp_region1_words(img):
    reg = img[DSP_R1:DSP_R1_END]
    return [rev32(w) for w in struct.unpack_from(">%dI" % ((len(reg) - 8) // 4), reg, 8)]


def _text_words(d):
    try:
        t = d.decode("ascii")
    except UnicodeDecodeError:
        return None
    out = []
    for line in t.replace(",", "\n").splitlines():
        s = line.split("//")[0].split("#")[0].strip()
        if not s:
            continue
        if s.lower().startswith("0x"):
            s = s[2:]
        if not s or len(s) > 8 or any(c not in "0123456789abcdefABCDEF" for c in s):
            return None
        out.append(int(s, 16))
    return out or None


def dsp_image(d, stock_img, force=False):
    """-> dict(img=<2 MiB IC553 image>, kind, warn)."""
    warn = []
    if not d:
        raise FwError("empty file")
    if len(d) == DSP_IMAGE_SIZE:
        tag = d[DSP_R1:DSP_R1 + 8]
        try:
            used, nb = ldr_parse(dsp_region1_words(d))
        except FwError as ex:
            raise FwError("2 MiB image, but region 1 (0x40000) holds no ADSP-2147x boot stream: %s"
                          % ex)
        if not tag.isdigit():
            warn.append("region 1 version tag %r is not Icom's 8 ASCII digits" % tag)
        if not d[DSP_R2:DSP_R2 + 8].isdigit():
            warn.append("region 2 (0x80000, \"DSP Data\") has no version tag: Icom's program reads "
                        "its data from there")
        if stock_img is not None and (d[:DSP_R1] != stock_img[:DSP_R1] or
                                      d[DSP_R1_END:DSP_R2] != stock_img[DSP_R1_END:DSP_R2]):
            warn.append("the part of IC553 outside the DSP regions differs from stock (used as "
                        "uploaded)")
        return {"img": bytes(d), "warn": warn,
                "kind": "IC553 image, region 1 tag %s, %d blocks" % (tag.decode("latin-1"), nb)}
    if stock_img is None:
        raise FwError("no stock IC553 image to put the loader stream into")
    # loader stream: try each encoding; of those that parse, the one with the most blocks wins
    cands = []
    tw = _text_words(d) if b"\0" not in d[:256] else None
    if tw:
        cands.append(("ASCII hex .ldr", b"", tw))
    if len(d) > 8 and d[:8].isdigit() and (len(d) - 8) % 4 == 0:
        n = (len(d) - 8) // 4
        cands.append(("region-1 dump with tag %s" % d[:8].decode(), d[:8],
                      [rev32(w) for w in struct.unpack_from(">%dI" % n, d, 8)]))
    if len(d) % 4 == 0 and not tw:
        n = len(d) // 4
        cands.append(("binary .ldr (little-endian words)", b"", list(struct.unpack("<%dI" % n, d))))
        cands.append(("Icom stored form (bit-reversed, big-endian)", b"",
                      [rev32(w) for w in struct.unpack(">%dI" % n, d)]))
    errs, good = [], []
    for kind, tag, words in cands:
        try:
            used, nb = ldr_parse(words)
        except FwError as ex:
            errs.append("%s: %s" % (kind, ex))
            continue
        good.append((nb, kind, tag, words, used))
    if good:
        nb, kind, tag, words, used = max(good, key=lambda g: g[0])
        rest = words[used:]
        if any(w not in (0, 0xFFFFFFFF) for w in rest):
            warn.append("%d words after FINAL_INIT ignored" % len(rest))
        if 8 + 4 * used > DSP_R1_END - DSP_R1:
            raise FwError("the boot stream is %s: region 1 holds %s (0x40008-0x7FFFF)" % (
                kib(4 * used), kib(DSP_R1_END - DSP_R1 - 8)))
        tag = tag or stock_img[DSP_R1:DSP_R1 + 8]
        r1 = tag + b"".join(struct.pack(">I", rev32(w)) for w in words[:used])
        img = stock_img[:DSP_R1] + r1 + b"\xff" * (DSP_R1_END - DSP_R1 - len(r1)) + \
            stock_img[DSP_R1_END:DSP_IMAGE_SIZE]
        return {"img": img, "warn": warn,
                "kind": "%s, %d blocks, %s in region 1 (tag %s)" % (kind, nb, kib(4 * used),
                                                                  tag.decode("latin-1"))}
    if not cands:
        raise FwError("neither a 2 MiB IC553 image nor an ADSP-2147x loader stream (%s, not a "
                      "multiple of 4 bytes, not ASCII hex words)" % kib(len(d)))
    raise FwError("not an ADSP-2147x boot stream (kernel + blocks + FINAL_INIT) in any known "
                  "encoding: " + " | ".join(errs))
