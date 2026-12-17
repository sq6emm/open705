"""The C module subprog (compiled for the RZ/A1H, run on an emulated main CPU through its real
register-level HAL) against the REAL ICOM boot block running on the STM32L0 model."""
import unittest
from common import *

OSTUB = load('open705_substub.bin')
DAT = open('/in/705E140.dat', 'rb').read()
APP = STOCK[0x2000:]
E = dict(OK=0, ARG=-1, RANGE=-2, IMAGE=-3, STUBSIZE=-4, ENTER=-10, SYNC=-11, SYNC55=-12, KEY=-13,
         VERSION=-14, LENGTH=-15, UPLOAD=-16, IDENT=-17, BOOTREAD=-18, PROGRAM=-20, VERIFY=-21,
         CHECKSUM=-22, BOOTCHANGED=-23, TX=-30)


class DatContainer(unittest.TestCase):
    def test_extracts_icom_stub_and_sub_image_from_the_users_dat(self):
        sub, m = mkmain(blank_app())
        ret, aux1, aux2 = m.extract(DAT)
        self.assertEqual(ret, 0)
        self.assertEqual(aux1, AUX1)
        self.assertEqual(aux2, STOCK)

    def test_rejects_damaged_container(self):
        sub, m = mkmain(blank_app())
        bad = bytearray(DAT); bad[0x9c0074 + 100] ^= 1
        self.assertEqual(m.extract(bad)[0], -44)
        bad = bytearray(DAT); bad[0] ^= 1
        self.assertEqual(m.extract(bad)[0], -41)
        self.assertEqual(m.extract(DAT[:0x9c0000])[0], -40)


class Refusals(unittest.TestCase):
    def setUp(self):
        self.sub, self.m = mkmain(STOCK)

    def quiet(self):
        self.assertEqual(self.m.tx_bytes, 0)
        self.assertEqual(self.sub.flash_image(), STOCK)

    def test_image_touching_the_boot_block(self):
        for base, img in ((0x0000, STOCK), (0x1F00, STOCK[0x1F00:]), (0x1000, STOCK[0x1000:0x3000])):
            self.assertEqual(self.m.update(img, OSTUB, base=base)[0], E['RANGE'], hex(base))
        self.assertEqual(self.m.update(img, OSTUB, base=0x1F00, flags=4)[0], E['RANGE'])   # even when forced
        self.quiet()

    def test_image_leaving_the_flash_or_unaligned(self):
        self.assertEqual(self.m.update(APP + bytes(256), OSTUB)[0], E['RANGE'])
        self.assertEqual(self.m.update(APP[0x80:], OSTUB, base=0x2080)[0], E['RANGE'])
        self.assertEqual(self.m.update(APP[:-1], OSTUB)[0], E['RANGE'])
        self.assertEqual(self.m.update(b'', OSTUB)[0], E['RANGE'])
        self.quiet()

    def test_image_the_boot_block_would_not_start(self):
        img = bytearray(APP); img[0xFFFC - 0x2000:] = bytes(4)
        self.assertEqual(self.m.update(img, OSTUB)[0], E['IMAGE'])
        self.assertEqual(self.m.update(APP[:0x1000], OSTUB)[0], E['IMAGE'])
        img = bytearray(APP); img[0xFFF4 - 0x2000:0xFFF8 - 0x2000] = (0x08004E5C).to_bytes(4, 'little')
        self.assertEqual(self.m.update(img, OSTUB)[0], E['IMAGE'])      # version 1.20: could not be replaced later
        self.quiet()

    def test_stub_size(self):
        self.assertEqual(self.m.update(APP, OSTUB + bytes(0x600), )[0], E['STUBSIZE'])
        self.assertEqual(self.m.update(APP, OSTUB[:4])[0], E['STUBSIZE'])
        self.quiet()

    def test_icom_stub_needs_the_boot_reference(self):
        self.assertEqual(self.m.update(APP, AUX1, stub_kind=1)[0], E['ARG'])
        self.assertEqual(self.m.update(APP, AUX1, stub_kind=7)[0], E['ARG'])
        self.quiet()


class Update(unittest.TestCase):
    def test_install_on_erased_application_open_stub(self):
        sub, m = mkmain(blank_app())
        ret, _, r = m.update(APP, OSTUB, boot_ref=BOOT)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), STOCK)
        nz = sum(1 for a in range(0x2000, 0x10000, 256) if any(STOCK[a:a + 256]))
        self.assertEqual((r['programmed'], r['verified'], r['retries']), (nz, 224, 0))
        self.assertEqual(r['boot_crc_before'], r['boot_crc_after'])
        self.assertEqual((r['boot_matches_ref'], r['stub_version']), (1, 1))
        self.assertEqual(m.scres_pulses, 1)
        self.assertEqual((m.faults, sub.gate_faults), ([], []))
        sub.run(5000000)
        self.assertGreaterEqual(sub.pc, 0x08002000)                    # application runs
        self.assertIn('subprog: result 0 (ok) block 0000', m.lines)
        self.assertIn('subprog: FB A1 A1 FE (0), FB A2 A2 FE (0) sent', m.lines)

    def test_install_with_icom_stub_from_dat(self):
        sub, m = mkmain(blank_app())
        ret, aux1, aux2 = m.extract(DAT)
        self.assertEqual(ret, 0)
        ret, _, r = m.update(aux2[0x2000:], aux1, stub_kind=1, boot_ref=aux2[:0x2000])
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), STOCK)
        self.assertEqual(r['verified'], 0)
        self.assertEqual((m.faults, sub.gate_faults), ([], []))

    def test_from_running_stock_application(self):
        sub, m = mkmain(STOCK, quantum=100)
        img = bytearray(APP); img[0x100:0x200] = bytes(range(256))      # some other valid image
        ret, _, r = m.update(img, OSTUB, boot_ref=BOOT)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), BOOT + bytes(img))

    def test_scif_completing_the_byte_in_flight(self):
        sub, m = mkmain(blank_app())
        m.re_stop_completes_byte = True
        self.assertEqual(m.update(APP, OSTUB)[0], 0, m.lines)
        self.assertEqual(sub.flash_image(), STOCK)

    def test_wrong_key_is_reported_and_leaves_the_flash_alone(self):
        sub, m = mkmain(STOCK, quantum=100)
        ret, _, r = m.update(APP, OSTUB, key=0x28)
        self.assertEqual(ret, E['KEY'], m.lines)
        self.assertEqual(sub.flash_image(), STOCK)
        self.assertEqual(m.update(APP, OSTUB, flags=8)[0], E['ENTER'])  # boot block hangs until reset (0x08000286)

    def test_master_key(self):
        sub, m = mkmain(blank_app())
        self.assertEqual(m.update(APP, OSTUB, key=0x63)[0], 0, m.lines)
        self.assertEqual(sub.flash_image(), STOCK)

    def test_no_sub_gives_bounded_error(self):
        sub, m = mkmain(blank_app())
        sub.nrst(0)
        sub.nrst = lambda level: None                               # stays dead whatever SCRES does
        t0 = m.t_ns
        self.assertEqual(m.update(APP, OSTUB)[0], E['ENTER'])
        self.assertLess(m.t_ns - t0, 8e9)
        self.assertEqual(m.scres_pulses, 1)

    def test_real_flash_timing(self):
        sub, m = mkmain(blank_app(), tprog_ns=3200000)
        ret, _, r = m.update(APP, OSTUB, boot_ref=BOOT)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), STOCK)


if __name__ == '__main__':
    unittest.main(verbosity=2)
