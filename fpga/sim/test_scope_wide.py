"""Wide scope (OWN15, docs/WIDE_SCOPE.md): our IF-DSP's word 6C rr ss aa with span codes 4..8 drives the
FPGA scope path; D = 1 gives 3.072 MS/s (span 1000 kHz), span code 8 the wide mode 6.4512 MS/s (span
2000 kHz). A tone 301 kHz above the scope centre must show at +301 kHz in a burst at the right rate;
ICOM's 0x31 D = 0 selects the same wide mode. Narrow span codes 0..3 / rate 0 hide the path."""
import re
import sys

import numpy as np

import simlib as S
from simlib import M

FS = M.FS
F0 = 7_074_000
NBURST, PERIOD = 512, 400
OFF = -300_000                       # 0x12: scope centre = FP - 300 kHz -> tone (F0 + 1 kHz) at +301 kHz


def s24(v):
    v = int(v) & 0xFFFFFF
    return v - (1 << 24) if v & 0x800000 else v


def burst(frames):
    pairs = []
    for w in frames:
        p0, p1 = M.sc_unpack(int(w[2]), int(w[3]), int(w[5]))
        pairs += [p0, p1]
    pairs = np.array(pairs, dtype=np.int64)
    trig = (pairs[:, 0] == M.SC_TRIG) & (pairs[:, 1] == M.SC_TRIG)
    fill = (pairs[:, 0] == M.SC_FILL) & (pairs[:, 1] == M.SC_FILL)
    ti = np.where(trig)[0]
    if len(ti) < 2:
        return None, int(np.sum(~(trig | fill)))
    b = pairs[ti[-1] - NBURST:ti[-1]]
    return (np.array([s24(v) for v in b[:, 1]]) + 1j * np.array([s24(v) for v in b[:, 0]])) / float(1 << 23), None


def main(sim='verilator'):
    n = 1_450_000 + 2000
    t = np.arange(n) / FS
    rng = np.random.default_rng(9)
    x = np.clip(np.round(0.25 * 32767 * np.cos(2 * np.pi * (F0 + 1000) * t) + rng.normal(0, 2, n)), -32768, 32767).astype(np.int64)
    fadc = S.work('wide_adc.txt')
    S.write_col(fadc, x)
    k = np.arange(4000)
    fti = S.work('wide_txin.txt')
    S.write_col(fti, 0 * k, 0 * k)
    outs = {q: S.work('wide_%s.txt' % q) for q in ('frames', 'dac', 'boot', 'txdec')}
    cmd = S.build('tb_top', 'tb_top', {'SC_NBURST': NBURST, 'SC_PERIOD': PERIOD}, sim)
    for name, w, fs in (('6C span code 7 (1000 kHz, D = 1)', 0x6C030700, 3.072e6),
                        ('6C span code 8 (2000 kHz, wide)', 0x6C030800, 6.4512e6),
                        ('0x31 D = 0 (wide, ICOM word)', 0x31000000, 6.4512e6),
                        ('6C span code 6 (500 kHz, D = 3)', 0x6C030600, 1.024e6)):
        S.run(cmd, {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'],
                    'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0',
                    'off': '%08x' % (0x12000000 | (OFF & 0xFFFFFF)), 'w30': '30000000', 'w31': '%08x' % w,
                    'ncyc': 1_450_000, 'txat': 1_449_000})
        fr = np.array([[int(v, 16) for v in l.split()] for l in open(outs['frames']) if l.strip()][2:], dtype=np.int64)
        z, nd = burst(fr)
        if z is None:
            S.check('%s: burst with trigger' % name, False, '%s data pairs, no 2 triggers' % nd)
            continue
        f, db = S.spectrum_db(z, fs)
        pk = f[np.argmax(db)]
        S.check('%s: tone at +301 kHz at fs %.4f MS/s' % (name, fs / 1e6), abs(pk - 301e3) <= 1.5 * fs / NBURST,
                'peak %+.1f kHz, %.1f dBFS, bin %.2f kHz' % (pk / 1e3, db.max(), fs / NBURST / 1e3))
        S.check('%s: image (-301 kHz) rejection' % name, db.max() - S.level_at(f, db, -301e3, bins=2) > 60,
                '%.1f dB' % (db.max() - S.level_at(f, db, -301e3, bins=2)))
    # hidden: rate 0, and a narrow span code
    for name, w in (('6C rate 0', 0x6C000800), ('6C narrow span code 2', 0x6C030200)):
        S.run(cmd, {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'],
                    'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0',
                    'off': '%08x' % (0x12000000 | (OFF & 0xFFFFFF)), 'w30': '30000000', 'w31': '%08x' % w,
                    'ncyc': 300_000, 'txat': 299_000})
        fr = np.array([[int(v, 16) for v in l.split()] for l in open(outs['frames']) if l.strip()][200:], dtype=np.int64)
        z, nd = burst(fr)
        S.check('%s: scope path hidden (filler only)' % name, z is None and nd == 0, 'data pairs %s' % nd)
    return S.summary()


if __name__ == '__main__':
    sys.exit(main(*sys.argv[1:]))
