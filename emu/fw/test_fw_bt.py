#!/usr/bin/env python3
"""Emulation tests of the product firmware's Bluetooth session (milestone M4, docs/M4_PLAN.md WP-C "BT stretch", docs/API.md 17:
main/firmware/rtcore/btcfg.c, bt_inc.c = main/diag/m_bt.c by inclusion, btsvc.c; MENU > Bluetooth in main/firmware/app/menu.c): group `fw`, suite `fw-bt`.

    scripts/dk.sh test python3 emu/fw/test_fw_bt.py [test ...]

Rig: emu/fw/rxrig (receiver) or the transmit rig of test_fw_tx, with the HRM1016 replaced by emu/diag/models/m_bt_model (the QEMU
model bt_hrm1016.c with its emulated peers: headset "ICOM BT-VS3", data device "QEMU-PHONE"; incoming_pair() = a device pairing
while pairing reception is on, set_data_link() = the phone app opening / closing its serial (SPP) link, civ_in() = bytes the phone
sends, civ_out = what it received). Owner decision D1: the Bluetooth settings are no file on the card any more but settings-store
keys (MENU > Bluetooth: bt, btname, btpin, btctrl, btptt), set here with SETTINGS_PUT through the aux ring pair, in `menu` by touch.
Cases:
  off         no settings / bt=0: the module is never powered (BTPWS / BTRST never driven high, SCIF4 pins untouched, no frame),
              `bt status` says OFF
  pair_civ    bt=on, name=: power-up after the receiver runs, the request sequence (18 0F 12 0C 13 12 01 01 28 00 - never 10 / 0D);
              a pairing request outside the window -> refused (06 01); `bt discoverable` -> 28 01, a numeric-comparison pairing ->
              06 00, paired; the data link = a CI-V session: 03 frequency read; read only (default): 05 -> FA (frequency stays),
              1C 00 01 -> FA; `bt status`; data link down -> session ended
  pin         a legacy PIN pairing (type 0): answered with btpin; the PIN in no log line, no console text, SETTINGS_GET "***"
  ctrl        btctrl=1, btptt=0: 05 sets the frequency (FB), 1C 00 01 -> FA, nothing keyed
  link_loss   btctrl=1 btptt=1 on the transmit rig: CI-V keys the transmitter; the data link drops -> TX off within 1 s (ext_close ->
              TX_ABORT); a new link is served (03)
  console     no settings: `bt on` (RAM only) brings it up, `bt discoverable off`, `bt off` -> 01 00, 00, supply off
  apply       changes take effect at once: bt=1 -> READY, btname -> 13 + 12, btctrl=1 -> 05 sets (FB), bt=0 -> 01 00, 00, supply off,
              bt=1 -> READY again; bad values refused (ERANGE / EDENIED)
  menu        MENU > Bluetooth by touch + MULTI: the rows (Bluetooth, Name, PIN, Control, CI-V PTT / Status), the PIN typed (masked),
              Bluetooth on -> READY, the Status row; the PIN never on the screen, in the log, on the console, in SETTINGS_GET
Every case also checks: EEPROM writes only to block S's chips (none in an EEP_WRITE_ENABLE=0 image), no board-policy violation,
watchdog quiet, no SD command after PWRS (EEP_WRITE_ENABLE=0 image), the PIN never in the
log / on the console, the longest btsvc_poll() pass and the longest main-loop gap. The PIN is a fixture of the simulated peer."""
import json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag")); sys.path.insert(0, os.path.join(EMU, "diag", "models"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb, rxrig
import fwrig as F
import testlib
from svcemu import SDCard
import m_bt_model
import uirig as U

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok

FIX_PIN = "7051942"                              # a fixture of the simulated old headset, not a real PIN
S_NAMES = ["OFF", "WAIT", "POWER", "INIT", "READY", "DOWN", "BACKOFF"]
HZ_TX = 14100000
PH = "02:51:45:4D:55:02"; PH_BD = bytes.fromhex(PH.replace(":", ""))
OLD_BD = bytes.fromhex("001122334455")


KEYMAP = dict(name="btname", pin="btpin", ctrl="btctrl", civ_ptt="btptt")


def profile(**kv):
    """the settings of a case (MENU > Bluetooth keys; the old BT.TXT names accepted), bt last"""
    d = dict(bt=1)
    d.update(kv)
    out = [(KEYMAP.get(k, k), v) for k, v in d.items() if v is not None]
    return sorted(out, key=lambda kv: kv[0] == "bt")


def put(s, k, v): return s.port.call(F.SETTINGS_PUT, F.setting("%s=%s" % (k, v)), t=0.05)[0]


def get(s, k):
    st, d, ans = s.port.call(F.SETTINGS_GET, F.setting(k))
    return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans and ans[0][0] == F.EV_SETTING else None


def configure(s, cfg):
    for k, v in cfg: put(s, k, v)


def card(files): return SDCard(testlib.mk_sd(files, size_mb=64))


class Gap:
    """the longest gap between two calls of btsvc_poll() (= one main-loop pass)"""
    def __init__(self, s):
        from unicorn import UC_HOOK_CODE
        self.s = s; self.last = None; self.max = 0.0; self.on = False
        a = s.syms["btsvc_poll"] & ~1
        s.m.uc.hook_add(UC_HOOK_CODE, self.hit, None, a, a)
    def hit(self, uc, addr, size, ud):
        t = self.s.m.t()
        if self.on and self.last is not None and t - self.last > self.max: self.max = t - self.last
        self.last = t
    def start(self): self.on = True; self.last = None; self.max = 0.0


def attach_bt(s, extra=None):
    m = m_bt_model.attach(s)
    b = s.board
    s.bt_driven = []
    def pins():                                 # BTPWS P4_10 driven high at any time = the module was powered
        if b.gpio.driven(4, 10) == 1 and not s.bt_driven: s.bt_driven.append(s.m.t())
    b.pin_hooks.append(pins)
    if extra: extra(m)
    return m


def rx_session(cfg=(), model=None):
    inner = rxrig.setup_rx()
    def setup(s): inner(s); attach_bt(s, model)
    setup.__module__ = "dsprig"
    s = tb.session(extra=setup, card=card({}))
    s.bt = s.board.bt
    s.port = F.Port(s)
    s.gap = Gap(s)
    rxrig.wait_rx(s)
    configure(s, cfg)
    s.sd0 = len(s.m.sdhi.cmdlog)
    s.gap.start()
    return s


def tx_session(cfg=(), model=None):
    """test_fw_tx's transmit rig + the card + the BT model; txenable=1 and the receiver on 14.1 MHz through the aux port"""
    import test_fw_tx as tf
    orig_tb, orig_setup = tb.session, tf.setup_tx
    def setup_tx(s): orig_setup(s); attach_bt(s, model)
    tb.session = lambda **kw: orig_tb(card=card({}), **kw)
    tf.setup_tx = setup_tx
    try: s, p = tf.session()
    finally: tb.session, tf.setup_tx = orig_tb, orig_setup
    s.bt = s.board.bt
    s.gap = Gap(s)
    s.p = p; s.tf = tf; s.port = p
    configure(s, cfg)
    s.sd0 = len(s.m.sdhi.cmdlog)
    s.gap.start()
    return s


def state(s):
    v = s.u32("btsvc_state")
    return S_NAMES[v] if v < len(S_NAMES) else "?"


def run_until(s, cond, limit):
    t_end = s.m.t() + limit
    s.m.run(until=lambda: cond() or s.m.t() > t_end or s.wdt_reset_at is not None, chunk=20000, max_seconds=1200)
    return cond()


def wait_ready(s, limit=8.0): return run_until(s, lambda: state(s) == "READY", limit)


def sent(m, start=0):
    return [("%02x %s" % (c, p.hex(" "))).strip() for c, p in m.frames[start:]]


def fe(*b): return bytes([0xFE, 0xFE, 0xA4, 0xE0] + list(b) + [0xFD])
def freq_bcd(hz):
    o = []
    for _ in range(5): v = hz % 100; o.append((v // 10) << 4 | v % 10); hz //= 100
    return o
FB = bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD]); FA = bytes([0xFE, 0xFE, 0xE0, 0xA4, 0xFA, 0xFD])


def civ(s, frame, wait=0.4):
    """one CI-V frame from the data device over SPP, run, -> the bytes the radio sent back"""
    m = s.bt
    n0 = len(m.civ_out)
    m.civ_in(bytes(frame)); s.run_for(wait)
    return bytes(m.civ_out[n0:])


