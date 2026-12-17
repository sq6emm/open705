#!/usr/bin/env python3
"""Emulation tests of the modulated-transmit module (main/diag/m_txmod.c, console `tx mode | tone | two | wav | mic | cw |
key | ctcss | micgain | moni | mod`; document main/diag/M_TXMOD.md).

    DK_PREFIX=o705txmod scripts/dk.sh test python3 emu/diag/test_m_txmod.py [test ...]

Rig: test_m_tx.new() (rig.Session + rfrig + dsprig + TxBus / TxSub / Pa) for transmit from idle, test_m_rxtx.new()
(receiver model, QEMU-like DSP board) for transmit from receive. Added here:
  ModPa   test_m_tx.Pa with a carrier / drive rule per mode instead of "mode code is a carrier mode": CW follows word 00
          bits 21 + 16 (key), RTTY / AM / FM give the carrier, SSB gives power only from modulation: the peak of the
          samples in the transmit-modulation slot of DCR_PLAY over the last 20 ms x word 58 byte 1 / 0x80 (full drive at a
          peak of 8192; the level law is this model's, the gating is what ICOM's DSP program does: M_TXMOD.md 3), or
          `mic` (a number set by the test) x word 58 byte 0 / 0x80 when word 00 bit 2 (MIC mute) is clear.
INDEPENDENT expectations: the words are produced by ICOM's own routines, RUN in emu/uimodel/stockfw.Stock on the official
inputs/705E140.dat: FUN_20060b84 (modulation source -> mute bits, levels, stream gate) and FUN_2011b120 (the 27-word
builder), with the settings and the sequencer state written into the stock RAM. Nothing is taken from main/diag/m_txmod.c.
The CTCSS list is read from the stock image (0x20307D54) and mapped by the stock FUN_20119b98."""
import json, math, os, re, struct, sys, time
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig, testlib
from rig import Session, ROOT, PIN
from svcemu import SDCard
import test_m_tx as tt
import m_audio_rig as ar

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tt.ok
hx = lambda ws: " ".join("%08x" % w for w in ws)

# ------------------------------------------------------------------ the stock firmware as the reference
MODE = dict(lsb=0, usb=1, cw=2, cwr=3, rtty=4, rttyr=5, am=6, fm=7)             # stock mode index (VFO entry + 8)
T, ST, VFO = 0x204987C0, 0x203E1B30, 0x20498EC0
_ref = {}
def stock():
    if not _ref:
        S = tt.stock()
        sys.path.insert(0, os.path.join(ROOT, "emu", "uimodel"))
        import stockref
        s = stockref.boot()
        for f in (0x2011ADB0, 0x2011AB90, 0x2011977C): s.stub(f, 0)            # link bookkeeping + the sender: the table is read instead
        s.call(0x2011AF08, T)                                                   # stock: opcodes into the word table
        _ref["s"] = s
        _ref["ctcss"] = list(struct.unpack_from("<50H", S["img"], 0x20307D54 - 0x20005000))
    return _ref["s"]

def stock_words(mode, fil=2, hz=14100000, state=3, src="voice", key=0, agc=0, tone=None, moni=0, micgain=0x80):
    """the IF-DSP words ICOM's firmware holds for a setting: FUN_20060b84 then FUN_2011b120, both executed.
    state: 0 receive, 2 transmit without modulation, 3 transmit + modulation (the T/R sequencer's byte 0x20380BD2: bit 4 =
    transmit, bit 2 = modulation). src: 'mic' = DATA OFF MOD setting MIC, PTT; 'voice' = a voice TX memory is playing
    (the CPU's own audio on DCR_PLAY); irrelevant in CW / RTTY. -> ({opcode: word}, stream gate 0 / 1 / 2)"""
    s = stock(); w8 = lambda a, v: s.uc.mem_write(a, bytes([v & 255])); gate = []
    voice = 1 if src == "voice" else 0
    for a, v in ((0x2002E5E4, 0), (0x20010A78, 0), (0x2001267C, 0), (0x200C1764, voice), (0x201FEB4C, 0), (0x200F125C, 0), (0x2002F0AC, 0),
                 (0x200C1FA0, voice), (0x201FEB3C, voice)): s.stub(a, v)
    s.stub(0x200FFD10, lambda S: gate.append(S.arg(0)) or 0)                   # FUN_200ffd10: what the DCR_PLAY pump puts into word 1
    w8(0x203E84C0, 0); w8(0x203E212F, mode << 4)                                # mode of the transmit VFO
    w8(0x203EAA49 + 0x7F, 0)                                                    # DATA OFF MOD = MIC
    w8(0x203806F4, 0x80 if state else 0); s.w32(0x203809B4, 0); w8(0x20380707, 0)
    w8(0x20380268, micgain); w8(0x2038026A, 0x64); w8(ST + 0x36C, 1)           # mic gain, USB MOD level (stock defaults)
    s.call(0x20060B84)
    s.w32(VFO + 4, hz); w8(VFO + 8, mode); w8(VFO + 9, fil - 1)
    w8(0x20380BD2, {0: 0, 2: 0x10, 3: 0x14}[state]); w8(0x20380B9A, 0 if state else 1)
    w8(ST + 0x38D, agc); w8(ST + 0x358, 0); w8(ST + 0x359, 3); w8(ST + 0x35A, 1)       # AGC, TX bandwidth WIDE (stock default: low byte 13)
    w8(ST + 0x368, key); w8(0x20380B39, key)                                    # keyer carrier (bit 21), CW key (bit 16)
    w8(ST + 0x33E, 1 if tone is not None else 0); w8(ST + 0x33F, tone or 0)     # repeater tone on, tone number
    w8(0x20380B95, 0x04 if moni else 0); w8(ST + 0x326, moni)                   # monitor on, monitor level
    if tone is None: s.w32(T + 4 * 24, 0x61000000)                              # (the builder leaves word 61 alone without a tone: as after a start)
    w8(0x20380B92, 1)                                                           # "settings changed"
    s.call(0x2011B120)
    return {s.r32(T + 4 * i) >> 24: s.r32(T + 4 * i) for i in range(27)}, gate[-1]

