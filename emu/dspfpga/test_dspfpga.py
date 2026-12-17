#!/usr/bin/env python3
"""Emulation tests of the FPGA/DSP probes (main/probes/fpga_cfg, main/probes/dsp_boot) and of the stock
firmware's own FPGA/DSP start-up in the same board model (emu/dspfpga), incl. the trace comparison.
    python3 emu/dspfpga/test_dspfpga.py [test ...]        (in the tools container, after scripts/build.sh)"""
import json, os, re, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, EMU); sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "main", "probes", "dsp_common"))
import rig, stock, dspfpga, dspprobe
from dspfpga import Board, REV

OUT = os.path.join(ROOT, "out")
PR_E_NOCONF, PR_E_HW = 0xBAD00003, 0xBAD00004
PWRS = ("Type PWRS", b"PWRS\r"); FPGA = ("Type FPGA", b"FPGA\r"); DSP = ("Type DSP", b"DSP\r")
NOHOLD = 2


def base(s, want_r0=0, ref=None):
    """checks common to every run: result, no violation anywhere, everything back to idle"""
    b = s.board
    idle, driven = s.pins_idle()
    wr = [c for c in b.flash.cmds if c[0] not in (0x03, 0x9F)]
    r = dict(r0="%08x" % (s.ret() or (0xFFFFFFFF,))[0], violations=b.violations + s.m.violations, pins_idle=idle, still_driven=driven,
             flash_non_read_cmds=wr, ic553_unchanged=b.flash.img == (ref if ref is not None else rig.image()), main_flash_cmds=len(s.m.frames) - s.frames0,
             rails_on_s=round(b.max_rails_s, 3), wdt_max_gap_ms=round(b.wdt["gap"] * 1000, 2), other_ifdsp_words=["%08x" % w for w in b.other_words])
    r["pass"] = bool(s.ret() and s.ret()[0] == want_r0 and not r["violations"] and idle and not wr and r["ic553_unchanged"]
                     and len(s.m.frames) == s.frames0 and not b.other_words and b.wdt["gap"] < 0.030)
    return r


def t_image():
    """the IC553 content decoded from the user's .dat: layout as documented"""
    img = rig.image()
    off, bs = dspfpga.bitstream_of(img)
    r = dict(size=len(img), tags=[img[a:a + 8].decode("latin1") for a in (0x40000, 0x80000, 0x180000)], c5517_sig=img[:2].hex(),
             bitstream_bytes=len(bs), preamble_ff=len(bs) - len(bs.lstrip(b"\xff")), sync_rbf="%02x" % REV[bs.lstrip(b"\xff")[0]],
             expect=dspprobe.expect(img))
    r["pass"] = r["size"] == 0x200000 and r["c5517_sig"] == "09aa" and r["preamble_ff"] == 32 and r["sync_rbf"] == "6a" and r["tags"][2].isdigit()
    return r


def t_step0():
    """step 0 of both probes: a report, not one port/peripheral write by the probe"""
    res = {}
    ok = True
    for name in ("fpga_cfg", "dsp_boot"):
        s = rig.Session(); s.load(name)
        out = s.go((0, 0, 0, 0))
        r = base(s)
        r["probe_port_writes"] = len(s.board._from_probe) - s.board.wdt["cnt"] * 0
        own = [w for i, w in enumerate(s.m.io_writes) if i in s.board._from_probe and not (0xFCFE0000 <= w[1] <= 0xFCFE0004)]
        r["probe_io_writes"] = ["%08x=%x" % (w[1], w[3]) for w in own]
        r["report"] = [l for l in out.splitlines() if l.startswith("before")]
        r["pass"] = r["pass"] and not own and "PWRS=off" in out and "nothing switched" in out
        ok = ok and r["pass"]; res[name] = r
    res["pass"] = ok
    return res


def t_refuse():
    """a wrong word / no second word: nothing switched, respectively rails off again, FPGA untouched"""
    s = rig.Session(); s.load("fpga_cfg")
    out = s.go((2, 0, NOHOLD, 0), [("Type PWRS", b"NOPE\r")])
    r1 = base(s, PR_E_NOCONF); r1["pwrs_ever_on"] = any(e == ("pin", "PWRS 1") for e in s.board.trace)
    s2 = rig.Session(); s2.load("fpga_cfg")
    out2 = s2.go((2, 0, NOHOLD, 0), [PWRS, ("Type FPGA", b"NO\r")])
    r2 = base(s2, PR_E_NOCONF); r2["nconfig_ever_high"] = any(e == ("pin", "RBT_CFG 1") for e in s2.board.trace)
    s3 = rig.Session(); s3.load("fpga_cfg")
    out3 = s3.go((7, 0, 0, 0))
    r3 = base(s3, 0xBAD00002)
    s4 = rig.Session(); s4.load("dsp_boot")
    out4 = s4.go((9, 0, 0, 0))                                      # clean-up step on an idle radio: harmless, ends idle
    r4 = base(s4); r4["pwrs_ever_on"] = ("pin", "PWRS 1") in s4.board.trace
    return dict(wrong_first_word=r1, wrong_second_word=r2, unknown_step=r3, cleanup_step=r4,
                **{"pass": r1["pass"] and not r1["pwrs_ever_on"] and r2["pass"] and not r2["nconfig_ever_high"] and r3["pass"] and "PWRS 1" not in str(s3.board.trace)
                           and r4["pass"] and not r4["pwrs_ever_on"]})


