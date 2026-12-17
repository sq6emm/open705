#!/usr/bin/env python3
"""Emulation tests of the bootloader's start code at flash offset 0 (main/bootloader/start/) and of the packed images.

    python3 emu/test_bootloader.py [test ...]     (tools container, after scripts/build.sh)

Flash under test = the user's dump with flash[0:0x100000] replaced by out/open705_bootloader.bin
(nothing of ICOM's in block 0). The CPU starts at the reset vector 0x18000000.
The reference for the hardware bring-up is ICOM's own stage (inputs/bootstrap_stock.bin) run in the
SAME emulator: both are traced (every peripheral read/write + every CP15 write) and compared."""
import bisect, json, os, struct, sys, time, zlib
from testlib import *
from icom_rza1_decode import lzss_decompress
import svcemu
import mkbl
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import *

RES = {}
BL_IMG = os.path.join(OUT, "open705_bootloader.bin")
BOOT_BIN = os.path.join(BUILD, "boot.bin")
BOOT_SYM = os.path.join(BUILD, "boot.sym")
SVC_BIN = os.path.join(BUILD, "svc.bin")
HANDOFF_MAGIC = 0x4F373035                  # r0 at the jump into the body ("O705")


def boot_syms():
    return svcemu.load_syms(BOOT_SYM)


def bl_flash(image=None):
    """16 MiB flash: the real dump, with the 1 MiB bootloader region replaced by our image"""
    f = bytearray(rd(os.path.join(IN, "dump1.bin")))
    img = rd(BL_IMG) if image is None else image
    assert len(img) == mkbl.REGION_LEN
    f[0:mkbl.REGION_LEN] = img
    return bytes(f)


def bl_machine(flash, files=None, card=True, **kw):
    img = mk_sd(files or {}) if card else None
    m = Machine(flash, SDCard(img) if card else None, syms(), usb=False, boot_ccnt_ret=boot_syms()["ccnt_ret"], **kw)
    return m


def idle(m):
    a = m.syms["main_loop_running"]
    return lambda: struct.unpack("<I", m.mem(a, 4))[0] == 1


def write_cmds(m):
    """SPI flash command frames that modify the chip (WREN, WRSR, block erase, page program, ...)"""
    return sorted({"%02x" % fr[0] for fr in m.frames if fr[0] not in (0x05, 0x9F, 0x03)})


def flash_untouched(m, fl):
    return dict(flash_16M_identical=m.flash_now() == fl, erased=[hex(a) for a in m.erased], programmed=len(m.programmed),
                modifying_flash_cmds=write_cmds(m), all_flash_cmds=sorted({"%02x" % fr[0] for fr in m.frames}))


def untouched_ok(c):
    return c["flash_16M_identical"] and not c["erased"] and not c["programmed"] and not c["modifying_flash_cmds"]


# ------------------------------------------------------------------ tracing
def cp15_trace(m, out):
    """record every CP15 write (MCR p15) executed before the body is entered: (pc-less) (opc1,crn,crm,opc2,value)"""
    uc = m.uc

    def hook(uc_, addr, size, ud):
        if m.phase != "boot": return
        insn = struct.unpack("<I", uc_.mem_read(addr, 4))[0]
        if (insn & 0x0F100F10) == 0x0E000F10 and (insn >> 28) == 0xE:
            rt = (insn >> 12) & 0xF
            out.append(((insn >> 21) & 7, (insn >> 16) & 0xF, insn & 0xF, (insn >> 5) & 7, uc_.reg_read(UC_ARM_REG_R0 + rt)))
    return uc.hook_add(UC_HOOK_CODE, hook)


