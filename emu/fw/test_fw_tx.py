#!/usr/bin/env python3
"""Emulation tests of the product firmware's TRANSMITTER (main/firmware/rtcore/tx.c, tick.c; milestone M2): suite `fw-tx`.

    scripts/dk.sh test python3 emu/fw/test_fw_tx.py [test ...]

Rig: emu/fw/rxrig (our FPGA OWN18T + IF-DSP 23K from the image's own copies, receiver model) + the transmit models of
emu/diag/test_m_tx (TxBus: RF / PA chains and relays coil by coil, D/A words; Pa: the PA conditions; A/D FORL / REFL / IDL)
+ OpenSubTx below (open sub-CPU firmware 2.x: FD 01 / FD 15, mode 0 frames, the hold FD 30 / FD 31 / FD 22 of
sub/subfw/PROTOCOL.md 7: gates only with the hold and SCTXS high, closed 250 ms after the last keep-alive) + emu/fw/gicfw
(the OSTM0 1 kHz interrupt). Commands through the image's second ring pair (fwrig.Port).
"Main loop stalled": app_poll() is replaced by a loop that only feeds the watchdog (stall()); the interrupt still runs.
Expectations: the IF-DSP words of the stock adjust-mode carrier (test_m_tx.DSP_RX_SET / DSP_KEY / DSP_UNKEY, DIAG08S)."""
import os, re, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import rxrig, test_fw_boot as tb
import fwrig as F
from fwrig import Port
import test_m_tx as tt
import test_m_ifdsp as ti
import test_m_radio as tr
import dsprig

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
EV_TX_STATE = 0x8022
TXR = dict(NONE=0, BAN=1, BAND=2, UNLOCK=3, VD=4, THML=5, SWR=6, ID=7, TIMEOUT=8, SUBCPU=9, NOLEASE=10, FAULT=11, DSP=12, STATE=13, ABORT=14)
HZ = 14100000
SEND_BOOT = [False]                                 # 20261218v29: the SEND jack's external switch closed at power-on (setup_tx)


def unesc(raw):
    a, i = bytearray(), 0
    while i < len(raw):
        if raw[i] == 0xFF and i + 1 < len(raw): a.append(0xF0 | raw[i + 1] & 0x0F); i += 2
        else: a.append(raw[i]); i += 1
    return a
def esc(bs): return b"".join(bytes([0xFF, x & 0x0F]) if x >= 0xFB else bytes([x]) for x in bs)


R_OFF, R_ALIVE, R_SCTXS, R_MODE, R_REQ, R_THM, R_HOT, R_SUPPLY = 1, 2, 3, 4, 5, 6, 7, 8     # sub/subfw/diag.c:56 (gate_reason)
class OpenSubTx(tt.TxSub):
    """the hold of the open sub firmware 2.11 as sub/subfw/diag.c enforces it: FD 30 records the frequency bytes 06..0A (diag.c:401);
    diag_tick() (diag.c:98-115, every ms) closes the gate FOR GOOD with a reason on: mode other than 0 (R_MODE), command byte 0B bit 0 (the
    TX bit) cleared or the frequency bytes changed (R_REQ, diag.c:109-110), no FD 31 for 250 ms (R_ALIVE), SCTXS low under an open gate
    (R_SCTXS); FD 31 checks the PA limits (diag.c:415-421: thermistor outside 7..982 R_THM, >= 598 R_HOT, VDL <= 259 R_SUPPLY) and, with
    the hold gone, answers E3 <gate state> <reason> (diag.c:424-426). Every FC frame writes its bytes into the command struct as link.c
    parse() does: byte 0B bit 0 takes the frame's value (only bits 2 / 3 are OR-ed request bits, link.c:76 / 91-94), so the stock key
    request FC 0B 0C FE CLEARS the TX bit."""
    hold = False; t_alive = 0.0; judge = True; mute_alive = False; hold_ref = None; hold_bcd = None; reason = 0
    def drop(self, why):
        if self.hold: self.reason = why; self.b.event("sub hold dropped: reason %d" % why); self.drops = getattr(self, "drops", []) + [(round(self.b.t(), 4), why)]
        self.hold = False
    def handle(self, f):
        if f[0] == 0xFD and f[1] in (0x01, 0x12, 0x15): return ti.OpenSub2.handle(self, f)   # (v88: FD 12 PLL_OFF before the first tune)
        if f[0] == 0xFD and f[1] in (0x30, 0x31, 0x22):
            self.fd_frames.append(f); a = unesc(f[2:-1]); c = f[1]
            self.tx_eval()
            self.b.dbg = getattr(self.b, "dbg", []) + [(c, self.mode, self.hold, [bytes(q).hex() for q in self.txq], self.cur, self.announced, self.dead)]
            if c == 0x30:
                if self.mode != 0 or not self.cmd[0x0D] & 1 or not self.cmd[0x0B] & 1 or self.hold: self.txq.append(b"\xFD\x30\xE3\x03\xFE"); return
                self.hold = True; self.t_alive = self.b.t(); self.hold_bcd = bytes(self.cmd[6:0x0B]); self.reason = 0
                self.txq.append(b"\xFD\x30\x00" + esc(bytes([0, 1])) + b"\xFE")
            elif c == 0x31:
                if self.mute_alive: return
                if self.hold:
                    lim = R_THM if not 7 <= self.thml <= 982 else R_HOT if self.thml >= 598 else R_SUPPLY if self.vdl <= 259 else 0
                    if lim: self.drop(lim)
                    else: self.t_alive = self.b.t()
                if not self.hold: self.txq.append(b"\xFD\x31\xE3" + esc(bytes([1 if self.txs else 0, self.reason])) + b"\xFE"); self.tx_eval(); return
                d = bytes([1 if self.txs else 0, 0]) + b"".join(v.to_bytes(2, "big") for v in (self.alc, self.vdl, self.thml, self.btsenc, 900, 700)) + b"\x00\x01"
                self.txq.append(b"\xFD\x31\x00" + esc(d) + b"\xFE")
            else:
                self.drop(R_OFF); self.txq.append(b"\xFD\x22\x00\x00\x00\x00\xFE")
            self.tx_eval(); self.loop(); return
        if f[0] in (0xFB, 0xFC):
            self.b.tx_allowed = True                        # the rig's policy: transmit frames are recorded, judged below
            r = tt.TxSub.handle(self, f)
            if f[:2] == b"\xFB\xA4" or f[:2] == b"\xFB\xA3": self.mode = 2; self.drop(R_MODE)
            self.tx_eval(); return r
        return tt.TxSub.handle(self, f)

    def lo_word(self):
        """20261219v13: the first LO and the FPGA tuning word the sub firmware sets for the stock frames' frequency: the plan of the
        last FD 15 stays for them (sub/subfw/op.c, sub/emu/test_operate.IfPlan)"""
        hz = self.hz()
        return hz, ti.ifplan.lo(hz, self.plan), ti.ifplan.word(hz, self.plan)

    def tx_eval(self):
        if self.hold and self.mode != 0: self.drop(R_MODE)
        if self.hold and (not self.cmd[0x0B] & 1 or bytes(self.cmd[6:0x0B]) != self.hold_bcd): self.drop(R_REQ)
        if self.hold and self.b.t() - self.t_alive > 0.25: self.drop(R_ALIVE)
        if self.hold and self.txs and self.b.gpio.level(4, 9) != 1: self.drop(R_SCTXS)
        on = bool(self.hold and self.mode == 0 and self.b.gpio.level(4, 9) == 1)
        if on != self.txs:
            self.txs = on; self.b.rfbus.ev.append((round(self.b.t(), 6), "TXS", self.gates() if on else ""))
            if on: self.b.tx_seen.add("TXS")


class ModPaFw(tt.Pa):
    """v12: the PA conditions of test_m_tx.Pa + the carrier rule per mode of emu/diag/test_m_txmod.ModPa (without its DCR_PLAY stream):
    transmit + modulation bits (word 00 bits 23, 4) needed outside the adjust-mode carrier; CW = the key bits 21 + 16; AM / FM / RTTY a
    carrier; SSB = the microphone level x word 58 byte 0 / 0x80 while bit 2 (MIC muted) is clear"""
    mic = 0.0
    def drive(self):
        d = self.b.ifdsp; w00 = d.p.get(0x00, 0); w58 = d.p.get(0x58, 0); code = d.p.get(0x22, 0) >> 16 & 0xFF
        mm = getattr(self, "txmm", 0)                                      # v15: 7E 02 mm xx (dsp/src/tx.inc tc_ext; 0 at the DSP's start)
        if code == 0x04 and w00 & 0x800000: return 1.0                     # (the adjust-mode carrier of step 1: 00800912)
        if not w00 & 0x800000 or not w00 & 0x10: return 0.0
        if code in (0x02, 0x03): return 1.0 if (w00 & 0x210000) == 0x210000 else 0.0
        if code in (0x05, 0x0A, 0x0B, 0x0C): return 1.0
        if code not in (0x00, 0x01) or w00 & 0x04 or mm != 0: return 0.0
        return min(1.0, self.mic * ((w58 & 0xFF) / 128.0))
    def cl0(self):
        """v15: the IF-DSP's class-0 flags (tx.inc): bit 5 = voice detector (microphone, word 00 bit 2 clear), bit 15 = RF ramp above 0
        (transmit with word 00 bit 4 in an audio mode)"""
        d = self.b.ifdsp; w00 = d.p.get(0x00, 0)
        f = 0
        if self.mic > 0.05 and not w00 & 0x04: f |= 1 << 5
        if w00 & 0x800000 and not w00 & 0x400000 and w00 & 0x10: f |= 1 << 15
        return f
    def why(self):
        w = [x for x in tt.Pa.why(self) if not x.startswith("no carrier source")]
        if not w and self.drive() <= 0: w.append("no drive (not keyed / no modulation)")
        return w
    def mw(self):
        p = tt.Pa.mw(self)
        return p * self.drive() ** 2 if p else 0.0


def setup_tx(s):
    b = s.board
    tt.setup(s)
    b.sub.__class__ = OpenSubTx; b.sub.ident = b"O705D1212D01"; b.sub.thml = 400; b.sub.ver = getattr(s, "sub_ver", 0x0212); b.sub.plan = 0
    b.pins[(0, 4)] = 1
    b.pin_hooks.append(lambda: b.sub.tx_eval())
    if "handle" in b.sub.__dict__: del b.sub.handle
    def handle(f):
        b.sub.frames_all.append(bytes(f).hex())
        try: return OpenSubTx.handle(b.sub, f)
        except Exception as e: s.m.violation("sub model: %r on %s" % (e, bytes(f).hex())); raise
    b.sub.handle = handle
    s.txerr = 0
    b.pa.__class__ = ModPaFw; b.pa.mic = 0.0                  # v12: the PA model per mode (CW key bits, SSB from the microphone level)
    b.rx_micbs_ok = True                                      # v22: MICBS (IC111 ch 4) written in receive while armed in a voice mode (rig.py / test_m_tx.TxBus)
    b.pins[(5, 5)] = 1 if getattr(s, "mic_at_boot", True) else 0     # MICPTT: the diag rig's default (high = pressed at power-on: ignored until released)
    # 20261218v29: the [ALC/SEND] jack (SM p77 / p80 / p88, SM p85 balls A11 / B11): TXIO pulled to ground by an external switch
    # (b.send_sw) OR by our own TRAS P5_0 (R32, Q31 + Q32 LN2306) reads SENI P5_1 = 1 (R172 2.2 k pull-up, Q172) - the hardware echoes
    # our own SEND output on the input, as the radio does
    b.send_sw = SEND_BOOT[0]
    b.ext[(5, 1)] = lambda: 1 if (b.send_sw or b.gpio.driven(5, 0) == 1) else 0


def session(stations=((HZ + 1000, -73.0),), mon=True, txboot=None, cal=None, blhead=None, pa_force=None):
    inner = rxrig.setup_rx(stations=stations)
    def setup(s):
        inner(s); setup_tx(s)
        if pa_force is not None: s.board.pa.force.update(pa_force)
        if cal: put_cal(s, cal)                     # 20261220v68: a calibration block at EEPROM 0x3FD00 before the start (t_4m_drive)
    setup.__module__ = "dsprig"
    s = tb.session(extra=setup, txboot=txboot, blhead=blhead)
    rxrig.wait_rx(s)
    fb = s.board.dspfpga; sh = fb.sharc
    s.wlog = []
    s.cl0_model = False; s.cl0_sent = 0; s.board.pa.txmm = 0
    def word(w):
        s.wlog.append((s.m.t(), w))
        if w >> 24 == 0:                                         # 20261225 (issue 12): the 27E model latches CESSB at the key (word 00 bit 23 after one without)
            if w & 0x800000 and not getattr(s, "cs_keyed", 0): s.cs_run = getattr(s, "w7e0e", 0) >> 8 & 1
            s.cs_keyed = 1 if w & 0x800000 else 0
        if w == 0x7E000000: sh.queue_id(0xFE4F81AF)
        elif w == 0xE0000012: s.e0ans = s.txerr << 24 | 3        # (23J / 23K debug word; the model's own E0 handler answers an identity)
        elif w >> 16 == 0x7E02: s.board.pa.txmm = w >> 8 & 0xFF   # v15: the transmit source (tx.inc tc_ext)
        elif w == 0xE000001C:                                    # v16: 23O mic peak (float); v17: s.e1c(t since the key) if set
            v = s.e1c(s.m.t() - s.t_key) if getattr(s, "e1c", None) and getattr(s, "t_key", None) is not None else (0.25 if s.board.pa.mic > 0 else 0.0)
            s.e0ans = struct.unpack("<I", struct.pack("<f", v))[0]
        elif w >> 24 == 0 and w & 0x800000 and not w & 0x400000 and getattr(s, "t_key", None) is None: s.t_key = s.m.t()   # v17: the first key word
        elif w == 0xE000001E: s.e0ans = 4800                     # v16: 23O SPORT3 B words
        elif w == 0xE0000056: s.e0ans = struct.unpack("<I", struct.pack("<f", -0.001 if s.board.pa.mic > 0 else 0.0))[0]   # v18: 23Q mic mean
        elif w == 0xE0000057: s.e0ans = struct.unpack("<I", struct.pack("<f", 0.01 if s.board.pa.mic > 0 else 0.0))[0]     # v18: 23Q mean square
        elif w in (0xE0000059, 0xE000005A, 0xE000005B, 0xE000005C):                       # v19: 23S DC-block mean, modulator input MS, limiter gain now / lowest
            s.e0ans = struct.unpack("<I", struct.pack("<f", {0xE0000059: 1e-5, 0xE000005A: 0.1, 0xE000005B: 0.5, 0xE000005C: 0.25}[w] if s.board.pa.mic > 0 else 1.0 if w in (0xE000005B, 0xE000005C) else 0.0))[0]
        elif w >> 16 == 0x7E06: s.w7e06 = w                       # v20: 23U SSB low pass / mic blank (tx.inc tc_bw)
        elif w == 0xE000005D: s.e0ans = struct.unpack("<I", struct.pack("<f", 0.123 if s.board.pa.mic > 0 else 0.0))[0]    # v20: 23U mic peak after the blank
        elif w == 0xE000005E:                                    # v20: 23U BLKZ << 16 | TBHZ of the last 7E 06 (v22: 23Y default 7E 06 82 18, adaptive: the model settles at the minimum)
            x = getattr(s, "w7e06", 0x7E068218); bb = x & 0xFF; mm = x >> 8 & 0xFF
            s.e0ans = blkz(mm) << 16 | (2100 if bb == 0x15 else 0 if bb == 0 else 2400)
        elif w == 0xE0000064:                                    # v22: 23Y blank used (frames, bit 30 adaptive)
            mm = getattr(s, "w7e06", 0x7E068218) >> 8 & 0xFF; s.e0ans = blkz(mm) | (1 << 30 if mm & 0x80 else 0)
        elif w == 0xE0000065: s.e0ans = struct.unpack("<I", struct.pack("<f", getattr(s, "e65", 0.25)))[0]               # v22: 23Y key-up transient
        elif w == 0xE000005F: s.e0ans = struct.unpack("<I", struct.pack("<f", getattr(s, "e5f", 1.0)))[0]               # v20: 23U lowest ALC bound
        elif w >> 16 == 0x7E07: s.w7e07 = w                       # v21: 23W mic gate / release mute (tx.inc)
        elif w >> 16 == 0x7E08: s.w7e08 = w                       # v21: 23W TX EQ
        elif w >> 16 == 0x7E09: s.w7e09 = w                       # v21: 23W RX EQ
        elif w == 0xE0000060: s.e0ans = struct.unpack("<I", struct.pack("<f", 1.0 if s.board.pa.mic > 0 else 0.17783))[0]   # v21: 23W gate gain now
        elif w == 0xE0000061: s.e0ans = struct.unpack("<I", struct.pack("<f", 0.01 if s.board.pa.mic > 0 else 0.0003))[0]   # v21: 23W gate detector
        elif w == 0xE0000062: s.e0ans = (getattr(s, "w7e09", 0x7E09294A) & 0xFFFF) << 16 | (getattr(s, "w7e08", 0x7E08294A) & 0xFFFF)   # v21: EQ words
        elif w == 0xE0000068: s.e0ans = getattr(s, "e68", 0x80000000 | 9 << 16)                                                    # v03: 25E PTT-step mute (peak x 1000 << 16 | trips)
        elif 0xE0000069 <= w <= 0xE000006D: s.e0ans = {0xE0000069: 0x80000601, 0xE000006A: 1705, 0xE000006B: 2840, 0xE000006C: 0, 0xE000006D: 4}[w]   # v04: 25G slack watch (gaps 0 - phases 3 / 1, longest refill 1705, pass 2840, 0 / 0 over, ring+buffer empty 0, 4 words left)
        elif w == 0xE0000063: s.e0ans = getattr(s, "w7e07", 0x7E073201) & 0xFFFF                                       # v21: 7E 07 in effect
        elif w >> 16 == 0x7E0E:                                  # 20261225 (issue 12): 27E CESSB 7E 0E mm dd (cessb.inc cs_set: on / off from the next key)
            s.w7e0e = w; s.w7e0e_log = getattr(s, "w7e0e_log", []) + [w]
        elif w == 0xE000007F: s.e0ans = struct.unpack("<I", struct.pack("<f", 0.5 if getattr(s, "cs_run", 0) else 1.0))[0]     # gain now (-6.02 dB)
        elif w == 0xE0000080: s.e0ans = struct.unpack("<I", struct.pack("<f", 0.25 if getattr(s, "cs_run", 0) else 1.0))[0]    # lowest since the key (-12.04 dB)
        elif w == 0xE0000081:                                    # 80000000 | running << 9 | on << 8 | level (the 27E answer; 0 = an IF-DSP without CESSB)
            x = getattr(s, "w7e0e", 0x7E0E0006); lv = x & 0xFF or 6
            s.e0ans = 0x80000000 | getattr(s, "cs_run", 0) << 9 | (x & 0x100) | min(lv, 12)
    tr.hook_words(fb, word)                         # (after the start: the boot sets up a new word list)
    p0 = sh.poll
    def poll():                                     # (dsp/CONTRACT.md 7: a queued answer is the FIRST word of the next block)
        if s.cl0_model:                             # v15 (opt-in): a class-0 word when the flags changed, first in the block (board.inc f_req)
            f = s.board.pa.cl0()
            if f != s.cl0_sent: s.cl0_sent = f; sh.replies.append(f)
        if getattr(s, "e0ans", None) is not None: sh.replies.append(s.e0ans); s.e0ans = None; sh.idq = []; return
        if sh.state == "running" and sh.idq: sh.replies.append(sh.idq.pop(0)); return
        return p0()
    sh.poll = poll
    if mon and os.environ.get("TX_MON", "1") == "1": s.m.uc.mem_write(s.syms["tx_mon_keyed"], b"\x01")       # v05: the monitor batch while keyed (radio default off: `tx mon on`)
    p = Port(s); p.call(F.HELLO, F.hello(0x0004))
    return s, p


def blkz(mm):
    """v22: the 23Y blank in frames for 7E 06 mm (adaptive, bit 7: the model input settles at once = the minimum, at least 20 ms; fixed: mm x 10 ms, max 200)"""
    return max(mm & 0x7F, 2) * 480 if mm & 0x80 else min(mm, 20) * 480


def words(s, m=0): return [w for w in s.board.dspfpga.words[m:] if w not in (0x80000000, 0xFFFFFFFF) and w >> 24 not in (0x6C, 0x7E, 0xE0)]
def hx(ws): return " ".join("%08x" % w for w in ws)
def sctxs(s): return s.board.gpio.level(4, 9) == 1
def arm(p, lo=14000000, hi=14350000, pct=10, mode=0xFE): return p.call(F.TX_ARM, struct.pack("<IIBBBB", lo, hi, pct, mode, 0, 0))
def ptt(p, on, hb=500): return p.call(F.PTT, struct.pack("<BBH", on, 0, hb), limit=8.0)
def tx_states(p): return [struct.unpack("<BBBB", e[2]) for e in p.events if e[0] == EV_TX_STATE]
def enable(p, v=1): return p.call(F.SETTINGS_PUT, F.setting("txenable=%d" % v))
def bit23_words(s): return [w for w in s.board.dspfpga.words if w >> 24 == 0 and w & 0x00800000]


def stall(s):
    """the main loop stalls in the application: app_poll() = a loop that only feeds the watchdog (the interrupt keeps running)"""
    a = s.syms["app_poll"] & ~1
    from unicorn import UC_HOOK_CODE
    hit = []                                        # (v13: patch at the ENTRY of app_poll - never while a callee would return into it)
    h = s.m.uc.hook_add(UC_HOOK_CODE, lambda uc, addr, size, d: (hit.append(addr), uc.emu_stop()), begin=a, end=a)
    s.m.run(until=lambda: bool(hit), chunk=2000, max_seconds=120)
    s.m.uc.hook_del(h)
    from unicorn.arm_const import UC_ARM_REG_CPSR
    if (s.m.uc.reg_read(UC_ARM_REG_CPSR) & 0x1F) != 0x12: s.m.pc = a   # (at most its push ran; never returns. In IRQ mode: the rig just injected the tick, which returns to a)
    # 20261218v25: the loop starts at a + 12, the first three words branch there - the tick taken at the hook may return to a + 4 / a + 8
    # (app_poll's own first instructions had run: seen as a data abort at a + 8, strh through an r1 never loaded, once the build's
    # timing moved). a+12 ldr r1 / a+16 ldr r2 / a+20 strh / a+24 b a+12 / a+28 nop / a+32 WDT address / a+36 its feed value
    code = struct.pack("<10I", 0xEA000001, 0xEA000000, 0xEAFFFFFF, 0xE59F100C, 0xE59F200C, 0xE1C120B0, 0xEAFFFFFB, 0xE1A00000, 0xFCFE0002, 0x5A00)
    s.m.uc.mem_write(a, code)
    s.m.uc.ctl_remove_cache(a, a + len(code))       # v12: without this unicorn kept running the translated app_poll - the main loop never stalled


def keyed(s, p, bad, hb=500, hz=HZ, lo=14000000, hi=14350000):
    p.call(F.SET_FREQ, F.freq(hz))
    tb.ok(enable(p)[0] == F.OK, "txenable", bad)
    st, d, _ = arm(p, lo, hi); ok(st == F.OK, "TX_ARM: %s %s" % (st, d), bad)
    m = len(s.board.dspfpga.words)
    st, d, _ = ptt(p, 1, hb); ok(st == F.OK and sctxs(s), "PTT on: %s detail %s SCTXS %s (%s)" % (st, d, sctxs(s), s.ram_log()[-600:]), bad)
    s.t_keyed = s.m.t()
    return m


