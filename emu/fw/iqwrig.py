"""Wide IQ rig of the product-firmware suite fw-iqw (docs/BANDWIDTH.md): the FPGA OWN20W's wide IQ stream and the IF-DSP's
pin-to-pin routes (dsp/src/wide.inc), on top of the receiver rig (rxrig) or any rig with dsprig's board + m_audio_rig's SSIF /
DMAC models. Word level: the signal processing of the FPGA is checked in fpga/sim/test_wide.py (RTL against the model, bit for
bit), the routes in dsp/tools/widecheck.py; this model is their word interface, and `frames=` replays words the RTL produced.

  WideRig(s, fpga=True, dsp=True, frames=None)
    - every word AB mm gg oo that reaches the running IF-DSP model is taken as the FPGA and the DSP take it:
        fpga   the FPGA image knows the word (OWN20W): from the next 48 kHz frame PRE = 32 zero frames, one marker frame
               (L = 705AA500 | mode << 4 | line, R = ~L), then data frames; a word with the same mode and bit 7 clear changes
               only gain / pattern (no restart). fpga=False: OWN18 - the lines keep the scope filler 80000080 / 80000000
        dsp    the program routes on ITS word 7E 57 0m 00 (.dwords): DFR_SCIF -> DCX_LAN (SSIF5) for m != 0, DFR_WFM -> DCX_FMT (SSIF3) for m >= 2.
               dsp=False: a program without src/wide.inc - both CPU lines stay silent (zero words)
      .words = [(t, word)] every AB word, .starts = restarts
    - data frames: oo bit 0 (test pattern): sample n has I = n, Q = ~n (16 bit in modes 1 / 2, 8 bit in mode 3), n counted
      from the marker; else `frames` (a list of (AL, AR, BL, BR) words as fpga/sim/test_wide.py saved them from the RTL run,
      replayed once, then zero frames) or zero samples
    - SSIF5 (line A) and SSIF3 (line B) receive data come from here while a wide mode runs on that line; without one SSIF3
      falls back to the model that was there (iqrig's 12 kS/s stream, when installed BEFORE this rig)
  stall(s, secs)      the firmware's re-enable of the DMA's next register set (CHCFG write of ch 8 and ch 12) is dropped for
                      `secs` of virtual time: both channels stop after the queued set = a forced overrun
  frames_load(path)   a fixture file (4 x uint32 LE per frame) -> list of tuples"""
import struct

PRE = 32
MARK = 0x705AA500
N_OF = {1: 2, 2: 4, 3: 8}
LINE_SSIF = (5, 3)                      # line A = DCX_LAN = SSIRxD5, line B = DCX_FMT = SSIRxD3
LINE_CH = (12, 8)
CHB = lambda ch: 0xE8200400 + 0x40 * (ch - 8)


def frames_load(path):
    d = open(path, "rb").read()
    v = struct.unpack("<%dI" % (len(d) // 4), d)
    return [tuple(v[i:i + 4]) for i in range(0, len(v) - 3, 4)]


class WideRig:
    def __init__(self, s, fpga=True, dsp=True, frames=None):
        self.s, self.b = s, s.board
        self.fpga, self.dsp, self.frames = fpga, dsp, frames or []
        self.mode = 0; self.gain = 0; self.pat = 0; self.f0 = 0; self.starts = 0; self.words = []; self.route = 0; self.dwords = []
        b = self.b; d = b.ifdsp
        fe0 = d.frame_end
        def frame_end(mosi, miso):
            fe0(mosi, miso)
            if d.booted and mosi >> 24 == 0xAB: self.word(mosi)
            if d.booted and mosi >> 16 == 0x7E57: self.route = (mosi >> 8) & 3; self.dwords.append((self.s.m.t(), mosi))
        d.frame_end = frame_end
        self._hooked = None
        self.prev = {}
        for line, n in enumerate(LINE_SSIF):
            self.prev[line] = b.ssif[n].rx_take
            b.ssif[n].rx_take = (lambda k, line=line: self.rx_take(line, k))
        sv0 = b.dmac.service
        def service(n):                                     # (as iqrig, radio 2026-12-15): no END at a register-set switch
            sv0(n)
            c = b.dmac.ch[n]
            if n in LINE_CH and c["stat"] & 1: c["stat"] &= ~0x20
        b.dmac.service = service
        b.wide = self

    def _sharc(self):
        sh = self.b.dspfpga.sharc
        if sh is not self._hooked:
            r0 = sh.reset
            def reset(r0=r0):
                self.mode = 0; self.route = 0                # (a reloaded FPGA / a restarted program: wide off)
                return r0()
            sh.reset = reset; self._hooked = sh
        return sh

    def word(self, w):
        self._sharc()
        self.words.append((self.s.m.t(), w))
        mm, gg, oo = (w >> 16) & 3, (w >> 8) & 15, w & 0xFF
        if mm != self.mode or oo & 0x80:
            self.f0 = self.b.audio.frames() + 1
            if mm: self.starts += 1
        self.mode, self.gain, self.pat = mm, gg, oo & 1

    # ---- the four words of frame f (f = 48 kHz frame number of the audio clock)
    def frame(self, f):
        m = self.mode
        if not self.fpga or not m: return (0x80000080, 0x80000000, 0, 0x80000000)        # the scope links' filler (WFM L: audio 0)
        k = f - self.f0
        if k < PRE: return (0, 0, 0, 0)
        if k == PRE:
            a = MARK | m << 4
            return (a, a ^ 0xFFFFFFFF, a | 1, (a | 1) ^ 0xFFFFFFFF)
        k -= PRE + 1
        n = N_OF[m]
        if self.pat:
            c = k * n
            if m == 3:
                w = [((~(c + j + 1) & 0xFF) << 24) | (((c + j + 1) & 0xFF) << 16) | ((~(c + j) & 0xFF) << 8) | ((c + j) & 0xFF) for j in range(0, 8, 2)]
            else:
                w = [((~(c + j) & 0xFFFF) << 16) | ((c + j) & 0xFFFF) for j in range(n)]
            w += [0] * (4 - len(w))
            if m == 1: w[2], w[3] = 0, 0x80000000
            return tuple(w)
        if k < len(self.frames): return self.frames[k]
        return (0, 0, 0, 0) if m != 1 else (0, 0, 0, 0x80000000)

    def rx_take(self, line, n):
        ss = self.b.ssif[LINE_SSIF[line]]
        on = self.dsp and self.route >= (1 if line == 0 else 2)       # the IF-DSP routes this line (7E 57 0m 00)
        if not on and self.prev[line] is not None and line == 1: return self.prev[line](n)     # SSIF3: the 12 kS/s stream's model
        out = []
        while n > 0:
            if not on: w = 0                                 # the pin belongs to SPORT6 (off): silence
            else: w = self.frame(ss.rx_frame)[2 * line + ss.rx_phase]
            out.append(w & 0xFFFFFFFF)
            if ss.rx_phase: ss.rx_phase = 0; ss.rx_frame += 1
            else: ss.rx_phase = 1
            n -= 1
        return out


def stall(s, secs):
    d = s.board.dmac; until = s.m.t() + secs
    w0 = d.write
    def write(a, size, v):
        if a in (CHB(8) + 0x2C, CHB(12) + 0x2C) and s.m.t() < until: return
        return w0(a, size, v)
    d.write = write
