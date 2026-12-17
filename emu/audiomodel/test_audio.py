#!/usr/bin/env python3
"""Emulation tests of the audio / rx probes (main/probes/audio_capture, audio_tone, rx_tune) and of the
models they run against. Each probe runs as on the radio (SVC image, console `go`), against register
models that the STOCK firmware's own drivers are run against first (stockrun.py), so every register
value a probe writes is compared with what the stock code writes into the same model.
Run in the tools container: python3 emu/audiomodel/test_audio.py   (needs build/svc.* and the probes)"""
import math, os, struct, sys, time, traceback
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, os.path.dirname(HERE))
from audiomodel import hw, ifdsp
from audiomodel.stockrun import StockRunner
from audiomodel.rig import Rig, ALLOW_AUDIO, ALLOW_LINK

PR_E_ARG, PR_E_NOCONF, PR_E_HW = 0xBAD00002, 0xBAD00003, 0xBAD00004
ROOT = os.path.dirname(os.path.dirname(HERE))
TRACE = os.path.join(ROOT, "docs", "evidence", "stock_rspi3_trace_705E140.txt")


def stock_trace():
    """the command words of the stock firmware's boot, in order, from the QEMU trace excerpt (provenance in the file)"""
    return [int(l.split("RSPI3 tx=")[1][:8], 16) for l in open(TRACE) if not l.startswith("#") and "RSPI3 tx=" in l]
results = []


def test(fn):
    t = time.time()
    try:
        d = fn(); ok = True
    except Exception as e:
        d = "%s: %s" % (type(e).__name__, e); ok = False
        if os.environ.get("TB"): traceback.print_exc()
    results.append(ok)
    print("%s %s (%.0f s)%s" % ("PASS" if ok else "FAIL", fn.__name__, time.time() - t, (" - " + str(d)) if d else ""), flush=True)


def need(c, msg):
    if not c: raise AssertionError(msg)


def tone_hz(samples, fs):
    """frequency of the strongest component by zero crossings + amplitude"""
    zc = sum(1 for a, b in zip(samples, samples[1:]) if (a < 0) != (b < 0))
    return zc * fs / (2.0 * len(samples)), max(abs(s) for s in samples)


def s16(w): return struct.unpack("<h", struct.pack("<H", (w >> 16) & 0xFFFF))[0]


# ---------------------------------------------------------------- stock reference
STOCK = {}


def stock_audio_reference():
    r = StockRunner(); r.side.start()
    src = ifdsp.IfDsp(r.clock); r.side.rx_source = ifdsp.tone_source(src)
    r.call(0x200ff40c)                                   # FUN_200ff40c: buffers, pins, DMA set-up, start
    need(r.r8(0x20380874) == 1, "stock audio start did not set its running flag")
    STOCK["audio"] = list(r.log); STOCK["audio_io"] = list(r.iolog)
    w = {}
    for k, a, v in r.log: w.setdefault((k, a), []).append(v)
    need(w[("ssif0", 0x00)] == [0x002B0030, 0x3C2B0033] and w[("ssif0", 0x10)] == [0xC3, 0xCC], "SSIF0 values changed: %s" % w[("ssif0", 0)])
    need(w[("ssif3", 0x00)][-1] == 0x0C2B0031 and w[("ssif5", 0x10)][-1] == 0xC4, "SSIF3/5 values")
    need(w[("dmac", 0xE82000EC)] == [0x61122263] and w[("dmac", 0xE820012C)] == [0x6122226C], "DMA CHCFG")
    # the stock pumps against the DMA model, called every 250 us as the stock tick does (0.75 ms per half buffer)
    got = []
    for i in range(120):
        r.clock.advance(0.00025)
        r.call(0x200ffd54)                               # FUN_200ffd54 (polled from the 250 us tick in stock)
        r.call(0x200ffe2c)                               # FUN_200ffe2c: transmit pump (nothing playing: silence)
        widx = r.r8(0x204014a2 + 0x240)
        got = [struct.unpack("<36h", r.uc.mem_read(0x204014a2 + 0x48 * k, 72)) for k in range(8)]
    flat = [s for blk in got for s in blk]
    f, peak = tone_hz(flat[36:], 48000)
    err = [e for e in r.dmac.errors if e.startswith(("ch3", "ch4"))]      # channels 8 / 12 are not pumped in this test
    need(not err, "DMA model: %s" % err[:2])
    need(900 < f < 1100 and 8000 < peak <= 8192, "stock pump saw %.0f Hz peak %d (model feeds 1 kHz, 0.25 FS)" % (f, peak))
    # the stock transmit pump keeps both slots silent while nothing plays
    need(len(r.side.tx_words) > 100 and all(l == 0 and rr == 0 for _, l, rr in r.side.tx_words), "stock TX stream not silent")
    # how stock starts the DMA channels (FUN_200ff160): SETEN order, and the slot its first transmit word lands in
    STOCK["seten"] = [a for k, a, v in STOCK["audio"] if k == "dmac" and (a & 0x3F) == 0x28 and v == 1]
    # (the review asked for "transmit first, as stock"; executed, stock enables ch 3 (SSIF0 RX) first, then ch 4 (TX), ch 8, ch 12)
    need(STOCK["seten"] == [0xE82000E8, 0xE8200128, 0xE8200428, 0xE8200528], "stock SETEN order changed: %s" % [hex(a) for a in STOCK["seten"]])
    need(r.side.tx_slots[0][0] % 2 == 0, "in this model the stock driver's first transmit word does not land in a LEFT slot (slot %d)" % r.side.tx_slots[0][0])
    r.call(0x200ff430)                                   # FUN_200ff430 stop
    need(r.ssif[0].cr == 0x022B0030, "stock stop value")
    return "%d register writes; stock pump decodes the model's 1 kHz tone; stock TX slots silent; stock SETEN order ch3 (RX0), ch4 (TX0), ch8, ch12; its first transmit word goes out LEFT" % len(r.log)


