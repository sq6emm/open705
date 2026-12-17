#!/usr/bin/env python3
"""PC-side helper for the FPGA/DSP probes (main/probes/fpga_cfg, main/probes/dsp_boot).

  dspprobe.py expect <official.dat> [--clocked N]
        what the probes should print for the user's own firmware file: IC553 JEDEC ID, CRC-32 and
        used length of the four regions, the bitstream length; with --clocked N the CRC-32 of the
        first N bytes from 0x180008 (the "fpga: CONF_DONE=1 after N bytes ... crc32" line of step 2)
  dspprobe.py mkimg <official.dat | file.rbf | region3.bin> <out.img>
        RAM image for fpga_cfg step 3 (header "O7BS", length, CRC-32, flags, data). From a .dat the
        stock bitstream of the user's own file is taken; a .rbf is a plain Quartus raw binary file.
        Load it with:  svc705.py put out.img 0x20800000     then   go 0x20100000 3

Running a probe on the radio (service monitor on /dev/ttyACM0, see docs/PROBES.md):
  svc705.py put build/probes_dsp/fpga_cfg.bin 0x20100000
  svc705.py console        ->  svc> go 0x20100000 1      (and type the words the probe asks for)
"""
import os, struct, sys, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
sys.path.insert(0, os.path.join(ROOT, "emu")); sys.path.insert(0, os.path.join(ROOT, "tools"))
REGIONS = ((0x000000, 0x040000, "C5517 boot tables"), (0x040000, 0x040000, "SHARC program"), (0x080000, 0x100000, "DSP data"), (0x180000, 0x080000, "FPGA bitstream"))
MAGIC = 0x5342374F


def image_of(path):
    from dspfpga import dsp_image
    return dsp_image(path)


def expect(img, clocked=None):
    out = ["IC553 JEDEC ID 9d6015 = IS25LP016D"]
    for i, (a, n, what) in enumerate(REGIONS):
        r = img[a:a + n]
        used = (len(r.rstrip(b"\xff")) + 3) & ~3
        out.append("IC553 region %d %06x+%06x crc32 %08x used %x   (%s, tag %r)" % (i, a, n, zlib.crc32(r), used, what, r[:8]))
    bs = img[0x180008:0x180000 + len(img[0x180000:].rstrip(b"\xff"))]
    out.append("bitstream: %d bytes from 0x180008 (CONF_DONE is expected within 8 bytes after that)" % len(bs))
    if clocked: out.append("crc32 of the first %d bytes from 0x180008: %08x" % (clocked, zlib.crc32(img[0x180008:0x180008 + clocked])))
    return out


def mkimg(data, icom_order):
    return struct.pack("<IIII", MAGIC, len(data), zlib.crc32(data), 1 if icom_order else 0) + data


def main():
    a = sys.argv[1:]
    if len(a) >= 2 and a[0] == "expect":
        n = int(a[a.index("--clocked") + 1], 0) if "--clocked" in a else None
        print("\n".join(expect(image_of(a[1]), n)))
    elif len(a) == 3 and a[0] == "mkimg":
        raw = open(a[1], "rb").read()
        if raw[:4] == b"D\0wU":
            img = image_of(a[1]); data = img[0x180008:0x180000 + len(img[0x180000:].rstrip(b"\xff"))]; icom = True
        elif raw[:8].isdigit() and raw[8:40] == b"\xff" * 32: data = raw[8:len(raw.rstrip(b"\xff"))]; icom = True     # region 3 dump
        else: data = raw; icom = False
        data += b"\xff" * (-len(data) % 4)
        open(a[2], "wb").write(mkimg(data, icom))
        print("%s: %d bitstream bytes, %s bit order, crc32 %08x" % (a[2], len(data), "IC553 (MSB first)" if icom else ".rbf (LSB first)", zlib.crc32(data)))
    else:
        print(__doc__); sys.exit(2)


if __name__ == "__main__":
    main()
