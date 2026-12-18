#!/usr/bin/env python3
"""Instruction counts of the DVB-S receiver on an emulated Cortex-A9 (Unicorn; runs in svc705-tools:1).

  icount.py <datv_check.bin> <datv_check.sym> <capture.raw> <8|16> <fs> <symrate> <rate 0..5> <warm pairs> [expected hash]

Pattern of main/digi/tools/icount.py: loads the freestanding image (test/arm/arm_main.c) at 0x20100000, writes the job
and the capture into RAM, runs from _start to done() in slices of SLICE instructions and reports the instructions
executed between the two icount_mark() calls (the receiver in lock, after `warm` pairs), per input sample and per
second of signal, and where they went (pc sampled once per slice).  Instructions are exact to the slice; time needs
cycles per instruction, which this does not measure: the report uses the project's convention of 2 cycles per
instruction at 384 MHz (192 MIPS) and says so.  An estimate, not a measurement on hardware.
"""
import bisect, collections, struct, sys, time
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UcError
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_CPSR, UC_CPU_ARM_CORTEX_A9

SLICE = 10000
MIPS = 192.0


def main():
    binf, symf, cap, fmt, fs, rs, rate, warm = sys.argv[1:9]
    want = int(sys.argv[9], 16) if len(sys.argv) > 9 else None
    fmt, fs, rs, rate, warm = int(fmt), int(fs), int(rs), int(rate), int(warm)
    sym = {}
    for line in open(symf):
        p = line.split()
        if len(p) == 3: sym[p[2]] = int(p[0], 16)
    img = open(binf, 'rb').read()
    data = open(cap, 'rb').read()
    npairs = len(data) // (2 if fmt == 8 else 4)
    if len(data) > 0x280000: raise SystemExit('capture too large')
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A9)
    uc.mem_map(0x20000000, 0x00A00000)
    uc.mem_write(0x20100000, img)
    uc.mem_write(0x20700000, data)
    ja = sym['icount_job']
    uc.mem_write(ja, struct.pack('<6I', fmt, npairs, fs, rs, rate, warm))
    st = {'slices': 0, 'marks': []}
    pcs = []
    funcs = sorted((a, n) for n, a in sym.items() if 0x20100000 <= a < 0x20300000)
    addrs = [f[0] for f in funcs]
    uc.hook_add(UC_HOOK_CODE, lambda u, a, s, d: st['marks'].append(st['slices']), begin=sym['icount_mark'], end=sym['icount_mark'])
    import os
    blocks = collections.Counter()
    if os.environ.get('ICOUNT_PCS'):                     # exact profile: instructions per translated block (slow)
        from unicorn import UC_HOOK_BLOCK
        def on_block(u, a, s, d):
            if len(st['marks']) == 1: blocks[a] += s // 4
        uc.hook_add(UC_HOOK_BLOCK, on_block)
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
        if done <= pc < done + 8: break
        if uc.reg_read(UC_ARM_REG_CPSR) & 0x20: pc |= 1
        if st['slices'] > 2000000: raise SystemExit('gave up after %d instructions' % (st['slices'] * SLICE))
    o = struct.unpack('<7I3f', bytes(uc.mem_read(ja + 24, 40)))
    packets, uncorr, lock, h, symbols, relocks, warm_packets = o[:7]
    m = st['marks']
    ins = (m[1] - m[0]) * SLICE
    n = npairs - warm
    tot = collections.Counter(funcs[max(0, bisect.bisect_right(addrs, q) - 1)][1] for q in pcs[m[0]:m[1]])
    top = ', '.join('%s %.0f%%' % (k, 100.0 * v / max(1, m[1] - m[0])) for k, v in tot.most_common(8))
    per_s = ins / n * fs
    print('fs=%d symrate=%d rate=%d fmt=s%d: %d pairs measured (after %d warm-up): %.4g instructions = %.1f per input sample = %.1f per symbol = %.1f M per second of signal'
          % (fs, rs, rate, fmt, n, warm, ins, ins / n, ins / n * fs / rs, per_s / 1e6))
    print('  estimated CPU share at 192 MIPS (384 MHz, 2 cycles per instruction assumed): %.1f %%' % (100.0 * per_s / (MIPS * 1e6)))
    print('  packets=%d (%d during warm-up) uncorrectable=%d lock=%x relocks=%d symbols=%d MER=%.1f dB BER_in=%.2e carrier=%+.0f Hz hash=%08x%s  (emulation %.0f s)'
          % (packets, warm_packets, uncorr, lock, relocks, symbols, o[7], o[8], o[9], h,
             '' if want is None else (' = host' if want == h else ' != host %08x: MISMATCH' % want), time.time() - t0))
    print('  where: ' + top)
    if blocks:                                           # the n busiest blocks, instructions per input sample (for addr2line on out/datv/arm/datv_check.elf)
        print('  pcs: ' + ' '.join('%x:%.1f' % (k, v / n) for k, v in blocks.most_common(int(os.environ['ICOUNT_PCS']))))
    if want is not None and want != h: sys.exit(1)


main()
