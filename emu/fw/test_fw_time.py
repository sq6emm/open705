#!/usr/bin/env python3
"""Emulation tests of the product firmware's UTC sources (20261218, docs/API.md 19): group `fw`, suite `fw-time`.

    scripts/dk.sh test python3 emu/fw/test_fw_time.py [test ...]

The firmware's time is read from the RT-core's base api_utc_base {unix_s, ms, source, quality, at_ms} and compared with the truth of
the source's model at the virtual instant of at_ms (the image's ms clock against virtual time, calibrated once per session as
test_fw_digi does): err = firmware UTC - true UTC, ms. Cases:
  selector   (no radio needed) TIME_SET manual (q50) -> TIME_OFFER DCF77 q85 taken (auto), the decode servo (q80) then refused, timesrc=gps:
             an e-CzasPL offer recorded but not used, timesrc=eczas: used; bad offers EINVAL; the keys (timesrc / gpson / ntpsrv:
             ERANGE for bad values, stored; timestat / timedcf live, read only EDENIED; ntpsync=1 ESTATE with timesrc=rtc)
  gps_off    default (gpson not set): the receiver is never powered (GPSPWS P11_1 / GPS_RST P11_2 never driven high), timegps says off
  gps        gpson=1 on the receiver rig: power-up + the stock command sequence on SCIF2 (the emulator's GPS model, emu/diag/models/gps.py:
             NMEA on every whole second of virtual time, UTC = epoch + t) -> source GPS q100 within 10 s, |err| <= 5 ms, timegps "fix";
             gpson=0 -> @GSTP @BUP and the supply off
  gps_nofix  the model without a fix (status V): GPS never becomes the source, timegps "searching"
  ntp        WLAN station joined (emu/diag/models/cc3120_net.py) + an NTP server model (emu/diag/models/ntp_srv.py, 20 + 20 ms one way,
             its clock 1 h 17 min away from the RTC): pool.ntp.org looked up, one request, the source NTP, |err| <= 5 ms; timentp
  ntp_bad    the server answers kiss-o'-death / a spoofed origin / leap 3: refused, the time stays the RTC's; retried with back-off
  eczas      dg_lf_start(e-CzasPL) on synthetic IQ (emu/fw/lftgen.py: main/digi/test/lft_gen.h, the owner's frame codec) played into the
             IQ ring set by set: a confirmed fix -> TIME_OFFER -> source e-CzasPL, |err| <= 5 ms (the model has no FPGA / DSP pipeline:
             the firmware's 0.833 ms FIR allowance shows as +0.8 ms)
  dcf77      the same with DCF77 (two consecutive minutes: ~160 s)
  lf_session MENU-level sync (app/timesync.c through the console `time lf eczas`): VFO 7.100 MHz LSB -> 224.900 kHz USB while receiving,
             the time from the fix, then 7.100 MHz LSB again; `time lf dcf77` + a transmit request: stopped and given back BEFORE the
             transmitter is asked; the operator tuning away ends it without giving back
  menu       MENU > Time (tile 14): the rows, Source -> NTP only (timesrc=ntp stored in the RT-core), the status rows filled
Every case: no board-policy violation, watchdog quiet, EEPROM writes only to block S (as the other fw suites)."""
import gzip, json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag")); sys.path.insert(0, os.path.join(EMU, "diag", "models"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb, rxrig
import fwrig as F

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
TIME_OFFER = 0x0509
UTC_NONE, UTC_RTC, UTC_MANUAL, UTC_DECODES, UTC_GPS, UTC_NTP, UTC_DCF77, UTC_ECZAS = range(8)
SRC = ["none", "RTC", "manual", "decodes", "GPS", "NTP", "DCF77", "e-CzasPL"]
UNIX_2000 = 946684800
IQ = 0x20600000
FIX = os.path.join(HERE, "fixtures")


