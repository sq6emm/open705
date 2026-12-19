#!/usr/bin/env python3
"""Our DV-DSP program (build/dvdsp/dvapp.bin, dsp-dv/dvapp.py) on the C55x core + C5517 model (build/dvdsp/dvsim), driven
by the reference CPU side of the link (emu/dvdsp/dvlink.py). No main-CPU firmware here: that is emu/fw/test_fw_dvdsp.py.

    scripts/dk.sh t-dvdsp python3 -u emu/dvdsp/test_dvdsp_sim.py [test ...]      (after dsp-dv/build.sh)

Cases: boot through the ROM model from the buffer image, RDY after the PLL start; HELLO fields; ECHO integrity for 0..4096
bytes of random data (A5 and FF inside) at 8 and 16 Mbit/s, throughput; bad CRC / unknown type / too long -> error frames
and the counters, the link still answering; DSP_PD abort in the middle of a request; BUSY: exact MAC result and cycle count
from timer 1; TIME against the simulated time; SLEEP: the core idles (idle cycles) with RDY low until the DSP_PD pulse;
CLOCK 98.304 MHz and back; the slowest combination (98 MHz core, 16 Mbit/s) still carries 4096-byte echoes; no image
(empty buffer) = no boot. Exit code 0 = all passed."""
import json, os, random, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import dvlink as L

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(c, what, bad):
    if not c: bad.append(what)
IMG = open(L.DVAPP, "rb").read()
RES = {}


def up(bitrate=8e6):
    s = L.DvSim(IMG)
    h = L.Host(s, bitrate)
    h.t = s.boot_ms / 1000.0
    return s, h


@test
def t_boot(bad):
    s, h = up()
    ok(IMG[:2] == b"\x09\xaa" and IMG[6:8] != b"\0\0", "boot table: register-configuration count 0 (SPRABP1A: 1 .. 65535)", bad)
    ok(s.booted, "no boot", bad)
    t0 = h.t
    ok(h.wait("rdy", 1, 0.05), "RDY not high within 50 ms of the boot", bad)
    RES["boot_ms"] = s.boot_ms; RES["rdy_after_boot_ms"] = round((h.t - t0) * 1e3, 3)
    st = s.stats()
    ok(abs(st["sysclk"] - 122800000) < 1, "SYSCLK %s, want 122.8 MHz" % st["sysclk"], bad)
    ok(st["halted"] == 0 and st["err"] == "-", "core halted: %s" % st, bad)
    ok(h.t - t0 >= 0.004, "RDY before the 4 ms PLL lock wait", bad)
    s.close()


@test
def t_hello(bad):
    s, h = up()
    ty, p = h.call(L.HELLO)
    f = L.hello_fields(p)
    ok(ty == 0x81 and len(p) == 40, "HELLO reply %02x len %d" % (ty, len(p)), bad)
    ok(f["version"] == "open705-dv 1.3 20261219", "version %r" % f["version"], bad)
    ok(f["maxpay"] == 4096 and f["clock"] == 2 and f["ticks"] > 0, "fields %s" % f, bad)
    ty, p = h.call(L.HELLO); f2 = L.hello_fields(p)
    ok(f2["frames"] == 2 and f2["ticks"] > f["ticks"], "second HELLO %s" % f2, bad)
    RES["hello"] = f2
    s.close()


@test
def t_echo(bad):
    rnd = random.Random(705)
    for rate in (8e6, 16e6):
        s, h = up(rate)
        tot = 0; ts = 0.0
        for n in (0, 1, 5, 64, 255, 256, 1000, 4096):
            d = bytes([0xA5, 0xFF, 0x00] + [rnd.randrange(256) for _ in range(n)])[:n]
            t0 = h.t
            ty, p = h.call(L.ECHO, d)
            ok(ty == 0x82 and p == d, "echo %d bytes at %.0f Mbit/s: %02x, %d bytes back%s" % (n, rate / 1e6, ty, len(p), "" if p == d else " (differs)"), bad)
            if n == 4096:
                dt = h.t - t0; RES["echo4096_%dM_ms" % (rate / 1e6)] = round(dt * 1e3, 3)
                RES["echo4096_%dM_kBps_each_way" % (rate / 1e6)] = round(4096 / dt / 1e3, 1)
        st = s.stats()
        ok(st["halted"] == 0, "halted %s" % st, bad)
        s.close()


