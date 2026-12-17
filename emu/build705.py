#!/usr/bin/env python3
"""Reproducible build of the IC-705 A/B-toggle bootstrap ("1.4B" test image).
Input: the official 705E140.dat only (md5 2c9c1d7f3fc80ef173e01d841cd1248a).

    python3 build705.py 705E140.dat out/

Outputs (out/): 705E14B_boot.dat, bootstrap_705ab.bin, main_14B.bin, slot_14B.bin,
                bootstrap_stock.bin, main_stock.bin, slot_stock.bin, manifest.json
"""
import hashlib
import json
import os
import struct
import sys

import capstone

import bootsel705_asm as BA
from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress, BOOTSTRAP, ARM_VECTORS
from ic_rza1_repack import repack, _find_md5_region

STOCK_MD5 = "2c9c1d7f3fc80ef173e01d841cd1248a"
STOCK_BOOT_MD5 = None            # filled from the container; asserted equal to the dump below if present
LOAD = 0x20005000

# ---- bootstrap patch points (flash offsets == body offsets) ----
COPY_LEN_AT = 0x88          # stage-0 literal: copy length 0x9bc -> 0xf00
BL_AT = 0x4944              # loader main: bl 0x200045f4 (stock slot select)
RAM_AT = BA.RAM_BASE - 0x20000000     # 0x49bc
XIP_AT = BA.XIP_FLASH                 # 0x1000
TAG_AT = 0x4F00
TAG = b"SX4075 V0.10-000"

# ---- main image patch points: displayed version text "1.40" -> "1.4B" ----
VERSION_AT = (0x2008F8E3, 0x200AEBDF, 0x201124AF)   # last char of "1.40" (code-referenced copies only)
DATA_INIT = (0x20367E98, 0x20369DDC)                # scatter-loaded .data init image: never touch


def md5(b):
    return hashlib.md5(b).hexdigest()


def branch(src, dst, link=False):
    off = (dst - (src + 8)) >> 2
    assert -(1 << 23) <= off < (1 << 23)
    return struct.pack("<I", (0xEB if link else 0xEA) << 24 | (off & 0xFFFFFF))


def decode_container(raw):
    key, _ = derive_key(raw)
    start, iv, _ = find_start(raw, key)
    digest_at = _find_md5_region(raw, start)
    body, _ = autokey_decode(raw[start:digest_at], start, key, iv)
    assert hashlib.md5(raw[start:digest_at]).digest() == raw[digest_at:digest_at + 16], "container MD5"
    csz, osz = struct.unpack_from("<II", body, BOOTSTRAP)
    main, used = lzss_decompress(body[BOOTSTRAP + 8:], osz)
    assert main[:8] == ARM_VECTORS and len(main) == osz
    return dict(key=key, start=start, iv=iv, digest_at=digest_at, body=body, main=main, csz=csz, osz=osz)


# ---------------- Python model of the bootloader's slot_valid() (same rules as the asm) ----------------
def lz_count(buf, pos, osz, cap):
    p = pos; out = 0; end = pos + cap
    while out < osz:
        if p > end:
            return None
        flags = buf[p] | 0xFF00; p += 1
        while True:
            if flags & 1:
                p += 1; out += 1
            else:
                out += (buf[p + 1] & 0xF) + 3; p += 2
            if out >= osz:
                break
            flags >>= 1
            if not flags & 0x100:
                break
    return p - pos


def valid(slot):
    """slot: bytes of one 705 slot (0x5f0000). Returns (ok, details)."""
    csz, osz = struct.unpack_from("<II", slot, 0)
    d = dict(csz=csz, osz=osz)
    if not (BA.CSZ_MIN <= csz <= BA.CSZ_MAX) or not (BA.OSZ_MIN <= osz <= BA.OSZ_MAX):
        return False, d
    u = lz_count(slot, 8, osz, csz); d["consumed"] = u
    if u is None or not (csz - 7 <= u <= csz):
        return False, d
    return True, d


# ---------------- static checks of the new code ----------------
def _ins(code, base):
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
    ins = list(md.disasm(code, base))
    assert len(ins) * 4 == len(code), "undecodable bytes in new code"
    return ins


