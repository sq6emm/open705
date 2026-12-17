#!/usr/bin/env python3
"""Emulation tests of the transition RECEIVE -> TRANSMIT -> RECEIVE of the diagnostic firmware: `tx on` while the
IF-DSP module's receiver (`ifdsp on ...`, main/diag/m_ifdsp.c) and / or the receive RF path (`band ...`, main/diag/rf_path.c)
are active, and every way off returning to the receive state that was active before (main/diag/M_TX.md section 14).

    DK_PREFIX=o705rxtx scripts/dk.sh test python3 emu/diag/test_m_rxtx.py [test ...]

Rig: the three model sets of the existing suites on ONE board:
  receiver    test_m_ifdsp: dsprig in its QEMU-like configuration (the real programs' handshakes) + RxModel (what a
              receiver behind the command words reports: S-meter for the stations in the pass-band) + MSharc
  transmit    test_m_tx: TxBus (RF/PA bus as the parts see it, relays coil by coil), Pa (the conditions of the QEMU
              machine's PA model), expected frames / D/A values from the stock tables and the stock traces
  sub-CPU     either test_m_tx.TxSub = the model of ICOM's sub firmware (TXS rule measured on ICOM's real image),
              or the REAL open sub firmware 2.00 in co-simulation (emu/diag/subemu, main/diag/sub_diag_image.bin)
With the model of ICOM's sub firmware nothing gives the FPGA its tuning word in receive (m_ifdsp does not enter ICOM's
operate mode), so RxModel is told to hear the dial frequency all the same (`need_word = False`); with the open
firmware the receiver hears a station only if the sub-CPU clocked the matching tuning word to the FPGA and, from
25 MHz up, the LMX2571 is locked - before AND after transmit.
Expectations are independent of the firmware's tables: test_m_tx's stock references, and for the IF-DSP the stock
default block (boot trace) + the stock adjust-mode words (test_m_tx.DSP_RX_SET / DSP_KEY)."""
import json, os, re, struct, sys, time
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig
from rig import Session, ROOT, PIN
import test_m_tx as tt
import test_m_ifdsp as ti

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tt.ok
ARM = tt.ARM


# ------------------------------------------------------------------ rig
class RxM(ti.RxModel):
    need_word = True
    def tuned(self):
        f = self.dial(); sub = self.b.sub
        if not self.need_word: return f
        fp = sub.fp_words() if callable(getattr(sub, "fp_words", None)) else getattr(sub, "fp_words", [])
        want = f if f < 25000000 else f % 1000000 + 25162000
        if not fp or fp[-1] != want: return None
        if f >= 25000000 and hasattr(sub, "pll_locked") and not sub.pll_locked(): return None
        return f


def fe_db(b):
    """gain of the pre-amplifier that the chains switch in, as the stock gain bytes of word 27 imply it (the byte is lowered
    by exactly that much: HF 4A -> 37, VHF 72 -> 37 = 6.3 dB, UHF 68 -> 41 = 4.1 dB; the shared emulator's V/UHF
    stage gains differ from these by its calibration offsets only)"""
    import math
    rf, pa = b.rfbus.rf_out(), b.rfbus.pa_out()
    if rf[0] & 0x80: return 20 * math.log10(0x4A / 0x37)
    if pa[0] & 0x10: return 20 * math.log10(0x72 / 0x37)
    if pa[0] & 0x08: return 20 * math.log10(0x68 / 0x41)
    return 0.0

def new(open_sub=False, stations=(), files=None):
    """one session with the receiver models, the transmit models and the chosen sub-CPU. NOT armed. files: an SD card"""
    inner = dsprig.make_setup(qemu=True)
    def models(s):
        inner(s)
        b = s.board; fb = b.dspfpga
        fb.sharc.__class__ = ti.MSharc
        fb.rxm = b.rxm = RxM(s); b.rxm.stations = list(stations); b.rxm.need_word = bool(open_sub)
        b.rxm.fe_db = lambda: fe_db(b)
        tt.setup(s)
        if open_sub: del b.pins[(0, 4)]
    if open_sub:
        sys.path.insert(0, os.path.join(HERE, "subemu"))
        import couple
        setup = couple.setup(couple.diag_image(), also=models)
    else: setup = models
    setup.__module__ = "dsprig"                         # (rig.Session: do not attach dsprig's default board as well)
    kw = {}
    if files is not None:
        import testlib
        from svcemu import SDCard
        kw["card"] = SDCard(testlib.mk_sd(files, size_mb=64))
    s = Session(flags=3, setup=setup, **kw)
    b = s.board; s.fine = False; s.open_sub = open_sub
    if open_sub:
        c = s.couple
        b.ext[(0, 4)] = c.pll_locked
        c.on_gates.append(lambda g: b.rfbus.ev.append((round(b.t(), 6), "TXS", g)))
    return s


def arm(s):
    s.board.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    s.cmd("tx mode carrier")                             # this suite tests the hand-over with the adjust-mode carrier (the receiver's mode: test_m_txmod.py)

def disarm_rig(s): s.board.tx_allowed = False            # the rig's receive-only policy again (the firmware stays armed)

def lines(t): return [l.strip() for l in t.replace("\r", "").split("\n") if l.strip() and not l.startswith("=DONE")]

def rx_words(s):
    """the receive state on the wire: the latest command word of every opcode the IF-DSP got (20 / 21 = one slot: the
    filter word sent last)"""
    d = {}
    for w in s.board.dspfpga.words:
        op = w >> 24
        if w in (0x80000000, 0xFFFFFFFF) or op == 0xE0: continue
        d["filter" if op in (0x20, 0x21) else op] = w
    if 0x00 in d and not d[0x00] & 0x800000: d[0x00] &= ~0x200       # bit 9 is set only in the first word 00 after a DSP start (stock trace 00400306)
    return d

def boots(s): return sum(1 for e in s.board.dspfpga.trace if "reset released" in str(e[1]) and e[0] == "sharc")

def gates(s): return s.board.sub.gates()

def snap(s):
    """the receive state: on the wire (IF-DSP words, RF / PA chain outputs, relays, pins, D/A, sub-CPU, rails) and as
    the firmware reports it (`ifdsp status`, `ifdsp smeter`, `rfpath`)"""
    b = s.board; bus = b.rfbus; g = b.gpio
    st = s.cmd("ifdsp status"); sm = s.cmd("ifdsp smeter"); rp = s.cmd("rfpath")
    m = re.search(r"S-meter raw (\d+) scale (\d+) = (\S+?),.*AF gate (\w+)", sm)
    d = dict(words=rx_words(s),
             status=[re.sub(r"\d+ words sent", "N words sent", l) for l in lines(st) if l.startswith("ifdsp:") and "S-meter" not in l],
             smeter=m.groups() if m else lines(sm)[-1:],
             rfpath=[l for l in lines(rp) if not l.startswith("rfpath")],
             rf=bus.rf_out().hex(), pa=bus.pa_out().hex(), relay=dict(bus.relay), filters=bus.filters(),
             pins={n: g.driven(*PIN[n]) for n in ("RXS", "VRXS", "URXS", "RESL", "DMSTB", "DPSTB", "SCTXS", "TRAS")},
             dac={k: {c: v for c, v in x.items() if v} for k, x in bus.dac.items()},
             pwrs=b.pwrs_on, cycles=b.pwrs_cycles, sharc=b.dspfpga.sharc.state, boots=boots(s), refs=s.u32("pwrs_refs"),
             sub_mode=b.sub.mode, gates=gates(s), mw=b.pa.mw(), tx=s.u32("mtx_state"))
    if s.open_sub:
        c = s.couple
        d["fpga_word"] = c.fp_words()[-1] if c.fp_words() else None
        d["pll"] = c.pll_locked()
    return d

def same(a, b, what, bad):
    """b = the state after transmit must be the state a before it"""
    for k in a:
        if a[k] == b.get(k): continue
        if k == "words":
            diff = {("%02x" % o if isinstance(o, int) else o): ("%08x" % (a[k].get(o) or 0), "%08x" % (b[k].get(o) or 0)) for o in set(a[k]) | set(b[k]) if a[k].get(o) != b[k].get(o)}
            bad.append("%s: IF-DSP words differ from before (before, after): %s" % (what, diff))
        else: bad.append("%s: %s was %r before transmit, is %r" % (what, k, a[k], b.get(k)))

def tx_block(hz):
    """the latest word per opcode the IF-DSP holds while the STOCK firmware's adjust mode keys its RTTY carrier: the
    stock default block (boot trace), the stock receive set-up of the adjust mode and the key words"""
    d = {}
    for w in ti.stock_trace()[:27]: d[w >> 24] = w
    for w in tt.DSP_RX_SET(hz): d[w >> 24] = w
    d[0x00] = tt.DSP_KEY[-1]
    d["filter"] = d.pop(0x21); d.pop(0x20, None)
    return d

def rx_on(s, hz, mode, band, extra=()):
    t = s.cmd("ifdsp on %d %s" % (hz, mode)) if hz else ""
    if band: t += s.cmd("band %s" % band)
    for e in extra: t += s.cmd(e)
    return t

