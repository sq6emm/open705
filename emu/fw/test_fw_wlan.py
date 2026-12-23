#!/usr/bin/env python3
"""Emulation tests of the product firmware's WLAN station + TCP port (milestone M4 WP-C, docs/M4_PLAN.md: main/firmware/rtcore/wlancfg.c,
wlan_inc.c = main/diag/m_wlan.c by inclusion, wlansvc.c; MENU > WLAN in main/firmware/app/menu.c): group `fw`, suite `fw-wlan`.

    scripts/dk.sh test python3 emu/fw/test_fw_wlan.py [test ...]

Rig: emu/fw/rxrig (receiver) or the transmit rig of test_fw_tx, with the CC3120 replaced by emu/diag/models/cc3120_net (the
socket / WLAN part of the QEMU device; the network simulated inside the harness: net_connect() = a LAN host opening TCP to the
radio). Owner decision D1: the WLAN profile is no file on the card any more but settings-store keys (MENU > WLAN): the cases set
them with SETTINGS_PUT through the image's aux ring pair (as the application's menu does), `menu` through the touch screen. Cases:
  off        no settings / wlan=0 / wlan=1 without an SSID: the module is never powered (no pin, no SPI command), `wlan status` OFF
  join       wlan=1, WPA2, wlanctrl=1: power-up after the receiver runs, join + DHCP, listen on 50705; the passphrase never in the log,
             on the console, in a SETTINGS_GET answer ("***") or in `wlan status`; wlanstat = "joined QEMU-AP, IP ..."; TCP CI-V
             through the session: 03 frequency read, 05 set, a second client is closed at once, client gone -> session ended;
             the longest main-loop gap and the longest wlansvc_poll() pass while the module starts, joins and serves
  readonly   (owner 2026-12-18: TCP control always on) wlanctrl=0 stored: CI-V 05 -> FB (the frequency changes), 03 answered;
             framed API on a new connection: HELLO OK, SET_FREQ -> ENOLEASE (no lease yet), LEASE(ctrl 1) -> OK
  civptt_off wlanctrl=1, wlanptt=0, transmitter enabled on a TX band: CI-V 1C 00 01 -> FA, nothing keyed
  ap_loss    wlanptt=1: CI-V keys the transmitter; the access point disappears -> TX dropped at once (TX_ABORT from ext_close), state
             BACKOFF; the AP back -> joined again with WPA2 (the passphrase stays in the settings: the old LOST-until-restart is gone)
  client_gone wlanptt=1: keyed by CI-V, the TCP client closes -> TX dropped at once; listening again, a new client is served
  backoff    a wrong passphrase: the AP refuses, attempts after 10 s, then 30 s (back-off), never a stall
  rejoin     an open network: AP lost and back -> joined again after the 10 s back-off, CI-V served again
  apply      changes while UP take effect at once: another port (the client ended, listening on the new one), wlanctrl=0 (ignored),
             a wrong password (joined again: refused, BACKOFF) and the right one (UP), wlan=0 (module powered down, OFF), wlan=1 (UP);
             bad values refused (ERANGE / EDENIED) and nothing changed
  menu       MENU > WLAN by touch + MULTI (v04: Mode off / station / access point, the rows of the mode only): Mode station, the SSID
             and a password with symbols typed in the text editor -> UP; the password never on the screen (masked "*"), in the log,
             on the console or in a SETTINGS_GET answer; the Status row shows the address
  menu_scan  Search networks: the list (sorted by RSSI, de-duplicated), an open one picked (no editor), a secured one (the password
             editor) -> joined
  menu_ap    Mode access point: the AP rows, a 7-character AP password refused in the menu, an 11-character one -> AP UP, a client
  ap         wlan=2: the module set to the AP role (SSID, WPA2 key, channel 11, DHCP pool, 192.168.59.1), a station joins, TCP CI-V
  ap_refuse  wlan=2 without a password: off with the reason; AP passwords of 7 / 64 characters ERANGE; wlanapsec=open -> open AP
  mode_switch station UP -> wlan=2 (AP) -> wlan=1 (station again): both sets of keys unchanged, a client in each mode
  scan       wlanscan=1 with no SSID (the module powered for it), the result keys, the pick joins, a scan while UP keeps the client,
             refused (ESTATE) in AP mode / off
  budget     the settings store with every key of the application at its longest plus every WLAN / Bluetooth key at its longest
             (SSID 32, password 63, AP SSID 32, AP password 63, BT name 16, PIN 16): all stored (no ENOSPC), the payload <= 2032 bytes
             (20261216v04: the 2 KiB block S)
  spot_menu  (20261218) MENU > Spots by touch: My call / My locator (auto = GPS) / Locator in use / PSKReporter / WSPRnet / Status, key checks
  spot_gps   (20261218) mygrid=auto: the locator from the GPS model's fix (none / KO02mf / moved -> JO81mc), a manual locator wins
Every case also checks: no protocol error seen by the module model, EEPROM writes only to block S's chips (none at all in an
EEP_WRITE_ENABLE=0 image), no board-policy violation, watchdog quiet. The passphrases are fixtures of the simulated access point,
not real ones."""
import json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag")); sys.path.insert(0, os.path.join(EMU, "diag", "models"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb, rxrig
import fwrig as F
import testlib
from svcemu import SDCard
import cc3120_net
import o705client as oc
import uirig as U

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok

FIX_PASS = "emu-fixture-W705-pass-91"          # a fixture of the simulated AP, not a real key
PORT = 50705
S_NAMES = ["OFF", "WAIT", "POWER", "JOIN", "DHCP", "BACKOFF", "LISTEN", "UP", "LOST", "APUP", "IDLE"]
HZ_TX = 14100000
FIX_AP_PASS = "emu-fixture-AP705-key-7"        # the radio's own access point in the tests (a fixture, not a real key)
AP_IP = "192.168.59.1"


KEYMAP = dict(ssid="wlanssid", pass_="wlanpass", security="wlansec", net="wlan", tcp_port="wlanport", tcp_ctrl="wlanctrl", civ_ptt="wlanptt",
              ap_ssid="wlanapssid", ap_pass="wlanappass", ap_sec="wlanapsec", ap_ch="wlanapch")


def profile(**kv):
    """the settings of a case (MENU > WLAN keys), the old WLAN.TXT names accepted; wlan=1 last (the profile complete by then)"""
    d = dict(ssid="QEMU-AP", pass_=FIX_PASS, net=1)
    d.update(kv)
    out = [(KEYMAP.get(k, k), v) for k, v in d.items() if v is not None]
    return sorted(out, key=lambda kv: kv[0] == "wlan")


def card(files): return SDCard(testlib.mk_sd(files, size_mb=64))


def put(s, k, v):
    """SETTINGS_PUT through the aux ring pair (as the menu's): the ACK status"""
    return s.port.call(F.SETTINGS_PUT, F.setting("%s=%s" % (k, v)), t=0.05)[0]


def get(s, k):
    st, d, ans = s.port.call(F.SETTINGS_GET, F.setting(k))
    return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans and ans[0][0] == F.EV_SETTING else None


def configure(s, cfg, bad=None):
    for k, v in cfg:
        st = put(s, k, v)
        if bad is not None: ok(st == F.OK, "SETTINGS_PUT %s: %s" % (k, st), bad)


class Gap:
    """the longest gap between two calls of wlansvc_poll() (= one main-loop pass, as the RT-core polls it every pass)"""
    def __init__(self, s):
        from unicorn import UC_HOOK_CODE
        self.s = s; self.last = None; self.max = 0.0; self.at = 0.0; self.on = False
        a = s.syms["wlansvc_poll"] & ~1
        s.m.uc.hook_add(UC_HOOK_CODE, self.hit, None, a, a)
    def hit(self, uc, addr, size, ud):
        t = self.s.m.t()
        if self.on and self.last is not None and t - self.last > self.max: self.max = t - self.last; self.at = t
        self.last = t
    def start(self): self.on = True; self.last = None; self.max = 0.0


def attach_net(s, extra=None):
    w = cc3120_net.attach(s)
    b = s.board
    s.wl_powered = []
    def pins():                                 # WI_PWS P2_0 driven high at any time = the module was powered
        if b.gpio.driven(2, 0) == 1 and not s.wl_powered: s.wl_powered.append(s.m.t())
    b.pin_hooks.append(pins)
    if extra: extra(w)
    return w


def rx_session(cfg=(), model=None):
    inner = rxrig.setup_rx()
    def setup(s): inner(s); attach_net(s, model)
    setup.__module__ = "dsprig"
    s = tb.session(extra=setup, card=card({}))
    s.w = s.board.wlan
    s.port = F.Port(s)
    s.gap = Gap(s)
    rxrig.wait_rx(s)
    configure(s, cfg)                               # (MENU > WLAN, as the application would send it)
    s.gap.start()                                   # (from the receiver on: the WLAN start, join and service)
    return s


def tx_session(cfg=(), model=None):
    """test_fw_tx's transmit rig (OpenSubTx, PA models, the aux port with HELLO) + the card + the network model; txenable=1 and the
    receiver on 14.1 MHz through the aux port (the rig's own client: allowed)"""
    import test_fw_tx as tf
    orig_tb, orig_setup = tb.session, tf.setup_tx
    def setup_tx(s): orig_setup(s); attach_net(s, model)
    tb.session = lambda **kw: orig_tb(card=card({}), **kw)
    tf.setup_tx = setup_tx
    try: s, p = tf.session()
    finally: tb.session, tf.setup_tx = orig_tb, orig_setup
    s.w = s.board.wlan
    s.gap = Gap(s)
    s.p = p; s.tf = tf; s.port = p
    configure(s, cfg)
    s.gap.start()
    return s


def state(s): return S_NAMES[s.u32("wlansvc_state")] if s.u32("wlansvc_state") < len(S_NAMES) else "?"


def run_until(s, cond, limit):
    t_end = s.m.t() + limit
    s.m.run(until=lambda: cond() or s.m.t() > t_end or s.wdt_reset_at is not None, chunk=20000, max_seconds=1200)
    return cond()


