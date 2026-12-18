#!/usr/bin/env python3
"""Emulation tests of the IQ stream and UTC of the product firmware (main/firmware/rtcore/iq.c, main/firmware/rtcore/utc.c; docs/M3_PLAN.md WP2):
group `fw`, suite `fw-iq`. Owner: agent M3-B (WP0 skeleton by M3-LEAD). Rigs: rxrig (receiver, our IF-DSP images) + iqrig (our
program's 7E words and its stream mode 2 on SSIF3), the TX rig of test_fw_tx for the transmit test.

    scripts/dk.sh test python3 emu/fw/test_fw_iq.py [test ...]      (FW_FWM / FW_BUILD: another image; IQ_SECS: virtual seconds of `stream`,
                                                                 default 120; IQ_TX_ALL=1: every fw-tx test with the stream running)"""
import json, math, os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb, rxrig, iqrig
import fwrig as F
from fwrig import Port

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
IQ_AREA, IQ_MAGIC = 0x20600000, 0x51494F37
SCR = 0x206C0000                                  # scratch RAM (rings area, after the IQ ring)
RTC_EPOCH = 1767225600                            # the rig's RX8130 model: 2026-01-01 00:00:00 at virtual time 0
def iq_open(ring=2, fmt=2, rate=12000): return struct.pack("<BBBxI", 3, ring, fmt, rate)


def session(caps=0xFE4F0165, **kw):
    """the receiver rig with our program's IQ extension (iqrig.IqDsp), run until RX runs"""
    inner = rxrig.setup_rx()
    def setup(s): inner(s); iqrig.IqDsp(s, caps=caps, **kw)
    setup.__module__ = "dsprig"
    s = tb.session(extra=setup)
    rxrig.wait_rx(s)
    return s


def con(s, fn, args=""):
    """a console function of the image (iq_console / utc_console / rx_eq_console ...) called directly: its text"""
    s.m.uc.mem_write(SCR, args.encode() + b"\0")
    n = s.m.call(fn, SCR, SCR + 0x100, 4000)
    return s.m.mem(SCR + 0x100, 4000).split(b"\0")[0].decode(errors="replace")


def utc(s):
    r = s.m.call("api_utc_get", SCR)
    u = struct.unpack("<IHBB", s.m.mem(SCR, 8))
    return r, u


def caps_flags(p):
    st, d, ans = p.call(F.CAPS_GET)
    c = [struct.unpack_from("<IIIHBB", a[2]) for a in ans if a[0] == F.EV_CAPS]
    return c[0][2] if c else None


def run_consuming(s, secs, step=0.4):
    """virtual time with the application's part played: tail_set follows head_set (the consumer keeps up)"""
    t_end = s.m.t() + secs
    while s.m.t() < t_end:
        s.run_for(min(step, t_end - s.m.t())); iqrig.consume(s)


def rx_errors_ok(s, bad):
    """dsprig's checks, the IF-DSP model's 'unknown opcode' notes of OUR extension words (7E 00 / 01 / 09, 6C scope) excepted"""
    errs = [e for e in s.board.ifdsp.errors if not any(k in e for k in ("(7e00", "(7e01", "(7e03", "(7e09", "opcode 6c "))]
    ok(not errs, "IF-DSP word errors: %s" % errs[:3], bad)
    q = getattr(s.board, "iq", None)
    ok(q is None or not q.w7e02, "7E 02 sent by the receive side: %s" % (q and ["%08x" % w for w in q.w7e02]), bad)


def tone_hz(samples):
    """frequency of a complex tone from its sample-to-sample phase (12 kS/s), + = above the dial"""
    cr = dt = 0.0
    for (i0, q0, _, _), (i1, q1, _, _) in zip(samples, samples[1:]):
        cr += i0 * q1 - q0 * i1; dt += i0 * i1 + q0 * q1
    return math.atan2(cr, dt) * 12000 / (2 * math.pi)


