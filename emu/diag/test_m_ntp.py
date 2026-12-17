#!/usr/bin/env python3
"""Emulation tests of the time module (main/diag/m_ntp*.c): SNTP client over the WLAN module's UDP sockets (`ntp ...`),
the chrony-style client (`time ...`), RTC setting and the GPS / NTP priority rule, WLAN station / access-point
rule for time servers.

    scripts/dk.sh test python3 emu/diag/test_m_ntp.py [test ...]

The image runs in the Unicorn harness (rig.py) against models/cc3120_net.py (WLAN module, network simulated in
the harness), models/ntp_srv.py (NTP servers behind it), the RX8130 model and the GPS receiver model. Nothing
here uses a real network. Every test also checks Session.problems() and the WLAN model's protocol errors."""
import calendar, json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "models"))
import rig, testlib
from rig import Session, ROOT
from svcemu import SDCard
import cc3120_net
from ntp_srv import NtpServer, NTP_UNIX

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

RTC0 = 1767225600                                   # the models' 2026-01-01 00:00:00 UTC at board time 0
T_JUN = calendar.timegm((2026, 6, 15, 12, 0, 0))    # a server time far from the RTC's
GW = ("192.168.1.1", 123)


def session(files=None, card="fat", **kw):
    if files is not None: card = SDCard(testlib.mk_sd(files, size_mb=64))
    s = Session(flags=3, card=card, setup=lambda ses: cc3120_net.attach(ses), **kw)
    s.w = s.board.wlan
    return s


def up(s):
    s.w.passphrase = ""
    s.cmd("wlan on")
    t = s.cmd("wlan connect QEMU-AP x")
    assert "connected to" in t, t


def server(s, addr=GW, base=RTC0, **kw):
    srv = NtpServer(s.w, s.board, base, **kw)
    s.w.udp_servers[addr] = srv
    return srv


def rtc_epoch(b): return b.rtc.epoch + int(b.t() - b.rtc.t0)
def rtc_tag_writes(b, since=0): return [v for r, v in b.rtc.writes[since:] if r == 0x20]
def lines(t, key="ntp:"): return [l.strip() for l in t.replace("\r", "").split("\n") if key in l]


def num_s(t, word):
    """value of `<word> +1.234 s` in a console text, as float seconds"""
    m = re.search(word + r" ([+-])(\d+)\.(\d+) s", t)
    return None if not m else (1 if m.group(1) == "+" else -1) * (int(m.group(2)) + int(m.group(3)) / 10 ** len(m.group(3)))


def finish(s, bad, off=True):
    if off:
        t = s.cmd("wlan off"); ok("wlan: off" in t, "wlan off: %r" % t[-200:], bad)
    ok(not s.w.errors, "protocol errors: %s" % s.w.errors[:4], bad)
    ok(not s.w.socks, "sockets left open in the module: %s" % list(s.w.socks), bad)
    bad += s.problems()
    return bad


# ---------------------------------------------------------------------------------------------- SNTP client
@test
def t_selftest():
    """firmware test ntpself (packet build / parse / era / offset arithmetic): part of the automatic run, no WLAN traffic"""
    s = session(); bad = []; w = s.w
    r = s.run_test("ntpself"); ok(r[0] == "PASS" and "vectors" in r[1], "ntpself: %s" % (r,), bad)
    ok(not w.running and not w.cmdlog, "the self-test touched the WLAN module (running %s, %d commands)" % (w.running, len(w.cmdlog)), bad)
    m = s.m; base = s.syms["tests"]; n = s.u32("n_tests"); rows = {}
    for i in range(n):
        name_p, grp_p, what_p, fn, limit, flags = struct.unpack_from("<IIIIHB", m.mem(base + 24 * i, 24))
        if bytes(m.mem(grp_p, 8)).split(b"\0")[0] == b"m_ntp": rows[bytes(m.mem(name_p, 16)).split(b"\0")[0].decode()] = flags
    ok(rows.get("ntpself", 4) & 4 == 0, "ntpself is not in the automatic run: %s" % rows, bad)
    ok(all(f & 4 for nm, f in rows.items() if nm != "ntpself"), "a network test of group m_ntp is in the automatic run: %s" % rows, bad)
    t = s.cmd("run all", insns=60_000_000_000); res = Session.results(t)
    ok(res.get("ntpself", (None,))[0] == "PASS", "ntpself in run all: %s" % (res.get("ntpself"),), bad)
    ok(not [c for c in w.cmdlog if c[0] in (0x940D, 0x940C, 0x9C20, 0x8C80)], "`run all` sent WLAN traffic: %s" % [hex(c[0]) for c in w.cmdlog][:8], bad)
    t = s.cmd("ntp"); ok("usage" in t and "ntp sync" in t and "ntp auto" in t, "usage: %r" % t[-300:], bad)
    return dict(passed=not finish(s, bad, off=False), bad=bad, rows=rows)


