"""Scope and WFM chains (RTL vs bit-exact model, plus what Icom's DSP needs from them).

Scope: the DSP assumes fs = 3.072 MHz / D with D = trunc(1536 / span_kHz) (opcode 0x31) and
corrects the gain residual 6.02 dB x (round(10 log2 D) - 10 log2 D) (docs/research/
sharc_core.md 6.2, fpga_design_spec.md 4.2a). So a tone at offset f must land at f in a 2048-bin
FFT over 3.072 MHz / D, and the level must follow D^10 / 2^round(10 log2 D).
WFM: DFR_WFM L must carry the FM discriminator audio at 48 kS/s (+-75 kHz = +-0.5 FS [G]).
"""
import sys

import numpy as np

import simlib as S
from simlib import M

FS = M.FS
F0 = 7_074_000.0


def coef(name):
    v = np.array([int(l, 16) for l in open(S.os.path.join(S.RTL, name)) if l.strip()], dtype=np.int64)
    return np.where(v >= 1 << 17, v - (1 << 18), v)


def run_chain(kind, x, inc, d=1, tag=''):
    fin = S.work('chain_%s_in.txt' % tag)
    fout = S.work('chain_%s_out.txt' % tag)
    S.write_col(fin, x)
    cmd = S.build('tb_chain', 'tb_chain_%d' % kind, {'KIND': kind})
    S.run(cmd, {'in': fin, 'out': fout, 'inc': inc, 'd': d})
    return S.read_cols(fout)


def scope(d, f_req, nout, a=0.45):
    fs = M.sc_fs(d)
    nf = 1 << int(np.log2(nout - 14))
    f_tone = round(f_req / (fs / nf)) * fs / nf          # bin-centred
    n = (nout + 2) * d * M.SC['R']
    t = np.arange(n) / FS
    rng = np.random.default_rng(d)
    x = a * 32767 * np.cos(2 * np.pi * (F0 + f_tone) * t + 0.4) + rng.normal(0, 3.0, n)
    x = np.clip(np.round(x), -32768, 32767).astype(np.int64)
    inc = M.hz2inc(F0)
    mi, mq = M.scope_ddc(x, inc, d)
    r = run_chain(0, x, inc, d, 'sc%d' % d)
    k = min(len(r), len(mi))
    exact = k >= nout - 2 and np.array_equal(r[:k, 0], mi[:k]) and np.array_equal(r[:k, 1], mq[:k])
    S.check('scope D=%d bit-exact vs model (%d outputs)' % (d, k), exact)
    z = (r[:k, 0] + 1j * r[:k, 1]) / float(1 << 23)
    z = z[16:]
    f, db = S.spectrum_db(z[-nf:], fs)
    pk = f[np.argmax(db)]
    S.check('scope D=%d: tone at %+.0f Hz with fs = 3.072 MHz / D = %.1f Hz' % (d, f_tone, fs),
            abs(pk - f_tone) <= 1.5 * fs / nf, 'peak %+.1f Hz (%d-point FFT)' % (pk, nf))
    # level: 18-bit complex amplitude after the mixer x CIC5/21 gain x CIC10 gain with the shift
    a18 = a * 32767 * M.NCO_AMP / 2 ** 16
    g1 = M.SC['R'] ** 5 / 2 ** M.SC['G']
    sh = M.sc_shift(d)
    g2 = d ** 10 * 2 ** M.SC['PRE'] / 2 ** sh
    exp = 20 * np.log10(a18 * g1 * g2 / 2 ** 23)
    # the CIC droop at f_tone (both stages)
    def droop(fr, fin_, R, N):
        xx = np.pi * fr / fin_
        return 1.0 if xx == 0 else abs(np.sin(R * xx) / (R * np.sin(xx))) ** N
    exp += 20 * np.log10(droop(f_tone, FS, M.SC['R'], 5) * droop(f_tone, 3.072e6, d, M.SC['N2']))
    lv = db.max()
    resid = 6.0206 * (10 * np.log2(d) - sh)
    S.check('scope D=%d level' % d, abs(lv - exp) < 0.5,
            '%.2f dBFS (expect %.2f; residual %+.2f dB that the DSP removes)' % (lv, exp, resid))
    return r


