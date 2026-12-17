#!/usr/bin/env python3
"""Unicorn tests for the IC-705 A/B-toggle bootstrap (reset vector -> jump into main at 0x20005000).

    python3 emu705.py out/ [scenario ...]      (needs build705.py outputs + dump1.bin in cwd)

Model
  flash   16 MB at 0x18000000 (XIP: read/exec only; PROT_NONE while SPIBSC is in manual mode, so any
          XIP access - data or instruction fetch - in manual mode is a hard failure). Base content =
          the real dump of the user's 705 (shared tail, graphics etc.), slot A = official E1.40 slot,
          slot B = the 1.4B slot, bootstrap and marker per scenario.
  SPIBSC  0x3fefa000, command-level ISSI IS25LP128 model (SR: WIP bit0, WEL bit1, QE bit6 = 1).
          Every manual-mode frame is logged. Erase (D8) only allowed for the block 0xBF0000, page
          program (02) only at 0xBF0000 with <= 16 bytes; any other command from the new code
          (incl. 0x30, 0x01, 0x20, 0x60, 0xC7) is a hard failure. Fault injection: WREN ignored,
          erase stuck busy, erase ignored (protected), program stuck busy, partial program.
  GPIO    PIBC8 0xfcfe7020, PPR8 0xfcfe3220 (bit7 = PWRK level, reads 0 = "pressed" while PIBC8.7
          is off, like a disabled input buffer), P10 0xfcfe3028, PM10 0xfcfe3328 (reset 0 / 0xffff).
          LED (P10_3) = P10.3 && !PM10.3; every change is logged with its time.
  DSFR    0xfcff1808 (scenario value; loader clears IOKEEP), WRCSR 0xfcfe0004 (read-only, scenario).
  Any IO write by the new code other than P10 / PM10 / PIBC8 is a hard failure; WRCSR writes too.
  Time    stock PWRK loop: STOCK_WINDOW_S spread over its 0x4e000 polls; new code: 1 instruction =
          1 CPU cycle, each PMU cycle-counter read (hooked at ccnt_ret; Unicorn's PMU does not tick)
          adds PMU_STEP cycles. Iφ = 384 MHz.
  RAM     0x20000000..0x20a00000 pre-filled with a fixed pattern (stands for retained/undefined RAM),
          identical for the new and the stock run.
Stock comparison: the same scenario is run with the STOCK bootstrap on the flash as the new code left
it (i.e. booting the slot the marker selects now). RAM (all but the new code window and the loader
stack), SP at the jump, all GPIO/DSFR registers and the SPIBSC XIP registers must be identical.
"""
import hashlib
import json
import multiprocessing as mp
import os
import struct
import sys

from unicorn import *
from unicorn.arm_const import *

import bootsel705_asm as BA
from build705 import valid

OUT = sys.argv[1] if len(sys.argv) > 1 else "out"
FLASH, FSIZE = 0x18000000, 0x1000000
RAM, RSIZE = 0x20000000, 0xA00000
TAG = b"SX4075 V0.10-000"
CPU_HZ = BA.CPU_HZ
PMU_STEP = 1000
STOCK_WINDOW_S = 0.2                      # assumed duration of the stock 0x4e000-poll PWRK loop
STOCK_POLLS = 0x4E000
SYMS = BA.assemble()[2]
NEW_LO, NEW_HI = BA.RAM_BASE, BA.RAM_END
X_LO, X_HI = BA.XIP_CODE, BA.XIP_CODE + 0x100
STOCK_LOOP = (0x200048BC, 0x200048E4)
P10, PM10, PIBC8, PPR8, WRCSR, DSFR = BA.P10, BA.PM10, BA.PIBC8, BA.PPR8, BA.WRCSR, BA.DSFR
GPIO_ALLOWED = {P10, PM10, PIBC8}
XIP_REGS = (0x00, 0x04, 0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C, 0x50, 0x58, 0x5C, 0x68)

_PAT = None


