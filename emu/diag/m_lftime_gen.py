#!/usr/bin/env python3
"""Signal generators for the time-signal module (main/diag/m_lftime*.c, main/diag/M_LFTIME.md section 8), written from the
published signal descriptions - nothing here is taken from the decoder sources:

  DCF77      77.5 kHz, PTB: amplitude keyed second marks (carrier down to 15 % for 100 ms = 0, 200 ms = 1, no mark
             in second 59), the 59 bits of a minute = legal time (CET / CEST) of the FOLLOWING minute.
  e-CzasPL   225 kHz, GUM (Solec Kujawski): phase keyed, 50 bit/s, 96-bit time frame at the start of a 3 s slot,
             S = number of 3 s periods since 2000-01-01 00:00:00 UTC.

Both are produced as the RECEIVER AUDIO of an SSB receiver in USB whose dial is 1000 Hz below the carrier: a tone of
1000 Hz (+ offset) carrying the amplitude (DCF77) or the phase (e-CzasPL) of the carrier, 16-bit samples.
Time is always "seconds since 2000-01-01 00:00:00 UTC" (2000 epoch: unix time - 946684800).
"""
import math, random, struct

E2000 = 946684800
DIM = [31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31]


def leap_year(y):
    return (y % 4 == 0 and y % 100 != 0) or y % 400 == 0


def days2000(y, mo, d):
    n = sum(366 if leap_year(i) else 365 for i in range(2000, y))
    n += sum(DIM[i - 1] + (1 if i == 2 and leap_year(y) else 0) for i in range(1, mo))
    return n + d - 1


def epoch(y, mo, d, h=0, mi=0, s=0):
    """seconds since 2000-01-01 of a civil date / time (no zone)"""
    return days2000(y, mo, d) * 86400 + h * 3600 + mi * 60 + s


def civil(e):
    """(y, mo, d, h, mi, s, weekday Monday = 1 .. Sunday = 7)"""
    days, r = divmod(e, 86400)
    wd = (days + 5) % 7 + 1                 # 2000-01-01 was a Saturday
    y = 2000
    while days >= (366 if leap_year(y) else 365):
        days -= 366 if leap_year(y) else 365
        y += 1
    mo = 1
    while days >= DIM[mo - 1] + (1 if mo == 2 and leap_year(y) else 0):
        days -= DIM[mo - 1] + (1 if mo == 2 and leap_year(y) else 0)
        mo += 1
    return y, mo, days + 1, r // 3600, r // 60 % 60, r % 60, wd


def last_sunday(y, mo):
    """UTC epoch of 01:00 UTC on the last Sunday of the month (the moment of the EU summer-time changes)"""
    d = DIM[mo - 1]
    while civil(epoch(y, mo, d))[6] != 7:
        d -= 1
    return epoch(y, mo, d, 1)


def eu_cest(utc):
    y = civil(utc)[0]
    return last_sunday(y, 3) <= utc < last_sunday(y, 10)


# ------------------------------------------------------------------------------------------------ DCF77
def dcf_minute_bits(utc_next, cest=None, a1=0, a2=0, call=0, weather=0):
    """the 59 bits sent during the minute BEFORE utc_next (a whole UTC minute): the legal time of utc_next.
    bit 0 = 0; 1..14 other content (weather: 14-bit number, LSB first); 15 call bit; 16 A1 (zone change at the end
    of this hour); 17 Z1 = CEST; 18 Z2 = CET; 19 A2 (leap second at the end of this hour); 20 = 1; 21..27 minute
    (BCD, LSB first: 1 2 4 8 10 20 40); 28 P1; 29..34 hour; 35 P2; 36..41 day; 42..44 weekday (Monday = 1);
    45..49 month; 50..57 year; 58 P3. P1, P2, P3 = even parity."""
    if cest is None:
        cest = eu_cest(utc_next)
    y, mo, d, h, mi, _s, wd = civil(utc_next + (7200 if cest else 3600))
    b = [0] * 59
    for k in range(14):
        b[1 + k] = (weather >> k) & 1
    b[15] = call; b[16] = a1; b[17] = 1 if cest else 0; b[18] = 0 if cest else 1; b[19] = a2; b[20] = 1

    def put(first, n, v):
        w = [1, 2, 4, 8, 10, 20, 40, 80]
        for k in range(n - 1, -1, -1):
            if v >= w[k]:
                b[first + k] = 1
                v -= w[k]
    put(21, 7, mi); put(29, 6, h); put(36, 6, d)
    for k in range(3):
        b[42 + k] = (wd >> k) & 1
    put(45, 5, mo); put(50, 8, y % 100)
    b[28] = sum(b[21:28]) & 1
    b[35] = sum(b[29:35]) & 1
    b[58] = sum(b[36:58]) & 1
    return b


