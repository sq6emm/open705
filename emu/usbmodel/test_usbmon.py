#!/usr/bin/env python3
"""Emulation tests of the USB console / debug monitor / GDB stub of the bootloader.

    python3 emu/usbmodel/test_usbmon.py [test ...]      (tools container, after the image is built)

Evidence (traces) goes to out/usbmon_evidence.txt, the summary to stdout; exit code 0 = all pass.
"""
import json, os, random, re, socket, struct, subprocess, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, EMU); sys.path.insert(0, os.path.join(ROOT, "tools", "gdbtool"))
from usbmodel.rig import machine, boot, ram_log, BUILD
from usbmodel.host import Host, UsbError
import svc705
from keystone import Ks, KS_ARCH_ARM, KS_MODE_ARM, KS_MODE_THUMB

EV = []
USER = 0x20100000
REGNAMES = {0x00: "SYSCFG0", 0x02: "BUSWAIT", 0x08: "DVSTCTR0", 0x10: "D0FBCFG", 0x12: "D1FBCFG", 0x20: "CFIFOSEL", 0x22: "CFIFOCTR",
            0x28: "D0FIFOSEL", 0x2A: "D0FIFOCTR", 0x2C: "D1FIFOSEL", 0x2E: "D1FIFOCTR", 0x30: "INTENB0", 0x32: "INTENB1", 0x36: "BRDYENB",
            0x38: "NRDYENB", 0x3A: "BEMPENB", 0x3C: "SOFCFG", 0x40: "INTSTS0", 0x46: "BRDYSTS", 0x48: "NRDYSTS", 0x4A: "BEMPSTS",
            0x5C: "DCPCFG", 0x5E: "DCPMAXP", 0x60: "DCPCTR", 0x64: "PIPESEL", 0x68: "PIPECFG", 0x6A: "PIPEBUF", 0x6C: "PIPEMAXP",
            0x6E: "PIPEPERI", 0x70: "PIPE1CTR", 0x72: "PIPE2CTR", 0x7A: "PIPE6CTR", 0x102: "SUSPMODE"}


def ev(title, text=""):
    EV.append("\n===== %s =====\n%s" % (title, text if isinstance(text, str) else "\n".join(text)))


def asm(src, thumb=False, addr=USER):
    b, _ = Ks(KS_ARCH_ARM, KS_MODE_THUMB if thumb else KS_MODE_ARM).asm(src, addr)
    return bytes(b)


class Tr:
    """svc705.Link transport on top of the emulated host"""
    def __init__(self, h): self.h = h
    def write(self, b): self.h.write(b)
    def read(self, n=4096):
        self.h.pump(insns=4000, chunk=1000)
        while self.h.poll_in(): pass
        d = bytes(self.h.rxbuf); self.h.rxbuf.clear()
        return d


def session(**kw):
    m = boot(machine(**kw))
    h = Host(m)
    h.enumerate(); h.open()
    h.cmd("")
    return m, h


def fmt_trace(u, lo=0, hi=None):
    out = []
    for t, off, size, val in u.trace[lo:hi]:
        out.append("  [%9.5f] %-9s (+%03x) <= %0*x" % (t, REGNAMES.get(off & ~1 if off >= 0x14 and off < 0x20 else off, "FIFO" if 0x14 <= off < 0x20 else "?"), off, size * 2, val))
    return out


# ---------------------------------------------------------------- tests
def t_enum():
    """power-up register sequence, enumeration as a PC does it, CDC open, console prompt"""
    m = boot(machine())
    u = m.usb
    n_init = len(u.trace)
    io = [(hex(a), size, hex(v)) for ph, a, size, v in m.io_writes if ph == "svc" and a in (0xFCFE311C, 0xFCFE331C, 0xFCFE341C, 0xFCFE0430)]
    h = Host(m)
    dev = h.enumerate(); lc = h.open()
    banner = h.cmd("")
    info = h.cmd("info", insns=2000000000); usb = h.cmd("usb"); ver = h.cmd("ver"); hlp = h.cmd("help")
    ev("enum: board/CPG writes before the controller is touched (addr, size, value)", json.dumps(io))
    ev("enum: USB0 register writes of con_init() (stock FUN_20245bd4 order)", fmt_trace(u, 0, n_init))
    ev("enum: host-side trace", h.log)
    ev("enum: image log (RAM ring = what \\OPEN705\\LOG.TXT gets)", ram_log(m))
    ev("enum: console `info`, `usb`, `ver`, `help`", info + usb + ver + hlp)
    ok = (dev["vid"] == 0x1209 and dev["pid"] == 0x0705 and dev["cls"] == 2 and "svc> " in usb and "configured 1 dtr 1" in usb
          and all(c in hlp for c in ("md", "mw", "flash", "sd", "restore", "reboot", "gdb")) and not m.violations and lc[:4] == struct.pack("<I", 115200))
    return dict(passed=ok, device=dev, strings=h.strings, violations=m.violations, usb=usb.strip().splitlines()[-3:-1], t=m.t())