# ---------------------------------------------------------------- helpers
class Clock:
    """the image's ms clock against virtual time (one calibration: the two are linear)"""
    def __init__(self, s): self.s = s; self.t = s.m.t(); self.ms = s.m.call("ms_now")
    def t_of(self, ms): return self.t + (((ms - self.ms + 0x80000000) & 0xFFFFFFFF) - 0x80000000) / 1000.0
    def ms_at(self, t): return int(self.ms + (t - self.t) * 1000.0) & 0xFFFFFFFF


def base(s):
    u, ms, src, q, at = struct.unpack("<IHBBI", s.m.mem(s.syms["api_utc_base"], 12))
    return dict(unix=u, ms=ms, src=src, q=q, at=at)


def err_ms(s, clk, truth):
    """firmware UTC - truth(t) at the base's instant, ms (truth: virtual time -> unix seconds, float)"""
    b = base(s)
    t = clk.t_of(b["at"])
    return (b["unix"] + b["ms"] / 1000.0 - truth(t)) * 1000.0


def put(p, k, v): return p.call(F.SETTINGS_PUT, F.setting("%s=%s" % (k, v)), t=0.05)[0]
def get(p, k):
    st, d, ans = p.call(F.SETTINGS_GET, F.setting(k))
    return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans and ans[0][0] == F.EV_SETTING else None
