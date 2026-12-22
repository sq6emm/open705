"""Helpers of the operator-UI suites of the product firmware (fw-ui, fw-input): the receiver rig of rxrig.py with the panorama
frames of our IF-DSP program (test_m_radio.ScopeSharc, made CONSTANT here so the scope and its waterfall converge to a fixed
picture), the operator's hands (panel keys, the four knobs, the touch panel, the POWER key), the application's text rows
(rad_text), and a pure-stdlib PNG reader / writer for the pixel goldens (no PIL in the tools container).

Hands (as in emu/diag/test_m_radio.py):
  main dial   s.board.mtu.rotate(1, n)           quadrature counts (MAIN steps = counts / dialdiv in the RT-core)
  DIAL-B      s.board.enc_step(1, +-1) per count  AF / RF / SQL
  DIAL-A      s.board.enc_step(0, +-1) per count  TWIN PBT
  DIAL-C      s.board.enc_step(2, +-1), 4 counts a detent (MULTI)
  keys        s.board.sub.set_keys(1 << bit) (bits: 0 TWIN PBT push, 1 MULTI push, 2 RIT, 3 MENU, 4 AF/RF/SQL push, 5 CALL, 6 VOX,
              7 FUNCTION, 8 M.SCOPE, 9 QUICK, 10 EXIT, 11 SPEECH, 12 AUTOTUNE, 13 SCAN, 14 MPAD, 15 XFC); held > 0.6 s = HOLD
  touch       s.board.touch.touch(x, y) ... s.board.touch.release()
  POWER       s.m.pwrk(t): 1 = up, 0 = pressed (emu/diag/rig.py)"""
import os, struct, sys, types, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag"))
import rxrig
import dsprig
import test_m_ifdsp as ti
import test_m_radio as tr

# screens (main/firmware/app/ui.h enum order)
SC = dict(MAIN=0, SCOPE=1, ANALOG=2, DUAL=3, BAND=4, MENU=5, XVTR=6, FREQ=7, GROUP=8, EDIT=9, CHOICE=10, POPUP=11, FUNC=12, MPOP=13, DIGI=14, KBD=15, MODE=16, FILTER=17, DGMODE=18, DGSUB=19, DGIMG=20, FDV=21, APRS=22, MAP=23, PMR=24, DATV=25, MOTION=26, GPS=27, METER=28)   # (20261222v95: + METER) (20261219: + APRS, MAP, PMR; 20261220: DATV, MOTION, GPS) (v24: FUNC, MPOP; M3 DIGI; v04 KBD; 20261218 the pickers of home screen B)
SC_NAME = {v: k for k, v in SC.items()}
K_PBT, K_MULTI, K_RIT, K_MENU, K_AFPUSH, K_CALL, K_VOX, K_FUNCTION, K_MSCOPE, K_QUICK, K_EXIT, K_SPEECH, K_AUTOTUNE, K_SCAN, K_MPAD, K_XFC = range(16)
STATIONS = ((7075000, -73.0), (7080000, -60.0))


class ConstScopeSharc(tr.ScopeSharc):
    """ScopeSharc whose frames carry the SAME bins every time (test_m_radio.scope_frame with the random seed 0; only the header's
    sequence number counts on): the spectrum, the smoothed trace, the waterfall history and the 3D view converge to a fixed
    picture, so a golden of a screen with the scope can be exact once the history is full"""
    def _tick(self):
        ti.MSharc._tick(self)
        if self.state != "running": return
        rb = self.b.rxm.b
        w = rb.ifdsp.p.get(0x6C, 0); rate = (w >> 16) & 0xFF
        if not rate: return
        now = self.b.now()
        if now < getattr(self, "sc_next", 0.0): return
        self.sc_next = now + 1.0 / (10 * rate); self.sc_seq = (getattr(self, "sc_seq", 0) + 1) & 0xFF
        words, bins = tr.scope_frame(self.b.rxm, (w >> 8) & 3, 0)
        words[0] = (words[0] & ~0x00FF0000) | (self.sc_seq << 16)
        rb.scope_sent = getattr(rb, "scope_sent", 0) + 1
        words = words + [0] * getattr(rb, "scope_pad", 2)
        self.pending.extend((now + dsprig.Q_W, x) for x in words)


