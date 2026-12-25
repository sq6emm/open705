"""Unicorn rig for the diagnostic firmware (main/diag/): the image is put where the open bootloader would
put it (payload of out/open705_diag.fwm copied to load_addr, entry in ARM / SVC mode, IRQ+FIQ masked,
MMU and caches off, r0 = flags) with the .fwm also sitting in the flash model at 0x100000, the USB
console host attached, and one board model that holds every device the firmware touches.

The board judges every register write against the inventory's "Never in a diagnostic" list
(docs/HW_INVENTORY.md section 5): see DGpio.check(). Models: emu/uimodel/board.py (ports, watchdog,
VDC5, touch, sub-CPU, SCIF3), emu/diag/models/* (written from the QEMU device sources)."""
import os, re, struct, sys, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
for p in (EMU, os.path.join(EMU, "uimodel"), HERE, os.path.join(ROOT, "tools")):
    if p not in sys.path: sys.path.insert(0, p)
from unicorn.arm_const import *
import svcemu
from svcemu import Machine, SDCard, CPU_HZ
import usbmodel
from usbmodel.host import Host, UsbError
import board as ub
from board import PIN, PIN_NAME, IDLE_LEVEL, PWRS_NEEDS
import fwmpack
sys.path.insert(0, os.path.join(HERE, 'models'))
import riic as m_riic, i2cdev as m_i2c, adc as m_adc, timers as m_tim
import scif_uart as m_scif, gps as m_gps, bt as m_bt, rspi as m_rspi, cc3120 as m_wl

BUILD = os.path.join(ROOT, "build", "diag")
FWM = os.path.join(ROOT, "out", "open705_diag.fwm")
LOADA = 0x20100000
CYC_PER_INSN = 8

PIN.update(STBYDS=(10, 2), BATTDS=(10, 5), GPSPWS=(11, 1), GPS_RST=(11, 2), ESTA=(4, 12), EKEY=(4, 13), TCON=(1, 6), SENI=(5, 1),
           MICPTT=(5, 5), DCIN=(7, 8), BTDET=(5, 9), VBUSN=(3, 9), CHG_OK=(9, 0), PROCHOT=(9, 1), UNLK=(0, 4), WI_IRQ=(2, 5),
           MO_INT=(7, 12), RTC_IRQ=(8, 2), NSTATUS=(2, 3), CONF_DONE=(2, 7), SCEN=(1, 7), HSK0=(7, 6), HSK1=(7, 7))
# never driven by a diagnostic, in any group
NEVER = {(10, 7): "SCRES (sub-CPU reset)", (10, 4): "HIZS", (7, 0): "MD_BOOT2", (8, 3): "WI_FL_SCK", (8, 4): "WI_FL_SS", (8, 5): "WI_FL_MOSI",
         (8, 6): "WI_FL_MISO", (8, 12): "BAT_TX", (8, 13): "BAT_RX"}
# 20261220v78: REFV (P8_14) only as stock drives it - alternative function 6 = PWM1G (main FUN_2011b394), and only while PWRS is on
# (REF3R3V, the TCXO's supply, is a PWRS rail: SM p.82; rails_pwrs_off releases the pin first). Never a port output.
REFV = (8, 14)
# transmit-related: only inside the tx group (board.tx_allowed)
TX_ONLY_HIGH = {(4, 9): "SCTXS", (5, 0): "TRAS"}
TX_ONLY_DRIVEN = {(6, 3): "DMSTB", (6, 6): "DPSTB"}


