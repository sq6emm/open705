"""DC-DC sync outputs (rtl/dcsync.v behind rtl/cmd_snoop.v): the divider, the modes, the reset
state and the guarantee that no output can ever leave the sync range of a converter on its net.

The ranges are data-sheet numbers (fpga/docs/datasheets, DATASHEET_CHECK.md section 7), written
here independently of rtl/ic705_params.vh; quartus/check_pins.py --full compares the header with
them statically."""
import random
import re
import sys

import simlib as S
from simlib import M

FS = 64.512e6
# net -> (bit in the log digit, f min, f max [Hz], duty min, duty max) = the intersection of the
# ranges of every converter on that net
NETS = {
    'DCCLK1_P': (0, 0.8e6, 1.6e6, 0.20, 0.55),     # IC2, IC3 ADP2370, FSEL = VIN
    'DCCLK1_N': (1, 0.8e6, 1.4e6, 0.30, 0.90),     # IC1 TPS62110
    'DCCLK2_P': (2, 2.65e6, 3.35e6, 0.20, 0.80),   # IC41, IC201 TPS62300
    'DCCLK2_N': (3, 2.65e6, 3.35e6, 0.20, 0.80),   # IC501, IC502 TPS62300
}
G1 = range(49, 77)          # dividers the design accepts for DCCLK1 (P_DC1_NMIN..NMAX)
G2 = range(21, 24)          # for DCCLK2
OP = 0xA7
LOW, CLK, HIGH, RSV = 0, 1, 2, 3
TAIL = 50                   # clocks before a marker in which the next word may already act (SPI half period <= 250 ns)


def word(m1p, m1n, m2p, m2n, n1, n2, op=OP):
    return op << 24 | m2n << 22 | m2p << 20 | m1n << 18 | m1p << 16 | (n1 & 255) << 8 | (n2 & 255)


def run(cmd, name, script):
    fin, fout = S.work(name + '_in.txt'), S.work(name + '_out.txt')
    with open(fin, 'w') as f:
        f.write(''.join('%08x %d %d\n' % s for s in script))
    S.run(cmd, {'script': fin, 'out': fout})
    seg, cur = [], []                      # seg[0] = before the first word, seg[k + 1] = after word k
    for ln in open(fout).read().split():
        if ln.startswith('#'):
            seg.append(cur)
            cur = []
        else:
            cur.append(int(ln, 16))
    seg.append(cur)
    # a word acts from its 32nd SPI clock, i.e. up to two half periods (+ the synchroniser) before
    # its marker: drop that tail, so that segment k + 1 holds only what word k set up
    return [s[:-TAIL] for s in seg[:-1]] + [seg[-1]], [v for s in seg for v in s]


def bits(samples, bit):
    return [(v >> bit) & 1 for v in samples]


def runs(b):
    """run lengths of a 0/1 list: [(level, length)]"""
    out = []
    for v in b:
        if out and out[-1][0] == v:
            out[-1][1] += 1
        else:
            out.append([v, 1])
    return out


