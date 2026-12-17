#!/usr/bin/env python3
"""Bootloader 0.3: the XIP-after-write fix (main/bootloader/core/flash.c fl_xip_refresh) and `flash xipcheck` (main/bootloader/core/xipchk.c).

    python3 emu/test_xipcache.py [test ...]      (tools container, after scripts/build.sh and the 0.2 probe build below)

The emulator's flash has no read cache, so 0.2's defect never showed here. svcemu.Machine.enable_xip_sticky()
adds the hypothesis of docs/REVIEW_RELEASE_FABLE.md B5 as a model: the XIP line read by enter_manual()'s
dummy read (made with DRCR = 0) is not cleared by the RCF flush and keeps its old bytes until 32 other
lines have been read through XIP. With the model:

  bl02_blupdate_stale   bootloader 0.2 (the radio's, build/stale_bl02_70f2a8882957) updating itself to 0.3
                        fails at block 0x010000 with "verify (XIP) mismatch", 10 attempts, manual read-back
                        good, flash left mixed = what the radio did on 2026-12-07 (docs/STATUS.md)
  bl03_blupdate_stale   the tree's bootloader (0.3 and later) updating itself under the same model: written, verified, starts
  xipcheck_stale        `flash xipcheck YES-SCRATCH` on 0.3: VERDICT CONFIRMED, round 4 (0.3 order) clean,
                        scratch block restored, nothing else written
  probe02_stale         the same experiment as the probe main/probes/xipcheck on bootloader 0.2 through `go`
                        (built against the kept 0.2 build): VERDICT CONFIRMED
and without it (the emulator as before):
  bl02_to_03            0.2 -> blupdate -> 0.3 -> starts firmware-main (the update path of the radio)
  xipcheck_plain        VERDICT NOT REPRODUCED, restored          probe02_plain   the same through the probe
  xipcheck_refused      no token / firmware-main in the scratch block: nothing written

0.2 probe build:  scripts/dk.sh probe02 make -C main/probes SVCB=../../build/stale_bl02_70f2a8882957 \\
                      B=../../build/stale_bl02_70f2a8882957/probes ONLY=xipcheck"""
import os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from testlib import *
import svcemu
from svcemu import Machine, SDCard
import mkbl
BL_CUR = BL_TEXT.split()[-1]                 # the version of the tree's bootloader (svc.h BL_VERSION_STR), e.g. "0.4"

CMD = "OPEN705/CMD.TXT"
OLD = os.path.join(BUILD, "stale_bl02_70f2a8882957")         # bootloader 0.2 70f2a8882957 = the radio's (kept build)


def old_image(): return rd(os.path.join(OLD, "open705_bootloader.bin"))
def old_syms(): return svcemu.load_syms(os.path.join(OLD, "svc.sym"))
def old_boot_ccnt(): return svcemu.load_syms(os.path.join(OLD, "boot.sym"))["ccnt_ret"]
def new_boot_ccnt(): return svcemu.load_syms(os.path.join(BUILD, "boot.sym"))["ccnt_ret"]
def token(img): return "YES-BLUPDATE-%08x" % zlib.crc32(img)


def variant_09():
    """the current build with another version text (a different bootloader to update to)"""
    body = rd(os.path.join(BUILD, "svc.bin"))
    assert BL_TEXT.encode() in body
    img = mkbl.pack(rd(os.path.join(BUILD, "boot.bin")), body.replace(BL_TEXT.encode(), b"bootloader 0.9"), "bootloader 0.9 test")
    return bytes(img[0] if isinstance(img, tuple) else img)


def machine(flash, files, old=False, sticky=False):
    m = Machine(flash, SDCard(mk_sd(files)), old_syms() if old else syms(), usb=False,
                boot_ccnt_ret=old_boot_ccnt() if old else new_boot_ccnt())
    if sticky: m.enable_xip_sticky()
    return m


def lines(log, *keys):
    return [l.split("] ", 1)[-1][:170] for l in log.splitlines() if any(k in l for k in keys)]


def power_on(flash, old=False):
    """start from the reset vector without a card -> (result, version text logged)"""
    m = Machine(flash, None, old_syms() if old else syms(), usb=False, boot_ccnt_ret=old_boot_ccnt() if old else new_boot_ccnt())
    r = go(m)
    log = ringlog(m)
    ver = next((v for v in ("0.9", BL_CUR, "0.3", "0.2") if "bootloader %s" % v in log), "?")
    return r, ver, m


