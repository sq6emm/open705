#!/usr/bin/env python3
"""Emulation tests of the product firmware's settings store (main/firmware/rtcore/eepcfg.c; docs/EEPROM_PRODUCT_SETTINGS.md 4-5, docs/API.md
6): group `fw`, suite `fw-settings`.

    scripts/dk.sh test python3 emu/fw/test_fw_settings.py [test ...]

The EEPROM is emu/fw/eeprom_model.Gt24Pair (two GT24C1024: 256-byte pages that wrap, 5 ms write cycle with ACK polling, ICOM's
area filled with a pseudo-random image). EVERY case ends with its check: not one byte outside block S (devices 0x51 / 0x53,
memory 0xF400..0xFBFF since 20261216v04) changed, and every write was one whole aligned page of S on 0x51 / 0x53 - else the case FAILS.

Images: the store's write path exists only in the EEP_WRITE_ENABLE=1 build (out/open705_fw_eepw.fwm, emulator only, never for
the radio); the radio image (EEP_WRITE_ENABLE=0) is tested to refuse every write and to leave the EEPROM's block alone.
Commands go in through the image's second ring pair (emu/fw/fwrig.Port), as the application sends its own."""
import json, os, re, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import test_fw_boot as tb
import fwrig as F
from fwrig import Port
import eeprom_model as E
import rig, testlib
from svcemu import SDCard

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
POLL_US = []                                        # eep_poll_us_max of every session checked by end()
ok = tb.ok
COPY, CFG_MAX = 0x800, 2032                     # 20261216v04: one S copy = 2 KiB (16-byte header + 2032 bytes of text)
EEPW = (os.environ.get("FW_FWM_EEPW") or os.path.join(ROOT, "out", "open705_fw_eepw.fwm"), os.environ.get("FW_BUILD_EEPW") or os.path.join(ROOT, "build", "fw_eepw"))
RADIO = (os.environ.get("FW_FWM") or os.path.join(ROOT, "out", "open705_fw.fwm"), os.environ.get("FW_BUILD") or os.path.join(ROOT, "build", "fw"))


def new(build=EEPW, halves=None, card="fat", files=None, absent=(), run=0.3, blhead=None):
    """a session of `build` with the GT24C1024 pair (content `halves` or the default image)"""
    rig.FWM, rig.BUILD = build
    box = {}
    def extra(s):
        pair = box["pair"] = E.Gt24Pair(s.board, halves).attach(s.board.riic[0])
        pair.absent = set(absent)
    kw = {}
    if card == "fat": kw["card"] = SDCard(testlib.mk_sd(files or {}, size_mb=64))
    elif card is None: kw["card"] = None
    else: kw["card"] = card
    s = tb.session(extra=extra, blhead=blhead, **kw)
    s.pair = box["pair"]; s.port = Port(s)
    s.run_for(run)
    for _ in range(60):                             # 20261216v03: the store writes only after confirm() (a crash-looping image never writes)
        if struct.unpack("<i", s.m.mem(s.syms["bl_confirm_result"], 4))[0] != -100: break
        s.run_for(0.1)
    return s

def local_sym(build, name):
    """address of a symbol from <build>/fw.sym (nm -n: local ones included), None = not in the image"""
    for l in open(os.path.join(build, "fw.sym")):
        p = l.split()
        if len(p) == 3 and p[2] == name: return int(p[0], 16)
    return None

def put(s, kv, t=0.05):
    """SETTINGS_PUT, then until the commit ran: 20261216v03 commits once per burst, 500 ms after the last change (eepcfg_poll);
    the commit's own result (eep_last_rc) replaces an OK ACK when a commit ran"""
    n0 = s.u32("eep_commit_runs")
    st, d = s.port.call(F.SETTINGS_PUT, F.setting(kv), t=t)[:2]
    for _ in range(40):
        if st != F.OK or s.u32("eep_commit_runs") != n0: break
        s.run_for(0.1)
    s.run_for(0.05)
    if st == F.OK and s.u32("eep_commit_runs") != n0: st = struct.unpack("<i", s.m.mem(s.syms["eep_last_rc"], 4))[0]
    return st, d
def put_many(s, kvs):
    """several SETTINGS_PUT in a burst (one commit, 500 ms after the last), then until that commit ran: its result"""
    n0 = s.u32("eep_commit_runs")
    for kv in kvs:
        st = s.port.call(F.SETTINGS_PUT, F.setting(kv), t=0.01)[0]
        if st != F.OK: return st
    for _ in range(60):
        if s.u32("eep_commit_runs") != n0: break
        s.run_for(0.1)
    s.run_for(0.05)
    return struct.unpack("<i", s.m.mem(s.syms["eep_last_rc"], 4))[0] if s.u32("eep_commit_runs") != n0 else None
def get(s, key):
    st, d, ans = s.port.call(F.SETTINGS_GET, F.setting(key))
    return ans[0][2].split(b"\0")[0].decode() if st == F.OK and ans and ans[0][0] == F.EV_SETTING else None

def copy(pair, dev):
    """(header dict or None, text) of the copy on dev"""
    raw = pair.mem(dev, E.S_LO, COPY)
    mg, ver, fl, ln, seq, crc = struct.unpack_from("<4sBBHII", raw)
    if mg != b"O7CF" or ver != 1 or ln > CFG_MAX or zlib.crc32(raw[:12] + raw[16:16 + ln]) != crc: return None, None
    # 20261222v92: the stored payload is the compact form; the text returned is the RAM text it expands to (long keys, defaults left out);
    # the payload as stored is in the header dict ("raw"). tail_ff: the bytes after the payload are 0xFF (only up to the end of the newest page
    # it needs: a shorter text over an older, longer one leaves the old bytes in pages above it, which are ring slots / free)
    need = (16 + ln + 255) // 256 * 256
    return dict(flags=fl, len=ln, seq=seq, crc=crc, tail_ff=raw[16 + ln:need] == b"\xff" * (need - 16 - ln), raw=raw[16:16 + ln].decode()), expand_text(raw[16:16 + ln].decode())

def card_file(s, path):
    """a file from the session's FAT card (testlib reader)"""
    try: return testlib.sd_read(s.card.img, path)
    except Exception: return None

def end(s, bad):
    """every case: the model's rule (nothing outside S, whole aligned pages of S on 0x51 / 0x53 only), no fault"""
    bad += s.pair.problems()
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    ok(not getattr(s.m, "exc_log", None) and s.wdt_reset_at is None, "fault / watchdog", bad)
    ok("FAULT" not in s.ram_log(), "fault in the log", bad)
    if "eep_poll_us_max" in s.syms:                 # 20261216v03: the commit runs in short steps, never one long main-loop stall
        us = s.u32("eep_poll_us_max"); steps = list(struct.unpack("<6I", s.m.mem(s.syms["eep_step_us_max"], 24)))
        POLL_US.append((us, steps))
        ok(us <= 15000, "eepcfg_poll() took %d us (steps begin/orig/wr/ack/rb/sd %s)" % (us, steps), bad)


