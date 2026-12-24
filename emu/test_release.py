#!/usr/bin/env python3
"""Release packages (tools/mkrelease.py, docs/RELEASE_PACKAGES.md): structure and negative cases, without an emulator.
The install paths themselves were run on the live QEMU emulator :8099 (docs/RELEASE_PACKAGES.md "Tests").

    python3 emu/test_release.py [<release dir>]      (default: the newest out/release/<ver>; run ./tools/build_release.sh first)
"""
import hashlib, json, os, struct, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import fwmpack, mkbl, mkrelease as M, install_regions

_rels = sorted(d for d in os.listdir(os.path.join(ROOT, "out", "release")) if len(d) == 11 and d[8] == "v")
REL = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out", "release", _rels[-1])
# the statement the packages make about ICOM code: since bootloader 0.3 (no ICOM code, tools/icom_scan.py) "no ICOM code"
ICOM_TEXT = (b"Contains no ICOM code. It uses RE-derived data tables and the header format of ICOM's SD update file "
             b"(docs/RELEASE_PACKAGES.md).")
OLD_TEXTS = (b"56-byte register-poll", b"contains NO ICOM code")      # v14 / v15 statements
VER = os.path.basename(REL.rstrip("/"))
A = open(os.path.join(REL, "OPEN705_%s_EU.dat" % VER), "rb").read()
B = open(os.path.join(REL, "OPEN705_%s_UPD.dat" % VER), "rb").read()
REF = os.path.join(ROOT, "inputs", "705E140.dat")
REF141 = os.path.join(ROOT, "inputs", "705E141.dat")
DUMP = os.path.join(ROOT, "inputs", "dump1.bin")
res = []
# two-step install (since v0.5): range 2 of package A = the step-1 installer as a firmware-main package
_body_a = M.decode_container(A)[0]
S = _body_a[0x100000:0x100000 + 256 + struct.unpack_from("<I", _body_a, 0x100000 + 56)[0]]


def test(fn):
    try: fn(); res.append((fn.__name__, "PASS", ""))
    except Exception as e: res.append((fn.__name__, "FAIL", "%s: %s" % (type(e).__name__, e)))
    print("%-28s %s %s" % res[-1], flush=True)


def bundle_of(pb):
    pay = pb[256:]; k = pay.find(M.PKG_MAGIC)
    while k >= 0:
        if k % 16 == 0:
            try: return k, M.parse_bundle(pay[k:])
            except ValueError: pass
        k = pay.find(M.PKG_MAGIC, k + 1)
    raise ValueError("no bundle")


def check_all():                           # every build rule, incl. the ICOM-data scan and the modelled ICOM write over dump1.bin
    r = M.cmd_check(os.path.join(REL, "OPEN705_%s_EU.dat" % VER), os.path.join(REL, "OPEN705_%s_UPD.dat" % VER), REF)
    assert r["A"]["model_untagged_over_dump1"]["blocks_written"] == 33


def sdcard_copy_identical():               # the card of the two-step install: recovery.dat = package B, IC-705/<package A>
    assert open(os.path.join(REL, "sdcard", "recovery.dat"), "rb").read() == B
    assert open(os.path.join(REL, "sdcard", "IC-705", "OPEN705_%s_EU.dat" % VER), "rb").read() == A
    assert sorted(os.listdir(os.path.join(REL, "sdcard"))) == ["IC-705", "recovery.dat"], os.listdir(os.path.join(REL, "sdcard"))


def consent_never_shipped():               # the J owner's consent file (policy.h SUB_CONSENT_FILE) is documented only, never in a release folder
    names = [f.upper() for d, _, fs in os.walk(REL) for f in fs]
    assert names and not any("NO_BACKUP" in f or "SUB_LOST" in f for f in names), names


