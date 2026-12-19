"""DV-DSP boot buffer (rtl/dvboot.v, image OWN21D; docs/DVDSP.md 3) with cmd_snoop and boot_ctrl (tb_dvboot.sv).

The CPU writes the boot image over RSPI3 (AD / AE words since OWN22A, AB / AC in OWN21D / OWN21E; byte frames as the RZ/A1 sends them), switches serving on,
and a C5517-like SPI master reads it as the boot ROM reads a serial flash (READ 03 + 24-bit address, 9.216 MHz):
  - the whole image comes back byte for byte, in SPI mode 0 and mode 3; bytes past the image read 00
  - FAST READ 0B at 20 MHz, a read across the end of the 4 KiB buffer (00 beyond), RDSR = 00, other commands FF
  - writes while serving are ignored; serving off releases RBT_DI_DV; the stock boot-select word 02000030 serves too
  - the flash nets (RBT_CS / CK / DO) are NEVER driven in route 3 (ICOM's DV program in IC553 cannot reach the C5517),
    and boot_ctrl's old RBT_DI_DV driver never drives
  - a word split by a CPU stall writes nothing (strict commit)
  - debug words: bytes written and their sum, bytes sent, last READ address
Image: build/dvdsp/dvapp.bin (our DSP program) when it exists, else 2646 random bytes."""
import os
import random
import re
import sys

import simlib as S

ROOT = os.path.dirname(S.FPGA)


def main(sim='verilator'):
    p = os.path.join(ROOT, 'build', 'dvdsp', 'dvapp.bin')
    img = open(p, 'rb').read() if os.path.exists(p) else bytes(random.Random(21).getrandbits(8 * 2646).to_bytes(2646, "little"))
    src = 'dvapp.bin' if os.path.exists(p) else 'random'
    hexf = S.work('dvboot_img.hex')
    with open(hexf, 'w') as f:
        f.write('\n'.join('%02x' % b for b in img) + '\n')
    cmd = S.build('tb_dvboot', 'tb_dvboot', {}, sim)
    log = S.run(cmd, {'img': hexf, 'n': len(img)})
    reads = {}
    for m in re.finditer(r'^read (\w+) (\d+):((?: [0-9a-fx]{2})*)$', log, re.M):
        reads[m.group(1)] = bytes(int(x, 16) if x != 'xx' else 0xEE for x in m.group(3).split())
    n = len(img)
    padded = img                                         # (OWN21E: one byte per AE word, no padding)
    nw, sw = n + 1, (sum(img) + img[5]) & 0xFFFF            # byte 5 was sent twice
    S.check('oe low after reset', 'oe after reset 0' in log)
    S.check('image written (%s, %d bytes)' % (src, n), re.search(r'dbg0 %04x%04x oe 0' % (nw, sw), log) is not None,
            re.search(r'dbg0 \w+ oe \d', log).group(0) if re.search(r'dbg0 \w+ oe \d', log) else 'no dbg0')
    S.check('serve drives RBT_DI_DV', 'serve oe 1' in log)
    for tag, what in (('m0', 'mode 0'), ('m3', 'mode 3')):
        got = reads.get(tag, b'')
        S.check('READ 03 000000 in %s: image + 00 past it' % what, got[:n] == img and got[n:] == bytes(8),
                'first difference at %s' % next((i for i in range(min(len(got), n)) if got[i] != img[i]), None))
    S.check('FAST READ 0B 000010 at 20 MHz', reads.get('fast') == padded[0x10:0x20], reads.get('fast', b'').hex())
    want_edge = bytes([padded[0xFFE] if 0xFFE < len(padded) else 0, padded[0xFFF] if 0xFFF < len(padded) else 0, 0, 0])
    S.check('read across the end of the buffer', reads.get('edge') == want_edge, reads.get('edge', b'').hex())
    S.check('read beyond the buffer = 00', reads.get('beyond') == bytes(4), reads.get('beyond', b'').hex())
    S.check('RDSR = 00 (ready)', reads.get('rdsr') == bytes(2), reads.get('rdsr', b'').hex())
    S.check('other command reads FF', reads.get('other') == b'\xff\xff', reads.get('other', b'').hex())
    S.check('write while serving ignored', reads.get('locked') == padded[:4], reads.get('locked', b'').hex())
    m = re.search(r'^dbg (\w+) (\w+) (\w+)$', log, re.M)
    if m:
        d0, d1, d2 = (int(x, 16) for x in m.groups())
        sent = 2 * (n + 8) + 16 + 4 + 4 + 4
        S.check('debug words (written, fetched: sent + at most one ahead per read, last address)', d0 >> 16 == nw and (d1 >> 31) == 1 and sent <= (d1 & 0xFFFF) <= sent + 6
                and ((d1 >> 16) & 0xFF) == 0x03 and d2 == 0, 'd0 %08x d1 %08x (sent %d, want %d) d2 %08x' % (d0, d1, d1 & 0xFFFF, sent, d2))
    else:
        S.check('debug words', False, 'no dbg line')
    m = re.search(r'diag fetched (\w+) asum (\w+) first (\w+) second (\w+) last (\w+) cs (\w+) sck (\w+)', log)
    if m:
        f, asum, first, second, last, cs, sck = (int(x, 16) for x in m.groups())
        S.check('SPI diagnostics (fetched, address sum, frame headers, CS falls / frames, SCK edges)',
                f == (d1 & 0xFFFF) and asum == (sum(range(n)) + 5) & 0xFFFF and first == 0x03000000 and second == 0x03000000
                and last == 0x03000000 and cs >> 16 == 8 and cs & 0xFFFF == 8 and sck > 8 * 32,
                'fetched %d asum %04x first %08x second %08x last %08x cs %08x sck %d' % (f, asum, first, second, last, cs, sck))
    else:
        S.check('SPI diagnostics', False, 'no diag line')
    S.check('serving off releases RBT_DI_DV', 'off oe 0' in log)
    S.check('boot select 3 (02000030) serves', 'route 3 oe 1' in log and reads.get('route3') == padded[:8], reads.get('route3', b'').hex())
    S.check('boot select 2 after it: released', 'route 2 oe 0' in log)
    m = re.search(r'split dbg0 (\w+)', log)
    S.check('a split AE word writes nothing', m is not None and int(m.group(1), 16) == 0, m.group(1) if m else 'no line')
    m = re.search(r'flash driven in route 3: (\d+) clk; old route-3 RBT_DI_DV driver: (\d+) clk', log)
    S.check('IC553 nets never driven in route 3, no old RBT_DI_DV driver', m is not None and m.group(1) == '0' and m.group(2) == '0',
            m.group(0) if m else 'no line')
    return S.summary()


if __name__ == '__main__':
    sys.exit(main(*sys.argv[1:]))
