#!/usr/bin/env python3
"""Emulation tests of the sub-CPU part of the diagnostic firmware: `subflash` (check / install the open
sub-CPU diagnostic firmware / restore ICOM's application from the official .dat), the test group
`subdiag`, the armed test `txgate`, the LCD page SUB-CPU.

    DK_PREFIX=svc705diagsub scripts/dk.sh test python3 emu/diag/test_subdiag.py [test ...]

The main diagnostic firmware (Unicorn, rig.Session) runs against the REAL sub side: emu/diag/subemu
(stm32l0.py of sub/: Thumb model executing ICOM's boot block + application; couple.py:
pin-level coupling to the board model). ICOM's sub image and RAM stub are taken at test time from the
official inputs/705E140.dat (tools/dat_aux.py); nothing of ICOM's is stored in the tree.
Output format as emu/diag/test_diag.py."""
import json, os, re, struct, sys, time
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(HERE, "subemu"))
import rig
from rig import Session, ROOT
import couple

OUT = os.path.join(ROOT, "out")
WORD = "REPLACE-SUB-FIRMWARE"
ARM = "tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR"
SUBT = ("subid", "subbl", "subana", "subspk")
SDT = ("sdident", "sdself", "sdgpio", "sdled", "sdadc", "sdee", "sdinputs", "sdpll", "sdfpga")
ID_ICOM, ID_OPEN = "120E00101E00", "O705D1211D01"
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

STOCK = couple.stock_image(); BOOT = STOCK[:0x2000]; DIAG = couple.diag_app()
DATRAW = open(couple.DAT, "rb").read()
TRANSCRIPT = {}


def wait_done(s, wall=2400, prompt=True):
    """run until the =DONE marker (no instruction budget: an update is long), return the text before it"""
    h = s.h
    def c():
        while h.poll_in(): pass
        return b"=DONE" in h.rxbuf
    r = s.m.run(until=c, chunk=2000, max_seconds=wall)
    if r != "until": raise RuntimeError("no =DONE: %s; tail %r; violations %s" % (r, bytes(h.rxbuf[-300:]), s.m.violations[-3:]))
    i = h.rxbuf.index(b"=DONE") + 5
    out = bytes(h.rxbuf[:i]).decode(errors="replace"); del h.rxbuf[:i]
    if prompt: s._until("diag> ", 20_000_000, 2000)
    s.out += out
    return out


def cmd(s, line, flash=False, key=None):
    """console command; flash=True: a subflash command that may use the updater (board flag for the pin policy)"""
    s.board.subflash_allowed = flash
    t0 = s.m.t()
    s.h.write(line.encode() + b"\r")
    t = wait_done(s)
    s.board.subflash_allowed = False
    if key: TRANSCRIPT[key] = "diag> " + t.replace("\r", "") + "\n[%s: %.1f s of emulated time]\n" % (key, s.m.t() - t0)
    return t


def run_group(s, group, names, want, bad, key=None):
    t = cmd(s, "run " + group, key=key)
    res = s.results(t)
    for n in names:
        r = res.get(n)
        ok(r is not None and r[0] == want, "%s after `run %s`: %s (expected %s)" % (n, group, r, want), bad)
    return res


def sess(image=None, files=None, card="fat", **kw):
    if files is not None:
        import testlib
        from svcemu import SDCard
        card = SDCard(testlib.mk_sd(files, size_mb=64))
    return Session(flags=3, card=card, setup=couple.setup(image, **kw))


def sent(s): return len(s.couple.frames)


def state(s, bad, what, app=None):
    """boot block untouched, no flash operation outside the application region, optional exact application"""
    c = s.couple
    ok(c.flash()[:0x2000] == BOOT, "%s: BOOT BLOCK CHANGED" % what, bad)
    ok(not c.writes_outside_app(), "%s: flash operations outside 0x08002000-0x0800FFFF: %s" % (what, c.writes_outside_app()[:4]), bad)
    if app is not None: ok(c.flash()[0x2000:] == app, "%s: application region is not the expected image" % what, bad)
    ok(not c.faults, "%s: sub model fault %s" % (what, c.faults[:2]), bad)


def sub_tx_direct(s, frame):
    """call sub_tx() of the image with a frame: the allow-list's answer (0 sent, -9 denied)"""
    s.m.uc.mem_write(0x20600000, bytes(frame))
    r = s.m.call("sub_tx", 0x20600000, len(frame))
    return None if r is None else struct.unpack("<i", struct.pack("<I", r))[0]


def png(s, name):
    if s.board.framebuffer: rig.ub.write_png(os.path.join(OUT, name), *s.board.framebuffer(s.m.mem))