def _imm(x):
    return int(x.op_str.split("#")[1].rstrip("]"), 16)


def _consts(ins):
    """32-bit constants built by movw/movt pairs (same register, adjacent)."""
    out = []
    for i in range(1, len(ins)):
        a, b = ins[i - 1], ins[i]
        if a.mnemonic == "movw" and b.mnemonic == "movt" and a.op_str.split(",")[0] == b.op_str.split(",")[0]:
            out.append((b.address, a.op_str.split(",")[0], _imm(b) << 16 | _imm(a)))
    return out


def check_new_code(ram, xip, syms, boot):
    """Static asserts:
    RAM block:
      - every SMADR (+0x28) store is fed by movw/movt of MARKER_FLASH (exactly 2: block erase, page program)
      - every SMCMR (+0x24) command is one of 06 (WREN) / 05 (RDSR) / D8 (64K erase) / 02 (PP);
        cmd_only is only ever called with 06
      - SMWDR0 (+0x40) is written exactly 4 times (16 bytes), each word loaded from the stock tag
        literal at TAG_RAM+0/4/8/12, and those RAM bytes are the tag
      - the only peripheral addresses built are the expected ones (WRCSR, DSFR, P10(+0x300=PM10),
        PIBC8, PPR8, SPIBSC); IOKEEP flag only read (ldrb)
    XIP block: no store instruction at all except push (read-only leaf code), no peripheral address."""
    ri = _ins(ram, BA.RAM_BASE)
    smadr = smwdr = 0
    for i, x in enumerate(ri):
        if x.mnemonic != "str":
            continue
        if x.op_str.endswith("#0x28]"):
            a, b = ri[i - 2], ri[i - 1]
            assert a.mnemonic == "movw" and b.mnemonic == "movt", (a, b)
            assert (_imm(b) << 16 | _imm(a)) == BA.MARKER_FLASH == 0xBF0000
            smadr += 1
        elif x.op_str.endswith("#0x24]"):
            p = ri[i - 1]
            if p.mnemonic == "mov":
                assert _imm(p) in (0x060000, 0x050000, 0xD80000, 0x020000), hex(_imm(p))
            else:
                assert x.address < syms["mk_erase"] and syms["cmd_only"] <= x.address, x
        elif x.op_str.endswith("#0x40]"):
            p = ri[i - 1]
            off = int(p.op_str.split("#")[1].rstrip("]"), 16) if "#" in p.op_str else 0
            assert p.mnemonic == "ldr" and p.op_str.startswith("r0, [r6") and off == 4 * smwdr, p
            smwdr += 1
    for i, x in enumerate(ri):
        if x.mnemonic == "bl" and int(x.op_str.lstrip("#"), 16) == syms["cmd_only"]:
            assert ri[i - 1].mnemonic == "mov" and _imm(ri[i - 1]) == 0x060000
    assert smadr == 2 and smwdr == 4, (smadr, smwdr)
    t = BA.TAG_RAM - 0x20000000
    assert boot[t:t + 16] == TAG
    for addr, reg, v in _consts(ri):
        if syms["mk_program"] <= addr < syms["mp_out"] and reg == "r6":
            assert v == BA.TAG_RAM
    consts = {v for _, _, v in _consts(ri)}
    allowed = {BA.SLOT_A, BA.SLOT_B, BA.XSV, BA.LOAD, BA.ST_LZSS, BA.MARKER_XIP, BA.TAG_RAM, BA.WRCSR,
               BA.DSFR, BA.P10, BA.IOKEEP_FLAG, BA.PIBC8, BA.PPR8, BA.CYC_10MS, BA.BLINK_CYC,
               0x3FEFA048, 0x3FEFA000, BA.WIP_TIMEOUT, BA.MARKER_FLASH}
    assert consts <= allowed, [hex(v) for v in consts - allowed]
    # the IOKEEP flag (app-visible retention byte) is only read: the instruction after building its
    # address is `ldrb r1, [r1]`, which also consumes the register
    for addr, reg, v in _consts(ri):
        if v == BA.IOKEEP_FLAG:
            nxt = ri[(addr - BA.RAM_BASE) // 4 + 1]
            assert nxt.mnemonic == "ldrb" and nxt.op_str == "%s, [%s]" % (reg, reg), nxt
    # halfword stores (GPIO) only inside trigger(); word stores only to SPIBSC (base r4/r5 = 0x3fefa000)
    for x in ri:
        if x.mnemonic == "strh":
            assert syms["trigger"] <= x.address < syms["tr_out"], x
            assert x.op_str.split("[")[1].rstrip("]") in ("r4", "r2", "r1"), x
        elif x.mnemonic in ("str", "strb", "stm", "stmia", "stmdb"):
            assert x.mnemonic == "str" and x.op_str.split("[")[1].split(",")[0] in ("r4", "r5"), x
            assert syms["rdsr"] <= x.address < syms["mk_leave"] + 0x20, x
    xi = _ins(xip, BA.XIP_CODE)
    for x in xi:
        assert not x.mnemonic.startswith("str") and not x.mnemonic.startswith("stm") and \
            not x.mnemonic.startswith("mcr"), x
    xc = {v for _, _, v in _consts(xi)}
    assert xc == {BA.CSZ_MAX, BA.OSZ_MAX}, [hex(v) for v in xc]
    return True


# ---------------- patches ----------------
def patch_bootstrap(stock):
    b = bytearray(stock)
    assert struct.unpack_from("<III", b, 0x80) == (0x18004000, 0x20004000, 0x9BC), "stage-0 copy literals"
    assert b[BL_AT:BL_AT + 4] == branch(0x20000000 + BL_AT, 0x200045F4, link=True), "bl slot_select"
    assert b[TAG_AT:TAG_AT + 16] == TAG
    assert struct.unpack_from("<I", b, 0x47E4)[0] == BA.MARKER_XIP, "stock marker literal"
    assert b[0x47E8:0x47F8] == TAG, "stock tag literal"
    ram, xip, syms = BA.assemble()
    assert all(x == 0xFF for x in b[RAM_AT:TAG_AT]), "RAM code window not erased"
    assert all(x == 0xFF for x in b[XIP_AT:0x4000]), "XIP code window not erased"
    assert RAM_AT == 0x9BC + 0x4000 and RAM_AT + len(ram) <= TAG_AT
    assert XIP_AT + len(xip) <= 0x4000
    struct.pack_into("<I", b, COPY_LEN_AT, TAG_AT - 0x4000)          # 0xf00: copies 0x4000..0x4f00
    b[BL_AT:BL_AT + 4] = branch(0x20000000 + BL_AT, syms["bootsel"], link=True)
    b[RAM_AT:RAM_AT + len(ram)] = ram
    b[XIP_AT:XIP_AT + len(xip)] = xip
    assert b[TAG_AT:TAG_AT + 16] == TAG and len(b) == BOOTSTRAP
    diff = [i for i in range(BOOTSTRAP) if b[i] != stock[i]]
    allowed = set(range(COPY_LEN_AT, COPY_LEN_AT + 4)) | set(range(BL_AT, BL_AT + 4)) | \
        set(range(RAM_AT, RAM_AT + len(ram))) | set(range(XIP_AT, XIP_AT + len(xip)))
    assert set(diff) <= allowed
    # stock loader routines the new code calls are untouched (whole stock loader 0x4000..0x49bc)
    assert b[0x4000:0x4944] == stock[0x4000:0x4944] and b[0x4948:0x49BC] == stock[0x4948:0x49BC]
    check_new_code(ram, xip, syms, b)
    return bytes(b), ram, xip, syms


def patch_main(stock):
    m = bytearray(stock)
    for a in VERSION_AT:
        assert m[a - 3 - LOAD:a + 1 - LOAD] == b"1.40", hex(a)
        m[a - LOAD] = ord("B")
    assert len(m) == len(stock)
    diff = [i for i in range(len(m)) if m[i] != stock[i]]
    assert diff == sorted(a - LOAD for a in VERSION_AT)
    s, e = DATA_INIT[0] - LOAD, DATA_INIT[1] - LOAD
    assert m[s:e] == stock[s:e] and all(not (DATA_INIT[0] <= a < DATA_INIT[1]) for a in VERSION_AT)
    return bytes(m)


def main(argv):
    src, outdir = argv[1], argv[2]
    os.makedirs(outdir, exist_ok=True)
    raw = open(src, "rb").read()
    assert md5(raw) == STOCK_MD5, "input is not the official 705E140.dat"
    c = decode_container(raw)
    stock_boot = c["body"][:BOOTSTRAP]
    stock_main = c["main"]
    assert c["digest_at"] - c["start"] == 0x9C0000

    new_boot, ram, xip, syms = patch_bootstrap(stock_boot)
    new_main = patch_main(stock_main)

    out = repack(raw, new_main, new_bootstrap=new_boot)

    # ---- verify the container by decoding it again ----
    assert len(out) == len(raw)
    d = decode_container(out)
    assert d["start"] == c["start"] and d["digest_at"] == c["digest_at"]
    assert out[:c["start"]] == raw[:c["start"]], "header changed"
    assert out[c["digest_at"] + 16:] == raw[c["digest_at"] + 16:], "tail changed"
    assert hashlib.md5(out[d["start"]:d["digest_at"]]).digest() == out[d["digest_at"]:d["digest_at"] + 16]
    assert d["body"][:BOOTSTRAP] == new_boot
    assert d["main"] == new_main
    SL = BA.SLOT_LEN
    slot_new = d["body"][BOOTSTRAP:BOOTSTRAP + SL]
    slot_stock = c["body"][BOOTSTRAP:BOOTSTRAP + SL]
    ok_new, det_new = valid(slot_new)
    ok_stock, det_stock = valid(slot_stock)
    assert ok_new and ok_stock, (det_new, det_stock)
    # aux table + graphics at fixed slot offsets and the shared tail are byte-identical
    assert slot_new[BA.AUX_OFF:] == slot_stock[BA.AUX_OFF:]
    assert all(x == 0xFF for x in slot_new[8 + det_new["csz"]:BA.AUX_OFF])
    assert d["body"][BOOTSTRAP + SL:] == c["body"][BOOTSTRAP + SL:]

    files = {
        "705E14B_boot.dat": out, "bootstrap_705ab.bin": new_boot, "main_14B.bin": new_main,
        "slot_14B.bin": slot_new, "bootstrap_stock.bin": stock_boot, "main_stock.bin": stock_main,
        "slot_stock.bin": slot_stock,
    }
    for n, b in files.items():
        open(os.path.join(outdir, n), "wb").write(b)
    man = {
        "input": {"file": os.path.basename(src), "md5": md5(raw)},
        "files": {n: md5(b) for n, b in files.items()},
        "bootstrap": {"copy_len": "0x9bc->0x%x" % (TAG_AT - 0x4000), "bl_at": "0x%x" % BL_AT,
                      "ram_code": "0x%x..0x%x (%d B, flash 0x%x)" % (BA.RAM_BASE, BA.RAM_BASE + len(ram), len(ram), RAM_AT),
                      "xip_code": "0x%x..0x%x (%d B, flash 0x%x)" % (BA.XIP_CODE, BA.XIP_CODE + len(xip), len(xip), XIP_AT),
                      "marker_flash": "0x%x" % BA.MARKER_FLASH,
                      "symbols": {k: "0x%08x" % v for k, v in syms.items()}},
        "main": {"osz": "0x%x (stock)" % len(new_main), "version": "1.40 -> 1.4B at " +
                 ", ".join("0x%08x" % a for a in VERSION_AT)},
        "slot_new": {k: (hex(v) if isinstance(v, int) else v) for k, v in det_new.items()},
        "slot_stock": {k: (hex(v) if isinstance(v, int) else v) for k, v in det_stock.items()},
        "container_md5_at": "0x%x" % c["digest_at"],
    }
    open(os.path.join(outdir, "manifest.json"), "w").write(json.dumps(man, indent=2) + "\n")
    print(json.dumps(man, indent=2))


if __name__ == "__main__":
    main(sys.argv)
