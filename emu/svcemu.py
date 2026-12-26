#!/usr/bin/env python3
"""open705 emulator harness (Unicorn): IC-705 main CPU (RZ/A1H) with the peripherals the bootloader
uses. Runs the REAL chain: reset vector -> start code in flash block 0 (the bootloader's own, or ICOM's
stage / the old A/B stage when such a block 0 is in the flash image) -> LZSS -> jump 0x20005000 ->
bootloader body -> (hand-over) firmware-main.

Models (all register-level, written from the same sources as the firmware - see docs/HW_FACTS.md -
so they prove the LOGIC of the image, not the hardware):
  flash    16 MiB at 0x18000000; PROT_NONE while SPIBSC is in manual mode (any XIP access then is a
           violation). IS25LP128 command model: 9F 05 06 04 D8 02 03 only - any other command and any
           status-register write is a violation. Bootloader region 0x000000-0x0FFFFF: every erase /
           program there is a violation unless the test set allow_bl (blupdate, Restore ICOM); the one
           exception is the state block 0x0F0000 (programs always; erases with allow_bl only).
           Power-cut injection: cut_after_ops = N stops the machine at the N-th erase / program
           command, which is left half done (cut_torn) - .ops is the full list for offline replays.
  SPIBSC0  0x3FEFA000 (CMNCR mode bit, SMCR/SMCMR/SMADR/SMENR/SMRDR0/SMWDR0, CMNSR.TEND)
  SDHI0    0xE804E000 + an SD card (SDHC) backed by a disk image; optional "no card".
  GPIO     Pn/PSRn/PPRn/PMn/PMCn/PFCn/.../PIBCn; LED = P10_3 output high; PWRK = PPR8.7 (low = pressed)
  CPG/WDT  STBCRn stored; WDT start (stock reset sequence) = reset event; DSFR, WRCSR
  UI board the LCD (VDC5 ch0), SCIF3 and the sub-CPU behind it: emu/uimodel/board.py, attached to every
           machine (ui=True) because the image's display step talks to them at every start
  other    models registered with add_mmio() (USB0 lives in emu/usbmodel/)
Phases: "boot" (start code), "svc" (bootloader body), "fwm" (after the hand-over: fwm_jump reached;
.handover = CPU + pin state at that instant). IO policy in the "svc" phase: every write must be on the allow-list (register + changed bits);
everything else is recorded in .violations (PWRS, RIIC, RSPI, ... must never appear; on SCIF3 the
sub-CPU model accepts wake / standby / backlight frames only).
Exceptions: Unicorn does not deliver CPU exceptions; the harness injects undef (incl. udf reported
as invalid instruction)/svc/bkpt/abort entries and IRQs (from machine.gic, if a model registered
one) so the image's own vectors run. Time: virtual 384 MHz cycle counter advanced per read of
the PMU counter (hooked at ccnt_ret of the boot stage and of the image)."""
import hashlib
import os
import struct
import sys

from unicorn import *
from unicorn import UC_HOOK_INSN_INVALID
from unicorn.arm_const import *

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bootsel705_asm as BA

FLASH, FSIZE = 0x18000000, 0x1000000
RAM, RSIZE = 0x20000000, 0xA00000
TAG = b"SX4075 V0.10-000"
CPU_HZ = 384_000_000
LOAD = 0x20005000
BOOT_SYMS = BA.assemble()[2]


def load_syms(path):
    s = {}
    for ln in open(path):
        p = ln.split()
        if len(p) == 3:
            s[p[2]] = int(p[0], 16)
    return s


class Reset(Exception):
    pass


# ------------------------------------------------------------------ SD card + SDHI0
class SDCard:
    def __init__(self, image, present=True):
        self.img = image                    # bytearray
        self.present = present
        self.rca = 0x1234
        self.acmd = False
        self.ready_polls = 2
        self.reads = self.writes = 0
        self.fail_writes = False        # write-protected / dying card: every write command fails
        self.bre_delay = 0              # slow card: SD_INFO2 polls before a read block becomes ready
        self.hs = False                 # (v89) CMD6 SWITCH_FUNC answered, high-speed function offered (False: CMD6 times out, as before)
        self.hs_bad = False             # (v89) high speed accepted, but reads at SD_CLK = P1/2 (SD_CLK_CTRL DIV 0) come back corrupted
        self.hs_on = False              # (v89) the card was switched to high speed
        self.busy_s = 0.0               # (v90) every busy_every-th write command: the card stays busy (programming) this long - real cards take
        self.busy_every = 1             #       up to 250 ms (SDHC) / 500 ms (SDXC) now and then (SD spec write timeout)
        self.mb_writes = 0
        self.ready = True               # (v91) initialised (CMD3 done since power-up); insert() clears it

    def csd(self):
        c_size = len(self.img) // (512 * 1024) - 1
        v = (1 << 126) | (0x0E << 112) | (0x32 << 96) | (0x5B5 << 84) | (9 << 80) | (c_size << 48) | (1 << 46) | (0x7F << 39) | (2 << 26) | (9 << 22) | 1
        return v