class Dcf77:
    """DCF77 as audio. utc0 = UTC (2000 epoch, may be fractional) at elapsed time 0.
    leap_at: UTC second (a whole hour) before which one leap second 23:59:60 is inserted - from then on UTC is one
    second behind the elapsed time. a1_at: UTC second of a zone change (announced one hour ahead; the zone flag
    changes at it). cest: None = EU rule (with a1_at: the rule follows the change), True / False = fixed.
    drop: {elapsed second: None}: no second mark in that second (carrier stays up).
    flip: {elapsed second: True}: the bit of that second is sent inverted.
    bad: function(bits, utc_next) -> bits, to send wrong minutes.
    depth = residual carrier in the mark (0.15). tau = time constant of the amplitude steps, s (0 = instant)."""

    def __init__(self, utc0, leap_at=None, a1_at=None, cest=None, drop=None, flip=None, bad=None, depth=0.15, tau=0.0):
        self.utc0, self.leap_at, self.a1_at, self.cest = utc0, leap_at, a1_at, cest
        self.drop, self.flip, self.bad, self.depth, self.tau = drop or {}, flip or {}, bad, depth, tau
        self._bits = {}

    def utc(self, elapsed):
        """(UTC second, fraction, is_leap_second) at an elapsed time"""
        t = self.utc0 + elapsed
        s = math.floor(t)
        f = t - s
        if self.leap_at is not None and s >= self.leap_at:
            if s == self.leap_at:
                return s - 1, f, True           # 23:59:60
            return s - 1, f, False
        return s, f, False

    def minute_bits(self, mstart):
        b = self._bits.get(mstart)
        if b is None:
            nxt = mstart + 60
            a2 = 1 if self.leap_at is not None and self.leap_at - 3600 <= mstart < self.leap_at else 0
            a1 = 1 if self.a1_at is not None and self.a1_at - 3600 <= mstart < self.a1_at else 0
            b = dcf_minute_bits(nxt, self.cest, a1, a2)
            if self.bad:
                b = self.bad(list(b), nxt)
            self._bits[mstart] = b
        return b

    def mark(self, elapsed):
        """length of the carrier reduction of the second holding `elapsed`: 0.1, 0.2 or 0 (none), and the time into it"""
        s, f, is_leap = self.utc(elapsed)
        e = math.floor(self.utc0 + elapsed) - math.floor(self.utc0)     # elapsed second number (for drop / flip)
        if is_leap:
            return 0.0, f                       # second 60 of the leap minute: the minute marker
        k = s % 60
        mstart = s - k
        leap_minute = self.leap_at is not None and mstart == self.leap_at - 60
        if k == 59:
            if not leap_minute:
                return 0.0, f
            bit = 0                             # second 59 of a 61 s minute: a 0
        else:
            bit = self.minute_bits(mstart)[k]
        if e in self.drop:
            return 0.0, f
        if e in self.flip:
            bit ^= 1
        return (0.2 if bit else 0.1), f

    def amp(self, elapsed):
        ln, f = self.mark(elapsed)
        if not self.tau:
            return self.depth if f < ln else 1.0
        if f < ln:
            return self.depth + (1.0 - self.depth) * math.exp(-f / self.tau)
        if ln:
            return 1.0 - (1.0 - self.depth) * math.exp(-(f - ln) / self.tau)
        return 1.0

    def phase(self, elapsed):
        return 0.0


# ------------------------------------------------------------------------------------------------ e-CzasPL
GF_EXP = [1, 2, 4, 8, 3, 6, 12, 11, 5, 10, 7, 14, 15, 13, 9]       # GF(16), x^4 + x + 1
GF_LOG = {v: i for i, v in enumerate(GF_EXP)}
SCRAMBLE = 0x0A47554D2B                                             # "\nGUM+": its 37 low bits, MSB first, on S29..SK1


def gf_mul(a, b):
    return GF_EXP[(GF_LOG[a] + GF_LOG[b]) % 15] if a and b else 0


def rs_generator():
    """g(x) = (x - a)(x - a^2) ... (x - a^6), coefficients from x^0"""
    g = [1]
    for i in range(1, 7):
        n = [0] * (len(g) + 1)
        for k, c in enumerate(g):
            n[k] ^= gf_mul(c, GF_EXP[i])
            n[k + 1] ^= c
        g = n
    return g


