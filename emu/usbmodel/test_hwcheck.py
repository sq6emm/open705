#!/usr/bin/env python3
"""Tests of tools/hw_usb_check.py, the USB acceptance check for the first hardware session.

    python3 emu/usbmodel/test_hwcheck.py [test ...]      (tools container, after the image is built)

The check itself is meant for a real radio; here it runs against the emulated radio (it must pass
there) and against fake links with injected defects (it must notice them). Exit code 0 = all pass.
"""
import json, os, sys, tempfile, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, EMU); sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools")); sys.path.insert(0, os.path.join(ROOT, "tools", "gdbtool"))
import svc705
import hw_usb_check as hw

USB_OK = ("usb: up 1 vbus 1 pullup 1 dvsq 3 configured 1 dtr 1 speed 2\n"
          "usb: SYSCFG0 0013 INTSTS0 0000 DVSTCTR0 0002 resets 1 setups 9 stalls 1 rx 10 tx 20 txdrop 0")


class FakeLink:
    """a monitor that behaves; subclasses inject one defect each"""
    def __init__(self): self.mem = {}; self.usb = USB_OK; self.cmds = []; self.syncs = 0; self.writes = []
    def sync(self): self.syncs += 1
    def cmd(self, line, timeout=None):
        self.cmds.append(line)
        w = line.split()
        if w[0] == "ver": return "bootloader 0.2 monitor (built x); user RAM 20100000-209effff; panics 0; locked"
        if w[0] == "usb": return self.usb
        if w[0] == "log": return "usb: D+ pull-up on (SYSCFG0 0013)\nusb: SET_CONFIGURATION 1 -> configured, CDC pipes up"
        if w[0] == "crc":
            a, n = int(w[1], 16), int(w[2])
            return "=CRC %08x" % zlib.crc32(bytes(self.mem.get(a + i, 0) for i in range(n)))
        return "ERR unknown command"
    def write_mem(self, addr, data, progress=None):
        self.writes.append((addr, len(data)))
        for i, b in enumerate(data): self.mem[addr + i] = b
        return len(data)
    def read_mem(self, addr, n, progress=None):
        if addr >= 0xF0000000: raise IOError("rb failed: ERR fault dabt")
        return bytes(self.mem.get(addr + i, 0) for i in range(n))


def by_name(res): return {r["name"]: r for r in res}


def run(link, **kw):
    kw.setdefault("bulk", 4096); kw.setdefault("resync_wait", 0)
    return hw.run_checks(link, **kw)


def t_emu_pass():
    """the real check against the emulated radio: every check passes, nothing forbidden is touched"""
    from test_usbmon import session, Tr
    m, h = session()
    res = hw.run_checks(svc705.Link(Tr(h), timeout=120), bulk=20000, fault_test=True)
    r = by_name(res)
    ok = (hw.verdict(res) == "PASS" and {"console", "link", "tails", "bulk", "fault", "stable", "log"} <= set(r) and not m.violations)
    return dict(passed=ok, verdict=hw.verdict(res), violations=m.violations, report=hw.report(res).splitlines())


def t_emu_forced():
    """VBUS0 sense broken in the model: the link works through the forced pull-up, the check says WARN"""
    from test_usbmon import Tr
    from usbmodel.rig import machine, boot
    from usbmodel.host import Host
    m = boot(machine(vbus_broken=True)); h = Host(m)
    h.pump(m.usb.pullup, insns=400000000, chunk=4000)
    h.enumerate(plug=False); h.open(); h.cmd("")
    res = hw.run_checks(svc705.Link(Tr(h), timeout=120), bulk=4096)
    r = by_name(res)
    ok = hw.verdict(res) == "WARN" and r["link"]["status"] == "WARN" and "forced" in r["link"]["detail"] and r["tails"]["status"] == "PASS"
    return dict(passed=ok, verdict=hw.verdict(res), link=r["link"])


def t_tail_bug():
    """a device that corrupts 3-byte packet tails (the FIFO byte-lane risk) is reported, with the sizes"""
    class L(FakeLink):
        def read_mem(self, addr, n, progress=None):
            d = bytearray(FakeLink.read_mem(self, addr, n))
            if n % 4 == 3: d[-1] ^= 0x80
            return bytes(d)
    res = run(L())
    r = by_name(res)
    ok = hw.verdict(res) == "FAIL" and r["tails"]["status"] == "FAIL" and "3" in r["tails"]["detail"].split() and r["console"]["status"] == "PASS"
    return dict(passed=ok, tails=r["tails"])