class SDHI:
    BASE, SIZE = 0xE804E000, 0x100

    def __init__(self, m, card):
        self.m, self.card = m, card
        self.r = {}
        self.info1 = 0x0020 if card.present else 0
        self.info2 = 0x2000
        self.resp = 0
        self.rd = None          # (bytearray data, pos)
        self.wr = None          # (lba, nblocks, buffer)
        self.blocks_left = 0
        self.bre_wait = 0
        self.acc_at = None               # (v90) emulated time when a write's busy ends (card.busy_s)
        self.cmdlog = []

    def eject(self):
        """the card is pulled: SD_CD state low, "removal" latched (SD_INFO1 bit 3)"""
        self.card.present = False
        self.rd = self.wr = None
        self.info1 = (self.info1 & ~0x0020) | 0x0008

    def insert(self, card):
        """a card is pushed in: SD_CD state high, "insertion" latched (SD_INFO1 bit 4)"""
        card.present = True; card.acmd = False; card.ready_polls = 2
        card.ready = False; card.hs_on = False          # (v91) a card pushed in was unpowered: idle state, default speed, it needs the whole init again
        self.card = self.m.card = card
        self.info1 |= 0x0030

    def read(self, a, size):
        o = a - self.BASE
        if o == 0x1C:
            if self.acc_at is not None and self.m.t() >= self.acc_at: self.acc_at = None; self.info1 |= 4
            return self.info1
        if o == 0x1E:
            if self.bre_wait > 0:
                self.bre_wait -= 1
                if self.bre_wait == 0: self.info2 |= 0x100
            return self.info2 | 0x2000
        if 0x0C <= o < 0x1C:
            if size == 4: return (self.resp >> (8 * (o - 0x0C))) & 0xFFFFFFFF
            return (self.resp >> (8 * (o - 0x0C))) & 0xFFFF
        if o == 0x30:
            if not self.rd: self.m.violation("SD_BUF0 read without data"); return 0
            data, pos = self.rd
            v = struct.unpack_from("<I", data, pos)[0]; pos += 4
            self.rd = (data, pos)
            if len(data) < 512:                 # (v89) a short data block (CMD6 status: 64 bytes)
                if pos >= len(data): self.rd = None; self.info1 |= 4
                return v
            if self.card.hs_bad and (self.r.get(0x24, 0) & 0xFF) == 0: v ^= 0x00010000   # (v89: a card / board that fails at 32 MHz)
            if pos % 512 == 0:
                self.blocks_left -= 1
                if pos >= len(data): self.rd = None; self.info1 |= 4
                else: self._ready()
            return v
        return self.r.get(o, 0)

    def write(self, a, size, v):
        o = a - self.BASE
        if o == 0x1C: self.info1 &= v | (self.info1 & 0x0020); return
        if o == 0x1E: self.info2 &= v; return
        if o == 0xE0 and (v & 1) and not (self.r.get(o, 7) & 1) and self.card.present:
            self.info1 |= 0x0010            # leaving the soft reset: card detect reports the inserted card again (as QEMU's sdhi.c)
        if o == 0x30:
            if not self.wr: self.m.violation("SD_BUF0 write without command"); return
            lba, n, buf = self.wr
            buf += struct.pack("<I", v)
            if len(buf) % 512 == 0:
                if len(buf) >= n * 512:
                    self.card.img[lba * 512:lba * 512 + len(buf)] = buf
                    self.card.writes += n; self.wr = None; self.card.mb_writes += 1
                    if self.card.busy_s and self.card.mb_writes % self.card.busy_every == 0: self.acc_at = self.m.t() + self.card.busy_s   # (v90) the card programs: DAT0 busy, access end later
                    else: self.info1 |= 4
                else: self.info2 |= 0x200
            return
        self.r[o] = v
        if o == 0x00: self.command(v)
        if o == 0xE0 and v == 6: self.rd = self.wr = None

    def _ready(self):
        if self.card.bre_delay: self.bre_wait = self.card.bre_delay
        else: self.info2 |= 0x100

    def command(self, c):
        card = self.card
        arg = self.r.get(4, 0) | self.r.get(6, 0) << 16
        idx = c & 0x3F
        acmd = card.acmd and (c & 0x40)
        self.cmdlog.append((("A" if acmd else "") + "CMD%d" % idx, arg))
        card.acmd = False
        if not card.present:
            self.info2 |= 0x40; return          # response timeout
        R1 = 0x900
        if acmd:
            if idx == 41:
                card.ready_polls -= 1
                self.resp = 0xC0FF8000 if card.ready_polls <= 0 else 0x00FF8000
            elif idx in (6, 42, 23): self.resp = R1
            else: self.info2 |= 0x40; return
        elif idx == 0: self.resp = 0
        elif idx == 8: self.resp = arg & 0xFFF
        elif idx == 55: card.acmd = True; self.resp = R1 | 0x20
        elif idx == 2: self.resp = 0x1234567890ABCDEF1234567890ABCD
        elif idx == 3: self.resp = card.rca << 16 | 0x500; card.ready = True
        elif idx == 9: self.resp = card.csd() >> 8
        elif idx == 6 and card.hs and (c & 0x1C00) == 0x1C00:                  # (v89) CMD6 SWITCH_FUNC, extended mode R1 + 64-byte read
            st = bytearray(64); st[0:2] = b"\x00\x64"; st[13] = 0x03           # max current; group 1 supports functions 0 and 1
            fn = arg & 0xF
            if arg & 0x80000000 and fn == 1: card.hs_on = True
            st[16] = (fn if fn in (0, 1) else 0xF) & 0xF
            self.rd = (bytes(st), 0); self.resp = R1; self._ready()
        elif idx in (7, 16, 13, 12): self.resp = R1
        elif idx in (17, 18) and not card.ready: self.info2 |= 0x40; return
        elif idx in (17, 18):
            n = 1 if idx == 17 else self.r.get(0x0A, 1)
            if (arg + n) * 512 > len(card.img): self.info2 |= 0x40; return
            self.rd = (bytes(card.img[arg * 512:(arg + n) * 512]), 0); card.reads += n
            self.resp = R1; self._ready()
        elif idx in (24, 25) and not card.ready: self.info2 |= 0x40; return    # (v91) a card just pushed in answers nothing before CMD0 / ACMD41 / CMD3
        elif idx in (24, 25):
            n = 1 if idx == 24 else self.r.get(0x0A, 1)
            if (arg + n) * 512 > len(card.img) or card.fail_writes: self.info2 |= 0x40; return
            self.wr = (arg, n, bytearray()); self.resp = R1; self.info2 |= 0x200
        else:
            self.info2 |= 0x40; return
        self.info1 |= 1


# ------------------------------------------------------------------ machine
_CTR_OFF = []
def _emu_counter_offset():
    """byte offset of Unicorn's uc_struct.emu_counter: the instructions counted in the current emu_start (the field its count= limit
    is checked against; count hook first in the hook list, so a hook that stops at an instruction finds it counted, not executed).
    Unicorn 2.0.1 (the Dockerfile pin) has no API for it: found once per process on a scratch engine as the one uint64 pair
    (counter, limit) reading (N + 1, N) after runs of N = 12345 and 777 instructions. Not found = refuse to run (no silent fallback)."""
    if not _CTR_OFF:
        import ctypes
        u = Uc(UC_ARCH_ARM, UC_MODE_ARM); u.mem_map(0x10000, 0x1000)
        u.mem_write(0x10000, struct.pack("<II", 0xE2800001, 0xEAFFFFFD))         # add r0, r0, #1 ; b .-4
        snaps = []
        for n in (12345, 777):
            u.emu_start(0x10000, 0, count=n); snaps.append((n, ctypes.string_at(u._uch.value, 0x2000)))
        hits = [o for o in range(0, 0x2000 - 16, 8) if all(struct.unpack_from("<QQ", b, o) == (n + 1, n) for n, b in snaps)]
        if len(hits) != 1: raise RuntimeError("Unicorn's executed-instruction counter not found (%s): the time base needs it" % hits)
        _CTR_OFF.append(hits[0])
    return _CTR_OFF[0]


