#!/usr/bin/env python3
"""`mkrelease.py pack` WITHOUT ICOM's file (CI, owner 2026-12-17): the container's format bytes come from tools/icom_format.py.
Same packages as `mkrelease.py pack` byte for byte; it only cannot run the ICOM match scan (that needs ICOM's file:
run `mkrelease.py check A.dat B.dat 705E140.dat` where it exists). mkrelease.py itself stays unchanged: it is one of
the sources hashed into the installer's build id (tools/build_release.sh), so editing it would change every package.

    python3 tools/relpack.py <ver> <inst.bin> <bundle.bin> <outdir> [--allow-bl-update]
"""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkrelease as M, fwmpack, icom_format as F


def pack(ver, inst_path, bundle_path, outdir, allow_bl_update=False):
    inst, bundle = open(inst_path, "rb").read(), open(bundle_path, "rb").read()
    b = M.parse_bundle(bundle); M.bundle_rules(b, allow_bl_update)
    if b["version"] != ver: raise SystemExit("bundle version %s != %s" % (b["version"], ver))
    if inst.find(bundle) < 0: raise SystemExit("the installer image does not carry this bundle")
    pkg_b = fwmpack.pack(inst, "OPEN705 %s installer" % ver)
    fwmpack.check(pkg_b)
    M.size_rule(len(pkg_b))
    region = b["parts"][M.T_BOOTLOADER]["data"].ljust(M.REGION, b"\xff")
    body = (region + pkg_b).ljust(M.ICOM_MAIN_LEN, b"\xff")
    M.icom_ref_format = lambda ref: (F.DAT_HEAD, F.DAT_TRAILER)      # the RE-derived format bytes instead of ICOM's file
    pkg_a = M.make_container(None, body)
    os.makedirs(outdir, exist_ok=True)
    na, nb = "OPEN705_%s.dat" % ver, "OPEN705_%s_UPD.dat" % ver
    ta, tb = os.path.join(outdir, ".check_" + na), os.path.join(outdir, ".check_" + nb)
    open(ta, "wb").write(pkg_a); open(tb, "wb").write(pkg_b)
    try:
        rep = M.cmd_check(ta, tb, None, allow_bl_update)
        # what the reference check of mkrelease.py proves, against the constants
        assert pkg_a[:0x38] == F.DAT_HEAD and pkg_a[-2:] == F.DAT_TRAILER, "A: header format fields / trailer"
        head = M.lzss_decompress(M.decode_container(pkg_a)[0][0x10008:], 0x80)[0]
        assert head[0x40:0x60] == F.ID_HDR, "A: updater pre-flight (model key / version)"
        rep["icom_match_scan"] = "not run: no ICOM file (mkrelease.py check A B 705E140.dat)"
    except BaseException:
        os.unlink(ta); os.unlink(tb); raise
    os.rename(ta, os.path.join(outdir, na)); os.rename(tb, os.path.join(outdir, nb))
    open(os.path.join(outdir, "NOTICE.txt"), "wb").write(b["parts"][M.T_NOTICE]["data"])
    rep["files"] = {n: dict(size=len(x), md5=M.md5(x), sha256=M.sha(x)) for n, x in ((na, pkg_a), (nb, pkg_b))}
    open(os.path.join(outdir, "manifest.json"), "w").write(json.dumps(rep, indent=1) + "\n")
    print(json.dumps(rep, indent=1))


if __name__ == "__main__":
    a = [x for x in sys.argv[1:] if x != "--allow-bl-update"]
    if len(a) != 4: raise SystemExit(__doc__)
    pack(*a, allow_bl_update="--allow-bl-update" in sys.argv)
