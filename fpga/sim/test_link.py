"""CPU <-> IF-DSP control path through ic705_core (tb_link.sv), against the radio run of 2026-12-08:
our full design + ICOM's IF-DSP 3.06 gave `run ifdsp` FAIL "IF-DSP started (HSK1 high) but identity
word 1 of 6: HSK0 stays high" (out/radio2/fpga_own.txt), ICOM's bitstream PASS 6/6.

The CPU's RSPI3 sends every 32-bit word as four 8-bit frames with DSPCS negated between them
(SPCMD0 0xE70C, SSLKP = 0). The FPGA must decode the boot-select words 02000090 / 020000a0 from
that, or route 1 never connects the flash to the SHARC's boot SPI and the SHARC never runs.

Scenarios: the RZ/A1 framing with the diag's 5 us between words and stock's 20 us, a stray
partial byte before the first word (resynchronisation), and one 32-bit CS frame per word (the old
test bench framing, must keep working). Each must give the PASS line of t_ifdsp with identity
values that are the flash tags read through route 2, route 1 then 2 decoded, no bus contention,
and the transmit ban: word 00 bit 23 never moves the DAC off mid-scale or raises AMS.
"""
import os
import random
import re
import sys

import simlib as S


def rev32(x):
    return int('{:032b}'.format(x)[::-1], 2)


def boot_image(path, bad_tag=False):
    """Region 1 as IC553 holds it: 8 tag bytes, then an ADI loader stream (r1ldr.py format) stored as
    big-endian bit-reversed u32, kernel 384 words + one block of every tag, FINAL_INIT last. Returns
    the stream length in bytes (up to the end of FINAL_INIT)."""
    rnd = random.Random(7)
    w = [rnd.getrandbits(32) for _ in range(384)]                       # kernel
    def blk(tag, cnt, n):
        w.extend([tag, cnt, rnd.getrandbits(19)] + [rnd.getrandbits(32) for _ in range(n)])
    blk(4, 3, 3)                                                         # INIT_L32
    blk(1, 0x1B40, 0)                                                    # ZERO_LDATA
    blk(3, 5, 3)                                                         # INIT_L16, ceil(5/2)
    blk(5, 3, 6)                                                         # INIT_L48, 3 * ceil(3/2)
    blk(2, 0x17, 0)                                                      # ZERO_L48
    blk(0x00010004, 2, 2)                                                # flag bits above the tag byte
    blk(4, 0, 0)                                                         # empty INIT_L32
    if bad_tag:
        blk(7, 4, 4)                                                     # unknown tag: the FPGA must let go
    blk(0, 0x2000, 384)                                                  # FINAL_INIT
    data = bytes((((i ^ 0x5A) + 4) & 0xFF) for i in range(8))          # tag bytes = the bench's pattern
    for v in w:
        data += rev32(v).to_bytes(4, 'big')
    with open(path, 'w') as f:
        f.write('\n'.join('%02x' % b for b in data) + '\n')
    return 4 * len(w), w[0]


def dbg_regs(log):
    """The 16 debug read-out words the bench read through dbg_port (A9 frame)."""
    a = re.search(r'dbg: id (\w+) version (\w+) dc (\w+) last (\w+) snoop (\w+) opt (\w+) dspc (\w+)', log)
    b = re.search(r'dbg: state (\w+) bits (\w+) cs (\w+) cmd (\w+) w0 (\w+) tag (\w+) cnt (\w+) mclk (\w+) live (\w+)', log)
    if not a or not b:
        return None
    return [int(x, 16) for x in a.groups() + b.groups()]


