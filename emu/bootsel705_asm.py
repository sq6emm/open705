#!/usr/bin/env python3
"""IC-705 bootstrap A/B slot select with POWER-hold toggle + fallback (port of IC-9700 "1.5d").

Two code blocks, assembled with keystone (ARM mode, no literal pools):

  RAM  0x200049bc..  (flash 0x49bc.., copied by stage-0 after raising its copy length
                      0x9bc -> 0xf00; hard limit 0x20004f00, app state starts at 0x20004f20)
       bootsel main, POWER-key trigger + LED feedback, PMU delay, marker read and the
       SPIBSC manual-mode marker writer (must run from RAM: XIP is off in manual mode).
  XIP  0x18001000..  (flash 0x1000.., former FF space of the bootstrap sector)
       slot_valid + lz_count only: read-only leaf functions (no stores at all, asserted),
       called while SPIBSC is in XIP mode.

Called from the stock loader main at 0x20004944 (instead of the stock slot select
`bl 0x200045f4`) with MMU/caches on, SPIBSC in quad XIP, DSFR/IOKEEP already handled and,
on a POWER wake, the stock PWRK timing done (Power LED P10_3 lit if PWRK still low).

Policy:
  m = marker == tag ? B : A ; o = other slot
  trigger  = T1 or T2 (both need WRCSR.WOVF == 0)
     T1: DSFR bit10 (PWRK wake) && stock lit the LED (P10.3=1, PM10.3=0) && PWRK low 3.0 s
     T2: DSFR (bits 14:0) == 0 && IOKEEP flag (0x20004f20) == 0  [= power-on / pin reset]
         && PWRK low 3.0 s (PIBC8.7 set by us, restored afterwards)
     once 3.0 s are reached: blink P10_3 (5 Hz) until PWRK is released (max 10 s),
     then restore PM10/P10 exactly as found (T1: LED on, as stock left it; T2: reset state)
  fallback = !valid(m)     (only evaluated when no trigger)
  if (trigger || fallback) && valid(o):
      o==A: erase marker sector 0xBF0000
      o==B: erase 0xBF0000, then program the 16-byte tag at 0xBF0000 (only if the erase completed)
      restore XIP (stock loader routine), flush SPIBSC read cache + L1 D-cache, re-read marker
  boot the slot the marker says now (stock path: m, no writes) -> stock LZSS, stock arguments
"""
import keystone

# ---- single source of truth for the only flash location this code may ever modify ----
MARKER_FLASH = 0x00BF0000                # 64 KiB block holding the A/B marker (app FUN_20069a54)
XIP_BASE = 0x18000000
MARKER_XIP = XIP_BASE + MARKER_FLASH     # 0x18bf0000 (= stock loader literal at 0x200047e4)
assert MARKER_FLASH == 0xBF0000 and MARKER_FLASH % 0x10000 == 0

SLOT_A = 0x18010000
SLOT_B = 0x18600000
SLOT_LEN = 0x5F0000
AUX_OFF = 0x252000                       # aux length table at slot+0x252000 (fixed offset)
TAG_RAM = 0x200047E8                     # stock literal "SX4075 V0.10-000" in the loader
LOAD = 0x20005000

# stock loader routines (RAM addresses, verified by disassembly of the E1.40 bootstrap)
ST_CACHE_SETWAY = 0x20004000             # r0: 0 inv, 1 clean, 2 clean+inv (all levels, set/way)
ST_MANUAL = 0x200041CC                   # XIP dummy read + TEND, RCF flush, DRCR=0, DREAR=1, CMNCR=0x81fff320, SPBCR
ST_XIP = 0x20004428                      # back to quad XIP (== app FUN_20068f50 register-for-register)
ST_LZSS = 0x200044DC                     # lzss(dst, src, osz)
ST_MEMCMP = 0x200045B4                   # (a, b, n) -> 0 equal / 1 differ
IOKEEP_FLAG = 0x20004F20                 # byte written by the loader: DSFR bit15 at reset

# peripherals
DSFR = 0xFCFF1808
WRCSR = 0xFCFE0004
PIBC8 = 0xFCFE7020
PPR8 = 0xFCFE3220                        # bit7 = P8_7 = PWRK (low = pressed)
P10 = 0xFCFE3028                         # bit3 = P10_3 = PWRDS (Power LED DS81)
PM10 = 0xFCFE3328

