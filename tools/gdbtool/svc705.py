#!/usr/bin/env python3
"""PC tool for the monitor of the open705 bootloader (IC-705) over USB CDC (/dev/ttyACM0).

    svc705.py [-p /dev/ttyACM0] console                 interactive console (Ctrl-] quits)
    svc705.py cmd "<monitor command>"                   run one command, print its output
    svc705.py get <addr> <len> <file>                   memory -> file   (CRC-32 checked blocks)
    svc705.py put <file> <addr>                         file -> memory   (CRC-32 checked blocks)
    svc705.py run <file> [addr] [r0 r1 r2 r3]           put + `go`: run a RAM blob, print its result
    svc705.py gdb [program.elf] [-- gdb args]           start arm-none-eabi-gdb on the link

Linux: the port is the kernel's cdc_acm driver (module cdc_acm, loaded automatically); the user
must be in group `dialout` (sudo usermod -aG dialout $USER, then log in again). ModemManager may
probe new ACM ports with AT commands for a few seconds: install 99-open705.rules (this directory)
to make it ignore the monitor. Device id 1209:0705, strings "open705" / "IC-705 service monitor".

GDB by hand:
    arm-none-eabi-gdb -ex "set confirm off" -ex "target extended-remote /dev/ttyACM0" prog.elf
    (gdb) load            # ELF linked into 0x20100000..0x209EFFFF (user RAM)
    (gdb) break main / continue / stepi / info registers / x/8xw 0x20100000
    (gdb) monitor info    # any console command of the monitor (monitor help)
    (gdb) detach          # back to the text console on the same port
"""
import argparse
import os
import sys
import time
import zlib

PROMPT = b"svc> "
BLOCK = 0x8000
USER_BASE = 0x20100000


class SerialPort:
    """pyserial transport"""
    def __init__(self, port, timeout=0.05):
        import serial
        self.s = serial.Serial(port, 115200, timeout=timeout, write_timeout=5)

    def write(self, b): self.s.write(b); self.s.flush()
    def read(self, n=4096): return self.s.read(n)
    def close(self): self.s.close()


class Link:
    """monitor protocol on top of a transport with write(bytes) / read(n) -> bytes (may be empty)"""
    def __init__(self, tr, timeout=10.0):
        self.tr, self.timeout, self.buf = tr, timeout, bytearray()

    def _fill(self, t_end):
        d = self.tr.read(4096)
        if d: self.buf += d; return True
        if time.time() > t_end: raise TimeoutError("monitor did not answer (got %r)" % bytes(self.buf[-120:]))
        return False

    def until(self, token, timeout=None):
        t_end = time.time() + (timeout or self.timeout)
        while token not in self.buf: self._fill(t_end)
        i = self.buf.index(token) + len(token)
        out = bytes(self.buf[:i]); del self.buf[:i]
        return out

    def exact(self, n, timeout=None):
        t_end = time.time() + (timeout or self.timeout)
        while len(self.buf) < n: self._fill(t_end)
        out = bytes(self.buf[:n]); del self.buf[:n]
        return out

    def drain(self, secs):
        t_end = time.time() + secs
        while time.time() < t_end: self.buf += self.tr.read(4096)
        self.buf.clear()

    def sync(self):
        """get a clean prompt (Ctrl-D leaves gdb mode if the stub was left in it, Ctrl-U drops a partial line)"""
        self.tr.write(b"\x04\x15")
        self.drain(0.3)
        self.tr.write(b"\r")
        self.until(PROMPT, 3.0)
        self.drain(0.1)

    def cmd(self, line, timeout=None):
        self.tr.write(line.encode() + b"\r")
        out = self.until(PROMPT, timeout).decode(errors="replace")
        lines = out.split("\r\n")
        return "\n".join(lines[1:-1])               # drop the echo and the prompt

    def read_mem(self, addr, n, progress=None):
        out = bytearray()
        while len(out) < n:
            k = min(BLOCK, n - len(out))
            self.tr.write(b"rb 0x%x %d\r" % (addr + len(out), k))
            self.until(b"=", 5)
            hdr = self.until(b"\r\n").decode().split()
            if hdr[0] != "RB": self.until(PROMPT); raise IOError("rb failed: " + " ".join(hdr))
            data = self.exact(int(hdr[1]), 30)
            self.until(PROMPT)
            if zlib.crc32(data) != int(hdr[2], 16): raise IOError("CRC mismatch reading 0x%x" % (addr + len(out)))
            out += data
            if progress: progress(len(out), n)
        return bytes(out)

    def write_mem(self, addr, data, progress=None):
        done = 0
        while done < len(data):
            blk = data[done:done + BLOCK]
            self.tr.write(b"wb 0x%x %d 0x%08x\r" % (addr + done, len(blk), zlib.crc32(blk)))
            self.until(b"=", 5)
            r = self.until(b"\r\n").decode().strip()
            if r != "WB go": self.until(PROMPT); raise IOError("wb refused: " + r)
            for i in range(0, len(blk), 1024): self.tr.write(blk[i:i + 1024])
            self.until(b"=", 30)
            r = self.until(b"\r\n").decode().strip()
            self.until(PROMPT)
            if not r.startswith("OK"): raise IOError("wb failed at 0x%x: %s" % (addr + done, r))
            done += len(blk)
            if progress: progress(done, len(data))
        return done

    def run_blob(self, data, addr=USER_BASE, args=()):
        self.write_mem(addr, data)
        return self.cmd("go 0x%x %s" % (addr, " ".join("0x%x" % a for a in args)), 600)