def eczas_frame_bits(n3, tz=1, ls=0, lss=0, tzc=0, sk=0, marker=0x60):
    """the 96 bits of a time frame, in the order sent:
    0..15 0x5555, 16..23 0x60 (time frame), 24..26 101, 27..56 S29..S0 (S = 3 s periods since 2000-01-01 UTC),
    57 58 TZ0 TZ1 (local time ahead of UTC, hours), 59 LS (leap second announced), 60 LSS (its sign), 61 TZC (zone
    change announced), 62 63 SK0 SK1 (transmitter state), 64..87 Reed-Solomon RS(15,9) over GF(16) parity of the 9
    nibbles 27..62, 88..95 CRC-8 (x^8 + x^2 + x + 1, start 0) of bits 24..63. Bits 27..63 are sent XORed with the 37
    low bits of 0x0A47554D2B; RS and CRC are computed over the bits as sent."""
    b = [0] * 96
    for i in range(16):
        b[i] = i & 1
    for i in range(8):
        b[16 + i] = (marker >> (7 - i)) & 1
    b[24:27] = [1, 0, 1]
    d = [(n3 >> (29 - i)) & 1 for i in range(30)] + [tz & 1, (tz >> 1) & 1, ls, lss, tzc, sk & 1, (sk >> 1) & 1]
    for i in range(37):
        b[27 + i] = d[i] ^ ((SCRAMBLE >> (36 - i)) & 1)
    # RS: data nibble k (bits 27 + 4 k ..) is the coefficient of x^(6 + k); parity nibble k (bits 64 + 4 k ..) of x^k
    g = rs_generator()
    rem = [0] * 6 + [int("".join(map(str, b[27 + 4 * k:31 + 4 * k])), 2) for k in range(9)]
    for deg in range(14, 5, -1):
        c = rem[deg]
        if c:
            for j in range(7):
                rem[deg - 6 + j] ^= gf_mul(c, g[j])
    for k in range(6):
        for j in range(4):
            b[64 + 4 * k + j] = (rem[k] >> (3 - j)) & 1
    crc = 0
    for i in range(24, 64):
        fb = ((crc >> 7) & 1) ^ b[i]
        crc = ((crc << 1) & 0xFF) ^ (0x07 if fb else 0)
    for i in range(8):
        b[88 + i] = (crc >> (7 - i)) & 1
    return b


class Eczas:
    """e-CzasPL as audio. utc0 = UTC (2000 epoch) at elapsed time 0. A frame starts at every UTC second that is a
    multiple of 3 (`slots`: function(n3) -> True to send the time frame in that slot; default every slot).
    Bit 1 = the idle carrier phase, bit 0 = the phase retarded by `dev` degrees; every change is a linear ramp of
    `ramp` seconds that starts at the bit edge; the carrier is idle between frames.
    tz: None = 1 / 2 by the EU rule. bad: function(bits, n3) -> bits to send wrong frames."""

    def __init__(self, utc0, dev=36.0, ramp=0.0186, tz=None, ls=0, lss=0, tzc=0, sk=0, slots=None, bad=None, n3_of=None):
        self.utc0, self.dev, self.ramp = utc0, math.radians(dev), ramp
        self.tz, self.ls, self.lss, self.tzc, self.sk, self.slots, self.bad, self.n3_of = tz, ls, lss, tzc, sk, slots, bad, n3_of
        self._lv = {}

    def levels(self, n3):
        """the 97 levels of a slot: 0 = idle, 1 = retarded; index 96 = after the frame (idle); None = no frame"""
        lv = self._lv.get(n3)
        if lv is None:
            if self.slots and not self.slots(n3):
                lv = False
            else:
                tz = self.tz if self.tz is not None else (2 if eu_cest(3 * n3) else 1)
                bits = eczas_frame_bits(self.n3_of(n3) if self.n3_of else n3, tz, self.ls, self.lss, self.tzc, self.sk)
                if self.bad:
                    bits = self.bad(list(bits), n3)
                lv = [1 - x for x in bits] + [0]
            if len(self._lv) > 64:
                self._lv.clear()
            self._lv[n3] = lv
        return lv

    def amp(self, elapsed):
        return 1.0

    def phase(self, elapsed):
        t = self.utc0 + elapsed
        n3 = math.floor(t / 3.0)
        x = t - 3.0 * n3
        lv = self.levels(n3)
        if not lv or x >= 1.92 + self.ramp:
            return 0.0
        k = int(x / 0.02)
        f = x - 0.02 * k
        cur = lv[k if k < 97 else 96]
        prev = lv[k - 1] if k > 0 else 0
        if f < self.ramp and prev != cur:
            return -self.dev * (prev + (cur - prev) * f / self.ramp)
        return -self.dev * cur


# ------------------------------------------------------------------------------------------------ audio
def audio(sig, seconds, fs=8000, tone=1000.0, level=8000.0, noise=0.0, seed=1, t0=0.0, phi0=0.3, fade=None):
    """16-bit samples of the receiver audio: level * amp(t) * cos(2 pi tone t + phase(t) + phi0) + noise (Gaussian,
    `noise` = its RMS in sample units). fade: function(elapsed) -> factor on the signal (not on the noise)."""
    rnd = random.Random(seed)
    out = []
    w = 2.0 * math.pi * tone
    for i in range(int(seconds * fs)):
        t = t0 + i / fs
        a = level * sig.amp(t) * (fade(t) if fade else 1.0)
        v = a * math.cos(w * t + sig.phase(t) + phi0)
        if noise:
            v += rnd.gauss(0.0, noise)
        v = int(round(v))
        out.append(32767 if v > 32767 else -32768 if v < -32768 else v)
    return out


def raw(samples):
    return struct.pack("<%dh" % len(samples), *samples)


def cn0_db(level, noise, fs=8000):
    """carrier to noise density of audio(): (level^2 / 2) / (noise^2 / (fs / 2))"""
    return 10.0 * math.log10(level * level / 2.0 / (noise * noise / (fs / 2.0))) if noise else 99.0
