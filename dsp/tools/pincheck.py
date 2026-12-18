#!/usr/bin/env python3
"""Pin state of an IF-DSP program as the standalone runner sees it (check.sh step 9).

Runs out/ifdsp/sharc_run_iq (the patched runner: --pinlog prints every FLAGS change, src/pin_hook.h)
and decodes the register values with the tables of the ADSP-214xx hardware reference rev 1.1:
  FLAGS            value bit 2n, output enable bit 2n + 1; on the AMI balls only with SYSCTL EPDATA = 011
                   (bits 23..21, p.24-30 table 24-15): FLAG0-7 = DATA0-7, FLAG8-15 = ADDR0-7
  SRU2_PINx        6-bit fields, group B (table A-113): 0 LOW, 1 HIGH, 0x15..0x17 SPI_MISO/MOSI/CLK_O,
                   0x1C SPIB_MISO_O, 0x23..0x2E FLAG4..15_O
  SRU2_PBENx       6-bit fields, group C (table A-114): 0 LOW (input), 1 HIGH (driven), 0x0A..0x10 SPI
                   enables, 0x24 TWI_DATA_PBEN_O, 0x25 TWI_CLK_PBEN_O
  SRU_PBENx (DAI)  6-bit fields, group F (table A-81): 0 LOW, 1 HIGH
Net names: service manual p.81 (dsp/SCHEMATIC_AUDIT.md section 1).

Groups:
  kernel    the boot kernel's first FLAGS write happens with SYSCTL EPDATA = 011 (HSK0 on ball DATA2)
  static    which DPI / DAI pins are driven after init; primary SPI off; SRU2 written as designed
  flags     level and direction of every flag net during and after init
  handover  RBT_CS_IF: input until word 02 selects FPGA route 2, then driven high, never low; released
            again by a word 02 with another route
  audio     PDN_CODEC2 / PDN_CODEC1 / AFOS order against the codec model's log (AFOS high last)
  conv      the bit-banged converter set-up of src/conv.inc (CONVERTERS_IMPL.md): the wire-level waveform on
            DPI_P01 (RBT_DO_IF) / DPI_P03 (RBT_CK_IF) + SCS_DAC / SCS_ADC / SCS_ATT / RBT_CS_IF is rebuilt from
            the SRU2_PIN0 / SRU2_PBEN0 / FLAGS write log (--pinlog) and compared with ICOM's byte sequence
Variants: dsp_rx (--rx) is always checked; dsp_trx / dsp_conv / dsp_trxconv come with --variant NAME=FILE.
kernel, handover, audio run on every variant; static and flags only where CONV_ENABLE = 0 (dsp_rx, dsp_trx:
the pins are static after init); conv on all (dsp_rx / dsp_trx: nothing may happen).
"""
import argparse
import atexit
import os
import re
import shutil
import subprocess
import sys
import tempfile

FLAGNET = ["PSVS", "HSK1", "HSK0", "RTD", "TXFS", "RXTHRUS", "SCS_DAC", "SCS_ADC", "RBT_CS_IF",
           "SCS_ATT", "RXATTS", "PDN_CODEC1", "PDN_CODEC2", "AFOS", "DACTLS", "-"]
DPINET = ["RBT_DO_IF", "RBT_DI_IF", "RBT_CK_IF", "RBT_CS_IF", "DSPCK", "DSPCS", "DSPX", "DSPR", "-",
          "SCL2", "SDAT2", "PSVS", "SCL", "SDAT"]
GRP_B = {0: "LOW", 1: "HIGH", 0x13: "UART0_TX_O", 0x15: "SPI_MISO_O", 0x16: "SPI_MOSI_O",
         0x17: "SPI_CLK_O", 0x18: "SPI_FLG0_O", 0x19: "SPI_FLG1_O", 0x1A: "SPI_FLG2_O",
         0x1B: "SPI_FLG3_O", 0x1C: "SPIB_MISO_O", 0x27: "FLAG8_O"}
GRP_C = {0: "LOW", 1: "HIGH", 8: "UART0_TX_PBEN_O", 0x0A: "SPIMISO_PBEN_O", 0x0B: "SPIMOSI_PBEN_O",
         0x0C: "SPICLK_PBEN_O", 0x0D: "SPIFLG0_PBEN_O", 0x24: "TWI_DATA_PBEN_O", 0x25: "TWI_CLK_PBEN_O"}
RESET = {0x1C10: 0x18017556, 0x1C11: 0x004DB699, 0x1C12: 0x00450000,     # HWR register list, appendix A
         0x1C20: 0x0D00C28B, 0x1C21: 0x002103CE, 0x1C22: 0x00185964,
         0x2478: 0x0E2482CA, 0x2479: 0x1348D30F, 0x247A: 0x1A5545D6, 0x247B: 0x1D71F79B}

results = []
TAG = ""                                                    # "<variant>: " while a variant other than dsp_rx runs


def check(ok, name, text):
    results.append(ok)
    print("%s %s: %s%s" % ("PASS" if ok else "FAIL", name, TAG, text))


def over(a, names, fn):
    """run a group function on each of the named variants that was given (dsp_rx always)"""
    global TAG
    for name in names:
        img = a.var.get(name)
        if img is None:
            continue
        save = a.rx
        a.rx, TAG = img, "" if name == "dsp_rx" else name + ": "
        fn(a)
        a.rx, TAG = save, ""


def run(runner, args):
    out = subprocess.run([runner] + args, capture_output=True, text=True).stdout
    return out.splitlines()


def iop(lines):
    """IOP access report -> {addr: (reads, writes, last)}"""
    r = {}
    for ln in lines:
        m = re.match(r"\s+([0-9a-f]{5}) r(\d+)\s+w(\d+)\s+= ([0-9a-f]{8})$", ln)
        if m:
            r[int(m.group(1), 16)] = (int(m.group(2)), int(m.group(3)), int(m.group(4), 16))
    return r


def reg(r, a):
    return r[a][2] if a in r and r[a][1] else RESET.get(a, 0)


def events(lines):
    """PIN / AKLOG / CPU lines in order: ('pin', cycle, flags, sysctl, pc) | ('sru', cycle, 'PIN0' | 'PBEN0', value,
    pc) | ('ak', text) | ('cpu', mosi, cycle; the runner prints only the first 60 frames) | ('cmd', cycle, word:
    --pincmd / --tcmd words)"""
    ev = []
    for ln in lines:
        m = re.match(r"PIN (\d+) FLAGS=([0-9a-f]{8}) SYSCTL=([0-9a-f]{8})(?: PC=([0-9a-f]+))?", ln)
        if m:
            ev.append(("pin", int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4) or "0", 16)))
            continue
        m = re.match(r"PINDIR (\d+) FLAGS=([0-9a-f]{8}) SYSCTL=([0-9a-f]{8}) PC=([0-9a-f]+) LEN=(\d+)", ln)
        if m:                                       # a direction-write state (src/pin_hook.h), ('dir', cycle, flags, sysctl, pc, len)
            ev.append(("dir", int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16), int(m.group(5))))
            continue
        m = re.match(r"PIN (\d+) SRU2_(PIN0|PBEN0)=([0-9a-f]{8}) PC=([0-9a-f]+)", ln)
        if m:
            ev.append(("sru", int(m.group(1)), m.group(2), int(m.group(3), 16), int(m.group(4), 16)))
            continue
        if ln.startswith("AKLOG "):
            ev.append(("ak", ln[6:]))
            continue
        m = re.match(r"CPU\s+(\d+) hsk0=\d mosi ([0-9a-f]{8})", ln)
        if m:
            ev.append(("cpu", int(m.group(2), 16), int(m.group(1))))
            continue
        m = re.match(r"(PCMD|TCMD) (\d+) ([0-9a-f]{8})", ln)
        if m:
            ev.append(("cmd", int(m.group(2)), int(m.group(3), 16)))
    return ev


def flag(flags, n):
    return (flags >> (2 * n + 1)) & 1, (flags >> (2 * n)) & 1      # (driven, level)


def ami(sysctl):
    return ((sysctl >> 21) & 7) == 3


def fld(v, k):
    return (v >> (6 * k)) & 0x3F


def g_kernel(a):
    for prog, img in a.images:
        ln = run(a.run, ["--image", img, "--rom-boot", "--stop-pc", "0x8C100", "--pinlog", "-n", "50000000", "-q"])
        pins = [e for e in events(ln) if e[0] == "pin"]
        drv = [e for e in pins if e[2] & 0xAAAAAAAA]
        ok = bool(drv) and all(ami(e[3]) for e in drv)
        check(ok, "kernel", "%s: every FLAGS write that drives a pin before the entry has SYSCTL EPDATA = 011 "
              "(%d changes; first %s)" % (prog, len(drv), "FLAGS=%08x SYSCTL=%08x" % drv[0][2:4] if drv else "none"))
        last = pins[-1][2] if pins else 0
        d, l = flag(last, 2)
        only = (last & 0xAAAAAAAA) == 0x20
        check(d == 1 and l == 1 and only and bool(pins) and ami(pins[-1][3]), "kernel", "%s: at the entry HSK0 (FLAG2 = ball DATA2) is driven high and "
              "no other flag is driven (FLAGS %08x)" % (prog, last))
        # the kernel's direction write (BIT SET FLAGS 0x20) is the last FLAGS change before --stop-pc ends the run: src/pin_hook.h
        # holds such a state as a possible PINDIR and must flush it as a PIN line at the end of the run (review 2026-12-08, LOW 2)
        lastdir = [e for e in events(ln) if e[0] == "dir"]
        check(bool(pins) and (pins[-1][2] & 0x20) and not lastdir, "kernel", "%s: the pending direction-write state at the end of the "
              "run is printed (flushed) as a PIN line: last FLAGS %08x, %d PINDIR lines" % (prog, last, len(lastdir)))
        ok = any(re.match(r"spi slave: (\d+) words, \1 by DMA, 0 overflows, 0 lost", x) for x in ln)
        check(ok, "kernel", "%s: the stream still arrives complete by DMA after the SYSCTL write" % prog)


