#!/usr/bin/env python3
"""M2 discovery bitstream: the pad-level top inside a board model (sim/tb_disc.sv, Icarus).

Per scenario the hidden balls get a scrambled assignment (within their bank voltage group: the
AD9266 pins on the 1.8 V balls, the clock copy on the 3.3 V balls). The test talks to the design
only through the SPI read-out, as the main CPU will, and the reference analysis
(model/m2_analyze.py) must find the clock ball, the DCO ball and the ADC pin order.
Run 1: link checks, one gate over all 64 channels, level polls, the contention checker's
self-test. Run 2 (script made from the result of run 1): one gate per data pin against the DCO,
with the strong tone and without a signal, plus the clock/DCO pair.
"""
import os
import random
import subprocess
import sys

import simlib as S

sys.path.insert(0, os.path.join(S.FPGA, 'model'))
import m2_map as M      # noqa: E402
import m2_analyze as A  # noqa: E402

FS = 1e9 / 15.5              # the bench's sample clock, Hz
GATE_NS = 500000
TONE_A, TONE_F = 29491, 50400


def build():
    os.makedirs(S.BUILD, exist_ok=True)
    out = os.path.join(S.BUILD, 'tb_disc.vvp')
    rtl = os.path.join(S.FPGA, 'rtl_m2')
    src = [os.path.join(S.HERE, 'tb_disc.sv')] + sorted(os.path.join(rtl, f) for f in os.listdir(rtl) if f.endswith('.v'))
    subprocess.run(['iverilog', '-g2012', '-s', 'tb_disc', '-o', out] + src, check=True)
    return ['vvp', '-n', out]


def make_roles(seed, with_clk=True):
    rnd = random.Random(seed)
    r18 = [3] + list(range(4, 12)) + [12, 1, 0, 0, 0]       # DCO, 8 data, OR, CSB/SCLK/SDIO + one more undriven
    r33 = [2 if with_clk else 0] + [0, 1] * 6               # clock copy, 12 undriven DAC inputs
    rnd.shuffle(r18)
    rnd.shuffle(r33)
    roles = {}                                              # channel index -> role, all 27 hidden balls
    for i, v in zip(M.HIDDEN_18, r18):
        roles[i] = v
    for i, v in zip(M.HIDDEN_33, r33):
        roles[i] = v
    assert sorted(roles) == [c.idx for c in M.HIDDEN]
    return roles


class Script:
    def __init__(self):
        self.lines = []

    def op(self, o, a=0, b=0):
        self.lines.append('%x %x %x' % (o, a, b))

    def wr(self, addr, val): self.op(1, addr, val)
    def rd(self, addr, n=1): self.op(2, addr, n)
    def wait(self, ns): self.op(3, 0, ns)
    def tone(self, amp, f): self.op(4, amp, f)

    def gate(self, a=0, b=0, ns=GATE_NS, status=False):
        self.wr(M.REG_CTRL, M.ctrl(0, 1, a, b))
        self.wr(M.REG_CTRL, M.ctrl(0, 0, a, b))
        self.wr(M.REG_CTRL, M.ctrl(1, 0, a, b))
        if status:
            self.wait(3000)
            self.rd(M.REG_STATUS)
        self.wait(ns)
        self.wr(M.REG_CTRL, M.ctrl(0, 0, a, b))
        self.wait(3000)
        if status:
            self.rd(M.REG_STATUS)


def run(cmd, name, roles, script, extra):
    mapf, cmdf, outf = S.work(name + '.map'), S.work(name + '.cmd'), S.work(name + '.out')
    with open(mapf, 'w') as f:
        f.write('\n'.join('%02x' % roles[c.idx] for c in M.HIDDEN) + '\n')      # bench order: hb[k] = M.HIDDEN[k]
    with open(cmdf, 'w') as f:
        f.write('\n'.join(script.lines) + '\n')
    S.run(cmd, dict(map=mapf, cmds=cmdf, out=outf, **extra))
    recs = []
    for ln in open(outf):
        p = ln.split()
        if p[0] == 'V':
            recs.append(('V', int(p[1]), int(p[2])))
        elif p[0] == 'W' or p[0] == 'X':
            recs.append((p[0], int(p[1], 16), int(p[2], 16), float(p[3])))
        else:
            recs.append((p[0], int(p[1], 16), int(p[2], 16), int(p[3])))
    return recs


