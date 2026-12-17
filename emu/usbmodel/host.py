"""Host side for the USB0 model: what a PC (Linux hub driver + cdc_acm) does to the device,
driven by pumping the emulated machine. Also a TCP bridge so a real gdb can talk to the stub.

    h = Host(machine); h.enumerate(); h.open(); h.write(b"ver\\r"); h.read_until(b"svc> ")
"""
import select
import socket
import struct
import time


class UsbError(Exception):
    pass


class Host:
    def __init__(self, m, log=None):
        self.m = m
        self.u = m.usb
        self.log = log if log is not None else []
        self.rxbuf = bytearray()

    def note(self, s):
        self.log.append("[%9.4f] %s" % (self.m.t(), s))

    # ---- machine pumping
    def pump(self, cond=None, insns=200000, chunk=1500):
        """run the CPU until cond() or the instruction budget is used; True if cond was met"""
        if cond and cond(): return True
        # The budget that decides is `insns` (emulated work). The wall clock is only a guard against a host-side
        # hang; a fixed 120 s made long console commands (lftime sync: 45e9 instructions) fail by host load alone
        # ("machine stopped: timeout" in m_lftime / m_power regress under the full parallel run, 2026-12-13).
        # So it scales with the budget: 120 s + 1 s per million instructions (far below any host's speed).
        r = self.m.run(until=cond, max_insns=insns, chunk=chunk, max_seconds=120 + insns / 1e6)
        if r not in ("until", "insns"): raise UsbError("machine stopped: %s %s" % (r, self.m.violations[-3:]))
        return r == "until"

    def wait(self, fn, what, insns=3000000):
        """retry a bus transaction that the device NAKs until it answers"""
        res = [None]
        def c():
            res[0] = fn()
            return res[0] is not None
        if not self.pump(c, insns): raise UsbError("timeout (NAK forever): " + what)
        if res[0] == "stall": raise UsbError("STALL: " + what)
        return res[0]

    # ---- control transfers
    def control(self, bm, req, val, idx, ln, data=b""):
        u = self.u
        if u.bus_setup(bm, req, val, idx, ln) == "hw":
            self.pump(insns=20000); return b""
        out = b""
        if ln and bm & 0x80:
            while len(out) < ln:
                d = self.wait(u.bus_ctrl_in, "EP0 IN data (req %02x %02x)" % (bm, req))
                out += d
                if len(d) < 64: break
            self.wait(lambda: u.bus_status(True), "EP0 status (OUT) after read")
        elif ln:
            for i in range(0, len(data), 64):
                self.wait(lambda: u.bus_ctrl_out(data[i:i + 64]), "EP0 OUT data")
            self.wait(lambda: u.bus_status(False), "EP0 status (IN) after write")
        else:
            self.wait(lambda: u.bus_status(False), "EP0 status (no data) req %02x %02x val %04x" % (bm, req, val))
        return out

    def get_desc(self, typ, idx, ln, lang=0):
        return self.control(0x80, 6, typ << 8 | idx, lang, ln)

    def string(self, i):
        d = self.get_desc(3, i, 255, 0x0409)
        return d[2:d[0]].decode("utf-16le")

    # ---- what the PC does when the radio is plugged in
    def plug(self):
        """the PC enumerates the TUSB2046 hub (needs USB3R3V = UPWS) and powers port 2 -> VBUS0"""
        if not self.u.hub_powered(): raise UsbError("hub IC1221 has no power: UPWS (P7_13) is not driven high")
        self.note("hub powered (UPWS=1): PC sees the hub, switches port 2 power on -> VBUS0 high")
        self.u.bus_vbus(True)

    def enumerate(self, plug=True, pullup_insns=3000000):
        u = self.u
        if plug: self.plug()
        if not self.pump(u.pullup, pullup_insns): raise UsbError("device never pulled D+ up (DPRPU)")
        self.note("D+ pull-up seen on hub port 2 (SYSCFG0 %04x): device attached, full speed" % u.r[0])
        u.bus_reset(); self.pump(insns=30000)
        d = self.get_desc(1, 0, 64)
        self.note("GET_DESCRIPTOR(device, 64) -> %s" % d.hex())
        u.bus_reset(); self.pump(insns=30000)
        self.control(0x00, 5, 7, 0, 0)
        self.note("SET_ADDRESS 7 (handled by the controller; USBADDR=%d, DVSQ=%d)" % (u.addr, u.dvsq))
        dev = self.get_desc(1, 0, 18)
        assert len(dev) == 18 and dev[1] == 1, dev.hex()
        self.dev = dict(usb="%x.%02x" % (dev[3], dev[2]), cls=dev[4], mps0=dev[7], vid=dev[8] | dev[9] << 8, pid=dev[10] | dev[11] << 8)
        self.note("device descriptor: %s" % self.dev)
        try:
            self.get_desc(6, 0, 10); self.note("device qualifier answered (unexpected for FS-only)")
        except UsbError as e:
            self.note("GET_DESCRIPTOR(qualifier) -> STALL (full-speed only device, as expected)")
        c9 = self.get_desc(2, 0, 9)
        total = c9[2] | c9[3] << 8
        cfg = self.get_desc(2, 0, total)
        assert len(cfg) == total, (len(cfg), total)
        self.cfg = cfg
        self.eps = []
        i = 0
        ifs = []
        while i < len(cfg):
            l, t = cfg[i], cfg[i + 1]
            if t == 4: ifs.append((cfg[i + 2], cfg[i + 5], cfg[i + 6], cfg[i + 7]))
            if t == 5: self.eps.append((cfg[i + 2], cfg[i + 3], cfg[i + 4] | cfg[i + 5] << 8))
            i += l
        self.note("config descriptor %d bytes: interfaces (num,class,sub,proto) %s endpoints (addr,attr,maxp) %s" % (total, ifs, [(hex(a), b, c) for a, b, c in self.eps]))
        self.strings = [self.string(i) for i in (1, 2, 3)]
        self.note("strings: %s" % self.strings)
        st = self.control(0x80, 0, 0, 0, 2)
        self.note("GET_STATUS -> %s" % st.hex())
        self.control(0x00, 9, 1, 0, 0)
        self.note("SET_CONFIGURATION 1 ok; cdc_acm binds (class 2/2 + data 0x0A) -> /dev/ttyACM0")
        lc = self.control(0xA1, 0x21, 0, 0, 7)
        self.note("CDC GET_LINE_CODING -> %s" % lc.hex())
        return self.dev

    def open(self, baud=115200, ifc=0):
        """what opening /dev/ttyACM0 does (ifc: the CDC communication interface of the function; 0 = the first ACM, M4 composite: 2 = ACM1)"""
        self.control(0x21, 0x20, 0, ifc, 7, struct.pack("<IBBB", baud, 0, 0, 8))
        self.control(0x21, 0x22, 3, ifc, 0)
        lc = self.control(0xA1, 0x21, 0, ifc, 7)
        self.note("tty open: SET_LINE_CODING %d 8N1, SET_CONTROL_LINE_STATE DTR|RTS; read back %s" % (baud, lc.hex()))
        return lc

    def close(self, ifc=0):
        self.control(0x21, 0x22, 0, ifc, 0)

    def lines(self, dtr, rts, ifc=0):
        """SET_CONTROL_LINE_STATE (M4)"""
        self.control(0x21, 0x22, (1 if dtr else 0) | (2 if rts else 0), ifc, 0)

    # ---- CDC data
    def poll_in(self):
        d = self.u.bus_in(2)
        if isinstance(d, bytes):
            self.rxbuf += d
            return True
        return False

    def write(self, data):
        for i in range(0, len(data), 64):
            pkt = data[i:i + 64]
            def tx():
                self.poll_in()
                return self.u.bus_out(1, pkt)
            self.wait(tx, "bulk OUT")
        if data and len(data) % 64 == 0: pass   # the tty layer does not send a ZLP

    def read_until(self, token, insns=20000000):
        def c():
            while self.poll_in(): pass
            return token in self.rxbuf
        if not self.pump(c, insns, chunk=1000): raise UsbError("no %r in %r" % (token, bytes(self.rxbuf[-200:])))
        i = self.rxbuf.index(token) + len(token)
        out = bytes(self.rxbuf[:i]); del self.rxbuf[:i]
        return out

    def read_n(self, n, insns=20000000):
        def c():
            while self.poll_in(): pass
            return len(self.rxbuf) >= n
        if not self.pump(c, insns, chunk=1000): raise UsbError("short read %d/%d" % (len(self.rxbuf), n))
        out = bytes(self.rxbuf[:n]); del self.rxbuf[:n]
        return out

    def drain(self, insns=60000):
        self.pump(insns=insns)
        while self.poll_in(): pass
        out = bytes(self.rxbuf); self.rxbuf.clear()
        return out

    def cmd(self, line, insns=20000000):
        """console command -> text up to the next prompt"""
        self.write(line.encode() + b"\r")
        out = self.read_until(b"svc> ", insns)
        return out.decode(errors="replace")

    # ---- TCP bridge: a real gdb connects with `target extended-remote localhost:<port>`
    def bridge(self, proc, port_sock, max_seconds=300, trace=None):
        """serve one TCP connection as the CDC tty until `proc` (the gdb process) exits"""
        port_sock.settimeout(60)
        conn, _ = port_sock.accept()
        conn.setblocking(False)
        t0 = time.time()
        idle = 0
        while time.time() - t0 < max_seconds:
            r, _, _ = select.select([conn], [], [], 0)
            if r:
                try: d = conn.recv(4096)
                except BlockingIOError: d = None
                if d == b"": break
                if d:
                    if trace is not None: trace.append(("gdb->", d))
                    self.write(d)
            self.pump(insns=6000, chunk=1500)
            while self.poll_in(): pass
            if self.rxbuf:
                d = bytes(self.rxbuf); self.rxbuf.clear()
                if trace is not None: trace.append(("<-stub", d))
                try: conn.sendall(d)
                except OSError: break
                idle = 0
            else:
                idle += 1
            if proc.poll() is not None and idle > 20: break
        conn.close()

    def bridge_fd(self, fd, proc, max_seconds=300, trace=None):
        """serve a pty master (the PC's /dev/ttyACM0 stand-in) until `proc` exits"""
        import os
        t0 = time.time(); idle = 0
        while time.time() - t0 < max_seconds:
            d = None
            if select.select([fd], [], [], 0)[0]:
                try: d = os.read(fd, 4096)
                except OSError: d = None                 # slave side closed (between two programs)
            if d:
                if trace is not None: trace.append(("pc->", d))
                self.write(d); idle = 0
            self.pump(insns=6000, chunk=1500)
            while self.poll_in(): pass
            if self.rxbuf:
                d = bytes(self.rxbuf); self.rxbuf.clear()
                if trace is not None: trace.append(("<-dev", d))
                try: os.write(fd, d)
                except OSError: pass
                idle = 0
            else:
                idle += 1
            if proc.poll() is not None and idle > 30: return True
        return False



