"""RZ/A1H RIIC channel, register level, polled use -- port of the "GENERIC RIIC ENGINE" of
qemu-machine/src/riic.c (lines 584-969; reset values 821-835; timing 349-417).

QEMU facts this follows:
 * base 0xFCFEE000 + 0x400*ch, 8-bit registers every 4 bytes: CR1 +00 CR2 +04 MR1 +08 MR2 +0C
   MR3 +10 FER +14 SER +18 IER +1C SR1 +20 SR2 +24 SAR0-2 +28.. BRL +34 BRH +38 DRT +3C DRR +40.
 * On the IC-705 machine only RIIC2/RIIC3 run this engine by default; RIIC0/RIIC1 run the legacy
   stock-firmware-shaped, interrupt-only state machine (no TDRE/RDRF in ICSR2 -> a polled driver
   hangs) unless QEMU is started with the environment variable RZA1H_RIIC_GENERIC=0123
   (riic.c 1396-1410). Riic(generic=False) flags any START request as a violation for that reason.
 * Module standby: STBCR9 (0xFCFE0438) bit 7-ch set -> reads 0, writes lost (rz_a1h.c 3265).
 * Slaves see an address only while P1_(2ch) and P1_(2ch+1) are in alternate function 1
   (riic.c 296-305, 754); otherwise the address byte is NACKed.
 * A repeated START re-addresses the slave that is already selected, whatever address byte is
   sent (hw/i2c/core.c i2c_do_start_transfer) -- always STOP before talking to another device.
 * ICMR3.ACKBT changes only if ACKWP (bit 4) was already 1 before the write (hardware, 2026-12-07; the bit is
   latched from the previous MR3 write, reads 0): `MR3 = 0x58` straight from 0x00 leaves ACKBT 0.
 * ICSR2 flags are cleared only by writing 0 AFTER the flag was read as 1 (riic.c 937-948).
Events are evaluated lazily from board.t() on every access (same instants as QEMU's timer).
Devices: addr, present, start(read), write(byte)->ack, read()->int, stop().
"""

ICE, IICRST, SOWP = 0x80, 0x40, 0x10
BBSY, MST, TRS, SP, RS, ST = 0x80, 0x40, 0x20, 0x08, 0x04, 0x02
TDRE, TEND, RDRF, NACKF, STOP, START = 0x80, 0x40, 0x20, 0x10, 0x08, 0x04
RDRFS, ACKWP, ACKBT, ACKBR = 0x20, 0x10, 0x08, 0x04
O_START, O_RESTART, O_STOP, O_TX, O_RX = 1, 2, 3, 4, 5
P0_HZ = 32000000
STBCR9 = 0xFCFE0438


