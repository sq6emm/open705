"""DV-DSP (IC602, C5517) models for the Unicorn harness of the module m_dvdsp.

  MDv     behavioural model of ICOM's DV program as seen from the main CPU. Every reaction marked [M] was
          MEASURED on ICOM's own program (IC553 region 0 of 705E140.dat) running on the C55x model of the
          project's QEMU machine (transcripts: main/diag/M_DVDSP.md section 6); [G] = guess, named as such there.
  RefDv   ICOM's own program itself: one process of build/m_dvdsp_ref/c55link (emu/diag/m_dvdsp_ref) per
          reset release, fed byte by byte with the harness time. Optional: tests ref_* are skipped without it.

make_setup(kind) gives a rig.Session setup: the dsp rig of dsprig.py with fb.dv replaced, DSP_DEMP (P3_7)
as an input and DSP_PD edges passed on."""
import atexit, os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dsprig
from rig import ROOT

VERSION = bytes([0x16, 0x00]) + b"1.11-000" + b"1.41-000" + bytes(4) + b"\xff"          # [M]
SYNC, ENDP = bytes([0x55, 0x2D, 0x16]), bytes([0x55, 0x55, 0x55])
AMBE_SILENCE = bytes.fromhex("9e8d3288261a3f61e8")
C30 = bytes.fromhex("600000002af8000a0050005000000001")                                 # stock values (dv_dsp.md)
C31 = bytes.fromhex("02780001000300050002")
REFBIN = os.path.join(ROOT, "build", "m_dvdsp_ref", "c55link")


def crc(b):
    c = 0xFFFF
    for x in b:
        c ^= x
        for _ in range(8): c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    return (~c) & 0xFFFF

def scr(b): return bytes(x ^ k for x, k in zip(b, (0x70, 0x4F, 0x93)))

def header(my="N0CALL", sfx="705", ur="CQCQCQ", rpt1="DIRECT", rpt2="DIRECT", f1=0):
    f = lambda s, n: s.encode().ljust(n)[:n]
    return bytes([f1, 0, 0]) + f(rpt2, 8) + f(rpt1, 8) + f(ur, 8) + f(my, 8) + f(sfx, 4)

def frame(t, p=b""): return bytes([len(p) + 2, t]) + bytes(p) + b"\xff"


class _Base(dsprig.DDv):
    """request log + parser shared by both models: self.reqs = [(time, type, payload)]"""
    def _init(self):
        if not hasattr(self, "reqs"): self.reqs = []; self.sent = []; self.frames = []; self.boots = []   # logs survive a reset
        self.mbuf = None; self.pd = 0; self.bytes_in = 0

    def _mosi(self, v):
        self.bytes_in += 1
        if self.mbuf is None:
            if 2 <= v <= 0x2D: self.mbuf = bytearray([v])
            return None
        self.mbuf.append(v)
        if len(self.mbuf) <= self.mbuf[0]: return None
        f, self.mbuf = self.mbuf, None
        if f[-1] != 0xFF: self.b.ev("dv", "bad request frame %s" % f.hex()); return None
        self.reqs.append((self.b.now(), f[1], bytes(f[2:-1])))
        return f[1], bytes(f[2:-1])

    def types(self): return [t for _, t, _ in self.reqs]
    def of(self, t): return [(tm, p) for tm, ty, p in self.reqs if ty == t]
    def set_pd(self, level): self.pd = level
    def demp(self): return 0
    def boot_ok(self):
        fl = self.b.flash
        return self.b.fpga.user and self.b.mux == 3 and getattr(fl, "present", True) and fl.img[0:2] == b"\x09\xaa"