def ram_pattern():
    global _PAT
    if _PAT is None:
        h = b""; i = 0
        while len(h) < RSIZE:
            h += hashlib.sha256(b"ram%d" % i).digest() * 64; i += 1
        _PAT = h[:RSIZE]
    return _PAT


class Fail(Exception):
    pass


class Sim:
    def __init__(self, flash, dsfr=0, wrcsr=0x1F, pwrk=lambda t: 1, pwrk_count=None, pmu_dead=False,
                 wren_ignored=False, erase_stuck=False, erase_ignored=False, pp_stuck=False,
                 pp_partial=None, erase_polls=25, pp_polls=3):
        self.flash = bytearray(flash)
        self.dsfr = dsfr
        self.wrcsr = wrcsr
        self.pwrk = pwrk
        self.pwrk_count = pwrk_count        # optional: level by index of new-code PPR8 read
        self.pmu_dead = pmu_dead
        self.wren_ignored = wren_ignored
        self.erase_stuck = erase_stuck
        self.erase_ignored = erase_ignored
        self.pp_stuck = pp_stuck
        self.pp_partial = pp_partial
        self.erase_polls = erase_polls
        self.pp_polls = pp_polls
        self.phase = "pre"                  # pre (stage-0/loader) -> new (bootsel..) -> lzss
        self.stock_polls = 0
        self.cyc = 0
        self.my_insns = 0
        self.valid_insns = 0
        self.pmu_reads = 0
        self.new_ppr_reads = 0
        self.io = {P10: 0, PM10: 0xFFFF, PIBC8: 0}
        self.io_w = []
        self.led_log = []
        self.sb = {}
        self.frames = []
        self.cur = None
        self.sr = 0x40
        self.busy = 0
        self.stuck = False
        self.manual = False
        self.dirty = set()
        self.violations = []
        self.done = None
        self.t_new = None

    # ---------------- time ----------------
    def t(self):
        return STOCK_WINDOW_S * min(self.stock_polls, STOCK_POLLS) / STOCK_POLLS + self.cyc / CPU_HZ

    def led(self):
        return bool(self.io.get(P10, 0) & 8) and not (self.io.get(PM10, 0xFFFF) & 8)

    def fail(self, msg):
        self.violations.append(msg)
        raise Fail(msg)

    # ---------------- SPI flash device (IS25LP128) ----------------
    def _close(self):
        f = self.cur; self.cur = None
        if f is None:
            return
        c = f["cmd"]
        self.frames.append(dict(f, t=round(self.t(), 4), phase=self.phase))
        if c == 0x06:
            if not self.wren_ignored:
                self.sr |= 2
        elif c == 0x04:
            self.sr &= ~2
        elif c == 0x05:
            pass
        elif c == 0x01 and self.phase == "pre":
            self.sr = (self.sr & ~0xFC) | (f["wr"][0] & 0xFC) if f["wr"] else self.sr
        elif c == 0xD8:
            a = f["addr"]
            if a != BA.MARKER_FLASH:
                self.fail("ERASE outside the marker block: 0x%x" % a)
            if not self.sr & 2:
                self.violations.append("D8 without WEL"); return
            self.sr &= ~2
            if self.erase_ignored:
                return                                   # protected: WEL reset, nothing happens
            if self.erase_stuck:
                self.sr |= 1; self.stuck = True; return  # WIP never clears, nothing erased
            s = a & ~0xFFFF
            self.flash[s:s + 0x10000] = b"\xff" * 0x10000
            self.dirty.add(s)
            self.sr |= 1; self.busy = self.erase_polls
        elif c == 0x02:
            a = f["addr"]; n = len(f["wr"])
            if not (a == BA.MARKER_FLASH and 0 < n <= 16):
                self.fail("PROGRAM outside 0xbf0000..0xbf000f: 0x%x+%d" % (a, n))
            if not self.sr & 2:
                self.violations.append("PP without WEL"); return
            self.sr &= ~2
            if self.pp_stuck:
                self.sr |= 1; self.stuck = True; return
            data = f["wr"][:self.pp_partial] if self.pp_partial is not None else f["wr"]
            for i, b in enumerate(data):
                self.flash[a + i] &= b
            self.dirty.add(a & ~0xFFFF)
            self.sr |= 1; self.busy = self.pp_polls
        else:
            self.fail("unexpected SPI command 0x%02x (phase %s)" % (c, self.phase))

    def _read_byte(self):
        if self.cur["cmd"] == 0x05:
            v = self.sr
            if self.busy and not self.stuck:
                self.busy -= 1
                if self.busy == 0:
                    self.sr &= ~1
            return v
        self.fail("read in frame 0x%02x" % self.cur["cmd"])

    def smcr(self, uc, v):
        if not v & 1:
            return
        enr = self.sb.get(0x30, 0)
        if self.cur is None:
            self.cur = dict(cmd=None, addr=None, rd=[], wr=[])
        if enr & 0x4000:
            self.cur["cmd"] = (self.sb.get(0x24, 0) >> 16) & 0xFF
        ade = (enr >> 8) & 0xF
        if ade:
            n = {0x7: 3, 0xF: 4}[ade]
            self.cur["addr"] = self.sb.get(0x28, 0) & ((1 << (8 * n)) - 1)
        nb = {0: 0, 0x8: 1, 0xC: 2, 0xF: 4}[enr & 0xF]
        if v & 4 and nb:
            val = 0
            for i in range(nb):
                val |= self._read_byte() << (8 * i)
            self.sb[0x38] = val; self.cur["rd"].append(val)
        if v & 2 and nb:
            w = self.sb.get(0x40, 0)
            self.cur["wr"] += [(w >> (8 * i)) & 0xFF for i in range(nb)]
        if not v & 0x100:
            self._close()

    def sb_read(self, uc, off, size):
        if off == 0x48:
            return 1 | self.sb.get(0x48, 0)               # TEND
        return self.sb.get(off, 0)

    def sb_write(self, uc, off, size, val):
        self.sb[off] = val
        if off == 0x00:
            md = bool(val & 0x80000000)
            if md and not self.manual:
                self.manual = True
                uc.mem_protect(FLASH, FSIZE, UC_PROT_NONE)
            elif not md and self.manual:
                self.manual = False
                uc.mem_protect(FLASH, FSIZE, UC_PROT_ALL)
                for s in sorted(self.dirty):
                    uc.mem_write(FLASH + s, bytes(self.flash[s:s + 0x10000]))
                self.dirty.clear()
                uc.mem_protect(FLASH, FSIZE, UC_PROT_READ | UC_PROT_EXEC)
        elif off == 0x20:
            if not self.manual:
                self.fail("SMCR while not in manual mode")
            self.smcr(uc, val)

    def hi_read(self, uc, off, size, ud):
        a = 0x3FE00000 + off
        if 0x3FEFA000 <= a < 0x3FEFB000:
            return self.sb_read(uc, a - 0x3FEFA000, size)
        return 0

    def hi_write(self, uc, off, size, val, ud):
        a = 0x3FE00000 + off
        if 0x3FEFA000 <= a < 0x3FEFB000:
            return self.sb_write(uc, a - 0x3FEFA000, size, val)

    # ---------------- CPG / WDT / GPIO / deep standby 0xfcf00000 ----------------
    def io_read(self, uc, off, size, ud):
        a = 0xFCF00000 + off
        if a == WRCSR:
            return self.wrcsr
        if a == DSFR:
            return self.dsfr
        if a == PPR8:
            if self.phase == "pre":
                self.stock_polls += 1
            else:
                self.new_ppr_reads += 1
            if not self.io.get(PIBC8, 0) & 0x80:
                return 0
            if self.pwrk_count is not None and self.phase != "pre":
                lvl = self.pwrk_count(self.new_ppr_reads)
            else:
                lvl = self.pwrk(self.t())
            return (lvl & 1) << 7
        return self.io.get(a, 0)

    def io_write(self, uc, off, size, val, ud):
        a = 0xFCF00000 + off
        self.io_w.append((self.phase, a, size, val))
        if a == WRCSR:
            self.fail("WRCSR written")
        if self.phase == "new" and a not in GPIO_ALLOWED:
            self.fail("IO write by new code to 0x%x" % a)
        before = self.led()
        if a == DSFR:
            self.dsfr = val & 0xFFFF
        self.io[a] = val & (0xFFFF if size == 2 else 0xFF if size == 1 else 0xFFFFFFFF)
        if self.led() != before:
            self.led_log.append((round(self.t(), 3), int(self.led())))

    # ---------------- run ----------------
    def run(self, max_seconds=1500):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
        self.uc = uc
        uc.mem_map(FLASH, FSIZE, UC_PROT_ALL)
        uc.mem_write(FLASH, bytes(self.flash))
        uc.mem_protect(FLASH, FSIZE, UC_PROT_READ | UC_PROT_EXEC)
        uc.mem_map(RAM, RSIZE, UC_PROT_ALL)
        uc.mem_write(RAM, ram_pattern())
        uc.mmio_map(0x3FE00000, 0x200000, self.hi_read, None, self.hi_write, None)
        uc.mmio_map(0xFCF00000, 0x100000, self.io_read, None, self.io_write, None)

        def blk(uc, addr, size, ud):
            n = size // 4
            self.my_insns += n; self.cyc += n
        uc.hook_add(UC_HOOK_BLOCK, blk, None, NEW_LO, NEW_HI - 1)

        def xblk(uc, addr, size, ud):
            n = size // 4
            self.my_insns += n; self.cyc += n; self.valid_insns += n
        uc.hook_add(UC_HOOK_BLOCK, xblk, None, X_LO, X_HI - 1)

        def ccnt(uc, addr, size, ud):
            self.pmu_reads += 1
            if not self.pmu_dead:
                lr = uc.reg_read(UC_ARM_REG_LR)
                # status polls inside wait_wip are modelled as 1 ms apart (coarser clock for the
                # 8 s WIP timeout; real RDSR polls are a few us apart)
                self.cyc += CPU_HZ // 1000 if SYMS["wait_wip"] <= lr < SYMS["wp_to"] else PMU_STEP
                uc.reg_write(UC_ARM_REG_R0, self.cyc & 0xFFFFFFFF)
            else:
                uc.reg_write(UC_ARM_REG_R0, 0x12345678)
        if "ccnt_ret" in SYMS:
            uc.hook_add(UC_HOOK_CODE, ccnt, None, SYMS["ccnt_ret"], SYMS["ccnt_ret"])

        def enter_new(uc, addr, size, ud):
            if self.phase == "pre":
                self.phase = "new"; self.t_new = self.t()
        uc.hook_add(UC_HOOK_CODE, enter_new, None, NEW_LO, NEW_LO)          # new bootsel entry
        uc.hook_add(UC_HOOK_CODE, enter_new, None, 0x200045F4, 0x200045F4)  # stock slot select

        def lzss(uc, addr, size, ud):
            if self.phase != "lzss":
                self.phase = "lzss"
                self.lzss_args = (uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1), uc.reg_read(UC_ARM_REG_R2),
                                  uc.reg_read(UC_ARM_REG_SP), uc.reg_read(UC_ARM_REG_LR))
        uc.hook_add(UC_HOOK_CODE, lzss, None, BA.ST_LZSS, BA.ST_LZSS)

        def at_app(uc, addr, size, ud):
            self.done = dict(sp=uc.reg_read(UC_ARM_REG_SP), cpsr=uc.reg_read(UC_ARM_REG_CPSR))
            uc.emu_stop()
        uc.hook_add(UC_HOOK_CODE, at_app, None, 0x20005000, 0x20005000)

        def bad(uc, access, addr, size, value, ud):
            self.violations.append("bad mem access %d at 0x%x pc=0x%x manual=%s" %
                                   (access, addr, uc.reg_read(UC_ARM_REG_PC), self.manual))
            return False
        uc.hook_add(UC_HOOK_MEM_INVALID, bad)

        def intr(uc, no, ud):
            self.violations.append("exception %d pc=0x%x" % (no, uc.reg_read(UC_ARM_REG_PC)))
            uc.emu_stop()
        uc.hook_add(UC_HOOK_INTR, intr)
        uc.reg_write(UC_ARM_REG_CPSR, 0x1D3)
        try:
            uc.emu_start(FLASH, 0, timeout=max_seconds * 1000000)
        except UcError as e:
            self.violations.append("UcError %s pc=0x%x" % (e, uc.reg_read(UC_ARM_REG_PC)))
        except Fail as e:
            self.violations.append("stopped: %s" % e)
        if self.done is None and not self.violations:
            self.violations.append("did not reach 0x20005000 (timeout?) pc=0x%x" % uc.reg_read(UC_ARM_REG_PC))
        return self

    def ram(self, a, n):
        return bytes(self.uc.mem_read(a, n))

    def ram_digest(self):
        h = hashlib.md5()
        # excluded: the patched `bl` word 0x20004944, the new code window 0x200049bc..0x20004f00 and the
        # loader stack 0x20840000..0x2084b000 (SP at the jump is compared separately)
        for a, b in ((0x20000000, 0x20004944), (0x20004948, 0x200049BC), (0x20004F00, 0x20840000),
                     (0x2084B000, RAM + RSIZE)):
            h.update(self.ram(a, b - a))
        return h.hexdigest()

    def state(self):
        return dict(ram=self.ram_digest(), sp=self.done and self.done["sp"],
                    io={hex(k): v for k, v in sorted(self.io.items())}, dsfr=self.dsfr,
                    xipregs={hex(r): self.sb.get(r, 0) for r in XIP_REGS})