class Riic:
    def __init__(self, board, ch, generic=True):
        self.b, self.ch, self.generic = board, ch, generic
        self.base = 0xFCFEE000 + 0x400 * ch
        self.devs = []
        self.cur = None                 # slave selected on the bus (QEMU current_devs)
        self._full_reset()

    def attach(self, dev):
        self.devs.append(dev)
        return dev

    # ---- timing (riic.c 349-417), in ns -------------------------------------------------
    def _lowhigh(self):
        cks, nf = (self.mr1 >> 4) & 7, (self.mr3 & 3) + 1
        extra = 1
        if self.fer & 0x40:                              # SCLE
            extra = (3 if cks == 0 else 2) + (nf if self.fer & 0x20 else 0)
        hz = P0_HZ >> cks
        return (((self.brl & 31) + extra) * 1000000000 // hz,
                ((self.brh & 31) + extra) * 1000000000 // hz)

    def _dur(self, op):
        lo, hi = self._lowhigh()
        return {O_START: hi + lo, O_RESTART: 3 * lo + hi, O_STOP: 2 * lo + hi}.get(op, 9 * (lo + hi))

    # ---- resets -------------------------------------------------------------------------
    def _end_slave(self):
        if self.cur is not None:
            self.cur.stop()
            self.cur = None

    def _internal_reset(self):
        self._end_slave()
        self.busy, self.op, self.t_end = False, 0, 0.0
        self.tx_pending = self.addr_phase = self.rx = self.rx_go = False
        self.last_nack = self.ack_pending = self.suspended = False
        self.st_req = self.rs_req = self.sp_req = False
        self.cr2 = self.sr1 = self.sr2 = self.sr2_rd = 0
        self.mr3 = getattr(self, 'mr3', 0) & ~ACKBR

    def _full_reset(self):
        self.mr3 = 0
        self.ackwp = False
        self._internal_reset()
        self.cr1, self.mr1, self.mr2, self.fer, self.ser, self.ier = 0x1F, 0x08, 0x06, 0x72, 0x09, 0
        self.sar = [0, 0, 0]
        self.brl = self.brh = self.drt = self.drr = 0xFF
        self.shift = 0

    # ---- bus engine ---------------------------------------------------------------------
    def _en(self):
        return (self.cr1 & (ICE | IICRST)) == ICE

    def _routed(self):
        g = self.b.gpio
        if hasattr(g, 'fn'):
            return g.fn(1, 2 * self.ch) == 1 and g.fn(1, 2 * self.ch + 1) == 1
        return g.driven(1, 2 * self.ch) == 'alt' and g.driven(1, 2 * self.ch + 1) == 'alt'

    def _go(self, op, t):
        self.busy, self.op = True, op
        self.t_end = t + max(self._dur(op), 1) * 1e-9

    def _kick(self, t):
        bbsy = self.cr2 & BBSY
        if self.busy or not self._en():
            return
        if (self.rs_req or self.sp_req) and bbsy:
            if self.rx and self.sr2 & RDRF:
                return                                   # SCL held until ICDRR is read
            self._go(O_RESTART if self.rs_req else O_STOP, t)
        elif self.st_req and not bbsy:
            self._go(O_START, t)
        elif bbsy and self.cr2 & MST and self.cr2 & TRS and self.tx_pending and not self.suspended:
            self.shift, self.tx_pending = self.drt, False
            self.sr2 |= TDRE
            self._go(O_TX, t)
        elif bbsy and self.rx and self.rx_go and not self.last_nack:
            self.rx_go = False
            self._go(O_RX, t)

    def _decide_ack(self):
        self.ack_pending = False
        self.last_nack = bool(self.mr3 & ACKBT)

    def _address(self, byte):
        """i2c_start_transfer(): True = NACK."""
        if not self._routed():
            self.b.event('riic%d: SCL/SDA not muxed (P1_%d/P1_%d fn1): address NACKed'
                         % (self.ch, 2 * self.ch, 2 * self.ch + 1))
            return True
        if self.cur is None:                             # bus idle: scan; else repeated start
            for d in self.devs:
                if d.present and d.addr == byte >> 1:
                    self.cur = d
                    break
        if self.cur is None:
            return True
        self.cur.start(bool(byte & 1))
        return False

    def _finish(self, op):
        if op in (O_START, O_RESTART):
            self.st_req = self.st_req and op != O_START
            self.rs_req = self.rs_req and op != O_RESTART
            self.cr2 |= BBSY | MST | TRS
            self.sr2 = (self.sr2 & ~(TEND | RDRF)) | START | TDRE
            self.rx = self.rx_go = self.last_nack = self.ack_pending = False
            self.suspended = self.tx_pending = False
            self.addr_phase = True
        elif op == O_STOP:
            self.sp_req = self.rs_req = False
            self._end_slave()
            self.cr2 &= ~(BBSY | MST | TRS)
            self.sr2 = (self.sr2 & ~(TDRE | TEND | START)) | STOP
            self.rx = self.rx_go = self.tx_pending = self.suspended = False
        elif op == O_TX:
            if self.addr_phase:
                self.addr_phase = False
                nack = self._address(self.shift)
                if not nack and self.shift & 1:          # master receive: DRR = address byte
                    self.mr3 &= ~ACKBR
                    self.cr2 &= ~TRS
                    self.sr2 = (self.sr2 & ~(TDRE | TEND)) | RDRF
                    self.tx_pending, self.rx, self.drr = False, True, self.shift
                    return
            else:
                nack = self.cur is None or not self.cur.write(self.shift)
            self.mr3 = (self.mr3 | ACKBR) if nack else (self.mr3 & ~ACKBR)
            if nack and self.fer & 0x10:                 # NACKF only with ICFER.NACKE = 1
                self.sr2 |= NACKF
                self.suspended, self.tx_pending = True, False
            if not self.tx_pending:
                self.sr2 |= TEND
        elif op == O_RX:
            self.drr = (self.cur.read() & 0xFF) if self.cur is not None else 0xFF
            self.sr2 |= RDRF
            if self.mr3 & RDRFS:
                self.ack_pending = True
            else:
                self._decide_ack()

    def _run(self):
        now = self.b.t()
        while self.busy and now >= self.t_end:
            t, op = self.t_end, self.op
            self.busy, self.op = False, 0
            self._finish(op)
            self._kick(t)
        return now

    def irq_lines(self):
        """ICSR2 & ICIER (bit7 TI, 6 TEI, 5 RI, 4 NAKI, 3 SPI, 2 STI) = GIC 189+8ch.. levels."""
        self._run()
        return self.sr2 & self.ier

    # ---- registers ----------------------------------------------------------------------
    def _stopped(self, what, off):
        if self.b.cpg_stopped(STBCR9, 7 - self.ch):
            self.b.violation('riic%d %s +0x%02x in module standby (STBCR9 bit %d)'
                             % (self.ch, what, off, 7 - self.ch))
            return True
        return False

    def read(self, a, size=1):
        off = a - self.base
        if self._stopped('read', off):
            return 0
        now = self._run()
        if off == 0x00: return self.cr1 | 0x03           # SCLI/SDAI idle high
        if off == 0x04:
            return self.cr2 | (ST if self.st_req else 0) | (RS if self.rs_req else 0) | \
                (SP if self.sp_req else 0)
        if off == 0x24:
            self.sr2_rd = self.sr2 & 0x7F
            return self.sr2
        if off == 0x40:
            v = self.drr
            if self.sr2 & RDRF:
                self.sr2 &= ~RDRF
                if self.ack_pending:
                    self._decide_ack()
                if self.rx:
                    self.rx_go = True                    # releases SCL: next byte / pending RS, SP
                self._kick(now)
            return v
        plain = {0x08: self.mr1, 0x0C: self.mr2, 0x10: self.mr3, 0x14: self.fer, 0x18: self.ser,
                 0x1C: self.ier, 0x20: self.sr1, 0x28: self.sar[0], 0x2C: self.sar[1],
                 0x30: self.sar[2], 0x34: self.brl, 0x38: self.brh, 0x3C: self.drt}
        return plain.get(off, 0)

    def write(self, a, size, v):
        off, v = a - self.base, v & 0xFF
        if self._stopped('write', off):
            return
        now = self._run()
        if off == 0x00:
            keep = self.cr1 & 0x0C if v & SOWP else v & 0x0C
            if v & IICRST and not v & ICE:
                self._full_reset()                       # RIIC reset
            elif v & IICRST:
                self._internal_reset()                   # internal reset: settings kept
            self.cr1 = (v & (ICE | IICRST)) | SOWP | keep
            self._kick(now)
        elif off == 0x04:
            if not self._en():
                return
            if v & ST and not self.generic:
                self.b.violation('riic%d: polled START on the legacy QEMU engine (needs '
                                 'RZA1H_RIIC_GENERIC=0123)' % self.ch)
            if self.mr1 & 0x80:                          # MTWP
                self.cr2 = (self.cr2 & ~(MST | TRS)) | (v & (MST | TRS))
            if v & ST and not self.cr2 & BBSY:
                self.st_req = True
            if v & RS and self.cr2 & BBSY and self.cr2 & MST:
                self.rs_req = True
            if v & SP and self.cr2 & BBSY and self.cr2 & MST:
                self.sp_req = True
            self._kick(now)
        elif off == 0x08:
            self.mr1 = (v & 0xF0) | 0x08 | ((v & 7) if not v & 0x08 else (self.mr1 & 7))
        elif off == 0x0C: self.mr2 = v & 0xF7
        elif off == 0x10:
            ackbt = (v & ACKBT) if self.ackwp else (self.mr3 & ACKBT)    # seen on the radio (2026-12-07): ACKBT is taken only if ACKWP was 1 BEFORE this write
            self.ackwp = bool(v & ACKWP)
            self.mr3 = (v & 0xE3) | ackbt | (self.mr3 & ACKBR)        # ACKWP reads 0
            if self.ack_pending and v & ACKWP:
                self._decide_ack()
        elif off == 0x14: self.fer = v & 0x7F
        elif off == 0x18: self.ser = v & 0xAF
        elif off == 0x1C: self.ier = v
        elif off == 0x20: self.sr1 &= v
        elif off == 0x24:
            clr = ~v & 0x7F & self.sr2_rd & self.sr2     # write 0 after reading 1; TDRE read-only
            self.sr2 &= ~clr
            self.sr2_rd &= ~clr
            if clr & RDRF:
                self._kick(now)
        elif off in (0x28, 0x2C, 0x30): self.sar[(off - 0x28) // 4] = v
        elif off == 0x34: self.brl = v | 0xE0
        elif off == 0x38: self.brh = v | 0xE0
        elif off == 0x3C:
            self.drt = v
            if self._en() and self.cr2 & BBSY and self.cr2 & MST and self.cr2 & TRS \
                    and not self.suspended:
                self.tx_pending = True
                self.sr2 &= ~(TDRE | TEND)
                self._kick(now)
