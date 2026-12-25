#!/usr/bin/env python3
"""Emulation tests of the WLAN module (main/diag/m_wlan*.c): CC3120 SimpleLink host driver, `wlan ...` console
commands, firmware test group m_wlan.

    scripts/dk.sh test python3 emu/diag/test_m_wlan.py [test ...]

The image runs in the Unicorn harness (rig.py) against models/cc3120_net.py, a port of the socket / WLAN part
of the QEMU device (qemu-machine/src/cc3120.c) with the network simulated inside the harness. Every test also
checks Session.problems() and that the model saw no protocol error (Cc3120Net.errors).
The passphrases below are test fixtures of the simulated access point, not real ones."""
import hashlib, json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "models"))
import rig, testlib
from rig import Session, ROOT
from svcemu import SDCard
import cc3120_net

OUT = os.path.join(ROOT, "out")
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
def ok(cond, what, bad):
    if not cond: bad.append(what)

FIX_PASS = "emu-fixture-pass-1"
PROFILE = ("# test profile\r\nssid=QEMU-AP\r\npass=%s\r\n" % FIX_PASS).encode()


def session(files=None, card="fat", **kw):
    if files is not None: card = SDCard(testlib.mk_sd(files, size_mb=64))
    s = Session(flags=3, card=card, setup=lambda ses: cc3120_net.attach(ses), **kw)
    s.w = s.board.wlan
    return s


def finish(s, bad, off=True):
    """common end-of-test conditions"""
    g = s.board.gpio
    if off:
        t = s.cmd("wlan off"); ok("wlan: off" in t, "wlan off: %r" % t[-200:], bad)
        for p, n in (((2, 0), "WI_PWS"), ((2, 1), "WI_NHIB"), ((2, 4), "WI_NRESET")):
            ok(g.driven(*p) in (None, 0), "%s left %s" % (n, g.driven(*p)), bad)
    ok(not s.w.errors, "protocol errors: %s" % s.w.errors[:4], bad)
    bad += s.problems()
    return bad


def lines(t):
    return [l.strip() for l in t.replace("\r", "").split("\n") if "wlan:" in l]


def split_cmd(s, line, token, insns=2_000_000_000):
    """type a line, run until `token` shows up, return (text so far, finish()) -- to act in the middle of a command"""
    s.h.write(line.encode() + b"\r")
    head = s._until(token, insns, 2000)
    def rest():
        t = s._until("=DONE", insns, 2000); s._until("diag> ", 20_000_000, 2000)
        s.out += head + t
        return head + t
    return head, rest


