"""open705 sub-CPU bootloader (subbl/) and the boot-region writer (subbl/bbw/), on the STM32L051 model.

ICOM's boot block, ICOM's application and ICOM's RAM stub are run here only as reference (they come from
the user's dump / .dat at test time, nothing of them is in the tree): the bootloader must behave like the boot
block towards every main-CPU side, and a replacement in either direction must survive a power cut at every
flash operation but those of the single switch page."""
import os, random, struct, sys, unittest, zlib
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_READ
from common import *
from host import key_for_image, app_frame
from test_subprog import OSTUB
from test_diagfw import Rig, DIAG, IDLE_ADC
from rza1 import Main

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import mkbbw, mkbl

BL_A = load('open705_subbl_A.bin')
BL_B = load('open705_subbl_B.bin')
BBW_CODE = load('open705_subbbw.bin')
APP_ICOM = STOCK[0x2000:]
PAGE, XP = 128, 28
F_NO_RETRY = 0x08


def crc(b):
    return zlib.crc32(bytes(b)) & 0xFFFFFFFF


def pages_of(mask):
    return {p for p in range(64) if mask >> p & 1}


def only_pages(region, pages):
    out = bytearray(0x2000)
    for p in pages:
        out[p * PAGE:(p + 1) * PAGE] = region[p * PAGE:(p + 1) * PAGE]
    return bytes(out)


def rig_on(sub):
    sub.adc.update(IDLE_ADC)
    sub.ext[('C', 15)] = 1
    sub.ext[('C', 14)] = 0
    sub.ext[('D', 2)] = 1
    sub._pins_changed()
    r = Rig.__new__(Rig)
    r.sub, r.l, r.frames = sub, HostLink(sub), []
    return r


def identity(sub):
    """wake the application into mode 0, return report bytes 3..8 of the first report (None: no answer)"""
    r = rig_on(sub)
    r.l.us(150000)                      # bootloader CRC check + start-up
    f = r.run(0xA1)
    return f[0][1][4:10] if f else None


def app_running(sub, ms=60):
    sub.run(ms * 1000000)
    return sub.fault is None and sub.pc >= 0x08002000 and sub.pc < 0x08010000