def wait_up(s, limit=12.0): return run_until(s, lambda: state(s) == "UP", limit)


def civ(s, c, frame, wait=0.4):
    """one CI-V frame from the TCP client, run, -> the bytes the radio sent back"""
    c.send(bytes(frame)); s.run_for(wait)
    return c.take()


def fe(*b): return bytes([0xFE, 0xFE, 0xA4, 0xE0] + list(b) + [0xFD])
def freq_bcd(hz):
    o = []
    for _ in range(5): v = hz % 100; o.append((v // 10) << 4 | v % 10); hz //= 100
    return o


def api_call(s, c, de, ty, payload=b"", seq=1, wait=0.4):
    c.send(oc.frame(ty, payload, seq)); s.run_for(wait)
    msgs = [oc.parse(m) for m in de.feed(c.take())]
    for ty_, sq, p in msgs:
        if ty_ == oc.ACK and struct.unpack_from("<I", p)[0] == seq: return struct.unpack_from("<IHH", p)[1], msgs
    return None, msgs


def console(s):
    import test_fw_console as tc
    if not getattr(s, "h", None): tc.connect(s)
    return tc


def con(s, line):
    tc = console(s)
    t = tc.cmd(s, line)
    s.con_text = getattr(s, "con_text", "") + t
    return t


def ram_has(s, needle):
    """the needle in any byte of the image's RAM (0x20000000..0x209FFFFF), in 1 MiB pieces with an overlap"""
    hits = []
    for base in range(0x20000000, 0x20A00000, 0x100000):
        blk = s.m.mem(base, 0x100000 + (64 if base + 0x100000 < 0x20A00000 else 0))
        i = blk.find(needle)
        if 0 <= i < 0x100000: hits.append("%08x" % (base + i))
    return hits


def tx_on(s): return s.m.mem(s.syms["tx_dbg_state"], 1)[0] == 2


def eeprom_ok(s, bad):
    """an EEP_WRITE_ENABLE=0 image writes no EEPROM; an =1 image only the chips of block S (0x51 / 0x53: the settings store)"""
    ee = getattr(s.board, "eeproms", [])
    if s.u32("eep_write_enable"): ok(all(not e.writes for e in ee if e.addr not in (0x51, 0x53)), "EEPROM outside block S's chips written", bad)
    else: ok(all(not e.writes for e in ee), "EEPROM written", bad)


def common(s, bad):
    m, b = s.m, s.board
    ok(not m.violations, "violations: %s" % m.violations[:4], bad)
    eeprom_ok(s, bad)
    ok(not s.w.errors, "module protocol errors: %s" % s.w.errors[:4], bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    log = s.ram_log()
    ok(FIX_PASS not in log, "the passphrase is in the RAM log", bad)
    ok(FIX_PASS not in getattr(s, "con_text", ""), "the passphrase was printed on the console", bad)


def stats(s):
    return dict(state=state(s), poll_max_us=s.u32("wlansvc_poll_us_max"), ext_close_max_us=s.u32("wlansvc_close_us_max"),
                off_max_us=s.u32("wlansvc_off_us_max"), loop_gap_max_ms=round(s.gap.max * 1000, 2))


def stall_ok(s, bad, limit_us=20000):
    """the WLAN code itself never stalls the main loop: every wlansvc_poll() pass under limit_us (20 ms since 20261217v01; 50 ms before),
    apart from ext_close() (the session end: lease off, TX_ABORT and the transmitter giving back - the same for every transport), measured
    separately. The power-down (sl_Stop, its event, the 200 ms reset hold) runs in steps since 20261217v01 (radio v06: 295 ms in one pass);
    wlansvc_off_us_max (its start) stays allowed as before"""
    p, c, o = s.u32("wlansvc_poll_us_max"), s.u32("wlansvc_close_us_max"), s.u32("wlansvc_off_us_max")
    ok(p < limit_us or p <= c + limit_us or p <= o + limit_us, "wlansvc_poll() took %d us (ext_close %d us, power-down by WLAN off %d us)" % (p, c, o), bad)


@test
def t_off():
    """no WLAN settings (the default), wlan=0 with a whole profile, wlan=1 without an SSID: the module is never powered, no command
    reaches it, `wlan status` says OFF and why, wlanstat says so too; the receiver runs as without WLAN"""
    bad = []; res = {}
    for name, cfg, want in (("default", (), "MENU > WLAN > Mode is off"), ("wlan_off", profile(net=0, tcp_ctrl=1), "MENU > WLAN > Mode is off"),
                            ("no_ssid", profile(ssid=None), "no SSID set")):
        s = rx_session(cfg)
        s.run_for(3.0)
        ok(rxrig.app_state(s)["rx"] == F.RX_RUNNING, "%s: receiver not running" % name, bad)
        ok(not s.wl_powered and not s.w.running and not s.w.cmdlog, "%s: module powered at %s / commands %s" % (name, s.wl_powered[:1], [hex(c[0]) for c in s.w.cmdlog[:4]]), bad)
        ok(state(s) == "OFF", "%s: state %s" % (name, state(s)), bad)
        t = con(s, "wlan status")
        ok("wlan: OFF" in t and want in t, "%s: wlan status %r" % (name, t[-300:]), bad)
        st = get(s, "wlanstat")
        ok(st in ("wlanstat=off", "wlanstat=no SSID set (MENU > WLAN > SSID)"), "%s: %r" % (name, st), bad)
        ok(name == "default" or "wlan: settings: wlan=" in s.ram_log(), "%s: log %r" % (name, [l for l in s.ram_log().splitlines() if "wlan" in l]), bad)
        common(s, bad)
        res[name] = [l.strip() for l in t.splitlines() if "wlan:" in l][:2] + [st]
    return dict(passed=not bad, bad=bad, status=res)


@test
def t_join():
    """wlan=1, WPA2, wlanctrl=1: up after the receiver runs (power-up, join, DHCP, listen on 50705); the passphrase not in the log /
    console / `wlan status` / SETTINGS_GET ("***"); wlanstat; CI-V 03 read + 05 set through TCP; a second client closed; the client
    leaves -> session ended; stall figures"""
    bad = []
    s = rx_session(profile(tcp_ctrl=1), model=lambda w: setattr(w, "passphrase", FIX_PASS))
    w = s.w
    s.gap.start(); t0 = s.m.t()
    up = wait_up(s)
    t_up = s.m.t() - t0
    ok(up, "not UP after 12 s: state %s log %s" % (state(s), [l for l in s.ram_log().splitlines() if "wlan" in l][-6:]), bad)
    ok(w.ip_acquired and (0x8C80 in [c[0] for c in w.cmdlog]), "module: ip %s connect %s" % (w.ip_acquired, 0x8C80 in [c[0] for c in w.cmdlog]), bad)
    ok("joined 'QEMU-AP', address 192.168.1.70" in s.ram_log(), "join log %r" % [l for l in s.ram_log().splitlines() if "wlan" in l][-4:], bad)
    g = dict((k, get(s, k)) for k in ("wlanpass", "wlanssid", "wlanstat", "wlan"))
    ok(g == dict(wlanpass="wlanpass=***", wlanssid="wlanssid=QEMU-AP", wlanstat="wlanstat=joined QEMU-AP, IP 192.168.1.70", wlan="wlan=1"), "SETTINGS_GET %s" % g, bad)
    # CI-V through TCP
    c = w.net_connect(PORT)
    ok(c is not None, "nothing listens on tcp %d" % PORT, bad)
    if c is None: common(s, bad); return dict(passed=False, bad=bad)
    st0 = rxrig.app_state(s)
    r = civ(s, c, fe(0x03))
    want = bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03] + freq_bcd(st0["hz"]) + [0xFD])
    ok(r == want, "CI-V 03: %s want %s" % (r.hex(), want.hex()), bad)
    r = civ(s, c, fe(0x05, *freq_bcd(7100000)), wait=0.6)
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD]), "CI-V 05: %s" % r.hex(), bad)
    s.run_for(0.5)
    ok(rxrig.app_state(s)["hz"] == 7100000, "frequency after 05: %d" % rxrig.app_state(s)["hz"], bad)
    r = civ(s, c, fe(0x03))
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03] + freq_bcd(7100000) + [0xFD]), "CI-V 03 after the set: %s" % r.hex(), bad)
    # a second client: closed at once, the first one still served
    c2 = w.net_connect(PORT, peer=("192.168.1.51", 40001)); s.run_for(0.4)
    ok(c2 is not None and c2.guest_closed, "second client not closed (%s)" % (c2 and c2.guest_closed), bad)
    r = civ(s, c, fe(0x03)); ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "first client after the second: %s" % r.hex(), bad)
    t = con(s, "wlan status")
    ok("state UP" in t and "ip 192.168.1.70" in t and "client 192.168.1.50" in t and "password ***" in t and "policy control" in t,
       "wlan status %r" % t[-700:], bad)
    t_ext = con(s, "ext status")
    # the client leaves
    c.close(); s.run_for(0.5)
    t2 = con(s, "wlan status")
    ok("client none" in t2 and "tcp client ended: tcp closed by the client" in s.ram_log(), "after close: %r" % t2[-400:], bad)
    c3 = w.net_connect(PORT); r = civ(s, c3, fe(0x03)) if c3 else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "a new client after the first left: %s" % r.hex(), bad)
    st = stats(s)
    ok(st["poll_max_us"] < 100000, "wlansvc_poll() took %d us" % st["poll_max_us"], bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, up_after_s=round(t_up, 2), get=g, status=[l.strip() for l in t.splitlines() if "wlan:" in l],
                ext=[l.strip() for l in t_ext.splitlines() if "tcp" in l][:3], **st)


