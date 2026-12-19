"""Wide IQ (OWN20W, docs/BANDWIDTH.md): the word AB mm gg oo turns the scope links into a continuous
IQ stream of 96 / 192 / 384 kS/s (2 / 4 / 8 samples per 48 kHz frame on DFR_SCIF and DFR_WFM); the word
AC 01 gg 00 makes DFX_TXIF carry 192 kS/s 8 + 8 bit samples for the up-converter.

  unit    wide_rx.v against the model, bit for bit: zero frames, marker frame, the samples of every frame,
          gain, the counter test pattern; tb_duc in wide mode against M.duc_wide
  top     tb_top: a comb of ADC tones through the whole receive design: level, flatness to the claimed edge,
          alias rejection; the receiver link and the WFM audio slot untouched in mode 1; back to the scope
          links after AB 00; the transmit path from DFX_TXIF words to the DAC spectrum
"""
import sys

import numpy as np

import simlib as S
from simlib import M

FS = M.FS
F0 = 7_074_000
S32 = lambda v: [int(x) - (1 << 32) if int(x) >= 1 << 31 else int(x) for x in v]      # words as signed decimals (the benches read %d)
HEX6 = lambda path, skip=0: np.array([[int(v, 16) for v in l.split()] for l in open(path) if l.strip()][skip:], dtype=np.int64)


def coef(name):
    v = np.array([int(l, 16) for l in open(S.os.path.join(S.RTL, name)) if l.strip()], dtype=np.int64)
    return np.where(v >= 1 << 17, v - (1 << 18), v)


def split(frames, mode):
    """frames of (AL, AR, BL, BR) -> (index of the marker frame or None, data frames after it)"""
    lines = M.WB_MODES[mode]['lines']
    ma, mb = M.wide_mark(mode, 0), M.wide_mark(mode, 1)
    for k, f in enumerate(frames):
        if (int(f[0]), int(f[1])) == ma and (lines == 1 or (int(f[2]), int(f[3])) == mb):
            return k, frames[k + 1:]
    return None, []


# ---------------------------------------------------------------------------------- unit: wide_rx
def unit_rx(sim):
    h = coef('coef_wb.hex')
    cmd = S.build('tb_wide', 'tb_wide', {}, sim)
    rng = np.random.default_rng(5)
    for mode, gain, pat in ((1, 0, 0), (2, 2, 0), (3, 4, 0), (3, 9, 0), (2, 0, 1), (3, 0, 1)):
        c = M.WB_MODES[mode]
        nfr = M.WB['PRE'] + 60
        ns = nfr * c['n'] * 2 + 8
        t = np.arange(ns)
        a = 0.2 * (1 << 22)
        si = np.round(a * np.cos(2 * np.pi * 0.11 * t) + rng.normal(0, a / 3, ns)).astype(np.int64)
        sq = np.round(a * np.sin(2 * np.pi * 0.11 * t) + rng.normal(0, a / 3, ns)).astype(np.int64)
        si = np.clip(si, -M.SC_CLAMP, M.SC_CLAMP); sq = np.clip(sq, -M.SC_CLAMP, M.SC_CLAMP)
        fin, fout = S.work('wideu_in.txt'), S.work('wideu_out.txt')
        S.write_col(fin, si, sq)
        S.run(cmd, {'in': fin, 'out': fout, 'per': 21 * c['d'], 'nfr': nfr, 'mode': mode, 'gain': gain, 'pat': pat})
        lines = [l.split() for l in open(fout) if l.strip()]
        slips = int(lines[-1][1])
        fr = np.array([[int(v, 16) for v in l] for l in lines[:-1]], dtype=np.int64)
        tag = 'wide_rx mode %d gain %d%s' % (mode, gain, ' pattern' if pat else '')
        k, data = split(fr, mode)
        if k is None:
            S.check('%s: marker frame' % tag, False, 'not found in %d frames' % len(fr))
            continue
        zero = fr[k - M.WB['PRE']:k, :2 * c['lines']]
        S.check('%s: %d zero frames, then the marker' % (tag, M.WB['PRE']), k >= M.WB['PRE'] and not zero.any() and len(zero) == M.WB['PRE'],
                'marker at frame %d' % k)
        gi, gq = M.wide_unpack(data, mode)
        if pat:
            m = (1 << c['bits']) - 1
            n = np.arange(len(gi))
            ok = np.array_equal(gi & m, n & m) and np.array_equal(gq & m, ~n & m)
            S.check('%s: I = n, Q = ~n from the first sample after the marker' % tag, ok and len(gi) >= 50 * c['n'], '%d samples' % len(gi))
        else:
            mi, mq = M.wide_fir(si, sq, h, gain, c['bits'])
            best = None
            for off in range(0, (M.WB['PRE'] + 8) * c['n']):
                if np.array_equal(mi[off:off + len(gi)], gi) and np.array_equal(mq[off:off + len(gq)], gq):
                    best = off
                    break
            S.check('%s: bit-exact vs the model' % tag, best is not None and len(gi) >= 50 * c['n'],
                    'model offset %s, %d samples, peak %d' % (best, len(gi), np.abs(gi).max() if len(gi) else 0))
        S.check('%s: every frame carried exactly %d samples' % (tag, c['n']), slips == 0, 'slips %d' % slips)