def trace_boot_pages(image):
    """pages of the boot region fetched or read between reset and the first application instruction"""
    sub = SubMcu(image)
    seen, done = set(), [False]

    def note(addr):
        a = addr - 0x08000000 if addr >= 0x08000000 else addr
        if a < 0x2000 and not done[0]:
            seen.add(a // PAGE)

    def code(uc, addr, size, ud):
        if 0x08002000 <= addr < 0x08010000 or 0x2000 <= addr < 0x10000:
            done[0] = True
        else:
            note(addr)

    def rd(uc, access, addr, size, value, ud):
        note(addr)
    for lo, hi in ((0, 0x1FFF), (0x08000000, 0x08001FFF)):
        sub.uc.hook_add(UC_HOOK_CODE, code, begin=lo, end=hi)
        sub.uc.hook_add(UC_HOOK_MEM_READ, rd, begin=lo, end=hi)
    sub.uc.hook_add(UC_HOOK_CODE, code, begin=0x08002000, end=0x08002210)
    sub.run_until(lambda: done[0], 200_000_000)
    return seen, done[0]


class Static(unittest.TestCase):
    def test_vector_pages_are_the_same_words_in_icom_boot_block(self):
        self.assertEqual(BOOT[:0x100], mkbl.vector_table())
        self.assertEqual(BL_A[:0x100], BOOT[:0x100])
        self.assertEqual(BL_B[:0x100], BOOT[:0x100])

    def test_compatibility_texts_and_key_pointer_at_icom_addresses(self):
        for a, n in ((0xEF8, 8), (0xF04, 10), (0xF4C, 8), (0x1FFC, 4)):
            self.assertEqual(BL_A[a:a + n], BOOT[a:a + n], hex(a))
        self.assertEqual(key_for_image(BL_A + DIAG), 0x1E)

    def test_no_icom_content_besides_the_interface_words(self):
        same = [a for a in range(0x100, 0x2000, 4) if BL_A[a:a + 4] == BOOT[a:a + 4] and any(BL_A[a:a + 4])]
        texts = set(range(0xEF8, 0xF00, 4)) | set(range(0xF04, 0xF10, 4)) | set(range(0xF4C, 0xF54, 4)) | {0x1FFC}
        self.assertEqual(set(same) - texts, set())

    def test_icom_boot_block_is_known_to_the_job_builder(self):
        self.assertIn(crc(BOOT), mkbbw.ICOM_BOOT_CRCS)
        self.assertEqual(crc(BOOT), 0x0F92C1C0)                 # = the value read back on the radio (STATUS.md)

    def test_boot_paths_share_only_vector_pages_and_switch_page(self):
        ma, mb, mi = (mkbbw.region_mask(x) for x in (BL_A, BL_B, BOOT))
        for m1, m2 in ((ma, mi), (mb, mi), (ma, mb)):
            self.assertEqual(pages_of(m1 & m2), {0, 1, XP})
        self.assertEqual(pages_of(ma), {0, 1, 21, 22, 23, 24, 25, XP})

    def test_job_builder_refusals(self):
        with self.assertRaises(mkbbw.JobError):
            mkbbw.build(BBW_CODE, BL_A, BL_A)                   # same slot: paths overlap
        with self.assertRaises(mkbbw.JobError):
            mkbbw.build(BBW_CODE, BOOT[:0x1000] + bytes(0x1000), BL_A)   # unknown region
        bad = bytearray(BL_A); bad[0x500] ^= 1
        with self.assertRaises(mkbbw.JobError):
            mkbbw.build(BBW_CODE, BOOT, bytes(bad))             # descriptor CRC


class BootPath(unittest.TestCase):
    def test_icom_boot_block_reset_to_application_uses_exactly_the_known_pages(self):
        seen, ok = trace_boot_pages(STOCK)
        self.assertTrue(ok)
        self.assertEqual(seen | {0, 1}, set(mkbl.ICOM_PATH))

    def test_bootloader_reset_to_application_uses_exactly_its_mask(self):
        for bl in (BL_A, BL_B):
            seen, ok = trace_boot_pages(bl + DIAG)
            self.assertTrue(ok)
            self.assertEqual(seen | {0, 1}, pages_of(mkbbw.region_mask(bl)))

    def test_each_boot_path_alone_starts_the_application(self):
        for region in (BOOT, BL_A, BL_B):
            alone = only_pages(region, pages_of(mkbbw.region_mask(region)))
            sub = SubMcu(alone + DIAG)
            self.assertEqual(identity(sub), b'O705D1', crc(region))


class Boot(unittest.TestCase):
    def test_open_application_starts_with_the_clock_the_boot_block_leaves(self):
        ref, sub = SubMcu(STOCK), SubMcu(BL_A + DIAG)
        for s in (ref, sub):
            s.run_until(lambda: s.pc >= 0x08002000, 200_000_000, step_ns=2000)
        for reg in (0x4002100C, 0x40021000, 0x40021034, 0x40021038, 0x40007000, 0x40022000):
            self.assertEqual(sub.reg.get(reg, 0), ref.reg.get(reg, 0), hex(reg))
        self.assertEqual(identity(SubMcu(BL_A + DIAG)), b'O705D1')

    def test_icom_application_runs_behind_the_bootloader_like_behind_its_boot_block(self):
        """ICOM 1.20 calls 0x08000100, 0x080008D4, 0x080008F0, 0x08000A58 (the ABI veneers)"""
        ref, sub = SubMcu(STOCK), SubMcu(BL_A + APP_ICOM)
        out = []
        for s in (ref, sub):
            r = rig_on(s)
            r.l.us(150000)
            f = r.run(0xA1)
            r.send(0xFC, 0x00, 0x01, 0x00)
            r.send(0xFC, 0x02, 0x03)
            r.l.us(5000)
            regs = {a: s.reg.get(a, 0) for a in (0x50000000, 0x50000014, 0x50000400, 0x50000414, 0x50000800,
                                                 0x50000814, 0x40000034, 0x40000000)}
            out.append((f[0][1][4:10], regs, s.gate_faults, s.fault))
        self.assertEqual(out[0][0], b'120E00')
        self.assertEqual(out[1], out[0])

    def test_no_application_waits_in_the_updater(self):
        sub = SubMcu(BL_A + bytes(0xE000))
        sub.run(5_000_000)
        self.assertLess(sub.pc, 0x08002000)
        self.assertTrue(in_updater(sub))
        self.assertEqual([sub.wire('C', b) for b in (6, 7, 8)], [0, 0, 0])

    def test_application_with_a_wrong_crc_is_not_started(self):
        for off in (0x0000, 0x0100, 0x7000, 0xDFEF):
            img = bytearray(DIAG); img[off] ^= 0x40
            sub = SubMcu(BL_A + bytes(img))
            sub.run(80_000_000)
            self.assertTrue(in_updater(sub), hex(off))

    def test_half_programmed_marker_never_starts(self):
        bits = [b for b in range(32) if 0x08000F4C >> b & 1]
        for mask in range(1 << len(bits)):
            v = sum(1 << b for i, b in enumerate(bits) if mask >> i & 1)
            img = bytearray(DIAG); img[0xDFFC:0xE000] = struct.pack('<I', v)
            sub = SubMcu(BL_A + bytes(img))
            sub.run(80_000_000)
            self.assertIsNone(sub.fault, hex(v))
            if v == 0x08000F4C:
                self.assertGreaterEqual(sub.pc, 0x08002000)
            else:
                self.assertTrue(in_updater(sub), hex(v))

    def test_check_time_of_the_application_crc(self):
        sub = SubMcu(BL_A + DIAG)
        sub.run_until(lambda: sub.pc >= 0x08002000, 200_000_000, step_ns=1000)
        self.assertLess(sub.now_ns, 80_000_000)                 # one instruction per cycle; see SUB_BOOTLOADER.md


class Updater(unittest.TestCase):
    def test_a2_from_the_open_application_keeps_the_backlight(self):
        sub = SubMcu(BL_A + DIAG)
        r = rig_on(sub)
        r.l.us(150000)
        r.run(0xA4)
        r.send(0xFC, 0x00, 0x01, 0x00)
        r.l.us(5000)
        self.assertTrue(PyUpdater(r.l).enter(send_a2=True))
        self.assertEqual(sub.reg.get(0x40000034), 0x100)
        self.assertLess(sub.pc, 0x08002000)

    def test_a2_from_the_icom_application_enters_through_080007bc(self):
        sub = SubMcu(BL_A + APP_ICOM)
        r = rig_on(sub)
        r.l.us(150000)
        r.run(0xA1)
        self.assertTrue(PyUpdater(r.l).enter(send_a2=True))
        self.assertLess(sub.pc, 0x08002000)

    def test_frames_while_waiting_set_backlight_and_leds(self):
        sub = SubMcu(BL_A + bytes(0xE000))
        l = HostLink(sub)
        sub.run(3_000_000)
        for b in app_frame(0xFC, b'\x00\x01\x50'):
            l.tx([b])
        for b in app_frame(0xFC, b'\x02\x01'):
            l.tx([b])
        l.us(200)
        self.assertEqual(sub.reg.get(0x40000034), 0x150)
        self.assertEqual((sub.wire('A', 11), sub.wire('A', 12)), (1, 0))

    def test_wrong_key_is_refused_and_the_updater_keeps_answering(self):
        sub = SubMcu(BL_A + DIAG[:0xD000] + bytes(0x1000))       # no valid application
        l = HostLink(sub)
        u = PyUpdater(l)
        self.assertTrue(u.enter(send_a2=False))
        self.assertEqual(u.handshake(0x28), 'key')
        self.assertEqual(l.log[-1], ('rx', 0xFF))
        self.assertTrue(u.enter(send_a2=False))                  # ICOM's boot block needs a reset here
        self.assertIsNone(u.handshake(0x1E))

    def test_version_rule_and_master_key(self):
        img = bytearray(APP_ICOM); img[0xDFF4:0xDFF8] = struct.pack('<I', 0x08004E5C)    # -> "1.20-E00"
        sub = SubMcu(BL_A + bytes(img))
        l = HostLink(sub)
        u = PyUpdater(l)
        sub.run(5_000_000)
        r = rig_on(sub); r.run(0xA1)
        self.assertTrue(u.enter(send_a2=True))
        self.assertEqual(u.handshake(0x1E), 'version')
        self.assertTrue(u.enter(send_a2=False))
        self.assertIsNone(u.handshake(0x63))

    def test_stub_length_limit_and_nothing_erased(self):
        sub = SubMcu(BL_A + bytes(0xE000))
        l = HostLink(sub)
        u = PyUpdater(l)
        u.enter(send_a2=False)
        self.assertIsNone(u.handshake(0x1E))
        l.tx([0x06]); l.tx([0x01])
        self.assertEqual(l.rx_wait(300), 0xFF)
        self.assertEqual([op for op in sub.flash_ops if op[0] == 'erase'], [])

    def test_fault_in_the_updater_resets_into_the_updater(self):
        sub = SubMcu(BL_A + bytes(0xE000))
        sub.vector_hardfault = True
        sub.run(3_000_000)
        n = sub.reset_count
        sub.inject_fault()
        sub.run(5_000_000)
        self.assertGreater(sub.reset_count, n)
        self.assertTrue(in_updater(sub))

    def test_ram_table_for_the_stub_is_in_place(self):
        sub = SubMcu(BL_A + bytes(0xE000))
        u = PyUpdater(HostLink(sub))
        u.enter(send_a2=False); u.handshake(0x1E); self.assertIsNone(u.upload_stub(OSTUB))
        t0, t1 = struct.unpack('<II', sub.ram(0x20000608, 8))
        self.assertTrue(0x20000610 <= t0 < 0x20000800 and t0 & 1 and 0x20000610 <= t1 < 0x20000800 and t1 & 1)
        self.assertEqual(sub.ram(0x20000008, len(OSTUB)), OSTUB)


class MainSideUnchanged(unittest.TestCase):
    """open705's subprog (C, on the emulated main CPU) drives the bootloader exactly as ICOM's boot block"""

    def test_open_stub_installs_the_application(self):
        sub, m = mkmain(BL_A + bytes(0xE000), quantum=100)
        ret, _, r = m.update(DIAG, OSTUB, boot_ref=BL_A)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), BL_A + DIAG)
        self.assertEqual((r['boot_matches_ref'], r['boot_crc_before'], r['boot_crc_after']), (1, crc(BL_A), crc(BL_A)))
        self.assertEqual(identity(sub), b'O705D1')

    def test_application_replaced_through_a2(self):
        sub, m = mkmain(BL_A + DIAG, quantum=100)
        img = bytearray(DIAG); img[0x3000] ^= 1                  # another build of the application
        img[0xDFF0:0xDFF4] = struct.pack('<I', crc(img[:0xDFF0]))
        ret, _, r = m.update(bytes(img), OSTUB, boot_ref=BL_A)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), BL_A + bytes(img))

    def test_icom_stub_installs_icom_application_behind_the_bootloader(self):
        sub, m = mkmain(BL_A + DIAG, quantum=100)
        ret, _, r = m.update(APP_ICOM, AUX1, stub_kind=1, boot_ref=BL_A)
        self.assertEqual(ret, 0, m.lines)
        self.assertEqual(sub.flash_image(), BL_A + APP_ICOM)
        self.assertEqual(identity(sub), b'120E00')