def g_static(a):
    ln = run(a.run, ["--image", a.rx, "--cpu", "--ak", "--pinlog", "-n", "60000000", "-q"])
    r = iop(ln)
    pin0, pin1, pin2 = reg(r, 0x1C10), reg(r, 0x1C11), reg(r, 0x1C12)
    en0, en1, en2 = reg(r, 0x1C20), reg(r, 0x1C21), reg(r, 0x1C22)
    src = [fld(pin0, k) for k in range(5)] + [fld(pin1, k) for k in range(5)] + [fld(pin2, k) for k in range(4)]
    en = [fld(en0, k) for k in range(5)] + [fld(en1, k) for k in range(5)] + [fld(en2, k) for k in range(4)]
    print("     DPI pin  net        source        enable             after init")
    for k in range(14):
        e = GRP_C.get(en[k], "0x%02x" % en[k])
        st = {0: "input (internal pull-up)", 1: "driven"}.get(en[k], "peripheral-controlled")
        print("     P%02d      %-10s %-13s %-18s %s" % (k + 1, DPINET[k], GRP_B.get(src[k], "0x%02x" % src[k]), e, st))
    check(all(en[k] == 0 for k in range(4)), "static", "DPI_P01..P04 (RBT_DO / DI / CK / CS_IF): pin enables LOW, "
          "the DSP drives no line of the primary SPI (SRU2_PBEN0 = %08x)" % en0)
    check(all(src[k] == 0 for k in range(5)), "static", "DPI_P01..P05 sources LOW: no SPI or FLAG8 signal routed "
          "to the pins (SRU2_PIN0 = %08x)" % pin0)
    w0, wp = r.get(0x1C20, (0, 0, 0))[1], r.get(0x1C10, (0, 0, 0))[1]
    check(w0 == 1 and wp == 1, "static", "SRU2_PBEN0 and SRU2_PIN0 written exactly once in the run (%d, %d): "
          "the primary SPI pins are never enabled, not even for a moment" % (w0, wp))
    drv = [k + 1 for k in range(14) if en[k] == 1]
    check(drv == [7], "static", "statically driven DPI pins: %s (want only P07 DSPX, source %s)"
          % (drv, GRP_B.get(src[6])))
    check(en[12] == 0x25 and en[13] == 0x24 and en[9] == 0 and en[10] == 0 and src[12] == 0 and src[13] == 0
          and src[9] == 0 and src[10] == 0, "static", "TWI: after init bus 1 (P13 / P14) has the TWI enables, "
          "bus 2 (P10 / P11) is released, all four sources LOW = open drain (PIN2 = %08x, PBEN2 = %08x)" % (pin2, en2))
    check(en[4] == 0 and en[5] == 0 and en[7] == 0 and en[11] == 0, "static",
          "DSPCK, DSPCS, DSPR, PSVS (P05, P06, P08, P12) are inputs")
    s = r.get(0x1000)
    ok = s is not None and s[1] == 1 and s[2] == 0 and not any(x in r for x in (0x1001, 0x1003, 0x1005))
    check(ok, "static", "SPICTL written once, with 0; SPIFLG / TXSPI / SPIBAUD untouched")
    den = []
    for k, ad in enumerate((0x2478, 0x2479, 0x247A, 0x247B)):
        v = reg(r, ad)
        den += [fld(v, j) for j in range(5)]
    ddrv = [k + 1 for k in range(20) if den[k] == 1]
    dper = [k + 1 for k in range(20) if den[k] > 1]
    check(ddrv == [2, 3, 5, 10, 12, 13, 20], "static", "statically driven DAI pins: %s = DCX_REC, DFX_TXIF, DCX_LAN, "
          "DCX_FMT, DAX_DET2, DAX_DET1, DDX_DVI (want [2, 3, 5, 10, 12, 13, 20])" % ddrv)
    check(all(p in (15, 16, 17, 18) for p in dper), "static", "DAI pins with a peripheral enable: %s "
          "(only the unconnected balls P15..P18 may have one)" % dper)


def g_flags(a):
    ln = run(a.run, ["--image", a.rx, "--cpu", "--ak", "--pinlog", "-n", "60000000", "-q"])
    pins = [e for e in events(ln) if e[0] == "pin" and ami(e[3]) and (e[2] & 0xAAAAAAAA) != 0]
    pins = [e for e in pins if (e[2] & 0xAAAAAA8A) != 0]        # from board_init's first write on
    last = pins[-1][2]
    print("     flag  net          ball    direction  level (end of run, FLAGS %08x)" % last)
    for n in range(16):
        d, l = flag(last, n)
        ball = ("DATA%d" % n) if n < 8 else ("ADDR%d" % (n - 8))
        print("     %-5d %-12s %-7s %-10s %d" % (n, FLAGNET[n], ball, "output" if d else "input", l))
    # board_init writes FLAGS_INIT twice: directions, then values ([D] PGR rev 2.4 p.A-12; the runner's FLAGS pin model,
    # sharc_core.c). In the state between the two writes every pin that just became an output shows its pin level (internal
    # pull-ups: TXFS, SCS_ATT, RXATTS, PDN, DACTLS high). Allowed there only, for at most 8 core cycles (TXFS: R441 1 k +
    # C441 1 nF in front of IC441 VCTL3 = 1 us [C SM p82 crop 100 600 160 90]); ICOM's start-up has the same, ~15 instructions.
    # The runner prints such a state as PINDIR (src/pin_hook.h) when the value write follows within 8 cycles.
    dirs = [e for e in events(ln) if e[0] == "dir" and ami(e[3])]
    g0, g1 = (dirs[0] if dirs else None), pins[0]
    check(len(dirs) == 1 and g0[5] <= 8 and g1[1] - g0[1] == g0[5] and (g0[2] & 0xAAAAAAAA) == (g1[2] & 0xAAAAAAAA), "flags",
          "board_init: the only direction-write state (%s) is followed by the value write (%08x) after %s core cycles (<= 8), "
          "same directions" % ("%08x" % g0[2] if g0 else "none", g1[2], g0[5] if g0 else "-"))
    vals = pins
    want = {4: (1, 0), 5: (1, 1), 6: (1, 1), 7: (1, 1), 9: (1, 0), 10: (1, 0), 14: (1, 0), 3: (1, 1)}
    for n, (wd, wl) in sorted(want.items()):
        bad = [e for e in vals if flag(e[2], n) != (wd, wl)]
        check(not bad, "flags", "%s (FLAG%d): driven %s in every one of the %d FLAGS states from board_init's value write on"
              % (FLAGNET[n], n, "high" if wl else "low", len(vals)))
    for n in (0, 15):
        bad = [e for e in pins if flag(e[2], n)[0]]
        check(not bad, "flags", "FLAG%d (%s) is never an output" % (n, FLAGNET[n]))
    first = vals[0][2]
    check(flag(first, 1) == (1, 1) and flag(first, 2) == (1, 1) and flag(first, 8)[0] == 0 and flag(first, 11) == (1, 0)
          and flag(first, 12) == (1, 0) and flag(first, 13) == (1, 0), "flags",
          "value write of board_init (%08x): HSK1 and HSK0 driven high (ICOM 127671 / 127674), RBT_CS_IF input, PDN_CODEC1 / 2 "
          "and AFOS driven low" % first)
    # the radio failure of O705RX03A (2026-12-08): HSK1 was made an output by a read-modify-write and stayed HIGH; the CPU
    # needs it driven LOW after the start-up ("the program runs"), then high after word 020000A0
    lo = next((k for k, e in enumerate(vals) if flag(e[2], 1) == (1, 0)), None)
    hi = lo is not None and any(flag(e[2], 1) == (1, 1) for e in vals[lo:])
    check(lo is not None and hi, "flags", "HSK1 (FLAG1, ball DATA1) is driven LOW after the start-up and HIGH again later "
          "(state %s of %d)" % (lo, len(vals)))
    check(flag(last, 1) == (1, 1) and flag(last, 11) == (1, 1) and flag(last, 12) == (1, 1) and flag(last, 13) == (1, 1),
          "flags", "end of run: HSK1 high, PDN_CODEC1 / 2 high, AFOS high")


