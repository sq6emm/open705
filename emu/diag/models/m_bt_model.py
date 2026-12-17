"""Bluetooth module HRM1016 with emulated peers, for emu/diag/test_m_bt.py -- the rest of
qemu-machine/src/bt_hrm1016.c on top of models/bt.py (which has only the boot / version part):
bt_peers 222, bt_pair_result 281, bt_link_event 298, bt_request 330 (02 04 05 06 07 08 0C 0D 0E
10 1A 1B), bt_frame 596 (CI-V frames to the data device), bt_civ_rx 728, bt_set_data_link 774,
bt_set_ptt 738.

Defaults behave exactly like the QEMU model (same peers, addresses, delays, reply layouts), so a
console sequence that passes here is what the shared emulator should accept. Options that go
beyond QEMU (all off by default) exercise the parts of the stock protocol QEMU does not produce:
  ev08_stock      disconnect reply `08 00 bd6` as the stock parser (0x20015548) expects; QEMU adds a
                  trailing 00, which the stock firmware would reject
  pin_peer        a third peer (old headset) that asks for a PIN: auth request type 0
  notify_peer     data device pairs with passkey notification: auth request type 2
  esc_peer        a data device whose address holds FD FE FA (escape test)
  hfp_peer        (20261216v05, BT headset) a third-party HFP headset "OpenComm" (a Shokz-like bone-conduction set, CoD
                  0x240404 = `04 04 24` on the wire, SSP numeric comparison = auth type 1); hfp_refuse = it refuses the HFP
                  profile (07 01 ..: the CPU must fall back to HSP); sco = the audio (SCO) link driven by 1A / 1B (sco_log);
                  ptt_pulse(ms) = its button as the module shows it on BTPTT P5_6 (a pulse, no release: the stock one-touch
                  case), ptt = a held level (an Icom VS-3 style PTT); ptt_force = the line high whatever is connected (a fault);
                  hs_power_off(reason) = the headset switched off (event 17 with the reason)
  module_auto     (20261216v07) seconds after power-up: the module connects the last headset by itself (as the real one did on the
                  radio 2026-12-16; module_auto_gain: then 21 / 22 as well); a 07 for the headset it holds is refused (07 01)
  raw_0c          (20261216v07) the 0C answer as raw frames fed WITHOUT flow control (a byte meeting a full SCIF FIFO is lost, ORER)
Commands QEMU does not answer (09 0A 0B 11 14 18 24 25 26 29 35 80 81 83 84 85) are recorded in
`settings` / `log` and not answered here either.
"""
import bt as m_bt
from bt import esc, unesc

MAXPAIR = 7
HFP_NAME, HFP_BD = 'OpenComm', bytes((0x20, 0x74, 0xCF, 0x51, 0x30, 0x0B))     # (20261216v05: the third-party HFP headset)


class Peer:
    def __init__(self, typ, name, bd, cod, auth=None):
        self.type, self.name, self.bd, self.cod, self.auth = typ, name, bytes(bd), bytes(cod), auth


