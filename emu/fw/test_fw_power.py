#!/usr/bin/env python3
"""Emulation tests of the product firmware's power module: power-off (v08; main/firmware/rtcore/power.c power_off, ported from main/diag/m_power.c
deep_standby) and, since 20261216 (owner decision: yes, port the charge manager), the gated charge manager ported from main/diag/m_power.c
(BQ25703A on RIIC1 0x6B with ICOM's own register values, diag's state machine IDLE / WAIT / PRE / FAST / FULL / TIMEOUT + chip fault):
group `fw`, suite `fw-power`.

    scripts/dk.sh test python3 emu/fw/test_fw_power.py [test ...]

Power-off cases: POWER held 2 s with the receiver running = orderly power-off into deep standby (the end state of diag's `power off`,
checked as emu/diag/test_m_power.py dead_end does: every port-mode pin an input, PWRS off, watchdog stopped, sub-CPU in standby with the
backlight 0, DSSSR 0400 = POWER key the only wake source (the default rig has DC and USB present and cannot charge: BTSENC 0 = hold sense), DSESR falling edges, DSCTR, STBCR1 = C0); a short POWER press does not switch
off; POWER_OFF from a client (the aux ring) and the console `poweroff` do the same. Every charger write is one of ICOM's values and the
charger is left INHIBITED at the deep-standby entry.
Charging while off (20261225, owner: "after switching off with the POWER key the radio does not charge the battery... and it should"):
off_charge, off_charge_ends, off_nosupply, wake_charge, wake_unplug, wake_key, wake_notemp (power.c header 3. + 4.).
Charge-manager cases (the charger / USB detector models of emu/diag/models, the sub-CPU's analog report patched as in test_m_power mk();
TEMP reads full scale 1023 while command byte 02 bit 2 = TEMP_PWS is clear, as the divider of SM p86 does): DC + pack -> PRE (64 mA)
below count 0x28B, FAST 192 mA (operate profile, DC) with ICOM's register set, FULL at 8.32 V / < 65 mA, again below count 879; Iin in
EV_POWER and the application's "Iin" (power_iin_ma); no pack = no charge; over / under temperature and an unfed divider stop it; the
time limits (first phase and ICOM's table); the i2c_write() gate refuses every charger write that is not the manager's own; the
power_poll() pass stays under 2 ms; an EEPROM settings commit (RIIC0) concurrent with the charger steps (RIIC1) breaks neither; the
console `charger`; the CHARGE LED (BATTDS P10_5) lit while charging."""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag"))
import rxrig, test_fw_boot as tb, fwrig as F
from fwrig import Port
import test_m_power as dm                   # diag's charger checks: ICOM's register values (limits), reg16

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
STBCR1, DSCTR, DSSSR, DSESR, DSFR = 0xFCFE0020, 0xFCFF1802, 0xFCFF1804, 0xFCFF1806, 0xFCFF1808
SCR = 0x206C0000                            # free RAM in the rings area (as test_fw_api)


def charger_ok(s, bad):
    """every byte ever written to the charger is one of ICOM's values (diag's rule) and, if the manager wrote at all, ChargeOption0
    ends with CHRG_INHIBIT set (the deep-standby entry inhibits: no charge without the temperature watch)"""
    b = s.board
    dm.limits(s, bad)
    if b.bq.writes: ok(dm.reg16(s, 0) & 1, "charger not inhibited at the end: ChargeOption0 %04x" % dm.reg16(s, 0), bad)


def session(pwrk=None):
    """the receiver rig (RX running, PWRS held) + the deep-standby registers as storage"""
    inner = rxrig.setup_rx()
    ds = tb.Ds(0)
    def extra(s):
        inner(s)
        s.board.add(0xFCFF1800, 0xFCFF1812, ds)
    extra.__module__ = "dsprig"
    s = tb.session(extra=extra, pwrk=pwrk)
    s.ds = ds
    rxrig.wait_rx(s)
    return s

def standby(s): return s.board.cpg.r.get(STBCR1, 0) & 0xC0 == 0xC0
def to_standby(s, seconds=6):
    t_end = s.m.t() + seconds
    def c():
        if getattr(s, "h", None):
            while s.h.poll_in(): pass
        return standby(s) or s.m.t() >= t_end
    s.m.run(until=c, chunk=2000, max_seconds=600)
    return standby(s)