def check_tx(s, hz, pct, bad, tag, t, n, nf, before, rx=True, path=True):
    """`tx on` was typed with the receiver / the receive path active: transmitting, with the stock transmit frames, D/A
    values, sub-CPU frames and IF-DSP words; nothing was rebooted, reset or power-cycled on the way"""
    b = s.board; bus = b.rfbus
    i, bt = tt.band_of(hz)
    rxf, prx = tt.exp_frames(bt, 0); txf, ptx = tt.exp_frames(bt, 1)
    E = tt.exp_dac(hz, pct, vd=s.board.sub.vdl); R = tt.exp_dac(hz, pct, vd=s.board.sub.vdl, tx=False)   # (co-simulation: 7.1 V on VDL - the stock supply limit applies)
    hf, htx = bool(bt[9] & 0x10), bool(bt[9] & 0x08)
    ok("tx: ON" in t, "%s: tx on did not report ON: %r" % (tag, t[-300:]), bad)
    if "tx: ON" not in t: return False
    ev = bus.since(n)
    if path:
        ok(("RESL", 0) not in ev and ("RESL", 1) not in ev, "%s: RESL was cycled although the receive path had the outputs enabled: %s" % (tag, [e for e in ev if e[0] == "RESL"]), bad)
        ok(("PA", "025555") not in ev, "%s: the all-relay reset frame was sent although the relays were set for the band" % tag, bad)
    # key-up, from the T/R switch on: the stock order and the stock frames
    k = ev.index(("RXS", 0)) if ("RXS", 0) in ev else len(ev)
    exp = [("RXS", 0)] + ([("VRXS", 0)] if bt[9] & 2 else []) + ([("URXS", 0)] if bt[9] & 1 else [])
    exp += [("RF", txf.hex())]
    if htx: exp += [("PA", bytes([ptx, 2, 0]).hex())]
    elif ptx != before_pa0(before, prx): exp += [("PA", bytes([ptx, 0, 0]).hex())]
    if R["vut1"] != 255: exp += [("DP", (3, 255))]
    if R["vut2"] != 255: exp += [("DP", (4, 255))]
    if E["driv"]: exp += [("DM", (2, E["driv"]))]
    if E["fidv"]: exp += [("DP", (1, E["fidv"]))]
    if E["didv"]: exp += [("DP", (2, E["didv"]))]
    exp += [("SCTXS", 1), ("TXS", "TXS VTXS" if bt[4] == 1 else "TXS UTXS" if bt[4] == 2 else "TXS")]
    if htx: exp += [("PA", bytes([ptx, 0, 0]).hex())]
    ok(ev[k:] == exp, "%s: key-up on the bus: %s, stock order asks %s" % (tag, ev[k:], exp), bad)
    # what the chains, the D/A converters and the relays hold now = the stock transmit state of the band
    d = bus.dac
    ok(bus.rf_out() == txf and bus.pa_out() == bytes([ptx, 0, 0]), "%s: chains hold RF %s PA %s, stock transmit %s / %02x0000" % (tag, bus.rf_out().hex(), bus.pa_out().hex(), txf.hex(), ptx), bad)
    got = (d["DMSTB"].get(1, 0), d["DMSTB"].get(2, 0), d["DMSTB"].get(3, 0), d["DPSTB"].get(1, 0), d["DPSTB"].get(2, 0), d["DPSTB"].get(3, 0), d["DPSTB"].get(4, 0), d["DPSTB"].get(5, 0))
    want = (E["pocv"], E["driv"], E["iccv"], E["fidv"], E["didv"], 255, 255, E["trapv"])
    ok(got == want, "%s: D/A POCV DRIV ICCV FIDV DIDV VUT1V VUT2V TRAPV %s, stock %s" % (tag, got, want), bad)
    for c in ("DM", "DP"):
        w = [v for kind, v in ev if kind == c]
        ok(w[:3] == [(9, 0), (12, 255), (15, 255)], "%s: BH2226 set-up words of %s: %s" % (tag, c, w[:4]), bad)
    lpf = bt[8]
    ok(bus.relay["HF_VU"] == int(hf) and bus.relay["HTX"] == int(htx) and [l for l in tt.LPF_HI if bus.relay[l]] == (["L%d" % lpf.bit_length()] if lpf else []),
       "%s: relays %s" % (tag, bus.relay), bad)
    why = b.pa.why()
    ok(not why and b.pa.mw() > 0, "%s: PA model gives no RF: %s" % (tag, why), bad)
    # sub-CPU
    if not s.open_sub:
        fr = tt.sub_frames(s, nf); want = [tt.F_A1, tt.f_pll(hz), tt.f_freq(hz, 0), tt.f_freq(hz, 1), tt.F_LED]
        ok(fr == want, "%s: sub-CPU frames %s, stock %s" % (tag, fr, want), bad)
    ok(gates(s) == ("TXS VTXS" if bt[4] == 1 else "TXS UTXS" if bt[4] == 2 else "TXS"), "%s: sub-CPU gates %r" % (tag, gates(s)), bad)
    # IF-DSP: the block of the stock adjust-mode carrier, reached WITHOUT a boot
    have = rx_words(s); T = tx_block(hz)
    diff = {("%02x" % o if isinstance(o, int) else o): ("%08x" % (have.get(o) or 0), "%08x" % T[o]) for o in T if have.get(o) != T[o]}
    ok(not diff, "%s: IF-DSP words while transmitting differ from the stock adjust-mode carrier (have, stock): %s" % (tag, diff), bad)
    w = ti.wire(s)
    ok(w[-2:] == tt.DSP_KEY, "%s: last IF-DSP words %s, stock key words %s" % (tag, ti.hx(w[-3:]), ti.hx(tt.DSP_KEY)), bad)
    if rx:
        ok(boots(s) == before["boots"] and b.pwrs_cycles == before["cycles"] and b.dspfpga.sharc.state == "running",
           "%s: the IF-DSP was rebooted / the rails cycled for transmit (boots %d -> %d, rail cycles %d -> %d)" % (tag, before["boots"], boots(s), before["cycles"], b.pwrs_cycles), bad)
    st = tt.status(s)
    ok(st.get("state") == "ON" and st.get("f") == str(hz) and st.get("POCV") == str(E["pocv"]) and st.get("DRIV") == str(E["driv"]), "%s: tx status %s" % (tag, st.get("lines")), bad)
    return True

def before_pa0(before, prx): return bytes.fromhex(before["pa"])[0] if before["pins"]["RESL"] == 1 else prx

def check_unkey(s, hz, pct, bad, tag, n2, before, path=True, sub_first=False):
    """the way down on the bus: the stock un-key order, then the receive state again - RESL stays high, no all-reset"""
    bus = s.board.rfbus
    i, bt = tt.band_of(hz)
    rxf, prx = tt.exp_frames(bt, 0); txf, ptx = tt.exp_frames(bt, 1)
    E = tt.exp_dac(hz, pct, vd=s.board.sub.vdl); R = tt.exp_dac(hz, pct, vd=s.board.sub.vdl, tx=False)   # (co-simulation: 7.1 V on VDL - the stock supply limit applies)
    htx = bool(bt[9] & 0x08)
    ev = bus.since(n2)
    if sub_first:                                        # the sub-CPU closed its gate by itself, before the main CPU's way down
        ok(ev[:1] == [("TXS", "")], "%s: the sub-CPU's gate did not close first: %s" % (tag, ev[:2]), bad)
        ev = ev[1:]; i_s = ev.index(("SCTXS", 0)) + 1 if ("SCTXS", 0) in ev else 0
        ev = ev[:i_s] + [("TXS", "")] + ev[i_s:]             # (compared below in the order of the normal way down)
    exp = [("RXS", 1)] + ([("VRXS", 1)] if bt[9] & 2 else []) + ([("URXS", 1)] if bt[9] & 1 else []) + [("SCTXS", 0), ("TXS", ""), ("RF", rxf.hex())]
    if htx: exp += [("PA", bytes([prx, 1, 0]).hex())]
    elif ptx != prx: exp += [("PA", bytes([prx, 0, 0]).hex())]
    if R["vut1"] != 255: exp += [("DP", (3, R["vut1"]))]
    if R["vut2"] != 255: exp += [("DP", (4, R["vut2"]))]
    if E["driv"]: exp += [("DM", (2, 0))]
    if E["fidv"]: exp += [("DP", (1, 0))]
    if E["didv"]: exp += [("DP", (2, 0))]
    if htx: exp += [("PA", bytes([prx, 0, 0]).hex())]
    ok(ev[:len(exp)] == exp, "%s: un-key on the bus %s, stock order asks %s" % (tag, ev[:len(exp) + 1], exp), bad)
    rest = ev[len(exp):]
    if path:
        ok(("RESL", 0) not in ev and ("PA", "025555") not in ev and ("RXS", 0) not in ev, "%s: the receive path was shut down / reset after transmit: %s" % (tag, rest), bad)
    # (after the zero words the receive path puts its own values back: VUT1V / VUT2V / TRAPV on IC131 - rf_path.c rfp_resume)
    ok(all(v[1] == 0 or (k == "DP" and v[0] in (3, 4, 5)) for k, v in rest if k in ("DM", "DP")), "%s: non-zero D/A word after un-key: %s" % (tag, rest), bad)
    if path and bus.pa_latch[0] & 0xE0:
        d = bus.dac["DPSTB"]; want = tt.STOCK_TRACE.get(hz, {}).get("vut_rx")
        if want: ok((d.get(3), d.get(4)) == tuple(want), "%s: VUT1V / VUT2V after transmit %s, stock receive trace %s" % (tag, (d.get(3), d.get(4)), want), bad)
    ok(bus.relay["HTX"] == 0, "%s: HTX relay left in transmit" % tag, bad)