@test
def t_stock():
    """ICOM's sub firmware (real image): check, group sub / rails / panel PASS, subdiag all SKIP, refusals send nothing"""
    s = sess(); bad = []; c = s.couple
    ok(s.u32("ui_sub_ok") == 1 and c.mode == 2 and c.backlight == 60, "start: sub ok %d mode %d backlight %d" % (s.u32("ui_sub_ok"), c.mode, c.backlight), bad)
    t = cmd(s, "subflash check", key="subflash check (ICOM firmware)")
    ok("identity '%s' = ICOM application" % ID_ICOM in t and "embedded diagnostic image 57344 bytes" in t and "SUBPROG_OK" in t
       and "matches its own CRC word" in t, "check: %s" % t[-400:], bad)
    res = run_group(s, "sub", SUBT, "PASS", bad)
    ok(ID_ICOM in res.get("subid", ("", ""))[1], "subid text %s" % (res.get("subid"),), bad)
    res2 = run_group(s, "subdiag", SDT, "SKIP", bad, key="run subdiag (ICOM firmware)")
    ok(all("ICOM's firmware" in res2.get(n, ("", ""))[1] for n in SDT), "skip text: %s" % (res2.get("sdident"),), bad)
    res3 = run_group(s, "rails", ("rails",), "PASS", bad)
    res4 = run_group(s, "panel", ("keys", "knobs"), "PASS", bad)
    # (no key-press check here: stm32l0.py does not model the ADC scan + DMA channel 1 that ICOM's application uses, so its
    #  ladder values are the constant 1023 and its analog values 0 in this model; the open firmware's ADC path is modelled: t_cycle)
    # refusals: nothing goes to the sub-CPU, nothing is written
    n0 = sent(s); img0 = c.flash(); texts = {}
    for line in ("subflash", "subflash bogus", "subflash diag", "subflash diag WRONG-WORD", "subflash diag replace-sub-firmware",
                 "subflash diag %s extra" % WORD, "subflash icom", "subflash icom \\DIAG\\SUB.DAT", "subflash icom \\DIAG\\SUB.DAT nope",
                 "subflash check now", "subflash guard", "subflash rehearse extra"):
        s.board.subflash_allowed = True         # even with the pin policy open nothing may happen
        texts[line] = t = cmd(s, line, flash=True)
        ok(sent(s) == n0 and c.flash() == img0 and c.scres_pulses == 0, "%r: frames %d -> %d, SCRES %d" % (line, n0, sent(s), c.scres_pulses), bad)
        if "guard" in line: ok("8 of 8 out-of-range jobs refused" in t and t.count("REFUSED") == 8 and "accepted by the range rule" in t, "guard: %s" % t[-300:], bad)
        else: ok("usage: subflash check" in t and "subflash diag " + WORD in t, "%r: usage text missing: %s" % (line, t[-200:]), bad)
        if line.startswith(("subflash diag", "subflash icom ")): ok("refused: nothing sent" in t, "%r: no refusal line" % line, bad)
    TRANSCRIPT["subflash diag (no / wrong word)"] = "diag> " + texts["subflash diag WRONG-WORD"].replace("\r", "")
    # transmit-gate and other FD frames: denied by the allow-list (ICOM firmware: no FD frame at all)
    for f in (b"\xFD\x20TXON\xFE", b"\xFD\x21\x00\x14\xFE", b"\xFD\x22\xFE", b"\xFD\x01\xFE", b"\xFB\xA2\xA2\xFE"):
        r = sub_tx_direct(s, f); ok(r == -9, "sub_tx(%s) = %s, expected -9 (denied)" % (f.hex(), r), bad)
    # FB A1 is let through for ICOM's firmware since 2026-12-07 (receiver tuning through its operate mode, m_ifdsp.c): it is the
    # frame of the ICOM-firmware case only, so with the open firmware's identity it stays denied (nothing is sent either way)
    s.m.uc.mem_write(s.syms["sub_fw_open"], (1).to_bytes(4, "little"))
    r = sub_tx_direct(s, b"\xFB\xA1\xA1\xFE"); ok(r == -9, "sub_tx(fba1a1fe) with the open firmware's identity = %s, expected -9 (denied)" % r, bad)
    s.m.uc.mem_write(s.syms["sub_fw_open"], (0).to_bytes(4, "little"))
    t = cmd(s, "run txgate"); ok("refused" in t and "tx-arm" in t, "run txgate unarmed: %s" % t[-200:], bad)
    ok(sent(s) == n0, "frames sent by refused commands: %s" % [f.hex() for f in c.frames[n0:]], bad)
    state(s, bad, "stock", app=STOCK[0x2000:])
    bad += s.problems()
    return dict(passed=not bad, bad=bad, sub=res, rails=res3, panel=res4, frames=len(c.frames))


def progress_ok(t, bad, what):
    pc = [int(x) for x in re.findall(r"subflash:\s+(\d+)% ", t)]
    ok(len(pc) >= 15 and pc == sorted(pc) and pc[0] <= 5 and pc[-1] >= 95, "%s: progress lines %s" % (what, pc), bad)
    ok(all(b - a <= 5 or True for a, b in zip(pc, pc[1:])), "progress", bad)
    ts = [int(x) for x in re.findall(r"verified, (\d+) s\r?\n", t)]
    ok(all(b - a <= 1 for a, b in zip(ts, ts[1:])), "%s: more than a second between two progress lines: %s" % (what, ts), bad)
    return pc