def check_dbg(name, log, w0):
    r = dbg_regs(log)
    if r is None:
        S.check('%s: debug read-out' % name, False, 'no dbg lines')
        return
    st = r[7]
    why, ph = (st >> 25) & 7, (st >> 22) & 7
    flags = {k: (st >> b) & 1 for k, b in (('started', 21), ('ds_on', 20), ('last', 19), ('done', 18), ('fin', 17))}
    ok = (r[0] == 0x705DF0D1 and r[1] == 0x46441108 and why == 1 and ph == 5 and all(flags.values())
          and r[10] == 0x03040008 and r[11] == w0 and (r[4] & 3) == 2 and r[14] > 0 and (r[15] >> 13) & 1)
    S.check('%s: debug read-out (ID, released at FINAL_INIT, command 03040008, first word, MCLK, PLL lock)' % name,
            ok, 'id %08x state %08x (why %d ph %d %s) cmd %08x w0 %08x mclk %08x live %08x'
            % (r[0], st, why, ph, flags, r[10], r[11], r[14], r[15]))


SCEN = [
    ('RZ/A1 byte frames, 5 us between words (diag)', {'framing': 0, 'gap': 5000, 'junk': 0}),
    ('RZ/A1 byte frames, 20 us between words (stock)', {'framing': 0, 'gap': 20000, 'junk': 0}),
    ('RZ/A1 byte frames after a stray partial byte', {'framing': 0, 'gap': 5000, 'junk': 1}),
    ('RZ/A1 byte frames after a stray whole byte', {'framing': 0, 'gap': 5000, 'junk': 2}),
    ('RZ/A1 after an A7 word split by a 4 us stall', {'framing': 0, 'gap': 5000, 'junk': 3}),
    ('one 32-bit DSPCS frame per word', {'framing': 1, 'gap': 5000, 'junk': 0}),
    ('slow boot clock (1 MHz, as the RAM-image boot)', {'framing': 0, 'gap': 5000, 'junk': 0, 'ckh': 500}),
]


def main(sim='verilator'):
    cmd = S.build('tb_link', 'tb_link', {}, sim)
    good, bad = S.work('link_img.hex'), S.work('link_img_badtag.hex')
    (n_good, w0_good), (n_bad, _) = boot_image(good), boot_image(bad, bad_tag=True)
    for name, pa in SCEN:
        log = S.run(cmd, dict(pa, img=good, nstream=n_good, hwr=1))
        check_dbg(name, log, w0_good)
        res = re.search(r'^ifdsp_result: (.*)$', log, re.M)
        res = res.group(1) if res else 'no result line'
        S.check('%s: t_ifdsp' % name, res.startswith('PASS'), res)
        o = re.search(r'overlap: IF side (\d+), flash side (\d+), RBT_DI_DV outside route 3 (\d+) clk; boot\s+(NOT complete|complete)', log)
        S.check('%s: boot stream intact, no driver overlap (IF / flash / DV)' % name,
                o is not None and o.group(4) == 'complete' and o.group(1) == o.group(2) == o.group(3) == '0',
                o.group(0) if o else 'missing')
        m = re.search(r'rt_mode after 02000090: (\d+), after 020000a0: (\d+); contention (\d+)', log)
        S.check('%s: route 1 then 2, no contention' % name,
                m is not None and m.group(1) == '1' and m.group(2) == '2' and m.group(3) == '0',
                m.group(0) if m else 'missing')
        S.check('%s: identity = flash tags via route 2' % name, 'ident_values: match the flash tags' in log)
        sp = re.search(r'spurious route 1: mode (\d+), IF-side overlap (\d+) clk', log)
        S.check('%s: route 1 without a boot stream drives nothing' % name,
                sp is not None and sp.group(1) == '1' and sp.group(2) == '0', sp.group(0) if sp else 'missing')
        t = re.search(r'txban: decoded tx (\d+) demod (\w+), cycles with DAC != 800 or AMS high: (\d+)', log)
        S.check('%s: transmit ban (TX + AM decoded, DAC mid-scale, AMS low)' % name,
                t is not None and t.group(1) == '1' and t.group(2) == '0a' and t.group(3) == '0',
                t.group(0) if t else 'missing')
        d = re.search(r'dcsync: dc_cfg (\w+), DCCLK outputs (\d+)', log)
        # (since 2026-12-08 the power-on default is sync 55 36 15: a split A7 word must leave it)
        S.check('%s: DC-DC sync word not loaded, the default 553815 kept (N = not P)' % name,
                d is not None and d.group(1) == '553815' and d.group(2)[0] != d.group(2)[1] and d.group(2)[2] != d.group(2)[3],
                d.group(0) if d else 'missing')
        for l in log.splitlines():
            if l.startswith(('sharc:', 'tb_link:')):
                print('     ' + l)
    # fail-safe: a stream the FPGA cannot follow (unknown tag) -> it lets go at once; the boot fails,
    # but nothing is ever driven against the SHARC
    log = S.run(cmd, {'framing': 0, 'gap': 5000, 'junk': 0, 'img': bad, 'nstream': n_bad, 'limit': 0x3000, 'hwr': 1})
    o = re.search(r'overlap: IF side (\d+), flash side (\d+), RBT_DI_DV outside route 3 (\d+) clk; boot\s+(NOT complete|complete)', log)
    S.check('unknown loader tag: FPGA releases RBT_*_IF, boot incomplete, no overlap',
            o is not None and o.group(4).startswith('NOT') and o.group(1) == o.group(2) == o.group(3) == '0',
            o.group(0) if o else 'missing')
    icom_scenarios(cmd)
    return S.summary()


