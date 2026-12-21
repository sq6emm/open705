#!/usr/bin/env python3
"""The two-step install (docs/RELEASE_PACKAGES.md "Two-step install") on the IC-705 QEMU machine: what happens after ICOM's
SD updater has written package A over a stock radio, up to the product firmware. Run by scripts/run_qemu_twostep.sh.

    prep   <release dir> <out dir>          (tools container)  flash_in.bin = ICOM's untagged write of package A over the
                                            stock flash inputs/dump1.bin (tools/install_regions.py model_untagged, the model of
                                            ICOM's updater); cards: sd_full.img = the release's sdcard/ (recovery.dat + IC-705/A),
                                            sd_nofile.img = IC-705/A only
    run    <case> <out dir> <flash> <sd>    (rza1h-dev container, QEMU tree at /qm) boots the machine from the reset vector
                                            with that flash and card; stops when firmware-main is the product firmware and has
                                            run for a while ("full"), or after a fixed time ("nofile"); writes
                                            <case>_flash.bin, <case>_sd.img, <case>.png, <case>.json
    verify <release dir> <out dir>          (tools container) the checks below; exit 0 = all passed

Checks: full - INSTALL.TXT holds the step-1 result ("RESULT: OK: step 1 of 2") before the full installer's
("RESULT: OK: release <ver> installed"), firmware-main in flash = the product .fwm of package B byte for byte, the bootloader
region = the release's, \\recovery.dat retired as \\recovery.done (= package B). nofile - the step-1 installer stopped
("RESULT: FAILED: package B (recovery.dat) not on the card"), firmware-main is still the step-1 installer, nothing else
written; then recovery.dat copied to that card and the machine started again from that flash ("power-cycle"): the same
end state as full.
"""
import hashlib, json, os, shutil, struct, sys, time
W = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(W, "tools")); sys.path.insert(0, os.path.join(W, "emu"))
md5 = lambda b: hashlib.md5(b).hexdigest()
rd = lambda p: open(p, "rb").read()


def rel_files(rel):
    ver = os.path.basename(rel.rstrip("/"))
    return ver, rd(os.path.join(rel, "OPEN705_%s_EU.dat" % ver)), rd(os.path.join(rel, "OPEN705_%s_UPD.dat" % ver))


def prep(rel, out):
    import install_regions, testlib
    ver, a, b = rel_files(rel)
    os.makedirs(out, exist_ok=True)
    after, r = install_regions.model_untagged(a, rd(os.path.join(W, "inputs", "dump1.bin")))
    open(os.path.join(out, "flash_in.bin"), "wb").write(after)
    open(os.path.join(out, "sd_full.img"), "wb").write(testlib.mk_sd({"recovery.dat": b, "IC-705/OPEN705_%s_EU.dat" % ver: a}, size_mb=64))
    open(os.path.join(out, "sd_nofile.img"), "wb").write(testlib.mk_sd({"IC-705/OPEN705_%s_EU.dat" % ver: a}, size_mb=64))
    print("prep: flash_in.bin md5 %s (ICOM's untagged write of %s: %s / %s), cards sd_full.img sd_nofile.img"
          % (md5(after), "OPEN705_%s_EU.dat" % ver, r["range1"], r["range2"]))


def add_recovery(rel, out, src, dst):                  # the card of an earlier run + recovery.dat (package B)
    import testlib
    ver, a, b = rel_files(rel)
    open(os.path.join(out, dst), "wb").write(testlib.sd_put(bytearray(rd(os.path.join(out, src))), "/recovery.dat", b))


def fwm_text(f):
    return f[0x100000 + 16:0x100000 + 48].split(b"\0")[0].decode("latin-1") if f[0x100000:0x100008] == b"O705FWM1" else "(none)"


def run(case, out, flash, sd):
    sys.path.insert(0, "/qm")
    import harness
    fin, fout = os.path.join(out, case + "_flash_in.bin"), os.path.join(out, case + "_flash.bin")
    shutil.copy(flash, fin); shutil.copy(flash, fout)
    os.environ["Q705_FLASH"] = fin; os.environ["Q705_FLASH_SAVE"] = fout; os.environ["Q705_SD"] = sd
    os.environ.setdefault("Q705_ICOUNT", "shift=3,sleep=off")
    harness.FLASH = fin                                    # (module constant read at import time)
    res = dict(case=case, seen=[])
    e = harness.Emu(env_extra={"RZA1H_DEBUG": "wdt"}, logfile=os.path.join(out, case + "_qemu.log"))
    try:
        t0 = time.time(); g_end = 600.0 if case != "nofile" else 120.0; product_at = None; last = None
        while time.time() - t0 < 3600:
            time.sleep(2.0)
            g = (e.vclock_ns() or 0) / 1e9
            try: txt = fwm_text(rd(fout))
            except OSError: continue
            if txt != last: res["seen"].append([round(g, 1), txt]); last = txt; print("guest %6.1f s: firmware-main '%s'" % (g, txt), flush=True)
            if txt.startswith("fw ") and product_at is None: product_at = g
            if product_at is not None and g - product_at > 40: break     # the product firmware has had 40 s to start
            if g > g_end: break
        res["guest_seconds"] = round((e.vclock_ns() or 0) / 1e9, 1); res["wall_seconds"] = round(time.time() - t0)
        res["product_at_guest_s"] = product_at
        try: e.screenshot(os.path.join(out, case + ".png")); res["lum"] = e.lum()
        except Exception as ex: res["shot"] = str(ex)
    finally:
        try: e.q.ex("quit")
        except Exception: pass
        time.sleep(1.5)
        cards = sorted((os.path.getmtime(p), p) for p in __import__("glob").glob("/tmp/emu*_sd.img"))
        if cards: shutil.copy(cards[-1][1], os.path.join(out, case + "_sd.img"))
    json.dump(res, open(os.path.join(out, case + ".json"), "w"), indent=1)
    print(json.dumps(res))