def cycle(s, hz, pct, bad, tag, before, off="tx off", rx=True, path=True, sub_first=False):
    """tx on (stock transmit state) ... one way off ... the receive state of `before` again"""
    b = s.board
    n = len(b.rfbus.ev); nf = len(b.sub.tx_frames) if not s.open_sub else 0
    t = s.cmd("tx power %d" % pct) + s.cmd("tx on")
    if not check_tx(s, hz, pct, bad, tag, t, n, nf, before, rx=rx, path=path): return t
    n2 = len(b.rfbus.ev)
    if callable(off): t2 = off()
    else: t2 = s.cmd(off)
    ok("tx: OFF (" in t2, "%s: no `tx: OFF (...)` line: %r" % (tag, t2[-300:]), bad)
    check_unkey(s, hz, pct, bad, tag, n2, before, path=path, sub_first=sub_first)
    return t + t2


CASES = {"hf": dict(hz=14100000, mode="usb", band="14.1", stations=((14101000, -73.0),), extra=("preamp 1", "audio vol 100")),
         "vhf": dict(hz=145000000, mode="fm", band="145.0", stations=((145000000, -73.0),), extra=("ifdsp sql 30",))}

def full(open_sub, case, pct=100):
    """receiver on + band set (+ pre-amplifier / volume / squelch), `tx on` -> ON with the stock transmit state,
    `tx off` -> the receive state as before, on the wire and as `ifdsp status` / `ifdsp smeter` / `rfpath` report it;
    twice in a row; then the receiver and the path still obey their own commands under the receive-only rig policy"""
    C = CASES[case]; hz = C["hz"]
    s = new(open_sub=open_sub, stations=C["stations"]); b = s.board; bad = []
    t = rx_on(s, hz, C["mode"], C["band"], C["extra"])
    ok("FAILED" not in t and "not started" not in t, "receive set-up: %r" % t[-300:], bad)
    A = snap(s)
    ok(A["sharc"] == "running" and A["pins"]["RESL"] == 1 and A["pins"]["RXS"] == 1 and A["filters"] == A["rfpath"][-1], "receive state before: %s / %s" % (A["filters"], A["rfpath"][-1:]), bad)
    ok(A["smeter"][2].startswith("S9") and A["smeter"][3] == "open", "receiver before transmit: S-meter %s (a -73 dBm carrier is in the pass-band)" % (A["smeter"],), bad)
    t = s.cmd("tx on")                                   # not armed: refused, nothing moves
    ok("refused" in t and "tx-arm" in t, "tx on unarmed with the receiver on: %r" % t[-200:], bad)
    same(A, snap(s), "after the refused (unarmed) tx on", bad)
    arm(s)
    out = ""
    for k in (1, 2):
        out += cycle(s, hz, pct, bad, "%s #%d" % (case, k), A)
        B = snap(s)
        same(A, B, "%s #%d after tx off" % (case, k), bad)
        if len(bad) > 6: break
    disarm_rig(s)                                        # receive-only policy of the rig from here on
    t = s.cmd("ifdsp freq %d" % (hz + 1000)) + s.cmd("ifdsp freq %d" % hz) + s.cmd("preamp off") + s.cmd("band %s" % C["band"])
    ok("FAILED" not in t and "refused" not in t and "lost" not in t, "receiver / path commands after transmit: %r" % t[-300:], bad)
    sm = s.cmd("ifdsp smeter"); ok("= S9" in sm and "AF gate open" in sm, "S-meter after a retune: %s" % sm[-160:], bad)
    t = s.cmd("ifdsp off") + s.cmd("rfoff")
    s.run_for(0.3)
    ok(not b.pwrs_on and b.dspfpga.sharc.state != "running" and not b.rfbus.resl(), "ifdsp off + rfoff: PWRS %s, DSP %s, RESL %d" % (b.pwrs_on, b.dspfpga.sharc.state, b.rfbus.resl()), bad)
    open(os.path.join(OUT, "m_rxtx_%s_%s.txt" % ("open" if open_sub else "icom", case)), "w").write(out.replace("\r", ""))
    if s.open_sub: ok(not s.couple.faults and not s.couple.unknown, "sub model faults %s, frames outside the policy %s" % (s.couple.faults[:2], [f.hex() for f in s.couple.unknown[:3]]), bad)
    return tt.finish(s, bad)


def own_sources(s, fpga=(0, 0), dsp=(0, 0)):
    """08M: the boot-source records of module m_boot as `fpga load` / `dsp load` leave them (length, crc32) - the receiver
    keeps running on the model's program; only the transmit-pair rule reads them"""
    m = s.m
    m.uc.mem_write(s.syms["mb_fpga_store"] + 4, struct.pack("<II", *fpga))
    m.uc.mem_write(s.syms["mb_dsp_len"], struct.pack("<I", dsp[0])); m.uc.mem_write(s.syms["mb_dsp_crc"], struct.pack("<I", dsp[1]))

@test
def t_own_chain():
    """08M own chain (emulator only): by default `tx on` keys ONLY on an allow-listed TX pair (FPGA OWN18T 618af177 + IF-DSP
    23O dab908f7 from the card; 08V: 23O, 23M and 23K kept), ICOM's images and other pairs refused; from the running receiver without a reload; word 00
    re-sent every 200 ms while keyed (23x drops TX 1 s after the last word 00), none after `tx off`; `tx mindrive on` = the
    lowest power step (DRIV of power 0), no 7E 05 while no IF-DSP reports it; `fpga aa` refused without that capability"""
    C = CASES["hf"]; hz = C["hz"]
    s = new(stations=C["stations"]); b = s.board; bad = []; res = {}
    import test_m_radio as tr                                           # 08Q: the program answers 7E 00 (no bit 15) the silicon way
    tr.hook_words(b.dspfpga, lambda w: b.dspfpga.sharc.queue_id(0xFE4F01AF) if w == 0x7E000000 else None)
    t = rx_on(s, hz, C["mode"], C["band"], C["extra"])
    ok("FAILED" not in t and "not started" not in t, "receive set-up: %r" % t[-300:], bad)
    b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx mode carrier")
    res["chain"] = t = s.cmd("tx chain"); ok("chain own" in t and "not an allow-listed TX pair" in t, "tx chain: %r" % t[-300:], bad)
    res["icom"] = t = s.cmd("tx on")
    ok("not an allow-listed TX pair" in t and "tx: ON" not in t and s.u32("mtx_state") == 0, "ICOM's images keyed: %r" % t[-300:], bad)
    own_sources(s, (386152, 0x618AF177), (110348, 0xB5436660))         # OWN18T + 23F: superseded, no longer a pair
    t = s.cmd("tx on"); ok("not an allow-listed TX pair" in t and "tx: ON" not in t, "OWN18T + 23F keyed: %r" % t[-300:], bad)
    own_sources(s, (386152, 0x618AF177), (110504, 0xEEB42580))         # OWN18T + 23H: superseded (08R)
    t = s.cmd("tx on"); ok("not an allow-listed TX pair" in t and "tx: ON" not in t, "OWN18T + 23H keyed: %r" % t[-300:], bad)
    own_sources(s, (386152, 0x618AF177), (104568, 0xADB9AF12))         # OWN18T + 23J: superseded (08T)
    t = s.cmd("tx on"); ok("not an allow-listed TX pair" in t and "tx: ON" not in t, "OWN18T + 23J keyed: %r" % t[-300:], bad)
    own_sources(s, (370173, 0x047E888D), (106068, 0xDAB908F7))         # OWN18 (TX_EN 0) + 23O: not a pair
    t = s.cmd("tx on"); ok("not an allow-listed TX pair" in t and "tx: ON" not in t, "OWN18 + 23O keyed: %r" % t[-300:], bad)
    own_sources(s, (386152, 0x618AF177), (106068, 0xDAB908F7))         # OWN18T + 23O
    boots0 = boots(s)
    res["on"] = t = s.cmd("tx power 100") + s.cmd("tx on")
    ok("own chain: FPGA OWN18T + IF-DSP 23O" in t and "tx: ON" in t and s.u32("mtx_state") == 2, "own pair: %r" % t[-400:], bad)
    ok(boots(s) == boots0, "the IF-DSP was booted again for transmit", bad)
    key = s.u32("mtx_w00")
    m = len(b.dspfpga.words); s.run_for(1.0)
    w00 = [w for w in b.dspfpga.words[m:] if w >> 24 == 0]
    ok(4 <= len(w00) <= 6 and all(w == key for w in w00) and key & 0x00800000, "refresh in 1 s: %s (key %08x)" % (ti.hx(w00), key), bad)
    t = s.cmd("tx status"); ok("chain=own" in t and "refreshed every 200 ms" in t, "status: %r" % t[-300:], bad)
    t = s.cmd("tx off"); ok("tx: OFF (" in t, "off: %r" % t[-200:], bad)
    m = len(b.dspfpga.words); s.run_for(0.6)
    ok(not [w for w in b.dspfpga.words[m:] if w >> 24 == 0 and w & 0x00800000], "word 00 with bit 23 after tx off", bad)
    t = s.cmd("ifdsp status"); ok("ifdsp: on" in t, "receiver after tx off: %r" % t[-300:], bad)
    # minimum drive
    res["mindrive"] = t = s.cmd("tx mindrive on"); ok("mindrive ON" in t and "no DSP part" in t, "mindrive: %r" % t[-300:], bad)
    m = len(b.dspfpga.words); t = s.cmd("tx on")
    ok("MIN DRIVE: lowest step" in t and "tx: ON" in t, "mindrive tx on: %r" % t[-300:], bad)
    st = tt.status(s); E0 = tt.exp_dac(hz, 0, vd=b.sub.vdl)
    ok(st.get("DRIV") == str(E0["driv"]) and st.get("POCV") == str(E0["pocv"]), "mindrive DRIV / POCV %s / %s, power 0 gives %s / %s" % (st.get("DRIV"), st.get("POCV"), E0["driv"], E0["pocv"]), bad)
    ok(not [w for w in b.dspfpga.words[m:] if w >> 16 == 0x7E05], "7E 05 sent to an IF-DSP that does not report it", bad)
    ok(0x7E000000 in b.dspfpga.words[m:], "08Q: 7E 00 not asked before keying", bad)
    s.cmd("tx off"); s.cmd("tx mindrive off")
    # fpga aa: only with the carrier-level capability (none yet)
    res["aa"] = t = s.cmd("fpga aa aa002000"); ok("REFUSED" in t and "7E 05" in t, "fpga aa: %r" % t[-300:], bad)
    t = s.cmd("fpga aa aa001234"); ok("REFUSED" in t, "fpga aa other word: %r" % t[-200:], bad)
    ok(not [w for w in b.dspfpga.words if w >> 24 == 0xAA], "an AA word reached RSPI3", bad)
    # the stock test path refuses SD sources as before
    s.cmd("tx chain icom"); t = s.cmd("tx on"); ok("boot source is an SD file" in t and "tx: ON" not in t, "tx chain icom with SD sources: %r" % t[-300:], bad)
    s.cmd("tx chain own"); own_sources(s)
    disarm_rig(s); s.cmd("ifdsp off"); s.cmd("rfoff")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 7e" not in e and "opcode 6c" not in e]     # (7E 00: our program's word)
    open(os.path.join(OUT, "m_rxtx_own_chain.txt"), "w").write("\n\n".join("%s:\n%s" % (k, v.replace("\r", "")) for k, v in res.items()))
    return tt.finish(s, bad)


