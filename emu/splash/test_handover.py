#!/usr/bin/env python3
"""Bootloader 0.7 -> firmware-main with the screen lit all the way (owner decision 2026-12-20: no dark gap).

    scripts/dk.sh t-splash python3 -u emu/splash/test_handover.py      (after scripts/build.sh AND scripts/build_fw.sh)

Two machines, one radio:
  1. the real boot chain (reset vector -> start code -> bootloader, svcemu.Machine with the UI board) with THIS firmware-main
     (out/open705_fw.fwm) in flash and POWER released (a normal start), up to the jump (fwm_jump);
  2. the product firmware on the firmware rig (emu/diag/rig.py, as emu/fw/test_fw_boot.py) started with the display hardware exactly
     as the bootloader left it: every GPIO register of the LCD ports (3, 5, 6, 7, 8, 10, 11), the VDC5 register store, STBCR9 (VDC5
     clock), the sub-CPU model (mode, backlight, command struct) and the RAM of the front buffer 0x20900000 - the state that survives a
     jump on the radio - up to main loop + 1 s (the firmware's own splash on the panel).
Sampled once per frame period (59.8 Hz) on both sides from the moment the picture is first visible: the panel visible, the backlight
never 0 (the sub-CPU model's level while LCD power is on), rows 0..149 = main/common/splash_art.h exactly. Also: the bootloader handed
over with layer 2 on 0x20900000 and never sent a backlight-0 / standby frame; the firmware took the display over ("taken over from the
bootloader") instead of starting it again; at the end its splash is shown (progress line + firmware line). PNGs out/splash/handover_bl.png
(the panel at the jump) and out/splash/handover_fw.png (main loop + 1 s). Exit code 0 = pass."""
import os, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, EMU); sys.path.insert(0, os.path.join(EMU, "fw"))
import splashlib as S
import testlib, svcemu
from testlib import mk_flash, mk_sd
from svcemu import Machine, SDCard
import test_fw_boot as tb                               # (sets up emu/diag/rig.py for the product image)

FB, FB_BYTES = 0x20900000, 480 * 272 * 2
FRAME = 1 / 59.8
PORTS = (3, 5, 6, 7, 8, 10, 11)
REGION = b"".join(struct.pack("<480H", *row) for row in S.region565())


class Sampler:
    """one look per frame period: visible, backlight, layer address, region bytes"""
    def __init__(self, tag, board, mem, t):
        self.tag, self.b, self.mem, self.t = tag, board, mem, t
        self.next = None; self.n = 0; self.bad = []; self.started = False

    def __call__(self):
        now = self.t()
        if self.next is not None and now < self.next: return
        self.next = now + FRAME
        st = self.b.picture_state(); vis = self.b.picture_visible()
        if not self.started:
            if not (vis and st["backlight"]): return            # (bootloader side: from the first lit picture on)
            self.started = True
        self.n += 1
        geo = self.b.vdc5.geometry()
        region = self.mem(geo["fb"], len(REGION)) if geo["fb"] else b""
        why = []
        if not vis: why.append("picture not visible %s" % st)
        if not st["backlight"]: why.append("backlight 0")
        if region != REGION: why.append("rows 0..149 differ from splash_art.h (layer at %08x)" % geo["fb"])
        if why and len(self.bad) < 6: self.bad.append("%s t=%.3f s: %s" % (self.tag, now, "; ".join(why)))


def bootloader_phase(fwm):
    m = Machine(mk_flash(fwm), SDCard(mk_sd({})), testlib.syms(), usb=False, ui=True)
    smp = Sampler("bootloader", m.ui, m.mem, m.t)
    m.stop_at["handover"] = True
    def u():
        if m.phase == "svc": smp()
        return False
    r = m.run(until=u, chunk=20000, max_seconds=900)
    return m, smp, r


def carry(m):
    """what survives the jump on the radio: the display side of the hardware + the front buffer RAM"""
    b = m.ui
    return dict(gpio={k: v for k, v in b.gpio.r.items() if k[1] in PORTS}, vdc5=dict(b.vdc5.r), stbcr9=b.cpg.r.get(0xFCFE0438, 0xFF),
                sub=dict(mode=b.sub.mode, backlight=b.sub.backlight, cmd=bytes(b.sub.cmd)), ram=bytes(m.mem(FB, FB_BYTES)))


def firmware_phase(state):
    def extra(s):
        b = s.board
        b.gpio.r.update(state["gpio"]); b.vdc5.r.update(state["vdc5"]); b.cpg.r[0xFCFE0438] = state["stbcr9"]
        b.sub.mode = state["sub"]["mode"]; b.sub.backlight = state["sub"]["backlight"]; b.sub.cmd = bytearray(state["sub"]["cmd"])
        s.m.uc.mem_write(FB, state["ram"])
    s = tb.session(extra=extra, boot=False)
    smp = Sampler("firmware", s.board, s.m.mem, s.m.t); smp.started = True       # (the panel must be lit from the first instruction on)
    smp()
    r = s.m.run(until=lambda: smp() or s.u32("main_loop_running") == 1, chunk=20000, max_seconds=1200)
    t_end = s.m.t() + 1.0
    s.m.run(until=lambda: smp() or s.m.t() >= t_end, chunk=20000, max_seconds=1200)
    return s, smp, r