@test
def t_model_rule():
    """the EEPROM model itself: a byte changed outside block S - in ICOM's area, in the calibration block, in V, on 0x50 - is
    reported (the rule every case ends with); a change inside S is not"""
    rig.FWM, rig.BUILD = EEPW
    bad = []
    class B:
        def t(self): return 0.0
    for dev, a in ((0x51, 0x0100), (0x51, 0xFE80), (0x53, 0xFC00), (0x51, 0xFD80), (0x50, 0xF400), (0x52, 0xF7FF), (0x51, 0xF3FF)):
        p = E.Gt24Pair(B()); p.halves_mem[dev - 0x50][a] ^= 1
        ok(p.outside() == [(dev, a, p.start_img[dev - 0x50][a], p.halves_mem[dev - 0x50][a])], "%02x:%04x not reported" % (dev, a), bad)
    p = E.Gt24Pair(B()); p.halves_mem[1][0xF400] ^= 1; p.halves_mem[3][0xFBFF] ^= 1; p.halves_mem[1][0xF800] ^= 1
    ok(not p.outside(), "a change inside S reported", bad)
    return dict(passed=not bad, bad=bad)


@test
def t_writer_refusals():
    """the one writer refuses everything but a whole aligned page of S on 0x51 / 0x53 inside a commit (eep_blk_write called in
    the image: other devices, addresses below / above / inside-but-unaligned, lengths 255 / 257, and a right page WITHOUT the
    commit token) - each refusal counted, nothing on the bus; main/drivers/i2c.c i2c_write() refuses channel 0 and 0x50..0x57 on any
    channel"""
    s = new(); bad = []; c = s.m.call
    wr = local_sym(EEPW[1], "eep_blk_write")
    buf = 0x20610000; s.m.uc.mem_write(buf, bytes(range(256)))
    n0 = s.u32("eep_refused"); t0 = len(s.pair.txn)
    cases = [(0x50, 0xF400, 256), (0x52, 0xF400, 256), (0x54, 0xF400, 256), (0x57, 0xF400, 256), (0x51, 0xF300, 256), (0x51, 0xFC00, 256),
             (0x53, 0xFE00, 256), (0x51, 0xF480, 256), (0x51, 0xF401, 256), (0x51, 0xF400, 255), (0x51, 0xF400, 257), (0x51, 0x0000, 256),
             (0x53, 0xF700, 256)]                                       # the last two: right page, but not inside a commit
    for dev, mem, n in cases:
        r = c(wr, dev, mem, buf, n)
        r = r - (1 << 32) if r is not None and r & 0x80000000 else r
        ok(r == F.EDENIED, "eep_blk_write(%02x, %04x, %d) = %s" % (dev, mem, n, r), bad)
    ok(s.u32("eep_refused") - n0 == len(cases), "refusals counted: %d" % (s.u32("eep_refused") - n0), bad)
    ok(len(s.pair.txn) == t0, "bus writes: %s" % s.pair.txn[t0:], bad)
    if "i2c_write" in s.syms:                                           # (not even linked while nothing in the product writes I2C)
        for ch, dev in ((0, 0x51), (0, 0x10), (1, 0x50), (2, 0x53), (1, 0x57)):
            r = c("i2c_write", ch, dev, 0, buf, 1); r = r - (1 << 32) if r & 0x80000000 else r
            ok(r == -4, "i2c_write(%d, %02x) = %d (want I2C_DENIED)" % (ch, dev, r), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_first_commit():
    """a blank block (as the emulator images and maybe the radio have it), a card: the first SETTINGS_PUT saves S + V of both
    chips (4 KiB, as they are) to \\OPEN705\\EEPORIG.BIN, adds eeporig=<crc32>, writes copy A (0x51) with sequence 1, flags bit 0;
    only the pages that differ (here: page 0 alone) - one write cycle each, ACK polling; the copy reads back valid"""
    s = new(); bad = []; pair = s.pair
    orig = b"".join(pair.mem(d, 0xF400, 0x800) for d in (0x51, 0x53))
    log0 = s.ram_log()
    ok("EEPROM store ENABLED" in log0 and "no valid copy" in log0, "start log: %s" % [l for l in log0.splitlines() if "eepcfg" in l or "settings" in l], bad)
    st, d = put(s, "af=33")
    h, text = copy(pair, 0x51)
    ok(st == F.OK, "PUT: %s" % st, bad)
    ok(h and h["seq"] == 1 and h["flags"] == 1 and h["tail_ff"], "copy A: %s" % h, bad)
    crc = zlib.crc32(orig)
    ok(text == "af=33\neeporig=%08x\n" % crc and h and h["raw"] == "Af=33\nEo=%08x\n" % crc, "text %r raw %r (v92: cfgver=1 is the default, not stored; keys short)" % (text, h and h["raw"]), bad)
    f = card_file(s, "OPEN705/EEPORIG.BIN")
    ok(f == orig, "EEPORIG.BIN: %s bytes, same %s" % (len(f) if f else None, f == orig), bad)
    ok([(x["dev"], x["first"], x["n"]) for x in pair.txn] == [(0x51, 0xF400, 256)], "writes: %s" % pair.txn, bad)
    ok(copy(pair, 0x53) == (None, None), "copy B touched", bad)
    ok(get(s, "af") == "af=33" and get(s, "eeporig") == "eeporig=%08x" % crc and get(s, "nokey") == "nokey=", "GET", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, txn=pair.txn)


@test
def t_alternate_reboot():
    """commits alternate the copies (B seq 2, A seq 3, B seq 4); an unchanged value writes nothing; after a "reboot" (a new start
    on the same EEPROM and card) the copy with the higher sequence is current: SETTINGS_GET gives the values, EV_BOOT says
    EEPROM, the application takes its keys (af, bootmute); EEPORIG.BIN is not written twice"""
    s = new(); bad = []; pair = s.pair; res = {}
    for kv in ("af=33", "agc=3", "bootmute=1", "af=40"): ok(put(s, kv)[0] == F.OK, "PUT %s" % kv, bad)      # (bootmute=1: not the default since 20261215v06)
    n = len(pair.txn)
    ok(put(s, "af=40")[0] == F.OK and len(pair.txn) == n, "an unchanged value was written", bad)
    seqs = {d: (copy(pair, d)[0] or {}).get("seq") for d in (0x51, 0x53)}
    ok(seqs == {0x51: 3, 0x53: 4}, "sequences %s" % seqs, bad)
    ok([x["dev"] for x in pair.txn] == [0x51, 0x53, 0x51, 0x53], "devices %s" % [hex(x["dev"]) for x in pair.txn], bad)
    s2 = new(halves=pair.halves_mem, card=s.card, run=0.6); bad2 = []
    ok("copy B current (sequence 4" in s2.ram_log(), "reboot: %s" % [l for l in s2.ram_log().splitlines() if "eepcfg" in l], bad)
    ok(get(s2, "af") == "af=40" and get(s2, "agc") == "agc=3" and get(s2, "bootmute") == "bootmute=1", "values after the reboot", bad)
    cfg = (s2.u32("rad_cfg_af"), s2.u32("rad_agc"), s2.u32("rad_bootmute"))      # M1.5: the menu's variables (main/firmware/app)
    ok(cfg == (40, 3, 1), "app settings after the reboot (af, agc, bootmute): %s" % (cfg,), bad)
    am = s2.syms["app_m"]; src = s2.m.mem(am + 2, 1)[0]
    ok(src == 1, "EV_BOOT settings source %d (want 1 = EEPROM)" % src, bad)
    ok(len([l for l in s2.ram_log().splitlines() if "EEPORIG" in l]) == 0, "EEPORIG touched on the second start", bad)
    ok(put(s2, "af=41")[0] == F.OK and (copy(s2.pair, 0x51)[0] or {}).get("seq") == 5, "commit after the reboot: %s" % copy(s2.pair, 0x51)[0], bad)
    end(s, bad); end(s2, bad)
    return dict(passed=not bad, bad=bad, seqs=seqs)


def old_copy(text, seq=1, flags=1):
    """a copy as the 1 KiB store (20261216v03 and before) wrote it: header O7CF v1, the text, 0xFF to the end of its 1 KiB"""
    t = text.encode()
    h = struct.pack("<4sBBHI", b"O7CF", 1, flags, len(t), seq)
    return h + struct.pack("<I", zlib.crc32(h + t)) + t + b"\xff" * (0x400 - 16 - len(t))

def copy_bytes(payload, seq=1, flags=1):
    """a whole 2 KiB copy (header O7CF v1, the payload text, 0xFF after it) - any text up to CFG_MAX, in the old long or the compact form"""
    t = payload.encode()
    h = struct.pack("<4sBBHI", b"O7CF", 1, flags, len(t), seq)
    return h + struct.pack("<I", zlib.crc32(h + t)) + t + b"\xff" * (COPY - 16 - len(t))


# ---- 20261222v92: the compact stored form (main/firmware/rtcore/eepcfg_keys.h): a reference implementation in Python, read from the same header
KEYS_H = os.path.join(ROOT, "main", "firmware", "rtcore", "eepcfg_keys.h")
def key_tables():
    """(KEY_TABLE [(long, short)], DEF_TABLE [(key, default)], mode names, mode letters) of eepcfg_keys.h"""
    src = open(KEYS_H).read()
    kt = re.findall(r'\bK\("([^"]+)",\s*"([^"]+)"\)', src)
    dt = re.findall(r'\bD\("([^"]+)",\s*"([^"]*)"\)', src)
    names = re.findall(r'"([a-z]+)"', re.search(r"#define MODE_NAMES\s*\{([^}]*)\}", src).group(1))
    letters = re.search(r'#define MODE_LETTERS\s*"([^"]+)"', src).group(1)
    return kt, dt, names, letters

def band_stacks():
    """[(register 0 Hz, its mode, register 1 Hz, register 2 Hz)] band 0 = 630 m .. 14 = 70 cm: the built-in band stacks of eepcfg_keys.h"""
    src = open(KEYS_H).read()
    return [(int(a), m, int(b), int(c)) for a, m, b, c in re.findall(r'\bB\((\d+)u,\s*"([a-z]+)",\s*(\d+)u,\s*(\d+)u\)', src)]

def _def_regs(band):
    h0, m0, d, c = band_stacks()[band]
    return ["%d,%s,2" % (h0, m0), "%d,usbd,1" % d, "%d,cw,2" % c]

def _stack_elide(band, v):
    """None = not a stack; "" = the built-in stack (no line); else the value with the built-in registers as empty fields"""
    f = v.split(";")
    if len(f) != 4 or band is None or band >= len(band_stacks()): return None
    d = _def_regs(band)
    g = [f[0]] + ["" if f[i + 1] == d[i] else f[i + 1] for i in range(3)]
    return "" if f[0] == "0" and g[1:] == ["", "", ""] else ";".join(g)

def _stack_fill(band, v):
    f = v.split(";")
    if len(f) != 4 or band is None or band >= len(band_stacks()): return v
    d = _def_regs(band)
    return ";".join([f[0]] + [f[i + 1] or d[i] for i in range(3)])

def _regs(names, letters):
    alt = "|".join(sorted(names, key=len, reverse=True))
    enc = re.compile(r"(?<![^;=])(\d+),(%s),(\d)(?![^;])" % alt)
    dec = re.compile(r"(?<![^;=])(\d+)([%s])(\d)(?![^;])" % re.escape(letters))
    return enc, dec

def _lines(text): return text.split("\n")[:-1] if text.endswith("\n") else text.split("\n")

def _is_regkey(k): return k == "rstate" or re.fullmatch(r"rstk\d{1,2}", k) is not None

def compact_text(text):
    """the payload the firmware stores for this RAM text (long keys, every value): short codes, default lines dropped, registers short"""
    kt, dt, names, letters = key_tables()
    short, default = dict(kt), dict(dt)
    enc, dec = _regs(names, letters)
    out = []
    for l in _lines(text):
        k, eq, v = l.partition("=")
        if not eq or not k:
            out.append(l); continue
        if default.get(k) == v: continue
        m = re.fullmatch(r"rstk(\d{1,2})", k)
        sk = "K" + m.group(1) if m else short.get(k)
        if sk is None or len(v) >= 120:
            out.append(l); continue
        if _is_regkey(k):
            band = int(m.group(1)) if m else None
            src = v
            if band is not None:
                el = _stack_elide(band, v)
                if el == "": continue
                if el is not None: src = el
            e = enc.sub(lambda g: g.group(1) + letters[names.index(g.group(2))] + g.group(3), src)
            back = dec.sub(lambda g: g.group(1) + "," + names[letters.index(g.group(2))] + "," + g.group(3), e)
            if src is not v: back = _stack_fill(band, back)
            if back == v: v = e
        out.append(sk + "=" + v)
    return "".join(x + "\n" for x in out)

def expand_text(payload):
    """the RAM text the firmware builds from a stored payload (compact, long or mixed): a later line of the same key wins (moves to the end)"""
    kt, dt, names, letters = key_tables()
    lng = {s: l for l, s in kt}
    enc, dec = _regs(names, letters)
    lines = []                                      # [(key or None, line)]
    for l in _lines(payload):
        k, eq, v = l.partition("=")
        if not eq or not k:
            if l: lines.append((None, l))
            continue
        mapped = False
        m = re.fullmatch(r"K(\d{1,2})", k)
        if m: k, mapped = "rstk" + m.group(1), True
        elif k in lng: k, mapped = lng[k], True
        if mapped and _is_regkey(k):
            v = dec.sub(lambda g: g.group(1) + "," + names[letters.index(g.group(2))] + "," + g.group(3), v)
            mm = re.fullmatch(r"rstk(\d{1,2})", k)
            if mm: v = _stack_fill(int(mm.group(1)), v)
        lines = [x for x in lines if x[0] != k] + [(k, k + "=" + v)]
    return "".join(x[1] + "\n" for x in lines)


@test
def t_old_copy():
    """20261216v04: block S grew to 2 KiB (memory 0xF400..0xFBFF). The radio holds ONE copy of the 1 KiB era (copy A, sequence 1,
    eeporig saved, the old block V region 0xFF): it loads (values, sequence), the next commit writes copy B (sequence 2, only its
    pages that differ, inside 0xF400..0xFBFF), EEPORIG is not saved again; a text over the old 1008 bytes commits (copy A,
    sequence 3) and a restart loads it from the 2 KiB layout"""
    bad = []
    halves = E.default_image()
    text = "cfgver=1\naf=33\nwlan=1\nwlanssid=Home\neeporig=1234abcd\n"
    halves[1][0xF400:0xF800] = old_copy(text)
    s = new(halves=halves); pair = s.pair
    ok("copy A current (sequence 1, %d bytes stored" % len(text) in s.ram_log(), "start: %s" % [l for l in s.ram_log().splitlines() if "eepcfg" in l], bad)
    ok(get(s, "af") == "af=33" and get(s, "wlanssid") == "wlanssid=Home" and get(s, "eeporig") == "eeporig=1234abcd", "values of the old copy", bad)
    # 20261222v92: the old long text is rewritten compactly at the start: copy B (sequence 2), then copy A (sequence 3)
    s.run_for(3.0)
    hb, tb_ = copy(pair, 0x53); ha, ta = copy(pair, 0x51)
    want = "af=33\nwlan=1\nwlanssid=Home\neeporig=1234abcd\n"
    ok(hb and ha and hb["seq"] == 2 and ha["seq"] == 3 and tb_ == want and ta == want and hb["raw"] == ha["raw"] == "Af=33\nWl=1\nWi=Home\nEo=1234abcd\n", "migration: B %s %r A %s %r" % (hb, tb_, ha, ta), bad)
    ok([(x["dev"], x["first"]) for x in pair.txn] == [(0x53, 0xF400), (0x51, 0xF400)], "writes: %s" % pair.txn, bad)
    n0 = len(pair.txn)
    st, d = put(s, "af=34")
    hb, tb_ = copy(pair, 0x53)
    ok(st == F.OK and hb and hb["seq"] == 4 and tb_ == want.replace("af=33\n", "") + "af=34\n", "copy B after the migration: %s %r" % (hb, tb_), bad)
    ok([(x["dev"], x["first"]) for x in pair.txn[n0:]] == [(0x53, 0xF400)], "writes: %s" % pair.txn[n0:], bad)
    ok("EEPORIG" not in s.ram_log(), "EEPORIG saved again", bad)
    big = ["b%02d=%s" % (i, "w" * 60) for i in range(20)]            # ~1300 bytes more: over the old limit
    st = put_many(s, big)
    ha, ta = copy(pair, 0x51)
    ok(st == F.OK and ha and ha["seq"] == 5 and ha["len"] > 1008 and ha["tail_ff"], "copy A with %s bytes: %s" % (ha and ha["len"], st), bad)
    ok(pair.txn and all(x["dev"] in (0x51, 0x53) and 0xF400 <= x["first"] and x["first"] + x["n"] <= 0xFC00 for x in pair.txn), "writes outside 0xF400..0xFBFF", bad)
    ok(any(x["first"] >= 0xF800 for x in pair.txn), "no page above the old 1 KiB written: %s" % [hex(x["first"]) for x in pair.txn], bad)
    s2 = new(halves=pair.halves_mem, card=s.card, run=0.6)
    ok("copy A current (sequence 5, %d bytes stored" % (ha["len"] if ha else -1) in s2.ram_log() and get(s2, "b19") == big[19] and get(s2, "af") == "af=34",
       "after the restart: %s" % [l for l in s2.ram_log().splitlines() if "eepcfg" in l], bad)
    end(s, bad); end(s2, bad)
    return dict(passed=not bad, bad=bad, len=ha and ha["len"], txn=[(hex(x["dev"]), hex(x["first"])) for x in pair.txn])


@test
def t_power_cut():
    """a power cut in the middle of a commit that changes all eight pages (20261216v04: 2 KiB), after 0, 3, 6 and 7 whole pages: after
    the restart the OLD copy is current with its old text (the new copy fails its CRC: page 0, the header, is written last), and the
    next commit works"""
    bad = []; res = []
    long = ["k%02d=%s" % (i, "x" * 70) for i in range(26)]          # ~1950 bytes: every page of the 2 KiB copy
    for cut in (0, 3, 6, 7):
        s = new(); pair = s.pair
        put_many(s, long)
        h0, t0 = copy(pair, 0x53) if (copy(pair, 0x53)[0] or {}).get("seq", 0) > (copy(pair, 0x51)[0] or {}).get("seq", 0) else copy(pair, 0x51)
        n = len(pair.txn)
        pair.cut_after = n + cut                                        # this many more pages complete, then the power goes
        st, d = put(s, "k00=" + "y" * 70)
        written = pair.txn[n:]
        res.append(dict(cut=cut, ack=st, pages=[hex(x["first"]) for x in written]))
        ok(written and written[-1]["first"] != 0xF400 or cut >= 7, "cut %d: page 0 written before the payload: %s" % (cut, res[-1]), bad)
        s2 = new(halves=pair.halves_mem, card=s.card, run=0.6)
        ok(get(s2, "k00") == long[0] and get(s2, "k25") == long[25], "cut %d: old text not current after the restart" % cut, bad)
        ok(put(s2, "k00=zz")[0] == F.OK and get(s2, "k00") == "k00=zz", "cut %d: next commit" % cut, bad)
        end(s2, bad)
        bad += [b for b in pair.violations]
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_readback_unreadable():
    """a page that reads back wrong stops the commit (ACK EIO) and the old copy stays current after a restart; a chip that does
    not answer: with the other copy valid it stays current and the write to the dead chip fails (EIO); with NO valid copy and a
    chip silent the store is UNREADABLE - built-in defaults, and no write at all"""
    s = new(); bad = []; pair = s.pair
    put(s, "af=10"); put(s, "af=11")                                    # A seq 1 .. B seq 2
    pair.corrupt_next = True
    st, d = put(s, "af=12")
    ok(st == F.EIO, "read-back error: ACK %s" % st, bad)
    s2 = new(halves=pair.halves_mem, card=s.card)
    ok(get(s2, "af") == "af=11", "after the restart: %s" % get(s2, "af"), bad)
    end(s2, bad)
    s3 = new(halves=pair.halves_mem, card=s.card, absent=(0x51,))     # copy A's chip silent, B valid
    ok(get(s3, "af") == "af=11" and "UNREADABLE" in s3.ram_log(), "B current with A silent: %s" % get(s3, "af"), bad)
    st, d = put(s3, "af=13"); ok(st == F.EIO, "write to the silent chip: %s" % st, bad)
    end(s3, bad)
    s4 = new(absent=(0x53,))                                            # blank, B silent: unreadable
    n = len(s4.pair.txn)
    st, d = put(s4, "af=14")
    ok(st == F.EIO and len(s4.pair.txn) == n and "settings unreadable" in s4.ram_log(), "unreadable: %s %s" % (st, s4.pair.txn[n:]), bad)
    ok(card_file(s4, "OPEN705/EEPORIG.BIN") is None, "EEPORIG written although nothing may be written", bad)
    end(s4, bad); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_limits():
    """32 commits per power-up, then EBUSY (the value kept in RAM: GET gives it); a text over 2032 bytes (20261216v04; 1008 before): ENOSPC (nothing changed), one over 1008 taken;
    read-only keys (cfgver, eeporig, txban, swrlimit) EDENIED; dialdiv (RT-core owned) 1..8, else ERANGE; malformed keys EINVAL"""
    s = new(); bad = []
    r = [put(s, "af=%d" % i, t=0.03)[0] for i in range(33)]
    ok(r[:32] == [F.OK] * 32 and r[32] == F.EBUSY, "commits: %s" % r[-3:], bad)
    ok(get(s, "af") == "af=32" and s.u32("eep_commits_done") == 32, "RAM value after EBUSY: %s" % get(s, "af"), bad)
    s2 = new(); bad2 = []
    for k in ("cfgver=2", "eeporig=0", "txban=0", "swrlimit=9"): ok(put(s2, k)[0] == F.EDENIED, "%s not refused" % k, bad)
    ok(put(s2, "dialdiv=9")[0] == F.ERANGE and put(s2, "dialdiv=0")[0] == F.ERANGE and put(s2, "dialdiv=3")[0] == F.OK, "dialdiv", bad)
    for k in ("A=1", "=1", "a b=1", "x" * 32 + "=1"): ok(put(s2, k)[0] == F.EINVAL, "%r not EINVAL" % k, bad)
    st = put_many(s2, ["q%02d=%s" % (i, "v" * 70) for i in range(26)])
    ok(st == F.OK and get(s2, "q25") == "q25=" + "v" * 70, "1960 bytes (over the old 1008): %s" % st, bad)
    st, d = put(s2, "big=" + "z" * 110)
    ok(st == F.ENOSPC and get(s2, "big") == "big=", "ENOSPC: %s" % st, bad)
    end(s, bad); end(s2, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_eeporig_guard():
    """owner decision 2026-12-16 (the rest does not matter): EEPORIG.BIN is best effort. No card: written anyway; a card whose EEPORIG.BIN differs from the
    block: the file kept, written anyway; a card whose EEPORIG.BIN is exactly the block: accepted, not
    rewritten"""
    bad = []
    s = new(card=None); st, d = put(s, "af=1")
    ok(st == F.OK and len(s.pair.txn) == 1 and "no card" in s.ram_log(), "no card (owner 2026-12-16: best effort, written anyway): %s %s" % (st, s.pair.txn), bad); end(s, bad)
    s = new(files={"OPEN705/EEPORIG.BIN": b"\x00" * 4096}); st, d = put(s, "af=1")
    ok(st == F.OK and len(s.pair.txn) == 1 and "differs" in s.ram_log() and card_file(s, "OPEN705/EEPORIG.BIN") == b"\x00" * 4096, "different file (kept, written anyway): %s" % st, bad); end(s, bad)
    pair0 = E.Gt24Pair(type("B", (), {"t": lambda self: 0.0})())
    same = b"".join(pair0.mem(d, 0xF400, 0x800) for d in (0x51, 0x53))
    s = new(files={"OPEN705/EEPORIG.BIN": same}); st, d = put(s, "af=1")
    ok(st == F.OK and len(s.pair.txn) == 1 and "already holds these 4096 bytes" in s.ram_log(), "same file: %s" % st, bad); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_radio_build_writes():
    """20261216v03 (owner decision 2026-12-16: enable it): the radio image is EEP_WRITE_ENABLE=1. The first SETTINGS_PUT saves
    EEPORIG.BIN, writes copy A of block S only (0xF400..0xFBFF of 0x51), never anything outside S (ICOM's data);
    the write path is in the image; CAPS says EEPROM store; GET gives the value"""
    s = new(build=RADIO); bad = []; pair = s.pair
    ok("EEPROM store ENABLED" in s.ram_log(), "start log: %s" % [l for l in s.ram_log().splitlines() if "eepcfg" in l or "settings" in l], bad)
    st, d = put(s, "af=33")
    h, text = copy(pair, 0x51)
    ok(st == F.OK and h and h["seq"] == 1, "PUT: %s, copy A %s" % (st, h), bad)
    ok(get(s, "af") == "af=33", "GET %s" % get(s, "af"), bad)
    ok(pair.txn and all(x["dev"] in (0x51, 0x53) and E.S_LO <= x["first"] and x["first"] + x["n"] <= E.S_HI for x in pair.txn), "writes outside block S: %s" % pair.txn, bad)
    ok(card_file(s, "OPEN705/EEPORIG.BIN") is not None, "EEPORIG.BIN not saved", bad)
    ok(local_sym(RADIO[1], "eep_blk_write") is not None, "write path missing in the radio image", bad)
    st, dd, ans = s.port.call(F.CAPS_GET)
    flags = struct.unpack_from("<III", ans[0][2])[2] if ans else None
    ok(flags is not None and flags & 4, "CAPS flags %s" % flags, bad)
    end(s, bad)
    rig.FWM, rig.BUILD = RADIO
    return dict(passed=not bad, bad=bad)


@test
def t_mod_sources():
    """Voice and data TX source choices persist and reload into the UI."""
    s = new(); bad = []; pair = s.pair
    ok(get(s, "modvoice") == "modvoice=0" and get(s, "moddata") == "moddata=1", "defaults", bad)
    for kv in ("modvoice=1", "moddata=0"):
        ok(put(s, kv)[0] == F.OK, "PUT %s" % kv, bad)
    s2 = new(halves=pair.halves_mem, card=s.card, run=1.5)
    ok(get(s2, "modvoice") == "modvoice=1" and get(s2, "moddata") == "moddata=0", "after reboot", bad)
    ok(s2.u32("rad_mod_voice") == 1 and s2.u32("rad_mod_data") == 0, "UI after reboot", bad)
    end(s, bad); end(s2, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_send_keys():
    """20261218v29: the SEND jack's keys belong to the RT-core and are stored in block S: GET before any PUT = the defaults (sendout=1,
    sendin=1, txdelayhf / txdelay50 / txdelay144 / txdelay430 = 0); bad values ERANGE and nothing written; sendout=0, sendin=0,
    txdelayhf=20, txdelay430=30 stored (copy text); after a "reboot" GET gives them (loaded at start); txdelayx (the transverter's,
    RAM only) is never stored"""
    s = new(); bad = []; pair = s.pair
    for k, v in (("sendout", 1), ("sendin", 1), ("txdelayhf", 0), ("txdelay50", 0), ("txdelay144", 0), ("txdelay430", 0), ("txdelayx", 0), ("txair", 0)):
        ok(get(s, k) == "%s=%d" % (k, v), "default %s: %s" % (k, get(s, k)), bad)
    n = len(pair.txn)
    for kv in ("txdelayhf=12", "txdelay50=40", "sendout=3", "sendin=", "txdelayx=501", "txdelayx=9"):
        ok(put(s, kv)[0] == F.ERANGE, "%s: want ERANGE" % kv, bad)
    ok(len(pair.txn) == n, "a refused value was written", bad)
    for kv in ("sendout=0", "sendin=0", "txdelayhf=20", "txdelay430=30", "txdelayx=300", "txair=1"): ok(put(s, kv)[0] == F.OK, "PUT %s" % kv, bad)
    h, text = copy(pair, 0x51) if (copy(pair, 0x51)[0] or {}).get("seq", 0) >= (copy(pair, 0x53)[0] or {}).get("seq", 0) else copy(pair, 0x53)
    ok(text and all(x in text for x in ("sendout=0\n", "sendin=0\n", "txdelayhf=20\n", "txdelay430=30\n", "txair=1\n")) and "txdelayx" not in text, "stored text %r" % text, bad)
    ok(get(s, "txdelayhf") == "txdelayhf=20" and get(s, "txdelayx") == "txdelayx=300", "GET after PUT", bad)
    s2 = new(halves=pair.halves_mem, card=s.card, run=0.6); bad2 = []
    got = [get(s2, k) for k in ("sendout", "sendin", "txdelayhf", "txdelay50", "txdelay430", "txdelayx", "txair")]
    ok(got == ["sendout=0", "sendin=0", "txdelayhf=20", "txdelay50=0", "txdelay430=30", "txdelayx=0", "txair=1"], "after the reboot %s" % got, bad)
    end(s, bad); end(s2, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_region_key():
    """20261222v93 (owner): the band plan of the out-of-band TX warning, MENU > Receiver > Band plan: stored key region = 1 (IARU R1, the
    default) | 2 | 3 | 4 (Japan, 2026-12-22), short code Zg. GET before any PUT = region=1; a bad value (0, 5, empty, text) ERANGE and nothing
    written; region=2 stored (the stored payload carries "Zg=2"); a "reboot" gives region=2 back; region=1 PUT again: since 2026-12-22 the
    key IS stored ("Zg=1": the default depends on the bootloader's family, so an explicit choice must survive), a "reboot" = region=1;
    region=4 stored as "Zg=4" and back after a reboot"""
    s = new(); bad = []; pair = s.pair
    ok(get(s, "region") == "region=1", "default: %s" % get(s, "region"), bad)
    n = len(pair.txn)
    for kv in ("region=0", "region=5", "region=", "region=x", "region=22", "region=-1"):
        ok(put(s, kv)[0] == F.ERANGE, "%s: want ERANGE" % kv, bad)
    ok(len(pair.txn) == n, "a refused value was written", bad)
    ok(put(s, "region=2")[0] == F.OK, "PUT region=2", bad)
    h, text = cur_copy(pair)
    ok(h and "Zg=2" in h["raw"] and "region" not in h["raw"] and "region=2\n" in text, "stored payload %r" % (h and h["raw"][-80:]), bad)
    s2 = new(halves=pair.halves_mem, card=s.card, run=0.6)
    ok(get(s2, "region") == "region=2", "after the reboot: %s" % get(s2, "region"), bad)
    ok(put(s2, "region=1")[0] == F.OK, "PUT region=1", bad)
    h, text = cur_copy(s2.pair)
    ok(h and "Zg=1" in h["raw"] and "region" not in h["raw"], "region=1 is stored (explicit choice), payload %r" % (h and h["raw"][-80:]), bad)
    s3 = new(halves=s2.pair.halves_mem, card=s2.card, run=0.6)
    ok(get(s3, "region") == "region=1", "after the reboot: %s" % get(s3, "region"), bad)
    ok(put(s3, "region=4")[0] == F.OK and get(s3, "region") == "region=4", "region=4", bad)
    h, text = cur_copy(s3.pair)
    ok(h and "Zg=4" in h["raw"], "region=4 stored, payload %r" % (h and h["raw"][-80:]), bad)
    s4 = new(halves=s3.pair.halves_mem, card=s3.card, run=0.6)
    ok(get(s4, "region") == "region=4", "after the reboot (Japan): %s" % get(s4, "region"), bad)
    ok(put(s4, "region=3")[0] == F.OK and get(s4, "region") == "region=3", "region=3", bad)
    end(s, bad); end(s2, bad); end(s3, bad); end(s4, bad)
    return dict(passed=not bad, bad=bad)


def _th(text):
    halves = E.default_image(); halves[1][0xF400:0xFC00] = copy_bytes(text, 7, 1); return halves


@test
def t_region_old_text():
    """20261222v93: a stored text WITHOUT the key (every image before v93; v93..v98 also for an explicit region=1) = the default, region 1
    under no / an E-keyed bootloader; with the long key "region=3" (a mixed text) = region 3; short codes Zg=2, Zg=4 (Japan)"""
    bad = []
    for bl in (None, tb.bl_head("EU")):
        s = new(halves=_th("cfgver=1\ntxair=0\naf=40\n"), blhead=bl); ok(get(s, "region") == "region=1", "no key (%s): %s" % ("E" if bl else "no bootloader", get(s, "region")), bad); end(s, bad)
    s = new(halves=_th("cfgver=1\nregion=3\naf=40\n")); ok(get(s, "region") == "region=3", "long key: %s" % get(s, "region"), bad); end(s, bad)
    s = new(halves=_th("cfgver=1\nZg=2\naf=40\n")); ok(get(s, "region") == "region=2", "short code: %s" % get(s, "region"), bad); end(s, bad)
    s = new(halves=_th("cfgver=1\nZg=4\naf=40\n")); ok(get(s, "region") == "region=4", "short code Japan: %s" % get(s, "region"), bad); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_region_family():
    """2026-12-22 (owner): the default band plan follows the bootloader that started the image (one firmware for EU and JA): under the
    released bootloader 0.7 re-keyed for J (as in the JA packages, tools/blrekey.py) a store WITHOUT the key = region=4 (Japan), the log
    names family J; the same store under the E-keyed 0.7 = region=1. An explicit choice wins on J: a stored Zg=1 (and Zg=2) stays; PUT
    region=1 on J is stored as "Zg=1" and is region=1 after a reboot; the J model key with a damaged descriptor = unknown = region=1"""
    bad = []
    J, EU = tb.bl_head("JA"), tb.bl_head("EU")
    s = new(halves=_th("cfgver=1\ntxair=0\naf=40\n"), blhead=J)
    ok(get(s, "region") == "region=4", "J, no key: %s" % get(s, "region"), bad)
    lg = s.ram_log()
    ok("boot: bootloader family J (Japan)" in lg and "tx: band plan: Japan (region 4, the default of this radio" in lg, "log: %r" % [l for l in lg.splitlines() if "family" in l or "band plan" in l], bad)
    ok(put(s, "region=1")[0] == F.OK, "J: PUT region=1", bad)
    h, text = cur_copy(s.pair)
    ok(h and "Zg=1" in h["raw"], "J: region=1 stored, payload %r" % (h and h["raw"][-80:]), bad)
    s2 = new(halves=s.pair.halves_mem, card=s.card, run=0.6, blhead=J)
    ok(get(s2, "region") == "region=1", "J after the reboot with Zg=1: %s" % get(s2, "region"), bad)
    end(s, bad); end(s2, bad)
    for txt, want in (("cfgver=1\nZg=1\naf=40\n", "region=1"), ("cfgver=1\nZg=2\naf=40\n", "region=2"), ("cfgver=1\nZg=4\naf=40\n", "region=4")):
        s = new(halves=_th(txt), blhead=J); ok(get(s, "region") == want, "J, stored %r: %s (want %s)" % (txt.split()[1], get(s, "region"), want), bad); end(s, bad)
    s = new(halves=_th("cfgver=1\ntxair=0\naf=40\n"), blhead=EU)
    ok(get(s, "region") == "region=1" and "boot: bootloader family E (export)" in s.ram_log(), "E, no key: %s" % get(s, "region"), bad); end(s, bad)
    bad_desc = J[:0x60] + b"X" + J[0x61:]
    s = new(halves=_th("cfgver=1\ntxair=0\naf=40\n"), blhead=bad_desc)
    ok(get(s, "region") == "region=1" and "boot: bootloader family unknown" in s.ram_log(), "J key, damaged descriptor: %s" % get(s, "region"), bad); end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_idle_keys():
    """20261222v94: the auto power-off (apo, minutes: 0 | 30 | 60 | 90 | 120, short code Ap) and the backlight timer (bltimer, seconds: 0 | 15 | 30 |
    60 | 180 | 300, short code Bb), both default 0 = OFF. A blank store reads apo=0 / bltimer=0 and the application's variables are 0; apo=60 and
    bltimer=30 stored ("Ap=60" / "Bb=30" in the payload) and back after a reboot in the application's variables; 0 is the default: NOT in the stored
    text; a value outside the lists in a text (apo=45, bltimer=7: a hand edit / a newer image) is not taken (the variables stay 0); an old text
    without the keys = both off"""
    s = new(); bad = []; pair = s.pair
    ok(get(s, "apo") in ("apo=", "apo=0") and get(s, "bltimer") in ("bltimer=", "bltimer=0"), "defaults (not stored = empty, or the default): %s %s" % (get(s, "apo"), get(s, "bltimer")), bad)
    ok(s.u32("idle_apo_min") == 0 and s.u32("idle_bl_s") == 0, "application defaults %d %d" % (s.u32("idle_apo_min"), s.u32("idle_bl_s")), bad)
    ok(put_many(s, ["apo=60", "bltimer=30"]) == F.OK, "PUT apo / bltimer", bad)
    h, text = cur_copy(pair)
    ok(h and "Ap=60" in h["raw"] and "Bb=30" in h["raw"] and "apo" not in h["raw"] and "bltimer" not in h["raw"], "stored payload %r" % (h and h["raw"][-80:]), bad)
    s2 = new(halves=pair.halves_mem, card=s.card, run=0.8)
    ok(get(s2, "apo") == "apo=60" and get(s2, "bltimer") == "bltimer=30", "after the reboot: %s %s" % (get(s2, "apo"), get(s2, "bltimer")), bad)
    ok(s2.u32("idle_apo_min") == 60 and s2.u32("idle_bl_s") == 30, "application variables after the reboot: %d %d" % (s2.u32("idle_apo_min"), s2.u32("idle_bl_s")), bad)
    ok(put_many(s2, ["apo=0", "bltimer=0"]) == F.OK, "PUT 0 / 0", bad)
    h, text = cur_copy(s2.pair)
    ok(h and "Ap" not in h["raw"] and "Bb" not in h["raw"], "0 is the default: not stored, payload %r" % (h and h["raw"][-80:]), bad)
    s3 = new(halves=s2.pair.halves_mem, card=s2.card, run=0.8)
    ok(s3.u32("idle_apo_min") == 0 and s3.u32("idle_bl_s") == 0, "after the reboot (defaults): %d %d" % (s3.u32("idle_apo_min"), s3.u32("idle_bl_s")), bad)
    end(s, bad); end(s2, bad); end(s3, bad)
    def th(text):
        halves = E.default_image(); halves[1][0xF400:0xFC00] = copy_bytes(text, 7, 1); return halves
    s = new(halves=th("cfgver=1\napo=45\nbltimer=7\naf=40\n"), run=0.8)
    ok(s.u32("idle_apo_min") == 0 and s.u32("idle_bl_s") == 0, "values outside the lists taken: %d %d" % (s.u32("idle_apo_min"), s.u32("idle_bl_s")), bad); end(s, bad)
    s = new(halves=th("cfgver=1\nAp=120\nBb=300\naf=40\n"), run=0.8)
    ok(s.u32("idle_apo_min") == 120 and s.u32("idle_bl_s") == 300, "short codes / maxima: %d %d" % (s.u32("idle_apo_min"), s.u32("idle_bl_s")), bad); end(s, bad)
    s = new(halves=th("cfgver=1\ntxair=0\naf=40\n"), run=0.8)
    ok(s.u32("idle_apo_min") == 0 and s.u32("idle_bl_s") == 0, "an old text: %d %d" % (s.u32("idle_apo_min"), s.u32("idle_bl_s")), bad); end(s, bad)
    return dict(passed=not bad, bad=bad)


MIC_KEYS = ("micssb", "micam", "micfm", "micbtssb", "micbtam", "micbtfm")


def cur_copy(pair):
    """(header, text) of the current copy (the higher sequence)"""
    a, b = copy(pair, 0x51), copy(pair, 0x53)
    return a if (a[0] or {}).get("seq", 0) >= (b[0] or {}).get("seq", 0) else b


@test
def t_mic_slots():
    """20261219v15: MIC gain per mode (SSB / AM / FM) and source (the radio's mic / the Bluetooth headset), stored by the RT-core in
    block S as micssb micam micfm micbtssb micbtam micbtfm (0..100 %): GET before any PUT = 25 (the default) each; out of range /
    empty / not a number ERANGE and nothing written; txmicgain (MENU / chip / CI-V 14 0B) sets the CURRENT slot (receiver USB, no
    headset = micssb) and stores it; txmicslot (read only) = "src,mode,value"; after a "reboot" every slot comes back and the
    application's rad_mic_gain is the current slot's"""
    s = new(); bad = []; pair = s.pair
    for k in MIC_KEYS: ok(get(s, k) == "%s=25" % k, "default %s: %s" % (k, get(s, k)), bad)
    ok(get(s, "txmicslot") == "txmicslot=mic,ssb,25", "txmicslot default: %s" % get(s, "txmicslot"), bad)
    n = len(pair.txn)
    for kv in ("micssb=101", "micam=", "micbtfm=x", "micfm=-1", "micbtam=1000"): ok(put(s, kv)[0] == F.ERANGE, "%s: want ERANGE" % kv, bad)
    ok(put(s, "txmicslot=bt,fm,40")[0] == F.EDENIED, "txmicslot is read only", bad)
    ok(len(pair.txn) == n, "a refused value was written", bad)
    ok(put_many(s, ["micssb=40", "micam=55", "micfm=60", "micbtssb=30", "micbtam=35", "micbtfm=45"]) == F.OK, "PUT the six slots", bad)
    ok(get(s, "txmicgain") == "txmicgain=40" and get(s, "txmicslot") == "txmicslot=mic,ssb,40", "current slot after PUT micssb: %s %s" % (get(s, "txmicgain"), get(s, "txmicslot")), bad)
    ok(put(s, "txmicgain=42")[0] == F.OK, "PUT txmicgain=42", bad)
    ok(get(s, "micssb") == "micssb=42" and get(s, "micfm") == "micfm=60" and get(s, "micbtssb") == "micbtssb=30", "txmicgain changed the current slot only: %s" % [get(s, k) for k in MIC_KEYS], bad)
    h, text = cur_copy(pair)
    want = ("micssb=42\n", "micam=55\n", "micfm=60\n", "micbtssb=30\n", "micbtam=35\n", "micbtfm=45\n")
    ok(text and all(x in text for x in want) and "txmicgain" not in text and "txmicslot" not in text, "stored text %r" % text, bad)
    s.run_for(0.3)
    ok(s.u32("rad_mic_gain") == 42, "application rad_mic_gain %d (want 42)" % s.u32("rad_mic_gain"), bad)
    s2 = new(halves=pair.halves_mem, card=s.card, run=0.6)
    got = [get(s2, k) for k in MIC_KEYS]
    ok(got == ["micssb=42", "micam=55", "micfm=60", "micbtssb=30", "micbtam=35", "micbtfm=45"], "after the reboot %s" % got, bad)
    ok(get(s2, "txmicgain") == "txmicgain=42", "txmicgain after the reboot: %s" % get(s2, "txmicgain"), bad)
    s2.run_for(0.5)
    ok(s2.u32("rad_mic_gain") == 42, "application rad_mic_gain after the reboot %d (want 42)" % s2.u32("rad_mic_gain"), bad)
    end(s, bad); end(s2, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_mic_migrate():
    """20261219v15 migration: a store from before (one MIC gain, the application's key micgain=70, no slot keys) gives EVERY slot 70
    (nothing changes for the operator), the current slot too (txmicgain, the application's rad_mic_gain); a slot stored next to it
    wins (micam=10); a later PUT of one slot leaves the others at the old value; the old key itself is left as it was (not rewritten)"""
    bad = []
    halves = E.default_image()
    halves[1][0xF400:0xF800] = old_copy("cfgver=1\nmicgain=70\nmicam=10\neeporig=1234abcd\n")
    s = new(halves=halves); pair = s.pair
    got = [get(s, k) for k in MIC_KEYS]
    ok(got == ["micssb=70", "micam=10", "micfm=70", "micbtssb=70", "micbtam=70", "micbtfm=70"], "migrated slots %s" % got, bad)
    ok(get(s, "txmicgain") == "txmicgain=70", "txmicgain %s" % get(s, "txmicgain"), bad)
    s.run_for(0.5)
    ok(s.u32("rad_mic_gain") == 70, "application rad_mic_gain %d (want 70)" % s.u32("rad_mic_gain"), bad)
    ok(put(s, "micfm=20")[0] == F.OK, "PUT micfm=20", bad)
    got = [get(s, k) for k in MIC_KEYS]
    ok(got == ["micssb=70", "micam=10", "micfm=20", "micbtssb=70", "micbtam=70", "micbtfm=70"], "after micfm=20 %s" % got, bad)
    h, text = cur_copy(pair)
    ok(text and "micgain=70\n" in text and "micfm=20\n" in text, "stored text %r" % text, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


if __name__ == "__main__":
    for f, b in (EEPW, RADIO):
        if not os.path.exists(f): print("FAIL settings: %s missing - scripts/build_fw.sh first" % f); sys.exit(1)
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-settings/%-20s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    if POLL_US: print("fw-settings: longest eepcfg_poll() call %d us (15000 allowed); longest step begin/orig/wr/ack/rb/sd %s us" % (max(u for u, _ in POLL_US), [max(st[i] for _, st in POLL_US) for i in range(6)]))
    print("TOTAL fw-settings: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