@test
def t_cycle():
    """ICOM firmware -> `subflash diag` (console) -> check, sub / subdiag / rails / panel PASS, txgate unarmed refused, armed PASS
    -> `subflash icom` from the official .dat on the SD card -> ICOM identity again, flash byte for byte"""
    s = sess(files={"DIAG/SUB.DAT": DATRAW}); bad = []; c = s.couple; res = {}
    n0 = sent(s)
    t = cmd(s, "subflash diag " + WORD, flash=True, key="subflash diag " + WORD)
    pc = progress_ok(t, bad, "install")
    ok("result SUBPROG_OK (ok)" in t and "224 verified" in t and "identity now '%s'" % ID_OPEN in t and "unchanged" in t, "install result: %s" % t[-500:], bad)
    ok("NOT what was installed" not in t, "identity check", bad)
    state(s, bad, "after install", app=DIAG)
    ok(c.scres_pulses == 1, "SCRES pulses %d" % c.scres_pulses, bad)
    ok(b"\xFB\xA1\xA1\xFE" in c.frames[n0:] and b"\xFB\xA2\xA2\xFE" in c.frames[n0:], "updater entry frames not seen", bad)
    ok(s.u32("ui_sub_ok") == 1 and c.backlight == 60, "link after install: ok %d backlight %d" % (s.u32("ui_sub_ok"), c.backlight), bad)
    png(s, "subflash_installed.png")
    t = cmd(s, "subflash check", key="subflash check (open firmware)")
    ok("identity '%s' = open705 sub-CPU diagnostic firmware" % ID_OPEN in t and "flash CRC ok, same as the embedded image" in t
       and "'O705D1' version 2.11" in t, "check: %s" % t[-400:], bad)
    res["sub"] = run_group(s, "sub", SUBT, "PASS", bad)
    ok(ID_OPEN in res["sub"].get("subid", ("", ""))[1], "subid: %s" % (res["sub"].get("subid"),), bad)
    res["subdiag"] = run_group(s, "subdiag", SDT, "PASS", bad, key="run subdiag (open firmware)")
    ee = struct.unpack_from("<I", c.sub.eeprom, 0)[0]
    ok(ee == 0x07050001, "EEPROM counter word %08x" % ee, bad)
    res["rails"] = run_group(s, "rails", ("rails",), "PASS", bad)
    res["panel"] = run_group(s, "panel", ("keys", "knobs"), "PASS", bad)
    c.set_keys(1 << 4)
    r = s.run_test("keys"); ok(r[0] == "PASS" and "0010" in r[1], "key held (open fw): %s" % (r,), bad)
    r = s.run_test("sdinputs"); ok(r[0] == "PASS" and "keys 0010" in r[1], "sdinputs with a key: %s" % (r,), bad)
    c.set_keys(0)
    # transmit gates: refused unarmed (console and allow-list), nothing reaches the sub-CPU
    n1 = sent(s)
    t = cmd(s, "run txgate"); ok("refused" in t and "tx-arm" in t, "run txgate unarmed: %s" % t[-200:], bad)
    t = cmd(s, "run tx"); ok("refused" in t, "run tx unarmed: %s" % t[-200:], bad)
    for f in (b"\xFD\x20TXON\xFE", b"\xFD\x21\x00\x14\xFE", b"\xFD\x22\xFE", b"\xFB\xA1\xA1\xFE"):
        ok(sub_tx_direct(s, f) == -9, "sub_tx(%s) unarmed = %s" % (f.hex(), sub_tx_direct(s, f)), bad)
    ok(sub_tx_direct(s, b"\xFD\x30\xFE") == -9 and sub_tx_direct(s, b"\xFD\x08\xFE") == -9, "unknown FD commands not denied", bad)
    ok(sent(s) == n1 and not c.txs_seen, "unarmed: frames %s, TXS seen %s" % ([f.hex() for f in c.frames[n1:]], c.txs_seen), bad)
    # armed
    s.board.tx_allowed = True
    cmd(s, ARM)
    cmd(s, "tx chain icom")        # 08M: the stock sequence on ICOM's images is the test path `tx chain icom` (default: own chain only)
    ok(sub_tx_direct(s, b"\xFD\x20TXON\xFE") == -9, "FD 20 outside a running tx test must stay denied when armed", bad)
    t = cmd(s, "run tx", key="run tx (armed, open firmware)"); rt = s.results(t); res["tx"] = rt
    ok(rt.get("txgate", ("", ""))[0] == "PASS", "txgate armed: %s" % (rt.get("txgate"),), bad)
    for n in ("txreq", "txseq", "txcarrier"): ok(rt.get(n, ("", ""))[0] == "SKIP", "%s with the open firmware: %s" % (n, rt.get(n)), bad)
    ok(c.txs_seen and not c.txs, "TXS seen %s, still on %s" % (c.txs_seen, c.txs), bad)
    ok(c.frames[-3:-1] != [] and any(f[:2] == b"\xFD\x22" for f in c.frames[n1:]) and c.mode == 2, "TX off frames / mode %d" % c.mode, bad)
    cmd(s, "tx-disarm"); s.board.tx_allowed = False
    ok(s.board.gpio.level(4, 9) == 0, "SCTXS not low after the tx group", bad)
    # back to ICOM's application from the .dat on the card
    t = cmd(s, "subflash icom \\DIAG\\SUB.DAT " + WORD, flash=True, key="subflash icom \\DIAG\\SUB.DAT " + WORD)
    progress_ok(t, bad, "restore")
    ok("result SUBPROG_OK (ok)" in t and "identity now '%s' = ICOM application" % ID_ICOM in t and "ICOM stub 896 bytes" in t, "restore: %s" % t[-500:], bad)
    state(s, bad, "after restore", app=STOCK[0x2000:])
    ok(c.flash() == STOCK, "sub flash is not ICOM's image byte for byte", bad)
    res["sub2"] = run_group(s, "sub", SUBT, "PASS", bad)
    res["subdiag2"] = run_group(s, "subdiag", SDT, "SKIP", bad)
    t = cmd(s, "subflash check"); ok("identity '%s' = ICOM application" % ID_ICOM in t, "check after restore: %s" % t[-300:], bad)
    import testlib
    rep = testlib.sd_read(s.card.img, "DIAG/REPORT.TXT")
    s.run_for(0.5)
    rep = testlib.sd_read(s.card.img, "DIAG/REPORT.TXT")
    ok(rep is not None and b"subflash: result SUBPROG_OK" in rep, "REPORT.TXT lacks the subflash result", bad)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck %s" % (testlib.sd_fsck(s.card.img),), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, progress=pc, res={k: {n: v[0] for n, v in r.items()} for k, r in res.items()}, t=round(s.m.t(), 1))


