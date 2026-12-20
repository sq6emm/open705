#!/usr/bin/env python3
"""Emulation tests of the GNSS data of the product firmware for the GPS screen (20261220: main/firmware/rtcore/gps_inc.c - the parser
main/diag/m_gps_nmea.c, the hold of the screen, MSG_GNSS / EV_GNSS, api_gnss_get / api_gnss_sats, the systems setting gpssys, time to first
fix; console `gps`): suite `fw-gnss`.

    scripts/dk.sh t-fw-gnss python3 -u emu/fw/test_fw_gnss.py [test ...]

The receiver: IC181 GSU-141A (service manual p.78) on SCIF2; the emulator's model (emu/diag/models/gps.py) answers the start-up commands
and plays emu/fw/fixtures/gnss_multi.nmea (emu/fw/gnssgen.py: NMEA 4.10 / 4.11 of a GPS + GLONASS + Galileo + BeiDou + QZSS receiver -
searching for 4 s, then a 3D fix; a wrong checksum at seconds 9 and 21, a lost GLGSV message at second 13).
Cases:
  sky       gpson=1: in view per system GPS 9 + SBAS 1, GLONASS 7, Galileo 5, BeiDou 6, QZSS 2 = 30; used (GSA) 7 / 5 / 3 / 4 / 1 = 20;
            3D, HDOP 0.82 PDOP 1.41 VDOP 1.15, 51.1079 N 17.0385 E, JO81mc, 121.4 m, 10.8 km/h, 75.3 deg, the date; satellites with
            elevation / azimuth / SNR / used (console `gps sats`); TTFF about the fixture's 4 s + the start-up; bad checksums counted
  robust    the lost GLGSV message keeps the GLONASS list (7 at seconds 13 / 14), the refused RMC changes nothing
  hold      gpson=0 + MSG_GNSS hold (the screen open): the receiver runs, NO UTC offer (gpson=0 = not a time source); release: off again
  gpssys    gpssys=gps+glo (stored): @GNS 0x0B at the next start, while running: @GSTP, @GNS 0x0B, @GSP (the stock order of a setting
            change, M_GPS.md); default 0x09 (GPS + QZSS, the stock value); a bad value ERANGE"""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag"))
import test_fw_boot as tb
import rxrig
import fwrig as F

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok

GNSS, EV_GNSS = 0x0406, 0x802D
OP_RELEASE, OP_HOLD, OP_GET = 0, 1, 4
F.PAYLOAD[GNSS] = 4
FIXTURE = os.path.join(HERE, "fixtures", "gnss_multi.nmea")
# struct o705_gnss (o705api.h)
GN = struct.Struct("<BBBB8B8BHHHiiiHHHBBBBBBB8sIIIIB3x")
GN_NAMES = ("state", "fix", "used", "view") + tuple("view%d" % i for i in range(8)) + tuple("used%d" % i for i in range(8)) + \
           ("hdop", "pdop", "vdop", "lat", "lon", "alt_dm", "kmh10", "course10", "year", "mon", "day", "hh", "mm", "ss", "flags", "gns",
            "loc", "ttff_ms", "on_ms", "ok", "cksum", "held")
GS_GPS, GS_SBAS, GS_GLO, GS_GAL, GS_BDS, GS_QZS = range(6)
G_OFF, G_START, G_NODATA, G_SEARCH, G_FIX = range(5)


def gnss(p, op):
    st, d, ans = p.call(GNSS, F.u8(op), t=0.02)
    ev = [a for a in ans if a[0] == EV_GNSS]
    g = dict(zip(GN_NAMES, GN.unpack(ev[-1][2][:GN.size]))) if ev else None
    if g: g["loc"] = g["loc"].split(b"\0")[0].decode()
    return st, g


def put(p, k, v): return p.call(F.SETTINGS_PUT, F.setting("%s=%s" % (k, v)), t=0.05)[0]
def get(p, k):
    st, d, ans = p.call(F.SETTINGS_GET, F.setting(k))
    return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans and ans[0][0] == F.EV_SETTING else None
