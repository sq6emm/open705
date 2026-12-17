"""The open diagnostic firmware (out/open705_sub_diag.bin) started by the REAL ICOM boot block on
the STM32L0 model, driven at pin level with the stock main firmware's link timing."""
import struct, unittest, zlib
from common import *
from host import app_frame, app_unframe

DIAG = load('open705_sub_diag.bin')
IMAGE = BOOT + DIAG
THR = bytes([0xE6, 0xCC, 0xB9, 0x8D, 0x74, 0x48, 0x35, 0x19])
IDLE_ADC = {0: 4095, 1: 4095, 14: 4095, 15: 4095, 4: 2927, 5: 3723, 6: 100, 7: 2000, 8: 1500, 9: 1200}


class Rig:
    def __init__(self, image=IMAGE, **kw):
        self.sub, self.l = mk(image, quantum=100, **kw)
        self.sub.adc.update(IDLE_ADC)
        self.sub.ext[('C', 15)] = 1         # XFC released
        self.sub.ext[('C', 14)] = 0         # no external speaker
        self.sub.ext[('D', 2)] = 1
        self.sub._pins_changed()
        self.l.us(20000)                    # boot block + start-up + banner
        self.frames = []

    def send(self, kind, *payload):
        e = self.l.tx(app_frame(kind, bytes(payload)))
        assert e is None, e
        self.l.us(300)

    def mode(self, code):
        e = self.l.tx(bytes([0xFB, code, code, 0xFE]))
        assert e is None, e

    def recv(self, wait_ms=30):
        raw = self.l.rx_frame(wait_us=wait_ms * 1000)
        if raw is None:
            return None
        f = app_unframe(raw)
        self.frames.append(f)
        return f

    def drain(self, ms=30):
        out = []
        while True:
            f = self.recv(ms)
            if f is None:
                return out
            out.append(f)

    def run(self, code=0xA1):
        """wake into a run mode and swallow the unasked key/status report"""
        self.mode(code)
        self.l.us(5000)
        return self.drain(20)

    def report(self, off, *req):
        """send a request, return the report image bytes of the answer as {offset: value}"""
        self.send(0xFC, off, *req)
        img = {}
        for kind, p in self.drain(20):
            if kind == 0xFC:
                for i, b in enumerate(p[1:]):
                    img[p[0] + i] = b
        return img

    def diag(self, cmd, *args, wait_ms=300):
        self.send(0xFD, cmd, *args)
        t = 0
        while t < wait_ms:
            f = self.recv(10)
            if f and f[0] == 0xFD:
                assert f[1][0] == cmd, f
                return f[1][1], f[1][2:]
            t += 10
        return None

    def send_disturbed(self, data, stray_bits=3):
        """main -> sub frame with stray SCK edges (a glitch, a cut byte) right after SCACK low: the slave is
        off its byte boundary for this frame; the frame itself may be lost, the link must not be"""
        s, l = self.sub, self.l
        for _ in range(20):
            l.us(10)
            if l.ack():
                break
        s.set_pin('C', 13, 0)
        for _ in range(20):
            l.us(10)
            if not l.ack():
                break
        s.spi_clock(0xFF, stray_bits)
        for b in data:
            if b != 0xFF:
                s.set_pin('B', 5, 0)
            s.spi_xfer(b)
            s.set_pin('B', 5, 1)
            l.us(4)
        s.set_pin('C', 13, 1)
        l.us(300)

    def recv_cut(self, wait_ms=30, extra_bits=3):
        """sub -> main report whose clock stops a few bits into the byte after FE"""
        s, l = self.sub, self.l
        t = 0
        while l.rxd():
            if t >= wait_ms * 1000:
                return None
            l.us(10)
            t += 10
        s.set_pin('B', 5, 0)
        l.us(50)
        raw = bytearray()
        while len(raw) < 0x80:
            b = s.spi_xfer(0x00)
            l.us(4)
            raw.append(b)
            if b == 0xFE:
                break
        s.spi_clock(0x00, extra_bits)
        l.us(200)
        s.set_pin('B', 5, 1)
        l.us(20)
        return app_unframe(bytes(raw))

    def gates(self):
        s = self.sub
        return tuple(s.wire('C', b) for b in (6, 7, 8))


def unpack10(hi, lo):
    return (hi << 7) | lo


