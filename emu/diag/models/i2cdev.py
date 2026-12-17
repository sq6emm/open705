"""I2C slaves of the IC-705 QEMU machine. Interface: addr, present, start(read), write(byte) -> ack,
read() -> int, stop(). Bus placement (riic.c 1452-1540): RIIC0 = 4 x Eeprom24 @0x50..0x53,
RIIC1 = Rtc @0x32 + Bq25703a @0x6B + Max14656 @0x35, RIIC2 = Kx123 @0x1F, RIIC3 = nothing.
Devices with pins are lazy: call poll() (or level getters) before the harness samples a pin."""
import calendar
import time


def _bcd(n):
    return (n // 10) << 4 | n % 10


def _unbcd(v):
    return (v >> 4) * 10 + (v & 15)


class I2cDev:
    """Register-pointer device: first byte of a write transfer = pointer, then data."""
    addr = 0

    def __init__(self, board):
        self.b, self.present, self.ptr, self.ptr_set, self.writes = board, True, 0, False, []

    def start(self, read):
        if not read:
            self.ptr_set = False

    def stop(self):
        pass

    def poll(self):
        pass


class Rtc(I2cDev):
    """Epson RX8130CE as QEMU models it (rx8803.c type "rx8130", /machine/rtc): 0x40 registers,
    pointer & 0x3F with auto-increment. 10h SEC 11h MIN 12h HOUR 13h WEEK (one-hot, Sunday = 01h)
    14h DAY 15h MONTH 16h YEAR, all BCD, latched at every read START. 1Dh Flag (bit5 UF, bit1 VLF
    always 0), 1Eh Control0 (bit5 UIE); everything else is plain storage (reset 0).
    Update event: every 1.000 s of virtual time (first one 1 s after power-on) UF is set, whether
    or not UIE is set; with UIE = 1 /IRQ is low for 7.8125 ms. UF clears by writing 1Dh with
    bit5 = 0 (plain write). /IRQ -> P8_2 (idle high) = IRQ0 when P8_2 is function 5.
    QEMU's calendar is the host clock (+ offset from time writes); here: self.epoch + board.t()."""
    addr = 0x32
    PULSE = 0.0078125

    def __init__(self, board, epoch=1767225600):       # 2026-01-01 00:00:00 UTC
        super().__init__(board)
        self.regs, self.epoch, self.t0, self._n, self._lvl = [0] * 0x40, epoch, board.t(), 0, 1
        self._capture()

    def _sync(self):
        dt = self.b.t() - self.t0
        n = int(dt)
        if n > self._n:
            self._n = n
            self.regs[0x1D] |= 0x20                     # UF
        return n >= 1 and dt - n < self.PULSE           # inside the /IRQ pulse window

    def irq_n(self):
        """/IRQ pin level (P8_2), 0 = active."""
        return 0 if self._sync() and self.regs[0x1E] & 0x20 else 1

    def poll(self):
        lvl = self.irq_n()
        if lvl != self._lvl:
            self._lvl = lvl
            self.b.irq_pin(0, lvl)

    def _capture(self):
        tm = time.gmtime(self.epoch + int(self.b.t() - self.t0))
        self.regs[0x10:0x17] = [_bcd(tm.tm_sec), _bcd(tm.tm_min), _bcd(tm.tm_hour),
                                1 << ((tm.tm_wday + 1) % 7), _bcd(tm.tm_mday), _bcd(tm.tm_mon),
                                _bcd(tm.tm_year % 100)]
        self.regs[0x1D] &= ~0x02                        # VLF never set

    def start(self, read):
        self.poll()
        if read:
            self._capture()
        else:
            self.ptr_set = False

    def read(self):
        v = self.regs[self.ptr]
        self.ptr = (self.ptr + 1) & 0x3F
        return v

    def write(self, v):
        if not self.ptr_set:
            self.ptr, self.ptr_set = v & 0x3F, True
            return True
        self.poll()
        self.writes.append((self.ptr, v))
        self.regs[self.ptr] = v
        if 0x10 <= self.ptr <= 0x16:                    # time set: re-derive the epoch
            r = self.regs
            day, mon = _unbcd(r[0x14] & 0x3F), _unbcd(r[0x15] & 0x1F)
            if day >= 1 and 1 <= mon <= 12:
                self.epoch = calendar.timegm((2000 + _unbcd(r[0x16]), mon, day,
                                              _unbcd(r[0x12] & 0x3F), _unbcd(r[0x11] & 0x7F),
                                              _unbcd(r[0x10] & 0x7F))) - int(self.b.t() - self.t0)
        self.ptr = (self.ptr + 1) & 0x3F
        self.poll()
        return True


class Bq25703a(I2cDev):
    """TI BQ25703A (bq25703a.c, /machine/charger): 0x40 byte registers (16-bit little-endian
    pairs), pointer auto-increment. 2Eh ManufacturerID = 0x40, 2Fh DeviceID = 0x78. 20h-2Fh are
    read-only; 3Bh bit6 ADC_START self-clears at once. Status/ADC bytes are recomputed at every
    read START. vbat_mv/vbus_mv/idchg_ma: the device defaults are 8200/0/300, but the machine's
    power model (rz_a1h.c rza1h_power_apply, default mode 0 = DC 13.8 V, no pack) sets
    vbat = 0, vbus = 13800 at start -- used here. Every data write is recorded in .writes."""
    addr = 0x6B

    def __init__(self, board, vbat_mv=0, vbus_mv=13800, idchg_ma=300):
        super().__init__(board)
        self.vbat_mv, self.vbus_mv, self.idchg_ma = vbat_mv, vbus_mv, idchg_ma
        self.iin_ma = 0                     # input current for ADCIIN (2Bh, 50 mA a count) while a source is there (0.8L tests)
        self.regs = [0] * 0x40
        for r, v in ((0x00, 0x0E), (0x01, 0x02), (0x31, 0x02), (0x32, 0xB7), (0x33, 0x02),
                     (0x36, 0x50), (0x37, 0x4A), (0x38, 0x20), (0x39, 0x81), (0x0D, 0x0C),
                     (0x3F, 0x41), (0x2E, 0x40), (0x2F, 0x78)):
            self.regs[r] = v
        self._measure()

    @staticmethod
    def _code(mv, base, step):
        return 0 if mv <= base else min((mv - base) // step, 255)

    def _measure(self):
        r, ac = self.regs, self.vbus_mv > 3500
        vsys = max(self.vbat_mv, 3500) if ac else self.vbat_mv
        r[0x21] = (r[0x21] & 0x7F) | (0x80 if ac else 0)        # AC_STAT
        r[0x27] = self._code(self.vbus_mv, 3200, 64) if ac else 0   # ADCVBUS
        r[0x26] = r[0x29] = r[0x2A] = 0
        r[0x2B] = min(self.iin_ma // 50, 255) if ac else 0     # ADCIIN
        r[0x28] = 0 if ac else min(self.idchg_ma // 256, 127)   # ADCIDCHG
        r[0x2C] = self._code(self.vbat_mv, 2880, 64) if self.vbat_mv else 0   # ADCVBAT
        r[0x2D] = self._code(vsys, 2880, 64)                    # ADCVSYS

    def start(self, read):
        if read:
            self._measure()
        else:
            self.ptr_set = False

    def read(self):
        v = self.regs[self.ptr & 0x3F]
        self.ptr = (self.ptr + 1) & 0xFF
        return v

    def write(self, v):
        if not self.ptr_set:
            self.ptr, self.ptr_set = v, True
            return True
        r = self.ptr & 0x3F
        self.writes.append((r, v))
        if r == 0x3B:
            self.regs[r] = v & ~0x40
            self._measure()
        elif not 0x20 <= r <= 0x2F:
            self.regs[r] = v
        self.ptr = (self.ptr + 1) & 0xFF
        return True


class Max14656(I2cDev):
    """Maxim MAX14656 as QEMU models it (bq25703a.c 150-250, /machine/usbdet): 16 registers,
    pointer & 0x0F. QEMU register 00h (DEVICE_ID) reads 0x00 -- QEMU does not model the real ID.
    01h INT_1 / 02h INT_2 clear on read; 03h STATUS_1 = 0x10 | type when VBUS is present (type
    1 SDP, 2 CDP, 3 DCP), else 0x00; 07h = 0x0D, 08h = 0x8E, 09h = 0x8D; writes land only in
    05h..0Fh. Machine default (power mode 0): vbus False, usb_type 3."""
    addr = 0x35

    def __init__(self, board, vbus=False, usb_type=3):
        super().__init__(board)
        self.regs, self.vbus, self.usb_type = [0] * 16, vbus, usb_type
        self.regs[7:10] = [0x0D, 0x8E, 0x8D]

    def set_vbus(self, on):
        if on and not self.vbus:
            self.regs[1] = 0x01                         # INT_1 VB change
        self.vbus = on

    def read(self):
        r = self.ptr & 15
        self.regs[3] = (0x10 | (self.usb_type & 15)) if self.vbus else 0
        v = self.regs[r]
        if r in (1, 2):
            self.regs[r] = 0
        self.ptr = (self.ptr + 1) & 0xFF
        return v

    def write(self, v):
        if not self.ptr_set:
            self.ptr, self.ptr_set = v, True
            return True
        self.writes.append((self.ptr & 15, v))
        if (self.ptr & 15) >= 5:
            self.regs[self.ptr & 15] = v
        self.ptr = (self.ptr + 1) & 0xFF
        return True


class Kx123(I2cDev):
    """Kionix KX123-1039 subset of kx123.c (/machine/kx123): reset values, WHO_AM_I 0Fh = 0x20,
    COTR 0Ch = 0x55 (0xAA once after CNTL2.COTC), CNTL1 18h (PC1 0x80, RES 0x40, DRDYE 0x20,
    GSEL bits 4:3), ODCNTL 1Bh (OSA), INC1 1Ch (IEN 0x20, IEA 0x10, IEL 0x08 pulse), INC4 1Fh
    (DRDYI1 0x10), XOUT_L..ZOUT_H 06h-0Bh, INS2 13h (DRDY 0x10), STATUS 15h (0x10 = any INSx),
    INT_REL 17h (read clears latched sources), CNTL2.SRST (defaults back after 2 ms).
    Registers 18h-35h, 3Ah, 3Bh are writable only with PC1 = 0 (CNTL1 writes then change only
    PC1). First sample one ODR period after PC1 0 -> 1. DRDY is cleared by reading any of
    06h-0Bh or INT_REL. INT1 -> MO_INT -> P7_12 (pull-down, low while IEN = 0) = IRQ4 (fn 8).
    Not ported: tilt/tap/wake-up/free-fall engines and the sample buffer (see event())."""
    addr = 0x1F
    OSA = (12.5, 25, 50, 100, 200, 400, 800, 1600, 0.78125, 1.5625, 3.125, 6.25,
           3200, 6400, 12800, 25600)
    RESET = {0x0C: 0x55, 0x0F: 0x20, 0x10: 0x20, 0x11: 0x20, 0x19: 0x3F, 0x1A: 0x98, 0x1B: 0x02,
             0x1C: 0x10, 0x1D: 0x3F, 0x1E: 0x3F, 0x20: 0x10, 0x24: 0x03, 0x25: 0x78, 0x26: 0xCB,
             0x27: 0x1A, 0x28: 0xA2, 0x29: 0x24, 0x2A: 0x28, 0x2B: 0xA0, 0x30: 0x08, 0x32: 0x0C,
             0x33: 0x2A, 0x34: 0x14, 0x35: 0x4B}

    def __init__(self, board, accel=(0.0, 0.0, 1.0)):
        super().__init__(board)
        self.accel, self._lvl, self._srst = list(accel), 0, None
        self._reset()

    def _reset(self):
        self.reg = [0] * 0x80
        for r, v in self.RESET.items():
            self.reg[r] = v
        self._t_on, self._t_last, self._n, self._srst = 0.0, 0.0, 0, None

    def _sync(self):
        t = self.b.t()
        if self._srst is not None and t >= self._srst:
            self._reset()
        if self.reg[0x18] & 0x80:
            n = int((t - self._t_on) * self.OSA[self.reg[0x1B] & 15])
            if n > self._n:
                self._n = n
                sens = (16384, 8192, 4096, 4096)[(self.reg[0x18] >> 3) & 3]
                for i, g in enumerate(self.accel):
                    c = max(-32768, min(32767, int(g * sens + (0.5 if g >= 0 else -0.5)))) & 0xFFFF
                    self.reg[6 + 2 * i], self.reg[7 + 2 * i] = c & 0xFF, c >> 8
                if self.reg[0x18] & 0x20:
                    self.reg[0x13] |= 0x10              # INS2.DRDY
                self._t_last = self._t_on + n / self.OSA[self.reg[0x1B] & 15]
        self.reg[0x15] = 0x10 if self.reg[0x12] | self.reg[0x13] | self.reg[0x14] else 0

    def event(self, ins2, ins1=0, ins3=0):
        """Test hook: latch an engine result (e.g. tap: ins2=0x04, ins1=direction)."""
        self.reg[0x13] |= ins2
        self.reg[0x12] |= ins1
        self.reg[0x14] |= ins3

    def drdy(self):
        """INT1 pin level (P7_12)."""
        self._sync()
        inc1, ins2, inc4 = self.reg[0x1C], self.reg[0x13], self.reg[0x1F]
        src = (ins2 & inc4 & 0xF3) | (inc4 & 0x04 if ins2 & 0x0C else 0)   # TDTS1/0 -> TDTI1
        if not inc1 & 0x20:
            return 0                                    # IEN = 0: high-Z, R759 pull-down
        if inc1 & 0x08:                                 # pulse mode: 50 us after a DRDY sample
            src = (inc4 & 0x10 and (self.reg[0x18] & 0xA0) == 0xA0 and self._n > 0
                   and self.b.t() - self._t_last < 50e-6)
        return int(bool(src) == bool(inc1 & 0x10))

    def poll(self):
        lvl = self.drdy()
        if lvl != self._lvl:
            self._lvl = lvl
            self.b.irq_pin(4, lvl)

    def start(self, read):
        self._sync()
        if not read:
            self.ptr_set = False

    def stop(self):
        self.poll()

    def _adv(self):
        if self.ptr not in (0x3F, 0x7F):
            self.ptr = (self.ptr + 1) & 0xFF

    def read(self):
        r, v = self.ptr, 0
        if r < 0x80:
            v = self.reg[r]
            if r == 0x0C and self.reg[0x19] & 0x40:
                self.reg[0x19] &= ~0x40
                self.reg[0x0C] = 0x55
            elif 0x06 <= r <= 0x0B:
                self.reg[0x13] &= ~0x10
            elif r == 0x17:
                self.reg[0x13] &= ~0x9F                 # FFS, DRDY, TDTS, WUFS, TPS
                self.reg[0x12] = self.reg[0x14] = 0
                v = 0
        self._adv()
        return v

    def write(self, v):
        if not self.ptr_set:
            self.ptr, self.ptr_set = v, True
            return True
        r, on = self.ptr, self.reg[0x18] & 0x80
        self.writes.append((r, v))
        if r == 0x18:
            if on:
                v = (self.reg[0x18] & 0x7F) | (v & 0x80)
            if not on and v & 0x80:
                self._t_on, self._n = self.b.t(), 0
            self.reg[r] = v
        elif on and (0x18 <= r <= 0x35 or r in (0x3A, 0x3B)):
            self.b.event('kx123: write to reg 0x%02x with PC1=1 ignored' % r)
        elif r == 0x19:
            self.reg[r] = v
            if v & 0x40:
                self.reg[0x0C] = 0xAA
            if v & 0x80:
                self._srst = self.b.t() + 0.002
        elif 0x1A <= r <= 0x35 or r in (0x3A, 0x3B, 0x60):
            self.reg[r] = v
        self._adv()
        return True


class Eeprom24(I2cDev):
    """QEMU at24c-eeprom as riic.c puts it on RIIC0 of the 705: four devices at 0x50..0x53, each
    0x10000 bytes with a 2-byte (big-endian) memory address, address counter wrapping at the
    size; content zeros unless a settings image is given. A write takes effect at once (the
    generic RIIC engine has no write-cycle busy time). Data writes go to .writes as (addr, value).
    A read with only one of the two address bytes sent returns 0xFF."""

    def __init__(self, board, addr=0x50, size=0x10000, content=b''):
        super().__init__(board)
        self.addr, self.size, self.cur, self.have = addr, size, 0, 0
        self.asize = 2 if size > 256 else 1
        self.mem = bytearray(size)
        self.load(content)

    def load(self, content, offset=0):
        self.mem[offset:offset + len(content)] = content

    def start(self, read):
        if not read:
            self.have = 0

    def stop(self):
        self.have = 0

    def read(self):
        if 0 < self.have < self.asize:
            return 0xFF
        v = self.mem[self.cur]
        self.cur = (self.cur + 1) % self.size
        return v

    def write(self, v):
        if self.have < self.asize:
            self.cur = ((self.cur << 8) | v) & 0xFFFFFFFF
            self.have += 1
            if self.have == self.asize:
                self.cur %= self.size
            return True
        self.writes.append((self.cur, v))
        self.mem[self.cur] = v
        self.cur = (self.cur + 1) % self.size
        return True
