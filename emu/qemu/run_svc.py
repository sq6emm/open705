#!/usr/bin/env python3
"""Run the bootloader on the IC-705 QEMU machine (the second, independent emulator).

Inside the rza1h-dev container, with the QEMU tree mounted read-only at /qm and this repository at /w:

    python3 /w/emu/qemu/run_svc.py [--seconds N] [--no-check]

Inputs (made by run_qemu.sh / emu/qemu/prep.py in the tools container): out/qemu/flash.bin (bootloader at
0x000000, no firmware-main at 0x100000: the bootloader stays in its menu) and out/qemu/sd.img. The machine
starts at the reset vector, so the start code loads the bootloader exactly as on the radio. The USB cable is "plugged into a PC" (QEMU's
built-in host enumerates the device); the console is then driven by tools/hw_usb_check.py - the same
check that is meant for the real radio.

Outputs in out/qemu/: qemu.log, usb_check.txt, sd_after.img (the card after the run), result.json.
Exit code 0 = the bootloader booted, the console answered and the USB check did not FAIL.
"""
import argparse, glob, json, os, shutil, socket, sys, time

W = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(W, "out", "qemu")
os.environ.setdefault("Q705_FLASH", os.path.join(OUT, "flash.bin"))
os.environ.setdefault("Q705_SD", os.path.join(OUT, "sd.img"))
os.environ.setdefault("Q705_FLASH_SAVE", "/tmp/flash_save.bin")
os.environ.setdefault("Q705_ICOUNT", "shift=3,sleep=off")
sys.path.insert(0, "/qm"); sys.path.insert(0, os.path.join(W, "tools")); sys.path.insert(0, os.path.join(W, "tools", "gdbtool"))
import harness
import svc705
import hw_usb_check as hw

USBA = "/tmp/usba.sock"


class SockPort:
    """svc705.Link transport on the unix socket behind QEMU's USB port A (EP1 OUT / EP2 IN)"""
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX); self.s.connect(path); self.s.settimeout(0.05)
    def write(self, b): self.s.sendall(b)
    def read(self, n=4096):
        try: return self.s.recv(n)
        except socket.timeout: return b""
    def close(self): self.s.close()


def find_usb0(e):
    for path in ("/machine/usb0", "/machine/soc/usb0", "/machine/unattached"):
        r = e.q.ex("qom-list", {"path": path})
        items = r.get("return") if isinstance(r, dict) else r
        if not items: continue
        names = [i["name"] for i in items]
        if "host" in names: return path
        for i in items:
            if i.get("type", "").startswith("child<rza1h-usb0"): return path + "/" + i["name"]
    return None


def qom_get(e, path, prop):
    r = e.q.ex("qom-get", {"path": path, "property": prop})
    return r.get("return") if isinstance(r, dict) else r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=6.0, help="guest seconds to let the bootloader boot before the console is used")
    ap.add_argument("--no-check", action="store_true", help="boot and collect the log only")
    a = ap.parse_args()
    os.makedirs(OUT, exist_ok=True)
    res = dict(passed=False)
    e = harness.Emu(extra=["-chardev", "socket,id=usba,path=%s,server=on,wait=off" % USBA],
                    env_extra={"RZA1H_DEBUG": os.environ.get("RZA1H_DEBUG", "wdt,usb0")},
                    logfile=os.path.join(OUT, "qemu.log"))
    try:
        usb = find_usb0(e); res["usb0_path"] = usb
        e.qom_set("usb-pc", 1)      # cable to a PC; the machine plugs the host in once UPWS powers the hub
        leds = []
        t_end = e.gtime() + a.seconds
        while e.gtime() < t_end:
            leds.append(qom_get(e, harness.GPIO, "led-state")); time.sleep(0.05)
        res["led_states_seen"] = sorted(set(str(x) for x in leds))
        res["led_edges"] = sum(1 for x, y in zip(leds, leds[1:]) if x != y)
        res["guest_seconds"] = round(e.gtime(), 2)
        if not a.no_check:
            tr = SockPort(USBA)
            try:
                lk = svc705.Link(tr, timeout=60)
                checks = hw.run_checks(lk, bulk=100000)
                txt = hw.report(checks)
                res["verdict"] = hw.verdict(checks)
                if checks[0]["status"] != "FAIL":
                    txt += "\n----- info -----\n" + lk.cmd("info", 30) + "\n----- log -----\n" + lk.cmd("log", 30) + "\n"
            finally:
                tr.close()
            open(os.path.join(OUT, "usb_check.txt"), "w").write(txt)
            print(txt)
            res["passed"] = res["verdict"] != "FAIL"
        else:
            res["passed"] = res["led_edges"] > 0
    finally:
        try: e.q.ex("quit")
        except Exception: pass
        time.sleep(0.5)
        for f in glob.glob("/tmp/emu*_sd.img"): shutil.copy(f, os.path.join(OUT, "sd_after.img"))
    json.dump(res, open(os.path.join(OUT, "result.json"), "w"), indent=1)
    print("%s qemu/svc %s" % ("PASS" if res["passed"] else "FAIL", json.dumps(res)))
    return 0 if res["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