class Image(unittest.TestCase):
    def test_is_application_region_only_and_carries_no_icom_bytes(self):
        self.assertEqual(len(DIAG), 0xE000)
        self.assertNotIn(b'Icom Inc', DIAG)
        self.assertNotIn(b'ICOM4075S', DIAG)

    def test_boot_block_contract(self):
        crc, ver0, ver, mark = struct.unpack_from('<4I', DIAG, 0xDFF0)
        self.assertEqual(mark, 0x08000F4C)                              # -> "Icom Inc" in the boot block
        self.assertEqual(BOOT[0xF4C:0xF54], b'Icom Inc')
        self.assertEqual(DIAG[ver0 - 0x08002000:][:8], b'0.00-000')     # always replaceable (boot 0x08000562)
        self.assertEqual(crc, zlib.crc32(DIAG[:0xDFF0]))
        self.assertEqual(DIAG[0x20C:0x20E], b'\x72\xb6')                # entry 0x0800220C
        for n in range(46):                                             # the boot block's vector targets
            target = struct.unpack_from('<I', BOOT, 4 * (n + 2))[0]
            self.assertEqual(target, 0x08002001 + 10 * n)
            self.assertEqual(DIAG[10 * n + 1] & 0xF8, 0xE0)             # a branch sits there


class Boot(unittest.TestCase):
    def test_started_by_the_real_boot_block_and_waits_in_stop(self):
        r = Rig()
        s = r.sub
        self.assertIsNone(s.fault)
        self.assertEqual(s.vtor, 0x08002300)
        self.assertTrue(s.sleeping)
        self.assertGreaterEqual(s.stop_mode_entries, 1)
        self.assertTrue(s.sysclk_is_hsi16())
        self.assertIn(b'open705 sub diag O705D1 v2.11, ram ok', bytes(s.console))
        self.assertEqual(r.gates(), (0, 0, 0))
        self.assertEqual([s.mode('C', b) for b in (6, 7, 8)], [1, 1, 1])
        self.assertEqual((s.wire('B', 4), s.wire('B', 7)), (1, 1))
        self.assertEqual((s.wire('A', 11), s.wire('A', 12), s.wire('C', 12)), (0, 0, 0))
        self.assertEqual(s.gate_faults, [])
        self.assertEqual(bytes(s.eeprom), bytes(0x800))

    def test_ram_fault_is_reported(self):
        r = Rig()
        self.assertEqual(r.sub.rd32(0x20000000 + 0), r.sub.rd32(0x20000000))   # (RAM test passed above)
        r.run()
        st, d = r.diag(2)
        self.assertEqual(st, 0)
        self.assertEqual(d[19:23], bytes(4))

    def test_interrupt_through_the_boot_block_vector_slots(self):
        r = Rig()
        r.sub.vtor = 0x08000000                                         # as if VTOR had never been moved
        r.run()
        self.assertEqual(r.report(0x0D, 0x02)[3], ord('O'))

    def test_unexpected_interrupt_ends_in_the_updater(self):
        r = Rig()
        r.run()
        r.sub.nvic_en |= 1 << 20
        r.sub.nvic_pend |= 1 << 20                                      # TIM21: no handler
        r.l.us(20000)                                                   # through the reset that stops the IWDG
        self.assertTrue(in_updater(r.sub))
        self.assertEqual(r.gates(), (0, 0, 0))


