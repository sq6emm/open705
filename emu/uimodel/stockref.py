"""Reference register sequences taken from the stock application (see stockfw.py).

lcd_sequence(): everything the stock graphics start-up writes for the LCD - pin functions, module
clock, panel clock, VDC5 timing/output/layer registers - as read-modify-write steps
(address, size, mask, value): `reg = (reg & ~mask) | value`. The mask of each step is found by
running the same stock code twice, with never-written registers reading as all-zeros and as
all-ones: bits that follow the read value are "preserved", the rest is what stock forces.
Stock functions used (IC-705 E 1.40 RAM addresses):
  FUN_2019971c  graphics_drv_wrapper init: callback FUN_201995bc (STBCR9, STBREQ/STBACK, LCD pins,
                LCD_ON = P6_7 high), R_VDC5_Initialize FUN_2012821c, FUN_201283b4, FUN_20128484
  FUN_20199058  layer 0 = VDC5 graphics 2: RGB565 480x272, stride 960 (FUN_20128788)
  FUN_2019931c  start (FUN_2012889c)
The stock frame buffer address (0x208AE000, GR2_FLM2) is reported separately: a probe uses its own.
"""
import struct
from stockfw import Stock, BASE

MAIN_ENTRY = 0x200052A8        # C main (RTOS start): reached after the scatter-load from reset
GR2_FLM2 = 0xFCFF770C
STBACK = 0xFCFE0044
LCD_RANGES = ((0xFCFF7400, 0xFCFF8000), (0xFCFE3000, 0xFCFE8000), (0xFCFE0000, 0xFCFE0500))


def boot(s=None):
    s = s or Stock()
    s.run(BASE, MAIN_ENTRY, max_insns=40_000_000)
    return s


def _lcd_run(baseline):
    s = boot()
    written = set()
    def rh(a, size):
        if a == STBACK: return 0
        if a in written: return None
        return baseline & ((1 << (8 * size)) - 1)
    def wh(a, size, v): written.add(a)
    s.read_hook, s.write_hook = rh, wh
    marks = [len(s.log)]
    s.w32(0x20900000, 1)                                    # channel mask: VDC5 channel 0
    if s.call(0x2019971C, 0x20900000): raise RuntimeError("stock graphics init failed")
    marks.append(len(s.log))
    P = s.r32(0x2013D8D8)                                   # layer description used by FUN_2013d15c
    fmt, base, stride, fi = s.r8(P), s.r32(P + 8) + s.r32(P + 4), s.r32(P + 0xC), s.r8(P + 0x14)
    if s.call(0x20199058, 0, fmt, base, stride, fi, P + 0x16): raise RuntimeError("stock layer set-up failed")
    marks.append(len(s.log))
    loc = 0x20900010
    s.uc.mem_write(loc, b"\xff" * 8)
    s.uc.mem_write(loc + {3: 0, 4: 1, 5: 2, 6: 3}.get(fmt, 2), bytes([2 if fmt == 3 else 3]))
    if s.call(0x2019931C, 0, loc): raise RuntimeError("stock display start failed")
    marks.append(len(s.log))
    return s, marks, dict(fmt=fmt, fb=base, stride=stride)


def lcd_sequence():
    """-> (steps, info); steps = [(phase, kind, addr, size, mask, value)], kind 'w' or 'wait0'
    (wait0: poll until (reg & mask) == 0, the STBACK acknowledge loop of the stock callback)"""
    s0, m0, info = _lcd_run(0)
    s1, m1, _ = _lcd_run(0xFFFFFFFF)
    steps = []
    for ph, name in enumerate(("init", "layer", "start")):
        l0, l1 = s0.log[m0[ph]:m0[ph + 1]], s1.log[m1[ph]:m1[ph + 1]]
        if [(k, a, sz) for k, a, sz, v, pc in l0] != [(k, a, sz) for k, a, sz, v, pc in l1]:
            raise RuntimeError("stock LCD code path depends on register read-back (%s)" % name)
        waited = False
        for (k, a, sz, v0, pc), (_, _, _, v1, _) in zip(l0, l1):
            if not any(lo <= a < hi for lo, hi in LCD_RANGES): raise RuntimeError("unexpected stock access %08x" % a)
            if k == "r":
                if a == STBACK and not waited: steps.append((name, "wait0", a, sz, 0x20, 0)); waited = True
                continue
            full = (1 << (8 * sz)) - 1
            mask = ~(v0 ^ v1) & full
            steps.append((name, "w", a, sz, mask, v0 & mask))
    return steps, info