def rescue(fwm, sub_state):
    """the rescue path from a lit hand-over: firmware-main never confirms (here: the watchdog reset right after the jump). A reset clears
    the chip (pins, VDC5, CPG: a fresh machine), only the sub-CPU on the hold rail keeps mode 2 and its backlight. The bootloader's next
    start must bring its display up as always (picture visible, start screen, wake + backlight frames, no violation) and hand over lit again"""
    sys.path.insert(0, os.path.join(EMU, "uimodel"))
    from board import Board
    ub = Board(); ub.sub.mode = sub_state["mode"]; ub.sub.backlight = sub_state["backlight"]; ub.sub.cmd = bytearray(sub_state["cmd"])
    m = Machine(mk_flash(fwm), SDCard(mk_sd({})), testlib.syms(), usb=False, ui=ub)
    smp = Sampler("rescue", m.ui, m.mem, m.t)
    m.stop_at["handover"] = True
    r = m.run(until=lambda: (m.phase == "svc" and smp()) or False, chunk=20000, max_seconds=900)
    b = m.ui; bad = list(smp.bad); fr = [f.hex() for f in b.sub.frames]
    if not m.handover: bad.append("rescue: no hand-over (%s)" % r)
    if not (b.picture_visible() and b.sub.backlight) or b.vdc5.geometry()["fb"] != FB: bad.append("rescue: not lit at the jump %s" % b.picture_state())
    if fr[:2] != ["fba4a4fe", "fc000028fe"]: bad.append("rescue: frames %s" % fr)
    if m.violations: bad.append("rescue: violations %s" % m.violations[:3])
    if smp.n < 2: bad.append("rescue: only %d lit frames" % smp.n)
    return bad, dict(rescue_frames=fr, rescue_lit_frames=smp.n)


def main():
    t0 = time.time(); bad = []
    fwm = open(os.path.join(ROOT, "out", "open705_fw.fwm"), "rb").read()
    m, sb, r = bootloader_phase(fwm)
    b = m.ui
    fr = [f.hex() for f in b.sub.frames]
    geo = b.vdc5.geometry()
    if not m.handover: bad.append("bootloader: no hand-over (%s) %s" % (r, m.violations[:3]))
    if geo["fb"] != FB: bad.append("bootloader: layer 2 at %08x at the jump, want %08x" % (geo["fb"], FB))
    if not (b.picture_visible() and b.sub.backlight): bad.append("bootloader: panel dark at the jump %s" % b.picture_state())
    if "fc000000fe" in fr or "fba3a3fe" in fr: bad.append("bootloader: backlight-0 / standby frame sent: %s" % fr)
    if m.violations: bad.append("bootloader: violations %s" % m.violations[:3])
    S.write_png(os.path.join(S.OUT, "handover_bl.png"), *b.framebuffer(m.mem))
    bad += sb.bad
    if sb.n < 2: bad.append("bootloader: only %d lit frames sampled" % sb.n)      # (the emulated chain is lit ~3 frames before the jump)
    s, sf, r2 = firmware_phase(carry(m))
    fb = s.board
    ffr = [f.hex() for f in fb.sub.frames]
    log = s.ram_log()
    said = s.m.mem(s.syms["splash_said"], 41).split(b"\0")[0].decode(errors="replace")
    if r2 != "until": bad.append("firmware: main loop not reached (%s)" % r2)
    if "taken over from the bootloader" not in log: bad.append("firmware: display not taken over: %s" % [l for l in log.splitlines() if "hmi" in l])
    if "fc000000fe" in ffr or "fba3a3fe" in ffr: bad.append("firmware: backlight-0 / standby frame sent: %s" % ffr)
    if not said or s.u32("gfx_flips") == 0: bad.append("firmware: own splash not shown (progress %r, flips %d)" % (said, s.u32("gfx_flips")))
    w, h, pix = fb.framebuffer(s.m.mem)
    S.write_png(os.path.join(S.OUT, "handover_fw.png"), w, h, pix)
    bgc = S.region_rgb()[2][2]
    if sum(1 for y in range(160, 196) for x in range(w) if pix[y][x] != bgc) < 300: bad.append("firmware: no firmware line on its splash")
    bad += sf.bad
    tb.common(s, bad)
    rb, rres = rescue(fwm, dict(mode=fb.sub.mode, backlight=fb.sub.backlight, cmd=bytes(fb.sub.cmd)))     # (the state the firmware left in the sub-CPU)
    bad += rb
    res = dict(bootloader_frames=sb.n, firmware_frames=sf.n, bl_sub_frames=fr, fw_sub_frames=ffr[:4], progress=said, secs=round(time.time() - t0, 1), **rres)
    print("%s splash/handover %s" % ("PASS" if not bad else "FAIL", dict(bad=bad, **res)))
    print("TOTAL handover: %d/1 passed" % (0 if bad else 1))
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