# timing. Iφ (CPU clock) = 384 MHz:
#  X701 = 48 MHz clock oscillator "FOR MAIN CPU" (IC-705 SM, MAIN unit layout + parts CR-1017).
#  48 MHz is only legal as USB_X1 in clock mode 1 (EXTAL mode 0 allows 10..13.33 MHz):
#  PLL = 48 x 8 = 384 MHz. Cross-check independent of IFC: P0φ = PLL/12 = 32 MHz is exactly the
#  constant the app uses to convert µs to OSTM1 ticks (FUN_20005b1c, double 32e6 @0x20005d30).
#  FRQCR = 0x7035 (stage-0): IFC = bits 9:8 = 00 -> Iφ = PLL x 1 (same field reading as 15d;
#  0x7035 differs from the Renesas default 0x1035 only in CKOEN bits 14:13).
CPU_HZ = 384_000_000
CYC_10MS = CPU_HZ // 100                 # 3,840,000 PMU cycles
SAMPLES = 300                            # 300 x 10 ms = 3.0 s
SETTLE = CPU_HZ // 500_000               # 2 us after enabling the PWRK input buffer (T2)
BLINK_CYC = CPU_HZ // 10                 # LED toggles every 100 ms (5 Hz blink)
RELEASE_STEPS = 100                      # wait for PWRK release at most 100 x 100 ms = 10 s
WIP_TIMEOUT = 8 * CPU_HZ                 # 8 s (IS25LP128 64 KB block erase is ~0.15 s typ)
assert WIP_TIMEOUT < 1 << 32 and BLINK_CYC < 1 << 32

# slot validation limits (705 layout)
CSZ_MIN = 8
CSZ_MAX = AUX_OFF - 8                    # 8 + csz <= 0x252000: stream must end before the aux table
OSZ_MIN = 0x1000
OSZ_MAX = 0x20380000 - LOAD              # 0x37b000: image must end at/below the highest RW .data
#                                          base of any 705 release (E1.30..E1.40, J1.40: 0x20380000;
#                                          scatter table @0x2000530c); loader stack is at 0x2084b000

RAM_BASE = 0x200049BC
RAM_END = 0x20004F00                     # copy window end (tag copy / app retention state above)
XIP_FLASH = 0x1000
XIP_CODE = XIP_BASE + XIP_FLASH          # 0x18001000
XIP_END = XIP_BASE + 0x4000              # loader image starts at flash 0x4000


def lo(v): return v & 0xFFFF
def hi(v): return (v >> 16) & 0xFFFF


def mov32(r, v):
    return f"    movw {r}, #{lo(v):#x}\n    movt {r}, #{hi(v):#x}\n"


def call_abs(v):
    return mov32("r12", v) + "    blx  r12\n"


XSV = XIP_CODE          # slot_valid is the first XIP symbol (asserted after assembly)