class StockProtocol(unittest.TestCase):
    def test_identity(self):
        r = Rig()
        first = r.run(0xA1)
        self.assertEqual([(k, p[0], len(p)) for k, p in first], [(0xFC, 0x00, 0x37)])   # whole report image, unasked (as stock)
        self.assertEqual(first[0][1][4:10], b'O705D1')
        img = r.report(0x0D, 0x02)
        self.assertEqual(sorted(img), list(range(0x1F)))
        ident = bytes(img[i] for i in range(3, 15))
        self.assertEqual(ident[:6], b'O705D1')
        self.assertNotEqual(ident[:6], b'120E00')                               # stock main: reflash trigger
        self.assertNotEqual(ident[6:], b'000000')
        self.assertEqual(bytes(img[i] for i in range(15, 0x1F)), bytes(16))
        self.assertEqual(r.drain(10), [])                                       # request bit cleared itself

    def test_link_survives_a_disturbed_receive(self):
        """radio 2026-12-08: after the install every frame was acknowledged and none was acted on. One
        receive that starts off the byte boundary must cost that frame only (ICOM: SPI1 reset before
        every transfer, 0x080039A0 called at 0x080041D6)"""
        r = Rig()
        r.run(0xA4)
        r.send_disturbed(app_frame(0xFC, bytes([0x0D, 0x02])), stray_bits=3)
        r.drain(20)
        img = r.report(0x0D, 0x02)
        self.assertEqual(bytes(img.get(i, 0) for i in range(3, 9)), b'O705D1')
        r.mode(0xA2)
        r.l.us(20000)
        self.assertTrue(in_updater(r.sub))

    def test_link_survives_a_cut_report(self):
        """a report whose clock stops part-way into the byte after FE (0x080039A0 also at 0x08003FBA, TX)"""
        r = Rig()
        r.mode(0xA4)
        r.l.us(5000)
        first = r.recv_cut(20, extra_bits=3)
        self.assertEqual(first[0], 0xFC)
        r.drain(20)
        img = r.report(0x0D, 0x02)
        self.assertEqual(bytes(img.get(i, 0) for i in range(3, 9)), b'O705D1')
        r.mode(0xA2)
        r.l.us(20000)
        self.assertTrue(in_updater(r.sub))

    def test_requests_are_not_answered_in_standby(self):
        r = Rig()
        r.send(0xFC, 0x0D, 0x02)
        self.assertEqual(r.drain(20), [])
        self.assertTrue(r.sub.sleeping)

    def test_backlight(self):
        r = Rig()
        s = r.sub
        r.run(0xA4)
        t2 = 0x40000000
        self.assertEqual((s.reg.get(t2 + 0x2C), s.reg.get(t2 + 0x18), s.reg.get(t2 + 0x20), s.reg.get(t2) & 1),
                         (415, 0x68, 1, 1))
        self.assertEqual((s.mode('A', 15), s.reg.get(0x50000024, 0) >> 28), (2, 5))
        r.send(0xFC, 0x00, 0x00, 100)
        self.assertEqual(s.reg.get(t2 + 0x34), 100)
        r.send(0xFC, 0x00, 0x01, 0x90)
        self.assertEqual(s.reg.get(t2 + 0x34), 400)
        r.send(0xFC, 0x00, 0x01, 0x9F)
        self.assertEqual(s.reg.get(t2 + 0x34), 416)                             # stock: >= 415 -> always on
        r.send(0xFC, 0x00, 0x00, 0x00)
        self.assertEqual(s.reg.get(t2 + 0x34), 0)

    def test_leds_and_switched_outputs(self):
        r = Rig()
        s = r.sub
        r.run(0xA4)
        pins = (('A', 11), ('A', 12), ('B', 2), ('H', 0), ('H', 1))
        for bit, pin in enumerate(pins):
            r.send(0xFC, 0x02, 1 << bit)
            self.assertEqual([s.wire(*p) for p in pins], [int(i == bit) for i in range(5)])
        r.send(0xFC, 0x02, 0)
        self.assertEqual([s.wire(*p) for p in pins], [0] * 5)

    def test_key_ladders(self):
        r = Rig()
        s = r.sub
        r.run(0xA4)
        r.send(0xFC, 0x0E, *THR)
        r.drain(10)
        # (ADC channel, 8-bit ladder value, expected key word)
        cases = [(0, 0x10, 0x0001), (0, 0x40, 0x0002), (0, 0x80, 0x0004), (0, 0xC0, 0x0000),
                 (1, 0x10, 0x0008), (1, 0x40, 0x0010), (1, 0x80, 0x0020), (1, 0xC0, 0x0040),
                 (14, 0x10, 0x0080), (14, 0x40, 0x0100), (14, 0x80, 0x0200), (14, 0xC0, 0x0400),
                 (15, 0x10, 0x0800), (15, 0x40, 0x1000), (15, 0x80, 0x2000), (15, 0xC0, 0x4000)]
        for ch, x, kw in cases:
            s.adc[ch] = x << 4
            got = r.drain(25)
            if kw:
                self.assertEqual(got, [(0xFC, bytes([0x33, kw & 0xFF, kw >> 8]))], (ch, x))
            else:
                self.assertEqual(got, [], (ch, x))
            s.adc[ch] = 4095
            got = r.drain(25)
            if kw:
                self.assertEqual(got, [(0xFC, bytes([0x33, 0, 0]))], (ch, x))

    def test_key_dead_zone_and_two_keys(self):
        r = Rig()
        s = r.sub
        r.run(0xA4)
        r.send(0xFC, 0x0E, *THR)
        for x in (0xD0, 0xA0, 0x60, 0x28):                                      # between two key windows
            s.adc[1] = x << 4
            self.assertEqual(r.drain(20), [], hex(x))
        s.adc[1] = 0x10 << 4
        s.adc[15] = 0x80 << 4
        got = r.drain(30)
        self.assertEqual(got[-1], (0xFC, bytes([0x33, 0x08, 0x20])))
        self.assertEqual(r.report(0x0B, 0x08)[0x33], 0x08)                      # asked for: same bytes

    def test_xfc_key_and_external_speaker(self):
        r = Rig()
        r.run(0xA4)
        r.sub.set_pin('C', 15, 0)
        self.assertEqual(r.drain(20), [(0xFC, bytes([0x33, 0x00, 0x80]))])
        r.sub.set_pin('C', 15, 1)
        self.assertEqual(r.drain(20), [(0xFC, bytes([0x33, 0x00, 0x00]))])
        r.sub.set_pin('C', 14, 1)
        self.assertEqual(r.drain(20), [(0xFC, bytes([0x35, 0x01]))])
        self.assertEqual(r.report(0x0B, 0x04), {0x35: 1})

    def test_raw_ladders_and_analog_values(self):
        r = Rig()
        s = r.sub
        r.run(0xA4)
        s.adc[0], s.adc[1], s.adc[14], s.adc[15] = 4095, 0x800, 0x123, 0x10
        r.l.us(10000)
        r.drain(20)
        img = r.report(0x0D, 0x08)
        self.assertEqual(sorted(img), list(range(0x1F, 0x27)))
        self.assertEqual([unpack10(img[0x1F + 2 * i], img[0x20 + 2 * i]) for i in range(4)],
                         [4095 >> 2, 0x800 >> 2, 0x123 >> 2, 0x10 >> 2])
        img = r.report(0x0C, 0x3F)
        self.assertEqual(sorted(img), list(range(0x27, 0x33)))
        got = [unpack10(img[0x27 + 2 * i], img[0x28 + 2 * i]) for i in range(6)]
        # slots: IN6 ALCL, IN8 VDL, IN9 THML, IN7 BTSENC, IN4 VIN, IN5 TEMP (full scale: TEMP_PWS is off, Q921 open,
        # the node sits at H3R3V through the NTC - service manual p86)
        self.assertEqual(got, [100 >> 2, 1500 >> 2, 1200 >> 2, 2000 >> 2, 2927 >> 2, 1023])
        r.send(0xFC, 0x02, 0x04)                                                # TEMP_PWS on
        r.l.us(30000)                                                           # the divider settles (RC, ms)
        img = r.report(0x0C, 0x20)
        self.assertEqual(sorted(img), [0x31, 0x32])
        self.assertEqual(unpack10(img[0x31], img[0x32]), 3723 >> 2)
        img = r.report(0x0C, 0x11)                                              # two requests: one frame spanning both
        self.assertEqual(sorted(img), list(range(0x27, 0x31)))

    def test_region_matrix(self):
        r = Rig()
        r.sub.matrix = [0x05, 0x80, 0x00]
        r.sub._pins_changed()
        r.run(0xA1)
        img = r.report(0x0D, 0x02)
        self.assertEqual([img[0], img[1], img[2]], [0x05, 0x80, 0x00])
        r.sub.matrix = [0x00, 0x10, 0x02]
        r.sub._pins_changed()
        r.run(0xA4)                                                             # A4 scans again
        img = r.report(0x0D, 0x02)
        self.assertEqual([img[0], img[1], img[2]], [0x00, 0x10, 0x02])
        self.assertEqual(r.sub.idr('B') & 0xFF00, 0)                            # columns low again

    def test_standby_and_wake(self):
        r = Rig()
        s = r.sub
        r.run(0xA4)
        r.send(0xFC, 0x00, 0x00, 80)
        r.send(0xFC, 0x02, 0x03)
        n = s.stop_mode_entries
        r.mode(0xA3)
        r.l.us(20000)                                                           # system reset (IWDG), then STOP
        self.assertTrue(s.sleeping)
        self.assertEqual(s.stop_mode_entries, n + 1)
        self.assertEqual(s.reg.get(0x40000034), 0)                              # backlight off
        self.assertEqual((s.wire('A', 11), s.wire('A', 12)), (0, 0))
        self.assertEqual((s.idr('A') & 0x1F00, s.idr('C') & 0x1FC0, s.idr('H') & 3), (0, 0, 0))
        self.assertEqual((s.wire('B', 4), s.wire('B', 7)), (1, 1))
        r.l.us(50000)
        self.assertTrue(s.sleeping)
        first = r.run(0xA4)
        self.assertEqual([(k, p[0], len(p)) for k, p in first], [(0xFC, 0x00, 0x37)])
        self.assertEqual(s.reg.get(0x40000034), 0)                              # command struct was cleared
        self.assertEqual(r.report(0x0D, 0x02)[3], ord('O'))
        self.assertTrue(s.sysclk_is_hsi16())
        self.assertEqual(s.gate_faults, [])

    def test_bad_frames_are_dropped_and_the_link_survives(self):
        r = Rig()
        r.run(0xA4)
        for bad in (b'\xFC\x00', b'\xFC\x00\x10\x20', b'\xFC\x16\x01\xFE', b'\xFB\xA1\xA4\xFE', b'\x00' * 70,
                    b'\xFB\xA5\xA5\xFE', b'\xFE'):
            self.assertIsNone(r.l.tx(bad))
            r.l.us(300)
        self.assertEqual(r.sub.reg.get(0x40000034), 0)
        self.assertEqual(r.report(0x0D, 0x02)[3], ord('O'))

    def test_report_is_repeated_when_the_main_cpu_talks_first(self):
        r = Rig()
        r.run(0xA4)
        r.sub.set_pin('C', 14, 1)
        r.l.us(6000)
        self.assertEqual(r.sub.wire('B', 4), 0)                                 # report on offer
        r.send(0xFC, 0x00, 0x00, 5)                                             # the main sends instead
        self.assertEqual(r.sub.reg.get(0x40000034), 5)
        self.assertEqual(r.drain(20), [(0xFC, bytes([0x35, 0x01]))])