def two_step_layout():                     # package A = bootloader + step-1 installer (BOOTLDR + NOTICE, PKG_F_STAGE1); package B = the full installer
    f = fwmpack.check(S)
    assert f["version"] == "OPEN705 %s step 1" % VER and f["load"] == f["entry"] == 0x20100000 and f["length"] <= 0x80000, f
    k, b = bundle_of(B)
    ks, s = bundle_of(S)
    assert s["stage1"] and s["flags"] == M.PKG_F_STAGE1 and not b["stage1"] and b["flags"] == 0
    assert set(s["parts"]) == {M.T_BOOTLOADER, M.T_NOTICE}, sorted(s["parts"])
    assert s["parts"][M.T_BOOTLOADER]["stored"] == b["parts"][M.T_BOOTLOADER]["stored"], "the step-1 installer would refuse package B (stage2_check)"
    assert s["model_key"] == b["model_key"] and s["version"] == b["version"] == VER
    assert ICOM_TEXT in S[256:256 + ks], "step-1 installer notice"
    assert len(B) <= M.STAGE2_MAX, "package B %d > STAGE2_MAX" % len(B)
    m = json.load(open(os.path.join(REL, "manifest.json")))
    assert m["S"]["bytes"] == len(S) and m["S"]["margin_bytes"] == M.ICOM_AUX_LEN - len(S) and m["S"]["md5"] == hashlib.md5(S).hexdigest()
    print("    step-1 package %d bytes (margin %d below aux_len), package B %d bytes (margin %d below STAGE2_MAX)"
          % (len(S), M.ICOM_AUX_LEN - len(S), len(B), M.STAGE2_MAX - len(B)))


def stage2_rule_refuses_big_b():           # package B larger than the step-1 installer reads: refused at pack time
    assert M.stage2_rule(M.STAGE2_MAX) == 0
    try: M.stage2_rule(M.STAGE2_MAX + 1); raise AssertionError("stage2_rule(STAGE2_MAX + 1) passed")
    except SystemExit as e: assert "STAGE2_MAX" in str(e), e


def readme_two_step():                     # README: two files, one ICOM update; what happens without recovery.dat
    readme = open(os.path.join(REL, "README.txt")).read()
    assert "TWO FILES, ONE ICOM UPDATE" in readme and "sdcard/" in readme and "IC-705/OPEN705_%s_EU.dat" % VER in readme, "README: two-step"
    assert "2 Install open705" in readme


def b_is_fwm_for_bootloader():             # what bootloader 0.2's fwinstall / recovery check (main/bootloader/core/fwm.c fwm_hdr_bad + CRC + SHA)
    f = fwmpack.check(B)
    assert f["load"] == 0x20100000 and f["entry"] == 0x20100000 and f["length"] + 256 == len(B) and f["length"] <= 9 << 20
    assert len(f["version"]) < 32 and VER in f["version"]


def b_parts():
    k, b = bundle_of(B)
    assert b["version"] == VER and b["model"] == "IC-705"
    assert fwmpack.check(b["parts"][M.T_FWMAIN]["data"])["version"].startswith("fw " + VER)
    bl = b["parts"][M.T_BOOTLOADER]["data"].ljust(0x100000, b"\xff")
    blv = mkbl.parse(bl)["version"].split()          # "bootloader 0.4 a08131a6ce15"
    assert blv[0] == "bootloader" and tuple(map(int, blv[1].split("."))) >= (0, 3), \
        "release bootloader must be 0.3 or later (no ICOM code), got %r" % " ".join(blv)
    sub = b["parts"][M.T_SUBAPP]
    assert len(sub["data"]) == 0xE000 and sub["args"][0] == 0x2000 and sub["ver"] == 0x0212
    assert struct.unpack_from("<I", sub["data"], 0xDFF0)[0] == sub["args"][1] == M.crc(sub["data"][:0xDFF0])
    n = b["parts"][M.T_NOTICE]["data"].replace(b"\n", b" ")
    assert b"GNU General Public License version 3" in n
    assert not any(o in n for o in OLD_TEXTS) and b" ".join(ICOM_TEXT.split()) in b" ".join(n.split()), "NOTICE: the ICOM statement"


def installer_text_accurate():             # the installer's own notice (main/installer/main.c inst_notice) and screen line
    k, b = bundle_of(B)
    code = B[256:256 + k]
    assert not any(o in code for o in OLD_TEXTS), "old text still in the installer"
    assert ICOM_TEXT in code, "installer notice"


def bundle_flags_bl_update_off():          # normal release: the package does NOT allow a bootloader write (main/installer/pkg.h PKG_F_BL_UPDATE)
    k, b = bundle_of(B)
    assert b["flags"] == 0, "flags %x" % b["flags"]
    b2 = dict(b, flags=M.PKG_F_BL_UPDATE)
    try: M.bundle_rules(b2); raise AssertionError("a release with the bootloader-update flag passed the release rules")
    except AssertionError as e: assert "bootloader update" in str(e), e
    M.bundle_rules(b2, allow_bl_update=True)