RAM_SRC = f"""
bootsel:
    push {{r4, r5, r6, r7, r8, r9, r10, r11, lr}}
    mrc  p15, #0, r10, c9, c12, #0
    mrc  p15, #0, r11, c9, c12, #1
    bl   pmu_init
    bl   marker_is_b
    mov  r4, r0
{mov32("r6", SLOT_A)}{mov32("r7", SLOT_B)}    cmp  r4, #0
    beq  have_slots
{mov32("r6", SLOT_B)}{mov32("r7", SLOT_A)}have_slots:
    bl   trigger
    cmp  r0, #0
    bne  want_o
    mov  r0, r6
{call_abs(XSV)}    cmp  r0, #0
    bne  boot_m
want_o:
    mov  r0, r7
{call_abs(XSV)}    cmp  r0, #0
    beq  boot_m
    cmp  r4, #0
    beq  to_b
    bl   erase_marker
    b    reread
to_b:
    bl   set_marker_b
reread:
    bl   marker_is_b
    mov  r4, r0
boot_m:
{mov32("r1", SLOT_A)}    cmp  r4, #0
    beq  go
{mov32("r1", SLOT_B)}go:
    mcr  p15, #0, r10, c9, c12, #0
    mvn  r0, r11
    and  r0, r0, #0x80000000
    mcr  p15, #0, r0, c9, c12, #2
    isb  sy
    pop  {{r4, r5, r6, r7, r8, r9, r10, r11, lr}}
{mov32("r0", LOAD)}    ldr  r2, [r1, #4]
    add  r1, r1, #8
{mov32("r3", ST_LZSS)}    bx   r3

marker_is_b:
    push {{r4, lr}}
{mov32("r0", MARKER_XIP)}{mov32("r1", TAG_RAM)}    mov  r2, #16
    bl   {ST_MEMCMP:#x}
    eor  r0, r0, #1
    pop  {{r4, pc}}

pmu_init:
    mrc  p15, #0, r0, c9, c12, #0
    bic  r0, r0, #0x28
    orr  r0, r0, #1
    mcr  p15, #0, r0, c9, c12, #0
    mov  r0, #0x80000000
    mcr  p15, #0, r0, c9, c12, #1
    isb  sy
    bx   lr

ccnt:
    mrc  p15, #0, r0, c9, c13, #0
ccnt_ret:
    bx   lr

delay:
    push {{r4, r5, r6, lr}}
    mov  r4, r0
    mov  r6, r0
    bl   ccnt
    mov  r5, r0
delay_lp:
    bl   ccnt
    sub  r0, r0, r5
    cmp  r0, r4
    bhs  delay_out
    subs r6, r6, #1
    bne  delay_lp
delay_out:
    pop  {{r4, r5, r6, pc}}

trigger:
    push {{r4, r5, r6, r7, r8, r9, r10, r11, lr}}
    mov  r11, #0
    mov  r10, #0
{mov32("r1", WRCSR)}    ldrh r1, [r1]
    tst  r1, #0x80
    bne  tr_out
{mov32("r1", DSFR)}    ldrh r0, [r1]
{mov32("r4", P10)}    add  r2, r4, #0x300
    tst  r0, #0x400
    beq  tr_cold
    ldrh r1, [r4]
    tst  r1, #8
    beq  tr_out
    ldrh r1, [r2]
    tst  r1, #8
    bne  tr_out
    b    tr_sample
tr_cold:
    movw r1, #0x7fff
    tst  r0, r1
    bne  tr_out
{mov32("r1", IOKEEP_FLAG)}    ldrb r1, [r1]
    cmp  r1, #0
    bne  tr_out
{mov32("r1", PIBC8)}    ldrh r9, [r1]
    orr  r0, r9, #0x80
    strh r0, [r1]
    mov  r10, #1
    movw r0, #{SETTLE}
    bl   delay
tr_sample:
{mov32("r5", PPR8)}    ldrh r1, [r5]
    tst  r1, #0x80
    bne  tr_done
    movw r7, #{SAMPLES}
tr_hold:
{mov32("r0", CYC_10MS)}    bl   delay
    ldrh r1, [r5]
    tst  r1, #0x80
    bne  tr_done
    subs r7, r7, #1
    bne  tr_hold
    add  r2, r4, #0x300
    ldrh r6, [r4]
    ldrh r8, [r2]
    orr  r1, r6, #8
    strh r1, [r4]
    bic  r1, r8, #8
    strh r1, [r2]
    movw r7, #{RELEASE_STEPS}
tr_blink:
    ldrh r1, [r4]
    eor  r1, r1, #8
    strh r1, [r4]
{mov32("r0", BLINK_CYC)}    bl   delay
    ldrh r1, [r5]
    tst  r1, #0x80
    bne  tr_rel
    subs r7, r7, #1
    bne  tr_blink
tr_rel:
    add  r2, r4, #0x300
    strh r8, [r2]
    strh r6, [r4]
    mov  r11, #1
tr_done:
    cmp  r10, #0
    beq  tr_out
{mov32("r1", PIBC8)}    strh r9, [r1]
tr_out:
    mov  r0, r11
    pop  {{r4, r5, r6, r7, r8, r9, r10, r11, pc}}

wait_tend:
    movw r3, #0xa048
    movt r3, #0x3fef
wt_lp:
    ldr  r0, [r3]
    tst  r0, #1
    beq  wt_lp
    bx   lr

rdsr:
    push {{r4, lr}}
    movw r4, #0xa000
    movt r4, #0x3fef
    mov  r0, #0x50000
    str  r0, [r4, #0x24]
    mov  r0, #0x4000
    str  r0, [r4, #0x30]
    movw r0, #0x101
    str  r0, [r4, #0x20]
    bl   wait_tend
    mov  r0, #8
    str  r0, [r4, #0x30]
    mov  r0, #5
    str  r0, [r4, #0x20]
    bl   wait_tend
    ldr  r0, [r4, #0x38]
    pop  {{r4, pc}}

wait_wel:
    push {{r4, lr}}
    mov  r4, #0x100000
ww_lp:
    bl   rdsr
    tst  r0, #2
    bne  ww_ok
    subs r4, r4, #1
    bne  ww_lp
    mov  r0, #0
    pop  {{r4, pc}}
ww_ok:
    mov  r0, #1
    pop  {{r4, pc}}

wait_wip:
    push {{r4, r5, r6, lr}}
    bl   ccnt
    mov  r4, r0
    mov  r5, #0x2000000
{mov32("r6", WIP_TIMEOUT)}wp_lp:
    bl   rdsr
    tst  r0, #1
    beq  wp_ok
    bl   ccnt
    sub  r0, r0, r4
    cmp  r0, r6
    bhs  wp_to
    subs r5, r5, #1
    bne  wp_lp
wp_to:
    mov  r0, #0
    pop  {{r4, r5, r6, pc}}
wp_ok:
    mov  r0, #1
    pop  {{r4, r5, r6, pc}}

cmd_only:
    push {{r4, lr}}
    movw r4, #0xa000
    movt r4, #0x3fef
    str  r0, [r4, #0x24]
    mov  r0, #0x4000
    str  r0, [r4, #0x30]
    mov  r0, #1
    str  r0, [r4, #0x20]
    bl   wait_tend
    pop  {{r4, pc}}

mk_erase:
    push {{r4, r5, r6, lr}}
    movw r5, #0xa000
    movt r5, #0x3fef
    mov  r0, #0x60000
    bl   cmd_only
    bl   wait_wel
    cmp  r0, #0
    beq  me_out
    mov  r0, #0xd80000
    str  r0, [r5, #0x24]
{mov32("r0", MARKER_FLASH)}    str  r0, [r5, #0x28]
    mov  r0, #0x4700
    str  r0, [r5, #0x30]
    mov  r0, #1
    str  r0, [r5, #0x20]
    bl   wait_tend
    bl   wait_wip
me_out:
    pop  {{r4, r5, r6, pc}}

mk_program:
    push {{r4, r5, r6, lr}}
    movw r5, #0xa000
    movt r5, #0x3fef
    mov  r0, #0x60000
    bl   cmd_only
    bl   wait_wel
    cmp  r0, #0
    beq  mp_out
    mov  r0, #0x20000
    str  r0, [r5, #0x24]
{mov32("r0", MARKER_FLASH)}    str  r0, [r5, #0x28]
    mov  r0, #0x4700
    str  r0, [r5, #0x30]
    movw r0, #0x101
    str  r0, [r5, #0x20]
    bl   wait_tend
    mov  r0, #0xf
    str  r0, [r5, #0x30]
{mov32("r6", TAG_RAM)}    ldr  r0, [r6]
    str  r0, [r5, #0x40]
    movw r0, #0x103
    str  r0, [r5, #0x20]
    bl   wait_tend
    ldr  r0, [r6, #4]
    str  r0, [r5, #0x40]
    movw r0, #0x103
    str  r0, [r5, #0x20]
    bl   wait_tend
    ldr  r0, [r6, #8]
    str  r0, [r5, #0x40]
    movw r0, #0x103
    str  r0, [r5, #0x20]
    bl   wait_tend
    ldr  r0, [r6, #12]
    str  r0, [r5, #0x40]
    mov  r0, #3
    str  r0, [r5, #0x20]
    bl   wait_tend
    bl   wait_wip
mp_out:
    pop  {{r4, r5, r6, pc}}

mk_leave:
    push {{r4, r5, r6, lr}}
    movw r5, #0xa000
    movt r5, #0x3fef
    bl   {ST_XIP:#x}
    ldr  r0, [r5, #0xc]
    orr  r0, r0, #0x200
    str  r0, [r5, #0xc]
    mov  r0, #2
    bl   {ST_CACHE_SETWAY:#x}
{mov32("r0", MARKER_XIP)}    mcr  p15, #0, r0, c7, c14, #1
    dsb  sy
    isb  sy
    pop  {{r4, r5, r6, pc}}

erase_marker:
    push {{r4, lr}}
    bl   {ST_MANUAL:#x}
    bl   mk_erase
    bl   mk_leave
    pop  {{r4, pc}}

set_marker_b:
    push {{r4, lr}}
    bl   {ST_MANUAL:#x}
    bl   mk_erase
    cmp  r0, #0
    beq  sb_leave
    bl   mk_program
sb_leave:
    bl   mk_leave
    pop  {{r4, pc}}
"""