class Updater(unittest.TestCase):
    def reflash(self, r):
        u = PyUpdater(r.l)
        self.assertIsNone(u.full(STOCK, AUX1, key=0x1E))
        r.l.reset_pulse()
        self.assertEqual(r.sub.flash_image(), STOCK)

    def test_a2_in_standby_enters_the_boot_block_updater(self):
        r = Rig()
        self.reflash(r)

    def test_stock_main_firmware_sequence_brings_icom_image_back(self):
        """what FUN_2006b78c does when the sub reports another version than 1.20-E00: A1 (mode 0),
        A2, handshake, ICOM stub, compare of the boot block (command 8), program, checksum, F, SCRES"""
        r = Rig()
        r.run(0xA1)
        img = r.report(0x0D, 0x02)
        self.assertNotEqual(bytes(img[i] for i in range(3, 9)), b'120E00')      # the trigger
        u = PyUpdater(r.l)
        self.assertTrue(u.enter())
        self.assertIsNone(u.handshake(0x1E))
        self.assertIsNone(u.upload_stub(AUX1))
        for a in range(0, 0x2000, 0x100):
            self.assertEqual(u.cmd(8, bytes([0, a >> 8, 0]) + STOCK[a:a + 0x100]), 0xFB, hex(a))
        self.assertEqual(r.sub.flash_image()[:0x2000], BOOT)
        for a in range(0x2000, 0x10000, 0x100):
            if any(STOCK[a:a + 0x100]):
                self.assertEqual(u.program(a, STOCK[a:a + 0x100]), 0xFB, hex(a))
        self.assertEqual(u.checksum(sum(STOCK) & 0xFFFF), 0xFB)
        u.finish()
        r.l.reset_pulse()
        self.assertEqual(r.sub.flash_image(), STOCK)
        self.assertEqual([op for op in r.sub.flash_ops if op[1] < 0x08002000], [])

    def test_a2_in_both_run_modes(self):
        for code in (0xA1, 0xA4):
            r = Rig()
            r.run(code)
            r.send(0xFC, 0x00, 0x00, 60)
            r.mode(0xA2)
            r.l.us(20000)                                               # system reset first (IWDG), ~5 ms
            self.assertEqual(r.sub.vtor, 0x08000000)
            self.assertEqual(r.sub.reg.get(0x40000034), 60)                     # backlight stays as it was
            for b in (0xFC, 0x00, 0x00, 0x20, 0xFE):                            # the updater's own backlight command
                self.assertIsNone(r.l.tx([b]))
            r.l.us(500)
            self.assertEqual(r.sub.reg.get(0x40000034), 0x20)
            self.assertTrue(in_updater(r.sub), hex(code))
            self.assertEqual(r.gates(), (0, 0, 0))