def traced_boot(flash, own, **kw):
    """run from reset to the first instruction of the image at 0x20005000; returns the machine + traces"""
    sr = kw.pop("sr", None)
    if own: m = Machine(flash, None, syms(), usb=False, boot_ccnt_ret=boot_syms()["ccnt_ret"], **kw)
    else: m = Machine(flash, None, syms(), usb=False, **kw)
    if sr is not None: m.sr = sr
    m.trace = []
    cp = []
    cp15_trace(m, cp)
    m.stop_at["app"] = True
    r = m.run(max_seconds=900)
    uc = m.uc
    st = dict(run=r, phase=m.phase, pc=uc.reg_read(UC_ARM_REG_PC), sp=uc.reg_read(UC_ARM_REG_SP), cpsr=uc.reg_read(UC_ARM_REG_CPSR),
              r0=uc.reg_read(UC_ARM_REG_R0), r1=uc.reg_read(UC_ARM_REG_R1),
              sctlr=uc.reg_read(UC_ARM_REG_C1_C0_2) if False else None,
              pagetable=sha(m.mem(0x20000000, 0x4000)), iokeep_flag=m.mem(0x20004F20, 1)[0],
              led=m.led(), image=sha(m.mem(0x20005000, os.path.getsize(SVC_BIN))), violations=list(m.violations),
              flash_frames=[(c, a, n) for c, a, n, ph in m.frames], sb=dict(m.sb), io=dict(m.io))
    return m, m.trace, cp, st


def stock_flash():
    """the reference: ICOM's own boot stage in block 0; the marker block is erased, so it loads the main image
    at 0x010000 - which is our body (same format: csz, osz, LZSS stream)"""
    f = bytearray(bl_flash())
    f[0:0x10000] = rd(os.path.join(IN, "bootstrap_stock.bin"))
    assert f[0xBF0000:0xBF0010] == b"\xff" * 16
    return bytes(f)


def fmt(e):
    return "%s %08x/%d = %x" % e


def first_diff(a, b):
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y: return i
    return None if len(a) == len(b) else min(len(a), len(b))


SCEN = dict(
    cold=dict(),                                             # power-on / pin reset: DSFR = 0
    wake_pwrk_held=dict(dsfr=0x8400, pwrk=lambda t: 0),      # deep-standby wake by POWER (IOKEEP set), key still down
    wake_pwrk_released=dict(dsfr=0x0400, pwrk=lambda t: 1),
    qe_clear=dict(sr=0x00),                                  # flash status register without QE (blank chip)
)


