"""Safety nets of the open sub firmware (2.10, subfw/PROTOCOL.md section 10), so that a silent or hung
application never needs SWD:
  - IWDG: started by software at the first run mode (A1 / A4), fed only from the main loop; standby (STOP)
    and the boot block's updater run without it (an A3 / A2 / fault while it runs goes through a system reset,
    which is the only way to stop it);
  - link watchdog: SCTRG activity without a parsable frame for 2 s -> SPI1 / link state reset; three in a row
    without a good frame in between -> the boot block's updater;
Hangs and faults are injected into the model (stm32l0.inject_hang / inject_fault); the LSI is run at both
ends of its range (26 and 56 kHz)."""
import unittest
from common import *
from test_diagfw import Rig, IMAGE, unpack10

IWDG_KR = 0x40003000


def flags(r):
    st, d = r.diag(1)
    assert st == 0, st
    return d


class Iwdg(unittest.TestCase):
    def test_not_running_in_standby_after_reset(self):
        r = Rig()
        self.assertFalse(r.sub.iwdg_on)
        r.l.us(3_000_000)
        self.assertEqual(r.sub.iwdg_resets, 0)
        self.assertTrue(r.sub.sleeping)

    def test_started_at_first_run_mode_and_fed_by_main_loop(self):
        for lsi in (26000, 56000):
            r = Rig()
            r.sub.lsi_hz = lsi
            r.run(0xA4)
            self.assertTrue(r.sub.iwdg_on)
            period = r.sub.iwdg_period_cycles() / 16e6
            self.assertTrue(1.0 <= period <= 2.6, period)
            r.l.us(6_000_000)                                       # a few periods: fed, no reset
            st, d = r.diag(0x02)                                    # the longest blocking command (self-test)
            self.assertEqual(st, 0)
            r.l.us(1_000_000)
            self.assertEqual(r.sub.iwdg_resets, 0, lsi)
            self.assertEqual(flags(r)[8], 2)                        # still mode 2

    def test_main_loop_hang_ends_in_a_reset_to_standby(self):
        for irq_off in (False, True):
            r = Rig()
            r.sub.lsi_hz = 26000                                    # slowest LSI: longest timeout
            r.run(0xA4)
            r.sub.inject_hang(irq_off=irq_off)
            r.l.us(2_700_000)
            self.assertEqual(r.sub.iwdg_resets, 1, irq_off)
            r.l.us(30_000)
            self.assertFalse(r.sub.iwdg_on)
            self.assertTrue(r.sub.sleeping)                         # application back, in standby
            r.run(0xA4)
            d = flags(r)
            self.assertTrue(d[9] & 0x20, d)                         # IWDGRSTF in the reset flags of FD 01

    def test_hang_with_the_hold_open_drops_gates(self):
        """the transmit-gate guards of the SysTick still work while the main loop hangs; the IWDG resets after"""
        from test_operate import Op, HOLD
        r = Op(sctxs=1)
        r.ready()
        self.assertEqual(r.diag(*HOLD)[0], 0)
        r.l.us(3000)
        self.assertEqual(r.gates()[0], 1)
        r.sub.inject_hang()
        r.l.us(300_000)                                             # no keep-alive: dropped after 250 ms
        self.assertEqual(r.gates(), (0, 0, 0))
        r.l.us(2_600_000)
        self.assertGreaterEqual(r.sub.iwdg_resets, 1)
        self.assertEqual(r.gates(), (0, 0, 0))

    def test_a3_after_a_run_mode_resets_into_a_quiet_standby(self):
        r = Rig()
        r.sub.lsi_hz = 56000
        r.run(0xA4)
        n = r.sub.reset_count
        r.mode(0xA3)
        r.l.us(20_000)
        self.assertEqual(r.sub.reset_count, n + 1)                  # the reset that stops the IWDG
        self.assertFalse(r.sub.iwdg_on)
        r.l.us(5_000_000)
        self.assertEqual(r.sub.iwdg_resets, 0)
        self.assertTrue(r.sub.sleeping)
        r.run(0xA4)                                                 # and it wakes as always
        self.assertEqual(flags(r)[8], 2)

    def test_a2_after_a_run_mode_reaches_the_updater_and_stays(self):
        for lsi in (26000, 56000):
            r = Rig()
            r.sub.lsi_hz = lsi
            r.run(0xA1)
            r.mode(0xA2)
            r.l.us(30_000)
            self.assertFalse(r.sub.iwdg_on)
            self.assertTrue(in_updater(r.sub))
            self.assertEqual(r.sub.iwdg_resets, 0)

    def test_a2_updater_survives_longer_than_any_iwdg_period(self):
        r = Rig()
        r.sub.lsi_hz = 56000
        r.run(0xA4)
        r.mode(0xA2)
        r.l.us(30_000)
        n = r.sub.reset_count
        self.assertTrue(in_updater(r.sub))
        r.l.us(5_000_000)
        self.assertEqual(r.sub.reset_count, n)
        self.assertEqual(r.sub.iwdg_resets, 0)

    def test_fault_with_the_iwdg_running_reaches_the_updater(self):
        r = Rig()
        r.sub.vector_hardfault = True
        r.run(0xA4)
        r.sub.inject_fault()
        r.l.us(30_000)
        self.assertFalse(r.sub.iwdg_on)
        self.assertTrue(in_updater(r.sub))
        self.assertEqual(r.gates(), (0, 0, 0))


class LinkWatchdog(unittest.TestCase):
    def garbage(self, r, ms):
        for _ in range(ms // 100):
            r.l.tx(bytes([0x12, 0x34, 0x56]))                       # no FE: never a frame
            r.l.us(100_000)

    def test_quiet_link_never_triggers(self):
        r = Rig()
        r.run(0xA4)
        r.l.us(8_000_000)
        self.assertEqual(flags(r)[10], 0)

    def test_garbage_for_2s_resets_the_link_then_it_works(self):
        r = Rig()
        r.run(0xA4)
        self.garbage(r, 2600)
        d = flags(r)
        self.assertEqual(d[10], 1)                                  # one link recovery
        self.assertEqual(d[8], 2)
        img = r.report(0x0D, 0x02)
        self.assertEqual(bytes(img[i] for i in range(3, 9)), b'O705D1')

    def test_single_bad_frame_does_nothing(self):
        r = Rig()
        r.run(0xA4)
        r.l.tx(bytes([0x12, 0x34]))
        r.l.us(5_000_000)
        self.assertEqual(flags(r)[10], 0)

    def test_persistent_garbage_ends_in_the_updater(self):
        r = Rig()
        r.run(0xA4)
        t = 0
        while r.sub.pc >= 0x08002000 and t < 8000:                 # until the CPU is in the boot block
            self.garbage(r, 100)
            t += 100
        self.assertGreaterEqual(t, 5900)                            # three periods of 2 s
        r.l.us(20_000)
        self.assertTrue(in_updater(r.sub))
        self.assertEqual(r.gates(), (0, 0, 0))


if __name__ == '__main__':
    unittest.main()