def stock_link_reference():
    r = StockRunner()
    dsp = ifdsp.IfDsp(r.clock); log = []
    sp = ifdsp.Rspi(0xE800E000, dsp, r.clock, log)
    r.models.append((0xE800E000, 0x100, sp.read, sp.write))
    r.ports.pin_in[(7, 6)] = dsp.hsk0
    r.call(0x20119304)                                   # FUN_20119304
    STOCK["link_init"] = list(log); STOCK["link_io"] = list(r.iolog)
    dsp.booted = True
    seen = [0]
    def pump():
        if sp.spri_events != seen[0]:
            seen[0] = sp.spri_events; r.call(0x2011913c, chunk=200000); return True     # SPRI3 handler
        if r.r8(0x20380b26) in (1, 3, 5):
            r.clock.advance(30e-6); r.call(0x20118e68, chunk=200000); return True       # TGI4D / HSK0 handler
        return False
    def drain():
        for _ in range(2000):
            if not pump() and r.r8(0x20380b58) == 0: return
        raise AssertionError("stock link did not go idle")
    n0 = len(log)
    r.call(0x20118d80, 0x13011454); drain()
    STOCK["link_word"] = log[n0:]
    r.w8(0x204987b4, 1); r.call(0x20119484); drain()
    need([m for _, m, _ in dsp.frames] == [0x13011454, 0x80000000, 0xFFFFFFFF], "stock frames %s" % dsp.frames)
    buf = 0x20900000
    r.call(0x201195b0, 0, 0, buf, between=pump, chunk=300)
    need(bytes(r.uc.mem_read(buf, 4)) == b"3.06", "stock identity decode: %r" % bytes(r.uc.mem_read(buf, 6)))
    need(not dsp.errors, "model protocol errors with the stock driver: %s" % dsp.errors)
    return "stock driver: word, poll + reply, identity '3.06' against the IF-DSP model, no protocol error"