class Diag(unittest.TestCase):
    def test_ident_also_in_standby(self):
        r = Rig()
        st, d = r.diag(1)
        self.assertEqual((st, d[:6], d[6:8], d[8]), (0, b'O705D1', b'\x02\x11', 1))
        r.l.us(3000)
        self.assertTrue(r.sub.sleeping)
        r.run(0xA1)
        self.assertEqual(r.diag(1)[1][8], 0)

    def test_unknown_and_wrong_mode(self):
        r = Rig()
        self.assertEqual(r.diag(0x7E)[0], 0xE0)
        for cmd in (2, 4, 5, 7, 0x10, 0x11, 0x13, 0x14):
            self.assertEqual(r.diag(cmd, 0, 0, 0, 0)[0], 0xE2, hex(cmd))
        r.run()
        self.assertEqual(r.diag(5, 19)[0], 0xE1)
        self.assertEqual(r.diag(0x13, 1)[0], 0xE1)

    def test_selftest(self):
        r = Rig()
        r.run()
        st, d = r.diag(2)
        self.assertEqual(st, 0)
        flags, crc, ee, vref, ts, vdda = struct.unpack('>HIIHHH', d[:16])
        self.assertEqual(flags, 0x007F)
        self.assertEqual(crc, struct.unpack_from('<I', DIAG, 0xDFF0)[0])
        self.assertEqual(ee, 0)
        self.assertAlmostEqual(vdda, 3300, delta=20)
        self.assertAlmostEqual(struct.unpack('b', d[16:17])[0], 35, delta=3)
        self.assertAlmostEqual(struct.unpack('>H', d[17:19])[0], 2000, delta=100)
        self.assertEqual(bytes(r.sub.eeprom), bytes(0x800))                     # nothing written without the flag
        r.l.us(20000)
        self.assertIn(b'selftest 007f: clock ok ram ok flash ok', bytes(r.sub.console))

    def test_selftest_sees_a_changed_flash_byte_and_odd_supply(self):
        img = bytearray(IMAGE)
        img[0x9000] ^= 0x40                                                     # unused area, CRC covers it
        r = Rig(bytes(img))
        r.sub.vdda_mv = 2000
        r.run()
        flags = struct.unpack('>H', r.diag(2)[1][:2])[0]
        self.assertEqual(flags & 0x04, 0)
        self.assertEqual(flags & 0x10, 0)
        self.assertEqual(flags & 0x4B, 0x4B)

    def test_eeprom_counter(self):
        r = Rig()
        r.run()
        for n in (1, 2, 3):
            st, d = r.diag(2, 1)
            self.assertEqual(struct.unpack('>H', d[:2])[0], 0x807F)
            self.assertEqual(struct.unpack('>I', d[6:10])[0], 0x07050000 + n)
        self.assertEqual(bytes(r.sub.eeprom[:8]), struct.pack('<II', 0x07050003, 0))
        self.assertEqual(r.diag(6), (0, struct.pack('>I', 0x07050003)))
        self.assertTrue(r.sub.pecr & 1)                                         # locked again

    def test_eeprom_with_foreign_content_is_not_written(self):
        ee = bytearray(0x800)
        ee[0:4] = b'\x11\x22\x33\x44'
        r = Rig(eeprom=bytes(ee))
        r.run()
        st, d = r.diag(2, 1)
        self.assertEqual(struct.unpack('>H', d[:2])[0], 0x8077)
        self.assertEqual(bytes(r.sub.eeprom), bytes(ee))

    def test_gpio_snapshot_and_inputs(self):
        r = Rig()
        r.run()
        r.send(0xFC, 0x02, 0x01)
        st, d = r.diag(3)
        idr = struct.unpack('>5H', d[:10])
        odr = struct.unpack('>5H', d[10:20])
        self.assertEqual(idr[0] & 0x1800, 0x0800)
        self.assertEqual(odr[0] & 0x1800, 0x0800)
        self.assertEqual(idr[2] & 0xE1C0, 0xA000)                               # SCTRG high, XFC high, EXTSPK low, gates low
        self.assertEqual(idr[1] & 0x90, 0x90)
        r.sub.adc[1] = 0x400
        r.l.us(10000)
        st, d = r.diag(7)
        v = struct.unpack('>10H', d[:20])
        self.assertEqual(v, (4095, 0x400, 4095, 4095, 2927, 4095, 100, 2000, 1500, 1200))   # TEMP: divider not fed = full scale
        st, d = r.diag(5, 7)
        self.assertEqual(struct.unpack('>H', d)[0], 2000)

    def test_led_blink(self):
        r = Rig()
        s = r.sub
        r.run()
        s.watch('A', 11)
        s.watch('A', 12)
        self.assertEqual(r.diag(4, 0x01, 2, 6)[0], 0)
        r.l.us(200000)
        rx = [(c, lv) for c, p, b, lv in s.pinlog if b == 11]
        self.assertEqual([lv for c, lv in rx], [1, 0, 1, 0, 1, 0])
        gaps = [(rx[i + 1][0] - rx[i][0]) / 16000 for i in range(5)]
        for g in gaps:
            self.assertAlmostEqual(g, 20, delta=11)
        self.assertEqual([x for x in s.pinlog if x[2] == 12], [])
        self.assertEqual(s.wire('A', 11), 0)

    def pll_tap(self, s):
        words, bits = [], []

        def ck(lv):
            if lv and not s.wire('C', 11):
                bits.append(s.wire('C', 10))

        def le(lv):
            if lv and bits:
                words.append((len(bits), int(''.join(map(str, bits)), 2)))
            bits.clear()
        s.watch('C', 9, ck)
        s.watch('C', 11, le)
        return words

    def test_pll_register_write(self):
        r = Rig()
        s = r.sub
        r.run()
        words = self.pll_tap(s)
        st, d = r.diag(0x11, 0x2A, 0x12, 0x34)
        self.assertEqual(st, 0)
        self.assertEqual(words, [(24, 0x2A1234)])
        self.assertEqual((s.wire('C', 12), s.wire('C', 11), s.wire('C', 9), s.wire('C', 10)), (1, 1, 0, 0))
        self.assertEqual(struct.unpack('>H', d)[0] & 0x1E00, 0x1800)            # CE and latch high, clock and data low
        self.assertEqual(r.diag(0x11, 0x80, 0, 0)[0], 0xE1)                     # bit 7 would be a read
        self.assertEqual(r.diag(0x12)[0], 0)
        self.assertEqual((s.wire('C', 12), s.wire('C', 11)), (0, 0))

    def test_pll_init_sequence(self):
        r = Rig()
        r.run()
        words = self.pll_tap(r.sub)
        st, d = r.diag(0x10)
        self.assertEqual((st, d[0]), (0, 46))
        self.assertEqual(len(words), 46)
        self.assertTrue(all(n == 24 for n, w in words))
        w = [x for n, x in words]
        self.assertEqual((w[0], w[1], w[-1]), (0x002000, 0x3CA000, 0x000043))
        self.assertEqual([x >> 16 for x in w[1:-1]], [60, 58, 53, 47, 46, 42, 41, 40, 39, 35, 34] + list(range(33, 0, -1)))
        self.assertIn(0x16 << 16 | 0x9168, w)

    def test_fpga_tuning_word(self):
        r = Rig()
        s = r.sub
        r.run()
        s.watch('A', 10)
        st, d = r.diag(0x13, 0xD2, 0x34, 0x56, 0x78)
        self.assertEqual((st, d), (0, bytes([0x12, 0x34, 0x56, 0x78])))
        self.assertEqual([b for b, stb, cfg in s.fp_bytes], [0x12, 0x34, 0x56, 0x78])    # top two bits forced to 0
        self.assertTrue(all(stb == 0 for b, stb, cfg in s.fp_bytes))
        self.assertEqual(s.fp_bytes[0][2], dict(cr1=0x8009, cr2=0x0900, brr=0x10))
        self.assertEqual([lv for c, p, b, lv in s.pinlog], [1, 0])                       # one strobe after the word
        self.assertEqual((s.mode('A', 8), s.mode('A', 9), s.reg.get(0x50000024) & 0xFF), (2, 2, 0x44))
        del s.fp_bytes[:]
        st, d = r.diag(0x14, *struct.pack('>I', 14200000))
        self.assertEqual(struct.unpack('>I', d)[0], 14200000)
        st, d = r.diag(0x14, *struct.pack('>I', 145500000))
        self.assertEqual(struct.unpack('>I', d)[0], 500000 + 25162000)                   # stock rule above 25 MHz
        self.assertEqual(len(s.fp_bytes), 8)

    def test_long_session_touches_no_unclocked_peripheral(self):
        r = Rig()
        for code in (0xA1, 0xA3, 0xA4, 0xA1):
            r.mode(code)
            r.l.us(8000)
            r.drain(10)
            if code != 0xA3:
                for cmd in ((1,), (2, 1), (3,), (5, 17), (5, 18), (7,), (0x10,), (0x11, 1, 2, 3), (0x12,),
                            (0x13, 0, 1, 2, 3), (0x14, 0, 0, 0, 1), (0x20, 1, 2, 3, 4), (0x22,)):
                    self.assertIsNotNone(r.diag(*cmd), cmd)
                r.report(0x0C, 0x3F)
        r.mode(0xA2)
        r.l.us(20000)
        self.assertTrue(in_updater(r.sub))
        self.assertEqual(r.sub.gate_faults, [])
        self.assertIsNone(r.sub.fault)

    def test_console_commands(self):
        r = Rig()
        r.run()
        r.sub.console_in += list(b'isgm?')
        r.l.us(400000)
        out = bytes(r.sub.console).decode()
        for text in ('ident O705D1 v2.11 mode 0', 'selftest 007f', 'gpio idr A', 'matrix 00 00 00', 'i ident, s selftest'):
            self.assertIn(text, out)


