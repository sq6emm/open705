#!/usr/bin/env python3
"""Regions (docs/REGIONS.md): the E and J format fields of ICOM's SD update container, the J-keyed bootloader variant, and
a model of ICOM's updater header check (REGIONS.md section 2) run on the EU and the JA package A.

    python3 emu/test_regions.py [<release dir>]

Without a release dir only the format / bootloader / model tests run. The ICOM reference files are optional (inputs/,
never in the repository): inputs/705E140.dat, 705E141.dat, 705J140.dat, 705J141.dat - every test that needs one is
skipped (and says so) when it is missing.
"""
import hashlib, os, struct, sys, zlib
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import icom_format as F, blrekey, mkbl, mkrelease as M, install_regions as IR

INP = os.path.join(ROOT, "inputs")
def _newest_rel():                            # default: the newest out/release/<ver> that has both families
    d = os.path.join(ROOT, "out", "release")
    vs = sorted(v for v in (os.listdir(d) if os.path.isdir(d) else []) if len(v) == 11 and v[8] == "v"
                and os.path.exists(os.path.join(d, v, "OPEN705_%s_JA.dat" % v)))
    return os.path.join(d, vs[-1]) if vs else None


REL = sys.argv[1] if len(sys.argv) > 1 else _newest_rel()
BL = os.path.join(ROOT, "prebuilt", "bootloader", "OPEN705_BOOTLOADER_0.6_2a2864e62388.bin")
res = []


class Skip(Exception):
    pass


def test(fn):
    try: fn(); res.append((fn.__name__, "PASS", ""))
    except Skip as e: res.append((fn.__name__, "SKIP", str(e)))
    except Exception as e: res.append((fn.__name__, "FAIL", "%s: %s" % (type(e).__name__, e)))
    print("%-40s %s %s" % res[-1], flush=True)


def ref(name):
    p = os.path.join(INP, name)
    if not os.path.exists(p): raise Skip("no " + p)
    return open(p, "rb").read()


# ---------------------------------------------------------------- format fields
def families_defined():                       # two families, each 90 bytes of format fields, only the known bytes differ
    e, j = F.FAMILY["EU"], F.FAMILY["JA"]
    assert e["id_hdr"] == F.ID_HDR and e["dat_head"] == F.DAT_HEAD and e["trailer"] == F.DAT_TRAILER == j["trailer"]
    assert e["id_hdr"][:16] == b"JEBA88IP1BQAY3AV" and j["id_hdr"][:16] == b"Q70RBTXTFUZ0LTF2"
    assert j["id_hdr"][16:] == b"SX4075 V4.52-J00" and j["dat_head"][4:12] == b"4.52-J00"
    diff = [i for i in range(0x38) if e["dat_head"][i] != j["dat_head"][i]]
    assert diff == [0x09] + list(range(0x14, 0x1C)), [hex(i) for i in diff]     # REGIONS.md: 0x09 and the sub-CPU text
    assert j["dat_head"][0x14:0x1C] == bytes(8)
    assert F.family_of_key(b"JEBA88IP1BQAY3AV") == "EU" and F.family_of_key(b"Q70RBTXTFUZ0LTF2") == "JA" and F.family_of_key(b"X" * 16) is None


def known_files_list():                       # sizes, CRC-32 and MD5 of the four official files the tools / bootloader know
    k = {f["name"]: f for f in F.KNOWN_ICOM_FILES}
    assert set(k) == {"705E140.dat", "705E141.dat", "705J140.dat", "705J141.dat"}
    assert k["705J141.dat"]["md5"] == "ed3093d8ac3239e442031782efe4ca7b" and k["705J140.dat"]["md5"] == "b605171288db4a74e0992a8f2afcb1c3"
    assert all(k[n]["family"] == "JA" for n in ("705J140.dat", "705J141.dat")) and k["705E140.dat"]["family"] == "EU"
    h = open(os.path.join(ROOT, "main", "bootloader", "core", "official_md5.h")).read().replace(" ", "").lower()
    for f in F.KNOWN_ICOM_FILES:              # the bootloader's list of official files (Restore ICOM log line)
        assert f["name"].lower() in h, f["name"]
        assert ",".join("0x%02x" % b for b in bytes.fromhex(f["md5"])) in h, f["name"] + " md5 in official_md5.h"


def known_files_match_refs():
    n = 0
    for f in F.KNOWN_ICOM_FILES:
        p = os.path.join(INP, f["name"])
        if not os.path.exists(p): continue
        d = open(p, "rb").read(); n += 1
        assert (len(d), "%08x" % (zlib.crc32(d) & 0xFFFFFFFF), hashlib.md5(d).hexdigest()) == (f["size"], f["crc32"], f["md5"]), f["name"]
    if not n: raise Skip("no ICOM file in inputs/")


def e_constants_equal_e140():
    assert F.check(ref("705E140.dat")) == []


