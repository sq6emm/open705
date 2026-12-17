#!/usr/bin/env python3
"""Build an ADSP-2147x SPI boot stream (.ldr) for the IC-705 IF-DSP from a sasm.py program.

    mkldr.py prog.asm -o prog.ldr [--kernel K.asm] [--image STOCK_IC553 OUT_IC553] [-v]

Stream layout (sharc.md section 2, the format scripts/fwimg.py checks and the board boots):
  - 384 u32: the boot kernel, 256 x 48-bit instructions for 0x8C000 (default
    tools/sharc/examples/boot_kernel.asm, our own kernel);
  - blocks TAG, COUNT, ADDRESS + payload: INIT_L48 (5) for code outside the vector table (3 u32
    per two instructions, little-endian bit stream, start address even), INIT_L32 (4) for 32-bit
    data, INIT_L16 (3) for 16-bit parcels;
  - FINAL_INIT (0) + 384 u32: the program's interrupt vector table 0x8C000..0x8C0FF. COUNT /
    ADDRESS hold its 0x8C030 instruction the way ADI's loader does (the HLE boot of sharc.c
    restores 0x8C030 from them). The table gets: the program's own .vector / .org 0x8C0xx words,
    NOP + JUMP entry at 0x8C004 / 0x8C005 (if the program does not set them), RTI in every other
    unused vector, and the kernel's final routine at 0x8C0F0..0x8C0FF (it reloads the table
    over itself, docs/CUSTOM_DSP.md section 4).
The .ldr is binary little-endian u32, the form the live page's Firmware panel takes for the
IF-DSP; --image also writes the 2 MiB IC553 image (region 1 replaced, region 2 = stock data).
"""
import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "..", "scripts"))
import sasm  # noqa: E402

IVT, IVT_END = 0x8C000, 0x8C100
FIN = 0x8C0F0                       # the kernel's final routine (reserved in the program's table)
HDR = (0xE3FE8, 0xE4000)            # the kernel's header buffer + its KSNAP words (no program data may load there)
RTI = 0x0B3E00000000
JUMP = 0x063E00000000


def pack48(words):
    """48-bit words -> u32 (little-endian bit stream, padded to an even count)"""
    if len(words) & 1:
        words = words + [0]
    big = 0
    for k, w in enumerate(words):
        big |= (w & 0xFFFFFFFFFFFF) << (48 * k)
    return [(big >> (32 * i)) & 0xFFFFFFFF for i in range(len(words) * 3 // 2)]


def runs(addrs):
    addrs = sorted(addrs)
    out, i = [], 0
    while i < len(addrs):
        j = i
        while j + 1 < len(addrs) and addrs[j + 1] == addrs[j] + 1:
            j += 1
        out.append((addrs[i], j - i + 1))
        i = j + 1
    return out


def build(src, kernel=None, verbose=False):
    kernel = kernel or os.path.join(HERE, "examples", "boot_kernel.asm")
    k = sasm.Asm().run(open(kernel).read(), os.path.dirname(os.path.abspath(kernel)))
    if any(not IVT <= a < IVT_END for a in k.code):
        raise sasm.AsmError("the kernel must lie in 0x8C000..0x8C0FF")
    a = sasm.Asm().run(open(src).read(), os.path.dirname(os.path.abspath(src)))
    entry = a.entry if a.entry is not None else (a.first_org or 0x8C100)
    words = pack48([k.code.get(IVT + i, 0) for i in range(256)])
    # vector table of the program
    ivt = [None] * 256
    for adr, w in a.code.items():
        if IVT <= adr < IVT_END:
            if adr >= FIN:
                raise sasm.AsmError("0x%x: 0x8C0F0..0x8C0FF is reserved for the boot kernel" % adr)
            ivt[adr - IVT] = w
    if ivt[4] is None and ivt[5] is None:
        ivt[4], ivt[5] = 0, JUMP | (entry & 0xFFFFFF)
    for n in range(42):
        if n != 1 and all(ivt[4 * n + i] is None for i in range(4)):
            ivt[4 * n] = RTI
    for adr in range(FIN, IVT_END):
        ivt[adr - IVT] = k.code.get(adr, 0)
    ivt = [w or 0 for w in ivt]
    blocks = []
    # code outside the vector table: INIT_L48 runs, even start addresses
    code = {adr: w for adr, w in a.code.items() if not IVT <= adr < IVT_END}
    for adr in [x for x in code if x & 1 and x - 1 not in code]:
        code[adr - 1] = 0                       # pad to an even start (NOP)
    for start, n in runs(code):
        if not 0x80000 <= start < 0x100000:
            raise sasm.AsmError("code at 0x%x: 48-bit addresses are 0x80000..0xFFFFF" % start)
        blocks.append((5, n, start, pack48([code[start + i] for i in range(n)])))
    for start, n in runs(a.data):
        if start < HDR[1] and start + n > HDR[0]:
            raise sasm.AsmError("data at 0x%x..0x%x overlaps the boot kernel's buffer 0xE3FE8" % (
                start, start + n - 1))
        blocks.append((4, n, start, [a.data[start + i] for i in range(n)]))
    half = dict(a.half)
    for adr in [x for x in half if x & 1 and x - 1 not in half]:
        half[adr - 1] = 0
    for start, n in runs(half):
        h = [half[start + i] for i in range(n)] + ([0] if n & 1 else [])
        blocks.append((3, n, start, [h[i] | (h[i + 1] << 16) for i in range(0, len(h), 2)]))
    for tag, n, start, payload in blocks:
        words += [tag, n, start] + payload
        if verbose:
            print("block %s count %d at 0x%x (%d words)" % (
                {3: "INIT_L16", 4: "INIT_L32", 5: "INIT_L48"}[tag], n, start, len(payload)))
    w30 = ivt[0x30]
    words += [0, (w30 & 0xFFFF) << 16, w30 >> 16] + pack48(ivt)
    if verbose:
        print("FINAL_INIT: vector table, entry 0x%x; stream %d words (%d bytes)" % (
            entry, len(words), 4 * len(words)))
    return words, entry


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--kernel")
    ap.add_argument("--image", nargs=2, metavar=("STOCK", "OUT"),
                    help="also write a 2 MiB IC553 image: region 1 = this stream, rest = STOCK")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    words, entry = build(a.src, a.kernel, a.v)
    data = struct.pack("<%dI" % len(words), *words)
    try:
        import fwimg
        used, nb = fwimg.ldr_parse(words)
        if used != len(words):
            sys.exit("mkldr: fwimg.ldr_parse used %d of %d words" % (used, len(words)))
        if a.image:
            r = fwimg.dsp_image(data, open(a.image[0], "rb").read())
            open(a.image[1], "wb").write(r["img"])
            print("%s: %s" % (a.image[1], r["kind"]))
    except ImportError:
        print("mkldr: scripts/fwimg.py not found: stream not checked")
    open(a.out, "wb").write(data)
    print("%s: %d words, entry 0x%x" % (a.out, len(words), entry))


if __name__ == "__main__":
    try:
        main()
    except sasm.AsmError as e:
        sys.exit("mkldr: %s" % e)
