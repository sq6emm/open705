#!/usr/bin/env python3
"""Emulation tests of `blupdate` (main/bootloader/core/blupd.c): the bootloader replaces itself (flash 0x000000-0x0FFFFF).

    python3 emu/test_blupdate.py [test ...]      (tools container, after scripts/build.sh)

  verify     `blupdate <file>` without token: file checked, token printed, NOTHING written
  update     with the token: region == the new image, firmware-main untouched, block 0 written last,
             the new bootloader starts from the reset vector and starts firmware-main
  refused    wrong / missing token, wrong size, damaged header / body, state block not empty, a firmware-main
             package, ICOM's .dat: nothing written
  powercut   a power cut inside EVERY erase / program command of the update (flash reconstructed from the
             recorded commands, torn command included), classified from the content; sampled points of
             every class are really started from the reset vector. THE BRICK WINDOW IS REPORTED, not hidden:
             there is one copy of the bootloader, so every cut between the first changed block and the
             end of block 0 leaves a radio whose start code refuses the body (LED pattern) or does not run.
"""
import os, struct, sys, time, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from testlib import *
import svcemu
from svcemu import Machine, SDCard
import mkbl

CMD = "OPEN705/CMD.TXT"
_m = {}


def mach(flash, files=None, **kw):
    kw.setdefault("usb", False)
    return Machine(flash, SDCard(mk_sd(files or {})), syms(), **kw)


def new_image():
    """a different bootloader build: the same code with another version text in the body and in the header"""
    if "new" not in _m:
        body = rd(os.path.join(BUILD, "svc.bin"))
        assert BL_TEXT.encode() in body
        body = body.replace(BL_TEXT.encode(), b"bootloader 0.9")
        img = mkbl.pack(rd(os.path.join(BUILD, "boot.bin")), body, "bootloader 0.9 test")
        img = img[0] if isinstance(img, tuple) else img
        assert len(img) == 0x100000 and img != bl_image()
        _m["new"] = bytes(img)
    return _m["new"]


def token(img): return "YES-BLUPDATE-%08x" % zlib.crc32(img)


