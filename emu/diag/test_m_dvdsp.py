#!/usr/bin/env python3
"""Emulation tests of the module DV-DSP (main/diag/m_dvdsp.c, m_dvdsp_t.c; group m_dvdsp, console `dv ...`).

    scripts/dk.sh test python3 emu/diag/test_m_dvdsp.py [test ...]

Two peers on RSPI0 (emu/diag/m_dvdsp_model.py):
  tests without prefix   MDv, a behavioural model written from transcripts of ICOM's own DV program
  tests ref_*            ICOM's own DV program (IC553 region 0) on the C55x model of the project's QEMU machine,
                         co-simulated (emu/diag/m_dvdsp_ref/build.sh builds the link; SKIP when it is missing)
Every test also checks the board policy (Session.problems()), that the DSP side is left unpowered with every pin
released (dsprig.idle_problems()), and that no transmit line moved."""
import json, os, re, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig, dsprig, m_dvdsp_model as mm
from rig import Session, ROOT

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f

def ok(cond, what, bad):
    if not cond: bad.append(what)

def new(kind="model", **opt): return Session(flags=3, setup=mm.make_setup(kind, **opt))

def end(s, bad):
    fb = s.board.dspfpga
    bad += s.problems(); bad += dsprig.idle_problems(s)
    pins = [t for k, t in fb.trace if k == "pin"]
    ok(not any(p in ("SCTXS 1", "RESL 1", "DRESD 1") for p in pins), "TX / RF / SHARC lines moved: %s" % sorted(set(pins)), bad)
    ok(all(w >> 24 == 0x02 for w in fb.words) and not fb.other_words, "RSPI3 words other than boot select: %s %s" % (fb.words[:4], list(fb.other_words)[:4]), bad)
    ok(not s.board.sub.tx_frames, "sub-CPU transmit frames", bad)

def no_tx(dv, bad):
    tx = [p.hex() for _, p in dv.of(0x01) if p[0] & 3 and not p[3] & 0x80]
    ok(not tx, "control block with a transmit bit outside terminal mode: %s" % tx, bad)

def ret(bad, **kw): return dict(passed=not bad, bad=bad, **kw)

def skip_ref():
    return None if mm.have_ref() else dict(passed=True, skipped="build/m_dvdsp_ref/c55link missing: run emu/diag/m_dvdsp_ref/build.sh")

HDR_LOOP = mm.header("O705TEST", "LOOP")
HDR_VOIC = mm.header("O705TEST", "VOIC")
MSG = "OPEN705 DV LOOP TEST"


# ---------------------------------------------------------------- behavioural model
@test
def t_ver():
    """version frame after boot, identify request answered, status frame; the stock start sequence on the pins"""
    s = new(); bad = []; dv = s.board.dvdsp; fb = s.board.dspfpga
    r = s.run_test("dvver")
    ok(r[0] == "PASS" and "DV DSP 1.11" in r[1] and "tag 1.41" in r[1] and "identify answered" in r[1], "dvver: %s" % (r,), bad)
    ok(fb.words[:1] == [0x02000030], "boot select word: %s" % [hex(w) for w in fb.words], bad)
    ok(dv.types() == [0x00] and dv.of(0)[0][1] == b"\0", "requests %s" % dv.reqs, bad)
    end(s, bad)
    return ret(bad, res=r)

@test
def t_ver_fallback():
    """a DSP that does not announce itself is asked once after 2 s (stock FUN_201fb8e8)"""
    s = new(no_announce=True); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvver")
    ok(r[0] == "PASS", "dvver: %s" % (r,), bad)
    ok(dv.types() == [0, 0], "requests %s" % dv.types(), bad)
    ok(len(dv.reqs) == 2 and 1.8 <= dv.reqs[0][0] - dv.boots[0] < 2.6, "identify request %.2f s after the release, not ~2 s" % (dv.reqs[0][0] - dv.boots[0]), bad)
    end(s, bad)
    return ret(bad, res=r)

