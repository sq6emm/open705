#!/usr/bin/env python3
"""Parse region 1 ("DSP Program") of the IC-705 dsp.image.bin: the ADSP-2147x SPI boot stream
of the IF-DSP (IC202, SHARC).

Format (proven by a full parse that ends exactly at the last used byte, 0x633e4):

  region + 0x000  8 bytes  Icom ASCII version tag, e.g. "30601120" (= "3.06"). Not sent to the DSP.
  region + 0x008  ...      the SHARC boot stream: 32-bit words, each stored BIT-REVERSED
                           (word = reverse32(big-endian u32)); the serial bit order on the wire
                           is LSB first, and Icom stores the bits in wire order, MSB-first per byte.
    word 0..383            boot kernel: 256 x 48-bit words for PM 0x8C000..0x8C0FF, packed
                           little-endian (48-bit word k = bits 48k..48k+47 of the word stream).
                           Word 0x8C000 = 0x0000000000A5.
    then blocks:           3-word header TAG, COUNT, ADDRESS + payload
      tag 0 FINAL_INIT     payload = 256 x 48-bit words (384 u32) for 0x8C000.. (IVT/final code
                           that overwrites the kernel); last block.
      tag 1 ZERO_LDATA     COUNT 32-bit words of zeros at ADDRESS (normal-word space); no payload
      tag 2 ZERO_L48       COUNT 48-bit words of zeros at ADDRESS (48-bit space); no payload
      tag 3 INIT_L16       COUNT 16-bit words at ADDRESS (short-word space: VISA code); payload
                           ceil(COUNT/2) u32, low half first
      tag 4 INIT_L32       COUNT 32-bit words at ADDRESS (normal-word space); payload COUNT u32
      tag 5 INIT_L48       COUNT 48-bit words at ADDRESS; payload 3*ceil(COUNT/2) u32 (packed
                           little-endian, padded to an even count)
    (tags 6.. never occur in 3.06)

usage:
  r1ldr.py dsp.image.bin --list                 block list
  r1ldr.py dsp.image.bin --words out.u32        the boot stream as little-endian u32 (what the
                                                SHARC's SPI receive register sees, in order)
  r1ldr.py dsp.image.bin --outdir DIR           one file per block + manifest.json
"""
import argparse
import json
import os
import struct
import sys

TAGS = {0: 'FINAL_INIT', 1: 'ZERO_LDATA', 2: 'ZERO_L48', 3: 'INIT_L16', 4: 'INIT_L32',
        5: 'INIT_L48', 6: 'INIT_L64'}


def rev32(x):
    x = ((x >> 1) & 0x55555555) | ((x & 0x55555555) << 1)
    x = ((x >> 2) & 0x33333333) | ((x & 0x33333333) << 2)
    x = ((x >> 4) & 0x0F0F0F0F) | ((x & 0x0F0F0F0F) << 4)
    x = ((x >> 8) & 0x00FF00FF) | ((x & 0x00FF00FF) << 8)
    return ((x >> 16) | (x << 16)) & 0xFFFFFFFF


def stream_words(img, region_off=0x40000, size=0x40000):
    reg = img[region_off:region_off + size]
    return reg[:8], [rev32(struct.unpack_from('>I', reg, p)[0]) for p in range(8, size - 3, 4)]


def unpack48(words, n):
    """n 48-bit values from u32 words packed little-endian."""
    out = []
    bits = 0
    acc = 0
    it = iter(words)
    while len(out) < n:
        while bits < 48:
            acc |= next(it) << bits
            bits += 32
        out.append(acc & 0xFFFFFFFFFFFF)
        acc >>= 48
        bits -= 48
    return out


def parse(words):
    """Yield dicts: tag, name, count, addr, word offset of the header, payload (list or None)."""
    blocks = [{'tag': None, 'name': 'KERNEL', 'count': 256, 'addr': 0x8C000, 'woff': 0,
               'width': 48, 'data': unpack48(words[:384], 256)}]
    i = 384
    while i + 3 <= len(words):
        tag, cnt, addr = words[i:i + 3]
        b = {'tag': tag, 'name': TAGS.get(tag & 0xFF, 'tag%x' % tag), 'count': cnt,
             'addr': addr, 'woff': i}
        i += 3
        t = tag & 0xFF
        if t == 0:
            b['width'], b['count'], b['data'] = 48, 256, unpack48(words[i:i + 384], 256)
            b['final_addr_field'] = addr
            b['addr'] = 0x8C000
            i += 384
            blocks.append(b)
            break
        elif t in (1, 2):
            b['width'], b['data'] = (32 if t == 1 else 48), None
        elif t == 3:
            n = (cnt + 1) // 2
            hw = []
            for w in words[i:i + n]:
                hw += [w & 0xFFFF, w >> 16]
            b['width'], b['data'] = 16, hw[:cnt]
            i += n
        elif t == 4:
            b['width'], b['data'] = 32, words[i:i + cnt]
            i += cnt
        elif t == 5:
            n = ((cnt + 1) // 2) * 3
            b['width'], b['data'] = 48, unpack48(words[i:i + n], cnt)
            i += n
        else:
            raise SystemExit('unknown tag %x at word %d' % (tag, i - 3))
        blocks.append(b)
    return blocks, i


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('image')
    ap.add_argument('--region-off', type=lambda s: int(s, 0), default=0x40000)
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--words')
    ap.add_argument('--outdir')
    a = ap.parse_args()
    img = open(a.image, 'rb').read()
    tag, words = stream_words(img, a.region_off)
    blocks, end = parse(words)
    endoff = a.region_off + 8 + end * 4
    print('tag %r, %d blocks, stream %d u32 words, ends at image offset 0x%x' % (
        tag, len(blocks), end, endoff), file=sys.stderr)
    if a.list:
        for b in blocks:
            print('%05x %-10s addr %06x count %5x width %d%s' % (
                a.region_off + 8 + b['woff'] * 4, b['name'], b['addr'], b['count'], b['width'],
                ' (addr field %x)' % b['final_addr_field'] if 'final_addr_field' in b else ''))
    if a.words:
        with open(a.words, 'wb') as f:
            f.write(struct.pack('<%dI' % end, *words[:end]))
    if a.outdir:
        os.makedirs(a.outdir, exist_ok=True)
        man = []
        for k, b in enumerate(blocks):
            ent = {k2: b[k2] for k2 in ('name', 'addr', 'count', 'width')}
            ent['tag'] = b['tag']
            ent['stream_word'] = b['woff']
            if b['data'] is not None:
                fn = '%03d_%s_%06x.bin' % (k, b['name'], b['addr'])
                with open(os.path.join(a.outdir, fn), 'wb') as f:
                    for v in b['data']:
                        # 48-bit: 6 bytes big-endian (sharcdis input); 32/16-bit: little-endian
                        f.write(v.to_bytes(6, 'big') if b['width'] == 48 else
                                v.to_bytes(b['width'] // 8, 'little'))
                ent['file'] = fn
            man.append(ent)
        with open(os.path.join(a.outdir, 'manifest.json'), 'w') as f:
            json.dump({'source_tag': tag.decode('ascii', 'replace'), 'stream_words': end,
                       'blocks': man}, f, indent=1)


if __name__ == '__main__':
    main()
