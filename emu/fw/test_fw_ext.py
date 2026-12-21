#!/usr/bin/env python3
"""Emulation tests of the external API ports (milestone M4 WP-B: main/firmware/rtcore/extport.c, usbcdc.c / usbcon.c; docs/API.md 14): suite `fw-ext`.

    scripts/dk.sh test python3 emu/fw/test_fw_ext.py [test ...]        (FW_FWM / FW_BUILD: another image)

Rig: the transmit rig of fw-tx (emu/fw/test_fw_tx.session: receiver + transmit models, the 1 kHz interrupt) + the USB host model
(emu/usbmodel) enumerating the composite device and talking framed API (tools/o705client.py) on ACM1 (interface 2, EP4 / EP5).
Cases: the composite descriptors; the framed session rules (HELLO / CAPS / PING free, ENOLEASE, EDENIED list, bad CRC dropped,
length mismatch EINVAL, events after HELLO); one lease holder (the console fallback `civ on` as a second session gets EBUSY); ttl
expiry; DTR drop ends the session; TX ownership (the application's heartbeat of main/firmware/app/radio.c:442 and the aux port's PTT /
heartbeat get ESTATE while an external session owns TX; PTT off from anyone stops it); TX_ABORT at DTR drop / USB unconfigure /
lease expiry; the PTT heartbeat drop in the timer interrupt with the main loop stalled. No EEPROM write in any case."""
import os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_tx as T
import test_fw_boot as tb
import fwrig as F
from usbmodel.host import Host, CdcPort
import o705client as C

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
EV_TX_STATE = 0x8022


class EmuT:
    """o705client transport over the emulated ACM1"""
    def __init__(self, s, port): self.s, self.p = s, port
    def write(self, b): self.p.write(b)
    def read(self, timeout):
        t_end = self.s.m.t() + timeout
        def c():
            while self.p.poll_in(): pass
            return self.s.m.t() >= t_end
        self.s.h.pump(c, insns=4_000_000_000, chunk=2000)
        out = bytes(self.p.rxbuf); self.p.rxbuf.clear()
        return out


def usb_session(tx=True):
    """the fw-tx rig, USB enumerated, ACM1 opened, a framed client; -> (s, aux port, client, ACM1 port)"""
    if tx: s, p = T.session()
    else:
        import rxrig
        s = rxrig.session(); p = F.Port(s); p.call(F.HELLO, F.hello(0x0004))
    s.h = Host(s.m); s.h.enumerate()
    a1 = CdcPort(s.h); a1.open()
    c = C.Client(EmuT(s, a1))
    return s, p, c, a1


def st(r): return C.ST_NAME[r[0]] if r[0] is not None and r[0] < len(C.ST_NAME) else r[0]
def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(all(not e.writes for e in s.board.eeproms if e.addr not in (0x51, 0x53)), "EEPROM outside block S's chips written", bad)   # (v87: a changed operating state goes into block S within ~2 s, as fw-boot / fw-motion allow)
def owner_ref(s): return s.u32("ext_owner_refusals")


@test
def t_descriptors():
    """composite device: class EF/02/01, bcdDevice 2.00, 141-byte configuration, 4 interfaces (2 x CDC comm + data), IADs,
    endpoints EP3/EP1/EP2 (function 0, as before) and EP6/EP4/EP5 (function 1); the console still answers on ACM0"""
    import rxrig
    s = rxrig.session(); bad = []
    s.h = Host(s.m); dev = s.h.enumerate()
    cfg = s.h.cfg
    ifs = [(cfg[i + 2], cfg[i + 5], cfg[i + 6]) for i in range(0, len(cfg)) if i < len(cfg) - 1 and cfg[i + 1] == 4 and cfg[i] == 9]
    iads = [bytes(cfg[i:i + 8]).hex() for i in range(len(cfg) - 1) if cfg[i] == 8 and cfg[i + 1] == 0x0B]
    eps = sorted((hex(a), t) for a, t, m in s.h.eps)
    raw = s.h.get_desc(1, 0, 18)
    ok(raw[4:7] == b"\xef\x02\x01" and raw[12:14] == b"\x00\x02", "device class / bcdDevice %s" % raw.hex(), bad)
    ok(len(cfg) == 141 and cfg[4] == 4, "config %d bytes, %d interfaces" % (len(cfg), cfg[4]), bad)
    ok(ifs == [(0, 2, 2), (1, 10, 0), (2, 2, 2), (3, 10, 0)], "interfaces %s" % ifs, bad)
    ok(len(iads) == 2 and iads[0].startswith("080b0002020200") and iads[1].startswith("080b0202020200"), "IADs %s" % iads, bad)
    ok(eps == sorted([("0x83", 3), ("0x1", 2), ("0x82", 2), ("0x86", 3), ("0x4", 2), ("0x85", 2)]), "endpoints %s" % eps, bad)
    s.h.open()
    s.out = s._until("fw> ", 400_000_000, 2000)
    s.h.write(b"ver\r"); t = s.h.read_until(b"=DONE").decode(errors="replace")
    ok("open705 fw " in t, "console on ACM0: %r" % t[-200:], bad)
    clean(s, bad)
    return bad


