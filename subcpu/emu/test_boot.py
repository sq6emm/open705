"""The REAL ICOM boot block + REAL aux1 stub, driven by the Python reference implementation."""
import unittest
from common import *


class BootBlock(unittest.TestCase):
    def test_valid_application_is_started_at_0800220c(self):
        sub, l = mk()
        seen = sub.run_until(lambda: 0x08002000 <= sub.pc < 0x08005000, 5_000_000)
        self.assertTrue(seen, hex(sub.pc))
        self.assertEqual(sub.vtor, 0x08000000)
        self.assertTrue(sub.sysclk_is_hsi16())

    def test_erased_application_enters_updater_and_answers_magic(self):
        sub, l = mk(blank_app())
        sub.run(5_000_000)
        self.assertLess(sub.pc, 0x08002000)
        self.assertEqual(sub.spi_cr1 & 0xFFBF, 0x283)
        u = PyUpdater(l)
        self.assertTrue(u.enter(send_a2=False))

    def test_handshake_and_wrong_key(self):
        sub, l = mk(blank_app())
        u = PyUpdater(l)
        self.assertTrue(u.enter(send_a2=False))
        self.assertEqual(u.handshake(0x28), 'key')            # MSK TRAIN key on a CTCSS AGC boot block
        self.assertEqual(l.log[-1], ('rx', 0xFF))
        # the boot block hangs at 0x08000288 after a refusal: nothing answers until a reset
        self.assertEqual(sub.pc, 0x08000288)
        self.assertFalse(u.enter(send_a2=False, timeout_ms=900))
        l.reset_pulse()
        self.assertTrue(u.enter(send_a2=False))
        self.assertIsNone(u.handshake(0x1E))

    def test_master_key_63_is_accepted(self):
        sub, l = mk(blank_app())
        u = PyUpdater(l)
        u.enter(send_a2=False)
        self.assertIsNone(u.handshake(0x63))

    def test_key_derivation_from_image(self):
        self.assertEqual(key_for_image(STOCK), 0x1E)

    def test_stub_upload_erases_application_only(self):
        sub, l = mk()                                          # stock image present
        l.reset_pulse()
        # a valid application is running, the boot block is not listening: no 0x55
        u = PyUpdater(l)
        sub2, l2 = mk(BOOT + STOCK[0x2000:0xFF00] + bytes(0x100))   # marker page erased -> updater
        u = PyUpdater(l2)
        self.assertTrue(u.enter(send_a2=False))
        self.assertIsNone(u.handshake(0x1E))
        self.assertIsNone(u.upload_stub(AUX1))
        img = sub2.flash_image()
        self.assertEqual(img[:0x2000], BOOT)
        self.assertEqual(img[0x2000:], bytes(0xE000))
        erased = sorted(a for op, a in sub2.flash_ops if op == 'erase')
        self.assertGreaterEqual(erased[0], 0x08002000)
        self.assertEqual(sub2.ram(0x20000008, len(AUX1)), AUX1)

    def test_bad_length_or_cipher_gives_garbage_stub_not_run_from_flash(self):
        sub, l = mk(blank_app())
        u = PyUpdater(l)
        u.enter(send_a2=False)
        self.assertIsNone(u.handshake(0x1E))
        # declared length 0x0380, only half of it sent: the boot block times out and hangs, flash intact
        l.tx([0x03]); l.tx([0x80])
        self.assertEqual((l.rx_wait(200), l.rx_wait(200)), (0x03, 0x80))
        u.send(u.c.enc(AUX1[:0x1C0]))
        self.assertIsNone(l.rx_wait(300))
        self.assertEqual(sub.flash_image(), blank_app())

    def test_full_restore_of_stock_with_icom_stub(self):
        sub, l = mk(blank_app())
        u = PyUpdater(l)
        self.assertIsNone(u.full(STOCK, AUX1))
        self.assertEqual(sub.flash_image(), STOCK)
        self.assertEqual(sub.mode('A', 15), 1)                # command F: PA15 output low, no reset
        self.assertEqual(sub.wire('A', 15), 0)
        self.assertLess(sub.pc, 0x20002000)
        self.assertGreaterEqual(sub.pc, 0x20000000)
        l.reset_pulse()
        self.assertTrue(sub.run_until(lambda: 0x08002000 <= sub.pc < 0x08005000, 5_000_000))
        self.assertEqual(sub.gate_faults, [])

    def test_icom_stub_command_8_mismatch_erases_the_boot_block(self):
        """evidence for NOT using command 8: aux1 0x200001E0..0x200001F4"""
        sub, l = mk(blank_app())
        u = PyUpdater(l)
        u.enter(send_a2=False); u.handshake(0x1E); u.upload_stub(AUX1)
        bad = bytearray(STOCK[0x1F00:0x2000]); bad[5] ^= 1
        self.assertEqual(u.cmd(8, bytes([0, 0x1F, 0]) + bytes(bad)), 0xFA)
        self.assertEqual(sub.flash_image()[:0x2000], bytes(0x2000))

    def test_wrong_checksum_is_refused(self):
        sub, l = mk(blank_app())
        u = PyUpdater(l)
        u.enter(send_a2=False); u.handshake(0x1E); u.upload_stub(AUX1)
        self.assertEqual(u.checksum((sum(BOOT) + 1) & 0xFFFF), 0xFA)
        self.assertEqual(u.checksum(sum(BOOT) & 0xFFFF), None)   # the stub hangs after FA


if __name__ == '__main__':
    unittest.main(verbosity=2)