def ctcss_index(dhz):
    """tone in 0.1 Hz -> the number ICOM's firmware sends in word 61 (stock list + stock FUN_20119b98)"""
    stock(); i = _ref["ctcss"].index(dhz)
    return stock().call(0x20119B98, i)

# ------------------------------------------------------------------ rig
class ModPa(tt.Pa):
    mic = 0.0                                                                   # microphone level at the codec, 1.0 = full drive at mic gain 128
    def drive(self):
        b = self.b; d = b.ifdsp; w00 = d.p.get(0x00, 0); w58 = d.p.get(0x58, 0); code = d.p.get(0x22, 0) >> 16 & 0xFF
        if not w00 & 0x800000 or not w00 & 0x10: return 0.0
        if code in (0x02, 0x03): return 1.0 if (w00 & 0x210000) == 0x210000 else 0.0
        if code in (0x04, 0x05, 0x0A, 0x0B, 0x0C): return 1.0
        if code not in (0x00, 0x01): return 0.0
        x = 0.0
        if b.ssif[0].cr & 2 and b.dmac.ch[4]["stat"] & 1:                       # the stream is running: the last 20 ms on the wire
            pk = max([abs(ar.s16(r)) for k, l, r in b.audio.tx_words[-960:]] or [0])
            x = pk / 8192.0 * ((w58 >> 8 & 0xFF) / 128.0)
        if not w00 & 0x04: x += self.mic * ((w58 & 0xFF) / 128.0)
        return min(1.0, x)
    def why(self):
        w = [x for x in tt.Pa.why(self) if not x.startswith("no carrier source")]
        if not w and self.drive() <= 0: w.append("no drive (not keyed / no modulation)")
        return w
    def mw(self):
        p = tt.Pa.mw(self)
        return p * self.drive() ** 2 if p else 0.0

def setup(s):
    tt.setup(s)
    b = s.board
    b.pa.__class__ = ModPa
    return s

def new(files=None, arm=True, **kw):
    if files is not None: kw["card"] = SDCard(testlib.mk_sd(files, size_mb=64))
    s = Session(flags=3, setup=setup, **kw); s.fine = False
    if arm:
        s.board.tx_allowed = True
        assert "TX ARMED" in s.cmd(tt.ARM)
        s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    return s

def dspw(s, n=0): return [(t, w) for t, w in s.board.ifdsp.words[n:]]
def latest(s, op):
    for t, w in reversed(s.board.ifdsp.words):
        if w >> 24 == op: return w
    return None
def frames(s): return len(s.board.audio.tx_slots)
def wire(s, k0=0):
    """(left words, right words) of DCR_PLAY from wire slot index k0 on"""
    fr = {}
    for k, w in s.board.audio.tx_slots[k0:]: fr.setdefault(k >> 1, [0, 0])[k & 1] = w
    v = [fr[k] for k in sorted(fr)]
    return [a for a, b_ in v], [b_ for a, b_ in v]
def stream_idle(s, bad, what):
    b = s.board
    ok(not b.dmac.ch[4]["stat"] & 1, "%s: DMAC channel 4 (DCR_PLAY) still enabled" % what, bad)
    ok(not b.ssif[0].cr & 3, "%s: SSIF0 TEN / REN still on (%08x)" % (what, b.ssif[0].cr), bad)
    ok(b.gpio.driven(2, 11) is None, "%s: P2_11 (DCR_PLAY) still driven" % what, bad)
    for x in ar.idle_problems(s): bad.append("%s: %s" % (what, x))
def goertzel(x, hz, rate=8000.0):
    c = sum(v * math.cos(2 * math.pi * hz * i / rate) for i, v in enumerate(x)); q = sum(v * math.sin(2 * math.pi * hz * i / rate) for i, v in enumerate(x))
    return 2.0 * math.hypot(c, q) / max(1, len(x))
def mod_samples(R):
    """the 8 kHz samples of the modulation slot: every 6th frame from the first non-zero one; and whether the five frames
    between are zero and the low 16 bits are zero (stock format: s16 << 16, zero-stuffed x6)"""
    nz = [i for i, w in enumerate(R) if w]
    if not nz: return [], True, True
    i0 = nz[0]
    return [ar.s16(R[i]) for i in range(i0, len(R), 6)], all(R[i] == 0 for i in range(i0, len(R)) if (i - i0) % 6), all((w & 0xFFFF) == 0 for w in R)
