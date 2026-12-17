#!/usr/bin/env python3
"""Screenshot of the IC-705's LCD through the console of the open705 diagnostic firmware (main/diag/m_shot.c, main/diag/SHOT.md).

    screenshot705.py [-p PORT] [-o NAME] [--info] [--retries N]

PORT   a serial device (/dev/ttyACM0, needs pyserial) or host:port of a TCP relay of the console
       (the QEMU machine's USB (A) port: 127.0.0.1:50705). Default /dev/ttyACM0.
NAME   output name without extension (default shot): NAME.bmp (the file exactly as the radio sent it) and
       NAME.png (the same pixels; written with zlib only).

The radio answers `screenshot usb` with

    SHOT-BEGIN bmp <bytes> <width> <height>
    <base64 lines, 76 characters>
    SHOT-END <bytes> <crc32 of the file, hex>

Length and CRC-32 are checked; on a mismatch the command is sent again (--retries, default 3).
Exit status 0 = picture written, 1 = failed. Only the Python standard library is needed for TCP."""
import argparse, base64, re, socket, struct, sys, time, zlib


class ShotError(Exception):
    pass


B64_LINE = re.compile(r"[A-Za-z0-9+/]{2,76}={0,2}")


def decode(lines):
    """lines of console text containing one SHOT-BEGIN .. SHOT-END block -> the BMP file (bytes). Raises ShotError."""
    data, size, inside = [], None, False
    for l in lines:
        l = l.strip()
        if l.startswith("diag> "): l = l[6:]
        if l.startswith("SHOT-BEGIN "):
            p = l.split()
            if len(p) != 5 or p[1] != "bmp" or not p[2].isdigit(): raise ShotError("unknown header: %r" % l)
            size, inside, data = int(p[2]), True, []
        elif l.startswith("SHOT-ABORT"):
            raise ShotError("the radio stopped the transfer")
        elif l.startswith("SHOT-END "):
            if not inside: raise ShotError("SHOT-END without SHOT-BEGIN")
            p = l.split()
            try:
                raw = base64.b64decode("".join(data), validate=True); end_size, end_crc = int(p[1]), int(p[2], 16)
            except Exception as e: raise ShotError("damaged data or end line: %s" % e)
            if len(raw) != size or end_size != size: raise ShotError("length %d, announced %d / %d" % (len(raw), size, end_size))
            if zlib.crc32(raw) != end_crc: raise ShotError("CRC-32 %08x, the radio says %08x" % (zlib.crc32(raw), end_crc))
            return raw
        elif inside and B64_LINE.fullmatch(l):              # any other console line that got in between is not part of the file
            data.append(l)
    raise ShotError("no complete SHOT-BEGIN .. SHOT-END block" + ("" if size is None else " (transfer cut off)"))


def bmp_pixels(bmp):
    """24-bit uncompressed BMP -> (width, height, rows top first, each bytes R G B ...)"""
    if bmp[:2] != b"BM": raise ShotError("not a BMP file")
    if len(bmp) < 54: raise ShotError("BMP header cut off")
    off = struct.unpack_from("<I", bmp, 10)[0]
    hdr, w, h, planes, bpp, comp = struct.unpack_from("<IiiHHI", bmp, 14)
    if hdr != 40 or planes != 1 or bpp != 24 or comp != 0 or w <= 0 or h == 0: raise ShotError("not a 24-bit uncompressed BMP")
    rl = (3 * w + 3) & ~3
    if len(bmp) < off + rl * abs(h): raise ShotError("BMP shorter than its header says")
    rows = []
    for y in range(abs(h)):
        k = abs(h) - 1 - y if h > 0 else y                 # h > 0: bottom-up file
        r = bmp[off + k * rl: off + k * rl + 3 * w]
        rgb = bytearray(3 * w)
        rgb[0::3], rgb[1::3], rgb[2::3] = r[2::3], r[1::3], r[0::3]                                # B G R -> R G B
        rows.append(bytes(rgb))
    return w, abs(h), rows


def png(w, h, rows):
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    raw = b"".join(b"\0" + r for r in rows)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")


class Port:
    """read(n) / write(b) over a TCP socket or a serial device"""
    def __init__(self, name):
        self.sock = self.ser = None
        if not name.startswith("/") and ":" in name and not name.upper().startswith("COM"):
            host, port = name.rsplit(":", 1)
            self.sock = socket.create_connection((host, int(port)), timeout=10)
            self.sock.settimeout(0.2)
        else:
            import serial
            self.ser = serial.Serial(name, 115200, timeout=0.2)

    def read(self, n=65536):
        if self.ser: return self.ser.read(n)
        try:
            d = self.sock.recv(n)
            if not d: raise ShotError("the connection was closed")
            return d
        except socket.timeout:
            return b""

    def write(self, b):
        if self.ser: self.ser.write(b)
        else: self.sock.sendall(b)

    def close(self):
        (self.ser or self.sock).close()


def command(port, text, timeout=60.0, idle=8.0):
    """send one console command, return its output lines up to the `=DONE` line"""
    t0 = time.time()
    while port.read() and time.time() - t0 < 2.0: pass      # what was waiting (2 s at most on a console that keeps talking)
    port.write(text.encode() + b"\r")
    buf, last = b"", time.time()
    while b"=DONE" not in buf:
        d = port.read()
        if d: buf += d; last = time.time()
        elif time.time() - last > idle: raise ShotError("no answer from the console for %d s (%d bytes so far)" % (idle, len(buf)))
        if time.time() - t0 > timeout: raise ShotError("the command did not finish in %d s" % timeout)
    return buf.decode("latin1").replace("\r", "").split("\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", default="/dev/ttyACM0")
    ap.add_argument("-o", "--out", default="shot")
    ap.add_argument("--info", action="store_true", help="print `screenshot info` first")
    ap.add_argument("--retries", type=int, default=3)
    a = ap.parse_args()
    try:
        port = Port(a.port)
    except Exception as e:
        print("cannot open %s: %s" % (a.port, e)); return 1
    try:
        if a.info:
            for l in command(port, "screenshot info"):
                if l.startswith("screenshot:"): print(l)
        err = None
        for attempt in range(max(1, a.retries)):
            try:
                lines = command(port, "screenshot usb")
                for l in lines:
                    if l.startswith("screenshot:"): print(l)
                bmp = decode(lines)
                w, h, rows = bmp_pixels(bmp)
                open(a.out + ".bmp", "wb").write(bmp)
                open(a.out + ".png", "wb").write(png(w, h, rows))
                print("%s.bmp (%d bytes, crc32 %08x, pixel data crc32 %08x), %s.png: %d x %d" % (a.out, len(bmp), zlib.crc32(bmp), zlib.crc32(bmp[54:]), a.out, w, h))
                return 0
            except (ShotError, OSError) as e:
                err = e; print("attempt %d: %s" % (attempt + 1, e))
        print("FAILED: %s" % err)
        return 1
    finally:
        port.close()


if __name__ == "__main__":
    sys.exit(main())