class BtFull(m_bt.Bt):
    def __init__(self, board, uart, **kw):
        m_bt.Bt.__init__(self, board, uart, **kw)
        self.headset_name, self.data_name = 'ICOM BT-VS3', 'QEMU-PHONE'
        self.paired = [None] * MAXPAIR          # Peer copies
        self.last = [-1, -1]
        self.conn = [-1, -1]
        self.datalink = False
        self.pairing = None
        self.ptt = False
        self.civ_out = bytearray()              # what the data device received (chardev "btciv")
        self.frames = []                        # every FE F1 request (cmd, payload) from the CPU
        self.settings = {}
        self.enabled = None
        self.ev08_stock = False
        self.pin_peer = self.notify_peer = self.esc_peer = False
        self.pin = b'0000'
        self.hfp_peer = self.hfp_refuse = self.ptt_force = False
        self.sco = False
        self.sco_log = []                      # (time, True / False) of every SCO change
        self.ptt_until = 0.0
        self.module_auto = None                # (20261216v07) seconds after power-up: the module connects the last headset BY ITSELF (radio
                                               # 2026-12-16: our 07 attempts were refused because it had done so); None = it does not
        self.module_auto_gain = False          # with module_auto: the headset then sends 21 / 22 (HFP gains) as the real one did
        self.raw_0c = None                     # (20261216v07) the 0C answer as these raw frames, fed like real hardware (no flow control: a
                                               # byte meeting a full SCIF FIFO is lost) - e.g. the radio's own `bt list` record
        self.raw_0c_at = None                  # the time the first raw 0C byte was queued

    # ---- emulated remote devices (bt_peers)
    def peers(self):
        p = []
        if self.headset_name:
            p.append(Peer(0, self.headset_name, (0x00, 0x90, 0xC7, 0x0B, 0x70, 0x01), (0x04, 0x04, 0x24)))
        if self.data_name:
            p.append(Peer(1, self.data_name, (0x02, 0x51, 0x45, 0x4D, 0x55, 0x02), (0x0C, 0x02, 0x5A),
                          auth=2 if self.notify_peer else 1))
        if self.pin_peer:
            p.append(Peer(0, 'OLD-HEADSET', (0x00, 0x11, 0x22, 0x33, 0x44, 0x55), (0x04, 0x04, 0x20), auth=0))
        if self.esc_peer:
            p.append(Peer(1, 'ESC-TABLET', (0xFD, 0xFE, 0xFA, 0x10, 0xFF, 0x02), (0x0C, 0x02, 0xFA), auth=1))
        if self.hfp_peer:
            p.append(Peer(0, HFP_NAME, HFP_BD, (0x04, 0x04, 0x24), auth=1))
        return p

    def find_peer(self, bd):
        for p in self.peers():
            if p.bd == bytes(bd): return p
        return None

    def paired_idx(self, bd):
        for i, d in enumerate(self.paired):
            if d is not None and d.bd == bytes(bd): return i
        return -1

    def _add_paired(self, p):
        i = self.paired_idx(p.bd)
        if i < 0:
            free = [j for j, d in enumerate(self.paired) if d is None]
            if not free: return
            i = free[-1]                        # QEMU's loop keeps the last free slot
        self.paired[i] = Peer(p.type, p.name, p.bd, p.cod)

    def _pair_result(self, p, result, delay):   # 05: result f3 bd6 cod3 ign ext name
        if not result: self._add_paired(p)
        self._send(0x05, bytes((result, 0)) + esc(p.bd) + esc(p.cod) + b'\x00\x00' + p.name.encode()[:16], delay)

    def _link_event(self, idx, up, delay):
        d = self.paired[idx]
        if up and not d.type and getattr(self, 'lose_16', False):   # (tests: the radio 2026-12-16 lost a 16 - the link is up anyway)
            self.conn[0] = idx; self.last[0] = idx
            return
        self._send(0x16 if up else 0x17, esc(d.bd) + bytes((2 if d.type == 1 else 0,)) + (b'' if up else b'\x00'), delay)
        if d.type == 1:
            self._send(0x1F if up else 0x20, esc(d.bd), delay + 0.050)
            self.datalink = up
        t = 1 if d.type else 0
        self.conn[t] = idx if up else -1
        if not t and not up: self._sco(False)
        if up: self.last[t] = idx

    # ---- pins / QOM properties of the QEMU model
    def ext_level(self, port, bit):
        if (port, bit) == (5, 6):
            self.poll()
            if self.ptt_force: return 1
            held = self.ptt or self.b.t() < self.ptt_until
            return 1 if (self.running and held and self.conn[0] >= 0) else 0
        return m_bt.Bt.ext_level(self, port, bit)

    def poll(self):
        was = self.running
        m_bt.Bt.poll(self)
        if was != self.running:
            self.conn, self.datalink, self.pairing = [-1, -1], False, None
            self._sco(False)
            if self.running and self.module_auto is not None and self.last[0] >= 0 and self.paired[self.last[0]] is not None:
                self._link_event(self.last[0], True, self.module_auto)          # (the real module: the last headset, by itself)
                if self.module_auto_gain:
                    bd = esc(self.paired[self.last[0]].bd)
                    self._send(0x21, bd + b"\x0d", self.module_auto + 0.3); self._send(0x22, bd + b"\x09", self.module_auto + 0.35)

    def set_data_link(self, v):
        """the phone app opens / closes its serial link (QOM property data-link)"""
        idx = -1
        for i, d in enumerate(self.paired):
            if d is not None and d.type == 1 and self.find_peer(d.bd): idx = i
        if not self.running or idx < 0: raise RuntimeError('no paired data device in range (or Bluetooth off)')
        if v != (self.conn[1] >= 0): self._link_event(idx, v, 0.100)

    def civ_in(self, data):
        """bytes typed by the data device (chardev btciv -> wire, plain)"""
        if self.running and self.datalink: self.u.feed(bytes(data), at=self.b.t())

    # ---- 20261216v05: the headset side (hfp_peer)
    def _sco(self, on):
        if on != self.sco:
            self.sco = on
            self.sco_log.append((self.b.t(), on))

    def ptt_pulse(self, ms=100):
        """the headset's button as the module shows it: BTPTT high for ms, no release event (stock: one-touch toggles on it)"""
        self.ptt_until = self.b.t() + ms / 1000.0

    def ptt_button(self):
        """the headset's multi-function button as the REAL module shows it (radio 2026-12-16, Shokz OpenComm2 HFP): the module latches
        BTPTT itself - a press sets it high and sends 1E bd 00, the next press sets it low and sends 1E bd 01"""
        i = self.conn[0]
        if i < 0 or not self.running: return False
        self.ptt = not self.ptt
        self._send(0x1E, esc(self.paired[i].bd) + bytes((0 if self.ptt else 1,)), 0.0)
        return True

    def hs_gain_events(self, spk=0x0D, mic=0x09):
        """what a real HFP headset sends after its service-level connection: 21 bd VGS, 22 bd VGM (radio 2026-12-16)"""
        i = self.conn[0]
        if i < 0 or not self.running: return False
        self._send(0x21, esc(self.paired[i].bd) + bytes((spk,)), 0.0)
        self._send(0x22, esc(self.paired[i].bd) + bytes((mic,)), 0.01)
        return True

    def hs_power_off(self, reason=0x08):
        """the headset switched off / out of range: event 17 bd 00 reason (stock compares the reason with 0x15)"""
        i = self.conn[0]
        if i < 0 or not self.running: return False
        self._send(0x17, esc(self.paired[i].bd) + bytes((0, reason)), 0.0)
        self.conn[0] = -1
        self._sco(False)
        return True

    def incoming_pair(self, peer_bd):
        """a remote device starts pairing while pairing reception is on (not in QEMU)"""
        p = self.find_peer(peer_bd)
        self.pairing = p
        self._send(0x06, esc(p.bd) + bytes((p.auth if p.auth is not None else 1,)) + (b'705705' if p.auth != 0 else b''), 0.2, self.b.t())

    # ---- requests (bt_frame / bt_request)
    def rx_from_cpu(self, b):
        if not self.running or not self._alt(7, 1): return
        if b == 0xFE:
            if self.in_frame and not self.rx: self.rx.append(0xFE)
            else: self.in_frame, self.rx = True, bytearray()
            return
        if not self.in_frame: return
        if b == 0xFD:
            self.in_frame = False
            f = bytes(self.rx)
            if len(f) >= 2 and f[0] == 0xFE:
                if self.datalink: self.civ_out += b'\xFE' + f + b'\xFD'
                self.b.event('bt: CI-V frame (%d bytes)%s' % (len(f) + 2, '' if self.datalink else ' (no data link)'))
                return
            self._frame(f)
            return
        if len(self.rx) < 160: self.rx.append(b)

    def _frame(self, f):
        if len(f) < 2 or f[0] != 0xF1: return
        cmd, raw = f[1], f[2:]
        p = raw if cmd in (0x06, 0x13) else unesc(raw)
        self.frames.append((cmd, bytes(raw)))
        S = self._send
        if cmd == 0x01:
            self.enabled = bool(p and p[0])
            return m_bt.Bt._frame(self, f)
        if cmd == 0x02:
            self.b.event('bt: <- fe %s fd' % f.hex(' '))
            k = 0
            for pe in self.peers():
                if p and pe.type != p[0]: k += 1; continue
                S(0x02, esc(pe.bd) + esc(pe.cod) + pe.name.encode()[:16], 1.5 + 0.7 * k); k += 1
            S(0x03, b'\x00', 5.0)
        elif cmd == 0x04:
            self.delayed = [e for e in self.delayed if e[1][2] not in (0x02, 0x03)]
            S(0x03, b'\x01')
        elif cmd == 0x05:
            pe = self.find_peer(p[:6]) if len(p) >= 6 else None
            if pe is None:
                self._pair_result(Peer(0, '', p[:6] if len(p) >= 6 else bytes(6), bytes(3)), 1, 3.0)
            elif pe.auth is not None:
                self.pairing = pe
                S(0x06, esc(pe.bd) + bytes((pe.auth,)) + (b'705705' if pe.auth else b''), 0.8)
            else:
                self._pair_result(pe, 0, 1.5)
        elif cmd == 0x06:
            pe = self.pairing
            if pe is not None:
                okay = len(p) >= 1 and p[0] == 0
                if okay and pe.auth == 0 and bytes(p[1:]) != self.pin: okay = False
                self._pair_result(pe, 0 if okay else 1, 0.6)
                self.pairing = None
        elif cmd == 0x07:
            idx = self.paired_idx(p[1:7]) if len(p) >= 7 else -1
            ok = idx >= 0 and self.find_peer(p[1:7]) is not None
            if ok and self.hfp_refuse and p[0] == 0 and self.paired[idx].bd == HFP_BD: ok = False      # (HFP refused: HSP 07 01 .. works)
            if ok and self.conn[0] == idx: ok = False      # (20261216v07: the real module refuses a connect to the headset it already holds)
            S(0x07, bytes((0 if ok else 1, 0)) + (esc(p[1:7]) if len(p) >= 7 else b'') + (bytes((p[0],)) if ok else b''), 1.2 if ok else 4.0)
            if ok: self._link_event(idx, True, 1.3)
        elif cmd == 0x08:
            idx = self.paired_idx(p[2:8]) if len(p) >= 8 else -1
            S(0x08, bytes((0 if idx >= 0 else 1,)) + ((esc(p[2:8]) + (b'' if self.ev08_stock else b'\x00')) if idx >= 0 else b''), 0.3)
            if idx >= 0: self._link_event(idx, False, 0.4)
        elif cmd == 0x0C:
            if self.raw_0c is not None:                # (20261216v07) raw frames, no flow control (real hardware overruns)
                self.raw_0c_at = self.u.now()
                for fr in self.raw_0c: self.u.feed(bytes(fr), polite=False)
                self.b.event("bt: <- fe %s fd (raw 0C answer)" % f.hex(" "))
                return
            used = [d for d in self.paired if d is not None]
            if not used: S(0x0C, b'\x00\x00')
            for k, d in enumerate(used):
                hs = 1 if d.type == 0 else 0
                S(0x0C, bytes((k + 1, len(used), d.type)) + esc(d.bd) + esc(d.cod) + bytes((hs, hs, 0, 0, 0)) + d.name.encode()[:16])
        elif cmd == 0x0D:
            i = self.paired_idx(p[:6]) if len(p) >= 6 else -1
            if i >= 0:
                self.paired[i] = None
                self.last = [-1 if x == i else x for x in self.last]
            S(0x0D, bytes((0 if i >= 0 else 1, 0)))
        elif cmd == 0x0E:
            idx = self.last[1 if (p and p[0]) else 0]
            if idx >= 0 and self.paired[idx] is not None: S(0x0E, b'\x00\x00' + esc(self.paired[idx].bd))
            else: S(0x0E, b'\x01\x00')
        elif cmd == 0x10:
            self.paired, self.last = [None] * MAXPAIR, [-1, -1]
            S(0x10, b'\x00\x00', 0.5)
        elif cmd in (0x1A, 0x1B):
            S(cmd, (b"\x00\x00" if cmd == 0x1A else b"\x00") + (esc(p[:6]) if len(p) >= 6 else b""))
            if self.conn[0] >= 0 and len(p) >= 6 and self.paired[self.conn[0]].bd == bytes(p[:6]): self._sco(cmd == 0x1A)
        elif cmd in (0x00, 0x0F, 0x12, 0x13, 0x27, 0x28):
            return m_bt.Bt._frame(self, f)
        else:
            self.settings[cmd] = bytes(p)       # 09 0A 0B 11 14 18 24 25 26 29 35 80 81 83 84 85: no answer (as QEMU)
        if cmd not in (0x02,): self.b.event('bt: <- fe %s fd' % f.hex(' '))


def attach(session):
    """Session(setup=attach): replace the board's boot-only model by the full one"""
    b = session.board
    old = b.bt
    new = BtFull(b, b.scif4)
    b.pin_hooks = [new.poll if h == old.poll else h for h in b.pin_hooks]
    b.bt = new
    return new
