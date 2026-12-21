#!/usr/bin/env python3
"""Emulation tests of the JTTY receiver (WSJT-X 3.2 keyboard mode, main/digi/src/modes/digi_jtty.c + jttydec.c) in the product
firmware: suite `fw-jtty`.

    scripts/dk.sh test python3 emu/fw/test_fw_jtty.py [test ...]      (FW_FWM / FW_BUILD: another image)

Same rig as fw-digi / fw-dec3 (emu/fw/test_fw_digi.py: the IF-DSP's mode-2 IQ stream set by set into the ring at 192 MIPS, UTC
by TIME_SET, decodes from the `=DIGI` log lines).  Fixtures emu/fw/fixtures/dec3_jtty_*.s16.gz + jtty.json (emu/fw/jttygen.py):
`own` = the host tests' transmitter (4 messages of 1 .. 3 frames on channels 0 / 1 / 2, -6 .. -14 dB), `ref` = three WSJT-X
v3.2.0-rc1 sjtty captures in a row (-13 / -14 / -15 dB) whose texts WSJT-X's own decoder (rjtty) found, and so did the host build.
The stream plays a fixture in a loop (one fixture "period" = the whole stream); the firmware has no period of its own (a 472 ms
search step).  Each message of the first loop must come out once with the host text, frequency within 2 Hz, SNR within 1 dB and
hh:mm:ss = the UTC of its first sync; nothing else (the second loop's partial messages excepted).
Cases: jtty_iface (dg_start JTTY sub 0 taken, 1 refused, the JTTY dials, the console `digi jtty`), jtty_own, jtty_ref; every case:
no fault, the longest main-loop pass under 80 ms (engine captures dropped under load are caught up from the receiver's history; the
CPU per step is measured by instruction count: tools/ref/jttyref/icount.sh)."""
import json, os, re, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import digigen as G
import test_fw_digi as D

_meta = G.meta
def meta():
    m = dict(_meta())
    m.update(json.load(open(os.path.join(G.FIX, "jtty.json"))))
    return m
G.meta = meta

ok = D.ok
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
DG_JTTY = 21                        # (dg.h: after JS8)


@test
def t_jtty_iface():
    """dg_start(JTTY, 0) taken, sub 1 refused; dg_band_dial(JTTY): 40 m 7090000, 20 m 14090000, 160 m 1838000, 60 m 0, 6 m 0; console"""
    s = D.tb.session(); bad = []
    c = s.m.call
    r = c("dg_start", DG_JTTY, 0); ok(r == 0, "dg_start jtty 0: %d" % r, bad); c("dg_stop")
    ok(c("dg_start", DG_JTTY, 1) != 0, "sub 1 taken", bad)
    d = [c("dg_band_dial", DG_JTTY, row) for row in (4, 6, 1, 3, 11)]
    ok(d == [7090000, 14090000, 1838000, 0, 0], "dials %s" % d, bad)
    out = D.console(s, "digi jtty", "digi off")
    ok("digi: start jtty sub 0: 0" in out["digi jtty"], "console %s" % out, bad)
    D.tc.clean(s, bad); D.tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


def joined(seen):
    """=DIGI lines -> messages: a continuation line (aux 1) joins the line before it"""
    out = []
    for x in seen:
        if x["aux"] == 1 and out: out[-1] = dict(out[-1], text=out[-1]["text"] + " " + x["text"])
        else: out.append(dict(x))
    return out


def jtty(name):
    s0 = D.tb.session(); D.console(s0, "digi stat")           # (the USB console enumerated BEFORE the decoder is busy - 20261220v80: connected
    s, st, bad = D.setup(DG_JTTY, 0, (name,), 0, 3.0, s=s0)   #  before dg_start; after it the D+ pull-up had to fall into a 3M-instruction
    s.m.call("dg_servo", 0)                                    #  window between decoder steps, which moved with the code layout)
    L = D.Lines(s)
    w0 = time.time(); per = st.per / 1000.0
    st.run(3.0 + per + 10.0)                                   # (a message may come out seconds after its end when steps queue up)
    L.poll()
    wall = time.time() - w0
    host = G.meta()[name]["host"]
    first = (st.u0 + st.per - 1) // st.per * st.per             # the stream's first loop starts here (UTC ms)
    msgs = joined([x for x in L.seen if x["mode"] == "jtty"])
    res = []
    for h in host:
        tags = set(D.hhmmss(first + int(round(h["t"] * 1000)) + e) for e in (-30, 0, 30))   # (a start on a second boundary: +-30 ms)
        tag = D.hhmmss(first + int(round(h["t"] * 1000)))
        f = [x for x in msgs if x["text"] == h["text"] and x["t"] in tags]
        if not f:
            ok(False, "missing %s at %s (seen %s)" % (h["text"], tag, [(x["text"], x["t"]) for x in msgs]), bad); continue
        f = f[0]
        ok(abs(f["freq"] - h["freq"]) <= 2.0 and abs(f["snr"] - int(round(h["snr"]))) <= 1 and f["q"] == 100,
           "%s: freq %.1f / %.1f snr %d / %.1f q %d" % (h["text"], f["freq"], h["freq"], f["snr"], h["snr"], f["q"]), bad)
        res.append(dict(text=h["text"], t=tag, freq=f["freq"], snr=f["snr"]))
    texts = set(h["text"] for h in host)
    extra = [x["text"] for x in msgs if x["text"] not in texts and x["q"] == 100]
    ok(not extra, "extra %s" % extra, bad)
    ok(len(L.seen) <= 3 * len(host), "lines %d" % len(L.seen), bad)
    d = D.stats(s)
    ok(d.get("faults") == 0, "stats %s" % d, bad)          # (skipped engine captures are caught up from the receiver's history)
    ok(d.get("pass_max_us", 0) < 80000, "main-loop pass %s us (watchdog late tick 80 ms)" % d.get("pass_max_us"), bad)
    D.tb.common(s, bad)
    return dict(passed=not bad, bad=bad, messages=res, stats={k: v for k, v in d.items() if k != "raw"}, wall_s=round(wall), other=L.other[:4])

@test
def t_jtty_own():
    """the host tests' transmitter: 4 messages (2 / 3 / 1 / 1 frames, 1500 / 1300 / 1700 / 1500 Hz, -8 / -10 / -14 / -6 dB) == the host decodes"""
    return jtty("dec3_jtty_own")
@test
def t_jtty_ref():
    """three WSJT-X sjtty captures (-13 / -14 / -15 dB): firmware == host == WSJT-X rjtty"""
    r = jtty("dec3_jtty_ref")
    ref = G.meta()["dec3_jtty_ref"]["ref"]
    if sorted(m["text"] for m in r.get("messages", [])) != sorted(ref): r["passed"] = False; r.setdefault("bad", []).append("rjtty %s" % ref)
    return r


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
        print("%s fw-jtty/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-jtty: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
