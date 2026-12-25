"""Receiver rig of the product-firmware suites (fw-rx, fw-noicom): the boards of emu/diag (dsprig, bootrig, rfrig, the receiver
model of test_m_ifdsp), set up for an image that runs NO ICOM code:

  FPGA   dsprig's pin-level FPGA (bootrig.BFpga) with OUR bitstream (main/firmware/images/OWN18.RBF, the real bytes) as the design that
         has the stock link functions (RSPI3 words, boot router, user mode): OWN18 re-implements them. ICOM's bitstream is not
         one of the streams the model accepts at all: a byte of it would fail the configuration.
  SHARC  test_m_ifdsp.MSharc (QSharc timing: boot ROM, kernel pacing, identity, status replies from the receiver model) taking
         the real 24D stream (main/firmware/images/O705RX24D.LDR; 24B until v07: need = its length); RSPI3 polls reach it (dsprig.QFpgaCmd).
  RX     test_m_ifdsp.RxModel: stations (Hz, dBm), the dial from word 13, the pass band from words 20 / 21 / 11, tuned only when
         the sub-CPU clocked the matching FPGA word; status word = ICOM's DSP scale (raw 253 at -73 dBm on HF).
  sub    the open sub-CPU firmware 2.x (test_m_ifdsp.OpenSub2: FD 01 version 2.00, FD 15 = tuning word + first LO, locks the
         LMX2571 model from 25 MHz up; UNLK = P0_4 follows it).
  RF     rfrig (attached to every rig.Session): the RF / PA chains, relays, DAC words, with the receive-only policy."""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, os.path.join(EMU, "diag"))
import test_fw_boot as tb
import dsprig
import test_m_ifdsp as ti

TONE_DSP = True                                             # 20261219: the IF-DSP of the TX pair has the receive tone module (7E 0B)? 27A: yes
                                                            # (20261220 unified merge; False with 25U, 20261219 v58..v63: the tone tests then checked the refusal)
TXB = os.environ.get("FW_TX_BUILD", "1") == "1"             # M2: a TX_BUILD=1 image has the transmit pair OWN22AT + 27E (20261225v50, CESSB; 27C 20261225v31, the recorder; 27A 20261219v12; 25W v07..v11; OWN19T + 25U until 20261218v48, OWN18T until 20261218v31) built in (23S until v19, 23Q until v18)
OWN18 = open(os.path.join(ROOT, "main", "firmware", "images", "OWN22AT.RBF" if TXB else "OWN18.RBF"), "rb").read()
LDR24B = open(os.path.join(ROOT, "main", "firmware", "images", "O705RX27E.LDR" if TXB else "O705RX24D.LDR"), "rb").read()


def setup_rx(stations=((7075000, -73.0),), sub="open2", after=None):
    inner = dsprig.make_setup(qemu=False)
    def setup(s):
        inner(s)
        b = s.board; fb = b.dspfpga
        fb.fpga.streams = {"icom": OWN18.lstrip(b"\xff")}           # our design, with the stock link functions
        sh = ti.MSharc(fb, fb.image, len(LDR24B))
        fb.sharc = b.sharc = sh
        fb.rspi3.dev = dsprig.QFpgaCmd(fb)
        fb.rxm = b.rxm = ti.RxModel(s); b.rxm.stations = list(stations)
        b.sub.fd_frames = []; b.sub.fp_words = []; b.sub.locked = 0; b.sub.lo = []
        b.ext[(0, 4)] = lambda: 1 if b.sub.locked else 0        # UNLK
        if sub == "open2": b.sub.__class__ = ti.OpenSub2; b.sub.ident = b"O705D1212D01"; b.sub.ver = 0x0212; b.sub.plan = 0   # (20261219v13: 2.12, the centred IF plan)
        elif sub == "open211": b.sub.__class__ = ti.OpenSub2; b.sub.ident = b"O705D1211D01"; b.sub.ver = 0x0211; b.sub.plan = 0   # (ICOM's LO plan only)
        elif sub == "open1": b.sub.__class__ = ti.OpenSub; b.sub.ident = b"O705D1100D01"
        # sub == "icom": the stock sub-CPU model (ICOM's firmware, identity 120E00101E00)
        b.sub.frames_all = []
        h0 = b.sub.handle
        def handle(f, h0=h0):
            b.sub.frames_all.append(bytes(f).hex()); return h0(f)
        b.sub.handle = handle
        if after: after(s)                                          # (a test's own set-up, e.g. an EEPROM pair with given content)
    setup.__module__ = "dsprig"                                     # (rig.Session: not dsprig's default board as well)
    return setup


def session(stations=((7075000, -73.0),), sub="open2", run=True, after=None, **kw):
    """a product-firmware session on the receiver rig, run until the application's RX_START (after confirm) is answered"""
    s = tb.session(extra=setup_rx(stations, sub, after), **kw)
    if run: wait_rx(s)
    return s


def u32(s, name, off=0):
    import struct
    return struct.unpack("<I", s.m.mem(s.syms[name] + off, 4))[0]


def app_state(s):
    """the application's view: (have_state, o705_state tuple, have_meter, (s_raw, dbm_x10), rx_status)"""
    import struct
    a = s.syms["app_m"]
    # struct app_model: boot 44 | have_boot 44 | boots 48 | build[33] 52 | have_hello 88 | st 92 (12) | have_state 104 |
    # mt 108 (20) | have_meter 128 | fault 132 (12) | have_fault 144 | rx_seq 148 | rx_status 152
    st = struct.unpack("<BBBBIHBB", s.m.mem(a + 92, 12))
    have_state = struct.unpack("<i", s.m.mem(a + 104, 4))[0]
    mt = struct.unpack("<Hh", s.m.mem(a + 108, 4))
    have_meter = struct.unpack("<i", s.m.mem(a + 128, 4))[0]
    rx_status = struct.unpack("<i", s.m.mem(a + 152, 4))[0]
    return dict(have_state=have_state, rx=st[0], band=st[1], mode=st[2], hz=st[4], flags=st[5], filter=st[6], why=st[7],
                have_meter=have_meter, raw=mt[0], dbm10=mt[1], rx_status=rx_status)


def wait_rx(s, limit=60.0):
    """run until the RX_START of the application has its ACK (the start takes the FPGA + SHARC load)"""
    t_end = s.m.t() + limit
    s.m.run(until=lambda: app_state(s)["rx_status"] != -1 or s.m.t() > t_end or s.wdt_reset_at is not None, chunk=20000, max_seconds=1200)
    s.run_for(0.5)
    return app_state(s)