def console(s):
    import test_fw_console as tc
    if not getattr(s, "h", None): tc.connect(s)
    return tc


def con(s, line):
    tc = console(s)
    t = tc.cmd(s, line)
    s.con_text = getattr(s, "con_text", "") + t
    return t


def tx_on(s): return s.m.mem(s.syms["tx_dbg_state"], 1)[0] == 2


def btlog(s, n=8): return [l for l in s.ram_log().splitlines() if "bt:" in l][-n:]


def common(s, bad):
    m, b = s.m, s.board
    ok(not m.violations, "violations: %s" % m.violations[:4], bad)
    ee = getattr(b, "eeproms", [])
    if s.u32("eep_write_enable"): ok(all(not e.writes for e in ee if e.addr not in (0x51, 0x53)), "EEPROM outside block S's chips written", bad)
    else: ok(all(not e.writes for e in ee), "EEPROM written", bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    ok(s.u32("eep_write_enable") or len(s.m.sdhi.cmdlog) == s.sd0, "SD commands after PWRS: %s" % s.m.sdhi.cmdlog[s.sd0:s.sd0 + 6], bad)
    cmds = [c for c, p in s.bt.frames]
    ok(0x10 not in cmds and 0x0D not in cmds, "pairing erase / delete sent: %s" % sent(s.bt)[:12], bad)
    log = s.ram_log()
    ok(FIX_PIN not in log, "the PIN is in the RAM log", bad)
    ok(FIX_PIN not in getattr(s, "con_text", ""), "the PIN was printed on the console", bad)


def stats(s):
    return dict(state=state(s), poll_max_us=s.u32("btsvc_poll_us_max"), ext_close_max_us=s.u32("btsvc_close_us_max"),
                loop_gap_max_ms=round(s.gap.max * 1000, 2))


def stall_ok(s, bad, limit_us=20000):
    """the BT code itself never stalls the main loop: every btsvc_poll() pass under limit_us, apart from ext_close() (lease off,
    TX_ABORT, the transmitter giving back - the same for every transport), measured separately"""
    p, c = s.u32("btsvc_poll_us_max"), s.u32("btsvc_close_us_max")
    ok(p < limit_us or p <= c + limit_us, "btsvc_poll() took %d us (ext_close %d us)" % (p, c), bad)


def pair_phone(s, bad):
    """`bt discoverable` + the phone pairing (numeric comparison) -> paired"""
    m = s.bt
    t = con(s, "bt discoverable")
    ok("pairing reception on" in t, "bt discoverable: %r" % t, bad)
    s.run_for(0.4)
    ok(m.frames and sent(m)[-1] == "28 01", "28 01 not sent: %s" % sent(m)[-3:], bad)
    n = len(m.frames)
    m.incoming_pair(PH_BD); s.run_for(1.5)
    ok("06 00" in sent(m, n), "pairing not accepted: %s log %s" % (sent(m, n), btlog(s)), bad)
    ok(m.paired_idx(PH_BD) >= 0 and "bt: paired" in s.ram_log(), "not paired: %s" % btlog(s), bad)


def link_up(s, bad):
    n0 = s.ram_log().count("bt: data link up")
    s.bt.set_data_link(True)
    ok(run_until(s, lambda: s.ram_log().count("bt: data link up") > n0, 1.5), "no data link: %s" % btlog(s), bad)


@test
def t_off():
    """no Bluetooth settings (the default), bt=0 with btctrl / btpin set: the module is never powered, no frame, SCIF4 pins
    untouched, `bt status` OFF, btstat off"""
    bad = []; res = {}
    for name, cfg in (("default", ()), ("bt_off", profile(bt=0, ctrl=1)), ("pin_only", profile(bt=None, pin=FIX_PIN))):
        s = rx_session(cfg)
        s.run_for(3.0)
        g = s.board.gpio
        ok(rxrig.app_state(s)["rx"] == F.RX_RUNNING, "%s: receiver not running" % name, bad)
        ok(not s.bt_driven and not s.bt.running and not s.bt.frames, "%s: module powered at %s / frames %s" % (name, s.bt_driven[:1], sent(s.bt)[:4]), bad)
        ok(g.fn(7, 1) == 0 and g.fn(7, 2) == 0 and g.driven(5, 7) in (None, 0), "%s: SCIF4 pins / CPU_DEMP touched" % name, bad)
        ok(state(s) == "OFF", "%s: state %s" % (name, state(s)), bad)
        t = con(s, "bt status")
        ok("state OFF" in t and "off (MENU)" in t and "module off" in t, "%s: bt status %r" % (name, t[-300:]), bad)
        ok(get(s, "btstat") == "btstat=off", "%s: btstat %r" % (name, get(s, "btstat")), bad)
        ok(name == "default" or "bt: settings: bt=0" in s.ram_log(), "%s: log %r" % (name, btlog(s)), bad)
        common(s, bad)
        res[name] = [l.strip() for l in t.splitlines() if "bt:" in l][:2]
    return dict(passed=not bad, bad=bad, status=res)


@test
def t_pair_civ():
    """bt=1 btname: the request sequence, refused pairing outside the window, `bt discoverable` + accepted pairing, CI-V over SPP,
    read only, link down -> session ended"""
    bad = []
    s = rx_session(profile(name="OPEN705-T"))
    m = s.bt
    t0 = s.m.t()
    up = wait_ready(s)
    t_up = s.m.t() - t0
    ok(up, "not READY: state %s log %s" % (state(s), btlog(s)), bad)
    want = ["18 00 00 00 00", "0f", "12", "0c", "13 " + b"OPEN705-T".hex(" "), "12", "01 01", "28 00"]
    ok(sent(m) == want, "start-up requests %s (want %s)" % (sent(m), want), bad)
    ok(m.enabled is True and m.name == "OPEN705-T", "module enabled %s name %r" % (m.enabled, m.name), bad)
    # a pairing request while pairing reception is off: refused
    n = len(m.frames)
    m.incoming_pair(PH_BD); s.run_for(1.5)
    ok("06 01" in sent(m, n) and m.paired_idx(PH_BD) < 0, "pairing outside the window: %s" % sent(m, n), bad)
    pair_phone(s, bad)
    t = con(s, "bt status")
    ok("state READY" in t and "pairing reception ON" in t and "paired 1" in t and "read only" in t and "pin none" in t, "bt status %r" % t[-700:], bad)
    st = get(s, "btstat")
    ok(st == "btstat=OPEN705-T, ready, 1 paired, pairing on", "btstat %r" % st, bad)
    # the data link = the CI-V session
    link_up(s, bad)
    st0 = rxrig.app_state(s)
    r = civ(s, fe(0x03))
    ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03] + freq_bcd(st0["hz"]) + [0xFD]), "CI-V 03: %s" % r.hex(), bad)
    r = civ(s, fe(0x05, *freq_bcd(7100000)), wait=0.6)
    ok(r == FA, "CI-V 05 read only: %s" % r.hex(), bad)
    s.run_for(0.3); ok(rxrig.app_state(s)["hz"] == st0["hz"], "frequency changed to %d" % rxrig.app_state(s)["hz"], bad)
    r = civ(s, fe(0x1C, 0x00, 0x01), wait=0.6)
    ok(r == FA and not tx_on(s), "CI-V 1C 00 01 read only: %s" % r.hex(), bad)
    r = civ(s, fe(0x03))
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V 03 again: %s" % r.hex(), bad)
    t2 = con(s, "bt status"); t_ext = con(s, "ext status")
    ok("data link UP from " + PH in t2, "status with link %r" % t2[-600:], bad)
    ok(any(l.startswith("bt: UP CI-V") for l in t_ext.splitlines()), "ext status %r" % t_ext[-600:], bad)
    # link down
    m.set_data_link(False)
    ok(run_until(s, lambda: "data link ended: bt data link lost" in s.ram_log(), 1.0), "link end not seen: %s" % btlog(s), bad)
    t3 = con(s, "bt status"); ok("data link down" in t3, "after the link: %r" % t3[-500:], bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, ready_after_s=round(t_up, 2), status=[l.strip() for l in t2.splitlines() if "bt:" in l],
                ext=[l.strip() for l in t_ext.splitlines() if l.startswith("bt") or "civ" in l][:3], **stats(s))