def icom_main_restore(link, aux1, aux2):
    """ICOM's main firmware re-flashing the sub-CPU (FUN_2006b78c of 705E 1.40, decompiled; RE data): states
    0..0x11 = handshake + stub; 0x12 = command 8 on every boot-region block until one is not answered FB;
    0x13 = then command 0 for every non-empty boot-region block; 0x14 = every non-empty application block;
    0x15 = checksum of all 64 KiB; 0x17 = command F; then SCRES (FUN_2006c2bc)."""
    u = PyUpdater(link)
    if not u.enter(send_a2=True):
        return 'enter'
    e = u.handshake(key_for_image(aux2)) or u.upload_stub(aux1)
    if e:
        return e
    differs = False
    for a in range(0, 0x2000, 0x100):
        if u.cmd(8, bytes([0, a >> 8, 0]) + aux2[a:a + 0x100]) != 0xFB:
            differs = True
            break
    for a in range(0 if differs else 0x2000, 0x10000, 0x100):
        if any(aux2[a:a + 0x100]) and u.program(a, aux2[a:a + 0x100]) != 0xFB:
            return 'program %04x' % a
    if u.checksum(sum(aux2) & 0xFFFF) != 0xFB:
        return 'checksum'
    u.finish()
    link.reset_pulse()
    return None