@test
def t_readonly():
    """(owner 2026-12-18: TCP control always on, MENU row removed) no wlanctrl in the store and even wlanctrl=0: CI-V 05 -> FB and the
    frequency changes, 03 answered; a framed-API client: HELLO OK, PING OK, SET_FREQ ENOLEASE (no lease yet), LEASE(ctrl 1) OK"""
    bad = []
    s = rx_session(profile(tcp_ctrl=0))
    w = s.w
    ok(wait_up(s), "not UP: %s" % state(s), bad)
    c = w.net_connect(PORT)
    r = civ(s, c, fe(0x03)); ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V 03: %s" % r.hex(), bad)
    r = civ(s, c, fe(0x05, *freq_bcd(7100000)), wait=0.6)
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD]), "CI-V 05 with control always on: %s" % r.hex(), bad)
    s.run_for(0.3); ok(rxrig.app_state(s)["hz"] == 7100000, "frequency not changed: %d" % rxrig.app_state(s)["hz"], bad)
    c.close(); s.run_for(0.5)
    c = w.net_connect(PORT); de = oc.Deframer(); res = {}
    for i, (name, ty, pl) in enumerate((("hello", oc.HELLO, oc.hello()), ("ping", oc.PING, b""), ("set_freq", oc.SET_FREQ, oc.set_freq(7110000)),
                                        ("lease", oc.LEASE, oc.lease(1, 3000)), ("caps", oc.CAPS_GET, b""))):
        st, msgs = api_call(s, c, de, ty, pl, seq=100 + i)
        res[name] = oc.ST_NAME[st] if st is not None else None
    ok(res == dict(hello="OK", ping="OK", set_freq="ENOLEASE", lease="OK", caps="OK"), "API answers %s" % res, bad)
    t = con(s, "wlan status"); ok("policy control" in t, "status %r" % t[-400:], bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, api=res, **stats(s))


CON_PORT = 50706


@test
def t_console():
    """(owner 2026-12-18) the service console over WLAN on tcp port 50706, beside CI-V / API on 50705: a greeting with the prompt;
    `ver` answered with =DONE; telnet negotiation bytes (IAC WILL / DO) skipped and CR LF taken as one line end (`wlan status`
    shows the console port and its client); `log` (long) arrives whole up to its =DONE; a second console client closed at once;
    the USB console answers meanwhile; the client's end logged, a new client greeted"""
    bad = []
    s = rx_session(profile())
    w = s.w
    ok(wait_up(s), "not UP: %s" % state(s), bad)
    s.run_for(1.5)
    c = w.net_connect(CON_PORT)
    ok(c is not None, "nothing listens on tcp %d" % CON_PORT, bad)
    if c is None:
        common(s, bad); return dict(passed=False, bad=bad)
    s.run_for(0.5); g = c.take().decode(errors="replace")
    ok("service console over WLAN" in g and "fw> " in g, "greeting %r" % g[-200:], bad)

    def wcmd(raw, limit=8.0):
        c.send(raw); t = b""; t0 = s.m.t()
        while s.m.t() - t0 < limit:
            s.run_for(0.2); t += c.take()
            if b"=DONE" in t and t.rstrip().endswith(b"fw>"): break
        return t.decode(errors="replace")
    t = wcmd(b"ver\r\n")
    ok("open705 fw" in t and "=DONE" in t, "ver over WLAN %r" % t[-300:], bad)
    t = wcmd(b"\xff\xfb\x01\xff\xfd\x03wlan status\r\n")
    ok("console tcp %d" % CON_PORT in t and "=DONE" in t and t.count("=DONE") == 1, "wlan status over WLAN %r" % t[-400:], bad)
    t = wcmd(b"log\r\n", limit=15.0)
    ok("wlan: service console listening on tcp port %d" % CON_PORT in t and "=DONE" in t, "log over WLAN: %d bytes, tail %r" % (len(t), t[-200:]), bad)
    c2 = w.net_connect(CON_PORT, peer=("192.168.1.51", 40001)); s.run_for(0.5)
    ok(c2 is None or c2.guest_closed, "a second console client was not closed", bad)
    u = con(s, "ver")
    ok("open705 fw" in u, "USB console meanwhile %r" % u[-200:], bad)
    c.close(); s.run_for(0.8)
    ok("wlan: console client ended" in s.ram_log(), "client end not logged", bad)
    c3 = w.net_connect(CON_PORT); s.run_for(0.6)
    g3 = c3.take().decode(errors="replace") if c3 else ""
    ok("service console over WLAN" in g3, "new client greeting %r" % g3[-200:], bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, **stats(s))


def keyed_rig(bad, **kv):
    s = tx_session(profile(tcp_ctrl=1, **kv))
    tf = s.tf
    ok(s.p.call(F.SET_FREQ, F.freq(HZ_TX))[0] == F.OK, "aux SET_FREQ", bad)
    ok(tf.enable(s.p)[0] == F.OK, "txenable", bad)
    ok(wait_up(s), "not UP: %s" % state(s), bad)
    return s


@test
def t_civptt_off():
    """tcp_ctrl=1, civ_ptt=0 (default): CI-V 1C 00 01 -> FA, the transmitter never keyed; 05 still works (control)"""
    bad = []
    s = keyed_rig(bad)
    c = s.w.net_connect(PORT)
    r = civ(s, c, fe(0x1C, 0x00, 0x01), wait=1.0)
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFA, 0xFD]), "1C 00 01 with civ_ptt=0: %s" % r.hex(), bad)
    ok(not tx_on(s) and not s.tf.sctxs(s), "keyed (state %d)" % s.m.mem(s.syms["tx_dbg_state"], 1)[0], bad)
    r = civ(s, c, fe(0x05, *freq_bcd(HZ_TX + 5000)), wait=0.6)
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD]), "05 with tcp_ctrl=1: %s" % r.hex(), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, **stats(s))


def key_by_civ(s, c, bad):
    r = civ(s, c, fe(0x1C, 0x00, 0x01), wait=1.0)
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD]) and tx_on(s), "1C 00 01: %s, state %d, log %s" % (r.hex(), s.m.mem(s.syms["tx_dbg_state"], 1)[0],
       [l for l in s.ram_log().splitlines() if "tx" in l or "ext" in l][-5:]), bad)
    s.run_for(1.0)                                  # kept alive by the CI-V engine's heartbeat
    ok(tx_on(s), "not kept keyed for 1 s (state %d)" % s.m.mem(s.syms["tx_dbg_state"], 1)[0], bad)


@test
def t_ap_loss():
    """wlanptt=1: keyed by CI-V over TCP; the access point disappears -> TX dropped within 300 ms (ext_close -> TX_ABORT, long before
    the 500 ms heartbeat), the TCP session ended, state BACKOFF; the access point back -> joined again (WPA2: the passphrase is held by
    the settings store - before M4's menu it was wiped after the first join and a WPA2 network stayed LOST until a restart)"""
    bad = []
    s = keyed_rig(bad, civ_ptt=1)
    c = s.w.net_connect(PORT)
    key_by_civ(s, c, bad)
    t0 = s.m.t()
    s.w.ap_present = False
    dropped = run_until(s, lambda: not tx_on(s), 1.0)
    dt = s.m.t() - t0
    ok(dropped and dt < 0.3, "TX after the AP loss: dropped %s after %.3f s" % (dropped, dt), bad)
    s.drop_log = [l for l in s.ram_log().splitlines()[-40:] if "tx" in l or "ext" in l or "wlan" in l][-8:]
    ok(not s.tf.sctxs(s), "SCTXS still high", bad)
    s.run_for(1.0)
    ok(state(s) == "BACKOFF" and "wlan link lost" in s.ram_log(), "state %s log %s" % (state(s), [l for l in s.ram_log().splitlines() if "wlan" in l][-4:]), bad)
    t = con(s, "wlan status"); ok("state BACKOFF" in t and "wlan link lost" in t, "status %r" % t[-500:], bad)
    s.w.ap_present = True; t1 = s.m.t()
    ok(wait_up(s, 15.0), "WPA2: not joined again after the AP came back: %s %s" % (state(s), [l for l in s.ram_log().splitlines() if "wlan" in l][-4:]), bad)
    dt2 = s.m.t() - t1
    c2 = s.w.net_connect(PORT); r = civ(s, c2, fe(0x03)) if c2 else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]) and not tx_on(s), "CI-V after the re-join: %s" % r.hex(), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, drop_ms=round(dt * 1000, 1), rejoin_after_s=round(dt2, 2), log=s.drop_log, **stats(s))


@test
def t_client_gone():
    """civ_ptt=1: keyed by CI-V; the client closes its TCP connection -> TX dropped at once; then a new client is served (03)"""
    bad = []
    s = keyed_rig(bad, civ_ptt=1)
    c = s.w.net_connect(PORT)
    key_by_civ(s, c, bad)
    t0 = s.m.t()
    c.close()
    dropped = run_until(s, lambda: not tx_on(s), 1.0)
    dt = s.m.t() - t0
    ok(dropped and dt < 0.3, "TX after the client left: dropped %s after %.3f s" % (dropped, dt), bad)
    s.drop_log = [l for l in s.ram_log().splitlines()[-40:] if "tx" in l or "ext" in l or "wlan" in l][-8:]
    s.run_for(0.5)
    c2 = s.w.net_connect(PORT); r = civ(s, c2, fe(0x03)) if c2 else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]) and not tx_on(s), "new client: %s" % r.hex(), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, drop_ms=round(dt * 1000, 1), log=s.drop_log, **stats(s))


