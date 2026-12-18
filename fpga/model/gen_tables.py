"""Generate the ROM images of the IC521 design (NCO quarter-wave table, FIR coefficients) and
report the filter responses (CIC + compensating FIR). Run from anywhere:

    python3 fpga/model/gen_tables.py [--check]

Writes fpga/rtl/{nco_lut,coef_rx,coef_wf,coef_wa,coef_tx}.hex (one 18-bit two's-complement word
per line) and sc_shift.hex (the scope CIC10 shift round(10 log2 D) for D = 0..511, 7 bits).
--check only verifies that the files and ic705_params.vh match the model.
"""
import os
import re
import sys

import numpy as np
from scipy import signal

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ic705model as m  # noqa: E402

RTL = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'rtl')


def cic_resp(f, fs_in, R):
    """|H| of an N=5, M=1 CIC at frequency f (Hz), input rate fs_in, normalised to DC."""
    x = np.pi * np.asarray(f, dtype=float) / fs_in
    with np.errstate(invalid='ignore', divide='ignore'):
        h = np.where(x == 0, 1.0, np.sin(R * x) / (R * np.sin(x)))
    return np.abs(h) ** m.CIC_N


def design(nt, fs, fpass, fstop, R_cic, fs_cic_in, wstop=40.0, nseg=12):
    """Least-squares FIR with inverse-CIC passband. Returns float taps (DC gain 1)."""
    bands, desired, weight = [], [], []
    edges = np.linspace(0, fpass, nseg + 1)
    for a, b in zip(edges[:-1], edges[1:]):
        bands += [a, b]
        desired += [1 / cic_resp(a, fs_cic_in, R_cic), 1 / cic_resp(b, fs_cic_in, R_cic)]
        weight.append(1.0)
    bands += [fstop, fs / 2]
    desired += [0, 0]
    weight.append(wstop)
    ntaps = nt if nt % 2 else nt - 1               # firls needs odd length; pad a zero tap
    h = signal.firls(ntaps, bands, desired, weight=weight, fs=fs)
    if ntaps != nt:
        h = np.concatenate((h, [0.0]))
    return h / np.sum(h)


def quant(h, total):
    q = np.round(h * total).astype(np.int64)
    assert np.all(np.abs(q) < (1 << 17)), 'coefficient overflow'
    return q


def report(name, hq, total, fs, fpass, fstop, R_cic, fs_cic_in, fs_out):
    w, H = signal.freqz(hq / total, worN=1 << 15, fs=fs)
    Ht = np.abs(H) * cic_resp(w, fs_cic_in, R_cic)
    pb = w <= fpass
    sb = w >= fstop
    rip = 20 * np.log10(Ht[pb].max() / Ht[pb].min())
    att = -20 * np.log10(Ht[sb].max() + 1e-30)
    print(f'{name}: {len(hq)} taps, out {fs_out/1e3:.1f} kS/s, passband 0..{fpass/1e3:.0f} kHz ripple '
          f'{rip:.3f} dB, stopband >= {fstop/1e3:.0f} kHz {att:.1f} dB (FIR x CIC at the FIR rate), '
          f'max |h| {np.abs(hq).max()}')
    return rip, att


def tables():
    out = {}
    out['nco_lut'] = m.nco_table()
    fs_rx = m.FS / m.RX['R']
    h = design(m.RX['NT'], fs_rx, 20e3, 28e3, m.RX['R'], m.FS, wstop=1000.0)
    out['coef_rx'] = quant(h, 1 << 17)
    fs_wf = m.FS / m.WF['R']
    h = design(m.WF['NT'], fs_wf, 120e3, 264e3, m.WF['R'], m.FS)
    out['coef_wf'] = quant(h, 1 << 17)
    fs_wa = fs_wf / m.WF['D']                      # WFM audio after the discriminator: no CIC
    h = design(m.WA['NT'], fs_wa, 15e3, 24e3, 1, fs_wa, wstop=1000.0)
    out['coef_wa'] = quant(h, 1 << 17)
    h = design(m.RD['NT'], fs_wa, 2.5e3, 8e3, 1, fs_wa, wstop=1000.0)      # 20261218: RDS baseband (OWN19)
    out['coef_rd'] = quant(h, 1 << 17)
    out['rds_lut'] = m.rds_lut()[0]
    fs_tx = 48e3 * m.TX['L']
    h = design(m.TX['NT'], fs_tx, 20e3, 28e3, m.TX['R'], m.FS, wstop=1000.0)
    out['coef_tx'] = quant(h, m.TX['L'] << m.TX['FIR_SH'])
    specs = [
        ('coef_rx', 1 << 17, fs_rx, 20e3, 28e3, m.RX['R'], m.FS, fs_rx / m.RX['D']),
        ('coef_wf', 1 << 17, fs_wf, 120e3, 264e3, m.WF['R'], m.FS, fs_wf / m.WF['D']),
        ('coef_wa', 1 << 17, fs_wa, 15e3, 24e3, 1, fs_wa, fs_wa / m.WA['D']),
        ('coef_rd', 1 << 17, fs_wa, 2.5e3, 8e3, 1, fs_wa, fs_wa / m.RD['D']),
        ('coef_tx', m.TX['L'] << m.TX['FIR_SH'], fs_tx, 20e3, 28e3, m.TX['R'], m.FS, fs_tx),
    ]
    return out, specs


