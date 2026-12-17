"""DDC tests (RX / WFM; the scope chain is in test_chains.py): RTL vs bit-exact model, passband, stopband, alias and image
rejection measured on the RTL output.

The ADC stream is a real signal: a wanted tone at f0 + fw, an alias tone that folds onto
f0 + fa after decimation, a stopband tone, a low-level noise floor (dither) and random LSBs.
"""
import sys

import numpy as np

import simlib as S
from simlib import M

FS = M.FS
CFGS = {
    #       params           coef        out rate        wanted   alias tone (folds to fa)       stop tone
    'rx': (M.RX, 'coef_rx.hex', FS / 1344, 3000.0, 48000.0 + 9500.0, 30000.0, 400),
    'wf': (M.WF, 'coef_wf.hex', FS / 168, 30e3, 384e3 + 45e3, 290e3, 600),
}
F0 = 7_074_000.0


def stimulus(n, fw, fa, fst, seed=1):
    rng = np.random.default_rng(seed)
    t = np.arange(n) / FS
    a = 0.45 * 32767
    x = (a * np.cos(2 * np.pi * (F0 + fw) * t)
         + a * np.cos(2 * np.pi * (F0 + fa) * t + 0.3)
         + 0.05 * a * np.cos(2 * np.pi * (F0 + fst) * t + 1.1)
         + rng.normal(0, 3.0, n))
    return np.clip(np.round(x), -32768, 32767).astype(np.int64)


def coef(name):
    v = np.array([int(l, 16) for l in open(S.os.path.join(S.RTL, name)) if l.strip()], dtype=np.int64)
    return np.where(v >= 1 << 17, v - (1 << 18), v)


def one(key, sim='verilator'):
    p, cf, fso, fw, fa, fst, nout = CFGS[key]
    dec = p['R'] * p['D']
    n = nout * dec
    inc = M.hz2inc(F0)
    x = stimulus(n, fw, fa, fst)
    h = coef(cf)
    mi, mq = M.ddc(x, inc, p, h)
    fin = S.work('ddc_%s_in.txt' % key)
    fout = S.work('ddc_%s_out.txt' % key)
    S.write_col(fin, x)
    params = dict(R=p['R'], G=p['G'], NT=p['NT'], D=p['D'], SH=p['SH'], OW=p['OW'], COEF='"%s"' % cf)
    cmd = S.build('tb_ddc', 'tb_ddc_' + key, params, sim)
    S.run(cmd, {'in': fin, 'out': fout, 'inc': inc})
    r = S.read_cols(fout)
    k = min(len(r), len(mi))
    exact = k >= nout - 2 and np.array_equal(r[:k, 0], mi[:k]) and np.array_equal(r[:k, 1], mq[:k])
    S.check('%s DDC bit-exact vs model (%d outputs)' % (key, k), exact)
    z = (r[:k, 0] + 1j * r[:k, 1]) / float(1 << (p['OW'] - 1))
    z = z[nout // 8:]                       # settle
    f, db = S.spectrum_db(z, fso)
    lw = S.level_at(f, db, fw)
    la = S.level_at(f, db, fa - fso)        # where the alias tone would fold
    lim = S.level_at(f, db, -fw)            # image of the wanted tone
    fold_st = (fst + fso / 2) % fso - fso / 2
    lst = S.level_at(f, db, fold_st)
    spur = S.max_excluding(f, db, [fw, fa - fso, -fw, fold_st])
    # expected wanted level: amplitude 0.45 FS real -> 0.225 complex; CIC gain R^5/2^G
    g = 20 * np.log10(0.225 * p['R'] ** 5 / 2 ** p['G'])
    S.check('%s wanted tone at %+.0f Hz' % (key, fw), abs(lw - g) < 0.5, '%.2f dBFS (expect %.2f)' % (lw, g))
    S.check('%s alias rejection' % key, lw - la > 70, '%.1f dB' % (lw - la))
    S.check('%s image rejection' % key, lw - lim > 90, '%.1f dB' % (lw - lim))
    S.check('%s stopband tone (-26 dB in)' % key, lw - lst > 26 + 50, '%.1f dB below wanted' % (lw - lst))
    S.check('%s spurious-free (other bins)' % key, lw - spur > 80, '%.1f dB' % (lw - spur))


def model_response():
    """Passband flatness and stopband of each chain from the bit-exact model (long sweeps)."""
    for key in ('rx', 'wf'):
        p, cf, fso, fw, fa, fst, nout = CFGS[key]
        h = coef(cf)
        res = []
        fp = {'rx': 20e3, 'wf': 120e3}[key]
        for f in np.linspace(-fp, fp, 9):
            n = 96 * p['R'] * p['D']
            t = np.arange(n) / FS
            x = np.round(0.4 * 32767 * np.cos(2 * np.pi * (F0 + f) * t)).astype(np.int64)
            i, q = M.ddc(x, M.hz2inc(F0), p, h)
            z = (i + 1j * q)[48:] / float(1 << (p['OW'] - 1))
            res.append(20 * np.log10(np.sqrt(np.mean(np.abs(z) ** 2))))
        rip = max(res) - min(res)
        S.check('%s passband flatness +-%.0f kHz (model)' % (key, fp / 1e3), rip < 0.5, '%.3f dB' % rip)


if __name__ == '__main__':
    keys = sys.argv[1:] or ['rx', 'wf']
    for k in keys:
        one(k)
    model_response()
    sys.exit(S.summary())