def pair_session(caps=0xFE4F81AF, stations=((14101000, -73.0),)):
    """08Q: the own TX pair loaded from the card for real (`fpga load` / `dsp load`): OWN18T as a model stream with the real
    file's CRC / length, the real 23O program; the SHARC model answers 7E 00 with `caps` the silicon way (queue_id: the answer
    goes out with the next poll), None = it never answers"""
    import test_m_radio as tr, bootrig, zlib
    img = tr.forge(bootrig.make_rbf(18, 386152 - 4), 0x618AF177); assert zlib.crc32(img) == 0x618AF177
    ldr = open(os.path.join(OUT, "ifdsp", "radio", "O705RX23O.LDR"), "rb").read()
    # the pin-level FPGA model (the QEMU-like one cannot take a bitstream from RAM), running the forged OWN18T stream with the
    # behaviour of the model's working design ("icom": user mode, the SHARC link) - the rig has no model of our design that
    # runs the IF-DSP; the SHARC model takes the real 23O stream from RAM
    inner = dsprig.make_setup(qemu=False)
    def models(s):
        inner(s)
        b = s.board; fb = b.dspfpga
        fb.rxm = b.rxm = RxM(s); b.rxm.stations = list(stations); b.rxm.need_word = False
        b.rxm.fe_db = lambda: fe_db(b)
        tt.setup(s)
    models.__module__ = "dsprig"
    import testlib
    from svcemu import SDCard
    s = Session(flags=3, setup=models, card=SDCard(testlib.mk_sd({"DIAG/OWN18T.RBF": img, "DIAG/O705RX23O.LDR": ldr}, size_mb=64)))
    s.fine = False; s.open_sub = False
    b = s.board; sh = b.dspfpga.sharc
    b.dspfpga.fpga.streams["icom"] = bytes(img).lstrip(b"\xff"); sh.need = len(ldr)
    cap = [caps]
    def word(w):
        if w == 0x7E000000 and cap[0] is not None: sh.queue_id(cap[0])
    tr.hook_words(b.dspfpga, word)
    t = s.cmd("fpga load \\DIAG\\OWN18T.RBF") + s.cmd("dsp load \\DIAG\\O705RX23O.LDR")
    return s, cap, t

@test
def t_own_idle():
    """08Q (radio 2026-12-10: `tx on` from idle keyed the RF side with a silent IF-DSP): from idle the own pair is started as a
    receiver exactly as RADIO does (FPGA + SHARC from RAM, identities, 7E 00 polled), asked 7E 00 again, then taken over (one
    boot only); mindrive sends 7E050020 (bit 15 of the caps read at start); word 00 refreshed; `tx off` = everything off again.
    A DSP that does not answer 7E 00 is NOT keyed: no SCTXS, no word 00 with bit 23"""
    s, cap, t = pair_session(); b = s.board; bad = []; res = {"load": t}
    ok("OWN18T" in t and "dsp_trxconv 23O" in t, "loads: %r" % t[-400:], bad)
    b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx mode carrier"); s.cmd("tx freq 14100000"); s.cmd("tx power 0")
    res["md"] = t = s.cmd("tx mindrive on"); ok("mindrive ON" in t, "mindrive: %r" % t[-200:], bad)
    boots0 = boots(s); m = len(b.dspfpga.words)
    res["on"] = t = s.cmd("tx on")
    ok("started as a receiver" in t and "IF-DSP answers (7E 00 caps 81af)" in t and "tx: ON" in t and s.u32("mtx_state") == 2, "tx on from idle: %r" % t[-700:], bad)
    ok("carrier -32 dB" in t, "mindrive DSP part: %r" % t[-300:], bad)
    ok(boots(s) == boots0 + 1, "IF-DSP boots for the transmission: %d (want one, the receiver start)" % (boots(s) - boots0), bad)
    w = [x for x in b.dspfpga.words[m:] if x not in (0x80000000, 0xFFFFFFFF)]
    ok(0x7E050020 in w and 0x00800902 in w and w.index(0x7E050020) < w.index(0x00800902), "7E 05 before the key word: %s" % ti.hx(w[-12:]), bad)
    m = len(b.dspfpga.words); s.run_for(1.0)
    w00 = [x for x in b.dspfpga.words[m:] if x >> 24 == 0]
    ok(4 <= len(w00) <= 6 and all(x & 0x00800000 for x in w00), "refresh: %s" % ti.hx(w00), bad)
    res["off"] = t = s.cmd("tx off")
    ok("tx: OFF (" in t and "is off again" in t, "tx off: %r" % t[-400:], bad)
    ok("7E050000" in ti.hx(b.dspfpga.words[-40:]).upper() or 0x7E050000 in b.dspfpga.words, "7E 05 not set back to 0 dB", bad)
    s.run_for(0.3)
    t = s.cmd("ifdsp status"); ok("receiver is off" in t, "receiver after tx off: %r" % t[-200:], bad)
    ok(not b.pwrs_on, "PWRS still on after tx off", bad)
    # a DSP that does not answer 7E 00: refused, nothing keyed
    cap[0] = None; m = len(b.dspfpga.words); n = len(b.rfbus.ev)
    res["silent"] = t = s.cmd("tx on")
    ok("does not answer" in t and "NOT keyed" in t and "tx: ON" not in t and s.u32("mtx_state") == 0, "silent DSP: %r" % t[-400:], bad)
    ok(not [x for x in b.dspfpga.words[m:] if x >> 24 == 0 and x & 0x00800000], "a key word went to a silent DSP", bad)
    ok(("SCTXS", 1) not in b.rfbus.since(n), "SCTXS raised with a silent DSP", bad)
    s.run_for(0.3); ok(not b.pwrs_on, "PWRS on after the refused start", bad)
    disarm_rig(s)
    open(os.path.join(OUT, "m_rxtx_own_idle.txt"), "w").write("\n\n".join("%s:\n%s" % (k, v.replace("\r", "")) for k, v in res.items()))
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 7e" not in e and "opcode 6c" not in e]     # (7E 00 / 7E 05: our program's words, not ICOM's protocol)
    return tt.finish(s, bad)

@test
def t_own_txerr():
    """08R: 23J ends a transmission by itself when its TX SPORT backs up for 10 ms (TXERR, debug word E0000012 = TXERR << 24 |
    dropped). m_tx asks E0000012 every 200 ms while keyed: TXERR = transmit OFF with the reason said, SCTXS low; `tx peek`
    shows the word"""
    s, cap, t = pair_session(); b = s.board; bad = []; sh = b.dspfpga.sharc
    dbg = [0x00000000]
    base = sh.word
    def word(w):
        if w == 0xE0000012: sh.queue_id(dbg[0])                     # (the model's identity handler would answer "3.00")
        else: base(w)
    sh.word = word
    b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx mode carrier"); s.cmd("tx freq 14100000"); s.cmd("tx power 0"); s.cmd("tx timeout 30")
    t = s.cmd("tx on"); ok("tx: ON" in t, "tx on: %r" % t[-300:], bad)
    s.run_for(0.6); ok(s.u32("mtx_state") == 2, "stopped without TXERR", bad)
    dbg[0] = 0x00000007
    t = s.cmd("tx peek"); ok("E0000012 -> 00000007  TXERR 0, TX words dropped 7" in t, "tx peek: %r" % t[-300:], bad)
    s.run_for(0.4); ok(s.u32("mtx_state") == 2, "stopped without TXERR (dropped words only)", bad)
    dbg[0] = 0x01000009; n = len(b.rfbus.ev)
    s.run_for(0.6)
    t = s.cmd("tx status")
    ok(s.u32("mtx_state") == 0 and "TXERR" in t and "01000009" in t, "TXERR did not end the transmission: %r" % t[-400:], bad)
    ok(("SCTXS", 0) in b.rfbus.since(n), "SCTXS not dropped", bad)
    disarm_rig(s)
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 7e" not in e and "opcode 6c" not in e]
    return tt.finish(s, bad)