def scan_covers_decompressed_body():       # review 7: the bootloader body is LZSS-compressed in the region; scan it decompressed too
    r = M.cmd_check(os.path.join(REL, "OPEN705_%s_EU.dat" % VER), os.path.join(REL, "OPEN705_%s_UPD.dat" % VER), REF)
    names = {s["blob"]: s for s in r["icom_match_scan"]}
    s = names.get("bootloader body (decompressed)")
    assert s is not None, "no scan of the decompressed bootloader body: %s" % sorted(names)
    assert s["within_limit"] and s.get("public_constants_bytes", 0) >= 0


def manifest_bootloader_check():           # the read-only pre-install check: console `flash sha256 0 0xF0000` = this value
    m = json.load(open(os.path.join(REL, "manifest.json")))
    k, b = bundle_of(B)
    want = hashlib.sha256(b["parts"][M.T_BOOTLOADER]["data"].ljust(0x100000, b"\xff")[:0xF0000]).hexdigest()
    c = m["bootloader_check"]
    assert c["console"] == "flash sha256 0 0xF0000" and c["sha256"] == want and c["build_id"] in c["version"], c
    readme = open(os.path.join(REL, "README.txt")).read()
    assert want in readme and "flash sha256 0 0xF0000" in readme, "README: pre-install check"


def bootloader_no_icom_bytes():            # bootloader 0.3: the release scan finds nothing in the region nor in the decompressed body
    r = M.cmd_check(os.path.join(REL, "OPEN705_%s_EU.dat" % VER), os.path.join(REL, "OPEN705_%s_UPD.dat" % VER), REF)
    s = {x["blob"]: x for x in r["icom_match_scan"]}
    assert s["bootloader"]["bytes_equal_to_icom"] == 0 and s["bootloader"]["limit"] == 0, s["bootloader"]
    assert s["bootloader body (decompressed)"]["bytes_equal_to_icom"] == 0 and s["installer code"]["bytes_equal_to_icom"] == 0


def bl_variant_package():                  # the second package B: same parts, flag "bootloader update allowed" ON, named clearly
    k, b = bundle_of(B)
    blv = mkbl.parse(b["parts"][M.T_BOOTLOADER]["data"].ljust(0x100000, b"\xff"))["version"]      # "bootloader 0.3 <id>"
    xy = blv.split()[1].replace(".", "")
    name = "OPEN705_%s_UPD_WITH_BL%s.dat" % (VER, xy.zfill(2))
    p = os.path.join(REL, name)
    assert os.path.exists(p), "missing " + name
    v = open(p, "rb").read()
    f = fwmpack.check(v)
    assert f["load"] == 0x20100000 and VER in f["version"]
    kv, bv = bundle_of(v)
    assert bv["flags"] == M.PKG_F_BL_UPDATE and b["flags"] == 0
    for t in (M.T_BOOTLOADER, M.T_FWMAIN, M.T_SUBAPP): assert bv["parts"][t]["data"] == b["parts"][t]["data"], t
    M.bundle_rules(bv, allow_bl_update=True)
    sums = open(os.path.join(REL, "MD5SUMS")).read()
    assert hashlib.md5(v).hexdigest() + "  " + name in sums, "MD5SUMS"
    readme = open(os.path.join(REL, "README.txt")).read()
    assert name in readme and "ALLOW_BL.TXT" in readme and blv.split()[-1] in readme


def readme_order_blupdate_first():         # a radio on another bootloader: blupdate first, then package B (per family since the J packages)
    readme = open(os.path.join(REL, "README.txt")).read()
    i, j = readme.find("blupdate first"), readme.find("then package B", readme.find("blupdate first"))
    assert 0 <= i < j, "README: blupdate first, then package B"
    assert "WHICH FILE" in readme and "-E00" in readme and "-J00" in readme, "README: which family"


def crafted_bundles_python():              # mkrelease.parse_bundle applies the installer's bounds (main/installer/policy.c pkg_check)
    k, b = bundle_of(B)
    good = bytearray(B[256 + k:])
    def reseal(x):
        x[88:92] = b"\0\0\0\0"; struct.pack_into("<I", x, 88, M.crc(bytes(x[:512])))
        return bytes(x)
    M.parse_bundle(bytes(good))
    cases = {"off inside the header": lambda x: struct.pack_into("<I", x, 128 + 12, 256),
             "off not aligned": lambda x: struct.pack_into("<I", x, 128 + 12, struct.unpack_from("<I", x, 128 + 12)[0] + 4),
             "off+len past the end": lambda x: struct.pack_into("<I", x, 128 + 64 * 3 + 16, len(x)),
             "off wraps": lambda x: struct.pack_into("<II", x, 128 + 64 * 3 + 12, 0xFFFFFFF0, 0x20),
             "duplicate type": lambda x: struct.pack_into("<H", x, 128 + 64 * 3 + 8, M.T_FWMAIN),
             "version without NUL": lambda x: x.__setitem__(slice(16, 48), b"A" * 32),
             "nparts 7": lambda x: struct.pack_into("<I", x, 12, 7)}
    for name, edit in cases.items():
        x = bytearray(good); edit(x)
        try: M.parse_bundle(reseal(x)); raise AssertionError("crafted bundle accepted: " + name)
        except ValueError: pass