# ---------------------------------------------------------------------------------- unit: wide DUC
def unit_tx(sim):
    h = coef('coef_wt.hex')
    BIN = FS / float(1 << 17)                    # the FFT below: carrier and tones on bin centres
    FTX = round(7_074_000 / BIN) * BIN
    nfr = 160
    ns = nfr * 4
    n = np.arange(ns)
    tones = [round(ft / BIN) * BIN for ft in (-80e3, -47e3, -11e3, 23e3, 61e3, 84e3)]
    rng = np.random.default_rng(11)
    z = sum(np.exp(1j * (2 * np.pi * f * n / 192e3 + rng.uniform(0, 2 * np.pi))) for f in tones)
    z = z / np.abs(z).max() * 120
    i8 = np.round(z.real).astype(np.int64); q8 = np.round(z.imag).astype(np.int64)
    words = M.wide_tx_words(i8, q8)
    fin, fout = S.work('widet_in.txt'), S.work('widet_out.txt')
    S.write_col(fin, S32(w[0] for w in words), S32(w[1] for w in words))
    inc = M.hz2inc(FTX)
    gain = 24                                    # 120 x 24 x 8 = 0.18 of the 18-bit range: the 12-bit DAC (DAC_SH 21: x4) does not clip
    cmd = S.build('tb_duc', 'tb_duc', {}, sim)
    ncyc = nfr * 1344
    S.run(cmd, {'in': fin, 'out': fout, 'inc': inc, 'ncyc': ncyc, 'wide': 1, 'wgain': gain})
    dac = S.read_cols(fout)[:, 0]
    I = M.cic_int(M.fir_int(M.sat((i8 * gain) << M.WT['IN_SH'], M.DW), h, M.WT['L'], M.WT['FIR_SH'], M.DW), M.WT['R'], M.TX['CIC_W'], M.WT['CIC_SH'])
    Q = M.cic_int(M.fir_int(M.sat((q8 * gain) << M.WT['IN_SH'], M.DW), h, M.WT['L'], M.WT['FIR_SH'], M.DW), M.WT['R'], M.TX['CIC_W'], M.WT['CIC_SH'])
    t = np.arange(len(dac))
    c, s = M.nco_from_phase((t - 7) * inc)
    best = None
    for lag in range(0, 4000):
        idx = t - 3 - lag
        ok = (idx >= 0) & (idx < len(I))
        Iv = np.where(ok, I[np.clip(idx, 0, len(I) - 1)], 0)
        Qv = np.where(ok, Q[np.clip(idx, 0, len(Q) - 1)], 0)
        md = M.sat(M.rnd(Iv * c - Qv * s, M.TX['DAC_SH']), M.TX['DAC_W'])
        win = slice(30000, 90000)
        if np.array_equal(md[win], dac[win]):
            best = (lag, md)
            break
    if best is None:
        S.check('wide DUC bit-exact vs the model', False, 'no latency matches')
    else:
        lag, md = best
        S.check('wide DUC bit-exact vs the model', np.array_equal(md[lag + 3:], dac[lag + 3:]), 'latency %d clk, %d DAC words' % (lag + 3, len(dac) - lag - 3))
    x = dac[60000:60000 + (1 << 17)].astype(float) / 2048.0
    f, db = S.spectrum_db(x, FS)
    lv = np.array([S.level_at(f, db, FTX + ft, bins=2) for ft in tones])
    S.check('wide DUC: 6 tones -80 .. +84 kHz flat', lv.max() - lv.min() < 0.5, 'levels %s dBFS, spread %.2f dB' % (np.round(lv, 2), lv.max() - lv.min()))
    excl = [FTX + ft for ft in tones]
    band = (f > FTX - 2e6) & (f < FTX + 2e6)
    m = band.copy()
    for fx in excl:
        m &= np.abs(f - fx) > 3e3
    S.check('wide DUC: spurious within +-2 MHz (the 8-bit input samples set the floor)', lv.min() - db[m].max() > 45,
            '%.1f dBc at %+.1f kHz' % (lv.min() - db[m].max(), (f[m][np.argmax(db[m])] - FTX) / 1e3))
    img = max(S.level_at(f, db, FTX + 192e3 * k + ft, bins=2) for k in (-3, -2, -1, 1, 2, 3) for ft in tones)
    S.check('wide DUC: images of the 192 kS/s input', lv.min() - img > 55, '%.1f dB' % (lv.min() - img))
    # the 48 kS/s path of the same build is unchanged: test_duc.py (bit-exact) runs in run_all.sh