def t_flash_check():
    """fpga_cfg step 1: JEDEC ID, headers, CRC-32 + used length of the four regions = the image; read opcodes only"""
    s = rig.Session(); s.load("fpga_cfg")
    out = s.go((1, 0, 0, 0), [PWRS])
    r = base(s)
    img = rig.image()
    want = [l.split("   (")[0] for l in dspprobe.expect(img)[:5]]
    got = [l for l in out.splitlines() if l.startswith("IC553 region") or l.startswith("IC553 JEDEC")]
    r.update(want=want, got=got, flash_cmds=["%02x %s %d" % (c[0], "-" if c[1] is None else "%06x" % c[1], c[2]) for c in s.board.flash.cmds])
    r["pass"] = r["pass"] and got == want and ("PWRS=off" in out.split("after:")[-1])
    return r


def t_fpga_flash():
    """fpga_cfg step 2 with the watchdog: stock PS sequence from IC553 -> CONF_DONE, the FPGA got exactly the bitstream"""
    s = rig.Session(); s.load("fpga_cfg")
    out = s.go((2, 0, NOHOLD, 0), [PWRS, FPGA])
    r = base(s)
    m = re.search(r"fpga: CONF_DONE=(\d) after (\d+) bytes in (\d+) ms, crc32 ([0-9a-f]{8})", out)
    img = rig.image(); off, bs = dspfpga.bitstream_of(img)
    r.update(line=m.group(0) if m else None, bitstream_bytes=len(bs), fpga_events=[e for e in s.board.trace if e[0] in ("fpga", "rbt", "rspi4")][-8:])
    ok = bool(m) and m.group(1) == "1" and len(bs) <= int(m.group(2)) <= len(bs) + 8 and int(m.group(4), 16) == zlib.crc32(img[off:off + int(m.group(2))])
    r["report_after"] = [l for l in out.splitlines() if l.startswith("after config")]
    r["pass"] = r["pass"] and ok and ("fpga", "user mode") in s.board.trace and "CONF_DONE=1" in r["report_after"][0] and s.board.wdt["cnt"] > 100
    return r


def t_fpga_hold():
    """the hold phase: the FPGA stays configured, `q` ends the probe, FPGA back to reset, rails off"""
    s = rig.Session(); s.load("fpga_cfg")
    out = s.go((2, 0, 0, 0), [PWRS, FPGA], keys_at=("hold: PWRS=on", b"q"))
    r = base(s)
    tr = s.board.trace
    r.update(end=[l for l in out.splitlines() if "stopped by" in l], tail=tr[-14:])
    i_reset = tr.index(("pin", "RBT_CFG 0"), tr.index(("fpga", "user mode"))); i_off = max(i for i, e in enumerate(tr) if e == ("pin", "PWRS 0"))
    r["pass"] = r["pass"] and "console key" in out and "hold: PWRS=on nCONFIG=1 nSTATUS=1 CONF_DONE=1" in out and i_reset < i_off
    return r


def t_fpga_bad():
    """a damaged bitstream in IC553: the FPGA pulls nSTATUS low, the probe stops, reports, resets the FPGA; an erased region: no CONF_DONE"""
    img = bytearray(rig.image()); img[0x180008 + 200000] ^= 0x10
    s = rig.Session(bytes(img)); s.load("fpga_cfg")
    out = s.go((2, 0, NOHOLD, 0), [PWRS, FPGA])
    r1 = base(s, PR_E_HW, bytes(img))
    r1["line"] = [l for l in out.splitlines() if l.startswith("fpga:")]
    r1["pass"] = r1["pass"] and "nSTATUS FELL" in out and "CONF_DONE=0" in out and ("fpga", "user mode") not in s.board.trace
    img2 = bytearray(rig.image()); img2[0x180000:0x200000] = b"\xff" * 0x80000
    s2 = rig.Session(bytes(img2)); s2.load("fpga_cfg")
    out2 = s2.go((2, 0, NOHOLD, 0), [PWRS, FPGA])
    r2 = base(s2, PR_E_HW, bytes(img2))
    r2["line"] = [l for l in out2.splitlines() if l.startswith("fpga:")]
    # (the read wraps to flash address 0 for its last 8 bytes, as stock's 0x80000-byte limit does: the model FPGA rejects them)
    r2["pass"] = r2["pass"] and "CONF_DONE=0 after 524288 bytes" in out2 and ("fpga", "user mode") not in s2.board.trace
    return dict(corrupt=r1, erased=r2, **{"pass": r1["pass"] and r2["pass"]})


