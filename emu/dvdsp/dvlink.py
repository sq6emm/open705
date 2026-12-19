"""DV-DSP link (docs/DVDSP.md section 4): the simulator process of our C5517 program and a reference implementation of
the main-CPU side of the protocol, used by emu/dvdsp/test_dvdsp_sim.py (the program alone) and by the board model of
the firmware suites (emu/fw/test_fw_dvdsp.py: the firmware's own rtcore/dvdsp.c is the CPU side there).

    DvSim(image)           one build/dvdsp/dvsim process = one reset release with `image` in the FPGA's DV boot buffer
    Host(sim, bitrate)     frames, CRC, REQ / RDY handshakes, DSP_PD abort; times in seconds since the reset release
"""
import atexit, os, struct, subprocess

HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
DVSIM = os.environ.get("DVSIM") or os.path.join(ROOT, "build", "dvdsp", "dvsim")
DVAPP = os.path.join(ROOT, "build", "dvdsp", "dvapp.bin")
FWIMG = os.path.join(ROOT, "main", "firmware", "images", "O705DV13.BIN")
SOF, SYNC2, SKIP = 0xA5, 0x5A, 6           # replies: (stale bytes) A5 5A type seq len ... (program 1.3)
HELLO, ECHO, BUSY, TIME, SLEEP, CLOCK, ERR = 1, 2, 3, 4, 5, 6, 0x7F
MAXPAY = 4096

_procs = []
def _kill():
    for p in _procs:
        try: p.kill()
        except Exception: pass
atexit.register(_kill)


def crc16(b, c=0xFFFF):
    for x in b:
        c ^= x << 8
        for _ in range(8): c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def frame(ty, seq, payload=b""):
    body = bytes([ty, seq & 0xFF, len(payload) & 0xFF, len(payload) >> 8]) + bytes(payload)
    c = crc16(body)
    return bytes([SOF]) + body + bytes([c & 0xFF, c >> 8])


class DvSim:
    """our program on the C55x model; the line protocol of dsp-dv/sim/dvsim.c"""
    def __init__(self, image, latency=True):
        if isinstance(image, (bytes, bytearray)):
            path = os.path.join(ROOT, "build", "dvdsp", "boot_%d.bin" % os.getpid())
            open(path, "wb").write(bytes(image)); image = path
        env = dict(os.environ)
        if not latency: env["DVSIM_NOLATENCY"] = "1"
        self.p = subprocess.Popen([DVSIM, image], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env)
        _procs.append(self.p)
        w = self.p.stdout.readline().split()
        self.booted = bool(w) and w[0] == "boot"
        self.boot_ms = float(w[2]) if self.booted else None
        self.boot_bytes = int(w[3]) if self.booted and len(w) > 3 else 0
        self.t = 0.0; self.req = 0; self.rdy = 0
    def _io(self, line):
        self.p.stdin.write(line + "\n"); self.p.stdin.flush()
        return self.p.stdout.readline().split()
    def _ns(self, t):
        self.t = max(self.t, t); return "%d" % int(self.t * 1e9)
    def xfer(self, t, v):
        r = self._io("X %02x %s" % (v & 0xFF, self._ns(t))); self.req, self.rdy = int(r[1]), int(r[2]); return int(r[0], 16)
    def query(self, t):
        r = self._io("Q %s" % self._ns(t)); self.req, self.rdy = int(r[0]), int(r[1]); return self.req, self.rdy
    def pd(self, t, level):
        r = self._io("P %d %s" % (level, self._ns(t))); self.req, self.rdy = int(r[0]), int(r[1]); return self.req, self.rdy
    def stats(self):
        r = self._io("S"); d = dict(zip(r[0::2], r[1::2]))
        for k in list(d):
            try: d[k] = float(d[k]) if "." in d[k] else int(d[k], 16) if k == "pc" else int(d[k])
            except ValueError: pass
        return d
    def close(self):
        try: self.p.kill(); self.p.wait()
        except Exception: pass


class LinkError(Exception):
    pass


class Host:
    """the CPU side: wait RDY, send the request in one burst, wait REQ, clock 5 header bytes, then len + 2 more"""
    def __init__(self, sim, bitrate=8e6, gap_bits=1.0, poll=2e-6):
        self.s, self.bit = sim, 1.0 / bitrate
        self.byte = (8 + gap_bits) * self.bit
        self.poll = poll; self.t = sim.t; self.seq = 0
        self.bytes = 0; self.busy_s = 0.0
    def _x(self, v):
        self.t += self.byte; self.bytes += 1; self.busy_s += self.byte
        return self.s.xfer(self.t, v)
    def wait(self, what, level=1, limit=2.0):
        t_end = self.t + limit
        while True:
            req, rdy = self.s.query(self.t)
            if (req if what == "req" else rdy) == level: return True
            if self.t > t_end: return False
            self.t += self.poll
    def send(self, raw):
        if not self.wait("rdy"): raise LinkError("RDY never high (DSP not in its command loop)")
        for b in raw: self._x(b)
    def recv(self, limit=2.0):
        if not self.wait("req", 1, limit): raise LinkError("no reply (REQ stays low)")
        # sync A5 5A after at most SKIP stale bytes (the McSPI slave sends each byte one word late: docs/DVDSP.md 4a)
        prev, seen = None, []
        while True:
            b = self._x(0xFF); seen.append(b)
            if prev == SOF and b == SYNC2: break
            prev = b
            if len(seen) > SKIP + 2: raise LinkError("no A5 5A in %s" % bytes(seen).hex())
        self.skipped = len(seen) - 2
        h = bytes([SOF]) + bytes(self._x(0xFF) for _ in range(4))
        n = h[3] | h[4] << 8
        if n > MAXPAY: raise LinkError("reply length %d" % n)
        rest = bytes(self._x(0xFF) for _ in range(n + 2))
        body = h[1:] + rest[:n]
        c = rest[n] | rest[n + 1] << 8
        if crc16(body) != c: raise LinkError("reply CRC %04x, computed %04x" % (c, crc16(body)))
        return h[1], h[2], rest[:n]
    def call(self, ty, payload=b"", limit=2.0, raw=None):
        self.seq = (self.seq + 1) & 0xFF
        self.send(raw if raw is not None else frame(ty, self.seq, payload))
        rt, rs, rp = self.recv(limit)
        if rs != self.seq: raise LinkError("reply sequence %d, sent %d" % (rs, self.seq))
        return rt, rp
    def abort(self, hold=20e-6):
        self.s.pd(self.t, 1); self.t += hold; self.s.pd(self.t, 0)


def hello_fields(p):
    v = p[:24].split(b"\0")[0].decode()
    maxpay, clk = struct.unpack_from("<HH", p, 24)
    ticks, = struct.unpack_from("<I", p, 28)
    ok, = struct.unpack_from("<I", p, 32)
    ecrc, eoth = struct.unpack_from("<HH", p, 36)
    return dict(version=v, maxpay=maxpay, clock=clk, ticks=ticks, frames=ok, crc_errors=ecrc, other_errors=eoth)
