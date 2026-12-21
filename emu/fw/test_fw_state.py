#!/usr/bin/env python3
"""Emulation tests of the operating state kept over power-off (20261218v25; main/firmware/app/radio.c "the operating state",
main/firmware/rtcore/eepcfg.c lazy keys + eepcfg_flush, main/firmware/rtcore/power.c power_off): group `fw`, suite `fw-state`.

    scripts/dk.sh test python3 emu/fw/test_fw_state.py [test ...]

The application keeps its operating state (VFO A / B: frequency, mode, filter; which one is selected; split; the tuning step; AF;
USB-D's filter memory; the band stack registers of every band) in the settings store as the LAZY keys rstate / rstk<band>
(docs/API.md 21): a change is in the RAM text within 2 s, but it starts no commit; the store commits it 60 s after the LAST (v85; was 10 minutes after the first)
lazy change (with any normal commit, and synchronously at power-off: eepcfg_flush, past the 32-commit cap). At start the application
reads them before it starts the receiver.

  restore        tune, VFO B, another band's register, step, AF; POWER held 2.6 s (deep standby); a new start on the same EEPROM comes
                 up with exactly that state (application and the RT-core's receiver line); no commit before the power-off
  hook           a tune 0.5 s before POWER_OFF (the 2 s update not yet due) is kept: power_off() asks the application first; VFO B selected
  lazy           60 s of tuning: no commit, the RAM text follows; 30 s at rest: none; 60 s at rest: one commit (v85: 60 s after the LAST
                 change); unchanged: none; console `state`, `state save`
  lazy_cut       a change, 62 s, DC cut (no flush): kept; a change, 30 s, cut: the older value
  bad            a corrupted / truncated / unknown-version / absent rstate or rstk: today's defaults, no crash, the reason logged
  flush_cap      the power-off flush after the 32 normal commits of this power-up are used up
  mute           v86: MUTE kept over power-off (muted -> muted, unmuted -> unmuted); a v85 text without mute= still restores

Every case ends with the EEPROM rule of fw-settings (nothing outside block S, whole aligned pages of S only)."""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rxrig, test_fw_boot as tb, fwrig as F
from fwrig import Port
import eeprom_model as E
import test_fw_settings as ts
import rig, testlib
from svcemu import SDCard

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
SCR = 0x206C0000                            # free RAM in the rings area (as test_fw_api / test_fw_iq)
STBCR1 = 0xFCFE0020
LSB, USB, CW, CWR, RTTY, RTTYR, AM, FM, WFM, DV, USBD = range(11)         # MIF_* (main/firmware/app/ui.h)
NBAND, NSTACK = 15, 3


def con(s, fn, args=""):
    """a console function of the image (char *arg, char *out, int cap) called directly: its text"""
    s.m.uc.mem_write(SCR, args.encode() + b"\0")
    s.m.call(fn, SCR, SCR + 0x100, 1500)
    return s.m.mem(SCR + 0x100, 1500).split(b"\0")[0].decode(errors="replace")

def rx_line(s):
    """the RT-core's receiver line (console `status` "rx: ...")"""
    s.m.call("rx_describe", SCR + 0x800, 400)
    return s.m.mem(SCR + 0x800, 400).split(b"\0")[0].decode(errors="replace")

def vfo(s, name, off=0):
    hz, m, f = struct.unpack("<IBB", s.m.mem(s.syms[name] + off, 6))
    return (hz, m, f)

def i32(s, name, off=0): return struct.unpack("<i", s.m.mem(s.syms[name] + off, 4))[0]

def state(s):
    """the application's operating state"""
    return dict(hz=s.u32("rad_hz"), mode=i32(s, "rad_mode"), fil=i32(s, "rad_fil"), sel=i32(s, "rad_vfo"), split=i32(s, "rad_split"),
                step=i32(s, "rad_step"), other=vfo(s, "rad_other"),
                stack=[[vfo(s, "rad_stack", (b * NSTACK + r) * 8) for r in range(NSTACK)] for b in range(NBAND)],
                pos=[i32(s, "rad_stack_pos", 4 * b) for b in range(NBAND)])

def app_lines(s, word):
    """lines of the RT-core's log and of the application's own log ring (tb.app_log) with `word`"""
    return [l for l in s.ram_log().splitlines() + tb.app_log(s) if word in l]
