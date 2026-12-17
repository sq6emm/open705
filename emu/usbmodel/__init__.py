"""Register-level model of the RZ/A1H USB 2.0 function controller, channel 0 (0xE8010000), as
used on the IC-705: device mode behind the TUSB2046 hub (full speed), with the board facts that
gate the link (USB3R3V switch UPWS = P7_13, USB0 module clock STBCR7.1, VBUS0 from hub PWRON2).

It is written from the same sources as the driver (stock firmware usage + the USBHS register
semantics), so it proves the LOGIC of main/bootloader/core/usb (sequence, control-transfer state machine, FIFO
handling, CDC), not the silicon. Everything the stock firmware does not do is flagged as a
violation (FIFO access widths/lanes other than stock, pipe reconfiguration while active, PID=BUF
while VALID is set, access with the module clock stopped, ...).

svcemu.Machine calls attach(machine); the host side (enumeration, CDC, tty bridge) is host.py.
"""
import struct

BASE, SIZE = 0xE8010000, 0x400
STBCR7 = 0xFCFE0430
P7, PM7 = 0xFCFE301C, 0xFCFE331C
EP0 = 64

VBINT, RESM, SOFR, DVST, CTRT = 0x8000, 0x4000, 0x2000, 0x1000, 0x0800
BVAL, BCLR, FRDY = 0x8000, 0x4000, 0x2000


class Buf:
    """one pipe buffer (single buffer, one packet)"""
    def __init__(self):
        self.data = bytearray()
        self.rpos = 0
        self.full = False       # OUT: packet waiting for the CPU; IN: packet committed for the host