@test
def t_backoff():
    """a wrong passphrase: the AP refuses (2 s), next attempt 10 s later, then 30 s later; no listening port, no stall"""
    bad = []
    s = rx_session(profile(pass_="wrong-fixture-key"), model=lambda w: setattr(w, "passphrase", FIX_PASS))
    s.gap.start()
    joins = lambda: sum(1 for c in s.w.cmdlog if c[0] == 0x8C80)
    ok(run_until(s, lambda: joins() >= 1, 5.0), "no join", bad)
    t1 = s.m.t()
    ok(run_until(s, lambda: state(s) == "BACKOFF", 4.0), "not refused: %s" % state(s), bad)
    ok(run_until(s, lambda: joins() >= 2, 14.0), "no second attempt", bad)
    t2 = s.m.t()
    ok(run_until(s, lambda: state(s) == "BACKOFF", 4.0), "second not refused: %s" % state(s), bad)
    ok(run_until(s, lambda: joins() >= 3, 34.0), "no third attempt", bad)
    t3 = s.m.t()
    d12, d23 = t2 - t1, t3 - t2
    ok(11.0 <= d12 <= 13.5 and 31.0 <= d23 <= 33.5, "attempt spacing %.1f s / %.1f s (want 2 + 10, 2 + 30)" % (d12, d23), bad)
    ok(s.w.net_connect(PORT) is None, "listening without a join", bad)
    t = con(s, "wlan status"); ok("refused" in t and "wrong-fixture-key" not in t, "status %r" % t[-500:], bad)
    ok("wrong-fixture-key" not in s.ram_log(), "the passphrase in the log", bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, spacing_s=[round(d12, 2), round(d23, 2)], **stats(s))


@test
def t_rejoin():
    """an open network: AP lost (state BACKOFF, not LOST), back after 2 s -> joined again after the 10 s back-off, CI-V served again"""
    bad = []
    s = rx_session(profile(pass_=None, security="open"), model=lambda w: setattr(w, "security", "open"))
    ok(wait_up(s), "not UP: %s" % state(s), bad)
    s.w.ap_present = False; s.run_for(0.5)
    ok(state(s) == "BACKOFF", "after the loss: %s" % state(s), bad)
    s.run_for(1.5); s.w.ap_present = True
    t0 = s.m.t()
    ok(wait_up(s, 15.0), "not UP again: %s" % state(s), bad)
    dt = s.m.t() - t0
    c = s.w.net_connect(PORT); r = civ(s, c, fe(0x03)) if c else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V after the re-join: %s" % r.hex(), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, rejoin_after_s=round(dt, 2), **stats(s))


@test
def t_apply():
    """MENU > WLAN changes while UP take effect at once (SETTINGS_PUT -> the RT-core stores, loads and applies): bad values refused
    (nothing changes), wlanport (the client ended, the new port listens, the old one not), wlanctrl=0 (ignored: 05 -> FB), a wrong password
    (joined again: refused -> BACKOFF), the right one (UP again at once, not after the back-off), wlan=0 (module powered down, OFF),
    wlan=1 (UP again)"""
    bad = []; res = {}
    s = rx_session(profile(tcp_ctrl=1), model=lambda w: setattr(w, "passphrase", FIX_PASS))
    w = s.w
    ok(wait_up(s), "not UP: %s" % state(s), bad)
    joins0 = s.ram_log().count("wlan: joining")
    for k, v, want in (("wlanport", "0", F.ERANGE), ("wlanport", "65536", F.ERANGE), ("wlanssid", "x" * 33, F.ERANGE), ("wlanpass", "p" * 64, F.ERANGE),
                       ("wlansec", "wpa3", F.ERANGE), ("wlan", "3", F.ERANGE), ("wlanappass", "short77", F.ERANGE), ("wlanapch", "14", F.ERANGE), ("wlanapch", "0", F.ERANGE), ("wlanapsec", "wep", F.ERANGE), ("wlanscan0", "x", F.EDENIED), ("wlanctrl", "yes", F.ERANGE), ("wlanstat", "UP", F.EDENIED)):
        st = put(s, k, v)
        ok(st == want, "%s=%s: %s (want %s)" % (k, v[:8], st, want), bad)
    s.run_for(0.5)
    ok(state(s) == "UP" and s.ram_log().count("wlan: joining") == joins0 and get(s, "wlanport") == "wlanport=", "a refused value changed something: %s" % state(s), bad)
    # another port
    c = w.net_connect(PORT)
    r = civ(s, c, fe(0x03)) if c else b""                          # (served: the client is the session's now)
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "no client on %d: %s" % (PORT, r.hex()), bad)
    ok(put(s, "wlanport", "50800") == F.OK, "wlanport", bad)
    s.run_for(1.0)
    c2 = w.net_connect(50800); c_old = w.net_connect(PORT)
    ok(c is not None and c.guest_closed and c2 is not None and c_old is None and state(s) == "UP",
       "port change: old client closed %s, new port %s, old port %s, state %s" % (c and c.guest_closed, c2 is not None, c_old is not None, state(s)), bad)
    r = civ(s, c2, fe(0x05, *freq_bcd(7100000)), wait=0.6) if c2 else b""
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD]), "05 with wlanctrl=1 on the new port: %s" % r.hex(), bad)
    # (owner 2026-12-18: TCP control always on) wlanctrl=0 is still accepted from old stores but changes nothing
    ok(put(s, "wlanctrl", "0") == F.OK, "wlanctrl", bad)
    s.run_for(0.3)
    r = civ(s, c2, fe(0x05, *freq_bcd(7110000)), wait=0.6) if c2 else b""
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD]), "05 after wlanctrl=0 (control always on): %s" % r.hex(), bad)
    # a wrong password: joined again, refused; the right one: UP again at once
    t0 = s.m.t()
    ok(put(s, "wlanpass", "wrong-fixture-key") == F.OK, "wlanpass", bad)
    ok(run_until(s, lambda: state(s) == "BACKOFF", 6.0), "wrong password: not refused (%s)" % state(s), bad)
    res["refused_after_s"] = round(s.m.t() - t0, 2)
    t0 = s.m.t()
    ok(put(s, "wlanpass", FIX_PASS) == F.OK, "wlanpass", bad)
    ok(wait_up(s, 5.0), "right password: not UP within 5 s (%s)" % state(s), bad)
    res["up_again_after_s"] = round(s.m.t() - t0, 2)
    # off: the module powered down
    ok(put(s, "wlan", "0") == F.OK, "wlan=0", bad)
    s.run_for(1.0)
    ok(state(s) == "OFF" and not w.running and w.net_connect(50800) is None, "wlan=0: state %s module running %s" % (state(s), w.running), bad)
    t = con(s, "wlan status"); ok("wlan: OFF" in t, "status after wlan=0: %r" % t[-200:], bad)
    ok(get(s, "wlanstat") == "wlanstat=off", "wlanstat after wlan=0: %r" % get(s, "wlanstat"), bad)
    # on again
    t0 = s.m.t()
    ok(put(s, "wlan", "1") == F.OK, "wlan=1", bad)
    ok(wait_up(s, 12.0), "wlan=1: not UP again (%s)" % state(s), bad)
    res["on_again_up_s"] = round(s.m.t() - t0, 2)
    c3 = w.net_connect(50800); r = civ(s, c3, fe(0x03)) if c3 else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V after wlan=1: %s" % r.hex(), bad)
    ok(FIX_PASS not in t and "wrong-fixture-key" not in s.ram_log(), "a password in the log / status", bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, **res, **stats(s))


MENU_PASS = "Ab\\|`~C-d 9"                    # a fixture of the simulated AP (symbols, a space, a backslash), not a real key


def ip_u32(a): return cc3120_net.ip_u32(a)


def wlog(s, n=6): return [l for l in s.ram_log().splitlines() if "wlan" in l][-n:]


def open_wlan(s):
    U.menu_key(s); U.tap(s, *U.MENU_TILE[11])


def choose(s, row, bad, what):
    """the GROUP row `row` (0..4 of the page) opened as a CHOICE, then choice `pick` and OK"""
    U.tap(s, *U.list_row(row)); ok(U.screen(s) == "CHOICE", "%s: CHOICE not shown (%s)" % (what, U.screen(s)), bad)