@test
def t_session_rules():
    """framed API on ACM1: HELLO / CAPS / PING / SETTINGS_GET free; SET_FREQ without the lease ENOLEASE; the EDENIED list; a bad CRC
    dropped without an answer; a length mismatch EINVAL; events (EV_STATE / EV_METER) after HELLO; LEASE ttl out of range EINVAL;
    with the lease SET_FREQ works; `ext status` names the session"""
    s, p, c, a1 = usb_session(tx=False); bad = []
    r = c.call(C.HELLO, C.hello()); ok(st(r) == "OK" and any(e[0] == C.EV_HELLO for e in r[2]), "HELLO %s %s" % (st(r), r[2][:2]), bad)
    r = c.call(C.CAPS_GET); ok(st(r) == "OK" and any(e[0] == C.EV_CAPS for e in r[2]), "CAPS %s" % st(r), bad)
    ok(st(c.call(C.PING)) == "OK", "PING", bad)
    r = c.call(C.SETTINGS_GET, F.setting("txenable")); ok(st(r) == "OK", "SETTINGS_GET %s" % st(r), bad)
    ok(st(c.call(C.SET_FREQ, C.set_freq(7100000))) == "ENOLEASE", "SET_FREQ without lease", bad)
    for ty, pl in ((F.SETTINGS_PUT, F.setting("af=10")), (F.POWER_OFF, b""), (F.REBOOT_BL, b""), (F.SUB_UPDATE, b"\0" * 4),
                   (F.LCD_FLIP, b"\0" * 8), (F.BACKLIGHT, F.u8(5)), (F.SETTINGS_IMPORT, b"\0" * 64), (F.STREAM_OPEN, b"\x01\x01\x01\x00\x0a\0\0\0")):
        r = c.call(ty, pl); ok(st(r) == "EDENIED", "%04x from outside: %s" % (ty, st(r)), bad)
    n0 = len(c.events)
    a1.write(C.frame(C.PING, b"", 77)[:-3] + b"\x00\x00\x7e"); c.pump(0.3)
    ok(not [e for e in c.events[n0:] if e[0] == C.ACK and struct.unpack_from("<I", e[2])[0] == 77], "bad CRC answered", bad)
    a1.write(C.frame_raw(struct.pack("<HHI", 20, C.PING, 78))); c.pump(0.3)
    a = [struct.unpack_from("<IHH", e[2]) for e in c.events if e[0] == C.ACK and struct.unpack_from("<I", e[2])[0] == 78]
    ok(a and a[0][1] == 1, "length mismatch: %s" % a, bad)
    c.pump(1.0)
    ok(any(e[0] == C.EV_METER for e in c.events), "no EV_METER after HELLO", bad)
    ok(st(c.call(C.LEASE, C.lease(1, 100))) == "EINVAL", "LEASE ttl 100", bad)
    ok(st(c.call(C.LEASE, C.lease(1, 3000))) == "OK", "LEASE", bad)
    ok(st(c.call(C.SET_FREQ, C.set_freq(7100000))) == "OK", "SET_FREQ with lease", bad)
    c.pump(0.5)
    sts = [struct.unpack_from("<BBBBIHBB", e[2]) for e in c.events if e[0] == C.EV_STATE]   # (v70: 16 bytes, the levels appended)
    ok(sts and sts[-1][4] == 7100000, "EV_STATE after SET_FREQ: %s" % sts[-1:], bad)
    import test_fw_console as TC
    s.h.open(); s._until("fw> ", 400_000_000, 2000)
    t = TC.cmd(s, "ext status")
    ok("usb1: UP API" in t and "lease HELD" in t, "ext status %r" % t[-400:], bad)
    clean(s, bad)
    return bad


