#!/usr/bin/env python3
"""Emulation tests of module m_ifdsp (main/diag/m_ifdsp.c): the IF-DSP + FPGA signal chain in RECEIVE - console
`ifdsp ...` and the test group m_ifdsp.

    DK_PREFIX=o705ifdsp scripts/dk.sh test python3 emu/diag/test_m_ifdsp.py [test ...]

Rig: rig.Session with dsprig's board in its QEMU-like configuration (the real programs' handshakes: a poll
80000000 is answered with a status word) plus three models of this file:
  RxModel   what a receiver behind the command words would report: it decodes the words the firmware put on
            RSPI3 (latest word per opcode) and the FPGA tuning word the sub-CPU was given, places the stations of
            `stations` (Hz, dBm) against the passband and answers status polls with class-1 words (S-meter field
            bits 25..16, law 253 + 5.08 x (dBm + 73) of Icom's program, 705-qemu/docs/research/dsp_mock.md 8; in
            AM / FM / DV every second word is a noise-sample word). It is a MODEL of the DSP side.
            Receiver HOLD: while bit 0 of the last word 01 is set, Icom's program reports level 0 / noise 0 and gives
            no audio, on EVERY band (shared emulator, 145 and 433 MHz FM: `ifdsp raw 0x01841e51` -> raw 0,
            `0x01841e50` -> raw 222 + audio). ICOM's firmware sets the bit around every change and while the
            synthesizer is unlocked, and clears it once tuned and locked.
  lock      UNLK (P0_4, 1 = LMX2571 locked) follows `board.sub.locked`: 0 with the open firmware 1.00 (FD 14 gives the
            FPGA its word but starts no local oscillator) and with ICOM's sub firmware in mode 2; OpenSub2 (FD 15)
            sets it for 25 MHz and above. A test may write `board.sub.locked` to move the line.
  MSharc    QSharc whose poll answer comes from RxModel
  OpenSub   the open sub-CPU diagnostic firmware as far as this module uses it: identity O705D1100D01, FD 13 / 14
            (tuning word by the stock rule 0x0800247A); `stock_sub=True` keeps ICOM's sub firmware model instead.
Expected words: docs/evidence/stock_rspi3_trace_705E140.txt (stock boot, 14.100 MHz USB FIL2) and the words Icom's
firmware sent when each control was stepped over CI-V (705-qemu/docs/research/dsp_mock.md 10.1)."""
import json, os, re, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig
from rig import Session, ROOT

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

TRACE = os.path.join(ROOT, "docs", "evidence", "stock_rspi3_trace_705E140.txt")
def stock_trace():
    w = [int(m, 16) for m in re.findall(r"RSPI3 tx=([0-9a-f]{8})", open(TRACE).read())]
    return w[w.index(0x00000000):]                      # from the default block on (the boot-select words belong to the boot)


class OpenSub(rig.DSub):
    def handle(self, f):
        if f[0] != 0xFD: return rig.DSub.handle(self, f)
        cmd, raw, a, i = f[1], f[2:-1], bytearray(), 0
        while i < len(raw):                             # bytes >= FB travel as FF 0x
            if raw[i] == 0xFF and i + 1 < len(raw): a.append(0xF0 | raw[i + 1] & 0x0F); i += 2
            else: a.append(raw[i]); i += 1
        self.fd_frames.append(f)
        if cmd in (0x13, 0x14) and len(a) == 4:
            w = int.from_bytes(a, "big")
            if cmd == 0x14 and w >= 25000000: w = w % 1000000 + 25162000
            w &= 0x3FFFFFFF
            if not (self.b.pwrs_on): self.b.violation("FPGA tuning word clocked with PWRS off")
            self.fp_words.append(w)
            out = bytearray([0xFD, cmd, 0x00])
            for x in w.to_bytes(4, "big"): out += bytes([0xFF, x & 0x0F]) if x >= 0xFB else bytes([x])
            self.txq.append(bytes(out + b"\xFE"))
        elif cmd == 0x12:                               # PLL_OFF: chip enable low (the LMX2571 unlocks; the next FD 15 starts it)
            self.locked = 0
            self.txq.append(bytes([0xFD, cmd, 0x00, 0xFE]))
        else:
            self.txq.append(bytes([0xFD, cmd, 0xE0, 0xFE]))


