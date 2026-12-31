#!/usr/bin/env python3
"""Emulation tests of the CI-V engine (milestone M4 WP-A: main/firmware/rtcore/civ.c on the USB data port ACM1, docs/M4_PLAN.md): suite `fw-civ`.

    scripts/dk.sh test python3 emu/fw/test_fw_civ.py [test ...]        (FW_FWM / FW_BUILD: another image)

Rig: the receiver rig (emu/fw/rxrig: 7074000 Hz USB FIL2, a station at 7075000 Hz -73 dBm) or the transmit rig of fw-tx, the USB host
model on ACM1 (interface 2). Address A4, controller E0. Goldens are the exact reply frames. Cases: reads (03 04 1A06 25 26 15 19 0F 1C 14);
sets (05 06 1A06 25 26 14 0A 0F 07) with the RT-core's state checked; FA for the unknown / out of range; frames to another address
ignored; the hamlib IC-705 (rig 3085) open / poll sequence; FA when another session holds the lease; PTT (1C 00 01 / 00) with the
heartbeat, TX_ABORT 200 ms after the PTT off, the heartbeat stopping 15 s after the last CI-V byte, DTR drop, TX disabled -> FA.
20261218 (API 0.9, rtcore/vfo.c): split 0F, VFO select / exchange / equalize 07, 25 / 26 00 + 01, RIT / dTX 21 00 / 01 / 02, split and dTX
keying on the transmit rig (the sub-CPU's hold records the transmit frequency), the hamlib split sequence; t_rigctl_net = real hamlib
4.6.2 rigctl over TCP (scripts/civ_rigctl_net.sh)."""
import os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb
import fwrig as F
import rxrig
from usbmodel.host import Host, CdcPort
import o705client as C

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok


def civ(*b): return bytes([0xFE, 0xFE, 0xA4, 0xE0] + list(b) + [0xFD])
def ans(*b): return bytes([0xFE, 0xFE, 0xE0, 0xA4] + list(b) + [0xFD])
FB, FA = ans(0xFB), ans(0xFA)


def session(tx=False):
    if tx:
        import test_fw_tx as T
        s, p = T.session()
    else:
        s = rxrig.session(); p = F.Port(s); p.call(F.HELLO, F.hello(0x0004))
    s.h = Host(s.m); s.h.enumerate()
    a1 = CdcPort(s.h); a1.open()
    return s, p, a1


def q(s, a1, frame, t=0.5):
    """send one CI-V frame, collect the reply frames for t s (emulated) or until one complete reply"""
    a1.write(frame)
    t_end = s.m.t() + t
    def c():
        while a1.poll_in(): pass
        return 0xFD in a1.rxbuf or s.m.t() >= t_end
    s.h.pump(c, insns=4_000_000_000, chunk=2000)
    t2 = min(t_end, s.m.t() + 0.02)
    s.h.pump(lambda: s.m.t() >= t2, insns=400_000_000, chunk=2000)
    while a1.poll_in(): pass
    out = bytes(a1.rxbuf); a1.rxbuf.clear()
    return out


def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(all(not e.writes for e in s.board.eeproms if e.addr not in (0x51, 0x53)), "EEPROM outside block S's chips written", bad)   # (v87: a changed operating state goes into block S within ~2 s, as fw-boot / fw-motion allow)