def g_handover(a):
    # no CPU: nobody sends word 02
    ln = run(a.run, ["--image", a.rx, "--ak", "--pinlog", "-n", "40000000", "-q"])
    pins = [e for e in events(ln) if e[0] == "pin"]
    bad = [e for e in pins if flag(e[2], 8)[0]]
    check(bool(pins) and not bad, "handover", "without a word 02 RBT_CS_IF (FLAG8 / ADDR0) is never driven "
          "(%d FLAGS states)" % len(pins))
    # CPU model (its fixed list has 020000A0, 020001A0, 020001A4: all route 2)
    ln = run(a.run, ["--image", a.rx, "--cpu", "--pinlog", "-n", "140000000", "-q"])
    ev = events(ln)
    word = False
    low = before = after_bad = n_after = 0
    for e in ev:
        if e[0] == "cpu" and (e[1] >> 24) == 0x02 and ((e[1] >> 4) & 3) == 2:
            word = True
        elif e[0] == "dir":                         # direction-write states (PINDIR, <= 8 cycles) count for "never low" too
            d, l = flag(e[2], 8)
            low += d and not l
            before += d and not word
        elif e[0] == "pin":
            d, l = flag(e[2], 8)
            low += d and not l
            before += d and not word
            if word:
                n_after += 1
                after_bad += (d, l) != (1, 1)
    check(low == 0, "handover", "RBT_CS_IF is never driven low, also not in a direction-write state (flash IC553 never selected "
          "by this program)")
    # the pin reads LOW when route 2 is selected (someone else holds RBT_CS_IF low; review 2026-12-08 MEDIUM 1 / 2): the program
    # must not make FLAG8 an output at all (an output starts at its pin level, [D] PGR p.A-12) and must count the refusal
    # (LK_CS8LOW = 0xB211B). Pin model: --at 0:flag:8:0 = the board level of FLAG8 low (flags_ext, sharc_core.c).
    ln = run(a.run, ["--image", a.rx, "--cpu", "--pinlog", "-n", "140000000", "-q", "--at", "0:flag:8:0", "--dw", "b211b:1"])
    ev = events(ln)
    drv = [e for e in ev if e[0] in ("pin", "dir") and flag(e[2], 8)[0]]
    m = [re.match(r"DW b211b:\s*([0-9a-f]{8})", x) for x in ln]
    m = [x for x in m if x]
    nlow = int(m[-1].group(1), 16) if m else -1
    w02 = any(e[0] == "cpu" and (e[1] >> 24) == 0x02 and ((e[1] >> 4) & 3) == 2 for e in ev)
    check(w02 and not drv and nlow > 0, "handover", "RBT_CS_IF pin LOW at route 2: FLAG8 never made an output (%d driven states, "
          "PIN and PINDIR), refusals counted in LK_CS8LOW = %d" % (len(drv), nlow))
    check(before == 0, "handover", "RBT_CS_IF is not driven before the first word 02 with route 2 "
          "(bits 5..4 = 10) from the CPU")
    check(word and n_after > 0 and after_bad == 0, "handover", "from that word on RBT_CS_IF is driven high "
          "(%d FLAGS states, 020001A0 / 020001A4 keep it)" % n_after)
    # the same run with a route-1 word (02000090) appended: the line is released again
    ln = run(a.run, ["--image", a.rx, "--cpu", "--pinlog", "-n", "140000000", "-q", "--cmds", "02000090"])
    pins = [e for e in events(ln) if e[0] == "pin"]
    seq = []
    for e in pins:
        st = flag(e[2], 8)
        if not seq or seq[-1] != st:
            seq.append(st)
    names = ["driven %s" % ("high" if l else "LOW") if d else "input" for d, l in seq]
    txt = ", ".join(n for k, n in enumerate(names) if k == 0 or names[k - 1] != n)
    dirs = [d for d, l in seq]
    dirs = [d for k, d in enumerate(dirs) if k == 0 or dirs[k - 1] != d]
    check(dirs == [0, 1, 0] and all(l for d, l in seq if d), "handover",
          "with a word 02000090 (route 1) appended: " + txt + " (want input, driven high, input)")


def g_audio(a):
    ln = run(a.run, ["--image", a.rx, "--cpu", "--ak", "--pinlog", "-n", "60000000", "-q"])
    ev = events(ln)
    t = {}
    for i, e in enumerate(ev):
        if e[0] == "pin":
            for name, n in (("pdn1", 11), ("pdn2", 12), ("afos", 13)):
                if flag(e[2], n) == (1, 1) and name not in t:
                    t[name] = i
        elif e[0] == "ak":
            for key, pat in (("ic301_first", "IC301: reg 00 = c7"), ("ic301_last", "IC301: reg 14 = 18"),
                             ("ic251_first", "IC251: reg 00 = c2"), ("ic251_1b", "IC251: reg 1b = 00"),
                             ("ic251_spk", "IC251: reg 04 = e4"), ("dummy301", "IC301: reset released by the dummy"),
                             ("dummy251", "IC251: reset released by the dummy")):
                if pat in e[1] and key not in t:
                    t[key] = i
    # (23Q) IC251 reg 00 = c2 (ICOM: c3): PMADL = 0 = mono ADC, the microphone RIN1 in both SDTO slots [RADIO_TEST.md 23Q]
    need = ["pdn2", "dummy301", "ic301_first", "ic301_last", "pdn1", "dummy251", "ic251_first", "ic251_1b",
            "ic251_spk", "afos"]
    miss = [k for k in need if k not in t]
    check(not miss, "audio", "all events seen: PDN_CODEC2 high, dummy command, IC301 registers, PDN_CODEC1 high, "
          "dummy command, IC251 registers, speaker-on writes, AFOS high%s" % ("; missing " + str(miss) if miss else ""))
    if miss:
        return
    order = [t[k] for k in need]
    check(order == sorted(order), "audio", "they happen in ICOM's order (IC301 first, then IC251, speaker-on, AFOS)")
    high_early = [e for i, e in enumerate(ev) if e[0] == "pin" and i < t["ic251_spk"] and flag(e[2], 13) == (1, 1)]
    low_drv = [e for i, e in enumerate(ev) if e[0] == "pin" and i < t["afos"] and ami(e[3])
               and (e[2] & 0xAAAAAA8A) and flag(e[2], 13) != (1, 0)]
    check(not high_early and not low_drv, "audio", "AFOS (TPA0211 SHUTDOWN, low = shut down) is driven low from "
          "board_init's first FLAGS write until the last codec write, and high only after it")
    n301 = sum(1 for e in ev if e[0] == "ak" and re.search(r"IC301: reg [0-9a-f]{2} = ", e[1]))
    n251 = sum(1 for e in ev if e[0] == "ak" and re.search(r"IC251: reg [0-9a-f]{2} = ", e[1]))
    check(n301 == 14 and n251 == 23, "audio", "register writes acknowledged: IC301 %d (want 14), IC251 %d (want 23)"
          % (n301, n251))


# (26A) the other board variant: ICOM's 0x18 codec where a strap (FLAG11 = IC251, FLAG12 = IC301) reads low [I 127603]; ICOM's
# lists [I 127950..1279f1 IC301, 1277a0..127883 IC251, 127afa..127b2d route 1 = speaker on]; ours: ADC PGA 0F / 10 = 18 (+12 dB)
TI301 = [(0x07, 0x0A), (0x09, 0x20), (0x0E, 0x80), (0x0F, 0x00), (0x10, 0x00), (0x13, 0x04), (0x16, 0x04), (0x25, 0xE0),
         (0x26, 0x10), (0x2B, 0x00), (0x2C, 0x00), (0x36, 0x80), (0x3A, 0x2F), (0x47, 0x80), (0x48, 0x0F)]
TI251 = [(0x00, 0x00), (0x01, 0x80), (0x07, 0x0A), (0x09, 0x20), (0x0E, 0x80), (0x0F, 0x18), (0x10, 0x18), (0x13, 0x00),
         (0x16, 0x04), (0x25, 0x20), (0x26, 0x10), (0x2A, 0x4C), (0x2B, 0x00), (0x2F, 0x80), (0x33, 0x06), (0x36, 0x80),
         (0x3A, 0x06), (0x3D, 0x80), (0x41, 0x06), (0x47, 0x80), (0x48, 0x06),
         (0x25, 0xA0), (0x33, 0x06), (0x3A, 0x6F), (0x41, 0x06), (0x48, 0x6F)]


def g_audio18(a):
    """straps 0 / 1 / 2 (runner --straps, the model's 0x18 codec stub): each codec gets ICOM's list for its variant, in order,
    acknowledged; the AK4951 one (if any) its usual writes; AFOS rises only after the last codec write"""
    for straps in (0, 1, 2):
        ln = run(a.run, ["--image", a.rx, "--cpu", "--ak", "--straps", str(straps), "--pinlog", "-n", "60000000", "-q"])
        ev = events(ln)
        w = {"IC251": [], "IC301": []}
        last = None
        for i, e in enumerate(ev):
            if e[0] == "ak":
                m = re.search(r"(IC251|IC301): reg ([0-9a-f]{2}) = ([0-9a-f]{2})( \(0x18 codec\))?", e[1])
                if m:
                    w[m.group(1)].append((int(m.group(2), 16), int(m.group(3), 16), bool(m.group(4))))
                    last = i
        afos = [i for i, e in enumerate(ev) if e[0] == "pin" and flag(e[2], 13) == (1, 1)]
        tag = "audio18 straps %d" % straps
        for name, ti, want_ti, n_ak in (("IC251", not straps & 1, TI251, 23), ("IC301", not straps & 2, TI301, 14)):
            got = w[name]
            if ti:
                check([(r, v) for r, v, t in got] == want_ti and all(t for r, v, t in got), tag,
                      "%s (0x18 codec): ICOM's %d writes in order, acknowledged at 0x18 (got %d: %s)"
                      % (name, len(want_ti), len(got), " ".join("%02x=%02x" % (r, v) for r, v, t in got[:30])))
            else:
                check(len(got) == n_ak and not any(t for r, v, t in got), tag,
                      "%s (AK4951): its %d usual writes at 0x12 (got %d)" % (name, n_ak, len(got)))
        check(bool(afos) and last is not None and afos[0] > last, tag,
              "AFOS high only after the last codec write (first AFOS high at event %s, last write %s)" % (afos[:1], last))


# ---------------------------------------------------------------------------------------------
# group conv: the converter routine's waveform
# ---------------------------------------------------------------------------------------------
HERE = os.path.dirname(os.path.abspath(__file__))
CV = 0xB7000                                                # conv.inc memory (CONVERTERS_IMPL.md): status words
CV_WORDS = ("STATE", "ERR", "NW", "INITD", "RXL", "TXL", "ATTQ", "ATTV")
# ICOM's sequence [I r1_306.lst 12d195 / 12d34c / 12d0be / 12d292 / 12d241 / 12d3e3 / 12d39c]
ADC_INIT = [0x000800, 0x000901, 0x000B00, 0x000D00, 0x001000, 0x001481, 0x001500, 0x001600, 0x001700, 0x002A01,
            0x010101, 0x00FF01]
