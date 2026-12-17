"""RZ/A1H SCIF channel, asynchronous mode, register level, for a polled driver -- port of the
"Asynchronous core" of qemu-machine/src/scif.c (rza1h_scif_read 945, rza1h_scif_write 1954,
scif_rx_push_err 693, scif_dr_timeout 726, scif_tx_shift 1933, rza1h_scif_tx_complete 2240,
rza1h_scif_reset 2334, scif_byte_time_ns 515, rza1h_scif_peer_rx 1642). QEMU facts followed:
 * base 0xE8007000 + 0x800*ch: SCSMR +00 (16) SCBRR +04 (8) SCSCR +08 (16) SCFTDR +0C (8)
   SCFSR +10 (16) SCFRDR +14 (8) SCFCR +18 (16) SCFDR +1C (16) SCSPTR +20 (16) SCLSR +24 (16)
   SCEMR +28 (16). Reset: SCBRR 0xFF, SCFSR 0x0060, rest 0.
 * Module standby: STBCR4 (0xFCFE0424) bit 7-ch set -> reads 0, writes lost (rz_a1h.c 3347).
 * 16-byte TX/RX FIFOs. SCFCR RTRG[7:6] = 1/4/8/14, TTRG[5:4] = 8/4/2/0, TFRST, RFRST, LOOP.
 * A byte leaves the TX FIFO when the shifter is free and TE = 1 and takes one frame time
   (P1 = 64 MHz: bit = 32 * 4^CKS * (BRR+1) / 64e6 s, halved by SCEMR ABCS / BGDM; 8N1 = 10
   bits). TDFE is set when the level falls to <= TTRG, TEND when the last frame ended with the
   FIFO empty (or TE 1->0). Writing SCFTDR clears TEND, never TDFE.
 * RX: RDF set when the level reaches RTRG; DR set 1.5 frame times after the last byte if
   0 < level < RTRG. Reading SCFRDR pops a byte and clears NO flag. Flags are cleared by
   writing 0 (no read-1-first rule): TDFE only if level > TTRG, RDF only if level < RTRG, DR
   only with the FIFO empty.
 * Overrun: a byte arriving with 16 in the FIFO is lost and sets SCLSR.ORER (write 0 clears).
   The board peers (GPS scif_gps_deliver 1709, BT bt_pump) never do that in QEMU: they hold
   the byte and retry a byte time later, so ORER only shows with LOOP or feed(polite=False).
   Real hardware does overrun. With RE = 0 the byte is lost on the wire.
Lazy model: state is brought up to board.t() on each access (same instants as QEMU's timers).
Device: rx_from_cpu(byte); optional poll(), line_ok() (False: its bytes do not reach RxD),
rx_off_flush (True: with RE = 0 the whole pending output is dropped, as the GPS model does).
"""
from collections import deque

P1_HZ = 64000000
STBCR4 = 0xFCFE0424
DR, RDF, BRK, TDFE, TEND, ER = 0x01, 0x02, 0x10, 0x20, 0x40, 0x80
TE, RE = 0x20, 0x10
LOOP, RFRST, TFRST = 0x01, 0x02, 0x04