def verify(rel, out):
    import mkrelease as M, testlib
    ver, a, b = rel_files(rel)
    k, bun = M.find_bundle(b[256:])
    product = bun["parts"][M.T_FWMAIN]["data"]
    blr = bun["parts"][M.T_BOOTLOADER]["data"].ljust(0x100000, b"\xff")
    body = M.decode_container(a)[0]
    step1 = body[0x100000:0x100000 + 256 + struct.unpack_from("<I", body, 0x100000 + 56)[0]]
    flash_in = rd(os.path.join(out, "flash_in.bin"))
    results = []

    def check(name, cond, detail=""):
        results.append((name, bool(cond), detail)); print("%s %-44s %s" % ("PASS" if cond else "FAIL", name, detail), flush=True)

    def log_of(img): return (testlib.sd_read(img, "/OPEN705/INSTALL.TXT") or b"").decode("latin-1")

    def end_state(case):
        f = rd(os.path.join(out, case + "_flash.bin")); img = bytearray(rd(os.path.join(out, case + "_sd.img")))
        log = log_of(img)
        i1, i2 = log.find("RESULT: OK: step 1 of 2"), log.find("RESULT: OK: release %s installed" % ver)
        check(case + ": step 1 then step 2 in INSTALL.TXT", 0 <= i1 < i2, "step 1 at %d, step 2 at %d" % (i1, i2))
        check(case + ": step 1 verified package B", "package B: /recovery.dat:" in log and "verified" in log)
        check(case + ": sub-CPU installed by package B", "sub-CPU: open705 firmware running" in log)
        check(case + ": firmware-main = the product .fwm", f[0x100000:0x100000 + len(product)] == product, fwm_text(f))
        check(case + ": bootloader region = the release's", f[:0xF0000] == blr[:0xF0000])
        check(case + ": nothing written beyond firmware-main", f[0x100000 + ((len(product) + 0xFFFF) & ~0xFFFF):0xBF0000] ==
              flash_in[0x100000 + ((len(product) + 0xFFFF) & ~0xFFFF):0xBF0000] and f[0xC00000:] == flash_in[0xC00000:])
        check(case + ": recovery.dat retired as recovery.done", testlib.sd_read(img, "/recovery.done") == b and testlib.sd_read(img, "/recovery.dat") is None)
        rc, last = testlib.sd_fsck(img)
        check(case + ": card file system clean", rc == 0, last)
        j = json.load(open(os.path.join(out, case + ".json")))
        check(case + ": the product firmware ran", j.get("product_at_guest_s") is not None, "product in flash at guest %s s, run ended %s s" % (j.get("product_at_guest_s"), j.get("guest_seconds")))

    check("flash_in: ICOM wrote the step-1 installer", flash_in[0x100000:0x100000 + len(step1)] == step1 and flash_in[:0x100000] == blr)
    end_state("full")
    f = rd(os.path.join(out, "nofile_flash.bin")); img = bytearray(rd(os.path.join(out, "nofile_sd.img"))); log = log_of(img)
    check("nofile: the step-1 installer stopped", "RESULT: FAILED: package B (recovery.dat) not on the card" in log and "RESULT: OK" not in log)
    check("nofile: flash unchanged (step-1 installer stays)", f[0x100000:] == flash_in[0x100000:] and f[:0xF0000] == flash_in[:0xF0000])
    check("nofile: bootloader menu requested (CMD.TXT)", testlib.sd_read(img, "/OPEN705/CMD.TXT") is not None or testlib.sd_read(img, "/OPEN705/CMD.ERR") is not None)
    end_state("again")
    ok = all(r[1] for r in results)
    print("TOTAL twostep: %d/%d passed" % (sum(r[1] for r in results), len(results)))
    return 0 if ok else 1


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["prep"] and len(a) == 3: prep(a[1], a[2])
    elif a[:1] == ["addrec"] and len(a) == 5: add_recovery(*a[1:])
    elif a[:1] == ["run"] and len(a) == 5: run(*a[1:])
    elif a[:1] == ["verify"] and len(a) == 3: sys.exit(verify(a[1], a[2]))
    else: raise SystemExit(__doc__)
