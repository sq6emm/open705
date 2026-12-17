#!/usr/bin/env python3
"""Package an ADSP-2147x SPI-slave loader stream (.ldr from tools/sharc/mkldr.py: little-endian
u32 words) the way region 1 of the IC-705 flash IC553 holds it. Own tool of open705/ifdsp
(2026-12-07); uses no ICOM data.

    mkic553.py prog.ldr --r1 prog_r1.bin [--image prog_ic553.bin] [--tag 00010000]

--r1     the bytes for IC553 from 0x040000: 8-byte ASCII tag, then every stream word bit-reversed
         and stored big-endian (the FPGA shifts the flash output straight into the SHARC's SPI
         slave, which receives LSB first). Not padded.
--image  a 2 MiB test image for `sharc_run --image`: 0xFF everywhere, region 1 as above. Region 2
         (0x080000, ICOM's "DSP Data") stays blank: this is NOT a restorable image of the radio's
         IC553, only an input for the emulator.
The result is read back with tools/sharc/r1ldr.py (ICOM-format parser) and checked with
scripts/fwimg.py ldr_parse; exit 1 if the stream does not come back word for word.
"""
import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "sharc"))
sys.path.insert(0, os.path.join(HERE, "..", "scripts"))
import fwimg  # noqa: E402
import r1ldr  # noqa: E402

R1, R1_SIZE, IMG_SIZE = 0x40000, 0x40000, 0x200000


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ldr")
    ap.add_argument("--r1", required=True)
    ap.add_argument("--image")
    ap.add_argument("--tag", default="00010000")
    a = ap.parse_args()
    d = open(a.ldr, "rb").read()
    if len(d) % 4:
        sys.exit("mkic553: %s is not a whole number of 32-bit words" % a.ldr)
    words = list(struct.unpack("<%dI" % (len(d) // 4), d))
    used, nb = fwimg.ldr_parse(words)
    if used != len(words):
        sys.exit("mkic553: loader stream uses %d of %d words" % (used, len(words)))
    tag = a.tag.encode("ascii")
    if len(tag) != 8 or not tag.isdigit():
        sys.exit("mkic553: the tag must be 8 ASCII digits")
    r1 = tag + b"".join(struct.pack(">I", r1ldr.rev32(w)) for w in words)
    if len(r1) > R1_SIZE:
        sys.exit("mkic553: stream of %d bytes does not fit region 1 (%d)" % (len(r1), R1_SIZE))
    img = b"\xff" * R1 + r1 + b"\xff" * (IMG_SIZE - R1 - len(r1))
    tag2, back = r1ldr.stream_words(img)
    if tag2 != tag or back[:len(words)] != words:
        sys.exit("mkic553: read-back of region 1 differs from the stream")
    open(a.r1, "wb").write(r1)
    print("%s: tag %s, %d words, %d blocks, %d bytes (IC553 0x%06x..0x%06x)" % (
        a.r1, a.tag, len(words), nb, len(r1), R1, R1 + len(r1) - 1))
    if a.image:
        open(a.image, "wb").write(img)
        print("%s: %d bytes, region 1 only (emulator input, no ICOM data)" % (a.image, len(img)))


if __name__ == "__main__":
    try:
        main()
    except fwimg.FwError as e:
        sys.exit("mkic553: %s" % e)