def t_fpga_ram():
    """fpga_cfg step 3: bitstream from a RAM image, bit-banged; both bit orders; a damaged image is refused before any pin moves"""
    img = rig.image(); off, bs = dspfpga.bitstream_of(img)
    bs = bs + b"\xff" * (-len(bs) % 4)
    res = {}; ok = True
    for name, data, icom in (("ic553_order", bs, True), ("rbf_order", bytes(REV[x] for x in bs), False)):
        s = rig.Session(); s.load("fpga_cfg")
        s.m.uc.mem_write(0x20800000, dspprobe.mkimg(data, icom))
        out = s.go((3, 0, NOHOLD, 0x20800000), [PWRS, FPGA], max_seconds=1500)
        r = base(s)
        m = re.search(r"fpga: CONF_DONE=(\d) after (\d+) bytes in (\d+) ms", out)
        r.update(line=m.group(0) if m else None, rbt_spi_cmds=[c for c in s.board.flash.cmds if c[0] == 3 and c[1] == 0x180008])
        r["pass"] = r["pass"] and bool(m) and m.group(1) == "1" and ("fpga", "user mode") in s.board.trace and not r["rbt_spi_cmds"]
        ok = ok and r["pass"]; res[name] = r
    s = rig.Session(); s.load("fpga_cfg")
    bad = bytearray(dspprobe.mkimg(bs, True)); bad[5000] ^= 1
    s.m.uc.mem_write(0x20800000, bytes(bad))
    out = s.go((3, 0, NOHOLD, 0x20800000), [PWRS, FPGA])
    r = base(s, PR_E_HW)
    r["nconfig_ever_high"] = ("pin", "RBT_CFG 1") in s.board.trace
    r["pass"] = r["pass"] and "image CRC" in out and not r["nconfig_ever_high"]
    res["bad_crc"] = r
    res["pass"] = ok and r["pass"]
    return res


def t_no_answer():
    """IC553 does not answer (here: a board whose PWRS rail never comes up): reported, nothing else tried"""
    s = rig.Session(); s.load("dsp_boot")
    b = s.board
    edge = b._edge
    def dead(n, old, new):
        if n == "PWRS": b.ev("pin", "PWRS %s (rail dead in this test)" % new); return
        edge(n, old, new)
    b._edge = dead
    out = s.go((1, 0, NOHOLD, 0), [PWRS])
    r = base(s, PR_E_HW)
    r["line"] = [l for l in out.splitlines() if "JEDEC" in l]
    r["pass"] = r["pass"] and "no answer" in out and "Type DSP" not in out and ("pin", "RBT_CFG 1") not in b.trace
    return r


def run_dsp(**kw):
    s = rig.Session(**kw); s.load("dsp_boot")
    out = s.go((1, 0, NOHOLD, 0), [PWRS, DSP])
    return s, out


def t_dsp_boot():
    """dsp_boot step 1 with the watchdog: FPGA, C5517 version frame, SHARC boot with flow control, HSK1, identity words"""
    s, out = run_dsp()
    r = base(s)
    b = s.board
    r["lines"] = [l for l in out.splitlines() if re.match(r"(dv|sharc|ifdsp|summary|fpga):", l)]
    r["sharc_events"] = [e for e in b.trace if e[0] == "sharc"]
    img = rig.image()
    n = b.sharc.need
    r["sharc_stream_ok"] = ("sharc", "boot stream accepted: %d bytes from 040008, crc32 %08x" % (n, zlib.crc32(img[0x40008:0x40008 + n]))) in b.trace
    r["pass"] = (r["pass"] and "summary: FPGA configured, C5517 answered, SHARC started, identity words 6/6" in out and r["sharc_stream_ok"]
                 and 'DV DSP "1.41"' in out and '= "3.06"' in out and out.count('= "3.00"') == 4 and "HSK0 pauses" in out and ("sharc", "running (HSK1 high)") in b.trace)
    return r


def t_dsp_variants():
    """SHARC that never signals HSK1 (takes the whole 0x40000 bytes): the probe clocks exactly the stock amount and ends cleanly; skip bits"""
    s, out = run_dsp(sharc_need=0x50000)
    r = base(s, PR_E_HW)
    rbt = [c for c in s.board.flash.cmds if c[1] == 0x40008]
    r.update(lines=[l for l in out.splitlines() if re.match(r"(sharc|summary):", l)], sharc_read=rbt)
    ok = r["pass"] and rbt and rbt[0][2] == 0x40000 + 4 + 4 * out.count("zzz") + 4 * int(re.search(r"(\d+) HSK0 pauses", out).group(1)) and "stream complete" in out
    s2 = rig.Session(); s2.load("dsp_boot")
    out2 = s2.go((1, 0, NOHOLD, 3), [PWRS, DSP])        # skip both DSPs (when a3 can be passed)
    r2 = base(s2)
    r2["summary"] = [l for l in out2.splitlines() if l.startswith("summary")]
    return dict(no_hsk1=r, skip=r2, **{"pass": bool(ok) and r2["pass"]})


