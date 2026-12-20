#!/usr/bin/env python3
"""Fixture of the GNSS suite fw-gnss and the GPS screen goldens (20261220): emu/fw/fixtures/gnss_multi.nmea, NMEA 0183 4.10 / 4.11 as a
multi-constellation receiver sends it, one block of sentences per second (a blank line between the seconds).

    scripts/dk.sh gnssgen python3 emu/fw/gnssgen.py

NOT a recording of the IC-705's GSU-141A (IC181, SM p78): no such recording exists in this project. The file follows the sentence formats
of the NMEA standard as receivers with GPS + GLONASS + Galileo + BeiDou + QZSS print them, so the firmware's parser (main/diag/m_gps_nmea.c)
meets what a real one sends: talker GN for RMC / GGA / VTG / ZDA, one GNGSA per system with the 4.10 system id (1 GPS, 2 GLONASS,
3 Galileo, 4 BeiDou, 5 QZSS), multi-sentence GSV per talker (GP with an SBAS satellite 46, GL, GA, GB, GQ with the 4.11 QZSS numbers 1..10),
GSV satellites without elevation / azimuth / SNR, the trailing 4.10 signal id on GA / GB GSV.
Seconds (UTC 2026-12-20 10:15:00 + n):
  0 .. 3   searching: RMC V, GGA quality 0, GSA mode 1, satellites in view without SNR
  4 ..     3D fix at 51.1079 N 17.0385 E (Wroclaw, JO81mc), 3 m/s course 75.3 deg, altitude 121.4 m; the same satellites and SNRs every second
  9, 21    a sentence with a wrong checksum (an RMC: refused, nothing changes)
  13       the GLGSV cycle loses its message 2 (the previous GLONASS list stays)
  60 seconds in all; the emulator's GPS model (emu/diag/models/gps.py replay) plays block n in the n-th second after the start command (@GSP) and starts again after the last."""
import os

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "fixtures", "gnss_multi.nmea")
LAT, LON, ALT, SOG_MS, COG = 51.1079, 17.0385, 121.4, 3.0, 75.3
FIX_FROM, SECONDS = 4, 60
# (prn, elevation, azimuth, snr, used) per talker
SATS = {
    "GP": [(5, 62, 132, 45, 1), (12, 41, 287, 41, 1), (13, 17, 48, 33, 1), (15, 28, 205, 38, 1), (18, 73, 71, 47, 1), (20, 9, 336, 24, 0),
           (24, 35, 101, 39, 1), (25, 55, 245, 44, 1), (29, 4, 168, 0, 0), (46, 30, 191, 36, 0)],
    "GL": [(65, 22, 314, 35, 1), (66, 58, 18, 42, 1), (72, 13, 260, 29, 0), (73, 47, 155, 40, 1), (74, 66, 83, 43, 1), (80, 8, 22, 0, 0), (81, 31, 210, 37, 1)],
    "GA": [(2, 44, 58, 40, 1), (8, 70, 268, 46, 1), (11, 19, 122, 31, 0), (25, 36, 330, 38, 1), (30, 6, 195, 0, 0)],
    "GB": [(7, 25, 99, 33, 1), (10, 52, 300, 41, 1), (21, 63, 160, 44, 1), (27, 14, 230, 28, 0), (33, 39, 15, 37, 1), (40, 3, 282, 0, 0)],
    "GQ": [(2, 12, 140, 30, 0), (3, 48, 172, 39, 1)],
}
SYSID = {"GP": 1, "GL": 2, "GA": 3, "GB": 4, "GQ": 5}


def nmea(body):
    cs = 0
    for c in body.encode():
        cs ^= c
    return "$%s*%02X" % (body, cs)


def coord(v, lat):
    a = abs(v); d = int(a); m = (a - d) * 60.0
    return ("%02d%08.5f" if lat else "%03d%08.5f") % (d, m), ("N" if v >= 0 else "S") if lat else ("E" if v >= 0 else "W")


def second(n):
    h, mi, s = 10, 15 + n // 60, n % 60
    hms = "%02d%02d%02d.00" % (h, mi, s); dmy = "201226"
    fix = n >= FIX_FROM
    la, hla = coord(LAT, True); lo, hlo = coord(LON, False)
    used = sum(1 for t in SATS for x in SATS[t] if x[4]) if fix else 0
    out = []
    if fix:
        kn = SOG_MS * 3.6 / 1.852
        rmc = "GNRMC,%s,A,%s,%s,%s,%s,%.3f,%.2f,%s,,,A,V" % (hms, la, hla, lo, hlo, kn, COG, dmy)
        out.append(nmea(rmc) if n not in (9, 21) else nmea(rmc)[:-2] + "00")         # (9, 21: a wrong checksum)
        out.append(nmea("GNGGA,%s,%s,%s,%s,%s,1,%02d,0.82,%.1f,M,39.6,M,," % (hms, la, hla, lo, hlo, min(used, 12), ALT)))
        for t in ("GP", "GL", "GA", "GB", "GQ"):
            prns = [x[0] for x in SATS[t] if x[4]][:12]
            out.append(nmea("GNGSA,A,3,%s,1.41,0.82,1.15,%d" % (",".join(["%02d" % p for p in prns] + [""] * (12 - len(prns))), SYSID[t])))
    else:
        out.append(nmea("GNRMC,%s,V,,,,,,,%s,,,N,V" % (hms, dmy)))
        out.append(nmea("GNGGA,%s,,,,,0,00,99.99,,,,,," % hms))
        for t in ("GP", "GL", "GA", "GB", "GQ"):
            out.append(nmea("GNGSA,A,1,,,,,,,,,,,,,99.99,99.99,99.99,%d" % SYSID[t]))
    for t in ("GP", "GL", "GA", "GB", "GQ"):
        sats = SATS[t]; msgs = (len(sats) + 3) // 4
        for m in range(msgs):
            if t == "GL" and n == 13 and m == 1: continue                          # (13: the GLGSV message 2 lost)
            b = "%sGSV,%d,%d,%02d" % (t, msgs, m + 1, len(sats))
            for prn, el, az, snr, u in sats[4 * m:4 * m + 4]:
                if not fix and prn % 3 == 0: b += ",%02d,,," % prn                 # (searching: some without a position)
                else: b += ",%02d,%02d,%03d,%s" % (prn, el, az, "%02d" % snr if fix and snr else "")
            if t in ("GA", "GB"): b += ",1"                                        # (4.10 signal id)
            out.append(nmea(b))
    if fix: out.append(nmea("GNVTG,%.2f,T,,M,%.3f,N,%.3f,K,A" % (COG, SOG_MS * 3.6 / 1.852, SOG_MS * 3.6)))
    else: out.append(nmea("GNVTG,,T,,M,,N,,K,N"))
    out.append(nmea("GNZDA,%s,20,12,2026,00,00" % hms))
    return out


if __name__ == "__main__":
    with open(OUT, "w") as f:
        f.write("\n\n".join("\n".join(second(n)) for n in range(SECONDS)) + "\n")
    print("written %s: %d seconds" % (OUT, SECONDS))
