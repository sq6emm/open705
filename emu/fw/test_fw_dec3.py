#!/usr/bin/env python3
"""Emulation tests of the group-3 decoders (20261218: JS8 ...) in the product firmware: suite `fw-dec3`.

    scripts/dk.sh test python3 emu/fw/test_fw_dec3.py [test ...]      (FW_FWM / FW_BUILD: another image)

Same rig as fw-digi (emu/fw/test_fw_digi.py: the IF-DSP's mode-2 IQ stream set by set into the ring, UTC by TIME_SET, decodes from
the `=DIGI` log lines).  Fixtures emu/fw/fixtures/dec3*.{s16.gz,json} (emu/fw/dec3gen.py): captures made by main/digi/test/test_js8
(the JS8Call encoder's tones, checked against JS8Call itself), the host decodes of the same capture, and the frames JS8Call's own
decoder found in it (main/digi/tools/js8_xcheck.sh) - the firmware must decode exactly those, SNR within 1 dB, dt 0.15 s, 2 Hz.
Cases: js8_iface (dg_start JS8 submodes 0..3 taken, 4 refused, the JS8 dials, the console `digi js8 2`), js8_normal (2 periods),
js8_hard (Normal, frames at -17 / -16 / -15 dB), js8_fast (3 periods), js8_turbo (4 periods), js8_slow (1 period); every case:
nothing skipped / faulted, the longest main-loop pass under 80 ms.  (The spot reporter ignores JS8 lines by construction:
rtcore/spot.c mode_name() has no JS8.)"""
import json, os, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import digigen as G
import test_fw_digi as D

_meta = G.meta
def meta():
    m = dict(_meta())
    m.update(json.load(open(os.path.join(G.FIX, "dec3.json"))))
    return m
G.meta = meta

ok = D.ok
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
DG_JS8 = 20                       # (dg.h: after the stream decoders RTTY .. WEFAX)


@test
def t_js8_iface():
    """dg_start(JS8, 0..3) taken, sub 4 refused; dg_band_dial(JS8): 40 m 7078000, 20 m 14078000, 60 m 0, 2 m 144178000; console"""
    s = D.tb.session(); bad = []
    c = s.m.call
    for sub in range(4):
        r = c("dg_start", DG_JS8, sub); ok(r == 0, "dg_start js8 %d: %d" % (sub, r), bad); c("dg_stop")
    ok(c("dg_start", DG_JS8, 4) != 0, "sub 4 taken", bad)
    ok(c("dg_band_dial", DG_JS8, 4) == 7078000 and c("dg_band_dial", DG_JS8, 6) == 14078000 and c("dg_band_dial", DG_JS8, 3) == 0
       and c("dg_band_dial", DG_JS8, 13) == 144178000, "dials", bad)
    out = D.console(s, "digi js8 2", "digi off")
    ok("digi: start js8 sub 2: 0" in out["digi js8 2"], "console %s" % out, bad)
    D.tc.clean(s, bad); D.tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


def js8(name, sub, periods, aborted_ok=0):
    s, st, bad, L, wall = D.run_periods((name,), DG_JS8, sub, periods, servo=False)
    res = D.check_periods(s, st, L, (name,), bad, ddt=0.15)
    ok(res, "no period checked", bad)
    d = D.stats(s)
    ok(d.get("skipped") == 0 and d.get("faults") == 0 and d.get("aborted", 0) <= aborted_ok, "stats %s" % d, bad)
    ok(all(x["mode"] == "js8" for x in L.seen), "modes %s" % set(x["mode"] for x in L.seen), bad)
    ok(d.get("pass_max_us", 0) < 80000, "main-loop pass %s us (watchdog late tick 80 ms)" % d.get("pass_max_us"), bad)
    D.tb.common(s, bad)
    return dict(passed=not bad, bad=bad, periods=res, stats={k: v for k, v in d.items() if k != "raw"}, wall_s=round(wall), lines=L.seen[:6])

@test
def t_js8_normal(): """JS8 Normal: 2 periods, decodes == host == JS8Call's frames"""; return js8("dec3_js8_normal", 0, 2)
@test
def t_js8_hard(): """JS8 Normal at -17 / -16 / -15 dB: 1 period"""; return js8("dec3_js8_normal_17", 0, 1)
@test
def t_js8_fast(): """JS8 Fast: 3 periods"""; return js8("dec3_js8_fast", 1, 3)
@test
def t_js8_turbo(): """JS8 Turbo: 4 periods"""; return js8("dec3_js8_turbo", 2, 4)
@test
def t_js8_slow():
    """JS8 Slow: 1 period.  The decode runs in the 3 s between the 27 s capture and the next period; the engine stops it 0.3 s
    before (aborted 1 allowed): every frame must be decoded by then (the noise candidates after them may be cut)."""
    return js8("dec3_js8_slow", 3, 1, aborted_ok=1)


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
        print("%s fw-dec3/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-dec3: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
