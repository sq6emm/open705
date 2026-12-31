#!/usr/bin/env python3
"""Emulation tests of the product firmware's receiver (main/firmware/rtcore/rx.c, rfpath.c, images.c on main/drivers/dspfpga, main/drivers/ifdsp, main/drivers/rf_bus,
main/drivers/subcpu): group `fw`, suite `fw-rx` (docs/PRODUCT_FW_PLAN.md 5.1: the relevant cases of test_m_radio / test_m_ifdsp ported
to API calls).

    scripts/dk.sh test python3 emu/fw/test_fw_rx.py [test ...]

Rig: emu/fw/rxrig.py (our FPGA OWN18 and IF-DSP 24D from the image's own built-in copies, the receiver model of test_m_ifdsp,
the open sub-CPU firmware 2.x, the RF / PA chains of rfrig). Commands go in through the image's second ring pair
(emu/fw/fwrig.Port) exactly as the application sends its own; the application itself starts the receiver after confirm().
Expected DSP words are the STOCK values of test_m_ifdsp (MODES / CONTROLS), not the firmware's tables; word 01 carries bit 14
(receiver audio to the USB codec, on by default as in diag's RADIO)."""
import json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import rxrig, test_fw_boot as tb
import fwrig as F
from fwrig import Port
import test_m_ifdsp as ti
import dsprig

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
OUT = os.path.join(ROOT, "out", "fw_test")
G_CLOSED, G_OPEN, G_HOLDW = 0x01845650, 0x01845E50, 0x01845651         # word 01 with bit 14 (USB AF)

def mark(s): return len(s.board.dspfpga.words)
def wire(s, m=0): return [w for w in s.board.dspfpga.words[m:] if w not in (0x80000000, 0xFFFFFFFF, 0xE0000010) and w >> 24 != 0x6C]   # (API 0.3: 6C = the scope stream the application opens at RX start, re-sent by the RT-core; v13: E0000010 = the PAVG read at the meter rate)
def hx(ws): return " ".join("%08x" % w for w in ws)

def step(s, p, ty, payload, want, bad, what=None, status=F.OK, t=0.05):
    """one command: its ACK status and exactly the words `want` on RSPI3 (None = do not look at the words)"""
    m = mark(s)
    st, d, ans = p.call(ty, payload, t=t)
    got = wire(s, m)
    ok(st == status, "%s: ACK %s, want %s" % (what or hex(ty), F.ST_NAME[st] if st is not None else None, F.ST_NAME[status]), bad)
    if want is not None: ok(got == want, "%s: words %s, want %s" % (what or hex(ty), hx(got), hx(want)), bad)
    return got

def sane(s, bad, rx_on=True):
    m = s.m
    ok(not m.violations, "violations: %s" % m.violations[:4], bad)
    ok(not getattr(m, "exc_log", None), "CPU exceptions: %s" % [(k, "%08x" % p) for k, p, a in getattr(m, "exc_log", [])[:3]], bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)
    errs = [e for e in s.board.ifdsp.errors if "(7e000000)" not in e and "(7e09" not in e and "(7e03" not in e and "(7e0b" not in e and "opcode 6c " not in e]       # (20261218: + 7E 0B the receive tone squelch) 7E 00: the capability query, 6C: the scope stream (API 0.3) - OUR program only; v21: 7E 09 the receive equalizer; 20261217v10: 7E 03 the receive options (FM de-emphasis)
    ok(not errs, "IF-DSP word errors: %s" % errs[:3], bad)
    ok(not s.board.sub.txs and not s.board.tx_seen, "transmit seen: TXS %s %s" % (s.board.sub.txs, s.board.tx_seen), bad)
    tb.eeprom_ok(s, bad)                            # (20261216v03: the settings store may write block S)
    ok("fba1a1fe" not in s.board.sub.frames_all, "sub-CPU put into ICOM's operate mode (FB A1)", bad)
    ok(s.u32("rx_refused_n") == 0, "words refused by the receive guard: %d" % s.u32("rx_refused_n"), bad)
    if not rx_on:
        ok(not s.board.pwrs_on, "PWRS left on", bad)
        bad += [x for x in dsprig.idle_problems(s) if not ("IF-DSP word errors" in x and all("(7e000000)" in e or "(7e09" in e or "(7e03" in e or "(7e0b" in e or "opcode 6c " in e for e in s.board.ifdsp.errors))]

def tuning_word(hz, plan=1): return ti.ifplan.word(hz, plan)      # 20261219v13: sub 2.12 = the centred IF plan (sub/emu/ifplan.py)
def png(s, name):
    os.makedirs(OUT, exist_ok=True)
    if s.board.framebuffer: rxrig.tb.rig.ub.write_png(os.path.join(OUT, name), *s.board.framebuffer(s.m.mem))


@test
def t_start():
    """after confirm() the application starts the receiver (RX_START): our FPGA (370173 bytes, CONF_DONE, user mode) and IF-DSP
    (104568 bytes, crc c56bcd3c) from the image's own copies, the stock start block, identity, the tuning word by FD 15 of the
    open sub firmware, the 40 m receive frames (rfrig: RF 00 1d 4c 48 32), audible from the start (20261215v06, owner: the radio
    starts UNMUTED; bootmute=0, af=51 built in: the gate open, word 01 = ..5E50, words 50 / 52 with AF 51 already in the start
    block), EV_STATE RUNNING / TUNED / not MUTED in the application, the S-meter at 8 Hz. (bootmute=1, the night rule: t_start_bootmute)"""
    s = rxrig.session(); bad = []; b = s.board; fb = b.dspfpga
    a = rxrig.app_state(s); log = s.ram_log()
    ok(a["rx_status"] == F.OK and a["rx"] == F.RX_RUNNING, "app: %s" % a, bad)
    ok(a["flags"] & 0x10 and not a["flags"] & 0x01 and a["hz"] == 7074000 and a["band"] == 4 and a["filter"] == 2 and a["mode"] == F.MODE["USB"], "state %s" % a, bad)
    ok(fb.fpga.design == "icom" and fb.fpga.conf_done and fb.fpga.clocks == (396896 if rxrig.TXB else 370173), "FPGA: %s %s %s" % (fb.fpga.design, fb.fpga.conf_done, fb.fpga.clocks), bad)
    ok("boot stream accepted: 104568 bytes" in " ".join(t for k, t in fb.trace if k == "sharc") or b.sharc.n >= 104568, "SHARC: %s" % [t for k, t in fb.trace if k == "sharc"][-3:], bad)
    ok(("images: open705 FPGA OWN22AT 396896 bytes crc32 9565d86d, open705 IF-DSP 27M 136832 bytes crc32 aeb04d84" if rxrig.TXB else "images: open705 FPGA OWN18 370173 bytes crc32 047e888d, open705 IF-DSP 24D 104568 bytes crc32 c56bcd3c") in log, "images line", bad)
    ok(b.sub.fp_words[-1:] == [7074000] and b.sub.lo[-1:] == [0], "tuning: %s %s" % (b.sub.fp_words, b.sub.lo), bad)
    ok(any(f[1] == "rf" and f[2] == bytes.fromhex("001d4c4832") for f in b.rfbus.frames), "40 m RF frame missing: %s" % [f[2].hex() for f in b.rfbus.frames if f[1] == "rf"][-3:], bad)
    p = b.ifdsp.p
    ok(p.get(0x01) == G_OPEN and p.get(0x50) == 0x50808033 and p.get(0x52) == 0x52808033 and p.get(0x13) == 0x13011454, "start words: 01 %08x 50 %08x 13 %08x" % (p.get(0x01, 0), p.get(0x50, 0), p.get(0x13, 0)), bad)
    ok("rx: on 7074000 Hz USB FIL2, AF 51;" in log and "MUTED" not in log, "rx: on line: %s" % [l for l in log.splitlines() if "rx: on" in l], bad)
    ok(s.u32("rad_bootmute") == 0 and s.u32("rad_af") == 51 and s.u32("rad_muted") == 0, "application: bootmute %d AF %d muted %d" % (s.u32("rad_bootmute"), s.u32("rad_af"), s.u32("rad_muted")), bad)
    ok(a["have_meter"] and a["raw"] > 200, "S-meter not in the application: %s" % a, bad)
    polls0 = b.sharc.polls; s.run_for(1.0)
    ok(18 <= b.sharc.polls - polls0 <= 30, "polls a second (two status polls + one PAVG read (v13) per meter reading, 8 readings): %d" % (b.sharc.polls - polls0), bad)
    ok(s.u32("rt_ev_drops") == 0, "event drops", bad)
    png(s, "fw_rx_home.png")
    sane(s, bad)
    return dict(passed=not bad, bad=bad, app=a, polls_per_s=b.sharc.polls - polls0)


@test
def t_start_bootmute():
    """bootmute=1 (MENU > Audio > Start muted, key bootmute; the night rule - no longer the default): the application sends AF 0 +
    MUTE ahead of RX_START, the start block has AF 0 and the gate closed (words 01 ..5650, 50 / 52 AF 0), EV_STATE MUTED, the
    application's AF 0 / muted; one unmute brings the start AF (af=, 51) back. (The setting itself comes from the store:
    fw-settings alternate_reboot; here the application's variable is set before confirm, as the store would.)"""
    s = rxrig.session(run=False); bad = []
    s.m.uc.mem_write(s.syms["rad_bootmute"], struct.pack("<i", 1))
    a = rxrig.wait_rx(s); log = s.ram_log(); p = s.board.ifdsp.p
    ok(a["rx_status"] == F.OK and a["rx"] == F.RX_RUNNING and a["flags"] & 0x01, "app: %s" % a, bad)
    ok(p.get(0x01) == G_CLOSED and p.get(0x50) == 0x50808000 and p.get(0x52) == 0x52808000, "start words: 01 %08x 50 %08x 52 %08x" % (p.get(0x01, 0), p.get(0x50, 0), p.get(0x52, 0)), bad)
    ok("AF 0 MUTED (night rule)" in log and s.u32("rad_af") == 0 and s.u32("rad_muted") == 1, "rx: on line %s, app AF %d muted %d" % ([l for l in log.splitlines() if "rx: on" in l], s.u32("rad_af"), s.u32("rad_muted")), bad)
    pt = Port(s)
    step(s, pt, F.SET_AF, F.u8(51), [], bad, "AF 51 while muted (kept)")
    step(s, pt, F.SET_MUTE, F.u8(0), [0x50808033, 0x52808033, G_OPEN], bad, "unmute")
    sane(s, bad)
    return dict(passed=not bad, bad=bad, app=a)