def j_constants_equal_j140():                  # the J fields are the bytes of 705J140.dat (as the E ones are 705E140's)
    assert F.check(ref("705J140.dat"), "JA") == []


def j_constants_family_of_j141():              # 705J141: the same family fields, only the main version texts differ (4.61)
    r = ref("705J141.dat")
    assert F.check(r, "JA", exact=False) == [], F.check(r, "JA", exact=False)
    assert F.check(r, "JA") != []              # (not the exact reference)
    assert F.check(ref("705E141.dat"), "JA", exact=False) != []         # an E file is not of the J family


# ---------------------------------------------------------------- J-keyed bootloader variant
def rekey_bootloader_j():                     # same code, only the ID block at body +0x40 differs; round trip is exact
    img = open(BL, "rb").read()
    j = blrekey.rekey(img, "JA")
    hj, he = mkbl.parse(j), mkbl.parse(img)
    assert hj["version"] == he["version"]
    bj, be = mkbl.body_of(j), mkbl.body_of(img)
    assert bj[0x40:0x60] == F.FAMILY["JA"]["id_hdr"] and be[0x40:0x60] == F.ID_HDR
    assert bj[:0x40] == be[:0x40] and bj[0x60:] == be[0x60:], "only the ID block may differ"
    assert j[:0x400] == img[:0x400] and j[0x800:0x10000] == img[0x800:0x10000], "start code unchanged"
    assert blrekey.rekey(j, "EU") == img, "rekey J -> EU must give the pinned image back byte for byte"
    assert blrekey.rekey(img, "EU") == img
    assert len(j) == 0x100000 and j[0xF0000:] == b"\xff" * 0x10000


# ---------------------------------------------------------------- ICOM's header check (model of REGIONS.md section 2)
E_RADIO = dict(key=b"JEBA88IP1BQAY3AV", sub_text=b"1.20-E00", comps=F.DAT_HEAD[0x1C:0x38])
J_RADIO = dict(key=b"Q70RBTXTFUZ0LTF2", sub_text=b"1.20-J00", comps=F.DAT_HEAD[0x1C:0x38])


def model_on_official_files():                # the model accepts each family's own official file and refuses the other one
    e, j = ref("705E141.dat"), ref("705J141.dat")
    assert IR.header_check(e, E_RADIO)["accepted"] and IR.header_check(j, J_RADIO)["accepted"]
    r = IR.header_check(j, E_RADIO); assert not r["accepted"] and r["error"] == -0x13, r
    r = IR.header_check(e, J_RADIO); assert not r["accepted"] and r["error"] == -0x13, r
    assert IR.header_check(j, J_RADIO)["sub_flag"] == 0 and IR.header_check(e, E_RADIO)["sub_flag"] == 0


def pkg(region):
    if not REL: raise Skip("no release dir given")
    ver = os.path.basename(REL.rstrip("/"))
    return open(os.path.join(REL, "OPEN705_%s_%s.dat" % (ver, region)), "rb").read()


def e_updater_eu_yes_ja_no():                 # stock E radio: EU accepted (no sub / component step), JA refused before any write
    r = IR.header_check(pkg("EU"), E_RADIO)
    assert r["accepted"] and r["sub_flag"] == 0 and r["comp_flags"] == 0, r
    r = IR.header_check(pkg("JA"), E_RADIO)
    assert not r["accepted"] and r["error"] == -0x13, r


def j_updater_ja_yes_eu_no():                 # stock J radio (J key as the running firmware's, sub text 1.20-J00): JA accepted, EU refused
    r = IR.header_check(pkg("JA"), J_RADIO)
    assert r["accepted"] and r["sub_flag"] == 0 and r["comp_flags"] == 0, r
    r = IR.header_check(pkg("EU"), J_RADIO)
    assert not r["accepted"] and r["error"] == -0x13, r


def packages_carry_family_fields():           # header, trailer and the ID block ICOM's pre-flight decodes, per region
    for region in ("EU", "JA"):
        a, fam = pkg(region), F.FAMILY[region]
        assert a[:0x38] == fam["dat_head"][:0x38] and a[-2:] == fam["trailer"], region
        head = M.lzss_decompress(M.decode_container(a)[0][0x10008:], 0x80)[0]
        assert head[0x40:0x60] == fam["id_hdr"], region
        assert struct.unpack_from("<III", a, 0x38) == (M.ICOM_MAIN_LEN, M.REGION, M.ICOM_AUX_LEN)
        assert struct.unpack_from("<8I", a, 0x44) == (0,) * 8


def package_a_names_listed_by_icom():         # ICOM's updater lists only names of <= 23 characters before .dat (J 1.40 on QEMU, 2026-12-20)
    if not REL: raise Skip("no release dir given")
    ver = os.path.basename(REL.rstrip("/"))
    for region in ("EU", "JA"):
        n = "OPEN705_%s_%s" % (ver, region)
        assert os.path.exists(os.path.join(REL, n + ".dat")) and len(n) <= 23, n
    long_names = [f for f in os.listdir(REL) if f.endswith(".dat") and "_UPD" not in f and len(f) - 4 > 23]
    assert not long_names, "package A files ICOM's updater would not list: %s" % long_names


