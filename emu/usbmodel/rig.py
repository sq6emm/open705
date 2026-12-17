"""Test rig: the bootloader body loaded straight into RAM at 0x20005000 (as the boot stage leaves it:
ARM, SVC mode, IRQ/FIQ masked, MMU/caches off), USB0 model + host attached. The full boot chain is
covered by emu/test_core.py; this skips it so the USB/monitor tests start in a second."""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, EMU)
import svcemu
from svcemu import Machine, LOAD
import usbmodel
from usbmodel.host import Host, UsbError

BUILD = os.path.join(ROOT, "build")


def machine(vbus_broken=False, flash=None, **kw):
    syms = svcemu.load_syms(os.path.join(BUILD, "svc.sym"))
    if flash is None:
        p = os.path.join(ROOT, "inputs", "dump1.bin")
        flash = open(p, "rb").read() if os.path.exists(p) else b"\xff" * 0x1000000
    m = Machine(flash, None, syms, usb=False, **kw)
    m.usb = usbmodel.attach(m, vbus_broken=vbus_broken)
    # Unicorn reports permanently-undefined encodings (udf, used as breakpoints) as "invalid
    # instruction" instead of raising the UNDEF exception: turn that into the harness' undef entry.
    from unicorn import UC_HOOK_INSN_INVALID
    from unicorn.arm_const import UC_ARM_REG_PC
    def invalid(uc, ud):
        pc = uc.reg_read(UC_ARM_REG_PC)
        m.pending_exc = ("undef", pc, pc)
        return False
    m.uc.hook_add(UC_HOOK_INSN_INVALID, invalid)
    # GIC + IRQ delivery (the base harness injects synchronous exceptions only): checked between
    # execution chunks; entry exactly like _inject() does it for aborts (IRQ mode, vector +0x18).
    from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_SPSR, UC_ARM_REG_LR
    base_run = m.run
    def irq_poll():
        uc = m.uc
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        if m.pending_exc is None and not (cpsr & 0x80) and m.gic.pending():
            uc.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F & ~0x0600FC00) | 0x12 | 0x80)
            uc.reg_write(UC_ARM_REG_SPSR, cpsr)
            uc.reg_write(UC_ARM_REG_LR, m.pc + 4)
            m.exc_log.append(("irq", m.pc, 73)); m.gic.injected += 1
            m.pc = LOAD + 0x18
    def run(until=None, **kw):
        def u():
            irq_poll()
            return until() if until else False
        return base_run(until=u, **kw)
    m.run = run
    img = open(os.path.join(BUILD, "svc.bin"), "rb").read()
    m.uc.mem_write(LOAD, img)
    m.phase = "svc"
    m.pc = LOAD
    m.entry_state = dict(sp=0, cpsr=0x1D3, t=0)
    return m


def boot(m, max_seconds=300):
    a = m.syms["main_loop_running"]
    r = m.run(until=lambda: struct.unpack("<I", m.mem(a, 4))[0] == 1, max_seconds=max_seconds)
    if r != "until": raise RuntimeError("image did not reach its main loop: %s %s" % (r, m.violations))
    return m


def ram_log(m):
    """the image's RAM log ring as text (main/bootloader/core/log.c: static ring[0x4000] + ring_w/ring_n)"""
    s = m.syms
    if "ring" not in s: return ""
    raw = m.mem(s["ring"], 0x4000)
    return raw.rstrip(b"\0").decode(errors="replace")
