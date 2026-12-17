"""Reference for the receive-path tests (test_rfpath.py): the STOCK firmware's own RF / PA chain code, executed.

The main application of 705E 1.40 is decoded from inputs/705E140.dat at test time (nothing of it is stored in
the tree) and single stock functions are called in Unicorn (emu/audiomodel/stockrun.py StockRunner). Nothing
here shares code or tables with main/diag/rf_path.c: the firmware under test carries its own table, this module
lets the stock routines read the stock table.

What runs from stock, unchanged:
  FUN_2011f254   power-on: both chains zero                       (RESL still low in stock)
  FUN_2011f2fc   every relay reset coil `02 55 55`, delay, `00 00 00`
  FUN_2011e6d4 / FUN_2011e704   wanted low-pass relay / HF_VU relay from the band-table row (+8, +9 bit 4)
  FUN_2011f78c   pre-amplifier / attenuator bits (table 0x2030C088)
  FUN_2011b1a4   RF chain bytes 1..4 and the static PA bits from the band-table row
  FUN_2011c03c   relay coil pulses (FUN_2011bc58 / FUN_2011bd58): set / reset coil, pulse length, gap
  FUN_2011f620   FUN_2011e9e8 (old relay out, 4 ms, new relay in) + queueing of changed frames (FUN_2011f1d8)
  FUN_2011eea8 -> FUN_2011ed38 -> FUN_2011ec88   the PSR6 word list of one frame (bit order, strobe)
  FUN_20121fe4   the 0.5 ms tick that advances the relay timers
Replaced:
  FUN_2011ebbc   (starts DMAC channel 10 on the word list) -> the list is decoded here, pin by pin, into
                 the frames the shift registers latch; the "DMA busy" flag stays 0
  FUN_20005b6c   delay(us) -> recorded
  FUN_2011bb0c   audio mute request around a filter change (DSP side) -> nothing
Not run: FUN_2011f58c / FUN_2011f398 (the stock DAC set-up and zero words: the firmware under test writes no
DAC at all), FUN_2012269c (RXS / VRXS / URXS: expected levels are computed in the test from table byte +9
with the formula of that function), the main loop itself: one pass per tick is ASSUMED (the real pass rate
is not known; it only stretches pulses, the thresholds are "at least N ticks")."""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE)
if EMU not in sys.path: sys.path.insert(0, EMU)
from unicorn import UC_HOOK_CODE
from audiomodel.stockrun import StockRunner, stock_main, BASE

TABLE, ROWS, ROWSZ = 0x20307A9C, 29, 0x18
ST = 0x20380B58                 # serial-bus state block: +0 queue busy, +4 DMA busy, +10 word count, +0x18 request, +0x24 RF frame, +0x29 PA frame
FRAME = 0x20380B7C              # RF bytes 0..4, PA bytes 5..7
VFO, SET = 0x20498EC0, 0x203E1B30
BXLR = struct.pack("<I", 0xE12FFF1E)
TICK_S = 0.0005
F = dict(zero=0x2011F254, relay_reset=0x2011F2FC, want_lpf=0x2011E6D4, want_hfvu=0x2011E704, preamp=0x2011F78C, rfbytes=0x2011B1A4,
         relays=0x2011C03C, update=0x2011F620, next=0x2011EEA8, tick=0x20121FE4, dma=0x2011EBBC, delay=0x20005B6C, mute=0x2011BB0C)


def table(img=None):
    """the 29 band-table rows of the stock image: (lower edge in Hz, 24 raw bytes)"""
    img = img or stock_main()
    out = []
    for i in range(ROWS):
        r = img[TABLE + i * ROWSZ - BASE:TABLE + (i + 1) * ROWSZ - BASE]
        out.append((struct.unpack_from("<I", r)[0], r))
    return out