def ja_package_b_keyed_j():                   # package B JA: bundle key = J, bootloader = the J variant of the same build
    ver = os.path.basename(REL.rstrip("/")) if REL else None
    if not ver: raise Skip("no release dir given")
    for region, name in (("EU", "OPEN705_%s_UPD.dat" % ver), ("JA", "OPEN705_%s_JA_UPD.dat" % ver)):
        pb = open(os.path.join(REL, name), "rb").read()
        pay = pb[256:]; k = pay.find(M.PKG_MAGIC); b = None
        while k >= 0 and b is None:
            try: b = M.parse_bundle(pay[k:]) if k % 16 == 0 else None
            except ValueError: b = None
            if b is None: k = pay.find(M.PKG_MAGIC, k + 1)
        assert b is not None, name
        assert b["model_key"] == F.FAMILY[region]["id_hdr"][:16], (name, b["model_key"])
        bl = b["parts"][M.T_BOOTLOADER]["data"].ljust(0x100000, b"\xff")
        assert mkbl.body_of(bl)[0x40:0x60] == F.FAMILY[region]["id_hdr"], name
        a = pkg(region)                       # two-step install (since v0.5): range 2 = the step-1 installer of the same family
        body = M.decode_container(a)[0]
        ps = body[0x100000:0x100000 + 256 + struct.unpack_from("<I", body, 0x100000 + 56)[0]]
        ks, s = M.find_bundle(ps[256:])
        assert s is not None and s["stage1"] and s["model_key"] == b["model_key"], "package A %s: no step-1 installer of the family" % region
        assert s["parts"][M.T_BOOTLOADER]["stored"] == b["parts"][M.T_BOOTLOADER]["stored"], "package A %s: step-1 bootloader part != package B %s" % (region, name)
        assert open(os.path.join(REL, "sdcard" + ("" if region == "EU" else "_" + region), "recovery.dat"), "rb").read() == pb, "sdcard: recovery.dat"


def ja_a_header_matches_j141():               # the fields 0x0C..0x37 ICOM's J header check compares are the same in 705J141.dat
    r = ref("705J141.dat")
    assert r[0x0C:0x38] == pkg("JA")[0x0C:0x38], "fields 0x0C..0x37 differ from 705J141"


def ja_packages_check_and_icom_scan():        # every build rule of the JA pair against 705J140 (as rel-check does for EU with
    # 705E140), and the ICOM-data scan of the JA parts against both J files (no sub-CPU image in them) and against 705E140
    # (its sub-CPU image: the JA bundle carries the same sub-CPU part as EU)
    if not REL: raise Skip("no release dir given")
    ver = os.path.basename(REL.rstrip("/"))
    refs = [os.path.join(INP, n) for n in ("705J140.dat", "705J141.dat", "705E140.dat")]
    for p in refs + [os.path.join(INP, "dump1.bin")]:
        if not os.path.exists(p): raise Skip("no " + p)
    for b, allow in (("OPEN705_%s_JA_UPD.dat" % ver, False), ("OPEN705_%s_JA_UPD_WITH_BL07.dat" % ver, True)):
        pa, pb = os.path.join(REL, "OPEN705_%s_JA.dat" % ver), os.path.join(REL, b)
        if not os.path.exists(pb): continue   # the WITH_BL variant is built with BL_VARIANT=1 only
        r = M.cmd_check(pa, pb, refs[0], allow_bl_update=allow)
        assert r["A"]["model_untagged_over_dump1"]["blocks_written"] == 33 and r["B"]["model_key"] == "Q70RBTXTFUZ0LTF2", r["A"]
        for rp in refs[1:]:
            M.icom_scan_packages(pa, pb, rp)
        print("    %s: rules + scan vs 705J140 / 705J141 / 705E140 within the limits (firmware-main %d B)"
              % (b, {s["blob"]: s["bytes_equal_to_icom"] for s in r["icom_match_scan"]}["firmware-main"]))


for t in (families_defined, known_files_list, known_files_match_refs, e_constants_equal_e140, j_constants_equal_j140,
          j_constants_family_of_j141, rekey_bootloader_j, model_on_official_files, e_updater_eu_yes_ja_no, j_updater_ja_yes_eu_no,
          packages_carry_family_fields, package_a_names_listed_by_icom, ja_package_b_keyed_j, ja_a_header_matches_j141,
          ja_packages_check_and_icom_scan):
    test(t)
n = sum(1 for r in res if r[1] == "PASS"); s = sum(1 for r in res if r[1] == "SKIP")
print("TOTAL regions: %d/%d passed, %d skipped" % (n, len(res) - s, s))
sys.exit(0 if n + s == len(res) else 1)