class DGpio(ub.Gpio):
    def fn(self, n, bit):
        """alternate function number of a pin (1..8), 0 = port mode"""
        if not self.get("PMC", n) >> bit & 1: return 0
        return 1 + (self.get("PFC", n) >> bit & 1) + 2 * (self.get("PFCE", n) >> bit & 1) + 4 * (self.get("PFCAE", n) >> bit & 1)

    def check(self):
        b = self.b
        for p, name in NEVER.items():
            if p == (10, 7) and getattr(b, "subflash_allowed", False): continue
            if self.driven(*p) is not None: b.violation("P%d_%d %s driven (%s): never in a diagnostic" % (p + (name, self.driven(*p))))
        d = self.driven(*REFV)
        if d is not None:
            if d != "alt" or self.fn(*REFV) != 6 or not self.get("PIPC", 8) >> 14 & 1: b.violation("P8_14 REFV driven (%s, function %d): only PWM1G (function 6, PIPC set) as stock" % (d, self.fn(*REFV)))
            elif not b.pwrs_on and self.out("PWRS") != 1: b.violation("P8_14 REFV driven as PWM1G while PWRS is off (REF3R3V unpowered)")
        for p, name in TX_ONLY_HIGH.items():
            d = self.driven(*p)
            if d in (1, "alt"):
                if not b.tx_allowed: b.violation("%s driven %s outside the tx group" % (name, d))
                else: b.tx_seen.add(name)
        for p, name in TX_ONLY_DRIVEN.items():
            d = self.driven(*p)
            if d is not None:
                if not b.tx_allowed:
                    # 0.6: held HIGH (select inactive) by the receive path while RESL is high; anything else is a strobe
                    # receive D/A words (rf_path.c: VUT1V / VUT2V / TRAPV): DPSTB low around one word, and only on a board whose
                    # bus model judges that word (rfrig.RfBus / test_m_tx.TxBus: `rx_dac_word`)
                    rx_word = name == "DPSTB" and d == 0 and getattr(getattr(b, "rfbus", None), "rx_dac_word", None) is not None
                    # product v22: MICBS (IC111 channel 4) held while the transmitter is ARMED in a voice mode - DMSTB low around one
                    # word, only on a board that opted in (rx_micbs_ok) and whose bus model judges that word (test_m_tx.TxBus: channel 4 only)
                    rx_word = rx_word or (name == "DMSTB" and d == 0 and getattr(b, "rx_micbs_ok", False))
                    if d != 1 and not rx_word: b.violation("%s driven (%s) outside the tx group" % (name, d))
                else: b.tx_seen.add(name)
        if self.driven(4, 12) == 0: b.violation("ESTA (P4_12) driven LOW: a tuner start asks for carrier")
        for bit in (0, 1):                                              # EEPROM bus: RIIC0 function only, never bit-banged here
            if self.driven(1, bit) in (0, 1): b.violation("P1_%d (EEPROM I2C) driven as GPIO" % bit)
        pw, ps = self.out("PWRS"), self.out("PSVS")
        if ps == "alt" or (ps == 1 and pw != 1): b.violation("PSVS (P7_3) driven high without PWRS")
        if pw == "alt": b.violation("PWRS pin switched to an alternate function")
        if pw == 1 and not b.pwrs_on:
            bad = ["%s=%s" % (PIN_NAME.get(p, "P%d_%d" % p), self.driven(*p)) for p in PWRS_NEEDS if self.driven(*p) != IDLE_LEVEL[p]
                   and not (p in ((1, 2), (1, 3), (1, 4), (1, 5)) and self.driven(*p) == "alt")]
            if bad: b.violation("PWRS raised without the stock idle state: %s" % ", ".join(bad))
            if not b.wdt.running(): b.violation("PWRS raised while the watchdog is not running")
            b.pwrs_on = True; b.pwrs_cycles += 1; b.event("PWRS on")
        elif pw != 1 and b.pwrs_on:
            b.pwrs_on = False; b.event("PWRS off")


class DWdt(ub.Wdt):
    """adds interval-timer mode (WT/IT = 0): overflow sets IOVF (WTCSR bit 7) and counting continues, no reset;
    any clock select is allowed there. Watchdog mode keeps the stock rules of the base model."""
    DIV = (1, 64, 128, 256, 512, 1024, 4096, 16384)
    def __init__(self, board):
        ub.Wdt.__init__(self, board); self.next = None; self.iovf = 0; self.intervals = 0
    def _sync(self):
        if self.next is None: return
        per = 256 * self.DIV[self.csr & 7] / ub.P0_HZ
        while self.b.t() >= self.next: self.iovf = 0x80; self.intervals += 1; self.next += per
    def tick(self):
        if self.running() and not (self.csr & 0x40): self._sync(); return False
        return ub.Wdt.tick(self)
    def read(self, a, size):
        if a == 0xFCFE0000: self._sync(); return self.csr | self.iovf
        return ub.Wdt.read(self, a, size)
    def write(self, a, size, v):
        key, val = (v >> 8) & 0xFF, v & 0xFF
        if a == 0xFCFE0000 and key == 0xA5 and not (val & 0x40):
            if self.b.pwrs_on: self.b.violation("watchdog switched to interval mode while PWRS is on")
            self._sync()
            if not (val & 0x80): self.iovf = 0
            was = self.running() and not (self.csr & 0x40)
            self.csr = val & 0x7F
            if val & 0x20:
                if not was: self.next = self.b.t() + (256 - self.cnt) * self.DIV[val & 7] / ub.P0_HZ
            else: self.next = None
            return
        if a == 0xFCFE0000 and key == 0xA5: self.next = None; self.iovf = 0
        ub.Wdt.write(self, a, size, v)


