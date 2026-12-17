#!/usr/bin/env python3
"""Command sequences of firmware-main (main/diag/, main/probes/) for tools/cosim.py, extracted from its sources.

Every sequence is a list of script lines for the CPU-link model of the patched runner (src/pin_hook.h, option
--cosim; the operation names and their timing are documented there). Each function says which source lines it
copies: FILE:LINE = main/diag/ (m_*.c, t_dsp.c, m_boot_glue.h), main/probes/audio_common/dsplink.c (dsplink.c),
main/probes/dsp_common/dspfpga.h (dspfpga.h). Line numbers as read on 2026-12-08.

The ports of the receiver module's word builder (m_ifdsp.c build / w_filter / w_notch / sync / gate / release) are
the same arithmetic as the C code; the state is a dict-like class Mif so that the sequences of `ifdsp on`, `ifdsp
freq`, mute and so on contain exactly the words the C code sends, in its order (only the words that changed).
"""

# ---- m_ifdsp.c:85-88 DEFAULTS (the block the stock firmware sends once after the DSP started)
DEFAULTS = [0x00000000, 0x01000200, 0x020000A0, 0x11000000, 0x13000000, 0x20000000, 0x22000000, 0x2300FF00, 0x24000000,
            0x25000000, 0x27000000, 0x4007BDEF, 0x41000000, 0x42000000, 0x43000000, 0x44000000, 0x45000000, 0x46000000,
            0x50000000, 0x51000000, 0x52000000, 0x57000000, 0x58000000, 0x59000000, 0x61000000, 0x62000000, 0x71000000]
# dsplink.c:133-137 rx_defaults (27 words + 020001A0 01000201 01001201); m_tx.c:402-406 dsp_defaults is the same list
RX_DEFAULTS = DEFAULTS + [0x020001A0, 0x01000201, 0x01001201]

LSB, USB, CW, CWR, RTTY, RTTYR, AM, FM, WFM, DV = range(10)          # m_ifdsp.h:7
AGC_OFF, AGC_FAST, AGC_MID, AGC_SLOW = range(4)                         # m_ifdsp.h:9
G_BASE, G_OPEN, G_USB, G_HOLD = 0x01841650, 0x800, 0x4000, 0x01841651   # m_ifdsp.c:71-78
F_LOCK = 25000000
RTTY_MARK, RTTY_SHIFT = 2125, 170

# m_ifdsp.c:57-68 MD[]: name, cmd, code, cls, soft, flags, agc[3], f[3] = (form, a, b)
MD = [
    ("LSB", "lsb", 0x01, 0, 1, 0x0179, (2, 7, 12), ((1, 0, 3000), (1, 300, 2700), (1, 600, 2400))),
    ("USB", "usb", 0x00, 0, 1, 0x0179, (2, 7, 12), ((1, 0, 3000), (1, 300, 2700), (1, 600, 2400))),
    ("CW", "cw", 0x02, 1, 0, 0x02D9, (0, 3, 5), ((1, 300, 1500), (2, 0, 500), (2, 0, 250))),
    ("CW-R", "cwr", 0x03, 1, 0, 0x02D9, (0, 3, 5), ((1, 300, 1500), (2, 0, 500), (2, 0, 250))),
    ("RTTY", "rtty", 0x04, 2, 0, 0x0459, (0, 3, 5), ((1, 1000, 3400), (2, 2210, 500), (2, 2210, 250))),
    ("RTTY-R", "rttyr", 0x05, 2, 0, 0x0459, (0, 3, 5), ((1, 1000, 3400), (2, 2210, 500), (2, 2210, 250))),
    ("AM", "am", 0x0A, 3, 0, 0x01F9, (9, 11, 12), ((1, -4500, 4500), (1, -3000, 3000), (1, -1500, 1500))),
    ("FM", "fm", 0x0C, 4, 0, 0x0134, (0, 0, 0), ((3, 15000, 0), (3, 10000, 0), (3, 7000, 0))),
    ("WFM", "wfm", 0x0F, 5, 0, 0x0110, (0, 0, 0), ((0, 0, 0), (0, 0, 0), (0, 0, 0))),
    ("DV", "dv", 0x10, 5, 0, 0x0014, (0, 0, 0), ((3, 15000, 0), (3, 10000, 0), (3, 7000, 0))),
]
# ICOM_FINDINGS 10.2: status bits 27..26 by mode class of word 22 (RX code): 00 SSB / CW, 01 RTTY, 10 AM / FM / DV, 11 WFM
STATUS_CLASS = {LSB: 0, USB: 0, CW: 0, CWR: 0, RTTY: 1, RTTYR: 1, AM: 2, FM: 2, DV: 2, WFM: 3}