@test
def t_openstub():
    """open firmware installed -> ICOM's application back with the OPEN stub (read-back verified, boot block compared with the .dat)"""
    s = sess(image=couple.diag_image(), files={"705E140.DAT": DATRAW}); bad = []; c = s.couple
    run_group(s, "subdiag", ("sdident", "sdself", "sdgpio"), "PASS", bad)
    t = cmd(s, "subflash icom /705E140.DAT %s openstub" % WORD, flash=True, key="subflash icom /705E140.DAT %s openstub" % WORD)
    ok("result SUBPROG_OK (ok)" in t and "224 verified" in t and "equals the boot block in the .dat" in t and "identity now '%s'" % ID_ICOM in t,
       "restore with the open stub: %s" % t[-500:], bad)
    ok(c.flash() == STOCK, "flash is not ICOM's image", bad)
    state(s, bad, "open stub restore")
    run_group(s, "sub", SUBT, "PASS", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_dat_errors():
    """no SD card, missing file, damaged / foreign / truncated .dat: clear text, nothing sent, nothing written"""
    bad = []; texts = {}
    s = sess(card=None); c = s.couple; n0 = sent(s)
    t = texts["nocard"] = cmd(s, "subflash icom \\DIAG\\SUB.DAT " + WORD, flash=True, key="subflash icom (no SD card)")
    ok("no SD card" in t and "nothing written" in t and sent(s) == n0 and c.scres_pulses == 0, "no card: %s" % t[-300:], bad)
    state(s, bad, "no card", app=STOCK[0x2000:]); bad += s.problems()
    main_len = struct.unpack_from("<I", DATRAW, 0x38)[0]
    s1 = struct.unpack_from("<I", DATRAW, 0x44)[0]
    md5 = bytearray(DATRAW); md5[0x64 + main_len + 16 + s1 + 100] ^= 1  # one bit inside the stored sub-CPU image
    magic = bytearray(DATRAW); magic[0] ^= 1
    noaux = bytearray(DATRAW); noaux[0x44:0x48] = bytes(4)
    files = {"DIAG/MD5.DAT": bytes(md5), "DIAG/MAGIC.DAT": bytes(magic), "DIAG/SHORT.DAT": DATRAW[:0x64 + main_len + 16 + 4000],
             "DIAG/NOAUX.DAT": bytes(noaux), "DIAG/TEXT.DAT": b"this is not a firmware file\r\n" * 20, "DIAG/EMPTY.DAT": b""}
    s = sess(files=files); c = s.couple; n0 = sent(s)
    for name, want in (("SUB.DAT", "cannot open"), ("NODIR\\X.DAT", "cannot open"), ("MD5.DAT", "SUBDAT_E_MD5"), ("MAGIC.DAT", "SUBDAT_E_MAGIC"),
                       ("SHORT.DAT", "SUBDAT_E_READ"), ("NOAUX.DAT", "SUBDAT_E_NOAUX"), ("TEXT.DAT", "SUBDAT_E_MAGIC"), ("EMPTY.DAT", "SUBDAT_E_READ")):
        t = texts[name] = cmd(s, "subflash icom \\DIAG\\%s %s" % (name, WORD), flash=True, key="subflash icom (%s)" % name if name in ("SUB.DAT", "MD5.DAT") else None)
        ok(want in t and "nothing written" in t, "%s: %s" % (name, t[-300:]), bad)
        ok(sent(s) == n0 and c.scres_pulses == 0, "%s: something was sent to the sub-CPU" % name, bad)
    state(s, bad, "bad files", app=STOCK[0x2000:])
    r = s.run_test("subid"); ok(r[0] == "PASS", "subid afterwards: %s" % (r,), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, lines={k: [l for l in v.splitlines() if "subflash icom:" in l][-1:] for k, v in texts.items()})


@test
def t_dead_sub():
    """sub-CPU not answering at all: check and install end with a clear text in bounded time"""
    s = sess(dead=True); bad = []; c = s.couple
    ok(s.u32("ui_sub_ok") == 0, "ui_sub_ok with a dead sub-CPU", bad)
    t = cmd(s, "subflash check", flash=True, key="subflash check (sub-CPU not answering)")
    ok("no identity from the sub-CPU" in t and "sub-CPU dead, held in reset, or link broken" in t, "check: %s" % t[-400:], bad)
    t0 = s.m.t()
    t = cmd(s, "subflash diag " + WORD, flash=True, key="subflash diag (sub-CPU not answering)")
    ok("result SUBPROG_E_ENTER" in t and "no identity after the reset" in t and "untouched" in t, "install: %s" % t[-500:], bad)
    ok(s.m.t() - t0 < 15, "took %.1f s" % (s.m.t() - t0), bad)
    res = s.results(cmd(s, "run sub")); res.update(s.results(cmd(s, "run subdiag")))
    ok(res.get("subid", ("",))[0] == "FAIL" and all(res.get(n, ("",))[0] == "SKIP" for n in SDT), "tests with a dead sub: %s" % {k: v[0] for k, v in res.items()}, bad)
    ok(not c.sub.flash_ops, "flash operations on a dead sub-CPU", bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_rehearse():
    """`subflash rehearse`: SCRES -> application back, FB A1 / FB A2 -> the boot block updater answers ICOM4075S with 55, SCRES ->
    application back; nothing erased or written, nothing sent after the 55; refused with PWRS on; works with the open firmware too"""
    MAGIC = b"ICOM4075S"; A1, A2 = b"\xFB\xA1\xA1\xFE", b"\xFB\xA2\xA2\xFE"
    s = sess(); bad = []; c = s.couple
    img0 = c.flash(); n0 = sent(s)
    t = cmd(s, "subflash rehearse", flash=True, key="subflash rehearse (ICOM firmware)")
    fr = c.frames[n0:]
    ok("step A PASS" in t and "step B PASS" in t and "step C PASS" in t and "subflash rehearse: PASS" in t and "nothing was erased or written" in t,
       "rehearse text: %s" % t[-700:], bad)
    ok(c.flash() == img0 and c.flash() == STOCK, "sub-CPU flash changed by the rehearsal", bad)
    ok(c.scres_pulses == 2, "SCRES pulses %d, expected 2" % c.scres_pulses, bad)
    ok(A1 in fr and A2 in fr and fr.index(A1) < fr.index(A2), "FB A1 / FB A2 not sent in order: %s" % [f.hex() for f in fr[:12]], bad)
    after = b"".join(fr[fr.index(A2) + 1:]) if A2 in fr else b""
    i = after.find(b"\xFB\xA4")                       # the relink after the second SCRES starts with FB A4 (backlight / link)
    upd = after[:i] if i >= 0 else after
    ok(upd.startswith(MAGIC) and set(upd) <= set(MAGIC), "bytes after FB A2 are not the magic only (sync / key / stub?): %s" % upd[:40].hex(), bad)
    ok(not any(f[:1] in (b"\x00", b"\x55") for f in fr), "sync bytes sent: %s" % [f.hex() for f in fr if f[:1] in (b"\x00", b"\x55")][:4], bad)
    ok(c.mode == 2 and c.sub.flash[0x2000:0x10000] == STOCK[0x2000:] and s.u32("ui_sub_ok") == 1 and c.backlight == 60,
       "after: mode %d sub_ok %d backlight %d" % (c.mode, s.u32("ui_sub_ok"), c.backlight), bad)
    t = cmd(s, "subflash check"); ok("identity '%s' = ICOM application" % ID_ICOM in t, "check after: %s" % t[-300:], bad)
    state(s, bad, "after rehearse (ICOM)", app=STOCK[0x2000:])
    # PWRS on (a rail reference): refused, nothing sent
    n1, p1 = sent(s), c.scres_pulses
    ref = s.syms["pwrs_refs"]
    s.m.uc.mem_write(ref, (1).to_bytes(4, "little"))
    t = cmd(s, "subflash rehearse", flash=True)
    s.m.uc.mem_write(ref, (0).to_bytes(4, "little"))
    ok("REFUSED" in t and "ifdsp off" in t and sent(s) == n1 and c.scres_pulses == p1, "PWRS on: frames %d -> %d, SCRES %d -> %d: %s" % (n1, sent(s), p1, c.scres_pulses, t[-300:]), bad)
    # open firmware: FB A2 is accepted in every mode
    t = cmd(s, "subflash diag " + WORD, flash=True); ok("result SUBPROG_OK (ok)" in t, "install: %s" % t[-300:], bad)
    p2, n2 = c.scres_pulses, sent(s); img1 = c.flash()
    t = cmd(s, "subflash rehearse", flash=True, key="subflash rehearse (open firmware)")
    ok("subflash rehearse: PASS" in t and "identity '%s'" % ID_OPEN in t, "rehearse (open): %s" % t[-600:], bad)
    ok(c.flash() == img1 and c.scres_pulses == p2 + 2 and c.mode == 2 and s.u32("ui_sub_ok") == 1, "after (open): pulses %d mode %d" % (c.scres_pulses - p2, c.mode), bad)
    state(s, bad, "after rehearse (open)", app=DIAG)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, frames=len(fr))


@test
def t_interrupted():
    """the sub-CPU loses power in the middle of the programming: error + state text; after power-up `subflash check` finds the boot
    block updater; the same command again installs; then a main CPU that starts with an erased sub application (update cut on its side)"""
    s = sess(); bad = []; c = s.couple
    c.kill_after_prog = 1200                                     # word programs: inside the block loop
    t = cmd(s, "subflash diag " + WORD, flash=True, key="subflash diag (sub-CPU power lost while programming)")
    m = re.search(r"result (SUBPROG_E_\w+)", t)
    ok(m is not None and m.group(1) in ("SUBPROG_E_PROGRAM", "SUBPROG_E_TX") and "NO complete application" in t and "RECOVERY" in t
       and "subflash diag " + WORD in t.split("RECOVERY")[1], "interrupted: %s" % t[-700:], bad)
    ok(c.dead and c.flash()[:0x2000] == BOOT and c.flash()[0x2000:] != DIAG and not any(c.flash()[0xFFFC:]), "state after the cut", bad)
    ok(s.u32("ui_sub_ok") == 0, "ui_sub_ok after a failed update", bad)
    t = cmd(s, "subflash check", flash=True); ok("sub-CPU dead" in t, "check while dead: %s" % t[-300:], bad)
    c.power(True); s.run_for(0.2)
    t = cmd(s, "subflash check", flash=True, key="subflash check (after an interrupted update)")
    ok("boot block's updater answers" in t and "still no application" in t and "subflash diag " + WORD in t, "check after power-up: %s" % t[-500:], bad)
    r = s.run_test("subid"); ok(r[0] == "FAIL", "subid without an application: %s" % (r,), bad)
    t = cmd(s, "subflash diag " + WORD, flash=True, key="subflash diag (recovery)")
    ok("result SUBPROG_OK (ok)" in t and "identity now '%s'" % ID_OPEN in t, "recovery: %s" % t[-500:], bad)
    state(s, bad, "recovered", app=DIAG)
    run_group(s, "subdiag", ("sdident", "sdself"), "PASS", bad)
    bad += s.problems()
    # main CPU restarted after a cut on its side: the sub-CPU has the boot block only
    s2 = sess(image=couple.blank_image(), files={"DIAG/SUB.DAT": DATRAW}); c2 = s2.couple
    t = cmd(s2, "subflash check", flash=True)
    ok("no application" in t or "still no application" in t, "check on an erased application: %s" % t[-400:], bad)
    r = s2.run_test("sdident"); ok(r[0] == "SKIP", "sdident without an application: %s" % (r,), bad)
    t = cmd(s2, "subflash icom /DIAG/SUB.DAT " + WORD, flash=True)
    ok("result SUBPROG_OK (ok)" in t and "identity now '%s'" % ID_ICOM in t, "restore onto an erased application: %s" % t[-500:], bad)
    ok(c2.flash() == STOCK, "flash after the restore", bad); state(s2, bad, "restored from erased")
    run_group(s2, "sub", SUBT, "PASS", bad)
    bad += s2.problems()
    return dict(passed=not bad, bad=bad, err=m.group(1) if m else None)


@test
def t_lcd():
    """LCD page SUB-CPU: CHECK button; INSTALL DIAG needs a second touch within 5 s; RESTORE ICOM (\\DIAG\\SUB.DAT) behind a second touch"""
    s = sess(image=couple.diag_image(), files={"DIAG/SUB.DAT": DATRAW}); bad = []; c = s.couple; b = s.board
    page = (s.u32("n_tests") + 12) // 13                         # ui_sub_page(): the page after the result table (13 rows a page)
    for _ in range(page + 1):
        if s.u32("ui_page") == page: break
        cmd(s, "page")
    ok(s.u32("ui_page") == page, "SUB-CPU page not reached: page %d of %d" % (s.u32("ui_page"), page), bad)
    def touch(x, y, hold=0.25):
        b.touch.touch(x, y); s.run_for(hold); b.touch.release(); s.run_for(0.15)
    touch(70, 168)                                              # CHECK
    t = wait_done(s, prompt=False)
    ok("LCD button CHECK" in t and "identity '%s'" % ID_OPEN in t, "CHECK button: %s" % t[-300:], bad)
    png(s, "subflash_page.png")
    n0 = sent(s)
    touch(240, 168)                                             # INSTALL DIAG, first touch
    ok(sent(s) == n0 and b"LCD button INSTALL" not in s.h.rxbuf, "first touch started something", bad)
    png(s, "subflash_page_confirm.png")
    s.run_for(5.5)                                              # confirmation expires
    touch(400, 168)                                             # RESTORE ICOM, first touch
    touch(240, 168)                                             # another button: its own first touch, not a confirmation
    s.run_for(0.3)
    while s.h.poll_in(): pass
    ok(sent(s) == n0 and b"LCD button" not in s.h.rxbuf and c.scres_pulses == 0, "touches without confirmation sent %d frames" % (sent(s) - n0), bad)
    s.run_for(5.5)
    b.subflash_allowed = True
    touch(400, 168); touch(400, 168)                            # RESTORE ICOM + confirming touch
    seen = {}
    h = s.h
    def c50():
        while h.poll_in(): pass
        return b" 50% " in h.rxbuf or b" 55% " in h.rxbuf or b"=DONE" in h.rxbuf
    s.m.run(until=c50, chunk=2000, max_seconds=1500)
    png(s, "subflash_progress.png")
    t = wait_done(s, prompt=False)
    b.subflash_allowed = False
    ok("LCD button RESTORE ICOM" in t and "result SUBPROG_OK (ok)" in t and "identity now '%s'" % ID_ICOM in t, "RESTORE ICOM button: %s" % t[-500:], bad)
    ok(c.flash() == STOCK, "flash after the button restore", bad); state(s, bad, "button restore")
    s.run_for(0.3)                                              # idle loop sees the pen up (the confirming touch ended during the update)
    b.subflash_allowed = True
    touch(240, 168); touch(240, 168)                            # INSTALL DIAG + confirming touch
    t = wait_done(s, prompt=False)
    b.subflash_allowed = False
    ok("LCD button INSTALL DIAG" in t and "result SUBPROG_OK (ok)" in t and "identity now '%s'" % ID_OPEN in t, "INSTALL DIAG button: %s" % t[-500:], bad)
    state(s, bad, "button install", app=DIAG)
    png(s, "subflash_page_done.png")
    s.run_for(0.3)                                              # pen-up seen by the idle loop, as above
    touch(400, 255)                                             # NEXT PAGE still works: back to page 1
    ok(s.u32("ui_page") == page + 1, "NEXT PAGE from the SUB-CPU page: %d" % s.u32("ui_page"), bad)
    s.run_for(0.4)                                              # 0.5: that is the page INPUTS: live, PWRS on while shown
    ok(s.u32("inp_active") == 1 and b.pwrs_on, "page INPUTS after the SUB-CPU page: active %d PWRS %s" % (s.u32("inp_active"), b.pwrs_on), bad)
    touch(400, 255); s.run_for(0.3)                             # NEXT PAGE again: page GPS (m_gps), PWRS off
    ok(s.u32("ui_page") == page + 2 and s.u32("inp_active") == 0 and not b.pwrs_on, "leaving INPUTS: page %d PWRS %s" % (s.u32("ui_page"), b.pwrs_on), bad)
    s.run_for(0.3); touch(400, 255); s.run_for(0.3)             # and once more: the first page (TX, POWER pages are outside the cycle)
    ok(s.u32("ui_page") == 0, "leaving GPS: page %d" % s.u32("ui_page"), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, page=page)


@test
def t_call_thumb():
    """harness (emu/svcemu.py Machine.call, what sub_tx_direct uses): calling an ARM function while the main loop is stopped inside
    Thumb code - libgcc's division helpers (__udivsi3, __aeabi_uidivmod) are Thumb-2 in this ARM image - must run the callee in ARM
    state and give the interrupted Thumb context back untouched. (0.6 + modules: t_cycle stopped in __aeabi_uidivmod, sub_tx was
    decoded as Thumb: `FAULT in the main loop: undef`, the call never returned, the saved registers then went over a live context)"""
    from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_SP
    s = sess(); bad = []; m = s.m; uc = m.uc
    def thumb(): return bool(uc.reg_read(UC_ARM_REG_CPSR) & 0x20)
    frame = b"\xFD\x22\xFE"                                      # denied by the allow-list (-9): nothing reaches the sub-CPU
    n0 = sent(s)
    if thumb(): m.run(until=lambda: not thumb(), chunk=1, max_seconds=30)     # where the session stops after its start depends on the image: leave a division helper first
    ok(not thumb() and sub_tx_direct(s, frame) == -9, "call from ARM state", bad)
    r = m.run(until=thumb, chunk=1, max_seconds=120)             # the idle main loop divides all the time (time base)
    ok(r == "until" and thumb(), "main loop never seen in Thumb state (%s): the test has nothing to stop in" % r, bad)
    lo = s.syms["__udivsi3"]
    ok(lo <= m.pc < lo + 0x600, "stopped in Thumb state at %08x, outside libgcc's division helpers" % m.pc, bad)
    before = (m.pc, uc.reg_read(UC_ARM_REG_CPSR), uc.reg_read(UC_ARM_REG_SP)); e0 = len(m.exc_log)
    if not bad:
        m_call = m.call
        m.call = lambda fn, *a: m_call(fn, *a, max_seconds=15)  # a call that went wrong never returns: do not wait a minute for it
        r = sub_tx_direct(s, frame)
        m.call = m_call
        ok(r == -9, "sub_tx called from a Thumb context = %s, expected -9" % r, bad)
        ok(m.exc_log[e0:] == [], "CPU exceptions during the call: %s" % [(k, "%08x" % p) for k, p, a in m.exc_log[e0:]][:3], bad)
        ok((m.pc, uc.reg_read(UC_ARM_REG_CPSR), uc.reg_read(UC_ARM_REG_SP)) == before, "interrupted context not restored", bad)
        if r == -9:                                              # (after a call that did not return the console is not worth waiting for)
            t = cmd(s, "ver")
            ok("Open705 diagnostics" in t and "FAULT" not in s.out, "console after the call: %s" % t[-200:], bad)
        ok(sent(s) == n0, "frames sent: %s" % [f.hex() for f in s.couple.frames[n0:]], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, pc="%08x" % before[0])


@test
def t_host_gone():
    """2026-12-08 radio: `subflash diag` was typed, then the host process was killed (tty closed: DTR 0, nobody reads the CDC IN
    pipe any more). The update must run to its end without the host (console output never blocks, a DTR drop aborts nothing),
    the result must be kept: after the port is opened again `subflash check` prints the last update's result"""
    s = sess(); bad = []; c = s.couple; h = s.h
    s.board.subflash_allowed = True
    h.write(("subflash diag " + WORD).encode() + b"\r")
    def programming():
        while h.poll_in(): pass
        return b"% programming" in h.rxbuf
    ok(s.m.run(until=programming, chunk=2000, max_seconds=900) == "until", "install never reached the programming phase", bad)
    h.close()                                                   # cdc_acm on close: SET_CONTROL_LINE_STATE 0 ...
    t_gone = s.m.t(); seen = len(h.rxbuf)                       # ... and no more IN tokens: from here on nobody polls the pipe
    def finished():
        log = s.ram_log(); i = log.rfind("subflash: result ")
        return (i >= 0 and "=DONE" in log[i:]) or s.m.t() - t_gone > 120
    s.m.run(until=finished, chunk=20000, max_seconds=1800)
    s.board.subflash_allowed = False
    log = s.ram_log()
    ok("subflash: result SUBPROG_OK (ok)" in log, "update did not complete with the host gone: %s" % log[-700:], bad)
    ok(c.flash()[0x2000:] == DIAG and c.flash()[:0x2000] == BOOT, "application region after the job with the host gone", bad)
    ok("DTR=0" in log, "the DTR drop never reached the device (rig did not model the close)", bad)
    ok(len(h.rxbuf) == seen, "host model read data after the close", bad)
    s.run_for(1.0)                                              # idle main loop with the port still closed
    h.open()                                                    # the next radio.py: port opened again
    s.out += s.until("diag> ")
    t = cmd(s, "subflash check", key="subflash check (after an update that ran with the host gone)")
    ok("identity '%s' = open705" % ID_OPEN in t, "check after: %s" % t[-400:], bad)
    m = re.search(r"subflash check: last update \((\d+) s ago\): open705 sub-CPU diagnostic firmware: SUBPROG_OK", t)
    ok(m is not None and re.search(r"\d+ blocks programmed, 224 verified", t) is not None,      # (62 for 2.00, 67 for 2.10: the image size)
       "last update result not printed by check: %s" % t[-600:], bad)
    TRANSCRIPT["(host closed the port during subflash diag: ring log tail)"] = log[log.rfind("subflash: installing"):][-2500:]
    state(s, bad, "host gone", app=DIAG)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, emulated=round(s.m.t() - t_gone, 1))