def t_console():
    """md/mw/mf with widths, guarded bad address, write policy (flash never, protected ranges need the token)"""
    m, h = session()
    r = {}
    r["mw"] = h.cmd("mw 0x20100000 0x11223344 4")
    r["md.l"] = h.cmd("md 0x20100000 4")
    r["mw.b"] = h.cmd("mw.b 0x20100001 0xAA")
    r["mw.w"] = h.cmd("mw.w 0x20100006 0xBEEF")
    r["md.b"] = h.cmd("md.b 0x20100000 8")
    r["md.w"] = h.cmd("md.w 0x20100000 4")
    r["mf"] = h.cmd("mf 0x20100100 0x40 0x55AA55AA")
    r["md fill"] = h.cmd("md 0x20100100 16")
    r["crc"] = h.cmd("crc 0x20100100 0x40")
    r["bad read"] = h.cmd("md 0xFFFFFF00 4")
    r["bad write"] = h.cmd("mw 0x90000000 1")
    r["flash write"] = h.cmd("mw 0x18000000 0")
    r["usb0 write locked"] = h.cmd("mw.w 0xE8010010 0")
    r["port write locked"] = h.cmd("mw.w 0xFCFE301C 0")
    r["monitor ram write locked"] = h.cmd("mw 0x20005000 0")
    tok = re.search(r"\b([0-9a-f]{8})\b", h.cmd("token"))
    r["unlock bad"] = h.cmd("unlock 00000000")
    r["unlock"] = h.cmd("unlock " + (tok.group(1) if tok else "?"))
    r["usb0 write unlocked"] = h.cmd("mw.w 0xE8010010 0")
    r["flash write unlocked"] = h.cmd("mw 0x18000000 0")
    r["lock"] = h.cmd("lock")
    r["alive"] = h.cmd("ver")
    ev("console: memory commands and write policy", ["svc> %s" % v.replace("\r\n", "\n") for v in r.values()])
    ok = ("20100000: 11223344 11223344 11223344 11223344" in r["md.l"] and "20100000: 44 aa 22 11 44 33 ef be" in r["md.b"]
          and "20100000: aa44 1122 3344 beef" in r["md.w"] and r["md fill"].count("55aa55aa") == 16
          and "=CRC %08x" % zlib.crc32(struct.pack("<I", 0x55AA55AA) * 16) in r["crc"]
          and "ERR fault reading ffffff00" in r["bad read"] and "ERR fault writing 90000000" in r["bad write"]
          and "refused" in r["flash write"] and "refused" in r["usb0 write locked"] and "refused" in r["port write locked"]
          and "refused" in r["monitor ram write locked"] and "ERR wrong token" in r["unlock bad"] and "unlocked" in r["unlock"]
          and "ERR" not in r["usb0 write unlocked"] and "refused" in r["flash write unlocked"] and "bootloader 0." in r["alive"]
          and not m.violations)
    return dict(passed=ok, violations=m.violations, exceptions=m.exc_log)


def t_xfer():
    """binary block write/read with CRC through the PC tool's protocol code (tools/gdbtool/svc705.py)"""
    m, h = session()
    lk = svc705.Link(Tr(h), timeout=120); lk.sync()
    random.seed(705)
    data = bytes(random.getrandbits(8) for _ in range(100000 + 37))
    t0 = m.t()
    lk.write_mem(USER + 0x1000, data)
    t1 = m.t()
    ram = m.mem(USER + 0x1000, len(data))
    back = lk.read_mem(USER + 0x1000, len(data))
    t2 = m.t()
    crc = lk.cmd("crc 0x%x %d" % (USER + 0x1000, len(data)))
    try: lk.write_mem(0x18010000, b"\0" * 64); refused = "NOT refused"
    except IOError as e: refused = str(e)
    try: lk.read_mem(0xFFFFF000, 64); badrd = "no error"
    except IOError as e: badrd = str(e)
    # exact multiples of the 64-byte packet size (zero-length-packet handling)
    for n in (64, 128, 4096):
        lk.write_mem(USER, data[:n]); assert lk.read_mem(USER, n) == data[:n], n
    alive = lk.cmd("ver")
    ev("xfer: tool put/get", ["put %d bytes: %.2f s virtual, RAM == data: %s" % (len(data), t1 - t0, ram == data),
                              "get %d bytes: %.2f s virtual, data == sent: %s" % (len(data), t2 - t1, back == data), crc,
                              "put to the flash window: " + refused, "get from an unmapped address: " + badrd,
                              "64/128/4096-byte transfers ok, zero-length packets sent by the device: %d" % m.usb.stats["zlp"], alive])
    ok = ram == data and back == data and ("%08x" % zlib.crc32(data)) in crc and "refused" in refused and "fault" in badrd and "bootloader 0." in alive and not m.violations
    return dict(passed=ok, violations=m.violations, zlp=m.usb.stats["zlp"])