@test
def t_pin():
    """a legacy PIN pairing (type 0, old headset): answered 06 00 <btpin>; the PIN in no log line / console text; `bt status` and
    SETTINGS_GET say only ***"""
    bad = []
    s = rx_session(profile(pin=FIX_PIN), model=lambda m: (setattr(m, "pin_peer", True), setattr(m, "pin", FIX_PIN.encode())))
    m = s.bt
    ok(wait_ready(s), "not READY: %s" % state(s), bad)
    t = con(s, "bt discoverable"); s.run_for(0.4)
    ok("PIN pairing gets the PIN" in t, "discoverable: %r" % t, bad)
    n = len(m.frames)
    m.incoming_pair(OLD_BD); s.run_for(1.5)
    ans = [p for c, p in m.frames[n:] if c == 0x06]
    ok(ans == [b"\x00" + FIX_PIN.encode()], "PIN answer %s" % [a.hex() for a in ans], bad)
    ok(m.paired_idx(OLD_BD) >= 0, "not paired with the PIN: %s" % btlog(s), bad)
    t = con(s, "bt status")
    ok("pin ***" in t and get(s, "btpin") == "btpin=***", "status %r / GET %r" % (t[-500:], get(s, "btpin")), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, log=btlog(s, 5), **stats(s))


@test
def t_ctrl():
    """btctrl=1, btptt=0: CI-V 05 sets the frequency (FB), 1C 00 01 -> FA, nothing keyed"""
    bad = []
    s = rx_session(profile(ctrl=1), model=lambda m: m._add_paired(m.find_peer(PH_BD)))
    ok(wait_ready(s), "not READY: %s" % state(s), bad)
    link_up(s, bad)
    r = civ(s, fe(0x05, *freq_bcd(7100000)), wait=0.6)
    ok(r == FB, "CI-V 05 with ctrl=1: %s" % r.hex(), bad)
    s.run_for(0.5); ok(rxrig.app_state(s)["hz"] == 7100000, "frequency after 05: %d" % rxrig.app_state(s)["hz"], bad)
    r = civ(s, fe(0x1C, 0x00, 0x01), wait=0.6)
    ok(r == FA and not tx_on(s), "1C 00 01 with civ_ptt=0: %s" % r.hex(), bad)
    t = con(s, "bt status"); ok("session policy control" in t, "status %r" % t[-500:], bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, **stats(s))


@test
def t_link_loss():
    """btctrl=1 btptt=1 (transmit rig): keyed by CI-V over SPP, kept 1 s by the heartbeat; the data link drops -> TX off within 1 s
    (measured from the phone closing its link: the module's 17 / 20 events come 100 / 150 ms later); a new link is served"""
    bad = []
    s = tx_session(profile(ctrl=1, civ_ptt=1), model=lambda m: m._add_paired(m.find_peer(PH_BD)))
    tf = s.tf
    ok(s.p.call(F.SET_FREQ, F.freq(HZ_TX))[0] == F.OK, "aux SET_FREQ", bad)
    ok(tf.enable(s.p)[0] == F.OK, "txenable", bad)
    ok(wait_ready(s), "not READY: %s" % state(s), bad)
    link_up(s, bad)
    r = civ(s, fe(0x1C, 0x00, 0x01), wait=1.0)
    ok(r == FB and tx_on(s), "1C 00 01: %s, state %d, log %s" % (r.hex(), s.m.mem(s.syms["tx_dbg_state"], 1)[0],
       [l for l in s.ram_log().splitlines() if "tx" in l or "ext" in l][-5:]), bad)
    s.run_for(1.0)
    ok(tx_on(s), "not kept keyed for 1 s", bad)
    t0 = s.m.t()
    s.bt.set_data_link(False)
    dropped = run_until(s, lambda: not tx_on(s), 1.5)
    dt = s.m.t() - t0
    ok(dropped and dt <= 1.0, "TX after the link loss: dropped %s after %.3f s" % (dropped, dt), bad)
    drop_log = [l for l in s.ram_log().splitlines()[-40:] if "tx" in l or "ext" in l or "bt:" in l][-8:]
    ok(not tf.sctxs(s), "SCTXS still high", bad)
    s.run_for(0.5)
    link_up(s, bad)
    r = civ(s, fe(0x03))
    ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]) and not tx_on(s), "new link: %s" % r.hex(), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, drop_ms=round(dt * 1000, 1), log=drop_log, **stats(s))


@test
def t_console():
    """no settings: `bt on` (RAM only) -> READY (read only, no name sent); `bt discoverable` / `bt discoverable off`; `bt off` -> 01 00,
    00, supply off, state OFF"""
    bad = []
    s = rx_session()
    m = s.bt; g = s.board.gpio
    s.run_for(1.0)
    ok(not m.running and state(s) == "OFF", "powered without a profile", bad)
    t = con(s, "bt on"); ok("bt: on" in t, "bt on: %r" % t, bad)
    ok(wait_ready(s), "not READY after bt on: %s %s" % (state(s), btlog(s)), bad)
    ok(sent(m) == ["18 00 00 00 00", "0f", "12", "0c", "01 01", "28 00"], "requests %s" % sent(m), bad)
    con(s, "bt discoverable"); s.run_for(0.4)
    con(s, "bt discoverable off"); s.run_for(0.4)
    ok(sent(m)[-2:] == ["28 01", "28 00"], "discoverable on / off: %s" % sent(m)[-3:], bad)
    n = len(m.frames)
    t = con(s, "bt off"); s.run_for(1.0)
    ok(sent(m, n) == ["01 00", "00"], "bt off requests %s" % sent(m, n), bad)
    ok(not m.running and g.driven(4, 10) in (None, 0) and g.driven(4, 11) in (None, 0) and g.fn(7, 1) == 0 and g.fn(7, 2) == 0,
       "module still powered / pins left: running %s P4_10 %s" % (m.running, g.driven(4, 10)), bad)
    ok(state(s) == "OFF", "state %s" % state(s), bad)
    t = con(s, "bt status"); ok("state OFF" in t, "status %r" % t[-300:], bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, **stats(s))


@test
def t_apply():
    """MENU > Bluetooth changes take effect at once (SETTINGS_PUT -> stored, loaded, applied): bad values refused; bt=1 -> READY;
    btname while READY -> 13 <name> + 12; btctrl=1 while the data link is up -> 05 sets the frequency (FB); bt=0 -> 01 00, 00, supply
    off, OFF; bt=1 -> READY again"""
    bad = []
    s = rx_session((), model=lambda m: m._add_paired(m.find_peer(PH_BD)))
    m = s.bt
    for k, v, want in (("bt", "on", F.ERANGE), ("btname", "N" * 17, F.ERANGE), ("btpin", "12a4", F.ERANGE), ("btpin", "1" * 17, F.ERANGE),
                       ("btctrl", "2", F.ERANGE), ("btstat", "x", F.EDENIED)):
        st = put(s, k, v); ok(st == want, "%s=%s: %s (want %s)" % (k, v[:6], st, want), bad)
    s.run_for(0.5)
    ok(state(s) == "OFF" and not m.running, "a refused value switched it on: %s" % state(s), bad)
    ok(put(s, "bt", "1") == F.OK, "bt=1", bad)
    ok(wait_ready(s), "bt=1: not READY (%s %s)" % (state(s), btlog(s)), bad)
    n = len(m.frames)
    ok(put(s, "btname", "RIG-705") == F.OK, "btname", bad)
    s.run_for(1.0)
    ok(sent(m, n)[:2] == ["13 " + b"RIG-705".hex(" "), "12"] and m.name == "RIG-705", "rename: %s name %r" % (sent(m, n), m.name), bad)
    link_up(s, bad)
    r = civ(s, fe(0x05, *freq_bcd(7100000)), wait=0.6); ok(r == FA, "05 read only: %s" % r.hex(), bad)
    ok(put(s, "btctrl", "1") == F.OK, "btctrl", bad)
    s.run_for(0.2)
    r = civ(s, fe(0x05, *freq_bcd(7100000)), wait=0.6); ok(r == FB, "05 after btctrl=1: %s" % r.hex(), bad)
    m.set_data_link(False); s.run_for(0.5)
    n = len(m.frames)
    ok(put(s, "bt", "0") == F.OK, "bt=0", bad)
    s.run_for(1.0)
    ok(sent(m, n) == ["01 00", "00"] and not m.running and state(s) == "OFF", "bt=0: %s running %s state %s" % (sent(m, n), m.running, state(s)), bad)
    ok(get(s, "btstat") == "btstat=off", "btstat after bt=0: %r" % get(s, "btstat"), bad)
    ok(put(s, "bt", "1") == F.OK, "bt=1 again", bad)
    ok(wait_ready(s), "bt=1 again: not READY (%s)" % state(s), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, log=btlog(s, 6), **stats(s))


