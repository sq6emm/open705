#!/usr/bin/env python3
"""open705 framed-API reference client (milestone M4, docs/API.md 14; firmware side main/firmware/rtcore/extport.c).

Framing: 0x7E | o705_hdr (u16 len, u16 type, u32 seq) + payload | CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, not reflected,
no xor-out) over header + payload, little-endian | 0x7E; inside a frame 0x7E and 0x7D are sent as 0x7D, byte ^ 0x20.
The first byte of a session picks the protocol: 0x7E = this API, 0xFE = CI-V.

Library:   Deframer().feed(bytes) -> [message bytes]; frame(type, payload, seq) -> bytes; Client(transport).call(type, payload)
CLI (run it in Docker, never on the build host):
    o705client.py --tcp 192.0.2.10:50705 hello | caps | state | meter | lease [ttl_ms] | freq <hz> | mode <name> [fil] | ping
    o705client.py --dev /dev/ttyACM1 ...
A `freq` / `mode` takes the lease first (LEASE ctrl 1, 3000 ms) and gives it back after."""
import os, select, socket, struct, sys, time

HDR = struct.Struct("<HHI")
HELLO, CAPS_GET, LEASE, PING = 0x0001, 0x0002, 0x0003, 0x0004
SET_FREQ, SET_MODE = 0x0101, 0x0102
TX_ARM, PTT, TX_HEARTBEAT, TX_ABORT = 0x0301, 0x0302, 0x0303, 0x0304
SETTINGS_GET, SETTINGS_PUT = 0x0504, 0x0505
ACK, EV_HELLO, EV_CAPS, EV_METER, EV_STATE, EV_TX_STATE = 0x8000, 0x8001, 0x8002, 0x8020, 0x8021, 0x8022
ST_NAME = ["OK", "EINVAL", "EUNKNOWN", "EVERSION", "ERANGE", "ESTATE", "EBUSY", "ENOLEASE", "EDENIED", "EIO", "ETIMEOUT", "ENOSPC", "ENOTIMPL"]
MODES = dict(LSB=0, USB=1, AM=2, CW=3, RTTY=4, FM=5, WFM=6, CWR=7, RTTYR=8, DV=9, LSBD=10, USBD=11, AMD=12, FMD=13)
API_VERSION = 0x0007


def crc16(data, c=0xFFFF):
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def msg(ty, payload=b"", seq=1):
    return HDR.pack(8 + len(payload), ty, seq) + bytes(payload)


def frame_raw(m):
    body = m + struct.pack("<H", crc16(m))
    out = bytearray(b"\x7e")
    for b in body:
        if b in (0x7E, 0x7D): out += bytes([0x7D, b ^ 0x20])
        else: out.append(b)
    out.append(0x7E)
    return bytes(out)


def frame(ty, payload=b"", seq=1): return frame_raw(msg(ty, payload, seq))


class Deframer:
    def __init__(self):
        self.buf = bytearray(); self.inf = False; self.esc = False; self.bad = 0
    def feed(self, data):
        out = []
        for b in data:
            if b == 0x7E:
                if self.inf and self.buf:
                    if len(self.buf) >= 10 and crc16(self.buf[:-2]) == (self.buf[-2] | self.buf[-1] << 8): out.append(bytes(self.buf[:-2]))
                    else: self.bad += 1
                self.buf = bytearray(); self.inf = True; self.esc = False
                continue
            if not self.inf: continue
            if b == 0x7D: self.esc = True; continue
            if self.esc: b ^= 0x20; self.esc = False
            self.buf.append(b)
        return out


def parse(m):
    ln, ty, seq = HDR.unpack_from(m)
    return ty, seq, bytes(m[8:ln])


def hello(ver=API_VERSION, role=2, build=b"o705client"): return struct.pack("<HH", ver, role) + build.ljust(32, b"\0")[:32]
def lease(ctrl=1, ttl=3000): return struct.pack("<BBHI", ctrl, 0, 0, ttl)
def set_freq(hz, vfo=0): return struct.pack("<B3xI", vfo, hz)
def set_mode(m, fil=2): return struct.pack("<BB2x", m, fil)
def ptt(on, hb=500, src=0): return struct.pack("<BBH", on, src, hb)
def tx_arm(lo, hi, pct, mode): return struct.pack("<IIBBBB", lo, hi, pct, mode, 0, 0)


