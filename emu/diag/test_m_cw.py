#!/usr/bin/env python3
"""Emulation tests of module m_cw (main/diag/m_cw.c, main/diag/cw_keyer.c): KEY jack keyer in PRACTICE mode (side tone only).

    DK_PREFIX=o705-cw scripts/dk.sh t-cw python3 -u emu/diag/test_m_cw.py [test ...]
    CW_FWM=out/cw/open705_diag_cw.fwm CW_BUILD=build/cw_diag ...   (an image built elsewhere than build/diag)

Key lines: the board's ADC model (emu/diag/models/adc.py) - AN4 = SKYS (tip, dot), AN5 = DSHK (ring, dash); 1023 = open
(pull-up), 100 = contact closed (stock FUN_2008de40: < 373 closed, >= 920 open). Receiver + IF-DSP: the rig of
test_m_ifdsp.py (dsprig QEMU-like board, RxModel); its word bookkeeping lists every beep (word 44 tt on / 44000000 off)
with its time, which is the side tone here. Checked: element count and length at the keyer's speed, iambic A against B,
the side-tone pitch / level words, nothing that transmits (word 00 bits of the forbidden set, TXS, TRAS), settings file."""
import json, os, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig
from rig import Session, ROOT
if os.environ.get("CW_FWM"): rig.FWM = os.path.join(ROOT, os.environ["CW_FWM"])
if os.environ.get("CW_BUILD"): rig.BUILD = os.path.join(ROOT, os.environ["CW_BUILD"])
import test_m_ifdsp as tif

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

OPEN, CLOSED = 1023, 100

def lines(s, tip, ring):
    s.board.adc.an[4] = CLOSED if tip else OPEN
    s.board.adc.an[5] = CLOSED if ring else OPEN

def key_script(s, steps):
    """steps: [(seconds, tip, ring)] applied in order, each held for its seconds"""
    for sec, tip, ring in steps:
        lines(s, tip, ring); s.run_for(sec)

def new_rx(mode="cw", hz=7030000):
    s = tif.new(); s.cmd("ifdsp on %d %s" % (hz, mode)); return s

def beeps_since(s, n0):
    return [dict(b, len_ms=round(1000 * (b["t_off"] - b["t_on"]), 1) if b["t_off"] else None) for b in s.board.beeps[n0:]]


@test
def t_row():
    """`run cwkeyer` (the keyer core on the emulated CPU) passes; `list` shows it; it is not in `run all` (TF_NOAUTO)"""
    s = Session(flags=3); bad = []
    r = s.run_test("cwkeyer"); ok(r[0] == "PASS", "cwkeyer: %s" % (r,), bad)
    t = s.cmd("list"); ok("cwkeyer" in t and "m_cw" in t, "list: %s" % t[-300:], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, row=r)


@test
def t_no_receiver():
    """practice without the receiver: the keyer runs (marks counted, text decoded), no word to any DSP, said so"""
    s = Session(flags=3); bad = []
    t = s.cmd("cw on"); ok("practice ON" in t and "receiver off" in t, "on: %s" % t[-300:], bad)
    s.cmd("cw wpm 25")
    key_script(s, [(0.05, 0, 0), (0.48 - 0.024, 1, 0), (0.5, 0, 0)])          # dot held ~ 5 dot periods (2u = 96 ms) -> 5 dots = "5"
    t = s.cmd("cw status")
    ok("receiver OFF" in t and "TX disabled - practice" in t, "status: %s" % t[-700:], bad)
    ok("marks 5 (dots 5 dashes 0)" in t, "marks: %s" % t[-700:], bad)
    ok('sent text: "5' in t, "decoded: %s" % t[-300:], bad)
    t = s.cmd("cw off"); ok("practice off" in t, "off: %s" % t[-200:], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, status=t[-500:])