KEEP_PINS = ("PWRS", "RBT_CFG", "DRESD", "DRESDD", "DSP_PD", "SCTXS", "RXS", "VRXS", "URXS", "PSVS")


def normalize(trace):
    """the part of a trace that must be the same for the stock firmware and for the probe: from PWRS on
    to the last identity word; the probe's read-only IC553 check before and its clean-up after are cut"""
    out = []; pre = set(); on = False; user = False
    for kind, text in trace:
        if kind == "pin":
            name = text.split()[0]
            if name not in KEEP_PINS: continue
            if not on:
                if text == "PWRS 1": on = True; out.append(("pins before PWRS", " ".join(sorted(pre)))); out.append((kind, text))
                else: pre.add(text)
                continue
            if text == "PWRS 0" or (user and text == "RBT_CFG 0"): break       # clean-up (stock: its power-off path, not traced here)
            out.append((kind, text))
        elif not on: continue
        elif kind == "rbtcmd":
            if "IC553 03180008" in text or "IC553 03040008" in text: out.append((kind, text))
        elif kind == "fpga":
            if text == "user mode": user = True
            if text.startswith("CONF_DONE") or text == "user mode" or text.startswith("nSTATUS"): out.append((kind, text))
        elif kind == "rspi3" or kind == "sharc": out.append((kind, text))
        elif kind == "dv" and text.startswith("reset released"): out.append((kind, text))
    return out


def t_stock():
    """the stock firmware's own port set-up, FPGA loader, DSP start and identity read run to completion in the model"""
    b = Board(rig.image())
    s, ph = stock.run_all(b)
    v = ph["versions"]
    r = dict(fpga_ret=ph["fpga"]["ret"], versions={k: x.decode("latin1") for k, x in v.items()}, violations=b.violations,
             flash_cmds=["%02x %06x %d" % c for c in b.flash.cmds], unknown_writes=len(s.unknown), virtual_s=round(b.time, 3),
             port_state_after_FUN_2011c458={n: b.pin_out(n) for n in dspfpga.AT_POWER_ON})
    r["pass"] = (r["fpga_ret"] == 1 and v["prog"][:4] == b"3.06" and v["fpga"][:4] == b"3.00" and v["data"][:4] == b"3.00" and not b.violations
                 and all(c[0] == 3 for c in b.flash.cmds) and ("sharc", "running (HSK1 high)") in b.trace)
    t_stock.trace = list(b.trace)
    return r


def t_compare():
    """probe trace == stock trace (pins, RSPI configuration, flash commands, FPGA / SHARC events, RSPI3 words)"""
    if not hasattr(t_stock, "trace"): t_stock()
    s, out = run_dsp()
    a, p = normalize(t_stock.trace), normalize(s.board.trace)
    n = max(len(a), len(p))
    rows = []
    for i in range(n):
        x = a[i] if i < len(a) else ("", ""); y = p[i] if i < len(p) else ("", "")
        rows.append("%-2s %-100s | %s" % ("==" if x == y else "!=", "%s %s" % x, "%s %s" % y))
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "dspfpga_trace_compare.txt"), "w") as f:
        f.write("stock 705E 1.40 (FUN_2011c458, FUN_20119304, FUN_2011d1d4, FUN_2011d328, FUN_2011d3e0, FUN_201195b0 x6)   |   probe dsp_boot step 1\n")
        f.write("\n".join(rows) + "\n\nraw stock trace:\n" + "\n".join("  %s %s" % e for e in t_stock.trace) + "\n\nraw probe trace:\n" + "\n".join("  %s %s" % e for e in s.board.trace) + "\n")
    diff = [r for r in rows if r.startswith("!=")]
    # byte counts, compared separately: both must cover the bitstream / the SHARC stream
    cnt = lambda tr, c: [int(re.search(r"(\d+) data bytes", t).group(1)) for k, t in tr if k == "rbt" and c in t]
    r = dict(events=len(rows), differences=diff, fpga_bytes_stock=cnt(t_stock.trace, "03180008"), fpga_bytes_probe=cnt(s.board.trace, "03180008"),
             sharc_bytes_stock=cnt(t_stock.trace, "03040008"), sharc_bytes_probe=cnt(s.board.trace, "03040008"), table="out/dspfpga_trace_compare.txt")
    r["pass"] = not diff and len(a) > 25
    return r


