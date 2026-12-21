"""Rig for the UI probes: the service image at its main loop with the USB console up (usbmodel.rig),
the UI board models attached, and helpers that do what the user does in the first hardware session:
upload a probe with `wb`, start it with `go`, type on the console, watch the screen."""
import os, struct, sys, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, EMU); sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools", "gdbtool"))
from usbmodel.rig import machine, boot, ram_log, BUILD
from usbmodel.host import Host, UsbError
import svc705
from board import Board, write_png, CPU_HZ, PIN

USER = 0x20100000
PROBES = os.path.join(BUILD, "probes")
CYC_PER_INSN = 8            # virtual time per instruction while a probe runs (48 MIPS: pessimistic for
                            # I-cache on / D-cache off; the service image's own clock only moves on ccnt reads)


class Tr:
    def __init__(self, h): self.h = h
    def write(self, b): self.h.write(b)
    def read(self, n=4096):
        self.h.pump(insns=4000, chunk=1000)
        while self.h.poll_in(): pass
        d = bytes(self.h.rxbuf); self.h.rxbuf.clear()
        return d


class Session:
    def __init__(self, display=False, pre_boot=None, unmapped=(), **board_kw):
        """display=False: the image's own boot screen is switched off for this start (the same switch as
        \\SVC\\NODISPLAY), so a probe test begins where it did before the image had one: LCD off, no
        frame sent. display=True: the image as it starts on the radio (emu/uimodel/test_display.py).
        pre_boot(board): prepare the models before the image runs; unmapped: peripheral pages that abort."""
        m = self.m = machine(ui=False, unmapped=unmapped)
        b = self.board = Board(**board_kw).attach(m)
        if not display and "disp_boot_enable" in m.syms: m.uc.mem_write(m.syms["disp_boot_enable"], bytes(4))
        if pre_boot: pre_boot(b)
        base = m.run
        m.cyc_per_insn = CYC_PER_INSN                            # instruction time while a probe runs: svcemu.Machine counts what
        m.insn_gate = lambda: b.probe_active                     # ran (until v85: chunk x 8 at every until-check here)
        def run(until=None, **kw):
            first = [True]
            def u():
                if b.probe_active and not first[0]:
                    if b.wdt.tick() and not self.wdt_reset_at:
                        self.wdt_reset_at = m.t()
                        return True                                 # the chip would reset here
                first[0] = False
                return until() if until else False
            return base(until=u, **kw)
        m.run = run
        self.wdt_reset_at = None
        boot(m)
        self.h = Host(m)
        self.h.enumerate(); self.h.open()
        self.h.cmd("")
        self.lk = svc705.Link(Tr(self.h), timeout=120)
        self.before = None
        self.out = ""

    # ---- what the user does
    def upload(self, name):
        blob = open(os.path.join(PROBES, name + ".bin"), "rb").read()
        self.lk.write_mem(USER, blob)
        self.syms = {}
        for line in open(os.path.join(PROBES, name + ".sym")):
            p = line.split()
            if len(p) == 3: self.syms[p[2]] = int(p[0], 16)
        return len(blob)

    def go(self, *args):
        b = self.board
        self.before = b.gpio.directions()
        self.gpio_mark, self.frames_mark = len(b.gpio.log), len(b.sub.frames)
        self.flash_mark = (len(self.m.erased), len(self.m.programmed), len(self.m.frames))
        b.probe_active = True
        self.out = ""
        self.h.write(("go 0x%x %s\r" % (USER, " ".join("0x%x" % a for a in args))).encode())

    def until(self, token, insns=60_000_000):
        t = self.h.read_until(token.encode() if isinstance(token, str) else token, insns).decode(errors="replace")
        self.out += t
        return t

    def key(self, s):
        self.h.write(s.encode() if isinstance(s, str) else s)

    def run_for(self, seconds):
        """let virtual time pass while draining the console"""
        t_end = self.m.t() + seconds
        def c():
            while self.h.poll_in(): pass
            return self.m.t() >= t_end
        self.h.pump(c, insns=400_000_000, chunk=1000)
        self.out += bytes(self.h.rxbuf).decode(errors="replace"); self.h.rxbuf.clear()

    def finish(self, insns=60_000_000):
        """wait for the monitor prompt; -> r0 of the probe (None if it did not return)"""
        self.until("svc> ", insns)
        self.board.probe_active = False
        i = self.out.rfind("=RET r0=")
        return int(self.out[i + 8:i + 16], 16) if i >= 0 else None

    def run_probe(self, name, *args, keys="", insns=60_000_000):
        self.upload(name); self.go(*args)
        if keys: self.key(keys)
        return self.finish(insns)

    # ---- checks
    def probe_gpio_writes(self):
        return self.board.gpio.log[self.gpio_mark:]

    def released(self):
        """[] when every pin direction / function register is back to its value before `go`"""
        now = self.board.gpio.directions()
        return ["%s%d %04x -> %04x" % (k, n, v, now[(k, n)]) for (k, n), v in sorted(self.before.items()) if now[(k, n)] != v]

    def flash_untouched(self):
        m = self.m
        return (len(m.erased), len(m.programmed), len(m.frames)) == self.flash_mark

    def clean(self):
        """common end-of-probe conditions; -> list of problems"""
        b, bad = self.board, []
        if self.m.violations: bad.append("violations: %s" % self.m.violations[:4])
        if self.released(): bad.append("pins not released: %s" % self.released()[:6])
        if not self.flash_untouched(): bad.append("SPI flash controller was used")
        if b.wdt.running(): bad.append("watchdog left running")
        if b.wdt.fired or self.wdt_reset_at: bad.append("watchdog fired")
        if b.pwrs_on: bad.append("PWRS left on")
        if b.gpio.out("LCD_PWS") == 1 or b.gpio.out("LCD_ON") == 1: bad.append("LCD left powered")
        if b.sub.backlight: bad.append("backlight left on")
        if b.gpio.out("UPWS") != 1 or b.gpio.out("SDPWS") != 1: bad.append("UPWS/SDPWS disturbed")
        return bad

    def png(self, path):
        w, h, rows = self.board.framebuffer(self.m.mem)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        write_png(path, w, h, rows)
        return rows