class CdcPort:
    """M4: one more CDC ACM function of a composite device (the product firmware's ACM1: interface 2, EP4 OUT / EP5 IN), with its
    own receive buffer; the Host's own methods stay those of the first function (interface 0, EP1 / EP2)."""
    def __init__(self, h, ifc=2, ep_out=4, ep_in=5):
        self.h, self.ifc, self.ep_out, self.ep_in = h, ifc, ep_out, ep_in
        self.rxbuf = bytearray()

    def open(self, baud=115200): return self.h.open(baud, ifc=self.ifc)
    def close(self): self.h.close(ifc=self.ifc)
    def lines(self, dtr, rts): self.h.lines(dtr, rts, ifc=self.ifc)

    def poll_in(self):
        d = self.h.u.bus_in(self.ep_in)
        if isinstance(d, bytes):
            self.rxbuf += d
            return True
        return False

    def write(self, data, insns=3000000):
        for i in range(0, len(data), 64):
            pkt = data[i:i + 64]
            def tx():
                self.poll_in()
                return self.h.u.bus_out(self.ep_out, pkt)
            self.h.wait(tx, "bulk OUT EP%d" % self.ep_out, insns)

    def read_until(self, token, insns=20000000):
        def c():
            while self.poll_in(): pass
            return token in self.rxbuf
        if not self.h.pump(c, insns, chunk=1000): raise UsbError("no %r in %r" % (token, bytes(self.rxbuf[-200:])))
        i = self.rxbuf.index(token) + len(token)
        out = bytes(self.rxbuf[:i]); del self.rxbuf[:i]
        return out

    def read_n(self, n, insns=20000000):
        def c():
            while self.poll_in(): pass
            return len(self.rxbuf) >= n
        if not self.h.pump(c, insns, chunk=1000): raise UsbError("short read %d/%d" % (len(self.rxbuf), n))
        out = bytes(self.rxbuf[:n]); del self.rxbuf[:n]
        return out

    def drain(self, insns=60000):
        self.h.pump(insns=insns)
        while self.poll_in(): pass
        out = bytes(self.rxbuf); self.rxbuf.clear()
        return out