def t_crc_disagrees():
    """data that reads back fine but differs in the radio's RAM (monitor CRC) fails the bulk check"""
    class L(FakeLink):
        def cmd(self, line, timeout=None):
            return "=CRC 00000000" if line.startswith("crc") else FakeLink.cmd(self, line, timeout)
    res = run(L())
    return dict(passed=hw.verdict(res) == "FAIL" and by_name(res)["bulk"]["status"] == "FAIL", bulk=by_name(res)["bulk"])


def t_no_console():
    """no prompt at all: one FAIL, no exception, no further traffic"""
    class L(FakeLink):
        def sync(self): raise TimeoutError("monitor did not answer")
    lk = L(); res = run(lk)
    ok = hw.verdict(res) == "FAIL" and len(res) == 1 and res[0]["name"] == "console" and not lk.cmds and not lk.mem
    return dict(passed=ok, res=res)


def t_dies_midway():
    """the monitor stops answering during the bulk transfer: FAIL, the link is resynchronised, the later checks report"""
    class L(FakeLink):
        def write_mem(self, addr, data, progress=None):
            if len(data) > 5000: raise TimeoutError("monitor did not answer")
            return FakeLink.write_mem(self, addr, data)
    lk = L(); res = run(lk, bulk=20000)
    r = by_name(res)
    ok = hw.verdict(res) == "FAIL" and r["bulk"]["status"] == "FAIL" and r["stable"]["status"] == "PASS" and r["log"]["status"] == "PASS" and lk.syncs == 2
    return dict(passed=ok, bulk=r["bulk"], syncs=lk.syncs)


def t_link_lost():
    """the monitor dies for good: after the failed resync nothing more is sent"""
    class L(FakeLink):
        dead = False
        def write_mem(self, addr, data, progress=None):
            self.dead = True; raise TimeoutError("monitor did not answer")
        def sync(self):
            if self.dead: raise TimeoutError("no prompt")
            FakeLink.sync(self)
    lk = L(); res = run(lk)
    n = len(lk.cmds)
    ok = hw.verdict(res) == "FAIL" and res[-1]["name"] == "resync" and "bulk" not in by_name(res) and n == 2
    return dict(passed=ok, names=[r["name"] for r in res], cmds=lk.cmds)


def t_tails_partial():
    """an exception at one size keeps the sizes that already failed in the report"""
    class L(FakeLink):
        def read_mem(self, addr, n, progress=None):
            if n == 64: raise TimeoutError("monitor did not answer")
            d = bytearray(FakeLink.read_mem(self, addr, n))
            if n == 3: d[0] ^= 1
            return bytes(d)
    res = run(L())
    d = by_name(res)["tails"]
    return dict(passed=d["status"] == "FAIL" and " 3 " in d["detail"] + " " and "64(TimeoutError)" in d["detail"], tails=d)


def t_stale_ram():
    """a radio that silently stops storing writes fails even though RAM still holds a previous run's data"""
    class L(FakeLink):
        broken = False
        def write_mem(self, addr, data, progress=None):
            return len(data) if self.broken else FakeLink.write_mem(self, addr, data)
    lk = L(); first = run(lk)
    lk.broken = True; second = run(lk)
    r = by_name(second)
    ok = hw.verdict(first) == "PASS" and r["tails"]["status"] == "FAIL" and r["bulk"]["status"] == "FAIL"
    return dict(passed=ok, first=hw.verdict(first), tails=r["tails"], bulk=r["bulk"])


def t_write_range():
    """every write stays inside user RAM above the probe area; sizes outside that are refused before any traffic"""
    lk = FakeLink(); run(lk, bulk=hw.MAX_BULK if hw.MAX_BULK < 300000 else 300000)
    inside = all(hw.BASE <= a and a + n <= 0x209F0000 for a, n in lk.writes) and len(lk.writes) > 20
    refused = []
    for bad in (0, -5, hw.MAX_BULK + 1):
        l2 = FakeLink()
        try: run(l2, bulk=bad); refused.append(False)
        except ValueError: refused.append(not l2.writes and not l2.cmds and not l2.syncs)
    return dict(passed=inside and all(refused) and hw.BASE + hw.MAX_BULK == 0x209F0000, inside=inside, refused=refused)


