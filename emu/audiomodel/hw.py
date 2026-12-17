"""Register-level models of the RZ/A1H audio peripherals as the IC-705 uses them: SSIF0/3/5 (slave,
clocked by the IF-DSP side), DMAC channels in the ping-pong and one-shot configurations, SCUX (the
two registers the stock firmware writes), the CPG module-stop bits involved.

Written from the stock firmware 705E 1.40 (audio driver cluster 0x200fed70-0x201002d8) and the
RZ/A1H hardware manual register layout. Host-agnostic: a model needs a `clock` with t() in seconds
and a `mem` with read(addr, n) / write(addr, bytes). Used by the SVC harness (emu/svcemu.Machine via
audiomodel.attach) and by the stock-function runner (stockrun.py), so that the probes and the stock
firmware's own driver are exercised against the same model.

Audio link (service manual p81/p85, stock FUN_200ffd54/FUN_200ffe2c): I2S, 2 x 32-bit slots, 24-bit
data left-justified (the firmware uses the top 16 bits), frame rate 48 kHz, BCLK/FRM come from the
DSP/FPGA side; the three SSIF receivers share BCLK/FRM (SSIPMD_CIM).
  SSIF0 RX  P2_10 DCX_REC   L = RX audio (before AF gain), R = second stream (TX/mic monitor)
  SSIF0 TX  P2_11 DCR_PLAY  L = playback to the speaker, 8 kHz zero-stuffed x6; R = TX modulation
  SSIF3 RX  P2_6  DCX_LAN   SSIF5 RX  P7_10 DCX_FMT
"""
import struct

FS = 48000


class Clock:
    """virtual time for the stock-function runner (the SVC harness uses Machine.cycles)"""
    def __init__(self): self.now = 0.0
    def t(self): return self.now
    def advance(self, dt): self.now += dt


class AudioSide:
    """What the DSP/FPGA side puts on the wires: clocks (running or not) and the three RX streams.
    rx_source(ch, n0, n) -> list of (L, R) 32-bit words for frames n0..n0+n-1; tx_sink(n0, [(L,R)])."""
    def __init__(self, clock):
        self.clock = clock
        self.running = False        # BCLK/FRM present (IF-DSP + FPGA booted)
        self.t_start = 0.0
        self.rx_source = lambda ch, n0, n: [(0, 0)] * n
        self.tx_slots = []          # [(slot index on the wire, word)] taken from SSIF0 TX: slot 2k = LEFT of frame k, 2k+1 = RIGHT
        self.tx_underrun = 0

    @property
    def tx_words(self):
        """[(frame, L, R)] AS SEEN ON THE WIRE: which slot a word went out in is decided by the instant the
        transmitter got it (slot_now), not by its position in the CPU's buffer. Slots nobody filled are 0."""
        fr = {}
        for s, w in self.tx_slots: fr.setdefault(s >> 1, [0, 0])[s & 1] = w
        return [(k, v[0], v[1]) for k, v in sorted(fr.items())]

    def slot_now(self):
        """index of the half-frame the wire is in: word select low = LEFT (even), high = RIGHT (odd) - frm_level()"""
        return int((self.clock.t() - self.t_start) * FS * 2) if self.running else 0

    def start(self):
        self.running = True; self.t_start = self.clock.t()

    def stop(self):
        self.running = False

    def frames(self):
        """frames elapsed since the clocks started"""
        return int((self.clock.t() - self.t_start) * FS) if self.running else 0

    def frm_level(self):
        """word select on P2_9 (SSIWS0): one period per frame"""
        if not self.running: return 0
        return int((self.clock.t() - self.t_start) * FS * 2) & 1

    def bclk_level(self):
        if not self.running: return 0
        return int((self.clock.t() - self.t_start) * FS * 128) & 1