class RxModel:
    NOISE_MODES = (0x0A, 0x0B, 0x0C, 0x10)
    # gain of the signal path in front of the DSP's level measurement, dB, relative to HF without pre-amplifier. V/UHF: FITTED
    # to what the shared emulator showed with the stock gain bytes of word 27 (VHF 72: -97 dBm -> raw 222; UHF 68, P.AMP off:
    # -87 dBm -> raw 202), i.e. to the stock calibration targets S9 = -97 dBm (VHF) / -87 dBm (UHF) instead of -73 dBm.
    PATH_DB = ((25000000, 0.0), (75000000, 0.0), (300000000, 14.15), (1 << 32, 1.0))
    def __init__(self, s):
        self.s, self.b, self.fb = s, s.board, s.board.dspfpga
        self.stations = []                              # (Hz, dBm) unmodulated carriers
        self.floor_dbm = -118.0
        self.n = 0; self.seq = 0
        self.force = None                               # a fixed status word instead of the model

    def p(self, op): return self.b.ifdsp.p.get(op, 0)
    def w02(self):
        w = [x for x in self.fb.words if x >> 24 == 0x02]
        return w[-1] if w else 0
    def dial(self): return (self.p(0x13) & 0xFFFFFF) * 100
    def tuned(self):
        """the receiver hears the dial frequency only if the FPGA got the matching tuning word"""
        f = self.dial(); fp = getattr(self.b.sub, "fp_words", [])
        want = ifplan.word(f, getattr(self.b.sub, "plan", 0))           # (20261219v13: the plan of the last FD 15)
        return f if fp and fp[-1] == want else None
    def passband(self):
        """(lo, hi) in Hz relative to the dial"""
        last = [w for t, w in self.b.ifdsp.words if w >> 24 in (0x20, 0x21)]
        if not last: return None
        w = last[-1]; bfo = self.p(0x11) & 0x1FFF
        if bfo & 0x1000: bfo -= 0x2000
        mode = (self.p(0x22) >> 8) & 0xFF
        if w >> 24 == 0x20:
            lo, hi = ((w >> 9) & 0x1FF) * 25 - 8000, (w & 0x1FF) * 25; inv = w >> 22 & 1
        elif mode in (0x0B, 0x0C, 0x10):
            half = ((w & 0x3F) - 10) * 500 + 500; return (-half / 2, half / 2)
        else:
            c, wd = ((w >> 11) & 0x1FFF) * 5, (w & 0x3F) * 50; lo, hi = c - wd / 2, c + wd / 2; inv = w >> 9 & 1
        # audio = -off + bfo (inverted) or off - bfo
        return (bfo - hi, bfo - lo) if inv else (lo + bfo, hi + bfo)
    def level(self):
        f, pb = self.tuned(), self.passband()
        mw = 10 ** (self.floor_dbm / 10)
        if f is not None and pb:
            for hz, dbm in self.stations:
                if pb[0] <= hz - f <= pb[1]: mw += 10 ** (dbm / 10)
        import math
        return 10 * math.log10(mw)
    def held(self): return bool(self.p(0x01) & 1)       # receiver HOLD (word 01 bit 0): level 0, noise 0, no audio - on every band

    # ---- audio AGC (used by scenes that give the antenna level in dBm: test_m_lftime.Scene(dbm=...)).
    # FITTED to ICOM's IF-DSP program run in the stand-alone SHARC runner with the words this firmware sends (USB, FIL3, a
    # 1 kHz beat keyed to 15 % for 100 / 200 ms once a second; main/diag/M_LFTIME.md 5a): the tone on DCX_REC L is -9 dBFS RMS
    # = -6 dBFS peak for IF inputs from -10 to -80 dBFS (0.9 dB over 70 dB), marks down to 15 % of it. The gain comes down
    # at once and comes back after a hold of 50 ms at about 33 dB per time constant of the index in word 23 (table of
    # M_IFDSP.md): AGC slow (6.0 s) leaves the marks alone (15 -> 17 % in 200 ms), mid (1.6 s) lifts them to 24 %, fast (0.1 s)
    # has them back at 95 % after 90 ms. ASSUMED (not measured): the knee at -100 dBm with RF 255; the RF-gain byte of word
    # 23 lowers the maximum gain by AGC_RF_DB per step (the knee rises by as much). AGC off (word 00 bit 8 clear): the
    # maximum gain all the time, the scene clips at full scale.
    # AGC_FLAT: NOT ICOM's DSP - a receiver whose gain control removes the second marks even when set to slow (and gives a
    # -24 dBFS tone); the gain search of m_lftime is tested against it.
    AGC_TC = (0.1, 0.2, 0.3, 0.5, 0.8, 1.2, 1.6, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0)
    AGC_KNEE_DBM, AGC_SLOPE, AGC_OUT60_DBFS, AGC_RF_DB, AGC_REL_DB, AGC_HOLD_S = -100.0, 0.9 / 70.0, -6.0, 0.3, 33.0, 0.05
    AGC_FLAT = dict(AGC_SLOPE=4.0 / 30.0, AGC_OUT60_DBFS=-24.0, AGC_REL_DB=6000.0, AGC_HOLD_S=0.0)
    AGC_RF_WORKS = True                                 # False: a DSP whose RF-gain byte does nothing while the AGC is on
    def agc_rf(self): return (self.p(0x23) >> 8) & 0xFF
    def agc_on(self): return bool(self.p(0x00) & 0x100)
    def agc_tc(self): return self.AGC_TC[min(self.p(0x23) & 0xF, 12)]
    def agc_max_gain(self):
        """dBm at the antenna -> dBFS (peak of a tone) at the maximum gain the RF-gain byte allows"""
        g0 = self.AGC_OUT60_DBFS - (-60.0 - self.AGC_KNEE_DBM) * self.AGC_SLOPE - self.AGC_KNEE_DBM
        red = (255 - self.agc_rf()) * self.AGC_RF_DB
        return g0 - (red if self.AGC_RF_WORKS or not self.agc_on() else 0.0)
    def agc_gain(self, env_dbm, t):
        """gain (dBm -> dBFS) for the envelope level env_dbm at virtual time t; keeps the loop state"""
        gmax = self.agc_max_gain()
        if not self.agc_on(): self._agc = (t, gmax, t); return gmax
        out_knee = self.AGC_KNEE_DBM + self.AGC_OUT60_DBFS - (-60.0 - self.AGC_KNEE_DBM) * self.AGC_SLOPE - self.AGC_KNEE_DBM
        knee = out_knee - gmax                          # input level at which this maximum gain reaches the knee output
        want = gmax if env_dbm <= knee else out_knee + self.AGC_SLOPE * (env_dbm - knee) - env_dbm
        t0, g, th = getattr(self, "_agc", (t, want, t))
        if want <= g: g = want; th = t                  # down at once
        elif t - th >= self.AGC_HOLD_S: g = min(want, g + self.AGC_REL_DB / self.agc_tc() * max(0.0, t - t0))     # up after the hold, at the release rate
        self._agc = (t, g, th)
        return g
    def path_db(self):
        f = self.dial()
        return next(db for edge, db in self.PATH_DB if f < edge)
    def raw(self):
        if not self.p(0x00) & 0x400000: return 0        # not in receive
        if self.held(): return 0
        g = (self.p(0x27) >> 8) & 0xFF
        if not g: return 0                              # RX total gain 0 = deaf (Icom's program: a linear factor)
        import math
        fe = self.fe_db() if getattr(self, "fe_db", None) else 0.0      # (test_m_rxtx.py: the pre-amplifier of the receive path)
        v = 253 + 5.08 * (self.level() + fe + self.path_db() + 73 + 20 * math.log10(g / 0x4A))
        return max(0, min(1023, int(round(v))))
    def quiet(self):
        f, pb = self.tuned(), self.passband()
        return bool(f is not None and pb and any(pb[0] <= hz - f <= pb[1] and dbm > -115 for hz, dbm in self.stations))
    def status(self):
        if self.force is not None: return self.force
        self.n += 1
        w = 0x10000000 | self.raw() << 16
        if (self.p(0x22) >> 8) & 0xFF in self.NOISE_MODES and self.n & 1:
            self.seq = (self.seq + 1) & 0xFF
            w |= 2 << 26 | self.seq << 8 | (0 if self.held() else 2 if self.quiet() else 81)
        return w


class MSharc(dsprig.QSharc):
    def poll(self):
        self.poll_word = self.b.rxm.status()
        dsprig.QSharc.poll(self)


def new(stock_sub=False, stations=((14101000, -73.0),)):
    inner = dsprig.make_setup(qemu=True)
    def setup(s):
        inner(s)
        b = s.board; fb = b.dspfpga
        fb.sharc.__class__ = MSharc
        fb.rxm = b.rxm = RxModel(s); b.rxm.stations = list(stations)
        b.sub.fd_frames = []; b.sub.fp_words = []; b.sub.locked = 0
        b.ext[(0, 4)] = lambda: 1 if b.sub.locked else 0        # UNLK
        if not stock_sub: b.sub.__class__ = OpenSub; b.sub.ident = b"O705D1100D01"
    setup.__module__ = "dsprig"                         # (rig.Session: do not attach dsprig's default board as well)
    s = Session(flags=3, setup=setup)
    return s

def wire(s, start=0):
    """command words on RSPI3 without polls / reads"""
    return [w for w in s.board.dspfpga.words[start:] if w not in (0x80000000, 0xFFFFFFFF)]