def t_unlocked():
    """a monitor left unlocked by earlier work is flagged"""
    class L(FakeLink):
        def cmd(self, line, timeout=None):
            return FakeLink.cmd(self, line, timeout).replace("; locked", "; unlocked")
    r = by_name(run(L()))["console"]
    return dict(passed=r["status"] == "WARN" and "unlocked" in r["detail"], console=r)


def t_open_fails():
    """a port that cannot be opened ends with exit code 3 (no usable device), never 1 (= WARN)"""
    old = sys.argv
    sys.argv = ["hw_usb_check.py", "-p", "/dev/does-not-exist-open705"]
    try: rc = hw.main()
    except SystemExit as e: rc = "SystemExit %s" % e.code
    except Exception as e: rc = "raised %s" % type(e).__name__
    finally: sys.argv = old
    return dict(passed=rc == 3, rc=rc)


def t_reenumerated():
    """a bus reset or dropped console bytes during the run is a warning, not a pass"""
    class L(FakeLink):
        def write_mem(self, addr, data, progress=None):
            self.usb = USB_OK.replace("resets 1", "resets 2").replace("txdrop 0", "txdrop 7")
            return FakeLink.write_mem(self, addr, data)
    res = run(L())
    r = by_name(res)
    ok = hw.verdict(res) == "WARN" and r["stable"]["status"] == "WARN" and "resets" in r["stable"]["detail"] and "txdrop" in r["stable"]["detail"]
    return dict(passed=ok, stable=r["stable"])


def t_fault_optional():
    """the unmapped-address read (may hang real hardware) runs only when asked for"""
    lk = FakeLink(); res = run(lk)
    lk2 = FakeLink(); res2 = run(lk2, fault_test=True)
    ok = "fault" not in by_name(res) and by_name(res2)["fault"]["status"] == "PASS"
    return dict(passed=ok)


def t_not_configured():
    """`usb` not reporting a configured full-speed link fails the link check"""
    lk = FakeLink(); lk.usb = USB_OK.replace("configured 1", "configured 0")
    res = run(lk)
    lk2 = FakeLink(); lk2.usb = USB_OK.replace("speed 2", "speed 3")
    ok = by_name(res)["link"]["status"] == "FAIL" and by_name(run(lk2))["link"]["status"] == "FAIL"
    return dict(passed=ok, link=by_name(res)["link"])


def t_find_port():
    """the monitor's port is found by USB id 1209:0705 among other ACM devices; absent = None"""
    with tempfile.TemporaryDirectory() as d:
        def dev(name, vid, pid):
            usb = os.path.join(d, "devices", name); os.makedirs(os.path.join(usb, "intf", "tty", name))
            open(os.path.join(usb, "idVendor"), "w").write(vid + "\n"); open(os.path.join(usb, "idProduct"), "w").write(pid + "\n")
            os.makedirs(os.path.join(d, "class"), exist_ok=True)
            os.symlink(os.path.join(usb, "intf", "tty", name), os.path.join(d, "class", name))
            os.symlink(os.path.join(usb, "intf"), os.path.join(usb, "intf", "tty", name, "device"))
        dev("ttyACM0", "0456", "b673")
        none = hw.find_port(os.path.join(d, "class"))
        dev("ttyACM7", "1209", "0705")
        found = hw.find_port(os.path.join(d, "class"))
    return dict(passed=none is None and found == "/dev/ttyACM7", none=none, found=found)


def t_report():
    """the report names every check with its status and ends with the verdict"""
    res = run(FakeLink())
    txt = hw.report(res)
    ok = all(("%-4s %s" % (r["status"], r["name"])) in txt for r in res) and txt.rstrip().endswith("VERDICT: PASS")
    return dict(passed=ok, report=txt.splitlines())


TESTS = dict(tail_bug=t_tail_bug, crc_disagrees=t_crc_disagrees, no_console=t_no_console, dies_midway=t_dies_midway,
             reenumerated=t_reenumerated, link_lost=t_link_lost, tails_partial=t_tails_partial, stale_ram=t_stale_ram,
             write_range=t_write_range, unlocked=t_unlocked, open_fails=t_open_fails, fault_optional=t_fault_optional, not_configured=t_not_configured,
             find_port=t_find_port, report=t_report, emu_pass=t_emu_pass, emu_forced=t_emu_forced)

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
        print("%s hwcheck/%-14s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:900]))
        sys.stdout.flush()
    print("TOTAL hwcheck: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