# ---------------------------------------------------------------- scenarios
def load(n):
    return open(n, "rb").read()


_FL = {}


def base_flash():
    if "base" not in _FL:
        _FL["base"] = load("dump1.bin")
        _FL["sA"] = load(os.path.join(OUT, "slot_stock.bin"))
        _FL["sB"] = load(os.path.join(OUT, "slot_14B.bin"))
    return _FL


def broken(slot, how):
    s = bytearray(slot)
    if how == "trunc":                       # csz 0x100 too small: decodes fine, count parse overruns csz
        csz = struct.unpack_from("<I", s, 0)[0]
        struct.pack_into("<I", s, 0, csz - 0x100)
    elif how == "erased":
        s[:] = b"\xff" * len(s)
    elif how == "osz_big":                   # osz beyond the RW .data base
        struct.pack_into("<I", s, 4, BA.OSZ_MAX + 4)
    return bytes(s)


def mk_flash(boot, marker="B", A="stock", B="14B"):
    F = base_flash()
    f = bytearray(F["base"])
    f[0:0x10000] = boot
    f[0x10000:0x600000] = F["sA"] if A == "stock" else broken(F["sA"], A)
    f[0x600000:0xBF0000] = F["sB"] if B == "14B" else broken(F["sB"], B)
    f[0xBF0000:0xC00000] = b"\xff" * 0x10000
    if marker == "B":
        f[0xBF0000:0xBF0010] = TAG
    elif isinstance(marker, bytes):
        f[0xBF0000:0xBF0000 + len(marker)] = marker
    assert f[0xC00000:] == F["base"][0xC00000:]
    return bytes(f)


