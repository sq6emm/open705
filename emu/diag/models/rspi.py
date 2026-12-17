"""RZ/A1H RSPI channel as a polled SPI master, register level -- port of the generic
"datasheet engine" of qemu-machine/src/rspi2.c (g_read 1791, g_write 1845, g_load 1619,
g_start 1641, g_complete 1668, g_timing 1590, rspi_peer_miso 1402, rspi2_705_routed 1376,
reset 2002). On the IC-705 machine every RSPI channel runs this engine.

QEMU facts this follows:
 * base 0xE800C800 + 0x800*ch (RSPI1 = 0xE800D000, the CC3120). SPCR +00, SSLP +01, SPPCR +02,
   SPSR +03, SPDR +04 (8/16/32-bit access = 1/2/4 bytes, first byte on the wire = MSB),
   SPSCR +08, SPSSR +09, SPBR +0A, SPDCR +0B, SPCKD +0C, SSLND +0D, SPND +0E, SPCMD0..3 +10..
   (16 bit), SPBFCR +20, SPBFDR +22 (16 bit: T count << 8 | R count).
   Reset: SPCMDn 0x070D, SPBR 0xFF, SPSR 0x60 (TEND | SPTEF), rest 0.
 * Module standby: STBCR10 (0xFCFE043C) bit 7-ch set -> reads 0, writes lost (rz_a1h.c 3693).
 * SPTX holds 8 bytes, SPRX 32. A write to SPDR that does not fit is lost. Transfers run only
   with SPCR.SPE and MSTR set. Frame length from SPCMD.SPB: 8 bit (SPB 4..14), 16 bit (15),
   32 bit (0..3). A frame takes (t1 + bits) RSPCK, RSPCK = 64 MHz / (2 (SPBR+1) 2^BRDV); the
   next one starts t2 + t3 RSPCK + 2 P1 clocks later (t1/t2/t3 = 1, or SPCKD/SSLND/SPND + 1
   with SCKDEN/SLNDEN/SPNDEN). The slave is exchanged with at the END of the frame.
 * SPSR: SPRF 0x80 (SPRX level >= RXTRG, SPBFCR[2:0] = 1,2,4,8,16,24,32,5), TEND 0x40 (set when
   a transfer ends with SPTX empty or SPE is cleared, cleared when the shifter is loaded),
   SPTEF 0x20 (SPTX level <= TXTRG, SPBFCR[5:4] = 7,6,4,0). They are live levels, nothing to
   clear. A full SPRX stalls the master (no overrun). SPBFCR bit 7 / 6 written 1 empties
   SPTX / SPRX. SPE = 0 abandons the frame in the shifter; the buffers stay.
 * The slave only sees the clock when the channel's four pins are muxed (RSPI1: P4_4..P4_7
   function 2; RSPI0: P2_12..15 fn 2; RSPI3: P3_0..3 fn 8), else MISO reads 0xFF. SPPCR.SPLP
   loops MOSI back. QEMU does not pass the SSL level to the slave; select()/deselect() are
   called here per SSL assertion (SPCMD.SSLKP keeps it across frames) for devices that care.
Device: xfer(byte) -> byte, optional select(), deselect(), poll().
"""
P1_HZ = 64000000
STBCR10 = 0xFCFE043C
SPE, MSTR = 0x40, 0x08
PINS = {0: (2, 12, 2), 1: (4, 4, 2), 3: (3, 0, 8)}      # port, first bit, function