@test
def t_menu():
    """MENU > WLAN by touch and MULTI (20261216v04: Mode off / station / access point; the rows of the mode only): Mode off shows
    Mode + Status; Mode station (CHOICE + OK) -> rows Mode station / Search networks / SSID (none) / Password (none) / Security WPA /
    WPA2, page 2 TCP port 50705 / CI-V PTT off / Status; the SSID typed on the keyboard (shown as typed), a
    password of 3 characters refused (WPA2: 8..63, nothing sent, the keyboard stays), the password typed on the keyboard (mixed case,
    symbols of both symbol pages, a space; shown all "*"), OK -> "Password ***" -> joined with that password; the Status row
    shows the address; the password never in a screen row, the log, the application's log, a message, the console or a SETTINGS_GET
    answer"""
    bad = []; seen = []
    s = rx_session((), model=lambda w: setattr(w, "passphrase", MENU_PASS))
    s.run_for(0.5)
    open_wlan(s)
    r0 = U.rows(s)
    ok(U.screen(s) == "GROUP" and r0[:2] == ["MENU > WLAN (1/1)", "Mode off"] and r0[2].startswith("Status ") and not r0[3], "WLAN rows (off) %r" % r0[:4], bad)
    choose(s, 0, bad, "Mode")
    rc = U.rows(s)
    ok(rc[:4] == ["CHOOSE WLAN > Mode (1/1)", "off *", "station ", "access point "], "Mode choices %r" % rc[:4], bad)
    U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK)
    r = U.rows(s)
    want = ["MENU > WLAN (1/2)", "Mode station", "Search networks tap: search", "SSID (none)", "Password (none)", "Security WPA / WPA2"]
    ok(U.screen(s) == "GROUP" and r[:6] == want, "WLAN rows (station) %r" % r[:6], bad)
    U.tap(s, *U.GROUP_NEXT); r2 = U.rows(s)
    want2 = ["MENU > WLAN (2/2)", "TCP port 50705", "CI-V PTT off"]           # (owner 2026-12-18: no "TCP control" row, always on)
    ok(r2[:3] == want2 and r2[3].startswith("Status "), "WLAN page 2 rows %r" % r2[:5], bad)
    U.tap(s, *U.GROUP_PREV)
    # the SSID
    U.tap(s, *U.list_row(2))
    ok(U.screen(s) == "KBD" and U.row(s, 0) == "KBD WLAN > SSID", "SSID keyboard: %s %r" % (U.screen(s), U.rows(s)[:3]), bad)
    U.kbd_type(s, "QEMU-AP")
    e_ssid = U.rows(s)[:3]
    ok(e_ssid[1] == "QEMU-AP_", "SSID keyboard shows %r" % e_ssid, bad)
    U.tap(s, *U.KBD_OK)
    ok(U.screen(s) == "GROUP" and U.row(s, 3) == "SSID QEMU-AP", "after OK: %r" % U.rows(s)[:4], bad)
    # the password
    U.tap(s, *U.list_row(3))
    ok(U.screen(s) == "KBD" and U.row(s, 0) == "KBD WLAN > Password" and U.row(s, 1) == "_", "password keyboard: %r" % U.rows(s)[:3], bad)
    n0 = s.u32("net_puts")
    U.kbd_type(s, "Ab1", seen=seen); U.tap(s, *U.KBD_OK)
    m_short = U.msg(s)
    ok(U.screen(s) == "KBD" and "8..63" in m_short and s.u32("net_puts") == n0, "a 3-character WPA2 password: %s msg %r puts %d" % (U.screen(s), m_short, s.u32("net_puts") - n0), bad)
    for _ in range(3): U.tap(s, *U.KBD_DEL)
    U.kbd_type(s, MENU_PASS, seen=seen)
    e_pass = U.rows(s)[:3]
    ok(e_pass[1] == "*" * len(MENU_PASS) + "_", "password keyboard shows %r" % e_pass[1], bad)
    U.tap(s, *U.KBD_OK)
    ok(U.screen(s) == "GROUP" and U.row(s, 4) == "Password ***", "after OK: %r" % U.rows(s)[:5], bad)
    seen.extend(U.rows(s))
    ok(wait_up(s, 15.0), "not UP with the menu's settings: %s %s" % (state(s), wlog(s, 5)), bad)
    U.tap(s, *U.GROUP_NEXT); s.run_for(2.5)
    r3 = U.rows(s)
    ok(r3[3] == "Status joined QEMU-AP, IP 192.168.1.70", "Status row %r" % r3[:5], bad)
    seen.extend(r3)
    c = s.w.net_connect(PORT); rr = civ(s, c, fe(0x03)) if c else b""
    ok(rr[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V through the menu's WLAN: %s" % rr.hex(), bad)
    # never echoed
    g = get(s, "wlanpass")
    t = con(s, "wlan status")
    leaks = [x for x in seen if MENU_PASS in x or MENU_PASS[:3] in x]
    ok(not leaks, "the password on the screen: %r" % leaks[:3], bad)
    ok(g == "wlanpass=***", "SETTINGS_GET wlanpass: %r" % g, bad)
    ok(MENU_PASS not in s.ram_log() and MENU_PASS not in t and not any(MENU_PASS in l for l in U.app_log(s)) and MENU_PASS not in U.msg(s),
       "the password in the log / console / application log / message", bad)
    ok(s.u32("net_puts") == 3, "SETTINGS_PUT of WLAN keys from the menu: %d (want 3: wlan, ssid, pass)" % s.u32("net_puts"), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, rows=r0[:3] + r[:6] + r2[1:5], ssid_editor=e_ssid[1], pass_editor=e_pass[1], status=r3[4], **stats(s))


SCAN_NETS = "Neighbour,Cafe-Open,QEMU-AP"         # (cc3120_net extra_ssids: -57 wpa2, -64 open, -71 wpa2 = QEMU-AP again, weaker)


def scan_model(w):
    w.passphrase = MENU_PASS; w.extra_ssids = SCAN_NETS


@test
def t_menu_scan():
    """MENU > WLAN > Search networks (station mode, nothing set yet): the CHOICE list "searching ..." then the networks sorted by
    RSSI, de-duplicated (QEMU-AP -45 WPA2, Neighbour -57 WPA2, Cafe-Open -64 open); an open one picked: no editor, wlanssid /
    wlansec=open set; searched again, a secured one picked: the password keyboard opens at once (empty), OK -> wlansec=wpa2, the password,
    wlanssid -> joined (UP), the password never shown"""
    bad = []; seen = []
    s = rx_session((), model=scan_model)
    s.run_for(0.5)
    open_wlan(s)
    choose(s, 0, bad, "Mode"); U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK)
    U.tap(s, *U.list_row(1))
    ok(U.screen(s) == "CHOICE" and U.row(s, 0) == "CHOOSE WLAN > Search networks (1/1)", "scan list: %s %r" % (U.screen(s), U.rows(s)[:2]), bad)
    first = U.row(s, 1)
    run_until(s, lambda: U.row(s, 1).startswith("QEMU-AP"), 10.0)
    lst = U.rows(s)[:5]
    ok(first.startswith("searching") and lst[1:4] == ["QEMU-AP -45 dBm WPA2 ", "Neighbour -57 dBm WPA2 ", "Cafe-Open -64 dBm open "] and not lst[4],
       "scan list: first %r then %r" % (first, lst), bad)
    U.tap(s, *U.list_row(2)); U.tap(s, *U.CHOICE_OK)
    s.run_for(0.5)
    g1 = (get(s, "wlanssid"), get(s, "wlansec"))
    ok(U.screen(s) == "GROUP" and g1 == ("wlanssid=Cafe-Open", "wlansec=open") and U.row(s, 3) == "SSID Cafe-Open" and U.row(s, 5) == "Security open",
       "open network picked: %s %s %r" % (U.screen(s), g1, U.rows(s)[:6]), bad)
    U.tap(s, *U.list_row(1))
    run_until(s, lambda: U.row(s, 1).startswith("QEMU-AP"), 10.0)
    U.tap(s, *U.list_row(0)); U.tap(s, *U.CHOICE_OK)
    ok(U.screen(s) == "KBD" and U.row(s, 0) == "KBD WLAN > Password" and U.row(s, 1) == "_", "secured network: no password keyboard (%s %r)" % (U.screen(s), U.rows(s)[:2]), bad)
    U.kbd_type(s, MENU_PASS, seen=seen)
    U.tap(s, *U.KBD_OK)
    seen.extend(U.rows(s))
    ok(wait_up(s, 15.0), "not UP after the pick: %s %s" % (state(s), wlog(s)), bad)
    g2 = dict((k, get(s, k)) for k in ("wlanssid", "wlansec", "wlanpass"))
    ok(g2 == dict(wlanssid="wlanssid=QEMU-AP", wlansec="wlansec=wpa2", wlanpass="wlanpass=***"), "keys after the pick %s" % g2, bad)
    ok(U.screen(s) == "GROUP" and U.row(s, 3) == "SSID QEMU-AP" and U.row(s, 4) == "Password ***", "rows after the pick %r" % U.rows(s)[:6], bad)
    ok(not [x for x in seen if MENU_PASS in x], "the password on the screen", bad)
    ok(MENU_PASS not in s.ram_log(), "the password in the log", bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, first=first, list=lst[1:4], **stats(s))


@test
def t_menu_ap():
    """MENU > WLAN, Mode access point: rows Mode access point / AP SSID IC-705 (the default) / AP password (none) / AP security WPA2 /
    AP channel 6; an AP password of 7 characters typed on the keyboard is refused (a message, nothing sent, the keyboard
    stays; CANCEL); one of 11 -> the access point
    starts; Status "AP IC-705, IP 192.168.59.1"; a TCP client from the AP's network is served"""
    bad = []; seen = []
    s = rx_session(())
    s.run_for(0.5)
    open_wlan(s)
    choose(s, 0, bad, "Mode"); U.tap(s, *U.list_row(2)); U.tap(s, *U.CHOICE_OK)
    r = U.rows(s)
    ok(r[:6] == ["MENU > WLAN (1/2)", "Mode access point", "AP SSID IC-705", "AP password (none)", "AP security WPA2", "AP channel 6"], "AP rows %r" % r[:6], bad)
    n0 = s.u32("net_puts")
    U.tap(s, *U.list_row(2)); U.kbd_type(s, "short12", seen=seen); U.tap(s, *U.KBD_OK)
    m = U.msg(s)
    ok(U.screen(s) == "KBD" and s.u32("net_puts") == n0 and "8..63" in m, "a 7-character AP password: %s puts %d msg %r" % (U.screen(s), s.u32("net_puts") - n0, m), bad)
    U.tap(s, *U.KBD_CANCEL)
    ok(U.screen(s) == "GROUP" and U.row(s, 3) == "AP password (none)", "a 7-character AP password: puts %d msg %r rows %r" % (s.u32("net_puts") - n0, m, U.rows(s)[:4]), bad)
    U.tap(s, *U.list_row(2)); U.kbd_type(s, MENU_PASS, seen=seen); U.tap(s, *U.KBD_OK)
    ok(U.row(s, 3) == "AP password ***", "AP password row %r" % U.rows(s)[:4], bad)
    ok(wait_up(s, 15.0), "access point not UP: %s %s" % (state(s), wlog(s)), bad)
    U.tap(s, *U.GROUP_NEXT); s.run_for(2.5)
    r2 = U.rows(s)
    ok(r2[3] == "Status AP IC-705, IP 192.168.59.1", "Status row %r" % r2[:5], bad)
    w = s.w
    ok(w.role == 2 and w.ap_ssid == "IC-705" and w.ap_key == MENU_PASS and w.ap_sec == 2 and w.ap_chan == 6, "module: %s" % w.ap_info(), bad)
    c = w.net_connect(PORT, peer=("192.168.59.10", 40000)); rr = civ(s, c, fe(0x03)) if c else b""
    ok(rr[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V through the access point: %s" % rr.hex(), bad)
    ok(get(s, "wlanappass") == "wlanappass=***" and not [x for x in seen if MENU_PASS in x or "short12" in x], "AP password shown", bad)
    ok(MENU_PASS not in s.ram_log(), "the AP password in the log", bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, rows=r[:6], status=r2[4], msg=m, **stats(s))


@test
def t_ap():
    """wlan=2 (access point): the module's role set to AP with SSID / WPA2 key / channel 11 / the DHCP pool .10-.19 / address
    192.168.59.1 (one restart), no station join; wlanstat "AP <ssid>, IP 192.168.59.1"; a station joins the AP (its DHCP lease logged);
    a TCP client from it on 50705: CI-V 03 and 05 (wlanctrl=1), wlanstat ", client"; wlanappass answered "***", never logged; the
    longest wlansvc_poll() pass while the AP starts and serves"""
    bad = []
    cfg = [("wlanapssid", "OPEN705-TEST"), ("wlanappass", FIX_AP_PASS), ("wlanapch", "11"), ("wlanctrl", "1"), ("wlan", "2")]
    s = rx_session(cfg)
    w = s.w; t0 = s.m.t()
    ok(wait_up(s), "not UP: %s %s" % (state(s), wlog(s)), bad)
    t_up = s.m.t() - t0
    ok(w.role == 2 and w.ap_up and w.ap_ssid == "OPEN705-TEST" and w.ap_key == FIX_AP_PASS and w.ap_sec == 2 and w.ap_chan == 11 and w.ap_ip == ip_u32(AP_IP)
       and w.dhcp_start == ip_u32("192.168.59.10"), "module: %s" % w.ap_info(), bad)
    ok(0x8C80 not in [c[0] for c in w.cmdlog], "a station join was sent in AP mode", bad)
    st = get(s, "wlanstat")
    ok(st == "wlanstat=AP OPEN705-TEST, IP 192.168.59.1", "wlanstat %r" % st, bad)
    w.ap_client_set("02:00:00:70:05:0a", FIX_AP_PASS); s.run_for(2.0)
    ok("station 02:00:00:70:05:0a joined" in s.ram_log() and "has address 192.168.59.10" in s.ram_log(), "station join not seen: %s" % wlog(s), bad)
    c = w.net_connect(PORT, peer=("192.168.59.10", 40000))
    ok(c is not None, "nothing listens on tcp %d in AP mode" % PORT, bad)
    r = civ(s, c, fe(0x03)) if c else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V 03 through the AP: %s" % r.hex(), bad)
    r = civ(s, c, fe(0x05, *freq_bcd(7100000)), wait=0.6) if c else b""
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD]), "CI-V 05 through the AP: %s" % r.hex(), bad)
    st2 = get(s, "wlanstat")
    ok(st2 == "wlanstat=AP OPEN705-TEST, IP 192.168.59.1, client", "wlanstat with a client %r" % st2, bad)
    g = dict((k, get(s, k)) for k in ("wlanappass", "wlanapssid", "wlanapch", "wlanapsec", "wlan"))
    ok(g == dict(wlanappass="wlanappass=***", wlanapssid="wlanapssid=OPEN705-TEST", wlanapch="wlanapch=11", wlanapsec="wlanapsec=", wlan="wlan=2"), "GET %s" % g, bad)
    t = con(s, "wlan status")
    ok("access point" in t and AP_IP in t and FIX_AP_PASS not in t, "wlan status %r" % t[-600:], bad)
    ok(FIX_AP_PASS not in s.ram_log(), "the AP password in the log", bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, up_after_s=round(t_up, 2), get=g, status=[l.strip() for l in t.splitlines() if "wlan:" in l][:4], **stats(s))