HOLD = lambda t1: (lambda t: 0 if t < t1 else 1)
REL = lambda t: 1
LOW = lambda t: 0
ER, PP = (0xD8, 0xBF0000), (0x02, 0xBF0000)
WAKE = 0x8400            # IOKEEP + PWRK wake (DSFR bit 10)
COLD, WOVF = 0x1F, 0xDF

# name: (flash kwargs, dsfr, wrcsr, pwrk, sim opts, expect)
#   expect: img (stock/14B/refA/refB), writes, marker (ff/tag/partial), led (final LED on?),
#           blink (LED blinked by the new code), stock (identical to the stock bootstrap run)
def E(img, writes=(), marker=None, led=False, blink=False, stock=True, ppr0=False):
    return dict(img=img, writes=list(writes), marker=marker, led=led, blink=blink, stock=stock, ppr0=ppr0)


SC = {
    # ---- no trigger: must equal the stock bootstrap ----
    "cold_rel_markerA":   (dict(marker="A"), 0, COLD, REL, {}, E("stock", marker="ff")),
    "cold_rel_markerB":   (dict(), 0, COLD, REL, {}, E("14B", marker="tag")),
    "wake_tap_markerA":   (dict(marker="A"), WAKE, COLD, HOLD(0.05), {}, E("stock", marker="ff", led=False)),
    "wake_tap_markerB":   (dict(), WAKE, COLD, HOLD(0.05), {}, E("14B", marker="tag", led=False)),
    "wake_short_markerA": (dict(marker="A"), WAKE, COLD, HOLD(0.5), {}, E("stock", marker="ff", led=True)),
    "wake_short_markerB": (dict(), WAKE, COLD, HOLD(0.5), {}, E("14B", marker="tag", led=True)),
    "wake_rel_after_stock_window": (dict(), WAKE, COLD, HOLD(0.2001), {}, E("14B", marker="tag", led=True)),
    "t1_2.9s_markerA":    (dict(marker="A"), WAKE, COLD, HOLD(2.9), {}, E("stock", marker="ff", led=True)),
    "t1_2.9s_markerB":    (dict(), WAKE, COLD, HOLD(2.9), {}, E("14B", marker="tag", led=True)),
    "t2_2.9s_markerA":    (dict(marker="A"), 0, COLD, HOLD(2.9), {}, E("stock", marker="ff")),
    "t2_2.9s_markerB":    (dict(), 0, COLD, HOLD(2.9), {}, E("14B", marker="tag")),
    "wdt_hold_markerA":   (dict(marker="A"), 0, WOVF, LOW, {}, E("stock", marker="ff", ppr0=True)),
    "wdt_hold_markerB":   (dict(), 0, WOVF, LOW, {}, E("14B", marker="tag", ppr0=True)),
    "wdt_wake_hold_markerB": (dict(), WAKE, WOVF, LOW, {}, E("14B", marker="tag", led=True, ppr0=True)),
    "otherwake_hold_markerB": (dict(), 0xA000, COLD, LOW, {}, E("14B", marker="tag", ppr0=True)),
    "iokeep_only_hold_markerA": (dict(marker="A"), 0x8000, COLD, LOW, {}, E("stock", marker="ff", ppr0=True)),
    "marker_partial":     (dict(marker=TAG[:15]), 0, COLD, REL, {}, E("stock", marker="partial")),
    # ---- T1: POWER wake, held >= 3 s ----
    "t1_3.5s_B_to_A":     (dict(), WAKE, COLD, HOLD(3.5), {}, E("stock", [ER], "ff", led=True, blink=True)),
    "t1_3.5s_A_to_B":     (dict(marker="A"), WAKE, COLD, HOLD(3.5), {}, E("14B", [ER, PP], "tag", led=True, blink=True)),
    "t1_forever_B_to_A":  (dict(), WAKE, COLD, LOW, {}, E("stock", [ER], "ff", led=True, blink=True)),
    "t1_forever_A_to_B":  (dict(marker="A"), WAKE, COLD, LOW, {}, E("14B", [ER, PP], "tag", led=True, blink=True)),
    # ---- T2: power-on reset, held >= 3 s ----
    "t2_3.5s_B_to_A":     (dict(), 0, COLD, HOLD(3.5), {}, E("stock", [ER], "ff", blink=True)),
    "t2_3.5s_A_to_B":     (dict(marker="A"), 0, COLD, HOLD(3.5), {}, E("14B", [ER, PP], "tag", blink=True)),
    "t2_forever_A_to_B":  (dict(marker="A"), 0, COLD, LOW, {}, E("14B", [ER, PP], "tag", blink=True)),
    # ---- trigger but the other slot is invalid: no writes ----
    "t1_toggle_but_A_invalid": (dict(A="trunc"), WAKE, COLD, HOLD(3.5), {}, E("14B", marker="tag", led=True, blink=True)),
    "t2_toggle_but_B_invalid": (dict(marker="A", B="trunc"), 0, COLD, HOLD(3.5), {}, E("stock", marker="ff", blink=True)),
    # ---- fallback ----
    "fallback_B_trunc_to_A":  (dict(B="trunc"), 0, COLD, REL, {}, E("stock", [ER], "ff")),
    "fallback_B_erased_to_A": (dict(B="erased"), WAKE, COLD, HOLD(0.5), {}, E("stock", [ER], "ff", led=True)),
    "fallback_A_trunc_to_B":  (dict(marker="A", A="trunc"), 0, COLD, REL, {}, E("14B", [ER, PP], "tag")),
    "fallback_A_oszbig_to_B": (dict(marker="A", A="osz_big"), WAKE, COLD, HOLD(0.5), {}, E("14B", [ER, PP], "tag", led=True)),
    "both_invalid_markerA":   (dict(marker="A", A="trunc", B="trunc"), 0, COLD, REL, {}, E("stock", marker="ff")),   # trunc only shrinks csz: image decodes unchanged
    "both_invalid_markerB":   (dict(A="trunc", B="trunc"), 0, COLD, REL, {}, E("14B", marker="tag")),
    # ---- flash failures ----
    "wren_ignored_toB":   (dict(marker="A"), WAKE, COLD, HOLD(3.5), dict(wren_ignored=True), E("stock", [], "ff", led=True, blink=True)),
    "erase_stuck_toB":    (dict(marker="A"), WAKE, COLD, HOLD(3.5), dict(erase_stuck=True), E("stock", [ER], "ff", led=True, blink=True, stock=False)),
    "erase_stuck_toA":    (dict(B="trunc"), 0, COLD, REL, dict(erase_stuck=True), E("14B", [ER], "tag", stock=False)),
    "erase_ignored_toA":  (dict(), WAKE, COLD, HOLD(3.5), dict(erase_ignored=True), E("14B", [ER], "tag", led=True, blink=True)),
    "pp_stuck_toB":       (dict(marker="A"), 0, COLD, HOLD(3.5), dict(pp_stuck=True), E("stock", [ER, PP], "ff", blink=True, stock=False)),
    "pp_partial8_toB":    (dict(marker="A"), WAKE, COLD, HOLD(3.5), dict(pp_partial=8), E("stock", [ER, PP], "partial", led=True, blink=True)),
    # ---- PMU cycle counter frozen: iteration caps end every delay ----
    "pmu_frozen_cold":    (dict(), 0, COLD, REL, dict(pmu_dead=True), E("14B", marker="tag")),
    "pmu_frozen_wake_short": (dict(marker="A"), WAKE, COLD, LOW, dict(pmu_dead=True, pwrk_count=lambda n: 0 if n <= 2 else 1),
                              E("stock", marker="ff", led=True)),
}