INIT = [("ATT", 0x00)] + [("ADC", w) for w in ADC_INIT] + [("DAC", 0x0001), ("DAC", 0x0200)]
RXON = [("ADC", 0x000800), ("ADC", 0x00FF01)]
RXOFF = [("ADC", 0x000801), ("ADC", 0x00FF01)]
TXON = [("DAC", 0x0001)]
TXOFF = [("DAC", 0x000F)]
NBITS = {"ATT": 8, "ADC": 24, "DAC": 16}
W_RXON, W_RXOFF, W_TXON = 0x00400306, 0x00000306, 0x00C00306      # word 00: bit 22 receive, bit 23 transmit
W_TXONLY = 0x00800306                                              # bit 23 without bit 22: the state in which tx.inc transmits and conv.inc sends 00 01
ROUTE1 = 0x02000090
ARM = ("route", 2)


def sel_state(fl):
    """(SCS_DAC low, SCS_ADC low, SCS_ATT strobe high); FLAG6 / FLAG7 / FLAG9"""
    return flag(fl, 6) == (1, 0), flag(fl, 7) == (1, 0), flag(fl, 9) == (1, 1)


class Wave:
    """The wire-level waveform rebuilt from the --pinlog stream of one run.

    Armed by board_init's two SRU2 writes (PBEN0 = 0, then PIN0 = 0). From then on every write to SRU2_PIN0 /
    SRU2_PBEN0 is one wire event: P01 (RBT_DO_IF) and P03 (RBT_CK_IF) driven or not, and their level (source
    LOW / HIGH, group B / C code 0 / 1, HWR A-113 / A-114); every FLAGS change is a select event."""

    def __init__(self, ev, lo, hi):
        self.lo, self.hi = lo, hi
        self.viol = []
        self.xfers, self.partial = [], []
        self.rises, self.falls = [], []
        self.enables, self.releases = [], []
        self.nsru = self.pc_bad = self.sel_pc_bad = self.sel_events = self.strobes = 0
        self.f8_low = self.f8_bit_clear = self.f8_edge = self.f8_edge_bad = self.f8_drv_bad = self.nflags = 0
        self.t_hi, self.t_lo, self.t_setup, self.t_hold = [], [], [], []
        self.t_sel_clk, self.t_clk_sel = [], []
        self.driven_end = False
        self.run(ev)

    def v(self, text):
        if len(self.viol) < 20:
            self.viol.append(text)

    def inside(self, pc):
        return self.lo <= pc < self.hi

    def run(self, ev):
        fl = None
        pin = pben = None
        armed = started = False
        od1 = ol1 = od3 = ol3 = False
        sel = (False, False, False)
        bits = {"ADC": None, "DAC": None}
        free = []
        last_rise = last_fall = last_data = t_selo = t_lastclk = None
        for e in ev:
            if e[0] == "pin":
                _, cyc, f, _sys, pc = e
                if not started and not (f & 0xAAAAAA8A):
                    fl = f                                     # the runner's own start state, before board_init's first write
                    continue
                started = True
                self.nflags += 1
                d, l = flag(f, 8)
                self.f8_low += d and not l
                self.f8_bit_clear += not (f >> 16) & 1
                if armed:
                    ns = sel_state(f)
                    for k, name in enumerate(("DAC", "ADC", "ATT")):
                        if ns[k] == sel[k]:
                            continue
                        self.sel_events += 1
                        if not self.inside(pc):
                            self.sel_pc_bad += 1
                        if not (od3 and not ol3):
                            self.v("%s select changed at %d with the clock not driven low" % (name, cyc))
                        if name == "ATT":
                            if ns[k]:
                                self.strobes += 1
                                if len(free) == 8:
                                    self.xfers.append(("ATT", int("".join(map(str, free)), 2), cyc))
                                else:
                                    self.partial.append(("ATT", len(free), cyc))
                                free = []
                        elif ns[k]:                            # select goes low
                            if bits[name] is not None:
                                self.v("%s selected twice" % name)
                            bits[name] = []
                            t_selo = cyc
                        else:                                  # select goes high: the word is complete
                            b = bits[name]
                            bits[name] = None
                            if b is not None and len(b) == NBITS[name]:
                                self.xfers.append((name, int("".join(map(str, b)), 2), cyc))
                            else:
                                self.partial.append((name, len(b or []), cyc))
                            if last_fall is not None:
                                self.t_clk_sel.append(cyc - last_fall)
                    if ns[0] and ns[1]:
                        self.v("SCS_DAC and SCS_ADC low together at %d" % cyc)
                    sel = ns
                fl = f
            elif e[0] == "sru":
                _, cyc, name, val, pc = e
                if not armed:
                    if name == "PBEN0":
                        pben = val
                    else:
                        pin = val
                    if pin == 0 and pben == 0:
                        armed = True
                    continue
                self.nsru += 1
                if not self.inside(pc):
                    self.pc_bad += 1
                if name == "PBEN0":
                    pben = val
                else:
                    pin = val
                for k in (1, 3, 4):
                    if fld(pben, k) or fld(pin, k):
                        self.v("DPI_P%02d touched at %d (PIN0 %08x PBEN0 %08x)" % (k + 1, cyc, pin, pben))
                for k in (0, 2):
                    if fld(pben, k) > 1 or fld(pin, k) > 1:
                        self.v("P%02d source / enable is no LOW / HIGH constant at %d" % (k + 1, cyc))
                d1, l1, d3, l3 = fld(pben, 0) == 1, fld(pin, 0) == 1, fld(pben, 2) == 1, fld(pin, 2) == 1
                if d1 and not d3:
                    self.v("data driven while the clock is not, at %d" % cyc)
                if (d1 or d3) and (fl is None or flag(fl, 8) != (1, 1)):
                    self.f8_drv_bad += 1
                edge = d3 and od3 and l3 != ol3
                if d3 and not od3:
                    self.enables.append(cyc)
                    if l3:
                        self.v("clock enabled while HIGH at %d" % cyc)
                if od3 and not d3:
                    self.releases.append(cyc)
                    if ol3:
                        self.v("clock released while HIGH at %d" % cyc)
                    if free:
                        self.partial.append(("FREE", len(free), cyc))
                        free = []
                    if any(v is not None for v in bits.values()) or any(sel):
                        self.v("pins released with a select active at %d" % cyc)
                data_chg = (d1, l1) != (od1, ol1)
                if data_chg and ((od3 and ol3) or (d3 and l3)):
                    self.v("data changed while the clock is high at %d" % cyc)
                if edge and data_chg:
                    self.v("clock edge and data change in one write at %d" % cyc)
                if data_chg:
                    last_data = cyc
                    if last_fall is not None:
                        self.t_hold.append(cyc - last_fall)
                if edge:
                    self.f8_edge += 1
                    if fl is None or flag(fl, 8) != (1, 1):
                        self.f8_edge_bad += 1
                    if l3:
                        self.rises.append(cyc)
                        if last_fall is not None:
                            self.t_lo.append(cyc - last_fall)
                        if last_data is not None:
                            self.t_setup.append(cyc - last_data)
                        if t_selo is not None and any(sel[:2]):
                            self.t_sel_clk.append(cyc - t_selo)
                            t_selo = None
                        last_rise = t_lastclk = cyc
                        if not d1:
                            self.v("clock edge with the data pin not driven at %d" % cyc)
                        b = 1 if l1 else 0
                        if sel[2]:
                            self.v("clock edge during the SCS_ATT strobe at %d" % cyc)
                        if sel[0] and sel[1]:
                            pass
                        elif sel[1]:
                            bits["ADC"].append(b)
                        elif sel[0]:
                            bits["DAC"].append(b)
                        else:
                            free.append(b)
                    else:
                        self.falls.append(cyc)
                        if last_rise is not None:
                            self.t_hi.append(cyc - last_rise)
                        last_fall = cyc
                od1, ol1, od3, ol3 = d1, l1, d3, l3
        self.driven_end = od1 or od3
        if any(v is not None for v in bits.values()) or any(sel):
            self.v("a select is still active at the end of the log")

    def words(self):
        return [(k, v) for k, v, _ in self.xfers]


def synth(word, nbits=24, name="ADC", fault=None):
    """a synthetic --pinlog event stream: board_init's two SRU2 writes, then one word on the wires; `fault` injects one
    error (self-test of the decoder: it must be seen)"""
    LO, HI = 0x1000, 0x2000
    base = (3 << 12) | (3 << 14) | (3 << 16) | (1 << 19)        # FLAG6 / 7 high, FLAG8 high (driven), FLAG9 low (driven)
    f8 = base if fault != "f8low" else base & ~(1 << 16)
    fin = base if fault != "f8in" else base & ~(1 << 17)
    t = [10]

    def tick(n=50):
        t[0] += n
        return t[0]
    ev = [("pin", 1, 0x2AA9FEE1, 0x600000, 0x8C000), ("sru", 2, "PBEN0", 0, 0x8C000), ("sru", 3, "PIN0", 0, 0x8C000)]
    sel = (1 << 14) if name == "ADC" else (1 << 12)             # FLAGS value bit of the select
    pc = HI + 5 if fault == "pc" else LO + 5
    ev.append(("pin", tick(), fin, 0x600000, pc))
    ev.append(("sru", tick(), "PIN0", 0, pc))
    ev.append(("sru", tick(), "PBEN0", 0x1001 if fault != "p02" else 0x1041, pc))
    ev.append(("pin", tick(), f8 & ~sel, 0x600000, pc))
    bits = [(word >> (nbits - 1 - k)) & 1 for k in range(nbits)]
    if fault == "short":
        bits = bits[:-1]
    for b in bits:
        ev.append(("sru", tick(), "PIN0", b, pc))
        ev.append(("sru", tick(), "PIN0", b | 0x1000, pc))
        if fault == "dchg":
            ev.append(("sru", tick(), "PIN0", (b ^ 1) | 0x1000, pc))       # data moves while the clock is high
        if fault == "both":
            ev.append(("sru", tick(), "PIN0", b ^ 1, pc))                   # clock falls and data changes at once
        else:
            ev.append(("sru", tick(), "PIN0", b, pc))
    ev.append(("pin", tick(), f8, 0x600000, pc))
    if fault != "norel":
        ev.append(("sru", tick(), "PBEN0", 0, pc))
    return Wave(ev, LO, HI)


