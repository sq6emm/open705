#!/usr/bin/env python3
"""PC side of the bootloader's file transfer (CDC-ACM console of the open705 bootloader).

    svcfile.py [-p /dev/ttyACM0] put <local> <radio path>      PC -> SD card (SHA-256 checked on the radio)
    svcfile.py [-p ...] get <radio path> <local>               SD card -> PC
    svcfile.py [-p ...] flashread <region | off len> <local>   flash -> PC (whole chip: 0 0x1000000)
    svcfile.py [-p ...] cmd <command ...>                      run one console command, print the answer

Needs pyserial; Linux: the radio shows up as /dev/ttyACM*, the user must be in group `dialout`.
Framing (both directions): 0xA5 | u16 len | data | u32 crc32; the receiver answers A / N (resend);
every transfer ends with a SHA-256 comparison. The class takes any object with read(n)/write(b),
so the emulator tests drive the same code."""
import argparse, hashlib, struct, sys, time, zlib

CHUNK = 4096


class Link:
    def __init__(self, port, timeout=15.0):
        self.p = port; self.timeout = timeout; self.buf = b""

    def _fill(self):
        d = self.p.read(4096)
        if d: self.buf += d
        return bool(d)

    def read_exact(self, n):
        t0 = time.time()
        while len(self.buf) < n:
            if self._fill(): t0 = time.time()
            elif time.time() - t0 > self.timeout: raise TimeoutError("radio does not answer")
        d, self.buf = self.buf[:n], self.buf[n:]
        return d

    def line(self):
        t0 = time.time()
        while b"\n" not in self.buf:
            if self._fill(): t0 = time.time()
            elif time.time() - t0 > self.timeout: raise TimeoutError("radio does not answer")
        i = self.buf.index(b"\n")
        l, self.buf = self.buf[:i], self.buf[i + 1:]
        return l.strip(b"\r").decode(errors="replace")

    def command(self, text):
        """send a console command; return the lines up to and including the OK/ERR/READY/DATA line"""
        # (20261219) stale input is dropped - except the start of the prompt that followed the last answer: when a USB packet ends
        # after "OK\r\ns", dropping the "s" made the next echo read "vc> <command>", which was then taken for an answer line
        self.buf = self.buf if self.buf and b"svc> ".startswith(self.buf) else b""
        self.p.write(text.encode() + b"\r")
        out = []
        while True:
            l = self.line()
            k = l[5:] if l.startswith("svc> ") else l
            if k == text: continue                      # echo
            out.append(k)
            if k.split(" ")[0] in ("OK", "ERR", "READY", "DATA"): return out

    def _chunks_in(self, total):
        h = hashlib.sha256(); got = bytearray()
        while len(got) < total:
            while self.read_exact(1) != b"\xa5": pass
            n = struct.unpack("<H", self.read_exact(2))[0]
            data = self.read_exact(n); crc = struct.unpack("<I", self.read_exact(4))[0]
            if n == 0 or n > CHUNK or zlib.crc32(data) != crc: self.p.write(b"N"); continue
            self.p.write(b"A"); got += data; h.update(data)
        while True:
            l = self.line()
            if l.startswith(("OK", "ERR")): break
        if not l.startswith("OK") or l.split()[1] != h.hexdigest(): raise IOError("transfer check failed: " + l)
        return bytes(got)

    def put(self, data, path):
        r = self.command("sd put %s %d %s" % (path, len(data), hashlib.sha256(data).hexdigest()))
        if r[-1] != "READY": raise IOError(" ".join(r))
        for o in range(0, len(data), CHUNK):
            c = data[o:o + CHUNK]; frame = b"\xa5" + struct.pack("<H", len(c)) + c + struct.pack("<I", zlib.crc32(c))
            for tries in range(5):
                self.p.write(frame)
                a = self.read_exact(1)
                while a not in (b"A", b"N"): a = self.read_exact(1)
                if a == b"A": break
            else: raise IOError("chunk at %d rejected 5 times" % o)
        while True:
            l = self.line()
            if l.startswith(("OK", "ERR")): break
        if not l.startswith("OK"): raise IOError(l)
        return l

    def get(self, path):
        r = self.command("sd get " + path)
        if not r[-1].startswith("DATA"): raise IOError(" ".join(r))
        return self._chunks_in(int(r[-1].split()[1]))

    def flashread(self, *where):
        r = self.command("flash read " + " ".join(where))
        if not r[-1].startswith("DATA"): raise IOError(" ".join(r))
        return self._chunks_in(int(r[-1].split()[1]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", default="/dev/ttyACM0")
    ap.add_argument("op", choices=["put", "get", "flashread", "cmd"])
    ap.add_argument("args", nargs="+")
    a = ap.parse_args()
    import serial
    l = Link(serial.Serial(a.port, 115200, timeout=0.2))
    if a.op == "put": print(l.put(open(a.args[0], "rb").read(), a.args[1]))
    elif a.op == "get": d = l.get(a.args[0]); open(a.args[1], "wb").write(d); print("%d bytes, sha256 %s" % (len(d), hashlib.sha256(d).hexdigest()))
    elif a.op == "flashread": d = l.flashread(*a.args[:-1]); open(a.args[-1], "wb").write(d); print("%d bytes, sha256 %s" % (len(d), hashlib.sha256(d).hexdigest()))
    else: print("\n".join(l.command(" ".join(a.args))))


if __name__ == "__main__":
    main()
