"""The stock firmware's own FPGA / DSP start-up, executed against the board model of emu/dspfpga.

The main application of 705E 1.40 is decoded from the user's official .dat (nothing from Icom is
stored in the repository) and loaded at its link address in a bare Unicorn machine. Single stock
functions are then CALLED; they drive the same RSPI / port / flash / FPGA / DSP models the probes
run against, so that both traces can be compared event by event.

Not executed from stock: the RTOS, the scheduler and the GIC. Replaced by stubs:
  FUN_20005b6c (delay, r0 = microseconds), the yield functions FUN_20226814 / FUN_2001a344 /
  FUN_20104988, FUN_2013d73c ("scheduler runs" -> 1), and the interrupt controller helpers
  FUN_20125688 (register handler), FUN_20124550 / FUN_20124570 (enable / disable), FUN_20124618,
  FUN_2012448c, FUN_201245d0, FUN_201245b0. Interrupt handlers registered through them are called
  between execution chunks when their source is pending in the model:
     283 SPRI4 (0x2011d378), 521 pin interrupt TINT105 = P7_6 = HSK0, 280 SPRI3 (FUN_2011913c),
     162 the MTU2 compare interrupt that paces the RSPI3 state machine (fired as "time elapsed").
  DMAC channel 1 (RSPI4 receive -> one dummy byte) and the 100 ms tick counter 0x20380bce that the
  loaders use for their time-outs are modelled here.
"""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, os.path.join(ROOT, "tools")); sys.path.insert(0, EMU)
from unicorn import *
from unicorn.arm_const import *

BASE = 0x20005000
RET, STACK, ISTACK = 0x209FF000, 0x209FE000, 0x209F8000
BXLR = struct.pack("<I", 0xE12FFF1E)

F = dict(port_init=0x2011C458, rspi3_init=0x20119304, fpga_cfg=0x2011D1D4, dv_start=0x2011D328, sharc_boot=0x2011D3E0,
         dv_link_vars=0x20200668, dv_link_init=0x20200368, id_prog=0x20119664, id_fpga=0x201196A0, id_data=0x201196DC,
         rbt_off=0x2011D128)