def blupdate_run(old, new_img, sticky):
    fl = mk_flash(fwm("ok"), bl=old_image() if old else bl_image())
    m = machine(fl, {"NEW.BIN": new_img, CMD: ("blupdate /NEW.BIN %s\n" % token(new_img)).encode()}, old=old, sticky=sticky)
    m.allow_bl = True
    r = go(m, max_seconds=1800)
    return fl, m, r, sdlog(m)


def t_bl02_blupdate_stale():
    new = bl_image()
    fl, m, r, log = blupdate_run(True, new, True)
    f = m.flash_now()
    mism = [l for l in lines(log, "flash: block") if "0x010000" in l and "XIP" in l]
    res = dict(run=r, xip_mismatch_lines_block_0x010000=len(mism), first=mism[:2], failed=lines(log, "blupdate FAILED")[:1],
               region_left=("new" if f[:0xF0000] == new[:0xF0000] else "old" if f[:0xF0000] == old_image()[:0xF0000] else "MIXED"),
               block1_new=f[0x10000:0x20000] == new[0x10000:0x20000], block0_old=f[:0x10000] == old_image()[:0x10000],
               sticky=m.sticky_log[:4], violations=m.violations)
    # the radio, 2026-12-07: 10 x "verify (XIP) mismatch" on block 0x010000 (5 x write + retry), block 1 new, block 0 old
    res["pass"] = bool(r == "menu" and len(mism) == 10 and res["failed"] and res["block1_new"] and res["block0_old"] and not m.violations)
    return res


def t_bl03_blupdate_stale():
    new = variant_09()
    fl, m, r, log = blupdate_run(False, new, True)
    f = m.flash_now()
    after, ver, _ = power_on(f)
    res = dict(run=r, region_equals_new=f[:0x100000] == new, xip_lines=lines(log, "XIP view", "XIP) mismatch"), ok_line=lines(log, "blupdate:")[-2:],
               sticky_events=len(m.sticky_log), sticky=m.sticky_log[:3], then_power_on=(after, ver), violations=m.violations)
    res["pass"] = bool(r == "reset:wdt" and res["region_equals_new"] and not res["xip_lines"] and after == "fwm" and ver == "0.9"
                       and any(e[0] == "fill" for e in m.sticky_log) and any(e[0] == "evict" for e in m.sticky_log) and not m.violations)
    return res


def t_bl02_to_03():
    new = bl_image()
    fl, m, r, log = blupdate_run(True, new, False)
    f = m.flash_now()
    after, ver, m2 = power_on(f)
    st = fw_state(m2)
    res = dict(run=r, region_equals_03=f[:0x100000] == new, firmware_main_untouched=f[0x100000:0xFF0000] == fl[0x100000:0xFF0000],
               then_power_on=(after, ver), fw=st, blv=hex(struct.unpack_from("<I", m2.mem(0x20004000, 32), 24)[0]),
               log=lines(log, "blupdate")[-3:], violations=m.violations + m2.violations)
    res["pass"] = bool(r == "reset:wdt" and res["region_equals_03"] and res["firmware_main_untouched"] and after == "fwm" and ver == BL_CUR
                       and st["entered"] and st["confirm_result"] == 0 and not res["violations"])
    return res


def xipcheck(sticky, cmd="flash xipcheck YES-SCRATCH\n", main=None):
    fl = mk_flash(main if main is not None else fwm("ok"))
    m = machine(fl, {CMD: cmd.encode()}, sticky=sticky)
    r = go(m, max_seconds=1800)
    return fl, m, r, sdlog(m)


def xc_result(fl, m, r, log, verdict):
    f = m.flash_now()
    erased = sorted({hex(o[1]) for o in m.ops if o[0] == "e"})
    progs = {o[1] & ~0xFFFF for o in m.ops if o[0] == "p"}
    res = dict(run=r, verdict=lines(log, "VERDICT"), summary=lines(log, "summary"), ok=lines(log, "OK xipcheck", "ERR"),
               erased_blocks=erased, programmed_blocks=[hex(x) for x in sorted(progs)], erases=len([o for o in m.ops if o[0] == "e"]),
               flash_unchanged_outside_state_block=f[:0xF0000] == fl[:0xF0000] and f[0x100000:] == fl[0x100000:], violations=m.violations)
    res["pass"] = bool(r == "fwm" and any(verdict in v for v in res["verdict"]) and any("OK xipcheck" in l for l in res["ok"])
                       and erased == ["0xff0000"] and progs <= {0xFF0000, 0xF0000} and res["flash_unchanged_outside_state_block"] and not m.violations)
    return res