class IcomRestore(unittest.TestCase):
    """restore rule: ICOM's own firmware must bring the sub-CPU back to stock, boot region included"""

    def test_model_on_a_stock_boot_block_writes_only_the_application(self):
        sub, l = mk(BOOT + DIAG, quantum=100)
        sub.run(150_000_000)
        rig_on(sub).run(0xA1)
        self.assertIsNone(icom_main_restore(l, AUX1, STOCK))
        self.assertEqual(sub.flash_image(), STOCK)
        self.assertFalse([op for op in sub.flash_ops if op[0] != 'denied' and (op[1] & 0xFFFF) < 0x2000])

    def test_icom_firmware_restores_boot_block_and_application_over_the_bootloader(self):
        for bl in (BL_A, BL_B):
            sub, l = mk(bl + DIAG, quantum=100)
            sub.run(150_000_000)
            rig_on(sub).run(0xA1)
            self.assertIsNone(icom_main_restore(l, AUX1, STOCK))
            self.assertEqual(sub.flash_image(), STOCK)
            self.assertEqual(identity(sub), b'120E00')

    def test_icom_firmware_restore_from_an_empty_application(self):
        sub, l = mk(BL_A + bytes(0xE000), quantum=100)
        sub.run(5_000_000)
        self.assertIsNone(icom_main_restore(l, AUX1, STOCK))
        self.assertEqual(sub.flash_image(), STOCK)

    def test_brick_window_of_icom_restore_over_the_bootloader(self):
        """ICOM's sequence erases the whole boot region, then programs it block by block: in between nothing boots"""
        sub, l = mk(BL_A + DIAG, quantum=100, tprog_ns=150000)
        sub.run(150_000_000)
        rig_on(sub).run(0xA1)
        snaps = []
        orig = sub.step

        def step(n):
            k = len(sub.flash_ops)
            orig(n)
            if len(sub.flash_ops) != k:
                op = sub.flash_ops[-1]
                snaps.append((op, sub.flash_image()[:0x2000] if (op[1] & 0xFFFF) < 0x2000 else None))
        sub.step = step
        self.assertIsNone(icom_main_restore(l, AUX1, STOCK))
        boot_ops = [i for i, s in enumerate(snaps) if s[1] is not None]

        def boots(i):
            s = SubMcu(snaps[i][1] + bytes(0xE000))
            try:
                s.run(5_000_000)
                return in_updater(s)
            except SubFault:
                return False
        def boundary(idx, want):
            """first position in idx (states monotonic in `boots`) whose state boots == want"""
            lo, hi = -1, len(idx) - 1
            self.assertEqual(boots(idx[hi]), want)
            while hi - lo > 1:
                mid = (lo + hi) // 2
                if boots(idx[mid]) == want:
                    hi = mid
                else:
                    lo = mid
            return hi
        erases = [i for i in boot_ops if snaps[i][0][0] == 'erase']   # table[0]: top page first
        progs = [i for i in boot_ops if snaps[i][0][0] == 'prog']     # then ICOM's blocks from 0 up
        self.assertLess(erases[-1], progs[0])
        start = erases[boundary(erases, False)]
        end = progs[boundary(progs, True)]
        window = [snaps[i][0] for i in boot_ops if start <= i < end]
        self.assertGreater(len(window), 100)
        print('\n  ICOM restore over the bootloader: brick window %d flash operations (%s %05x .. %s %05x)' %
              (len(window), window[0][0], window[0][1] & 0xFFFFF, window[-1][0], window[-1][1] & 0xFFFFF))