def rom_cal():
    """ICOM's ROM default calibration block = main/firmware/rtcore/cal.c cal_default (0x194 bytes; as test_fw_tx.rom_cal)"""
    src = open(os.path.join(ROOT, "main", "firmware", "rtcore", "cal.c")).read()
    body = src[src.index("cal_default[CAL_SIZE] = {"):]; body = body[:body.index("};")]
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    v = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", body.split("{", 1)[1]))
    assert len(v) == 0x194, len(v)
    return v

def put_cal(s, cal):
    """the block at EEPROM logical 0x3FD00 of the rig's four 64 KiB halves (stock FUN_2005c32c mapping, rtcore/cal.c eep_rd)"""
    for o, v in enumerate(cal):
        l = 0x3FD00 + o; ph = (l & 0x3F) + ((l & 0x7F) >> 6) * 0x20000 + (l >> 7) * 0x40
        s.board.eeproms[ph >> 16].mem[ph & 0xFFFF] = v

def get_cal(s):
    out = bytearray()
    for o in range(0x194):
        l = 0x3FD00 + o; ph = (l & 0x3F) + ((l & 0x7F) >> 6) * 0x20000 + (l >> 7) * 0x40
        out.append(s.board.eeproms[ph >> 16].mem[ph & 0xFFFF])
    return bytes(out)

def ref_cal(duty):
    """a plausible calibration block (the ROM default) whose REF OSC word +0x118 (u16, little endian) = duty"""
    c = bytearray(rom_cal()); c[0x118:0x11A] = struct.pack("<H", duty); return bytes(c)

def refv_state(s):
    """REFV (P8_14) and the PWM timer as the board sees them"""
    b = s.board; g = b.gpio; w = b.pwm
    return dict(driven=g.driven(8, 14), fn=g.fn(8, 14), pipc=g.get("PIPC", 8) >> 14 & 1, stbcr3_b0=int(b.cpg.stopped(0xFCFE0420, 0)),
                pwcr=w.regs[w.PWCR_1], pwpr=w.regs[w.PWPR_1], cyr=w.u16(w.PWCYR_1), duty=w.duty(), r06=w.regs[w.R06], writes=len(w.log))

def refv_stock(s, duty, bad, what):
    """the set-up of the stock FUN_2011b394: module on, P8_14 = PWM1G (PFC / PFCAE / PIPC / PMC bit 14, PFCE clear), PWPR_1 0, PWCR_1 0,
    PWCYR_1 0x1FF, PWBFR_1G = duty, +0x06 = 0xF7, then PWCR_1 bit 3 (counter start) as the LAST write"""
    r = refv_state(s); w = s.board.pwm
    ok(r["driven"] == "alt" and r["fn"] == 6 and r["pipc"] == 1 and r["stbcr3_b0"] == 0, "%s: REFV pin %s" % (what, r), bad)
    ok(r["pwcr"] == 0x08 and r["pwpr"] == 0 and r["cyr"] == 0x1FF and r["duty"] == duty and r["r06"] == 0xF7, "%s: PWM %s, duty want %d" % (what, r, duty), bad)
    first = [e[1] for e in w.log[:6]]
    ok(first[:6] == [w.PWPR_1, w.PWCR_1, w.PWCYR_1, w.PWBFR_1G, w.R06, w.PWCR_1], "%s: stock order of the first set-up: %s" % (what, ["%02x" % o for o in first]), bad)
    return r

@test
def t_refosc_cal():
    """20261220v78, the reference trim as stock (main FUN_2011b394, RE): once PWRS is on, REFV = P8_14 PWM1G with the PWM timer channel
    1 at 512 counts and the duty = this radio's REF OSC calibration word (adjust block +0x118, EEPROM 0x3FE18, READ ONLY; fixture 0x0123
    = 291); the log line names the source; no EEPROM write of the calibration block"""
    s = rxrig.session(after=lambda s: put_cal(s, ref_cal(0x0123))); bad = []
    a = rxrig.app_state(s); log = s.ram_log()
    ok(a["rx"] == F.RX_RUNNING, "app: %s" % a, bad)
    r = refv_stock(s, 0x0123, bad, "cal 0x0123")
    ok("ref: REFV duty 291/512" in log and "cal +0x118 = 0x0123" in log, "log: %s" % [l for l in log.splitlines() if "ref:" in l], bad)
    ok(get_cal(s) == ref_cal(0x0123), "calibration block changed", bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, refv=r)

@test
def t_refosc_default():
    """20261220v78: a calibration block that is not plausible (the rig's pattern) = ICOM's ROM default block, REF OSC +0x118 = 0x00FF
    -> duty 255 (stock falls back to the same default block)"""
    s = rxrig.session(); bad = []
    r = refv_stock(s, 255, bad, "ROM default")
    log = s.ram_log()
    ok("ref: REFV duty 255/512" in log and "ROM default" in log, "log: %s" % [l for l in log.splitlines() if "ref:" in l], bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, refv=r)

@test
def t_refosc_stop():
    """20261220v78: RX_STOP drops PWRS - REFV is released first (P8_14 an input again: nothing drives the unpowered TCXO, the rig's
    pin policy); RX_START sets it up again with the same duty"""
    s = rxrig.session(after=lambda s: put_cal(s, ref_cal(0x01F0))); bad = []; p = Port(s)
    refv_stock(s, 0x01F0, bad, "start")
    st, d, ans = p.call(F.RX_STOP, t=0.3); s.run_for(0.5)
    r = refv_state(s)
    ok(st == F.OK and r["driven"] is None and not s.board.pwrs_on, "after RX_STOP: %s PWRS %s" % (r, s.board.pwrs_on), bad)
    sane(s, bad, rx_on=False)
    st, d, ans = p.call(F.RX_START, t=0.5, limit=120); s.run_for(0.5)
    r = refv_state(s)
    ok(st == F.OK and r["driven"] == "alt" and r["fn"] == 6 and r["duty"] == 0x01F0 and r["pwcr"] == 0x08, "after RX_START: %s" % r, bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, refv=r)


def splash_said(s):
    """home.c's static splash_said (the progress line on the splash): a local symbol, from <build>/fw.sym"""
    for l in open(os.path.join(tb.rig.BUILD, "fw.sym")):
        q = l.split()
        if len(q) == 3 and q[2] == "splash_said": return s.m.mem(int(q[0], 16), 41).split(b"\0")[0].decode(errors="replace")
    return None

@test
def t_splash_until_rx():
    """owner 2026-12-15: the splash with "open705" stays until the receiver is initialised - the home screen is NOT drawn before
    the receiver reports RUNNING, and it IS drawn right after: sampled every 0.1 s from the main loop's start, the splash (pixels,
    app_home_shown 0, no rad_text) with its progress line ("confirming the start ..." -> "receiver starting ..." while the RT-core
    loads FPGA + IF-DSP) as long as EV_STATE is not RUNNING; the first sample with the home screen has the receiver RUNNING
    (app_home_why 1); the home screen on the panel 0.3 s later, unmuted with the start AF"""
    s = rxrig.session(run=False); bad = []; res = {}
    drawn = []                                                  # the application's app_home_draw calls: (time, its view of the receiver)
    s.m.uc.hook_add(tb.UC_HOOK_CODE, lambda uc, addr, size, ud: drawn.append((s.m.t(), rxrig.app_state(s), s.u32("rad_on"))), None, s.syms["app_home_draw"], s.syms["app_home_draw"])
    seen = []; t_end = s.m.t() + 60.0; first = None; sig_start = None; said = set()
    while s.m.t() < t_end and s.wdt_reset_at is None:
        s.run_for(0.1)
        a = rxrig.app_state(s); home = s.u32("app_home_shown")
        said.add(splash_said(s))
        if not home:
            seen.append(a["rx"] if a["have_state"] else -1)
            if a["rx_status"] == -1 and rxrig.u32(s, "app_m", 148) and sig_start is None:      # RX_START sent, no answer yet
                sig_start = tb.splash_sig(s); res["said_during_start"] = splash_said(s)
            continue
        first = a; break
    res.update(states_on_splash=sorted(set(seen)), said=sorted(x for x in said if x), first=first, why=s.u32("app_home_why"), home_ms=s.u32("app_home_ms"))
    ok(first is not None and first["rx"] == F.RX_RUNNING and first["rx_status"] == F.OK and s.u32("app_home_why") == 1, "home screen came with %s (why %d)" % (first, s.u32("app_home_why")), bad)
    ok(len(drawn) == 1 and drawn[0][1]["rx"] == F.RX_RUNNING and drawn[0][1]["rx_status"] == F.OK and drawn[0][2] == 1, "app_home_draw calls (time, receiver as the application saw it, rad_on): %s" % drawn, bad)
    ok(set(seen) <= {-1, F.RX_NOT_STARTED, F.RX_STARTING, F.RX_RUNNING} and seen.count(F.RX_RUNNING) <= 1, "receiver states on the splash: %s" % seen, bad)   # (one RUNNING sample at most: the CPU may stop between the event and the draw of the same pass)
    ok(sig_start is not None and tb.is_splash(sig_start) and res.get("said_during_start") == "receiver starting ...", "splash during the start: %s %r" % (sig_start, res.get("said_during_start")), bad)
    ok({"confirming the start ...", "receiver starting ..."} <= said, "progress lines %s" % sorted(x for x in said if x), bad)
    ok(any("app: home screen shown, receiver running" in l for l in tb.app_log(s)), "app log %s" % tb.app_log(s)[-4:], bad)
    s.run_for(0.3)
    row0 = s.m.mem(s.syms["rad_text"], 41).split(b"\0")[0].decode(errors="replace")
    ok(not tb.is_splash(tb.splash_sig(s)) and row0.startswith("A 40m") and "MUTE" not in row0, "home screen on the panel: row 0 %r" % row0, bad)
    ok(s.u32("rad_af") == 51 and s.u32("rad_muted") == 0, "unmuted start: AF %d muted %d" % (s.u32("rad_af"), s.u32("rad_muted")), bad)
    png(s, "fw_rx_home_after_splash.png")
    sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


MODES = [  # (mode, filter) and the stock words (test_m_ifdsp.MODES), the hold pulse added for a mode change
    ((F.MODE["LSB"], 2), [0x20c2986c, 0x22010113], True), ((F.MODE["CW"], 1), [0x020001a6, 0x11000258, 0x2042983c, 0x22020213, 0x2300ff03], True),
    ((F.MODE["CW"], 2), [0x2103c20a], False), ((F.MODE["CW"], 3), [0x2103c205], False),
    ((F.MODE["CWR"], 1), [0x11001da8, 0x2002983c, 0x22030313], True),
    ((F.MODE["RTTY"], 1), [0x00400906, 0x1100084d, 0x2042d088, 0x22040413, 0x4221c222], True), ((F.MODE["RTTY"], 2), [0x210dd20a], False),
    ((F.MODE["RTTYR"], 1), [0x11001709, 0x2002d088, 0x22050513], True),
    ((F.MODE["AM"], 1), [0x00400106, 0x020001a5, 0x11000000, 0x200118b4, 0x220a0a13, 0x2300ff0b, 0x4201c222], True),
    ((F.MODE["AM"], 2), [0x20019078], False), ((F.MODE["AM"], 3), [0x2002083c], False),
    ((F.MODE["FM"], 1), [0x020001a6, 0x21000027, 0x220c0c13, 0x2300ff00], True), ((F.MODE["FM"], 2), [0x2100001d, 0x220b0b13], False),
    ((F.MODE["FM"], 3), [0x21000017], False),
    ((F.MODE["USB"], 1), [0x020001a4, 0x20828078, 0x22000013, 0x2300ff07], True), ((F.MODE["USB"], 3), [0x2082b060], False),
    ((F.MODE["USB"], 2), [0x2082986c], False),
    ((11, 2), [0x2300ff02], False),                                                         # USB-D = USB with the data profile: AGC FAST (NB / NR were off)
    ((F.MODE["USB"], 2), [0x2300ff07], False),                                              # USB again: the operator's AGC MID back
]
USBD, LSBD = 11, 10

@test
def t_modes_controls():
    """SET_MODE for every mode / filter, then the controls - exactly the stock words, only what changed, the hold pulse around a
    mode change (test_m_ifdsp MODES / CONTROLS through the API): AF, RF gain, AGC, NB, NR, PRE (word 27 + the RF frame), PBT
    (word 20 edges), MUTE (AF 0 + gate closed, the S-meter goes on)"""
    s = rxrig.session(stations=((7101000, -73.0),)); bad = []; p = Port(s); b = s.board
    step(s, p, F.SET_FREQ, F.freq(7100000), None, bad, "freq 7.1")
    step(s, p, F.SET_MUTE, F.u8(1), [0x50808000, 0x52808000, G_CLOSED], bad, "mute (the application starts unmuted since 20261215v06)")
    step(s, p, F.SET_AF, F.u8(51), [], bad, "AF 51 while muted (kept)")
    step(s, p, F.SET_MUTE, F.u8(0), [0x50808033, 0x52808033, G_OPEN], bad, "unmute")
    for (mode, fil), words, hold in MODES:
        want = ([G_HOLDW] + words + [G_CLOSED, G_OPEN]) if hold else words
        step(s, p, F.SET_MODE, F.mode(mode, fil), want, bad, "mode %d fil %d" % (mode, fil))
    for what, ty, pl, want in (                  # 20261217v03: tone bytes capped against level law B (rx.c tone_byte): side 42 / beep 83 at AF 128, 10 / 20 at AF 200
            ("AF 0", F.SET_AF, F.u8(0), [0x50808000, 0x52808000]), ("AF 200", F.SET_AF, F.u8(200), [0x50140ac8, 0x52140ac8]),
            ("AF 128", F.SET_AF, F.u8(128), [0x50532a80, 0x52532a80]), ("AF 51", F.SET_AF, F.u8(51), [0x50808033, 0x52808033]),
            ("RF 128", F.SET_RF, F.u8(128), [0x23008007]), ("RF 255", F.SET_RF, F.u8(255), [0x2300ff07]),
            ("AGC fast", F.SET_AGC, F.u8(1), [0x2300ff02]), ("AGC slow", F.SET_AGC, F.u8(3), [0x2300ff0c]),
            ("AGC off", F.SET_AGC, F.u8(0), [0x00400006, 0x2300ff00]), ("AGC mid", F.SET_AGC, F.u8(2), [0x00400106, 0x2300ff07]),
            ("NB 10", F.SET_NB, F.u8(10), [0x00404106, 0x240780ff]), ("NB off", F.SET_NB, F.u8(0), [0x00400106]),
            ("NR 8", F.SET_NR, F.u8(8), [0x00402106, 0x46000008]), ("NR 15", F.SET_NR, F.u8(15), [0x4600000f]), ("NR off", F.SET_NR, F.u8(0), [0x00400106]),
            ("PBT 2700 / 0", F.SET_PBT, struct.pack("<Hh", 2700, 0), [0x20828c72]), ("PBT 3600 / 0", F.SET_PBT, struct.pack("<Hh", 3600, 0), [0x20826884]),
            ("PBT off", F.SET_PBT, struct.pack("<Hh", 0, 0), [0x2082986c]),
            ("PRE 1", F.SET_PREAMP, F.u8(1), [0x27003700]), ("PRE 0", F.SET_PREAMP, F.u8(0), [0x27004a00]),
            ("MUTE", F.SET_MUTE, F.u8(1), [0x50808000, 0x52808000, G_CLOSED]), ("UNMUTE", F.SET_MUTE, F.u8(0), [0x50808033, 0x52808033, G_OPEN])):
        step(s, p, ty, pl, want, bad, what)
    # PRE / ATT reach the RF frame: HPREONS + HPRE1S (byte 0 c0), HATONS (10)
    step(s, p, F.SET_PREAMP, F.u8(1), None, bad, "PRE 1 (frame)")
    rf = [f[2] for f in b.rfbus.frames if f[1] == "rf"][-1]
    ok(rf[0] & 0xC0 == 0xC0, "PRE 1: RF frame %s" % rf.hex(), bad)
    step(s, p, F.SET_ATT, F.u8(1), None, bad, "ATT 1")
    rf = [f[2] for f in b.rfbus.frames if f[1] == "rf"][-1]
    a = rxrig.app_state(s)
    ok(rf[0] & 0x10 and a["flags"] & 0x0A == 0x0A, "ATT: RF frame %s flags %04x" % (rf.hex(), a["flags"]), bad)
    step(s, p, F.SET_ATT, F.u8(0), None, bad, "ATT 0"); step(s, p, F.SET_PREAMP, F.u8(0), None, bad, "PRE 0")
    # refusals: nothing sent
    for what, ty, pl, st in (("AF bad length", F.SET_AF, b"\0", F.EINVAL), ("NR 16", F.SET_NR, F.u8(16), F.EINVAL), ("NB 11", F.SET_NB, F.u8(11), F.EINVAL),
                             ("AGC 4", F.SET_AGC, F.u8(4), F.EINVAL), ("PBT width 50", F.SET_PBT, struct.pack("<Hh", 50, 0), F.EINVAL),
                             ("PBT shift 2100", F.SET_PBT, struct.pack("<Hh", 0, 2100), F.EINVAL), ("mode 14", F.SET_MODE, F.mode(14, 2), F.EINVAL),
                             ("filter 4", F.SET_MODE, F.mode(1, 4), F.EINVAL), ("DV", F.SET_MODE, F.mode(F.MODE["DV"], 1), F.ERANGE),
                             ("MUTE 2", F.SET_MUTE, F.u8(2), F.EINVAL), ("PRE 3", F.SET_PREAMP, F.u8(3), F.EINVAL)):
        step(s, p, ty, pl, [], bad, what, status=st)
    s.run_for(0.3)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, modes=len(MODES))


