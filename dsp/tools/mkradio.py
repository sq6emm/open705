#!/usr/bin/env python3
"""Make the SD-card file for firmware-main's `dsp load <file> [addr] LOAD-OWN-IMAGE` (main/diag/m_boot.c) from a
loader stream (.ldr of tools/sharc/mkldr.py: little-endian u32 words), and print the numbers that command
will print for it. Own tool of open705/ifdsp; uses no ICOM data.

    mkradio.py prog.ldr -o O705RX02.LDR            write the file, print size and CRC-32
    mkradio.py --crc-stdin                         the same numbers for a .ldr on stdin (self-check of the
                                                   convention: ICOM's 3.06 stream must give 144348 / 28d03a6a,
                                                   the entry of m_boot.c's allow_dsp list)

File format = the bytes of IC553 from 0x040008 (region 1 WITHOUT its 8-digit tag): every stream word
bit-reversed, big-endian (tools/mkic553.py). What `dsp load` does with it (m_boot.c dsp_load / ldr_check,
read 2026-12-07): reads up to 0x3FFF8 bytes from offset addr (default 0), drops trailing ff bytes, rounds the
length up to whole 32-bit words (padding with ff), refuses fewer than 0x400 bytes, 8 ASCII digits at the
start (a region image with its tag), `09 aa` (a C5517 table), 16 x ff, or 256 x 00 at the start; CRC-32 as
zlib over that length; a stream that is not on its allow-list needs the word LOAD-OWN-IMAGE.
"""
import argparse
import struct
import sys
import zlib

DSP_MIN, DSP_MAX = 0x400, 0x3FFF8


def rev8(b):
    b = ((b >> 4) | (b << 4)) & 0xFF
    b = ((b & 0xCC) >> 2) | ((b & 0x33) << 2)
    return ((b & 0xAA) >> 1) | ((b & 0x55) << 1)


REV = bytes(rev8(i) for i in range(256))


def ic553_bytes(ldr):
    """LE u32 words -> each word bit-reversed, big-endian = every byte bit-reversed, same order"""
    if len(ldr) % 4:
        sys.exit("mkradio: not a whole number of 32-bit words")
    out = ldr.translate(REV)
    chk = b"".join(struct.pack(">I", int("{:032b}".format(w)[::-1], 2)) for w in struct.unpack("<8I", ldr[:32]))
    assert out[:32] == chk, "byte / word bit reversal disagree"
    return out


def as_loaded(b):
    """(length, crc, refusal or None) as m_boot.c computes them"""
    n = len(b)
    while n and b[n - 1] == 0xFF:
        n -= 1
    n = (n + 3) & ~3
    buf = b[:n] + b"\xff" * (n - len(b[:n]))
    why = None
    if len(b) > DSP_MAX:
        why = "longer than region 1 (0x3FFF8 bytes)"
    elif n < DSP_MIN:
        why = "shorter than 0x400 bytes"
    elif all(0x30 <= c <= 0x39 for c in buf[:8]):
        why = "8 ASCII digits at the start (a region image with its tag)"
    elif buf[:2] == b"\x09\xaa":
        why = "starts with 09 aa (a C5517 boot table)"
    elif buf[:16] == b"\xff" * 16:
        why = "starts with 16 x ff"
    elif not any(buf[:256]):
        why = "the first 256 bytes are 00"
    return n, zlib.crc32(buf) & 0xFFFFFFFF, why


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ldr", nargs="?")
    ap.add_argument("-o", "--out")
    ap.add_argument("--crc-stdin", action="store_true")
    a = ap.parse_args()
    if a.crc_stdin:
        n, crc, why = as_loaded(ic553_bytes(sys.stdin.buffer.read()))
        print("stdin: %u bytes of stream, crc32 %08x%s" % (n, crc, " REFUSED: " + why if why else ""))
        return 0
    if not a.ldr or not a.out:
        ap.error("need prog.ldr and -o FILE")
    b = ic553_bytes(open(a.ldr, "rb").read())
    n, crc, why = as_loaded(b)
    if why:
        sys.exit("mkradio: `dsp load` would refuse this stream: " + why)
    open(a.out, "wb").write(b)
    print("%s: file %u bytes; dsp load: %u bytes of stream, crc32 %08x (allow-list entry { 0x%08Xu, %uu, ... })" % (
        a.out, len(b), n, crc, crc, n))
    return 0


if __name__ == "__main__":
    sys.exit(main())