def selftest():
    """negative controls for the decoder: a clean synthetic word decodes, every injected fault is reported"""
    w = synth(0x001481)
    check(w.words() == [("ADC", 0x001481)] and not w.viol and not w.partial and w.f8_low == 0 and w.f8_edge_bad == 0 and
          w.pc_bad == 0 and len(w.enables) == 1 == len(w.releases) and not w.driven_end, "conv",
          "decoder self-test: a clean synthetic ADC word 001481 (24 clocks, SCS_ADC low) decodes to exactly that word, "
          "no rule violated")
    w = synth(0x0001, 16, "DAC")
    check(w.words() == [("DAC", 1)] and not w.viol, "conv", "decoder self-test: a clean synthetic DAC word 0001 decodes (SCS_DAC low, 16 clocks)")
    cases = [("dchg", "data changed while the clock is high", lambda w: bool(w.viol)),
             ("both", "clock edge and data change in one write", lambda w: any("one write" in v for v in w.viol)),
             ("f8low", "FLAG8 driven low during the word", lambda w: w.f8_low > 0 and w.f8_edge_bad > 0),
             ("f8in", "pins driven while FLAG8 is an input", lambda w: w.f8_drv_bad > 0),
             ("pc", "writes from outside the routine", lambda w: w.pc_bad > 0 and w.sel_pc_bad > 0),
             ("p02", "DPI_P02 enabled", lambda w: any("P02" in v for v in w.viol)),
             ("short", "a word with 23 clocks", lambda w: w.partial and not w.xfers),
             ("norel", "pins not released at the end", lambda w: w.driven_end and len(w.enables) != len(w.releases))]
    for fault, what, test in cases:
        check(test(synth(0x001481, fault=fault)), "conv", "decoder self-test: %s is detected" % what)


SYMS = {}


def conv_sym(a, name):
    """(first, end) address of src/conv.inc's code, from the assembler's symbol table of the variant's top file"""
    if name not in SYMS:
        sys.path.insert(0, os.path.join(HERE, "sharc"))
        import sasm
        top = os.path.join(os.path.dirname(a.var[name]), "top_%s.asm" % name)
        SYMS[name] = sasm.Asm().run(open(top).read(), os.path.dirname(top)).sym
    sym = SYMS[name]
    return sym.get("conv_init", 0), sym.get("conv_end", 0)


def audit(a):
    """static audit of src/conv.inc: what the source can possibly write"""
    conv_sym(a, "dsp_conv")
    sym = SYMS["dsp_conv"]
    src = open(os.path.join(HERE, "..", "src", "conv.inc")).read()
    lines = [re.split(r"#|//", x, 1)[0].strip() for x in src.splitlines()]
    lines = [x for x in lines if x and not x.startswith(".")]
    code = "\n".join(lines)
    bad = re.findall(r"(?i)\b(SPI\w*|TXSPI\w*|RXSPI\w*|SPIB\w*|IISPI\w*|CPSPI\w*|F_CS8\w*|SRU2_INPUT\w*|SRU2_PIN[1-9]|SRU2_PBEN[1-9]|"
                     r"SRU_\w+|TWI\w*|SYSCTL|PMCTL)\b", code)
    check(not bad, "conv", "audit of src/conv.inc: no SPI / SPIB register, no FLAG8 constant (F_CS8, F_CS8_OE), no other SRU / SRU2 "
          "register, no TWI, SYSCTL or PMCTL anywhere in the code lines (%d code lines)%s" % (len(lines), "; found " + str(bad) if bad else ""))
    dm = re.findall(r"DM\(([A-Za-z_]\w*)\)\s*=", code)
    sru = sorted({x.upper() for x in dm if x.upper().startswith("SRU")})
    check(sru == ["SRU2_PBEN0", "SRU2_PIN0"], "conv", "audit: the only IOP registers written are SRU2_PIN0 and SRU2_PBEN0 (found %s)" % sru)
    pin_src = [x for x in lines if re.match(r"DM\(SRU2_PIN0\) = ", x)]
    pben_src = [x for x in lines if re.match(r"DM\(SRU2_PBEN0\) = ", x)]
    on, clk = sym.get("cv_pben_on"), sym.get("cv_clk_hi")
    check(on == 0x1001 and clk == 0x1000 and sorted(x.split("= ")[1] for x in pin_src) == ["R1", "R1", "R13", "R13", "R2"] and
          sorted(x.split("= ")[1] for x in pben_src) == ["R0", "R13"] and "R1 = LSHIFT R4 BY -31" in lines and
          "R2 = R1 OR R15" in lines and "R15 = CV_CLK_HI" in lines and "R0 = CV_PBEN_ON" in lines, "conv",
          "audit: SRU2_PBEN0 gets only R13 (= 0: both inputs) or the constant CV_PBEN_ON = %04x (P01 and P03 field = 1 HIGH, no "
          "other field); SRU2_PIN0 gets only R13 (0), the data bit (0 / 1 = P01 field LOW / HIGH) and data | CV_CLK_HI = %04x "
          "(P03 field HIGH): P02 / P04 / P05 fields never touched" % (on or 0, clk or 0))
    ops = re.findall(r"(?i)BIT (\w+) FLAGS (\w+)", code)
    allowed = {0x4000: "SCS_ADC", 0x1000: "SCS_DAC", 0x40000: "SCS_ATT strobe", 0x100000: "RXATTS", 0x400: "RXTHRUS"}
    vals = [(o.upper(), sym.get(x.lower(), int(x, 0) if x[0].isdigit() else -1)) for o, x in ops]
    check(vals and all(o in ("SET", "CLR") and v in allowed for o, v in vals), "conv",
          "audit: all %d BIT SET / CLR FLAGS operands are one of %s; FLAG8 (0x10000 / 0x20000) never named; no `FLAGS = ` write "
          "(%d found)" % (len(ops), ", ".join("%X %s" % kv for kv in sorted(allowed.items())), len(re.findall(r"(?im)^FLAGS\s*=", code))))
    check(not re.search(r"(?im)^FLAGS\s*=", code), "conv", "audit: FLAGS is only read (R5 = FLAGS), never assigned as a whole")
    eq = {m.group(1).lower() for m in re.finditer(r"(?im)^\.equ (\w+)", src)}
    labs = [m.group(1).lower() for m in re.finditer(r"(?m)^(\w+):", src)]
    check(not [x for x in labs if x in eq], "conv", "audit: no label has the name of a constant (sasm ignores case: a label cv_dirty "
          "would silently replace .equ CV_DIRTY)")


def conv_run(a, name, extra=(), n=50000000, cpu=True, image=None, rng=None):
    """one runner process -> (Wave, events, status words, stdout lines)"""
    lo, hi = rng or conv_sym(a, name)
    args = ["--image", image or a.var[name], "--pinlog", "--dw", "%x:8" % CV, "-n", str(n), "-q"] + \
           (["--cpu"] if cpu else []) + list(extra)
    ln = run(a.run, args)
    ev = events(ln)
    dw = next((list(map(lambda x: int(x, 16), l.split(":")[1].split())) for l in ln if l.startswith("DW %05x:" % CV)),
              [0] * 8)
    return Wave(ev, lo, hi), ev, dict(zip(CV_WORDS, dw)), ln


