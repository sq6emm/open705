#!/usr/bin/env python3
"""Emulation tests of RDS in WFM (20261218v33): group `fw`, suite `fw-rds`.

    scripts/dk.sh test python3 emu/fw/test_fw_rds.py [test ...]

The rig (emu/fw/rxrig, receiver running) plays the IF-DSP's side of the IQ stream as test_fw_time / test_fw_digi do: stream mode-2
words set by set (600 pairs = 50 ms of virtual time) straight into the IQ ring. The pairs are the RDS subcarrier at baseband
(emu/fw/rdsgen.py, its own encoder), the signal our FPGA OWN19T puts on DFR_RXIF in WFM and the IF-DSP streams unchanged (that
chain: fpga/sim test_chains / test_rds, dsp/tools/rdscheck.py). Cases:
  wfm       `freq 98500000 wfm`: dg_rds takes the ring (stream opened), PI / PTY / PS / RadioText / clock time decoded (`rds`), the
            home screen rows (bind rds:0 / rds:1 = MAIN.LAY's vfo.ind / msg rows) show them; a period decoder started (dg_start) takes
            the ring and RDS pauses, dg_stop gives it back; a new dial forgets the station
  not_wfm   USB: RDS off, no stream opened for it, the two rows are vfo.ind / msg as before (empty)
Every case: no board-policy violation, watchdog quiet."""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag")); sys.path.insert(0, os.path.join(EMU, "diag", "models"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb, rxrig
import rdsgen as G

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
IQ = 0x20600000
BUF = 0x209E0100                                   # scratch for ui_bind_text's output (next to the rig's call stub)


def bind_index(name):
    src = open(os.path.join(ROOT, "main", "firmware", "app", "lay.c")).read()
    tab = re.search(r"bind_name\[B_N\] = \{(.*?)\};", src, re.S).group(1)
    return re.findall(r'"([^"]*)"', tab).index(name)


def bind_text(s, name, arg):
    s.m.uc.mem_write(BUF, b"\0" * 128)
    s.m.call("ui_bind_text", bind_index(name), arg, BUF, 120)
    return s.m.mem(BUF, 120).split(b"\0")[0].decode("latin-1")


def console(s, line):
    import test_fw_console as tc
    if not getattr(s, "h", None): tc.connect(s)
    return tc.cmd(s, line)


class Stream:
    """pairs -> mode-2 words (HDR, INFO, Q, I, 0 x 4) -> the ring, one set per 50 ms of virtual time (as test_fw_time.LfStream)"""
    def __init__(self, s, pairs):
        self.s, self.p = s, pairs
        self.n = 0; self.seq = 0
        self.head = struct.unpack("<I", s.m.mem(IQ + 16, 4))[0]
        self.t0 = s.m.t()
    def words(self, n):
        b = bytearray(); k0 = n * 600
        for j in range(600):
            i_, q_ = self.p[(k0 + j) % len(self.p)]
            b += struct.pack("<IIii4I", 0xA5000000 | (self.seq & 0xFFFF) << 8, 0x5A120000, q_, i_, 0, 0, 0, 0)
            self.seq += 1
        return bytes(b)
    def push(self):
        m = self.s.m; uc = m.uc; h = self.head
        uc.mem_write(IQ + 128 + (h % 16) * 19200, self.words(self.n))
        uc.mem_write(IQ + 64 + (h % 16) * 4, struct.pack("<I", self.s.m.call("ms_now")))
        self.head = h + 1
        tail = struct.unpack("<I", m.mem(IQ + 20, 4))[0]
        if h + 1 - tail > 16:
            lost = struct.unpack("<I", m.mem(IQ + 24, 4))[0]
            uc.mem_write(IQ + 20, struct.pack("<I", h + 1 - 16)); uc.mem_write(IQ + 24, struct.pack("<I", lost + 1))
        uc.mem_write(IQ + 16, struct.pack("<I", self.head))
        self.n += 1
    def run(self, seconds):
        t_end = self.s.m.t() + seconds
        while self.s.m.t() < t_end and self.s.wdt_reset_at is None:
            t_next = self.t0 + (self.n + 1) * 0.05
            self.s.m.run(until=lambda: self.s.m.t() >= t_next or self.s.wdt_reset_at is not None, chunk=200000, max_seconds=100000)
            self.push()


def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)


def rds(s):
    return console(s, "rds")