def t_xipcheck_stale():
    fl, m, r, log = xipcheck(True)
    res = xc_result(fl, m, r, log, "hypothesis CONFIRMED")
    res["sticky"] = m.sticky_log[:6]
    res["detail"] = lines(log, "xipcheck:   ")[:12]
    return res


def t_xipcheck_plain():
    return xc_result(*xipcheck(False), "NOT REPRODUCED")


def t_xipcheck_refused():
    out = {}
    for name, cmd in (("no_token", "flash xipcheck\n"), ("wrong_token", "flash xipcheck YES\n")):
        fl, m, r, log = xipcheck(False, cmd)
        out[name] = dict(run=r, nothing_written=not m.ops and m.flash_now() == fl, err=lines(log, "ERR")[:1])
        out[name]["ok"] = bool(out[name]["nothing_written"] and out[name]["err"])
    # another flash chip: the flash gate refuses before anything is written
    # (a valid firmware-main can never reach the scratch block - payload <= 9 MiB - so that refusal is not reachable here)
    fl = mk_flash(fwm("ok"))
    m = Machine(fl, SDCard(mk_sd({CMD: b"flash xipcheck YES-SCRATCH\n"})), syms(), usb=False, boot_ccnt_ret=new_boot_ccnt(), flash_id=(0xEF, 0x40, 0x18))
    r = go(m); log = sdlog(m)
    out["other_flash_id"] = dict(run=r, nothing_written=not [o for o in m.ops if o[1] != 0xF0000 and o[1] & ~0xFFFF != 0xF0000], err=lines(log, "ERR")[:2])
    out["other_flash_id"]["ok"] = bool(out["other_flash_id"]["nothing_written"] and out["other_flash_id"]["err"])
    out["pass"] = all(v["ok"] for v in out.values())
    return out


def probe_run(sticky):
    """the probe on bootloader 0.2 through the USB console, as on the radio: upload, go, type SCRATCH"""
    from usbmodel import rig
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "uimodel"))
    import uirig
    sb, sp = rig.BUILD, uirig.PROBES
    rig.BUILD, uirig.PROBES = OLD, os.path.join(OLD, "probes")
    try:
        s = uirig.Session()
        if sticky: s.m.enable_xip_sticky()
        fl0 = s.m.flash_now()
        s.upload("xipcheck"); s.go(0)
        s.until("Type SCRATCH", insns=400_000_000)               # the probe ignores what was typed before its question
        s.key("SCRATCH\r")
        r0 = s.finish(insns=4_000_000_000)
    finally:
        rig.BUILD, uirig.PROBES = sb, sp
    f = s.m.flash_now()
    out = s.out
    erased = sorted({hex(o[1]) for o in s.m.ops if o[0] == "e"})
    return dict(r0=None if r0 is None else hex(r0), verdict=[l.strip() for l in out.splitlines() if "VERDICT" in l],
                summary=[l.strip() for l in out.splitlines() if "summary" in l], erased_blocks=erased, flash_unchanged=f == fl0,
                end=[l.strip() for l in out.splitlines() if "probe xipcheck" in l][-2:], violations=s.m.violations,
                sticky=s.m.sticky_log[:4] if sticky else None)


def t_probe02_stale():
    res = probe_run(True)
    res["pass"] = bool(res["r0"] == "0x0" and any("CONFIRMED" in v for v in res["verdict"]) and res["erased_blocks"] == ["0xff0000"]
                       and res["flash_unchanged"] and not res["violations"])
    return res


def t_probe02_plain():
    res = probe_run(False)
    res["pass"] = bool(res["r0"] == "0x0" and any("NOT REPRODUCED" in v for v in res["verdict"]) and res["erased_blocks"] == ["0xff0000"]
                       and res["flash_unchanged"] and not res["violations"])
    return res


TESTS = dict(bl02_blupdate_stale=t_bl02_blupdate_stale, bl03_blupdate_stale=t_bl03_blupdate_stale, bl02_to_03=t_bl02_to_03,
             xipcheck_stale=t_xipcheck_stale, xipcheck_plain=t_xipcheck_plain, xipcheck_refused=t_xipcheck_refused,
             probe02_stale=t_probe02_stale, probe02_plain=t_probe02_plain)

if __name__ == "__main__":
    sys.exit(run_tests(TESTS, "xipcache", sys.argv[1:]))
