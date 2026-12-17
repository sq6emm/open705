"""Helpers of the product-firmware suites (emu/fw): the in-chip API rings seen from outside the image.

The rig talks to the RT-core through the image's SECOND ring pair (main/firmware/api/api.c api_aux_cmd / api_aux_ev: same checks, ACKs
come back there, no broadcast events), so the application keeps its own pair to itself. Ring layout (o705api.h struct
o705_ring): magic, n_slots, slot_size, flags, head, tail, drops, rsv, then n_slots slots of slot_size bytes; head / tail count
messages for ever, slot = counter % n_slots."""
import struct

HDR = struct.Struct("<HHI")
MAGIC = 0x474E5252

# message IDs / status codes (main/firmware/api/o705api.h)
HELLO, CAPS_GET, LEASE, PING = 0x0001, 0x0002, 0x0003, 0x0004
SET_FREQ, SET_MODE, SET_PBT, SET_AGC, SET_NB, SET_NR, SET_ATT, SET_PREAMP, SET_SQL, SET_AF, SET_RF, SET_MUTE = \
    0x0101, 0x0102, 0x0103, 0x0104, 0x0105, 0x0106, 0x0107, 0x0108, 0x0109, 0x010A, 0x010B, 0x010C
RX_START, RX_STOP = 0x0110, 0x0111
STREAM_OPEN, STREAM_CLOSE = 0x0201, 0x0202
TX_ARM, PTT, TX_HEARTBEAT, TX_ABORT = 0x0301, 0x0302, 0x0303, 0x0304
LCD_FLIP, BACKLIGHT, LED, BEEP = 0x0401, 0x0402, 0x0403, 0x0404
POWER_OFF, REBOOT_BL, TIME_SET, SETTINGS_GET, SETTINGS_PUT, SETTINGS_EXPORT, SETTINGS_IMPORT, SUB_UPDATE = \
    0x0501, 0x0502, 0x0503, 0x0504, 0x0505, 0x0506, 0x0507, 0x0508
ACK, EV_HELLO, EV_CAPS, EV_KEY, EV_STATE, EV_METER, EV_FAULT, EV_SETTING, EV_BOOT = \
    0x8000, 0x8001, 0x8002, 0x8010, 0x8021, 0x8020, 0x8023, 0x8027, 0x8028
PAYLOAD = {HELLO: 36, CAPS_GET: 0, LEASE: 8, PING: 0, SET_FREQ: 8, SET_MODE: 4, SET_PBT: 4, SET_AGC: 4, SET_NB: 4, SET_NR: 4,
           SET_ATT: 4, SET_PREAMP: 4, SET_SQL: 4, SET_AF: 4, SET_RF: 4, SET_MUTE: 4, RX_START: 0, RX_STOP: 0, STREAM_OPEN: 8,
           STREAM_CLOSE: 4, TX_ARM: 12, PTT: 4, TX_HEARTBEAT: 0, TX_ABORT: 0, LCD_FLIP: 8, BACKLIGHT: 4, LED: 4, BEEP: 4,
           POWER_OFF: 0, REBOOT_BL: 0, TIME_SET: 8, SETTINGS_GET: 120, SETTINGS_PUT: 120, SETTINGS_EXPORT: 64,
           SETTINGS_IMPORT: 64, SUB_UPDATE: 4}
OK, EINVAL, EUNKNOWN, EVERSION, ERANGE, ESTATE, EBUSY, ENOLEASE, EDENIED, EIO, ETIMEOUT, ENOSPC, ENOTIMPL = range(13)
ST_NAME = ["OK", "EINVAL", "EUNKNOWN", "EVERSION", "ERANGE", "ESTATE", "EBUSY", "ENOLEASE", "EDENIED", "EIO", "ETIMEOUT", "ENOSPC", "ENOTIMPL"]
TXR_BAN = 1
# o705_state.rx
RX_NOT_STARTED, RX_STARTING, RX_RUNNING, RX_HELD, RX_UNLOCKED, RX_FAILED = range(6)
MODE = dict(LSB=0, USB=1, AM=2, CW=3, RTTY=4, FM=5, WFM=6, CWR=7, RTTYR=8, DV=9)