def mark(s): return len(s.board.dspfpga.words)
def hx(ws): return " ".join("%08x" % w for w in ws)
def pend(s): return bytes(s.h.rxbuf).decode(errors="replace")     # console text that arrived outside a command (the module's poll)
def end(s, bad):
    bad += s.problems(); bad += dsprig.idle_problems(s)
def step(s, line, want, bad, exact=True):
    """one console command; the words it put on the wire must be `want` (exact) or contain them in order"""
    m = mark(s); t = s.cmd(line); got = wire(s, m)
    if exact: ok(got == want, "%r: sent %s, expected %s" % (line, hx(got), hx(want)), bad)
    else:
        it = iter(got); ok(all(w in it for w in want), "%r: sent %s, expected to contain %s" % (line, hx(got), hx(want)), bad)
    ok("ifdsp:" in t and "refused" not in t.lower() and "error" not in t.lower(), "%r: %s" % (line, t[-200:]), bad)
    return t


@test
def t_words():
    """`ifdsp words`: the operate block for a setting, printed without touching any hardware; = the stock trace for its setting"""
    s = new(); bad = []; fb = s.board.dspfpga
    t = s.cmd("ifdsp words 14100000 usb 2")
    got = [int(x, 16) for x in re.findall(r"\b([0-9a-f]{8})\b", t.split("block:", 1)[1])]
    tr = stock_trace()
    want = [w for w in tr[tr.index(0x00400306):tr.index(0x572b2b00) + 1] if w >> 24 not in (0x44,)]
    ours = [w for w in got if w >> 24 not in (0x01, 0x11, 0x25, 0x27, 0x40, 0x41, 0x44, 0x46, 0x58, 0x59, 0x61, 0x62, 0x71)]
    ok(ours == want, "USB 14.100 FIL2: %s, stock %s" % (hx(ours), hx(want)), bad)
    ok(len(got) == 27, "%d words printed" % len(got), bad)
    ok(0x27004a00 in got and 0x4007bdef in got and 0x01841e50 in got, "27 / 40 / 01 words: %s" % hx(got), bad)
    ok(not fb.words and s.board.pwrs_cycles == 0, "hardware touched by a dry run: %s" % hx(fb.words), bad)
    t = s.cmd("ifdsp status"); ok("off" in t, "status when off: %s" % t[-200:], bad)
    for line in ("ifdsp af 10", "ifdsp freq 7074000", "ifdsp smeter", "ifdsp raw 0x44320000", "ifdsp off"):
        t = s.cmd(line); ok("receiver is off" in t, "%r when off: %s" % (line, t[-200:]), bad)
    t = s.cmd("ifdsp"); ok("ifdsp on" in t and "ifdsp freq" in t, "usage: %s" % t[-300:], bad)
    t = s.cmd("ifdsp bogus"); ok("ifdsp on" in t, "usage for an unknown subcommand: %s" % t[-300:], bad)
    ok(not fb.words, "words sent while off: %s" % hx(fb.words), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, words=hx(got))


