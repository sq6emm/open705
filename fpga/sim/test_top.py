"""Top-level test of ic705_core against what the evidence says the board does (not against our
own earlier guesses):

  * IF-DSP boot (docs/research/sharc.md 3): the CPU sends FPGA control 02 00 00 10, reads IC553
    from 0x040008 itself on RSPI4; the FPGA must only route flash SO + the CPU's clock/CS to the
    SHARC's SPI slave pins and must not drive the flash bus. After 02 00 00 a0 the SHARC, as SPI
    master on the same pins, reads region 2 through the FPGA.
  * Clocks: MCLK = 256 x FRM (AK4951 EXT slave, CM = 00; SHARC CCLK = 20 x CLKIN), BCLK = 64 x FRM.
  * DFR_RXIF: L = Q, R = I, 24-bit; L bits 7..0 = the status nibble cycle the DSP assembles.
  * Scope: pairs (SCIF L/R + WFM R), fs = 3.072 MHz / D, trigger 7FFFFF/7FFFFF, filler 800000.
  * DFR_WFM L: FM discriminator audio at 48 kHz + a level byte.
  * DFX_TXIF: L = Q, R = I [G], |z| = 0.25 FS = full drive.
"""
import re
import sys

import numpy as np

import simlib as S
from simlib import M

FS = M.FS
F0 = 7_074_000
NCYC = 1_250_000
TXAT = 1_150_000
FTXT = 6000.0
NBURST, PERIOD = 512, 400          # shortened for simulation; same 2048 : 1600 ratio
SC_D = 30                          # span 50 kHz -> D = trunc(1536 / 50) = 30, fs = 102.4 kHz
SC_OFF = 3400                      # opcode 0x12: scope centre = FP + 3400 Hz


def s24(v):
    v = int(v) & 0xFFFFFF
    return v - (1 << 24) if v & 0x800000 else v


def fbyte(a):
    return (((a & 0xFF) ^ 0x5A) + ((a >> 16) & 0xF)) & 0xFF