def tx00(s, n): return [w for t, w in dspw(s, n) if w >> 24 == 0x00 and w & 0x800000]
def agc_of(s):
    """the AGC state of the block the firmware built (receive side, tested against stock in test_m_ifdsp): -> stock setting byte"""
    w0 = [w for t, w in s.board.ifdsp.words if w >> 24 == 0x00 and not w & 0x800000][-1]; w23 = latest(s, 0x23)
    return (w23 & 0x0F) + 1 if w0 & 0x100 else 0

def check_words(s, n, mode, fil, hz, src, bad, tag, tone=None, moni=0, micgain=0x80, keyed=False):
    """the words on the wire since index n against the stock firmware's for this setting"""
    agc = agc_of(s)
    r2, g2 = stock_words(MODE[mode], fil, hz, 2, src, agc=agc, tone=tone, moni=moni, micgain=micgain)
    r3, g3 = stock_words(MODE[mode], fil, hz, 3, src, agc=agc, tone=tone, moni=moni, micgain=micgain)
    rk, gk = stock_words(MODE[mode], fil, hz, 3, src, key=1, agc=agc, tone=tone, moni=moni, micgain=micgain)
    got = tx00(s, n)
    want = [r2[0], r3[0]] + ([rk[0]] if keyed else [])
    ok(got[:2] == want[:2], "%s: key-up words 00 on the wire %s, stock %s" % (tag, hx(got[:3]), hx(want)), bad)
    ok(set(got) <= set(want) | {rk[0]} and (not keyed or rk[0] in got), "%s: word 00 values while transmitting %s, stock %s" % (tag, hx(sorted(set(got))), hx(want)), bad)
    for op in (0x22, 0x58, 0x59, 0x61):
        ok(s.board.ifdsp.p.get(op) == r3[op], "%s: word %02x while transmitting %08x, stock %08x" % (tag, op, s.board.ifdsp.p.get(op) or 0, r3[op]), bad)
    return r2, r3, rk, g3

def on(s, hz=14100000, pct=100, extra=()):
    t = s.cmd("tx freq %d" % hz) + s.cmd("tx power %d" % pct) + s.cmd("tx timeout 60")
    for e in extra: t += s.cmd(e)
    n = len(s.board.ifdsp.words); k = frames(s)
    t += s.cmd("tx on")
    return t, n, k

MORSE = {".-": "A", "-...": "B", "-.-.": "C", "-..": "D", ".": "E", "..-.": "F", "--.": "G", "....": "H", "..": "I", ".---": "J", "-.-": "K", ".-..": "L", "--": "M",
         "-.": "N", "---": "O", ".--.": "P", "--.-": "Q", ".-.": "R", "...": "S", "-": "T", "..-": "U", "...-": "V", ".--": "W", "-..-": "X", "-.--": "Y", "--..": "Z",
         "-----": "0", ".----": "1", "..---": "2", "...--": "3", "....-": "4", ".....": "5", "-....": "6", "--...": "7", "---..": "8", "----.": "9", "-..-.": "/", "..--..": "?"}
def decode(edges, unit):
    """[(t, down)] -> text, by the PARIS rules (dash / dot at 2 units, character gap at 2 units, word gap at 5)"""
    out = ""; sym = ""
    for (t0, d0), (t1, d1) in zip(edges, edges[1:]):
        u = (t1 - t0) / unit
        if d0: sym += "-" if u > 2 else "."
        elif u > 2:
            out += MORSE.get(sym, "#"); sym = ""
            if u > 5: out += " "
    return out + (MORSE.get(sym, "#") if sym else "")