@test
def t_on_usb():
    """`ifdsp on`: FPGA + DSP boot, then the stock start-up word for word (trace of 705E 1.40), tuning word, S-meter, off"""
    s = new(); bad = []; b = s.board; fb = b.dspfpga
    t = s.cmd("ifdsp on 14100000 usb")
    ok("program 3.06" in t and "FPGA 3.00" in t and "data 3.00" in t, "identity line: %s" % t[-500:], bad)
    ok("AF gate open" in t, "no 'AF gate open': %s" % t[-300:], bad)
    got = wire(s); got = got[got.index(0x00000000):]
    tr = stock_trace()
    # differences that are intended: the RX total-gain byte (the trace had a blank adjust block -> 27 stayed 00), no power-on beep
    want = [w for w in tr if w not in (0x44320000,)]
    want = want[:-1] if want[-1] == 0x44000000 else want
    i = want.index(0x24078080) + 1; want[i:i] = [0x27004a00]
    ok(got == want, "start-up words differ from the stock trace:\n ours  %s\n stock %s" % (hx(got), hx(want)), bad)
    ok(b.sub.fp_words == [14100000], "FPGA tuning words %s" % b.sub.fp_words, bad)
    ok("tuning word 00d72620" in t, "tuning word line: %s" % t[-300:], bad)
    ok(b.pwrs_on and fb.sharc.state == "running", "receiver not left running: PWRS %s sharc %s" % (b.pwrs_on, fb.sharc.state), bad)
    s.run_for(3.0)                                      # idle with PWRS on: the watchdog guard must be fed by the main loop
    ok(not s.wdt_reset_at and b.pwrs_on, "idle with the receiver on: wdt %s pwrs %s" % (s.wdt_reset_at, b.pwrs_on), bad)
    t = step(s, "ifdsp smeter", [], bad)
    m = re.search(r"raw (\d+) scale (\d+) = (S[0-9+]+)", t)
    ok(m and abs(int(m.group(1)) - 253) <= 3 and abs(int(m.group(2)) - 120) <= 2 and m.group(3) == "S9", "S9 carrier in the passband: %s" % t[-200:], bad)
    b.rxm.stations = [(14101000, -53.0)]
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) scale (\d+) = (S[0-9+]+)", t)
    ok(m and abs(int(m.group(1)) - 355) <= 3 and m.group(3) == "S9+20", "S9+20: %s" % t[-200:], bad)
    b.rxm.stations = [(14097000, -53.0)]                # other side of the carrier: outside the USB passband
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) scale (\d+) = (S[0-9+]+)", t)
    ok(m and int(m.group(1)) < 60, "station outside the passband: %s" % t[-200:], bad)
    t = s.cmd("ifdsp status")
    ok("14100000 Hz USB FIL2" in t and "00400106" in t and "01841e50" in t and "130226c8" in t, "status: %s" % t[-600:], bad)
    t = step(s, "ifdsp off", [0x01841651, 0x50000000, 0x52000000], bad)
    ok(not b.pwrs_on, "PWRS on after ifdsp off", bad)
    t = s.cmd("ifdsp on"); ok("7074000 Hz USB" in t and "AF gate open" in t, "second start (defaults): %s" % t[-300:], bad)
    s.cmd("ifdsp off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, words=len(got))


# word 22 / 02 / 11 / 00 / filter word / 23 per mode at 7.1 MHz with the mode's default filter (FIL2 except where FIL1 is given)
MODES = [  # name, [words in builder order that differ from the setting before]   V = value seen from Icom's firmware, D = derived from its builder
    ("lsb",   [0x20c2986c, 0x22010113]),                                                  # 22 V, 20 D (USB word + bit 22)
    ("cw 1",  [0x020001a6, 0x11000258, 0x2042983c, 0x22020213, 0x2300ff03]),              # V
    ("cw 2",  [0x2103c20a]),                                                              # D: form B, centre = pitch, bit 9 (row base = mode)
    ("cw 3",  [0x2103c205]),                                                              # D
    ("cwr 1", [0x11001da8, 0x2002983c, 0x22030313]),                                      # V
    ("rtty 1", [0x00400906, 0x1100084d, 0x2042d088, 0x22040413, 0x4221c222]),             # V
    ("rtty 2", [0x210dd20a]),                                                             # V
    ("rttyr 1", [0x11001709, 0x2002d088, 0x22050513]),                                    # V
    ("am 1",  [0x00400106, 0x020001a5, 0x11000000, 0x200118b4, 0x220a0a13, 0x2300ff0b, 0x4201c222]),  # V
    ("am 2",  [0x20019078]), ("am 3", [0x2002083c]),                                      # V
    ("fm 1",  [0x020001a6, 0x21000027, 0x220c0c13, 0x2300ff00]),                          # 21 / 22 / 23 V
    ("fm 2",  [0x2100001d, 0x220b0b13]), ("fm 3", [0x21000017]),                          # V (mode code 0b for FIL2 / FIL3: FUN_20119bbc)
    ("usb 1", [0x020001a4, 0x20828078, 0x22000013, 0x2300ff07]),                          # V
    ("usb 3", [0x2082b060]), ("usb 2", [0x2082986c]),                                     # V
]

@test
def t_modes():
    """every mode and filter: the words of the stock builder, sent in its order, hold pulse around a mode change"""
    s = new(); bad = []; b = s.board
    s.cmd("ifdsp on 7100000 usb")
    cur = "usb"
    for name, words in MODES:
        mode = name.split()[0]
        want = list(words)
        if mode != cur: want = [0x01841651] + want + [0x01841650, 0x01841e50]     # stock: mute / hold around the change
        step(s, "ifdsp mode " + name, want, bad)
        cur = mode
    t = s.cmd("ifdsp mode xyz"); ok("usage" in t or "unknown" in t, "bad mode: %s" % t[-200:], bad)
    t = s.cmd("ifdsp status"); ok("USB FIL2" in t, "status %s" % t[-300:], bad)
    s.cmd("ifdsp off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, modes=len(MODES))


CONTROLS = [  # console line, words (values = what the stock firmware sent for the same setting, dsp_mock 4 / 8.3 / 10.1)
    ("ifdsp af 0", [0x50808000, 0x52808000]), ("ifdsp af 200", [0x502e2ec8, 0x522e2ec8]), ("ifdsp af 128", [0x50656580, 0x52656580]),
    ("ifdsp af 51", [0x50808033, 0x52808033]),
    ("ifdsp rf 128", [0x23008007]), ("ifdsp rf 255", [0x2300ff07]),
    ("ifdsp agc fast", [0x2300ff02]), ("ifdsp agc slow", [0x2300ff0c]), ("ifdsp agc off", [0x00400006, 0x2300ff00]),
    ("ifdsp agc 4", [0x00400106, 0x2300ff04]), ("ifdsp agc mid", [0x2300ff07]),
    ("ifdsp nb on", [0x00404106]), ("ifdsp nb on 255", [0x240780ff]), ("ifdsp nb on 0", [0x24078000]), ("ifdsp nb off 128", [0x00400106, 0x24078080]),
    ("ifdsp nr on 8", [0x00402106, 0x46000008]), ("ifdsp nr on 15", [0x4600000f]), ("ifdsp nr off", [0x00400106]),
    ("ifdsp anf on", [0x00401106]), ("ifdsp anf off", [0x00400106]),
    ("ifdsp notch on", [0x00400146, 0x2501012c]), ("ifdsp notch on 0", [0x258100d0]), ("ifdsp notch on 64", [0x2501002c]),
    ("ifdsp notch on 255", [0x25010328]), ("ifdsp notch on 128 wide", [0x2502012c]), ("ifdsp notch on 128 nar", [0x2500012c]),
    ("ifdsp notch off", [0x00400106]),
    ("ifdsp shape sharp", [0x2002986c]), ("ifdsp shape soft", [0x2082986c]),
    ("ifdsp bw -300 3300", [0x20826884]), ("ifdsp bw 150 2850", [0x20828c72]), ("ifdsp nar 1500 50", [0x21096401]),
    ("ifdsp nar 1500 500", [0x2109640a]), ("ifdsp fil 2", [0x2082986c]),
    ("ifdsp spk 2", [0x020002a4]), ("ifdsp spk 1", [0x020001a4]),
    ("ifdsp pre 1", [0x27003700]), ("ifdsp pre 0", [0x27004a00]),
    ("ifdsp mute", [0x01841651, 0x50000000, 0x52000000]), ("ifdsp unmute", [0x50808033, 0x52808033, 0x01841650, 0x01841e50]),
    ("ifdsp raw 0x43005000", [0x43005000]),
]

@test
def t_controls():
    """AF / RF gain, AGC, NB, NR, notches, shape, pass-band, speaker route, mute: exactly the stock words, only what changed"""
    s = new(); bad = []; b = s.board
    s.cmd("ifdsp on 14100000 usb")
    for line, words in CONTROLS: step(s, line, words, bad)
    m = mark(s)
    t = s.cmd("ifdsp beep 50 100"); got = wire(s, m)
    ok(got == [0x44320000, 0x44000000] and len(b.beeps) == 1 and 0.08 < b.beeps[0]["t_off"] - b.beeps[0]["t_on"] < 0.2 and b.beeps[0]["gate"],
       "beep: %s %s" % (hx(got), b.beeps), bad)
    for line in ("ifdsp af 256", "ifdsp rf x", "ifdsp agc 15", "ifdsp nr on 16", "ifdsp bw 3000 300", "ifdsp bw -9000 0", "ifdsp nar 1500 600",
                 "ifdsp fil 4", "ifdsp spk 0", "ifdsp freq 10", "ifdsp freq 500000000"):
        m = mark(s); t = s.cmd(line)
        ok(not wire(s, m) and "usage" in t, "%r: %s / sent %s" % (line, t[-150:], hx(wire(s, m))), bad)
    s.cmd("ifdsp off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, controls=len(CONTROLS))


@test
def t_freq():
    """retune: word 13 alone inside a band; band change = 02 / 27 / hold pulse; the FPGA word by the stock rule through the sub-CPU.
    From 25 MHz up the hold word (bit 0) stays until UNLK reads locked - open firmware 1.00 (FD 14) starts no local oscillator:
    the receiver stays HELD and says so; the module's poll releases it when the line shows lock and holds again on unlock"""
    s = new(stations=((7075000, -73.0), (433500000, -87.0))); bad = []; b = s.board
    s.cmd("ifdsp on 7074000 usb")
    ok(b.sub.fp_words == [7074000], "fp %s" % b.sub.fp_words, bad)
    step(s, "ifdsp freq 7074050", [], bad)              # the DSP's dial word has 100 Hz steps: nothing to send to it ...
    ok(b.sub.fp_words[-1] == 7074050, "... but the FPGA word has 1 Hz: %s" % b.sub.fp_words, bad)
    step(s, "ifdsp freq 7030000", [0x01841e51, 0x1301129c, 0x01841e50], bad)       # stock retune: word 01 bit 0 around word 13
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+)", t); ok(m and int(m.group(1)) < 60, "off the station: %s" % t[-150:], bad)
    t = step(s, "ifdsp freq 7074000", [0x01841e51, 0x13011454, 0x01841e50], bad)
    ok("HELD" not in t, "HF retune reports a hold: %s" % t[-200:], bad)
    t = s.cmd("ifdsp smeter"); ok(" = S9" in t and "HELD" not in t, "back on the station: %s" % t[-150:], bad)
    # 2 m: above 25 MHz -> word 02 bit 2 off, RX total gain of the VHF path, tuning word = IF alias; UNLK low (no LO with FD 14):
    # the hold word is NOT taken back, the console says so, the S-meter reads 0
    t = step(s, "ifdsp freq 145500000", [0x01841e51, 0x020001a0, 0x13163398, 0x27007200], bad)
    ok(b.sub.fp_words[-1] == 25662000 and "tuning word %08x" % 25662000 in t, "VHF tuning word %s: %s" % (b.sub.fp_words[-1:], t[-200:]), bad)
    ok("HELD" in t and "not locked" in t, "VHF without lock: no HELD line: %s" % t[-300:], bad)
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) ", t)
    ok(m and int(m.group(1)) == 0 and "HELD" in t, "held receiver: S-meter %s" % t[-200:], bad)
    t = s.cmd("ifdsp status"); ok("HELD" in t and "not locked" in t and "01841e51" in t, "status of a held receiver: %s" % t[-700:], bad)
    step(s, "ifdsp mode fm 1", [0x01841651, 0x020001a2, 0x21000027, 0x220c0c13, 0x2300ff00, 0x01841e51], bad)   # still no lock: gate decision + hold
    t = step(s, "ifdsp freq 433500000", [0x13422598, 0x27006800], bad)
    ok("HELD" in t, "UHF without lock: %s" % t[-300:], bad)
    # lock supervision (the module's poll in the main loop): lock -> the gate word without bit 0, once; unlock for 3 ms -> ..51, once
    m = mark(s); b.sub.locked = 1; s.run_for(0.3); t = pend(s)
    ok(wire(s, m) == [0x01841e50] and "locked" in t, "lock appears: sent %s; %s" % (hx(wire(s, m)), t[-200:]), bad)
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) scale (\d+) = (S[0-9+]+)", t)
    ok(m and abs(int(m.group(1)) - 202) <= 3 and m.group(3).startswith("S9") and "HELD" not in t, "UHF, -87 dBm, stock UHF rows (S9 = 195): %s" % t[-200:], bad)
    t = s.cmd("ifdsp status"); ok("HELD" not in t and "locked" in t and "01841e50" in t, "status after lock: %s" % t[-700:], bad)
    m = mark(s); b.sub.locked = 0; s.run_for(0.3); t = pend(s)
    ok(wire(s, m) == [0x01841e51] and "HELD" in t, "unlock: sent %s; %s" % (hx(wire(s, m)), t[-200:]), bad)
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) ", t); ok(m and int(m.group(1)) == 0 and "HELD" in t, "unlocked: S-meter %s" % t[-200:], bad)
    m = mark(s); b.sub.locked = 1; s.run_for(0.3)
    ok(wire(s, m) == [0x01841e50], "lock again: sent %s" % hx(wire(s, m)), bad)
    step(s, "ifdsp mode usb", [0x01841651, 0x020001a0, 0x20828078, 0x22000013, 0x2300ff07, 0x01841650, 0x01841e50], bad)      # locked: hold pulse as on HF (stock 145 MHz: ..51, words, ..50)
    b.sub.locked = 0
    t = step(s, "ifdsp freq 50100000", [0x01841e51, 0x1307a508, 0x27003800], bad); ok("HELD" in t, "50 MHz without lock: %s" % t[-300:], bad)
    t = step(s, "ifdsp freq 14100000", [0x020001a4, 0x130226c8, 0x27004a00, 0x01841e50], bad)      # below 25 MHz stock does not look at UNLK
    ok("HELD" not in t, "HF after a held band: %s" % t[-300:], bad)
    s.cmd("ifdsp off")
    tune = [f for f in b.sub.fd_frames if f[1] != 0x01]         # (FD 01 before each: which open firmware version; 1.00 here -> FD 14)
    ok(len(tune) == len(b.sub.fp_words) and all(f[1] == 0x14 for f in tune), "FD frames: %s" % [f.hex() for f in b.sub.fd_frames], bad)
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, fp=b.sub.fp_words)