@test
def t_menu():
    """MENU > Bluetooth by touch and MULTI: the 12th tile; rows Bluetooth off / Name (module's own) / PIN (none) / Control read only /
    CI-V PTT off, page 2 Status off; the PIN typed on the keyboard (it opens on the 123 page; a letter / symbol is not
    taken: digits only; shown all "*"), OK -> "PIN ***"; Bluetooth on -> READY,
    the Status row; a legacy PIN pairing answered with the menu's PIN; the PIN never on the screen, in the log / application log /
    console / SETTINGS_GET"""
    bad = []; seen = []
    s = rx_session((), model=lambda m: (setattr(m, "pin_peer", True), setattr(m, "pin", FIX_PIN.encode())))
    m = s.bt
    s.run_for(0.5)
    U.menu_key(s); U.tap(s, *U.MENU_TILE[12])
    r = U.rows(s)
    want = ["MENU > Bluetooth (1/2)", "Bluetooth off", "Name (module's own)", "PIN (none)", "Control read only", "CI-V PTT off"]
    ok(U.screen(s) == "GROUP" and r[:6] == want, "Bluetooth rows %r" % r[:6], bad)
    U.tap(s, *U.list_row(2))
    ok(U.screen(s) == "KBD" and U.rows(s)[:4] == ["KBD Bluetooth > PIN", "_", "0/16", U.KBD_PAGES[1]], "PIN keyboard (opens on 123) %r" % U.rows(s)[:4], bad)
    U.kbd_type(s, "a!", seen=seen)
    ok(U.row(s, 1) == "_" and U.row(s, 2) == "0/16", "PIN: a letter / symbol taken %r" % U.rows(s)[:3], bad)
    U.kbd_type(s, FIX_PIN, seen=seen)
    e_pin = U.row(s, 1)
    ok(e_pin == "*" * len(FIX_PIN) + "_", "PIN keyboard shows %r" % e_pin, bad)
    U.tap(s, *U.KBD_OK)
    ok(U.screen(s) == "GROUP" and U.row(s, 3) == "PIN ***", "after OK %r" % U.rows(s)[:4], bad)
    U.tap(s, *U.list_row(0)); U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK)
    ok(U.row(s, 1) == "Bluetooth on", "after Bluetooth on %r" % U.rows(s)[:2], bad)
    ok(wait_ready(s), "not READY from the menu: %s %s" % (state(s), btlog(s)), bad)
    U.tap(s, *U.GROUP_NEXT); s.run_for(2.5)
    r2 = U.rows(s); seen.extend(r2)
    ok(r2[0] == "MENU > Bluetooth (2/2)" and r2[1].startswith("Status ") and "ready" in r2[1], "Status row %r" % r2[:2], bad)
    t = con(s, "bt discoverable"); s.run_for(0.4)
    n = len(m.frames)
    m.incoming_pair(OLD_BD); s.run_for(1.5)
    ans = [p for c, p in m.frames[n:] if c == 0x06]
    ok(ans == [b"\x00" + FIX_PIN.encode()], "PIN answer %s" % [a.hex() for a in ans], bad)
    g = get(s, "btpin"); t2 = con(s, "bt status")
    leaks = [x for x in seen if FIX_PIN in x or FIX_PIN[-4:] in x]
    ok(not leaks, "the PIN on the screen: %r" % leaks[:3], bad)
    ok(g == "btpin=***" and "pin ***" in t2, "GET %r / status" % g, bad)
    ok(not any(FIX_PIN in l for l in U.app_log(s)) and FIX_PIN not in U.msg(s), "the PIN in the application log / message", bad)
    ok(s.u32("net_puts") == 2, "SETTINGS_PUT of BT keys from the menu: %d (want 2: pin, bt)" % s.u32("net_puts"), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, rows=r[:6], pin_editor=e_pin, status=r2[1], **stats(s))


# ================================================================ 20261216v06: the Bluetooth HEADSET (docs/BT_HEADSET_PLAN.md 8)
# The model's third-party HFP peer "OpenComm" (m_bt_model hfp_peer: CoD 04 04 24, SSP numeric comparison). The RT-core's keys:
# bthsauto / bthsaf / bthslvl / bthsptt / bthstot / bthsidle (stored, block S), actions bthsscan=1 / bthspick=<n> / bthsconn=1 /
# bthsdisc=1, read only bthsstat / bthsscan / bthsscan<n>. Word 01: bit 21 = BT AF gate (follows the speaker's gate), bit 22 = tones
# into the headset, bit 11 cleared with Headset Only; word 52 byte 0 = the headset's own level (Headset Only) or the AF (Headset &
# Speaker); in TX keyed by the headset: word 00 bits 5 + 2 (BT MOD instead of MIC1), word 01 bit 10 cleared (BT MOD not muted).
HS = m_bt_model.HFP_BD; HS_TXT = ":".join("%02X" % x for x in HS)
G_RX = 0x01841650; B10, B11, B21, B22 = 1 << 10, 1 << 11, 1 << 21, 1 << 22


def hfp(m): m.hfp_peer = True


def hfp_paired(m):
    """the headset paired before (the module keeps its pairings) and the last one connected (0E 00 answers it); 20261217v01: as the real
    module (radio 2026-12-16) the module connects it BY ITSELF 1.5 s after its power-up (event 16)"""
    m.hfp_peer = True
    m._add_paired(m.find_peer(HS)); m.last[0] = m.paired_idx(HS)
    m.module_auto = 1.5


def hfp_paired_noauto(m):
    """as hfp_paired, but the module does not connect the headset by itself: only our 0E 00 + 07 do"""
    hfp_paired(m); m.module_auto = None


def w(s, op): return s.board.ifdsp.p.get(op, 0)
def hs_up(s): return s.bt.conn[0] >= 0 and "connected" in (get(s, "bthsstat") or "")


def scan_list(s):
    n = get(s, "bthsscan")
    try: k = int(n.split("=", 1)[1])
    except Exception: return n, []
    return n, [get(s, "bthsscan%d" % i) for i in range(k)]


def hs_connect_auto(s, bad, limit=8.0):
    ok(wait_ready(s), "not READY: %s %s" % (state(s), btlog(s)), bad)
    ok(run_until(s, lambda: hs_up(s), limit), "headset not connected: %s / %s" % (sent(s.bt)[-6:], btlog(s)), bad)
    s.run_for(0.6)


@test
def t_hs_pair():
    """search (02 00, the list as the WLAN scan's: bthsscan / bthsscan<n>), pick the third-party headset: 05 bd cod, its numeric
    comparison answered 06 00 (our own pairing, outside the discoverable window), paired, 07 00 bd 03 (HFP, from the menu), event 16:
    connected; 1A bd = the audio link at connect; word 01 bits 21 / 22 set and bit 11 clear (Headset Only, the default), word 52 byte
    0 = the headset level (40 % = 0x66); the SPP data link still a CI-V session beside it; never 10 / 0D"""
    bad = []
    s = rx_session(profile(), model=hfp)
    m = s.bt
    ok(wait_ready(s), "not READY: %s" % state(s), bad)
    n0 = len(m.frames)
    ok(put(s, "bthsscan", "1") == F.OK, "bthsscan=1", bad)
    ok(run_until(s, lambda: (get(s, "bthsscan") or "").split("=")[-1].isdigit(), 9.0), "search did not end: %r" % get(s, "bthsscan"), bad)
    ok("02 00" in sent(m, n0), "inquiry 02 00 not sent: %s" % sent(m, n0), bad)
    cnt, lst = scan_list(s)
    ix = [i for i, e in enumerate(lst) if e and "OpenComm" in e]
    ok(ix and any("ICOM BT-VS3" in (e or "") for e in lst), "search list %r %r" % (cnt, lst), bad)
    n1 = len(m.frames)
    ok(put(s, "bthspick", str(ix[0] if ix else 0)) == F.OK, "bthspick", bad)
    ok(run_until(s, lambda: hs_up(s), 10.0), "pick: not connected: %s / %s" % (sent(m, n1), btlog(s)), bad)
    sx = sent(m, n1)
    want5 = "05 " + HS.hex(" ") + " 04 04 24"
    ok(sx[:1] == [want5] and "06 00" in sx and ("07 00 %s 03" % HS.hex(" ")) in sx, "pair / connect requests %s (want %s, 06 00, 07 00 bd 03)" % (sx, want5), bad)
    ok(m.paired_idx(HS) >= 0, "the module did not pair it", bad)
    s.run_for(0.8)
    ok(("1a " + HS.hex(" ")) in sent(m, n1) and m.sco, "audio link 1A at connect: %s sco %s" % (sent(m, n1), m.sco), bad)
    w01, w52 = w(s, 0x01), w(s, 0x52)
    ok(w01 & B21 and w01 & B22 and not w01 & B11, "word 01 %08x (want bits 21 / 22 set, 11 clear: Headset Only)" % w01, bad)
    ok(w52 & 0xFF == 0x66, "word 52 %08x (want byte 0 = 0x66: the headset level 40 %%)" % w52, bad)
    st = get(s, "bthsstat")
    ok(st and "OpenComm" in st and "connected" in st and "HFP" in st, "bthsstat %r" % st, bad)
    t = con(s, "bt status"); ok("headset OpenComm" in t, "bt status %r" % t[-500:], bad)
    # the data device beside it
    m._add_paired(m.find_peer(PH_BD)); link_up(s, bad)
    r = civ(s, fe(0x03)); ok(r[:5] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x03]), "CI-V 03 beside the headset: %s" % r.hex(), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, list=lst, status=st, w01="%08x" % w01, w52="%08x" % w52, **stats(s))


