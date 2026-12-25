"""TI CC3120 Wi-Fi network processor IC1101 on RSPI1 -- port of the transport and the device
commands of qemu-machine/src/cc3120.c (rza1h_cc3120_xfer 1806, nwp_build 230, nwp_update_irq
219, nwp_timer_cb 1740, nwp_update_run 1865, nwp_pin 1891, nwp_command 1488, resp_desc_len
1165). Attach to rspi.Rspi(board, 1).

QEMU facts this follows:
 * Runs while WI_PWS P2_0 = 1 (supply switch; reads 0 while undriven), WI_NRESET P2_4 = 1 and
   WI_NHIB P2_1 = 1, all as port outputs. nRESET counts as high until the CPU drives it the
   first time (module pull-up); once driven and released QEMU sees it low. The PWRS rail P7_15
   is not looked at. Leaving the run state drops everything queued.
 * 20 ms after entering the run state the NWP queues InitComplete (opcode 0x0008).
 * HOST_INTR -> WI_IRQ P2_5 (GIC 445) is high while a message is queued and none is being
   clocked out. It falls when the host's CNYS pattern is recognised and rises again after the
   last byte of the message if another one waits.
 * SPI bytes (QEMU ignores nCS and the SPI mode): MISO is 0xFF except while a message is
   clocked out. Host -> NWP: 21 43 34 12, opcode u16 LE, length u16 LE, payload padded to 4.
   NWP -> host: the host writes 65 87 78 56; the following bytes clocked (MOSI ignored) are
   BA DC CD AB, opcode u16, length u16 (= 8 + payload, NOT padded: the real module, 2026-12-16; the host clocks the pad to 4 out),
   0C 00 00 00 00 00 00 00 (TxPoolCnt 12, DevStatus ...), payload.
 * Responses: opcode & 0x7FFF. sl_DeviceGet 0x8466 {status u16, id u16, option u16, len u16}
   with id 1 option 12 returns {0, 1, 12, n} + n version bytes (n = requested length if
   1..43, else 44): 00 00 00 04 | 02 00 00 00 | 02 02 00 07 | 03 11 00 04 | zeros.
   sl_NetCfgGet 0x8433 id 2 returns the MAC 00:90:C7:70:05:01. sl_Stop 0x8473 returns 0x0473
   and then the event 0x0073. Other gets return zeros of the requested length; any other
   command gets its opcode & 0x7FFF with a zeroed 4-byte status (0x9C27/0x8465: 8 bytes).
   Sockets, scan, connect, profiles and the AP role of the QEMU model are left out.
present=False: MISO floats high (0xFF) and WI_IRQ stays low (R1109 pull-down).
"""
PINS_OUT = {(2, 5): 'WI_IRQ'}
SYNC = bytes((0x21, 0x43, 0x34, 0x12))
CNYS = bytes((0x65, 0x87, 0x78, 0x56))
VERSION = bytes((0x00, 0x00, 0x00, 0x04, 0x02, 0x00, 0x00, 0x00, 0x02, 0x02, 0x00, 0x07,
                 0x03, 0x11, 0x00, 0x04)) + bytes(28)
MAC = bytes((0x00, 0x90, 0xC7, 0x70, 0x05, 0x01))


def build(op, body):                    # nwp_build
    plen = (len(body) + 3) & ~3
    head = bytes((0xBA, 0xDC, 0xCD, 0xAB, op & 0xFF, op >> 8, (len(body) + 8) & 0xFF,
                  (len(body) + 8) >> 8, 0x0C, 0, 0, 0, 0, 0, 0, 0))   # real length; pad on the wire only
    return head + bytes(body) + bytes(plen - len(body))