def shift_table():
    return np.array([m.sc_shift(max(1, d)) for d in range(512)], dtype=np.int64)


def write_hex(path, v, bits=18):
    with open(path, 'w') as f:
        for x in v:
            f.write('%05x\n' % (int(x) & ((1 << bits) - 1)))


def read_hex(path, bits=18):
    v = np.array([int(l, 16) for l in open(path) if l.strip()], dtype=np.int64)
    return np.where(v >= 1 << (bits - 1), v - (1 << bits), v)


def check_params():
    """The RTL header must carry the same constants as the model."""
    vh = open(os.path.join(RTL, 'ic705_params.vh')).read()
    want = {
        'P_FRAME': m.FRAME, 'P_NCO_AMP': m.NCO_AMP, 'P_NCO_KPI': m.NCO_KPI, 'P_HZ2INC_K': m.HZ2INC_K,
        'P_RX_R': m.RX['R'], 'P_RX_G': m.RX['G'], 'P_RX_NT': m.RX['NT'], 'P_RX_D': m.RX['D'],
        'P_RX_SH': m.RX['SH'], 'P_RX_OW': m.RX['OW'],
        'P_SC_R': m.SC['R'], 'P_SC_G': m.SC['G'], 'P_SC2_N': m.SC['N2'], 'P_SC2_DMAX': m.SC['DMAX'],
        'P_SC2_W': m.SC['W2'], 'P_SC2_PRE': m.SC['PRE'], 'P_SC_OW': m.SC['OW'],
        'P_SC_NBURST': m.SC['NBURST'], 'P_SC_PERIOD': m.SC['PERIOD'],
        'P_WA_NT': m.WA['NT'], 'P_WA_D': m.WA['D'], 'P_WA_SH': m.WA['SH'], 'P_WA_OW': m.WA['OW'],
        'P_RD_NT': m.RD['NT'], 'P_RD_D': m.RD['D'], 'P_RD_SH': m.RD['SH'], 'P_RD_OW': m.RD['OW'], 'P_RD_STEP': m.RD['STEP'],
        'P_RD_MODE': m.RD['MODE'],
        'P_DISC_K': m.DISC_K, 'P_CORDIC_IT': m.CORDIC_IT, 'P_TX_IN_SH': m.TX['IN_SH'],
        'P_BCLK_DIV': m.BCLK_DIV, 'P_MCLK_MUL': m.MCLK_MUL, 'P_MCLK_DIV': m.MCLK_DIV,
        'P_WF_R': m.WF['R'], 'P_WF_G': m.WF['G'], 'P_WF_NT': m.WF['NT'], 'P_WF_D': m.WF['D'],
        'P_WF_SH': m.WF['SH'], 'P_WF_OW': m.WF['OW'],
        'P_TX_R': m.TX['R'], 'P_TX_NT': m.TX['NT'], 'P_TX_L': m.TX['L'], 'P_TX_FIR_SH': m.TX['FIR_SH'],
        'P_TX_CIC_W': m.TX['CIC_W'], 'P_TX_CIC_SH': m.TX['CIC_SH'], 'P_DAC_W': m.TX['DAC_W'],
        'P_DAC_SH': m.TX['DAC_SH'], 'P_MIX_SH': m.MIX_SH,
    }
    bad = 0
    for k, v in want.items():
        mm = re.search(r'`define\s+%s\s+(\S+)' % k, vh)
        got = None
        if mm:
            t = mm.group(1).replace('_', '')
            got = int(t.split("'d")[-1]) if "'d" in t else int(t, 0)
        if got != v:
            print(f'PARAM MISMATCH {k}: header {got} model {v}')
            bad += 1
    return bad


def main():
    out, specs = tables()
    if '--check' in sys.argv:
        bad = check_params()
        for k, v in out.items():
            if not np.array_equal(read_hex(os.path.join(RTL, k + '.hex')), v):
                print('TABLE MISMATCH', k)
                bad += 1
        if not np.array_equal(read_hex(os.path.join(RTL, 'sc_shift.hex'), 9), shift_table()):
            print('TABLE MISMATCH sc_shift')
            bad += 1
        # the scope CIC10 register must hold 18 bits + the growth at DMAX
        need = 18 + int(np.ceil(m.SC['N2'] * np.log2(m.SC['DMAX'])))
        if m.SC['W2'] < need:
            print('SC2 width too small', m.SC['W2'], need)
            bad += 1
        print('check:', 'PASS' if not bad else 'FAIL')
        sys.exit(1 if bad else 0)
    for k, v in out.items():
        write_hex(os.path.join(RTL, k + '.hex'), v)
    write_hex(os.path.join(RTL, 'sc_shift.hex'), shift_table(), 7)
    for name, total, fs, fp, fsb, R, fsin, fso in specs:
        report(name, out[name], total, fs, fp, fsb, R, fsin, fso)
    print('HZ2INC_K', m.HZ2INC_K)
    sys.exit(check_params() and 1)


if __name__ == '__main__':
    main()