def t_console_upload():
    """the documented way: blob uploaded with the PC tool's `wb` blocks, started with `go`, result line parsed"""
    sys.path.insert(0, os.path.join(ROOT, "tools", "gdbtool"))
    import svc705
    s = rig.Session()
    class Tr:
        def __init__(self, h): self.h = h
        def write(self, b): self.h.write(b)
        def read(self, n=4096):
            self.h.pump(insns=30000, chunk=3000)
            while self.h.poll_in(): pass
            d = bytes(self.h.rxbuf); self.h.rxbuf.clear(); return d
    lk = svc705.Link(Tr(s.h), timeout=120); lk.sync()
    blob = open(os.path.join(rig.PB, "fpga_cfg.bin"), "rb").read()
    lk.write_mem(rig.USER, blob)
    out = s.go((0, 0, 0, 0))
    r = base(s); r["uploaded"] = s.m.mem(rig.USER, len(blob)) == blob; r["ret"] = s.ret()
    r["pass"] = r["pass"] and r["uploaded"] and "probe fpga_cfg: end, result 00000000" in out
    return r



def t_idle_set():
    """S5: ONE stock idle pin set. (1) the table compiled into the probes (main/probes/common/rails.c) equals the
    model's AT_POWER_ON; (2) the stock port set-up FUN_2011c458(0), executed here, leaves every one of those
    pins as an output at exactly that level; (3) a probe run has them all in place at the instant PWRS rises
    (the model checks that on the PWRS edge) and SCTXS is read on the pin: a line stuck high refuses PWRS"""
    res = {}
    table = {}
    for name in ("dsp_boot", "fpga_cfg"):
        s = rig.Session(); blob = s.load(name)
        t = {}
        for i in range(32):
            port, out, high = struct.unpack_from("<BxHH", blob, s.syms["rails_idle_set"] - rig.USER + 6 * i)
            if not port: break
            for pin, (p, bit) in dspfpga.PINS.items():
                if p == port and out >> bit & 1: t[pin] = high >> bit & 1
            named = sum(1 << bit for pin, (p, bit) in dspfpga.PINS.items() if p == port)
            if out & ~named: t["unnamed P%d %04x" % (port, out & ~named)] = None
        table[name] = t
    res["compiled_table"] = table["dsp_boot"]
    same = table["dsp_boot"] == dspfpga.AT_POWER_ON and table["fpga_cfg"] == dspfpga.AT_POWER_ON
    b = Board(rig.image()); st = stock.Stock(b); st.call("port_init", 0)
    stock_state = {n: b.pin_out(n) for n in dspfpga.AT_POWER_ON}
    res["stock_FUN_2011c458"] = stock_state
    res["stock_differs"] = {n: (stock_state[n], want) for n, want in dspfpga.AT_POWER_ON.items() if stock_state[n] != want}
    res["stock_P7"] = dict(PWRS=b.pin_out("PWRS"), PSVS=b.pin_out("PSVS"))
    s = rig.Session(); s.load("fpga_cfg")
    out = s.go((1, 0, 0, 0), [PWRS])
    r = base(s)
    s2 = rig.Session(); s2.load("fpga_cfg"); s2.board.sctxs_stuck = True
    out2 = s2.go((1, 0, 0, 0), [PWRS])
    r2 = base(s2, PR_E_HW)
    res["sctxs_stuck_high"] = dict(r0=r2["r0"], pwrs_ever_on=("pin", "PWRS 1") in s2.board.trace, line=[l for l in out2.splitlines() if "SCTXS" in l and "refused" in l])
    res["pass"] = bool(same and not res["stock_differs"] and res["stock_P7"] == dict(PWRS=1, PSVS=1) and r["pass"] and ("pin", "PWRS 1") in s.board.trace
                       and r2["pass"] and not res["sctxs_stuck_high"]["pwrs_ever_on"] and res["sctxs_stuck_high"]["line"])
    return res


def bounded_run(name, scenario, args, answers, key=None, power_after=None, session=None, go=None):
    """one run of a booting probe against a SHARC that stalls the boot loop; -> facts about how it ended.
    key: bytes typed when the boot stream starts; power_after: [POWER] pressed that many seconds after it"""
    s = session or rig.Session(); s.load(name)
    b = s.board; b.sharc.scenario = scenario
    mark = {}
    def start(): return b.sharc.state == "boot"
    h = s.h
    h.write(("go 0x%x %s\r" % (rig.USER, " ".join("0x%x" % a for a in args))).encode())
    out = b""
    for wait, typed in answers:
        out += s.until(wait.encode()); h.write(typed)
    r = s.run_until(start, max_seconds=600)
    t_boot = s.m.t()
    if key: h.write(key)
    if power_after is not None: s.power_key(t_boot + power_after)
    out += s.until(b"svc> ", 900)
    s.out = out.decode(errors="replace")
    b.sync()
    on = b.rails_log[-1] if b.rails_log else (0, 0)
    stream = [c for c in b.flash.cmds if c[1] == 0x40008]
    return s, dict(r0="%08x" % (s.ret() or (0xFFFFFFFF,))[0], rails_off=not b.rails, rails_on_s=round(on[1] - on[0], 3),
                   off_after_boot_start_s=round(on[1] - t_boot, 3), boot_bytes_clocked=stream[0][2] if stream else 0,
                   wdt_max_gap_ms=round(b.wdt["gap"] * 1000, 2), violations=b.violations + s.m.violations, pins_idle=s.pins_idle()[0],
                   lines=[l for l in s.out.splitlines() if l.startswith("sharc:") or "stopped by" in l])