@test
def t_ap_refuse():
    """wlan=2 with WPA2 (the default) and no AP password: never powered, wlanstat says why; an AP password of 7 characters and one of
    64: ERANGE, nothing stored; wlanapsec=open -> an open access point (IC-705, the default SSID) comes up"""
    bad = []
    s = rx_session([("wlan", "2")])
    s.run_for(2.0)
    st = get(s, "wlanstat")
    ok(state(s) == "OFF" and not s.wl_powered and st and "AP password" in st, "no AP password: state %s powered %s wlanstat %r" % (state(s), s.wl_powered[:1], st), bad)
    for v in ("short77", "p" * 64, "\x7f" * 9):
        ok(put(s, "wlanappass", v) in (F.ERANGE, F.EINVAL), "wlanappass of %d characters taken" % len(v), bad)
    ok(get(s, "wlanappass") == "wlanappass=", "something stored: %r" % get(s, "wlanappass"), bad)
    ok(put(s, "wlanapsec", "open") == F.OK, "wlanapsec=open", bad)
    ok(wait_up(s), "open AP not UP: %s %s" % (state(s), wlog(s)), bad)
    ok(s.w.role == 2 and s.w.ap_sec == 0 and s.w.ap_ssid == "IC-705", "module %s" % s.w.ap_info(), bad)
    ok(get(s, "wlanstat") == "wlanstat=AP IC-705, IP 192.168.59.1", "wlanstat %r" % get(s, "wlanstat"), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, why=st, **stats(s))


@test
def t_mode_switch():
    """station and access-point settings are separate: UP as a station; wlan=2 -> the module restarted in the AP role, AP UP, the
    station keys unchanged; wlan=1 -> the station role again, joined QEMU-AP, the AP keys unchanged; a client in each mode"""
    bad = []; res = {}
    cfg = profile(tcp_ctrl=1, ap_ssid="OPEN705-TEST", ap_pass=FIX_AP_PASS, ap_ch="3")
    s = rx_session(cfg, model=lambda w: setattr(w, "passphrase", FIX_PASS))
    w = s.w
    ok(wait_up(s), "station not UP: %s" % state(s), bad)
    sta_keys = ("wlanssid", "wlanpass", "wlansec")
    ap_keys = ("wlanapssid", "wlanappass", "wlanapch")
    g_sta = dict((k, get(s, k)) for k in sta_keys + ap_keys)
    t0 = s.m.t()
    ok(put(s, "wlan", "2") == F.OK, "wlan=2", bad)
    ok(run_until(s, lambda: state(s) == "UP" and w.role == 2 and w.ap_up, 12.0), "AP not UP after the switch: %s %s" % (state(s), wlog(s)), bad)
    res["to_ap_s"] = round(s.m.t() - t0, 2)
    ok(get(s, "wlanstat") == "wlanstat=AP OPEN705-TEST, IP 192.168.59.1" and w.ap_chan == 3, "AP: %r %s" % (get(s, "wlanstat"), w.ap_info()), bad)
    c = w.net_connect(PORT, peer=("192.168.59.10", 40000)); r = civ(s, c, fe(0x03)) if c else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V in AP mode: %s" % r.hex(), bad)
    g_ap = dict((k, get(s, k)) for k in sta_keys + ap_keys)
    ok(g_ap == g_sta, "keys changed by the switch to AP: %s -> %s" % (g_sta, g_ap), bad)
    t0 = s.m.t()
    ok(put(s, "wlan", "1") == F.OK, "wlan=1", bad)
    ok(c is None or c.guest_closed, "the AP client not ended by the switch", bad)
    ok(run_until(s, lambda: state(s) == "UP" and w.role == 0 and w.connected, 15.0), "station not UP again: %s %s" % (state(s), wlog(s)), bad)
    res["to_sta_s"] = round(s.m.t() - t0, 2)
    ok(get(s, "wlanstat") == "wlanstat=joined QEMU-AP, IP 192.168.1.70", "wlanstat %r" % get(s, "wlanstat"), bad)
    c2 = w.net_connect(PORT); r = civ(s, c2, fe(0x03)) if c2 else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V as a station again: %s" % r.hex(), bad)
    g_sta2 = dict((k, get(s, k)) for k in sta_keys + ap_keys)
    ok(g_sta2 == g_sta, "keys changed by the switch back: %s" % g_sta2, bad)
    ok(FIX_AP_PASS not in s.ram_log(), "the AP password in the log", bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, keys=g_sta, **res, **stats(s))


def scan_wait(s, limit=10.0):
    run_until(s, lambda: get(s, "wlanscan") not in ("wlanscan=busy", None), limit)
    n = get(s, "wlanscan")
    lst = [get(s, "wlanscan%d" % i) for i in range(4)]
    return n, lst


@test
def t_scan():
    """station mode with no SSID (the first set-up): the module is off; wlanscan=1 powers it in the station role and scans (the
    RT-core's non-blocking steps); GET wlanscan "busy" then the count, wlanscan0..: "rssi,security,ssid" sorted by RSSI and
    de-duplicated; the pick (wlansec, wlanpass, wlanssid) joins at once; a scan while UP leaves the link and its client alone; in AP
    mode and with WLAN off wlanscan=1 is refused (ESTATE) and wlanscan says why"""
    bad = []; res = {}
    s = rx_session([("wlan", "1")], model=lambda w: (setattr(w, "passphrase", FIX_PASS), setattr(w, "extra_ssids", SCAN_NETS)))
    w = s.w
    s.run_for(1.0)
    ok(state(s) == "OFF" and not s.wl_powered, "module powered without an SSID: %s" % state(s), bad)
    ok(get(s, "wlanscan") == "wlanscan=", "wlanscan before any scan %r" % get(s, "wlanscan"), bad)
    ok(put(s, "wlanscan", "1") == F.OK, "wlanscan=1", bad)
    busy = get(s, "wlanscan")
    n, lst = scan_wait(s)
    res["first"] = dict(busy=busy, n=n, list=lst)
    ok(busy == "wlanscan=busy" and n == "wlanscan=3" and lst == ["wlanscan0=-45,wpa2,QEMU-AP", "wlanscan1=-57,wpa2,Neighbour", "wlanscan2=-64,open,Cafe-Open", "wlanscan3="],
       "scan: %s" % res["first"], bad)
    ok(w.role == 0 and 0x8C8C in [c[0] for c in w.cmdlog] and w.scan_policy == (0, 0), "module: role %s scan policy %s" % (w.role, w.scan_policy), bad)
    ok(get(s, "wlanstat") is not None and get(s, "wlanscan") == "wlanscan=3", "result kept", bad)
    t0 = s.m.t()
    for k, v in (("wlansec", "wpa2"), ("wlanpass", FIX_PASS), ("wlanssid", "QEMU-AP")): ok(put(s, k, v) == F.OK, k, bad)
    ok(wait_up(s, 8.0), "not UP after the pick: %s %s" % (state(s), wlog(s)), bad)
    res["up_after_pick_s"] = round(s.m.t() - t0, 2)
    c = w.net_connect(PORT)
    ok(put(s, "wlanscan", "1") == F.OK, "wlanscan=1 while UP", bad)
    n2, lst2 = scan_wait(s)
    ok(n2 == "wlanscan=3" and state(s) == "UP" and w.connected and c is not None and not c.guest_closed, "scan while UP: %s %s state %s" % (n2, lst2, state(s)), bad)
    r = civ(s, c, fe(0x03)) if c else b""
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "the client after the scan: %s" % r.hex(), bad)
    for mode, want in (("2", "wlanscan=station mode only"), ("0", "wlanscan=station mode only")):
        put(s, "wlan", mode); s.run_for(1.0)
        st = put(s, "wlanscan", "1")
        ok(st == F.ESTATE and get(s, "wlanscan") == want, "wlan=%s: wlanscan=1 -> %s, %r" % (mode, st, get(s, "wlanscan")), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, **res, **stats(s))


