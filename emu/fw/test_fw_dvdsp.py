#!/usr/bin/env python3
"""Emulation tests of the DV-DSP coprocessor, phase 1 (main/firmware/rtcore/dvdsp.c, docs/DVDSP.md): group `fw`, suite `fw-dvdsp`.

    scripts/dk.sh test python3 -u emu/fw/test_fw_dvdsp.py [test ...]          (after dsp-dv/build.sh and scripts/build_fw.sh)

The product firmware on the receiver rig (rxrig: our FPGA + IF-DSP + open sub-CPU), with the DV side of the board replaced:
  FPGA   the DV boot buffer of OWN21D (fpga/rtl/dvboot.v) as the firmware sees it: RSPI3 words AD (address / serve / clear) and AC
         (three bytes), writes ignored while serving, the stock boot-select word 3 serves as well; IC553 is never routed to the C5517
  C5517  build/dvdsp/dvsim: the C55x core + C5517 model booting WHATEVER the buffer holds when DRESDD is released (one process per
         release); McSPI = RSPI0 byte for byte at the firmware's own bit rate and times, GP15 = DSP_REQ, GP17 = DSP_DEMP, DSP_PD = GP16 +
         INT0. A process that is not started (no release, buffer not serving) answers nothing: FF, REQ / DEMP low (pull-downs).
Cases: default power-on = C5517 held in reset, no buffer word, no boot (through RX start and the console); `dvdsp on` loads the
program (the buffer content = O705DV13.BIN byte for byte), boots it, HELLO; ping; bench (echo integrity, throughput at 8 and 10
Mbit/s); busy (collected by the main loop, cycle count); sleep / wake (the core idles); clock 98; a corrupted byte on the wire (CRC
error, abort, next request fine); off; a receiver restart puts it back in reset; `on` refused without the receiver; the USB console
command; every case: no violation of the board policy, no EEPROM write, no transmit."""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "dvdsp")); sys.path.insert(0, os.path.join(EMU, "diag"))
import test_fw_boot as tb, rxrig
import dvlink as L
import dspfpga

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
SCR = 0x206C0000
RES = {}
DVIMG = open(L.FWIMG, "rb").read()



class DvBuf:
    """the FPGA's DV boot buffer (dvboot.v, OWN21E): 4 KiB, words AD 0f 0000 (serve / clear) and AE 0a aa dd (one byte at its address);
    the counters of debug words 51 / 55 / 56. Test knobs: drop = index of an AE word the FPGA misses (a lost word), flip = buffer
    address whose byte is changed after the check (a damaged boot read)."""
    def __init__(self, fb):
        self.fb = fb; self.buf = bytearray(4096); self.serve = False; self.words = []; self.ignored = 0
        self.wcount = self.wsum = self.wasum = 0; self.n_ac = 0; self.drop = None; self.flip = None
    def serving(self): return self.serve or self.fb.mux == 3
    def word(self, w):
        op = w >> 24
        if op == 0xAD:
            self.words.append(w); self.serve = bool(w & 0x10000)
            if w & 0x20000: self.wcount = self.wsum = self.wasum = 0
        elif op == 0xAE:
            self.words.append(w); self.n_ac += 1
            if self.drop is not None and self.n_ac == self.drop: return
            if self.serving(): self.ignored += 1; return
            a = (w >> 8) & 0xFFF
            self.buf[a] = w & 0xFF
            self.wcount += 1; self.wsum = (self.wsum + (w & 0xFF)) & 0xFFFF; self.wasum = (self.wasum + a) & 0xFFFF
    def image(self):
        b = bytearray(self.buf)
        if self.flip is not None: b[self.flip] ^= 0x10
        return bytes(b)


