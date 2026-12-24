#!/usr/bin/env python3
"""Emulation tests of the RADE V2 receive speed test (docs/RADE.md; main/firmware/fdv/rade.c, module RADE): suite `fw-rade`, 192 MIPS.

    scripts/dk.sh test python3 emu/fw/test_fw_rade.py [test ...]     (FW_FWM / FW_BUILD: another image)

  run      MENU action's rade_start: loads, both measuring passes and the real-time pass end, voice CRC right in all three, the main loop
           lives; RADE_PCM=<file>: the voice of pass A is written there. The CPU load is the emulator's (2 cycles per instruction, no
           memory model): the radio's own figure is what the test is for
  stop     a decoder started (dg_start) ends the test and gets the arena; the test starts again; `rade stop`
  menu     by touch with the receiver running: MENU > System > page 3 > "RADE speed test"; the real-time pass plays without a gap; RADE_PNG=<dir>:
           pictures of the rows before, during and after"""
import json, os, re, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import test_fw_mod as tm
from test_fw_mod import tb, tc, rig, ok, session, alive
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R1, UC_ARM_REG_R2
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f


def status(s): return tc.cmd(s, "rade")
def wait(s, pat, limit, step=0.5):
    end = s.m.t() + limit; st = ""
    while s.m.t() < end:
        s.run_for(step); st = status(s)
        if re.search(pat, st): return st
    return st


@test
def t_run():
    s = session(); bad = []; pcm = bytearray()
    out = os.environ.get("RADE_PCM")
    if out:
        def h(uc, a, n, ud):
            if uc.reg_read(UC_ARM_REG_R2) == 320 and len(pcm) < 2 * 160 * 960: pcm.extend(uc.mem_read(uc.reg_read(UC_ARM_REG_R1), 320))
        s.m.uc.hook_add(UC_HOOK_CODE, h, None, s.syms["crc32_upd"], s.syms["crc32_upd"])
    ok("started" in tc.cmd(s, "rade start"), "start", bad)
    st = wait(s, r"rade: (done|(?!loading|measuring|playing)\w)", 90.0)
    ok("rade: done" in st, "end: %r" % st[-600:], bad)
    ok(re.search(r"voice right", st), "voice: %r" % st[-400:], bad)
    if out: open(out, "wb").write(pcm)
    lines = [l[l.index("rade:"):] for l in s.ram_log().split("\n") if "rade:" in l]
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, status=st[-700:], log=lines, t=round(s.m.t(), 1))


@test
def t_stop():
    s = session(); bad = []
    tc.cmd(s, "rade start"); st = wait(s, "measuring", 20.0)
    ok("measuring" in st, "runs: %r" % st[-300:], bad)
    ok(s.m.call("dg_start", 1, 0) == 0, "dg_start FT8", bad)
    s.run_for(1.0); st = status(s)
    ok("a decoder was started" in st, "ended by the decoder: %r" % st[-300:], bad)
    d, _, _ = tm.mlist(s); ok(d["RADE"]["users"] == 0 and d["RADE"]["state"] == "idle", "module RADE let go: %s" % d["RADE"], bad)
    tc.cmd(s, "rade start"); st = wait(s, "measuring", 20.0); ok("measuring" in st, "again: %r" % st[-300:], bad)
    tc.cmd(s, "rade stop"); s.run_for(0.3); ok("rade: stopped" in status(s), "stop", bad)
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_menu():
    import uirig as U
    s = U.session(settle=6.0); bad = []; d = os.environ.get("RADE_PNG")
    def shot(n):
        if d: os.makedirs(d, exist_ok=True); U.write_png(os.path.join(d, n + ".png"), *U.grab(s))
    U.menu_key(s); U.tap(s, *U.MENU_TILE[8]); U.tap(s, 297, 248); U.tap(s, 297, 248); s.run_for(0.5); shot("1_before")
    U.tap(s, *U.list_row(0)); s.run_for(6.0); shot("2_running")
    ok(s.m.call("rade_running") == 1, "started by the tap", bad)
    end = s.m.t() + 90
    while s.m.t() < end and s.m.call("rade_running"): s.run_for(1.0)
    s.run_for(1.5); shot("3_done")
    log = [l[l.index("rade:"):] for l in s.ram_log().split("\n") if "rade:" in l]
    m = re.search(r"played (\d+) ms, gaps (\d+) ms", "\n".join(log))
    ok(m and int(m[1]) > 4000 and int(m[2]) == 0, "played without gaps: %s" % log[-4:], bad)
    ok(sum("(right)" in l for l in log) == 3, "voice CRC", bad)
    ok(s.wdt_reset_at is None, "watchdog", bad)
    return dict(passed=not bad, bad=bad, log=log)


if __name__ == "__main__":
    res = {}
    for n in sys.argv[1:] or list(TESTS):
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-rade/%-8s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:6000])); sys.stdout.flush()
    print("TOTAL fw-rade: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