USBD_API = 11                               # O705_MODE_USBD (EV_STATE.mode; the receiver line names the demodulator: USB)

def standby(s): return s.board.cpg.r.get(STBCR1, 0) & 0xC0 == 0xC0
def to_standby(s, seconds=6):
    t_end = s.m.t() + seconds
    s.m.run(until=lambda: standby(s) or s.m.t() >= t_end, chunk=2000, max_seconds=600)
    return standby(s)

def ready(s, limit=10.0):
    """until the application took the stored state (rad_state_ready)"""
    t_end = s.m.t() + limit
    while s.m.t() < t_end and not s.u32("rad_state_ready"): s.run_for(0.1)
    return s.u32("rad_state_ready")


def rx_session(halves=None, card=None, pwrk=None):
    """the receiver rig + the GT24C1024 pair (block S content `halves`) + a card + the deep-standby registers (POWER key `pwrk`)"""
    box = {}; ds = tb.Ds(0)
    def after(s):
        box["pair"] = E.Gt24Pair(s.board, halves).attach(s.board.riic[0])
        s.board.add(0xFCFF1800, 0xFCFF1812, ds)
    rig.FWM, rig.BUILD = ts.EEPW
    s = rxrig.session(after=after, card=card or SDCard(testlib.mk_sd({}, size_mb=64)), pwrk=pwrk)
    s.pair = box["pair"]; s.ds = ds; s.port = Port(s)
    return s

def eep_session(halves=None, card=None):
    """fw-settings' session (no receiver rig) + the deep-standby registers"""
    rig.FWM, rig.BUILD = ts.EEPW
    box = {}; ds = tb.Ds(0)
    def extra(s):
        box["pair"] = E.Gt24Pair(s.board, halves).attach(s.board.riic[0])
        s.board.add(0xFCFF1800, 0xFCFF1812, ds)
    s = tb.session(extra=extra, card=card or SDCard(testlib.mk_sd({}, size_mb=64)))
    s.pair = box["pair"]; s.ds = ds; s.port = Port(s)
    s.run_for(0.3)
    for _ in range(60):
        if struct.unpack("<i", s.m.mem(s.syms["bl_confirm_result"], 4))[0] != -100: break
        s.run_for(0.1)
    return s

def current_copy(pair):
    """the text of the valid copy with the higher sequence"""
    a, b = ts.copy(pair, 0x51), ts.copy(pair, 0x53)
    if not a[0] and not b[0]: return None
    if not b[0] or (a[0] and a[0]["seq"] > b[0]["seq"]): return a[1]
    return b[1]

def end(s, bad):
    bad += s.pair.problems()
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(not getattr(s.m, "exc_log", None) and s.wdt_reset_at is None, "fault / watchdog", bad)
    ok("FAULT" not in s.ram_log(), "fault in the log", bad)