# ---------------------------------------------------------------- probes
def wav_of(rig, base):
    hdr = rig.m.mem(base, 44)
    need(hdr[:4] == b"RIFF" and hdr[8:16] == b"WAVEfmt " and hdr[36:40] == b"data", "no WAV header")
    ch, fs, bits = struct.unpack_from("<H", hdr, 22)[0], struct.unpack_from("<I", hdr, 24)[0], struct.unpack_from("<H", hdr, 34)[0]
    n = struct.unpack_from("<I", hdr, 40)[0]
    need((ch, fs, bits) == (2, 48000, 16) and struct.unpack_from("<I", hdr, 4)[0] == n + 36, "WAV format fields")
    d = struct.unpack("<%dh" % (n // 2), rig.m.mem(base + 44, n))
    return d[0::2], d[1::2]


def released(rig):
    need(rig.port("PMC", 2) & 0x0F40 == 0 and rig.port("PIPC", 2) & 0x0F40 == 0, "port 2 pins not back in port mode")
    need(rig.port("PM", 2) & 0x0800, "P2_11 still an output")
    need(rig.port("PMC", 7) & 0x0400 == 0, "P7_10 not released")
    need(rig.m._get(0xFCFE0440) & 0x25 == 0x25, "SSIF clocks left running")
    need(all(not (c["stat"] & 1) for c in rig.dmac.ch), "a DMA channel is still enabled")
    need(all(not (s.cr & 3) for s in rig.ssif.values()), "an SSIF is still enabled")


def versus_stock(rig, what):
    """every SSIF / SCUX / DMA-configuration value the probe wrote must be a value the stock driver
    writes to the same register, except the documented differences"""
    stock = {}
    for k, a, v in STOCK["audio"]: stock.setdefault((k, a), set()).add(v)
    stock[("ssif0", 0x00)] |= {0x0C2B0031, 0x022B0030}; stock[("ssif0", 0x10)] |= {0xC4, 0xC0}      # SSIF0 receive-only = stock SSIF3/5 values; stop values
    for i in (3, 5): stock[("ssif%d" % i, 0x00)].add(0x022B0030); stock[("ssif%d" % i, 0x10)].add(0xC0)
    diffs = []
    for k, a, v in rig.log:
        if k == "rspi": continue
        if k == "dmac":
            off = a & 0x3F
            if 0xFCFE1000 <= a < 0xFCFE1020 or off in (0x00, 0x04, 0x08, 0x0C, 0x10, 0x14, 0x30, 0x34): continue   # addresses / counts / DMARS
            if off == 0x2C:
                if (v | 0x60000000) not in stock.get((k, a), ()): diffs.append("CHCFG %08x=%08x" % (a, v))
                if v & 0x60000000: diffs.append("CHCFG %08x has REN/RSW" % a)
                continue
            if off == 0x28 and v in (1, 2, 8, 0x60): continue
        if v not in stock.get((k, a), ()): diffs.append("%s %x=%x" % (k, a, v))
    need(not diffs, "%s: values the stock driver never writes: %s" % (what, diffs[:6]))


def probe_no_dsp():
    rig = Rig(dsp_running=False)
    rc, out = rig.go("audio_capture", 0)
    need(rc == 0 and "not running" in out, "mode 0 without clocks: %s %s" % (rc, out[-300:]))
    for name, a0 in (("audio_capture", 1), ("audio_tone", 1), ("rx_tune", 1)):
        rc, out = rig.go(name, a0, 0, 0x11)              # options bit 4: do not offer the boot
        need(rc == PR_E_HW, "%s must fail cleanly without clocks, got %s" % (name, rc))
        need(not rig.log, "%s wrote to a peripheral although the DSP is not running: %s" % (name, rig.log[:3]))
        need(not rig.violations(), "%s: %s" % (name, rig.violations()[:2]))
    for name in ("audio_capture", "audio_tone", "rx_tune"):       # S2: no watchdog (options bit 0) -> the boot is not even offered
        rc, out = rig.go(name, 1, 0, 1, 0)
        need(rc == PR_E_ARG and "Type PWRS" not in out and "without the watchdog" in out and not rig.log and not rig.violations(),
             "%s without watchdog and without DSP: rc %s %s %s" % (name, rc, rig.log[:2], rig.violations()[:2]))
    wr = sorted(set(a for a, s, v in rig.io_since()))
    need(set(wr) <= {0xFCFE7008, 0xFCFE3028},                 # PIBC2; P10 = the SVC's own LED pin (pr_poll)
         "port registers written without a DSP: %s" % [hex(a) for a in wr])
    return "all three probes end with PR_E_HW (never-boot option) / bad00002 (no watchdog: boot refused), only PIBC2 (input buffers) was touched"


def probe_capture():
    rig = Rig(); rig.warp_us = 100
    info = []
    for mode, src in ((1, 0), (2, 3), (3, 5)):
        rig.side.rx_source = (lambda ch, n0, n, want=src: [((int(0.25 * 0x7FFFFF * math.sin(2 * math.pi * (1000 + 100 * want) * i / 48000)) << 8) & 0xFFFFFFFF if ch == want else 0,
                                                             0x12340000 if ch == want else 0) for i in range(n0, n0 + n)])
        rc, out = rig.go("audio_capture", mode, 0, 1, 200)
        need(rc == 0, "mode %d rc %s: %s" % (mode, rc, out[-400:]))
        l, r = wav_of(rig, 0x20200000)
        f, peak = tone_hz(l, 48000)
        need(len(l) == 9600 and abs(f - (1000 + 100 * src)) < 15 and 8100 < peak <= 8192, "mode %d: %d frames %.0f Hz peak %d" % (mode, len(l), f, peak))
        need(set(r) == {0x1234}, "right slot mixed up with left")
        need(not rig.violations() and not rig.dmac.errors, "violations %s %s" % (rig.violations()[:2], rig.dmac.errors[:2]))
        need(not any(k == "rspi" for k, a, v in rig.log) and not rig.side.tx_words, "capture touched the command link or sent audio")
        versus_stock(rig, "capture mode %d" % mode); released(rig)
        info.append("SSIF%d %.0f Hz" % (src, f))
    rc, out = rig.go("audio_capture", 1, 0, 1, 99)
    need(rc == PR_E_ARG, "capture time out of range accepted")
    return ", ".join(info) + "; WAV valid; all values are stock values; pins released"


def model_tx_alignment():
    """the model itself: a DMA channel enabled in the LEFT half of a frame puts its first word into the RIGHT slot"""
    res = []
    for half in (0, 1):
        ck = hw.Clock(); side = hw.AudioSide(ck); side.start()
        s0 = hw.Ssif(0, side); d = hw.Dmac({0: s0}, type("M", (), {"read": lambda self, a, n: struct.pack("<8I", 0x11110000, 0, 0x22220000, 0, 0x33330000, 0, 0x44440000, 0)[a:a + n], "write": lambda self, a, b: None})())
        s0.write(s0.base + 0x10, 4, 0xCC); s0.write(s0.base, 4, 0x3C2B0033)
        ck.advance(10.25 / 48000 + half * 0.5 / 48000)              # a quarter into the LEFT (0) / RIGHT (1) half of frame 10
        d.write(0xFCFE1008, 4, 0xE1); d.write(0xE8200108, 4, 32); d.write(0xE820012C, 4, 0x0122226C); d.write(0xE8200128, 4, 1)
        ck.advance(0.001); d.read(0xE8200124, 4)
        res.append(side.tx_words[:2])
    need(res[1][0][1] == 0x11110000 and res[1][0][2] == 0 and res[0][0][2] == 0x11110000,
         "model: enabled in the LEFT half the tone must show up in the RIGHT slot, in the RIGHT half in the LEFT slot: %s" % res)
    return res


def probe_tone():
    model_tx_alignment()
    rig = Rig(); rig.warp_us = 150
    rc, out = rig.go("audio_tone", 1, 0, 1, 5000)
    need(rc == PR_E_ARG and not rig.log, "level above the limit was not refused")
    rc, out = rig.go("audio_tone", 0)
    need(rc == 0 and not rig.side.tx_words and not rig.log, "mode 0 drove something")
    rc, out = rig.go("audio_tone", 1, 0, 1, 0)
    need(rc == 0, "rc %s: %s" % (rc, out[-400:]))
    tx = list(rig.side.tx_words)
    need(len(tx) >= 2100 * 48 - 2, "only %d frames sent" % len(tx))
    need(all(r == 0 for _, _, r in tx), "RIGHT SLOT (transmit modulator feed) NOT ZERO ON THE WIRE")
    need(rig.side.tx_slots[0][0] % 2 == 0, "first transmit word went out in a RIGHT slot (wire slot %d)" % rig.side.tx_slots[0][0])
    seten = [a for k, a, v in rig.log if k == "dmac" and (a & 0x3F) == 0x28 and v == 1]
    need(seten == [0xE82000E8, 0xE8200128] == STOCK["seten"][:2], "DMA channels not enabled in the stock order RX0, TX0 (FUN_200ff160): %s" % [hex(a) for a in seten])
    # the same at other instants of the frame clock: the alignment must not depend on when the probe is started
    for k, shift_us in enumerate((3.1, 7.7, 11.9, 16.3)):
        r3 = Rig(); r3.warp_us = 150; r3.m.cycles += int(384 * shift_us)
        rc3, out3 = r3.go("audio_tone", 1, 0, 1, 0)
        tx3 = r3.side.tx_words
        need(rc3 == 0 and r3.side.tx_slots[0][0] % 2 == 0 and all(r == 0 for _, _, r in tx3) and max(abs(s16(l)) for _, l, _ in tx3) >= 300,
             "start shifted by %.1f us: rc %s, first wire slot %d, right slot %s" % (shift_us, rc3, r3.side.tx_slots[0][0], "ZERO" if all(r == 0 for _, _, r in tx3) else "NOT ZERO"))
    need(all((l & 0xFFFF) == 0 for _, l, _ in tx), "low half of the left words used")
    f0 = tx[0][0]
    need(all(l == 0 for n, l, _ in tx if (n - f0) % 6), "samples outside the 8 kHz grid (zero stuffing broken)")
    s8 = [s16(l) for n, l, _ in tx if (n - f0) % 6 == 0]
    f, peak = tone_hz(s8[800:15200], 8000)
    need(abs(f - 1000) < 10 and 300 <= peak <= 328, "tone %.0f Hz peak %d (asked 1 kHz, 328)" % (f, peak))
    need(max(abs(s) for s in s8[:40]) < 20 and max(abs(s) for s in s8[16000:]) == 0, "no fade-in / tail not silent")
    need(not rig.violations() and not rig.dmac.errors, "violations %s %s" % (rig.violations()[:2], rig.dmac.errors[:2]))
    need(not any(k == "rspi" for k, a, v in rig.log), "tone probe used the command link")
    versus_stock(rig, "tone"); released(rig)
    rc, out = rig.go("audio_tone", 2, 0, 1, 4096)
    s8 = [s16(l) for n, l, _ in rig.side.tx_words[len(tx):]][0::6]
    f2, peak2 = tone_hz(s8[800:15200], 8000)
    need(rc == 0 and abs(f2 - 400) < 10 and peak2 <= 4096, "mode 2: rc %s %.0f Hz peak %d" % (rc, f2, peak2))
    rig2 = Rig(allow=ALLOW_AUDIO + ALLOW_LINK); rig2.warp_us = 150; rig2.dsp.forbid = FORBID
    rc, out = rig2.go("audio_tone", 3, 0, 1 | (0x20 << 8), 0)
    w = [x for _, x in rig2.dsp.words]
    need(rc == 0 and 0x50000020 in w and 0x01841E50 in w and rig2.dsp.p[0x01] == 0x01841651 and rig2.dsp.p[0x50] == 0x50000000, "mode 3 rc %s words %d" % (rc, len(w)))
    need(not rig2.dsp.errors and not rig2.violations() and all(r == 0 for _, _, r in rig2.side.tx_words) and len(rig2.side.tx_words) > 100000, "mode 3: %s %s" % (rig2.dsp.errors[:2], rig2.violations()[:2]))
    released(rig2)
    return "1 kHz peak %d and 400 Hz peak %d on the 8 kHz grid of the LEFT wire slot, RIGHT wire slot zero in all %d frames, also at 4 other start instants; DMA SETEN in the stock order" % (peak, peak2, len(rig.side.tx_words))


FORBID = [(0x00, 0x00818018, "TX / keying bits of word 00"), (0x58, 0x00FFFFFF, "TX audio level"), (0x59, 0x00FFFFFF, "TX monitor level")]


def expected_from_trace(af):
    """what rx_tune must put on the wire for USB on 14.100 MHz, derived from the stock trace FILE:
    the default block (27 words from 00000000), then every later word in the stock order, except
      - the six identity requests E000000x (the probe asks once, before the block),
      - 12000000, 30000500, 3100CB33, 30000502: not receive words, refused by the probe's guard (RX_CONTROL.md 4.3),
      - 44320000 -> 44000000: no power-on beep; therefore no beep-off word 44000000 at the very end either,
      - 50808033 / 52808033 -> 500000vv / 520000vv: beep and side-tone level 0, the probe's own (capped) volume"""
    tr = stock_trace()
    i0 = tr.index(0x00000000)
    need(tr[:i0] == [0x02000030, 0x02000090, 0x020000A0], "trace does not start with the three boot-select words: %s" % ["%08x" % w for w in tr[:i0]])
    block, rest = tr[i0:i0 + 27], tr[i0 + 27:]
    need([w >> 24 for w in block] == [0x00, 0x01, 0x02, 0x11, 0x13, 0x20, 0x22, 0x23, 0x24, 0x25, 0x27, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46,
                                       0x50, 0x51, 0x52, 0x57, 0x58, 0x59, 0x61, 0x62, 0x71], "default block of the trace is not the 27 opcodes")
    dropped = [w for w in rest if w >> 24 in (0xE0, 0x12, 0x30, 0x31)]
    need(sorted(dropped) == sorted([0xE0000000 + i for i in range(6)] + [0x12000000, 0x30000500, 0x3100CB33, 0x30000502]), "unexpected words in the trace: %s" % ["%08x" % w for w in dropped])
    rest = [w for w in rest if w not in dropped]
    need(rest[-1] == 0x44000000 and 0x44320000 in rest, "beep words of the trace")
    sub = {0x44320000: 0x44000000, 0x50808033: 0x50000000 | af, 0x52808033: 0x52000000 | af}
    return block + [sub.get(w, w) for w in rest[:-1]], len(tr)


def probe_rx_tune():
    rig = Rig(allow=ALLOW_AUDIO + ALLOW_LINK); rig.warp_us = 100; rig.idle_warp_us = 150
    rig.idle_when = lambda: len(rig.dsp.words) > 45         # only once the probe sits in its once-per-second loop
    rig.dsp.forbid = FORBID
    rc, out = rig.go("rx_tune", 0, 0, 1, 7074000)
    need(rc == 0 and not rig.dsp.frames and "13011454" in out and "REFUSED" not in out, "dry run: %s" % out[-300:])
    for bad in ((1, 25000000), (1, 29999), (5, 7074000)):
        rc, out = rig.go("rx_tune", bad[0], 0, 1, bad[1])
        need(rc == PR_E_ARG and not rig.dsp.frames, "accepted %s" % (bad,))
    rc, out = rig.go("rx_tune", 1, 0, 1 | (0x41 << 8), 7074000)
    need(rc == PR_E_ARG and not rig.dsp.frames, "volume above the cap accepted")
    # USB on 7.073 MHz: the model has a carrier on 7.074 MHz -> 1 kHz in DCX_REC; then `u` (+1 kHz) -> silence
    seen = []
    def after_two(buf):
        return buf.count(b"DCX_REC L rms") >= 2
    def after_n(k):
        return lambda buf: buf.count(b"DCX_REC L rms") >= k
    # (1) the word sequence against the stock trace file: same settings as the trace (USB, 14.100 MHz)
    rc, out = rig.go("rx_tune", 1, 6, 1 | (0x10 << 8), 14100000, keys=(after_n(1), b"q"))
    need(rc == 0, "rc %s: %s" % (rc, out[-500:]))
    w0 = [w for _, w in rig.dsp.words]
    want, n_trace = expected_from_trace(0x10)
    need(w0[0] == 0xE0000000, "first word is not the identity request")
    got = w0[1:1 + len(want)]
    need(got == want, "rx_tune words differ from the stock trace file: first difference at %d: probe %s, trace %s" % (
        next((i for i, (x, y) in enumerate(zip(got, want)) if x != y), min(len(got), len(want))),
        ["%08x" % x for x in got[:60]][next((i for i, (x, y) in enumerate(zip(got, want)) if x != y), 0):][:3],
        ["%08x" % x for x in want][next((i for i, (x, y) in enumerate(zip(got, want)) if x != y), 0):][:3]))
    need(0x00400106 not in w0, "00400106 (not a stock word) was sent")
    n0 = len(rig.dsp.words)
    # (2) mute / unmute / retune: after an unmute the hold pulse of a retune must leave the AF gate OPEN
    keys = [(after_n(1), b"m"), (after_n(2), b"m"), (after_n(3), b"u"), (after_n(4), b"q")]
    rig.idle_when = lambda: len(rig.dsp.words) > n0 + 45
    rc, out = rig.go("rx_tune", 1, 8, 1, 7073000, keys=keys)
    wm = [w for _, w in rig.dsp.words[n0:]]
    need(rc == 0 and 0x01841E51 in wm and wm[wm.index(0x01841E51):wm.index(0x01841E51) + 3] == [0x01841E51, 0x13011454, 0x01841E50],
         "retune after unmute must pulse the hold bit around the OPEN gate word: %s" % ["%08x" % w for w in wm[-14:]])
    n0 = len(rig.dsp.words)
    rig.idle_when = lambda: len(rig.dsp.words) > n0 + 45
    rc, out = rig.go("rx_tune", 1, 6, 1, 7073000, keys=(after_two, b"u"))
    need(rc == 0, "rc %s: %s" % (rc, out[-500:]))
    words = [w for _, w in rig.dsp.words[n0:]]
    need(words[1:28] == want[:27], "default block differs from the stock trace")
    need(0x13011450 - 6 in words or 0x1301144A in words, "frequency word for 7.073 MHz missing")       # 70730 = 0x1144A
    need(rig.dsp.p[0x13] == 0x13011454, "after `u` the frequency word is %08x" % rig.dsp.p[0x13])
    need(0x22000013 in words and 0x2082986C in words and 0x01841E50 in words, "operate block incomplete")
    need(not rig.dsp.errors and not rig.dsp.tx_seen, "protocol errors / forbidden bits: %s" % rig.dsp.errors[:3])
    need(all(not (w & 0x00800000) for w in words if w >> 24 == 0), "TX BIT OF WORD 00 SET")
    need(rig.dsp.p[0x01] == 0x01841651 and rig.dsp.p[0x50] == 0x50000000, "not muted on exit: %08x %08x" % (rig.dsp.p[0x01], rig.dsp.p[0x50]))
    lines = [l for l in out.splitlines() if "DCX_REC L rms" in l]
    rms = [int(l.split("DCX_REC L rms ")[1].split()[0]) for l in lines]
    need(len(lines) >= 3 and "~1000 Hz" in lines[0] and rms[0] > 5000 and rms[-1] == 0, "level lines: first %r last %r" % (lines[:1], lines[-1:]))
    need(not rig.violations() and not rig.side.tx_words, "violations %s" % rig.violations()[:2])
    # link registers: identical to the stock set-up except the interrupt enables
    mine = [(o, v) for k, o, v in rig.log if k == "rspi" and o != 4][:len(STOCK["link_init"])]   # (rig.log is cleared by every go)
    need(mine == [(o, v) for k, o, v in STOCK["link_init"]], "RSPI3 set-up differs from stock FUN_20119304")
    need(rig.port("PMC", 3) & 0xF == 0 and rig.m._get(0xFCFE043C) & 0x10, "RSPI3 not released")
    released(rig)
    # wire format of one word: same bytes as the stock driver, SPCR 0x48 instead of 0xE8
    return "%d words; whole word sequence = stock trace FILE (62 command words, documented substitutions only); retune after unmute keeps the gate open; 7.073 MHz USB hears the model's carrier at 1 kHz, +1 kHz key -> silence, muted on exit" % len(words)


def guard_refuses_tx_words():
    """the guard itself, called in the emulated CPU with words a receive program must never send"""
    rig = Rig(allow=ALLOW_AUDIO + ALLOW_LINK)
    rig.load("rx_tune")
    sym = {}
    for d in ("probes", "probes_rx"):
        p = os.path.join(os.path.dirname(os.path.dirname(HERE)), "build", d, "rx_tune.sym")
        if os.path.exists(p):
            for line in open(p):
                a, t, n = line.split(); sym[n] = int(a, 16)
            break
    bad = [0x00C00306, 0x00410106, 0x00408106, 0x00400116, 0x0040010E, 0x02000030, 0x02000090, 0x020001B4, 0x58000001, 0x59000010,
           0x10000000, 0x12000000, 0x30000500, 0xA0000000, 0xB0000000, 0xE1000000, 0xE2000000, 0xE3000000, 0x48000000, 0x6B000002,
           0x00400706, 0x00480306, 0x00500306,                       # word 00 bits 10, 19, 20
           0x22100013, 0x22010013, 0x220C0C13, 0x22000001,           # word 22: TX mode byte differs / not a receive mode of the probe / low byte
           0x40000000, 0x4007BDEE]                                   # word 40: anything but the stock default
    good = [0x00400306, 0x00400106, 0x020001A4, 0x13011454, 0x01841E50, 0x50000010, 0x58000000, 0xE0000005,
            0x22000000, 0x22000013, 0x22010113, 0x22020213, 0x220A0A13, 0x4007BDEF]
    need(all(rig.m.call(sym["dl_allowed"], w) == 1 for w in stock_trace() if w >> 24 not in (0x12, 0x30, 0x31) and w not in (0x02000030, 0x02000090)),
         "the guard refuses a receive word of the stock trace")
    for w in bad: need(rig.m.call(sym["dl_allowed"], w) == 0, "guard lets %08x through" % w)
    for w in good: need(rig.m.call(sym["dl_allowed"], w) == 1, "guard blocks %08x" % w)
    return "%d transmit / flash / boot-select words refused, %d receive words accepted" % (len(bad), len(good))


def boot_then_probe():
    """the whole chain on the board model of emu/dspfpga (rails off, FPGA unconfigured): each probe
    boots FPGA + DSPs through the dsp_boot code compiled into it, does its work, switches off"""
    yes = [(lambda b: b"Type PWRS" in b, b"PWRS\r"), (lambda b: b"Type DSP" in b, b"DSP\r")]
    info = []
    for name, a0, a3, extra in (("audio_capture", 1, 200, []), ("audio_tone", 1, 0, []),
                                ("rx_tune", 1, 7074000, [(lambda b: b.count(b"DCX_REC L rms") >= 2, b"q")])):
        rig = Rig(board=True); rig.warp_us = 150
        if name == "rx_tune": rig.idle_warp_us = 150; rig.idle_when = lambda r=rig: r.side.running and r.ssif[0].cr & 1
        rc, out = rig.go(name, a0, 0, 0, a3, keys=yes + extra)       # options 0: the hardware watchdog is ON (the board model checks every feed gap)
        b = rig.board; b.sync()
        need(rc == 0, "%s rc %s: %s" % (name, rc, out[-700:]))
        need(not b.rails and b.sharc.state != "running", "%s left the rails on" % name)
        need(not b.violations, "%s: board model violations: %s" % (name, b.violations[:3]))
        need(not rig.violations() and not rig.dmac.errors, "%s: %s %s" % (name, rig.violations()[:2], rig.dmac.errors[:2]))
        idle, bad = (lambda r: r if isinstance(r, tuple) else (r, []))(rigpins(b))
        need(idle, "%s: pins not released: %s" % (name, bad))
        if name == "audio_capture":
            l, r = wav_of(rig, 0x20200000); f, peak = tone_hz(l, 48000)
            need(len(l) == 9600 and abs(f - 1000) < 15, "capture after boot: %d frames %.0f Hz" % (len(l), f))
        if name == "audio_tone":
            need(len(rig.side.tx_words) > 100000 and all(r == 0 for _, _, r in rig.side.tx_words), "tone after boot")
        need(b.wdt["cnt"] > 50 and not b.wdt["run"], "%s: watchdog not used / left running (%s)" % (name, b.wdt))
        info.append("%s (longest watchdog gap %.0f ms)" % (name, b.wdt["gap"] * 1000))
    return "FPGA + DSP boot, work, rails off, pins released: " + ", ".join(info)


def boot_refusals_and_typing():
    """S2 / S3 on the board model (rails off, FPGA unconfigured, watchdog ON): a declined offer switches nothing;
    words typed slowly (40 s each) with a 30 s time limit still boot - the limit is restarted for the questions and
    after the last word; a word that is never typed ends with bad00003 after its own 60 s"""
    info = []
    rig = Rig(board=True)
    rc, out = rig.go("audio_capture", 1, 0, 0, 200, keys=(lambda b: b"Type PWRS" in b, b"no\r"))
    b = rig.board; b.sync()
    need(rc == PR_E_NOCONF and not b.rails_log and not b.rails and not b.violations and not rig.violations(), "declined offer: rc %s rails %s %s" % (rc, b.rails_log, b.violations[:2]))
    for name, a0, a3 in (("audio_capture", 1, 200), ("audio_tone", 1, 0), ("rx_tune", 1, 7074000)):
        rig = Rig(board=True); rig.warp_us = 150
        st = dict(waiting=False)
        def slow(token, typed, st=st, rig=rig):
            t = {}
            def pred(buf):
                if token not in buf: return False
                st["waiting"] = True
                t.setdefault("t0", rig.t())
                return rig.t() - t["t0"] >= 40.0
            def act(): st["waiting"] = False; rig.h.write(typed)
            return (pred, act)
        def idle(st=st, rig=rig, name=name):         # 10 ms steps while a word is awaited; 150 us in rx_tune's loop (FRM edges stay resolvable)
            if st["waiting"]: rig.idle_warp_us = 10000; return True
            if name == "rx_tune" and rig.side.running and rig.ssif[0].cr & 1: rig.idle_warp_us = 150; return True
            return False
        rig.idle_warp_us = 10000
        rig.idle_when = idle
        keys = [slow(b"Type PWRS", b"PWRS\r"), slow(b"Type DSP", b"DSP\r")]
        if name == "rx_tune": keys.append((lambda buf: buf.count(b"DCX_REC L rms") >= 1, b"q"))
        t0 = rig.t()
        rc, out = rig.go(name, a0, 30, 0, a3, keys=keys)             # a1 = 30 s: shorter than the 80 s spent typing
        b = rig.board; b.sync()
        need(rc == 0 and rig.t() - t0 > 80, "%s with slow typing: rc %s after %.0f s: %s" % (name, rc, rig.t() - t0, out[-400:]))
        need(not b.rails and not b.violations and not rig.violations(), "%s: %s %s" % (name, b.violations[:2], rig.violations()[:2]))
        info.append("%s ok after %.0f s" % (name, rig.t() - t0))
    rig = Rig(board=True); st = dict(w=False)
    def seen(buf):
        if b"Type PWRS" in buf: st["w"] = True
        return False
    rig.idle_warp_us = 20000; rig.idle_when = lambda: st["w"]
    t0 = rig.t()
    rc, out = rig.go("audio_tone", 1, 5, 0, 0, keys=(seen, b""))
    b = rig.board; b.sync()
    need(rc == PR_E_NOCONF and 59 < rig.t() - t0 < 70 and not b.rails_log and "no confirmation within 60 s" in out, "word never typed: rc %s after %.0f s" % (rc, rig.t() - t0))
    return "declined offer: bad00003, nothing switched; 40 s per word with a 30 s limit: " + ", ".join(info) + "; no word: bad00003 after 60 s"


def boot_bounded():
    """B1 for the audio probes (they run the dsp_boot code): a SHARC that stalls the boot loop - HSK0 low twice
    after every word / low for 0.4 s after every word - with a 5 s limit, q and [POWER]"""
    yes = [(lambda b: b"Type PWRS" in b, b"PWRS\r"), (lambda b: b"Type DSP" in b, b"DSP\r")]
    info = []
    for name, a0, a3 in (("audio_capture", 1, 200), ("audio_tone", 1, 0), ("rx_tune", 1, 7074000)):
        part = []
        for tag, scen, how, want_by, max_off in (("twice", "twice", None, None, 5.5), ("slow+limit", "slow", None, "time limit", 5.5),
                                                 ("slow+q", "slow", "q", "console key", 0.4), ("slow+POWER", "slow", "power", "[POWER] held 2 s", 2.7)):
            rig = Rig(board=True); rig.warp_us = 150
            b = rig.board; b.sharc.scenario = scen
            st = {}
            rig.idle_warp_us = 1000; rig.idle_when = lambda b=b: b.sharc.state == "boot"
            def at_boot(buf, b=b, st=st, rig=rig):
                if b.sharc.state != "boot": return False
                st["t"] = rig.t(); return True
            def act(how=how, rig=rig, st=st):
                if how == "q": rig.h.write(b"q")
                elif how == "power": rig.m.pwrk = lambda t, t0=st["t"]: 0 if t >= t0 else 1
            rc, out = rig.go(name, a0, 5, 0, a3, keys=yes + [(at_boot, act)])
            b.sync()
            on = b.rails_log[-1] if b.rails_log else (0, 0)
            off_after = on[1] - st.get("t", 0)
            stream = [c for c in b.flash.cmds if c[1] == 0x40008]
            need(rc == PR_E_HW and not b.rails and "t" in st, "%s %s: rc %s rails %s" % (name, tag, rc, b.rails))
            need(off_after <= max_off, "%s %s: rails off %.2f s after the boot stream started (limit %.1f)" % (name, tag, off_after, max_off))
            need(stream and stream[0][2] <= 4 * (0x4000 + 0x400) + 8, "%s %s: %d boot bytes clocked" % (name, tag, stream[0][2] if stream else -1))
            need(want_by is None or ("stopped by: " + want_by) in out, "%s %s: not ended by %s: %s" % (name, tag, want_by, [l for l in out.splitlines() if "stopped by" in l]))
            need(not b.violations and not rig.violations(), "%s %s: %s %s" % (name, tag, b.violations[:2], rig.violations()[:2]))
            idle, bad = rigpins(b)
            need(idle and b.wdt["gap"] < 0.05 and not b.wdt["run"], "%s %s: pins %s, watchdog gap %.0f ms" % (name, tag, bad, b.wdt["gap"] * 1000))
            part.append("%s %.2f s" % (tag, off_after))
        info.append("%s: %s" % (name, ", ".join(part)))
    return "rails off after the stalled boot stream started - " + "; ".join(info)


def rigpins(b):
    import dspfpga
    b.sync()
    bad = [n for n in dspfpga.PINS if n != "UPWS" and b.pin_out(n) is not None]
    return (not bad and (b.reg(0xFCFE043C) & 0x98) == 0x98 and not b.rails), bad


if __name__ == "__main__":
    for t in (stock_audio_reference, stock_link_reference, probe_no_dsp, probe_capture, probe_tone, probe_rx_tune, guard_refuses_tx_words, boot_then_probe,
              boot_refusals_and_typing, boot_bounded):
        if len(sys.argv) > 1 and t.__name__ not in sys.argv[1:] and not t.__name__.startswith("stock"): continue
        test(t)
    print("TOTAL %d/%d passed" % (sum(results), len(results)))
    sys.exit(0 if all(results) else 1)