def session(stations=STATIONS, settle=1.0, **kw):
    """a product-firmware session on the receiver rig WITH the panorama frames (constant), run past RX_START + settle seconds.
    (rxrig.ti is swapped for a copy whose MSharc is ConstScopeSharc; test_m_ifdsp itself stays untouched)"""
    if rxrig.ti is ti or getattr(rxrig.ti, "MSharc", None) is not ConstScopeSharc:
        rxrig.ti = types.SimpleNamespace(**vars(ti)); rxrig.ti.MSharc = ConstScopeSharc
    s = rxrig.session(stations=stations, **kw)
    s.run_for(settle)
    return s


# ---------------------------------------------------------------- the application's view
def row(s, i): return s.m.mem(s.syms["rad_text"] + 41 * i, 41).split(b"\0")[0].decode(errors="replace")
def rows(s): return [row(s, i) for i in range(9)]
def i32(s, name, off=0): return struct.unpack("<i", s.m.mem(s.syms[name] + off, 4))[0]
def cstr(s, name, n=41): return s.m.mem(s.syms[name], n).split(b"\0")[0].decode(errors="replace")
def msg(s): return cstr(s, "rad_msg")
def screen(s): return SC_NAME.get(s.u32("ui_cur"), s.u32("ui_cur"))
def sync3d(s, limit=2.0):
    """20261219v11: on a screen with the 3D surface, run until a surface has just been finished whose glide phase is 0 (rad_3d_ph) and
    its flip reached the panel: a golden of a 3D screen is then taken at the same point of the 3D cadence every time, whatever the
    main loop's pass timing (a few instructions moved by an unrelated change shifted the capture by a frame before). No 3D surface
    within 0.35 s (2D screens): nothing waited for."""
    if "rad_3d_ph" not in s.syms: return False
    f0 = s.u32("rad_3d_frames"); t0 = s.m.t()
    while s.m.t() - t0 < limit:
        s.run_for(0.002)
        f = s.u32("rad_3d_frames")
        if f != f0:
            if i32(s, "rad_3d_ph") == 0:
                s.run_for(0.03)                                     # (the LCD_FLIP of this pass: the RT-core copies it on its next passes)
                return True
            f0 = f
        elif s.m.t() - t0 > 0.35: return False
    return False
def safe_call(s, name, *args):
    """s.m.call(name, ...) at a point where the image is not inside the command / stream ring code: a host call made while the
    stopped CPU is in the middle of o705_ring_put (the application's own command) runs a second ring_put inside the first one and
    the command is lost or refused (seen 20261219: fw-ui freq_txcolour, `command seq N refused: EINVAL` - a timing accident of where
    the emulator's run stopped, not a firmware fault: on the radio nothing calls into the application from outside). The rig's
    call (emu/diag/rig.py) now leaves these functions itself before every call, for every suite; this name stays for the readers."""
    return s.m.call(name, *args)
def app_log(s):
    n = s.u32("app_log_n")
    return [s.m.mem(s.syms["app_log"] + 96 * (i % 16), 96).split(b"\0")[0].decode(errors="replace") for i in range(max(0, n - 16), n)]


def sane(s, bad):
    """test_fw_rx.sane (no violation / exception / watchdog, NOTHING TRANSMITTED: no TXS of the sub-CPU, no TX word, no EEPROM
    write, no FB A1, no word refused by the receive guard) - with word 6C (our IF-DSP program's scope rate / span / average)
    accepted: the IF-DSP model knows only the stock opcodes and lists 6C as one the stock firmware never sends"""
    import test_fw_rx as fr
    errs = s.board.ifdsp.errors
    s.board.ifdsp.errors = [e for e in errs if "opcode 6c never sent by the stock firmware" not in e]
    try: fr.sane(s, bad)
    finally: s.board.ifdsp.errors = errs
    if s.u32("app_cmd_drops"): bad.append("application commands dropped: %d" % s.u32("app_cmd_drops"))


# ---------------------------------------------------------------- hands
def key(s, bit, hold=0.3, after=0.5):
    """a panel key: short (0.3 s) or held (hold > 0.6 s = the HOLD edge)"""
    s.board.sub.set_keys(1 << bit); s.run_for(hold); s.board.sub.set_keys(0); s.run_for(after)