def base_src(s): return struct.unpack("<IHBBI", s.m.mem(s.syms["api_utc_base"], 12))[2]


def session():
    s = rxrig.session()
    s.board.gps.load_replay(FIXTURE)
    return s


def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    ok(all(not e.writes for e in s.board.eeproms if e.addr not in (0x51, 0x53)), "EEPROM outside block S written", bad)


def cmds(s): return [w for t, w in s.board.events if str(w).startswith("gps: cmd")]


def sats(s):
    """console `gps sats` -> {(sys letter + prn): (el, az, snr, used)}"""
    import test_fw_console as tc
    if not getattr(s, "h", None): tc.connect(s)
    t = tc.cmd(s, "gps sats")
    out = {}
    for m in re.finditer(r"([GSRECJI])(\d{2,3}) el (-?\d+) az (\d+|-) snr (\d+|-)( used)?", t):
        out[m.group(1) + m.group(2)] = (int(m.group(3)), m.group(4), m.group(5), bool(m.group(6)))
    return out, t


@test
def t_sky():
    """the multi-constellation sky, the fix, TTFF, the satellites"""
    s = session(); bad = []; res = {}
    p = F.Port(s)
    ok(put(p, "gpson", "1") == F.OK, "gpson=1", bad)
    t_on = s.m.t()
    s.run_for(14.0)
    st, g = gnss(p, OP_GET); res["gnss"] = {k: v for k, v in (g or {}).items()}
    ok(st == F.OK and g, "MSG_GNSS get: %s %s" % (st, g), bad)
    if g:
        ok(g["state"] == G_FIX and g["fix"] == 3, "state / fix %d %d" % (g["state"], g["fix"]), bad)
        ok((g["view0"], g["view1"], g["view2"], g["view3"], g["view4"], g["view5"]) == (9, 1, 7, 5, 6, 2) and g["view"] == 30, "in view %s" % [g["view%d" % i] for i in range(8)], bad)
        ok((g["used0"], g["used2"], g["used3"], g["used4"], g["used5"]) == (7, 5, 3, 4, 1) and g["used"] == 20, "used %s" % [g["used%d" % i] for i in range(8)], bad)
        ok((g["hdop"], g["pdop"], g["vdop"]) == (82, 141, 115), "DOP %s" % ((g["hdop"], g["pdop"], g["vdop"]),), bad)
        ok(abs(g["lat"] - 511079000) <= 20 and abs(g["lon"] - 170385000) <= 20 and g["loc"] == "JO81mc", "position %d %d %s" % (g["lat"], g["lon"], g["loc"]), bad)
        ok(g["alt_dm"] == 1214 and g["kmh10"] == 108 and g["course10"] == 753, "alt / speed / course %d %d %d" % (g["alt_dm"], g["kmh10"], g["course10"]), bad)
        ok((g["year"], g["mon"], g["day"], g["hh"]) == (2026, 12, 20, 10), "date %s" % ((g["year"], g["mon"], g["day"], g["hh"]),), bad)
        ok(3000 <= g["ttff_ms"] <= 8000, "TTFF %d ms (the fixture: fix from its 5th second, the receiver's start-up ~2.5 s)" % g["ttff_ms"], bad)
        ok(g["cksum"] >= 1 and g["gns"] == 0x09, "bad checksums %d, GNS mask %02x" % (g["cksum"], g["gns"]), bad)
    sv, txt = sats(s); res["n_sats"] = len(sv)
    ok(len(sv) == 30, "console sats %d: %r" % (len(sv), txt[-600:]), bad)
    ok(sv.get("G05") == (62, "132", "45", True) and sv.get("S46") == (30, "191", "36", False) and sv.get("R66") == (58, "18", "42", True)
       and sv.get("E08") == (70, "268", "46", True) and sv.get("C21") == (63, "160", "44", True) and sv.get("J03") == (48, "172", "39", True)
       and sv.get("G29") == (4, "168", "-", False), "satellites %s" % {k: sv.get(k) for k in ("G05", "S46", "R66", "E08", "C21", "J03", "G29")}, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, ttff_ms=g and g["ttff_ms"], view=g and g["view"], used=g and g["used"])