def icom_scenarios(cmd):
    """ICOM's own region 1 (IF-DSP 3.06, 705E 1.40), made by out/fpga/r1_headers.py from
    <decoded 705E140>/dsp.image.bin (outside this container)."""
    img = S.work('icom_r1.hex')
    if not os.path.exists(img):
        print('SKIP ICOM region-1 scenarios: %s missing (out/fpga/r1_headers.py makes it)' % img)
        return
    n = 36087 * 4
    # the radio run of 2026-12-08 (out/radio2/log_fpga_own2.txt): SPI_DS_I passed straight through
    # (A8 bit 0 = 1, the da4ccd7c behaviour) -> asserted before RESETOUT -> the SHARC never boots
    log = S.run(cmd, {'framing': 0, 'gap': 5000, 'junk': 0, 'img': img, 'nstream': n, 'limit': 0x40000,
                      'hwr': 1, 'r1opt': 1})
    want = ['sharc: 40000 bytes clocked, 0 HSK0 pauses', 'stream complete', 'HSK1              stayed high',
            'identity word 1 of 6: HSK0 stays high', 'hwr: ds_violation 1']
    S.check('ICOM stream, SPI_DS_I passed through (A8 = 1): the radio failure of 2026-12-08, line for line',
            all(w in log for w in want), '; '.join(l for l in log.splitlines() if l.startswith(('sharc:', 'ifdsp_result'))))
    # the new default: SPI_DS_I asserted after the reset wait
    log = S.run(cmd, {'framing': 0, 'gap': 5000, 'junk': 0, 'img': img, 'nstream': n, 'limit': 0x40000, 'hwr': 1})
    res = re.search(r'^ifdsp_result: (.*)$', log, re.M)
    S.check('ICOM stream, default SPI_DS_I: t_ifdsp PASS, program 3.06 identity', res is not None and
            res.group(1).startswith('PASS') and 'f0333036' in res.group(1), res.group(1) if res else 'no result')
    o = re.search(r'overlap: IF side (\d+), flash side (\d+), RBT_DI_DV outside route 3 (\d+) clk; boot\s+(NOT complete|complete)', log)
    S.check('ICOM stream: whole stream delivered, no driver overlap', o is not None and o.group(4) == 'complete'
            and o.group(1) == o.group(2) == o.group(3) == '0', o.group(0) if o else 'missing')
    check_dbg('ICOM stream', log, 0x000000A5)


if __name__ == '__main__':
    sys.exit(main(*sys.argv[1:]))