# ------------------------------------------------------------------ tests
@test
def t_unarmed():
    """nothing of the module transmits unarmed or while transmit is off; settings are refused while transmitting"""
    s = new(arm=False); b = s.board; bad = []
    for line in ("tx mode usb", "tx tone 1000", "tx two 700 1900", "tx mic", "tx micgain 100", "tx ctcss 88.5", "tx moni 0", "tx mod"):
        t = s.cmd(line); ok("refused" not in t and "usage" not in t and "unknown" not in t, "%s: %s" % (line, t[-200:]), bad)
    n = len(b.ifdsp.words); k = frames(s)
    t = s.cmd("tx on")
    ok("refused: transmit is not armed" in t, "unarmed tx on: %s" % t[-200:], bad)
    for line in ('tx cw "CQ" 20', "tx key down", "tx key up"):
        t = s.cmd(line); ok("refused" in t, "%s while off: %s" % (line, t[-200:]), bad)
    ok(len(b.ifdsp.words) == n and frames(s) == k and b.pa.mw() == 0 and not b.pwrs_on, "unarmed: words / frames / power / rails moved", bad)
    for line in ("tx mode bogus", "tx tone 20", "tx tone 5000", "tx two 700 700", "tx ctcss 88.4", "tx micgain 256", 'tx cw "CQ" 2', "tx wav /NONE.WAV"):
        t = s.cmd(line); ok("refused" in t, "%s: %s" % (line, t[-200:]), bad)
    b.tx_allowed = True
    assert "TX ARMED" in s.cmd(tt.ARM)
    s.cmd("tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    on(s, extra=("tx mode usb", "tx tone 1000"))
    ok(s.u32("mtx_state") == 2, "not transmitting", bad)
    for line in ("tx mode lsb", "tx tone 700", "tx two 700 1900", "tx mic", "tx ctcss off", "tx micgain 10", "tx moni 5"):
        t = s.cmd(line); ok("refused" in t and s.u32("mtx_state") == 2, "%s while transmitting: %s" % (line, t[-200:]), bad)
    t = s.cmd('tx cw "CQ" 20'); ok("refused" in t, "tx cw in USB: %s" % t[-200:], bad)
    t = s.cmd("tx key down"); ok("refused" in t and not [w for w in tx00(s, 0) if w & 0x210000], "tx key in USB: %s" % t[-200:], bad)
    s.cmd("tx off"); tt.is_off(s, bad); stream_idle(s, bad, "after tx off")
    return tt.finish(s, bad)


@test
def t_legacy():
    """default mode (auto) without a receiver, and `tx mode carrier`: the adjust-mode RTTY carrier exactly as before -
    the stock adjust-mode words, no word of this module, no frame on DCR_PLAY"""
    s = new(); b = s.board; bad = []
    for extra in ((), ("tx mode carrier", "tx tone 1000")):
        t, n, k = on(s, extra=extra)
        w = [x for t_, x in dspw(s, n)]
        want = [x for x in tt.DSP_RX_SET(14100000) + tt.DSP_KEY if x >> 24 != 0x02]             # (word 02 is taken by the FPGA model, as in test_m_tx)
        ok(w[-9:] == want, "%s: words %s" % (extra, hx(w[-10:])), bad)
        s.run_for(0.4)
        ok(frames(s) == k and b.pa.mw() > 9000, "%s: frames on DCR_PLAY %d, power %.0f mW" % (extra, frames(s) - k, b.pa.mw()), bad)
        t = s.cmd("tx off"); ok([x for t_, x in dspw(s, n)][-2:] == tt.DSP_UNKEY, "%s: un-key words %s" % (extra, hx([x for t_, x in dspw(s, n)][-2:])), bad)
        tt.is_off(s, bad)
    return tt.finish(s, bad)


@test
def t_words():
    """every mode from idle: the words on the wire are the stock firmware's (word 00 in sequencer state 2, state 3, 22, 58, 59, 61),
    the CPU's audio stream runs exactly when stock's stream gate says so, MICBS as stock (255 with the microphone, else 0)"""
    s = new(); b = s.board; bad = []; res = {}
    for mode, src, fil, hz, extra in (("usb", "voice", 2, 14100000, ("tx tone 1000",)), ("lsb", "voice", 2, 7100000, ("tx two 700 1900",)),
                                      ("am", "voice", 2, 14100000, ("tx tone 400",)), ("fm", "voice", 1, 29600000, ("tx tone 1000",)),
                                      ("usb", "mic", 2, 14100000, ("tx mic", "tx micgain 200")), ("fm", "mic", 1, 145000000, ("tx mic", "tx micgain 128")),
                                      ("cw", "voice", 2, 14100000, ("tx tone 1000",)), ("cwr", "mic", 2, 14100000, ()), ("rtty", "mic", 2, 14100000, ())):
        tag = "%s %s %d" % (mode, src, hz)
        t, n, k = on(s, hz, extra=("tx mode %s" % mode,) + extra)
        ok("tx: ON" in t and s.u32("mtx_state") == 2, "%s: %s" % (tag, t[-300:]), bad)
        s.run_for(0.3)
        if mode not in ("usb", "lsb", "am", "fm"): src = "mic"                  # (stock has no voice TX memory in CW / RTTY: the CPU source is not used there)
        r2, r3, rk, gate = check_words(s, n, mode, fil, hz, src, bad, tag, micgain=200 if "tx micgain 200" in extra else 0x80)
        stream = frames(s) > k
        ok(stream == (gate == 1), "%s: CPU audio stream %s, stock stream gate %d" % (tag, "runs" if stream else "does not run", gate), bad)
        micbs = b.rfbus.dac["DMSTB"].get(4, 0)
        ok(micbs == (255 if src == "mic" and mode in ("usb", "fm") else 0), "%s: MICBS %d" % (tag, micbs), bad)
        res[tag] = hx([r2[0], r3[0], r3[0x22], r3[0x58]])
        t = s.cmd("tx off")
        w = [x for t_, x in dspw(s, n)]
        r0, g0 = stock_words(MODE[mode], fil, hz, 0, src, agc=agc_of(s))
        ok(not w[-1] & 0x800000 or w[-1] >> 24, "%s: last word %08x" % (tag, w[-1]), bad)
        last00 = [x for x in w if x >> 24 == 0][-2:]
        ok(last00 == [r2[0], r0[0]], "%s: un-key words 00 %s, stock %s" % (tag, hx(last00), hx([r2[0], r0[0]])), bad)
        ok(b.ifdsp.p.get(0x58) == r0[0x58] and b.ifdsp.p.get(0x61) == r0[0x61], "%s: words 58 / 61 after un-key %08x %08x" % (tag, b.ifdsp.p.get(0x58), b.ifdsp.p.get(0x61)), bad)
        tt.is_off(s, bad, "%s: after tx off" % tag); stream_idle(s, bad, tag)
    print("    stock words (state 2, state 3, 22, 58): %s" % json.dumps(res))
    return tt.finish(s, bad)


@test
def t_slot():
    """USB with the test tone and the two-tone: the samples are in the transmit-modulation slot only (word 1 of a frame; the
    playback slot is zero in every frame), in the stock format, only between key-up and un-key; the PA model gives power
    from them"""
    s = new(); b = s.board; bad = []
    k00 = frames(s)
    t, n, k = on(s, extra=("tx mode usb", "tx tone 1000 8192"))
    ok(frames(s) == k00 or k == k00, "frames before key-up", bad)
    t3 = [t_ for t_, w in dspw(s, n) if w >> 24 == 0 and w & 0x800010 == 0x800010][0]
    s.run_for(1.0)
    p = b.pa.mw()
    ok(p > 9000, "PA model: %.0f mW with the tone (%s)" % (p, b.pa.why()), bad)
    odd, even = [], 0
    for h in (0, 1):
        raw = s.m.mem(s.syms["mtxm_buf"] + h * 4 * 2 * 2400, 4 * 2 * 2400); ws = struct.unpack("<%dI" % (2 * 2400), raw)
        even += sum(1 for i in range(0, len(ws), 2) if ws[i]); odd.append(sum(1 for i in range(1, len(ws), 2) if ws[i]))
    ok(even == 0 and min(odd) >= 280, "the firmware's buffers: %d non-zero playback words, %s modulation words" % (even, odd), bad)
    t = s.cmd("tx off"); k1 = frames(s)
    L, R = wire(s, k)
    x, stuffed, low = mod_samples(R)
    ok(len(L) > 40000 and not any(L), "wire: %d frames, %d non-zero words in the playback slot" % (len(L), sum(1 for w in L if w)), bad)
    ok(stuffed and low and len(x) > 7000, "wire: modulation slot format (zero-stuffed %s, low 16 bits zero %s, %d samples)" % (stuffed, low, len(x)), bad)
    a = goertzel(x[:4000], 1000.0)
    ok(abs(a - 8192) < 200 and goertzel(x[:4000], 1500.0) < 50, "tone on the wire: %.0f at 1000 Hz (8192), %.0f at 1500 Hz" % (a, goertzel(x[:4000], 1500.0)), bad)
    s.run_for(0.5)
    ok(frames(s) == k1, "DCR_PLAY frames after tx off: %d" % (frames(s) - k1), bad)
    tt.is_off(s, bad); stream_idle(s, bad, "tone")
    # two-tone
    t, n, k = on(s, extra=("tx two 700 1900 16000",)); s.run_for(0.8)
    ok(b.pa.mw() > 9000, "two-tone: %.0f mW" % b.pa.mw(), bad)
    s.cmd("tx off")
    L, R = wire(s, k); x, stuffed, low = mod_samples(R)
    a1, a2, a3 = goertzel(x[:4000], 700.0), goertzel(x[:4000], 1900.0), goertzel(x[:4000], 1300.0)
    ok(not any(L) and stuffed and low and abs(a1 - 8000) < 200 and abs(a2 - 8000) < 200 and a3 < 60 and max(abs(v) for v in x) <= 16000,
       "two-tone on the wire: %.0f at 700 Hz, %.0f at 1900 Hz (8000 each), %.0f at 1300 Hz, peak %d" % (a1, a2, a3, max(abs(v) for v in x)), bad)
    # microphone: no stream at all, power from the model's microphone only
    t, n, k = on(s, extra=("tx mic",)); s.run_for(0.3)
    ok(frames(s) == k and b.pa.mw() == 0, "mic, silent: %d frames, %.0f mW" % (frames(s) - k, b.pa.mw()), bad)
    b.pa.mic = 1.0; ok(b.pa.mw() > 9000, "mic, speaking: %.0f mW" % b.pa.mw(), bad); b.pa.mic = 0.0
    s.cmd("tx off"); tt.is_off(s, bad)
    return tt.finish(s, bad)


@test
def t_wav():
    """a WAV file from the card as the modulation: loaded before the rails are on, sent sample for sample in the modulation
    slot, transmit ends by itself at the end of the file; a 16 kHz stereo file is reduced as module AUDIO does"""
    x = [int(12000 * math.sin(2 * math.pi * 800 * i / 8000.0 + 1.0)) for i in range(6000)]            # 0.75 s
    y = [int(9000 * math.sin(2 * math.pi * 500 * i / 16000.0)) for i in range(16000)]
    st = [v for a in y for v in (a, -a)]
    import test_m_audio as ta
    s = new({"CQ.WAV": ta.wav(x), "ST.WAV": ta.wav(st, rate=16000, ch=2)}); b = s.board; bad = []
    t = s.cmd("tx mode usb") + s.cmd("tx wav /CQ.WAV")
    ok("6000 samples" in t, "tx wav: %s" % t[-200:], bad)
    t, n, k = on(s)
    ok("tx: ON" in t, "tx on: %s" % t[-200:], bad)
    s.m.run(until=lambda: s.u32("mtx_state") == 0, chunk=2000, max_seconds=200)
    s.run_for(0.2)
    out = bytes(s.h.rxbuf).decode(errors="replace") + s.out
    ok("tx: OFF (modulation source ended: end of the WAV file" in out, "no automatic off at the end of the file: %s" % out[-300:], bad)
    L, R = wire(s, k); got, stuffed, low = mod_samples(R)
    ok(not any(L) and stuffed and low and got[:6000] == x and not any(got[6000:]), "wire: %d samples, equal to the file: %s, tail zero: %s" % (len(got), got[:6000] == x, not any(got[6000:])), bad)
    w = [w_ for t_, w_ in dspw(s, n) if w_ >> 24 == 0][-2:]
    ok(w == [0x00800106, 0x00400106], "un-key words %s" % hx(w), bad)
    tt.is_off(s, bad); stream_idle(s, bad, "wav")
    t = s.cmd("tx wav /ST.WAV"); ok("8000 samples" in t, "stereo 16 kHz: %s" % t[-200:], bad)
    t, n, k = on(s); s.run_for(0.5); s.cmd("tx off")
    L, R = wire(s, k); got, stuffed, low = mod_samples(R)
    a = goertzel(got[:3000], 500.0)
    ok(not any(L) and abs(a - 9000) < 600, "stereo 16 kHz file: %.0f at 500 Hz (9000)" % a, bad)
    # the file in RAM is checked before it is sent: another user of the buffer (audio play) is noticed
    s.m.uc.mem_write(0x20500000 + 200, b"\x55\x55\x55\x55")
    n = len(b.ifdsp.words); t = s.cmd("tx on")
    ok("refused" in t and len(b.ifdsp.words) == n and not b.pwrs_on, "overwritten WAV buffer: %s" % t[-200:], bad)
    return tt.finish(s, bad)


@test
def t_cw():
    """CW: `tx on` gives no carrier; `tx cw "CQ TEST" 20` keys with the stock key words at 20 wpm (dot 60 ms, PARIS), the PA
    model follows the key; `tx key down | up`; time-out with the key down releases the key first"""
    s = new(fine=True); s.fine = True; b = s.board; bad = []
    t, n, k = on(s, extra=("tx mode cw",)); s.run_for(0.2)
    ok(b.pa.mw() == 0 and "no drive" in " ".join(b.pa.why()), "CW, key up: %.0f mW (%s)" % (b.pa.mw(), b.pa.why()), bad)
    r2, r3, rk, gate = check_words(s, n, "cw", 2, 14100000, "mic", bad, "cw")
    n1 = len(b.ifdsp.words)
    t = s.cmd('tx cw "CQ TEST" 20')
    ok("refused" not in t, "tx cw: %s" % t[-200:], bad)
    seen = []
    def watch():
        d = 1 if b.pa.mw() > 9000 else 0
        if not seen or seen[-1] != d: seen.append(d)
        return s.u32("mtxm_keyer_on") == 0
    s.m.run(until=watch, chunk=500, max_seconds=400)
    s.run_for(0.2)
    kw = [(t_, w) for t_, w in dspw(s, n1) if w >> 24 == 0]
    ok(set(w for t_, w in kw) == {rk[0], r3[0]} and kw[0][1] == rk[0] and kw[-1][1] == r3[0], "key words %s, stock %s / %s" % (hx(sorted(set(w for t_, w in kw))), hx([rk[0]]), hx([r3[0]])), bad)
    edges = [(t_, 1 if w == rk[0] else 0) for t_, w in kw]
    text = decode(edges, 0.060)
    ok(text == "CQ TEST", "decoded from the key words at 60 ms per dot: %r" % text, bad)
    units = [(t1 - t0) / 0.060 for (t0, d0), (t1, d1) in zip(edges, edges[1:])]
    err = max(abs(u - round(u)) for u in units) * 60.0
    ok(err < 1.5 and all(round(u) in (1, 3, 7) for u in units), "element timing: worst error %.2f ms, lengths %s" % (err, sorted(set(round(u) for u in units))), bad)
    total = edges[-1][0] - edges[0][0]
    ok(abs(total - 0.060 * 55) < 0.003, "message length %.3f s (CQ TEST = 55 units from the first key-down to the last key-up = 3.300 s)" % total, bad)
    ok(sum(seen) == 14 and seen[-1] == 0, "PA model followed the key: %d key-downs seen (CQ TEST has 14 elements)" % sum(seen), bad)
    ok(frames(s) == k, "CW: frames on DCR_PLAY", bad)
    # manual key
    t = s.cmd("tx key down"); s.run_for(0.1)
    ok(latest(s, 0) == rk[0] and b.pa.mw() > 9000, "key down: %08x, %.0f mW" % (latest(s, 0), b.pa.mw()), bad)
    t = s.cmd("tx key up"); ok(latest(s, 0) == r3[0] and b.pa.mw() == 0, "key up: %08x" % latest(s, 0), bad)
    # 12 wpm
    n1 = len(b.ifdsp.words); s.cmd('tx cw "E E" 12'); s.m.run(until=lambda: s.u32("mtxm_keyer_on") == 0, chunk=500, max_seconds=100)
    e = [(t_, w) for t_, w in dspw(s, n1) if w >> 24 == 0]
    ok(len(e) == 4 and abs((e[1][0] - e[0][0]) - 0.100) < 0.002 and abs((e[2][0] - e[1][0]) - 0.700) < 0.003, "12 wpm: %s" % [round(b_[0] - a[0], 4) for a, b_ in zip(e, e[1:])], bad)
    # time-out with the key down
    s.cmd("tx off"); on(s, extra=("tx mode cw",)); s.cmd("tx timeout 2"); n1 = len(b.ifdsp.words); s.cmd("tx key down")
    s.m.run(until=lambda: s.u32("mtx_state") == 0, chunk=2000, max_seconds=200); s.run_for(0.2)
    w = [w_ for t_, w_ in dspw(s, n1) if w_ >> 24 == 0]
    ok(w[0] == rk[0] and w[1] == r3[0] and w[-2:] == [r2[0], 0x00400106] and not [x for x in w[1:] if x & 0x210000], "time-out with the key down: words %s" % hx(w), bad)
    ok("tx: OFF (time-out" in bytes(s.h.rxbuf).decode(errors="replace") + s.out, "no time-out", bad)
    tt.is_off(s, bad)
    t = s.cmd("tx key down"); ok("refused" in t, "key after the time-out: %s" % t[-100:], bad)
    return tt.finish(s, bad)


@test
def t_fm_tone():
    """FM with a CTCSS tone and with the monitor: word 00 bit 20 and word 61 as stock sends them; every tone of the stock list"""
    s = new(); b = s.board; bad = []
    t, n, k = on(s, 145000000, extra=("tx mode fm", "tx tone 1000", "tx ctcss 88.5")); s.run_for(0.3)
    r2, r3, rk, gate = check_words(s, n, "fm", 1, 145000000, "voice", bad, "fm 88.5", tone=_ref["ctcss"].index(885) if _ref else 8)
    ok(r3[0] & 0x100000 and r3[0x61] == 0x61080000, "stock itself: %08x %08x" % (r3[0], r3[0x61]), bad)
    ok(b.pa.mw() > 9000, "FM carrier: %.0f mW (%s)" % (b.pa.mw(), b.pa.why()), bad)
    s.cmd("tx off"); ok(b.ifdsp.p.get(0x61) == 0x61000000, "word 61 after un-key %08x" % b.ifdsp.p.get(0x61), bad)
    t, n, k = on(s, 145000000, extra=("tx ctcss 100.0", "tx moni 128")); s.run_for(0.2)
    check_words(s, n, "fm", 1, 145000000, "voice", bad, "fm 100.0 moni", tone=_ref["ctcss"].index(1000), moni=128)
    ok(b.ifdsp.p.get(0x59) == 0x59000080 and b.ifdsp.p.get(0x01, 0) & 0x800, "monitor: word 59 %08x, word 01 %08x (bit 11)" % (b.ifdsp.p.get(0x59), b.ifdsp.p.get(0x01)), bad)
    s.cmd("tx off"); ok(b.ifdsp.p.get(0x59) == 0x59000000, "word 59 after un-key %08x" % b.ifdsp.p.get(0x59), bad)
    s.cmd("tx moni 0"); s.cmd("tx ctcss off")
    t, n, k = on(s, 145000000); s.run_for(0.2)
    check_words(s, n, "fm", 1, 145000000, "voice", bad, "fm no tone")
    s.cmd("tx off"); tt.is_off(s, bad)
    stock(); lst = _ref["ctcss"]; wrong = []
    for i, dhz in enumerate(lst):                                                # the tone table of the firmware against the stock one
        t = s.cmd("tx ctcss %d.%d" % (dhz // 10, dhz % 10))
        m = re.search(r"word 61 = ([0-9a-f]{8})", t)
        if not m or int(m.group(1), 16) != 0x61000000 | ctcss_index(dhz) << 16: wrong.append((dhz, t[-80:]))
    ok(len(lst) == 50 and not wrong, "tone list: %d tones, wrong: %s" % (len(lst), wrong[:3]), bad)
    return tt.finish(s, bad)


@test
def t_autooff():
    """every automatic-off path ends the modulation: time-out, another console line (an `audio` line is itself refused),
    page change, protection, console gone, CPU fault - the stream stops with the un-key, nothing follows on DCR_PLAY"""
    s = new(); b = s.board; bad = []
    def start(tag):
        t, n, k = on(s, extra=("tx mode usb", "tx tone 1000")); s.run_for(0.4)
        ok(s.u32("mtx_state") == 2 and frames(s) > k and b.pa.mw() > 9000, "%s: not modulating (%s)" % (tag, t[-200:]), bad)
        return n
    def ended(tag, n, text, fault=False):
        s.run_for(0.2); k1 = frames(s); s.run_for(0.4)
        out = bytes(s.h.rxbuf).decode(errors="replace") + s.out
        ok(text in out, "%s: %r not printed" % (tag, text), bad)
        ok(frames(s) == k1, "%s: %d frames on DCR_PLAY after the end" % (tag, frames(s) - k1), bad)
        w = [w_ for t_, w_ in dspw(s, n) if w_ >> 24 == 0]
        if not fault: ok(not w[-1] & 0x800010, "%s: last word 00 %08x" % (tag, w[-1]), bad)
        tt.is_off(s, bad, tag); stream_idle(s, bad, tag)
        ok(s.u32("mtxm_stream_on") == 0 and s.u32("mtxm_keyed_st") == 0, "%s: module state stream %d keyed %d" % (tag, s.u32("mtxm_stream_on"), s.u32("mtxm_keyed_st")), bad)
    n = start("time-out"); s.cmd("tx timeout 2")
    s.m.run(until=lambda: s.u32("mtx_state") == 0, chunk=20000, max_seconds=200); ended("time-out", n, "tx: OFF (time-out")
    n = start("console line"); t = s.cmd("audio tone 1000 300")
    ok("tx: OFF (console command" in t and ("refused" in t.lower() or "transmit module was on" in t), "audio line: %s" % t[-300:], bad)
    ended("console line", n, "tx: OFF (console command")
    n = start("page"); s.m.uc.mem_write(s.syms["key_ev_short"], struct.pack("<I", 1)); s.run_for(0.3); ended("page change", n, "tx: OFF (page change")
    n = start("protection"); b.pa.gamma = 0.6; s.run_for(0.3); b.pa.gamma = 0.0; ended("protection", n, "reflected power")
    n = start("tx off"); s.cmd("tx off"); ended("tx off", n, "tx: OFF (tx off")
    n = start("console gone"); s.h.u.bus_vbus(False); s.run_for(0.5)
    ok(s.u32("mtx_state") == 0 and s.u32("mtx_why") == 6, "console gone: state %d why %d" % (s.u32("mtx_state"), s.u32("mtx_why")), bad)
    k1 = frames(s); s.run_for(0.3); ok(frames(s) == k1, "console gone: frames after the end", bad)
    tt.is_off(s, bad, "console gone"); stream_idle(s, bad, "console gone")
    b.tx_allowed = False
    bad += s.problems()
    return bad


@test
def t_handover():
    """transmit from receive in the receiver's mode (default `tx mode auto`): USB 14.1 MHz with the tone and FM 145 MHz with the
    microphone - no boot, the stock words of that mode, modulation in one wire slot only, and receive is back exactly as it
    was; `tx mode carrier` still gives the adjust-mode carrier from receive"""
    import test_m_rxtx as rt
    bad = []
    for hz, mode, fil, src, extra in ((14100000, "usb", 2, "voice", ("tx tone 1000",)), (145000000, "fm", 2, "mic", ("tx mic",))):       # (the receiver's default filter: FIL2)
        s = rt.new(); b = s.board; b.pa.__class__ = ModPa; tag = "%s %d" % (mode, hz)
        s.cmd("ifdsp on %d %s" % (hz, mode)); s.cmd("band %s" % (hz / 1e6))
        rt.arm(s)
        s.cmd("tx mode auto")
        for e in extra: s.cmd(e)
        before = rt.snap(s)
        n = len(b.ifdsp.words); nb = rt.boots(s); k = frames(s)
        t = s.cmd("tx power 100") + s.cmd("tx timeout 60") + s.cmd("tx on")
        ok("tx: ON" in t and s.u32("mtx_state") == 2, "%s: %s" % (tag, t[-300:]), bad)
        s.run_for(0.5)
        ok(rt.boots(s) == nb, "%s: the DSP was booted" % tag, bad)
        check_words(s, n, mode, fil, hz, src, bad, tag)
        sent = [w for t_, w in dspw(s, n)]
        ok(not [w for w in sent if w >> 24 in (0x22, 0x20, 0x21, 0x42, 0x13, 0x02)], "%s: receiver block words were re-sent although the mode is the receiver's: %s" % (tag, hx(sent)), bad)
        ok(not b.ifdsp.p.get(0x01, 0) & 0x800, "%s: AF gate open while transmitting (%08x)" % (tag, b.ifdsp.p.get(0x01, 0)), bad)
        if src == "voice":
            L, R = wire(s, k); nl, nr = sum(1 for w in L if w), sum(1 for w in R if w)
            ok(frames(s) > k and (nl == 0) != (nr == 0), "%s: modulation on the wire: %d / %d non-zero words left / right" % (tag, nl, nr), bad)
            ok(b.pa.mw() > 9000 or nl, "%s: %.0f mW (%s)" % (tag, b.pa.mw(), b.pa.why()), bad)
        else:
            b.pa.mic = 1.0; ok(frames(s) == k and b.pa.mw() > 9000, "%s: mic: %d frames, %.0f mW (%s)" % (tag, frames(s) - k, b.pa.mw(), b.pa.why()), bad)
        t = s.cmd("tx off"); k1 = frames(s)
        ok("back in receive" in t and "restored" in t, "%s: %s" % (tag, t[-300:]), bad)
        after = rt.snap(s)
        rt.same(before, after, tag, bad)
        ok(frames(s) == k1, "%s: frames after tx off" % tag, bad)
        if mode == "usb":                                                       # the legacy carrier from receive still works
            s.cmd("tx mode carrier"); n = len(b.ifdsp.words); s.cmd("tx on")
            w = [x for t_, x in dspw(s, n)]
            ok(w[-2:] == tt.DSP_KEY and 0x22040413 in w, "%s: tx mode carrier from receive: %s" % (tag, hx(w[-4:])), bad)
            s.cmd("tx off"); rt.same(before, rt.snap(s), tag + " carrier", bad)
        if mode == "fm":                                                        # a receiver mode that cannot transmit here
            s.cmd("ifdsp mode wfm"); n = len(b.ifdsp.words); t = s.cmd("tx on")
            ok("refused" in t and s.u32("mtx_state") == 0 and not [w for t_, w in dspw(s, n) if w >> 24 == 0 and w & 0x800000], "%s: WFM receiver: %s" % (tag, t[-200:]), bad)
        s.cmd("ifdsp off"); s.cmd("rfoff"); s.run_for(0.2)
        rt.disarm_rig(s)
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
    print("==== m_txmod: %d tests, %d passed, %d failed (%.0f s) ====" % (len(res), len(res) - n_bad, n_bad, time.time() - t00))
    print("TOTAL m_txmod: %d/%d passed" % (len(res) - n_bad, len(res)))
    json.dump({k: v for k, v in res.items()}, open(os.path.join(OUT, "test_m_txmod.json"), "w"), indent=1, default=str)
    return 1 if n_bad else 0


if __name__ == "__main__":
    sys.exit(main())
