"""The same frames sent to ICOM's stock application and to the open diagnostic firmware, both
started by the real boot block on the same model: the answers must have the same shape (and the
same content where the content is not the identity or a measured value)."""
import unittest
from common import *
from test_diagfw import Rig, IMAGE, THR
from host import app_frame


def shape(frames):
    return [(k, p[0], len(p) - 1) for k, p in frames]


def observe(image):
    o = {}
    r = Rig(image)
    s = r.sub
    o['boot: STOP, gates low, SCRXD/SCACK high'] = (s.sleeping, r.gates(), s.wire('B', 4), s.wire('B', 7))
    r.send(0xFC, 0x0D, 0x02)
    o['standby: identity request'] = shape(r.drain(20))
    first = r.run(0xA1)
    o['A1: unasked report'] = shape(first)
    o['A1: bytes 15..30'] = first[0][1][16:32] if first else None
    img = r.report(0x0D, 0x02)
    o['identity: offsets'] = sorted(img)
    o['identity: matrix + zeros'] = [img.get(i) for i in (0, 1, 2)] + [img.get(i) for i in range(15, 31)]
    o['identity: text is 12 printable characters'] = all(0x20 < img.get(i, 0) < 0x7F for i in range(3, 15))
    o['identity again without request'] = shape(r.drain(10))
    r.send_disturbed(app_frame(0xFC, bytes([0x0B, 0x0C])), stray_bits=3)
    r.drain(20)
    o['after a disturbed receive: identity'] = sorted(r.report(0x0D, 0x02))
    r.send(0xFC, 0x0D, 0x02)
    cut = r.recv_cut(20, extra_bits=5)
    o['cut report'] = cut[0] if cut else None
    r.drain(20)
    o['after a cut report: identity'] = sorted(r.report(0x0D, 0x02))
    o['keys+status request'] = shape([(0xFC, bytes([k]) + bytes(1))
                                      for k in sorted(r.report(0x0B, 0x0C))])
    o['keys value'] = r.report(0x0B, 0x08)
    o['raw ladders request'] = sorted(r.report(0x0D, 0x08))
    o['analog request'] = sorted(r.report(0x0C, 0x3F))
    o['single analog request'] = sorted(r.report(0x0C, 0x04))
    for name, frame in (('100', (0, 100)), ('400', (1, 0x90)), ('415', (1, 0x9F)), ('1000', (3, 0xE8)), ('0', (0, 0))):
        r.send(0xFC, 0x00, *frame)
        r.l.us(3000)
        o['backlight ' + name] = s.reg.get(0x40000034)
    o['TIM2'] = [s.reg.get(0x40000000 + x) for x in (0x2C, 0x18, 0x20, 0x28)]
    for v in (0x01, 0x02, 0x04, 0x08, 0x10, 0x00):
        r.send(0xFC, 0x02, v)
        r.l.us(3000)
        o['outputs %02x' % v] = [s.wire(*p) for p in (('A', 11), ('A', 12), ('B', 2), ('H', 0), ('H', 1))]
    r.send(0xFC, 0x16, 0x55)
    r.send(0xFC, 0x00, 0x00, 0x11)
    r.l.us(3000)
    o['offset beyond the command struct is dropped, link lives'] = s.reg.get(0x40000034)
    r.send(0xFC, 0x00, 0x00, 0x64, 0x04)                       # backlight 100, TEMP_PWS on, then standby
    r.l.us(3000)
    n = s.stop_mode_entries
    r.mode(0xA3)
    r.l.us(8000)
    o['A3: STOP'] = (s.sleeping, s.stop_mode_entries - n, r.gates(), s.wire('A', 11), s.wire('A', 12))
    o['A3: outputs'] = (s.idr('A') & 0x1F00, s.idr('C') & 0x1FC0, s.idr('H') & 3, s.wire('B', 4), s.wire('B', 7))
    first = r.run(0xA4)
    o['A4: unasked report'] = shape(first)
    o['A4: backlight after standby'] = s.reg.get(0x40000034)
    o['A4: TEMP_PWS after standby (A3 clears the command struct)'] = s.wire('B', 2)
    r.l.us(30000)
    img = r.report(0x0C, 0x20)
    o['A4: TEMP request answered'] = sorted(img)              # (values: ICOM's DMA-driven ADC scan is not modelled)
    r.mode(0xA1)
    r.l.us(5000)
    o['A1 after A4: unasked report'] = shape(r.drain(20))
    r.mode(0xA4)
    r.l.us(5000)
    o['A4 after A1: unasked report'] = shape(r.drain(20))
    r.mode(0xA1)
    r.l.us(5000)
    r.drain(20)
    r.mode(0xA2)
    r.l.us(20000)                                               # (open firmware: through a system reset, ~5 ms)
    o['A2 in mode 0: boot block updater'] = in_updater(s)
    o['fault'] = s.fault
    return o


class StockCompare(unittest.TestCase):
    maxDiff = None

    def test_same_answers(self):
        a, b = observe(STOCK), observe(IMAGE)
        self.assertEqual(a['A2 in mode 0: boot block updater'], True)
        self.assertEqual(a['identity: offsets'], list(range(0x1F)))
        for k in a:
            self.assertEqual(a[k], b[k], k)
        self.assertEqual(len(a), 39)


if __name__ == '__main__':
    unittest.main(verbosity=2)