class Ssif:
    """One SSIF channel. Only what the stock driver and the probes use."""
    def __init__(self, idx, side, log=None):
        self.idx, self.side, self.log = idx, side, log
        self.base = 0xE820B000 + 0x800 * idx
        self.cr = 0; self.sr = 0x02000003; self.fcr = 0; self.tdmr = 0
        self.rx_frame = None        # frame index of the next word the receiver delivers
        self.rx_phase = 0           # 0 = L next, 1 = R next
        self.tx_frame = None; self.tx_phase = 0
        self.ovf = 0; self.writes = []

    REN, TEN = 1, 2

    def rx_on(self): return bool(self.cr & self.REN) and not (self.fcr & 1) and self.side.running
    def tx_on(self): return bool(self.cr & self.TEN) and not (self.fcr & 2) and self.side.running

    def read(self, a, size):
        off = a - self.base
        if off == 0x00: return self.cr
        if off == 0x04:
            idle = not (self.cr & 3)
            return (self.sr & ~0x02000000) | (0x02000000 if idle else 0)
        if off == 0x10: return self.fcr
        if off == 0x14: return 0x00010000                                # TDE
        if off == 0x20: return self.tdmr
        return 0

    def write(self, a, size, v):
        off = a - self.base
        self.writes.append((off, v))
        if self.log is not None: self.log.append(("ssif%d" % self.idx, off, v))
        if off == 0x00:
            old = self.cr; self.cr = v & 0xFFFFFFFF
            if (v & self.REN) and not (old & self.REN): self._sync_rx()
            if (v & self.TEN) and not (old & self.TEN): self._sync_tx()
        elif off == 0x04: self.sr &= v | 0x02000003
        elif off == 0x10:
            old = self.fcr; self.fcr = v & 0xFF
            if (old & 1) and not (v & 1): self._sync_rx()                # RX FIFO out of reset
            if (old & 2) and not (v & 2): self._sync_tx()
        elif off == 0x20: self.tdmr = v

    def _sync_rx(self):
        self.rx_frame = self.side.frames() + 1; self.rx_phase = 0        # starts at the next frame boundary

    def _sync_tx(self):
        """transmitter (re)started with an empty FIFO: the next word it is given goes out in the next slot that
        starts on the wire - LEFT or RIGHT, whichever that is. (The hardware does not wait for a frame boundary
        after an underrun; that is why stock enables the DMA channel right after a word-select edge.)"""
        self.tx_frame = self.side.frames() + 1; self.tx_phase = 0
        self.tx_next = self.side.slot_now() + 1

    def rx_available(self):
        """complete words waiting to be taken (unbounded FIFO: overrun is flagged by the DMA model)"""
        if not self.rx_on() or self.rx_frame is None: return 0
        return max(0, (self.side.frames() - self.rx_frame) * 2 - self.rx_phase)

    def rx_take(self, n):
        out = []
        while n > 0:
            l, r = self.side.rx_source(self.idx, self.rx_frame, 1)[0]
            if self.rx_phase == 0:
                out.append(l & 0xFFFFFFFF); self.rx_phase = 1
            else:
                out.append(r & 0xFFFFFFFF); self.rx_phase = 0; self.rx_frame += 1
            n -= 1
        return out

    def tx_wanted(self):
        """words the transmitter can take now: it is kept exactly one slot ahead of the wire"""
        if not self.tx_on() or self.tx_frame is None: return 0
        return max(0, self.side.slot_now() + 2 - self.tx_next)

    def tx_give(self, words):
        for w in words:
            self.side.tx_slots.append((self.tx_next, w)); self.tx_next += 1

    def tx_dma_enabled(self):
        """a DMA channel starts to feed the (empty, underrunning) transmitter: first word -> the next slot on the wire"""
        self.tx_next = max(getattr(self, "tx_next", 0), self.side.slot_now() + 1)