STUB_DELAY = 0x20005B6C
STUB_YIELD = (0x20226814, 0x2001A344, 0x20104988)
STUB_ONE = 0x2013D73C
GIC_REG, GIC_EN, GIC_DIS = 0x20125688, 0x20124550, 0x20124570
GIC_NOP = (0x20124618, 0x2012448C, 0x201245D0, 0x201245B0)
TICK, CNT6 = 0x20380BCE, 0x204995BC + 6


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
    def __init__(self, board, image=None, chunk=150):
        self.b = board
        self.chunk = chunk
        img = bytes(image or main_image())
        assert img[0x2011D1D4 - BASE:0x2011D1D8 - BASE] == bytes.fromhex("f0472de9"), "not the 705E 1.40 main application"
        uc = self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
        uc.mem_map(0x20000000, 0x00A00000, UC_PROT_ALL)
        uc.mem_write(BASE, img)
        uc.mem_write(RET, struct.pack("<I", 0xEAFFFFFE))
        self.io = {}; self.unknown = []
        self.handlers = {}; self.enabled = set()
        self.dma = dict(en=False, sa=0, da=0, tb=0)
        self.t_tick = 0.0; self.t_cnt = 0.0
        self.insns = 0; self._resume = None
        board.pc = lambda: uc.reg_read(UC_ARM_REG_PC)
        for a in (STUB_DELAY, GIC_REG, GIC_EN, GIC_DIS) + GIC_NOP: uc.mem_write(a, BXLR)
        for a in STUB_YIELD: uc.mem_write(a, struct.pack("<II", 0xE3A00000, 0xE12FFF1E))     # mov r0,#0 ; bx lr
        uc.mem_write(STUB_ONE, struct.pack("<II", 0xE3A00001, 0xE12FFF1E))                 # mov r0,#1 ; bx lr
        r0 = lambda: uc.reg_read(UC_ARM_REG_R0)
        def hook(uc_, addr, size, ud):
            if addr == STUB_DELAY: self.b.time += r0() / 1e6
            elif addr in STUB_YIELD:                    # stop once so that the caller pumps the models, then run the stub
                if self._resume == addr: self._resume = None
                else: self._resume = addr; self.b.time += 0.001; uc_.emu_stop()
            elif addr == GIC_REG: self.handlers[r0()] = uc.reg_read(UC_ARM_REG_R1)
            elif addr == GIC_EN: self.enabled.add(r0())
            elif addr == GIC_DIS: self.enabled.discard(r0())
        for a in (STUB_DELAY, GIC_REG, GIC_EN, GIC_DIS) + STUB_YIELD: uc.hook_add(UC_HOOK_CODE, hook, None, a, a)
        def unmapped(uc_, access, addr, size, value, ud):
            self.fault = "unmapped access %08x (size %d) at pc=%08x" % (addr, size, uc_.reg_read(UC_ARM_REG_PC))
            return False
        uc.hook_add(UC_HOOK_MEM_UNMAPPED, unmapped)
        self.fault = None
        for base, size in ((0xE8000000, 0x400000), (0xFCF00000, 0x100000)):
            uc.mmio_map(base, size, self._rd(base), None, self._wr(base), None)

    # ---- MMIO
    def _rd(self, base):
        def f(uc, off, size, ud):
            a = base + off; b = self.b
            for r in (b.rspi0, b.rspi3, b.rspi4):
                if r.base <= a < r.base + 0x100: return r.read(a, size)
            if 0xFCFE3200 <= a < 0xFCFE3300: return b.ppr((a & 0xFF) // 4, b.reg(0xFCFE3000 + (a & 0xFF)))
            if 0xFCFE3000 <= a < 0xFCFE7400 or a == 0xFCFE043C: return b.reg(a)
            if a == 0xE8200064: return 1 if self.dma["en"] else 0
            return self.io.get(a, 0)
        return f

    def _wr(self, base):
        def f(uc, off, size, v, ud):
            a = base + off; b = self.b
            for r in (b.rspi0, b.rspi3, b.rspi4):
                if r.base <= a < r.base + 0x100: return r.write(a, size, v)
            if 0xFCFE3000 <= a < 0xFCFE7400 or a == 0xFCFE043C: return b.port_write(a, size, v)
            d = self.dma
            if a == 0xE8200040: d["sa"] = v
            elif a == 0xE8200044: d["da"] = v
            elif a == 0xE8200048: d["tb"] = v
            elif a == 0xE8200068:
                if v & 1: d["en"] = True; b.ev("dmac", "ch1 start: %x bytes %08x -> %08x, DMARS %x" % (d["tb"], d["sa"], d["da"], self.io.get(0xFCFE1000, 0) >> 16))
                if v & 2: d["en"] = False
            self.io[a] = v
            if not (0xFCFF0200 <= a < 0xFCFF0300 or 0xE8200000 <= a < 0xE8200800 or a == 0xFCFE1000 or 0xFCFE1000 <= a < 0xFCFE1100):
                self.unknown.append((a, v))
        return f

    # ---- execution
    def _loop(self, pump, limit):
        uc = self.uc
        while uc.reg_read(UC_ARM_REG_PC) != RET:
            try: uc.emu_start(uc.reg_read(UC_ARM_REG_PC) | (1 if uc.reg_read(UC_ARM_REG_CPSR) & 0x20 else 0), RET, count=self.chunk)
            except UcError as e: raise RuntimeError("stock code: %s (%s)" % (self.fault, e))
            self.insns += self.chunk
            if self.insns > limit: raise RuntimeError("stock code did not return (pc=%08x)" % uc.reg_read(UC_ARM_REG_PC))
            if pump and uc.reg_read(UC_ARM_REG_PC) != RET: self.pump()

    def call(self, fn, *args, limit=400000000):
        uc = self.uc
        for i, a in enumerate(args): uc.reg_write(UC_ARM_REG_R0 + i, a)
        uc.reg_write(UC_ARM_REG_CPSR, 0x1F); uc.reg_write(UC_ARM_REG_LR, RET); uc.reg_write(UC_ARM_REG_SP, STACK)
        uc.reg_write(UC_ARM_REG_PC, F.get(fn, fn) if isinstance(fn, str) else fn)
        self.insns = 0
        self._loop(True, limit)
        r = uc.reg_read(UC_ARM_REG_R0)
        self.pump()                             # interrupts still pending when the function returned
        return r

    def isr(self, fn):
        uc = self.uc
        regs = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR]
        save = [uc.reg_read(r) for r in regs]
        uc.reg_write(UC_ARM_REG_CPSR, 0x9F); uc.reg_write(UC_ARM_REG_LR, RET); uc.reg_write(UC_ARM_REG_SP, ISTACK); uc.reg_write(UC_ARM_REG_PC, fn)
        self._loop(False, self.insns + 2000000)
        uc.reg_write(UC_ARM_REG_CPSR, save[-1])
        for r, v in zip(regs[:-1], save[:-1]): uc.reg_write(r, v)

    def _pending(self):
        b = self.b; en = self.enabled; h = self.handlers
        if 283 in en and 283 in h and b.rspi4.g(0) & 0x80 and b.rspi4.rx: return h[283]
        if 280 in en and 280 in h and b.rspi3.g(0) & 0x80 and len(b.rspi3.rx) >= 4: return h[280]
        if 521 in en and 521 in h and b.rails:
            if b.sharc.state == "boot" and b.sharc.pause: b.sharc.pause = 0      # the DSP is ready again -> rising edge
            if b.sharc.hsk0(): return h[521]
        if 162 in en and 162 in h: return h[162]
        return None

    def pump(self):
        uc = self.uc; b = self.b
        b.time += 20e-6
        while b.time - self.t_tick >= 0.1:
            self.t_tick += 0.1
            uc.mem_write(TICK, struct.pack("<H", (struct.unpack("<H", uc.mem_read(TICK, 2))[0] + 1) & 0xFFFF))
        while b.time - self.t_cnt >= 0.005:
            self.t_cnt += 0.005
            uc.mem_write(CNT6, bytes([min(255, uc.mem_read(CNT6, 1)[0] + 1)]))
        d = self.dma
        for _ in range(4096):
            if not d["en"]: break
            if not b.rspi4.rx and not b.rspi4.dummy_frame(): break
            uc.mem_write(d["da"], bytes([b.rspi4.rx.pop(0) & 0xFF]))
            d["tb"] -= 1
            if d["tb"] <= 0: d["en"] = False; b.ev("dmac", "ch1 complete")
        if uc.reg_read(UC_ARM_REG_CPSR) & 0x80: return
        for _ in range(256):
            fn = self._pending()
            if fn is None: break
            self.isr(fn)

    def mem(self, a, n): return bytes(self.uc.mem_read(a, n))


