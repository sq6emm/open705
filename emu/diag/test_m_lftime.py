#!/usr/bin/env python3
"""Emulation tests of the diagnostic firmware's module m_lftime (main/diag/m_lftime*.c, main/diag/M_LFTIME.md): the
long-wave time signals DCF77 (77.5 kHz) and e-CzasPL (225 kHz) as time sources, console `lftime ...`.

    scripts/dk.sh <task> python3 emu/diag/test_m_lftime.py [test ...]

Three kinds of tests:
  fw_*    the firmware image on the Unicorn rig (rig.py + dsprig QEMU-like board + test_m_ifdsp's receiver model +
          the audio wire of m_audio_rig): the signal generators of m_lftime_gen.py put the receiver AUDIO on the
          DCX_REC wire - only while the receiver model is tuned to the carrier in USB, and at the tone frequency
          that follows from the dial. Checked: what the console says, the RTC model (which second, at which
          instant it was written), the receiver / band path / rails afterwards.
  host_*  the firmware's own decoder sources built natively (emu/diag/m_lftime_ref/build.sh -> lft_host), fed
          with the same generators: the many signal cases at native speed.
  ref_*   the port against the owner's reference: the UNCHANGED e-CzasPL / DCF77 host simulators of the reference
          repository on the same signals, and the IC-705 recordings of that repository.
host_* / ref_* are SKIPPED when build/diag_lftime_ref is missing (emu/diag/m_lftime_ref/build.sh)."""
import json, os, re, struct, subprocess, sys, tempfile, time, wave, math, random
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig, m_audio_rig as ar
from rig import ROOT
import m_lftime_gen as g

OUT = os.path.join(ROOT, "out")
REF = os.path.join(ROOT, "build", "diag_lftime_ref")
HOST = os.path.join(REF, "lft_host")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f

def ok(cond, what, bad):
    if not cond: bad.append(what)

def skip_host():
    return None if os.access(HOST, os.X_OK) else dict(passed=True, skipped="build/diag_lftime_ref/lft_host missing: run emu/diag/m_lftime_ref/build.sh")

def skip_ref(name):
    return None if os.access(os.path.join(REF, name), os.X_OK) and os.access(HOST, os.X_OK) else \
        dict(passed=True, skipped="build/diag_lftime_ref/%s missing: run emu/diag/m_lftime_ref/build.sh (needs the reference repository)" % name)

TMP = tempfile.mkdtemp(prefix="lft")

def sh(*a, stdin=None):
    return subprocess.run(list(a), capture_output=True, text=True, input=stdin).stdout

def host(kind, samples):
    """the firmware's decoder on 8 kHz samples: (event lines, END fields)"""
    p = os.path.join(TMP, "a.raw")
    with open(p, "wb") as f: f.write(g.raw(samples) if not isinstance(samples, (bytes, bytearray)) else samples)
    out = sh(HOST, kind, p).strip().split("\n")
    end = dict(x.split("=") for x in out[-1].split()[1:])
    return out[:-1], {k: (float(v) if "." in v else int(v)) for k, v in end.items()}

def fields(line):
    return dict(x.split("=", 1) for x in line.split()[1:] if "=" in x)

def end_err_ms(end, utc0, seconds):
    """decoded time at the end of the signal minus the truth, ms"""
    return (end["utc"] + end["usec"] / 1e6 - (utc0 + seconds)) * 1e3

U_WINTER = g.epoch(2026, 12, 6, 15, 30, 1)          # a Sunday in December (CET)
U_SUMMER = g.epoch(2027, 7, 14, 9, 58, 40)          # CEST


# ====================================================================================================== host: e-CzasPL
@test
def t_host_eczas_bits():
    """the generator's frame (written from the GUM frame description) is bit for bit the frame the owner's core builds"""
    sk = skip_host()
    if sk: return sk
    bad = []; rnd = random.Random(5)
    for i in range(40):
        n3, tz, fl = rnd.randrange(1 << 30), rnd.randrange(4), rnd.randrange(32)
        mine = "".join(map(str, g.eczas_frame_bits(n3, tz, fl & 1, fl >> 1 & 1, fl >> 2 & 1, fl >> 3 & 3)))
        ref = sh(HOST, "eczbits", str(n3), str(tz), str(fl)).strip()
        ok(mine == ref, "frame N %d tz %d flags %02x differs" % (n3, tz, fl), bad)
    return dict(passed=not bad, bad=bad[:3], frames=40)