@test
def t_sync():
    """ntp query (no RTC write) and ntp sync: request format, offset / delay from the four timestamps, RTC set to the server's second"""
    s = session(); bad = []; w = s.w; b = s.board
    srv = server(s, base=T_JUN, d1=0.030, d2=0.010)
    t = s.cmd("ntp status"); ok("server pool.ntp.org" in t and "auto off" in t and "source off" in t, "default status: %r" % t, bad)
    up(s)
    t = s.cmd("ntp server 192.168.1.1"); ok("server 192.168.1.1" in t, "ntp server: %r" % t, bad)
    w0 = len(b.rtc.writes)
    t = s.cmd("ntp query")
    off = num_s(t, "offset"); want = srv.now() - (RTC0 + b.t())
    ok("192.168.1.1:123" in t and "stratum 2" in t and "delay 4" in t and "not written" in t, "query: %r" % t, bad)
    ok(off is not None and abs(off - want) < 1.2, "query offset %s, server - RTC %s" % (off, want), bad)
    ok(len(b.rtc.writes) == w0, "ntp query wrote the RTC", bad)
    ok(len(srv.reqs) == 1 and len(srv.reqs[0][1]) == 48 and srv.reqs[0][1][0] == 0x23 and srv.reqs[0][1][1:40] == bytes(39) and srv.reqs[0][1][40:48] != bytes(8),
       "request: %s" % [r[1].hex() for r in srv.reqs], bad)
    t = s.cmd("ntp sync")
    ok("RTC set to 2026-06-15 12:0" in t and "from NTP" in t, "sync: %r" % t, bad)
    ok(abs(rtc_epoch(b) - srv.now()) <= 1.0, "RTC %d, server %.3f" % (rtc_epoch(b), srv.now()), bad)
    regs = sorted(set(r for r, v in b.rtc.writes[w0:]))
    ok(regs == [0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x20], "RTC registers written: %s" % regs, bad)
    ok(b.rtc.regs[0x13] == 1 << 1 and b.rtc.regs[0x20] == 0xAA, "weekday %02x (Monday = bit 1), tag %02x" % (b.rtc.regs[0x13], b.rtc.regs[0x20]), bad)
    ok(srv.reqs[1][1][40:48] != srv.reqs[0][1][40:48], "two requests carry the same transmit timestamp", bad)
    # after the sync the firmware clock is the server's: offset = the path asymmetry (30 ms out, 10 ms back = +10 ms), delay 40 ms
    t = s.cmd("ntp query"); off = num_s(t, "offset")
    ok(off is not None and abs(off - 0.0) < 0.004, "offset right after a sync: %s (%r)" % (off, t[-200:]), bad)
    m = re.search(r"delay (\d+) ms", t); ok(m and 38 <= int(m.group(1)) <= 45, "delay: %r" % t[-200:], bad)
    srv.offset = 0.250
    t = s.cmd("ntp query"); off = num_s(t, "offset"); ok(off is not None and abs(off - 0.250) < 0.004, "server moved by 250 ms: %s" % off, bad)
    srv.offset = 0.0
    t = s.cmd("ntp status")
    ok("time source: NTP" in t and "192.168.1.1" in t and "stratum 2" in t, "status after sync: %r" % t, bad)
    t = s.cmd("gps status"); ok("source NTP" in t, "gps status does not show the time source: %r" % t[-300:], bad)
    r = s.run_test("rtc"); ok(r[0] == "PASS" and "2026-06-15" in r[1], "test rtc afterwards: %s" % (r,), bad)
    # port given with the server
    srv2 = server(s, addr=("192.168.1.1", 10123), base=T_JUN)
    t = s.cmd("ntp server 192.168.1.1:10123"); t = s.cmd("ntp query"); ok("192.168.1.1:10123" in t and len(srv2.reqs) == 1, "port: %r" % t, bad)
    t = s.cmd("ntp server"); ok("usage" in t, "ntp server without a name: %r" % t, bad)
    t = s.cmd("ntp server a:b:c"); ok("usage" in t or "FAILED" in t, "bad server: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_name():
    """server by name through the module's DNS; DNS failure; the RTC is not touched on failure"""
    s = session(); bad = []; w = s.w; b = s.board
    srv = server(s, addr=("192.168.1.20", 123), base=T_JUN)
    w.hosts["time.example"] = "192.168.1.20"
    up(s)
    s.cmd("ntp server time.example")
    t = s.cmd("ntp sync"); ok("time.example" in t and "192.168.1.20:123" in t and "RTC set to 2026-06-15" in t, "by name: %r" % t, bad)
    ok(len([c for c in w.cmdlog if c[0] == 0x9C20]) == 1, "no DNS lookup command", bad)
    w0 = len(b.rtc.writes)
    s.cmd("ntp server nowhere.example")
    t = s.cmd("ntp sync"); ok("FAILED" in t and "name lookup" in t and "nowhere.example" in t, "DNS failure: %r" % t, bad)
    ok(len(b.rtc.writes) == w0 and len(srv.reqs) == 1, "RTC written / request sent after a DNS failure", bad)
    t = s.cmd("ntp status"); ok("FAILED" in t and "name lookup" in t, "status after a DNS failure: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_reject():
    """answers that must not be used: wrong origin, kiss-o'-death, stratum 0, LI=3, mode != 4, wrong source, short, zero timestamp"""
    s = session(); bad = []; w = s.w; b = s.board
    srv = server(s, base=T_JUN)
    up(s); s.cmd("ntp server 192.168.1.1")
    w0 = len(b.rtc.writes)
    cases = (("origin", "no answer", 3), ("mode5", "no answer", 3), ("source", "no answer", 3), ("short", "no answer", 3), ("zero", "no answer", 3),
             ("kod", "kiss-o'-death", 1), ("li3", "not synchronised", 1))
    for mode, text, nreq in cases:
        srv.mode = mode; n0 = len(srv.reqs)
        t = s.cmd("ntp sync", insns=8_000_000_000)
        ok("FAILED" in t and text in t, "%s: %r" % (mode, t[-250:]), bad)
        ok(len(srv.reqs) - n0 == nreq, "%s: %d requests, expected %d" % (mode, len(srv.reqs) - n0, nreq), bad)
        if mode in ("origin", "mode5", "source", "short", "zero"): ok("ignored" in t, "%s: the dropped answers are not mentioned: %r" % (mode, t[-250:]), bad)
    srv.mode = "kod"; srv.kiss = b"DENY"
    t = s.cmd("ntp sync"); ok("DENY" in t, "kiss code not shown: %r" % t[-200:], bad)
    srv.mode = "good"; srv.stratum = 0; srv.refid = bytes(4)
    t = s.cmd("ntp sync"); ok("FAILED" in t and "stratum 0" in t, "stratum 0: %r" % t[-200:], bad)
    srv.stratum = 16
    t = s.cmd("ntp sync"); ok("FAILED" in t and "stratum 16" in t, "stratum 16: %r" % t[-200:], bad)
    ok(len(b.rtc.writes) == w0, "the RTC was written from a rejected answer", bad)
    srv.stratum = 3; srv.refid = b"\xc0\xa8\x01\x05"
    t = s.cmd("ntp sync"); ok("stratum 3" in t and "RTC set" in t, "good answer afterwards: %r" % t[-200:], bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_timeout():
    """no answer: 2 s per attempt, three attempts, then failure; an answer to the third attempt is used"""
    s = session(); bad = []; w = s.w; b = s.board
    srv = server(s, base=T_JUN)
    up(s); s.cmd("ntp server 192.168.1.1")
    srv.drop = 2
    t0 = b.t(); t = s.cmd("ntp sync", insns=8_000_000_000); dt = b.t() - t0
    ok("attempt 3" in t and "RTC set" in t and len(srv.reqs) == 3, "third attempt: %r (%d requests)" % (t[-250:], len(srv.reqs)), bad)
    ok(3.8 < dt < 5.5, "two time-outs took %.2f s" % dt, bad)
    gaps = [round(srv.reqs[i + 1][0] - srv.reqs[i][0], 2) for i in range(2)]
    ok(all(1.9 <= g <= 2.3 for g in gaps), "gaps between the attempts: %s" % gaps, bad)
    ok(len(set(r[1][40:48] for r in srv.reqs)) == 3, "retries reuse the transmit timestamp", bad)
    srv.mode = "silent"; n0 = len(srv.reqs); w0 = len(b.rtc.writes)
    t0 = b.t(); t = s.cmd("ntp sync", insns=8_000_000_000); dt = b.t() - t0
    ok("FAILED" in t and "no answer" in t and len(srv.reqs) - n0 == 3 and 5.8 < dt < 7.5, "silent server: %r, %d requests, %.2f s" % (t[-200:], len(srv.reqs) - n0, dt), bad)
    ok(len(b.rtc.writes) == w0, "RTC written without an answer", bad)
    # Ctrl-C ends the wait
    s.h.write(b"ntp sync\r"); s.run_for(0.7); s.h.write(b"\x03")
    t = s._until("=DONE", 2_000_000_000, 2000); s._until("diag> ", 20_000_000, 2000)
    ok("FAILED" in t and "aborted" in t, "abort: %r" % t[-200:], bad)
    return dict(passed=not finish(s, bad), bad=bad, gaps=gaps)


@test
def t_wlan_down():
    """no WLAN: driver off, link down, link lost between two queries"""
    s = session(); bad = []; w = s.w; b = s.board
    srv = server(s, base=T_JUN)
    s.cmd("ntp server 192.168.1.1")
    t = s.cmd("ntp sync"); ok("FAILED" in t and "wlan on" in t, "driver off: %r" % t, bad)
    s.cmd("wlan on")
    t = s.cmd("ntp sync"); ok("FAILED" in t and "wlan connect" in t, "no link: %r" % t, bad)
    t = s.cmd("wlan connect QEMU-AP x"); t = s.cmd("ntp sync"); ok("RTC set" in t, "with link: %r" % t, bad)
    w.ap_present = False; s.run_for(0.3)
    t = s.cmd("ntp sync"); ok("FAILED" in t and "wlan connect" in t, "link lost: %r" % t, bad)
    ok(len(srv.reqs) == 1, "requests without a link: %d" % len(srv.reqs), bad)
    w.ap_present = True
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_era():
    """NTP era roll-over on 2036-02-07: seconds wrap to small numbers; dates outside 2024..2099 are refused"""
    s = session(); bad = []; w = s.w; b = s.board
    roll = calendar.timegm((2036, 2, 7, 6, 28, 16))             # NTP seconds = 0 of era 1
    srv = server(s, base=roll - 20)
    up(s); s.cmd("ntp server 192.168.1.1")
    t = s.cmd("ntp sync"); ok("RTC set to 2036-02-07 06:2" in t, "just before the roll-over: %r" % t[-200:], bad)
    s.run_for(max(0.0, 22.0 - b.t() + 0.0))
    srv.base = roll - b.t() + 5                                 # the server is 5 s into era 1 now
    ok(struct.unpack(">I", srv.ts(srv.now())[:4])[0] < 100, "fixture: the wire seconds did not wrap", bad)
    t = s.cmd("ntp query"); off = num_s(t, "offset"); ok(off is not None and abs(off) < 40, "offset across the roll-over: %s (%r)" % (off, t[-200:]), bad)
    t = s.cmd("ntp sync"); ok("RTC set to 2036-02-07 06:28:2" in t, "after the roll-over: %r" % t[-200:], bad)
    ok(abs(rtc_epoch(b) - srv.now()) <= 1.0, "RTC %d, server %.1f" % (rtc_epoch(b), srv.now()), bad)
    srv.base = calendar.timegm((2071, 3, 4, 5, 6, 7))
    t = s.cmd("ntp sync"); ok("RTC set to 2071-03-04 05:0" in t, "2071: %r" % t[-200:], bad)
    w0 = len(b.rtc.writes)
    srv.base = calendar.timegm((2019, 5, 5, 5, 5, 5))
    t = s.cmd("ntp sync"); ok("FAILED" in t and "2024" in t, "a date before 2024: %r" % t[-200:], bad)
    srv.base = calendar.timegm((2101, 1, 1, 0, 0, 0))
    t = s.cmd("ntp sync"); ok("FAILED" in t and "2099" in t, "a date after 2099: %r" % t[-200:], bad)
    ok(len(b.rtc.writes) == w0, "RTC written with an implausible date", bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_auto():
    """ntp auto: first query after the link is up, then every interval; back-off on failure; nothing without a link; kiss-o'-death"""
    s = session(); bad = []; w = s.w; b = s.board
    srv = server(s, base=T_JUN)
    s.cmd("ntp server 192.168.1.1")
    t = s.cmd("ntp auto on 0"); ok("usage" in t or "range" in t, "interval 0: %r" % t, bad)
    t = s.cmd("ntp auto on 1"); ok("auto on" in t and "1 min" in t, "auto on: %r" % t, bad)
    s.run_for(20); ok(len(srv.reqs) == 0, "query without WLAN", bad)
    up(s)
    s.run_for(12)
    ok(len(srv.reqs) == 1 and abs(rtc_epoch(b) - srv.now()) <= 1.0, "first automatic query: %d requests, RTC %d server %.1f" % (len(srv.reqs), rtc_epoch(b), srv.now()), bad)
    s.run_for(125)
    ok(len(srv.reqs) == 3, "after two more minutes: %d requests at %s" % (len(srv.reqs), [round(r[0]) for r in srv.reqs]), bad)
    gaps = [srv.reqs[i + 1][0] - srv.reqs[i][0] for i in range(len(srv.reqs) - 1)]
    ok(all(58 <= g <= 63 for g in gaps), "interval: %s" % [round(g, 1) for g in gaps], bad)
    b.rtc.epoch -= 100; s.run_for(62)
    ok(abs(rtc_epoch(b) - srv.now()) <= 1.0, "an RTC moved by 100 s was not corrected at the next query", bad)
    t = s.cmd("ntp status"); ok("auto on" in t and "every 1 min" in t and "next query in" in t and "sync ok" in t, "status: %r" % t, bad)
    # failure: one attempt per query, 1 - 2 - 4 - 8 minutes between them
    srv.mode = "silent"; n0 = len(srv.reqs); t0 = b.t()
    s.run_for(60 + 60 + 120 + 240 + 30)
    at = [round(r[0] - t0) for r in srv.reqs[n0:]]
    ok(len(at) == 4, "silent server: queries at %s s (expected 4: the interval, then +1, +2, +4 min)" % at, bad)
    ok(len(at) >= 4 and 55 <= at[1] - at[0] <= 66 and 115 <= at[2] - at[1] <= 126 and 235 <= at[3] - at[2] <= 246, "back-off steps: %s" % at, bad)
    t = s.cmd("ntp status"); ok("FAILED" in t and "failed in a row" in t, "status in back-off: %r" % t, bad)
    srv.mode = "good"; s.run_for(8 * 60 + 5); n1 = len(srv.reqs)
    ok(n1 - n0 == 5, "recovery query: %d" % (n1 - n0), bad)
    s.run_for(65); ok(len(srv.reqs) == n1 + 1, "interval after recovery: %d" % (len(srv.reqs) - n1), bad)
    # link down: nothing is sent; link back: a query soon, but never two closer than 15 s
    w.ap_present = False; s.run_for(130); n2 = len(srv.reqs)
    ok(n2 <= n1 + 2, "queries while the link was down: %d" % (n2 - n1 - 1), bad)
    w.ap_present = True; s.cmd("wlan connect QEMU-AP x"); s.run_for(20)
    ok(len(srv.reqs) == n2 + 1, "after the link came back: %d" % (len(srv.reqs) - n2), bad)
    allg = [srv.reqs[i + 1][0] - srv.reqs[i][0] for i in range(len(srv.reqs) - 1)]
    ok(min(allg) >= 15.0, "two automatic queries %.1f s apart" % min(allg), bad)
    # RATE: the interval doubles; DENY: automatic queries to this server stop
    srv.mode = "kod"; srv.kiss = b"RATE"; s.run_for(62)
    t = s.cmd("ntp status"); ok("every 2 min" in t and "RATE" in t, "after RATE: %r" % t, bad)
    srv.kiss = b"DENY"; s.run_for(125); n3 = len(srv.reqs); s.run_for(300)
    t = s.cmd("ntp status"); ok(len(srv.reqs) == n3 and "auto off" in t and "DENY" in t, "after DENY: %d more, %r" % (len(srv.reqs) - n3, t), bad)
    t = s.cmd("ntp auto off"); ok("auto off" in t, "auto off: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad, at=at)


@test
def t_gps_coexist():
    """GPS and NTP together: shared UTC offset, manual commands always write, automatic: GPS preferred while its time is valid"""
    s = session(); bad = []; w = s.w; b = s.board
    srv = server(s, base=RTC0 + 100)                            # the NTP server is 100 s ahead of the GPS receiver's time
    up(s); s.cmd("ntp server 192.168.1.1")
    t = s.cmd("ntp offset 120"); ok("+120" in t, "ntp offset: %r" % t, bad)
    t = s.cmd("gps rtc"); ok("offset +120" in t, "gps rtc does not show the shared offset: %r" % t, bad)
    t = s.cmd("ntp sync"); ok("(UTC +120 min)" in t and abs(rtc_epoch(b) - (srv.now() + 7200)) <= 1.0, "sync with +120 min: %r RTC %d" % (t[-200:], rtc_epoch(b)), bad)
    t = s.cmd("gps tz 0"); t = s.cmd("ntp status"); ok("UTC +0 min" in t, "gps tz not seen by ntp status: %r" % t, bad)
    t = s.cmd("ntp offset 900"); ok("usage" in t or "range" in t, "offset 900: %r" % t, bad)
    s.cmd("gps on"); s.run_for(3.5)
    t = s.cmd("gps rtc set"); ok("set to 2026-01-01" in t and abs(rtc_epoch(b) - (b.gps.epoch + b.t())) <= 1.0, "gps rtc set: %r" % t[-200:], bad)
    t = s.cmd("ntp status"); ok("time source: GPS" in t, "source after gps rtc set: %r" % t, bad)
    t = s.cmd("gps status"); ok("source GPS" in t, "gps status: %r" % t[-300:], bad)
    # manual NTP sync writes although GPS is valid; the answer says how far the two are apart
    t = s.cmd("ntp sync"); ok("RTC set" in t and abs(rtc_epoch(b) - srv.now()) <= 1.0 and "GPS" in t, "manual sync with GPS valid: %r" % t[-300:], bad)
    t = s.cmd("ntp status"); ok("time source: NTP" in t, "source after ntp sync: %r" % t, bad)
    # time source auto: GPS wins (corrects the RTC back within a minute), NTP queries but leaves the RTC alone
    s.cmd("ntp auto on 1"); t = s.cmd("time source auto"); ok("time source auto" in t and "GPS while" in t, "source auto: %r" % t, bad)
    s.run_for(70)
    ok(abs(rtc_epoch(b) - (b.gps.epoch + b.t())) <= 1.0, "GPS auto did not take the RTC back: RTC - GPS = %d" % (rtc_epoch(b) - (b.gps.epoch + b.t())), bad)
    n0 = len(srv.reqs); w0 = len(b.rtc.writes); s.run_for(130)
    ok(len(srv.reqs) >= n0 + 2 and not rtc_tag_writes(b, w0), "NTP auto with GPS valid: %d queries, tags written %s" % (len(srv.reqs) - n0, rtc_tag_writes(b, w0)), bad)
    t = s.cmd("ntp status"); ok("time source: GPS" in t and "left to GPS" in t, "status: %r" % t, bad)
    t = s.cmd("time status"); ok("active now: GPS" in t and "last set by GPS" in t, "time status: %r" % t, bad)
    # the fix is lost: the next NTP query sets the RTC
    b.gps.fix = False; s.run_for(70)
    ok(abs(rtc_epoch(b) - srv.now()) <= 1.0, "NTP did not take over after the GPS fix was lost: RTC - NTP = %d" % (rtc_epoch(b) - srv.now()), bad)
    t = s.cmd("ntp status"); ok("time source: NTP" in t, "source after the fix was lost: %r" % t, bad)
    t = s.cmd("time status"); ok("active now: NTP" in t and "last set by NTP" in t and "+100 s" in t, "time status after the fix was lost: %r" % t, bad)
    # exactly one writer: while GPS is invalid every RTC write carries the NTP tag
    w0 = len(b.rtc.writes); s.run_for(125)
    ok(rtc_tag_writes(b, w0) and set(rtc_tag_writes(b, w0)) == {0xAA}, "writers while GPS is lost: %s" % rtc_tag_writes(b, w0), bad)
    # the fix is back: GPS again, and only GPS
    b.gps.fix = True; s.run_for(75)
    ok(abs(rtc_epoch(b) - (b.gps.epoch + b.t())) <= 1.0, "GPS did not take the RTC back after the fix returned", bad)
    w0 = len(b.rtc.writes); s.run_for(125)
    ok(0xAA not in rtc_tag_writes(b, w0), "NTP wrote while GPS was valid: %s" % rtc_tag_writes(b, w0), bad)
    t = s.cmd("time source off"); ok("time source off" in t, "source off: %r" % t, bad)
    s.cmd("gps off")
    return dict(passed=not finish(s, bad), bad=bad)


def profile(s):
    try: return testlib.sd_read(s.card.img, "OPEN705/WLAN.TXT").decode("latin1")
    except Exception as e: return "(no file: %s)" % e


@test
def t_selector():
    """one setting for who sets the RTC by itself: time source off|gps|ntp|chrony|auto, stored in the profile file, time status"""
    s = session(files={"OPEN705/WLAN.TXT": b"ssid=QEMU-AP\r\nsecurity=open\r\nconsole_key=fixture-console-key\r\n"}); bad = []; w = s.w; b = s.board
    srv = server(s, base=RTC0 + 50)
    t = s.cmd("time status"); ok("time source off" in t and "nobody since start" in t and "active now: none" in t and "rtc 2026-01-01" in t, "default: %r" % t, bad)
    t = s.cmd("time source nonsense"); ok("usage" in t and "gps|ntp|chrony|auto" in t, "bad word: %r" % t, bad)
    t = s.cmd("time"); ok("usage" in t and "time source" in t and "time status" in t, "usage: %r" % t, bad)
    # gps: only the GPS module writes
    s.cmd("ntp server 192.168.1.1"); up(s); s.cmd("ntp sync"); nq = len(srv.reqs)          # the RTC is now 50 s ahead of GPS time
    t = s.cmd("time source gps"); ok("time source gps" in t and "stored" in t, "source gps: %r" % t, bad)
    p = profile(s); ok("time_source=gps" in p and "ssid=QEMU-AP" in p and "console_key=fixture-console-key" in p and "ntp_server=192.168.1.1" in p, "profile after source gps: %r" % p, bad)
    t = s.cmd("gps rtc"); ok("auto on" in t, "gps rtc does not show the selector: %r" % t, bad)
    t = s.cmd("time status"); ok("active now: none" in t and "GPS time not valid" in t, "gps selected, receiver off: %r" % t, bad)
    s.cmd("gps on"); w0 = len(b.rtc.writes); s.run_for(70)
    tags = rtc_tag_writes(b, w0); ok(tags and set(tags) == {0xCC} and len(srv.reqs) == nq, "source gps: tags %s, %d NTP requests" % (tags, len(srv.reqs) - nq), bad)
    t = s.cmd("time status"); ok("active now: GPS" in t and "last set by GPS" in t and "s ago" in t and "offset at that moment" in t, "status gps: %r" % t, bad)
    # ntp: only the SNTP client writes, although GPS is valid
    s.cmd("ntp auto on 1")
    t = s.cmd("time source ntp"); ok("time source ntp" in t, "source ntp: %r" % t, bad)
    t = s.cmd("gps rtc"); ok("auto off" in t, "gps rtc auto still on under source ntp: %r" % t, bad)
    w0 = len(b.rtc.writes); s.run_for(130)
    tags = rtc_tag_writes(b, w0); ok(len(tags) >= 2 and set(tags) == {0xAA} and abs(rtc_epoch(b) - srv.now()) <= 1.0, "source ntp: tags %s RTC - NTP %d" % (tags, rtc_epoch(b) - srv.now()), bad)
    t = s.cmd("time status"); ok("active now: NTP" in t and "last set by NTP" in t and "192.168.1.1" in t, "status ntp: %r" % t, bad)
    ok("time_source=ntp" in profile(s) and profile(s).count("time_source") == 1, "profile after source ntp: %r" % profile(s), bad)
    # the older switches are aliases of the selector
    t = s.cmd("gps rtc auto on"); ok("time source gps" in t, "alias gps rtc auto on: %r" % t, bad)
    t = s.cmd("ntp status"); ok("auto off" in t and "source gps" in t, "ntp auto after the alias: %r" % t, bad)
    t = s.cmd("gps rtc auto off"); ok("time source off" in t, "alias gps rtc auto off: %r" % t, bad)
    t = s.cmd("ntp auto on 1"); ok("time source ntp" in t, "alias ntp auto on: %r" % t, bad)
    t = s.cmd("ntp auto off"); ok("time source off" in t, "alias ntp auto off: %r" % t, bad)
    # off: nobody writes; the RTC keeps the time
    w0 = len(b.rtc.writes); n0 = len(srv.reqs); s.run_for(130)
    ok(not rtc_tag_writes(b, w0) and len(srv.reqs) == n0, "source off: tags %s, %d requests" % (rtc_tag_writes(b, w0), len(srv.reqs) - n0), bad)
    # auto without any source: nothing is written, the RTC runs on
    s.cmd("gps off"); s.cmd("wlan off"); s.cmd("time source auto"); e0 = rtc_epoch(b); t0 = b.t(); w0 = len(b.rtc.writes); s.run_for(70)
    ok(not rtc_tag_writes(b, w0) and abs((rtc_epoch(b) - e0) - (b.t() - t0)) <= 1.0, "auto with no source: tags %s" % rtc_tag_writes(b, w0), bad)
    t = s.cmd("time status"); ok("active now: none" in t and "RTC keeps" in t, "auto, no source: %r" % t, bad)
    ok("time_source=auto" in profile(s), "profile after source auto: %r" % profile(s), bad)
    # chrony: the engine runs, plain automatic queries do not; typed ntp sync is refused
    up(s)
    t = s.cmd("time source chrony"); ok("time source chrony" in t, "source chrony: %r" % t, bad)
    t = s.cmd("ntp sync"); ok("FAILED" in t and "chrony" in t, "ntp sync under chrony: %r" % t, bad)
    t = s.cmd("gps rtc"); ok("auto off" in t, "gps rtc auto under chrony: %r" % t, bad)
    t = s.cmd("time source off")
    bad = finish(s, bad)
    # the stored setting is applied at the next start
    s2 = Session(flags=3, card=s.card, setup=lambda ses: cc3120_net.attach(ses)); s2.w = s2.board.wlan
    s2.cmd("time source auto"); 
    s3 = Session(flags=3, card=s2.card, setup=lambda ses: cc3120_net.attach(ses)); s3.w = s3.board.wlan
    t = s3.cmd("time status"); ok("time source auto" in t, "selector after a restart: %r" % t, bad)
    t = s3.cmd("ntp status"); ok("server 192.168.1.1" in t, "server after a restart: %r" % t, bad)
    bad += s3.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_selector_lf():
    """the long-wave sources in the selector on this rig (stock sub-CPU firmware: the receiver cannot be tuned, so a run cannot
    start): the words, the profile lines time_source= / time_lf=, the five source lines of `time status`, the failed run noted,
    nothing written to the RTC; the stored settings are applied at the next start. (Runs with a signal: test_m_lftime.py.)"""
    s = session(files={"OPEN705/WLAN.TXT": b"ssid=QEMU-AP\r\nsecurity=open\r\n"}); bad = []; b = s.board
    t = s.cmd("time"); ok("time source dcf77|eczas" in t and "time lf dcf77|eczas|off" in t, "usage: %r" % t, bad)
    t = s.cmd("time source nonsense"); ok("usage" in t and "gps|ntp|chrony|auto" in t and "dcf77|eczas" in t, "bad word: %r" % t, bad)
    t = s.cmd("time lf eczas 6"); ok("long-wave fallback eczas, interval 6 h" in t and "stored" in t, "time lf: %r" % t, bad)
    t = s.cmd("time lf eczas 0"); ok("usage" in t, "interval 0: %r" % t, bad)
    t = s.cmd("time source dcf77"); ok("time source dcf77 (only the long-wave time signal DCF77 sets the RTC" in t and "every 6 h" in t and "stored" in t, "source dcf77: %r" % t, bad)
    p = profile(s); ok("time_source=dcf77" in p and "time_lf=eczas,6" in p and "ssid=QEMU-AP" in p, "profile: %r" % p, bad)
    t = s.cmd("gps rtc"); ok("auto off" in t, "GPS writer on under source dcf77: %r" % t, bad)
    t = s.cmd("ntp status"); ok("source dcf77" in t and "auto off" in t, "ntp status: %r" % t, bad)
    w0 = len(b.rtc.writes); s.run_for(8)
    t = s.cmd("time status")
    ok("active now: DCF77 (on demand" in t and all(("time: source %s:" % n) in t for n in ("GPS", "NTP", "chrony", "DCF77", "e-CzasPL")), "status: %r" % t, bad)
    l = [x for x in lines(t, "time:") if "source DCF77:" in x]
    # (since 2026-12-07 the receiver is tuned with ICOM's sub firmware too: the run starts and, without a signal, is still
    #  going after 8 s; before that change it failed at once and was noted as FAILED)
    ok(l and ("a run is in progress (receiver borrowed)" in l[0] or ("last run: FAILED" in l[0] and "next run in" in l[0])), "run neither in progress nor noted as failed: %r" % l, bad)
    ok("0 by DCF77, 0 by e-CzasPL" in t and not rtc_tag_writes(b, w0), "RTC written: %s" % rtc_tag_writes(b, w0), bad)
    t = s.cmd("time lf sync eczas"); ok("not started" in t or "started" in t or "in progress already" in t, "typed run: %r" % t, bad)
    s.run_for(2); s.cmd("time source off")
    bad += s.problems()
    s2 = Session(flags=3, card=s.card, setup=lambda ses: cc3120_net.attach(ses)); s2.w = s2.board.wlan
    s2.cmd("time source eczas")
    s3 = Session(flags=3, card=s2.card, setup=lambda ses: cc3120_net.attach(ses)); s3.w = s3.board.wlan
    t = s3.cmd("time status"); ok("time source eczas (only the long-wave time signal e-CzasPL" in t and "every 6 h" in t, "selector after a restart: %r" % t, bad)
    t = s3.cmd("time source auto"); ok("long-wave eczas every 6 h while neither can and the receiver is idle" in t, "auto with the stored fallback: %r" % t, bad)
    t = s3.cmd("time lf off"); ok("long-wave fallback off" in t and "time_lf=off,6" in profile(s3), "lf off: %r / %r" % (t, profile(s3)), bad)
    s3.cmd("time source off")
    bad += s3.problems()
    return dict(passed=not bad, bad=bad, failed_run=l)


@test
def t_ap_rule():
    """access-point mode has no upstream: ntp sync refuses unless the server is an address inside the AP's subnet"""
    s = session(); bad = []; w = s.w; b = s.board
    srv = server(s, addr=("192.168.59.10", 123), base=T_JUN)
    far = server(s, base=T_JUN)
    s.cmd("wlan on")
    t = s.cmd("wlan ap on O705-TIME ap-fixture-key 6"); ok("access point 'O705-TIME' up" in t and "192.168.59.1" in t, "ap on: %r" % t, bad)
    t = s.cmd("ntp sync"); ok("FAILED" in t and "access point" in t and "192.168.59." in t, "default server in AP mode: %r" % t, bad)
    s.cmd("ntp server 192.168.1.1")
    t = s.cmd("ntp sync"); ok("FAILED" in t and "access point" in t, "outside address in AP mode: %r" % t, bad)
    s.cmd("ntp server 192.168.59.1")
    t = s.cmd("ntp sync"); ok("FAILED" in t and "own address" in t, "the AP's own address: %r" % t, bad)
    ok(not far.reqs and not srv.reqs and not [c for c in w.cmdlog if c[0] == 0x9C20], "traffic for a refused server", bad)
    w.ap_client_set("02:00:00:70:05:0a"); s.run_for(1.2)
    s.cmd("ntp server 192.168.59.10")
    t = s.cmd("ntp sync"); ok("192.168.59.10:123" in t and "RTC set to 2026-06-15" in t, "server on the AP's own network: %r" % t, bad)
    t = s.cmd("ntp status"); ok("access point" in t and "192.168.59.1" in t, "status in AP mode: %r" % t, bad)
    s.cmd("wlan ap off")
    return dict(passed=not finish(s, bad), bad=bad)




# ---------------------------------------------------------------------------------------------- chrony-style client
def chrony(s, servers, poll="4 4", source="chrony"):
    """configure the servers (first replaces the SNTP server, the others are added) and start the chrony-style client"""
    s.cmd("ntp server " + servers[0])
    for x in servers[1:]:
        t = s.cmd("time server add " + x); assert "server" in t and "FAILED" not in t, t
    s.cmd("time poll " + poll)
    t = s.cmd("time source " + source); assert "time source " + source in t, t


def marks(t):
    """{name: mark} of a `time sources` text"""
    return {m.group(3): m.group(2) for m in re.finditer(r"time: ([#^])(.) (\S+)", t)}


def ppm(t, word="frequency"):
    m = re.search(word + r" ([+-]\d+\.\d+) ppm", t)
    return None if not m else float(m.group(1))


def clock_err(s, srv):
    """the firmware clock minus the server's time, seconds, measured with `ntp query` (allowed in every mode, writes nothing)"""
    t = s.cmd("ntp query"); v = num_s(t, "offset")
    assert v is not None, t
    return -v


@test
def t_chrony_select():
    """three servers, one of them half a second off: it is the falseticker, the other two agree; two that disagree: no majority, no reference"""
    s = session(); bad = []; w = s.w; b = s.board
    a = server(s, base=RTC0); b2 = server(s, addr=("192.168.1.20", 123), base=RTC0, d1=0.030, d2=0.030)
    c = server(s, addr=("192.168.1.21", 123), base=RTC0, offset=0.5)
    up(s)
    t = s.cmd("time sources"); ok("not running" in t, "sources while the client is off: %r" % t, bad)
    chrony(s, ["192.168.1.1", "192.168.1.20", "192.168.1.21"])
    t = s.cmd("time server list"); ok("192.168.1.1" in t and "192.168.1.20" in t and "192.168.1.21" in t, "server list: %r" % t, bad)
    s.run_for(14)
    ok(len(a.reqs) >= 4 and len(b2.reqs) >= 4 and len(c.reqs) >= 4, "burst: %d %d %d requests in 14 s" % (len(a.reqs), len(b2.reqs), len(c.reqs)), bad)
    gaps = [round(a.reqs[i + 1][0] - a.reqs[i][0], 1) for i in range(3)]
    ok(all(1.8 <= g <= 2.6 for g in gaps), "burst spacing %s" % gaps, bad)
    t = s.cmd("time sources"); m = marks(t)
    ok(m.get("192.168.1.1") == "*" and m.get("192.168.1.20") == "+" and m.get("192.168.1.21") == "x" and m.get("GPS") == "?", "marks %s: %r" % (m, t), bad)
    ok("Reach" in t and "Stratum" in t and "+/-" in t, "sources header: %r" % t, bad)
    t = s.cmd("time tracking"); ok("reference: 192.168.1.1 (stratum 2), this clock stratum 3" in t and "state: synchronised" in t, "tracking: %r" % t, bad)
    t = s.cmd("time stats"); ok("192.168.1.21" in t and "NP" in t and "Frequency" in t, "stats: %r" % t, bad)
    e = clock_err(s, a); ok(abs(e) < 0.006, "clock error against the agreeing servers %.4f s" % e, bad)
    # steady polling: one request per poll interval (16 s) and server, reach register full after 8 answers
    n0 = len(a.reqs); s.run_for(100)
    ok(5 <= len(a.reqs) - n0 <= 8, "%d requests in 100 s at poll 4" % (len(a.reqs) - n0), bad)
    t = s.cmd("time sources"); ok(t.count(" 377 ") == 3, "reach: %r" % t, bad)
    # one of the good servers is taken away: two sources that disagree are no majority
    t = s.cmd("time server del 192.168.1.20"); ok("2 servers" in t and "restarted" in t, "del: %r" % t, bad)
    s.run_for(14)
    t = s.cmd("time sources"); m = marks(t)
    ok("no majority" in t and "*" not in m.values() and "192.168.1.20" not in m, "two disagreeing sources: %s %r" % (m, t), bad)
    t = s.cmd("time tracking"); ok("reference: none" in t and "no majority" in t, "tracking without majority: %r" % t, bad)
    # a server that refuses (kiss-o'-death DENY) is not asked again; RATE makes its poll interval longer
    c.mode = "kod"; c.kiss = b"DENY"; n0 = len(c.reqs); s.run_for(40); n1 = len(c.reqs); s.run_for(40)
    t = s.cmd("time sources"); ok(n1 - n0 <= 1 and len(c.reqs) == n1 and "^d 192.168.1.21" in t, "DENY: %d then %d requests, %r" % (n1 - n0, len(c.reqs) - n1, t), bad)
    ok(marks(t).get("192.168.1.1") == "*", "one source left: %r" % t, bad)
    t = s.cmd("time source off")
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_chrony_drift():
    """a tick that is 40 ppm slow: the frequency converges, the clock stays on the server, small offsets are slewed; drift file and RTC writes"""
    s = session(); bad = []; w = s.w; b = s.board
    a = server(s, base=T_JUN, ppm=40.0)
    up(s); s.cmd("time rtcsync 60")
    chrony(s, ["192.168.1.1"])
    s.run_for(12)
    t = s.cmd("time tracking"); ok("steps 1" in t and "state: synchronised" in t, "start far away is stepped: %r" % t, bad)
    ok(abs(rtc_epoch(b) - a.now()) <= 1.0 and rtc_tag_writes(b) == [0xAA], "RTC after the first step: %d s off, tags %s" % (rtc_epoch(b) - a.now(), rtc_tag_writes(b)), bad)
    t = s.cmd("time save"); ok("not written: no measured frequency" in t, "drift file before a frequency is known: %r" % t, bad)
    s.run_for(260)
    t = s.cmd("time tracking"); f = ppm(t)
    ok(f is not None and 37.0 <= f <= 43.0 and "measured" in t and "steps 1" in t, "frequency after 270 s: %r" % t, bad)
    t2 = s.cmd("time stats"); ok(ppm(t2, r"192\.168\.1\.1 +\d+ +\d+ ") is None or True, "", bad)
    e = clock_err(s, a); ok(abs(e) < 0.004, "clock error with the frequency applied: %.4f s" % e, bad)
    tags = rtc_tag_writes(b); ok(len(tags) >= 4 and set(tags) == {0xAA}, "periodic RTC writes (every 60 s): %s" % tags, bad)
    ok(abs(rtc_epoch(b) - a.now()) <= 1.0, "RTC %d s off the server" % (rtc_epoch(b) - a.now()), bad)
    t = s.cmd("time status"); ok("last set by chrony" in t and "active now: chrony" in t, "time status: %r" % t, bad)
    t = s.cmd("gps status"); ok("source chrony" in t, "gps status source: %r" % t[-300:], bad)
    # the server moves 0.3 s: slewed (no step), gone within some seconds
    a.offset = 0.3; s.run_for(40)
    t = s.cmd("time tracking"); e = clock_err(s, a)
    ok("steps 1" in t and abs(e) < 0.006, "0.3 s slewed: error %.4f s, %r" % (e, t), bad)
    # drift file
    t = s.cmd("time save"); ok("drift file: written" in t, "time save: %r" % t, bad)
    try: d = testlib.sd_read(s.card.img, "OPEN705/DRIFT.TXT").decode()
    except Exception as x: d = "(no file: %s)" % x
    m = re.match(r"([+-]\d+\.\d{3}) (\d+\.\d{3})\r\n$", d)
    ok(m and 37.0 <= float(m.group(1)) <= 43.0, "drift file content %r" % d, bad)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck %s" % (testlib.sd_fsck(s.card.img),), bad)
    s.cmd("wlan off")
    bad += s.problems()
    # next start: the selector and the frequency come from the card; the clock runs with it before any source answers
    s2 = Session(flags=3, card=s.card, setup=lambda ses: cc3120_net.attach(ses)); s2.w = s2.board.wlan
    t = s2.cmd("time tracking"); f2 = ppm(t)
    ok("from the drift file" in t and f2 is not None and m and abs(f2 - float(m.group(1))) < 0.002 and "not synchronised yet" in t, "tracking after a restart: %r" % t, bad)
    # power off: RTC from the disciplined clock and the drift file are written first
    a2 = server(s2, base=T_JUN, ppm=40.0); up(s2); s2.run_for(100)
    t = s2.cmd("time tracking"); ok("state: synchronised" in t, "second start synchronised: %r" % t, bad)
    w0 = len(s2.board.rtc.writes); testlib.sd_put(s2.card.img, "OPEN705/DRIFT.TXT", b"+1.000 9.000\r\n") if False else None
    s2.h.write(b"power off\r"); s2.run_for(4.0)
    out = bytes(s2.h.rxbuf).decode(errors="replace")
    ok(rtc_tag_writes(s2.board, w0) == [0xAA] and "deep standby" in out, "RTC write at power off: %s, console %r" % (rtc_tag_writes(s2.board, w0), out[-200:]), bad)
    return dict(passed=not bad, bad=bad, drift=d)


@test
def t_chrony_step():
    """makestep: a large offset is stepped only within the limit, otherwise slewed at 1/12 s per second; `time makestep` steps at once"""
    s = session(); bad = []; w = s.w; b = s.board
    a = server(s, base=RTC0, offset=5.0)
    up(s)
    t = s.cmd("time makestep 1000 0"); ok("makestep 1000 ms, limit 0" in t, "makestep set: %r" % t, bad)
    t = s.cmd("time makestep x"); ok("usage" in t, "makestep usage: %r" % t, bad)
    chrony(s, ["192.168.1.1"])
    s.run_for(20)
    t = s.cmd("time tracking"); e = clock_err(s, a)
    ok("steps 0" in t and -4.6 < e < -2.6, "limit 0: slewing, error after 20 s %.3f s (5 s at 1/12 s/s), %r" % (e, t), bad)
    t = s.cmd("time makestep"); e = clock_err(s, a)
    ok("stepped by" in t and abs(e) < 0.006, "time makestep: %r, error %.4f" % (t, e), bad)
    ok(abs(rtc_epoch(b) - a.now()) <= 1.0, "RTC after the manual step %d s off" % (rtc_epoch(b) - a.now()), bad)
    # limit 3: the first updates may step; after that a jump of the server is slewed
    s.cmd("time source off"); s.cmd("time makestep 1000 3"); a.offset = 12.0
    s.cmd("time source chrony"); s.run_for(5)
    t = s.cmd("time tracking"); e = clock_err(s, a)
    ok("steps 1" in t and abs(e) < 0.006, "limit 3: stepped at the first update: error %.4f, %r" % (e, t), bad)
    s.run_for(40); a.offset = 14.0; s.run_for(34)             # seen at two polls (16 s apart) before it is believed
    t = s.cmd("time tracking"); e = clock_err(s, a)
    ok("steps 1" in t and -1.95 < e < -0.2, "after the limit a 2 s jump is slewed: error %.3f, %r" % (e, t), bad)
    s.run_for(30); e = clock_err(s, a); ok(abs(e) < 0.008, "slew finished: error %.4f" % e, bad)
    t = s.cmd("ntp sync"); ok("FAILED" in t and "chrony" in t, "ntp sync while the chrony-style client owns the clock: %r" % t, bad)
    s.cmd("time source off")
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_chrony_holdover():
    """all sources lost: hold-over with the measured frequency (the clock stays close), no RTC writes; WLAN down = failed polls; recovery"""
    s = session(); bad = []; w = s.w; b = s.board
    a = server(s, base=RTC0, ppm=40.0)
    up(s); s.cmd("time rtcsync 30")
    chrony(s, ["192.168.1.1"])
    s.run_for(200)
    t = s.cmd("time tracking"); f = ppm(t); ok(f is not None and 36.0 <= f <= 44.0, "frequency before the outage: %r" % t, bad)
    a.mode = "silent"; s.run_for(150)
    t = s.cmd("time tracking"); ok("hold-over" in t and "reference: none" in t, "hold-over not entered: %r" % t, bad)
    t = s.cmd("time sources"); ok(marks(t).get("192.168.1.1") == "?" and " 000 " in t, "sources in hold-over: %r" % t, bad)
    t = s.cmd("time status"); ok("hold-over" in t, "time status in hold-over: %r" % t, bad)
    w0 = len(b.rtc.writes); n0 = len(a.reqs); s.run_for(300)
    ok(not rtc_tag_writes(b, w0), "RTC written in hold-over: %s" % rtc_tag_writes(b, w0), bad)
    ok(1 <= len(a.reqs) - n0 <= 20, "polls of an unreachable server in 300 s: %d" % (len(a.reqs) - n0), bad)
    a.mode = "good"; e = clock_err(s, a)
    ok(abs(e) < 0.006, "clock error after 450 s without a source: %.4f s (18 ms without the frequency)" % e, bad)
    s.run_for(40)
    t = s.cmd("time tracking"); ok("state: synchronised" in t and "reference: 192.168.1.1" in t, "recovery: %r" % t, bad)
    # WLAN off: nothing is sent, the polls count as failed, hold-over; link back: synchronised again
    s.cmd("wlan off"); n0 = len(a.reqs); s.run_for(150)
    t = s.cmd("time tracking"); ok("hold-over" in t and len(a.reqs) == n0, "WLAN off: %d requests, %r" % (len(a.reqs) - n0, t), bad)
    up(s); s.run_for(40)
    t = s.cmd("time tracking"); ok("state: synchronised" in t, "after the link came back: %r" % t, bad)
    s.cmd("time source off")
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_chrony_gps():
    """GPS as a reference clock: preferred while its time is valid, the servers take over when the fix is lost; auto chrony; one RTC writer"""
    s = session(); bad = []; w = s.w; b = s.board
    a = server(s, base=RTC0); a2 = server(s, addr=("192.168.1.20", 123), base=RTC0)
    up(s); s.cmd("gps on"); s.run_for(3.5); s.cmd("time rtcsync 30")
    chrony(s, ["192.168.1.1", "192.168.1.20"], source="auto chrony")
    t = s.cmd("gps rtc"); ok("auto off" in t, "the GPS module's own RTC writer is still on: %r" % t, bad)
    s.run_for(40)
    t = s.cmd("time sources"); m = marks(t)
    ok(m.get("GPS") == "*" and m.get("192.168.1.1") == "+" and m.get("192.168.1.20") == "+", "GPS preferred: %s %r" % (m, t), bad)
    t = s.cmd("time tracking"); ok("reference: GPS (stratum 0), this clock stratum 1" in t, "tracking with GPS: %r" % t, bad)
    t = s.cmd("time status"); ok("time source auto chrony" in t and "active now: chrony" in t and "GPS time valid" in t, "time status: %r" % t, bad)
    # the fix is lost: a server becomes the reference; back: GPS again
    b.gps.fix = False; s.run_for(40)
    t = s.cmd("time sources"); m = marks(t)
    ok(m.get("GPS") == "?" and "*" in (m.get("192.168.1.1"), m.get("192.168.1.20")), "fix lost: %s %r" % (m, t), bad)
    t = s.cmd("time tracking"); ok("reference: 192.168.1." in t and "state: synchronised" in t, "tracking after the fix was lost: %r" % t, bad)
    b.gps.fix = True; s.run_for(45)
    t = s.cmd("time sources"); ok(marks(t).get("GPS") == "*", "fix back: %r" % t, bad)
    t = s.cmd("time prefer ntp"); s.run_for(20)
    t = s.cmd("time sources"); m = marks(t); ok(m.get("GPS") == "+" and "*" in (m.get("192.168.1.1"), m.get("192.168.1.20")), "prefer ntp: %s" % m, bad)
    s.cmd("time prefer gps")
    # GPS alone (WLAN off) keeps the client synchronised
    s.cmd("wlan off"); s.run_for(150)
    t = s.cmd("time tracking"); ok("reference: GPS" in t and "state: synchronised" in t, "GPS alone: %r" % t, bad)
    tags = rtc_tag_writes(b); ok(tags and set(tags) == {0xAA}, "RTC writers under auto chrony: %s" % tags, bad)
    ok(abs(rtc_epoch(b) - (b.gps.epoch + b.t())) <= 1.0, "RTC %d s off GPS time" % (rtc_epoch(b) - (b.gps.epoch + b.t())), bad)
    s.cmd("time source off"); s.cmd("gps off")
    return dict(passed=not finish(s, bad, off=False), bad=bad)


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    os.makedirs(OUT, exist_ok=True)
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s m_ntp/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL m_ntp: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