def offer(p, unix_ms, src, q, at_ms):
    return p.call(TIME_OFFER, struct.pack("<IHBBI", int(unix_ms // 1000), int(unix_ms % 1000), src, q, at_ms & 0xFFFFFFFF), t=0.01)[0]
def time_set(p, unix_ms, src):
    return p.call(F.TIME_SET, struct.pack("<IHBx", int(unix_ms // 1000), int(unix_ms % 1000), src), t=0.01)[0]


def run_until(s, cond, limit, chunk=20000):
    t_end = s.m.t() + limit
    s.m.run(until=lambda: cond() or s.m.t() > t_end or s.wdt_reset_at is not None, chunk=chunk, max_seconds=100000)
    return cond()


def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    ee = getattr(s.board, "eeproms", [])
    if "eep_write_enable" in s.syms and s.u32("eep_write_enable"): ok(all(not e.writes for e in ee if e.addr not in (0x51, 0x53)), "EEPROM outside block S written", bad)
    else: ok(all(not e.writes for e in ee), "EEPROM written", bad)


def logl(s, *words):
    """lines of the RT-core's RAM log and the application's own log ring (app/timesync.c, menu.c log there) with any of the words"""
    return [l.strip()[-220:] for l in s.ram_log().splitlines() + tb.app_log(s) if any(w in l for w in words)]


def console(s, line):
    import test_fw_console as tc
    if not getattr(s, "h", None): tc.connect(s)
    return tc.cmd(s, line)


# ---------------------------------------------------------------- the IQ stream of the long-wave fixtures (as test_fw_digi.Stream)
def lf_meta(): return json.load(open(os.path.join(FIX, "lf.json")))
def lf_iq(name):
    raw = gzip.open(os.path.join(FIX, "lf_%s.s16.gz" % name), "rb").read()
    v = struct.unpack("<%dh" % (len(raw) // 2), raw)
    return v


class LfStream:
    """fixture pair k = UTC t0 + k / 12000 (lft_gen) -> the IF-DSP's mode-2 words (Q, I as int32 = s16 << 16), one set of 600 pairs per
    50 ms of virtual time straight into the IQ ring (t_ms = the image's ms clock at the set's end), as test_fw_digi.Stream does"""
    def __init__(self, s, name, clk):
        self.s, self.clk = s, clk
        self.m = lf_meta()[name]; self.iq = lf_iq(name)
        self.n = 0; self.seq = 0
        self.head = struct.unpack("<I", s.m.mem(IQ + 16, 4))[0]
        self.t0 = s.m.t()                                   # virtual time of pair 0
    def utc(self, t):                                       # the true UTC (unix s) at virtual time t
        return UNIX_2000 + self.m["t0"] + (t - self.t0)
    def words(self, n):
        b = bytearray(); s = self.seq; k0 = n * 600
        for j in range(600):
            k = k0 + j
            i_, q_ = (self.iq[2 * k], self.iq[2 * k + 1]) if 2 * k + 1 < len(self.iq) else (0, 0)
            b += struct.pack("<IIii4I", 0xA5000000 | (s & 0xFFFF) << 8, 0x5A120000, q_ << 16, i_ << 16, 0, 0, 0, 0)
            s += 1
        self.seq = s
        return bytes(b)
    def push(self):
        m = self.s.m; uc = m.uc; h = self.head
        uc.mem_write(IQ + 128 + (h % 16) * 19200, self.words(self.n))
        uc.mem_write(IQ + 64 + (h % 16) * 4, struct.pack("<I", self.clk.ms_at(self.t0 + (self.n + 1) * 0.05)))
        self.head = h + 1
        tail = struct.unpack("<I", m.mem(IQ + 20, 4))[0]
        if h + 1 - tail > 16:
            lost = struct.unpack("<I", m.mem(IQ + 24, 4))[0]
            uc.mem_write(IQ + 20, struct.pack("<I", h + 1 - 16)); uc.mem_write(IQ + 24, struct.pack("<I", lost + 1))
        uc.mem_write(IQ + 16, struct.pack("<I", self.head))
        self.n += 1
    def run(self, seconds, until=None):
        t_end = self.s.m.t() + seconds
        while self.s.m.t() < t_end and self.s.wdt_reset_at is None:
            t_next = self.t0 + (self.n + 1) * 0.05
            if t_next > t_end: self.s.m.run(until=lambda: self.s.m.t() >= t_end, chunk=200000, max_seconds=100000); break
            self.s.m.run(until=lambda: self.s.m.t() >= t_next or self.s.wdt_reset_at is not None, chunk=200000, max_seconds=100000)
            self.push()
            if until and self.n % 20 == 0 and until(): return True
        return until() if until else True


# ---------------------------------------------------------------- cases
@test
def t_selector():
    """TIME_SET / TIME_OFFER and the selector modes; the time keys"""
    s = tb.session(); bad = []; res = {}
    s.run_for(3.0)                                          # (confirm, the RTC seed)
    p = F.Port(s); clk = Clock(s)
    now_ms = lambda: s.m.call("ms_now")
    T = 1797566400000                                       # 2026-12-18 03:20:00 UTC
    ok(time_set(p, T, UTC_MANUAL) == F.OK and base(s)["src"] == UTC_MANUAL and base(s)["q"] == 50, "manual: %s" % base(s), bad)
    ok(offer(p, T + 1234, UTC_DCF77, 85, now_ms()) == F.OK, "DCF77 offer ACK", bad)
    b = base(s); res["after_dcf77"] = b
    ok(b["src"] == UTC_DCF77 and b["q"] == 85, "DCF77 q85 not taken over manual q50: %s" % b, bad)
    ok(time_set(p, T + 99999, UTC_DECODES) == F.OK and base(s)["src"] == UTC_DCF77, "the servo (q80) overrode DCF77 (q85): %s" % base(s), bad)
    ok(put(p, "timesrc", "gps") == F.OK, "timesrc=gps", bad)
    ok(offer(p, T + 5000, UTC_ECZAS, 85, now_ms()) == F.OK and base(s)["src"] == UTC_DCF77, "timesrc=gps: e-CzasPL used: %s" % base(s), bad)
    ok(put(p, "timesrc", "eczas") == F.OK, "timesrc=eczas", bad)
    at = now_ms(); ok(offer(p, T + 7000, UTC_ECZAS, 85, at) == F.OK, "e-CzasPL offer", bad)
    b = base(s); res["after_eczas"] = b
    e = (b["unix"] * 1000 + b["ms"]) - (T + 7000) - ((b["at"] - at) & 0xFFFFFFFF)
    ok(b["src"] == UTC_ECZAS and abs(e) <= 1, "timesrc=eczas: not taken or moved by %d ms: %s" % (e, b), bad)
    # bad offers
    for name, pay in (("GPS source", (T, UTC_GPS, 85)), ("quality 0", (T, UTC_DCF77, 0)), ("year 2000", (UNIX_2000 * 1000, UTC_DCF77, 85))):
        ok(offer(p, pay[0], pay[1], pay[2], now_ms()) == F.EINVAL, "offer %s not EINVAL" % name, bad)
    # keys
    for k, v, want in (("timesrc", "chrony", F.ERANGE), ("gpson", "2", F.ERANGE), ("ntpsrv", "bad host!", F.ERANGE), ("ntpsrv", "x" * 49, F.ERANGE),
                       ("ntpsrv", "tempus1.gum.gov.pl", F.OK), ("timestat", "x", F.EDENIED), ("timedcf", "x", F.EDENIED), ("timesrc", "rtc", F.OK),
                       ("ntpsync", "1", F.ESTATE), ("timesrc", "auto", F.OK), ("ntpsync", "1", F.OK)):
        st = put(p, k, v)
        ok(st == want, "PUT %s=%s: %s, want %s" % (k, v[:12], st, want), bad)
    g = {k: get(p, k) for k in ("timesrc", "ntpsrv", "gpson", "timestat", "timedcf", "timeecz", "timegps", "timentp")}
    res["get"] = g
    ok(g["timesrc"] == "timesrc=auto" and g["ntpsrv"] == "ntpsrv=tempus1.gum.gov.pl" and g["gpson"] == "gpson=", "stored keys %s" % g, bad)
    ok(g["timestat"].startswith("timestat=auto: e-CzasPL q85, ") and " UTC" in g["timestat"], "timestat %r" % g["timestat"], bad)
    ok("q85" in g["timedcf"] and "IN USE" not in g["timedcf"] and "q85 IN USE" in g["timeecz"], "timedcf / timeecz %r %r" % (g["timedcf"], g["timeecz"]), bad)
    ok("receiver off" in g["timegps"] and "no WLAN link" in g["timentp"], "timegps / timentp %r %r" % (g["timegps"], g["timentp"]), bad)
    t = console(s, "time")
    ok("utc: selector auto (timesrc)" in t and "utc: DCF77:" in t and "utc: e-CzasPL:" in t and "gps: off" in t and "ntp: idle" in t and "time lf: idle" in t,
       "console `time` %r" % t[-900:], bad)
    res["console"] = [l for l in t.splitlines() if l.startswith(("utc:", "gps:", "ntp:", "time lf"))][:10]
    clean(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_gps_off():
    """the default: GPS receiver off - no pin of it driven, no byte on SCIF2"""
    s = rxrig.session(); bad = []
    b = s.board; seen = []
    b.pin_hooks.append(lambda: (b.gpio.driven(11, 1) == 1 or b.gpio.driven(11, 2) == 1) and not seen and seen.append(s.m.t()))
    s.run_for(25.0)                                         # (past the 20 s "start anyway" of the receiver wait)
    p = F.Port(s)
    g = get(p, "timegps")
    ok(not seen, "GPS supply / reset driven at %s" % seen[:1], bad)
    ok(g == "timegps=receiver off (MENU > Time > GPS)", "timegps %r" % g, bad)
    ok(not logl(s, "gps: receiver on"), "gps log %s" % logl(s, "gps:"), bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, timegps=g)


@test
def t_gps():
    """gpson=1: the receiver started, its RMC time becomes the source (q100), accuracy against the model; gpson=0: off"""
    s = rxrig.session(); bad = []
    p = F.Port(s); clk = Clock(s)
    gm = s.board.gps
    truth = lambda t: gm.epoch + t                         # the model: second N of UTC is emitted at virtual time N
    t0 = s.m.t()
    ok(put(p, "gpson", "1") == F.OK, "gpson=1", bad)
    got = run_until(s, lambda: base(s)["src"] == UTC_GPS, 15.0)
    t_fix = s.m.t() - t0
    ok(got, "GPS not the source after 15 s: base %s, log %s" % (base(s), logl(s, "gps:")[-6:]), bad)
    errs = []
    if got:
        for _ in range(5):
            s.run_for(1.0)
            errs.append(round(err_ms(s, clk, truth), 2))
    b = base(s)
    ok(b["src"] == UTC_GPS and b["q"] == 100, "base %s" % b, bad)
    ok(errs and max(abs(e) for e in errs) <= 5.0, "GPS time error (ms) %s" % errs, bad)
    g = get(p, "timegps")
    ok(g and "fix" in g and "IN USE" in g, "timegps %r" % g, bad)
    cmds = [e for e in s.board.events if "gps: cmd" in str(e)] if hasattr(s.board, "events") else []
    lg = logl(s, "gps:")
    ok(any("gps: running, version 13196" in l for l in lg), "start-up log %s" % lg, bad)
    ok(put(p, "gpson", "0") == F.OK, "gpson=0", bad)
    s.run_for(3.0)
    ok(s.board.gpio.driven(11, 1) != 1 and any("gps: off (@GSTP, @BUP" in l for l in logl(s, "gps:")), "not off: GPSPWS %s log %s" % (s.board.gpio.driven(11, 1), logl(s, "gps:")[-3:]), bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, seconds_to_source=round(t_fix, 2), err_ms=errs, timegps=g, log=lg[-3:])


@test
def t_gps_nofix():
    """a receiver without a fix (RMC status V): never the source; timegps "searching" """
    s = rxrig.session(); bad = []
    s.board.gps.fix = False
    p = F.Port(s)
    ok(put(p, "gpson", "1") == F.OK, "gpson=1", bad)
    s.run_for(10.0)
    g = get(p, "timegps")
    ok(base(s)["src"] != UTC_GPS, "GPS without a fix became the source: %s" % base(s), bad)
    ok(g and "searching" in g, "timegps %r" % g, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, timegps=g, base=base(s))


def ntp_session(mode="good", offset=0.0, nwp=None):
    import test_fw_wlan as W
    import ntp_srv
    box = {}
    def model(w):
        w.passphrase = W.FIX_PASS
        w.hosts["pool.ntp.org"] = "192.168.1.1"
        if nwp: nwp(w)                                      # (real-NWP variants of the module model, from power-up on)
        box["w"] = w
    s = W.rx_session(W.profile(), model=model)
    srv = ntp_srv.NtpServer(s.w, s.board, base=1797566400.0, offset=offset)
    srv.mode = mode
    s.w.udp_servers[("192.168.1.1", 123)] = srv
    return s, srv, W


@test
def t_ntp():
    """WLAN station + NTP server: the source NTP, error against the server's clock (20 ms each way)"""
    s, srv, W = ntp_session(offset=4620.0)                  # (1 h 17 min from what the RTC says)
    bad = []
    p = s.port; clk = Clock(s)
    up = W.wait_up(s)
    ok(up, "WLAN not UP", bad)
    t0 = s.m.t()
    got = run_until(s, lambda: base(s)["src"] == UTC_NTP, 10.0)
    t_src = s.m.t() - t0
    ok(got, "NTP not the source 10 s after UP: base %s, log %s" % (base(s), logl(s, "ntp:", "utc:")[-6:]), bad)
    e = round(err_ms(s, clk, srv.now), 2) if got else None
    ok(e is not None and abs(e) <= 5.0, "NTP time error %s ms" % e, bad)
    ok(len(srv.reqs) >= 1 and len([c for c in s.w.cmdlog if c[0] == 0x9C20]) >= 1, "requests %d, DNS lookups %d" % (len(srv.reqs), len([c for c in s.w.cmdlog if c[0] == 0x9C20])), bad)
    g = get(p, "timentp")
    ok(g and "stratum 2" in g and "IN USE" in g and "q90" in g, "timentp %r" % g, bad)
    n0 = len(srv.reqs)
    ok(put(p, "ntpsync", "1") == F.OK, "ntpsync=1", bad)
    s.run_for(1.0)
    ok(len(srv.reqs) == n0 + 1, "ntpsync=1: %d new requests" % (len(srv.reqs) - n0), bad)
    W.stall_ok(s, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, seconds_after_up=round(t_src, 2), err_ms=e, timentp=g, requests=len(srv.reqs),
                gap_ms=round(s.gap.max * 1000, 1))


@test
def t_ntp_bad():
    """kiss-o'-death, a spoofed origin, leap indicator 3: refused; the time never comes from them"""
    res = {}; bad = []
    for mode in ("kod", "origin", "li3"):
        s, srv, W = ntp_session(mode=mode, offset=4620.0)
        p = s.port
        W.wait_up(s)
        s.run_for(25.0)                                     # (3 s, then 15 s back-off: two requests)
        g = get(p, "timentp")
        ok(base(s)["src"] != UTC_NTP, "%s: NTP became the source" % mode, bad)
        ok(len(srv.reqs) >= 2, "%s: %d requests (a retry expected)" % (mode, len(srv.reqs)), bad)
        res[mode] = dict(requests=len(srv.reqs), timentp=g, log=logl(s, "ntp:")[-1:])
        clean(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_ntp_nwp():
    """20261224, the radio on a real NWP (-30003 "WI_IRQ high but no valid message" after the first lookup, then no lookup sent and
    the module given up): the sync word 1 or 3 bytes off a word boundary, socket bytes with bits 4..7 set (TI driver.c / socket.h
    BSD_SOCKET_ID_MASK) - NTP still becomes the source, no transport error, the module never given up"""
    res = {}; bad = []
    variants = (("sync 1 byte off", lambda w: setattr(w, "sync_noise", b"\xff")),
                ("sync 3 bytes off", lambda w: setattr(w, "sync_noise", b"\xff\xff\xff")),
                ("socket bits 4..7", lambda w: setattr(w, "sd_hi", 0x10)),
                ("sync word 12 times with sequence numbers (radio 2026-12-25 v05 log)", lambda w: (setattr(w, "sync_seq", True), setattr(w, "sync_repeat", 12))),
                ("WI_IRQ up 3 ms after each message (radio 2026-12-25 v06 log)", lambda w: setattr(w, "irq_lag", 0.003)))
    for name, nwp in variants:
        s, srv, W = ntp_session(offset=4620.0, nwp=nwp)
        up = W.wait_up(s)
        ok(up, "%s: WLAN not UP" % name, bad)
        got = run_until(s, lambda: base(s)["src"] == UTC_NTP, 10.0)
        s.run_for(20.0)                                     # (a second request: ntpsync, the lookups after it)
        lg = logl(s, "ntp:", "wlan:")
        ok(got, "%s: NTP not the source 10 s after UP: %s" % (name, lg[-6:]), bad)
        ok(not [l for l in lg if "no valid message" in l or "fatal" in l or "not sent" in l], "%s: %s" % (name, [l for l in lg if "ntp:" in l or "fatal" in l][-4:]), bad)
        ok(not s.w.errors, "%s: module protocol errors %s" % (name, s.w.errors[:3]), bad)
        res[name] = dict(src_ntp=got, requests=len(srv.reqs), log=lg[-2:])
        clean(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_ntp_log():
    """20261224 (owner: the radio's -30003 said nothing of what came from the module): a module error is logged with the check that
    failed and the bytes received - here sl_Socket answers a socket byte this side still uses (the listening socket): refused, one
    line with the answer and the slot, NTP fails cleanly and works once the module answers right"""
    s, srv, W = ntp_session(offset=4620.0)
    bad = []
    up = W.wait_up(s)
    ok(up, "WLAN not UP", bad)
    s.w.sock_lie = 0                                        # (index 0: the TCP port's listening socket)
    s.run_for(6.0)
    lg = logl(s, "wlan: transport error", "ntp:")
    tl = [l for l in lg if "transport error" in l]
    ok(tl and "socket byte not taken" in tl[0] and "got [00 00 00 00] [01 00 00 01]" in tl[0], "log %r" % lg[-4:], bad)
    ok(base(s)["src"] != UTC_NTP, "NTP the source with a refused socket", bad)
    s.w.sock_lie = None
    got = run_until(s, lambda: base(s)["src"] == UTC_NTP, 20.0)    # (the next try 15 s after the failure)
    ok(got, "NTP not the source after the module answered right: %s" % logl(s, "ntp:")[-3:], bad)
    W.stall_ok(s, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, log=tl[:1])


def f2u(x): return struct.unpack("<I", struct.pack("<f", x))[0]


def lf_direct(name, seconds):
    s = tb.session(); bad = []
    s.run_for(3.0)
    clk = Clock(s)
    st = LfStream(s, name, clk)
    r = s.m.call("dg_lf_start", 1 if name == "dcf77" else 2, f2u(st.m["offset_hz"]))
    ok(r == 0, "dg_lf_start: %d" % (r - (1 << 32) if r >> 31 else r), bad)
    want = UTC_DCF77 if name == "dcf77" else UTC_ECZAS
    w0 = time.time()
    got = st.run(seconds, until=lambda: base(s)["src"] == want)
    t_src = s.m.t() - st.t0
    ok(got, "%s not the source after %d s: base %s, log %s" % (name, seconds, base(s), logl(s, "digi: long", "utc:")[-5:]), bad)
    e = round(err_ms(s, clk, st.utc), 3) if got else None
    ok(e is not None and abs(e) <= 5.0, "%s time error %s ms" % (name, e), bad)
    b = base(s)
    ok(not got or b["q"] >= 80, "quality %s" % b["q"], bad)
    lg = logl(s, "digi: long wave")
    clean(s, bad)
    return dict(passed=not bad, bad=bad, seconds_to_source=round(t_src, 2), err_ms=e, quality=b["q"], host_fix=st.m["host_fix"],
                wall_s=round(time.time() - w0, 1), log=lg[-2:])


@test
def t_eczas(): return lf_direct("eczas", 30)


@test
def t_dcf77(): return lf_direct("dcf77", 190)


def rad(s):
    return dict(hz=s.u32("rad_hz"), mode=s.u32("rad_mode"))


@test
def t_lf_session():
    """the operator's sync: VFO kept and given back; transmit stops it first; tuning away ends it"""
    s = rxrig.session(); bad = []; res = {}
    s.run_for(1.0)
    t = console(s, "freq 7100000 lsb")
    s.run_for(0.5)
    r0 = rad(s); res["vfo"] = r0
    ok(r0["hz"] == 7100000 and r0["mode"] == 0, "freq 7100000 lsb: %s %r" % (r0, t[-200:]), bad)
    clk = Clock(s)
    st = LfStream(s, "eczas", clk)
    t = console(s, "time lf eczas")
    r1 = rad(s); res["receiving"] = r1
    ok(r1["hz"] == 224900 and r1["mode"] == 1, "while receiving %s %r" % (r1, t[-300:]), bad)
    got = st.run(30.0, until=lambda: base(s)["src"] == UTC_ECZAS and rad(s)["hz"] == 7100000)
    s.run_for(0.5)
    r2 = rad(s); res["after"] = r2
    ok(got and r2 == r0, "after the fix: base %s VFO %s log %s" % (base(s), r2, logl(s, "time:", "digi: long")[-4:]), bad)
    e = round(err_ms(s, clk, st.utc), 3) if base(s)["src"] == UTC_ECZAS else None
    res["err_ms"] = e
    ok(e is not None and abs(e) <= 5.0, "session time error %s ms" % e, bad)
    ok(any("e-CzasPL sync ended: time received" in l for l in logl(s, "time:")), "log %s" % logl(s, "time:"), bad)
    # a transmit request while DCF77 receives: stopped + given back first
    console(s, "time lf dcf77")
    ok(rad(s)["hz"] == 77400, "dcf77: %s" % rad(s), bad)
    s.m.call("rad_tx_pressed"); s.run_for(0.5)
    ok(rad(s) == r0 and any("DCF77 sync ended: stopped: transmit" in l for l in logl(s, "time:")), "transmit: VFO %s log %s" % (rad(s), logl(s, "time:")[-2:]), bad)
    # tuning away
    console(s, "time lf dcf77")
    console(s, "freq 3600000 lsb"); s.run_for(0.5)
    ok(rad(s)["hz"] == 3600000 and any("stopped: tuned away" in l for l in logl(s, "time:")), "tuned away: %s %s" % (rad(s), logl(s, "time:")[-2:]), bad)
    res["console"] = [l for l in console(s, "time lf status").splitlines() if "time lf:" in l][-1:]
    clean(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_menu():
    """MENU > Time by touch: tile 14, its rows; Source -> NTP only (stored in the RT-core); the status rows answered"""
    import uirig as U
    s = U.session(); bad = []
    p = F.Port(s)
    U.menu_key(s)
    tile = U.centre(2 + 119 * (13 % 4), 30 + 51 * (13 // 4), 116, 48)
    U.tap(s, *tile)
    s.run_for(1.5)
    r = U.rows(s)
    ok(U.screen(s) == "GROUP" and r[0].startswith("MENU > Time (1/") and r[1] == "Source Auto (best)" and r[2].startswith("Time now auto: "),
       "Time rows %r" % r[:6], bad)
    ok(r[3] == "GPS receiver off" and r[4].startswith("GPS receiver off (MENU > Time > GPS)"), "GPS rows %r" % r[3:5], bad)
    U.tap(s, *U.list_row(0)); ok(U.screen(s) == "CHOICE", "Source: no CHOICE (%s)" % U.screen(s), bad)
    U.tap(s, *U.list_row(2)); U.tap(s, *U.CHOICE_OK)
    s.run_for(0.5)
    ok(U.row(s, 1) == "Source NTP only" and get(p, "timesrc") == "timesrc=ntp", "Source NTP: row %r, key %r" % (U.row(s, 1), get(p, "timesrc")), bad)
    U.tap(s, *U.GROUP_NEXT); s.run_for(1.2)
    r2 = U.rows(s)
    ok(any(x.startswith("DCF77: sync now tap: start") for x in r2) and any(x.startswith("NTP no WLAN link") or x.startswith("NTP off") for x in r2), "page 2 %r" % r2, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, page1=r[:6], page2=r2[:6])




@test
def t_no_future_stamps():
    """20261225 (the radio, OTA download of v0.10: "DNS: no answer" at once, then "module status (-8)" five times in 2 ms): a
    timestamp written as `now | 1` (0 = none) lies 1 ms in the future on an even millisecond, so `now - t` is about 4e9 on a
    pass in the same millisecond - a 6 s timeout expires at once and the one-lookup-at-a-time guard lets a second DNS query go
    to the module while the first is in flight. Every stamp is ms_stamp_of(now) (rtcore/mstamp.h: never later than now)."""
    import re
    pat = re.compile(r"(ms_now\(\)|\bnow|\bt)\s*\|\s*1u?\b")
    hits = []
    for sub in ("rtcore", "app"):
        d = os.path.join(ROOT, "main", "firmware", sub)
        for fn in sorted(os.listdir(d)):
            if not fn.endswith((".c", ".h")): continue
            src = open(os.path.join(d, fn), encoding="latin-1").read()
            # comments out of the whole file (a /* */ block spans lines), newlines kept so the line numbers stay right
            src = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), src, flags=re.S)
            for i, line in enumerate(src.split("\n"), 1):
                if pat.search(line.split("//")[0]): hits.append("%s/%s:%d" % (sub, fn, i))
    return dict(passed=not hits, bad=["timestamps that can lie in the future: %s" % hits] if hits else [], hits=hits)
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
        print("%-12s %s  %s" % (n, "PASS" if r.get("passed") else "FAIL", json.dumps({k: v for k, v in r.items() if k != "passed"}, default=str)[:1500]), flush=True)
    npass = sum(1 for r in results.values() if r.get("passed"))
    print("TOTAL fw-time: %d/%d passed (%.0f s)" % (npass, len(results), time.time() - t0))
    return 0 if npass == len(results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
