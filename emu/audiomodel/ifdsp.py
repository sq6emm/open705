"""RSPI3 + behavioural IF-DSP model: the command link between the main CPU and the IC-705's IF-DSP
(ADSP-21478) as the CPU side of the stock firmware 705E 1.40 drives it.

Link (stock FUN_20119304 init, FUN_20118e68 timer ISR, FUN_2011913c SPRI ISR, FUN_20118fa4 reply
classifier; service manual p81/p85):
  RSPI3 master, P3_0 RSPCK3 = DSPCK, P3_1 SSL30 = DSPCS, P3_2 MOSI3 = DSPR, P3_3 MISO3 = DSPX,
  mode 0, MSB first, 8-bit frames, four bytes = one 32-bit word, opcode in the top byte.
  HSK0 = P7_6 (input): high = the DSP holds a reply word.
  write:  only while HSK0 is low: 4 bytes (answer ignored)
  read:   0x80000000 ("poll"), wait for HSK0 high (stock: up to 0x14E0 MTU2 counts, about 167 us),
          then 0xFFFFFFFF clocks the reply out; reply class = top nibble (9 is treated as 1);
          classes 1, 2 and 8 end a poll, 0xF = identity answer.
What the DSP does with a word is taken from the CPU-side builders (see docs/RX_CONTROL.md); the DSP
program itself is a black box, so everything behavioural here (latency, idle answer, audio) is a
MODEL, not a measurement.
"""
import math

OPS_SEEN_IN_STOCK = (0x00, 0x01, 0x02, 0x11, 0x12, 0x13, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x30, 0x31,
                     0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x50, 0x51, 0x52, 0x57, 0x58, 0x59, 0x61, 0x62, 0x71, 0x80, 0xE0)


class IfDsp:
    def __init__(self, clock, side=None):
        self.clock, self.side = clock, side
        self.booted = False             # False: MISO floats low, HSK0 never rises (DSP not running)
        self.p = {}                     # latest word per opcode
        self.words = []                 # (t, word) every command word received, in order
        self.frames = []                # (t, mosi, miso) every 32-bit frame
        self.errors = []                # protocol errors (command while HSK0 high, unknown opcode, ...)
        self.reply = None               # word held for the CPU
        self.reply_at = 0.0             # time HSK0 rises
        self.pending_ident = []
        self.poll_delay = 20e-6
        self.idle_word = 0x10000000     # what MISO carries when no reply is held (as in the QEMU model)
        self.status_word = 0x10000000   # class-1 word a poll gets when nothing else is pending
        self.version = {0: "30601120", 1: "30001010", 2: "30001000", 3: "30001000"}   # tags of the dsp image regions
        self.tx_seen = False            # set if any word ever asked for transmit (see TX bits below)
        self.forbid = []                # [(op, mask, name)]: bits a receive-only program must never set

    # ---- pins
    def hsk0(self):
        return 1 if (self.booted and self.reply is not None and self.clock.t() >= self.reply_at) else 0

    # ---- one 32-bit frame; returns the word on MISO
    def frame_begin(self):
        if not self.booted: return 0x00000000
        return self.reply if self.hsk0() else self.idle_word

    def frame_end(self, mosi, miso):
        t = self.clock.t()
        self.frames.append((t, mosi, miso))
        if not self.booted: return
        held = self.reply is not None and t >= self.reply_at
        if mosi == 0xFFFFFFFF:
            if not held: self.errors.append("read (FFFFFFFF) while HSK0 low at t=%.6f" % t)
            self.reply = None
            return
        if held:
            self.errors.append("word %08x sent while HSK0 high at t=%.6f" % (mosi, t))
        if mosi == 0x80000000:
            self.reply = self.pending_ident.pop(0) if self.pending_ident else self.status_word
            self.reply_at = t + self.poll_delay
            return
        self.words.append((t, mosi))
        op = mosi >> 24
        # (20261217v10) 7E 03 xx xx = our receive options (dsp/CONTRACT.md 7: FM de-emphasis ...), sent by firmware-main at every receiver
        # start: a documented extension word of our program, not an unknown stock opcode
        if op not in OPS_SEEN_IN_STOCK and (mosi >> 16) != 0x7E03: self.errors.append("opcode %02x never sent by the stock firmware (%08x)" % (op, mosi))
        for fop, mask, name in self.forbid:
            if op == fop and (mosi & mask):
                self.tx_seen = True; self.errors.append("FORBIDDEN bit set: %s in %08x" % (name, mosi))
        self.p[op] = mosi
        if op == 0xE0:                                                # identity: class F answer (FUN_2011955c layout)
            tag = self.version[(mosi >> 1) & 3][4 * (mosi & 1):4 * (mosi & 1) + 4]
            self.pending_ident.append(0xF0000000 | (int(tag[3], 16) << 24) | (ord(tag[0]) << 16) | (ord(tag[1]) << 8) | ord(tag[2]))

    # ---- decoded state (CPU-side meaning of the words; see docs/RX_CONTROL.md for confidence)
    def freq_hz(self):
        w = self.p.get(0x13)
        return None if w is None else (w & 0xFFFFFF) * 100

    def mode(self):
        w = self.p.get(0x22)
        return None if w is None else (w >> 8) & 0xFF