class OwnDv(dspfpga.Dv):
    """our program on the C55x model, booted from the buffer at each reset release; no_clock = the C5517 never runs (no MCLK)"""
    def __init__(self, board, buf):
        self.buf = buf; self.sim = None; self.starts = []; self.corrupt_at = None; self.xfers = 0; self.q_t = -1.0; self.q_v = (0, 0)
        self.no_clock = False; self.spi = dict(sck=0, frames=0, cs=0, first=0, last=0, fetched=0)
        dspfpga.Dv.__init__(self, board)
    def reset(self):
        dspfpga.Dv.reset(self)
        if getattr(self, "sim", None): self.last_stats = self.sim.stats(); self.sim.close()
        self.sim = None; self.t0 = None; self.last = 0.0
    def release(self):
        self.state = "rom"; self.b.ev("dv", "reset released: boot ROM (SPI boot from the FPGA buffer)")
    def _tick(self):
        if self.state != "rom" or self.no_clock or not (self.b.rails and self.b.fpga.user and self.buf.serving()): return
        img = self.buf.image()
        self.sim = L.DvSim(img); self.t0 = self.b.now(); self.last = 0.0
        sp = self.spi; nb = self.sim.boot_bytes
        sp["frames"] += 1; sp["cs"] += 1; sp["sck"] += 8 * (4 + nb); sp["fetched"] += nb; sp["last"] = 0x03000000
        if sp["frames"] == 1: sp["first"] = 0x03000000
        self.starts.append(dict(t=self.t0, image=img, booted=self.sim.booted))
        self.state = "run" if self.sim.booted else "dead"
        self.b.ev("dv", "C55x model started from the buffer: %s" % ("boots" if self.sim.booted else "no 09AA, the ROM keeps trying"))
    def _t(self):
        t = max(self.b.now() - self.t0, self.last); self.last = t; return t
    def xfer(self, bits, v):
        self._tick()
        if self.state != "run": return 0xFF
        out = self.sim.xfer(self._t(), v); self.xfers += 1; self.q_t = -1.0
        if self.corrupt_at is not None and self.xfers == self.corrupt_at: out ^= 0x40          # one bit flipped on DSP_SI
        return out
    def _q(self):
        self._tick()
        if self.state != "run": return (0, 0)
        t = self._t()
        if t - self.q_t >= 2e-6: self.q_v = self.sim.query(t); self.q_t = t        # (a pin poll every few cycles: 2 us resolution)
        return self.q_v
    def req(self): return self._q()[0]
    def demp(self): return self._q()[1]
    def set_pd(self, level):
        self.pd = level
        if self.state == "run": self.sim.pd(self._t(), level); self.q_t = -1.0


def dbg_word(b, a):
    """OWN21E's debug block (dbg_port.v) as far as dvdsp.c reads it: ID, VERSION, route, MCLK, the DV boot words 50..59"""
    fb, buf, sp = b.dspfpga, b.dvbuf, b.dvdsp.spi
    if a == 0: return 0x705DF0D1
    if a == 1: return 0x46441708                     # OWN22A (OWN21E 46441608)
    if a == 4: return fb.mux & 3
    if a == 14: return int(fb.now() * 12288000) & 0xFFFFFFFF
    if a == 50: return sp["fetched"] & 0xFFFFFFFF
    if a == 51: return buf.wasum
    if a in (52, 53, 54): return sp["last"] if a == 52 else 0 if a == 53 else sp["first"]
    if a == 55: return ((sp["cs"] & 0xFFFF) << 16) | (sp["frames"] & 0xFFFF)
    if a == 56: return ((buf.wcount & 0xFFFF) << 16) | buf.wsum
    if a == 57: return (buf.serving() << 31) | ((fb.mux == 3) << 30) | (buf.serve << 29) | (0x03 << 16 if sp["frames"] else 0) | (sp["fetched"] & 0xFFFF)
    if a == 59: return sp["sck"] & 0xFFFFFFFF
    return 0


def setup_dv(s):
    b = s.board; fb = b.dspfpga
    buf = DvBuf(fb)
    dv = OwnDv(fb, buf)
    fb.dv = dv; fb.rspi0.dev = dv; b.dvdsp = dv; b.dvbuf = buf
    # the A9 read-out of our design (emu/diag/bootrig.py Disc in "own" mode, with this design's words)
    d = fb.disc
    d.own = lambda: True
    d.active = lambda: fb.rails and fb.fpga.conf_done
    d.ext = lambda: True
    d.rd = lambda a: dbg_word(b, a)
    app0 = fb.other_words.append
    def append(w):
        if w >> 24 in (0xAD, 0xAE): buf.word(w)
        app0(w)
    fb.other_words.append = append
    def demp():
        fb.sync()
        return dv.demp() if fb.rails else 0
    b.ext[(3, 7)] = demp
    edge0 = fb._edge
    def edge(n, old, new):
        edge0(n, old, new)
        if n == "DSP_PD" and fb.rails: dv.set_pd(1 if new == 1 else 0)
    fb._edge = edge


def session(run=True):
    return rxrig.session(after=setup_dv, run=run)


def con(s, args, max_seconds=600):
    s.m.uc.mem_write(SCR, args.encode() + b"\0")
    s.m.call("dvdsp_console", SCR, SCR + 0x100, 1800, max_seconds=max_seconds)
    return s.m.mem(SCR + 0x100, 1800).split(b"\0")[0].decode(errors="replace")


def dresdd_driven_low(s): return s.board.dspfpga.pin_out("DRESDD") == 0