@test
def t_restore():
    """tune 40 m to 7.030 CW, 2 m register 2 to 144.180 MHz, then 20 m 14.074 USB-D (FIL1), VFO B = 10.136 CW (30 m's register 1 with it),
    VFO A selected, step 1 kHz,
    AF 77; POWER held 2.6 s: deep standby (the state flushed by power_off, no commit before it); a new start on the same EEPROM: the
    application has exactly that state (VFOs, selection, step, every band stack register and its position, AF) and the RT-core's
    receiver runs on 14.074000 USB-D FIL1 with VFO B 10.136 CW; the start log says "state: restored 14.074000 USB-D FIL1 (VFO A)" """
    bad = []; press = []
    key = lambda t: 0 if any(a <= t < z for a, z in press) else 1
    s = rx_session(pwrk=key)
    ok(rxrig.app_state(s)["rx"] == F.RX_RUNNING, "RX not running: %s" % rxrig.app_state(s), bad)
    out = [con(s, "rad_console_freq", "7030000 cw")]
    s.run_for(0.5)
    s.m.call("rad_band_pick", 13); s.run_for(0.5); s.m.call("rad_band_pick", 13); s.run_for(0.5)    # 2 m, its register 2
    out.append(con(s, "rad_console_freq", "144180000")); s.run_for(0.5)
    out.append(con(s, "rad_console_freq", "14074000 usb-d")); s.run_for(0.5)
    s.m.call("rad_vfo_swap"); s.run_for(0.6)
    out.append(con(s, "rad_console_freq", "10136000 cw")); s.run_for(0.5)
    s.m.call("rad_vfo_swap"); s.run_for(0.6)
    s.m.call("rad_step_next"); s.m.call("rad_set_af", 77)
    s.run_for(3.0)
    before = state(s); af0 = i32(s, "rad_af")
    ok(before["hz"] == 14074000 and before["mode"] == USBD and before["fil"] == 1 and before["sel"] == 0 and before["other"] == (10136000, CW, 2)
       and before["step"] == 1000 and af0 == 77 and before["stack"][5][0] == (10136000, CW, 2) and before["pos"][13] == 1
       and before["stack"][13][1][0] == 144180000, "state before the power-off: %s af %d (console %s)" % (before, af0, out), bad)
    c0 = s.u32("eep_commits_done")
    ok(c0 == 0, "commits before the power-off: %d (the state is lazy: none)" % c0, bad)
    press.append((s.m.t() + 0.1, s.m.t() + 2.7))
    ok(to_standby(s, 8), "POWER held 2.6 s: no deep standby", bad)
    log = s.ram_log()
    ok("eepcfg: power-off flush" in log and s.u32("eep_commits_done") == 1, "flush: %s, commits %d" % (app_lines(s, "eepcfg:")[-3:], s.u32("eep_commits_done")), bad)
    txt = current_copy(s.pair) or ""
    ok("rstate=v1;a=14074000,usbd,1;b=10136000,cw,2;sel=a;" in txt, "stored text: %r" % txt[-400:], bad)
    end(s, bad)
    s2 = rx_session(halves=s.pair.halves_mem, card=s.card)
    after = state(s2); af1 = i32(s2, "rad_af")
    ok(rxrig.app_state(s2)["rx"] == F.RX_RUNNING, "RX after the restart: %s" % rxrig.app_state(s2), bad)
    diff = {k: (before[k], after[k]) for k in before if before[k] != after[k]}
    ok(not diff and af1 == 77, "state after the restart differs: %s, af %d" % (diff, af1), bad)
    rl = rx_line(s2)
    ok("14074000 Hz USB FIL1" in rl and "AF 77" in rl and rxrig.app_state(s2)["mode"] == USBD_API, "receiver line: %s (EV_STATE mode %d)" % (rl, rxrig.app_state(s2)["mode"]), bad)
    ok(app_lines(s2, "state: restored 14.074000 USB-D FIL1 (VFO A)"), "log: %s" % app_lines(s2, "state:"), bad)
    st, d, ans = s2.port.call(F.SETTINGS_GET, F.setting("vfo"))
    v = ans[0][2].split(b"\0")[0].decode() if ans else ""
    ok(v.startswith("vfo=10136000,%d,2," % 3), "RT-core VFO B: %r" % v, bad)                     # (O705_MODE_CW = 3)
    end(s2, bad)
    return dict(passed=not bad, bad=bad, rx=rl, log=app_lines(s2, "state:"), flush=[l for l in log.splitlines() if "power-off flush" in l])