class Rspi:
    """RSPI channel with the FIFO, as far as the stock IF-DSP link uses it (byte access to SPDR)."""
    def __init__(self, base, dsp, clock, log=None):
        self.base, self.dsp, self.clock, self.log = base, dsp, clock, log
        self.reg = {}
        self.rx = []; self.out = []; self.miso = 0
        self.spri_events = 0            # number of times the receive trigger level was reached

    def _trig(self):
        return (1, 2, 4, 8, 16, 24, 32, 5)[self.reg.get(0x20, 0) & 7]

    def read(self, a, size):
        off = a - self.base
        if off == 4:
            return self.rx.pop(0) if self.rx else 0
        if off == 3:
            return 0x60 | (0x80 if len(self.rx) >= self._trig() else 0)          # SPTEF | TEND | SPRF
        if off == 0x22: return len(self.rx) & 0x3F
        return self.reg.get(off, 0)

    def write(self, a, size, v):
        off = a - self.base
        if self.log is not None: self.log.append(("rspi", off, v))
        if off == 4:
            if not (self.reg.get(0, 0) & 0x40): return                           # SPE clear: nothing is shifted
            if not self.out: self.miso = self.dsp.frame_begin()
            self.out.append(v & 0xFF)
            self.rx.append((self.miso >> (8 * (4 - len(self.out)))) & 0xFF)
            self.clock_advance(8)
            if len(self.out) == 4:
                w = (self.out[0] << 24) | (self.out[1] << 16) | (self.out[2] << 8) | self.out[3]
                self.out = []
                self.dsp.frame_end(w, self.miso)
            if len(self.rx) == self._trig(): self.spri_events += 1
            return
        if off == 0x20 and (v & 0xC0):                                           # TXRST / RXRST
            if v & 0x40: self.rx = []
            if v & 0x80: self.out = []
        if off == 0 and not (v & 0x40) and (self.reg.get(0, 0) & 0x40): self.out = []
        self.reg[off] = v

    def clock_advance(self, bits):
        """time one byte takes on the wire: SPBR/BRDV from the registers, P1 = 64 MHz"""
        n = self.reg.get(0x0A, 0); brdv = (self.reg.get(0x10, 0) >> 2) & 3
        rate = 64e6 / (2 * (n + 1) * (1 << brdv))
        adv = getattr(self.clock, "advance", None)
        if adv: adv(bits / rate)


def tone_source(dsp, level=0.25, on_air_hz=7_074_000, fs=48000):
    """RX stream for AudioSide: a carrier 'on the air' at on_air_hz. In USB (mode code 0) tuned to f
    the DCX_REC L slot carries a tone at on_air_hz - f when that is inside 100..3000 Hz, else silence.
    Before any frequency word arrived it carries a fixed 1 kHz tone (lets the capture probe be tested
    alone). R slot = 0, as long as nothing is known about it."""
    def src(ch, n0, n):
        f = dsp.freq_hz()
        if f is None: tone = 1000.0
        else:
            d = on_air_hz - f
            tone = float(d) if 100 <= d <= 3000 else 0.0
        out = []
        for i in range(n0, n0 + n):
            if ch != 0 or tone == 0.0: out.append((0, 0)); continue
            s = int(level * 0x7FFFFF * math.sin(2 * math.pi * tone * i / fs))
            out.append(((s << 8) & 0xFFFFFFFF, 0))
        return out
    return src