@test
def t_wfm():
    s = rxrig.session(); bad = []; res = {}
    s.run_for(1.0)
    t = console(s, "freq 98500000 wfm")
    s.run_for(0.5)
    ok(s.u32("rad_mode") == 8 and s.u32("rad_hz") == 98500000, "freq 98500000 wfm: mode %d hz %d %r" % (s.u32("rad_mode"), s.u32("rad_hz"), t[-200:]), bad)
    r = rds(s); res["before"] = r.splitlines()[:1]
    ok("rds: on" in r and "dial 98500000" in r, "rds on in WFM: %r" % r[-300:], bad)
    st = Stream(s, G.pairs(seconds=6.0))
    w0 = time.time()
    st.run(5.5)
    res["wall_s"] = round(time.time() - w0, 1)
    r = rds(s); res["rds"] = r.splitlines()
    ok("PI 3201," in r and "PTY 10 Pop Music" in r and "PS 'OPEN705 '" in r and "(partial)" not in r, "PI / PTY / PS: %r" % r[-600:], bad)
    ok("RT '%s'" % G.STATION["rt"] in r, "RadioText: %r" % r[-600:], bad)
    ok("CT 2026-12-18 21:45 UTC, local 22:45" in r, "clock time: %r" % r[-600:], bad)
    m = re.search(r"blocks (\d+) good / (\d+) bad", r)
    ok(m and int(m.group(1)) >= 100 and int(m.group(2)) <= 2, "blocks: %r" % ((m.groups() if m else r[-300:]),), bad)
    h0, h1 = bind_text(s, "rds", 0), bind_text(s, "rds", 1)
    res["home"] = [h0, h1]
    ok(h0 == "OPEN705  Pop Music  PI 3201  22:45" and h1 == G.STATION["rt"], "home rows %r" % [h0, h1], bad)
    # a period decoder takes the ring: RDS pauses (stream not closed), and comes back after dg_stop
    opens = int(re.search(r"stream opens (\d+)", r).group(1))
    ok(s.m.call("dg_start", 1, 0) == 0, "dg_start ft8", bad)
    s.run_for(0.3)
    r = rds(s); res["paused"] = r.splitlines()[:1]
    ok("paused (another decoder has the IQ ring)" in r and bind_text(s, "rds", 0) == "", "paused: %r home %r" % (r[-300:], bind_text(s, "rds", 0)), bad)
    s.m.call("dg_stop"); s.run_for(0.3)
    r = rds(s)
    ok("rds: on" in r and int(re.search(r"stream opens (\d+)", r).group(1)) == opens + 1, "back after dg_stop: %r" % r[-300:], bad)
    # a new dial: the station is forgotten
    console(s, "freq 99000000 wfm"); s.run_for(0.3)
    r = rds(s); res["retuned"] = r.splitlines()[1:3]
    ok("PS ''" in r and "PI 0000 (none)" in r and bind_text(s, "rds", 0) == "RDS: no RDS", "retuned: %r home %r" % (r[-400:], bind_text(s, "rds", 0)), bad)
    lg = [l.strip()[-160:] for l in s.ram_log().splitlines() + tb.app_log(s) if "rds:" in l]
    res["log"] = lg[-4:]
    clean(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_not_wfm():
    s = rxrig.session(); bad = []
    s.run_for(1.0)
    console(s, "freq 7074000 usb"); s.run_for(0.5)
    r = rds(s)
    ok("off (not WFM" in r and "stream opens 0" in r, "USB: %r" % r[-300:], bad)
    ok(bind_text(s, "rds", 0) == bind_text(s, "vfo.ind", 0) and bind_text(s, "rds", 1) == bind_text(s, "msg", 0), "rows = vfo.ind / msg", bad)
    console(s, "freq 98500000 wfm"); s.run_for(0.3)
    ok("rds: on" in rds(s), "WFM: on", bad)
    console(s, "freq 98500000 fm"); s.run_for(0.3)
    r = rds(s)
    ok("off (not WFM" in r, "FM again: %r" % r[-300:], bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, rds=r.splitlines()[:1])


def main(names):
    names = names or list(TESTS)
    results = {}; t0 = time.time()
    for n in names:
        w0 = time.time()
        try: r = TESTS[n]()
        except Exception as e:
            import traceback; r = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc()[-1500:])
        r["wall_s"] = round(time.time() - w0, 1)
        results[n] = r
        print("%-10s %s  %s" % (n, "PASS" if r.get("passed") else "FAIL", json.dumps({k: v for k, v in r.items() if k != "passed"}, default=str)[:2000]), flush=True)
    npass = sum(1 for r in results.values() if r.get("passed"))
    print("TOTAL fw-rds: %d/%d passed (%.0f s)" % (npass, len(results), time.time() - t0))
    return 0 if npass == len(results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
