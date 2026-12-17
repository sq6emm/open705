"""Whole update cycles with the C module on the emulated main CPU: stock -> open diagnostic
firmware -> stock, interrupted updates and recovery through the boot block alone, error codes
for every handshake step, read-back verification."""
import random, struct, unittest
from common import *
from test_subprog import E, OSTUB, APP, DAT
from test_diagfw import Rig, IMAGE, DIAG
from rza1 import Main


def boots_application(sub):
    sub.run(8000000)
    return sub.fault is None and sub.pc >= 0x08002000 and sub.vtor != 0


class Cycle(unittest.TestCase):
    def test_stock_to_diag_to_stock_byte_for_byte(self):
        sub, m = mkmain(STOCK, quantum=100)
        # 1. ICOM application running -> open diagnostic firmware, open stub
        ret, _, r = m.update(DIAG, OSTUB, boot_ref=BOOT)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), IMAGE)
        self.assertEqual(sub.flash_image()[:0x2000], BOOT)
        self.assertEqual((r['boot_matches_ref'], r['boot_crc_before'] == r['boot_crc_after']), (1, True))
        self.assertTrue(boots_application(sub))
        self.assertIn(b'open705 sub diag O705D1', bytes(sub.console))
        # the diagnostic firmware answers the identity request under the real boot block
        l = HostLink(sub)
        rig = Rig.__new__(Rig)
        rig.sub, rig.l, rig.frames = sub, l, []
        first = rig.run(0xA1)
        self.assertEqual(first[0][1][4:10], b'O705D1')
        rig.mode(0xA3)
        l.us(5000)
        # 2. back to ICOM's application, taken from the user's .dat, with ICOM's own stub
        m2 = Main(sub, m.get(0x20000000, 0x4000))
        ret, aux1, aux2 = m2.extract(DAT)
        self.assertEqual(ret, 0)
        ret, _, r = m2.update(aux2[0x2000:], aux1, stub_kind=1, boot_ref=aux2[:0x2000])
        self.assertEqual(ret, 0, m2.lines)
        self.assertEqual(sub.flash_image(), STOCK)
        self.assertTrue(boots_application(sub))
        self.assertEqual((m.faults, m2.faults), ([], []))
        self.assertIsNone(sub.fault)

    def test_diag_to_stock_with_open_stub(self):
        sub, m = mkmain(IMAGE, quantum=100)
        ret, _, r = m.update(APP, OSTUB, boot_ref=BOOT)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), STOCK)
        self.assertEqual(r['verified'], 224)