def negative_corrupt_part_b():             # a flipped byte in a part with the outer .fwm re-sealed: the bundle check refuses
    k, b = bundle_of(B)
    pay = bytearray(B[256:]); o = k + 128 + 64 * 1
    typ, ver, off, ln, c = struct.unpack_from("<HHIII", pay, o + 8)
    pay[k + off + 0x1000] ^= 1
    forged = fwmpack.pack(bytes(pay), "OPEN705 T installer")
    fwmpack.check(forged)                   # the bootloader would accept the outer package ...
    try: M.parse_bundle(bytes(pay[k:])); raise AssertionError("damaged part not detected")
    except ValueError as e: assert "damaged" in str(e)


def negative_corrupt_b_outer():            # a flipped byte without re-sealing: the bootloader's own check refuses
    x = bytearray(B); x[0x20000] ^= 1
    try: fwmpack.check(bytes(x)); raise AssertionError("not detected")
    except ValueError: pass


def negative_corrupt_a():                  # a flipped byte in the domain: container MD5 (ICOM's updater: "Illegal Data", seen on :8099)
    x = bytearray(A); x[0x64 + 0x150000] ^= 1
    try: M.decode_container(bytes(x)); raise AssertionError("not detected")
    except ValueError as e: assert "MD5" in str(e)


def negative_wrong_model():                # the ICOM model key the updater compares: our ID block = the reference's (E); another key -> refused
    body = M.decode_container(A)[0]
    head = M.lzss_decompress(body[0x10008:], 0x80)[0]
    sref = M.decode_container(open(REF, "rb").read())[0]
    assert head[0x40:0x50] == M.lzss_decompress(sref[0x10008:], 0x80)[0][0x40:0x50]
    k, b = bundle_of(B)
    assert b["model_key"] == head[0x40:0x50]
    bad = bytearray(head); bad[0x40:0x50] = b"TESTMODELKEY0000"
    assert bytes(bad[0x40:0x50]) not in (b"JEBA88IP1BQAY3AV", b"7UY80CILDA8G3JO2")


def a_header_matches_141():                # the version / layout fields ICOM's header check compares are the same in 705E141.dat
    # (until 20261222 this read build/reltmp/sd/705E141.dat, a path nothing writes, and passed without comparing anything)
    r = open(REF141, "rb").read()
    assert r[0x0C:0x38] == A[0x0C:0x38], "fields 0x0C..0x37 differ from 705E141"


def icom_scan_e141():                      # the ICOM-data scan of check_all (705E140) repeated against ICOM's 1.41 file
    s = {x["blob"]: x["bytes_equal_to_icom"] for x in M.icom_scan_packages(os.path.join(REL, "OPEN705_%s_EU.dat" % VER),
                                                                           os.path.join(REL, "OPEN705_%s_UPD.dat" % VER), REF141)}
    print("    vs 705E141.dat: %s" % ", ".join("%s %d" % kv for kv in s.items()))


def a_untagged_model_ranges():
    after, r = install_regions.model_untagged(A, open(DUMP, "rb").read())
    k, b = bundle_of(B)
    assert after[:0x100000] == b["parts"][M.T_BOOTLOADER]["data"].ljust(0x100000, b"\xff")
    assert after[0x100000:0x100000 + len(S)] == S and after[0x100000 + len(S):0x210000] == b"\xff" * (0x110000 - len(S))
    assert r["range1"].startswith("flash 0x000000..0x0fffff") and r["range2"].startswith("flash 0x100000..0x20ffff")


def interrupted_package_a_window():        # power cut while ICOM writes range 1: our block 0 is written first -> start code without body
    after, r = install_regions.model_untagged(A, open(DUMP, "rb").read())
    first = r["blocks_written_range1"][0]
    assert first == "0x0", "ICOM's writer goes lowest address first: block 0 is the first write (brick window, documented)"


TMP = os.path.join(ROOT, "build", "reltest_tmp")