def final_state(steps, baseline=0, fb=None):
    """apply the steps to registers that start at `baseline`; -> {addr: value}"""
    reg = {}
    for ph, kind, a, sz, mask, val in steps:
        if kind != "w": continue
        full = (1 << (8 * sz)) - 1
        if fb is not None and a == GR2_FLM2: val = fb
        reg[a] = (reg.get(a, baseline & full) & ~mask & full) | val
    return reg


def subcpu_frames():
    """The frames the stock application itself composes for the sub-CPU, taken from its DMA transmit
    buffer at the moment it starts the transfer (FUN_20120960: DMAC channel 15, N0SA 0xE82005C0,
    N0TB 0xE82005C8, CHCTRL 0xE82005E8). -> {name: bytes}"""
    from board import Board
    st = boot()
    Board(policy=False).attach_stock(st)
    for f in (0x20072CE4, 0x20005B6C, 0x20125688, 0x20124618, 0x2012448C, 0x20124550, 0x20006008): st.stub(f, 0)   # delays, IRQ registration
    st.stub(0x201207CC, 1)                                      # "link is up"
    st.call(0x2011C458, 0); st.call(0x20120EC4)                 # port set-up, SCIF3 init
    model_w = st.write_hook
    cap = []
    def wh(a, size, v):
        model_w(a, size, v)
        if a == 0xE82005E8 and v & 1:                           # DMA start = the frame is complete
            cap.append(bytes(st.uc.mem_read(st.reg.get(0xE82005C0, 0), st.reg.get(0xE82005C8, 0))))
            st.uc.emu_stop()
    st.write_hook = wh
    def frame(fn, *args):
        try: st.call(fn, *args, max_insns=3_000_000)
        except RuntimeError: pass                               # stopped at the DMA start on purpose
        model_w(0xFCFE311C, 4, 0x08000800)                      # SCTRG back to idle for the next one
        return cap.pop() if cap else None
    out = {}
    out["cold-start mode (FUN_20120bdc)"] = frame(0x20120BDC)
    out["operate mode (FUN_20120b50)"] = frame(0x20120B50)
    out["power-down mode (FUN_20120b80)"] = frame(0x20120B80)
    out["report request (FUN_201214f8)"] = frame(0x201214F8)
    st.call(0x20121C24, 0)
    out["first data frame (FUN_20121c24(0) + FUN_20121c88)"] = frame(0x20121C88)
    cur, base = st.r32(0x20121F80), st.r32(0x20121F8C)          # wire image of the command struct, its source
    st.uc.mem_write(cur - 0x4C, bytes(st.uc.mem_read(cur, 0x16)))    # as if that frame had been sent
    st.uc.mem_write(base + 0x72, struct.pack("<H", 40))         # backlight level 40
    out["backlight 40 (FUN_20121c88)"] = frame(0x20121C88)
    out["operate-init, whole struct with key thresholds (FUN_201211b4)"] = frame(0x201211B4)
    return out


if __name__ == "__main__":
    steps, info = lcd_sequence()
    print("stock layer: format %d, frame buffer %08x, stride %d" % (info["fmt"], info["fb"], info["stride"]))
    for st in steps: print("%-5s %-5s %08x %d mask %08x val %08x" % st)
