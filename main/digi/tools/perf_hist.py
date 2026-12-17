#!/usr/bin/env python3
"""PC histogram inside one function of the ARM test image (same loader as icount.py; runs in svc705-tools:1).
  perf_hist.py <digi_check.bin> <digi_check.sym> <job> <capture.raw|-> <function> [slice]
Samples the PC every `slice` instructions (default 997) between the two icount_mark() calls and prints the share
of samples per 32-byte bucket of the function (offsets match `objdump -d` of the object file)."""
import struct, sys, collections
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UcError
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_CPSR, UC_CPU_ARM_CORTEX_A9
JOBS = {'ft8': 1, 'wspr': 2, 'jt4': 3, 'pi4': 4, 'cw': 9, 'ft4': 12}
binf, symf, job, cap, fn = sys.argv[1:6]
SL = int(sys.argv[6]) if len(sys.argv) > 6 else 997
sub = int(sys.argv[7]) if len(sys.argv) > 7 else 0
sym = {}
for line in open(symf):
    p = line.split()
    if len(p) == 3: sym[p[2]] = int(p[0], 16)
addrs = sorted(set(sym.values()))
start = sym[fn]; end = min(a for a in addrs if a > start)
data = b'' if cap == '-' else open(cap, 'rb').read()
uc = Uc(UC_ARCH_ARM, UC_MODE_ARM); uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
uc.mem_map(0x20000000, 0x00A00000); uc.mem_write(0x20100000, open(binf, 'rb').read()); uc.mem_write(0x20700000, data)
uc.mem_write(sym['icount_job'], struct.pack('<IIII', JOBS[job], len(data) // 2, sub, 0))
marks = []
uc.hook_add(UC_HOOK_CODE, lambda u, a, s, d: marks.append(1), begin=sym['icount_mark'], end=sym['icount_mark'])
pc = sym['_start']; done = sym['done']; h = collections.Counter(); tot = 0; n = 0
while True:
    uc.emu_start(pc, 0xFFFFFFF0, count=SL)
    pc = uc.reg_read(UC_ARM_REG_PC)
    if done <= pc < done + 8: break
    if len(marks) == 1:
        tot += 1
        if start <= pc < end: h[(pc - start) // 32 * 32] += 1; n += 1
    if uc.reg_read(UC_ARM_REG_CPSR) & 0x20: pc |= 1
print('%s: %d of %d samples (%.1f%%), %.3g instructions' % (fn, n, tot, 100.0 * n / max(1, tot), n * SL))
for off, v in sorted(h.items()):
    if v * 200 >= n: print('  +0x%04x  %5.1f%%' % (off, 100.0 * v / n))