def desc(words):
    return ", ".join("%s %0*X" % (k, NBITS[k] // 4, v) for k, v in words)


def route2_cycle(ev):
    return next((e[2] for e in ev if e[0] == "cpu" and (e[1] >> 24) == 2 and ((e[1] >> 4) & 3) == 2), None)


def wave_checks(w, tag, ev, st, rt=True):
    """the proofs that hold for every run of dsp_conv: (b) (c) and the clean waveform"""
    check(not w.viol, "conv", "%s: waveform rules (data only changes while the clock is low; clock idles low; enable / release "
          "with the clock low; no clock without data; one select at a time; select changes only inside the routine "
          "with the clock low; DPI_P02 / P04 / P05 never touched; only LOW / HIGH constants) %s" %
          (tag, "violated: " + "; ".join(w.viol[:3]) if w.viol else "(%d SRU2 writes, %d clock edges)" % (w.nsru, len(w.rises) * 2)))
    check(w.f8_low == 0 and w.f8_bit_clear == 0, "conv", "%s: FLAG8 (RBT_CS_IF) never low in the %d FLAGS states of the log from board_init's first FLAGS write on: never "
          "driven low, value bit never cleared (%d low, %d value-bit-clear)" % (tag, w.nflags, w.f8_low, w.f8_bit_clear))
    check(w.f8_edge_bad == 0 and w.f8_drv_bad == 0 and w.f8_edge > 0, "conv", "%s: FLAG8 driven high at every one of the %d clock edges "
          "and whenever DPI_P01 / P03 are driven (%d bad)" % (tag, w.f8_edge, w.f8_edge_bad + w.f8_drv_bad))
    check(w.pc_bad == 0 and w.sel_pc_bad == 0 and w.nsru > 0, "conv", "%s: all %d SRU2_PIN0 / PBEN0 writes after init and all %d "
          "select / strobe changes (FLAG6 / 7 / 9) come from instructions inside src/conv.inc [pc %06x..%06x] (%d outside)" %
          (tag, w.nsru, w.sel_events, w.lo, w.hi, w.pc_bad + w.sel_pc_bad))
    check(len(w.enables) == len(w.releases) and not w.driven_end and len(w.enables) > 0, "conv",
          "%s: DPI_P01 / P03 are driven only between %d enables and %d releases; inputs at the end of the run" %
          (tag, len(w.enables), len(w.releases)))
    r2 = route2_cycle(ev)
    check(r2 is not None and bool(w.enables) and min(w.enables) > r2, "conv", "%s: the first pin enable (cycle %s) comes after "
          "the first CPU word 02 with route 2 (cycle %s)" % (tag, min(w.enables) if w.enables else None, r2))


def g_conv(a):
    global TAG
    selftest()
    audit(a)
    # ---- dsp_conv, the normal command sequence of the CPU model ---------------------------------------------
    TAG = "dsp_conv: "
    lo, hi = conv_sym(a, "dsp_conv")
    check(0 < lo < hi, "conv", "conv.inc code range from the assembler symbols conv_init / conv_end: %06x..%06x (%d words)" %
          (lo, hi, hi - lo))
    w, ev, st, ln = conv_run(a, "dsp_conv", rng=(lo, hi))
    want = INIT + RXON
    check(w.words() == want and not w.partial, "conv", "(a) normal sequence: the words decoded from the waveform equal ICOM's, in "
          "order, bit for bit: attenuator byte 00 + SCS_ATT strobe, 12 ADC words, 2 DAC words, then receive on "
          "(word 00 bit 22): %d transfers (%s%s)" % (len(w.xfers), desc(w.words()[:3]), " ..." if len(w.xfers) > 3 else ""))
    check(w.strobes == 1 and [k for k, _ in w.words()].count("ATT") == 1, "conv", "(a) SCS_ATT: exactly one strobe, after the "
          "8 bits, no select low during the byte (%d strobes)" % w.strobes)
    wave_checks(w, "normal", ev, st)
    check(st["ERR"] == 0 and st["INITD"] == 1 and st["RXL"] == 1 and st["STATE"] == 0 and st["NW"] == len(want), "conv",
          "status words at the end: no error, init done, receive on, idle, %d words sent (%s)" % (st["NW"], st))
    ms = [min(x) if x else 0 for x in (w.t_hi, w.t_lo, w.t_setup, w.t_hold)]
    check(all(m >= 40 for m in ms) and min(w.t_sel_clk or [0]) >= 40 and min(w.t_clk_sel or [0]) >= 40, "conv",
          "timing in core cycles (ICOM: SPIBAUD 10 = PCLK / 40 = 3.07 MHz, half period 40 cycles [D HWR A-230]): minimum clock high "
          "%d, clock low %d, data set-up before the rising edge %d, hold after the falling edge %d, select low -> first clock "
          "%d, last clock -> select high %d (all >= 40)" % (ms[0], ms[1], ms[2], ms[3], min(w.t_sel_clk or [0]),
                                                           min(w.t_clk_sel or [0])))
    first_rise = min(w.rises) if w.rises else 40000000
    last_rise = w.xfers[len(INIT) - 1][2] if len(w.xfers) >= len(INIT) else first_rise + 1       # end of the init list
    # ---- negative controls: broken copies of the routine must be caught by the same checks -------------------------------
    for tag, what, edits, test in (
            ("neg1", "one data bit wrong (ADC word 001481 sent as 001480)",
             [("conv.inc", ".word 1, 0, 24, 0x001481", ".word 1, 0, 24, 0x001480")],
             lambda w: len(w.words()) == len(want) and [i for i, (x, y) in enumerate(zip(w.words(), want)) if x != y] == [6]),
            ("neg2", "the clock-falling write removed (the next data write then changes data and clock at once)",
             [("conv.inc", "    DM(SRU2_PIN0) = R1          # clock low again, data still the same\n", "")],
             lambda w: any("one write" in v for v in w.viol)),
            ("neg3", "FLAG8 value bit cleared instead of the strobe low",
             [("conv.inc", "    BIT CLR FLAGS CV_F_ATT\n", "    BIT CLR FLAGS F_CS8\n")],
             lambda w: w.f8_low > 0 or w.f8_bit_clear > 0),
            ("neg4", "pins never released",
             [("conv.inc", "cv_pins_off:                    # the clock is low here: the enables LOW first (inputs, pull-ups), then the sources LOW\n    DM(SRU2_PBEN0) = R13\n",
               "cv_pins_off:\n")],
             lambda w: w.driven_end and len(w.enables) != len(w.releases))):
        img = build_variant(a, tag, edits)
        if not img:
            check(False, "conv", "negative control %s: could not build" % tag)
            continue
        wn, _, _, _ = conv_run(a, "dsp_conv", n=50000000, image=img, rng=(lo, hi))
        check(test(wn), "conv", "negative control: a copy with %s is caught (decoded %d words, %d rule violations, FLAG8 low %d, "
              "enables / releases %d / %d)" % (what, len(wn.words()), len(wn.viol), wn.f8_low, len(wn.enables), len(wn.releases)))
    # ---- frame cost ---------------------------------------------------------------------------------------------
    gaps = sorted(set(w.rises + w.falls + w.enables + w.releases))
    spans, t0, tl = [], None, None
    for c in gaps:
        if tl is None or c - tl > 1000:
            if t0 is not None:
                spans.append(tl - t0)
            t0 = c
        tl = c
    spans.append(tl - t0)
    check(max(spans) <= 2000, "conv", "frame budget: %d ticks drove the pins; the longest one takes %d core cycles from its first to its last pin write "
          "(mean %d; limit 2000 = 39 %% of the 5120-cycle frame, on top of the receive chain's ~380)" % (len(spans), max(spans), sum(spans) // len(spans)))
    ins = {}
    for name in ("dsp_rx", "dsp_conv"):
        pts = []
        for n in (60000000, 80000000):
            ln = run(a.run, ["--image", a.var[name], "--cpu", "--iq", "t:1000:-40", "-n", str(n), "-q"])
            o = "\n".join(ln)
            pts.append((int(re.search(r"INSNS=(\d+)", o).group(1)), int(re.search(r"^  00462 r\d+\s+w(\d+)", o, re.M).group(1)) // 2))
        ins[name] = (pts[1][0] - pts[0][0]) / (pts[1][1] - pts[0][1])
    check(ins["dsp_conv"] - ins["dsp_rx"] <= 90, "conv", "frame budget, idle: %.1f instructions per frame in dsp_conv against %.1f in dsp_rx "
          "(difference %.1f; limit 90 = 9 for the idle conv_tick + the automatic level loop of src/rxfeat.inc, about 12 per frame and "
          "200 per block of 4 frames): the sequence is over, route 2, nothing changes" % (ins["dsp_conv"], ins["dsp_rx"], ins["dsp_conv"] - ins["dsp_rx"]))
    # ---- receive off / on, transmit words ignored ----------------------------------------------------------
    tc = "200:%08x,215:%08x,230:%08x,245:%08x" % (W_RXOFF, W_RXON, W_TXON, W_RXON)
    w2, ev2, st2, _ = conv_run(a, "dsp_conv", ["--tcmd", tc], n=65000000, rng=(lo, hi))
    check(w2.words() == INIT + RXON + RXOFF + RXON and not w2.partial, "conv", "(a) word 00 bit 22 off / on: %s then %s; the "
          "transmit change (bit 23) sends nothing because TX_ENABLE = 0: %d transfers" %
          (desc(RXOFF), desc(RXON), len(w2.xfers)))
    wave_checks(w2, "rx off/on", ev2, st2)
    # ---- (d) no route-2 word at all: no CPU model -------------------------------------------------------------
    w0, ev0, st0, _ = conv_run(a, "dsp_conv", n=80000000, cpu=False, rng=(lo, hi))
    check(w0.nsru == 0 and w0.sel_events == 0 and not w0.xfers and not w0.enables and st0["STATE"] == 0 and st0["NW"] == 0
          and st0["INITD"] == 0, "conv", "(d) no word 02 at all (no CPU model, %d FLAGS states): no SRU2 write after init, no select "
          "or strobe change, no pin ever driven, nothing sent, status idle" % w0.nflags)
    check(w0.f8_low == 0 and w0.f8_bit_clear == 0, "conv", "(b) the same run: FLAG8 never low")
    # ---- (d) route 2 left in the middle of the sequence --------------------------------------------------------
    mid_word = 0
    for frac in (0.12, 0.5, 0.9):
        t = first_rise + frac * (last_rise - first_rise)
        wa, eva, sta, _ = conv_run(a, "dsp_conv", ["--pincmd", "%.4f:%08x" % (t / 245760.0, ROUTE1)], n=50000000, rng=(lo, hi))
        cmd = next((e[1] for e in eva if e[0] == "cmd"), None)
        wins = list(zip(wa.enables, wa.releases))
        k = len(wa.words()) - len(want)
        late = (cmd or 0) + 20000                          # the DSP takes the word in the next frame or two
        free_at = not any(r0 <= late < r1 for r0, r1 in wins)
        before = [r1 for r0, r1 in wins if r1 <= late]
        after = [r0 for r0, r1 in wins if r0 > late]
        gap = (after[0] - before[-1]) if after and before else 0
        mid_word += bool(wa.partial)
        ok = (cmd is not None and free_at and not wa.viol and 0 <= k < len(INIT) and wa.words()[:k] == INIT[:k] and
              wa.words()[k:] == want and sta["ERR"] == 2 and sta["STATE"] == 0 and not wa.driven_end)
        check(ok and gap > 100000, "conv", "(d) word 02000090 (route 1) sent at cycle %s, %.0f %% into the sequence: %d complete words "
              "before it (a prefix of ICOM's list), pins released and no clock edge for %d cycles (partial word dropped: %s), then "
              "the next route-2 word of the CPU model restarts the complete sequence (%d words in all), no pin driven at the end, error code 2 left in the status word" %
              (cmd, 100 * frac, k, gap, wa.partial[:1], len(wa.words())))
        check(wa.f8_low == 0 and wa.f8_edge_bad == 0 and wa.f8_drv_bad == 0 and wa.pc_bad == 0, "conv",
              "(b)(c) the same run: FLAG8 never low and high at every edge, all writes from conv.inc")
    check(mid_word >= 1, "conv", "(d) at least one of the three aborts hit the middle of a word (select low, bits missing): "
          "the select was raised and the pins released (%d of 3)" % mid_word)
    # ---- (e) CONV_ENABLE = 0: nothing -----------------------------------------------------------------------
    for name in ("dsp_rx", "dsp_trx"):
        if name not in a.var:
            continue
        TAG = name + ": "
        wn, evn, stn, _ = conv_run(a, name, ["--tcmd", tc], n=65000000, rng=(lo, hi))
        sels = [e for e in evn if e[0] == "pin" and any(sel_state(e[2]))]
        s2 = [e for e in evn if e[0] == "sru"]
        check(wn.nflags > 20 and wn.nsru == 0 and not s2[2:] and not sels and not wn.xfers and not wn.enables, "conv",
              "(e) CONV_ENABLE = 0 with the normal sequence plus word 00 changes and word 02: exactly the 2 SRU2 writes of "
              "board_init (%d seen), no SCS_DAC / SCS_ADC low and no SCS_ATT strobe in %d FLAGS states, no pin driven" %
              (len(s2), wn.nflags))
        check(wn.f8_low == 0 and wn.f8_bit_clear == 0, "conv", "(b) the same run: FLAG8 never low")
        check(stn["STATE"] == 0 and stn["NW"] == 0 and stn["INITD"] == 0, "conv", "(e) status words untouched")
    TAG = "dsp_trxconv: "
    # ---- transmit words, TX_ENABLE = 1 -----------------------------------------------------------------------
    if "dsp_trxconv" in a.var:
        lo2, hi2 = conv_sym(a, "dsp_trxconv")
        # ICOM's order when both bits change in one word 00: the DAC word first, then the ADC words [I 126f7d -> 126306: 12d3e3 / 12d39c, then 12d292 / 12d241].
        # Bit 23 with bit 22 clear is the transmit word of ICOM's CPU [I ICOM_FINDINGS 11.1 item 7]; bits 23 and 22 together are not a transmit state
        # here (tx.inc never transmits then), so conv.inc sends no DAC word for them (the old expectation was INIT + RXON + TXON + TXOFF for word 00C00306)
        tt = "200:%08x,215:%08x" % (W_TXONLY, W_RXON)
        wt, evt, stt, _ = conv_run(a, "dsp_trxconv", ["--tcmd", tt], n=65000000, rng=(lo2, hi2))
        check(wt.words() == INIT + RXON + TXON + RXOFF + TXOFF + RXON and not wt.partial, "conv", "(a) TX_ENABLE = 1: word 00 = %08X (bit 23 up, bit 22 down) then %08X: %s; the DAC "
              "power word comes before the ADC words on both changes (ICOM's order): %d transfers" % (W_TXONLY, W_RXON, " | ".join(desc(x) for x in (TXON, RXOFF, TXOFF, RXON)), len(wt.xfers)))
        wave_checks(wt, "tx on/off", evt, stt)
        tt = "200:%08x,215:%08x" % (W_TXON, W_RXON)
        wo, evo, sto, _ = conv_run(a, "dsp_trxconv", ["--tcmd", tt], n=65000000, rng=(lo2, hi2))
        check(wo.words() == INIT + RXON and not wo.partial, "conv", "(a2) TX_ENABLE = 1: word 00 = %08X (bits 23 and 22 together): no DAC word (not a transmit state), no ADC change: %d transfers" % (W_TXON, len(wo.xfers)))
    TAG = ""
    # ---- guard: FLAG8 not driven high -> abort with an error code -------------------------------------------------
    f8 = build_variant(a, "f8", [("board.inc", "    BIT SET FLAGS F_CS8_OE      # output: starts at the pin level just read high; the value of this write is ignored\n",
                                  "")])
    TAG = "FLAG8-never-driven build: "
    if f8:
        wg, evg, stg, _ = conv_run(a, "dsp_conv", n=100000000, image=f8, rng=(lo, hi))
        drv = [e for e in evg if e[0] == "pin" and flag(e[2], 8)[0]]
        check(not drv and wg.nsru == 0 and wg.sel_events == 0 and not wg.xfers and not wg.enables and stg["ERR"] == 1
              and stg["NW"] == 0 and stg["INITD"] == 0, "conv", "guard: word 02 selects route 2 but FLAG8 is not an output "
              "(rbt_cs patched out): the routine does not start, error code %d in the status word, no SRU2 write, no select "
              "change, no pin driven" % stg["ERR"])
    else:
        check(False, "conv", "guard: could not build the FLAG8 test variant")
    TAG = ""
    # ---- guard: FLAG8 lost in the middle of the sequence (fault injected by a test-only copy) ---------------------------
    lost = build_variant(a, "lost", [("conv.inc", "    IF NE JUMP cv_a_route\n    R5 = FLAGS\n",
                                      "    IF NE JUMP cv_a_route\n    R0 = DM(CV_NW)\n    R1 = 5\n    COMP(R0, R1)\n    IF NE JUMP tst_ok\n"
                                      "    BIT CLR FLAGS 0x20000\ntst_ok:\n    R5 = FLAGS\n")])
    TAG = "FLAG8-lost-after-5-words build: "
    if lost:
        wl, evl, stl, _ = conv_run(a, "dsp_conv", n=50000000, image=lost, rng=(lo, hi))
        k = len(wl.words()) - len(want)
        check(k == 5 and wl.words()[:5] == INIT[:5] and wl.words()[5:] == want and stl["ERR"] == 1 and stl["STATE"] == 0 and
              wl.f8_edge_bad == 0 and not wl.driven_end and not wl.viol, "conv", "guard: FLAG8 stops reading as an output high after 5 "
              "words: the sequence is aborted at the next frame (error code %d), no clock edge follows, the pins are released; the next "
              "route-2 word restarts the complete list (%d words in all)" % (stl["ERR"], len(wl.words())))
    else:
        check(False, "conv", "guard: could not build the FLAG8-lost test variant")
    TAG = ""
    # ---- conv_att ----------------------------------------------------------------------------------------------
    hook = ("conv_cmd:\n    R4 = 0x7D\n    COMP(R6, R4)\n    IF NE JUMP tcv_no\n    R4 = 0xFFFF\n    R4 = R3 AND R4\n"
            "    CALL conv_att\ntcv_no:\n")
    at = build_variant(a, "att", [("conv.inc", "conv_cmd:\n", hook)])
    if at:
        for v, byte, rxatts, rxthru in ((5, 5, 0, 1), (70, 10, 1, 0), (60, 0, 1, 0), (59, 59, 0, 1)):
            TAG = "conv_att(%d): " % v
            wv, evv, stv, _ = conv_run(a, "dsp_conv", ["--tcmd", "200:7D%06x" % v], n=65000000, image=at, rng=(lo, hi))
            fin = [e for e in evv if e[0] == "pin"][-1][2]
            check(wv.words() == INIT + RXON + [("ATT", byte)] and not wv.partial and flag(fin, 10) == (1, rxatts)
                  and flag(fin, 5) == (1, rxthru) and flag(fin, 4) == (1, 0) and not wv.viol, "conv",
                  "ICOM's rule (v < 60: byte v, RXATTS low, RXTHRUS high; v >= 60: byte v - 60, RXATTS high, RXTHRUS low "
                  "[I r1_306.lst 12d0c5..12d0e6]): attenuator byte %02X sent, RXATTS (FLAG10) %d, RXTHRUS (FLAG5) %d, TXFS low" %
                  (byte, rxatts, rxthru))
        TAG = "conv_att(400): "
        wv, evv, stv, _ = conv_run(a, "dsp_conv", ["--tcmd", "200:7D000190"], n=65000000, image=at, rng=(lo, hi))
        check(wv.words() == INIT + RXON and stv["ERR"] == 3 and stv["ATTQ"] == 0, "conv", "a value above 315 is refused (error "
              "code %d), nothing sent" % stv["ERR"])
    else:
        check(False, "conv", "could not build the conv_att test variant")
    TAG = ""
    # ---- the attenuator is held back while transmitting (review 2026-12-08): a value queued during TX goes out only after the
    # transmission has ended (DAC off, receive on, and tx_sample's 24 blocks after TXFS fell), never between the DAC-on and DAC-off words
    if "dsp_trxconv" in a.var:
        atx = build_variant(a, "atttx", [("conv.inc", "conv_cmd:\n", hook)], tx=1)
        TAG = "conv_att during TX: "
        if atx:
            lo3, hi3 = conv_sym(a, "dsp_trxconv")
            tt = "200:%08x,205:7D000005,240:%08x" % (W_TXONLY, W_RXON)
            wx, evx, stx, _ = conv_run(a, "dsp_trxconv", ["--tcmd", tt], n=80000000, image=atx, rng=(lo3, hi3))
            wantx = INIT + RXON + TXON + RXOFF + TXOFF + RXON + [("ATT", 5)]
            kinds = [k for k, _ in wx.words()]
            i_on = len(INIT + RXON)                                     # index of the DAC-on word
            i_off = len(INIT + RXON + TXON + RXOFF)                     # index of the DAC-off word
            t_on = wx.xfers[i_on][2] if len(wx.xfers) > i_off else None
            t_off = wx.xfers[i_off][2] if len(wx.xfers) > i_off else None
            t_att = [x[2] for x, k in zip(wx.xfers, kinds) if k == "ATT"][1:]
            check(wx.words() == wantx and not wx.partial and not wx.viol and t_att and t_off and t_att[0] > t_off, "conv",
                  "word 00 = %08X (transmit) at 200 ms, attenuator value 5 queued at 205 ms, word 00 = %08X at 240 ms: the attenuator "
                  "word (and its RF switch change) comes only after the DAC-off word (cycle %s > %s), none between DAC on (cycle %s) and "
                  "DAC off; words %s" % (W_TXONLY, W_RXON, t_att[0] if t_att else None, t_off, t_on, desc(wx.words()[len(INIT):])))
            check(stx["ERR"] == 0 and stx["ATTQ"] == 0 and stx["STATE"] == 0, "conv", "the held-back value is sent, nothing left queued, "
                  "no error (status %s)" % stx)
        else:
            check(False, "conv", "could not build the conv_att TX test variant")
    TAG = ""
    g_rfgain(a, lo, hi)


def att_values(w):
    """the attenuator values v of the ATT words after the init list and receive on: the byte is v (v < 60) or v - 60: the values of
    the staircase of the level loop are strictly rising, so a byte that falls means 60 more"""
    out, off, last = [], 0, -1
    for k, b in [(k, v) for k, v in w.words()[len(INIT) + len(RXON):] if k == "ATT"]:
        if out and b < last and off == 0:
            off = 60
        out.append(b + off)
        last = b
    return out


def g_rfgain(a, lo, hi):
    """RF gain = ICOM's step attenuator [I 12d0be via 124fa5], driven through conv_att only: word 23 and the automatic level loop
    [I 124f34] (src/rxfeat.inc), on the wires of dsp_conv"""
    global TAG
    # --- word 23: the limit, the value goes to the attenuator once (rr = 100: 74 steps = byte 14 with RXATTS high, RXTHRUS low)
    TAG = "RF gain word 23 rr = 100: "
    w, ev, st, _ = conv_run(a, "dsp_conv", ["--tcmd", "200:23006407"], n=65000000, rng=(lo, hi))
    fin = [e for e in ev if e[0] == "pin"][-1][2]
    check(w.words() == INIT + RXON + [("ATT", 14)] and not w.partial and flag(fin, 10) == (1, 1) and flag(fin, 5) == (1, 0), "conv",
          "word 23 byte 1 = 0x64: steps = trunc(155 x 0.48235) = 74 -> exactly one attenuator word after the init list and receive on: "
          "byte 74 - 60 = 14, RXATTS (FLAG10) high, RXTHRUS (FLAG5) low [I 12d0c5 .. 12d0e6]; words %s" % desc(w.words()[len(INIT) + len(RXON):]))
    wave_checks(w, "rr 100", ev, st)
    TAG = "weak input: "
    w, ev, st, _ = conv_run(a, "dsp_conv", ["--iq", "t:1000:-40"], n=65000000, rng=(lo, hi))
    check(w.words() == INIT + RXON, "conv", "a -40 dBFS tone and RF gain 255: the level loop adds no attenuator word (Q < 0.5 of the reference [I 12507a]): %d words" % len(w.words()))
    # --- the level loop on a strong input (the stimulus is not attenuated by the model: the loop climbs to its limit)
    TAG = "strong input: "
    w, ev, st, ln = conv_run(a, "dsp_conv", ["--iq", "t:1000:-3@300:99999999"], n=100000000, rng=(lo, hi))
    vs = att_values(w)
    fin = [e for e in ev if e[0] == "pin"][-1][2]
    check(len(vs) >= 6 and vs == sorted(vs) and len(set(vs)) == len(vs) and vs[0] >= 3 and vs[-1] == 123 and flag(fin, 10) == (1, 1) and flag(fin, 5) == (1, 0), "conv",
          "a -3 dBFS tone: the automatic level loop raises the attenuator step by step (%d words, values %s .. %s, strictly rising), up to its limit 123 "
          "[I 1250c8] = byte 63 with RXATTS high, RXTHRUS low; the first value is 2 x (10 log10 Q) = 6 steps or more [I 125095..1250c6]" % (
              len(vs), vs[:4], vs[-2:]))
    wave_checks(w, "strong input", ev, st)
    check(st["ERR"] == 0 and st["STATE"] == 0 and st["ATTQ"] == 0, "conv", "the staircase ends idle without an error (status %s)" % st)
    # --- the strong input ends: the peak hold falls 0.02 dB per block after 120 blocks, the value goes back to 0 (byte 00, RXATTS low)
    TAG = "input ends: "
    w, ev, st, ln = conv_run(a, "dsp_conv", ["--iq", "t:1000:-3@300:450"], n=210000000, rng=(lo, hi))
    vs = att_values(w)
    bytes_ = [v for k, v in w.words()[len(INIT) + len(RXON):] if k == "ATT"]
    fin = [e for e in ev if e[0] == "pin"][-1][2]
    check(len(bytes_) >= 8 and bytes_[-1] == 0 and flag(fin, 10) == (1, 0) and flag(fin, 5) == (1, 1) and max(vs) > 100, "conv",
          "the tone runs from 300 to 450 ms: the attenuator climbs to %s and falls back to 0 (last word %02X, RXATTS low, RXTHRUS high), %d attenuator words" % (
              max(vs) if vs else None, bytes_[-1] if bytes_ else -1, len(bytes_)))
    wave_checks(w, "input ends", ev, st)
    TAG = ""
    # --- digital fall-back variants: no attenuator word at all (the pin_* groups check the pins; here the words)
    w, ev, st, _ = conv_run(a, "dsp_rx", ["--tcmd", "200:23006407", "--iq", "t:1000:-3"], n=65000000, rng=(lo, hi))
    check(w.nsru == 0 and not w.xfers, "conv", "dsp_rx (CONV_ENABLE = 0): word 23 rr = 100 and a -3 dBFS tone: no SRU2 write, no word, no select (digital fall-back)")


def build_variant(a, tag, edits, tx=0):
    """a test-only copy of the dsp_conv program (tx = 1: of dsp_trxconv) with text edits [(file in src/, old, new)] -> image path or None"""
    d = os.path.join(tempfile.gettempdir(), "pincheck_%s_%d" % (tag, os.getpid()))
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    atexit.register(shutil.rmtree, d, True)
    src = os.path.join(HERE, "..", "src")
    for f in os.listdir(src):
        if os.path.isfile(os.path.join(src, f)):
            shutil.copy(os.path.join(src, f), d)
    for f, old, new in edits:
        t = open(os.path.join(d, f)).read()
        if old not in t:
            print("     build_variant: pattern not found in %s" % f)
            return None
        open(os.path.join(d, f), "w").write(t.replace(old, new, 1))
    rx = os.path.dirname(a.var["dsp_conv"])
    top = os.path.join(d, "top.asm")
    with open(top, "w") as fh:
        fh.write(".equ TX_ENABLE, %d\n.equ CONV_ENABLE, 1\n.equ C_RECALC, 0\n.equ PROBE, 0\n.include \"%s/rx_tables.inc\"\n" % (tx, rx))
        for f in sorted(os.listdir(rx)):
            if f.endswith("_tables.inc") and f != "rx_tables.inc":
                fh.write('.include "%s/%s"\n' % (rx, f))
        fh.write('.include "%s/dsp_rx.asm"\n' % d)
        fh.write('.include "%s"\n' % os.path.join(src, "c", "cc_stub.asm"))      # C_RECALC = 0: the stub, as build.sh
    py = [sys.executable, "-I", "-B"]
    r = subprocess.run(py + [os.path.join(HERE, "sharc", "mkldr.py"), top, "--kernel", os.path.join(HERE, "..", "src", "boot_kernel.asm"),
                             "-o", os.path.join(d, "x.ldr")], capture_output=True, text=True)
    if r.returncode:
        print("     build_variant: " + r.stderr[-300:])
        return None
    r = subprocess.run(py + [os.path.join(HERE, "mkic553.py"), os.path.join(d, "x.ldr"), "--r1", os.path.join(d, "x_r1.bin"),
                             "--image", os.path.join(d, "x_ic553.bin")], capture_output=True, text=True)
    return os.path.join(d, "x_ic553.bin") if r.returncode == 0 else None



def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", required=True)
    ap.add_argument("--rx", required=True, help="dsp_rx_ic553.bin")
    ap.add_argument("--image", action="append", default=[], help="NAME=FILE: more images for the kernel group")
    ap.add_argument("--variant", action="append", default=[], help="NAME=FILE: dsp_trx / dsp_conv / dsp_trxconv images")
    ap.add_argument("--group", required=True, choices=["kernel", "static", "flags", "handover", "audio", "audio18", "conv"])
    a = ap.parse_args()
    a.var = {"dsp_rx": a.rx}
    a.var.update(tuple(x.split("=", 1)) for x in a.variant)
    a.images = [("dsp_rx", a.rx)] + [tuple(x.split("=", 1)) for x in a.image] + \
               [(k, v) for k, v in a.var.items() if k != "dsp_rx"]
    every = ("dsp_rx", "dsp_trx", "dsp_conv", "dsp_trxconv")
    static = ("dsp_rx", "dsp_trx")
    if a.group == "kernel":
        g_kernel(a)
    elif a.group == "conv":
        g_conv(a)
    else:
        fn, names = {"static": (g_static, static), "flags": (g_flags, static), "handover": (g_handover, every),
                     "audio": (g_audio, every), "audio18": (g_audio18, every)}[a.group]
        over(a, names, fn)
    return 0 if results and all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