def clean(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(all(not e.writes for e in s.board.eeproms if getattr(e, "addr", 0) not in (0x51, 0x53)), "EEPROM outside block S written", bad)
    ok(not s.board.sub.txs and not s.board.tx_seen, "transmit seen", bad)
    ok(not any((w >> 24) == 0x02 and (w & 0x30) == 0x30 for w in s.board.dspfpga.words), "boot select 3 sent (the stock route of ICOM's DV boot)", bad)


def up(s, bad, rate=None):
    t = con(s, "on" + (" %d" % rate if rate else ""))
    ok(t.startswith("dvdsp: up: 'open705-dv 1.3 20261219'"), "dvdsp on: %r" % t, bad)
    return t


@test
def t_default(bad):
    """power-on and RX start: the C5517 stays in reset (DRESDD driven low), no AD / AE word, no boot; `dvdsp status` = off"""
    s = session()
    s.run_for(1.0)
    b = s.board
    ok(dresdd_driven_low(s), "DRESDD not driven low after the receiver start", bad)
    ok(not b.dvbuf.words, "FPGA DV buffer words before any dvdsp command: %s" % [hex(w) for w in b.dvbuf.words[:4]], bad)
    ok(not b.dvdsp.starts, "the C5517 booted without a command", bad)
    t = con(s, "status")
    ok("off (C5517 held in reset)" in t and "DRESDD driven low" in t, "status %r" % t, bad)
    t = con(s, "ping")
    ok("off" in t and not b.dvdsp.starts, "ping while off: %r" % t, bad)
    clean(s, bad)


@test
def t_on(bad):
    """on: the buffer gets O705DV13.BIN byte for byte (AD 02 0000, one AE word per byte at its address, the FPGA count / sums checked, AD 01 0000), the reset is released, the program boots from
    the buffer, RDY, serving off again, HELLO; then ping"""
    s = session(); b = s.board
    t0 = s.m.t()
    t = up(s, bad)
    RES["on"] = t; RES["on_s"] = round(s.m.t() - t0, 3)
    ok(re.search(r"REQ start signature: H@\d+ms L@\d+ms H@\d+ms", t) is not None, "start signature in the answer: %r" % t[-160:], bad)
    st = b.dvdsp.starts
    ok(len(st) == 1 and st[0]["booted"], "starts %s" % [(x["t"], x["booted"]) for x in st], bad)
    ok(st and st[0]["image"][:len(DVIMG)] == DVIMG and st[0]["image"][len(DVIMG):] == bytes(4096 - len(DVIMG)) or
       (st and st[0]["image"][:len(DVIMG)] == DVIMG), "buffer differs from O705DV13.BIN", bad)
    w = b.dvbuf.words
    ok(w and w[0] == 0xAD020000 and w[-1] == 0xAD000000 and 0xAD010000 in w and sum(1 for x in w if x >> 24 == 0xAE) == len(DVIMG) and "(verified in the FPGA)" in RES.get("on", ""),
       "buffer words: first %s last %s, %d AE" % (hex(w[0]) if w else None, hex(w[-1]) if w else None, sum(1 for x in w if x >> 24 == 0xAE)), bad)
    ok(not b.dvbuf.serve, "the buffer still serves after the boot", bad)
    ok(not dresdd_driven_low(s), "DRESDD still low after on", bad)
    t = con(s, "ping")
    m = re.search(r"answered in (\d+) us", t)
    ok(m is not None, "ping: %r" % t, bad)
    RES["ping_us"] = int(m.group(1)) if m else None
    t = con(s, "status")
    ok("dvdsp: up" in t and "boots 1" in t, "status %r" % t, bad)
    RES["status"] = t
    clean(s, bad)


@test
def t_bench(bad):
    """bench: 4 x 4096-byte echoes at 8 Mbit/s and at 10 (10.67) Mbit/s, 3 x 1000 at 4 Mbit/s: no bad echo; throughput"""
    s = session()
    up(s, bad)
    for rate, n, cnt in ((8, 4096, 4), (10, 4096, 4), (4, 1000, 3)):
        t = con(s, "rate %d" % rate)
        t = con(s, "bench %d %d" % (n, cnt))
        m = re.search(r"(\d+) bad, (\d+) us, (\d+) kB/s each way", t)
        ok(m is not None and m.group(1) == "0", "bench %d x %d at %d Mbit/s: %r" % (cnt, n, rate, t), bad)
        if m: RES["bench_%dM_kBps_each_way" % rate] = int(m.group(3)); RES["bench_%dM_us_%dx%d" % (rate, cnt, n)] = int(m.group(2))
    t = con(s, "status")
    ok("CRC errors 0, link errors 0" in t, "errors after the benches: %r" % t, bad)
    clean(s, bad)


@test
def t_busy(bad):
    """busy 40: started, the console free at once, the main loop collects the reply; cycles = MACs + loop overhead"""
    s = session()
    up(s, bad)
    t = con(s, "busy 40")
    ok("BUSY started" in t, "busy: %r" % t, bad)
    t = con(s, "ping")
    ok("still running" in t, "ping during BUSY: %r" % t, bad)
    s.run_for(0.3)
    t = con(s, "status")
    m = re.search(r"busy (\d+) done: (\d+) cycles, (\d+) MACs, (\d+) ms", t)
    ok(m is not None and m.group(1) == "1" and int(m.group(3)) <= int(m.group(2)) <= int(m.group(3)) * 1.01 + 5000,
       "busy result: %r" % t, bad)
    if m: RES["busy_cycles"] = int(m.group(2)); RES["busy_macs"] = int(m.group(3)); RES["busy_ms_seen"] = int(m.group(4))
    ok("answered" in con(s, "ping"), "ping after BUSY", bad)
    clean(s, bad)


@test
def t_sleep(bad):
    """sleep: the core idles (idle cycles of the model), RDY low; wake = DSP_PD pulse: RDY, ping"""
    s = session(); dv = s.board.dvdsp
    up(s, bad)
    t = con(s, "sleep")
    ok("asleep" in t, "sleep: %r" % t, bad)
    st0 = dv.sim.stats()
    s.run_for(0.2)
    dv.req()
    st1 = dv.sim.stats()
    frac = (st1["idle_cycles"] - st0["idle_cycles"]) / max(1, st1["cycles"] - st0["cycles"])
    ok(st1["idle"] == 1 and frac > 0.95, "asleep: idle %s, idle fraction %.3f" % (st1["idle"], frac), bad)
    RES["sleep_idle_fraction"] = round(frac, 4)
    t = con(s, "ping")
    ok("asleep" in t, "ping while asleep: %r" % t, bad)
    t = con(s, "wake")
    ok("awake" in t, "wake: %r" % t, bad)
    ok("answered" in con(s, "ping"), "ping after wake", bad)
    clean(s, bad)


@test
def t_clock(bad):
    """clock 98 -> the model's SYSCLK 98.304 MHz, bench at 10 Mbit/s still clean; clock 122 back"""
    s = session(); dv = s.board.dvdsp
    up(s, bad)
    t = con(s, "clock 98")
    ok("98.304" in t and abs(dv.sim.stats()["sysclk"] - 98304000) < 1, "clock 98: %r" % t, bad)
    con(s, "rate 10")
    t = con(s, "bench 4096 2")
    ok(" 0 bad" in t, "bench at 98 MHz / 10 Mbit/s: %r" % t, bad)
    t = con(s, "clock 122")
    ok("122.8" in t, "clock 122: %r" % t, bad)
    clean(s, bad)


@test
def t_corrupt(bad):
    """one bit flipped on DSP_SI in a reply: the firmware's CRC check fails, it pulses DSP_PD (abort) and repeats the request (radio
    run 4: CRC errors at 16 Mbit/s), so the ping still answers; the counters show it"""
    s = session(); dv = s.board.dvdsp
    up(s, bad)
    dv.corrupt_at = dv.xfers + 7 + 5 + 10         # inside the payload of the next HELLO reply
    t = con(s, "ping")
    ok("answered" in t, "ping with one damaged reply (retry): %r" % t, bad)
    t = con(s, "ping")
    ok("answered" in t, "ping after the abort: %r" % t, bad)
    t = con(s, "status")
    ok("CRC errors 1" in t and "aborts 1" in t and "retries 1" in t, "counters: %r" % t, bad)
    clean(s, bad)


@test
def t_off(bad):
    """off: DRESDD driven low (the model's process ends), the buffer not serving, RSPI0 off; on again boots again"""
    s = session(); b = s.board
    up(s, bad)
    t = con(s, "off")
    ok("off" in t and dresdd_driven_low(s) and b.dvdsp.state == "reset", "off: %r, DRESDD low %s, model %s" % (t, dresdd_driven_low(s), b.dvdsp.state), bad)
    ok(not b.dvbuf.serving(), "buffer serving after off", bad)
    ok(b.cpg.r.get(0xFCFE043C, 0xFF) & 0x80, "RSPI0 module clock still on", bad)
    up(s, bad)
    ok(len(b.dvdsp.starts) == 2, "second boot: %d starts" % len(b.dvdsp.starts), bad)
    con(s, "off")
    clean(s, bad)


@test
def t_restart(bad):
    """a receiver restart reconfigures the FPGA: the idle set drives DRESDD low; dvdsp notices (off), on works again"""
    s = session(); b = s.board
    up(s, bad)
    r = s.m.call("rx_restart", 4, max_seconds=900)
    rxrig.wait_rx(s)
    s.run_for(0.5)
    t = con(s, "status")
    ok(dresdd_driven_low(s) and "off (C5517 held in reset)" in t, "after rx restart: DRESDD low %s, %r" % (dresdd_driven_low(s), t), bad)
    up(s, bad)
    clean(s, bad)


@test
def t_norx(bad):
    """on without the receiver (RX_STOP first): refused, no word, the C5517 stays in reset"""
    s = session()
    import fwrig as F
    from fwrig import Port
    p = Port(s)
    st, d, ans = p.call(F.RX_STOP)
    s.run_for(0.3)
    t = con(s, "on")
    ok("receiver is not running" in t and not s.board.dvbuf.words and not s.board.dvdsp.starts, "on without RX: %r" % t, bad)
    clean(s, bad)


@test
def t_lostword(bad):
    """the FPGA misses one AE word: the count / sum check fails, the reset is NOT released, nothing boots"""
    s = session(); b = s.board
    b.dvbuf.drop = 100
    t = con(s, "on")
    ok("FAILED (C5517 kept in reset): FPGA buffer check" in t and not b.dvdsp.starts and dresdd_driven_low(s), "lost word: %r" % t, bad)
    RES["lostword"] = t
    clean(s, bad)


@test
def t_noboot(bad):
    """the C5517 never runs (no clock): no RDY, signature 'never started', the FPGA words show RBT_CK_DV rises 0"""
    s = session(); b = s.board
    b.dvdsp.no_clock = True
    t = con(s, "on")
    ok("never started" in t and "RBT_CK_DV rises 0" in t and dresdd_driven_low(s), "no boot: %r" % t, bad)
    RES["noboot"] = t
    t = con(s, "diag")
    ok("buffer: 2874 bytes written" in t and re.search(r"MCLK \+12[0-9]{5} ", t), "diag: %r" % t, bad)
    RES["diag_noboot"] = t
    clean(s, bad)


@test
def t_badread(bad):
    """the C5517 reads a damaged byte (after the check): our program's self-check -> REQ toggles, the console says so"""
    s = session(); b = s.board
    b.dvbuf.flip = 18 + 0x700
    t = con(s, "on")
    ok("self-check FAILED" in t and "RBT_CK_DV rises" in t and dresdd_driven_low(s), "bad read: %r" % t, bad)
    RES["badread"] = t
    clean(s, bad)


@test
def t_console(bad):
    """the USB console command (help line, status)"""
    s = session()
    import test_fw_console as tc
    tc.connect(s)
    t = tc.cmd(s, "help")
    ok("dvdsp on" in t, "help without dvdsp", bad)
    t = tc.cmd(s, "dvdsp status")
    ok("dvdsp: off (C5517 held in reset)" in t, "console dvdsp status: %r" % t[-300:], bad)
    # radio run 3: `dvdsp on` over the console printed nothing - the whole answer must come back, also via `last` and the log
    t = tc.cmd(s, "dvdsp on", insns=8_000_000_000)
    ok("dvdsp: up: 'open705-dv 1.3 20261219'" in t and "REQ start signature" in t, "console dvdsp on: %r" % t[-400:], bad)
    RES["console_on"] = t[-300:]
    t = tc.cmd(s, "dvdsp last")
    ok("dvdsp: up:" in t, "dvdsp last: %r" % t[-300:], bad)
    t = tc.cmd(s, "log")
    ok("dvdsp on: dvdsp: up:" in t, "the answer is not in the RAM log", bad)
    t = tc.cmd(s, "dvdsp ping")
    ok("answered" in t, "console ping: %r" % t[-200:], bad)
    clean(s, bad)


def main(argv):
    names = argv or list(TESTS)
    fails = 0
    for n in names:
        bad = []
        t0 = time.time()
        try: TESTS[n](bad)
        except Exception as e:
            import traceback; traceback.print_exc(); bad.append("exception %r" % e)
        print("%-8s %s (%.0f s)%s" % (n, "PASS" if not bad else "FAIL", time.time() - t0, "".join("\n    - " + b for b in bad)), flush=True)
        fails += bool(bad)
    print("results: " + json.dumps(RES))
    print("fw-dvdsp: %d / %d passed" % (len(names) - fails, len(names)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