@test
def t_budget():
    """the settings store's payload with EVERY key at its longest (the application's managed keys - main/firmware/app/menu.c - plus the WLAN and
    Bluetooth keys: SSID 32, password 63, AP SSID 32, AP password 63, BT name 16, PIN 16, port 65535): all taken (no ENOSPC), the text <=
    2032 bytes (20261216v04: block S 2 KiB); measured
    in the EEP_WRITE_ENABLE=1 image (FW_FWM_EEPW / out/open705_fw_eepw.fwm) on test_fw_settings' EEPROM pair, from the committed copy"""
    import test_fw_settings as TS
    bad = []
    s = TS.new()
    longest = ["bl=100", "theme=phosphor", "home=analog", "aa=1", "bootmute=1", "af=255", "mute=1", "aflimit=255", "agc=slow", "step=1000000",
               "mstep=100000", "dialdiv=8", "scope3d=1", "scopeauto=1", "wfmap=classic", "range=75", "wfspeed=5", "speed3d=5", "scopeacc=peak",
               "smooth=4", "meterstyle=needle", "meterdyn=analog", "pep=1", "smeterdbm=1", "widespan=1", "rows3d=96", "depth3d=80", "amp3d=60"] \
        + ["xvtr%d=v2,XVTR-NAME,470000,300000000,-99999,500,10000" % i for i in range(1, 5)] \
        + ["cwprac=1", "cwmode=3", "cwwpm=50", "cwweight=75", "cwratio=45", "cwrev=1", "cwpitch=900", "cwlevel=100", "txpower=100", "cwbkin=100",
           "micgain=100", "micssb=100", "micam=100", "micfm=100", "micbtssb=100", "micbtam=100", "micbtfm=100", "ssbbw=2400", "eqtx=1", "eqtxl=-10", "eqtxm=-10", "eqtxh=-10", "eqrx=1", "eqrxl=-10", "eqrxm=-10", "eqrxh=-10", "micgate=1"] \
        + ["wlan=0", "wlanssid=" + "S" * 32, "wlanpass=" + "P" * 63, "wlansec=wpa2", "wlanport=65535", "wlanctrl=1", "wlanptt=1",
           "wlanapssid=" + "A" * 32, "wlanappass=" + "Q" * 63, "wlanapsec=wpa2", "wlanapch=13",
           "bt=0", "btname=" + "N" * 16, "btpin=" + "1" * 16, "btctrl=1", "btptt=1",
           "mycall=SP6ABCD/QRPP", "mygrid=JO81lc", "pskrep=1", "wsprnet=1"]          # (20261218: MENU > Spots, a 12-character call)
    sts = {}; sess = [s]
    for i, kv in enumerate(longest):                    # (at most 32 commits per power-up: a "reboot" on the same EEPROM every 30 keys)
        if i and i % 30 == 0:
            TS.end(s, bad)
            s = TS.new(halves=s.pair.halves_mem, card=s.card, run=0.6); sess.append(s)
        st = TS.put(s, kv, t=0.03)[0]
        if st != F.OK: sts[kv.split("=")[0]] = st
    ok(not sts, "refused: %s" % sts, bad)
    cur = max(((TS.copy(s.pair, d)[0] or {}).get("seq", -1), d) for d in (0x51, 0x53))[1]
    h, text = TS.copy(s.pair, cur)
    ln = h and h["len"]
    ok(ln is not None and ln <= 2032, "payload %s bytes" % ln, bad)
    dflt = dict(TS.key_tables()[1])         # (20261222v92: a line that equals the application's default is not stored: its key is missing, the value is the default)
    ok(text and all(kv + "\n" in text or dflt.get(kv.partition("=")[0]) == kv.partition("=")[2] for kv in longest), "a key missing from the committed copy: %s" % [kv for kv in longest if kv + "\n" not in (text or "") and dflt.get(kv.partition("=")[0]) != kv.partition("=")[2]], bad)
    for x in sess:
        txt = x.ram_log()
        ok("P" * 63 not in txt and "Q" * 63 not in txt and "1" * 16 not in txt, "the password / PIN in the log: %s" % [l for l in txt.splitlines() if "PPPP" in l or "1111111111111111" in l][:2], bad)
    ok(TS.get(s, "wlanpass") == "wlanpass=***" and TS.get(s, "wlanappass") == "wlanappass=***" and TS.get(s, "btpin") == "btpin=***" and TS.get(s, "wlanssid") == "wlanssid=" + "S" * 32, "GET after the budget", bad)
    TS.end(s, bad)
    return dict(passed=not bad, bad=bad, payload_bytes=ln, spare=(2032 - ln) if ln else None, keys=len(longest), sessions=len(sess))


# ================================================================ 20261218: MENU > Spots (rtcore/spot.c; the reporting itself: fw-digi spot_psk / spot_wspr)
@test
def t_spot_menu():
    """MENU > Spots by touch (tile 15): My call (not set) / My locator auto (GPS) / Locator in use none (no GPS fix: gpson off) / PSKReporter
    off / WSPRnet (WSPR) off, page 2 Status; the call typed in small letters on the keyboard comes out in capitals (SQ6EMM, stored so); a
    3-character locator refused in the menu (the keyboard stays, nothing sent), JO81LC taken, stored JO81lc, Locator in use JO81lc (manual);
    PSKReporter on (CHOICE) -> pskrep=1; the Status row = spotstat (no WLAN link here); the locator emptied on the keyboard -> mygrid=auto;
    the keys through SETTINGS_PUT: a call without a digit / a locator out of range / pskrep=2 ERANGE, spotstat / spotloc read only EDENIED"""
    bad = []
    s = rx_session(())
    s.run_for(0.5)
    U.menu_key(s); U.tap(s, *U.MENU_TILE[14]); s.run_for(1.3)
    r = U.rows(s)
    ok(U.screen(s) == "GROUP" and r[:3] == ["MENU > Spots (1/2)", "My call (not set)", "My locator auto (GPS)"] and r[3].startswith("Locator in use none: GPS has no fix")
       and r[4:6] == ["PSKReporter off", "WSPRnet (WSPR) off"], "Spots rows %r" % r[:6], bad)
    U.tap(s, *U.list_row(0))
    ok(U.screen(s) == "KBD" and U.row(s, 0) == "KBD Spots > My call", "call keyboard: %s %r" % (U.screen(s), U.rows(s)[:2]), bad)
    U.kbd_type(s, "sq6emm")
    e_call = U.row(s, 1)
    ok(e_call == "SQ6EMM_", "the call keyboard shows %r" % e_call, bad)
    U.tap(s, *U.KBD_OK); s.run_for(0.3)
    ok(U.screen(s) == "GROUP" and U.row(s, 1) == "My call SQ6EMM" and get(s, "mycall") == "mycall=SQ6EMM", "after OK: %r key %r" % (U.rows(s)[:3], get(s, "mycall")), bad)
    U.tap(s, *U.list_row(1))
    n0 = s.u32("net_puts")
    U.kbd_type(s, "jo8"); U.tap(s, *U.KBD_OK)
    m = U.msg(s)
    ok(U.screen(s) == "KBD" and "4 or 6" in m and s.u32("net_puts") == n0, "a 3-character locator: %s msg %r puts %d" % (U.screen(s), m, s.u32("net_puts") - n0), bad)
    U.kbd_type(s, "1lc"); U.tap(s, *U.KBD_OK); s.run_for(1.3)
    ok(U.row(s, 2) == "My locator JO81lc" and get(s, "mygrid") == "mygrid=JO81lc" and U.row(s, 3) == "Locator in use JO81lc (manual)",
       "locator rows %r key %r" % (U.rows(s)[2:4], get(s, "mygrid")), bad)
    choose(s, 3, bad, "PSKReporter")
    U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK); s.run_for(0.3)
    ok(U.row(s, 4) == "PSKReporter on" and get(s, "pskrep") == "pskrep=1", "PSKReporter row %r key %r" % (U.row(s, 4), get(s, "pskrep")), bad)
    U.tap(s, *U.GROUP_NEXT); s.run_for(1.3)
    r2 = U.rows(s)
    ok(r2[1].startswith("Status PSK no WLAN link") and "WSPRnet off" in r2[1], "Status row %r" % r2[:2], bad)
    t = con(s, "spot stat")
    ok("receiver SQ6EMM, locator JO81lc (manual), mygrid=JO81lc" in t and "PSKReporter: no WLAN link" in t and "WSPRnet: off" in t, "spot stat %r" % t[-500:], bad)
    U.tap(s, *U.GROUP_PREV)
    U.tap(s, *U.list_row(1))
    for _ in range(6): U.tap(s, *U.KBD_DEL)
    U.tap(s, *U.KBD_OK); s.run_for(1.3)
    ok(U.row(s, 2) == "My locator auto (GPS)" and get(s, "mygrid") == "mygrid=auto" and U.row(s, 3).startswith("Locator in use none: GPS has no fix"),
       "the locator emptied: rows %r key %r" % (U.rows(s)[2:4], get(s, "mygrid")), bad)
    sts = {kv: put(s, *kv.split("=", 1)) for kv in ("mycall=SPABC", "mycall=JO81", "mygrid=ZZ99", "mygrid=JO81L", "pskrep=2", "spotstat=x", "spotloc=x", "wsprnet=1", "mygrid=AUTO")}
    ok(sts == {"mycall=SPABC": F.ERANGE, "mycall=JO81": F.ERANGE, "mygrid=ZZ99": F.ERANGE, "mygrid=JO81L": F.ERANGE, "pskrep=2": F.ERANGE,
               "spotstat=x": F.EDENIED, "spotloc=x": F.EDENIED, "wsprnet=1": F.OK, "mygrid=AUTO": F.OK}, "SETTINGS_PUT %s" % sts, bad)
    ok(get(s, "mycall") == "mycall=SQ6EMM" and get(s, "mygrid") == "mygrid=auto", "keys after the refusals: %r %r" % (get(s, "mycall"), get(s, "mygrid")), bad)
    ok("no locator: GPS has no fix" in (get(s, "spotstat") or ""), "spotstat %r" % get(s, "spotstat"), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, rows=r[:6], call_editor=e_call, status=r2[1], puts=sts)


