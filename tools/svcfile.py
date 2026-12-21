#!/usr/bin/env python3
"""PC side of the file transfer over the radio's USB CDC console: the open705 bootloader (`svc> `) or the product firmware (`fw> `).

    svcfile.py [-p /dev/ttyACM0] [--v1] put <local> <radio path>   PC -> SD card (SHA-256 checked on the radio)
        product firmware 20261221v89+: streamed `sd put2` (32 KiB frames, 128 KiB window, cumulative acks; main/firmware/rtcore/sdput.c);
        a bootloader: the stop-and-wait `sd put` below (tried after put2 was refused, or always with --v1)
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

    def _fill(self, want=1):
        # (20261221) ask the port for no more than is still missing: pyserial's read(n) waits until n bytes came OR its timeout ran
        # out, so read(4096) for a 1-byte ack cost the full port timeout per chunk (radio_svc.py's 50 ms: 8 MiB took 142 s, 59 kB/s)
        d = self.p.read(max(1, want))
        if d: self.buf += d
        return bool(d)

    def read_exact(self, n):
        t0 = time.time()
        while len(self.buf) < n:
            if self._fill(n - len(self.buf)): t0 = time.time()
            elif time.time() - t0 > self.timeout: raise TimeoutError("radio does not answer")
        d, self.buf = self.buf[:n], self.buf[n:]
        return d

    def line(self):
        t0 = time.time()
        while b"\n" not in self.buf:
            if self._fill(1): t0 = time.time()
            elif time.time() - t0 > self.timeout: raise TimeoutError("radio does not answer")
        i = self.buf.index(b"\n")
        l, self.buf = self.buf[:i], self.buf[i + 1:]
        return l.strip(b"\r").decode(errors="replace")

    def command(self, text):
        """send a console command; return the lines up to and including the OK/ERR/READY/DATA line"""
        # (20261219) stale input is dropped - except the start of the prompt that followed the last answer: when a USB packet ends
        # after "OK\r\ns", dropping the "s" made the next echo read "vc> <command>", which was then taken for an answer line
        # (20261221) the product firmware's console (prompt "fw> ", every answer ends with "=DONE") is served too: `sd put2`
        self.buf = self.buf if self.buf and (b"svc> ".startswith(self.buf) or b"fw> ".startswith(self.buf)) else b""
        self.p.write(text.encode() + b"\r")
        out = []
        while True:
            l = self.line()
            k = l
            while k.startswith(("svc> ", "fw> ")): k = k.split("> ", 1)[1]
            if k == text: continue                      # echo
            out.append(k)
            if k.split(" ")[0] in ("OK", "ERR", "READY", "READY2", "DATA", "=DONE"): return out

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

    def put(self, data, path, v1=False):
        """streamed `sd put2` (product firmware 20261221v89+) when the other side has it, else the stop-and-wait `sd put` (every bootloader)"""
        dig = hashlib.sha256(data).hexdigest()
        if not v1:
            r = self.command("sd put2 %s %d %s" % (path, len(data), dig))
            if r[-1].startswith("READY2"): return self._put2(data, int(r[-1].split()[1]), int(r[-1].split()[2]))
            if not r[-1].startswith("ERR sd ls|del|sha256|get|put"):     # (that one = a bootloader without put2: fall back below)
                if r[-1] == "=DONE": raise IOError("this firmware has no `sd put2` (20261221v89 and later): " + " | ".join(r))
                raise IOError(" ".join(r))
        r = self.command("sd put %s %d %s" % (path, len(data), dig))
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

    def _put2(self, data, chunk, window):
        """the streamed protocol (main/firmware/rtcore/sdput.c): frames A5 5A | u32 off | u16 len | u16 0 | data | u32 crc32(header + data),
        up to `window` bytes ahead of the last ack; acks 'A' u32 next (cumulative), 'N' u32 next = go back to next"""
        chunk = max(1, min(chunk, 0xFFFF)); total = len(data)
        sent = acked = 0; naks = 0
        while acked < total:
            while sent < total and sent - acked < window:
                c = data[sent:sent + chunk]; hdr = struct.pack("<IHH", sent, len(c), 0)
                self.p.write(b"\xa5\x5a" + hdr + c + struct.pack("<I", zlib.crc32(hdr + c)))
                sent += len(c)
            a = self.read_exact(1)
            while a not in (b"A", b"N", b"E"): a = self.read_exact(1)
            if a == b"E":                                   # the radio gave up ("ERR ..."): its reason, not a bogus ack
                l = "E" + self.line()
                while self.line().strip() != "=DONE": pass
                raise IOError(l)
            nxt = struct.unpack("<I", self.read_exact(4))[0]
            if nxt > total: raise IOError("radio acknowledged %d of %d bytes" % (nxt, total))
            acked = max(acked, nxt)
            if a == b"N":
                naks += 1
                if naks > 20: raise IOError("more than 20 frames rejected (last at %d)" % nxt)
                sent = nxt
        while True:
            l = self.line()
            if l.startswith(("OK", "ERR")): break
        while self.line().strip() != "=DONE": pass        # (the console's end marker: the next command must not take it for its answer)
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
    ap.add_argument("--v1", action="store_true", help="put: the stop-and-wait `sd put` even where `sd put2` exists")
    ap.add_argument("op", choices=["put", "get", "flashread", "cmd"])
    ap.add_argument("args", nargs="+")
    a = ap.parse_args()
    import serial
    l = Link(serial.Serial(a.port, 115200, timeout=0.2))
    if a.op == "put":
        d = open(a.args[0], "rb").read(); t0 = time.time(); r = l.put(d, a.args[1], v1=a.v1); dt = max(time.time() - t0, 1e-3)
        print(r); print("%d bytes in %.1f s = %.0f kB/s" % (len(d), dt, len(d) / 1000.0 / dt))
    elif a.op == "get": d = l.get(a.args[0]); open(a.args[1], "wb").write(d); print("%d bytes, sha256 %s" % (len(d), hashlib.sha256(d).hexdigest()))
    elif a.op == "flashread": d = l.flashread(*a.args[:-1]); open(a.args[-1], "wb").write(d); print("%d bytes, sha256 %s" % (len(d), hashlib.sha256(d).hexdigest()))
    else: print("\n".join(l.command(" ".join(a.args))))


if __name__ == "__main__":
    main()