@test
def t_reads():
    """reads against goldens: 03 = 7074000, 04 = USB FIL2, 1A 06 = off, 25 00, 26 00, 19 00 = A4, 0F = off, 1C 00 = 00, 14 0A = 0026,
    15 02 near S9 (0120) for the -73 dBm station in the pass band, 15 15 Vd, 15 11 / 12 = 0 in receive; unknown 1E -> FA;
    to A5 -> nothing; a longer preamble FE FE FE ... answered; nothing written"""
    s, p, a1 = session(); bad = []; res = {}
    gold = [
        (civ(0x03), ans(0x03, 0x00, 0x40, 0x07, 0x07, 0x00)),
        (civ(0x04), ans(0x04, 0x01, 0x02)),
        (civ(0x1A, 0x06), ans(0x1A, 0x06, 0x00, 0x00)),
        (civ(0x25, 0x00), ans(0x25, 0x00, 0x00, 0x40, 0x07, 0x07, 0x00)),
        (civ(0x26, 0x00), ans(0x26, 0x00, 0x01, 0x00, 0x02)),
        (civ(0x19, 0x00), ans(0x19, 0x00, 0xA4)),
        (civ(0x0F), ans(0x0F, 0x00)),
        (civ(0x1C, 0x00), ans(0x1C, 0x00, 0x00)),
        (civ(0x14, 0x0A), ans(0x14, 0x0A, 0x00, 0x26)),
        (civ(0x15, 0x11), ans(0x15, 0x11, 0x00, 0x00)),
        (civ(0x15, 0x12), ans(0x15, 0x12, 0x00, 0x00)),
        (civ(0x1E), FA),
        (civ(0x25, 0x01), ans(0x25, 0x01, 0x00, 0x40, 0x07, 0x07, 0x00)),      # 20261218: VFO B (starts as the receiver: 7.074 USB FIL2)
        (civ(0x26, 0x01), ans(0x26, 0x01, 0x01, 0x00, 0x02)),
        (civ(0x21, 0x00), ans(0x21, 0x00, 0x00, 0x00, 0x00)),                   # RIT / dTX shift 0
        (civ(0x21, 0x01), ans(0x21, 0x01, 0x00)), (civ(0x21, 0x02), ans(0x21, 0x02, 0x00)),
        (civ(0x25, 0x02), FA), (civ(0x21, 0x03), FA),
        (b"\xfe" + civ(0x19, 0x00), ans(0x19, 0x00, 0xA4)),
    ]
    for f, want in gold:
        got = q(s, a1, f); res[f.hex()] = got.hex()
        ok(got == want, "%s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    got = q(s, a1, bytes([0xFE, 0xFE, 0xA5, 0xE0, 0x03, 0xFD]), 0.3); ok(got == b"", "to A5 answered %s" % got.hex(), bad)
    sm = q(s, a1, civ(0x15, 0x02))
    v = int(sm[6:8].hex()) if len(sm) == 9 and sm[4:6] == b"\x15\x02" else -1
    d = rxrig.app_state(s)["dbm10"]                                    # the RT-core meter (the application's copy)
    want = 0 if d <= -1270 else (d + 1270) * 120 // 540 if d <= -730 else min(241, 120 + (d + 730) * 121 // 600)
    ok(abs(v - want) <= 4 and v > 60, "S-meter %s (%d, want %d from %.1f dBm: S9 -73 dBm = 0120, S9+60 = 0241)" % (sm.hex(), v, want, d / 10), bad)
    vd = q(s, a1, civ(0x15, 0x15)); ok(len(vd) == 9 and vd[4:6] == b"\x15\x15", "Vd %s" % vd.hex(), bad)
    clean(s, bad)
    return bad


@test
def t_usb_if():
    """USB AF/IF SET item, invalid values, unsupported DSP and receiver restart."""
    s, p, a1 = session(); bad = []
    item = (0x1A, 0x05, 0x01, 0x09)
    def read(): return q(s, a1, civ(*item))
    def write(*v): return q(s, a1, civ(*item, *v))
    ok(read() == ans(*item, 0), "default USB AF", bad)
    mark = len(s.board.dspfpga.words)
    ok(write(1) == FB and read() == ans(*item, 1), "select USB IF", bad)
    ok(0x7E0F0001 in s.board.dspfpga.words[mark:], "IF DSP command missing", bad)
    mark = len(s.board.dspfpga.words)
    ok(write(2) == FA and write(1, 0) == FA and read() == ans(*item, 1), "invalid values", bad)
    ok(not any(w >> 16 == 0x7E0F for w in s.board.dspfpga.words[mark:]), "invalid value reached DSP", bad)
    ok(p.call(F.RX_STOP, t=0.3)[0] == F.OK, "stop RX", bad)
    ok(write(0) == FA and read() == ans(*item, 1), "write while RX stopped", bad)
    mark = len(s.board.dspfpga.words)
    ok(p.call(F.RX_START, t=0.5, limit=120)[0] == F.OK, "restart RX", bad)
    ok(0x7E0F0001 in s.board.dspfpga.words[mark:] and read() == ans(*item, 1), "IF not restored", bad)
    ok(write(0) == FB and read() == ans(*item, 0), "return to AF", bad)
    s.m.uc.mem_write(s.syms["img_dsp_crc_seen"], struct.pack("<I", 0xC56BCD3C))
    mark = len(s.board.dspfpga.words)
    ok(write(1) == FA and read() == ans(*item, 0), "unsupported DSP accepted IF", bad)
    ok(0x7E0F0001 not in s.board.dspfpga.words[mark:], "unsupported DSP received IF command", bad)
    clean(s, bad)
    return bad


@test
def t_mod_input():
    """CI-V DATA OFF / DATA modulation sources and menu state stay synchronized."""
    s, p, a1 = session(); bad = []
    voice = (0x1A, 0x05, 0x01, 0x18)
    data = (0x1A, 0x05, 0x01, 0x19)
    ok(q(s, a1, civ(*voice)) == ans(*voice, 0), "default voice source", bad)
    ok(q(s, a1, civ(*data)) == ans(*data, 1), "default data source", bad)
    ok(q(s, a1, civ(*voice, 1)) == FB and q(s, a1, civ(*data, 0)) == FB, "set sources", bad)
    s.run_for(0.3)
    ok(q(s, a1, civ(*voice)) == ans(*voice, 1) and q(s, a1, civ(*data)) == ans(*data, 0), "read sources", bad)
    ok("rad_mod_voice" in s.syms and "rad_mod_data" in s.syms
       and s.u32("rad_mod_voice") == 1 and s.u32("rad_mod_data") == 0, "menu state after CI-V", bad)
    for item in (voice, data):
        for value in (2, 3, 4):
            ok(q(s, a1, civ(*item, value)) == FA, "unsupported source %s %d" % (item, value), bad)
        ok(q(s, a1, civ(*item, 0, 0)) == FA, "invalid source length", bad)
    ok(q(s, a1, civ(*voice)) == ans(*voice, 1) and q(s, a1, civ(*data)) == ans(*data, 0), "refusals changed sources", bad)
    clean(s, bad)
    return bad


@test
def t_mod_menu():
    """Menu changes reach CI-V, and CI-V changes appear in the menu."""
    import uirig as U
    s, p, a1 = session(); bad = []
    voice = (0x1A, 0x05, 0x01, 0x18)
    data = (0x1A, 0x05, 0x01, 0x19)
    def pick(index, choice):
        U.open_menu_item(s, 2, index)
        rows = U.rows(s)
        ok(U.screen(s) == "CHOICE" and any("MIC" in row for row in rows)
           and any("USB" in row for row in rows), "source choices %r" % rows, bad)
        U.tap(s, *U.list_row(choice)); U.tap(s, *U.CHOICE_OK)
        U.tap(s, *U.KEYS6[0]); U.tap(s, *U.KEYS6[0]); s.run_for(0.5)
    pick(43, 1)
    pick(44, 0)
    ok(q(s, a1, civ(*voice)) == ans(*voice, 1) and q(s, a1, civ(*data)) == ans(*data, 0),
       "menu changes not reflected by CI-V", bad)
    ok(q(s, a1, civ(*voice, 0)) == FB, "CI-V voice MIC", bad)
    s.run_for(0.5)
    U.open_menu_item(s, 2, 43)
    ok(s.u32("rad_mod_voice") == 0, "CI-V change not reflected in menu state", bad)
    clean(s, bad)
    return bad


@test
def t_mode_data_burst():
    """A mode and DATA command in one serial burst must use the new mode."""
    s, p, a1 = session(); bad = []
    def burst(first, second, want_replies, mode, label):
        a1.write(first + second)
        t_end = s.m.t() + 0.3
        s.h.pump(lambda: (a1.poll_in() or True) and s.m.t() >= t_end, insns=4_000_000_000, chunk=2000)
        while a1.poll_in(): pass
        replies = bytes(a1.rxbuf); a1.rxbuf.clear()
        st = rxrig.app_state(s)
        ok(replies == want_replies, "%s replies %s" % (label, replies.hex()), bad)
        ok(st["mode"] == mode, "%s state %s" % (label, st), bad)

    ok(q(s, a1, civ(0x06, 0x05, 0x01)) == FB, "initial FM", bad)
    s.run_for(0.3)
    ok(rxrig.app_state(s)["mode"] == 5, "initial mode is FM", bad)
    burst(civ(0x06, 0x01, 0x01), civ(0x1A, 0x06, 0x00, 0x01), FB + FB, 1, "FM to USB")
    burst(civ(0x06, 0x02, 0x01), civ(0x1A, 0x06, 0x01, 0x01), FB + FB, 12, "USB to AM-D")
    burst(civ(0x06, 0x99, 0x01), civ(0x1A, 0x06, 0x00, 0x01), FA + FB, 2, "rejected mode")
    burst(civ(0x26, 0x01, 0x03, 0x00, 0x01), civ(0x1A, 0x06, 0x01, 0x01), FB + FB, 12, "unselected VFO")
    ok(q(s, a1, civ(0x26, 0x01)) == ans(0x26, 0x01, 0x03, 0x00, 0x01), "unselected VFO mode", bad)
    ok(p.call(F.SET_MODE, F.mode(5, 2))[0] == F.OK, "local FM", bad)
    s.run_for(0.3)
    ok(q(s, a1, civ(0x1A, 0x06, 0x01, 0x01)) == FB, "DATA after local change", bad)
    s.run_for(0.3)
    ok(rxrig.app_state(s)["mode"] == 13, "local FM followed by FM-D", bad)
    clean(s, bad)
    return bad


@test
def t_sets():
    """sets: 05 7.1 MHz (RT-core tuned there), 06 03 01 = CW FIL1, 06 01 = USB, 1A 06 01 01 = USB-D (EV_STATE mode 11), 26 00 read
    01 01 01, 25 00 set 7.075 MHz, 14 0A 0128 kept (read back), 0F 00 / 07 00 FB, 0F 01 / 06 99 / 05 bad BCD -> FA; another session
    holding the lease (framed API on the console fallback) -> a set is FA, a read still works"""
    s, p, a1 = session(); bad = []
    ok(q(s, a1, civ(0x05, 0x00, 0x00, 0x10, 0x07, 0x00)) == FB, "05 7.1 MHz", bad)
    s.run_for(0.3); ok(rxrig.app_state(s)["hz"] == 7100000, "RT-core hz %d" % rxrig.app_state(s)["hz"], bad)
    ok(q(s, a1, civ(0x03)) == ans(0x03, 0x00, 0x00, 0x10, 0x07, 0x00), "03 after 05", bad)
    ok(q(s, a1, civ(0x06, 0x03, 0x01)) == FB, "06 CW FIL1", bad)
    s.run_for(0.3); st = rxrig.app_state(s); ok(st["mode"] == 3 and st["filter"] == 1, "mode CW FIL1: %s" % st, bad)
    ok(q(s, a1, civ(0x04)) == ans(0x04, 0x03, 0x01), "04 after 06", bad)
    ok(q(s, a1, civ(0x06, 0x01)) == FB, "06 USB", bad)
    ok(q(s, a1, civ(0x1A, 0x06, 0x01, 0x01)) == FB, "1A 06 01 01", bad)
    s.run_for(0.3); st = rxrig.app_state(s)
    ok(st["mode"] == 11 and (st["flags"] >> 8) & 3 == 1 and not st["flags"] & 0xC0 and s.u32("rad_mode") == 10, "USB-D (data profile AGC FAST, NB / NR off; the application's USB-D): %s rad_mode %d" % (st, s.u32("rad_mode")), bad)
    ok(q(s, a1, civ(0x26, 0x00)) == ans(0x26, 0x00, 0x01, 0x01, 0x01), "26 00 USB-D FIL1", bad)
    ok(q(s, a1, civ(0x1A, 0x06)) == ans(0x1A, 0x06, 0x01, 0x01), "1A 06 read", bad)
    ok(q(s, a1, civ(0x04)) == ans(0x04, 0x01, 0x01), "04 in USB-D (USB FIL1, the data flag on 1A 06)", bad)
    ok(q(s, a1, civ(0x26, 0x00, 0x01, 0x00, 0x02)) == FB, "26 00 set USB FIL2", bad)
    s.run_for(0.3); st = rxrig.app_state(s); ok(st["mode"] == 1 and st["filter"] == 2 and (st["flags"] >> 8) & 3 == 2 and s.u32("rad_mode") == 1, "26 00 set (USB: the operator's AGC MID back): %s rad_mode %d" % (st, s.u32("rad_mode")), bad)
    ok(q(s, a1, civ(0x1A, 0x06)) == ans(0x1A, 0x06, 0x00, 0x00), "1A 06 read after USB", bad)
    ok(q(s, a1, civ(0x25, 0x00, 0x00, 0x50, 0x07, 0x07, 0x00)) == FB, "25 00 set", bad)
    s.run_for(0.3); ok(rxrig.app_state(s)["hz"] == 7075000, "25 00: hz %d" % rxrig.app_state(s)["hz"], bad)
    ok(q(s, a1, civ(0x14, 0x0A, 0x01, 0x28)) == FB and q(s, a1, civ(0x14, 0x0A)) == ans(0x14, 0x0A, 0x01, 0x28), "14 0A", bad)
    for f in (civ(0x0F, 0x00), civ(0x07, 0x00)): ok(q(s, a1, f) == FB, "%s FB" % f.hex(), bad)
    for f in (civ(0x0F, 0x05), civ(0x06, 0x99), civ(0x05, 0x00, 0xAA, 0x10, 0x07, 0x00), civ(0x07, 0x99), civ(0x21, 0x01, 0x02)): ok(q(s, a1, f) == FA, "%s FA" % f.hex(), bad)
    # another session takes the lease: the console fallback with the framed API
    import test_fw_console as TC, test_fw_ext as TE
    s.h.open(); s._until("fw> ", 400_000_000, 2000); TC.cmd(s, "civ on")
    class A0:
        def __init__(self, h): self.h, self.rxbuf = h, h.rxbuf
        def write(self, b): self.h.write(b)
        def poll_in(self): return self.h.poll_in()
    c0 = C.Client(TE.EmuT(s, A0(s.h))); c0.call(C.HELLO, C.hello())
    q(s, a1, civ(0x03))
    r = c0.call(C.LEASE, C.lease(1, 3000)); ok(r[0] == 6, "fallback LEASE while CI-V holds it: %s (want EBUSY)" % (r[:2],), bad)
    # CI-V gives the lease back only by silence / DTR: close ACM1, then the fallback takes it, CI-V (reopened) gets FA on a set
    a1.close(); s.run_for(0.2); a1.open()
    r = c0.call(C.LEASE, C.lease(1, 5000)); ok(r[0] == 0, "fallback LEASE after the CI-V session ended: %s" % (r[:2],), bad)
    ok(q(s, a1, civ(0x05, 0x00, 0x00, 0x20, 0x07, 0x00)) == FA, "CI-V set while another session holds the lease", bad)
    ok(q(s, a1, civ(0x03)) == ans(0x03, 0x00, 0x50, 0x07, 0x07, 0x00), "CI-V read while another holds the lease", bad)
    clean(s, bad)
    return bad


# hamlib 4.5.4 rig 3085 (IC-705), RECORDED with the real rigctl against this engine (t_rigctl, out/fw_test/civ_rigctl_trace.txt):
# open (03, 25 00/01, 07 00/01, 0F, 26 00, 1A 03, 18), then f / F 7100000 / f / m / M PKTUSB 0 / m / l STRENGTH / t. 25 01, 07 01, 1A 03
# and the bare 18 (power) get FA: hamlib carries on. The S-meter reply (15 02) is checked by its form only (the level is the rig's).
HAMLIB = [
    (bytes.fromhex("fefea4e003fd"), bytes.fromhex("fefee0a4030040070700fd")),
    (bytes.fromhex("fefea4e02500fd"), bytes.fromhex("fefee0a425000040070700fd")),
    (bytes.fromhex("fefea4e02501fd"), bytes.fromhex("fefee0a425010040070700fd")),     # (20261218: VFO B answered; was FA)
    (bytes.fromhex("fefea4e00700fd"), bytes.fromhex("fefee0a4fbfd")),
    (bytes.fromhex("fefea4e003fd"), bytes.fromhex("fefee0a4030040070700fd")),
    (bytes.fromhex("fefea4e00700fd"), bytes.fromhex("fefee0a4fbfd")),
    (bytes.fromhex("fefea4e003fd"), bytes.fromhex("fefee0a4030040070700fd")),
    (bytes.fromhex("fefea4e00701fd"), bytes.fromhex("fefee0a4fbfd")),                 # (20261218: VFO B selected; was FA)
    (bytes.fromhex("fefea4e00ffd"), bytes.fromhex("fefee0a40f00fd")),
    (bytes.fromhex("fefea4e02600fd"), bytes.fromhex("fefee0a42600010002fd")),
    (bytes.fromhex("fefea4e01a03fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e018fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e003fd"), bytes.fromhex("fefee0a4030040070700fd")),
    (bytes.fromhex("fefea4e018fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e025000000100700fd"), bytes.fromhex("fefee0a4fbfd")),
    (bytes.fromhex("fefea4e018fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e018fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e018fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e02600010101fd"), bytes.fromhex("fefee0a4fbfd")),
    (bytes.fromhex("fefea4e018fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e018fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e01502fd"), bytes.fromhex("fefee0a415020048fd")),
    (bytes.fromhex("fefea4e018fd"), bytes.fromhex("fefee0a4fafd")),
    (bytes.fromhex("fefea4e01c00fd"), bytes.fromhex("fefee0a41c0000fd")),
]


@test
def t_micgain():
    """20261219v15: 14 0B = MIC gain 0000..0255 of the CURRENT slot (mode + source, rtcore/tx.c): read 0064 (25 %, the default = word 58
    byte 0 0x40); 14 0B 0128 -> FB, 50 % in micssb (receiver USB, no headset), read back 0128; 06 05 (FM) -> the FM slot is read (0064,
    untouched); 14 0B 0204 -> micfm 80 %, micssb stays 50; 14 0B 0256 / bad BCD / 3 bytes -> FA"""
    s, p, a1 = session(); bad = []
    def get(k):
        st, d, a = p.call(F.SETTINGS_GET, F.setting(k))
        return a[0][2].split(b"\0")[0].decode() if st == F.OK and a else None
    ok(q(s, a1, civ(0x14, 0x0B)) == ans(0x14, 0x0B, 0x00, 0x64), "14 0B read default", bad)
    ok(q(s, a1, civ(0x14, 0x0B, 0x01, 0x28)) == FB, "14 0B 0128", bad)
    ok(get("micssb") == "micssb=50" and get("txmicgain") == "txmicgain=50", "after 14 0B 0128: %s %s" % (get("micssb"), get("txmicgain")), bad)
    ok(q(s, a1, civ(0x14, 0x0B)) == ans(0x14, 0x0B, 0x01, 0x28), "14 0B read back 0128", bad)
    ok(q(s, a1, civ(0x06, 0x05, 0x01)) == FB, "06 FM", bad)
    s.run_for(0.3)
    ok(q(s, a1, civ(0x14, 0x0B)) == ans(0x14, 0x0B, 0x00, 0x64), "14 0B in FM (the FM slot)", bad)
    ok(q(s, a1, civ(0x14, 0x0B, 0x02, 0x04)) == FB, "14 0B 0204 in FM", bad)
    ok(get("micfm") == "micfm=80" and get("micssb") == "micssb=50", "FM slot: %s %s" % (get("micfm"), get("micssb")), bad)
    ok(q(s, a1, civ(0x14, 0x0B)) == ans(0x14, 0x0B, 0x02, 0x04), "14 0B read back 0204", bad)
    for f in (civ(0x14, 0x0B, 0x02, 0x56), civ(0x14, 0x0B, 0x01, 0xAA), civ(0x14, 0x0B, 0x01)): ok(q(s, a1, f) == FA, "%s FA" % f.hex(), bad)
    ok(get("micfm") == "micfm=80", "after the refused frames: %s" % get("micfm"), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_rxctl():
    """20261220v69 (receiver calibration automation): 16 02 preamp 00 / 01 / 02, 11 ATT 00 / 20, 16 12 AGC 01 / 02 / 03 + 00 (off),
    16 22 NB, 16 40 NR, 14 01 / 02 / 03 AF / RF / SQL: each set FB, the read back, the RT-core's EV_STATE flags + the application's copy
    (rad_agc / rad_nb / rad_nr), the console `status` line "AGC n, PRE n ATT n"; bad values -> FA; 15 02 stays on the 0000..0241 scale;
    another session holding the lease -> the sets FA, the reads still answer"""
    s, p, a1 = session(); bad = []
    import test_fw_console as TC, test_fw_ext as TE
    def flags(): s.run_for(0.3); return rxrig.app_state(s)["flags"]
    gold_reads = [(civ(0x16, 0x02), ans(0x16, 0x02, 0x00)), (civ(0x11), ans(0x11, 0x00)), (civ(0x16, 0x12), ans(0x16, 0x12, 0x02)),
                  (civ(0x16, 0x22), ans(0x16, 0x22, 0x00)), (civ(0x16, 0x40), ans(0x16, 0x40, 0x00)), (civ(0x14, 0x02), ans(0x14, 0x02, 0x02, 0x55)),
                  (civ(0x14, 0x03), ans(0x14, 0x03, 0x00, 0x00))]
    for f, want in gold_reads:
        got = q(s, a1, f); ok(got == want, "start %s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    for v, bit in ((1, 0x02), (2, 0x04), (0, 0)):
        ok(q(s, a1, civ(0x16, 0x02, v)) == FB, "16 02 %02x" % v, bad)
        fl = flags(); ok(fl & 0x06 == bit, "PRE %d: EV_STATE flags %04x" % (v, fl), bad)
        ok(s.m.call("rfp_preamp") == v, "PRE %d: the application's P.AMP %d (v71: P.AMP2 = 2, shown as P.AMP2)" % (v, s.m.call("rfp_preamp")), bad)
        ok(q(s, a1, civ(0x16, 0x02)) == ans(0x16, 0x02, v), "16 02 read back %d" % v, bad)
    ok(q(s, a1, civ(0x16, 0x02, 0x01)) == FB, "16 02 01 again", bad)
    ok(q(s, a1, civ(0x11, 0x20)) == FB, "11 20", bad)
    fl = flags(); ok(fl & 0x08 and fl & 0x06 == 0x02, "ATT on: flags %04x" % fl, bad)
    ok(q(s, a1, civ(0x11)) == ans(0x11, 0x20), "11 read back 20", bad)
    for v in (1, 3, 0, 2):
        ok(q(s, a1, civ(0x16, 0x12, v)) == FB, "16 12 %02x" % v, bad)
        fl = flags(); ok((fl >> 8) & 3 == v and s.u32("rad_agc") == v, "AGC %d: flags %04x rad_agc %d" % (v, fl, s.u32("rad_agc")), bad)
        ok(q(s, a1, civ(0x16, 0x12)) == ans(0x16, 0x12, v), "16 12 read back %d" % v, bad)
    ok(q(s, a1, civ(0x16, 0x12, 0x03)) == FB, "16 12 03 (SLOW for the status line)", bad)
    ok(q(s, a1, civ(0x16, 0x22, 0x01)) == FB and q(s, a1, civ(0x16, 0x40, 0x01)) == FB, "16 22 01 / 16 40 01", bad)
    fl = flags(); ok(fl & 0xC0 == 0xC0 and s.u32("rad_nb") == 1 and s.u32("rad_nr") == 1, "NB + NR on: flags %04x", bad)
    ok(q(s, a1, civ(0x16, 0x22)) == ans(0x16, 0x22, 0x01) and q(s, a1, civ(0x16, 0x40)) == ans(0x16, 0x40, 0x01), "NB / NR read back", bad)
    ok(q(s, a1, civ(0x16, 0x22, 0x00)) == FB and q(s, a1, civ(0x16, 0x40, 0x00)) == FB, "NB / NR off", bad)
    fl = flags(); ok(not fl & 0xC0, "NB + NR off: flags %04x" % fl, bad)
    for sub, val, var, want in ((0x01, (0x00, 0x77), "rad_af", 77), (0x02, (0x01, 0x28), "rad_rf", 128), (0x03, (0x00, 0x10), "rad_sql", 10)):
        ok(q(s, a1, civ(0x14, sub, *val)) == FB, "14 %02x set" % sub, bad)
        ok(q(s, a1, civ(0x14, sub)) == ans(0x14, sub, *val), "14 %02x read back" % sub, bad)
        s.run_for(0.3); ok(s.u32(var) == want, "14 %02x: the application follows (v71, EV_STATE levels): %s %d want %d" % (sub, var, s.u32(var), want), bad)
    ok(q(s, a1, civ(0x14, 0x03, 0x00, 0x00)) == FB, "14 03 0000 (squelch open again)", bad)
    s.run_for(0.3); ok(s.u32("rad_sql") == 0, "14 03 0000: rad_sql %d" % s.u32("rad_sql"), bad)
    for f in (civ(0x16, 0x02, 0x03), civ(0x11, 0x10), civ(0x16, 0x12, 0x04), civ(0x16, 0x22, 0x02), civ(0x16, 0x40, 0x05), civ(0x16, 0x99),
              civ(0x14, 0x01, 0x02, 0x56), civ(0x14, 0x02, 0x01, 0xAA), civ(0x14, 0x03, 0x01), civ(0x16, 0x02, 0x01, 0x00)):
        ok(q(s, a1, f) == FA, "%s FA" % f.hex(), bad)
    sm = q(s, a1, civ(0x15, 0x02)); v = int(sm[6:8].hex()) if len(sm) == 9 and sm[4:6] == b"\x15\x02" else -1
    ok(0 <= v <= 241, "15 02 with PRE1 ATT: %s" % sm.hex(), bad)
    s.h.open(); s._until("fw> ", 400_000_000, 2000)
    st = TC.cmd(s, "status")
    ok("AGC 3, PRE 1 ATT 1" in st, "status line: %r" % st[-600:], bad)
    # another session takes the lease (the console fallback, framed API) once the CI-V session ended: sets FA, reads answer
    TC.cmd(s, "civ on")
    class A0:
        def __init__(self, h): self.h, self.rxbuf = h, h.rxbuf
        def write(self, b): self.h.write(b)
        def poll_in(self): return self.h.poll_in()
    c0 = C.Client(TE.EmuT(s, A0(s.h))); c0.call(C.HELLO, C.hello())
    a1.close(); s.run_for(0.2); a1.open()
    r = c0.call(C.LEASE, C.lease(1, 5000)); ok(r[0] == 0, "fallback LEASE: %s" % (r[:2],), bad)
    for f in (civ(0x16, 0x02, 0x00), civ(0x11, 0x00), civ(0x16, 0x12, 0x01), civ(0x16, 0x22, 0x01), civ(0x14, 0x02, 0x00, 0x50)):
        ok(q(s, a1, f) == FA, "%s while another holds the lease: FA" % f.hex(), bad)
    ok(q(s, a1, civ(0x16, 0x02)) == ans(0x16, 0x02, 0x01) and q(s, a1, civ(0x11)) == ans(0x11, 0x20) and q(s, a1, civ(0x16, 0x12)) == ans(0x16, 0x12, 0x03),
       "reads while another holds the lease", bad)
    ok(q(s, a1, civ(0x14, 0x02)) == ans(0x14, 0x02, 0x01, 0x28), "14 02 read while another holds the lease", bad)
    clean(s, bad)
    return bad


@test
def t_no_dtr():
    """v27 (a tester's WSJT-X got no CI-V answer): the CI-V port answers with DTR held LOW (WSJT-X "Force Control Lines",
    DTR / RTS used for PTT) - stock ICOM does; a read frequency (03) and a set (05) answer; the port closed (DTR high -> low after
    a session) still ends the session at once"""
    s, p, a1 = session(); bad = []
    a1.lines(0, 0); s.run_for(0.3)                                       # DTR low from the start of the program's use
    r = q(s, a1, civ(0x03), 1.0)
    ok(len(r) >= 11 and r[4] == 0x03, "read frequency with DTR low: %s" % r.hex(), bad)
    r = q(s, a1, civ(0x05, 0x00, 0x00, 0x07, 0x14, 0x00), 1.0)          # 14.070000 MHz
    ok(r == FB, "set frequency with DTR low: %s" % r.hex(), bad)
    clean(s, bad)
    return bad


@test
def t_hamlib_sequence():
    """the recorded hamlib 4.5.4 IC-705 sequence (rig 3085: open, f, F, m, M PKTUSB, l STRENGTH, t): every reply = its golden,
    in order, nothing else on the wire; then 10 poll cycles 03 / 26 00 / 1C 00 / 15 02 all answered"""
    s, p, a1 = session(); bad = []
    for f, want in HAMLIB:
        got = q(s, a1, f)
        if f[4:6] == b"\x15\x02": got, want = got[:6] + bytes(len(got) - 6), want[:6] + bytes(len(want) - 6)     # (the level: by form)
        ok(got == want, "%s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    n = 0
    for _ in range(10):
        for f in (civ(0x03), civ(0x26, 0x00), civ(0x1C, 0x00), civ(0x15, 0x02)):
            g = q(s, a1, f); n += len(g) >= 6 and g[-1] == 0xFD and g[4] != 0xFA
    ok(n == 40, "poll cycles answered %d/40" % n, bad)
    clean(s, bad)
    return bad


@test
def t_split_tx_note():
    """v31 (a tester: SPLIT left on by WSJT-X, FM on 145.5 sent nothing - the TX went to VFO B, USB-D without audio): every key-up
    in SPLIT shows where it transmits: "SPLIT: TX <VFO B frequency> <mode>"; without SPLIT no such message"""
    import test_fw_tx as T, uirig as U
    s, p, a1 = session(tx=True); bad = []
    p.call(F.SET_FREQ, F.freq(145500000)); p.call(F.SET_MODE, F.mode(5, 1)); s.run_for(0.5)            # VFO A 145.5 FM
    T.enable(p); s.run_for(0.3)
    ok(q(s, a1, civ(0x0F, 0x01)) == FB, "0F 01 split on", bad)
    ok(q(s, a1, civ(0x25, 0x01, 0x00, 0x40, 0x07, 0x14, 0x00)) == FB, "25 01: VFO B 14.074000", bad)
    s.run_for(0.5)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 2.0); s.run_for(0.4)
    m = U.msg(s)
    ok(r == FB and "SPLIT: TX 14.074" in m, "keyed in split: %s, message %r (want 'SPLIT: TX 14.074...')" % (r.hex(), m), bad)
    q(s, a1, civ(0x1C, 0x00, 0x00), 1.0); s.run_for(0.5)
    ok(q(s, a1, civ(0x0F, 0x00)) == FB, "split off", bad)
    n0 = sum("SPLIT: TX" in l for l in U.app_log(s))                    # (rad_msg keeps its text after the 5 s it is shown: count log lines)
    q(s, a1, civ(0x1C, 0x00, 0x01), 2.0); s.run_for(0.4)
    n1 = sum("SPLIT: TX" in l for l in U.app_log(s))
    ok(n1 == n0, "keyed without split: %d new 'SPLIT: TX' lines (want 0)" % (n1 - n0), bad)
    q(s, a1, civ(0x1C, 0x00, 0x00), 1.0)
    clean(s, bad)
    return bad


@test
def t_ptt():
    """PTT on the transmit rig (TX enabled on the aux port, 14.1 MHz USB): 1C 00 01 -> FB and SCTXS high; it stays on for 2 s while the
    controller polls 03 every 0.5 s (the heartbeat goes every 150 ms); 1C 00 read 01; 15 11 PO > 0; 1C 00 00 -> FB, SCTXS low, the
    transmitter OFF (TX_ABORT) 200 ms later; keyed again and the controller goes SILENT: the heartbeat stops 15 s after the last byte
    and TX is off within ~0.6 s of that; keyed again, DTR drops: off at once; TX disabled: 1C 00 01 -> FA and never keyed"""
    import test_fw_tx as T
    s, p, a1 = session(tx=True); bad = []
    p.call(F.SET_FREQ, F.freq(T.HZ)); p.call(F.SET_MODE, F.mode(1, 2)); s.run_for(0.5)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 1.5); ok(r == FA and not T.sctxs(s), "TX disabled: %s sctxs %s" % (r.hex(), T.sctxs(s)), bad)
    T.enable(p); s.run_for(0.3)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0); ok(r == FB and T.sctxs(s), "1C 00 01: %s sctxs %s (%s)" % (r.hex(), T.sctxs(s), s.ram_log()[-500:]), bad)
    on = True
    for _ in range(4):
        q(s, a1, civ(0x03), 0.5); on = on and T.sctxs(s)
    ok(on, "dropped while the controller polls", bad)
    ok(q(s, a1, civ(0x1C, 0x00)) == ans(0x1C, 0x00, 0x01), "1C 00 read while keyed", bad)
    r = q(s, a1, civ(0x1C, 0x00, 0x00), 0.5); s.run_for(0.5)
    ok(r == FB and not T.sctxs(s) and s.m.mem(s.syms["tx_dbg_state"], 1)[0] == 0, "1C 00 00: %s sctxs %s state %d" % (r.hex(), T.sctxs(s), s.m.mem(s.syms["tx_dbg_state"], 1)[0]), bad)
    # silence
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0); ok(r == FB and T.sctxs(s), "keyed again: %s" % r.hex(), bad)
    t0 = s.m.t()
    s.m.run(until=lambda: not T.sctxs(s) or s.m.t() - t0 > 17.0, chunk=20000, max_seconds=3000)
    dt = s.m.t() - t0
    ok(not T.sctxs(s) and 14.0 <= dt <= 15.8, "silent controller: off after %.2f s (want 15 s + < 0.6 s)" % dt, bad)
    s.run_for(0.5)
    # DTR drop
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0); ok(r == FB and T.sctxs(s), "keyed (3rd): %s" % r.hex(), bad)
    t0 = s.m.t(); a1.close()
    s.m.run(until=lambda: not T.sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    ok(not T.sctxs(s) and s.m.t() - t0 < 0.4, "DTR drop: off after %.2f s" % (s.m.t() - t0), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad



@test
def t_rigctl():
    """OPTIONAL (needs rigctl: image open705-m4core-hamlib:1 = svc705-tools + libhamlib-utils; skipped without it): real hamlib
    `rigctl -m 3085` (IC-705) on a pty bridged to ACM1: f, F 7100000, f, m, M PKTUSB 0, m, l STRENGTH, t; every command answered
    with RPRT 0 / a value, the RT-core tuned to 7.1 MHz USB-D; the CI-V trace saved to out/fw_test/civ_rigctl_trace.txt"""
    import shutil, subprocess, pty, select
    if not shutil.which("rigctl"): print("rigctl not found: skipped"); return []
    s, p, a1 = session(); bad = []
    mfd, sfd = pty.openpty(); path = os.ttyname(sfd)
    import tty; tty.setraw(mfd)
    cmds = "f\nF 7100000\nf\nm\nM PKTUSB 0\nm\nl STRENGTH\nt\n"
    proc = subprocess.Popen(["rigctl", "-m", "3085", "-r", path, "-s", "115200", "-"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    proc.stdin.write(cmds.encode()); proc.stdin.close()
    trace = []; t0 = time.time(); idle = 0
    while time.time() - t0 < 240:
        if select.select([mfd], [], [], 0)[0]:
            d = os.read(mfd, 4096)
            if d: trace.append(("pc->", d.hex())); a1.write(d); idle = 0
        s.h.pump(insns=60000, chunk=2000)
        while a1.poll_in(): pass
        if a1.rxbuf:
            d = bytes(a1.rxbuf); a1.rxbuf.clear(); trace.append(("<-dev", d.hex())); os.write(mfd, d); idle = 0
        else: idle += 1
        if proc.poll() is not None and idle > 50: break
    out = proc.stdout.read().decode(errors="replace")
    os.makedirs(os.path.join(ROOT, "out", "fw_test"), exist_ok=True)
    with open(os.path.join(ROOT, "out", "fw_test", "civ_rigctl_trace.txt"), "w") as f:
        f.write(out + "\n----\n" + "\n".join("%s %s" % t for t in trace) + "\n")
    lines = [l for l in out.splitlines() if l.strip()]
    ok(proc.returncode == 0, "rigctl exit %s: %s" % (proc.returncode, lines[-6:]), bad)
    ok("7074000" in out and "7100000" in out and "PKTUSB" in out, "rigctl output %s" % lines[:20], bad)
    ok("RPRT -" not in out, "an error: %s" % [l for l in lines if "RPRT -" in l], bad)
    s.run_for(0.3); st = rxrig.app_state(s)
    ok(st["hz"] == 7100000 and st["mode"] == 11, "RT-core state %s" % st, bad)
    clean(s, bad)
    return bad



@test
def t_ptt_send():
    """20261218v29: CI-V keying and the [ALC/SEND] jack - 1C 00 01 closes SEND (TRAS P5_0 high) BEFORE SCTXS and the drive, 1C 00 00 opens it
    after SCTXS low and the drive at 0; the model echoes our TRAS on SENI (TXIO low) as the radio does: after the key-down nothing keys
    again from SENI; with txdelayhf=20 the drive starts >= 20 ms after TRAS"""
    import test_fw_tx as T
    s, p, a1 = session(tx=True); bad = []; b = s.board
    p.call(F.SET_FREQ, F.freq(T.HZ)); p.call(F.SET_MODE, F.mode(1, 2)); T.enable(p); s.run_for(0.5)
    for dly in (0, 20):
        ok(T.sput(p, "txdelayhf=%d" % dly) == F.OK, "txdelayhf=%d" % dly, bad)
        n = len(b.rfbus.ev)
        r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0)
        t0 = s.m.t(); s.m.run(until=lambda: T.sctxs(s) or s.m.t() - t0 > 1.0, chunk=20000, max_seconds=600)
        s.run_for(0.2)
        tT = T.bus_ev(s, n, "TRAS"); tS = T.bus_ev(s, n, "SCTXS"); tD = T.drive_on(s, n)
        ok(r == FB and T.sctxs(s) and T.tras_hi(s) and tT and tT[0][1] == 1 and tS and tD and tT[0][0] < tS[0][0] and tD - tT[0][0] >= dly / 1000.0,
           "delay %d: 1C 00 01 %s: TRAS %s SCTXS %s drive %s" % (dly, r.hex(), tT[:1], tS[:1], tD), bad)
        n2 = len(b.rfbus.ev)
        r = q(s, a1, civ(0x1C, 0x00, 0x00), 0.5); s.run_for(1.5)
        tTo = [t for t, v in T.bus_ev(s, n2, "TRAS") if v == 0]; tSo = [t for t, v in T.bus_ev(s, n2, "SCTXS") if v == 0]; tDo = T.drive_off(s, n2)
        ok(r == FB and not T.sctxs(s) and not T.tras_hi(s) and tTo and tSo and tDo is not None and tTo[0] >= max(tSo[0], tDo),
           "delay %d: 1C 00 00 %s: TRAS low %s SCTXS low %s drive off %s" % (dly, r.hex(), tTo[:1], tSo[:1], tDo), bad)
        ok([v for t, v in T.bus_ev(s, n2, "SCTXS")] == [0], "delay %d: keyed again after the CI-V key-down (SENI echo): %s" % (dly, T.bus_ev(s, n2, "SCTXS")), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_ptt_air():
    """20261218v29 (owner): 118.100 MHz AM, TX enabled: 1C 00 01 -> FA and nothing transmitted (the RT-core's gate: aviation band 108-137 MHz
    blocked, reason in the log); txair=1 -> 1C 00 01 -> FB and keyed, 1C 00 00 -> off; txair=0 again"""
    import test_fw_tx as T
    s, p, a1 = session(tx=True); bad = []
    p.call(F.SET_FREQ, F.freq(118100000)); p.call(F.SET_MODE, F.mode(2, 2)); T.enable(p); s.run_for(0.5)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0); s.run_for(0.3)
    ok(r == FA and not T.sctxs(s) and not T.bus_ev(s, 0, "SCTXS"), "118.1 MHz locked: 1C 00 01 %s, SCTXS %s" % (r.hex(), T.bus_ev(s, 0, "SCTXS")), bad)
    ok("aviation band 108-137 MHz" in s.ram_log(), "no airband reason in the log", bad)
    ok(T.sput(p, "txair=1") == F.OK, "txair=1", bad)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0)
    t0 = s.m.t(); s.m.run(until=lambda: T.sctxs(s) or s.m.t() - t0 > 1.0, chunk=20000, max_seconds=600)
    ok(r == FB and T.sctxs(s), "118.1 MHz unlocked: 1C 00 01 %s, SCTXS %s (%s)" % (r.hex(), T.sctxs(s), T.tx_lines(s)[-4:]), bad)
    r = q(s, a1, civ(0x1C, 0x00, 0x00), 0.5); s.run_for(1.0)
    ok(r == FB and not T.sctxs(s), "1C 00 00: %s" % r.hex(), bad)
    ok(T.sput(p, "txair=0") == F.OK, "txair=0", bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_rx_gap():
    """20261219 (owner bug): 05 / 25 00 with a frequency the radio does not receive (300 MHz, 200-400 MHz gap) -> FA, the radio stays
    where it was; 05 with 199.9 MHz and 400 MHz -> FB"""
    s, p, a1 = session(); bad = []
    ok(q(s, a1, civ(0x05, *bcd5(300000000))) == FA, "05 300 MHz: FA", bad)
    ok(q(s, a1, civ(0x25, 0x00, *bcd5(343800000))) == FA, "25 00 343.8 MHz: FA", bad)
    s.run_for(0.3); ok(rxrig.app_state(s)["hz"] == 7074000, "still 7.074 MHz: %s" % rxrig.app_state(s), bad)
    ok(q(s, a1, civ(0x05, *bcd5(199900000))) == FB, "05 199.9 MHz: FB", bad)
    ok(q(s, a1, civ(0x05, *bcd5(400000000))) == FB, "05 400 MHz: FB", bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_pre_lockout():
    """20261220 (owner: no P.AMP at the lowest frequencies, o705api.h O705_PRE_MIN_HZ = 100 kHz): at 90 kHz 16 02 01 and 16 02 02 -> FA,
    the read stays 00, 16 02 00 -> FB; P.AMP1 at 7.074 MHz, then 05 50 kHz -> FB and the preamp reads 00 (switched off, EV_STATE flags
    too); 05 7.074 MHz again -> still 00 (not restored by itself)"""
    s, p, a1 = session(); bad = []
    def pre_flags(): s.run_for(0.3); return rxrig.app_state(s)["flags"] & 0x06
    ok(q(s, a1, civ(0x05, *bcd5(90000))) == FB, "05 90 kHz: FB", bad)
    for v in (1, 2): ok(q(s, a1, civ(0x16, 0x02, v)) == FA, "16 02 %02x at 90 kHz: FA" % v, bad)
    ok(q(s, a1, civ(0x16, 0x02)) == ans(0x16, 0x02, 0x00) and pre_flags() == 0, "90 kHz: the preamp reads 00", bad)
    ok(q(s, a1, civ(0x16, 0x02, 0x00)) == FB, "16 02 00 at 90 kHz: FB", bad)
    ok(q(s, a1, civ(0x05, *bcd5(7074000))) == FB and q(s, a1, civ(0x16, 0x02, 0x01)) == FB, "7.074 MHz + 16 02 01: FB", bad)
    ok(q(s, a1, civ(0x16, 0x02)) == ans(0x16, 0x02, 0x01) and pre_flags() == 0x02, "7.074 MHz: P.AMP1 on", bad)
    ok(q(s, a1, civ(0x05, *bcd5(50000))) == FB, "05 50 kHz: FB", bad)
    ok(q(s, a1, civ(0x16, 0x02)) == ans(0x16, 0x02, 0x00) and pre_flags() == 0, "50 kHz: P.AMP1 not switched off (flags %02x)" % pre_flags(), bad)
    ok(q(s, a1, civ(0x05, *bcd5(7074000))) == FB, "05 7.074 MHz: FB", bad)
    ok(q(s, a1, civ(0x16, 0x02)) == ans(0x16, 0x02, 0x00) and pre_flags() == 0, "7.074 MHz again: P.AMP came back by itself", bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_ptt_nofilter():
    """20261219 (owner: "the filter cuts it"): no transmit filter path 200..390 MHz (SM p.91, api/o705api.h o705_notxf_of) = blocked for
    every source. 20261218v48: the radio does not even RECEIVE 200-400 MHz any more (docs/API.md 25), so 300 MHz cannot be tuned:
    SET_FREQ 300 MHz -> ERANGE, then 1C 00 01 -> keyed on the frequency the radio stayed on is not this test's point; the gate's class 2
    for 200-390 MHz stays (fw-tx airband: `tx class 300000000` = 2). 26.965 MHz USB (outside the amateur bands, with a filter path: class 1) -> FB, keyed, the warning logged; 1C 00 00 -> off"""
    import test_fw_tx as T
    s, p, a1 = session(tx=True); bad = []
    st, d, _ = p.call(F.SET_FREQ, F.freq(300000000)); T.enable(p); s.run_for(0.5)
    ok(st == F.ERANGE, "SET_FREQ 300 MHz: %s (want ERANGE: no receive 200-400 MHz)" % st, bad)
    p.call(F.SET_FREQ, F.freq(26965000)); p.call(F.SET_MODE, F.mode(T.API_MODE["USB"], 2)); s.run_for(0.5)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0)
    t0 = s.m.t(); s.m.run(until=lambda: T.sctxs(s) or s.m.t() - t0 > 1.0, chunk=20000, max_seconds=600)
    s.run_for(0.2)
    ok(r == FB and T.sctxs(s), "26.965 MHz: 1C 00 01 %s, SCTXS %s (%s)" % (r.hex(), T.sctxs(s), T.tx_lines(s)[-4:]), bad)
    ok("tx: WARNING 26965000 Hz: outside the IARU R1 amateur bands" in s.ram_log(), "26.965 MHz: no out-of-band warning: %s" % T.tx_lines(s)[-4:], bad)
    r = q(s, a1, civ(0x1C, 0x00, 0x00), 0.5); s.run_for(1.0)
    ok(r == FB and not T.sctxs(s), "1C 00 00: %s" % r.hex(), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_ptt_xvtr_cap():
    """20261219: the transverter power cap applies to CI-V keyed TX too (RT-core key txcapx, RAM, set by the application with the TRV
    band): profile 10G (IF 144 MHz) power limit 300 mW active -> txcapx=3; CI-V RF power 14 0A 0255 (100 %), 1C 00 01 -> FB, keyed at
    3 %; limit 0 -> txcapx=block, 1C 00 01 -> FA ("transverter profile power limit 0"), nothing transmitted; the TRV band left ->
    txcapx=0"""
    import test_fw_tx as T
    s, p, a1 = session(tx=True); bad = []
    xv = lambda pwr: s.m.uc.mem_write(s.syms["ui_xv"], struct.pack("<10s2xIIiHH", b"10G", 144000, 10368000, 0, 0, pwr))
    xv(300); T.enable(p); s.run_for(0.3)
    s.m.call("xvtr_activate", 0); s.run_for(0.8)
    ok(T.sget(p, "txcapx") == "txcapx=3", "10G 300 mW active: %s (want txcapx=3)" % T.sget(p, "txcapx"), bad)
    ok(q(s, a1, civ(0x14, 0x0A, 0x02, 0x55)) == FB, "14 0A 0255", bad)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0)
    t0 = s.m.t(); s.m.run(until=lambda: T.sctxs(s) or s.m.t() - t0 > 1.5, chunk=20000, max_seconds=600)
    s.run_for(0.2)
    on = [l for l in s.ram_log().splitlines() if "tx: ON " in l and " Hz band row" in l]
    ok(r == FB and T.sctxs(s) and on and " power 3 %" in on[-1], "CI-V key-up on the TRV band: %s SCTXS %s %s" % (r.hex(), T.sctxs(s), on[-1:]), bad)
    r = q(s, a1, civ(0x1C, 0x00, 0x00), 0.5); s.run_for(1.0)
    ok(r == FB and not T.sctxs(s), "1C 00 00: %s" % r.hex(), bad)
    xv(0); s.m.call("xvtr_sync"); s.run_for(0.5)
    ok(T.sget(p, "txcapx") == "txcapx=block", "limit 0: %s (want txcapx=block)" % T.sget(p, "txcapx"), bad)
    n = len(s.board.rfbus.ev)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0); s.run_for(0.5)
    ok(r == FA and not T.sctxs(s) and not T.bus_ev(s, n, "SCTXS"), "limit 0: 1C 00 01 %s, SCTXS %s" % (r.hex(), T.bus_ev(s, n, "SCTXS")), bad)
    ok("TX blocked: transverter profile power limit 0" in s.ram_log(), "no reason in the log: %s" % T.tx_lines(s)[-3:], bad)
    s.m.call("xvtr_activate", -1); s.run_for(0.5)
    ok(T.sget(p, "txcapx") == "txcapx=0", "TRV left: %s (want txcapx=0)" % T.sget(p, "txcapx"), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_ptt_data():
    """data mode keying (TX enabled on the aux port, 14.1 MHz): 1A 06 01 01 (USB-D FIL1) then 1C 00 01 -> FB and keyed, the key word 00 with
    bit 1 CLEAR (USB MOD) and bit 2 SET (MIC muted), word 58 = 58320000 (USB MOD 50); DTR drop -> un-keyed at once, word 58 back to 0"""
    import test_fw_tx as T
    s, p, a1 = session(tx=True); bad = []
    p.call(F.SET_FREQ, F.freq(T.HZ)); p.call(F.SET_MODE, F.mode(1, 2)); T.enable(p); s.run_for(0.5)
    ok(q(s, a1, civ(0x1A, 0x06, 0x01, 0x01)) == FB, "1A 06 01 01", bad)
    s.run_for(0.3); ok(rxrig.app_state(s)["mode"] == 11, "USB-D: %s" % rxrig.app_state(s), bad)
    m = len(s.wlog)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0); ok(r == FB and T.sctxs(s), "1C 00 01 in USB-D: %s sctxs %s (%s)" % (r.hex(), T.sctxs(s), s.ram_log()[-400:]), bad)
    kw = [w for _, w in s.wlog[m:] if w >> 24 == 0 and w & 0x800000 and w & 0x10]
    ok(kw and not kw[0] & 0x02 and kw[0] & 0x04, "key word %s (want bit 1 clear, bit 2 set)" % ["%08x" % w for w in kw[:2]], bad)
    ok(s.board.ifdsp.p.get(0x58, 0) == 0x58320000, "word 58 %08x, want 58320000" % s.board.ifdsp.p.get(0x58, 0), bad)
    ok("ext" in s.ram_log() and T.sctxs(s), "keyed", bad)
    t0 = s.m.t(); a1.close()
    s.m.run(until=lambda: not T.sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    ok(not T.sctxs(s) and s.m.t() - t0 < 0.4, "DTR drop: off after %.2f s" % (s.m.t() - t0), bad)
    s.run_for(1.2); ok(s.board.ifdsp.p.get(0x58, 0) == 0x58000000, "word 58 after the un-key %08x" % s.board.ifdsp.p.get(0x58, 0), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


# ---------------------------------------------------------------- 20261218 (API 0.9): split, VFO A / B, RIT / dTX (rtcore/vfo.c)
def i32(s, n): return struct.unpack("<i", s.m.mem(s.syms[n], 4))[0]
def vfo_bits(s): return s.m.mem(s.syms["app_m"] + 92 + 3, 1)[0]          # the application's EV_STATE.vfo (O705_SV_*)
def w13(s): return s.board.ifdsp.p.get(0x13, 0) & 0xFFFFFF                # the receiver's word 13 = the tuned frequency / 100 Hz
def bcd5(hz): return bytes(int("%02d" % (hz // 100 ** i % 100), 16) for i in range(5))
def rit_bytes(hz): a = abs(hz); return bytes([int("%02d" % (a % 100), 16), int("%02d" % (a // 100), 16), 1 if hz < 0 else 0])


@test
def t_split_vfo():
    """20261218: 0F 01 / 0F read 01; 25 01 set 7.076 MHz (the dial and the receiver stay at 7.074, EV_STATE.hz the dial); 26 01 set CW FIL1 and
    26 01 01 01 (USB-D, the filter left out = the VFO's own); 07 01 = VFO B selected: the receiver at 7.076 USB-D (EV_STATE.vfo bit 0), 25 01 =
    VFO A 7.074; 07 00 back; 07 B0 exchange (dial 7.076, the selection stays A); 07 A0 equalize (25 01 = the dial); 21 00 shift -1.250 kHz read
    back, 21 01 01 RIT on: the receiver tuned 1.25 kHz down (word 13) while 03 / EV_STATE still give the dial; 21 01 00 off: back; 0F 00;
    the application followed every change (EV_STATE.vfo bits, SETTINGS_GET vfo: rad_other / rad_rit_hz); nothing written"""
    s, p, a1 = session(); bad = []
    ok(q(s, a1, civ(0x0F)) == ans(0x0F, 0x00), "0F read off", bad)
    ok(q(s, a1, civ(0x0F, 0x01)) == FB and q(s, a1, civ(0x0F)) == ans(0x0F, 0x01), "0F 01 split on", bad)
    ok(q(s, a1, civ(0x25, 0x01, *bcd5(7076000))) == FB, "25 01 set 7.076", bad)
    ok(q(s, a1, civ(0x25, 0x01)) == ans(0x25, 0x01, *bcd5(7076000)), "25 01 read", bad)
    ok(q(s, a1, civ(0x25, 0x00)) == ans(0x25, 0x00, *bcd5(7074000)) and q(s, a1, civ(0x03)) == ans(0x03, *bcd5(7074000)), "the dial stays 7.074", bad)
    s.run_for(0.3); st = rxrig.app_state(s)
    ok(st["hz"] == 7074000 and w13(s) == 70740 and vfo_bits(s) & 0x03 == 0x02, "receiver: EV_STATE %d word 13 %d vfo bits %02x" % (st["hz"], w13(s), vfo_bits(s)), bad)
    ok(q(s, a1, civ(0x26, 0x01, 0x03, 0x00, 0x01)) == FB and q(s, a1, civ(0x26, 0x01)) == ans(0x26, 0x01, 0x03, 0x00, 0x01), "26 01 CW FIL1", bad)
    ok(q(s, a1, civ(0x26, 0x01, 0x01, 0x01)) == FB and q(s, a1, civ(0x26, 0x01)) == ans(0x26, 0x01, 0x01, 0x01, 0x01), "26 01 USB-D (filter kept)", bad)
    ok(q(s, a1, civ(0x07, 0x01)) == FB, "07 01", bad)
    s.run_for(0.4); st = rxrig.app_state(s)
    ok(st["hz"] == 7076000 and st["mode"] == 11 and st["filter"] == 1 and vfo_bits(s) & 1 and w13(s) == 70760, "VFO B selected: %s bits %02x w13 %d" % (st, vfo_bits(s), w13(s)), bad)
    ok(q(s, a1, civ(0x25, 0x01)) == ans(0x25, 0x01, *bcd5(7074000)) and q(s, a1, civ(0x26, 0x01)) == ans(0x26, 0x01, 0x01, 0x00, 0x02), "VFO A is the unselected one", bad)
    ok(q(s, a1, civ(0x07, 0x00)) == FB, "07 00", bad)
    s.run_for(0.4); st = rxrig.app_state(s)
    ok(st["hz"] == 7074000 and st["mode"] == 1 and not vfo_bits(s) & 1, "VFO A again: %s" % st, bad)
    ok(q(s, a1, civ(0x07, 0xB0)) == FB, "07 B0", bad)
    s.run_for(0.4); st = rxrig.app_state(s)
    ok(st["hz"] == 7076000 and not vfo_bits(s) & 1 and q(s, a1, civ(0x25, 0x01)) == ans(0x25, 0x01, *bcd5(7074000)), "exchange: %s bits %02x" % (st, vfo_bits(s)), bad)
    ok(q(s, a1, civ(0x07, 0xA0)) == FB and q(s, a1, civ(0x25, 0x01)) == ans(0x25, 0x01, *bcd5(7076000)), "07 A0 equalize", bad)
    ok(q(s, a1, civ(0x21, 0x00, *rit_bytes(-1250))) == FB and q(s, a1, civ(0x21, 0x00)) == ans(0x21, 0x00, *rit_bytes(-1250)), "21 00 -1.250 kHz", bad)
    ok(q(s, a1, civ(0x21, 0x01, 0x01)) == FB and q(s, a1, civ(0x21, 0x01)) == ans(0x21, 0x01, 0x01), "21 01 01", bad)
    s.run_for(0.4); st = rxrig.app_state(s)
    ok(w13(s) == 70747 and st["hz"] == 7076000 and q(s, a1, civ(0x03)) == ans(0x03, *bcd5(7076000)), "RIT -1250: word 13 %d (want 70747), EV_STATE %d" % (w13(s), st["hz"]), bad)
    app = (i32(s, "rad_rit"), i32(s, "rad_rit_hz"), i32(s, "rad_split"), struct.unpack("<I", s.m.mem(s.syms["rad_other"], 4))[0])
    ok(app == (1, -1250, 1, 7076000), "application: rit %d shift %d split %d other %d" % app, bad)
    ok(q(s, a1, civ(0x21, 0x02, 0x01)) == FB and q(s, a1, civ(0x21, 0x02)) == ans(0x21, 0x02, 0x01), "21 02 01 dTX on", bad)
    ok(q(s, a1, civ(0x21, 0x01, 0x00)) == FB and q(s, a1, civ(0x21, 0x02, 0x00)) == FB and q(s, a1, civ(0x0F, 0x00)) == FB, "RIT / dTX / split off", bad)
    s.run_for(0.4)
    ok(w13(s) == 70760 and vfo_bits(s) & 0x0F == 0, "back: word 13 %d bits %02x" % (w13(s), vfo_bits(s)), bad)
    ok(q(s, a1, civ(0x21, 0x00, 0x00, 0xA0, 0x00)) == FA, "21 00 bad BCD", bad)
    clean(s, bad)
    return bad


def hold_hz(s):
    """the transmit frequency the sub-CPU's hold recorded at FD 30 (bytes 06..0A, BCD, most significant first)"""
    h = getattr(s.board.sub, "hold_bcd", None)
    return int(bytes(h).hex()) if h else None


@test
def t_split_ptt():
    """20261218 (transmit rig, TX enabled, 14.100 MHz USB): a hamlib-like split sequence - 0F 01, 25 01 14.105 MHz, 26 01 USB, 1C 00 01 ->
    keyed at 14.105 (the sub-CPU's hold frequency, the IF-DSP's word 13 = 141050 while keyed), 1C 00 00 -> the receiver back at 14.100
    (word 13 141000); 0F 00 + 1C 00 01 -> 14.100; dTX +1.000 kHz (21 00, 21 02 01) -> 14.101; RIT alone (21 01 01, 21 02 00) -> TX at 14.100
    while the receiver listens at 14.101; every interlock as before (no violation)"""
    import test_fw_tx as T
    s, p, a1 = session(tx=True); bad = []
    p.call(F.SET_FREQ, F.freq(T.HZ)); p.call(F.SET_MODE, F.mode(1, 2)); T.enable(p); s.run_for(0.5)
    def over(want, rx_after, what):
        r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0)
        on = r == FB and T.sctxs(s); hz = hold_hz(s); kw13 = w13(s)
        q(s, a1, civ(0x1C, 0x00, 0x00), 0.5); s.run_for(0.8)
        ok(on and hz == want and kw13 == want // 100, "%s: keyed %s, hold %s Hz, word 13 %d (want %d) %s" % (what, on, hz, kw13, want, s.ram_log()[-300:] if not on else ""), bad)
        ok(not T.sctxs(s) and w13(s) == rx_after // 100, "%s: after the un-key SCTXS %s word 13 %d (want %d)" % (what, T.sctxs(s), w13(s), rx_after // 100), bad)
    for f in (civ(0x0F, 0x01), civ(0x25, 0x01, *bcd5(14105000)), civ(0x26, 0x01, 0x01, 0x00, 0x02)): ok(q(s, a1, f) == FB, "%s" % f.hex(), bad)
    over(14105000, 14100000, "split")
    ok(q(s, a1, civ(0x0F, 0x00)) == FB, "0F 00", bad)
    over(14100000, 14100000, "simplex")
    for f in (civ(0x21, 0x00, *rit_bytes(1000)), civ(0x21, 0x02, 0x01)): ok(q(s, a1, f) == FB, "%s" % f.hex(), bad)
    over(14101000, 14100000, "dTX +1 kHz")
    for f in (civ(0x21, 0x02, 0x00), civ(0x21, 0x01, 0x01)): ok(q(s, a1, f) == FB, "%s" % f.hex(), bad)
    s.run_for(0.4)
    over(14100000, 14101000, "RIT +1 kHz")
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_rigctl_net():
    """OPTIONAL (RIGCTL_NET=<port>, run by scripts/civ_rigctl_net.sh: this suite listens on TCP, real hamlib 4.6.2 `rigctl -m 3085` in the
    image hamlib-new:1 connects): the transmit rig with TX enabled; rigctl sets 14.074 PKTUSB, split on with VFO B 14.076, PTT on / off.
    Checks: rigctl's own output has no error (out/fw_test/rigctl462_out.txt, written by the script), the transmission was keyed at 14.076 MHz
    (VFO B), the receiver back at 14.074; the trace in out/fw_test/civ_rigctl462_trace.txt"""
    import socket, test_fw_tx as T
    port = int(os.environ.get("RIGCTL_NET", "0") or 0)
    if not port: print("RIGCTL_NET not set: skipped"); return []
    s, p, a1 = session(tx=True); bad = []
    p.call(F.SET_FREQ, F.freq(T.HZ)); p.call(F.SET_MODE, F.mode(1, 2)); T.enable(p); s.run_for(0.5)
    os.makedirs(os.path.join(ROOT, "out", "fw_test"), exist_ok=True)
    srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); srv.bind(("0.0.0.0", port)); srv.listen(1)
    open(os.path.join(ROOT, "out", "fw_test", "rigctl_net_ready"), "w").write("%d\n" % port)
    srv.settimeout(300); c, _ = srv.accept(); c.setblocking(False)
    trace, keyed = [], []; t0 = time.time(); closed = False
    while time.time() - t0 < 900 and not closed:
        try:
            d = c.recv(4096)
            if not d: closed = True
            else: trace.append(("pc->", d.hex())); a1.write(d)
        except BlockingIOError: pass
        s.h.pump(insns=60000, chunk=2000)
        while a1.poll_in(): pass
        if a1.rxbuf:
            d = bytes(a1.rxbuf); a1.rxbuf.clear(); trace.append(("<-dev", d.hex()))
            try: c.sendall(d)
            except OSError: closed = True
        if T.sctxs(s): keyed.append(hold_hz(s))
    os.makedirs(os.path.join(ROOT, "out", "fw_test"), exist_ok=True)
    with open(os.path.join(ROOT, "out", "fw_test", "civ_rigctl462_trace.txt"), "w") as f: f.write("\n".join("%s %s" % t for t in trace) + "\n")
    out = ""
    for _ in range(50):
        fn = os.path.join(ROOT, "out", "fw_test", "rigctl462_out.txt")
        if os.path.exists(fn): out = open(fn).read(); break
        time.sleep(0.2)
    s.run_for(0.8)
    ok("RPRT -" not in out and "14076000" in out, "rigctl output: %s" % out[-800:], bad)
    ok(keyed and set(keyed) == {14076000}, "keyed at %s (want 14076000 = VFO B)" % sorted(set(keyed)), bad)
    st = rxrig.app_state(s)
    ok(st["hz"] == 14074000 and w13(s) == 140740 and not T.sctxs(s), "after: EV_STATE %d word 13 %d SCTXS %s" % (st["hz"], w13(s), T.sctxs(s)), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


# ---- 20261223v04 (owner: "all CI-V commands of the stock IC-705" + transverter commands; docs/CIV.md) ----
def bcd6(hz): return bytes(int("%02d" % (hz // 100 ** i % 100), 16) for i in range(6))
def bcdbe(v, n): return bytes.fromhex(("%0*d" % (2 * n, v)))
def akey(s, p, k):
    st, d, a = p.call(F.SETTINGS_GET, F.setting(k))
    return a[0][2].split(b"\0")[0].decode() if st == F.OK and a else None
def aput(p, kv): return p.call(F.SETTINGS_PUT, F.setting(kv))[0]
def u32s(s, n): return struct.unpack("<i", s.m.mem(s.syms[n], 4))[0]
def xv_mem(s, i):
    name, ifk, rfk, lo, txd, pwr = struct.unpack("<10s2xIIiHH", s.m.mem(s.syms["ui_xv"] + 28 * i, 28))
    return name.split(b"\0")[0].decode(), ifk, rfk, lo, txd, pwr
def ident_ok(r):
    """7F 00: "open705" + the firmware version (11 ASCII, YYYYMMDDvNN) + protocol 01 + capabilities 1F (bit 4 = the decodes)"""
    import re
    d = r[6:-1] if len(r) == 6 + 20 + 1 and r[:6] == bytes([0xFE, 0xFE, 0xE0, 0xA4, 0x7F, 0x00]) else b""
    return len(d) == 20 and d[:7] == b"open705" and re.fullmatch(rb"\d{8}v\d\d", d[7:18]) is not None and d[18:] == b"\x01\x1f"
TRV_FIELDS = [(0x00, b"10G      "), (0x01, bcd6(144000000)), (0x02, bcd6(10368000000)), (0x03, bytes([0x50, 0x01, 0x00, 0x00])),
              (0x04, bcdbe(50, 2)), (0x05, bcdbe(300, 3))]
TRV_REC = bytes([0x01]) + b"".join(v for _, v in TRV_FIELDS)


@test
def t_stock_reads():
    """20261223v04: the stock commands newly answered (docs/CIV.md), goldens against the defaults of the receiver rig: 1A 05 0131 CI-V
    transceive 01 (stock default ON), 0132 USB echo back 00, 1C 02 XFC 00, 1C 03 TX frequency 7.074 MHz, 15 01 / 15 05 squelch open,
    10 tuning step 01 (100 Hz), 14 09 CW pitch 0128 (600 Hz), 14 0C keying speed 0085 (20 WPM), 14 19 backlight 0153 (60 %), 1A 05
    0034 APO 00, 0136 backlight 0153, 0142 meter peak 00, 0046 split offset 0, 0249 side tone 0153 (60 %), 0252 ratio 30, 0254 paddle
    00, 0255 key type 02 (paddle = iambic B), 0038 / 0039 / 0041 / 0042 TX delay 00, 0043 time-out 01 (3 min), 0170 UTC offset +0000,
    0281 GPS 00, 16 47 BK-IN 00, 7F 00 identify; 08 FB (20261225: no memory mode, docs/FM_REPEATERS.md); FA for what open705 does not have (1A 00 without a channel, scan 0E, speech 13, power off
    18 00, DV 1F, scope 27, 1A 05 0001, 0363, 7F 09)"""
    s, p, a1 = session(); bad = []
    gold = [
        (civ(0x1A, 0x05, 0x01, 0x31), ans(0x1A, 0x05, 0x01, 0x31, 0x01)), (civ(0x1A, 0x05, 0x01, 0x32), ans(0x1A, 0x05, 0x01, 0x32, 0x00)),
        (civ(0x1C, 0x02), ans(0x1C, 0x02, 0x00)), (civ(0x1C, 0x03), ans(0x1C, 0x03, *bcd5(7074000))),
        (civ(0x15, 0x01), ans(0x15, 0x01, 0x01)), (civ(0x15, 0x05), ans(0x15, 0x05, 0x01)),
        (civ(0x10), ans(0x10, 0x01)), (civ(0x14, 0x09), ans(0x14, 0x09, 0x01, 0x28)), (civ(0x14, 0x0C), ans(0x14, 0x0C, 0x00, 0x85)),
        (civ(0x14, 0x19), ans(0x14, 0x19, 0x01, 0x53)),
        (civ(0x1A, 0x05, 0x00, 0x34), ans(0x1A, 0x05, 0x00, 0x34, 0x00)), (civ(0x1A, 0x05, 0x01, 0x36), ans(0x1A, 0x05, 0x01, 0x36, 0x01, 0x53)),
        (civ(0x1A, 0x05, 0x01, 0x42), ans(0x1A, 0x05, 0x01, 0x42, 0x00)), (civ(0x1A, 0x05, 0x00, 0x46), ans(0x1A, 0x05, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00)),
        (civ(0x1A, 0x05, 0x02, 0x49), ans(0x1A, 0x05, 0x02, 0x49, 0x01, 0x53)), (civ(0x1A, 0x05, 0x02, 0x52), ans(0x1A, 0x05, 0x02, 0x52, 0x30)),
        (civ(0x1A, 0x05, 0x02, 0x54), ans(0x1A, 0x05, 0x02, 0x54, 0x00)), (civ(0x1A, 0x05, 0x02, 0x55), ans(0x1A, 0x05, 0x02, 0x55, 0x02)),
        (civ(0x1A, 0x05, 0x00, 0x38), ans(0x1A, 0x05, 0x00, 0x38, 0x00)), (civ(0x1A, 0x05, 0x00, 0x39), ans(0x1A, 0x05, 0x00, 0x39, 0x00)),
        (civ(0x1A, 0x05, 0x00, 0x41), ans(0x1A, 0x05, 0x00, 0x41, 0x00)), (civ(0x1A, 0x05, 0x00, 0x42), ans(0x1A, 0x05, 0x00, 0x42, 0x00)),
        (civ(0x1A, 0x05, 0x00, 0x43), ans(0x1A, 0x05, 0x00, 0x43, 0x01)), (civ(0x1A, 0x05, 0x01, 0x70), ans(0x1A, 0x05, 0x01, 0x70, 0x00, 0x00, 0x00)),
        (civ(0x1A, 0x05, 0x02, 0x81), ans(0x1A, 0x05, 0x02, 0x81, 0x00)), (civ(0x16, 0x47), ans(0x16, 0x47, 0x00)),
        (civ(0x08), FB), (civ(0x1A, 0x00), FA), (civ(0x0E, 0x00), FA),   # (20261225, issue #8: 08 = FB, the memory channels are recalled into the VFO; 1A 00 needs group + channel) (civ(0x13, 0x00), FA), (civ(0x18, 0x00), FA), (civ(0x1F, 0x00), FA),
        (civ(0x27, 0x10), FA), (civ(0x1A, 0x05, 0x00, 0x01), FA), (civ(0x1A, 0x05, 0x03, 0x63), FA), (civ(0x7F, 0x09), FA), (civ(0x1A, 0x05, 0x00, 0xAA), FA),
    ]
    for f, want in gold:
        got = q(s, a1, f); ok(got == want, "%s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    r = q(s, a1, civ(0x7F, 0x00)); ok(ident_ok(r), "7F 00 identify: %s" % r.hex(), bad)
    r = q(s, a1, civ(0x1A, 0x0B)); ok(r in (ans(0x1A, 0x0B, 0x00), ans(0x1A, 0x0B, 0x01)), "1A 0B power supply: %s" % r.hex(), bad)
    r = q(s, a1, civ(0x1A, 0x05, 0x01, 0x65)); ok(len(r) == 13 and r[4:8] == bytes([0x1A, 0x05, 0x01, 0x65]) and r[8] == 0x20, "1A 05 0165 date: %s" % r.hex(), bad)
    r = q(s, a1, civ(0x1A, 0x05, 0x01, 0x66)); ok(len(r) == 11 and r[4:8] == bytes([0x1A, 0x05, 0x01, 0x66]), "1A 05 0166 time: %s" % r.hex(), bad)
    r = q(s, a1, civ(0x1A, 0x05, 0x01, 0x68)); ok(r == ans(0x1A, 0x05, 0x01, 0x68, *b"pool.ntp.org"), "1A 05 0168 NTP server: %s" % r.hex(), bad)
    clean(s, bad)
    return bad


@test
def t_stock_sets():
    """20261223v04: sets of the newly answered commands with the effect checked in the application / the RT-core, FA for out of range
    (never clamped): 10 03 = 1 kHz step, 10 14 FA; 14 09 0255 = pitch 900; 14 0C 0128 = 27 WPM; 14 19 0255 = backlight 100 %, 14 19 0000
    FA (open705's minimum 1 %); 1A 05 0046 -10 kHz; 1A 05 0038 03 = txdelayhf 20, 06 FA; 0043 03 = txtimeout 600, 05 FA; 0252 45, 46 FA;
    0034 02 = APO 60; 0254 01 = paddle reverse; 0255 00 = straight; 16 47 01 = semi break-in 300 ms, 02 FA; 1C 02 01 / 00 XFC; 00 / 01
    from the controller = set frequency / mode without a reply (the stock transceive frames); 0281 02 / 0165 set / 0170 +0100 FA"""
    s, p, a1 = session(); bad = []
    for f, want in ((civ(0x1A, 0x05, 0x01, 0x31, 0x00), FB), (civ(0x10, 0x03), FB), (civ(0x10, 0x14), FA), (civ(0x14, 0x09, 0x02, 0x55), FB),
                    (civ(0x14, 0x0C, 0x01, 0x28), FB), (civ(0x14, 0x19, 0x02, 0x55), FB), (civ(0x14, 0x19, 0x00, 0x00), FA),
                    (civ(0x1A, 0x05, 0x00, 0x46, 0x00, 0x01, 0x00, 0x01), FB), (civ(0x1A, 0x05, 0x00, 0x46, 0x05, 0x00, 0x00, 0x00), FA),
                    (civ(0x1A, 0x05, 0x00, 0x38, 0x03), FB), (civ(0x1A, 0x05, 0x00, 0x38, 0x06), FA), (civ(0x1A, 0x05, 0x00, 0x43, 0x03), FB),
                    (civ(0x1A, 0x05, 0x00, 0x43, 0x05), FA), (civ(0x1A, 0x05, 0x02, 0x52, 0x45), FB), (civ(0x1A, 0x05, 0x02, 0x52, 0x46), FA),
                    (civ(0x1A, 0x05, 0x00, 0x34, 0x02), FB), (civ(0x1A, 0x05, 0x02, 0x54, 0x01), FB), (civ(0x1A, 0x05, 0x02, 0x55, 0x00), FB),
                    (civ(0x16, 0x47, 0x01), FB), (civ(0x16, 0x47, 0x02), FA), (civ(0x1A, 0x05, 0x02, 0x81, 0x02), FA),
                    (civ(0x1A, 0x05, 0x01, 0x65, 0x20, 0x26, 0x01, 0x01), FA), (civ(0x1A, 0x05, 0x01, 0x70, 0x01, 0x00, 0x00), FA)):
        got = q(s, a1, f); ok(got == want, "%s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    s.run_for(0.3)
    app = dict(step=u32s(s, "rad_step"), bl=u32s(s, "rad_bl"), ofs=u32s(s, "rad_qsplit_khz"), apo=u32s(s, "idle_apo_min"), bkin=u32s(s, "rad_bkin"))
    cw = struct.unpack("<BBBBBBBxH", s.m.mem(s.syms["app_cwset"], 10))
    ok(app == dict(step=1000, bl=100, ofs=-10, apo=60, bkin=30), "application: %s" % app, bad)
    ok(cw[0] == 0 and cw[1] == 27 and cw[3] == 45 and cw[4] == 1 and cw[7] == 900, "CW settings (mode, wpm, weight, ratio, rev, prac, level, pitch) %s" % (cw,), bad)
    for f, want in ((civ(0x10), ans(0x10, 0x03)), (civ(0x14, 0x09), ans(0x14, 0x09, 0x02, 0x55)), (civ(0x1A, 0x05, 0x00, 0x46), ans(0x1A, 0x05, 0x00, 0x46, 0x00, 0x01, 0x00, 0x01)),
                    (civ(0x1A, 0x05, 0x00, 0x38), ans(0x1A, 0x05, 0x00, 0x38, 0x03)), (civ(0x1A, 0x05, 0x00, 0x43), ans(0x1A, 0x05, 0x00, 0x43, 0x03)),
                    (civ(0x16, 0x47), ans(0x16, 0x47, 0x01))):
        got = q(s, a1, f); ok(got == want, "read back %s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    ok(akey(s, p, "txdelayhf") == "txdelayhf=20" and akey(s, p, "txtimeout") == "txtimeout=600", "RT-core: %s %s" % (akey(s, p, "txdelayhf"), akey(s, p, "txtimeout")), bad)
    ok(q(s, a1, civ(0x1C, 0x02, 0x01)) == FB and vfo_bits(s) is not None, "1C 02 01", bad)
    s.run_for(0.3); ok(q(s, a1, civ(0x1C, 0x02)) == ans(0x1C, 0x02, 0x01) and s.m.call("vfo_state_bits") & 0x10, "XFC held", bad)
    ok(q(s, a1, civ(0x1C, 0x02, 0x00)) == FB and q(s, a1, civ(0x1C, 0x02)) == ans(0x1C, 0x02, 0x00), "XFC released", bad)
    ok(q(s, a1, civ(0x00, *bcd5(7080000)), 0.4) == b"", "00 from the controller answered", bad)
    s.run_for(0.3); ok(rxrig.app_state(s)["hz"] == 7080000, "00: hz %d" % rxrig.app_state(s)["hz"], bad)
    ok(q(s, a1, civ(0x01, 0x03, 0x01), 0.4) == b"", "01 from the controller answered", bad)
    s.run_for(0.3); st = rxrig.app_state(s); ok(st["mode"] == 3 and st["filter"] == 1, "01: %s" % st, bad)
    clean(s, bad)
    return bad


@test
def t_key_ultimatic():
    """20261226v06: 1A 05 0255 Key Type with the keyer on ultimatic (cwmode=4, PR #2): read -> 02 (a paddle mode, as the
    iambic ones); 02 written keeps ultimatic (only 00 / 01 change it); 00 then 02 -> iambic B (the paddle default)"""
    s, p, a1 = session(); bad = []
    mode = lambda: s.m.mem(s.syms["app_cwset"], 1)[0]                  # the live keyer mode (MENU's; SETTINGS_PUT from outside is read at boot only)
    s.m.uc.mem_write(s.syms["app_cwset"], b"\x04"); s.run_for(0.3)    # MENU > CW keyer > Keyer mode = ultimatic
    got = q(s, a1, civ(0x1A, 0x05, 0x02, 0x55)); ok(got == ans(0x1A, 0x05, 0x02, 0x55, 0x02), "read on ultimatic: %s" % got.hex(), bad)
    ok(q(s, a1, civ(0x1A, 0x05, 0x02, 0x55, 0x02)) == FB, "02 on ultimatic", bad)
    s.run_for(0.3); ok(mode() == 4, "after 02: mode %d, want 4 (ultimatic)" % mode(), bad)
    ok(q(s, a1, civ(0x1A, 0x05, 0x02, 0x55, 0x00)) == FB and q(s, a1, civ(0x1A, 0x05, 0x02, 0x55, 0x02)) == FB, "00, 02", bad)
    s.run_for(0.3); ok(mode() == 3, "00 then 02: mode %d, want 3 (iambic B)" % mode(), bad)
    clean(s, bad)
    return bad


@test
def t_transceive():
    """20261223v04: CI-V transceive (stock default ON, 1A 05 0131, key civtrv): a change by another client (the aux port: SET_FREQ 7.090,
    SET_MODE CW FIL1) -> FE FE 00 A4 00 <freq> FD and FE FE 00 A4 01 03 01 FD on the CI-V port; the session's own 05 -> only FB (no
    echo of its own change); 1A 05 0131 00 -> nothing for the next change; SETTINGS_GET civtrv follows"""
    s, p, a1 = session(); bad = []
    ok(q(s, a1, civ(0x03)) == ans(0x03, *bcd5(7074000)), "03", bad)
    p.call(F.SET_FREQ, F.freq(7090000)); got = q(s, a1, b"", 1.0)
    ok(bytes([0xFE, 0xFE, 0x00, 0xA4, 0x00]) + bcd5(7090000) + b"\xfd" in got, "transceive frequency: %s" % got.hex(), bad)
    p.call(F.SET_MODE, F.mode(3, 1)); got = q(s, a1, b"", 1.0)
    ok(bytes([0xFE, 0xFE, 0x00, 0xA4, 0x01, 0x03, 0x01, 0xFD]) in got, "transceive mode: %s" % got.hex(), bad)
    got = q(s, a1, civ(0x05, *bcd5(7095000)), 1.0); ok(got == FB, "own 05: %s (want FB only)" % got.hex(), bad)
    ok(akey(s, p, "civtrv") == "civtrv=1", "civtrv %s" % akey(s, p, "civtrv"), bad)
    ok(q(s, a1, civ(0x1A, 0x05, 0x01, 0x31, 0x00)) == FB, "0131 00", bad)
    p.call(F.SET_FREQ, F.freq(7091000)); got = q(s, a1, b"", 1.0); ok(got == b"", "transceive off: %s" % got.hex(), bad)
    ok(akey(s, p, "civtrv") == "civtrv=0", "civtrv after 0131 00: %s" % akey(s, p, "civtrv"), bad)
    clean(s, bad)
    return bad


@test
def t_addr_echo():
    """20261223v04: CI-V USB echo back (1A 05 0132, key civecho): on = every frame comes back before its answer; CI-V address (key
    civaddr, MENU > System, stock SET > Connectors > CI-V Address): civaddr=148 (94h) -> frames to A4 ignored, frames to 94 answered from
    94, 19 00 -> 94; civaddr=0 / 224 refused (01..DF)"""
    s, p, a1 = session(); bad = []
    ok(q(s, a1, civ(0x1A, 0x05, 0x01, 0x32, 0x01)) == FB, "0132 01", bad)
    got = q(s, a1, civ(0x19, 0x00), 0.6); ok(got == civ(0x19, 0x00) + ans(0x19, 0x00, 0xA4), "echo: %s" % got.hex(), bad)
    ok(akey(s, p, "civecho") == "civecho=1", "civecho %s" % akey(s, p, "civecho"), bad)
    q(s, a1, civ(0x1A, 0x05, 0x01, 0x32, 0x00), 0.6)
    ok(aput(p, "civaddr=148") == F.OK and aput(p, "civaddr=0") != F.OK and aput(p, "civaddr=224") != F.OK, "civaddr puts", bad)
    ok(q(s, a1, civ(0x19, 0x00), 0.4) == b"", "A4 still answered after civaddr=148", bad)
    got = q(s, a1, bytes([0xFE, 0xFE, 0x94, 0xE0, 0x19, 0x00, 0xFD])); ok(got == bytes([0xFE, 0xFE, 0xE0, 0x94, 0x19, 0x00, 0x94, 0xFD]), "19 00 at 94: %s" % got.hex(), bad)
    aput(p, "civaddr=164")
    ok(q(s, a1, civ(0x19, 0x00)) == ans(0x19, 0x00, 0xA4), "back at A4", bad)
    clean(s, bad)
    return bad


@test
def t_trv_cmds():
    """20261223v04 open705 transverter extension (command 7F, docs/CIV.md): write profile 1 field by field (7F 04 01 ff: name 10G, IF
    144 MHz, RF 10368 MHz, LO error +150 Hz, TX delay 50 ms, power 300 mW) -> the application's ui_xv[0]; 7F 05 01 = the whole record
    golden; FA: IF 471 MHz, RF = IF, TX delay 5 ms, power 10001 mW, a '*' in the name, Hz not a whole kHz, profile 05, field 06 written;
    7F 01 01 activates (xvtr_act 0), 03 reports the IF (default), 7F 02 = the RF 10368.000150 MHz (6 bytes); 7F 03 01 = RF reporting:
    03 / 25 00 / 1C 03 give the RF (6 bytes), 05 takes a 6-byte RF (converted to the IF), an RF outside the radio -> FA; 7F 02 sets the
    RF; key civxvrf follows; 7F 01 00 leaves (xvtr_act -1); 7F 01 02 (no band) / 05 -> FA"""
    s, p, a1 = session(); bad = []
    q(s, a1, civ(0x1A, 0x05, 0x01, 0x31, 0x00))                                  # (transceive off: only the answers here)
    for ff, v in TRV_FIELDS: ok(q(s, a1, civ(0x7F, 0x04, 0x01, ff, *v)) == FB, "7F 04 01 %02x" % ff, bad)
    s.run_for(0.3)
    ok(xv_mem(s, 0) == ("10G", 144000, 10368000, 150, 50, 300), "ui_xv[0] %s" % (xv_mem(s, 0),), bad)
    got = q(s, a1, civ(0x7F, 0x05, 0x01)); ok(got == ans(0x7F, 0x05, 0x01, *TRV_REC), "7F 05 01 %s want %s" % (got.hex(), ans(0x7F, 0x05, 0x01, *TRV_REC).hex()), bad)
    for ff, v in TRV_FIELDS:
        got = q(s, a1, civ(0x7F, 0x04, 0x01, ff)); ok(got == ans(0x7F, 0x04, 0x01, ff, *v), "7F 04 01 %02x read %s" % (ff, got.hex()), bad)
    ok(q(s, a1, civ(0x7F, 0x04, 0x01, 0x06)) == ans(0x7F, 0x04, 0x01, 0x06, 0x01), "valid", bad)
    for f in (civ(0x7F, 0x04, 0x01, 0x01, *bcd6(471000000)), civ(0x7F, 0x04, 0x01, 0x02, *bcd6(144000000)), civ(0x7F, 0x04, 0x01, 0x04, *bcdbe(5, 2)),
              civ(0x7F, 0x04, 0x01, 0x05, *bcdbe(10001, 3)), civ(0x7F, 0x04, 0x01, 0x00, *b"10G*     "), civ(0x7F, 0x04, 0x01, 0x01, *bcd6(144000500)),
              civ(0x7F, 0x04, 0x05, 0x01), civ(0x7F, 0x04, 0x01, 0x06, 0x01), civ(0x7F, 0x02)):
        got = q(s, a1, f); ok(got == FA, "%s -> %s want FA" % (f.hex(), got.hex()), bad)
    ok(xv_mem(s, 0) == ("10G", 144000, 10368000, 150, 50, 300), "ui_xv[0] after the refused writes %s" % (xv_mem(s, 0),), bad)
    ok(q(s, a1, civ(0x7F, 0x01)) == ans(0x7F, 0x01, 0x00), "7F 01 none", bad)
    ok(q(s, a1, civ(0x7F, 0x01, 0x01)) == FB, "7F 01 01", bad)
    s.run_for(0.5)
    ok(u32s(s, "xvtr_act") == 0 and rxrig.app_state(s)["hz"] == 144000000, "active: xvtr_act %d hz %d" % (u32s(s, "xvtr_act"), rxrig.app_state(s)["hz"]), bad)
    ok(q(s, a1, civ(0x7F, 0x01)) == ans(0x7F, 0x01, 0x01), "7F 01 read 01", bad)
    ok(q(s, a1, civ(0x03)) == ans(0x03, *bcd5(144000000)), "03 = IF", bad)
    ok(q(s, a1, civ(0x7F, 0x02)) == ans(0x7F, 0x02, *bcd6(10368000150)), "7F 02 RF", bad)
    ok(q(s, a1, civ(0x7F, 0x03)) == ans(0x7F, 0x03, 0x00) and q(s, a1, civ(0x7F, 0x03, 0x01)) == FB, "7F 03 01", bad)
    ok(akey(s, p, "civxvrf") == "civxvrf=1", "civxvrf %s" % akey(s, p, "civxvrf"), bad)
    ok(q(s, a1, civ(0x03)) == ans(0x03, *bcd6(10368000150)), "03 = RF (6 bytes)", bad)
    ok(q(s, a1, civ(0x25, 0x00)) == ans(0x25, 0x00, *bcd6(10368000150)), "25 00 = RF", bad)
    ok(q(s, a1, civ(0x1C, 0x03)) == ans(0x1C, 0x03, *bcd6(10368000150)), "1C 03 = RF", bad)
    ok(q(s, a1, civ(0x05, *bcd6(10368100150))) == FB, "05 RF", bad)
    s.run_for(0.5); ok(rxrig.app_state(s)["hz"] == 144100000, "05 RF -> IF %d" % rxrig.app_state(s)["hz"], bad)
    ok(q(s, a1, civ(0x05, *bcd6(10000000000))) == FA, "05 RF outside", bad)
    ok(q(s, a1, civ(0x7F, 0x02, *bcd6(10368200150))) == FB, "7F 02 set", bad)
    s.run_for(0.5); ok(rxrig.app_state(s)["hz"] == 144200000, "7F 02 -> IF %d" % rxrig.app_state(s)["hz"], bad)
    ok(q(s, a1, civ(0x7F, 0x02, *bcd6(1000))) == FA, "7F 02 outside", bad)
    ok(q(s, a1, civ(0x7F, 0x01, 0x02)) == FA and q(s, a1, civ(0x7F, 0x01, 0x05)) == FA, "7F 01 02 / 05", bad)
    ok(q(s, a1, civ(0x7F, 0x01, 0x00)) == FB, "7F 01 00", bad)
    s.run_for(0.5)
    ok(u32s(s, "xvtr_act") == -1 and q(s, a1, civ(0x7F, 0x02)) == FA, "left: xvtr_act %d" % u32s(s, "xvtr_act"), bad)
    r = q(s, a1, civ(0x03)); ok(len(r) == 11 and r != ans(0x03, *bcd5(144200000)), "03 after leaving (the radio's own band): %s" % r.hex(), bad)
    clean(s, bad)
    return bad


@test
def t_trv_transceive():
    """20261223v04: 7F 01 01 with CI-V transceive on and RF reporting on -> FB, then FE FE 00 A4 00 <RF, 6 bytes> FD (the band change
    is broadcast to every port, the commanding one too)"""
    s, p, a1 = session(); bad = []
    for ff, v in TRV_FIELDS: q(s, a1, civ(0x7F, 0x04, 0x01, ff, *v))
    ok(q(s, a1, civ(0x7F, 0x03, 0x01)) == FB, "7F 03 01", bad)
    got = q(s, a1, civ(0x7F, 0x01, 0x01), 1.5); got += q(s, a1, b"", 1.5)       # (q returns at the first complete frame: the broadcast comes after the retune)
    ok(got.startswith(FB) and bytes([0xFE, 0xFE, 0x00, 0xA4, 0x00]) + bcd6(10368000150) + b"\xfd" in got, "7F 01 01 + transceive: %s" % got.hex(), bad)
    clean(s, bad)
    return bad


@test
def t_trv_ptt():
    """20261223v04 (transmit rig): a TRV band activated by CI-V (7F 01 01, profile written by 7F 04: power limit 300 mW) -> CI-V PTT at
    14 0A 0255 is keyed at 3 % (the profile cap, txcapx=3); a profile write while keyed -> FA; 7F 04 01 05 000000 (limit 0) -> txcapx=block,
    1C 00 01 -> FA, nothing transmitted; 7F 01 00 -> txcapx=0"""
    import test_fw_tx as T
    s, p, a1 = session(tx=True); bad = []
    T.enable(p); s.run_for(0.3)
    q(s, a1, civ(0x1A, 0x05, 0x01, 0x31, 0x00))
    for ff, v in TRV_FIELDS: ok(q(s, a1, civ(0x7F, 0x04, 0x01, ff, *v)) == FB, "7F 04 01 %02x" % ff, bad)
    ok(q(s, a1, civ(0x7F, 0x01, 0x01)) == FB, "7F 01 01", bad)
    s.run_for(0.8)
    ok(T.sget(p, "txcapx") == "txcapx=3", "txcapx %s" % T.sget(p, "txcapx"), bad)
    ok(q(s, a1, civ(0x14, 0x0A, 0x02, 0x55)) == FB, "14 0A 0255", bad)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0)
    t0 = s.m.t(); s.m.run(until=lambda: T.sctxs(s) or s.m.t() - t0 > 1.5, chunk=20000, max_seconds=600)
    s.run_for(0.2)
    on = [l for l in s.ram_log().splitlines() if "tx: ON " in l and " Hz band row" in l]
    ok(r == FB and T.sctxs(s) and on and " power 3 %" in on[-1], "CI-V key-up on the TRV band: %s SCTXS %s %s" % (r.hex(), T.sctxs(s), on[-1:]), bad)
    ok(q(s, a1, civ(0x7F, 0x04, 0x01, 0x05, *bcdbe(5000, 3))) == FA, "profile write while keyed", bad)
    r = q(s, a1, civ(0x1C, 0x00, 0x00), 0.5); s.run_for(1.0)
    ok(r == FB and not T.sctxs(s), "1C 00 00: %s" % r.hex(), bad)
    ok(q(s, a1, civ(0x7F, 0x04, 0x01, 0x05, *bcdbe(0, 3))) == FB, "limit 0", bad)
    s.run_for(0.5)
    ok(T.sget(p, "txcapx") == "txcapx=block", "limit 0: %s" % T.sget(p, "txcapx"), bad)
    n = len(s.board.rfbus.ev)
    r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0); s.run_for(0.5)
    ok(r == FA and not T.sctxs(s) and not T.bus_ev(s, n, "SCTXS"), "limit 0: 1C 00 01 %s" % r.hex(), bad)
    ok(q(s, a1, civ(0x7F, 0x01, 0x00)) == FB, "7F 01 00", bad)
    s.run_for(0.5); ok(T.sget(p, "txcapx") == "txcapx=0", "left: %s" % T.sget(p, "txcapx"), bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_fm_tones():
    """20261223v04: FM tones (MENU > Receiver > FM tone mode / FM tone / DTCS code / DTCS polarity): reads 16 42 / 43 / 4B / 5D = 00, 1B 00 and
    1B 01 = 00 08 85 (88.5 Hz: open705 has ONE tone for TONE and TSQL), 1B 02 = 00 00 23 (023, normal); sets 16 5D 02 (TSQL), 16 43 read 01,
    16 42 01 (TONE), 1B 00 0010 00 = 100.0 Hz, 100.1 Hz FA (not one of the 50 tones), 1B 02 11 00 54 = 054 inverted, mixed polarities FA,
    16 5D 06 FA (split tone modes: not in open705) - the application's rad_fmt_* follow"""
    s, p, a1 = session(); bad = []
    for f, want in ((civ(0x16, 0x42), ans(0x16, 0x42, 0x00)), (civ(0x16, 0x43), ans(0x16, 0x43, 0x00)), (civ(0x16, 0x4B), ans(0x16, 0x4B, 0x00)),
                    (civ(0x16, 0x5D), ans(0x16, 0x5D, 0x00)), (civ(0x1B, 0x00), ans(0x1B, 0x00, 0x00, 0x08, 0x85)), (civ(0x1B, 0x01), ans(0x1B, 0x01, 0x00, 0x08, 0x85)),
                    (civ(0x1B, 0x02), ans(0x1B, 0x02, 0x00, 0x00, 0x23)),
                    (civ(0x16, 0x5D, 0x02), FB), (civ(0x16, 0x43), ans(0x16, 0x43, 0x01)), (civ(0x16, 0x42, 0x01), FB), (civ(0x16, 0x5D), ans(0x16, 0x5D, 0x01)),
                    (civ(0x1B, 0x00, 0x00, 0x10, 0x00), FB), (civ(0x1B, 0x00, 0x10, 0x01), FA), (civ(0x1B, 0x02, 0x11, 0x00, 0x54), FB),
                    (civ(0x1B, 0x02, 0x10, 0x00, 0x23), FA), (civ(0x16, 0x5D, 0x06), FA),
                    (civ(0x1B, 0x01), ans(0x1B, 0x01, 0x00, 0x10, 0x00)), (civ(0x1B, 0x02), ans(0x1B, 0x02, 0x11, 0x00, 0x54))):
        got = q(s, a1, f); ok(got == want, "%s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    s.run_for(0.3)
    fm = tuple(u32s(s, n) for n in ("rad_fmt_mode", "rad_fmt_inv"))
    ok(fm == (1, 1), "application: mode %d inverted %d" % fm, bad)
    clean(s, bad)
    return bad


@test
def t_stock_meters():
    """20261223v04: 15 13 ALC = 0000 in receive (0000..0120 while keyed), 15 16 Id (0000..0241 = 0..4 A) answered with 2 BCD bytes, 1A 05 0116
    USB MOD level 0128 (txusbmod 50 %), set 0255 -> txusbmod=100 (RAM), 23 01 GPS select 00, 23 01 03 (Manual) FA"""
    s, p, a1 = session(); bad = []
    for f, want in ((civ(0x15, 0x13), ans(0x15, 0x13, 0x00, 0x00)), (civ(0x1A, 0x05, 0x01, 0x16), ans(0x1A, 0x05, 0x01, 0x16, 0x01, 0x28)),
                    (civ(0x1A, 0x05, 0x01, 0x16, 0x02, 0x55), FB), (civ(0x23, 0x01), ans(0x23, 0x01, 0x00)), (civ(0x23, 0x01, 0x03), FA)):
        got = q(s, a1, f); ok(got == want, "%s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    r = q(s, a1, civ(0x15, 0x16)); ok(len(r) == 9 and r[4:6] == b"\x15\x16" and int(r[6:8].hex()) <= 241, "15 16 Id: %s" % r.hex(), bad)
    ok(akey(s, p, "txusbmod") == "txusbmod=100", "txusbmod %s" % akey(s, p, "txusbmod"), bad)
    clean(s, bad)
    return bad


@test
def t_dg_cmds():
    """20261223v04 decodes extension (7F 10..13, docs/CIV.md 6.4) with no decoder running: 7F 10 status = state 00, mode 00, sub 00, newest
    and oldest 00000000, 00 held, IQ lost 00000000, "off     "; 7F 11 / 7F 12 <since 00000000> <max 01> = only the end frame (count 00,
    newest 0, oldest 0); max 00 / 17 / a short request FA; 7F 13 RDS = not decoding, PI "----", PS and RT spaces; 7F 14 (APRS) FA;
    key civdgpush default 0"""
    s, p, a1 = session(); bad = []
    gold = [(civ(0x7F, 0x10), ans(0x7F, 0x10, 0x00, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0, 0, 0, 0, *b"off     ")),
            (civ(0x7F, 0x11, 0, 0, 0, 0, 0x01), ans(0x7F, 0x11, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0)),
            (civ(0x7F, 0x12, 0, 0, 0, 0, 0x01), ans(0x7F, 0x12, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0)),
            (civ(0x7F, 0x11, 0, 0, 0, 0, 0x00), FA), (civ(0x7F, 0x11, 0, 0, 0, 0, 0x17), FA), (civ(0x7F, 0x11, 0, 0, 0, 0), FA),
            (civ(0x7F, 0x13), ans(0x7F, 0x13, 0x00, 0x00, *b"----", *(b" " * 72))), (civ(0x7F, 0x14), FA)]
    for f, want in gold:
        got = q(s, a1, f); ok(got == want, "%s -> %s want %s" % (f.hex(), got.hex(), want.hex()), bad)
    ok(akey(s, p, "civdgpush") == "civdgpush=0", "civdgpush %s" % akey(s, p, "civdgpush"), bad)
    clean(s, bad)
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
        print("%s fw-civ/%-22s %s" % ("PASS" if not bad else "FAIL", k, json.dumps({"bad": bad, "secs": round(time.time() - t0, 1)})[:2000]), flush=True)
    print("TOTAL fw-civ: %d/%d passed" % (n, len(names)))
    sys.exit(0 if n == len(names) else 1)