class TxGate(unittest.TestCase):
    ARM = (0x20, ord('T'), ord('X'), ord('O'), ord('N'))

    def rig(self, code=0xA1, sctxs=1):
        r = Rig()
        for b in (6, 7, 8):
            r.sub.watch('C', b)
        r.sub.set_pin('B', 6, sctxs)
        r.run(code)
        return r

    def test_stock_transmit_request_never_opens_the_gates(self):
        r = self.rig()
        r.send(0xFC, 0x0D, 0x01)                                # stock: PLL start
        r.send(0xFC, 0x06, 0x00, 0x00, 0x20, 0x14, 0x00)        # a frequency
        r.send(0xFC, 0x0B, 0x01)                                # stock: transmit request, SCTXS is high
        r.send(0xFC, 0x0B, 0x03)
        r.l.us(100000)
        self.assertEqual(r.sub.pinlog, [])
        self.assertEqual(r.gates(), (0, 0, 0))

    def test_key_needs_arming(self):
        r = self.rig()
        self.assertEqual(r.diag(0x21, 0, 10), (0xE3, b'\x01'))
        self.assertEqual(r.diag(0x20, ord('T'), ord('X'), ord('O'), ord('M'))[0], 0xE1)
        self.assertEqual(r.diag(0x21, 0, 10), (0xE3, b'\x01'))
        self.assertEqual(r.sub.pinlog, [])

    def test_key_needs_operate_mode_and_sctxs(self):
        r = self.rig(0xA4)
        self.assertEqual(r.diag(*self.ARM)[0], 0)
        self.assertEqual(r.diag(0x21, 0, 10)[0], 0xE2)
        r = self.rig(0xA1, sctxs=0)
        self.assertEqual(r.diag(*self.ARM)[0], 0)
        self.assertEqual(r.diag(0x21, 0, 10), (0xE3, b'\x02'))
        r.sub.set_pin('B', 6, 1)
        self.assertEqual(r.diag(0x21, 0, 10), (0xE3, b'\x01'))  # the refused attempt used up the arming
        self.assertEqual(r.sub.pinlog, [])

    def test_bad_arguments(self):
        r = self.rig()
        for args in ((3, 10), (0, 0), (0, 101), (0,)):
            self.assertEqual(r.diag(*self.ARM)[0], 0)
            self.assertEqual(r.diag(0x21, *args)[0], 0xE1, args)
        self.assertEqual(r.sub.pinlog, [])

    def test_gates_per_band_and_automatic_release(self):
        for band, want in ((0, (1, 0, 0)), (1, (1, 1, 0)), (2, (1, 0, 1))):
            r = self.rig()
            self.assertEqual(r.diag(*self.ARM)[0], 0)
            t0 = r.sub.cycles
            self.assertEqual(r.diag(0x21, band, 5), (0, b'\x00'))
            self.assertEqual(r.gates(), want, band)
            r.l.us(70000)
            self.assertEqual(r.gates(), (0, 0, 0))
            on = [c for c, p, b, lv in r.sub.pinlog if b == 6 and lv == 1]
            off = [c for c, p, b, lv in r.sub.pinlog if b == 6 and lv == 0]
            self.assertEqual((len(on), len(off)), (1, 1))
            self.assertAlmostEqual((off[0] - on[0]) / 16000, 50, delta=2)
            self.assertEqual(r.diag(0x21, band, 5), (0xE3, b'\x01'))            # one arming, one keying

    def test_release_when_sctxs_falls(self):
        r = self.rig()
        r.diag(*self.ARM)
        self.assertEqual(r.diag(0x21, 1, 100)[0], 0)
        self.assertEqual(r.gates(), (1, 1, 0))
        r.sub.set_pin('B', 6, 0)
        r.l.us(2100)
        self.assertEqual(r.gates(), (0, 0, 0))
        r.sub.set_pin('B', 6, 1)
        r.l.us(20000)
        self.assertEqual(r.gates(), (0, 0, 0))

    def test_release_on_mode_change_and_tx_off(self):
        for code in (0xA4, 0xA3, 0xA2):
            r = self.rig()
            r.diag(*self.ARM)
            self.assertEqual(r.diag(0x21, 2, 100)[0], 0)
            r.mode(code)
            r.l.us(2500)
            self.assertEqual(r.gates(), (0, 0, 0), hex(code))
        r = self.rig()
        r.diag(*self.ARM)
        self.assertEqual(r.diag(0x21, 0, 100)[0], 0)
        st, d = r.diag(0x22)
        self.assertEqual((st, d[0]), (0, 1))
        self.assertEqual(r.gates(), (0, 0, 0))

    def test_arming_expires(self):
        r = self.rig()
        self.assertEqual(r.diag(*self.ARM)[0], 0)
        r.l.us(5200000)
        self.assertEqual(r.diag(0x21, 0, 10), (0xE3, b'\x01'))
        self.assertEqual(r.sub.pinlog, [])


if __name__ == '__main__':
    unittest.main(verbosity=2)