class Client:
    """transport: object with write(bytes) and read(timeout_s) -> bytes"""
    def __init__(self, t):
        self.t = t; self.d = Deframer(); self.seq = 0; self.events = []
    def send(self, ty, payload=b""):
        self.seq += 1
        self.t.write(frame(ty, payload, self.seq))
        return self.seq
    def pump(self, timeout=0.05):
        for m in self.d.feed(self.t.read(timeout)): self.events.append(parse(m))
    def call(self, ty, payload=b"", timeout=3.0):
        n0 = len(self.events); seq = self.send(ty, payload); t_end = time.time() + timeout
        while time.time() < t_end:
            self.pump()
            for i, (et, es, ep) in enumerate(self.events[n0:]):
                if et == ACK and struct.unpack_from("<I", ep)[0] == seq:
                    a = struct.unpack_from("<IHH", ep)
                    return a[1], a[2], [e for e in self.events[n0:] if e[0] != ACK]
        return None, None, []


class TcpT:
    def __init__(self, hostport):
        h, p = hostport.rsplit(":", 1); self.s = socket.create_connection((h, int(p)), timeout=5)
    def write(self, b): self.s.sendall(b)
    def read(self, timeout):
        r, _, _ = select.select([self.s], [], [], timeout)
        return self.s.recv(4096) if r else b""


class DevT:
    def __init__(self, path):
        import termios, tty
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd); a = termios.tcgetattr(self.fd); a[2] |= termios.HUPCL; termios.tcsetattr(self.fd, termios.TCSANOW, a)
    def write(self, b): os.write(self.fd, b)
    def read(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        return os.read(self.fd, 4096) if r else b""


def main(argv):
    if len(argv) < 3 or argv[0] not in ("--tcp", "--dev"):
        print(__doc__); return 2
    c = Client(TcpT(argv[1]) if argv[0] == "--tcp" else DevT(argv[1]))
    cmd, args = argv[2], argv[3:]
    st, d, ev = c.call(HELLO, hello())
    print("HELLO:", ST_NAME[st] if st is not None else "no answer", [e[2][4:36].split(b"\0")[0].decode(errors="replace") for e in ev if e[0] == EV_HELLO])
    def show(name, r):
        st, d, ev = r; print("%s: %s detail %s" % (name, ST_NAME[st] if st is not None and st < len(ST_NAME) else st, d)); return st
    if cmd == "caps":
        st, d, ev = c.call(CAPS_GET)
        for e in ev:
            if e[0] == EV_CAPS: lo, hi, fl, ver, ns, _ = struct.unpack("<IIIHBB", e[2]); print("caps: rx %d..%d Hz flags %04x api %d.%d" % (lo, hi, fl, ver >> 8, ver & 255))
    elif cmd in ("state", "meter"):
        t_end = time.time() + 2.0
        while time.time() < t_end: c.pump()
        for e in c.events:
            if e[0] == EV_STATE and cmd == "state": print("state: rx %d band %d mode %d vfo %d hz %d flags %04x filter %d why %d" % struct.unpack_from("<BBBBIHBB", e[2]))
            if e[0] == EV_METER and cmd == "meter": print("meter: s_raw %d dbm_x10 %d po %d swr %d alc %d id %d vd %d vin %d iin %d thml %d" % struct.unpack("<HhHHHHHHHh", e[2]))
    elif cmd == "ping": show("PING", c.call(PING))
    elif cmd == "lease": show("LEASE", c.call(LEASE, lease(1, int(args[0]) if args else 3000)))
    elif cmd in ("freq", "mode"):
        if show("LEASE", c.call(LEASE, lease(1, 3000))) == 0:
            if cmd == "freq": show("SET_FREQ", c.call(SET_FREQ, set_freq(int(args[0]))))
            else: show("SET_MODE", c.call(SET_MODE, set_mode(MODES[args[0].upper()], int(args[1]) if len(args) > 1 else 2)))
            show("LEASE off", c.call(LEASE, lease(0, 0)))
    else:
        print("unknown command", cmd); return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
