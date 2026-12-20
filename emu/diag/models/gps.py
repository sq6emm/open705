"""GPS receiver IC181 on SCIF2 -- port of the FP705_GPS block of qemu-machine/src/scif.c
(scif_gps_powered 1704, scif_gps_deliver 1709, scif_gps_second 1739, scif_gps_tx 1815,
scif_gps_init 1866).

QEMU facts this follows:
 * Runs only while GPSPWS P11_1 and GPS_RST P11_2 are both driven high as port outputs
   (both nets read low when the CPU does not drive them: gpio.c pulldown705). PSC P11_0 and the
   PWRS rail P7_15 are not looked at.
 * CPU -> module only while P4_14 is alternate function 7 (TxD2); module -> CPU only while
   P4_15 is function 7 (RxD2), otherwise the module's output is dropped.
 * NO boot banner and no spontaneous output after power-up. Commands are lines "@NAME [args]"
   ended by CR or LF (the stock firmware sends "@GVI\r\n"); every one is answered
   "[NAME] Done\r\n" at once. "@GVI" first prints the version line "13196,0\r\n".
   @GCD / @GSP / @GHS / @GWS / @GSR start positioning, @GSTP stops it.
 * While positioning: GGA, GLL, GSA, GSV (n), RMC, VTG, ZDA on every whole second of virtual
   time, valid checksums, paced at the port's baud rate; a second is skipped while more than
   2048 bytes are still waiting. With SCSCR.RE = 0 the pending output is dropped.
Deviation (stricter than QEMU, on purpose): losing power or reset stops positioning and clears
the command buffer; QEMU keeps "positioning" across a power cycle. QEMU takes the date/time
from the host clock; here it is `epoch` + board.t().
"""
import time

PINS_OUT = {}       # GPS_RXD P4_15 is a SCIF function pin, fed through ScifUart.feed()
PRN = (2, 5, 7, 9, 13, 15, 18, 20, 26, 29, 30, 31)
START = ('GCD', 'GSP', 'GHS', 'GWS', 'GSR')


def nmea(body):
    cs = 0
    for c in body.encode():
        cs ^= c
    return ('$%s*%02X\r\n' % (body, cs)).encode()


def _coord(v, lat):
    a = abs(v)
    deg = int(a)
    hemi = ('N' if v >= 0 else 'S') if lat else ('E' if v >= 0 else 'W')
    return ('%02d%07.4f' if lat else '%03d%07.4f') % (deg, (a - deg) * 60.0), hemi