@test
def t_errors(bad):
    s, h = up()
    raw = bytearray(L.frame(L.ECHO, 9, b"hello")); raw[-1] ^= 0x55
    h.seq = 8
    ty, p = h.call(0, raw=bytes(raw))
    ok(ty == L.ERR and p[0] == 1 and p[1] == L.ECHO, "bad CRC: %02x %s" % (ty, p.hex()), bad)
    ty, p = h.call(0x42, b"x")
    ok(ty == L.ERR and p[0] == 3 and p[1] == 0x42, "unknown type: %02x %s" % (ty, p.hex()), bad)
    big = bytes(4097)
    h.seq = 20
    raw = L.frame(L.ECHO, 21, big)
    ty, p = h.call(0, raw=raw)
    ok(ty == L.ERR and p[0] == 2 and p[2:4] == bytes([0x01, 0x10]), "length 4097: %02x %s" % (ty, p.hex()), bad)
    ty, p = h.call(L.HELLO); f = L.hello_fields(p)
    ok(f["crc_errors"] == 1 and f["other_errors"] == 2 and f["frames"] == 2, "counters after the errors: %s" % f, bad)
    s.close()


@test
def t_abort(bad):
    s, h = up()
    h.wait("rdy")
    raw = L.frame(L.ECHO, 1, bytes(range(200)))
    for b in raw[:50]: h._x(b)             # half a request, then the CPU gives up
    h.t += 1e-3
    ok(s.query(h.t)[0] == 0, "a reply to half a frame", bad)       # (the DSP still waits for the rest)
    h.abort()
    ok(h.wait("rdy", 1, 0.01), "RDY not back after the DSP_PD abort", bad)
    ty, p = h.call(L.ECHO, b"after abort")
    ok(ty == 0x82 and p == b"after abort", "echo after the abort: %02x %r" % (ty, p), bad)
    s.close()


@test
def t_busy(bad):
    s, h = up()
    n, k = 300, 1000
    ty, p = h.call(L.BUSY, struct.pack("<HH", n, k), limit=5.0)
    t0, t1, res = struct.unpack("<III", p)
    want = (n * k * 0x1234 * 0x0101) & 0xFFFFFFFF
    cyc = (t1 - t0) * 2
    ok(ty == 0x83 and res == want, "BUSY result %08x, want %08x" % (res, want), bad)
    ok(n * k <= cyc <= n * k * 1.05 + 2000, "BUSY %d cycles for %d MACs" % (cyc, n * k), bad)
    RES["busy_cycles"] = cyc; RES["busy_macs"] = n * k; RES["busy_ms"] = round(cyc / 122.8e3, 3)
    s.close()


@test
def t_time(bad):
    s, h = up()
    ty, p = h.call(L.TIME); a, clk = struct.unpack("<IH", p); ta = h.t
    h.t += 0.010
    ty, p = h.call(L.TIME); b, _ = struct.unpack("<IH", p); tb = h.t
    dt = (b - a) * 2 / 122.8e6
    ok(clk == 2 and abs(dt - (tb - ta)) < 0.0005, "timer %.6f s against %.6f s" % (dt, tb - ta), bad)
    s.close()


@test
def t_sleep(bad):
    s, h = up()
    ty, p = h.call(L.SLEEP)
    ok(ty == 0x85, "SLEEP reply %02x" % ty, bad)
    i0 = s.stats()["idle_cycles"]
    h.t += 0.050
    req, rdy = s.query(h.t)
    st = s.stats()
    idle = st["idle_cycles"] - i0
    ok(rdy == 0 and st["idle"] == 1, "not asleep: rdy %d idle %s" % (rdy, st["idle"]), bad)
    ok(idle > 0.9 * 0.050 * 122.8e6, "idle cycles %d in 50 ms" % idle, bad)
    RES["sleep_idle_fraction"] = round(idle / (0.050 * 122.8e6), 3)
    h.abort()
    ok(h.wait("rdy", 1, 0.01), "no wake-up on the DSP_PD pulse", bad)
    ty, p = h.call(L.ECHO, b"awake")
    ok(ty == 0x82 and p == b"awake", "echo after the wake-up", bad)
    s.close()


@test
def t_clock(bad):
    s, h = up(16e6)
    ty, p = h.call(L.CLOCK, struct.pack("<H", 1))
    ok(ty == 0x86 and struct.unpack("<H", p)[0] == 1, "CLOCK 1 reply %02x %s" % (ty, p.hex()), bad)
    ok(abs(s.stats()["sysclk"] - 98304000) < 1, "SYSCLK %s" % s.stats()["sysclk"], bad)
    d = bytes(random.Random(1).randrange(256) for _ in range(4096))
    t0 = h.t
    ty, p = h.call(L.ECHO, d)
    ok(p == d, "4096-byte echo at 98.304 MHz / 16 Mbit/s", bad)
    RES["echo4096_16M_98MHz_ms"] = round((h.t - t0) * 1e3, 3)
    ty, p = h.call(L.CLOCK, struct.pack("<H", 7))
    ok(ty == L.ERR and p[0] == 4, "CLOCK 7 accepted: %02x %s" % (ty, p.hex()), bad)
    ty, p = h.call(L.CLOCK, struct.pack("<H", 2))
    ok(abs(s.stats()["sysclk"] - 122800000) < 1, "back to 122.8 MHz", bad)
    s.close()


