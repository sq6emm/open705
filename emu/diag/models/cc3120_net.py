"""CC3120 network-processor model with WLAN, NetCfg, NetApp and BSD-socket commands -- the part of
qemu-machine/src/cc3120.c that models/cc3120.py leaves out (nwp_command 1488, sock_cmd 750,
nwp_poll 991, connect_to 390, ap_list 324, ap_client_join_one 456, nwp_timer_cb 1740), for the
tests of the WLAN module (emu/diag/test_m_wlan.py). Transport, pins and InitComplete timing are
those of cc3120.Cc3120.

Same message layouts, opcodes, status values, delays and property names as the QEMU device, so a
sequence that passes here is expected to pass on the shared emulator. Differences:
 * QEMU bridges the NWP sockets to host sockets. Here the network is simulated inside the harness:
   tcp_servers / udp_servers / hosts (DNS) and net_connect() / udp_inject() (see the end of the file).
 * `strict` checks: things QEMU tolerates but a real NWP or TI's host driver would not produce
   (length not a multiple of 4, a second recv/accept while one is pending on the socket, a command
   while InitComplete is still unread, unknown opcodes) are collected in `errors`.
 * Optional real-NWP behaviour QEMU does not model, all off by default: scan_eagain (GetNetworkList
   answers SL_ERROR_WLAN_GET_NETWORK_LIST_EAGAIN n times), txpool (TxPoolCnt of the next messages),
   sync_seq (N2H sync word carries a sequence number), sync_noise (bytes before the sync word),
   double_sync (the sync word twice), close_event (False = older service pack without 0x1010).
 * 20261224 (rtcore/ota.c, docs/OTA.md): TLS client sockets (sl_Socket protocol 100 = SL_SEC_SOCKET, the secure socket options
   25 SECMETHOD / 26 SECURE_MASK / 32 CA file name / 38 disable the certificate store / 42 domain name verification), the module's
   file system (sl_FsOpen / Write / Read / Close / GetInfo / Del: the CA files) and sl_DeviceSet date + time. The TLS layer itself
   is not modelled: after a successful handshake the bytes pass in the clear between the socket and the harness's handler. What IS
   modelled is the verification outcome of sl_Connect, from the server's `tls` attribute {roots: [DER bytes of the roots its chain
   ends at], names: [certificate names, '*.' wildcards], suites: cipher bit mask, min_method: lowest SL_SO_SEC_METHOD_* accepted,
   years: (first, last) of the validity, catalog_unknown: True = the root is not in the module's own certificate catalog}:
   no CA file set -> -453 (connected WITHOUT verification), CA file not on the module -> -454, CA does not sign the chain -> -688,
   name mismatch -> -722, no common cipher -> -340, an old protocol -> -370, no date set or the date outside the validity -> -461
   (connected, date error), root not in the catalog -> -468 (connected), a plain (non-TLS) server -> -340. The -453 / -461 / -468
   cases leave the socket connected, as a real NWP does ("connected, but ..."): the host must treat them as a failure itself.
"""
import struct
from cc3120 import Cc3120, MAC, VERSION

SL_EAGAIN, SL_EBADF, SL_ENSOCK, SL_ECONNREFUSED, SL_EINVAL, SL_ECLOSE, SL_EADDRINUSE = -11, -9, -10, -111, -22, -57, -98
SL_ERROR_DNS_FAIL = -161
SL_ERROR_WLAN_GET_NETWORK_LIST_EAGAIN = -2073
KNOWN = {0x8473, 0x8466, 0x8433, 0x8CB6, 0x9C27, 0x8432, 0x8CB5, 0x9C0B, 0x9C0A, 0x9C61, 0x8CB4, 0x8C86, 0x8C80,
         0x8C81, 0x8C83, 0x8C85, 0x8C84, 0x8C8C, 0x8CAF, 0x9C20, 0x9401, 0x9402, 0x9403, 0x9404, 0x9405, 0x9406,
         0x9407, 0x9408, 0x9409, 0x940A, 0x940B, 0x940C, 0x940D, 0x8464, 0x8465,
         0x84B7, 0xA43C, 0xA43D, 0xA440, 0xA441, 0xA442, 0xA443}           # (20261224: sl_DeviceSet, the file system)
SL_SEC_SOCKET = 100
SO_SECMETHOD, SO_SECURE_MASK, SO_CA_FILE, SO_NO_CERT_STORE, SO_DOMAIN = 25, 26, 32, 38, 42
SEC_SOFT = (-453, -461, -467, -468)    # "connected, but ...": the socket stays connected
SL_ERROR_FS_FILE_NOT_EXISTS = -10341


def name_match(domain, names):
    d = domain.lower()
    for n in names:
        n = n.lower()
        if n == d or (n.startswith('*.') and d.endswith(n[1:]) and '.' not in d[:-len(n) + 1]):
            return True
    return False


def ip_u32(s):
    a = [int(x) for x in s.split('.')]
    return (a[0] << 24) | (a[1] << 16) | (a[2] << 8) | a[3]


def ip_str(v):
    return '%d.%d.%d.%d' % (v >> 24, (v >> 16) & 255, (v >> 8) & 255, v & 255)


def secinfo(sec):                       # ap_secinfo
    return {'open': 0, 'wep': 0x0100, 'wpa': 0x0200 | 0x1000 | 0x04}.get(sec, 0x0400 | 0x1000 | 0x08)


