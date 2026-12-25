#!/usr/bin/env python3
"""Emulation tests of the FM features of GitHub issue #8 (20261225, docs/FM_REPEATERS.md): suite `fw-fm`.

    scripts/dk.sh test python3 emu/fw/test_fw_fm.py [test ...]        (FW_FWM / FW_BUILD: another image)

Duplex (rtcore/vfo.c keys duplex / duprev, app/fmrep.c MENU > Receiver > FM / repeater / memories, CI-V 0F 10..12 / 0C / 0D): the transmit
frequency the transmitter keys on (the sub-CPU's hold, the IF-DSP's word 13), reverse, FM only, the TX guards on the TX frequency.
FM noise squelch (rx.c fmsql) on the receiver model's noise word. Tone scan (fmrep.c) on the IF-DSP's class-A "heard" bit. Memory channels
(rtcore/memch.c): CI-V 08 / 09 / 0A / 0B / 1A 00, the recall in the application, \\OPEN705\\MEMORY.CSV (CHIRP columns) read and written.
Rig: the receiver rig (rxrig) or the transmit rig (test_fw_tx), the CI-V port of fw-civ (test_fw_civ.session / q)."""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb
import fwrig as F
import rxrig
import test_fw_civ as V
import testlib
from svcemu import SDCard

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
civ, ans, q, FB, FA = V.civ, V.ans, V.q, V.FB, V.FA
FM = 5


def i32(s, n, off=0): return struct.unpack("<i", s.m.mem(s.syms[n] + off, 4))[0]
def rkey(s, p, k): return V.akey(s, p, k)
def vfo(s, p):
    """SETTINGS_GET vfo: (tx_hz, rx_hz)"""
    v = rkey(s, p, "vfo").split("=")[1].split(",")
    return int(v[4]), int(v[5])
def tune(s, p, hz, mode=FM, fil=1):
    p.call(F.SET_FREQ, F.freq(hz)); p.call(F.SET_MODE, F.mode(mode, fil)); s.run_for(0.4)