# ---------------------------------------------------------------------------------- top level
def adc_comb(tones, amp, n, seed=3):
    t = np.arange(n) / FS
    rng = np.random.default_rng(seed)
    x = rng.normal(0, 1.5, n)
    for ft in tones:
        x += amp * np.cos(2 * np.pi * (F0 + ft) * t + rng.uniform(0, 2 * np.pi))
    return np.clip(np.round(x), -32768, 32767).astype(np.int64)


def top_run(cmd, x, words, ncyc, tag, txwords=None, txat=None):
    fadc = S.work('widetop_adc_%s.txt' % tag)
    S.write_col(fadc, x)
    fti = S.work('widetop_txin_%s.txt' % tag)
    if txwords is None:
        k = np.arange(16)
        S.write_col(fti, 0 * k, 0 * k)
    else:
        S.write_col(fti, S32(w[0] for w in txwords), S32(w[1] for w in txwords))
    outs = {q: S.work('widetop_%s_%s.txt' % (q, tag)) for q in ('frames', 'dac', 'boot', 'txdec', 'sharc')}
    args = {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'], 'bootout': outs['boot'],
            'txdec': outs['txdec'], 'sharc': outs['sharc'], 'fp': '%08x' % F0, 'off': '12000000', 'w30': '30000002', 'w31': '31000001',
            'ncyc': ncyc, 'txat': ncyc - 1000 if txat is None else txat, 'adcfmt': 1}
    args.update(words)
    if txwords is not None:
        args['txraw'] = 1
    S.run(cmd, args)
    return HEX6(outs['frames'], 2), outs


