#!/usr/bin/env python3
"""Instruction counts of library jobs on an emulated Cortex-A9 (Unicorn; runs in svc705-tools:1).

  icount.py <digi_check.bin> <digi_check.sym> <job> <capture.raw|-> [frames] [submode] [budget]

Loads the freestanding image (test/arm/arm_main.c) at 0x20100000, writes the job and the capture into RAM, runs
from _start to done() in slices of SLICE instructions and reports the instructions executed between the two
icount_mark() calls (resolution SLICE), the number of poll points and the longest stretch without one.
The instruction count is exact to the slice; turning it into time needs cycles per instruction, which this does
not measure: the report uses the project's convention of 2 cycles per instruction at 384 MHz (192 MIPS) and
says so.  It is an estimate, not a measurement on hardware.
"""
import struct, sys, time
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UcError
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_CPSR, UC_CPU_ARM_CORTEX_A9

SLICE = 20000
MIPS = 192.0
JOBS = {'ft8': 1, 'wspr': 2, 'jt4': 3, 'pi4': 4, 'fe12': 5, 'feiq': 6, 'fe48': 7, 'wf': 8, 'cw': 9, 'dcf77': 10, 'eczas': 11, 'ft4': 12, 'simd': 13, 'link': 100}
# 32-bit IQ front ends: the capture holds int32 pairs I, Q and <frames> = pairs must be given (test_fe32 gen writes them);
# submode 0 = automatic gain, else fixed exponent submode - 100.  steps = gain changes, polls = clipped, stack_peak = exponent.
JOBS.update({'fe32_12': 20, 'fe32_48': 21, 'feiq16': 22})
# Q65: submode = period_s * 10 + sub-mode 0..4 (603 = Q65-60D, 150 = Q65-15A)
JOBS.update({'q65': 14})

def main():
    binf, symf, job, cap = sys.argv[1:5]
    frames = int(sys.argv[5]) if len(sys.argv) > 5 else None
    sub = int(sys.argv[6]) if len(sys.argv) > 6 else 0
    budget = int(sys.argv[7]) if len(sys.argv) > 7 else 0
    sym = {}
    for line in open(symf):
        p = line.split()
        if len(p) == 3:
            sym[p[2]] = int(p[0], 16)
    img = open(binf, 'rb').read()
    data = b'' if cap == '-' else open(cap, 'rb').read()
    if not frames:
        frames = len(data) // 2
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
    uc.mem_map(0x20000000, 0x00A00000)
    uc.mem_write(0x20100000, img)
    if len(data) > 0x200000:
        raise SystemExit('capture too large')
    uc.mem_write(0x20700000, data)
    ja = sym['icount_job']
    uc.mem_write(ja, struct.pack('<IIII', JOBS[job], frames, sub, budget))
    st = {'slices': 0, 'marks': [], 'polls': [], }
    pcs = []
    funcs = sorted((a, n) for n, a in sym.items() if 0x20100000 <= a < 0x20300000)
    def on_mark(u, addr, size, ud):
        st['marks'].append(st['slices'])
    def on_poll(u, addr, size, ud):
        st['polls'].append(st['slices'])
    uc.hook_add(UC_HOOK_CODE, on_mark, begin=sym['icount_mark'], end=sym['icount_mark'])
    if 'digi_pdec_poll' in sym:
        uc.hook_add(UC_HOOK_CODE, on_poll, begin=sym['digi_pdec_poll'], end=sym['digi_pdec_poll'])
    done = sym['done']
    pc = sym['_start']
    t0 = time.time()
    while True:
        try:
            uc.emu_start(pc, 0xFFFFFFF0, count=SLICE)
        except UcError as e:
            raise SystemExit('emulation fault at pc=%#x after %d slices: %s' % (uc.reg_read(UC_ARM_REG_PC), st['slices'], e))
        st['slices'] += 1
        pc = uc.reg_read(UC_ARM_REG_PC)
        pcs.append(pc)
        if done <= pc < done + 8:
            break
        if uc.reg_read(UC_ARM_REG_CPSR) & 0x20:      # libgcc's helpers are Thumb-2 in this multilib: resume in Thumb state
            pc |= 1
        if st['slices'] > 4000000:
            raise SystemExit('gave up after %d instructions' % (st['slices'] * SLICE))
    H = 36
    raw = bytes(uc.mem_read(ja, H + 4 * 44 + 20))
    energy = struct.unpack('<f', raw[H + 192: H + 196])[0]
    _, _, _, _, steps, nres, polls, stack, rc = struct.unpack('<IIIIIIIIi', raw[:H])
    texts = [raw[H + 44 * i: H + 44 * (i + 1)].split(b'\0')[0].decode('ascii', 'replace') for i in range(4)]
    snr = struct.unpack('<4f', raw[H + 176: H + 176 + 16])
    m = st['marks']
    ins = (m[1] - m[0]) * SLICE if len(m) >= 2 else st['slices'] * SLICE
    gaps = [b - a for a, b in zip([m[0]] + st['polls'], st['polls'] + [m[1]])] if len(m) >= 2 and st['polls'] else []
    gap = max(gaps) * SLICE if gaps else 0
    gi = gaps.index(max(gaps)) if gaps else 0
    big = sum(1 for g in gaps if g * SLICE > 1e6)
    where = ''
    if gaps:
        import bisect, collections
        seq = [m[0]] + st['polls'] + [m[1]]
        a, b = seq[gi], seq[gi + 1]
        addrs = [f[0] for f in funcs]
        cnt = collections.Counter(funcs[max(0, bisect.bisect_right(addrs, q) - 1)][1] for q in pcs[a:b])
        where = ' gap_in=' + ','.join('%s:%d' % kv for kv in cnt.most_common(3))
        tot = collections.Counter(funcs[max(0, bisect.bisect_right(addrs, q) - 1)][1] for q in pcs[m[0]:m[1]])
        where += ' top=' + ','.join('%s:%.0f%%' % (k, 100.0 * v / max(1, m[1] - m[0])) for k, v in tot.most_common(int(__import__('os').environ.get('ICOUNT_TOP', '6'))))
    if job.startswith('fe'):
        where += ' fe_mean_square=%.6g' % energy
    print('job=%s frames=%d instr=%.4g est_ms=%.0f polls=%d steps=%d max_gap_instr=%.3g (after poll %d; %d gaps > 1e6) max_gap_est_ms=%.2f results=%d rc=%d stack_peak=%d emu_s=%.0f %s' % (
        job, frames, ins, ins / MIPS / 1e3, len(st['polls']), steps, gap, gi, big, gap / MIPS / 1e3, nres, rc, stack, time.time() - t0,
        ' | '.join('%s (%+.0f dB)' % (t, s) for t, s in zip(texts, snr) if t) + where
        + (' texts_fnv=%08x' % struct.unpack('<I', bytes(uc.mem_read(ja + H + 4 * 44 + 20, 4)))[0] if nres and job in ('ft8', 'ft4', 'wspr', 'jt4', 'pi4', 'q65') else '')
        + (' simd: %d values, %d outside tolerance, %d not bit-identical, kernels=%s' % (nres, rc, steps, 'NEON' if stack else 'C') if job == 'simd' else '')))

main()