@test
def t_onoff():
    """wlan on / status / off: role, versions, MAC; module absent; the old `wlan` test is refused while the driver is on"""
    s = session(); bad = []; w = s.w
    t = s.cmd("wlan status"); ok("wlan: off" in t, "status before on: %r" % t, bad)
    t = s.cmd("wlan on")
    ok("wlan: on, role STA" in t and "fw 2.0.0.0" in t and "phy 2.2.0.7" in t and "nwp 3.17.0.4" in t and "mac 00:90:c7:70:05:01" in t, "wlan on: %r" % t, bad)
    ok(w.running and w.booted, "module not running", bad)
    t = s.cmd("wlan on"); ok("already on" in t, "second on: %r" % t, bad)
    t = s.cmd("wlan status"); ok("role STA" in t and "link down" in t, "status: %r" % t, bad)
    r = s.run_test("wlan"); ok(r[0] == "SKIP" and "wlan off" in r[1], "old wlan test while on: %s" % (r,), bad)
    ok(w.running, "old wlan test powered the module down", bad)
    t = s.cmd("wlan off"); ok("wlan: off" in t and not w.running, "off: %r" % t, bad)
    ok((0x8473, struct.pack("<HH", 100, 0)) in w.cmdlog, "no sl_Stop before power-down: %s" % [hex(c[0]) for c in w.cmdlog], bad)
    r = s.run_test("wlan"); ok(r[0] == "PASS", "old wlan test after off: %s" % (r,), bad)
    t = s.cmd("wlan bogus"); ok("usage" in t, "usage text: %r" % t, bad)
    t = s.cmd("wlan scan"); ok("FAILED" in t and "wlan on" in t, "scan while off: %r" % t, bad)
    w.present = False
    t = s.cmd("wlan on"); ok("FAILED" in t and "no WI_IRQ" in t, "absent: %r" % t, bad)
    t = s.cmd("wlan status"); ok("wlan: off" in t, "status after failed on: %r" % t, bad)
    w.present = True
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_scan():
    """wlan scan: list with channel / RSSI / security; EAGAIN while the NWP scans; nothing in range"""
    s = session(); bad = []; w = s.w
    w.extra_ssids = "Guest Net,Cafe"
    s.cmd("wlan on")
    t = s.cmd("wlan scan"); L = lines(t)
    ok("scan: 3 networks" in t, "count: %r" % t, bad)
    ok(any("'QEMU-AP'" in l and "ch 6" in l and "-45 dBm" in l and "WPA2" in l and "02:70:05:" in l for l in L), "QEMU-AP row: %s" % L, bad)
    ok(any("'Guest Net'" in l and "-57 dBm" in l and "WPA2" in l for l in L) and any("'Cafe'" in l and "open" in l for l in L), "extra rows: %s" % L, bad)
    ok(w.scan_policy == (0, 0) or (w.scan_policy and w.scan_policy[0] == 0), "scan policy left on: %s" % (w.scan_policy,), bad)
    w.scan_eagain = 3
    t = s.cmd("wlan scan"); ok("scan: 3 networks" in t, "after EAGAIN: %r" % t, bad)
    w.ap_present = False; w.extra_ssids = ""
    t = s.cmd("wlan scan"); ok("scan: 0 networks" in t, "empty: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad, rows=L)


@test
def t_connect():
    """station mode from \\OPEN705\\WLAN.TXT: WPA2 connect, DHCP read-back, masking, wrong passphrase, no network, link loss"""
    s = session(files={"OPEN705/WLAN.TXT": PROFILE}); bad = []; w = s.w
    w.passphrase = FIX_PASS
    s.cmd("wlan on")
    t = s.cmd("wlan profile"); ok("ssid 'QEMU-AP'" in t and "********" in t, "profile: %r" % t, bad)
    t = s.cmd("wlan connect")
    ok("connected to 'QEMU-AP'" in t and "ip 192.168.1.70" in t and "gw 192.168.1.1" in t and "dns 192.168.1.1" in t and "mask 255.255.255.0" in t, "connect: %r" % t, bad)
    ok(w.connected and w.ip_acquired, "model not connected", bad)
    c = [x for x in w.cmdlog if x[0] == 0x8C80]
    ok(len(c) == 1 and c[0][1][:2] == bytes((2, 7)) and c[0][1][8] == len(FIX_PASS) and c[0][1][9:16] == b"QEMU-AP" and c[0][1][16:16 + len(FIX_PASS)] == FIX_PASS.encode(), "connect command: %s" % [x[1].hex() for x in c], bad)
    t = s.cmd("wlan ip"); ok("ip 192.168.1.70" in t and "dhcp" in t, "ip: %r" % t, bad)
    t = s.cmd("wlan status"); ok("link up 'QEMU-AP'" in t and "192.168.1.70" in t, "status: %r" % t, bad)
    t = s.cmd("wlan disconnect"); ok("disconnected" in t and not w.connected, "disconnect: %r" % t, bad)
    t = s.cmd("wlan ip"); ok("no address" in t, "ip after disconnect: %r" % t, bad)
    # wrong passphrase: the AP ends the handshake, the NWP reports a disconnect with reason 15
    w.passphrase = "another-fixture"
    t = s.cmd("wlan connect"); ok("FAILED" in t and "reason 15" in t and not w.connected, "wrong key: %r" % t, bad)
    # SSID + passphrase on the command line
    t = s.cmd("wlan connect QEMU-AP another-fixture"); ok("connected to 'QEMU-AP'" in t, "command-line credentials: %r" % t, bad)
    # the access point disappears
    w.ap_present = False; s.run_for(0.3)
    t = s.cmd("wlan status"); ok("link down" in t and "reason 0" in t, "after AP loss: %r" % t, bad)
    t = s.cmd("wlan connect"); ok("FAILED" in t and "not in range" in t, "no network: %r" % t, bad)
    w.ap_present = True
    # nothing secret anywhere: console, RAM log, files on the card
    s.cmd("wlan off"); s.run_for(0.5)
    hay = s.out + s.ram_log() + (testlib.sd_read(s.card.img, "DIAG/LOG.TXT") or b"").decode(errors="replace") + (testlib.sd_read(s.card.img, "DIAG/REPORT.TXT") or b"").decode(errors="replace")
    ok(FIX_PASS not in hay, "passphrase from the profile file in the output", bad)
    ok(hay.count("another-fixture") == 1, "command-line passphrase shown beyond the echo of the typed line (%d)" % hay.count("another-fixture"), bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_profile():
    """profile file: missing, no card, open network, bad lines"""
    s = session(); bad = []; w = s.w
    s.cmd("wlan on")
    t = s.cmd("wlan connect"); ok("FAILED" in t and "WLAN.TXT" in t, "no file: %r" % t, bad)
    t = s.cmd("wlan profile"); ok("WLAN.TXT" in t and "not found" in t, "profile without file: %r" % t, bad)
    finish(s, bad)
    s = session(files={"OPEN705/WLAN.TXT": b"junk line\nssid = QEMU-AP \nsecurity=open\n"}); w = s.w
    w.security = "open"
    s.cmd("wlan on")
    t = s.cmd("wlan connect"); ok("connected to 'QEMU-AP'" in t and "open" in t, "open network: %r" % t, bad)
    c = [x for x in w.cmdlog if x[0] == 0x8C80]
    ok(c and c[0][1][0] == 0 and c[0][1][8] == 0, "open connect command %s" % [x[1].hex() for x in c], bad)
    finish(s, bad)
    s = session(card=None)
    s.cmd("wlan on")
    t = s.cmd("wlan connect"); ok("FAILED" in t and "no card" in t, "no card: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_ap():
    """access-point role: configuration, restart, address read-back, a station joins and leaves, back to station role"""
    s = session(); bad = []; w = s.w
    s.cmd("wlan on")
    t = s.cmd("wlan ap on O705-TEST ap-fixture-key 6")
    ok("access point 'O705-TEST' up" in t and "channel 6" in t and "WPA2" in t and "ip 192.168.59.1" in t and "ap-fixture-key" not in t.split("\n", 1)[1], "ap on: %r" % t, bad)
    info = w.ap_info()
    ok(w.ap_up and "role=2 up=1 ssid=O705-TEST sec=2 ch=6 key=ap-fixture-key" in info, "ap-info: %s" % info, bad)
    t = s.cmd("wlan status"); ok("role AP" in t and "'O705-TEST'" in t and "0 stations" in t, "status: %r" % t, bad)
    w.ap_client_set("02:00:00:70:05:0a"); s.run_for(1.2)
    t = s.cmd("wlan status"); ok("1 station" in t and "02:00:00:70:05:0a" in t and "192.168.59.10" in t, "station joined: %r" % t, bad)
    w.ap_client_set(""); s.run_for(0.3)
    t = s.cmd("wlan status"); ok("0 stations" in t, "station left: %r" % t, bad)
    t = s.cmd("wlan connect x y"); ok("FAILED" in t and "station role" in t, "connect in AP role: %r" % t, bad)
    t = s.cmd("wlan ap off"); ok("station role" in t and w.role == 0 and not w.ap_up, "ap off: %r %s" % (t, w.ap_info()), bad)
    t = s.cmd("wlan status"); ok("role STA" in t, "status after ap off: %r" % t, bad)
    t = s.cmd("wlan ap on OPEN-AP"); ok("access point 'OPEN-AP' up" in t and "open" in t and w.ap_sec == 0, "open AP: %r" % t, bad)
    t = s.cmd("wlan ap on X short"); ok("FAILED" in t and "8" in t, "short passphrase: %r" % t, bad)
    s.cmd("wlan ap off")
    return dict(passed=not finish(s, bad), bad=bad, info=info)


def up(s, files=None):
    s.w.passphrase = ""
    s.cmd("wlan on")
    t = s.cmd("wlan connect QEMU-AP x")
    assert "connected to" in t, t


@test
def t_tcp():
    """TCP client (connect / send / receive / close), refused connection, server (listen / accept)"""
    s = session(); bad = []; w = s.w
    w.tcp_servers[("192.168.1.1", 7)] = lambda c, d: c.send(b"echo:" + d)
    up(s)
    t = s.cmd("wlan tcp 192.168.1.1 7 hello there")
    ok("connected" in t and "sent 13 bytes" in t and "received 18 bytes: echo:hello there\\r\\n" in t and "closed" in t, "tcp: %r" % t, bad)
    ok(w.conns and w.conns[0].guest_closed and bytes(w.conns[0].from_guest) == b"hello there\r\n", "server side: %r" % (w.conns and bytes(w.conns[0].from_guest)), bad)
    ok(not w.socks, "sockets left open in the NWP: %s" % list(w.socks), bad)
    t = s.cmd("wlan tcp 192.168.1.1 81 x"); ok("FAILED" in t and "-111" in t and not w.socks, "refused: %r" % t, bad)
    t = s.cmd("wlan tcp 192.168.1.1 notaport x"); ok("usage" in t, "bad port: %r" % t, bad)
    # server: the peer closes after its line
    head, rest = split_cmd(s, "wlan listen 5000", "listening on tcp port 5000")
    c = w.net_connect(5000, ("192.168.1.50", 40123)); ok(c is not None, "nothing listens on 5000", bad)
    if c: c.send(b"ping from the lan\r\n")
    t = rest()
    ok("accepted 192.168.1.50:40123" in t and "received 19 bytes: ping from the lan" in t, "listen: %r" % t, bad)
    ok(c and c.take() == b"ping from the lan\r\n" and c.guest_closed, "echo to the client: %r" % (c and bytes(c.from_guest)), bad)
    ok(not w.socks, "sockets left after listen: %s" % list(w.socks), bad)
    # nobody connects: bounded, socket closed again
    t = s.cmd("wlan listen 5001 1"); ok("no connection" in t and not w.socks, "listen timeout: %r" % t, bad)
    # without a link
    s.cmd("wlan disconnect")
    t = s.cmd("wlan tcp 192.168.1.1 7 x"); ok("FAILED" in t and "no address" in t, "tcp without link: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_udp():
    """UDP: sendto + recvfrom, no answer, datagram to a bound port"""
    s = session(); bad = []; w = s.w
    w.udp_servers[("192.168.1.1", 9000)] = lambda d, src: b"ack " + d
    up(s)
    t = s.cmd("wlan udp 192.168.1.1 9000 hi")
    ok("sent 2 bytes" in t and "received 6 bytes from 192.168.1.1:9000: ack hi" in t, "udp: %r" % t, bad)
    ok(w.udp_sent == [(("192.168.1.1", 9000), b"hi")], "datagram: %s" % w.udp_sent, bad)
    t = s.cmd("wlan udp 192.168.1.9 9 x"); ok("no answer" in t and not w.socks, "udp no answer: %r" % t, bad)
    head, rest = split_cmd(s, "wlan udplisten 7000", "waiting on udp port 7000")
    ok(w.udp_inject(7000, b"cq cq", ("192.168.1.77", 1234)), "no socket bound to 7000", bad)
    t = rest(); ok("received 5 bytes from 192.168.1.77:1234: cq cq" in t and not w.socks, "udplisten: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_dns():
    """DNS lookup: known name, unknown name, dotted quad needs no lookup"""
    s = session(); bad = []; w = s.w
    w.hosts["files.example"] = "192.168.1.20"
    up(s)
    t = s.cmd("wlan dns files.example"); ok("files.example = 192.168.1.20" in t, "dns: %r" % t, bad)
    t = s.cmd("wlan dns nowhere.example"); ok("FAILED" in t and "-161" in t, "dns fail: %r" % t, bad)
    n = len([c for c in w.cmdlog if c[0] == 0x9C20])
    t = s.cmd("wlan dns 10.1.2.3"); ok("= 10.1.2.3" in t and len([c for c in w.cmdlog if c[0] == 0x9C20]) == n, "literal: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


def http_server(body, status="200 OK", length=True, cut=None, chunk=700, extra=b""):
    reqs = []
    def h(c, d):
        c.req = getattr(c, "req", b"") + d
        if b"\r\n\r\n" not in c.req or getattr(c, "done", False): return
        c.done = True; reqs.append(c.req)
        hd = ("HTTP/1.0 %s\r\nServer: harness\r\n" % status).encode() + extra
        if length: hd += b"Content-Length: %d\r\n" % len(body)
        c.send(hd + b"\r\n" + (body if cut is None else body[:cut]))
        c.close()
    h.reqs = reqs
    return h


@test
def t_http():
    """HTTP GET of a file to the SD card: content, SHA-256, name lookup, error status, short body, no Content-Length"""
    s = session(); bad = []; w = s.w
    body = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(20000))
    w.hosts["files.example"] = "192.168.1.20"
    srv = w.tcp_servers[("192.168.1.20", 80)] = http_server(body)
    w.tcp_servers[("192.168.1.20", 8080)] = http_server(body, length=False)
    w.tcp_servers[("192.168.1.21", 80)] = http_server(b"gone", status="404 Not Found")
    w.tcp_servers[("192.168.1.22", 80)] = http_server(body, cut=5000)
    up(s)
    t = s.cmd("wlan http http://files.example/fw/test.bin /OPEN705/DL.BIN", insns=8_000_000_000)
    sha = hashlib.sha256(body).hexdigest()
    ok("status 200" in t and "saved 20000 bytes to /OPEN705/DL.BIN" in t and sha in t, "http: %r" % t, bad)
    got = testlib.sd_read(s.card.img, "OPEN705/DL.BIN")
    ok(got == body, "file content differs (%s bytes)" % (len(got) if got is not None else None), bad)
    ok(srv.reqs and srv.reqs[0].startswith(b"GET /fw/test.bin HTTP/1.0\r\n") and b"\r\nHost: files.example\r\n" in srv.reqs[0], "request: %r" % srv.reqs, bad)
    t = s.cmd("wlan http http://192.168.1.20:8080/x /OPEN705/NOLEN.BIN", insns=8_000_000_000)
    ok("saved 20000 bytes" in t and sha in t and testlib.sd_read(s.card.img, "OPEN705/NOLEN.BIN") == body, "no Content-Length: %r" % t, bad)
    t = s.cmd("wlan http http://192.168.1.21/x /OPEN705/E404.BIN")
    ok("FAILED" in t and "404" in t and testlib.sd_read(s.card.img, "OPEN705/E404.BIN") is None, "404: %r" % t, bad)
    t = s.cmd("wlan http http://192.168.1.22/x /OPEN705/SHORT.BIN", insns=8_000_000_000)
    ok("FAILED" in t and "5000 of 20000" in t and testlib.sd_read(s.card.img, "OPEN705/SHORT.BIN") is None, "short body: %r" % t, bad)
    t = s.cmd("wlan http https://files.example/x /X.BIN"); ok("FAILED" in t and "http://" in t, "https: %r" % t, bad)
    t = s.cmd("wlan http http://192.168.1.99/x /X.BIN"); ok("FAILED" in t and "-111" in t, "refused: %r" % t, bad)
    ok(not w.socks, "sockets left: %s" % list(w.socks), bad)
    s.cmd("wlan off"); s.run_for(0.5)
    ok(testlib.sd_fsck(s.card.img)[0] == 0, "fsck %s" % (testlib.sd_fsck(s.card.img),), bad)
    return dict(passed=not finish(s, bad), bad=bad)


def usb_flush(s):
    """drop what commands typed on the network console left in the USB console's receive buffer"""
    s.run_for(0.2)
    while s.h.poll_in(): pass
    del s.h.rxbuf[:]


def net_read(s, c, token, seconds=6.0):
    """run until the network client has received `token`"""
    buf = bytearray(); t_end = s.m.t() + seconds
    def cond():
        while s.h.poll_in(): pass
        buf.extend(c.take())
        return token in buf or s.m.t() >= t_end
    s.m.run(until=cond, chunk=2000, max_seconds=600)
    return bytes(buf)


@test
def t_console():
    """TCP console: banner, a command typed over the network, output on both consoles, refused commands, reconnect, key"""
    s = session(); bad = []; w = s.w
    up(s)
    t = s.cmd("wlan console on 2323"); ok("FAILED" in t and "open" in t and not w.socks, "console without a key and without `open`: %r" % t, bad)
    t = s.cmd("wlan console on 2323 open"); ok("console service on tcp port 2323" in t and "no key" in t, "console on: %r" % t, bad)
    c = w.net_connect(2323); ok(c is not None, "nothing listens on 2323", bad)
    if c is None: return dict(passed=False, bad=bad)
    b = net_read(s, c, b"diag> "); ok(b"open705" in b and b.endswith(b"diag> "), "banner: %r" % b, bad)
    del s.h.rxbuf[:]
    c.send(b"\xff\xfd\x03ver\r\n")                              # a telnet option request in front: ignored
    b = net_read(s, c, b"=DONE"); b += net_read(s, c, b"diag> ")
    ok(b"open705 diagnostics" in b and b"built" in b and b"=DONE" in b and b.endswith(b"diag> "), "ver over tcp: %r" % b, bad)
    while s.h.poll_in(): pass
    ok(b"open705 diagnostics" in bytes(s.h.rxbuf), "the USB console did not see the output", bad)
    c.send(b"run pwrkey\r\n")
    b = net_read(s, c, b"=DONE", 20); ok(b"pwrkey" in b and b"PASS" in b, "test over tcp: %r" % b, bad)
    for line in (b"tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR", b"subflash diag REPLACE-SUB-FIRMWARE", b"run tx", b"run txcarrier", b"wlan off", b"reboot",
                 b"run wlap", b"run m_wlan", b"run wlan", b"run radio", b"run", b"watch adc", b"logv on", b"wlan console off", b"some-new-command x", b"runtx"):
        net_read(s, c, b"diag> ", 0.3)
        c.send(line + b"\r\n"); b = net_read(s, c, b"diag> ")
        ok(b"refused" in b and b"network console" in b, "%r not refused: %r" % (line, b), bad)
    ok(s.u32("tx_armed") == 0, "tx armed over the network", bad)
    usb_flush(s); c.take()
    t = s.cmd("wlan status"); ok("console on port 2323, client 192.168.1.50" in t, "status: %r" % t, bad)
    # output of a command typed on USB also reaches the network client
    s.cmd("ver"); b = net_read(s, c, b"=DONE"); ok(b"open705 diagnostics" in b, "USB command output not on tcp: %r" % b, bad)
    # the client goes away; the next one is served
    c.close(); s.run_for(0.5)
    t = s.cmd("wlan status"); ok("console on port 2323, no client" in t, "status after close: %r" % t, bad)
    c2 = w.net_connect(2323, ("192.168.1.51", 40001)); ok(c2 is not None, "no listener after the first client left", bad)
    if c2:
        b = net_read(s, c2, b"diag> "); ok(b.endswith(b"diag> "), "second client banner: %r" % b, bad)
        c2.send(b"list\n"); b = net_read(s, c2, b"=DONE", 20); ok(b"[01] " in b and b"UNKNOWN - not tested" in b, "long output: %r" % b[-200:], bad)
    usb_flush(s)
    t = s.cmd("wlan console off"); ok("console service off" in t, "console off: %r" % t, bad)
    s.run_for(0.3)
    ok(w.net_connect(2323) is None and (c2 is None or c2.guest_closed), "service still reachable after off", bad)
    ok(not w.socks, "sockets left: %s" % list(w.socks), bad)
    finish(s, bad)
    # with a key in the profile file: wrong key -> closed, right key -> console
    s = session(files={"OPEN705/WLAN.TXT": b"ssid=QEMU-AP\nsecurity=open\nconsole_key=fixture-console-key\n"}); w = s.w
    w.security = "open"
    s.cmd("wlan on"); s.cmd("wlan connect")
    t = s.cmd("wlan console on"); ok("port 2323" in t and "key required" in t and "fixture-console-key" not in t, "console on with key: %r" % t, bad)
    c = w.net_connect(2323); b = net_read(s, c, b"key: "); ok(b.endswith(b"key: ") and b"diag>" not in b, "key prompt: %r" % b, bad)
    c.send(b"guess\r\n"); b = net_read(s, c, b"denied", 2); s.run_for(0.3)
    ok(b"denied" in b and c.guest_closed, "wrong key: %r closed %s" % (b, c.guest_closed), bad)
    ok(w.net_connect(2323) is not None, "listener gone after a wrong key", bad)
    s.run_for(1.0); ok(len([k for k in w.socks.values() if k.conn]) == 0, "a client was accepted inside the 3 s lock after a wrong key", bad)
    s.run_for(2.5); c = [x for x in w.conns if not x.guest_closed][-1]; net_read(s, c, b"key: ")
    c.send(b"fixture-console-key-and-more\r\n"); b = net_read(s, c, b"denied", 2); ok(b"denied" in b, "key with a tail accepted: %r" % b, bad)
    s.run_for(3.5); c = w.net_connect(2323); net_read(s, c, b"key: ")
    s.run_for(10.5); ok(c.guest_closed, "no time limit for the key", bad)
    c = w.net_connect(2323); net_read(s, c, b"key: ")
    c.send(b"fixture-console-key\r\n"); b = net_read(s, c, b"diag> "); ok(b.endswith(b"diag> "), "right key: %r" % b, bad)
    c.send(b"ver\r\n"); b = net_read(s, c, b"=DONE"); ok(b"open705 diagnostics" in b, "ver after key: %r" % b, bad)
    # one line at a time: lines sent while a command runs are answered "busy", nothing is spliced
    net_read(s, c, b"diag> ", 0.5)
    c.send(b"run ram\r\nrun \r\ntxreq\r\nver\r\n"); b = net_read(s, c, b"=DONE", 60) + net_read(s, c, b"diag> ", 1)
    ok(b"busy" in b and b"refused" in b and b"ram" in b and b"txreq " not in b.replace(b"run \r\ntxreq", b""), "lines during a command: %r" % b[-400:], bad)
    ok("fixture-console-key" not in s.out + s.ram_log(), "console key in the output", bad)
    usb_flush(s)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_robust():
    """transport variants of a real NWP, flow control, loss of the module, abort from the console"""
    s = session(); bad = []; w = s.w
    w.tcp_servers[("192.168.1.1", 7)] = lambda c, d: c.send(d)
    w.sync_seq = True; w.sync_noise = b"\xff\x00\xba\xdc"; w.double_sync = True; w.close_event = False
    up(s)
    t = s.cmd("wlan tcp 192.168.1.1 7 abc"); ok("received 5 bytes: abc" in t, "sync variants: %r" % t, bad)
    w.sync_seq = False; w.sync_noise = b""; w.double_sync = False; w.close_event = True
    # 20261224 (radio: -30003 after the first lookup, then no command answered): the sync word 1..3 bytes off a word boundary - the
    # rest of the message's last word must be clocked out (TI _SlDrvRxHdrRead *pAlignSize); two exchanges each, so a tail left
    # behind would break the second one
    for k in (1, 2, 3):
        w.sync_noise = b"\xff" * k
        for i in (1, 2):
            t = s.cmd("wlan tcp 192.168.1.1 7 abc"); ok("received 5 bytes: abc" in t, "sync %d byte(s) off a word, exchange %d: %r" % (k, i, t), bad)
    w.sync_noise = b""
    # 20261225 (radio, fw v05 log): the sync word with its sequence number many times before the header
    w.sync_seq = True; w.sync_repeat = 12
    for i in (1, 2):
        t = s.cmd("wlan tcp 192.168.1.1 7 abc"); ok("received 5 bytes: abc" in t, "sync word 12 times, exchange %d: %r" % (i, t), bad)
    w.sync_seq = False; w.sync_repeat = 0
    # bits 4..7 of the socket byte set by the NWP: the socket is bits 0..3 (TI BSD_SOCKET_ID_MASK)
    w.sd_hi = 0x10
    for i in (1, 2):
        t = s.cmd("wlan tcp 192.168.1.1 7 abc"); ok("received 5 bytes: abc" in t, "socket byte with bits 4..7 set, exchange %d: %r" % (i, t), bad)
    w.sd_hi = 0
    # TxPoolCnt at the limit: the send must not go out; it is refused after the wait
    w.txpool = 1
    s.cmd("wlan status")
    n = len([c for c in w.cmdlog if c[0] == 0x940C])
    t = s.cmd("wlan ip"); t = s.cmd("wlan tcp 192.168.1.1 7 abc")
    ok("FAILED" in t and "transmit pool" in t and len([c for c in w.cmdlog if c[0] == 0x940C]) == n, "flow control: %r" % t, bad)
    w.txpool = 12
    t = s.cmd("wlan ip"); t = s.cmd("wlan tcp 192.168.1.1 7 abc"); ok("received 5 bytes" in t, "after the pool recovered: %r" % t, bad)
    # Ctrl-C ends a wait
    w.ap_present = False; s.run_for(0.2)
    head, rest = split_cmd(s, "wlan connect QEMU-AP x", "connecting to")
    s.run_for(0.5); s.h.write(b"\x03"); t = rest()
    ok("FAILED" in t and "aborted" in t, "abort: %r" % t, bad)
    w.ap_present = True
    # the module stops answering (a response never comes): bounded, reported, driver usable again after off/on
    w.present = False; w.poll()
    t = s.cmd("wlan scan", insns=8_000_000_000); ok("FAILED" in t, "dead module: %r" % t, bad)
    w.present = True
    t = s.cmd("wlan off"); t = s.cmd("wlan on"); ok("wlan: on, role STA" in t, "on after a dead module: %r" % t, bad)
    # the fault path powers the module down behind the driver's back (periph_all_off): noticed, no traffic
    g = s.board.gpio
    s.m.uc.mem_write(0xFCFE3108, struct.pack("<I", 0x00030000))   # PSR2: P2_0, P2_1 low
    s.board.pins_changed() if hasattr(s.board, "pins_changed") else None
    s.run_for(0.2)
    t = s.cmd("wlan status"); ok("wlan: off" in t and "power" in t, "power lost: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_hostile():
    """wrong counts / numbers from the module, unprintable SSID, oversized profile file, failed download keeps the old file"""
    s = session(files={"OPEN705/WLAN.TXT": b"ssid=QEMU-AP\n" + b"# filler\n" * 150 + b"console_key=fixture-console-key\n", "OPEN705/KEEP.BIN": b"old content"}); bad = []; w = s.w
    w.security = "open"
    w.tcp_servers[("192.168.1.1", 7)] = lambda c, d: c.send(d)
    w.tcp_servers[("192.168.1.22", 80)] = http_server(b"x" * 3000, cut=1000)
    w.tcp_servers[("192.168.1.23", 80)] = http_server(b"x", extra=b"Transfer-Encoding: Chunked\r\n", length=False)
    s.cmd("wlan on")
    t = s.cmd("wlan connect"); ok("FAILED" in t and "larger than 1023" in t, "oversized profile: %r" % t, bad)
    t = s.cmd("wlan console on"); ok("FAILED" in t and not w.socks, "console with an unreadable profile: %r" % t, bad)
    w.scan_lie = 36
    t = s.cmd("wlan scan"); ok("scan: 20 networks" in t, "count beyond the request: %r" % t[:200], bad)
    t = s.cmd("ver"); ok("open705 diagnostics" in t, "firmware damaged after the scan", bad)
    w.scan_lie = 0; w.extra_ssids = "bad\x1b[2Jname"
    t = s.cmd("wlan scan"); ok("'bad?[2Jname'" in t and "\x1b" not in t, "unprintable SSID: %r" % t, bad)
    w.extra_ssids = ""
    t = s.cmd("wlan connect QEMU-AP"); ok("connected to" in t, "connect: %r" % t, bad)
    w.recv_lie = True
    t = s.cmd("wlan tcp 192.168.1.1 7 abc"); ok("FAILED" in t and "receive" in t and "closed by the peer" not in t, "length without data: %r" % t, bad)
    w.recv_lie = False
    w.accept_lie = 0                                            # the module names the listening socket as the new one
    head, rest = split_cmd(s, "wlan listen 5000 3", "listening on tcp port 5000")
    w.net_connect(5000); t = rest(); ok("FAILED" in t and "accept" in t, "accept number in use: %r" % t, bad)
    w.accept_lie = None
    t = s.cmd("wlan off"); t = s.cmd("wlan on"); t = s.cmd("wlan connect QEMU-AP")
    t = s.cmd("wlan http http://192.168.1.22/x /OPEN705/KEEP.BIN"); ok("FAILED" in t, "short download: %r" % t, bad)
    ok(testlib.sd_read(s.card.img, "OPEN705/KEEP.BIN") == b"old content" and testlib.sd_read(s.card.img, "OPEN705/KEEP.BIN.PART") is None, "earlier file lost or .PART left", bad)
    t = s.cmd("wlan http http://192.168.1.23/x /OPEN705/C.BIN"); ok("FAILED" in t and "chunked" in t, "Chunked: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


@test
def t_fwtests():
    """firmware test group m_wlan: results with and without a profile; not part of `run all` (flag)"""
    s = session(files={"OPEN705/WLAN.TXT": PROFILE + b"url=http://192.168.1.20/t.bin\r\n"}); bad = []; w = s.w
    w.passphrase = FIX_PASS
    body = bytes(range(256)) * 8
    w.tcp_servers[("192.168.1.20", 80)] = http_server(body)
    t = s.cmd("run m_wlan", insns=20_000_000_000); res = Session.results(t)
    for n in ("wlstart", "wlscan", "wlsta", "wlnet", "wlap"):
        ok(res.get(n, (None,))[0] == "PASS", "%s: %s" % (n, res.get(n)), bad)
    ok("192.168.1.70" in res.get("wlsta", ("", ""))[1], "wlsta text: %s" % (res.get("wlsta"),), bad)
    ok("2048" in res.get("wlnet", ("", ""))[1], "wlnet text: %s" % (res.get("wlnet"),), bad)
    ok(not w.running and w.role == 0, "module left on / in AP role (running %s role %d)" % (w.running, w.role), bad)
    ok(FIX_PASS not in s.out + s.ram_log(), "passphrase in the output", bad)
    t = s.cmd("list"); ok(all(n in t for n in ("wlstart", "wlscan", "wlsta", "wlnet", "wlap")), "tests not listed", bad)
    finish(s, bad, off=False)
    s = session(); w = s.w
    t = s.cmd("run m_wlan", insns=20_000_000_000); res = Session.results(t)
    ok(res.get("wlsta", (None,))[0] == "SKIP" and res.get("wlnet", (None,))[0] == "SKIP", "without a profile: %s %s" % (res.get("wlsta"), res.get("wlnet")), bad)
    ok(res.get("wlstart", (None,))[0] == "PASS", "wlstart: %s" % (res.get("wlstart"),), bad)
    w.present = False
    r = s.run_test("wlstart"); ok(r[0] == "FAIL" and "no WI_IRQ" in r[1], "absent: %s" % (r,), bad)
    w.present = True
    t = s.cmd("run radio"); res2 = Session.results(t)
    ok(res2.get("wlan", (None,))[0] == "PASS" and not w.running, "old wlan test in `run radio`: %s" % (res2.get("wlan"),), bad)
    flags = {nm: fl for nm, fl in fw_flags(s)}
    ok(all(flags.get(nm, 0) & 4 for nm in ("wlstart", "wlscan", "wlsta", "wlnet", "wlap")), "TF_NOAUTO missing: %s" % flags, bad)
    return dict(passed=not finish(s, bad, off=False), bad=bad, res=res)


def fw_flags(s):
    """(name, flags) of every row of the firmware's test table"""
    m = s.m; base = s.syms["tests"]; n = s.u32("n_tests"); out = []
    for i in range(n):
        name_p, grp_p, what_p, fn, limit, flags = struct.unpack_from("<IIIIHB", m.mem(base + 24 * i, 24))
        nm = bytes(m.mem(name_p, 16)).split(b"\0")[0].decode()
        if bytes(m.mem(grp_p, 8)).split(b"\0")[0] == b"m_wlan": out.append((nm, flags))
    return out


def usb_text(s):
    """what the USB console received since its buffer was last emptied"""
    while s.h.poll_in(): pass
    return bytes(s.h.rxbuf).decode(errors="replace")


def wl_profile(s):
    try: return testlib.sd_read(s.card.img, "OPEN705/WLAN.TXT").decode("latin1")
    except Exception as e: return "(no file: %s)" % e


AP_PROFILE = ("ssid=QEMU-AP\r\npass=%s\r\nap_ssid=O705-AP\r\nap_pass=ap-fixture-key\r\nap_channel=6\r\nconsole_key=fixture-console-key\r\n" % FIX_PASS).encode()


@test
def t_mode():
    """wlan mode sta|ap: kept in \\OPEN705\\WLAN.TXT, `wlan on` comes up in that mode (joins the stored network / starts the stored AP), switching restarts the module"""
    s = session(files={"OPEN705/WLAN.TXT": AP_PROFILE}); bad = []; w = s.w
    w.passphrase = FIX_PASS
    t = s.cmd("wlan mode"); ok("mode not set" in t and "sta|ap" in t, "mode before anything is stored: %r" % t, bad)
    t = s.cmd("wlan mode nonsense"); ok("usage" in t, "bad mode: %r" % t, bad)
    # without mode= `wlan on` only starts the driver, as before
    t = s.cmd("wlan on"); ok("wlan: on, role STA" in t and "connected" not in t and not w.connected, "wlan on without mode=: %r" % t, bad)
    s.cmd("wlan off")
    # station mode stored while the driver is off: applied by the next wlan on
    t = s.cmd("wlan mode sta"); ok("mode sta" in t and "stored" in t and "wlan on" in t, "mode sta while off: %r" % t, bad)
    p = wl_profile(s); ok("mode=sta" in p and "ssid=QEMU-AP" in p and "ap_pass=ap-fixture-key" in p and "console_key=fixture-console-key" in p, "profile: %r" % p, bad)
    t = s.cmd("wlan on"); ok("connected to 'QEMU-AP'" in t and "192.168.1." in t and FIX_PASS not in t and w.connected, "wlan on in station mode: %r" % t, bad)
    t = s.cmd("wlan status"); ok("mode sta" in t and "role STA" in t and "link up" in t, "status in station mode: %r" % t, bad)
    # switch to access point while on: role change + restart + the stored AP comes up
    n0 = w.cmdlog.count if False else len(w.cmdlog)
    t = s.cmd("wlan mode ap"); ok("mode ap" in t and "access point 'O705-AP' up" in t and "192.168.59.1" in t and "ap-fixture-key" not in t, "mode ap while on: %r" % t, bad)
    ok(w.role == 2 and w.ap_up and not w.connected, "module after mode ap: %s" % w.ap_info(), bad)
    p = wl_profile(s); ok("mode=ap" in p and p.count("mode=") == 1 and "ssid=QEMU-AP" in p, "profile after mode ap: %r" % p, bad)
    t = s.cmd("wlan status"); ok("mode ap" in t and "role AP" in t and "'O705-AP'" in t, "status in AP mode: %r" % t, bad)
    t = s.cmd("wlan connect"); ok("FAILED" in t and "station role" in t and "wlan mode sta" in t, "connect in AP mode: %r" % t, bad)
    s.cmd("wlan off")
    # the next wlan on is an access point again, without typing anything
    t = s.cmd("wlan on"); ok("access point 'O705-AP' up" in t and "192.168.59.1" in t and w.role == 2 and w.ap_up, "wlan on in AP mode: %r" % t, bad)
    # and back to station: role change + restart + joins the stored network
    t = s.cmd("wlan mode sta"); ok("mode sta" in t and "connected to 'QEMU-AP'" in t and w.role == 0 and w.connected and not w.ap_up, "mode sta while on: %r %s" % (t, w.ap_info()), bad)
    ok("mode=sta" in wl_profile(s) and wl_profile(s).count("mode=") == 1, "profile after mode sta: %r" % wl_profile(s), bad)
    bad = finish(s, bad)
    # a new session (power cycle) with the stored mode
    s.cmd("wlan mode ap")
    s2 = Session(flags=3, card=s.card, setup=lambda ses: cc3120_net.attach(ses)); s2.w = s2.board.wlan
    t = s2.cmd("wlan mode"); ok("mode ap" in t, "mode after a restart: %r" % t, bad)
    t = s2.cmd("wlan on"); ok("access point 'O705-AP' up" in t, "wlan on after a restart: %r" % t, bad)
    bad = finish(s2, bad)
    # AP mode without ap_ssid= in the file: told, the driver stays on in station role
    s3 = session(files={"OPEN705/WLAN.TXT": b"ssid=QEMU-AP\r\nsecurity=open\r\nmode=ap\r\n"})
    t = s3.cmd("wlan on"); ok("wlan: on" in t and "FAILED" in t and "ap_ssid" in t, "mode ap without ap_ssid: %r" % t, bad)
    bad = finish(s3, bad)
    # no card: the mode cannot be stored, and that is said
    s4 = session(card=None)
    t = s4.cmd("wlan mode ap"); ok("not stored" in t and "no card" in t, "mode without a card: %r" % t, bad)
    bad += s4.problems()
    return dict(passed=not bad, bad=bad)


@test
def t_ap_stock():
    """the access point is configured as ICOM's firmware does it: address, DHCP pool, station ageing, TX power, maximum stations (stock 1, configurable)"""
    s = session(files={"OPEN705/WLAN.TXT": AP_PROFILE}); bad = []; w = s.w
    s.cmd("wlan on")
    t = s.cmd("wlan ap on"); ok("access point 'O705-AP' up" in t and "ip 192.168.59.1 mask 255.255.255.0" in t and "1 station at most" in t, "ap on: %r" % t, bad)
    cfg = w.cfg
    ok(cfg.get((0x8432, 8, 4)) == struct.pack("<IIII", 0xC0A83B01, 0xFFFFFF00, 0xC0A83B01, 0xC0A83B01), "AP address block: %s" % cfg.get((0x8432, 8, 4)), bad)
    ok(cfg.get((0x9C0B, 2, 0)) == struct.pack("<III", 4096, 0xC0A83B0A, 0xC0A83B13), "DHCP pool: %s" % cfg.get((0x9C0B, 2, 0)), bad)
    ok(cfg.get((0x8CB5, 0, 0x1A)) == struct.pack("<H", 60), "station ageing (option 0x1A): %s" % cfg.get((0x8CB5, 0, 0x1A)), bad)
    ok(cfg.get((0x8CB5, 0, 0x13)) == b"\x01", "maximum stations (option 0x13): %s" % cfg.get((0x8CB5, 0, 0x13)), bad)
    ok(cfg.get((0x8CB5, 1, 0x0B)) == b"\x00", "AP TX power (general option 0x0B): %s" % cfg.get((0x8CB5, 1, 0x0B)), bad)
    ok(cfg.get((0x8CB5, 0, 6)) == b"\x02" and cfg.get((0x8CB5, 0, 4)) == b"\x00" and cfg.get((0x8CB5, 0, 3)) == b"\x06", "security / hidden / channel", bad)
    info = w.ap_info(); ok("ip=192.168.59.1 dhcp=192.168.59.10-192.168.59.19" in info and "max=1" in info, "ap-info: %s" % info, bad)
    # the order on the wire: everything before the restart that makes it effective
    t = s.cmd("wlan status"); ok("role AP" in t and "192.168.59.1" in t and "at most 1" in t, "status: %r" % t, bad)
    # maximum stations: 1..4, stored, used by the next AP start
    t = s.cmd("wlan ap max 9"); ok("usage" in t or "1..4" in t, "max 9: %r" % t, bad)
    t = s.cmd("wlan ap max 3"); ok("3" in t and "stored" in t, "max 3: %r" % t, bad)
    ok("ap_max_sta=3" in wl_profile(s), "profile: %r" % wl_profile(s), bad)
    s.cmd("wlan ap off")
    t = s.cmd("wlan ap on"); ok("3 stations at most" in t and w.cfg.get((0x8CB5, 0, 0x13)) == b"\x03" and "max=3" in w.ap_info(), "AP with 3 stations: %r %s" % (t, w.ap_info()), bad)
    s.cmd("wlan ap off")
    return dict(passed=not finish(s, bad), bad=bad, info=info)


@test
def t_ap_client():
    """access point with a client: join and lease are seen and logged, status lists it with its address, TCP console and UDP to and from it, it leaves"""
    s = session(files={"OPEN705/WLAN.TXT": AP_PROFILE + b"mode=ap\r\n"}); bad = []; w = s.w
    t = s.cmd("wlan on"); ok("access point 'O705-AP' up" in t, "wlan on: %r" % t, bad)
    t = s.cmd("wlan status"); ok("0 stations" in t, "no station yet: %r" % t, bad)
    del s.h.rxbuf[:]
    s.cmd("logv on"); del s.h.rxbuf[:]                          # log lines live on the console
    w.ap_client_set("02:00:00:70:05:0a"); s.run_for(1.2); usb = usb_text(s)
    ok("station 02:00:00:70:05:0a joined" in usb and "station 02:00:00:70:05:0a has address 192.168.59.10" in usb, "join / lease not reported: %r" % usb[-400:], bad)
    t = s.cmd("wlan status"); ok("1 station" in t and "station 02:00:00:70:05:0a ip 192.168.59.10" in t, "status with the client: %r" % t, bad)
    # the TCP console service, reached from the client
    t = s.cmd("wlan console on 2323"); ok("console service on tcp port 2323" in t, "console on: %r" % t, bad)
    c = w.net_connect(2323, ("192.168.59.10", 40500)); ok(c is not None, "nothing listens on 2323 in AP mode", bad)
    if c is not None:
        b = net_read(s, c, b"key: "); c.send(b"fixture-console-key\r\n")
        b = net_read(s, c, b"diag> "); ok(b.endswith(b"diag> "), "console prompt for the AP client: %r" % b, bad)
        c.send(b"wlan status\r\n"); b = net_read(s, c, b"=DONE")
        ok(b"role AP" in b and b"192.168.59.10" in b, "wlan status over the AP client's console: %r" % b, bad)
        usb_flush(s)
        t = s.cmd("wlan status"); ok("console on port 2323, client 192.168.59.10" in t, "console client in status: %r" % t, bad)
        c.close(); s.run_for(0.5)
    s.cmd("wlan console off")
    # UDP to the client and from it
    got = []
    w.udp_servers[("192.168.59.10", 9000)] = lambda d, src: got.append(d) or b"ack:" + d
    t = s.cmd("wlan udp 192.168.59.10 9000 hello-client"); ok(got == [b"hello-client"] and "ack:hello-client" in t, "udp to the client: %r %s" % (t, got), bad)
    # the client leaves
    del s.h.rxbuf[:]
    w.ap_client_set(""); s.run_for(0.4); usb = usb_text(s)
    ok("station 02:00:00:70:05:0a left" in usb, "leave not reported: %r" % usb[-400:], bad)
    t = s.cmd("wlan status"); ok("0 stations" in t and "192.168.59.10" not in t, "status after the client left: %r" % t, bad)
    return dict(passed=not finish(s, bad), bad=bad)


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    os.makedirs(OUT, exist_ok=True)
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s m_wlan/%-10s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:1500]))
        sys.stdout.flush()
    print("TOTAL m_wlan: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