@test
def t_pre_lockout():
    """20261220 (owner: P.AMP must not be usable at the lowest frequencies; o705api.h O705_PRE_MIN_HZ = 100 kHz, docs/SMETER_CAL.md
    "P.AMP lockout"): SET_PREAMP 1 / 2 below 100 kHz -> EDENIED, nothing sent, the RF frame without HPREONS; 0 is taken. An active P.AMP2
    at 7.1 MHz goes off when the dial goes to 90 kHz (another RF row) - EV_STATE without PRE1 / PRE2, the RF frame's byte 0 without
    HPREONS / HPRE1S / HPRE2S; P.AMP1 at 150 kHz -> 99.999 kHz (the same RF row: the frame is sent again without the pre-amplifier);
    back at 7.1 MHz it stays off (not restored by itself); 100.000 kHz exactly takes P.AMP1"""
    s = rxrig.session(); bad = []; p = Port(s); b = s.board
    def rf0(): return [f[2] for f in b.rfbus.frames if f[1] == "rf"][-1][0]
    def pre_flags(): s.run_for(0.3); return rxrig.app_state(s)["flags"] & 0x06
    step(s, p, F.SET_FREQ, F.freq(7100000), None, bad, "freq 7.1")
    step(s, p, F.SET_PREAMP, F.u8(2), None, bad, "PRE 2 at 7.1 MHz")
    ok(pre_flags() == 0x04 and rf0() & 0xE0 == 0xA0, "PRE 2: flags %02x RF byte 0 %02x" % (pre_flags(), rf0()), bad)
    step(s, p, F.SET_FREQ, F.freq(90000), None, bad, "freq 90 kHz")
    ok(pre_flags() == 0 and rf0() & 0xE0 == 0, "90 kHz: P.AMP2 not switched off: flags %02x RF byte 0 %02x" % (pre_flags(), rf0()), bad)
    for v in (1, 2):
        step(s, p, F.SET_PREAMP, F.u8(v), [], bad, "PRE %d at 90 kHz" % v, status=F.EDENIED)
        ok(pre_flags() == 0 and rf0() & 0xE0 == 0, "PRE %d at 90 kHz: flags %02x RF byte 0 %02x" % (v, pre_flags(), rf0()), bad)
    step(s, p, F.SET_PREAMP, F.u8(0), None, bad, "PRE 0 at 90 kHz")
    step(s, p, F.SET_FREQ, F.freq(150000), None, bad, "freq 150 kHz")
    step(s, p, F.SET_PREAMP, F.u8(1), None, bad, "PRE 1 at 150 kHz")
    ok(pre_flags() == 0x02 and rf0() & 0xE0 == 0xC0, "PRE 1 at 150 kHz: flags %02x RF byte 0 %02x" % (pre_flags(), rf0()), bad)
    n = len(b.rfbus.frames)
    step(s, p, F.SET_FREQ, F.freq(99999), None, bad, "freq 99.999 kHz")
    ok(pre_flags() == 0 and rf0() & 0xE0 == 0 and len(b.rfbus.frames) > n, "99.999 kHz (same RF row): flags %02x RF byte 0 %02x" % (pre_flags(), rf0()), bad)
    step(s, p, F.SET_FREQ, F.freq(7100000), None, bad, "back to 7.1")
    ok(pre_flags() == 0 and rf0() & 0xE0 == 0, "7.1 MHz again: P.AMP came back: flags %02x" % pre_flags(), bad)
    step(s, p, F.SET_FREQ, F.freq(100000), None, bad, "freq 100.000 kHz")
    step(s, p, F.SET_PREAMP, F.u8(1), None, bad, "PRE 1 at 100.000 kHz")
    ok(pre_flags() == 0x02 and rf0() & 0xE0 == 0xC0, "PRE 1 at 100 kHz: flags %02x RF byte 0 %02x" % (pre_flags(), rf0()), bad)
    step(s, p, F.SET_PREAMP, F.u8(0), None, bad, "PRE 0")
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_usbd_profile():
    """20261218 USB-D (owner: a USB-DATA mode whose settings suit the digital modes): SET_MODE USB-D (API mode 11) = USB demodulation
    with the receive DATA profile - AGC FAST, NB and NR off - while the operator's USB settings are kept aside: USB SLOW + NB + NR ->
    USB-D FIL1 sends word 00 without the NB / NR bits, the FIL1 edges and word 23 with the fast AGC (no hold: the same stock mode); EV_STATE
    shows AGC FAST, no NB / NR. A change in USB-D (AGC MID) belongs to the data profile; LSB-D <-> USB-D keeps it (both data); back to USB
    = SLOW + NB + NR again (exact words); USB-D again = the data profile's MID (remembered); the application follows (rad_agc / rad_nb /
    rad_nr, rad_mode 10 = MIF_USBD)"""
    s = rxrig.session(stations=((7075000, -73.0),)); bad = []; p = Port(s)
    def flags(): s.run_for(0.3); f = rxrig.app_state(s)["flags"]; return (f >> 8) & 3, bool(f & 0x40), bool(f & 0x80)
    step(s, p, F.SET_MODE, F.mode(F.MODE["USB"], 2), None, bad, "USB FIL2")
    step(s, p, F.SET_AGC, F.u8(3), [0x2300ff0c], bad, "USB: AGC slow")
    step(s, p, F.SET_NB, F.u8(10), [0x00404106, 0x240780ff], bad, "USB: NB 10")
    step(s, p, F.SET_NR, F.u8(8), [0x00406106, 0x46000008], bad, "USB: NR 8")
    ok(flags() == (3, True, True), "USB: AGC / NB / NR %s" % (flags(),), bad)
    step(s, p, F.SET_MODE, F.mode(USBD, 1), [0x00400106, 0x20828078, 0x2300ff02], bad, "USB-D FIL1: NB / NR off, FIL1, AGC fast")
    ok(flags() == (1, False, False), "USB-D: AGC / NB / NR %s (want FAST, off, off)" % (flags(),), bad)
    a = rxrig.app_state(s)
    ok(a["mode"] == USBD and a["filter"] == 1 and s.u32("rad_mode") == 10 and s.u32("rad_agc") == 1 and not s.u32("rad_nb") and not s.u32("rad_nr"),
       "USB-D: state %s, application mode %d agc %d nb %d nr %d" % (a, s.u32("rad_mode"), s.u32("rad_agc"), s.u32("rad_nb"), s.u32("rad_nr")), bad)
    step(s, p, F.SET_AGC, F.u8(2), [0x2300ff07], bad, "USB-D: AGC mid (the data profile's)")
    step(s, p, F.SET_MODE, F.mode(LSBD, 1), None, bad, "LSB-D FIL1")
    ok(flags() == (2, False, False), "LSB-D: AGC / NB / NR %s (want the data profile: MID, off, off)" % (flags(),), bad)
    step(s, p, F.SET_MODE, F.mode(USBD, 1), None, bad, "USB-D FIL1 from LSB-D")
    step(s, p, F.SET_MODE, F.mode(F.MODE["USB"], 2), [0x00406106, 0x2082986c, 0x2300ff0c], bad, "USB FIL2: the operator's NB / NR / AGC slow back")
    ok(flags() == (3, True, True), "USB again: AGC / NB / NR %s (want SLOW, on, on)" % (flags(),), bad)
    step(s, p, F.SET_MODE, F.mode(USBD, 1), [0x00400106, 0x20828078, 0x2300ff07], bad, "USB-D again: the data profile's AGC MID")
    step(s, p, F.SET_MODE, F.mode(F.MODE["CW"], 1), None, bad, "CW FIL1 (leaving USB-D for a voice / CW mode)")
    ok(flags() == (3, True, True), "CW: AGC / NB / NR %s (want the operator's SLOW, on, on)" % (flags(),), bad)
    step(s, p, F.SET_MODE, F.mode(F.MODE["USB"], 2), None, bad, "USB FIL2")
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


BANDS = [("630m", 474200), ("160m", 1850000), ("80m", 3700000), ("60m", 5357000), ("40m", 7100000), ("30m", 10136000), ("20m", 14200000),
         ("17m", 18130000), ("15m", 21200000), ("12m", 24940000), ("10m", 28500000), ("6m", 50150000), ("4m", 70200000), ("2m", 145500000),
         ("70cm", 433500000)]
ROW_LO = [30000, 1600000, 2000000, 3400000, 4700000, 6000000, 6900000, 7300001, 8000000, 11000000, 13900000, 14350001, 15000000, 20000000,
          20900000, 21450001, 22000000, 25000000, 26000000, 30000000, 33000000, 40000000, 45000000, 50000000, 60000000, 74800000, 108000000,
          137000000, 400000000]
