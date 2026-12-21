#!/usr/bin/env python3
"""The product firmware's SD path on the IC-705 QEMU machine (QEMU's own sd-card model, hw/sd/sd.c, behind the SDHI model): the high-speed
switch (CMD6, sdhi.c SDHI_FAST) and a streamed upload `sd put2` over the radio's USB port with tools/svcfile.py (20261221v89).
Run by hand (a private instance - never the live :8099 one):

    scripts/dk.sh qsd-prep python3 -I emu/qemu/test_sdspeed.py prep out/qemu_sdspeed [MiB]        (tools container)
    docker run --rm --name o705-sdspd-qemu --label owner=claude --network none --user "$(id -u):$(id -g)" -e HOME=/tmp \\
      -v /data/claude/qemu7300:/qm:ro -v "$PWD:/w" -w /w rza1h-dev:latest python3 -u /w/emu/qemu/test_sdspeed.py run /w/out/qemu_sdspeed
    scripts/dk.sh qsd-verify python3 -I emu/qemu/test_sdspeed.py verify out/qemu_sdspeed            (tools container)

prep: flash = bootloader (out/open705_bootloader.bin) + the product firmware (out/open705_fw.fwm) as firmware-main; card = FAT32 128 MiB;
payload.bin = MiB of random bytes. run: power on, PC on the USB port, wait for the console, `sd info` + `log` (the SD lines),
svcfile put payload.bin -> \\OPEN705\\MAPS\\MAP.PAK (guest seconds measured), `sd ls`, quit, the card copied out. verify: the file on the card
= payload.bin, fsck clean, the log says high-speed mode 32 MHz."""
import hashlib, json, os, random, shutil, socket, sys, time
W = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(W, "tools")); sys.path.insert(0, os.path.join(W, "emu"))
rd = lambda p: open(p, "rb").read()


def prep(out, mib=4):
    import testlib
    os.makedirs(out, exist_ok=True)
    fw = rd(os.path.join(W, "out", "open705_fw.fwm"))
    open(os.path.join(out, "flash.bin"), "wb").write(testlib.mk_flash(fw))
    open(os.path.join(out, "sd.img"), "wb").write(testlib.mk_sd({"OPEN705/MAPS/README.TXT": b"maps\r\n"}, size_mb=128))   # (QEMU: a power of two)
    open(os.path.join(out, "payload.bin"), "wb").write(random.Random(705).randbytes(int(float(mib) * 1048576) + 13))
    print("prep: fw %d bytes, payload %d bytes" % (len(fw), os.path.getsize(os.path.join(out, "payload.bin"))))


class SockPort:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX); self.s.connect(path); self.s.settimeout(0.05)
    def write(self, b): self.s.sendall(b)
    def read(self, n=4096):
        try: return self.s.recv(n)
        except socket.timeout: return b""


def run(out):
    sys.path.insert(0, "/qm")
    import harness, svcfile
    fin, fout = os.path.join(out, "flash_in.bin"), os.path.join(out, "flash_after.bin")
    shutil.copy(os.path.join(out, "flash.bin"), fin); shutil.copy(fin, fout)
    os.environ["Q705_FLASH"] = fin; os.environ["Q705_FLASH_SAVE"] = fout; os.environ["Q705_SD"] = os.path.join(out, "sd.img")
    os.environ.setdefault("Q705_ICOUNT", "shift=3,sleep=off")
    harness.FLASH = fin
    res = {}
    e = harness.Emu(extra=["-chardev", "socket,id=usba,path=/tmp/usba.sock,server=on,wait=off"],
                    env_extra={"RZA1H_DEBUG": "wdt"}, logfile=os.path.join(out, "qemu.log"))
    try:
        res["boot"] = e.boot_to_main(timeout=600)
        e.gsleep(8)
        e.qom_set("usb-pc", 1); e.gsleep(4)
        port = SockPort("/tmp/usba.sock")
        l = svcfile.Link(port, timeout=120)
        for _ in range(30):
            try:
                r = l.command("sd info"); break
            except Exception as ex: r = ["(%s)" % ex]; e.gsleep(2)
        res["sd_info"] = r
        data = rd(os.path.join(out, "payload.bin"))
        g0, t0 = e.gtime(), time.time()
        res["put"] = l.put(data, "\\OPEN705\\MAPS\\MAP.PAK")
        res["put_guest_s"] = round(e.gtime() - g0, 2); res["put_wall_s"] = round(time.time() - t0, 1)
        res["put_guest_kBps"] = round(len(data) / 1000.0 / max(res["put_guest_s"], 1e-3))
        res["ls"] = l.command("sd ls /OPEN705/MAPS")
        lg = l.command("log")
        res["log_sd"] = [x for x in lg if "sd" in x[:30] or "sd:" in x or "sd put" in x]
        e.gsleep(1)
    finally:
        try: e.q.ex("quit")
        except Exception: pass
        time.sleep(1.5)
        cards = sorted((os.path.getmtime(p), p) for p in __import__("glob").glob("/tmp/emu*_sd.img"))
        if cards: shutil.copy(cards[-1][1], os.path.join(out, "sd_after.img"))
    json.dump(res, open(os.path.join(out, "run.json"), "w"), indent=1, default=str)
    print(json.dumps(res, indent=1, default=str))


def verify(out):
    import testlib
    res = json.load(open(os.path.join(out, "run.json")))
    img = bytearray(rd(os.path.join(out, "sd_after.img"))); data = rd(os.path.join(out, "payload.bin"))
    got = testlib.sd_read(img, "OPEN705/MAPS/MAP.PAK")
    fs = testlib.sd_fsck(img)
    checks = [("upload verified by the radio", str(res.get("put", "")).startswith("OK %d bytes, sha256 verified" % len(data))),
              ("file on the card = payload", got == data),
              ("fsck clean", fs[0] == 0),
              ("high-speed mode 32 MHz (sd info)", any("SD clock 32000 kHz" in x for x in res.get("sd_info", [])))]
    for n, c in checks: print("%s %s" % ("PASS" if c else "FAIL", n))
    print("INFO put: %s guest s, %s kB/s guest, %s s wall; %s" % (res.get("put_guest_s"), res.get("put_guest_kBps"), res.get("put_wall_s"), res.get("put")))
    sys.exit(0 if all(c for _, c in checks) else 1)


if __name__ == "__main__":
    op = sys.argv[1]
    if op == "prep": prep(sys.argv[2], *sys.argv[3:4])
    elif op == "run": run(sys.argv[2])
    elif op == "verify": verify(sys.argv[2])