def u32(v):
    return v & 0xFFFFFFFF


def cdiv(a, b):                                                          # C integer division (truncates to zero)
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b >= 0) else -q


def allowed(w):
    """m_ifdsp.c:210-230 mif_allowed (the receive guard of module IFDSP); dsplink.c:71-88 dl_allowed is stricter
    (used by rx_start / module AUDIO), see allowed_dl()"""
    ok = (0x00, 0x01, 0x02, 0x11, 0x12, 0x13, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x30, 0x31, 0x40, 0x41, 0x42,
          0x43, 0x44, 0x45, 0x46, 0x50, 0x51, 0x52, 0x57, 0x58, 0x59, 0x61, 0x62, 0x71, 0xE0)
    modes = (0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x0A, 0x0B, 0x0C, 0x0F, 0x10)
    op = w >> 24
    if op not in ok:
        return False
    if op == 0x00 and (w & 0x00B98418):
        return False
    if op == 0x02 and (w & 0xB0) != 0xA0:
        return False
    if op == 0x22:
        txm, rxm, lo = (w >> 16) & 0xFF, (w >> 8) & 0xFF, w & 0xFF
        if txm != rxm or rxm not in modes or lo not in (0x00, 0x13, 0x19):
            return False
    if op == 0x40 and w != 0x4007BDEF:
        return False
    if op in (0x58, 0x59) and (w & 0x00FFFFFF):
        return False
    if op == 0xE0 and (w & 0x00FFFFF8):
        return False
    return True


def allowed_dl(w):
    """dsplink.c:71-88 dl_allowed (dl_send): receive words only"""
    ok = (0x00, 0x01, 0x02, 0x11, 0x13, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x27, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45,
          0x46, 0x50, 0x51, 0x52, 0x57, 0x58, 0x59, 0x61, 0x62, 0x71, 0xE0)
    op = w >> 24
    if op not in ok:
        return False
    if op == 0x00 and (w & 0x00998418):
        return False
    if op == 0x22:
        txm, rxm, lo = (w >> 16) & 0xFF, (w >> 8) & 0xFF, w & 0xFF
        if txm != rxm or not (rxm <= 3 or rxm == 0x0A) or lo not in (0x00, 0x13):
            return False
    if op == 0x40 and w != 0x4007BDEF:
        return False
    if op == 0x02 and (w & 0xB0) != 0xA0:
        return False
    if op in (0x58, 0x59) and (w & 0x00FFFFFF):
        return False
    if op == 0xE0 and (w & 0x00FFFFF8):
        return False
    return True


