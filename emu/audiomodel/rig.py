"""SVC machine + audio / IF-DSP models + emulated USB console, for running the audio and rx probes
exactly as on the radio: blob in user RAM, `go 0x20100000 a0 a1 a2 a3` typed on the console.

The pin / register allow-list below is the complete list of what the probes of this package may
write outside their own peripherals; the SVC harness records every other I/O write as a violation,
so "the probe touched nothing else" is a test result, not a comment."""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, EMU); sys.path.insert(0, os.path.join(EMU, "usbmodel")); sys.path.insert(0, os.path.join(ROOT, "tools", "gdbtool"))
from usbmodel.rig import machine, boot
from usbmodel.host import Host
from . import hw, ifdsp

USER = 0x20100000
PROBES = [os.path.join(ROOT, "build", "probes"), os.path.join(ROOT, "build", "probes_rx")]

# (first address, last address, bits a probe may change)
ALLOW_AUDIO = [
    (0xFCFE7008, 0xFCFE7009, 0x0700),   # PIBC2: input buffers of P2_8..P2_10 (clock check)
    (0xFCFE7108, 0xFCFE7109, 0x0F40),   # PBDC2
    (0xFCFE3508, 0xFCFE3509, 0x0F40),   # PFC2
    (0xFCFE3608, 0xFCFE3609, 0x0F40),   # PFCE2
    (0xFCFE3A08, 0xFCFE3A09, 0x0F40),   # PFCAE2
    (0xFCFE7208, 0xFCFE7209, 0x0740),   # PIPC2 (not P2_11)
    (0xFCFE3408, 0xFCFE3409, 0x0F40),   # PMC2
    (0xFCFE3308, 0xFCFE3309, 0x0800),   # PM2: P2_11 output while SSITxD0 (audio_tone only)
    (0xFCFE711C, 0xFCFE711F, 0x0400),   # port 7: P7_10 = SSIRxD5 only
    (0xFCFE351C, 0xFCFE351F, 0x0400),
    (0xFCFE361C, 0xFCFE361F, 0x0400),
    (0xFCFE3A1C, 0xFCFE3A1F, 0x0400),
    (0xFCFE721C, 0xFCFE721F, 0x0400),
    (0xFCFE341C, 0xFCFE341F, 0x0400),
    (0xFCFE0440, 0xFCFE0440, 0x25),     # STBCR11: SSIF0 / SSIF3 / SSIF5 clock
    (0xFCFE0434, 0xFCFE0434, 0x02),     # STBCR8: SCUX clock
]
ALLOW_LINK = [
    (0xFCFE710C, 0xFCFE710D, 0x000F),   # port 3: P3_0..P3_3 = RSPI3 (DSPCK, DSPCS, DSPR, DSPX)
    (0xFCFE350C, 0xFCFE350D, 0x000F),
    (0xFCFE360C, 0xFCFE360D, 0x000F),
    (0xFCFE3A0C, 0xFCFE3A0D, 0x000F),
    (0xFCFE720C, 0xFCFE720D, 0x000F),
    (0xFCFE340C, 0xFCFE340D, 0x000F),
    (0xFCFE701C, 0xFCFE701D, 0x0040),   # PIBC7: input buffer of P7_6 (HSK0)
    (0xFCFE043C, 0xFCFE043C, 0x10),     # STBCR10: RSPI3 clock
]