class Intc:
    """IRQ0..7 pin interrupts as far as a polling driver sees them: ICR1 sense bits, IRQRR edge latches
    (cleared by writing 0 after the bit was read as 1). A pin reaches its IRQ only in the IRQ function."""
    LO, HI = 0xFCFEF800, 0xFCFEF806
    ROUTE = {0: (8, 2, 5), 4: (7, 12, 8)}
    def __init__(self, board):
        self.b = board; self.icr0 = 0; self.icr1 = 0; self.rr = 0; self.seen = 0; self.lvl = {0: 1, 4: 0}; self.pollers = []
    def pin(self, n, level):
        old = self.lvl.get(n, level); self.lvl[n] = level
        r = self.ROUTE.get(n)
        if r is None or self.b.gpio.fn(r[0], r[1]) != r[2]: return
        sense = self.icr1 >> (2 * n) & 3
        if (sense == 1 and old and not level) or (sense == 2 and not old and level) or (sense == 3 and old != level): self.rr |= 1 << n
    def read(self, a, size):
        for p in self.pollers: p()
        if a == 0xFCFEF802: return self.icr1
        if a == 0xFCFEF804:
            v = self.rr
            for n in range(8):
                if (self.icr1 >> (2 * n) & 3) == 0 and n in self.lvl and not self.lvl[n]: v |= 1 << n
            self.seen |= v; return v
        return self.icr0
    def write(self, a, size, v):
        if size != 2: self.b.violation("INTC %08x written with size %d" % (a, size))
        if a == 0xFCFEF802: self.icr1 = v & 0xFFFF
        elif a == 0xFCFEF804: self.rr &= v | ~self.seen; self.seen &= self.rr
        elif a == 0xFCFEF800: self.icr0 = v & 0xFFFF


class DCpg:
    """CPG: plain storage (as the QEMU machine), STBCR reset value 0xFF = every module stopped, so the
    firmware has to enable what it uses; the frequency registers must not be written"""
    LO, HI = 0xFCFE0010, 0xFCFE0480

    def __init__(self, board, frqcr=0x1035):
        self.b = board
        self.r = {0xFCFE0010: frqcr, 0xFCFE0014: 0x0001}
        self.log = []

    def stopped(self, reg, bit): return bool(self.r.get(reg, 0xFF) >> bit & 1)

    def read(self, a, size):
        if a == 0xFCFE0044: return self.r.get(0xFCFE0034, 0xFF)
        if 0xFCFE0420 <= a < 0xFCFE0480: return self.r.get(a, 0xFF)
        return self.r.get(a, 0)

    def write(self, a, size, v):
        self.log.append((a, v))
        if a in (0xFCFE0010, 0xFCFE0014): self.b.violation("CPG frequency register %08x written" % a); return
        self.r[a] = v & (0xFF if a >= 0xFCFE0020 else 0xFFFF)


class DSub(ub.SubCpu):
    """stock sub-CPU model + the one extra request the diagnostic uses (FC 0D 08 FE, raw key ladders);
    in the tx group (board.tx_allowed) the transmit frames are accepted and recorded instead of flagged"""
    def handle(self, f):
        if f == b"\xFC\x0D\x08\xFE":
            self.cmd[0x0D] |= 0x08; self.loop(); return
        if self.b.tx_allowed and (f[0] == 0xFB or f[0] == 0xFC):
            self.tx_frames.append(f)
            if f == b"\xFB\xA1\xA1\xFE": self.mode = 0; self.b.event("sub-CPU mode 0"); return
            if f == b"\xFB\xA4\xA4\xFE" or f == b"\xFB\xA3\xA3\xFE": return ub.SubCpu.handle(self, f)
            if f[0] == 0xFC:
                off, data, i = f[1], bytearray(), 2
                while i < len(f) - 1:
                    if f[i] == 0xFF: data.append(0xF0 | f[i + 1] & 0x0F); i += 2
                    else: data.append(f[i]); i += 1
                while len(self.cmd) < 0x20: self.cmd.append(0)
                for k, x in enumerate(data):
                    if off + k < len(self.cmd): self.cmd[off + k] = x
                self.tx_eval(); self.loop(); return
        return ub.SubCpu.handle(self, f)

    def tx_eval(self):
        """TXS rises only with ALL of: mode 0, 0x0D bit 0, a frequency, 0x0B bit 0, cmd+0x1A, SCTXS high (inventory section 4)"""
        c = self.cmd
        on = (self.mode == 0 and c[0x0D] & 1 and any(c[6:0x0B]) and c[0x0B] & 1 and len(c) > 0x1A and c[0x1A] and self.b.gpio.level(4, 9) == 1)
        if on != self.txs:
            self.txs = bool(on); self.b.event("sub-CPU TXS %d" % on)
            if on and not self.b.tx_allowed: self.b.violation("sub-CPU TXS high outside the tx group")


