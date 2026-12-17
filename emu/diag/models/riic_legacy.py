"""RZ/A1H RIIC channel as QEMU's LEGACY "firmware-shaped" engine models it -- port of the non-generic
path of qemu-machine/src/riic.c (register read 979-1029, register write 1042-1342, event timer
438-582, reset 1353-1394, timing 349-417). The IC-705 machine runs it on RIIC0 and RIIC1 unless
RZA1H_RIIC_GENERIC says otherwise (riic.c 1396-1410); models/riic.py is the generic engine.

What this engine is (and a driver has to live with):
 * It is a state machine over the stock driver's register sequence, not a register model:
     CR2 = ST (idle)            -> WAIT_ADDR,      ICSR2.START set AT ONCE, STI line after t(START)
     DRT = addr|W               -> WAIT_MEM_HI,    TI line after one byte time (no ICSR2 bit)
     DRT = pointer              -> EEPROM 0x50-0x57: WAIT_MEM_LO, TI line after one byte time, then
                                   DRT = pointer low -> WAIT_RESTART; any other address: WAIT_RESTART
                                   at the first pointer byte. Entering WAIT_RESTART sets ICSR2.TEND
                                   AT ONCE, TEI line after one byte time, and one byte time after
                                   that TI again ("offer") if still in WAIT_RESTART.
     DRT = data (WAIT_RESTART)  -> byte sent, ICSR2.TEND, TEI line after one byte time (+ offer)
     CR2 = RS (WAIT_RESTART)    -> WAIT_READ_ADDR, TEI/TI lines dropped, ICSR2.START, STI line later
     DRT = addr|R               -> READING,        RI line after one byte time (no ICSR2 bit)
     read DRR (READING)         -> first read returns the address byte (dummy), later ones a slave
                                   byte; RI line dropped, RI again after one byte time
     CR2 = SP (READING)         -> remembered; the next DRR read returns the last byte, ends the
                                   transfer, sets ICSR2.STOP, SPI line after t(STOP)
     CR2 = SP (anything else)   -> transfer ended, idle, TI/TEI lines dropped, ICSR2.STOP, SPI later
     ICSR2 write                -> plain AND; a flag going 1 -> 0 drops its line (START: STI,
                                   STOP: SPI, NACKF: NAKI, TEND: TEI)
 * ICSR2 only ever shows START, STOP, NACKF, TEND. TDRE (0x80) and RDRF (0x20) are never set:
   "transmit buffer empty" and "receive buffer full" exist only as the TI / RI interrupt lines
   (GIC 191 + 8ch / 190 + 8ch). The lines are raised whatever ICIER holds (ICIER is plain storage).
 * ICCR2.BBSY reads 1 while the state machine is not idle; MST/TRS are not modelled. CR1 (ICE,
   IICRST), MR1-3 (ACKBT, WAIT, RDRFS), FER, SER, IER, SR1, SARx, BRL/BRH are plain storage (BRL/BRH,
   MR1.CKS, MR3.NF, FER.SCLE/NFE only set the event delays). A reset through CR1 does nothing.
 * A missing slave is NOT NACKed: i2c_start_transfer()'s result is only logged (riic.c 1220-1223),
   writes then go nowhere and reads return 0xFF. NACKF is set only when SCL/SDA are not muxed to
   the RIIC (1185-1193) or within 5 ms after an EEPROM data write (1194-1202): then ICSR2.NACKF at
   once, state idle, NAKI line after one byte time; CR2 = RS or ST restarts, CR2 = SP ends.
 * One event timer: a newly scheduled line replaces the one still waiting (441-494).
 * Module standby (STBCR9 bit 7-ch) gates the registers as on every channel (rz_a1h.c 3265).
Interface as models/riic.py: Riic(board, ch), .attach(dev), .base, .read(a, size), .write(a, size, v).
Lines go to an interrupt-controller model with set_irq(id, level) (models/gic_min.py) if one is
given; .lines holds their levels (index TEI RI TI SPI STI NAKI). Events are evaluated lazily from
board.t(): call .sync() before sampling a line. .trace lists the bus-level steps for tests."""

ST, RS, SP, BBSY = 0x02, 0x04, 0x08, 0x80
START, STOP, NACK, TEND = 0x04, 0x08, 0x10, 0x40
TEI, RI, TI, SPI, STI, NAKI = range(6)
LINE = ('TEI', 'RI', 'TI', 'SPI', 'STI', 'NAKI')
IDLE, WAIT_ADDR, WAIT_MEM_HI, WAIT_MEM_LO, WAIT_RESTART, WAIT_READ_ADDR, READING = range(7)
C_START, C_RESTART, C_STOP = range(3)
P0_HZ = 32000000
STBCR9 = 0xFCFE0438
EEPROM_WRITE_CYCLE = 0.005
IRQ_BASE0, IRQ_STRIDE = 189, 8