def run_all(board=None, with_identity=True):
    """the stock order of FUN_2007b168 for this subsystem; returns (stock, {phase: trace events})"""
    from dspfpga import Board
    b = board or Board()
    s = Stock(b)
    phases = {}
    def phase(name, fn, *args):
        i = len(b.trace)
        r = s.call(fn, *args)
        phases[name] = dict(ret=r, events=b.trace[i:], t=b.time)
        return r
    phase("ports", "port_init", 0)
    phase("rspi3_init", "rspi3_init")
    phase("dv_link_init", "dv_link_vars"); phase("dv_link_init2", "dv_link_init")
    phase("fpga", "fpga_cfg")
    # FUN_2011d328 without its two callees that run the RSPI0 DMA link (FUN_201fb8e8, FUN_20202650)
    s.uc.mem_write(0x201FB8E8, BXLR); s.uc.mem_write(0x20202650, BXLR)
    phase("dv", "dv_start")
    phase("sharc", "sharc_boot")
    if with_identity:
        s.uc.mem_write(0x204987B4, b"\x01")     # "IF-DSP present" flag tested by FUN_20119484 (set elsewhere in the start-up)
        phase("id_prog", "id_prog"); phase("id_fpga", "id_fpga"); phase("id_data", "id_data")
        slab = s.mem(0x203E1B30, 0x40)
        phases["versions"] = dict(prog=slab[0x10:0x1C], fpga=slab[0x1D:0x29], data=slab[0x2A:0x36])
    return s, phases


if __name__ == "__main__":
    s, ph = run_all()
    for k, v in ph.items():
        print("==", k, {x: y for x, y in v.items() if x != "events"})
        for e in v.get("events", []): print("    ", e)
    print("violations", s.b.violations)
    print("unknown writes", ["%08x=%x" % u for u in s.unknown[:40]], len(s.unknown))
    print("flash", s.b.flash.cmds)