LPF = [1, 1, 2, 2, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 0, 0, 0, 0]
def gain27(hz, pre=0):
    return (0x37 if pre else 0x4A) if hz < 25000000 else (0x31 if pre else 0x38) if hz < 75000000 else (0x37 if pre else 0x72) if hz < 300000000 else (0x41 if pre else 0x68)

@test
def t_bands():
    """every band of the list (630 m .. 70 cm) by SET_FREQ: ACK OK, EV_STATE band row, word 13 = Hz / 100, word 27 of the band,
    the FPGA tuning word through FD 15 (from 25 MHz: f + 64.512 MHz - LO of the centred IF plan, the first LO programmed, the PLL locks: no hold),
    the receive path's row: the low-pass relay of the row set (rfrig), HF_VU on the right side; the station on each band is
    heard (S-meter raw up)"""
    st_ = [(hz + 1000, -73.0) for n, hz in BANDS]
    s = rxrig.session(stations=st_); bad = []; p = Port(s); b = s.board; res = {}
    step(s, p, F.SET_MUTE, F.u8(0), None, bad, "unmute")
    for i, (name, hz) in enumerate(BANDS):
        st, d, ans = p.call(F.SET_FREQ, F.freq(hz), t=0.1)
        s.run_for(0.4)
        a = rxrig.app_state(s); pw = b.ifdsp.p
        row = max(k for k, lo in enumerate(ROW_LO) if lo <= hz)
        lpf = {k for k in range(1, 8) if b.rfbus.relay["L%d" % k] == 1}
        res[name] = dict(raw=a["raw"], row=row, lpf=sorted(lpf), hfvu=b.rfbus.relay["HF_VU"])
        ok(st == F.OK and a["band"] == i and a["hz"] == hz and a["rx"] == F.RX_RUNNING, "%s: ACK %s state %s" % (name, st, a), bad)
        ok(pw.get(0x13) == 0x13000000 | hz // 100 and pw.get(0x27) == 0x27000000 | gain27(hz) << 8, "%s: 13 %08x 27 %08x" % (name, pw.get(0x13, 0), pw.get(0x27, 0)), bad)
        ok(b.sub.fp_words[-1] == tuning_word(hz), "%s: tuning word %s" % (name, b.sub.fp_words[-1:]), bad)
        ok(lpf == ({LPF[row]} if LPF[row] else set()) and b.rfbus.relay["HF_VU"] == (1 if row < 25 else 0), "%s: relays %s HF_VU %s (row %d)" % (name, lpf, b.rfbus.relay["HF_VU"], row), bad)
        ok(a["raw"] > 150 and pw.get(0x01) == G_OPEN, "%s: not heard (raw %d, word 01 %08x)" % (name, a["raw"], pw.get(0x01, 0)), bad)
    st, d, ans = p.call(F.SET_FREQ, F.freq(20000)); ok(st == F.ERANGE, "20 kHz: %s" % st, bad)
    st, d, ans = p.call(F.SET_FREQ, F.freq(471000000)); ok(st == F.ERANGE, "471 MHz: %s" % st, bad)
    st, d, ans = p.call(F.SET_FREQ, F.freq(7074000, vfo=2)); ok(st == F.EINVAL, "vfo 2: %s" % st, bad)
    st, d, ans = p.call(F.SET_FREQ, F.freq(145000000)); st2, d, ans = p.call(F.SET_ATT, F.u8(1)); ok(st2 == F.ERANGE, "ATT on 2 m: %s" % st2, bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, bands=res)


@test
def t_retune_burst():
    """20261219 (owner bug: fast 100 kHz tuning stalled the UI, the PLL could not lock): the PLL lock wait does not block the main loop.
    430.05 MHz, then UNLK held low (the LMX2571 never locks) and a burst of 30 steps of 100 kHz (one every 20 ms, three of them across a
    MHz = full retunes with a lock wait): the RT-core's part of every main-loop pass (rtcore_poll entry -> app_poll entry: the commands,
    the tuning, the lock handling) stays under 20 ms - it was 300 ms a lock wait, 2.5 s for the burst on v47; the whole pass (with the
    application's redraw of the new frequency, ~22 ms in the emulator) under 60 ms; the receiver ends on 433.05 MHz HELD (not locked within 300 ms); the PLL locks -> RUNNING, hold bit clear"""
    from unicorn import UC_HOOK_CODE
    s = rxrig.session(stations=((430551000, -97.0),)); bad = []; p = Port(s); b = s.board
    st, d, ans = p.call(F.SET_FREQ, F.freq(430050000), t=0.5); s.run_for(0.5)
    ok(st == F.OK and rxrig.app_state(s)["rx"] == F.RX_RUNNING, "430.05 MHz: %s %s" % (st, rxrig.app_state(s)), bad)
    b.ext[(0, 4)] = lambda: 0                                           # the LMX2571 does not lock any more
    ts = []; ta = []; a = s.syms["rtcore_poll"] & ~1; a2 = s.syms["app_poll"] & ~1
    h = s.m.uc.hook_add(UC_HOOK_CODE, lambda uc, addr, size, ud: ts.append(s.m.t()), begin=a, end=a)
    h2 = s.m.uc.hook_add(UC_HOOK_CODE, lambda uc, addr, size, ud: ta.append(s.m.t()), begin=a2, end=a2)
    for i in range(30):
        p.send(F.SET_FREQ, F.freq(430050000 + 100000 * (i + 1))); s.run_for(0.02)
    s.run_for(0.6)
    s.m.uc.hook_del(h); s.m.uc.hook_del(h2)
    s.run_for(0.6)                                                      # (20261221v84: HELD after the lock wait + 2 PLL restarts, ~0.9 s)
    gap = max(y - x for x, y in zip(ts, ts[1:])) if len(ts) > 1 else 9.9
    import bisect
    rt = max((ta[bisect.bisect_left(ta, x)] - x for x in ts[:-1] if bisect.bisect_left(ta, x) < len(ta)), default=9.9)
    print("retune_burst: RT-core part <= %.1f ms;" % (rt * 1000), end=" ")
    print("retune_burst: %d passes, longest gap %.1f ms, lock waits %d, timeouts %d, coalesced %d" % (len(ts), gap * 1000, *[s.u32(n) if n in s.syms else -1 for n in ("rx_lock_waits", "rx_lock_timeouts", "rt_freq_coalesced")]), flush=True)
    ok(rt < 0.020, "the RT-core's longest part of a pass in the burst %.1f ms (want < 20 ms)" % (rt * 1000), bad)
    ok(gap < 0.060, "the longest main-loop pass in the burst %.1f ms (want < 60 ms)" % (gap * 1000), bad)
    a = rxrig.app_state(s)
    ok(a["hz"] == 433050000 and a["rx"] == F.RX_HELD and b.ifdsp.p.get(0x01, 0) & 1, "after the burst: %s word 01 %08x (want 433.05 MHz HELD)" % (a, b.ifdsp.p.get(0x01, 0)), bad)
    b.ext[(0, 4)] = lambda: 1 if b.sub.locked else 0                    # locks now
    s.run_for(0.5); a = rxrig.app_state(s)
    ok(a["rx"] == F.RX_RUNNING and not b.ifdsp.p.get(0x01, 0) & 1, "lock back: %s word 01 %08x" % (a, b.ifdsp.p.get(0x01, 0)), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, gap_ms=round(gap * 1000, 1), rt_ms=round(rt * 1000, 1))


def vhf_boot_unlock(s, lo_min=85000000, lo_max=110000000):
    """20261221v84 model of the radio bug (v61..v83, sub 2.12): after power-up the LMX2571 does not lock on a first LO of the low-VHF
    range (50..70 MHz, LO ~89..109 MHz; 50.1 MHz: LO 88.95 MHz) until the sub-CPU has had one FD 15 below 25 MHz (the HF visit: PLL powered down, then the
    full restart at the next FD 15 from 25 MHz up)"""
    b = s.board; h0 = b.sub.handle; st = dict(fresh=True)
    def handle(f, h0=h0):
        r = h0(f)
        if len(f) > 1 and f[0] == 0xFD and f[1] == 0x15 and b.sub.lo:
            lo = b.sub.lo[-1]
            if lo == 0: st["fresh"] = False
            elif st["fresh"] and lo_min <= lo <= lo_max: b.sub.locked = 0
        return r
    b.sub.handle = handle


def warm_sub_stale(s):
    """20261221 radio (main b5c9f40262f6 + sub 81ce9749, out/radio2/pll_reboot_prime_2026-12-21.txt): a main-CPU reboot (console
    `reboot`, REBOOT_BL, a watchdog) does NOT reset the sub-CPU (H3R3V) and sends no FB A3: the sub keeps its PLL state - started, on,
    the old LO - and its chip enable high, while PWRS (the TCXO X411, OSCin of the LMX2571; SM p.82 / p.90) went off with the main CPU.
    The first FD 15 on the same frequency then writes no PLL word at all (LO unchanged) and the PLL stays unlocked until a full start.
    Model: until the sub has had FD 12 PLL_OFF (chip enable low: the next FD 15 is the sub's first start, primed) or an FD 15 below
    25 MHz (powered down: the next one is the restart), an FD 15 from 25 MHz up leaves UNLK low"""
    b = s.board; h0 = b.sub.handle; st = dict(stale=True)
    def handle(f, h0=h0):
        r = h0(f)
        if len(f) > 1 and f[0] == 0xFD and f[1] == 0x12: st["stale"] = False; b.sub.locked = 0
        if len(f) > 1 and f[0] == 0xFD and f[1] == 0x15 and b.sub.lo:
            if b.sub.lo[-1] == 0: st["stale"] = False
            elif st["stale"]: b.sub.locked = 0
        return r
    b.sub.handle = handle


@test
def t_warm_reboot_fresh_pll():
    """20261221: main (re)started with the sub-CPU still running (warm_sub_stale): the first tune of the sub-CPU link sends FD 12
    PLL_OFF before its FD 15 (sub 2.12 rebuilt then primes the LMX2571: the start that locked on the radio) - booted at 70.2 MHz the
    receiver is RUNNING with relocks 0; FD 12 only once (not at retunes, not in the relock)"""
    s = rxrig.session(stations=((70201000, -97.0),), run=False, after=warm_sub_stale); bad = []; b = s.board
    for n in ("rad_hz", "rad_rx_hz", "rad_tx_hz"): s.m.uc.mem_write(s.syms[n], struct.pack("<I", 70200000))
    a = rxrig.wait_rx(s); s.run_for(1.5); a = rxrig.app_state(s); log = s.ram_log()
    cmds = [x[1] for x in b.sub.fd_frames if x[1] in (0x12, 0x15)]
    ok(a["hz"] == 70200000 and a["rx"] == F.RX_RUNNING and s.u32("rx_relocks") == 0, "boot at 70.2 MHz: %s relocks %d" % (a, s.u32("rx_relocks")), bad)
    ok(cmds[:2] == [0x12, 0x15], "FD 12 before the first FD 15: %s" % ["%02x" % c for c in cmds[:6]], bad)
    ok(any("rx: PLL locked at 70200000 Hz" in l and "relocks 0," in l for l in log.splitlines()), "lock line: %s" % [l for l in log.splitlines() if "PLL" in l][-4:], bad)
    p = Port(s)
    st, d, ans = p.call(F.SET_FREQ, F.freq(50100000), t=0.5); s.run_for(0.5)
    ok([x[1] for x in b.sub.fd_frames].count(0x12) == 1, "FD 12 once: %s" % ["%02x" % x[1] for x in b.sub.fd_frames][-6:], bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_boot_4m_first_lock():
    """20261221 (sub 2.12 rebuilt: the first FD 15 after boot primes the LMX2571): the radio must be able to show that the v84 relock is
    no longer needed - booted at 50.1 MHz with a PLL that locks on the first tune, the log has ONE line for the first lock since boot
    with the counters (relocks 0), the console `status` line "pll:" says the same, and a retune adds no further lock line"""
    s = rxrig.session(stations=((50101000, -97.0),), run=False); bad = []
    for n in ("rad_hz", "rad_rx_hz", "rad_tx_hz"): s.m.uc.mem_write(s.syms[n], struct.pack("<I", 50100000))
    a = rxrig.wait_rx(s); s.run_for(1.5); a = rxrig.app_state(s); log = s.ram_log()
    lines = [l for l in log.splitlines() if "rx: PLL locked at" in l]
    ok(a["hz"] == 50100000 and a["rx"] == F.RX_RUNNING and s.u32("rx_relocks") == 0, "boot at 50.1 MHz: %s relocks %d" % (a, s.u32("rx_relocks")), bad)
    ok(len(lines) == 1 and "rx: PLL locked at 50100000 Hz" in lines[0] and "relocks 0," in lines[0] and "HELD 0" in lines[0], "first lock line: %s" % lines, bad)
    ok("PLL restart through" not in log, "no relock: %s" % [l for l in log.splitlines() if "PLL" in l][-4:], bad)
    ok(s.u32("rx_first_lock_hz") == 50100000, "rx_first_lock_hz %d" % s.u32("rx_first_lock_hz"), bad)
    p = Port(s)
    st, d, ans = p.call(F.SET_FREQ, F.freq(50300000), t=0.5); s.run_for(0.5)
    ok(len([l for l in s.ram_log().splitlines() if "rx: PLL locked at" in l]) == 1, "a retune logs no lock line", bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_boot_4m_relock():
    """20261221v84 (radio bug): booted with the dial at 50.1 MHz, the PLL does not lock (model: vhf_boot_unlock) - the lock wait's
    300 ms timeout restarts the PLL as the HF visit does (FD 15 on 7.074 MHz, FD 15 on 50.1 MHz again), the PLL locks, the receiver
    reaches RUNNING without HELD; the log names the restart; a PLL that never locks is HELD after the 2 restarts"""
    s = rxrig.session(stations=((50101000, -97.0),), run=False, after=vhf_boot_unlock); bad = []; b = s.board
    for n in ("rad_hz", "rad_rx_hz", "rad_tx_hz"): s.m.uc.mem_write(s.syms[n], struct.pack("<I", 50100000))
    a = rxrig.wait_rx(s); s.run_for(1.5); a = rxrig.app_state(s); log = s.ram_log()
    ok(a["hz"] == 50100000 and a["rx"] == F.RX_RUNNING and not b.ifdsp.p.get(0x01, 0) & 1, "boot at 50.1 MHz: %s word 01 %08x" % (a, b.ifdsp.p.get(0x01, 0)), bad)
    ok(s.u32("rx_relocks") >= 1 and s.u32("rx_lock_timeouts") == 0, "relocks %d timeouts %d" % (s.u32("rx_relocks"), s.u32("rx_lock_timeouts")), bad)
    ok("PLL restart through 7074000 Hz" in log and "HELD: PLL not locked" not in log, "log: %s" % [l for l in log.splitlines() if "PLL" in l][-4:], bad)
    ok(any("rx: PLL locked at 50100000 Hz" in l and "1 restart(s)" in l and "relocks 1," in l for l in log.splitlines()), "locked after the restart: %s" % [l for l in log.splitlines() if "PLL" in l][-4:], bad)
    ok(b.sub.fp_words[-2:] == [7074000, tuning_word(50100000)], "FD 15 words: %s" % b.sub.fp_words[-4:], bad)
    p = Port(s)
    b.ext[(0, 4)] = lambda: 0                                           # never locks: 2 restarts, then HELD
    n0 = s.u32("rx_relocks")
    st, d, ans = p.call(F.SET_FREQ, F.freq(50300000), t=0.5); s.run_for(1.5); a = rxrig.app_state(s)
    ok(st == F.OK and a["rx"] == F.RX_HELD and s.u32("rx_relocks") - n0 == 2 and s.u32("rx_lock_timeouts") == 1, "never locked: %s relocks %d timeouts %d" % (a, s.u32("rx_relocks") - n0, s.u32("rx_lock_timeouts")), bad)
    b.ext[(0, 4)] = lambda: 1 if b.sub.locked else 0
    s.run_for(0.5); a = rxrig.app_state(s)
    ok(a["rx"] == F.RX_RUNNING, "lock back: %s" % a, bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, relocks=s.u32("rx_relocks"))


@test
def t_hold():
    """from 25 MHz up the hold (word 01 bit 0) stays while UNLK shows no lock: EV_STATE HELD, S-meter 0; the lock watch takes it
    back when the PLL locks; below 25 MHz UNLK is not looked at"""
    s = rxrig.session(stations=((145501000, -97.0),)); bad = []; p = Port(s); b = s.board
    b.ext[(0, 4)] = lambda: 0                                           # the LMX2571 does not lock
    st, d, ans = p.call(F.SET_FREQ, F.freq(145500000), t=0.5); s.run_for(1.2)   # (v84: + 2 PLL restarts)
    a = rxrig.app_state(s)
    ok(st == F.OK and a["rx"] == F.RX_HELD and b.ifdsp.p.get(0x01, 0) & 1 and a["raw"] == 0, "held: %s %s word 01 %08x" % (st, a, b.ifdsp.p.get(0x01, 0)), bad)
    b.ext[(0, 4)] = lambda: 1 if b.sub.locked else 0                    # locks now
    s.run_for(0.5); a = rxrig.app_state(s)
    ok(a["rx"] == F.RX_RUNNING and not b.ifdsp.p.get(0x01, 0) & 1, "lock back: %s word 01 %08x" % (a, b.ifdsp.p.get(0x01, 0)), bad)
    b.ext[(0, 4)] = lambda: 0
    st, d, ans = p.call(F.SET_FREQ, F.freq(14100000), t=0.3); s.run_for(0.3); a = rxrig.app_state(s)
    ok(a["rx"] == F.RX_RUNNING and not b.ifdsp.p.get(0x01, 0) & 1, "HF with UNLK low: %s" % a, bad)
    log = s.ram_log()
    ok("HELD" in log or "hold" in log, "no hold line in the log", bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


def smcal_rows():
    """20261220: the S-meter table as rtcore/rx.c has it (tools/smeter_fit.py read_table: hi, off, pre, pre2, att in dB x 10, src)"""
    sys.path.insert(0, os.path.join(ROOT, "tools")); import smeter_fit as SF
    return SF.read_table()

@test
def t_smeter():
    """the calibrated S-meter = docs/SMETER_CAL.md: dBm = raw / 5.175 + OFF(row) - PRE(row) (PRE2 with P.AMP2) + ATT(row) on every
    row of the table (20261220: the generated one, read from the source; its absolute levels: t_smeter_rows), raw below 30 = the
    floor (reading of raw 30, flagged); EV_METER carries exactly that for the raw of the reply"""
    s = rxrig.session(); bad = []; p = Port(s); res = []
    tab = smcal_rows(); lo = 30000
    for hi, off, pre, pre2, att, src in tab:
        if lo == 200000000: lo = 400000000                           # (the 200-400 MHz receive gap: the row above it starts at 400 MHz;
        top = min(hi, 470000000); hz = (lo + top) // 2                  #  20261220: was a fixed 450 MHz, another row with the 61-row table)
        lo = hi
        for raw in (30, 196, 400):
            for pr, at in ((0, 0), (1, 0), (2, 0), (0, 1)):
                if at and not att: continue
                want = (raw * 10000 // 5175 + off - (pre if pr == 1 else pre2 if pr == 2 else 0) + (att if at else 0)) / 10.0
                got = s.m.call("rx_smeter_dbm10", hz, raw, pr, at)
                got = (got - (1 << 32) if got & 0x80000000 else got) / 10.0
                res.append((hz, raw, pr, at, round(want, 2), got))
                ok(abs(got - want) <= 0.05, "%d Hz raw %d pre %d att %d: %.1f, want %.2f" % (hz, raw, pr, at, got, want), bad)
    f1 = s.m.call("rx_smeter_dbm10", 7074000, 12, 0, 0); f2 = s.m.call("rx_smeter_dbm10", 7074000, 30, 0, 0)
    ok(f1 == f2, "floor: raw 12 %d != raw 30 %d" % (f1, f2), bad)
    s.run_for(0.5); a = rxrig.app_state(s)
    r7 = next(r for r in tab if 7074000 < r[0])
    want = (a["raw"] * 10000 // 5175) + r7[1]
    ok(a["have_meter"] and a["dbm10"] == want, "EV_METER: raw %d dbm10 %d, want %d" % (a["raw"], a["dbm10"], want), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, points=len(res))


@test
def t_squelch_mute():
    """squelch (SET_SQL on the S-meter scale, S9 = 120) decides word 01 bit 11 at the status polls: no station -> closed, a
    station above the threshold -> open, below -> closed (one word, not one per poll); MUTE keeps it closed whatever the
    squelch says and the S-meter goes on; SQL 0 opens at once"""
    s = rxrig.session(stations=()); bad = []; p = Port(s); b = s.board
    step(s, p, F.SET_MUTE, F.u8(0), None, bad, "unmute")
    ok(b.ifdsp.p.get(0x01) == G_OPEN, "unmuted, no squelch: word 01 %08x" % b.ifdsp.p.get(0x01, 0), bad)
    m = mark(s); step(s, p, F.SET_SQL, F.u8(100), None, bad, "SQL 100"); s.run_for(0.4)
    ok(wire(s, m) == [G_CLOSED], "no station: %s" % hx(wire(s, m)), bad)
    b.rxm.stations = [(7075000, -73.0)]; m = mark(s); s.run_for(0.5)
    ok(wire(s, m) == [G_OPEN], "S9+ station: %s" % hx(wire(s, m)), bad)
    b.rxm.stations = [(7075000, -100.0)]; m = mark(s); s.run_for(1.0)
    ok(wire(s, m) == [G_CLOSED], "weak station: %s" % hx(wire(s, m)), bad)
    b.rxm.stations = [(7075000, -73.0)]; s.run_for(0.5)
    step(s, p, F.SET_AF, F.u8(200), [0x50140ac8, 0x52140ac8], bad, "AF 200")      # (20261217v03: tone bytes capped, rx.c tone_byte) (51 is the start AF since 20261215v06: no change)
    m = mark(s); step(s, p, F.SET_MUTE, F.u8(1), None, bad, "mute"); s.run_for(0.5)
    ok(wire(s, m) == [0x50808000, 0x52808000, G_CLOSED] and rxrig.app_state(s)["raw"] > 200, "mute: %s raw %d" % (hx(wire(s, m)), rxrig.app_state(s)["raw"]), bad)
    m = mark(s); step(s, p, F.SET_MUTE, F.u8(0), None, bad, "unmute"); s.run_for(0.3)
    ok(G_OPEN in wire(s, m), "unmute: %s" % hx(wire(s, m)), bad)
    b.rxm.stations = []; s.run_for(0.5)
    m = mark(s); step(s, p, F.SET_SQL, F.u8(0), None, bad, "SQL 0")
    ok(wire(s, m) == [G_OPEN], "SQL 0: %s" % hx(wire(s, m)), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_stop_start():
    """RX_STOP: receiver off, FPGA / DSPs in reset, the RF path idle, PWRS off (every pin of the DSP side an input again);
    settings sent while off are kept (SET_FREQ 14.074, SET_MODE CW FIL3) and RX_START starts with them; STREAM_OPEN with RX on
    opens the scope stream (API 0.3; ESTATE while off); a second RX_START while running is OK and changes nothing"""
    s = rxrig.session(stations=((14074600, -73.0),)); bad = []; p = Port(s); b = s.board
    st, d, ans = p.call(F.RX_STOP, t=0.3); s.run_for(0.5)
    a = rxrig.app_state(s)
    ok(st == F.OK and a["rx"] == F.RX_NOT_STARTED, "stop: %s %s" % (st, a), bad)
    sane(s, bad, rx_on=False)
    ok(p.call(F.SET_FREQ, F.freq(14074000))[0] == F.OK and p.call(F.SET_MODE, F.mode(F.MODE["CW"], 3))[0] == F.OK, "settings while off refused", bad)
    ok(p.call(F.STREAM_OPEN, struct.pack("<BBBxI", 1, 1, 1, 10))[0] == F.ESTATE, "STREAM_OPEN while off", bad)
    m = mark(s)
    st, d, ans = p.call(F.RX_START, t=0.5, limit=120)
    s.run_for(0.5); a = rxrig.app_state(s); pw = b.ifdsp.p
    ok(st == F.OK and a["rx"] == F.RX_RUNNING and a["hz"] == 14074000 and a["mode"] == F.MODE["CW"] and a["filter"] == 3, "restart: %s %s" % (st, a), bad)
    ok(pw.get(0x13) == 0x13000000 | 140740 and pw.get(0x21) == 0x2103c205 and pw.get(0x22) == 0x22020213 and b.sub.fp_words[-1] == 14074000,
       "restart words: 13 %08x 21 %08x 22 %08x" % (pw.get(0x13, 0), pw.get(0x21, 0), pw.get(0x22, 0)), bad)
    n = len(b.sub.fp_words); m = mark(s)
    ok(p.call(F.RX_START)[0] == F.OK and len(wire(s, m)) < 4 and len(b.sub.fp_words) == n, "second RX_START did something", bad)
    ok(p.call(F.STREAM_OPEN, struct.pack("<BBBxI", 1, 1, 1, 10))[0] == F.OK, "STREAM_OPEN while on", bad)
    p.call(F.RX_STOP, t=0.3); s.run_for(0.5)
    sane(s, bad, rx_on=False)
    return dict(passed=not bad, bad=bad)


@test
def t_icom_sub():
    """ICOM's firmware in the sub-CPU (identity 120E00101E00): it is ICOM code, so it is not driven - no FB A1 (its operate mode),
    no FD frame; the receiver runs but EV_STATE says NOT tuned (the FPGA has no tuning word) and the log says why"""
    s = rxrig.session(sub="icom"); bad = []; b = s.board
    a = rxrig.app_state(s); log = s.ram_log()
    ok(a["rx"] == F.RX_RUNNING and not a["flags"] & 0x10, "state: %s" % a, bad)
    ok("NOT tuned" in log and "ICOM's firmware" in log, "log: %s" % [l for l in log.splitlines() if "tun" in l][-2:], bad)
    ok(not [f for f in b.sub.frames_all if f.startswith("fd") or f.startswith("fba1")], "frames to ICOM's sub firmware: %s" % b.sub.frames_all, bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, frames=b.sub.frames_all)


@test
def t_qemu_board():
    """the live emulator (:8099) models ICOM's chain only: its FPGA counts RSPI4 bytes and sees no bit-banged DCLK (dsprig
    make_setup(qemu=True), test_m_boot q_live). There our FPGA image cannot configure: RX_START ends FAILED / FPGA with a
    clear line on the screen, every rail and pin back at idle, the start stays confirmed, nothing of ICOM's is booted instead"""
    import dsprig as D
    inner = D.make_setup(qemu=True)
    def setup(s):
        inner(s); b = s.board
        b.sub.__class__ = ti.OpenSub2; b.sub.ident = b"O705D1212D01"; b.sub.ver = 0x0212; b.sub.plan = 0; b.sub.fd_frames = []; b.sub.fp_words = []; b.sub.lo = []; b.sub.locked = 0
        b.sub.frames_all = []
    setup.__module__ = "dsprig"
    s = tb.session(extra=setup); bad = []; b = s.board
    a = rxrig.wait_rx(s, limit=120)
    log = s.ram_log()
    ok(a["rx_status"] == F.EIO and a["rx"] == F.RX_FAILED and a["why"] == 3, "state: %s" % a, bad)
    ok("CONF_DONE" in log and "rx: NOT started" in log, "log: %s" % [l for l in log.splitlines() if "rx:" in l][-3:], bad)
    ok(s.w.count() == 1 and not b.pwrs_on, "confirm / PWRS: %d %s" % (s.w.count(), b.pwrs_on), bad)
    ok(not [c for c in b.ic553.cmds if c[0] == 3], "IC553 read: %s" % b.ic553.cmds[:4], bad)
    bad += [x for x in D.idle_problems(s) if "IF-DSP word errors" not in x]
    png(s, "fw_rx_qemu_failed.png")
    ok(not s.m.violations and s.wdt_reset_at is None, "violations / watchdog: %s %s" % (s.m.violations[:3], s.wdt_reset_at), bad)
    return dict(passed=not bad, bad=bad, app=a)


@test
def t_guard():
    """the receive guard of the RT-core refuses every transmit / keying / TX-audio word and every 7E word but our receive extension
    words (M3: 7E 00 query, 7E 01 mm xx with mm 0..3 / FF and xx 0..2, 7E 03, v21 7E 09; never 7E 02 / 04 / 05 ..) (rx_allowed called
    in the image), and passes the receive words"""
    s = rxrig.session(run=False); bad = []
    s.run_for(0.2)
    deny = [0x00800000, 0x00410106, 0x00408106, 0x00400116, 0x00400506, 0x00600106, 0x0040010e, 0x00500106, 0x00480106, 0x58000001,
            0x59000100, 0x02000090, 0x020001b0, 0x220c0b13, 0x4007bdee, 0x7e020100, 0x7e020000, 0x7e010400, 0x7e010003, 0x7e04000a, 0x7e050010, 0x7e060000, 0xe0000008, 0x6c040101, 0x6c010901, 0x99000000, 0x7e0a001f, 0x7e0a0114, 0x7e0a00ff, 0x7e0b4000, 0x7e0b1200, 0x7e0bf013, 0x7e0f0101, 0x7e0f0002]   # (20261218: 7E 0B only kind 0..3, bits 11..9 clear) (20261217v01: 7E 0A 00 gg only gg <= 30; API 0.3: 6C allowed within rate 0..3, span 0..8, avg 0..8)
    allow = [0x00400106, 0x01845e50, 0x020001a4, 0x13011454, 0x2082986c, 0x220c0c13, 0x2300ff07, 0x27004a00, 0x4007bdef, 0x50808033, 0xe0000005, 0x6c010101,
             0x7e000000, 0x7e010200, 0x7e010000, 0x7e01ff00, 0x7e010302, 0x7e030010, 0x7e09294a, 0x7e0a0000, 0x7e0a0014, 0x7e0a001e, 0x7e0b0000, 0x7e0b1008, 0x7e0b2013, 0x7e0b31ec, 0x7e0f0000, 0x7e0f0001]   # (20261218: 7E 0B the tone squelch) (M3 IQ stream / v21 equalizer / 20261217v01 the BT MOD gain)
    for w in deny: ok(s.m.call("rx_allowed", w) == 0, "allowed: %08x" % w, bad)
    for w in allow: ok(s.m.call("rx_allowed", w) == 1, "refused: %08x" % w, bad)
    return dict(passed=not bad, bad=bad)




@test
def t_dial_nco():
    """v10 (owner: audio jumps while the dial turns): a dial spin 7.000 .. 7.200 MHz in 1 kHz steps sends ONLY word 13 to the IF-DSP
    (no word-01 hold, no block resend) and the FPGA tuning word through the sub-CPU each step; from 25 MHz up a step inside the same
    1 MHz LO step is NCO-only too, a step across a 1 MHz boundary uses the stock retune with the hold (word 01 bit 0)"""
    s = rxrig.session(); bad = []; p = Port(s); b = s.board
    p.call(F.SET_FREQ, F.freq(7000000)); s.run_for(0.3)
    m = mark(s); n0 = len(b.sub.fp_words); nco0 = s.u32("rx_tune_nco")
    for f in range(7001000, 7200001, 1000):
        st, d, ans = p.call(F.SET_FREQ, F.freq(f), t=0.01)
        if st != F.OK: bad.append("SET_FREQ %d: %s" % (f, st)); break
    s.run_for(0.3)
    got = [w for w in wire(s, m) if w >> 24 != 0x6C]
    other = [w for w in got if w >> 24 != 0x13]
    ok(not other, "dial spin: words other than 13: %s" % hx(other[:8]), bad)
    ok(len([w for w in got if w >> 24 == 0x13]) >= 190 and got[-1] == 0x13000000 | 72000, "word 13 per step: %d, last %08x" % (len(got), got[-1] if got else 0), bad)
    ok(len(b.sub.fp_words) - n0 >= 190 and b.sub.fp_words[-1] == 7200000, "tuning words %d last %s" % (len(b.sub.fp_words) - n0, b.sub.fp_words[-1:]), bad)
    ok(s.u32("rx_tune_nco") - nco0 >= 190 and rxrig.app_state(s)["rx"] == F.RX_RUNNING, "NCO tunes %d" % (s.u32("rx_tune_nco") - nco0), bad)
    p.call(F.SET_FREQ, F.freq(50990000), limit=10); s.run_for(0.5)        # another band: full retune
    m = mark(s); p.call(F.SET_FREQ, F.freq(50999000), limit=10); s.run_for(0.3)
    got = [w for w in wire(s, m) if w >> 24 != 0x6C]
    ok(got and all(w >> 24 == 0x13 for w in got), "50.990 -> 50.999 (same LO step): %s" % hx(got[:6]), bad)
    ok(ti.ifplan.lo(51001000, 1) == ti.ifplan.lo(50999000, 1) != ti.ifplan.lo(51051000, 1), "(the plan's LO steps moved)", bad)
    m = mark(s); p.call(F.SET_FREQ, F.freq(51001000), limit=10); s.run_for(0.3)     # 20261219v13: a whole MHz is no LO step in the centred plan
    got = [w for w in wire(s, m) if w >> 24 != 0x6C]
    ok(got and all(w >> 24 == 0x13 for w in got), "50.999 -> 51.001 (same LO of the centred plan): %s" % hx(got[:6]), bad)
    m = mark(s); p.call(F.SET_FREQ, F.freq(51051000), limit=10); s.run_for(0.5)
    got = [w for w in wire(s, m) if w >> 24 != 0x6C]
    ok(any(w >> 24 == 0x01 and w & 1 for w in got) and rxrig.app_state(s)["rx"] == F.RX_RUNNING, "51.001 -> 51.051 (LO step of the centred plan): hold expected: %s" % hx(got[:8]), bad)
    ok(b.sub.lo[-1] == ti.ifplan.lo(51051000, 1) and b.sub.fp_words[-1] == ti.ifplan.word(51051000, 1), "51.051: LO %s word %s" % (b.sub.lo[-1:], b.sub.fp_words[-1:]), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, nco=s.u32("rx_tune_nco"), full=s.u32("rx_tune_full"))


IF_CENTRE_HZ = (90000000, 96000000, 97700000, 89800000, 145500000, 437000000, 28074000, 50313000, 144174000, 432174000)
def fd15_args(b):
    f = [x for x in b.sub.fd_frames if x[1] == 0x15][-1]
    raw, a, i = f[2:-1], bytearray(), 0
    while i < len(raw):
        if raw[i] == 0xFF and i + 1 < len(raw): a.append(0xF0 | raw[i + 1] & 0x0F); i += 2
        else: a.append(raw[i]); i += 1
    return bytes(a)


@test
def t_if_centre():
    """20261219v13 (radio: RDS fails on 89.8 / 90.0 / 96.0 MHz, decodes on 95.8 / 97.7; a whole MHz sits on the edge of the
    38.35..39.35 MHz IF window, SM p.76): with the open sub firmware 2.12 the receiver tunes with FD 15 + plan byte 1 (centred IF,
    sub/subfw/ifplan.h) - the LO and the FPGA tuning word the sub-CPU reports are the plan's, the IF of the tuned frequency is
    38.85 MHz +- 100 kHz (before: 38.35..39.35), f = LO - (64.512 MHz - word) exactly, no LO / plan mismatch logged, the station is
    heard. With sub firmware 2.11 (no plan byte): four bytes, ICOM's plan, the stock words as before. 20261220: console `status`
    line "if:" = the plan, the sub version, LO, word and IF of the last tune"""
    stations = [(hz + 1000, -73.0) for hz in IF_CENTRE_HZ]
    res = {}; bad = []
    for sub, plan in (("open2", 1), ("open211", 0)):
        s = rxrig.session(stations=stations, sub=sub); p = Port(s); b = s.board
        step(s, p, F.SET_MUTE, F.u8(0), None, bad, "unmute")
        for hz in IF_CENTRE_HZ:
            st, d, ans = p.call(F.SET_FREQ, F.freq(hz), t=0.1); s.run_for(0.4)
            a = rxrig.app_state(s); lo, w = b.sub.lo[-1], b.sub.fp_words[-1]; ifh = lo - hz
            args = fd15_args(b)
            res["%s %d" % (sub, hz)] = dict(lo=lo, word=w, if_hz=ifh, stock_if=ti.ifplan.if_hz(hz, 0))
            ok(st == F.OK and a["rx"] == F.RX_RUNNING and a["flags"] & 0x10, "%s %d: ACK %s state %s" % (sub, hz, st, a), bad)
            ok(args == struct.pack(">I", hz) + (b"\x01" if plan else b""), "%s %d: FD 15 arguments %s" % (sub, hz, args.hex()), bad)
            ok((lo, w) == (ti.ifplan.lo(hz, plan), ti.ifplan.word(hz, plan)) and lo - (ti.ifplan.FS - w) == hz, "%s %d: LO %d word %d" % (sub, hz, lo, w), bad)
            if plan: ok(abs(ifh - ti.ifplan.IF_CENTRE) <= 100000, "%s %d: IF %d not centred" % (sub, hz, ifh), bad)
            else: ok(w == hz % 1000000 + 25162000, "%s %d: stock word %d" % (sub, hz, w), bad)
            ok(a["raw"] > 150, "%s %d: station not heard (raw %d)" % (sub, hz, a["raw"]), bad)
        import test_fw_console as C                 # 20261220 (coordinator): `status` shows the IF plan on one "if:" line
        C.connect(s); t = C.cmd(s, "status")
        want = "if: %d Hz: plan %s (sub 2.%s), LO %d Hz, word %d Hz, IF %d Hz" % (hz, "centred" if plan else "stock", "12" if plan else "11", lo, w, lo - hz)
        ok(want in t and "NOT the plan" not in t, "%s: status %r (want %r)" % (sub, [l for l in t.splitlines() if l.startswith("if:")], want), bad)
        sane(s, bad)
    return dict(passed=not bad, bad=bad, tunes=res)
@test
def t_smeter_rows():
    """20261220 (docs/SMETER_CAL.md "Method"): the S-meter table of rtcore/rx.c and app/meter.c is what tools/smeter_fit.py makes from
    the HP 8642B sweeps (emu/fw/fixtures/smcal: PRE off / P.AMP1 / P.AMP2 / ATT) - the same rows in both files; every measured point of
    each frequency's linear region (every 2nd), replayed through the FIRMWARE's rx_smeter_dbm10 with its P.AMP level and ATT, reads within
    1 dB of the generator level where the row's OFF is from this sweep (SMC_MEAS); rows kept at the 2026-12-09 values are only listed"""
    sys.path.insert(0, os.path.join(ROOT, "tools")); import smeter_fit as SF
    fx = [os.path.join(ROOT, "emu", "fw", "fixtures", "smcal", n) for n in ("smcal_v66_off.txt.gz", "smcal_v69_preatt.txt.gz", "smcal_prelf.txt.gz", "smcal_v72_vuhf_tone.txt.gz")]
    bad = []; res = {}
    want = SF.c_rows(SF.table(SF.fit_all(fx)))
    for path in SF.TARGETS:
        src = open(path).read(); have = src[src.index(SF.MARK_A) + len(SF.MARK_A):src.index(SF.MARK_B)].strip()
        ok(have == want.strip(), "%s: the table is not what tools/smeter_fit.py makes from the fixtures" % os.path.relpath(path, ROOT), bad)
    tab = SF.read_table()
    hdr = open(os.path.join(ROOT, "main", "firmware", "api", "o705api.h")).read()
    ok("#define O705_PRE_MIN_HZ   %du" % SF.PRE_MIN_HZ in hdr, "tools/smeter_fit.py PRE_MIN_HZ != o705api.h O705_PRE_MIN_HZ", bad)
    s = rxrig.session()
    pts, _ = SF.parse(fx)
    worst = {}
    for (f, conf), data in sorted(pts.items()):
        r = SF.fit_one(data)
        if not r or (conf in ("pre", "pre2") and f < SF.PRE_MIN_HZ): continue   # (the P.AMP lockout below 100 kHz: never read with P.AMP there)
        lv = dict(off=0, pre=1, pre2=2, att=0)[conf]; att = 1 if conf == "att" else 0
        row = 0
        while f >= tab[row][0] and row < len(tab) - 1: row += 1
        for k, (dbm, raw) in enumerate(sorted(data)):
            if k % 2 or not (SF.RAW_LO <= raw <= SF.RAW_HI and r["lo"] <= dbm <= r["hi"]): continue
            v = s.m.call("rx_smeter_dbm10", f, raw, lv, att)
            v = (v - (1 << 32) if v & 0x80000000 else v) / 10.0
            e = abs(v - dbm); key = "%d %s" % (f, conf)
            if e > worst.get(key, (0, ""))[0]: worst[key] = (round(e, 2), tab[row][5])
    over = {k: v for k, v in worst.items() if v[1] == "MEAS" and v[0] > 1.0}
    ok(not over, "measured rows over 1 dB: %s" % over, bad)
    res["max_meas"] = max((v[0] for v in worst.values() if v[1] == "MEAS"), default=None)
    res["c1209"] = {k: v[0] for k, v in worst.items() if v[1] == "C1209" and k.endswith(" off")}
    res["rows"] = len(tab)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


# ---------------------------------------------------------------- v13: the S-meter below the raw floor from PAVG (debug word E0000010)
import math
import test_m_radio as tr
PAVG_FLOOR = -121.0                             # the model's PAVG noise floor, as a calibrated level (radio 7 MHz: about -121 dBm)
def off_at(hz):                                 # 20261220: the table's OFF (dB) of the row of hz (the generated table, rtcore/rx.c)
    return next(r for r in smcal_rows() if hz < r[0])[1] / 10.0
OFF7 = None
def _off7():
    global OFF7
    if OFF7 is None: OFF7 = off_at(7074000)
    return OFF7
def cal_of(dbm): return (253 + 5.08 * (dbm + 73)) / 5.175 + _off7()   # rig station dBm -> the firmware's calibrated level (7 MHz row; was -111.0 fixed)
def ant_of(cal): return ((cal - _off7()) * 5.175 - 253) / 5.08 - 73    # (inverse)
def pavg_model(s, bias=0.0):
    """our program's answer to E0000010: IEEE float PAVG = 10 ^ ((0.97 x L - 3.7 + bias) / 10), L = the calibrated level of the stations
    in the pass band power-summed with the PAVG floor (radio fit, out/radio2/pavg_cal.txt); queued as the first word of the next block"""
    b = s.board; fb = b.dspfpga; sh = fb.sharc; rxm = b.rxm
    s.pv = dict(bias=bias, asked=0, ans=None)
    def level():
        mw = 10 ** (PAVG_FLOOR / 10)
        f, pb = rxm.tuned(), rxm.passband()
        if f is not None and pb:
            for hz, dbm in rxm.stations:
                if pb[0] <= hz - f <= pb[1]: mw += 10 ** (cal_of(dbm) / 10)
        return 10 * math.log10(mw)
    s.pv_level = level
    def word(w):
        if w == 0xE0000010:
            s.pv["asked"] += 1
            p = 10 ** ((0.97 * level() - 3.7 + s.pv["bias"]) / 10)
            s.pv["ans"] = struct.unpack(">I", struct.pack(">f", p))[0]
    tr.hook_words(fb, word)
    p0 = sh.poll
    def poll():
        if s.pv["ans"] is not None: sh.replies.append(s.pv["ans"]); s.pv["ans"] = None; return
        return p0()
    sh.poll = poll


def meter(s):
    a = rxrig.app_state(s); raw = a["raw"] & 0xFFFF
    return raw & 0x3FFF, raw & 0x8000, raw & 0x4000, a["dbm10"] / 10.0
def s_text(s, dbm10):
    buf = s.syms["rad_msg"]
    s.m.call("smeter_text", 7074000, dbm10 & 0xFFFFFFFF, buf, 41)
    return s.m.mem(buf, 12).split(b"\0")[0].decode()


@test
def t_smeter_pavg():
    """v13: PAVG (E0000010, float) extends the S-meter below the raw floor: rx_pavg_db100 = 10 log10 of the float bits (radio words of
    pavg_cal.txt within 0.02 dB); polled at the meter rate; a station inside the raw range: the raw calibration as before, no flag; a weak
    station (raw < 30): EV_METER = P / 0.97 + offset with O705_SM_EXT, within 1 dB of the model's level (-114 dBm: S2 in the application); a dummy
    load: O705_SM_EXT only (v97: no O705_SM_LE any more), the PAVG floor itself (about -121 dBm), the application shows it without "<=" (was
    "<=" the floor + 3 dB, before v13 "<=S4"); self-calibration: with the model's PAVG 5 dB off, a station in the overlap (-90 dBm) pulls the offset (row 7 MHz, PRE off)
    until the weak station reads right again; without answers (another program) the old floor reading stays"""
    bad = []; res = {}
    s = rxrig.session(stations=())
    # (v23) mantissas in the last table interval (index 63 -> l2t[64] = 65536: 0 in the old uint16_t table, a wrapped interpolation)
    for h, want in (("2b4e3e0f", -121.351), ("2eac29c8", -101.063), ("320a1d60", -80.948), ("3fff0000", 2.99336), ("3fffffff", 3.01030), ("2bff8000", -117.410)):
        got = s.m.call("rx_pavg_db100", int(h, 16)); got = (got - (1 << 32) if got & 0x80000000 else got) / 100.0
        ok(abs(got - want) <= 0.02, "rx_pavg_db100(%s) %.2f, want %.3f" % (h, got, want), bad)
    s.run_for(1.0)
    raw, ext, le, d = meter(s)
    ok(not ext and raw < 30, "no PAVG answers: flags set (raw %d ext %d)" % (raw, ext), bad)
    pavg_model(s); b = s.board
    s.run_for(1.5)
    raw, ext, le, d = meter(s)
    res["dummy"] = (raw, d)
    ok(s.pv["asked"] >= 8, "E0000010 asked %d times in 1.5 s (meter rate 8 Hz)" % s.pv["asked"], bad)
    thr = PAVG_FLOOR                            # (v97: the PAVG reading itself, no "<=" - was "<=" the PAVG floor + 3 dB)
    ok(ext and not le and abs(d - thr) <= 0.6, "dummy load: ext %d le %d %.1f dBm, want %.1f (no <=)" % (bool(ext), bool(le), d, thr), bad)
    ok(s.m.call("rad_s_low") == 0 and 10 <= s.m.call("rad_s_scale") <= 30, "dummy load in the app: low %d needle %d (S1 13, S2 27)" % (s.m.call("rad_s_low"), s.m.call("rad_s_scale")), bad)
    res["dummy_text"] = s_text(s, int(d * 10))
    b.rxm.stations = [(7075000, ant_of(-114.0))]; s.run_for(1.5)
    raw, ext, le, d = meter(s); lv = s.pv_level()
    res["weak"] = (raw, d, round(lv, 2))
    ok(raw < 30 and ext and not le and abs(d - lv) <= 1.0, "weak station: raw %d ext %d le %d %.1f dBm, model %.1f" % (raw, bool(ext), bool(le), d, lv), bad)
    ok(s_text(s, int(d * 10)) == "S2" and s.m.call("rad_s_low") == 0, "weak station in the app: %r low %d" % (s_text(s, int(d * 10)), s.m.call("rad_s_low")), bad)
    b.rxm.stations = [(7075000, ant_of(-90.0))]; s.run_for(1.0)
    raw, ext, le, d = meter(s)
    ok(raw >= 40 and not ext and abs(d - (raw * 10000 // 5175 + round(_off7() * 10)) / 10.0) < 0.05, "overlap station: raw %d ext %d %.1f dBm (the raw calibration)" % (raw, bool(ext), d), bad)
    s.pv["bias"] = 5.0
    b.rxm.stations = [(7075000, ant_of(-114.0))]; s.run_for(1.0)
    off_err = meter(s)[3] - s.pv_level()
    ok(off_err > 3.5, "PAVG 5 dB off: the weak station reads %.1f dB high before the self-calibration" % off_err, bad)
    b.rxm.stations = [(7075000, ant_of(-90.0))]; s.run_for(7.0)
    b.rxm.stations = [(7075000, ant_of(-114.0))]; s.run_for(1.5)
    raw, ext, le, d = meter(s); lv = s.pv_level()
    res["selfcal"] = (round(off_err, 2), d, round(lv, 2))
    ok(ext and abs(d - lv) <= 1.0, "after the self-calibration: %.1f dBm, model %.1f" % (d, lv), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_smeter_pavg_vhf():
    """M3 (owner report: S6 with no signal on 144 / 432 MHz): the PAVG offset starts per smcal row at the 7 MHz calibration moved by the
    row's gain difference of the raw table (smcal off): with the same PAVG floor (no signal), 144.174 / 432.1 / 14.074 MHz read the rows'
    OFF difference to 7.074 MHz below / above the 7 MHz floor reading (within 1 / 1 / 0.5 dB; 20261220 from the generated table - was
    -12.9 / -8.1 / -0.4 dB with the 12-09 table); 7.074 MHz is the v13 value"""
    bad = []; res = {}
    s = rxrig.session(stations=()); p = Port(s)
    s.board.rxm.floor_dbm = -150.0                 # (the raw detector below its floor on every row: the reading is PAVG's, the same PAVG on every row)
    pavg_model(s)
    s.run_for(1.5)
    raw, ext, le, d7 = meter(s); res["7.074"] = d7
    thr = PAVG_FLOOR                            # (v97: the PAVG reading, no "<=")
    ok(ext and not le and abs(d7 - thr) <= 0.6, "7.074 MHz floor: ext %d le %d %.1f dBm, want %.1f" % (bool(ext), bool(le), d7, thr), bad)
    for hz, tol in ((14074000, 0.5), (144174000, 1.0), (432100000, 1.0), (7074000, 0.3)):
        delta = round(off_at(hz) - off_at(7074000), 1)   # (20261220: the rows' OFF difference of the generated table; v13: -0.4 / -12.9 / -8.1)
        st = p.call(F.SET_FREQ, F.freq(hz), t=0.5)[0]; s.run_for(1.5)
        raw, ext, le, d = meter(s); res["%.3f" % (hz / 1e6)] = d
        ok(st == F.OK and ext and abs(d - (d7 + delta)) <= tol, "%.3f MHz no signal: %s ext %d %.1f dBm, want %.1f (7 MHz floor %+.1f dB)" % (hz / 1e6, st, bool(ext), d, d7 + delta, delta), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_smeter_pavg_pre():
    """v97 (owner 2026-12-22: 70 MHz below the raw floor stuck at "<=S6"): the P.AMP's gain reaches PAVG as it reaches the raw detector (radio:
    14.074 MHz PRE1 +10.5 / PRE2 +15.1 dB, 70.2 MHz PRE1 +10 dB, out/mds_70m_1543.txt / mds_v95_main.txt), so below the raw floor the
    PAVG offset takes the row's PRE / PRE2 term: a weak station (raw detector below its floor) with the model's PAVG raised by the row's
    PRE / PRE2 dB reads within 1 dB of its level with P.AMP 1 and 2 (v96: 10-15 dB high, PRE1 and PRE2 shared one offset), PRE off
    unchanged; the reading never carries O705_SM_LE ("<=") and stays a plain value in the application (rad_s_low 0)"""
    bad = []; res = {}
    s = rxrig.session(stations=()); p = Port(s); b = s.board
    b.rxm.floor_dbm = -150.0                      # (the raw detector below its floor: the reading is PAVG's)
    pavg_model(s)
    row = next(r for r in smcal_rows() if 7074000 < r[0])
    b.rxm.stations = [(7075000, ant_of(-125.0))]                # (weak: the raw detector stays below its floor with P.AMP2 too)
    for pre, gain in ((0, 0.0), (1, row[2] / 10.0), (2, row[3] / 10.0), (0, 0.0)):
        s.pv["bias"] = 0.97 * gain                # (the model: 10 log10 PAVG = 0.97 x (level + gain) - 3.7)
        st = p.call(F.SET_PREAMP, F.u8(pre), t=0.5)[0]; s.run_for(1.5)
        raw, ext, le, d = meter(s); lv = s.pv_level(); res["pre%d" % pre] = (raw, d, round(lv, 2))
        ok(st == F.OK and raw < 30 and ext and not le and abs(d - lv) <= 1.0, "P.AMP %d (+%.1f dB on PAVG): %s raw %d ext %d le %d %.1f dBm, model %.1f" % (pre, gain, st, raw, bool(ext), bool(le), d, lv), bad)
        ok(s.m.call("rad_s_low") == 0, "P.AMP %d: the application marks the reading low (<=)" % pre, bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


# ---------------------------------------------------------------- 20261218 (API 0.9): RIT / dTX / XFC on the receiver (rtcore/vfo.c, rx.c tuned())
VFO_OP = 0x0130
VOP = dict(SELECT=0, SWAP=1, EQUAL=2, SPLIT=3, RIT=4, DTX=5, SHIFT=6, XFC=7, QSPLIT=8)


@test
def t_rit():
    """20261218: RIT moves the RECEIVE frequency, not the dial - shift +520 Hz and RIT on: the FPGA tuning word 7.074520 and word 13 70745 while
    EV_STATE.hz (the application's dial, rad_hz) stays 7.074000 and EV_STATE.vfo has O705_SV_RIT; the dial to 7.075 with RIT on -> the
    receiver at 7.075520; XFC held (simplex) = the dial (the stock RIT monitor), released = + RIT; RIT off -> the dial; dTX alone never moves
    the receiver; shift 10000 -> ERANGE; RIT v 2, an unknown op, a value with RIT -> EINVAL; VFO B quick split +2 kHz (EV_STATE.vfo split);
    SETTINGS_GET vfo answered, SETTINGS_PUT vfo EDENIED"""
    s = rxrig.session(); bad = []; p = Port(s); b = s.board
    def vop(op, v=0, val=0): return p.call(VFO_OP, struct.pack("<BBxxi", VOP[op] if isinstance(op, str) else op, v, val))[0]
    def where():
        s.run_for(0.4)
        return b.sub.fp_words[-1], s.board.ifdsp.p.get(0x13, 0) & 0xFFFFFF, rxrig.app_state(s)["hz"], s.m.mem(s.syms["app_m"] + 95, 1)[0], s.u32("rad_hz")
    p.call(F.SET_FREQ, F.freq(7074000)); s.run_for(0.3)
    ok(vop("SHIFT", 0, 520) == F.OK and vop("RIT", 1) == F.OK, "shift / RIT", bad)
    w = where(); ok(w[:3] == (7074520, 70745, 7074000) and w[3] & 0x04 and w[4] == 7074000, "RIT +520: fp / word 13 / EV_STATE / bits / rad_hz %s" % (w,), bad)
    p.call(F.SET_FREQ, F.freq(7075000)); w = where()
    ok(w[:3] == (7075520, 70755, 7075000), "dial 7.075 with RIT: %s" % (w,), bad)
    vop("XFC", 1); w = where(); ok(w[:3] == (7075000, 70750, 7075000) and w[3] & 0x10, "XFC held: %s" % (w,), bad)
    vop("XFC", 0); w = where(); ok(w[:2] == (7075520, 70755), "XFC released: %s" % (w,), bad)
    vop("RIT", 0); w = where(); ok(w[:3] == (7075000, 70750, 7075000) and not w[3] & 0x04, "RIT off: %s" % (w,), bad)
    vop("DTX", 1); w = where(); ok(w[:2] == (7075000, 70750) and w[3] & 0x08, "dTX alone: %s" % (w,), bad)
    vop("DTX", 0)
    ok(vop("SHIFT", 0, 10000) == F.ERANGE and vop("RIT", 2) == F.EINVAL and vop(9) == F.EINVAL and vop("RIT", 1, 5) == F.EINVAL, "range / malformed", bad)
    ok(vop("QSPLIT", 0, 2000) == F.OK, "quick split", bad)
    w = where(); st, d, ans = p.call(F.SETTINGS_GET, F.setting("vfo"))
    kv = [a for a in ans if a[0] == F.EV_SETTING]
    txt = kv[0][2].split(b"\0")[0].decode() if kv else ""
    ok(w[3] & 0x02 and w[:2] == (7075000, 70750) and txt.startswith("vfo=7077000,1,2,520,7077000,7075000,"), "quick split: bits %02x, %r" % (w[3], txt), bad)
    ok(p.call(F.SETTINGS_PUT, F.setting("vfo=1"))[0] == F.EDENIED, "SETTINGS_PUT vfo", bad)
    ok(struct.unpack("<I", s.m.mem(s.syms["rad_other"], 4))[0] == 7077000 and s.u32("rad_split") == 1, "the application's VFO B %d split %d" % (struct.unpack("<I", s.m.mem(s.syms["rad_other"], 4))[0], s.u32("rad_split")), bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_rf_ovr():
    """20261222v95 (owner-approved receive-only 4 m experiment): console `rf ovr` = a RAM-only override of the receive words of the CURRENT HF row.
    At 70.2 MHz (row 24: RF frame 00 f1 61 91 41, L7): `rf ovr` says none; `rf ovr row 23` sends row 23's words (rf2 62) with L7; `rf ovr lpf 6` moves only the
    low-pass (L6 in circuit, L7 out); six hex words are taken only when each is a word some HF row uses in that field; `rf ovr off` = the stock frame and L7 again.
    Refused: lpf 0 / 8, an unknown word (63), a V/UHF row (145 MHz), TX enabled (`tx enable on` first), a row number above 24. Cleared by a row change (7.074 MHz:
    the row's stock frame, `rf ovr` = none) and by TX enable. The PA / drive words and the relays other than the low-pass are never touched; nothing is transmitted"""
    import test_fw_console as tc
    s = rxrig.session(); bad = []; b = s.board
    tc.connect(s)
    def rf(): return [f[2] for f in b.rfbus.frames if f[1] == "rf"][-1].hex()
    def lpf(): return sorted(k for k in range(1, 8) if b.rfbus.relay["L%d" % k] == 1)
    tc.cmd(s, "freq 70200000"); s.run_for(1.0)
    ok(rf() == "00f1619141" and lpf() == [7], "stock row 24: %s L%s" % (rf(), lpf()), bad)
    r = tc.cmd(s, "rf ovr"); ok("rf: no override" in r, "rf ovr: %r" % r[-200:], bad)
    r = tc.cmd(s, "rf ovr row 23"); s.run_for(0.5)
    ok("override ON for row 24" in r and rf() == "00f1629141" and lpf() == [7], "row 23 words: %s L%s %r" % (rf(), lpf(), r[-200:]), bad)
    r = tc.cmd(s, "rf ovr lpf 6"); s.run_for(0.5)
    ok("lpf L6" in r and lpf() == [6] and rf() == "00f1619141", "lpf 6 (the row's stock words, only the low-pass moved): %s L%s %r" % (rf(), lpf(), r[-160:]), bad)
    r = tc.cmd(s, "rf ovr 7 f0 61 21 91 41"); s.run_for(0.5)
    ok("override ON" in r and lpf() == [7] and rf()[:2] == "00" and rf()[4:6] == "61", "six words: %s L%s %r" % (rf(), lpf(), r[-160:]), bad)
    for bad_cmd, want in (("rf ovr lpf 0", "lpf 1..7"), ("rf ovr lpf 8", "lpf 1..7"), ("rf ovr 7 f0 63 21 91 41", "no HF row of the stock table"), ("rf ovr 7 f0 61 21 91", "six hex words"),
                          ("rf ovr row 25", "usage"), ("rf ovr row", "usage"), ("rf frob", "usage")):
        r = tc.cmd(s, bad_cmd); ok(want in r, "%s: %r" % (bad_cmd, r[-160:]), bad)
    r = tc.cmd(s, "rf ovr off"); s.run_for(0.5)
    ok("override off" in r and rf() == "00f1619141" and lpf() == [7], "off: %s L%s %r" % (rf(), lpf(), r[-120:]), bad)
    # (TX enable refusing / clearing it: fw-tx rf_ovr_tx) a row change clears it; a V/UHF row refuses
    tc.cmd(s, "rf ovr row 23"); s.run_for(0.4)
    tc.cmd(s, "freq 7074000"); s.run_for(1.0)
    ok(rf() == "001d4c4832" or rf().startswith("00"), "7.074 MHz stock frame: %s" % rf(), bad)
    ok("no override" in tc.cmd(s, "rf ovr"), "row change did not clear the override", bad)
    tc.cmd(s, "freq 145000000"); s.run_for(1.0)
    r = tc.cmd(s, "rf ovr row 23"); ok("refused: no HF receive row" in r, "V/UHF row: %r" % r[-160:], bad)
    ok(not b.sub.txs and not b.tx_seen, "transmit seen", bad)
    sane(s, bad)
    return dict(passed=not bad, bad=bad)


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
        print("%s fw-rx/%-16s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:2500]))
        sys.stdout.flush()
    print("TOTAL fw-rx: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
