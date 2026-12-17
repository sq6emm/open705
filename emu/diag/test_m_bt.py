#!/usr/bin/env python3
"""Emulation tests of the Bluetooth module driver (main/diag/m_bt.c, console prefix `bt`, test group m_bt).

    scripts/dk.sh test python3 emu/diag/test_m_bt.py [test ...]

The module is models/m_bt_model.py: the QEMU model bt_hrm1016.c with its emulated peers (headset
"ICOM BT-VS3", phone "QEMU-PHONE"), plus options for the parts of the stock protocol QEMU does not
produce. Every test checks the frames the module received (model.frames, exact bytes), the console
text, and the board policy (Session.problems())."""
import json, os, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig
from rig import Session, ROOT
sys.path.insert(0, os.path.join(HERE, "models"))
import m_bt_model

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

HS = "00:90:C7:0B:70:01"; PH = "02:51:45:4D:55:02"
HS_BD = bytes.fromhex(HS.replace(":", "")); PH_BD = bytes.fromhex(PH.replace(":", ""))


def boot(**opt):
    s = Session(flags=3, setup=m_bt_model.attach)
    for k, v in opt.items(): setattr(s.board.bt, k, v)
    return s, s.board.bt, []

def sent(m, start=0):
    """requests the module got since index start, as hex strings `cmd payload`"""
    return [("%02x %s" % (c, p.hex(" "))).strip() for c, p in m.frames[start:]]

def wait_out(s, token, seconds=8):
    """console text up to an asynchronous line"""
    t = s._until(token, int(seconds * 60_000_000), 2000); s.out += t
    return t

def finish(s, m, bad):
    g = s.board.gpio
    t = s.cmd("bt down")
    ok(g.driven(4, 10) in (None, 0) and g.driven(4, 11) in (None, 0), "BTPWS/BTRST left %s/%s" % (g.driven(4, 10), g.driven(4, 11)), bad)
    ok(not m.running, "module still running after bt down", bad)
    ok(g.fn(7, 1) == 0 and g.fn(7, 2) == 0, "SCIF4 pins left in alternate function", bad)
    bad += s.problems()

def paired(s, m, bad, data=True, headset=True):
    """bring the module up with the radio on and both peers paired (through the console)"""
    t = s.cmd("bt up") + s.cmd("bt on")
    if headset:
        t += s.cmd("bt search headset"); t += s.cmd("bt pair 1")
        ok("paired " + HS in t, "headset pairing: %s" % t[-300:], bad)
    if data:
        t += s.cmd("bt search data"); t += s.cmd("bt pair 1"); t += s.cmd("bt accept")
        ok("paired " + PH in t, "data pairing: %s" % t[-300:], bad)
    return t