def _load_ifplan():
    """sub/emu/ifplan.py, the reference of the sub firmware's first-LO plans (loaded by path: sub/emu has its own host.py /
    stm32l0.py that must not shadow emu/diag/subemu's)"""
    import importlib.util
    sp = importlib.util.spec_from_file_location("ifplan", os.path.join(ROOT, "sub", "emu", "ifplan.py"))
    m = importlib.util.module_from_spec(sp); sp.loader.exec_module(m)
    return m
ifplan = _load_ifplan()


class OpenSub2(OpenSub):
    """the open sub firmware 2.00 as far as this module uses it: FD 01 (version 2.00) and FD 15 TUNE (tuning word + LO).
    ver = 0x0212 (20261219v13): FD 15 takes a fifth byte, the IF plan (0 ICOM's, 1 centred IF, sub/emu/ifplan.py), which
    stays for the stock frames until the next FD 15 (self.plan)"""
    ver = 0x0200
    plan = 0
    def handle(self, f):
        if f[0] != 0xFD or f[1] not in (0x01, 0x15): return OpenSub.handle(self, f)
        self.fd_frames.append(f)
        if f[1] == 0x01: self.txq.append(b"\xFD\x01\x00O705D1" + bytes([self.ver >> 8, self.ver & 0xFF, self.mode, 0]) + b"\xFE"); return
        raw, a, i = f[2:-1], bytearray(), 0
        while i < len(raw):
            if raw[i] == 0xFF and i + 1 < len(raw): a.append(0xF0 | raw[i + 1] & 0x0F); i += 2
            else: a.append(raw[i]); i += 1
        if len(a) not in (4, 5) or (len(a) == 5 and (self.ver < 0x0212 or a[4] > 1)):
            self.txq.append(b"\xFD\x15\xE1\xFE"); return
        hz = int.from_bytes(a[:4], "big"); self.plan = a[4] if len(a) == 5 else 0
        w, lo = ifplan.word(hz, self.plan), ifplan.lo(hz, self.plan)
        self.fp_words.append(w); self.lo.append(lo)
        out = bytearray([0xFD, 0x15, 0x00])
        for x in w.to_bytes(4, "big") + lo.to_bytes(4, "big") + bytes([1 if lo else 0, 6]): out += bytes([0xFF, x & 0x0F]) if x >= 0xFB else bytes([x])
        self.locked = 1 if lo else 0                    # the LMX2571 locks on the LO the sub-CPU programmed; powered down below 25 MHz
        self.txq.append(bytes(out + b"\xFE"))