XIP_SRC = f"""
slot_valid:
    push {{r4, r5, r6, lr}}
    mov  r4, r0
    ldr  r5, [r4]
    ldr  r6, [r4, #4]
    cmp  r5, #{CSZ_MIN}
    blo  sv_bad
{mov32("r0", CSZ_MAX)}    cmp  r5, r0
    bhi  sv_bad
    cmp  r6, #{OSZ_MIN:#x}
    blo  sv_bad
{mov32("r0", OSZ_MAX)}    cmp  r6, r0
    bhi  sv_bad
    add  r0, r4, #8
    mov  r1, r6
    mov  r2, r5
    bl   lz_count
    cmp  r0, r5
    bhi  sv_bad
    add  r0, r0, #7
    cmp  r0, r5
    blo  sv_bad
    mov  r0, #1
    pop  {{r4, r5, r6, pc}}
sv_bad:
    mov  r0, #0
    pop  {{r4, r5, r6, pc}}

lz_count:
    push {{r4, r5, r6, lr}}
    mov  r3, r0
    add  r12, r0, r2
    mov  r4, #0
lz_grp:
    cmp  r4, r1
    bhs  lz_done
    cmp  r3, r12
    bhi  lz_fail
    ldrb r5, [r3], #1
    orr  r5, r5, #0xff00
lz_tok:
    tst  r5, #1
    beq  lz_match
    add  r3, r3, #1
    add  r4, r4, #1
    b    lz_next
lz_match:
    ldrb r6, [r3, #1]
    add  r3, r3, #2
    and  r6, r6, #0xf
    add  r4, r4, r6
    add  r4, r4, #3
lz_next:
    cmp  r4, r1
    bhs  lz_done
    lsr  r5, r5, #1
    tst  r5, #0x100
    bne  lz_tok
    b    lz_grp
lz_done:
    sub  r0, r3, r0
    pop  {{r4, r5, r6, pc}}
lz_fail:
    mvn  r0, #0
    pop  {{r4, r5, r6, pc}}
"""