class Machine:
    # -------- virtual time (20261221v86). ONE time base: self.cycles (CPU_HZ). It moves by
    #   (1) instructions actually executed x self.cyc_per_insn (0 here: the service image's own clock moves only on counter reads;
    #       the rigs set it - emu/diag/rig.py 8, emu/uimodel/uirig.py 8 while a probe runs, self.insn_gate), counted by Unicorn
    #       itself (_emu_counter_offset) and folded in whenever the time is read: a counter read or a model inside a chunk sees
    #       the instructions run so far in that chunk, a chunk that stops early (held IRQ, XIP eviction, exception, a test's hook)
    #       is charged only what it ran;
    #   (2) ccnt_step per cycle-counter read (ccnt hook: the busy-wait shortcut);
    #   (3) the explicit waits of the models (m.cycles += ...).
    # Until v85 (1) was `chunk x 8` per chunk, added by the rigs at their until-check: what the firmware measured between two counter
    # reads depended on where the chunk boundaries fell (the code layout), and an early stop cost a whole chunk (fw-ui wfall_perf,
    # fw-boot handover DCLK, fw-dec3 js8_slow, fw-jtty windows flipped between v84 and v85). Test: emu/fw/test_fw_rigtime.py.
    _in_emu = False
    @property
    def cycles(self):
        if self._in_emu: self._sync_insns()
        return self._cycles
    @cycles.setter
    def cycles(self, v): self._cycles = v

    def _sync_insns(self):
        n = self._ctr.value - 1 - self._ctr_done            # executed so far in this emu_start (the current instruction is counted, not run)
        if n <= 0: return
        self._ctr_done += n; self.insns += n
        c = self.cyc_per_insn
        if c and (self.insn_gate is None or self.insn_gate()):
            self._cycles += n * c; self.insn_cycles += n * c

    # (address, mask of bits the service image may change) for 16-bit port registers
    def __init__(self, flash, card=None, syms=None, pwrk=lambda t: 1, dsfr=0, wrcsr=0x1F, flash_id=(0x9D, 0x60, 0x18),
                 ccnt_step=CPU_HZ // 20000, usb=True, verbose=False, unmapped=(), ui=True, boot_ccnt_ret=None):
        if boot_ccnt_ret is None and bytes(flash[0x400:0x408]) == b"OPEN705B":      # our own start code in block 0
            bs = os.path.join(os.path.dirname(HERE), "build", "boot.sym")
            if os.path.exists(bs): boot_ccnt_ret = load_syms(bs)["ccnt_ret"]
        self.boot_ccnt_ret = boot_ccnt_ret   # cycle-counter hook address of the stage in flash block 0 (default: A/B stage)
        self.allow_bl = False                # test permits writes to the bootloader region (blupdate / Restore ICOM)
        self.cut_after_ops = None            # power cut at the N-th erase / program command (1-based), left half done
        self.cut_torn = True
        self.xip_sticky = None                # stale read-cache model (enable_xip_sticky), off by default
        self.ops = []                        # every erase / program applied: ("e", addr) / ("p", addr, bytes)
        self.handover = None
        self.trace = None                    # list -> every peripheral access before the image is entered: (r|w, addr, size, value)
        self.unmapped = list(unmapped)
        self.flash = bytearray(flash)
        self.syms = syms or {}
        self.pwrk = pwrk
        self.dsfr, self.wrcsr = dsfr, wrcsr
        self.flash_id = flash_id
        self.cycles = 0
        self.cyc_per_insn = 0                # virtual time per executed instruction (the rigs: 8), see "virtual time" above
        self.insn_gate = None                # callable -> False: instructions run now cost no time (uirig: no probe running)
        self.insns = 0                       # instructions executed (all of them, charged or not)
        self.insn_cycles = 0                 # the part of self.cycles that came from (1) (bootrig: the firmware's own waits = the rest)
        self._ctr_done = 0
        self.ccnt_step = ccnt_step
        self.phase = "boot"
        self.violations = []
        self.io = {}                # GPIO/CPG register values by address
        self.io_writes = []         # (phase, addr, size, value)
        self.led_log = []
        self.mmio = []              # (base, size, read, write)
        self.sb = {}
        self.manual = False
        self.cur = None
        self.frames = []
        self.sr = 0x40
        self.busy = 0
        self.dirty = set()
        self.erased, self.programmed = [], []
        self.fail_after_erases = None   # power-cut injection: stop after N complete erase commands
        self.reset_event = None
        self.pending_exc = None
        self.fault_addr = self.fault_status = 0
        self.exc_log = []
        self.stop_at = {}
        self.allowed_extra = []     # [(lo, hi)] writable ranges registered by other models
        self.card = card
        self.verbose = verbose
        self.sdhi = SDHI(self, card or SDCard(bytearray(512), present=False))
        self.add_mmio(SDHI.BASE, SDHI.SIZE, self.sdhi.read, self.sdhi.write)
        self.usb = None
        self._setup()
        self.ui = None              # the UI board (LCD, sub-CPU): True = a default one, or a uimodel.board.Board; False = none
        if ui:
            sys.path.insert(0, os.path.join(HERE, "uimodel"))
            from board import Board
            self.ui = (ui if isinstance(ui, Board) else Board()).attach_base(self)
        if usb:
            try:
                import usbmodel
                self.usb = usbmodel.attach(self)
            except ImportError:
                self.usb = None

    # -------- registration
    def add_mmio(self, base, size, read, write):
        self.mmio.append((base, size, read, write))

    def violation(self, msg):
        self.violations.append("%s [pc=%08x phase=%s]" % (msg, self.uc.reg_read(UC_ARM_REG_PC) if hasattr(self, "uc") else 0, self.phase))

    def t(self):
        return self.cycles / CPU_HZ

    def led(self):
        return bool(self._get(0xFCFE3028) & 8) and not (self._get(0xFCFE3328) & 8)

    # -------- SPI flash device
    def _close(self):
        f = self.cur; self.cur = None
        if f is None: return
        c = f["cmd"]
        self.frames.append((c, f["addr"], len(f["wr"]), self.phase))
        if c == 0x06: self.sr |= 2
        elif c == 0x04: self.sr &= ~2
        elif c in (0x05, 0x9F, 0x03): pass
        elif c == 0xD8:
            a = f["addr"]
            if a >= FSIZE: self.violation("erase out of range: 0x%x" % a); return
            if a < 0x100000 and not self.allow_bl: self.violation("FORBIDDEN erase in the bootloader region: 0x%x" % a); return
            if not self.sr & 2: self.violation("D8 without WEL"); return
            self.sr &= ~2
            s = a & ~0xFFFF
            self.ops.append(("e", s))
            if self.cut_after_ops is not None and len(self.ops) >= self.cut_after_ops:
                if self.cut_torn: self.flash[s:s + 0x8000] = b"\xff" * 0x8000      # half of the block erased
                else: self.flash[s:s + 0x10000] = b"\xff" * 0x10000
                self.dirty.add(s); raise Reset("power cut")
            self.flash[s:s + 0x10000] = b"\xff" * 0x10000
            self.dirty.add(s); self.erased.append(s)
            self.sr |= 1; self.busy = 5
            if self.fail_after_erases is not None:
                self.fail_after_erases -= 1
                if self.fail_after_erases <= 0: raise Reset("power cut")
        elif c == 0x02:
            a = f["addr"]; data = f["wr"]
            if a + len(data) > FSIZE: self.violation("program out of range: 0x%x" % a); return
            if a < 0xF0000 and not self.allow_bl: self.violation("FORBIDDEN program in the bootloader region: 0x%x" % a); return
            if not self.sr & 2: self.violation("PP without WEL"); return
            if len(data) > 256 or (a & 0xFF) + len(data) > 256: self.violation("page program crosses a page: 0x%x+%d" % (a, len(data))); return
            self.sr &= ~2
            if getattr(self, "pp_ignored", False): self.programmed.append(a); self.sr |= 1; self.busy = 2; return
            self.ops.append(("p", a, bytes(data)))
            if self.cut_after_ops is not None and len(self.ops) >= self.cut_after_ops:
                for i, b in enumerate(data[:len(data) // 2 if self.cut_torn else len(data)]): self.flash[a + i] &= b
                self.dirty.add(a & ~0xFFFF); raise Reset("power cut")
            for i, b in enumerate(data): self.flash[a + i] &= b
            self.dirty.add(a & ~0xFFFF); self.programmed.append(a)
            self.sr |= 1; self.busy = 2
        elif c == 0x01 and self.phase == "boot":
            pass
        else:
            self.violation("unexpected SPI flash command 0x%02x" % c)

    def _read_byte(self):
        c = self.cur["cmd"]
        if c == 0x05:
            v = self.sr
            if self.busy:
                self.busy -= 1
                if not self.busy: self.sr &= ~1
            return v
        if c == 0x9F:
            i = self.cur["n"]; self.cur["n"] += 1
            return self.flash_id[i % 3]
        if c == 0x03:
            a = self.cur["addr"] + self.cur["n"]; self.cur["n"] += 1
            return self.flash[a % FSIZE]
        self.violation("data read in SPI frame 0x%02x" % c); return 0

    def _smcr(self, v):
        if not v & 1: return
        enr = self.sb.get(0x30, 0)
        if self.cur is None: self.cur = dict(cmd=None, addr=None, wr=[], n=0)
        if enr & 0x4000: self.cur["cmd"] = (self.sb.get(0x24, 0) >> 16) & 0xFF
        ade = (enr >> 8) & 0xF
        if ade: self.cur["addr"] = self.sb.get(0x28, 0) & (0xFFFFFF if ade == 7 else 0xFFFFFFFF)
        nb = {0: 0, 0x8: 1, 0xC: 2, 0xF: 4}[enr & 0xF]
        if v & 4 and nb:
            val = 0
            for i in range(nb): val |= self._read_byte() << (8 * i)
            self.sb[0x38] = val
        if v & 2 and nb:
            w = self.sb.get(0x40, 0)
            self.cur["wr"] += [(w >> (8 * i)) & 0xFF for i in range(nb)]
        if not v & 0x100: self._close()

    def _sb_read(self, off):
        if off == 0x48: return 1
        return self.sb.get(off, 0)

    # -------- optional model of a stale SPIBSC read cache (bootloader 0.3 XIP fix, emu/test_xipcache.py)
    # The hypothesis of docs/REVIEW_RELEASE_FABLE.md B5, as a model: an XIP read made while DRCR was last
    # written 0 (enter_manual()'s dummy read) fills a cache line that the RCF flush does NOT clear. That line
    # keeps the bytes it had at the dummy read until `capacity` other lines have been read through XIP
    # (displaced); every other XIP read sees the flash. Off by default (no hook, no cost).
    def enable_xip_sticky(self, line=64, capacity=32):
        self.xip_sticky = dict(line=line, capacity=capacity)
        self._sticky, self._st_count, self._st_last, self._evict_due = {}, 0, None, False
        self.sticky_log = []
        self.uc.hook_add(UC_HOOK_MEM_READ, self._xip_read, None, FLASH, FLASH + FSIZE - 1)

    def _xip_read(self, uc, access, addr, size, value, ud):
        if self.phase == "boot" or self.manual: return
        L = self.xip_sticky["line"]
        ln = (addr - FLASH) & ~(L - 1)
        if self.sb.get(0x0C, None) == 0:                     # the dummy read of enter_manual()
            if ln not in self._sticky:
                self._sticky[ln] = bytes(uc.mem_read(FLASH + ln, L))
                self.sticky_log.append(("fill", hex(ln), round(self.t(), 4)))
            return
        if not self._sticky or ln in self._sticky or ln == self._st_last: return
        self._st_last = ln; self._st_count += 1
        if self._st_count >= self.xip_sticky["capacity"] and not self._evict_due:   # displaced: the lines show the flash again -
            self._evict_due = True                                                  # applied right after this instruction (run():
            uc.emu_stop()                                                           # memory must not be changed inside a read hook)

    def _evict_now(self):
        self._evict_due = False
        if not self._sticky or self.manual: return
        L = self.xip_sticky["line"]
        self.uc.mem_protect(FLASH, FSIZE, UC_PROT_ALL)
        for s in self._sticky: self.uc.mem_write(FLASH + s, bytes(self.flash[s:s + L]))
        self.uc.mem_protect(FLASH, FSIZE, UC_PROT_READ | UC_PROT_EXEC)
        self.sticky_log.append(("evict", [hex(s) for s in self._sticky], round(self.t(), 4)))
        self._sticky.clear(); self._st_count = 0

    def _sb_write(self, off, val):
        self.sb[off] = val
        uc = self.uc
        if off == 0x00:
            md = bool(val & 0x80000000)
            if md and not self.manual:
                self.manual = True
                uc.mem_protect(FLASH, FSIZE, UC_PROT_NONE)
            elif not md and self.manual:
                self.manual = False
                uc.mem_protect(FLASH, FSIZE, UC_PROT_ALL)
                for s in sorted(self.dirty): uc.mem_write(FLASH + s, bytes(self.flash[s:s + 0x10000]))
                self.dirty.clear()
                if self.xip_sticky:                  # stale read-cache model: the sticky lines keep their old bytes
                    for ln, data in self._sticky.items(): uc.mem_write(FLASH + ln, data)
                    self._st_count, self._st_last = 0, None
                uc.mem_protect(FLASH, FSIZE, UC_PROT_READ | UC_PROT_EXEC)
        elif off == 0x20:
            if not self.manual: self.violation("SMCR written while in XIP mode")
            else: self._smcr(val)

    # -------- IO policy for the service image (address -> allowed changed-bit mask)
    SVC_RW = {
        0xFCFE3028: 0x0008, 0xFCFE3328: 0x0008,                     # P10 / PM10: LED bit 3
        0xFCFE7020: 0x0080,                                         # PIBC8: POWER key input buffer
        0xFCFE702C: 0x0FF0, 0xFCFE712C: 0x0FF0, 0xFCFE332C: 0x0FF8, 0xFCFE342C: 0x0FF8,   # port 11: SD pins 4..11 (+ SDPWS 3)
        0xFCFE722C: 0x0FF0, 0xFCFE352C: 0x0FF0, 0xFCFE362C: 0x0FF0, 0xFCFE3A2C: 0x0FF0,
        0xFCFE0444: 0x0F,                                           # STBCR12: SDHI
        # console side (main/bootloader/core/usb): USB3R3V switch UPWS = P7_13, VBUS sense P3_9 input buffer, USB0 module clock
        0xFCFE331C: 0x2000, 0xFCFE341C: 0x2000, 0xFCFE700C: 0x0200, 0xFCFE0430: 0x02,
        # display step (main/bootloader/core/disp.c = main/probes/common/lcd.c + subcpu.c): exactly the bits those two files own
        0xFCFE3320: 0x8000,                                         # PM8: LCD_PWS (P8_15)
        0xFCFE3318: 0xFF80,                                         # PM6: LCD_ON (P6_7) + pixel bus P6_8..15
        0xFCFE7118: 0xFF00, 0xFCFE3518: 0xFF00, 0xFCFE3618: 0xFF00, 0xFCFE3A18: 0xFF00, 0xFCFE7218: 0xFF00, 0xFCFE3418: 0xFF00,   # port 6 functions
        0xFCFE7128: 0xFF00, 0xFCFE3528: 0xFF00, 0xFCFE3628: 0xFF00, 0xFCFE3A28: 0xFF00, 0xFCFE7228: 0xFF00, 0xFCFE3428: 0xFF00,   # port 10: P10_8..15
        0xFCFE3314: 0x001C, 0xFCFE7014: 0x0010,                     # PM5 / PIBC5: SCSCK, SCTXD, SCRXD (P5_2..4)
        0xFCFE7114: 0x001C, 0xFCFE3514: 0x001C, 0xFCFE3614: 0x001C, 0xFCFE3A14: 0x001C, 0xFCFE7214: 0x001C, 0xFCFE3414: 0x001C,
        0xFCFE701C: 0x0A00, 0xFCFE711C: 0x0A00, 0xFCFE721C: 0x0A00,  # port 7: SCACK (P7_9), SCTRG (P7_11)
        0xFCFE0424: 0x10, 0xFCFE0438: 0x02, 0xFCFE0034: 0x20,       # STBCR4 (SCIF3), STBCR9 (VDC5), STBREQ1 (VDC5)
    }
    SVC_RW[0xFCFE3328] |= 0xFF00                                    # PM10: pixel bus back to inputs
    SVC_RW[0xFCFE330C] = 0x0430                                     # PM3: touch controller TWDCLC, TWDTX, TWCS (menu.c = main/probes/panel/touch.c)
    SVC_RW[0xFCFE700C] |= 0x1840                                    # PIBC3: TWDRX, TWBUSY, TWPIRQ
    for _a in (0xFCFE712C, 0xFCFE332C, 0xFCFE342C, 0xFCFE722C, 0xFCFE352C, 0xFCFE362C, 0xFCFE3A2C): SVC_RW[_a] |= 0xF000   # port 11: P11_12..15
    SVC_RW[0xFCFE331C] |= 0x0A00; SVC_RW[0xFCFE341C] |= 0x0A00
    del _a
    # set / reset registers: only these words (never a mask bit for PWRS = P7_15)
    SVC_PSR = {
        0xFCFE312C: (0x00080008,),                                  # PSR11: SDPWS high only
        0xFCFE311C: (0x20002000, 0x20000000,                        # PSR7: UPWS (P7_13)
                     0x0A000800, 0x08000000, 0x08000800),           #       SCTRG (P7_11) high / low, SCACK latch 0
        0xFCFE3120: (0x80008000, 0x80000000),                       # PSR8: LCD_PWS
        0xFCFE3118: (0x00800080, 0x00800000),                       # PSR6: LCD_ON
        0xFCFE3114: (0x00080008, 0x00080000),                       # PSR5: SCTXD as GPIO
        0xFCFE310C: (0x04300400, 0x04300000, 0x00100010, 0x00100000, 0x00200020, 0x00200000, 0x04000400, 0x04000000),   # PSR3: touch CS / clock / data
    }
    RESET = {0xFCFE0444: 0xFF, 0xFCFE0430: 0xFF}

    def _get(self, a):
        if a in self.io: return self.io[a]
        if 0xFCFE3300 <= a < 0xFCFE3400: return 0xFFFF              # PMn reset value: all inputs
        return self.RESET.get(a, 0)

    def _io_read(self, a, size):
        if a == 0xFCFE0004: return self.wrcsr
        if a == 0xFCFF1808: return self.dsfr
        if a == 0xFCFE3220:                                         # PPR8: PWRK
            if not self._get(0xFCFE7020) & 0x80: return 0
            return (self.pwrk(self.t()) & 1) << 7
        if 0xFCFE3200 <= a < 0xFCFE3300:                            # PPRn = Pn for outputs
            n = (a - 0xFCFE3200) // 4
            hook = getattr(self, "ppr_hook", None)
            base = self.io.get(0xFCFE3000 + 4 * n, 0)
            return hook(n, base) if hook else base
        return self._get(a)

    def _io_write(self, a, size, v):
        self.io_writes.append((self.phase, a, size, v))
        before = self.led()
        old = self._get(a)
        if self.phase == "svc":
            ok = False
            if a in self.SVC_RW: ok = ((old ^ v) & ~self.SVC_RW[a] & 0xFFFF) == 0
            elif a in self.SVC_PSR: ok = v in self.SVC_PSR[a]         # PSRn: listed words only - never PWRS (P7_15)
            elif a in (0xFCFE0000, 0xFCFE0002, 0xFCFE0004): ok = True   # WDT (reset sequence, checked below)
            else: ok = any(lo <= a <= hi and ((old ^ v) & ~mask) == 0 for lo, hi, mask in self.allowed_extra)
            if not ok: self.violation("IO write not on the allow-list: [%08x] %x -> %x" % (a, old, v))
        if a == 0xFCFF1808: self.dsfr = v & 0xFFFF
        if 0xFCFE3100 <= a < 0xFCFE3200 and size == 4:              # PSRn: set/reset by mask
            pa = 0xFCFE3000 + (a - 0xFCFE3100)
            m = (v >> 16) & 0xFFFF
            self.io[pa] = (self.io.get(pa, 0) & ~m) | (v & m)
        else:
            self.io[a] = v
        if a == 0xFCFE0000 and (v & 0xFF00) == 0xA500 and (v & 0x20):   # WTCSR.TME -> watchdog reset
            self.reset_event = "wdt"
            raise Reset("wdt")
        if self.led() != before: self.led_log.append((round(self.t(), 4), int(self.led())))

    # -------- generic MMIO dispatch
    def _rd(self, base):
        def f(uc, off, size, ud):
            v = g(uc, base + off, size)
            if self.trace is not None and self.phase == "boot": self.trace.append(("r", base + off, size, v))
            return v

        def g(uc, a, size):
            try:
                if 0x3FEFA000 <= a < 0x3FEFB000: return self._sb_read(a - 0x3FEFA000)
                for b, s, r, w in self.mmio:
                    if b <= a < b + s: return r(a, size)
                if 0xFCF00000 <= a < 0xFD000000: return self._io_read(a, size)
            except Reset:
                self._stop = True; uc.emu_stop()
            return 0
        return f

    def _wr(self, base):
        def f(uc, off, size, val, ud):
            a = base + off
            if self.trace is not None and self.phase == "boot": self.trace.append(("w", a, size, val))
            try:
                if 0x3FEFA000 <= a < 0x3FEFB000: return self._sb_write(a - 0x3FEFA000, val)
                for b, s, r, w in self.mmio:
                    if b <= a < b + s: return w(a, size, val)
                if 0xFCF00000 <= a < 0xFD000000: return self._io_write(a, size, val)
                if 0xE8010000 <= a < 0xE8010400: return            # USB0 without a model (core-only tests)
                if self.phase == "svc": self.violation("write to unmodelled peripheral %08x = %x" % (a, val))
            except Reset as e:
                self.reset_event = str(e); self._stop = True; uc.emu_stop()
        return f

    def _setup(self):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
        self.uc = uc
        import ctypes
        self._ctr = ctypes.c_uint64.from_address(uc._uch.value + _emu_counter_offset())
        uc.mem_map(FLASH, FSIZE, UC_PROT_ALL)
        uc.mem_write(FLASH, bytes(self.flash))
        uc.mem_protect(FLASH, FSIZE, UC_PROT_READ | UC_PROT_EXEC)
        uc.mem_map(RAM, RSIZE, UC_PROT_ALL)
        pat = hashlib.sha256(b"ram").digest() * (RSIZE // 32)
        uc.mem_write(RAM, pat)
        maps = [(0x3FE00000, 0x200000), (0xE8000000, 0x400000), (0xFCF00000, 0x100000)]
        for hole in self.unmapped:           # fault injection: a peripheral page that aborts (4 KiB aligned)
            nm = []
            for b, sz in maps:
                if b <= hole < b + sz:
                    if hole > b: nm.append((b, hole - b))
                    if hole + 0x1000 < b + sz: nm.append((hole + 0x1000, b + sz - hole - 0x1000))
                else: nm.append((b, sz))
            maps = nm
        for base, size in maps:
            uc.mmio_map(base, size, self._rd(base), None, self._wr(base), None)
        self._stop = False

        self.irq_on_ccnt = 0                 # gicfw.install: cycles a chunk may run with a deliverable interrupt held back (0 = off: chunk boundaries only)
        self._ccnt_resume = None; self._chunk_c0 = 0; self._irq_cap = 0
        def ccnt(uc, addr, size, ud):
            # The read returns the time incl. the instructions this chunk has run so far (self.cycles: see "virtual time"); it adds
            # ccnt_step (50 us) for the read itself. Interrupts were delivered only between execution
            # chunks: a busy-wait polling the counter (sub_rx / wait_flag: ~60 reads in one 2000-instruction chunk) ran 3 ms of
            # virtual time with the 1 kHz tick held back - the CW key words of fw-tx/breakin left up to 3.7 ms late, depending on
            # where the code layout put the chunk boundaries. Real hardware takes the tick within instructions. Now, in fine-grained
            # runs (chunk <= 5000: run_for and the other interrupt-timing loops, chunk 2000): when this read, at least irq_on_ccnt
            # cycles (gicfw: 1 ms) into the chunk, finds an interrupt deliverable (CPSR.I clear), stop; run() takes it. Coarse runs
            # (boot 20000, fw-digi 200000) keep chunk-boundary delivery: their suites are timed on it (taking the tick early there
            # moved the receiver bring-up onto fw-digi's TIME_SET, 172 ms late). Unicorn stops BEFORE the hooked
            # instruction, so this hook runs again on resume (after the IRQ returns, same SP): that second call is not counted.
            # (Since v86 the stopped chunk is charged only the instructions it ran - before, the rig added a whole chunk.)
            rs = self._ccnt_resume
            if rs is not None and rs == uc.reg_read(UC_ARM_REG_SP):
                self._ccnt_resume = None
                return
            self.cycles += self.ccnt_step
            uc.reg_write(UC_ARM_REG_R0, self.cycles & 0xFFFFFFFF)
            if self._irq_cap and self.cycles - self._chunk_c0 >= self._irq_cap and self.pending_exc is None and not uc.reg_read(UC_ARM_REG_CPSR) & 0x80 and self.gic.pending():
                self._ccnt_resume = uc.reg_read(UC_ARM_REG_SP)
                uc.emu_stop()
        def ccnt_boot(uc, addr, size, ud):       # the start code's RAM page is reused after the hand-over (service block)
            if self.phase == "boot": ccnt(uc, addr, size, ud)
        bc = self.boot_ccnt_ret if self.boot_ccnt_ret is not None else BOOT_SYMS["ccnt_ret"]
        uc.hook_add(UC_HOOK_CODE, ccnt_boot, None, bc, bc)
        if "ccnt_ret" in self.syms:
            uc.hook_add(UC_HOOK_CODE, ccnt, None, self.syms["ccnt_ret"], self.syms["ccnt_ret"])
        for name, attr in (("read_dfar", "fault_addr"), ("read_ifar", "fault_addr"), ("read_dfsr", "fault_status"), ("read_ifsr", "fault_status")):
            if name in self.syms:
                def mk(attr):
                    return lambda uc, addr, size, ud: uc.reg_write(UC_ARM_REG_R0, getattr(self, attr))
                uc.hook_add(UC_HOOK_CODE, mk(attr), None, self.syms[name] + 4, self.syms[name] + 4)

        def at_app(uc, addr, size, ud):
            if self.phase == "boot":
                self.phase = "svc"
                self.entry_state = dict(sp=uc.reg_read(UC_ARM_REG_SP), cpsr=uc.reg_read(UC_ARM_REG_CPSR), t=self.t())
                if self.stop_at.get("app"): self._stop = True; uc.emu_stop()
        uc.hook_add(UC_HOOK_CODE, at_app, None, LOAD, LOAD)

        def at_handover(uc, addr, size, ud):
            if self.phase == "svc":
                self.phase = "fwm"
                self.handover = dict(t=self.t(), entry=uc.reg_read(UC_ARM_REG_R0), r1=uc.reg_read(UC_ARM_REG_R1), io=dict(self.io),
                                     manual=self.manual, led=self.led())
                if self.stop_at.get("handover"): self._stop = True; uc.emu_stop()
        if "fwm_jump" in self.syms: uc.hook_add(UC_HOOK_CODE, at_handover, None, self.syms["fwm_jump"], self.syms["fwm_jump"])

        def bad(uc, access, addr, size, value, ud):
            pc = uc.reg_read(UC_ARM_REG_PC)
            if self.manual and FLASH <= addr < FLASH + FSIZE:
                self.violation("XIP access at %08x while SPIBSC is in manual mode" % addr)
            fetch = access in (UC_MEM_FETCH_UNMAPPED, UC_MEM_FETCH_PROT)
            self.pending_exc = ("pabt" if fetch else "dabt", pc, addr)
            return False
        uc.hook_add(UC_HOOK_MEM_INVALID, bad)

        def intr(uc, no, ud):
            pc = uc.reg_read(UC_ARM_REG_PC)
            kind = {1: "undef", 2: "svc", 3: "pabt", 4: "dabt", 7: "bkpt"}.get(no, "exc%d" % no)
            self.pending_exc = (kind, pc, pc)
            uc.emu_stop()
        uc.hook_add(UC_HOOK_INTR, intr)

        # Unicorn reports permanently-undefined encodings (udf: 0xE7F001F0 / 0xDE01, the monitor's
        # breakpoints) as "invalid instruction" instead of the UNDEF exception: route them to undef.
        def invalid(uc, ud):
            pc = uc.reg_read(UC_ARM_REG_PC)
            self.pending_exc = ("undef", pc, pc)
            return False
        uc.hook_add(UC_HOOK_INSN_INVALID, invalid)
        uc.reg_write(UC_ARM_REG_CPSR, 0x1D3)
        self.pc = FLASH

    # -------- exception injection (what a real ARMv7-A core does on entry)
    def _inject(self):
        kind, pc, addr = self.pending_exc
        self.pending_exc = None
        uc = self.uc
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        thumb = bool(cpsr & 0x20)
        if self.phase == "boot":
            self.violation("exception %s at %08x (addr %08x) in the boot stage" % (kind, pc, addr)); self._stop = True; return
        self.exc_log.append((kind, pc, addr))
        vbar = LOAD
        if kind == "undef": mode, vec, lr = 0x1B, 0x04, pc + (2 if thumb else 4)
        elif kind == "svc": mode, vec, lr = 0x13, 0x08, pc          # Unicorn reports pc after the svc
        elif kind in ("pabt", "bkpt"): mode, vec, lr = 0x17, 0x0C, pc + 4; self.fault_addr = addr; self.fault_status = 0x02 if kind == "bkpt" else 0x05
        elif kind == "dabt": mode, vec, lr = 0x17, 0x10, pc + 8; self.fault_addr = addr; self.fault_status = 0x05
        else: self.violation("unhandled exception %s at %08x" % (kind, pc)); self._stop = True; return
        new = (cpsr & ~0x3F & ~0x0600FC00) | mode | 0x80 | (0x100 if mode == 0x17 else 0)
        uc.reg_write(UC_ARM_REG_CPSR, new)
        uc.reg_write(UC_ARM_REG_SPSR, cpsr)
        uc.reg_write(UC_ARM_REG_LR, lr)
        self.pc = vbar + vec

    # -------- IRQ delivery (GIC model registered by emu/usbmodel as machine.gic): checked between
    # execution chunks; entry as a real core does it (IRQ mode, I set, LR = next insn + 4, vector +0x18)
    def _irq_poll(self):
        gic = getattr(self, "gic", None)
        if gic is None or self.pending_exc is not None or self.phase == "boot": return
        uc = self.uc
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        if (cpsr & 0x80) or not gic.pending(): return
        uc.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F & ~0x0600FC00) | 0x12 | 0x80)
        uc.reg_write(UC_ARM_REG_SPSR, cpsr)
        uc.reg_write(UC_ARM_REG_LR, self.pc + 4)
        self.exc_log.append(("irq", self.pc, 0))
        if hasattr(gic, "injected"): gic.injected += 1
        self.pc = LOAD + 0x18

    # -------- Thumb IT blocks across a chunk boundary (20261219)
    # Unicorn can stop a count-limited chunk INSIDE an IT block, but its CPSR read does not carry the IT state: emu_start then
    # resumes the rest of the block unconditionally (seen: libgcc __aeabi_dmul's ittte ne, resumed after its 2nd instruction,
    # took the denormal path for two normal operands and looped forever: fw-time dcf77 watchdog resets at random times). The state
    # is recomputed from the code (the IT instruction behind the PC) and written back with the CPSR, which Unicorn honours, so the
    # next chunk, an IRQ entry (SPSR) and its return all see it, as on the real core.
    def _it_fix(self):
        uc = self.uc
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        if not cpsr & 0x20 or cpsr & 0x0600FC00: return
        pc = self.pc & ~1
        try: back = self.mem(pc - 20, 20)
        except Exception: return
        hw = lambda a: back[a - (pc - 20)] | back[a - (pc - 20) + 1] << 8
        # 20261226: an IT can only be in the PC's own function: a literal pool word just before the function start can read as one (Thumb functions carry bit 0 in syms: masked)
        # (v61: spot.c's pool word 2027bfca = "it gt" 4 bytes before p_sock_drop; a chunk stopped after its push, the IT state was set and
        # the next ldr r4 was skipped as a false condition -> dabt at 2014934c in fw-ui / fw-input / fw-state). Symbols bound the search.
        syms = getattr(self, "syms", None)
        if syms and getattr(self, "_fn_starts_n", -1) != len(syms):
            import bisect as _b
            self._fn_starts = sorted(set(v & ~1 for v in syms.values())); self._fn_starts_n = len(syms); self._bisect = _b.bisect_right
        lo = pc - 18
        if syms:
            i = self._bisect(self._fn_starts, pc) - 1
            if i >= 0 and pc - self._fn_starts[i] < 0x10000: lo = max(lo, self._fn_starts[i])
        for p in range(pc - 2, lo - 1, -2):
            h = hw(p)
            if (h & 0xFF00) != 0xBF00 or not h & 0xF: continue
            if (hw(p - 2) >> 11) in (0x1D, 0x1E, 0x1F): continue     # (the second half of a 32-bit instruction, e.g. b.w ... bfed: not an IT - boot-audio)
            it = h & 0xFF; n = 4 - ((h & 0xF) & -(h & 0xF)).bit_length() + 1      # block length: 4 - trailing zeros of the mask
            a, k, prologue = p + 2, 0, False
            while a < pc and k < n:
                if (hw(a) & 0xFE00) == 0xB400 or hw(a) == 0xE92D: prologue = True    # push / push.w: a function's entry, never in an IT block
                a += 4 if (hw(a) >> 11) in (0x1D, 0x1E, 0x1F) else 2; k += 1
            if a != pc or k >= n or k == 0 or prologue: continue     # (20261226 v03: pool word before rad_ui_start, rigs without fw.sym)
            for _ in range(k): it = 0 if (it & 7) == 0 else (it & 0xE0) | ((it << 1) & 0x1F)
            if it: uc.reg_write(UC_ARM_REG_CPSR, cpsr | (it & 3) << 25 | (it >> 2) << 10)
            return

    # -------- run
    def run(self, until=None, max_seconds=600, max_insns=None, chunk=400000):
        import time
        uc = self.uc
        t0 = time.time(); done = 0
        self._stop = False
        while True:
            self._irq_poll()
            if until and until(): return "until"
            if time.time() - t0 > max_seconds: return "timeout"
            if max_insns is not None and done >= max_insns: return "insns"
            self._chunk_c0 = self.cycles; self._irq_cap = self.irq_on_ccnt if chunk <= 5000 else 0
            err = None
            self._ctr_done = 0; self._in_emu = True
            try:
                uc.emu_start(self.pc | (1 if uc.reg_read(UC_ARM_REG_CPSR) & 0x20 else 0), 0, count=chunk)
            except UcError as e:
                err = e
            finally:
                self._sync_insns(); self._in_emu = False             # the time of what this chunk ran (all of it, early stop or not)
            done += max(self._ctr_done, 1)                          # (budget = instructions run; >= 1 per chunk: always ends)
            if err is not None and self.pending_exc is None:
                self.violation("UcError %s" % err); return "error"
            self.pc = uc.reg_read(UC_ARM_REG_PC)
            self._it_fix()
            if self.xip_sticky and self._evict_due: self._evict_now()
            if self.pending_exc is not None: self._inject()
            if self.reset_event: return "reset:" + self.reset_event
            if self._stop: return "stop"

    def call(self, fn, *args, max_seconds=60):
        """call a C function of the image from its idle main loop; returns r0. Every register the callee may change is kept: the core
        registers AND the VFP / NEON registers d0-d31 + FPSCR - the main loop is stopped at any instruction, possibly inside float code
        (softfp: live values in d0-d31), and a callee that uses VFP would otherwise clobber them (seen 2026-12-19 with the DVB-S
        receiver: it ran on NaNs and never locked again; test_fw_datv.py had its own wrapper for it until 20261219v07; the rigs' own call, emu/diag/rig.py, does the same)"""
        uc = self.uc
        regs = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR] + \
            [UC_ARM_REG_D0 + i for i in range(32)] + [UC_ARM_REG_FPSCR]      # (save[13] = SP, save[15] = CPSR below)
        save = [uc.reg_read(r) for r in regs]; pc = self.pc
        ret = 0x209E0000
        uc.mem_write(ret, struct.pack("<I", 0xEAFFFFFE))          # b .
        for i, a in enumerate(args): uc.reg_write(UC_ARM_REG_R0 + i, a & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_LR, ret)
        uc.reg_write(UC_ARM_REG_SP, save[13] - 0x400)
        # the main loop may have been stopped inside a Thumb routine (libgcc division): the callee's state decides
        target = fn if isinstance(fn, int) else self.syms[fn]
        uc.reg_write(UC_ARM_REG_CPSR, (save[15] & ~0x0600FC20) | (0x20 if target & 1 else 0))
        self.pc = fn if isinstance(fn, int) else self.syms[fn]
        r = self.run(until=lambda: self.pc == ret, max_seconds=max_seconds, chunk=2000)
        out = uc.reg_read(UC_ARM_REG_R0)
        for rg, v in zip(regs, save): uc.reg_write(rg, v)
        self.pc = pc
        return out if r == "until" else None

    def mem(self, a, n):
        return bytes(self.uc.mem_read(a, n))

    def flash_now(self):
        """flash content incl. blocks changed in manual mode"""
        return bytes(self.flash)
