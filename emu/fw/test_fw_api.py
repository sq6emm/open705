#!/usr/bin/env python3
"""Emulation tests of the RT-core <-> application API transport of the product firmware (main/firmware/api/ring.c, main/firmware/api/api.c,
main/firmware/rtcore/rtcore.c): group `fw`, suite `fw-api` (docs/PRODUCT_FW_PLAN.md 5.1, docs/API.md 3-5).

    scripts/dk.sh test python3 emu/fw/test_fw_api.py [test ...]

Cases: the ring code itself (called in the image: init limits, full / drops, order, the 2^32 wrap of the counters); a command
and its ACK; sequence numbers and ACK order over many ring wraps; every kind of invalid message (length, type, version,
ranges, TX ban); a fuzz run of random messages that must never fault and must get exactly one ACK each, in order; the
application's own pair (HELLO, EV_BOOT twice, LCD_FLIP into the front buffer, nothing dropped); the layer boundary (grep of
main/firmware/app, the undefined symbols of the app objects, and `make boundary` failing on a planted include). Every case also checks:
no violation of the board policy, no CPU exception, the watchdog never fired."""
import json, os, random, re, struct, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import test_fw_boot as tb
import fwrig as F
from fwrig import Port

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
SCR = 0x206C0000                                        # free RAM in the rings area (the image's rings end at ~0x20506300; M3: 0x20600000-0x2064B07F is the IQ ring)


def new(**kw):
    s = tb.session(**kw)
    s.run_for(0.05)
    return s

def sane(s, bad):
    m = s.m
    ok(not m.violations, "violations: %s" % m.violations[:4], bad)
    ok(not getattr(m, "exc_log", None), "CPU exceptions: %s" % [(k, "%08x" % p) for k, p, a in getattr(m, "exc_log", [])[:3]], bad)
    ok(s.wdt_reset_at is None and not s.board.wdt.fired, "watchdog fired at %s" % s.wdt_reset_at, bad)
    ok(s.u32("main_loop_running") == 1, "main loop not running", bad)
    ok("FAULT" not in s.ram_log(), "fault in the log: %s" % [l for l in s.ram_log().splitlines() if "FAULT" in l][:2], bad)