def tap(s, x, y, hold=0.2, after=0.4):
    s.board.touch.touch(x, y); s.run_for(hold); s.board.touch.release(); s.run_for(after)
def long_tap(s, x, y, after=0.5): tap(s, x, y, hold=1.0, after=after)
def dg_pick(s, i, after=0.8):
    """the decoder picker (DGMODE, open): MORE until the page of index i is shown, then its tile"""
    for _ in range(4):
        if s.u32("rad_sel") // DG_PAGE == i // DG_PAGE: break
        tap(s, *DG_PAGEKEY, after=0.3)
    tap(s, *DG_TILE[i % DG_PAGE], after=after)
def dial(s, n, after=0.4): s.board.mtu.rotate(1, n); s.run_for(after)
def _enc(s, ch, n, per=1, after=0.3):
    for i in range(abs(n) * per): s.board.enc_step(ch, 1 if n > 0 else -1); s.run_for(0.01)
    s.run_for(after)
def knob_af(s, n, after=0.3): _enc(s, 1, n, 1, after)          # DIAL-B counts
def knob_pbt(s, n, after=0.3): _enc(s, 0, n, 1, after)         # DIAL-A counts
def multi(s, n, after=0.3): _enc(s, 2, n, 4, after)            # DIAL-C detents (4 counts each)
def power_key(s, secs, after=0.5):
    """POWER pressed for secs from now (the RT-core: 30 ms .. 1.5 s = PRESS on release, 2 s = HOLD while down)"""
    t0 = s.m.t(); old = s.m.pwrk
    s.m.pwrk = lambda t: 0 if t0 <= t < t0 + secs else 1
    s.run_for(secs + after)
    s.m.pwrk = old