class Interrupted(unittest.TestCase):
    """power cut of the sub CPU at every point of an update: the flash content at that moment
    is all that survives; the boot block must then offer its updater (or start a complete image)"""

    @classmethod
    def setUpClass(cls):
        # 150 us per flash operation: longer than the longest poll step of the main CPU, so the
        # hook below sees the flash after every single erase / word program
        sub, m = mkmain(STOCK, quantum=100, tprog_ns=150000)
        cls.snaps, seen = [], [0, -1]
        cls.max_ops_per_tick = 0
        rnd = random.Random(705)

        def tick(mm):
            n = len(sub.flash_ops)
            if n == seen[0]:
                return
            cls.max_ops_per_tick = max(cls.max_ops_per_tick, n - seen[0])
            seen[0] = n
            kind, addr = sub.flash_ops[-1]
            a = addr & 0xFFFF
            new_block = kind == 'prog' and (a & ~0xFF) != seen[1]
            if kind == 'prog':
                seen[1] = a & ~0xFF
            if kind == 'erase' or new_block or a >= 0xFF00 or rnd.random() < 0.02:
                cls.snaps.append((n, kind, a, sub.flash_image()))
        m.on_tick = tick
        cls.ret = m.update(DIAG, OSTUB)[0]
        cls.final = sub.flash_image()

    def test_update_itself_succeeded(self):
        self.assertEqual(self.ret, 0)
        self.assertEqual(self.final, IMAGE)

    def test_cut_points_cover_every_block_and_every_erased_page(self):
        erased = {a & ~0x7F for n, k, a, img in self.snaps if k == 'erase'}
        blocks = {a & ~0xFF for n, k, a, img in self.snaps if k == 'prog'}
        self.assertEqual(erased, {a for a in range(0x2000, 0x10000, 0x80) if any(STOCK[a:a + 0x80])})
        self.assertEqual(blocks, {a for a in range(0x2000, 0x10000, 0x100) if any(DIAG[a - 0x2000:a - 0x1F00])})
        self.assertEqual(self.max_ops_per_tick, 1)
        self.assertGreater(len(self.snaps), 200)

    def test_boot_block_never_changes_and_no_half_image_is_ever_startable(self):
        for n, kind, a, img in self.snaps:
            self.assertEqual(img[:0x2000], BOOT, (n, kind, hex(a)))
            if any(img[0xFFFC:0x10000]):
                self.assertIn(img, (STOCK, IMAGE), (n, kind, hex(a)))

    def test_after_every_cut_the_boot_block_updater_answers(self):
        checked = 0
        for n, kind, a, img in self.snaps:
            if any(img[0xFFFC:0x10000]):
                continue
            sub = SubMcu(img)
            sub.run(3000000)
            self.assertTrue(in_updater(sub), (n, kind, hex(a)))
            checked += 1
        self.assertGreater(checked, 200)

    def test_full_recovery_from_sampled_cuts(self):
        rnd = random.Random(1)
        cuts = [s for s in self.snaps if not any(s[3][0xFFFC:])]
        for n, kind, a, img in [cuts[0], rnd.choice(cuts), cuts[-1]]:
            sub, m = mkmain(img)
            self.assertEqual(m.update(DIAG, OSTUB)[0], 0, (n, m.lines))
            self.assertEqual(sub.flash_image(), IMAGE)

    def test_half_programmed_marker_word(self):
        """0x0800FFFC is the last word written; a cut inside that write leaves a subset of its bits"""
        bits = [b for b in range(32) if 0x08000F4C >> b & 1]
        for mask in range(1 << len(bits)):
            v = sum(1 << b for i, b in enumerate(bits) if mask >> i & 1)
            img = bytearray(IMAGE)
            img[0xFFFC:0x10000] = struct.pack('<I', v)
            sub = SubMcu(bytes(img))
            sub.run(3000000)
            self.assertIsNone(sub.fault, hex(v))
            if v in (0x08000F4C, 0x00000F4C):                   # both read "Icom Inc"; the image is complete then
                self.assertGreaterEqual(sub.pc, 0x08002000, hex(v))
            else:
                self.assertTrue(in_updater(sub), hex(v))


class MainCpuDies(unittest.TestCase):
    def test_main_stops_mid_update_then_a_new_run_recovers(self):
        for at in (40, 700, 9000):                            # in the handshake, in the stub upload, in the block loop
            sub, m = mkmain(STOCK, quantum=100)
            m.kill_at = lambda mm, at=at: mm.tx_bytes >= at
            m.update(DIAG, OSTUB)
            self.assertTrue(m.killed)
            self.assertEqual(sub.flash_image()[:0x2000], BOOT)
            m2 = Main(sub, m.get(0x20000000, 0x4000))           # the main CPU starts again; the sub was never reset
            ret, _, r = m2.update(DIAG, OSTUB)
            self.assertEqual(ret, 0, (at, m2.lines))
            self.assertEqual(sub.flash_image(), IMAGE)