BLOBS = {
    "ret":   (False, "add r0, r1, r0, lsl #1; bx lr"),
    "thumb": (True,  "movs r2, #3; loop: adds r0, #0x80; subs r2, #1; bne loop; bx lr"),
    "crash": (False, "mov r4, #0x11; mvn r3, #0xFF; str r4, [r3]; bx lr"),
    "undef": (False, "mov r0, #1; .word 0xE7F123F4; bx lr"),
    "wild":  (False, "mvn r3, #0xFF; bx r3"),
    "stack": (False, "push {r4, lr}; mov r4, #7; mov r0, r4; pop {r4, pc}"),
}


def t_go():
    """load-and-run of RAM blobs; faults inside uploaded code come back to the monitor"""
    m, h = session()
    lk = svc705.Link(Tr(h), timeout=120); lk.sync()
    out = {}
    for name, (thumb, src) in BLOBS.items():
        code = asm(src, thumb)
        if thumb:
            lk.write_mem(USER, code); out[name] = lk.cmd("go 0x%x 0x1000" % (USER + 1))
        else:
            out[name] = lk.run_blob(code, USER, (0x20, 5))
        out[name + " / regs"] = lk.cmd("regs")
    # endless loop in uploaded code: any key stops it (USB break-in), `regs` shows where
    lk.write_mem(USER, asm("mov r0, #0; loop: add r0, r0, #1; b loop"))
    h.write(b"go 0x%x\r" % USER)
    h.pump(lambda: (h.poll_in(), USER <= m.pc < USER + 16)[1], insns=8000000)       # until the blob really runs
    h.pump(insns=500000); quiet = h.drain()
    h.write(b" ")
    out["endless loop + key"] = quiet.decode() + h.read_until(b"svc> ").decode()
    out["brk"] = lk.cmd("brk")
    out["after"] = lk.cmd("ver")
    ev("go: uploaded code (return / thumb / data abort / undef / prefetch abort / stack)", ["--- %s ---\n%s" % kv for kv in out.items()])
    ev("go: image log", ram_log(m)[-1500:])
    ok = ("=RET r0=00000045" in out["ret"] and "=RET r0=00001180" in out["thumb"] and "=RET r0=00000007" in out["stack"]
          and "FAULT dabt in uploaded code" in out["crash"] and "DFAR=ffffff00" in out["crash"] and "pc=%08x" % (USER + 8) in out["crash"]
          and "FAULT undef in uploaded code" in out["undef"] and "pc=%08x" % (USER + 4) in out["undef"]
          and "FAULT pabt in uploaded code" in out["wild"] and "=STOP interrupted by the host" in out["endless loop + key"] and "bootloader 0." in out["after"] and not m.violations)
    return dict(passed=ok, violations=m.violations, exc=[(k, hex(p), hex(a)) for k, p, a in m.exc_log])


def t_monfault():
    """a crash of the monitor itself (not uploaded code): report, stack reset, link stays up"""
    m, h = session()
    a = h.cmd("fault dabt")
    b = h.cmd("fault undef")
    c = h.cmd("ver")
    d = h.cmd("md 0x20100000 4")
    ev("monitor self-fault: `fault dabt`, `fault undef`, then normal commands", a + b + c + d)
    ev("monitor self-fault: image log", ram_log(m)[-900:])
    ok = ("FAULT dabt in monitor" in a and "DFAR=ffffff00" in a and "monitor recovered" in a and "FAULT undef in monitor" in b
          and "panics 2" in c and "20100000:" in d and not m.violations)
    return dict(passed=ok, violations=m.violations)


# ---- RSP client
def rsp_tx(h, pkt):
    if isinstance(pkt, str): pkt = pkt.encode()
    h.write(b"$" + pkt + b"#%02x" % (sum(pkt) & 0xFF))


def rsp_rx(h, insns=30000000):
    while True:
        raw = h.read_until(b"#", insns) + h.read_n(2)
        body = raw[raw.rindex(b"$") + 1:-3]
        assert int(raw[-2:], 16) == sum(body) & 0xFF, raw
        h.write(b"+")
        if body[:1] == b"O" and len(body) > 1 and len(body) % 2 == 1: continue
        return body.decode("latin1")


def rsp(h, pkt, log=None):
    rsp_tx(h, pkt); r = rsp_rx(h)
    if log is not None: log.append("-> %s\n<- %s" % (pkt if isinstance(pkt, str) else repr(pkt), r if len(r) < 150 else r[:150] + "..."))
    return r


def regs_of(g):
    v = struct.unpack("<17I", bytes.fromhex(g))
    return dict(pc=v[15], sp=v[13], lr=v[14], cpsr=v[16], r=v[:13])