# ---------------------------------------------------------------- touch targets (main/firmware/ui/*.LAY: the centre of a widget)
def centre(x, y, w, h): return x + w // 2, y + h // 2
# 20261218 (UI consistency, docs/UI_CONSISTENCY.md): every key row y 226..270 (44 px), 8 px margins, 6 px gaps; the old centres stay inside
KEYS6 = [centre(8, 226, 72, 44), centre(86, 226, 72, 44), centre(164, 226, 72, 44), centre(242, 226, 72, 44), centre(320, 226, 73, 44), centre(399, 226, 73, 44)]
# 20261216v04 (owner: no MENU / SCOPE soft keys on the home screens - the physical MENU and M.SCOPE keys are just below them): the
# home screens' key rows (20261218: y 226..270, 44 px), spread over the width with 8 px margins and 6 px gaps
HOME_Y, HOME_H = 226, 44
def _home_row(ws): return [centre(8 + sum(ws[:i]) + 6 * i, HOME_Y, w, HOME_H) for i, w in enumerate(ws)]
# 20261222v96: ANALOG and DUAL have home's header (MAIN_* targets) and no key row any more
ANALOG_NEEDLE, ANALOG_TX, ANALOG_XVTR = centre(8, 78, 290, 98), centre(336, 130, 64, 44), centre(404, 130, 64, 44)
DUAL_TX, DUAL_SWAP, DUAL_XVTR = centre(130, 80, 62, 44), centre(338, 80, 64, 44), centre(408, 80, 64, 44)
# 20261222v95: SCOPE in the home screen's style - no key row; the header as MAIN (MAIN_BANDT / MAIN_MODE / MAIN_FIL / MAIN_FREQ / MAIN_METER
# hit the same widgets there) and the scope's value chips (64 x 44) right of the S-meter: AGC, P.AMP, span, 2D / 3D
SCOPE_AGC, SCOPE_PAMP, SCOPE_SPAN, SCOPE_VIEW = (centre(198 + 70 * k, 80, 64, 44) for k in range(4))
SCOPE_SC = (0, 139, 480, 119)                       # the panorama's rectangle
SCOPE_TX = centre(130, 80, 62, 44)                  # the TX key (tap = TX, hold 1 s = TUNE): was the header's top right corner (454, 11)
# 20261222v95: the METER screen (METER.LAY): the header as MAIN, the analog meter (tap = next meter, hold = peak needle); reached by M.SCOPE (v97; the MODE sheet tile is gone)
METER_FACE = centre(8, 78, 464, 174)
METER_TX = centre(404, 84, 64, 44)                  # (20261222v99) the TX key in the face's top right corner (the FIL chip's column)
def menu_key(s, **kw): key(s, K_MENU, **kw)         # (the MENU soft key is gone from the home screens: the physical key)
MENU_TILE = [centre(8 + 117 * (g % 4), 28 + 50 * (g // 4), 111, 44) for g in range(16)]     # (v21: the Equalizer; M4: 13 tiles 4 x 4, WLAN 11, Bluetooth 12; 20261218: Time 13, Spots 14, APRS 15)
# 20261218 home screen B (main/firmware/ui/MAIN.LAY, BAND.LAY, MODE.LAY, FILTER.LAY): no key row; the amber MHz digits = BAND sheet, two value chips
MAIN_BANDT = (24, 50)                               # the band target ("7" of 7.074.000: x 8..39, the frequency y 22..73)
MAIN_MODE, MAIN_FIL = centre(336, 26, 64, 44), centre(404, 26, 64, 44)
BAND_TILE = [centre(8 + 94 * (b % 5), 84 + 47 * (b // 5), 88, 44) for b in range(19)]   # (20261218v30: 4 rows; 15..18 = the transverter bands)
MODE_TILE = [centre(8 + 94 * (m % 5), 84 + 63 * (m // 5), 88, 57) for m in range(13)]   # MODE.LAY (20261219: 5 x 3, tile 10 = USB-D, 11 FreeDV, 12 PMR)
DG_PAGE = 10                                                                              # DGMODE.LAY tiles a page (20261218: paged, MORE key k4)
DG_TILE = [centre(8 + 94 * (m % 5), 40 + 93 * (m // 5), 88, 87) for m in range(DG_PAGE)]   # DGMODE.LAY (20261218): the 10 tiles of the page shown
DG_PAGEKEY = centre(320, 226, 152, 44)                                                    # DGMODE.LAY k4: MORE n/2 = the next page
DG_N = 19                                                                                 # decoders in the picker: FT8 .. MFSK | DSC POCSAG AX.25 RTTY NAVTEX ACARS PSK SSTV WEFAX
# DG_IDX: the picker index of a decoder (dg.h DG_* - DG_FT8)
DG_IDX = dict(FT8=0, FT4=1, WSPR=2, JT4=3, PI4=4, Q65=5, CW=6, OLIVIA=7, CONTESTIA=8, MFSK=9, DSC=10, POCSAG=11, AX25=12,
              RTTY=13, NAVTEX=14, ACARS=15, PSK=16, SSTV=17, WEFAX=18)
PMR_KEY = [centre(8 + 67 * k, 226, 61, 44) for k in range(7)]       # PMR.LAY keys: BACK CH- CH+ TONE- TONE+ SCAN SQL (20261219: the common key row)
DG_SUB = [centre(8 + 94 * (i if i < 3 else i - 3 if i < 7 else i - 7), 30 + 68 * (0 if i < 3 else 1 if i < 7 else 2), 88, 62) for i in range(12)]   # DGSUB.LAY (v27): 15A-C 30A-D 60A-E
DG_MODEKEY = centre(86, 226, 72, 44)                                                                   # DIGI.LAY k2: the decoder picker     # LSB USB CW CW-R RTTY / RTTY-R AM FM WFM DV
FIL_TILE = [centre(8 + 157 * f, 84, 150, 180) for f in range(3)]                         # FIL1 FIL2 FIL3
def list_row(k, x=300): return x, 28 + 39 * k + 19              # GROUP / CHOICE: list y 28, 5 rows of 39 px (x: right two thirds = +)
EDIT_INC, EDIT_DEC, EDIT_OK, EDIT_CANCEL = centre(322, 104, 150, 116), centre(8, 104, 150, 116), centre(243, 226, 229, 44), centre(8, 226, 229, 44)
CHOICE_OK, CHOICE_CANCEL = centre(359, 226, 111, 44), centre(8, 226, 111, 44)
MAIN_FREQ, MAIN_METER, MAIN_SCOPE = centre(8, 22, 324, 52), centre(8, 80, 120, 48), (0, 128, 480, 130)
FREQ_PAD = {c: centre(236 + 60 * cx, 28 + 50 * cy, 54, 44) for cy, line in enumerate(("789M", "456K", "123D", ".0CE")) for cx, c in enumerate(line)}


# ---------------------------------------------------------------- pixels: the LCD front buffer, PNG files (stdlib only)
def grab(s):
    """the panel as it shows it: (w, h, rows of (r, g, b)) from the VDC5's front buffer (uimodel/board.py framebuffer)"""
    return s.board.framebuffer(s.m.mem)

def write_png(path, w, h, rows):
    raw = b"".join(b"\0" + bytes(c for px in r for c in px) for r in rows)
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

def read_png(path):
    """8-bit RGB / RGBA / grey PNG, not interlaced (all five filter types) -> (w, h, rows of (r, g, b))"""
    d = open(path, "rb").read()
    if d[:8] != b"\x89PNG\r\n\x1a\n": raise ValueError("%s: not a PNG" % path)
    p, idat, w = 8, b"", None
    while p < len(d):
        n, t = struct.unpack(">I4s", d[p:p + 8]); body = d[p + 8:p + 8 + n]; p += 12 + n
        if t == b"IHDR":
            w, h, depth, ctype, comp, filt, inter = struct.unpack(">IIBBBBB", body)
            if depth != 8 or ctype not in (0, 2, 4, 6) or inter: raise ValueError("%s: unsupported PNG (depth %d type %d interlace %d)" % (path, depth, ctype, inter))
        elif t == b"IDAT": idat += body
        elif t == b"IEND": break
    bpp = {0: 1, 2: 3, 4: 2, 6: 4}[ctype]; stride = w * bpp
    raw = zlib.decompress(idat); out = []; prev = bytearray(stride); q = 0
    for y in range(h):
        ft = raw[q]; line = bytearray(raw[q + 1:q + 1 + stride]); q += 1 + stride
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0; b = prev[i]; c = prev[i - bpp] if i >= bpp else 0
            if ft == 1: line[i] = (line[i] + a) & 255
            elif ft == 2: line[i] = (line[i] + b) & 255
            elif ft == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif ft == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        prev = line
        if ctype == 2: out.append([tuple(line[i:i + 3]) for i in range(0, stride, 3)])
        elif ctype == 6: out.append([tuple(line[i:i + 3]) for i in range(0, stride, 4)])
        else: out.append([(line[i],) * 3 for i in range(0, stride, bpp)])
    return w, h, out

def masked(mask, x, y): return any(mx <= x < mx + mw and my <= y < my + mh for mx, my, mw, mh in mask)

def compare(a, b, mask=()):
    """(differing pixel count, bounding box (x0, y0, x1, y1) or None) of two pictures outside the mask rectangles"""
    wa, ha, ra = a; wb, hb, rb = b
    if (wa, ha) != (wb, hb): return wa * ha, (0, 0, wa - 1, ha - 1)
    n = 0; x0 = y0 = 10 ** 6; x1 = y1 = -1
    for y in range(ha):
        la, lb = ra[y], rb[y]
        if la == lb: continue
        for x in range(wa):
            if la[x] != lb[x] and not masked(mask, x, y):
                n += 1; x0 = min(x0, x); y0 = min(y0, y); x1 = max(x1, x); y1 = max(y1, y)
    return n, ((x0, y0, x1, y1) if n else None)

def diff_picture(want, got, mask=()):
    """red = differs, blue tint = masked (not compared), grey = the same (the picture dimmed)"""
    w, h, rw = want; _, _, rg = got; rows = []
    for y in range(h):
        line = []
        for x in range(w):
            g = rg[y][x]
            if masked(mask, x, y): line.append((g[0] // 4, g[1] // 4, 80 + g[2] // 3))
            elif rw[y][x] != g: line.append((255, 0, 0))
            else: v = (g[0] + g[1] + g[2]) // 9; line.append((v, v, v))
        rows.append(line)
    return w, h, rows


# ---------------------------------------------------------------- M4: CHOICE / GROUP keys (the text editor by MULTI: replaced by the keyboard, v04)
CHOICE_OK = centre(359, 226, 111, 44)                                                                                  # CHOICE.LAY
GROUP_NEXT = centre(242, 226, 111, 44); GROUP_PREV = centre(125, 226, 111, 44)     # (20261222: four keys BACK < PAGE PAGE > SAVE, no MENU softkey)                                            # GROUP.LAY


# ---------------------------------------------------------------- 20261216v04: the on-screen keyboard of the MENU text fields (main/firmware/ui/KBD.LAY)
KBD_PAGES = ("qwertyuiopasdfghjklzxcvbnm", "1234567890-/:;()$&@.,?!'\"_", "[]{}#%^*+=\\|~<>`$&@.,?!'\"_")   # the 26 slots per page (menu.c kbd_pages)
assert set(KBD_PAGES[1] + KBD_PAGES[2]) | set(" ") | {chr(c) for c in range(0x41, 0x5B)} | set(KBD_PAGES[0]) == {chr(c) for c in range(0x20, 0x7F)}
KBD_SLOT = ([centre(2 + 48 * i, 66, 44, 46) for i in range(10)] + [centre(26 + 48 * i, 117, 44, 46) for i in range(9)]
            + [centre(74 + 48 * i, 168, 44, 46) for i in range(7)])
KBD_SHIFT, KBD_DEL = centre(2, 168, 68, 46), centre(410, 168, 68, 46)
KBD_PAGE, KBD_SPACE, KBD_CANCEL, KBD_OK = centre(2, 219, 68, 46), centre(74, 219, 188, 46), centre(266, 219, 104, 46), centre(374, 219, 104, 46)
KBD_SHOW = centre(384, 25, 92, 38)


def kbd_page(s):
    """the keyboard's page now from its text row 3 (the 26 key labels): 0 letters, 1 123, 2 #+= (-1: not the keyboard)"""
    r = row(s, 3).lower()
    return next((i for i, p in enumerate(KBD_PAGES) if r == p.lower()), -1)


def kbd_type(s, text, seen=None, hold=0.12, after=0.2):
    """type `text` by touch on the keyboard: a capital = SHIFT then the letter (one capital), a space = SPACE, a digit / symbol =
    the 123 page (#+= by SHIFT there), a small letter = the letters page (ABC); seen: a list that gets every text row on the way"""
    def t(xy):
        tap(s, *xy, hold=hold, after=after)
        if seen is not None: seen.extend(rows(s))
    for ch in text:
        if ch == " ": t(KBD_SPACE); continue
        low = ch.lower() if "A" <= ch <= "Z" else ch
        if low in KBD_PAGES[0]:
            if kbd_page(s) != 0: t(KBD_PAGE)
            if ch != low: t(KBD_SHIFT)
            t(KBD_SLOT[KBD_PAGES[0].index(low)]); continue
        want = 1 if ch in KBD_PAGES[1] else 2
        if kbd_page(s) == 0: t(KBD_PAGE)
        if kbd_page(s) != want: t(KBD_SHIFT)
        t(KBD_SLOT[KBD_PAGES[want].index(ch)])


# ---------------------------------------------------------------- 20261220: the MOTION / LEVEL and GPS screens (main/firmware/ui/MOTION.LAY, GPS.LAY)
KEYS5 = [centre(8 + 117 * k, 226, 111, 44) for k in range(4)]       # MOTION: BACK ZERO CLEAR FREEZE; GPS: BACK SYS USED GNSS (20261222: no MENU softkey, four keys - the name is historic)
MENU_DISPLAY, ROW_MOTION, ROW_GPS = 0, 4, 5                          # MENU > Display: ... Anti-aliasing (3), Motion / level screen (4), GPS screen (5: page 2)
SKY = (8, 26, 196, 196)                                              # GPS.LAY: the sky plot; centre and the horizon ring's radius (elevation 0)
SKY_C, SKY_R = (8 + 98, 26 + 98), 88
FIXTURE_GNSS = os.path.join(HERE, "fixtures", "gnss_multi.nmea")
def sky_xy(el, az):
    """the screen point of a satellite at elevation el, azimuth az (degrees) on the sky plot (app/gnssview.c: r = R (90 - el) / 90)"""
    import math
    r = SKY_R * (90 - el) / 90.0
    return int(round(SKY_C[0] + r * math.sin(math.radians(az)))), int(round(SKY_C[1] - r * math.cos(math.radians(az))))
def open_menu_item(s, group, idx, after=1.0):
    """MENU > group > item idx (paged: 5 rows a page) - an action item opens its screen"""
    menu_key(s); tap(s, *MENU_TILE[group])
    for _ in range(idx // 5): tap(s, *GROUP_NEXT)
    tap(s, *list_row(idx % 5), after=after)