@test
def t_reboot_keeps():
    """20261221v85 (owner, field test: a frequency set by the console `freq` / CI-V 05 was gone after a restart, even 40 s later; knob
    changes stayed): every reset of our own now puts the state and flushes the settings first (power.c state_flush). (1) CI-V 05
    14.200 MHz, console `reboot` at once (no 2 s wait, no 10 min commit): the restart comes up on 14.200 MHz; (2) console `freq 21074000`,
    API REBOOT_BL at once: 21.074 MHz; (3) the DIAL turned (+5 detents, the knob's own path) and POWER held: the restart has that frequency;
    the receiver runs every time"""
    import test_fw_console as TC, test_fw_civ as CV, uirig as U
    from usbmodel.host import CdcPort
    bad = []; res = {}
    def stored(pair): return current_copy(pair) or ""
    def boot(halves=None, card=None, pwrk=None):
        s = rx_session(halves=halves, card=card, pwrk=pwrk)
        ok(ready(s) and rxrig.app_state(s)["rx"] == F.RX_RUNNING, "start: ready %s %s" % (s.u32("rad_state_ready"), rxrig.app_state(s)), bad)
        return s
    # (1) CI-V, then `reboot`
    s = boot(); TC.connect(s); a1 = CdcPort(s.h); a1.open()
    ok(CV.q(s, a1, CV.civ(0x05, *CV.bcd5(14200000))) == CV.FB, "CI-V 05 14.2 MHz: no FB", bad)
    s.run_for(0.3)
    s.h.write(b"reboot\r")
    t_end = s.m.t() + 30
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > t_end, chunk=20000, max_seconds=600)
    s.run_for(1.0)
    res["civ_reboot"] = re.search(r"rstate=[^\n]*", stored(s.pair)).group(0)[:60] if "rstate=" in stored(s.pair) else None
    ok("rstate=v1;a=14200000," in stored(s.pair), "CI-V + reboot: stored %r" % stored(s.pair)[-300:], bad)
    s2 = boot(halves=s.pair.halves_mem, card=s.card)
    ok(rxrig.app_state(s2)["hz"] == 14200000 and s2.u32("rad_hz") == 14200000, "after CI-V + reboot: %s rad_hz %d" % (rxrig.app_state(s2), s2.u32("rad_hz")), bad)
    # (2) console freq, then REBOOT_BL
    TC.connect(s2); TC.cmd(s2, "freq 21074000"); s2.run_for(0.3)
    s2.port.call(F.REBOOT_BL, b"")
    s2.run_for(2.0)
    ok("rstate=v1;a=21074000," in stored(s2.pair), "console freq + REBOOT_BL: stored %r" % stored(s2.pair)[-300:], bad)
    press = []
    s3 = boot(halves=s2.pair.halves_mem, card=s2.card, pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1)
    ok(rxrig.app_state(s3)["hz"] == 21074000, "after freq + REBOOT_BL: %s" % rxrig.app_state(s3), bad)
    # (3) the dial, then POWER held
    f0 = s3.u32("rad_hz"); U.dial(s3, 5, after=0.6); f1 = s3.u32("rad_hz")
    ok(f1 != f0 and rxrig.app_state(s3)["hz"] == f1, "dial: %d -> %d (RT-core %s)" % (f0, f1, rxrig.app_state(s3)["hz"]), bad)
    press.append((s3.m.t() + 0.1, s3.m.t() + 2.7))
    ok(to_standby(s3, 8), "POWER held: no deep standby", bad)
    ok("rstate=v1;a=%d," % f1 in stored(s3.pair), "dial + POWER: stored %r" % stored(s3.pair)[-300:], bad)
    s4 = boot(halves=s3.pair.halves_mem, card=s3.card)
    ok(rxrig.app_state(s4)["hz"] == f1, "after dial + POWER: %s (want %d)" % (rxrig.app_state(s4), f1), bad)
    res.update(dial=(f0, f1))
    end(s4, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_trv():
    """v37 (transverter bands + the state): a TRV band (10G: IF 144000 kHz, RF 10368000 kHz) active on IF 144.200 MHz at the POWER-key
    power-off comes back active after the start: the IF dial 144200000, the TRV profile active (xvtr_act 0, the display offset
    10224000 kHz), the stored rstate has ";x=1"; the log says the TRV band was resumed"""
    bad = []; press = []
    key = lambda t: 0 if any(a <= t < z for a, z in press) else 1
    s = rx_session(pwrk=key)
    r = s.port.call(F.SETTINGS_PUT, F.setting("xvtr1=v2,10G,144000,10368000,0,300,0"))
    ok(r[0] == F.OK, "xvtr1 put: %s" % (r,), bad)
    s.run_for(1.5)
    press.append((s.m.t() + 0.1, s.m.t() + 2.7))
    ok(to_standby(s, 8), "power-off 1: no deep standby", bad)
    end(s, bad)
    s2 = rx_session(halves=s.pair.halves_mem, card=s.card, pwrk=key); press.clear()
    s2.m.call("xvtr_activate", 0); s2.run_for(0.8)
    con(s2, "rad_console_freq", "144200000"); s2.run_for(3.0)
    ok(i32(s2, "xvtr_act") == 0 and s2.u32("rad_hz") == 144200000, "TRV before the power-off: act %d hz %d" % (i32(s2, "xvtr_act"), s2.u32("rad_hz")), bad)
    press.append((s2.m.t() + 0.1, s2.m.t() + 2.7))
    ok(to_standby(s2, 8), "power-off 2: no deep standby", bad)
    txt = current_copy(s2.pair) or ""
    ok(";x=1" in txt, "stored rstate with the TRV band: %r" % txt[-300:], bad)
    end(s2, bad)
    s3 = rx_session(halves=s2.pair.halves_mem, card=s2.card)
    for _ in range(30):
        if i32(s3, "xvtr_act") == 0: break
        s3.run_for(0.5)
    off = struct.unpack("<q", s3.m.mem(s3.syms["rad_disp_off"], 8))[0] if "rad_disp_off" in s3.syms else None
    ok(i32(s3, "xvtr_act") == 0 and s3.u32("rad_hz") == 144200000 and off == 10224000000,
       "after the start: act %d hz %d offset %s (want TRV 0 on 144200000, 10224000000)" % (i32(s3, "xvtr_act"), s3.u32("rad_hz"), off), bad)
    ok(app_lines(s3, "xvtr: TRV 10G resumed"), "log: %s" % (app_lines(s3, "xvtr:") + app_lines(s3, "state:")), bad)
    end(s3, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_hook():
    """VFO B selected (21.074 USB on A); 3 s later VFO B tuned to 18.101 MHz and POWER_OFF from a client 0.5 s after it - before the
    application's 2 s update: power_off() asks the application for its state first (app_state_save), so the tune is kept"""
    bad = []
    s = rx_session()
    con(s, "rad_console_freq", "21074000 usb"); s.run_for(0.5)
    s.m.call("rad_vfo_swap"); s.run_for(0.6)
    con(s, "rad_console_freq", "18100000 usb-d"); s.run_for(3.0)
    h0 = s.u32("rad_state_hook_puts")
    con(s, "rad_console_freq", "18101000"); s.run_for(0.5)
    p = s.port; p.send(F.POWER_OFF)
    ok(to_standby(s, 4), "POWER_OFF: no deep standby", bad)
    ok(s.u32("rad_state_hook_puts") > h0, "the hook put nothing (%d)" % s.u32("rad_state_hook_puts"), bad)
    txt = current_copy(s.pair) or ""
    ok("a=21074000,usb,2;b=18101000,usbd,1;sel=b;" in txt, "stored text: %r" % txt[-300:], bad)
    end(s, bad)
    s2 = rx_session(halves=s.pair.halves_mem, card=s.card)
    a = state(s2)
    ok(a["hz"] == 18101000 and a["mode"] == USBD and a["sel"] == 1 and a["other"] == (21074000, USB, 2), "after the restart: %s" % {k: a[k] for k in ("hz", "mode", "fil", "sel", "other")}, bad)
    rl = rx_line(s2)
    ok("18101000 Hz USB FIL1" in rl and rxrig.app_state(s2)["mode"] == USBD_API, "receiver line: %s (EV_STATE mode %d)" % (rl, rxrig.app_state(s2)["mode"]), bad)
    ok(app_lines(s2, "state: restored 18.101000 USB-D FIL1 (VFO B)"), "log: %s" % app_lines(s2, "state:"), bad)
    end(s2, bad)
    return dict(passed=not bad, bad=bad, rx=rl)


@test
def t_lazy():
    """20261221v85 (commit 60 s after the LAST change, debounced): 60 s of tuning (one step a second): no commit (eep_commits_done
    unchanged: every step restarts the 60 s), the RAM text follows within 2 s; 30 s at rest: still none; 60 s at rest: one commit with the
    latest state; nothing changed since: no commit 70 s later; console `state` shows the stored state and the last commit; `state save`
    commits now (counted as a normal commit)"""
    bad = []
    s = eep_session()
    ok(ready(s), "rad_state_ready never set", bad)
    c0 = s.u32("eep_commits_done")
    for i in range(60):
        s.m.call("rad_set_freq", 7074000 + 1000 * (i + 1)); s.run_for(1.0)
    s.run_for(2.5)
    c1 = s.u32("eep_commits_done")
    g = ts.get(s, "rstate") or ""
    ok(c1 == c0, "commits while tuning: %d -> %d" % (c0, c1), bad)
    ok(g.startswith("rstate=v1;a=7134000,usb,2;"), "RAM text: %r" % g, bad)
    ok(s.m.mem(s.syms["eep_lazy"], 1)[0] == 1, "no lazy change pending", bad)
    s.run_for(27.0)
    ok(s.u32("eep_commits_done") == c1, "a commit 30 s after the last change: %d -> %d" % (c1, s.u32("eep_commits_done")), bad)
    s.run_for(32.0)
    c2 = s.u32("eep_commits_done")
    ok(c2 == c1 + 1 and "a=7134000,usb,2;" in (current_copy(s.pair) or ""), "60 s at rest: commits %d -> %d, text %r" % (c1, c2, (current_copy(s.pair) or "")[-200:]), bad)
    ok(s.m.mem(s.syms["eep_lazy"], 1)[0] == 0, "lazy flag still set after the commit", bad)
    s.run_for(70.0)
    ok(s.u32("eep_commits_done") == c2, "a commit without a change: %d -> %d" % (c2, s.u32("eep_commits_done")), bad)
    out = con(s, "eepcfg_state_console", "")
    ok("rstate=v1;a=7134000" in out and "last commit" in out and "pending no" in out, "console state: %r" % out, bad)
    s.m.call("rad_set_freq", 7200000); s.run_for(0.2)
    out2 = con(s, "eepcfg_state_console", "save"); s.run_for(1.5)
    ok(s.u32("eep_commits_done") == c2 + 1 and "a=7200000,usb,2;" in (current_copy(s.pair) or ""),
       "state save: %r, commits %d, text %r" % (out2, s.u32("eep_commits_done"), (current_copy(s.pair) or "")[-200:]), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, console=out)


@test
def t_lazy_cut():
    """20261221v85 (field use: the battery pulled / DC cut, no POWER key): 14.200 MHz set, 66 s at rest (the application puts it 2 s after the change, then 60 s), the supply cut (the session simply
    ends, nothing flushed): the restart comes up on 14.200 MHz; then 21.074 MHz set, 30 s, cut: the restart comes up on 14.200 MHz (the
    change of the last 60 s is lost, by design)"""
    bad = []; res = {}
    s = rx_session()
    ok(ready(s), "rad_state_ready never set", bad)
    s.m.call("rad_set_freq", 14200000); s.run_for(66.0)   # (the application puts it 2 s after the change, the 60 s count from that put, then the commit's steps)
    ok("a=14200000," in (current_copy(s.pair) or ""), "66 s after the change: stored %r" % (current_copy(s.pair) or "")[-200:], bad)
    s2 = rx_session(halves=s.pair.halves_mem, card=s.card); ok(ready(s2), "restart 1: not ready", bad)
    res["after_66s"] = rxrig.app_state(s2)["hz"]
    ok(res["after_66s"] == 14200000 and s2.u32("rad_hz") == 14200000, "restart after 66 s + cut: %s" % rxrig.app_state(s2), bad)
    s2.m.call("rad_set_freq", 21074000); s2.run_for(30.0)
    ok("a=21074000," not in (current_copy(s2.pair) or ""), "30 s after the change: already stored %r" % (current_copy(s2.pair) or "")[-200:], bad)
    s3 = rx_session(halves=s2.pair.halves_mem, card=s2.card); ok(ready(s3), "restart 2: not ready", bad)
    res["after_30s"] = rxrig.app_state(s3)["hz"]
    ok(res["after_30s"] == 14200000, "restart after 30 s + cut: %s (want the old 14.2 MHz)" % rxrig.app_state(s3), bad)
    end(s3, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_bad():
    """a stored rstate that is out of range, truncated, of an unknown version, or absent, and an rstk that is garbage: the application
    starts with today's defaults (7.074000 USB FIL2, VFO A, step 100 Hz, the default band stacks) and logs why; no crash"""
    bad = []; res = {}
    cases = {
        "range": "rstate=v1;a=999999999,usb,2;b=7074000,usb,2;sel=a;split=0;step=100;af=50;fv=0;fd=1\nrstk6=0;garbage\n",
        "mode": "rstate=v1;a=14074000,xx,2;b=7074000,usb,2;sel=a;split=0;step=100;af=50;fv=0;fd=1\n",
        "trunc": "rstate=v1;a=14074000,usb\n",
        "version": "rstate=v9;a=14074000,usb,2;b=7074000,usb,2;sel=a;split=0;step=100;af=50;fv=0;fd=1\n",
        "absent": "",
    }
    for name, extra in cases.items():
        halves = E.default_image()
        halves[1][0xF400:0xF800] = ts.old_copy("cfgver=1\neeporig=1234abcd\n" + extra)
        s = eep_session(halves=halves)
        r = ready(s)
        a = state(s)
        lines = app_lines(s, "state:")
        res[name] = lines[-1:] if lines else lines
        ok(r and a["hz"] == 7074000 and a["mode"] == USB and a["fil"] == 2 and a["sel"] == 0 and a["step"] == 100 and a["stack"][6][0] == (14200000, USB, 2)
           and a["stack"][6][1] == (14074000, USBD, 1) and a["pos"][6] == 0, "%s: not the defaults: %s" % (name, {k: a[k] for k in ("hz", "mode", "fil", "sel", "step")}), bad)
        want = "none stored" if name == "absent" else "not restored"
        ok(any(want in l for l in lines), "%s: log %s" % (name, lines), bad)
        end(s, bad)
    return dict(passed=not bad, bad=bad, log=res)


@test
def t_mute():
    """20261221v86 (owner: "dodaj pamiec mute"): MUTE is part of the operating state (rstate ";mute=0|1", optional when read).
    AF 26 and muted, POWER held 2.6 s, a new start: muted (application and the RT-core's receiver line) with AF 26; unmuted, POWER,
    a new start: not muted; a v85 text without mute= is still restored"""
    bad = []
    def session_with_key(halves=None, card=None):
        press = []
        s = rx_session(halves=halves, card=card, pwrk=lambda t: 0 if any(a <= t < z for a, z in press) else 1)
        s.press = press
        return s
    def power_off(s, what):
        s.press.append((s.m.t() + 0.1, s.m.t() + 2.7))
        ok(to_standby(s, 8), "%s: POWER held 2.6 s: no deep standby" % what, bad)
        return current_copy(s.pair) or ""
    s = session_with_key()
    ok(rxrig.app_state(s)["rx"] == F.RX_RUNNING, "RX not running: %s" % rxrig.app_state(s), bad)
    s.m.call("rad_set_af", 26); s.m.call("rad_set_mute", 1); s.run_for(3.0)
    ok(i32(s, "rad_muted") == 1, "not muted before the power-off", bad)
    txt = power_off(s, "muted")
    ok(";af=26;" in txt and ";mute=1" in txt, "stored text (muted): %r" % txt[-300:], bad)
    end(s, bad)
    s2 = session_with_key(halves=s.pair.halves_mem, card=s.card)
    rl2 = rx_line(s2)
    ok(i32(s2, "rad_muted") == 1 and "MUTED" in rl2 and "AF 26" in rl2, "after the restart: muted %d, receiver line %s" % (i32(s2, "rad_muted"), rl2), bad)
    s2.m.call("rad_set_mute", 0); s2.run_for(3.0)
    txt2 = power_off(s2, "unmuted")
    ok(";mute=0" in txt2, "stored text (unmuted): %r" % txt2[-300:], bad)
    end(s2, bad)
    s3 = rx_session(halves=s2.pair.halves_mem, card=s2.card)
    rl3 = rx_line(s3)
    ok(i32(s3, "rad_muted") == 0 and "MUTED" not in rl3 and "AF 26" in rl3, "after the second restart: muted %d, %s" % (i32(s3, "rad_muted"), rl3), bad)
    end(s3, bad)
    halves = E.default_image()
    halves[1][0xF400:0xF800] = ts.old_copy("cfgver=1\neeporig=1234abcd\nrstate=v1;a=7030000,cw,2;b=14074000,usb,2;sel=a;split=0;step=100;af=40;fv=0;fd=1\n")
    s4 = eep_session(halves=halves)
    r = ready(s4); a = state(s4)
    ok(r and a["hz"] == 7030000 and a["mode"] == CW and app_lines(s4, "state: restored 7.030000"),
       "v85 text (no mute=): hz %d mode %d, log %s" % (a["hz"], a["mode"], app_lines(s4, "state:")), bad)
    end(s4, bad)
    return dict(passed=not bad, bad=bad, rx=[rl2, rl3])


@test
def t_flush_cap():
    """the 32 normal commits of this power-up used up (the 33rd PUT: EBUSY), then a tune and POWER_OFF: the power-off flush still
    commits (it is reserved past the cap) and the stored text has the tune"""
    bad = []
    s = rx_session()                        # (the receiver rig: power_off's RX_STOP on a receiver that never started trips the DSP board model)
    ok(ready(s), "rad_state_ready never set", bad)
    r = [ts.put(s, "af=%d" % i, t=0.03)[0] for i in range(33)]
    ok(r[:32] == [F.OK] * 32 and r[32] == F.EBUSY, "commits: %s" % r[-3:], bad)
    s.m.call("rad_set_freq", 14074000); s.run_for(0.5)
    s.port.send(F.POWER_OFF)
    ok(to_standby(s, 4), "POWER_OFF: no deep standby", bad)
    txt = current_copy(s.pair) or ""
    ok("rstate=v1;a=14074000,usb,2;" in txt and "af=32" in txt and s.u32("eep_commits_done") == 33, "after the flush: commits %d, text %r" % (s.u32("eep_commits_done"), txt[-300:]), bad)
    ok(any("power-off flush" in l and "committed" in l for l in s.ram_log().splitlines()), "log: %s" % app_lines(s, "eepcfg:")[-3:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_pmr_keys():
    """20261218 (docs/PMR.md): the stored PMR / FM tone keys come back after power-on - pmrtx=1 reaches the RT-core (its RAM txpmr), fmtmode=2
    (TSQL) fmtone=1000 = txtone and rxtone c1000 in the RT-core, pmrch=7 / pmrsql=40 / pmrtones = the PMR screen's channel, squelch and
    channel 7's tone (DCS 754I); pmrch is a LAZY key: a PUT changes the RAM text but starts no EEPROM commit"""
    bad = []
    halves = E.default_image()
    tones = ",".join(["0"] * 6 + ["d754i"] + ["0"] * 9)
    halves[1][0xF400:0xF800] = ts.old_copy("cfgver=1\neeporig=1234abcd\npmrtx=1\nfmtmode=2\nfmtone=1000\npmrch=7\npmrsql=40\npmrtones=%s\n" % tones)
    s = eep_session(halves=halves)
    ok(ready(s), "rad_state_ready never set", bad)
    s.run_for(0.5)
    got = {k: ts.get(s, k) for k in ("txpmr", "txtone", "rxtone")}
    ok(got == {"txpmr": "txpmr=1", "txtone": "txtone=c1000", "rxtone": "rxtone=c1000" if rxrig.TONE_DSP else "rxtone=0"}, "RT-core keys after power-on: %s" % got, bad)   # (20261219: 25U has no tone module: the RT-core refuses rxtone - rxrig.TONE_DSP)
    app = (s.u32("pmr_ch"), s.u32("pmr_sql"), s.u32("rad_txpmr"), s.u32("rad_fmt_mode"))
    ok(app == (7, 40, 1, 2), "application: pmr_ch / pmr_sql / txpmr / fmtmode %s (want 7, 40, 1, 2)" % (app,), bad)
    ok(s.m.mem(s.syms["pmr_tone"] + 6, 1)[0] == 1 + 38 + 83 + 82, "channel 7 tone index %d (want DCS 754I)" % s.m.mem(s.syms["pmr_tone"] + 6, 1)[0], bad)
    n0 = s.u32("eep_commit_runs")
    st = s.port.call(F.SETTINGS_PUT, F.setting("pmrch=9"))[0]; s.run_for(1.5)
    ok(st == F.OK and s.u32("eep_commit_runs") == n0 and ts.get(s, "pmrch") == "pmrch=9", "pmrch PUT: %s, commits %d -> %d (want none: lazy)" % (st, n0, s.u32("eep_commit_runs")), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


if __name__ == "__main__":
    for f, b in (ts.EEPW,):
        if not os.path.exists(f): print("FAIL state: %s missing - scripts/build_fw.sh first" % f); sys.exit(1)
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-state/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-state: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