class Ring:
    def __init__(self, s, addr): self.s, self.a = s, addr
    def hdr(self): return struct.unpack("<8I", self.s.m.mem(self.a, 32))
    def ok(self):
        mg, n, sz, fl, h, t, dr, rs = self.hdr()
        return mg == MAGIC and n and sz
    def counts(self):
        mg, n, sz, fl, h, t, dr, rs = self.hdr(); return dict(n=n, size=sz, head=h, tail=t, drops=dr)
    def set_counts(self, head, tail):
        self.s.m.uc.mem_write(self.a + 16, struct.pack("<II", head & 0xFFFFFFFF, tail & 0xFFFFFFFF))
    def put(self, raw):
        """producer: one slot (raw bytes, the header's len field as given); False = full"""
        mg, n, sz, fl, h, t, dr, rs = self.hdr()
        if (h - t) & 0xFFFFFFFF >= n: return False
        self.s.m.uc.mem_write(self.a + 32 + (h % n) * sz, bytes(raw[:sz]))
        self.s.m.uc.mem_write(self.a + 16, struct.pack("<I", (h + 1) & 0xFFFFFFFF))
        return True
    def get(self):
        """consumer: (type, seq, payload) or None"""
        mg, n, sz, fl, h, t, dr, rs = self.hdr()
        if h == t: return None
        raw = self.s.m.mem(self.a + 32 + (t % n) * sz, sz)
        ln, ty, seq = HDR.unpack_from(raw)
        self.s.m.uc.mem_write(self.a + 20, struct.pack("<I", (t + 1) & 0xFFFFFFFF))
        return ty, seq, bytes(raw[8:ln])


class Port:
    """the image's aux ring pair: commands in, ACKs + answers out"""
    def __init__(self, s):
        self.s = s
        self.cmd = Ring(s, s.syms["api_aux_cmd"]); self.ev = Ring(s, s.syms["api_aux_ev"])
        self.seq = 1000; self.events = []

    def raw(self, raw):
        while not self.cmd.put(raw): self.s.run_for(0.01); self.drain()
    def send(self, ty, payload=b"", seq=None):
        if seq is None: self.seq += 1; seq = self.seq
        self.raw(HDR.pack(8 + len(payload), ty, seq) + payload)
        return seq
    def drain(self):
        while True:
            e = self.ev.get()
            if e is None: return
            self.events.append(e)
    def acks(self): return [(struct.unpack_from("<IHH", p)) for ty, seq, p in self.events if ty == ACK]
    def ack_of(self, seq):
        for ty, sq, p in self.events:
            if ty == ACK:
                a = struct.unpack_from("<IHH", p)
                if a[0] == seq: return a
        return None
    def call(self, ty, payload=b"", t=0.05, limit=5.0):
        """send one command, run until its ACK: (status, detail, [answers that came with it])"""
        n0 = len(self.events)
        seq = self.send(ty, payload)
        t_end = self.s.m.t() + limit
        while True:
            self.s.run_for(t); self.drain()
            a = self.ack_of(seq)
            if a: return a[1], a[2], [e for e in self.events[n0:] if e[0] != ACK]
            if self.s.m.t() > t_end: return None, None, []


def u8(v): return struct.pack("<B3x", v)
def freq(hz, vfo=0): return struct.pack("<B3xI", vfo, hz)
def mode(m, fil): return struct.pack("<BB2x", m, fil)
def hello(ver=0x0002, role=0, build=b"test"): return struct.pack("<HH", ver, role) + build.ljust(32, b"\0")
def setting(kv): return kv.encode().ljust(120, b"\0")[:120]
STATE = struct.Struct("<BBBBIHBB")
METER = struct.Struct("<HhHHHHHHHh")


def app_model(s):
    """main/firmware/app/home.c app_m: the application's view (its own ring pair)"""
    a = s.syms["app_m"]
    return a
