#!/usr/bin/env python3
"""Emulation tests of the RADIO-SHIPPED diagnostics image (08M; owner 2026-12-09: no ICOM code is run): the build without
-DICOM_CODE (DIAG_SHIP=1 scripts/build_diag.sh -> build/diag_ship, out/open705_diag_ship.fwm). Every other suite runs the
emulation build (with -DICOM_CODE), whose rigs model ICOM's images. Checked here, on the shipped image itself:
  - `ver` names the build;
  - nothing is booted from IC553: `ifdsp on`, `run fpga`, `radio prime` read none of its program regions;
  - ICOM's bitstream / program from the card are refused by `fpga load` / `dsp load` (by their CRC);
  - our images from the card still load, and RADIO.CFG fpga= / dsp= boot them without any IC553 read;
  - `tx chain icom` does not exist; `tx on` without an allow-listed TX pair is refused.

    DK_PREFIX=o705-ship scripts/dk.sh t-ship python3 -u emu/diag/test_ship.py [test ...]"""
import json, os, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rig
from rig import ROOT
rig.FWM = os.path.join(ROOT, os.environ.get("SHIP_FWM", "out/open705_diag_ship.fwm"))
rig.BUILD = os.path.join(ROOT, os.environ.get("SHIP_BUILD", "build/diag_ship"))
import test_m_boot as tb
import test_m_radio as tr

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
REGIONS = (0x040008, 0x180008, 0x000000)        # IF-DSP program, FPGA bitstream, C5517 boot tables (program reads)

def program_reads(s): return [c for c in s.board.ic553.cmds if c[0] == 3 and c[1] in REGIONS]


@test
def t_ver():
    """the shipped image says what it is"""
    s = tb.new(); bad = []
    t = s.cmd("ver"); ok("build: radio (no ICOM code" in t and "EMULATION" not in t, "ver: %r" % t[-300:], bad)
    tb.end(s, bad)
    return dict(passed=not bad, bad=bad, ver=t[-200:])


@test
def t_no_ic553():
    """no boot from IC553: the receiver does not start without own images, the test rows skip, ADC priming does nothing -
    and not one READ of a program region of IC553"""
    s = tb.new(); bad = []; res = {}
    res["ifdsp"] = t = tb.long_cmd(s, "ifdsp on 7074000 usb")
    ok("not started" in t and "not run by this image" in t, "ifdsp on: %r" % t[-400:], bad)
    r = s.run_test("fpga"); res["run fpga"] = str(r)
    ok(r[0] == "SKIP" and "not run by this image" in r[1], "run fpga: %s" % (r,), bad)
    r = s.run_test("ifdsp"); res["run ifdsp"] = str(r)
    ok(r[0] in ("SKIP", "FAIL") and "not run by this image" in r[1], "run ifdsp: %s" % (r,), bad)
    res["prime"] = t = tb.long_cmd(s, "radio prime")
    ok("ADC priming done" not in t, "radio prime: %r" % t[-300:], bad)
    ok(not program_reads(s), "IC553 program regions read: %s" % program_reads(s)[:4], bad)
    tb.end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


@test
def t_card_icom_refused():
    """ICOM's bitstream / program as files on the card are refused (recognised by CRC), with or without the word; our
    image still loads"""
    s = tb.new({"DIAG/FPGA_I.RBF": tb.RBF, "DIAG/SHARC_I.LDR": tb.LDR, "DIAG/OWN.RBF": tb.OWN_RBF}); bad = []; res = {}
    for line in ("fpga load \\DIAG\\FPGA_I.RBF", "fpga load \\DIAG\\FPGA_I.RBF " + tb.WORD):
        res[line] = t = tb.long_cmd(s, line)
        ok("REFUSED" in t and "ICOM's code" in t and "OK passive serial" not in t, "%s: %r" % (line, t[-300:]), bad)
    for line in ("dsp load \\DIAG\\SHARC_I.LDR", "dsp load \\DIAG\\SHARC_I.LDR 0 " + tb.WORD):
        res[line] = t = tb.long_cmd(s, line)
        ok("REFUSED" in t and "ICOM's code" in t, "%s: %r" % (line, t[-300:]), bad)
    res["own"] = t = tb.long_cmd(s, "fpga load \\DIAG\\OWN.RBF " + tb.WORD)
    ok("OK passive serial from RAM" in t, "own bitstream: %r" % t[-300:], bad)
    s.cmd("fpga load icom")
    ok(not program_reads(s), "IC553 program regions read: %s" % program_reads(s)[:4], bad)
    tb.end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


@test
def t_autostart_own():
    """RADIO.CFG fpga= OWN18 (model stream with the real CRC / length) + dsp= 24B (the real program): both from the card,
    no ADC priming, no READ of IC553's program regions"""
    import bootrig
    img = tr.forge(bootrig.make_rbf(18, 370173 - 4), 0x047E888D)
    ldr = open(os.path.join(ROOT, "out", "ifdsp", "radio", "O705RX24B.LDR"), "rb").read()
    cfg = b"autostart=1\nrunall=0\nrestart=0\nfpga=\\DIAG\\OWN18.RBF\ndsp=\\DIAG\\O705RX24B.LDR\n"
    s = tr.new(flags=2, files={tr.CFG: cfg, "DIAG/OWN18.RBF": img, "DIAG/O705RX24B.LDR": ldr}, connect=False, boot_fpga=True); b = s.board; bad = []
    b.fpga.add("own", img); b.sharc.need = len(ldr)
    s.m.run(until=lambda: s.u32("rad_auto_done") == 1, max_seconds=900, chunk=20000); s.run_for(0.5)
    log = s.ram_log()
    ok("radio: FPGA = \\DIAG\\OWN18.RBF" in log and "open705 dsp_conv 24B" in log, "sources: %s" % log[-1500:], bad)
    ok("ADC priming" not in log and "ICOM's FPGA from IC553" not in log, "ICOM fall-back / priming: %s" % log[-1500:], bad)
    ok(not program_reads(s), "IC553 program regions read: %s" % program_reads(s)[:4], bad)
    s.connect()
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_tx_own_only():
    """`tx chain icom` does not exist in the shipped image; `tx on` without an allow-listed TX pair is refused"""
    s = tb.new(); bad = []; res = {}
    res["chain icom"] = t = s.cmd("tx chain icom"); ok("refused" in t and "only one in this image" in t, "tx chain icom: %r" % t[-300:], bad)
    res["chain"] = t = s.cmd("tx chain"); ok("chain own" in t, "tx chain: %r" % t[-300:], bad)
    s.cmd("tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR")
    res["on"] = t = s.cmd("tx on"); ok("not an allow-listed TX pair" in t and "tx: ON" not in t and s.u32("mtx_state") == 0, "tx on: %r" % t[-400:], bad)
    tb.end(s, bad)
    return dict(passed=not bad, bad=bad, res={k: v[-300:] for k, v in res.items()})


if __name__ == "__main__":
    if not os.path.exists(rig.FWM): print("FAIL ship: %s missing - DIAG_SHIP=1 scripts/build_diag.sh first" % rig.FWM); sys.exit(1)
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s ship/%-18s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1800]))
        sys.stdout.flush()
    print("TOTAL ship: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