@test
def t_freq_open2():
    """open sub firmware 2.00: the module tunes with FD 15 (tuning word AND first LO), not FD 14; the LMX2571 locks, the hold
    word is taken back (stock 145 MHz: ..51, tuning, ..50) and the receiver model hears the stations on 2 m and 70 cm at the
    levels of the stock calibration (S9 = -97 dBm VHF, -87 dBm UHF without pre-amplifier), read with the stock default rows"""
    s = new(stations=((7075000, -73.0), (145000000, -97.0), (433000000, -87.0))); bad = []; b = s.board
    b.sub.__class__ = OpenSub2; b.sub.ident = b"O705D1200D01"; b.sub.lo = []
    t = s.cmd("ifdsp on 7074000 usb")
    ok(b.sub.fp_words == [7074000] and b.sub.lo == [0], "HF: fp %s lo %s: %s" % (b.sub.fp_words, b.sub.lo, t[-200:]), bad)
    t = step(s, "ifdsp freq 145000000", [0x01841e51, 0x020001a0, 0x13162010, 0x27007200, 0x01841e50], bad)
    ok(b.sub.fp_words[-1] == 25162000 and b.sub.lo[-1] == 184350000 and "tuning word %08x" % 25162000 in t, "VHF: fp %s lo %s: %s" % (b.sub.fp_words[-1:], b.sub.lo[-1:], t[-200:]), bad)
    ok("HELD" not in t, "VHF with lock reports a hold: %s" % t[-300:], bad)
    step(s, "ifdsp mode fm 1", [0x01841651, 0x020001a2, 0x21000027, 0x220c0c13, 0x2300ff00, 0x01841650, 0x01841e50], bad)   # stock at 145 MHz: 01845651 ... 01845650
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) scale (\d+) = (S[0-9+]+)", t)
    ok(m and abs(int(m.group(1)) - 222) <= 3 and m.group(3).startswith("S9") and "noise 2" in t and "AF gate open" in t, "VHF FM, -97 dBm (stock VHF rows: S9 = 213): %s" % t[-200:], bad)
    for w, want in ((0x01841e51, 0), (0x01841e50, 222)):                 # what the main session saw on the shared emulator
        s.cmd("ifdsp raw 0x%08x" % w); t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) ", t)
        ok(m and abs(int(m.group(1)) - want) <= 3, "word 01 = %08x by hand: S-meter %s" % (w, t[-200:]), bad)
    t = step(s, "ifdsp freq 433000000", [0x01841e51, 0x13421210, 0x27006800, 0x01841e50], bad)
    ok(b.sub.fp_words[-1] == 25162000 and b.sub.lo[-1] == 472350000, "UHF: fp %s lo %s" % (b.sub.fp_words[-1:], b.sub.lo[-1:]), bad)
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) scale (\d+) = (S[0-9+]+)", t)
    ok(m and abs(int(m.group(1)) - 202) <= 3 and m.group(3).startswith("S9"), "UHF FM, -87 dBm (stock UHF rows: S9 = 195): %s" % t[-200:], bad)
    t = s.cmd("ifdsp status"); ok("HELD" not in t and "01841e50" in t, "status: %s" % t[-700:], bad)
    t = s.cmd("ifdsp words 145000000 fm 1"); ok("01841e50" in t and "01841e51" not in t, "`ifdsp words` on V/UHF: word 01 with bit 0: %s" % t[-400:], bad)
    s.cmd("ifdsp off")
    t = s.cmd("ifdsp on 145000000 fm")                  # start on V/UHF: locked -> on, gate open
    ok("AF gate open" in t and "HELD" not in t and wire(s)[-3:] == [0x01841651, 0x01841650, 0x01841e50], "start on 145 MHz: %s / %s" % (hx(wire(s)[-4:]), t[-300:]), bad)
    s.cmd("ifdsp off")
    tune = [f[1] for f in b.sub.fd_frames if f[1] != 0x01]
    ok(tune and all(x == 0x15 for x in tune), "tuning commands %s (expected FD 15 only)" % ["%02x" % x for x in tune], bad)
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, fp=b.sub.fp_words)