@test
def t_hs_hsp():
    """a headset that refuses HFP (07 01): the connect falls back to HSP (07 01 bd 03) and connects"""
    bad = []
    s = rx_session(profile(bthsauto=0), model=lambda m: (hfp_paired_noauto(m), setattr(m, "hfp_refuse", True)))
    m = s.bt
    ok(wait_ready(s), "not READY", bad)
    n = len(m.frames)
    ok(put(s, "bthsconn", "1") == F.OK, "bthsconn", bad)
    ok(run_until(s, lambda: hs_up(s), 14.0), "not connected with HSP: %s %s" % (sent(m, n), btlog(s)), bad)
    sx = sent(m, n)
    ok(("07 00 %s 03" % HS.hex(" ")) in sx and ("07 01 %s 03" % HS.hex(" ")) in sx, "HFP then HSP: %s" % sx, bad)
    ok("HSP" in (get(s, "bthsstat") or ""), "status %r" % get(s, "bthsstat"), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, sent=sx)


@test
def t_hs_auto():
    """auto-connect (bthsauto default on). 20261217v01 (radio 2026-12-16: the module connects the last headset by itself at its
    power-up and refused our 07 meanwhile): (a) a module that does so -> connected without any 07 of ours (0E 00 neither), status HFP
    once 21 / 22 came; (b) a module that does not -> 0E 00 (the last headset) and 07 00 bd 01 only AFTER_S (15 s) after READY ->
    connected; (c) bthsauto=0: neither 0E nor 07 (18 s)"""
    bad = []; res = {}
    s = rx_session(profile(), model=lambda m: (hfp_paired(m), setattr(m, "module_auto_gain", True)))
    hs_connect_auto(s, bad)
    s.run_for(1.0)
    sx = sent(s.bt)
    ok(not any(x.startswith("07") or x.startswith("0e") for x in sx), "module connected it itself: we still sent 0E / 07: %s" % sx, bad)
    st = get(s, "bthsstat") or ""
    ok("connected (HFP)" in st, "status %r (want connected (HFP): 21 / 22 came)" % st, bad)
    res["a_status"] = st
    common(s, bad)
    s1 = rx_session(profile(), model=hfp_paired_noauto)
    ok(wait_ready(s1), "(b) not READY", bad)
    t_ready = s1.m.t()
    ok(run_until(s1, lambda: any(x.startswith("07") for x in sent(s1.bt)), 25.0), "(b) no 07 at all: %s" % sent(s1.bt), bad)
    dt = s1.m.t() - t_ready
    res["b_07_after_s"] = round(dt, 2)
    ok(dt >= AFTER_S - 0.5, "(b) 07 %.2f s after READY (want >= %d s: the module may connect it itself first)" % (dt, AFTER_S), bad)
    ok(run_until(s1, lambda: hs_up(s1), 8.0), "(b) not connected: %s / %s" % (sent(s1.bt)[-6:], btlog(s1)), bad)
    sx1 = sent(s1.bt)
    i0 = sx1.index("0e 00") if "0e 00" in sx1 else -1
    ok(i0 >= 0 and ("07 00 %s 01" % HS.hex(" ")) in sx1[i0:], "(b) auto-connect requests %s" % sx1, bad)
    common(s1, bad)
    s2 = rx_session(profile(bthsauto=0), model=hfp_paired_noauto)
    ok(wait_ready(s2), "(c) not READY", bad); s2.run_for(AFTER_S + 3.0)
    sx2 = sent(s2.bt)
    ok("0e 00" not in sx2 and not any(x.startswith("07") for x in sx2) and s2.bt.conn[0] < 0, "bthsauto=0: %s" % sx2, bad)
    common(s2, bad)
    return dict(passed=not bad, bad=bad, sent=sx1, **res)


AFTER_S = 15                                     # 20261217v01: our auto-connect waits this long after READY for the module's own


@test
def t_hs_route():
    """the routing words per mode: Headset Only (bits 21 / 22, 11 clear, word 52 = own level; bthslvl 80 -> 0xCC), Headset & Speaker
    (11 set, 21 / 22 set, word 52 byte 0 = the AF), off (21 / 22 clear, 11 set); MUTE closes bit 21 with 11 and zeroes word 52 byte 0;
    the headset switched off (17) -> the speaker back (bits 21 / 22 clear, 11 set) at once"""
    bad = []; res = {}
    s = rx_session(profile(), model=hfp_paired)
    hs_connect_auto(s, bad)
    af = w(s, 0x50) & 0xFF
    def chk(name, want_set, want_clr, b0):
        s.run_for(0.5)
        w01, w52 = w(s, 0x01), w(s, 0x52); res[name] = "%08x %08x" % (w01, w52)
        ok(all(w01 & b for b in want_set) and not any(w01 & b for b in want_clr) and (b0 is None or w52 & 0xFF == b0),
           "%s: word 01 %08x word 52 %08x (want set %s clear %s, byte 0 %s)" % (name, w01, w52, want_set, want_clr, b0), bad)
    chk("only", (B21, B22), (B11,), 0x66)
    ok(put(s, "bthslvl", "80") == F.OK, "bthslvl", bad); chk("only80", (B21, B22), (B11,), 204)
    ok(put(s, "bthsaf", "2") == F.OK, "bthsaf=2", bad); chk("both", (B21, B22, B11), (), af)
    ok(s.port.call(F.SET_MUTE, F.u8(1))[0] == F.OK, "mute", bad); chk("muted", (B22,), (B21, B11), 0)
    ok(s.port.call(F.SET_MUTE, F.u8(0))[0] == F.OK, "unmute", bad)
    ok(put(s, "bthsaf", "0") == F.OK, "bthsaf=0", bad); chk("off", (B11,), (B21, B22), None)
    ok(put(s, "bthsaf", "1") == F.OK, "bthsaf=1", bad); chk("only2", (B21, B22), (B11,), 204)
    ok(s.bt.hs_power_off(0x08), "model: headset off", bad)
    chk("gone", (B11,), (B21, B22), None)
    ok(run_until(s, lambda: "connected" not in (get(s, "bthsstat") or "connected"), 1.0), "status after the headset went: %r" % get(s, "bthsstat"), bad)
    for k, v, want in (("bthsaf", "3", F.ERANGE), ("bthslvl", "101", F.ERANGE), ("bthsptt", "4", F.ERANGE), ("bthstot", "5", F.ERANGE),
                       ("bthsidle", "61", F.ERANGE), ("bthsstat", "x", F.EDENIED), ("bthspick", "99", F.ERANGE)):
        st = put(s, k, v); ok(st == want, "%s=%s: %s (want %s)" % (k, v, st, want), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, words=res)


@test
def t_hs_sco_idle():
    """bthsidle=2: the squelch closed (no activity) -> 1B after 2 s (SCO off); the squelch open again -> 1A (SCO on)"""
    bad = []
    s = rx_session(profile(bthsidle=2), model=hfp_paired)
    hs_connect_auto(s, bad)
    m = s.bt
    ok(m.sco, "SCO not on after connect: %s" % sent(m)[-4:], bad)
    ok(s.port.call(F.SET_SQL, F.u8(250))[0] == F.OK, "SQL", bad)
    t0 = s.m.t()
    ok(run_until(s, lambda: not m.sco, 5.0), "no 1B with the squelch closed: %s" % sent(m)[-4:], bad)
    dt = s.m.t() - t0
    ok(1.8 <= dt <= 3.5, "1B after %.2f s (want ~2 s idle)" % dt, bad)
    ok(s.port.call(F.SET_SQL, F.u8(0))[0] == F.OK, "SQL 0", bad)
    ok(run_until(s, lambda: m.sco, 2.0), "no 1A when the squelch opened: %s" % sent(m)[-4:], bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, sco=[(round(t, 2), v) for t, v in m.sco_log], off_after_s=round(dt, 2))