class Handshake(unittest.TestCase):
    def run_with_answer_changed(self, index, image=STOCK):
        sub, m = mkmain(image, quantum=100)
        st = {'n': None}

        def hook(b):
            if st['n'] is None:
                if b == 0x55:
                    st['n'] = 0
                return b
            st['n'] += 1
            return b ^ 0x01 if st['n'] == index else b
        m.rx_hook = hook
        ret = m.update(DIAG, OSTUB, flags=2 | 8)[0]
        return ret, sub, m

    def test_every_step_has_its_own_error_and_the_application_survives(self):
        for index, name in ((1, 'SYNC'), (2, 'SYNC55'), (3, 'KEY'), (4, 'VERSION'), (5, 'LENGTH'), (6, 'LENGTH')):
            ret, sub, m = self.run_with_answer_changed(index)
            self.assertEqual(ret, E[name], (index, m.lines))
            self.assertEqual(sub.flash_image(), STOCK, name)

    def test_no_acknowledge_after_the_stub(self):
        ret, sub, m = self.run_with_answer_changed(7)
        self.assertEqual(ret, E['UPLOAD'])
        self.assertEqual(sub.flash_image(), blank_app())        # erased by the boot block: updater on next reset

    def test_wrong_key_then_automatic_reset_and_retry(self):
        sub, m = mkmain(STOCK, quantum=100)
        self.assertEqual(m.update(DIAG, OSTUB, key=0x28, flags=8)[0], E['KEY'])
        self.assertEqual(sub.flash_image(), STOCK)
        n = m.scres_pulses
        self.assertEqual(m.update(DIAG, OSTUB)[0], 0, m.lines)  # the boot block hung: one SCRES pulse, then normal
        self.assertEqual(m.scres_pulses - n, 2)
        self.assertIn('subprog: no answer, SCRES pulse and second attempt', m.lines)
        self.assertEqual(sub.flash_image(), IMAGE)

    def test_announced_length_is_what_the_boot_block_waits_for(self):
        """the boot block has no length check of its own (0x080006D4): the module refuses > 0x5F8"""
        sub, m = mkmain(STOCK)
        self.assertEqual(m.update(DIAG, OSTUB + bytes(0x5F9 - len(OSTUB)))[0], E['STUBSIZE'])
        self.assertEqual(m.tx_bytes, 0)


class Verify(unittest.TestCase):
    def test_block_that_does_not_stick_is_retried_by_the_stub(self):
        sub, m = mkmain(blank_app())
        st = {'done': False}

        def tick(mm):
            if not st['done'] and sub.flash[0x4000:0x4004] != bytes(4):
                sub.flash[0x4000:0x4004] = bytes(4)             # the word reads back erased once
                sub.uc.mem_write(0x08004000, bytes(4))
                st['done'] = True
        m.on_tick = tick
        ret, _, r = m.update(APP, OSTUB)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(r['retries'], 1)
        self.assertEqual(sub.flash_image(), STOCK)

    def test_readback_catches_a_bit_that_changed_after_programming(self):
        sub, m = mkmain(blank_app())
        st = {'done': False}

        def tick(mm):
            if not st['done'] and any(l.startswith('subprog: programmed up to f000') for l in mm.lines):
                sub.flash[0x5123] ^= 0x04
                sub.uc.mem_write(0x08005123, bytes([sub.flash[0x5123]]))
                st['done'] = True
        m.on_tick = tick
        ret, _, r = m.update(APP, OSTUB)
        self.assertEqual(ret, E['VERIFY'], m.lines)
        self.assertEqual(r['fail_addr'], 0x5100)
        self.assertFalse(any(sub.flash_image()[0xFFFC:]))       # the marker block was not written: not startable
        self.assertEqual(sub.flash_image()[:0x2000], BOOT)
        self.assertEqual(m.scres_pulses, 0)                     # and no reset into a bad image

    def test_boot_block_differing_from_reference_is_reported_not_touched(self):
        sub, m = mkmain(blank_app())
        ref = bytearray(BOOT); ref[0x100] ^= 1
        ret, _, r = m.update(APP, OSTUB, boot_ref=bytes(ref))
        self.assertEqual((ret, r['boot_matches_ref']), (0, 0))
        self.assertEqual(sub.flash_image(), STOCK)


if __name__ == '__main__':
    unittest.main(verbosity=2)
