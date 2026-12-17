#!/usr/bin/env python3
"""Emulation tests of the M3 platform of the product firmware (main/firmware/start.S FPU enable, main/firmware/rtcore/mmu.c MMU + D-cache after
confirm, the digi arena, us_now; docs/M3_PLAN.md WP1): group `fw`, suite `fw-platform`. Owner: M3-LEAD.

    scripts/dk.sh test python3 emu/fw/test_fw_platform.py [test ...]      (FW_FWM / FW_BUILD: another image)"""
import json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb
from unicorn.arm_const import UC_ARM_REG_FPEXC, UC_ARM_REG_FPSCR

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok


@test
def t_fpu_on():
    """start.S: FPEXC.EN set, FPSCR FZ + DN set before fw_entry; the main loop runs; no exception"""
    s = tb.session(); s.run_for(0.2); bad = []
    fpexc = s.m.uc.reg_read(UC_ARM_REG_FPEXC); fpscr = s.m.uc.reg_read(UC_ARM_REG_FPSCR)
    ok(fpexc & 0x40000000, "FPEXC %08x" % fpexc, bad)
    ok(fpscr & 0x03000000 == 0x03000000, "FPSCR %08x (FZ + DN)" % fpscr, bad)
    ok(s.u32("main_loop_running") == 1 and not getattr(s.m, "exc_log", None), "main loop / exceptions", bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, fpexc="%08x" % fpexc, fpscr="%08x" % fpscr)


@test
def t_mmu_after_confirm():
    """rtcore/mmu.c: MMU + D-cache off until confirm() returned, then on once (SCTLR M, C, I, Z); log line; the main loop, the rings
    and the home screen keep working; MMU=0 images (mmu_enable_us missing or mmu_on 0) are reported, not failed"""
    s = tb.session(); bad = []
    s.run_for(1.0)
    ok(s.u32("mmu_sctlr") == 0, "SCTLR recorded before confirm: %08x" % s.u32("mmu_sctlr"), bad)
    s.run_for(2.0)
    sc = s.u32("mmu_sctlr")
    ok(s.w.count() == 1, "confirm count %d" % s.w.count(), bad)
    ok(sc & 0x1805 == 0x1805, "SCTLR after confirm %08x (want M C Z I)" % sc, bad)
    ok("mmu: flat map on" in s.ram_log(), "no mmu log line", bad)
    tb.run_to_home(s); s.run_for(0.3)
    ok(s.u32("app_home_shown") == 1, "no home screen with the MMU on", bad)
    ok(s.u32("main_loop_running") == 1 and not getattr(s.m, "exc_log", None), "main loop / exceptions", bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, sctlr="%08x" % sc, enable_us=s.u32("mmu_enable_us"))


@test
def t_selftest():
    """`digi selftest` on the receiver rig with the MMU on: the NEON FFT peaks at its bin (OK line, a time in us)"""
    import rxrig, test_fw_console as tc
    s = rxrig.session(); bad = []
    tc.connect(s)
    out = tc.cmd(s, "digi selftest")
    ok("digi selftest: OK" in out, "selftest %r" % out[-300:], bad)
    if "mmu_sctlr" in s.syms: ok(s.u32("mmu_sctlr") & 5 == 5, "MMU not on", bad)      # (MMU=0 builds: no MMU)
    tc.clean(s, bad)
    return dict(passed=not bad, bad=bad, out=out.strip().splitlines()[-2:])


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-platform/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-platform: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