def t_rsp():
    """scripted GDB remote protocol client: packets, breakpoints, single-step (ARM + Thumb), faults, policy"""
    m, h = session()
    L = []
    ur = m.syms["user_return"]
    r = {}
    r["qSupported"] = rsp(h, "qSupported:multiprocess+;swbreak+;xmlRegisters=i386", L)
    xml = rsp(h, "qXfer:features:read:target.xml:0,7e0", L)
    r["?"] = rsp(h, "?", L)
    g0 = regs_of(rsp(h, "g", L))
    arm = asm("push {r4, lr}; mov r0, #0; loop: add r0, r0, #1; cmp r0, #2; bne loop; bl sub; pop {r4, pc}; nop; sub: add r0, r0, #0x10; bx lr")
    r["M"] = rsp(h, "M%x,%x:%s" % (USER, len(arm), arm.hex()), L)
    r["m"] = rsp(h, "m%x,%x" % (USER, len(arm)), L)
    binp = bytes([0x23, 0x24, 0x7d, 0x2a, 0x00, 0xff, 0x7d, 0x7d])
    esc = b"".join(bytes([0x7d, c ^ 0x20]) if c in (0x23, 0x24, 0x7d, 0x2a) else bytes([c]) for c in binp)
    r["X"] = rsp(h, b"X%x,%x:" % (USER + 0x200, len(binp)) + esc, L)
    r["X readback"] = rsp(h, "m%x,%x" % (USER + 0x200, len(binp)), L)
    r["P pc"] = rsp(h, "P f=%s" .replace(" ", "") % struct.pack("<I", USER).hex(), L)
    r["p pc"] = rsp(h, "pf", L)
    r["p cpsr"] = rsp(h, "p19", L)
    # single-step through the ARM snippet
    pcs = []
    for _ in range(12):
        s = rsp(h, "s", L); pcs.append(regs_of(rsp(h, "g"))["pc"] - USER if s.startswith("T05") else s)
    want_arm = [4, 8, 12, 16, 8, 12, 16, 0x14, 0x20, 0x24, 0x18, ur - USER]
    r0_arm = regs_of(rsp(h, "g", L))["r"][0]
    # breakpoint + continue
    rsp(h, "P f=%s".replace(" ", "") % struct.pack("<I", USER).hex()); rsp(h, "Pe=%s" % struct.pack("<I", ur).hex())
    r["Z0"] = rsp(h, "Z0,%x,4" % (USER + 0x20), L)
    r["m at bp"] = rsp(h, "m%x,4" % (USER + 0x20), L)
    r["c -> bp"] = rsp(h, "c", L)
    pc_bp = regs_of(rsp(h, "g"))["pc"]
    r["z0"] = rsp(h, "z0,%x,4" % (USER + 0x20), L)
    r["m after z0"] = rsp(h, "m%x,4" % (USER + 0x20), L)
    r["c -> return"] = rsp(h, "c", L)
    pc_ret = regs_of(rsp(h, "g"))["pc"]
    # Thumb single-step
    th = asm("push {r4, lr}; movs r0, #0; loop: adds r0, #1; cmp r0, #2; bne loop; bl sub; pop {r4, pc}; sub: adds r0, #0x10; bx lr", True, USER + 0x400)
    rsp(h, "M%x,%x:%s" % (USER + 0x400, len(th), th.hex()))
    rsp(h, "Pf=%s" % struct.pack("<I", USER + 0x400).hex()); rsp(h, "P19=%s" % struct.pack("<I", 0xFF).hex())
    rsp(h, "Pe=%s" % struct.pack("<I", ur).hex())
    tpcs = []
    for _ in range(12):
        s = rsp(h, "s", L); tpcs.append(regs_of(rsp(h, "g"))["pc"] - USER - 0x400 if s.startswith("T05") else s)
    want_th = [2, 4, 6, 8, 4, 6, 8, 0xA, 0x10, 0x12, 0xE, ur - USER - 0x400]
    r0_th = regs_of(rsp(h, "g", L))["r"][0]
    # fault in the debuggee
    cr = asm("mov r4, #0x11; mvn r3, #0xFF; str r4, [r3]; bx lr", False, USER + 0x800)
    rsp(h, "M%x,%x:%s" % (USER + 0x800, len(cr), cr.hex()))
    r["c -> data abort"] = rsp(h, "c%x" % (USER + 0x800), L)
    gf = regs_of(rsp(h, "g", L))
    r["qRcmd regs"] = rsp_rcmd(h, "regs", L)
    r["c -> undef"] = (rsp(h, "M%x,4:f423f1e7" % (USER + 0x900)), rsp(h, "c%x" % (USER + 0x900), L))[1]
    # runaway debuggee: Ctrl-C from gdb (USB break-in interrupt) stops it
    rsp(h, "M%x,4:feffffea" % (USER + 0xA00))                       # b .
    rsp_tx(h, "c%x" % (USER + 0xA00))
    h.pump(insns=400000)
    silent = bytes(h.rxbuf)
    while h.poll_in(): pass
    silent = bytes(h.rxbuf)
    h.write(b"\x03")
    r["c (endless loop) + Ctrl-C"] = rsp_rx(h)
    L.append("-> c%x  (b .)  ... 400000 instructions, stub silent: %r ... then 0x03\n<- %s" % (USER + 0xA00, silent, r["c (endless loop) + Ctrl-C"]))
    g_int = regs_of(rsp(h, "g", L))
    r["gic"] = "irq injected %d, acked %d, eoi %d, enabled now %s" % (m.gic.injected, m.gic.acks, m.gic.eois, sorted(m.gic.enabled))
    L.append(r["gic"])
    # memory errors and policy
    r["m bad"] = rsp(h, "mffffff00,4", L)
    r["M flash"] = rsp(h, "M18000000,4:00000000", L)
    r["M usb0 locked"] = rsp(h, "Me8010010,2:0000", L)
    r["Z0 flash"] = rsp(h, "Z0,18000100,4", L)
    r["m peripheral 16-bit"] = rsp(h, "me8010000,2", L)
    tok = re.search(r"\b([0-9a-f]{8})\b", rsp_rcmd(h, "token", L))
    r["qRcmd unlock"] = rsp_rcmd(h, "unlock " + tok.group(1), L)
    r["M usb0 unlocked"] = rsp(h, "Me8010010,2:0000", L)
    r["M flash unlocked"] = rsp(h, "M18000000,4:00000000", L)
    r["QStartNoAckMode"] = rsp(h, "QStartNoAckMode", L)
    z0 = m.usb.stats["zlp"]
    r["m 30 bytes (64-byte reply)"] = rsp(h, "m%x,1e" % USER, L)       # "$" + 60 hex + "#xx" = one full packet
    h.pump(insns=30000); h.poll_in()
    zlps = m.usb.stats["zlp"] - z0
    L.append("reply of exactly 64 bytes: followed by %d zero-length packet(s)" % zlps)
    r["D"] = rsp(h, "D", L)
    after = h.read_until(b"svc> ").decode() + h.cmd("ver")
    ev("rsp: packet trace", L)
    ev("rsp: single-step pcs (offsets) ARM %s  Thumb %s; console after detach" % (pcs, tpcs), after)
    ok = ("PacketSize=" in r["qSupported"] and "org.gnu.gdb.arm.core" in xml and r["?"].startswith("T05") and r["M"] == "OK"
          and r["m"] == arm.hex() and r["X"] == "OK" and r["X readback"] == binp.hex() and r["p pc"] == struct.pack("<I", USER).hex()
          and pcs == want_arm and r0_arm == 0x12 and tpcs == want_th and r0_th == 0x12
          and r["Z0"] == "OK" and r["m at bp"] == "f001f0e7" and r["c -> bp"].startswith("T05") and pc_bp == USER + 0x20
          and r["m after z0"] == arm[0x20:0x24].hex() and r["c -> return"].startswith("T05") and pc_ret == ur
          and r["c -> data abort"].startswith("T0b") and gf["pc"] == USER + 0x808 and "DFAR=ffffff00" in r["qRcmd regs"]
          and r["c (endless loop) + Ctrl-C"].startswith("T02") and g_int["pc"] == USER + 0xA00 and m.gic.eois == m.gic.acks == m.gic.injected >= 1
          and not m.gic.enabled and r["c -> undef"].startswith("T04") and r["m bad"] == "E0e" and r["M flash"] == "E0d" and r["M usb0 locked"] == "E0d"
          and r["Z0 flash"].startswith("E") and len(r["m peripheral 16-bit"]) == 4 and r["M usb0 unlocked"] == "OK"
          and r["M flash unlocked"] == "E0d" and r["D"] == "OK" and zlps == 1 and len(r["m 30 bytes (64-byte reply)"]) == 60 and "bootloader 0." in after and not m.violations)
    return dict(passed=ok, violations=m.violations, arm_step=pcs == want_arm, thumb_step=tpcs == want_th,
                detail={k: v for k, v in r.items() if len(str(v)) < 60})