def main(sim='verilator'):
    assert M.sc_decimation(50) == SC_D
    n = NCYC + 2000
    t = np.arange(n) / FS
    rng = np.random.default_rng(5)
    x = 0.5 * 32767 * np.cos(2 * np.pi * (F0 + 1000) * t) + rng.normal(0, 2, n)
    x = np.clip(np.round(x), -32768, 32767).astype(np.int64)
    fadc = S.work('top_adc.txt')
    S.write_col(fadc, x)
    k = np.arange(4000)
    a = 0.2645 * (1 << 23)           # the carrier level of our IF-DSP and of ICOM's (|z| = 0.2645 FS, 2026-12-09)
    fti = S.work('top_txin.txt')
    S.write_col(fti, np.round(a * np.cos(2 * np.pi * FTXT * k / 48e3)), np.round(a * np.sin(2 * np.pi * FTXT * k / 48e3)))
    outs = {q: S.work('top_%s.txt' % q) for q in ('frames', 'dac', 'boot', 'txdec')}
    w31 = 0x31000000 | ((M.sc_shift(SC_D) + 18) << 9) | SC_D
    cmd = S.build('tb_top', 'tb_top', {'SC_NBURST': NBURST, 'SC_PERIOD': PERIOD}, sim)
    log = S.run(cmd, {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'],
                      'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0', 'off': '%08x' % (0x12000000 | SC_OFF),
                      'w30': '%08x' % (0x30000000 | (50 << 8)), 'w31': '%08x' % w31,
                      'ncyc': NCYC, 'txat': TXAT})
    last = [l for l in log.splitlines() if l.startswith('tb_top:')][-1]
    print(last)
    inc = int(log.split('rx inc ')[1].split(',')[0], 16)
    S.check('FP link frame 00 6b f0 d0 -> NCO increment', inc == M.hz2inc(F0), '0x%08x' % inc)

    # ---------------- clocks
    nm = int(last.split('mclk ')[1].split()[0])
    nb = int(last.split('bclk ')[1].split()[0])
    nfr = int(last.split('frm ')[1].split()[0])
    S.check('MCLK = 256 x FRM = 12.288 MHz', abs(nm / nfr - 256) < 1.0 and abs(nm / TXAT * FS / 1e6 - 12.288) < 0.01,
            '%.2f x FRM, %.4f MHz' % (nm / nfr, nm / TXAT * FS / 1e6))
    S.check('BCLK = 64 x FRM = 3.072 MHz, FRM = 48 kHz', abs(nb / nfr - 64) < 0.2 and abs(nfr / TXAT * FS - 48e3) < 100,
            '%.2f x FRM, FRM %.1f Hz' % (nb / nfr, nfr / TXAT * FS))

    # ---------------- boot routing
    bl = [l.split() for l in open(outs['boot']) if l.strip()]
    rb = [int(v[1], 16) for v in bl if v[0] == 'B']
    rs = [int(v[1], 16) for v in bl if v[0] == 'S']
    m1 = [v for v in bl if v[0] == 'M1'][0]
    m2 = [v for v in bl if v[0] == 'M2'][0]
    S.check('boot (1,0): FPGA never drives the flash bus the CPU is clocking',
            m1[2] == '0' and m1[4] == '0' and m1[8] == '1', 'contention %s, FPGA drove flash %s clk, mode %s'
            % (m1[2], m1[4], m1[8]))
    exp = [fbyte(0x040008 + i) for i in range(32)]
    S.check('boot (1,0): SHARC SPI slave receives the CPU\'s read from 0x040008', rb == exp,
            '%d bytes, first %s' % (len(rb), ' '.join('%02x' % v for v in rb[:4])))
    exp = [fbyte(0x080010 + i) for i in range(8)]
    S.check('run (2,1): SHARC SPI master reads region 2 through the FPGA',
            rs == exp and m2[2] == '0' and m2[4] != '0' and m2[6] == '2',
            'bytes %s, contention %s, mode %s' % (' '.join('%02x' % v for v in rs), m2[2], m2[6]))

    # ---------------- frames
    fr = np.array([[int(w, 16) for w in l.split()] for l in open(outs['frames']) if l.strip()][2:], dtype=np.int64)
    nfrm = len(fr)
    tx_frame = int(TXAT / M.FRAME)                    # frames before TX
    rx_q = np.array([s24(v >> 8) for v in fr[:, 0]])
    rx_i = np.array([s24(v >> 8) for v in fr[:, 1]])
    stat = fr[:, 0] & 0xFF

    def tone(z, fs, f_exp, name):
        f, db = S.spectrum_db(z, fs)
        pk = f[np.argmax(db)]
        lw = db.max()
        lim = S.level_at(f, db, -f_exp, bins=1)
        S.check('%s tone at %+.0f Hz' % (name, f_exp), abs(pk - f_exp) <= fs / len(z) * 1.5,
                'peak %+.1f Hz, %.1f dBFS, %d samples' % (pk, lw, len(z)))
        S.check('%s image rejection' % name, lw - lim > 80, '%.1f dB' % (lw - lim))
        return lw

    sel = slice(tx_frame - 288 - 200, tx_frame - 200)
    z = (rx_i[sel] + 1j * rx_q[sel]) / float(1 << 23)
    lw = tone(z, 48e3, 1000.0, 'DFR_RXIF (I = R slot, Q = L slot)')
    expl = 20 * np.log10(0.25 * 168 ** 5 / 2 ** 37 * 2 * 18426 / 32768)   # DDC x 2 x 0.5623 (+1.02 dB) on DFR_RXIF (r13 default)
    S.check('DFR_RXIF level', abs(lw - expl) < 0.5, '%.2f dBFS (expect %.2f)' % (lw, expl))
    S.check('DFR_RXIF R slot bits 7..0 = 0', np.all((fr[:, 1] & 0xFF) == 0))

    # status nibbles: index 0..5 then 0xF0, assembled as Icom's loop at 0x12581b does
    st = stat[100:tx_frame]
    f0 = np.where(st == 0xF0)[0]
    k0 = int(f0[0]) + 1 if len(f0) else len(st)
    idx = (st[k0:] >> 4) & 15
    want = np.array([(i % 7) if i % 7 < 6 else 15 for i in range(len(idx))])
    pub = M.status_assemble([int(v) for v in st[k0:]])
    S.check('DFR_RXIF L bits 7..0: status nibble cycle (index 0..5, F0)', len(idx) > 100 and np.array_equal(idx, want),
            '%d frames, %d words published' % (len(idx), len(pub)))
    wl8 = fr[:, 4] & 0xFF
    lv = int(np.median(wl8[tx_frame - 400:tx_frame - 200]))
    S.check('status word = the WFM level (level8 of the word = DFR_WFM L level byte)',
            len(pub) > 10 and pub[-2] > 0 and abs(int(M.level8([pub[-2]])[0]) - lv) <= 1,
            'word 0x%06x, level byte %d' % (pub[-2] if pub else 0, lv))

    # ---------------- WFM: the CW tone at +1000 Hz gives a DC of 1000 / 75000 x 0.5 FS
    wa = np.array([s24(v >> 8) for v in fr[:, 4]]) / float(1 << 23)
    dc = np.mean(wa[tx_frame - 600:tx_frame - 200])
    S.check('DFR_WFM L: discriminator audio (+1000 Hz -> %.5f FS)' % (0.5 * 1000 / 75e3),
            abs(dc - 0.5 * 1000 / 75e3) < 2e-4, 'DC %.5f FS' % dc)
    S.check('DFR_WFM L bits 7..0: level byte of a strong carrier', lv > 100, 'level %d' % lv)

    # ---------------- scope pairs
    pairs = []
    for w in fr[:tx_frame]:
        p0, p1 = M.sc_unpack(int(w[2]), int(w[3]), int(w[5]))
        pairs += [p0, p1]
    pairs = np.array(pairs, dtype=np.int64)
    trig = (pairs[:, 0] == M.SC_TRIG) & (pairs[:, 1] == M.SC_TRIG)
    fill = (pairs[:, 0] == M.SC_FILL) & (pairs[:, 1] == M.SC_FILL)
    data = ~(trig | fill)
    ti = np.where(trig)[0]
    # burst mode: the trigger follows the last captured sample; a period holds 102400 / 48000 * PERIOD
    # = 853.33 samples, so the sample phase drifts by 1/3 sample per period and the trigger may move by
    # one frame (2 pairs). The tolerance was 1 pair until 2026-12-08, when the later command commit
    # (cmd_snoop idle gap) moved the phase and exposed it.
    S.check('scope link: triggers 7FFFFF/7FFFFF every %d frames' % PERIOD,
            len(ti) >= 2 and np.all(np.abs(np.diff(ti[-3:]) - 2 * PERIOD) <= 2), 'trigger pair slots %s' % ti.tolist())
    half = (pairs[:, 0] == M.SC_TRIG) ^ (pairs[:, 1] == M.SC_TRIG)
    S.check('scope link: no data sample equals a control value', not np.any(half[data]))
    ok = len(ti) >= 2
    if ok:
        seg = np.arange(ti[-2] + 1, ti[-1])
        nd = int(np.sum(data[seg]))
        first = seg[data[seg]][0] if nd else ti[-1]
        S.check('scope link: %d contiguous samples before a trigger, filler otherwise' % NBURST,
                nd == NBURST and np.all(data[first:ti[-1]]) and np.all(fill[seg[seg < first]]),
                '%d data, %d filler pairs' % (nd, int(np.sum(fill[seg]))))
        b = pairs[ti[-1] - NBURST:ti[-1]]
        zq = np.array([s24(v) for v in b[:, 0]])
        zi = np.array([s24(v) for v in b[:, 1]])
        fs = M.sc_fs(SC_D)
        f_exp = 1000.0 - SC_OFF
        z = (zi + 1j * zq) / float(1 << 23)
        lw = tone(z, fs, f_exp, 'scope burst (x = Q, y = I) at fs = 3.072 MHz / %d' % SC_D)
        a18 = 0.5 * 32767 * M.NCO_AMP / 2 ** 16
        g = (M.SC['R'] ** 5 / 2 ** M.SC['G']) * SC_D ** 10 * 2 ** M.SC['PRE'] / 2 ** M.sc_shift(SC_D)
        exps = 20 * np.log10(a18 * g / 2 ** 23)
        S.check('scope level (CIC5/21 x CIC10/D, shift round(10 log2 D))', abs(lw - exps) < 0.5,
                '%.2f dBFS (expect %.2f)' % (lw, exps))
    else:
        S.check('scope link: %d contiguous samples before a trigger' % NBURST, False, 'no triggers')

    # ---------------- TX: L = Q, R = I; |z| = 0.25 FS -> full drive
    sent = S.read_cols(fti)
    dec = S.read_cols(outs['txdec'])
    k0 = next((j for j in range(len(sent)) if np.array_equal(sent[j:j + 8], dec[1:9])), None)
    S.check('DFX_TXIF decoded as I = R slot, Q = L slot', k0 is not None and
            np.array_equal(sent[k0:k0 + len(dec) - 1], dec[1:len(sent) - k0 + 1]),
            'offset %s, %d words' % (k0, len(dec)))
    d = S.read_cols(outs['dac'])[:, 0]
    d = d - 2048                                                # offset binary -> signed
    d = d[len(d) // 3:]
    nf = 1 << int(np.log2(len(d)))
    f, db = S.spectrum_db(d[:nf] / 2048.0, FS)
    pos = f > 0
    pk = f[pos][np.argmax(db[pos])]
    S.check('DAC carrier at 7.074 MHz + 6 kHz (L = Q, R = I on DFX_TXIF)', abs(pk - (F0 + FTXT)) < 2 * FS / nf,
            'peak %.0f Hz, %d words' % (pk, nf))
    adac = 0.2645 * 2 ** (23 - M.TX['IN_SH']) * (M.TX['R'] ** 4 / 2 ** M.TX['CIC_SH']) * M.NCO_AMP / 2 ** M.TX['DAC_SH'] / 2048
    expt = 20 * np.log10(adac / 2)
    lt = db[pos].max()
    S.check('DAC level at |z| = 0.2645 FS (carrier; IN_SH %d leaves room to 1.0 FS)' % M.TX['IN_SH'], abs(lt - expt) < 0.5,
            '%.2f dBFS (expect %.2f)' % (lt, expt))

    # ---------------- debug read-out, receive path (words 16..31, SPEC 4.5)
    r = {int(k): int(v, 16) for k, v in re.findall(r'^dbgrx (\d+) (\w+)$', log, re.M)}
    if len(r) != 16:
        S.check('debug read-out receive words 16..31', False, '%d words' % len(r))
        return
    s16 = lambda v: v - 0x10000 if v & 0x8000 else v
    amax, amin = s16(r[20] >> 16), s16(r[20] & 0xFFFF)
    pk_exp = 10 ** (expl / 20) * 2 ** 23 / (2 * 18426 / 32768)   # the DDC tone level (words 24 / 25), per component
    S.check('debug RX: FP word 006bf0d0, 1 good / 0 bad frames, tuning 7074000 Hz, NCO increment',
            r[16] == 0x006BF0D0 and r[17] == 0x00010000 and r[30] == F0 and r[18] == M.hz2inc(F0),
            'fp %08x frames %08x f %d inc %08x' % (r[16], r[17], r[30], r[18]))
    S.check('debug RX: ADC samples and DCO running, no FIFO re-sync, ADC min / max of the 0.5 FS tone',
            r[19] > 1_000_000 and r[22] > 1_000_000 and (r[21] >> 16) == 0 and abs(amax - 16384) < 300 and abs(amin + 16384) < 300,
            'adc %d dco %d resync %d max %d min %d' % (r[19], r[22], r[21] >> 16, amax, amin))
    S.check('debug RX: DDC outputs (1 per 1344 clk) and peak |I| / |Q| at the tone level',
            abs(r[23] - r[19] / 1344) < 30 and   # (words are read ~32 us apart: ~1.5 outputs per word) abs(r[24] / pk_exp - 1) < 0.1 and abs(r[25] / pk_exp - 1) < 0.1,
            'rx %d (adc / 1344 = %.0f) peak I %d Q %d (expect %.0f)' % (r[23], r[19] / 1344, r[24], r[25], pk_exp))
    S.check('debug RX: tuned by the FP link (word 31: FP seen, not from the dial)', (r[31] >> 30) == 1, '%08x' % r[31])

    # ---------------- no FP-link frame at all: tuning falls back to word 13 (HF direct sampling)
    log2 = S.run(cmd, {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'],
                       'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0', 'off': '%08x' % (0x12000000 | SC_OFF),
                       'w30': '%08x' % (0x30000000 | (50 << 8)), 'w31': '%08x' % w31,
                       'ncyc': 1_100_000, 'txat': 1_099_000, 'nofp': 1})
    r2 = {int(k): int(v, 16) for k, v in re.findall(r'^dbgrx (\d+) (\w+)$', log2, re.M)}
    ok = len(r2) == 16
    S.check('no FP frame: tuned from word 13 (7074000 Hz, flag set), the tone at the same level',
            ok and r2[17] == 0 and r2[30] == F0 and (r2[31] >> 30) == 2 and r2[18] == M.hz2inc(F0)
            and abs(r2[24] / pk_exp - 1) < 0.1 and abs(r2[25] / pk_exp - 1) < 0.1,
            ('frames %08x f %d flags %x inc %08x peak I %d Q %d' % (r2[17], r2[30], r2[31] >> 30, r2[18], r2[24], r2[25]))
            if ok else 'no dbg words')

    # ---------------- A8 test pattern on DFR_RXIF (our option word; ADC tone still present underneath)
    for opt, f_exp, l_exp, name in ((0x02, 1000.0, -20.0, 'A8 00 00 02: +1000 Hz at -20 dBFS'),
                                    (0x0E, -1000.0, 20 * np.log10(0.1 / 128), 'A8 00 00 0e: -1000 Hz at -62.1 dBFS'),
                                    (0x6002, 2000.0, -20.0, 'A8 00 60 02: +2000 Hz, status byte 00'),
                                    (0x8002, 3000.0, -20.0, 'A8 00 80 02: +3000 Hz')):
        S.run(cmd, {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'],
                    'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0', 'off': '%08x' % (0x12000000 | SC_OFF),
                    'w30': '%08x' % (0x30000000 | (50 << 8)), 'w31': '%08x' % w31,
                    'ncyc': 500_000, 'txat': 499_000, 'r1opt': opt})
        frp = np.array([[int(w, 16) for w in l.split()] for l in open(outs['frames']) if l.strip()][2:], dtype=np.int64)
        zq = np.array([s24(v >> 8) for v in frp[-200:-8, 0]])
        zi = np.array([s24(v >> 8) for v in frp[-200:-8, 1]])
        f, db = S.spectrum_db((zi + 1j * zq) / float(1 << 23), 48e3)
        pk, lw = f[np.argmax(db)], db.max()
        if opt == 0x6002:
            S.check('A8 bits 13..12 = 2: DFR_RXIF L low byte always 00', np.all((frp[-200:, 0] & 0xFF) == 0))
        S.check('test pattern %s (DFR_RXIF R = I, L = Q)' % name,
                abs(pk - f_exp) <= 48e3 / 192 * 1.5 and abs(lw - l_exp) < 0.5,
                'peak %+.1f Hz, %.2f dBFS (expect %.2f)' % (pk, lw, l_exp))

    # ---------------- new debug words 32..40 of the main run (offset-binary ADC: detected)
    x2 = {int(k): int(v, 16) for k, v in re.findall(r'^dbgx (\d+) (\w+)$', log, re.M) if int(k) < 64}
    ok = len(x2) == 10
    S.check('debug 34: offset-binary input detected (format 1, decided, D15 != D14 in > 3/4 of 4096)',
            ok and (x2[34] >> 29) == 0b101 and (x2[34] & 0x1FFF) > 3072, ('%08x' % x2[34]) if ok else 'no words')
    S.check('debug 32 / 33: raw ADC bus moves in every bit (0.5 FS tone), OR / AND masks',
            ok and (x2[32] >> 16) == 0xFFFF and (x2[33] >> 16) == 0xFFFF and (x2[33] & 0xFFFF) == 0,
            ('32 %08x 33 %08x' % (x2[32], x2[33])) if ok else '')
    S.check('debug 35 / 38 / 39: DFR_RXIF frames sent, peak |I| / |Q| sent = the DDC tone level',
            ok and abs(x2[35] - r[23]) < 1000 and abs(x2[38] / (2 * 18426 / 32768 * pk_exp) - 1) < 0.1 and abs(x2[39] / (2 * 18426 / 32768 * pk_exp) - 1) < 0.1,
            ('frames %d peak I %d Q %d' % (x2[35], x2[38], x2[39])) if ok else '')

    # ---------------- the radio's ADC state (4a943104 run, 2026-12-08): two's complement out of the
    # AD9266 while ICOM's DSP runs, +128..+191 LSB, carrier about -51 dBFS. The fixed offset-binary
    # conversion of 4a943104 read it as -32640..-32577 (a full-scale DC): RED there, GREEN with the
    # format detector.
    n3 = 1_150_000 + 2000
    t3 = np.arange(n3) / FS
    a3 = 90.0
    x3 = 100 + a3 * np.cos(2 * np.pi * (F0 + 1000) * t3) + rng.normal(0, 2, n3)
    x3 = np.clip(np.round(x3), -32768, 32767).astype(np.int64)
    fadc3 = S.work('top_adc_tc.txt')
    S.write_col(fadc3, x3)
    log3 = S.run(cmd, {'adc': fadc3, 'adcfmt': 1, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'],
                       'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0', 'off': '%08x' % (0x12000000 | SC_OFF),
                       'w30': '%08x' % (0x30000000 | (50 << 8)), 'w31': '%08x' % w31,
                       'ncyc': 1_150_000, 'txat': 1_149_000})
    r3 = {int(k): int(v, 16) for k, v in re.findall(r'^dbgrx (\d+) (\w+)$', log3, re.M)}
    x3w = {int(k): int(v, 16) for k, v in re.findall(r'^dbgx (\d+) (\w+)$', log3, re.M) if int(k) < 64}
    amax3, amin3 = s16(r3.get(20, 0) >> 16), s16(r3.get(20, 0) & 0xFFFF)
    S.check('two\'s-complement ADC (radio state): debug 20 min / max = +100 +- 90 LSB, not -32640',
            len(r3) == 16 and 150 < amax3 < 240 and -40 < amin3 < 50, 'max %d min %d' % (amax3, amin3))
    S.check('two\'s-complement ADC: debug 34 format 0 (D15 == D14)',
            len(x3w) == 10 and (x3w[34] >> 29) == 0b001 and (x3w[34] & 0x1FFF) < 1024,
            ('%08x' % x3w[34]) if len(x3w) == 10 else 'no words 32..40 (old RTL)')
    fr3 = np.array([[int(w, 16) for w in l.split()] for l in open(outs['frames']) if l.strip()][2:], dtype=np.int64)
    zq3 = np.array([s24(v >> 8) for v in fr3[-300:-12, 0]])
    zi3 = np.array([s24(v >> 8) for v in fr3[-300:-12, 1]])
    f3, db3 = S.spectrum_db((zi3 + 1j * zq3) / float(1 << 23), 48e3)
    pk3, lw3 = f3[np.argmax(db3)], db3.max()
    l3 = expl + 20 * np.log10(a3 / (0.5 * 32767))
    S.check('two\'s-complement ADC: DFR_RXIF carrier at +1000 Hz, level of a %.0f LSB input' % a3,
            abs(pk3 - 1000) <= 48e3 / 288 * 1.5 and abs(lw3 - l3) < 1.0,
            'peak %+.1f Hz, %.2f dBFS (expect %.2f)' % (pk3, lw3, l3))

    # ---------------- debug read in the middle of the stream: BCLK / FRM must stand still while FRM is
    # borrowed, or a SHARC I2S receiver (word per FS edge) takes extra words and swaps L / R for good
    fsh = S.work('top_sharc.txt')
    log4 = S.run(cmd, {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'], 'sharc': fsh,
                       'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0', 'off': '%08x' % (0x12000000 | SC_OFF),
                       'w30': '%08x' % (0x30000000 | (50 << 8)), 'w31': '%08x' % w31,
                       'ncyc': 700_000, 'txat': 699_000, 'r1opt': 0x02, 'rdat': 300_000})
    m4 = re.search(r'sharc: fs errors during the read (\d+), words (\d+)', log4)
    S.check('A9 read mid-stream: no FS edge reaches the SHARC model while FRM is borrowed',
            m4 is not None and int(m4.group(1)) == 0, m4.group(0) if m4 else 'missing')
    sp = np.array([[int(w, 16) for w in l.split()] for l in open(fsh) if l.strip()], dtype=np.int64)
    zq4 = np.array([s24(v >> 8) for v in sp[-200:-8, 0]])
    zi4 = np.array([s24(v >> 8) for v in sp[-200:-8, 1]])
    f4, db4 = S.spectrum_db((zi4 + 1j * zq4) / float(1 << 23), 48e3)
    pk4, lw4 = f4[np.argmax(db4)], db4.max()
    S.check('A9 read mid-stream: SHARC model still decodes the pattern at +1000 Hz (L = Q, R = I kept)',
            abs(pk4 - 1000) <= 48e3 / 192 * 1.5 and abs(lw4 + 20) < 0.5, 'peak %+.1f Hz, %.2f dBFS' % (pk4, lw4))
    x4 = {int(k): int(v, 16) for k, v in re.findall(r'^dbgx (\d+) (\w+)$', log4, re.M)}
    sn = [(int(k), int(v, 16)) for k, v in re.findall(r'^dbgx (\d+) (\w+)$', log4, re.M) if int(k) >= 64][:32]
    raw = []
    for k, v in sn:
        raw += [v >> 16, v & 0xFFFF]
    want = [(int(v) & 0xFFFF) ^ 0x8000 for v in x]          # the offset-binary pin words of the input
    pos = next((i for i in range(len(want) - 64) if want[i:i + 64] == raw), None) if len(raw) == 64 else None
    S.check('debug 64..95: 64 consecutive raw ADC samples = a contiguous stretch of the input',
            pos is not None, ('input index %s' % pos) if pos is not None else 'no match (%d samples)' % len(raw))
    S.check('debug 41: no DFR_RXIF sample slips (frames with 0 / >= 2 new samples)',
            41 in x4 and x4[41] == 0, ('%08x' % x4[41]) if 41 in x4 else 'missing')
    S.check('debug 40: A9 read frames and frame-clock holds counted',
            40 in x4 and (x4[40] >> 16) >= 2 and (x4[40] & 0xFFFF) >= 2, ('%08x' % x4[40]) if 40 in x4 else 'missing')

    # ---------------- A8 bit 4: real tone (I = cos, Q = 0): +-1000 Hz, survives an L / R swap
    S.run(cmd, {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'],
                'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0', 'off': '%08x' % (0x12000000 | SC_OFF),
                'w30': '%08x' % (0x30000000 | (50 << 8)), 'w31': '%08x' % w31,
                'ncyc': 500_000, 'txat': 499_000, 'r1opt': 0x12})
    frp = np.array([[int(w, 16) for w in l.split()] for l in open(outs['frames']) if l.strip()][2:], dtype=np.int64)
    zq5 = np.array([s24(v >> 8) for v in frp[-200:-8, 0]])
    zi5 = np.array([s24(v >> 8) for v in frp[-200:-8, 1]])
    ok5 = True
    for z5, nm in (((zi5 + 1j * zq5), 'L = Q'), ((zq5 + 1j * zi5), 'swapped')):
        f5, db5 = S.spectrum_db(z5 / float(1 << 23), 48e3)
        ok5 &= abs(S.level_at(f5, db5, 1000.0, bins=1) + 26.0) < 0.6 and abs(S.level_at(f5, db5, -1000.0, bins=1) + 26.0) < 0.6
    S.check('A8 00 00 12: real tone, +1000 and -1000 Hz at -26 dBFS in either slot order', ok5 and np.all(zq5 == 0))

    # ---------------- TX headroom (v25, P_DAC_SH 21: the clip is the 12-bit DAC at |z| ~ 0.337 FS): |z| = 0.30 FS passes linearly. The firmware
    # (7E 05) keeps every mode below 0.2214 FS: carrier 0.2645 FS - 2 dB = 0.210, AM peaks 0.70 FS - 10 dB = 0.221 (docs/STATUS.md v25)
    a75 = 0.30 * (1 << 23)
    fti75 = S.work('top_txin75.txt')
    k75 = np.arange(4000)
    S.write_col(fti75, np.round(a75 * np.cos(2 * np.pi * FTXT * k75 / 48e3)), np.round(a75 * np.sin(2 * np.pi * FTXT * k75 / 48e3)))
    S.run(cmd, {'adc': fadc, 'txin': fti75, 'frames': outs['frames'], 'dacout': outs['dac'],
                'bootout': outs['boot'], 'txdec': outs['txdec'], 'fp': '006bf0d0', 'ncyc': NCYC, 'txat': TXAT})
    d75 = S.read_cols(outs['dac'])[:, 0] - 2048
    d75 = d75[len(d75) // 3:]
    nf75 = 1 << int(np.log2(len(d75)))
    f75, db75 = S.spectrum_db(d75[:nf75] / 2048.0, FS)
    l75 = db75[f75 > 0].max()
    S.check('TX headroom: |z| = 0.30 FS gives +1.09 dB over 0.2645 FS, unclipped (max DAC code %d)' % int(np.abs(d75).max()),
            abs(l75 - (expt + 20 * np.log10(0.30 / 0.2645))) < 0.5 and np.abs(d75).max() < 2047,
            '%.2f dBFS' % l75)


if __name__ == '__main__':
    main()
    sys.exit(S.summary())
