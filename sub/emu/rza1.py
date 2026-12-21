"""Minimal RZ/A1H (main CPU) model, enough to run the compiled subprog module with its real
register-level HAL against the STM32L0 model: ports 5/7/10 (PSR/PPR/PM/PMC and the set/reset
variants), STBCR4, SCIF3 in clock-synchronous mode, and a harness device for time and log.

SCIF3 behaviour mirrors the shared QEMU model (qemu-machine/src/scif.c, sync path): TE: one byte
per FTDR write, TEND/TDFE back after one byte time; RE without TE: the clock runs, one byte per
byte time while the 16-byte FIFO has room, MOSI = the P5_3 pin level; a byte in flight when RE
is cleared is dropped (re_stop_completes_byte=True models the opposite extreme)."""
import struct
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_CPSR
from stm32l0 import SubMcu

BYTE_NS = 4000
PARAMS = 0x20200000
A_IMAGE, A_STUB, A_BOOT, A_WORK, A_AUX1, A_AUX2, A_DAT = (0x20210000, 0x20220000, 0x20230000,
                                                          0x20240000, 0x20250000, 0x20260000, 0x21000000)
FIELDS = ('op image image_base image_len stub stub_len stub_kind key flags boot_ref '
          'dat dat_len work work_size aux1 aux1_max aux2 no_open boot_crcs n_boot_crcs').split()
A_BCRC = 0x20270000


class MainFault(Exception):
    pass


