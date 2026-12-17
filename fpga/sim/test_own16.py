"""OWN16 (docs/TX_OWN.md): the AD9266 set-up by our FPGA (adc_spi.v) and the transmit gates.
  * AA 00 80 kk writes ICOM's 14-word list on candidate kk, then releases the balls; AA 00 81 / 83 kk
    only the format probe (14 = 80 / 81, FF = 01); ADC_BOOT_K = k writes the list 10 ms after reset.
  * TX: word 00 bit 23 opens the gate only in route 2, and the key timer closes it after TX_TMAX."""
import re
import sys

import numpy as np

import simlib as S

ICOM = ['000800', '000901', '000b00', '000d00', '001000', '001481', '001500', '001600', '001700',
        '002a01', '010101', '00ff01', '000800', '00ff01']


def main(sim='verilator'):
    n = 1_300_000
    fadc = S.work('o16_adc.txt')
    S.write_col(fadc, np.zeros(n, dtype=np.int64))
    k = np.arange(4000)
    fti = S.work('o16_txin.txt')
    a = 0.249 * (1 << 23)
    S.write_col(fti, np.round(a * np.cos(2 * np.pi * 6000 * k / 48e3)), np.round(a * np.sin(2 * np.pi * 6000 * k / 48e3)))
    outs = {q: S.work('o16_%s.txt' % q) for q in ('frames', 'dac', 'boot', 'txdec')}
    base = {'adc': fadc, 'txin': fti, 'frames': outs['frames'], 'dacout': outs['dac'], 'bootout': outs['boot'],
            'txdec': outs['txdec'], 'fp': '006bf0d0', 'ncyc': 300_000, 'txat': 299_000}

    cmd = S.build('tb_top', 'tb_top_o16', {}, sim)
    for kk in (4, 1):
        log = S.run(cmd, dict(base, aa='aa0080%02x' % kk, mk=kk))
        w = re.findall(r'^adcspi word (\w+)', log, re.M)
        m = re.search(r'adcspi: (\d+) words, oe now (\d+)', log)
        S.check('AA 00 80 %02x: ICOM list on candidate %d, balls released after' % (kk, kk),
                w == ICOM and m is not None and m.group(2) == '00000', '%d words %s' % (len(w), m.group(0) if m else ''))
    log = S.run(cmd, dict(base, aa='aa008303', mk=3))
    w = re.findall(r'^adcspi word (\w+)', log, re.M)
    S.check('AA 00 83 03: probe only (14 = 81, FF = 01) on candidate 3', w == ['001481', '00ff01'], str(w))
    log = S.run(cmd, dict(base, aa='a8840000', mk=4))
    w = re.findall(r'^adcspi word (\w+)', log, re.M)
    S.check('A8 84 00 00 (diag `fpga adcreplay 4 icom`): ICOM list on candidate 4', w == ICOM, '%d words' % len(w))
    log = S.run(cmd, dict(base, aa='a8c50000', mk=5))
    w = re.findall(r'^adcspi word (\w+)', log, re.M)
    S.check('A8 C5 00 00 (diag `fpga adcreplay 5 test`): probe 14 = 80, FF = 01 on candidate 5', w == ['001480', '00ff01'], str(w))
    log = S.run(cmd, dict(base, aa='aa006000', mk=4))
    m = re.search(r'^dacrev (\d)', log, re.M)
    S.check('AA 00 60 00: DAC order set to reversed, no ADC write', 'adcspi word' not in log and m is not None and m.group(1) == '1',
            m.group(0) if m else 'missing')
    log = S.run(cmd, dict(base, aa='aa008006', mk=4))
    w = re.findall(r'^adcspi word (\w+)', log, re.M)
    m = re.search(r'adcspi: (\d+) words, oe now (\d+)', log)
    S.check('AA 00 80 06 (no such candidate): nothing driven', not w and m is not None and m.group(2) == '00000', str(w))
    log = S.run(cmd, dict(base, mk=4))
    w = re.findall(r'^adcspi word (\w+)', log, re.M)
    S.check('bench ADC_BOOT_K = 7: no write at start-up', not w, str(w))

    cmdb = S.build('tb_top', 'tb_top_o16b', {'ADC_BOOT_K': 5}, sim)
    log = S.run(cmdb, dict(base, mk=5, ncyc=900_000, txat=899_000))
    w = re.findall(r'^adcspi word (\w+) at (\d+)', log, re.M)
    t0 = int(w[0][1]) / 1e9 if w else 0          # %t prints ps -> ms
    S.check('ADC_BOOT_K = 5 (OWN17 default): the list once on P2 / P1 / N1, 10 ms after reset', [x[0] for x in w] == ICOM and 9.9 < t0 < 10.6,
            '%d words, first word done at %.3f ms' % (len(w), t0))

    # transmit gate: key word at txat; TX_TMAX = 30000 clk closes it
    cmdt = S.build('tb_top', 'tb_top_o16t', {'TX_TMAX': 30000}, sim)
    log = S.run(cmdt, dict(base, ncyc=400_000, txat=300_000))
    m = re.search(r'txon: (\d+) clk', log)
    S.check('TX gate: word 00 bit 23 in route 2 opens it; the key timer closes it after 30000 clk',
            m is not None and 29_000 <= int(m.group(1)) <= 30_010, m.group(0) if m else 'missing')
    log = S.run(cmd, dict(base, ncyc=400_000, txat=300_000))
    kk = re.search(r'keyed: frm (\d+) bclk (\d+) dfx_txif words (\d+)', log)
    S.check('keyed: FRM / BCLK keep running (one FRM per 1344 clk, 64 BCLK per FRM) and DFX_TXIF is read every frame',
            kk is not None and abs(int(kk.group(2)) - 64 * int(kk.group(1))) <= 64 and int(kk.group(1)) > 50
            and abs(int(kk.group(3)) - int(kk.group(1))) <= 2, kk.group(0) if kk else 'missing')
    m = re.search(r'txon: (\d+) clk', log)
    S.check('TX gate: open for the whole key-down below the limit', m is not None and int(m.group(1)) > 95_000,
            m.group(0) if m else 'missing')
    return S.summary()


if __name__ == '__main__':
    sys.exit(main(*sys.argv[1:]))
