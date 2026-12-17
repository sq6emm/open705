"""RZ/A1H 10-bit A/D converter, port of qemu-machine/src/adc.c (conversion engine lines 50-190).

 * base 0xE8005800: ADDRA..ADDRH at +0x00..+0x0E (16-bit, result left-justified in bits 15:6,
   read-only, reset 0), ADCSR at +0x60 (16-bit, reset 0): ADF 15 (cleared by writing 0), ADIE 14,
   ADST 13, TRGS 12:9, CKS 8:6, MDS 5:3, CH 2:0. Other offsets (ADCMPxx...) are plain storage.
 * MDS 0xx single (channel CH, then ADF = 1, ADST = 0); 100/101 multi 1-4 / 1-8 channels (one
   pass, ADF, ADST = 0); 110/111 scan (passes repeat while ADST = 1, ADF after each pass).
   1-4 groups: CH[2] selects AN0-3 / AN4-7, CH[1:0] = channels - 1; 1-8 groups: AN0..AN(CH).
 * Conversion time per channel: 256/298/340/382 P1phi cycles (CKS 0/1/2/3+), P1phi = 64 MHz.
   ADDRn is latched from self.an[n] (0..1023) when its conversion ends.
 * Module standby: STBCR6 bit 7 (MSTP67, registers reset on entry) or STBCR3 bit 1 (MSTP31)
   set -> reads 0, writes lost (rz_a1h.c 3750-3751).
 * Board inputs (adc.c 268-276, P1_8..P1_15 function 1; QEMU does not check the pin mux):
   AN0 PHOTOL 300, AN1 IDL 0 (18 once the PA model has run), AN2 FORL 0, AN3 REFL 0,
   AN4 SKYS 1023, AN5 DSHK 1023, AN6 MUDL 1023, AN7 BTVIN: 512 until the power model sets it
   (mode 0 DC only: 0; battery 7600 mV: 845 = mV * 572880 / 5148000).
Hardware triggers (MTU2 TRGAN/TRG0N), ADI interrupt and DMA are not ported (polled use)."""

ADF, ADIE, ADST = 0x8000, 0x4000, 0x2000
CYCLES = (256, 298, 340, 382, 382, 382, 382, 382)
P1_HZ = 64000000
STBCR3, STBCR6 = 0xFCFE0420, 0xFCFE042C


class Adc:
    BASE, SIZE = 0xE8005800, 0x100

    def __init__(self, board):
        self.b = board
        self.an = [300, 0, 0, 0, 1023, 1023, 1023, 0]
        self._stop_seen = False
        self._reset()

    def _reset(self):
        self.regs = bytearray(self.SIZE)
        self.addr = [0] * 8
        self.adcsr, self.first, self.last, self.cur, self.next = 0, 0, 0, 0, 0.0

    def _conv(self):
        return CYCLES[(self.adcsr >> 6) & 7] / P1_HZ

    def _catch_up(self):
        now, mds = self.b.t(), (self.adcsr >> 3) & 7
        while self.adcsr & ADST and now >= self.next:
            self.addr[self.cur] = (self.an[self.cur] & 0x3FF) << 6
            self.next += self._conv()
            if self.cur < self.last:
                self.cur += 1
                continue
            self.adcsr |= ADF
            if mds in (6, 7):
                self.cur = self.first                   # scan: next pass
            else:
                self.adcsr &= ~ADST

    def _start(self):
        mds, ch = (self.adcsr >> 3) & 7, self.adcsr & 7
        self.adcsr |= ADST
        if mds < 4:
            self.first = self.last = ch
        elif mds in (4, 6):
            self.first = ch & 4
            self.last = self.first + (ch & 3)
        else:
            self.first, self.last = 0, ch
        self.cur = self.first
        self.next = self.b.t() + self._conv()

    def _stopped(self, what, off):
        s6, s3 = self.b.cpg_stopped(STBCR6, 7), self.b.cpg_stopped(STBCR3, 1)
        if s6 and not self._stop_seen:
            self._reset()                               # table 58.3: initialized by standby
        self._stop_seen = s6
        if s6 or s3:
            self.b.violation('adc %s +0x%02x in module standby (STBCR6.7=%d STBCR3.1=%d)'
                             % (what, off, s6, s3))
            return True
        return False

    def irq(self):
        """ADI (GIC 170) level = ADF & ADIE."""
        self._catch_up()
        return int(bool(self.adcsr & ADF and self.adcsr & ADIE))

    def read(self, a, size=2):
        off = a - self.BASE
        if self._stopped('read', off):
            return 0
        self._catch_up()
        if off == 0x60:
            return self.adcsr & 0xFF if size == 1 else self.adcsr
        if off == 0x61 and size == 1:
            return self.adcsr >> 8
        if off < 0x10:
            v = self.addr[off // 2]
            return ((v >> 8) if off & 1 else (v & 0xFF)) if size == 1 else v
        return int.from_bytes(self.regs[off:off + size], 'little')

    def write(self, a, size, v):
        off = a - self.BASE
        if self._stopped('write', off):
            return
        if off in (0x60, 0x61):
            self._catch_up()
            old, v = self.adcsr, v & 0xFFFF
            if size == 1:
                v = ((v << 8) & 0xFF00 | (old & 0xFF)) if off & 1 else ((old & 0xFF00) | (v & 0xFF))
            self.adcsr = (v & ~ADF) | (old & v & ADF)   # ADF: write 0 clears, write 1 keeps
            if v & ADST and not old & ADST:
                self._start()
            return
        if off < 0x10:
            return                                      # ADDRn read-only
        self.regs[off:off + size] = (v & ((1 << 8 * size) - 1)).to_bytes(size, 'little')