def _progress(a, b):
    sys.stderr.write("\r%d / %d bytes" % (a, b)); sys.stderr.flush()
    if a >= b: sys.stderr.write("\n")


def console(port):
    import select, termios, tty
    tr = SerialPort(port, timeout=0)
    fd = sys.stdin.fileno(); old = termios.tcgetattr(fd)
    print("open705 console on %s - Ctrl-] quits" % port)
    tr.write(b"\r")
    try:
        tty.setraw(fd)
        while True:
            r, _, _ = select.select([fd, tr.s.fileno()], [], [], 0.2)
            if fd in r:
                c = os.read(fd, 64)
                if b"\x1d" in c: break
                tr.write(c)
            d = tr.read(4096)
            if d: os.write(sys.stdout.fileno(), d)
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old); tr.close(); print()


def gdb(port, rest):
    exe = None
    for cand in ("arm-none-eabi-gdb", "gdb-multiarch"):
        for d in os.environ.get("PATH", "").split(os.pathsep):
            if os.access(os.path.join(d, cand), os.X_OK): exe = cand; break
        if exe: break
    if not exe: sys.exit("no arm-none-eabi-gdb / gdb-multiarch in PATH")
    args = [exe, "-q", "-ex", "set confirm off", "-ex", "set architecture arm", "-ex", "set remotetimeout 10",
            "-ex", "target extended-remote " + port] + rest
    print(" ".join(args))
    os.execvp(exe, args)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", default=os.environ.get("SVC705_PORT", "/dev/ttyACM0"))
    ap.add_argument("action", choices=["console", "cmd", "get", "put", "run", "gdb"])
    ap.add_argument("args", nargs=argparse.REMAINDER)
    a = ap.parse_args()
    num = lambda s: int(s, 0)
    if a.action == "console": return console(a.port)
    if a.action == "gdb": return gdb(a.port, [x for x in a.args if x != "--"])
    lk = Link(SerialPort(a.port)); lk.sync()
    if a.action == "cmd": print(lk.cmd(" ".join(a.args), 600))
    elif a.action == "get":
        data = lk.read_mem(num(a.args[0]), num(a.args[1]), _progress)
        open(a.args[2], "wb").write(data); print("%d bytes, crc32 %08x -> %s" % (len(data), zlib.crc32(data), a.args[2]))
    elif a.action == "put":
        data = open(a.args[0], "rb").read()
        lk.write_mem(num(a.args[1]), data, _progress); print("%d bytes -> 0x%x, crc32 %08x verified by the monitor" % (len(data), num(a.args[1]), zlib.crc32(data)))
    elif a.action == "run":
        data = open(a.args[0], "rb").read()
        addr = num(a.args[1]) if len(a.args) > 1 else USER_BASE
        print(lk.run_blob(data, addr, [num(x) for x in a.args[2:6]]))


if __name__ == "__main__":
    main()
