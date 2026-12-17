"""Run single functions of the stock firmware (705E 1.40 main application, base 0x20005000) in
Unicorn against the same peripheral models the probes are tested with. Purpose: obtain the stock
driver's own register sequences (SSIF/DMAC bring-up, RSPI3 link) as the reference the probes are
compared with. Nothing of the stock image is stored in the repository: it is decoded from
inputs/705E140.dat at test time.

No interrupts are delivered; interrupt handlers of the stock image are called as plain functions by
the test when the model says the event happened (see test_audio.py)."""
import os, struct, sys
from unicorn import *
from unicorn.arm_const import *

HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, os.path.join(ROOT, "tools")); sys.path.insert(0, EMU)
from . import hw

BASE = 0x20005000
RAM, RSIZE = 0x20000000, 0x00A00000
RET = 0x209E0000
MD5_MAIN_E140 = "1.40"


def stock_main(dat=None):
    """decoded main application of the official .dat (cached in build/)"""
    dat = dat or os.path.join(ROOT, "inputs", "705E140.dat")
    cache = os.path.join(ROOT, "build", "stock_main_705E140.bin")
    if os.path.exists(cache) and os.path.getmtime(cache) >= os.path.getmtime(dat):
        return open(cache, "rb").read()
    from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress
    from ic_rza1_repack import _find_md5_region
    raw = open(dat, "rb").read(); key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    body = autokey_decode(raw[start:_find_md5_region(raw, start)], start, key, iv)[0]
    csz, osz = struct.unpack_from("<II", body, 0x10000)
    main, _ = lzss_decompress(body[0x10008:], osz)
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    open(cache, "wb").write(main)
    return main


class Ports:
    """RZ/A1H port registers as far as the audio / DSP-link code uses them. pin_in[(port, bit)] is a
    callable giving the external level of an input pin."""
    def __init__(self):
        self.reg = {}; self.pin_in = {}; self.writes = []

    def read(self, a, size):
        if 0xFCFE3200 <= a < 0xFCFE3300:
            n = (a - 0xFCFE3200) // 4
            v = self.reg.get(0xFCFE3000 + 4 * n, 0)
            for (p, b), f in self.pin_in.items():
                if p == n: v = (v & ~(1 << b)) | ((f() & 1) << b)
            return v
        if 0xFCFE3300 <= a < 0xFCFE3400: return self.reg.get(a, 0xFFFF)
        return self.reg.get(a, 0)

    def write(self, a, size, v):
        self.writes.append((a, size, v))
        if 0xFCFE3100 <= a < 0xFCFE3200 and size == 4:
            pa = 0xFCFE3000 + (a - 0xFCFE3100); m = (v >> 16) & 0xFFFF
            self.reg[pa] = (self.reg.get(pa, 0) & ~m) | (v & m)
        else:
            self.reg[a] = v


class Mem:
    def __init__(self, uc): self.uc = uc
    def read(self, a, n): return bytes(self.uc.mem_read(a, n))
    def write(self, a, b): self.uc.mem_write(a, bytes(b))