def run_one(boot, fl, dsfr, wrcsr, pw, opts, flash=None):
    flash = flash if flash is not None else mk_flash(boot, **fl)
    s = Sim(flash, dsfr=dsfr, wrcsr=wrcsr, pwrk=pw, **opts).run()
    return s, flash


def scenario(name, boot_path=None):
    fl, dsfr, wrcsr, pw, opts, ex = SC[name]
    boot_new = load(boot_path or os.path.join(OUT, "bootstrap_705ab.bin"))
    boot_st = load(os.path.join(OUT, "bootstrap_stock.bin"))
    s, flash = run_one(boot_new, fl, dsfr, wrcsr, pw, opts)
    res = dict(name=name, violations=s.violations, reached_app=s.done is not None, my_insns=s.my_insns,
               valid_insns=s.valid_insns, sim_s=round(s.t(), 3), t_new=s.t_new and round(s.t_new, 3),
               new_ppr_reads=s.new_ppr_reads, pmu_reads=s.pmu_reads,
               marker_after=bytes(s.flash[0xBF0000:0xBF0010]).hex(), led_final=int(s.led()),
               led_changes=len([x for x in s.led_log if x[0] >= (s.t_new or 0)]),
               led_log=(s.led_log[:6] + ["..."] + s.led_log[-2:]) if len(s.led_log) > 8 else s.led_log,
               pibc8=hex(s.io.get(PIBC8, 0)), p10=hex(s.io.get(P10, 0)), pm10=hex(s.io.get(PM10, 0)),
               cmds=sorted({"%02x" % f["cmd"] for f in s.frames if f["phase"] == "new"}))
    mst = load(os.path.join(OUT, "main_stock.bin")); m14 = load(os.path.join(OUT, "main_14B.bin"))
    if s.done:
        res["sp_at_jump"] = hex(s.done["sp"])
        res["lzss_args"] = [hex(x) for x in s.lzss_args]
        img = s.ram(0x20005000, len(m14))
        res["loaded"] = "14B" if img == m14 else ("stock" if s.ram(0x20005000, len(mst)) == mst else "other")
        if res["loaded"] == "other":
            from icom_rza1_decode import lzss_decompress
            for tag, base in (("refA", 0x10000), ("refB", 0x600000)):
                csz, osz = struct.unpack_from("<II", flash, base + 4 - 4)
                ref, _ = lzss_decompress(flash[base + 8:base + 0x252000], osz)
                if s.ram(0x20005000, osz) == ref:
                    res["loaded"] = tag
    writes = [(f["cmd"], f["addr"]) for f in s.frames if f["cmd"] in (0xD8, 0x02)]
    res["writes"] = ["%02x@%06x" % w for w in writes]
    ok = not s.violations and s.done is not None and res.get("loaded") == ex["img"] and writes == ex["writes"]
    mk = {"ff": "ff" * 16, "tag": TAG.hex()}
    if ex["marker"] == "partial":
        ok &= res["marker_after"] not in (mk["ff"], mk["tag"])
    else:
        ok &= res["marker_after"] == mk[ex["marker"]]
    says_b = bytes(s.flash[0xBF0000:0xBF0010]) == TAG
    booted_b = res.get("loaded") in ("14B", "refB")
    res["booted_matches_marker"] = says_b == booted_b
    ok &= says_b == booted_b
    ok &= res["led_final"] == int(ex["led"])
    ok &= (res["led_changes"] >= 2) if ex["blink"] else (res["led_changes"] == 0)
    if ex["ppr0"]:
        ok &= s.new_ppr_reads == 0
    if s.done:
        # stock bootstrap on the flash as the new code left it, same inputs
        fst = bytearray(s.flash); fst[0:0x10000] = boot_st
        st, _ = run_one(boot_st, None, dsfr, wrcsr, pw, {k: v for k, v in opts.items() if k == "pwrk_count"},
                        flash=bytes(fst))
        a, b = s.state(), (st.state() if st.done else None)
        res["stock_run_ok"] = st.done is not None and not st.violations
        if b:
            res["identical_to_stock"] = {k: a[k] == b[k] for k in a}
            res["sm_regs_diff"] = {hex(r): (hex(s.sb.get(r, 0)), hex(st.sb.get(r, 0))) for r in (0x24, 0x28, 0x30, 0x40)
                                   if s.sb.get(r, 0) != st.sb.get(r, 0)}
            same = all(res["identical_to_stock"].values())
            res["stock_equal"] = same
            if ex["stock"]:
                ok &= same
            else:   # failure-injection runs: still require identical ports/LED/XIP registers
                ok &= all(res["identical_to_stock"][k] for k in ("io", "dsfr", "xipregs", "sp"))
        else:
            ok = False
    res["pass"] = bool(ok)
    return res


ALL = list(SC)


def _sc(args):
    return scenario(*args)


if __name__ == "__main__":
    which = sys.argv[2:] or ALL
    with mp.Pool(min(len(which), 30)) as p:
        results = p.map(_sc, [(w,) for w in which])
    for r in results:
        print(("PASS " if r["pass"] else "FAIL ") + json.dumps(r))
    json.dump(dict(results=results), open(os.path.join(OUT, "emu_results.json"), "w"), indent=1)
    print("TOTAL %d/%d PASS" % (sum(r["pass"] for r in results), len(results)))
