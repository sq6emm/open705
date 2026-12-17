"""The diagnostic firmware's board model (emu/diag/rig.py DBoard) coupled to the REAL sub-CPU side:
stm32l0.SubMcu executing ICOM's boot block + an application image (ICOM's own, taken from the
official .dat, or out/open705_sub_diag.bin) in Thumb, pin for pin on the main<->sub link.

    from subemu import couple
    s = Session(flags=3, setup=couple.setup(image))      # image: 64 KiB sub flash
    c = s.board.sub                                      # the Couple object (also s.board.scif3)

Couple stands in for board.sub (SCACK / SCRXD levels, what tests look at) and for board.scif3 (the
main CPU's SCIF3 registers). Differences to rza1.py of the sub project, which does the same for the
compiled subprog module alone:
  time    the sub runs up to the main CPU's virtual time at every access to the link (pin read, pin
          write, SCIF3 register). The session's cycle counter step is set to 10 us per read (the rig's
          default 50 us would stretch every 10 us handshake wait five-fold).
  RE      in receive the real SCIF clocks bytes continuously; here one byte is clocked when the main
          CPU looks (FIFO empty, >= one byte time since the last one), plus ONE more byte when RE is
          cleared (as host.py extra_rx_clocks: "SCIF keeps clocking while RE is set"). The rig's time
          base is too coarse to model how many bytes a 1 us polling loop lets through.
Policy (the board's violations, as DSub does for the Python model): outside a subflash command
(board.subflash_allowed, set by the test) only the allow-listed frames may be sent; FB A1 and the FD
transmit-gate commands (FD 20..22, 30, 31) only in the tx group (board.tx_allowed); FD frames only while the sub flash
holds the open firmware; SCRES (P10_7) is judged by DGpio.check() in rig.py with the same flag."""
import hashlib, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
for p in (HERE, os.path.join(ROOT, "tools")):
    if p not in sys.path: sys.path.insert(0, p)
from stm32l0 import SubMcu, SubFault

QUANTUM = 48                        # sub-CPU cycles (3 us) per model quantum, see Couple._run
BYTE_NS = 4000                      # 2 Mbit/s
SCIF_LO, SCIF_HI = 0xE8008800, 0xE8008830
IDLE_ADC = {4: 2927, 5: 3723, 6: 100, 7: 2000, 8: 1500, 9: 1200}        # VIN TEMP ALC BTSENC VDL THML (as the sub project's tests)
THR = bytes([0xE6, 0xCC, 0xB9, 0x8D, 0x74, 0x48, 0x35, 0x19])
DAT = os.path.join(ROOT, "inputs", "705E140.dat")
DIAG_BIN = os.path.join(ROOT, "main", "diag", "sub_diag_image.bin")
_cache = {}


def icom_parts():
    """(aux1 = ICOM RAM stub, aux2 = 64 KiB sub image: boot block + application) from the official
    inputs/705E140.dat, with tools/dat_aux.py"""
    if "aux" not in _cache:
        import dat_aux
        _cache["aux"] = dat_aux.extract(open(DAT, "rb").read())
    return _cache["aux"]


def stock_image(): return icom_parts()[1]
def boot_block(): return icom_parts()[1][:0x2000]
def diag_app(): return open(DIAG_BIN, "rb").read()
def diag_image(): return boot_block() + diag_app()
def sub_cmd_addr():
    """RAM address of the open firmware's command struct (subfw main.c `cmd`), from the sub build's map"""
    import re
    with open(os.path.join(ROOT, "sub", "build", "subfw.map")) as f:
        m = re.search(r"^\s+(0x2000[0-9a-f]{4})\s+cmd$", f.read(), re.M)
    return int(m.group(1), 16)
def blank_image(): return boot_block() + bytes(0xE000)          # what an interrupted update leaves