def maiden(lat, lon):
    """the reference Maidenhead locator (6 characters, AA00aa) of a position, degrees north / east"""
    lon, lat = lon + 180.0, lat + 90.0
    return "%c%c%d%d%c%c" % (65 + int(lon // 20), 65 + int(lat // 10), int(lon % 20 // 2), int(lat % 10), 97 + int(lon % 2 * 12), 97 + int(lat % 1 * 24))


def poll_key(s, k, want, limit, step=0.5):
    """SETTINGS_GET k every `step` s until it answers `want` (or limit seconds)"""
    t_end = s.m.t() + limit
    while s.m.t() < t_end:
        if get(s, k) == want: return True
        s.run_for(step)
    return get(s, k) == want


@test
def t_spot_gps():
    """mygrid=auto (owner 2026-12-18, the default): the locator from the GPS fix (gpson=1, the receiver model of the rig): no fix -> spotloc
    "none: GPS has no fix", spotstat "no locator: GPS has no fix"; a fix at 52.2297 N 21.0122 E -> KO02mf (GPS) = the reference formula; the
    receiver moved to 51.1 N 17.03 E -> JO81mc (GPS) within seconds; a manual locator wins (JO81lc (manual)); mygrid=auto -> GPS again;
    gpson=0 -> no locator. The locator / source in `spot stat`. (The receiver record carrying it: fw-digi spot_psk.)"""
    bad = []; res = {}
    s = rx_session(())
    gm = s.board.gps
    gm.fix = False
    configure(s, [("gpson", "1"), ("mycall", "SQ6EMM"), ("pskrep", "1")], bad)
    s.run_for(6.0)
    res["nofix"] = (get(s, "spotloc"), get(s, "spotstat"))
    ok(res["nofix"][0] == "spotloc=none: GPS has no fix (mygrid=auto)" and "no locator: GPS has no fix" in res["nofix"][1], "without a fix: %s" % (res["nofix"],), bad)
    gm.fix = True
    want = maiden(gm.lat, gm.lon)
    ok(poll_key(s, "spotloc", "spotloc=%s (GPS)" % want, 15.0), "spotloc %r, want %s (GPS)" % (get(s, "spotloc"), want), bad)
    res["fix"] = get(s, "spotloc")
    gm.lat, gm.lon = 51.1, 17.03
    want2 = maiden(gm.lat, gm.lon)
    ok(want2 == "JO81mc" and poll_key(s, "spotloc", "spotloc=%s (GPS)" % want2, 5.0), "moved: spotloc %r, want %s (GPS)" % (get(s, "spotloc"), want2), bad)
    t = con(s, "spot stat")
    ok("locator %s (GPS), mygrid=auto" % want2 in t, "spot stat %r" % t[-500:], bad)
    ok(put(s, "mygrid", "JO81lc") == F.OK and get(s, "spotloc") == "spotloc=JO81lc (manual)", "manual: %r" % get(s, "spotloc"), bad)
    ok(put(s, "mygrid", "auto") == F.OK and get(s, "spotloc") == "spotloc=%s (GPS)" % want2, "auto again: %r" % get(s, "spotloc"), bad)
    ok(put(s, "gpson", "0") == F.OK, "gpson=0", bad)
    s.run_for(2.0)
    res["gps_off"] = get(s, "spotloc")
    ok(res["gps_off"] == "spotloc=none: GPS has no fix (mygrid=auto)", "gpson=0: %r" % res["gps_off"], bad)
    ok(any("spot: locator %s (GPS)" % want2 in l for l in s.ram_log().splitlines()), "no log line of the new locator", bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, want=[want, want2], **res)



# ================================================================ 20261217v01
@test
def t_ap_why():
    """the settings log lines say each role's OWN reason (radio 20261216v06: a station password under 8 characters made the AP line read
    "not usable - WPA2 password shorter than 8 characters"): station mode with a 5-character WPA2 password -> the station line says so,
    the AP line not; access-point mode with WPA2 and no AP password -> the AP line says "AP password not set", the station line not"""
    bad = []; res = {}
    s = rx_session([("wlan", "1"), ("wlanssid", "QEMU-AP"), ("wlansec", "wpa2"), ("wlanpass", "abcde")])
    s.run_for(0.5)
    def lines():
        lg = s.ram_log().splitlines()
        sta = [l for l in lg if "wlan: settings: wlan=" in l][-1:]
        ap = [l for l in lg if "wlan: settings: AP" in l][-1:]
        return (sta[0] if sta else ""), (ap[0] if ap else "")
    sta, ap = lines(); res["sta_short"] = [sta, ap]
    ok("WPA2 password shorter than 8 characters" in sta, "station line %r (want the station's reason)" % sta, bad)
    ok(ap and "not usable" not in ap, "AP line %r (want no reason: the AP settings are fine)" % ap, bad)
    ok("abcde" not in s.ram_log(), "the password is in the log", bad)
    for k, v in (("wlanpass", FIX_PASS), ("wlanapsec", "wpa2"), ("wlan", "2")): put(s, k, v)
    s.run_for(0.5)
    sta, ap = lines(); res["ap_nopass"] = [sta, ap]
    ok("AP password not set" in ap, "AP line %r (want the AP's reason)" % ap, bad)
    ok("not usable" not in sta, "station line %r (want no reason)" % sta, bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_scan_off():
    """station mode with no SSID: a scan powers the module, nobody picks a network -> after the idle time (wlansvc_idle_off_ms, 60 s;
    3 s here) the module is powered down WITHOUT stalling the main loop (radio 20261216v06: `wlan status` poll max 294901 us = sl_Stop +
    its event + the 200 ms reset hold in one pass): sl_Stop, its event, nHIB / nRESET low, 200 ms, supply off as steps; every
    wlansvc_poll() pass (also the scan's) under 20 ms; a new scan afterwards powers it up again and scans"""
    bad = []; res = {}
    s = rx_session([("wlan", "1")], model=lambda w: setattr(w, "extra_ssids", SCAN_NETS))
    s.m.uc.mem_write(s.syms["wlansvc_idle_off_ms"], struct.pack("<I", 3000))
    w = s.w
    ok(put(s, "wlanscan", "1") == F.OK, "wlanscan=1", bad)
    n, lst = scan_wait(s)
    ok(n == "wlanscan=3", "scan: %s %s" % (n, lst), bad)
    b = s.board
    ok(run_until(s, lambda: b.gpio.driven(2, 0) != 1 and "module off" in s.ram_log(), 8.0), "not powered down after the idle time: %s" % wlog(s), bad)
    lg = s.ram_log()
    ok("no network picked after the scan" in lg and "sl_Stop" in lg, "log %s" % wlog(s, 8), bad)
    res.update(stats(s)); res["scan_us_max"] = s.u32("wlansvc_scan_us_max")
    ok(res["poll_max_us"] < 20000, "wlansvc_poll() took %d us (want < 20 ms: the power-down in steps)" % res["poll_max_us"], bad)
    ok(res["scan_us_max"] < 20000, "a scan step took %d us" % res["scan_us_max"], bad)
    ok(put(s, "wlanscan", "1") == F.OK, "wlanscan=1 again", bad)
    n2, lst2 = scan_wait(s)
    ok(n2 == "wlanscan=3", "second scan: %s %s" % (n2, lst2), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_civ_full():
    """20261223v04 (owner: the full CI-V set on every interface): CI-V over the WLAN TCP port (open705's raw CI-V stream; the stock radio's
    RS-BA1 UDP protocol is not implemented, docs/CIV.md) - 7F 00 identify, 1A 05 0131 read, 7F 01 read; a change of the frequency by
    the aux port -> the transceive frame FE FE 00 A4 00 <freq> FD reaches the TCP client; no echo on TCP (the stock radio has no
    echo setting for the network)"""
    import test_fw_civ as TC
    bad = []
    s = rx_session(profile())
    ok(wait_up(s), "not UP: %s" % state(s), bad)
    c = s.w.net_connect(PORT)
    if c is None: common(s, bad); return dict(passed=False, bad=bad + ["no TCP"])
    r = civ(s, c, fe(0x7F, 0x00)); ok(TC.ident_ok(r), "7F 00 over TCP: %s" % r.hex(), bad)
    r = civ(s, c, fe(0x1A, 0x05, 0x01, 0x31)); ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x1A, 0x05, 0x01, 0x31, 0x01, 0xFD]), "0131: %s" % r.hex(), bad)
    r = civ(s, c, fe(0x7F, 0x01)); ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x7F, 0x01, 0x00, 0xFD]), "7F 01: %s" % r.hex(), bad)
    s.port.call(F.SET_FREQ, F.freq(7090000)); s.run_for(1.0)
    r = c.take()
    ok(bytes([0xFE, 0xFE, 0x00, 0xA4, 0x00] + freq_bcd(7090000) + [0xFD]) in r, "transceive over TCP: %s" % r.hex(), bad)
    common(s, bad)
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
        print("%s fw-wlan/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-wlan: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
