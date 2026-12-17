"""GIC (PL390 on the RZ/A1H: distributor 0xE8201000, CPU interface 0xE8202000) for the PRODUCT firmware's one interrupt:
OSTM0 TINT, GIC ID 134 (main/firmware/rtcore/tick.c, TX_BUILD=1, milestone M2). Edge semantics: every TINT the OSTM model counts
(models/timers.Ostm.tints) sets the pending latch once; ICCIAR read = acknowledge (active), ICCEOIR write = end.
Any other ID enabled is a violation. Delivery: install() replaces the rig's DMachine._irq_poll for the session's machine:
between two execution chunks, with CPSR.I clear and an interrupt pending, the core enters IRQ mode at VBAR + 0x18 exactly as
an ARMv7-A core does (LR_irq = next instruction + 4, SPSR_irq = CPSR, I set)."""
import types
from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_SPSR, UC_ARM_REG_LR

GICD, GICC = 0xE8201000, 0xE8202000
ID = 134


class FwGic:
    RANGES = ((GICD, GICD + 0x1000), (GICC, GICC + 0x100))

    def __init__(self, m, board):
        self.m, self.b = m, board
        self.r = {}; self.enabled = set(); self.active = False; self.latched = False
        self.seen = 0; self.acks = self.eois = self.injected = 0; self.max_late = 0

    def _sync(self):
        o = self.b.ostm0
        n = o.tints() if o.running else self.seen
        if n != self.seen:
            if n > self.seen: self.latched = True
            self.seen = n

    def read(self, a, size):
        if a == GICC + 0x0C:
            self._sync()
            if self.pending(): self.active = True; self.latched = False; self.acks += 1; return ID
            return 1023
        return self.r.get(a & ~3, 0) >> (8 * (a & 3) if size == 1 else 0) & (0xFF if size == 1 else 0xFFFFFFFF)

    def write(self, a, size, v):
        if GICD + 0x100 <= a < GICD + 0x180:
            n = (a - GICD - 0x100) // 4
            for bit in range(32):
                if v >> bit & 1:
                    self.enabled.add(32 * n + bit)
                    if 32 * n + bit != ID: self.m.violation("GIC: interrupt %d enabled (the product enables only OSTM0 = 134)" % (32 * n + bit))
            return
        if GICD + 0x180 <= a < GICD + 0x200:
            n = (a - GICD - 0x180) // 4
            for bit in range(32):
                if v >> bit & 1: self.enabled.discard(32 * n + bit)
            return
        if a == GICC + 0x10:
            if v & 0x3FF == ID: self.active = False; self.eois += 1
            return
        if size == 1:
            w = self.r.get(a & ~3, 0); sh = 8 * (a & 3)
            self.r[a & ~3] = (w & ~(0xFF << sh)) | (v & 0xFF) << sh
        else:
            self.r[a] = v

    def pending(self):
        self._sync()
        return (self.latched and not self.active and ID in self.enabled and self.r.get(GICD, 0) & 1 and self.r.get(GICC, 0) & 1)


def install(s):
    """call from a session's setup: the model in front of the rig's USB-only GIC, delivery on the machine"""
    m, b = s.m, s.board
    g = FwGic(m, b)
    for lo, hi in FwGic.RANGES: m.mmio.insert(0, (lo, hi - lo, g.read, g.write))
    m.gic = g; b.fwgic = g

    def _irq_poll(self):
        if self.pending_exc is not None: return
        uc = self.uc
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        if (cpsr & 0x80) or not g.pending(): return
        uc.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F & ~0x0600FC20) | 0x12 | 0x80)
        uc.reg_write(UC_ARM_REG_SPSR, cpsr)
        uc.reg_write(UC_ARM_REG_LR, self.pc + 4)
        g.injected += 1
        self.pc = self.vbar + 0x18
    m._irq_poll = types.MethodType(_irq_poll, m)
    m.irq_on_ccnt = 384000                  # (svcemu ccnt hook: in fine-grained runs a tick held back by a chunk that has run >= 1 ms of virtual time is taken at that counter read)
    return g