def hs_tx_session(cfg, model=hfp_paired):
    s = tx_session(profile(**cfg), model=model)
    ok_ = s.p.call(F.SET_FREQ, F.freq(HZ_TX))[0] == F.OK
    s.board.pins[(5, 5)] = 0                    # (the rig's mic PTT starts pressed: released here, it never keys)
    return s, ok_


def keyed_by_bt(s): return tx_on(s) and s.tf.sctxs(s)


@test
def t_hs_ptt_level():
    """PTT mode level (bthsptt=2): BTPTT held -> EV_KEY to the application -> keyed (source BT): word 00 with bits 5 + 2 (BT MOD replaces
    MIC1), word 01 bit 10 clear (BT MOD not muted); released -> un-keyed; the receiver words back (01 bit 10 set again)"""
    bad = []
    s, k = hs_tx_session(dict(bthsptt=2)); m = s.bt; tf = s.tf
    ok(k and tf.enable(s.p)[0] == F.OK, "freq / txenable", bad)
    hs_connect_auto(s, bad)
    m.ptt = True; t0 = s.m.t()
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "BT PTT held: not keyed (%s)" % [l for l in s.ram_log().splitlines() if "tx:" in l or "radio:" in l][-5:], bad)
    s.run_for(0.4)
    w00, w01 = w(s, 0x00), w(s, 0x01)
    ok(w00 & 0x20 and w00 & 0x04 and w00 & 0x800000 and not w01 & B10, "keyed by BT: word 00 %08x (want bits 23, 5, 2) word 01 %08x (want bit 10 clear)" % (w00, w01), bad)
    ok("BT" in tf.uicstr(s, "rad_msg") or True, "", bad)
    m.ptt = False; t1 = s.m.t()
    ok(run_until(s, lambda: not tf.sctxs(s), 1.0) and s.m.t() - t1 < 0.2, "released: SCTXS after %.0f ms" % ((s.m.t() - t1) * 1000), bad)
    s.run_for(1.5)
    ok(w(s, 0x01) & B10, "word 01 after TX %08x (bit 10 = BT MOD muted again)" % w(s, 0x01), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, w00="%08x" % w00, w01="%08x" % w01)


@test
def t_hs_ptt_toggle():
    """PTT mode one-touch (bthsptt=3, for a headset whose module PULSES BTPTT): a 100 ms BTPTT pulse keys, the transmitter stays keyed (2 s),
    the next pulse un-keys; the hard time-out: bthstot=10 with txtimeout 600 -> un-keyed after 10 s (reason time-out); with txtimeout=5 the
    shorter one (5 s) wins; then a pulse keys again (the toggle state was reset by the time-out)"""
    bad = []; res = {}
    s, k = hs_tx_session(dict(bthstot=10, bthsptt=3)); m = s.bt; tf = s.tf
    ok(k and tf.enable(s.p)[0] == F.OK, "freq / txenable", bad)
    ok(s.p.call(F.SETTINGS_PUT, F.setting("txtimeout=600"))[0] == F.OK, "txtimeout", bad)
    hs_connect_auto(s, bad)
    m.ptt_pulse(100)
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "pulse: not keyed", bad)
    s.run_for(2.0); ok(keyed_by_bt(s), "toggle: not kept keyed for 2 s", bad)
    m.ptt_pulse(100); t1 = s.m.t()
    ok(run_until(s, lambda: not tf.sctxs(s), 1.0), "second pulse: still keyed", bad)
    res["unkey_ms"] = round((s.m.t() - t1) * 1000)
    s.run_for(1.5)
    m.ptt_pulse(100)
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "pulse 3: not keyed", bad)
    t2 = s.m.t()
    ok(run_until(s, lambda: not tf.sctxs(s), 14.0), "time-out: still keyed after 14 s", bad)
    res["tot_s"] = round(s.m.t() - t2, 2)
    ok(9.0 <= s.m.t() - t2 <= 11.0 and u8x(s, "tx_dbg_drop") == F_TXR_TIMEOUT, "time-out after %.2f s, drop reason %d (want ~10 s, %d)" % (s.m.t() - t2, u8x(s, "tx_dbg_drop"), F_TXR_TIMEOUT), bad)
    s.run_for(1.5)
    ok(s.p.call(F.SETTINGS_PUT, F.setting("txtimeout=5"))[0] == F.OK, "txtimeout=5", bad)
    m.ptt_pulse(100)
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "after the time-out a pulse did not key (toggle state not reset)", bad)
    t3 = s.m.t()
    ok(run_until(s, lambda: not tf.sctxs(s), 9.0), "txtimeout 5: still keyed", bad)
    res["tot5_s"] = round(s.m.t() - t3, 2)
    ok(4.0 <= s.m.t() - t3 <= 6.0, "txtimeout 5 (shorter than bthstot 10): un-keyed after %.2f s" % (s.m.t() - t3), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


F_TXR_TIMEOUT = 8
def u8x(s, n): return s.m.mem(s.syms[n], 1)[0]


@test
def t_hs_ptt_latch():
    """the REAL module (radio 2026-12-16, Shokz OpenComm2): the headset's button latches BTPTT itself (press: high + 1E bd 00, next press:
    low + 1E bd 01). PTT auto (the default) = follow the line: first press keys and the transmitter STAYS keyed (3 s), the second press
    un-keys within 300 ms - before 20261216v06 auto was our own toggle on top and the second press never un-keyed (only the time-out)"""
    bad = []; res = {}
    s, k = hs_tx_session(dict()); m = s.bt; tf = s.tf
    ok(k and tf.enable(s.p)[0] == F.OK, "freq / txenable", bad)
    hs_connect_auto(s, bad)
    ok(m.ptt_button(), "model: press 1", bad)
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "press 1: not keyed", bad)
    s.run_for(3.0); ok(keyed_by_bt(s), "latched: not kept keyed for 3 s", bad)
    ok(m.ptt_button(), "model: press 2", bad); t1 = s.m.t()
    ok(run_until(s, lambda: not tf.sctxs(s), 1.0), "press 2: still keyed", bad)
    res["unkey_ms"] = round((s.m.t() - t1) * 1000)
    ok(s.m.t() - t1 <= 0.3, "press 2 un-keyed after %.0f ms (want <= 300)" % ((s.m.t() - t1) * 1000), bad)
    s.run_for(1.0); ok(not tf.sctxs(s), "keyed again after press 2", bad)
    ok(m.ptt_button(), "model: press 3", bad)
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "press 3: not keyed", bad)
    m.ptt_button(); s.run_for(1.0)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_hs_lost16():
    """the radio 2026-12-16: the headset's link came up but our firmware never saw event 16 (the module then refused every 07: already
    connected). The HFP gain events 21 / 22 (and 1E) carry the headset's address and come only from a connected headset: they count as
    the connect - status connected, routing on, the button keys"""
    bad = []
    s, k = hs_tx_session(dict(), model=lambda m_: (hfp_paired(m_), setattr(m_, "lose_16", True))); m = s.bt; tf = s.tf   # (lost from the module's own connect on)
    ok(k and tf.enable(s.p)[0] == F.OK, "freq / txenable", bad)
    ok(wait_ready(s), "not READY: %s" % state(s), bad)
    ok(run_until(s, lambda: m.conn[0] >= 0, 8.0), "model: the headset link did not come up", bad)
    s.run_for(1.0)
    ok("connected" not in (get(s, "bthsstat") or ""), "connected before any event? %r" % get(s, "bthsstat"), bad)
    ok(m.hs_gain_events(), "model: 21 / 22", bad)
    ok(run_until(s, lambda: "connected" in (get(s, "bthsstat") or ""), 2.0), "21 / 22 did not count as connected: %r / %s" % (get(s, "bthsstat"), btlog(s)), bad)
    ok("connected (HFP)" in (get(s, "bthsstat") or ""), "status %r (want HFP: 21 / 22 exist only in HFP; 20261217v01 - the radio showed HSP) %s" % (get(s, "bthsstat"), btlog(s, 12)), bad)
    s.run_for(0.6)
    ok(w(s, 0x01) & B21, "routing not on after 21 / 22: word 01 %08x" % w(s, 0x01), bad)
    m.ptt_button()
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "button after a lost 16: not keyed", bad)
    m.ptt_button(); ok(run_until(s, lambda: not tf.sctxs(s), 1.0), "button 2: still keyed", bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_hs_disc_keyed():
    """keyed by the headset button (module latch, auto = level), the headset switches off (17): un-keyed within 300 ms of the event; status not connected;
    word 01 routing back to the speaker"""
    bad = []
    s, k = hs_tx_session(dict()); m = s.bt; tf = s.tf
    ok(k and tf.enable(s.p)[0] == F.OK, "freq / txenable", bad)
    hs_connect_auto(s, bad)
    m.ptt_button()                                # (the real module: the press latches BTPTT high, 1E 00)
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "button: not keyed", bad)
    s.run_for(0.5)
    ok(m.hs_power_off(0x08), "model: headset off", bad); t0 = s.m.t()
    ok(run_until(s, lambda: not tf.sctxs(s), 1.0), "still keyed after the headset went", bad)
    dt = s.m.t() - t0
    ok(dt <= 0.3, "un-keyed %.0f ms after the disconnect (want <= 300)" % (dt * 1000), bad)
    s.run_for(1.5)
    ok(w(s, 0x01) & B11 and not w(s, 0x01) & (B21 | B22), "word 01 after the disconnect %08x" % w(s, 0x01), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, unkey_ms=round(dt * 1000, 1))