@test
def t_ver_faults():
    """dead DSP -> FAIL without a hang; another version tag -> WARN; a stray byte on the line -> FAIL names it"""
    res = {}; bad = []
    s = new(dead=True); res["dead"] = r = s.run_test("dvver")
    ok(r[0] == "FAIL" and "no version frame" in r[1], "dead: %s" % (r,), bad); end(s, bad)
    s = new(tag=b"1.32"); res["tag"] = r = s.run_test("dvver")
    ok(r[0] == "WARN" and "1.32" in r[1], "tag: %s" % (r,), bad); end(s, bad)
    s = new(garbage=2); res["garbage"] = r = s.run_test("dvver")
    ok(r[0] == "FAIL" and "bad bytes" in r[1], "garbage: %s" % (r,), bad); end(s, bad)
    img = bytearray(dsprig.image()); img[0:2] = b"\xff\xff"
    s = new(); s.board.ic553.img = bytes(img); res["noimg"] = r = s.run_test("dvver")
    ok(r[0] == "FAIL" and "09aa" in r[1], "no boot table: %s" % (r,), bad); end(s, bad)
    return ret(bad, res=res)

@test
def t_mode():
    """control blocks in the stock layout, 30 / 31 with the stock values, query 72 after each mode"""
    s = new(); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvmode")
    ok(r[0] == "PASS" and "dv 00 busy 00 terminal 07 ap 07 off 07" in r[1], "dvmode: %s" % (r,), bad)
    ctl = [p.hex() for _, p in dv.of(0x01)]
    ok(ctl == ["100000000000", "180000000000", "100000aa0000", "101000000000", "000000000000"], "control blocks %s" % ctl, bad)
    ok([p for _, p in dv.of(0x30)] == [mm.C30] and [p for _, p in dv.of(0x31)] == [mm.C31], "30 / 31 payloads", bad)
    ok(dv.types().count(0x72) == 5 and dv.types()[-1] == 0x00, "requests %s" % [hex(t) for t in dv.types()], bad)
    no_tx(dv, bad); end(s, bad)
    return ret(bad, res=r)

def loop_checks(dv, bad, n, hdr):
    h = dv.of(0x74); recs = dv.of(0x70)
    ok(len(h) == 1 and h[0][1] == hdr, "74 header %s" % [p.hex() for _, p in h], bad)
    ok(len(recs) == n, "%d records sent, %d wanted" % (len(recs), n), bad)
    if len(recs) > 2:
        gaps = [b[0] - a[0] for a, b in zip(recs, recs[1:])]
        ok(min(gaps) >= 0.0195 and max(gaps) < 0.045, "record pacing %.1f .. %.1f ms" % (min(gaps) * 1e3, max(gaps) * 1e3), bad)
        ok(recs[-1][1][1] & 0x40 and not any(p[1] & 0x40 for _, p in recs[:-1]), "end flag not on the last record only", bad)
        ok([p[0] for _, p in recs] == [i & 0xFF for i in range(len(recs))], "record counters", bad)
    return recs

@test
def t_loop():
    """terminal mode test pattern: 74 + 42 records -> acks, sync, header 04 with CRC, message, end"""
    s = new(); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvloop")
    ok(r[0] == "PASS" and "42 rec acked" in r[1] and "MY O705TEST CRC ok" in r[1] and MSG in r[1] and r[1].endswith("end"), "dvloop: %s" % (r,), bad)
    recs = loop_checks(dv, bad, 42, HDR_LOOP)
    ok(dv.of(0x01)[-2][1].hex() == "100000aa0000" and dv.of(0x01)[-1][1] == bytes(6), "control blocks %s" % [p.hex() for _, p in dv.of(0x01)], bad)
    # the slow data the CPU put into the records, descrambled: sync, then the four message blocks
    ok(recs and recs[0][1][11:14] == mm.SYNC and recs[21][1][11:14] == mm.SYNC, "sync pattern in frames 0 / 21", bad)
    sd = b"".join(mm.scr(p[11:14]) for _, p in recs[1:9])
    ok(sd == b"".join(bytes([0x40 | i]) + MSG.encode()[5 * i:5 * i + 5] for i in range(4)), "slow data in the records: %s" % sd, bad)
    ok(all(p[2:11] == mm.AMBE_SILENCE for _, p in recs), "AMBE bytes are not the silence frame", bad)
    no_tx(dv, bad); end(s, bad)
    return ret(bad, res=r)

