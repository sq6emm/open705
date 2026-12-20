"""OSTM and MTU2 of the IC-705 QEMU machine. Count clock of both: P0phi = 32 MHz (rz_a1h.h 47;
the CPG registers are plain storage in QEMU, FRQCR does not change any peripheral clock).

Ostm -- port of qemu-machine/src/ostm.c: base 0xFCFEC000 + 0x400*ch. CMP +0x00 (32), CNT +0x04
(32, read-only), TE +0x10 (bit 0 = counting), TS +0x14 (write 1 = start), TT +0x18 (write 1 =
stop), CTL +0x20 (MD0 bit 0: TINT also at start; MD1 bit 1: 0 interval, 1 free-running; writable
only while stopped). Interval: TS loads CNT = CMP, counts down, period CMP + 1 counts, a CMP
write takes effect at the next reload, TS while counting = forced restart. Free-running: TS
clears CNT, counts up modulo 2^32, TINT when CNT == CMP, TS while counting ignored. TT keeps CNT.
TINT (GIC 134 / 135) is a pulse with no status flag: a polled program can only read CNT/TE;
tints() gives the number of TINT events so far for the harness' own GIC model.
Module standby STBCR5 (0xFCFE0428) bit 1 (OSTM0) / bit 0 (OSTM1): reads 0, writes lost.

Mtu2 -- subset of qemu-machine/src/mtu2.c: base 0xFCFF0000, TSTR +0x280 (CST0-4 = bits 0, 1, 2,
6, 7). Channel 1: TCR +0x380 TMDR +0x381 TIOR +0x382 TIER +0x384 TSR +0x385 TCNT +0x386 TGRA
+0x388 TGRB +0x38A; channel 2 the same at +0x000. Phase counting = channels 1/2 with TMDR.MD =
4..7 and CSTn = 1: TCNT only moves by encoder edges; TSR: TCFD 0x80 (1 = up; reset TSR = 0xC0),
TCFU 0x20 (0 -> FFFF), TCFV 0x10 (FFFF -> 0), TGFA/TGFB 0x01/0x02 on a compare match (TIOR
field < 8); flags clear by writing 0 after reading 1. QEMU wiring: the MAIN DIAL (MAINDAK /
MAINDBK = P10_0 / P10_1, function 2 = TCLKA / TCLKB) is channel 1; QEMU's `dial-turn` property
adds edges to TCNT_1 directly (no pin-mux check, ignored unless CST1 = 1 and phase mode). The
three small encoders are NOT on the MTU2: plain GPIO inputs P8_0/P8_1 (TWIN PBT), P8_8/P8_9
(AF/RF/SQL), P8_10/P8_11 (MULTI), stepped by QEMU through the Gray sequence BA = 00 -> 01 -> 11
-> 10 (positive direction), one transition per 2 ms. Normal mode (MD = 0) TCNT counts with
time at P0/1, /4, /16, /64 (TPSC 0..3; channels 3/4 also /256, /1024) -- TCNT only: compare
flags, CCLR clearing, PWM, capture, interrupts are not ported. Module standby STBCR3
(0xFCFE0420) bit 3: reads 0, writes lost, registers reset on entry."""

P0_HZ = 32000000
W = 1 << 32