class StockRunner:
    def __init__(self, image=None, io_dt=0.25e-6):
        image = image or stock_main()
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM); uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
        self.uc = uc
        uc.mem_map(RAM, RSIZE, UC_PROT_ALL)
        uc.mem_write(BASE, image)
        # __scatterload (FUN_200052c8, table 0x2000530c): .data 0x20367e98 -> 0x20380000 (0x1f44), ZI after
        data = image[0x20367e98 - BASE:0x20367e98 - BASE + 0x1f44]
        uc.mem_write(0x20380000, data)
        uc.mem_write(0x20381f44, b"\0" * (0x20830e40 - 0x20381f44))
        uc.mem_write(0x2084c000, b"\0" * (0x209f3380 - 0x2084c000))
        uc.mem_write(RET, struct.pack("<I", 0xEAFFFFFE))
        self.clock = hw.Clock(); self.io_dt = io_dt
        self.log = []               # (kind, addr, value) of every modelled register write, in order
        self.iolog = []             # (addr, size, value) of every MMIO write at all
        self.ports = Ports()
        self.side = hw.AudioSide(self.clock)
        self.ssif = {i: hw.Ssif(i, self.side, self.log) for i in (0, 3, 5)}
        self.dmac = hw.Dmac(self.ssif, Mem(uc), self.log)
        self.scux = hw.Scux(self.log)
        self.reg = {}               # everything else: plain latches
        self.models = []            # extra (base, size, read, write)
        self.ports.pin_in[(2, 9)] = self.side.frm_level
        self.ports.pin_in[(2, 8)] = self.side.bclk_level
        for b, s in ((0x3FE00000, 0x200000), (0xE8000000, 0x400000), (0xFCF00000, 0x100000)):
            uc.mmio_map(b, s, self._rd(b), None, self._wr(b), None)
        self.fault = None; self.depth = 0
        def bad(uc, access, addr, size, value, ud):
            self.fault = (uc.reg_read(UC_ARM_REG_PC), addr); return False
        uc.hook_add(UC_HOOK_MEM_INVALID, bad)
        uc.reg_write(UC_ARM_REG_CPSR, 0x1D3)                    # SVC mode, IRQ/FIQ masked
        uc.reg_write(UC_ARM_REG_SP, 0x2084b000)

    def _dispatch(self, a):
        for b, s, r, w in self.models:
            if b <= a < b + s: return r, w
        for s in self.ssif.values():
            if s.base <= a < s.base + 0x40: return s.read, s.write
        if 0xE8200000 <= a < 0xE8200800 or 0xFCFE1000 <= a < 0xFCFE1020: return self.dmac.read, self.dmac.write
        if 0xE8208000 <= a < 0xE820A000: return self.scux.read, self.scux.write
        if 0xFCFE3000 <= a < 0xFCFE8000: return self.ports.read, self.ports.write
        return None, None

    def _rd(self, base):
        def f(uc, off, size, ud):
            a = base + off; self.clock.advance(self.io_dt)
            r, _ = self._dispatch(a)
            return r(a, size) if r else self.reg.get(a, 0)
        return f

    def _wr(self, base):
        def f(uc, off, size, val, ud):
            a = base + off; self.clock.advance(self.io_dt)
            self.iolog.append((a, size, val))
            _, w = self._dispatch(a)
            if w: w(a, size, val)
            else: self.reg[a] = val
        return f

    _REGS = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR]

    def call(self, fn, *args, max_insns=20_000_000, between=None, chunk=20000):
        """call a stock function; `between()` runs between execution chunks and may itself call()
        (that is how the test delivers interrupt handlers: the caller's registers are preserved)"""
        uc = self.uc
        save = [uc.reg_read(r) for r in self._REGS]
        for i, v in enumerate(args): uc.reg_write(UC_ARM_REG_R0 + i, v & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_LR, RET)
        if self.depth: uc.reg_write(UC_ARM_REG_SP, save[13] - 0x200)
        self.depth += 1
        pc = fn; done = 0; self.fault = None
        try:
            while pc != RET and done < max_insns:
                try:
                    uc.emu_start(pc | (1 if uc.reg_read(UC_ARM_REG_CPSR) & 0x20 else 0), RET, count=chunk)
                except UcError as e:
                    raise RuntimeError("stock code fault %s pc=%08x %s" % (e, uc.reg_read(UC_ARM_REG_PC), self.fault))
                pc = uc.reg_read(UC_ARM_REG_PC); done += chunk
                if pc != RET and between: between()
            if pc != RET: raise RuntimeError("stock function %08x did not return (pc=%08x)" % (fn, pc))
            out = uc.reg_read(UC_ARM_REG_R0)
        finally:
            self.depth -= 1
        if self.depth:
            for rg, v in zip(self._REGS, save): uc.reg_write(rg, v)
        return out

    def r32(self, a): return struct.unpack("<I", self.uc.mem_read(a, 4))[0]
    def r8(self, a): return self.uc.mem_read(a, 1)[0]
    def w8(self, a, v): self.uc.mem_write(a, bytes([v]))
    def w32(self, a, v): self.uc.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))
