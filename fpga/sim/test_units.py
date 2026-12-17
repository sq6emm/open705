"""Unit tests: FP-link decode of the real frames captured from the emulator (RZA1H_DEBUG=fplink,
sub USART1), hz2inc bit-exactness, and the NCO (bit-exact + SFDR at several frequencies)."""
import sys

import numpy as np

import simlib as S
from simlib import M

# frames logged by the emulator ([rza1h:fplink] frame ...), stock sub firmware E 1.40
FRAMES = ['006bf0d0', '006bf0da', '006bf4b8', '00d72620', '0141f5e0', '017ff110', '017ff174',
          '018021e4', '018177b0', '0182fe50', '01879230', '006c5660', '00d6c090', '00000000']
NCO_F = [7_074_000.0, 1_000_003.7, 25_162_100.0, 31_999_999.0]


def main(sim='verilator'):
    cmd = S.build('tb_units', 'tb_units', {}, sim)
    fin = S.work('fp_in.txt')
    with open(fin, 'w') as f:
        f.write('\n'.join(FRAMES) + '\n')
    ok_all = True
    for k, fr in enumerate(NCO_F):
        inc = M.hz2inc(fr)
        n = 1 << 14
        fo, fn = S.work('fp_out.txt'), S.work('nco_out_%d.txt' % k)
        S.run(cmd, {'fp': fin, 'fpout': fo, 'ncoout': fn, 'nco_inc': inc, 'nco_n': n})
        r = S.read_cols(fn)
        c, s = M.nco(inc, n)
        exact = len(r) >= n and np.array_equal(r[:n, 0], c) and np.array_equal(r[:n, 1], s)
        S.check('NCO bit-exact at %.1f Hz' % fr, exact)
        z = (r[:n, 0] + 1j * r[:n, 1]) / M.NCO_AMP
        f, db = S.spectrum_db(z, M.FS, kaiser=30)  # sidelobes far below the spurs
        lc = db.max()
        sp = S.max_excluding(f, db, [f[np.argmax(db)]], bins=24)
        S.check('NCO SFDR at %.1f Hz' % fr, lc - sp > 100, '%.1f dBc' % (lc - sp))
        if k == 0:
            lines = open(fo).read().split('\n')
            got = [l.split() for l in lines if l and not l.startswith('frames')]
            for fr_hex, g in zip(FRAMES, got):
                w = int(fr_hex, 16)
                bits = M.fplink_bits(w)
                okw = g[0] == fr_hex and int(g[1], 16) == M.hz2inc(w & 0x3FFFFFFF) and M.fplink_decode(bits) == w
                ok_all &= okw
            stat = [l for l in lines if l.startswith('frames')][0]
            S.check('FP link: %d emulator frames decoded, hz2inc exact' % len(FRAMES),
                    ok_all and len(got) == len(FRAMES), stat)
            S.check('FP link: 24-bit frame rejected', stat == 'frames %d bad 1' % len(FRAMES), stat)
    # hz2inc vs exact rational for the whole range (model)
    worst = max(abs(M.hz2inc(f) - f * 2 ** 32 / M.FS) for f in (1, 7_074_000, 25_162_100, 32_000_000, 32_255_999))
    S.check('hz2inc error vs exact (model)', worst <= 1.0, '%.3f LSB = %.4f Hz' % (worst, worst * M.FS / 2 ** 32))


if __name__ == '__main__':
    main()
    sys.exit(S.summary())