@test
def t_selfcheck(bad):
    """start signature (1.2): REQ high (entered), low during the 4 ms PLL lock wait, high (alive at the PLL clock), then low + RDY;
    a damaged code word: blink code 1 (one pulse, a long gap), RDY stays low"""
    s = L.DvSim(IMG); t0 = s.boot_ms / 1000.0
    tl = []; prev = None
    for i in range(500):
        r, y = s.query(t0 + 20e-6 * i)
        if (r, y) != prev: tl.append((round(20e-3 * i, 2), r, y)); prev = (r, y)
    pat = [(r, y) for _, r, y in tl]
    while pat and pat[0] == (0, 0): pat.pop(0)          # (before the first instruction)
    ok(pat[:4] == [(1, 0), (0, 0), (1, 0), (0, 1)], "start timeline (ms, REQ, RDY) %s, want H, L, H, RDY" % tl, bad)
    RES["start_timeline_ms"] = tl
    s.close()
    img = bytearray(IMG); img[18 + 0x700] ^= 0x10          # one bit of the code (header 8 + one register pair 4 + section header 6)
    s = L.DvSim(bytes(img)); t0 = s.boot_ms / 1000.0
    ok(s.booted, "the ROM did not load the damaged image (its 09AA table is intact)", bad)
    lv = [s.query(t0 + 0.005 + 10e-6 * i) for i in range(2000)]
    rises = [i for i in range(1, len(lv)) if lv[i][0] and not lv[i - 1][0]]
    gaps = [b - a for a, b in zip(rises, rises[1:])]
    ok(len(rises) >= 5 and min(gaps) > 100 and all(r == 0 for _, r in lv), "damaged code: rises %d, gaps %s (x 10 us), RDY %s: want one pulse per 1.7 ms burst" % (len(rises), gaps[:6], set(r for _, r in lv)), bad)
    RES["selfcheck_blink_period_us"] = gaps[:3]
    s.close()


@test
def t_latency(bad):
    """the McSPI slave's one-word MISO latency of the real chip (radio run 3: '00 a5 81 03 28'): with it the reply has one stale
    byte before A5 5A, without it none; both decode, 4096-byte echoes intact; a reader that takes the first byte as A5 (1.0..1.2)
    would have failed exactly as on the radio"""
    for lat, want in ((True, 1), (False, 0)):
        s = L.DvSim(IMG, latency=lat); h = L.Host(s, 8e6); h.t = s.boot_ms / 1000.0
        ty, p = h.call(L.HELLO)
        ok(ty == 0x81 and h.skipped == want, "latency %s: HELLO %02x, %d stale bytes (want %d)" % (lat, ty, h.skipped, want), bad)
        d = bytes(random.Random(3).randrange(256) for _ in range(4096))
        ty, p = h.call(L.ECHO, d)
        ok(p == d and h.skipped == want, "latency %s: echo intact %s, %d stale" % (lat, p == d, h.skipped), bad)
        s.close()
    s = L.DvSim(IMG, latency=True); h = L.Host(s, 8e6); h.t = s.boot_ms / 1000.0
    h.send(L.frame(L.HELLO, 1)); h.wait("req")
    first = bytes(h._x(0xFF) for _ in range(5))
    ok(first[0] != L.SOF and first[1:3] == b"\xa5\x5a", "with the latency the first clocked byte is stale: %s" % first.hex(), bad)
    RES["latency_first_bytes"] = first.hex()
    s.close()


@test
def t_noimage(bad):
    s = L.DvSim(bytes(4096))
    ok(not s.booted, "booted from an empty buffer", bad)
    s.close()


def main(argv):
    names = argv or list(TESTS)
    fails = 0
    for n in names:
        bad = []
        t0 = time.time()
        try: TESTS[n](bad)
        except Exception as e: bad.append("exception %r" % e)
        print("%-8s %s (%.1f s)%s" % (n, "PASS" if not bad else "FAIL", time.time() - t0, "".join("\n    - " + b for b in bad)))
        fails += bool(bad)
    print("results: " + json.dumps(RES))
    print("dvdsp-sim: %d / %d passed" % (len(names) - fails, len(names)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
