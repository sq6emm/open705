"""Bluetooth module IC1131 (HRM1016) on SCIF4 -- port of qemu-machine/src/bt_hrm1016.c
(bt_update_run 664, bt_pin 696, bt_tx_byte 631, bt_frame 596, bt_request 330, bt_pump 108).

QEMU facts this follows:
 * UART (SCIF4, 8N1, no flow control). Runs while BTPWS P4_10 and BTRST P4_11 are both driven
   high as port outputs (both nets have pull-downs: off / in reset while undriven). The PWRS
   rail P7_15 is not looked at. BT_DEMP P5_8 is high while the module runs.
 * CPU -> module only while P7_1 is in an alternate function, module -> CPU only while P7_2
   is (QEMU accepts any function number; the stock firmware uses function 4 = TxD4 / RxD4).
 * Frames FE F1 cmd payload FD, both directions, no checksum. Binary payload bytes >= 0xFA are
   escaped FF 0x (strings are raw).
 * 150 ms after power-up the module sends FE F1 15 00 FD (ready), 10 ms later FE F1 18 FD
   (asks for settings). Nothing else is sent unasked.
 * Requests answered: 0F -> FE F1 0F + 16 bytes (version padded with spaces) + FD;
   27 -> FE F1 27 + version string + FD; 12 -> BD address, class, 00 00, name;
   00 / 01 -> cmd 00; 13 (set name) -> 13 00 00; 28 -> 28 + the argument; 0C -> 0C 00 00
   (no pairings); 0E -> 0E 01 00; 0D -> 0D 01 00; 10 -> 10 00 00 after 500 ms.
   Everything else gets no answer (the pairing / search / connect commands of the QEMU model
   need its emulated peers and are left out here).
 * Module bytes are spaced one byte time of the port, at least 20 us; a full RX FIFO holds them.
"""
PINS_OUT = {(5, 8): 'BT_DEMP', (5, 6): 'BTPTT'}
BD = bytes((0x00, 0x90, 0xC7, 0x70, 0x05, 0x02))
COD = bytes((0x08, 0x04, 0x24))


def esc(data):                          # fr_esc
    out = bytearray()
    for b in data:
        out += bytes((0xFF, b & 0x0F)) if b >= 0xFA else bytes((b,))
    return bytes(out)


def unesc(p):                           # bt_unescape
    out, i = bytearray(), 0
    while i < len(p):
        if p[i] == 0xFF and i + 1 < len(p) and 0x0A <= p[i + 1] <= 0x0F:
            out.append(p[i + 1] + 0xF0)
            i += 2
        else:
            out.append(p[i])
            i += 1
    return bytes(out)


class Bt:
    def __init__(self, board, uart, present=True, version='1.12', name='ICOM BT(IC-705)'):
        self.b, self.u, self.present = board, uart, present
        self.version, self.name = version, name
        self.running = False
        self.rx, self.in_frame = bytearray(), False
        self.delayed = []               # (due, frame), sorted
        uart.min_gap = 20e-6
        uart.attach(self)

    def _alt(self, port, bit):
        g = self.b.gpio
        return g.fn(port, bit) != 0 if hasattr(g, 'fn') else g.driven(port, bit) == 'alt'

    def _run(self):
        g = self.b.gpio
        return self.present and g.driven(4, 10) == 1 and g.driven(4, 11) == 1

    def ext_level(self, port, bit):
        self.poll()
        if (port, bit) == (5, 8):       # BT_DEMP: high while powered (pull-ups to BT3R3V)
            return 1 if self.running else 0
        if (port, bit) == (5, 6):       # BTPTT: R1138 pull-down, no headset here
            return 0
        return None

    def line_ok(self):                  # bt_pump: BT_RXD not muxed -> output goes nowhere
        return self.running and self._alt(7, 2)

    def poll(self):                     # bt_update_run + bt_ev_cb
        run, now = self._run(), self.b.t()
        if run != self.running:
            self.running = run
            self.b.event('bt: %s' % ('power up' if run else 'off'))
            self.u.flush_rx()
            self.delayed, self.rx, self.in_frame = [], bytearray(), False
            if run:
                self._send(0x15, b'\x00', 0.150, now)
                self._send(0x18, b'', 0.160, now)
        while self.delayed and self.delayed[0][0] <= now:
            due, frame = self.delayed.pop(0)
            self.u.feed(frame, at=due)

    def _send(self, cmd, payload=b'', delay=0.0, t=None):
        frame = bytes((0xFE, 0xF1, cmd)) + bytes(payload) + b'\xFD'
        t = self.u.now() if t is None else t
        self.b.event('bt: -> %s%s' % (frame.hex(' '), ' (delayed)' if delay else ''))
        if delay <= 0:
            self.u.feed(frame, at=t)
        else:
            self.delayed.append((t + delay, frame))
            self.delayed.sort(key=lambda e: e[0])

    def rx_from_cpu(self, b):           # bt_tx_byte: frame splitter
        if not self.running or not self._alt(7, 1):
            return
        if b == 0xFE:
            if self.in_frame and not self.rx:
                self.rx.append(0xFE)    # second FE: a CI-V frame (ignored here)
            else:
                self.in_frame, self.rx = True, bytearray()
            return
        if not self.in_frame:
            return
        if b == 0xFD:
            self.in_frame = False
            self._frame(bytes(self.rx))
            return
        if len(self.rx) < 160:
            self.rx.append(b)

    def _frame(self, f):                # bt_frame + bt_request
        if len(f) < 2 or f[0] != 0xF1:
            return
        self.b.event('bt: <- fe %s fd' % f.hex(' '))
        cmd, p = f[1], f[2:]
        if cmd not in (0x06, 0x13):
            p = unesc(p)
        if cmd in (0x00, 0x01):         # power down / enable-disable
            self._send(cmd, b'\x00')
        elif cmd == 0x0F:               # 16-byte module info: version, space padded
            self._send(0x0F, self.version.encode()[:16].ljust(16, b' '))
        elif cmd == 0x27:               # version string
            self._send(0x27, self.version.encode()[:16])
        elif cmd == 0x12:               # local address + class + name
            self._send(0x12, esc(BD) + COD + b'\x00\x00' + self.name.encode()[:16])
        elif cmd == 0x13:               # set name (raw string)
            self.name = p[:16].decode('latin1')
            self._send(0x13, b'\x00\x00')
        elif cmd == 0x28:               # pairing reception on/off
            self._send(0x28, bytes((p[0] if p else 0,)))
        elif cmd == 0x0C:               # paired list: empty
            self._send(0x0C, b'\x00\x00')
        elif cmd == 0x0E:               # last device of a slot: none
            self._send(0x0E, b'\x01\x00')
        elif cmd == 0x0D:               # delete pairing: not found
            self._send(0x0D, b'\x01\x00')
        elif cmd == 0x10:               # initialize
            self._send(0x10, b'\x00\x00', 0.500)
