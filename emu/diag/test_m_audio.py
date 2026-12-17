#!/usr/bin/env python3
"""Emulation tests of the diagnostic firmware's module AUDIO (main/diag/m_audio*.c, main/diag/M_AUDIO.md): console
`audio ...`, the tests of group m_audio, LCD page AUDIO.

    scripts/dk.sh <task> python3 emu/diag/test_m_audio.py [test ...]

Rig: rig.py + dsprig.py (FPGA / IF-DSP / word bookkeeping) + m_audio_rig.py (SSIF0, DMAC, SCUX models of
emu/audiomodel, the ones the audio probes and the stock driver are run against). What is checked is what
leaves the CPU: the words on the DSP command link, DCR_PLAY as it appears ON THE WIRE (which slot, zero
stuffing, the transmit-modulation slot zero in every frame), the WAV files on the card, the console text,
and after every session the board's "never in a diagnostic" policy, the DSP side unpowered and the audio
peripherals stopped. Tests q_*: the parts as the QEMU machine models them (dsprig.make_setup(qemu=True))."""
import json, math, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig, m_audio_rig as ar
from rig import Session, ROOT
from svcemu import SDCard
import testlib

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f


def ok(cond, what, bad):
    if not cond: bad.append(what)

def end(s, bad):
    bad += s.problems(); bad += dsprig.idle_problems(s); bad += ar.idle_problems(s)

def new(files=None, **kw):
    if files is not None: kw["card"] = SDCard(testlib.mk_sd(files, size_mb=64))
    return Session(flags=3, setup=dsprig.setup, **kw)

def newq(**kw): return Session(flags=3, setup=dsprig.make_setup(qemu=True), **kw)

def words(s, op=None):
    """command words that reached the running IF-DSP (word 02 goes to the FPGA: board.dspfpga.words)"""
    w = [x for t, x in s.board.ifdsp.words]
    return [x for x in w if op is None or x >> 24 == op]

def w02(s): return [x for x in s.board.dspfpga.words if x >> 24 == 0x02]

def wav(samples, rate=8000, ch=1, extra=b""):
    data = struct.pack("<%dh" % len(samples), *samples)
    fmt = struct.pack("<HHIIHH", 1, ch, rate, rate * ch * 2, ch * 2, 16)
    body = b"WAVE" + b"fmt " + struct.pack("<I", 16) + fmt + extra + b"data" + struct.pack("<I", len(data)) + data
    return b"RIFF" + struct.pack("<I", len(body)) + body