def t_bl_reg_trace():
    """same hardware register accesses and CP15 writes, in the same order, as ICOM's stage in the same emulator"""
    res = dict(scenarios={})
    ok = True
    for name, kw in SCEN.items():
        ms, ts, cs, ss = traced_boot(stock_flash(), False, **dict(kw))
        mo, to, co, so = traced_boot(bl_flash(), True, **dict(kw))
        d_io, d_cp = first_diff(ts, to), first_diff(cs, co)
        wr_s = [e for e in ts if e[0] == "w"]; wr_o = [e for e in to if e[0] == "w"]
        s = dict(stock_reached_image=ss["phase"] == "svc", own_reached_image=so["phase"] == "svc",
                 io_accesses=(len(ts), len(to)), io_writes=(len(wr_s), len(wr_o)), cp15_writes=(len(cs), len(co)),
                 io_identical=ts == to, cp15_identical=cs == co,
                 first_io_diff=None if d_io is None else dict(index=d_io, stock=fmt(ts[d_io]) if d_io < len(ts) else None, own=fmt(to[d_io]) if d_io < len(to) else None),
                 first_cp15_diff=None if d_cp is None else dict(index=d_cp, stock=cs[d_cp] if d_cp < len(cs) else None, own=co[d_cp] if d_cp < len(co) else None),
                 same_sp=ss["sp"] == so["sp"], same_cpsr=ss["cpsr"] == so["cpsr"], sp=hex(so["sp"]), cpsr=hex(so["cpsr"]),
                 same_pagetable=ss["pagetable"] == so["pagetable"], same_iokeep_flag=ss["iokeep_flag"] == so["iokeep_flag"],
                 same_led=ss["led"] == so["led"], led=so["led"], same_image_in_ram=ss["image"] == so["image"],
                 same_spibsc_regs=ss["sb"] == so["sb"], same_port_cpg_regs=ss["io"] == so["io"],
                 same_flash_frames=ss["flash_frames"] == so["flash_frames"], flash_frames=["%02x" % f[0] for f in so["flash_frames"]],
                 r0=(hex(ss["r0"]), hex(so["r0"])), r1_own=hex(so["r1"]),
                 violations=(ss["violations"], so["violations"]))
        # the ONLY intentional difference: the hand-over registers (stock r0 = 0x20005000; ours r0 = magic, r1 = header)
        s["handoff_ok"] = ss["r0"] == 0x20005000 and so["r0"] == HANDOFF_MAGIC and so["r1"] == 0x18000000 + mkbl.HDR_OFF
        s["pass"] = bool(s["stock_reached_image"] and s["own_reached_image"] and s["io_identical"] and s["cp15_identical"] and s["same_sp"]
                         and s["same_cpsr"] and s["same_pagetable"] and s["same_iokeep_flag"] and s["same_led"] and s["same_image_in_ram"]
                         and s["same_spibsc_regs"] and s["same_port_cpg_regs"] and s["same_flash_frames"] and s["handoff_ok"]
                         and not ss["violations"] and not so["violations"] and len(ts) > 50 and len(cs) > 10)
        if name == "cold":
            res["write_list_own"] = [fmt(e) for e in wr_o]
            res["cp15_list_own"] = ["p15,%d,c%d,c%d,%d = %08x" % e for e in co if not (e[1] == 7 and e[2] in (6, 10, 14))]
            res["cp15_setway_ops"] = len([e for e in co if e[1] == 7 and e[2] in (6, 10, 14)])
        ok &= s["pass"]
        res["scenarios"][name] = s
    res["wake_led_lit"] = res["scenarios"]["wake_pwrk_held"]["led"] is True and res["scenarios"]["wake_pwrk_released"]["led"] is False
    res["qe_path_taken"] = "01" in res["scenarios"]["qe_clear"]["flash_frames"] and "01" not in res["scenarios"]["cold"]["flash_frames"]
    res["pass"] = bool(ok and res["wake_led_lit"] and res["qe_path_taken"])
    return res