class Rig:
    def __init__(self, allow=ALLOW_AUDIO, dsp_running=True, rails=True, time_step_us=0.25, board=False):
        """board=True: the FPGA / DSP board model of emu/dspfpga (other work package) is attached too:
        rails off, FPGA unconfigured, DSPs in reset - a probe has to boot them (audio_common/boot.h).
        That model then owns the ports and RSPI3; the audio clocks run while its SHARC is 'running'."""
        m = machine()
        m.io[0xFCFE0010] = 0x7035; m.io[0xFCFE0014] = 0x0001      # FRQCR / FRQCR2 as the boot stage leaves them (the probes check)
        boot(m)
        self.m = m
        self.board = None
        if board:
            sys.path.insert(0, os.path.join(EMU, "dspfpga"))
            import dspfpga
            img = dspfpga.dsp_image()
            self.board = dspfpga.Board(img, None, fpga_ref=img).attach_machine(m)
            dsp_running = False; rails = False
        self.h = Host(m); self.h.enumerate(); self.h.open(); self.h.cmd("")
        m.ccnt_step = max(1, int(384 * time_step_us))
        clock = self
        self.log = []
        self.side = hw.AudioSide(self)
        self.ssif = {i: hw.Ssif(i, self.side, self.log) for i in (0, 3, 5)}
        self.dmac = hw.Dmac(self.ssif, self, self.log)
        self.scux = hw.Scux(self.log)
        self.dsp = ifdsp.IfDsp(self, self.side)
        self.rspi = ifdsp.Rspi(0xE800E000, self.dsp, self, self.log)
        for s in self.ssif.values(): m.add_mmio(s.base, 0x40, s.read, s.write)
        m.add_mmio(0xE8200000, 0x800, self.dmac.read, self.dmac.write)
        m.add_mmio(0xFCFE1000, 0x20, self.dmac.read, self.dmac.write)
        m.add_mmio(0xE8208000, 0x2000, self.scux.read, self.scux.write)
        if not self.board: m.add_mmio(0xE800E000, 0x100, self.rspi.read, self.rspi.write)
        m.allowed_extra += list(allow)
        m.SVC_RW = dict(m.SVC_RW)                   # registers the SVC itself owns a bit of: add the probe's bit for this rig only
        for lo, hi, mask in allow:
            if lo in m.SVC_RW: m.SVC_RW[lo] |= mask
        m.io[0xFCFE0440] = 0xFF; m.io[0xFCFE0434] = 0xFF; m.io[0xFCFE043C] = 0xFF      # module-stop reset values
        if rails:                                   # state the dsp_boot probe leaves: PWRS (P7_15) output high
            m.io[0xFCFE301C] = m.io.get(0xFCFE301C, 0) | 0x8000
            m.io[0xFCFE331C] = m._get(0xFCFE331C) & ~0x8000
        prev = getattr(m, "ppr_hook", None)
        def ppr(n, base):
            v = prev(n, base) if prev else base
            m.cycles += 96                          # a port read costs time (0.25 us): lets edge-counting loops see edges
            if self.board:
                run = self.board.sharc.state == "running" and self.board.rails
                if run and not self.side.running: self.side.start()
                if not run and self.side.running: self.side.stop()
                if n == 2: v = (v & ~0x0300) | (self.side.frm_level() << 9) | (self.side.bclk_level() << 8)
                return v
            if n == 2: v = (v & ~0x0300) | (self.side.frm_level() << 9) | (self.side.bclk_level() << 8)
            if n == 7: v = (v & ~0x0040) | (self.dsp.hsk0() << 6)
            return v
        m.ppr_hook = ppr
        self.side.rx_source = ifdsp.tone_source(self.dsp)
        if dsp_running:
            self.side.start(); self.dsp.booted = True
        self.io_mark = len(m.io_writes); self.viol_mark = len(m.violations)
        self.warp_us = 0        # virtual time added per execution chunk while a DMA transfer runs
        self.idle_when = lambda: True
        self.idle_warp_us = 0   # ... and always (probes that sit in a once-per-second loop)

    # clock + memory interfaces for the models
    def t(self): return self.m.cycles / 384e6
    def advance(self, dt): self.m.cycles += int(dt * 384e6)
    def read(self, a, n): return self.m.mem(a, n)
    def write(self, a, b): self.m.uc.mem_write(a, bytes(b))

    def load(self, name):
        for d in PROBES:
            p = os.path.join(d, name + ".bin")
            if os.path.exists(p):
                img = open(p, "rb").read()
                self.m.uc.mem_write(USER, img)
                self.m.uc.ctl_remove_cache(USER, USER + len(img) + 0x1000)   # Unicorn keeps translated code of the previous blob
                return p
        raise FileNotFoundError("probe %s not built" % name)

    def go(self, name, a0=0, a1=0, a2=1, a3=0, insns=3_000_000_000, keys=None):
        """load + run; returns (r0, console text). a2 bit 0 = 1: no watchdog (the harness treats a
        started watchdog as a reset). While a DMA transfer runs virtual time is pushed along."""
        self.load(name)
        self.log.clear(); self.io_mark = len(self.m.io_writes); self.viol_mark = len(self.m.violations)
        h = self.h
        h.write(("go 0x%x 0x%x 0x%x 0x%x 0x%x\r" % (USER, a0, a1, a2, a3)).encode())
        if keys and not isinstance(keys, list): keys = [keys]
        keys = list(keys or [])
        def c():
            if self.warp_us and any(ch["stat"] & 1 for ch in self.dmac.ch): self.m.cycles += int(384 * self.warp_us)
            elif self.idle_warp_us and self.idle_when(): self.m.cycles += int(384 * self.idle_warp_us)
            if keys and keys[0][0](bytes(h.rxbuf)):
                k = keys.pop(0)[1]
                if callable(k): k()                 # an action instead of typed bytes (e.g. press [POWER])
                elif k: h.write(k)
            while h.poll_in(): pass
            return b"=RET" in h.rxbuf and h.rxbuf.endswith(b"svc> ")
        if not h.pump(c, insns, chunk=4000):
            raise RuntimeError("probe did not return: %r violations %s" % (bytes(h.rxbuf)[-600:], self.m.violations[-3:]))
        out = bytes(h.rxbuf).decode(errors="replace"); h.rxbuf.clear()
        import re
        r = re.search(r"=RET r0=([0-9a-f]{8}) r1=([0-9a-f]{8})", out)
        return (int(r.group(1), 16) if r else None), out

    def io_since(self):
        return [(a, s, v) for ph, a, s, v in self.m.io_writes[self.io_mark:]]

    def violations(self):
        return self.m.violations[self.viol_mark:]

    def port(self, name, n):
        base = {"P": 0xFCFE3000, "PM": 0xFCFE3300, "PMC": 0xFCFE3400, "PFC": 0xFCFE3500, "PFCE": 0xFCFE3600, "PFCAE": 0xFCFE3A00,
                "PIBC": 0xFCFE7000, "PBDC": 0xFCFE7100, "PIPC": 0xFCFE7200}[name]
        return self.m._get(base + 4 * n)