def wfm(dev=75e3, fm=1000.0, nout=480, a=0.4, fc=0.0):
    nper = M.WF['R'] * M.WF['D'] * M.WA['D']           # 1344 ADC samples per 48 kHz output
    n = (nout + 40) * nper
    t = np.arange(n) / FS
    ph = 2 * np.pi * (F0 + fc) * t + dev / fm * np.sin(2 * np.pi * fm * t)
    rng = np.random.default_rng(7)
    x = np.clip(np.round(a * 32767 * np.cos(ph) + rng.normal(0, 3.0, n)), -32768, 32767).astype(np.int64)
    inc = M.hz2inc(F0)
    ma, ml, m8 = M.wfm_rx(x, inc, coef('coef_wf.hex'), coef('coef_wa.hex'))
    r = run_chain(1, x, inc, 1, 'wf')
    k = min(len(r), len(ma))
    exact = (k >= nout and np.array_equal(r[:k, 0], ma[:k]) and np.array_equal(r[:k, 1], ml[:k])
             and np.array_equal(r[:k, 2], m8[:k]))
    S.check('WFM discriminator + audio FIR bit-exact vs model (%d outputs)' % k, exact)
    au = r[k - 480:k, 0] / float(1 << 23)                # 10 ms = 10 periods of 1 kHz
    X = np.fft.rfft(au * np.hanning(len(au)))
    fr = np.fft.rfftfreq(len(au), 1 / 48e3)
    i1 = np.argmin(np.abs(fr - fm))
    pk = fr[np.argmax(np.abs(X[1:])) + 1]
    amp = np.sqrt(2) * np.std(au)
    S.check('WFM audio %.0f Hz tone at 48 kS/s' % fm, abs(pk - fm) < 60, 'peak %.0f Hz' % pk)
    S.check('WFM audio level: %.0f kHz deviation = %.2f FS' % (dev / 1e3, 0.5 * dev / 75e3),
            abs(amp - 0.5 * dev / 75e3) < 0.02, 'amplitude %.4f FS' % amp)
    h2 = np.abs(X[np.argmin(np.abs(fr - 2 * fm))]) / np.abs(X[i1])
    h3 = np.abs(X[np.argmin(np.abs(fr - 3 * fm))]) / np.abs(X[i1])
    S.check('WFM audio distortion', max(h2, h3) < 0.01, 'H2 %.1f dB, H3 %.1f dB' % (
        20 * np.log10(h2 + 1e-12), 20 * np.log10(h3 + 1e-12)))
    S.check('WFM level byte for a strong carrier', 150 < r[k - 1, 2] < 255, 'level %d' % r[k - 1, 2])
    return r




def wfm_rds(nout=600, a=0.4):
    """20261218 (OWN19): the RDS baseband on DFR_RXIF in WFM. MPX = mono 1 kHz (30 kHz deviation) + pilot 19 kHz (7.5 kHz)
    + a subcarrier at 57 kHz + 1 kHz (3 kHz deviation, stands for the RDS signal): wfm_rx's rd outputs must equal the model
    bit for bit, the subcarrier must come out at +1 kHz (57 kHz at 0 Hz, + above), at 2^(11 - SH) x 0.5 x (3 / 75) x 0.5 FS (-28 dBFS),
    and the mono tone, the pilot and their images must be far below it."""
    nper = M.WF['R'] * M.WF['D'] * M.RD['D']
    n = (nout + 40) * nper
    t = np.arange(n) / FS
    # instantaneous frequency deviation f(t) -> phase 2 pi integral
    fdev = 30e3 * np.cos(2 * np.pi * 1e3 * t) + 7.5e3 * np.cos(2 * np.pi * 19e3 * t) + 3e3 * np.cos(2 * np.pi * 58e3 * t)
    ph = 2 * np.pi * F0 * t + 2 * np.pi * np.cumsum(fdev) / FS
    rng = np.random.default_rng(11)
    x = np.clip(np.round(a * 32767 * np.cos(ph) + rng.normal(0, 3.0, n)), -32768, 32767).astype(np.int64)
    inc = M.hz2inc(F0)
    mi, mq = M.wfm_rds(x, inc, coef('coef_wf.hex'), coef('coef_rd.hex'))
    r = run_chain(2, x, inc, 1, 'rd')
    k = min(len(r), len(mi))
    exact = k >= nout and np.array_equal(r[:k, 0], mi[:k]) and np.array_equal(r[:k, 1], mq[:k])
    S.check('RDS mixer + FIR bit-exact vs model (%d outputs)' % k, exact)
    z = (r[k - 480:k, 0] + 1j * r[k - 480:k, 1]) / float(1 << 23)
    f, db = S.spectrum_db(z, 48e3)
    pk = f[np.argmax(db)]
    want = 20 * np.log10(2.0 ** (11 - M.RD['SH']) * 0.5 * (3e3 / 75e3) * 0.5)   # 18-bit FS x 2^(17 - SH) / 2^6 in 24 bit
    S.check('RDS baseband: the 58 kHz subcarrier at +1 kHz', abs(pk - 1e3) <= 150, 'peak %+.0f Hz' % pk)
    S.check('RDS baseband level %.1f dBFS' % want, abs(db.max() - want) < 1.0, '%.2f dBFS' % db.max())
    other = S.max_excluding(f, db, [1e3])
    S.check('RDS baseband: mono, pilot and images >= 50 dB below', db.max() - other >= 50, '%.1f dB' % (db.max() - other))
    return r


def main():
    scope(30, 10_000.0, 260)                  # span 50 kHz: fs 102.4 kHz
    scope(1, 400_000.0, 2200)                 # span 1000 kHz: fs 3.072 MHz
    scope(307, -1_500.0, 72)                  # span 5 kHz: fs 10.006 kHz
    wfm()
    wfm_rds()
    # the discriminator's DC: a carrier 20 kHz above the tuning gives +20/75 x 0.5 FS
    r = wfm_dc(20e3)
    return r


def wfm_dc(fc):
    nper = M.WF['R'] * M.WF['D'] * M.WA['D']
    n = 200 * nper
    t = np.arange(n) / FS
    x = np.round(0.4 * 32767 * np.cos(2 * np.pi * (F0 + fc) * t)).astype(np.int64)
    r = run_chain(1, x, M.hz2inc(F0), 1, 'wfdc')
    dc = np.mean(r[-50:, 0]) / float(1 << 23)
    S.check('WFM discriminator: carrier +20 kHz -> DC %.4f FS' % (0.5 * fc / 75e3),
            abs(dc - 0.5 * fc / 75e3) < 0.002, 'DC %.4f FS' % dc)


if __name__ == '__main__':
    main()
    sys.exit(S.summary())