@test
def t_ring_unit():
    """the ring code in the image (o705_ring_* called directly on a scratch ring): init refuses slot counts that are not a
    power of two / out of range and bad slot sizes; put refuses lengths outside 8..slot_size; a full ring refuses and counts the
    drop; messages come out in order with their bytes; a slot whose length field is bad is taken and reported (BADLEN) with its
    header; a damaged header is refused; the counters wrap at 2^32 without losing or reordering a message"""
    s = new(); bad = []; c = s.m.call; uc = s.m.uc
    msg = 0x206D0000; buf = 0x206D1000
    def i32(v): return v - (1 << 32) if v & 0x80000000 else v
    for n, sz, want in ((0, 256, -3), (5, 256, -3), (8192, 256, -3), (4, 4, -3), (4, 258, -3), (4, 260, -3), (4, 256, 0), (1, 8, 0)):
        r = i32(c("o705_ring_init", SCR, n, sz)); ok(r == want, "init(%d, %d) = %d, want %d" % (n, sz, r, want), bad)
    ok(i32(c("o705_ring_init", SCR, 4, 64)) == 0, "init 4 x 64", bad)
    def put(seq, ln=None, extra=b""):
        m = F.HDR.pack(ln if ln is not None else 8 + len(extra), 0x0004, seq) + extra
        uc.mem_write(msg, m)
        return i32(c("o705_ring_put", SCR, msg, ln if ln is not None else len(m)))
    def get():
        r = i32(c("o705_ring_get", SCR, buf, 256))
        return r, bytes(s.m.mem(buf, max(r, 8))) if r else b""
    ok(put(1, 7) == -2 and put(1, 65) == -2, "bad lengths taken", bad)
    for k in range(4): ok(put(10 + k, extra=bytes([k]) * (4 * k)) == 0, "put %d" % k, bad)
    ok(put(99) == -1, "5th put into 4 slots not refused", bad)
    ok(struct.unpack("<I", s.m.mem(SCR + 24, 4))[0] == 1, "drop not counted", bad)
    ok(struct.unpack("<II", s.m.mem(SCR + 16, 8)) == (4, 0), "head / tail after 4 puts", bad)
    for k in range(4):
        r, b = get(); ln, ty, seq = F.HDR.unpack_from(b)
        ok(r == 8 + 4 * k and seq == 10 + k and b[8:r] == bytes([k]) * (4 * k), "get %d: r %d seq %d" % (k, r, seq), bad)
    ok(get()[0] == 0, "empty ring gave a message", bad)
    # a slot with a bad length field (written by a broken producer): taken, BADLEN, its header handed out
    ok(put(77) == 0, "put 77", bad)
    uc.mem_write(SCR + 32 + (4 % 4) * 64, struct.pack("<H", 300))
    r, b = get(); ok(r == -2 and F.HDR.unpack_from(b)[2] == 77, "bad slot: %d %s" % (r, b[:8].hex()), bad)
    ok(get()[0] == 0, "bad slot not taken", bad)
    # damaged header: nothing taken, nothing put
    uc.mem_write(SCR, b"\0\0\0\0"); ok(put(5) == -3 and get()[0] == -3, "damaged magic accepted", bad)
    # the 2^32 wrap: 40 messages through 4 slots starting 10 below the wrap
    c("o705_ring_init", SCR, 4, 64)
    uc.mem_write(SCR + 16, struct.pack("<II", 0xFFFFFFF6, 0xFFFFFFF6))
    got = []
    for k in range(40):
        ok(put(1000 + k, extra=struct.pack("<I", k)) == 0, "wrap put %d" % k, bad)
        if k % 3 == 2:
            while True:
                r, b = get()
                if r <= 0: break
                got.append(struct.unpack_from("<I", b, 8)[0])
    while True:
        r, b = get()
        if r <= 0: break
        got.append(struct.unpack_from("<I", b, 8)[0])
    h, t = struct.unpack("<II", s.m.mem(SCR + 16, 8))
    ok(got == list(range(40)) and h == t == (0xFFFFFFF6 + 40) & 0xFFFFFFFF, "wrap: got %s.. head %08x tail %08x" % (got[:12], h, t), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_ping_ack():
    """one command, one ACK on the same pair: PING -> ACK(seq, OK); the ACK's own header seq counts on; CAPS_GET -> ACK + EV_CAPS
    (receive range, API version); HELLO -> ACK + EV_HELLO with the build text "fw <version> <id>" """
    s = new(); bad = []; p = Port(s)
    st, d, ans = p.call(F.PING); ok(st == F.OK and not ans, "PING: %s %s" % (st, ans), bad)
    st, d, ans = p.call(F.CAPS_GET)
    caps = struct.unpack("<IIIHBB", ans[0][2]) if ans and ans[0][0] == F.EV_CAPS else None
    ok(st == F.OK and caps and caps[0] == 30000 and caps[1] == 470000000 and caps[3] == 0x0009, "CAPS: %s %s" % (st, caps), bad)
    st, d, ans = p.call(F.HELLO, F.hello())
    h = ans[0][2] if ans and ans[0][0] == F.EV_HELLO else b""
    ok(st == F.OK and h[:4] == struct.pack("<HH", 0x0009, 1) and re.match(rb"fw 20[0-9]{6}v[0-9]{2} ", h[4:]), "HELLO: %s %r" % (st, h), bad)
    seqs = [sq for ty, sq, pl in p.events]
    ok(seqs == sorted(seqs) and len(set(seqs)) == len(seqs), "event seqs not increasing: %s" % seqs, bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, hello=h[4:].rstrip(b"\0").decode(errors="replace"))


@test
def t_seq_order():
    """100 commands with arbitrary seq numbers (wrapping through 2^32) in bursts of up to 16: exactly one ACK each, in the order
    sent, carrying each command's seq; both rings wrapped several times; nothing dropped"""
    s = new(); bad = []; p = Port(s)
    seqs = [(0xFFFFFFC0 + 7 * k) & 0xFFFFFFFF for k in range(100)]
    k = 0
    while k < len(seqs):
        burst = random.Random(k).randint(1, 16)
        for sq in seqs[k:k + burst]: p.send(F.PING, seq=sq)
        k += burst
        s.run_for(0.02); p.drain()
    s.run_for(0.05); p.drain()
    acks = p.acks()
    ok([a[0] for a in acks] == seqs and all(a[1] == F.OK for a in acks), "acks %d of %d, first wrong: %s" % (len(acks), len(seqs),
       next(((i, a) for i, a in enumerate(acks) if i >= len(seqs) or a[0] != seqs[i]), None)), bad)
    cc, ec = p.cmd.counts(), p.ev.counts()
    ok(cc["head"] == cc["tail"] == 100 and ec["head"] >= 100 and cc["drops"] == 0 and ec["drops"] == 0, "rings: %s %s" % (cc, ec), bad)
    ok(s.u32("rt_ev_drops") == 0, "RT-core event drops %d" % s.u32("rt_ev_drops"), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, rings=dict(cmd=cc, ev=ec))


INVALID = [  # (what, raw message bytes or (type, payload), want status, want detail)
    ("unknown type", (0x0999, b""), F.EUNKNOWN, 0),
    ("RT-core type as a command", (0x8000, b"\0" * 8), F.EUNKNOWN, 0),
    ("PING with a payload", (F.PING, b"\0" * 4), F.EINVAL, 0),
    ("SET_FREQ short", (F.SET_FREQ, b"\0" * 4), F.EINVAL, 0),
    ("SETTINGS_PUT long", (F.SETTINGS_PUT, b"a=1".ljust(124, b"\0")), F.EINVAL, 0),
    ("header length 3", "len3", F.EINVAL, 0),
    ("header length 300", "len300", F.EINVAL, 0),
    ("LCD_FLIP outside", (F.LCD_FLIP, struct.pack("<4H", 400, 0, 100, 10)), F.EINVAL, 0),
    ("LCD_FLIP empty", (F.LCD_FLIP, struct.pack("<4H", 0, 0, 0, 10)), F.EINVAL, 0),
    ("BACKLIGHT 101", (F.BACKLIGHT, F.u8(101)), F.EINVAL, 0),
    ("LED 2", (F.LED, struct.pack("<BB2x", 0, 2)), F.EINVAL, 0),
    ("LED id 3", (F.LED, struct.pack("<BB2x", 3, 1)), F.ERANGE, 0),
    ("TX_ARM (ban)", (F.TX_ARM, struct.pack("<IIBB2x", 14000000, 14350000, 10, 1)), F.EDENIED, F.TXR_BAN),
    ("PTT on (ban)", (F.PTT, struct.pack("<BxH", 1, 500)), F.EDENIED, F.TXR_BAN),
    ("PTT heartbeat 1001", (F.PTT, struct.pack("<BxH", 1, 1001)), F.EINVAL, 0),
    ("PTT off", (F.PTT, struct.pack("<BxH", 0, 0)), F.OK, 0),
    ("TX_HEARTBEAT (ban)", (F.TX_HEARTBEAT, b""), F.EDENIED, F.TXR_BAN),
    ("TX_ABORT never refused", (F.TX_ABORT, b""), F.OK, 0),
    ("STREAM_OPEN kind 9", (F.STREAM_OPEN, struct.pack("<BBBxI", 9, 0, 0, 0)), F.EINVAL, 0),
    ("STREAM_OPEN scope, RX off", (F.STREAM_OPEN, struct.pack("<BBBxI", 1, 1, 1, 10)), F.ESTATE, 0),
    ("SETTINGS_GET not terminated", (F.SETTINGS_GET, b"x" * 120), F.EINVAL, 0),
    ("SETTINGS_GET bad key", (F.SETTINGS_GET, F.setting("Bad Key")), F.EINVAL, 0),
    ("SETTINGS_PUT no '='", (F.SETTINGS_PUT, F.setting("af")), F.EINVAL, 0),
    ("SETTINGS_PUT control char", (F.SETTINGS_PUT, F.setting("af=1\n2")), F.EINVAL, 0),
]

@test
def t_invalid():
    """every malformed / unknown / refused message gets its one ACK with the documented status (and detail), never a fault;
    a HELLO with another major makes every following command but HELLO / CAPS_GET EVERSION until a HELLO of our major"""
    s = new(); bad = []; p = Port(s); res = {}
    for what, m, want, wd in INVALID:
        if m == "len3": raw = F.HDR.pack(3, F.PING, 0x5003); p.raw(raw); seq = 0x5003
        elif m == "len300": raw = F.HDR.pack(300, F.PING, 0x5300) + b"\0" * 248; p.raw(raw); seq = 0x5300
        else: seq = p.send(m[0], m[1])
        s.run_for(0.03); p.drain()
        a = p.ack_of(seq)
        res[what] = a and (F.ST_NAME[a[1]] if a[1] < 13 else a[1], a[2])
        ok(a is not None and a[1] == want and a[2] == wd, "%s: ACK %s, want %s/%d" % (what, a, F.ST_NAME[want], wd), bad)
    # version: HELLO major 1 -> EVERSION (with EV_HELLO), then PING EVERSION, CAPS OK, HELLO major 0 -> OK, PING OK
    st, d, ans = p.call(F.HELLO, F.hello(0x0100)); ok(st == F.EVERSION and ans and ans[0][0] == F.EV_HELLO, "HELLO 1.0: %s" % st, bad)
    st, d, ans = p.call(F.PING); ok(st == F.EVERSION, "PING after HELLO 1.0: %s" % st, bad)
    st, d, ans = p.call(F.SET_AF, F.u8(1)); ok(st == F.EVERSION, "SET_AF after HELLO 1.0: %s" % st, bad)
    st, d, ans = p.call(F.CAPS_GET); ok(st == F.OK, "CAPS after HELLO 1.0: %s" % st, bad)
    st, d, ans = p.call(F.HELLO, F.hello(0x0001)); ok(st == F.OK, "HELLO 0.1: %s" % st, bad)
    st, d, ans = p.call(F.PING); ok(st == F.OK, "PING after HELLO 0.1: %s" % st, bad)
    # the application's pair is not affected by the aux pair's version
    ok(s.u32("rt_peer_major") == 0, "app port's major changed", bad)
    ok(len(p.acks()) == len(set(a[0] for a in p.acks())), "an ACK came twice", bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_fuzz():
    """2000 random messages (random header length 0..400, random type - known IDs, their neighbours and noise -, random payload)
    into the command ring: no CPU exception, no violation, the watchdog never fires, the main loop and the application keep
    running, and every message gets exactly one ACK, in order. (REBOOT_BL / POWER_OFF (v08: deep standby) / RX_START / SETTINGS_PUT are left out: they are
    legitimate commands that restart the image / start the receiver / write the store)"""
    s = new(); bad = []; p = Port(s); rnd = random.Random(705)
    known = [t for t in F.PAYLOAD if t not in (F.REBOOT_BL, F.POWER_OFF, F.RX_START, F.SETTINGS_PUT)]
    sent = []
    for i in range(2000):
        r = rnd.random()
        ty = rnd.choice(known) if r < 0.6 else (rnd.choice(known) + rnd.choice((-1, 1, 0x100, 0x8000))) & 0xFFFF if r < 0.8 else rnd.randrange(65536)
        if ty in (F.REBOOT_BL, F.POWER_OFF, F.RX_START, F.SETTINGS_PUT): ty = F.PING
        if rnd.random() < 0.7 and ty in F.PAYLOAD: pl = bytes(rnd.randrange(256) for _ in range(F.PAYLOAD[ty]))
        else: pl = bytes(rnd.randrange(256) for _ in range(rnd.randrange(0, 250)))
        ln = 8 + len(pl) if rnd.random() < 0.85 else rnd.randrange(0, 400)
        seq = 0x70000000 + i
        p.raw((F.HDR.pack(ln & 0xFFFF, ty, seq) + pl).ljust(8, b"\0"))
        sent.append(seq)
        if i % 12 == 11: s.run_for(0.01); p.drain()
    s.run_for(0.2); p.drain()
    acks = [a[0] for a in p.acks()]
    ok(acks == sent, "ACKs %d of %d; first mismatch at %s" % (len(acks), len(sent), next((i for i, (a, b) in enumerate(zip(acks, sent)) if a != b), len(acks))), bad)
    p.call(F.HELLO, F.hello())                          # (the fuzz may have sent a HELLO of another major: EVERSION then, rightly)
    st, d, ans = p.call(F.PING); ok(st == F.OK, "PING after the fuzz: %s" % st, bad)
    ok(s.u32("rt_ev_drops") == 0 and p.ev.counts()["drops"] == 0, "event drops %d" % s.u32("rt_ev_drops"), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, cmds=s.u32("rt_cmds"), bad_msgs=s.u32("rt_bad"))


@test
def t_app_pair():
    """the application's own pair: its HELLO answered (build text), EV_BOOT at start and again after confirm(), the screen drawn
    through LCD_FLIP into the front buffer (the splash, then the home screen once the receiver start has answered: row 11 drawn),
    no command refused, no event dropped"""
    s = new(); bad = []
    s.run_for(2.5)
    a = s.syms["app_m"]
    # struct app_model: o705_boot(44) have_boot boots | build[33] (+3 pad) have_hello | ...
    boots = struct.unpack("<i", s.m.mem(a + 48, 4))[0]
    build = s.m.mem(a + 52, 33).split(b"\0")[0].decode(errors="replace")
    have_hello = struct.unpack("<i", s.m.mem(a + 88, 4))[0]
    ok(have_hello == 1 and re.match(r"fw 20[0-9]{6}v[0-9]{2} ", build), "app HELLO: %d %r" % (have_hello, build), bad)
    ok(boots == 2, "EV_BOOT seen %d times (want 2: start + after confirm)" % boots, bad)
    fb = s.m.mem(0x20900000, 480 * 2)
    title = len(set(struct.unpack_from("<480H", s.m.mem(0x20900000 + 480 * 2 * 80, 480 * 2))))  # 20261215v06: the splash until the receiver is up ("open705": 20261220v77 the shared logo, row 80)
    ok(title > 1 and s.u32("gfx_flips") > 0 and s.u32("app_home_shown") == 0, "splash row 80 of the front buffer: %d colours, %d flips, home %d" % (title, s.u32("gfx_flips"), s.u32("app_home_shown")), bad)
    tb.run_to_home(s); s.run_for(0.3)                                                            # (this board: the RX start fails -> home screen)
    head = len(set(struct.unpack_from("<480H", s.m.mem(0x20900000 + 480 * 2 * 11, 480 * 2))))   # M1.5: the layout UI status bar text (row 11)
    ok(head > 1 and s.u32("app_home_shown") == 1, "row 11 of the front buffer: %d colours, %d flips" % (head, s.u32("gfx_flips")), bad)
    ok(s.u32("rt_ev_drops") == 0, "event drops %d" % s.u32("rt_ev_drops"), bad)
    app_cmd = F.Ring(s, s.syms["api_app_cmd"]).counts(); app_ev = F.Ring(s, s.syms["api_app_ev"]).counts()
    ok(app_cmd["drops"] == 0 and app_ev["drops"] == 0 and app_cmd["head"] - app_cmd["tail"] < 8 and app_ev["head"] - app_ev["tail"] < 8, "app rings %s %s" % (app_cmd, app_ev), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, app_cmd=app_cmd, app_ev=app_ev)


@test
def t_aux_ev_full():
    """a client that does not read its events: 40 commands, a 32-slot event ring - the RT-core stops taking commands while the
    event ring has no room for an ACK + an answer (nothing dropped, never a fault); once read, every ACK comes"""
    s = new(); bad = []; p = Port(s)
    for i in range(40): p.send(F.PING); s.run_for(0.005)
    s.run_for(0.05)
    ok(s.u32("rt_ev_drops") == 0 and p.ev.counts()["drops"] == 0, "drops %d / %d" % (s.u32("rt_ev_drops"), p.ev.counts()["drops"]), bad)
    ev = p.ev.counts(); ok(ev["head"] - ev["tail"] >= 30, "event ring not filled: %s" % ev, bad)
    for i in range(10): p.drain(); s.run_for(0.02)
    ok(len(p.acks()) == 40, "ACKs %d" % len(p.acks()), bad)
    st, d, ans = p.call(F.PING); ok(st == F.OK, "PING after: %s" % st, bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_boundary():
    """the layer boundary (PRODUCT_FW_PLAN 2.4): main/firmware/app includes only its own headers, api.h / o705api.h / <stdint.h> / <stdarg.h>, uses no register
    macro or peripheral address; the app objects reference no symbol outside the app, the API (api_cmd / api_event / o705_ring_*)
    and libgcc; `make boundary` fails when an app file includes an RT-core header"""
    import re
    bad = []; res = {}
    app = os.path.join(ROOT, "main", "firmware", "app")
    for f in sorted(os.listdir(app)):
        if not f.endswith((".c", ".h")): continue
        t = open(os.path.join(app, f)).read()
        for inc in re.findall(r'^\s*#\s*include\s*([<"][^>"]+[>"])', t, re.M):
            ok(inc in ('"app.h"', '"ui.h"', '"api.h"', '"o705api.h"', '"ui_fonts.h"', '"ui_builtin.h"', "<stdint.h>", "<stdarg.h>", '"dg.h"', '"fdv.h"', '"rade.h"', '"aprs.h"', '"dstar.h"', '"map.h"', '"splash.h"'), "%s includes %s" % (f, inc), bad)   # (20261218: + the APRS / D-STAR interface of dg/, the app's map.h; 20261220v77: main/common/splash.h, the start screen shared with the bootloader - data + drawing into the canvas)
        ok(not re.search(r"\bREG(8|16|32)\b|0xFC[0-9A-Fa-f]{6}|0xE8[0-9A-Fa-f]{6}", t), "%s uses a register macro / address" % f, bad)
    # M1.5: the app is many files: what the app objects together leave undefined must be the API and libgcc / mem* only
    objs = [os.path.join(os.environ.get("FW_BUILD") or os.path.join(ROOT, "build", "fw"), f[:-2] + ".o") for f in sorted(os.listdir(app)) if f.endswith(".c")]
    und = subprocess.run(["arm-none-eabi-nm", "-u"] + objs, capture_output=True, text=True).stdout
    dfn = subprocess.run(["arm-none-eabi-nm", "--defined-only"] + objs, capture_output=True, text=True).stdout
    own = set(l.split()[-1] for l in dfn.splitlines() if len(l.split()) == 3)
    syms = sorted(set(l.split()[-1] for l in und.splitlines() if l.strip().startswith("U")) - own)
    allowed = {"api_cmd", "api_event", "api_stream_get", "api_time_ms", "api_sample", "api_lcd_back", "memcpy", "memset", "memmove",
               "api_utc_get", "api_iq_ring", "api_time_us", "api_cycles", "api_file_read", "api_file_size", "inflate_dec", "memcmp", "strcmp", "strlen"} | {x for x in syms if x.startswith(("dg_", "fdv_", "rade_", "api_datv_", "api_accel_", "api_gnss_", "aprs_", "ax25_", "hdlc_", "afsk_", "gmsk_", "dstar_", "dprs_"))}     # (M3: main/firmware/dg/dg.h is the decoders' interface of the app; 20261218: aprs.h / dstar.h, the read-only file call, the shared inflate; 20261220: the MOTION / GPS screens' direct reads api_accel_* / api_gnss_*)
    syms_bad = [x for x in syms if x not in allowed and not x.startswith("__aeabi_")]
    res["undefined"] = syms
    ok(syms and not syms_bad, "app objects reference %s" % syms_bad, bad)
    # a planted include must fail the build's own check
    # (20261219: the whole main/ - the Makefile includes ../modules/modules.mk and ../codec2/codec2.mk)
    r = subprocess.run(["sh", "-c", "rm -rf /tmp/fwm && cp -r main /tmp/fwm && echo '#include \"rt.h\"' >> /tmp/fwm/firmware/app/home.c && make -s -C /tmp/fwm/firmware boundary"],
                       cwd=ROOT, capture_output=True, text=True)
    ok(r.returncode != 0 and "boundary: app/ reaches past main/firmware/api" in r.stdout + r.stderr, "planted include passed `make boundary`: %s" % (r.stdout + r.stderr)[-300:], bad)
    r = subprocess.run(["make", "-s", "-C", "main/firmware", "boundary"], cwd=ROOT, capture_output=True, text=True)
    ok(r.returncode == 0, "make boundary on the tree: %s" % (r.stdout + r.stderr)[-300:], bad)
    return dict(passed=not bad, bad=bad, res=res)


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-api/%-14s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL fw-api: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