class Rspi:
    def __init__(self, board, ch):
        self.b, self.ch = board, ch
        self.base = 0xE800C800 + 0x800 * ch
        self.dev, self.selected = None, False
        self.reset()

    def reset(self):
        self.r = bytearray(0x24)
        for i in range(4):
            self.r[0x10 + 2 * i], self.r[0x11 + 2 * i] = 0x0D, 0x07
        self.r[0x0A] = 0xFF
        self.tx, self.rx, self.sh = [], [], []
        self.cp, self.xfer, self.xcmd = 0, False, 0
        self.end = self.next = 0.0
        self.tend, self.frames = True, 0

    def attach(self, dev):
        self.dev = dev
        return dev

    # ---- engine ---------------------------------------------------------------------------
    def _cmd(self):
        return self.r[0x10 + 2 * self.cp] | (self.r[0x11 + 2 * self.cp] << 8)

    @staticmethod
    def _nbytes(cmd):
        spb = (cmd >> 8) & 0xF
        return 2 if spb == 0xF else 4 if spb <= 3 else 1

    def _running(self):
        return (self.r[0] & (SPE | MSTR)) == (SPE | MSTR)

    def _timing(self, cmd, n):          # g_timing: transfer time, gap to the next SSL assertion
        div = (2 * (self.r[0x0A] + 1)) << ((cmd >> 2) & 3)
        t1 = (self.r[0x0C] & 7) + 1 if cmd & 0x8000 else 1
        t2 = (self.r[0x0D] & 7) + 1 if cmd & 0x4000 else 1
        t3 = (self.r[0x0E] & 7) + 1 if cmd & 0x2000 else 1
        return (t1 + 8 * n) * div / P1_HZ, ((t2 + t3) * div + 2) / P1_HZ

    def _routed(self):
        if self.ch not in PINS:
            return True
        port, bit0, fn = PINS[self.ch]
        g = self.b.gpio
        if hasattr(g, 'fn'):
            return all(g.fn(port, b) == fn for b in range(bit0, bit0 + 4))
        return all(g.driven(port, b) == 'alt' for b in range(bit0, bit0 + 4))

    def _desel(self):
        if self.selected:
            self.selected = False
            if hasattr(self.dev, 'deselect'):
                self.dev.deselect()

    def _miso(self, mosi):              # rspi_peer_miso
        if self.r[0x02] & 1:
            return mosi
        if self.dev is None or not self._routed():
            return 0xFF
        if not self.selected:
            self.selected = True
            if hasattr(self.dev, 'select'):
                self.dev.select()
        return self.dev.xfer(mosi) & 0xFF

    def _start(self, t):                # g_load + g_start
        if not self.sh and self._running():
            n = self._nbytes(self._cmd())
            if len(self.tx) >= n:
                self.sh, self.tx = self.tx[:n], self.tx[n:]
            elif self.r[0x0B] & 0x80:   # SPDCR.TXDMY: dummy data
                self.sh = [0xFF] * n
            if self.sh:
                self.tend = False
        if self.xfer or not self.sh or not self._running() or len(self.rx) + len(self.sh) > 32:
            return
        self.xcmd = self._cmd()
        self.end = max(t, self.next) + self._timing(self.xcmd, len(self.sh))[0]
        self.xfer = True

    def _complete(self):                # g_complete
        fr, lsbf = self.sh, self.xcmd & 0x1000
        if lsbf:
            fr = [int('{:08b}'.format(b)[::-1], 2) for b in reversed(fr)]
        fr = [self._miso(b) for b in fr]
        if lsbf:
            fr = [int('{:08b}'.format(b)[::-1], 2) for b in reversed(fr)]
        if not self.xcmd & 0x80:        # SSLKP = 0: SSL negated after every frame
            self._desel()
        self.rx += fr
        self.frames += 1
        self.next = self.end + self._timing(self.xcmd, len(fr))[1]
        self.xfer, self.sh = False, []
        self.cp = 0 if self.cp >= (self.r[0x08] & 3) else self.cp + 1
        if not self.tx:
            self.tend = True

    def _sync(self):                    # g_sync / g_advance
        now = self.b.t()
        if self.dev is not None and hasattr(self.dev, 'poll'):
            self.dev.poll()
        while self.xfer and self.end <= now:
            end = self.end
            self._complete()
            self._start(end)
        return now

    # ---- registers ------------------------------------------------------------------------
    def _gate(self, a, what):
        off = a - self.base
        if self.b.cpg_stopped(STBCR10, 7 - self.ch):
            self.b.violation('rspi%d %s +0x%02x in module standby (STBCR10 bit %d)'
                             % (self.ch, what, off, 7 - self.ch))
            return None
        return off

    def read(self, a, size):
        off = self._gate(a, 'read')
        if off is None:
            return 0
        now = self._sync()
        if off == 0x03:
            rxtrg = (1, 2, 4, 8, 16, 24, 32, 5)[self.r[0x20] & 7]
            txtrg = (7, 6, 4, 0)[(self.r[0x20] >> 4) & 3]
            return (0x80 if len(self.rx) >= rxtrg else 0) | (0x40 if self.tend else 0) | \
                (0x20 if len(self.tx) <= txtrg else 0)
        if off == 0x04:                 # SPDR: first received byte = MSB
            v = 0
            for _ in range(size):
                v = (v << 8) | (self.rx.pop(0) if self.rx else 0)
            self._start(now)            # room again: a stalled master resumes
            return v
        if off == 0x09:
            return self.cp
        if off == 0x22:
            return len(self.rx) if size == 1 else (len(self.tx) << 8) | len(self.rx)
        if off == 0x23:
            return len(self.tx)
        return int.from_bytes(self.r[off:off + size], 'little') if off + size <= 0x24 else 0

    def write(self, a, size, v):
        off = self._gate(a, 'write')
        if off is None:
            return
        now = self._sync()
        if off == 0x04:
            if self.r[0x20] & 0xC0:
                self.b.violation('rspi%d: SPDR written with SPBFCR TXRST/RXRST still set'
                                 % self.ch)
            if len(self.tx) + size <= 8:
                self.tx += [(v >> (8 * i)) & 0xFF for i in range(size - 1, -1, -1)]
            else:
                self.b.violation('rspi%d: SPDR written with SPTX full (data lost)' % self.ch)
        elif off == 0x03:
            pass                        # OVRF / MODF only (slave-mode errors, never set here)
        elif off == 0x20:
            self.r[0x20] = v & 0xF7
            if v & 0x80:
                self.tx = []
            if v & 0x40:
                self.rx = []
        elif off == 0x00:
            self.r[0] = v & 0xFF
            if v & SPE and not v & MSTR:
                self.b.violation('rspi%d: slave mode is not modelled' % self.ch)
            if not v & SPE:             # 16.4.7: shifter and command pointer initialised
                self.cp, self.next, self.xfer, self.sh, self.tend = 0, 0.0, False, [], True
                self._desel()
        elif off + size <= 0x24:
            self.r[off:off + size] = (v & ((1 << (8 * size)) - 1)).to_bytes(size, 'little')
        self._start(now)
