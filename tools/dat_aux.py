#!/usr/bin/env python3
"""dat_aux.py <705Exxx.dat> [--c <header.h>] [--aux1 <file>] [--aux2 <file>]

Takes the sub-CPU parts out of the user's own ICOM update container: aux1 (ICOM's RAM stub) and
aux2 (the 64 KiB sub image, boot block + application). Same algorithm as subprog/subprog_dat.c.
Nothing of ICOM's is kept in this source tree: the outputs go where the caller says (build/)."""
import hashlib, struct, sys


def lzss(data, n_out):
    ring = bytearray(4096)
    r, out, i, flags = 0xFEE, bytearray(), 0, 0
    while len(out) < n_out:
        flags >>= 1
        if not flags & 0x100:
            flags = data[i] | 0xFF00
            i += 1
        if flags & 1:
            c = data[i]; i += 1
            out.append(c); ring[r] = c; r = (r + 1) & 0xFFF
        else:
            lo, hi = data[i], data[i + 1]; i += 2
            pos, ln = lo | ((hi & 0xF0) << 4), (hi & 15) + 3
            for k in range(ln):
                if len(out) >= n_out:
                    break
                c = ring[(pos + k) & 0xFFF]
                out.append(c); ring[r] = c; r = (r + 1) & 0xFFF
    return bytes(out)


def extract(dat):
    if dat[:4] != bytes([0x44, 0x00, 0x77, 0x55]):
        raise ValueError('not an IC-705 .dat container')
    main_len, = struct.unpack_from('<I', dat, 0x38)
    s1, d1, s2, d2 = struct.unpack_from('<4I', dat, 0x44)
    if not s1 or not s2:
        raise ValueError('this container carries no sub-CPU image')
    off = 0x64 + main_len + 16
    stored = dat[off:off + s1 + s2]
    if hashlib.md5(stored).digest() != dat[off + s1 + s2:off + s1 + s2 + 16]:
        raise ValueError('aux group MD5 mismatch')
    plain, prev, ctr = bytearray(), ((stored[0] ^ 0xFF) - 0x4B) & 0xFF, 0x4B
    for c in stored:
        prev = c ^ ((prev + ctr) & 0xFF)
        plain.append(prev)
        ctr = (ctr + 1) & 0xFF
    return lzss(plain[:s1], d1), lzss(plain[s1:], d2)


def c_array(name, data):
    lines = ['static const unsigned char %s[%d] = {' % (name, len(data))]
    for i in range(0, len(data), 16):
        lines.append('    ' + ' '.join('0x%02x,' % b for b in data[i:i + 16]))
    return '\n'.join(lines + ['};'])


if __name__ == '__main__':
    a = sys.argv[1:]
    aux1, aux2 = extract(open(a[0], 'rb').read())
    if '--aux1' in a:
        open(a[a.index('--aux1') + 1], 'wb').write(aux1)
    if '--aux2' in a:
        open(a[a.index('--aux2') + 1], 'wb').write(aux2)
    if '--c' in a:
        with open(a[a.index('--c') + 1], 'w') as f:
            f.write('/* generated from the user\'s .dat by tools/dat_aux.py - ICOM code, do not distribute */\n')
            f.write(c_array('icom_aux1', aux1) + '\n' + c_array('icom_aux2', aux2) + '\n')
    print('aux1 %d bytes md5 %s, aux2 %d bytes md5 %s' % (len(aux1), hashlib.md5(aux1).hexdigest(),
                                                           len(aux2), hashlib.md5(aux2).hexdigest()))