def steady(b, n):
    """b is a clock of period n clk with floor(n / 2) high, ignoring the cut runs at both ends"""
    r = runs(b)[1:-1]
    return len(r) >= 4 and all(ln == (n // 2 if lv else n - n // 2) for lv, ln in r)


def rise_gaps(b):
    idx = [i for i in range(1, len(b)) if b[i] and not b[i - 1]]
    return [j - i for i, j in zip(idx, idx[1:])]


def main(sim='verilator'):
    cmd = S.build('tb_dcsync', 'tb_dcsync', {}, sim)

    # header against this file's own numbers
    hdr = open(S.RTL + '/ic705_params.vh').read()
    par = {k: int(v) for k, v in re.findall(r"`define\s+(P_DC[12]_N(?:MIN|MAX))\s+8'd(\d+)", hdr)}
    S.check('params: divider windows as documented', par == dict(P_DC1_NMIN=G1[0], P_DC1_NMAX=G1[-1], P_DC2_NMIN=G2[0], P_DC2_NMAX=G2[-1]), str(par))
    bad = []
    for name, (bit, fmin, fmax, dmin, dmax) in NETS.items():
        for n in (G1 if name.startswith('DCCLK1') else G2):
            f = FS / n
            d = (n // 2) / n if name.endswith('_P') else (n - n // 2) / n
            if not (fmin * 1.05 <= f <= fmax * 0.95 and dmin + 0.02 <= d <= dmax - 0.02):
                bad.append((name, n, f, d))
    S.check('every accepted divider is inside every converter range, 5 % clear', not bad,
            'DCCLK1 %.4f .. %.4f MHz, DCCLK2 %.4f .. %.4f MHz %s' % (FS / G1[-1] / 1e6, FS / G1[0] / 1e6, FS / G2[-1] / 1e6, FS / G2[0] / 1e6, bad or ''))

    # 1. reset state and foreign words
    seg, _ = run(cmd, 'dc_a', [(0x02000010, 200, 400), (0x130226C8, 200, 400), (0x3100CB33, 200, 400),
                            (word(CLK, CLK, CLK, CLK, 64, 21, op=0xA6), 200, 400),
                            (word(CLK, CLK, CLK, CLK, 64, 21), 200, 2000)])
    def dflt(b):
        return (steady(bits(b, 0)[100:], 56) and steady(bits(b, 2)[100:], 21)
                and all(p ^ q for p, q in zip(bits(b, 0)[100:], bits(b, 1)[100:]))
                and all(p ^ q for p, q in zip(bits(b, 2)[100:], bits(b, 3)[100:])))
    S.check('reset: default sync before any word (DCCLK1 = clk / 56, DCCLK2 = clk / 21, N = not P)',
            len(seg[0]) >= 590 and dflt(seg[0][-500:]), '%d clocks' % len(seg[0]))
    assert len(seg) == 6
    S.check('stock words 02 / 13 / 31 and a near-miss opcode A6 leave the default', all(dflt(s) for s in seg[1:5]))
    b = seg[5]
    ok = (steady(bits(b, 0)[100:], 64) and steady(bits(b, 2)[100:], 21)
          and all(p ^ q for p, q in zip(bits(b, 0)[100:], bits(b, 1)[100:]))
          and all(p ^ q for p, q in zip(bits(b, 2)[100:], bits(b, 3)[100:])))
    S.check('word A7 55 40 15: DCCLK1 = clk / 64, DCCLK2 = clk / 21, N = complement of P', ok,
            '%.4f MHz, %.4f MHz' % (FS / 64 / 1e6, FS / 21 / 1e6))

    # 2. every divider value 0..255 on both groups
    sc = [(word(CLK, CLK, CLK, CLK, n, n), 100, 700) for n in range(256)]
    seg, _ = run(cmd, 'dc_b', sc)
    wrong, nclk1, nclk2 = [], 0, 0
    for n in range(256):
        s = seg[n + 1][160:]                 # the previous divider's last period has ended
        for g, rng, pb in ((1, G1, 0), (2, G2, 2)):
            p, q = bits(s, pb), bits(s, pb + 1)
            if n in rng:
                good = steady(p, n) and all(x ^ y for x, y in zip(p, q))
                nclk1 += g == 1
                nclk2 += g == 2
            else:
                good = not any(p) and not any(q)
            if not good:
                wrong.append((g, n))
    S.check('all 256 dividers: a clock of exactly clk / N inside the window, static low outside', not wrong and nclk1 == 28 and nclk2 == 3,
            'clock for %d / %d values, wrong: %s' % (nclk1, nclk2, wrong[:6]))

    # 3. modes, per net
    cases = [(LOW, LOW, LOW, LOW), (HIGH, HIGH, HIGH, HIGH), (RSV, RSV, RSV, RSV), (CLK, LOW, LOW, CLK),
             (LOW, CLK, CLK, HIGH), (HIGH, CLK, CLK, LOW), (CLK, HIGH, HIGH, CLK)]
    seg, _ = run(cmd, 'dc_c', [(word(*c, 64, 22), 100, 900) for c in cases] + [(word(HIGH, HIGH, HIGH, HIGH, 0, 0), 100, 600),
                                                                          (word(CLK, CLK, CLK, CLK, 80, 20), 100, 600)])
    wrong = []
    for k, c in enumerate(cases):
        s = seg[k + 1][200:]
        for j, (m, n) in enumerate(zip(c, (64, 64, 22, 22))):
            b = bits(s, j)
            if m == CLK:
                r = runs(b)[1:-1]
                hi = n // 2 if j % 2 == 0 else n - n // 2
                good = len(r) >= 4 and all(ln == (hi if lv else n - hi) for lv, ln in r)
            else:
                good = all(v == (m == HIGH) for v in b)
            if not good:
                wrong.append((c, j))
    S.check('modes per net: 00 / 11 low, 10 high, 01 clock; a static net is not the complement', not wrong, str(wrong))
    S.check('static high needs no divider; an illegal divider in clock mode gives low, not high',
            all(v == 15 for v in seg[8][200:]) and not any(seg[9][200:]))

    # 4. random reconfiguration at run time: nothing may ever be faster than the window allows
    rnd = random.Random(705)
    sc = []
    for _ in range(1500):
        legal = rnd.random() < 0.7
        n1 = rnd.choice(G1) if legal else rnd.randrange(256)
        n2 = rnd.choice(G2) if legal else rnd.randrange(256)
        op = OP if rnd.random() < 0.9 else rnd.choice([0x00, 0x02, 0x13, 0x22, 0x30, 0x31, 0xA5])
        sc.append((word(*[rnd.choice([LOW, CLK, CLK, CLK, HIGH, RSV]) for _ in range(4)], n1, n2, op=op),
                   rnd.choice([40, 60, 100, 250]), rnd.randrange(0, 400)))
    seg, allv = run(cmd, 'dc_d', sc)                # allv: every clock of the run, unbroken
    worst, bad = {}, []
    for name, (bit, fmin, fmax, dmin, dmax) in NETS.items():
        nmin = G1[0] if name.startswith('DCCLK1') else G2[0]
        b = bits(allv, bit)
        gaps = rise_gaps(b)
        rl = runs(b)[1:-1]
        worst[name] = (min(gaps), min(ln for lv, ln in rl))
        if min(gaps) < nmin or min(ln for lv, ln in rl) < nmin // 2 or FS / min(gaps) > fmax:
            bad.append(name)
    S.check('1500 random words (legal, illegal, foreign opcodes, 4 SPI speeds): no period below NMIN, no pulse below NMIN / 2',
            not bad and len(allv) > 400000,
            '; '.join('%s min period %d clk = %.3f MHz, min pulse %d' % (k, v[0], FS / v[0] / 1e6, v[1]) for k, v in worst.items()))
    # the bench must be able to fail: the old design (BCLK on every net) breaks the DCCLK1 rule
    old = ([1] * 11 + [0] * 10) * 50
    S.check('self-check: 3.072 MHz on a DCCLK1 net is caught by the same rule', min(rise_gaps(old)) < G1[0] and FS / min(rise_gaps(old)) > NETS['DCCLK1_N'][2])
    return S.summary()


if __name__ == '__main__':
    sys.exit(main(*sys.argv[1:]))