class ScifUart:
    def __init__(self, board, ch):
        self.b, self.ch = board, ch
        self.base = 0xE8007000 + 0x800 * ch
        self.dev = None
        self.min_gap = 0.0              # the peer's own minimum byte spacing (BT: 20 us)
        self.reset()

    def reset(self):                    # rza1h_scif_reset
        self.smr = self.scr = self.fcr = self.sptr = self.lsr = self.emr = 0
        self.brr, self.fsr = 0xFF, TEND | TDFE
        self.txf, self.rxf, self.rxq = [], [], deque()
        self.tx_busy, self.tx_end, self.loop_byte = False, 0.0, None
        self.rx_next, self.dr_due, self._t = None, None, None

    def attach(self, dev):
        self.dev = dev
        return dev

    # ---- time -----------------------------------------------------------------------------
    def now(self):
        """Time of the event being processed (a past instant during catch-up)."""
        return self._t if self._t is not None else self.b.t()

    def byte_time(self):                # scif_byte_time_ns
        div = 32 << (2 * (self.smr & 3))
        if self.emr & 0x01:
            div //= 2
        if self.emr & 0x80:
            div //= 2
        bits = 1 + (7 if self.smr & 0x40 else 8) + (1 if self.smr & 0x20 else 0) + \
            (2 if self.smr & 0x08 else 1)
        return div * (self.brr + 1) * bits / P1_HZ

    _rtrg = lambda self: (1, 4, 8, 14)[(self.fcr >> 6) & 3]     # noqa: E731
    _ttrg = lambda self: (8, 4, 2, 0)[(self.fcr >> 4) & 3]      # noqa: E731

    # ---- towards the CPU ------------------------------------------------------------------
    def feed(self, data, at=None, polite=True):
        """Queue bytes on RxD, one per byte time (first one a byte time after `at`)."""
        at = self.now() if at is None else at
        if not self.rxq:
            self.rx_next = at + max(self.byte_time(), self.min_gap)
        self.rxq.extend((b, polite) for b in bytes(data))

    def pending(self):
        return len(self.rxq)

    flush_rx = lambda self: self.rxq.clear()            # noqa: E731

    def _push(self, b, t):              # scif_rx_push_err: 0 stored, -1 overrun, 1 RE off
        if not self.scr & RE:
            return 1
        if len(self.rxf) >= 16:
            self.lsr |= 1
            self.b.event('scif%d: RX overrun (ORER)' % self.ch)
            return -1
        self.rxf.append(b)
        if len(self.rxf) >= self._rtrg():
            self.fsr |= RDF
        self.fsr &= ~DR
        self.dr_due = t + self.byte_time() * 1.5
        return 0

    def _dr(self, t):                   # scif_dr_timeout
        if self.dr_due is not None and self.dr_due <= t:
            self.dr_due = None
            if 0 < len(self.rxf) < self._rtrg():
                self.fsr |= DR

    def _rx_catchup(self, now):
        while self.rxq and self.rx_next <= now:
            t = self.rx_next
            self._dr(t)
            d = self.dev
            if d is not None and hasattr(d, 'line_ok') and not d.line_ok():
                self.rxq.clear()        # module off / RxD not routed: nothing arrives
                break
            b, polite = self.rxq[0]
            if not self.scr & RE:
                if getattr(d, 'rx_off_flush', False):
                    self.rxq.clear()
                    break
                self.rxq.popleft()      # lost on the wire
            elif polite and (len(self.rxf) >= 16 or self.fcr & LOOP):
                self.rx_next = now + max(self.byte_time(), self.min_gap)   # held, retried
                break
            else:
                self.rxq.popleft()
                self._push(b, t)
            self.rx_next = t + max(self.byte_time(), self.min_gap)
        self._dr(now)

    # ---- transmitter ----------------------------------------------------------------------
    def _shift(self, t):                # scif_tx_shift / the restart in tx_complete
        if self.tx_busy or not self.txf or not self.scr & TE:
            return
        byte = self.txf.pop(0)
        self.tx_busy, self.tx_end = True, t + self.byte_time()
        if len(self.txf) <= self._ttrg():
            self.fsr |= TDFE
        if self.fcr & LOOP:
            self.loop_byte = byte       # scif_tx_emit: only back to the own receiver
        elif self.dev is not None:
            self._t = t
            self.dev.rx_from_cpu(byte)
            self._t = None

    def _tx_catchup(self, now):
        while self.tx_busy and self.tx_end <= now:
            t = self.tx_end
            self.tx_busy = False
            if self.loop_byte is not None:
                self._dr(t)
                self._push(self.loop_byte, t)
                self.loop_byte = None
            if self.txf and self.scr & TE:
                self._shift(t)
            else:
                self.fsr |= TEND

    def _sync(self):
        now = self.b.t()
        if self.dev is not None and hasattr(self.dev, 'poll'):
            self.dev.poll()
        self._tx_catchup(now)
        self._rx_catchup(now)

    # ---- registers ------------------------------------------------------------------------
    def _gate(self, a, size, what):
        off = a - self.base
        if self.b.cpg_stopped(STBCR4, 7 - self.ch):
            self.b.violation('scif%d %s +0x%02x in module standby (STBCR4 bit %d)'
                             % (self.ch, what, off, 7 - self.ch))
            return None
        if off > 0x28 or off & 3 or size != (1 if off in (0x04, 0x0C, 0x14) else 2):
            self.b.violation('scif%d %s +0x%02x with size %d' % (self.ch, what, off, size))
        if self.smr & 0x80:
            self.b.violation('scif%d: clock-synchronous mode is not modelled' % self.ch)
        return off

    def read(self, a, size):
        off = self._gate(a, size, 'read')
        if off is None:
            return 0
        self._sync()
        if off == 0x14:                 # SCFRDR: pop, no flag changes
            return self.rxf.pop(0) if self.rxf else 0
        if off == 0x1C:
            return (len(self.txf) << 8) | len(self.rxf)
        if off == 0x20:                 # RxD idles high; RTS/CTS not modelled (BT CTS = GND)
            return (self.sptr & 0xAE) | 0x01
        return {0x00: self.smr, 0x04: self.brr, 0x08: self.scr, 0x10: self.fsr,
                0x18: self.fcr, 0x24: self.lsr, 0x28: self.emr}.get(off, 0)

    def write(self, a, size, v):
        off = self._gate(a, size, 'write')
        if off is None:
            return
        self._sync()
        now = self.b.t()
        if off == 0x00:
            self.smr = v & 0xFFFF
        elif off == 0x04:
            self.brr = v & 0xFF
        elif off == 0x08:
            te_was, self.scr = self.scr & TE, v & 0xFFFF
            if te_was and not v & TE:
                self.fsr |= TEND
            self._shift(now)
        elif off == 0x0C:
            if len(self.txf) < 16:
                self.txf.append(v & 0xFF)
            else:
                self.b.violation('scif%d: SCFTDR written with the TX FIFO full' % self.ch)
            self.fsr &= ~TEND
            self._shift(now)
        elif off == 0x10:
            clr = ~v & (ER | TEND | TDFE | BRK | RDF | DR)
            if len(self.txf) <= self._ttrg():
                clr &= ~TDFE
            if len(self.rxf) >= self._rtrg():
                clr &= ~RDF
            if self.rxf:
                clr &= ~DR
            self.fsr &= ~clr
        elif off == 0x18:
            self.fcr = v & 0xFFFF
            if v & TFRST:
                self.txf = []
                self.fsr |= TDFE | (0 if self.tx_busy else TEND)
            if v & RFRST:
                self.rxf = []
                self.fsr &= ~(RDF | DR)
            self._shift(now)
        elif off == 0x20:
            self.sptr = v & 0xFF
        elif off == 0x24:
            self.lsr &= v | ~1
        elif off == 0x28:
            self.emr = v & 0xFFFF