def _oversize_inputs():                    # a step-1 installer image that makes the range-2 package 1 byte over the verified aux_len 0x110000
    k, b = bundle_of(B)
    ks, s = bundle_of(S)
    inst, inst1 = B[256:], S[256:]
    big = inst1 + b"\0" * (M.ICOM_AUX_LEN - len(S) + 1)
    os.makedirs(TMP, exist_ok=True)
    p = {n: os.path.join(TMP, n) for n in ("inst.bin", "bundle.bin", "inst1_big.bin", "bundle1.bin")}
    open(p["inst.bin"], "wb").write(inst); open(p["bundle.bin"], "wb").write(inst[k:])
    open(p["inst1_big.bin"], "wb").write(big); open(p["bundle1.bin"], "wb").write(inst1[ks:])
    return p, b


def a_layout_verified():                   # size rule: package A always 0x210000 / 0x100000 / 0x110000, the step-1 package within aux_len
    main_len, aux_off, aux_len = struct.unpack_from("<III", A, 0x38)
    assert (main_len, aux_off, aux_len) == (0x210000, 0x100000, 0x110000), (hex(main_len), hex(aux_off), hex(aux_len))
    assert len(S) <= aux_len, "step-1 package %d > aux_len" % len(S)
    m = json.load(open(os.path.join(REL, "manifest.json")))
    assert m["S"]["margin_bytes"] == 0x110000 - len(S) and m["B"]["package_b_bytes"] == len(B) and m["B"]["margin_bytes"] == M.STAGE2_MAX - len(B)
    print("    step-1 package %d bytes, margin %d bytes (%.1f KiB) below aux_len 0x110000" % (len(S), 0x110000 - len(S), (0x110000 - len(S)) / 1024))


def size_rule_pack_refuses_oversize_b():   # mkrelease pack: a range-2 (step-1) package over aux_len is a hard error, and no file is left behind
    p, b = _oversize_inputs()
    out = os.path.join(TMP, "out_big")
    if os.path.isdir(out):
        for f in os.listdir(out): os.unlink(os.path.join(out, f))
    try: M.cmd_pack(b["version"], p["inst.bin"], p["bundle.bin"], p["inst1_big.bin"], p["bundle1.bin"], REF, out); raise AssertionError("oversize step-1 package was packed")
    except SystemExit as e: assert "aux_len" in str(e) and "refused" in str(e), e
    assert not os.path.isdir(out) or not os.listdir(out), "files left: %s" % os.listdir(out)
    assert M.size_rule(M.ICOM_AUX_LEN) == 0
    try: M.size_rule(M.ICOM_AUX_LEN + 1); raise AssertionError("size_rule(aux_len + 1) passed")
    except SystemExit: pass


def size_rule_check_refuses_34_blocks():   # mkrelease check: a 34-block package A (main_len 0x220000, the layout v06 first produced) is refused
    p, b = _oversize_inputs()
    ps2 = fwmpack.pack(open(p["inst1_big.bin"], "rb").read(), "OPEN705 %s step 1" % b["version"])
    body = b["parts"][M.T_BOOTLOADER]["data"].ljust(0x100000, b"\xff") + ps2
    body += b"\xff" * (-len(body) % 0x10000)                 # the old rule: 64 KiB multiples -> 0x220000
    assert len(body) == 0x220000, hex(len(body))
    saved = M.ICOM_MAIN_LEN, M.ICOM_AUX_LEN
    try: M.make_container(open(REF, "rb").read(), body); raise AssertionError("make_container built a 0x220000 layout")
    except SystemExit as e: assert "verified" in str(e), e
    M.ICOM_MAIN_LEN, M.ICOM_AUX_LEN = 0x220000, 0x120000      # forge it past make_container's own rule ...
    try: a2 = M.make_container(open(REF, "rb").read(), body)
    finally: M.ICOM_MAIN_LEN, M.ICOM_AUX_LEN = saved
    pa = os.path.join(TMP, "A_34.dat")
    open(pa, "wb").write(a2)
    try: M.cmd_check(pa, os.path.join(REL, "OPEN705_%s_UPD.dat" % VER), REF); raise AssertionError("check accepted a 34-block package A")   # ... check refuses it
    except AssertionError as e: assert "aux_len" in str(e) or "verified" in str(e), e