@test
def t_robust():
    """second 13 loses a GLGSV message: GLONASS stays 7; second 9's RMC refused (checksum): the fix stays"""
    s = session(); bad = []; seen = {}
    p = F.Port(s)
    put(p, "gpson", "1")
    s.run_for(2.0)
    for _ in range(14):
        s.run_for(1.0)
        st, g = gnss(p, OP_GET)
        if g and g["hh"] == 10: seen[g["ss"]] = (g["view2"], g["fix"], g["cksum"])
    res = {k: seen[k] for k in sorted(seen)}
    ok(all(v[0] == 7 for k, v in seen.items() if k >= 6), "GLONASS in view by second %s" % res, bad)
    ok(all(v[1] == 3 for k, v in seen.items() if k >= 6), "fix lost on a refused sentence %s" % res, bad)
    ok(any(v[2] >= 1 for v in seen.values()), "no bad checksum counted %s" % res, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, seen=res)


@test
def t_hold():
    """gpson=0: the GPS screen's hold runs the receiver, no UTC from it; release: off"""
    s = session(); bad = []
    p = F.Port(s)
    st, g = gnss(p, OP_GET)
    ok(st == F.OK and g and g["state"] == G_OFF and not g["held"], "before: %s" % g, bad)
    st, g = gnss(p, OP_HOLD)
    ok(st == F.OK, "hold: %s" % st, bad)
    s.run_for(12.0)
    st, g = gnss(p, OP_GET)
    ok(g and g["state"] == G_FIX and g["held"], "held: %s" % g, bad)
    ok(s.board.gpio.driven(11, 1) == 1, "GPSPWS not driven", bad)
    ok(base_src(s) != 4, "gpson=0: GPS became the UTC source", bad)
    st, g = gnss(p, OP_RELEASE); s.run_for(4.0)
    st, g = gnss(p, OP_GET)
    ok(g and g["state"] == G_OFF and not g["held"] and s.board.gpio.driven(11, 1) != 1, "after release: %s GPSPWS %s" % (g, s.board.gpio.driven(11, 1)), bad)
    st, d, ans = p.call(GNSS, F.u8(7), t=0.02)
    ok(st == F.EINVAL, "op 7: %s" % st, bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_gpssys():
    """gpssys: the @GNS mask at the start and while running; default 0x09; ERANGE"""
    s = session(); bad = []
    p = F.Port(s)
    ok(get(p, "gpssys") == "gpssys=", "default stored %r" % get(p, "gpssys"), bad)
    ok(put(p, "gpssys", "galileo") == F.ERANGE, "bad value", bad)
    ok(put(p, "gpssys", "gps+glo") == F.OK, "gpssys=gps+glo", bad)
    put(p, "gpson", "1"); s.run_for(6.0)
    c = cmds(s)
    ok(any("@GNS 0x0B" in x for x in c), "start: %s" % c, bad)
    n = len(c)
    ok(put(p, "gpssys", "gps+glo+sbas") == F.OK, "gpssys=gps+glo+sbas", bad)
    s.run_for(4.0)
    c2 = [x.split("cmd ")[1] for x in cmds(s)[n:]]
    ok(c2[:3] == ["@GSTP", "@GNS 0x0F", "@GSP"], "while running: %s" % c2, bad)
    st, g = gnss(p, OP_GET)
    ok(g and g["gns"] == 0x0F, "mask %s" % (g and g["gns"]), bad)
    put(p, "gpssys", "gps")
    s.run_for(4.0)
    ok("@GNS 0x09" in [x.split("cmd ")[1] for x in cmds(s)], "back to 0x09", bad)
    clean(s, bad)
    return dict(passed=not bad, bad=bad, cmds=c2)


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
        print("%s fw-gnss/%-16s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:2500]))
        sys.stdout.flush()
    print("TOTAL fw-gnss: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