@test
def t_freq_stocksub():
    """ICOM's firmware in the sub-CPU (since 2026-12-07): tuned through its operate mode - FB A1, FC 0D 07, the frequency frame
    with the TX bit 0; never a frame with the TX bit; `ifdsp off` puts it back into mode 2"""
    s = new(stock_sub=True); bad = []; b = s.board
    n0 = len(b.sub.frames)
    t = s.cmd("ifdsp on 14100000 usb")
    ok("operate mode" in t and "FPGA word 00d72620" in t and "AF gate open" in t, "start: %s" % t[-400:], bad)
    t = step(s, "ifdsp freq 14200000", [0x01841e51, 0x13022ab0, 0x01841e50], bad); ok("FPGA word 00d8acc0" in t, "freq: %s" % t[-200:], bad)
    hexes = [bytes(f).hex() for f in b.sub.frames[n0:]]
    ok("fba1a1fe" in hexes and "fc0d07fe" in hexes and "fc020400000000141000000 0fe".replace(" ", "") in hexes and "fc0204000000001420000000fe" in hexes,
       "operate-mode frames missing: %s" % hexes, bad)
    ok(hexes.count("fba1a1fe") == 1, "operate mode entered more than once: %s" % hexes, bad)
    keyed = [h for h in hexes if len(h) == 26 and h.startswith("fc02") and h[22:24] != "00"]
    ok(not keyed and not b.sub.fd_frames, "frame with the TX bit / FD frame: %s" % keyed, bad)
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+)", t); ok(m and int(m.group(1)) < 60, "deaf without the tuning word: %s" % t[-150:], bad)
    s.cmd("ifdsp off")
    ok(b.sub.mode == 2, "after `ifdsp off` ICOM's sub firmware is in mode %d, not 2" % b.sub.mode, bad)
    # V/UHF with ICOM's sub firmware in mode 2: nobody starts the synthesizer -> UNLK low -> not a fake "on"
    m = mark(s); t = s.cmd("ifdsp on 145000000 fm")
    ok("HELD" in t and "not locked" in t and "AF gate open" not in t and wire(s, m)[-1] & 1, "145 MHz with ICOM's sub firmware: %s / last word %s" % (t[-400:], hx(wire(s, m)[-1:])), bad)
    t = s.cmd("ifdsp smeter"); m = re.search(r"raw (\d+) ", t); ok(m and int(m.group(1)) == 0 and "HELD" in t, "held: S-meter %s" % t[-200:], bad)
    s.cmd("ifdsp off")
    ok(b.sub.mode == 2, "after the second `ifdsp off` ICOM's sub firmware is in mode %d, not 2" % b.sub.mode, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_stocksub_lost():
    """ICOM's sub firmware in operate mode 0 and the receiver taken away by a dsp-group test: the next ifdsp command says
    'lost' AND puts the sub-CPU back into mode 2 (it must not stay in mode 0)"""
    s = new(stock_sub=True); bad = []; b = s.board
    t = s.cmd("ifdsp on 14100000 usb"); ok("AF gate open" in t and b.sub.mode == 0, "start: mode %d / %s" % (b.sub.mode, t[-200:]), bad)
    r = s.run_test("ifdsp"); ok(r[0] == "PASS", "dsp test with the receiver on: %s" % (r,), bad)
    t = s.cmd("ifdsp af 100"); ok("lost" in t, "after a dsp test: %s" % t[-200:], bad)
    ok(b.sub.mode == 2, "after 'lost' ICOM's sub firmware is in mode %d, not 2" % b.sub.mode, bad)
    s.cmd("ifdsp off")
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_stocksub_allow():
    """the sub-CPU frame allow-list (subcpu.c frame_allowed(), reached through sub_tx()): the frequency frame of ICOM's operate mode
    passes only with ICOM's firmware, with the TX bit 0 and BCD digits (a 0xFE / 0xFF byte would end / escape the frame at the sub-CPU)"""
    s = new(stock_sub=True); bad = []; b = s.board
    DENIED = (-9) & 0xFFFFFFFF
    def tx(f, fw):
        s.m.uc.mem_write(s.syms["sub_fw_open"], (fw & 0xFFFFFFFF).to_bytes(4, "little")); a, n = 0x20600000, len(f)
        s.m.uc.mem_write(a, bytes(f)); return s.m.call("sub_tx", a, n) & 0xFFFFFFFF
    def frame(digits=(0x00, 0x14, 0x10, 0x00, 0x00), tx_bit=0):
        return bytes([0xFC, 0x02, 0x04, 0, 0, 0]) + bytes(digits) + bytes([tx_bit, 0xFE])
    n0 = len(b.sub.frames)
    ok(tx(frame(), 0) != DENIED, "valid frequency frame refused with ICOM's firmware", bad)
    ok(tx(frame(), 1) == DENIED and tx(frame(), -1) == DENIED, "frequency frame allowed with the open firmware / before the identity", bad)
    ok(tx(frame(tx_bit=1), 0) == DENIED, "frequency frame with the TX bit allowed", bad)
    for d in ((0x00, 0x14, 0x10, 0x00, 0xFE), (0xFE, 0x14, 0x10, 0x00, 0x00), (0x00, 0x14, 0xFF, 0x00, 0x00), (0x00, 0x1A, 0x10, 0x00, 0x00), (0x00, 0x14, 0x10, 0x0B, 0x00), (0x00, 0x14, 0x10, 0x00, 0xA0)):
        ok(tx(frame(d), 0) == DENIED, "non-BCD frequency frame %s allowed" % bytes(d).hex(), bad)
    ok(len(b.sub.frames) == n0 + 1, "frames that reached the sub-CPU: %s" % [bytes(f).hex() for f in b.sub.frames[n0:]], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_stocksub_retune():
    """a retune with ICOM's firmware (known from the first start) does not ask for the identity again - in operate mode 0 the
    request would not be answered - and still reports the FPGA word"""
    s = new(stock_sub=True); bad = []; b = s.board
    t = s.cmd("ifdsp on 14100000 usb"); ok("FPGA word 00d72620" in t, "start: %s" % t[-300:], bad)
    b.sub.no_ident = True; n0 = len(b.sub.frames)              # the identity request is not answered any more
    t = s.cmd("ifdsp freq 14200000"); ok("FPGA word 00d8acc0" in t, "retune without an identity answer: %s" % t[-300:], bad)
    hexes = [bytes(f).hex() for f in b.sub.frames[n0:]]
    ok("fc0d02fe" not in hexes, "identity request sent again: %s" % hexes, bad)
    s.cmd("ifdsp off")
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_squelch():
    """squelch is the CPU's: S-meter threshold and FM noise sample decide word 01 bit 11; mute wins"""
    s = new(stations=()); bad = []; b = s.board
    s.cmd("ifdsp on 14100000 usb")
    step(s, "ifdsp sql 100", [0x01841650], bad)                           # no station: closes at once
    t = s.cmd("ifdsp smeter"); ok("gate closed" in t, "closed: %s" % t[-150:], bad)
    b.rxm.stations = [(14101000, -73.0)]
    step(s, "ifdsp smeter", [0x01841e50], bad)                            # S9 >= threshold: opens
    b.rxm.stations = [(14101000, -100.0)]
    step(s, "ifdsp watch 1", [0x01841650], bad)                           # falls below: closes (one word, not one per poll)
    b.rxm.stations = [(14101000, -73.0)]
    t = step(s, "ifdsp watch 1", [0x01841e50], bad)
    ok(re.search(r"(\d+) polls", t) and int(re.search(r"(\d+) polls", t).group(1)) >= 10, "watch: %s" % t[-200:], bad)
    step(s, "ifdsp mute", [0x01841651, 0x50000000, 0x52000000], bad)
    step(s, "ifdsp smeter", [], bad)                                      # muted: a strong signal does not open the gate
    step(s, "ifdsp unmute", [0x50808033, 0x52808033, 0x01841650, 0x01841e50], bad)
    step(s, "ifdsp sql 0", [], bad)
    # FM noise squelch
    b.rxm.stations = []
    s.cmd("ifdsp mode fm 1")
    step(s, "ifdsp sql 0 60", [0x01841650], bad)                          # pure noise (81) >= 60: closed
    t = s.cmd("ifdsp smeter"); ok("noise 81" in t and "gate closed" in t, "noise: %s" % t[-150:], bad)
    b.rxm.stations = [(14100000, -100.0)]
    t = step(s, "ifdsp watch 1", [0x01841e50], bad); ok("noise 2" in t, "quieted: %s" % t[-150:], bad)
    b.rxm.stations = []
    step(s, "ifdsp watch 1", [0x01841650], bad)
    # a DSP that stops answering polls: said so, gate left as it is, receiver still usable
    b.rxm.force = None; b.dspfpga.sharc.mute = True
    t = s.cmd("ifdsp smeter"); ok("no status reply" in t, "mute DSP: %s" % t[-200:], bad)
    b.dspfpga.sharc.mute = False
    # class 9 = class 1 with the overload bit
    b.rxm.force = 0x90000000 | 600 << 16
    t = s.cmd("ifdsp smeter"); ok("raw 600" in t and "OVF" in t, "class 9: %s" % t[-200:], bad)
    b.rxm.force = None
    s.cmd("ifdsp off")
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


FORBIDDEN = [0x00800000, 0x00410106, 0x00408106, 0x00400116, 0x00400506, 0x00600106, 0x0040010e, 0x00500106, 0x00480106,     # TX, keying, TX modulation
             0x02000090, 0x02000030, 0x020001b4, 0x02000124,                                                           # FPGA boot select
             0x22000113, 0x220c0013, 0x22060613, 0x22000014, 0x4007bdee, 0x58000001, 0x59000010,                       # TX mode / levels
             0xe0000008, 0x10000000, 0x48000000, 0xa0000000, 0xb0123456, 0xe1000000, 0xe2000000, 0xe3000000, 0x80000000, 0xffffffff]

@test
def t_guard():
    """the receive guard: transmit, keying, TX audio, FPGA boot select, flash and unknown opcodes never reach the wire"""
    s = new(); bad = []; b = s.board
    for w in FORBIDDEN:
        r = s.m.call("mif_allowed", w); ok(r == 0, "mif_allowed(%08x) = %s" % (w, r), bad)
    tr = [w for w in stock_trace() if w >> 24 not in (0xE0,) or True]
    for w in tr:
        r = s.m.call("mif_allowed", w); ok(r == 1, "stock trace word %08x refused" % w, bad)
    for name, words in MODES:
        for w in words: ok(s.m.call("mif_allowed", w) == 1, "mode word %08x refused" % w, bad)
    s.cmd("ifdsp on 14100000 usb")
    for w in FORBIDDEN[:8] + FORBIDDEN[8:12] + [0x58000001, 0xe1000000]:
        m = mark(s); t = s.cmd("ifdsp raw 0x%08x" % w)
        ok(not wire(s, m) and "refused" in t, "raw %08x: sent %s; %s" % (w, hx(wire(s, m)), t[-150:]), bad)
    s.cmd("ifdsp off")
    ok(not b.ifdsp.errors and not b.ifdsp.tx_seen, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, refused=len(FORBIDDEN))


@test
def t_faults():
    """no image / dead FPGA / silent DSP: said so, rails off again; a dsp test in between = 'receiver lost', never a hang"""
    s = new(); bad = []; b = s.board; res = {}
    b.ic553.present = False
    res["noflash"] = t = s.cmd("ifdsp on"); ok("not started" in t and not b.pwrs_on, "no flash: %s" % t[-300:], bad)
    b.ic553.present = True; b.fpga.dead = True
    res["deadfpga"] = t = s.cmd("ifdsp on"); ok("not started" in t and "nSTATUS" in t and not b.pwrs_on, "dead FPGA: %s" % t[-300:], bad)
    b.fpga.dead = False; b.sharc.mute = True
    res["mute"] = t = s.cmd("ifdsp on"); ok("not started" in t and "identity" in t and not b.pwrs_on, "silent DSP: %s" % t[-300:], bad)
    b.sharc.mute = False
    t = s.cmd("ifdsp on 7074000 usb"); ok("AF gate open" in t, "good start: %s" % t[-300:], bad)
    t = s.cmd("ifdsp on"); ok("already on" in t, "second on: %s" % t[-200:], bad)
    r = s.run_test("ifdsp"); ok(r[0] == "PASS", "run ifdsp with the receiver on: %s" % (r,), bad)
    m = mark(s)
    res["lost"] = t = s.cmd("ifdsp af 100"); ok("lost" in t and not wire(s, m), "after a dsp test: %s / %s" % (t[-200:], hx(wire(s, m))), bad)
    ok(not b.pwrs_on, "PWRS still on after 'lost'", bad)
    t = s.cmd("ifdsp on 7074000 cw"); ok("CW" in t and "AF gate open" in t, "restart: %s" % t[-300:], bad)
    s.cmd("ifdsp off")
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-160:] for k, v in res.items()})


