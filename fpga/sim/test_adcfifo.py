"""adc_capture FIFO: after a period with the DCO faster than clk_sys (FIFO seen full) the samples must keep
coming at the full rate (tb_adcfifo.sv). The first version stopped reading for good."""
import re
import sys

import simlib as S


def main(sim='verilator'):
    cmd = S.build('tb_adcfifo', 'tb_adcfifo', {}, sim)
    log = S.run(cmd, {'slip': 20000})
    m = re.search(r'adcfifo: samples before (\d+), in the last 10000 clk (\d+), re-syncs (\d+)', log)
    S.check('ADC FIFO keeps delivering after it was seen full', m is not None and int(m.group(2)) >= 9990,
            m.group(0) if m else 'missing')
    S.check('ADC FIFO re-centred (counted for the debug read-out)', m is not None and int(m.group(3)) >= 1,
            m.group(0) if m else 'missing')
    # output format (2026-12-08 radio run): detected from D15 / D14, A8 bits 5 / 6 override
    cmd = S.build('tb_adcfmt', 'tb_adcfmt', {}, sim)
    log = S.run(cmd, {})
    r = {m[0]: (int(m[1]), int(m[2]), int(m[3]), int(m[4])) for m in
         re.findall(r'adcfmt (\w+): min (-?\d+) max (-?\d+) fmt_ob (\d) cnt (\d+)', log)}
    for k, ob, name in (('tc', 0, 'two\'s complement (DSP running)'), ('ob', 1, 'offset binary (DSP in reset)'),
                        ('tc_again', 0, 'back to two\'s complement')):
        mn, mx, f, c = r.get(k, (0, 0, -1, 0))
        S.check('ADC format: %s -> +8..+191, detected %d' % (name, ob), 8 <= mn and mx <= 191 and f == ob,
                'min %d max %d fmt %d cnt %d' % (mn, mx, f, c))
    mn, mx, f, c = r.get('tc_forced_ob', (0, 0, -1, 0))
    S.check('ADC format: forced offset binary on two\'s complement = the 4a943104 reading',
            mn >= -32760 and mx <= -32577 and f == 1, 'min %d max %d' % (mn, mx))
    mn, mx, f, c = r.get('tc_forced_tc', (0, 0, -1, 0))
    S.check('ADC format: forced two\'s complement', 8 <= mn and mx <= 191 and f == 0, 'min %d max %d' % (mn, mx))
    pr = {(int(a), int(b)): (int(c), int(d)) for a, b, c, d in
          re.findall(r'adcpair late (\d) mode (\d): (\d+) of (\d+) steps right', log)}
    ok = lambda k: k in pr and pr[k][1] > 4000 and pr[k][0] >= pr[k][1] - 2
    bad = lambda k: k in pr and pr[k][0] < pr[k][1] // 2
    S.check('ADC pairing: odd half at the rising edge -> mode 0 right, modes 1 / 3 wrong',
            ok((0, 0)) and bad((0, 1)) and bad((0, 3)), str({k: v for k, v in pr.items() if k[0] == 0}))
    S.check('ADC pairing: mode 2 (even half one edge early) wrong here', bad((0, 2)), str(pr.get((0, 2))))
    S.check('ADC pairing: odd half at the falling edge -> mode 1 right, mode 0 wrong',
            ok((1, 1)) and bad((1, 0)), str({k: v for k, v in pr.items() if k[0] == 1}))
    return S.summary()


if __name__ == '__main__':
    sys.exit(main(*sys.argv[1:]))
