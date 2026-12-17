"""Stock IC-705 main application (from inputs/705E140.dat) as a reference for the UI probes.

The application image is decoded from the user's own official .dat (nothing from Icom is stored
in this repository), loaded at its link address 0x20005000 in a bare Unicorn machine, its ARM
library scatter-loader is run (initialised .data / zeroed .bss, exactly what the real start-up
does), and then single stock functions are CALLED with every peripheral access recorded.
That gives the stock register sequences (VDC5, ports, SCIF3, ...) without booting the RTOS.
"""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, os.path.join(ROOT, "tools")); sys.path.insert(0, EMU)
from unicorn import *
from unicorn.arm_const import *

BASE = 0x20005000
RAM0, RAMSZ = 0x20000000, 0x00A00000
RET = 0x209FF000            # return trap
STACK = 0x209FE000


def main_image(dat=None):
    from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress
    from ic_rza1_repack import _find_md5_region
    dat = dat or os.path.join(ROOT, "inputs", "705E140.dat")
    raw = open(dat, "rb").read()
    key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    body = autokey_decode(raw[start:_find_md5_region(raw, start)], start, key, iv)[0]
    csz, osz = struct.unpack_from("<II", body, 0x10000)
    return lzss_decompress(body[0x10008:0x10008 + csz], osz)[0]


class Stock:
    def __init__(self, image=None, trace_ranges=((0xE8000000, 0xE8400000), (0xFCF00000, 0xFD000000), (0x3FE00000, 0x40000000))):
        self.img = bytes(image or main_image())
        uc = self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
        uc.mem_map(RAM0, RAMSZ, UC_PROT_ALL)
        uc.mem_write(BASE, self.img)
        self.reg = {}               # peripheral register values (addr -> value), by access address
        self.log = []               # ("r"/"w", addr, size, value, pc)
        self.read_hook = None       # fn(addr, size) -> value or None
        self.write_hook = None      # fn(addr, size, value)
        for lo, hi in trace_ranges:
            uc.mmio_map(lo, hi - lo, self._rd(lo), None, self._wr(lo), None)
        uc.mem_write(RET, struct.pack("<I", 0xEAFFFFFE))
        uc.reg_write(UC_ARM_REG_CPSR, 0x1DF)        # SYS, IRQ/FIQ masked
        # enable VFP/NEON access (the image is built with hard-float code in places)
        uc.reg_write(UC_ARM_REG_C1_C0_2, uc.reg_read(UC_ARM_REG_C1_C0_2) | (0xF << 20))
        uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        self.stubs = {}
        self.insns = 0              # peripheral accesses so far (a cheap clock for attached models)

    def _rd(self, base):
        def f(uc, off, size, ud):
            a = base + off
            v = None
            self.insns += 1
            if self.read_hook: v = self.read_hook(a, size)
            if v is None: v = self.reg.get(a, 0)
            self.log.append(("r", a, size, v, uc.reg_read(UC_ARM_REG_PC)))
            return v
        return f

    def _wr(self, base):
        def f(uc, off, size, val, ud):
            a = base + off
            self.insns += 1
            self.reg[a] = val
            self.log.append(("w", a, size, val, uc.reg_read(UC_ARM_REG_PC)))
            if self.write_hook: self.write_hook(a, size, val)
        return f

    def _code(self, uc, addr, size, ud):
        s = self.stubs.get(addr)
        if s is not None:
            r = s(self) if callable(s) else s
            if r is not None: uc.reg_write(UC_ARM_REG_R0, r & 0xFFFFFFFF)
            lr = uc.reg_read(UC_ARM_REG_LR)
            uc.reg_write(UC_ARM_REG_PC, lr & ~1)
            if lr & 1: uc.reg_write(UC_ARM_REG_CPSR, uc.reg_read(UC_ARM_REG_CPSR) | 0x20)
            else: uc.reg_write(UC_ARM_REG_CPSR, uc.reg_read(UC_ARM_REG_CPSR) & ~0x20)

    def stub(self, addr, ret=0):
        """replace a stock function by `return ret` (or a Python callable(self) -> ret)"""
        addr &= ~1
        if addr not in self.stubs: self.uc.hook_add(UC_HOOK_CODE, self._code, None, addr, addr)
        self.stubs[addr] = ret

    def r32(self, a): return struct.unpack("<I", self.uc.mem_read(a, 4))[0]
    def r16(self, a): return struct.unpack("<H", self.uc.mem_read(a, 2))[0]
    def r8(self, a): return self.uc.mem_read(a, 1)[0]
    def w32(self, a, v): self.uc.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))
    def arg(self, n): return self.uc.reg_read(UC_ARM_REG_R0 + n)

    def run(self, pc, until, max_insns=50_000_000):
        uc = self.uc
        try:
            uc.emu_start(pc, until, count=max_insns)
        except UcError as e:
            raise RuntimeError("stock emulation fault %s at pc=%08x lr=%08x" % (e, uc.reg_read(UC_ARM_REG_PC), uc.reg_read(UC_ARM_REG_LR)))
        return uc.reg_read(UC_ARM_REG_PC)

    def call(self, fn, *args, max_insns=50_000_000, sp=STACK):
        uc = self.uc
        for i, a in enumerate(args[:4]): uc.reg_write(UC_ARM_REG_R0 + i, a & 0xFFFFFFFF)
        if len(args) > 4:
            sp -= 4 * (len(args) - 4)
            for i, a in enumerate(args[4:]): self.w32(sp + 4 * i, a)
        uc.reg_write(UC_ARM_REG_SP, sp)
        uc.reg_write(UC_ARM_REG_LR, RET)
        thumb = fn & 1
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        uc.reg_write(UC_ARM_REG_CPSR, (cpsr | 0x20) if thumb else (cpsr & ~0x20))
        pc = self.run(fn, RET, max_insns)
        if pc != RET: raise RuntimeError("stock call %08x did not return (pc=%08x after %d insns)" % (fn, pc, max_insns))
        return uc.reg_read(UC_ARM_REG_R0)

    def writes(self, lo, hi):
        return [(a, s, v) for k, a, s, v, pc in self.log if k == "w" and lo <= a < hi]
