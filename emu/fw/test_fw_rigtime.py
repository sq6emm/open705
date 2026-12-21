#!/usr/bin/env python3
"""The rig's virtual time base (emu/svcemu.py Machine.run + the ccnt hook, emu/diag/rig.py Session) must not depend on code layout.

    scripts/dk.sh test python3 emu/fw/test_fw_rigtime.py [test ...]

Time in the rig = instructions actually executed x CYC_PER_INSN + 50 us per cycle-counter read (ccnt_step) + the explicit waits of
the models. Until 20261221v85 the instruction part was charged as `chunk x CYC_PER_INSN` per execution chunk, at the rig's until-check:
the time the firmware saw between two counter reads depended on where the chunk boundaries fell (= on the code layout), and a chunk
stopped early (the ccnt hook's held-back IRQ, an XIP eviction, an exception) was charged in full (fw-ui wfall_perf, fw-boot handover
DCLK, fw-dec3 js8_slow, fw-jtty windows failed on v84 and passed on v85 without a code change of theirs).

Each test runs a small ARM routine in the product image's session (test_fw_boot.session: the rig every fw suite uses) with
Machine.call: ccnt_read ; K x (subs; bne) ; ccnt_read -> r0 = the time the firmware measured for its loop.
  layout     the same routine entered 0..1999 nops early (= shifted against the 2000-instruction chunks of call()): one measured time
  early_stop the loop with one emu_stop in the middle (as the ccnt hook does to deliver a held IRQ): the same measured time
  scale      twice the loop = exactly twice the instruction time (a real slowdown of the firmware still shows, to the cycle)"""
import json, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag"))
import test_fw_boot as tb
import rig
from unicorn import UC_HOOK_CODE

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

SLED_AT = 0x209E1000        # inside the no-init crumbs (main/firmware/link.ld), next to Machine.call's return stub at 0x209E0000:
SLOTS = 0x209EE000          #   one 2000-nop sled + routine for the layout test, 256-byte slots for the other routines
NOP, PUSH, POP = 0xE320F000, 0xE92D4070, 0xE8BD8070      # push {r4-r6, lr} / pop {r4-r6, pc}
MRS_R6, CPSID_I, MSR_R6 = 0xE10F6000, 0xF10C0080, 0xE121F006
MOV_R4_R0, SUB_R0_R4, SUBS_R5, BNE_M3 = 0xE1A04000, 0xE0400004, 0xE2555001, 0x1AFFFFFD
SLED = 2000                 # = the chunk of Machine.call's run
_S = {}


def sess():
    if "s" not in _S: _S["s"] = tb.session()
    return _S["s"]


def routine(s, addr, sled, k):
    """[sled x nop] routine -> (code, address of the loop's bne); the loop runs with IRQs masked (CPSR restored at the end)"""
    w = [NOP] * sled + [PUSH, MRS_R6, CPSID_I]
    def bl(at, to): return 0xEB000000 | (((to - (at + 8)) >> 2) & 0xFFFFFF)
    rd = s.syms["ccnt_read"]
    w.append(bl(addr + 4 * len(w), rd)); w.append(MOV_R4_R0)
    w.append(0xE3000000 | (k >> 12 & 0xF) << 16 | 5 << 12 | (k & 0xFFF))      # movw r5, #k
    w.append(SUBS_R5); bne = addr + 4 * len(w); w.append(BNE_M3)
    w.append(bl(addr + 4 * len(w), rd)); w += [SUB_R0_R4, MSR_R6, POP]
    return struct.pack("<%dI" % len(w), *w), bne


def measure(s, slot, k, stop_at=None):
    """time (cycles of the rig's counter) the routine measured for its loop of 2k instructions; a fresh routine per call (Unicorn does
    not apply a hook added later to code it has already translated); stop_at = loop pass at which a hook stops emu_start once"""
    m = s.m; addr = SLOTS + slot * 0x100
    code, bne = routine(s, addr, 0, k)
    m.uc.mem_write(addr, code)
    h = None
    if stop_at is not None:
        n = [0]
        def hk(uc, a, size, ud):
            n[0] += 1
            if n[0] == stop_at: uc.emu_stop()
        h = m.uc.hook_add(UC_HOOK_CODE, hk, None, bne, bne)
    r = m.call(addr)
    if h is not None: m.uc.hook_del(h)
    return r


@test
def t_layout():
    """the same routine entered `pad` nops before its first instruction: its loop shifted against the chunk boundaries"""
    s = sess(); bad = []; K = 3000
    code, bne = routine(s, SLED_AT, SLED, K); s.m.uc.mem_write(SLED_AT, code)
    pads = list(range(0, SLED, 47)) + list(range(SLED - 40, SLED, 3))
    got = {pad: s.m.call(SLED_AT + 4 * (SLED - pad)) for pad in pads}
    ok(None not in got.values(), "call did not return: %s" % got, bad)
    vals = sorted(set(got.values()), key=str)
    ok(len(vals) == 1, "measured loop time depends on where the chunk boundaries fall: %s" % {v: [p for p in pads if got[p] == v][:6] for v in vals}, bad)
    lo = 2 * K * rig.CYC_PER_INSN + s.m.ccnt_step
    d = got[0] or 0
    ok(lo <= d <= lo + 40 * rig.CYC_PER_INSN, "loop of %d instructions measured %d cycles (expected %d + the read's own few instructions)" % (2 * K, d, lo), bad)
    return dict(passed=not bad, bad=bad, measured=vals)


@test
def t_early_stop():
    s = sess(); bad = []; K = 3000
    ref = measure(s, 0, K)
    got = {j: measure(s, 1 + i, K, stop_at=j) for i, j in enumerate((1, 2, 250, 999, 2999))}
    ok(all(v == ref for v in got.values()), "an emu_stop inside the loop changed its time: %d without, %s with" % (ref or 0, got), bad)
    return dict(passed=not bad, bad=bad, ref=ref, measured=got)


@test
def t_scale():
    s = sess(); bad = []
    a, b = measure(s, 10, 4000), measure(s, 11, 8000)
    ok(a is not None and b is not None and b - a == 2 * 4000 * rig.CYC_PER_INSN,
       "8000 more loop instructions: %s -> %s cycles (expected + %d)" % (a, b, 2 * 4000 * rig.CYC_PER_INSN), bad)
    return dict(passed=not bad, bad=bad, k4000=a, k8000=b)


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-rigtime/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-rigtime: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