class Riic:
    generic = False

    def __init__(self, board, ch, gic=None):
        self.b, self.ch, self.gic = board, ch, gic
        self.base = 0xFCFEE000 + 0x400 * ch
        self.devs = []
        self.cur = None                 # slave selected on the bus (QEMU current_devs)
        self.lines = [0] * 8
        self.trace = []
        self.reset()
        if gic is not None:
            gic.sources.append(self.sync)

    def attach(self, dev):
        self.devs.append(dev)
        return dev

    def reset(self):                    # rza1h_riic_reset(), non-generic
        self.cr1 = self.mr2 = self.mr3 = self.ser = self.ier = self.sr1 = 0
        self.sar = [0, 0, 0]
        self.fer, self.brl, self.brh, self.mr1 = 0x72, 0xFF, 0xFF, 0x08
        self.cr2 = self.sr2 = self.drt = 0
        self.phase, self.ptr_1byte, self.nacked = IDLE, False, False
        self.rx_dummy, self.rx_addr, self.sp_pending = False, 0, False
        self.ee_write_pending, self.ee_busy_until = False, 0.0
        self.pending, self.pending_cond, self.t_fire = -1, False, 0.0
        for i in range(8):
            self._line(i, 0)

    # ---- timing (riic.c 349-417), seconds ------------------------------------------------
    def _lowhigh(self):
        cks, nf = (self.mr1 >> 4) & 7, (self.mr3 & 3) + 1
        extra = 1
        if self.fer & 0x40:                              # SCLE
            extra = (3 if cks == 0 else 2) + (nf if self.fer & 0x20 else 0)
        hz = P0_HZ >> cks
        return (((self.brl & 31) + extra) * 1000000000 // hz,
                ((self.brh & 31) + extra) * 1000000000 // hz)

    def _byte(self):
        lo, hi = self._lowhigh()
        return (lo + hi) * 9 * 1e-9

    def _cond(self, kind):
        lo, hi = self._lowhigh()
        return (hi + lo, 3 * lo + hi, 2 * lo + hi)[kind] * 1e-9

    # ---- interrupt lines and the one event timer -------------------------------------------
    def _line(self, idx, level):
        if self.lines[idx] != level:
            self.lines[idx] = level
            if self.gic is not None:
                self.gic.set_irq(IRQ_BASE0 + IRQ_STRIDE * self.ch + idx, level)

    def _sched(self, idx, delay, now, cond=False):
        self.pending, self.pending_cond, self.t_fire = idx, cond, now + delay

    def sync(self):
        """riic_event_fire() for every event due by now; -> now"""
        now = self.b.t()
        while self.pending >= 0 and now >= self.t_fire:
            t, idx, cond = self.t_fire, self.pending, self.pending_cond
            self.pending, self.pending_cond = -1, False
            if cond and self.phase != WAIT_RESTART:
                break                                    # the offer is moot
            self._line(idx, 1)
            if idx == TEI and self.phase == WAIT_RESTART:
                self._sched(TI, self._byte(), t, cond=True)   # ti_offer_timer -> riic_ti_offer_bh
        return now

    # ---- the I2C bus (hw/i2c/core.c) -------------------------------------------------------
    def _routed(self):
        g = self.b.gpio
        if hasattr(g, 'fn'):
            return g.fn(1, 2 * self.ch) == 1 and g.fn(1, 2 * self.ch + 1) == 1
        return g.driven(1, 2 * self.ch) == 'alt' and g.driven(1, 2 * self.ch + 1) == 'alt'

    def _start_transfer(self, byte):
        """True = no slave answered (the engine only logs that)"""
        if self.cur is None:                             # bus idle: scan; else repeated start
            for d in self.devs:
                if d.present and d.addr == byte >> 1:
                    self.cur = d
                    break
        if self.cur is None:
            self.b.event('riic%d (legacy): no slave at %02x, not NACKed by this engine' % (self.ch, byte >> 1))
            return True
        self.cur.start(bool(byte & 1))
        return False

    def _send(self, v):
        if self.cur is not None:
            self.cur.write(v)

    def _recv(self):
        return (self.cur.read() & 0xFF) if self.cur is not None else 0xFF

    def _end_transfer(self):
        if self.cur is not None:
            self.cur.stop()
            self.cur = None

    # ---- registers -------------------------------------------------------------------------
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
        now = self.sync()
        if off == 0x04:
            return self.cr2 | (BBSY if self.phase != IDLE else 0)
        if off == 0x40:
            if self.phase != READING:
                return 0
            byte = self.rx_addr if self.rx_dummy else self._recv()
            self.trace.append('DRR dummy' if self.rx_dummy else 'DRR %02x' % byte)
            self.rx_dummy = False
            self._line(RI, 0)
            if self.sp_pending:
                self.sp_pending = False
                self.phase = IDLE
                self.sr2 |= STOP
                self._end_transfer()
                self.trace.append('STOP')
                self._sched(SPI, self._cond(C_STOP), now)
            else:
                self._sched(RI, self._byte(), now)
            return byte
        plain = {0x00: self.cr1, 0x08: self.mr1, 0x0C: self.mr2, 0x10: self.mr3, 0x14: self.fer,
                 0x18: self.ser, 0x1C: self.ier, 0x20: self.sr1, 0x24: self.sr2, 0x28: self.sar[0],
                 0x2C: self.sar[1], 0x30: self.sar[2], 0x34: self.brl, 0x38: self.brh, 0x3C: self.drt}
        return plain.get(off, 0)

    def write(self, a, size, v):
        off, v = a - self.base, v & 0xFF
        if self._stopped('write', off):
            return
        now = self.sync()
        if off == 0x04:
            self._cr2(v, now)
        elif off == 0x24:
            cleared = self.sr2 & ~v
            self.sr2 &= v
            for flag, idx in ((START, STI), (STOP, SPI), (NACK, NAKI), (TEND, TEI)):
                if cleared & flag:
                    self._line(idx, 0)
        elif off == 0x3C:
            self._drt(v, now)
        elif off == 0x00: self.cr1 = v
        elif off == 0x08: self.mr1 = v
        elif off == 0x0C: self.mr2 = v
        elif off == 0x10: self.mr3 = v
        elif off == 0x14: self.fer = v
        elif off == 0x18: self.ser = v
        elif off == 0x1C: self.ier = v
        elif off == 0x20: self.sr1 = v
        elif off in (0x28, 0x2C, 0x30): self.sar[(off - 0x28) // 4] = v
        elif off == 0x34: self.brl = v
        elif off == 0x38: self.brh = v

    def _cr2(self, v, now):
        self.cr2 = v & ~BBSY
        if (v & ST and self.phase == IDLE) or (v & RS and self.phase == IDLE and self.nacked):
            self.trace.append('START')
            self.nacked = False
            self.phase = WAIT_ADDR
            self.sp_pending = False
            self.ee_write_pending = False
            self.sr2 |= START
            self._sched(STI, self._cond(C_START), now)
        elif v & RS and self.phase == WAIT_RESTART:
            self.trace.append('RESTART')
            self._line(TEI, 0)
            self._line(TI, 0)
            self.phase = WAIT_READ_ADDR
            self.sr2 |= START
            self._sched(STI, self._cond(C_RESTART), now)
        elif v & SP:
            self.nacked = False
            if self.phase == READING:
                self.sp_pending = True
            else:
                self._line(TI, 0)
                self._line(TEI, 0)
                self._end_transfer()
                self.phase = IDLE
                self.sr2 |= STOP
                self.trace.append('STOP')
                if self.ee_write_pending:
                    self.ee_busy_until = now + EEPROM_WRITE_CYCLE
                    self.ee_write_pending = False
                self._sched(SPI, self._cond(C_STOP), now)
        elif v & (ST | RS):
            self.b.event('riic%d (legacy): CR2 = %02x ignored in phase %d' % (self.ch, v, self.phase))

    def _nack(self, now, why):
        self.b.event('riic%d (legacy): address NACKed: %s' % (self.ch, why))
        self.trace.append('NACK')
        self.sr2 |= NACK
        self.phase = IDLE
        self.nacked = True
        self._sched(NAKI, self._byte(), now)

    def _drt(self, v, now):
        self.drt = v
        ph = self.phase
        if ph == WAIT_ADDR:
            if not self._routed():
                self._nack(now, 'SCL/SDA not muxed (P1_%d/P1_%d fn1)' % (2 * self.ch, 2 * self.ch + 1))
                return
            if now < self.ee_busy_until:
                self._nack(now, 'EEPROM write cycle')
                return
            self.trace.append('addr %02x %s' % (v >> 1, 'R' if v & 1 else 'W'))
            self._start_transfer(v)
            if v & 1:
                self.rx_dummy, self.rx_addr = True, v
                self.phase = READING
                self._sched(RI, self._byte(), now)
            else:
                self.phase = WAIT_MEM_HI
                self.ptr_1byte = ((v >> 1) & 0x78) != 0x50
                self._sched(TI, self._byte(), now)
        elif ph == WAIT_MEM_HI:
            self._line(TI, 0)
            self._send(v)
            self.trace.append('ptr %02x' % v)
            if self.ptr_1byte:
                self.phase = WAIT_RESTART
                self.sr2 |= TEND
                self._sched(TEI, self._byte(), now)
            else:
                self.phase = WAIT_MEM_LO
                self._sched(TI, self._byte(), now)
        elif ph == WAIT_MEM_LO:
            self._line(TI, 0)
            self._send(v)
            self.trace.append('ptr %02x' % v)
            self.phase = WAIT_RESTART
            self.sr2 |= TEND
            self._sched(TEI, self._byte(), now)
        elif ph == WAIT_RESTART:
            self._line(TI, 0)
            self._line(TEI, 0)
            self._send(v)
            self.trace.append('data %02x' % v)
            self.ee_write_pending = not self.ptr_1byte
            self.sr2 |= TEND
            self._sched(TEI, self._byte(), now)
        elif ph == WAIT_READ_ADDR:
            self.trace.append('addr %02x R' % (v >> 1))
            self._start_transfer(v | 1)
            self.rx_dummy, self.rx_addr = True, v
            self.phase = READING
            self._sched(RI, self._byte(), now)
        else:
            self.b.event('riic%d (legacy): unexpected DRT write %02x in phase %d' % (self.ch, v, ph))