@test
def t_txboot():
    """20261216v03 (owner decision 2026-12-16: turn off "TX disabled"): the product image enables TX at power-on (rad_txboot = 1): once the
    receiver runs, txenable is on (app + RT-core), ARM works without a SETTINGS_PUT; nothing transmits without a key (no word 00
    bit 23, SCTXS low); txenable=0 (MENU > TX enable off) still bans until the next power-on"""
    s, p = session(txboot=True); bad = []
    s.run_for(0.3); p.drain()
    ok(i32(s, "rad_tx_en") == 1 and "TX enabled (txboot=1)" in "\n".join(tb.app_log(s)) + s.ram_log(), "rad_tx_en %d after power-on" % i32(s, "rad_tx_en"), bad)
    st, d, _ = arm(p); ok(st == F.OK, "ARM after power-on (txboot): %s %s" % (st, d), bad)
    p.call(F.TX_ABORT); s.run_for(0.2); p.drain()
    ok(not bit23_words(s) and not sctxs(s), "transmit without a key: %s" % hx(bit23_words(s)), bad)
    enable(p, 0); s.run_for(0.1); p.drain()
    st, d, _ = arm(p); ok(st == F.EDENIED and d == TXR["BAN"], "ARM after txenable=0: %s %s" % (st, d), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_image_guard():
    """Only the currently approved IF-DSP image may be used for transmit."""
    s, p = session(); bad = []
    enable(p)
    crc_addr = s.syms["img_dsp_crc_seen"]
    approved = s.m.mem(crc_addr, 4)
    s.m.uc.mem_write(crc_addr, struct.pack("<I", 0xDFE72C14))
    st, d, _ = arm(p)
    ok(st == F.EDENIED and d == TXR["DSP"], "ARM with previous DSP image: %s %s" % (st, d), bad)
    ok(not bit23_words(s) and not sctxs(s), "transmit occurred with previous DSP image", bad)
    s.m.uc.mem_write(crc_addr, approved)
    st, d, _ = arm(p)
    ok(st == F.OK, "ARM with approved DSP image: %s %s" % (st, d), bad)
    return bad


@test
def t_refused():
    """TX not enabled (default after power-on) / not armed / not the TUNE mode: refused with the reason (v19: outside the standard
    bands NOT refused - ARM OK with the warning flag O705_TXF_OUTBAND in EV_TX_STATE);
    SCTXS never high, no IF-DSP word 00 with bit 23 at any time; the 1 kHz interrupt runs"""
    s, p = session(); bad = []
    st, d, _ = arm(p); ok(st == F.EDENIED and d == TXR["BAN"], "ARM without txenable: %s %s" % (st, d), bad)
    st, d, _ = ptt(p, 1); ok(st == F.EDENIED and d == TXR["BAN"], "PTT without txenable: %s %s" % (st, d), bad)
    enable(p)
    st, d, _ = ptt(p, 1); ok(st == F.EDENIED and d == TXR["STATE"], "PTT not armed: %s %s" % (st, d), bad)
    p.call(F.SET_FREQ, F.freq(14500000))            # v19 (owner 2026-12-14): outside the standard bands = a warning, not a refusal
    st, d, _ = arm(p); ok(st == F.OK, "ARM outside the standard bands (v19: allowed): %s %s" % (st, d), bad)
    s.run_for(0.2); p.drain()
    ok(i32(s, "rad_tx_flags") & 1, "EV_TX_STATE flags O705_TXF_OUTBAND at 14.5 MHz (seen by the application): %d" % i32(s, "rad_tx_flags"), bad)
    p.call(F.TX_ABORT); s.run_for(0.1); p.drain()
    p.call(F.SET_FREQ, F.freq(HZ))
    st, d, _ = arm(p, mode=4); ok(st == F.ERANGE, "ARM RTTY (no transmit in RTTY): %s" % st, bad)
    st, d, _ = arm(p, mode=3); ok(st == F.EDENIED and d == TXR["STATE"], "ARM CW with the receiver in USB: %s %s" % (st, d), bad)
    st, d, _ = ptt(p, 1, 2000); ok(st == F.EINVAL, "heartbeat 2000 ms: %s" % st, bad)
    st, d, _ = p.call(F.PTT, struct.pack("<BBH", 1, 5, 500)); ok(st == F.EINVAL, "PTT source 5: %s" % st, bad)   # (M4: 2 = O705_PTT_SRC_EXT is valid; 20261216v06: 3 = O705_PTT_SRC_BT valid; 20261218v29: 4 = O705_PTT_SRC_SEND valid)
    st, d, _ = p.call(F.PTT, struct.pack("<BBH", 1, 4, 500)); ok(st == F.EDENIED and d == TXR["STATE"], "PTT source SEND, SEND not closed: %s %s" % (st, d), bad)   # 20261218v29
    st, d, _ = p.call(F.PTT, struct.pack("<BBH", 1, 3, 500)); ok(st == F.EDENIED and d == TXR["STATE"], "PTT source BT, no headset: %s %s" % (st, d), bad)   # 20261216v06
    st, d, _ = arm(p); ok(st == F.OK, "ARM TUNE: %s %s" % (st, d), bad)
    st, d, _ = p.call(F.PTT, struct.pack("<BBH", 1, 1, 500)); ok(st == F.EDENIED and d == TXR["STATE"], "PTT source mic, mic not pressed: %s %s" % (st, d), bad)
    st, d, _ = p.call(F.TX_HEARTBEAT); ok(st == F.ESTATE, "TX_HEARTBEAT while ARMED without break-in: %s" % st, bad)
    s.run_for(0.3)
    ok(not bit23_words(s) and not s.board.sub.txs and not [e for e in s.board.rfbus.ev if e[1] == "SCTXS"], "transmit seen: %s" % hx(bit23_words(s)), bad)
    ok(s.board.fwgic.injected > 200, "1 kHz interrupt: %d taken" % s.board.fwgic.injected, bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_carrier():
    """carrier (TUNE) on 14.1 MHz at 10 %: the stock adjust-mode words exactly (set-up, 00800902, 00800912), SCTXS + the hold,
    the 20 m TX frames and PA power; 00800912 refreshed every 200 ms; PTT off = 00800902, 00400902, SCTXS low, the receiver's
    block back, EV_TX_STATE armed -> on -> armed; scope stream off for the take-over"""
    s, p = session(); bad = []; b = s.board
    m = keyed(s, p, bad)
    w = words(s, m)
    want = tt.DSP_RX_SET(HZ) + tt.DSP_KEY
    ok([x for x in w if x not in (0x01845651,)][:len(want)] == want, "key-up words %s, want %s" % (hx(w), hx(want)), bad)
    ok(b.pa.mw() > 0 and b.sub.txs, "no power: %s" % b.pa.why(), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    m2 = len(b.dspfpga.words)
    for _ in range(5): s.run_for(0.2); p.call(F.TX_HEARTBEAT)
    r = [x for x in words(s, m2) if x >> 24 == 0]
    ok(4 <= len(r) <= 6 and all(x == 0x00800912 for x in r), "refresh %s" % hx(r) + " drop %d" % s.m.mem(s.syms["tx_dbg_drop"], 1)[0] + " log: " + " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-600:], bad)
    keyed_w = [w for t, w in s.wlog if w == 0xE0000010 and t >= getattr(s, "t_keyed", 0)]
    ok(not keyed_w, "v13: the PAVG read E0000010 sent while the transmitter holds the IF-DSP (%d)" % len(keyed_w), bad)
    m3 = len(b.dspfpga.words)
    st, d, _ = ptt(p, 0); ok(st == F.OK and not sctxs(s) and not b.sub.txs, "PTT off %s" % st, bad)
    w = words(s, m3); w0 = [x for x in w if x >> 24 == 0]
    ok(w0[:2] == tt.DSP_UNKEY, "un-key words %s" % hx(w), bad)
    ok(b.ifdsp.p.get(0x22, 0) >> 16 != 0x04 and b.ifdsp.p.get(0x01) in (0x01845650, 0x01845E50), "receiver block not back: 22 %08x 01 %08x" % (b.ifdsp.p.get(0x22, 0), b.ifdsp.p.get(0x01, 0)), bad)
    ok(s.m.mem(s.syms["tx_dbg_state"], 1)[0] == 1, "state after PTT off: %d" % s.m.mem(s.syms["tx_dbg_state"], 1)[0], bad)
    ok(b.sub.mode == 2, "sub-CPU mode %d after TX" % b.sub.mode, bad)
    return bad


# ---------------------------------------------------------------- v12 (M2 step 2): modes, CW keying, break-in, mic PTT, the application
SET_CW = 0x0120
API_MODE = dict(LSB=0, USB=1, AM=2, CW=3, FM=5, CWR=7)
def cwp(mode=0, wpm=20, practice=0): return struct.pack("<BBBBBBBBHBB", mode, wpm, 50, 30, 0, 2, practice, 60, 600, 1, 1)
def w00s(ws): return [w for w in ws if w >> 24 == 0]
def i32(s, name, k=0): return struct.unpack("<i", s.m.mem(s.syms[name] + 4 * k, 4))[0]
def u8(s, name): return s.m.mem(s.syms[name], 1)[0]
def dm(s, ch): return s.board.rfbus.dac["DMSTB"].get(ch, 0)
def want_words(rx00, voice):
    keep = rx00 & 0x79E1
    t2 = 0x00800000 | keep | (0x02 if voice else 0x06)
    return t2, t2 | 0x410


@test
def t_modes():
    """USB / LSB / AM / FM / CW from receive (main/diag/M_TXMOD.md 2 / 4, m_txmod.c `auto`): the receiver's block stays, word 22 = the mode's
    code, word 01 with the AF gate closed, word 00 state 2 = 00800000 | (receive word 00 & 79E1) | 02 (voice) / 06 (CW), word 58 = 58000080
    (voice: mic gain 128) after state 2, state 3 = state 2 | 410 4 ms later; the stock table (AGC on): USB 00800102 / 00800512, CW
    00800106 / 00800516; MICBS (DM channel 4) 255 in a voice mode, 0 in CW; SSB power only with the microphone, AM / FM a carrier; PTT off:
    state 2, the receive word 00, words 58 / 01 / 22 of the receiver back; never a word 00 with bit 23 outside the transmission"""
    s, p = session(); bad = []; b = s.board; res = {}
    enable(p)
    for k in ("micssb", "micam", "micfm"): p.call(F.SETTINGS_PUT, F.setting("%s=50" % k))   # (v19: the default is 25 % = 0x40; the stock words below are at ICOM's 50 % = 0x80; 20261219v15: per mode)
    for name, hz, lo, hi, fil in (("USB", HZ, 14000000, 14350000, 2), ("LSB", 7100000, 7000000, 7200000, 2), ("AM", 29000000, 28000000, 29700000, 2),
                                  ("FM", 29600000, 28000000, 29700000, 1), ("CW", HZ, 14000000, 14350000, 2)):
        m = API_MODE[name]; voice = name != "CW"
        p.call(F.SET_FREQ, F.freq(hz)); p.call(F.SET_MODE, F.mode(m, fil)); s.run_for(0.3)
        rx = dict(b.ifdsp.p)
        code = rx.get(0x22, 0) >> 16 & 0xFF
        st, d, _ = arm(p, lo, hi, 20, m); ok(st == F.OK, "%s: ARM %s %s" % (name, st, d), bad)
        b.pa.mic = 0.0
        n = len(b.dspfpga.words)
        st, d, _ = ptt(p, 1); ok(st == F.OK and sctxs(s), "%s: PTT on %s %s (%s)" % (name, st, d, s.ram_log()[-300:]), bad)
        s.run_for(0.05)
        ws = words(s, n); t2, t3 = want_words(rx.get(0, 0), voice)
        seq = [w for w in ws if w >> 24 in (0x00, 0x58)]
        want = [t2] + ([0x58000080] if voice else []) + [t3]
        ok(seq[:len(want)] == want, "%s: key words %s, want %s" % (name, hx(seq[:4]), hx(want)), bad)
        if name == "USB": ok(want == [0x00800102, 0x58000080, 0x00800512], "USB: stock words 00800102 58000080 00800512, built %s" % hx(want), bad)
        if name == "CW": ok(want == [0x00800106, 0x00800516], "CW: stock words 00800106 00800516, built %s" % hx(want), bad)
        ok(b.ifdsp.p.get(0x22, 0) == (0x22000013 | code << 16 | code << 8) and code in (0x00, 0x01, 0x0A, 0x0B, 0x0C, 0x02), "%s: word 22 %08x" % (name, b.ifdsp.p.get(0x22, 0)), bad)
        ok(not b.ifdsp.p.get(0x01, 0) & 0x800, "%s: AF gate open while transmitting: word 01 %08x" % (name, b.ifdsp.p.get(0x01, 0)), bad)
        ok(dm(s, 4) == (255 if voice else 0), "%s: MICBS %d" % (name, dm(s, 4)), bad)
        pw0 = b.pa.mw(); b.pa.mic = 1.0; pw1 = b.pa.mw()
        if name in ("USB", "LSB"): ok(pw0 == 0 and pw1 > 0, "%s: SSB power without / with the microphone %.0f / %.0f mW (%s)" % (name, pw0, pw1, b.pa.why()), bad)
        elif name in ("AM", "FM"): ok(pw0 > 0, "%s: no carrier (%s)" % (name, b.pa.why()), bad)
        else: ok(pw1 == 0, "CW: power with the key up %.0f mW" % pw1, bad)
        for _ in range(3): s.run_for(0.2); p.call(F.TX_HEARTBEAT)
        r = w00s(words(s, n))[2:]
        ok(r and all(x == t3 for x in r), "%s: refresh words %s" % (name, hx(r[:6])), bad)
        n2 = len(b.dspfpga.words)
        st, d, _ = ptt(p, 0); s.run_for(0.4)
        u = w00s(words(s, n2))
        while u and u[0] == t3: u = u[1:]          # (20261220: a 200 ms refresh of the keyed word can fall between the snapshot and the PTT-off
                                                    #  command's arrival - legitimate while keyed; the un-key sequence itself is checked below)
        rx0 = rx.get(0, 0) & ~0x200                   # (bit 9: only the first word 00 after a DSP start, M_TXMOD.md 2)
        ok(st == F.OK and not sctxs(s) and u[:2] == [t2, rx0], "%s: un-key %s %s, want %s" % (name, st, hx(u[:3]), hx([t2, rx0])), bad)
        for op in (0x58, 0x22):
            ok(b.ifdsp.p.get(op, 0) == rx.get(op, 0), "%s: word %02x %08x after, receiver had %08x" % (name, op, b.ifdsp.p.get(op, 0), rx.get(op, 0)), bad)
        ok(u8(s, "tx_dbg_state") == 1, "%s: state after PTT off %d" % (name, u8(s, "tx_dbg_state")), bad)
        res[name] = hx(want)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


EL_TOL, EL_MEAN = 3.5, 1.0                         # v21: ms. Firmware: the key word leaves at its 1 ms tick (the interrupt sends it). Rig: the tick
                                                   # interrupt is taken only between execution chunks and a busy wait inside one chunk moves model
                                                   # time by up to ~3 ms (each cycle-counter read +50 us) - silicon takes it within microseconds


def bk_over(s, p, off_ms=0.0):
    """v21: a break-in over of the dot paddle held 0.4 s, started off_ms after the heartbeat; -> (ON seen, marks, t0, t_off)"""
    b = s.board
    st, d, _ = p.call(F.TX_HEARTBEAT)
    if off_ms: s.run_for(off_ms / 1000.0)
    t0 = s.m.t()
    b.adc.an[4] = 100
    for _ in range(4): s.run_for(0.1); p.call(F.TX_HEARTBEAT)
    b.adc.an[4] = 1023
    on = sctxs(s)
    t_rel = s.m.t()
    # (chunk 2000 as run_for: the rig takes the 1 kHz interrupt between chunks; 20000-instruction chunks were 2.5 ms of model time)
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t_rel > 1.5, chunk=2000, max_seconds=600)
    return on, marks(s, t0), t0, s.m.t()


def el_check(mk, name, bad):
    """v21: every element 60 ms +- EL_TOL, mean +- EL_MEAN, every space 60 ms +- EL_TOL (20 wpm dots)"""
    lens = [round((u - dn) * 1000, 1) for dn, u in mk]
    gaps = [round((mk[i + 1][0] - mk[i][1]) * 1000, 1) for i in range(len(mk) - 1)]
    ok(all(abs(x - 60) <= EL_TOL for x in lens) and abs(sum(lens) / max(1, len(lens)) - 60) <= EL_MEAN,
       "%s: element lengths %s ms, want 60 (each +- %.1f, mean +- %.1f)" % (name, lens, EL_TOL, EL_MEAN), bad)
    ok(all(abs(x - 60) <= EL_TOL for x in gaps), "%s: spaces %s ms, want 60 +- %.1f" % (name, gaps, EL_TOL), bad)
    return lens

def cw_session(bk=0):
    s, p = session(); b = s.board
    b.adc.an[4] = b.adc.an[5] = 1023
    enable(p)
    p.call(F.SET_FREQ, F.freq(14030000)); p.call(F.SET_MODE, F.mode(API_MODE["CW"], 2))
    p.call(SET_CW, cwp(mode=3, wpm=20)); s.run_for(0.3)
    st, d, _ = p.call(F.TX_ARM, struct.pack("<IIBBBB", 14000000, 14350000, 20, API_MODE["CW"], bk, 0))
    return s, p, st, d


def marks(s, t0, t1=1e9, key=0x00210000):
    """(down, up) times of the CW key words between t0 and t1"""
    out, down = [], None
    for t, w in s.wlog:
        if t < t0 or t > t1 or w >> 24 != 0 or not w & 0x00800000: continue
        if (w & key) == key and down is None: down = t
        elif (w & key) != key and down is not None: out.append((down, t)); down = None
    return out


@test
def t_cw_keying():
    """CW by PTT (break-in off): ON with the key up (no power); the paddle (iambic B, 20 wpm, dot paddle held 0.5 s) keys word 00 state 3 |
    00210000 = 00A10516 / 00800516 (stock); the keyer sampled in the 1 kHz interrupt, v21: the key word sent by the same interrupt - every dot and space 60 ms within EL_TOL (3.5 ms), mean within 1 ms;
    power only while the key is down; PTT off with the key down: the key-up word first; the paddle while ARMED (no break-in) keys nothing"""
    s, p, st, d = cw_session(0); bad = []; b = s.board
    ok(st == F.OK, "ARM CW: %s %s" % (st, d), bad)
    b.adc.an[4] = 100; s.run_for(0.3); b.adc.an[4] = 1023; s.run_for(0.3)
    ok(not sctxs(s) and not bit23_words(s), "paddle while ARMED without break-in keyed: %s" % hx(bit23_words(s)[:3]), bad)
    st, d, _ = ptt(p, 1, 1000); ok(st == F.OK and sctxs(s), "PTT on: %s %s" % (st, d), bad)
    s.run_for(0.1)
    ok(b.pa.mw() == 0, "power with the key up: %.0f" % b.pa.mw(), bad)
    t0 = s.m.t()
    b.adc.an[4] = 100
    pk = []
    for _ in range(25): s.run_for(0.02); pk.append(b.pa.mw())
    b.adc.an[4] = 1023
    s.run_for(0.3); p.call(F.TX_HEARTBEAT)
    mk = marks(s, t0)
    lens = [round((u - dn) * 1000, 1) for dn, u in mk]
    gaps = [round((mk[i + 1][0] - mk[i][1]) * 1000, 1) for i in range(len(mk) - 1)]
    ok(len(mk) >= 4, "dots keyed: %d (%s)" % (len(mk), lens), bad)
    el_check(mk, "CW by PTT", bad)                  # (v21: +- 2 ms, mean +- 1; was +- 10 / 3 while the main loop sent the key words)
    t_end = s.m.t()
    kw = sorted(set(w for t, w in s.wlog if t0 <= t <= t_end and w >> 24 == 0))
    ok(set(kw) <= {0x00A10516, 0x00800516}, "key words %s" % hx(kw), bad)
    ok(max(pk) > 0 and min(pk) == 0, "power follows the key: max %.0f min %.0f mW" % (max(pk), min(pk)), bad)
    # PTT off with the key down: 00800516 (key up) first, then 00800106 and the receive word
    b.adc.an[4] = 100; s.run_for(0.03)
    n = len(b.dspfpga.words)
    st, d, _ = ptt(p, 0); b.adc.an[4] = 1023; s.run_for(0.3)
    u = w00s(words(s, n))
    ok(not sctxs(s) and u[:2] == [0x00800516, 0x00800106], "un-key with the key down: %s" % hx(u[:4]), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_breakin():
    """CW semi break-in (TX_ARM CW rsv[0] = 30: 300 ms): the paddle keys the transmitter from ARMED while TX_HEARTBEAT renews the armed
    lease; the first element starts after the key-up and every element keeps its 60 ms; 300 ms (+- 30) after the last element: un-keyed
    back to ARMED (SCTXS low, receive words); without TX_HEARTBEAT for 1 s the paddle keys nothing (lease).
    v21: every element and space 60 ms within EL_TOL (3.5 ms), mean within 1 ms (was +- 10 / 3: the main loop sent the key words, 70.3 ms seen)"""
    s, p, st, d = cw_session(30); bad = []; b = s.board
    ok(st == F.OK, "ARM CW break-in: %s %s" % (st, d), bad)
    st, d, _ = p.call(F.TX_HEARTBEAT); ok(st == F.OK, "TX_HEARTBEAT while ARMED with break-in: %s" % st, bad)
    on, mk, t0, t_off = bk_over(s, p)
    lens = [round((u - dn) * 1000, 1) for dn, u in mk]
    ok(on and len(mk) >= 3, "break-in: ON %s, %d elements %s (%s)" % (on, len(mk), lens, " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-500:]), bad)
    el_check(mk, "break-in", bad)
    hang = (t_off - mk[-1][1]) * 1000 if mk else -1
    ok(not sctxs(s) and 270 <= hang <= 340, "un-key %.0f ms after the last element (want 300), drop %d" % (hang, u8(s, "tx_dbg_drop")), bad)
    s.run_for(1.0)
    ok(u8(s, "tx_dbg_state") == 1, "state after the break-in over: %d" % u8(s, "tx_dbg_state"), bad)
    s.run_for(1.3)                                  # no heartbeat: the armed lease runs out
    n = len(bit23_words(s))
    b.adc.an[4] = 100; s.run_for(0.3); b.adc.an[4] = 1023; s.run_for(0.2)
    ok(not sctxs(s) and len(bit23_words(s)) == n, "paddle after the lease ran out keyed the transmitter", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


BK_OFFSETS = (5, 13, 29, 37, 50, 71, 97)            # v21: ms; 13 / 37 / 71 passed and 0 failed (70.3 ms) before v21


@test
def t_breakin_sweep():
    """v21: break-in overs started at several offsets from the heartbeat (BK_OFFSETS, one session, back to ARMED between them): the
    element timing must not depend on where the main loop is when the paddle closes - every over: keyed from ARMED, >= 3 elements,
    each element and space 60 ms within EL_TOL (3.5 ms), mean within 1 ms, un-keyed 300 ms (+- 30) after its last element"""
    s, p, st, d = cw_session(30); bad = []
    ok(st == F.OK, "ARM CW break-in: %s %s" % (st, d), bad)
    res = {}
    for off in BK_OFFSETS:
        on, mk, t0, t_off = bk_over(s, p, off)
        ok(on and len(mk) >= 3, "offset %d ms: ON %s, %d elements" % (off, on, len(mk)), bad)
        res[off] = el_check(mk, "offset %d ms" % off, bad)
        hang = (t_off - mk[-1][1]) * 1000 if mk else -1
        ok(not sctxs(s) and 270 <= hang <= 340, "offset %d ms: un-key %.0f ms after the last element (want 300); %s" % (off, hang, " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l or "cw:" in l)[-400:]), bad)
        wdt_ok(s, "offset %d ms" % off, bad)
        s.run_for(0.6)
        ok(u8(s, "tx_dbg_state") == 1, "offset %d ms: state after the over %d" % (off, u8(s, "tx_dbg_state")), bad)
    print("breakin_sweep element lengths: %s" % res, flush=True)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


def wdt_ok(s, what, bad):
    """20261220: no watchdog reset (the rig records it and runs on) and no fault record of a detector"""
    crumb = s.m.mem(0x209E0000, 24); kind, pc = struct.unpack_from("<II", crumb, 4)
    ok(s.wdt_reset_at is None and not (crumb[:4] == b"TUAF" and kind in (8, 9, 10, 11)),
       "%s: watchdog reset at %s, record %r kind %d from %08x (10 = wdt_feed 'starved')" % (what, s.wdt_reset_at, crumb[:4], kind, pc), bad)


@test
def t_breakin_phase():
    """20261220 (breakin_sweep failed at 37 ms with one image only - a main-loop phase): break-in overs at 36.00 .. 37.75 ms in 0.25 ms steps
    (the interrupt's CW key words against every phase of the main loop's own watchdog feed): every over un-keys 300 ms (+- 30) after its
    last element, elements 60 ms, no watchdog reset, no fault record (wdt_feed_race: the cause, deterministic)"""
    s, p, st, d = cw_session(30); bad = []
    ok(st == F.OK, "ARM CW break-in: %s %s" % (st, d), bad)
    hangs = {}
    for i in range(8):
        off = 36.0 + 0.25 * i
        on, mk, t0, t_off = bk_over(s, p, off)
        ok(on and len(mk) >= 3, "offset %.2f ms: ON %s, %d elements" % (off, on, len(mk)), bad)
        el_check(mk, "offset %.2f ms" % off, bad)
        hang = (t_off - mk[-1][1]) * 1000 if mk else -1; hangs[off] = round(hang)
        ok(not sctxs(s) and 270 <= hang <= 340, "offset %.2f ms: un-key %.0f ms after the last element (want 300)" % (off, hang), bad)
        wdt_ok(s, "offset %.2f ms" % off, bad)
        s.run_for(0.6)
    print("breakin_phase hangs: %s" % hangs, flush=True)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_wdt_feed_race():
    """20261220 (the cause of the breakin_sweep failure: a watchdog reset 131 ms into a CW over, record kind 10 'starved' from delay_us):
    wdt_feed is also called from the 1 kHz interrupt (its CW key words: put() -> ifd_put() -> pr_wdt_feed). The main loop's wdt_feed read
    OSTM1, the interrupt fed in between (the same tick_ms, a LATER OSTM1 count in wf_cnt): the unsigned difference wrapped and the feed
    refused for ever. That state, made directly for interrupt feeds 1 count .. 2 ms after the main loop's read: wdt_feed feeds (no hold),
    the watchdog runs on; and a new ms with an interrupt's later count already stored: wf_cnt is not moved backwards (a real stand-still
    still refuses: fw-boot wdt_starve)"""
    s, p = session(); bad = []; res = {}
    sy = s.syms; o1 = s.board.ostm1; uc = s.m.uc
    def feed(k):
        tk = s.u32("tick_ms"); now = o1.cnt()
        uc.mem_write(sy["wf_tick"], struct.pack("<I", tk)); uc.mem_write(sy["wf_cnt"], struct.pack("<I", (now + k) & 0xFFFFFFFF))
        uc.mem_write(sy["wf_armed"], b"\1")
        s.m.call("wdt_feed")
        return s.m.mem(sy["wdt_held"], 1)[0]
    ok(s.m.mem(sy["wdt_on"], 1)[0] == 1, "watchdog not running", bad)
    for k in (1, 7, 100, 1000, 16000, 31999, 32000, 64000):
        h = feed(k); res[k] = h
        ok(h == 0, "interrupt feed %d OSTM1 counts after the main loop's read: wdt_feed refused (held %d)" % (k, h), bad)
    # the other interleaving: the main loop saw a NEW ms (wf_tick older), an interrupt fed before its store (a later count in wf_cnt):
    # the store takes the new ms and keeps the later count (wf_cnt never moves backwards). (20261221 rig time base: the lead is at least
    # 100 counts = 3 us - the call's own instructions before wdt_feed reads OSTM1 take ~15 counts now that time moves inside a chunk;
    # the 7 of before relied on the rig's clock standing still until the chunk ended)
    for k in (100, 1000, 31999):
        tk = s.u32("tick_ms"); now = o1.cnt(); later = (now + k) & 0xFFFFFFFF
        uc.mem_write(sy["wf_tick"], struct.pack("<I", (tk - 1) & 0xFFFFFFFF)); uc.mem_write(sy["wf_cnt"], struct.pack("<I", later))
        uc.mem_write(sy["wf_armed"], b"\1")
        s.m.call("wdt_feed")
        cnt, wt = struct.unpack("<I", s.m.mem(sy["wf_cnt"], 4))[0], struct.unpack("<I", s.m.mem(sy["wf_tick"], 4))[0]
        held = s.m.mem(sy["wdt_held"], 1)[0]
        ok(cnt == later and held == 0 and wt in (tk, tk + 1), "new ms, interrupt count %d later: wf_cnt %08x want %08x (kept), wf_tick %d want %d, held %d" % (k, cnt, later, wt, tk, held), bad)
    s.run_for(0.5)
    wdt_ok(s, "after the interleaved feeds", bad)
    # (a real stand-still still refuses: fw-boot wdt_starve - not here: s.m.call returns through 0x209E0000, the fault record's address)
    print("wdt_feed_race: %s" % res, flush=True)
    return bad


@test
def t_mic():
    """mic PTT (MICPTT P5_5, high = pressed, sampled in the 1 kHz interrupt, 20 ms press / v15: 50 ms release debounce): pressed at power-on =
    ignored until released; released, then a 10 ms pulse = nothing; held = EV_KEY MICPTT to the application, which (txenable on) arms the
    receiver's mode and keys PTT(source mic) - SCTXS high, MICBS 255; released = un-keyed by the RT-core (and PTT off by the application) within 100 ms; with TX not
    enabled the application only says "TX disabled: ..." """
    s, p = session(); bad = []; b = s.board
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.2)
    ok(u8(s, "tx_dbg_mic") == 1, "pressed at power-on: tx_dbg_mic %d, want 1 (pressed, ignored)" % u8(s, "tx_dbg_mic"), bad)
    enable(p); s.run_for(0.3)
    ok(not sctxs(s), "keyed by a mic PTT held at power-on", bad)
    b.pins[(5, 5)] = 0; s.run_for(0.1)
    ok(u8(s, "tx_dbg_mic") == 2, "released: tx_dbg_mic %d, want 2" % u8(s, "tx_dbg_mic"), bad)
    b.pins[(5, 5)] = 1; s.run_for(0.010); b.pins[(5, 5)] = 0; s.run_for(0.3)
    ok(not sctxs(s) and u8(s, "tx_dbg_mic") == 2, "a 10 ms pulse counted: mic %d SCTXS %s" % (u8(s, "tx_dbg_mic"), sctxs(s)), bad)
    b.pins[(5, 5)] = 1
    t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    ok(sctxs(s), "mic PTT held: not keyed after %.2f s (msg %r, log %s)" % (s.m.t() - t0, uicstr(s, "rad_msg"), " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-400:]), bad)
    s.run_for(0.2)
    ok(dm(s, 4) == 255 and s.board.ifdsp.p.get(0, 0) == 0x00800512, "mic keyed USB: MICBS %d word 00 %08x" % (dm(s, 4), s.board.ifdsp.p.get(0, 0)), bad)
    b.pa.mic = 1.0; s.run_for(0.3)
    ok(b.pa.mw() > 0 and u8(s, "tx_dbg_state") == 2, "no power with the microphone (%s)" % b.pa.why(), bad)
    b.pins[(5, 5)] = 0
    t1 = s.m.t()
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t1 > 1.0, chunk=20000, max_seconds=600)
    ok(not sctxs(s) and s.m.t() - t1 < 0.1, "mic released: SCTXS low after %.0f ms" % ((s.m.t() - t1) * 1000), bad)     # (v15: 50 ms release debounce)
    s.run_for(1.5)                                  # (the receiver's block back, lock wait)
    ok(u8(s, "tx_dbg_state") == 1, "state after the mic over %d" % u8(s, "tx_dbg_state"), bad)
    enable(p, 0); s.run_for(0.2)
    b.pins[(5, 5)] = 1; s.run_for(0.3)
    ok(not sctxs(s) and uicstr(s, "rad_msg").startswith("TX disabled: not enabled"), "TX not enabled: msg %r SCTXS %s" % (uicstr(s, "rad_msg"), sctxs(s)), bad)
    b.pins[(5, 5)] = 0; s.run_for(0.1)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


def uicstr(s, name, n=41): return s.m.mem(s.syms[name], n).split(b"\0")[0].decode(errors="replace")
def frames_since(s, k): return s.board.sub.frames_all[k:]
def on_lines(s): return [l for l in s.ram_log().splitlines() if "tx: ON " in l]


@test
def t_micgain():
    """v15 (radio 2026-12-13: USB + mic PTT keyed, no RF): voice key-up sends 7E 02 00 00 (the IF-DSP's transmit source = ICOM's mix:
    microphone x word 58 byte 0 / 128 unless word 00 bit 2, USB MOD muted by bit 1) and word 58 byte 0 from the RT-core key txmicgain
    (MENU > Mic gain: 25 % = 0x40 (default since v19; 50 % = 0x80 until v18), 0 % = 0, 100 % = 0xFF); the PA model's SSB drive = mic level x byte 0 / 128 with source mm = 0:
    keyed USB with a mic tone gives RF, gain 0 none; a change while keyed sends the new word 58 at once; the microphone monitor (class-0
    flags of the model DSP: bit 5 voice detector, bit 15 RF ramp) in `tx status` and in one log line after the voice transmission"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.3)
    enable(p)
    st, d, ans = p.call(F.SETTINGS_GET, F.setting("txmicgain"))
    ok(st == F.OK and any(b"txmicgain=25" in e[2] for e in p.events if e[0] == 0x8027), "txmicgain default (v19: 25 %%): %s" % st, bad)
    s.cl0_model = True
    for pct, byte in ((None, 0x40), (0, 0x00), (100, 0xFF), (30, 77)):     # (v19: default 25 % = 0x40; 50 % = 0x80 until v18)
        if pct is not None:
            st, d, _ = p.call(F.SETTINGS_PUT, F.setting("txmicgain=%d" % pct)); ok(st == F.OK, "txmicgain=%d: %s" % (pct, st), bad)
        b.pa.mic = 0.0
        st, d, _ = arm(p, 14000000, 14350000, 20, API_MODE["USB"]); ok(st == F.OK, "gain %s: ARM %s %s" % (pct, st, d), bad)
        m = len(s.wlog)
        st, d, _ = ptt(p, 1); ok(st == F.OK and sctxs(s), "gain %s: PTT on %s %s (%s)" % (pct, st, d, s.ram_log()[-300:]), bad)
        s.run_for(0.05)
        ws = [w for _, w in s.wlog[m:]]
        seq = [w for w in ws if w >> 24 in (0x00, 0x58, 0x7E, 0x22)]
        i7, i0 = (seq.index(0x7E020000) if 0x7E020000 in seq else -1), next((i for i, w in enumerate(seq) if w >> 24 == 0 and w & 0x800000), -1)
        ok(0 <= i7 < i0, "gain %s: 7E 02 00 00 not before the key word: %s" % (pct, hx(seq[:8])), bad)
        ok(b.ifdsp.p.get(0x58, 0) == 0x58000000 | byte and b.pa.txmm == 0, "gain %s: word 58 %08x, want %08x (mm %d)" % (pct, b.ifdsp.p.get(0x58, 0), 0x58000000 | byte, b.pa.txmm), bad)
        pw0 = b.pa.mw(); b.pa.mic = 0.5; s.run_for(0.5); pw1 = b.pa.mw()
        if byte: ok(pw0 == 0 and pw1 > 0, "gain %s: SSB power without / with the mic tone %.0f / %.0f mW (%s)" % (pct, pw0, pw1, b.pa.why()), bad)
        else: ok(pw1 == 0, "gain 0: SSB power %.0f mW with the mic tone" % pw1, bad)
        if pct == 100:
            t = C.cmd(s, "tx status")
            ok("DSP voice det. ON" in t and "RF ramp seen" in t and "gain 100 %" in t, "tx status mic monitor: %r" % t[-400:], bad)
            st, d, _ = p.call(F.SETTINGS_PUT, F.setting("txmicgain=40")); s.run_for(0.1)
            ok(b.ifdsp.p.get(0x58, 0) == 0x58000066, "gain 40 while keyed: word 58 %08x, want 58000066" % b.ifdsp.p.get(0x58, 0), bad)
            p.call(F.SETTINGS_PUT, F.setting("txmicgain=100"))
        for _ in range(2): s.run_for(0.15); p.call(F.TX_HEARTBEAT)
        st, d, _ = ptt(p, 0); s.run_for(1.2)
        ok(not sctxs(s) and b.ifdsp.p.get(0x58, 0) == 0x58000000, "gain %s: un-key: SCTXS %s word 58 %08x" % (pct, sctxs(s), b.ifdsp.p.get(0x58, 0)), bad)
    mon = [l for l in s.ram_log().splitlines() if "tx: mic: gain" in l]
    ok(len(mon) == 4 and "DSP voice det." in mon[-1] and "on 1x" in mon[-1] and "RF ramp seen" in mon[-1], "mic monitor log lines: %r" % mon[-2:], bad)
    t = C.cmd(s, "tx micgain 101"); ok("usage" in t, "tx micgain 101: %r" % t[-100:], bad)
    t = C.cmd(s, "tx micgain 50"); ok("mic gain 50 % (word 58 byte 0 = 128)" in t, "tx micgain 50: %r" % t[-100:], bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


def w58_at_key(s, p, mode, lo=14000000, hi=14350000):
    """arm + PTT (the API's, rsv 0 = the radio's mic path) in `mode`, the word 58 the key-up sent (the IF-DSP's), un-key"""
    st, d, _ = arm(p, lo, hi, 20, mode)
    if st != F.OK: return "ARM %s %s" % (st, d)
    m = len(s.wlog)
    st, d, _ = ptt(p, 1)
    if st != F.OK or not sctxs(s): return "PTT %s %s" % (st, d)
    s.run_for(0.05)
    sent58 = [w for _, w in s.wlog[m:] if w >> 24 == 0x58]
    p.call(F.TX_HEARTBEAT); ptt(p, 0); s.run_for(1.0)
    return sent58[0] if sent58 else "no word 58 sent at the key-up"


@test
def t_mod_sources():
    """Voice and data source choices control the microphone and USB modulation paths."""
    s, p = session(pa_force={2: 0, 3: 0}); bad = []
    ok(p.call(F.SET_FREQ, F.freq(HZ))[0] == F.OK and enable(p)[0] == F.OK, "TX setup", bad)
    def key(mode, usb, label):
        ok(p.call(F.SET_MODE, F.mode(mode, 1))[0] == F.OK, label + " mode", bad)
        s.run_for(0.3)
        mark = len(s.wlog)
        w58 = w58_at_key(s, p, mode)
        keyed = [w for _, w in s.wlog[mark:] if w >> 24 == 0 and w & 0x800000]
        ok(bool(keyed) and keyed[0] & 6 == (4 if usb else 2), "%s mute bits %s" % (label, hx(keyed[:2])), bad)
        ok(isinstance(w58, int) and ((w58 >> 16) & 0xFF > 0 if usb else w58 & 0xFF > 0)
           and (w58 & 0xFF == 0 if usb else (w58 >> 16) & 0xFF == 0), "%s gain %s" % (label, w58), bad)
    key(1, False, "default voice")
    key(11, True, "USB-D")
    key(13, True, "FM-D")
    key(12, True, "AM-D")
    ok(p.call(F.SETTINGS_PUT, F.setting("modvoice=1"))[0] == F.OK, "voice USB", bad)
    ok(p.call(F.SETTINGS_PUT, F.setting("moddata=0"))[0] == F.OK, "data mic", bad)
    key(1, True, "voice USB")
    key(13, False, "FM-D mic")
    ok(p.call(F.SET_MODE, F.mode(1, 1))[0] == F.OK, "latch mode", bad)
    s.run_for(0.3)
    ok(arm(p, 14000000, 14350000, 20, 1)[0] == F.OK and ptt(p, 1)[0] == F.OK, "latch key", bad)
    mark = len(s.wlog)
    ok(p.call(F.SETTINGS_PUT, F.setting("modvoice=0"))[0] == F.OK, "change source while keyed", bad)
    s.run_for(0.1)
    ok(not any(w >> 24 in (0x00, 0x58) for _, w in s.wlog[mark:]), "source changed during TX", bad)
    ptt(p, 0); s.run_for(1.0)
    key(1, False, "next key uses new source")
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_micgain_modes():
    """20261219v15: MIC gain per mode - micssb / micam / micfm (the radio's mic) chosen at the key-up by the mode: USB and LSB = the SSB
    slot, AM the AM slot, FM the FM slot; the word 58 SENT at the key-up carries the slot's byte 0 (40 % = 0x66, 60 % = 0x99, 80 % =
    0xCC); a mode change moves the current slot (txmicslot, txmicgain, the application's rad_mic_gain and the MENU label "Mic AM");
    txmicgain while in FM changes micfm only; USB-D keeps byte 0 = 0 (USB MOD, no mic)"""
    s, p = session(); bad = []
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.3)
    enable(p)
    for kv in ("micssb=40", "micam=60", "micfm=80", "micbtssb=10", "micbtam=10", "micbtfm=10"):
        st = p.call(F.SETTINGS_PUT, F.setting(kv))[0]; ok(st == F.OK, "PUT %s: %s" % (kv, st), bad)
    def slot():
        st, d, ans = p.call(F.SETTINGS_GET, F.setting("txmicslot"))
        return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans else None
    for name, want, byte in (("USB", "mic,ssb,40", 0x66), ("AM", "mic,am,60", 0x99), ("FM", "mic,fm,80", 0xCC), ("LSB", "mic,ssb,40", 0x66)):
        p.call(F.SET_MODE, F.mode(API_MODE[name], 2)); s.run_for(0.4)
        ok(slot() == "txmicslot=" + want, "%s: %s (want %s)" % (name, slot(), want), bad)
        ok(s.u32("rad_mic_gain") == int(want.split(",")[2]), "%s: the application's rad_mic_gain %d" % (name, s.u32("rad_mic_gain")), bad)
        lab = uicstr(s, "rad_mic_label", 16)
        ok(lab == "Mic " + want.split(",")[1].upper(), "%s: the MENU label %r" % (name, lab), bad)
        w = w58_at_key(s, p, API_MODE[name])
        ok(w == 0x58000000 | byte, "%s: word 58 at the key-up %s (want %08x)" % (name, hx([w]) if isinstance(w, int) else w, 0x58000000 | byte), bad)
    p.call(F.SET_MODE, F.mode(API_MODE["FM"], 2)); s.run_for(0.4)
    ok(p.call(F.SETTINGS_PUT, F.setting("txmicgain=20"))[0] == F.OK, "txmicgain=20 in FM", bad)
    vals = []
    for k in ("micssb", "micam", "micfm"):
        st, d, ans = p.call(F.SETTINGS_GET, F.setting(k)); vals.append(ans[0][2].split(b"\0")[0].decode() if ans else None)
    ok(vals == ["micssb=40", "micam=60", "micfm=20"], "txmicgain in FM: %s" % vals, bad)
    w = w58_at_key(s, p, API_MODE["FM"])
    ok(w == 0x58000033, "FM after txmicgain=20: word 58 %s (want 58000033)" % (hx([w]) if isinstance(w, int) else w), bad)
    p.call(F.SET_MODE, F.mode(11, 1)); s.run_for(0.4)                 # USB-D
    st, d, _ = arm(p, 14000000, 14350000, 20, 11)
    if st == F.OK:
        m = len(s.wlog); ptt(p, 1); s.run_for(0.05)
        ws = [w for _, w in s.wlog[m:] if w >> 24 == 0x58]
        ok(ws and ws[0] & 0xFF == 0, "USB-D: word 58 %s (byte 0 must stay 0)" % hx(ws[:2]), bad)
        p.call(F.TX_HEARTBEAT); ptt(p, 0); s.run_for(1.0)
    else: bad.append("USB-D ARM %s %s" % (st, d))
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_micgain_bt():
    """20261219v15: MIC gain per source - with a Bluetooth headset connected the current slot is the headset's (txmicslot bt,ssb,..;
    the application's rad_mic_gain and the label "Mic BT SSB"); a key by the headset PTT sends word 58 with the BT slot's byte 0 (micbtssb
    60 % = 0x99), a key by the radio's own PTT path while the headset is connected the mic slot's (micssb 40 % = 0x66: the audio is MIC1);
    txmicgain with the headset connected changes micbtssb; the headset gone: the mic slot again"""
    import test_fw_bt as BT
    bad = []
    s, k = BT.hs_tx_session(dict(bthsptt=2)); m = s.bt; p = s.p
    ok(k and enable(p)[0] == F.OK, "freq / txenable", bad)
    p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.3)
    for kv in ("micssb=40", "micbtssb=60"): ok(BT.put(s, *kv.split("=")) == F.OK, "PUT %s" % kv, bad)
    ok(BT.get(s, "txmicslot") == "txmicslot=mic,ssb,40", "before the headset: %s" % BT.get(s, "txmicslot"), bad)
    BT.hs_connect_auto(s, bad)
    ok(BT.get(s, "txmicslot") == "txmicslot=bt,ssb,60", "headset connected: %s" % BT.get(s, "txmicslot"), bad)
    s.run_for(0.3)
    ok(s.u32("rad_mic_gain") == 60 and uicstr(s, "rad_mic_label", 16) == "Mic BT SSB", "application: %d %r" % (s.u32("rad_mic_gain"), uicstr(s, "rad_mic_label", 16)), bad)
    m.ptt = True; t0 = len(s.wlog)
    ok(BT.run_until(s, lambda: BT.keyed_by_bt(s), 2.0), "BT PTT held: not keyed", bad)
    s.run_for(0.3)
    w = [x for _, x in s.wlog[t0:] if x >> 24 == 0x58]
    ok(w and w[0] == 0x58000099, "keyed by the headset: word 58 %s (want 58000099)" % hx(w[:2]), bad)
    m.ptt = False
    ok(BT.run_until(s, lambda: not sctxs(s), 1.0), "released: still keyed", bad)
    s.run_for(1.5)
    w = w58_at_key(s, p, API_MODE["USB"])
    ok(w == 0x58000066, "keyed by the radio's PTT with the headset on: word 58 %s (want 58000066)" % (hx([w]) if isinstance(w, int) else w), bad)
    ok(BT.put(s, "txmicgain", "50") == F.OK and BT.get(s, "micbtssb") == "micbtssb=50" and BT.get(s, "micssb") == "micssb=40",
       "txmicgain with the headset: %s %s" % (BT.get(s, "micbtssb"), BT.get(s, "micssb")), bad)
    ok(BT.put(s, "bthsdisc", "1") == F.OK, "bthsdisc", bad)
    ok(BT.run_until(s, lambda: BT.get(s, "txmicslot") == "txmicslot=mic,ssb,40" and s.u32("rad_mic_gain") == 40, 4.0), "headset gone: %s" % BT.get(s, "txmicslot"), bad)
    ok(s.u32("rad_mic_gain") == 40 and uicstr(s, "rad_mic_label", 16) == "Mic SSB", "application after: %d %r" % (s.u32("rad_mic_gain"), uicstr(s, "rad_mic_label", 16)), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_tone():
    """v16: console `tx tone on|off` - refused unless keyed in a voice mode; keyed USB: 7E 02 03 00 (the IF-DSP's 1 kHz test tone, 23O),
    off = 7E 02 00 00; left on, the un-key sends 7E 02 00 00 before the un-key word 00; the 23O mic debug words E000001C / E000001E in
    `tx status` and the log while keyed in a voice mode"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.2)
    C.cmd(s, "tx enable on"); C.cmd(s, "tx mode usb"); s.run_for(0.3)
    t = C.cmd(s, "tx tone on"); ok("refused" in t and 0x7E020300 not in [w for _, w in s.wlog], "tone while not keyed: %r" % t[-120:], bad)
    b.pa.mic = 0.5
    t = C.cmd(s, "tx key 5"); ok(sctxs(s), "key 5: %r" % t[-160:], bad)
    m = len(s.wlog)
    t = C.cmd(s, "tx tone on"); ok("test tone ON" in t and 0x7E020300 in [w for _, w in s.wlog[m:]], "tone on: %r" % t[-160:], bad)
    s.run_for(0.6)
    t = C.cmd(s, "tx tone off"); ok("test tone off" in t and [w for _, w in s.wlog[m:]].count(0x7E020000) >= 1, "tone off: %r" % t[-160:], bad)
    t = C.cmd(s, "tx tone on"); s.run_for(0.4)
    t = C.cmd(s, "tx status"); ok("mic peak since the key 0.250" in t and "SPORT3 B words 4800" in t, "debug words in tx status: %r" % t[-500:], bad)
    ok("SPORT2 A slack: refill gaps > 80 % of a frame 0 (last in after the slice), longest 1705 cycles (in frame; 5120 = 1 frame); ring+buffer empty 0, fewest words left 4 (4 = intact); longest frame pass 2840 cycles, > 80 % 0, > 100 % 0 (E69..E6D)" in t, "v04: the 25G slack line in tx status: %r" % [l for l in t.splitlines() if "slack" in l], bad)
    m2 = len(s.wlog)
    C.cmd(s, "tx off"); s.run_for(1.2)
    ws = [w for _, w in s.wlog[m2:]]
    i7 = ws.index(0x7E020000) if 0x7E020000 in ws else -1
    i0 = next((i for i, w in enumerate(ws) if w >> 24 == 0), -1)
    ok(not sctxs(s) and 0 <= i0 < i7, "un-key with the tone on (v23: the RF ramp-down word 00 FIRST, then 7E 02 00 00): %s" % hx(ws[:8]), bad)
    ok("tx: mic (23Q) peak since the key 0.250, SPORT3 B words 4800" in s.ram_log(), "23Q log line missing", bad)
    import re
    ok(re.search(r"mic mean -0\.00100 \(E56\), RMS 0\.1000 = -(19\.9[89]|20\.0[012]) dBFS", t) and re.search(r"tx: mic mean -0\.00100 \(E56\), RMS 0\.1000 = -(19\.9[89]|20\.0[012]) dBFS", s.ram_log()), "v18 mean / RMS: %r" % t[-700:], bad)
    lim = r"limiter: gain -6\.02 dB \(E5B\), max reduction -12\.04 dB \(E5C\); mod\. input RMS -(9\.99|10\.00|10\.01) dBFS \(E5A\); mean after DC block 0\.0000[01] \(E59\)"
    ok(re.search(lim, t) and re.search(r"tx: " + lim, s.ram_log()), "v19 23S limiter words in tx status and the un-key log: %r" % t[-400:], bad)
    t = C.cmd(s, "tx mode cw"); s.run_for(0.3); C.cmd(s, "tx key 2")
    t = C.cmd(s, "tx tone on"); ok("refused" in t, "tone in CW: %r" % t[-120:], bad)
    C.cmd(s, "tx off"); s.run_for(0.5)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_tone_key():
    """v17: console `tx key <s> tone` (radio 2026-12-13: `tx tone on` could not be sent during `tx key 6`): the IF-DSP's 1 kHz test tone
    7E 02 03 00 is the source from the key-up - sent in place of 7E 02 00 00 before the first key word, no 7E 02 00 00 before the key;
    the console answer says TEST TONE; the timed un-key sends 7E 02 00 00 before the un-key word 00; the next plain `tx key` sends
    7E 02 00 00 again (one key-up only); `tx key 1 tone` in CW and `tx key 1 foo` are refused with nothing keyed"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.2)
    C.cmd(s, "tx enable on"); C.cmd(s, "tx mode usb"); s.run_for(0.3)
    t = C.cmd(s, "tx key 1 foo"); ok("usage" in t and not sctxs(s), "key 1 foo: %r" % t[-160:], bad)
    m = len(s.wlog)
    t = C.cmd(s, "tx key 2 tone"); t0 = s.m.t()
    ok(sctxs(s) and "TEST TONE" in t and "TEST TONE" in s.ram_log(), "key 2 tone: %r (%s)" % (t[-200:], s.ram_log()[-300:]), bad)
    ws = [w for _, w in s.wlog[m:]]
    ik = next((i for i, w in enumerate(ws) if w >> 24 == 0 and w & 0x800000), -1)
    ok(0 <= ik and 0x7E020300 in ws[:ik] and 0x7E020000 not in ws[:ik], "tone not the source before the key word: %s" % hx(ws[:max(ik, 0) + 2]), bad)
    ok(b.pa.txmm == 3, "the DSP model's source %d (want 3)" % b.pa.txmm, bad)
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 4.0, chunk=20000, max_seconds=600)
    s.run_for(0.5)
    ws = [w for _, w in s.wlog[m:]]
    iu = max((i for i, w in enumerate(ws) if w >> 24 == 0 and w & 0x800000 and not w & 0x10), default=-1)   # the un-key word (state 2)
    i7 = max((i for i, w in enumerate(ws) if w == 0x7E020000), default=-1)
    ok(not sctxs(s) and 0 <= iu < i7 and b.pa.txmm == 0, "un-key (v23: the RF ramp-down word FIRST, then the tone off): un-key word at %d, 7E 02 00 00 at %d, source %d: %s" % (iu, i7, b.pa.txmm, hx(ws[-12:])), bad)
    m = len(s.wlog)
    t = C.cmd(s, "tx key 1"); s.run_for(0.2)
    ws = [w for _, w in s.wlog[m:]]
    ok(sctxs(s) and 0x7E020000 in ws and 0x7E020300 not in ws and "TEST TONE" not in t, "plain key after the tone key: %r %s" % (t[-120:], hx(ws[:8])), bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    C.cmd(s, "tx mode cw"); s.run_for(0.3)
    m = len(s.wlog)
    t = C.cmd(s, "tx key 1 tone"); ok("refused" in t and not sctxs(s) and 0x7E020300 not in [w for _, w in s.wlog[m:]], "tone key in CW: %r" % t[-160:], bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_txbw():
    """v20 (IF-DSP 23U, owner decision 2026-12-14: SSB TX 2.1 - 2.4 kHz): every voice key-up sends 7E 06 mm bb after 7E 02 00 00 and before
    the key word - default (v22) 7E 06 82 18 (adaptive blank, minimum 20 ms; v20 / v21: 7E 06 05 18 = 50 ms fixed), low pass 2400 Hz; setting txbw (GET 2400 by default, PUT 2100 | 2400 only) and console
    `tx bw 2100|2400`, `tx blank 0..200`; a change while keyed goes out at once; the 23U monitor words E5D / E5E / E5F in `tx status` and the
    un-key log ("codec peak after the blank"); CW sends no 7E 06"""
    import test_fw_console as C, re
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.3)
    st, d, ans = p.call(F.SETTINGS_GET, F.setting("txbw"))
    ok(st == F.OK and any(b"txbw=2400" in e[2] for e in p.events if e[0] == 0x8027), "txbw default 2400: %s" % st, bad)
    st, d, _ = p.call(F.SETTINGS_PUT, F.setting("txbw=2000")); ok(st != F.OK, "txbw=2000 accepted (%s)" % st, bad)
    st, d, _ = p.call(F.SETTINGS_PUT, F.setting("txblank=300")); ok(st != F.OK, "txblank=300 accepted (%s)" % st, bad)
    t = C.cmd(s, "tx bw"); ok("100-2400 Hz" in t and "7E 06 82 18" in t, "tx bw: %r" % t[-160:], bad)
    t = C.cmd(s, "tx bw 2000"); ok("usage" in t, "tx bw 2000: %r" % t[-120:], bad)
    enable(p)
    def key_seq(tag):
        m = len(s.wlog)
        t = C.cmd(s, "tx key 2"); ok(sctxs(s), "%s: key %r" % (tag, t[-160:]), bad)
        ws = [w for _, w in s.wlog[m:]]
        ik = next((i for i, w in enumerate(ws) if w >> 24 == 0 and w & 0x800000), -1)
        return ws, ik
    def unkey():
        s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    b.pa.mic = 0.5
    C.cmd(s, "tx mode usb"); s.run_for(0.3)
    ws, ik = key_seq("default")
    i7, i6 = (ws.index(0x7E020000) if 0x7E020000 in ws else -1), (ws.index(0x7E068218) if 0x7E068218 in ws else -1)
    ok(0 <= i7 < i6 < ik, "default: 7E 02 00 00 (%d), 7E 06 82 18 (%d) before the key word (%d): %s" % (i7, i6, ik, hx(ws[:10])), bad)
    s.run_for(1.0)
    t = C.cmd(s, "tx status")
    ok(re.search(r"codec peak after the blank 0\.123 \(E5D\); SSB TX filter 100-2400 Hz, blank 20 ms \(E5E\); ALC ceiling min (0\.00|-0\.00) dB \(E5F", t), "tx status 23U line: %r" % t[-900:], bad)
    ok(re.search(r"blank used 20\.0 ms adaptive \(E64; tx blank auto, min 20 ms\), key-up transient 0\.250 FS \(E65\); MICBS held \(TX enabled, voice mode\)", t), "tx status 23Y blank line: %r" % t[-900:], bad)   # v22
    m = len(s.wlog)
    t = C.cmd(s, "tx bw 2100"); s.run_for(0.1)
    ok("100-2100 Hz" in t and "applied now" in t and 0x7E068215 in [w for _, w in s.wlog[m:]], "tx bw 2100 while keyed: %r %s" % (t[-160:], hx([w for _, w in s.wlog[m:]][:6])), bad)
    unkey()
    ok(re.search(r"tx: codec peak after the blank 0\.123 \(E5D\); SSB TX filter 100-2100 Hz", s.ram_log()), "un-key log 23U line: %s" % s.ram_log()[-500:], bad)
    t = C.cmd(s, "tx blank 100"); ok("mic blank 100 ms" in t and "7e060a15" in t, "tx blank 100: %r" % t[-160:], bad)
    t = C.cmd(s, "tx blank 250"); ok("usage" in t, "tx blank 250: %r" % t[-120:], bad)
    t = C.cmd(s, "tx blank auto"); ok("AUTO, minimum 20 ms" in t and "7e068215" in t, "tx blank auto: %r" % t[-160:], bad)     # v22: 23Y adaptive
    st, d, _ = p.call(F.SETTINGS_GET, F.setting("txblank")); ok(any(b"txblank=auto" in e[2] for e in p.events if e[0] == 0x8027), "txblank GET auto", bad)
    t = C.cmd(s, "tx blank"); ok("AUTO" in t and "20..250 ms" in t, "tx blank (show): %r" % t[-160:], bad)
    t = C.cmd(s, "tx blank 100"); ok("mic blank 100 ms fixed" in t and "7e060a15" in t, "tx blank 100 again: %r" % t[-160:], bad)
    ws, ik = key_seq("2100 / 100 ms")
    ok(0x7E060A15 in ws[:max(ik, 0)], "2100 Hz, 100 ms: 7E 06 0A 15 before the key word: %s" % hx(ws[:10]), bad)
    s.run_for(0.6)
    s.e5f = 0.5
    s.run_for(0.6)
    t = C.cmd(s, "tx status"); ok(re.search(r"blank 100 ms \(E5E\); ALC ceiling min -6\.0[12] dB \(E5F", t), "E5F 0.5 -> -6.02 dB: %r" % t[-600:], bad)
    s.e5f = 1.0
    unkey()
    p.call(F.SETTINGS_PUT, F.setting("txbw=2400")); p.call(F.SETTINGS_PUT, F.setting("txblank=50"))
    C.cmd(s, "tx mode cw"); s.run_for(0.3)
    ws, ik = key_seq("cw")
    ok(not any(w >> 16 == 0x7E06 for w in ws), "CW key-up sends no 7E 06: %s" % hx(ws[:8]), bad)
    unkey()
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_gate_eq():
    """v21 (IF-DSP 23W): every voice key-up sends 7E 07 tt ff (mic noise gate, default 7E 07 32 01 = on, -50 dBFS) and 7E 08 hh ll (TX EQ,
    default off: 7E 08 29 4A = off, 0 / 0 / 0 dB) after 7E 06 and before the key word; settings txgate / txgthr / txeq (GET defaults, PUT
    ranges) and console `tx gate on|off|<30..80>`, `tx eq L M H|on|off`; a change while keyed goes out at once; `tx status` and the un-key log
    carry the 23W words E60..E63 ("gate ... EQ ... release mute"); the receive equalizer: setting rxeq, console `rx eq`, word 7E 09 to the
    running receiver at once; CW sends neither 7E 07 nor 7E 08"""
    import test_fw_console as C, re
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.3)
    for k, want in (("txgate", b"txgate=1"), ("txgthr", b"txgthr=40"), ("txeq", b"txeq=0,0,0,0"), ("rxeq", b"rxeq=0,0,0,0")):
        n = len(p.events)
        st, d, ans = p.call(F.SETTINGS_GET, F.setting(k))
        ok(st == F.OK and any(want in e[2] for e in p.events[n:] if e[0] == 0x8027), "%s default: %s %r" % (k, st, [e[2][:24] for e in p.events[n:] if e[0] == 0x8027]), bad)
    for kv in ("txgthr=20", "txgthr=81", "txgate=2", "txeq=1,11,0,0", "txeq=1,3,0", "txeq=2,0,0,0", "rxeq=1,0,0,-11", "rxeq=1,a,0,0"):
        st, d, _ = p.call(F.SETTINGS_PUT, F.setting(kv)); ok(st != F.OK, "%s accepted (%s)" % (kv, st), bad)
    t = C.cmd(s, "tx gate"); ok("mic noise gate ON, threshold -40 dBFS" in t and "7e072801" in t, "tx gate: %r" % t[-200:], bad)
    t = C.cmd(s, "tx eq"); ok("equalizer off 0/0/0 dB" in t and "7e08294a" in t, "tx eq: %r" % t[-200:], bad)
    t = C.cmd(s, "tx eq 3 -2 10"); ok("equalizer ON +3/-2/+10 dB" in t and "7e08b514" in t and "next voice key" in t, "tx eq 3 -2 10: %r" % t[-200:], bad)
    t = C.cmd(s, "tx eq 11 0 0"); ok("usage" in t, "tx eq 11 0 0: %r" % t[-120:], bad)
    t = C.cmd(s, "tx gate off"); ok("gate off" in t and "7e072800" in t, "tx gate off: %r" % t[-200:], bad)
    t = C.cmd(s, "tx gate 60"); ok("threshold -60 dBFS" in t and "7e073c00" in t, "tx gate 60: %r" % t[-200:], bad)
    t = C.cmd(s, "tx gate 90"); ok("usage" in t, "tx gate 90: %r" % t[-120:], bad)
    t = C.cmd(s, "tx gate on"); ok("7e073c01" in t, "tx gate on: %r" % t[-200:], bad)
    enable(p)
    b.pa.mic = 0.5
    C.cmd(s, "tx mode usb"); s.run_for(0.3)
    m = len(s.wlog)
    t = C.cmd(s, "tx key 3"); ok(sctxs(s), "key %r" % t[-160:], bad)
    ws = [w for _, w in s.wlog[m:]]
    ik = next((i for i, w in enumerate(ws) if w >> 24 == 0 and w & 0x800000), -1)
    ix = [ws.index(w) if w in ws else -1 for w in (0x7E020000, 0x7E068218, 0x7E073C01, 0x7E08B514)]
    ok(0 <= ix[0] < ix[1] < ix[2] < ix[3] < ik, "key-up order 7E 02 / 7E 06 / 7E 07 / 7E 08 / key word: %s, key at %d: %s" % (ix, ik, hx(ws[:12])), bad)
    m = len(s.wlog)
    t = C.cmd(s, "tx gate 50"); ok("applied now" in t, "tx gate 50 keyed: %r" % t[-120:], bad)
    t = C.cmd(s, "tx eq off"); ok("applied now" in t and "off +3/-2/+10 dB" in t, "tx eq off keyed: %r" % t[-160:], bad)
    s.run_for(0.1)
    ws = [w for _, w in s.wlog[m:]]
    ok(0x7E073201 in ws and 0x7E083514 in ws, "changes while keyed not sent: %s" % hx([w for w in ws if w >> 24 == 0x7E]), bad)
    s.run_for(1.0)
    t = C.cmd(s, "tx status")
    ok(re.search(r"gate ON thr -50 dBFS \(E63 3201\): gain 0\.00 dB \(E60\), detector -40\.00 dBFS \(E61\); EQ TX off \+3/-2/\+10 dB RX off 0/0/0 dB \(E62\); release mute 0", t),
       "tx status 23W line: %r" % t[-1200:], bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    ok(re.search(r"tx: gate ON thr -50 dBFS \(E63 3201\): gain 0\.00 dB", s.ram_log()), "un-key log 23W line: %s" % s.ram_log()[-600:], bad)
    # the receive equalizer: to the running receiver at once
    t = C.cmd(s, "rx eq"); ok("rx: equalizer off 0/0/0 dB" in t and "7e09294a" in t, "rx eq: %r" % t[-200:], bad)
    m = len(s.wlog)
    t = C.cmd(s, "rx eq 3 0 -3"); s.run_for(0.2)
    ok("ON +3/0/-3 dB" in t and "7e09b547" in t and 0x7E09B547 in [w for _, w in s.wlog[m:]], "rx eq 3 0 -3: %r %s" % (t[-200:], hx([w for _, w in s.wlog[m:] if w >> 24 == 0x7E])), bad)
    m = len(s.wlog)
    t = C.cmd(s, "rx eq off"); s.run_for(0.2)
    ok(0x7E093547 in [w for _, w in s.wlog[m:]], "rx eq off not sent: %s" % hx([w for _, w in s.wlog[m:] if w >> 24 == 0x7E]), bad)
    t = C.cmd(s, "rx eq 20 0 0"); ok("usage" in t, "rx eq 20 0 0: %r" % t[-120:], bad)
    m = len(s.wlog)
    st, d, _ = p.call(F.SETTINGS_PUT, F.setting("rxeq=1,0,0,0")); s.run_for(0.2)
    ok(st == F.OK and 0x7E09A94A in [w for _, w in s.wlog[m:]], "SETTINGS_PUT rxeq=1,0,0,0: %s %s" % (st, hx([w for _, w in s.wlog[m:] if w >> 24 == 0x7E])), bad)
    p.call(F.SETTINGS_PUT, F.setting("rxeq=0,0,0,0")); p.call(F.SETTINGS_PUT, F.setting("txeq=0,0,0,0"))
    C.cmd(s, "tx mode cw"); s.run_for(0.3)
    m = len(s.wlog)
    t = C.cmd(s, "tx key 2"); ok(sctxs(s), "cw key %r" % t[-160:], bad)
    ws = [w for _, w in s.wlog[m:]]
    ok(not any(w >> 16 in (0x7E07, 0x7E08) for w in ws), "CW key-up sends 7E 07 / 7E 08: %s" % hx(ws[:8]), bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_cessb():
    """20261225 (GitHub issue 12, IF-DSP 27E): CESSB. Settings txcessb (0 | 1, default 1 = on since 20261227, owner: measured on the radio) and txcessbl (1..12 dB, default 6), other values
    refused; console `tx cessb [on|off|<1..12>]`; every voice key-up sends 7E 0E mm dd after 7E 08 and before the key word - USB / LSB with
    bit 0 = the setting, AM / FM / the test tone with bit 0 clear (voice SSB with the microphone only); a change while keyed goes out at once
    (the IF-DSP takes the level at once, on / off from the next key); `tx status` has the CESSB line with E81 (running, on, level), E7F (gain
    now) and E80 (the largest reduction since the key); CW sends no 7E 0E"""
    import test_fw_console as C, re
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.3)
    for k, want in (("txcessb", b"txcessb=1"), ("txcessbl", b"txcessbl=6")):
        n = len(p.events)
        st, d, ans = p.call(F.SETTINGS_GET, F.setting(k))
        ok(st == F.OK and any(want in e[2] for e in p.events[n:] if e[0] == 0x8027), "%s default: %s %r" % (k, st, [e[2][:24] for e in p.events[n:] if e[0] == 0x8027]), bad)
    ok("rad_cessb" in s.syms and struct.unpack("<i", s.m.mem(s.syms["rad_cessb"], 4))[0] == 1, "MENU > Receiver > CESSB shows ON by default (app rad_cessb)", bad)   # 20261227
    for kv in ("txcessb=2", "txcessb=", "txcessbl=0", "txcessbl=13", "txcessbl=a", "txcessbl=6x"):
        st, d, _ = p.call(F.SETTINGS_PUT, F.setting(kv)); ok(st != F.OK, "%s accepted (%s)" % (kv, st), bad)
    t = C.cmd(s, "tx cessb"); ok("CESSB ON, level 6 dB" in t and "7e0e0106" in t, "tx cessb (20261227: on by default): %r" % t[-200:], bad)
    t = C.cmd(s, "tx cessb off"); ok("CESSB off, level 6 dB" in t and "7e0e0006" in t, "tx cessb off: %r" % t[-200:], bad)
    t = C.cmd(s, "tx cessb on"); ok("CESSB ON, level 6 dB" in t and "7e0e0106" in t and "next voice key" in t, "tx cessb on: %r" % t[-200:], bad)
    t = C.cmd(s, "tx cessb 9"); ok("level 9 dB" in t and "7e0e0109" in t, "tx cessb 9: %r" % t[-200:], bad)
    t = C.cmd(s, "tx cessb 13"); ok("usage" in t, "tx cessb 13: %r" % t[-120:], bad)
    t = C.cmd(s, "tx cessb 0"); ok("usage" in t, "tx cessb 0: %r" % t[-120:], bad)
    t = C.cmd(s, "tx help"); ok("tx cessb on|off|<1..12>   CESSB" in t, "tx help: %r" % t[-400:], bad)
    t = C.cmd(s, "tx foo"); ok("cessb on|off|<1..12>" in t, "tx usage: %r" % t[-400:], bad)
    enable(p)
    b.pa.mic = 0.5
    def key_seq(mode, tag, secs=2):
        C.cmd(s, "tx mode %s" % mode); s.run_for(0.3)
        m = len(s.wlog)
        t = C.cmd(s, "tx key %d" % secs); ok(sctxs(s), "%s: key %r" % (tag, t[-160:]), bad)
        ws = [w for _, w in s.wlog[m:]]
        ik = next((i for i, w in enumerate(ws) if w >> 24 == 0 and w & 0x800000), -1)
        return ws, ik
    def unkey():
        s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    ws, ik = key_seq("usb", "USB", 3)
    ix = [ws.index(w) if w in ws else -1 for w in (0x7E020000, 0x7E068218, 0x7E072801, 0x7E08294A, 0x7E0E0109)]
    ok(0 <= ix[0] < ix[1] < ix[2] < ix[3] < ix[4] < ik, "USB key-up order 7E 02 / 06 / 07 / 08 / 0E 01 09 / key word: %s, key at %d: %s" % (ix, ik, hx(ws[:14])), bad)
    ok(len([w for w in ws[:max(ik, 0)] if w >> 16 == 0x7E0E]) == 1, "one 7E 0E before the key word: %s" % hx([w for w in ws if w >> 16 == 0x7E0E]), bad)
    m = len(s.wlog)
    t = C.cmd(s, "tx cessb 3"); s.run_for(0.1)
    ok("level 3 dB" in t and "level now, on / off from the next key" in t and 0x7E0E0103 in [w for _, w in s.wlog[m:]], "tx cessb 3 keyed: %r %s" % (t[-200:], hx([w for _, w in s.wlog[m:] if w >> 24 == 0x7E])), bad)
    m = len(s.wlog)
    st, d, _ = p.call(F.SETTINGS_PUT, F.setting("txcessb=0")); s.run_for(0.1)
    ok(st == F.OK and 0x7E0E0003 in [w for _, w in s.wlog[m:]], "txcessb=0 keyed: %s %s" % (st, hx([w for _, w in s.wlog[m:] if w >> 24 == 0x7E])), bad)
    st, d, _ = p.call(F.SETTINGS_PUT, F.setting("txcessb=1")); s.run_for(0.6)
    t = C.cmd(s, "tx status")
    ok(re.search(r"CESSB ON, level 3 dB \(txcessb / txcessbl; 7E 0E 01 03, voice USB / LSB only\); IF-DSP RUNNING this key, on, 3 dB \(E81\): gain now -6\.02 dB \(E7F\), max reduction -12\.04 dB since the key \(E80\)", t),
       "tx status CESSB line: %r" % t[-1600:], bad)
    unkey()
    t = C.cmd(s, "tx status"); ok(re.search(r"CESSB ON, level 3 dB .*IF-DSP RUNNING this key, on, 3 dB \(E81\)", t), "tx status after the un-key: %r" % t[-1600:], bad)
    ws, ik = key_seq("lsb", "LSB")
    ok(0x7E0E0103 in ws[:max(ik, 0)], "LSB: 7E 0E 01 03 before the key word: %s" % hx([w for w in ws if w >> 16 == 0x7E0E]), bad)
    unkey()
    for mode in ("am", "fm"):
        ws, ik = key_seq(mode, mode.upper())
        w0e = [w for w in ws[:max(ik, 0)] if w >> 16 == 0x7E0E]
        ok(w0e == [0x7E0E0003], "%s: 7E 0E %s before the key word (want 7E 0E 00 03: CESSB is voice SSB only)" % (mode.upper(), hx(w0e)), bad)
        m = len(s.wlog)
        p.call(F.SETTINGS_PUT, F.setting("txcessbl=4")); s.run_for(0.1)
        ok([w for _, w in s.wlog[m:] if w >> 16 == 0x7E0E] == [0x7E0E0004], "%s: a level change while keyed sends bit 0 clear: %s" % (mode.upper(), hx([w for _, w in s.wlog[m:] if w >> 16 == 0x7E0E])), bad)
        p.call(F.SETTINGS_PUT, F.setting("txcessbl=3"))
        unkey()
    C.cmd(s, "tx mode usb"); s.run_for(0.3)
    m = len(s.wlog)
    t = C.cmd(s, "tx key 2 tone"); ok(sctxs(s), "tone key %r" % t[-160:], bad)
    ws = [w for _, w in s.wlog[m:]]; ik = next((i for i, w in enumerate(ws) if w >> 24 == 0 and w & 0x800000), -1)
    ok([w for w in ws[:max(ik, 0)] if w >> 16 == 0x7E0E] == [0x7E0E0003], "USB test tone: 7E 0E %s (want 7E 0E 00 03)" % hx([w for w in ws if w >> 16 == 0x7E0E]), bad)
    unkey()
    ws, ik = key_seq("cw", "CW")
    ok(not any(w >> 16 == 0x7E0E for w in ws), "CW key-up sends 7E 0E: %s" % hx(ws[:10]), bad)
    unkey()
    p.call(F.SETTINGS_PUT, F.setting("txcessb=1")); p.call(F.SETTINGS_PUT, F.setting("txcessbl=6"))
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_mic_relmute():
    """v21: the mic PTT is read on the MIC audio conductor (SM p81: J251 -> R263 / R265 -> Q251; C252 -> IC251 RIN1): its release is a
    full-scale step on the audio. When the RAW line reads released while keyed by the mic (voice), the RT-core sends 7E 07 32 03 (mic-release
    mute) within a few ms - before the 50 ms release debounce and the un-key; logged once per over. A 40 ms drop while held sends 7E 07 32 03
    and then 7E 07 32 01 again (the mute taken back) and stays keyed; the switching window after the key-up (150 ms) is not acted on."""
    s, p = session(); bad = []; b = s.board
    P = (5, 5)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.2)
    b.pins[P] = 0; enable(p); s.run_for(0.3)
    b.pins[P] = 1; t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=2000, max_seconds=600)
    ok(sctxs(s), "mic PTT: not keyed", bad)
    m0 = len(s.wlog)
    b.pins[P] = 0; s.run_for(0.035); b.pins[P] = 1                    # the switching transient right after the key: no mute
    s.run_for(0.4)
    ok(not any(w >> 16 == 0x7E07 for _, w in s.wlog[m0:]), "7E 07 inside the switching window: %s" % hx([w for _, w in s.wlog[m0:] if w >> 24 == 0x7E]), bad)
    m = len(s.wlog)
    b.pins[P] = 0; s.run_for(0.040); b.pins[P] = 1                    # a 40 ms drop while held
    s.run_for(0.3)
    ws = [w for _, w in s.wlog[m:] if w >> 16 == 0x7E07]
    ok(sctxs(s) and ws[:2] == [0x7E072803, 0x7E072801], "40 ms drop: keyed %s, 7E 07 words %s (want 7e072803 7e072801)" % (sctxs(s), hx(ws)), bad)
    # v03: contact bounce (3 ms released, 3 ms pressed, 3 ms released, then pressed): ONE mute, lifted only once the line reads pressed for
    # 20 ms (v02 lifted it at the first pressed reading: the click, already in the delay line, went out)
    m = len(s.wlog)
    for v in (0, 1, 0): b.pins[P] = v; s.run_for(0.003)
    b.pins[P] = 1; tb = s.m.t(); s.run_for(0.3)
    wb = [(t, w) for t, w in s.wlog[m:] if w >> 16 == 0x7E07]
    ok(sctxs(s) and [w for _, w in wb][:2] == [0x7E072803, 0x7E072801] and wb[1][0] - tb >= 0.019, "bounce: keyed %s, 7E 07 words %s (want one 7e072803, 7e072801 >= 20 ms after the last press edge)" % (
        sctxs(s), [(round((t - tb) * 1000, 1), "%08x" % w) for t, w in wb]), bad)
    m = len(s.wlog); b.pa.mic = 0.5
    b.pins[P] = 0; t1 = s.m.t()
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t1 > 1.0, chunk=2000, max_seconds=600)
    t2 = s.m.t()
    tm = next((t for t, w in s.wlog[m:] if w == 0x7E072803), None)
    ok(tm is not None and tm - t1 < 0.003 and tm < t2 and not sctxs(s), "release: 7E 07 28 03 at %s ms, SCTXS low at %.1f ms" % (None if tm is None else round((tm - t1) * 1000, 1), (t2 - t1) * 1000), bad)
    ok(s.ram_log().count("mic muted in the IF-DSP (7E 07 28 03) ahead of the un-key") == 1, "release-mute log (once per over): %s" % s.ram_log()[-600:], bad)
    s.run_for(0.5)
    import re
    lm = re.search(r"release mute 3: latency max (\d+) ms, (\d+) by the interrupt; PTT-step mutes 0, step peak 0\.009 \(E68\)", s.ram_log())
    ok("(E62); release mute 3" in s.ram_log() and lm is not None and int(lm.group(1)) <= 3, "un-key log (3 mutes in this over: the 40 ms drop, the bounce, the release; v03 latency, E68): %s; 7E 07 words of the over %s" % (s.ram_log()[-300:], [(round((t - t1) * 1000, 1), "%08x" % w) for t, w in s.wlog[m0:] if w >> 16 == 0x7E07]), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_mic_split():
    """v17: the microphone monitor splits the 23O peak word E000001C at key + 300 ms: (a) a key-up transient (0.999 from the key on,
    never higher) -> "mic peak 0-300 ms 0.999", "after 300 ms no new max"; (b) a level that rises later (0.300, then 0.800 from
    +0.8 s) -> "NEW MAX 0.800" with its time; the voice detector counted after 300 ms; the split also in the log at the un-key"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    s.cl0_model = True
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.2)
    C.cmd(s, "tx enable on"); C.cmd(s, "tx mode usb"); s.run_for(0.3)
    b.pa.mic = 0.5
    s.e1c = lambda t: 0.999; s.t_key = None
    C.cmd(s, "tx key 2"); s.run_for(1.5)
    t = C.cmd(s, "tx status")
    ok("mic peak 0-300 ms 0.999" in t and "after 300 ms no new max" in t and "polls after 300 ms" in t, "transient: %r" % t[-600:], bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    ok("tx: mic peak 0-300 ms 0.999" in s.ram_log(), "split not in the log: %s" % s.ram_log()[-400:], bad)
    s.e1c = lambda t: 0.3 if t < 0.8 else 0.8; s.t_key = None
    C.cmd(s, "tx key 2"); s.run_for(1.6)
    t = C.cmd(s, "tx status")
    import re
    mt = re.search(r"NEW MAX 0\.800 at \+(\d+) ms", t)
    ok("mic peak 0-300 ms 0.300" in t and mt and 800 <= int(mt.group(1)) <= 1300, "late rise: %r" % t[-600:], bad)
    mv = re.search(r"voice det\. ON in (\d+) of (\d+) polls", t)
    ok(mv and int(mv.group(2)) >= 3 and int(mv.group(1)) == int(mv.group(2)), "voice detector after 300 ms: %r" % (mv.group(0) if mv else t[-300:]), bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_unlock():
    """v19 (owner 2026-12-14): transmit is unlocked at ANY frequency - outside the one table of standard bands (IARU R1 + Poland) only a
    warning. `tx tune 1` at power 100: 475 kHz (630 m, inside, below 1.8 MHz) keys with the POCV / DRIV of 100 % (the v17 25 % cap is
    gone) and the note "no LPF"; 15.0 MHz and 1.0 MHz (outside) key with "WARNING ... outside the IARU R1 amateur bands"
    (+ "no LPF" at 1.0 MHz) on the console, in the log and in `tx status` (count, last frequency), EV_TX_STATE ON with flags 1 / 3;
    14.1 MHz (inside) keys without a warning, flags 0; the 4 m edge 70.3 MHz: 70.25 inside, 70.4 outside (flags of the ARMED / off
    state follow SET_FREQ)"""
    import test_fw_console as C, re
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    C.cmd(s, "tx enable on")
    def tune(hz, pct=100):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.4)
        C.cmd(s, "tx power %d" % pct)
        p.drain()
        t = C.cmd(s, "tx tune 1")
        s.run_for(0.1); keyed = sctxs(s); fl = [i32(s, "rad_tx_flags")] if i32(s, "rad_tx_st") == 2 else []     # (EV_TX_STATE goes to the application's ring)
        st = C.cmd(s, "tx status") if keyed else ""
        s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
        p.drain(); lg = s.ram_log().splitlines()
        on = [l for l in lg if "tx: ON %d Hz" % hz in l and "power %d %%" % pct in l]
        warn = [l for l in lg if "tx: WARNING %d Hz" % hz in l]
        mm = re.search(r"POCV (\d+) DRIV (\d+)", on[-1]) if on else None
        return dict(t=t, keyed=keyed, st=st, on=on[-1] if on else "", warn=warn[-1] if warn else "", v=(int(mm.group(1)), int(mm.group(2))) if mm else None, fl=fl)
    r630 = tune(475000)
    r630q = tune(475000, 25)
    ok(r630["keyed"] and r630["v"] and r630q["v"] and r630["v"][0] > r630q["v"][0], "475 kHz power 100 %% keyed with POCV / DRIV %s > 25 %% %s (no cap)" % (r630["v"], r630q["v"]), bad)
    ok("capped" not in r630["t"] + r630["on"] and "no LPF" in r630["warn"] and "outside" not in r630["warn"] and r630["fl"] and all(f == 2 for f in r630["fl"]), "475 kHz: note %r, console %r, flags %s" % (r630["warn"], r630["t"][-160:], r630["fl"]), bad)
    r15 = tune(15000000)
    ok(r15["keyed"] and "outside the IARU R1 amateur bands" in r15["warn"] and "no LPF" not in r15["warn"] and "WARNING: outside the IARU R1 amateur bands" in r15["t"] and "POZA" not in r15["t"], "15.0 MHz: keyed %s, log %r, console %r" % (r15["keyed"], r15["warn"], r15["t"][-200:]), bad)
    ok(r15["fl"] and all(f == 1 for f in r15["fl"]) and "band outside the IARU R1 amateur bands" in r15["st"] and re.search(r"keyed outside the amateur bands 1 times \(last 15000000 Hz\)", r15["st"]), "15.0 MHz: flags %s, tx status %r" % (r15["fl"], r15["st"][:600]), bad)
    r1 = tune(1000000)
    ok(r1["keyed"] and "outside the IARU R1 amateur bands" in r1["warn"] and "no LPF" in r1["warn"] and "brak" not in r1["warn"] and r1["fl"] and all(f == 3 for f in r1["fl"]), "1.0 MHz: keyed %s, log %r, flags %s" % (r1["keyed"], r1["warn"], r1["fl"]), bad)
    r14 = tune(HZ)
    ok(r14["keyed"] and not r14["warn"] and "WARNING" not in r14["t"] and r14["fl"] and all(f == 0 for f in r14["fl"]) and "band 20m" in r14["st"], "14.1 MHz: keyed %s, warning %r, flags %s" % (r14["keyed"], r14["warn"], r14["fl"]), bad)
    for hz, want in ((70250000, 0), (70400000, 1), (HZ, 0)):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
        got = [i32(s, "rad_tx_flags")]
        ok((got and got[-1] == want) or (not got and want == 0 and hz == HZ), "SET_FREQ %d: EV_TX_STATE flags %s, want %d" % (hz, got, want), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_app_outband():
    """v19: the application keys outside the standard bands too (no "outside the ham bands" refusal): the TX key at 15.0 MHz transmits,
    rad_tx_flags = 1, rad_msg / the info line "TX outside the IARU R1 amateur bands", the TX label "TX!"; at 1.0 MHz "... - no LPF";
    at 14.1 MHz no warning"""
    import uirig as U
    s, p = session(); bad = []; b = s.board
    enable(p); s.run_for(0.3)
    U.key(s, U.K_MSCOPE)                            # 20261218 (owner: no TX tag on the home screen B): the TX key of the SCOPE screen (SCOPE.LAY, same place)
    for hz, flags, msg in ((15000000, 1, "TX outside the IARU R1 amateur bands"), (1000000, 3, "TX outside IARU R1 bands - no LPF"), (HZ, 0, None)):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.5)
        U.tap(s, *U.SCOPE_TX, after=0.2)
        t0 = s.m.t()
        s.m.run(until=lambda: (sctxs(s) and i32(s, "rad_tx_st") == 2) or s.m.t() - t0 > 3.0, chunk=20000, max_seconds=600)
        s.run_for(0.3)
        m = uicstr(s, "rad_msg")
        ok(sctxs(s) and i32(s, "rad_tx_st") == 2 and i32(s, "rad_tx_flags") == flags and (m == msg if msg else "outside" not in m),
           "%d Hz: keyed %s state %d flags %d msg %r (want %s / %r)" % (hz, sctxs(s), i32(s, "rad_tx_st"), i32(s, "rad_tx_flags"), m, flags, msg), bad)
        U.tap(s, *U.SCOPE_TX, after=0.6)
        ok(not sctxs(s), "%d Hz: TX key again did not un-key" % hz, bad)
        s.m.uc.mem_write(s.syms["rad_msg"], b"\0")
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_mic_bounce():
    """v15 (radio 2026-12-13: mic PTT keyed at 1182804, un-keyed at 1182859, keyed again at 1182927 = "clicks twice"): a bouncy mic PTT -
    contact chatter at the press, the line low for 35 ms right after the key-up (the MICBS / supply switching), a 40 ms drop 0.4 s later,
    chatter at the release and a 30 ms high pulse right after the un-key - is ONE transmission (one key-up, one un-key); a real short press
    (100 ms) keys for the minimum key time (250 ms) and is then un-keyed; a release is acted on within 50 ms debounce + the un-key"""
    s, p = session(); bad = []; b = s.board
    P = (5, 5)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.2)
    b.pins[P] = 0; enable(p); s.run_for(0.3)
    ok(u8(s, "tx_dbg_mic") == 2, "released: tx_dbg_mic %d" % u8(s, "tx_dbg_mic"), bad)
    n_on = len(on_lines(s))
    for dt, v in ((0.002, 1), (0.003, 0), (0.001, 1), (0.004, 0), (0.002, 1)):   # press chatter
        b.pins[P] = v; s.run_for(dt)
    b.pins[P] = 1
    t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=2000, max_seconds=600)
    ok(sctxs(s), "bouncy press: not keyed (%s)" % " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-300:], bad)
    b.pins[P] = 0; s.run_for(0.035); b.pins[P] = 1                    # the switching transient right after the key
    s.run_for(0.4)
    b.pins[P] = 0; s.run_for(0.040); b.pins[P] = 1                    # a 40 ms drop while held
    s.run_for(0.5)
    ok(sctxs(s) and len(on_lines(s)) == n_on + 1, "held with glitches: SCTXS %s, key-ups %d (%s)" % (sctxs(s), len(on_lines(s)) - n_on, " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-500:]), bad)
    for dt, v in ((0.003, 0), (0.002, 1), (0.004, 0), (0.001, 1)):    # release chatter
        b.pins[P] = v; s.run_for(dt)
    b.pins[P] = 0; t1 = s.m.t()
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t1 > 1.0, chunk=2000, max_seconds=600)
    ok(not sctxs(s) and s.m.t() - t1 < 0.1, "release: SCTXS low after %.0f ms" % ((s.m.t() - t1) * 1000), bad)
    s.run_for(0.02); b.pins[P] = 1; s.run_for(0.030); b.pins[P] = 0   # the switching transient right after the un-key
    s.run_for(1.5)
    ok(not sctxs(s) and len(on_lines(s)) == n_on + 1, "after the release: SCTXS %s, key-ups %d (want 1)" % (sctxs(s), len(on_lines(s)) - n_on), bad)
    # a real short press: keyed for the minimum key time, then un-keyed (logged)
    b.pins[P] = 1; t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=2000, max_seconds=600)
    tk = s.m.t()
    s.run_for(0.03); b.pins[P] = 0
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - tk > 1.5, chunk=2000, max_seconds=600)
    dk = s.m.t() - tk
    ok(not sctxs(s) and 0.24 <= dk <= 0.4, "short press: keyed %.0f ms, want the minimum 250 ms (+ un-key)" % (dk * 1000), bad)
    ok("held to the minimum key time" in s.ram_log(), "the held release not logged", bad)
    s.run_for(1.0)
    ok(len(on_lines(s)) == n_on + 2 and not sctxs(s), "key-ups %d, want 2" % (len(on_lines(s)) - n_on), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_app():
    """the application: TX enable gate (RAM only: txenable=0 after power-on; the TX key then says "TX disabled: not enabled ..." and
    nothing transmits); TX enabled: the status bar's TX key (tap) = transmit in the receiver's mode (USB), the label red ("TX", state 2),
    the meter widget on Po with Po / SWR / ALC / Id from EV_METER, the sub-CPU's TX LED (FC 02 06 FE in mode 0) and the green RX LED
    (FC 02 01 FE) back after; tap again = receive; held = TUNE (the adjust-mode carrier words); RF power from MENU (rad_tx_pct) in TX_ARM;
    the lease kept by the application's TX_HEARTBEAT (keyed 2 s with PTT heartbeat 500 ms); txenable=0 while ON = un-keyed (BAN)"""
    s, p = session(); bad = []; b = s.board
    st, d, ans = p.call(F.SETTINGS_GET, F.setting("txenable"))
    ok(st == F.OK and any(b"txenable=0" in e[2] for e in p.events if e[0] == 0x8027), "txenable after power-on: %s" % st, bad)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.4)
    import uirig as U
    U.key(s, U.K_MSCOPE)                            # 20261218 (owner: no TX tag on the home screen B): the TX key of the SCOPE screen (SCOPE.LAY, same place)
    U.tap(s, *U.SCOPE_TX)
    ok(uicstr(s, "rad_msg").startswith("TX disabled: not enabled") and not sctxs(s), "TX key without txenable: msg %r" % uicstr(s, "rad_msg"), bad)
    enable(p); s.run_for(0.3)
    ok(i32(s, "rad_tx_en") == 1, "the application did not see txenable (EV_TX_STATE ban)", bad)
    b.pa.mic = 1.0                                  # (v19: mic gain default 25 % = 0x40: drive = mic x 0x40 / 0x80 = 0.5, as 0.5 x 0x80 / 0x80 before)
    k = len(b.sub.frames_all)
    U.tap(s, *U.SCOPE_TX, after=0.2)
    t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    ok(sctxs(s), "TX key: not keyed (msg %r, log %s)" % (uicstr(s, "rad_msg"), " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-400:]), bad)
    s.run_for(2.0)                                  # (2 s keyed: the application's TX_HEARTBEAT keeps the 500 ms lease)
    ok(sctxs(s) and i32(s, "rad_tx_st") == 2, "TX key: dropped after 2 s (state %d, drop %d)" % (i32(s, "rad_tx_st"), u8(s, "tx_dbg_drop")), bad)
    ok(b.ifdsp.p.get(0, 0) == 0x00800512, "TX key: word 00 %08x (USB state 3)" % b.ifdsp.p.get(0, 0), bad)
    # 20261216v06 (owner, radio v04: the S-meter did not switch to the power meter): the meter SHOWN is Po while ON (rad_meter_shown()),
    # the operator's choice rad_meter_sel stays S; the meter's scale row (6) and value text (row 8) say Po with a reading
    s.run_for(0.3)
    r6, r8 = U.row(s, 6), U.row(s, 8)
    ok(i32(s, "rad_meter_sel") == 0 and r6.startswith("Po ") and r8.startswith("Meter Po ") and not r8.startswith("Meter Po 0.0W"),
       "meter shown while ON: choice %d (want S = 0 kept), scale %r, value %r (want Po, nonzero)" % (i32(s, "rad_meter_sel"), r6, r8), bad)
    po, swr, alc, idm = i32(s, "rad_mval", 1), i32(s, "rad_mval", 2), i32(s, "rad_mval", 3), i32(s, "rad_mval", 5)
    ok(po > 0 and 10 <= swr <= 15 and idm > 0 and 0 <= alc <= 100, "TX meters Po %d (0.1 W) SWR %d (x10) ALC %d %% Id %d mA" % (po, swr, alc, idm), bad)
    fr = frames_since(s, k)
    ok("fc0206fe" in fr, "TX LED frame FC 02 06 FE not sent: %s" % fr[-12:], bad)
    k2 = len(b.sub.frames_all)
    U.tap(s, *U.SCOPE_TX, after=0.0); t0 = s.m.t()      # v25: the un-key time measured (release of the touch -> SCTXS low, state 1)
    s.m.run(until=lambda: (not sctxs(s) and i32(s, "rad_tx_st") == 1) or s.m.t() - t0 > 2.0, chunk=5000, max_seconds=600); dt = s.m.t() - t0
    ok(dt <= 0.35, "TX key again: un-keyed after %.3f s (want <= 0.35: the 0.5 s of before with margin; RF off ~0.03 s, the state after the receiver restore)" % dt, bad)
    print("INFO fw-tx/app: TX key again -> un-keyed state after %.3f s" % dt)
    s.run_for(0.5 - min(dt, 0.5))
    ok(not sctxs(s) and i32(s, "rad_tx_st") == 1, "TX key again: still keyed (state %d)" % i32(s, "rad_tx_st"), bad)
    s.run_for(0.2); r6 = U.row(s, 6)
    ok(i32(s, "rad_meter_sel") == 0 and i32(s, "rad_mval", 1) == 0 and r6.startswith("S "), "meter after TX: choice %d, Po %d, scale %r (want S)" % (i32(s, "rad_meter_sel"), i32(s, "rad_mval", 1), r6), bad)
    ok(any(f in ("fc0201fe", "fc0205fe") for f in frames_since(s, k2)), "RX LED (FC 02 01 FE; 05 = + TEMP_PWS of the charge manager, 20261216) not back after TX: %s" % frames_since(s, k2)[-8:], bad)
    # TUNE (held), RF power 30 %
    s.m.uc.mem_write(s.syms["rad_tx_pct"], struct.pack("<i", 30))     # (MENU > Receiver > RF power 30 %)
    n = len(b.dspfpga.words)
    U.tap(s, *U.SCOPE_TX, hold=1.3, after=0.3)            # (v04: TUNE after a 1 s hold)
    t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    s.run_for(0.2)
    w = words(s, n)
    ok(sctxs(s) and tt.DSP_KEY[1] in w and 0x22040413 in w, "TUNE (held): carrier words not seen %s" % hx(w[:12]), bad)
    ok("power 30 %" in s.ram_log(), "RF power 30 %% not in the key-up line", bad)
    st, d, _ = p.call(F.SETTINGS_PUT, F.setting("txenable=0")); s.run_for(0.4)
    ok(not sctxs(s) and u8(s, "tx_dbg_state") == 0 and i32(s, "rad_tx_en") == 0, "txenable=0 while ON: SCTXS %s state %d" % (sctxs(s), u8(s, "tx_dbg_state")), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_meter_release():
    """v05 (radio 20261215v05: after EVERY transmission - mic PTT or CALL = MOX, even a silent SSB key with Po ~0 W - the meter slammed to
    full scale at the release; no RF burst on the analyzer). The S-meter (needle of MT_S, integrated all the time) never goes past its
    receive level around a transmission: the TX EV_METER (s_raw 0, dbm_x10 0) is never taken for an S reading - not the first one, sent by
    tx_poll before the EV_TX_STATE 2 of the same pass - and after the release the receiver's meter / squelch / PAVG wait out the settle
    window (rx.c RX_SETTLE_MS) then resume from a fresh reading; the needle goes back to the station's level"""
    import uirig as U
    s, p = session(mon=False); bad = []; b = s.board          # (the radio's default: no monitor batch while keyed)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.4)
    enable(p); s.run_for(1.0)
    MT_S = 0
    def ndl(): return i32(s, "rad_needle_pm", MT_S)
    def dbm(): return i32(s, "dbm10_last")
    pre_n, pre_d = ndl(), dbm()
    ok(i32(s, "rad_meter_sel") == MT_S and 200 <= pre_n <= 800 and -900 <= pre_d <= -500, "before TX: S needle %d pm, %d dBm x10 (want the station near S9)" % (pre_n, pre_d), bad)
    n_set = i32(s, "rx_settles")
    b.pa.mic = 0.0                                  # (the silent SSB key of the report: Po ~0 W)
    U.key(s, U.K_MSCOPE)                            # 20261218 (owner: no TX tag on the home screen B): the TX key of the SCOPE screen (SCOPE.LAY, same place)
    U.tap(s, *U.SCOPE_TX, after=0.0); t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=5000, max_seconds=600)
    ok(sctxs(s), "TX key: not keyed", bad)
    keyed_d, keyed_n = [], []
    for _ in range(80):                             # 0.8 s keyed: the S reading must not move (no TX meter taken for one)
        s.run_for(0.01); keyed_d.append(dbm()); keyed_n.append(ndl())
    ok(all(d == pre_d for d in keyed_d), "while keyed: the S reading changed %s (a TX EV_METER taken for an S one)" % sorted(set(keyed_d))[:6], bad)
    ok(max(keyed_n) <= pre_n + 30, "while keyed: the (hidden) S needle went to %d pm, %d before TX" % (max(keyed_n), pre_n), bad)
    U.tap(s, *U.SCOPE_TX, after=0.0); t0 = s.m.t()
    rel, pl = [], []
    while s.m.t() - t0 < 1.5:
        s.run_for(0.01); rel.append((round((s.m.t() - t0) * 1000), i32(s, "rad_meter_sel"), ndl(), dbm()))
        pl.append((round((s.m.t() - t0) * 1000), i32(s, "rad_tx_st"), struct.unpack("<I", s.m.mem(s.syms["rad_meter"] + 4, 4))[0]))
    ok(not sctxs(s) and i32(s, "rad_tx_st") == 1, "not un-keyed (state %d)" % i32(s, "rad_tx_st"), bad)
    shown = [n for t, m, n, d in rel if m == MT_S]
    ok(shown and max(shown) <= pre_n + 30, "after the release: S needle up to %d pm (before TX %d): %s" % (max(shown or [0]), pre_n, [r for r in rel if r[2] > pre_n + 30][:4]), bad)
    ok(all(d <= pre_d + 60 for t, m, n, d in rel), "after the release: an S reading of %d dBm x10 (before TX %d)" % (max(d for t, m, n, d in rel), pre_d), bad)
    t_rx = next((t for t, st, n in pl if st != 2), None); p_rx = next((n for t, st, n in pl if st != 2), 0)
    t_first = next((t for t, st, n in pl if st != 2 and n != p_rx), None)     # the first receive reading the application took after it
    ok(t_rx is not None and t_first is not None and t_first - t_rx >= 280, "the first S reading %s ms after the state went OFF (%s ms): want >= 280 (RX_SETTLE_MS 300 from give_back; the state reaches the application ~10 ms later)" % (t_first, t_rx), bad)
    ok(i32(s, "rx_settles") == n_set + 1, "receiver settle windows after the release: %d, want 1" % (i32(s, "rx_settles") - n_set), bad)
    ok(abs(rel[-1][2] - pre_n) <= 30 and abs(rel[-1][3] - pre_d) <= 30, "1.5 s after the release: S needle %d pm / %d dBm x10, before TX %d / %d" % (rel[-1][2], rel[-1][3], pre_n, pre_d), bad)
    if os.environ.get("MTR_TRACE"): print("TRACE", rel)
    print("INFO fw-tx/meter_release: before %d pm %d dBm x10; keyed max %d pm; after max %d pm, end %d pm %d dBm x10; state OFF at %s ms, first S reading at %s ms" % (pre_n, pre_d, max(keyed_n), max(shown or [0]), rel[-1][2], rel[-1][3], t_rx, t_first))
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_tune_stop():
    """v04 (owner, radio 20261215v03: an accidental touch on the small TX key started TUNE - a continuous carrier - and it could NOT be
    stopped: the radio was switched off). TUNE from the touch screen needs the TX key held 1 s (0.7 s: no carrier - the tap's MOX on
    release instead); a running TUNE stops within 0.5 s on EVERY stop action: the TX key tapped again, a touch anywhere else, the mic
    PTT pressed, EXIT, any other panel key (MENU), the POWER key (short press: the RT-core un-keys at once); the stop press does nothing
    else (MENU does not open the menu); TUNE is limited to 10 s whatever keyed it (the touch path: the 180 s time-out of voice before);
    CALL = MOX: a press keys the receiver's mode (USB, word 00 00800512), another press = receive; the application keeps servicing touch
    and keys while transmitting (the heartbeat stops with a stop: the lease cannot keep a carrier alive)"""
    import uirig as U
    s, p = session(); bad = []; b = s.board
    b.pins[(5, 5)] = 0                              # (the rig starts with the mic PTT pressed: released, so its later press is an edge)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.3)
    enable(p); s.run_for(0.3)
    U.key(s, U.K_MSCOPE)                            # 20261218 (owner: no TX tag on the home screen B): the TX key of the SCOPE screen (SCOPE.LAY, same place)
    def wait(cond, secs):
        t0 = s.m.t(); s.m.run(until=lambda: cond() or s.m.t() - t0 > secs, chunk=5000, max_seconds=600); return s.m.t() - t0
    def tune(tag):
        n = len(b.dspfpga.words)
        U.tap(s, *U.SCOPE_TX, hold=1.3, after=0.0)
        dt = wait(lambda: sctxs(s), 2.0); s.run_for(0.3)
        w = words(s, n)
        ok(sctxs(s) and tt.DSP_KEY[1] in w, "%s: TUNE (TX key held 1.3 s) not keyed: words %s msg %r" % (tag, hx(w[:8]), uicstr(s, "rad_msg")), bad)
        return sctxs(s)
    def stopped(tag, action, extra=None):
        if not tune(tag): return
        t0 = s.m.t(); action()
        dt = wait(lambda: not sctxs(s), 1.0)
        ok(not sctxs(s) and dt <= 0.5, "%s: TUNE still on %.2f s after the stop action (state %d, msg %r, log %s)" % (tag, dt, i32(s, "rad_tx_st"), uicstr(s, "rad_msg"), " | ".join(l for l in (s.ram_log().splitlines() + U.app_log(s)) if "radio:" in l or "app:" in l or "tx: ON" in l or "tx: OFF" in l or "ARM" in l)[-1500:]), bad)
        s.run_for(0.6)
        ok(not sctxs(s) and i32(s, "rad_tx_st") != 2, "%s: keyed again after the stop (state %d)" % (tag, i32(s, "rad_tx_st")), bad)
        if extra: extra(tag)
        print("INFO fw-tx/tune_stop: %s -> off after %.3f s" % (tag, dt))
    # 0.7 s on the TX key: no carrier (TUNE needs 1 s); the release is the tap = MOX in USB - then a tap stops it
    n = len(b.dspfpga.words)
    U.tap(s, *U.SCOPE_TX, hold=0.7, after=0.0); wait(lambda: sctxs(s), 1.5); s.run_for(0.3)
    w = words(s, n)
    ok(tt.DSP_KEY[1] not in w, "TX key held 0.7 s: the TUNE carrier words %s (want TUNE only after 1 s)" % hx(w[:8]), bad)
    if sctxs(s): U.tap(s, *U.SCOPE_TX, after=0.0); wait(lambda: not sctxs(s), 1.0)
    s.run_for(0.6)
    stopped("TX key again", lambda: U.tap(s, *U.SCOPE_TX, hold=0.15, after=0.0))
    stopped("touch elsewhere", lambda: U.tap(s, 240, 180, hold=0.15, after=0.0))
    def mic_press():
        b.pins[(5, 5)] = 1; s.run_for(0.15); b.pins[(5, 5)] = 0
    stopped("mic PTT pressed", mic_press)
    stopped("EXIT", lambda: (b.sub.set_keys(1 << 10), s.run_for(0.3), b.sub.set_keys(0)))
    def menu_not_opened(tag):
        ok(U.screen(s) not in ("MENU",), "%s: the stop press opened %s" % (tag, U.screen(s)), bad)
    stopped("MENU key", lambda: (b.sub.set_keys(1 << 3), s.run_for(0.3), b.sub.set_keys(0)), menu_not_opened)
    def power():
        t0 = s.m.t(); old = s.m.pwrk
        s.m.pwrk = lambda t: 0 if t0 <= t < t0 + 0.2 else 1
        s.run_for(0.25); s.m.pwrk = old
    stopped("POWER short", power)
    # TUNE hard limit 10 s (touch path)
    if tune("10 s limit"):
        dt = wait(lambda: not sctxs(s), 12.0)
        ok(not sctxs(s) and 9.5 <= dt <= 10.6 and u8(s, "tx_dbg_drop") == TXR["TIMEOUT"], "TUNE limit: off after %.2f s more, drop %d (want ~9.7 s, TIMEOUT)" % (dt, u8(s, "tx_dbg_drop")), bad)
        s.run_for(0.5)
    # CALL = MOX
    k0 = s.u32("ui_keys_seen")
    b.sub.set_keys(1 << 5); s.run_for(0.3); b.sub.set_keys(0)
    dt = wait(lambda: sctxs(s), 2.0); s.run_for(0.3)
    ok(sctxs(s) and b.ifdsp.p.get(0, 0) == 0x00800512 and i32(s, "rad_tx_tune") == 0, "CALL: not keyed in USB (word 00 %08x, tune %d, msg %r)" % (b.ifdsp.p.get(0, 0), i32(s, "rad_tx_tune"), uicstr(s, "rad_msg")), bad)
    s.run_for(1.5)
    ok(sctxs(s), "CALL: MOX dropped while held by the heartbeat", bad)
    b.sub.set_keys(1 << 5); s.run_for(0.3); b.sub.set_keys(0)
    dt = wait(lambda: not sctxs(s), 1.0); s.run_for(0.8)
    ok(not sctxs(s) and i32(s, "rad_tx_st") != 2, "CALL again: still keyed (state %d)" % i32(s, "rad_tx_st"), bad)
    ok(s.u32("ui_keys_seen") > k0, "keys not serviced while transmitting", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_console():
    """v13: the service console's transmit client (`tx enable|power|tune|mode|key|off|status`) goes through the API path: refused without
    TX enable (the reason printed, nothing keyed); `tx tune 2` at 20 %: the carrier words, keyed ~2 s, then PTT off by itself (ARMED); more
    than 10 s refused; `tx mode cw` sets the receiver to CW and `tx key 1` holds the CW key (00A10516) for 1 s; `tx status` prints the state,
    Po / SWR / ALC / Id and the word-00 log; a `tx tune 5` with the main loop stalled is dropped by the lease in the timer interrupt"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); s.run_for(0.2)
    t = C.cmd(s, "tx tune 2")
    ok("TX not enabled" in t and not sctxs(s), "tune without TX enable: %r" % t[-200:], bad)
    t = C.cmd(s, "tx enable on"); ok("TX enable ON" in t and u8(s, "tx_dbg_state") == 0, "enable: %r" % t[-120:], bad)
    t = C.cmd(s, "tx tune 11"); ok("1..10 s" in t and not sctxs(s), "tune 11 s: %r" % t[-120:], bad)
    C.cmd(s, "tx power 20")
    n = len(b.dspfpga.words)
    t = C.cmd(s, "tx tune 2"); t0 = s.m.t()
    ok("ON TUNE" in t and sctxs(s) and "power 20 %" in s.ram_log(), "tune 2: %r (%s)" % (t[-160:], s.ram_log()[-300:]), bad)
    ok(tt.DSP_KEY[1] in words(s, n), "carrier words: %s" % hx(words(s, n)[:10]), bad)
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 4.0, chunk=20000, max_seconds=600)
    dt = s.m.t() - t0
    ok(not sctxs(s) and 1.8 <= dt <= 2.4, "tune 2 s: SCTXS low after %.2f s" % dt, bad)
    s.run_for(1.0)
    ok(u8(s, "tx_dbg_state") == 1, "after the time: state %d" % u8(s, "tx_dbg_state"), bad)
    t = C.cmd(s, "tx status")
    ok("time over" in t and "word 00 log" in t and "Po " in t and "SWR" in t, "status: %r" % t[-400:], bad)
    t = C.cmd(s, "tx mode cw"); ok("mode cw" in t, "mode cw: %r" % t[-100:], bad)
    s.run_for(0.3)
    m0 = len(s.wlog)
    t = C.cmd(s, "tx key 1"); t0 = s.m.t()
    ok("ON mode" in t and sctxs(s), "key 1: %r (%s)" % (t[-200:], s.ram_log()[-300:]), bad)
    s.run_for(0.3)
    ok(any(w == 0x00A10516 for _, w in s.wlog[m0:]) and b.pa.mw() > 0, "CW key held: %s, power %.0f" % (hx([w for _, w in s.wlog[m0:] if w >> 24 == 0][:6]), b.pa.mw()), bad)
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 3.0, chunk=20000, max_seconds=600)
    ok(not sctxs(s) and s.m.t() - t0 <= 1.5, "key 1 s: SCTXS low after %.2f s" % (s.m.t() - t0), bad)
    s.run_for(1.0)
    C.cmd(s, "tx mode usb"); s.run_for(0.3)
    t = C.cmd(s, "tx tune 5"); t0 = s.m.t()
    ok(sctxs(s), "tune 5: not keyed %r" % t[-160:], bad)
    stall(s)
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 3.0, chunk=20000, max_seconds=600)
    ok(not sctxs(s) and s.m.t() - t0 < 1.2 and u8(s, "tx_dbg_drop") in (TXR["NOLEASE"], TXR["SUBCPU"]), "stalled during tune 5: SCTXS after %.2f s, drop %d pc %x exc %s wdt %s (%s)" % (s.m.t() - t0, u8(s, "tx_dbg_drop"), s.m.pc, getattr(s.m, "exc_log", None), s.wdt_reset_at, " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-700:]), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_panel_keys_tx():
    """v14 (radio 2026-12-13, v13: `tx tune 3` at 7.074 MHz, 0 % dropped after ~125 ms, "sub-CPU closed the gate (status e3"): the panel's
    key request every 100 ms (panel.c input_poll -> sub_keys) must not end the sub-CPU's hold. FC 0B 0C FE writes command byte 0B with bit 0
    clear = the TX bit off = diag.c:109 R_REQ. Console `tx power 0` + `tx tune 3` at 7.074 MHz: keyed the whole 3 s (SCTXS and the sub's
    TXS), the panel still asked for its keys while transmitting (with the TX bit kept: FC 0B 0D FE), the hold never dropped, PTT off by
    time (no interlock); keys pressed during the transmission still reach the application"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(7074000)); s.run_for(0.3)
    C.cmd(s, "tx enable on"); C.cmd(s, "tx power 0")
    k = len(b.sub.frames_all)
    t = C.cmd(s, "tx tune 3"); t0 = s.m.t()
    ok("ON TUNE" in t and sctxs(s) and b.sub.txs, "tune 3 at 7.074 MHz: %r (%s)" % (t[-160:], s.ram_log()[-300:]), bad)
    s.m.run(until=lambda: not sctxs(s) or not b.sub.txs or s.m.t() - t0 > 4.0, chunk=20000, max_seconds=600)
    dt = s.m.t() - t0
    txlog = " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-500:]
    ok(2.8 <= dt <= 3.4, "keyed only %.3f s (sub drops %s, drop %d): %s" % (dt, getattr(b.sub, "drops", []), u8(s, "tx_dbg_drop"), txlog), bad)
    fr = frames_since(s, k)
    kq = [x for x in fr if x.startswith("fc0b")]
    ok(len(kq) >= 20 and "fc0b0dfe" in kq, "panel key requests while transmitting: %d (%s), want FC 0B 0D FE (TX bit kept)" % (len(kq), sorted(set(kq))), bad)
    drops = [d for d in getattr(b.sub, "drops", []) if d[1] not in (R_SCTXS, R_OFF)]     # (SCTXS low / FD 22: the normal un-key)
    ok(not drops, "the sub-CPU closed the gate: %s" % drops, bad)
    s.run_for(1.0)
    ok(u8(s, "tx_dbg_state") == 1 and "interlock" not in txlog, "after the time: state %d (%s)" % (u8(s, "tx_dbg_state"), txlog), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_micbs_hold():
    """v22: MICBS (IC111 DA4 = the microphone's SUPPLY contact of J251, SM p81 - not the MIC bias, not the PTT detector, both fed from 3R3V)
    held at 255 whenever TX is enabled with the receiver in a voice mode: written in receive (a loan of the bus, IC111 channel 4 only)
    long before any key, never 0 across the overs (key-up and give-back write 255 to channel 4: no supply step at the key); 0 again when
    the receiver goes to CW, when TUNE is armed and when TX is disabled; a CW key-up keeps it 0 (stock)"""
    s, p = session(); bad = []; b = s.board
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.3)
    ok(dm(s, 4) == 0, "MICBS with TX disabled: %d" % dm(s, 4), bad)
    n0 = len(b.rfbus.dac_words)
    enable(p); s.run_for(0.4)
    w = b.rfbus.dac_words[n0:]
    ok(dm(s, 4) == 255 and ("DMSTB", 4, 255) in [x[:3] for x in w] and all(x[0] == "DPSTB" or x[1] in (4, 9, 12, 15) for x in w) and not sctxs(s) and u8(s, "tx_dbg_state") == 0,
       "TX enabled in USB (receive, not armed): MICBS %d, D/A words %s (want IC111 set-up + channel 4 = 255 only)" % (dm(s, 4), [x[:3] for x in w][:8]), bad)
    # v24: the BH2226 set-up words reach IC111 BEFORE its channel 4 word in receive (radio v22 / v23: the first key after power-up showed
    # the MICBS step - IC111 was set up only by the first key-up)
    dmw = [x[1:3] for x in w if x[0] == "DMSTB"]
    k4 = dmw.index((4, 255)) if (4, 255) in dmw else -1
    ok(k4 >= 3 and dmw[k4 - 3:k4] == [(9, 0), (12, 255), (15, 255)],
       "IC111 words in receive at TX enable: %s (want set-up 9=0, 12=255, 15=255, then channel 4 = 255)" % dmw[:8], bad)
    ok("tx: MICBS 255 in receive" in s.ram_log(), "log: %s" % s.ram_log()[-300:], bad)
    n1 = len(b.rfbus.dac_words)
    b.pa.mic = 0.5
    st, d, _ = arm(p, mode=API_MODE["USB"]); ok(st == F.OK, "ARM USB %s %s" % (st, d), bad)
    for k in range(2):
        st, d, _ = ptt(p, 1); s.run_for(0.3)
        ok(st == F.OK and sctxs(s) and dm(s, 4) == 255, "over %d keyed: %s MICBS %d" % (k, st, dm(s, 4)), bad)
        st, d, _ = ptt(p, 0); s.run_for(0.4)
        ok(not sctxs(s) and dm(s, 4) == 255, "after over %d (receive): MICBS %d" % (k, dm(s, 4)), bad)
    z = [x[2] for x in b.rfbus.dac_words[n1:] if x[0] == "DMSTB" and x[1] == 4]
    ok(z and all(v == 255 for v in z), "MICBS words across two overs: %s (want 255 only: no 0 -> 255 step at the key)" % z[:8], bad)
    p.call(F.TX_ABORT); p.call(F.SET_MODE, F.mode(API_MODE["CW"], 2)); s.run_for(0.5)
    ok(dm(s, 4) == 0, "receiver in CW: MICBS %d (want 0)" % dm(s, 4), bad)
    st, d, _ = arm(p, mode=API_MODE["CW"]); st2, d2, _ = ptt(p, 1); s.run_for(0.3)
    ok(st == F.OK and sctxs(s) and dm(s, 4) == 0, "CW keyed: %s %s MICBS %d (want 0)" % (st, st2, dm(s, 4)), bad)
    ptt(p, 0); s.run_for(0.4); p.call(F.TX_ABORT)
    p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.5)
    ok(dm(s, 4) == 255, "receiver back in USB: MICBS %d" % dm(s, 4), bad)
    st, d, _ = arm(p); s.run_for(0.5)
    ok(st == F.OK and dm(s, 4) == 0, "TUNE armed: %s MICBS %d (want 0)" % (st, dm(s, 4)), bad)
    p.call(F.TX_ABORT); s.run_for(0.5)
    ok(dm(s, 4) == 255, "TUNE disarmed: MICBS %d (want 255 again)" % dm(s, 4), bad)
    enable(p, 0); s.run_for(0.5)
    ok(dm(s, 4) == 0, "TX disabled: MICBS %d" % dm(s, 4), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


class TxScopeSharc(ti.MSharc):
    """v22: the panorama frames of our program (as test_m_radio.ScopeSharc) and, while word 00 has bit 23 (23Y), the TRANSMIT monitor:
    frame flag bit 3, the transmit output on the receiver's bin axis - the 7E 02 03 test tone at +1 kHz (USB) / -1 kHz (LSB) = bin 125 /
    115 at (20 log10(0.175 / 32) + 160) x 2 = 229 (dsp/tools/cosim.py txscope measures the real program)"""
    def _tick(self):
        ti.MSharc._tick(self)
        if self.state != "running": return
        rb = self.b.rxm.b
        w = rb.ifdsp.p.get(0x6C, 0); rate = (w >> 16) & 0xFF
        if not rate: return
        now = self.b.now()
        if now < getattr(self, "sc_next", 0.0): return
        self.sc_next = now + 1.0 / (10 * rate); self.sc_seq = (getattr(self, "sc_seq", 0) + 1) & 0xFF
        span = (w >> 8) & 3
        w00 = rb.ifdsp.p.get(0x00, 0)
        if w00 & 0x800000 and not w00 & 0x400000:
            bins = [0] * 240
            if getattr(rb.pa, "txmm", 0) == 3:
                k = 120 + (-1 if (rb.ifdsp.p.get(0x22, 0) >> 16 & 0xFF) == 0x01 else 1) * int(round(1000 / (tr.SPAN_HZ[span] / 240.0)))
                if 0 <= k < 240: bins[k] = 229
            words = [((0xC0 | span) << 24) | (self.sc_seq << 16) | 60 << 8 | 8]
            for i in range(0, 240, 4): words.append(bins[i] << 24 | bins[i + 1] << 16 | bins[i + 2] << 8 | bins[i + 3])
            rb.scope_tx_sent = getattr(rb, "scope_tx_sent", 0) + 1
        else:
            words, _ = tr.scope_frame(self.b.rxm, span, self.sc_seq)
        rb.scope_sent = getattr(rb, "scope_sent", 0) + 1
        self.pending.extend((now + dsprig.Q_W, x) for x in words + [0, 0])


@test
def t_txscope():
    """v22 (owner request): the transmitted signal on the scope / waterfall. Receive: the panorama shows the station at +3 kHz (bin 135),
    frame flag bit 3 clear. `tx key 3 tone` in USB with the application's scope open: the scope word 6C goes to the IF-DSP again after the
    key-up and its frames (23Y: the transmit output, flag bit 3) reach the scope ring: the RT-core's last frame and the application's
    waterfall line peak at bin 125 = the carrier (the dial, bin 120) + 1 kHz, i.e. USB to the right of the dial; the debug reads of the
    monitor still get their answers (frames read in between). After the un-key: the receiver's frames again (flag clear, the station in
    bin 135 at the level of before), the transmit frames stop"""
    import test_fw_console as C
    s, p = session(stations=((HZ + 3000, -73.0),)); bad = []; b = s.board
    b.dspfpga.sharc.__class__ = TxScopeSharc
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(1.5)
    last = lambda: list(s.m.mem(s.syms["rx_scope_last"], 240))
    pk = lambda bins: max(range(240), key=lambda i: bins[i])
    f0 = rxrig.u32(s, "rx_scope_frames")
    b0 = last(); fl0 = u8(s, "rx_scope_last_flags")
    ok(f0 > 3 and pk(b0) == 135 and not fl0 & 8, "receive before: %d frames, peak bin %d = %d, flags %x (want 135, flag 3 clear)" % (f0, pk(b0), b0[pk(b0)], fl0), bad)
    enable(p)
    C.cmd(s, "tx mode usb"); s.run_for(0.3)
    t = C.cmd(s, "tx key 3 tone"); ok(sctxs(s), "key %r" % t[-160:], bad)
    s.run_for(1.5)
    ntx = rxrig.u32(s, "rx_scope_tx_frames")
    bt = last(); flt = u8(s, "rx_scope_last_flags"); hl = list(s.m.mem(s.syms["rad_hist_last"], 240))
    ok(sctxs(s) and ntx >= 5 and flt & 8 and pk(bt) == 125 and bt[125] == 229 and bt[135] == 0, "keyed (USB, 1 kHz test tone): %d transmit frames, "
       "last frame flags %x, peak bin %d = %d, bin 135 = %d (want >= 5, flag 3, bin 125 = 229: carrier + 1 kHz right of the dial)" % (ntx, flt, pk(bt), bt[pk(bt)], bt[135]), bad)
    ok(pk(hl) == 125 and hl[125] >= 200, "application waterfall line while keyed: peak bin %d = %d (want 125)" % (pk(hl), hl[pk(hl)]), bad)
    st = C.cmd(s, "tx status")
    ok("gate ON thr -40 dBFS (E63 2801)" in st and "TX scope on, frames" in st, "tx status while the transmit monitor runs (debug reads answered): %r" % st[-700:], bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(1.5)
    n2 = rxrig.u32(s, "rx_scope_tx_frames")
    b1 = last(); fl1 = u8(s, "rx_scope_last_flags")
    ok(pk(b1) == 135 and b1[135] == b0[135] and not fl1 & 8 and rxrig.u32(s, "rx_scope_frames") > f0 + ntx, "after the un-key: peak bin %d = %d (before %d), "
       "flags %x, frames %d (want the receiver's again)" % (pk(b1), b1[pk(b1)], b0[135], fl1, rxrig.u32(s, "rx_scope_frames")), bad)
    s.run_for(0.5)
    ok(rxrig.u32(s, "rx_scope_tx_frames") == n2, "transmit frames after the un-key: %d -> %d" % (n2, rxrig.u32(s, "rx_scope_tx_frames")), bad)
    # v25: the monitor's debug words spread over main-loop passes: with the TX scope on, the FD 31 keep-alive gap stays < 100 ms (v24: 213 ms
    # against the sub-CPU's 250 ms trip) and no monitor pass lasts more than ~20 ms; 7E 05 00 02 (DAC headroom) went out with the key-up
    kg, pm, ap = rxrig.u32(s, "tx_dbg_ka_gap_max_ms"), rxrig.u32(s, "tx_dbg_pass_max_ms"), rxrig.u32(s, "app_poll_us_max")
    ok(0 < kg < 100 and pm <= 70, "keep-alive gap max %d ms (want < 100), longest monitor pass %d ms (want <= 70 - 20261218v18: 63 ms once the SCOPE MODE key shows the mode (bind=mode; within 60 with the fixed text MODE on the same build - the drawing order of the pass, not the monitor); v03: was 50; 53..55 ms with 20261215v03 in the emulator and 78 ms with the v02 transmit scale on the same build, i.e. it moves with the application's scope drawing, not with the monitor; the radio read 14 ms on 20261215v01: one debug word with up to 2 panorama frames, the emulator's link timing; keep-alives excluded); app pass max %d us" % (kg, pm, ap), bad)
    ok(0x7E05000E in s.board.dspfpga.words, "7E 05 00 0E (DAC headroom 2 dB + 12 dB on HF, v02; USB) not sent: %s" % hx([w for w in s.board.dspfpga.words if w >> 16 == 0x7E05]), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad



@test
def t_txscope3d():
    """v03 (radio v02: in 3D, pressing PTT turned the surface yellow / red): the 3D surface keyed. The transmit scale's peak reference is at
    least the SSB PEP ceiling's bin 237 (a 1 kHz tone at bin 229: the reference stays 237 - a silent key is no longer scaled up); each 3D
    history row keeps the floor it was taken with (the receive rows are not redrawn on the transmit scale, nor the transmit rows later on
    the receive one); after the un-key the receive scale again. The FD 31 keep-alive while keyed in 3D stays well under the sub-CPU's 250 ms"""
    import test_fw_console as C
    s, p = session(stations=((HZ + 3000, -73.0),)); bad = []; b = s.board
    b.dspfpga.sharc.__class__ = TxScopeSharc
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(1.0)
    s.m.uc.mem_write(s.syms["rad_scope3d"], struct.pack("<I", 1)); s.run_for(1.0)
    i32 = lambda n: struct.unpack("<i", bytes(s.m.mem(s.syms[n], 4)))[0]
    fl_rx = i32("rad_scope_floor"); f3 = rxrig.u32(s, "rad_3d_frames")
    enable(p); C.cmd(s, "tx mode usb"); s.run_for(0.3)
    t = C.cmd(s, "tx key 3 tone"); ok(sctxs(s), "key %r" % t[-160:], bad)
    s.run_for(1.5)
    fl_tx = i32("rad_scope_floor"); pk16 = i32("rad_scope_txpk16")
    h3 = struct.unpack("<96h", bytes(s.m.mem(s.syms["h3fl"], 192)))
    ok(pk16 == 237 * 16 and fl_tx > fl_rx + 20 and rxrig.u32(s, "rad_3d_frames") > f3 + 5 and any(abs(v - fl_rx) <= 3 for v in h3) and fl_tx in h3,
       "transmit scale: peak ref %d / 16 (want 237: the PEP ceiling; the tone is 229), floor RX %d -> TX %d, 3D frames %d, 3D history floors kept per row: %s" % (
           pk16, fl_rx, fl_tx, rxrig.u32(s, "rad_3d_frames") - f3, sorted(set(h3))), bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(1.5)
    ok(i32("rad_scope_txpk16") == -1 and abs(i32("rad_scope_floor") - fl_rx) <= 3, "after the un-key: txpk16 %d, floor %d (receive %d)" % (i32("rad_scope_txpk16"), i32("rad_scope_floor"), fl_rx), bad)
    kg = rxrig.u32(s, "tx_dbg_ka_gap_max_ms")
    ok(0 < kg < 200, "keep-alive gap max keyed in 3D %d ms (want < 200; the sub-CPU trips at 250)" % kg, bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


class TxScopeLoopSharc(TxScopeSharc):
    """20261216v06 (owner, radio v04 keyed in 3D: the scope turned all red): while keyed the frames come WITHOUT flag bit 3 and
    at a loop-back level far above the receiver's noise (every bin ~200, the tone at bin 125 = 250) - the case the transmit scale
    did not catch (it keyed on the flag only)"""
    def _tick(self):
        rb = self.b.rxm.b
        w00 = rb.ifdsp.p.get(0x00, 0)
        if not (w00 & 0x800000 and not w00 & 0x400000): return TxScopeSharc._tick(self)
        ti.MSharc._tick(self)
        if self.state != "running": return
        w = rb.ifdsp.p.get(0x6C, 0); rate = (w >> 16) & 0xFF
        if not rate: return
        now = self.b.now()
        if now < getattr(self, "sc_next", 0.0): return
        self.sc_next = now + 1.0 / (10 * rate); self.sc_seq = (getattr(self, "sc_seq", 0) + 1) & 0xFF
        span = (w >> 8) & 3
        bins = [200 + (i * 7) % 5 for i in range(240)]; bins[125] = 250
        words = [((0xC0 | span) << 24) | (self.sc_seq << 16) | 60 << 8 | 0]
        for i in range(0, 240, 4): words.append(bins[i] << 24 | bins[i + 1] << 16 | bins[i + 2] << 8 | bins[i + 3])
        self.pending.extend((now + dsprig.Q_W, x) for x in words + [0, 0])


@test
def t_txscope_loop():
    """20261216v06: frames while keyed WITHOUT the transmit flag and at a loop-back level (TxScopeLoopSharc), 3D on: every frame while
    transmitting takes the transmit scale (peak 10 dB under the top, the floor never under 3 dB above the frame's median): fewer than
    10 % of the bins above 90 % of the colour range (before: the receiver's floor - every bin at the top: the red surface); after the
    un-key the receiver's floor again (within 3 units), the transmit trackers reset"""
    import test_fw_console as C
    s, p = session(stations=((HZ + 3000, -73.0),)); bad = []; b = s.board
    b.dspfpga.sharc.__class__ = TxScopeLoopSharc
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(1.0)
    s.m.uc.mem_write(s.syms["rad_scope3d"], struct.pack("<I", 1)); s.run_for(1.0)
    fl_rx = i32(s, "rad_scope_floor")
    rng = (30, 45, 60, 75)[i32(s, "rad_scope_range") & 3]
    enable(p); C.cmd(s, "tx mode usb"); s.run_for(0.3)
    t = C.cmd(s, "tx key 3 tone"); ok(sctxs(s), "key %r" % t[-160:], bad)
    s.run_for(1.5)
    fl_tx = i32(s, "rad_scope_floor"); hl = list(s.m.mem(s.syms["rad_hist_last"], 240)); sb = list(s.m.mem(s.syms["rad_scope_bins"], 240))
    lev = [max(0, min(255, (v - fl_tx) * 255 // (2 * rng))) for v in sb]
    hot = sum(1 for v in lev if v > 230)
    ok(sctxs(s) and max(sb) == 250 and hot < 24 and lev[125] > 60, "keyed, unflagged loop-back frames: floor RX %d -> TX %d, range %d dB, bins above 90 %%: %d of 240 (want < 24), "
       "tone level %d (want > 60 = visible), waterfall line max %d" % (fl_rx, fl_tx, rng, hot, lev[125], max(hl)), bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(1.5)
    ok(i32(s, "rad_scope_txpk16") == -1 and i32(s, "rad_scope_txmed16") == -1 and abs(i32(s, "rad_scope_floor") - fl_rx) <= 3,
       "after the un-key: txpk16 %d txmed16 %d floor %d (receive %d)" % (i32(s, "rad_scope_txpk16"), i32(s, "rad_scope_txmed16"), i32(s, "rad_scope_floor"), fl_rx), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_txatt():
    """v03 (coordinator: our two-tone IMD3 vs stock): `tx att <0..30>` - a debug digital transmit attenuation on top of the DAC headroom,
    RAM only, from the next key: the key-up's 7E 05 00 LL = 2 + 12 (HF) + att; `tx att 31` / `tx att x` refused; `tx status` shows it"""
    import test_fw_console as C
    s, p = session(); bad = []
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(1.0)
    enable(p); C.cmd(s, "tx mode usb"); s.run_for(0.3)
    t = C.cmd(s, "tx att 31"); ok("usage" in t, "tx att 31: %r" % t[-160:], bad)
    t = C.cmd(s, "tx att x"); ok("usage" in t, "tx att x: %r" % t[-160:], bad)
    t = C.cmd(s, "tx att 12"); ok("debug transmit attenuation 12 dB" in t, "tx att 12: %r" % t[-200:], bad)
    for att, ll in ((12, 26), (0, 14), (30, 44)):
        C.cmd(s, "tx att %d" % att)
        m = len(s.wlog)
        t = C.cmd(s, "tx key 1 twotone"); ok(sctxs(s), "key %r" % t[-160:], bad)
        ws = [w for _, w in s.wlog[m:] if w >> 16 == 0x7E05]
        st = C.cmd(s, "tx status")
        ok(ws == [0x7E050000 | ll] and ("tx: debug attenuation (tx att) %d dB, 7E 05 00 LL of the last key %d dB" % (att, ll)) in st,
           "att %d: 7E 05 words %s (want %08x), status %r" % (att, hx(ws), 0x7E050000 | ll, [l for l in st.splitlines() if "attenuation" in l]), bad)
        s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    t = C.cmd(s, "tx help"); ok("tx att <0..30>" in t, "tx help: %r" % t[-300:], bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_v23():
    """v23: `tx key <s> twotone` sends 7E 02 03 04 (IF-DSP 25A two-tone 700 + 1900 Hz) before the key word and says TWO-TONE; the un-key
    sends the RF ramp-down word 00 (bit 4 off) >= 9 ms before the tone-off 7E 02 00 00 (25A falls S-shaped over 8 ms: no step at full RF);
    `tx help` lists twotone / scope; `tx scope nodraw`: the transmit monitor's frames are read and dropped (none reach the scope ring),
    `tx scope off`: no 6C word while keyed; console `freq`: the frequency / mode now, `freq 14074000 usb` tunes through the UI path
    (SET_FREQ + SET_MODE: the receiver follows), `freq 10` and `freq 7074000 foo` are refused"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    b.dspfpga.sharc.__class__ = TxScopeSharc
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(1.0)
    t = C.cmd(s, "tx help"); ok("twotone" in t and "tx scope on|off|nodraw" in t, "tx help: %r" % t[-400:], bad)
    enable(p); C.cmd(s, "tx mode usb"); s.run_for(0.5)
    m = len(s.wlog)
    t = C.cmd(s, "tx key 2 twotone"); t0 = s.m.t()
    ws = [w for _, w in s.wlog[m:]]
    ik = next((i for i, w in enumerate(ws) if w >> 24 == 0 and w & 0x800000), -1)
    ok(sctxs(s) and "TWO-TONE" in t and 0 <= ik and 0x7E020304 in ws[:ik], "key 2 twotone: %r %s" % (t[-200:], hx(ws[:max(ik, 0) + 2])), bad)
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 4.0, chunk=20000, max_seconds=600); s.run_for(0.5)
    wl = s.wlog[m:]
    iu = max((i for i, (_, w) in enumerate(wl) if w >> 24 == 0 and w & 0x800000 and not w & 0x10), default=-1)
    i7 = max((i for i, (_, w) in enumerate(wl) if w == 0x7E020000), default=-1)
    dt = (wl[i7][0] - wl[iu][0]) if 0 <= iu < i7 else -1
    ok(not sctxs(s) and 0 <= iu < i7 and dt >= 0.009, "un-key: ramp word at %d, tone off at %d, %.1f ms later (want >= 9)" % (iu, i7, dt * 1000), bad)
    C.cmd(s, "tx scope nodraw"); f0 = rxrig.u32(s, "rx_scope_tx_frames")
    t = C.cmd(s, "tx key 2 tone"); s.run_for(1.2)
    d = rxrig.u32(s, "rx_scope_tx_dropped"); f1 = rxrig.u32(s, "rx_scope_tx_frames")
    ok(d >= 3 and f1 == f0, "tx scope nodraw: %d dropped, forwarded %d -> %d (want >= 3 dropped, none forwarded)" % (d, f0, f1), bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    C.cmd(s, "tx scope off"); m = len(s.wlog)
    t = C.cmd(s, "tx key 1 tone"); s.run_for(0.6)
    ws = [w for _, w in s.wlog[m:]]
    ik = next((i for i, w in enumerate(ws) if w >> 24 == 0 and w & 0x800000), len(ws))
    ok(not [w for w in ws[ik:] if w >> 24 == 0x6C and w & 0xFF0000], "tx scope off: no 6C word with a rate while keyed: %s" % hx([w for w in ws if w >> 24 == 0x6C]), bad)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
    C.cmd(s, "tx scope on")
    t = C.cmd(s, "freq"); ok("freq: %d Hz" % HZ in t and "USB" in t, "freq: %r" % t[-120:], bad)
    t = C.cmd(s, "freq 14074000 lsb"); s.run_for(1.5)
    t2 = C.cmd(s, "freq")
    ok("14074000 Hz" in t and "LSB" in t and "freq: 14074000 Hz" in t2 and "LSB" in t2 and rxrig.u32(s, "rad_hz") == 14074000,
       "freq 14074000 lsb: %r / %r, rad_hz %d" % (t[-120:], t2[-120:], rxrig.u32(s, "rad_hz")), bad)
    t = C.cmd(s, "freq 10"); ok("refused" in t, "freq 10: %r" % t[-120:], bad)
    t = C.cmd(s, "freq 7074000 foo"); ok("unknown mode" in t, "freq foo: %r" % t[-120:], bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad

@test
def t_gate_reason():
    """v14: the sub-CPU closes the gate by itself (here: the TX bit cleared in its command struct, diag.c:109 R_REQ = 5) - un-keyed with the
    reason sub-CPU and the WHOLE text in one log line: FD 31 status e3, reason 5 named ("TX bit / frequency changed"), never cut"""
    s, p = session(); bad = []; b = s.board
    keyed(s, p, bad, 1000)
    s.run_for(0.3)
    b.sub.cmd[0x0B] &= ~1; b.sub.tx_eval()
    t0 = s.m.t()
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 1.0, chunk=20000, max_seconds=600)
    s.run_for(1.5)                                  # (the OFF line comes after the give-back: receiver block + lock wait)
    ok(not sctxs(s) and u8(s, "tx_dbg_drop") == TXR["SUBCPU"], "drop %d SCTXS %s" % (u8(s, "tx_dbg_drop"), sctxs(s)), bad)
    off = [l for l in s.ram_log().splitlines() if "tx: OFF" in l]
    off = off or [" | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-700:]]
    ok(off and "status e3" in off[-1] and "reason 5" in off[-1] and off[-1].rstrip().endswith("TX bit / frequency changed)"), "OFF line: %r" % (off[-1:] or "-"), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


def cut(name, setup_fault, reason, hb=500, stall_first=True, t=1.5, pre=None, band=(HZ, 14000000, 14350000)):
    def f():
        s, p = session(); bad = []; b = s.board
        if pre: pre(p)
        keyed(s, p, bad, hb, *band)
        if stall_first: stall(s)
        setup_fault(s)
        t0 = s.m.t()
        s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > t, chunk=20000, max_seconds=600)
        dt = s.m.t() - t0
        info = "tick %d inj %d state %d drop %d log %s" % (s.u32("tick_ms"), b.fwgic.injected, s.m.mem(s.syms["tx_dbg_state"], 1)[0], s.m.mem(s.syms["tx_dbg_drop"], 1)[0], " | ".join(l for l in s.ram_log().splitlines() if "tx:" in l)[-400:])
        ok(not sctxs(s) and not b.sub.txs, "%s: SCTXS still high after %.2f s (%s)" % (name, dt, info), bad)
        drop = s.m.mem(s.syms["tx_dbg_drop"], 1)[0]
        ok(s.wdt_reset_at is None, "watchdog reset (%s)" % s.wdt_reset_at, bad)
        if not stall_first: s.run_for(0.5)
        return bad + ([] if drop in (None, reason) else ["%s: drop reason %s, want %s" % (name, drop, reason)])
    f.__name__ = "t_cut_" + name; f.__doc__ = "interlock %s from the timer IRQ with the main loop stalled" % name
    return test(f)

cut("heartbeat", lambda s: None, TXR["NOLEASE"], hb=200)
cut("timeout", lambda s: None, TXR["TIMEOUT"], hb=1000, t=2.5, stall_first=False, pre=lambda p: p.call(F.SETTINGS_PUT, F.setting("txtimeout=1")))   # (v12: with the main loop really stalled the sub-CPU-silent interlock acts first, at 350 ms)
cut("swr", lambda s: setattr(s.board.pa, "gamma", 0.6), TXR["SWR"])
cut("id", lambda s: setattr(s.board.pa, "extra_ma", 4000), TXR["ID"])
cut("unlock", lambda s: setattr(s.board.sub, "locked", 0), TXR["UNLOCK"], t=0.6, band=(50100000, 50000000, 52000000))
cut("subcpu", lambda s: setattr(s.board.sub, "mute_alive", True), TXR["SUBCPU"], hb=1000, stall_first=False)
cut("txerr", lambda s: setattr(s, "txerr", 1), TXR["DSP"], hb=1000, stall_first=False)
cut("thml", lambda s: setattr(s.board.sub, "thml", 990), TXR["THML"], hb=1000, stall_first=False)



@test
def t_mon_default():
    """v05 (radio v04: a ~16 ms broadband burst every 200 ms in the voice modes = the monitor batch): no monitor debug word read
    while keyed unless `tx mon on`; `tx refresh <50..600>` moves the word-00 refresh"""
    import test_fw_console as C
    s, p = session(mon=False); bad = []
    C.connect(s)
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(1.0)
    enable(p); C.cmd(s, "tx mode usb"); s.run_for(0.3)
    t = C.cmd(s, "tx mon"); ok("monitor batch while keyed off" in t, "tx mon: %r" % t[-160:], bad)
    mon_w = (0xE000001E, 0xE0000056, 0xE0000057, 0xE0000068)
    for want, cmd in ((False, None), (True, "tx mon on")):
        if cmd: t = C.cmd(s, cmd); ok("monitor batch while keyed ON" in t, "%s: %r" % (cmd, t[-160:]), bad)
        m = len(s.wlog)
        t = C.cmd(s, "tx key 2 tone"); ok(sctxs(s), "key %r" % t[-160:], bad)
        s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.3)
        got = [w for _, w in s.wlog[m:] if w in mon_w]
        ok(bool(got) == want, "mon %s: monitor words read while keyed %s" % (want, hx(got[:6])), bad)
    C.cmd(s, "tx mon off")
    t = C.cmd(s, "tx refresh 30"); ok("usage" in t, "tx refresh 30: %r" % t[-160:], bad)
    t = C.cmd(s, "tx refresh 100"); ok("refresh every 100 ms" in t, "tx refresh 100: %r" % t[-160:], bad)
    m = len(s.wlog)
    C.cmd(s, "tx key 2 tone"); s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600)
    n = len([w for _, w in s.wlog[m:] if w == 0xE0000012])
    ok(n >= 14, "refresh 100 ms: %d E0000012 reads in a 2 s key (want >= 14)" % n, bad)
    C.cmd(s, "tx refresh 200")
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_data_mode():
    """M4: USB-D keyed (TX_ARM / PTT in mode 11 = USBD): the key word 00 has bit 1 CLEAR (USB MOD on) and bit 2 SET (MIC muted), word 58 =
    58 32 00 00 (byte 2 = txusbmod 50 default, byte 0 = 0), with the mic tone on: no RF from the mic; txusbmod=80 -> 58 50 00 00 at the next
    key; txusbmod=101 refused; un-key: word 58 back to 58000000. LSB-D the same. Then USB voice keying unchanged: key word bit 1 SET, bit 2
    clear, word 58 = 58000040 (mic gain 25 %); PTT rsv 2 (EXT) from the aux port accepted, rsv 4 EINVAL (3 = BT since 20261216v06)"""
    s, p = session(); bad = []; b = s.board
    USBD, LSBD = 11, 10
    p.call(F.SET_FREQ, F.freq(HZ)); enable(p)
    def key(mode, src=0):
        p.call(F.SET_MODE, F.mode(mode, 1)); s.run_for(0.3)
        st, d, _ = arm(p, 14000000, 14350000, 20, mode); ok(st == F.OK, "mode %d: ARM %s %s" % (mode, st, d), bad)
        m = len(s.wlog)
        st, d, _ = p.call(F.PTT, struct.pack("<BBH", 1, src, 500), limit=8.0); ok(st == F.OK and sctxs(s), "mode %d: PTT %s %s" % (mode, st, d), bad)
        s.run_for(0.05)
        kw = [w for _, w in s.wlog[m:] if w >> 24 == 0 and w & 0x800000 and w & 0x10]
        return kw[0] if kw else None
    def unkey():
        p.call(F.PTT, struct.pack("<BBH", 0, 0, 0)); s.run_for(1.2)
        ok(not sctxs(s) and b.ifdsp.p.get(0x58, 0) == 0x58000000, "un-key: SCTXS %s word 58 %08x" % (sctxs(s), b.ifdsp.p.get(0x58, 0)), bad)
    # 20261218 USB-D: the operator's voice processing on (TX EQ on, gate on = default, 2100 Hz low pass) - none of it in a data mode
    for kv in ("txeq=1,3,0,-3", "txgate=1", "txbw=2100", "txcessb=1"): ok(p.call(F.SETTINGS_PUT, F.setting(kv))[0] == F.OK, kv, bad)   # (20261225: + CESSB, issue 12)
    def x7e(m0, op): return [w for _, w in s.wlog[m0:] if w >> 16 == op]
    for mode in (USBD, LSBD):
        b.pa.mic = 0.5
        m0 = len(s.wlog)
        kw = key(mode, 2)
        ok(kw is not None and not kw & 0x02 and kw & 0x04, "mode %d: key word %s (want bit 1 clear, bit 2 set)" % (mode, kw and "%08x" % kw), bad)
        ok(b.ifdsp.p.get(0x58, 0) == 0x58320000, "mode %d: word 58 %08x, want 58320000" % (mode, b.ifdsp.p.get(0x58, 0)), bad)
        w6, w7, w8, w0e = x7e(m0, 0x7E06), x7e(m0, 0x7E07), x7e(m0, 0x7E08), x7e(m0, 0x7E0E)
        ok(len(w0e) == 1 and not w0e[0] & 0x100, "mode %d: 7E 0E %s (want one, CESSB OFF: voice SSB only)" % (mode, hx(w0e)), bad)   # 20261225 (issue 12)
        ok(len(w6) == 1 and w6[0] & 0xFF == 0, "mode %d: 7E 06 %s (want one, bb 00 = no SSB low pass: the 100-2900 Hz band pass only)" % (mode, hx(w6)), bad)
        ok(len(w7) == 1 and not w7[0] & 1, "mode %d: 7E 07 %s (want one, the mic noise gate OFF)" % (mode, hx(w7)), bad)
        ok(len(w8) == 1 and not w8[0] & 0x8000, "mode %d: 7E 08 %s (want one, the TX equalizer OFF)" % (mode, hx(w8)), bad)
        m1 = len(s.wlog)
        ok(p.call(F.SETTINGS_PUT, F.setting("txbw=2400"))[0] == F.OK and p.call(F.SETTINGS_PUT, F.setting("txgate=1"))[0] == F.OK
           and p.call(F.SETTINGS_PUT, F.setting("txeq=1,3,0,-3"))[0] == F.OK and p.call(F.SETTINGS_PUT, F.setting("txcessbl=9"))[0] == F.OK, "settings while keyed in a data mode", bad)
        s.run_for(0.1)
        ws = [w for _, w in s.wlog[m1:] if w >> 24 == 0x7E]
        ok(all((w >> 16 != 0x7E06 or not w & 0xFF) and (w >> 16 != 0x7E07 or not w & 1) and (w >> 16 != 0x7E08 or not w & 0x8000) and (w >> 16 != 0x7E0E or not w & 0x100) for w in ws),
           "mode %d: a voice setting changed while keyed reached the IF-DSP: %s" % (mode, hx(ws)), bad)
        ok(p.call(F.SETTINGS_PUT, F.setting("txbw=2100"))[0] == F.OK, "txbw=2100 again", bad)
        unkey()
    ok(p.call(F.SETTINGS_PUT, F.setting("txusbmod=101"))[0] != F.OK, "txusbmod=101 taken", bad)
    ok(p.call(F.SETTINGS_PUT, F.setting("txusbmod=80"))[0] == F.OK, "txusbmod=80", bad)
    key(USBD); ok(b.ifdsp.p.get(0x58, 0) == 0x58500000, "txusbmod 80: word 58 %08x" % b.ifdsp.p.get(0x58, 0), bad); unkey()
    m0 = len(s.wlog)
    kw = key(API_MODE["USB"])
    ok(kw is not None and kw & 0x02 and not kw & 0x04, "USB voice: key word %s (want bit 1 set, bit 2 clear)" % (kw and "%08x" % kw), bad)
    ok(x7e(m0, 0x7E06) == [0x7E068215] and x7e(m0, 0x7E07) == [0x7E072801] and len(x7e(m0, 0x7E08)) == 1 and x7e(m0, 0x7E08)[0] & 0x8000,
       "USB voice after USB-D: 7E 06 %s 7E 07 %s 7E 08 %s (want the operator's 2100 Hz low pass, gate on, EQ on)" % (hx(x7e(m0, 0x7E06)), hx(x7e(m0, 0x7E07)), hx(x7e(m0, 0x7E08))), bad)
    ok(x7e(m0, 0x7E0E) == [0x7E0E0109], "USB voice after USB-D: 7E 0E %s (want 7E 0E 01 09: the operator's CESSB on, the level set while in USB-D)" % hx(x7e(m0, 0x7E0E)), bad)   # 20261225 (issue 12)
    ok(b.ifdsp.p.get(0x58, 0) == 0x58000040, "USB voice: word 58 %08x, want 58000040" % b.ifdsp.p.get(0x58, 0), bad)
    unkey()
    ok(p.call(F.PTT, struct.pack("<BBH", 1, 5, 500))[0] == F.EINVAL, "PTT rsv 5 not EINVAL", bad)   # (20261216v06: 3 = O705_PTT_SRC_BT is valid; 20261218v29: 4 = O705_PTT_SRC_SEND is valid)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


# ---------------------------------------------------------------- 20261218 (API 0.9): split, dTX, XFC (rtcore/vfo.c; tx.c key_up / give_back)
VFO_OP = 0x0130
VOP = dict(SELECT=0, SWAP=1, EQUAL=2, SPLIT=3, RIT=4, DTX=5, SHIFT=6, XFC=7, QSPLIT=8)
def vop(p, op, v=0, val=0): return p.call(VFO_OP, struct.pack("<BBxxi", VOP[op], v, val))
def hold_hz(s): h = getattr(s.board.sub, "hold_bcd", None); return int(bytes(h).hex()) if h else None
def w13(s): return s.board.ifdsp.p.get(0x13, 0) & 0xFFFFFF


@test
def t_split_key():
    """20261218: split on (VFO_OP), VFO B 14.105 MHz (SET_FREQ vfo 1): a USB key-up transmits at 14.105 - the sub-CPU's hold frequency
    (FD 30 after the FC 02 04 frames with the TX bit), the IF-DSP's word 13 = 141050 while keyed (the receiver's block at 14.100), the
    TX frames of the 20 m row; un-key: the receiver back at 14.100 (word 13, the last FPGA tuning word through FD 15) and EV_STATE never
    left the dial; split / dTX / the shift refused while keyed (ESTATE), XFC taken; the carrier (TUNE) in split at 14.105 too; dTX -500 Hz
    -> 14.0995 in simplex; the time-out and the interlocks unchanged (no violation)"""
    s, p = session(); bad = []; b = s.board
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); enable(p); s.run_for(0.3)
    ok(vop(p, "SPLIT", 1)[0] == F.OK and p.call(F.SET_FREQ, F.freq(14105000, vfo=1))[0] == F.OK, "split on, VFO B 14.105", bad)
    s.run_for(0.3)
    ok(w13(s) == 141000 and rxrig.app_state(s)["hz"] == HZ, "split alone moved the receiver: word 13 %d" % w13(s), bad)
    st, d, _ = arm(p, mode=API_MODE["USB"]); ok(st == F.OK, "ARM USB: %s %s" % (st, d), bad)
    st, d, _ = ptt(p, 1); ok(st == F.OK and sctxs(s), "PTT on in split: %s %s %s" % (st, d, s.ram_log()[-400:]), bad)
    ok(hold_hz(s) == 14105000 and w13(s) == 141050 and b.pa.mw() >= 0, "keyed at hold %s word 13 %d (want 14105000 / 141050)" % (hold_hz(s), w13(s)), bad)
    ok(vop(p, "SPLIT", 0)[0] == F.ESTATE and vop(p, "DTX", 1)[0] == F.ESTATE and vop(p, "SHIFT", 0, 100)[0] == F.ESTATE, "VFO_OP while keyed not ESTATE", bad)
    ok(vop(p, "XFC", 1)[0] == F.OK and vop(p, "XFC", 0)[0] == F.OK, "XFC while keyed", bad)
    ok(p.call(F.SET_FREQ, F.freq(14106000, vfo=1))[0] == F.ESTATE, "VFO B retuned while keyed", bad)
    st, d, _ = ptt(p, 0); s.run_for(0.6)
    ok(st == F.OK and not sctxs(s) and w13(s) == 141000 and b.sub.fp_words[-1] == HZ and rxrig.app_state(s)["hz"] == HZ,
       "un-key: SCTXS %s word 13 %d fp %s EV_STATE %d" % (sctxs(s), w13(s), b.sub.fp_words[-1:], rxrig.app_state(s)["hz"]), bad)
    p.call(F.TX_ABORT); s.run_for(0.2)
    st, d, _ = arm(p); ok(st == F.OK, "ARM TUNE: %s" % st, bad)
    st, d, _ = ptt(p, 1); ok(st == F.OK and sctxs(s) and hold_hz(s) == 14105000 and w13(s) == 141050, "TUNE in split: %s hold %s word 13 %d" % (st, hold_hz(s), w13(s)), bad)
    ptt(p, 0); p.call(F.TX_ABORT); s.run_for(0.6)
    ok(vop(p, "SPLIT", 0)[0] == F.OK and vop(p, "SHIFT", 0, -500)[0] == F.OK and vop(p, "DTX", 1)[0] == F.OK, "dTX -500", bad)
    s.run_for(0.3)
    ok(w13(s) == 141000, "dTX moved the receiver: %d" % w13(s), bad)
    arm(p, mode=API_MODE["USB"]); st, d, _ = ptt(p, 1)
    ok(st == F.OK and hold_hz(s) == 14099500 and w13(s) == 140995, "dTX key-up: hold %s word 13 %d" % (hold_hz(s), w13(s)), bad)
    ptt(p, 0); p.call(F.TX_ABORT); s.run_for(0.6)
    ok(w13(s) == 141000 and not sctxs(s), "after dTX: word 13 %d" % w13(s), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_split_xfc():
    """20261218: XFC (VFO_OP XFC, the key's PRESS / RELEASE in the application) - split on, VFO B 14.110: held = the receiver at 14.110 (word
    13, the FPGA tuning word) while EV_STATE.hz stays 14.100 and EV_STATE.vfo has O705_SV_XFC; released = 14.100; a VFO B change while held
    retunes the receiver at once; simplex with RIT +300: held = the dial (the stock RIT monitor); never a transmit word"""
    s, p = session(); bad = []; b = s.board
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); s.run_for(0.3)
    vop(p, "SPLIT", 1); p.call(F.SET_FREQ, F.freq(14110000, vfo=1)); s.run_for(0.3)
    vb = lambda: s.m.mem(s.syms["app_m"] + 95, 1)[0]
    ok(vop(p, "XFC", 1)[0] == F.OK, "XFC on", bad); s.run_for(0.4)
    ok(w13(s) == 141100 and b.sub.fp_words[-1] == 14110000 and rxrig.app_state(s)["hz"] == HZ and vb() & 0x10, "XFC held: word 13 %d fp %s EV_STATE %d bits %02x" % (w13(s), b.sub.fp_words[-1:], rxrig.app_state(s)["hz"], vb()), bad)
    p.call(F.SET_FREQ, F.freq(14111000, vfo=1)); s.run_for(0.4)
    ok(w13(s) == 141110, "VFO B moved while XFC held: word 13 %d" % w13(s), bad)
    vop(p, "XFC", 0); s.run_for(0.4)
    ok(w13(s) == 141000 and not vb() & 0x10, "XFC released: word 13 %d" % w13(s), bad)
    vop(p, "SPLIT", 0); vop(p, "SHIFT", 0, 300); vop(p, "RIT", 1); s.run_for(0.4)
    ok(w13(s) == 141003, "RIT +300: word 13 %d" % w13(s), bad)
    vop(p, "XFC", 1); s.run_for(0.4); a = w13(s); vop(p, "XFC", 0); s.run_for(0.4)
    ok(a == 141000 and w13(s) == 141003, "RIT monitor: held %d, released %d" % (a, w13(s)), bad)
    ok(not bit23_words(s) and not sctxs(s), "transmit seen: %s" % hx(bit23_words(s)), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_split_breakin():
    """20261218: CW semi break-in with split - VFO A 14.030 CW (receive), VFO B 14.032 CW, split on: the paddle keys the transmitter from ARMED
    at 14.032 (the hold frequency), the elements keep their timing, back to ARMED and the receiver at 14.030 after the hang time"""
    s, p, st, d = cw_session(30); bad = []
    ok(st == F.OK, "ARM CW break-in: %s %s" % (st, d), bad)
    ok(p.call(F.SET_FREQ, F.freq(14032000, vfo=1))[0] == F.OK and vop(p, "SPLIT", 1)[0] == F.OK, "split, VFO B 14.032", bad)
    on, mk, t0, t_off = bk_over(s, p)
    ok(on and len(mk) >= 3 and hold_hz(s) == 14032000, "break-in in split: ON %s, %d elements, hold %s" % (on, len(mk), hold_hz(s)), bad)
    el_check(mk, "split break-in", bad)
    s.run_for(0.6)
    ok(not sctxs(s) and w13(s) == 140300 and u8(s, "tx_dbg_state") == 1, "after: SCTXS %s word 13 %d state %d" % (sctxs(s), w13(s), u8(s, "tx_dbg_state")), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_xvtr_tx():
    """20261218v30 (owner: full transverter operation): TX on an active TRV band (profile 10G, IF 144 MHz, RF 10368 MHz). Power
    limit 0 mW (a new profile's default) = TX inhibited: the TX key says so and nothing keys; limit 50 mW (below the radio's minimum
    100 mW) refused too; limit 3000 mW with RF power 50 %: keyed at 30 % (the cap: 1 % = 100 mW of the 10 W scale) on the IF;
    the TRV band left (a normal band): RF power 50 % again"""
    import uirig as U
    s, p = session(); bad = []
    xv = lambda pwr: s.m.uc.mem_write(s.syms["ui_xv"], struct.pack("<10s2xIIiHH", b"10G", 144000, 10368000, 0, 0, pwr))
    xv(0)
    enable(p); s.run_for(0.3)
    s.m.uc.mem_write(s.syms["rad_tx_pct"], struct.pack("<i", 50))
    s.m.call("xvtr_activate", 0); s.run_for(0.5)
    ok(i32(s, "xvtr_act") == 0 and i32(s, "rad_hz") == 144000000, "10G active: act %d IF %d" % (i32(s, "xvtr_act"), i32(s, "rad_hz")), bad)
    U.key(s, U.K_MSCOPE)
    U.tap(s, *U.SCOPE_TX); s.run_for(0.5)
    ok(not sctxs(s) and "power limit 0" in uicstr(s, "rad_msg"), "limit 0: keyed %s msg %r" % (sctxs(s), uicstr(s, "rad_msg")), bad)
    xv(50)
    U.tap(s, *U.SCOPE_TX); s.run_for(0.5)
    ok(not sctxs(s) and "minimum" in uicstr(s, "rad_msg"), "limit 50 mW: keyed %s msg %r" % (sctxs(s), uicstr(s, "rad_msg")), bad)
    xv(3000)
    U.tap(s, *U.SCOPE_TX, after=0.2); t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    s.run_for(0.3)
    ok(sctxs(s) and "power 30 %" in s.ram_log(), "limit 3000 mW: keyed %s (msg %r, log %s)" % (sctxs(s), uicstr(s, "rad_msg"), [l for l in s.ram_log().splitlines() if "tx: ON" in l][-2:]), bad)
    U.tap(s, *U.SCOPE_TX); s.run_for(0.6)
    ok(not sctxs(s), "TX key again: still keyed", bad)
    s.m.call("xvtr_activate", -1); s.run_for(0.4)
    ok(i32(s, "xvtr_act") == -1 and i32(s, "rad_tx_pct") == 50, "TRV left: act %d RF power %d" % (i32(s, "xvtr_act"), i32(s, "rad_tx_pct")), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


# ---------------------------------------------------------------- 20261218v29: the [ALC/SEND] jack (TRAS P5_0 out, SENI P5_1 in)
def tras_hi(s): return s.board.gpio.driven(5, 0) == 1
def sget(p, k):
    st, d, ans = p.call(F.SETTINGS_GET, F.setting(k))
    return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans and ans[0][0] == F.EV_SETTING else None
def sput(p, kv): return p.call(F.SETTINGS_PUT, F.setting(kv))[0]
def bus_ev(s, n, kind): return [(t, v) for t, k, v in s.board.rfbus.ev[n:] if k == kind]
def drive_on(s, n):
    """the first transmit drive D/A word (DRIV = IC111 channel 2, FIDV / DIDV = IC131 channels 1 / 2) above 0 from event n: the RF starts"""
    return next((t for t, k, v in s.board.rfbus.ev[n:] if (k == "DM" and v[0] == 2 or k == "DP" and v[0] in (1, 2)) and v[1] > 0), None)
def drive_off(s, n):
    """the last of DRIV / FIDV / DIDV set to 0 from event n (the un-key's drive off)"""
    ts = [t for t, k, v in s.board.rfbus.ev[n:] if (k == "DM" and v[0] == 2 or k == "DP" and v[0] in (1, 2)) and v[1] == 0]
    return max(ts) if ts else None
def tx_lines(s): return [l for l in s.ram_log().splitlines() if "tx:" in l or "radio:" in l]
def keyed_d(s, p, bad, tag, hz=HZ):
    """keyed() for a TX delay: PTT on is answered at once, the key-up follows the delay - run until SCTXS (max 1.5 s)"""
    p.call(F.SET_FREQ, F.freq(hz))
    ok(enable(p)[0] == F.OK, "%s: txenable" % tag, bad); s.run_for(0.4)     # (the MICBS step of TX enable settles first: key_up waits 300 ms for it)
    st, d, _ = arm(p); ok(st == F.OK, "%s: TX_ARM %s %s" % (tag, st, d), bad)
    st, d, _ = ptt(p, 1); t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 1.5, chunk=20000, max_seconds=600)
    ok(st == F.OK and sctxs(s), "%s: PTT on %s %s, SCTXS %s (%s)" % (tag, st, d, sctxs(s), tx_lines(s)[-5:]), bad)


@test
def t_send_out():
    """20261218v29: the SEND output (TRAS P5_0, high = the jack's SEND closed to ground: keys an external amplifier; SM p85 ball A11, p80 / p88
    R32 + Q31 / Q32): keys sendout (default 1), sendin (default 1), txdelayhf / txdelay50 / txdelay144 / txdelay430 (OFF = 0, 10, 15, 20, 25, 30 ms,
    default 0) - bad values ERANGE. Keyed by the API (TUNE) and by the mic PTT: TRAS high BEFORE the TX switch (SCTXS, the transmit RF frame,
    the drive D/A words), the drive >= txdelay after TRAS (the band group of the TX frequency: HF at 14.1 MHz, txdelay50 not used there),
    `tx send` names the delay used; un-key: the drive off and SCTXS low first, TRAS low after; sendout=0: TRAS never high; idle: TRAS low"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board; res = {}
    C.connect(s)
    for k, want in (("sendout", "1"), ("sendin", "1"), ("txdelayhf", "0"), ("txdelay50", "0"), ("txdelay144", "0"), ("txdelay430", "0")):
        g = sget(p, k); ok(g == "%s=%s" % (k, want), "default %s: %r" % (k, g), bad)
    for kv in ("txdelayhf=12", "txdelay50=35", "txdelay430=-1", "sendout=2", "sendin=x", "txdelay144="):
        st = sput(p, kv); ok(st == F.ERANGE, "%s: %s, want ERANGE" % (kv, st), bad)
    ok(not tras_hi(s) and not bus_ev(s, 0, "TRAS"), "TRAS driven before any transmission: %s" % bus_ev(s, 0, "TRAS"), bad)
    ok(sput(p, "txdelay50=30") == F.OK, "txdelay50=30", bad)
    for dly in (0, 20):
        ok(sput(p, "txdelayhf=%d" % dly) == F.OK and sget(p, "txdelayhf") == "txdelayhf=%d" % dly, "txdelayhf=%d" % dly, bad)
        n = len(b.rfbus.ev)
        keyed_d(s, p, bad, "delay %d" % dly)
        tT = bus_ev(s, n, "TRAS"); tS = bus_ev(s, n, "SCTXS"); tD = drive_on(s, n)
        tT = tT[0][0] if tT and tT[0][1] == 1 else None
        tRF = next((t for t, v in bus_ev(s, n, "RF") if tT is not None and t >= tT), None)
        ok(tT is not None and tS and tD and tRF and tT < tS[0][0] and tT < tD and tT < tRF, "delay %d: TRAS not first: TRAS %s SCTXS %s RF %s drive %s" % (dly, tT, tS[:1], tRF, tD), bad)
        if tT is not None and tD: res[dly] = round(tD - tT, 4)
        ok(tras_hi(s) and sctxs(s), "delay %d: keyed, TRAS %s" % (dly, tras_hi(s)), bad)
        t = C.cmd(s, "tx send")
        ok("TX delay %d ms (HF)" % dly in t and "TRAS high" in t, "delay %d: tx send %r" % (dly, t[-400:]), bad)
        for _ in range(2): s.run_for(0.15); p.call(F.TX_HEARTBEAT)
        n2 = len(b.rfbus.ev)
        ptt(p, 0); s.run_for(1.2)
        tTo = [t for t, v in bus_ev(s, n2, "TRAS") if v == 0]; tSo = [t for t, v in bus_ev(s, n2, "SCTXS") if v == 0]; tDo = drive_off(s, n2)
        ok(tTo and tSo and tDo is not None and tTo[0] >= tSo[0] and tTo[0] >= tDo, "delay %d: un-key order TRAS low %s SCTXS low %s drive off %s" % (dly, tTo[:1], tSo[:1], tDo), bad)
        ok(not tras_hi(s) and not sctxs(s), "delay %d: after the un-key TRAS %s" % (dly, tras_hi(s)), bad)
    print("send_out TRAS -> drive: %s" % res, flush=True)
    ok(res.get(20, 0) >= 0.020 and res.get(20, 0) - res.get(0, 1) >= 0.018, "txdelayhf 20: TRAS -> drive %s (want >= 20 ms, and 20 ms more than with OFF)" % res, bad)
    # the mic PTT keys it too
    b.pins[(5, 5)] = 0; s.run_for(0.2)
    n = len(b.rfbus.ev); b.pins[(5, 5)] = 1; t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    s.run_for(0.1)
    tT = bus_ev(s, n, "TRAS"); tS = bus_ev(s, n, "SCTXS")
    ok(sctxs(s) and tT and tT[0][1] == 1 and tS and tT[0][0] < tS[0][0] and tras_hi(s), "mic PTT: TRAS %s SCTXS %s" % (tT[:2], tS[:2]), bad)
    n2 = len(b.rfbus.ev); b.pins[(5, 5)] = 0; s.run_for(1.5)
    tTo = [t for t, v in bus_ev(s, n2, "TRAS") if v == 0]; tSo = [t for t, v in bus_ev(s, n2, "SCTXS") if v == 0]
    ok(not tras_hi(s) and tTo and tSo and tTo[0] >= tSo[0], "mic release: TRAS low %s SCTXS low %s" % (tTo[:1], tSo[:1]), bad)
    # 20261218v29 (owner): the transverter profile's TX delay txdelayx (RAM, 0 or 10..500 ms) replaces the band group's
    for kv in ("txdelayx=5", "txdelayx=501", "txdelayx=x", "txdelayx="):
        st = sput(p, kv); ok(st == F.ERANGE, "%s: %s, want ERANGE" % (kv, st), bad)
    ok(sput(p, "txdelayx=300") == F.OK and sget(p, "txdelayx") == "txdelayx=300", "txdelayx=300: %s" % sget(p, "txdelayx"), bad)
    n = len(b.rfbus.ev)
    keyed_d(s, p, bad, "txdelayx 300")
    tT = bus_ev(s, n, "TRAS"); tD = drive_on(s, n); tS = bus_ev(s, n, "SCTXS")
    ok(tT and tT[0][1] == 1 and tD and tS and tD - tT[0][0] >= 0.300 and tS[0][0] - tT[0][0] >= 0.300, "txdelayx 300: TRAS %s SCTXS %s drive %s" % (tT[:1], tS[:1], tD), bad)
    t = C.cmd(s, "send")
    ok("TX delay 300 ms (transverter)" in t and "transverter (txdelayx) 300 ms" in t, "send with txdelayx: %r" % t[-400:], bad)
    for _ in range(2): s.run_for(0.15); p.call(F.TX_HEARTBEAT)
    ptt(p, 0); s.run_for(1.2)
    ok(not tras_hi(s) and not sctxs(s), "txdelayx 300: after the un-key TRAS %s" % tras_hi(s), bad)
    for how in ("PTT off", "TX_ABORT"):                 # a key-down during the delay: TRAS low, nothing transmitted
        st, d, _ = arm(p); n = len(b.rfbus.ev)
        st2, d2, _ = ptt(p, 1); s.run_for(0.1)
        ok(st2 == F.OK and tras_hi(s) and not sctxs(s), "%s: in the delay: PTT %s TRAS %s SCTXS %s" % (how, st2, tras_hi(s), sctxs(s)), bad)
        if how == "PTT off": ptt(p, 0)
        else: p.call(F.TX_ABORT)
        s.run_for(0.6)
        ok(not tras_hi(s) and not bus_ev(s, n, "SCTXS") and drive_on(s, n) is None and not b.sub.txs, "%s in the delay: TRAS %s SCTXS %s drive %s" % (how, tras_hi(s), bus_ev(s, n, "SCTXS"), drive_on(s, n)), bad)
        ok(any("cancelled during the TX delay (%s" % how in l for l in tx_lines(s)), "%s: no cancel log %s" % (how, tx_lines(s)[-3:]), bad)
    ok(sput(p, "txdelayx=0") == F.OK, "txdelayx=0", bad)
    # the time-out drops TRAS (after SCTXS)
    ok(sput(p, "txtimeout=1") == F.OK, "txtimeout=1", bad)
    n = len(b.rfbus.ev)
    keyed_d(s, p, bad, "time-out")
    for _ in range(10): s.run_for(0.15); p.call(F.TX_HEARTBEAT)
    s.run_for(0.8)
    tTo = [t for t, v in bus_ev(s, n, "TRAS") if v == 0]; tSo = [t for t, v in bus_ev(s, n, "SCTXS") if v == 0]
    ok(not sctxs(s) and not tras_hi(s) and tTo and tSo and tTo[0] >= tSo[0] and u8(s, "tx_dbg_drop") == TXR["TIMEOUT"], "time-out: TRAS low %s SCTXS low %s drop %d" % (tTo[:1], tSo[:1], u8(s, "tx_dbg_drop")), bad)
    ok(sput(p, "txtimeout=180") == F.OK, "txtimeout=180", bad)
    # sendout=0: never high
    ok(sput(p, "sendout=0") == F.OK, "sendout=0", bad)
    n = len(b.rfbus.ev)
    keyed_d(s, p, bad, "sendout=0"); s.run_for(0.2)
    ok(sctxs(s) and not bus_ev(s, n, "TRAS") and not tras_hi(s), "sendout=0: TRAS %s" % bus_ev(s, n, "TRAS"), bad)
    ptt(p, 0); s.run_for(1.0)
    ok(sput(p, "sendout=1") == F.OK, "sendout=1", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


def send_press(s, on): s.board.send_sw = bool(on)


@test
def t_send_in():
    """20261218v29: the SEND input (SENI P5_1, high = TXIO pulled to ground by an external switch; SM p85 ball B11, p80 / p88 D171 R172 Q172):
    closed at power-on = ignored until seen open; a 10 ms pulse = nothing; held (20 ms debounce) = EV_KEY SEND to the application, which keys
    PTT(source SEND) - TRAS NOT driven (the switch holds the line); open = un-keyed within the 50 ms release debounce (+ the main loop);
    one log line per SEND key / un-key; `tx send` raw / debounced SENI, the source; TX enable off = no TX; sendin=0 = no TX; txtimeout
    applies (off after it, not keyed again while held)"""
    import test_fw_console as C
    SEND_BOOT[0] = True
    try: s, p = session()
    finally: SEND_BOOT[0] = False
    bad = []; b = s.board
    C.connect(s)
    b.pins[(5, 5)] = 0
    p.call(F.SET_FREQ, F.freq(HZ)); p.call(F.SET_MODE, F.mode(API_MODE["USB"], 2)); enable(p); s.run_for(0.5)
    ok(not sctxs(s), "keyed by SEND closed at power-on", bad)
    t = C.cmd(s, "tx send"); ok("not seen open" in t, "tx send at power-on %r" % t[-300:], bad)
    send_press(s, 0); s.run_for(0.1)
    send_press(s, 1); s.run_for(0.010); send_press(s, 0); s.run_for(0.3)
    ok(not sctxs(s), "a 10 ms pulse keyed", bad)
    n = len(b.rfbus.ev); send_press(s, 1); t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    ok(sctxs(s), "SEND held: not keyed after %.2f s (%s)" % (s.m.t() - t0, tx_lines(s)[-6:]), bad)
    s.run_for(0.5)
    ok(sctxs(s) and not tras_hi(s) and not bus_ev(s, n, "TRAS"), "keyed by SEND: TRAS driven %s" % bus_ev(s, n, "TRAS"), bad)
    t = C.cmd(s, "tx send"); ok("keyed by SEND" in t and "SENI raw 1" in t, "tx send keyed %r" % t[-400:], bad)
    ok(any("keyed by the SEND jack" in l for l in tx_lines(s)), "no SEND key log line: %s" % tx_lines(s)[-6:], bad)
    send_press(s, 0); t1 = s.m.t()
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t1 > 1.0, chunk=20000, max_seconds=600)
    ok(not sctxs(s) and s.m.t() - t1 < 0.1, "SEND open: SCTXS low after %.0f ms" % ((s.m.t() - t1) * 1000), bad)
    s.run_for(1.5)
    ok(u8(s, "tx_dbg_state") in (0, 1) and any("SEND jack open" in l for l in tx_lines(s)), "un-key log: %s" % tx_lines(s)[-4:], bad)
    # TX enable off
    enable(p, 0); s.run_for(0.2)
    send_press(s, 1); s.run_for(0.5)
    ok(not sctxs(s) and uicstr(s, "rad_msg").startswith("TX disabled"), "TX not enabled: msg %r SCTXS %s" % (uicstr(s, "rad_msg"), sctxs(s)), bad)
    send_press(s, 0); s.run_for(0.2); enable(p); s.run_for(0.3)
    # sendin=0
    ok(sput(p, "sendin=0") == F.OK, "sendin=0", bad)
    send_press(s, 1); s.run_for(0.6)
    ok(not sctxs(s), "sendin=0: keyed by SEND", bad)
    send_press(s, 0); s.run_for(0.2)
    ok(sput(p, "sendin=1") == F.OK, "sendin=1", bad)
    # the time-out applies
    ok(sput(p, "txtimeout=2") == F.OK, "txtimeout=2", bad)
    send_press(s, 1); t0 = s.m.t()
    s.m.run(until=lambda: sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    t2 = s.m.t()
    for _ in range(40):
        if not sctxs(s): break
        s.run_for(0.1)
    ok(not sctxs(s) and 1.8 <= s.m.t() - t2 <= 2.4, "SEND held with txtimeout 2: off after %.2f s" % (s.m.t() - t2), bad)
    s.run_for(1.5)
    ok(not sctxs(s), "SEND still held after the time-out: keyed again", bad)
    send_press(s, 0); s.run_for(0.3)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


# ---------------------------------------------------------------- 20261218 PMR446 (docs/PMR.md): the RT-core's TX gate (rtcore/tx.c pmr_gate)
PMR1, PMR16 = 446006250, 446193750                  # channel 1 / 16 (446.00625 + (n - 1) x 12.5 kHz)
PMR_WHY = "TX blocked: PMR446"


def pmr_session():
    s, p = session(stations=((PMR1 + 3000, -90.0),)); enable(p)
    p.call(F.SET_FREQ, F.freq(PMR1)); p.call(F.SET_MODE, F.mode(API_MODE["FM"], 2)); s.run_for(0.4)
    return s, p


def pmr_tune(s):
    """console `tx tune 1` (a TUNE carrier from the console): (console text, keyed)"""
    import test_fw_console as C
    if not getattr(s, "con_up", False): C.connect(s); s.con_up = True
    t = C.cmd(s, "tx tune 1"); s.run_for(0.1); k = sctxs(s)
    s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.3)
    return t, k


@test
def t_pmr_block():
    """PMR446 (16 channels 446.00625 .. 446.19375 MHz) is licence-free in the EU only for type-approved handhelds with an integral antenna,
    <= 0.5 W ERP - not this radio. With txpmr=0 (the default) every TX source is refused on 446.000 .. 446.200 MHz with O705_TXR_BAND and the
    reason "TX blocked: PMR446 - MENU > Receiver > PMR446 TX to unlock (not legal with this radio in the EU)": TX_ARM (FM and TUNE), the
    console's `tx tune`, a PTT after an ARM made outside (the dial moved onto a channel while armed), split with the TX VFO on a channel;
    446.300 / 445.900 MHz (no PMR channel) key; SETTINGS_GET txpmr = 0"""
    s, p = pmr_session(); bad = []
    st, d, ans = p.call(F.SETTINGS_GET, F.setting("txpmr"))
    ok(st == F.OK and any(b"txpmr=0" in e[2] for e in p.events if e[0] == 0x8027), "txpmr after power-on: %s" % st, bad)
    for hz in (PMR1, PMR16, 446000000, 446200000, 446100000):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
        st, d, _ = arm(p, hz, hz, 100, API_MODE["FM"]); ok(st == F.EDENIED and d == TXR["BAND"], "%d Hz: ARM FM %s detail %s (want EDENIED / BAND)" % (hz, st, d), bad)
        st, d, _ = arm(p, hz, hz, 100); ok(st == F.EDENIED and d == TXR["BAND"], "%d Hz: ARM TUNE %s detail %s" % (hz, st, d), bad)
        ok(not sctxs(s) and not bit23_words(s), "%d Hz: keyed" % hz, bad)
    lg = s.ram_log()
    ok(PMR_WHY in lg and "MENU > Receiver > PMR446 TX" in lg and "not legal with this radio in the EU" in lg,
       "the reason in the log: %s" % [l for l in lg.splitlines() if "ARM refused" in l][-1:], bad)
    p.call(F.SET_FREQ, F.freq(PMR1)); s.run_for(0.3)
    t, k = pmr_tune(s)
    ok(not k and PMR_WHY in t, "console tx tune on PMR CH1: keyed %s, %r" % (k, t[-200:]), bad)
    p.call(F.SET_FREQ, F.freq(446300000)); s.run_for(0.3)
    st, d, _ = arm(p, 446300000, 446300000, 50, API_MODE["FM"]); ok(st == F.OK, "446.300 MHz: ARM %s %s" % (st, d), bad)
    p.call(F.SET_FREQ, F.freq(PMR1 + 12500)); s.run_for(0.3)
    st, d, _ = ptt(p, 1); ok(st == F.EDENIED and d == TXR["BAND"] and not sctxs(s), "armed at 446.300, dial on CH2: PTT %s %s keyed %s" % (st, d, sctxs(s)), bad)
    p.call(F.TX_ABORT); s.run_for(0.2)
    p.call(F.SET_FREQ, F.freq(145500000)); p.call(F.SET_FREQ, F.freq(PMR16, vfo=1)); vop(p, "SPLIT", 1); s.run_for(0.3)
    st, d, _ = arm(p, 144000000, 146000000, 50, API_MODE["FM"]); ok(st == F.EDENIED and d == TXR["BAND"], "split, TX VFO on CH16: ARM %s %s" % (st, d), bad)
    vop(p, "SPLIT", 0); s.run_for(0.2)
    for hz in (446300000, 445900000):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
        t, k = pmr_tune(s)
        ok(k and PMR_WHY not in t, "%d Hz (no PMR channel): tx tune keyed %s %r" % (hz, k, t[-160:]), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_pmr_unlock():
    """txpmr=1 (MENU > Receiver > PMR446 TX, the operator's own decision): PMR446 keys, the power capped at 5 % (0.5 W of 10 W) whatever is
    armed (100 % asked: "power 5 %" in the key-up line), EV_TX_STATE flags with O705_TXF_PMR (4) at every key-up, the log's WARNING line;
    the tone of `txtone` goes with every FM key: c885 = word 61 index 8 (88.5 Hz in ICOM's table) + word 00 bit 20 (CTCSS) in the key
    words, d023n = word 61 0x013 + bit 19 (DTCS), d023i = 0x213 (bit 9 inverts); txtone=0 = neither; bad tones refused;
    446.300 MHz keys at the asked power without the PMR flag; txpmr=0 again = blocked"""
    s, p = pmr_session(); bad = []; b = s.board
    ok(p.call(F.SETTINGS_PUT, F.setting("txpmr=1"))[0] == F.OK, "txpmr=1", bad)
    def key(tone, hz=PMR1, pct=100):
        ok(p.call(F.SETTINGS_PUT, F.setting("txtone=" + tone))[0] == F.OK, "txtone=%s" % tone, bad)
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3); p.drain(); p.events.clear()
        st, d, _ = arm(p, hz, hz, pct, API_MODE["FM"])
        n = len(b.dspfpga.words)
        st2, d2, _ = ptt(p, 1); s.run_for(0.05)
        keyed = sctxs(s); s.run_for(0.2); fl = i32(s, "rad_tx_flags") if i32(s, "rad_tx_st") == 2 else None
        ws = [w for w in b.dspfpga.words[n:] if w not in (0x80000000, 0xFFFFFFFF)]
        kw = [w for w in ws if w >> 24 == 0 and w & 0x800000]
        w61 = [w for w in ws if w >> 24 == 0x61]
        ptt(p, 0); s.run_for(0.4); p.drain()
        flags = [fl] if fl is not None else []
        on = [l for l in s.ram_log().splitlines() if "tx: ON %d Hz" % hz in l]
        return dict(arm=(st, d), ptt=(st2, d2), keyed=keyed, kw=kw, w61=w61, flags=flags, on=on[-1] if on else "")
    r = key("0")
    ok(r["keyed"] and "power 5 %" in r["on"], "CH1 txpmr=1 100 %% asked: keyed %s %s %s, %r" % (r["keyed"], r["arm"], r["ptt"], r["on"]), bad)
    ok(r["flags"] and all(f & 4 for f in r["flags"]), "CH1: EV_TX_STATE flags %s (want bit 2 = O705_TXF_PMR)" % r["flags"], bad)
    ok(r["kw"] and not any(w & 0x180000 for w in r["kw"]), "txtone=0: key words %s (no bit 20 / 19)" % hx(r["kw"]), bad)
    wl = [l for l in s.ram_log().splitlines() if "tx: WARNING %d Hz" % PMR1 in l]
    ok(wl and "PMR446" in wl[-1], "the PMR warning in the log: %s" % wl[-1:], bad)
    for tone, w61, bit in (("c885", 0x61080000, 0x100000), ("d023n", 0x61000013, 0x080000), ("d023i", 0x61000213, 0x080000), ("c670", 0x61000000, 0x100000), ("c2503", 0x61310000, 0x100000), ("c1500", 0x61180000, 0x100000)):
        r = key(tone)
        ok(r["keyed"] and r["w61"] and r["w61"][-1] == w61, "%s: word 61 %s (want %08x)" % (tone, hx(r["w61"]), w61), bad)
        ok(r["kw"] and all(w & 0x180000 == bit for w in r["kw"]), "%s: key words %s (want bit %06x)" % (tone, hx(r["kw"]), bit), bad)
    for bad_tone in ("c886", "d028n", "d023x", "x", "c"):
        ok(p.call(F.SETTINGS_PUT, F.setting("txtone=" + bad_tone))[0] != F.OK, "txtone=%s taken" % bad_tone, bad)
    r = key("0", hz=446300000, pct=40)
    ok(r["keyed"] and "power 40 %" in r["on"] and r["flags"] and not any(f & 4 for f in r["flags"]), "446.300 MHz: %r flags %s" % (r["on"], r["flags"]), bad)
    ok(p.call(F.SETTINGS_PUT, F.setting("txpmr=0"))[0] == F.OK, "txpmr=0", bad)
    p.call(F.SET_FREQ, F.freq(PMR16)); s.run_for(0.3)
    st, d, _ = arm(p, PMR16, PMR16, 10, API_MODE["FM"]); ok(st == F.EDENIED and d == TXR["BAND"], "txpmr=0 again: ARM %s %s" % (st, d), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_pmr_app():
    """the application on a PMR channel (SCOPE's TX key, TX enabled): txpmr=0 = "TX disabled: PMR446 (MENU > Receiver)" and nothing keyed;
    MENU > Receiver > PMR446 TX on (pmrtx, the application sends txpmr=1): the TX key keys at 5 % with RF power 100 %, the key-up says
    "PMR446 0.5 W: not legal in the EU" (rad_tx_flags bit 2, the info line while ON); the key again = receive"""
    import uirig as U
    s, p = pmr_session(); bad = []
    U.key(s, U.K_MSCOPE)
    s.m.uc.mem_write(s.syms["rad_tx_pct"], struct.pack("<i", 100))
    U.tap(s, *U.SCOPE_TX, after=1.0)
    ok(uicstr(s, "rad_msg") == "TX disabled: PMR446 (MENU > Receiver)" and not sctxs(s), "TX key, txpmr=0: msg %r keyed %s" % (uicstr(s, "rad_msg"), sctxs(s)), bad)
    s.m.call("rad_txpmr_set", 1); s.run_for(0.4)
    U.tap(s, *U.SCOPE_TX, after=0.2)
    t0 = s.m.t()
    s.m.run(until=lambda: (sctxs(s) and i32(s, "rad_tx_st") == 2) or s.m.t() - t0 > 3.0, chunk=20000, max_seconds=600)
    s.run_for(0.3)
    on = [l for l in s.ram_log().splitlines() if "tx: ON %d Hz" % PMR1 in l]
    ok(sctxs(s) and i32(s, "rad_tx_flags") & 4 and uicstr(s, "rad_msg") == "PMR446 0.5 W: not legal in the EU" and on and "power 5 %" in on[-1],
       "unlocked: keyed %s flags %d msg %r %s" % (sctxs(s), i32(s, "rad_tx_flags"), uicstr(s, "rad_msg"), on[-1:]), bad)
    U.tap(s, *U.SCOPE_TX, after=0.8)
    ok(not sctxs(s), "TX key again: still keyed", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_send_echo():
    """20261218v29: our own TRAS pulls TXIO low, so SENI reads high during every transmission we key (the model echoes it as the hardware):
    a PTT-keyed transmission (TRAS high, SENI high) is NOT taken as a SEND request - after its un-key nothing keys again, no EV_KEY SEND,
    the state stays ARMED / off; `tx send` says the input is ignored while TRAS is ours"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    b.pins[(5, 5)] = 0
    keyed(s, p, bad)
    for _ in range(6): s.run_for(0.15); p.call(F.TX_HEARTBEAT)
    ok(tras_hi(s) and b.external(5, 1) == 1, "keyed: TRAS %s SENI %s" % (tras_hi(s), b.external(5, 1)), bad)
    t = C.cmd(s, "tx send"); ok("SENI raw 1" in t and "ignored" in t, "tx send while our TRAS is high %r" % t[-400:], bad)
    ptt(p, 0); s.run_for(0.1)
    ok(not sctxs(s), "PTT off: still keyed", bad)
    p.drain(); n = len(b.rfbus.ev)
    s.run_for(1.5)
    ok(not sctxs(s) and not bus_ev(s, n, "SCTXS") and u8(s, "tx_dbg_state") == 1, "keyed again after the un-key (SENI echo latched): state %d %s" % (u8(s, "tx_dbg_state"), tx_lines(s)[-4:]), bad)
    ok(not [e for e in p.events if e[0] == F.EV_KEY and e[2][0] == 0x32], "EV_KEY SEND from our own TRAS", bad)
    ok(not any("keyed by the SEND jack" in l for l in tx_lines(s)), "SEND key logged: %s" % tx_lines(s)[-4:], bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_region():
    """20261222v93 (owner): the band plan the out-of-band warning uses is a setting: region=1|2|3 (IARU R1 default, R2, R3; stored key, MENU >
    Receiver > Band plan). Default region=1 and today's classes (14.074 in, 26.965 out, 145.9 in, 146.5 out, 7.25 out, 70.2 in); bad values
    ERANGE; region=2: 144-148 / 420-450 / 7.0-7.3 / 3.5-4.0 / 50-54 in (146.5, 147.9, 425.0, 7.25, 3.95, 53.0 class 0), 70.2 out; region=3:
    144-148 / 430-440 / 7.0-7.2 / 3.5-3.9 / 50-54 in, 425.0 and 7.25 and 3.95 out; the hard limits do not depend on the region (118.1
    locked = 2, 300 MHz = 2, 45 MHz = 2 in all three); `tx class` names the band; EV_TX_STATE flags and `tx status` follow it
    (R2 146.5: flags 0, 'band 2m'; R1 146.5: flags 1; R2 15.0 MHz: flags 1 and the text names the region); region=1 again = as before. 2026-12-22: region=4 (Japan): 1.9 MHz 1800-1875 + 1907.5-1912.5 kHz, 3.5 / 3.8 MHz six segments (every edge in, every
    gap out), 144-146 / 430-440 / 50-54 in, 60 m and 4 m out; region=5 ERANGE; Japan 3.64 MHz flags 1 (a gap), 3.67 MHz flags 0"""
    import test_fw_console as C
    s, p = session(); bad = []
    C.connect(s)
    ok(sget(p, "region") == "region=1", "region default: %s" % sget(p, "region"), bad)
    def cls(hz): 
        t = C.cmd(s, "tx class %d" % hz); m = re.search(r"class (\d) at", t); return int(m.group(1)) if m else t[-100:]
    # (hz, class in R1, R2, R3, Japan)
    rows = ((14074000, 0, 0, 0, 0), (26965000, 1, 1, 1, 1), (145900000, 0, 0, 0, 0), (146500000, 1, 0, 0, 1), (147900000, 1, 0, 0, 1), (148100000, 1, 1, 1, 1),
            (143900000, 1, 1, 1, 1), (7250000, 1, 0, 1, 1), (7100000, 0, 0, 0, 0), (3950000, 1, 0, 1, 1), (3850000, 1, 0, 0, 1), (3550000, 0, 0, 0, 0),
            (1950000, 0, 0, 0, 1), (1810000, 0, 0, 0, 0), (1805000, 1, 0, 0, 0), (53000000, 1, 0, 0, 0), (52500000, 1, 0, 0, 0), (50500000, 0, 0, 0, 0), (49500000, 2, 2, 2, 2),
            (70200000, 0, 1, 1, 1), (425000000, 1, 0, 1, 1), (435000000, 0, 0, 0, 0), (445000000, 1, 0, 1, 1), (450500000, 1, 1, 1, 1), (118100000, 2, 2, 2, 2),
            (300000000, 2, 2, 2, 2), (45000000, 2, 2, 2, 2), (472500, 0, 0, 0, 0),
            # 2026-12-22 Japan: 1.9 MHz = 1800-1875 + 1907.5-1912.5 kHz; 3.5 / 3.8 MHz = six segments, every gap warns; no 60 m
            (1875000, 0, 0, 0, 0), (1876000, 0, 0, 0, 1), (1890000, 0, 0, 0, 1), (1907500, 0, 0, 0, 0), (1912500, 0, 0, 0, 0), (1913000, 0, 0, 0, 1),
            (3580000, 0, 0, 0, 0), (3590000, 0, 0, 0, 1), (3599000, 0, 0, 0, 0), (3612000, 0, 0, 0, 0), (3640000, 0, 0, 0, 1), (3662000, 0, 0, 0, 0),
            (3687000, 0, 0, 0, 0), (3690000, 0, 0, 0, 1), (3702000, 0, 0, 0, 0), (3716000, 0, 0, 0, 0), (3730000, 0, 0, 0, 1), (3745000, 0, 0, 0, 0),
            (3770000, 0, 0, 0, 0), (3780000, 0, 0, 0, 1), (3791000, 0, 0, 0, 0), (3800000, 0, 0, 0, 0), (3805000, 1, 0, 0, 0), (3806000, 1, 0, 0, 1),
            (5357000, 0, 0, 0, 1), (10120000, 0, 0, 0, 0), (28500000, 0, 0, 0, 0), (50050000, 0, 0, 0, 0))
    for reg in (1, 2, 3, 4):
        if reg > 1: ok(sput(p, "region=%d" % reg) == F.OK and sget(p, "region") == "region=%d" % reg, "region=%d" % reg, bad)
        for r in rows:
            c = cls(r[0]); ok(c == r[reg], "R%d %d Hz: class %s want %d" % (reg, r[0], c, r[reg]), bad)
        if reg == 4:
            t = C.cmd(s, "tx class 3600000"); ok("amateur band 80m" in t, "Japan 3.6 MHz names the band: %r" % t[-120:], bad)
            t = C.cmd(s, "tx class 1910000"); ok("amateur band 160m" in t, "Japan 1.91 MHz: %r" % t[-120:], bad)
            ok(sput(p, "region=3") == F.OK, "region=3", bad)
    ok(sput(p, "region=0") == F.ERANGE and sput(p, "region=5") == F.ERANGE and sput(p, "region=") == F.ERANGE and sput(p, "region=x") == F.ERANGE and sget(p, "region") == "region=3", "bad values: %s" % sget(p, "region"), bad)
    t = C.cmd(s, "tx class 435000000"); ok("amateur band 70cm" in t, "R3 tx class names the band: %r" % t[-120:], bad)
    t = C.cmd(s, "tx class 7000000"); ok("amateur band 40m" in t, "R3 40m: %r" % t[-120:], bad)
    # EV_TX_STATE flags (the application's rad_tx_flags) follow the region - also when only the region changes (no new frequency)
    ok(sput(p, "region=1") == F.OK, "region=1", bad)
    p.call(F.SET_FREQ, F.freq(146500000)); s.run_for(0.4)
    ok(i32(s, "rad_tx_flags") == 1, "R1 146.5 MHz flags %d (want 1)" % i32(s, "rad_tx_flags"), bad)
    ok(sput(p, "region=2") == F.OK, "region=2", bad); s.run_for(0.4)
    ok(i32(s, "rad_tx_flags") == 0, "R2 146.5 MHz flags %d (want 0: the region changed under a tuned frequency)" % i32(s, "rad_tx_flags"), bad)
    p.call(F.SET_FREQ, F.freq(15000000)); s.run_for(0.4)
    ok(i32(s, "rad_tx_flags") == 1, "R2 15.0 MHz flags %d (want 1)" % i32(s, "rad_tx_flags"), bad)
    ok(sput(p, "region=3") == F.OK, "region=3", bad)
    p.call(F.SET_FREQ, F.freq(7250000)); s.run_for(0.4)
    ok(i32(s, "rad_tx_flags") == 1, "R3 7.25 MHz flags %d (want 1)" % i32(s, "rad_tx_flags"), bad)
    ok(sput(p, "region=2") == F.OK, "region=2", bad); s.run_for(0.4)
    ok(i32(s, "rad_tx_flags") == 0, "R2 7.25 MHz flags %d (want 0)" % i32(s, "rad_tx_flags"), bad)
    p.call(F.SET_FREQ, F.freq(3640000)); s.run_for(0.4)
    ok(i32(s, "rad_tx_flags") == 0, "R2 3.64 MHz flags %d (want 0)" % i32(s, "rad_tx_flags"), bad)
    ok(sput(p, "region=4") == F.OK, "region=4", bad); s.run_for(0.4)
    ok(i32(s, "rad_tx_flags") == 1, "Japan 3.64 MHz (between two 3.5 MHz segments) flags %d (want 1)" % i32(s, "rad_tx_flags"), bad)
    p.call(F.SET_FREQ, F.freq(3670000)); s.run_for(0.4)
    ok(i32(s, "rad_tx_flags") == 0, "Japan 3.67 MHz flags %d (want 0)" % i32(s, "rad_tx_flags"), bad)
    ok(sput(p, "region=1") == F.OK, "region=1", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_region_keyed():
    """20261222v93: keyed with the RT-core's region: 146.5 MHz TUNE in R2 = no warning, EV_TX_STATE flags 0; the same in R1 = "WARNING ... OUTSIDE
    the IARU R1 amateur bands", flags 1; R2 at 15.0 MHz = "WARNING 15000000 Hz: outside the IARU R2 amateur bands",
    flags 1; R3 at 7.25 MHz the same with R3"""
    import test_fw_console as C
    s, p = session(); bad = []
    C.connect(s)
    C.cmd(s, "tx enable on")
    def tune(hz):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.4)
        C.cmd(s, "tx power 10"); p.drain()
        t = C.cmd(s, "tx tune 1")
        s.run_for(0.1); keyed = sctxs(s); fl = i32(s, "rad_tx_flags") if i32(s, "rad_tx_st") == 2 else -1
        s.m.run(until=lambda: not sctxs(s), chunk=20000, max_seconds=600); s.run_for(0.5)
        lg = s.ram_log().splitlines()
        return keyed, fl, [l for l in lg if "tx: WARNING %d Hz" % hz in l][-1:], t
    for reg, hz, want_fl, want_txt in ((2, 146500000, 0, None), (1, 146500000, 1, "outside the IARU R1 amateur bands"),
                                       (2, 15000000, 1, "outside the IARU R2 amateur bands"), (3, 7250000, 1, "outside the IARU R3 amateur bands"),
                                       (4, 3730000, 1, "outside the Japan amateur bands"), (4, 3760000, 0, None)):
        ok(sput(p, "region=%d" % reg) == F.OK, "region=%d" % reg, bad)
        keyed, fl, w, t = tune(hz)
        ok(keyed and fl == want_fl and ((want_txt is None and not w) or (want_txt and w and want_txt in w[0])), "R%d %d Hz: keyed %s flags %s warn %s console %r" % (reg, hz, keyed, fl, w, t[-160:]), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_app_region():
    """20261222v93: the application's key-up warning follows the band plan: rad_tx_reg 2 (as MENU sets it, sent to the RT-core) - 146.5 MHz keys
    without a warning (flags 0, no message), 15.0 MHz "TX outside the IARU R2 amateur bands"; R3 7.25 MHz the same with R3; R1 146.5 MHz
    "TX outside the IARU R1 amateur bands" (English only)"""
    import uirig as U
    s, p = session(); bad = []
    enable(p); s.run_for(0.3)
    U.key(s, U.K_MSCOPE)
    for reg, hz, flags, msg in ((2, 146500000, 0, None), (2, 15000000, 1, "TX outside the IARU R2 amateur bands"), (3, 7250000, 1, "TX outside the IARU R3 amateur bands"), (1, 146500000, 1, "TX outside the IARU R1 amateur bands"),
                                (4, 3590000, 1, "TX outside the Japan amateur bands"), (4, 3600000, 0, None)):
        ok(sput(p, "region=%d" % reg) == F.OK, "region=%d" % reg, bad)
        s.m.uc.mem_write(s.syms["rad_tx_reg"], struct.pack("<i", reg))
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.5)
        U.tap(s, *U.SCOPE_TX, after=0.2)
        t0 = s.m.t()
        s.m.run(until=lambda: (sctxs(s) and i32(s, "rad_tx_st") == 2) or s.m.t() - t0 > 3.0, chunk=20000, max_seconds=600)
        s.run_for(0.3)
        m = uicstr(s, "rad_msg")
        ok(sctxs(s) and i32(s, "rad_tx_st") == 2 and i32(s, "rad_tx_flags") == flags and (m == msg if msg else "outside" not in m),
           "R%d %d Hz: keyed %s state %d flags %d msg %r (want %s / %r)" % (reg, hz, sctxs(s), i32(s, "rad_tx_st"), i32(s, "rad_tx_flags"), m, flags, msg), bad)
        U.tap(s, *U.SCOPE_TX, after=0.6)
        ok(not sctxs(s), "R%d %d Hz: TX key again did not un-key" % (reg, hz), bad)
        s.m.uc.mem_write(s.syms["rad_msg"], b"\0")
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_airband():
    """20261218v29 (owner): the aviation band 108-137 MHz is blocked by default in the RT-core's gate (every source: ARM refused with
    O705_TXR_BAND and the reason text, also the mic PTT through the application); txair=1 (stored) unlocks it; the class of a frequency
    (api/o705api.h o705_tx_freq_class, console `tx class`): 14.074 MHz 0 (amateur band), 26.965 MHz 1 (outside, warning), 118.1 MHz 2
    (blocked) / 1 with txair=1, 145.5 MHz 0, 500 MHz 2 (outside the radio's range); 20261219 (owner): no TX filter path 200..390 MHz =
    2 (199 MHz 1, 300 MHz 2, 395 MHz 1)"""
    import test_fw_console as C
    s, p = session(); bad = []; b = s.board
    C.connect(s)
    ok(sget(p, "txair") == "txair=0", "txair default: %s" % sget(p, "txair"), bad)
    for hz, want in ((14074000, 0), (26965000, 1), (118100000, 2), (145500000, 0), (500000000, 2), (199000000, 1), (300000000, 2), (395000000, 1)):
        t = C.cmd(s, "tx class %d" % hz); ok("class %d at %d Hz" % (want, hz) in t, "tx class %d: %r (want %d)" % (hz, t[-160:], want), bad)
    enable(p)
    p.call(F.SET_FREQ, F.freq(118100000)); p.call(F.SET_MODE, F.mode(API_MODE["AM"], 2)); s.run_for(0.5)
    st, d, _ = arm(p, 118000000, 118200000, 10, API_MODE["AM"])
    ok(st == F.EDENIED and d == TXR["BAND"], "ARM AM at 118.1 MHz (airband locked): %s %s" % (st, d), bad)
    ok(any("aviation band 108-137 MHz" in l for l in tx_lines(s)), "no airband reason in the log: %s" % tx_lines(s)[-3:], bad)
    st, d, _ = arm(p, 118000000, 118200000, 10, 0xFE); ok(st == F.EDENIED and d == TXR["BAND"], "ARM TUNE at 118.1 MHz: %s %s" % (st, d), bad)
    b.pins[(5, 5)] = 0; s.run_for(0.2); b.pins[(5, 5)] = 1; s.run_for(0.8); b.pins[(5, 5)] = 0
    ok(not sctxs(s) and not bus_ev(s, 0, "SCTXS") and "aviation" in uicstr(s, "rad_msg"), "mic PTT at 118.1 MHz: SCTXS %s msg %r" % (sctxs(s), uicstr(s, "rad_msg")), bad)
    ok(sput(p, "txair=2") == F.ERANGE and sput(p, "txair=1") == F.OK and sget(p, "txair") == "txair=1", "txair=1", bad)
    t = C.cmd(s, "tx class 118100000"); ok("class 1 at 118100000 Hz" in t, "class with txair=1: %r" % t[-160:], bad)
    s.run_for(0.3)
    keyed_d(s, p, bad, "118.1 MHz with txair=1", hz=118100000)
    for _ in range(2): s.run_for(0.15); p.call(F.TX_HEARTBEAT)
    ptt(p, 0); s.run_for(1.2)
    ok(sput(p, "txair=0") == F.OK, "txair=0", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_send_breakin():
    """20261218v29: CW semi break-in with a TX delay (txdelayx=300 ms, the longest path): the paddle closes SEND (TRAS) first, SCTXS and the
    first key word >= 300 ms later, the elements keep their 60 ms timing, un-keyed after the hang time with TRAS low after SCTXS; no
    watchdog / violation (the delay is a state of the main loop, not a wait)"""
    s, p, st, d = cw_session(30); bad = []; b = s.board
    ok(st == F.OK, "ARM CW break-in: %s %s" % (st, d), bad)
    ok(sput(p, "txdelayx=300") == F.OK, "txdelayx=300", bad)
    n = len(b.rfbus.ev)
    on, mk, t0, t_off = bk_over(s, p)
    tT = bus_ev(s, n, "TRAS"); tS = bus_ev(s, n, "SCTXS")
    ok(on and tT and tT[0][1] == 1 and tS and tS[0][0] - tT[0][0] >= 0.300 and mk and mk[0][0] - tT[0][0] >= 0.300,
       "break-in with txdelayx 300: ON %s TRAS %s SCTXS %s first element %s" % (on, tT[:1], tS[:1], mk[:1]), bad)
    if mk: el_check(mk, "break-in with a TX delay", bad)
    s.run_for(0.6)
    tTo = [t for t, v in bus_ev(s, n, "TRAS") if v == 0]; tSo = [t for t, v in bus_ev(s, n, "SCTXS") if v == 0]
    ok(not sctxs(s) and not tras_hi(s) and tTo and tSo and tTo[-1] >= tSo[-1], "after the over: TRAS low %s SCTXS low %s" % (tTo[-1:], tSo[-1:]), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_region_menu():
    """20261222v93 (owner): MENU > Receiver > Band plan (after Airband TX): reads "IARU R1 (Europe, Africa)" by default; by touch (CHOICE list
    + OK) IARU R2 (Americas) -> the RT-core's stored key region=2 (SETTINGS_GET), rad_tx_reg 2 and the transmit class of the main frequency
    follows; IARU R3 (Asia, Pacific) -> region=3; Japan (2026-12-22) -> region=4; back to R1 -> region=1"""
    import uirig as U
    s, p = session(); bad = []
    def find_row():
        for _ in range(12):
            r = U.rows(s)
            k = next((i for i, x in enumerate(r[1:6]) if x.startswith("Band plan ")), None)
            if k is not None: return k, r[1 + k]
            U.tap(s, *U.GROUP_NEXT)
        return None, None
    def pick(prefix):
        k, _ = find_row(); ok(k is not None, "Band plan row not found: %r" % U.rows(s), bad)
        if k is None: return
        U.tap(s, *U.list_row(k))
        ok(U.screen(s) == "CHOICE", "Band plan: screen %s %r" % (U.screen(s), U.rows(s)), bad)
        rc = U.rows(s); j = next((i for i, x in enumerate(rc[1:6]) if x.startswith(prefix)), None)
        ok(j is not None, "choice rows %r" % rc, bad)
        if j is not None: U.tap(s, *U.list_row(j)); U.tap(s, *U.CHOICE_OK)
        s.run_for(0.5)
    U.menu_key(s); U.tap(s, *U.MENU_TILE[2])
    k, row = find_row()
    ok(row == "Band plan IARU R1 (Europe, Africa)" and i32(s, "rad_tx_reg") == 1 and sget(p, "region") == "region=1", "default row %r reg %d key %s" % (row, i32(s, "rad_tx_reg"), sget(p, "region")), bad)
    for pre, n in (("IARU R2", 2), ("IARU R3", 3), ("Japan", 4), ("IARU R1", 1)):
        pick(pre)
        ok(sget(p, "region") == "region=%d" % n and i32(s, "rad_tx_reg") == n, "%s: key %s rad_tx_reg %d" % (pre, sget(p, "region"), i32(s, "rad_tx_reg")), bad)
        k, row = find_row(); ok(row and row.startswith("Band plan " + pre), "row after OK %r" % row, bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_region_family():
    """2026-12-22 (owner): one firmware for EU and JA; the default band plan comes from the bootloader that started it (rtcore/boot.c reads
    the ICOM ID block of its RAM image at 0x20005000). Under the released bootloader 0.7 re-keyed for J (tools/blrekey.py, as in the JA
    packages), no stored key: the RT-core's region=4, the log names family J and "Japan", the application loads rad_tx_reg 4, MENU >
    Receiver > Band plan reads "Japan", 3.64 MHz (between two Japanese 3.5 MHz segments) is class 1 for the application and the RT-core and
    3.67 MHz class 0; the operator picks IARU R1 in the MENU -> region=1 wins (stored). Under the E-keyed 0.7: region=1, row IARU R1"""
    import uirig as U, test_fw_console as C
    bad = []
    def find_row(s):
        for _ in range(12):
            r = U.rows(s)
            k = next((i for i, x in enumerate(r[1:6]) if x.startswith("Band plan ")), None)
            if k is not None: return k, r[1 + k]
            U.tap(s, *U.GROUP_NEXT)
        return None, None
    for fam, reg, row_want in (("JA", 4, "Band plan Japan"), ("EU", 1, "Band plan IARU R1 (Europe, Africa)")):
        s, p = session(blhead=tb.bl_head(fam))
        lg = s.ram_log()
        ok(("boot: bootloader family %s" % fam[0]) in lg, "%s: family line %r" % (fam, [l for l in lg.splitlines() if "family" in l]), bad)
        ok(("tx: band plan: %s (region %d, the default of this radio" % ("Japan" if reg == 4 else "IARU R1", reg)) in lg, "%s: band plan line %r" % (fam, [l for l in lg.splitlines() if "band plan" in l]), bad)
        ok(sget(p, "region") == "region=%d" % reg and i32(s, "rad_tx_reg") == reg, "%s: key %s rad_tx_reg %d" % (fam, sget(p, "region"), i32(s, "rad_tx_reg")), bad)
        C.connect(s)
        for hz, want in ((3640000, 1 if reg == 4 else 0), (3670000, 0)):
            t = C.cmd(s, "tx class %d" % hz); ok("class %d at %d Hz" % (want, hz) in t, "%s: tx class %d: %r (want %d)" % (fam, hz, t[-120:], want), bad)
            ok(s.m.call("rad_tx_class", hz) == want, "%s: rad_tx_class(%d) = %d (want %d)" % (fam, hz, s.m.call("rad_tx_class", hz), want), bad)
        U.menu_key(s); U.tap(s, *U.MENU_TILE[2])
        k, row = find_row(s)
        ok(row == row_want, "%s: default row %r" % (fam, row), bad)
        if fam == "JA" and k is not None:
            U.tap(s, *U.list_row(k))
            rc = U.rows(s); j = next((i for i, x in enumerate(rc[1:6]) if x.startswith("IARU R1")), None)
            ok(j is not None, "choice rows %r" % rc, bad)
            if j is not None: U.tap(s, *U.list_row(j)); U.tap(s, *U.CHOICE_OK)
            s.run_for(0.5)
            ok(sget(p, "region") == "region=1" and i32(s, "rad_tx_reg") == 1, "J, IARU R1 picked: key %s rad_tx_reg %d" % (sget(p, "region"), i32(s, "rad_tx_reg")), bad)
        ok(not s.m.violations, "%s: violations %s" % (fam, s.m.violations[:3]), bad)
    return bad


@test
def t_send_menu():
    """20261218v29 (owner: TX delay settable on the radio): MENU > Receiver rows SEND output (on), SEND input (on), TX delay HF / 50 MHz /
    144 MHz / 430 MHz (OFF); TX delay HF set to 20 ms by touch (CHOICE list + OK) -> the RT-core's stored key txdelayhf=20 (SETTINGS_GET,
    the load log) and the next key-up at 14.1 MHz waits 20 ms from TRAS to the drive"""
    import uirig as U
    s, p = session(); bad = []; b = s.board
    b.pins[(5, 5)] = 0
    U.menu_key(s); U.tap(s, *U.MENU_TILE[2])
    found = {}
    for _ in range(10):
        r = U.rows(s)
        for i, x in enumerate(r[1:6]):
            for name in ("SEND output", "SEND input", "TX delay HF", "TX delay 50 MHz", "TX delay 144 MHz", "TX delay 430 MHz"):
                if x.startswith(name + " "): found[name] = x
        if "TX delay HF" in found and not any(x.startswith("TX delay HF") for x in r[1:6]): pass
        if all(k in found for k in ("SEND output", "TX delay 430 MHz")): break
        U.tap(s, *U.GROUP_NEXT)
    ok(found.get("SEND output", "").endswith("on") and found.get("SEND input", "").endswith("on") and all(found.get(k, "").endswith("OFF") for k in ("TX delay HF", "TX delay 50 MHz", "TX delay 144 MHz", "TX delay 430 MHz")),
       "MENU > Receiver SEND / TX delay rows %s" % found, bad)
    # back to the page with TX delay HF, open it
    for _ in range(10):
        r = U.rows(s)
        k = next((i for i, x in enumerate(r[1:6]) if x.startswith("TX delay HF")), None)
        if k is not None: break
        U.tap(s, *U.GROUP_PREV)
    ok(k is not None, "TX delay HF row not found: %r" % U.rows(s), bad)
    if k is not None:
        U.tap(s, *U.list_row(k))
        ok(U.screen(s) == "CHOICE", "TX delay HF: screen %s %r" % (U.screen(s), U.rows(s)), bad)
        rc = U.rows(s); j = next((i for i, x in enumerate(rc[1:6]) if x.startswith("20 ms")), None)
        ok(j is not None, "choice rows %r" % rc, bad)
        if j is not None: U.tap(s, *U.list_row(j)); U.tap(s, *U.CHOICE_OK)
        s.run_for(0.5)
        ok(sget(p, "txdelayhf") == "txdelayhf=20", "after the touch: %s" % sget(p, "txdelayhf"), bad)
        ok(any("TX delay HF 20" in l for l in tx_lines(s)), "the store's load log: %s" % tx_lines(s)[-4:], bad)
        ok(any(x.startswith("TX delay HF 20 ms") for x in U.rows(s)), "row after OK %r" % U.rows(s), bad)
    U.key(s, U.K_EXIT); U.key(s, U.K_EXIT); s.run_for(0.3)
    n = len(b.rfbus.ev)
    keyed_d(s, p, bad, "after the MENU change")
    tT = bus_ev(s, n, "TRAS"); tD = drive_on(s, n)
    ok(tT and tT[0][1] == 1 and tD and tD - tT[0][0] >= 0.020, "key-up after the MENU change: TRAS %s drive %s" % (tT[:1], tD), bad)
    ptt(p, 0); s.run_for(1.0)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_pmr_rxtone():
    """the receive tone squelch (IF-DSP 7E 0B, dsp/CONTRACT.md): rxtone=c885 sends 7E 0B 10 08 (kind 1 CTCSS, ICOM index 8), d023n 7E 0B 20 13,
    d754i 7E 0B 31 EC, 0 = 7E 0B 00 00; EV_STATE flags O705_ST_TSQL (0x0800) while a tone is set in FM, O705_ST_TONE (0x1000) once the
    IF-DSP's class-A word says the tone is heard (bit 9); SETTINGS_GET rxtone gives it back; a bad tone is refused"""
    s, p = pmr_session(); bad = []; b = s.board; sh = b.dspfpga.sharc
    tone_ok = [0]; p0 = sh.poll
    def poll():
        if sh.state == "running": sh.replies.append(0xA0000100 | (0x200 if tone_ok[0] else 0) | 0x12)
        return p0()
    sh.poll = poll
    def w7e0b(): return [w for w in b.dspfpga.words if w >> 16 == 0x7E0B]
    def flags(): return rxrig.app_state(s)["flags"]          # (EV_STATE goes to the application: its model of the state)
    if not rxrig.TONE_DSP:                                  # (20261219: 25U, no tone module - every tone refused, nothing sent, plain squelch)
        for tone in ("c885", "d023n", "d754i", "c2503"):
            r = p.call(F.SETTINGS_PUT, F.setting("rxtone=" + tone))[0]
            ok(r == F.ENOTIMPL, "rxtone=%s on 25U: %s (want ENOTIMPL)" % (tone, r), bad)
        ok(p.call(F.SETTINGS_PUT, F.setting("rxtone=0"))[0] == F.OK, "rxtone=0", bad)
        s.run_for(0.6); p.drain()
        ok(not w7e0b(), "7E 0B sent on 25U: %s" % hx(w7e0b()[-3:]), bad)
        f = flags(); ok(f is not None and not f & 0x1800, "no tone: flags %s" % (hex(f) if f is not None else f), bad)
        for bad_tone in ("c886", "d9", "dabcn"):
            ok(p.call(F.SETTINGS_PUT, F.setting("rxtone=" + bad_tone))[0] != F.OK, "rxtone=%s taken" % bad_tone, bad)
        ok("receive tone squelch (CTCSS / DCS) not available" in s.ram_log(), "the refusal not logged", bad)
        ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
        return bad
    for tone, want in (("c885", 0x7E0B1008), ("d023n", 0x7E0B2013), ("d754i", 0x7E0B31EC), ("0", 0x7E0B0000), ("c2503", 0x7E0B1031)):
        ok(p.call(F.SETTINGS_PUT, F.setting("rxtone=" + tone))[0] == F.OK, "rxtone=%s" % tone, bad)
        s.run_for(0.3)
        ok(w7e0b() and w7e0b()[-1] == want, "rxtone=%s: 7E 0B words %s (want %08x)" % (tone, hx(w7e0b()[-3:]), want), bad)
    st, d, _ = p.call(F.SETTINGS_GET, F.setting("rxtone"))
    ok(any(b"rxtone=c2503" in e[2] for e in p.events if e[0] == 0x8027), "SETTINGS_GET rxtone", bad)
    p.drain(); p.events.clear(); s.run_for(0.6); p.drain()
    f = flags(); ok(f is not None and f & 0x0800 and not f & 0x1000, "tone set, not heard: EV_STATE flags %s" % (hex(f) if f is not None else f), bad)
    tone_ok[0] = 1; p.events.clear(); s.run_for(0.6); p.drain()
    f = flags(); ok(f is not None and f & 0x1800 == 0x1800, "tone heard: flags %s" % (hex(f) if f is not None else f), bad)
    p.call(F.SETTINGS_PUT, F.setting("rxtone=0")); p.events.clear(); s.run_for(0.6); p.drain()
    f = flags(); ok(f is not None and not f & 0x1800, "rxtone=0: flags %s" % (hex(f) if f is not None else f), bad)
    for bad_tone in ("c886", "d9", "dabcn"):
        ok(p.call(F.SETTINGS_PUT, F.setting("rxtone=" + bad_tone))[0] != F.OK, "rxtone=%s taken" % bad_tone, bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad



@test
def t_if_plan_tx():
    """20261219v13: the transmitter with the centred IF plan (sub firmware 2.12). The receiver's FD 15 carries plan byte 1; the
    sub-CPU keeps the plan for the key-up's stock frames, so the transmit LO / tuning word are the plan's: the transmitted
    frequency LO - (64.512 MHz - word) is exactly the TX frequency (TUNE on 50.1, 145.0 and 437.0 MHz; split 145.0 -> 145.6),
    the IF 38.85 MHz +- 100 kHz; TRAPV (IC131 DA5 on DPSTB, the IF notch Q371, SM p.76) follows the IF: on 50.1 MHz the window's middle =
    the stock value at 28.5 MHz (163, test_m_tx.STOCK_TRACE: IF 38.85 MHz there too) instead of 189; after the un-key the
    receiver's FD 15 again with the plan byte"""
    s, p = session(); bad = []; b = s.board
    ok(b.sub.plan == 1 and fd15_args(b)[4:] == b"\x01", "receiver: plan %s FD 15 %s" % (b.sub.plan, fd15_args(b).hex()), bad)
    res = {}
    for hz, lo, hi, trap in ((50100000, 50000000, 52000000, 163), (145000000, 144000000, 146000000, 255), (437000000, 430000000, 440000000, 255)):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
        keyed(s, p, bad, hz=hz, lo=lo, hi=hi)
        f, l, w = b.sub.lo_word(); res[hz] = dict(lo=l, word=w, if_hz=l - f)
        ok(f == hz and hold_hz(s) == hz and l - (ti.ifplan.FS - w) == hz and abs(l - f - ti.ifplan.IF_CENTRE) <= 100000 and l == ti.ifplan.lo(hz, 1),
           "%d: TX frequency %s hold %s LO %d word %d" % (hz, f, hold_hz(s), l, w), bad)
        ok(b.rfbus.dac["DPSTB"].get(5) == trap, "%d: TRAPV %s (want %d)" % (hz, b.rfbus.dac["DPSTB"].get(5), trap), bad)
        ptt(p, 0); p.call(F.TX_ABORT); s.run_for(0.6)
        ok(fd15_args(b) == struct.pack(">IB", hz, 1) and b.sub.plan == 1, "%d: un-key FD 15 %s" % (hz, fd15_args(b).hex()), bad)
    p.call(F.SET_FREQ, F.freq(145000000)); s.run_for(0.3)
    ok(vop(p, "SPLIT", 1)[0] == F.OK and p.call(F.SET_FREQ, F.freq(145600000, vfo=1))[0] == F.OK, "split on, VFO B 145.6", bad)
    s.run_for(0.3); enable(p)
    st, d, _ = arm(p, 144000000, 146000000); ptt(p, 1)
    f, l, w = b.sub.lo_word()
    ok(f == 145600000 and l - (ti.ifplan.FS - w) == 145600000 and l == ti.ifplan.lo(145600000, 1), "split TX: %s LO %d word %d" % (f, l, w), bad)
    ptt(p, 0); p.call(F.TX_ABORT); s.run_for(0.6)
    ok(fd15_args(b) == struct.pack(">IB", 145000000, 1), "split un-key: FD 15 %s" % fd15_args(b).hex(), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    print("t_if_plan_tx: %s" % res)
    return bad


def fd15_args(b):
    f = [x for x in b.sub.fd_frames if x[1] == 0x15][-1]
    return bytes(unesc(f[2:-1]))



# 20261220v68: 4 m. The calibration block of a EUR radio: ICOM's factory alignment ran for every group but 70M ("Touch [v] to skip",
# SM p.23 / p.27), so group 2 keeps ICOM's ROM default - FIDV / DIDV 0 / 0 (no PA gate bias) - while groups 0 / 1 / 3 / 4 carry their
# idling-current values. Distinct values per group show which group row 24 uses.
CAL_BIAS = {0: (0x50, 0xEA), 1: (0x5A, 0xE8), 3: (0x64, 0xE6), 4: (0x6E, 0xE4)}   # g: (FIDV +0x124+g, DIDV +0x129+g)
def rom_cal():
    """ICOM's ROM default calibration block = main/firmware/rtcore/cal.c cal_default (0x194 bytes)"""
    import re
    src = open(os.path.join(ROOT, "main", "firmware", "rtcore", "cal.c")).read()
    body = src[src.index("cal_default[CAL_SIZE] = {"):]; body = body[:body.index("};")]
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    v = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", body.split("{", 1)[1]))
    assert len(v) == 0x194, len(v)
    return v
def eur_cal():
    c = bytearray(rom_cal())
    for g, (f, d) in CAL_BIAS.items(): c[0x124 + g] = f; c[0x129 + g] = d
    return bytes(c)
def put_cal(s, cal):
    """the block at EEPROM logical 0x3FD00 of the rig's four 64 KiB halves (stock FUN_2005c32c mapping, rtcore/cal.c eep_rd)"""
    for o, v in enumerate(cal):
        l = 0x3FD00 + o; ph = (l & 0x3F) + ((l & 0x7F) >> 6) * 0x20000 + (l >> 7) * 0x40
        s.board.eeproms[ph >> 16].mem[ph & 0xFFFF] = v


@test
def t_4m_drive():
    """20261220v68 (radio 2026-12-20, v66, TUNE `tx power 10`, Siglent: 50.1 MHz 0.73 W, 70.2 MHz 0.02 W = -16 dB). The words on 50.1 and
    70.2 MHz side by side with a EUR radio's calibration block (eur_cal: group 2 never aligned). The same for both: no LO filter select
    (LOF1S..3S low = IC221 / IC271 port P3, the "fc=113.85MHz" low pass, SM p.90 / p.76), the centred LO f + 38.85 MHz, TRAPV 163, POCV 60.
    The PA bias: 50.1 MHz group 1's FIDV / DIDV; 70.2 MHz (group 2 = ROM default 0 / 0, no gate bias) ALSO group 1's (bias4m), the log
    names it; `tx bias4m off` = v66 (0 / 0), `on` back. DRIV: the stock 93 / 72; `tx drv4m 20` = 72 + 20 on 70.2 MHz only; `tx drv4m 101`
    refused. `tx cal` prints every group's bias / drive bytes and names group 2's as ICOM's ROM default"""
    import test_fw_console as C
    s, p = session(cal=eur_cal()); bad = []; b = s.board
    t_end = s.m.t() + 60.0                          # (wait_rx can return before the application state is up: wait for the running receiver)
    s.m.run(until=lambda: "rx: on " in s.ram_log() or s.m.t() > t_end, chunk=20000, max_seconds=1200); s.run_for(1.0)
    ok("rx: on " in s.ram_log(), "receiver not running: %s" % s.ram_log()[-400:], bad)
    C.connect(s)
    res = {}
    def key(hz, tag):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
        n0 = len(b.rfbus.rf_frames); l0 = len(s.ram_log())
        keyed(s, p, bad, hz=hz, lo=hz - 100000, hi=hz + 100000); s.run_for(0.3)
        f, l, w = b.sub.lo_word()
        txf = [fr for fr, resl in b.rfbus.rf_frames[n0:] if "TXIFS" in tt.names(fr, tt.RF_BITS).split()]
        dp = b.rfbus.dac["DPSTB"]
        r = dict(f=f, lo=l, word=w, rf=tt.names(txf[-1], tt.RF_BITS) if txf else "", pocv=dm(s, 1), driv=dm(s, 2), fidv=dp.get(1), didv=dp.get(2),
                 trapv=dp.get(5), log=[x for x in s.ram_log()[l0:].splitlines() if "tx: 4 m" in x or "Hz band row" in x])
        ptt(p, 0); p.call(F.TX_ABORT); s.run_for(0.6)
        res[tag] = r
        return r
    t = C.cmd(s, "tx cal")
    ok("this radio's" in t, "tx cal: the block in the EEPROM not taken: %r" % t[:300], bad)
    r50 = key(50100000, "50.1")
    r70 = key(70200000, "70.2")
    for tag, r, hz in (("50.1", r50, 50100000), ("70.2", r70, 70200000)):
        lof = [n for n in r["rf"].split() if n.startswith("LOF")]
        ok(r["rf"] and not lof, "%s: LO filter selects %s in the TX frame %r (want none = the 113.85 MHz low pass)" % (tag, lof, r["rf"]), bad)
        ok(r["f"] == hz and r["lo"] == ti.ifplan.lo(hz, 1) and abs(r["lo"] - hz - ti.ifplan.IF_CENTRE) <= 100000, "%s: TX %s LO %s" % (tag, r["f"], r["lo"]), bad)
        ok(r["trapv"] == 163 and r["pocv"] == 60, "%s: TRAPV %s POCV %s (want 163 / 60)" % (tag, r["trapv"], r["pocv"]), bad)
        ok((r["fidv"], r["didv"]) == CAL_BIAS[1], "%s: FIDV / DIDV %s / %s (want group 1's %s)" % (tag, r["fidv"], r["didv"], CAL_BIAS[1]), bad)
    ok(r50["driv"] == 93 and r70["driv"] == 72, "DRIV 50.1 %s / 70.2 %s (want the stock 93 / 72)" % (r50["driv"], r70["driv"]), bad)
    ok(any("tx: 4 m: bias of group 1" in x and "FIDV %d DIDV %d" % CAL_BIAS[1] in x for x in r70["log"]), "70.2 MHz log: %r" % r70["log"], bad)
    ok(not any("tx: 4 m" in x for x in r50["log"]), "50.1 MHz log: %r" % r50["log"], bad)
    t = C.cmd(s, "tx bias4m off"); ok("bias4m off" in t and "0 / 0" in t, "tx bias4m off: %r" % t[-300:], bad)
    r = key(70200000, "70.2 bias4m off"); ok((r["fidv"], r["didv"]) == (0, 0), "bias4m off: FIDV / DIDV %s / %s (want group 2's 0 / 0)" % (r["fidv"], r["didv"]), bad)
    t = C.cmd(s, "tx bias4m on"); ok("bias4m on" in t and "%d / %d = group 1's" % CAL_BIAS[1] in t, "tx bias4m on: %r" % t[-300:], bad)
    t = C.cmd(s, "tx drv4m 20"); ok("drv4m +20" in t, "tx drv4m 20: %r" % t[-300:], bad)
    r = key(70200000, "70.2 drv4m 20"); ok(r["driv"] == 92 and (r["fidv"], r["didv"]) == CAL_BIAS[1], "drv4m 20: DRIV %s FIDV / DIDV %s / %s" % (r["driv"], r["fidv"], r["didv"]), bad)
    ok(any("drive +20 (DRIV 92)" in x for x in r["log"]), "drv4m 20 log: %r" % r["log"], bad)
    r = key(50100000, "50.1 drv4m 20"); ok(r["driv"] == 93, "drv4m 20 on 50.1 MHz: DRIV %s (want 93: row 23 untouched)" % r["driv"], bad)
    t = C.cmd(s, "tx drv4m 101"); ok("usage" in t, "tx drv4m 101 accepted: %r" % t[-160:], bad)
    t = C.cmd(s, "tx drv4m 0"); ok("drv4m +0" in t, "tx drv4m 0: %r" % t[-160:], bad)
    t = C.cmd(s, "tx cal")
    g2 = [x for x in t.splitlines() if "g2 70M" in x]
    ok(g2 and "drive 37 61 99 (ROM default: never aligned)" in g2[0] and "FIDV / DIDV 0 / 0 (ROM default: never aligned)" in g2[0], "tx cal g2: %r" % t[-900:], bad)
    ok(any("g1 50M" in x and "FIDV / DIDV %d / %d (aligned)" % CAL_BIAS[1] in x for x in t.splitlines()), "tx cal g1: %r" % t[-900:], bad)
    ok("4 m (60..74.8 MHz) uses FIDV / DIDV %d / %d (group 1's" % CAL_BIAS[1] in t, "tx cal 4 m line: %r" % t[-300:], bad)
    ok(all(not e.writes for e in b.eeproms if e.addr not in (0x51, 0x53)), "EEPROM outside block S's chips written (v87: the operating state goes into S within ~2 s)", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    print("t_4m_drive: %s" % {k: {x: v[x] for x in ("lo", "word", "rf", "pocv", "driv", "fidv", "didv", "trapv")} for k, v in res.items()})
    print("t_4m_drive: tx cal: %s" % t)
    return bad


def bias_at(s, p, bad, hz, lo, hi):
    """FIDV / DIDV (D/A DPSTB channels 1 / 2) and the new RT-core log lines of one key at hz"""
    b = s.board
    p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
    l0 = len(s.ram_log()); a0 = len(tb.app_log(s))
    keyed(s, p, bad, hz=hz, lo=lo, hi=hi); s.run_for(0.3)
    dp = b.rfbus.dac["DPSTB"]; r = (dp.get(1), dp.get(2), s.ram_log()[l0:], "\n".join(tb.app_log(s)[a0:]))
    ptt(p, 0); p.call(F.TX_ABORT); s.run_for(0.6)
    return r


@test
def t_cal_group():
    """20261228 (GitHub issue 16: PTT, no RF on two radios, not on the owner's): ONE calibration group whose power table fails the
    plausibility check no longer throws away the whole block. Before, every group fell back to ICOM's ROM default, whose PA bias is
    FIDV / DIDV 0 / 0 (no gate bias): keyed, 0 W on every band. Now only that group's power table (Po points, power curve, the APC words)
    is ICOM's default; the bias, the drive bytes and every other group stay this radio's. Here group 4 (430 MHz) has a Po table that
    is not rising: 14.1 MHz keys with group 0's bias, 435 MHz with group 4's own; `tx cal` and the log name group 4's power table"""
    import test_fw_console as C
    c = bytearray(eur_cal()); o = 0x18 + 14 * 4 + 2 * 3; c[o] = 0; c[o + 1] = 0      # group 4: Po point 3 = 0 (below point 2)
    s, p = session(cal=bytes(c)); bad = []
    t_end = s.m.t() + 60.0
    s.m.run(until=lambda: "rx: on " in s.ram_log() or s.m.t() > t_end, chunk=20000, max_seconds=1200); s.run_for(1.0)
    C.connect(s)
    t = C.cmd(s, "tx cal")
    ok("this radio's" in t, "tx cal: this radio's block not used: %r" % t[:300], bad)
    ok("group 4" in t and "power table not plausible" in t, "tx cal does not name group 4's power table: %r" % t[:400], bad)
    ok("cal: calibration block" in s.ram_log() and "group 4: power table not plausible" in s.ram_log(), "log: %r" % [x for x in s.ram_log().splitlines() if "cal:" in x], bad)
    f, d, _, _ = bias_at(s, p, bad, HZ, 14000000, 14350000)
    ok((f, d) == CAL_BIAS[0], "14.1 MHz: FIDV / DIDV %s / %s (want group 0's %s)" % (f, d, CAL_BIAS[0]), bad)
    f, d, _, _ = bias_at(s, p, bad, 435000000, 430000000, 440000000)
    ok((f, d) == CAL_BIAS[4], "435 MHz: FIDV / DIDV %s / %s (want group 4's own %s)" % (f, d, CAL_BIAS[4]), bad)
    ok(all(not e.writes for e in s.board.eeproms if e.addr not in (0x51, 0x53)), "EEPROM outside block S's chips written", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_am_ratio():
    """20261228 (radio 2026-12-28: AM carrier 9.3 W at 100 %, 14.2 MHz; the IC-705 is 2.5 W carrier in AM, SM p.24 "HF POWER AM Ratio" set to
    2.5 W, also 50M / 70M / VHF / UHF): stock FUN_200626f4 scales the APC target in AM by the group's AM ratio byte, POCV = p x corr / d[6]
    x cal[0x135 + g] / 255 (ROM default 0x7C = 0.486 of the APC voltage, ~2.4 W of 10 W); the drive (DRIV) is not scaled. Here group 0's byte
    is 0x60, group 3's 0x50: AM at 14.1 MHz / 145 MHz keys with POCV = the USB POCV x byte / 255 and the USB DRIV; USB / FM / CW unchanged
    (the same POCV as without the byte); `tx cal` prints each group's AM ratio"""
    import test_fw_console as C
    c = bytearray(eur_cal()); c[0x135 + 0] = 0x60; c[0x135 + 3] = 0x50
    s, p = session(cal=bytes(c)); bad = []; res = {}
    t_end = s.m.t() + 60.0
    s.m.run(until=lambda: "rx: on " in s.ram_log() or s.m.t() > t_end, chunk=20000, max_seconds=1200); s.run_for(1.0)
    C.connect(s)
    C.cmd(s, "tx enable on"); C.cmd(s, "tx power 100")
    def key(hz, mode):
        p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
        C.cmd(s, "tx mode %s" % mode); s.run_for(0.3)
        l0 = len(s.ram_log())
        C.cmd(s, "tx key 2"); s.run_for(0.8)
        r = (dm(s, 1), dm(s, 2), [x for x in s.ram_log()[l0:].splitlines() if "Hz band row" in x])
        con_off_wait(s, C)
        return r
    for hz, g, b in ((14100000, 0, 0x60), (145000000, 3, 0x50)):
        u = key(hz, "usb"); a = key(hz, "am"); f = key(hz, "fm"); w = key(hz, "cw")
        res[hz] = dict(usb=u[:2], am=a[:2], fm=f[:2], cw=w[:2])
        ok(u[0] > 0 and u[2], "%d Hz USB: not keyed / POCV %s %r" % (hz, u[0], u[2]), bad)
        ok(a[0] == u[0] * b // 255, "%d Hz AM: POCV %s, want USB %s x %d / 255 = %s (group %d's AM ratio)" % (hz, a[0], u[0], b, u[0] * b // 255, g), bad)
        ok(a[1] == u[1], "%d Hz AM: DRIV %s, want the USB %s (stock: the drive is not scaled)" % (hz, a[1], u[1]), bad)
        ok(f[0] == u[0] and w[0] == u[0], "%d Hz FM / CW POCV %s / %s, want the USB %s (only AM is scaled)" % (hz, f[0], w[0], u[0]), bad)
    t = C.cmd(s, "tx cal")
    g0 = [x for x in t.splitlines() if "g0 HF" in x]; g3 = [x for x in t.splitlines() if "g3 144M" in x]
    ok(g0 and "AM ratio 96" in g0[0] and g3 and "AM ratio 80" in g3[0], "tx cal AM ratio: %r / %r" % (g0, g3), bad)
    C.cmd(s, "tx enable off")
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    print("am_ratio", res)
    return bad


@test
def t_cal_nobias():
    """20261228 (issue 16): a key whose PA bias is FIDV / DIDV 0 / 0 (ICOM's ROM default: the idling-current alignment never ran, or no
    usable block) gives no RF. It still keys (no new refusal) but says so: the RT-core logs "no PA bias", EV_TX_STATE carries
    O705_TXF_NOBIAS and the application tells the operator. A blank block (all 0xFF) is still rejected as a whole (ICOM's defaults)"""
    import test_fw_console as C
    s, p = session(cal=bytes([0xFF]) * 0x194); bad = []
    t_end = s.m.t() + 60.0
    s.m.run(until=lambda: "rx: on " in s.ram_log() or s.m.t() > t_end, chunk=20000, max_seconds=1200); s.run_for(1.0)
    C.connect(s)
    t = C.cmd(s, "tx cal")
    ok("NOT readable / not plausible" in t, "tx cal: a blank block taken: %r" % t[:300], bad)
    f, d, rl, al = bias_at(s, p, bad, HZ, 14000000, 14350000)
    ok((f, d) == (0, 0), "blank block: FIDV / DIDV %s / %s (want ICOM's default 0 / 0)" % (f, d), bad)
    ok("no PA bias" in rl, "RT-core log of the key: %r" % rl[-600:], bad)
    ok("no PA bias" in al, "application log of the key: %r" % al[-600:], bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


def g1_aligned_cal(g2_aligned=False):
    """20261220v80: eur_cal (every group's bias aligned) + group 1 (50 MHz) with Po points, power curve and drive bytes that differ from
    ICOM's ROM default and are the same at all three of its frequency points (drive triple, POCV correction): what group 1 gives is
    then the same at 50.1 MHz and above its top point. g2_aligned: group 2's drive bytes differ from the ROM default too"""
    c = bytearray(eur_cal())
    for k in range(1, 7):                                           # Po points: six FORL counts, +7 each (still rising, <= 1023)
        o = 0x18 + 14 + 2 * k; v = (c[o] | c[o + 1] << 8) + 7; c[o] = v & 0xFF; c[o + 1] = v >> 8
    c[0x5E + 8 + 6] = c[0x5E + 8 + 6] + 1 if c[0x5E + 8 + 6] < 255 else c[0x5E + 8 + 6]   # power curve top +1 (still rising)
    if c[0x5E + 8 + 6] == eur_cal()[0x5E + 8 + 6]: c[0x5E + 8 + 5] -= 1
    for pt in range(3): c[0xEB + 3 * pt: 0xEB + 3 * pt + 3] = bytes((60, 90, 130))   # drive bytes, flat over the frequency points
    c[0x149] = c[0x14A] = c[0x148]                                  # the POCV correction flat too
    if g2_aligned: c[0xF4:0xF7] = bytes((45, 70, 105))
    return bytes(c)


@test
def t_4m_tables():
    """20261220v80 (radio 2026-12-20, 10 %: 70.2 MHz 0.02 W; `tx cal`: group 2's Po points / power curve / drive bytes ICOM's ROM default,
    `tx drv4m` saturates at 0.35 W): with group 2's three still the ROM default and group 1's aligned (g1_aligned_cal), 70.2 MHz keys with
    group 1's power curve, POCV correction and drive bytes = exactly the POCV / DRIV of 50.1 MHz (group 1 flat over frequency), the
    log names group 1; `tx tbl4m off` = group 2's ROM tables again (the stock POCV 60 / DRIV 72), `on` back; `tx drv4m` still adds on
    top; 50.1 MHz unchanged by any of it. With group 2's drive bytes aligned (g2_aligned) 70.2 MHz keeps group 2's own (DRIV not 50.1's),
    tbl4m reports group 2"""
    import test_fw_console as C
    bad = []; out = {}
    for g2a in (False, True):
        s, p = session(cal=g1_aligned_cal(g2a)); b = s.board
        t_end = s.m.t() + 60.0
        s.m.run(until=lambda: "rx: on " in s.ram_log() or s.m.t() > t_end, chunk=20000, max_seconds=1200); s.run_for(1.0)
        ok("rx: on " in s.ram_log(), "receiver not running: %s" % s.ram_log()[-400:], bad)
        C.connect(s)
        def key(hz):
            p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
            l0 = len(s.ram_log())
            keyed(s, p, bad, hz=hz, lo=hz - 100000, hi=hz + 100000); s.run_for(0.3)
            r = dict(pocv=dm(s, 1), driv=dm(s, 2), log=[x for x in s.ram_log()[l0:].splitlines() if "tx: 4 m" in x])
            ptt(p, 0); p.call(F.TX_ABORT); s.run_for(0.6)
            return r
        r50 = key(50100000); r70 = key(70200000); tag = "g2 aligned" if g2a else "g2 ROM"
        t = C.cmd(s, "tx tbl4m")
        if not g2a:
            ok((r70["pocv"], r70["driv"]) == (r50["pocv"], r50["driv"]) and (r70["pocv"], r70["driv"]) != (60, 72),
               "%s: 70.2 MHz POCV / DRIV %s / %s (want 50.1 MHz's %s / %s, group 1's tables)" % (tag, r70["pocv"], r70["driv"], r50["pocv"], r50["driv"]), bad)
            ok(any("Po / power curve / drive bytes of group 1" in x for x in r70["log"]), "%s: 70.2 log %r" % (tag, r70["log"]), bad)
            ok("tbl4m on - Po points / power curve / drive bytes of group 1" in t, "%s: tx tbl4m %r" % (tag, t[-300:]), bad)
            t = C.cmd(s, "tx tbl4m off"); r = key(70200000)
            ok("tbl4m off" in t and (r["pocv"], r["driv"]) == (60, 72), "%s: tbl4m off: POCV / DRIV %s / %s (want group 2's ROM 60 / 72)" % (tag, r["pocv"], r["driv"]), bad)
            C.cmd(s, "tx tbl4m on"); C.cmd(s, "tx drv4m 10"); r = key(70200000)
            ok(r["driv"] == min(255, r50["driv"] + 10), "%s: drv4m 10 on top: DRIV %s (want %s)" % (tag, r["driv"], r50["driv"] + 10), bad)
            C.cmd(s, "tx drv4m 0"); r = key(50100000)
            ok((r["pocv"], r["driv"]) == (r50["pocv"], r50["driv"]), "%s: 50.1 MHz changed: %s" % (tag, r), bad)
            t2 = C.cmd(s, "tx cal"); ok("Po / curve / drive of group 1 (group 2's never aligned)" in t2, "%s: tx cal 4 m line %r" % (tag, t2[-300:]), bad)
        else:
            ok(r70["driv"] != r50["driv"] and "drive bytes of group 2" in t and any("Po / power curve / drive bytes of group 2" in x for x in r70["log"]),
               "%s: 70.2 MHz DRIV %s (50.1: %s), tx tbl4m %r, log %r" % (tag, r70["driv"], r50["driv"], t[-300:], r70["log"]), bad)
        out[tag] = dict(r50={k: r50[k] for k in ("pocv", "driv")}, r70={k: r70[k] for k in ("pocv", "driv")})
        ok(all(not e.writes for e in b.eeproms if e.addr not in (0x51, 0x53)), "%s: EEPROM outside block S's chips written" % tag, bad)
        ok(not s.m.violations, "%s: violations %s" % (tag, s.m.violations[:3]), bad)
    print("t_4m_tables: %s" % out, flush=True)
    return bad


# ------------------------------------------------------------------ 20261221: PA protection, the IF notch 37-50 MHz, Po per band row, bias
def con_session(cal=None):
    """a session with the console connected and the receiver running (as t_4m_drive)"""
    import test_fw_console as C
    s, p = session(cal=cal)
    t_end = s.m.t() + 60.0
    s.m.run(until=lambda: "rx: on " in s.ram_log() or s.m.t() > t_end, chunk=20000, max_seconds=1200); s.run_for(1.0)
    C.connect(s)
    return s, p, C
def con_tune(s, p, C, hz, secs=2, pct=100, bad=None, settle=0.6):
    """`tx tune` at hz / pct from the console; returns (console text, the ON log line, log since the key)"""
    p.call(F.SET_FREQ, F.freq(hz)); s.run_for(0.3)
    C.cmd(s, "tx power %d" % pct)
    l0 = len(s.ram_log())
    t = C.cmd(s, "tx tune %d" % secs)
    s.run_for(settle)
    log = s.ram_log()[l0:]
    on = [x for x in log.splitlines() if "tx: ON %d Hz band row" % hz in x]
    return t, (on[-1] if on else ""), log
def con_off_wait(s, C, t=3.0):
    C.cmd(s, "tx off"); t0 = s.m.t()
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > t, chunk=20000, max_seconds=600); s.run_for(0.8)


@test
def t_nofilter_if():
    """20261221 (radio 2026-12-20, v80, 100 %: 36 MHz 3.15 W, 40 MHz 0.00 W, 45 MHz 0.01 W, 50.1 MHz 7.91 W): the drive filters TXF1S
    (25~49.99, an elliptic low pass with zeros at 41.1 / 54.3 MHz) and TXF2S (50~470, a high pass with zeros at 28.0 / 41.0 MHz) both notch
    the 38.85 MHz IF (SM p.91): 37 .. 50 MHz is class 2 (no TX filter) for every source. `tx class`: 32 / 36.999 MHz 1, 37 / 40 / 45 /
    49.999999 MHz 2, 50 MHz 0; SET_FREQ 40 MHz + ARM TUNE -> EDENIED / BAND with the IF-notch reason, nothing keyed; 36 MHz still keys"""
    s, p, C = con_session(); bad = []
    for hz, want in ((32000000, 1), (36999999, 1), (37000000, 2), (40000000, 2), (45000000, 2), (49999999, 2), (50000000, 0), (300000000, 2)):
        t = C.cmd(s, "tx class %d" % hz); ok("class %d at %d Hz" % (want, hz) in t, "tx class %d: %r (want %d)" % (hz, t[-160:], want), bad)
    t = C.cmd(s, "tx class 40000000"); ok("IF notch 37-50 MHz" in t, "class text 40 MHz: %r" % t[-160:], bad)
    enable(p); p.call(F.SET_FREQ, F.freq(40000000)); s.run_for(0.5)
    st, d, _ = arm(p, 40000000, 40000000, 100, 0xFE)
    ok(st == F.EDENIED and d == TXR["BAND"], "ARM TUNE at 40 MHz: %s %s (want EDENIED / BAND)" % (st, d), bad)
    ok(any("no TX filter for 40.000 MHz (37-50 MHz: the drive filters notch the 38.85 MHz IF" in l for l in tx_lines(s)), "40 MHz reason: %s" % tx_lines(s)[-3:], bad)
    ok(not sctxs(s) and not bus_ev(s, 0, "SCTXS"), "40 MHz: SCTXS seen", bad)
    t, on, log = con_tune(s, p, C, 36000000, pct=50)
    ok(sctxs(s) and on and "band row 20" in on and s.board.pa.mw() > 0, "36 MHz TUNE: %r %r mw %.0f" % (t[-160:], on, s.board.pa.mw()), bad)
    con_off_wait(s, C)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_4m_cap():
    """20261221 (radio 2026-12-20, v80, 100 %: Id >= 3003 mA at 60 / 62 MHz, 2605 at 64, 2473 at 66, 1765 at 68, 1388 at 70 MHz; 1783 mA at
    50.1 MHz): the power cap in band row 24 so that Id stays near the 50 MHz value - 30 % at 60 MHz, 25 % at 62 .. 66 MHz, linear to 50 % at
    68 MHz, 50 % to 69.99 MHz (v82: 68 MHz tripped the Id guard on the radio), none in the 4 m band (70.2 MHz) and none in row 23 (50.1 / 59.9 MHz). The ON line says the capped power, a "PA protection" log line names
    the cap, EV_TX_STATE ON carries O705_TXF_PAPROT (0x08); a setting below the cap (20 % at 60 MHz) is not touched"""
    s, p, C = con_session(); bad = []
    C.cmd(s, "tx enable on")
    for hz, pct, want in ((60000000, 100, 30), (62000000, 100, 25), (64000000, 100, 25), (66000000, 100, 25), (67000000, 100, 37), (68000000, 100, 50), (69900000, 100, 50),
                          (70200000, 100, 100), (50100000, 100, 100), (59900000, 100, 100), (60000000, 20, 20)):
        p.drain(); e0 = len(p.events)
        t, on, log = con_tune(s, p, C, hz, pct=pct)
        capped = want < pct
        ok(sctxs(s) and (" power %d %%" % want) in on, "%d Hz at %d %%: ON line %r (want power %d %%) %r" % (hz, pct, on, want, t[-120:]), bad)
        ok(("tx: PA protection: power %d %% -> %d %%" % (pct, want) in log) == capped, "%d Hz at %d %%: PA protection line %s" % (hz, pct, [x for x in log.splitlines() if "PA protection" in x]), bad)
        fl = i32(s, "rad_tx_flags")
        ok(bool(fl & 0x08) == capped, "%d Hz at %d %%: application rad_tx_flags %#x (EV_TX_STATE)" % (hz, pct, fl), bad)
        con_off_wait(s, C)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_id_fold():
    """20261221: the drain current guard in every band. 14.1 MHz TUNE 50 %, the PA model's current + 1400 mA (Id ~2.7 A: above 2.6 A, below
    the 3 A cut): after 200 ms the power folds 50 % -> 37 % (POCV lower, still keyed - Id below 2.6 A then), the log names it, EV_TX_STATE
    ON again with O705_TXF_PAPROT; the next key-up at 14.15 MHz keeps the fold (37 %), at 15.5 MHz (> 1 MHz away) it ends. At 10 % with
    + 2100 mA (Id ~2.75 A, the lowest fold): un-keyed with reason PA current (7) after ~200 ms, not by the 3 A cut"""
    s, p, C = con_session(); bad = []; b = s.board
    C.cmd(s, "tx enable on")
    t, on, log = con_tune(s, p, C, 14100000, secs=6, pct=50, settle=0.1)
    pocv0 = dm(s, 1); p.drain(); e0 = len(p.events); l0 = len(s.ram_log())
    b.pa.extra_ma = 1400
    s.run_for(0.6)
    log = s.ram_log()[l0:]
    ok(sctxs(s) and "tx: PA protection: Id" in log and "power 50 % -> 37 %" in log, "fold: SCTXS %s log %r" % (sctxs(s), [x for x in log.splitlines() if "tx:" in x][-4:]), bad)
    ok(0 < dm(s, 1) < pocv0, "POCV %d -> %d" % (pocv0, dm(s, 1)), bad)
    fl = (i32(s, "rad_tx_st"), i32(s, "rad_tx_flags"))
    ok(fl[0] == 2 and fl[1] & 0x08, "EV_TX_STATE after the fold (application st, flags): %s" % (fl,), bad)
    s.run_for(0.5)
    ok(sctxs(s) and s.ram_log()[l0:].count("tx: PA protection: Id") == 1, "a second fold: %r" % [x for x in s.ram_log()[l0:].splitlines() if "PA protection" in x], bad)
    t = C.cmd(s, "tx status"); ok("current fold 37 %" in t, "tx status: %r" % [x for x in t.splitlines() if "PA protection" in x], bad)
    b.pa.extra_ma = 0
    con_off_wait(s, C)
    t, on, log = con_tune(s, p, C, 14150000, pct=50)
    ok(" power 37 %" in on and "drain current fold" in log, "14.15 MHz: fold kept: %r" % on, bad)
    con_off_wait(s, C)
    t, on, log = con_tune(s, p, C, 15500000, pct=50)
    ok(" power 50 %" in on and "power fold to 37 % (Id at 14100000 Hz) ended" in log, "15.5 MHz: fold ended: %r %r" % (on, [x for x in log.splitlines() if "fold" in x]), bad)
    con_off_wait(s, C)
    t, on, log = con_tune(s, p, C, 14100000, secs=5, pct=10, settle=0.1)
    p.drain(); e0 = len(p.events); l0 = len(s.ram_log()); t0 = s.m.t()
    b.pa.extra_ma = 2100
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600)
    dt = s.m.t() - t0; s.run_for(0.5)
    st = [i32(s, "rad_tx_reason")]
    ok(not sctxs(s) and 0.18 <= dt <= 0.8 and st and st[-1] == TXR["ID"], "10 %% + 2100 mA: SCTXS %s after %.2f s, states %s" % (sctxs(s), dt, st), bad)
    ok("(the lowest fold): un-keyed" in s.ram_log()[l0:] and u8(s, "tx_dbg_drop") != TXR["ID"], "lowest fold log / IRQ drop %d: %r" % (u8(s, "tx_dbg_drop"), tx_lines(s)[-4:]), bad)
    b.pa.extra_ma = 0
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_po_corr():
    """20261221: the Po meter per band row: `tx status` while keyed shows the corrected Po and the raw one with the factor. 20261222v98: the table
    measured on this radio 2026-12-22 (Siglent, 50 dB pad, out/po_v98_siglent.txt) with two anchors a point - the factor at 10 % and at 100 %,
    linear in the raw power between them (the radio's detector reads ~25 % low at 1 W but 40-55 % low at 9 W on most HF rows). Keyed at 10 % and
    100 %: the factor lies within the anchors of the row's points around hz, is not lower at 100 % than at 10 % (every point here has
    k_lo < k_hi), and Po = raw x factor"""
    s, p, C = con_session(); bad = []
    import re
    C.cmd(s, "tx pocorr on"); C.cmd(s, "tx enable on")   # 20261228: off by default (t_po_corr_off)
    # hz -> (lowest, highest) factor x 1000 of the anchors of the points around it (rtcore/tx.c pocorr)
    for hz, (klo, khi) in ((14200000, (1194, 1771)), (28500000, (1417, 1854)), (52000000, (900, 1338)), (144200000, (1427, 1646)), (7100000, (1331, 1766)), (432200000, (978, 1125))):
        ks = []
        for pct in (10, 100):
            p.drain()
            con_tune(s, p, C, hz, secs=3, pct=pct, settle=0.8)
            t = C.cmd(s, "tx status")
            m = re.search(r"tx: Po (\d+)\.(\d) W \(raw (\d+)\.(\d) W x (\d+)\.(\d{3}), 20261222v98 Siglent table\)", t)
            ok(m, "%d Hz %d %%: status %r" % (hz, pct, t[:400]), bad)
            if m:
                k = int(m.group(5)) * 1000 + int(m.group(6)); ks.append(k)
                po, raw = int(m.group(1)) * 10 + int(m.group(2)), int(m.group(3)) * 10 + int(m.group(4))
                ok(klo <= k <= khi, "%d Hz %d %%: factor %d outside the anchors %d..%d" % (hz, pct, k, klo, khi), bad)
                ok(raw > 0 and abs(po - raw * k / 1000.0) <= 1.0 + k / 1000.0, "%d Hz %d %%: Po %d raw %d (0.1 W) factor %d" % (hz, pct, po, raw, k), bad)
            con_off_wait(s, C)
        ok(len(ks) == 2 and ks[0] <= ks[1], "%d Hz: factor at 10 %% %s not <= at 100 %%" % (hz, ks), bad)
        print("po_corr %d Hz factors 10/100 %%: %s" % (hz, ks))
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_rf_ovr_tx():
    """20261222v95: the receive-word override `rf ovr` and TX: enabling TX clears an override first (the stock row 24 frame 00 f1 61 91 41 and L7 are back before TX can
    be keyed); with TX enabled `rf ovr` is refused; `tx enable off` allows it again"""
    s, p, C = con_session(); bad = []; b = s.board
    def lpf(): return sorted(k for k in range(1, 8) if b.rfbus.relay["L%d" % k] == 1)
    p.call(F.SET_FREQ, F.freq(70200000)); s.run_for(0.8)
    r = C.cmd(s, "rf ovr lpf 6"); s.run_for(0.4)
    ok("override ON" in r and lpf() == [6], "override: L%s %r" % (lpf(), r[-160:]), bad)
    C.cmd(s, "tx enable on"); s.run_for(0.8)
    ok(lpf() == [7] and "no override" in C.cmd(s, "rf ovr"), "TX enable cleared the override: L%s" % (lpf(),), bad)
    r = C.cmd(s, "rf ovr lpf 6"); ok("refused: TX is enabled" in r and lpf() == [7], "refused with TX enabled: L%s %r" % (lpf(), r[-160:]), bad)
    C.cmd(s, "tx enable off"); s.run_for(0.3)
    r = C.cmd(s, "rf ovr lpf 6"); s.run_for(0.4)
    ok("override ON" in r and lpf() == [6], "after TX enable off: L%s %r" % (lpf(), r[-160:]), bad)
    C.cmd(s, "rf ovr off")
    ok(not s.m.violations and not s.board.sub.txs, "violations %s / transmit seen" % s.m.violations[:3], bad)
    return bad


PO_DRIVE_V93 = {"28500000/50": (146, 97, 0, 0), "52000000/50": (146, 96, 0, 0), "14100000/50": (146, 96, 0, 0)}   # "hz/pct" -> (POCV, DRIV, FIDV, DIDV) as v93 sent them (run on the v93 image 2026-12-22: the Po correction is display only)


@test
def t_po_table():
    """20261222v94: the Po correction table and its coverage, `tx pocorr`. 20261222v98: every TX row measured on this radio 2026-12-22 (Siglent,
    50 dB pad, out/po_v98_siglent.txt) - each point lists its factor at 10 % / at 100 % (spot checks: 630 m x23.865/22.303, 14.2 MHz x1.194/1.771,
    the three row 18 points, 50.2 MHz x0.900/1.338, 70.2 MHz x3.245/3.858, 432.2 MHz x0.978/1.125); only rows 21 / 22 (TX refused), 25 and 26 have
    NO data (x1.000); the correction is display only: the drive words (POCV, DRIV, FIDV, DIDV) at 28.5 MHz 50 %, 52 MHz 50 %, 14.1 MHz 50 % are
    those of v93 and the 4 m cap (30 % at 60 MHz) / PA protection still apply (the ON log's power); every factor is a plausible reading error of
    the detector: 0.7 .. 5.5, 630 m (no LPF, the coupler far off at 475 kHz) up to 25 (a bad table entry cannot hide a power error)"""
    import re
    s, p, C = con_session(); bad = []; res = {}
    C.cmd(s, "tx pocorr on")   # 20261228: off by default (t_po_corr_off)
    t = C.cmd(s, "tx pocorr"); res["pocorr"] = t
    ok("Po meter correction" in t and "display only" in t, "header %r" % t[:300], bad)
    for row, pts in ((0, ("0.475 MHz x23.865/22.303",)), (10, ("14.200 MHz x1.194/1.771",)),
                     (18, ("28.000 MHz x1.265/1.589", "28.500 MHz x1.417/1.854", "29.600 MHz x1.524/2.030")),
                     (23, ("50.200 MHz x0.900/1.338", "54.000 MHz x0.956/1.321", "57.000 MHz x1.287/1.760")),
                     (24, ("60.000 MHz x1.910/2.449", "70.200 MHz x3.245/3.858")), (27, ("144.200 MHz x1.427/1.646",)), (28, ("400.000-470.000 MHz", "432.200 MHz x0.978/1.125"))):
        line = [l for l in t.splitlines() if l.startswith("tx: row %d " % row)]
        ok(line and all(x in line[0] for x in pts), "row %d: %r (want %s)" % (row, line, pts), bad)
    ok("no data (x1.000): 21 22 25 26 " in t, "no-data rows: %r" % [l for l in t.splitlines() if "no data" in l], bad)
    ok(all(len(l) < 300 for l in t.splitlines()), "a line longer than the console's 320: %s" % [len(l) for l in t.splitlines()], bad)
    for l in t.splitlines():
        if not l.startswith("tx: row "): continue
        fs = [int(a) * 1000 + int(b) for a, b in re.findall(r"x(\d+)\.(\d{3})", l)] + [int(a) * 1000 + int(b) for a, b in re.findall(r"/(\d+)\.(\d{3})", l)]
        hi = 25000 if l.startswith("tx: row 0 ") else 5500
        ok(fs and all(700 <= f <= hi for f in fs), "%s: factors out of 0.7 .. %d: %s" % (l[:24], hi / 1000, fs), bad)
    C.cmd(s, "tx enable on")
    for hz, pct in ((28500000, 50), (52000000, 50), (14100000, 50)):
        con_tune(s, p, C, hz, secs=3, pct=pct, settle=0.8)
        dp = s.board.rfbus.dac["DPSTB"]
        res["%d/%d" % (hz, pct)] = (dm(s, 1), dm(s, 2), dp.get(1), dp.get(2))
        con_off_wait(s, C)
    for k, v in PO_DRIVE_V93.items():
        ok(res.get(k) == v, "drive words at %s: %s, v93 had %s (the Po correction must not move them)" % (k, res.get(k), v), bad)
    ok(PO_DRIVE_V93, "no v93 reference filled in", bad)
    con_tune(s, p, C, 60000000, secs=3, pct=100, settle=0.8)
    ok("power 100 % -> 30 %" in s.ram_log() or "PA protection: power 100 % -> 30 %" in s.ram_log(), "4 m cap at 60 MHz not applied: %s" % [l for l in s.ram_log().splitlines() if "PA protection" in l][-2:], bad)
    con_off_wait(s, C)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    print("po_table", {k: v for k, v in res.items() if k != "pocorr"})
    return bad


@test
def t_po_corr_off():
    """20261228 (GitHub issue 16, KC3PZD: Po 15.6 W at 2 m 100 % = raw 9.5 W x 1.646): the Po correction table was measured on ONE radio (the
    owner's, Siglent 2026-12-22) and is wrong on every other radio, so it is OFF by default: setting txpocorr (0 | 1, default 0; the
    application stores "pocorr", MENU > Meters > Po bench correction, app rad_pocorr 0); the meter and `tx status` show the raw Po of this
    radio's calibration table (Po = raw, no factor); `tx pocorr` says OFF; `tx pocorr on` (or txpocorr=1) brings the table back (x factor,
    20261222v98 Siglent table), `tx pocorr off` removes it; other values refused"""
    import re
    s, p, C = con_session(); bad = []
    n = len(p.events)
    st, d, ans = p.call(F.SETTINGS_GET, F.setting("txpocorr"))
    ok(st == F.OK and any(b"txpocorr=0" in e[2] for e in p.events[n:] if e[0] == 0x8027), "txpocorr default: %s %r" % (st, [e[2][:24] for e in p.events[n:] if e[0] == 0x8027]), bad)
    ok("rad_pocorr" in s.syms and struct.unpack("<i", s.m.mem(s.syms["rad_pocorr"], 4))[0] == 0, "MENU > Meters > Po bench correction shows off by default (app rad_pocorr)", bad)
    for kv in ("txpocorr=2", "txpocorr=", "txpocorr=a", "txpocorr=1x"):
        st, d, _ = p.call(F.SETTINGS_PUT, F.setting(kv)); ok(st != F.OK, "%s accepted (%s)" % (kv, st), bad)
    t = C.cmd(s, "tx pocorr"); ok("Po meter correction OFF" in t, "tx pocorr (default off): %r" % t[:300], bad)
    C.cmd(s, "tx enable on")
    hz = 144200000
    con_tune(s, p, C, hz, secs=3, pct=100, settle=0.8)
    t = C.cmd(s, "tx status")
    m = re.search(r"tx: Po (\d+)\.(\d) W \(raw\), SWR", t)
    ok(m and int(m.group(1)) * 10 + int(m.group(2)) > 0, "off: status %r" % t[:400], bad)
    ok("Siglent table" not in t, "off: the factor still shown: %r" % t[:400], bad)
    con_off_wait(s, C)
    t = C.cmd(s, "tx pocorr on"); ok("Po meter correction ON" in t, "tx pocorr on: %r" % t[:300], bad)
    con_tune(s, p, C, hz, secs=3, pct=100, settle=0.8)
    t = C.cmd(s, "tx status")
    m = re.search(r"tx: Po (\d+)\.(\d) W \(raw (\d+)\.(\d) W x (\d+)\.(\d{3}), 20261222v98 Siglent table\)", t)
    ok(m and 1427 <= int(m.group(5)) * 1000 + int(m.group(6)) <= 1646, "on: status %r" % t[:400], bad)
    con_off_wait(s, C)
    n = len(p.events)
    p.call(F.SETTINGS_GET, F.setting("txpocorr"))
    ok(any(b"txpocorr=1" in e[2] for e in p.events[n:] if e[0] == 0x8027), "txpocorr after tx pocorr on: %r" % [e[2][:24] for e in p.events[n:] if e[0] == 0x8027], bad)
    t = C.cmd(s, "tx pocorr off"); ok("Po meter correction OFF" in t, "tx pocorr off: %r" % t[:300], bad)
    st, d, _ = p.call(F.SETTINGS_PUT, F.setting("txpocorr=1")); ok(st == F.OK, "txpocorr=1: %s" % st, bad)
    t = C.cmd(s, "tx pocorr"); ok("Po meter correction ON" in t, "after txpocorr=1: %r" % t[:300], bad)
    t = C.cmd(s, "tx pocorr maybe"); ok("usage" in t, "tx pocorr maybe: %r" % t[:200], bad)
    t = C.cmd(s, "tx help"); ok("tx pocorr [on|off]" in t, "tx help: %r" % t[-400:], bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad



def stock_po_mw(cal, g, forl, ref):
    """ICOM's Po (decompiled stock FUN_200b54xx, part_010.c ~5530): FORL x point 6 / ref(f) (the power-balance FORL at 100 % of the
    frequency), then interpolated over the group's points 0, 0.1, 0.5, 1, 2.5, 5, 10 W with point 6 taken as point 6 x 19 / 20"""
    pts = [0] + [cal[0x18 + 14 * g + 2 * k] | cal[0x19 + 14 * g + 2 * k] << 8 for k in range(1, 7)]
    p6 = pts[6]; x = forl * p6 // ref if ref else forl
    xs = pts[:]; xs[6] = p6 * 19 // 20; ys = [0, 100, 500, 1000, 2500, 5000, 10000]
    i = 0
    while i < 7 and x >= xs[i]: i += 1
    i = 6 if i == 7 else max(i, 1)
    return ys[i - 1] + (ys[i] - ys[i - 1]) * (x - xs[i - 1]) // (xs[i] - xs[i - 1])


@test
def t_po_balance():
    """20261228 (issues 16 / 5; owner's radio: FORL ~0.75 x the Po points at the real 10 W on every band): ICOM's Po meter divides FORL by the
    POWER BALANCE value of the frequency (u16 FORL at 100 % from SM p.24 steps 13-22: HF cal +0x152 + 2 x sub-band (the sub-bands of the
    +0x13E balance bytes), 50M +0x166 x3, 144M +0x16C x3, 430M +0x172 x4 over the +0x148.. frequency axes; 70M none) times point 6, and
    takes point 6 as x19/20 (decompiled stock, `part_010.c` ~5530). A block whose 12-15 MHz balance value is 3/4 of point 6: 14.2 MHz TUNE
    shows the stock Po of its FORL (x 4/3), 7.1 MHz (balance = point 6) the stock Po without the factor; `tx cal` lists the balance values"""
    import re
    cal = bytearray(eur_cal()); g0p6 = cal[0x24] | cal[0x25] << 8
    ref = g0p6 * 3 // 4; cal[0x15C] = ref & 0xFF; cal[0x15D] = ref >> 8          # sub-band 5 (12..15 MHz)
    s, p, C = con_session(cal=bytes(cal)); bad = []
    t = C.cmd(s, "tx cal")
    ok("balance" in t and (" %d " % ref) in t, "tx cal: no balance values / %d missing: %r" % (ref, [l for l in t.splitlines() if "balance" in l]), bad)
    C.cmd(s, "tx enable on")
    for hz, r in ((14200000, ref), (7100000, g0p6)):
        con_tune(s, p, C, hz, secs=3, pct=100, settle=0.8)
        st = C.cmd(s, "tx status")
        m = re.search(r"tx: Po (\d+)\.(\d) W .*\(FORL (\d+) ", st)
        ok(m, "%d Hz: status %r" % (hz, st[:300]), bad)
        if m:
            shown = int(m.group(1)) * 10 + int(m.group(2)); forl = int(m.group(3)); want = stock_po_mw(cal, 0, forl, r) // 100
            ok(forl > 20 and abs(shown - want) <= 1, "%d Hz: Po %d (0.1 W) for FORL %d, stock %d" % (hz, shown, forl, want), bad)
            print("po_balance %d Hz FORL %d Po %d stock %d" % (hz, forl, shown, want))
        con_off_wait(s, C)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad

@test
def t_pocv_rx():
    """20261228 (radio: every key rose over ~1.2 s to full power, CW included): POCV (IC111 DA1, the APC target, SM p.86 IC1051 + / R1066 and
    R1059 -> the AM half) is held in receive, as stock writes it at the band set-up already in receive (main/diag/M_TX.md 2.2) and keeps it at
    the un-key (2.4: only DRIV / FIDV / DIDV go to 0). With POCV 0 both halves of IC1051 pull the gain bus (C1008 2.2 uF) down through D1052 /
    D1051; after the key it recharged only through R1009 4.7 M. Receiver running, TX disabled: DA1 = the 100 % POCV of the TX frequency's row
    within 1 s; tuned to another row: rewritten; keyed at 10 %: the key's own POCV; after the un-key: the receive POCV again (never 0). 20261229 (radio: POCV alone did not help): ICCV (IC111 DA3) is held the same way - with ICCV 0 the IDP half of IC1052 held
    the bus down through D1056 / R1076 470 R (SM p.86); stock writes ICCV at the band set-up too (M_TX.md 2.2). Radio 20261229v03: full power in ~12 ms"""
    s, p, C = con_session(); bad = []
    import re
    p.call(F.SET_FREQ, F.freq(14200000)); s.run_for(1.2)
    rx14 = dm(s, 1)
    ok(rx14 >= 150, "receive, TX disabled, 14.2 MHz: POCV %d (want the 100 %% value, >= 150)" % rx14, bad)
    ic14 = dm(s, 3)
    ok(ic14 > 0, "receive, 14.2 MHz: ICCV %d (want the row's drain-current limit, not 0: IC1052 pin 7 pulls the bus down via D1056 with ICCV 0)" % ic14, bad)
    p.call(F.SET_FREQ, F.freq(144200000)); s.run_for(1.2)
    rx144 = dm(s, 1)
    ok(rx144 >= 150, "receive, 144.2 MHz: POCV %d" % rx144, bad)
    C.cmd(s, "tx enable on")
    t, on, lg = con_tune(s, p, C, 14200000, secs=2, pct=10, settle=0.6)
    m = re.search(r"POCV (\d+)", on or "")
    ok(m and dm(s, 1) == int(m.group(1)) and int(m.group(1)) < rx14, "keyed at 10 %%: POCV %d, ON line %r (receive %d)" % (dm(s, 1), on, rx14), bad)
    con_off_wait(s, C); s.run_for(0.5)
    ok(dm(s, 1) == rx14, "after the un-key: POCV %d, want the receive value %d" % (dm(s, 1), rx14), bad)
    ok(dm(s, 3) == ic14, "after the un-key: ICCV %d, want the receive value %d" % (dm(s, 3), ic14), bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad


@test
def t_idle_bias():
    """20261221 (owner: the 4 m bias alignment of SM p.23 by hand, RAM only): `tx bias 2 100 200` (group 2 = 70M) then `tx idle 3` at 70.2
    MHz: keyed with DRIV 0, POCV 0, the IF-DSP output 60 dB down (7E 05 00 3C), FIDV 100 / DIDV 200 on IC131; no RF (PA model 0 mW); at the
    un-key the log gives the mean idling current (the model's 250 mA -> ~350 mA on the IDL scale). `tx bias 2 120 210` while keyed: written
    at once. `tx bias` lists every group; out of range / bad group refused; `tx bias 2 off` back to the block. Idle with + 1300 mA (>= 1.5 A):
    un-keyed with reason PA current. The EEPROM is never written"""
    s, p, C = con_session(); bad = []; b = s.board
    C.cmd(s, "tx enable on")
    for bad_cmd in ("tx bias 5 1 1", "tx bias 2 256 0", "tx bias 2 1 300", "tx bias 2 1"):
        t = C.cmd(s, bad_cmd); ok("usage" in t, "%s accepted: %r" % (bad_cmd, t[-160:]), bad)
    t = C.cmd(s, "tx bias 2 100 200"); ok("group 2: FIDV 100 DIDV 200 (RAM only" in t, "tx bias 2 100 200: %r" % t[-200:], bad)
    t = C.cmd(s, "tx bias"); ok("group 2: FIDV / DIDV 100 / 200 (tx bias, RAM" in t and "group 0:" in t and "group 4:" in t, "tx bias: %r" % t[-600:], bad)
    p.call(F.SET_FREQ, F.freq(70200000)); s.run_for(0.3)
    n = len(b.dspfpga.words); l0 = len(s.ram_log())
    t = C.cmd(s, "tx idle 3"); s.run_for(0.6)
    dp = b.rfbus.dac["DPSTB"]
    ok(sctxs(s) and "IDLE: no drive (DRIV 0 POCV 0)" in t, "tx idle 3: %r" % t[-300:], bad)
    ok(dm(s, 1) == 0 and dm(s, 2) == 0 and (dp.get(1), dp.get(2)) == (100, 200), "idle DACs: POCV %d DRIV %d FIDV %s DIDV %s" % (dm(s, 1), dm(s, 2), dp.get(1), dp.get(2)), bad)
    ok(0x7E05003C in b.dspfpga.words[n:] and b.pa.mw() == 0, "idle: 7E05003C %s, mw %.0f" % (0x7E05003C in b.dspfpga.words[n:], b.pa.mw()), bad)
    t = C.cmd(s, "tx bias 2 120 210"); s.run_for(0.2)
    ok("applied now" in t and (dp.get(1), dp.get(2)) == (120, 210), "bias while keyed: %r FIDV %s DIDV %s" % (t[-120:], dp.get(1), dp.get(2)), bad)
    t0 = s.m.t(); s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 4.0, chunk=20000, max_seconds=600); s.run_for(0.5)
    import re
    m = re.search(r"tx: idle: Id (\d+) mA mean .* at 70200000 Hz group 2, FIDV 120 DIDV 210", s.ram_log()[l0:])
    ok(m and 300 <= int(m.group(1)) <= 420, "idle log: %r" % [x for x in s.ram_log()[l0:].splitlines() if "idle" in x], bad)
    t = C.cmd(s, "tx idle"); ok(m and ("last Id %s mA at 70200000 Hz, FIDV 120 DIDV 210" % m.group(1)) in t, "tx idle (last): %r" % t[-200:], bad)
    t = C.cmd(s, "tx bias 2 off"); ok("back to the calibration block" in t, "tx bias 2 off: %r" % t[-160:], bad)
    p.drain(); e0 = len(p.events)
    C.cmd(s, "tx idle 5"); s.run_for(0.3); t0 = s.m.t()
    b.pa.extra_ma = 1300
    s.m.run(until=lambda: not sctxs(s) or s.m.t() - t0 > 2.0, chunk=20000, max_seconds=600); s.run_for(0.5)
    st = [i32(s, "rad_tx_reason")]
    ok(not sctxs(s) and s.m.t() - t0 < 1.5 and st and st[-1] == TXR["ID"], "idle + 1300 mA: SCTXS %s states %s" % (sctxs(s), st), bad)
    b.pa.extra_ma = 0
    t, on, log = con_tune(s, p, C, 70200000, pct=50)
    ok(dm(s, 1) > 0 and dm(s, 2) > 0 and b.pa.mw() > 0, "TUNE after idle: POCV %d DRIV %d mw %.0f" % (dm(s, 1), dm(s, 2), b.pa.mw()), bad)
    con_off_wait(s, C)
    ok(all(not e.writes for e in b.eeproms if e.addr not in (0x51, 0x53)), "EEPROM outside block S's chips written (v87: the operating state goes into S within ~2 s)", bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    return bad



@test
def t_batt_limit():
    """20261221 (field use on the BP-272): ICOM's 5 W on the battery pack is the supply limit of FUN_200625a8 (main/diag/M_TX.md: VDL
    561..323 = 10.6..6.1 V -> the 5 W level d[5]; 323..259 a ramp to the 2.5 W level; at or below 259 = 4.9 V no transmit), ported in
    rtcore/tx.c values(). TUNE on 14.1 MHz: at VDL 700 (13.2 V, DC) 100 % gives more than 50 %; at VDL 392 (7.4 V, a charged pack) and
    VDL 330 (6.2 V, nearly empty) 100 % gives the 5 W level = POCV between 50 % and 51 % on DC; VDL 290 (5.5 V) less than that; VDL 250
    refused (PA supply too low)"""
    s, p = session(); bad = []; b = s.board; res = {}
    p.call(F.SET_FREQ, F.freq(HZ)); ok(enable(p)[0] == F.OK, "txenable", bad); s.run_for(0.4)
    def pocv(vdl, pct):
        b.sub.vdl = vdl; s.run_for(0.1)
        st, d, _ = arm(p, pct=pct); ok(st == F.OK, "TX_ARM %d %%: %s %s" % (pct, st, d), bad)
        ons = lambda: [l for l in s.ram_log().splitlines() if "tx: ON %d Hz" % HZ in l]
        n = ons()[-1:]
        st, d, _ = ptt(p, 1); s.run_for(0.3)
        on = ons()[-1:]
        on = on if on != n else []
        ptt(p, 0); s.run_for(0.4)
        m = re.search(r"POCV (\d+)", on[-1]) if on else None
        return int(m.group(1)) if m else None
    for k, (vdl, pct) in dict(dc100=(700, 100), dc50=(700, 50), dc51=(700, 51), bat100=(392, 100), low100=(330, 100), ramp100=(290, 100)).items():
        res[k] = pocv(vdl, pct)
    ok(all(v is not None for v in res.values()), "not keyed: %s %s" % (res, tx_lines(s)[-6:]), bad)
    if all(v is not None for v in res.values()):
        ok(res["dc100"] > res["dc51"] >= res["dc50"], "DC: 100 %% POCV %d, 51 %% %d, 50 %% %d" % (res["dc100"], res["dc51"], res["dc50"]), bad)
        ok(res["dc50"] <= res["bat100"] <= res["dc51"] and res["low100"] == res["bat100"], "battery 7.4 V / 6.2 V at 100 %%: POCV %d / %d, want the 5 W level (DC 50 %% %d .. 51 %% %d)" % (res["bat100"], res["low100"], res["dc50"], res["dc51"]), bad)
        ok(res["ramp100"] < res["bat100"], "5.5 V: POCV %d not below the 5 W level %d" % (res["ramp100"], res["bat100"]), bad)
    b.sub.vdl = 250; s.run_for(0.1); arm(p, pct=100)
    st, d, _ = ptt(p, 1); s.run_for(0.3)
    ok(not sctxs(s) and "PA supply too low" in s.ram_log(), "VDL 250 keyed: %s %s %s" % (st, d, tx_lines(s)[-3:]), bad)
    ptt(p, 0); s.run_for(0.3)
    ok(not s.m.violations, "violations %s" % s.m.violations[:3], bad)
    print("batt_limit", res)
    return bad

if __name__ == "__main__":
    import json, time
    names = sys.argv[1:] or list(TESTS)
    n = 0
    for k in names:
        t0 = time.time()
        try: bad = TESTS[k]()
        except Exception as e:
            import traceback; bad = ["exception %r" % e, traceback.format_exc()[-800:]]
        n += not bad
        print("%s fw-tx/%-20s %s" % ("PASS" if not bad else "FAIL", k, json.dumps({"bad": bad, "secs": round(time.time() - t0, 1)})), flush=True)
    print("TOTAL fw-tx: %d/%d passed" % (n, len(names)))
    sys.exit(0 if n == len(names) else 1)