class Cc3120:
    def __init__(self, board, present=True):
        self.b, self.present = board, present
        self.running, self.booted, self.boot_due = False, False, None
        self.nreset_seen = False
        # 20261225 (radio, fw v06 log: 477 messages read, then "no sync word in 1024 bytes after CNYS ... got [70 69 2e 67 70 69 2e 67 ..]"):
        # a real NWP keeps HOST_INTR high for a while after a message has been clocked out; a CNYS then finds no message (the NWP
        # repeats its last word) and confuses it. TI reads on the rising edge only. irq_lag = seconds WI_IRQ stays high after a
        # message; a CNYS with nothing queued is a protocol error (spurious_cnys) the host must never cause.
        self.irq_lag, self.irq_gap, self.irq_hold_until, self.spurious_cnys = 0.0, 0.0005, 0.0, 0
        self._flush()

    def _flush(self):
        self.outq, self.cur, self.pos = [], None, 0
        self.win = bytearray(8)
        self.state, self.hdr, self.cmd, self.cmd_len = 0, bytearray(), bytearray(), 0

    def _pins(self):
        g = self.b.gpio
        nrst = g.driven(2, 4)
        if nrst in (0, 1):
            self.nreset_seen = True
        nrst_hi = nrst == 1 or (nrst is None and not self.nreset_seen)
        return self.present and g.driven(2, 0) == 1 and g.driven(2, 1) == 1 and nrst_hi

    def poll(self):                     # nwp_update_run + nwp_timer_cb
        run, now = self._pins(), self.b.t()
        if run != self.running:
            self.running = run
            self.b.event('cc3120: %s' % ('run' if run else 'stop'))
            if run:
                self.boot_due = now + 0.020
            else:
                self.booted, self.boot_due = False, None
                self._flush()
        if self.running and not self.booted and self.boot_due <= now:
            self.booted = True
            # InitComplete {Status = INIT_STA_OK, ChipId bytes 00 00 00 04, MoreData 0}
            self._send(0x0008, bytes((0x11, 0x11, 0x11, 0x11, 0, 0, 0, 0x04, 0, 0, 0, 0)))

    def _send(self, op, body):
        self.b.event('cc3120: -> %04x len %d' % (op, len(body)))
        self.outq.append(build(op, body))

    def ext_level(self, port, bit):     # nwp_update_irq
        if (port, bit) != (2, 5):
            return None
        self.poll()
        if self.running and self.irq_lag:  # (a real NWP, 20261225: up while a message is clocked out and irq_lag after it, then down
            t = self.b.t()                 #  for irq_gap before the next one - an edge per message, as TI's host driver expects)
            if self.cur is not None or t < self.irq_hold_until:
                return 1
            if t < self.irq_hold_until + self.irq_gap:
                return 0
        return 1 if self.running and self.cur is None and self.outq else 0

    def select(self):
        pass                            # QEMU does not look at nCS

    def deselect(self):
        pass

    def xfer(self, mosi):               # rza1h_cc3120_xfer
        self.poll()
        if not self.running:
            return 0xFF
        if self.cur is not None:        # clocking a message out
            miso = self.cur[self.pos]
            self.pos += 1
            if self.pos >= len(self.cur):
                self.cur = None
                if self.irq_lag:
                    self.irq_hold_until = self.b.t() + self.irq_lag
            return miso
        self.win = self.win[1:] + bytes((mosi,))
        if self.state == 1:             # opcode + length
            self.hdr.append(mosi)
            if len(self.hdr) == 4:
                self.cmd_len = self.hdr[2] | (self.hdr[3] << 8)
                self.cmd, self.state = bytearray(), 2
                if self.cmd_len == 0:
                    self.state = 0
                    self._command(self.hdr[0] | (self.hdr[1] << 8), bytes(64), 0)
        elif self.state == 2:           # payload, padded to 4
            self.cmd.append(mosi)
            if len(self.cmd) >= (self.cmd_len + 3) & ~3:
                self.state = 0
                self._command(self.hdr[0] | (self.hdr[1] << 8),
                              bytes(self.cmd) + bytes(64), self.cmd_len)
        elif bytes(self.win[4:]) == SYNC:
            self.state, self.hdr = 1, bytearray()
        elif bytes(self.win[4:]) == CNYS:
            if self.outq:
                self.cur, self.pos = self.outq.pop(0), 0
            else:
                self.spurious_cnys += 1     # (a real NWP: no message, it repeats its last word and is confused afterwards)
                if hasattr(self, '_err'):
                    self._err('CNYS with no message queued (WI_IRQ read as a message after the last one)')
            self.win = bytearray(8)
        return 0xFF

    def _command(self, op, p, length):  # nwp_command
        self.b.event('cc3120: cmd %04x len %d' % (op, length))
        if op == 0x8473:                # sl_Stop: response, then the stop event
            self._send(0x0473, bytes(4))
            self._send(0x0073, bytes(4))
            return
        if op in (0x8466, 0x8433, 0x8CB6):      # sl_DeviceGet / sl_NetCfgGet / sl_WlanGet
            ident, opt = p[2] | (p[3] << 8), p[4] | (p[5] << 8)
            want = p[6] | (p[7] << 8)
            data = bytes(want)
            if op == 0x8466 and ident == 1 and opt == 12:
                data = VERSION[:want] if 0 < want < len(VERSION) else VERSION
            elif op == 0x8433 and ident == 2:
                data = MAC
            data = data[:1392]
            desc = bytes((0, 0, ident & 0xFF, ident >> 8, opt & 0xFF, opt >> 8,
                          len(data) & 0xFF, len(data) >> 8))
            self._send(op & 0x7FFF, desc + data)
            return
        if op in (0x940C, 0x940D):      # send / sendto: no response
            return
        self._send(op & 0x7FFF, bytes(8 if op in (0x8465, 0x9C27, 0x8C6C) else 4))
