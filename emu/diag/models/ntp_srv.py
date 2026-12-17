"""NTP server model behind the WLAN model (models/cc3120_net.py) for emu/diag/test_m_ntp.py.

    srv = NtpServer(w, board, base=unix_seconds_at_board_time_0)
    w.udp_servers[("192.168.1.1", 123)] = srv

The server's clock is  base + offset + board.t() * (1 + ppm * 1e-6)  (ppm: the server runs fast against the
radio's tick = the radio's tick is slow by that much). A request takes `d1` seconds to reach the server and
the answer `d2` seconds back; the answer is put into the asking socket's receive queue by a delayed hook of
the WLAN model, so the radio sees a real round trip. `mode` selects what the server does wrong:
  good | silent | origin (origin timestamp not the request's transmit timestamp) | kod (stratum 0 + kiss
  code in the reference id) | li3 (leap indicator 3, unsynchronised) | mode5 (broadcast mode instead of 4) |
  source (the answer comes from another address) | short (40 bytes) | zero (transmit timestamp 0)
`drop` = number of requests left unanswered before `mode` applies. Every request is kept in `reqs`
as (board time, bytes)."""
import struct

NTP_UNIX = 2208988800


class NtpServer:
    def __init__(self, w, board, base, offset=0.0, ppm=0.0, stratum=2, d1=0.020, d2=0.020, refid=b"GPS\0",
                 root_delay=0.010, root_disp=0.005):
        self.w, self.b, self.base, self.offset, self.ppm = w, board, base, offset, ppm
        self.stratum, self.d1, self.d2, self.refid = stratum, d1, d2, refid
        self.root_delay, self.root_disp = root_delay, root_disp
        self.mode, self.kiss, self.drop, self.reqs, self.other = "good", b"RATE", 0, [], ("192.168.1.9", 123)
        self.answered = 0

    def now(self, t=None):
        """the server's UTC (unix seconds, float) at board time t"""
        t = self.b.t() if t is None else t
        return self.base + self.offset + t * (1.0 + self.ppm * 1e-6)

    @staticmethod
    def ts(unix):
        """unix seconds -> 8 bytes NTP timestamp (seconds wrap into the next era as on the wire)"""
        sec = int(unix // 1)
        frac = int((unix - sec) * 4294967296.0) & 0xFFFFFFFF
        return struct.pack(">II", (sec + NTP_UNIX) & 0xFFFFFFFF, frac)

    def reply(self, req, t_rx):
        t2 = self.now(t_rx)
        t3 = self.now(t_rx + 0.0002)
        li, vn, mode, stratum, refid = 0, (req[0] >> 3) & 7 if req else 4, 4, self.stratum, self.refid
        org = req[40:48] if len(req) >= 48 else bytes(8)
        m = self.mode
        if m == "origin": org = bytes(8 - len(b"spoof")) + b"spoof"
        elif m == "kod": stratum, refid = 0, (self.kiss + b"\0\0\0\0")[:4]
        elif m == "li3": li = 3
        elif m == "mode5": mode = 5
        p = struct.pack(">BBbbII4s", li << 6 | vn << 3 | mode, stratum, 6, -20, int(self.root_delay * 65536), int(self.root_disp * 65536), refid)
        p += self.ts(t2 - 16.0) + org + self.ts(t2) + (bytes(8) if m == "zero" else self.ts(t3))
        return p[:40] if m == "short" else p

    def __call__(self, data, src):
        t = self.b.t()
        self.reqs.append((t, bytes(data)))
        if self.drop > 0:
            self.drop -= 1
            return None
        if self.mode == "silent":
            return None
        socks = [k for k in self.w.socks.values() if k.type == 2]
        if not socks:
            return None
        k = socks[-1]                               # the socket that sent this datagram (the client has one)
        dst = [key for key, f in self.w.udp_servers.items() if f is self]
        frm = self.other if self.mode == "source" else (dst[0] if dst else ("192.168.1.1", 123))
        pkt = self.reply(bytes(data), t + self.d1)
        self.answered += 1

        def deliver(k=k, pkt=pkt, frm=frm):
            if k in self.w.socks.values():
                k.dgrams.append((pkt, frm))
            return False
        self.w.delayed.append((t + self.d1 + self.d2, 0, b"", deliver))
        self.w.delayed.sort(key=lambda d: d[0])
        return None