class DBoard(ub.Board):
    def __init__(self, sub_dead=False, frqcr=0x1035):
        ub.Board.__init__(self, sub_dead=sub_dead)
        self.tx_allowed = False; self.tx_seen = set(); self.pwrs_cycles = 0
        self.subflash_allowed = False
        self.gpio = DGpio(self)
        self.cpg = DCpg(self, frqcr)
        self.sub = DSub(self, sub_dead); self.sub.tx_frames = []; self.sub.txs = False
        self.ext = {}                       # (port, bit) -> callable() -> 0/1: pins driven by attached devices
        self.pin_hooks = []                 # called after every port write
        self.extra = []                     # (lo, hi, model)
        self.wdt_required = True
        self.wdt = DWdt(self)
        self.intc = Intc(self)
        # main-CPU peripherals and the devices behind them (emu/diag/models, written from the QEMU device sources)
        self.riic = [m_riic.Riic(self, ch) for ch in range(3)]
        self.eeproms = [self.riic[0].attach(m_i2c.Eeprom24(self, addr=0x50 + i, content=bytes((i * 16 + k) & 0xFF for k in range(256)))) for i in range(4)]
        self.rtc = self.riic[1].attach(m_i2c.Rtc(self))
        self.bq = self.riic[1].attach(m_i2c.Bq25703a(self))
        self.maxdet = self.riic[1].attach(m_i2c.Max14656(self))
        self.kx = self.riic[2].attach(m_i2c.Kx123(self))
        self.adc = m_adc.Adc(self); self.adc.an[7] = 890          # BTVIN: 8.0 V pack
        self.ostm0 = m_tim.Ostm(self, 0)
        self.mtu = m_tim.Mtu2(self)
        self.intc.pollers += [self.rtc.poll, self.kx.poll]
        for ch in range(3): self.add(self.riic[ch].base, self.riic[ch].base + 0x44, self.riic[ch])
        self.add(m_adc.Adc.BASE, m_adc.Adc.BASE + m_adc.Adc.SIZE, self.adc)
        self.add(0xFCFEC000, 0xFCFEC024, self.ostm0)
        self.ostm1 = m_tim.Ostm(self, 1); self.add(0xFCFEC400, 0xFCFEC424, self.ostm1)
        self.add(m_tim.Mtu2.BASE, m_tim.Mtu2.BASE + m_tim.Mtu2.SIZE, self.mtu)
        self.pwm = self.add(m_tim.Pwm.BASE, m_tim.Pwm.BASE + m_tim.Pwm.SIZE, m_tim.Pwm(self))     # 20261220v78: REFV reference trim (PWM1G)
        self.add(Intc.LO, Intc.HI, self.intc)
        self.scif2 = m_scif.ScifUart(self, 2); self.gps = m_gps.Gps(self, self.scif2)
        self.scif4 = m_scif.ScifUart(self, 4); self.bt = m_bt.Bt(self, self.scif4)
        self.rspi1 = m_rspi.Rspi(self, 1); self.wlan = self.rspi1.attach(m_wl.Cc3120(self))
        for u in (self.scif2, self.scif4): self.add(u.base, u.base + 0x30, u)
        self.add(self.rspi1.base, self.rspi1.base + 0x24, self.rspi1)
        for dev in (self.gps, self.bt, self.wlan):
            self.pin_hooks.append(dev.poll)
        for p_ in ((2, 5),): self.ext[p_] = (lambda p_=p_: self.wlan.ext_level(*p_))
        for p_ in ((5, 8), (5, 6)): self.ext[p_] = (lambda p_=p_: self.bt.ext_level(*p_))
        # sense pins as on a radio on DC with a battery pack and USB plugged (QEMU defaults otherwise)
        self.pins = {(7, 8): 0, (5, 9): 0, (9, 0): 1, (9, 1): 1, (4, 12): 1, (0, 4): 0, (1, 6): 1, (4, 13): 1, (5, 1): 1, (5, 5): 1}
        self.ext[(7, 12)] = lambda: 1 if self.kx.drdy() else 0
        self.ext[(8, 2)] = lambda: self.rtc.irq_n()

    # interface for emu/diag/models
    def t(self): return self.cycles() / CPU_HZ
    def cpg_stopped(self, reg, bit): return self.cpg.stopped(reg, bit)
    def irq_pin(self, n, level): self.intc.pin(n, 1 if level else 0)

    def add(self, lo, hi, model):
        self.extra.append((lo, hi, model)); return model

    def external(self, n, bit):
        f = self.ext.get((n, bit))
        if f is not None:
            v = f()
            if v is not None: return v
        if (n, bit) in self.pins: return self.pins[(n, bit)]
        return ub.Board.external(self, n, bit)

    fast_p4 = None                              # set by the DSP / FPGA rig: its replay of the port writes

    def pins_changed(self):
        ub.Board.pins_changed(self)
        if hasattr(self.sub, "tx_eval") and self.sub.mode == 0: self.sub.tx_eval()
        for h in self.pin_hooks: h()

    def attach(self, m):
        self.machine = m
        self._cyc = lambda: m.cycles
        self.gpio.pwrk = lambda: m.pwrk(m.t()) & 1
        g = self.gpio
        def gw(a, size, v):
            # Bit-banged serial data on P4_0 / P4_3 (RBT_CK / RBT_DI as port outputs: passive serial or a boot stream from
            # RAM, millions of writes): only those two output levels change, so the pin policy (which never names them) and
            # the other pin hooks have nothing to look at. Register image and write log are kept as on the long way.
            if a == 0xFCFE3110 and size == 4 and self.fast_p4 and (v >> 16) & 0xFFFF and not (v >> 16) & 0xFFF6 \
                    and not (g.get("PM", 4) | g.get("PMC", 4)) & 9:
                mk = (v >> 16) & 0xFFFF
                nv = (g.get("P", 4) & ~mk) | (v & mk)
                g.r[("P", 4)] = nv; m.io[0xFCFE3010] = nv
                m.io_writes.append(("diag", a, size, v))
                self.fast_p4()
                return
            k = (a - ub.GP) & 0xFF00
            before = m.led()
            if k in (0x3100, 0x3800, 0x3900) and size == 4:
                pa = a - {0x3100: 0x100, 0x3800: 0x500, 0x3900: 0x500}[k]
                mk = (v >> 16) & 0xFFFF
                m.io[pa] = (m.io.get(pa, 0xFFFF if k == 0x3800 else 0) & ~mk) | (v & mk)
            else: m.io[a] = v
            m.io_writes.append(("diag", a, size, v))
            if m.led() != before: m.led_log.append((round(m.t(), 4), int(m.led())))
            g.write(a, size, v)
        m.add_mmio(ub.Gpio.LO, ub.Gpio.HI - ub.Gpio.LO, g.read, gw)
        cw = self.cpg.write
        def cpgw(a, size, v):                       # the USB model reads STBCR7 from the machine's register image
            m.io[a] = v; cw(a, size, v)
        self.cpg.write = cpgw
        for lo, hi, mod in [(0xFCFE0000, 0xFCFE0006, self.wdt), (ub.Vdc5.LO, ub.Vdc5.HI, self.vdc5), (ub.Scif3.LO, ub.Scif3.HI, self.scif3),
                            (DCpg.LO, DCpg.HI, self.cpg)] + self.extra:
            m.add_mmio(lo, hi - lo, mod.read, mod.write)
        return self