def ch_bytes(n): return bytes([int("%02d" % (n // 100), 16), int("%02d" % (n % 100), 16)])
def body(hz, mode=0x05, fil=1, data=0, dup=1, tm=1, rt=885, ct=885, pol=0, dcs=(0, 0x23), ofs_100hz=6000):
    """the RG's bytes 6 .. 52 of a memory (47)"""
    t3 = lambda d: bytes([0, int("%02d" % (d // 100), 16), int("%02d" % (d % 100), 16)])
    o = V.bcd5(hz) + bytes([mode, fil, data, dup << 4 | tm, 0]) + t3(rt) + t3(ct) + bytes([pol << 4 | pol, dcs[0], dcs[1], 0])
    o += bytes(int("%02d" % (ofs_100hz // 100 ** i % 100), 16) for i in range(3))
    return o + b" " * 24
def csv_card(text):
    return SDCard(testlib.mk_sd({"OPEN705/MEMORY.CSV": text.encode()}, size_mb=64))
def card_file(s, path):
    try: return testlib.sd_read(s.card.img, path)
    except Exception: return None
def fsess(tx=False):
    """V.session + 2.5 s: the application asks its FM keys 1.5 s after its start and sends duplex / duprev / fmsql 0.5 s later (fmrep.c
    fmr_poll) - a test's own RT-core key before that would be overwritten by the application's first send"""
    s, p, a1 = V.session(tx=tx); s.run_for(2.5)
    return s, p, a1
def session(card=None):
    """the receiver rig with the USB CI-V port of fw-civ (V.session), on a card of our own (csv_card) or the rig's empty one"""
    from usbmodel.host import Host, CdcPort
    s = rxrig.session(**({} if card is None else {"card": card})); p = F.Port(s); p.call(F.HELLO, F.hello(0x0004))
    s.h = Host(s.m); s.h.enumerate(); a1 = CdcPort(s.h); a1.open(); s.run_for(2.5)
    return s, p, a1
def drain(s, a1, t=1.0):
    """read away what the CI-V port sent by itself (transceive frames 00 / 01 after a change the application made)"""
    t_end = s.m.t() + t
    s.h.pump(lambda: s.m.t() >= t_end, insns=4_000_000_000, chunk=2000)
    while a1.poll_in(): pass
    out = bytes(a1.rxbuf); a1.rxbuf.clear()
    return out
def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok("FAULT" not in s.ram_log(), "fault in the log", bad)


@test
def t_duplex_rt():
    """RT-core keys: 145.000 MHz FM, duplex=-600000 -> vfo TX 144.400, RX 145.000 (word 13 1450000); duprev=1 -> TX 145.000, the receiver on
    the input 144.400 (word 13 1444000); USB -> duplex not applied (TX = RX = the dial); duplex=+7600000 read back; malformed values refused;
    console `vfo` has the duplex line"""
    s, p, a1 = fsess(); bad = []
    tune(s, p, 145000000)
    ok(p.call(F.SETTINGS_PUT, F.setting("duplex=-600000"))[0] == F.OK, "duplex=-600000", bad)
    s.run_for(0.4)
    ok(vfo(s, p) == (144400000, 145000000) and V.w13(s) == 1450000, "DUP-: vfo %s word 13 %d" % (vfo(s, p), V.w13(s)), bad)
    ok(p.call(F.SETTINGS_PUT, F.setting("duprev=1"))[0] == F.OK, "duprev=1", bad)
    s.run_for(0.5)
    ok(vfo(s, p) == (145000000, 144400000) and V.w13(s) == 1444000, "reverse: vfo %s word 13 %d" % (vfo(s, p), V.w13(s)), bad)
    p.call(F.SETTINGS_PUT, F.setting("duprev=0")); s.run_for(0.5)
    ok(V.w13(s) == 1450000, "reverse off: word 13 %d" % V.w13(s), bad)
    p.call(F.SET_MODE, F.mode(1, 2)); s.run_for(0.4)
    ok(vfo(s, p) == (145000000, 145000000), "USB: duplex not applied: %s" % (vfo(s, p),), bad)
    p.call(F.SET_MODE, F.mode(FM, 1)); s.run_for(0.4)
    ok(p.call(F.SETTINGS_PUT, F.setting("duplex=+7600000"))[0] == F.OK and rkey(s, p, "duplex") == "duplex=+7600000", "duplex=+7600000: %s" % rkey(s, p, "duplex"), bad)
    ok(vfo(s, p)[0] == 152600000, "DUP+ 7.6: %s" % (vfo(s, p),), bad)
    for kv in ("duplex=600000", "duplex=-0", "duplex=+100000000", "duplex=-12x", "duprev=2", "duplex="):
        ok(p.call(F.SETTINGS_PUT, F.setting(kv))[0] != F.OK, "%s taken" % kv, bad)
    import test_fw_console as TC
    s.h.open(); s._until("fw> ", 400_000_000, 2000); t = TC.cmd(s, "vfo")
    ok("duplex DUP+ 7600000 Hz" in t, "console vfo: %s" % t[-200:], bad)
    p.call(F.SETTINGS_PUT, F.setting("duplex=0")); s.run_for(0.3)
    ok(vfo(s, p)[0] == 145000000 and rkey(s, p, "duplex") == "duplex=0", "simplex again: %s" % (vfo(s, p),), bad)
    clean(s, bad)
    return bad


@test
def t_duplex_civ():
    """CI-V and the application: 0F reads 00; 0F 11 at 7.074 USB = DUP- with the HF offset 100 kHz (the RT-core's duplex -100000); 145.000 FM
    -> the 144 MHz offset 600 kHz (0C 00 60 00, TX 144.400); 0D 00 50 00 -> 500 kHz, stored as the band's (dupofs144); 0D with a 500 Hz /
    10 MHz digit FA; 0F 12 -> DUP+ (TX 145.500); split on (0F 01) then 0F 11: split off, 0F read 11; 433.500 FM -> 7.6 MHz (0C 00 60 07);
    0F 10 simplex: 0F read 00, duplex=0"""
    s, p, a1 = fsess(); bad = []
    ok(q(s, a1, civ(0x0F)) == ans(0x0F, 0x00), "0F read", bad)
    ok(q(s, a1, civ(0x0F, 0x11)) == FB and q(s, a1, civ(0x0F)) == ans(0x0F, 0x11), "0F 11", bad)
    s.run_for(0.3)
    ok(i32(s, "fmr_dup") == 1 and rkey(s, p, "duplex") == "duplex=-100000", "HF: app dup %d, %s" % (i32(s, "fmr_dup"), rkey(s, p, "duplex")), bad)
    ok(q(s, a1, civ(0x05, *V.bcd5(145000000))) == FB and q(s, a1, civ(0x06, 0x05, 0x01)) == FB, "05 / 06 145.000 FM", bad)
    s.run_for(0.5)
    ok(rkey(s, p, "duplex") == "duplex=-600000" and vfo(s, p)[0] == 144400000, "2 m: %s %s" % (rkey(s, p, "duplex"), vfo(s, p)), bad)
    ok(q(s, a1, civ(0x0C)) == ans(0x0C, 0x00, 0x60, 0x00), "0C 600 kHz", bad)
    ok(q(s, a1, civ(0x0D, 0x00, 0x50, 0x00)) == FB and q(s, a1, civ(0x0C)) == ans(0x0C, 0x00, 0x50, 0x00), "0D 500 kHz", bad)
    s.run_for(0.3)
    ok(rkey(s, p, "duplex") == "duplex=-500000" and i32(s, "fmr_ofs_khz", 8) == 500, "500 kHz: %s, band offset %d" % (rkey(s, p, "duplex"), i32(s, "fmr_ofs_khz", 8)), bad)
    ok(rkey(s, p, "dupofs144") == "dupofs144=500", "stored %s" % rkey(s, p, "dupofs144"), bad)
    for f in (civ(0x0D, 0x05, 0x00, 0x00), civ(0x0D, 0x00, 0x00, 0x10), civ(0x0D, 0x00, 0x50), civ(0x0F, 0x13)): ok(q(s, a1, f) == FA, "%s FA" % f.hex(), bad)
    ok(q(s, a1, civ(0x0F, 0x12)) == FB, "0F 12", bad)
    s.run_for(0.3); ok(vfo(s, p)[0] == 145500000, "DUP+: %s" % (vfo(s, p),), bad)
    ok(q(s, a1, civ(0x0F, 0x01)) == FB and q(s, a1, civ(0x0F)) == ans(0x0F, 0x01), "split on", bad)
    ok(q(s, a1, civ(0x0F, 0x11)) == FB, "0F 11 with split", bad)
    s.run_for(0.4)
    ok(q(s, a1, civ(0x0F)) == ans(0x0F, 0x11) and not V.vfo_bits(s) & 0x02 and vfo(s, p)[0] == 144500000, "split off by DUP-: bits %02x %s" % (V.vfo_bits(s), vfo(s, p)), bad)
    ok(q(s, a1, civ(0x05, *V.bcd5(433500000))) == FB, "05 433.5", bad)
    s.run_for(0.5)
    ok(q(s, a1, civ(0x0C)) == ans(0x0C, 0x00, 0x60, 0x07) and vfo(s, p)[0] == 425900000, "70 cm 7.6 MHz: %s" % (vfo(s, p),), bad)
    ok(q(s, a1, civ(0x0F, 0x10)) == FB and q(s, a1, civ(0x0F)) == ans(0x0F, 0x00), "0F 10", bad)
    s.run_for(0.3); ok(rkey(s, p, "duplex") == "duplex=0" and vfo(s, p)[0] == 433500000, "simplex: %s" % rkey(s, p, "duplex"), bad)
    clean(s, bad)
    return bad


@test
def t_duplex_tx():
    """transmit rig (TX enabled): 145.000 FM, 0F 11 -> keyed at 144.400 (the sub-CPU's hold, word 13 = 1444000 while keyed), the receiver back
    at 145.000; reverse (MENU row) -> keyed at 145.000 while it listens on 144.400; DUP+ -> 145.600; the airband lock judges the TX frequency:
    137.300 FM with DUP- 600 kHz would key at 136.700 = airband (txair 0) -> 1C 00 01 FA, never keyed"""
    import test_fw_tx as T
    s, p, a1 = fsess(True); bad = []
    tune(s, p, 145000000); T.enable(p); s.run_for(0.5)
    def over(want, rx_after, what, fa=False):
        r = q(s, a1, civ(0x1C, 0x00, 0x01), 3.0)
        on = r == FB and T.sctxs(s); hz = V.hold_hz(s); kw13 = V.w13(s)
        q(s, a1, civ(0x1C, 0x00, 0x00), 0.5); s.run_for(0.8)
        if fa: ok(r == FA and not on, "%s: %s keyed %s" % (what, r.hex(), on), bad); return
        ok(on and hz == want and kw13 == want // 100, "%s: keyed %s, hold %s Hz, word 13 %d (want %d) %s" % (what, on, hz, kw13, want, s.ram_log()[-300:] if not on else ""), bad)
        ok(not T.sctxs(s) and V.w13(s) == rx_after // 100, "%s: after the un-key word 13 %d (want %d)" % (what, V.w13(s), rx_after // 100), bad)
    ok(q(s, a1, civ(0x0F, 0x11)) == FB, "0F 11", bad); s.run_for(0.3)
    over(144400000, 145000000, "DUP-")
    s.m.call("fmr_m_put", 2, 1); s.run_for(0.5)                     # MENU > ... > Reverse ON
    ok(V.w13(s) == 1444000, "reverse: listening on %d" % V.w13(s), bad)
    over(145000000, 144400000, "DUP- reverse")
    s.m.call("fmr_m_put", 2, 0); s.run_for(0.3)
    ok(q(s, a1, civ(0x0F, 0x12)) == FB, "0F 12", bad); s.run_for(0.3)
    over(145600000, 145000000, "DUP+")
    ok(q(s, a1, civ(0x0F, 0x11)) == FB and q(s, a1, civ(0x05, *V.bcd5(137300000))) == FB, "137.3 DUP-", bad); s.run_for(0.5)
    ok(vfo(s, p)[0] == 136700000, "TX frequency %s" % (vfo(s, p),), bad)
    over(0, 0, "airband by the duplex", fa=True)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return bad


@test
def t_duplex_pmr():
    """the PMR446 screen is always simplex: DUP- set at 145.000 FM (duplex -600000), the PMR screen shown -> duplex=0 / duprev=0 sent (a
    PMR channel never transmits on a repeater input), back to the home screen -> duplex -600000 again"""
    s, p, a1 = fsess(); bad = []
    ok(q(s, a1, civ(0x05, *V.bcd5(145000000))) == FB and q(s, a1, civ(0x06, 0x05, 0x01)) == FB and q(s, a1, civ(0x0F, 0x11)) == FB, "145.000 FM DUP-", bad)
    s.run_for(0.5); ok(rkey(s, p, "duplex") == "duplex=-600000", "before: %s" % rkey(s, p, "duplex"), bad)
    s.m.call("fmr_m_put", 2, 1); s.run_for(0.3)                     # (Reverse ON too)
    s.m.call("ui_go", 24); s.run_for(0.8)                           # SC_PMR
    ok(s.u32("pmr_on") == 1 and rkey(s, p, "duplex") == "duplex=0" and rkey(s, p, "duprev") == "duprev=0", "PMR: on %d %s %s" % (s.u32("pmr_on"), rkey(s, p, "duplex"), rkey(s, p, "duprev")), bad)
    s.m.call("ui_go", 0); s.run_for(0.8)                            # SC_MAIN
    ok(s.u32("pmr_on") == 0 and rkey(s, p, "duplex") == "duplex=-600000" and rkey(s, p, "duprev") == "duprev=1", "back: %s %s" % (rkey(s, p, "duplex"), rkey(s, p, "duprev")), bad)
    clean(s, bad)
    return bad


@test
def t_noise_sql():
    """FM noise squelch (MENU > ... > FM squelch = noise -> fmsql=1): 145.000 FM, SQL 128, a weak quieting station (-110 dBm: the S-meter
    squelch stays CLOSED) - with fmsql=0 the squelch is closed, with fmsql=1 it opens on the noise word (2); the station gone (noise 81):
    closed; USB with fmsql=1: the S-meter squelch (closed)"""
    s, p, a1 = fsess(); bad = []
    b = s.board
    tune(s, p, 145000000); b.rxm.stations = [(145000000, -110.0)]
    p.call(F.SET_SQL, F.u8(128)); s.run_for(1.0)
    flags = lambda: rxrig.app_state(s)["flags"]
    ok(not flags() & 0x20, "S-meter squelch: closed on the weak station (flags %04x)" % flags(), bad)
    s.m.call("fmr_m_put", 8, 1); s.run_for(1.0)
    ok(rkey(s, p, "fmsql") == "fmsql=1" and rkey(s, p, "fmsqltype") == "fmsqltype=1", "fmsql %s %s" % (rkey(s, p, "fmsql"), rkey(s, p, "fmsqltype")), bad)
    ok(flags() & 0x20 and s.u32("rx_nsql_opens") >= 1, "noise squelch: open on the quieting station (flags %04x)" % flags(), bad)
    b.rxm.stations = []; s.run_for(1.0)
    ok(not flags() & 0x20, "noise 81: closed (flags %04x)" % flags(), bad)
    b.rxm.stations = [(145000000, -110.0)]; s.run_for(1.0)
    ok(flags() & 0x20, "open again (flags %04x)" % flags(), bad)
    p.call(F.SET_MODE, F.mode(1, 2)); b.rxm.stations = [(145001000, -110.0)]; s.run_for(1.0)
    ok(not flags() & 0x20, "USB: the S-meter squelch (flags %04x)" % flags(), bad)
    s.m.call("fmr_m_put", 8, 0); s.run_for(0.5)
    ok(rkey(s, p, "fmsql") == "fmsql=0", "fmsql back %s" % rkey(s, p, "fmsql"), bad)
    clean(s, bad)
    return bad


@test
def t_tone_scan():
    """tone scan (MENU > ... > Tone scan) on a station with 94.8 Hz: the receive tone steps through ICOM's tones (7E 0B words 10 00, 10 01, ...)
    until the IF-DSP's class-A word says heard on 94.8 (index 10 of the IF-DSP's table, word 7E0B100A): FM tone = 94.8 Hz (rad_fmt_ct 10),
    the MENU's receive tone sent again (tone mode OFF: 7E 0B 00 00); no signal (squelch closed): the candidate waits; DTCS mode scans the
    codes (025 found); a second tap stops it"""
    s, p, a1 = fsess(); bad = []
    b = s.board; sh = b.dspfpga.sharc
    tune(s, p, 145000000); b.rxm.stations = [(145000000, -90.0)]; s.run_for(0.5)
    target = [0x7E0B100A]; p0 = sh.poll
    def w7e0b(): return [w for w in b.dspfpga.words if w >> 16 == 0x7E0B]
    def poll():
        if sh.state == "running":
            ws = w7e0b(); heard = bool(ws) and ws[-1] == target[0]
            sh.replies.append(0xA0000100 | (0x200 if heard else 0) | 0x12)
        return p0()
    sh.poll = poll
    n0 = len(w7e0b())
    s.m.call("fmr_m_act", 9)
    s.run_for(0.3); ok(s.u32("fmr_scan") == 1, "scan on", bad)
    t0 = s.m.t()
    s.m.run(until=lambda: not s.u32("fmr_scan") or s.m.t() - t0 > 12.0, chunk=20000, max_seconds=3000)
    s.run_for(0.5)
    ws = w7e0b()[n0:]
    ok(i32(s, "fmr_scan_found") == 10 and i32(s, "rad_fmt_ct") == 10, "found %d, FM tone %d (want 10)" % (i32(s, "fmr_scan_found"), i32(s, "rad_fmt_ct")), bad)
    ok(ws[:3] == [0x7E0B1000, 0x7E0B1001, 0x7E0B1002] and 0x7E0B100A in ws and ws[-1] == 0x7E0B0000, "7E 0B words %s" % [hex(w) for w in ws[:14]], bad)
    ok(rkey(s, p, "fmtone") == "fmtone=948", "stored %s" % rkey(s, p, "fmtone"), bad)
    # no signal: the squelch closed, the candidate waits
    p.call(F.SET_SQL, F.u8(250)); b.rxm.stations = []; s.run_for(1.0)
    s.m.call("fmr_m_act", 9); s.run_for(2.5)
    ok(s.u32("fmr_scan") == 1 and i32(s, "fmr_scan_idx") == 0, "no signal: idx %d" % i32(s, "fmr_scan_idx"), bad)
    s.m.call("fmr_m_act", 9); s.run_for(0.3)
    ok(s.u32("fmr_scan") == 0, "a second tap stops it", bad)
    # DTCS: 025 normal = the 2nd code
    p.call(F.SET_SQL, F.u8(0)); b.rxm.stations = [(145000000, -90.0)]
    ok(q(s, a1, civ(0x16, 0x5D, 0x03)) == FB, "16 5D 03 DTCS", bad)
    target[0] = 0x7E0B2015
    s.m.call("fmr_m_act", 9); t0 = s.m.t()
    s.m.run(until=lambda: not s.u32("fmr_scan") or s.m.t() - t0 > 8.0, chunk=20000, max_seconds=3000)
    ok(i32(s, "fmr_scan_found") == 1 and i32(s, "rad_fmt_dcs") == 1 and rkey(s, p, "fmdcs") == "fmdcs=025", "DTCS found %d %s" % (i32(s, "fmr_scan_found"), rkey(s, p, "fmdcs")), bad)
    clean(s, bad)
    return bad


@test
def t_mem_civ():
    """memory channels over CI-V: 1A 00 0000 0005 blank = FF; write channel 05 (145.775 FM FIL1, DUP- 600 kHz, TONE 88.5, "GB3WR") and read it
    back byte for byte; 08 0005 = select + recall: the application tunes 145.775 FM, DUP- 600 kHz, TONE 88.5 (txtone c885); 05 145.500 + 09 =
    the VFO into channel 05 (its name kept); 0A recalls it; 0B clears it; group 0001 / channel 0100 FA; 2 s after the last change
    \\OPEN705\\MEMORY.CSV holds the channels in CHIRP's columns"""
    s, p, a1 = fsess(); bad = []
    hd = (0x1A, 0x00, 0x00, 0x00) + tuple(ch_bytes(5))
    ok(q(s, a1, civ(*hd)) == ans(*hd, 0xFF), "blank channel", bad)
    data = bytes([0x00]) + body(145775000) + body(145775000) + b"GB3WR".ljust(16, b" ")
    ok(q(s, a1, civ(*hd, *data)) == FB, "1A 00 write", bad)
    got = q(s, a1, civ(*hd))
    ok(got == ans(*hd, *data), "read back %s" % got.hex(), bad)
    ok(rkey(s, p, "mem05") == "mem05=145775000,5,1,1,600000,1,885,885,023,n,GB3WR", "mem05 %s" % rkey(s, p, "mem05"), bad)
    ok(q(s, a1, civ(0x08, 0x00, 0x05)) == FB, "08 0005", bad)
    s.run_for(0.8)
    st = rxrig.app_state(s)
    ok(st["hz"] == 145775000 and st["mode"] == FM and i32(s, "fmr_dup") == 1 and i32(s, "rad_fmt_mode") == 1 and i32(s, "rad_fmt_ct") == 8,
       "recall: %s dup %d tone mode %d tone %d" % (st, i32(s, "fmr_dup"), i32(s, "rad_fmt_mode"), i32(s, "rad_fmt_ct")), bad)
    ok(rkey(s, p, "duplex") == "duplex=-600000" and rkey(s, p, "txtone") == "txtone=c885" and vfo(s, p)[0] == 145175000, "RT-core: %s %s %s" % (rkey(s, p, "duplex"), rkey(s, p, "txtone"), vfo(s, p)), bad)
    ok(q(s, a1, civ(0x05, *V.bcd5(145500000))) == FB and q(s, a1, civ(0x09)) == FB, "05 + 09", bad)
    ok(rkey(s, p, "mem05") == "mem05=145500000,5,1,1,600000,1,885,885,023,n,GB3WR", "09: %s" % rkey(s, p, "mem05"), bad)
    ok(q(s, a1, civ(0x05, *V.bcd5(145000000))) == FB and q(s, a1, civ(0x0A)) == FB, "0A", bad)
    s.run_for(0.6); ok(rxrig.app_state(s)["hz"] == 145500000, "0A recalled %d" % rxrig.app_state(s)["hz"], bad)
    ok(q(s, a1, civ(0x1A, 0x00, 0x00, 0x00, 0x00, 0x07, *data)) == FB, "channel 07", bad)
    s.run_for(2.6)
    f = card_file(s, "OPEN705/MEMORY.CSV") or b""
    ok(f.startswith(b"Location,Name,Frequency,Duplex,Offset,Tone,rToneFreq,cToneFreq,DtcsCode,DtcsPolarity") and b"\r\n5,GB3WR,145.500000,-,0.600000,Tone,88.5,88.5,023,NN," in f
       and b"\r\n7,GB3WR,145.775000,-,0.600000,Tone,88.5,88.5," in f, "MEMORY.CSV %r" % f[:400], bad)
    ok(q(s, a1, civ(0x0B)) == FB and q(s, a1, civ(*hd)) == ans(*hd, 0xFF) and rkey(s, p, "mem05") == "mem05=", "0B clear", bad)
    for fr in (civ(0x1A, 0x00, 0x00, 0x01, 0x00, 0x05), civ(0x1A, 0x00, 0x00, 0x00, 0x01, 0x00), civ(0x08, 0x01, 0x00), civ(0x08, 0xA0, 0x00, 0x01),
               civ(0x1A, 0x00, 0x00, 0x00, 0x00, 0x08, 0x01, *data[1:]), civ(0x1A, 0x00, 0x00, 0x00, 0x00, 0x08, *data[:-3])):
        ok(q(s, a1, fr) == FA, "%s FA" % fr.hex()[:40], bad)
    ok(q(s, a1, civ(0x08)) == FB and q(s, a1, civ(0x08, 0xA0, 0x00, 0x00)) == FB, "08 / 08 A0 0000", bad)
    s.run_for(2.6)
    f = card_file(s, "OPEN705/MEMORY.CSV") or b""
    ok(b"\r\n5," not in f and b"\r\n7,GB3WR" in f, "after the clear %r" % f[-200:], bad)
    clean(s, bad)
    return bad


CSV = ("Location,Name,Frequency,Duplex,Offset,Tone,rToneFreq,cToneFreq,DtcsCode,DtcsPolarity,RxDtcsCode,CrossMode,Mode,TStep,Skip,Power,Comment,URCALL,RPT1CALL,RPT2CALL,DVCODE\r\n"
       "0,GB3WR,145.775000,-,0.600000,Tone,88.5,88.5,023,NN,023,Tone->Tone,FM,12.50,,50W,,,,,\r\n"
       "1,\"SR6, Wroclaw\",439.125000,-,7.600000,TSQL,94.8,94.8,023,NN,023,Tone->Tone,NFM,12.50,,50W,a comment,,,,\r\n"
       "2,DMR RPT,439.500000,-,7.600000,,88.5,88.5,023,NN,023,Tone->Tone,DMR,12.50,,50W,,,,,\r\n"
       "3,BAD,abc,,0,,88.5,88.5,023,NN,023,,FM,5,,,,,,,\r\n"
       "4,DCS RPT,430.050000,+,1.600000,DTCS,88.5,88.5,754,RN,754,,FM,12.50,,,,,,,\r\n"
       ",NOLOC,145.500000,,0.000000,,88.5,88.5,023,NN,023,,FM,12.50,,,,,,,\r\n"
       "150,A VERY LONG NAME FOR A CHANNEL,145.525000,split,145.025000,,88.5,88.5,023,NN,023,,FM,12.50,,,,,,,")


@test
def t_mem_csv():
    """\\OPEN705\\MEMORY.CSV (a CHIRP export) read at start: 0 GB3WR, 1 "SR6 Wroclaw" (quoted, its comma dropped) NFM TSQL 94.8, the DMR line
    skipped, the bad frequency counted bad, 4 DTCS 754 inverted DUP+ 1.6 MHz, the line without a Location and the one at 150 in the first
    free channels (2, 3), split 145.525 / 145.025 = DUP- 500 kHz, the name cut to 16; memstat; memio=save writes it back, memio=load reads the
    same table again; console `mem`"""
    s, p, a1 = session(csv_card(CSV))
    bad = []
    s.run_for(0.5)
    want = {0: "145775000,5,1,1,600000,1,885,885,023,n,GB3WR", 1: "439125000,5,2,1,7600000,2,948,948,023,n,SR6 Wroclaw",
            2: "145500000,5,1,0,0,0,885,885,023,n,NOLOC", 3: "145525000,5,1,1,500000,0,885,885,023,n,A VERY LONG NAME",
            4: "430050000,5,1,2,1600000,3,885,885,754,i,DCS RPT"}
    got = {n: rkey(s, p, "mem%02d" % n).split("=", 1)[1] for n in range(8)}
    for n, w in want.items(): ok(got[n] == w, "mem%02d %r want %r" % (n, got[n], w), bad)
    ok(all(not got[n] for n in (5, 6, 7)), "5..7 empty: %s" % got, bad)
    st = rkey(s, p, "memstat")
    ok(st.startswith("memstat=5,") and "5 channels from MEMORY.CSV, 1 skipped, 1 bad" in st, "memstat %s" % st, bad)
    ok(p.call(F.SETTINGS_PUT, F.setting("memio=save"))[0] == F.OK, "memio=save", bad)
    f = card_file(s, "OPEN705/MEMORY.CSV") or b""
    ok(b"\r\n4,DCS RPT,430.050000,+,1.600000,DTCS,88.5,88.5,754,RR,754,Tone->Tone,FM," in f and b"\r\n1,SR6 Wroclaw,439.125000,-,7.600000,TSQL,94.8,94.8,023,NN,023,Tone->Tone,NFM," in f,
       "saved %r" % f[:600], bad)
    ok(p.call(F.SETTINGS_PUT, F.setting("memio=load"))[0] == F.OK, "memio=load", bad)
    got2 = {n: rkey(s, p, "mem%02d" % n).split("=", 1)[1] for n in range(8)}
    ok(got2 == got, "the same table after save + load: %s" % got2, bad)
    ok(rkey(s, p, "memstat").startswith("memstat=5,") and "5 channels from MEMORY.CSV" in rkey(s, p, "memstat"), "memstat %s" % rkey(s, p, "memstat"), bad)
    for kv in ("mem00=1,2,3", "mem00=145000000,5,4,0,0,0,885,885,023,n,X", "mem00=145000000,5,1,0,0,0,886,885,023,n,X", "mem00=300000000,5,1,0,0,0,885,885,023,n,X",
               "mem00=145000000,5,1,0,0,0,885,885,028,n,X", "mem00=145000000,9,1,0,0,0,885,885,023,n,X", "memio=nope"):
        ok(p.call(F.SETTINGS_PUT, F.setting(kv))[0] != F.OK, "%s taken" % kv, bad)
    import test_fw_console as TC
    s.h.open(); s._until("fw> ", 400_000_000, 2000); t = TC.cmd(s, "mem")
    ok("mem: 5 of 100 used" in t and "mem04=430050000,5,1,2,1600000,3,885,885,754,i,DCS RPT" in t, "console mem: %s" % t[-400:], bad)
    clean(s, bad)
    return bad


@test
def t_mem_menu():
    """the application's MENU rows (fmrep.c, called as the MENU does): Store to memory 09 (145.000 FM, DUP+, TSQL 100.0, name "HOME") ->
    the RT-core's mem09; Recall memory 09 from another band tunes it back with its duplex / tones (OK before the row was read:
    done when it comes); Delete memory 09 empties it; band defaults: 433.5 MHz -> 7600 kHz, back on 2 m -> 600 kHz"""
    s, p, a1 = fsess(); bad = []
    ok(q(s, a1, civ(0x05, *V.bcd5(145000000))) == FB and q(s, a1, civ(0x06, 0x05, 0x01)) == FB, "145.000 FM", bad); s.run_for(0.4)   # (CI-V only: an aux-port SET_FREQ would hold the lease)
    ok(q(s, a1, civ(0x0F, 0x12)) == FB and q(s, a1, civ(0x16, 0x5D, 0x02)) == FB and q(s, a1, civ(0x1B, 0x01, 0x00, 0x10, 0x00)) == FB, "DUP+, TSQL 100.0", bad)
    s.m.uc.mem_write(s.syms["fmr_name"], b"HOME\0")                 # (MENU > ... > Name for Store, typed)
    s.m.call("fmr_m_ok", 11, 9); s.run_for(0.5)
    ok(rkey(s, p, "mem09") == "mem09=145000000,5,1,2,600000,2,1000,1000,023,n,HOME", "store: %s" % rkey(s, p, "mem09"), bad)
    ok(q(s, a1, civ(0x05, *V.bcd5(7074000))) == FB and q(s, a1, civ(0x06, 0x01, 0x02)) == FB, "7.074 USB", bad); s.run_for(0.5)
    ok(i32(s, "fmr_cur_hz") == 100000, "HF offset %d" % i32(s, "fmr_cur_hz"), bad)
    s.m.call("fmr_m_ok", 10, 9); s.run_for(0.8)
    st = rxrig.app_state(s)
    ok(st["hz"] == 145000000 and st["mode"] == FM and rkey(s, p, "duplex") == "duplex=+600000" and rkey(s, p, "rxtone") == "rxtone=c1000", "recall: %s %s %s" % (st, rkey(s, p, "duplex"), rkey(s, p, "rxtone")), bad)
    s.m.call("fmr_m_ok", 12, 9); s.run_for(0.5)
    ok(rkey(s, p, "mem09") == "mem09=", "delete: %s" % rkey(s, p, "mem09"), bad)
    drain(s, a1)                                                    # (the recall's CI-V transceive frames 00 / 01 read away first)
    r = q(s, a1, civ(0x05, *V.bcd5(433500000))); r += drain(s, a1, 0.3) if r != FB else b""   # (the band change may send its mode as a transceive frame first)
    ok(FB in r, "433.5: %s" % r.hex(), bad); s.run_for(0.5)
    ok(i32(s, "fmr_cur_hz") == 7600000 and rkey(s, p, "duplex") == "duplex=+7600000", "70 cm: %d %s" % (i32(s, "fmr_cur_hz"), rkey(s, p, "duplex")), bad)
    ok(q(s, a1, civ(0x05, *V.bcd5(145200000))) == FB, "145.2", bad); s.run_for(0.5)
    ok(i32(s, "fmr_cur_hz") == 600000, "2 m: %d" % i32(s, "fmr_cur_hz"), bad)
    clean(s, bad)
    return bad


@test
def t_menu_ui():
    """MENU > Receiver: its last row (40th, page 8; 38th until the CESSB rows, 20261225 issue 12) "FM / repeater / memories" opens the group (G_FMR = 19; rows Duplex, Offset now (kHz),
    Reverse ...); EXIT from it = MENU > Receiver (group 2)"""
    import uirig as U
    s = U.session(); bad = []
    U.open_menu_item(s, 2, 39)
    rs = U.rows(s)
    ok(s.u32("set_grp") == 19 and any(r.startswith("Duplex") for r in rs) and any("Offset now" in r for r in rs), "FM group: %d rows %s" % (s.u32("set_grp"), rs), bad)
    U.key(s, U.K_EXIT)
    ok(s.u32("set_grp") == 2, "back to Receiver: group %d" % s.u32("set_grp"), bad)
    U.sane(s, bad)
    return bad


def main():
    import json, time
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: bad = TESTS[n]()
        except Exception as e:
            import traceback
            bad = ["exception %r" % (e,), traceback.format_exc()[-1500:]]
        res[n] = dict(passed=not bad, bad=bad[:6], secs=round(time.time() - t0, 1))
        print("%s fw-fm/%-20s %s" % ("PASS" if not bad else "FAIL", n, "" if not bad else json.dumps(res[n])), flush=True)
    print("TOTAL fw-fm: %d/%d passed" % (sum(1 for r in res.values() if r["passed"]), len(res)))


if __name__ == "__main__":
    main()