@test
def t_up_down():
    """bt up = stock boot sequence without the radio enable; bt info; bt down = 00, reply, power off"""
    s, m, bad = boot(); g = s.board.gpio
    t = s.cmd("bt status"); ok("off" in t, "status before up: %s" % t, bad)
    t = s.cmd("bt up")
    ok(sent(m) == ["18 00 00 00 00", "0f", "12", "0e 00", "0e 01", "0c"], "boot requests %s" % sent(m), bad)
    for needle in ("version '1.12'", "00:90:C7:70:05:02", "class 240408", "'ICOM BT(IC-705)'", "paired 0", "radio off"):
        ok(needle in t, "bt up lacks %r: %s" % (needle, t), bad)
    ok(m.running and m.enabled is None, "running %s enabled %s" % (m.running, m.enabled), bad)
    ok(g.driven(5, 7) == 1, "CPU_DEMP (P5_7) not high: %s" % g.driven(5, 7), bad)
    t = s.cmd("bt up"); ok("already up" in t, "second bt up: %s" % t, bad)
    t = s.cmd("bt info"); ok("1.12" in t and "ICOM BT(IC-705)" in t and "BT_DEMP 1" in t, "info: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt down")
    ok(sent(m, n) == ["00"], "power-down requests %s" % sent(m, n), bad)
    ok("powered down" in t and "00 answered" in t, "bt down: %s" % t, bad)
    ok(g.driven(5, 7) in (None, 0), "CPU_DEMP left %s" % g.driven(5, 7), bad)
    t = s.cmd("bt on"); ok("module is off" in t, "bt on while off: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_absent():
    """no module: bt up fails in bounded time with the pins released; unknown subcommand; usage"""
    s, m, bad = boot(present=False)
    t0 = s.m.t(); t = s.cmd("bt up")
    ok("silent" in t and s.m.t() - t0 < 3, "absent: %s (%.1f s)" % (t, s.m.t() - t0), bad)
    ok(s.board.gpio.driven(4, 10) in (None, 0), "BTPWS left on", bad)
    t = s.cmd("bt bogus"); ok("off" in t, "bogus: %s" % t, bad)
    t = s.cmd("bt"); ok("bt up" in t and "bt pair" in t and "bt console" in t, "usage: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_radio_name():
    """radio enable / disable (01), device name (13 + 12), discoverable = pairing reception (28)"""
    s, m, bad = boot()
    s.cmd("bt up"); n = len(m.frames)
    t = s.cmd("bt on"); ok(sent(m, n) == ["01 01"] and "radio on" in t and m.enabled is True, "bt on: %s %s" % (sent(m, n), t), bad)
    n = len(m.frames)
    t = s.cmd("bt name OPEN705 TEST")
    ok(sent(m, n) == ["13 " + b"OPEN705 TEST".hex(" "), "12"], "name requests %s" % sent(m, n), bad)
    ok(m.name == "OPEN705 TEST" and "'OPEN705 TEST'" in t, "name: %r %s" % (m.name, t), bad)
    t = s.cmd("bt name 12345678901234567"); ok("16" in t and m.name == "OPEN705 TEST", "long name not refused: %s" % t, bad)
    t = s.cmd("bt name"); ok("'OPEN705 TEST'" in t, "name query: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt discoverable on"); ok(sent(m, n) == ["28 01"] and "pairing reception on" in t, "discoverable on: %s %s" % (sent(m, n), t), bad)
    n = len(m.frames)
    t = s.cmd("bt discoverable off"); ok(sent(m, n) == ["28 00"] and "pairing reception off" in t, "discoverable off: %s %s" % (sent(m, n), t), bad)
    n = len(m.frames)
    t = s.cmd("bt off"); ok(sent(m, n) == ["01 00"] and "radio off" in t and m.enabled is False, "bt off: %s %s" % (sent(m, n), t), bad)
    t = s.cmd("bt status"); ok("up" in t and "radio off" in t, "status: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_headset():
    """search, pair (just works), list, connect (HFP), PTT line, audio link on/off, disconnect, delete"""
    s, m, bad = boot()
    s.cmd("bt up"); s.cmd("bt on"); n = len(m.frames)
    t = s.cmd("bt search headset")
    ok(sent(m, n) == ["02 00"], "search request %s" % sent(m, n), bad)
    ok("found 1 %s class 240404 'ICOM BT-VS3'" % HS in t and "QEMU-PHONE" not in t and "search ended" in t and "1 found" in t, "search: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt pair 1")
    ok(sent(m, n)[0] == "05 " + (HS_BD + bytes((4, 4, 0x24))).hex(" "), "pair request %s" % sent(m, n), bad)
    ok("paired %s 'ICOM BT-VS3'" % HS in t, "pair: %s" % t, bad)
    t = s.cmd("bt list")
    ok("1/1" in t and HS in t and "headset" in t and "Icom" in t and "hfp 1" in t and "'ICOM BT-VS3'" in t, "list: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt connect 1")
    ok(sent(m, n)[0] == "07 00 " + HS_BD.hex(" ") + " 03", "connect request %s" % sent(m, n), bad)
    ok("connect result 00" in t and "connected %s (headset)" % HS in t, "connect: %s" % t, bad)
    t = s.cmd("bt status"); ok("headset " + HS in t and "PTT 0" in t, "status: %s" % t, bad)
    m.ptt = True
    t = s.cmd("bt status"); ok("PTT 1" in t, "PTT: %s" % t, bad)
    m.ptt = False
    n = len(m.frames)
    t = s.cmd("bt audio on"); ok(sent(m, n) == ["1a " + HS_BD.hex(" ")] and "1A answered 00" in t, "audio on: %s %s" % (sent(m, n), t), bad)
    n = len(m.frames)
    t = s.cmd("bt audio off"); ok(sent(m, n) == ["1b " + HS_BD.hex(" ")] and "1B answered 00" in t, "audio off: %s %s" % (sent(m, n), t), bad)
    n = len(m.frames)
    t = s.cmd("bt disconnect 1")
    ok(sent(m, n) == ["08 00 00 " + HS_BD.hex(" ")], "disconnect request %s" % sent(m, n), bad)
    ok("disconnect result 00" in t and "disconnected %s" % HS in t, "disconnect: %s" % t, bad)
    t = s.cmd("bt last"); ok("last headset " + HS in t and "last data device none" in t, "last: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt delete " + HS)
    ok(sent(m, n)[0] == "0d " + HS_BD.hex(" ") and "deleted" in t, "delete: %s %s" % (sent(m, n), t), bad)
    t = s.cmd("bt list"); ok("no paired devices" in t, "list after delete: %s" % t, bad)
    t = s.cmd("bt connect " + HS); ok("connect result 01" in t or "not paired" in t, "connect unpaired: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_data():
    """data device: numeric comparison (accept / reject), connect (SPP), data link events, bt send, stock disconnect reply"""
    s, m, bad = boot(ev08_stock=True)
    s.cmd("bt up"); s.cmd("bt on")
    t = s.cmd("bt search data"); ok("found 1 %s class 5A020C 'QEMU-PHONE'" % PH in t, "search: %s" % t, bad)
    t = s.cmd("bt pair 1")
    ok("auth request" in t and PH in t and "passkey 705705" in t and "bt accept" in t, "auth request: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt reject"); ok(sent(m, n) == ["06 01"] and "pairing failed" in t, "reject: %s %s" % (sent(m, n), t), bad)
    t = s.cmd("bt list"); ok("no paired devices" in t, "list after reject: %s" % t, bad)
    s.cmd("bt pair " + PH) if False else s.cmd("bt pair 1")
    n = len(m.frames)
    t = s.cmd("bt accept"); ok(sent(m, n)[0] == "06 00" and "paired %s 'QEMU-PHONE'" % PH in t, "accept: %s %s" % (sent(m, n), t), bad)
    t = s.cmd("bt accept"); ok("no auth request" in t, "accept without request: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt connect 1")
    ok(sent(m, n)[0] == "07 02 " + PH_BD.hex(" ") + " 03", "connect request %s" % sent(m, n), bad)
    ok("connected %s (data)" % PH in t and "data link up" in t, "connect: %s" % t, bad)
    t = s.cmd("bt send hello 705")
    ok(bytes(m.civ_out) == b"\xfe\xfehello 705\xfd", "data device got %r" % bytes(m.civ_out), bad)
    m.civ_in(b"\xfe\xfe\xe0\xa4\x19\x00\xfd")
    t = wait_out(s, "e0 a4 19 00"); ok("bt: data" in t, "received data line: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt disconnect 1")
    ok(sent(m, n) == ["08 00 01 " + PH_BD.hex(" ")], "disconnect request %s" % sent(m, n), bad)
    ok("disconnect result 00" in t and "data link down" in t, "disconnect: %s" % t, bad)
    t = s.cmd("bt send x"); ok("no data link" in t, "send without link: %s" % t, bad)
    # the phone opens / closes the link by itself (QEMU property data-link): asynchronous event lines
    m.set_data_link(True); t = wait_out(s, "data link up"); ok("connected %s (data)" % PH in t, "async connect: %s" % t, bad)
    t = s.cmd("bt status"); ok("data " + PH in t and "link up" in t, "status: %s" % t, bad)
    m.set_data_link(False); t = wait_out(s, "data link down"); ok("disconnected " + PH in t, "async disconnect: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_console():
    """the firmware console over the Bluetooth serial channel: plain lines and FE FE .. FD frames in, framed text out"""
    s, m, bad = boot()
    paired(s, m, bad, headset=False)
    s.cmd("bt connect 1")
    t = s.cmd("bt console on"); ok("console on" in t, "console on: %s" % t, bad)
    def text(): return bytes(m.civ_out).replace(b"\xfe\xfe", b"").replace(b"\xfd", b"").decode(errors="replace")
    def frames_ok():
        raw = bytes(m.civ_out); parts = raw.split(b"\xfd")
        return raw.endswith(b"\xfd") and all(p.startswith(b"\xfe\xfe") and 2 < len(p) <= 2 + 64 and not any(c >= 0xFA for c in p[2:]) for p in parts[:-1])
    del m.civ_out[:]
    m.civ_in(b"ver\r"); s.run_for(1.0); wait_out(s, "=DONE")
    ok("open705 diagnostics" in text() and "=DONE" in text() and "diag> " in text(), "plain line: %r" % text()[-300:], bad)
    ok(frames_ok(), "output framing: %r" % bytes(m.civ_out)[:200], bad)
    del m.civ_out[:]
    m.civ_in(b"\xfe\xfebt status\xfd"); s.run_for(1.0); wait_out(s, "=DONE")
    ok("bt: up" in text() and "console on" in text(), "framed line: %r" % text()[-300:], bad)
    del m.civ_out[:]
    m.civ_in(b"list\r"); s.run_for(2.0); wait_out(s, "=DONE"); s.run_for(1.5)
    ok("btinfo" in text() and "UNKNOWN - not tested" in text() and text().rstrip().endswith("diag>"), "long output: %r" % text()[-200:], bad)
    ok(frames_ok(), "long output framing", bad)
    ok(not any(c == 0x81 for c, p in m.frames), "console text went out as module command 81", bad)
    t = s.cmd("bt console off"); del m.civ_out[:]
    s.cmd("ver"); s.run_for(0.5)
    ok(not m.civ_out, "console off but the data device got %r" % bytes(m.civ_out)[:60], bad)
    # link loss ends the console
    s.cmd("bt console on"); m.set_data_link(False); wait_out(s, "data link down"); del m.civ_out[:]
    t = s.cmd("bt status"); ok("console off" in t or "console waiting" in t, "console after link loss: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_escape():
    """address / class bytes >= FA are escaped FF 0x in requests and decoded in events"""
    s, m, bad = boot(esc_peer=True, data_name="")
    s.cmd("bt up"); s.cmd("bt on")
    E = "FD:FE:FA:10:FF:02"; e_bd = "ff 0d ff 0e ff 0a 10 ff 0f 02"
    t = s.cmd("bt search data"); ok("found 1 %s class FA020C 'ESC-TABLET'" % E in t, "search: %s" % t, bad)
    n = len(m.frames)
    s.cmd("bt pair 1"); ok(sent(m, n)[0] == "05 " + e_bd + " 0c 02 ff 0a", "pair request %s" % sent(m, n), bad)
    t = s.cmd("bt accept"); ok("paired " + E in t, "accept: %s" % t, bad)
    t = s.cmd("bt list"); ok(E in t and "'ESC-TABLET'" in t, "list: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt connect " + E); ok(sent(m, n)[0] == "07 02 " + e_bd + " 03" and "connected " + E in t, "connect: %s %s" % (sent(m, n), t), bad)
    n = len(m.frames)
    t = s.cmd("bt disconnect " + E); ok(sent(m, n)[0] == "08 00 01 " + e_bd, "disconnect: %s" % sent(m, n), bad)
    n = len(m.frames)
    t = s.cmd("bt delete 1"); ok(sent(m, n)[0] == "0d " + e_bd and "deleted" in t, "delete: %s %s" % (sent(m, n), t), bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_auth_types():
    """auth request type 0 (PIN) and type 2 (passkey shown, accepted as stock does); incoming pairing while discoverable"""
    s, m, bad = boot(pin_peer=True, notify_peer=True, headset_name="")
    s.cmd("bt up"); s.cmd("bt on")
    t = s.cmd("bt search headset"); ok("OLD-HEADSET" in t, "search: %s" % t, bad)
    t = s.cmd("bt pair 1"); ok("auth request" in t and "PIN" in t and "bt pin" in t, "pin request: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt pin 0000"); ok(sent(m, n)[0] == "06 00 30 30 30 30" and "paired 00:11:22:33:44:55" in t, "pin: %s %s" % (sent(m, n), t), bad)
    s.cmd("bt search data"); n = len(m.frames)
    t = s.cmd("bt pair 1")
    ok("passkey 705705" in t and "06 00" in sent(m, n) and "paired " + PH in t, "passkey notification: %s %s" % (sent(m, n), t), bad)
    s.cmd("bt delete " + PH)
    s.cmd("bt discoverable on")
    m.incoming_pair(PH_BD); t = wait_out(s, "bt accept")
    ok("auth request from " + PH in t, "incoming: %s" % t, bad)
    m.notify_peer = False
    t = s.cmd("bt accept"); ok("paired " + PH in t, "incoming accept: %s" % t, bad)
    t = s.cmd("bt list"); ok("2/2" in t and "data" in t, "list: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_settings():
    """headset settings (18 / 09 / 0A / 24), serial port function (80 83 84 85), TX state (35), raw frames, monitor"""
    s, m, bad = boot()
    s.cmd("bt up"); n = len(m.frames)
    s.cmd("bt hs powersave on"); s.cmd("bt hs onetouch on"); s.cmd("bt hs pttbeep on"); s.cmd("bt hs powersave off")
    ok(sent(m, n) == ["09 01", "0a 01", "24 01", "09 00"], "hs requests %s" % sent(m, n), bad)
    n = len(m.frames)
    s.cmd("bt hs send"); ok(sent(m, n) == ["18 00 01 01 00"], "18 frame %s" % sent(m, n), bad)
    n = len(m.frames)
    s.cmd("bt serial dv"); s.cmd("bt serial civ"); s.cmd("bt serial echo")
    ok(sent(m, n) == ["80 00", "83", "84", "80 01", "85 01"], "serial requests %s" % sent(m, n), bad)
    n = len(m.frames)
    s.cmd("bt txstate 1"); s.cmd("bt txstate 0"); ok(sent(m, n) == ["35 01", "35 00"], "35 requests %s" % sent(m, n), bad)
    n = len(m.frames)
    t = s.cmd("bt raw 27"); ok(sent(m, n) == ["27"] and "27 31 2e 31 32" in t, "raw: %s %s" % (sent(m, n), t), bad)
    t = s.cmd("bt raw zz"); ok("hex" in t, "raw bad hex: %s" % t, bad)
    s.cmd("bt mon on"); t = s.cmd("bt name")
    ok("bt> fe f1 12 fd" in t and "bt< fe f1 12 00 90 c7 70 05 02" in t, "monitor: %s" % t, bad)
    s.cmd("bt mon off"); t = s.cmd("bt name"); ok("bt> " not in t, "monitor off: %s" % t, bad)
    # settings survive a power cycle of the module: 18 carries them at the next start (as stock, from its settings store)
    s.cmd("bt down"); n = len(m.frames); s.cmd("bt up")
    ok(sent(m, n)[0] == "18 00 01 01 00", "18 after restart %s" % sent(m, n)[:2], bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_init():
    """initialize Bluetooth device: radio off (01 00), 10, pairings gone; needs the exact word"""
    s, m, bad = boot()
    paired(s, m, bad, data=False)
    t = s.cmd("bt init"); ok("FORGET-PAIRINGS" in t and m.paired.count(None) == 6, "init without the word: %s" % t, bad)
    n = len(m.frames)
    t = s.cmd("bt init FORGET-PAIRINGS")
    ok(sent(m, n)[:2] == ["01 00", "10"] and "initialized" in t, "init: %s %s" % (sent(m, n), t), bad)
    t = s.cmd("bt list"); ok("no paired devices" in t, "list: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_fwtests():
    """firmware tests of group m_bt: btinfo in `run all` (no radio), btradio only by name; module absent -> FAIL"""
    s, m, bad = boot()
    t = s.cmd("list"); ok("btinfo" in t and "btradio" in t and "m_bt" in t, "list: %s" % t[-400:], bad)
    r = s.run_test("btinfo"); ok(r[0] == "PASS" and "'1.12'" in r[1] and "never enabled" in r[1], "btinfo: %s" % (r,), bad)
    ok(m.enabled is None and not m.running, "after btinfo: enabled %s running %s" % (m.enabled, m.running), bad)
    n = len(m.frames)
    r = s.run_test("btradio"); ok(r[0] == "PASS", "btradio: %s" % (r,), bad)
    ok([x for x in sent(m, n) if x[:2] in ("01", "28", "00")] == ["01 01", "28 01", "28 00", "01 00", "00"], "btradio requests %s" % sent(m, n), bad)
    n = len(m.frames)
    t = s.cmd("run m_bt"); ok("btinfo" in t and "btradio" in t, "run m_bt: %s" % t[-300:], bad)
    m.present = False
    r = s.run_test("btinfo"); ok(r[0] == "FAIL" and "silent" in r[1], "btinfo absent: %s" % (r,), bad)
    r = s.run_test("btradio"); ok(r[0] == "FAIL", "btradio absent: %s" % (r,), bad)
    # a test leaves a driver that was up as it found it
    m.present = True; s.cmd("bt up"); r = s.run_test("btinfo")
    ok(r[0] == "PASS" and m.running, "btinfo with the driver up: %s running %s" % (r, m.running), bad)
    t = s.cmd("bt status"); ok("bt: up" in t, "status after btinfo: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_coexist():
    """the old `bt` test and the rails take the module away: the driver notices, nothing hangs; RX overrun is survived"""
    s, m, bad = boot()
    s.cmd("bt up")
    r = s.run_test("bt"); ok(r[0] == "PASS", "old bt test: %s" % (r,), bad)
    t = s.cmd("bt status"); ok("off" in t and "power removed" in s.out, "driver did not notice the power-down: %s" % t, bad)
    t = s.cmd("bt up"); ok("version '1.12'" in t, "up again: %s" % t, bad)
    r = s.run_test("keys"); ok(r[0] == "PASS", "keys (PWRS test): %s" % (r,), bad)
    t = s.cmd("bt status"); ok("off" in t, "after a PWRS test: %s" % t, bad)
    t = s.cmd("bt up"); s.cmd("bt on")
    # a burst the polled receiver cannot hold (impolite feed = real-hardware overrun): the driver resynchronises
    s.board.scif4.feed(b"\xfe\xf1\x19" + bytes(40) + b"\xfd", polite=False)
    s.run_for(0.2)
    t = s.cmd("bt name"); ok("'ICOM BT(IC-705)'" in t, "after overrun: %s" % t, bad)
    # the module restarts by itself (unasked 15): session state is dropped, one line says so
    s.board.scif4.feed(b"\xfe\xf1\x15\x00\xfd"); t = wait_out(s, "module restarted")
    t = s.cmd("bt status"); ok("radio off" in t, "after an unasked 15: %s" % t, bad)
    finish(s, m, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_runall():
    """`run all` with the full module model: btinfo passes, btradio is not run, the radio is never enabled"""
    s, m, bad = boot()
    t = s.cmd("run all", insns=40_000_000_000)
    res = Session.results(t)
    ok(res.get("btinfo", (None,))[0] == "PASS" and "btradio" not in res, "run all: btinfo %s, btradio in run: %s" % (res.get("btinfo"), "btradio" in res), bad)
    ok(res.get("bt", (None,))[0] == "PASS", "old bt test in run all: %s" % (res.get("bt"),), bad)
    ok(m.enabled is None and not any(c == 0x01 for c, p in m.frames), "radio enabled during run all", bad)
    ok(not m.running, "module left running", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, summary=t[t.rfind("==== run"):][:70], notpass={k: v for k, v in res.items() if v[0] == "FAIL"})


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
        print("%s m_bt/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL m_bt: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