class DMachine(Machine):
    """svcemu.Machine without the boot chain: exceptions go to the image's own vector table"""
    vbar = LOADA + 0x20

    def _inject(self):
        kind, pc, addr = self.pending_exc
        self.pending_exc = None
        uc = self.uc
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        thumb = bool(cpsr & 0x20)
        self.exc_log.append((kind, pc, addr))
        if kind == "undef": mode, vec, lr = 0x1B, 0x04, pc + (2 if thumb else 4)
        elif kind == "svc": mode, vec, lr = 0x13, 0x08, pc
        elif kind in ("pabt", "bkpt"): mode, vec, lr = 0x17, 0x0C, pc + 4; self.fault_addr = addr; self.fault_status = 0x05
        elif kind == "dabt": mode, vec, lr = 0x17, 0x10, pc + 8; self.fault_addr = addr; self.fault_status = 0x05
        else: self.violation("unhandled exception %s at %08x" % (kind, pc)); self._stop = True; return
        uc.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F & ~0x0600FC00) | mode | 0x80 | (0x100 if mode == 0x17 else 0))
        uc.reg_write(UC_ARM_REG_SPSR, cpsr)
        uc.reg_write(UC_ARM_REG_LR, lr)
        self.pc = self.vbar + vec

    def _irq_poll(self):
        cpsr = self.uc.reg_read(UC_ARM_REG_CPSR)
        if not (cpsr & 0x80) and self.phase == "diag" and self.cycles > 0: self.violation("IRQ unmasked (the diagnostic image runs with interrupts masked)")

    def call(self, fn, *args, max_seconds=60):
        """Machine.call() with one more rule for this image: a call that does not return is a violation
        (returns None as well). The registers restored afterwards go over a context that moved on - e.g. the
        image's fault handler took over - and the test must not go on as if nothing happened (test_subdiag
        call_thumb). The callee runs in ITS instruction set (ARM; Thumb for an odd address)."""
        uc = self.uc
        # The time base is not re-entrant (ccnt_state / last_cyc are read-modify-write; the image polls with IRQs masked, so
        # on the radio nothing enters it twice). A run stopped between ccnt_read() and the store of last_cyc would resume with
        # its older count after the callee stored a newer one: ms_now() jumps 2^32 cycles = 11.18 s (test rig_call_clock).
        # The paused code first leaves those functions, instruction by instruction. 20261216: also an exception mode - the product
        # firmware takes its 1 kHz tick IRQ (OSTM0) with the main loop anywhere, also inside ms_now(); a run stopped at the IRQ
        # vector or in the handler has the interrupted ms_now() underneath (PC not in the spans: seen as a +11.18 s UTC error in
        # fw-digi servo). So: back in the interrupted mode and out of the spans first (and the callee never runs on the IRQ stack).
        # (an exception mode that does not end - a fault handler's loop - within 200 000 instructions is left as it was before)
        spans = self._time_spans()
        def in_exc(): return (uc.reg_read(UC_ARM_REG_CPSR) & 0x1F) in (0x11, 0x12, 0x17, 0x1B)
        def in_span(): return any(lo <= self.pc < hi for lo, hi in spans)
        for _ in range(8 if spans else 0):
            if in_exc():
                if self.run(until=lambda: not in_exc(), chunk=1, max_insns=200000) != "until": break
            elif in_span(): self.run(until=lambda: in_exc() or not in_span(), chunk=1, max_seconds=max_seconds)
            else: break
        # 20261219v07: the VFP / NEON registers d0-d31 + FPSCR are kept too (as svcemu.Machine.call): the paused code may be in the
        # middle of float code (softfp: live values in d0-d31, e.g. the DVB-S receiver or the H.264 decoder) and a callee that uses
        # VFP would clobber them (fw-datv had its own wrapper; it saved them BEFORE the run-out above, i.e. at another point)
        regs = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR] + \
            [UC_ARM_REG_D0 + i for i in range(32)] + [UC_ARM_REG_FPSCR]      # (save[13] = SP, save[15] = CPSR below)
        save = [uc.reg_read(r) for r in regs]; pc = self.pc
        ret = 0x209E0000
        uc.mem_write(ret, struct.pack("<I", 0xEAFFFFFE))          # b .  (ARM: the return address is even)
        addr = fn if isinstance(fn, int) else self.syms[fn] | (1 if fn in getattr(self, "thumb", ()) else 0)   # (20261225: a Thumb-2 function by name)
        uc.reg_write(UC_ARM_REG_CPSR, (save[15] & ~0x0600FC20) | (0x20 if addr & 1 else 0))     # T and IT bits: the callee's
        for i, a in enumerate(args): uc.reg_write(UC_ARM_REG_R0 + i, a & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_LR, ret)
        uc.reg_write(UC_ARM_REG_SP, save[13] - 0x400)
        self.pc = addr & ~1
        r = self.run(until=lambda: self.pc == ret, max_seconds=max_seconds, chunk=2000)
        out = uc.reg_read(UC_ARM_REG_R0)
        if r != "until":
            self.violation("call(%s) did not return: %s, exceptions %s" % (fn if isinstance(fn, str) else "%08x" % fn, r,
                                                                         [(k, "%08x" % p) for k, p, a in getattr(self, "exc_log", [])[-2:]]))
        for rg, v in zip(regs, save): uc.reg_write(rg, v)
        self.pc = pc
        return out if r == "until" else None

    def _time_spans(self):
        """[start, end) of the image's non-re-entrant time-base functions (end = the next symbol)"""
        if getattr(self, "_tspans", None) is None:
            addrs = sorted(set(self.syms.values()))
            sp = []
            # 20261219 (product firmware): also the command / stream ring code - a host call made while the CPU was stopped inside
            # o705_ring_put (the application's own command) ran a second ring_put inside the first: the command was lost (fw-ui
            # freq_txcolour, fw-state lazy failed or passed with the code layout)
            for n in ("ms_now", "ccnt_read", "ccnt_ret", "o705_ring_put", "o705_ring_get", "app_cmd", "api_cmd", "api_stream_get"):
                if n in self.syms:
                    lo = self.syms[n]; hi = next((x for x in addrs if x > lo), lo + 0x40)
                    sp.append((lo, hi))
            self._tspans = sp
        return self._tspans

    def _wr(self, base):
        inner = Machine._wr(self, base)
        def f(uc, off, size, val, ud):
            a = base + off
            if 0x3FEFA000 <= a < 0x3FEFB000 or any(b <= a < b + s for b, s, r, w in self.mmio) or 0xFCF00000 <= a < 0xFD000000:
                return inner(uc, off, size, val, ud)
            self.violation("write to unmodelled peripheral %08x = %x" % (a, val))
        return f