class MDv(_Base):
    BOOT_S = 0.18                                   # [M] version frame 180.7 ms after the reset release
    HDR_S = 0.25                                    # [M] transmit bit -> frame 75 (253 ms)
    PLAY_S = 0.16                                   # [M] record pair -> its 08 block; end record -> 0c

    def __init__(self, board, **opt):
        self.opt = opt; self._init()
        dsprig.DDv.__init__(self, board)

    def reset(self):
        dsprig.dspfpga.Dv.reset(self)
        self._init(); self.ev = []; self.t_boot = None
        self.ctl = bytes(6); self.r73 = 0; self.status = 0; self.txhdr = None; self.tx_on = False; self.tx_blocks = []; self.tx_n = 0
        self._demp = 0; self.net_hdr = None; self.net_n = 0; self.net_half = None; self.net_on = False; self.stalled = False

    def release(self):
        self.state = "rom"; self.t_boot = None
        self.b.ev("dv", "reset released: boot ROM")

    # ---- time
    def at(self, dt, fn): self.ev.append((self.b.now() + dt, len(self.ev), fn)); self.ev.sort(key=lambda e: e[:2])
    def _tick(self):
        if self.opt.get("dead"): return
        if self.state == "rom":
            if not self.boot_ok(): self.t_boot = None; return
            if self.t_boot is None: self.t_boot = self.b.now(); self.b.ev("dv", "boots from IC553 (route 3)")
            elif self.b.now() - self.t_boot >= self.BOOT_S:
                self.state = "run"; self.boots.append(self.t_boot)
                if not self.opt.get("no_announce"): self.version()
        while self.state == "run" and self.ev and self.ev[0][0] <= self.b.now():
            self.ev.pop(0)[2]()

    # ---- frames to the CPU
    def put(self, t, p=b""):
        self.sent.append((self.b.now(), t, bytes(p))); self.tx += frame(t, p)
    def version(self):
        v = bytearray(VERSION[2:-1])
        if self.opt.get("tag"): v[8:12] = self.opt["tag"]
        self.put(0x00, v); self.put(0x02, bytes([self.status, 0]))                      # [M] 16 00 .., 04 02 00 00
    def set_status(self, st, b1=0):
        self.status = st; self.put(0x02, bytes([st, b1]))

    # ---- requests
    def xfer(self, bits, v):
        self._tick()
        out = 0xFF
        if self.state != "run" or self.pd: return out
        if self.opt.get("garbage") and self.bytes_in == self.opt["garbage"]: self.tx = bytearray([0x01]) + self.tx
        if self.tx: out = self.tx.pop(0)
        r = self._mosi(v & 0xFF)
        if r: self.request(*r)
        return out

    def req(self): self._tick(); return 1 if self.state == "run" and self.tx and not self.pd else 0
    def demp(self): self._tick(); return self._demp if self.state == "run" else 0
    def set_pd(self, level):                        # [M] high: clock down, link silent; low: wake-up, status frame ([G] 20 ms)
        was, self.pd = self.pd, level
        if self.opt.get("no_pd"): self.pd = 0
        elif was and not level and self.state == "run": self.at(0.02, lambda: self.set_status(self.status))

    def terminal_full(self): return self.ctl[3] & 0xA0 == 0xA0      # [M] aa: header echo + all acks; 80 alone: no 04, 7 acks
    def request(self, t, p):
        if t == 0x00: self.version()
        elif t == 0x01 and len(p) == 6:
            was = self.ctl[0] & 1; self.ctl = p
            if p[3] & 0x80 or p[1] & 0x10: self.r73 = 7
            if p[0] & 1 and not was: self.tx_start()
            elif was and not p[0] & 1: self.tx_stop()
        elif t == 0x03 and len(p) == 39: self.txhdr = p
        elif t == 0x07 and len(p) == 7:
            self.tx_blocks.append(p[:6]); self._demp = 0
            if self.tx_on: self.at(0.04, self._want)                                    # [G] one block per frame pair
        elif t == 0x72: self.put(0x73, bytes([self.r73]))                                # [M] 00; 07 once a terminal / AP block came (stays)
        elif t == 0x74 and len(p) == 39:
            self.net_hdr = p; self.net_n = 0; self.net_half = None; self.stalled = False
            if self.terminal_full():
                h = bytearray(p)
                if self.opt.get("bad_hdr"): h[30] ^= 0x20
                c = crc(p)
                self.net_on = True
                self.set_status(0x08); self.put(0x04, bytes(h) + bytes([c & 0xFF, c >> 8, 0]))            # [M]
        elif t == 0x70 and len(p) == 14: self.net_record(p)
        elif t == 0x77 and len(p) == 14: self.put(0x78, p[:1])                          # [G] (QEMU mock)
        # 05, 30, 31, 40, 76: no answer [M for 05 / 30 / 31 / 40]

    # ---- terminal RX: network records
    def net_record(self, p):
        if self.stalled: return
        na = self.opt.get("no_ack_after")
        if na is not None and self.net_n >= na: return
        if not self.net_on: self.net_on = True; self.set_status(0x08)                   # [M] sync at the first record
        if self.net_n == 7:
            self.set_status(0x08, 0x80)                                                 # [M] 04 02 08 80 before the 8th ack
            if not self.terminal_full(): self.stalled = True; return                    # [M] (control byte 3 = 80)
        self.put(0x71, p[:1]); self.net_n += 1
        seq = p[1] & 0x1F
        if p[1] & 0x40:
            self.at(self.PLAY_S, self.net_end); return
        if seq == 0: self.net_half = None
        elif seq & 1: self.net_half = scr(p[11:14])
        elif self.net_half is not None:
            blk = self.net_half + scr(p[11:14]); self.net_half = None
            if self.terminal_full(): self.at(self.PLAY_S, lambda b=blk: self.put(0x08, b + b"\0"))        # [M]
    def net_end(self):
        self.net_on = False
        self.put(0x0C, b"\0\0"); self.set_status(0x00)                                  # [M] 04 0c 00 00, 04 02 00 00

    # ---- terminal TX: voice records to the CPU
    def _want(self):
        if self.tx_on and not self.tx_blocks: self._demp = 1
    def tx_start(self):
        self.tx_on = True; self.tx_n = 0; self.tx_cur = None
        self.set_status(0x01)                                                           # [M] 04 02 01 00
        self._demp = 0 if self.tx_blocks else 1                                         # [G] buffer empty
        if self.ctl[3] & 0x80: self.at(self.HDR_S, self.tx_header)
    def tx_header(self):
        if not self.tx_on: return
        h = self.txhdr or bytes(39); c = crc(h)
        self.put(0x75, h + bytes([c & 0xFF, c >> 8, 0]))                                # [M]
        self.at(0.02, self.tx_record)
    def tx_record(self):
        if not self.tx_on: return
        sf = self.tx_n % 21
        if sf == 0: sd = SYNC
        else:
            if sf & 1:
                self.tx_cur = self.tx_blocks.pop(0) if self.tx_blocks else b"\x66" * 6  # [G] filler
                if not self.tx_blocks: self.at(0.0, self._want)
            sd = scr(self.tx_cur[:3] if sf & 1 else self.tx_cur[3:])
        ambe = bytes((x + 7 * self.tx_n) & 0xFF for x in AMBE_SILENCE) if self.opt.get("mic", True) else AMBE_SILENCE
        self.put(0x60, bytes([self.tx_n & 0xFF, sf]) + ambe + sd)                       # [M] layout
        self.tx_n += 1
        self.at(0.02, self.tx_record)
    def tx_stop(self):
        if not self.tx_on: return
        self.tx_on = False; self._demp = 0
        if self.ctl[3] & 0x80 and self.tx_n:
            self.put(0x60, bytes([self.tx_n & 0xFF, (self.tx_n % 21) | 0x40, 0x55, 0xC8, 0x7A]) + bytes(9))   # [M] end record
        self.set_status(0x00)                                                           # [M]

    # ---- a call on the air, reported as the real program reports one [M: frame formats, c55x_status.md "What the chain showed"]
    def air_call(self, my="N0CALL", sfx="705", ur="CQCQCQ", msg="Hello from the air  ", data=b"", frames=42, dt=0.3):
        h = header(my, sfx, ur); c = crc(h)
        blocks = [bytes([0x40 | i]) + msg.encode().ljust(20)[5 * i:5 * i + 5] for i in range(4)]
        for i in range(0, len(data), 5):
            d = data[i:i + 5]; blocks.append(bytes([0x30 | len(d)]) + d.ljust(5, b"\x66"))
        self.at(dt, lambda: self.set_status(0x08))
        self.at(dt + 0.14, lambda: self.put(0x04, h + bytes([c & 0xFF, c >> 8, 0])))
        n = max(frames // 2, len(blocks))
        for k in range(n):
            b = blocks[k] if k < len(blocks) else b"\x66" * 6
            self.at(dt + 0.18 + 0.04 * k, lambda b=b: self.put(0x08, b + b"\0"))
        self.at(dt + 0.18 + 0.04 * n, lambda: (self.put(0x0C, b"\0\0"), self.set_status(0x00)))


_procs = []
def _kill_all():
    for p in _procs:
        try: p.kill()
        except Exception: pass
atexit.register(_kill_all)


class RefDv(_Base):
    """ICOM's DV program on the C55x model (c55link). CPU -> DSP bytes are placed at the harness time, at least
    BYTE_S after the previous one (the QEMU machine does the same, c55x_status.md: the DSP's McSPI interrupt
    needs the wire time of a byte)."""
    BYTE_S = 2e-6

    def __init__(self, board, tone=None, **opt):
        self.tone = tone; self.p = None; self._init()
        dsprig.DDv.__init__(self, board)

    def reset(self):
        dsprig.dspfpga.Dv.reset(self)
        self._init(); self._stop(); self.t0 = None; self.last = 0.0; self._rx = None; self._lv = (0, 0)

    def _stop(self):
        if getattr(self, "p", None):
            try: self.last_stats = self.stats()
            except Exception: pass
            try: self.p.kill(); self.p.wait()
            except Exception: pass
        self.p = None

    def release(self):
        self.state = "rom"; self.b.ev("dv", "reset released: boot ROM")

    def _io(self, line):
        self.p.stdin.write(line + "\n"); self.p.stdin.flush()
        return self.p.stdout.readline().split()

    def _tick(self):
        if self.state != "rom" or not self.boot_ok(): return
        img = os.path.join(os.path.dirname(REFBIN), "ic553.bin")
        if not os.path.exists(img): open(img, "wb").write(self.b.flash.img)
        self.p = subprocess.Popen([REFBIN, img], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        _procs.append(self.p)
        if self.p.stdout.readline().split()[:1] != ["boot"]: self._stop(); self.state = "dead"; return
        if self.tone: self._io("M %g %g" % self.tone)
        self.state = "run"; self.t0 = self.b.now(); self.last = 0.0
        self.b.ev("dv", "ICOM DV program started on the C55x model")

    def _t(self):
        t = max(self.b.now() - self.t0, self.last); self.last = t
        return t

    def xfer(self, bits, v):
        self._tick()
        if self.state != "run": return 0xFF
        t = max(self._t(), self.last + self.BYTE_S); self.last = t
        r = self._io("X %02x %d" % (v & 0xFF, int(t * 1e9)))
        out = int(r[0], 16); self._lv = (int(r[1]), int(r[2]))
        self._mosi(v & 0xFF); self._track(out)
        return out

    def _track(self, b):                            # the frames the DSP sent, for the tests
        if self._rx is None:
            if 2 <= b <= 0x2D: self._rx = bytearray([b])
            return
        self._rx.append(b)
        if len(self._rx) > self._rx[0]:
            self.frames.append((self.b.now(), self._rx[1], bytes(self._rx[2:-1]))); self._rx = None

    def _q(self):
        self._tick()
        if self.state != "run": return (0, 0)
        r = self._io("Q %d" % int(self._t() * 1e9)); self._lv = (int(r[0]), int(r[1]))
        return self._lv
    def req(self): return self._q()[0]
    def demp(self): return self._q()[1]
    def set_pd(self, level):
        self.pd = level
        if self.state == "run": self._io("P %d %d" % (level, int(self._t() * 1e9)))
    def stats(self):
        if self.state != "run" or not self.p: return getattr(self, "last_stats", {})
        r = self._io("S"); return dict(zip(r[0::2], r[1::2]))


def have_ref(): return os.path.exists(REFBIN)


def make_setup(kind="model", **opt):
    def setup(s):                                   # (rig.Session has already attached dsprig.setup: its board is extended)
        b = s.board; fb = b.dspfpga
        dv = (RefDv if kind == "ref" else MDv)(fb, **opt)
        fb.dv = dv; fb.rspi0.dev = dv; b.dvdsp = dv
        def demp():
            fb.sync()
            return dv.demp() if fb.rails else 0
        b.ext[(3, 7)] = demp
        edge0 = fb._edge
        def edge(n, old, new):
            edge0(n, old, new)
            if n == "DSP_PD" and fb.rails: fb.dv.set_pd(1 if new == 1 else 0)
        fb._edge = edge
    return setup
