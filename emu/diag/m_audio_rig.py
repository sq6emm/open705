"""Audio link models for the diag rig (module AUDIO, main/diag/m_audio*.c): SSIF0 / 3 / 5, DMAC channels with
DMARS, and the two SCUX registers of emu/audiomodel/hw.py - unchanged, the same models the audio probes and
the stock driver are run against - attached to every rig.Session (rig.py loads this file like dsprig.py).

The wire side is dsprig's AudioSide (s.board.audio): frames run while the IF-DSP model runs, the rails are on
and s.board.audio_clocks is true. That is evaluated on every access to an SSIF or DMAC register, so a
DMA stream stops moving the moment the DSP side loses power or clocks.

Handles on s.board:  ssif {0,3,5}, dmac (.errors), scux, audio (rx_source, tx_words, tx_slots: dsprig)
  audio_log   every register write of the three models, in order
Helpers: tone(hz, level, hz_r, level_r) -> rx_source; play_samples(s) -> the wire content of DCR_PLAY."""
import math, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE)
for p in (EMU, HERE):
    if p not in sys.path: sys.path.insert(0, p)
from audiomodel import hw

FS = 48000


class _Side:
    """the AudioSide dsprig creates later (its setup may run after this one): looked up at every use"""
    def __init__(self, b): self._b = b
    def __getattr__(self, k): return getattr(self._b.audio, k)


class _Mem:
    def __init__(self, m): self.m = m
    def read(self, a, n): return bytes(self.m.mem(a, n))
    def write(self, a, data): self.m.uc.mem_write(a, bytes(data))


def setup(s):
    m, b = s.m, s.board
    side = _Side(b)
    b.audio_log = []
    b.ssif = {i: hw.Ssif(i, side, b.audio_log) for i in (0, 3, 5)}
    b.dmac = hw.Dmac(b.ssif, _Mem(m), b.audio_log)
    b.scux = hw.Scux(b.audio_log)

    def sync():
        fb = getattr(b, "dspfpga", None); a = getattr(b, "audio", None)
        if fb is None or a is None: return
        fb.sync()
        run = bool(fb.rails and fb.sharc.state == "running" and b.audio_clocks)
        if run and not a.running: a.start()
        if not run and a.running: a.stop()

    class Wrap:
        def __init__(self, mod): self.mod = mod
        def read(self, a, size): sync(); return self.mod.read(a, size)
        def write(self, a, size, v): sync(); return self.mod.write(a, size, v)

    for x in b.ssif.values(): b.add(x.base, x.base + 0x40, Wrap(x))
    d = Wrap(b.dmac)
    b.add(0xE8200000, 0xE8200800, d)
    b.add(0xFCFE1000, 0xFCFE1020, d)
    b.add(0xE8208000, 0xE820A000, Wrap(b.scux))


def tone(hz=1000.0, level=0.25, hz_r=0.0, level_r=0.0):
    """rx_source: DCX_REC (SSIF0) L = a tone of `level` of full scale, R = a second tone; other streams silent"""
    def src(ch, n0, n):
        out = []
        for i in range(n0, n0 + n):
            if ch != 0: out.append((0, 0)); continue
            l = int(level * 0x7FFFFF * math.sin(2 * math.pi * hz * i / FS)) if level else 0
            r = int(level_r * 0x7FFFFF * math.sin(2 * math.pi * hz_r * i / FS)) if level_r else 0
            out.append(((l << 8) & 0xFFFFFFFF, (r << 8) & 0xFFFFFFFF))
        return out
    return src


def s16(w):
    v = (w >> 16) & 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def wire(s):
    """DCR_PLAY as seen on the wire: (left words, right words) of every frame sent"""
    tw = s.board.audio.tx_words
    return [l for k, l, r in tw], [r for k, l, r in tw]


def play_samples(s):
    """the 8 kHz samples found in the playback slot: non-zero run trimmed, taken every 6th frame from the first
    non-zero one; also returns the slot they were found in (0 = left, 1 = right) and whether every frame between
    the samples and the whole other slot are zero"""
    L, R = wire(s)
    out = {}
    for name, x, other in (("L", L, R), ("R", R, L)):
        nz = [i for i, w in enumerate(x) if w]
        if not nz: continue
        i0 = nz[0]
        samp = [s16(x[i]) for i in range(i0, nz[-1] + 1, 6)]
        stuffed = all(x[i] == 0 for i in range(i0, nz[-1] + 1) if (i - i0) % 6)
        low = all((w & 0xFFFF) == 0 for w in x)
        out[name] = dict(samples=samp, first=i0, stuffed=stuffed, low16_zero=low, other_zero=all(w == 0 for w in other))
    return out


def idle_problems(s):
    """after a session: SSIF modules stopped, DMA channels disabled and detached, audio pins back in port mode"""
    b = s.board; bad = []
    if (b.cpg.r.get(0xFCFE0440, 0xFF) & 0x20) != 0x20: bad.append("SSIF0 module clock left on: STBCR11 %02x" % b.cpg.r.get(0xFCFE0440, 0xFF))
    for n in (3, 4):
        if b.dmac.ch[n]["stat"] & 1: bad.append("DMAC channel %d left enabled" % n)
    if b.dmac.dmars[1] >> 16 or b.dmac.dmars[2] & 0xFFFF: bad.append("DMARS still names SSIF0: %s" % [hex(x) for x in b.dmac.dmars[:3]])
    if b.ssif[0].cr & 3: bad.append("SSIF0 TEN / REN left on: %08x" % b.ssif[0].cr)
    if b.gpio.get("PMC", 2) & 0x0F00: bad.append("P2_8..P2_11 left in the SSIF function: PMC2 %04x" % b.gpio.get("PMC", 2))
    if b.gpio.driven(2, 11) is not None: bad.append("P2_11 (DCR_PLAY) still driven")
    if b.dmac.errors: bad.append("DMAC model: %s" % b.dmac.errors[:3])
    return bad