@test
def t_host_eczas_clean():
    """clean signal: two frames wait, the THIRD agreeing frame sets the clock (never earlier); time right to a few ms"""
    sk = skip_host()
    if sk: return sk
    bad = []; U = U_WINTER + 0.25
    ev, end = host("eczas", g.audio(g.Eczas(U), 30))
    fr = [fields(l) for l in ev if "kind=FRAME" in l]
    ok([f["tk"] for f in fr[:4]] == ["CAND", "CAND", "SYNC", "ACCEPT"], "first frames: %s" % [f["tk"] for f in fr[:4]], bad)
    ok(all(int(f["N"]) == int((U + float(f["t"]) + 0.5) // 3) for f in fr), "frame numbers", bad)
    e = end_err_ms(end, U, 30)
    ok(end["synced"] == 1 and abs(e) < 5, "time error %.2f ms" % e, bad)
    ok(end["rej"] == 0 and end["steps"] == 0 and end["impl"] == 0, "counters %s" % end, bad)
    return dict(passed=not bad, bad=bad, err_ms=round(e, 2), frames=len(fr), cn0=end["cn0"], level_dbfs=end["level"])

@test
def t_host_eczas_noise():
    """white noise: decodes down to a C/N0 of about 36 dB-Hz with the right time; in pure noise nothing is ever accepted"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}
    for noise, need in ((1500, True), (2500, True), (4000, None), (6000, None), (12000, None)):
        U = U_WINTER + 0.4
        ev, end = host("eczas", g.audio(g.Eczas(U), 90, level=4000, noise=noise, seed=noise))
        e = end_err_ms(end, U, 90) if end["synced"] else None
        res["%.0f dB-Hz" % g.cn0_db(4000, noise)] = dict(synced=end["synced"], err_ms=None if e is None else round(e, 2), ok=end["ok"], bad=end["bad"], conf=end["conf"])
        if need: ok(end["synced"] == 1, "no time at noise %d" % noise, bad)
        if end["synced"]: ok(abs(e) < 10, "WRONG / late time at noise %d: %.1f ms" % (noise, e), bad)
    ev, end = host("eczas", g.audio(g.Eczas(U_WINTER, slots=lambda n: False), 120, level=0, noise=3000, seed=9))
    ok(end["synced"] == 0 and end["ok"] == 0, "pure noise gave a time: %s" % end, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_host_eczas_offset():
    """the tone is not at 1000 Hz (receiver reference / dial error): the carrier loop pulls in over +-35 Hz"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}
    for df in (-35, -12.5, 3.3, 20, 35):
        U = U_WINTER + 1.7
        ev, end = host("eczas", g.audio(g.Eczas(U), 40, tone=1000 + df))
        e = end_err_ms(end, U, 40) if end["synced"] else None
        res[df] = dict(err_ms=None if e is None else round(e, 2), f=end["f"])
        ok(end["synced"] == 1 and abs(e) < 5 and abs(end["f"] - 1000 - df) < 0.5, "offset %s Hz: %s" % (df, end), bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_host_eczas_sparse_flags():
    """time frames only in some slots (as on the air) + summer time, leap-second and zone-change announcements: reported as sent"""
    sk = skip_host()
    if sk: return sk
    bad = []; U = U_SUMMER + 0.1
    sig = g.Eczas(U, ls=1, lss=0, tzc=1, sk=0, slots=lambda n: n % 4 != 1)
    ev, end = host("eczas", g.audio(sig, 60))
    fr = [fields(l) for l in ev if "kind=FRAME" in l]
    e = end_err_ms(end, U, 60)
    ok(end["synced"] == 1 and abs(e) < 5, "time: %s" % end, bad)
    ok(fr and all(f["tz"] == "2" and f["ls"] == "1" and f["lss"] == "0" and f["tzc"] == "1" for f in fr), "flags: %s" % fr[:2], bad)
    return dict(passed=not bad, bad=bad, err_ms=round(e, 2), frames=len(fr))

@test
def t_host_eczas_bad_crc():
    """frames whose check bits are wrong (CRC inverted; 5 of the 15 Reed-Solomon symbols destroyed): refused, the clock is
    never set (the soft retries may "repair" a single one into some other frame: it finds no second and third to agree)"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}
    def crc(bits, n3): return bits[:88] + [1 - x for x in bits[88:]]
    def rs(bits, n3):
        b = list(bits)
        for k in (0, 2, 4, 6, 8): b[27 + 4 * k] ^= 1; b[29 + 4 * k] ^= 1
        return b
    for name, fn in (("crc", crc), ("rs", rs)):
        ev, end = host("eczas", g.audio(g.Eczas(U_WINTER + 0.3, bad=fn), 45))
        res[name] = dict(ok=end["ok"], bad=end["bad"], synced=end["synced"])
        ok(end["synced"] == 0 and end["ok"] <= 2 and end["bad"] >= 10, "%s: %s" % (name, end), bad)      # (ok: a miscorrection that happens to pass - it stays a lone candidate)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_host_eczas_wrong_time():
    """valid frames (Reed-Solomon and CRC right) with times that do not fit the passing of time: a frozen number, random
    numbers, a number counting backwards or twice as fast, a date in 2069 - the clock is never set from them; wrong frames
    among right ones do not get in either"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}; rnd = random.Random(3); U = U_WINTER + 0.6
    n0 = int(U // 3)
    cases = (("frozen", lambda n: n0), ("random", lambda n: 283000000 + rnd.randrange(1000000)), ("counting backwards", lambda n: 2 * n0 - n),
             ("two slots per slot", lambda n: n0 + 2 * (n - n0)), ("year 2069", lambda n: n + 23 * 365 * 28800 * 2))
    for name, fn in cases:
        ev, end = host("eczas", g.audio(g.Eczas(U, n3_of=fn), 60))
        res[name] = dict(synced=end["synced"], ok=end["ok"], impl=end["impl"], rej=end["rej"])
        ok(end["synced"] == 0, "%s: a time was accepted: %s" % (name, end), bad)
    ok(res["year 2069"]["impl"] >= 10 and res["year 2069"]["ok"] == 0, "2069 frames reached the clock: %s" % res["year 2069"], bad)
    # right frames with wrong ones in between (every fifth slot says +7 slots; every second slot says +40): the right time
    for name, fn in (("every fifth wrong", lambda n: n + 7 if n % 5 == 2 else n), ("every second wrong", lambda n: n + (40 if n & 1 else 0) + (n % 7 if n & 1 else 0))):
        ev, end = host("eczas", g.audio(g.Eczas(U, n3_of=fn), 75))
        e = end_err_ms(end, U, 75)
        res[name] = dict(synced=end["synced"], err_ms=round(e, 2), rej=end["rej"], steps=end["steps"])
        ok(end["synced"] == 1 and abs(e) < 5 and end["steps"] == 0, "%s: %s" % (name, end), bad)
    return dict(passed=not bad, bad=bad, res=res)


# ====================================================================================================== host: DCF77
def dcfbits(lines):
    out = sh(HOST, "dcfbits", stdin="\n".join(lines) + "\n").strip().split("\n")
    return [dict([("r", int(l.split()[1]))] + [(k, int(v)) for k, v in (x.split("=") for x in l.split()[2:])]) for l in out]

def bl(b): return "".join(map(str, b))

@test
def t_host_dcf_minute():
    """the minute decoder on generated minutes: every field over years, zone flags, announcements; and what it must refuse -
    a wrong parity with clearly received bits, bit 0 / 20, both or no zone bit, BCD out of range, a weekday or a day that
    does not exist, years outside 2025..2045; one doubtful bit is repaired by its parity, a missing second is filled in"""
    sk = skip_host()
    if sk: return sk
    bad = []; rnd = random.Random(11); lines = []; want = []
    for i in range(300):
        u = g.epoch(2025 + rnd.randrange(21), 1 + rnd.randrange(12), 1 + rnd.randrange(28), rnd.randrange(24), rnd.randrange(60))
        cest, a1, a2 = rnd.randrange(2), rnd.randrange(2), rnd.randrange(2)
        lines.append(bl(g.dcf_minute_bits(u, bool(cest), a1, a2, weather=rnd.randrange(1 << 14)))); want.append((u, cest, a1, a2))
    for r, (u, cest, a1, a2) in zip(dcfbits(lines), want):
        ok(r["r"] == 0 and (r["utc"], r["cest"], r["a1"], r["a2"], r["fixed"]) == (u, cest, a1, a2, 0), "minute %d: %s" % (u, r), bad)
    u = g.epoch(2026, 12, 6, 15, 31); b = g.dcf_minute_bits(u)
    def flip(*ks):
        c = list(b)
        for k in ks: c[k] ^= 1
        return c
    def put(k, v):
        c = list(b); c[k] = v; return c
    refused = {"P1": flip(28), "P2": flip(35), "P3": flip(58), "minute bit": flip(22), "day bit": flip(37), "bit 0": put(0, 1), "bit 20": put(20, 0),
               "both zones": put(17, 1), "no zone": put(18, 0), "two bits in a group (parity holds, weekday not)": flip(42, 43),
               "minute digit 13 (two bits, parity holds)": flip(23, 24)}
    rs = dcfbits([bl(v) for v in refused.values()])
    for (name, v), r in zip(refused.items(), rs):
        ok(r["r"] != 0, "%s was accepted: %s" % (name, r), bad)
    y2050 = g.dcf_minute_bits(g.epoch(2050, 3, 3, 3, 3)); y2020 = g.dcf_minute_bits(g.epoch(2020, 3, 3, 3, 3))
    for r in dcfbits([bl(y2050), bl(y2020)]): ok(r["r"] == -6, "implausible year accepted: %s" % r, bad)
    # one doubtful bit in a failing group: flipped back; the same error with all bits clear: refused (above)
    r = dcfbits([bl(flip(23)) + " w23=40", bl(flip(23)) + " w24=40", bl(put(31, 2)), bl(put(31, 2)[:44] + [2] + put(31, 2)[45:]), bl(put(5, 2)),
                 bl([2 if 36 <= k <= 37 else x for k, x in enumerate(b)]), bl(put(17, 2)), bl([2 if k in (17, 18) else x for k, x in enumerate(b)])])
    ok(r[0]["r"] == 0 and r[0]["utc"] == u and r[0]["fixed"] == 1, "doubtful bit not repaired: %s" % r[0], bad)
    ok(r[1]["r"] != 0 or r[1]["utc"] != u, "wrong doubtful bit: %s" % r[1], bad)        # (repairs the wrong bit: a wrong minute, for the clock to refuse)
    ok(r[2]["r"] == 0 and r[2]["utc"] == u and r[2]["fixed"] == 1, "missing second not filled: %s" % r[2], bad)
    ok(r[3]["r"] == 0 and r[3]["utc"] == u and r[3]["fixed"] == 2, "two missing seconds in two groups: %s" % r[3], bad)
    ok(r[4]["r"] == 0 and r[4]["utc"] == u and r[4]["fixed"] == 0, "missing second in the unused bits: %s" % r[4], bad)
    ok(r[5]["r"] == -5, "two missing seconds in one group accepted: %s" % r[5], bad)
    ok(r[6]["r"] == 0 and r[6]["utc"] == u and r[6]["cest"] == 0, "missing Z1: %s" % r[6], bad)
    ok(r[7]["r"] == -5, "both zone bits missing: %s" % r[7], bad)
    return dict(passed=not bad, bad=bad[:4], minutes=300, refused=len(refused) + 5, wrong_repair=r[1])

@test
def t_host_dcf_clean():
    """clean signal: second marks within seconds, the first whole minute waits, the SECOND consecutive minute sets the clock;
    time right to a millisecond; CET -> UTC"""
    sk = skip_host()
    if sk: return sk
    bad = []; U = U_WINTER + 39 + 0.6
    ev, end = host("dcf77", g.audio(g.Dcf77(U), 150))
    mins = [fields(l) for l in ev if l.startswith("MIN ")]; sync = [fields(l) for l in ev if l.startswith("SYNC")]
    mark = [fields(l) for l in ev if l.startswith("MARK")]
    ok(mark and float(mark[0]["t"]) <= 5 and int(mark[0]["depth"]) >= 80, "second marks: %s" % mark, bad)
    ok(len(mins) == 2 and len(sync) == 1 and sync[0]["t"] == mins[1]["t"], "minutes %s sync %s" % (mins, sync), bad)
    ok(all(int(m["utc"]) % 60 == 0 and abs(int(m["utc"]) - (U + float(m["t"]))) < 1.5 and m["cest"] == "0" for m in mins), "minute times %s" % mins, bad)
    e = end_err_ms(end, U, 150)
    ok(end["synced"] == 1 and abs(e) < 2, "time error %.3f ms" % e, bad)
    return dict(passed=not bad, bad=bad, err_ms=round(e, 3), first_mark_s=mark and mark[0]["t"], sync_s=sync and sync[0]["t"], depth=end["depth"], level_dbfs=end["level"])

@test
def t_host_dcf_rec_level():
    """the level ICOM's IF-DSP program really puts on DCX_REC: with the AGC on the 1 kHz tone is -6 dBFS peak (-9 dBFS RMS)
    whatever the antenna level, almost noise-free, the marks down to 15 %; AGC off: up to full scale and clipped. The decoder
    must find the marks and the time at every level of the 16-bit range (it did not above -7.4 dBFS: a 32-bit sum over the
    folded second overflowed, the carrier read as -23 dBFS and the marks as 0 %)"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}
    for i, (name, level, want) in enumerate((("-6 dBFS (AGC on)", 16400, -6), ("-3 dBFS", 23200, -3), ("full scale", 32767, 0), ("clipped (AGC off)", 60000, 1),
                                             ("-12 dBFS", 8230, -12), ("-50 dBFS", 104, -50))):
        U = U_WINTER + 14 + 0.211 * (i + 1)
        ev, end = host("dcf77", g.audio(g.Dcf77(U), 200, level=level, noise=3, seed=i + 1))
        mark = [fields(l) for l in ev if l.startswith("MARK")]
        e = end_err_ms(end, U, 200) if end["synced"] else None
        res[name] = dict(err_ms=None if e is None else round(e, 2), first_mark_s=mark and mark[0]["t"], depth=end["depth"], level_dbfs=end["level"])
        ok(end["synced"] == 1 and abs(e) < 3 and mark and float(mark[0]["t"]) <= 5, "%s: no time: marks %s end %s" % (name, mark[:1], end), bad)
        ok(int(end["depth"]) >= (70 if level > 32767 else 80) and abs(int(end["level"]) - want) <= 1, "%s: depth %s %%, level %s dBFS (expected %d)" % (name, end["depth"], end["level"], want), bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_host_dcf_noise_offset():
    """noise (C/N0 46 and 40 dB-Hz), tone 20 Hz off either way, slow amplitude edges (antenna bandwidth): the right time"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}
    cases = (("46 dB-Hz", dict(level=4000, noise=900)), ("40 dB-Hz", dict(level=4000, noise=1800)), ("+20 Hz", dict(tone=1020)), ("-20 Hz", dict(tone=980)),
             ("-20 Hz + noise", dict(tone=980, level=4000, noise=900)))
    for i, (name, kw) in enumerate(cases):
        U = U_WINTER + 20 + 0.137 * (i + 1)
        ev, end = host("dcf77", g.audio(g.Dcf77(U), 230, seed=i + 1, **kw))
        e = end_err_ms(end, U, 230) if end["synced"] else None
        res[name] = dict(err_ms=None if e is None else round(e, 2), ok=end["ok"], bad=end["bad"], depth=end["depth"], cn0=end["cn0"])
        ok(end["synced"] == 1 and abs(e) < 15, "%s: %s" % (name, end), bad)
    U = U_WINTER + 30.5
    ev, end = host("dcf77", g.audio(g.Dcf77(U, tau=0.0008), 170))
    e = end_err_ms(end, U, 170); res["edges tau 0.8 ms"] = round(e, 2)
    ok(end["synced"] == 1 and abs(e) < 5, "slow edges: %s" % end, bad)
    ev, end = host("dcf77", g.audio(g.Dcf77(U), 200, level=0, noise=3000))
    ok(end["synced"] == 0 and end["ok"] == 0, "pure noise gave a time: %s" % end, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_host_dcf_missing_marks():
    """second marks that are missing (the carrier stays up): single ones are filled in from the parity and are not taken for the
    minute marker; with too many missing no minute is accepted - and never a wrong one"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}; U = U_WINTER + 45 + 0.2
    first = 15                                              # elapsed second of the first minute start (U is :46.2)
    drop = {}
    for m in range(4):
        for k in (5, 23, 31, 47): drop[first + 60 * m + k - 1 + (m % 2)] = None      # one in the unused bits, one in each parity group
    ev, end = host("dcf77", g.audio(g.Dcf77(U, drop=drop), 260))
    mins = [fields(l) for l in ev if l.startswith("MIN ")]
    e = end_err_ms(end, U, 260) if end["synced"] else None
    res["4 per minute"] = dict(err_ms=e and round(e, 3), ok=end["ok"], bad=end["bad"], fixed=[m["fixed"] for m in mins])
    ok(end["synced"] == 1 and abs(e) < 2 and end["ok"] >= 3 and all(m["fixed"] == "3" for m in mins[1:]), "4 missing per minute: %s %s" % (end, mins), bad)
    rnd = random.Random(2)
    drop = {k: None for k in range(400) if rnd.random() < 0.25}
    ev, end = host("dcf77", g.audio(g.Dcf77(U, drop=drop), 320))
    res["every fourth"] = dict(synced=end["synced"], ok=end["ok"], bad=end["bad"])
    if end["synced"]: ok(abs(end_err_ms(end, U, 320)) < 5, "WRONG time with a quarter of the marks missing: %s" % end, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_host_dcf_bad_parity_wrong_time():
    """minutes sent with a wrong parity: all refused. Minutes that are valid but do not follow each other (frozen, random,
    every second one 3 h off): the clock is never set. One wrong minute between right ones: the right time"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}; rnd = random.Random(8); U = U_WINTER + 50 + 0.4
    def par(k):
        def f(b, nxt): b[k] ^= 1; return b
        return f
    for k in (28, 35, 58):
        ev, end = host("dcf77", g.audio(g.Dcf77(U, bad=par(k)), 200))
        res["P at %d" % k] = dict(ok=end["ok"], bad=end["bad"], synced=end["synced"])
        ok(end["synced"] == 0 and end["ok"] == 0 and end["bad"] >= 3, "parity %d: %s" % (k, end), bad)
    cases = (("frozen", lambda b, nxt: g.dcf_minute_bits(g.epoch(2026, 12, 6, 15, 31))),
             ("random", lambda b, nxt: g.dcf_minute_bits(g.epoch(2026, 1 + rnd.randrange(12), 1 + rnd.randrange(28), rnd.randrange(24), rnd.randrange(60)))),
             ("every second 3 h off", lambda b, nxt: g.dcf_minute_bits(nxt + (10800 if nxt // 60 % 2 else 0))),
             ("one minute behind", lambda b, nxt: g.dcf_minute_bits(nxt - 60 if nxt // 60 % 2 else nxt)))
    for name, fn in cases:
        ev, end = host("dcf77", g.audio(g.Dcf77(U, bad=fn), 320))
        res[name] = dict(ok=end["ok"], synced=end["synced"], confirmed=end["confirmed"])
        ok(end["synced"] == 0 and end["ok"] >= 4, "%s: a time was accepted: %s" % (name, end), bad)
    m_bad = (int(U) // 60 + 3) * 60
    ev, end = host("dcf77", g.audio(g.Dcf77(U, bad=lambda b, nxt: g.dcf_minute_bits(nxt + 86400 * 3) if nxt == m_bad else b), 320))
    e = end_err_ms(end, U, 320)
    res["one wrong"] = dict(err_ms=round(e, 3), rej=end["rej"], steps=end["steps"])
    ok(end["synced"] == 1 and abs(e) < 2 and end["steps"] == 0, "one wrong minute: %s" % end, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_host_dcf_dst_leap():
    """summer time: CEST -> UTC, flag; the change CEST -> CET (announced by A1, the zone bits change, UTC runs on); a leap
    second (announced by A2): the 61 s minute is followed and UTC is right to the second before, in and after it"""
    sk = skip_host()
    if sk: return sk
    bad = []; res = {}
    U = U_SUMMER + 0.3
    ev, end = host("dcf77", g.audio(g.Dcf77(U), 150))
    mins = [fields(l) for l in ev if l.startswith("MIN ")]; e = end_err_ms(end, U, 150)
    res["summer"] = dict(err_ms=round(e, 3), local=ev and [l.split("local=")[1] for l in ev if "local=" in l][:1])
    ok(end["synced"] == 1 and abs(e) < 2 and end["cest"] == 1 and all(m["cest"] == "1" and m["a1"] == "0" for m in mins), "summer: %s %s" % (end, mins), bad)
    ok("27-07-14 12:0" in str(res["summer"]["local"]), "local time sent: %s" % res["summer"]["local"], bad)       # 10:0x UTC = 12:0x CEST
    chg = g.last_sunday(2027, 10)                           # 01:00 UTC: 03:00 CEST becomes 02:00 CET
    U = chg - 130 + 0.45
    ev, end = host("dcf77", g.audio(g.Dcf77(U, a1_at=chg), 320))
    mins = [fields(l) for l in ev if l.startswith("MIN ")]; e = end_err_ms(end, U, 320)
    res["change"] = dict(err_ms=round(e, 3), zones=[(m["cest"], m["a1"]) for m in mins])
    ok(end["synced"] == 1 and abs(e) < 2 and end["steps"] == 0 and end["rej"] == 0, "zone change: %s" % end, bad)
    ok([(m["cest"], m["a1"]) for m in mins] == [("1", "1"), ("0", "1")] + [("0", "0")] * (len(mins) - 2) and len(mins) >= 4, "zone bits over the change: %s" % res["change"], bad)
    leap = g.epoch(2028, 1, 1)                              # a leap second 2027-12-31 23:59:60 UTC
    U = leap - 230 + 0.25
    sig = g.Dcf77(U, leap_at=leap)
    x = g.audio(sig, 430)
    r = {}
    for secs in (200, 230.5, 231.5, 260, 430):              # before / inside the leap second (23:59:60: the count stays at :59) / after it
        ev, end = host("dcf77", x[:int(secs * 8000)])
        us, fr, isleap = sig.utc(secs)
        r[secs] = dict(synced=end["synced"], utc=end["utc"], want=us, err_ms=round((end["utc"] + end["usec"] / 1e6 - us - fr) * 1e3, 3), a2=end["a2"], leap=end["leap"])
        ok(end["synced"] == 1 and end["utc"] == us and abs(end["usec"] / 1e6 - fr) < 0.002, "leap second, %s s in: %s" % (secs, r[secs]), bad)
    ok(r[200]["a2"] == 1 and r[200]["leap"] == 0 and r[430]["leap"] == 1 and r[430]["a2"] == 0, "announcement / 61 s minute: %s" % r, bad)
    res["leap"] = r
    return dict(passed=not bad, bad=bad, res=res)


# ====================================================================================================== reference
def ref_ecz(raw10k):
    """the owner's simulator (10 kHz): [(t, N, result)] of the decoded frames and the SUMMARY line"""
    p = os.path.join(TMP, "r10.raw")
    with open(p, "wb") as f: f.write(raw10k)
    out = sh(os.path.join(REF, "ecz_sim_ref"), p).split("\n")
    fr = [(float(l.split()[0]), int(re.search(r"N=(\d+)", l).group(1)), l.split("dB ")[1].split()[0]) for l in out if " N=" in l]
    return fr, [l for l in out if l.startswith("SUMMARY")][0]

@test
def t_ref_eczas_synthetic():
    """the generator's signal through the owner's UNCHANGED simulator (at its 10 kHz) and through the port (8 kHz): the same
    frames at the same instants - the generator sends what the reference receives, the port hears what the reference hears"""
    sk = skip_ref("ecz_sim_ref")
    if sk: return sk
    bad = []; res = {}
    for name, kw in (("clean", {}), ("noise", dict(level=4000, noise=2500)), ("offset", dict(tone=1017.0))):
        U = U_WINTER + 0.25
        fr, summ = ref_ecz(g.raw(g.audio(g.Eczas(U), 60, fs=10000, **kw)))
        ev, end = host("eczas", g.audio(g.Eczas(U), 60, **kw))
        mine = [(float(f["t"]), int(f["N"])) for f in (fields(l) for l in ev if "kind=FRAME" in l)]
        common = set(n for t, n in mine) & set(n for t, n, r in fr)
        res[name] = dict(ref=len(fr), port=len(mine), common=len(common))
        ok(all(n == int((U + t + 0.5) // 3) for t, n, r in fr) and len(fr) >= (8 if name == "noise" else 14), "reference on the generator's signal: %s" % summ, bad)
        ok(all(n == int((U + t + 0.5) // 3) for t, n in mine), "%s: port frame numbers" % name, bad)
        # (with noise the two runs do not see the same noise samples - 10 kHz and 8 kHz - so only the counts are compared)
        ok(len(mine) >= 8 if name == "noise" else (len(common) == len(fr) == len(mine)), "%s: reference %d frames, port %d, common %d" % (name, len(fr), len(mine), len(common)), bad)
        tr = dict((n, t) for t, n, r in fr)
        d = [abs(t - tr[n]) for t, n in mine if n in tr]
        ok(d and max(d) < 0.0015, "%s: frame instants differ by up to %.2f ms" % (name, max(d) * 1e3 if d else -1), bad)
        res[name]["max_dt_ms"] = round(max(d) * 1e3, 3) if d else None
        ok("clock_wrong=0" in summ, summ, bad)
    return dict(passed=not bad, bad=bad, res=res)

RECS = {"ic705_ferrite_20260926_214746": (g.epoch(2026, 9, 26, 21, 47, 46), 12),
        "ic705_early_frame_20260927_0002": (g.epoch(2026, 9, 27, 0, 2, 0), 8),
        "ic705_selective_fade_20260926_2224": (g.epoch(2026, 9, 26, 22, 24, 30), 1),
        "ic705_busy_20260927_0428": (None, 1)}

def rec(name):
    w = wave.open(os.path.join(REF, "rec", name + ".wav"))
    assert w.getframerate() == 8000 and w.getnchannels() == 1 and w.getsampwidth() == 2
    return w.readframes(w.getnframes())

@test
def t_ref_eczas_recordings():
    """the owner's IC-705 recordings (USB 224.000 kHz, 8 kHz audio - exactly what this module gets): the port decodes the
    same frames as the reference simulator (fed with the recording resampled to its 10 kHz); the 12 frames of the first
    recording all decode; the clock, set by three agreeing frames, shows the recording's time; the frame that is on the
    air 2.5 s early in the second recording does not move the clock"""
    sk = skip_ref("ecz_sim_ref")
    if sk: return sk
    if not os.path.exists(os.path.join(REF, "rec", "ic705_ferrite_20260926_214746.wav")): return dict(passed=True, skipped="recordings missing in build/diag_lftime_ref/rec")
    bad = []; res = {}
    for name, (u0, nfr) in RECS.items():
        d = rec(name); secs = len(d) / 16000.0
        p8, p10 = os.path.join(TMP, "r8.raw"), os.path.join(TMP, "r10x.raw")
        with open(p8, "wb") as f: f.write(d)
        sh(os.path.join(REF, "lft_resamp"), p8, p10, "8000", "10000", "20000")
        fr, summ = ref_ecz(open(p10, "rb").read())
        ev, end = host("eczas", d)
        mine = [(float(f["t"]), int(f["N"]), f["tk"]) for f in (fields(l) for l in ev if "kind=FRAME" in l)]
        res[name] = dict(ref=[n for t, n, r in fr], port=[n for t, n, r in mine], synced=end["synced"], conf=end["conf"])
        ok([n for t, n, r in mine] == [n for t, n, r in fr] and len(fr) == nfr, "%s: reference %s, port %s" % (name, res[name]["ref"], res[name]["port"]), bad)
        d_t = [abs(a[0] - b[0]) for a, b in zip(mine, fr)]
        ok(not d_t or max(d_t) < 0.0015, "%s: frame instants differ by %.2f ms" % (name, max(d_t) * 1e3 if d_t else 0), bad)
        if u0 is not None and end["synced"]:
            e = end["utc"] + end["usec"] / 1e6 - (u0 + secs)
            res[name]["clock_minus_file_name_s"] = round(e, 3)
            ok(abs(e) < 1.0, "%s: the clock is %.3f s from the recording's time" % (name, e), bad)
    ok(res["ic705_ferrite_20260926_214746"]["synced"] == 1 and res["ic705_early_frame_20260927_0002"]["synced"] == 1, "no time from the recordings: %s" % res, bad)
    ev, end = host("eczas", rec("ic705_early_frame_20260927_0002"))
    early = [fields(l) for l in ev if "N=281260860" in l]
    ok(early and early[0]["tk"] in ("CAND", "REJECT") and end["steps"] == 0, "the early frame 281260860: %s" % early, bad)
    return dict(passed=not bad, bad=bad, res={k: {x: y for x, y in v.items() if x not in ("ref", "port")} | {"frames": len(v["port"])} for k, v in res.items()})

@test
def t_ref_dcf_synthetic():
    """the generator's DCF77 through the owner's UNCHANGED receiver (firmware/host/dcfminsim: coherent loop, second mark,
    minute decoder) as 2 kHz complex baseband: it confirms the same minutes the port decodes from the 8 kHz audio"""
    sk = skip_ref("dcfminsim_ref")
    if sk: return sk
    bad = []; res = {}
    for name, U, kw in (("winter", U_WINTER + 20.3, {}), ("summer", U_SUMMER + 0.3, {})):
        secs = 840; sig = g.Dcf77(U)                        # (the reference takes ~250 s to find the marks, then 7 min of code)
        p = os.path.join(TMP, "d.c64")
        with open(p, "wb") as f:
            f.write(b"".join(struct.pack("<ff", sig.amp(i / 2000.0), 0.0) for i in range(secs * 2000)))
        out = subprocess.run([os.path.join(REF, "dcfminsim_ref"), p, repr(U + g.E2000), "1.0"], capture_output=True, text=True,
                             env=dict(os.environ, DCF_QUICK="1")).stdout.split("\n")        # DCF_QUICK: the early second-mark check, as its firmware
        refm = [l.split() for l in out if l.startswith("MIN ")]
        conf = [int(l[4]) * 60 for l in refm if l[3] in ("C", "P")]          # decoded_utc_min: minutes since 2000-01-01 UTC
        ev, end = host("dcf77", g.audio(sig, secs))
        mine = [int(fields(l)["utc"]) for l in ev if l.startswith("MIN ")]
        res[name] = dict(ref_confirmed=len(conf), ref_minutes=len(refm), port=len(mine), port_err_ms=round(end_err_ms(end, U, secs), 3))
        ok(len(conf) >= 2 and all(c in mine for c in conf), "%s: reference confirmed %s, port decoded %s; %s" % (name, conf, mine, refm[:2]), bad)
        ok(len(mine) >= 5 and all(u % 60 == 0 for u in mine) and mine == list(range(mine[0], mine[0] + 60 * len(mine), 60)), "%s: port minutes %s" % (name, mine), bad)
        ok(end["synced"] == 1 and abs(end_err_ms(end, U, secs)) < 2, "%s: port time %s" % (name, end), bad)
    return dict(passed=not bad, bad=bad, res=res)


# ====================================================================================================== firmware on the rig
import test_m_ifdsp as ti

CARRIER = {"dcf77": 77500, "eczas": 225000}

class Scene:
    """the receiver audio on the DCX_REC wire. True UTC (2000 epoch) at virtual time t is U0 + t.
    With dbm=<antenna level> the audio level is not `level` but what the receiver model's AGC (test_m_ifdsp.RxModel.agc_gain:
    the AGC words and the RF-gain byte the firmware sent) makes of that carrier - as ICOM's IF-DSP program compresses it.
    The tone is there only while the receiver model is tuned (FPGA word = dial) in USB with the carrier inside the pass-band;
    its frequency is carrier - dial (+ df: the carrier as the receiver's reference sees it). level = share of full scale; noise =
    RMS, share of full scale."""
    def __init__(self, s, sigs, level=0.25, noise=0.0, seed=1, df=0.0, dbm=None):
        self.s, self.b, self.sigs, self.level, self.noise, self.df = s, s.board, sigs, level, noise, df
        self.dbm = dbm                                  # antenna level of the carriers, dBm: the audio goes through the receiver model's AGC
        self.peak = 0.0                                 # largest |audio| put on the wire, share of full scale (before clipping)
        if dbm is not None: s.board.rxm.stations = [(CARRIER[n], dbm) for n in sigs]       # (the S-meter sees the carriers too)
        self.rnd = random.Random(seed); self.heard = None; self.next_check = -1; self.last = (-1, (0, 0)); self.frames = 0
        s.board.audio.rx_source = self.src

    def check(self):
        rx = self.b.rxm; f = rx.tuned(); pb = rx.passband(); self.heard = None
        if f is None or not pb or (rx.p(0x22) >> 8) & 0xFF != 0x00: return          # not tuned / not USB
        for name, sig in self.sigs.items():
            if pb[0] <= CARRIER[name] - f <= pb[1]: self.heard = (sig, float(CARRIER[name] - f) + self.df)

    def src(self, ch, n0, n):
        if ch != 0: return [(0, 0)] * n
        if n0 == self.last[0]: return [self.last[1]]
        if n0 >= self.next_check: self.check(); self.next_check = n0 + 2400
        v = 0.0
        if self.heard:
            sig, tone = self.heard
            t = self.b.audio.t_start + n0 / 48000.0
            amp = sig.amp(t); lev = self.level
            if self.dbm is not None:
                lev = 10 ** ((self.dbm + self.b.rxm.agc_gain(self.dbm + 20 * math.log10(max(amp, 1e-4)), t)) / 20.0)
            v = lev * amp * math.cos(2 * math.pi * tone * t + sig.phase(t) + 0.7)
            if abs(v) > self.peak: self.peak = abs(v)
        if self.noise: v += self.rnd.gauss(0.0, self.noise)
        w = (int(max(-1.0, min(1.0, v)) * 0x7FFFFF) << 8) & 0xFFFFFFFF
        self.last = (n0, (w, 0)); self.frames += 1
        return [(w, 0)]


class Tape:
    """a recording (8 kHz samples) on the wire, started when the receiver is first tuned to the carrier; UTC of its first
    sample = u0. utc(t) = true UTC at virtual time t."""
    def __init__(self, s, data, u0, name="eczas"):
        self.s, self.b, self.x, self.u0, self.name = s, s.board, struct.unpack("<%dh" % (len(data) // 2), data), u0, name
        self.t0 = None; self.next_check = -1; self.on = False; self.last = (-1, (0, 0))
        s.board.audio.rx_source = self.src
    def utc(self, t): return self.u0 + t - self.t0
    def src(self, ch, n0, n):
        if ch != 0: return [(0, 0)] * n
        if n0 == self.last[0]: return [self.last[1]]
        t = self.b.audio.t_start + n0 / 48000.0
        if n0 >= self.next_check:
            rx = self.b.rxm; f = rx.tuned(); self.next_check = n0 + 2400
            self.on = f is not None and CARRIER[self.name] - f == 1000 and (rx.p(0x22) >> 8) & 0xFF == 0
            if self.on and self.t0 is None: self.t0 = t
        v = 0
        if self.on:
            i = int((t - self.t0) * 8000)
            if 0 <= i < len(self.x): v = self.x[i]
        w = (v << 16) & 0xFFFFFFFF
        self.last = (n0, (w, 0))
        return [(w, 0)]


def new(**kw):
    s = ti.new(stations=(), **kw)
    b = s.board
    b.rtc_log = []; b.rtc_sec = []
    orig = b.rtc.write
    def write(v):
        ptr, was_set = b.rtc.ptr, b.rtc.ptr_set
        r = orig(v)
        if was_set and ptr == 0x10: b.rtc_sec.append((b.t(), None))       # the seconds register is written
        if was_set and ptr == 0x16:                     # the last time register: the RTC holds the new time
            b.rtc_sec[-1] = (b.rtc_sec[-1][0], b.rtc.epoch + int(b.t() - b.rtc.t0))
            b.rtc_log.append((b.t(), b.rtc.epoch + int(b.t() - b.rtc.t0)))
        return r
    b.rtc.write = write
    return s

def end(s, bad):
    bad += s.problems(); bad += dsprig.idle_problems(s); bad += ar.idle_problems(s)

def rfp(s):
    """the band path as `rfpath` prints it, without the relay pulses of the last command (going to the long-wave row and back
    pulses the latching low-pass relays)"""
    return re.sub(r"last coil pulses:[^\r\n]*", "", s.cmd("rfpath"))

def ti_state(s):
    """what the IF-DSP has of the receive state (latest word per opcode, without the audio level words) + word 02 at the FPGA"""
    d = {op: w for op, w in s.board.ifdsp.p.items() if op not in (0x50, 0x52, 0x44, 0x45, 0x20, 0x21)}
    w = [x for x in s.board.dspfpga.words if x >> 24 == 0x02]
    d[0x02] = w[-1] if w else 0
    f = [x for t, x in s.board.ifdsp.words if x >> 24 in (0x20, 0x21)]         # one slot: the filter word in force is the last of the two
    d[0x20] = f[-1] if f else 0
    return d

def rtc_check(s, U0, tz_min, bad, what, limit=0.050):
    """the RTC was written once: with the UTC second (+ offset) that began when its seconds register was written; returns
    how long after the true start of that second the seconds register was written, s"""
    b = s.board
    if len(b.rtc_log) != 1: bad.append("%s: %d RTC time writes" % (what, len(b.rtc_log))); return None
    tw, val = b.rtc_sec[0]
    true_unix = U0 + g.E2000 + tw
    err = val - tz_min * 60 - true_unix             # written second minus the true time of the write
    ok(-limit <= -err <= limit, "%s: RTC written %.1f ms after the start of its second (limit +-%.0f ms)" % (what, -err * 1e3, limit * 1e3), bad)
    tags = [v for p, v in b.rtc.writes if p == 0x20]
    ok(tags[-1:] == [0xAA], "%s: RTC source tag %s" % (what, tags[-1:]), bad)
    return -err

def fix_of(s, src):
    """lftime_get(src) through the image: (ok, utc, tick_ms, sub_ms_err, quality, flags, tz_h, live) and ms_now()"""
    a = s.syms["lft_fix"]
    r = s.m.call("lftime_get", src, a)
    ms = s.m.call("ms_now")
    utc, tick, sub, q, fl, tz, live = struct.unpack("<IIHBBbB", s.m.mem(a, 14))
    return r, utc, tick, sub, q, fl, tz, live, ms


@test
def t_rig_call_clock():
    """rig: a call of the image from the test (DMachine.call) while the main loop is paused inside ms_now() - after ccnt_read()
    returned, before last_cyc is stored - must not disturb the CPU clock. ms_now() is not re-entrant (the image polls with
    IRQs masked, so on the radio nothing can enter it twice); without the guard the resumed main loop subtracts its older
    count from the callee's newer one and the clock jumps 2^32 cycles = 11.18 s (fw_eczas_sync, 2026-12-08: "last decoded
    12 s ago" right after the decode)"""
    from unicorn import UC_HOOK_CODE
    from unicorn.arm_const import UC_ARM_REG_LR
    s = new(); bad = []; b = s.board; m = s.m
    a, z = s.syms["ms_now"], min(v for v in s.syms.values() if v > s.syms["ms_now"])
    st = {"ret": None, "hit": False}
    def at_ret(uc, addr, size, ud):                 # ccnt_read returns into ms_now: remember where
        lr = uc.reg_read(UC_ARM_REG_LR) & ~1
        if a <= lr < z: st["ret"] = lr
    def in_ms(uc, addr, size, ud):                  # stop the main loop right there, r0 = the count it read
        if st["ret"] is not None and addr == st["ret"] and not st["hit"]: st["hit"] = True; uc.emu_stop()
    h1 = m.uc.hook_add(UC_HOOK_CODE, at_ret, None, s.syms["ccnt_ret"], s.syms["ccnt_ret"])
    h2 = m.uc.hook_add(UC_HOOK_CODE, in_ms, None, a, z - 1)
    m.run(until=lambda: st["hit"], chunk=2000, max_seconds=60)
    m.uc.hook_del(h1); m.uc.hook_del(h2)
    ok(st["hit"] and a <= m.pc < z, "main loop not paused inside ms_now: pc %08x" % m.pc, bad)
    t0, ms0 = b.t(), m.call("ms_now")
    s.run_for(0.2)
    t1, ms1 = b.t(), m.call("ms_now")
    ok(abs((ms1 - ms0) - (t1 - t0) * 1e3) < 5, "CPU clock moved %d ms in %.0f ms of virtual time" % (ms1 - ms0, (t1 - t0) * 1e3), bad)
    t = s.cmd("lftime status"); ok("lftime: idle" in t, "console: %s" % t[:200], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, clock_ms=ms1 - ms0, virtual_ms=round((t1 - t0) * 1e3, 1))


@test
def t_fw_console():
    """`lftime` without a receiver that can be tuned: usage, idle status, help line; with ICOM's firmware in the sub-CPU the
    FPGA gets no tuning word - refused in words, everything off again, the RTC untouched"""
    s = new(stock_sub=True); bad = []; b = s.board
    t = s.cmd("lftime"); ok("usage: lftime dcf77|eczas start [seconds] | lftime stop | lftime status | lftime sync dcf77|eczas [timeout s]" in t, "usage: %s" % t, bad)
    t = s.cmd("help"); ok("lftime <subcommand>" in t, "help", bad)
    t = s.cmd("lftime status"); ok("lftime: idle" in t and "dcf77 time: none decoded yet" in t and "eczas time: none decoded yet" in t, "status: %s" % t, bad)
    t = s.cmd("lftime stop"); ok("nothing is being decoded" in t, "stop: %s" % t, bad)
    t = s.cmd("lftime sync foo"); ok("usage" in t, "bad source: %s" % t, bad)
    t = s.cmd("lftime sync eczas 2"); ok("usage" in t, "bad time-out: %s" % t, bad)
    t = s.cmd("lftime delay 1500"); ok("1500 us" in t, "delay: %s" % t, bad)
    t = s.cmd("lftime delay 0"); ok(" 0 us" in t, "delay 0: %s" % t, bad)
    # Since 2026-12-07 the receiver is tuned with ICOM's sub firmware too (in its operate mode, m_ifdsp.c): a run starts.
    # No signal on this rig: it decodes nothing, ends in words, gives the receiver back, the RTC stays untouched.
    t = s.cmd("lftime eczas start"); ok("decoding in the background" in t and "receiver USB 224000 Hz" in t, "stock sub firmware: %s" % t, bad)
    t = s.cmd("lftime stop"); ok("FAILED" not in t and "nothing is being decoded" not in t, "stop of the run: %s" % t, bad)
    t = s.cmd("lftime sync dcf77 10"); ok("TIME-OUT: no confirmed time from dcf77 within 10 s" in t and "RTC not touched" in t and "receiver given back: off" in t,
                                          "sync, stock sub firmware: %s" % t, bad)
    ok(not b.rtc_log and s.u32("lft_rtc_sets") == 0, "RTC written", bad)
    t = s.cmd("ifdsp status"); ok("receiver is off" in t, "receiver left on: %s" % t, bad)
    t = s.cmd("rfpath"); res = t.strip().split("\n")[:2]
    end(s, bad)
    return dict(passed=not bad, bad=bad)

@test
def t_fw_eczas_sync():
    """`lftime sync eczas` from a receiver that is off: tuned to 224.000 kHz USB FIL3 AGC slow, three agreeing frames, the RTC
    written with the right second at the start of that second (+-50 ms), receiver / band path / rails off again; the
    time-source functions give the same time; afterwards `lftime status` still has it"""
    s = new(); bad = []; b = s.board
    U0 = g.epoch(2026, 12, 6, 15, 30, 1) + 0.37
    sc = Scene(s, {"eczas": g.Eczas(U0)})
    s.cmd("gps tz 60")
    t = s.cmd("lftime sync eczas 60")
    ok("receiver USB 224000 Hz FIL3 AGC slow" in t and "before: off" in t, "start text: %s" % t[:300], bad)
    ok(t.count("waits for agreement") == 2 and "third agreeing frame - clock set" in t and "eczas time confirmed after" in t, "frames: %s" % t, bad)
    ok("RTC set to 2026-12-06 16:30:" in t and "RTC = UTC +60 min" in t and "receiver given back: off" in t, "end text: %s" % t[-400:], bad)
    off = rtc_check(s, U0, 60, bad, "eczas")
    m = re.search(r"confirmed after (\d+\.\d) s", t)
    words = [w for w in ti.wire(s) if w >> 24 == 0x13]
    ok(words and (words[-1] & 0xFFFFFF) * 100 == 224000, "dial words: %s" % ti.hx(words[-3:]), bad)
    ok(b.sub.fp_words[-1:] == [224000], "FPGA tuning word %s" % b.sub.fp_words[-2:], bad)
    t2 = s.cmd("ifdsp status"); ok("receiver is off" in t2, "receiver not off: %s" % t2[:100], bad)
    t2 = s.cmd("rfpath"); ok("off" in t2.lower() or "idle" in t2.lower(), "band path: %s" % t2[:200], bad)
    r, utc, tick, sub, q, fl, tz, live, ms = fix_of(s, 2)
    e = utc + (ms - tick) / 1000.0 - (U0 + b.t())
    ok(r == 1 and live == 0 and tz == 1 and fl == 0 and q >= 50 and abs(e) < 0.05, "lftime_get: r %d live %d tz %d flags %x q %d, error %.1f ms" % (r, live, tz, fl, q, e * 1e3), bad)
    ok(fix_of(s, 1)[0] == 0, "dcf77 has a time", bad)
    t3 = s.cmd("lftime status")
    m3 = re.search(r"eczas time: UTC (\d+)-(\d+)-(\d+) (\d+):(\d+):(\d+) now by the CPU clock", t3)
    ok("lftime: idle" in t3 and m3 is not None and abs(g.epoch(*map(int, m3.groups())) - (U0 + b.t())) < 2 and "legal time UTC+1 h" in t3 and "flags: none" in t3,
       "status afterwards: %s" % t3, bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, rtc_sec_write_after_second_ms=off and round(off * 1e3, 2), api_err_ms=round(e * 1e3, 2), confirmed_after_s=m and m.group(1),
                virtual_s=round(b.t(), 1))

@test
def t_fw_background_restore():
    """`lftime eczas start` with the receiver ON (7.074 MHz USB FIL2, AGC fast, NB on, squelch, 40 m band path with pre-amplifier 1):
    decoded in the background, `lftime status` shows carrier, frames, the confirmed clock and the live time; `lftime stop`
    gives the receiver back word for word and the band path with its pre-amplifier; any other command line ends the decoding
    the same way; the time limit ends it by itself"""
    s = new(); bad = []; b = s.board
    U0 = g.epoch(2027, 7, 14, 9, 58, 40) + 0.81            # summer: the station says UTC+2
    sc = Scene(s, {"eczas": g.Eczas(U0, tzc=1)})
    s.cmd("band 7.074"); s.cmd("preamp 1"); s.cmd("ifdsp on 7074000 usb 2"); s.cmd("ifdsp agc fast"); s.cmd("ifdsp nb on 80"); s.cmd("ifdsp sql 30")
    st0 = ti_state(s); rf0 = rfp(s); fp0 = b.sub.fp_words[-1]
    ok("band row" in rf0 and fp0 == 7074000, "set-up: %s / %s" % (rf0[:80], fp0), bad)
    t = s.cmd("lftime eczas start 60")
    ok("before: 7074000 Hz USB FIL2" in t and "in the background for 60 s" in t, "start: %s" % t, bad)
    ok(b.rxm.dial() == 224000 and b.rxm.tuned() == 224000 and b.rxm.passband() == (600, 2400), "receiver while decoding: dial %s tuned %s pass-band %s" %
       (b.rxm.dial(), b.rxm.tuned(), b.rxm.passband()), bad)
    s.run_for(4.0)
    t = s.cmd("lftime status"); ok("eczas (e-CzasPL, carrier 225000 Hz) decoding for" in t and "clock: not confirmed yet" in t and "eczas time: none decoded yet" in t, "early status: %s" % t, bad)
    s.run_for(9.5)
    t = s.cmd("lftime status")
    m = re.search(r"carrier tone (-?\d+) dBFS, C/N0 (\d+) dB-Hz, (\d+\.\d+) Hz, carrier loop: TRACK", t)
    ok(m is not None and -14 <= int(m.group(1)) <= -10 and int(m.group(2)) >= 40 and abs(float(m.group(3)) - 1000) < 0.3, "carrier line: %s" % t, bad)
    ok(re.search(r"frames: [3-5] good, \d+ bad, 0 by the expected frame, 0 not plausible, 0 refused by the clock", t) is not None, "frames line: %s" % t, bad)
    ok("clock: CONFIRMED by three agreeing frames" in t, "clock line: %s" % t, bad)
    m = re.search(r"eczas time: UTC (\d+)-(\d+)-(\d+) (\d+):(\d+):(\d+)\.\d now \(second decoded 0\.\d s ago\), legal time UTC\+2 h, quality (\d+), flags: summer-time zone-change-announced", t)
    ok(m is not None and abs(g.epoch(*map(int, m.groups()[:6])) - (U0 + b.t())) < 1.5, "live time line: %s" % t, bad)
    r, utc, tick, sub, q, fl, tz, live, ms = fix_of(s, 2)
    e = utc + (ms - tick) / 1000.0 - (U0 + b.t())
    ok(r == 1 and live == 1 and tz == 2 and fl == 0x09 and abs(e) < 0.05, "lftime_get while decoding: r %d live %d tz %d flags %x error %.1f ms" % (r, live, tz, fl, e * 1e3), bad)
    t = s.cmd("lftime stop"); ok("eczas stopped after" in t and "receiver given back: 7074000 Hz USB FIL2" in t, "stop: %s" % t, bad)
    st1 = ti_state(s); rf1 = rfp(s)
    ok(st1 == st0, "receiver words differ after stop: %s" % {"%02x" % k: ("%08x" % st0.get(k, 0), "%08x" % st1.get(k, 0)) for k in set(st0) | set(st1) if st0.get(k) != st1.get(k)}, bad)
    ok(rf1 == rf0 and b.sub.fp_words[-1] == 7074000, "band path / tuning word after stop: %s | %s" % (rf1[:200], b.sub.fp_words[-1]), bad)
    t = s.cmd("ifdsp status"); ok("7074000 Hz USB FIL2" in t and "AGC fast" in t and "NB 1/80" in t, "ifdsp status after stop: %s" % t[:300], bad)
    ok(not b.rtc_log, "background decoding wrote the RTC", bad)
    # any other command line ends it
    s.cmd("lftime eczas start 0"); s.run_for(2.0)
    t = s.cmd("ifdsp smeter"); ok("lftime: decoding of eczas ended by this command; receiver given back: 7074000 Hz USB FIL2" in t, "other command: %s" % t, bad)
    ok(ti_state(s) == st0 and rfp(s) == rf0, "state after the other command", bad)
    t = s.cmd("lftime status"); ok("lftime: idle" in t and "eczas time: UTC" in t and "by the CPU clock" in t, "status after: %s" % t, bad)
    # the limit
    s.cmd("lftime eczas start 3"); s.run_for(1.0); ok(b.rxm.dial() == 224000, "not running", bad)
    s.run_for(3.0); ok(b.rxm.dial() == 7074000 and ti_state(s) == st0, "limit: still running or receiver not back", bad)
    t = s.cmd("lftime stop"); ok("nothing is being decoded" in t, "after the limit: %s" % t, bad)
    s.cmd("ifdsp off"); s.cmd("rfoff")
    end(s, bad)
    return dict(passed=not bad, bad=bad, api_err_ms=round(e * 1e3, 2))

@test
def t_fw_timeout_restore():
    """no usable time: (a) no signal at all, (b) valid frames whose number never advances, (c) frames with a wrong CRC - `lftime
    sync` ends with TIME-OUT, the RTC is not written, and the receiver is as before: off when it was off, on its frequency with
    its settings when it was on"""
    s = new(); bad = []; b = s.board; res = {}
    U0 = g.epoch(2026, 12, 6, 15, 30, 1) + 0.5
    sc = Scene(s, {}, noise=0.02)
    t = s.cmd("lftime sync eczas 6"); res["no signal"] = t.strip().split("\n")[-2:]
    ok("TIME-OUT: no confirmed time from eczas within 6 s (frames: 0 good" in t and "RTC not touched" in t and "receiver given back: off" in t, "(a) off before: %s" % t, bad)
    ok("receiver is off" in s.cmd("ifdsp status") and "idle" in s.cmd("rfpath"), "(a) receiver / path not off", bad)
    s.cmd("band 14.1"); s.cmd("ifdsp on 14100000 cw 3"); s.cmd("ifdsp agc mid"); st0 = ti_state(s); rf0 = rfp(s)
    t = s.cmd("lftime sync dcf77 6")
    ok(re.search(r"TIME-OUT: no confirmed time from dcf77 within 6 s \(second marks not found, depth \d+ %, minutes: 0 good, 0 bad", t) and "receiver given back: 14100000 Hz CW FIL3" in t, "(a) on before: %s" % t, bad)
    st1 = ti_state(s); rf1 = rfp(s)
    ok(st1 == st0 and rf1 == rf0 and b.sub.fp_words[-1] == 14100000, "(a) receiver not as before: %s | %s | %s" %
       ({"%02x" % k: ("%08x" % st0.get(k, 0), "%08x" % st1.get(k, 0)) for k in set(st0) | set(st1) if st0.get(k) != st1.get(k)}, rf1 == rf0, b.sub.fp_words[-2:]), bad)
    n0 = int(U0 // 3)
    sc = Scene(s, {"eczas": g.Eczas(U0, n3_of=lambda n: n0)})
    t = s.cmd("lftime sync eczas 16"); res["frozen"] = t.strip().split("\n")[-2:]
    ok("TIME-OUT" in t and re.search(r"frames: [3-5] good", t) is not None and t.count("waits for agreement") >= 3 and "clock set" not in t, "(b): %s" % t, bad)
    ok(ti_state(s) == st0 and rfp(s) == rf0, "(b) receiver not as before", bad)
    sc = Scene(s, {"eczas": g.Eczas(U0, bad=lambda bits, n3: bits[:88] + [1 - x for x in bits[88:]])})
    t = s.cmd("lftime sync eczas 16"); res["crc"] = t.strip().split("\n")[-2:]
    ok("TIME-OUT" in t and "clock set" not in t and re.search(r"frames: [01] good, [3-9] bad", t) is not None, "(c): %s" % t, bad)
    ok(ti_state(s) == st0 and rfp(s) == rf0, "(c) receiver not as before", bad)
    ok(not b.rtc_log and s.u32("lft_rtc_sets") == 0 and not [w for w in b.rtc.writes], "RTC written: %s" % b.rtc.writes[:4], bad)
    ok(fix_of(s, 2)[0] == 0 and fix_of(s, 1)[0] == 0, "a time is offered to the selector", bad)
    s.cmd("ifdsp off"); s.cmd("rfoff")
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_fw_eczas_noise_offset():
    """e-CzasPL with noise (C/N0 about 41 dB-Hz) and the carrier 14 Hz off (tone 1014 Hz): time confirmed, RTC right"""
    s = new(); bad = []; b = s.board
    U0 = g.epoch(2026, 3, 2, 23, 59, 31) + 0.93            # over midnight UTC
    sc = Scene(s, {"eczas": g.Eczas(U0)}, level=0.12, noise=0.117, df=14.0)
    t = s.cmd("lftime sync eczas 90")
    ok("clock set" in t and "RTC set to 2026-03-0" in t and "RTC = UTC +0 min" in t, "sync: %s" % t[-500:], bad)
    off = rtc_check(s, U0, 0, bad, "eczas noise + offset")
    m = re.search(r"confirmed after (\d+\.\d) s", t)
    end(s, bad)
    return dict(passed=not bad, bad=bad, rtc_sec_write_after_second_ms=off and round(off * 1e3, 2), confirmed_after_s=m and m.group(1), frames=t.count("lftime: frame"))

@test
def t_fw_dcf77_sync():
    """`lftime sync dcf77`: 76.500 kHz USB, second marks, two consecutive minutes, CEST -> UTC, the RTC written with the right
    second at its start (+-50 ms); the leap-second announcement and summer time are in the flags; receiver off again"""
    s = new(); bad = []; b = s.board
    leap = g.epoch(2028, 7, 1)                              # a leap second 2028-06-30 23:59:60 UTC is announced
    U0 = g.epoch(2028, 6, 30, 23, 10, 41) + 0.27
    sc = Scene(s, {"dcf77": g.Dcf77(U0, leap_at=leap), "eczas": g.Eczas(U0)})
    s.cmd("gps tz 120")
    t = s.cmd("lftime sync dcf77 200", insns=20_000_000_000)
    ok("dcf77 (DCF77, carrier 77500 Hz): receiver USB 76500 Hz FIL3 AGC slow" in t and "second marks found (depth 8" in t, "start: %s" % t[:500], bad)
    ok("minute 2028-06-30 23:12:00 UTC (CEST, leap second announced), 0 bits repaired: waits for the next minute" in t and
       "minute 2028-06-30 23:13:00 UTC (CEST, leap second announced), 0 bits repaired: follows the minute before - clock set" in t, "minutes: %s" % t, bad)
    ok("RTC set to 2028-07-01 01:13:0" in t and "(UTC 2028-06-30 23:13:0" in t and "receiver given back: off" in t, "end: %s" % t[-400:], bad)
    off = rtc_check(s, U0, 120, bad, "dcf77")
    ok(b.sub.fp_words[-1:] == [76500], "FPGA tuning word %s" % b.sub.fp_words[-2:], bad)
    r, utc, tick, sub, q, fl, tz, live, ms = fix_of(s, 1)
    e = utc + (ms - tick) / 1000.0 - (U0 + b.t())
    ok(r == 1 and tz == 2 and fl == 0x03 and abs(e) < 0.05, "lftime_get: r %d tz %d flags %x error %.1f ms" % (r, tz, fl, e * 1e3), bad)
    t3 = s.cmd("lftime status"); ok("dcf77 time: UTC 2028-06-30 23:1" in t3 and "flags: summer-time leap-second(+)" in t3 and "eczas time: none decoded yet" in t3, "status: %s" % t3, bad)
    ok("receiver is off" in s.cmd("ifdsp status") and "idle" in s.cmd("rfpath"), "receiver / path not off", bad)
    end(s, bad)
    m = re.search(r"confirmed after (\d+\.\d) s", t)
    return dict(passed=not bad, bad=bad, rtc_sec_write_after_second_ms=off and round(off * 1e3, 2), api_err_ms=round(e * 1e3, 2), confirmed_after_s=m and m.group(1), virtual_s=round(b.t(), 1))

def dcf_agc_run(dbm, timeout=200, flat=True, **model):
    """`lftime sync dcf77` with the carrier at `dbm` through the receiver model's AGC. flat: the receiver whose gain control
    removes the second marks (RxModel.AGC_FLAT, not ICOM's DSP); flat=False: the AGC as ICOM's IF-DSP program has it"""
    s = new(); bad = []; b = s.board
    if flat: model = dict(ti.RxModel.AGC_FLAT, **model)
    for k, v in model.items(): setattr(b.rxm, k, v)
    U0 = g.epoch(2027, 3, 9, 4, 20, 33) + 0.61
    sc = Scene(s, {"dcf77": g.Dcf77(U0)}, dbm=dbm, noise=0.0005)
    s.cmd("gps tz 60")
    t = s.cmd("lftime sync dcf77 %d" % timeout, insns=45_000_000_000)
    return s, sc, U0, t, bad

@test
def t_fw_dcf77_dsp_level():
    """DCF77 as ICOM's IF-DSP program delivers it (the live case of the shared emulator: -60 dBm, AGC slow, RF 255): the tone
    on DCX_REC is -6 dBFS peak, almost noise-free, the second marks pass the slow AGC (15 %). No gain search is needed or
    started, the marks are found in the first seconds, the time is confirmed and the RTC set; `lftime status` on the way
    names the level and the depth as they are"""
    s = new(); bad = []; b = s.board
    U0 = g.epoch(2027, 3, 9, 4, 20, 33) + 0.61
    sc = Scene(s, {"dcf77": g.Dcf77(U0)}, dbm=-60.0, noise=0.0002)
    s.cmd("gps tz 60")
    t = s.cmd("lftime dcf77 start 0"); s.run_for(12.0)
    st = s.cmd("lftime status")
    m = re.search(r"carrier tone (-?\d+) dBFS, C/N0 (\d+) dB-Hz, second marks: found, depth (\d+) %", st)
    ok(m and -7 <= int(m.group(1)) <= -5 and int(m.group(3)) >= 80 and int(m.group(2)) > 40, "status after 12 s: %s" % st, bad)
    ok(0.45 <= sc.peak <= 0.56, "tone on the wire: peak %.3f of full scale" % sc.peak, bad)
    s.cmd("lftime stop")
    t = s.cmd("lftime sync dcf77 200", insns=45_000_000_000)
    dm = re.findall(r"second marks found \(depth (\d+) %\)", t)
    ok("gain" not in t and dm and int(dm[0]) >= 80, "marks / gain lines: %s" % t[:900], bad)
    ok("time confirmed" in t and "RTC set to 2027-03-09 05:2" in t, "no time: %s" % t[-700:], bad)
    ok(not [w for w in ti.wire(s) if w >> 24 == 0x23 and (w >> 8) & 0xFF != 0xFF], "RF gain touched", bad)
    off = rtc_check(s, U0 , 60, bad, "dcf77 at the DSP's level")
    end(s, bad)
    cm = re.search(r"confirmed after (\d+\.\d) s", t)
    return dict(passed=not bad, bad=bad, status=m and m.groups(), marks_depth=dm, confirmed_after_s=cm and cm.group(1), audio_peak=round(sc.peak, 3),
                rtc_sec_write_after_second_ms=off and round(off * 1e3, 2))

@test
def t_fw_dcf77_agc():
    """a receiver whose gain control removes the second marks even with AGC slow (RxModel.AGC_FLAT; ICOM's IF-DSP program does
    NOT do this - t_fw_dcf77_dsp_level): a -60 dBm DCF77 carrier. With AGC slow / RF 255 alone this ends "second marks not
    found"; the gain search lowers the RF gain until the marks are there, the time is confirmed and the RTC set; the receiver
    is off afterwards"""
    s, sc, U0, t, bad = dcf_agc_run(-60.0)
    b = s.board
    ok("time confirmed" in t and "RTC set to 2027-03-09 05:2" in t, "no time: %s" % t[-700:], bad)
    dm = re.findall(r"second marks found \(depth (\d+) %\)", t)          # (the last one: after the search the decoder starts again)
    ok(dm and int(dm[-1]) >= 80 and "gain set: AGC fast (0.1 s), RF " in t, "depth of the marks: %s" % dm, bad)
    off = rtc_check(s, U0, 60, bad, "dcf77 through the AGC")
    ok("receiver is off" in s.cmd("ifdsp status") and "idle" in s.cmd("rfpath"), "receiver / path not off", bad)
    end(s, bad)
    g1 = re.findall(r"lftime: gain[^\r\n]*", t)
    m = re.search(r"confirmed after (\d+\.\d) s", t)
    return dict(passed=not bad, bad=bad, gain_lines=g1, marks_depth=dm, confirmed_after_s=m and m.group(1), rtc_sec_write_after_second_ms=off and round(off * 1e3, 2),
                audio_peak=round(sc.peak, 3))

@test
def t_fw_dcf77_agc_variants():
    """the gain search does not depend on the DSP's laws: (a) a DSP whose RF-gain byte does nothing while the AGC is on - the
    search goes on to AGC off and finds a gain without clipping there; (b) an AGC that lets the marks through (the 20 dB per
    time constant of the emulator's mock): no search, settings untouched; (c) a strong carrier (-30 dBm); (d) a carrier
    WITHOUT second marks: the search ends with a plain statement, the receiver's gain is put back, time-out, RTC untouched"""
    bad = []; res = {}
    s, sc, U0, t, b1 = dcf_agc_run(-60.0, timeout=290, AGC_RF_WORKS=False)       # (both passes: 45 s before the decoder starts)
    ok("the same with AGC off" in t and re.search(r"gain set: AGC off, RF \d+", t) and "RTC set to 2027-03-09" in t, "(a) %s" % t[-900:], bad)
    rtc_check(s, U0, 60, bad, "(a) RF byte dead with AGC on"); end(s, bad)
    res["rf_dead_with_agc"] = dict(gain=re.findall(r"gain set:[^\r\n]*", t), peak=round(sc.peak, 3))
    s, sc, U0, t, b1 = dcf_agc_run(-60.0, AGC_REL_DB=20.0, AGC_HOLD_S=0.0)
    ok("gain" not in t and "second marks found (depth 8" in t and "RTC set to 2027-03-09" in t, "(b) %s" % t[-900:], bad)
    ok(not [w for w in ti.wire(s) if w >> 24 == 0x23 and (w >> 8) & 0xFF != 0xFF], "(b) RF gain touched", bad)
    rtc_check(s, U0, 60, bad, "(b) slow AGC that keeps the marks"); end(s, bad)
    s, sc, U0, t, b1 = dcf_agc_run(-30.0)
    ok(re.search(r"gain set: AGC fast \(0\.1 s\), RF \d+", t) and "RTC set to 2027-03-09" in t, "(c) %s" % t[-900:], bad)
    rtc_check(s, U0, 60, bad, "(c) -30 dBm"); end(s, bad)
    res["-30 dBm"] = dict(gain=re.findall(r"gain set:[^\r\n]*", t), peak=round(sc.peak, 3))
    # (d) a plain carrier
    s = new(); b = s.board
    class Plain:
        def amp(self, t): return 1.0
        def phase(self, t): return 0.0
    for k, v in ti.RxModel.AGC_FLAT.items(): setattr(b.rxm, k, v)
    sc = Scene(s, {"dcf77": Plain()}, dbm=-60.0, noise=0.0005)
    t = s.cmd("lftime sync dcf77 75", insns=30_000_000_000)
    ok("RF gain search" in t and "gain search ended: the tone followed the RF gain down 25 dB (linear receiver) and has no second marks: not in the signal" in t,
       "(d) search: %s" % t[:1500], bad)
    ok("TIME-OUT" in t and "second marks not found" in t and "RTC not touched" in t and "receiver given back: off" in t, "(d) end: %s" % t[-500:], bad)
    w23 = [w for w in ti.wire(s) if w >> 24 == 0x23]
    ok(w23 and w23[-1] & 0xFFFF == 0xFF0C and not b.rtc_log, "(d) last word 23 %s, RTC writes %s" % (ti.hx(w23[-2:]), b.rtc_log), bad)
    end(s, bad)
    res["no marks"] = re.findall(r"gain search ended[^\r\n]*", t)
    return dict(passed=not bad, bad=bad, res=res)

@test
def t_fw_dcf77_gain_cmd():
    """`lftime gain off` (AGC slow, RF 255, no search): with the receiver whose gain control removes the marks (RxModel.AGC_FLAT)
    it ends "second marks not found" (depth 20 %: that model's static compression leaves 2 dB of each mark); `lftime gain
    <rf> off` fixes a setting; the receiver the operator had (RF gain 200, AGC mid) comes back word for word"""
    s = new(); bad = []; b = s.board
    for k, v in ti.RxModel.AGC_FLAT.items(): setattr(b.rxm, k, v)
    U0 = g.epoch(2027, 3, 9, 4, 20, 33) + 0.61
    sc = Scene(s, {"dcf77": g.Dcf77(U0)}, dbm=-60.0, noise=0.0005)
    t = s.cmd("lftime gain off"); ok("gain off" in t, "gain off: %s" % t, bad)
    t = s.cmd("lftime sync dcf77 25", insns=30_000_000_000)
    m = re.search(r"second marks not found, depth (\d+) %.*carrier tone (-?\d+) dBFS", t)
    ok("TIME-OUT" in t and m and int(m.group(1)) <= 25 and -26 <= int(m.group(2)) <= -22 and "gain search" not in t, "gain off: %s" % t[-500:], bad)
    res = dict(defect=m and "depth %s %%, tone %s dBFS" % m.groups())
    t = s.cmd("lftime gain 300"); ok("usage" in t, "bad value: %s" % t, bad)
    t = s.cmd("lftime gain 96 off"); ok("fixed for DCF77: RF 96, AGC off" in t, "gain fixed: %s" % t, bad)
    s.cmd("band 7.074"); s.cmd("ifdsp on 7074000 usb 2"); s.cmd("ifdsp rf 200"); s.cmd("ifdsp agc off"); s.cmd("ifdsp agc mid")     # (word 00 sent again: without the one-time bit 9 of the start)
    st0 = ti_state(s)
    sc.peak = 0.0
    t = s.cmd("lftime dcf77 start 0"); s.run_for(8.0)
    w23 = [w for w in ti.wire(s) if w >> 24 == 0x23]; w00 = [w for w in ti.wire(s) if w >> 24 == 0x00]
    ok(w23[-1] >> 8 & 0xFF == 96 and not w00[-1] & 0x100, "fixed gain on the wire: %s %s" % (ti.hx(w23[-1:]), ti.hx(w00[-1:])), bad)
    t = s.cmd("lftime status")
    m = re.search(r"second marks: found, depth (\d+) %", t)
    ok(m and int(m.group(1)) >= 75 and "gain: AGC off, RF 96 (fixed by `lftime gain`)" in t, "status with the fixed gain: %s" % t, bad)
    res["fixed 96 / AGC off"] = dict(depth=m and m.group(1), peak=round(sc.peak, 3))
    t = s.cmd("lftime stop")
    st1 = ti_state(s)
    ok(st1 == st0, "receiver words differ after stop: %s" % {"%02x" % k: ("%08x" % st0.get(k, 0), "%08x" % st1.get(k, 0)) for k in set(st0) | set(st1) if st0.get(k) != st1.get(k)}, bad)
    t = s.cmd("ifdsp status"); ok("RF 200" in t and "AGC mid" in t, "ifdsp status after: %s" % t[:300], bad)
    t = s.cmd("lftime gain auto"); ok("gain auto" in t, "gain auto: %s" % t, bad)
    s.cmd("ifdsp off"); s.cmd("rfoff")
    end(s, bad)
    return dict(passed=not bad, bad=bad, res=res)


# ====================================================================================================== time-source selector
def lf_due(s, ms=0):
    """the selector's next long-wave run is due in `ms` (time_lf_st.due_ms, offset 8, against tk_mono_ms())"""
    now = s.m.call("ms_now")
    s.m.uc.mem_write(s.syms["time_lf_st"] + 8, struct.pack("<q", now + ms))

def running(s): return s.m.call("lftime_running")
def tags(b, since=0): return [v for r, v in b.rtc.writes[since:] if r == 0x20]
def tl(t, key): return [l.strip() for l in t.replace("\r", "").split("\n") if key in l]

@test
def t_fw_time_source_eczas():
    """`time source eczas`: the long-wave signal as the selector's only writer. On demand: a run of the receiver a few seconds
    after it is selected - RTC set at the start of the right second, noted as e-CzasPL in `time status`, receiver off again;
    `time status` lists all five sources and does not end the run; the run is DEFERRED while the operator has the receiver
    on, ended by any other console line (and deferred), started again when the receiver is idle; `time lf sync` is refused
    while the receiver is in use, `force` borrows it and gives it back word for word; changing the source ends a run"""
    s = new(); bad = []; b = s.board
    U0 = g.epoch(2026, 12, 6, 15, 30, 1) + 0.37
    sc = Scene(s, {"eczas": g.Eczas(U0), "dcf77": g.Dcf77(U0)})
    s.cmd("gps tz 60")
    t = s.cmd("time status")
    ok(all(len(tl(t, "time: source %s:" % n)) == 1 for n in ("GPS", "NTP", "chrony", "DCF77", "e-CzasPL")), "five sources: %s" % t, bad)
    ok("source DCF77: on demand; not used by itself" in t and "last run: none" in t and "source GPS: time not valid: receiver off; last: none" in t
       and "source chrony: not running; last: none" in t and "source NTP: no WLAN link; last: none" in t, "source lines at start: %s" % t, bad)
    t = s.cmd("time source eczas")
    ok("time source eczas (only the long-wave time signal e-CzasPL sets the RTC: a run of the receiver when it is idle), every 24 h" in t, "select: %s" % t, bad)
    t = s.cmd("gps rtc"); ok("auto off" in t, "GPS writer still on: %s" % t, bad)
    s.run_for(9.0)
    t = s.cmd("time status")
    ok("active now: e-CzasPL (on demand" in t and "source e-CzasPL: on demand; a run is in progress (receiver borrowed)" in t, "status during the run: %s" % t, bad)
    ok(running(s) == 2, "`time status` ended the run (running %s)" % running(s), bad)
    s.run_for(12.0)
    off = rtc_check(s, U0, 60, bad, "time source eczas")
    t = s.cmd("time status")
    ok("RTC last set by e-CzasPL (three agreeing frames after" in t and "0 by DCF77, 1 by e-CzasPL" in t, "status after the run: %s" % t, bad)
    l = tl(t, "source e-CzasPL:")[0]
    ok("next run in" in l and "last run: RTC set" in l and "RTC set, time confirmed after" in l, "source line: %s" % l, bad)
    m = re.search(r"next run in (\d+) s", l); ok(m and 86300 < int(m.group(1)) <= 86400, "next run: %s" % l, bad)
    ok("receiver is off" in s.cmd("ifdsp status") and "idle" in s.cmd("rfpath"), "receiver / path not off after the run", bad)
    m = re.search(r"clock (\d+)-(\d+)-(\d+) (\d+):(\d+):(\d+) UTC", t)
    ok(m and abs(g.epoch(*map(int, m.groups())) - (U0 + b.t())) < 2.5, "software clock not stepped: %s" % tl(t, "clock"), bad)
    # deferred while the operator has the receiver
    s.cmd("band 7.074"); s.cmd("ifdsp on 7074000 usb 2"); st0 = ti_state(s); rf0 = rfp(s)
    lf_due(s); s.run_for(3.0)
    ok(running(s) == 0 and b.rxm.dial() == 7074000 and len(b.rtc_log) == 1, "a run started although the receiver is on", bad)
    t = s.cmd("time status"); ok("source e-CzasPL: on demand; run DEFERRED: the receiver is on" in t, "deferred: %s" % tl(t, "source e-CzasPL"), bad)
    # typed: refused, then forced
    t = s.cmd("time lf sync"); ok("REFUSED: the receiver is on" in t and "force" in t, "typed without force: %s" % t, bad)
    b.rtc_log.clear(); b.rtc_sec.clear()
    t = s.cmd("time lf sync force"); ok("long-wave run of eczas started (forced)" in t, "forced: %s" % t, bad)
    s.run_for(14.0)
    rtc_check(s, U0, 60, bad, "time lf sync force")
    ok(ti_state(s) == st0 and rfp(s) == rf0 and b.sub.fp_words[-1] == 7074000, "receiver not given back as it was after the forced run", bad)
    t = s.cmd("time status"); ok("0 by DCF77, 2 by e-CzasPL" in t, "counts: %s" % tl(t, "RTC written"), bad)
    # idle again: the deferred run starts; another console line ends it and defers it; `time source off` ends one too
    s.cmd("ifdsp off"); s.cmd("rfoff"); b.rtc_log.clear(); b.rtc_sec.clear()
    lf_due(s); s.run_for(3.0); ok(running(s) == 2, "the deferred run did not start when the receiver was idle", bad)
    t = s.cmd("ifdsp status"); ok("lftime: decoding of eczas ended by this command; receiver given back: off" in t and "receiver is off" in t, "other command: %s" % t, bad)
    t = s.cmd("time status"); ok("run DEFERRED: the console was used" in t and "last run: ended by the operator" in t, "after the other command: %s" % tl(t, "source e-CzasPL"), bad)
    lf_due(s); s.run_for(3.0); ok(running(s) == 2, "no new run", bad)
    # `lftime stop` ends a selector run for good as well: deferred a minute, not started again at once
    t = s.cmd("lftime stop"); s.run_for(3.0)
    ok("eczas stopped after" in t and running(s) == 0, "lftime stop during a selector run: %s (running %s)" % (t, running(s)), bad)
    t = s.cmd("time status"); ok("run DEFERRED: the console was used" in t and "ended by lftime stop" in t, "after lftime stop: %s" % tl(t, "source e-CzasPL"), bad)
    lf_due(s); s.run_for(3.0); ok(running(s) == 2, "no new run after lftime stop", bad)
    t = s.cmd("time source off"); s.run_for(1.0)
    ok("time source off" in t and "receiver is off" in s.cmd("ifdsp status") and not b.rtc_log, "source off during a run: %s" % t, bad)
    lf_due(s); s.run_for(3.0); ok("receiver is off" in s.cmd("ifdsp status") and not b.rtc_log, "a run with the source off", bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, rtc_sec_write_after_second_ms=off and round(off * 1e3, 2))

@test
def t_fw_time_auto_lf():
    """`time source auto`: long-wave is NOT used unless `time lf` enables it; then it is the fallback - a run only while neither
    GPS nor the network can set the RTC, and when its time is confirmed it writes only if that is still so (one writer:
    GPS that became valid during the run keeps the RTC)"""
    s = new(); bad = []; b = s.board
    U0 = g.epoch(2027, 7, 14, 9, 58, 40) + 0.81
    sc = Scene(s, {"eczas": g.Eczas(U0)})
    t = s.cmd("time source auto"); ok("time source auto (GPS while its time is valid, otherwise the NTP client)" in t and "long-wave" not in t, "auto: %s" % t, bad)
    s.run_for(12.0)
    ok(not b.sub.fp_words and not b.rtc.writes, "auto used the long-wave signal without `time lf`: %s" % b.sub.fp_words, bad)
    t = s.cmd("time lf"); ok("lf: off" in t, "time lf: %s" % t, bad)
    t = s.cmd("time lf nonsense"); ok("usage" in t, "bad word: %s" % t, bad)
    t = s.cmd("time lf eczas 6"); ok("long-wave fallback eczas, interval 6 h" in t and "only while neither GPS nor the network can" in t, "time lf eczas: %s" % t, bad)
    t = s.cmd("time status")
    ok("long-wave eczas every 6 h while neither can and the receiver is idle" in t and "active now: e-CzasPL (long-wave fallback" in t, "status: %s" % t, bad)
    s.run_for(21.0)
    ok(len(b.rtc_log) == 1 and tags(b) == [0xAA], "fallback run: RTC writes %s tags %s" % (b.rtc_log, tags(b)), bad)
    t = s.cmd("time status"); ok("RTC last set by e-CzasPL" in t and "1 by e-CzasPL" in t, "after the fallback run: %s" % t, bad)
    m = re.search(r"next run in (\d+) s", tl(t, "source e-CzasPL:")[0]); ok(m and 21500 < int(m.group(1)) <= 21600, "interval: %s" % tl(t, "source e-CzasPL:"), bad)
    # GPS valid: it sets the RTC, the fallback is not needed
    s.cmd("gps on"); s.run_for(4.0); w0 = len(b.rtc.writes)
    lf_due(s); s.run_for(3.0)
    t = s.cmd("time status")
    ok("active now: GPS" in t and "source e-CzasPL: on demand; fallback not needed now: GPS can set the RTC" in t and running(s) == 0, "GPS valid: %s" % t, bad)
    s.run_for(60.0); ok(0xAA not in tags(b, w0) and 0xCC in tags(b), "writers with GPS valid: %s" % tags(b), bad)
    # the GPS fix is lost: a run starts; the fix comes back during it: the confirmed time is NOT written (one writer)
    b.gps.fix = False; s.run_for(4.0); lf_due(s); s.run_for(3.0); ok(running(s) == 2, "no fallback run after the GPS fix was lost", bad)
    w0 = len(b.rtc.writes); b.gps.fix = True
    s.run_for(4.0); t = s.cmd("time status")                    # (a `time` line: the run goes on)
    ok(running(s) == 2 and "a run is in progress" in t, "run ended early: %s" % tl(t, "source e-CzasPL"), bad)
    s.run_for(14.0)
    t = s.cmd("time status"); l = tl(t, "source e-CzasPL:")[0]
    ok("last run: ok, RTC left alone" in l and "RTC left to GPS" in l and 0xAA not in tags(b, w0), "GPS back during the run: %s, tags %s" % (l, tags(b, w0)), bad)
    ok("receiver is off" in s.cmd("ifdsp status") and "idle" in s.cmd("rfpath"), "receiver / path not off", bad)
    # auto chrony: one writer, the chrony-style client - the fallback is not used
    t = s.cmd("time source auto chrony"); t = s.cmd("time lf"); ok("NOT used now" in t, "auto chrony: %s" % t, bad)
    lf_due(s); s.run_for(3.0); ok(running(s) == 0, "a long-wave run under auto chrony", bad)
    s.cmd("time source off"); s.cmd("gps off")
    end(s, bad)
    return dict(passed=not bad, bad=bad, last=l)

@test
def t_fw_time_source_dcf77():
    """`time source dcf77` with a receiver whose gain control removes the marks (RxModel.AGC_FLAT, -60 dBm): the selector's run
    finds the gain, confirms the time from two minutes and sets the RTC - noted as DCF77 with the marks' depth and the RF gain;
    receiver off again"""
    s = new(); bad = []; b = s.board
    for k, v in ti.RxModel.AGC_FLAT.items(): setattr(b.rxm, k, v)
    U0 = g.epoch(2027, 3, 9, 4, 20, 33) + 0.61
    sc = Scene(s, {"dcf77": g.Dcf77(U0)}, dbm=-60.0, noise=0.0005)
    s.cmd("gps tz 60")
    t = s.cmd("time source dcf77"); ok("time source dcf77 (only the long-wave time signal DCF77 sets the RTC" in t, "select: %s" % t, bad)
    s.run_for(40.0)
    t = s.cmd("lftime status"); ok("gain: AGC fast (0.1 s), RF" in t and "found by search" in t and "second marks: found" in t, "lftime status during the run: %s" % t, bad)
    for i in range(40):
        if b.rtc_log: break
        s.run_for(5.0)
    off = rtc_check(s, U0, 60, bad, "time source dcf77")
    s.run_for(1.0); t = s.cmd("time status")
    m = re.search(r"RTC last set by DCF77 \(two consecutive minutes after (\d+)\.\d s, marks (\d+) %, RF (\d+)\)", t)
    ok(m and int(m.group(2)) >= 70 and int(m.group(3)) < 255 and "1 by DCF77, 0 by e-CzasPL" in t and "active now: DCF77" in t, "status: %s" % t, bad)
    ok("last run: RTC set" in tl(t, "source DCF77:")[0], "source line: %s" % tl(t, "source DCF77:"), bad)
    ok("receiver is off" in s.cmd("ifdsp status") and "idle" in s.cmd("rfpath"), "receiver / path not off", bad)
    s.cmd("time source off")
    end(s, bad)
    return dict(passed=not bad, bad=bad, rtc_sec_write_after_second_ms=off and round(off * 1e3, 2), status=m and m.group(0), virtual_s=round(b.t(), 1))

@test
def t_fw_recording():
    """the owner's IC-705 recording of e-CzasPL (ferrite antenna, 2026-09-26 21:47:46 UTC) played on the audio wire: the
    firmware confirms the time from three frames of the real signal and sets the RTC to the recording's second"""
    p = os.path.join(REF, "rec", "ic705_ferrite_20260926_214746.wav")
    if not os.path.exists(p): return dict(passed=True, skipped="build/diag_lftime_ref/rec missing: run emu/diag/m_lftime_ref/build.sh")
    s = new(); bad = []; b = s.board
    tape = Tape(s, rec("ic705_ferrite_20260926_214746"), g.epoch(2026, 9, 26, 21, 47, 46))
    s.cmd("gps tz 120")
    t = s.cmd("lftime sync eczas 100", insns=20_000_000_000)
    fr = re.findall(r"frame 2026-09-26 (21:4\d:\d\d) UTC \(N (\d+)\)", t)
    # Which of the recording's 12 frames (N 281258159.., one per 3 s from 21:47:57) pass through the firmware's audio path is
    # not fixed: those after the first are at 4..14 dB SNR, and a 0.3 ms shift of the tape against the receiver start turns
    # 159/161/166 into 159/166/168 (measured 2026-12-08, after changes of the receiver start-up timing). What must hold: the first
    # frame is found, every frame decoded is one of the recording's, with the time that belongs to its N, in order.
    def secs(x): h, m_, s_ = map(int, x.split(":")); return h * 3600 + m_ * 60 + s_
    ok(len(fr) >= 3 and fr[0][1] == "281258159" and all(281258159 <= int(n) <= 281258170 and secs(x) - secs("21:47:57") == 3 * (int(n) - 281258159) for x, n in fr)
       and [int(n) for x, n in fr] == sorted(set(int(n) for x, n in fr)) and "third agreeing frame - clock set" in t, "frames: %s" % fr, bad)
    ok(len(b.rtc_log) == 1, "RTC writes %s" % b.rtc_log, bad)
    e = None
    if len(b.rtc_log) == 1:
        tw, val = b.rtc_sec[0]
        e = val - 7200 - (tape.utc(tw) + g.E2000)           # against the time in the file name (whole seconds: +-1 s is all it can say)
        ok(abs(e) < 1.0, "RTC is %.2f s from the recording's time" % e, bad)
    ok("RTC set to 2026-09-26 23:48:2" in t and "receiver given back: off" in t, "end: %s" % t[-300:], bad)
    end(s, bad)
    return dict(passed=not bad, bad=bad, frames=fr[:4], rtc_minus_file_name_s=e and round(e, 3), virtual_s=round(b.t(), 1))

@test
def t_fw_cpu_load():
    """the cost of decoding: instructions the image executes per 50 ms set of audio (400 samples) in the two decoders'
    sample paths and for one e-CzasPL frame decode, counted on the emulated CPU - the figures behind M_LFTIME.md section 3"""
    from unicorn import UC_HOOK_CODE
    s = new(); bad = []; m = s.m
    base = 0x20600000                                       # module AUDIO's capture buffer: free RAM while no recording runs
    cnt = [0]
    def count(fn, *a):
        cnt[0] = 0
        h = m.uc.hook_add(UC_HOOK_CODE, lambda uc, addr, size, ud: addr != 0x209E0000 and cnt.__setitem__(0, cnt[0] + 1))     # (not the return stub)
        try: m.call(fn, *a, max_seconds=300)
        finally: m.uc.hook_del(h)
        return cnt[0]
    def put(x): m.uc.mem_write(base + 0x10000, g.raw(x))
    res = {}
    U = U_WINTER + 0.25
    x = g.audio(g.Eczas(U, bad=lambda b, n3: b if n3 % 2 else b[:40] + [1 - v for v in b[40:52]] + b[52:]), 16, level=4000, noise=1500)
    m.call("ecz_rx_init", base)
    n = []; dec = {}
    for k in range(0, len(x), 400):
        put(x[k:k + 400]); c = count("ecz_rx_samples", base, base + 0x10000, 400)
        if k >= 8000: n.append(c)
        m.uc.mem_write(base + 0x20000, bytes(4))
        c = count("ecz_rx_work", base, base + 0x20000); kind = m.mem(base + 0x20000, 1)[0]
        if kind: dec.setdefault({1: "decoded", 3: "not decodable (all retries)"}.get(kind, "other"), []).append(c)
    res["eczas per set"] = dict(mean=sum(n) // len(n), max=max(n))
    res["eczas frame decode"] = {k: max(v) for k, v in dec.items()}
    ok("decoded" in dec and "not decodable (all retries)" in dec, "frames seen: %s" % dec, bad)
    x = g.audio(g.Dcf77(U), 6); m.call("dcf_rx_init", base)
    n = []
    for k in range(0, len(x), 400):
        put(x[k:k + 400]); c = count("dcf_rx_samples", base, base + 0x10000, 400)
        if k >= 24000: n.append(c)
    res["dcf77 per set"] = dict(mean=sum(n) // len(n), max=max(n))
    # share of the 384 MHz CPU at 2 cycles per instruction, 20 sets a second
    for k in ("eczas per set", "dcf77 per set"):
        res[k]["cpu_percent_at_2_cycles_per_insn"] = round(res[k]["mean"] * 20 * 2 / 384e6 * 100, 2)
        ok(res[k]["max"] * 2 < 384e6 * 0.010, "%s: a set takes more than 10 ms of CPU: %s" % (k, res[k]), bad)
    ok(max(res["eczas frame decode"].values()) * 2 < 384e6 * 0.5, "frame decode too long: %s" % res["eczas frame decode"], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res=res)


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
        st = "SKIP" if res[n].get("skipped") else "PASS" if res[n].get("passed") else "FAIL"
        print("%s m_lftime/%-28s %s" % (st, n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:2400]))
        sys.stdout.flush()
    nskip = sum(1 for r in res.values() if r.get("skipped"))
    print("TOTAL m_lftime: %d/%d passed%s" % (sum(1 for r in res.values() if r.get("passed")), len(res), " (%d skipped)" % nskip if nskip else ""))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