class Couple:
    LO, HI = SCIF_LO, SCIF_HI

    def __init__(self, board, image, tprog_ns=20000, dead=False):
        self.b = board
        self.sub = SubMcu(image, tprog_ns=tprog_ns, quantum=1000)
        self.sub.adc.update(IDLE_ADC)
        self.sub.ext[('C', 15)] = 1         # XFC released
        self.sub.ext[('C', 14)] = 0         # no external speaker
        self.sub.ext[('D', 2)] = 1
        self.sub.ext[('B', 3)] = 1          # SCSCK idle
        self.dead = dead                    # True: no power / held in reset - nothing answers
        self.t_ns = 0
        self.r = {}
        self.fifo = []
        self.tx_done = 0                    # time the byte in flight is out
        self.re_t = 0                       # time of the last byte clocked in (receive)
        self.re_n = 0
        self.extra_rx_clocks = 1
        self.cur = bytearray()              # bytes of the transaction in progress (SCTRG low)
        self.frames = []                    # every transaction main -> sub, as bytes
        self.unknown = []
        self.tx_frames = []
        self.rx_bytes = 0
        self.mode = 1                       # as far as the frames tell: 1 standby, 2 panel, 0 operate
        self.scres_pulses = 0
        self.kill_after_prog = None         # test: the sub loses power after this many more word programs
        self._op_i = 0
        self.txs_seen = False
        self._pins = None
        self._res = 1
        self.faults = []
        self.keys = 0
        self.pll_words = []                 # (time ns, 24-bit word) on PCK / PDAT / PLSTB
        self._pll_bits = []
        self._gates = ""
        self.gate_log = []                  # (time s, "TXS VTXS" ...) at every change of PC6..8
        self.on_gates = []                  # callables(gates string)
        s = self.sub
        s.watch('C', 9, self._pll_ck); s.watch('C', 11, self._pll_le)
        if dead: self.sub.nrst(0)
        self.drive()

    # ---- LMX2571 on PC9 (clock) / PC10 (data) / PC11 (latch) / PC12 (chip enable), as the QEMU machine models it:
    # locked = chip enabled, last R0 write started a calibration (bit 0) and is not a power-down (bit 12)
    def _pll_ck(self, lv):
        s = self.sub
        if lv and not s.wire('C', 11): self._pll_bits.append(s.wire('C', 10))

    def _pll_le(self, lv):
        if lv and len(self._pll_bits) == 24:
            self.pll_words.append((self.t_ns, int(''.join(map(str, self._pll_bits)), 2)))
        del self._pll_bits[:]

    def pll_locked(self):
        self.sync()
        if self.dead or not self.sub.wire('C', 12): return 0
        r0 = [w for t, w in self.pll_words if w >> 16 == 0]
        return int(bool(r0) and r0[-1] & 1 == 1 and not r0[-1] & 0x1000)

    def fp_words(self):
        """FPGA tuning words sent so far (USART1, 4 bytes each)"""
        fb = self.sub.fp_bytes
        return [int.from_bytes(bytes(x[0] for x in fb[i:i + 4]), 'big') for i in range(0, len(fb) - 3, 4)]

    def gates(self):
        s = self.sub
        if self.dead or s.in_reset: return ""
        return " ".join(n for n, b in (("TXS", 6), ("VTXS", 7), ("UTXS", 8)) if s.mode('C', b) == 1 and s.wire('C', b))

    @property
    def vdl(self): return self.sub.adc.get(8, 0) >> 2

    def _gates_poll(self):
        g = self.gates()
        if g != self._gates:
            self._gates = g
            self.gate_log.append((self.t_ns / 1e9, g))
            for f in list(self.on_gates): f(g)

    # ---- time
    def sync(self):
        now = self.b.cycles() * 1000 // 384
        d = now - self.t_ns
        if d <= 0: return
        self.t_ns = now
        if self.dead: return
        try:
            self._run(now * 16 // 1000 - self.sub.cycles)
        except SubFault as e:
            if not self.faults: self.b.violation("sub-CPU model fault: %s" % e)
            self.faults.append(str(e))
            self.dead = True
            return
        if self.kill_after_prog is not None:
            ops = self.sub.flash_ops
            while self._op_i < len(ops) and self.kill_after_prog > 0:
                if ops[self._op_i][0] == 'prog': self.kill_after_prog -= 1
                self._op_i += 1
            if self.kill_after_prog <= 0:
                self.kill_after_prog = None
                self.power(False)
        self._gates_poll()
        if not self.txs_seen and self.txs:
            self.txs_seen = True
            self.b.event("sub-CPU TXS 1")
            if not self.b.tx_allowed: self.b.violation("sub-CPU TXS high outside the tx group")

    def _run(self, n):
        """SubMcu.run() in quanta of QUANTUM cycles. The model's clock (timers, SysTick) stands still inside one quantum:
        with the 160 cycles of one 10 us poll of the main CPU the open firmware's self-test reads the same TIM2 count
        three times across its 5 us delay. run() itself cannot be used with a quantum shorter than an interrupt handler:
        its WFI detection (the two bytes before pc) takes the return of a handler that woke the CPU for a new WFI."""
        s = self.sub
        while n > 0:
            q = min(n, QUANTUM)
            before, inh = s.pc, s.in_handler
            s.step(q)
            n -= q
            if s.fault: raise SubFault(s.fault)
            if not s.sleeping and not s.in_reset and s.pc != before and not (inh and not s.in_handler):
                try:
                    if bytes(s.uc.mem_read(s.pc - 2, 2)) == b'\x30\xbf':
                        s.sleeping = True
                        if s.scr & 4: s.stop_mode_entries += 1
                except Exception: pass

    def power(self, on):
        """sub-CPU supply: off = dead until switched on again (flash content stays)"""
        if on:
            self.dead = False
            self.sub.nrst(0); self.sub.nrst(1)
            self.mode = 1
            self._pins = None
            self.drive()
        else:
            self.dead = True
            self.sub.nrst(0)

    # ---- pins main -> sub
    def _txd(self):
        g = self.b.gpio
        d = g.driven(5, 3)
        if d == "alt" or d is None: return 1            # TXD3 idle (SCSPTR bits 1:0 = 3) / input with the pull-up
        return d

    def drive(self):
        """pin hook of the board: called after every port write of the main CPU"""
        g = self.b.gpio
        self.sync()
        trg = g.driven(7, 11); trg = 1 if trg in (None, "alt") else trg
        txs = g.driven(4, 9); txs = 0 if txs in (None, "alt") else txs
        res = 0 if g.driven(10, 7) == 0 else 1
        lad = 4095 if self.b.pwrs_on else 0             # ladder pull-ups R901..R904 are on the switched 3R3V
        pins = (trg, self._txd(), txs, res, lad, self.keys)
        if pins == self._pins: return
        old, self._pins = self._pins, pins
        if old is not None and old[0] == 0 and trg == 1: self._transaction_end()
        s = self.sub
        if res != self._res:
            self._res = res
            if res == 0: self.scres_pulses += 1; self.b.event("SCRES low")
            if not self.dead:
                s.nrst(res)
                if res: self.mode = 1
        s.ext[('C', 13)] = trg; s.ext[('B', 5)] = pins[1]; s.ext[('B', 6)] = txs
        for i, ch in enumerate((0, 1, 14, 15)): s.adc[ch] = self._ladder(i, lad)
        s._pins_changed()

    def _ladder(self, i, idle):
        lo, n = ((0, 3), (3, 4), (7, 4), (11, 4))[i]
        for c in range(1, n + 1):
            if self.keys >> (lo + c - 1) & 1: return {1: 0x10, 2: 0x40, 3: 0x80, 4: 0xC0}[c] << 4 if idle else 0
        return idle

    def set_keys(self, k):
        self.keys = k; self.drive()

    # ---- what the board asks (PPR of SCACK / SCRXD)
    def ack(self):
        self.sync()
        return 0 if self.dead else self.sub.wire('B', 7)

    def rxd(self):
        self.sync()
        return 1 if self.dead else self.sub.wire('B', 4)

    # ---- what tests look at
    @property
    def txs(self):
        s = self.sub
        return (not self.dead) and (not s.in_reset) and any(s.mode('C', b) == 1 and s.wire('C', b) for b in (6, 7, 8))

    @property
    def backlight(self):
        s = self.sub
        return s.reg.get(0x40000034, 0) if (not self.dead and s.reg.get(0x40000000, 0) & 1) else 0

    def flash(self): return bytes(self.sub.flash)
    def holds_open_fw(self): return bytes(self.sub.flash[0x2000:0x10000]).find(b"O705D1") >= 0

    def writes_outside_app(self):
        """flash operations that are not inside the application region 0x08002000..0x0800FFFF (data EEPROM
        operations of the diagnostic firmware's own counter word are not flash writes)"""
        return [(k, hex(a)) for k, a in self.sub.flash_ops if a < 0x08080000 and not 0x08002000 <= a <= 0x0800FFFF]

    # ---- policy on what the main CPU sends
    def _transaction_end(self):
        f = bytes(self.cur); self.cur = bytearray()
        if not f: return
        self.frames.append(f)
        b = self.b
        if f == b"\xFB\xA4\xA4\xFE": self.mode = 2
        elif f == b"\xFB\xA3\xA3\xFE": self.mode = 1
        elif f == b"\xFB\xA1\xA1\xFE": self.mode = 0
        if getattr(b, "subflash_allowed", False): return
        bad = None
        if f[0] == 0xFB:
            if f in (b"\xFB\xA4\xA4\xFE", b"\xFB\xA3\xA3\xFE"): return
            if f == b"\xFB\xA1\xA1\xFE" and b.tx_allowed: self.tx_frames.append(f); return
            bad = "FB A1 arms the transmit gate and PLL, FB A2 is the updater"
        elif f[0] == 0xFC and f[-1] == 0xFE and len(f) >= 4:
            if len(f) == 5 and f[1] == 0 and f[2] == 0 and f[3] <= 100: return
            if f in (b"\xFC\x0B\x0C\xFE", b"\xFC\x0C\x3F\xFE", b"\xFC\x0D\x02\xFE", b"\xFC\x0D\x08\xFE", b"\xFC\x0E" + THR + b"\xFE"): return
            if f == b"\xFC\x02\x04\xFE" and self.holds_open_fw(): return       # open firmware: TEMP_PWS on (power module)
            if b.tx_allowed: self.tx_frames.append(f); return
            bad = "FC frame outside the allow-list"
        elif f[0] == 0xFD and f[-1] == 0xFE and len(f) >= 3:
            if not self.holds_open_fw(): bad = "FD frame sent to a sub-CPU that does not hold the open firmware"
            elif 0x20 <= f[1] <= 0x22 or f[1] in (0x30, 0x31):
                if b.tx_allowed: self.tx_frames.append(f); return
                bad = "FD transmit-gate command outside the tx group"
            elif 1 <= f[1] <= 7 or 0x10 <= f[1] <= 0x15 or 0x33 <= f[1] <= 0x35: return
            else: bad = "unknown FD command"
        else: bad = "bytes that are no frame (updater protocol?) outside a subflash command"
        self.unknown.append(f)
        b.violation("sent to the sub-CPU: %s: %s" % (f[:16].hex(), bad))

    # ---- SCIF3 registers of the main CPU
    def _clk(self):
        if self.b.cpg.stopped(0xFCFE0424, 4): self.b.violation("SCIF3 accessed while its clock is stopped")

    def _fill(self):
        if self.r.get(8, 0) & 0x30 != 0x10 or self.fifo or self.t_ns - self.re_t < BYTE_NS: return
        g = self.b.gpio
        if self.r.get(0, 0) != 0x80 or self.r.get(4, 0) != 7: self.b.violation("SCIF3 receive with SCSMR/SCBRR other than stock (80 / 07)")
        if g.driven(5, 2) != "alt" or g.driven(5, 4) != "alt": self.b.violation("SCIF3 receive without SCK3/RXD3 pin functions")
        self.fifo.append(0xFF if self.dead else self.sub.spi_xfer(0xFF if self._txd() else 0x00))
        self.re_t = self.t_ns; self.re_n += 1; self.rx_bytes += 1

    def read(self, a, size):
        self._clk(); self.sync()
        o = a - self.LO
        if o == 0x10:
            self._fill()
            return (0x60 if self.t_ns >= self.tx_done else 0) | (0x02 if self.fifo else 0)
        if o == 0x14:
            self._fill()
            return self.fifo.pop(0) if self.fifo else 0xFF
        if o == 0x1C: return len(self.fifo)
        if o == 0x24: return 0
        return self.r.get(o, 0)

    def write(self, a, size, v):
        self._clk(); self.sync()
        o = a - self.LO
        g = self.b.gpio
        if o == 0x0C:
            if not self.r.get(8, 0) & 0x20: self.b.violation("SCFTDR written without TE"); return
            if self.r.get(0, 0) != 0x80 or self.r.get(4, 0) != 7: self.b.violation("SCIF3 transmit with SCSMR/SCBRR other than stock (80 / 07)")
            if g.driven(5, 2) != "alt": self.b.violation("SCIF3 transmit without the SCK3 pin function")
            if g.driven(5, 3) != "alt": self.b.violation("SCIF3 byte sent while SCTXD is not the TXD3 function")
            if g.driven(7, 11) != 0: self.b.violation("SCIF3 byte %02x sent without SCTRG low (stock handshake)" % (v & 0xFF))
            if self.t_ns < self.tx_done: self.b.violation("SCFTDR written while the previous byte is still going out")
            x = v & 0xFF
            self.cur.append(x)
            if not self.dead:
                s = self.sub
                if x != 0xFF: s.set_pin('B', 5, 0)      # the data bits move the MOSI pin
                s.spi_xfer(x)
                s.set_pin('B', 5, 1)
            self.tx_done = self.t_ns + BYTE_NS
            return
        if o == 0x08:
            was = self.r.get(8, 0) & 0x30 == 0x10
            now = v & 0x30 == 0x10
            if now and not was: self.re_t = self.t_ns; self.re_n = 0
            if was and not now and self.re_n and not self.dead:
                for _ in range(self.extra_rx_clocks): self.sub.spi_xfer(0xFF if self._txd() else 0x00)
            self.r[o] = v
            self.drive()
            return
        if o == 0x18 and v & 0x02: self.fifo.clear()
        self.r[o] = v


def setup(image=None, tprog_ns=20000, dead=False, also=None):
    """-> setup(s) for rig.Session: replaces board.sub and board.scif3 by a Couple on the given 64 KiB
    sub flash image (default: ICOM's, from the official .dat)"""
    def f(s):
        if also: also(s)
        b = s.board
        c = Couple(b, image if image is not None else stock_image(), tprog_ns=tprog_ns, dead=dead)
        b.sub = b.scif3 = c
        b.subflash_allowed = False
        b.pin_hooks.append(c.drive)
        s.m.ccnt_step = 3840                # 10 us per cycle-counter read
        s.couple = c
        return s
    return f
