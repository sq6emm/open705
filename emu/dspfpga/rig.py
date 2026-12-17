"""Test rig for the FPGA/DSP probes: service image in RAM (emu/usbmodel/rig), USB console host,
the board model of emu/dspfpga, a probe blob run through the monitor's own `go` command."""
import os, struct, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, EMU); sys.path.insert(0, HERE)
from usbmodel import rig as urig
from usbmodel.host import Host, UsbError
import dspfpga
from dspfpga import Board

PB = os.path.join(ROOT, "build", "probes")
USER = 0x20100000
_img = None


def image():
    global _img
    if _img is None:
        p = os.environ.get("IC553_IMAGE")       # optional: a real dump of IC553 instead of the .dat content
        _img = open(p, "rb").read() if p else dspfpga.dsp_image()
    return _img


def build():
    """the two probes of this package, with the common probe Makefile (needs build/svc.sym + svc.bin)"""
    subprocess.run(["make", "-s", "-C", os.path.join(ROOT, "main", "probes"), "ONLY=fpga_cfg dsp_boot"], check=True, stdout=subprocess.DEVNULL)


class Session:
    def __init__(self, image_bytes=None, sharc_need=None):
        self.m = m = urig.machine()
        m.io[0xFCFE0010] = 0x7035; m.io[0xFCFE0014] = 0x0001      # FRQCR / FRQCR2 as the boot stage leaves them (the probes check)
        urig.boot(m)
        self.h = h = Host(m)
        h.enumerate(); h.open(); h.drain()
        self.board = Board(image_bytes or image(), sharc_need, fpga_ref=image()).attach_machine(m, policy=dspfpga.OWN_MASK)
        self.out = ""
        self.frames0 = len(m.frames)            # main-flash (SPIBSC) frames of the service image's own start-up

    def load(self, name, addr=USER):
        blob = open(os.path.join(PB, name + ".bin"), "rb").read()
        self.m.uc.mem_write(addr, blob)
        self.syms = {}
        for line in open(os.path.join(PB, name + ".sym")):
            p = line.split()
            if len(p) == 3: self.syms[p[2]] = int(p[0], 16)
        return blob

    def power_key(self, t_press, t_release=1e9):
        """[POWER] (P8_7, low = pressed) held from virtual time t_press"""
        self.m.pwrk = lambda t: 0 if t_press <= t < t_release else 1

    def run_until(self, cond, max_seconds=900, read=True, warp_us=0):
        """run until cond(); read=False: the host does not read the console (IN endpoint not polled);
        warp_us: virtual time added per execution chunk (code that does not read the cycle counter)"""
        h = self.h
        def c():
            if warp_us: self.m.cycles += 384 * warp_us
            if read:
                while h.poll_in(): pass
            return cond()
        return self.m.run(until=c, chunk=3000, max_seconds=max_seconds)

    def u32(self, name):
        return struct.unpack("<I", self.m.mem(self.syms[name], 4))[0]

    def until(self, token, max_seconds=900):
        """run the machine until the console has printed `token`; returns the text up to and including it"""
        h = self.h
        def c():
            while h.poll_in(): pass
            return token in h.rxbuf
        r = self.m.run(until=c, chunk=3000, max_seconds=max_seconds)
        if r != "until": raise RuntimeError("machine stopped (%s) before %r; console tail %r; %r" % (r, token, bytes(h.rxbuf[-300:]), self.m.violations[-3:]))
        i = h.rxbuf.index(token) + len(token)
        out = bytes(h.rxbuf[:i]); del h.rxbuf[:i]
        return out

    def go(self, args=(0, 0, 0, 0), answers=(), keys_at=None, max_seconds=900, addr=USER):
        """`go` the loaded probe; answers = [(text to wait for, bytes to type)] in order; keys_at =
        (text, bytes): typed once when the text shows up (e.g. q during the hold phase)"""
        h = self.h
        h.write(("go 0x%x %s\r" % (addr, " ".join("0x%x" % a for a in args))).encode())
        out = b""
        for wait, typed in answers:
            out += self.until(wait.encode(), max_seconds)
            h.write(typed)
        if keys_at:
            out += self.until(keys_at[0].encode(), max_seconds)
            h.write(keys_at[1])
        out += self.until(b"svc> ", max_seconds)
        self.out = out.decode(errors="replace")
        return self.out

    def ret(self):
        import re
        m = re.search(r"=RET r0=([0-9a-f]{8}) r1=([0-9a-f]{8})", self.out)
        return (int(m.group(1), 16), int(m.group(2), 16)) if m else None

    def pins_idle(self):
        """every pin the probes may drive is an input again and the RSPI modules are stopped"""
        b = self.board; b.sync()
        bad = [n for n in dspfpga.PINS if n != "UPWS" and b.pin_out(n) is not None]
        return not bad and (b.reg(0xFCFE043C) & 0x98) == 0x98 and not b.rails, bad