def bssid(ssid):                        # ap_bssid
    h = 5381
    for c in ssid.encode('latin1'):
        h = (h * 33 + c) & 0xFFFFFFFF
    return bytes((0x02, 0x70, 0x05, (h >> 16) & 255, (h >> 8) & 255, h & 255))


class Conn:
    """one TCP connection between an NWP socket and a peer in the harness"""
    def __init__(self, model, peer=('192.168.1.1', 0), handler=None):
        self.model, self.peer, self.handler = model, peer, handler
        self.to_guest, self.from_guest = bytearray(), bytearray()
        self.peer_closed = self.guest_closed = False

    def send(self, data):               # peer -> radio
        self.to_guest += data

    def close(self):                    # peer closes
        self.peer_closed = True

    def take(self):                     # what the radio sent since the last call
        d = bytes(self.from_guest)
        del self.from_guest[:]
        return d


class Sock:
    def __init__(self, typ):
        self.type, self.nonblock, self.listening, self.connected = typ, False, False, False
        self.lport, self.backlog, self.conn, self.dgrams = 0, [], None, []
        self.accept_pending = self.recv_pending = False
        self.recv_op, self.recv_max, self.rcvtimeo, self.recv_deadline = 0, 0, 0.0, None
        self.udp_peer = None
        self.secure, self.sec, self.tls_status = False, {}, None     # (20261224) protocol 100; the secure options set; sl_Connect's outcome