@test
def t_own_busy_link():
    """08S (radio, DIAG08R: no RF, `tx peek` "word 00 sent last 00400902"): with the link busy - the DSP posting a 61-word
    scope-like reply block right after 7E050020 and after the first key word - the key words 00800902 / 00800912 are still
    taken, the refresh sends 00800912 (never the receive word 00400902), the panorama is switched off (6C000000) before the
    take-over, and `tx peek` lists every word 00 with its result"""
    s, cap, t = pair_session(); b = s.board; bad = []; sh = b.dspfpga.sharc; fb = b.dspfpga
    t = s.cmd("ifdsp on 14100000 usb"); ok("not started" not in t, "ifdsp on: %r" % t[-300:], bad)
    busy = [False]
    def frame(w):
        if busy[0] and w in (0x7E050020, 0x00800902): sh.replies.extend([0xC0003C00] + [0x11223344] * 60)   # (a frame + pads)
    import test_m_radio as tr
    old = fb.words.cb if hasattr(fb.words, "cb") else None
    def both(w):
        if old: old(w)
        frame(w)
    tr.hook_words(fb, both)
    b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx mode carrier"); s.cmd("tx power 0"); s.cmd("tx timeout 30"); s.cmd("tx mindrive on")
    busy[0] = True; m = len(fb.words)
    t = s.cmd("tx on"); busy[0] = False
    ok("tx: ON" in t and s.u32("mtx_state") == 2, "tx on: %r" % t[-500:], bad)
    w = [x for x in fb.words[m:] if x not in (0x80000000, 0xFFFFFFFF)]
    ok(0x6C000000 in w and w.index(0x6C000000) < (w.index(0x7E050020) if 0x7E050020 in w else len(w)), "panorama not off before the take-over: %s" % ti.hx(w[:20]), bad)
    k2 = [i for i, x in enumerate(w) if x == 0x00800902]; k3 = [i for i, x in enumerate(w) if x == 0x00800912]
    ok(k2 and k3 and k2[0] < k3[0], "key words on the wire: %s" % ti.hx(w[-16:]), bad)
    m2 = len(fb.words); s.run_for(1.0)
    w00 = [x for x in fb.words[m2:] if x >> 24 == 0]
    ok(w00 and all(x == 0x00800912 for x in w00), "refresh words: %s" % ti.hx(w00), bad)
    m3 = len(fb.words); t = s.cmd("tx peek")
    ok("word 00 taken last 00800912, wanted 00800912" in t and "0 NOT taken" in t and "00800902  taken" in t, "tx peek: %r" % t[-900:], bad)
    ok(all(("E00000%02x ->" % k) in t for k in range(0x13, 0x1C)), "08T key-time words missing in tx peek: %r" % t[-1500:], bad)
    w00p = [x for x in fb.words[m3:] if x >> 24 == 0]
    ok(w00p and all(x == 0x00800912 for x in w00p) and s.u32("mtx_state") == 2, "the key during tx peek: %s, state %d" % (ti.hx(w00p), s.u32("mtx_state")), bad)
    t = s.cmd("tx off"); ok("tx: OFF (" in t, "tx off: %r" % t[-200:], bad)
    disarm_rig(s); s.cmd("ifdsp off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 7e" not in e and "opcode 6c" not in e]
    return tt.finish(s, bad)


@test
def t_own_voice():
    """08U: USB on the own pair (23M): 7E 02 00 00 before the key, the stock voice words 00800102 / 58000080 / 00800512, MICBS
    255 (microphone); `tx tone on` = 7E 02 03 00 while keyed (the IF-DSP's 1 kHz test tone), `tx tone off` = 7E 02 00 00; the
    tone is switched off at the un-key; `tx tone on` is refused in carrier mode; `tx peek` lists the 23M words and the codec log"""
    s, cap, t = pair_session(); b = s.board; bad = []; fb = b.dspfpga; res = {}
    t = s.cmd("ifdsp on 14100000 usb"); ok("not started" not in t, "ifdsp on: %r" % t[-300:], bad)
    b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx mode usb"); s.cmd("tx power 0"); s.cmd("tx timeout 30")
    m = len(fb.words)
    res["on"] = t = s.cmd("tx on"); ok("tx: ON" in t and s.u32("mtx_state") == 2, "tx on (usb): %r" % t[-500:], bad)
    w = [x for x in fb.words[m:] if x not in (0x80000000, 0xFFFFFFFF)]
    def at(x): return w.index(x) if x in w else -1
    ok(0 <= at(0x7E020000) < at(0x00800102) < at(0x00800512), "7E020000 / key words: %s" % ti.hx(w[-20:]), bad)
    ok(0x58000080 in w, "word 58 = 58000080 not sent: %s" % ti.hx(w[-20:]), bad)
    ok(b.rfbus.dac["DMSTB"].get(4) == 255, "MICBS %s (want 255)" % b.rfbus.dac["DMSTB"].get(4), bad)
    m = len(fb.words); res["tone"] = t = s.cmd("tx tone on")
    ok("test tone" in t and 0x7E020300 in fb.words[m:] and s.u32("mtx_state") == 2, "tx tone on: %r" % t[-300:], bad)
    m = len(fb.words); res["peek"] = t = s.cmd("tx peek")
    ok(all(("E00000%02x ->" % k) in t for k in list(range(0x1C, 0x23)) + [0x4B, 0x4C, 0x4D]) and "codec log 38" in t and "IC251" in t, "tx peek 23M words: %r" % t[-800:], bad)
    w00p = [x for x in fb.words[m:] if x >> 24 == 0]
    ok(w00p and all(x == 0x00800512 for x in w00p) and s.u32("mtx_state") == 2, "the key during tx peek: %s" % ti.hx(w00p), bad)
    m = len(fb.words); t = s.cmd("tx tone off"); ok("normal TX sources" in t and 0x7E020000 in fb.words[m:], "tx tone off: %r" % t[-200:], bad)
    s.cmd("tx tone on"); m = len(fb.words)
    t = s.cmd("tx off"); ok("tx: OFF (" in t, "tx off: %r" % t[-200:], bad)
    w = [x for x in fb.words[m:] if x not in (0x80000000, 0xFFFFFFFF)]
    ok(0x7E020000 in w, "test tone not switched off at the un-key: %s" % ti.hx(w), bad)
    t = s.cmd("tx tone on"); ok("refused" in t, "tx tone on while not keyed: %r" % t[-200:], bad)
    s.cmd("tx mode carrier"); s.cmd("tx on"); t = s.cmd("tx tone on")
    ok("refused" in t, "tx tone on in carrier mode: %r" % t[-200:], bad)
    s.cmd("tx off")
    disarm_rig(s); s.cmd("ifdsp off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 7e" not in e and "opcode 6c" not in e]
    open(os.path.join(OUT, "m_rxtx_own_voice.txt"), "w").write("\n\n".join("%s:\n%s" % (k, v.replace("\r", "")) for k, v in res.items()))
    return tt.finish(s, bad)


@test
def t_own_takeover():
    """08Q: the receiver running on the own pair (as RADIO / `ifdsp on` leaves it, caps 81af) is taken over by `tx on` with
    no second boot; `tx off` gives it back running"""
    s, cap, t = pair_session(); b = s.board; bad = []
    t = s.cmd("ifdsp on 14100000 usb"); ok("not started" not in t, "ifdsp on: %r" % t[-300:], bad)
    b.tx_allowed = True
    assert "TX ARMED" in s.cmd(ARM)
    s.cmd("tx mode carrier"); s.cmd("tx power 0")
    boots0 = boots(s)
    t = s.cmd("tx on")
    ok("taken over" in t and "IF-DSP answers (7E 00 caps 81af)" in t and "tx: ON" in t and "started as a receiver" not in t, "take-over: %r" % t[-600:], bad)
    ok(boots(s) == boots0, "the IF-DSP was booted again", bad)
    t = s.cmd("tx off"); ok("receiver" in t and "restored" in t, "tx off: %r" % t[-300:], bad)
    t = s.cmd("ifdsp status"); ok("ifdsp: on" in t, "receiver after tx off: %r" % t[-200:], bad)
    disarm_rig(s); s.cmd("ifdsp off")
    b.ifdsp.errors[:] = [e for e in b.ifdsp.errors if "opcode 7e" not in e and "opcode 6c" not in e]     # (7E 00: our program's word, not ICOM's protocol)
    return tt.finish(s, bad)


@test
def t_icom_hf():
    """ICOM's sub firmware (model), 14.100 MHz USB, band 14.1, P.AMP 1, volume 100: receive -> transmit -> receive, twice"""
    return full(False, "hf")

@test
def t_icom_vhf():
    """ICOM's sub firmware (model), 145.000 MHz FM, band 145.0, squelch set: receive -> transmit -> receive, twice"""
    return full(False, "vhf")

@test
def t_open_hf():
    """open sub firmware 2.00 (real image, co-simulation), 14.100 MHz USB: receive -> transmit -> receive, twice; the FPGA
    tuning word is the receiver's again after transmit"""
    return full(True, "hf")