@test
def t_lease_one_holder():
    """one lease holder: the console fallback (`civ on` on ACM0, framed API) gets EBUSY while ACM1 holds it; ttl expiry (500 ms)
    frees it and the second session gets it; DTR drop on ACM0 gives the console back"""
    s, p, c, a1 = usb_session(tx=False); bad = []
    import test_fw_console as TC
    s.h.open(); s._until("fw> ", 400_000_000, 2000)
    t = TC.cmd(s, "civ on"); ok("CI-V / framed API port" in t, "civ on %r" % t[-200:], bad)
    class A0:
        def __init__(self, h): self.h, self.rxbuf = h, h.rxbuf
        def write(self, b): self.h.write(b)
        def poll_in(self): return self.h.poll_in()
    c0 = C.Client(EmuT(s, A0(s.h)))
    c.call(C.HELLO, C.hello()); c0.call(C.HELLO, C.hello())
    ok(st(c.call(C.LEASE, C.lease(1, 500))) == "OK", "ACM1 LEASE", bad)
    r = c0.call(C.LEASE, C.lease(1, 3000)); ok(st(r) == "EBUSY", "ACM0 fallback LEASE while held: %s" % st(r), bad)
    c.pump(0.8)                                                          # ttl 500 ms, no command: expired
    ok(st(c.call(C.SET_FREQ, C.set_freq(7050000))) == "ENOLEASE", "after ttl expiry", bad)
    r = c0.call(C.LEASE, C.lease(1, 3000)); ok(st(r) == "OK", "ACM0 LEASE after expiry: %s" % st(r), bad)
    ok(st(c0.call(C.SET_FREQ, C.set_freq(7050000))) == "OK", "fallback SET_FREQ", bad)
    s.h.close(); s.run_for(0.2)
    ok(s.u32("usbcon_fallback") == 0, "fallback still on after DTR drop", bad)
    s.h.open(); s.h.write(b"ver\r"); t = s.h.read_until(b"=DONE").decode(errors="replace")
    ok("open705 fw" in t, "console back: %r" % t[-200:], bad)
    ok("lease gone (link down)" in s.ram_log() or "lease gone" in s.ram_log(), "log of the lease end", bad)
    clean(s, bad)
    return bad


def ext_key(s, p, c, bad, hb=500):
    p.call(F.SET_FREQ, F.freq(T.HZ)); T.enable(p)
    c.call(C.HELLO, C.hello())
    ok(st(c.call(C.LEASE, C.lease(1, 5000))) == "OK", "LEASE", bad)
    r = c.call(C.TX_ARM, C.tx_arm(14000000, 14350000, 10, 0xFE)); ok(st(r) == "OK", "ext TX_ARM %s %s" % (st(r), r[1]), bad)
    r = c.call(C.PTT, C.ptt(1, hb), timeout=8.0); ok(st(r) == "OK" and T.sctxs(s), "ext PTT on %s %s sctxs %s" % (st(r), r[1], T.sctxs(s)), bad)