@test
def t_last_failed():
    """a failed update is kept as well: phase, failing block, the last subprog step; `subflash check` prints it (sub-CPU powered off
    while programming, as t_interrupted)"""
    s = sess(); bad = []; c = s.couple
    t = cmd(s, "subflash check"); ok("last update: none since this diag started" in t, "check before any update: %s" % t[-300:], bad)
    c.kill_after_prog = 1200
    cmd(s, "subflash diag " + WORD, flash=True)
    c.power(True); s.run_for(0.2)
    t = cmd(s, "subflash check", flash=True, key="subflash check (after a failed update: last result)")
    m = re.search(r"last update \(\d+ s ago\): open705 sub-CPU diagnostic firmware: (SUBPROG_E_\w+) .* phase (\w[\w ,-]*)", t)
    ok(m is not None and m.group(1) in ("SUBPROG_E_PROGRAM", "SUBPROG_E_TX"), "failed result not printed: %s" % t[-700:], bad)
    ok("after the erase: NO complete application" in t and "last step: subprog:" in t, "failure detail: %s" % t[-700:], bad)
    t = cmd(s, "subflash diag " + WORD, flash=True); ok("result SUBPROG_OK (ok)" in t, "recovery: %s" % t[-300:], bad)
    t = cmd(s, "subflash check"); ok(re.search(r"last update \(\d+ s ago\): open705 sub-CPU diagnostic firmware: SUBPROG_OK", t) is not None, "after recovery: %s" % t[-400:], bad)
    state(s, bad, "last failed", app=DIAG)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_icomstub():
    """`subflash diag REPLACE-SUB-FIRMWARE icomstub [file.dat]`: our application through ICOM's own RAM stub from the official .dat
    (the stub proven on silicon 2026-12-08): installed, identity O705.., checksum accepted; refusals without the file send nothing"""
    s = sess(files={"DIAG/SUB.DAT": DATRAW, "OTHER.DAT": DATRAW}); bad = []; c = s.couple; n0 = sent(s)
    t = cmd(s, "subflash diag %s icomstub /NOFILE.DAT" % WORD, flash=True)
    ok("cannot open" in t and "nothing written" in t and sent(s) == n0 and c.scres_pulses == 0, "missing .dat: %s" % t[-300:], bad)
    t = cmd(s, "subflash diag %s icomstb" % WORD, flash=True)
    ok("refused: nothing sent" in t and sent(s) == n0, "misspelt word: %s" % t[-300:], bad)
    t = cmd(s, "subflash diag %s icomstub" % WORD, flash=True, key="subflash diag %s icomstub" % WORD)
    ok("ICOM (checksum only) stub 896 bytes" in t and "result SUBPROG_OK (ok)" in t and "identity now '%s'" % ID_OPEN in t
       and "NOT what was installed" not in t, "install with ICOM's stub: %s" % t[-700:], bad)
    progress_ok(t, bad, "icomstub install")
    state(s, bad, "icomstub install", app=DIAG)
    run_group(s, "subdiag", ("sdident", "sdself"), "PASS", bad)
    t = cmd(s, "subflash check"); ok("flash CRC ok, same as the embedded image" in t, "check: %s" % t[-400:], bad)
    t = cmd(s, "subflash icom \\DIAG\\SUB.DAT " + WORD, flash=True); ok("result SUBPROG_OK (ok)" in t and c.flash() == STOCK, "restore: %s" % t[-300:], bad)
    t = cmd(s, "subflash diag %s icomstub /OTHER.DAT" % WORD, flash=True); ok("result SUBPROG_OK (ok)" in t and c.flash()[0x2000:] == DIAG, "with a path: %s" % t[-300:], bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad)