@test
def t_open_vhf():
    """open sub firmware 2.00 (co-simulation), 145.000 MHz FM: receive -> transmit -> receive, twice; LMX2571 locked and the
    FPGA tuning word right again after transmit (the receiver hears its S9 carrier)"""
    return full(True, "vhf")


@test
def t_icom_vhf_unlocked():
    """ICOM's sub firmware (model), 145 MHz FM, and a synthesizer that is NOT locked when transmit ends (with ICOM's sub firmware
    back in mode 2 the diagnostics cannot tune the FPGA / PLL - the documented limit): the transmit module ends on the stock
    unlock rule and the receiver comes back HELD, said by `tx off`'s lines, `ifdsp status` and `ifdsp smeter` (word 01 keeps
    bit 0, level 0) - never a plain "restored / on". When UNLK shows lock again the receiver's poll takes the hold back once
    and the receive state is the one from before transmit"""
    C = CASES["vhf"]; hz = C["hz"]
    s = new(stations=C["stations"]); b = s.board; bad = []
    rx_on(s, hz, C["mode"], C["band"], C["extra"])
    A = snap(s); arm(s)
    ok(A["smeter"][2].startswith("S9") and A["smeter"][3] == "open" and not A["words"][0x01] & 1 and not [l for l in A["status"] if "HELD" in l],
       "receiver before transmit (UNLK locked): S-meter %s word 01 %08x" % (A["smeter"], A["words"][0x01]), bad)
    t = s.cmd("tx power 10") + s.cmd("tx on")
    ok("tx: ON" in t, "tx on: %r" % t[-300:], bad)
    b.pins[(0, 4)] = 0                                   # the synthesizer loses lock and stays unlocked
    s.run_for(1.2)
    t = bytes(s.h.rxbuf).decode(errors="replace")
    ok("tx: OFF (" in t and "PLL unlock" in t, "transmit not ended by the unlock rule: %r" % t[-400:], bad)
    ok("HELD" in t and "not locked" in t and "restored" in t, "the return to receive does not say that the receiver is held: %r" % t[-400:], bad)
    m = ti.mark(s)
    B = snap(s)
    ok(B["words"][0x01] & 1 and B["smeter"][0] == "0" and [l for l in B["status"] if "HELD" in l] and B["tx"] == 0 and B["mw"] == 0,
       "held receiver after transmit: word 01 %08x, S-meter %s, status %s" % (B["words"][0x01], B["smeter"], B["status"][1:2]), bad)
    sm = s.cmd("ifdsp smeter"); ok("HELD" in sm, "smeter of a held receiver: %s" % sm[-200:], bad)
    ok(not [w for w in ti.wire(s, m) if w >> 24 == 0x01 and not w & 1], "the hold was taken back without lock: %s" % ti.hx(ti.wire(s, m)), bad)
    m = ti.mark(s); b.pins[(0, 4)] = 1; s.run_for(0.3)
    w = ti.wire(s, m)
    ok(len(w) == 1 and w[0] >> 24 == 0x01 and not w[0] & 1, "lock again: sent %s, expected word 01 without bit 0, once" % ti.hx(w), bad)
    t = s.cmd("ifdsp smeter"); ok("hold taken back" in t and "HELD" not in t.split("hold taken back")[1], "console after lock: %r" % t[-300:], bad)
    same(A, snap(s), "after the lock came back", bad)
    disarm_rig(s); s.cmd("ifdsp off"); s.cmd("rfoff"); s.run_for(0.2)
    return tt.finish(s, bad)


def auto(open_sub):
    """every automatic way off returns to the receive state: time-out, a protection, another console command, a page
    change; 14.1 MHz USB and (time-out) 145 MHz FM"""
    bad = []
    for case in ("hf", "vhf"):
        C = CASES[case]; hz = C["hz"]
        s = new(open_sub=open_sub, stations=C["stations"]); b = s.board
        rx_on(s, hz, C["mode"], C["band"], C["extra"])
        A = snap(s); arm(s)
        def timeout():
            s.run_for(3.6)
            return bytes(s.h.rxbuf).decode(errors="replace") + s.out[-400:]
        s.cmd("tx timeout 3")
        cycle(s, hz, 10, bad, "%s time-out" % case, A, off=timeout)
        ok("tx: OFF (time-out" in (bytes(s.h.rxbuf).decode(errors="replace") + s.out), "%s: no time-out line" % case, bad)
        same(A, snap(s), "%s after the time-out" % case, bad)
        s.cmd("tx timeout 30")
        if case == "hf":
            def prot():
                if open_sub: s.couple.sub.adc[9] = 2600          # THML 650: the sub-CPU closes its gate at the next keep-alive
                else: b.pa.gamma = 0.6                           # SWR 4: the added reflected-power cut-off
                s.run_for(0.7)
                b.pa.gamma = 0.0
                if open_sub: s.couple.sub.adc[9] = 1200
                s.run_for(0.3)
                return bytes(s.h.rxbuf).decode(errors="replace")
            t = cycle(s, hz, 100, bad, "hf protection", A, off=prot, sub_first=open_sub)
            word = "sub-CPU closed the gate: PA temperature" if open_sub else "reflected"
            ok("tx: OFF (FAULT: " in t and word in t, "protection: %r" % t[-300:], bad)
            same(A, snap(s), "hf after the protection (%s)" % word, bad)
            t = cycle(s, hz, 10, bad, "hf other command", A, off="rfpath")
            ok("tx: OFF (console command" in t, "other console command: %r" % t[-300:], bad)
            same(A, snap(s), "hf after another console command", bad)
            def page():
                s.m.uc.mem_write(s.syms["key_ev_short"], struct.pack("<I", 1)); s.run_for(0.4)
                return bytes(s.h.rxbuf).decode(errors="replace")
            t = cycle(s, hz, 10, bad, "hf page change", A, off=page)
            ok("tx: OFF (page change" in t, "page change: %r" % t[-300:], bad)
            same(A, snap(s), "hf after a page change", bad)
        disarm_rig(s)
        s.cmd("ifdsp off"); s.cmd("rfoff"); s.run_for(0.3)
        if s.open_sub: ok(not s.couple.faults and not s.couple.unknown, "sub model faults %s, frames outside the policy %s" % (s.couple.faults[:2], [f.hex() for f in s.couple.unknown[:3]]), bad)
        tt.finish(s, bad)
        if len(bad) > 6: break
    return bad

@test
def t_icom_auto():
    """ICOM's sub firmware (model): time-out (14.1 and 145 MHz), reflected-power cut-off, another console command and a
    page change all end in the receive state that was active before"""
    return auto(False)

@test
def t_open_auto():
    """open sub firmware 2.00 (co-simulation): time-out (14.1 and 145 MHz), the sub-CPU closing its gate (PA temperature),
    another console command and a page change all end in the receive state that was active before"""
    return auto(True)


@test
def t_start_refused():
    """`tx on` that ends in its own checks (PA thermistor value out of range) while receiver and path are on: nothing of
    receive is touched - RESL stays high, the receiver stays on, state equal to before"""
    C = CASES["hf"]; hz = C["hz"]
    s = new(stations=C["stations"]); b = s.board; bad = []
    rx_on(s, hz, C["mode"], C["band"]); arm(s)
    A = snap(s); n = len(b.rfbus.ev)
    b.sub.thml = 1000
    t = s.cmd("tx on")
    ok("start failed" in t and "thermistor" in t and "tx: ON" not in t, "tx on with a sensor fault: %r" % t[-300:], bad)
    ev = b.rfbus.since(n)
    ok(not ev, "bus events at a refused start: %s" % ev, bad)
    b.sub.thml = type(b.sub).thml
    same(A, snap(s), "after the refused start", bad)
    cycle(s, hz, 100, bad, "after the refused start", A)
    disarm_rig(s); s.cmd("ifdsp off"); s.cmd("rfoff"); s.run_for(0.2)
    tt.is_off(s, bad, "end")
    return tt.finish(s, bad)


@test
def t_path_only():
    """only the receive path is active (`band 14.1`, no receiver): `tx on` takes the bus over, boots the IF-DSP itself as
    from idle, and `tx off` leaves the path as it was and the IF-DSP in reset"""
    s = new(); b = s.board; bad = []; hz = 14100000
    s.cmd("band 14.1"); s.cmd("att on")
    arm(s); s.cmd("tx freq %d" % hz)
    A = snap(s)
    ok(A["sharc"] != "running" and A["pins"]["RESL"] == 1, "set-up: DSP %s RESL %s" % (A["sharc"], A["pins"]["RESL"]), bad)
    cycle(s, hz, 100, bad, "path only", A, rx=False)
    B = snap(s)
    for k in ("words", "boots", "cycles"): A.pop(k); B.pop(k)      # (the transmit module booted the DSP for itself and switched it off again)
    same(A, B, "path only, after tx off", bad)
    disarm_rig(s); s.cmd("rfoff"); s.run_for(0.2)
    tt.is_off(s, bad, "after rfoff")
    return tt.finish(s, bad)


# RX total gain byte of word 27 with the pre-amplifier on: QEMU trace of the stock firmware (adjsweep_rxv_q.log: VHF 27003700 /
# 27007200, UHF 27004100) and the stock default rows of the adjust block (M_IFDSP.md section 4)
STOCK_W27 = {14100000: (0x27004A00, 0x27003700), 145000000: (0x27007200, 0x27003700), 433000000: (0x27006800, 0x27004100)}