@test
def t_loop_faults():
    """acks stop -> FAIL says how many; header comes back changed -> FAIL; terminal mode refused by the DSP"""
    res = {}; bad = []
    s = new(no_ack_after=5); res["noack"] = r = s.run_test("dvloop")
    ok(r[0] == "FAIL" and "5 of 42 records acknowledged" in r[1], "noack: %s" % (r,), bad)
    ok(len(s.board.dvdsp.of(0x70)) == 6, "records sent after the missing ack: %d" % len(s.board.dvdsp.of(0x70)), bad); end(s, bad)
    s = new(bad_hdr=True); res["badhdr"] = r = s.run_test("dvloop")
    ok(r[0] == "FAIL" and "differs from the header sent" in r[1], "badhdr: %s" % (r,), bad); end(s, bad)
    s = new(dead=True); res["dead"] = r = s.run_test("dvloop")
    ok(r[0] == "FAIL" and "no version frame" in r[1], "dead: %s" % (r,), bad); end(s, bad)
    return ret(bad, res=res)

@test
def t_voice():
    """terminal mode: transmit bit -> 75 + records 60 (slow data fed on DEMP), then the same stream decoded"""
    s = new(); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvvoice")
    ok(r[0] == "PASS" and "encode: 75 +" in r[1] and "4 slow blocks in" in r[1] and "header + end back" in r[1], "dvvoice: %s" % (r,), bad)
    ok([p for _, p in dv.of(0x03)] == [HDR_VOIC], "03 header", bad)
    ctl = [p.hex() for _, p in dv.of(0x01)]
    ok(ctl == ["100000000000", "100000aa0000", "110000aa0000", "100000aa0000", "000000000000"], "control blocks %s" % ctl, bad)
    blocks = [p for _, p in dv.of(0x07)]
    ok(blocks == [bytes([0x40 | i]) + MSG.encode()[5 * i:5 * i + 5] + b"\0" for i in range(4)], "07 blocks %s" % blocks, bad)
    sent60 = [p for _, t, p in dv.sent if t == 0x60]
    back = [p for _, p in dv.of(0x70)]
    ok(len(sent60) >= 26 and back == sent60, "records replayed %d of %d, same bytes: %s" % (len(back), len(sent60), back == sent60), bad)
    ok(dv.of(0x74) and dv.of(0x74)[0][1] == HDR_VOIC, "74 header", bad)
    no_tx(dv, bad); end(s, bad)
    return ret(bad, res=r)

@test
def t_guard():
    """transmit bits outside terminal mode never reach the wire; after tx-arm the test steps aside"""
    s = new(); bad = []; dv = s.board.dvdsp; res = {}
    res["guard"] = r = s.run_test("dvguard")
    ok(r[0] == "PASS" and "3 control blocks with transmit bits refused" in r[1], "dvguard: %s" % (r,), bad)
    ok([p.hex() for _, p in dv.of(0x01)] == ["100000000000", "000000000000"], "control blocks %s" % [p.hex() for _, p in dv.of(0x01)], bad)
    t = s.cmd("dv raw 01 11 00 00 00 00 00")
    res["raw"] = r = Session.results(t).get("dvraw")
    ok(r and r[0] == "FAIL" and "refused" in r[1] and "REFUSED" in t, "dv raw with a transmit bit: %s" % (r,), bad)
    no_tx(s.board.dvdsp, bad)
    s.cmd("tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR")
    res["armed"] = r = s.run_test("dvguard")
    ok(r[0] == "SKIP" and "tx-arm" in r[1], "armed: %s" % (r,), bad)
    s.cmd("tx-disarm")
    end(s, bad)
    return ret(bad, res=res)

@test
def t_pd():
    """DSP_PD high: no answer; low: status frame, link back. A peer without power-down -> WARN"""
    s = new(); bad = []; dv = s.board.dvdsp; res = {}
    res["pd"] = r = s.run_test("dvpd")
    ok(r[0] == "PASS" and "link silent" in r[1] and "identify answered" in r[1], "dvpd: %s" % (r,), bad)
    pins = [t for k, t in s.board.dspfpga.trace if k == "pin" and t.startswith("DSP_PD")]
    ok("DSP_PD 1" in pins and pins[-2:] == ["DSP_PD 0", "DSP_PD z"], "DSP_PD edges %s" % pins, bad)
    end(s, bad)
    s = new(no_pd=True); res["nopd"] = r = s.run_test("dvpd")
    ok(r[0] == "WARN" and "did not silence" in r[1], "no power-down: %s" % (r,), bad); end(s, bad)
    return ret(bad, res=res)