class Gps:
    rx_off_flush = True                 # scif_gps_deliver: receiver off -> output lost

    def __init__(self, board, uart, present=True, version='13196', build='0', fix=True,
                 lat=52.2297, lon=21.0122, alt=110.0, sats=9, epoch=1767225600):
        self.b, self.u, self.present = board, uart, present
        self.version, self.build = version, build
        self.fix, self.lat, self.lon, self.alt, self.sats = fix, lat, lon, alt, sats
        self.epoch = epoch              # 2026-01-01 00:00:00 UTC at board.t() = 0
        self.cmd, self.nav, self.was_on = bytearray(), False, False
        self.next_sec = 1.0
        self.replay, self.replay_n = None, 0    # 20261220: a list of per-second blocks (bytes, CR LF lines) played instead of the synthetic output
        uart.attach(self)

    def load_replay(self, path):
        """20261220 (fw-gnss, the GPS screen): blocks of sentences separated by blank lines (emu/fw/fixtures/gnss_multi.nmea); block n
        is the output of the n-th second after the start command (@GSP / @GCD ...), the file starts again after its last block"""
        txt = open(path).read().replace('\r', '')
        self.replay = [('\r\n'.join(b.split('\n')) + '\r\n').encode() for b in txt.strip().split('\n\n')]

    def ext_level(self, port, bit):
        return None

    def _fn(self, port, bit, fn):
        g = self.b.gpio
        return g.fn(port, bit) == fn if hasattr(g, 'fn') else g.driven(port, bit) == 'alt'

    def powered(self):
        g = self.b.gpio
        return self.present and g.driven(11, 1) == 1 and g.driven(11, 2) == 1

    def line_ok(self):                  # checked by ScifUart at each byte delivery
        return self.powered() and self._fn(4, 15, 7)

    def poll(self):
        on = self.powered()
        if on != self.was_on:
            self.was_on = on
            self.b.event('gps: %s' % ('running' if on else 'off / in reset'))
            if not on:
                self.nav = False
                self.cmd = bytearray()
                self.u.flush_rx()
        now = self.b.t()
        while self.next_sec <= now:     # scif_gps_second
            t, self.next_sec = self.next_sec, self.next_sec + 1.0
            if on and self.nav and self.u.pending() <= 2048:
                self.u.feed(self.second(t), at=t)

    def second(self, t):
        if self.replay:                 # (block 0 = the first second after the start command: a fixed time to first fix)
            b = self.replay[self.replay_n % len(self.replay)]
            self.replay_n += 1
            return b
        tm = time.gmtime(self.epoch + int(t))
        hms = '%02d%02d%02d.00' % (tm.tm_hour, tm.tm_min, tm.tm_sec)
        dmy = '%02d%02d%02d' % (tm.tm_mday, tm.tm_mon, tm.tm_year % 100)
        la, hla = _coord(self.lat, True)
        lo, hlo = _coord(self.lon, False)
        ns = min(max(int(self.sats), 4), 12) if self.fix else 0
        out = bytearray()
        if self.fix:
            out += nmea('GPGGA,%s,%s,%s,%s,%s,1,%02d,0.9,%.1f,M,0.0,M,,'
                        % (hms, la, hla, lo, hlo, ns, self.alt))
            out += nmea('GPGLL,%s,%s,%s,%s,%s,A,A' % (la, hla, lo, hlo, hms))
        else:
            out += nmea('GPGGA,%s,,,,,0,00,99.9,,,,,,' % hms)
            out += nmea('GPGLL,,,,,%s,V,N' % hms)
        gsa = 'GPGSA,A,3' if self.fix else 'GPGSA,A,1'
        for i in range(12):
            gsa += ',%02d' % PRN[i] if i < ns else ','
        out += nmea(gsa + (',1.5,0.9,1.2' if self.fix else ',99.9,99.9,99.9'))
        msgs = max(1, (ns + 3) // 4)
        for m in range(msgs):
            gsv = 'GPGSV,%d,%d,%02d' % (msgs, m + 1, ns)
            for i in range(m * 4, min(ns, m * 4 + 4)):
                gsv += ',%02d,%02d,%03d,%02d' % (PRN[i], 15 + (i * 7) % 70, (i * 37) % 360,
                                                 32 + (i * 5) % 15)
            out += nmea(gsv)
        if self.fix:
            out += nmea('GPRMC,%s,A,%s,%s,%s,%s,0.0,0.0,%s,,,A' % (hms, la, hla, lo, hlo, dmy))
            out += nmea('GPVTG,0.0,T,,M,0.0,N,0.0,K,A')
        else:
            out += nmea('GPRMC,%s,V,,,,,,,%s,,,N' % (hms, dmy))
            out += nmea('GPVTG,,,,,,,,,N')
        out += nmea('GPZDA,%s,%02d,%02d,%04d,00,00' % (hms, tm.tm_mday, tm.tm_mon, tm.tm_year))
        return bytes(out)

    def rx_from_cpu(self, byte):        # scif_gps_tx
        if not self.powered() or not self._fn(4, 14, 7):
            self.cmd = bytearray()      # TxD2 not routed / module off
            return
        if byte in (0x0D, 0x0A):
            if self.cmd and self.cmd[0] == 0x40:
                name = ''
                for c in self.cmd[1:16].decode('latin1'):
                    if not (c.isupper() and c.isascii() or c.isdigit()):
                        break
                    name += c
                self.b.event('gps: cmd %s' % self.cmd.decode('latin1'))
                if name == 'GSTP':
                    self.nav = False
                elif name in START:
                    if not self.nav:
                        self.replay_n = 0
                    self.nav = True
                if name == 'GVI':
                    self.u.feed(('%s,%s\r\n' % (self.version, self.build)).encode())
                self.u.feed(('[%s] Done\r\n' % name).encode())
            self.cmd = bytearray()
            return
        if len(self.cmd) < 159:
            self.cmd.append(byte)
