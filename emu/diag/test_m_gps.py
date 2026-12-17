#!/usr/bin/env python3
"""Emulation tests of the GPS/GNSS module (main/diag/m_gps*.c, console `gps ...`, LCD page GPS, test group m_gps).

    scripts/dk.sh test python3 emu/diag/test_m_gps.py [test ...]

The receiver is the model emu/diag/models/gps.py (port of the shared QEMU model: GP talker, standing still).
What that model cannot produce (other talkers, movement, broken lines) comes from `gps feed <sentence>`
(parser only, no hardware) or from a replaced once-a-second generator (rich_second below)."""
import calendar, json, os, re, sys, time
import xml.etree.ElementTree as ET
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig
from rig import Session, ROOT

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f


def ok(cond, what, bad):
    if not cond: bad.append(what)


def nm(body):
    cs = 0
    for c in body.encode(): cs ^= c
    return "$%s*%02X" % (body, cs)


def feed(s, body, raw=None):
    return s.cmd("gps feed " + (raw if raw is not None else nm(body)))


def status(s):
    """`gps status` -> dict of the `key value` items of every line (see m_gps.c status())"""
    t = s.cmd("gps status"); d = {"_text": t}
    for line in t.splitlines():
        mt = re.match(r"gps (\w+): (.*)", line.strip())
        if mt: d[mt.group(1)] = mt.group(2)
    return d


def cmds(b, since=0):
    """the @ commands the receiver model saw, in order"""
    return [w[len("gps: cmd @"):] for t, w in b.events[since:] if w.startswith("gps: cmd @")]


STOCK_INIT = ["GSTP", "GVI", "GSOP 1 1000 0", "GSBA 1", "BSSL 0x000040EF", "ABPT 60", "ABUP 1", "AEPS 1"]

# ---- sentences of one epoch, receiver standing in Warsaw (the model's default position) ----
GGA = "GPGGA,123519.00,5213.7820,N,02100.7320,E,1,08,0.9,110.4,M,34.1,M,,"
RMC = "GPRMC,123519.00,A,5213.7820,N,02100.7320,E,12.5,271.3,010126,,,A"
RMC2 = "GPRMC,123520.00,A,5213.7820,N,02100.7320,E,12.5,271.3,010126,,,A"
GSA = "GPGSA,A,3,02,05,07,09,13,15,18,20,,,,,1.5,0.9,1.2"
VTG = "GPVTG,271.3,T,,M,12.5,N,23.2,K,A"
ZDA = "GPZDA,123519.00,01,01,2026,00,00"


@test
def t_parse():
    """NMEA parser through `gps feed`: GGA RMC GSA GSV VTG ZDA GLL fill the state; bad lines are counted and change nothing"""
    s = Session(flags=3); bad = []
    t = feed(s, GGA); ok("ok GGA" in t, "feed GGA: %s" % t[-120:], bad)
    for b_ in (RMC, GSA, VTG, ZDA,
               "GPGSV,3,1,09,02,15,000,32,05,22,037,37,07,29,074,42,09,36,111,32",
               "GPGSV,3,2,09,13,43,148,37,15,50,185,42,18,57,222,32,20,64,259,",
               "GPGSV,3,3,09,26,71,296,42"):
        t = feed(s, b_); ok("ok " + b_[2:5] in t, "feed %s: %s" % (b_[:5], t[-120:]), bad)
    st = status(s)
    ok("3D" in st.get("fix", "") and "quality 1" in st["fix"] and "used 8" in st["fix"] and "view 9" in st["fix"], "fix line: %r" % st.get("fix"), bad)
    ok("pdop 1.5" in st["fix"] and "hdop 0.9" in st["fix"] and "vdop 1.2" in st["fix"], "dop: %r" % st["fix"], bad)
    ok("lat 52.229700 N" in st.get("pos", "") and "lon 21.012200 E" in st["pos"], "position: %r" % st.get("pos"), bad)
    ok("alt 110.4 m" in st["pos"] and "geoid 34.1 m" in st["pos"] and "loc KO02MF" in st["pos"], "alt/loc: %r" % st["pos"], bad)
    ok("speed 12.5 kn 23.2 km/h" in st.get("move", "") and "course 271.3" in st["move"], "movement: %r" % st.get("move"), bad)
    ok("utc 2026-01-01 12:35:19" in st.get("time", ""), "time: %r" % st.get("time"), bad)
    ok("GGA 1 " in st.get("count", "") and "RMC 1 " in st["count"] and "GSV 3 " in st["count"] and "8 ok" in st["count"], "counters: %r" % st.get("count"), bad)
    t = s.cmd("gps sats")
    ok("9 in view" in t and re.search(r"GPS\s+02 el 15 az 000 snr 32 used", t) and re.search(r"GPS\s+26 el 71 az 296 snr 42\s*\r?\n", t), "sats: %s" % t[-500:], bad)
    ok(re.search(r"GPS\s+20 el 64 az 259 snr -- used", t), "satellite without SNR: %s" % t[-500:], bad)
    # ---- lines that must be refused: nothing in the state may change ----
    def snap(): return {k: re.sub(r"  age \d+ ms", "", v) for k, v in status(s).items() if k in ("fix", "pos", "move", "time")}
    before = snap()
    for raw, why in (("$GPGGA,123520.00,0000.0000,N,00000.0000,E,1,08,0.9,0.0,M,0.0,M,,*00", "checksum"),
                     ("$GPGGA,123520.00,0000.0000,N,00000.0000,E,1,08,0.9,0.0,M,0.0,M,,", "checksum"),
                     ("GPGGA,1,2,3*00", "not NMEA"),
                     ("$GPGGA,1*", "checksum"),
                     (nm("GPGGA," + "9" * 100), "long"),
                     ("$" + "A" * 3, "malformed")):
        t = feed(s, None, raw); ok("rejected" in t and why in t, "%r -> %s" % (raw[:30], t[-100:]), bad)
    for body in ("GPRMC,12,A,99,N", "GPGGA,123520.00,9513.7820,N,02100.7320,E,1,08,0.9,110.4,M,34.1,M,,", "GPGGA,123520.00,5261.0000,N,02100.7320,E,1,08,0.9,1,M,1,M,,",
                 "GPRMC,126199.00,A,5213.7820,N,02100.7320,E,0,0,010126,,,A", "GPGGA,123520.00,48430.0,N,02100.7320,E,1,08,0.9,1,M,1,M,,", "GPGGA,123520.00,4812345.6,N,02100.7320,E,1,08,0.9,1,M,1,M,,", "GPRMC,123520.00,A,5213.7820,N,02100.7320,E,0,0,320126,,,A", "GPZDA,123519.00,31,02,2026,00,00"):
        t = feed(s, body); ok("rejected" in t, "implausible %r -> %s" % (body[:40], t[-100:]), bad)
    after = snap()
    ok(before == after, "refused lines changed the state: %s -> %s" % (before, after), bad)
    t = feed(s, "GPXYZ,1,2,3"); ok("ok other" in t, "unknown sentence type: %s" % t[-100:], bad)
    t = feed(s, "QZQSM,55,9AAC8D4C0000300000000000000000000000000000000000000000000011C8A40"); ok("ok other" in t, "QSM (stock mask bit 14): %s" % t[-100:], bad)
    # ---- fix lost: the receiver sends empty fields ----
    for b_ in ("GPGGA,123530.00,,,,,0,00,99.9,,,,,,", "GPRMC,123530.00,V,,,,,,,010126,,,N", "GPGSA,A,1,,,,,,,,,,,,,99.9,99.9,99.9", "GPVTG,,,,,,,,,N", "GPGSV,1,1,00"):
        t = feed(s, b_); ok("ok " in t, "no-fix %s: %s" % (b_[:5], t[-100:]), bad)
    st = status(s)
    ok(st["fix"].startswith("none") and "used 0" in st["fix"] and "view 0" in st["fix"], "no fix: %r" % st["fix"], bad)
    ok("lat --" in st["pos"] and "loc --" in st["pos"], "position after the fix was lost: %r" % st["pos"], bad)
    ok("utc 2026-01-01 12:35:30" in st["time"] and "not valid" in st["time"], "time without a fix: %r" % st["time"], bad)
    # southern / western hemisphere, lower-case checksum, 5-decimal minutes, no hundredths in the time
    s.cmd("gps reset")
    t = feed(s, None, nm("GNGGA,000001,3454.60000,S,05612.70000,W,2,12,0.6,43.0,M,-14.0,M,,").replace("*", "*").lower().replace("$gngga", "$GNGGA").replace(",s,", ",S,").replace(",w,", ",W,").replace(",m,", ",M,"))
    st = status(s)
    ok("lat 34.910000 S" in st["pos"] and "lon 56.211666 W" in st["pos"] and "geoid -14.0 m" in st["pos"] and "loc GF15VC" in st["pos"], "south-west: %r (%s)" % (st["pos"], t[-80:]), bad)
    ok("quality 2" in st["fix"], "DGPS quality: %r" % st["fix"], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, status={k: v for k, v in st.items() if k != "_text"})