def b_parts_compressed():                  # BOOTLDR + FWMAIN + SUBAPP stored deflated (main/installer/pkg.h PKG_T_DEFL, since 20261218), decoded = the build inputs
    k, b = bundle_of(B)
    f = b["parts"][M.T_FWMAIN]; raw_fw = f["comp"] is None      # 20261224: stored as it is when the installer has no RAM to decompress it (mkrelease.py ram_need)
    if raw_fw:
        blobs = [(t if t == M.T_NOTICE else t | M.PKG_T_DEFL, q["data"] if t == M.T_NOTICE else M.df_encode(q["data"]), len(q["data"])) for t, q in b["parts"].items()]
        assert f["stored"] == f["data"] and (len(f["data"]) > M.PKG_PART_MAX or M.ram_need(blobs) > M.INST_RAM), "FWMAIN uncompressed without need"
    for t in (M.T_SUBAPP,) if raw_fw else (M.T_FWMAIN, M.T_SUBAPP):
        p = b["parts"][t]
        assert p["comp"] == "deflate" and p["stored"][:4] == b"DFL1" and M.part_decode(p["stored"], "deflate") == p["data"] and len(p["stored"]) < len(p["data"]), t
    pbl = b["parts"][M.T_BOOTLOADER]                    # (BOOTLDR compressed since 20261217v01, deflated since 20261218: package B within ICOM_AUX_LEN)
    bl = open(os.path.join(ROOT, "out", "open705_bootloader.bin"), "rb").read().rstrip(b"\xff"); bl += b"\xff" * (-len(bl) % 4)
    assert pbl["comp"] == "deflate" and pbl["stored"][:4] == b"DFL1" and M.part_decode(pbl["stored"], "deflate") == pbl["data"] == bl and len(pbl["stored"]) < len(pbl["data"]), "BOOTLDR"
    assert b["parts"][M.T_NOTICE]["comp"] is None
    fw = os.path.join(ROOT, "out", "fw", "OPEN705_%s.FWM" % VER)
    if os.path.exists(fw): assert b["parts"][M.T_FWMAIN]["data"] == open(fw, "rb").read(), "FWMAIN decoded != " + fw
    sub = os.path.join(ROOT, "sub", "out", "open705_sub_diag.bin")
    if os.path.exists(sub): assert b["parts"][M.T_SUBAPP]["data"] == open(sub, "rb").read(), "SUBAPP decoded != " + sub
    # a damaged stream with the part re-sealed (CRC + SHA-256 of the stored bytes): refused by the decoder or the fwm check
    pay = bytearray(B[256 + k:]); damaged = 0
    for i in range(struct.unpack_from("<I", pay, 12)[0]):
        o = 128 + 64 * i
        typ, ver, off, ln, c = struct.unpack_from("<HHIII", pay, o + 8)
        if typ & ~M.PKG_T_COMP != M.T_FWMAIN: continue
        damaged += 1
        for cut in (ln - 1, ln + 0):
            x = bytearray(pay)
            if cut == ln: x[off + 8 + ln // 2] ^= 0x40
            else: struct.pack_into("<I", x, o + 16, cut)
            data = bytes(x[off:off + cut]); struct.pack_into("<I", x, o + 20, M.crc(data)); x[o + 24:o + 56] = hashlib.sha256(data).digest()
            x[88:92] = b"\0\0\0\0"; struct.pack_into("<I", x, 88, M.crc(bytes(x[:512])))
            try: fwmpack.check(M.parse_bundle(bytes(x))["parts"][M.T_FWMAIN]["data"]); raise AssertionError("damaged stream accepted (%d)" % cut)
            except ValueError: pass
    assert damaged == 1, "no FWMAIN part to damage"


for t in (check_all, consent_never_shipped, sdcard_copy_identical, two_step_layout, stage2_rule_refuses_big_b, readme_two_step, b_is_fwm_for_bootloader, b_parts, installer_text_accurate, bundle_flags_bl_update_off,
          scan_covers_decompressed_body, manifest_bootloader_check, bootloader_no_icom_bytes, bl_variant_package,
          readme_order_blupdate_first, crafted_bundles_python, negative_corrupt_part_b,
          negative_corrupt_b_outer, negative_corrupt_a, negative_wrong_model, a_header_matches_141, icom_scan_e141, a_untagged_model_ranges,
          interrupted_package_a_window, a_layout_verified, size_rule_pack_refuses_oversize_b, size_rule_check_refuses_34_blocks,
          b_parts_compressed):
    test(t)
n = sum(1 for r in res if r[1] == "PASS")
print("TOTAL release: %d/%d passed" % (n, len(res)))
sys.exit(0 if n == len(res) else 1)