def t_boot_bounded():
    """B1: a SHARC that keeps the boot loop from ever finishing. `twice` = HSK0 low twice after every word (the
    reviewer's scenario: no word is ever counted), `slow` = HSK0 low for 0.4 s after every word. The loop must end
    by its own bounds, by q, by [POWER] and by the time limit (5 s), with the rails off and the watchdog fed."""
    L5 = 5 << 8 | NOHOLD
    res = {}
    for tag, scen, a2, key, pwr, want_by, max_off in (
            ("twice_own_bound", "twice", L5, None, None, None, 5.0),            # ends by SHARC_MAX_PAUSES (or the limit)
            ("twice_q", "twice", L5, b"q", None, "console key", 0.35),
            ("twice_power", "twice", L5, None, 0.0, None, 2.6),                  # (the pause bound may end it before the 2 s of the key)
            ("slow_limit_5s", "slow", L5, None, None, "time limit", 5.4),
            ("slow_q", "slow", L5, b"q", None, "console key", 0.35),
            ("slow_power", "slow", L5, None, 0.0, "[POWER] held 2 s", 2.6)):
        s, r = bounded_run("dsp_boot", scen, (1, 0, a2, 0), [PWRS, DSP], key, pwr)
        ok = (r["r0"] == "%08x" % PR_E_HW and r["rails_off"] and r["pins_idle"] and not r["violations"] and r["wdt_max_gap_ms"] < 30
              and r["off_after_boot_start_s"] <= max_off and r["boot_bytes_clocked"] <= 4 * (0x4000 + 0x400) + 8
              and (want_by is None or any(want_by in l for l in r["lines"])) and "summary: FPGA configured" in s.out and "SHARC NOT started" in s.out)
        r["pass"] = bool(ok); res[tag] = r
    res["pass"] = all(v["pass"] for v in res.values())
    return res


def t_rails_quiet():
    """S1: while PWRS is on the probe never calls the SD log and never stops the watchdog (both are violations
    in the model for every test); the lines reach the SD log after the rails are off; a host that stops reading
    the console cannot stall the probe: lines are skipped, counted, and still in the RAM log"""
    s = rig.Session(); s.load("dsp_boot")
    out = s.go((1, 0, NOHOLD, 0), [PWRS, DSP])
    r = base(s)
    from usbmodel import rig as urig
    ring = urig.ram_log(s.m)
    deferred = [l for l in ring.splitlines() if "] @" in l]
    r.update(sd_log_calls_total=s.board.sd_calls, deferred_lines_written_after_rails_off=len(deferred), sample=deferred[:3])
    ok = r["pass"] and len(deferred) >= 8 and any("sharc:" in l for l in deferred) and any("summary:" in l for l in deferred)
    # host stops reading during the hold phase (60 s limit, about 10 KB of reports against a 4 KB queue):
    # the probe must run on and end by itself; the host reads again when the rails are off
    s2 = rig.Session(); s2.load("fpga_cfg")
    h = s2.h
    h.write(("go 0x%x 2 0 0x%x 0\r" % (rig.USER, 60 << 8)).encode())
    o = s2.until(b"Type PWRS"); h.write(b"PWRS\r"); o += s2.until(b"Type FPGA"); h.write(b"FPGA\r"); o += s2.until(b"hold: PWRS=on")
    t0 = s2.m.t()
    res = s2.run_until(lambda: not s2.board.rails, max_seconds=900, read=False)
    t_off = s2.m.t()
    o += s2.until(b"svc> ")
    s2.out = o.decode(errors="replace")
    r2 = base(s2)
    rlog = s2.m.mem(s2.ret()[1], 0x4000).rstrip(b"\0").decode(errors="replace")
    r2.update(ended=res, rails_on_s=round(s2.board.max_rails_s, 2), skipped_line=[l for l in s2.out.splitlines() if "console lines were skipped" in l],
              hold_reports_in_ram_log=rlog.count("hold: PWRS=on"), hold_reports_on_console=s2.out.count("hold: PWRS=on"))
    ok2 = (r2["pass"] and res == "until" and 59.0 < r2["rails_on_s"] < 61.5 and r2["skipped_line"] and r2["hold_reports_in_ram_log"] >= 25
           and r2["hold_reports_on_console"] < r2["hold_reports_in_ram_log"] and "stopped by: time limit" in s2.out)
    return dict(sd_deferred=r, host_not_reading=r2, **{"pass": bool(ok and ok2)})