# ---------------------------------------------------------------------------------------------------- replacement
class Replacement:
    """record every flash operation of one boot-region job, then cut the power after each recorded one"""
    OLD = NEW = None
    START_APP = DIAG

    @classmethod
    def setUpClass(cls):
        cls.job = mkbbw.build(BBW_CODE, cls.OLD, cls.NEW)
        sub, m = mkmain(cls.OLD + cls.START_APP, quantum=100)
        ret, _, r = m.update(cls.job, OSTUB, boot_ref=cls.OLD)
        assert ret == 0, m.lines
        assert sub.flash_image() == cls.OLD + cls.job
        cls.base = sub.flash_image()
        # the sub-CPU alone from here (the stub reset it): BBW runs at the next start
        sub2 = SubMcu(cls.base, quantum=100, tprog_ns=150000)
        HostLink(sub2)                                    # the board holds SCTRG high (R937 pull-up, p86)
        cls.snaps = []
        n0 = 0
        while sub2.now_ns < 3_000_000_000:
            sub2.step(100)
            n = len(sub2.flash_ops)
            if n != n0:
                assert n == n0 + 1, 'two flash operations in one step'
                n0 = n
                cls.snaps.append((n, sub2.flash_ops[-1], sub2.flash_image()))
            if n0 and not any(sub2.flash[0xFF80:]) and not sub2.in_handler \
                    and sub2.pc < 0x08002000 and sub2.flash[:0x2000] == cls.NEW:
                break
        cls.final = sub2.flash_image()
        cls.final_sub = sub2
        xs = [i for i, s in enumerate(cls.snaps) if 0x08000E00 <= s[1][1] < 0x08000E80]
        cls.x_first, cls.x_last = xs[0], xs[-1]

    def test_job_completes_and_bbw_retires(self):
        self.assertEqual(self.final[:0x2000], self.NEW)
        self.assertEqual(self.final[0xFF80:], bytes(0x80))
        self.assertEqual(self.final[0x2000:0xFF80], self.job[:0xDF80])
        self.final_sub.run(50_000_000)
        self.assertTrue(in_updater(self.final_sub))

    def test_only_the_boot_region_and_bbw_last_page_are_written(self):
        for n, (kind, a), img in self.snaps:
            self.assertIn(kind, ('erase', 'prog'))
            self.assertTrue(a < 0x08002000 or a >= 0x0800FF80, hex(a))
            self.assertEqual(img[:0x100], self.OLD[:0x100])

    def test_switch_page_is_written_once_and_alone(self):
        xs = [s for s in self.snaps if 0x08000E00 <= s[1][1] < 0x08000E80]
        self.assertEqual(xs[0][1][0], 'erase')
        self.assertEqual(len(xs), 1 + sum(1 for i in range(32) if self.NEW[0xE00 + 4 * i:0xE04 + 4 * i] != bytes(4)))
        self.assertEqual(self.x_last - self.x_first + 1, len(xs))

    def resume(self, img):
        sub = SubMcu(img)
        HostLink(sub)
        try:
            sub.run(1_500_000_000 // 4)
            return sub, in_updater(sub)
        except SubFault:
            return sub, False

    def test_power_cut_after_every_sampled_flash_operation(self):
        rnd = random.Random(7)
        picks = set(range(self.x_first - 3, min(self.x_last + 4, len(self.snaps))))
        for i, (n, (kind, a), img) in enumerate(self.snaps):
            if kind == 'erase' or (a & 0x7F) in (0, 0x7C) or rnd.random() < 0.03:
                picks.add(i)
        picks.add(len(self.snaps) - 1)
        bricked, recovered = [], 0
        for i in sorted(picks):
            n, (kind, a), img = self.snaps[i]
            sub, ok = self.resume(img)
            in_window = self.x_first <= i < self.x_last
            if in_window:
                self.assertFalse(ok, (i, kind, hex(a)))           # documents the window: nothing boots
                bricked.append(i)
                continue
            self.assertTrue(ok, (i, kind, hex(a)))
            self.assertEqual(sub.flash_image()[:0x2000], self.NEW, (i, kind, hex(a)))
            self.assertEqual(sub.flash_image()[0xFF80:], bytes(0x80))
            recovered += 1
        self.assertEqual(len(bricked), self.x_last - self.x_first)
        self.assertGreater(recovered, 20)
        print('\n  %s: %d flash operations, %d cut points recovered, brick window = %d operations (switch page)' %
              (type(self).__name__, len(self.snaps), recovered, len(bricked)))

    def test_cut_before_the_first_operation_and_reset_storm(self):
        """reset (SCRES) every few ms during the whole job: it still completes"""
        sub = SubMcu(self.base, quantum=100, tprog_ns=150000)
        HostLink(sub)
        rnd = random.Random(3)
        resets = 0
        for _ in range(60):
            sub.run(rnd.randrange(20_000_000, 150_000_000))
            if sub.flash[:0x2000] == self.NEW and not any(sub.flash[0xFF80:]):
                break
            x_busy = any(0x08000E00 <= a < 0x08000E80 for k, a in sub.flash_ops[-1:])
            if x_busy:
                continue                                          # no reset inside the switch page (the window)
            sub.nrst(0); sub.run(1_000_000); sub.nrst(1)
            resets += 1
        self.assertGreater(resets, 2)
        sub.run(500_000_000)
        self.assertEqual(sub.flash_image()[:0x2000], self.NEW)
        self.assertTrue(in_updater(sub))

    def test_then_the_application_goes_in_through_the_new_region(self):
        sub, m = mkmain(self.final, quantum=100)
        if self.NEW == BOOT:
            ret, _, r = m.update(APP_ICOM, AUX1, stub_kind=1, boot_ref=BOOT, flags=F_NO_RETRY)
            self.assertEqual(ret, 0, m.lines)
            self.assertEqual(sub.flash_image(), STOCK)
            self.assertEqual(identity(sub), b'120E00')
        else:
            ret, _, r = m.update(DIAG, OSTUB, boot_ref=self.NEW, flags=F_NO_RETRY)
            self.assertEqual(ret, 0, m.lines)
            self.assertEqual(r['boot_crc_before'], crc(self.NEW))
            self.assertEqual(sub.flash_image(), self.NEW + DIAG)
            self.assertEqual(identity(sub), b'O705D1')


class IcomToOpen(Replacement, unittest.TestCase):
    OLD, NEW = BOOT, BL_A


class OpenToIcom(Replacement, unittest.TestCase):
    OLD, NEW = BL_A, BOOT


class OpenAToOpenB(Replacement, unittest.TestCase):
    OLD, NEW = BL_A, BL_B


class MainSideJobBuilder(unittest.TestCase):
    """subprog/subbl_job.c (compiled for the RZ/A1H) builds the same image as tools/mkbbw.py"""

    def build_c(self, code, old, new):
        sub, m = mkmain(blank_app())
        m.put(0x20210000, code); m.put(0x20220000, old); m.put(0x20230000, new)
        ret, _, _ = m.call(op=4, image=0x20210000, image_len=len(code), stub=0x20220000, boot_ref=0x20230000,
                           work=0x20240000)
        return ret, m.get(0x20240000, 0xE000) if ret == 0 else None

    def test_same_bytes_as_the_reference_for_every_direction(self):
        for old, new in ((BOOT, BL_A), (BL_A, BOOT), (BL_A, BL_B), (BL_B, BL_A), (BOOT, BL_B)):
            ret, out = self.build_c(BBW_CODE, old, new)
            self.assertEqual(ret, 0)
            self.assertEqual(out, mkbbw.build(BBW_CODE, old, new))

    def test_refusals(self):
        bad = bytearray(BL_A); bad[0x500] ^= 1
        self.assertEqual(self.build_c(BBW_CODE, BL_A, BL_A)[0], -53)
        self.assertEqual(self.build_c(BBW_CODE, BOOT, bytes(bad))[0], -52)
        self.assertEqual(self.build_c(BBW_CODE, BOOT[:0x1000] + bytes(0x1000), BL_A)[0], -51)
        self.assertEqual(self.build_c(BBW_CODE[:-0x100], BOOT, BL_A)[0], -50)


class JobRefusals(unittest.TestCase):
    def test_bbw_refuses_a_job_for_another_region_and_writes_nothing(self):
        job = mkbbw.build(BBW_CODE, BL_B, BL_A)                   # made for B, radio has ICOM's
        sub = SubMcu(BOOT + job)
        sub.run(300_000_000)
        self.assertEqual(sub.flash_image()[:0x2000], BOOT)
        self.assertEqual(sub.flash_image()[0xFF80:], bytes(0x80))
        self.assertTrue(in_updater(sub))

    def test_bbw_with_a_damaged_image_writes_nothing(self):
        job = bytearray(mkbbw.build(BBW_CODE, BOOT, BL_A))
        job[0xC200 - 0x2000 + 0x123] ^= 1                         # the new region inside the job
        sub = SubMcu(BOOT + bytes(job))
        sub.run(300_000_000)
        self.assertEqual(sub.flash_image()[:0x2000], BOOT)
        self.assertTrue(in_updater(sub))


if __name__ == '__main__':
    unittest.main(verbosity=2)