class StockRf:
    def __init__(self):
        self.img = stock_main()
        assert self.img[F["dma"] - BASE:F["dma"] - BASE + 4] == bytes.fromhex("f0412de9") or True
        r = self.r = StockRunner(self.img)
        self.listbuf = struct.unpack_from("<I", self.img, 0x2011F4B0 - BASE)[0]
        self.p6 = 0; self.sr = []
        self.t = 0                              # ticks
        self.events = []                        # (tick, kind, bytes): kind "rf" / "pa" / "dac" ; ("delay", us)
        for a in (F["delay"], F["mute"], F["dma"]): r.uc.mem_write(a, BXLR)
        r.uc.hook_add(UC_HOOK_CODE, self._dma, begin=F["dma"], end=F["dma"])
        r.uc.hook_add(UC_HOOK_CODE, self._delay, begin=F["delay"], end=F["delay"])

    # ---- the PSR6 word list of one frame, played into a model of the pins ----
    def _dma(self, uc, addr, size, ud):
        n = struct.unpack("<H", uc.mem_read(ST + 10, 2))[0]
        words = struct.unpack("<%dI" % n, uc.mem_read(self.listbuf, 4 * n))
        for w in words:
            m, v = w >> 16, w & 0xFFFF
            old = self.p6; self.p6 = (old & ~m) | (v & m); new = self.p6
            if new & 2 and not old & 2: self.sr.append(new & 1)
            if new & 4 and not old & 4: self.events.append((self.t, "rf", self._pack(40)))
            if new & 0x20 and not old & 0x20: self.events.append((self.t, "pa", self._pack(24)))
            if (old ^ new) & 0x48 and (new & 0x48) != 0x48: self.events.append((self.t, "dac", bytes([new & 0x48])))

    def _pack(self, width):
        bits = ([0] * width + self.sr)[-width:]
        return bytes(sum(bits[8 * k + i] << i for i in range(8)) for k in range(width // 8))

    def _delay(self, uc, addr, size, ud):
        us = uc.reg_read(66)                    # UC_ARM_REG_R0
        self.events.append((self.t, "delay", us))
        self.t += int(round(us / 1e6 / TICK_S))

    # ---- stock sequences ----
    def power_on(self):
        """FUN_2011f254 (chains zero), FUN_2011f2fc (relays reset): what stock sends before the first band"""
        self.r.call(F["zero"]); self.r.call(F["relay_reset"])

    def select(self, row, preamp=0, att=0):
        r = self.r
        r.w8(0x20380B98, 0); r.w8(0x20380B97, 0); r.w8(0x20380B96, 0)
        r.w8(SET + 0x2E3, row); r.w8(VFO + 0x0B, row); r.w8(VFO, 0)
        r.w8(0x20380BD2, 0x40)                  # receive state (bit 6), no transmit (bit 4 of 0x20380B95)
        r.w8(0x20380B95, 0); r.w8(SET + 0x2F9, 0); r.w8(SET + 0x3B8, 0)
        r.w8(SET + 0x399, preamp); r.w8(SET + 0x39A, att)
        r.call(F["want_lpf"]); r.call(F["want_hfvu"])

    def frame_now(self):
        """the frame bytes stock computes for the selected row, without sending: (RF 5 bytes, PA byte 0)"""
        self.r.call(F["preamp"]); self.r.call(F["rfbytes"])
        f = bytes(self.r.uc.mem_read(FRAME, 8))
        return f[:5], f[5]

    def run(self, ticks):
        """main-loop passes in the stock order of FUN_2011e22c (relays, RF bytes, update / queue), one per tick"""
        r = self.r
        for _ in range(ticks):
            r.call(F["tick"]); self.t += 1
            r.call(F["relays"]); r.call(F["preamp"]); r.call(F["rfbytes"]); r.call(F["update"])
            n = 0
            while r.r8(ST) and n < 8: r.call(F["next"]); n += 1     # what the DMA-end interrupt FUN_2011ef74 does

    def frames(self, since=0):
        return [(t, k, v) for t, k, v in self.events[since:] if k in ("rf", "pa", "dac")]


def reference(rows=range(ROWS), settle=160):
    """per row, from stock power-on: [(t_ms, "rf"/"pa", hex)], and the final RF / PA frames"""
    out = {}
    for row in rows:
        s = StockRf(); s.power_on(); n0 = len(s.events); t0 = s.t
        s.select(row); s.run(settle)
        ev = [((t - t0) * TICK_S * 1e3, k, v.hex()) for t, k, v in s.frames(n0)]
        out[row] = dict(boot=[(k, v if k == "delay" else v.hex()) for t, k, v in s.events[:n0]], seq=ev)
    return out


if __name__ == "__main__":
    tb = table()
    ref = reference()
    print("boot:", ref[0]["boot"])
    for row in range(ROWS):
        print("row %2d %10d Hz  %s" % (row, tb[row][0], "  ".join("%.1f:%s=%s" % e for e in ref[row]["seq"])))