def _asm(src, base):
    ks = keystone.Ks(keystone.KS_ARCH_ARM, keystone.KS_MODE_ARM)
    enc, _ = ks.asm(src, base)
    code = bytes(enc)
    syms = {}
    addr = base
    for ln in src.strip("\n").split("\n"):
        s = ln.split(";")[0].split("@")[0].strip()
        if not s:
            continue
        if s.endswith(":") and " " not in s:
            syms[s[:-1]] = addr
        else:
            addr += 4
    assert addr == base + len(code), (hex(addr), hex(base + len(code)))
    return code, syms


def assemble():
    ram, rs = _asm(RAM_SRC, RAM_BASE)
    xip, xs = _asm(XIP_SRC, XIP_CODE)
    assert RAM_BASE + len(ram) <= RAM_END, "RAM code overflows the copy window"
    assert XIP_CODE + len(xip) <= XIP_END
    assert xs["slot_valid"] == XSV
    syms = dict(rs)
    syms.update(xs)
    return ram, xip, syms


if __name__ == "__main__":
    r, x, s = assemble()
    print("RAM %d B  0x%08x..0x%08x (limit 0x%08x, %d B free)" % (len(r), RAM_BASE, RAM_BASE + len(r), RAM_END,
                                                              RAM_END - RAM_BASE - len(r)))
    print("XIP %d B  0x%08x..0x%08x" % (len(x), XIP_CODE, XIP_CODE + len(x)))
    for k, v in sorted(s.items(), key=lambda kv: kv[1]):
        print("%08x %s" % (v, k))