@test
def t_mon():
    """a call on the air as the DSP reports it: header fields + CRC, message, data bytes, end; no call -> says so"""
    s = new(); bad = []; res = {}
    dv = s.board.dvdsp
    orig = dv.request
    def request(t, p):
        orig(t, p)
        if t == 0x31: dv.air_call("SP6TEST", "O705", msg="Hello open705 DV rx", data=b"$$CRC1234,TEST\r")
    dv.request = request
    t = s.cmd("dv mon 5")
    res["call"] = r = Session.results(t).get("dvmon")
    ok(r and r[0] == "PASS" and "MY SP6TEST/O705 CRC ok" in r[1] and "Hello open705 DV rx" in r[1] and "15 data bytes" in r[1] and "end 1" in r[1], "dvmon: %s" % (r,), bad)
    ok("dv: header MY SP6TEST/O705 UR CQCQCQ RPT1 DIRECT RPT2 DIRECT flags 00 00 00 CRC ok st 00" in t, "header line missing", bad)
    ok("dv: status 08 00 SYNC" in t and "dv: end 00 00" in t, "status / end lines missing", bad)
    ok([p.hex() for _, p in s.board.dvdsp.of(0x01)] == ["100000000000", "000000000000"], "control blocks", bad)
    dv.request = orig
    t = s.cmd("dv mon 1")
    res["quiet"] = r = Session.results(t).get("dvmon")
    ok(r and r[0] == "PASS" and "no call in 1 s" in r[1], "quiet: %s" % (r,), bad)
    end(s, bad)
    return ret(bad, res=res)

@test
def t_console():
    """dv without / with a wrong sub-command prints the usage; dv raw 72; dv loop 12; run m_dvdsp runs the five automatic tests"""
    s = new(); bad = []; res = {}
    t = s.cmd("dv")
    ok("dv loop [n]" in t and "dv raw <type>" in t and not Session.results(t), "usage: %s" % t[-300:], bad)
    t = s.cmd("dv raw 72")
    res["raw"] = r = Session.results(t).get("dvraw")
    ok(r and r[0] == "PASS" and "73 00" in r[1] and "dv: <- 73 00" in t and "dv: -> 72" in t, "dv raw 72: %s" % (r,), bad)
    t = s.cmd("dv loop 12")
    res["loop"] = r = Session.results(t).get("dvloop")
    ok(r and r[0] == "PASS" and "12 rec acked" in r[1] and "dv: <- 04 " in t, "dv loop 12: %s" % (r,), bad)
    t = s.cmd("run m_dvdsp")
    rs = Session.results(t); res["group"] = {k: v[0] for k, v in rs.items()}
    ok(res["group"] == dict(dvver="PASS", dvmode="PASS", dvloop="PASS", dvvoice="PASS", dvguard="PASS", dvpd="PASS", dvmon="PASS", dvraw="SKIP"), "run m_dvdsp: %s" % res["group"], bad)
    ok("no call in 3 s" in rs["dvmon"][1], "dvmon in the group run: %s" % (rs["dvmon"],), bad)
    end(s, bad)                                     # (before `run all`: its dsp group boots the IF-DSP and sends it words)
    t = s.cmd("run all"); ra = Session.results(t)
    ok(sorted(k for k in ra if k.startswith("dv")) == ["dvdsp", "dvguard", "dvver"], "run all: %s" % sorted(k for k in ra if k.startswith("dv")), bad)
    ok(all(ra[k][0] == "PASS" for k in ("dvver", "dvguard")), "run all results: %s" % {k: ra[k][0] for k in ra if k.startswith("dv")}, bad)
    bad += s.problems(); bad += dsprig.idle_problems(s)
    return ret(bad, res=res)

@test
def t_others():
    """the existing dsp-group DV test and the rails tests still pass with the module compiled in; the two automatic
    tests of the module pass against the rig's plain DV peer (version frame only)"""
    s = Session(flags=3); bad = []; res = {}
    for n in ("dvdsp", "rails", "fpgaid", "dvver", "dvguard"):
        res[n] = s.run_test(n); ok(res[n][0] == "PASS", "%s: %s" % (n, res[n]), bad)
    bad += s.problems(); bad += dsprig.idle_problems(s)
    return ret(bad, res=res)


# ---------------------------------------------------------------- ICOM's own DV program (co-simulation)
def frames_of(dv, t): return [p for _, ty, p in dv.frames if ty == t]