@test
def t_multi():
    """multi-constellation talker ids: GN position sentences, GP/GL/GA/GB/GQ GSV tables, GNGSA per system (with and without system id)"""
    s = Session(flags=3); bad = []
    for b_ in ("GNGGA,101112.00,4808.8000,N,01136.5000,E,1,14,0.7,519.0,M,46.0,M,,",
               "GNRMC,101112.00,A,4808.8000,N,01136.5000,E,0.4,10.0,150726,,,A,V",
               "GNGSA,A,3,02,05,07,09,13,,,,,,,,1.2,0.7,1.0,1",
               "GNGSA,A,3,65,66,72,,,,,,,,,,1.2,0.7,1.0,2",
               "GNGSA,A,3,03,11,,,,,,,,,,,1.2,0.7,1.0,3",
               "GPGSV,2,1,06,02,15,000,32,05,22,037,37,07,29,074,42,09,36,111,32",
               "GPGSV,2,2,06,13,43,148,37,30,05,300,",
               "GLGSV,1,1,04,65,40,100,30,66,50,120,35,72,10,200,25,73,05,010,",
               "GAGSV,1,1,03,03,60,090,40,11,30,180,38,12,08,270,,7",
               "GBGSV,1,1,02,06,20,050,28,09,45,110,33",
               "GQGSV,1,1,01,02,70,150,41",
               "GNVTG,10.0,T,,M,0.4,N,0.7,K,A", "GNZDA,101112.00,15,07,2026,00,00"):
        t = feed(s, b_); ok("ok " in t, "feed %s: %s" % (b_[:6], t[-100:]), bad)
    st = status(s)
    ok("3D" in st["fix"] and "used 14" in st["fix"] and "view 16" in st["fix"], "fix: %r" % st["fix"], bad)
    ok("loc JN58TD" in st["pos"] and "alt 519.0 m" in st["pos"], "pos: %r" % st["pos"], bad)
    ok("utc 2026-07-15 10:11:12" in st["time"], "time: %r" % st["time"], bad)
    t = s.cmd("gps sats")
    ok("16 in view, 10 used" in t, "sats head: %s" % t[:200], bad)
    for pat in (r"GPS\s+02 .* used", r"GLO\s+65 el 40 az 100 snr 30 used", r"GLO\s+73 el 05 az 010 snr --\s*\r?\n", r"GAL\s+03 .* used", r"GAL\s+12 el 08 az 270 snr --\s*\r?\n",
                r"BDS\s+06 el 20 az 050 snr 28\s*\r?\n", r"QZS\s+02 el 70 az 150 snr 41\s*\r?\n"):
        ok(re.search(pat, t), "sats lacks %s:\n%s" % (pat, t), bad)
    ok("GPS 6 GLO 4 GAL 3 BDS 2 QZS 1" in t, "per-system counts: %s" % t[:300], bad)
    # NMEA before 4.10: GNGSA without the system id field, system from the satellite number range (GLONASS 65..96)
    s.cmd("gps reset")
    for b_ in ("GPGSV,1,1,02,02,15,000,32,05,22,037,37", "GLGSV,1,1,02,65,40,100,30,66,50,120,35",
               "GNGSA,A,3,02,05,,,,,,,,,,,1.2,0.7,1.0", "GNGSA,A,3,66,,,,,,,,,,,,1.2,0.7,1.0"):
        feed(s, b_)
    t = s.cmd("gps sats")
    ok("4 in view, 3 used" in t and re.search(r"GPS\s+05 .* used", t) and re.search(r"GLO\s+66 .* used", t) and re.search(r"GLO\s+65 el 40 az 100 snr 30\s*\r?\n", t), "pre-4.10 GSA:\n%s" % t, bad)
    # SBAS / QZSS numbers inside a GPS-system GSA (system id 1) still match their GSV entries
    for b_ in ("GPGSV,1,1,04,02,15,000,32,05,22,037,37,33,30,180,40,193,60,090,41", "GNGSA,A,3,02,33,193,,,,,,,,,,1.2,0.7,1.0,1"):
        feed(s, b_)
    t = s.cmd("gps sats")
    ok(re.search(r"SBS\s+33 .* used", t) and re.search(r"QZS\s+193 .* used", t) and not re.search(r"GPS\s+05 .* used", t), "SBAS / QZSS used flags:\n%s" % t, bad)
    for b_ in ("GPGSV,1,1,02,02,15,000,32,05,22,037,37", "GNGSA,A,3,02,05,,,,,,,,,,,1.2,0.7,1.0"):
        feed(s, b_)
    # a system whose table shrinks: the old entries go when its new cycle is complete
    for b_ in ("GPGSV,1,1,01,09,36,111,32",):
        feed(s, b_)
    t = s.cmd("gps sats"); ok("3 in view" in t and not re.search(r"GPS\s+02 ", t) and re.search(r"GPS\s+09 ", t), "table replaced per system:\n%s" % t, bad)
    # more satellites than the table holds: no overflow, counted
    s.cmd("gps reset")
    for sysl in ("GP", "GL", "GA", "GB"):
        for m in range(4):
            feed(s, "%sGSV,4,%d,16," % (sysl, m + 1) + ",".join("%02d,10,100,20" % (1 + m * 4 + k) for k in range(4)))
    t = s.cmd("gps sats"); mt = re.search(r"(\d+) in view", t)
    ok(mt and 40 <= int(mt.group(1)) <= 64 and "=DONE" in t, "table overflow: %s" % t[:200], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


def maiden(lat, lon, n=8):
    """reference implementation (floating point, independent of the firmware's integer one)"""
    lon = min(max(lon + 180.0, 0.0), 359.999999); lat = min(max(lat + 90.0, 0.0), 179.999999)
    out = chr(65 + int(lon // 20)) + chr(65 + int(lat // 10))
    lon %= 20; lat %= 10
    out += "%d%d" % (int(lon // 2), int(lat))
    lon = (lon % 2) * 12; lat = (lat % 1) * 24
    out += chr(65 + int(lon)) + chr(65 + int(lat))
    out += "%d%d" % (int((lon % 1) * 10), int((lat % 1) * 10))
    return out[:n]


@test
def t_locator():
    """Maidenhead locator: known places, the corners of the grid and 60 points against an independent implementation"""
    s = Session(flags=3); bad = []
    known = ((52.2297, 21.0122, "KO02MF"), (48.14666, 11.60833, "JN58TD"), (-34.91, -56.21166, "GF15VC"), (38.92, -77.065, "FM18LW"),
             (-41.28333, 174.745, "RE78IR"), (51.4778, -0.0015, "IO91XL"), (0.0, 0.0, "JJ00AA"), (-90.0, -180.0, "AA00AA"), (90.0, 180.0, "RR99XX"),
             (89.99999, 179.99999, "RR99XX"), (-0.00001, -0.00001, "II99XX"))
    for lat, lon, want in known:
        t = s.cmd("gps loc %.5f %.5f" % (lat, lon)); mt = re.search(r"gps loc: (\S+)", t)
        ok(mt and mt.group(1)[:6] == want, "%.5f %.5f -> %s, expected %s" % (lat, lon, mt.group(1) if mt else t[-80:], want), bad)
    n = 0
    for i in range(60):                                         # fixed pseudo-random points, kept away from cell borders by construction
        lat = ((i * 7919) % 17800) / 100.0 - 89.0 + 0.00371; lon = ((i * 104729) % 35800) / 100.0 - 179.0 + 0.00371
        t = s.cmd("gps loc %.5f %.5f" % (lat, lon)); mt = re.search(r"gps loc: (\S+)", t)
        want = maiden(lat, lon)
        if mt and mt.group(1) == want: n += 1
        else: bad.append("%.5f %.5f -> %s, expected %s" % (lat, lon, mt.group(1) if mt else None, want))
    for arg in ("", "91 0", "0 181", "abc def", "52.1"):
        t = s.cmd("gps loc " + arg)
        ok(("usage" in t or "range" in t or "no position" in t) and "=DONE" in t, "bad arguments %r: %s" % (arg, t[-100:]), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad[:6], matched=n)


@test
def t_selftest():
    """test group m_gps (gpsparse, gpsloc, gpsinit) passes; the old test `gps` and `watch gps` are unchanged; none of it is in `run all`"""
    s = Session(flags=3); bad = []; b = s.board
    t = s.cmd("run m_gps"); r = Session.results(t)
    for n in ("gpsparse", "gpsloc", "gpsinit"):
        ok(r.get(n, (None,))[0] == "PASS", "%s: %s" % (n, r.get(n)), bad)
    ok("3D" in r.get("gpsinit", ("", ""))[1] and "KO02MF" in r["gpsinit"][1], "gpsinit text: %s" % (r.get("gpsinit"),), bad)
    ok(b.gpio.driven(11, 1) != 1, "GPSPWS left on after gpsinit", bad)
    r2 = s.run_test("gps"); ok(r2[0] == "PASS" and "13196" in r2[1], "old test gps: %s" % (r2,), bad)
    t = s.cmd("list"); ok(re.search(r"gpsparse\s+m_gps", t) and re.search(r"\] gps\s+radio", t), "list: %s" % t[-400:], bad)
    t = s.cmd("watch gps", keys=("$GPGGA", b"x")); ok("watch gps ended" in t, "watch gps: %s" % t[-200:], bad)
    t = s.cmd("help"); ok("gps " in t, "help lacks the gps command", bad)
    t = s.cmd("gps"); ok("gps on" in t and "gps log" in t, "usage: %s" % t[-300:], bad)
    t = s.cmd("gps bogus"); ok("gps on" in t, "unknown subcommand: %s" % t[-200:], bad)
    b.gps.present = False
    r3 = s.run_test("gpsinit"); ok(r3[0] == "FAIL" and "silent" in r3[1], "gpsinit without a module: %s" % (r3,), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=r)


@test
def t_selftest_noauto():
    """`run all` does not contain the m_gps tests (the result table of the other suites stays as it was)"""
    s = Session(flags=3); bad = []
    t = s.cmd("list")
    for n in ("gpsparse", "gpsloc", "gpsinit"):
        ok(re.search(r"\] %s\s+m_gps\s+-" % n, t), "%s not listed as not run" % n, bad)
    t = s.cmd("run all", insns=20_000_000_000)
    r = Session.results(t)
    ok(not any(n in r for n in ("gpsparse", "gpsloc", "gpsinit")), "m_gps tests ran in run all: %s" % [n for n in r if n.startswith("gps")], bad)
    ok(r.get("gps", (None,))[0] == "PASS", "gps in run all: %s" % (r.get("gps"),), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, n=len(r))


@test
def t_driver():
    """`gps on`: the stock command sequence in the stock order, live fix from the receiver, `gps off` = @GSTP, @BUP, supply off"""
    s = Session(flags=3); bad = []; b = s.board
    t = s.cmd("gps on")
    c = cmds(b)
    ok(c[:8] == STOCK_INIT, "init sequence: %s" % c, bad)
    ok(len(c) == 12 and re.match(r"GTIM 2026 1 1 0 0 \d+$", c[8]) and c[9:] == ["PSPM 0x1", "GNS 0x09", "GSP"], "second half: %s" % c[8:], bad)
    ok("version 13196" in t and "hot" in t, "gps on text: %s" % t[-300:], bad)
    ok(b.gpio.driven(11, 1) == 1 and b.gpio.driven(11, 2) == 1 and b.gpio.driven(11, 0) == 1, "supply / reset / PSC pins", bad)
    s.run_for(3.2)
    st = status(s)
    ok("running" in st.get("driver", "") and "13196" in st["driver"] and "sys 0x09" in st["driver"] and "rate 1000 ms" in st["driver"], "driver line: %r" % st.get("driver"), bad)
    ok("3D" in st["fix"] and "used 9" in st["fix"] and "view 9" in st["fix"], "fix: %r" % st["fix"], bad)
    ok("lat 52.229700 N" in st["pos"] and "lon 21.012200 E" in st["pos"] and "alt 110.0 m" in st["pos"] and "loc KO02MF" in st["pos"], "pos: %r" % st["pos"], bad)
    mt = re.search(r"utc 2026-01-01 00:00:(\d\d)", st["time"])
    ok(mt and "valid" in st["time"] and "not valid" not in st["time"], "time: %r" % st["time"], bad)
    mt = re.search(r"(\d+) ok, (\d+) bad checksum, (\d+) malformed, (\d+) overrun", st["count"])
    ok(mt and int(mt.group(1)) >= 18 and mt.group(2, 3, 4) == ("0", "0", "0"), "counters: %r" % st["count"], bad)
    # raw command, version, constellation and rate changes in the stock order (stop, set, start)
    t = s.cmd("gps raw GVI"); ok("13196,0" in t and "Done" in t, "gps raw: %s" % t[-200:], bad)
    n0 = len(b.events); t = s.cmd("gps sys gps glo qzss")
    ok(cmds(b, n0) == ["GSTP", "GNS 0x0B", "GSP"] and "0x0B" in t, "gps sys: %s / %s" % (cmds(b, n0), t[-200:]), bad)
    n0 = len(b.events); t = s.cmd("gps sys 0x6f")
    ok(cmds(b, n0) == ["GSTP", "GNS 0x6F", "GSP"], "gps sys 0x6f: %s" % cmds(b, n0), bad)
    t = s.cmd("gps sys 0"); ok("refused" in t or "usage" in t, "gps sys 0: %s" % t[-100:], bad)
    n0 = len(b.events); t = s.cmd("gps rate 2000")
    ok(cmds(b, n0) == ["GSTP", "GSOP 1 2000 0", "GSP"], "gps rate: %s" % cmds(b, n0), bad)
    for v in ("50", "11000"):
        t = s.cmd("gps rate " + v); ok("refused" in t or "usage" in t, "gps rate %s: %s" % (v, t[-100:]), bad)
    n0 = len(b.events); s.cmd("gps stop"); ok(cmds(b, n0) == ["GSTP"], "gps stop: %s" % cmds(b, n0), bad)
    st = status(s); ok("stopped" in st["driver"] and "sys 0x6f" in st["driver"] and "rate 2000 ms" in st["driver"], "after stop: %r" % st["driver"], bad)
    for kind, want in (("cold", "GCD"), ("warm", "GSW"), ("hot", "GSP")):
        n0 = len(b.events); t = s.cmd("gps start " + kind)
        ok(cmds(b, n0) == [want], "gps start %s: %s" % (kind, cmds(b, n0)), bad)
        s.cmd("gps stop")
    n0 = len(b.events); t = s.cmd("gps time"); c = cmds(b, n0)
    ok(len(c) == 1 and re.match(r"GTIM 2026 1 1 0 0 \d+$", c[0]), "gps time: %s" % c, bad)
    n0 = len(b.events); t = s.cmd("gps off")
    ok(cmds(b, n0) == ["GSTP", "BUP"], "gps off: %s" % cmds(b, n0), bad)
    ok(b.gpio.driven(11, 1) != 1 and b.gpio.driven(11, 2) != 1 and b.gpio.driven(4, 14) != "alt", "pins after gps off", bad)
    st = status(s); ok(st["driver"].startswith("off"), "driver after off: %r" % st["driver"], bad)
    n0 = len(b.events); t = s.cmd("gps on cold"); c = cmds(b, n0)
    ok(c[-1] == "GCD" and "GNS 0x6F" in c and "GSOP 1 2000 0" in c, "gps on cold keeps the settings: %s" % c, bad)
    s.cmd("gps off")
    for line in ("gps raw GVI", "gps stop", "gps start", "gps time"):
        t = s.cmd(line); ok("not on" in t, "%s with the driver off: %s" % (line, t[-100:]), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_absent():
    """no receiver: `gps on` ends within its bound with "silent", pins off; a module that stops answering later is noticed"""
    s = Session(flags=3); bad = []; b = s.board
    b.gps.present = False
    t0 = s.m.t(); t = s.cmd("gps on"); dt = s.m.t() - t0
    ok("silent" in t and dt < 5.0, "gps on without a module: %.1f s %s" % (dt, t[-200:]), bad)
    ok(b.gpio.driven(11, 1) != 1 and b.gpio.driven(4, 14) != "alt", "pins after the failed start", bad)
    st = status(s); ok(st["driver"].startswith("off") and "silent" in st["driver"], "status: %r" % st["driver"], bad)
    b.gps.present = True
    t = s.cmd("gps on"); ok("version 13196" in t, "second start with the module present: %s" % t[-200:], bad)
    s.run_for(2.2)
    b.gps.present = False; s.run_for(6.0)
    st = status(s)
    ok("no data" in st["driver"], "receiver went silent: %r" % st["driver"], bad)
    ok("not valid" in st["time"] and st["fix"].startswith("none"), "stale fix kept: %r %r" % (st["fix"], st["time"]), bad)
    s.cmd("gps off")
    bad += s.problems()
    return dict(passed=not bad, bad=bad, secs_absent=round(dt, 2))


@test
def t_takeover():
    """the old test `gps`, `watch gps` and `run radio` take the receiver away from the driver without confusion"""
    s = Session(flags=3); bad = []; b = s.board
    s.cmd("gps on"); s.run_for(1.5)
    r = s.run_test("gps"); ok(r[0] == "PASS", "run gps while the driver is on: %s" % (r,), bad)
    st = status(s); ok(st["driver"].startswith("off") and "taken" in st["driver"], "driver after run gps: %r" % st["driver"], bad)
    t = s.cmd("gps on"); s.run_for(2.2)
    ok("3D" in status(s)["fix"], "driver on again", bad)
    t = s.cmd("watch gps", keys=("$GPGGA", b"x")); ok("watch gps ended" in t, "watch gps: %s" % t[-200:], bad)
    ok(status(s)["driver"].startswith("off"), "driver after watch gps", bad)
    # group radio and `run all` contain the old test as well
    s.cmd("gps on"); s.run_for(1.2)
    t = s.cmd("run radio"); r = Session.results(t)
    ok(r.get("gps", (None,))[0] == "PASS" and r.get("wlan", (None,))[0] == "PASS", "run radio with the driver on: %s" % (r,), bad)
    ok(status(s)["driver"].startswith("off") and b.gpio.driven(11, 1) != 1, "driver / supply after run radio", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


def rtc_epoch(b):
    return b.rtc.epoch + int(b.t() - b.rtc.t0)


@test
def t_rtc():
    """RTC from GPS time: validity rule (fix + plausible date + two consecutive epochs + fresh), UTC and offset, only time registers written"""
    s = Session(flags=3); bad = []; b = s.board
    b.rtc.epoch = calendar.timegm((2025, 6, 1, 3, 4, 5)); w0 = len(b.rtc.writes)
    # ---- the rule, on fed sentences (driver off) ----
    t = s.cmd("gps rtc set"); ok("refused" in t and "no time" in t, "nothing received: %s" % t[-120:], bad)
    feed(s, RMC); t = s.cmd("gps rtc set"); ok("refused" in t and "one" in t, "a single RMC: %s" % t[-120:], bad)
    feed(s, RMC2); st = status(s); ok("valid" in st["time"] and "not valid" not in st["time"], "two consecutive RMC: %r" % st["time"], bad)
    s.cmd("gps reset")
    feed(s, "GPRMC,123519.00,V,,,,,,,010126,,,N"); feed(s, "GPRMC,123520.00,V,,,,,,,010126,,,N")
    t = s.cmd("gps rtc set"); ok("refused" in t and "fix" in t, "status V: %s" % t[-120:], bad)
    s.cmd("gps reset")
    feed(s, "GPRMC,123519.00,A,5213.7820,N,02100.7320,E,0,0,060180,,,A"); feed(s, "GPRMC,123520.00,A,5213.7820,N,02100.7320,E,0,0,060180,,,A")
    t = s.cmd("gps rtc set"); ok("refused" in t and "date" in t, "date 2080/1980: %s" % t[-120:], bad)
    s.cmd("gps reset")
    feed(s, "GPRMC,123519.00,A,5213.7820,N,02100.7320,E,0,0,220819,,,A"); feed(s, "GPRMC,123520.00,A,5213.7820,N,02100.7320,E,0,0,220819,,,A")
    t = s.cmd("gps rtc set"); ok("refused" in t and "date" in t, "date before the firmware (week rollover): %s" % t[-120:], bad)
    s.cmd("gps reset")
    feed(s, RMC); feed(s, "GPRMC,123619.00,A,5213.7820,N,02100.7320,E,0,0,010126,,,A")
    t = s.cmd("gps rtc set"); ok("refused" in t, "epochs a minute apart: %s" % t[-120:], bad)
    s.cmd("gps reset")
    feed(s, RMC); feed(s, RMC2); s.run_for(4.0)
    t = s.cmd("gps rtc set"); ok("refused" in t and "old" in t, "stale time: %s" % t[-120:], bad)
    ok(len(b.rtc.writes) == w0, "RTC written although every attempt was refused: %s" % b.rtc.writes[w0:], bad)
    # ---- live: the receiver model sends 2026-01-01 00:00:xx, the RTC says 2025-06-01 ----
    s.cmd("gps on"); s.run_for(3.3)
    t = s.cmd("gps rtc"); ok("rtc 2025-06-01 03:04" in t and "gps 2026-01-01 00:00" in t and "valid" in t, "gps rtc: %s" % t[-200:], bad)
    t = s.cmd("gps rtc set")
    gps_now = b.gps.epoch + int(b.t())
    ok("set to 2026-01-01 00:00" in t, "gps rtc set: %s" % t[-200:], bad)
    ok(abs(rtc_epoch(b) - gps_now) <= 1, "RTC %d vs receiver %d" % (rtc_epoch(b), gps_now), bad)
    regs = sorted(set(r for r, v in b.rtc.writes[w0:]))
    ok(regs == [0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x20], "registers written: %s" % [hex(r) for r in regs], bad)
    ok(b.rtc.regs[0x13] == 1 << 4, "weekday register %02x (2026-01-01 is a Thursday = bit 4)" % b.rtc.regs[0x13], bad)
    ok(b.rtc.regs[0x20] in (0xAA, 0xCC), "source tag %02x" % b.rtc.regs[0x20], bad)
    r = s.run_test("rtc"); ok(r[0] == "PASS" and "2026-01-01 00:00" in r[1], "test rtc afterwards: %s" % (r,), bad)
    # ---- offset: the stock firmware keeps local time in the RTC ----
    t = s.cmd("gps tz 120"); ok("+120" in t, "gps tz: %s" % t[-100:], bad)
    s.run_for(1.2); t = s.cmd("gps rtc set")
    ok("set to 2026-01-01 02:00" in t and abs(rtc_epoch(b) - (b.gps.epoch + int(b.t()) + 7200)) <= 1, "offset +120: %s" % t[-150:], bad)
    t = s.cmd("gps tz -90"); s.run_for(1.2); t = s.cmd("gps rtc set")
    ok("set to 2025-12-31 22:30" in t and abs(rtc_epoch(b) - (b.gps.epoch + int(b.t()) - 5400)) <= 1, "offset -90 over midnight and the year: %s" % t[-150:], bad)
    ok(b.rtc.regs[0x13] == 1 << 3, "weekday register %02x (2025-12-31 is a Wednesday = bit 3)" % b.rtc.regs[0x13], bad)
    t = s.cmd("gps tz 900"); ok("range" in t or "usage" in t, "gps tz 900: %s" % t[-100:], bad)
    s.cmd("gps tz 0")
    # ---- automatic: once valid, the RTC follows; a wrong RTC is corrected at the next check ----
    t = s.cmd("gps rtc auto on"); s.run_for(2.5)
    ok(abs(rtc_epoch(b) - (b.gps.epoch + int(b.t()))) <= 1, "auto: RTC %d receiver %d" % (rtc_epoch(b), b.gps.epoch + int(b.t())), bad)
    n1 = len(b.rtc.writes); s.run_for(5.0)
    ok(len(b.rtc.writes) == n1, "auto wrote again although the RTC agrees (%d writes)" % (len(b.rtc.writes) - n1), bad)
    b.gps.fix = False; s.run_for(3.0); b.rtc.epoch -= 3600; n1 = len(b.rtc.writes); s.run_for(70.0)
    ok(len(b.rtc.writes) == n1, "auto wrote without a fix", bad)
    t = s.cmd("gps rtc set"); ok("refused" in t, "set without a fix: %s" % t[-120:], bad)
    s.cmd("gps rtc auto off"); s.cmd("gps off")
    b.rtc.present = False
    feed(s, RMC); feed(s, RMC2); t = s.cmd("gps rtc set"); ok("RTC" in t and ("no ACK" in t or "NACK" in t or "error" in t), "RTC absent: %s" % t[-150:], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_rtc_auto_fix():
    """automatic RTC correction of a wrong clock while the fix is good (checked once a minute)"""
    s = Session(flags=3); bad = []; b = s.board
    b.rtc.epoch -= 500
    s.cmd("gps on"); s.cmd("gps rtc auto on"); s.run_for(3.5)
    ok(abs(rtc_epoch(b) - (b.gps.epoch + int(b.t()))) <= 1, "first setting: RTC %d s off" % (rtc_epoch(b) - (b.gps.epoch + int(b.t()))), bad)
    b.rtc.epoch += 137; s.run_for(64.0)
    ok(abs(rtc_epoch(b) - (b.gps.epoch + int(b.t()))) <= 1, "RTC moved by 137 s was not corrected within a minute: %d" % (rtc_epoch(b) - (b.gps.epoch + int(b.t()))), bad)
    st = status(s); ok("auto on" in st.get("rtc", "") and "set 2" in st["rtc"], "status rtc: %r" % st.get("rtc"), bad)
    s.cmd("gps off")
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


def rich_second(g):
    """a moving multi-constellation receiver (GN talker, GPS + GLONASS + Galileo), replaces Gps.second"""
    def second(t):
        tm = time.gmtime(g.epoch + int(t))
        hms = "%02d%02d%02d.00" % (tm.tm_hour, tm.tm_min, tm.tm_sec); dmy = "%02d%02d%02d" % (tm.tm_mday, tm.tm_mon, tm.tm_year % 100)
        lat = 52.2297 + 0.0001 * int(t)
        la = "%02d%07.4f" % (int(lat), (lat - int(lat)) * 60)
        out = [("GNGGA,%s,%s,N,02100.7320,E,1,11,0.8,%.1f,M,34.1,M,," % (hms, la, 110.0 + int(t))),
               "GNGSA,A,3,02,05,07,09,13,,,,,,,,1.4,0.8,1.1,1", "GNGSA,A,3,65,66,72,74,,,,,,,,,1.4,0.8,1.1,2", "GNGSA,A,3,03,11,,,,,,,,,,,1.4,0.8,1.1,3",
               "GPGSV,2,1,07,02,15,000,32,05,22,037,37,07,29,074,42,09,36,111,32", "GPGSV,2,2,07,13,43,148,47,30,05,300,12,31,02,010,",
               "GLGSV,2,1,05,65,40,100,30,66,50,120,35,72,10,200,25,74,35,310,28", "GLGSV,2,2,05,75,03,010,",
               "GAGSV,1,1,03,03,60,090,40,11,30,180,38,12,08,270,",
               "GNRMC,%s,A,%s,N,02100.7320,E,12.5,271.3,%s,,,A,V" % (hms, la, dmy), "GNVTG,271.3,T,,M,12.5,N,23.2,K,A",
               "GNZDA,%s,%02d,%02d,%04d,00,00" % (hms, tm.tm_mday, tm.tm_mon, tm.tm_year)]
        return ("".join(nm(x) + "\r\n" for x in out)).encode()
    return second


@test
def t_page():
    """LCD page GPS: starts the receiver by itself, shows fix / position / locator / altitude / speed / UTC / satellites with bars, stops it when left"""
    s = Session(flags=3); bad = []; b = s.board
    def row(i): return s.m.mem(s.syms["gpg_text"] + 41 * i, 41).split(b"\0")[0].decode()
    def rows(): return [row(i) for i in range(13)]
    def find(word): return next((x for x in rows() if word in x), "")
    def bars(): return list(s.m.mem(s.syms["gpg_bar"], 20))
    ok(b.gpio.driven(11, 1) != 1, "receiver on before the page", bad)
    t = s.cmd("gps page"); s.run_for(3.6)
    gp = s.u32("ui_page")
    ok(gp == s.u32("n_tests") // 13 + 3 or gp > 0, "page index %d" % gp, bad)
    ok(b.gpio.driven(11, 1) == 1, "the page did not start the receiver", bad)
    ok("3D" in row(0) and "FIX" in row(0), "title row: %r" % row(0), bad)
    ok("2026-01-01 00:00:" in find("UTC") and "valid" in find("UTC"), "UTC row: %r" % find("UTC"), bad)
    ok("52.229700 N" in find("Lat") and "21.012200 E" in find("Lat"), "position row: %r" % find("Lat"), bad)
    ok("KO02MF" in find("Loc") and "110.0 m" in find("Loc"), "locator / altitude row: %r" % find("Loc"), bad)
    ok("0.0 kn" in find("Spd") and "0.0 km/h" in find("Spd"), "speed row: %r" % find("Spd"), bad)
    ok("9 used" in find("Sat") and "9 in view" in find("Sat") and "HDOP 0.9" in find("Sat"), "satellite row: %r" % find("Sat"), bad)
    bz = bars(); ok(sum(1 for x in bz if x) == 9 and max(bz) <= 48, "signal bars: %s" % bz, bad)
    ok("02" in row(11) and "31" in row(11), "PRN row: %r" % row(11), bad)
    w, h, fb = b.framebuffer(s.m.mem)
    green = sum(1 for y in range(144, 192) for x in range(0, 480, 3) if fb[y][x][1] > 150 and fb[y][x][0] < 100 and fb[y][x][2] < 100)
    ok(green > 200, "no green bars in the frame buffer (%d green samples)" % green, bad)
    rig.ub.write_png(os.path.join(OUT, "m_gps_page.png"), w, h, fb)
    # a console command does not stop the page; the status line of the console agrees with the page
    st = status(s); ok("running" in st["driver"] and "KO02MF" in st["pos"], "status while the page is shown: %r" % st["driver"], bad)
    # movement + several systems
    b.gps.second = rich_second(b.gps); s.run_for(3.3)
    ok("12.5 kn" in find("Spd") and "23.2 km/h" in find("Spd") and "271.3" in find("Spd"), "moving: %r" % find("Spd"), bad)
    ok("11 used" in find("Sat") and "15 in view" in find("Sat"), "multi-system: %r" % find("Sat"), bad)
    bz = bars(); ok(sum(1 for x in bz if x) == 12 and bz[0] > 0, "bars multi-system: %s" % bz, bad)      # 15 in view, 3 without a signal value
    ok("G" in row(12) and "R" in row(12) and "E" in row(12), "system letter row: %r" % row(12), bad)
    w, h, fb = b.framebuffer(s.m.mem); rig.ub.write_png(os.path.join(OUT, "m_gps_page_multi.png"), w, h, fb)
    # fix lost
    del b.gps.second; b.gps.fix = False; s.run_for(3.3)
    ok("NO FIX" in row(0), "title without a fix: %r" % row(0), bad)
    ok("--" in find("Lat") and "--" in find("Loc"), "position without a fix: %r / %r" % (find("Lat"), find("Loc")), bad)
    ok("0 used" in find("Sat"), "satellites without a fix: %r" % find("Sat"), bad)
    w, h, fb = b.framebuffer(s.m.mem); rig.ub.write_png(os.path.join(OUT, "m_gps_page_nofix.png"), w, h, fb)
    b.gps.fix = True
    # the old test takes the receiver; the page gets it back
    r = s.run_test("gps"); ok(r[0] == "PASS", "run gps with the page shown: %s" % (r,), bad)
    s.run_for(3.5); ok("3D" in row(0) and b.gpio.driven(11, 1) == 1, "page after run gps: %r" % row(0), bad)
    # `gps off` is obeyed while the page is shown (no restart behind the user's back); `gps on` brings it back
    s.cmd("gps off"); s.run_for(3.0)
    ok(b.gpio.driven(11, 1) != 1 and "off" in row(0), "gps off with the page shown: %r" % row(0), bad)
    s.cmd("gps page"); s.cmd("page"); s.cmd("gps page"); s.run_for(3.0)          # page entered again: started again
    ok(b.gpio.driven(11, 1) == 1 and "3D" in row(0), "page entered again: %r" % row(0), bad)
    # leaving the page stops a receiver the page started
    n0 = len(b.events); s.cmd("page"); s.run_for(0.5)
    ok(s.u32("ui_page") != gp and b.gpio.driven(11, 1) != 1, "receiver still on after leaving the page", bad)
    ok(cmds(b, n0) == ["GSTP", "BUP"], "shutdown when the page is left: %s" % cmds(b, n0), bad)
    # ... but not one that was started from the console
    s.cmd("gps on"); s.cmd("gps page"); s.run_for(1.5); s.cmd("page"); s.run_for(0.5)
    ok(b.gpio.driven(11, 1) == 1, "leaving the page stopped a receiver started from the console", bad)
    s.cmd("gps off")
    # every page is still reachable with NEXT PAGE and the count in the title is right
    seen = set()
    for i in range(12):
        s.cmd("page"); seen.add(s.u32("ui_page"))
    ok(gp in seen and 0 in seen and len(seen) == gp + 1, "pages reached by NEXT PAGE: %s (GPS page %d)" % (sorted(seen), gp), bad)
    # no receiver: the page says so and does not hang
    b.gps.present = False
    s.cmd("gps page"); s.run_for(4.0)
    ok("silent" in " ".join(rows()) or "no receiver" in " ".join(rows()), "page without a receiver: %s" % rows()[:3], bad)
    t = s.cmd("ver"); ok("open705" in t, "console dead on the page without a receiver", bad)
    s.cmd("page 1")
    bad += s.problems()
    return dict(passed=not bad, bad=bad, rows=[x for x in rows() if x])


def gpx_points(data):
    root = ET.fromstring(data.decode())
    ns = {"g": "http://www.topografix.com/GPX/1/1"}
    return [(float(p.get("lat")), float(p.get("lon")), float(p.find("g:ele", ns).text), p.find("g:time", ns).text) for p in root.findall(".//g:trkpt", ns)]


@test
def t_log():
    """track log on the SD card: GPX that is well-formed at any moment, interval, NMEA log, no card, card removed"""
    import testlib
    s = Session(flags=3); bad = []; b = s.board
    t = s.cmd("gps log on gpx"); ok("not on" in t or "refused" in t, "log without the receiver: %s" % t[-100:], bad)
    b.gps.second = rich_second(b.gps)
    s.cmd("gps on"); s.run_for(2.4)
    t = s.cmd("gps log on gpx"); mt = re.search(r"(/GPS/\S+\.GPX)", t)
    ok(mt is not None, "gps log on: %s" % t[-150:], bad)
    name = mt.group(1) if mt else "/GPS/none"
    ok(re.match(r"/GPS/20260101_0000\d\d\.GPX$", name), "file name %s" % name, bad)
    s.run_for(6.3)
    mid = testlib.sd_read(s.card.img, name.lstrip("/"))
    try: pts = gpx_points(mid)
    except Exception as e: pts = []; bad.append("GPX not well-formed while logging: %s / %r" % (e, mid[-200:] if mid else None))
    ok(len(pts) >= 4, "points while logging: %d" % len(pts), bad)
    st = status(s); ok("gpx" in st.get("log", "") and re.search(r"(\d+) points", st["log"]), "status log: %r" % st.get("log"), bad)
    s.run_for(3.0); t = s.cmd("gps log off"); ok("closed" in t, "gps log off: %s" % t[-100:], bad)
    data = testlib.sd_read(s.card.img, name.lstrip("/"))
    try: pts = gpx_points(data)
    except Exception as e: pts = []; bad.append("GPX not well-formed: %s" % e)
    ok(8 <= len(pts) <= 11, "points: %d" % len(pts), bad)
    if pts:
        ok(abs(pts[0][0] - 52.2297) < 0.002 and abs(pts[0][1] - 21.0122) < 1e-6, "first point %s" % (pts[0],), bad)
        ok(all(b_[0] > a[0] for a, b_ in zip(pts, pts[1:])), "latitude does not move north: %s" % [p[0] for p in pts], bad)
        ok(all(re.match(r"2026-01-01T00:00:\d\dZ$", p[3]) for p in pts), "time stamps: %s" % [p[3] for p in pts][:3], bad)
        secs = [int(p[3][17:19]) for p in pts]; ok(all(y - x == 1 for x, y in zip(secs, secs[1:])), "one point a second: %s" % secs, bad)
        ok(abs(pts[1][2] - pts[0][2] - 1.0) < 0.01, "elevation: %s" % [p[2] for p in pts][:3], bad)
    ok(b"<sat>11</sat>" in data and b"<hdop>0.8</hdop>" in data and b"<fix>3d</fix>" in data, "sat / hdop / fix elements: %r" % data[300:520], bad)
    # interval 3 s
    t = s.cmd("gps log on gpx 3"); name2 = re.search(r"(/GPS/\S+\.GPX)", t).group(1); s.run_for(10.5); s.cmd("gps log off")
    pts = gpx_points(testlib.sd_read(s.card.img, name2.lstrip("/")))
    secs = [int(p[3][17:19]) for p in pts]
    ok(3 <= len(pts) <= 4 and all(y - x == 3 for x, y in zip(secs, secs[1:])) and name2 != name, "interval 3 s: %s %s" % (name2, secs), bad)
    # NMEA log
    t = s.cmd("gps log on nmea"); name3 = re.search(r"(/GPS/\S+\.NMEA?)", t); ok(name3 is not None, "gps log on nmea: %s" % t[-120:], bad)
    s.run_for(4.3); s.cmd("gps log off")
    raw = testlib.sd_read(s.card.img, name3.group(1).lstrip("/")) if name3 else b""
    lines = raw.decode(errors="replace").split("\r\n")[:-1] if raw else []
    good = [l for l in lines if l.startswith("$") and "*" in l and nm(l[1:l.index("*")]) == l]
    ok(len(lines) >= 36 and len(good) == len(lines) and any(l.startswith("$GNRMC") for l in lines) and any(l.startswith("$GLGSV") for l in lines),
       "NMEA log: %d lines, %d good" % (len(lines), len(good)), bad)
    # without a fix nothing is added to a GPX track
    b.gps.fix = False; del b.gps.second; s.run_for(2.5)
    t = s.cmd("gps log on gpx"); name4 = re.search(r"(/GPS/\S+\.GPX)", t).group(1); s.run_for(4.0); s.cmd("gps log off")
    ok(gpx_points(testlib.sd_read(s.card.img, name4.lstrip("/"))) == [], "points without a fix", bad)
    b.gps.fix = True; s.run_for(2.5)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck %s" % (testlib.sd_fsck(s.card.img),), bad)
    # the other SD users still work, the card is taken out while a log is open
    r = s.run_test("sd"); ok(r[0] == "PASS", "run sd: %s" % (r,), bad)
    t = s.cmd("gps log on gpx"); s.run_for(3.0)
    s.sd_remove(); s.run_for(4.0)
    st = status(s); ok("off" in st["log"] and ("card" in st["log"] or "error" in st["log"]), "log after the card was removed: %r" % st["log"], bad)
    t = s.cmd("gps log on gpx"); ok("no card" in t or "refused" in t, "log on without a card: %s" % t[-120:], bad)
    t = s.cmd("ver"); ok("open705" in t, "console after the card was removed", bad)
    s.cmd("gps off")
    bad += s.problems()
    return dict(passed=not bad, bad=bad, files=[name, name2])


@test
def t_psave():
    """power save as the stock firmware does it: receiver stopped (@GSTP, @BUP), supply off for the sleep time, hot start again"""
    s = Session(flags=3); bad = []; b = s.board
    s.cmd("gps on"); t = s.cmd("gps psave 3 4")
    ok("3 s" in t and "4 s" in t, "gps psave: %s" % t[-120:], bad)
    n0 = len(b.events); seen = []
    for i in range(30):
        s.run_for(0.5); seen.append(1 if b.gpio.driven(11, 1) == 1 else 0)
    c = cmds(b, n0)
    ok("".join(map(str, seen)).count("10") >= 2 and "".join(map(str, seen)).count("01") >= 1, "supply over 15 s: %s" % "".join(map(str, seen)), bad)
    ok(c[:2] == ["GSTP", "BUP"] and "GSP" in c and "GCD" not in c and c.count("BUP") >= 2, "commands: %s" % c, bad)
    st = status(s); ok("psave 3 s on / 4 s off" in st["driver"], "status: %r" % st["driver"], bad)
    # a wake-up that fails (receiver does not answer) is tried again after the next sleep time
    b.gps.present = False; s.run_for(16.0); b.gps.present = True; s.run_for(9.0)
    ok(b.gpio.driven(11, 1) == 1 or "sleeping" in status(s)["driver"], "power save cycle ended after a failed wake-up: %r" % status(s)["driver"], bad)
    s.cmd("gps psave off"); s.run_for(6.0)
    st = status(s); ok("running" in st["driver"] and "psave off" in st["driver"] and b.gpio.driven(11, 1) == 1, "after psave off: %r" % st["driver"], bad)
    for arg in ("stock 1", "stock 8"):
        t = s.cmd("gps psave " + arg); ok("300 s" in t and ("%d s" % (60 * int(arg[-1]))) in t, "gps psave %s: %s" % (arg, t[-120:]), bad)
    t = s.cmd("gps psave 0 5"); ok("usage" in t or "range" in t, "gps psave 0 5: %s" % t[-100:], bad)
    s.cmd("gps psave off"); s.cmd("gps off")
    bad += s.problems()
    return dict(passed=not bad, bad=bad, supply="".join(map(str, seen)))


@test
def t_robust():
    """noise on the line: binary bytes, over-long lines, wrong checksums, an error reply; the driver keeps its state and keeps running"""
    s = Session(flags=3); bad = []; b = s.board
    s.cmd("gps on"); s.run_for(2.3)
    u = b.scif2
    u.feed(bytes(range(128, 256)) + b"\r\n" + b"$GPGGA,000000.00,0000.0000,N,00000.0000,E,1,04,1.0,0.0,M,0.0,M,,*00\r\n" + b"$" + b"X" * 400 + b"\r\n" + b"$GPRMC\r\n\r\n\r\n$$$*\r\n")
    s.run_for(3.5)
    st = status(s); mt = re.search(r"(\d+) ok, (\d+) bad checksum, (\d+) malformed, (\d+) overrun", st["count"])
    ok(mt and int(mt.group(2)) >= 1 and int(mt.group(3)) >= 2, "counters after the noise: %r" % st["count"], bad)
    ok("3D" in st["fix"] and "lat 52.229700 N" in st["pos"] and "running" in st["driver"], "state after the noise: %r %r" % (st["fix"], st["pos"]), bad)
    # an error answer (Sony format "[CMD] Err -n") and no answer at all
    orig = b.gps.rx_from_cpu
    def err(byte, buf=bytearray()):
        if byte in (13, 10):
            if buf: u.feed(b"[XYZ] Err -22\r\n")
            buf.clear()
        else: buf.append(byte)
    b.gps.rx_from_cpu = err
    t = s.cmd("gps raw XYZ 1"); ok("Err -22" in t and "error" in t, "error reply: %s" % t[-150:], bad)
    b.gps.rx_from_cpu = lambda byte: None
    t0 = s.m.t(); t = s.cmd("gps raw XYZ 2"); ok("no reply" in t and s.m.t() - t0 < 3.0, "no reply: %s" % t[-150:], bad)
    b.gps.rx_from_cpu = orig
    # impolite sender (as real hardware: a byte that does not fit is lost) while the console is busy: counted as overrun, no hang
    s.h.write(b"report\r")
    u.feed((nm("GPGGA,000000.00,5213.7820,N,02100.7320,E,1,08,0.9,110.4,M,34.1,M,,") + "\r\n").encode() * 40, polite=False)
    s._until("=DONE", 2_000_000_000, 2000); s._until("diag> ", 20_000_000, 2000); s.run_for(2.5)
    st = status(s); ok("running" in st["driver"], "driver after a burst: %r" % st["driver"], bad)
    t = s.cmd("gps feed " + "A" * 110); ok("rejected" in t or "unknown" in t or "=DONE" in t, "over-long console line", bad)
    s.cmd("gps off")
    bad += s.problems()
    return dict(passed=not bad, bad=bad, count=st["count"])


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
        print("%s m_gps/%-16s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL m_gps: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
