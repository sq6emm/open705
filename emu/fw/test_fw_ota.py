#!/usr/bin/env python3
"""Emulation tests of the online update from GitHub Releases (20261224, main/firmware/rtcore/ota.c, the TLS / file-system / date layer of
rtcore/wlan_inc.c, MENU > System > Firmware update in app/menu.c; docs/OTA.md): group `fw`, suite `fw-ota`.

    scripts/dk.sh test python3 emu/fw/test_fw_ota.py [test ...]

Rig: the product image with the CC3120 replaced by emu/diag/models/cc3120_net (station joined to the simulated AP) and a simulated
GitHub (emu/fw/ghfake.py: api.github.com, github.com, release-assets.githubusercontent.com with the TLS identity each presents - the
model checks the radio's CA file, domain name, cipher mask, protocol and date against it). The radio's family comes from the bootloader
image put at 0x20005000 (test_fw_boot.bl_head: E-keyed 0.7 or the J re-key). The packages served are firmware-main packages the real
bootloader accepts (emu/fwmdummy padded to ~100 kB), so the end of `install` runs the REAL bootloader (emu/testlib Machine,
out/open705_bootloader.bin) on the card the radio left: it must install \\recovery.dat and start it. Cases:
  ca_pins      (no emulation) ota_ca.inc = the DER files of main/firmware/rtcore/ca = the SHA-256 fingerprints pinned in tools/ca2inc.py
  list         otacheck=1: one GET /repos/sq6emm/open705/releases?per_page=10 to api.github.com over TLS 1.2 (CA file USERTrust RSA, domain
               api.github.com, certificate store off, the module's date = our UTC, the two CA files written to the module), no token,
               User-Agent / Accept / Accept-Encoding identity; the chunked JSON (1-byte chunks too) parsed: newer / installed / older,
               a pre-release marked, a release without the EU update package marked "no package", never a JA name on an E radio;
               otapick / otavar checks; `ota list`
  ja           a J radio: only the _JA_ packages and the _JA bootloader file; an EU-only release has no package; `ota get <tag> bl` asks
               for OPEN705_<fw>_JA_UPD_WITH_BL07.dat; ALLOW_BL.TXT = the bootloader build id; an old \\recovery.dat kept as \\recovery.sav
  install      the default package (no bootloader): the .sha256 file then the package, both through the 302 to release-assets (ISRG
               root, its own domain), progress in otastat, TX ARM refused while it runs, the main loop never stalled, verified ->
               \\recovery.dat = the package, \\OPEN705\\CMD.TXT = ghfake.cmd_txt (nonce, recovery, boot), no ALLOW_BL.TXT, no OTA.PRT,
               the reset; then the real bootloader on that card installs it and starts it (CMD.DONE, recovery.done, nonce consumed)
  refuse       one session, nothing ever staged or reset: the .sha256 line differs from the API digest; a corrupted byte (SHA-256
               mismatch after the download, the file deleted); 100 bytes short (size); a redirect to another host; the CDN's
               certificate signed by another root (both pinned roots tried, -688); the rate limit (403, X-RateLimit-Remaining 0);
               the variant without a bootloader package; `ota cancel`
  resume       the connection cut at 30 000 bytes, then a stall at 20 000 more: resumed with Range twice (206), verified, staged;
               a CDN that ignores Range: from byte 0 again, verified
  preconds     no UTC -> refused; the WLAN link lost in the middle -> failed, the file deleted; on the pack alone at ~30 % -> refused;
               the radio's family unknown -> nothing offered
  menu         MENU > System > Firmware update by touch: Check, the Release list (the installed one marked), Package (default Update),
               Install -> the confirmation list (Cancel first), Status
Every case also checks: no protocol error seen by the module model, EEPROM writes only to block S's chips, no board-policy violation,
no "accept any certificate" (every TLS connect had a CA file and a domain)."""
import hashlib, json, os, re, struct, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(EMU, "diag")); sys.path.insert(0, os.path.join(EMU, "diag", "models"))
sys.path.insert(0, os.path.join(ROOT, "tools")); sys.path.insert(0, EMU)
import test_fw_boot as tb
import test_fw_wlan as W
import fwrig as F
import testlib
import ghfake as G
import mkfwm

TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
T_UNIX = 1798070866                                 # 2026-12-24 00:07:46 UTC (inside the certificates' validity of the model)


def image_fw():
    """the firmware version of the image under test (the .fwm header: "fw <YYYYMMDDvNN> <id>")"""
    img = open(os.environ.get("FW_FWM") or os.path.join(ROOT, "out", "open705_fw.fwm"), "rb").read()
    m = re.match(rb"fw(?:EEPW)? (\d{8}v\d\d) ", img[16:48])
    return m.group(1).decode() if m else "00000000v00"