@test
def t_group():
    """`run m_ifdsp`: both tests PASS on a board with a station; with the console receiver on they take it over and leave it off"""
    s = new(); bad = []; b = s.board
    t = s.cmd("run m_ifdsp"); res = s.results(t)
    r = res.get("mifrx"); ok(r and r[0] == "PASS" and "3.06" in r[1] and "S9" in r[1], "mifrx: %s" % (r,), bad)
    r2 = res.get("mifctl"); ok(r2 and r2[0] == "PASS", "mifctl: %s" % (r2,), bad)
    ok(b.pwrs_cycles == 1, "rail cycles %d" % b.pwrs_cycles, bad)
    s.cmd("ifdsp on")
    r3 = s.run_test("mifrx"); ok(r3[0] == "PASS", "mifrx with the console receiver on: %s" % (r3,), bad)
    t = s.cmd("ifdsp status"); ok("off" in t and not b.pwrs_on, "receiver / rails after the test: %s" % t[-200:], bad)
    t = s.cmd("list"); ok("mifrx" in t and "m_ifdsp" in t, "list: %s" % t[-300:], bad)
    ok(not b.ifdsp.errors and not b.ifdsp.tx_seen, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: res.get(k) for k in ("mifrx", "mifctl")})


@test
def t_group_faulty():
    """group m_ifdsp with no answer to status polls -> FAIL naming it; no DSP image -> SKIP; ICOM sub firmware -> PASS (tuned through its operate mode)"""
    bad = []; res = {}
    s = new(); b = s.board
    b.rxm.force = None
    orig = MSharc.poll
    b.dspfpga.sharc.poll_word = None; b.dspfpga.sharc.__class__ = dsprig.QSharc     # a program that never answers 80000000
    res["nopoll"] = r = s.run_test("mifrx"); ok(r[0] == "FAIL" and "status" in r[1], "no poll answer: %s" % (r,), bad)
    b.ic553.present = False
    res["noflash"] = r = s.run_test("mifrx"); ok(r[0] == "SKIP", "no flash: %s" % (r,), bad)
    end(s, bad)
    s = new(stock_sub=True)
    res["stocksub"] = r = s.run_test("mifrx"); ok(r[0] == "PASS" and "FPGA word 00d72620" in r[1], "ICOM sub firmware: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_qemu_default():
    """what the shared QEMU machine shows before any RF scene is set: dsprig's plain QEMU board (status word 10000000)"""
    s = Session(flags=3, setup=dsprig.setup_qemu); bad = []; b = s.board
    t = s.cmd("ifdsp on 14100000 usb"); ok("program 3.06" in t and "AF gate open" in t and "operate mode" in t, "on: %s" % t[-400:], bad)
    t = s.cmd("ifdsp smeter"); ok("raw 0 " in t and "S0" in t, "smeter: %s" % t[-200:], bad)
    s.cmd("ifdsp off")
    r = s.run_test("mifctl"); ok(r[0] == "PASS", "mifctl: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, mifctl=r)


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
        print("%s m_ifdsp/%-14s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL m_ifdsp: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