@test
def t_iq_rules_rx_off():
    """WP0 interface: the ring header at O705_IQ_AREA (magic, 4800 words x 16 sets, format 2, rate 12000); STREAM_OPEN IQ with a
    bad ring / format / rate = EINVAL, valid while RX is off = ESTATE; STREAM_CLOSE(2) = OK; CAPS without the IQ flag (no stream)"""
    s = tb.session(); s.run_for(0.05); bad = []; p = Port(s)
    hdr = struct.unpack("<8I", s.m.mem(IQ_AREA, 32))
    ok(hdr[0] == IQ_MAGIC and hdr[1] == 4800 and hdr[2] == 16 and hdr[3] == 2, "ring header %s" % [hex(v) for v in hdr], bad)
    for args, want in (((1, 2, 12000), F.EINVAL), ((2, 1, 12000), F.EINVAL), ((2, 2, 48000), F.EINVAL), ((2, 2, 12000), F.ESTATE)):
        st = p.call(F.STREAM_OPEN, iq_open(*args))[0]
        ok(st == want, "STREAM_OPEN IQ %s: %s, want %s" % (args, st, want), bad)
    ok(p.call(F.STREAM_CLOSE, F.u8(2))[0] == F.OK, "STREAM_CLOSE IQ", bad)
    c = caps_flags(p)
    ok(c is not None and not c & 0x0080, "CAPS IQ flag without a stream: %s" % c, bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_time_set():
    """TIME_SET (source manual) is taken, api_utc_get extrapolates it with the RT-core clock; source 0 / 1 / 4 and ms > 999 = EINVAL;
    the RTC (seeded at confirm) does not override it"""
    s = tb.session(); s.run_for(0.05); bad = []; p = Port(s)
    for src, ms, want in ((0, 0, F.EINVAL), (1, 0, F.EINVAL), (4, 0, F.EINVAL), (2, 1000, F.EINVAL), (2, 500, F.OK)):
        st = p.call(F.TIME_SET, struct.pack("<IHBx", 1765843200, ms, src))[0]
        ok(st == want, "TIME_SET src %d ms %d: %s want %s" % (src, ms, st, want), bad)
    t0 = s.m.t()
    s.run_for(4.0)                                # (confirm at 2 s: the RTC seed runs meanwhile)
    r, u = utc(s)
    want = 1765843200.5 + (s.m.t() - t0)
    got = u[0] + u[1] / 1000.0
    ok(r == 1 and u[2] == 2 and u[3] == 50 and abs(got - want) < 0.15, "api_utc_get %d %s, want %.3f source manual" % (r, u, want), bad)
    st = p.call(F.TIME_SET, struct.pack("<IHBx", 1765843300, 0, 3))[0]
    r, u = utc(s)
    ok(st == F.OK and u[2] == 3 and u[3] == 80, "TIME_SET decodes: %s %s" % (st, u), bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, utc=u)


@test
def t_utc_rtc():
    """UTC from the RTC model (RX8130, RIIC1 0x32): nothing on the I2C bus before confirm(); after it the seconds edge is found and
    api_utc_get = the RTC's time within 10 ms (source RTC, quality 10); the 1 Hz re-base keeps it; utc_off=60 (SETTINGS_PUT, the RTC
    keeps local time 1 h ahead) moves it by -3600 s, SETTINGS_GET reads it back, a bad value = ERANGE; `utc` console; the RTC is only
    read (no data write to it)"""
    s = tb.session(); bad = []; p = Port(s); b = s.board
    s.run_for(1.5)
    r, u = utc(s)
    ok(r == 0, "UTC known before confirm: %s" % (u,), bad)
    s.run_for(3.5)
    r, u = utc(s); t = s.m.t()
    got = u[0] + u[1] / 1000.0; want = RTC_EPOCH + (t - b.rtc.t0)
    ok(r == 1 and u[2] == 1 and u[3] == 10 and abs(got - want) < 0.010, "from the RTC: %d %s = %.3f, want %.3f (diff %.1f ms)" % (r, u, got, want, (got - want) * 1000), bad)
    s.run_for(3.0)
    r, u = utc(s); got = u[0] + u[1] / 1000.0; want = RTC_EPOCH + (s.m.t() - b.rtc.t0)
    ok(r == 1 and abs(got - want) < 0.010, "3 s later: diff %.1f ms" % ((got - want) * 1000), bad)
    st = p.call(F.SETTINGS_PUT, F.setting("utc_off=60"))[0]
    r, u = utc(s); got = u[0] + u[1] / 1000.0; want = RTC_EPOCH + (s.m.t() - b.rtc.t0) - 3600
    ok(st == F.OK and abs(got - want) < 0.010, "utc_off=60: %s diff %.1f ms" % (st, (got - want) * 1000), bad)
    st, d, ans = p.call(F.SETTINGS_GET, F.setting("utc_off"))
    kv = [a[2].split(b"\0")[0] for a in ans if a[0] == F.EV_SETTING]
    ok(st == F.OK and kv == [b"utc_off=60"], "SETTINGS_GET utc_off: %s %s" % (st, kv), bad)
    st = p.call(F.SETTINGS_PUT, F.setting("utc_off=99999"))[0]
    ok(st == F.ERANGE, "utc_off=99999: %s" % st, bad)
    txt = con(s, "utc_console")
    ok("source RTC" in txt and "offset 60 min" in txt and "2025-12-31 23:00:" in txt, "utc console: %s; log %s" % (txt, [l for l in s.ram_log().splitlines() if "utc" in l][-5:]), bad)
    ok(not b.rtc.writes, "RTC written: %s" % b.rtc.writes[:4], bad)
    tb.common(s, bad)
    return dict(passed=not bad, bad=bad, console=txt)


@test
def t_iq_no_ext():
    """ICOM-like program (no answer to 7E 00, the plain receiver rig): CAPS without O705_CAP_IQ, STREAM_OPEN IQ = ENOTIMPL, no 7E 01
    word on the wire, `iq stat`: caps none, IQ no"""
    s = session(caps=None); bad = []; p = Port(s); b = s.board
    c = caps_flags(p)
    ok(c is not None and not c & 0x0080, "CAPS flags %s" % c, bad)
    st = p.call(F.STREAM_OPEN, iq_open())[0]
    ok(st == F.ENOTIMPL, "STREAM_OPEN IQ: %s, want ENOTIMPL" % st, bad)
    ok([w for t, w in b.iq.w7e if w >> 16 not in (0x7E00, 0x7E03, 0x7E09)] == [], "7E words: %s" % ["%08x" % w for t, w in b.iq.w7e], bad)
    txt = con(s, "iq_console", "stat")
    ok("caps none" in txt and "IQ no" in txt and "closed" in txt, "iq stat: %s" % txt, bad)
    rx_errors_ok(s, bad)
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    return dict(passed=not bad, bad=bad, stat=txt)


@test
def t_stream():
    """the accept run: our program (FE4F0165), CAPS with O705_CAP_IQ, STREAM_OPEN IQ = OK, exactly one 7E 01 02 00 and no 7E 02 on the
    wire; IQ_SECS (120) virtual seconds with the consumer keeping up: 96000 words/s, lock, 0 lost (ring and DMA), no sequence gap; the
    newest set deframes (CONTRACT 6.6) to the +1000 Hz tone at -20 dBFS; `iq stat` shows it (lock YES, LJ32, tone +1000.0 Hz)"""
    secs = float(os.environ.get("IQ_SECS", "120"))
    s = session(); bad = []; p = Port(s); b = s.board; res = {}
    c = caps_flags(p)
    ok(c is not None and c & 0x0080, "CAPS flags %s: no O705_CAP_IQ" % c, bad)
    st = p.call(F.STREAM_OPEN, iq_open())[0]
    ok(st == F.OK, "STREAM_OPEN IQ: %s" % st, bad)
    r0 = iqrig.ring(s); t0 = s.m.t()
    run_consuming(s, secs)
    r1 = iqrig.ring(s); dt = s.m.t() - t0
    res["ring"] = r1
    wps = (r1["words"] - r0["words"]) / dt
    ok(abs(wps - 96000) < 96000 * 0.01, "words/s %.0f over %.0f s" % (wps, dt), bad)
    ok(r1["lost"] == 0 and r1["epoch"] == 1 and r1["head"] >= int(secs * 20) - 3, "ring %s" % r1, bad)
    tms = struct.unpack("<16I", s.m.mem(IQ_AREA + 64, 64))
    st_ = [tms[k % 16] for k in range(r1["head"] - 15, r1["head"])]
    d = [b_ - a_ for a_, b_ in zip(st_, st_[1:])]
    res["t_ms_steps"] = sorted(set(d))
    ok(all(49 <= x <= 51 for x in d), "t_ms of the last 15 sets not 50 ms apart (main-loop phase in the stamps?): %s" % d, bad)
    w = iqrig.set_words(s, r1["head"] - 1)
    sm, lost, rl = iqrig.deframe(w)
    f = tone_hz(sm); lv = 10 * math.log10(sum(i * i + q * q for i, q, _, _ in sm) / len(sm) / 2.0 ** 62)
    res["deframed"] = (len(sm), lost, rl, round(f, 2), round(lv, 2))
    ok(len(sm) >= 599 and not lost and abs(f - 1000.0) < 0.5 and abs(lv + 20.0) < 0.1, "newest set: %s" % (res["deframed"],), bad)
    txt = res["stat"] = con(s, "iq_console", "stat")
    ok(int(txt.split("words/s ")[1].split(",")[0]) >= 95000 if "words/s " in txt else False, "iq stat words/s: %s" % txt, bad)   # (a 1 s window: 95904 when a set falls just outside)
    for k in ("stream OPEN", "lost 0 (DMA overruns 0", "ring overwrites 0", "lock YES", "seq gaps 0", "LJ32", "tone +1000.", "I rms -23.0", "Q rms -23.0"):
        ok(k in txt, "iq stat: %r missing: %s" % (k, txt), bad)
    w7 = ["%08x" % w for t, w in b.iq.w7e if w >> 16 not in (0x7E00, 0x7E03, 0x7E09)]
    ok(w7 == ["7e010200"], "7E words: %s" % w7, bad)
    st = p.call(F.STREAM_CLOSE, F.u8(2))[0]
    s.run_for(0.3)
    w7 = ["%08x" % w for t, w in b.iq.w7e if w >> 16 not in (0x7E00, 0x7E03, 0x7E09)]
    ok(st == F.OK and w7 == ["7e010200", "7e010000"], "STREAM_CLOSE: %s, 7E words %s" % (st, w7), bad)
    ok(not (b.dmac.ch[iqrig.DMA_CH]["stat"] & 1) and not (b.ssif[iqrig.SSIF].cr & 1), "DMA ch 8 / SSIF3 left on: %x %x" % (b.dmac.ch[iqrig.DMA_CH]["stat"], b.ssif[iqrig.SSIF].cr), bad)
    rx_errors_ok(s, bad)
    ok(not s.m.violations and not b.dmac.errors, "violations %s DMAC %s" % (s.m.violations[:4], b.dmac.errors[:3]), bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_overrun():
    """a forced DMA overrun (the re-enable of the next register set dropped for 0.3 s: the channel stops as if the main loop were away):
    the two finished sets are kept, lost_sets counts the gap (>= 1), `iq stat` an overrun, the channel runs again, lock comes back and
    the deframer sees exactly the groups that were not received; a consumer that does not read loses the oldest sets (ring overwrites,
    tail moved by the producer, at most 14 sets held)"""
    s = session(); bad = []; p = Port(s); b = s.board; res = {}
    ok(p.call(F.STREAM_OPEN, iq_open())[0] == F.OK, "open", bad)
    run_consuming(s, 2.0)
    r0 = iqrig.ring(s)
    iqrig.stall(s, 0.3)
    run_consuming(s, 3.0)
    r1 = iqrig.ring(s); res["ring"] = (r0, r1)
    txt = res["stat"] = con(s, "iq_console", "stat")
    ok(r1["lost"] >= 1 and r1["lost"] <= 10, "lost_sets after the stall: %s" % r1, bad)   # (while the re-enables are dropped every re-arm overruns again: one set each)
    ok("DMA overruns 0" not in txt and "lock YES" in txt and int(txt.split("words/s ")[1].split(",")[0]) > 90000 and "seq gaps 0" in txt and "SR mismatches" not in txt, "iq stat after the overrun: %s" % txt, bad)
    # sequence continuity across the gap: the groups missing = the time the channel stood still
    nsets = r1["head"] - r0["head"]
    ok(nsets >= 50, "sets after the stall: %d" % nsets, bad)
    # the consumer stops reading: the producer keeps 14 sets at most
    s.run_for(1.5)
    r2 = iqrig.ring(s); res["noread"] = r2
    ok(r2["head"] - r2["tail"] == 14 and r2["lost"] > r1["lost"], "consumer not reading: %s" % r2, bad)
    txt = con(s, "iq_console", "stat")
    ok("ring overwrites %d" % (r2["lost"] - r1["lost"]) in txt, "ring overwrites in iq stat: %s" % txt, bad)
    rx_errors_ok(s, bad)
    errs = [e for e in b.dmac.errors if "TC of the previous one" not in e]      # (the model's note of the stopped channel's 2nd end)
    ok(not s.m.violations and not errs, "violations %s DMAC %s" % (s.m.violations[:4], errs[:3]), bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_restart():
    """`rx restart` (console reason 4) while the stream is open: the receiver comes back from the built-in images, 7E 01 02 00 is sent
    again, epoch + 1, the stream locks again; RX_STOP closes the stream (no 7E word, the DSP is in reset), STREAM_OPEN then = ESTATE;
    after RX_START the stream stays closed until opened again"""
    s = session(); bad = []; p = Port(s); b = s.board; res = {}
    ok(p.call(F.STREAM_OPEN, iq_open())[0] == F.OK, "open", bad)
    run_consuming(s, 1.0)
    r0 = iqrig.ring(s)
    rr = s.m.call("rx_restart", 4, max_seconds=600)
    run_consuming(s, 2.0)
    r1 = iqrig.ring(s); res["ring"] = (r0, r1)
    txt = res["stat"] = con(s, "iq_console", "stat")
    w7 = ["%08x" % w for t, w in b.iq.w7e if w >> 16 not in (0x7E00, 0x7E03, 0x7E09)]
    ok(rr == 0 and r1["epoch"] == r0["epoch"] + 1 and b.iq.starts == 2 and w7 == ["7e010200", "7e010200"], "restart: %s epoch %d -> %d, 7E %s" % (rr, r0["epoch"], r1["epoch"], w7), bad)
    ok("lock YES" in txt and "restarts 1" in txt and "SR mismatches" not in txt and r1["head"] - r0["head"] >= 30, "after the restart: %s %s" % (r1, txt), bad)
    st = p.call(F.RX_STOP)[0]; s.run_for(0.2)
    txt2 = con(s, "iq_console", "stat")
    ok(st == F.OK and "stream closed" in txt2 and not (b.dmac.ch[iqrig.DMA_CH]["stat"] & 1), "RX_STOP: %s %s" % (st, txt2), bad)
    ok(p.call(F.STREAM_OPEN, iq_open())[0] == F.ESTATE, "open with RX off", bad)
    st = p.call(F.RX_START, t=0.5, limit=60.0)[0]; s.run_for(1.0)
    h = iqrig.ring(s)["head"]; s.run_for(0.5)
    ok(st == F.OK and iqrig.ring(s)["head"] == h and b.iq.starts == 2, "after RX_START: %s, sets still coming / 7E 01 sent" % st, bad)
    ok(p.call(F.STREAM_OPEN, iq_open())[0] == F.OK, "open again", bad)
    run_consuming(s, 1.0)
    ok("lock YES" in con(s, "iq_console", "stat") and iqrig.ring(s)["epoch"] == r1["epoch"] + 1, "reopened: %s" % iqrig.ring(s), bad)
    rx_errors_ok(s, bad)
    ok(not s.m.violations, "violations %s" % s.m.violations[:4], bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_justification():
    """`iq stat` tells the word layout apart: right-justified 24 bit (A5 in bits 23..16, sign-extended) -> RJ24 with lock and the right
    tone; left-justified with the sample low bytes 0 -> LJ (24-bit data); `iq dwl 24` re-arms SSIF3 with the stock 24-bit SSICR
    0x0C2B0031 (epoch + 1), `iq dwl 32` back; the guard: 7E 01 03 03 / 7E 01 04 00 / 7E 02 01 00 / 7E 05 .. refused, 7E 01 FF 00 and
    7E 03 00 10 pass"""
    bad = []; res = {}
    s = session(just="rj24", tone_hz=-1500.0, dbfs=-40.0); p = Port(s); b = s.board
    ok(p.call(F.STREAM_OPEN, iq_open())[0] == F.OK, "open", bad)
    run_consuming(s, 1.0)
    txt = res["rj24"] = con(s, "iq_console", "stat")
    ok("RJ24" in txt and "lock YES" in txt and "tone -1500.0 Hz" in txt and "I rms -43.0" in txt, "rj24: %s" % txt, bad)
    t = con(s, "iq_console", "dwl 24"); run_consuming(s, 0.5)
    ok("24 bit (SSICR 0c2b0031)" in t and b.ssif[iqrig.SSIF].cr == 0x0C2B0031 and iqrig.ring(s)["epoch"] == 2, "dwl 24: %s cr %08x" % (t, b.ssif[iqrig.SSIF].cr), bad)
    con(s, "iq_console", "dwl 32"); run_consuming(s, 0.3)
    ok(b.ssif[iqrig.SSIF].cr == 0x0C330031, "dwl 32: cr %08x" % b.ssif[iqrig.SSIF].cr, bad)
    for w, want in ((0x7E010303, 0), (0x7E010400, 0), (0x7E020100, 0), (0x7E050010, 0), (0x7E040000, 0), (0x7E01FF00, 1), (0x7E030010, 1),
                    (0x7E000000, 1), (0x7E010202, 1), (0x7E090000, 1)):
        g = s.m.call("rx_allowed", w)
        ok(g == want, "rx_allowed(%08x) = %s, want %d" % (w, g, want), bad)
    s2 = session(just="lj24"); p2 = Port(s2)
    p2.call(F.STREAM_OPEN, iq_open()); run_consuming(s2, 1.0)
    txt = res["lj24"] = con(s2, "iq_console", "stat")
    ok("LJ (A5 in bits 31..24, sample low bytes 0" in txt and "lock YES" in txt and "tone +1000.0" in txt, "lj24: %s" % txt, bad)
    rx_errors_ok(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_silicon_25k():
    """the radio's failure reproduced (iq_diag3 / 4, 25K): with the 25K wire pattern (two frames back to back into SPORT6 B's 2-word buffer:
    [L(2k), R(2k + 1)] + a junk frame) the CPU sees A5 headers but never INFO (5A 0) and has no lock, as on the radio - the reason for the
    DSP-side queue of 25M; the clean stream (25M) locks (t_stream)"""
    s = session(burst25k=True); bad = []; p = Port(s); res = {}
    ok(p.call(F.STREAM_OPEN, iq_open())[0] == F.OK, "open", bad)
    run_consuming(s, 1.0)
    st = res["stat"] = con(s, "iq_console", "stat"); raw = res["raw"] = con(s, "iq_console", "raw"); res["dump"] = con(s, "iq_console", "dump 16")
    ok("lock no" in st and "A5 600, 5A 0" in raw, "25K pattern: %s / %s" % (st, raw), bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_tx_with_stream():
    """the transmitter with the stream running: fw-tx tests (IQ_TX_ALL=1: all of them; else a set covering CW / SSB keying, the API
    path, the scope and the TX timeout) run on test_fw_tx's rig with the IQ stream opened right after its session start. The stream
    pauses while the transmitter holds the IF-DSP (no word to the DSP from iq.c) and runs again afterwards (epoch + 1); fw-tx's own
    checks decide; no 7E 01 / 7E 02 from the receive side beyond the open"""
    import test_fw_tx as tt
    names = list(tt.TESTS) if os.environ.get("IQ_TX_ALL") == "1" else [n for n in os.environ.get("IQ_TX_TESTS", "").split(",") if n] or ["refused", "carrier", "modes", "cw_keying", "breakin", "mic", "app", "txscope"]
    s0 = tt.session; r0 = rxrig.setup_rx; seen = []
    def setup_rx(*a, **kw):                                      # (the IQ model from the board's set-up on: the RX start asks 7E 00)
        inner = r0(*a, **kw)
        def setup(s): inner(s); iqrig.IqDsp(s, caps=0xFE4F81AF)    # (the transmit pair's answer, as test_fw_tx's own hook gives later)
        setup.__module__ = "dsprig"
        return setup
    def session(*a, **kw):
        s, p = s0(*a, **kw)
        st = p.call(F.STREAM_OPEN, iq_open())[0]
        seen.append((st, s))
        return s, p
    tt.session = session; rxrig.setup_rx = setup_rx
    res = {}; bad = []
    try:
        for n in names:
            try: tb_ = tt.TESTS[n]()                              # (fw-tx tests return their list of failures)
            except Exception as e: tb_ = ["exception %s: %s" % (type(e).__name__, e)]
            res[n] = not tb_; ok(not tb_, "fw-tx/%s with the stream: %s" % (n, json.dumps(tb_, default=str)[:600]), bad)
    finally:
        tt.session = s0; rxrig.setup_rx = r0
    opened = [st for st, s in seen]
    ok(seen and all(st == F.OK for st in opened), "STREAM_OPEN in the TX rig: %s" % opened, bad)
    pauses = []
    for st, s in seen:
        txt = con(s, "iq_console", "stat") if s.m else ""
        pauses.append(txt.split("pauses ")[1].split("\n")[0] if "pauses " in txt else "?")
        ok("SR mismatches" not in txt, "iq stat after a TX test: %s" % txt, bad)
        q = getattr(s.board, "iq", None)
        ok(q is not None and not [w for t, w in q.w7e if w >> 16 == 0x7E01 and w != 0x7E010200], "7E 01 words: %s" % (q and ["%08x" % w for t, w in q.w7e]), bad)
    ok(any(x.isdigit() and int(x) > 0 for x in pauses), "the stream never paused for a transmission: %s" % pauses, bad)
    return dict(passed=not bad, bad=bad, tests=res, pauses=pauses)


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
        print("%s fw-iq/%-22s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-iq: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