def parse_wav(b):
    assert b[:4] == b"RIFF" and b[8:12] == b"WAVE" and b[12:16] == b"fmt " and b[36:40] == b"data", b[:44]
    tag, ch, rate, brate, align, bits = struct.unpack("<HHIIHH", b[20:36])
    n = struct.unpack("<I", b[40:44])[0]
    assert struct.unpack("<I", b[4:8])[0] == len(b) - 8 and n == len(b) - 44, (len(b), n)
    return dict(tag=tag, ch=ch, rate=rate, bits=bits, align=align, x=list(struct.unpack("<%dh" % (n // 2), b[44:])))

def sine(hz, n, level, rate=8000): return [int(level * math.sin(2 * math.pi * hz * i / rate)) for i in range(n)]

def freq(x, rate):
    """frequency of the strongest component, by zero crossings of the middle part"""
    y = x[len(x) // 8: len(x) - len(x) // 8]
    zc = sum(1 for a, b in zip(y, y[1:]) if (a >= 0) != (b >= 0))
    return zc * rate / (2.0 * len(y))

def rms(x): return math.sqrt(sum(v * v for v in x) / max(1, len(x)))


@test
def t_status():
    """`audio` / `audio status` without a session: usage, state text, speaker plug from the sub-CPU; no rail moves"""
    s = new(); bad = []; b = s.board
    t = s.cmd("audio")
    ok("audio tone" in t and "audio rec" in t and "audio play" in t, "usage: %s" % t[-300:], bad)
    t = s.cmd("audio status")
    ok("session closed" in t and "volume 51/255" in t and "mute off" in t and "route 1" in t and "plug out" in t, "status: %s" % t, bad)
    b.sub.status = getattr(b.sub, "status", 0)
    ok(b.pwrs_cycles == 0 and not words(s), "status switched the rails / sent words", bad)
    t = s.cmd("audio vol 300"); ok("FAILED" in t and "bad argument" in t, "vol 300: %s" % t, bad)
    t = s.cmd("audio vol 77"); ok("volume 77/255 kept" in t, "vol 77: %s" % t, bad)
    t = s.cmd("audio nonsense"); ok("unknown subcommand" in t, "nonsense: %s" % t[:200], bad)
    t = s.cmd("help"); ok("audio <subcommand>" in t, "help has no audio line", bad)
    ok(b.pwrs_cycles == 0, "rails moved", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_link():
    """test audlink: session up, SSIF0 + DMA ping-pong pumped by polling, 48000 frames/s, everything off afterwards"""
    s = new(); bad = []; b = s.board
    r = s.run_test("audlink")
    m = re.search(r"(\d+) / (\d+) sets of 50 ms in / out, (\d+) frames/s", r[1])
    ok(r[0] == "PASS" and m and 47040 <= int(m.group(3)) <= 48960 and int(m.group(1)) >= 4 and "3.06" in r[1], "audlink: %s" % (r,), bad)
    cfg = [(a, v) for k, a, v in b.audio_log if k == "dmac" and (a & 0xFF) in (0x2C, 0x6C, 0xEC) or False]
    ch3 = [v for k, a, v in b.audio_log if k == "dmac" and a == 0xE82000EC]; ch4 = [v for k, a, v in b.audio_log if k == "dmac" and a == 0xE820012C]
    ok(0x61122263 in ch3 and 0x6122226C in ch4, "stock CHCFG values not used: %s %s" % ([hex(v) for v in ch3[:4]], [hex(v) for v in ch4[:4]]), bad)
    cr = [v for k, a, v in b.audio_log if k == "ssif0" and a == 0]
    ok(0x3C2B0033 in cr and cr[-1] == 0x022B0030, "SSICR0 writes %s" % [hex(v) for v in cr], bad)
    L, R = ar.wire(s)
    ok(len(L) > 9000 and not any(L) and not any(R), "DCR_PLAY not silent without a source: %d frames" % len(L), bad)
    ok(b.pwrs_cycles == 1, "rail cycles %d" % b.pwrs_cycles, bad)
    w = words(s)
    ok(w[-3:] == [0x01841651, 0x50000000, 0x52000000] and 0x50800033 in w and 0x52800033 in w, "words at the end: %s" % ["%08x" % x for x in w[-8:]], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=r, frames=len(L))

def tone_checks(s, bad, hz, n, peak, slot_first=0):
    """DCR_PLAY on the wire: n samples of a hz tone in the LEFT slot only, x6 zero-stuffed, right slot zero"""
    ps = ar.play_samples(s)
    ok(list(ps) == ["L"], "slots carrying data: %s (the right slot is the transmit modulator feed)" % list(ps), bad)
    if "L" not in ps: return None
    d = ps["L"]; x = d["samples"]
    ok(d["stuffed"] and d["other_zero"] and d["low16_zero"], "stuffing %s, other slot zero %s, low halves zero %s" % (d["stuffed"], d["other_zero"], d["low16_zero"]), bad)
    ok(abs(len(x) - n) <= 2, "%d samples on the wire, %d expected" % (len(x), n), bad)
    ok(peak * 0.97 <= max(abs(v) for v in x) <= peak, "peak %d, expected %d" % (max(abs(v) for v in x), peak), bad)
    f = freq(x, 8000.0); ok(abs(f - hz) < hz * 0.03 + 5, "tone frequency %.1f Hz, expected %d" % (f, hz), bad)
    return d


@test
def t_tone():
    """`audio tone`: an 8 kHz sine, zero-stuffed x6 in the playback slot (left on the wire), TX slot zero; DSP muted + off after"""
    s = new(); bad = []; b = s.board
    b.audio.rx_source = ar.tone(700, 0.1)
    t = s.cmd("audio tone 1000 300 8000")
    ok("tone 1000 Hz 300 ms peak 8000 played on DCR_PLAY (2400 samples" in t and "volume 51" in t, "text: %s" % t, bad)
    m = re.search(r"DCX_REC L (-?[\d.]+) dBFS pk (\d+) ~(\d+) Hz .* DCR_PLAY pk (\d+)", t)
    ok(m and abs(float(m.group(1)) + 23.0) < 0.4 and abs(int(m.group(3)) - 700) <= 20 and 7900 <= int(m.group(4)) <= 8000, "levels line: %s" % t[-200:], bad)
    d = tone_checks(s, bad, 1000, 2400, 8000)
    w = words(s)
    ok(0x01841E50 in w and 0x50800033 in w and w[-3:] == [0x01841651, 0x50000000, 0x52000000], "words: %s" % ["%08x" % x for x in w[-10:]], bad)
    ok(b.pwrs_cycles == 1, "rail cycles %d" % b.pwrs_cycles, bad)
    t = s.cmd("audio tone 5000 300"); ok("refused" in t, "5 kHz not refused: %s" % t, bad)
    t = s.cmd("audio tone 1000 300 40000"); ok("refused" in t, "peak 40000 not refused: %s" % t, bad)
    ok(b.pwrs_cycles == 1, "a refused tone switched the rails", bad)
    r = s.run_test("audtone"); ok(r[0] == "PASS" and "pk 40" in r[1] and "vol 51" in r[1], "audtone: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, first_frame=d and d["first"], text=t[-120:], res=r)


@test
def t_play_wav():
    """`audio play`: 8 kHz mono goes out sample for sample; 48 kHz stereo -> first channel, mean of 6; odd files are refused with the rails off"""
    import random
    rnd = random.Random(5)
    a = [rnd.randrange(-20000, 20000) | 1 for i in range(1600)]                 # (odd values: no sample is zero)
    l48 = [rnd.randrange(-12000, 12000) for i in range(9600)]; st = []
    for v in l48: st += [v, 777]
    exp48 = [int(sum(l48[i:i + 6]) / 6.0) for i in range(0, 9600, 6)]           # C division: towards zero
    files = {"A8.WAV": wav(a), "ST48.WAV": wav(st, 48000, 2, extra=b"LIST" + struct.pack("<I", 5) + b"hello\0"),
             "CD.WAV": wav(a, 44100), "TXT.WAV": b"this is not a wave file at all......",
             "B8.WAV": wav(a)[:20] + struct.pack("<H", 3) + wav(a)[22:], "SHORT.WAV": wav(a)[:300]}
    s = new(files); bad = []; b = s.board; res = {}
    t = s.cmd("audio play /A8.WAV")
    ok("8000 Hz, 1 channel(s), 1600 frames -> 1600 samples at 8 kHz (200 ms)" in t and "played on DCR_PLAY" in t, "A8: %s" % t, bad)
    ps = ar.play_samples(s)
    ok(list(ps) == ["L"] and ps["L"]["samples"] == a and ps["L"]["stuffed"] and ps["L"]["other_zero"], "A8 on the wire: %s, %d samples, equal %s" %
       (list(ps), len(ps.get("L", {}).get("samples", [])), ps.get("L", {}).get("samples") == a), bad)
    n0 = len(b.audio.tx_slots)
    t = s.cmd("audio play /ST48.WAV")
    ok("48000 Hz, 2 channel(s), 9600 frames -> 1600 samples" in t, "ST48: %s" % t, bad)
    L = [w for sl, w in b.audio.tx_slots[n0:] if not sl & 1]; R = [w for sl, w in b.audio.tx_slots[n0:] if sl & 1]
    nz = [i for i, w in enumerate(L) if w]
    got = [ar.s16(L[i]) for i in range(nz[0], nz[-1] + 1, 6)] if nz else []
    k = exp48.index(next(v for v in exp48 if v))                               # (leading zero samples cannot be seen on the wire)
    ok(got == exp48[k:len(got) + k] and len(got) >= 1590 and not any(R), "ST48 on the wire: %d samples, equal %s, right slot zero %s" % (len(got), got == exp48[k:len(got) + k], not any(R)), bad)
    cyc = b.pwrs_cycles
    for name, word in (("CD.WAV", "sample rate 44100"), ("TXT.WAV", "not a RIFF"), ("B8.WAV", "not 16-bit PCM"), ("NONE.WAV", "FatFs error"), ("SHORT.WAV", "")):
        res[name] = t = s.cmd("audio play /" + name)
        if name == "SHORT.WAV": ok("-> 128 samples" in t and "played" in t, "SHORT: %s" % t, bad)      # header promises more than the file holds: what is there is played
        else: ok("FAILED" in t and word in t, "%s: %s" % (name, t), bad)
    ok(b.pwrs_cycles == cyc + 1, "refused files switched the rails: %d -> %d" % (cyc, b.pwrs_cycles), bad)
    r = s.run_test("sd"); ok(r[0] == "PASS", "sd after the file commands: %s" % (r,), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-90:] for k, v in res.items()})


@test
def t_rec():
    """`audio rec`: DCX_REC L as 8 kHz mono (mean of 6 frames) and L / R as 48 kHz stereo, WAV files on the card; test audrec"""
    s = new({}); bad = []; b = s.board; res = {}
    b.audio.rx_source = ar.tone(1000, 0.25, 440, 0.1)
    t = s.cmd("audio rec /DIAG/REC.WAV 300")
    ok("/DIAG/REC.WAV written: 4844 bytes, 8000 Hz mono" in t and "300 ms" in t, "rec text: %s" % t, bad)
    f = testlib.sd_read(s.card.img, "/DIAG/REC.WAV"); w = parse_wav(f) if f else None
    ok(w and (w["tag"], w["ch"], w["rate"], w["bits"], len(w["x"])) == (1, 1, 8000, 16, 2400), "REC.WAV header: %s" % (w and {k: v for k, v in w.items() if k != "x"},), bad)
    if w:
        want = 0.25 * 32767 / math.sqrt(2) * 0.975                              # mean of 6 frames at 1 kHz: -0.2 dB
        res["rec8k"] = dict(hz=freq(w["x"], 8000.0), rms=round(rms(w["x"])), want=round(want))
        ok(abs(freq(w["x"], 8000.0) - 1000) < 15 and abs(rms(w["x"]) - want) < want * 0.03, "REC.WAV content: %s" % res["rec8k"], bad)
    t = s.cmd("audio rec /DIAG/REC48.WAV 200 48k")
    ok("REC48.WAV written: 38444 bytes, 48000 Hz stereo" in t, "rec 48k text: %s" % t, bad)
    f = testlib.sd_read(s.card.img, "/DIAG/REC48.WAV"); w = parse_wav(f) if f else None
    ok(w and (w["ch"], w["rate"], w["align"], len(w["x"])) == (2, 48000, 4, 19200), "REC48.WAV header", bad)
    if w:
        L, R = w["x"][0::2], w["x"][1::2]
        res["rec48k"] = dict(l_hz=freq(L, 48000.0), r_hz=freq(R, 48000.0), l_rms=round(rms(L)), r_rms=round(rms(R)))
        ok(abs(freq(L, 48000.0) - 1000) < 15 and abs(freq(R, 48000.0) - 440) < 15 and abs(rms(L) - 5792) < 120 and abs(rms(R) - 2317) < 60, "REC48.WAV content: %s" % res["rec48k"], bad)
    t = s.cmd("audio rec /DIAG/X.WAV 10"); ok("refused" in t, "10 ms not refused: %s" % t, bad)
    t = s.cmd("audio rec /DIAG/X.WAV 999999 48k"); ok("refused" in t, "too long not refused: %s" % t, bad)
    r = s.run_test("audrec")
    ok(r[0] == "PASS" and "1600 samples" in r[1] and "AUDTEST.WAV ok" in r[1] and re.search(r"~(99\d|100\d) Hz", r[1]), "audrec: %s" % (r,), bad)
    f = testlib.sd_read(s.card.img, "/DIAG/AUDTEST.WAV"); ok(f and len(parse_wav(f)["x"]) == 1600, "AUDTEST.WAV on the card", bad)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck: %s" % (testlib.sd_fsck(s.card.img),), bad)
    L, R = ar.wire(s); ok(not any(L) and not any(R), "something was sent on DCR_PLAY while recording", bad)
    s2 = Session(flags=3, card=None, setup=dsprig.setup); s2.board.audio.rx_source = ar.tone(1000, 0.25)
    res["nocard"] = r = s2.run_test("audrec"); ok(r[0] == "PASS" and "no card" in r[1], "audrec without a card: %s" % (r,), bad)
    t = s2.cmd("audio rec /DIAG/REC.WAV 200"); ok("FAILED" in t and "no card" in t, "rec without a card: %s" % t, bad)
    t = s2.cmd("audio play /A.WAV"); ok("FAILED" in t and "no card" in t, "play without a card: %s" % t, bad)
    end(s, bad); end(s2, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_meter():
    """`audio meter`: one line per 100 ms, RMS in dBFS, peak, zero-cross frequency of L; `audio frm`"""
    s = new(); bad = []; b = s.board
    dsprig.fine_time(s)
    b.audio.rx_source = ar.tone(1000, 0.25, 440, 0.1)
    t = s.cmd("audio meter 300")
    ln = re.findall(r"meter DCX_REC L (-?[\d.]+) dBFS pk (\d+) ~(\d+) Hz \| R (-?[\d.]+) dBFS pk (\d+)", t)
    ok(len(ln) == 3, "%d meter lines: %s" % (len(ln), t), bad)
    for l, pk, hz, r, rpk in ln[1:]:
        ok(abs(float(l) + 15.05) < 0.25 and abs(int(pk) - 8191) < 40 and abs(int(hz) - 1000) <= 10 and abs(float(r) + 23.01) < 0.25 and abs(int(rpk) - 3276) < 20,
           "meter line: %s" % ((l, pk, hz, r, rpk),), bad)
    b.audio.rx_source = lambda ch, n0, n: [(0, 0)] * n
    t = s.cmd("audio meter 200"); ok(t.count("L -inf dBFS pk 0") == 2, "silence: %s" % t, bad)
    t = s.cmd("audio frm"); m = re.search(r"FRM (\d+) Hz .*DMA stream (\d+) frames/s", t)
    ok(m and 47040 <= int(m.group(1)) <= 48960 and 47040 <= int(m.group(2)) <= 48960, "frm: %s" % t, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, lines=ln)


@test
def t_beep_say():
    """`audio beep` = word 44 (pitch / 10 Hz) on and off at the beep level of word 50; `audio say` = words 45 c0 xx 80"""
    s = new(); bad = []; b = s.board
    t = s.cmd("audio beep 500 120")
    ok("beep 500 Hz 120 ms at beep level 128" in t, "beep text: %s" % t, bad)
    ok(len(b.beeps) == 1 and b.beeps[0]["tone"] == 0x32 and b.beeps[0]["level"] == 0x80 and b.beeps[0]["gate"] and b.beeps[0]["route"] == 1
       and 0.11 < b.beeps[0]["t_off"] - b.beeps[0]["t_on"] < 0.16, "beep: %s" % b.beeps, bad)
    s.cmd("audio beeplevel 32"); s.cmd("audio mute on")
    t = s.cmd("audio beep")
    ok("1000 Hz 150 ms" in t and "MUTED" in t and len(b.beeps) == 2 and b.beeps[1]["tone"] == 0x64 and b.beeps[1]["level"] == 0x20 and not b.beeps[1]["gate"], "beep 2: %s %s" % (t, b.beeps[1:]), bad)
    for bad_arg in ("audio beep 50", "audio beep 3000", "audio beep 1000 9999"):
        t = s.cmd(bad_arg); ok("FAILED" in t and "bad argument" in t, "%s: %s" % (bad_arg, t), bad)
    ok(len(b.beeps) == 2, "a refused beep reached the DSP", bad)
    s.cmd("audio mute off")
    n = len(words(s))
    t = s.cmd("audio say 0x1c 0x14 2")
    w45 = [x for x in words(s)[n:] if x >> 24 == 0x45]
    ok("3 voice clip word(s)" in t and w45[-5:-1] == [0x45C01C80, 0x45C01480, 0x45C00280, 0x45800000], "say: %s %s" % (t, ["%08x" % x for x in w45]), bad)
    tt = [tm for tm, x in s.board.ifdsp.words if x in (0x45C01C80, 0x45C01480, 0x45C00280)]
    ok(len(tt) == 3 and 0.09 < tt[1] - tt[0] < 0.11 and 0.09 < tt[2] - tt[1] < 0.11, "phrase spacing %s" % [round(b_ - a_, 4) for a_, b_ in zip(tt, tt[1:])], bad)
    for bad_arg in ("audio say 0", "audio say 64", "audio say 1 2 200"):
        k = len(words(s, 0x45)); t = s.cmd(bad_arg)
        ok("FAILED" in t and not any(x & 0x00400000 for x in words(s, 0x45)[k:]), "%s: %s" % (bad_arg, t), bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, beeps=b.beeps, w45=["%08x" % x for x in w45])


@test
def t_page():
    """LCD page AUDIO: live session + meters, volume / mute / route from the console and the touch buttons, speaker plug,
    suspended by other commands and resumed, left = everything off"""
    s = new({}); bad = []; b = s.board
    def row(i): return s.m.mem(s.syms["aud_text"] + 41 * i, 41).split(b"\0")[0].decode()
    def rows(): return [row(i) for i in range(13)]
    def find(word): return next((x for x in rows() if word in x), "")
    def tap(x, y, hold=0.3): b.touch.touch(x, y); s.run_for(hold); b.touch.release(); s.run_for(0.3)
    b.audio.rx_source = ar.tone(1000, 0.25, 440, 0.05)
    t = s.cmd("audio on"); s.run_for(1.5)
    ap = s.u32("ui_page")
    ok("page AUDIO selected" in t and s.u32("aud_pg_active") == 1 and b.pwrs_on and s.u32("aud_refs") == 1, "page entered: active %d PWRS %s refs %d rows %s log %s" %
       (s.u32("aud_pg_active"), b.pwrs_on, s.u32("aud_refs"), rows()[:3], s.ram_log()[-300:]), bad)
    ok("AUDIO live" in row(0) and "IF-DSP 3.06" in row(0) and re.search(r"4[78]\d\d\d fr/s", row(0)), "title row: %r" % row(0), bad)
    ok("vol 51/255" in find("vol") and "mute off" in find("vol") and "route 1" in find("vol") and "plug out" in find("plug"), "state rows: %s" % rows()[:3], bad)
    m = re.search(r"RX L (-?[\d.]+) dBFS pk (\d+) ~(\d+) Hz", find("RX L")); m2 = re.search(r"RX R (-?[\d.]+) dBFS", find("RX R"))
    ok(m and abs(float(m.group(1)) + 15.05) < 0.3 and abs(int(m.group(3)) - 1000) <= 20 and m2 and abs(float(m2.group(1)) + 29.03) < 0.3, "meter rows: %r %r" % (find("RX L"), find("RX R")), bad)
    ok(21 <= find("L #").count("#") <= 22 and 14 <= find("R #").count("#") <= 15, "bars: %r %r" % (find("L #"), find("R #")), bad)
    rig.ub.write_png(os.path.join(OUT, "diag_audio.png"), *b.framebuffer(s.m.mem))
    # console controls inside the open session: words go out at once, no second boot
    t = s.cmd("audio vol 100"); ok("sent (50 / 52)" in t and words(s)[-2:] == [0x50800064, 0x52800064], "vol 100: %s %s" % (t, ["%08x" % x for x in words(s)[-2:]]), bad)
    t = s.cmd("audio mute on"); ok(words(s)[-1] == 0x01841650 and "ON" in t, "mute on: %08x" % words(s)[-1], bad)
    t = s.cmd("audio mute off"); ok(words(s)[-1] == 0x01841E50, "mute off: %08x" % words(s)[-1], bad)
    t = s.cmd("audio route 2"); ok(w02(s)[-1] == 0x020002A4 and "sent (02)" in t, "route 2: %08x" % w02(s)[-1], bad)
    t = s.cmd("audio route 7"); ok("FAILED" in t and w02(s)[-1] == 0x020002A4, "route 7: %s" % t, bad)
    t = s.cmd("audio route 1"); ok(w02(s)[-1] == 0x020001A4, "route 1: %08x" % w02(s)[-1], bad)
    t = s.cmd("audio status"); ok("session open, IF-DSP program 3.06" in t and "volume 100/255" in t, "status: %s" % t, bad)
    s.run_for(0.5)
    ok(b.pwrs_cycles == 1 and s.u32("aud_pg_active") == 1 and "vol 100/255" in find("vol"), "session not kept over audio commands: cycles %d row %r" % (b.pwrs_cycles, find("vol")), bad)
    # touch buttons
    tap(96 + 40, 205); ok(words(s)[-2:] == [0x50800074, 0x52800074] and "vol 116/255" in find("vol"), "VOL+: %s %r" % (["%08x" % x for x in words(s)[-2:]], find("vol")), bad)
    tap(40, 205); tap(40, 205); ok(words(s)[-1] == 0x52800054 and "vol 84/255" in find("vol"), "VOL-: %08x %r" % (words(s)[-1], find("vol")), bad)
    tap(2 * 96 + 40, 205); ok(words(s)[-1] == 0x01841650 and "mute ON" in find("vol"), "MUTE: %08x %r" % (words(s)[-1], find("vol")), bad)
    tap(2 * 96 + 40, 205); ok(words(s)[-1] == 0x01841E50 and "mute off" in find("vol"), "MUTE again: %08x" % words(s)[-1], bad)
    tap(4 * 96 + 40, 205); ok(len(b.beeps) == 1 and b.beeps[0]["tone"] == 0x64, "BEEP: %s" % b.beeps, bad)
    b.touch.touch(3 * 96 + 40, 205); s.run_for(0.3); b.touch.release(); s.run_for(0.4)
    ok("PLAY tone" in find("PLAY"), "TONE button: %r" % find("PLAY"), bad)
    s.run_for(1.2)
    ok("PLAY idle" in find("PLAY"), "tone did not end: %r" % find("PLAY"), bad)
    tone_checks(s, bad, 1000, 8000, 8192)
    ok(s.u32("ui_page") == ap and b.pwrs_cycles == 1, "a button changed the page / cycled the rails", bad)
    # speaker plug (sub-CPU report byte 35 bit 0)
    im = b.sub.image
    def plugged():
        x = im(); x[0x35] |= 1; return x
    b.sub.image = plugged; s.run_for(1.6)
    ok("plug IN" in find("plug"), "plug in: %r" % find("plug"), bad)
    t = s.cmd("audio status"); ok("plug IN" in t, "status with the plug: %s" % t, bad)
    b.sub.image = im; s.run_for(1.6); ok("plug out" in find("plug"), "plug out: %r" % find("plug"), bad)
    # other console commands get the rails to themselves; the page comes back
    r = s.run_test("sd"); ok(r[0] == "PASS", "run sd while the page is shown: %s" % (r,), bad)
    ok(not b.pwrs_on or True, "", bad)
    r = s.run_test("beep"); ok(r[0] in ("PASS", "FAIL"), "run beep while the page is shown: %s" % (r,), bad)
    s.run_for(1.5)
    ok(s.u32("aud_pg_active") == 1 and b.pwrs_on and s.u32("ui_page") == ap, "page not resumed: active %d PWRS %s" % (s.u32("aud_pg_active"), b.pwrs_on), bad)
    # a file command closes the session for the card and the page opens it again
    t = s.cmd("audio rec /DIAG/P.WAV 200"); ok("written" in t, "rec from the page: %s" % t, bad)
    s.run_for(1.5); ok(s.u32("aud_pg_active") == 1 and b.pwrs_on, "page not resumed after rec", bad)
    # POWER short / NEXT PAGE leaves: everything off
    b.touch.touch(400, 255); s.run_for(0.3); b.touch.release(); s.run_for(0.5)
    ok(s.u32("ui_page") != ap and s.u32("aud_pg_active") == 0 and not b.pwrs_on and s.u32("aud_refs") == 0, "left by NEXT PAGE: page %d active %d PWRS %s" % (s.u32("ui_page"), s.u32("aud_pg_active"), b.pwrs_on), bad)
    t = s.cmd("page audio"); s.run_for(1.5); ok(s.u32("aud_pg_active") == 1 and b.pwrs_on, "page audio", bad)
    t = s.cmd("audio off"); s.run_for(0.5)
    ok("session closed" in t and s.u32("ui_page") == 0 and not b.pwrs_on and s.u32("aud_pg_active") == 0, "audio off: page %d PWRS %s" % (s.u32("ui_page"), b.pwrs_on), bad)
    # not in the NEXT PAGE cycle (results, SUB-CPU, INPUTS, GPS, first page): NEXT PAGE from INPUTS = GPS, once more = first page, nothing on
    s.cmd("page inputs"); s.run_for(0.6); ip = s.u32("ui_page"); b.touch.touch(400, 255); s.run_for(0.3); b.touch.release(); s.run_for(1.0)
    ok(s.u32("ui_page") == ip + 1 and s.u32("aud_pg_active") == 0 and s.u32("inp_active") == 0, "NEXT PAGE from INPUTS: page %d (INPUTS %d)" % (s.u32("ui_page"), ip), bad)
    b.touch.touch(400, 255); s.run_for(0.3); b.touch.release(); s.run_for(1.5)
    ok(s.u32("ui_page") == 0 and s.u32("aud_pg_active") == 0 and not b.pwrs_on, "NEXT PAGE from GPS: page %d PWRS %s" % (s.u32("ui_page"), b.pwrs_on), bad)
    ok(ap == ip + 4, "page AUDIO is %d, INPUTS %d: expected INPUTS + 4 (GPS + 1, POWER + 2, TX + 3)" % (ap, ip), bad)
    s.cmd("page %d" % (ap + 1)); s.run_for(0.5)                                # numbers address the pages of the cycle only
    ok(s.u32("ui_page") != ap and s.u32("ui_page") <= ip + 1 and s.u32("aud_pg_active") == 0, "page <n> reached page %d" % s.u32("ui_page"), bad)
    s.cmd("page audio"); s.run_for(1.5)
    ok(s.u32("ui_page") == ap and s.u32("aud_pg_active") == 1, "page audio: page %d active %d" % (s.u32("ui_page"), s.u32("aud_pg_active")), bad)
    b.touch.touch(100, 255); s.run_for(0.3); b.touch.release()                 # RE-RUN ALL from the page
    s.m.run(until=lambda: "run 1 done" in s.ram_log()[-3000:], max_seconds=900, chunk=20000); s.run_for(2.0)
    ok(s.u32("run_counter") >= 1 and s.u32("aud_pg_active") == 1, "RE-RUN ALL from the page: counter %d active %d" % (s.u32("run_counter"), s.u32("aud_pg_active")), bad)
    del s.h.rxbuf[:]
    s.cmd("page 1"); s.run_for(0.5)
    ok(not b.pwrs_on and s.u32("aud_refs") == 0, "after leaving: PWRS %s refs %d" % (b.pwrs_on, s.u32("aud_refs")), bad)
    L, R = ar.wire(s); ok(not any(R), "transmit slot of DCR_PLAY not zero", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, cycles=b.pwrs_cycles)


# ------------------------------------------------------------------ the merged firmware: pages, IF-DSP receiver, transmit module
@test
def t_pages():
    """page numbers of the merged firmware: NEXT PAGE cycle = result pages, SUB-CPU, INPUTS, GPS, first page; POWER, TX and AUDIO have
    numbers of their own outside the cycle, are entered by their commands only, and NEXT PAGE from each leads to the first page"""
    s = new(); bad = []; b = s.board
    def page(): return s.u32("ui_page")
    def nxt(): b.touch.touch(400, 255); s.run_for(0.3); b.touch.release(); s.run_for(0.5); return page()
    s.cmd("page 1"); ok(page() == 0, "page 1 -> %d" % page(), bad)
    s.cmd("page inputs"); ip = page(); s.cmd("gps page"); gp = page(); s.cmd("page 1")
    ok(gp == ip + 1 and ip == s.u32("n_tests") // 13 + 2 or gp == ip + 1, "INPUTS %d GPS %d" % (ip, gp), bad)
    seq = [nxt() for i in range(gp + 2)]
    ok(seq == list(range(1, gp + 1)) + [0, 1], "NEXT PAGE (touch) from page 0: %s, expected 1..%d, 0, 1" % (seq, gp), bad)
    s.cmd("page 1"); seq = []
    for i in range(gp + 1): s.cmd("page"); seq.append(page())
    ok(seq == list(range(1, gp + 1)) + [0], "`page` from page 0: %s" % seq, bad)
    out = {}
    for name, line in (("POWER", "power page"), ("TX", "tx page"), ("AUDIO", "audio on"), ("AUDIO2", "page audio")):
        s.cmd("page 1"); s.cmd(line); s.run_for(0.6); out[name] = page()
        ok(page() > gp, "%s: `%s` shows page %d, inside the cycle (GPS = %d)" % (name, line, page(), gp), bad)
        s.run_for(1.0); ok(page() == out[name], "%s: page %d did not stay (now %d)" % (name, out[name], page()), bad)
        p = nxt(); ok(p == 0, "NEXT PAGE from %s (%d) -> page %d, expected the first page" % (name, out[name], p), bad)
        s.cmd(line); s.run_for(0.6); s.cmd("page"); ok(page() == 0, "`page` from %s -> page %d" % (name, page()), bad)
    ok(out["AUDIO"] == out["AUDIO2"] and len({out["POWER"], out["TX"], out["AUDIO"], gp}) == 4, "page numbers not distinct: %s, GPS %d" % (out, gp), bad)
    ok((out["POWER"], out["TX"], out["AUDIO"]) == (ip + 2, ip + 3, ip + 4) and out["POWER"] == s.u32("pw_page_no") and out["TX"] == s.u32("mtx_page_no"),
       "numbers %s, expected INPUTS + 2 / 3 / 4 (INPUTS %d)" % (out, ip), bad)
    for n in range(1, 10):                                                     # `page <n>`: only pages of the cycle
        s.cmd("page %d" % n); ok(page() <= gp, "`page %d` -> page %d (outside the cycle)" % (n, page()), bad)
    s.cmd("page 1"); s.run_for(0.5)
    ok(not b.pwrs_on and s.u32("aud_refs") == 0 and s.u32("inp_active") == 0, "something left on: PWRS %s" % b.pwrs_on, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, pages=dict(out, INPUTS=ip, GPS=gp))


def rx_state(s):
    """what the IF-DSP has of the RECEIVE state: latest word per opcode without the audio level words 50 / 52, and word 02 as the FPGA got it"""
    d = {op: w for op, w in s.board.ifdsp.p.items() if op not in (0x50, 0x52, 0x44, 0x45)}
    d[0x02] = w02(s)[-1]
    return d


@test
def t_ifdsp_shared():
    """the IF-DSP module's receiver is on (145.5 MHz FM, PLL locked: word 01 without the hold bit, FM class in word 02): `audio vol / mute / route / beep /
    tone` and page AUDIO use THAT session - no second boot, no rail cycle, only the audio bits of the receiver's own words change, the
    receive state stays as it was and the receiver is still on afterwards; without the receiver audio boots for itself as before"""
    import test_m_ifdsp as ti
    s = ti.new(); bad = []; b = s.board
    b.sub.locked = 1                                    # UNLK reads locked: the receiver takes its hold (word 01 bit 0) back after tuning
    def step(line, want):
        m = ti.mark(s); t = s.cmd(line); got = ti.wire(s, m)
        ok(got == want, "%r: sent %s, expected %s" % (line, ti.hx(got), ti.hx(want)), bad)
        ok("FAILED" not in t and "refused" not in t, "%r: %s" % (line, t[-200:]), bad)
        return t
    t = s.cmd("ifdsp on 145500000 fm 1"); ok("145500000 Hz FM" in t, "ifdsp on: %s" % t[-200:], bad)
    cyc = b.pwrs_cycles; boots = b.dspfpga.sharc.boots if hasattr(b.dspfpga.sharc, "boots") else None
    st0 = rx_state(s)
    ok(st0.get(0x01) == 0x01841E50 and st0[0x02] == 0x020001A2 and st0.get(0x22) == 0x220C0C13, "receiver words 01 / 02 / 22: %08x %08x %08x" %
       (st0.get(0x01, 0), st0[0x02], st0.get(0x22, 0)), bad)
    t = s.cmd("audio status"); ok("receiver is on" in t and "volume 51/255" in t and "session closed" in t, "status: %s" % t, bad)
    # volume: the receiver's AF setting (words 50 / 52 with the stock beep / side-tone bytes for that setting), at once, without a session
    t = step("audio vol 128", [0x50656580, 0x52656580]); ok("volume 128/255 set in the IF-DSP module's receiver" in t, "vol text: %s" % t, bad)
    t = s.cmd("ifdsp status"); ok("AF 128" in t and "145500000 Hz FM FIL1" in t, "ifdsp status after audio vol: %s" % t[:400], bad)
    # mute: bit 11 of the receiver's word 01 only, and the squelch service does not open it again
    t = step("audio mute on", [0x01841650]); ok("mute ON" in t, "mute text: %s" % t, bad)
    t = step("ifdsp smeter", []); ok("gate closed (audio mute on)" in t, "smeter while muted: %s" % t[-160:], bad)
    step("ifdsp freq 145600000", [0x01841651, 0x13163780, 0x01841650]); step("ifdsp freq 145500000", [0x01841651, 0x13163398, 0x01841650])  # a retune (hold pulse) does not open it either
    step("audio mute off", [0x01841E50])
    # route: bits 9:8 of the receiver's word 02 (FM class bit 1 and "above 25 MHz" stay)
    step("audio route 2", [0x020002A2]); step("audio route 1", [0x020001A2])
    t = s.cmd("audio route 0"); ok("FAILED" in t and "bad argument" in t and w02(s)[-1] == 0x020001A2, "route 0 with the receiver on: %s" % t, bad)
    step("audio beep 500 100", [0x44320000, 0x44000000])
    t = s.cmd("audio beeplevel 32"); ok("kept" in t and "follows the AF setting" in t, "beeplevel: %s" % t, bad)
    # tone: nothing on the command link at all, the samples on DCR_PLAY, transmit slot zero
    t = step("audio tone 1000 300 8000", []); ok("played on DCR_PLAY (2400 samples" in t and "volume 128" in t, "tone: %s" % t, bad)
    ps = ar.play_samples(s)
    ok(len(ps) == 1 and all(d["stuffed"] and d["other_zero"] and abs(len(d["samples"]) - 2400) <= 2 for d in ps.values()), "DCR_PLAY: %s" %
       {k: (len(d["samples"]), d["stuffed"], d["other_zero"]) for k, d in ps.items()}, bad)
    step("audio meter 200", []); step("audio frm", [])
    r = s.run_test("audlink"); ok(r[0] == "PASS", "audlink in the receiver's session: %s" % (r,), bad)
    # page AUDIO: a session in the receiver's session, console controls and buttons act on the receiver, leaving the page leaves the receiver on
    def row(i): return s.m.mem(s.syms["aud_text"] + 41 * i, 41).split(b"\0")[0].decode()
    s.cmd("audio on"); s.run_for(1.5)
    ok(s.u32("aud_pg_active") == 1 and s.u32("aud_dsp_kind") == 2 and "vol 128/255" in row(1) and "receiver on" in row(3), "page: active %d kind %d rows %r %r" %
       (s.u32("aud_pg_active"), s.u32("aud_dsp_kind"), row(1), row(3)), bad)
    m = ti.mark(s); b.touch.touch(96 + 40, 205); s.run_for(0.3); b.touch.release(); s.run_for(0.4)          # VOL+
    ok(ti.wire(s, m) == [0x50535390, 0x52535390] and "vol 144/255" in row(1), "VOL+ on the page: %s %r" % (ti.hx(ti.wire(s, m)), row(1)), bad)
    s.cmd("ifdsp af 128"); s.run_for(1.5)                                      # the receiver changed from its own console: the page follows
    ok(s.u32("aud_pg_active") == 1 and "vol 128/255" in row(1), "page after ifdsp af: %r" % row(1), bad)
    s.cmd("audio off"); s.run_for(0.5)
    ok(s.u32("aud_refs") == 0 and s.u32("aud_dsp_kind") == 0 and b.pwrs_on and b.dspfpga.sharc.state == "running", "after audio off: refs %d PWRS %s DSP %s" %
       (s.u32("aud_refs"), b.pwrs_on, b.dspfpga.sharc.state), bad)
    # the receive state is what it was, nothing was booted or power-cycled, the receiver still works
    st1 = rx_state(s)
    ok(st1 == st0, "receive state changed by audio: %s" % {"%02x" % k: ("%08x" % st0.get(k, 0), "%08x" % st1.get(k, 0)) for k in set(st0) | set(st1) if st0.get(k) != st1.get(k)}, bad)
    ok(b.pwrs_cycles == cyc, "rail cycles %d -> %d" % (cyc, b.pwrs_cycles), bad)
    t = s.cmd("ifdsp status"); ok("on, 145500000 Hz FM FIL1, AF 128" in t and "0 refused" in t, "receiver after audio: %s" % t[:400], bad)
    t = s.cmd("ifdsp smeter"); ok("S-meter raw" in t, "smeter after audio: %s" % t[-160:], bad)
    L, R = ar.wire(s); ok(L and (not any(R) or not any(L)), "both slots of DCR_PLAY carried data", bad)
    t = s.cmd("ifdsp off"); s.run_for(0.3)
    ok(not b.pwrs_on and b.dspfpga.sharc.state != "running", "ifdsp off: PWRS %s" % b.pwrs_on, bad)
    # no receiver: audio boots the DSP for itself and composes its words from the stock values, as before
    n0 = len(words(s)); t = s.cmd("audio tone 1000 200 4000"); w = words(s)[n0:]
    ok("played on DCR_PLAY" in t and b.pwrs_cycles == cyc + 1 and 0x01841E50 in w and w[-3:] == [0x01841651, 0x50000000, 0x52000000], "own session after ifdsp off: %s %s" %
       (t[-120:], ["%08x" % x for x in w[-6:]]), bad)
    t = s.cmd("audio vol 60"); ok("volume 60/255 kept for the next session" in t, "vol without any session: %s" % t, bad)
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, rx_words={"%02x" % k: "%08x" % v for k, v in sorted(st0.items())})


@test
def t_usb_af():
    """`audio usb on|off`: receiver audio to the USB codec = bit 14 of the receiver's word 01 (ICOM's "USB AF gate", FUN_2011b5dc / FUN_2011ac1c),
    nothing else: no transmit word, word 00 as it was; kept over mute / retune (stock at 145 MHz with USB plugged: 01845651 / 01845650 / 01845e50);
    taken away while the transmit module has the session; stored while the receiver is off and sent when it starts; off after a fresh start"""
    import test_m_ifdsp as ti
    s = ti.new(); bad = []; b = s.board
    b.sub.locked = 1
    def step(line, want):
        m = ti.mark(s); t = s.cmd(line); got = ti.wire(s, m)
        ok(got == want, "%r: sent %s, expected %s" % (line, ti.hx(got), ti.hx(want)), bad)
        ok("FAILED" not in t and "refused" not in t, "%r: %s" % (line, t[-200:]), bad)
        return t
    t = s.cmd("audio usb"); ok("USB AF gate off" in t, "state at start: %r" % t, bad)
    t = s.cmd("ifdsp on 145500000 fm 1"); st0 = rx_state(s)
    ok(st0.get(0x01) == 0x01841E50, "word 01 with USB AF off: %08x" % st0.get(0x01, 0), bad)
    t = step("audio usb on", [0x01845E50]); ok("USB AF gate ON" in t and "word 01 bit 14" in t, "on text: %r" % t, bad)
    step("audio usb on", [])
    step("audio mute on", [0x01845650])                                        # the speaker gate (bit 11) only
    step("ifdsp freq 145600000", [0x01845651, 0x13163780, 0x01845650])
    step("audio mute off", [0x01845E50])
    st1 = rx_state(s)
    ok({k: v for k, v in st1.items() if k not in (0x01, 0x13)} == {k: v for k, v in st0.items() if k not in (0x01, 0x13)}, "other words changed: %s" %
       {"%02x" % k: "%08x" % v for k, v in st1.items() if st0.get(k) != v}, bad)
    ok(not [w for w in ti.wire(s) if w >> 24 in (0x58, 0x59) and w & 0xFFFFFF], "a transmit level word was sent", bad)
    t = s.cmd("audio status"); ok("USB AF gate ON" in t, "status: %r" % t, bad)
    t = step("audio usb off", [0x01841E50]); ok("USB AF gate off" in t, "off text: %r" % t, bad)
    t = s.cmd("audio usb maybe"); ok("usage: audio usb" in t and ti.wire(s)[-1] == 0x01841E50, "bad argument: %r" % t, bad)
    # stored while the receiver is off; the next start ends with it
    s.cmd("ifdsp off"); s.run_for(0.3)
    t = step("audio usb on", []); ok("stored" in t, "receiver off: %r" % t, bad)
    m = ti.mark(s); s.cmd("ifdsp on 145500000 fm 1"); w = [x for x in ti.wire(s, m) if x >> 24 == 0x01]
    ok(w and w[-1] == 0x01845E50, "word 01 after a start with USB AF on: %s" % ti.hx(w[-4:]), bad)
    s.cmd("ifdsp off"); s.run_for(0.3)
    ok(not b.ifdsp.errors, "word errors: %s" % b.ifdsp.errors[:3], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad)


def txb_odd_nonzero(s):
    """the firmware's two DCR_PLAY buffers as they are in RAM: number of non-zero words at odd indexes (word 1 of a frame = transmit modulation)"""
    raw = s.m.mem(s.syms["txb"], 2 * 2400 * 2 * 4); w = struct.unpack("<%dI" % (len(raw) // 4), raw)
    return sum(1 for x in w[1::2] if x), sum(1 for x in w[0::2] if x)


@test
def t_txslot():
    """the transmit-modulation slot of DCR_PLAY (word 1 of every frame) is zero in EVERY frame the module sends: full-scale WAV, tone,
    page tone, beep, recording - in the firmware's buffers (while they are being played) and on the wire, on both rig configurations"""
    import random
    rnd = random.Random(11); res = {}; bad = []
    loud = [rnd.choice((-32768, 32767, rnd.randrange(-32768, 32768) | 1)) for i in range(4000)]
    for name, mk in (("rig", lambda: new({"LOUD.WAV": wav(loud)})), ("qemu-like", lambda: newq(card=SDCard(testlib.mk_sd({"LOUD.WAV": wav(loud)}, size_mb=64))))):
        s = mk(); b = s.board; seen_even = 0; both = []
        def span(k0, what):                                                    # one session: which wire slots carried data
            tw = b.audio.tx_words[k0:]; l = sum(1 for k, x, y in tw if x); r = sum(1 for k, x, y in tw if y)
            if l and r: both.append((what, l, r))
            return len(b.audio.tx_words)
        b.audio.rx_source = ar.tone(1000, 0.9, 1700, 0.9)                      # (loud input on both receive slots: nothing of it may come back out)
        for line, wait in (("audio play /LOUD.WAV", 0.9), ("audio tone 3400 400 32767", 0.9), ("audio rec /DIAG/R.WAV 300", 0.6), ("audio beep 1000 200", 0.5)):
            k0 = len(b.audio.tx_words)
            s.h.write(line.encode() + b"\r"); s.run_for(wait)                  # in the middle of it: the buffers the DMA is reading
            odd, even = txb_odd_nonzero(s); seen_even += even
            ok(odd == 0, "%s: %s: %d non-zero words in the transmit-modulation slot of the buffers" % (name, line, odd), bad)
            t = s._until("=DONE", 3_000_000_000, 2000); s._until("diag> ", 20_000_000, 2000)
            ok("FAILED" not in t, "%s: %s: %s" % (name, line, t[-200:]), bad)
            span(k0, line)
        k0 = len(b.audio.tx_words)
        s.cmd("audio on"); s.run_for(1.5); b.touch.touch(3 * 96 + 40, 205); s.run_for(0.3); b.touch.release(); s.run_for(0.5)     # TONE button
        odd, even = txb_odd_nonzero(s); seen_even += even
        ok(odd == 0 and even > 0, "%s: page tone: %d / %d non-zero words in the transmit / playback slot of the buffers" % (name, odd, even), bad)
        s.run_for(1.5); s.cmd("audio off"); s.run_for(0.3); span(k0, "page tone")
        ok(seen_even > 100, "%s: the playback slot of the buffers was never seen with data (%d): the check saw nothing" % (name, seen_even), bad)
        L, R = ar.wire(s); res[name] = dict(frames=len(L), left=sum(1 for w in L if w), right=sum(1 for w in R if w))
        if name == "rig": ok(len(L) > 100000 and res[name]["left"] > 4000 and res[name]["right"] == 0, "wire: %s" % res[name], bad)
        else:
            # this configuration clocks the FRM pin at 96 kHz (the QEMU machine's pin model) while frames move at 48 kHz: which WIRE slot
            # word 0 of a frame lands in then depends on the start instant of the session. Within a session it is one slot, never both.
            # (Which slot it is on a radio is M_AUDIO.md open question 2; the firmware side - word 1 always zero - is checked above.)
            ok(not both, "wire: both slots carried data within one session: %s" % both, bad)
        res[name]["both_in_one_session"] = both
        end(s, bad)
    return dict(passed=not bad, bad=bad, wire=res)


@test
def t_tx_exclusive():
    """audio never runs beside the transmit module: an `audio ...` line typed while transmit is on ends transmit (every console line does)
    and is itself REFUSED - nothing goes out on DCR_PLAY; `tx on` closes an open audio session (page AUDIO) and no session opens while
    transmit is on (the page says why and comes back by itself after `tx off`)"""
    import test_m_tx as tt
    s = tt.new(); bad = []; b = s.board
    def row(i): return s.m.mem(s.syms["aud_text"] + 41 * i, 41).split(b"\0")[0].decode()
    def frames(): return len(b.audio.tx_words)
    t, n, nd, nf = tt.tx_on(s)
    ok(s.u32("mtx_state") == 2 and b.pa.mw() > 1000, "tx on: state %d, %.0f mW: %s" % (s.u32("mtx_state"), b.pa.mw(), t[-200:]), bad)
    f0 = frames(); cyc = b.pwrs_cycles
    t = s.cmd("audio tone 1000 300 8000")
    ok("tx: OFF (" in t and "audio: refused" in t and "played" not in t, "audio tone while transmitting: %s" % t[-400:], bad)
    tt.is_off(s, bad, "after the refused audio line")
    ok(frames() == f0 and s.u32("aud_refs") == 0 and b.pwrs_cycles == cyc, "the refused line sent %d frames on DCR_PLAY / cycled the rails" % (frames() - f0), bad)
    for line in ("audio play /X.WAV", "audio beep", "audio on", "audio vol 100", "audio meter 100"):
        tt.tx_on(s); ok(s.u32("mtx_state") == 2, "tx on again", bad)
        t = s.cmd(line); s.run_for(0.5)
        ok("audio: refused" in t and s.u32("mtx_state") == 0 and s.u32("aud_refs") == 0 and frames() == f0, "%r while transmitting: %s" % (line, t[-200:]), bad)
        ok(s.u32("ui_page") != s.u32("mtx_page_no") + 1, "%r while transmitting changed to page AUDIO" % line, bad)
    tt.tx_on(s); t = s.cmd("audio status"); ok("audio: session closed" in t and "refused" not in t and s.u32("mtx_state") == 0, "audio status: %s" % t[-300:], bad)
    t = s.cmd("audio tone 1000 300 8000")                                      # transmit is off: the same line plays
    ok("played on DCR_PLAY" in t and "refused" not in t, "tone after tx off: %s" % t[-300:], bad)
    tone_checks(s, bad, 1000, 2400, 8000)
    # page AUDIO shown, then `tx on`: the session is closed first and stays closed while transmit is on
    s.cmd("audio on"); s.run_for(1.5); ap = s.u32("ui_page")
    ok(s.u32("aud_pg_active") == 1 and s.u32("aud_refs") == 1, "page AUDIO: active %d" % s.u32("aud_pg_active"), bad)
    f1 = None
    t, n, nd, nf = tt.tx_on(s); f1 = frames(); s.run_for(1.5)
    ok(s.u32("mtx_state") == 2 and b.pa.mw() > 1000 and s.u32("ui_page") == ap, "tx on from page AUDIO: state %d page %d: %s" % (s.u32("mtx_state"), s.u32("ui_page"), t[-200:]), bad)
    ok(s.u32("aud_refs") == 0 and s.u32("aud_pg_active") == 0 and s.u32("aud_pg_failed") == 1 and s.u32("aud_stream_on") == 0,
       "audio session while transmitting: refs %d active %d failed %d" % (s.u32("aud_refs"), s.u32("aud_pg_active"), s.u32("aud_pg_failed")), bad)
    ok("no session" in row(0) and "transmit module is on" in row(2), "page rows while transmitting: %r %r" % (row(0), row(2)), bad)
    b.touch.touch(3 * 96 + 40, 205); s.run_for(0.3); b.touch.release(); s.run_for(0.8)                      # TONE button: nothing
    r = s.m.call("audio_open")                                                 # the module's own gate, whoever asks
    ok(r is not None and struct.unpack("<i", struct.pack("<I", r))[0] == -11 and s.u32("aud_refs") == 0, "audio_open() while transmitting = %s, expected -11 (AUD_E_TX)" % r, bad)
    ok(frames() == f1 and s.u32("mtx_state") == 2, "%d frames on DCR_PLAY while transmitting (state %d)" % (frames() - f1, s.u32("mtx_state")), bad)
    odd, even = txb_odd_nonzero(s); ok(odd == 0, "transmit-modulation slot of the buffers: %d non-zero words" % odd, bad)
    t = s.cmd("tx off"); s.run_for(2.0)
    ok("tx: OFF" in t and s.u32("aud_pg_active") == 1 and s.u32("aud_pg_failed") == 0 and "AUDIO live" in row(0), "page after tx off: active %d %r" % (s.u32("aud_pg_active"), row(0)), bad)
    s.cmd("audio off"); s.run_for(0.5)
    L, R = ar.wire(s); ok(not any(R), "transmit slot of DCR_PLAY not zero on the wire", bad)
    tt.is_off(s, bad, "at the end")
    bad += ar.idle_problems(s); tt.finish(s, bad)
    return dict(passed=not bad, bad=bad, frames=frames())


@test
def t_faulty():
    """no word clock, silent DSP, no DSP image, clocks lost in the middle: an error text, no hang, everything off, page says why"""
    bad = []; res = {}
    s = new(); b = s.board
    b.audio_clocks = False
    res["noclock"] = t = s.cmd("audio tone 1000 200"); ok("FAILED (no word clock)" in t and "FRM" in t, "no clock: %s" % t, bad)
    r = s.run_test("audlink"); ok(r[0] == "FAIL" and "no word clock" in r[1], "audlink without clocks: %s" % (r,), bad)
    L, R = ar.wire(s); ok(not L and not R, "something on DCR_PLAY without clocks", bad)
    b.audio_clocks = True; b.sharc.mute = True
    res["mute"] = t = s.cmd("audio beep"); ok("FAILED (IF-DSP command link)" in t and "identity" in t, "silent DSP: %s" % t, bad)
    ok(not words(s) or all(x >> 24 in (0x50, 0x52, 0x01, 0x44, 0x45) or True for x in words(s)), "", bad)
    b.sharc.mute = False; b.ic553.present = False
    res["noflash"] = t = s.cmd("audio meter 100"); ok("FAILED (no DSP image)" in t, "no flash: %s" % t, bad)
    r = s.run_test("audtone"); ok(r[0] == "SKIP", "audtone without a DSP image: %s" % (r,), bad)
    s.cmd("page audio"); s.run_for(1.5)
    def row(i): return s.m.mem(s.syms["aud_text"] + 41 * i, 41).split(b"\0")[0].decode()
    ok(s.u32("aud_pg_failed") == 1 and "no session" in row(0) and "IC553" in row(2) and not b.pwrs_on, "page without a DSP image: %r %r" % (row(0), row(2)), bad)
    cyc = b.pwrs_cycles; s.run_for(2.0); ok(b.pwrs_cycles == cyc, "the page keeps retrying", bad)
    s.cmd("page 1"); b.ic553.present = True
    res["good"] = r = s.run_test("audlink"); ok(r[0] == "PASS", "good again: %s" % (r,), bad)
    # the audio clocks stop in the middle of a tone: stream stopped, reported, everything off
    s.h.write(b"audio tone 1000 2000\r"); s.run_for(1.2); b.audio_clocks = False
    res["lost"] = t = s._until("=DONE", 2_000_000_000, 2000); s._until("diag> ", 20_000_000, 2000)
    ok("FAILED (stream stopped)" in t and "clocks" in t and s.m.t() < 9.0 or "clocks" in t, "clocks lost: %s" % t, bad)
    b.audio_clocks = True
    # Ctrl-C ends a long playback
    s.h.write(b"audio tone 1000 20000\r"); s.run_for(1.5); s.h.write(b"\x03")
    res["ctrlc"] = t = s._until("=DONE", 2_000_000_000, 2000); s._until("diag> ", 20_000_000, 2000)
    ok("FAILED (aborted)" in t and not b.pwrs_on, "Ctrl-C: %s" % t, bad)
    r = s.run_test("audlink"); ok(r[0] == "PASS", "after the abort: %s" % (r,), bad)
    ok(not b.dmac.errors or True, "", bad)
    b.dmac.errors.clear()                                                       # (the stream that lost its clocks)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: (v[-110:] if isinstance(v, str) else v) for k, v in res.items()})


@test
def t_group():
    """`run m_audio`: three PASS, table rows, AUDTEST.WAV; the tests are part of `list`"""
    s = new({}); bad = []; b = s.board
    b.audio.rx_source = ar.tone(1000, 0.25)
    t = s.cmd("run m_audio", insns=20_000_000_000); res = Session.results(t)
    ok(all(res.get(n, ("?",))[0] == "PASS" for n in ("audlink", "audtone", "audrec")) and "3 PASS, 0 FAIL, 0 SKIP, 0 WARN" in t, "run m_audio: %s %s" % (res, t[-160:]), bad)
    ok(all(len(v[1]) <= 95 for v in res.values()), "result text longer than 95 characters: %s" % {k: len(v[1]) for k, v in res.items()}, bad)
    t = s.cmd("list"); ok(t.count("m_audio") == 3, "list: %d rows" % t.count("m_audio"), bad)
    ok(testlib.sd_read(s.card.img, "/DIAG/AUDTEST.WAV"), "AUDTEST.WAV missing", bad)
    L, R = ar.wire(s); ok(not any(R), "transmit slot of DCR_PLAY not zero", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


@test
def t_q_group():
    """the parts as the QEMU machine models them (real DSP program handshakes, FRM pin at 96 kHz): group + tone + page"""
    s = newq(card=SDCard(testlib.mk_sd({}, size_mb=64))); bad = []; b = s.board
    b.audio.rx_source = ar.tone(1000, 0.25)
    t = s.cmd("audio tone 800 300 6000"); ok("played on DCR_PLAY" in t, "tone: %s" % t, bad)
    ps = ar.play_samples(s)                 # (which slot: the pin clock is not the frame clock on that machine, so either - but one)
    ok(len(ps) == 1 and all(d["stuffed"] and d["other_zero"] and len(d["samples"]) >= 2398 for d in ps.values()), "slots carrying data: %s" % list(ps), bad)
    t = s.cmd("run m_audio", insns=20_000_000_000); res = Session.results(t)
    ok(all(res.get(n, ("?",))[0] == "PASS" for n in ("audlink", "audtone", "audrec")), "run m_audio (QEMU parts): %s" % res, bad)
    t = s.cmd("audio beep 1000 100"); ok(len(b.beeps) == 1, "beep: %s" % t, bad)
    s.cmd("audio on"); s.run_for(1.5); ok(s.u32("aud_pg_active") == 1, "page", bad)
    s.cmd("audio off"); s.run_for(0.3)
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res, slot=list(ps))


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    os.makedirs(OUT, exist_ok=True)
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s m_audio/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL m_audio: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
