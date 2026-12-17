"""The open RAM stub (subprog/stub/stub.c) uploaded through the REAL ICOM boot block."""
import unittest
from common import *
from host import stub_frame

OSTUB = load('open705_substub.bin')


def start(image=None):
    sub, l = mk(image if image is not None else blank_app())
    u = PyUpdater(l)
    assert u.enter(send_a2=False)
    assert u.handshake(0x1E) is None
    assert u.upload_stub(OSTUB) is None
    return sub, l, u


def A(a):
    return bytes([a >> 16 & 255, a >> 8 & 255, a & 255])


def readback(u, a):
    if u.cmd(9, A(a)) != 0xFB:
        return None
    return bytes(u.l.rx_wait(100) for _ in range(256))


class OpenStub(unittest.TestCase):
    def test_fits_below_the_boot_block_helper_copy(self):
        self.assertLessEqual(len(OSTUB), 0x5F8)
        self.assertEqual(int.from_bytes(OSTUB[:4], 'little') & 0xFF000001, 0x20000001)

    def test_identify(self):
        sub, l, u = start()
        self.assertEqual(u.cmd(0x0A, b''), 0xFB)
        self.assertEqual(bytes(l.rx_wait(100) for _ in range(3)), b'OS\x01')

    def test_program_and_read_back(self):
        sub, l, u = start()
        blk = STOCK[0x2000:0x2100]
        self.assertEqual(u.program(0x2000, blk), 0xFB)
        self.assertEqual(sub.flash_image()[0x2000:0x2100], blk)
        self.assertEqual(readback(u, 0x2000), blk)
        self.assertEqual(readback(u, 0x0000), BOOT[:0x100])
        self.assertTrue(sub.pecr & 1)                         # locked again

    def test_refuses_boot_block_eeprom_and_unaligned(self):
        sub, l, u = start()
        for a in (0x0000, 0x1F00, 0x2080, 0x10000, 0x80000):
            self.assertEqual(u.program(a, bytes(range(256))), 0xFA, hex(a))
        self.assertEqual(sub.flash_image(), blank_app())
        self.assertEqual(bytes(sub.eeprom), bytes(0x800))
        self.assertEqual([op for op in sub.flash_ops if op[0] in ('prog',)], [])
        self.assertEqual(u.program(0x2000, bytes(range(256))), 0xFB)   # still alive after refusals

    def test_reprogram_block_erases_first(self):
        sub, l, u = start()
        self.assertEqual(u.program(0x3000, bytes([0x55]) * 256), 0xFB)
        self.assertEqual(u.program(0x3000, bytes([0xAA]) * 256), 0xFB)
        self.assertEqual(sub.flash_image()[0x3000:0x3100], bytes([0xAA]) * 256)
        self.assertEqual(sub.flash_image()[:0x2000], BOOT)

    def test_escaped_bytes_and_checksum(self):
        sub, l, u = start()
        blk = bytes([0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF, 0x00, 0xF9] * 32)
        self.assertEqual(u.program(0xFA00, blk), 0xFB)        # address byte needs the escape too
        self.assertEqual(readback(u, 0xFA00), blk)
        total = (sum(BOOT) + sum(blk)) & 0xFFFF
        self.assertEqual(u.checksum(total ^ 1), 0xFA)
        self.assertEqual(u.checksum(total), 0xFB)             # no hang after FA

    def test_unknown_and_icom_compare_command_have_no_side_effect(self):
        sub, l, u = start()
        self.assertEqual(u.cmd(8, A(0x1F00) + bytes(256)), 0xFA)
        self.assertEqual(u.cmd(0x33, b'\x01'), 0xFA)
        self.assertEqual(sub.flash_image(), blank_app())

    def test_command_f_then_reset_command(self):
        sub, l, u = start()
        u.finish()
        self.assertEqual((sub.mode('A', 15), sub.wire('A', 15)), (1, 0))
        n = sub.reset_count
        self.assertEqual(u.cmd(0x10, b''), 0xFB)
        l.us(2000)
        self.assertEqual(sub.reset_count, n + 1)
        self.assertTrue(PyUpdater(l).enter(send_a2=False))    # erased application: updater again

    def test_full_install_and_boot_of_stock_application(self):
        sub, l, u = start()
        for a in range(0x2000, 0x10000, 0x100):
            if any(STOCK[a:a + 0x100]):
                self.assertEqual(u.program(a, STOCK[a:a + 0x100]), 0xFB)
        self.assertEqual(sub.flash_image(), STOCK)
        self.assertEqual(sub.gate_faults, [])


if __name__ == '__main__':
    unittest.main(verbosity=2)