class Cc3120Net(Cc3120):
    def __init__(self, board, present=True):
        # emulated network: the QOM properties of /machine/cc3120 and their defaults
        self.ssid, self.security, self.passphrase, self.extra_ssids = 'QEMU-AP', 'wpa2', '', ''
        self.ip, self.netmask, self.gateway, self.dns = '192.168.1.70', '255.255.255.0', '192.168.1.1', '192.168.1.1'
        self.rssi_neg, self.channel, self._ap_present = 45, 6, True
        self.ap_client, self.ap_client_key = '', ''
        # harness network
        self.tcp_servers, self.udp_servers, self.hosts = {}, {}, {}
        # real-NWP options, protocol log
        self.strict, self.errors, self.cmdlog = True, [], []
        self.scan_eagain, self.txpool, self.sync_seq, self.sync_noise, self.double_sync = 0, 12, False, b'', False
        self.dns_fail_n = 0             # (20261225: the radio: a lookup now and then answers SL_ERROR_DNS_FAIL - the next N lookups fail)
        self.date_sets = 0              # (20261225: sl_DeviceSet date commands seen)
        self.sync_repeat = 0            # (20261225, the radio: the sync word with its sequence number 6+ times before the header) 0 = double_sync rule
        self.close_event = True
        self.sd_hi = 0                  # (20261224) bits 4..7 of every socket byte the NWP sends; it reads only bits 0..3 (TI BSD_SOCKET_ID_MASK)
        self.scan_lie, self.accept_lie, self.recv_lie = 0, None, False     # a module that sends wrong counts / numbers
        self.sock_lie = None            # (20261224) sl_Socket answers this socket byte (one already in use: the host must refuse it and log it)
        self._seq = 0
        self.conns, self.udp_sent, self.scan_policy, self._init_msg = [], [], None, None
        self.tls_log = []               # (20261224) every TLS sl_Connect: (peer, CA file name, domain, status)
        self.nvm_defaults()
        Cc3120.__init__(self, board, present)

    # ---- module flash (nvm_defaults) ------------------------------------------------------
    def nvm_defaults(self):
        self.role, self.conn_policy, self.mac = 0, 0, bytes(MAC)
        self.role_pending = None
        self.sta_addr_mode, self.st = 1, (0, 0, 0, 0)
        self.ap_ssid, self.ap_key, self.ap_sec, self.ap_hidden, self.ap_maxsta, self.ap_chan = 'mysimplelink', '', 0, 0, 0, 1
        self.ap_ip, self.ap_mask = 0x0A7B2D01, 0xFFFFFF00
        self.ap_gw = self.ap_dns = self.ap_ip
        self.dhcp_lease, self.dhcp_start, self.dhcp_end = 0, 0x0A7B2D02, 0x0A7B2DFE
        self.profiles, self.cfg = [], {}
        self.fs = {}                    # (20261224) the module's serial-flash files: name -> bytes (kept over restarts, like the flash)
        self.date = None                # sl_DeviceSet date: (sec, min, hour, day, mon, year), None = never set since power-up
        self.fs_writes = 0

    # ---- transport overrides --------------------------------------------------------------
    def _flush(self):
        Cc3120._flush(self)
        self.delayed = []
        self.socks = {}
        self.connected = self.ip_acquired = self.joining = False
        self.ap_up = False
        self.cl_assoc = self.cl_leased = False
        self.cl_ip, self.cl_refused = 0, 0
        self.cur_ssid, self.ipcfg = '', (0, 0, 0, 0)
        self.scan_calls = 0
        self._init_msg = None
        self.date = None                # (20261224: the date set by sl_DeviceSet lives until the module is powered down)
        self.fs_open = {}

    def _build(self, op, body):
        plen = (len(body) + 3) & ~3
        sync = bytearray((0xBA, 0xDC, 0xCD, 0xAB))
        if self.sync_seq:               # N2H_SYNC_PATTERN_SEQ_NUM_EXISTS | TxSeqNum (TI driver.c)
            sync[0] = (sync[0] & 0xF8) | 4 | (self._seq & 3)
            self._seq += 1
        head = bytes(self.sync_noise) + bytes(sync) * (self.sync_repeat or (2 if self.double_sync else 1)) + \
            struct.pack('<HHBBHHH', op, len(body) + 8, self.txpool & 0xFF, 0, 0, 0, 0)   # the real length; the pad to 4 only on the wire (TI _SL_PROTOCOL_ALIGN_SIZE: the host clocks it out)
        msg = head + bytes(body) + bytes(plen - len(body))
        # 20261224: the NWP sends whole 32-bit words. With sync_noise of 1..3 bytes the sync word starts off a word boundary and the
        # message ends with the rest of its last word, which the host must clock out (TI driver.c _SlDrvRxHdrRead *pAlignSize, read by
        # _SlDrvMsgRead after the payload). A host that stops early leaves those bytes queued: they come out when it writes its next
        # CNYS pattern, which the NWP then does not recognise (radio 2026-12-24: -30003 "WI_IRQ high but no valid message").
        return msg + bytes(-len(msg) % 4)

    def _sdb(self, sd):                 # the socket byte as the NWP sends it
        return (sd & 0x0F) | (self.sd_hi & 0xF0)

    def _send(self, op, body, delay=0.0, hook=None):
        if delay > 0:
            self.delayed.append((self.b.t() + delay, op, bytes(body), hook))
            self.delayed.sort(key=lambda d: d[0])
            return
        self.b.event('cc3120: -> %04x len %d' % (op, len(body)))
        self.outq.append(self._build(op, body))

    def poll(self):
        run, now = self._pins(), self.b.t()
        if run != self.running:
            self.running = run
            self.b.event('cc3120: %s' % ('run' if run else 'stop'))
            if run:
                self.boot_due = now + 0.020
            else:
                self.booted, self.boot_due = False, None
                self._flush()
        if not self.running:
            return
        if not self.booted and self.boot_due <= now:
            if self.role_pending is not None:
                self.role, self.role_pending = self.role_pending, None
            self.booted = True
            self._send(0x0008, struct.pack('<I', 0x33333333 if self.role == 2 else 0x11111111) + bytes((0, 0, 0, 4, 0, 0, 0, 0)))
            self._init_msg = self.outq[-1]
            if self.role == 2:          # the soft AP comes up with its own address
                self.cur_ssid, self.ipcfg = self.ap_ssid, (self.ap_ip, self.ap_mask, self.ap_gw, self.ap_dns)
                self._send(0x1825, struct.pack('<III', self.ap_ip, self.ap_gw or self.ap_ip, self.ap_dns or self.ap_ip),
                           delay=0.100, hook=self._ap_is_up)
            elif self.conn_policy & 1:
                self._autoconnect()
        while self.delayed and self.delayed[0][0] <= now:
            _, op, body, hook = self.delayed.pop(0)
            if hook is not None and hook() is False:
                continue
            if op:
                self._send(op, body)
        self._sock_poll(now)

    def _err(self, text):
        self.errors.append(text)
        self.b.event('cc3120: PROTOCOL ERROR %s' % text)

    # ---- link -----------------------------------------------------------------------------
    @property
    def ap_present(self):
        return self._ap_present

    @ap_present.setter
    def ap_present(self, v):            # nwp_set_ap_present
        self._ap_present = v
        if not v and self.connected:
            self._close_all()
            self._link_down(0)

    def _link_event(self, op, ssid, reason, delay=0.0, hook=None):
        s = ssid.encode('latin1')[:32]
        self._send(op, bytes((len(s),)) + s + bytes(32 - len(s)) + bssid(ssid) + bytes((reason,)), delay, hook)

    def _link_down(self, reason):
        if self.connected:
            self._link_event(0x0881, self.cur_ssid, reason)
        self.connected = self.ip_acquired = self.joining = False
        self.delayed = [d for d in self.delayed if d[1] not in (0x0880, 0x1825)]

    def _connect_to(self, ssid, key):   # connect_to
        ok = self._ap_present and ssid == self.ssid
        if ok and self.passphrase and secinfo(self.security):
            if key != self.passphrase:
                self._link_event(0x0881, ssid, 15, 2.0)
                return
        if not ok:
            return                      # no such network: the NWP keeps scanning, nothing is reported
        if self.connected:
            self._link_down(200)
        self.cur_ssid = ssid
        if self.sta_addr_mode == 0 and self.st[0]:
            self.ipcfg = self.st
        else:
            self.ipcfg = (ip_u32(self.ip), ip_u32(self.netmask), ip_u32(self.gateway), ip_u32(self.dns))
        self.joining = True

        def up():
            self.connected, self.joining = True, False

        def got():
            if not self.connected:
                return False
            self.ip_acquired = True
        self._link_event(0x0880, ssid, 0, 0.5, up)
        self._send(0x1825, struct.pack('<III', self.ipcfg[0], self.ipcfg[2], self.ipcfg[3]), 1.5, got)

    def _autoconnect(self):
        best = None
        for p in self.profiles:
            if self._ap_present and p['ssid'] == self.ssid and (best is None or p['prio'] > best['prio']):
                best = p
        if best and not self.connected and not self.joining:
            self._connect_to(best['ssid'], best['key'])

    # ---- AP role --------------------------------------------------------------------------
    def _ap_is_up(self):
        self.ap_up = self.ip_acquired = True
        self.delayed.append((self.b.t() + 1.0, 0, b'', self._ap_client_join))
        self.delayed.sort(key=lambda d: d[0])

    def _ap_client_join(self):          # ap_client_join_one
        if not self.ap_up or self.cl_assoc or not self.ap_client:
            return False
        if self.ap_sec and self.ap_client_key and self.ap_client_key != self.ap_key:
            self.cl_refused += 1
            return False
        mac = bytes(int(x, 16) for x in self.ap_client.split(':')) if self.ap_client.count(':') == 5 else bytes((2, 0, 0, 0x70, 5, 0x0A))
        self.cl_mac, self.cl_ip, self.cl_assoc = mac, self.dhcp_start or ((self.ap_ip & 0xFFFFFF00) | 10), True
        self._send(0x082E, mac + bytes(2), 0.3)

        def leased():
            self.cl_leased = True
        self._send(0x182C, struct.pack('<I', self.cl_ip) + mac + bytes(2), 0.8, leased)
        return False

    def ap_client_set(self, spec, key=''):      # QOM ap-client / ap-client-key
        if self.cl_assoc and self.ap_up:
            if self.cl_leased:
                self._send(0x182D, struct.pack('<I', self.cl_ip) + self.cl_mac + bytes(2))
            self._send(0x082F, self.cl_mac + bytes(2))
        self.cl_assoc = self.cl_leased = False
        self.ap_client, self.ap_client_key = spec, key
        if self.ap_up:
            self._ap_client_join()

    def ap_info(self):                  # nwp_get_ap_info (first client only)
        return 'role=%u up=%d ssid=%s sec=%u ch=%u key=%s ip=%s dhcp=%s-%s client=%d leased=%d client-ip=%s refused=%u stations=%u max=%u' % (
            self.role, self.ap_up, self.ap_ssid, self.ap_sec, self.ap_chan, self.ap_key, ip_str(self.ap_ip), ip_str(self.dhcp_start),
            ip_str(self.dhcp_end), self.cl_assoc, self.cl_leased, ip_str(self.cl_ip), self.cl_refused, int(self.cl_assoc), self.ap_maxsta or 4)

    # ---- commands -------------------------------------------------------------------------
    def _ap_list(self):                 # ap_list
        out = []
        if self._ap_present and self.ssid:
            out.append((self.ssid, -self.rssi_neg, secinfo(self.security), self.channel))
        for i, e in enumerate(x for x in self.extra_ssids.split(',') if x):
            out.append((e, -(self.rssi_neg + 12 + 7 * i), secinfo('open' if i & 1 else 'wpa2'), 1 + (5 * i) % 11))
        r = b''
        for ssid, rssi, sec, ch in out[:32]:
            s = ssid.encode('latin1')[:32]
            r += s + bytes(32 - len(s)) + bssid(ssid) + struct.pack('<BbHBB', len(s), rssi, sec, ch, 0)
        return len(out[:32]), r

    def _cfg_apply(self, op, p):        # cfg_apply
        ident, opt, n = struct.unpack_from('<HHH', p, 2)
        v = p[8:8 + n]
        self.cfg[(op, ident, opt)] = bytes(v)
        if op == 0x8432:
            if ident == 1 and n >= 6:
                self.mac = bytes(v[:6])
            elif ident == 7:
                self.sta_addr_mode = 0 if opt == 0 else 1
                if opt == 0 and n >= 16:
                    self.st = struct.unpack_from('<IIII', v)
            elif ident == 8 and n >= 16:
                self.ap_ip, self.ap_mask, self.ap_gw, self.ap_dns = struct.unpack_from('<IIII', v)
        elif op == 0x8CB5 and ident == 0:
            if opt == 0:
                self.ap_ssid = v[:32].decode('latin1')
            elif opt == 3:
                self.ap_chan = v[0] if n else 0
            elif opt == 4:
                self.ap_hidden = v[0] if n else 0
            elif opt == 6:
                self.ap_sec = v[0] if n else 0
            elif opt == 7:
                self.ap_key = v[:64].decode('latin1')
            elif opt == 0x13:
                self.ap_maxsta = v[0] if n else 0
        elif op == 0x9C0B and ident == 2 and opt == 0 and n >= 12:
            self.dhcp_lease, self.dhcp_start, self.dhcp_end = struct.unpack_from('<III', v)

    def _command(self, op, p, length):  # nwp_command
        body = bytes(p[:length])
        self.cmdlog.append((op, body))
        self.b.event('cc3120: cmd %04x len %d' % (op, length))
        if self.strict:
            if length & 3:
                self._err('command %04x: length %d is not a multiple of 4' % (op, length))
            if self._init_msg is not None and (self.cur is self._init_msg or any(m is self._init_msg for m in self.outq)):
                self._err('command %04x sent while InitComplete is still unread' % op)
            if op not in KNOWN:
                self._err('unknown opcode %04x' % op)
        rop = op & 0x7FFF
        if (op & 0xFF00) == 0x9400:
            return self._sock_cmd(op, p, length)
        if (op & 0xFF00) == 0xA400:
            return self._fs_cmd(op, p, length)
        if op == 0x84B7:                # sl_DeviceSet {u16 Status, u16 SetId, u16 Option, u16 Len} + value
            ident, opt, n = struct.unpack_from('<HHH', p, 2)
            if ident == 1 and opt == 11 and n >= 24 and length >= 8 + 24:
                self.date = struct.unpack_from('<6I', p, 8); self.date_sets += 1
            self._send(rop, bytes(4))
            return
        if op == 0x8473:                # sl_Stop (drops a pending role change: seen on the radio 2026-12-16)
            self.role_pending = None
            self._send(0x0473, bytes(4))
            self._send(0x0073, bytes(4))
            self._close_all()
            self.connected = self.ip_acquired = self.joining = self.ap_up = False
            self.cl_assoc = self.cl_leased = False
            self.delayed = []
            return
        if op in (0x8466, 0x8433, 0x8CB6):
            ident, opt, want = struct.unpack_from('<HHH', p, 2)
            data = bytes(want)
            if op == 0x8466 and ident == 1 and opt == 12:
                data = VERSION[:want] if 0 < want < len(VERSION) else VERSION
            elif op == 0x8433 and ident == 2:
                data = self.mac
            elif op == 0x8433 and ident == 7:
                opt = self.sta_addr_mode
                data = struct.pack('<IIII', *self.ipcfg) if self.ip_acquired and self.role == 0 else bytes(16)
            elif op == 0x8433 and ident == 8:
                opt, data = 4, struct.pack('<IIII', self.ap_ip, self.ap_mask, self.ap_gw, self.ap_dns)
            elif op == 0x8433 and ident == 3:
                data = bytes((1 if self.role == 2 and self.cl_assoc else 0,))
            elif op == 0x8433 and ident == 4:
                data = b''
                if self.role == 2 and self.cl_assoc and want >= 48:
                    data = struct.pack('<I', self.cl_ip if self.cl_leased else 0) + self.cl_mac + bytes(2) + b'QEMU-CLIENT' + bytes(25)
            elif op == 0x8CB6 and (0x8CB5, ident, opt) in self.cfg:
                v = self.cfg[(0x8CB5, ident, opt)]
                data = v[:want] if want else v
            self._send(rop, struct.pack('<HHHH', 0, ident, opt, len(data)) + data)
            return
        resp = bytearray(8 if op in (0x8465, 0x9C27, 0x8C6C) else 244 if op == 0x8C84 else 76 if op == 0x8CAF else 4)
        if op == 0x9C27:
            ident, opt, want = struct.unpack_from('<HHH', p, 2)
            if (0x9C0B, ident, opt) in self.cfg:
                v = self.cfg[(0x9C0B, ident, opt)]
                v = v[:want] if want else v
                self._send(rop, struct.pack('<HHHH', 0, ident, opt, len(v)) + v)
                return
        elif op in (0x8432, 0x8CB5, 0x9C0B):
            if length >= 8 and length >= 8 + struct.unpack_from('<H', p, 6)[0]:
                self._cfg_apply(op, p)
            elif self.strict:
                self._err('set %04x: ConfigLen beyond the command' % op)
        elif op == 0x8CB4:
            self.role_pending = p[0]    # effective after the next restart - unless sl_Stop comes first (the radio 2026-12-16: the old role came back)
        elif op == 0x8C86:
            if p[0] == 0x10:
                self.conn_policy = p[2]
            if p[0] == 0x20:
                self.scan_policy = (p[2], struct.unpack_from('<I', p, 4)[0] if p[3] >= 4 else 0)
        elif op == 0x8C80:              # {SecType, SsidLen, Bssid[6], PasswordLen} + ssid + key
            sl, kl = min(p[1], 32), min(p[8], 64)
            if length < 9 + sl + kl:
                self._err('connect: ssid/key beyond the command')
                sl = kl = 0
            self._send(0x0C80, bytes(4))
            self._connect_to(bytes(p[9:9 + sl]).decode('latin1'), bytes(p[9 + sl:9 + sl + kl]).decode('latin1'))
            return
        elif op == 0x8C81:
            if not self.connected:
                resp[0] = 1
            self._send(0x0C81, resp)
            self._link_down(200)
            self._close_all()
            return
        elif op == 0x8C83:
            sl, kl = min(p[2], 32), min(p[10], 64)
            idx = -1
            if len(self.profiles) < 7 and length >= 12 + sl + kl:
                idx = len(self.profiles)
                self.profiles.append(dict(ssid=bytes(p[12:12 + sl]).decode('latin1'), key=bytes(p[12 + sl:12 + sl + kl]).decode('latin1'), sec=p[0], prio=p[3]))
            struct.pack_into('<h', resp, 0, idx)
        elif op == 0x8C85:
            self.profiles = [] if p[0] == 0xFF else [x for i, x in enumerate(self.profiles) if i != p[0]]
        elif op == 0x8C8C:              # sl_WlanGetNetworkList {Index, Count}
            self.scan_calls += 1
            if self.scan_eagain:
                self.scan_eagain -= 1
                self._send(0x0C8C, struct.pack('<hH', SL_ERROR_WLAN_GET_NETWORK_LIST_EAGAIN, 0))
                return
            if self.scan_lie:           # count beyond what was asked for, with that many entries
                self._send(0x0C8C, struct.pack('<HH', self.scan_lie, 0) + (b'EVIL' * 11) * self.scan_lie)
                return
            n, lst = self._ap_list()
            idx, cnt = p[0], p[1]
            m = min(n - idx, cnt) if idx < n else 0
            self._send(0x0C8C, struct.pack('<HH', m, 0) + lst[44 * idx:44 * (idx + m)])
            return
        elif op == 0x8CAF:
            if self.connected:
                struct.pack_into('<I', resp, 0, 1234)
                struct.pack_into('<hh', resp, 12, -self.rssi_neg, -self.rssi_neg)
        elif op == 0x9C20:              # {u16 len, u8 family, u8 pad} + name
            nl = min(struct.unpack_from('<H', p, 0)[0], 255, max(length - 4, 0))
            name = bytes(p[4:4 + nl]).decode('latin1')
            self._send(0x1C20, bytes(4))
            ip = 0
            if self.dns_fail_n > 0: self.dns_fail_n -= 1
            elif self.ip_acquired:
                if name.lower() in self.hosts:
                    ip = ip_u32(self.hosts[name.lower()])
                elif name.count('.') == 3 and name.replace('.', '').isdigit():
                    ip = ip_u32(name)
            self._send(0x1820, struct.pack('<hHIII', 0 if ip else SL_ERROR_DNS_FAIL, 0, ip, 0, 0), 0.020)
            return
        self._send(rop, resp)

    # ---- sockets (sock_cmd, nwp_poll) -----------------------------------------------------
    def _close_all(self):
        for k in self.socks.values():
            if k.conn:
                k.conn.guest_closed = True
        self.socks = {}

    def _resp(self, op, status, sd):
        self._send(op, struct.pack('<hBB', status, self._sdb(sd), 0))

    @staticmethod
    def _addr(p):                       # _SocketAddrIPv4Command_t: port and address in network order
        return ip_str(struct.unpack_from('>I', p, 8)[0]), struct.unpack_from('>H', p, 4)[0]

    def _sock_cmd(self, op, p, length):
        rop = op & 0x7FFF
        if op == 0x9401:
            free = [i for i in range(16) if i not in self.socks]
            if not free or length < 4 or p[0] != 2:
                return self._resp(rop, SL_ENSOCK if not free else SL_EINVAL, 0)
            if p[2] == SL_SEC_SOCKET and p[1] != 1:
                return self._resp(rop, -94, 0)                      # SL_ERROR_BSD_ESOCKTNOSUPPORT: TLS over a stream socket only
            if p[2] == SL_SEC_SOCKET and sum(1 for o in self.socks.values() if o.secure) >= 6:
                return self._resp(rop, -460, 0)                     # SL_ERROR_BSD_ESECT00MANYSSLOPENED (the module's 6 TLS sockets)
            self.socks[free[0]] = Sock(1 if p[1] == 1 else 2)
            self.socks[free[0]].secure = p[2] == SL_SEC_SOCKET
            if self.sock_lie is not None:
                return self._resp(rop, self.sock_lie, self.sock_lie)
            return self._resp(rop, self._sdb(free[0]), free[0])
        sd = (p[2] if op in (0x9404, 0x9406, 0x940A, 0x940B, 0x940C, 0x940D) else p[0]) & 0x0F     # (TI BSD_SOCKET_ID_MASK)
        k = self.socks.get(sd)
        if op == 0x9402:
            if k:
                if k.conn:
                    k.conn.guest_closed = True
                del self.socks[sd]
            self._resp(rop, 0 if k else SL_EBADF, sd)
            if k and self.close_event:
                self._resp(0x1010, 0, sd)
            return
        if op in (0x940A, 0x940B):
            if not k:
                return self._send(0x100A if op == 0x940A else 0x100B, struct.pack('<hBB', SL_EBADF, self._sdb(sd), 0) + bytes(0 if op == 0x940A else 8))
            if k.recv_pending and self.strict:
                self._err('recv on socket %d while one is pending' % sd)
            k.recv_pending, k.recv_op, k.recv_max = True, op & 0xFF, struct.unpack_from('<H', p, 0)[0]
            k.recv_deadline = self.b.t() + k.rcvtimeo if k.rcvtimeo else None
            return
        if op in (0x940C, 0x940D):      # no response
            hl = 4 if op == 0x940C else 12
            n = min(struct.unpack_from('<H', p, 0)[0], max(length - hl, 0))
            data = bytes(p[hl:hl + n])
            if self.strict and struct.unpack_from('<H', p, 0)[0] > length - hl:
                self._err('send: length field beyond the command')
            if not k or not self.ip_acquired:
                return
            if k.type == 1:
                if k.conn and not k.conn.peer_closed:
                    k.conn.from_guest += data
                    if k.conn.handler:
                        k.conn.handler(k.conn, data)
            else:
                dst = self._addr(p) if op == 0x940D else k.udp_peer
                f = self.udp_servers.get(dst) if dst else None
                self.udp_sent.append((dst, data))
                if f:
                    r = f(data, (ip_str(self.ipcfg[0]), k.lport))
                    if r is not None:
                        k.dgrams.append((r, dst))
            return
        if not k:
            return self._resp(rop, SL_EBADF, sd)
        if op == 0x9404:
            port = self._addr(p)[1]
            if port and any(o.lport == port and o is not k and o.type == k.type for o in self.socks.values()):
                return self._resp(rop, SL_EADDRINUSE, sd)
            k.lport = port
            return self._resp(rop, 0, sd)
        if op == 0x9406:
            dst = self._addr(p)
            if k.type == 2:
                k.udp_peer, k.connected = dst, True
                return self._resp(rop, 0, sd)
            if not self.ip_acquired:
                return self._resp(rop, SL_ECONNREFUSED, sd)
            self._resp(rop, 0, sd)
            h = self.tcp_servers.get(dst)

            def done(k=k, sd=sd, h=h, dst=dst):
                if self.socks.get(sd) is not k:
                    return False
                if h is None:
                    self._resp(0x1006, SL_ECONNREFUSED, sd)
                    return False
                st = self._tls_check(k, h) if k.secure else 0
                k.tls_status = st
                if st and st not in SEC_SOFT:              # the handshake failed: nothing connected
                    self.tls_log.append((dst, k.sec.get(SO_CA_FILE), k.sec.get(SO_DOMAIN), st))
                    self._resp(0x1006, st, sd)
                    return False
                if k.secure:
                    self.tls_log.append((dst, k.sec.get(SO_CA_FILE), k.sec.get(SO_DOMAIN), st))
                k.conn, k.connected = Conn(self, dst, h), True
                k.conn.secure, k.conn.tls_status = k.secure, st
                self.conns.append(k.conn)
                self._resp(0x1006, st, sd)
                return False
            self.delayed.append((self.b.t() + 0.030, 0, b'', done))
            self.delayed.sort(key=lambda d: d[0])
            return
        if op == 0x9405:
            k.listening = True
            return self._resp(rop, 0, sd)
        if op == 0x9403:
            if not k.listening:
                return self._resp(rop, SL_EBADF, sd)
            if k.accept_pending and self.strict:
                self._err('accept on socket %d while one is pending' % sd)
            k.accept_pending = True
            return self._resp(rop, 0, sd)
        if op == 0x9408:                # {Sd, Level, OptionName, OptionLen} + value
            if p[1] == 1 and p[2] == 24 and length >= 8:
                k.nonblock = struct.unpack_from('<I', p, 4)[0] != 0
            if p[1] == 1 and p[2] == 20 and length >= 12:
                k.rcvtimeo = struct.unpack_from('<I', p, 4)[0] + struct.unpack_from('<I', p, 8)[0] / 1e6
            if p[1] == 1 and p[2] in (SO_SECMETHOD, SO_SECURE_MASK, SO_CA_FILE, SO_NO_CERT_STORE, SO_DOMAIN):   # (20261224) the secure options
                n = p[3]
                if length < 4 + n:
                    self._err('setsockopt %d: value beyond the command' % p[2])
                    return self._resp(rop, SL_EINVAL, sd)
                if not k.secure:
                    return self._resp(rop, -94, sd)                 # (not a secure socket)
                if k.connected:
                    return self._resp(rop, -465, sd)                # (after the handshake: refused)
                k.sec[p[2]] = bytes(p[4:4 + n])
            return self._resp(rop, 0, sd)
        if op == 0x9409:
            return self._send(rop, bytes((0, self._sdb(sd), 4, 0)) + struct.pack('<I', int(k.nonblock) if p[2] == 24 else 0))
        if op == 0x9407:
            self._resp(rop, 0, 0)
            return
        self._resp(rop, SL_EINVAL, sd)

    def _sock_poll(self, now):
        for sd, k in list(self.socks.items()):
            if k.accept_pending and k.backlog:
                c = k.backlog.pop(0)
                free = [i for i in range(16) if i not in self.socks]
                k.accept_pending = False
                if not free:
                    c.peer_closed = True
                    self._send(0x1003, struct.pack('<hBB', SL_ENSOCK, self._sdb(sd), 2) + bytes(8))
                else:
                    n = Sock(1)
                    n.conn, n.connected = c, True
                    self.socks[free[0]] = n
                    self._send(0x1003, struct.pack('<hBB', self._sdb(free[0]) if self.accept_lie is None else self.accept_lie, self._sdb(sd), 2) + struct.pack('>HHI', c.peer[1], 0, ip_u32(c.peer[0])))
            if k.recv_pending:
                data, st, frm = b'', None, None
                if k.type == 1:
                    c = k.conn
                    if c and c.to_guest:
                        data = bytes(c.to_guest[:min(k.recv_max, 1472)])
                        del c.to_guest[:len(data)]
                        st = len(data)
                    elif c and c.peer_closed:
                        st = 0
                    elif not c:
                        st = SL_ECLOSE
                elif k.dgrams:
                    data, frm = k.dgrams.pop(0)
                    data = data[:min(k.recv_max, 1472)]
                    st = len(data)
                if st is None and (k.nonblock or (k.recv_deadline is not None and now >= k.recv_deadline)):
                    st = SL_EAGAIN
                if st is None:
                    continue
                k.recv_pending = False
                r = struct.pack('<hBB', st, self._sdb(sd), 2)
                if k.recv_op == 0x0B:
                    r += struct.pack('>HHI', frm[1], 0, ip_u32(frm[0])) if frm else bytes(8)
                self._send(0x100B if k.recv_op == 0x0B else 0x100A, r + (b'' if self.recv_lie else data))

    # ---- 20261224: TLS verification outcome, the file system ------------------------------
    def _tls_check(self, k, h):
        """sl_Connect of a secure socket: the status the NWP reports (0 = verified; SEC_SOFT = connected anyway; else refused)"""
        tls = getattr(h, 'tls', None)
        if not tls:
            return -340                                         # a server that does not speak TLS: handshake failure
        meth = k.sec.get(SO_SECMETHOD)
        if meth is not None and meth[0] != 4 and meth[0] < tls.get('min_method', 3):
            return -370                                         # protocol version (GitHub: TLS 1.2 at least)
        mask = k.sec.get(SO_SECURE_MASK)
        if mask is not None and len(mask) >= 4 and not (struct.unpack_from('<I', mask)[0] & tls.get('suites', 0xFFFFFFFF)):
            return -340
        ca = k.sec.get(SO_CA_FILE)
        if ca is None:
            return -453                                         # connected without server verification
        ca = ca.rstrip(b'\0').decode('latin1')
        if ca not in self.fs:
            return -454
        if bytes(self.fs[ca]) not in [bytes(r) for r in tls.get('roots', [])]:
            return -688                                         # ASN no signer: the CA does not sign the chain
        dom = k.sec.get(SO_DOMAIN)
        if dom is not None and not name_match(dom.rstrip(b'\0').decode('latin1'), tls.get('names', [])):
            return -722
        y0, y1 = tls.get('years', (2025, 2027))
        if self.date is None or not (y0 <= self.date[5] <= y1):
            return -461                                         # connected, date verification error
        if tls.get('catalog_unknown') and SO_NO_CERT_STORE not in k.sec:
            return -468                                         # connected, root not in the module's catalog
        return 0

    def _fs_cmd(self, op, p, length):
        rop = op & 0x7FFF
        def name_at(o):
            b = bytes(p[o:length])
            return b.split(b'\0')[0].decode('latin1')
        if op == 0xA43C:                # sl_FsOpen {u32 Mode, u32 Token} + name (NUL, padded)
            mode, = struct.unpack_from('<I', p, 0)
            name, acc = name_at(8), (mode >> 12) & 0xF
            if not name or len(name) >= 180:
                return self._send(rop, struct.pack('<iI', -10287, 0))
            if acc == 0 and name not in self.fs:
                return self._send(rop, struct.pack('<iI', SL_ERROR_FS_FILE_NOT_EXISTS, 0))
            if acc == 2 and name in self.fs:
                return self._send(rop, struct.pack('<iI', -10254, 0))     # (create: the file exists)
            if acc in (2, 3):
                gran = (256, 1024, 4096, 16384, 65536)[(mode >> 8) & 0xF if ((mode >> 8) & 0xF) < 5 else 0]
                maxsz = gran * (mode & 0xFF)
                if maxsz <= 0:
                    self._err('fs open %s: no maximum size' % name)
            else:
                maxsz = len(self.fs.get(name, b''))
            h = 0x100 + len(self.fs_open) + self.fs_writes
            self.fs_open[h] = dict(name=name, acc=acc, buf=bytearray() if acc in (2, 3) else bytearray(self.fs.get(name, b'')), max=maxsz)
            return self._send(rop, struct.pack('<iI', h, 0))
        if op == 0xA441:                # sl_FsWrite {u32 Handle, u32 Offset, u16 Len, u16 pad} + data
            h, off, n = struct.unpack_from('<IIH', p, 0)
            f = self.fs_open.get(h)
            if not f or f['acc'] == 0:
                return self._send(rop, struct.pack('<hH', -10273, 0))
            if n > 1456 or length < 12 + n:
                self._err('fs write: %d bytes (more than a chunk, or beyond the command)' % n)
            if off + n > f['max']:
                return self._send(rop, struct.pack('<hH', -10283, 0))       # beyond the size given at the creation
            buf = f['buf']
            if len(buf) < off:
                buf += bytes(off - len(buf))
            buf[off:off + n] = bytes(p[12:12 + n])
            return self._send(rop, struct.pack('<hH', n, 0))
        if op == 0xA440:                # sl_FsRead {u32 Handle, u32 Offset, u16 Len, u16 pad} -> {i16 len, u16} + data
            h, off, n = struct.unpack_from('<IIH', p, 0)
            f = self.fs_open.get(h)
            if not f:
                return self._send(rop, struct.pack('<hH', -10273, 0))
            d = bytes(f['buf'][off:off + n])
            return self._send(rop, struct.pack('<hH', len(d), 0) + d)
        if op == 0xA43D:                # sl_FsClose {u32 Handle, u32 CertNameLen, u32 SigLen}
            h, = struct.unpack_from('<I', p, 0)
            f = self.fs_open.pop(h, None)
            if not f:
                return self._send(rop, struct.pack('<hH', -10273, 0))
            if f['acc'] != 0:
                self.fs[f['name']] = bytes(f['buf'])
                self.fs_writes += 1
            return self._send(rop, struct.pack('<hH', 0, 0))
        if op == 0xA442:                # sl_FsGetInfo {u32 Token} + name
            name = name_at(4)
            if name not in self.fs:
                return self._send(rop, struct.pack('<hH', SL_ERROR_FS_FILE_NOT_EXISTS, 0) + bytes(32))
            n = len(self.fs[name])
            return self._send(rop, struct.pack('<hHII4III', 0, 0, n, n, 0, 0, 0, 0, n, self.fs_writes))
        if op == 0xA443:                # sl_FsDel {u32 Token} + name
            name = name_at(4)
            st = 0 if self.fs.pop(name, None) is not None else SL_ERROR_FS_FILE_NOT_EXISTS
            return self._send(rop, struct.pack('<hH', st, 0))
        self._send(rop, struct.pack('<hH', SL_EINVAL, 0))

    # ---- the harness side of the network --------------------------------------------------
    def net_connect(self, port, peer=('192.168.1.50', 40000)):
        """a LAN host opens a TCP connection to the radio; None = refused (nothing listens there)"""
        self.poll()
        for k in self.socks.values():
            if k.type == 1 and k.listening and k.lport == port and self.ip_acquired:
                c = Conn(self, peer)
                k.backlog.append(c)
                self.conns.append(c)
                return c
        return None

    def udp_inject(self, port, data, src=('192.168.1.50', 40000)):
        """a datagram for a UDP socket of the radio bound to `port`; False = no such socket"""
        for k in self.socks.values():
            if k.type == 2 and k.lport == port:
                k.dgrams.append((bytes(data), src))
                return True
        return False


def attach(session):
    """replace the board's CC3120 by this model (setup= hook of rig.Session, or after boot)"""
    b = session.board
    old = b.wlan
    b.wlan = b.rspi1.attach(Cc3120Net(b))
    b.pin_hooks = [b.wlan.poll if getattr(h, '__self__', None) is old else h for h in b.pin_hooks]
    return b.wlan