def rsp_rcmd(h, cmd, log=None):
    rsp_tx(h, "qRcmd," + cmd.encode().hex())
    out = b""
    while True:
        raw = h.read_until(b"#", 30000000) + h.read_n(2)
        body = raw[raw.rindex(b"$") + 1:-3]
        h.write(b"+")
        if body == b"OK": break
        if body[:1] == b"O": out += bytes.fromhex(body[1:].decode())
        else: out += b"<" + body + b">"; break
    if log is not None: log.append("-> qRcmd,%s\n<- (console output) %s" % (cmd, out.decode(errors="replace").strip()))
    return out.decode(errors="replace")


def t_gdb():
    """a real gdb (gdb-multiarch) through a TCP<->CDC bridge: load, breakpoints, step, finish, crash, detach"""
    d = os.path.join(HERE, "dbgtest"); elf = os.path.join(BUILD, "dbgtest.elf")
    subprocess.run(["arm-none-eabi-gcc", "-mcpu=cortex-a9", "-marm", "-mfloat-abi=soft", "-O1", "-g", "-ffreestanding", "-nostdlib",
                    "-ffunction-sections", "-Wl,-T," + os.path.join(d, "dbgtest.ld"), "-o", elf, os.path.join(d, "dbgtest.c")], check=True)
    m, h = session()
    ur = m.syms["user_return"]
    srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); srv.bind(("127.0.0.1", 0)); srv.listen(1)
    port = srv.getsockname()[1]
    script = """set pagination off
set confirm off
set remotetimeout 60
file %(elf)s
target extended-remote 127.0.0.1:%(port)d
monitor ver
load
compare-sections .text
set $r0 = 5
set $r1 = 7
break compute
continue
bt
info registers r0 r1 pc cpsr
finish
break thumb_fn
continue
info registers pc cpsr
stepi
stepi
stepi
info registers pc cpsr
next
x/8xw &table
set var counter = 0x1234
print/x counter
delete
continue
print/x $r0
print/x $pc
echo ---- second run: deliberate crash in the debuggee ----\\n
set $pc = entry
set $sp = 0x20a00000
set $lr = %(ur)#x
set $cpsr = 0xdf
set $r0 = 0x666
continue
bt
info registers pc lr cpsr
monitor regs
echo ---- monitor still alive, memory policy ----\\n
x/2xw 0x18000000
monitor usb
set $pc = entry
set $r0 = 1
set $r1 = 2
set $lr = %(ur)#x
set $sp = 0x20a00000
continue
print/x $r0
echo ---- write to the flash window must be refused (ends the batch script) ----\n
set {int}0x18000000 = 0
""" % dict(elf=elf, port=port, ur=ur)
    sp = os.path.join(BUILD, "gdbtest.gdb"); open(sp, "w").write(script)
    p = subprocess.Popen(["gdb-multiarch", "-q", "-batch", "-x", sp], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    trace = []
    h.bridge(p, srv, max_seconds=400, trace=trace)
    try: out = p.communicate(timeout=30)[0]
    except subprocess.TimeoutExpired: p.kill(); out = p.communicate()[0] + "\n[gdb killed: timeout]"
    after = ""
    try:
        h.drain(); after = h.cmd("ver")
    except UsbError as e: after = "console after gdb: %s" % e
    pk = []
    for dr, b in trace[:400]:
        s = b.decode("latin1")
        pk.append("%s %s" % (dr, s if len(s) < 110 else s[:110] + "...(%d bytes)" % len(s)))
    ev("gdb: command script", script)
    ev("gdb: session output (gdb-multiarch, real RSP over the emulated USB CDC link)", out)
    ev("gdb: first RSP packets on the wire (of %d chunks)" % len(trace), pk[:70])
    ev("gdb: console after detach", after)
    ev("gdb: image log", ram_log(m)[-1200:])
    exp = ["Loading section .text", "matched", "Breakpoint 1, compute (a=a@entry=5, b=7)", "Value returned is $1 = 196", "Breakpoint 2, thumb_fn",
           "$2 = 0x1234", "SIGTRAP", "SIGSEGV", "crash ()", "DFAR=ffffff00", "configured 1", "$5 = 0x", "Cannot access memory at address 0x18000000"]
    miss = [e for e in exp if e not in out]
    ok = not miss and "bootloader 0." in after and not m.violations
    return dict(passed=ok, missing=miss, violations=m.violations, gdb_lines=len(out.splitlines()))


def t_tool():
    """the real PC programs on a pty (stand-in for /dev/ttyACM0): tools/gdbtool/svc705.py via pyserial, gdb on the tty"""
    import pty, tty
    m, h = session()
    master, slave = pty.openpty(); tty.setraw(slave)
    port = os.ttyname(slave)
    tool = os.path.join(ROOT, "tools", "gdbtool", "svc705.py")
    random.seed(1); data = bytes(random.getrandbits(8) for _ in range(20000))
    fin = os.path.join(BUILD, "tool_put.bin"); fout = os.path.join(BUILD, "tool_get.bin"); blob = os.path.join(BUILD, "tool_blob.bin")
    open(fin, "wb").write(data); open(blob, "wb").write(asm("add r0, r1, r0, lsl #1; bx lr"))
    if os.path.exists(fout): os.remove(fout)
    elf = os.path.join(BUILD, "dbgtest.elf")
    if not os.path.exists(elf): return dict(passed=False, error="run the gdb test first (builds dbgtest.elf)")
    gs = os.path.join(BUILD, "gdbtty.gdb")
    open(gs, "w").write("set pagination off\nload\nbreak thumb_fn\nset $r0 = 3\nset $r1 = 4\ncontinue\nbt\nfinish\ninfo registers pc\nmonitor ver\ndetach\n")
    runs = [("cmd ver", [sys.executable, tool, "-p", port, "cmd", "ver"]),
            ("put", [sys.executable, tool, "-p", port, "put", fin, "0x20200000"]),
            ("get", [sys.executable, tool, "-p", port, "get", "0x20200000", str(len(data)), fout]),
            ("run", [sys.executable, tool, "-p", port, "run", blob, "0x20100000", "0x20", "5"]),
            ("gdb on the tty", ["gdb-multiarch", "-q", "-batch", "-ex", "set confirm off", "-ex", "set remotetimeout 60",
                                "-ex", "file " + elf, "-ex", "target extended-remote " + port, "-x", gs]),
            ("cmd after gdb", [sys.executable, tool, "-p", port, "cmd", "usb"])]
    out = {}
    for name, argv in runs:
        p = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        done = h.bridge_fd(master, p, max_seconds=240)
        if not done: p.kill()
        out[name] = p.communicate()[0].strip() + ("" if done else "\n[TIMEOUT]")
    back = open(fout, "rb").read() if os.path.exists(fout) else b""
    ev("tool: tools/gdbtool/svc705.py (pyserial) and gdb on a pty", ["$ %s\n%s" % (" ".join(a[1:] if a[0] == sys.executable else a).replace(ROOT + "/", ""), out[n]) for n, a in runs])
    ok = ("bootloader 0." in out["cmd ver"] and "verified by the monitor" in out["put"] and back == data and "=RET r0=00000045" in out["run"]
          and "Breakpoint 1, thumb_fn" in out["gdb on the tty"] and "Value returned" in out["gdb on the tty"] and "bootloader 0." in out["gdb on the tty"]
          and "configured 1" in out["cmd after gdb"] and not m.violations)
    return dict(passed=ok, violations=m.violations, get_ok=back == data, outs={k: v[-120:] for k, v in out.items()})


def t_robust():
    """host stops reading, unplug/replug, VBUS0 sense broken (forced pull-up), garbage input"""
    m, h = session()
    out = []
    # 1. a command with a lot of output while the PC does not read at all: the monitor must not hang
    t0 = m.t()
    h.write(b"md 0x20100000 4096\r")
    h.pump(insns=6000000)                                    # nobody polls the IN endpoint
    led_a = len(m.led_log)
    h.pump(lambda: m.t() > t0 + 4.0, insns=40000000)
    led_edges = len(m.led_log) - led_a
    junk = h.drain()
    h.write(b"\r"); back = h.read_until(b"svc> ").decode(errors="replace")
    usb = h.cmd("usb")
    out += ["host not reading: main loop kept running (LED edges in the next seconds: %d), %d bytes were still delivered," % (led_edges, len(junk)),
            "  then the console answers again: %r; %s" % (back[-12:], usb.strip().splitlines()[-2])]
    ok1 = led_edges >= 2 and "svc> " in back and "txdrop" in usb
    # 2. modem-manager style garbage and an over-long line
    g = h.cmd("AT+GCAP") + h.cmd("x" * 500) + h.cmd("ver")
    ok2 = "ERR unknown command" in g and "bootloader 0." in g
    out.append("garbage / 500-char line: handled (%d bytes of answers), console alive" % len(g))
    # 3. unplug -> replug: full re-enumeration
    m.usb.bus_vbus(False); h.pump(insns=200000)
    s1 = (m.usb.pullup(), m.usb.r[0])
    h2 = Host(m); h2.enumerate(); h2.open()
    v = h2.cmd("") + h2.cmd("ver")
    ok3 = (not s1[0]) and "bootloader 0." in v
    out.append("unplug: pull-up released (SYSCFG0 %04x); replug: re-enumerated, console ok" % s1[1])
    # 4. VBUS0 never seen (sense path broken): pull-up forced after 4 s, link still comes up
    mb = boot(machine(vbus_broken=True)); hb = Host(mb)
    tb = mb.t()
    hb.pump(mb.usb.pullup, insns=400000000, chunk=4000)
    forced_at = mb.t() - tb
    hb.enumerate(plug=False); hb.open(); vb = hb.cmd("usb")
    ok4 = mb.usb.pullup() and 3.5 < forced_at < 5.5 and "forced" in vb and not mb.violations
    out.append("VBUS0 sense broken: D+ pull-up forced %.2f s after init; enumerated; `usb`: %s" % (forced_at, vb.strip().splitlines()[1]))
    out += [l for l in ram_log(mb).splitlines() if "VBUS" in l or "forc" in l]
    ev("robustness", out)
    return dict(passed=bool(ok1 and ok2 and ok3 and ok4 and not m.violations), parts=[ok1, ok2, ok3, ok4], violations=m.violations + mb.violations)


P7, PM7, STBCR7 = 0xFCFE301C, 0xFCFE331C, 0xFCFE0430


def _watch_boot(m):
    """boot the image, sampling the bus side every chunk: when D+ / the hub rail went off and on again"""
    u = m.usb
    tr = dict(pull=[], hub=[])
    last = dict(pull=u.pullup(), hub=u.hub_powered())
    tr["pull"].append((0.0, last["pull"])); tr["hub"].append((0.0, last["hub"]))
    a = m.syms["main_loop_running"]
    def until():
        for k, f in (("pull", u.pullup), ("hub", u.hub_powered)):
            v = f()
            if v != last[k]: last[k] = v; tr[k].append((round(m.t(), 4), v))
        return struct.unpack("<I", m.mem(a, 4))[0] == 1
    r = m.run(until=until, chunk=4000, max_seconds=300)
    if r != "until": raise RuntimeError("image did not reach its main loop: %s %s" % (r, m.violations))
    return tr


def _span_off(edges):
    """(time it went off, time it came on again) of the first off phase in a list of (t, level) edges"""
    off = next((t for t, v in edges if not v), None)
    on = next((t for t, v in edges if v and off is not None and t > off), None)
    return off, on


def t_dirty():
    """bootloader 0.7 (usb0.c usb_known_state): entered with the controller as firmware-main leaves it (module clocked, SYSCFG0
    USBE|UPLLE|DPRPU, SUSPM, events enabled, pipe 1 BUF, device configured at address 7, USB3R3V on) it first releases D+ with the
    hub powered (>= 350 ms: the PC drops the old device), then switches USB3R3V off (>= 250 ms), resets the controller and comes
    up as a NEW device: enumeration, CDC, console. Clean entry (after a reset): D+ never on before the rail was off >= 250 ms
    since the start, no violation in either case"""
    m = machine()
    u = m.usb
    m.io[STBCR7] = 0xFD
    m.io[P7] = m._get(P7) | 0x2000
    m.io[PM7] = 0xFFFF & ~0x2000
    u.r[0x00] = 0x0013; u.upll_t = -1.0; u.r[0x102] = 0x4000; u.r[0x30] = 0x9900; u.r[0x36] = 0x0002
    u.pipecfg[1] = dict(cfg=0x4001, buf=8, maxp=64, peri=0); u.pipectr[1] = 1
    u.vbsts = 1; u.dvsq = 3; u.addr = 7
    dirty0 = (u.pullup(), u.hub_powered())
    tr = _watch_boot(m)
    first_sys = next((v for t, off, size, v in u.trace if off == 0x00), None)
    p_off, p_on = _span_off(tr["pull"]); h_off, h_on = _span_off(tr["hub"])
    h = Host(m); dev = h.enumerate(); h.open(); ver = h.cmd("") + h.cmd("ver")
    log = ram_log(m)
    entry = [l for l in log.splitlines() if "usb: entry state" in l]
    ok1 = (dirty0 == (True, True) and first_sys is not None and not first_sys & 0x10 and p_off is not None and h_off is not None
           and h_off - p_off >= 0.35 and h_on is not None and h_on - h_off >= 0.25 and p_on is not None and p_on > h_on
           and "SYSCFG0 0013" in "".join(entry) and "USB3R3V ON" in "".join(entry))
    ok2 = dev["vid"] == 0x1209 and dev["pid"] == 0x0705 and "bootloader 0." in ver and not m.violations
    # clean entry: the reset state (rail off since the reset) - rail kept off until >= 250 ms after the start, D+ only after it
    mc = machine(); tc = _watch_boot(mc)
    hc_on = next((t for t, v in tc["hub"] if v), None); pc_on = next((t for t, v in tc["pull"] if v), None)
    hc = Host(mc); hc.enumerate(); hc.open(); vc = hc.cmd("ver")
    ok3 = hc_on is not None and hc_on >= 0.25 and (pc_on is None or pc_on > hc_on) and "bootloader 0." in vc and not mc.violations
    ev("dirty entry: edges (t, level) of D+ pull-up / hub rail; entry log", ["pull-up %s" % tr["pull"], "hub %s" % tr["hub"]] + entry
       + ["clean entry: pull-up %s hub %s" % (tc["pull"], tc["hub"])] + [l for l in ram_log(mc).splitlines() if "usb: entry state" in l])
    return dict(passed=bool(ok1 and ok2 and ok3), parts=[ok1, ok2, ok3], pull=tr["pull"], hub=tr["hub"], first_syscfg0=first_sys,
                clean=dict(pull=tc["pull"], hub=tc["hub"]), entry=entry, violations=m.violations + mc.violations)


TESTS = dict(enum=t_enum, console=t_console, xfer=t_xfer, go=t_go, monfault=t_monfault, rsp=t_rsp, gdb=t_gdb, tool=t_tool, robust=t_robust, dirty=t_dirty)

if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s usbmon/%-9s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:900]))
        sys.stdout.flush()
    os.makedirs(os.path.join(ROOT, "out"), exist_ok=True)
    with open(os.path.join(ROOT, "out", "usbmon_evidence.txt"), "w") as f:
        f.write("open705 bootloader - USB console / monitor / GDB emulation evidence\n" + "\n".join(EV) + "\n\n===== summary =====\n")
        for n, r in res.items(): f.write("%-9s %s\n" % (n, "PASS" if r.get("passed") else "FAIL"))
    print("TOTAL usbmon: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