# ------------------------------------------------------------------ boot
def t_bl_boot():
    """reset vector -> our start code -> body in RAM -> SD log says it was started by the start code in block 0"""
    fl = bl_flash()
    boot_bin = rd(BOOT_BIN); svc = mkbl.pad_body(rd(SVC_BIN))
    hdr = mkbl.parse(fl[:mkbl.REGION_LEN])
    m = bl_machine(fl)
    # instruction cost of the start code, per function of the RAM stage (+ the XIP part as one item)
    bs = boot_syms()
    names = sorted((a, n) for n, a in bs.items() if 0x20004000 <= a < 0x20005000)
    addrs = [a for a, n in names]
    cost = {}

    def count(uc, addr, size, ud):
        if m.phase != "boot": return
        if addr < 0x20000000: k = "xip"
        else:
            i = bisect.bisect_right(addrs, addr) - 1
            k = names[i][1] if i >= 0 else "?"
        cost[k] = cost.get(k, 0) + 1
    h = m.uc.hook_add(UC_HOOK_CODE, count)
    m.stop_at["app"] = True
    r0 = m.run(max_seconds=600)
    m.uc.hook_del(h)
    entry = dict(m.entry_state)
    regs = dict(r0=m.uc.reg_read(UC_ARM_REG_R0), r1=m.uc.reg_read(UC_ARM_REG_R1))
    m.stop_at["app"] = False
    r = m.run(until=idle(m), max_seconds=600)
    t1 = m.t()
    m.run(until=lambda: m.t() > t1 + 4.5, max_seconds=120)
    log = sd_read(m.card.img, "OPEN705/LOG.TXT") or b""
    lines = log.decode(errors="replace").splitlines()
    edges = [e for e in m.led_log if e[0] > t1]
    ledcode = struct.unpack("<i", m.mem(m.syms["led_cur_code"], 4))[0]
    res = dict(run=(r0, r), entry=dict(sp=hex(entry["sp"]), cpsr=hex(entry["cpsr"]), r0=hex(regs["r0"]), r1=hex(regs["r1"])),
               header=hdr, image_bytes=dict(start_code=len(boot_bin), body=len(svc), body_compressed=hdr["body_csz"], region=mkbl.REGION_LEN),
               block0_starts_with_our_code=fl[:mkbl.HDR_OFF] == boot_bin[:mkbl.HDR_OFF],
               block0_has_icom_tag=TAG in fl[:0x10000] or b"SX4075" in fl[:mkbl.BODY_OFF],
               block0_after_start_code_is_ff=fl[len(boot_bin):mkbl.BODY_OFF] == b"\xff" * (mkbl.BODY_OFF - len(boot_bin)),
               block0_equals_icom_stage=fl[:0x10000] in (rd(os.path.join(IN, "bootstrap_stock.bin")), rd(os.path.join(IN, "bootstrap_705ab.bin"))),
               image_loaded_ok=m.mem(0x20005000, m.syms["__blsvc_end"] - 0x20005000) == svc[:m.syms["__blsvc_end"] - 0x20005000],   # code + constants (.data changes at run time)
               log_lines=lines, started_line=[l for l in lines if "started by the start code" in l],
               led_code=ledcode, led_edges_in_4_5s=len(edges),
               start_code_insns=dict(sorted(cost.items(), key=lambda kv: -kv[1])), start_code_insns_total=sum(cost.values()),
               sd_fsck=sd_fsck(m.card.img), violations=m.violations, **flash_untouched(m, fl))
    res["pass"] = bool(r0 == "stop" and r == "until" and res["image_loaded_ok"] and res["block0_starts_with_our_code"]
                       and not res["block0_has_icom_tag"] and not res["block0_equals_icom_stage"] and res["block0_after_start_code_is_ff"]
                       and entry["sp"] == 0x2084B000 and (entry["cpsr"] & 0x1FF) == 0x1D3
                       and regs["r0"] == HANDOFF_MAGIC and regs["r1"] == 0x18000000 + mkbl.HDR_OFF
                       and any("started by the start code in flash block 0" in l and hdr["version"] in l for l in lines)
                       and hdr["version"].startswith(BL_TEXT + " ")
                       and b"main loop" in log and ledcode == 4 and 15 <= len(edges) <= 20
                       and not m.violations and untouched_ok(res) and res["sd_fsck"][0] == 0
                       and hdr["body_len"] == len(svc) and hdr["body_crc"] == zlib.crc32(svc) & 0xFFFFFFFF)
    return res


def t_bl_no_flash_writes():
    """normal boot incl. 6 s of main loop: nothing below 0x100000 and nothing at all in flash is written; no SD needed either"""
    res = {}
    ok = True
    for name, card in (("with_sd", True), ("no_sd", False)):
        fl = bl_flash()
        m = bl_machine(fl, card=card)
        r = m.run(until=idle(m), max_seconds=600)
        t1 = m.t()
        m.run(until=lambda: m.t() > t1 + 6.0, max_seconds=120)
        c = flash_untouched(m, fl)
        c.update(run=r, bootloader_region_identical=m.flash_now()[:mkbl.REGION_LEN] == fl[:mkbl.REGION_LEN], violations=m.violations,
                 smwdr_written=0x40 in m.sb, uc_flash_identical=bytes(m.uc.mem_read(0x18000000, 0x1000000)) == fl)
        c["pass"] = bool(r == "until" and untouched_ok(c) and c["bootloader_region_identical"] and not m.violations
                         and not c["smwdr_written"] and c["uc_flash_identical"])
        ok &= c["pass"]; res[name] = c
    res["pass"] = ok
    return res