class Ostm:
    def __init__(self, board, ch):
        self.b, self.ch, self.base = board, ch, 0xFCFEC000 + 0x400 * ch
        self.cmp = self.ctl = self.stop_cnt = 0
        self.running, self.t0, self.period, self._last, self._tints, self._sw = False, 0.0, 1, 0, 0, None

    def _c(self):
        return max(0, int((self.b.t() - self.t0) * P0_HZ + 1e-6))

    def _sync(self):
        """Count TINT events up to now; apply a pending interval-mode CMP reload."""
        if not self.running:
            return 0
        c = self._c()
        if self.ctl & 2:
            self._tints += (c - self.cmp) // W - (self._last - self.cmp) // W \
                if self.cmp else c // W - self._last // W
        else:
            if self._sw is not None and c >= self._sw:   # CMP written while counting: reload
                self._tints += self._sw // self.period - self._last // self.period
                self.t0 += self._sw / P0_HZ
                self.period, self._sw, self._last = self.cmp + 1, None, 0
                c = self._c()
            self._tints += c // self.period - self._last // self.period
        self._last = c
        return c

    def cnt(self):
        if not self.running:
            return self.stop_cnt
        c = self._sync()
        return c & (W - 1) if self.ctl & 2 else self.period - 1 - c % self.period

    def tints(self):
        self._sync()
        return self._tints

    def _stopped(self, what, off):
        if self.b.cpg_stopped(0xFCFE0428, 1 - self.ch):
            self.b.violation('ostm%d %s +0x%02x in module standby (STBCR5 bit %d)'
                             % (self.ch, what, off, 1 - self.ch))
            return True
        return False

    def read(self, a, size=4):
        off = a - self.base
        if self._stopped('read', off):
            return 0
        return {0x00: self.cmp, 0x04: self.cnt(), 0x10: int(self.running),
                0x20: self.ctl}.get(off, 0)

    def write(self, a, size, v):
        off = a - self.base
        if self._stopped('write', off):
            return
        self._sync()
        if off == 0x00:
            self.cmp = v & (W - 1)
            if self.running and not self.ctl & 2 and self._sw is None \
                    and self.period != self.cmp + 1:
                self._sw = (self._last // self.period + 1) * self.period
        elif off == 0x14 and v & 1 and not (self.running and self.ctl & 2):
            self.running, self.t0, self._last, self._sw = True, self.b.t(), 0, None
            self.period = self.cmp + 1
            self._tints += self.ctl & 1                  # MD0: TINT at start
        elif off == 0x18 and v & 1 and self.running:
            self.stop_cnt = self.cnt()
            self.running = False
        elif off == 0x20 and not self.running:
            self.ctl = v & 3


class Mtu2:
    BASE, SIZE, TSTR = 0xFCFF0000, 0x400, 0x280
    #        TCR    TMDR   TIOR   TSR    TCNT   TGRs                          CST
    CH = ((0x300, 0x301, 0x302, 0x305, 0x306, (0x308, 0x30A, 0x30C, 0x30E, 0x320, 0x322), 0x01),
          (0x380, 0x381, 0x382, 0x385, 0x386, (0x388, 0x38A), 0x02),
          (0x000, 0x001, 0x002, 0x005, 0x006, (0x008, 0x00A), 0x04),
          (0x200, 0x202, 0x204, 0x22C, 0x210, (0x218, 0x21A, 0x224, 0x226), 0x40),
          (0x201, 0x203, 0x206, 0x22D, 0x212, (0x21C, 0x21E, 0x228, 0x22A), 0x80))
    TSRS = (0x305, 0x385, 0x005, 0x22C, 0x22D, 0x325)

    def __init__(self, board):
        self.b, self._stop_seen = board, False
        self._reset()

    def _reset(self):
        self.regs = bytearray(self.SIZE)
        self.read1 = {o: 0 for o in self.TSRS}
        for c in self.CH:
            self.regs[c[3]] = 0xC0
            for g in c[5]:
                self.regs[g:g + 2] = b'\xff\xff'
        self.regs[0x325] = self.regs[0x20A] = 0xC0       # TSR2_0, TOER
        self.val, self.t0 = [0] * 5, [self.b.t()] * 5

    def phase_mode(self, c):
        return c in (1, 2) and 4 <= (self.regs[self.CH[c][1]] & 15) <= 7

    def _rate(self, c):
        tcr = self.regs[self.CH[c][0]]
        if not self.regs[self.TSTR] & self.CH[c][6] or self.phase_mode(c):
            return 0
        sh = ((0, 2, 4, 6, 8, 10, -1, -1) if c >= 3 else (0, 2, 4, 6, -1, -1, -1, -1))[tcr & 7]
        if (c, tcr & 7) in ((1, 6), (2, 7)):
            sh = 8 if c == 1 else 10
        if sh < 0:
            return 0                                     # external clock / cascade: not ported
        return P0_HZ >> (sh - 1 if sh > 0 and tcr & 0x10 else sh)

    def tcnt(self, c):
        return (self.val[c] + int((self.b.t() - self.t0[c]) * self._rate(c) + 1e-6)) & 0xFFFF

    def _rebase(self, c, v=None):
        self.val[c], self.t0[c] = (self.tcnt(c) if v is None else v & 0xFFFF), self.b.t()

    def rotate(self, ch, steps):
        """Encoder edges (signed, positive = up) on channel ch (1 = main dial; QEMU dial-turn)."""
        c, t = self.CH[ch], self.val[ch]
        if not steps or not self.regs[self.TSTR] & c[6] or not self.phase_mode(ch):
            return
        step, tsr = (1 if steps > 0 else -1), self.regs[c[3]]
        for _ in range(abs(steps)):
            if step > 0 and t == 0xFFFF:
                tsr |= 0x10                              # TCFV
            elif step < 0 and t == 0:
                tsr |= 0x20                              # TCFU
            t = (t + step) & 0xFFFF
            for x in (0, 1):                             # TGFA / TGFB (output compare only)
                tgr = int.from_bytes(self.regs[c[5][x]:c[5][x] + 2], 'little')
                if not (self.regs[c[2]] >> 4 * x) & 8 and t == tgr:
                    tsr |= 1 << x
        self.val[ch] = t
        self.regs[c[3]] = (tsr | 0x80) if step > 0 else (tsr & ~0x80)   # TCFD

    def _stopped(self, what, off):
        s = self.b.cpg_stopped(0xFCFE0420, 3)
        if s and not self._stop_seen:
            self._reset()                                # table 58.3: initialized by standby
        self._stop_seen = s
        if s:
            self.b.violation('mtu2 %s +0x%03x in module standby (STBCR3 bit 3)' % (what, off))
        return s

    def read(self, a, size=1):
        off = a - self.BASE
        if self._stopped('read', off):
            return 0
        for n, c in enumerate(self.CH):
            if off in (c[4], c[4] + 1):
                t = self.tcnt(n)
                return t if size > 1 else (t & 0xFF if off == c[4] else t >> 8)
        for k in range(size):
            if off + k in self.read1:
                self.read1[off + k] |= self.regs[off + k]
        return int.from_bytes(self.regs[off:off + size], 'little')

    def write(self, a, size, v):
        off = a - self.BASE
        if self._stopped('write', off):
            return
        if off in (self.TSTR, 0x281):
            for n in range(5):
                self._rebase(n)
            self.regs[off] = v & 0xC7
        elif off in self.read1 and size == 1:
            clr = self.read1[off] & ~v & 0x3F            # write 0 after reading 1; TCFD read-only
            self.regs[off] &= ~clr & 0xFF
            self.read1[off] &= ~clr
        else:
            for n, c in enumerate(self.CH):
                if off in (c[4], c[4] + 1):              # TCNT
                    if size == 1:
                        t = self.tcnt(n)
                        v = (t & 0xFF00) | (v & 0xFF) if off == c[4] else (t & 0xFF) | (v & 0xFF) << 8
                    self._rebase(n, v)
                    return
                if off in c[:3] and size == 1:           # TCR / TMDR / TIOR
                    self._rebase(n)
                    self.regs[off] = v & (0x7F if off == c[0] and n in (1, 2) else 0xFF)
                    return
            self.regs[off:off + size] = (v & ((1 << 8 * size) - 1)).to_bytes(size, 'little')


class Pwm:
    """PWM timer of the RZ/A1H as far as the stock reference trim uses it (RE notes: docs/STATUS.md "REFV reference trim", docs/HW_INVENTORY.md): main FUN_2011b394 (705 1.41)
    programs channel 1 for REFV = P8_14 alternative function 6 = PWM1G -> R411 18k -> VCONT of the 64.512 MHz TCXO X411 (SM p.82).
    Register image 0xFCFF5000..0xFCFF50FF, 16-bit registers little endian. Offsets stock writes: +0xE0 PWCR_1 (byte; bit 3 =
    counter start), +0xE4 PWPR_1 (byte, 0), +0xE6 PWCYR_1 (u16, period = PWCYR + 1 = 512 counts), +0xEE PWBFR_1G (u16, the duty),
    +0x06 (byte, 0xF7; not identified in our notes). Module stop: STBCR3 (0xFCFE0420) bit 0, cleared by stock before the first
    access; an access while the module is stopped is a violation (on the chip the write is lost). `log` = (t, offset, size, value)."""
    BASE, SIZE = 0xFCFF5000, 0x100
    PWCR_1, PWPR_1, PWCYR_1, PWBFR_1G, R06 = 0xE0, 0xE4, 0xE6, 0xEE, 0x06

    def __init__(self, board):
        self.b = board
        self.regs = bytearray(self.SIZE)
        self.log = []

    def _stopped(self, what):
        if self.b.cpg_stopped(0xFCFE0420, 0):
            self.b.violation("PWM timer %s while its module is stopped (STBCR3 bit 0 set)" % what)
            return True
        return False

    def read(self, a, size):
        off = a - self.BASE
        if self._stopped("read %03x" % off): return 0
        return int.from_bytes(self.regs[off:off + size], 'little')

    def write(self, a, size, v):
        off = a - self.BASE
        if self._stopped("write %03x = %x" % (off, v)): return
        self.regs[off:off + size] = (v & ((1 << 8 * size) - 1)).to_bytes(size, 'little')
        self.log.append((self.b.t(), off, size, v))

    def u16(self, off): return self.regs[off] | self.regs[off + 1] << 8
    def running(self): return bool(self.regs[self.PWCR_1] & 0x08)
    def duty(self): return self.u16(self.PWBFR_1G)
    def period(self): return self.u16(self.PWCYR_1) + 1