def dead_end(s, bad):
    """the conditions at the deep-standby entry (emu/diag/test_m_power.py dead_end, the manager-off case)"""
    b, g = s.board, s.board.gpio
    drv = ["P%d_%d=%s" % (n, i, g.driven(n, i)) for n in range(1, 12) for i in range(16) if g.driven(n, i) in (0, 1)]
    ok(not drv, "pins still driven in deep standby (their level would be kept by IOKEEP): %s" % drv[:8], bad)
    ok(not b.pwrs_on, "PWRS on", bad); ok(not b.wdt.running(), "watchdog running", bad)
    ok(b.sub.mode == 1 and b.sub.backlight == 0, "sub-CPU mode %d backlight %d" % (b.sub.mode, b.sub.backlight), bad)
    ok(s.ds.r.get(DSSSR, 0) == 0x0400, "DSSSR %04x, want 0400 (POWER key only: no charger manager)" % s.ds.r.get(DSSSR, 0), bad)
    ok(s.ds.r.get(DSESR, 0) & 0x2418 == 0, "DSESR %04x: wake edges must be falling" % s.ds.r.get(DSESR, 0), bad)
    ok(s.ds.r.get(DSCTR, 0) & 0xC0 == 0, "DSCTR %02x" % s.ds.r.get(DSCTR, 0), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    charger_ok(s, bad)                      # (20261216: the manager may have written ICOM's values; inhibited at the end)
    ok(all(not e.writes for e in b.eeproms), "EEPROM written", bad)
    ok(not b.sub.txs and not b.tx_seen, "transmit seen", bad)


@test
def t_key_off():
    """short POWER press with RX running: a message, still on; POWER held 2.6 s: the application sends POWER_OFF, the RT-core stops
    the receiver and enters deep standby with diag's end state"""
    bad = []; press = []
    key = lambda t: 0 if any(a <= t < z for a, z in press) else 1
    s = session(pwrk=key)
    ok(rxrig.app_state(s)["rx"] == F.RX_RUNNING and s.board.pwrs_on, "RX not running before: %s" % rxrig.app_state(s), bad)
    ok(any(f in ("fc0201fe", "fc0205fe") for f in s.board.sub.frames_all) and not any(f.startswith("fc02") and f not in ("fc0201fe", "fc0200fe", "fc0204fe", "fc0205fe") for f in s.board.sub.frames_all),
       "RX LED (v09: FC 02 01 FE while receiving, + bit 2 TEMP_PWS for the charge manager, never the TX bit): %s" % [f for f in s.board.sub.frames_all if f.startswith("fc02")][:4], bad)
    press.append((s.m.t() + 0.05, s.m.t() + 0.35)); s.run_for(1.0)
    ok(not standby(s) and s.board.pwrs_on, "short press switched off", bad)
    press.append((s.m.t() + 0.1, s.m.t() + 2.7))
    ok(to_standby(s, 8), "POWER held 2.6 s: no deep standby (STBCR1 %02x)" % s.board.cpg.r.get(STBCR1, 0), bad)
    log = s.ram_log()
    ok("power: off (POWER_OFF (application: POWER held 2 s)) - deep standby" in log and "rx: off" in log, "log: %s" % log[-400:], bad)
    dead_end(s, bad)
    return dict(passed=not bad, bad=bad)

@test
def t_key_off_on_splash():
    """20261215v06 (owner: the splash stays until the receiver is up): the POWER key works on the splash - here the receiver start
    never comes (the application's rad_ui_start made an immediate return), the splash stays; a panel key (MENU), the main dial and a
    touch on the splash do nothing (nothing visible to act on); a short POWER press says "POWER: hold to switch off" on the
    splash's progress line; POWER held 2.6 s: POWER_OFF, deep standby with diag's end state, the home screen never drawn"""
    import uirig as U
    bad = []; press = []
    key = lambda t: 0 if any(a <= t < z for a, z in press) else 1
    inner = rxrig.setup_rx(); ds = tb.Ds(0)
    def extra(s_):
        inner(s_); s_.board.add(0xFCFF1800, 0xFCFF1812, ds)
    extra.__module__ = "dsprig"
    s = tb.session(extra=extra, pwrk=key); s.ds = ds
    s.m.uc.mem_write(s.syms["rad_ui_start"], tb.BXLR)
    s.run_for(3.0)
    ok(s.u32("app_home_shown") == 0 and tb.is_splash(tb.splash_sig(s)) and not s.board.pwrs_on, "splash at 3 s: home %d" % s.u32("app_home_shown"), bad)
    U.key(s, U.K_MENU); U.dial(s, 5); U.tap(s, 240, 136)
    ev = [U.i32(s, "app_m", o) for o in (156, 164, 168, 172)]     # (struct app_model: events 156 acks 160 keys 164 knobs 168 touches 172)
    ok(s.u32("ui_keys_seen") == 0 and ev[2] == 0 and ev[3] == 0 and s.u32("rad_hz") == 7074000 and s.u32("app_home_shown") == 0 and tb.is_splash(tb.splash_sig(s)), "panel input on the splash: events / EV_KEY / knobs / touches taken %s, keys taken %d, Hz %d, home %d" % (ev, s.u32("ui_keys_seen"), s.u32("rad_hz"), s.u32("app_home_shown")), bad)
    press.append((s.m.t() + 0.05, s.m.t() + 0.35)); s.run_for(1.0)
    said = [l for l in tb.app_log(s) if "POWER: hold to switch off" in l]
    ok(not standby(s) and said and s.u32("app_home_shown") == 0 and tb.is_splash(tb.splash_sig(s)), "short press on the splash: standby %s, app log %s" % (standby(s), tb.app_log(s)[-3:]), bad)
    press.append((s.m.t() + 0.1, s.m.t() + 2.7))
    ok(to_standby(s, 8), "POWER held 2.6 s on the splash: no deep standby (STBCR1 %02x)" % s.board.cpg.r.get(STBCR1, 0), bad)
    ok("power: off (POWER_OFF (application: POWER held 2 s)) - deep standby" in s.ram_log() and s.u32("app_home_shown") == 0, "log: %s" % s.ram_log()[-300:], bad)
    dead_end(s, bad)
    return dict(passed=not bad, bad=bad)

@test
def t_client_off():
    """POWER_OFF from a client (the aux ring): ACK OK, then the same deep standby"""
    bad = []
    s = session(); p = Port(s)
    p.send(F.POWER_OFF)
    ok(to_standby(s, 4), "POWER_OFF: no deep standby", bad)
    p.drain()
    ok(any(ty == F.ACK and struct.unpack_from("<IHH", pl)[1] == F.OK for ty, sq, pl in p.events), "no ACK OK: %s" % p.events[-3:], bad)
    dead_end(s, bad)
    return dict(passed=not bad, bad=bad)

@test
def t_console_off():
    """the USB console's `poweroff`: the line answered, then the same deep standby"""
    import test_fw_console as tc
    bad = []
    s = session(); tc.connect(s)
    s.h.write(b"poweroff\r")
    ok(to_standby(s, 4), "console poweroff: no deep standby", bad)
    out = bytes(s.h.rxbuf).decode(errors="replace")
    ok("poweroff: deep standby now" in out or "power: off (console poweroff)" in s.ram_log(), "console: %r" % out[-300:], bad)
    dead_end(s, bad)
    return dict(passed=not bad, bad=bad)


# ---------------------------------------------------------------- the charge manager (20261216, ported from main/diag/m_power.c)
def chg(an7=870, bts=None, temp=420, vin=612, dc=True, usb=False, usb_type=3, bat=True, vbat=8100, chg_ok=1, eep=False, run=3.0, ds=False, rx=False, dsfr=0, **kw):
    """a product session with the supply situation given (diag test_m_power mk(): an7 = BTVIN count, vin / temp / bts = the sub-CPU's
    10-bit values, bts None = consistent with an7); TEMP reads 1023 while command byte 02 bit 2 (TEMP_PWS) is clear (SM p86 divider);
    eep: the GT24C1024 pair on RIIC0 (settings store) and a card; ds: the deep-standby registers as storage (s.ds, for a power-off);
    dsfr (20261225): DSFR at the start = the wake flags of a start out of deep standby (0008 DC, 2000 USB: a charge-only start)"""
    box = {}
    dso = tb.Ds(dsfr) if (ds or dsfr) else None
    rxi = rxrig.setup_rx() if rx else None      # rx: the receiver rig (RX running, as session()) - the low-battery power-off as on the radio
    def extra(s_):
        if rxi is not None: rxi(s_)
        b = s_.board
        if dso is not None: b.add(0xFCFF1800, 0xFCFF1812, dso)
        b.adc.an[7] = an7
        b.pins[(7, 8)] = 0 if dc else 1; b.pins[(3, 9)] = 0 if usb else 1; b.pins[(5, 9)] = 0 if bat else 1
        b.pins[(9, 0)] = chg_ok if (dc or usb) else 0
        b.maxdet.usb_type = usb_type; b.maxdet.set_vbus(usb)
        b.bq.vbat_mv = vbat if bat else 0; b.bq.vbus_mv = 13800 if dc else 5000 if usb else 0
        b.ana = dict(vin=vin if dc else 0, temp=temp, bts=int(an7 / 0.9615) if bts is None else bts)
        orig = b.sub.image
        def image():
            im = orig(); pack = lambda v: bytes([v >> 7 & 7, v & 0x7F])
            t = b.ana["temp"] if b.sub.cmd[2] & 4 else 1023
            im[0x2D:0x2F] = pack(b.ana["bts"]); im[0x2F:0x31] = pack(b.ana["vin"]); im[0x31:0x33] = pack(t)
            return im
        b.sub.image = image
        b.sub.frames_all = []; h0 = b.sub.handle
        def handle(f, h0=h0):
            b.sub.frames_all.append(bytes(f).hex()); return h0(f)
        b.sub.handle = handle
        if eep:
            import eeprom_model as E
            box["pair"] = E.Gt24Pair(b, None).attach(b.riic[0])
    if eep:
        import testlib
        from svcemu import SDCard
        kw.setdefault("card", SDCard(testlib.mk_sd({}, size_mb=64)))
    if rxi is not None: extra.__module__ = "dsprig"
    s = tb.session(extra=extra, **kw)
    s.pair = box.get("pair"); s.ds = dso
    if rxi is not None: rxrig.wait_rx(s)
    s.run_for(run)
    return s

def text_at(s, a, n=2048): return s.m.mem(a, n).split(b"\0")[0].decode(errors="replace")
def pw(s):
    """the RT-core's charger status line (pw_describe, as the console `charger` prints it) -> (dict of key=value, text)"""
    s.m.call("pw_describe", SCR, 2048)
    t = text_at(s, SCR)
    return dict(re.findall(r"(\w+)=(\S+)", t)), t
def pwc(s, arg):
    """the console's `charger <arg>` (pw_console) -> its text"""
    s.m.uc.mem_write(SCR + 0x1000, arg.encode() + b"\0")
    s.m.call("pw_console", SCR + 0x1000, SCR, 2048)
    return text_at(s, SCR)
def until(s, states, limit=10.0):
    """run until the manager's state is one of `states` (at most `limit` s) -> (dict, text)"""
    t_end = s.m.t() + limit
    d, t = pw(s)
    while d.get("state") not in states and s.m.t() < t_end and not standby(s):
        s.run_for(0.25); d, t = pw(s)
    return d, t
def settle(s, limit=1.0):
    """let the manager cycle that changed the state finish its register writes (one I2C transaction per power_poll pass: the
    decision and the writes are separate passes, a few ms apart) -> (dict, text); pw_cycles moves at the cycle's end"""
    a = s.syms["pw_cycles"]; c0 = s.m.mem(a, 4); t_end = s.m.t() + limit
    while s.m.mem(a, 4) == c0 and s.m.t() < t_end and not standby(s): s.run_for(0.01)
    return pw(s)
def led(s): return s.board.gpio.driven(10, 5)          # BATTDS P10_5 (SM p85 pin N20 -> p78 CHARGE LED)
def app_i32(s, fn):
    r = s.m.call(fn); return r - (1 << 32) if r is not None and r & 0x80000000 else r
def app_text(s):
    s.m.call("rad_charger_text", SCR + 0x2000, 96); return text_at(s, SCR + 0x2000, 96)
def ev_power(s):
    """app_m.pw (the last EV_POWER the application took): source pack level charge vin vd iin ibat ichg ichg_set pack_mv vbat_mv
    temp_raw hold chg_min limit_min temp_state"""
    a = s.syms["app_m"] + 204                   # (struct app_model: ... caps 184 (16) | have_caps 200 | pw 204)
    v = struct.unpack("<BBBBHHHHHHHHHHHHB", s.m.mem(a, 29))
    return dict(zip(("source", "pack", "level", "charge", "vin", "vd", "iin", "ibat", "ichg", "ichg_set", "pack_mv", "vbat_mv", "temp_raw",
                     "hold", "chg_min", "limit_min", "temp_state"), v))
def end(s, bad):
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    ok(s.wdt_reset_at is None and "FAULT" not in s.ram_log(), "fault / watchdog reset", bad)
    dm.limits(s, bad)
    if getattr(s, "pair", None) is None: tb.eeprom_ok(s, bad)          # (with the GT24 pair: s.pair.problems() in the case)
    ok(not s.board.sub.txs and not s.board.tx_seen, "transmit seen", bad)


@test
def t_chg_fast_full():
    """DC + pack below count 0x28B: the manager starts by itself after confirm(), PRE with 64 mA; above it FAST with ICOM's register set
    for DC, radio on (operate profile: ChargeCurrent 192 mA, MaxChargeVoltage 8384 mV, input 2.8 A, MinSystemVoltage 6144, ChargeOption0
    060E = charging, the option registers 0210 / 02B7 / 0000 / 4A54 / 190C); the CHARGE LED (P10_5) on while charging; FULL at VBAT >=
    8320 mV with ICHG <= 64 mA after one minute (inhibit, LED off); charge again below count 879"""
    bad = []; res = {}
    s = chg(an7=640, bts=700, vbat=6500); b = s.board
    until(s, ("PRE",)); d, t = settle(s); res["pre"] = t[:300]
    ok(d.get("state") == "PRE" and dm.reg16(s, 0x02) == 64 and not dm.reg16(s, 0) & 1, "pre-charge below 0x28b: %s ichg %d opt0 %04x" % (t[:300], dm.reg16(s, 0x02), dm.reg16(s, 0)), bad)
    s.run_for(0.6); ok(led(s) == 1, "CHARGE LED while PRE: %s" % led(s), bad)
    b.adc.an[7] = 800; b.ana["bts"] = 832
    until(s, ("FAST",)); d, t = settle(s)
    ok(d.get("state") == "FAST" and d.get("ichg_set") == "192" and d.get("vchg_set") == "8384" and d.get("iin_set") == "2800" and d.get("src") == "DC", "fast: %s" % t[:400], bad)
    ok(dm.reg16(s, 0x02) == 0x00C0 and dm.reg16(s, 0x04) == 0x20C0 and dm.reg16(s, 0x0E) == 0x3800 and dm.reg16(s, 0x0C) == 0x1800 and dm.reg16(s, 0x0A) == 0,
       "registers: ichg %04x vchg %04x iin %04x vsysmin %04x vin %04x" % tuple(dm.reg16(s, r) for r in (2, 4, 0xE, 0xC, 0xA)), bad)
    ok(dm.reg16(s, 0x00) == 0x060E, "ChargeOption0 %04x (charging: inhibit off, low-power off)" % dm.reg16(s, 0), bad)
    ok(tuple(dm.reg16(s, r) for r in (0x30, 0x32, 0x34, 0x36, 0x38)) == (0x0210, 0x02B7, 0x0000, 0x4A54, 0x190C), "option registers %s" % [hex(dm.reg16(s, r)) for r in (0x30, 0x32, 0x34, 0x36, 0x38)], bad)
    ok(b.bq.regs[0x3A] == 0x5F, "ADCOption low %02x (VBUS IIN VSYS IDCHG ICHG VBAT)" % b.bq.regs[0x3A], bad)
    s.run_for(0.6); ok(led(s) == 1, "CHARGE LED while FAST: %s" % led(s), bad)
    ok(any(f in ("fc0204fe", "fc0205fe") for f in b.sub.frames_all), "TEMP_PWS never fed (FC 02 04/05 FE): %s" % [f for f in b.sub.frames_all if f.startswith("fc02")][:6], bad)
    b.bq.vbat_mv = 8400; b.adc.an[7] = 885; b.ana["bts"] = 920; s.run_for(1.5)
    d, t = pw(s); ok(d.get("state") == "FAST", "full needs one minute of the charge clock first: %s" % d.get("state"), bad)
    res["tick"] = pwc(s, "tick 1")
    until(s, ("FULL",)); d, t = settle(s)
    ok(d.get("state") == "FULL" and dm.reg16(s, 0) & 1, "full: %s opt0 %04x" % (t[:300], dm.reg16(s, 0)), bad)
    s.run_for(0.6); ok(led(s) in (0, None), "CHARGE LED after FULL: %s" % led(s), bad)
    b.adc.an[7] = 870; b.ana["bts"] = 905; b.bq.vbat_mv = 8000
    until(s, ("FAST",)); d, t = settle(s)
    ok(d.get("state") == "FAST" and not dm.reg16(s, 0) & 1, "again below count 879: %s" % d.get("state"), bad)
    ev = pwc(s, "events")
    ok("FAST -> FULL" in ev and "manager on" in ev and "PRE -> FAST" in ev, "events: %s" % ev[-600:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res, writes=len(b.bq.writes))


@test
def t_chg_iin():
    """Iin: the charger's ADC (ADCOption written by the manager, one-shot every 500 ms) -> EV_POWER iin_ma -> the application's
    power_iin_ma() (the "Iin" label: "Iin 0.25A") and the MENU > System charger row; DC unplugged: IDLE, inhibit, Iin not given, the
    battery's discharge current (IDCHG, 256 mA steps) instead"""
    bad = []; res = {}
    s = chg(an7=800); b = s.board
    d, t = until(s, ("FAST",))
    b.bq.iin_ma = 250; s.run_for(2.5)
    d, t = pw(s); e = ev_power(s); res["ev"] = e; res["app"] = app_text(s)
    ok(d.get("iin_ma") == "250" and e["iin"] == 250 and e["charge"] == 4 and e["source"] == 5 and e["pack"] == 2, "EV_POWER %s / status %s" % (e, t[:300]), bad)
    ok(e["ichg_set"] == 192 and e["vin"] == 11552 and e["temp_state"] == 0 and e["temp_raw"] == 420 and e["level"] <= 100, "EV_POWER fields %s" % e, bad)
    ok(app_i32(s, "power_iin_ma") == 250 and app_i32(s, "power_ibat_ma") == -1, "app power_iin_ma %s ibat %s" % (app_i32(s, "power_iin_ma"), app_i32(s, "power_ibat_ma")), bad)
    ok(res["app"].startswith("FAST") and "V" in res["app"] and "temp ok" in res["app"], "MENU charger row %r" % res["app"], bad)
    b.pins[(7, 8)] = 1; b.pins[(9, 0)] = 0; b.ana["vin"] = 0; b.bq.vbus_mv = 0
    d, t = until(s, ("IDLE",)); s.run_for(2.5)
    d, t = pw(s); e = ev_power(s); res["bat"] = e
    ok(d.get("state") == "IDLE" and "nosrc" in d.get("hold", "") and dm.reg16(s, 0) & 1, "unplugged: %s opt0 %04x" % (t[:300], dm.reg16(s, 0)), bad)
    ok(app_i32(s, "power_iin_ma") == -1 and app_i32(s, "power_ibat_ma") == 256 and e["iin"] == 0xFFFF and e["ibat"] == 256, "on the pack alone: iin %s ibat %s ev %s" % (app_i32(s, "power_iin_ma"), app_i32(s, "power_ibat_ma"), e), bad)
    s.run_for(0.6); ok(led(s) in (0, None), "CHARGE LED on the pack alone: %s" % led(s), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_chg_nopack():
    """no pack (BTVIN below 0x216, no BTSENC): the manager does not start, nothing is written to the charger, the LED stays dark;
    the pack taken out while FAST: IDLE (hold nobat), inhibit"""
    bad = []; res = {}
    s = chg(bat=False, an7=100, bts=104); s.run_for(4.0)
    d, t = pw(s); res["nopack"] = t[:300]
    ok(d.get("manager") == "off" and s.board.bq.writes == [] and led(s) in (0, None), "no pack: %s writes %s led %s" % (t[:300], s.board.bq.writes[:4], led(s)), bad)
    ok(ev_power(s)["charge"] == 0 and ev_power(s)["pack"] == 0, "EV_POWER without a pack: %s" % ev_power(s), bad)
    end(s, bad)
    s2 = chg(an7=800); b = s2.board
    d, t = until(s2, ("FAST",))
    b.adc.an[7] = 100; b.ana["bts"] = 104; b.pins[(5, 9)] = 1
    d, t = until(s2, ("IDLE",))
    ok(d.get("state") == "IDLE" and "nobat" in d.get("hold", "") and dm.reg16(s2, 0) & 1, "pack out: %s opt0 %04x" % (t[:300], dm.reg16(s2, 0)), bad)
    s2.run_for(0.6); ok(led(s2) in (0, None), "CHARGE LED with the pack out: %s" % led(s2), bad)
    end(s2, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_chg_temp():
    """temperature (sub-CPU TEMP, SM p86: the value RISES with the temperature): above 0xE7 (8 bit) = hot, below 0x58 = cold -> WAIT,
    inhibit, LED off; back inside 0x69..0xDE -> FAST; the divider unfed (TEMP_PWS cleared, the report reads 1023) is never taken for
    a temperature: fed again (FC 02 04/05 FE) and charging goes on; no sub-CPU report at all = no charge"""
    bad = []; res = {}
    s = chg(an7=800); b = s.board
    d, t = until(s, ("FAST",))
    for name, val, word in (("hot", 940, "hot"), ("cold", 300, "cold")):
        b.ana["temp"] = val
        until(s, ("WAIT",), 8.0); d, t = settle(s); res[name] = (d.get("state"), d.get("hold"))
        ok(d.get("state") == "WAIT" and word in d.get("hold", "") and dm.reg16(s, 0) & 1, "%s: %s opt0 %04x" % (name, t[:300], dm.reg16(s, 0)), bad)
        s.run_for(0.6); ok(led(s) in (0, None), "%s: CHARGE LED %s" % (name, led(s)), bad)
        b.ana["temp"] = 420
        until(s, ("FAST",), 8.0); d, t = settle(s)              # (20261220v77: the inhibit bit is written a pass after the state changes - a shifted start timing showed it)
        ok(d.get("state") == "FAST" and not dm.reg16(s, 0) & 1, "%s gone: %s" % (name, t[:300]), bad)
    n0 = len(b.sub.frames_all)
    b.sub.cmd[2] = 0                                   # (what the transmitter's last frame / a sub-CPU reset does)
    s.run_for(6.0)
    fed = [f for f in b.sub.frames_all[n0:] if f in ("fc0204fe", "fc0205fe")]
    d, t = pw(s); ev = pwc(s, "events")
    ok(fed and d.get("state") == "FAST" and "not fed" in ev, "unfed divider: feeds %s state %s events %s" % (fed, d.get("state"), ev[-400:]), bad)
    end(s, bad)
    s2 = chg(an7=800, sub_dead=True); s2.run_for(5.0)
    d, t = pw(s2); res["nosub"] = t[:300]
    ok(d.get("state") not in ("PRE", "FAST") and "notemp" in d.get("hold", "") and (not s2.board.bq.writes or dm.reg16(s2, 0) & 1), "no sub-CPU: %s" % t[:300], bad)
    dm.limits(s2, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_chg_time():
    """the time limits: ICOM's table for DC, radio on, pack between counts 0x35A and 0x37B = 1260 min -> TIMEOUT (inhibit, latched);
    the first phase (64 mA) longer than 10 min -> TIMEOUT"""
    bad = []; res = {}
    s = chg(an7=870, vbat=8100)
    d, t = until(s, ("FAST",))
    ok(d.get("limit_min") == "1260", "limit: %s" % t[:300], bad)
    res["tick"] = pwc(s, "tick 1260")
    d, t = until(s, ("TIMEOUT",))
    ok(d.get("state") == "TIMEOUT" and dm.reg16(s, 0) & 1, "time limit: %s opt0 %04x" % (t[:300], dm.reg16(s, 0)), bad)
    s.run_for(3.0); d, t = pw(s); ok(d.get("state") == "TIMEOUT", "TIMEOUT must latch: %s" % d.get("state"), bad)
    s.run_for(0.6); ok(led(s) in (0, None), "CHARGE LED after TIMEOUT: %s" % led(s), bad)
    end(s, bad)
    s2 = chg(an7=640, bts=700, vbat=6500)
    d, t = until(s2, ("PRE",))
    pwc(s2, "tick 10")
    d, t = until(s2, ("TIMEOUT",))
    ok(d.get("state") == "TIMEOUT" and dm.reg16(s2, 0) & 1, "first phase limit: %s" % t[:300], bad)
    end(s2, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_chg_gate():
    """the gate in main/drivers/i2c.c i2c_write(): a charger write that does not come from the manager's own write step is refused (I2C_DENIED)
    - an ICOM value too, while the manager runs; `charger off` = charge inhibited, then nothing more is written; `charger on` again"""
    bad = []; res = {}
    s = chg(an7=800); b = s.board
    d, t = until(s, ("FAST",))
    buf = SCR + 0x3000
    for reg, val, why in ((0x02, 0x00C0, "ICOM's 192 mA"), (0x02, 0x0400, "1024 mA"), (0x04, 0x2100, "8448 mV"), (0x0E, 0x4000, "3200 mA"), (0x34, 0x8000, "HIZ"), (0x00, 0x060E, "ICOM's opt0")):
        n = len(b.bq.writes)
        s.m.uc.mem_write(buf, struct.pack("<H", val))
        r = s.m.call("i2c_write", 1, 0x6B, reg, buf, 2); r = r - (1 << 32) if r is not None and r & 0x80000000 else r
        ok(r == -4 and len(b.bq.writes) == n, "%02x = %04x (%s) from outside the manager: %s, writes %s" % (reg, val, why, r, b.bq.writes[n:]), bad)
    res["off"] = pwc(s, "off"); s.run_for(1.5)
    ok(dm.reg16(s, 0) & 1, "charger off: not inhibited (%04x)" % dm.reg16(s, 0), bad)
    n = len(b.bq.writes); s.run_for(2.0)
    d, t = pw(s)
    ok(len(b.bq.writes) == n and d.get("manager") == "off", "written after `charger off`: %s / %s" % (b.bq.writes[n:][:6], t[:200]), bad)
    s.m.uc.mem_write(buf, struct.pack("<H", 0x00C0))
    r = s.m.call("i2c_write", 1, 0x6B, 0x02, buf, 2); r = r - (1 << 32) if r is not None and r & 0x80000000 else r
    ok(r == -4, "manager off: the write was not refused (%s)" % r, bad)
    res["on"] = pwc(s, "on")
    d, t = until(s, ("FAST",))
    ok(d.get("state") == "FAST", "`charger on`: %s" % t[:200], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_chg_pass_time():
    """non-blocking: one I2C transaction (or one sub-CPU step) per main-loop pass; the longest power_poll() pass stays under 2 ms
    while the manager charges (pw_poll_us_max), and the manager's cycles keep running"""
    bad = []
    s = chg(an7=800)
    d, t = until(s, ("FAST",))
    c0 = s.u32("pw_cycles"); s.run_for(5.0)
    us = s.u32("pw_poll_us_max"); c1 = s.u32("pw_cycles"); parts = (s.u32("pw_sub_us_max"), s.u32("pw_mgr_us_max"))
    ok(us < 2000, "power_poll() took %d us" % us, bad)
    ok(c1 - c0 >= 8, "manager cycles in 5 s: %d" % (c1 - c0), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, poll_us=us, sub_mgr_us=parts, cycles=c1 - c0)


@test
def t_chg_eeprom():
    """an EEPROM settings commit (RIIC0, eepcfg_poll in steps) while the manager runs its charger steps (RIIC1): the commit ends OK
    with block S only, the manager keeps charging with ICOM's values, cycles go on during the commit"""
    import test_fw_settings as ts
    bad = []
    s = chg(an7=800, eep=True); s.port = Port(s)
    d, t = until(s, ("FAST",))
    c0 = s.u32("pw_cycles")
    st, det = ts.put(s, "af=33")
    c1 = s.u32("pw_cycles")
    ok(st == F.OK, "commit: %s" % st, bad)
    ok(c1 - c0 >= 1, "no charger cycle during the commit (%d)" % (c1 - c0), bad)
    s.run_for(2.0); d, t = pw(s)
    ok(d.get("state") == "FAST" and d.get("chip") == "40/78", "after the commit: %s" % t[:300], bad)
    bad += s.pair.problems()
    end(s, bad)
    return dict(passed=not bad, bad=bad, cycles=c1 - c0)


@test
def t_chg_console():
    """the service console's `charger`: the full status (manager, state, hold, source, pack, charger ADC, temperature, limits)"""
    import test_fw_console as tc
    bad = []
    s = chg(an7=800)
    d, t = until(s, ("FAST",))
    tc.connect(s)
    out = tc.cmd(s, "charger")
    ok("manager=on" in out and "state=FAST" in out and "chip=40/78" in out and "temp=ok" in out and "ichg_set=192" in out, "console: %r" % out[-800:], bad)
    out2 = tc.cmd(s, "charger events")
    ok("manager on" in out2, "events: %r" % out2[-400:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, out=out[-600:])


# ---------------------------------------------------------------- 20261221 field use on battery: low battery, HI VOLTAGE
def rad_msg(s): return s.m.mem(s.syms["rad_msg"], 41).split(b"\0")[0].decode(errors="replace")
def ev_flags(s):
    """app_m.pw flags / lowbat_s (struct o705_power bytes 29 / 30, after temp_state at 28)"""
    a = s.syms["app_m"] + 204
    return struct.unpack("<BB", s.m.mem(a + 29, 2))

@test
def t_lowbat_off():
    """on the pack alone (no DC, no USB) above count 0x2AB: no warning; BTVIN below it (660 = 5.93 V): LOW BATTERY (EV_POWER flag 1 with
    the seconds left, the message line "LOW BATTERY 5.93V OFF IN ..s" again while it holds, the log), still on 20 s later; 30 s after the
    first low reading: power-off into deep standby (stock FUN_2000ca3c: 300 ticks), the charger left alone (no source: never started),
    the operating state flushed first (power_off), the POWER key + DC + USB armed as wake sources (20261225: no supply left, plugging one in wakes the radio to charge)"""
    bad = []; res = {}
    s = chg(an7=760, bts=790, dc=False, run=4.0, ds=True, rx=True); b = s.board
    ok(rxrig.app_state(s)["rx"] == F.RX_RUNNING, "RX not running: %s" % rxrig.app_state(s), bad)
    d, t = pw(s); f = ev_flags(s)
    ok(d.get("lowbat") == "0" and f[0] & 1 == 0 and "LOW BATTERY" not in rad_msg(s), "pack at count 760: lowbat %s flags %s msg %r" % (d.get("lowbat"), f, rad_msg(s)), bad)
    b.adc.an[7] = 660; b.ana["bts"] = 686
    s.run_for(3.0)
    d, t = pw(s); f = ev_flags(s); res["msg"] = rad_msg(s); res["flags"] = f
    ok(d.get("lowbat") == "1" and f[0] & 1 and 20 <= f[1] <= 30, "below count 0x2AB: lowbat %s EV_POWER flags %s" % (d.get("lowbat"), f), bad)
    ok(res["msg"].startswith("LOW BATTERY 5.93V OFF IN"), "message line %r" % res["msg"], bad)
    w0 = s.u32("rad_pw_warns"); s.run_for(20.0)
    ok(not standby(s), "off before 30 s", bad)
    ok(s.u32("rad_pw_warns") - w0 >= 4 and rad_msg(s).startswith("LOW BATTERY"), "the warning not repeated: %d, %r" % (s.u32("rad_pw_warns") - w0, rad_msg(s)), bad)
    ok(to_standby(s, 12), "no power-off 30 s after LOW BATTERY (STBCR1 %02x)" % s.board.cpg.r.get(STBCR1, 0), bad)
    log = s.ram_log()
    ok("power: LOW BATTERY: 5930 mV (AN7 660) on the pack alone - power-off in 30 s" in log and "power: off (low battery) - deep standby" in log, "log: %s" % log[-600:], bad)
    ok(s.ds.r.get(DSSSR, 0) == 0x2408 and not b.pwrs_on and not b.bq.writes, "deep standby: DSSSR %04x (want 2408: POWER key + DC + USB, 20261225) PWRS %s charger writes %d" % (s.ds.r.get(DSSSR, 0), b.pwrs_on, len(b.bq.writes)), bad)
    ok(not s.m.violations and s.wdt_reset_at is None, "violations %s / watchdog" % s.m.violations[:3], bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_lowbat_release():
    """LOW BATTERY released by a supply (DC plugged in: no power-off however long), again on the pack alone; released when the pack
    recovers above count 0x30A only (690 = between: still low); `charger lowbat off` = warning only (no power-off after 40 s, the seconds
    left 0xFF, the message without OFF IN), never low with no pack reading (count below 0x216), `charger lowbat on` again (no power-off then)"""
    bad = []; res = {}
    s = chg(an7=660, bts=686, dc=False, run=4.0, ds=True, rx=True); b = s.board
    ok(ev_flags(s)[0] & 1, "low at the start: %s" % (ev_flags(s),), bad)
    b.pins[(7, 8)] = 0; b.pins[(9, 0)] = 1; b.ana["vin"] = 700; b.bq.vbus_mv = 13800
    s.run_for(3.0)
    ok(not ev_flags(s)[0] & 1 and pw(s)[0].get("lowbat") == "0", "DC plugged in: still low %s" % (ev_flags(s),), bad)
    s.run_for(35.0); ok(not standby(s), "powered off with DC present", bad)
    b.pins[(7, 8)] = 1; b.pins[(9, 0)] = 0; b.ana["vin"] = 0; b.bq.vbus_mv = 0
    s.run_for(3.0); ok(ev_flags(s)[0] & 1, "DC unplugged at count 660: not low %s" % (ev_flags(s),), bad)
    b.adc.an[7] = 690; b.ana["bts"] = 718; s.run_for(2.0)
    ok(ev_flags(s)[0] & 1, "count 690 (below the release 0x30A): released %s" % (ev_flags(s),), bad)
    b.adc.an[7] = 800; b.ana["bts"] = 832; s.run_for(2.0)
    ok(not ev_flags(s)[0] & 1, "count 800: still low %s" % (ev_flags(s),), bad)
    res["off"] = pwc(s, "lowbat off")
    b.adc.an[7] = 650; b.ana["bts"] = 676; s.run_for(3.0)
    f = ev_flags(s); res["msg"] = rad_msg(s)
    ok(f[0] & 1 and f[1] == 0xFF and res["msg"].startswith("LOW BATTERY") and "OFF IN" not in res["msg"], "lowbat off: flags %s msg %r (%s)" % (f, res["msg"], res["off"]), bad)
    s.run_for(40.0); ok(not standby(s), "lowbat off: powered off anyway", bad)
    b.adc.an[7] = 300; b.ana["bts"] = 100; b.pins[(5, 9)] = 1; s.run_for(3.0)
    ok(not ev_flags(s)[0] & 1, "no pack reading (count 300): low %s %s" % (ev_flags(s), pw(s)[1][:400]), bad)
    res["on"] = pwc(s, "lowbat on")
    ok("after 30 s" in res["on"], "lowbat on: %r" % res["on"], bad)
    s.run_for(35.0); ok(not standby(s), "powered off without a pack reading", bad)
    ok("power: low battery over (supply present" in s.ram_log() and "power: low battery over (pack recovered" in s.ram_log(), "log: %s" % s.ram_log()[-800:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_vmeter_source():
    """20261222v94 (owner, on the pack alone the voltmeter read 0.5 V = the empty DC jack): the "Vin" meter shows the supply that feeds the radio. DC at the jack
    (13.2 V, VIN count 700): "Vin 13.2V". On the pack alone (BTVIN count 870 = 7.8 V; the sub-CPU's VIN residue 27 counts = 0.5 V): "Vbat 7.8V" (pack_mv), not 0.5 V;
    back on DC: Vin again; no supply report at all and a DC reading: unchanged (Vin)"""
    bad = []; res = {}
    def txt(s):
        poke(s, "rad_meter_sel", 6)                                  # MT_VD
        s.m.call("rad_meter_value_text", SCR, 64); return text_at(s, SCR, 64)
    s = chg(an7=800, vin=700, run=4.0)
    res["dc"] = txt(s)
    ok(res["dc"] == "Vin 13.2V", "on DC: %r" % res["dc"], bad)
    end(s, bad)
    s = chg(an7=870, dc=False, run=4.0)
    s.board.ana["vin"] = 27; s.run_for(5.0)
    res["pack"] = txt(s)
    ok(res["pack"] == "Vbat 7.8V", "on the pack alone: %r (VIN residue 0.5 V must not show)" % res["pack"], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_hivolt():
    """DC above ICOM's window (VIN count 880 = 16.6 V, 8 bit 0xDC > 0xD2): HI VOLTAGE - EV_POWER flag 2, "HI VOLTAGE 16.6V DC" on the
    message line (again while it holds), the log line; no power-off, the charge held (vin); back to 13.2 V (count 700): over, the flag
    clear, the message no longer repeated"""
    bad = []; res = {}
    s = chg(an7=800, vin=700, run=4.0, ds=True); b = s.board
    ok(not ev_flags(s)[0] & 2 and pw(s)[0].get("hivolt") == "0", "13.2 V: hivolt %s" % (ev_flags(s),), bad)
    b.ana["vin"] = 880; s.run_for(5.0)
    f = ev_flags(s); res["msg"] = rad_msg(s); d, t = pw(s)
    ok(f[0] & 2 and d.get("hivolt") == "1", "16.6 V: flags %s hivolt %s" % (f, d.get("hivolt")), bad)
    ok(res["msg"].startswith("HI VOLTAGE 16.6V DC"), "message %r" % res["msg"], bad)
    ok("power: HI VOLTAGE: DC 16610 mV above ICOM's 15.86 V (VIN 880)" in s.ram_log(), "log: %s" % s.ram_log()[-500:], bad)
    w0 = s.u32("rad_pw_warns"); s.run_for(10.0)
    ok(not standby(s) and s.u32("rad_pw_warns") - w0 >= 2, "no power-off, repeated: standby %s warns %d" % (standby(s), s.u32("rad_pw_warns") - w0), bad)
    ok(d.get("state") != "FAST" or "vin" in d.get("hold", ""), "charging above the window: %s" % t[:200], bad)
    b.ana["vin"] = 700; s.run_for(5.0)
    w1 = s.u32("rad_pw_warns"); s.run_for(6.0)
    ok(not ev_flags(s)[0] & 2 and pw(s)[0].get("hivolt") == "0" and s.u32("rad_pw_warns") == w1, "13.2 V again: flags %s warns +%d" % (ev_flags(s), s.u32("rad_pw_warns") - w1), bad)
    ok("power: HI VOLTAGE over" in s.ram_log(), "log over", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)

# ---------------------------------------------------------------- 20261222v94: auto power-off and backlight timer (app/idle.c)
# The timers run in minutes / seconds of real time, the emulator in seconds of virtual time at ~5 s of wall time each: the cases move the
# operator's last-activity stamp (idle_t_act, a global of app/idle.c) back in time instead of waiting.
def poke(s, name, v, fmt="<i"): s.m.uc.mem_write(s.syms[name], struct.pack(fmt, v))
def now_ms(s): return s.u32("api_clock_ms")
def idle_ago(s, ms): poke(s, "idle_t_act", (now_ms(s) - ms) & 0xFFFFFFFF, "<I"); poke(s, "idle_t_busy", (now_ms(s) - ms) & 0xFFFFFFFF, "<I")
def age_ms(s, name="idle_t_act"): return (now_ms(s) - s.u32(name)) & 0xFFFFFFFF
def bl(s): return s.board.sub.backlight
APO30 = 30 * 60000

@test
def t_idle_defaults():
    """20261222v94: both timers are OFF by default (nothing changes for anyone who does not choose them): apo 0, backlight timer 0; the
    operator idle for 3 hours (the stamp moved back): the backlight stays at its level (60), no warning, no power-off"""
    bad = []
    s = session()
    ok(s.u32("idle_apo_min") == 0 and s.u32("idle_bl_s") == 0, "defaults: apo %d bl %d" % (s.u32("idle_apo_min"), s.u32("idle_bl_s")), bad)
    idle_ago(s, 3 * 3600 * 1000); s.run_for(3.0)
    ok(bl(s) == 60 and not standby(s) and not rad_msg(s).startswith("Auto power off") and s.u32("idle_dimmed") == 0, "3 h idle, timers off: backlight %d standby %s msg %r" % (bl(s), standby(s), rad_msg(s)), bad)
    return dict(passed=not bad, bad=bad)

@test
def t_idle_bl_wake():
    """the backlight timer (15 s): idle 14 s = lit; idle 16 s = dimmed to 1 (idle_dimmed); the waking key (MENU) does NOT act (the screen stays
    MAIN, backlight 60 again); the next press acts (MENU opens); dimmed again: a touch on the band target wakes and does not open BAND; the
    dial wakes and does not tune (a second turn does); the activity restarts the timer (still lit 1 s after the wake)"""
    import uirig as U
    bad = []
    s = session(); poke(s, "idle_bl_s", 15)
    idle_ago(s, 14000); s.run_for(0.6)
    ok(bl(s) == 60 and not s.u32("idle_dimmed"), "14 s idle: backlight %d" % bl(s), bad)
    idle_ago(s, 16000); s.run_for(1.5)
    ok(bl(s) == 1 and s.u32("idle_dimmed") == 1, "16 s idle: backlight %d dimmed %d" % (bl(s), s.u32("idle_dimmed")), bad)
    U.key(s, U.K_MENU, after=0.6)
    ok(bl(s) == 60 and not s.u32("idle_dimmed") and U.screen(s) == "MAIN", "waking key acted or did not wake: backlight %d screen %s" % (bl(s), U.screen(s)), bad)
    s.run_for(1.0); ok(bl(s) == 60, "relit and dimmed again at once: %d" % bl(s), bad)
    U.key(s, U.K_MENU, after=0.6)
    ok(U.screen(s) == "MENU", "second MENU press did not act: %s" % U.screen(s), bad)
    U.key(s, U.K_EXIT, after=0.6)
    idle_ago(s, 16000); s.run_for(1.5)
    ok(bl(s) == 1, "dimmed again (touch case): %d" % bl(s), bad)
    U.tap(s, *U.MAIN_BANDT, after=0.6)
    ok(bl(s) == 60 and U.screen(s) == "MAIN", "waking touch: backlight %d screen %s (BAND opened = it acted)" % (bl(s), U.screen(s)), bad)
    idle_ago(s, 16000); s.run_for(1.5)
    ok(bl(s) == 1, "dimmed again (dial case): %d" % bl(s), bad)
    hz = s.u32("rad_hz"); U.dial(s, 3, after=0.8)
    ok(bl(s) == 60 and s.u32("rad_hz") == hz, "waking dial turn: backlight %d Hz %d -> %d" % (bl(s), hz, s.u32("rad_hz")), bad)
    U.dial(s, 3, after=0.8)
    ok(s.u32("rad_hz") != hz, "the next dial turn did not tune: %d" % s.u32("rad_hz"), bad)
    ok(s.u32("idle_eaten") >= 3, "swallowed wake events: %d" % s.u32("idle_eaten"), bad)
    ok(not s.board.tx_seen, "transmit seen", bad)
    return dict(passed=not bad, bad=bad)

@test
def t_idle_bl_special_keys():
    """dimmed: POWER held 2 s still powers off (the wake key must not eat the power-off)"""
    bad = []; press = []
    key = lambda t: 0 if any(a <= t < z for a, z in press) else 1
    s = session(pwrk=key); poke(s, "idle_bl_s", 15)
    idle_ago(s, 16000); s.run_for(1.5)
    ok(bl(s) == 1, "not dimmed: %d" % bl(s), bad)
    press.append((s.m.t() + 0.1, s.m.t() + 2.7))
    ok(to_standby(s, 8), "POWER held 2.6 s on a dimmed screen: no deep standby", bad)
    dead_end(s, bad)
    return dict(passed=not bad, bad=bad)

@test
def t_idle_bl_splash():
    """dimming must not break the splash / start screen: the timer is armed, the operator's last activity is hours back, the start screen is up
    (the receiver start never comes, as in key_off_on_splash): the backlight stays at 60 and the splash stays - the timers start with the home screen"""
    bad = []
    inner = rxrig.setup_rx(); ds = tb.Ds(0)
    def extra(s_):
        inner(s_); s_.board.add(0xFCFF1800, 0xFCFF1812, ds)
    extra.__module__ = "dsprig"
    s = tb.session(extra=extra); s.ds = ds
    s.m.uc.mem_write(s.syms["rad_ui_start"], tb.BXLR)
    poke(s, "idle_bl_s", 15); poke(s, "idle_apo_min", 30); idle_ago(s, 5 * 3600 * 1000)
    s.run_for(3.0)
    ok(s.u32("app_home_shown") == 0 and tb.is_splash(tb.splash_sig(s)), "splash at 3 s: home %d" % s.u32("app_home_shown"), bad)
    ok(bl(s) == 60 and s.u32("idle_dimmed") == 0 and not standby(s), "splash: backlight %d dimmed %d standby %s" % (bl(s), s.u32("idle_dimmed"), standby(s)), bad)
    return dict(passed=not bad, bad=bad)

@test
def t_idle_bl_tx():
    """TX wakes a dimmed screen and counts as activity: rad_tx_st 2 (ON) while dimmed: backlight 60 within a second, no new dimming while it lasts"""
    bad = []
    s = session(); poke(s, "idle_bl_s", 15)
    idle_ago(s, 16000); s.run_for(1.5)
    ok(bl(s) == 1, "not dimmed: %d" % bl(s), bad)
    poke(s, "rad_tx_st", 2); s.run_for(1.5)
    ok(bl(s) == 60 and not s.u32("idle_dimmed"), "TX ON while dimmed: backlight %d" % bl(s), bad)
    s.run_for(3.0)
    ok(bl(s) == 60 and age_ms(s) < 3000, "during TX: backlight %d, activity stamp %d ms old" % (bl(s), age_ms(s)), bad)
    poke(s, "rad_tx_st", 0)
    return dict(passed=not bad, bad=bad)

@test
def t_apo_off():
    """auto power off (30 min) with the backlight timer (15 s): idle 29 min 58 s - 62 s: dimmed; when 60 s remain the warning "Auto power off in
    <n> s - touch to cancel" appears on the message line and the backlight is lit again; counting down every second; at the end the normal
    power-off path (log, state flushed) into deep standby with diag's end state"""
    bad = []
    s = session(); poke(s, "idle_apo_min", 30); poke(s, "idle_bl_s", 15)
    idle_ago(s, APO30 - 90000); s.run_for(1.5)
    ok(bl(s) == 1 and not rad_msg(s).startswith("Auto power off"), "90 s before: backlight %d msg %r" % (bl(s), rad_msg(s)), bad)
    idle_ago(s, APO30 - 59000); s.run_for(1.2)
    m1 = rad_msg(s)
    ok(m1.startswith("Auto power off in ") and m1.endswith(" s - touch to cancel") and len(m1) <= 40, "warning text %r" % m1, bad)
    ok(bl(s) == 60 and not s.u32("idle_dimmed"), "the warning must light the screen: backlight %d" % bl(s), bad)
    n1 = int(m1.split()[4]) if m1.startswith("Auto power off in ") else -1
    ok(54 <= n1 <= 59, "countdown shows %d s (about 58 s)" % n1, bad)
    s.run_for(3.0); m2 = rad_msg(s)
    n2 = int(m2.split()[4]) if m2.startswith("Auto power off in ") else -1
    ok(n2 < n1 and n1 - n2 in (2, 3, 4), "countdown does not run: %d -> %d" % (n1, n2), bad)
    ok(not standby(s), "off too early", bad)
    idle_ago(s, APO30 - 2500)
    ok(to_standby(s, 8), "no deep standby at the end of the countdown", bad)
    ok(any("idle: auto power off after 30 min" in l for l in tb.app_log(s)) and "power: off (" in s.ram_log(), "app log %s, RT-core log: %s" % (tb.app_log(s)[-4:], s.ram_log()[-300:]), bad)
    ok(s.u32("idle_poweroffs") == 1, "power-off requests of the idle timer: %d" % s.u32("idle_poweroffs"), bad)
    dead_end(s, bad)
    return dict(passed=not bad, bad=bad)

@test
def t_apo_cancel():
    """the warning is cancelled by a touch (and by a key / the dial): the message goes, the timer starts again from now (no power-off, no new
    warning for the next 5 s), the touch acts as a normal touch (the screen is lit)"""
    import uirig as U
    bad = []
    s = session(); poke(s, "idle_apo_min", 30)
    idle_ago(s, APO30 - 30000); s.run_for(1.5)
    ok(rad_msg(s).startswith("Auto power off in "), "no warning: %r" % rad_msg(s), bad)
    U.tap(s, 240, 150, after=0.8)
    ok(not rad_msg(s).startswith("Auto power off") and s.u32("idle_warn") == 0, "warning not cancelled: %r" % rad_msg(s), bad)
    ok(age_ms(s) < 5000, "activity stamp not renewed: %d ms" % age_ms(s), bad)
    s.run_for(6.0)
    ok(not standby(s) and not rad_msg(s).startswith("Auto power off"), "power-off or warning after the cancel: standby %s msg %r" % (standby(s), rad_msg(s)), bad)
    idle_ago(s, APO30 - 30000); s.run_for(1.5)
    ok(rad_msg(s).startswith("Auto power off in "), "second warning: %r" % rad_msg(s), bad)
    U.key(s, U.K_EXIT, after=0.8)
    ok(not rad_msg(s).startswith("Auto power off") and age_ms(s) < 5000, "a key did not cancel: %r" % rad_msg(s), bad)
    return dict(passed=not bad, bad=bad)

@test
def t_apo_guards():
    """never power off while transmitting or while a beacon is scheduled: TX ON (rad_tx_st 2) and ARMED (1) with the timer at its end: no
    power-off, the timer restarts when the TX ends; the APRS auto beacon on (aprs_cfg on + tx + every 5 min): no power-off however long idle,
    and the timer counts from the moment the beacon is switched off"""
    bad = []
    s = session(); poke(s, "idle_apo_min", 30)
    idle_ago(s, APO30 - 2500); poke(s, "rad_tx_st", 2); s.run_for(6.0)
    ok(not standby(s) and not rad_msg(s).startswith("Auto power off"), "TX ON: standby %s msg %r" % (standby(s), rad_msg(s)), bad)
    idle_ago(s, APO30 - 2500); poke(s, "rad_tx_st", 1); s.run_for(6.0)
    ok(not standby(s), "TX ARMED: standby", bad)
    poke(s, "rad_tx_st", 0); s.run_for(1.5)
    ok(not standby(s) and age_ms(s) < 4000 and s.u32("idle_warn") == 0, "after the TX: standby %s stamp %d ms" % (standby(s), age_ms(s)), bad)
    idle_ago(s, APO30 - 2500)
    a = s.syms["aprs_cfg"]; s.m.uc.mem_write(a, struct.pack("<iiiii", 1, 1, 0, 0, 1))
    s.run_for(6.0)
    ok(not standby(s) and s.u32("idle_warn") == 0, "beacon on: standby %s warn %d" % (standby(s), s.u32("idle_warn")), bad)
    s.m.uc.mem_write(a, struct.pack("<iiiii", 0, 0, 0, 0, 0)); s.run_for(2.0)
    ok(not standby(s) and age_ms(s, "idle_t_busy") < 5000, "beacon off: standby %s busy stamp %d ms" % (standby(s), age_ms(s, "idle_t_busy")), bad)
    return dict(passed=not bad, bad=bad)

@test
def t_apo_remote():
    """a client that CHANGES the radio's state (aux ring SET_FREQ, as CI-V / the API do) is operator activity for the power-off timer (not for the
    backlight); one that only reads (PING, SETTINGS_GET) is not"""
    bad = []
    s = session(); poke(s, "idle_apo_min", 30); poke(s, "idle_bl_s", 15); p = Port(s)
    idle_ago(s, APO30 - 90000); s.run_for(1.5)
    ok(bl(s) == 1, "not dimmed: %d" % bl(s), bad)
    p.call(F.PING); p.call(F.SETTINGS_GET, F.setting("af")); s.run_for(1.5)
    ok(age_ms(s) >= APO30 - 90000 and bl(s) == 1, "a read counted as activity: %d ms, backlight %d" % (age_ms(s), bl(s)), bad)
    p.call(F.SET_FREQ, F.freq(7080000)); s.run_for(1.5)
    ok(s.u32("rad_hz") == 7080000 and age_ms(s, "idle_t_busy") < 5000, "SET_FREQ: Hz %d, power-off stamp %d ms old (want < 5000)" % (s.u32("rad_hz"), age_ms(s, "idle_t_busy")), bad)
    ok(bl(s) == 1 and age_ms(s) >= APO30 - 90000, "a remote change is no operator activity for the screen: backlight %d, operator stamp %d ms old" % (bl(s), age_ms(s)), bad)
    ok(not standby(s) and s.u32("idle_warn") == 0, "warning / power-off after the remote change: standby %s warn %d" % (standby(s), s.u32("idle_warn")), bad)
    return dict(passed=not bad, bad=bad)

# ---------------------------------------------------------------- 20261225 charging while off (owner: "after switching off with the POWER key
# the radio does not charge the battery... and it should"; ported from main/diag/m_power.c charge_off_enter / charge_off_poll / deep_standby)
CO_PINS = {(5, 3), (7, 11), (10, 5)}       # still driven while charging off: SCTXD idle + SCTRG (the sub-CPU link = TEMP), BATTDS (CHARGE LED)
OFF_ICHG = {"DC": 960, "USB1": 192, "USB2": 448, "USB3": 704, "USB4": 960}  # ICOM's off profile (table 0x202d7cf2, main/diag/M_POWER.md 4)
WK_KEY, WK_DC, WK_USB, WK_PACK = 0x0400, 0x0008, 0x2000, 0x0010

def driven_pins(s):
    g = s.board.gpio
    return {(n, i) for n in range(1, 12) for i in range(16) if g.driven(n, i) in (0, 1)}
def hold_key(press, s, secs=2.6): press.append((s.m.t() + 0.1, s.m.t() + 0.1 + secs))
def tap_key(press, s): press.append((s.m.t() + 0.1, s.m.t() + 0.4))
def keyfn(press): return lambda t: 0 if any(a <= t < z for a, z in press) else 1

def dark(s, bad, what):
    """charging while off: display and backlight dark, power LED off, receiver / PWRS off, every other pin released as in deep standby"""
    b = s.board
    ok(b.sub.backlight == 0 and s.u32("hmi_lcd_ok") == 0 and b.gpio.driven(8, 15) != 1,
       "%s: display not dark (backlight %s, hmi_lcd_ok %d, LCD_PWS %s)" % (what, b.sub.backlight, s.u32("hmi_lcd_ok"), b.gpio.driven(8, 15)), bad)
    ok(not b.pwrs_on and not s.m.led(), "%s: PWRS %s power LED %s" % (what, b.pwrs_on, s.m.led()), bad)
    extra = sorted(driven_pins(s) - CO_PINS)
    ok(not extra, "%s: pins still driven while off: %s" % (what, extra[:8]), bad)
    ok(not standby(s), "%s: in deep standby (STBCR1 %02x) - it must charge" % (what, s.board.cpg.r.get(STBCR1, 0)), bad)

def off_end(s, bad, wake, what):
    """the deep-standby entry after charging while off: diag's end state, the charger inhibited, wake sources `wake`"""
    b = s.board
    ok(standby(s), "%s: no deep standby" % what, bad)
    ok(s.ds.r.get(DSSSR, 0) == wake, "%s: DSSSR %04x, want %04x" % (what, s.ds.r.get(DSSSR, 0), wake), bad)
    ok(s.ds.r.get(DSESR, 0) & 0x2418 == 0, "%s: DSESR %04x: wake edges must be falling" % (what, s.ds.r.get(DSESR, 0)), bad)
    ok(not driven_pins(s), "%s: pins driven in deep standby: %s" % (what, sorted(driven_pins(s))[:8]), bad)
    ok(not b.wdt.running() and b.sub.mode == 1 and b.sub.backlight == 0, "%s: watchdog %s sub mode %d backlight %d" % (what, b.wdt.running(), b.sub.mode, b.sub.backlight), bad)
    charger_ok(s, bad)
    ok(not b.sub.txs and not b.tx_seen and not s.m.violations, "%s: transmit / violations %s" % (what, s.m.violations[:3]), bad)

def run_off(s, secs):
    """run secs, stopping at a deep-standby entry (a machine in its WFI loop runs very slowly)"""
    t_end = s.m.t() + secs
    s.m.run(until=lambda: standby(s) or s.m.t() >= t_end, chunk=2000, max_seconds=600)

def to_charge(s, limit=12.0):
    d, t = until(s, ("FAST",), limit); return settle(s)

@test
def t_off_charge():
    """POWER held 2 s with the receiver running, DC + a pack: the radio goes off but CHARGES - display + backlight dark, power LED off, the
    receiver and PWRS off, every pin but the sub-CPU link and the CHARGE LED released; the manager on ICOM's OFF profile (DC: 960 mA, the
    off time limits: AN7 800 < 0x338 = 660 min), ChargeOption0 060E, the CHARGE LED on; the temperature watch stays (TEMP_PWS fed; hot ->
    WAIT, inhibited, LED off, still charging-off; back in range -> FAST); never a transmission"""
    bad = []; res = {}; press = []
    s = chg(an7=800, rx=True, ds=True, pwrk=keyfn(press), run=1.0); b = s.board
    ok(rxrig.app_state(s)["rx"] == F.RX_RUNNING and b.pwrs_on, "RX not running before", bad)
    to_charge(s)
    hold_key(press, s); run_off(s, 5.0)
    if standby(s): ok(False, "POWER held with DC + pack: deep standby, no charging while off", bad); return dict(passed=False, bad=bad)
    log = s.ram_log()
    ok("power: off (POWER_OFF (application: POWER held 2 s)) - charging while off" in log and "rx: off" in log, "log: %s" % log[-600:], bad)
    d, t = to_charge(s); res["off"] = t[:400]
    ok(d.get("state") == "FAST" and d.get("profile") == "off" and d.get("ichg_set") == "960" and d.get("src") == "DC", "charging while off: %s" % t[:500], bad)
    ok(dm.reg16(s, 0x02) == 960 and dm.reg16(s, 0x00) == 0x060E and dm.reg16(s, 0x04) == 0x20C0 and dm.reg16(s, 0x0E) == 0x3800,
       "registers: ichg %d opt0 %04x vchg %04x iin %04x" % (dm.reg16(s, 2), dm.reg16(s, 0), dm.reg16(s, 4), dm.reg16(s, 0xE)), bad)
    ok(d.get("limit_min") == "660", "off-profile time limit (DC, AN7 < 0x338): %s" % d.get("limit_min"), bad)
    s.run_for(0.6); ok(led(s) == 1, "CHARGE LED while charging off: %s" % led(s), bad)
    dark(s, bad, "charging off")
    n0 = len(b.sub.frames_all)
    b.ana["temp"] = 940
    d, t = until(s, ("WAIT",), 8.0); d, t = settle(s)
    ok(d.get("state") == "WAIT" and "hot" in d.get("hold", "") and dm.reg16(s, 0) & 1, "hot while off: %s opt0 %04x" % (t[:300], dm.reg16(s, 0)), bad)
    s.run_for(2.0); ok(led(s) in (0, None), "hot: CHARGE LED %s" % led(s), bad)
    dark(s, bad, "hot")
    b.ana["temp"] = 420
    d, t = to_charge(s)
    ok(d.get("state") == "FAST" and not dm.reg16(s, 0) & 1, "back in range: %s" % t[:300], bad)
    ok(any(f in ("fc0204fe", "fc0205fe") for f in b.sub.frames_all) or b.sub.cmd[2] & 4, "TEMP_PWS not fed while off", bad)
    ok(not b.sub.txs and not b.tx_seen and not s.m.violations, "transmit / violations %s" % s.m.violations[:3], bad)
    dm.limits(s, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_off_charge_ends():
    """charging while off ends in deep standby: the DC supply unplugged -> charger inhibited, deep standby with the POWER key + DC + USB armed
    (no supply left: plugging one in wakes the radio to charge); the pack FULL with DC still there -> inhibited, deep standby with the POWER
    key + USB armed (DC present: not armed, it would not give a falling edge anyway)"""
    bad = []; press = []
    s = chg(an7=800, ds=True, rx=True, pwrk=keyfn(press)); b = s.board
    to_charge(s); hold_key(press, s); run_off(s, 5.0)
    if standby(s): ok(False, "POWER held with DC + pack: deep standby, no charging while off", bad); return dict(passed=False, bad=bad)
    d, t = to_charge(s); ok(d.get("profile") == "off" and d.get("state") == "FAST", "not charging off: %s" % t[:300], bad)
    b.pins[(7, 8)] = 1; b.pins[(9, 0)] = 0; b.ana["vin"] = 0; b.bq.vbus_mv = 0
    ok(to_standby(s, 6), "DC unplugged while charging off: no deep standby", bad)
    off_end(s, bad, WK_KEY | WK_DC | WK_USB, "DC unplugged")
    ok("power: charging while off ends (supply removed) - deep standby; wake: POWER key, DC, USB" in s.ram_log(), "log: %s" % s.ram_log()[-500:], bad)
    press2 = []
    s2 = chg(an7=800, ds=True, rx=True, pwrk=keyfn(press2)); b2 = s2.board
    to_charge(s2); hold_key(press2, s2); run_off(s2, 5.0); to_charge(s2)
    b2.bq.vbat_mv = 8400; b2.adc.an[7] = 885; b2.ana["bts"] = 920
    pwc(s2, "tick 1")
    ok(to_standby(s2, 10), "FULL while charging off: no deep standby (%s)" % pw(s2)[1][:300], bad)
    off_end(s2, bad, WK_KEY | WK_USB, "full")
    ok("FAST -> FULL" in s2.ram_log() and "charging while off ends (pack full)" in s2.ram_log(), "log: %s" % s2.ram_log()[-500:], bad)
    return dict(passed=not bad, bad=bad)

@test
def t_off_nosupply():
    """POWER held on the pack alone (no DC, no USB): deep standby at once (nothing to charge from), the charger never written, the POWER key
    + DC + USB armed as wake sources (falling edges) - a supply plugged in later wakes the radio into the charge-only start"""
    bad = []; press = []
    s = chg(an7=800, dc=False, usb=False, ds=True, rx=True, pwrk=keyfn(press))
    hold_key(press, s)
    ok(to_standby(s, 8), "no deep standby", bad)
    off_end(s, bad, WK_KEY | WK_DC | WK_USB, "pack alone")
    ok(not s.board.bq.writes, "charger written without a supply: %s" % s.board.bq.writes[:4], bad)
    ok("power: off (POWER_OFF (application: POWER held 2 s)) - deep standby; wake: POWER key, DC, USB" in s.ram_log(), "log: %s" % s.ram_log()[-400:], bad)
    return dict(passed=not bad, bad=bad)

@test
def t_wake_charge():
    """woken out of deep standby by DC (DSFR 0008) with a pack: the charge-only start CHARGES - dark (no screen, no backlight), nothing else
    started (no SD, no receiver), confirmed after 2 s, then the manager with ICOM's off profile (DC 960 mA), the CHARGE LED on; the same for a
    wake by USB (DSFR 2000): the off-profile current of the detected class"""
    bad = []; res = {}
    s = chg(an7=800, dsfr=WK_DC, run=1.0)
    log = s.ram_log()
    ok("charge-only start" in log and "woken by DC" in log and "sd:" not in log, "not a charge-only start: %s" % log[-400:], bad)
    d, t = to_charge(s); res["dc"] = t[:300]
    ok(d.get("state") == "FAST" and d.get("profile") == "off" and d.get("ichg_set") == "960" and dm.reg16(s, 0x02) == 960, "DC wake: %s" % t[:400], bad)
    ok(s.w.count() == 1, "charge-only start not confirmed (%d)" % s.w.count(), bad)
    s.run_for(0.6); ok(led(s) == 1, "CHARGE LED: %s" % led(s), bad)
    dark(s, bad, "DC wake")
    ok(s.u32("app_home_shown") == 0 and not s.board.pwrs_on, "something else started", bad)
    end(s, bad)
    u = chg(an7=800, dc=False, usb=True, dsfr=WK_USB, run=1.0)
    d, t = to_charge(u, 15.0); res["usb"] = t[:300]
    ok(d.get("state") == "FAST" and d.get("profile") == "off" and d.get("src") in OFF_ICHG and d.get("ichg_set") == str(OFF_ICHG.get(d.get("src"))), "USB wake: %s" % t[:400], bad)
    dark(u, bad, "USB wake")
    end(u, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_wake_unplug():
    """charge-only start (DC wake), then DC unplugged: back to deep standby, charger inhibited, POWER key + DC + USB armed (no loop: nothing
    present that wakes it again)"""
    bad = []
    s = chg(an7=800, dsfr=WK_DC, run=1.0); b = s.board
    to_charge(s)
    b.pins[(7, 8)] = 1; b.pins[(9, 0)] = 0; b.ana["vin"] = 0; b.bq.vbus_mv = 0
    ok(to_standby(s, 6), "unplugged in a charge-only start: no deep standby", bad)
    off_end(s, bad, WK_KEY | WK_DC | WK_USB, "unplugged")
    return dict(passed=not bad, bad=bad)

@test
def t_wake_key():
    """POWER in a charge-only start (DC wake, charging): a short press = the radio starts (charger inhibited, then a clean restart into the
    normal start: watchdog reset into the bootloader, DSFR flags cleared so the next start is a normal one); POWER held 2 s = off: charger
    inhibited, deep standby (POWER key + USB armed: DC is present)"""
    bad = []; res = {}; press = []
    s = chg(an7=800, dsfr=WK_DC, run=1.0, pwrk=keyfn(press))
    to_charge(s)
    tap_key(press, s)
    s.m.run(until=lambda: s.wdt_reset_at is not None or s.m.t() > press[-1][1] + 3.0, chunk=20000, max_seconds=600)
    ok(s.wdt_reset_at is not None, "short POWER press in charge-only: no restart", bad)
    ok(dm.reg16(s, 0) & 1, "charger not inhibited before the restart: opt0 %04x" % dm.reg16(s, 0), bad)
    ok("power: POWER pressed while charging off - restart into the normal start" in s.ram_log(), "log: %s" % s.ram_log()[-400:], bad)
    ok(s.ds.r.get(DSFR, 0) & 0x7FFF == 0, "DSFR flags left before the restart: %04x" % s.ds.r.get(DSFR, 0), bad)
    dm.limits(s, bad)
    press2 = []
    k = chg(an7=800, dsfr=WK_DC, run=1.0, pwrk=keyfn(press2))
    to_charge(k)
    hold_key(press2, k)
    ok(to_standby(k, 8), "POWER held 2 s in charge-only: no deep standby", bad)
    ok(k.wdt_reset_at is None, "POWER held: restarted instead of off", bad)
    off_end(k, bad, WK_KEY | WK_USB, "POWER held")
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_wake_notemp():
    """no temperature = no charge, also while off: a charge-only start (DC wake) with the sub-CPU silent (no TEMP report) never charges
    (hold notemp, the charger left inhibited), stays dark and waits (a late report could still come); the CHARGE LED stays off"""
    bad = []
    s = chg(an7=800, dsfr=WK_DC, sub_dead=True, run=1.0)
    s.run_for(10.0)
    d, t = pw(s)
    ok(d.get("state") not in ("PRE", "FAST") and "notemp" in d.get("hold", "") and (not s.board.bq.writes or dm.reg16(s, 0) & 1), "no temperature: %s" % t[:400], bad)
    ok(not standby(s) and led(s) in (0, None), "standby %s LED %s" % (standby(s), led(s)), bad)
    dm.limits(s, bad)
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
        print("%s fw-power/%-14s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-power: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