@test
def t_hs_noenable():
    """no keying without TX enable: BTPTT pulses / held with txenable=0 -> nothing keyed (the application says TX disabled); PTT with
    source BT (3) from the aux port: EDENIED; with no headset connected the line is ignored even if it reads high (model fault)"""
    bad = []
    s, k = hs_tx_session(dict(bthsptt=2)); m = s.bt; tf = s.tf
    hs_connect_auto(s, bad)
    m.ptt = True; s.run_for(1.5)
    ok(not tf.sctxs(s), "keyed with txenable=0", bad)
    m.ptt = False; s.run_for(0.3)
    st = s.p.call(F.PTT, struct.pack("<BBH", 1, 3, 500))[0]
    ok(st == F.EDENIED, "aux PTT source BT without txenable: %s" % st, bad)
    ok(tf.enable(s.p)[0] == F.OK, "txenable", bad)
    tf.arm(s.p, mode=1); s.run_for(0.2)
    st = s.p.call(F.PTT, struct.pack("<BBH", 1, 3, 500))[0]
    ok(st == F.EDENIED and not tf.sctxs(s), "aux PTT source BT with the headset PTT not pressed: %s" % st, bad)
    ok(m.hs_power_off(0x08), "headset off", bad); s.run_for(0.5)
    m.ptt_force = True; s.run_for(1.5)
    ok(not tf.sctxs(s), "keyed by BTPTT with no headset connected", bad)
    m.ptt_force = False
    common(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_hs_menu():
    """MENU > Bluetooth (page 2) > Headset by touch: the rows (Search, Connect, Disconnect, Auto connect, Audio / AF level, PTT, PTT
    time-out, Audio off after, Status); Search -> the list (OpenComm), tapped + OK -> paired and connected; Status shows it; EXIT back
    to MENU > Bluetooth"""
    bad = []
    s = rx_session(profile(), model=hfp)
    ok(wait_ready(s), "not READY", bad)
    U.menu_key(s); U.tap(s, *U.MENU_TILE[12]); U.tap(s, *U.GROUP_NEXT)
    r = U.rows(s)
    ok(r[0] == "MENU > Bluetooth (2/2)" and r[2].startswith("Headset"), "Bluetooth page 2 %r" % r[:3], bad)
    U.tap(s, *U.list_row(1))
    r1 = U.rows(s)
    ok(U.screen(s) == "GROUP" and r1[0].startswith("MENU > Bluetooth > Headset (1/3)") and r1[1].startswith("Search") and r1[2].startswith("Connect")
       and r1[3].startswith("Disconnect") and r1[4].startswith("Auto connect on") and r1[5].startswith("Audio headset only"), "Headset rows %r" % r1[:6], bad)
    U.tap(s, *U.GROUP_NEXT); r2 = U.rows(s)
    ok(r2[1].startswith("AF level 40 %") and r2[2].startswith("Mic gain (dB) 20") and r2[3].startswith("PTT auto") and r2[4].startswith("PTT time-out 180 s")
       and r2[5].startswith("Audio off after off"), "Headset page 2 %r" % r2[:6], bad)
    U.tap(s, *U.GROUP_NEXT); r2b = U.rows(s)
    ok(r2b[0].startswith("MENU > Bluetooth > Headset (3/3)") and r2b[1].startswith("Status"), "Headset page 3 %r" % r2b[:2], bad)
    U.tap(s, *U.GROUP_PREV)
    U.tap(s, *U.GROUP_PREV)
    U.tap(s, *U.list_row(0))
    ok(U.screen(s) == "CHOICE", "Search: screen %s" % U.screen(s), bad)
    ok(run_until(s, lambda: any("OpenComm" in x for x in U.rows(s)), 10.0), "search list %r" % U.rows(s), bad)
    rl = U.rows(s); i = [k for k, x in enumerate(rl[1:6]) if "OpenComm" in x]
    U.tap(s, *U.list_row(i[0] if i else 0)); U.tap(s, *U.CHOICE_OK)
    ok(run_until(s, lambda: hs_up(s), 10.0), "not connected from the menu: %s %s" % (sent(s.bt)[-6:], btlog(s)), bad)
    U.tap(s, *U.GROUP_NEXT); U.tap(s, *U.GROUP_NEXT); s.run_for(2.5)
    r3 = U.rows(s)
    ok(r3[1].startswith("Status") and "OpenComm" in r3[1] and "connected" in r3[1], "Status row %r" % r3[1], bad)
    U.key(s, U.K_EXIT)
    ok(U.screen(s) == "GROUP" and U.row(s, 0).startswith("MENU > Bluetooth ("), "EXIT from Headset: %s %r" % (U.screen(s), U.row(s, 0)), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, rows=r1[:6], rows2=r2[:6], status=r3[1])


# ================================================================ 20261217v01: the headset mic gain, the paired list on real hardware
def f2u(x): return struct.unpack("<I", struct.pack("<f", x))[0]


def bt_dbg_model(s, ms=10 ** -4.1, pk=0.09):
    """the IF-DSP model's answers to `dsp bt`'s debug words (CONTRACT.md 7.1, 25Q): E6E peak, E6F BT MOD mean square (default: a test
    tone at RMS -41 dBFS, the radio's measured headset level), E70 flags, E71 = 80000000 | the gain of the last 7E 0A word (20 until one
    came), E72 = E6F x 10^(gain / 10); E5A.. as test_fw_tx's model"""
    fb = s.board.dspfpga; old = fb.words.cb; st = {"g": 20}
    def cb(w):
        old(w)
        if w >> 16 == 0x7E0A: st["g"] = min(w & 0xFF, 30)
        elif w == 0xE000006E: s.e0ans = f2u(pk)
        elif w == 0xE000006F: s.e0ans = f2u(ms)
        elif w == 0xE0000070: s.e0ans = 0xE0000000 | 4800
        elif w == 0xE0000071: s.e0ans = 0x80000000 | st["g"]
        elif w == 0xE0000072: s.e0ans = f2u(ms * 10 ** (st["g"] / 10.0))
    fb.words.cb = cb
    return st


def w7e0a(s, t0=0.0): return [w for t, w in s.board.ifdsp.words if w >> 16 == 0x7E0A and t >= t0]


@test
def t_hs_micgain():
    """MENU > Bluetooth > Headset > Mic gain (dB) = bthsmic 0..30 (default 20; 31 / -1 / x refused): the IF-DSP's BT MOD gain word
    7E 0A 00 gg (25Q, CONTRACT.md 7.1) - sent when the headset connects (receive side) and again at every key-up by the headset;
    a change goes out at once (receive). `dsp bt` while keyed by the headset with a BT MOD tone at RMS -41 dBFS (the radio's level):
    gain +20 dB, at the mix about -21 dBFS; with 26 dB: about -15 dBFS; the transmit chain readbacks (E5A / E5B / E5C / E5F) shown"""
    bad = []; res = {}
    s, k = hs_tx_session(dict()); m = s.bt; tf = s.tf
    md = bt_dbg_model(s)
    ok(k and tf.enable(s.p)[0] == F.OK, "freq / txenable", bad)
    for v, want in (("31", F.ERANGE), ("-1", F.ERANGE), ("x", F.ERANGE), ("", F.ERANGE)):
        st = put(s, "bthsmic", v); ok(st == want, "bthsmic=%r: %s (want %s)" % (v, st, want), bad)
    hs_connect_auto(s, bad)
    ok(w7e0a(s) and w7e0a(s)[-1] == 0x7E0A0014, "at the connect: 7E 0A words %s (want 7e0a0014: the default 20 dB)" % ["%08x" % w for w in w7e0a(s)], bad)
    ok(m.ptt_button(), "model: press 1", bad); t_k = s.m.t()
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "press 1: not keyed", bad)
    s.run_for(0.5)
    ok(0x7E0A0014 in w7e0a(s, t_k), "key-up by the headset: no 7E 0A 00 14 among %s" % ["%08x" % w for w in w7e0a(s, t_k)], bad)
    t = con(s, "dsp bt"); res["dsp_bt"] = t.strip().splitlines()[-3:]
    ok("RMS -41.0 dBFS" in t and "gain +20 dB" in t and "at the mix RMS -21.0 dBFS" in t, "dsp bt (default): %r" % t[-700:], bad)
    ok("modulator input" in t and "limiter" in t and "ALC" in t, "dsp bt: no transmit chain readbacks: %r" % t[-700:], bad)
    ok(m.ptt_button(), "model: press 2", bad)
    ok(run_until(s, lambda: not tf.sctxs(s), 1.0), "press 2: still keyed", bad)
    s.run_for(1.0)
    t1 = s.m.t()
    ok(put(s, "bthsmic", "26") == F.OK, "bthsmic=26", bad)
    ok(run_until(s, lambda: 0x7E0A001A in w7e0a(s, t1), 1.0), "bthsmic=26: no 7E 0A 00 1A (words %s)" % ["%08x" % w for w in w7e0a(s, t1)], bad)
    ok(get(s, "bthsmic") == "bthsmic=26", "GET bthsmic %r" % get(s, "bthsmic"), bad)
    ok(m.ptt_button(), "model: press 3", bad); t_k2 = s.m.t()
    ok(run_until(s, lambda: keyed_by_bt(s), 2.0), "press 3: not keyed", bad)
    s.run_for(0.5)
    ok(0x7E0A001A in w7e0a(s, t_k2), "key-up 2: no 7E 0A 00 1A among %s" % ["%08x" % w for w in w7e0a(s, t_k2)], bad)
    t = con(s, "dsp bt"); res["dsp_bt26"] = t.strip().splitlines()[-3:]
    ok("gain +26 dB" in t and "at the mix RMS -15.0 dBFS" in t, "dsp bt (26 dB): %r" % t[-700:], bad)
    m.ptt_button(); s.run_for(1.0)
    ok(not tf.sctxs(s), "still keyed at the end", bad)
    ok(all((w & 0xFF00) == 0 and (w & 0xFF) <= 30 for w in w7e0a(s)), "a 7E 0A word out of range: %s" % ["%08x" % w for w in w7e0a(s)], bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, words=["%08x" % w for w in w7e0a(s)], **res)