class Main:
    def __init__(self, sub: SubMcu, prog: bytes, strict=True):
        self.sub = sub
        self.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x20000000, 0x02000000)
        uc.mem_write(0x20000000, prog)
        uc.mmio_map(0xFCFE0000, 0x8000, self._gpio_rd, None, self._gpio_wr, None)
        uc.mmio_map(0xE8008000, 0x1000, self._scif_rd, None, self._scif_wr, None)
        uc.mmio_map(0xFFF00000, 0x1000, self._td_rd, None, self._td_wr, None)
        self.strict = strict
        self.re_stop_completes_byte = False
        self.stretch = True             # see advance()
        self.g = {}                     # GPIO registers by offset
        self.p = {5: 0, 7: 0, 10: 0}    # output latches
        self.pm = {5: 0xFFFF, 7: 0xFFFF, 10: 0xFFFF}
        self.pmc = {5: 0, 7: 0, 10: 0}
        self.stbcr4 = 0xFF
        self.scr = self.smr = self.fcr = 0
        self.brr = 0xFF
        self.sptr = 0
        self.rxq = []
        self.tx_busy = 0                # ns left of the byte in flight
        self.re_phase = 0               # ns into the current receive byte
        self.t_ns = 0
        self.logbuf = bytearray()
        self.lines = []
        self.done = False
        self.faults = []
        self.tx_bytes = self.rx_bytes = 0
        self.on_tick = None             # called after every time step: fn(main)
        self.rx_hook = None             # fn(byte) -> byte the main CPU reads from SCFRDR (fault injection)
        self.kill_at = None             # fn(main) -> True: stop the main CPU (power cut)
        self.killed = False
        self.scres_pulses = 0
        self._res = 1
        sub.ext[('B', 3)] = 1
        sub.ext.setdefault(('B', 6), 0)
        self._drive()

    # ---- pins
    def _txd_level(self):
        if self.pmc[5] & 8:
            return 1                                        # SCIF TxD idle (SPB2DT = 1)
        if self.pm[5] & 8:
            return 1                                        # input: pulled up on the board
        return (self.p[5] >> 3) & 1

    def _drive(self):
        s = self.sub
        trg = 1 if (self.pm[7] & 0x800) else (self.p[7] >> 11) & 1
        s.ext[('C', 13)] = trg
        s.ext[('B', 5)] = self._txd_level()
        s._pins_changed()
        res = 1 if (self.pm[10] & 0x80) else (self.p[10] >> 7) & 1
        if res != self._res:
            self._res = res
            if res == 0:
                self.scres_pulses += 1
            s.nrst(res)

    def _ppr(self, n):
        s = self.sub
        v = self.p[n] & ~self.pm[n] & 0xFFFF
        if n == 5:
            v = (v & ~0x1C) | (self._txd_level() << 3) | (s.wire('B', 4) << 4) | 4
        elif n == 7:
            v = (v & ~0x200) | (s.wire('B', 7) << 9)
            if self.pm[7] & 0x800:
                v |= 0x800
        return v

    # ---- time
    def advance(self, ns):
        re = (self.scr & 0x30) == 0x10 and len(self.rxq) < 16
        if self.stretch and ns <= 2000:
            # the main CPU is polling a SCIF flag in 1 us steps: go straight to the end of the byte
            if self.tx_busy:
                ns = max(ns, self.tx_busy)
            elif re and not self.rxq:
                ns = max(ns, BYTE_NS - self.re_phase)
        while ns > 0 and not self.killed:
            step = ns
            re = (self.scr & 0x30) == 0x10 and len(self.rxq) < 16
            if self.tx_busy:
                step = min(step, self.tx_busy)
            elif re:
                step = min(step, BYTE_NS - self.re_phase)
            try:
                self.sub.run(step)
            except Exception as e:                          # must not escape into Unicorn's callback
                self.faults.append('sub: %s' % e)
                self.killed = True
                self.uc.emu_stop()
                return
            self.t_ns += step
            ns -= step
            if self.tx_busy:
                self.tx_busy -= step
            elif re:
                self.re_phase += step
                if self.re_phase >= BYTE_NS:
                    self._clock_in()
            if self.on_tick:
                self.on_tick(self)
            if self.kill_at and self.kill_at(self):
                self.killed = True
                self.uc.emu_stop()

    def _clock_in(self):
        self.re_phase = 0
        b = self.sub.spi_xfer(0xFF if self._txd_level() else 0x00)
        self.rxq.append(b)
        self.rx_bytes += 1

    # ---- GPIO + CPG
    def _gpio_rd(self, uc, off, size, ud):
        if off == 0x0424:
            return self.stbcr4
        k, n = off & ~0xFF, (off & 0xFF) // 4
        if k == 0x3200 and n in self.p:
            return self._ppr(n)
        if k == 0x3000 and n in self.p:
            return self.p[n]
        if k == 0x3300 and n in self.pm:
            return self.pm[n]
        if k == 0x3400 and n in self.pmc:
            return self.pmc[n]
        return self.g.get(off, 0)

    def _gpio_wr(self, uc, off, size, v, ud):
        if off == 0x0424:
            self.stbcr4 = v & 0xFF
            return
        k, n = off & ~0xFF, (off & 0xFF) // 4
        if n not in self.p and k in (0x3000, 0x3100, 0x3300, 0x3400, 0x3800, 0x3900):
            self.faults.append('write to port %d reg %04x' % (n, off))
            return

        def setreset(old):
            m = (v >> 16) & 0xFFFF
            return (old & ~m) | (v & m)
        if k == 0x3000:
            self.p[n] = v & 0xFFFF
        elif k == 0x3100:
            self.p[n] = setreset(self.p[n])
        elif k == 0x3300:
            self.pm[n] = v & 0xFFFF
        elif k == 0x3800:
            self.pm[n] = setreset(self.pm[n])
        elif k == 0x3400:
            self.pmc[n] = v & 0xFFFF
        elif k == 0x3900:
            self.pmc[n] = setreset(self.pmc[n])
        else:
            self.g[off] = v
            return
        self._drive()

    # ---- SCIF3
    def _scif_gate(self, what):
        if self.stbcr4 & 0x10:
            self.faults.append('SCIF3 %s while stopped (STBCR4 bit 4)' % what)
            return self.strict
        return False

    def _fsr(self):
        rtrg = (1, 2, 8, 16)[(self.fcr >> 6) & 3]
        v = 0
        if not self.tx_busy:
            v |= 0x60
        if len(self.rxq) >= rtrg:
            v |= 0x02
        elif self.rxq:
            v |= 0x01
        return v

    def _scif_rd(self, uc, off, size, ud):
        o = off - 0x800
        if o < 0 or o > 0x28:
            return 0
        if self._scif_gate('read'):
            return 0
        if o == 0x00: return self.smr
        if o == 0x04: return self.brr
        if o == 0x08: return self.scr
        if o == 0x10: return self._fsr()
        if o == 0x14:
            b = self.rxq.pop(0) if self.rxq else 0
            return self.rx_hook(b) if self.rx_hook else b
        if o == 0x18: return self.fcr
        if o == 0x20: return self.sptr
        return 0

    def _scif_wr(self, uc, off, size, v, ud):
        o = off - 0x800
        if o < 0 or o > 0x28 or self._scif_gate('write'):
            return
        if o == 0x00: self.smr = v
        elif o == 0x04: self.brr = v & 0xFF
        elif o == 0x08:
            was_re = (self.scr & 0x30) == 0x10
            self.scr = v & 0xFFFF
            now_re = (self.scr & 0x30) == 0x10
            if was_re and not now_re:
                if self.re_stop_completes_byte and self.re_phase and len(self.rxq) < 16:
                    self._clock_in()
                self.re_phase = 0
            self._drive()
        elif o == 0x0C:
            if not (self.smr & 0x80) or self.brr != 7:
                self.faults.append('SCIF3 transmit with SMR %04x BRR %d' % (self.smr, self.brr))
            if (self.scr & 0x20) and not self.tx_busy:
                s = self.sub
                if not (self.pmc[5] & 8):
                    self.faults.append('transmit while P5_3 is not the TxD3 function')
                b = v & 0xFF
                if b != 0xFF:
                    s.set_pin('B', 5, 0)
                s.spi_xfer(b)
                s.set_pin('B', 5, 1)
                self.tx_busy = BYTE_NS
                self.tx_bytes += 1
            else:
                self.faults.append('FTDR write ignored (TE %d busy %d)' % (self.scr >> 5 & 1, self.tx_busy))
        elif o == 0x18:
            self.fcr = v & 0xFFFF
            if v & 2:
                self.rxq.clear()
        elif o == 0x20:
            self.sptr = v & 0xFFFF

    # ---- harness device
    def _td_rd(self, uc, off, size, ud):
        if off == 4:
            return (self.t_ns // 1000000) & 0xFFFFFFFF
        return 0

    def _td_wr(self, uc, off, size, v, ud):
        if off == 0:
            self.advance(v * 1000)
        elif off == 8:
            if v == 10:
                self.lines.append(self.logbuf.decode('latin1'))
                self.logbuf = bytearray()
            else:
                self.logbuf.append(v & 0xFF)
        elif off == 0xC:
            self.done = True
            uc.emu_stop()

    # ---- running the program
    def call(self, **kw):
        """fill the parameter block, run the program to its end; -> (ret, aux1_len, result dict)"""
        vals = [kw.get(f, 0) for f in FIELDS]
        self.uc.mem_write(PARAMS, struct.pack('<%dI' % len(FIELDS), *vals) + bytes(64))
        self.done = self.killed = False
        self.uc.reg_write(UC_ARM_REG_PC, 0x20000000)
        while not self.done and not self.killed:
            # resume in the state the CPU stopped in: a 50000-instruction slice may end inside Thumb code (libgcc's
            # __aeabi_uidivmod); Unicorn takes the Thumb state from bit 0 of the start address
            pc = self.uc.reg_read(UC_ARM_REG_PC) | (1 if self.uc.reg_read(UC_ARM_REG_CPSR) & 0x20 else 0)
            self.uc.emu_start(pc, 0xFFFFFFF0, count=50000)
        raw = bytes(self.uc.mem_read(PARAMS + 4 * len(FIELDS), 40))
        ret, aux1_len, err, fail, nprog, nver, retr, crc0, crc1, match, sver = struct.unpack('<iIiIHHHxxIIBB', raw[:34])
        return ret, aux1_len, dict(err=err, fail_addr=fail, programmed=nprog, verified=nver, retries=retr,
                                   boot_crc_before=crc0, boot_crc_after=crc1, boot_matches_ref=match,
                                   stub_version=sver)

    def put(self, addr, data):
        self.uc.mem_write(addr, bytes(data))

    def get(self, addr, n):
        return bytes(self.uc.mem_read(addr, n))

    def update(self, image, stub, stub_kind=0, base=0x2000, key=0, flags=0, boot_ref=None, length=None, boot_crcs=None):
        self.put(A_IMAGE, image)
        self.put(A_STUB, stub)
        if boot_ref is not None:
            self.put(A_BOOT, boot_ref)
        if boot_crcs:
            self.put(A_BCRC, struct.pack('<%dI' % len(boot_crcs), *boot_crcs))
        return self.call(op=1, image=A_IMAGE, image_base=base, image_len=len(image) if length is None else length,
                         stub=A_STUB, stub_len=len(stub), stub_kind=stub_kind, key=key, flags=flags,
                         boot_ref=A_BOOT if boot_ref is not None else 0,
                         boot_crcs=A_BCRC if boot_crcs else 0, n_boot_crcs=len(boot_crcs or ()))

    def extract(self, dat):
        self.put(A_DAT, dat)
        ret, n, _ = self.call(op=2, dat=A_DAT, dat_len=len(dat), work=A_WORK, work_size=0x8000,
                              aux1=A_AUX1, aux1_max=0x5F8, aux2=A_AUX2)
        return ret, self.get(A_AUX1, n) if ret == 0 else b'', self.get(A_AUX2, 0x10000) if ret == 0 else b''