class Mif:
    """module IFDSP's receiver (m_ifdsp.c): S (settings), R.w (what the DSP has), ops = the link operations so far"""

    def __init__(self):
        self.ops = []
        self.S = None
        self.w = [0] * 27
        self.muted = 0
        self.usb_af = 0
        self.sq_open = 1
        self.aud_closed = 0
        self.held = 0
        self.sql = 0
        self.nsql = 0

    # ---- link operations (m_ifdsp.c:253-283) --------------------------------------------------------------------
    def put(self, w):
        assert allowed(w), "refused by mif_allowed: %08x" % w
        self.ops.append("put %08x" % w)

    def ident(self, rec, half):
        self.ops.append("ident %d %d" % (rec, half))

    # ---- m_ifdsp.c:192-198 defaults(), 125-144 w_filter, 145-154 w_notch, 155-159 agc_index, 160-191 build ----------
    def defaults(self, hz, mode, fil):
        self.S = dict(hz=hz, mode=mode, fil=fil, af=0x33, rf=0xFF, agc=AGC_MID, agc_idx=-1, nb=0, nb_level=0x80, nr=0,
                      nr_level=0, notch=0, notch_pos=128, notch_w=1, route=1, preamp=0, shape=-1, pb=0, lo=0, hi=0,
                      centre=0, width=0, pitch=600)

    @staticmethod
    def rx_gain(hz, pre):                                                # m_ifdsp.c:110-116
        if hz < 25000000:
            return 0x37 if pre else 0x4A
        if hz < 75000000:
            return 0x31 if pre else 0x38
        if hz < 300000000:
            return 0x37 if pre else 0x72
        return 0x41 if pre else 0x68

    @staticmethod
    def af_chan(af):                                                     # m_ifdsp.c:117-124
        x = (96, 128, 160, 192, 224, 255)
        y = (0x80, 0x65, 0x41, 0x2F, 0x2B, 0x28)
        if af <= x[0]:
            return y[0]
        for i in range(1, 6):
            if af <= x[i]:
                return y[i - 1] + cdiv((y[i] - y[i - 1]) * (af - x[i - 1]), x[i] - x[i - 1])
        return y[5]

    @staticmethod
    def normal_side(mode):
        return mode in (LSB, CW, RTTY)

    def w_filter(self):
        s = self.S
        name, cmd, code, cls, soft, flags, agc, f = MD[s["mode"]]
        form, a, b = f[s["fil"] - 1]
        nrm = int(self.normal_side(s["mode"]))
        if s["pb"] == 1 and (flags & 1):
            form, a, b = 1, s["lo"], s["hi"]
        elif s["pb"] == 2 and cls <= 2:
            form, a, b = 2, s["centre"], s["width"]
        elif form == 2 and a == 0:
            a = s["pitch"]
        if form == 1:
            sf = s["shape"] if s["shape"] >= 0 else soft
            return 0x20000000 | sf << 23 | nrm << 22 | (cdiv(a + 8000, 25) & 0x1FF) << 9 | (cdiv(b, 25) & 0x1FF)
        if form == 2:
            sf = int(s["shape"] > 0)
            return 0x21000000 | (cdiv(a, 5) & 0x1FFF) << 11 | sf << 10 | nrm << 9 | (cdiv(b, 50) & 0x3F)
        if form == 3:
            return 0x21000000 | ((cdiv(a - 500, 500) + 10) & 0x3F)
        return 0

    def w_notch(self):
        s = self.S
        cls = MD[s["mode"]][3]
        step = 8 if cls == 3 else 4
        centre = s["pitch"] // 5 if cls == 1 else 300 if cls in (0, 2) else 4
        nrm = int(self.normal_side(s["mode"]))
        pos = s["notch_pos"] if s["notch_pos"] else 1
        if nrm:
            step = -step
        v = step * (pos - 128) + centre
        neg = int(v < 0)
        if neg:
            v = -v
        return 0x25000000 | (neg ^ nrm) << 23 | ((2 - s["notch_w"]) & 3) << 16 | (v & 0x3FF)

    def agc_index(self):
        s = self.S
        if s["agc"] == AGC_OFF:
            return 0
        return (s["agc_idx"] if s["agc_idx"] >= 0 else MD[s["mode"]][6][s["agc"] - 1]) & 0xF

    def build(self, prev):
        s = self.S
        name, cmd, code, cls, soft, fl, agc, f = MD[s["mode"]]
        code = 0x0B if (s["mode"] == FM and s["fil"] != 1) else code
        ch = self.af_chan(s["af"])
        mode = s["mode"]
        bfo = (s["pitch"] if mode == CW else -s["pitch"] if mode == CWR else RTTY_MARK if mode == RTTY
               else -(RTTY_MARK + RTTY_SHIFT) if mode == RTTYR else 0)
        flt = self.w_filter()
        t = [0] * 27
        t[0] = (0x00400006 | (0x100 if s["agc"] != AGC_OFF else 0) | (0x4000 if ((fl & 0x08) and s["nb"]) else 0)
                | (0x2000 if ((fl & 0x10) and s["nr"]) else 0) | (0x1000 if ((fl & 0x20) and s["notch"] == 1) else 0)
                | (0x800 if cls == 2 else 0) | (0x40 if ((fl & 0x40) and s["notch"] == 2) else 0))
        t[1] = prev[1]
        t[2] = (0x020000A0 | s["route"] << 8 | (4 if s["hz"] < 25000000 else 0) | (2 if cls not in (0, 3) else 0)
                | (1 if cls == 3 else 0))
        t[3] = 0x11000000 | (bfo & 0x1FFF)
        t[4] = 0x13000000 | s["hz"] // 100
        t[5] = flt if flt else prev[5]
        t[6] = 0x22000013 | code << 16 | code << 8
        t[7] = 0x23000000 | s["rf"] << 8 | self.agc_index()
        t[8] = 0x24078000 | s["nb_level"]
        t[9] = self.w_notch() if (t[0] & 0x40) else prev[9]
        t[10] = 0x27000000 | self.rx_gain(s["hz"], s["preamp"]) << 8
        t[11] = 0x4007BDEF
        t[12] = 0x41000000
        t[13] = 0x42000000 | (8 << 18 if (fl & 0x400) else 0) | (((RTTY_MARK - 1000) // 5) & 0x1FF) << 9 | (RTTY_SHIFT // 5)
        t[14] = 0x43000000 | (((s["pitch"] - 300) // 5) & 0x7F) << 8
        t[15] = 0x44000000
        t[16] = 0x45800000
        t[17] = (0x46000000 | (s["nr_level"] & 0xF)) if ((fl & 0x10) and s["nr"]) else prev[17]
        t[18] = 0x50000000 if self.muted else 0x50000000 | ch << 16 | ch << 8 | s["af"]
        t[19] = 0x51808064
        t[20] = 0x52000000 if self.muted else 0x52000000 | ch << 16 | ch << 8 | s["af"]
        t[21] = 0x572B2B00
        t[22], t[23], t[24], t[25], t[26] = 0x58000000, 0x59000000, 0x61000000, 0x62000000, 0x71000000
        return [u32(x) for x in t]

    # ---- m_ifdsp.c:284-333 diff / sync / gate / gate_word / release -------------------------------------------
    def diff(self):
        t = self.build(self.w)
        return sum(1 for i in range(27) if i != 1 and t[i] != self.w[i])

    def sync(self):
        t = self.build(self.w)
        for i in range(27):
            if i == 1 or t[i] == self.w[i]:
                continue
            self.put(t[i])
            self.w[i] = t[i]

    def gate(self, w):
        w = (w & ~G_USB) | (G_USB if self.usb_af else 0)
        if w == self.w[1]:
            return
        self.put(w)
        self.w[1] = w

    def gate_word(self):
        if self.muted:
            return G_HOLD
        return G_BASE | (G_OPEN if (self.sq_open and not self.aud_closed) else 0) | (1 if self.held else 0)

    def release(self):
        if self.muted:
            self.held = 0
            return
        self.held = 0                                                    # lock_wait(): the PLL is locked (or below F_LOCK)
        self.gate(G_BASE)
        self.gate(self.gate_word())

    # ---- m_ifdsp.c:440-496 mif_start, then ifdsp_cmd 894-916 (`ifdsp on [hz] [mode] [fil]`) ---------------------------
    def start(self, hz, mode, fil=2):
        self.defaults(hz, mode, 2)
        for i in range(27):                                              # m_ifdsp.c:459
            self.put(DEFAULTS[i])
            self.w[i] = DEFAULTS[i]
        for q in (2, 3, 0, 1, 4, 5):                                     # m_ifdsp.c:442, 461-468
            self.ident(q >> 1, q & 1)
        for w in (0x12000000, 0x30000500, 0x3100CB33, 0x020001A0):       # m_ifdsp.c:470-471
            self.put(w)
        self.w[2] = 0x020001A0
        self.put(0x01000201)                                             # m_ifdsp.c:473
        self.put(0x01001201)
        self.w[1] = 0x01001201
        t = self.build(self.w)                                           # m_ifdsp.c:476-482 (tune() sends nothing here)
        t[0] |= 0x200
        for i in range(27):
            if i == 1 or t[i] == self.w[i]:
                continue
            self.put(t[i])
            self.w[i] = t[i]
        self.w[0] &= ~0x200                                              # m_ifdsp.c:483
        self.put(0x30000502)                                             # m_ifdsp.c:484
        self.gate(G_HOLD)
        self.release()                                                   # m_ifdsp.c:485
        if fil != 2:                                                     # m_ifdsp.c:909 mif_set_filter(fil)
            self.set_filter(fil)

    def apply(self, hold):                                               # m_ifdsp.c:526-533
        if not self.diff():
            return
        if hold:
            self.gate(G_HOLD)
        self.sync()
        if hold:
            self.release()

    def set_freq(self, hz):                                              # m_ifdsp.c:534-547
        self.S["hz"] = hz
        if self.diff() or hz >= F_LOCK:
            self.gate(self.w[1] | 1)
            self.sync()
        self.held = 0
        self.gate(self.gate_word())

    def set_mode(self, mode, fil=0):                                     # m_ifdsp.c:548-559
        change = mode != self.S["mode"]
        self.S["mode"] = mode
        if fil:
            self.S["fil"] = fil
        if change or fil:
            self.S["pb"] = 0
        if change:
            self.S["shape"] = -1
            self.S["agc_idx"] = -1
        self.apply(change)

    def set_filter(self, fil):                                           # m_ifdsp.c:560-567
        self.S["fil"] = fil
        self.S["pb"] = 0
        self.apply(0)

    def set_af(self, af):                                                # m_ifdsp.c:585
        self.S["af"] = af
        self.apply(0)

    def set_rf(self, rf):                                                # m_ifdsp.c:586
        self.S["rf"] = rf
        self.apply(0)

    def set_nb(self, on, level=-1):                                      # m_ifdsp.c:595-602
        self.S["nb"] = int(on)
        if level >= 0:
            self.S["nb_level"] = level
        self.apply(0)

    def set_nr(self, on, level=-1):                                      # m_ifdsp.c:603-610
        self.S["nr"] = int(on)
        if level >= 0:
            self.S["nr_level"] = level
        self.apply(0)

    def set_anf(self, on):                                               # m_ifdsp.c:611-617
        if on:
            self.S["notch"] = 1
        elif self.S["notch"] == 1:
            self.S["notch"] = 0
        self.apply(0)

    def set_notch(self, on, pos=-1, width=-1):                           # m_ifdsp.c:618-627
        if on:
            self.S["notch"] = 2
        elif self.S["notch"] == 2:
            self.S["notch"] = 0
        if pos >= 0:
            self.S["notch_pos"] = pos
        if width >= 0:
            self.S["notch_w"] = width
        self.apply(0)

    def set_passband(self, lo, hi):                                      # m_ifdsp.c:568-575
        self.S.update(pb=1, lo=lo, hi=hi)
        self.apply(0)

    def set_narrow(self, centre, width):                                 # m_ifdsp.c:576-583
        self.S.update(pb=2, centre=centre, width=width)
        self.apply(0)

    def set_shape(self, soft):                                           # m_ifdsp.c:584
        self.S["shape"] = 1 if soft else 0
        self.apply(0)

    def set_route(self, route):                                          # m_ifdsp.c:628
        self.S["route"] = route
        self.apply(0)

    def set_preamp(self, on):                                            # m_ifdsp.c:629
        self.S["preamp"] = int(on)
        self.apply(0)

    def set_agc(self, sel, idx=-1):                                      # m_ifdsp.c:587-594
        self.S["agc"] = sel
        self.S["agc_idx"] = -1 if (idx < 0 or sel == AGC_OFF) else idx
        self.apply(0)

    def mute(self, on):                                                  # m_ifdsp.c:498-511
        if on:
            self.gate(G_HOLD)
            self.muted = 1
            self.held = 0
            self.sync()
            return
        if not self.muted:
            return
        self.muted = 0
        self.sync()
        self.release()

    def beep(self, tone, ms):                                            # m_ifdsp.c:630-638
        self.put(0x44000000 | tone << 16)
        self.ops.append("ms %d" % ms)
        self.put(0x44000000)

    def service(self):                                                   # m_ifdsp.c:768-789, link part
        self.ops.append("service")

    def set_squelch(self, level, noise, scale_below):                    # m_ifdsp.c:790-798 (the poll decides)
        self.sql, self.nsql = level, noise
        if not level and not noise:
            self.sq_open = 1
            if not self.muted:
                self.gate(self.gate_word())
            return
        self.service()
        open_ = 1
        if self.sql and scale_below:
            open_ = 0
        self.sq_open = open_
        if not self.muted:
            self.gate(self.gate_word())


# ---- the boot (m_boot_glue.h:143-202 mb_sharc_ram + :262-278 mb_dsp_trial; t_dsp.c:201-252 ifdsp_stream, :255-264) ---
def boot_seq(ldr_path, rate):
    """`dsp load` / every bring-up: stream, boot select 2, 50 ms (t_dsp.c:261), dl_init, then the six identity words
    (m_boot_glue.h:268-273 -> t_dsp.c:283-289 dl_ident = settle + up to 3 x (drain; dl_identity))"""
    return ["boot %d %s" % (rate, ldr_path), "mux2", "ms 50"]


def ident6():
    """m_boot_glue.h:268-273: records 0..2, halves 0 / 1, in that order, each through t_dsp.c dl_ident (settle first)"""
    out = []
    for n in range(6):
        out += ["settle", "dlident %d %d" % (n >> 1, n & 1)]
    return out


def ifdsp_on(hz, mode, fil):
    """`ifdsp on <hz> <mode> <fil>`: m_ifdsp.c:894-916 -> mif_start, then mif_set_filter"""
    m = Mif()
    m.start(hz, mode, fil)
    return m


# ---- dsplink.c:133-191 rx_start (module AUDIO's own session, m_audio_dsp.c:85; t_dsp.c:383) -----------------------
RX_MODES = {USB: (0x020001A4, 0x11000000, 0x2082986C, 0x22000013), LSB: (0x020001A4, 0x11000000, 0x20C2986C, 0x22010113),
            CW: (0x020001A6, 0x11000258, 0x20C29C22, 0x22020213), AM: (0x020001A5, 0x11000000, 0x20819078, 0x220A0A13)}


def rx_start_words(mode, hz, af):
    w02, w11, w20, w22 = RX_MODES[mode]
    op = [0x00400306, w02]
    if w11 != 0x11000000:
        op.append(w11)
    op += [0x13000000 | ((hz // 100) & 0xFFFFFF), w20, w22, 0x2300FF07, 0x24078080, 0x4201C222, 0x43003C00, 0x44000000,
           0x45800000, 0x50000000 | af, 0x51808064, 0x52000000 | af, 0x572B2B00, 0x01841651, 0x01841650, 0x01841E50]
    return RX_DEFAULTS + op


def audio_own(hz=7074000, mode=USB, vol=0x33, beep_lv=0x80, beep_hz=1000, route=1):
    """m_audio_dsp.c:78-97 m_audio_dsp_up (OWN session) + 117-126 volume + 159-168 beep + 170-182 say + 99-109 down.
    maud_boot (m_audio_glue.h:6-23): boot, dl_ident(0,0) (= settle + dl_identity), dl_settle; rx_start with dl_send (no drain),
    then maud_word = dl_word (drain + dl_send, up to 3 times)."""
    s = []
    s += ["settle", "dlident 0 0", "settle"]
    s += ["send %08x" % w for w in rx_start_words(mode, hz, 0)]                  # dsplink.c:186-188 tx_seq -> dl_send
    s += ["dlword %08x" % (0x50000000 | beep_lv << 16 | vol), "dlword %08x" % (0x52000000 | beep_lv << 16 | vol)]  # :87-88 w50(0x50) / w50(0x52)
    s += ["dlword %08x" % (0x50000000 | beep_lv << 16 | 0xFF), "dlword %08x" % (0x52000000 | beep_lv << 16 | 0xFF)]  # :124-125 audio_set_volume(255)
    if route != 1:
        s += ["dlword %08x" % (0x020000A4 | (route & 3) << 8)]                   # :150 / :89
    s += ["dlword %08x" % (0x44000000 | (beep_hz // 10) << 16), "ms 100", "dlword 44000000", "settle"]   # :163-166
    for ph in (0x05, 0x10):                                                      # :175-178 say, one phrase word per 96 ms
        s += ["dlword %08x" % (0x45C00080 | ph << 8), "ms 96"]
    s += ["dlword 45800000", "settle"]                                           # :179-180
    s += ["dlword 44000000", "dlword 45800000", "settle",                        # :102-104 down
          "send 01841651", "send 50000000", "send 52000000"]                     # :105 rx_mute (dsplink.c:209-214)
    return s


def t_beep(ms=150):
    """t_dsp.c:371-406 t_beep: dl_ident(0,0), dl_settle, rx_start(USB 7.074 MHz, AF 0), word 50 (beep level 0x20), 44 tone 0x32,
    delay, 44 off, dl_settle, rx_mute, dl_ident(0,0)"""
    s = ["settle", "dlident 0 0", "settle"]
    s += ["send %08x" % w for w in rx_start_words(USB, 7074000, 0)]
    s += ["dlword %08x" % (0x50000000 | 0x20 << 16), "dlword %08x" % (0x44000000 | 0x32 << 16), "ms %d" % ms,
          "dlword 44000000", "settle", "send 01841651", "send 50000000", "send 52000000", "settle", "dlident 0 0"]
    return s


# ---- module TX (m_tx_dsp.c:31-41 mtx_dsp_word; m_tx.c:402-409, 621-628, 713-716, 455 / 470) -- SIMULATION ONLY -------
W_RX, W_TX2, W_TX3 = 0x00400902, 0x00800902, 0x00800912


def tx_from_idle(hz=7100000):
    """m_tx.c:621-628: m_tx_dsp_boot (boot, dl_ident(0,0), dl_settle), the 30 default words, 8 receive words, then the key
    sequence 713-716 (state 2 word, 4 ms, state 3 word) and the un-key 455 / 470 (state 2 word, 3.5 ms, receive word)"""
    s = ["settle", "dlident 0 0", "settle"]
    s += ["txword %08x" % w for w in RX_DEFAULTS]
    w = [0x020001A6 if hz < 25000000 else 0x020001A2, 0x13000000 | hz // 100, 0x210DD20A, 0x22040413, 0x4221C222, 0x58000000,
         0x01841650, W_RX]
    s += ["txword %08x" % x for x in w]
    s += ["ms 5", "service",                                                 # (the receive state, polled once)
          "txword %08x" % W_TX2, "service", "us 4000", "txword %08x" % W_TX3, "ms 20", "service", "service",
          "txword %08x" % W_TX2, "us 3500", "service", "txword %08x" % W_RX, "ms 5", "service"]
    return s


# ---- every sequence is described for tools/cosim.py as (name, source citation, script lines, expectation) -----------
SEQ_SOURCES = {
    "boot": "m_boot_glue.h:143-202, 262-278; t_dsp.c:201-252, 255-264, 283-289, 333-348; dspfpga.h:429-435",
    "ifdsp_on": "m_ifdsp.c:440-496 (mif_start), 894-916 (ifdsp on), 285-333 (diff / sync / gate / release), 253-283 (drain / put / ident)",
    "smeter": "m_ifdsp.c:768-789 (mif_service), 244-252 (reply), 750-766 (scale_of), 917-932 (ifdsp status)",
    "beep": "m_ifdsp.c:630-638 (mif_beep), 1010-1014; t_dsp.c:371-406 (t_beep)",
    "gain": "m_ifdsp.c:585-586 (mif_set_af / mif_set_rf), 963-970",
    "retune": "m_ifdsp.c:534-547 (mif_set_freq), 318-333 (lock_wait / release)",
    "mute": "m_ifdsp.c:498-523 (mif_mute / mif_stop), 1008-1009",
    "mifrx": "m_ifdsp.c:1055-1074 (t_mifrx), 790-798 (mif_set_squelch)",
    "mifctl": "m_ifdsp.c:1077-1108 (t_mifctl: every mode / filter, controls, band walk)",
    "audio": "m_audio_dsp.c:78-182 (m_audio_dsp_up, volume, beep, say, down); dsplink.c:162-214 (rx_start, rx_mute); m_audio_glue.h:6-23",
    "tx": "m_tx_dsp.c:31-41; m_tx.c:402-409, 621-628, 713-716, 455, 470 (simulation only)",
}
