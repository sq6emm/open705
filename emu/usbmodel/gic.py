"""Minimal GIC (PL390, RZ/A1H: distributor 0xE8201000, CPU interface 0xE8202000) for the one
interrupt the bootloader ever enables: USBI0 (id 73), used only as a break-in while uploaded
code runs. Anything else being enabled is a violation."""
GICD, GICC = 0xE8201000, 0xE8202000


class Gic:
    def __init__(self, m, usb):
        self.m, self.usb = m, usb
        self.r = {}
        self.enabled = set()
        self.active = False
        self.acks = self.eois = self.injected = 0

    def read(self, a, size):
        if a == GICC + 0x0C:
            if self.pending(): self.active = True; self.acks += 1; return 73
            return 1023
        return self.r.get(a, 0)

    def write(self, a, size, v):
        if GICD + 0x100 <= a < GICD + 0x180:
            n = (a - GICD - 0x100) // 4
            for b in range(32):
                if v >> b & 1:
                    self.enabled.add(32 * n + b)
                    if 32 * n + b != 73: self.m.violation("GIC: interrupt %d enabled (only USBI0 = 73 is allowed)" % (32 * n + b))
            return
        if GICD + 0x180 <= a < GICD + 0x200:
            n = (a - GICD - 0x180) // 4
            for b in range(32):
                if v >> b & 1: self.enabled.discard(32 * n + b)
            return
        if a == GICC + 0x10:
            if v == 73: self.active = False; self.eois += 1
            return
        if size == 1:
            w = self.r.get(a & ~3, 0); sh = 8 * (a & 3)
            self.r[a & ~3] = (w & ~(0xFF << sh)) | (v & 0xFF) << sh
        else:
            self.r[a] = v

    def pending(self):
        prio = (self.r.get(GICD + 0x448, 0) >> 8) & 0xFF
        return (not self.active and 73 in self.enabled and self.usb.irq() and self.r.get(GICD, 0) & 1 and self.r.get(GICC, 0) & 1
                and prio < self.r.get(GICC + 4, 0))


def attach(m, usb):
    g = Gic(m, usb)
    m.add_mmio(GICD, 0x2000, g.read, g.write)
    return g
