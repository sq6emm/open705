#!/usr/bin/env python3
"""Client of emu/qemu/serve.py: operate the emulated radio step by step (docker exec in the same container).

    drive.py boot                      power-on dance until the screen is lit
    drive.py key NAME [SECONDS]        front-panel key through the sub-CPU (menu, exit, quick, ...)
    drive.py tap X Y [SECONDS]         touch the LCD (480 x 272)
    drive.py power SECONDS             hold the POWER key
    drive.py wait SECONDS              guest seconds
    drive.py shot NAME                 screenshot -> $REH/NAME.png
    drive.py led [SECONDS]             Power LED: level now, or edges per guest second over SECONDS
    drive.py usbpc 0|1                 USB cable to a PC
    drive.py usbcheck [BYTES]          tools/hw_usb_check.py over the radio's USB port A + `info` + `log`
    drive.py cmd "<console command>"   one console command of the service image
    drive.py sdcopy NAME               copy QEMU's working SD image -> $REH/NAME
    drive.py quit                      stop QEMU (flash_rw.bin holds the flash, sdcopy the card)
Several steps can be chained with ',' as its own argument: drive.py key menu , wait 1 , shot s1
"""
import glob, os, shutil, socket, sys, time
W = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
REH = os.environ.get("REH", os.path.join(W, "out", "rehearsal"))
sys.path.insert(0, "/qm"); sys.path.insert(0, os.path.join(W, "tools")); sys.path.insert(0, os.path.join(W, "tools", "gdbtool"))
import harness
import svc705
import hw_usb_check as hw

GPIO, SUB, TOUCH = "/machine/gpio", "/machine/sub", "/machine/touch"


class SockPort:
    def __init__(self, path="/tmp/usba.sock"):
        self.s = socket.socket(socket.AF_UNIX); self.s.connect(path); self.s.settimeout(0.05)
    def write(self, b): self.s.sendall(b)
    def read(self, n=4096):
        try: return self.s.recv(n)
        except socket.timeout: return b""
    def close(self): self.s.close()


def gwait(e, sec):
    v0 = e.vclock_ns(); t_end = time.time() + 120 + 60 * sec
    while time.time() < t_end and (e.vclock_ns() - v0) < sec * 1e9: time.sleep(0.02)


def qget(e, path, prop): return e.q.ex("qom-get", {"path": path, "property": prop}).get("return")


def step(e, a):
    op = a[0]
    if op == "boot": print("boot:", e.q.op("boot", timeout=180))
    elif op == "key":
        e.qom_set("key-" + a[1], True, path=SUB); gwait(e, float(a[2]) if len(a) > 2 else 0.25); e.qom_set("key-" + a[1], False, path=SUB)
    elif op == "tap":
        for p, v in (("touch-x", int(a[1])), ("touch-y", int(a[2])), ("pressed", True)): e.qom_set(p, v, path=TOUCH)
        gwait(e, float(a[3]) if len(a) > 3 else 0.25); e.qom_set("pressed", False, path=TOUCH)
    elif op == "power":
        e.key(True); gwait(e, float(a[1])); e.key(False)
    elif op == "wait": gwait(e, float(a[1]))
    elif op == "shot":
        p = os.path.join(REH, a[1] + ".png"); e.screenshot(p); print("shot:", p, "lum", e.lum())
    elif op == "led":
        if len(a) == 1: print("led:", qget(e, GPIO, "led-state"))
        else:
            v0 = e.vclock_ns(); seq = []
            while e.vclock_ns() - v0 < float(a[1]) * 1e9: seq.append(qget(e, GPIO, "led-state")); time.sleep(0.01)
            edges = sum(1 for x, y in zip(seq, seq[1:]) if x != y)
            print("led: %d edges in %.1f s guest, on %.0f %% of the time" % (edges, float(a[1]), 100.0 * sum(1 for x in seq if x) / max(len(seq), 1)))
    elif op == "usbpc": e.qom_set("usb-pc", int(a[1]))
    elif op == "usbcheck":
        tr = SockPort()
        try:
            lk = svc705.Link(tr, timeout=60)
            res = hw.run_checks(lk, bulk=int(a[1]) if len(a) > 1 else 100000)
            txt = hw.report(res)
            if res[0]["status"] != "FAIL": txt += "\n----- info -----\n" + lk.cmd("info", 30) + "\n"
        finally: tr.close()
        open(os.path.join(REH, "usb_check.txt"), "w").write(txt); print(txt)
    elif op == "cmd":
        tr = SockPort()
        try:
            lk = svc705.Link(tr, timeout=float(os.environ.get("CMD_TIMEOUT", "120"))); lk.sync(); print(lk.cmd(" ".join(a[1:])))
        finally: tr.close()
    elif op == "put":                                        # PC file -> the radio's SD card, over USB (tools/svcfile.py)
        import svcfile
        tr = SockPort()
        try:
            svc705.Link(tr, timeout=30).sync()
            t0 = time.time(); data = open(a[1], "rb").read()
            print("put:", svcfile.Link(tr, timeout=120).put(data, a[2]), "(%d bytes in %.0f s wall)" % (len(data), time.time() - t0))
        finally: tr.close()
    elif op == "sdcopy":
        f = sorted(glob.glob("/tmp/emu*_sd.img"))[-1]; shutil.copy(f, os.path.join(REH, a[1])); print("sdcopy:", f)
    elif op == "live":                                       # feed the viewer page until QEMU goes away
        d = os.path.join(REH, "live"); os.makedirs(d, exist_ok=True)
        while True:
            try:
                e.screenshot(os.path.join(d, "tmp.png")); os.replace(os.path.join(d, "tmp.png"), os.path.join(d, "live.png"))
                open(os.path.join(d, "tmp.txt"), "w").write("LED %s | guest time %.1f s" % ("ON" if qget(e, GPIO, "led-state") else "off", e.vclock_ns() / 1e9))
                os.replace(os.path.join(d, "tmp.txt"), os.path.join(d, "status.txt"))
            except Exception as ex:
                print("live: stopped (%s)" % ex); break
            time.sleep(0.5)
    elif op == "quit":
        try: e.q.ex("quit")
        except Exception: pass
    else: raise SystemExit("unknown step " + op)


def main():
    steps, cur = [], []
    for w in sys.argv[1:]:
        if w == ",": steps.append(cur); cur = []
        else: cur.append(w)
    if cur: steps.append(cur)
    e = harness.Emu(attach=harness.PROXY)
    for s in steps: step(e, s)


if __name__ == "__main__":
    main()