def pkg(name, kb=96):
    """a firmware-main package the real bootloader installs and starts (emu/fwmdummy padded): `name` in its version text"""
    b = open(os.path.join(ROOT, "build", "fwm", "dummy.bin"), "rb").read()
    pad = hashlib.sha256(name.encode()).digest() * ((kb * 1024) // 32)
    return mkfwm.pack(b + pad, ("ota " + name)[:31])


def fw_plus(fw, d):
    """a firmware version d days after / before fw (YYYYMMDDvNN, same format)"""
    import datetime
    t = datetime.date(int(fw[:4]), int(fw[4:6]), int(fw[6:8])) + datetime.timedelta(days=d)
    return t.strftime("%Y%m%d") + fw[8:]


def releases(fw):
    newer, older = fw_plus(fw, 1), fw_plus(fw, -2)
    return [G.Release("v1.0", newer, upd=pkg("v1.0 upd"), upd_bl=pkg("v1.0 bl"), upd_ja=pkg("v1.0 ja"), upd_bl_ja=pkg("v1.0 blja"), date="2026-12-25T09:00:00Z"),
            G.Release("nightly", fw_plus(fw, 1).replace("v", "w")[:8] + "v00", upd=pkg("nightly", 40), upd_ja=pkg("nightly ja", 40), pre=True,
                      date="2026-12-24T08:48:08Z", name="open705 nightly 2026-12-24 (4c7ee15a703a)"),
            G.Release("v0.10", fw, upd=pkg("v0.10 upd", 40), upd_ja=pkg("v0.10 ja", 40), date="2026-12-24T10:31:07Z"),
            G.Release("v0.9ja", fw_plus(fw, -1), upd_ja=pkg("v0.9ja", 40), date="2026-12-23T12:00:00Z"),         # (no EU update package)
            G.Release("v0.8", older, upd=pkg("v0.8 upd", 40), upd_bl=pkg("v0.8 bl", 40), upd_ja=pkg("v0.8 ja", 40), upd_bl_ja=pkg("v0.8 blja", 40),
                      date="2026-12-22T07:45:03Z")]


def session(family="EU", rels=None, utc=True, dc=True, an7=870, files=None, gh_setup=None, rx=False):
    """the image booted with the module model + the simulated GitHub, the station joined, the UTC set (TIME_SET manual); rx: the receiver
    rig too (the receiver running, as on the radio: the reset at the end of an install then has a receive path to switch off)"""
    fw = image_fw()
    gh = G.FakeGitHub(rels if rels is not None else releases(fw))
    if gh_setup: gh_setup(gh)
    def model(w):
        w.passphrase = W.FIX_PASS
        gh.attach(w)
    inner = None
    if rx:
        import rxrig
        inner = rxrig.setup_rx()
    def extra(s_):
        if inner: inner(s_)
        W.attach_net(s_, model)
        b = s_.board
        b.adc.an[7] = an7
        b.pins[(7, 8)] = 0 if dc else 1; b.pins[(3, 9)] = 1; b.pins[(5, 9)] = 0
    if rx: extra.__module__ = "dsprig"
    s = tb.session(extra=extra, card=W.card(files or {}), blhead=tb.bl_head(family) if family else None)
    if rx: rxrig.wait_rx(s)
    s.net = s.w = s.board.wlan; s.port = F.Port(s); s.gh = gh; gh.clock = s.m.t; s.fw = fw
    run_t(s, 2.5)
    bad = []
    for k, v in W.profile():
        ok(W.put(s, k, v) == F.OK, "SETTINGS_PUT %s=%s" % (k, v), bad)
    ok(W.run_until(s, lambda: W.state(s) == "UP", 45.0), "WLAN not UP: %s" % W.state(s), bad)
    if utc:
        st = s.port.call(F.TIME_SET, struct.pack("<IHBx", T_UNIX, 0, 2), t=0.01)[0]
        ok(st == F.OK, "TIME_SET %s" % st, bad)
    s.bad0 = bad
    return s


def run_t(s, dt):
    t_end = s.m.t() + dt
    s.m.run(until=lambda: s.m.t() > t_end or s.wdt_reset_at is not None, chunk=20000, max_seconds=100000)


def put(s, k, v): return W.put(s, k, v)
def get(s, k):
    r = W.get(s, k)
    return r.split("=", 1)[1] if r and "=" in r else r


def until(s, cond, limit): return W.run_until(s, cond, limit)


def check_list(s, limit=40.0):
    ok_ = put(s, "otacheck", "1")
    done = until(s, lambda: get(s, "otalist") not in ("busy", None), limit)
    return ok_, done, get(s, "otalist")


def rels_of(s, n):
    out = []
    for i in range(int(n)):
        v = get(s, "otarel%d" % i)
        out.append(v.split(",") if v else None)
    return out


def card(s, p): return testlib.sd_read(s.card.img, p)
def card_ls(s, p="/"): return [x.rsplit("/", 1)[-1] for x in testlib.sd_ls(s.card.img, p)]


def no_insecure(s, bad):
    """every TLS connect of the run carried a CA file and a domain (no 'accept any certificate')"""
    for peer, ca, dom, st in s.net.tls_log:
        ok(ca is not None and dom is not None, "TLS connect to %s without CA (%r) / domain (%r)" % (peer, ca, dom), bad)
        ok(st != -453, "a TLS connect without verification was made (%s)" % (peer,), bad)
    socks = [c for c in s.net.cmdlog if c[0] == 0x9401]
    ok(all(c[1][2] in (0, 6, 17, 100) for c in socks), "socket protocols %s" % [c[1][2] for c in socks], bad)


def common(s, bad):
    ok(not s.m.violations, "violations: %s" % s.m.violations[:4], bad)
    W.eeprom_ok(s, bad)
    ok(not s.net.errors, "module protocol errors: %s" % s.net.errors[:4], bad)
    no_insecure(s, bad)
    us = s.u32("ota_poll_us_max") if "ota_poll_us_max" in s.syms else None
    per = (struct.unpack("<8I", s.m.mem(s.syms["ota_us_st"], 32)), struct.unpack("<8I", s.m.mem(s.syms["ota_us_hst"], 32))) if "ota_us_st" in s.syms else None
    ok(us is not None and us < 20000, "ota_poll() took %s us (per job state %s, per HTTP state %s)" % (us, per and per[0], per and per[1]), bad)


def reqs(s, host=None): return [r for r in s.gh.log if host is None or r["host"] == host]


def install(s, idx, var=None, limit=120.0, expect_reset=True, arm=False):
    """otapick + otavar + otaget=1, run until the reset (or a failure / the limit): the otastat lines seen (arm: s.arm_hook() once,
    while it says downloading)"""
    seen = []
    a = put(s, "otapick", str(idx))
    b = put(s, "otavar", var) if var else F.OK
    c = put(s, "otaget", "1")
    t_end = s.m.t() + limit
    while s.m.t() < t_end and s.wdt_reset_at is None:
        run_t(s, 0.5)
        if s.wdt_reset_at is not None: break
        st = get(s, "otastat") or ""
        if not seen or seen[-1] != st: seen.append(st)
        if arm and "downloading" in st: arm = False; s.arm_hook()
        if st.startswith("failed"): break
    return (a, b, c), seen


# ================================================================ cases
@test
def t_ca_pins():
    bad = []
    src = open(os.path.join(ROOT, "main", "firmware", "rtcore", "ota_ca.inc")).read()
    import ca2inc
    arrays = dict((m.group(1), bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", m.group(2))))
                  for m in re.finditer(r"static const uint8_t (\w+)\[\d+\] = \{(.*?)\};", src, re.S))
    res = {}
    for fn, cname, mod, fp, subj in ca2inc.PINS:
        der = open(os.path.join(G.CA_DIR, fn), "rb").read()
        res[cname] = dict(bytes=len(der), sha256=hashlib.sha256(der).hexdigest())
        ok(hashlib.sha256(der).hexdigest() == fp, "%s: fingerprint %s, pinned %s" % (fn, hashlib.sha256(der).hexdigest(), fp), bad)
        ok(arrays.get(cname) == der, "%s in ota_ca.inc differs from %s" % (cname, fn), bad)
        ok(G.CA_FILES.get(mod) == der, "ghfake's %s differs" % mod, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_list():
    s = session(); bad = list(s.bad0); res = {}
    r0 = put(s, "otacheck", "1")
    ok(r0 == F.OK, "otacheck=1: %s" % r0, bad)
    ok(until(s, lambda: get(s, "otalist") not in ("busy", None, ""), 60.0), "the list did not come: %r / %r" % (get(s, "otalist"), get(s, "otastat")), bad)
    n = get(s, "otalist"); res["otalist"] = n
    ok(n == "5", "otalist %r (want 5 releases)" % n, bad)
    rr = rels_of(s, n if n and n.isdigit() else 0); res["rels"] = rr
    fw = s.fw
    want = [["v1.0", fw_plus(fw, 1), "2026-12-25", "NB"], ["nightly", None, "2026-12-24", "NP"], ["v0.10", fw, "2026-12-24", "I"],
            ["v0.9ja", "-", "2026-12-23", "X"], ["v0.8", fw_plus(fw, -2), "2026-12-22", "OB"]]
    for i, w in enumerate(want):
        x = rr[i] if i < len(rr) else None
        ok(x is not None and x[0] == w[0] and (w[1] is None or x[1] == w[1]) and x[2] == w[2] and x[3] == w[3],
           "otarel%d %r, want %r" % (i, x, w), bad)
    if len(rr) == 5 and rr[0]:
        ok(int(rr[0][4]) == len(s.gh.releases[0].files["OPEN705_%s_UPD.dat" % fw_plus(fw, 1)]) and rr[0][6] == "0.7", "v1.0 sizes %r" % rr[0], bad)
    # the request
    rq = reqs(s, "api.github.com")
    ok(len(rq) == 1 and rq[0]["path"] == "/repos/sq6emm/open705/releases?per_page=10" and rq[0]["method"] == "GET" and rq[0]["ver"] == "HTTP/1.1",
       "API requests %s" % [(r["method"], r["path"]) for r in rq], bad)
    if rq:
        h = rq[0]["headers"]; res["headers"] = h
        ok(h.get("host") == "api.github.com" and h.get("user-agent") == "open705/%s" % fw and h.get("accept") == "application/vnd.github+json"
           and h.get("accept-encoding") == "identity" and "authorization" not in h and h.get("connection", "").lower() == "close", "headers %s" % h, bad)
    tl = s.net.tls_log; res["tls"] = tl
    ok(tl and tl[0][0] == (G.IPS["api.github.com"], 443) and tl[0][1] == b"/cert/open705/usertrust_rsa.der" and tl[0][2] == b"api.github.com" and tl[0][3] == 0,
       "TLS %s" % tl[:2], bad)
    opts = [c[1] for c in s.net.cmdlog if c[0] == 0x9408]
    names = sorted(set(o[2] for o in opts))
    ok(names == [25, 26, 32, 38, 42], "secure socket options %s" % names, bad)
    meth = [o[4] for o in opts if o[2] == 25]; mask = [struct.unpack_from("<I", o, 4)[0] for o in opts if o[2] == 26]
    ok(meth == [3] and mask == [(1 << 16) | (1 << 17) | (1 << 8) | (1 << 12) | (1 << 13)], "method %s mask %s" % (meth, [hex(m) for m in mask]), bad)
    ok(s.net.fs.get("/cert/open705/usertrust_rsa.der") == G.USERTRUST and s.net.fs.get("/cert/open705/isrg_root_x1.der") == G.ISRG_X1,
       "module files %s" % {k: len(v) for k, v in s.net.fs.items()}, bad)
    ok(s.net.date is not None and s.net.date[5] == 2026 and s.net.date[4] == 12 and s.net.date[3] == 24, "module date %s" % (s.net.date,), bad)
    # picks and variants
    ok(put(s, "otapick", "9") == F.ERANGE and put(s, "otapick", "x") == F.ERANGE, "otapick out of range accepted", bad)
    ok(put(s, "otapick", "2") == F.OK and get(s, "otavar") == "upd" and put(s, "otavar", "bl") == F.EDENIED, "v0.10 has no bootloader package: otavar=bl", bad)
    ok(put(s, "otapick", "0") == F.OK and put(s, "otavar", "bl") == F.OK and get(s, "otavar") == "bl", "v1.0 otavar=bl", bad)
    ok(put(s, "otapick", "4") == F.OK and get(s, "otavar") == "upd", "a new pick resets the variant: %r" % get(s, "otavar"), bad)
    ok(put(s, "otalist", "3") == F.EDENIED and put(s, "otastat", "x") == F.EDENIED and put(s, "otavar", "x") == F.ERANGE, "read-only keys", bad)
    ok(put(s, "otapick", "3") == F.OK and put(s, "otaget", "1") == F.EDENIED and "no update package" in (get(s, "otastat") or ""),
       "v0.9ja (no EU package): %r" % get(s, "otastat"), bad)
    t = W.con(s, "ota list"); res["console"] = t[-900:]
    ok("5 releases for family EU" in t and re.search(r"v0\.10\s+%s 2026-12-24 installed" % fw, t) and "no package for this radio" in t and "pre-release" in t,
       "ota list %r" % t[-900:], bad)
    ok(not any("_JA" in r["path"] for r in s.gh.log), "a JA file asked for on an E radio", bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_install():
    s = session(rx=True); bad = list(s.bad0); res = {}
    ok(check_list(s)[2] == "5", "list %r" % get(s, "otalist"), bad)
    def arm_try():                          # the transmitter while the download runs: TX_ARM refused because of the update
        st, d, _ = s.port.call(F.TX_ARM, struct.pack("<IIBBBB", 14000000, 14350000, 10, 0xFE, 0, 0))
        res["arm"] = st
        return False
    s.arm_hook = arm_try
    (a, b, c), seen = install(s, 0, arm=True)
    ok(res.get("arm") == F.EDENIED and "tx: ARM refused: a firmware update is running" in s.ram_log(), "TX_ARM during the download: %s" % res.get("arm"), bad)
    res["seen"] = seen; res["puts"] = (a, b, c)
    ok((a, b, c) == (F.OK, F.OK, F.OK), "otapick / otaget %s" % ((a, b, c),), bad)
    ok(any("downloading" in x and "%" in x for x in seen), "no progress in otastat: %s" % seen, bad)
    ok(s.wdt_reset_at is not None, "no reset after the download (otastat %s)" % seen[-3:], bad)
    rel = s.gh.releases[0]; name = "OPEN705_%s_UPD.dat" % rel.fw; data = rel.files[name]
    paths = [(r["host"], r["path"].split("&t=")[0][:90], r["headers"].get("range")) for r in s.gh.log]
    res["reqs"] = paths
    ok([p[0] for p in paths] == ["api.github.com", "github.com", "release-assets.githubusercontent.com", "github.com", "release-assets.githubusercontent.com"],
       "request hosts %s" % [p[0] for p in paths], bad)
    ok(paths[1][1] == "/sq6emm/open705/releases/download/v1.0/%s" % rel.sha_name and paths[3][1] == "/sq6emm/open705/releases/download/v1.0/%s" % name,
       "request paths %s" % paths, bad)
    cdn = [t for t in s.net.tls_log if t[0][0] == G.IPS["release-assets.githubusercontent.com"]]
    ok(cdn and all(t[1] == b"/cert/open705/isrg_root_x1.der" and t[2] == b"release-assets.githubusercontent.com" and t[3] == 0 for t in cdn), "CDN TLS %s" % cdn, bad)
    rec = card(s, "recovery.dat"); cmd = card(s, "OPEN705/CMD.TXT")
    ok(rec == data, "\\recovery.dat %s bytes (want the package, %d)" % (len(rec) if rec else None, len(data)), bad)
    m = re.search(rb"nonce (\S+)", cmd or b"")
    nonce = m.group(1).decode() if m else ""
    ok(cmd == G.cmd_txt(nonce, "v1.0", name, s.fw) and re.match(r"ota-[0-9a-f]{16}-\d+$", nonce) and nonce[4:20] == hashlib.sha256(data).hexdigest()[:16],
       "CMD.TXT %r" % cmd, bad)
    ok(card(s, "OPEN705/ALLOW_BL.TXT") is None and card(s, "OPEN705/OTA.PRT") is None, "ALLOW_BL.TXT / OTA.PRT on the card: %s" % card_ls(s, "/OPEN705"), bad)
    log = s.ram_log()
    ok("SHA-256 verified" in log and "receiver off, watchdog reset" in log, "log %s" % [l for l in log.splitlines() if "ota:" in l][-6:], bad)
    common(s, bad)
    # the real bootloader on that card, this product installed: installs \recovery.dat and starts it
    img = open(os.environ.get("FW_FWM") or os.path.join(ROOT, "out", "open705_fw.fwm"), "rb").read()
    mb = testlib.Machine(testlib.mk_flash(img), testlib.SDCard(bytearray(s.card.img)), testlib.syms(), usb=False)
    r = testlib.go(mb)
    fl = mb.flash_now(); files_root = [x.rsplit("/", 1)[-1] for x in testlib.sd_ls(mb.card.img, "/")]
    files = testlib.names(mb); blog = testlib.sdlog(mb)
    res["bootloader"] = dict(run=r, files=files, root=files_root, log=[l for l in blog.splitlines() if "cmd" in l or "recovery" in l][-8:])
    ok(r == "fwm" and fl[0x100000:0x100000 + len(data)] == data, "bootloader: %s, package in flash %s" % (r, fl[0x100000:0x100000 + len(data)] == data), bad)
    ok("CMD.DONE" in files and "CMD.TXT" not in files and "recovery.done" in files_root and "recovery.dat" not in files_root, "card after the bootloader %s %s" % (files, files_root), bad)
    ok("nonce %s consumed" % nonce in blog, "nonce not consumed: %s" % res["bootloader"]["log"], bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_ja():
    s = session(family="JA", files={"recovery.dat": b"ICOM-FILE-PLACEHOLDER" * 10}, rx=True); bad = list(s.bad0); res = {}
    ok(check_list(s)[2] == "5", "list %r" % get(s, "otalist"), bad)
    rr = rels_of(s, 5); res["rels"] = rr
    ok([x[3] if x else None for x in rr] == ["NB", "NP", "I", "O", "OB"], "JA flags %s" % rr, bad)
    ok(get(s, "otafam") == "JA", "otafam %r" % get(s, "otafam"), bad)
    t = W.con(s, "ota get v1.0 bl"); res["console"] = t[-300:]
    ok("OPEN705_%s_JA_UPD_WITH_BL07.dat" % fw_plus(s.fw, 1) in t, "ota get %r" % t[-300:], bad)
    until(s, lambda: s.wdt_reset_at is not None or (get(s, "otastat") or "").startswith("failed"), 120.0)
    ok(s.wdt_reset_at is not None, "no reset: %r" % get(s, "otastat"), bad)
    rel = s.gh.releases[0]; name = "OPEN705_%s_JA_UPD_WITH_BL07.dat" % rel.fw
    ok(card(s, "recovery.dat") == rel.files[name], "\\recovery.dat is not %s" % name, bad)
    ok(card(s, "recovery.sav") == b"ICOM-FILE-PLACEHOLDER" * 10, "the old \\recovery.dat not kept as \\recovery.sav", bad)
    ok(card(s, "OPEN705/ALLOW_BL.TXT") == b"cacc77cd0dfa\r\n", "ALLOW_BL.TXT %r" % card(s, "OPEN705/ALLOW_BL.TXT"), bad)
    cmd = card(s, "OPEN705/CMD.TXT") or b""
    ok(name.encode() in cmd and cmd.endswith(b"recovery\r\nboot\r\n"), "CMD.TXT %r" % cmd, bad)
    paths = [r["path"] for r in s.gh.log if r["host"] != "api.github.com"]
    ok(not any(re.search(r"OPEN705_\d{8}v\d\d_UPD", p) for p in paths), "an EU package asked for on a J radio: %s" % paths, bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_refuse():
    fw = image_fw()
    rl = releases(fw)
    bad_sha = G.Release("v2.0", fw_plus(fw, 3), upd=pkg("v2.0", 40), sha_override={"OPEN705_%s_UPD.dat" % fw_plus(fw, 3): "0" * 64}, date="2026-12-27T00:00:00Z")
    rl.insert(0, bad_sha)
    s = session(rels=rl); bad = list(s.bad0); res = {}
    ok(check_list(s)[2] == "6", "list %r" % get(s, "otalist"), bad)
    def attempt(idx, label, want, var=None, **gh):
        for k, v in gh.items(): setattr(s.gh, k, v)
        (a, b, c), seen = install(s, idx, var=var, limit=90.0, expect_reset=False)
        st = get(s, "otastat") or ""
        res[label] = st
        ok(s.wdt_reset_at is None and st.startswith("failed") and want in st, "%s: otastat %r (want %r), reset %s" % (label, st, want, s.wdt_reset_at), bad)
        ok(card(s, "recovery.dat") is None and card(s, "OPEN705/CMD.TXT") is None and card(s, "OPEN705/OTA.PRT") is None,
           "%s: staged files %s %s" % (label, card_ls(s), card_ls(s, "/OPEN705")), bad)
        for k in gh: setattr(s.gh, k, None if k != "no_range" else False)
    attempt(0, "api_vs_sha", "the checksum file and the API disagree")
    n_cdn = len(reqs(s, "release-assets.githubusercontent.com"))
    ok(n_cdn == 1, "the package was downloaded although the checksums disagree (%d CDN requests)" % n_cdn, bad)
    name1 = "OPEN705_%s_UPD.dat" % fw_plus(fw, 1)
    attempt(1, "corrupt", "SHA-256 mismatch", corrupt=name1)
    attempt(1, "short", "size", short=name1)
    attempt(1, "redirect", "not GitHub's", redirect_to="evil.example.net")
    ok(not reqs(s, "evil.example.net"), "a request went to the other host", bad)
    s.gh.cdn.tls["roots"] = [b"another root"]
    attempt(1, "wrong_root", "not signed by a pinned root")
    cdn_tls = [t for t in s.net.tls_log if t[0][0] == G.IPS["release-assets.githubusercontent.com"]][-2:]
    ok(sorted(t[1] for t in cdn_tls) == [b"/cert/open705/isrg_root_x1.der", b"/cert/open705/usertrust_rsa.der"] and all(t[3] == -688 for t in cdn_tls),
       "both pinned roots tried: %s" % cdn_tls, bad)
    s.gh.cdn.tls["roots"] = [G.ISRG_X1]; s.gh.cdn.tls["catalog_unknown"] = True       # (store off: verified against the pinned file only)
    s.gh.rate_limited = True
    ok(put(s, "otacheck", "1") == F.OK and until(s, lambda: get(s, "otalist") not in ("busy", None), 40.0), "otacheck with the rate limit", bad)
    res["rate"] = get(s, "otalist")
    import datetime
    want_t = datetime.datetime.utcfromtimestamp(s.gh.reset_at).strftime("%H:%M UTC")
    ok("rate limit" in (res["rate"] or "") and want_t in res["rate"], "rate limit %r (want %s)" % (res["rate"], want_t), bad)
    s.gh.rate_limited = False
    ok(check_list(s)[2] == "6", "list again %r" % get(s, "otalist"), bad)
    ok(put(s, "otapick", "3") == F.OK and put(s, "otavar", "bl") == F.EDENIED, "v0.10 otavar=bl accepted", bad)
    # cancel in the middle
    s.gh.stall_after = (name1, 20000)
    put(s, "otapick", "1"); put(s, "otaget", "1")
    until(s, lambda: "downloading" in (get(s, "otastat") or ""), 40.0)
    t = W.con(s, "ota cancel")
    ok("cancelled" in t and (get(s, "otastat") or "").startswith("failed: cancelled") and card(s, "OPEN705/OTA.PRT") is None, "cancel %r %r" % (t, get(s, "otastat")), bad)
    ok(s.wdt_reset_at is None, "reset during the refusals", bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_resume():
    fw = image_fw(); name1 = "OPEN705_%s_UPD.dat" % fw_plus(fw, 1)
    def g(gh): gh.cut_after = (name1, 30000); gh.stall_after = (name1, 20000)
    s = session(gh_setup=g, rx=True); bad = list(s.bad0); res = {}
    ok(check_list(s)[2] == "5", "list %r" % get(s, "otalist"), bad)
    (a, b, c), seen = install(s, 0, limit=150.0)
    res["seen"] = seen
    rg = [r["headers"].get("range") for r in reqs(s, "release-assets.githubusercontent.com")]
    res["ranges"] = rg
    ok(rg == [None, None, "bytes=30000-", "bytes=50000-"], "CDN ranges %s (the .sha256, then 0, 30000, 50000)" % rg, bad)
    ok(s.wdt_reset_at is not None and card(s, "recovery.dat") == s.gh.releases[0].files[name1], "not staged after the resumes: %s" % seen[-3:], bad)
    ok(any("resumed" in x for x in seen), "otastat never said resumed: %s" % seen, bad)
    common(s, bad)
    # a CDN without Range: from byte 0 again
    def g2(gh): gh.cut_after = (name1, 30000); gh.no_range = True
    s2 = session(gh_setup=g2, rx=True)
    bad += s2.bad0
    ok(check_list(s2)[2] == "5", "s2 list", bad)
    (a, b, c), seen2 = install(s2, 0, limit=150.0)
    res["seen2"] = seen2
    ok(s2.wdt_reset_at is not None and card(s2, "recovery.dat") == s2.gh.releases[0].files[name1], "no_range: not staged %s" % seen2[-3:], bad)
    ok("the server ignored the range" in s2.ram_log(), "no log of the restart from 0", bad)
    common(s2, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_preconds():
    bad = []; res = {}
    s = session(); bad += s.bad0
    from unicorn import UC_HOOK_MEM_READ           # (the rig's RTC gives a time at every start: the UTC base reads as "none" while hooked)
    a = s.syms["api_utc_base"]
    hk = s.m.uc.hook_add(UC_HOOK_MEM_READ, lambda uc, acc, addr, size, val, u: uc.mem_write(a, bytes(12)), None, a, a + 11)
    res["no_utc"] = check_list(s)[2]
    s.m.uc.hook_del(hk)
    s.port.call(F.TIME_SET, struct.pack("<IHBx", T_UNIX + 60, 0, 2), t=0.01)    # (the zeros stay in RAM: the time set again)
    ok("time is not known" in (res["no_utc"] or "") and not s.net.tls_log, "the list without the UTC: %r, TLS %s" % (res["no_utc"], s.net.tls_log[:1]), bad)
    ok(check_list(s)[2] == "5", "list %r" % get(s, "otalist"), bad)
    fw = image_fw(); name1 = "OPEN705_%s_UPD.dat" % fw_plus(fw, 1)
    s.gh.stall_after = (name1, 20000)
    put(s, "otapick", "0"); put(s, "otaget", "1")
    until(s, lambda: "downloading" in (get(s, "otastat") or ""), 40.0)
    run_t(s, 1.0)
    s.net.ap_present = False
    until(s, lambda: (get(s, "otastat") or "").startswith("failed"), 60.0)
    res["link_lost"] = get(s, "otastat")
    ok((res["link_lost"] or "").startswith("failed") and card(s, "OPEN705/OTA.PRT") is None and card(s, "recovery.dat") is None and s.wdt_reset_at is None,
       "link lost: %r files %s" % (res["link_lost"], card_ls(s, "/OPEN705")), bad)
    common(s, bad)
    s = session(dc=False, an7=800); bad += s.bad0
    ok(check_list(s)[2] == "5", "list (battery)", bad)
    r = put(s, "otapick", "0"), put(s, "otaget", "1")
    res["lowbat"] = (r, get(s, "otastat"))
    ok(r[1] == F.EDENIED and "battery" in (get(s, "otastat") or "") and len(reqs(s)) == 1, "low battery: %s" % (res["lowbat"],), bad)
    common(s, bad)
    s = session(family=None); bad += s.bad0
    r = put(s, "otacheck", "1")
    res["nofamily"] = (r, get(s, "otalist"))
    ok(r == F.EDENIED and "family" in (get(s, "otalist") or "") and not reqs(s), "unknown family: %s" % (res["nofamily"],), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_dns_retry():
    """20261225 (the radio, fw v45: `ota list` -> "DNS: name not found", NTP's lookup failed in the same second, both fine a minute later):
    a lookup that fails is tried again (2 s apart, twice) with the module's code in the log; the module's date is set once per
    power-up of the module, not before every connection (sl_DeviceSet date held the main loop ~86 ms on the radio)"""
    s = session(); bad = list(s.bad0); res = {}
    s.net.dns_fail_n = 2
    ok(put(s, "otacheck", "1") == F.OK, "otacheck=1", bad)
    ok(until(s, lambda: get(s, "otalist") not in ("busy", None, ""), 60.0), "the list did not come: %r / %r" % (get(s, "otalist"), get(s, "otastat")), bad)
    res["otalist"] = get(s, "otalist")
    ok(res["otalist"] == "5", "otalist %r after 2 failed lookups (want 5 releases)" % res["otalist"], bad)
    lg = [l for l in W.con(s, "log").splitlines() if "ota: DNS lookup of api.github.com" in l]; res["log"] = lg
    ok(lg and "again in 2 s" in lg[0] and "(-" in lg[0], "the retry is not logged with the module's code: %s" % lg, bad)
    d1 = s.net.date_sets
    ok(put(s, "otacheck", "1") == F.OK, "otacheck=1 (second)", bad)
    run_t(s, 1.0)
    ok(until(s, lambda: get(s, "otalist") not in ("busy", None, ""), 60.0), "the second list did not come: %r" % get(s, "otastat"), bad)
    res["date_sets"] = (d1, s.net.date_sets)
    ok(d1 == 1 and s.net.date_sets == 1, "module date set %s times (want once per module power-up)" % (res["date_sets"],), bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_menu():
    import uirig as U
    s = session(rx=True); bad = list(s.bad0); res = {}
    U.menu_key(s); U.tap(s, *U.MENU_TILE[8]); run_t(s, 1.0)
    pages = []
    for _ in range(4):
        pages.append(U.rows(s)[:6])
        if any(r.startswith("Firmware update") for r in U.rows(s)): break
        U.tap(s, *U.GROUP_NEXT); run_t(s, 0.6)
    rows = U.rows(s); res["system"] = pages
    k = next((i for i, r in enumerate(rows[1:6]) if r.startswith("Firmware update")), None)
    ok(k is not None, "no Firmware update row in MENU > System: %s" % pages, bad)
    if k is None: return dict(passed=False, bad=bad, **res)
    U.tap(s, *U.list_row(k)); run_t(s, 1.2)
    g = U.rows(s); res["group"] = g
    ok(g[0].startswith("MENU > System > Firmware update") and g[1].startswith("Check for releases") and g[2].startswith("Release")
       and g[3].startswith("Package Update (no bootloader)") and g[4].startswith("Install") and g[5].startswith("Status"), "group rows %r" % g, bad)
    U.tap(s, *U.list_row(0)); run_t(s, 1.0)
    ok(until(s, lambda: get(s, "otalist") == "5", 60.0), "the list via the menu: %r" % get(s, "otalist"), bad)
    run_t(s, 1.5)
    U.tap(s, *U.list_row(1)); run_t(s, 1.2)
    lst = U.rows(s); res["list"] = lst
    ok(U.screen(s) == "CHOICE" and lst[0] == "CHOOSE Firmware update > Release (1/1)" and lst[1].startswith("v1.0 ") and "newer" in lst[1] and lst[3].startswith("v0.10 ") and "installed" in lst[3]
       and "pre-release" in lst[2] and "no package" in lst[4], "release list %r" % lst, bad)
    U.tap(s, *U.list_row(0)); U.tap(s, *U.CHOICE_OK); run_t(s, 0.6)
    ok(get(s, "otapick") == "0" and U.rows(s)[2].startswith("Release v1.0"), "picked: %r %r" % (get(s, "otapick"), U.rows(s)[2]), bad)
    U.tap(s, *U.list_row(2)); run_t(s, 0.8)
    pk = U.rows(s); res["package"] = pk
    ok(pk[1].startswith("Update (no bootloader)") and pk[2].startswith("Update with bootloader 0.7"), "package choices %r" % pk, bad)
    U.tap(s, *U.CHOICE_CANCEL); run_t(s, 0.5)
    ok(get(s, "otavar") == "upd", "otavar %r after CANCEL" % get(s, "otavar"), bad)
    U.tap(s, *U.list_row(3)); run_t(s, 0.8)
    cf = U.rows(s); res["confirm"] = cf; res["confirm_msg"] = U.msg(s)
    import test_fw_ui as UI
    gres = {}; UI.golden(s, "ota_confirm", bad, gres); res["golden"] = gres  # (MENU > System > Firmware update > Install: the confirmation, its warning line)
    ok(U.screen(s) == "CHOICE" and cf[1].startswith("Cancel") and cf[2].startswith("Install v1.0 Update, 96 kB") and cf[3].startswith("SHA-256 checked, then the radio restarts")
       and not cf[4].strip(), "confirmation %r" % cf, bad)
    ok("restarts" in U.msg(s) or "restart" in U.msg(s), "confirmation message %r" % U.msg(s), bad)
    U.tap(s, *U.list_row(0)); U.tap(s, *U.CHOICE_OK); run_t(s, 0.6)
    ok(not reqs(s, "github.com"), "Cancel started a download", bad)
    U.tap(s, *U.list_row(2)); run_t(s, 0.6); U.tap(s, *U.list_row(1)); U.tap(s, *U.CHOICE_OK); run_t(s, 0.6)     # Package: with the bootloader
    ok(get(s, "otavar") == "bl", "otavar %r after picking the bootloader package" % get(s, "otavar"), bad)
    U.tap(s, *U.list_row(3)); run_t(s, 0.8)
    cb = U.rows(s); res["confirm_bl"] = cb
    ok(cb[2].startswith("Install v1.0 + bootloader, 96 kB") and cb[3].startswith("WARNING: rewrites the bootloader too") and cb[4].startswith("(power cut = flash programmer needed)")
       and cb[5].startswith("SHA-256 checked"), "bootloader confirmation %r" % cb, bad)
    U.tap(s, *U.list_row(3)); U.tap(s, *U.CHOICE_OK); run_t(s, 0.6)                 # (a note row + OK = nothing)
    ok(not reqs(s, "github.com") and get(s, "otastat").startswith("5 releases"), "a note row started something: %r" % get(s, "otastat"), bad)
    stat = U.rows(s)[5]; res["status"] = stat
    ok(stat.startswith("Status 5 releases"), "Status row %r" % stat, bad)
    common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


if __name__ == "__main__":
    names = sys.argv[1:] or list(TESTS)
    res = {}
    for n in names:
        t0 = time.time()
        try: res[n] = TESTS[n]()
        except Exception as e:
            import traceback
            res[n] = dict(passed=False, error="%s: %s" % (type(e).__name__, e), tb=traceback.format_exc().splitlines()[-6:])
        res[n]["secs"] = round(time.time() - t0, 1)
        print("%s fw-ota/%-12s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:2500]))
        sys.stdout.flush()
    print("TOTAL fw-ota: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