@test
def t_sidetone():
    """receiver on in CW: dot paddle held -> one beep per dot at the keyer's timing (20 wpm: 60 ms on, 120 ms period),
    pitch word 44 3C (600 Hz), level byte x 60 %, beep off after the last dot, level restored by `cw off`; no TX word"""
    s = new_rx(); bad = []; b = s.board
    t = s.cmd("cw on"); ok("practice ON" in t and "receiver off" not in t, "on: %s" % t[-300:], bad)
    w50 = [w for w in tif.wire(s) if w >> 24 == 0x50]
    ok(w50 and (w50[-1] >> 16 & 0xFF) == 0x80 * 60 // 100, "word 50 level after cw on: %s" % tif.hx(w50[-3:]), bad)
    s.run_for(0.05)
    n0 = len(b.beeps)
    key_script(s, [(0.002 + 9 * 0.120 + 0.03, 1, 0), (0.4, 0, 0)])          # ten dots
    bs = beeps_since(s, n0)
    ok(len(bs) == 10, "beeps %d, want 10: %s" % (len(bs), bs[:3]), bad)
    ok(all(x["tone"] == 60 for x in bs), "pitch bytes %s" % sorted(set(x["tone"] for x in bs)), bad)
    lens = [x["len_ms"] for x in bs]
    ok(lens and all(x is not None and 55 <= x <= 66 for x in lens), "beep lengths %s (want 60 ms)" % lens, bad)
    per = [round(1000 * (bs[i + 1]["t_on"] - bs[i]["t_on"]), 1) for i in range(len(bs) - 1)]
    ok(per and all(114 <= p <= 126 for p in per), "periods %s (want 120 ms)" % per, bad)
    t = s.cmd("cw status"); ok("lag max" in t, "status %s" % t[-500:], bad)
    m = tif.mark(s); s.cmd("cw off"); got = tif.wire(s, m)
    ok(any(w >> 24 == 0x50 and (w >> 16 & 0xFF) == 0x80 for w in got), "level not restored: %s" % tif.hx(got), bad)
    s.cmd("ifdsp off")
    ok(not b.ifdsp.tx_seen and not b.ifdsp.errors, "TX / word errors: %s %s" % (b.ifdsp.tx_seen, b.ifdsp.errors[:3]), bad)
    tif.end(s, bad)
    return dict(passed=not bad, bad=bad, lens=lens, periods=per, status=t[-400:])


@test
def t_iambic_ab():
    """squeeze both paddles, release one unit into the dash: iambic A = 2 elements (.-), iambic B = 3 (.-.), at 20 wpm"""
    s = new_rx(); bad = []; b = s.board; res = {}
    s.cmd("cw on")
    for mode, want in (("iambic-a", ".-"), ("iambic-b", ".-.")):
        s.cmd("cw mode " + mode); s.run_for(0.05)
        n0 = len(b.beeps)
        key_script(s, [(0.002 + 0.120 + 0.06, 1, 1), (0.6, 0, 0)])
        bs = beeps_since(s, n0)
        pat = "".join("-" if x["len_ms"] and x["len_ms"] > 120 else "." for x in bs)
        res[mode] = (pat, [x["len_ms"] for x in bs])
        ok(pat == want, "%s: %s %s, want %s" % (mode, pat, res[mode][1], want), bad)
    s.cmd("cw mode straight"); s.run_for(0.05); n0 = len(b.beeps)
    key_script(s, [(0.25, 1, 0), (0.1, 0, 0), (0.1, 0, 1), (0.1, 0, 0)])    # straight: tip keys, ring ignored
    bs = beeps_since(s, n0); res["straight"] = [x["len_ms"] for x in bs]
    ok(len(bs) == 1 and 240 <= bs[0]["len_ms"] <= 262, "straight: %s" % res["straight"], bad)
    s.cmd("cw off"); s.cmd("ifdsp off")
    ok(not b.ifdsp.tx_seen, "TX seen %s" % b.ifdsp.tx_seen, bad)
    tif.end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_settings():
    """ranges refused, values shown; cw save -> \\OPEN705\\CW.CFG; changed values; cw load restores them"""
    s = Session(flags=3); bad = []
    for line in ("cw wpm 4", "cw wpm 51", "cw weight 80", "cw ratio 2.7", "cw ratio 4.6", "cw pitch 905", "cw pitch 250", "cw level 101",
                 "cw debounce 11", "cw mode iambic", "cw mem dot maybe"):
        t = s.cmd(line); ok("usage" in t, "%r accepted: %s" % (line, t[-200:]), bad)
    t = s.cmd("cw mode bug"); ok("mode bug" in t, t[-300:], bad)
    s.cmd("cw wpm 32"); s.cmd("cw ratio 3.5"); s.cmd("cw pitch 700"); s.cmd("cw reverse on")
    t = s.cmd("cw save"); ok("CW.CFG" in t and "NOT" not in t, "save: %s" % t[-200:], bad)
    s.cmd("cw mode iambic-a"); s.cmd("cw wpm 12")
    t = s.cmd("cw load")
    ok("mode bug, 32 wpm" in t and "ratio 3.5" in t and "reverse on" in t and "700 Hz" in t, "load: %s" % t[-500:], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, shown=t[-400:])


@test
def t_blocked_line():
    """a line closed when practice starts (mono plug in the jack: ring = sleeve) is ignored until it opens"""
    s = Session(flags=3); bad = []
    lines(s, 0, 1)
    s.cmd("cw on"); s.cmd("cw wpm 20")
    s.run_for(0.4)
    t = s.cmd("cw status"); ok("marks 0" in t and "ignored until it opens" in t, "blocked: %s" % t[-600:], bad)
    lines(s, 0, 0); s.run_for(0.05); lines(s, 0, 1); s.run_for(0.15); lines(s, 0, 0); s.run_for(0.2)
    t = s.cmd("cw status"); ok("dashes 1" in t, "after the line opened: %s" % t[-600:], bad)
    s.cmd("cw off")
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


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
        print("%s m_cw/%-14s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL m_cw: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