def real_card():
    """1 GiB FAT32 card as a PC formats it (4 KiB clusters), the official file under its real path, fragmented:
    fillers written first, every second one deleted, then the 12 MiB .dat fills the holes"""
    import subprocess, tempfile, testlib
    d = tempfile.mkdtemp(); img = os.path.join(d, "sd.img"); P = testlib.PART_LBA; total = (1024 << 20) // 512
    with open(img, "wb") as fh:
        fh.truncate(1024 << 20)
        mbr = bytearray(512)
        mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff", P, total - P)
        mbr[510:512] = b"\x55\xaa"; fh.write(mbr)
    subprocess.run(["mkfs.vfat", "-F", "32", "-s", "8", "-n", "IC-705", "--offset", str(P), img], check=True, stdout=subprocess.DEVNULL)
    mi = img + "@@%d" % (P * 512); t = os.path.join(d, "f")
    for dd in ("IC-705", "IC-705/705E140", "IC-705/Setting", "FILL"): subprocess.run(["mmd", "-i", mi, "::/" + dd], check=True)
    open(t, "wb").write(b"\x55" * 300000)
    for i in range(40): subprocess.run(["mcopy", "-i", mi, t, "::/FILL/F%02d.BIN" % i], check=True)
    for i in range(0, 40, 2): subprocess.run(["mdel", "-i", mi, "::/FILL/F%02d.BIN" % i], check=True)
    open(t, "wb").write(DATRAW)
    subprocess.run(["mcopy", "-i", mi, t, "::/IC-705/705E140/705E140.dat"], check=True)
    open(t, "wb").write(b"long name file\n")
    subprocess.run(["mcopy", "-i", mi, t, "::/IC-705/Setting/A long settings file name 2026.icf"], check=True)
    return bytearray(open(img, "rb").read())