# ------------------------------------------------------------------ refusal of a damaged image
def led_pattern(m, t0, t1):
    """[(on_seconds, off_seconds), ...] of the LED between t0 and t1 (rounded to 10 ms)"""
    ev = [e for e in m.led_log if t0 <= e[0] <= t1]
    out = []
    for i in range(0, len(ev) - 2, 1):
        if ev[i][1] == 1 and ev[i + 1][1] == 0 and ev[i + 2][1] == 1:
            out.append((round(ev[i + 1][0] - ev[i][0], 2), round(ev[i + 2][0] - ev[i + 1][0], 2)))
    return out


def refused(image, secs=12.0):
    fl = bl_flash(image)
    m = bl_machine(fl, card=False)
    m.trace = []
    r = m.run(until=lambda: m.phase != "boot" or m.t() > secs, max_seconds=300)
    pat = led_pattern(m, 0, secs)
    longs = [i for i, p in enumerate(pat) if p[0] >= 0.9]
    shorts = [longs[i + 1] - longs[i] - 1 for i in range(len(longs) - 1)]
    wr = sorted({"%08x" % e[1] for e in m.trace if e[0] == "w"})
    c = dict(run=r, never_entered_body=m.phase == "boot", virtual_seconds=round(m.t(), 2), led_pattern_first=pat[:8],
             long_flashes=len(longs), short_flashes_between_longs=sorted(set(shorts)), violations=m.violations,
             pc=hex(m.uc.reg_read(UC_ARM_REG_PC)), **flash_untouched(m, fl))
    return m, c