class Usb0:
    def __init__(self, m, vbus_broken=False):
        self.m = m
        self.r = {0x00: 0, 0x102: 0}
        self.trace = []                 # (t, 'w'/'r', off, size, value) of every write (and key reads)
        self.viol = []
        self.sts0 = 0                   # latched INTSTS0 bits (VBINT..CTRT)
        self.vbsts = 0
        self.dvsq = 0
        self.valid = 0
        self.ctsq = 0
        self.brdy = self.nrdy = self.bemp = 0
        self.pipecfg = {i: dict(cfg=0, buf=0, maxp=0, peri=0) for i in range(10)}
        self.pipectr = {i: 0 for i in range(10)}
        self.dcpctr = 0
        self.fsel = {0x20: 0, 0x28: 0, 0x2C: 0}
        self.dcp_in, self.dcp_out = Buf(), Buf()
        self.pb = {i: Buf() for i in range(1, 10)}
        self.usbreq = (0, 0, 0, 0)
        self.addr = 0
        self.upll_t = None
        self.vbus_broken = vbus_broken
        self.status_done = False
        self.stats = dict(setup=0, in_pkts=0, out_pkts=0, zlp=0)

    # ---- helpers
    def v(self, msg):
        self.viol.append(msg)
        self.m.violation("USB0: " + msg)

    def hub_powered(self):
        return bool(self.m._get(P7) & 0x2000) and not (self.m._get(PM7) & 0x2000)

    def clocked(self):
        return not (self.m._get(STBCR7) & 2)

    def running(self):
        s = self.r.get(0x00, 0)
        return self.clocked() and (s & 3) == 3 and (self.r.get(0x102, 0) & 0x4000)

    def pullup(self):
        return self.running() and bool(self.r.get(0x00, 0) & 0x10)

    def pipe_of(self, ep, dir_in):
        for i in range(1, 10):
            c = self.pipecfg[i]["cfg"]
            if (c & 0xC000) and (c & 0xF) == ep and bool(c & 0x10) == dir_in:
                return i
        return None

    def _buf(self, selreg):
        s = self.fsel[selreg]
        p = s & 0xF
        if p == 0:
            if selreg != 0x20: return None, 0, True
            return (self.dcp_in if s & 0x20 else self.dcp_out), EP0, bool(s & 0x20)
        c = self.pipecfg[p]
        return self.pb[p], c["maxp"] & 0x7FF, bool(c["cfg"] & 0x10)

    # ---- register read
    def read(self, a, size):
        off = a - BASE
        if not self.clocked():
            self.v("register %03x read while STBCR7.MSTP71 = 1 (module stopped)" % off); return 0
        if off in (0x14, 0x18, 0x1C): return self._fifo_read(off, size)
        if off in (0x15, 0x16, 0x17, 0x19, 0x1A, 0x1B, 0x1D, 0x1E, 0x1F):
            self.v("FIFO read at byte lane %02x size %d (stock only reads 32-bit at +0)" % (off, size)); return 0
        if size != 2:
            self.v("register %03x read with size %d" % (off, size))
        if off == 0x40:
            s = self.sts0 | (0x80 if self.vbsts else 0) | (self.dvsq << 4) | (8 if self.valid else 0) | self.ctsq
            if self.brdy & self.r.get(0x36, 0): s |= 0x100
            if self.nrdy & self.r.get(0x38, 0): s |= 0x200
            if self.bemp & self.r.get(0x3A, 0): s |= 0x400
            return s
        if off == 0x46: return self.brdy
        if off == 0x48: return self.nrdy
        if off == 0x4A: return self.bemp
        if off == 0x04: return 1 if self.pullup() else 0                 # LNST: J state when pulled up
        if off == 0x08: return 2 if self.dvsq else 0                     # RHST = full speed after reset
        if off in (0x20, 0x28, 0x2C): return self.fsel[off]
        if off in (0x22, 0x2A, 0x2E):
            b, maxp, is_in = self._buf(off - 2)
            if b is None: return 0
            if is_in: return (0 if b.full else FRDY) | len(b.data)
            return (FRDY | (len(b.data) - b.rpos)) if b.full else 0
        if off == 0x50: return self.addr
        if off == 0x54: return self.usbreq[0]
        if off == 0x56: return self.usbreq[1]
        if off == 0x58: return self.usbreq[2]
        if off == 0x5A: return self.usbreq[3]
        if off == 0x60: return self.dcpctr & 0x0007 | 0x40
        if off in (0x68, 0x6A, 0x6C, 0x6E):
            p = self.r.get(0x64, 0) & 0xF
            return self.pipecfg[p][{0x68: "cfg", 0x6A: "buf", 0x6C: "maxp", 0x6E: "peri"}[off]]
        if 0x70 <= off <= 0x80: return self.pipectr[(off - 0x6E) // 2] & 0x0203
        return self.r.get(off, 0)

    def _fifo_read(self, off, size):
        sel = {0x14: 0x20, 0x18: 0x28, 0x1C: 0x2C}[off]
        b, maxp, is_in = self._buf(sel)
        if size != 4: self.v("FIFO read size %d" % size)
        if (self.fsel[sel] & 0x0C00) != 0x0800: self.v("FIFO read with MBW != 32 bit")
        if b is None or is_in or not b.full:
            self.v("FIFO %02x read without data (FRDY = 0)" % off); return 0
        chunk = bytes(b.data[b.rpos:b.rpos + 4]); b.rpos += 4
        if b.rpos >= len(b.data): b.data = bytearray(); b.rpos = 0; b.full = False
        return int.from_bytes(chunk.ljust(4, b"\0"), "little")

    # ---- register write
    def write(self, a, size, val):
        off = a - BASE
        self.trace.append((self.m.t(), off, size, val))
        if not self.clocked():
            self.v("register %03x written while STBCR7.MSTP71 = 1 (module stopped)" % off); return
        fb = off & ~3
        if fb in (0x14, 0x18, 0x1C):
            lane = off - fb
            if (size, lane) not in ((4, 0), (2, 2), (1, 3), (1, 1)):
                self.v("FIFO write size %d at lane +%d (not a stock access)" % (size, lane))
            return self._fifo_write(fb, size, val)
        if size != 2: self.v("register %03x written with size %d" % (off, size))
        val &= 0xFFFF
        if off == 0x00:
            old = self.r.get(0, 0)
            if (val & 1) and not (val & 2): self.v("USBE set without UPLLE")
            if (val & 2) and not (old & 2): self.upll_t = self.m.t()
            if val & 0x80: self.v("HSE set (path is full speed only; stock leaves it clear)")
            if val & 0x60: self.v("host-mode bits set in SYSCFG0")
            self.r[0] = val
            if not val & 0x10 and old & 0x10: self.dvsq = 0
            return
        if off == 0x102:
            if val & 0x4000:
                if self.upll_t is None or self.m.t() - self.upll_t < 0.001:
                    self.v("SUSPM set less than 1 ms after UPLLE (PLL not locked)")
            self.r[off] = val; return
        if off == 0x40:
            self.sts0 &= val | ~0xF800 & 0xFFFF
            if not val & 8: self.valid = 0
            return
        if off == 0x46: self.brdy &= val; return
        if off == 0x48: self.nrdy &= val; return
        if off == 0x4A: self.bemp &= val; return
        if off in (0x20, 0x28, 0x2C):
            self.fsel[off] = val & 0x0C2F if off == 0x20 else val & 0x0C0F; return
        if off in (0x22, 0x2A, 0x2E):
            b, maxp, is_in = self._buf(off - 2)
            if b is None: return
            if val & BCLR: b.data = bytearray(); b.rpos = 0; b.full = False
            if val & BVAL:
                if not is_in: self.v("BVAL on an OUT buffer")
                elif b.full: self.v("BVAL while the buffer is already committed")
                else: b.full = True
            return
        if off == 0x60:
            if val & 0x0100 or val & 0x0080: pass                          # SQCLR / SQSET
            pid = val & 3
            if pid == 1 and self.valid: self.v("DCP PID = BUF written while VALID = 1 (ignored by the hardware)"); pid = 0
            self.dcpctr = (val & 0x0004) | pid
            return
        if off == 0x64: self.r[off] = val & 0xF; return
        if off in (0x68, 0x6A, 0x6C, 0x6E):
            p = self.r.get(0x64, 0) & 0xF
            if p == 0: return
            if self.pipectr[p] & 3: self.v("pipe %d configuration written while PID != NAK" % p)
            if any((s & 0xF) == p for s in self.fsel.values()): self.v("pipe %d configuration written while selected in a FIFO port" % p)
            self.pipecfg[p][{0x68: "cfg", 0x6A: "buf", 0x6C: "maxp", 0x6E: "peri"}[off]] = val
            return
        if 0x70 <= off <= 0x80:
            p = (off - 0x6E) // 2
            if val & 0x0200: self.pb[p] = Buf()
            self.pipectr[p] = val & 0x0203
            return
        self.r[off] = val

    def _fifo_write(self, fb, size, val):
        sel = {0x14: 0x20, 0x18: 0x28, 0x1C: 0x2C}[fb]
        b, maxp, is_in = self._buf(sel)
        if (self.fsel[sel] & 0x0C00) != 0x0800: self.v("FIFO write with MBW != 32 bit")
        if b is None or not is_in: self.v("FIFO %02x written but no IN buffer is selected" % fb); return
        if b.full: self.v("FIFO %02x written while FRDY = 0" % fb); return
        b.data += int(val).to_bytes(4, "little")[:size]
        if len(b.data) > maxp: self.v("FIFO overrun: %d > max packet %d" % (len(b.data), maxp))
        if len(b.data) == maxp: b.full = True

    def irq(self):
        """level of the USBI0 line: INTSTS0 & INTENB0 (upper byte)"""
        s = self.sts0
        if self.brdy & self.r.get(0x36, 0): s |= 0x100
        if self.nrdy & self.r.get(0x38, 0): s |= 0x200
        if self.bemp & self.r.get(0x3A, 0): s |= 0x400
        return bool(s & self.r.get(0x30, 0) & 0xFF00) and self.clocked()

    # ================= bus side (used by host.py) =================
    def bus_vbus(self, on):
        """hub port 2 power switched on by the PC -> Q1221 off -> VBUS0 high"""
        if self.vbus_broken: return
        if on and not self.hub_powered(): return
        if bool(on) != bool(self.vbsts):
            self.vbsts = 1 if on else 0
            self.sts0 |= VBINT

    def bus_reset(self):
        self.dvsq = 1; self.addr = 0; self.sts0 |= DVST
        self.ctsq = 0; self.valid = 0

    def bus_setup(self, bm, req, val, idx, ln):
        self.stats["setup"] += 1
        if bm == 0 and req == 5:                    # SET_ADDRESS: done by the controller
            self.addr = val; self.dvsq = 2; self.sts0 |= DVST
            return "hw"
        self.usbreq = (bm | req << 8, val, idx, ln)
        self.valid = 1
        self.dcpctr = 0                             # PID -> NAK, CCPL cleared
        self.status_done = False
        self.ctsq = 5 if ln == 0 else (1 if bm & 0x80 else 3)
        self.sts0 |= CTRT
        return "ok"

    def bus_ctrl_in(self):
        """IN token on EP0: bytes, None (NAK) or 'stall'"""
        if (self.dcpctr & 3) >= 2: return "stall"
        if (self.dcpctr & 3) != 1 or not self.dcp_in.full: return None
        d = bytes(self.dcp_in.data); self.dcp_in = Buf(); self.bemp |= 1
        self.stats["in_pkts"] += 1
        return d

    def bus_ctrl_out(self, data):
        if (self.dcpctr & 3) >= 2: return "stall"
        if (self.dcpctr & 3) != 1 or self.dcp_out.full: return None
        self.dcp_out.data = bytearray(data); self.dcp_out.rpos = 0; self.dcp_out.full = True
        self.brdy |= 1
        return "ack"

    def bus_status(self, read):
        """status stage token; 'ack' once the firmware allowed completion (CCPL + BUF)"""
        want = 2 if read else (5 if self.ctsq == 5 else 4)
        if self.ctsq != want and self.ctsq in (1, 3):
            self.ctsq = want; self.sts0 |= CTRT
        if (self.dcpctr & 3) >= 2: return "stall"
        if (self.dcpctr & 7) == 5:
            self.ctsq = 0; self.sts0 |= CTRT; self.dcpctr &= ~4
            return "ack"
        return None

    def bus_out(self, ep, data):
        p = self.pipe_of(ep, False)
        if p is None: return "noep"
        if (self.pipectr[p] & 3) >= 2: return "stall"
        if (self.pipectr[p] & 3) != 1 or self.pb[p].full: return None
        if len(data) > (self.pipecfg[p]["maxp"] & 0x7FF): raise ValueError("packet > maxp")
        b = self.pb[p]; b.data = bytearray(data); b.rpos = 0; b.full = True
        self.brdy |= 1 << p
        self.stats["out_pkts"] += 1
        return "ack"

    def bus_in(self, ep):
        p = self.pipe_of(ep, True)
        if p is None: return "noep"
        if (self.pipectr[p] & 3) >= 2: return "stall"
        if (self.pipectr[p] & 3) != 1 or not self.pb[p].full: return None
        d = bytes(self.pb[p].data); self.pb[p] = Buf(); self.bemp |= 1 << p
        self.stats["in_pkts"] += 1
        if not d: self.stats["zlp"] += 1
        return d


def attach(machine, **kw):
    u = Usb0(machine, **kw)
    machine.add_mmio(BASE, SIZE, u.read, u.write)
    from . import gic
    machine.gic = gic.attach(machine, u)        # USBI0 break-in line (delivery: see rig.py)
    return u