def load_image():
    img = open(FWM, "rb").read()
    hdr = fwmpack.check(img)
    return img, hdr


class Session:
    """boot the image as the bootloader would, attach the USB host, run to the main loop"""
    def __init__(self, flags=3, card="fat", sub_dead=False, pwrk=None, unmapped=(), setup=None, frqcr=0x1035, boot=True, connect=True, flash=None, cpsr=0x1D3, fine=False, ostm_time=False, r1=0):
        img, hdr = load_image()
        self.hdr = hdr
        if flash is None:
            p = os.path.join(ROOT, "inputs", "dump1.bin")
            flash = bytearray(open(p, "rb").read()) if os.path.exists(p) else bytearray(b"\xff" * 0x1000000)
            flash[0x100000:0x100000 + len(img)] = img
        self.syms = svcemu.load_syms(os.path.join(BUILD, "diag.sym"))
        if card == "fat":
            import testlib
            self.card = SDCard(testlib.mk_sd({}, size_mb=64))
        elif card is None: self.card = SDCard(bytearray(512), present=False)
        else: self.card = card
        msyms = dict(self.syms)
        if ostm_time: msyms.pop("ccnt_ret")         # no time hook: the firmware's own OSTM1 time base is what runs (time moves per chunk)
        m = self.m = DMachine(bytes(flash), self.card, msyms, usb=False, unmapped=unmapped, pwrk=pwrk or (lambda t: 1), ui=False)
        tp = os.path.join(BUILD, "fw.thumb")                  # 20261225: the product image's Thumb-2 functions (main/firmware/Makefile: readelf, odd st_value)
        m.thumb = set(open(tp).read().split()) if os.path.exists(tp) else set()   # (nm's fw.sym has their even address: call() sets the T bit for these)
        m.usb = usbmodel.attach(m)
        m.phase = "diag"
        b = self.board = DBoard(sub_dead=sub_dead, frqcr=frqcr)
        self.extra_setups = []
        for name in ("dsprig", "rfrig", "m_audio_rig"):            # model sets of the dsp and rf/tx groups (own files)
            if os.path.exists(os.path.join(HERE, name + ".py")) and getattr(setup, "__module__", "") != name:
                mod = __import__(name); mod.setup(self); self.extra_setups.append(mod)
        if setup: setup(self)                       # attach more models before the address map is frozen
        b.attach(m)
        payload = img[256:256 + hdr["length"]]
        m.uc.mem_write(hdr["load"], payload)
        m.uc.reg_write(UC_ARM_REG_CPSR, cpsr)
        m.uc.reg_write(UC_ARM_REG_R0, flags)
        m.uc.reg_write(UC_ARM_REG_R1, r1)
        m.uc.reg_write(UC_ARM_REG_SP, 0x20004F00)   # the bootloader's stack: must not be relied on
        m.pc = hdr["entry"]
        base = m.run
        m.cyc_per_insn = CYC_PER_INSN       # instruction time: svcemu.Machine counts what ran (until v85: chunk x 8 at every until-check here)
        self.wdt_reset_at = None
        def run(until=None, **kw):
            first = [True]
            def u():
                if not first[0]:
                    if b.wdt.tick() and not self.wdt_reset_at:
                        self.wdt_reset_at = m.t(); return True
                first[0] = False
                return until() if until else False
            return base(until=u, **kw)
        m.run = run
        if fine or ostm_time: __import__('dsprig').fine_time(self)
        self.h = None
        self.out = ""
        if boot: self.boot()
        if boot and connect: self.connect()

    def u32(self, name): return struct.unpack("<I", self.m.mem(self.syms[name], 4))[0]

    def boot(self, max_seconds=600):
        r = self.m.run(until=lambda: self.u32("main_loop_running") == 1, max_seconds=max_seconds, chunk=20000)
        if r != "until": raise RuntimeError("image did not reach its main loop: %s %s\n%s" % (r, self.m.violations[:5], self.ram_log()[-1500:]))

    def connect(self):
        self.h = Host(self.m)
        self.h.enumerate(); self.h.open()
        self.out += self.until("diag> ")

    def ram_log(self):
        s = self.syms
        raw = self.m.mem(s["ring"], 0x8000); w = self.u32("ring_w"); n = self.u32("ring_n")
        if n < 0x8000: return raw[:w].decode(errors="replace")
        return (raw[w:] + raw[:w]).decode(errors="replace")

    def until(self, token, insns=400_000_000, chunk=2000):
        t = self.h.read_until(token.encode() if isinstance(token, str) else token, insns).decode(errors="replace") if chunk == 1000 else self._until(token, insns, chunk)
        return t

    def _until(self, token, insns, chunk):
        h = self.h; tok = token.encode() if isinstance(token, str) else token
        def c():
            while h.poll_in(): pass
            return tok in h.rxbuf
        if not h.pump(c, insns, chunk=chunk):
            raise UsbError("no %r; console tail %r; violations %s; wdt %s" % (token, bytes(h.rxbuf[-400:]), self.m.violations[-3:], self.wdt_reset_at))
        i = h.rxbuf.index(tok) + len(tok)
        out = bytes(h.rxbuf[:i]).decode(errors="replace"); del h.rxbuf[:i]
        return out

    def cmd(self, line, insns=2_000_000_000, keys=None):
        """type a console line, return everything up to the =DONE marker"""
        self.h.write(line.encode() + b"\r")
        if keys:
            t = self._until(keys[0], insns, 2000); self.h.write(keys[1]); self.out += t
        else: t = ""
        t += self._until("=DONE", insns, 2000)
        self._until("diag> ", 20_000_000, 2000)
        self.out += t
        return t

    # ---- SD card swap (0.5): card-detect level + latches as SDHI / QEMU sdhi.c give them; a card that was
    # just inserted answers nothing but the identification commands until it has been selected (CMD7)
    def _sd_hook(self):
        h = self.m.sdhi
        if getattr(h, "_swap_hook", False): return
        orig = h.command
        def command(c):
            card = h.card; idx = c & 0x3F
            if getattr(card, "fresh", False):
                if idx == 7: card.fresh = False
                elif idx not in (0, 8, 55, 41, 2, 3, 9):
                    h.cmdlog.append(("CMD%d (card not initialised)" % idx, 0)); card.acmd = False; h.info2 |= 0x40; return
            orig(c)
        h.command = command; h._swap_hook = True

    def sd_remove(self):
        from svcemu import SDCard
        self._sd_hook(); h = self.m.sdhi
        h.card = SDCard(bytearray(512), present=False); h.rd = h.wr = None
        h.info1 = (h.info1 & ~0x20) | 0x08                      # CD low, removal latched (INFO3)

    def sd_insert(self, card):
        self._sd_hook(); h = self.m.sdhi
        card.present = True; card.fresh = True; card.acmd = False; card.ready_polls = 2
        h.card = card; self.card = card; h.rd = h.wr = None
        h.info1 |= 0x20 | 0x10                                  # CD high, insertion latched (INFO4)

    def sd_glitch(self):
        """the card lost its state without any card-detect change (brown-out, contact bounce): it needs a new identification"""
        self._sd_hook(); c = self.m.sdhi.card; c.fresh = True; c.ready_polls = 2; self.m.sdhi.rd = self.m.sdhi.wr = None

    def run_for(self, seconds):
        t_end = self.m.t() + seconds
        def c():
            if self.h:
                while self.h.poll_in(): pass
            return self.m.t() >= t_end
        self.m.run(until=c, chunk=2000, max_seconds=600)

    @staticmethod
    def results(text):
        """{name: (status, message)} from result lines `[nn] name STAT message (N ms)`"""
        out = {}
        for mt in re.finditer(r"\[(\d\d)\] (\S+)\s+(PASS|FAIL|SKIP|WARN)\s+(.*?)(?: \(\d+ ms\))?\r?\n", text):
            out[mt.group(2)] = (mt.group(3), mt.group(4))
        return out

    def run_test(self, name, **kw):
        t = self.cmd("run " + name, **kw)
        return self.results(t).get(name, (None, t[-300:]))

    def problems(self):
        """conditions every test session must meet at the end"""
        m, b, bad = self.m, self.board, []
        if m.violations: bad.append("violations: %s" % m.violations[:4])
        if m.erased or m.programmed: bad.append("flash erase/program commands issued")
        if any(c not in (0x9F, 0x05, 0x03) for c, a, n, ph in m.frames): bad.append("flash command other than 9F/05: %s" % sorted(set(c for c, a, n, ph in m.frames)))
        if b.pwrs_on: bad.append("PWRS left on")
        if b.wdt.running(): bad.append("watchdog left running")
        if b.wdt.fired or self.wdt_reset_at: bad.append("watchdog fired")
        if not b.tx_allowed and b.sub.txs: bad.append("sub-CPU TXS high")
        return bad