@test
def t_preamp_gain():
    """`preamp` of the receive path switches the RF stage AND the IF-DSP's RX total gain (word 27) as stock does: without
    that the S-meter reads the pre-amplifier's gain as signal. Both orders: receiver first, path first; `band` (pre-amplifier
    off again) takes the gain back; the tuned-filter D/A values of the band are those of the stock receive trace"""
    bad = []
    for hz, (off, on) in STOCK_W27.items():
        s = new(); b = s.board; band = "%d.%06d" % (hz // 1000000, hz % 1000000)
        mode = "usb" if hz < 30000000 else "fm"
        rx_on(s, hz, mode, band)
        ok(rx_words(s).get(0x27) == off, "%d: word 27 %08x after ifdsp on + band, stock %08x" % (hz, rx_words(s).get(0x27) or 0, off), bad)
        n = len(b.dspfpga.words)
        t = s.cmd("preamp 1")
        ok(rx_words(s).get(0x27) == on and on in b.dspfpga.words[n:], "%d: word 27 %08x after preamp 1, stock %08x" % (hz, rx_words(s).get(0x27) or 0, on), bad)
        ok("RX total gain" in t, "%d: preamp does not say that the IF-DSP gain followed: %r" % (hz, t[-200:]), bad)
        s.cmd("preamp off")
        ok(rx_words(s).get(0x27) == off, "%d: word 27 %08x after preamp off, stock %08x" % (hz, rx_words(s).get(0x27) or 0, off), bad)
        s.cmd("preamp 1"); s.cmd("band %s" % band)
        ok(rx_words(s).get(0x27) == off, "%d: word 27 %08x after band (pre-amplifier off again), stock %08x" % (hz, rx_words(s).get(0x27) or 0, off), bad)
        want = tt.STOCK_TRACE[hz]["vut_rx"] if hz in tt.STOCK_TRACE and "vut_rx" in tt.STOCK_TRACE[hz] else (255, 255)
        d = b.rfbus.dac["DPSTB"]
        ok((d.get(3), d.get(4)) == tuple(want), "%d: VUT1V / VUT2V %s in receive, stock trace %s" % (hz, (d.get(3), d.get(4)), want), bad)
        s.cmd("ifdsp off"); s.cmd("rfoff")
        # path first: the receiver starts with the gain byte of the pre-amplifier that is on
        s.cmd("band %s" % band); s.cmd("preamp 1"); s.cmd("ifdsp on %d %s" % (hz, mode))
        ok(rx_words(s).get(0x27) == on, "%d: path first: word 27 %08x after ifdsp on, stock %08x" % (hz, rx_words(s).get(0x27) or 0, on), bad)
        s.cmd("ifdsp off"); s.cmd("rfoff"); s.run_for(0.2)
        bad += s.problems()
    return bad


@test
def t_rx_only():
    """only the receiver is on (its RF front end taken down by `rfoff` - `ifdsp on` selects the band itself since 2026-12-08):
    the IF-DSP is taken over without a boot and given back; the RF/PA bus is brought up from idle as before and is idle
    again after `tx off`"""
    C = CASES["hf"]; hz = C["hz"]
    s = new(stations=C["stations"]); b = s.board; bad = []
    rx_on(s, hz, C["mode"], None, ("rfoff",))
    A = snap(s); arm(s)
    ok(A["pins"]["RESL"] in (0, None) and A["sharc"] == "running", "set-up: RESL %s DSP %s" % (A["pins"]["RESL"], A["sharc"]), bad)
    n = len(b.rfbus.ev); nf = len(b.sub.tx_frames)
    t = s.cmd("tx power 100") + s.cmd("tx on")
    check_tx(s, hz, 100, bad, "rx only", t, n, nf, A, path=False)
    ok(("PA", "025555") in b.rfbus.since(n), "rx only: the bus was not initialised from idle (no all-reset frame)", bad)
    t = s.cmd("tx off"); ok("tx: OFF (" in t, "tx off: %r" % t[-200:], bad)
    B = snap(s)
    for d in (A, B): d.pop("relay"); d.pop("rfpath"); d.pop("filters")   # (the latching relays keep the transmit band's position; `rfpath` says so)
    same(A, B, "rx only, after tx off", bad)
    disarm_rig(s); s.cmd("ifdsp off"); s.run_for(0.2)
    tt.is_off(s, bad, "after ifdsp off")
    return tt.finish(s, bad)


@test
def t_other_band():
    """the receive path stands on another band than the transmit frequency (band 7.1, receiver on 14.1 MHz): the low-pass
    relay is moved for transmit (never the 7 MHz filter behind a 14 MHz carrier) and moved back after; the console says so"""
    C = CASES["hf"]; hz = C["hz"]
    s = new(stations=C["stations"]); b = s.board; bus = b.rfbus; bad = []
    rx_on(s, hz, C["mode"], "7.1")
    A = snap(s); arm(s)
    ok(bus.relay["L3"] == 1 and bus.relay["L4"] == 0, "set-up relays %s" % bus.relay, bad)
    n = len(bus.ev); nf = len(b.sub.tx_frames)
    t = s.cmd("tx power 100") + s.cmd("tx on")
    ok("tx: ON" in t and bus.relay["L4"] == 1 and bus.relay["L3"] == 0 and not b.pa.why(), "tx on: %r relays %s, PA model %s" % (t[-200:], bus.relay, b.pa.why()), bad)
    ok("row" in t and "relay" in t, "no console line about the other band: %r" % t[-400:], bad)
    ev = bus.since(n)
    ok(("RESL", 0) not in ev and ("PA", "025555") not in ev, "bus reset for the band change: %s" % ev[:6], bad)
    ok(ev.index(("PA", "400002")) < ev.index(("SCTXS", 1)) if ("PA", "400002") in ev and ("SCTXS", 1) in ev else False, "L4 set coil not pulsed before SCTXS: %s" % ev, bad)
    t = s.cmd("tx off")
    B = snap(s)
    ok("L4RS" in B["rfpath"][2] and "L3SS" in B["rfpath"][2], "relay pulses on the way back: %s" % B["rfpath"][2], bad)
    for d in (A, B): d["rfpath"][2] = d["rfpath"][2].split("; last coil pulses")[0]
    same(A, B, "other band, after tx off", bad)
    disarm_rig(s); s.cmd("ifdsp off"); s.cmd("rfoff"); s.run_for(0.2)
    return tt.finish(s, bad)


@test
def t_freq_rule():
    """`tx freq`: with the receiver on the transmit frequency IS the receiver's (`tx on` takes it and says so; `tx freq`
    shows it; another value is refused with the way to move both); without a receiver it is the stored value as before"""
    s = new(); b = s.board; bad = []
    t = s.cmd("tx freq 7100000") + s.cmd("tx freq")
    ok("f=7100000" in t and "refused" not in t, "tx freq without a receiver: %r" % t, bad)
    rx_on(s, 14100000, "usb", "14.1")
    t = s.cmd("tx freq")
    ok("14100000" in t and "receiver" in t, "tx freq with the receiver on: %r" % t, bad)
    t = s.cmd("tx freq 7100000")
    ok("refused" in t and "ifdsp freq" in t, "tx freq <other> with the receiver on: %r" % t, bad)
    t = s.cmd("tx freq 14100000"); ok("refused" not in t, "tx freq <the receiver's> refused: %r" % t, bad)
    s.cmd("ifdsp freq 14200000")
    A = snap(s); arm(s)
    n = len(b.rfbus.ev); nf = len(b.sub.tx_frames)
    t = s.cmd("tx power 10") + s.cmd("tx on")
    ok("receiver" in t and "14200000" in t, "tx on does not say whose frequency it uses: %r" % t[-400:], bad)
    check_tx(s, 14200000, 10, bad, "follow", t, n, nf, A)
    s.cmd("tx off")
    same(A, snap(s), "follow, after tx off", bad)
    disarm_rig(s); s.cmd("ifdsp off"); s.cmd("rfoff"); s.run_for(0.2)
    t = s.cmd("tx freq"); ok("f=14200000" in t and "stored" in t, "tx freq after ifdsp off: %r" % t, bad)
    return tt.finish(s, bad)


@test
def t_mute_kept():
    """the audio mute of module AUDIO (AF gate held closed) and `ifdsp mute` survive a transmission: closed before =
    closed after; nothing opens the gate while transmit is on; the audio session is closed during transmit"""
    C = CASES["vhf"]; hz = C["hz"]
    s = new(stations=C["stations"]); b = s.board; bad = []
    rx_on(s, hz, C["mode"], C["band"], ("audio mute on",))
    A = snap(s); arm(s)
    ok(A["smeter"][3] == "closed" and not A["words"][0x01] & 0x800, "set-up: gate %s word 01 %08x" % (A["smeter"], A["words"][0x01]), bad)
    m = ti.mark(s)
    cycle(s, hz, 10, bad, "audio mute", A)
    ok(not [w for w in ti.wire(s, m) if w >> 24 == 0x01 and w & 0x800], "the AF gate was opened: %s" % ti.hx([w for w in ti.wire(s, m) if w >> 24 == 0x01]), bad)
    same(A, snap(s), "audio mute, after tx off", bad)
    s.cmd("audio mute off"); s.cmd("ifdsp mute")
    A = snap(s)
    cycle(s, hz, 10, bad, "ifdsp mute", A)
    same(A, snap(s), "ifdsp mute, after tx off", bad)
    t = s.cmd("ifdsp unmute"); sm = s.cmd("ifdsp smeter")
    ok("AF gate open" in sm, "unmute after transmit: %s" % sm[-160:], bad)
    disarm_rig(s); s.cmd("ifdsp off"); s.cmd("rfoff"); s.run_for(0.2)
    return tt.finish(s, bad)


# radio 2026-12-08 (docs/STATUS.md): `ifdsp on` alone left the RF front-end shift registers (IC152..156, service manual
# p89) at idle and the receiver heard nothing until `band` was typed. The receiver must select the band row itself.
BAND_HZ = (475000, 1900000, 3600000, 7074000, 14100000, 28500000, 50100000, 145000000, 433000000)
BUSK = ("RESL", "RXS", "VRXS", "URXS", "SCTXS", "TRAS", "RF", "PA", "DP", "DM")
W27_OFF = lambda hz: 0x27000000 | (0x4A if hz < 25000000 else 0x38 if hz < 75000000 else 0x72 if hz < 300000000 else 0x68) << 8   # stock rows, P.AMP off (STOCK_W27)

def mhz(hz): return "%d.%06d" % (hz // 1000000, hz % 1000000)
def rx_mode(hz): return "usb" if hz < 30000000 else "fm"
def path_state(s):
    b = s.board; bus = b.rfbus; g = b.gpio
    return dict(rf=bus.rf_out().hex(), pa=bus.pa_out().hex(), relay=dict(bus.relay), filters=bus.filters(),
                pins={n: g.driven(*PIN[n]) for n in ("RXS", "VRXS", "URXS", "RESL")}, dac={c: v for c, v in bus.dac["DPSTB"].items() if v})

@test
def t_ifdsp_band():
    """`ifdsp on <f>` / `ifdsp freq <f>` select the band row of f exactly as `band <MHz>` does - same RF / PA frames, relay
    pulses, RXS / VRXS / URXS, tuned-filter D/A words (IC131) and IF-DSP word 27 - at 0.475 ... 433 MHz, both from idle and
    from row to row; a retune inside the row sends no RF / PA frame (no relay pulse) and keeps the pre-amplifier; `ifdsp off`
    gives back a path that `ifdsp on` brought up, and leaves one that `band` brought up"""
    bad = []
    A = new(); B = new()                                  # A: `band` (the reference), B: the receiver alone
    for i, hz in enumerate(BAND_HZ):
        n = len(A.board.rfbus.ev); A.cmd("band %s" % mhz(hz)); ea = A.board.rfbus.since(n, *BUSK)
        n = len(B.board.rfbus.ev)
        t = B.cmd("ifdsp on %d %s" % (hz, rx_mode(hz)) if i == 0 else "ifdsp freq %d" % hz)
        eb = B.board.rfbus.since(n, *BUSK)
        ok("not started" not in t and "FAILED" not in t and "NOT" not in t, "%d: %r" % (hz, t[-300:]), bad)
        ok(ea == eb, "%d: bus events of `ifdsp %s` %s, of `band %s` %s" % (hz, "on" if i == 0 else "freq", eb, mhz(hz), ea), bad)
        pa, pb = path_state(A), path_state(B)
        ok(pa == pb, "%d: path after ifdsp %s, after band %s" % (hz, pb, pa), bad)
        ok(pb["pins"]["RESL"] == 1 and pb["pins"]["RXS"] == 1, "%d: path not up: %s" % (hz, pb["pins"]), bad)
        ok(rx_words(B).get(0x27) == W27_OFF(hz), "%d: word 27 %08x, stock %08x" % (hz, rx_words(B).get(0x27) or 0, W27_OFF(hz)), bad)
        ok("band row" in t, "%d: the console does not say which band row was selected: %r" % (hz, t[-300:]), bad)
        if len(bad) > 6: break
    # inside the row: tuned filters follow (as `band <MHz>`), no RF / PA frame, no relay pulse
    n = len(B.board.rfbus.ev); B.cmd("ifdsp freq 433500000"); eb = B.board.rfbus.since(n, *BUSK)
    A.cmd("band 433.5")
    ok(not [e for e in eb if e[0] in ("RF", "PA", "RESL", "RXS")], "retune inside the row sent frames: %s" % eb, bad)
    ok(path_state(A)["dac"] == path_state(B)["dac"], "433.5: D/A %s, band %s" % (path_state(B)["dac"], path_state(A)["dac"]), bad)
    B.cmd("ifdsp freq 14100000"); B.cmd("preamp 1")
    n = len(B.board.rfbus.ev); B.cmd("ifdsp freq 14200000"); eb = B.board.rfbus.since(n, *BUSK)
    ok(not eb and B.board.rfbus.rf_out()[0] & 0x80 and rx_words(B).get(0x27) == 0x27003700, "14.2 inside the row with P.AMP 1: events %s, RF %s, word 27 %08x"
       % (eb, B.board.rfbus.rf_out().hex(), rx_words(B).get(0x27) or 0), bad)
    B.cmd("ifdsp freq 7074000")                           # another row: as `band` = pre-amplifier off, word 27 back
    ok(not B.board.rfbus.rf_out()[0] & 0x80 and rx_words(B).get(0x27) == W27_OFF(7074000), "row change after P.AMP 1: RF %s word 27 %08x"
       % (B.board.rfbus.rf_out().hex(), rx_words(B).get(0x27) or 0), bad)
    B.cmd("ifdsp off"); B.run_for(0.2)
    ok(not B.board.rfbus.resl() and not B.board.pwrs_on, "ifdsp off: the path ifdsp on brought up is still up (RESL %d PWRS %s)" % (B.board.rfbus.resl(), B.board.pwrs_on), bad)
    # path first: `ifdsp on` on the same row sends nothing to the chains; `ifdsp off` leaves the operator's path
    B.cmd("band 7.074")
    n = len(B.board.rfbus.ev); t = B.cmd("ifdsp on 7074000 usb"); eb = B.board.rfbus.since(n, *BUSK)
    ok("not started" not in t and not [e for e in eb if e[0] in ("RF", "PA", "RESL")], "ifdsp on over band 7.074: %s %r" % (eb, t[-200:]), bad)
    B.cmd("ifdsp off")
    ok(B.board.rfbus.resl() and B.board.pwrs_on, "ifdsp off took down the path of `band`", bad)
    B.cmd("rfoff"); A.cmd("rfoff"); B.run_for(0.2)
    tt.finish(A, bad)
    return tt.finish(B, bad)


@test
def t_fault():
    """a CPU fault while transmitting from receive: the fault path drops SCTXS, RESL and the rails as before (fail closed:
    NO return to receive - the rails are gone); receiver and path report off; everything can be started again"""
    C = CASES["hf"]; hz = C["hz"]
    inner_new = new
    s = None
    # the A/D converter's page aborts at the first sample of the transmit monitor
    import test_m_tx
    old = rig.Session.__init__
    def init(self, *a, **kw): kw["unmapped"] = [0xE8005000]; old(self, *a, **kw)
    rig.Session.__init__ = init
    try: s = inner_new(stations=C["stations"])
    finally: rig.Session.__init__ = old
    b = s.board; bad = []
    rx_on(s, hz, C["mode"], C["band"]); arm(s)
    t = s.cmd("tx on")
    ok("tx: ON" in t, "tx on: %r" % t[-200:], bad)
    s.run_for(0.5)
    txt = bytes(s.h.rxbuf).decode(errors="replace")
    ok("FAULT in the main loop" in txt, "no fault was taken: %r" % txt[-200:], bad)
    ok(b.gpio.driven(4, 9) in (0, None) and not b.rfbus.resl() and not b.pwrs_on and not b.sub.txs and b.pa.mw() == 0, "transmitter not off after the fault", bad)
    ok(s.u32("mtx_state") == 0 and s.u32("mtx_why") == 9, "module state %d reason %d" % (s.u32("mtx_state"), s.u32("mtx_why")), bad)
    t = s.cmd("ifdsp status") + s.cmd("rfpath")
    ok("receiver is off" in t and "idle" in t, "receiver / path after the fault: %r" % t[-300:], bad)
    ok(b.sub.mode == 2, "sub-CPU mode %d after the fault" % b.sub.mode, bad)
    s.cmd("tx status")
    b.tx_allowed = False
    bad += s.problems()
    return bad


def main():
    os.makedirs(OUT, exist_ok=True)
    sel = sys.argv[1:] or list(TESTS)
    res = {}; t00 = time.time()
    for name in sel:
        t0 = time.time()
        try: bad = TESTS[name]()
        except Exception as e:
            import traceback
            bad = ["EXCEPTION %s: %s" % (type(e).__name__, e), traceback.format_exc()[-1500:]]
        res[name] = bad
        print("%-12s %s  (%.0f s)%s" % (name, "ok" if not bad else "FAILED", time.time() - t0, "" if not bad else "\n    " + "\n    ".join(str(b)[:1800] for b in bad[:8])), flush=True)
    n_bad = sum(1 for b in res.values() if b)
    print("==== m_rxtx: %d tests, %d passed, %d failed (%.0f s) ====" % (len(res), len(res) - n_bad, n_bad, time.time() - t00))
    json.dump({k: v for k, v in res.items()}, open(os.path.join(OUT, "test_m_rxtx.json"), "w"), indent=1, default=str)
    return 1 if n_bad else 0


if __name__ == "__main__":
    sys.exit(main())