def top(sim):
    cmd = S.build('tb_top', 'tb_top', {'SC_NBURST': 512, 'SC_PERIOD': 400}, sim)
    amp = 0.03 * 32768
    scale = (M.NCO_AMP / 32768.0) / 2 * 21 ** 5 / 2.0 ** 22           # ADC amplitude -> complex 18-bit amplitude after the scope DDC
    base = None
    for mode, gain, nfft in ((3, 2, 8192), (2, 1, 4096), (1, 0, 2048)):
        c = M.WB_MODES[mode]
        fs, edge = c['fs'], 170e3 * c['fs'] / 384e3
        bw = fs / nfft
        rel = (-0.97, -0.71, -0.36, -0.05, 0.13, 0.52, 0.88, 1.0)                        # of the claimed edge
        tones = [round(r * edge / bw) * bw for r in rel]
        alias_in = round(1.30 * edge / bw) * bw                                           # beyond fs / 2: folds to alias_in - fs
        nfr = M.WB['PRE'] + 40 + nfft // c['n'] + 8
        ncyc = nfr * 1344 + 80000
        x = adc_comb(tones + [alias_in], amp, ncyc + 4000)
        fr, _ = top_run(cmd, x, {'w2': '%08x' % (0xAB000000 | mode << 16 | gain << 8)}, ncyc, 'm%d' % mode)
        # the frame words of this run: copied to emu/fw/fixtures/ they are what emu/fw/test_fw_iqw.py replays through the firmware
        open(S.work('wide_m%d.bin' % mode), 'wb').write(np.asarray(fr[:, 2:6], dtype='<u4').tobytes())
        k, data = split(fr[:, 2:6], mode)
        tag = 'top mode %d (%d kS/s, %d bit)' % (mode, fs // 1000, c['bits'])
        if k is None or len(data) * c['n'] < nfft + 40 * c['n']:
            S.check('%s: marker and %d samples' % (tag, nfft), False, 'marker %s, %d data frames' % (k, len(data)))
            continue
        gi, gq = M.wide_unpack(data, mode)
        z = (gi + 1j * gq)[40 * c['n']:40 * c['n'] + nfft] / float(1 << (c['bits'] - 1))
        f, db = S.spectrum_db(z, fs)
        lv = np.array([S.level_at(f, db, ft, bins=1) for ft in tones])
        exp = 20 * np.log10(amp * scale * 2.0 ** gain / 4 / 32768.0)                       # 16-bit sample = x18 * 2^g / 4 (8 bit: / 1024 of 128)
        S.check('%s: tone level' % tag, abs(lv[3] - exp) < 0.3, '%.2f dBFS at %+.1f kHz (expect %.2f)' % (lv[3], tones[3] / 1e3, exp))
        S.check('%s: flat to +-%.1f kHz' % (tag, edge / 1e3), lv.max() - lv.min() < 0.5,
                'spread %.2f dB over %s kHz' % (lv.max() - lv.min(), [round(t / 1e3, 1) for t in tones]))
        al = S.level_at(f, db, alias_in - fs, bins=1)
        floor = np.median(db)
        S.check('%s: alias of a tone at %+.1f kHz' % (tag, alias_in / 1e3), lv.min() - al > (60 if c['bits'] == 16 else 45),
                '%.1f dB down at %+.1f kHz (median floor %.1f dB below the tones)' % (lv.min() - al, (alias_in - fs) / 1e3, lv.min() - floor))
        m = np.ones(len(f), bool)
        for ft in tones + [alias_in - fs]:
            m &= np.abs(f - ft) > 3 * bw
        S.check('%s: nothing else above the floor' % tag, lv.min() - db[m].max() > (60 if c['bits'] == 16 else 40), '%.1f dBc' % (lv.min() - db[m].max()))
        if mode == 1:
            base = fr
            S.check('%s: DFR_WFM R carries the scope filler' % tag, np.all(fr[200:, 5] == 0x80000000), '')
    # mode 1 leaves the receiver link and the WFM audio slot alone: the same run without the word
    if base is not None:
        c = M.WB_MODES[1]
        nfr = len(base) + 2
        ncyc = (M.WB['PRE'] + 40 + 2048 // c['n'] + 8) * 1344 + 80000
        tones = [round(r * 42.5e3 / (96e3 / 2048)) * (96e3 / 2048) for r in (-0.97, -0.71, -0.36, -0.05, 0.13, 0.52, 0.88, 1.0)]
        x = adc_comb(tones + [round(1.30 * 42.5e3 / (96e3 / 2048)) * (96e3 / 2048)], amp, ncyc + 4000)
        fr0, _ = top_run(cmd, x, {'w2': 'ab000000'}, ncyc, 'm0')          # (a word of the same length: the same ADC start time)
        n = min(len(fr0), len(base))
        S.check('top mode 1: DFR_RXIF and DFR_WFM L identical to a run with AB 00 (wide off)', n > 500 and np.array_equal(fr0[:n, [0, 1, 4]], base[:n, [0, 1, 4]]), '%d frames' % n)
        S.check('top with AB 00: the scope links carry filler (hidden scope)', np.all(fr0[200:, 2] == 0x80000080) and np.all(fr0[200:, 5] == 0x80000000), '')
        # AB 00 in the middle of a wide run: back to the scope links
        fr1, _ = top_run(cmd, x, {'w2': 'ab030200', 'w3': 'ab000000', 'w3at': 400000}, ncyc, 'moff')
        S.check('top: AB 00 returns DFR_SCIF / DFR_WFM to the scope link', np.all(fr1[-100:, 2] == 0x80000080) and np.all(fr1[-100:, 5] == 0x80000000),
                'last SCIF L %08x' % fr1[-1, 2])
        # the test pattern through the real serialisers
        fr2, _ = top_run(cmd, x[:400000], {'w2': 'ab030001'}, 330000, 'mpat')
        k, data = split(fr2[:, 2:6], 3)
        gi, gq = M.wide_unpack(data, 3) if k is not None else (np.zeros(0, np.int64), np.zeros(0, np.int64))
        n = np.arange(len(gi))
        S.check('top mode 3 pattern: 8 consecutive counts per frame on the two lines', len(gi) > 800 and np.array_equal(gi & 255, n & 255) and np.array_equal(gq & 255, ~n & 255),
                '%d samples' % len(gi))
    # transmit: AC 01 gg 00, DFX_TXIF words -> DAC
    nfr = 150
    n = np.arange(nfr * 4)
    ft = 60e3
    i8 = np.round(100 * np.cos(2 * np.pi * ft * n / 192e3)).astype(np.int64)
    q8 = np.round(100 * np.sin(2 * np.pi * ft * n / 192e3)).astype(np.int64)
    ncyc = nfr * 1344
    _, outs = top_run(cmd, np.zeros(ncyc + 4000, np.int64), {'w2': 'ac01203c'}, ncyc, 'tx', txwords=M.wide_tx_words(i8, q8), txat=2000)
    dac = np.array([int(l) for l in open(outs['dac']) if l.strip()], dtype=np.int64)
    dac = dac - 2048                                                    # offset binary -> signed
    if len(dac) < 60000 + (1 << 16):
        S.check('top wide TX: DAC stream', False, '%d words' % len(dac))
    else:
        xx = dac[60000:60000 + (1 << 16)].astype(float) / 2048.0
        f, db = S.spectrum_db(xx, FS)
        lc = S.level_at(f, db, F0 + ft, bins=2)
        exp = 20 * np.log10(100 * 32 * 8 * 84 ** 4 / 2.0 ** 26 * M.NCO_AMP / 2.0 ** M.TX['DAC_SH'] / 2048.0) - 6.02   # gain 0x20
        S.check('top wide TX: +60 kHz tone at the DAC', abs(lc - exp) < 0.5, '%.2f dBFS at f0 + 60 kHz (expect %.2f)' % (lc, exp))
        lo = S.level_at(f, db, F0 - ft, bins=2)
        S.check('top wide TX: opposite side (-60 kHz)', lc - lo > 50, '%.1f dB' % (lc - lo))


def main(sim='verilator'):
    which = sys.argv[1:] or ['unit', 'tx', 'top']
    if 'unit' in which:
        unit_rx(sim)
    if 'tx' in which:
        unit_tx(sim)
    if 'top' in which:
        top(sim)
    return S.summary()


if __name__ == '__main__':
    sys.exit(main())