class Dmac:
    """DMAC channels 0-15 (0xE8200000 + 0x40*n, 0xE8200400 + 0x40*(n-8)), DMARS at 0xFCFE1000.
    Transfers are produced lazily from the virtual time whenever a channel register is accessed."""
    BASE, SIZE = 0xE8200000, 0x800
    RID = {0xE2: (0, "rx"), 0xE1: (0, "tx"), 0xEE: (3, "rx"), 0xF6: (5, "rx")}
    EN, END, TC, SR = 1, 0x20, 0x40, 0x80

    def __init__(self, ssifs, mem, log=None):
        self.ssifs, self.mem, self.log = ssifs, mem, log
        self.ch = [dict(n0sa=0, n0da=0, n0tb=0, n1sa=0, n1da=0, n1tb=0, crsa=0, crda=0, crtb=0, stat=0, cfg=0, itvl=0, ext=0, moved=0)
                   for _ in range(16)]
        self.dmars = [0] * 8
        self.errors = []

    def _reg(self, a):
        off = a - self.BASE
        if off < 0x200: return off // 0x40, off % 0x40
        if 0x400 <= off < 0x600: return 8 + (off - 0x400) // 0x40, off % 0x40
        return None, off

    def _res(self, n):
        rid = (self.dmars[n // 2] >> (16 if n & 1 else 0)) & 0xFF
        return self.RID.get(rid)

    def _load(self, c, which):
        c["crsa"], c["crda"], c["crtb"] = (c["n1sa"], c["n1da"], c["n1tb"]) if which else (c["n0sa"], c["n0da"], c["n0tb"])

    def service(self, n):
        c = self.ch[n]
        if not (c["stat"] & self.EN): return
        res = self._res(n)
        if res is None: return
        s = self.ssifs[res[0]]
        avail = s.rx_available() if res[1] == "rx" else s.tx_wanted()
        while avail > 0 and (c["stat"] & self.EN):
            k = min(avail, c["crtb"] // 4)
            if k <= 0: break
            if res[1] == "rx":
                self.mem.write(c["crda"], struct.pack("<%dI" % k, *s.rx_take(k)))
                if not (c["cfg"] & (1 << 21)): c["crda"] += 4 * k
            else:
                s.tx_give(list(struct.unpack("<%dI" % k, self.mem.read(c["crsa"], 4 * k))))
                if not (c["cfg"] & (1 << 20)): c["crsa"] += 4 * k
            c["crtb"] -= 4 * k; c["moved"] += k; avail -= k
            if c["crtb"] == 0:
                if c["stat"] & self.TC: self.errors.append("ch%d: a transfer ended while TC of the previous one was still set" % n)
                c["stat"] |= self.END | self.TC
                if (c["cfg"] >> 30) & 1:                                 # REN: continue with the other register set
                    if (c["cfg"] >> 29) & 1: c["stat"] ^= self.SR       # RSW: switch sets
                    c["cfg"] &= ~(1 << 30)                               # REN is cleared when the reload happens
                    self._load(c, 1 if c["stat"] & self.SR else 0)
                else:
                    c["stat"] &= ~self.EN

    def read(self, a, size):
        if 0xFCFE1000 <= a < 0xFCFE1020: return self.dmars[(a - 0xFCFE1000) // 4]
        n, r = self._reg(a)
        if n is None: return 0
        self.service(n)
        c = self.ch[n]
        return {0x00: c["n0sa"], 0x04: c["n0da"], 0x08: c["n0tb"], 0x0C: c["n1sa"], 0x10: c["n1da"], 0x14: c["n1tb"],
                0x18: c["crsa"], 0x1C: c["crda"], 0x20: c["crtb"], 0x24: c["stat"], 0x28: 0, 0x2C: c["cfg"],
                0x30: c["itvl"], 0x34: c["ext"]}.get(r, 0)

    def write(self, a, size, v):
        if self.log is not None: self.log.append(("dmac", a, v))
        if 0xFCFE1000 <= a < 0xFCFE1020:
            self.dmars[(a - 0xFCFE1000) // 4] = v; return
        n, r = self._reg(a)
        if n is None: return
        self.service(n)
        c = self.ch[n]
        key = {0x00: "n0sa", 0x04: "n0da", 0x08: "n0tb", 0x0C: "n1sa", 0x10: "n1da", 0x14: "n1tb", 0x2C: "cfg", 0x30: "itvl", 0x34: "ext"}.get(r)
        if key: c[key] = v & 0xFFFFFFFF; return
        if r == 0x28:                                                    # CHCTRL
            if v & 0x08:                                                 # SWRST: status cleared, register set 0 next
                c["stat"] = 0
            if v & 0x02: c["stat"] &= ~self.EN                           # CLREN
            if v & 0x20: c["stat"] &= ~self.END
            if v & 0x40: c["stat"] &= ~self.TC
            if v & 0x01 and not (c["stat"] & self.EN):                   # SETEN
                c["stat"] |= self.EN
                self._load(c, 1 if (c["cfg"] >> 28) & 1 else 0)
                if (c["cfg"] >> 28) & 1: c["stat"] |= self.SR
                else: c["stat"] &= ~self.SR
                res = self._res(n)
                if res:                                                  # data starts with the next frame
                    s = self.ssifs[res[0]]
                    if res[1] == "rx" and s.rx_frame is not None: s._sync_rx()
                    if res[1] == "tx" and s.tx_frame is not None: s.tx_dma_enabled()


class Scux:
    """the two SCUX registers the stock audio init writes (SWRSR_CIM, SSIPMD_CIM)"""
    BASE, SIZE = 0xE8208000, 0x2000
    def __init__(self, log=None): self.reg = {}; self.log = log
    def read(self, a, size): return self.reg.get(a, 0)
    def write(self, a, size, v):
        self.reg[a] = v
        if self.log is not None: self.log.append(("scux", a, v))