class Recs:
    """the records of one run, one queue per tag (R reads, W writes, B/X wrong-magic frames, V)"""

    def __init__(self, recs):
        self.q = {}
        for x in recs:
            self.q.setdefault(x[0], []).append(x)
        self.xflags = sum(1 for x in recs if x[0] in 'RB' and x[3])

    def take(self, tag, n=1):
        out, self.q[tag] = self.q[tag][:n], self.q[tag][n:]
        assert len(out) == n, 'run ended early (%s)' % tag
        return out

    def gate_time(self):
        """seconds between the gate-on and the gate-off write of the next gate() sequence"""
        w = self.take('W', 4)
        assert w[2][2] & 1 and not w[3][2] & 1
        return (w[3][3] - w[2][3]) * 1e-9


def scenario(cmd, name, seed, dco_ps, clk_ps, with_clk=True, osc_dead=False, dly_run=False):
    roles = make_roles(seed, with_clk)
    truth = {r: i for i, r in roles.items() if r in range(2, 12)}
    ball = lambda i: M.CHANNELS[i].ball  # noqa: E731
    extra = dict(seed=seed, dco_ps=dco_ps, clk_ps=clk_ps, osc_hp_ps=6113)
    if osc_dead:
        extra['osc_dead'] = 1
    ck = lambda what, ok, detail='': S.check('%s %s' % (name, what), ok, detail)  # noqa: E731

    # ------------------------------------------------------------------ run 1
    s = Script()
    s.op(5, 0x5A)                                 # read with a wrong magic: no answer
    s.op(7, 0x5A, 0xDEADBEEF)                     # write with a wrong magic: ignored
    s.rd(M.REG_SCRATCH)
    s.rd(M.REG_ID, 2)
    s.wr(M.REG_SCRATCH, 0xCAFE1234)
    s.rd(M.REG_SCRATCH, 2)
    s.tone(TONE_A, TONE_F)
    s.gate(status=True)
    s.rd(M.REG_CNT, 64)
    s.rd(M.REG_C_OSC, 4)
    for i in range(32):
        s.rd(M.REG_LEVEL0, 2)
        s.wait(777 + 13 * i)
    s.wr(M.REG_CTRL, M.ctrl(0, 1))               # clear: every counter must read 0
    s.rd(M.REG_CNT, 64)
    s.rd(M.REG_C_OSC, 4)
    s.wr(M.REG_CTRL, 0)
    for m in (0xA6, 0x27, 0x53, 0xFF, 0x00):      # near misses of the magic byte
        s.op(5, m)
    s.op(10, 7)                                   # frames cut short: 7, 15, 16 bits
    s.op(10, 15)
    s.op(10, 16)
    s.op(11, 40)                                  # clocks with DSPCS high, DSPCS falling with DSPCK high
    s.rd(0x7F, 2)                                 # address wrap: CNT[63], then ID
    s.op(9)
    s.op(6, 1)
    s.wait(50)
    s.op(6, 0)
    s.op(9)
    R = Recs(run(cmd, name + '_1', roles, s, extra))
    b = R.take('B')[0]
    ck('wrong magic is not answered', b[2] in (0, 0xFFFFFFFF), 'read %08x (the bench pull level)' % b[2])
    ck('wrong-magic write ignored', R.take('R')[0][2] == 0)
    idw, ver = [x[2] for x in R.take('R', 2)]
    ck('ID word', idw == M.ID_WORD, '%08x' % idw)
    ck('VERSION word', ver == M.VERSION, '%08x' % ver)
    R.take('W')                                   # the scratch write
    sc = [x[2] for x in R.take('R', 2)]
    ck('scratch write / read / inverse', sc == [0xCAFE1234, 0xCAFE1234 ^ 0xFFFFFFFF], '%08x %08x' % tuple(sc))
    T = R.gate_time()
    st_on, st_off = R.take('R')[0][2], R.take('R')[0][2]
    cnt = [x[2] for x in R.take('R', 64)]
    c_osc, c_a, c_b, c_x = [x[2] for x in R.take('R', 4)]
    lv = [R.take('R', 2) for _ in range(32)]
    levels = [x[0][2] | x[1][2] << 32 for x in lv]
    zero = [x[2] for x in R.take('R', 68)]
    ck('CLR clears all counters', not any(zero) and any(cnt), '%d of 68 words non-zero after CLR' % sum(1 for z in zero if z))
    nm = [x[2] for x in R.take('B', 5)]
    ck('near-miss magic bytes are not answered', all(v in (0, 0xFFFFFFFF) for v in nm), ' '.join('%08x' % v for v in nm))
    wrap = [x[2] for x in R.take('R', 2)]
    ck('short frames / clocks without select are harmless, address wraps', wrap[1] == M.ID_WORD, 'read 7F.. = %08x %08x' % tuple(wrap))
    v0, v1 = R.take('V', 2)
    ck('no X / Z in any read word', R.xflags == 0, '%d words flagged' % R.xflags)
    ck('hidden balls never driven', v0[1] == 0, '%d differences between ball and board level' % v0[1])
    ck('FRM driven only inside read frames', v0[2] == 0 and v1[2] == 0, '%d violations' % v1[2])
    ck('contention checker sees an injected driver', v1[1] > v0[1], '%d events' % (v1[1] - v0[1]))
    res = A.first_map(cnt, levels)
    if with_clk:
        f = cnt[truth[2]] / T
        ck('clock ball frequency', abs(f / FS - 1) < 5e-4, '%.4f MHz (bench %.4f), gate %.1f us' % (f / 1e6, FS / 1e6, T * 1e6))
        ck('clock ball found', res['clk'] == truth[2], '%s (truth %s)' % (ball(res['clk']) if res['clk'] is not None else None, ball(truth[2])))
        ck('DCO count = clock count', abs(cnt[truth[3]] - cnt[truth[2]]) <= 2, '%d / %d' % (cnt[truth[3]], cnt[truth[2]]))
    else:
        ck('no clock ball reported', res['clk'] is None and all(cnt[i] == 0 for i in M.HIDDEN_33), '; '.join(res['notes']))
    ck('DCO ball found', res['dco'] == truth[3], '%s (truth %s)' % (ball(res['dco']) if res['dco'] is not None else None, ball(truth[3])))
    ck('8 data balls found', sorted(res['data']) == sorted(truth[r] for r in range(4, 12)), ' '.join(ball(i) for i in res['data']))
    exp_static = {i: ('high' if r in (1, 13) else 'low') for i, r in roles.items() if r in (0, 1, 12, 13)}
    ck('static balls and their levels', res['static'] == exp_static, '%d static, %d high' % (len(res['static']), sum(v == 'high' for v in res['static'].values())))
    fp = cnt[M.BY_PORT['FP_CLK'].idx] / T
    ck('named input FP_CLK counted', abs(fp / 1e6 - 1) < 0.01, '%.4f MHz' % (fp / 1e6))
    quiet = [c.port for c in M.NAMED if c.port not in ('FP_CLK', 'DSPCK', 'DSPCS', 'DSPR') and cnt[c.idx]]
    ck('static named inputs count 0', not quiet, ' '.join(quiet))
    # the 27th hidden ball N1 (channel 60) is observed like the other 26: its counter and level
    # must be what the board model put on it (roles are scrambled over all 14 1.8 V balls)
    n1 = M.BY_BALL['N1'].idx
    r1 = roles[n1]
    lv1 = A.level_summary(levels, n1)
    if r1 in (0, 1, 12, 13):
        ok1 = cnt[n1] == 0 and lv1 == ('high' if r1 in (1, 13) else 'low')
    elif r1 == 3:
        ok1 = abs(cnt[n1] / T / FS - 1) < 5e-4
    else:
        ok1 = cnt[n1] > A.ACTIVE_MIN and lv1 == 'mixed'
    ck('hidden ball N1 observed on channel 60', n1 == 60 and ok1, 'role %d, count %d, level %s' % (r1, cnt[n1], lv1))
    # stock-output nets: the board model holds DCCLK1/2, NASBS and AMS low (board pull-downs,
    # plain inputs) and the nets with the FPGA's weak pull-up high; the analysis must see exactly that
    dev = A.check_expected_levels(levels)
    ck('stock-output nets read their expected level (DCCLK1/2, NASBS, AMS low)', not dev and len(M.EXPECT_LEVEL) == 13
       and all(M.EXPECT_LEVEL[M.BY_PORT[p].idx] == 'low' for p in ('DCCLK1_P', 'DCCLK1_N', 'DCCLK2_P', 'DCCLK2_N', 'NASBS', 'AMS')),
       '%d nets checked, deviations: %s' % (len(M.EXPECT_LEVEL), dev))
    flip = [v ^ (1 << M.BY_PORT['DCCLK2_N'].idx) ^ (1 << M.BY_PORT['MCLK'].idx) for v in levels]
    dev = A.check_expected_levels(flip)
    ck('a wrong level on a stock-output net is reported', sorted(d[0] for d in dev) == ['DCCLK2_N', 'MCLK'], str(dev))
    flip = [v ^ (1 << M.BY_PORT['AMS'].idx) ^ (1 << M.BY_PORT['NASBS'].idx) for v in levels]
    ab, rv = A.split_level_deviations(A.check_expected_levels(flip))
    ck('AMS high is a review item, NASBS high an abort', [d[0] for d in ab] == ['NASBS'] and [d[0] for d in rv] == ['AMS'],
       'abort %s, review %s' % (ab, rv))
    dr = A.dac_report(cnt, levels)
    dac_clk = [c.ball for c in M.CHANNELS if c.ball in M.DAC_BALLS and roles[c.idx] == 2]
    ck('DAC balls: premise checked, order reported as not measurable', dr['active'] == dac_clk and dr['premise'] == (not dac_clk)
       and sorted(dr['differ']) == [8, 9, 10, 11] and len(dr['levels']) == 12, dr['verdict'])
    if osc_dead:
        ck('dead oscillator is reported', c_osc == 0 and cnt[M.CH_OSC] == 0 and st_on == 1 and st_off == 0,
           'C_OSC %d, CNT[61] %d, STATUS %x / %x' % (c_osc, cnt[M.CH_OSC], st_on, st_off))
        return
    fo = cnt[M.CH_OSC] / T
    ck('oscillator channel', abs(fo / (1e9 / 12.226) - 1) < 1e-3 and abs(c_osc - cnt[M.CH_OSC]) <= 4,
       '%.3f MHz, C_OSC %d, CNT[61] %d' % (fo / 1e6, c_osc, cnt[M.CH_OSC]))
    ck('STATUS follows the gate through the oscillator', st_on == 5 and st_off == 0, '%x / %x' % (st_on, st_off))
    if res['dco'] is None or res['clk'] is None or len(res['data']) != 8:
        ck('run 2 possible', False, 'first map incomplete')
        return

    # ------------------------------------------------------------------ run 2
    s = Script()
    s.tone(TONE_A, TONE_F)
    s.gate(res['clk'], res['dco'])
    s.rd(M.REG_C_OSC, 4)
    for amp in (TONE_A, 0):
        s.tone(amp, TONE_F)
        s.wait(2000)
        for p in res['data']:
            s.gate(p, res['dco'])
            s.rd(M.REG_CNT + M.CH_AR, 2)
            s.rd(M.REG_CNT + res['dco'])
    if dly_run:                                   # second sampling phase: B delayed (CTRL bit 24)
        s.tone(TONE_A, TONE_F)
        s.wait(2000)
        for p in res['data']:
            s.wr(M.REG_CTRL, M.ctrl(0, 1, p, res['dco'], 1))
            s.wr(M.REG_CTRL, M.ctrl(0, 0, p, res['dco'], 1))
            s.wr(M.REG_CTRL, M.ctrl(1, 0, p, res['dco'], 1))
            s.wait(GATE_NS)
            s.wr(M.REG_CTRL, M.ctrl(0, 0, p, res['dco'], 1))
            s.wait(3000)
            s.rd(M.REG_CNT + M.CH_AR, 2)
            s.rd(M.REG_CNT + res['dco'])
    R = Recs(run(cmd, name + '_2', roles, s, extra))
    R.gate_time()
    c_osc, c_a, c_b, c_x = [x[2] for x in R.take('R', 4)]
    exp = abs(dco_ps - clk_ps) / 7750.0
    exp = exp if exp <= 1 else 2 - exp
    ck('clock / DCO duty and phase', abs(c_a / c_osc - 0.5) < 0.02 and abs(c_b / c_osc - 0.5) < 0.02 and abs(c_x / c_osc - exp) < 0.03,
       'duty %.3f / %.3f, differ %.3f of the time (bench %.3f = %.0f deg)' % (c_a / c_osc, c_b / c_osc, c_x / c_osc, exp, exp * 180))
    runs = []
    for amp in (TONE_A, 0):
        d = {}
        for p in res['data']:
            R.gate_time()
            n_r, n_f = [x[2] for x in R.take('R', 2)]
            n = R.take('R')[0][2]
            d[p] = (n_r / (n / 4.0), n_f / (n / 4.0))
        runs.append(d)
    ck('counters restart from 0 at every gate', abs(n / (GATE_NS * 1e-9) / FS - 1.046) < 0.03, 'DCO count of the 16th gate %d (one gate = about %d)' % (n, int(1.046 * GATE_NS * 1e-9 * FS)))
    order, odd_on, how = A.order_pins(runs)
    want = [truth[r] for r in range(11, 3, -1)]
    ck('ADC pin order D15_D14 .. D5_D4', order[:6] == want[:6], ' '.join(ball(i) for i in order[:6]))
    # D3_D2 and D1_D0 are random in both runs; only bit 3 is about 1 % slower, which a 0.5 ms
    # gate cannot resolve (needs >= 50 ms on the radio): the pair is found, its order is not.
    ck('lowest two pins found as a pair, flagged low confidence', sorted(order[6:]) == sorted(want[6:]) and all(how[p] == 'fine' for p in order[6:]),
       '%s (order %s)' % (' '.join(ball(i) for i in order[6:]), 'right' if order[6:] == want[6:] else 'not resolved'))
    # the bench: odd bit in the first half; a DCO edge 0.3 ns after the data change latches the
    # new (odd) bit on its rising edge, 0.3 ns before it the previous (even) one.
    hyp = A.adc_hypothesis(order)
    ck('ADC order hypothesis is reported', hyp in ('design', 'reversed', 'neither', 'design (lowest two pins not resolved)',
                                                   'reversed (lowest two pins not resolved)'), hyp)
    ck('odd / even bit phase', odd_on == ('r' if dco_ps > 3000 else 'f'), 'odd bit at the %s DCO edge' % ('rising' if odd_on == 'r' else 'falling'))
    lad = [min(runs[0][p]) for p in order if how[p] == 'ladder' and min(runs[0][p]) < 0.6]
    ck('toggle rate falls with bit weight (strong tone)', len(lad) >= 3 and all(lad[i] < lad[i + 1] for i in range(len(lad) - 1)),
       'rho of the odd bit, top pins: ' + ' '.join('%.4f' % v for v in lad))
    print('     rho (strong tone / no signal), D15_D14 first:')
    for p in order:
        print('       %-3s %-6s  %.4f %.4f   %.4f %.4f' % ((ball(p), how[p]) + runs[0][p] + runs[1][p]))
    if dly_run:
        d = {}
        for p in res['data']:
            R.gate_time()
            n_r, n_f = [x[2] for x in R.take('R', 2)]
            n = R.take('R')[0][2]
            d[p] = (n_r / (n / 4.0), n_f / (n / 4.0))
        o2, odd2, _ = A.order_pins([d, runs[1]])
        ck('delayed sampling phase (B_DLY): same pins, other edge', o2[:6] == want[:6] and odd2 != odd_on,
           'odd bit at the %s DCO edge' % ('rising' if odd2 == 'r' else 'falling'))
    S.check('%s no X / Z in run 2' % name, R.xflags == 0)
    print('\n'.join('     ' + ln for ln in A.describe(res, order, odd_on).split('\n')))