def t_no_wdt_refused():
    """S2: every step that can switch PWRS refuses options bit 0 (no watchdog): bad00002, no question, PWRS never on"""
    res = {}; ok = True
    for name, step in (("fpga_cfg", 1), ("fpga_cfg", 2), ("fpga_cfg", 3), ("dsp_boot", 1)):
        s = rig.Session(); s.load(name)
        out = s.go((step, 0, 1, 0))
        r = base(s, 0xBAD00002)
        r["asked"] = "Type PWRS" in out; r["pwrs_ever_on"] = ("pin", "PWRS 1") in s.board.trace
        r["pass"] = r["pass"] and not r["asked"] and not r["pwrs_ever_on"] and "watchdog" in out
        ok = ok and r["pass"]; res["%s_%d" % (name, step)] = r
    s = rig.Session(); s.load("dsp_boot")
    out = s.go((9, 0, 1, 0))                                         # the clean-up step switches nothing on: allowed
    r = base(s); r["pwrs_ever_on"] = ("pin", "PWRS 1") in s.board.trace
    res["cleanup_step_9"] = r
    res["pass"] = ok and r["pass"] and not r["pwrs_ever_on"]
    return res


def t_wdt_pwrs():
    """S10: the watchdog with PWRS on. dsp_boot in its hold phase (FPGA + both DSPs running), then (a) pr_poll
    replaced by an endless loop, (b) by an undefined instruction: no feed -> reset within one period (131 ms),
    all pins inputs = PWRS off"""
    res = {}
    for tag, word in (("hang", 0xEAFFFFFE), ("crash", 0xE7F000F0)):
        s = rig.Session(); s.load("dsp_boot")
        h = s.h; b = s.board
        h.write(("go 0x%x 1 0 0 0\r" % rig.USER).encode())
        o = s.until(b"Type PWRS"); h.write(b"PWRS\r"); o += s.until(b"Type DSP"); h.write(b"DSP\r"); o += s.until(b"hold: PWRS=on")
        a = s.syms["pr_poll"]
        s.m.uc.mem_write(a, struct.pack("<I", word))
        try: s.m.uc.ctl_remove_cache(a, a + 4)
        except Exception: pass
        t0 = s.m.t(); on_before = b.rails and b.sharc.state == "running"
        try: end = s.run_until(b.wdt_check, max_seconds=5, warp_us=60)
        except Exception as e: end = "exception %s" % e
        b.sync()
        dt = (b.wdt["reset_at"] or 9e9) - t0
        tail = bytes(h.rxbuf[-200:]).decode(errors="replace")
        r = dict(ended=end, rails_on_before=on_before, reset_after_ms=round(dt * 1000, 1), rails_after=b.rails, pwrs_pin=b.pin_out("PWRS"),
                 driven_after=[n for n in dspfpga.PINS if b.pin_out(n) is not None], fault_line="FAULT" in tail, violations=b.violations)
        r["pass"] = bool(on_before and dt < 0.140 and not b.rails and not r["driven_after"] and not b.violations and (tag == "hang" or r["fault_line"]))
        res[tag] = r
    res["pass"] = all(v["pass"] for v in res.values())
    return res


