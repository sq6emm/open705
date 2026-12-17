"""DUC test: 48 kS/s complex tone -> DAC stream. Bit-exact against the model (latency found by
search), then spectral purity of the RTL DAC output: carrier level, opposite sideband, FIR
images at +-48 kHz multiples, CIC images at +-384 kHz, SFDR."""
import sys

import numpy as np

import simlib as S
from simlib import M

FS = M.FS
FTX = 7_074_000
FT = 5000.0                       # baseband tone


def coef():
    v = np.array([int(l, 16) for l in open(S.os.path.join(S.RTL, 'coef_tx.hex')) if l.strip()], dtype=np.int64)
    return np.where(v >= 1 << 17, v - (1 << 18), v)


def main(sim='verilator'):
    nin = 120
    ncyc = nin * 1344
    n = np.arange(nin)
    a = 0.125 * (1 << 23)            # |z| = 0.125 of the link (IN_SH 6: 0.125 of 18 bits)
    i24 = np.round(a * np.cos(2 * np.pi * FT * n / 48e3)).astype(np.int64)
    q24 = np.round(a * np.sin(2 * np.pi * FT * n / 48e3)).astype(np.int64)
    fin, fout = S.work('duc_in.txt'), S.work('duc_out.txt')
    S.write_col(fin, i24, q24)
    inc = M.hz2inc(FTX)
    cmd = S.build('tb_duc', 'tb_duc', {}, sim)
    S.run(cmd, {'in': fin, 'out': fout, 'inc': inc, 'ncyc': ncyc})
    dac = S.read_cols(fout)[:, 0]

    # model up to the mixer
    h = coef()
    i = M.fir_int(M.sat(i24 >> M.TX['IN_SH'], M.DW), h, M.TX['L'], M.TX['FIR_SH'], M.DW)
    q = M.fir_int(M.sat(q24 >> M.TX['IN_SH'], M.DW), h, M.TX['L'], M.TX['FIR_SH'], M.DW)
    I = M.cic_int(i, M.TX['R'], M.TX['CIC_W'], M.TX['CIC_SH'])
    Q = M.cic_int(q, M.TX['R'], M.TX['CIC_W'], M.TX['CIC_SH'])
    t = np.arange(len(dac))
    c, s = M.nco_from_phase((t - 7) * inc)
    best = None
    for lag in range(0, 4000):
        idx = t - 3 - lag
        ok = (idx >= 0) & (idx < len(I))
        Iv = np.where(ok, I[np.clip(idx, 0, len(I) - 1)], 0)
        Qv = np.where(ok, Q[np.clip(idx, 0, len(Q) - 1)], 0)
        md = M.sat(M.rnd(Iv * c - Qv * s, M.TX['DAC_SH']), M.TX['DAC_W'])
        win = slice(20000, 60000)
        if np.array_equal(md[win], dac[win]):
            best = (lag, md)
            break
    if best is None:
        S.check('DUC bit-exact vs model', False, 'no latency matches')
    else:
        lag, md = best
        valid = slice(lag + 3, len(dac))
        S.check('DUC bit-exact vs model', np.array_equal(md[valid], dac[valid]),
                'latency %d clk, %d DAC words' % (lag + 3, len(dac) - lag - 3))

    x = dac[40000:40000 + (1 << 17)].astype(float) / 2048.0
    f, db = S.spectrum_db(x, FS)
    fc = FTX + FT
    lc = S.level_at(f, db, fc, bins=1)
    # real tone of amplitude A shows at A/2 in a two-sided spectrum; A = 0.125 x 2^(23-IN_SH) / 2^17 x 168^4/2^30
    exp = 20 * np.log10(0.125 * 2 ** (23 - M.TX['IN_SH']) / 2 ** 17 * 168 ** 4 / 2 ** 30 * 2 ** (23 - M.TX['DAC_SH']))   # DAC_SH 21: +12.04 dB
    S.check('DUC carrier at f_TX + 5 kHz', abs(lc + 6.02 - exp) < 0.3, '%.2f dBFS (expect %.2f)' % (lc + 6.02, exp))
    lo = S.level_at(f, db, FTX - FT, bins=1)
    S.check('DUC opposite sideband (image) rejection', lc - lo > 80, '%.1f dB' % (lc - lo))
    fir_img = max(S.level_at(f, db, fc + k * 48e3) for k in (-2, -1, 1, 2))
    S.check('DUC FIR images (+-48/96 kHz)', lc - fir_img > 75, '%.1f dB' % (lc - fir_img))
    cic_img = max(S.level_at(f, db, fc + k * 384e3) for k in (-2, -1, 1, 2))
    S.check('DUC CIC images (+-384/768 kHz)', lc - cic_img > 75, '%.1f dB' % (lc - cic_img))
    band = (f > 0) & (np.abs(f - FTX) < 2e6)
    m = band & (np.abs(f - fc) > 2e3)
    sfdr = lc - db[m].max()
    S.check('DUC SFDR within +-2 MHz of the carrier', sfdr > 65, '%.1f dBc' % sfdr)
    m2 = (f > 0) & (np.abs(f - fc) > 2e3) & (np.abs(f + fc - FS) > 2e3)
    S.check('DUC SFDR 0..fs/2', lc - db[m2].max() > 65, '%.1f dBc' % (lc - db[m2].max()))


if __name__ == '__main__':
    main()
    sys.exit(S.summary())
