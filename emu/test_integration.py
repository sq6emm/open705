#!/usr/bin/env python3
"""Integration tests: the complete bootloader (core + USB console + monitor) through the full chain
reset vector -> start code -> body, driven over the emulated USB CDC link with the same PC code
that talks to a real radio (tools/svcfile.py).
    python3 emu/test_integration.py [test ...]"""
import hashlib, json, os, struct, sys, time
from testlib import *
sys.path.insert(0, os.path.join(ROOT, "tools"))
from svcfile import Link
from usbmodel.host import Host


class HostPort:
    """file-like adapter: tools/svcfile.Link <-> emulated USB host"""
    def __init__(self, h): self.h = h
    def read(self, n):
        if not self.h.rxbuf: self.h.pump(lambda: self.h.poll_in(), insns=20000000, chunk=20000)
        while self.h.poll_in(): pass
        d = bytes(self.h.rxbuf[:n]); del self.h.rxbuf[:n]
        return d
    def write(self, b): self.h.write(bytes(b))


T0 = time.time()
def progress(*a):
    print("  [%6.1fs]" % (time.time() - T0), *a, file=sys.stderr); sys.stderr.flush()


def up(main="dump", files=None, pwrk=None):
    fl = mk_flash(main)
    kw = dict(pwrk=pwrk) if pwrk else {}
    m = Machine(fl, SDCard(mk_sd(files or {})), syms(), usb=True, **kw)
    r = m.run(until=in_menu(m), max_seconds=600)
    assert r == "until", (r, m.violations)
    h = Host(m)
    dev = h.enumerate()
    h.open()
    h.drain()
    progress("console up at t=%.3f" % m.t())
    l = Link(HostPort(h), timeout=900)
    _c = l.command
    def command(text):
        r = _c(text); progress(text, "->", r[-1][:80]); return r
    l.command = command
    return fl, m, h, l, dev


def t_console_core():
    """enumerate, then info / flash regions / menu / refused bootloader-region commands over the console"""
    fl, m, h, l, dev = up()
    info = l.command("info")
    regions = l.command("flash regions")
    refuse = l.command("flash erase bootloader")
    refuse2 = l.command("flash erase main")
    fid = l.command("flash id")
    sha_bl = l.command("flash sha256 bootloader")
    menu = l.command("menu")
    log = sdlog(m)
    res = dict(device=str(dev)[:200], info=info, flash_id=fid, refuse=refuse + refuse2, sha_bootloader=sha_bl, menu=menu,
               usb_log=[x for x in log.splitlines() if "usb" in x or "con:" in x], violations=m.violations, flash_unchanged=m.flash_now() == fl)
    res["pass"] = bool(info[-1] == "OK" and any(x.startswith(BL_TEXT + " build") for x in info) and any("firmware-main: missing" in x for x in info)
                       and refuse[-1].startswith("ERR") and refuse2[-1].startswith("ERR")
                       and sha_bl[-1].split()[1] == sha(fl[:0x100000]) and menu[-1] == "OK" and len([x for x in menu if x[:1] in " >" and x[2:3].isdigit()]) == 6
                       and not m.violations and res["flash_unchanged"]
                       and any("con: init ok" in x for x in log.splitlines()))
    return res


def t_file_transfer():
    """sd put / sd get / flash read with the PC tool; card stays consistent"""
    fl, m, h, l, dev = up()
    blob = hashlib.sha256(b"seed").digest() * 3277 + b"tail"            # 104868 bytes, not a multiple of anything
    put = l.put(blob, "/OPEN705/BLOB.BIN")
    on_card = sd_read(m.card.img, "OPEN705/BLOB.BIN")
    back = l.get("/OPEN705/BLOB.BIN")
    part = l.flashread("0x0ff000", "0x2001")
    blk0 = l.flashread("0", "0x10000")
    bad = None
    try: l.get("/NOPE.BIN")
    except IOError as e: bad = str(e)
    res = dict(put=put, card_copy_ok=on_card == blob, get_ok=back == blob, flashread_block0_ok=blk0 == fl[:0x10000],
               flashread_span_ok=part == fl[0xFF000:0x101001], missing_file=bad, fsck=sd_fsck(m.card.img),
               usb=m.usb.stats if hasattr(m.usb, "stats") else None, violations=m.violations, flash_unchanged=m.flash_now() == fl)
    res["pass"] = bool(res["card_copy_ok"] and res["get_ok"] and res["flashread_block0_ok"] and res["flashread_span_ok"] and bad
                       and res["fsck"][0] == 0 and not m.violations and res["flash_unchanged"])
    return res


def t_console_install():
    """a firmware-main package sent over the console, installed, verified and started with console commands;
    at the hand-over the USB device is gone for the host (pull-up off, controller off)"""
    fl, m, h, l, dev = up()
    img = fwm("ok")
    put = l.put(img, "/OPEN705/NEW.FWM")
    dry = l.command("fwinstall /OPEN705/NEW.FWM dryrun")
    inst = l.command("fwinstall /OPEN705/NEW.FWM")
    inf = l.command("fwinfo verify")
    try: boot = l.command("boot")
    except Exception as e: boot = ["(no answer line: %s)" % e]
    r = go(m, from_menu=True)
    f = m.flash_now(); s = fw_state(m); io = (m.handover or {}).get("io", {})
    res = dict(put=put, dryrun=dry[-1], install=inst[-1], fwinfo=inf, boot=boot[-1:], run=r, state=s, image_in_flash=f[0x100000:0x100000 + len(img)] == img,
               bootloader_region_unchanged=bl_region_same(fl, f), usb_pullup_off=not m.usb.pullup() if hasattr(m.usb, "pullup") else None,
               usb_clock_stopped=bool(io.get(0xFCFE0430, 0xFF) & 2), usb3r3v_off=not io.get(0xFCFE301C, 0) & 0x2000, violations=m.violations)
    res["pass"] = bool(dry[-1].startswith("OK dryrun") and inst[-1].startswith("OK firmware-main dummy-ok 1.0 installed") and inf[-1] == "OK"
                       and any("CRC-32 + SHA-256 checked" in x for x in inf) and r == "fwm" and s["confirm_result"] == 0 and res["image_in_flash"]
                       and res["bootloader_region_unchanged"] and res["usb_clock_stopped"] and res["usb3r3v_off"] and res["usb_pullup_off"] is not False
                       and not m.violations)
    return res


TESTS = dict(console_core=t_console_core, file_transfer=t_file_transfer, console_install=t_console_install)

if __name__ == "__main__":
    which = sys.argv[1:] or list(TESTS)
    RES = {}
    for n in which:
        t0 = time.time()
        try: r = TESTS[n]()
        except Exception:
            import traceback
            r = dict(error=traceback.format_exc(), **{"pass": False})
        r["host_seconds_total"] = round(time.time() - t0)
        RES[n] = r
        print(("PASS " if r.get("pass") else "FAIL ") + n + " " + json.dumps(r, indent=1, default=str)); sys.stdout.flush()
    json.dump(RES, open(os.path.join(OUT, "emu_integration.json"), "w"), indent=1, default=str)
    print("TOTAL integration: %d/%d passed" % (sum(bool(r.get("pass")) for r in RES.values()), len(RES)))
    sys.exit(0 if all(r.get("pass") for r in RES.values()) else 1)
