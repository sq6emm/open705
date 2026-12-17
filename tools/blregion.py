#!/usr/bin/env python3
"""Bootloader region image WITHOUT ICOM's file (CI): start code + body -> out/open705_bootloader.bin (+ .json).
Same image as tools/mkbl.py makes (mkbl.pack); only open705_install.dat (bootloader 0.2's installer inside ICOM's own
container) is not made - it needs the official 705E140.dat and is never part of a release.
mkbl.py itself stays unchanged: it is one of the sources hashed into the bootloader build id (build.sh).

    python3 tools/blregion.py build/boot.bin build/svc.bin out/ "bootloader 0.3 <id>"
"""
import hashlib, json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkbl

if __name__ == "__main__":
    if len(sys.argv) != 5: raise SystemExit(__doc__)
    boot_path, body_path, outdir, version = sys.argv[1:5]
    rd = lambda p: open(p, "rb").read()
    region = mkbl.pack(rd(boot_path), rd(body_path), version)
    h = mkbl.parse(region)
    os.makedirs(outdir, exist_ok=True)
    open(os.path.join(outdir, "open705_bootloader.bin"), "wb").write(region)
    man = dict(files={"open705_bootloader.bin": dict(md5=hashlib.md5(region).hexdigest(), sha256=hashlib.sha256(region).hexdigest(), size=len(region))},
               header={k: (hex(v) if isinstance(v, int) and not isinstance(v, bool) else v) for k, v in h.items()},
               start_code_bytes=len(rd(boot_path)), body_bytes=len(rd(body_path)), base=None,
               flash_map=dict(bootloader="0x000000-0x0FFFFF", firmware_main="0x100000-0xFFFFFF"))
    open(os.path.join(outdir, "open705_bootloader.json"), "w").write(json.dumps(man, indent=2) + "\n")
    print(json.dumps(man, indent=2))
    print("open705_bootloader.bin md5 %s" % hashlib.md5(region).hexdigest())
