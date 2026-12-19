#!/usr/bin/env python3
"""Minimal C55x assembler for bare-metal tests, driven by the opcode table c55x_opcodes.txt
(TI SWPU067E Table 6-1 with the errata of optable.py), and a 09AA boot-image writer ([BL]
Table 3) so that test programs boot through the boot-ROM model like Icom's flash does.

Instructions are given by table row (index or a unique syntax substring) and field values,
not parsed from assembly text:

    a = Asm(org=0x10000)                       # byte address (SARAM)
    a.op('MOV K16, dst', K=0x1234, FDDD=8)      # FDDD/FSSS 0-3 AC, 4-7 T, 8-15 AR
    a.op('MOV src, Smem', FSSS=8, smem=abs16(0x8000))
    a.label("loop"); a.op("B L16", L="loop")    # label: PC-relative to the end of the instruction
    img = boot_image([a], entry=a.org)         # bytes for the SPI flash (c55x_run -i img)

Field letters (Table 6-2): E (parallel bit, default 0), K/k (constants, MSB first in pattern
order), L/l (PC-relative), P (absolute), D, FSSS/FDDD/XSSS/XDDD, SS/DD/ss/dd, CCCCCCC (cond),
AAAAAAAI (smem byte; Smem extensions via abs16()/k23()/ar_k16() helpers), others by letter.
Run in a container (rza1h-dev).
"""
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
ROWS = []
for ln in open(os.path.join(HERE, 'c55x_opcodes.txt')):
    p = ln.rstrip('\n').split(' | ')
    ROWS.append((''.join(p[0].split()), p[1] if len(p) > 1 else ''))


class Smem:
    def __init__(self, byte, ext=b''):
        self.byte, self.ext = byte, ext


def dma(off):
    return Smem((off & 0x7F) << 1)


def ind(ar, mode=0):
    """*ARn (0), *ARn+ (1), *ARn- (2), *(ARn+T0) (3), *(ARn-T0) (4), *ARn(T0) (5)"""
    return Smem((ar << 5) | (mode << 1) | 1)


def abs16(addr):
    return Smem(0x11, struct.pack('>H', addr & 0xFFFF))


def k23(addr):
    return Smem(0x31, (addr & 0x7FFFFF).to_bytes(3, 'big'))


def port(addr):
    return Smem(0x51, struct.pack('>H', addr & 0xFFFF))


def ar_k16(ar, k):
    """*ARn(#K16)"""
    return Smem((ar << 5) | (6 << 1) | 1, struct.pack('>h', k))


def find_row(spec):
    if isinstance(spec, int):
        return spec
    hits = [i for i, (_, syn) in enumerate(ROWS) if syn == spec]
    if not hits:
        hits = [i for i, (_, syn) in enumerate(ROWS) if spec in syn]
    if len(hits) != 1:
        raise ValueError('row %r: %d matches %s' % (spec, len(hits), [ROWS[h][1] for h in hits[:6]]))
    return hits[0]


# pattern letter runs -> field names accepted by op()
NAMES = {'FSSS': 'FSSS', 'FDDD': 'FDDD', 'XSSS': 'XSSS', 'XDDD': 'XDDD', 'XACS': 'XACS',
         'XACD': 'XACD', 'SHIFTW': 'SHIFTW', 'SHFT': 'SHFT'}


class Asm:
    def __init__(self, org):
        self.org = org
        self.code = bytearray()
        self.labels = {}
        self.fix = []           # (offset, length, row, smem, qual, fields) with label operands

    @property
    def pc(self):
        return self.org + len(self.code)

    def label(self, name):
        self.labels[name] = self.pc

    def raw(self, data):
        self.code += bytes(data)

    def op(self, spec, smem=None, qual=b'', **f):
        row = find_row(spec)
        start = len(self.code)
        lab = {k: v for k, v in f.items() if isinstance(v, str)}
        if lab:                             # PC-relative to a label: encoded in resolve()
            data = encode(row, smem, qual, {k: (0 if k in lab else v) for k, v in f.items()})
            self.fix.append((start, len(data), row, smem, qual, dict(f)))
        else:
            data = encode(row, smem, qual, f)
        self.code += data
        return self

    def resolve(self):
        for off, n, row, smem, qual, f in self.fix:
            end = self.org + off + n        # offsets count from the end of the instruction
            g = {k: (self.labels[v] - end if isinstance(v, str) else v) for k, v in f.items()}
            self.code[off:off + n] = encode(row, smem, qual, g)
        self.fix = []
        return bytes(self.code)


def encode(row, smem, qual, f):
    """bytes of table row `row` with field values f (letter runs MSB first in pattern order)"""
    if True:
        pat = ROWS[row][0]
        bits = []
        used = {}
        i = 0
        while i < len(pat):
            if pat.startswith('AAAAAAAI', i):
                bits.append(format(smem.byte, '08b'))
                i += 8
                continue
            run = None
            for k in sorted(NAMES, key=len, reverse=True):
                if pat.startswith(k, i):
                    run = k
                    break
            if run is None:
                ch = pat[i]
                j = i
                while j < len(pat) and pat[j] == ch:
                    j += 1
                run = pat[i:j]
            if run in ('0' * len(run), '1' * len(run)) or set(run) == {'x'}:
                bits.append(run.replace('x', '0'))
                i += len(run)
                continue
            key = NAMES.get(run, run[0] if len(set(run)) == 1 else run)
            if key == 'E':
                bits.append(str(int(f.get('E', 0))))
                i += 1
                continue
            # a field letter may occur in several runs (e.g. K split by fixed bits): consume MSB first
            total = sum(1 for c in pat if c == run[0]) if len(set(run)) == 1 and key not in NAMES.values() else len(run)
            val = f.get(key, 0)
            done = used.get(key, 0)
            w = len(run)
            v = (int(val) >> (total - done - w)) & ((1 << w) - 1)
            used[key] = done + w
            bits.append(format(v, '0%db' % w))
            i += w
        s = ''.join(bits)
        data = bytes(int(s[j:j + 8], 2) for j in range(0, len(s), 8))
        if smem is not None:
            data += smem.ext
        data += qual
        return data


def boot_image(asms, entry, regs=()):
    """09AA boot table ([BL] Table 3, big-endian words): signature, 32-bit entry byte address,
    register-configuration count + (addr, value) pairs, sections (word count, 32-bit word
    address, data, padded to round_up(size + 2, 4) words after the count), 0 terminator."""
    w = [0x09AA, entry >> 16, entry & 0xFFFF, len(regs)]
    for a, v in regs:
        w += [a, v]
    for a in asms:
        data = a.resolve()
        if len(data) & 1:
            data += b'\x20'                 # NOP pad to a whole word
        words = list(struct.unpack('>%dH' % (len(data) // 2), data))
        wa = a.org >> 1
        w += [len(words), wa >> 16, wa & 0xFFFF] + words
        m = (len(words) + 2 + 3) // 4 * 4
        w += [0] * (m - len(words) - 2)
    w.append(0)
    return struct.pack('>%dH' % len(w), *w)