def t_bl_corrupt_body():
    """damaged body / header: the start code never jumps; Power LED blinks its own pattern forever; no flash write"""
    good = bytearray(rd(BL_IMG)); hdr = mkbl.parse(bytes(good))
    cases = {}
    # body damage (LZSS stream at 0x10008): one bit in the middle, last byte, first byte -> long + 2 short
    csz = hdr["body_csz"]
    for name, off in (("body_bit_mid", mkbl.STREAM_OFF + csz // 2), ("body_last_byte", mkbl.STREAM_OFF + csz - 1),
                      ("body_first_byte", mkbl.STREAM_OFF), ("body_csz_word", mkbl.BODY_OFF), ("body_osz_word", mkbl.BODY_OFF + 4)):
        img = bytearray(good); img[off] ^= 0x10
        cases[name] = (bytes(img), 2)
    img = bytearray(good); img[mkbl.BODY_OFF:mkbl.STREAM_OFF + csz] = b"\xff" * (8 + csz)
    cases["body_erased"] = (bytes(img), 2)
    img = bytearray(good); img[mkbl.STREAM_OFF + csz // 2:mkbl.STREAM_OFF + csz] = b"\xff" * (csz - csz // 2)      # install cut half way
    cases["body_half_written"] = (bytes(img), 2)
    img = bytearray(good); img[mkbl.BODY_OFF:0x600000 if False else mkbl.REGION_LEN] = dat_body(os.path.join(IN, "705E140.dat"))[0x10000:mkbl.REGION_LEN]
    cases["body_is_icom_firmware"] = (bytes(img), 2)                    # our block 0 over an ICOM main image
    # header damage -> long + 1 short
    img = bytearray(good); img[mkbl.HDR_OFF] ^= 1
    cases["hdr_magic"] = (bytes(img), 1)
    img = bytearray(good); struct.pack_into("<I", img, mkbl.HDR_OFF + 0x10, hdr["body_len"] + 4)      # length changed, header CRC not
    cases["hdr_len_without_crc"] = (bytes(img), 1)
    img = bytearray(good); img[mkbl.HDR_OFF:mkbl.HDR_OFF + mkbl.HDR_LEN] = b"\xff" * mkbl.HDR_LEN
    cases["hdr_erased"] = (bytes(img), 1)
    # a header that is self-consistent (valid header CRC) but describes a body outside the region / at another address
    for name, kw in (("hdr_len_too_big", dict(body_len=mkbl.OSZ_MAX + 4)), ("hdr_len_zero", dict(body_len=0)),
                     ("hdr_wrong_load", dict(load=0x20100000)), ("hdr_wrong_off", dict(body_off=0x100000)), ("hdr_csz_too_big", dict(body_csz=mkbl.REGION_LEN)),
                     ("hdr_unknown_fmt", dict(fmt=2))):
        img = bytearray(good); img[mkbl.HDR_OFF:mkbl.HDR_OFF + mkbl.HDR_LEN] = mkbl.header(**dict(dict(body_len=hdr["body_len"], body_crc=hdr["body_crc"], version=hdr["version"], body_csz=hdr["body_csz"]), **kw))
        cases[name] = (bytes(img), 1)
    res = {}
    ok = True
    for name, (img, n) in cases.items():
        m, c = refused(img)
        c["expected_short_flashes"] = n
        c["pass"] = bool(c["never_entered_body"] and c["long_flashes"] >= 3 and c["short_flashes_between_longs"] == [n]
                         and untouched_ok(c) and not c["violations"] and c["virtual_seconds"] >= 12.0)
        ok &= c["pass"]; res[name] = c
    # the pattern is not one of the body's own LED codes (N x 120 ms flashes per 2 s, no 1 s flash)
    res["pass"] = ok
    return res


# ------------------------------------------------------------------ packer
def t_bl_image_format():
    """tools/mkbl.py: 1 MiB region image + install .dat; header (magic, version, length, CRC32, header CRC); reproducible; refuses bad input"""
    img = rd(BL_IMG); boot_bin = rd(BOOT_BIN); svc = rd(SVC_BIN); raw = rd(os.path.join(IN, "705E140.dat")); dat = rd(os.path.join(OUT, "open705_install.dat"))
    h = mkbl.parse(img)
    again = mkbl.pack(boot_bin, svc, h["version"])
    dat2, reg2 = mkbl.make_dat(raw, boot_bin, svc, h["version"])
    errs = {}
    import random
    big = random.Random(1).randbytes(0xF4000)            # incompressible: stream would not fit the 1 MiB region
    for name, fn in (("body_too_big_compressed", lambda: mkbl.pack(boot_bin, big, "x")),
                     ("body_too_big_in_ram", lambda: mkbl.pack(boot_bin, b"\0" * (mkbl.OSZ_MAX + 4), "x")),
                     ("start_code_too_big", lambda: mkbl.pack(boot_bin + b"\0" * mkbl.BODY_OFF, svc, "x")),
                     ("start_code_overlaps_header", lambda: mkbl.pack(boot_bin[:mkbl.HDR_OFF] + b"\x01" * 8 + boot_bin[mkbl.HDR_OFF + 8:], svc, "x")),
                     ("start_code_without_vectors", lambda: mkbl.pack(b"\0" * len(boot_bin), svc, "x")),
                     ("icom_tag_in_block0", lambda: mkbl.pack(boot_bin.ljust(0x4F00, b"\xff") + TAG, svc, "x")),
                     ("empty_body", lambda: mkbl.pack(boot_bin, b"", "x")),
                     ("version_too_long", lambda: mkbl.pack(boot_bin, svc, "v" * 40)),
                     ("dat_body_without_icom_id", lambda: mkbl.make_dat(raw, boot_bin, svc[:0x40] + b"\0" * 0x20 + svc[0x60:], "x")),
                     ("parse_bad_crc", lambda: mkbl.parse(img[:mkbl.STREAM_OFF + 9] + bytes([img[mkbl.STREAM_OFF + 9] ^ 1]) + img[mkbl.STREAM_OFF + 10:]))):
        try: fn(); errs[name] = "ACCEPTED"
        except ValueError as e: errs[name] = "refused: %s" % e
    end = mkbl.STREAM_OFF + h["body_csz"]
    body, start, da, key, iv = mkbl.dat_decode(dat)
    sbody = dat_body(os.path.join(IN, "705E140.dat"))
    head, _ = lzss_decompress(body[mkbl.STREAM_OFF:], 0x80)
    shead, _ = lzss_decompress(sbody[0x10008:], 0x80)
    d = dict(size=len(dat), md5=md5(dat), same_size_as_official=len(dat) == len(raw), reproducible=dat2 == dat,
             container_header_identical=dat[:start] == raw[:start], trailer_identical=dat[da + 16:] == raw[da + 16:],
             body_first_MiB_is_bootloader_image=body[:mkbl.REGION_LEN] == img,
             block0_tag_at_4f00=body[0x4F00:0x4F10].hex(), block0_is_icom=body[:0x10000] == sbody[:0x10000],
             ff_from_stream_end_to_0x262000=body[end:0x262000] == b"\xff" * (0x262000 - end),
             rest_identical_to_official=body[0x262000:] == sbody[0x262000:],
             preflight_model_key_ok=head[0x40:0x50] == shead[0x40:0x50], preflight_version=head[0x58:0x60].decode("ascii", "replace"),
             official_version=shead[0x58:0x60].decode("ascii", "replace"))
    d["pass"] = bool(d["same_size_as_official"] and d["reproducible"] and d["container_header_identical"] and d["trailer_identical"]
                     and d["body_first_MiB_is_bootloader_image"] and d["block0_tag_at_4f00"] == "ff" * 16 and not d["block0_is_icom"]
                     and d["ff_from_stream_end_to_0x262000"] and d["rest_identical_to_official"] and d["preflight_model_key_ok"]
                     and head[0x58:0x60] == shead[0x58:0x60])
    res = dict(size=len(img), md5=md5(img), header=h, reproducible=again == img and reg2 == img, refusals=errs,
               layout=dict(start_code="0x000000-0x%06x" % (len(boot_bin) - 1), header="0x%06x-0x%06x" % (mkbl.HDR_OFF, mkbl.HDR_OFF + mkbl.HDR_LEN - 1),
                           body="0x%06x-0x%06x (csz, osz, LZSS stream)" % (mkbl.BODY_OFF, end - 1), free_bytes=mkbl.REGION_LEN - end),
               padding_is_ff=img[end:] == b"\xff" * (mkbl.REGION_LEN - end), body_decodes_to_svc=mkbl.body_of(img) == mkbl.pad_body(svc),
               body_bytes=(len(svc), h["body_len"], h["body_csz"]), install_dat=d,
               map=dict(bootloader=(hex(mkbl.REGION_OFF), hex(mkbl.REGION_OFF + mkbl.REGION_LEN - 1)), firmware_main=(hex(mkbl.MAIN_OFF), hex(mkbl.MAIN_OFF + mkbl.MAIN_LEN - 1))))
    res["pass"] = bool(len(img) == 0x100000 and res["reproducible"] and all(v.startswith("refused") for v in errs.values())
                       and res["padding_is_ff"] and res["body_decodes_to_svc"] and h["magic_ok"] and h["hdr_crc_ok"] and h["body_crc_ok"]
                       and h["load"] == 0x20005000 and mkbl.MAIN_OFF == 0x100000 and mkbl.MAIN_OFF + mkbl.MAIN_LEN == 0x1000000
                       and mkbl.REGION_OFF == 0 and mkbl.REGION_LEN == 0x100000 and d["pass"])
    return res


# ------------------------------------------------------------------ installation by ICOM's updater (MODEL, not ICOM's code)
def t_bl_install_model():
    """flash after ICOM's SD updater processed out/open705_install.dat (model of its untagged path) boots our bootloader from reset"""
    import install_regions
    dat = rd(os.path.join(OUT, "open705_install.dat")); img = rd(BL_IMG)
    body = mkbl.dat_decode(dat)[0]
    stock = rd(os.path.join(IN, "bootstrap_stock.bin"))
    radios = {}
    f = bytearray(rd(os.path.join(IN, "dump1.bin"))); radios["dump_as_is"] = bytes(f)
    f = bytearray(icom_end_state()); f[0xFC0000:] = rd(os.path.join(IN, "dump1.bin"))[0xFC0000:]     # ICOM firmware 1.40 in both slots
    assert bytes(f[:0x10000]) == stock
    radios["factory_running_A"] = bytes(f)
    f[0xBF0000:0xBF0010] = TAG; radios["factory_running_B"] = bytes(f)
    res = {}
    ok = True
    for name, fl in radios.items():
        after, rep = install_regions.model_untagged(dat, fl)
        c = dict(before=dict(block0_md5=md5(fl[:0x10000]), marker=fl[0xBF0000:0xBF0010].hex()),
                 n_blocks_written_range1=len(rep["blocks_written_range1"]), n_blocks_written_range2=len(rep["blocks_written_range2"]),
                 highest_block_written_range1=rep["blocks_written_range1"][-1] if rep["blocks_written_range1"] else None,
                 order_head=rep["order_head"], range1=rep["range1"], range2=rep["range2"], container_md5_ok=rep["container_md5_ok"],
                 bootloader_region_is_our_image=after[:mkbl.REGION_LEN] == img,
                 flash_0_to_5fffff_is_dat_body=after[:0x600000] == body[:0x600000],
                 old_slot_B_untouched=after[0x600000:0xBF0000] == fl[0x600000:0xBF0000],
                 block_bf0000_erased=after[0xBF0000:0xC00000] == b"\xff" * 0x10000,
                 c00000_is_dat_body=after[0xC00000:0xFC0000] == body[0x600000:0x9C0000],
                 fc0000_untouched=after[0xFC0000:] == fl[0xFC0000:])
        m = bl_machine(after)
        r = m.run(until=idle(m), max_seconds=600)
        log = (sd_read(m.card.img, "OPEN705/LOG.TXT") or b"").decode(errors="replace").splitlines()
        c.update(run=r, started_line=[l for l in log if "started by the start code" in l], state_block_empty=after[0xF0000:0x100000] == b"\xff" * 0x10000,
                 firmware_main=[l for l in log if "firmware-main:" in l][:1], attempts=[l for l in log if "boot attempts" in l][:1],
                 violations=m.violations, **flash_untouched(m, after))
        c["pass"] = bool(c["bootloader_region_is_our_image"] and c["flash_0_to_5fffff_is_dat_body"] and c["old_slot_B_untouched"] and c["block_bf0000_erased"]
                         and c["c00000_is_dat_body"] and c["fc0000_untouched"] and c["container_md5_ok"] and r == "until" and c["started_line"]
                         and c["state_block_empty"] and "firmware-main: missing" in " ".join(c["firmware_main"]) and "0 counted" in " ".join(c["attempts"])
                         and not m.violations and untouched_ok(c) and rep["order_head"][0] == "erase 0xbf0000" and rep["order_head"][1] == "write 0x000000")
        ok &= c["pass"]; res[name] = c
    res["note"] = "model_untagged() is a Python model written from the decompile of FUN_2006dab0 (firmware 1.40); ICOM's updater itself was not run here"
    res["pass"] = ok
    return res


TESTS = dict(bl_image_format=t_bl_image_format, bl_boot=t_bl_boot, bl_reg_trace=t_bl_reg_trace, bl_no_flash_writes=t_bl_no_flash_writes,
             bl_corrupt_body=t_bl_corrupt_body, bl_install_model=t_bl_install_model)

if __name__ == "__main__":
    which = sys.argv[1:] or list(TESTS)
    ok = True
    for n in which:
        t0 = time.time()
        try:
            r = TESTS[n]()
        except Exception:
            import traceback
            r = dict(error=traceback.format_exc())
            r["pass"] = False
        r["host_seconds_total"] = round(time.time() - t0)
        RES[n] = r
        ok &= bool(r.get("pass"))
        print(("PASS " if r.get("pass") else "FAIL ") + n + " " + json.dumps(r, indent=1, default=str))
        sys.stdout.flush()
    os.makedirs(OUT, exist_ok=True)
    json.dump(RES, open(os.path.join(OUT, "emu_bootloader_%s.json" % ("all" if not sys.argv[1:] else "_".join(which))), "w"), indent=1, default=str)
    print("TOTAL bootloader: %d/%d passed" % (sum(bool(r.get("pass")) for r in RES.values()), len(RES)))
    sys.exit(0 if ok else 1)