def unit():
    """the analysis helpers on synthetic data (no simulator)"""
    ch = lambda b: M.BY_BALL[b].idx  # noqa: E731
    d = [ch(b) for b in M.ADC_ORDER['design']][::-1]
    S.check('unit adc_hypothesis: design, reversed, unresolved pair, neither',
            A.adc_hypothesis(d) == 'design' and A.adc_hypothesis(d[::-1]) == 'reversed'
            and A.adc_hypothesis(d[:6] + [d[7], d[6]]) == 'design (lowest two pins not resolved)'
            and A.adc_hypothesis([d[1], d[0]] + d[2:]) == 'neither')
    cnt = [0] * 64
    q = A.dac_report(cnt, [0])
    cnt[ch('N15')] = 5000
    a = A.dac_report(cnt, [0])
    S.check('unit dac_report: quiet = undecided, an active DAC ball breaks the premise',
            q['premise'] and q['verdict'].startswith('undecided') and not a['premise'] and a['active'] == ['N15']
            and q['differ'] == {8: ('N15', 'R16'), 9: ('N16', 'P16'), 10: ('R16', 'N15'), 11: ('P16', 'N16')})
    lv = sum(1 << i for i, v in M.EXPECT_LEVEL.items() if v == 'high')
    S.check('unit check_expected_levels: pass, and a DCCLK net reading high is reported',
            A.check_expected_levels([lv, lv]) == []
            and A.check_expected_levels([lv, lv | 1 << ch('B6')]) == [('DCCLK1_P', 'low', 'mixed')])
    S.check('unit map: 27 hidden balls, N1 = channel 60, 8 pulled-up + 6 plain stock outputs (AMS plain)',
            M.N_HIDDEN == 27 and ch('N1') == 60 and M.BY_BALL['N1'].bank == 2 and not M.BY_BALL['N1'].pull
            and sum(c.pull for c in M.CHANNELS) == 8 and sorted(c.port for c in M.CHANNELS if c.klass == 'outpd')
            == ['AMS', 'DCCLK1_N', 'DCCLK1_P', 'DCCLK2_N', 'DCCLK2_P', 'NASBS'] and (M.CH_MASK >> 60) & 1 == 1
            and not M.BY_PORT['AMS'].pull and M.EXPECT_LEVEL[M.BY_PORT['AMS'].idx] == 'low')
    S.check('unit severity: DCCLK / NASBS deviations abort, AMS and pulled-up nets are review items; VERSION revision 3',
            [M.level_severity(p) for p in ('DCCLK1_P', 'DCCLK1_N', 'DCCLK2_P', 'DCCLK2_N', 'NASBS')] == ['abort'] * 5
            and [M.level_severity(p) for p in ('AMS', 'MCLK', 'BCLK', 'DFR_RXIF', 'RBT_DI_DV')] == ['review'] * 5
            and A.split_level_deviations([('AMS', 'low', 'high'), ('DCCLK1_N', 'low', 'mixed'), ('MCLK', 'high', 'low')])
            == ([('DCCLK1_N', 'low', 'mixed')], [('AMS', 'low', 'high'), ('MCLK', 'high', 'low')])
            and M.VERSION == 0x4D320340)


def main():
    unit()
    cmd = build()
    scenario(cmd, 'A', seed=11, dco_ps=3300, clk_ps=2100)
    scenario(cmd, 'B', seed=23, dco_ps=2700, clk_ps=5000, dly_run=True)
    scenario(cmd, 'C', seed=5, dco_ps=3300, clk_ps=2100, with_clk=False, osc_dead=True)
    return S.summary()


if __name__ == '__main__':
    sys.exit(main())