def t_entry_checks():
    """S7 + nits: a probe loaded at another address refuses (bad00002) before any absolute access; a clock tree
    other than the boot stage's (FRQCR) refuses with nothing touched; the start line names probe + build;
    the time limit is capped at 600 s while PWRS is on; SHARC skipped = no hold phase; a SHARC whose HSK1 is low
    before the first word is not reported as started; DCLK continues after CONF_DONE"""
    res = {}
    def own_writes(s):
        return ["%08x=%x" % (w[1], w[3]) for i, w in enumerate(s.m.io_writes) if i in s.board._from_probe and not (0xFCFE0000 <= w[1] <= 0xFCFE0004)]
    s = rig.Session(); s.load("dsp_boot", addr=0x20200000)
    s.m.uc.mem_write(rig.USER, b"\0" * 0x8000)
    out = s.go((1, 0, 0, 0), addr=0x20200000)
    res["loaded_elsewhere"] = dict(ret=s.ret() and "%08x" % s.ret()[0], probe_output="probe dsp_boot" in out, writes=own_writes(s),
                                   pwrs=("pin", "PWRS 1") in s.board.trace)
    ok = s.ret() and s.ret()[0] == 0xBAD00002 and not res["loaded_elsewhere"]["probe_output"] and not res["loaded_elsewhere"]["writes"] and not s.m.violations
    s = rig.Session(); s.load("dsp_boot"); s.m.io[0xFCFE0010] = 0x1035
    out = s.go((1, 0, 0, 0))
    res["frqcr_1035"] = dict(ret=s.ret() and "%08x" % s.ret()[0], line=[l for l in out.splitlines() if "FRQCR" in l], writes=own_writes(s), asked="Type PWRS" in out)
    ok = ok and s.ret()[0] == PR_E_HW and res["frqcr_1035"]["line"] and not res["frqcr_1035"]["writes"] and not res["frqcr_1035"]["asked"]
    s = rig.Session(); s.load("fpga_cfg")
    h = s.h
    h.write(("go 0x%x 2 0 0x%x 0\r" % (rig.USER, 5000 << 8)).encode())
    o = s.until(b"Type PWRS"); h.write(b"PWRS\r"); o += s.until(b"Type FPGA"); h.write(b"FPGA\r"); o += s.until(b"hold: PWRS=on")
    t_end = s.u32("t_end"); now_ms = struct.unpack("<I", s.m.mem(s.m.syms["ms_acc"], 4))[0]   # the runtime's deadline / the SVC clock (ms)
    post_bits = s.board.fpga.post
    h.write(b"q"); o += s.until(b"svc> "); s.out = o.decode(errors="replace")
    start = [l for l in s.out.splitlines() if "start a0=" in l]
    res["limit_cap"] = dict(asked_s=5000, t_end_ms=t_end, start_line=start, post_conf_done_clock_bits=post_bits)
    res["limit_cap"]["seconds_left_at_hold"] = round(((t_end - now_ms) & 0xFFFFFFFF) / 1000.0, 1)
    ok = ok and base(s)["pass"] and 590 < res["limit_cap"]["seconds_left_at_hold"] <= 600.5 and post_bits >= 4000 and start and " build " in start[0]
    s = rig.Session(); s.load("dsp_boot")
    out = s.go((1, 0, 0, 2))                                            # skip the SHARC, hold NOT disabled: refused before anything
    r = base(s, 0xBAD00002)
    res["skip_sharc_with_hold"] = dict(r0=r["r0"], line=[l for l in out.splitlines() if "no hold phase" in l], asked="Type PWRS" in out,
                                       pwrs_ever_on=("pin", "PWRS 1") in s.board.trace)
    ok = ok and r["pass"] and res["skip_sharc_with_hold"]["line"] and not res["skip_sharc_with_hold"]["asked"] and not res["skip_sharc_with_hold"]["pwrs_ever_on"]
    s = rig.Session(); s.load("dsp_boot")
    out = s.go((1, 0, NOHOLD, 2), [PWRS, DSP])                          # skip the SHARC + no hold: allowed, ends by itself
    r = base(s)
    res["skip_sharc_no_hold"] = dict(r0=r["r0"], held="hold: PWRS=on" in out)
    ok = ok and r["pass"] and not res["skip_sharc_no_hold"]["held"]
    s = rig.Session(); s.load("dsp_boot"); s.board.sharc.hsk1 = lambda: 0      # HSK1 low from the start
    out = s.go((1, 0, NOHOLD, 0), [PWRS, DSP])
    r = base(s, PR_E_HW)
    res["hsk1_low_at_once"] = dict(r0=r["r0"], lines=[l for l in out.splitlines() if l.startswith(("sharc:", "summary:"))],
                                   run_select_sent=any("020000a0" in t for k, t in s.board.trace if k == "rspi3"))
    ok = ok and r["pass"] and "SHARC NOT started" in out and "not a boot" in out and not res["hsk1_low_at_once"]["run_select_sent"]
    res["pass"] = bool(ok)
    return res


TESTS = dict(image=t_image, step0=t_step0, refuse=t_refuse, flash_check=t_flash_check, fpga_flash=t_fpga_flash, fpga_hold=t_fpga_hold, fpga_bad=t_fpga_bad,
             fpga_ram=t_fpga_ram, no_answer=t_no_answer, dsp_boot=t_dsp_boot, dsp_variants=t_dsp_variants, stock=t_stock, compare=t_compare,
             console_upload=t_console_upload, idle_set=t_idle_set, boot_bounded=t_boot_bounded, rails_quiet=t_rails_quiet,
             no_wdt_refused=t_no_wdt_refused, wdt_pwrs=t_wdt_pwrs, entry_checks=t_entry_checks)

if __name__ == "__main__":
    which = sys.argv[1:] or list(TESTS)
    rig.build()
    RES = {}
    for n in which:
        t0 = time.time()
        try: r = TESTS[n]()
        except Exception:
            import traceback
            r = dict(error=traceback.format_exc(), **{"pass": False})
        r["host_seconds"] = round(time.time() - t0, 1)
        RES[n] = r
        print(("PASS " if r.get("pass") else "FAIL ") + "dspfpga/" + n + " " + json.dumps(r, indent=1, default=str)); sys.stdout.flush()
    os.makedirs(OUT, exist_ok=True)
    json.dump(RES, open(os.path.join(OUT, "emu_dspfpga.json"), "w"), indent=1, default=str)
    print("TOTAL dspfpga: %d/%d passed" % (sum(bool(r.get("pass")) for r in RES.values()), len(RES)))
    sys.exit(0 if all(r.get("pass") for r in RES.values()) else 1)