@test
def t_tx_owner():
    """TX ownership: keyed from ACM1, the aux port's PTT on / TX_HEARTBEAT / TX_ARM get ESTATE; the client stops its heartbeat ->
    the application's own heartbeat (main/firmware/app/radio.c:442, sent because the application did not key) is refused and the timer
    interrupt drops TX within ~0.6 s (NOLEASE); keyed again, PTT off from the aux port (an operator stop) un-keys at once"""
    s, p, c, a1 = usb_session(); bad = []
    ext_key(s, p, c, bad)
    r = p.call(F.PTT, struct.pack("<BBH", 1, 0, 500)); ok(r[0] == F.ESTATE, "aux PTT on while ext owns: %s" % (r[:2],), bad)
    r = p.call(F.TX_HEARTBEAT); ok(r[0] == F.ESTATE, "aux heartbeat while ext owns: %s" % (r[:2],), bad)
    r = p.call(F.TX_ARM, struct.pack("<IIBBBB", 14000000, 14350000, 100, 0xFE, 0, 0)); ok(r[0] == F.ESTATE, "aux TX_ARM while ext owns: %s" % (r[:2],), bad)
    for _ in range(4): c.call(C.TX_HEARTBEAT); c.pump(0.1)
    ok(T.sctxs(s), "keyed while the client heartbeats", bad)
    n0 = owner_ref(s); t0 = s.m.t()
    s.m.run(until=lambda: not T.sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    dt = s.m.t() - t0
    ok(not T.sctxs(s) and dt < 0.9, "no client heartbeat: SCTXS after %.2f s" % dt, bad)
    ok(s.m.mem(s.syms["tx_dbg_drop"], 1)[0] == T.TXR["NOLEASE"], "drop reason %d" % s.m.mem(s.syms["tx_dbg_drop"], 1)[0], bad)
    ok(owner_ref(s) > n0, "the application's heartbeat was not refused (refusals %d -> %d)" % (n0, owner_ref(s)), bad)
    s.run_for(0.5)
    r = c.call(C.TX_ARM, C.tx_arm(14000000, 14350000, 10, 0xFE)); r = c.call(C.PTT, C.ptt(1, 500), timeout=8.0)
    ok(st(r) == "OK" and T.sctxs(s), "keyed again %s" % st(r), bad)
    r = p.call(F.PTT, struct.pack("<BBH", 0, 0, 0)); s.run_for(0.1)
    ok(r[0] == F.OK and not T.sctxs(s), "aux PTT off (operator stop): %s sctxs %s" % (r[:2], T.sctxs(s)), bad)
    clean(s, bad)
    return bad


@test
def t_abort_on_dtr():
    """keyed from ACM1 (heartbeat 1000 ms, renewed), DTR drops: TX_ABORT at once (well inside the heartbeat), log names it; a new
    session (DTR again) has no lease"""
    s, p, c, a1 = usb_session(); bad = []
    ext_key(s, p, c, bad, hb=1000)
    c.call(C.TX_HEARTBEAT)
    t0 = s.m.t(); a1.close()
    s.m.run(until=lambda: not T.sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    dt = s.m.t() - t0
    ok(not T.sctxs(s) and dt < 0.5, "DTR drop: SCTXS after %.2f s" % dt, bad)
    s.run_for(0.5)
    ok("TX_ABORT (the session had the transmitter)" in s.ram_log(), "log: %s" % [l for l in s.ram_log().splitlines() if "ext:" in l or "tx:" in l][-8:], bad)
    a1.open(); c.call(C.HELLO, C.hello())
    ok(st(c.call(C.SET_FREQ, C.set_freq(T.HZ))) == "ENOLEASE", "new session without lease", bad)
    clean(s, bad)
    return bad


@test
def t_abort_on_unconfigure():
    """keyed from ACM1 (heartbeat 1000 ms), the host un-configures the device (SET_CONFIGURATION 0): TX_ABORT at once"""
    s, p, c, a1 = usb_session(); bad = []
    ext_key(s, p, c, bad, hb=1000)
    c.call(C.TX_HEARTBEAT)
    t0 = s.m.t(); s.h.control(0x00, 9, 0, 0, 0)
    s.m.run(until=lambda: not T.sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    dt = s.m.t() - t0
    ok(not T.sctxs(s) and dt < 0.5, "unconfigure: SCTXS after %.2f s" % dt, bad)
    clean(s, bad)
    return bad


@test
def t_abort_on_lease_expiry():
    """keyed from ACM1 with lease ttl 500 and PTT heartbeat 1000 ms: the client goes silent -> the lease expires (500 ms) and
    TX_ABORT un-keys before the 1000 ms heartbeat would"""
    s, p, c, a1 = usb_session(); bad = []
    p.call(F.SET_FREQ, F.freq(T.HZ)); T.enable(p); c.call(C.HELLO, C.hello())
    c.call(C.LEASE, C.lease(1, 500)); c.call(C.TX_ARM, C.tx_arm(14000000, 14350000, 10, 0xFE))
    r = c.call(C.PTT, C.ptt(1, 1000), timeout=8.0); ok(st(r) == "OK" and T.sctxs(s), "PTT %s" % st(r), bad)
    c.call(C.TX_HEARTBEAT)
    t0 = s.m.t()
    s.m.run(until=lambda: not T.sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    dt = s.m.t() - t0
    ok(not T.sctxs(s) and dt < 0.95, "lease expiry: SCTXS after %.2f s" % dt, bad)
    ok("lease gone (ttl expired)" in s.ram_log(), "log", bad)
    clean(s, bad)
    return bad


@test
def t_lease_stalled_loop():
    """keyed from ACM1 (PTT heartbeat 500 ms), then the MAIN LOOP STALLS (fw-tx stall harness): nobody processes the client's
    frames or the lease, the timer interrupt drops TX by the PTT heartbeat (NOLEASE) within ~0.6 s"""
    s, p, c, a1 = usb_session(); bad = []
    ext_key(s, p, c, bad, hb=500)
    c.call(C.TX_HEARTBEAT)
    T.stall(s)
    t0 = s.m.t()
    s.m.run(until=lambda: not T.sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    dt = s.m.t() - t0
    ok(not T.sctxs(s) and dt < 0.7, "stalled main loop: SCTXS after %.2f s" % dt, bad)
    ok(s.m.mem(s.syms["tx_dbg_drop"], 1)[0] in (T.TXR["NOLEASE"], T.TXR["SUBCPU"]), "drop reason %d" % s.m.mem(s.syms["tx_dbg_drop"], 1)[0], bad)
    ok(s.wdt_reset_at is None, "watchdog reset", bad)
    return bad


if __name__ == "__main__":
    import json
    names = sys.argv[1:] or list(TESTS)
    n = 0
    for k in names:
        t0 = time.time()
        try: bad = TESTS[k]()
        except Exception as e:
            import traceback; bad = ["exception %r" % e, traceback.format_exc()[-1200:]]
        n += not bad
        print("%s fw-ext/%-22s %s" % ("PASS" if not bad else "FAIL", k, json.dumps({"bad": bad, "secs": round(time.time() - t0, 1)})[:1500]), flush=True)
    print("TOTAL fw-ext: %d/%d passed" % (n, len(names)))
    sys.exit(0 if n == len(names) else 1)