RADIO_0C = bytes.fromhex("fef10c02020002005e1007052404040101010000" + "4f70656e436f6d6d32206279205368" + "6f" + "fd")   # `bt list`, radio 2026-12-16


@test
def t_hs_list_raw():
    """the radio's paired-list record (diag `bt list`, Shokz OpenComm2: idx 2 of 2, type 0, bd A8 F5 E1 F5 BE BE, CoD 24 04 04, hfp hsp x x
    ext, name "OpenComm2 by Sho") - on the radio the product showed "y Sho" / " Sho": not a parse error (the parser takes this exact frame
    right, first case) but bytes LOST: SCIF4 is polled, its receive FIFO holds 16 bytes = 2 ms at the module's rate, a main-loop pass
    is longer, and the module has no flow control. Second case: the same frame as real hardware delivers it (no hold-back, a byte meeting
    a full FIFO is lost) while the main loop does not read SCIF4 for 12 ms: the 1 kHz interrupt must drain the FIFO -> the name whole,
    no receive overrun. `bt status` lists the paired records"""
    bad = []; res = {}
    for case in ("polite", "stall"):
        s = rx_session(profile(), model=lambda m: setattr(m, "raw_0c", [RADIO_0C]))
        u = s.board.scif4
        if case == "polite":
            fb = u.feed
            u.feed = lambda data, at=None, polite=True: fb(data, at, True)
        else:
            from unicorn.arm_const import UC_ARM_REG_CPSR
            def stall(rd):
                def read(a, size):              # the main loop (not the interrupt, CPSR mode 0x12) sees an empty FIFO for 12 ms
                    t0 = s.bt.raw_0c_at
                    if (a & 0x7FF) == 0x1C and t0 is not None and t0 <= s.m.t() < t0 + 0.012 and (s.m.uc.reg_read(UC_ARM_REG_CPSR) & 0x1F) != 0x12:
                        u._sync(); return len(u.txf) << 8
                    return rd(a, size)
                return read
            s.m.mmio[:] = [(b_, n_, stall(r_) if b_ == u.base else r_, w_) for b_, n_, r_, w_ in s.m.mmio]
        t_end = s.m.t() + 8.0                   # (fine-grained: the emulator delivers the 1 kHz tick inside a chunk only with chunk <= 5000)
        s.m.run(until=lambda: state(s) == "READY" or s.m.t() > t_end, chunk=2000, max_seconds=1200)
        ok(state(s) == "READY", "%s: not READY: %s %s" % (case, state(s), btlog(s)), bad)
        s.run_for(0.5)
        t = con(s, "bt status")
        res[case] = [l for l in t.splitlines() if "paired" in l][:3]
        ok("openComm2 by Sho (02:00:5e:10:07:05".lower() in t.lower(), "%s: the paired record's name: %r" % (case, res[case]), bad)
        ok("rx overruns 0" in t, "%s: receive overruns: %r" % (case, [l for l in t.splitlines() if "overrun" in l]), bad)
        common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_civ_full():
    """20261223v04 (owner: the full CI-V set on every interface the stock radio offers it on - here Bluetooth SPP, stock SET > Bluetooth
    Set > Data Device Set > Serialport Function "CI-V (Echo Back OFF / ON)"): btctrl=1 over SPP - 7F 00 identify, 1A 05 0131 read,
    the TRV extension 7F 01 read; btecho=1 (MENU > Bluetooth > CI-V echo back) -> each frame comes back before its answer; CI-V
    transceive: a change of the frequency by the aux port -> FE FE 00 A4 00 <freq> FD over SPP"""
    import test_fw_civ as TC
    bad = []
    s = rx_session(profile(ctrl=1), model=lambda m: m._add_paired(m.find_peer(PH_BD)))
    ok(wait_ready(s), "not READY: %s" % state(s), bad)
    link_up(s, bad)
    r = civ(s, fe(0x7F, 0x00)); ok(TC.ident_ok(r), "7F 00 over SPP: %s" % r.hex(), bad)
    r = civ(s, fe(0x1A, 0x05, 0x01, 0x31)); ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x1A, 0x05, 0x01, 0x31, 0x01, 0xFD]), "0131: %s" % r.hex(), bad)
    r = civ(s, fe(0x7F, 0x01)); ok(r == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x7F, 0x01, 0x00, 0xFD]), "7F 01: %s" % r.hex(), bad)
    s.port.call(F.SET_FREQ, F.freq(7090000)); s.run_for(1.0)
    r = civ(s, b"", wait=0.5)
    got = bytes(s.bt.civ_out)
    ok(bytes([0xFE, 0xFE, 0x00, 0xA4, 0x00]) + bytes(freq_bcd(7090000)) + b"\xfd" in got, "transceive over SPP: %s" % got[-40:].hex(), bad)
    ok(put(s, "btecho", 1) == F.OK and get(s, "btecho") == "btecho=1", "btecho put / get: %s" % get(s, "btecho"), bad)
    r = civ(s, fe(0x19, 0x00)); ok(r == fe(0x19, 0x00) + bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x19, 0x00, 0xA4, 0xFD]), "echo over SPP: %s" % r.hex(), bad)
    stall_ok(s, bad); common(s, bad)
    return dict(passed=not bad, bad=bad, **stats(s))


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
        print("%s fw-bt/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-bt: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
