"""Host-side (main CPU) end of the main<->sub link at pin level, plus an independent Python
implementation of the sub update protocol (reference for the C module subprog/).

Pin-level behaviour copied from the stock main firmware 1.40:
  tx()       FUN_2006b350: wait SCACK high (20 x 10 us), SCTRG low, wait SCACK low (20 x 10 us),
             clock the bytes out, SCTXD high, SCTRG high.
  rx_byte()  FUN_2006b4e8: wait SCRXD low (20 x 10 us), SCTXD low, 50 us, clock one byte in with
             RE (MOSI = the SCTXD pin level = 0), wait SCRXD high, SCTXD high.
  rx_frame() application path (FUN_20120c20): as rx_byte but clocks until FE.
"""
from stm32l0 import SubMcu

BYTE_NS = 4000          # 2 Mbit/s


class HostLink:
    def __init__(self, sub: SubMcu):
        self.sub = sub
        sub.ext[('C', 13)] = 1      # SCTRG idle high
        sub.ext[('B', 5)] = 1       # SCTXD idle high (GPIO)
        sub.ext[('B', 3)] = 1       # SCSCK idle high
        sub.ext.setdefault(('B', 6), 0)   # SCTXS low
        sub._pins_changed()
        self.extra_rx_clocks = 1    # SCIF keeps clocking while RE is set
        self.log = []

    def us(self, n):
        self.sub.run(n * 1000)

    def ack(self):
        return self.sub.wire('B', 7)

    def rxd(self):
        return self.sub.wire('B', 4)

    def tx(self, data, tries_high=20, tries_low=20):
        s = self.sub
        for _ in range(tries_high):
            self.us(10)
            if self.ack():
                break
        else:
            return 'ACK_HIGH'
        s.set_pin('C', 13, 0)
        for _ in range(tries_low):
            self.us(10)
            if not self.ack():
                break
        else:
            s.set_pin('C', 13, 1)
            return 'ACK_LOW'
        for b in data:
            if b != 0xFF:
                s.set_pin('B', 5, 0)            # the data bits move the MOSI pin
            s.spi_xfer(b)
            s.set_pin('B', 5, 1)
            self.us(BYTE_NS // 1000)
        s.set_pin('B', 5, 1)
        s.set_pin('C', 13, 1)
        self.log.append(('tx', bytes(data)))
        return None

    def rx_byte(self, tries=20):
        s = self.sub
        for _ in range(tries):
            self.us(10)
            if not self.rxd():
                break
        else:
            return None
        s.set_pin('B', 5, 0)
        self.us(50)
        b = s.spi_xfer(0x00)
        self.us(BYTE_NS // 1000)
        for _ in range(self.extra_rx_clocks):
            s.spi_xfer(0x00)
            self.us(BYTE_NS // 1000)
        for _ in range(20):
            if self.rxd():
                break
            self.us(10)
        s.set_pin('B', 5, 1)
        self.log.append(('rx', b))
        return b

    def rx_wait(self, timeout_ms):
        t = 0
        while t < timeout_ms * 1000:
            b = self.rx_byte()
            if b is not None:
                return b
            t += 200
        return None

    def rx_frame(self, wait_us=3000, maxlen=0x80):
        """application report: returns the raw bytes up to and including FE, or None"""
        s = self.sub
        t = 0
        while self.rxd():
            if t >= wait_us:
                return None
            self.us(10)
            t += 10
        s.set_pin('B', 5, 0)
        self.us(50)
        raw = bytearray()
        while len(raw) < maxlen:
            b = s.spi_xfer(0x00)
            self.us(BYTE_NS // 1000)
            raw.append(b)
            if b == 0xFE:
                break
        for _ in range(self.extra_rx_clocks):
            s.spi_xfer(0x00)
            self.us(BYTE_NS // 1000)
        for _ in range(20):
            if self.rxd():
                break
            self.us(10)
        s.set_pin('B', 5, 1)
        self.us(20)
        self.log.append(('rxf', bytes(raw)))
        return bytes(raw)

    def reset_pulse(self, ms=10):
        """SCRES as the stock FUN_2006c2bc drives it: low 10 ms, release, 10 ms"""
        self.sub.nrst(0)
        self.sub.run(ms * 1000000)
        self.sub.nrst(1)
        self.sub.run(ms * 1000000)


# ---------------------------------------------------------------------- frames of the application
def app_frame(kind, payload):
    out = bytearray([kind])
    for x in payload:
        if x >= 0xFB:
            out += bytes([0xFF, x & 0x0F])
        else:
            out.append(x)
    out.append(0xFE)
    return bytes(out)


def app_unframe(raw):
    """-> (kind, payload bytes) of the first FC/FD frame in raw, or None"""
    i = 0
    while i < len(raw) and raw[i] not in (0xFC, 0xFD):
        i += 1
    if i >= len(raw):
        return None
    kind, out, esc = raw[i], bytearray(), False
    for b in raw[i + 1:]:
        if b == 0xFE:
            return kind, bytes(out)
        if esc:
            out.append(0xF0 | (b & 0x0F))
            esc = False
        elif b == 0xFF:
            esc = True
        else:
            out.append(b)
    return None


# ---------------------------------------------------------------------- update protocol (reference)
class Cipher:
    """FUN_2006af60 / FUN_2006af70 (main) = boot block 0x0800059C = stub 0x200002D4"""
    def __init__(self, key):
        self.prev = (key ^ 0x55) & 0xFF
        self.ctr = 0x4B

    def enc(self, data):
        out = bytearray()
        for p in data:
            out.append(((self.prev + self.ctr) & 0xFF) ^ p)
            self.prev = p
            self.ctr = (self.ctr + 1) & 0xFF
        return bytes(out)


def stub_frame(cmd, payload):
    """FUN_2006b01c / b0e8 / b158: FE FE cmd <escaped payload> FD (plain, before the cipher)"""
    out = bytearray([0xFE, 0xFE, cmd])
    for x in payload:
        if x >= 0xFA:
            out += bytes([0xFF, x & 0x0F])
        else:
            out.append(x)
    out.append(0xFD)
    return bytes(out)


KEY_BY_STRING = {b'P-SCAN ON': 0x63, b'CTCSS AGC': 0x1E, b'MSK TRAIN': 0x28}


def key_for_image(image64k):
    off = int.from_bytes(image64k[0x1FFC:0x1FFE], 'little')
    return KEY_BY_STRING.get(bytes(image64k[off:off + 9]), 0x0A)


class PyUpdater:
    """Step-by-step update, every step individually callable so tests can cut anywhere."""
    def __init__(self, link: HostLink):
        self.l = link
        self.c = None

    def send(self, data):
        for b in data:
            e = self.l.tx([b])
            if e:
                return e
        return None

    def enter(self, send_a2=True, timeout_ms=5000):
        """FB A2 A2 FE, then 'ICOM4075S' every 300 ms until 0x55"""
        if send_a2:
            self.l.tx(b'\xFB\xA2\xA2\xFE')
        t = 0
        while t < timeout_ms:
            if self.l.rx_wait(1) == 0x55:
                return True
            self.send(b'ICOM4075S')
            if self.l.rx_wait(300) == 0x55:
                return True
            t += 300
        return False

    def handshake(self, key, version=b'0.00-000'):
        l = self.l
        if self.send([0]) or l.rx_wait(500) != 0x00:
            return 'sync'
        if self.send([0x55]) or l.rx_wait(500) != 0xAA:
            return 'sync55'
        self.send([key])
        if l.rx_wait(500) != 0xAA:
            return 'key'
        self.c = Cipher(key)
        self.send(version)
        if l.rx_wait(500) != 0xAA:
            return 'version'
        return None

    def upload_stub(self, stub, timeout_ms=5000):
        l = self.l
        n = len(stub)
        self.send([n >> 8, n & 0xFF])
        if l.rx_wait(500) != n >> 8 or l.rx_wait(500) != (n & 0xFF):
            return 'length'
        self.send(self.c.enc(stub))
        if l.rx_wait(timeout_ms) != 0xAA:
            return 'stub'
        return None

    def cmd(self, cmd, payload, timeout_ms=2000, answer=True):
        self.send(self.c.enc(stub_frame(cmd, payload)))
        return self.l.rx_wait(timeout_ms) if answer else None

    def program(self, addr, data):
        return self.cmd(0, bytes([addr >> 16 & 0xFF, addr >> 8 & 0xFF, addr & 0xFF]) + bytes(data))

    def checksum(self, total):
        return self.cmd(1, bytes([total >> 8 & 0xFF, total & 0xFF]))

    def finish(self):
        self.cmd(0x0F, b'\x00', answer=False)
        self.l.us(500)

    def full(self, image64k, stub, key=None, lo=0x2000, hi=0x10000, on_block=None):
        """stock sequence without the boot-block compare (command 8) and without boot-block writes"""
        if not self.enter():
            return 'enter'
        e = self.handshake(key if key is not None else key_for_image(image64k))
        if e:
            return e
        e = self.upload_stub(stub)
        if e:
            return e
        for a in range(lo, hi, 0x100):
            blk = image64k[a:a + 0x100]
            if on_block and on_block(a):
                return 'cut'
            if not any(blk):
                continue
            if self.program(a, blk) != 0xFB:
                return 'program %04x' % a
        if self.checksum(sum(image64k) & 0xFFFF) != 0xFB:
            return 'checksum'
        self.finish()
        return None