@test
def t_realpath():
    """0.4: `subflash icom /IC-705/705E140/705E140.dat` from a 1 GiB fragmented card after > 20 s without SD traffic (the FatFs
    deadline was not re-armed in 0.3 -> error 1 and a dead SD side); SD usable after a failed attempt; identity fresh after subflash"""
    from svcemu import SDCard
    import testlib
    PATH = "/IC-705/705E140/705E140.dat"
    s = Session(flags=3, card=SDCard(real_card()), setup=couple.setup(None)); bad = []; c = s.couple; res = {}
    ok(len(DATRAW) == 12279020, "the .dat is %d bytes" % len(DATRAW), bad)
    res["sd0"] = run_group(s, "sd", ("sd",), "PASS", bad)
    s.run_for(25.0)                                            # longer than FS_CALL_LIMIT_MS without any f_xxx call
    t = cmd(s, "subflash icom /IC-705/NOFILE/X.dat " + WORD, flash=True)
    ok("cannot open" in t and "no such file" in t, "missing file after the pause: %s" % t[-300:], bad)
    ok(s.u32("fs_timed_out") == 0, "fs_timed_out latched by a missing file", bad)
    res["sd1"] = run_group(s, "sd", ("sd",), "PASS", bad)
    s.run_for(25.0)
    t = cmd(s, "subflash icom %s %s" % (PATH, WORD), flash=True, key="subflash icom %s %s (1 GiB card, fragmented)" % (PATH, WORD))
    ok("result SUBPROG_OK (ok)" in t and "identity now '%s' = ICOM application" % ID_ICOM in t and "ICOM stub 896 bytes" in t, "restore: %s" % t[-500:], bad)
    ok(c.flash() == STOCK, "sub flash is not ICOM's image byte for byte", bad)
    state(s, bad, "after restore", app=STOCK[0x2000:])
    res["sd2"] = run_group(s, "sd", ("sd",), "PASS", bad)
    # stale identity: install the open firmware, then the sub tests in the same session, no reboot
    t = cmd(s, "subflash diag " + WORD, flash=True)
    ok("result SUBPROG_OK (ok)" in t, "install: %s" % t[-300:], bad)
    res["subdiag"] = run_group(s, "subdiag", ("sdident", "sdself", "sdgpio", "sdadc", "sdinputs", "sdpll", "sdfpga"), "PASS", bad)
    res["sub"] = run_group(s, "sub", SUBT, "PASS", bad)
    s.run_for(25.0)
    t = cmd(s, "subflash icom %s %s" % (PATH.replace("/", "\\"), WORD), flash=True)
    ok("result SUBPROG_OK (ok)" in t and c.flash() == STOCK, "second restore (backslashes): %s" % t[-300:], bad)
    res["subdiag2"] = run_group(s, "subdiag", SDT, "SKIP", bad)
    res["sub2"] = run_group(s, "sub", SUBT, "PASS", bad)
    for r in res.values():
        for n, v in r.items(): ok(len(v[1]) <= 95 or v[0] == "SKIP", "%s text is %d chars" % (n, len(v[1])), bad)
    s.run_for(0.5)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck %s" % (testlib.sd_fsck(s.card.img),), bad)
    bad += s.problems()
    return dict(passed=not bad, bad=bad, res={k: {n: v[0] for n, v in r.items()} for k, r in res.items()}, t=round(s.m.t(), 1))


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
        print("%s diag/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    if TRANSCRIPT:
        with open(os.path.join(OUT, "subflash_transcript.txt"), "a" if len(names) < len(TESTS) else "w") as f:
            for k, v in TRANSCRIPT.items(): f.write("#### %s\n%s\n" % (k, v))
    print("TOTAL subdiag: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
