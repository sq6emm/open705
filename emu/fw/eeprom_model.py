"""The radio's settings EEPROM for the product-firmware suites: two GT24C1024 (1 Mbit each) on RIIC0 (docs/EEPROM_PRODUCT_SETTINGS.md
1.1, 4.1; datasheet rev. C9): IC705 answers 0x50 / 0x51 (A16 = 0 / 1), IC706 0x52 / 0x53; 0x54..0x57 belong to nothing (NACK).

  - 2-byte memory address (big-endian) after the device byte; reads run on through the whole 64 KiB half, writes wrap INSIDE
    their 256-byte page ("the byte address wraps inside the page", datasheet 5.9.2);
  - a write cycle starts at the STOP of a write that carried data and takes TWR = 5 ms: meanwhile the chip NACKs its address
    (ACK polling);
  - content: ICOM's area a deterministic pseudo-random image (ICOM's data, calibration, chip-ID ...), the open705 blocks S / V
    (memory 0xF400..0xFBFF of each chip; 20261216v04: S alone, 2 KiB) 0xFF unless given.

THE RULE this model enforces: `outside()` lists every byte that differs from the start content OUTSIDE the settings block S
(devices 0x51 / 0x53, memory 0xF400..0xFBFF since 20261216v04) - a test fails if that list is not empty. Every write transaction is recorded in
`txn` (device, first address, byte count, the address of each byte) and judged: a write to another device, a write that is not
one whole aligned 256-byte page, a write that wraps inside its page - all are `violations` (each one a test failure)."""
import random

S_LO, S_HI = 0xF400, 0xFC00                 # block S on each chip (memory addresses; 20261216v04: 2 KiB, it took the old block V)
TWR = 0.005


def default_image(seed=705):
    """4 halves of 64 KiB: ICOM's area random, S erased (0xFF)"""
    r = random.Random(seed)
    halves = []
    for dev in range(4):
        h = bytearray(r.randrange(256) for _ in range(0x10000))
        if dev in (1, 3): h[S_LO:S_HI] = b"\xff" * (S_HI - S_LO)
        halves.append(h)
    return halves


class Half:
    """one I2C address = one 64 KiB half of a chip; the chip's write-busy time is shared by both halves"""
    def __init__(self, chip, addr, mem):
        self.chip, self.addr, self.mem = chip, addr, mem
        self.cur = 0; self.have = 0; self.data = []; self.reading = False
    @property
    def present(self): return self.chip.ready() and not self.chip.m.dead and self.addr not in self.chip.m.absent
    def start(self, read):
        self.reading = read
        if read: self.chip.m.reads.append((self.addr, self.cur))
        if not read: self.have = 0; self.data = []
    def write(self, v):
        if self.have < 2:
            self.cur = (self.cur | v) if self.have else v << 8; self.have += 1
            if self.have == 2: self.page0 = self.cur
            return True
        self.data.append((self.cur, v))
        self.cur = (self.cur & ~0xFF) | ((self.cur + 1) & 0xFF)       # wraps inside the page
        return True
    def read(self):
        v = self.mem[self.cur]; self.cur = (self.cur + 1) & 0xFFFF
        return v
    def stop(self):
        if not self.reading and self.data:
            self.chip.commit(self, self.data)
        self.data = []; self.have = 0 if not self.reading else self.have


class Chip:
    def __init__(self, model, base): self.m, self.base, self.busy_until = model, base, -1.0
    def ready(self): return self.m.b.t() >= self.busy_until
    def commit(self, half, data):
        m = self.m
        addrs = [a for a, v in data]
        rec = dict(t=round(m.b.t(), 4), dev=half.addr, first=addrs[0], n=len(data))
        m.txn.append(rec)
        if half.addr not in (0x51, 0x53): m.violations.append("write to device 0x%02x (only 0x51 / 0x53 may be written): %s" % (half.addr, rec))
        if len(data) != 256 or addrs[0] & 0xFF or len(set(addrs)) != 256: m.violations.append("write is not one whole aligned 256-byte page: %s" % rec)
        if not all(S_LO <= a < S_HI for a in addrs): m.violations.append("write outside block S (0xF400..0xFBFF): %s" % rec)
        if m.cut_after is not None and len(m.txn) > m.cut_after:     # power cut in the middle of this page: half of it, then nothing
            for a, v in data[:128]: half.mem[a] = v ^ 0xA5
            m.dead = True; m.cut_at = rec; return
        for a, v in data: half.mem[a] = v
        if m.corrupt_next: half.mem[addrs[7]] ^= 0x10; m.corrupt_next = False           # a cell that does not take its value
        self.busy_until = m.b.t() + TWR
        m.cycles[(half.addr, addrs[0] & ~0xFF)] = m.cycles.get((half.addr, addrs[0] & ~0xFF), 0) + 1


class Gt24Pair:
    def __init__(self, board, halves=None):
        self.b = board
        self.halves_mem = halves if halves is not None else default_image()
        self.start_img = [bytes(h) for h in self.halves_mem]
        self.chips = [Chip(self, 0), Chip(self, 2)]
        self.devs = [Half(self.chips[i // 2], 0x50 + i, self.halves_mem[i]) for i in range(4)]
        self.txn = []; self.violations = []; self.cycles = {}; self.reads = []
        self.dead = False; self.absent = set(); self.cut_after = None; self.cut_at = None; self.corrupt_next = False

    def attach(self, riic0):
        """replace the rig's simple EEPROM models on RIIC0 (rig.DBoard.eeproms) with this pair"""
        riic0.devs = [d for d in riic0.devs if not (0x50 <= getattr(d, "addr", 0) <= 0x57)]
        for d in self.devs: riic0.attach(d)
        self.b.eeproms = self.devs
        return self

    def mem(self, dev, a, n): return bytes(self.halves_mem[dev - 0x50][a:a + n])
    def put(self, dev, a, data):
        """set content (test set-up, outside the firmware's view): counted as the start content as well"""
        self.halves_mem[dev - 0x50][a:a + len(data)] = data
        self.start_img[dev - 0x50] = bytes(self.halves_mem[dev - 0x50])

    def outside(self):
        """[(device, address, before, now)] of every changed byte outside block S"""
        out = []
        for i in range(4):
            a0, now = self.start_img[i], self.halves_mem[i]
            if a0 == bytes(now): continue
            for a in range(0x10000):
                if a0[a] != now[a] and not (i in (1, 3) and S_LO <= a < S_HI): out.append((0x50 + i, a, a0[a], now[a]))
        return out

    def problems(self):
        bad = list(self.violations)
        o = self.outside()
        if o: bad.append("%d bytes changed OUTSIDE block S, first %s" % (len(o), ["%02x:%04x %02x->%02x" % x for x in o[:4]]))
        return bad