@test
def t_ref_ver():
    """ICOM's program: boots through route 3, announces 1.11 / 1.41, answers the identify request"""
    sk = skip_ref()
    if sk: return sk
    s = new("ref"); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvver")
    ok(r[0] == "PASS" and "DV DSP 1.11 (tag 1.41, flags 00000000), identify answered, status 00 00" in r[1], "dvver: %s" % (r,), bad)
    ok(len(frames_of(dv, 0x00)) == 2 and len(frames_of(dv, 0x02)) == 2, "frames %s" % [(hex(t), p.hex()) for _, t, p in dv.frames], bad)
    end(s, bad)
    return ret(bad, res=r)

@test
def t_ref_mode():
    """ICOM's program: every mode block and 30 / 31 taken, query 72 answered 00 / 00 / 07 / 07 / 00"""
    sk = skip_ref()
    if sk: return sk
    s = new("ref"); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvmode")
    ok(r[0] == "PASS" and "dv 00 busy 00 terminal 07 ap 07 off 07" in r[1], "dvmode: %s" % (r,), bad)
    no_tx(dv, bad); end(s, bad)
    return ret(bad, res=r, frames=[(hex(t), p.hex()) for _, t, p in dv.frames][:12])

@test
def t_ref_loop():
    """ICOM's program: the test pattern goes through its terminal-mode receive path and comes back"""
    sk = skip_ref()
    if sk: return sk
    s = new("ref"); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvloop")
    ok(r[0] == "PASS" and "42 rec acked" in r[1] and MSG in r[1] and r[1].endswith("end"), "dvloop: %s" % (r,), bad)
    loop_checks(dv, bad, 42, HDR_LOOP)
    h = frames_of(dv, 0x04)
    ok(len(h) == 1 and h[0][:39] == HDR_LOOP and h[0][39] | h[0][40] << 8 == mm.crc(HDR_LOOP), "04 frame %s" % [x.hex() for x in h], bad)
    ok([p[0] for p in frames_of(dv, 0x71)] == list(range(42)), "71 counters", bad)
    st = dv.stats()
    no_tx(dv, bad); end(s, bad)
    return ret(bad, res=r, slow=[p.hex() for p in frames_of(dv, 0x08)][:6], dsp=st)

@test
def t_ref_voice():
    """ICOM's program: encodes its DDX_DVI input (a 1 kHz tone here) into records 60, and takes them back as 70"""
    sk = skip_ref()
    if sk: return sk
    s = new("ref", tone=(1000.0, 0.5)); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvvoice")
    ok(r[0] == "PASS" and "encode: 75 +" in r[1] and "header + end back" in r[1], "dvvoice: %s" % (r,), bad)
    recs = frames_of(dv, 0x60)
    ok(len(recs) >= 26 and [p for _, p in dv.of(0x70)] == recs[:len(dv.of(0x70))], "records 60: %d, replayed %d" % (len(recs), len(dv.of(0x70))), bad)
    h = frames_of(dv, 0x75)
    ok(len(h) == 1 and h[0][:39] == HDR_VOIC and h[0][39] | h[0][40] << 8 == mm.crc(HDR_VOIC), "75 frame", bad)
    no_tx(dv, bad); end(s, bad)
    return ret(bad, res=r, first=[p.hex() for p in recs[:3]], n07=len(dv.of(0x07)), dsp=dv.stats())

@test
def t_ref_pd():
    """ICOM's program: DSP_PD high puts it to sleep (no answer), low wakes it (status frame, identify answered)"""
    sk = skip_ref()
    if sk: return sk
    s = new("ref"); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvpd")
    ok(r[0] == "PASS" and "link silent" in r[1], "dvpd: %s" % (r,), bad)
    end(s, bad)
    return ret(bad, res=r)

@test
def t_ref_guard():
    """ICOM's program never sees a transmit bit outside terminal mode; its status stays 00"""
    sk = skip_ref()
    if sk: return sk
    s = new("ref"); bad = []; dv = s.board.dvdsp
    r = s.run_test("dvguard")
    ok(r[0] == "PASS", "dvguard: %s" % (r,), bad)
    no_tx(dv, bad); end(s, bad)
    return ret(bad, res=r)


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
        tag = "SKIP" if res[n].get("skipped") else "PASS" if res[n].get("passed") else "FAIL"
        print("%s m_dvdsp/%-12s %s" % (tag, n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    nskip = sum(1 for r in res.values() if r.get("skipped"))
    print("TOTAL m_dvdsp: %d/%d passed, %d skipped" % (sum(1 for r in res.values() if r.get("passed") and not r.get("skipped")), len(res) - nskip, nskip))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
