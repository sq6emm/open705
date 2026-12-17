"""Minimum of the RZ/A1H interrupt controller (QEMU arm_gic, revision 1, 608 IDs) that a program
running with CPU interrupts masked can observe: the pending state of the distributor.

Distributor base 0xE8201000 (rz_a1h.h RZA1H_GIC_DIST_BASE), 32-bit registers:
  +0x000 ICDDCR, +0x004 ICDICTR                        plain / constant
  +0x100 ICDISERn / +0x180 ICDICERn (n = ID / 32)      enable set / clear (stored, nothing is delivered)
  +0x200 ICDISPRn / +0x280 ICDICPRn                    pending: read = pending state of IDs 32n..32n+31
  +0xC00 ICDICFRn (n = ID / 16)                        bit 2k+1 = 1: ID 16n+k is edge-triggered
  everything else in 0xE8201000..0xE8201FFF            plain storage
QEMU facts this follows (qemu-src/hw/intc/arm_gic.c, gic_internal.h):
 * an input line change is recorded whatever ICDDCR / ICDISER say; a rising edge latches "pending"
   only for an edge-configured ID (gic_set_irq_generic, 381-393);
 * pending as read = latch OR (level-configured AND line high) (gic_test_pending, 166-179), so a
   level-configured ID reads pending exactly while its line is high;
 * ICDISPR write 1 sets the latch, ICDICPR write 1 clears it (the line level is not touched);
 * reset: every SPI level-configured, nothing pending, nothing enabled.
The CPU interface (0xE8202000) is not modelled: nothing here ever interrupts the CPU.
The rig's machine already carries a storage-only GIC for the USB break-in interrupt over the whole
block (emu/usbmodel/gic.py, it also judges ICDISER writes); a test that needs the pending state maps
only RANGES of this model in front of it: ICDISPR/ICDICPR 0xE8201200..0xE82012FF and ICDICFR
0xE8201C00..0xE8201CFF. .reads / .writes count the accesses that reached this model."""

NUM = 608


class Gic:
    LO, HI = 0xE8201000, 0xE8202000
    RANGES = ((0xE8201200, 0xE8201300), (0xE8201C00, 0xE8201D00))

    def __init__(self, board, edge_ids=()):
        self.b = board
        self.level = [0] * NUM
        self.latch = [0] * NUM
        self.edge = [0] * NUM
        self.enabled = [0] * NUM
        self.enabled_ever = set()
        self.plain = {}
        self.sources = []               # callables run before a read: lazy device models catch up
        self.reads = self.writes = 0
        for i in edge_ids:
            self.edge[i] = 1

    # ---- device side ----------------------------------------------------------------------
    def set_irq(self, irq, level):
        level = 1 if level else 0
        if self.level[irq] == level:
            return
        self.level[irq] = level
        if level and self.edge[irq]:
            self.latch[irq] = 1

    def pending(self, irq):
        return bool(self.latch[irq] or (not self.edge[irq] and self.level[irq]))

    # ---- registers ------------------------------------------------------------------------
    def read(self, a, size):
        off = a - self.LO
        if size != 4 or off & 3:
            self.b.violation('GIC distributor %08x read with size %d' % (a, size))
            return 0
        self.reads += 1
        for f in self.sources:
            f()
        if off == 0x004:
            return NUM // 32 - 1
        if 0x100 <= off < 0x200:
            base = (off & 0x7C) * 8
            return sum(self.enabled[base + i] << i for i in range(32) if base + i < NUM)
        if 0x200 <= off < 0x300:
            base = (off & 0x7C) * 8
            return sum(1 << i for i in range(32) if base + i < NUM and self.pending(base + i))
        if 0xC00 <= off < 0xD00:
            base = (off - 0xC00) * 4
            return sum(self.edge[base + i] << (2 * i + 1) for i in range(16) if base + i < NUM)
        return self.plain.get(off, 0)

    def write(self, a, size, v):
        off = a - self.LO
        if size != 4 or off & 3:
            self.b.violation('GIC distributor %08x written with size %d' % (a, size))
            return
        self.writes += 1
        for f in self.sources:
            f()
        if 0x100 <= off < 0x300:
            base = (off & 0x7C) * 8
            for i in range(32):
                if not v >> i & 1 or base + i >= NUM:
                    continue
                if off < 0x180:
                    self.enabled[base + i] = 1
                    self.enabled_ever.add(base + i)
                elif off < 0x200:
                    self.enabled[base + i] = 0
                elif off < 0x280:
                    self.latch[base + i] = 1
                else:
                    self.latch[base + i] = 0
        elif 0xC00 <= off < 0xD00:
            base = (off - 0xC00) * 4
            for i in range(16):
                if base + i < NUM and base + i >= 32:
                    self.edge[base + i] = v >> (2 * i + 1) & 1
        else:
            self.plain[off] = v