def apply(f, op, torn=False):
    if op[0] == "e": f[op[1]:op[1] + (0x8000 if torn else 0x10000)] = b"\xff" * (0x8000 if torn else 0x10000)
    else:
        d = op[2][:len(op[2]) // 2] if torn else op[2]
        for i, b in enumerate(d): f[op[1] + i] &= b


def power_on(flash, secs=4.0):
    """start from the reset vector without a card: -> (what, version text the body logged)"""
    m = Machine(flash, None, syms(), usb=False)
    m.stop_at["handover"] = True
    try: r = m.run(until=lambda: m.phase != "boot" or m.t() > secs, max_seconds=300)
    except Exception as e: return "NOTHING (%s)" % str(e)[:60], ""
    if m.phase == "boot": return "NOTHING (start code: %s)" % (r if r != "until" else "refuses the body, LED pattern"), ""
    r = go(m)
    log = ringlog(m)
    ver = "0.9" if "bootloader 0.9" in log else BL_TEXT.split()[-1] if BL_TEXT in log else "?"
    return "bootloader %s -> %s" % (ver, r), ver


def ref():
    if "ref" not in _m:
        fl = mk_flash(fwm("ok")); new = new_image()
        m = mach(fl, {"NEW.BIN": new, CMD: ("blupdate /NEW.BIN %s\n" % token(new)).encode()}); m.allow_bl = True
        r = m.run(until=in_menu(m), max_seconds=1800)
        _m["ref"] = (fl, m, r)
    return _m["ref"]


def t_verify():
    fl = mk_flash(fwm("ok")); new = new_image()
    m = mach(fl, {"NEW.BIN": new, CMD: b"blupdate /NEW.BIN\nboot\n"})
    r = go(m); log = sdlog(m)
    res = dict(run=r, flash_unchanged=m.flash_now()[:0xF0000] == fl[:0xF0000] and m.flash_now()[0x100000:] == fl[0x100000:],
               erases=[hex(o[1]) for o in m.ops if o[0] == "e"], token_printed=("blupdate /NEW.BIN " + token(new)) in log,
               log=[l.split("] ", 1)[1] for l in log.splitlines() if "blupdate" in l or "power cut" in l.lower()][:6], violations=m.violations)
    res["pass"] = bool(r == "fwm" and res["flash_unchanged"] and not res["erases"] and res["token_printed"] and not m.violations)
    return res


def t_update():
    fl, m, r = ref(); new = new_image(); f = m.flash_now(); ops = m.ops
    low = [i for i, o in enumerate(ops) if o[1] < 0x100000]
    b0 = [i for i in low if ops[i][1] < 0x10000]
    rest = [i for i in low if ops[i][1] >= 0x10000]
    after, ver = power_on(f)
    log = sdlog(m)
    res = dict(run=r, region_equals_new_image=f[:0x100000] == new, firmware_main_untouched=f[0x100000:0xFF0000] == fl[0x100000:0xFF0000],
               commands=dict(total=len(ops), below_0x100000=len(low), block0=len(b0)),
               block0_written_last=bool(b0 and rest and min(b0) > max(rest)),
               blocks_erased_below_0x100000=sorted({hex(ops[i][1]) for i in low if ops[i][0] == "e"}),
               then_power_on=after, violations=m.violations,
               log=[l.split("] ", 1)[1] for l in log.splitlines() if "blupdate" in l or "written" in l][-5:])
    res["pass"] = bool(r == "reset:wdt" and res["region_equals_new_image"] and res["firmware_main_untouched"] and res["block0_written_last"]
                       and after == "bootloader 0.9 -> fwm" and not m.violations)
    return res


def t_refused():
    fl = mk_flash(fwm("ok")); new = new_image(); tok = token(new)
    def hdr_fix(b):
        b = bytearray(b); struct.pack_into("<I", b, 0x440, zlib.crc32(bytes(b[0x400:0x440]))); return bytes(b)
    cases = {}
    cases["wrong_token"] = (new, "YES-BLUPDATE-00000000", "wrong token")
    cases["token_of_other_file"] = (new, token(bl_image()), "wrong token")
    x = bytearray(new); x[0x20000] ^= 1; cases["body_bit"] = (bytes(x), token(bytes(x)), "not a valid bootloader image")
    x = bytearray(new); x[0x410] ^= 1; cases["header_bit"] = (bytes(x), token(bytes(x)), "header CRC")
    x = bytearray(hdr_fix(x)); cases["header_resealed_only"] = (bytes(x), token(bytes(x)), "not a valid bootloader image")
    x = bytearray(new); x[0xF0000] = 0xFE; cases["state_block_not_empty"] = (bytes(x), token(bytes(x)), "state block")
    x = bytearray(new); x[3] ^= 0xFF; cases["no_vectors"] = (bytes(x), token(bytes(x)), "vector table")
    x = bytearray(new); x[4] ^= 0x01; cases["start_code_bit"] = (bytes(x), token(bytes(x)), "block 0 CRC")
    x = bytearray(new); x[0x900] ^= 0x10; cases["ram_stage_bit"] = (bytes(x), token(bytes(x)), "block 0 CRC")
    cases["short"] = (new[:-0x10000], token(new[:-0x10000]), "exactly")
    cases["fwm_package"] = (fwm("ok"), token(fwm("ok")), "exactly")
    icom = rd(os.path.join(IN, "705E140.dat"))[:0x100000]; cases["not_a_bootloader"] = (icom, token(icom), "not a valid bootloader image")
    out = {}
    for name, (data, t, must) in cases.items():
        m = mach(fl, {"X.BIN": data, CMD: ("blupdate /X.BIN %s\n" % t).encode()}); m.allow_bl = True
        r = go(m); log = sdlog(m)
        out[name] = dict(run=r, flash_unchanged=m.flash_now() == fl, write_commands=len(m.ops), msg=[l.split("] ", 1)[1][:150] for l in log.splitlines() if "ERR" in l][-1:],
                         violations=m.violations)
        out[name]["ok"] = bool(r == "menu" and out[name]["flash_unchanged"] and not m.ops and must in log and not m.violations)
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def classify(g, old, new):
    b0 = bytes(g[:0x10000]); body = bytes(g[0x10000:0xF0000])
    if b0 == new[:0x10000] and body == new[0x10000:0xF0000]: return "new bootloader"
    if b0 == old[:0x10000] and body == old[0x10000:0xF0000]: return "old bootloader"
    if b0 == old[:0x10000]: return "BRICK (old start code, body no longer its own)"
    if b0 == new[:0x10000]: return "BRICK (new start code, body incomplete)"
    return "BRICK (block 0 incomplete)"


def t_powercut():
    fl, m, r = ref(); new = new_image(); old = fl[:0x100000]; ops = m.ops
    f = bytearray(fl); hist = {}; firsts = {}; lasts = {}; samples = {}
    for i, o in enumerate(ops):
        g = bytearray(f); apply(g, o, torn=True)
        c = classify(g, old, new)
        hist[c] = hist.get(c, 0) + 1; firsts.setdefault(c, i); lasts[c] = i; samples.setdefault(c, []).append(i)
        apply(f, o)
    final_ok = bytes(f) == m.flash_now()
    brick = sorted(i for c, v in samples.items() if c.startswith("BRICK") for i in v)
    emu = {}
    for c, idx in samples.items():
        for i in sorted({idx[0], idx[len(idx) // 2], idx[-1]}):
            g = bytearray(fl)
            for o in ops[:i]: apply(g, o)
            apply(g, ops[i], torn=True)
            got, ver = power_on(bytes(g))
            want = "NOTHING" if c.startswith("BRICK") else "bootloader %s -> fwm" % ("0.9" if c.startswith("new") else BL_TEXT.split()[-1])
            emu["cut_in_command_%d (%s 0x%06x): %s" % (i, "erase" if ops[i][0] == "e" else "program", ops[i][1], c)] = dict(started=got, ok=got.startswith(want))
    contiguous = brick == list(range(brick[0], brick[-1] + 1)) if brick else False
    res = dict(commands=len(ops), reconstruction_matches_final_flash=final_ok, classes=hist, first_command_of_each_class=firsts, last_command_of_each_class=lasts,
               brick_points=len(brick), brick_window_commands=[brick[0], brick[-1]] if brick else None, brick_window_is_one_contiguous_span=contiguous,
               brick_window_first_command="%s 0x%06x" % ("erase" if ops[brick[0]][0] == "e" else "program", ops[brick[0]][1]) if brick else None,
               brick_window_last_command="%s 0x%06x" % ("erase" if ops[brick[-1]][0] == "e" else "program", ops[brick[-1]][1]) if brick else None,
               firmware_main_never_touched=all(o[1] < 0x100000 or o[1] >= 0xFF0000 for o in ops), emulated=emu)
    # honest pass condition: classification confirmed by emulation everywhere, the window is one span that ends with block 0,
    # nothing outside the bootloader region and the scratch block is written. The window itself is NOT zero.
    res["pass"] = bool(final_ok and brick and contiguous and ops[brick[-1]][1] < 0x10000 and res["firmware_main_never_touched"]
                       and all(v["ok"] for v in emu.values()) and "old bootloader" in hist and bytes(f[:0x100000]) == new)
    return res


TESTS = dict(verify=t_verify, update=t_update, refused=t_refused, powercut=t_powercut)
if __name__ == "__main__":
    sys.exit(run_tests(TESTS, "blupdate", sys.argv[1:]))
