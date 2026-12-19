"""20261218 (OWN19): the RDS baseband on DFR_RXIF, through the whole core (tb_top).

With the demodulator word 22 0F 0F 13 (WFM) the receiver IQ on DFR_RXIF is replaced by wfm_rx's RDS baseband (57 kHz at 0 Hz,
48 kS/s, L = Q, R = I as the receiver IQ); the status nibble cycle on L bits 7..0 stays (the WFM S-meter); DFR_WFM L keeps
the WFM audio. Without the word (any other mode) DFR_RXIF is the receiver IQ as before (test_top.py).
Input: an FM carrier at the tuning with MPX = mono 1 kHz (30 kHz deviation) + a subcarrier at 58 kHz (3 kHz deviation, stands
for the RDS signal at 57 kHz + 1 kHz)."""
import sys

import numpy as np

import simlib as S
from simlib import M
from test_top import s24

FS = M.FS
F0 = 7_074_000
NCYC = 420_000
TXAT = 400_000


def run(w22):
    n = NCYC + 2000
    t = np.arange(n) / FS
    fdev = 30e3 * np.cos(2 * np.pi * 1e3 * t) + 3e3 * np.cos(2 * np.pi * 58e3 * t)
    ph = 2 * np.pi * F0 * t + 2 * np.pi * np.cumsum(fdev) / FS
    rng = np.random.default_rng(3)
    x = np.clip(np.round(0.4 * 32767 * np.cos(ph) + rng.normal(0, 2, n)), -32768, 32767).astype(np.int64)
    tag = 'rds%s' % ('w' if w22 else 'n')
    fadc = S.work('%s_adc.txt' % tag)
    S.write_col(fadc, x)
    k = np.arange(4000)
    fti = S.work('%s_txin.txt' % tag)
    S.write_col(fti, 0 * k, 0 * k)
    outs = {q: S.work('%s_%s.txt' % (tag, q)) for q in ('frames', 'dac', 'boot', 'txdec')}
    cmd = S.build('tb_top', 'tb_top', {'SC_NBURST': 512, 'SC_PERIOD': 400})
    args = {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'], 'bootout': outs['boot'],
            'txdec': outs['txdec'], 'fp': '006bf0d0', 'ncyc': NCYC, 'txat': TXAT}
    if w22:
        args['w22'] = '%08x' % w22
    S.run(cmd, args)
    return np.array([[int(w, 16) for w in l.split()] for l in open(outs['frames']) if l.strip()][2:], dtype=np.int64)


def iq(fr, end):
    q = np.array([s24(v >> 8) for v in fr[:, 0]])
    i = np.array([s24(v >> 8) for v in fr[:, 1]])
    return (i[end - 192:end] + 1j * q[end - 192:end]) / float(1 << 23)


def main():
    fr = run(0x220F0F13)
    end = int(TXAT / M.FRAME) - 20
    f, db = S.spectrum_db(iq(fr, end), 48e3)
    pk = f[np.argmax(db)]
    want = 20 * np.log10(2.0 ** (11 - M.RD['SH']) * 0.5 * (3e3 / 75e3) * 0.5)
    S.check('WFM: DFR_RXIF = RDS baseband, the 58 kHz subcarrier at +1 kHz', abs(pk - 1e3) <= 300, 'peak %+.0f Hz' % pk)
    S.check('WFM: RDS baseband level %.1f dBFS' % want, abs(db.max() - want) < 1.5, '%.2f dBFS' % db.max())
    S.check('WFM: R slot bits 7..0 = 0', np.all((fr[:, 1] & 0xFF) == 0))
    st = fr[100:end, 0] & 0xFF
    S.check('WFM: L bits 7..0 still the status nibble cycle', np.sum(st == 0xF0) >= len(st) // 7 - 1 and
            set(int(v) >> 4 for v in st) <= {0, 1, 2, 3, 4, 5, 15}, '%d F0 bytes in %d frames' % (np.sum(st == 0xF0), len(st)))
    wa = np.array([s24(v >> 8) for v in fr[:, 4]]) / float(1 << 23)
    a = wa[end - 192:end]
    amp = np.sqrt(2) * np.std(a)
    S.check('WFM: DFR_WFM L still the audio (1 kHz at 30 kHz deviation = 0.2 FS)', abs(amp - 0.2) < 0.02, '%.3f FS' % amp)
    # without the WFM word: the receiver IQ (the FM signal inside the 20 kHz receiver filter, about -16 dBFS; not the -28 dBFS RDS baseband)
    fr = run(0)
    p = 10 * np.log10(np.mean(np.abs(iq(fr, end)) ** 2) + 1e-30)
    S.check('other modes: DFR_RXIF = the receiver IQ (the FM signal, not the RDS baseband)', p > -22, 'power %.1f dBFS' % p)


if __name__ == '__main__':
    main()
    sys.exit(S.summary())
