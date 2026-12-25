#!/usr/bin/env python3
"""Emulation tests of the loadable modules (docs/MODULES.md; rtcore/mod.c, main/modules/, tools/mkmod.py): group `fw`, suite `fw-mod`.

    scripts/dk.sh test python3 emu/fw/test_fw_mod.py [test ...]      (FW_FWM / FW_BUILD: another image)

The image runs as handed over by the bootloader with its .fwm in the flash model at 0x100000 (emu/diag/rig.py): the module
directory is read through the XIP window as on the radio. Cases:
  format       the payload's module directory (tools/mkmod.py): every manifest module present, the SHA-256 in the image = the stored one
  list         `mod list`: API 1.1, the directory found, every module idle, the arena 0x20010000-0x20100000
  load_unload  MODTEST: load (sliced: no pass longer than 8 ms), code / data relocations / .bss / API / api->alloc checked through
               its exports, unload (fini, arena free again), reload (a second load)
  latency      CWNN and FDV: activation latency (ms of virtual time) and the longest loader pass, both loaded at once, unloaded
  hash         a module whose bytes differ from the manifest's SHA-256 (re-packed with valid CRCs) is refused, so is a damaged
               container; the radio keeps running, the other modules still load
  ram_short    the arena cut to 100 KiB: CWNN refused with "not enough module RAM", loads once the arena is back
  fault        a CPU fault inside MODTEST (`mod call MODTEST fault`): the module is dropped (no fini), reported, the main loop runs on,
               a reload works; the third fault disables it until the next start
  deps         MODDEP needs MODTEST: loading MODDEP loads MODTEST first, unloading MODDEP lets both go
  clients      the migrated features: the neural CW decoder (dg_start CW) loads CWNN and dg_stop unloads it; FreeDV (fdv_start)
               loads FDV and fdv_stop unloads it"""
import hashlib, json, os, re, struct, sys, time, zlib
HERE = os.path.dirname(os.path.abspath(__file__)); EMU = os.path.dirname(HERE); ROOT = os.path.dirname(EMU)
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, "tools"))
import test_fw_boot as tb
import test_fw_console as tc
import rig
import mkmod

rig.CYC_PER_INSN = int(os.environ.get("MOD_CYC_PER_INSN", "2"))     # 192 MIPS, the radio's CPU (as fw-digi / fw-fdv): the latencies are radio figures
TESTS = {}
def test(f): TESTS[f.__name__[2:]] = f; return f
ok = tb.ok
SLICE_LIMIT_US = 8000                       # the loader's longest pass (rtcore/mod.c MOD_SLICE_US 6 ms + one step; far under the 80 ms late-feed limit)


def fwm_bytes(): return open(rig.FWM, "rb").read()


def payload_dir(fwm):
    p = fwm[256:]
    o = mkmod.find_mdir(p)
    return p, o, mkmod.parse_mdir(p[o:])


def session(flash=None):
    s = tb.session(flash=flash) if flash is not None else tb.session()
    tc.connect(s)                           # (the USB console first: plugged late, the image does not pull D+ up in time)
    s.run_for(2.5)                          # confirm(), MMU on
    return s


def mod(s, line): return tc.cmd(s, "mod " + line)


def mlist(s):
    """{name: dict(state, users, base, loads, load_ms, cpu_us, slice_us, faults, why)} + the header line"""
    out = mod(s, "list"); d = {}
    for m in re.finditer(r"^(\w+)\s+(\w+)\s+users (\d+) base 0x([0-9a-f]+) ram (\d+) stored (\d+) loads (\d+) load_ms (\d+) cpu_us (\d+) slice_us (\d+) faults (\d+) why '([^']*)'", out, re.M):
        d[m[1]] = dict(state=m[2], users=int(m[3]), base=int(m[4], 16), ram=int(m[5]), stored=int(m[6]), loads=int(m[7]), load_ms=int(m[8]),
                       cpu_us=int(m[9]), slice_us=int(m[10]), faults=int(m[11]), why=m[12])
    hd = re.search(r"mod: API (\d+)\.(\d+), arena 0x([0-9a-f]+)-0x([0-9a-f]+), largest free (\d+) K, directory (\w+)[^\n]*longest pass (\d+) us", out)
    return d, hd, out


def wait_state(s, name, states, limit=5.0, step=0.05):
    t_end = s.m.t() + limit
    while s.m.t() < t_end:
        s.run_for(step)
        d, hd, out = mlist(s)
        if d.get(name, {}).get("state") in states: return d, hd
    return mlist(s)[:2]


def load(s, name, bad, limit=5.0):
    r = mod(s, "load " + name)
    ok("ready" in r or "loading" in r, "mod load %s: %r" % (name, r[-200:]), bad)
    d, hd = wait_state(s, name, ("ready", "refused"), limit)
    ok(d.get(name, {}).get("state") == "ready", "%s not ready: %s" % (name, d.get(name)), bad)
    return d, hd


def unload(s, name, bad):
    mod(s, "unload " + name)
    d, hd = wait_state(s, name, ("idle",), 1.0)
    ok(d.get(name, {}).get("state") == "idle", "%s not unloaded: %s" % (name, d.get(name)), bad)
    return d, hd


def alive(s, bad):
    """the main loop runs on: the console answers, no watchdog reset"""
    v = tc.cmd(s, "ver")
    ok("open705" in v, "console after: %r" % v[-200:], bad)
    ok(s.wdt_reset_at is None, "watchdog reset at %s" % s.wdt_reset_at, bad)


@test
def t_format():
    """the payload = resident image + 4 KiB pad + "O705MDIR"; every module of main/modules/MODULES is in it, CRCs good, and the
    manifest's SHA-256 (build/fw/mod_manifest.c) is the stored module's"""
    bad = []
    fwm = fwm_bytes()
    p, o, ents = payload_dir(fwm)
    ok(o > 0 and o % 4096 == 0, "directory offset %d" % o, bad)
    # 20261225: + the data entries "O705DAT1" (module RADE's model weights, tools/mkmod.py payload NAME=file): 64-byte aligned, their
    # size and SHA-256 in the header = the files'; not in the manifest (the module that reads one checks it)
    dat = {e[0]: e for e in ents if p[o + e[1]:o + e[1] + 8] == b"O705DAT1"}
    names = [e[0] for e in ents if e[0] not in dat]
    want = [l.strip().upper() for l in open(os.path.join(ROOT, "main", "modules", "MODULES")) if l.strip()]
    ok(sorted(names) == sorted(want), "modules %s, list %s" % (names, want), bad)
    files = {"RADEDEC": "radedec_v2.bin", "RADEENC": "radeenc_v2.bin"}
    ok(sorted(dat) == sorted(files), "data entries %s" % sorted(dat), bad)
    for name, off, ln in dat.values():
        c = p[o + off:o + off + ln]; data = open(os.path.join(ROOT, "main", "rade", "weights", files.get(name, "?")), "rb").read()
        n = struct.unpack_from("<I", c, 20)[0]
        ok((o + off) % 64 == 0 and n == len(data) == ln - 64 and c[24:56] == hashlib.sha256(data).digest() and c[64:] == data,
           "%s: data entry (offset %d, %d bytes)" % (name, o + off, n), bad)
    man = open(os.path.join(rig.BUILD, "mod_manifest.c")).read()
    res = {}
    for name, off, ln in ents:
        if name in dat: continue
        n2, raw = mkmod.unpack_modz(p[o + off:o + off + ln])
        h = mkmod.parse_hdr(raw)
        sha = hashlib.sha256(raw).digest()
        ok(", ".join("0x%02x" % b for b in sha) in man, "%s: manifest hash" % name, bad)
        res[name] = dict(stored=ln, raw=len(raw), ram=h["ram"], relocs=h["relocs"], image=h["image"], bss=h["bss"])
    return dict(passed=not bad, bad=bad, modules=res, resident=o)


@test
def t_list():
    """`mod list`: API 1.1 (20261225: minor 1 = api->blob), directory ok, the arena 0x20010000-0x20100000, every module idle with 0 users"""
    s = session(); bad = []
    d, hd, out = mlist(s)
    ok(hd and hd[1] == "1" and hd[2] == "1" and hd[3] == "20010000" and hd[4] == "20100000" and hd[6] == "ok", "header %r" % out[:300], bad)
    ok(set(d) == {"MODTEST", "MODDEP", "CWNN", "FDV", "JS8", "JTTY", "H264", "DVBS", "RADEB", "RADE"}, "modules %s" % list(d), bad)   # (20261219 v55: + JS8, JTTY, decoders group 3; 20261224: + RADEB, the RADE benchmark; 20261225: + RADE, FreeDV RADE V2)
    ok(all(v["state"] == "idle" and v["users"] == 0 and v["stored"] > 0 for v in d.values()), "states %s" % d, bad)
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, free_k=int(hd[5]) if hd else None)


@test
def t_load_unload():
    """MODTEST: load -> exports work (add 42 = code + .bss, sum 1234 = 3 data relocations + the zeroed api->alloc block, hello = the API
    table's snprintf / time), unload (fini logged, the arena's largest free block back), reload (loads 2)"""
    s = session(); bad = []
    d0, h0, _ = mlist(s)
    d, hd = load(s, "MODTEST", bad)
    r = {k: mod(s, "call MODTEST " + k) for k in ("add", "sum", "hello")}
    ok("add = 42" in r["add"], "add %r" % r["add"], bad)
    ok("sum = 1234" in r["sum"], "sum %r" % r["sum"], bad)
    ok("hello 'modtest 1.1 t=1'" in r["hello"], "hello %r" % r["hello"], bad)   # (the API's abi.minor: 1.1 since 20261225)
    m = d.get("MODTEST", {})
    ok(0x20010000 <= m.get("base", 0) < 0x20100000 and m.get("base", 1) % 4096 == 0, "base %s" % m, bad)
    ok(m.get("slice_us", 99999) <= SLICE_LIMIT_US, "longest pass %s us" % m.get("slice_us"), bad)
    d1, h1 = unload(s, "MODTEST", bad)
    log = s.ram_log()
    ok("modtest: init, heap ok" in log and "modtest: fini" in log and "mod: MODTEST unloaded" in log, "log %s" % log[-800:], bad)
    ok(h1 and h0 and h1[5] == h0[5], "arena free before %s after %s" % (h0 and h0[5], h1 and h1[5]), bad)
    d2, h2 = load(s, "MODTEST", bad)
    ok(d2.get("MODTEST", {}).get("loads") == 2, "reload %s" % d2.get("MODTEST"), bad)
    ok("add = 42" in mod(s, "call MODTEST add"), "add after the reload", bad)
    unload(s, "MODTEST", bad)
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, load_ms=m.get("load_ms"), cpu_us=m.get("cpu_us"), slice_us=m.get("slice_us"))


@test
def t_latency():
    """CWNN and FDV loaded one after the other and then side by side: activation latency (request -> ready, ms), CPU in the loader,
    the longest pass (<= 8 ms: the main loop and the watchdog go on), the two slots disjoint; both unloaded"""
    s = session(); bad = []; res = {}
    for name in ("CWNN", "FDV"):
        d, hd = load(s, name, bad, 10.0)
        m = d.get(name, {})
        res[name] = dict(load_ms=m.get("load_ms"), cpu_us=m.get("cpu_us"), slice_us=m.get("slice_us"), ram=m.get("ram"), stored=m.get("stored"))
        ok(m.get("slice_us", 99999) <= SLICE_LIMIT_US, "%s longest pass %s us" % (name, m.get("slice_us")), bad)
        unload(s, name, bad)
    mod(s, "load CWNN"); mod(s, "load FDV")
    d, hd = wait_state(s, "FDV", ("ready", "refused"), 10.0)
    d, hd = wait_state(s, "CWNN", ("ready", "refused"), 2.0)
    a, b = d.get("CWNN", {}), d.get("FDV", {})
    ok(a.get("state") == "ready" and b.get("state") == "ready", "both %s %s" % (a, b), bad)
    ok(a.get("base", 0) + a.get("ram", 0) <= b.get("base", 0) or b.get("base", 0) + b.get("ram", 0) <= a.get("base", 0), "slots overlap %s %s" % (a, b), bad)
    res["both_free_k"] = int(hd[5]) if hd else None
    unload(s, "CWNN", bad); unload(s, "FDV", bad)
    _, hd, out = mlist(s)
    res["longest_pass_us"] = int(hd[7]) if hd else None
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


def repack(fwm, changes):
    """the .fwm with the containers of changes {name: fn} replaced by fn(container) (valid CRCs, same size class): flash bytes for the model"""
    p, o, ents = payload_dir(fwm)
    mods = []
    for n, off, ln in ents:
        c = p[o + off:o + off + ln]
        if n in changes: c = changes[n](c)
        mods.append(c)
    newp = p[:o] + mkmod.mdir(mods)
    flash = bytearray(open(os.path.join(ROOT, "inputs", "dump1.bin"), "rb").read()) if os.path.exists(os.path.join(ROOT, "inputs", "dump1.bin")) else bytearray(b"\xff" * 0x1000000)
    import fwmpack
    hdr = fwmpack.check(fwm)
    img = fwmpack.pack(newp, hdr["version"], hdr["load"], hdr["entry"])
    flash[0x100000:0x100000 + len(img)] = img
    return flash


def flip_code(c):
    name, raw = mkmod.unpack_modz(c)
    raw = bytearray(raw); raw[200] ^= 0x01         # one bit of the code (past the header)
    return mkmod.pack_modz(bytes(raw), name)


def damage(c):
    c = bytearray(c); c[len(c) // 2] ^= 0xFF       # inside the deflate data: the container CRC-32 no longer holds
    return bytes(c)


@test
def t_hash():
    """MODTEST re-packed with one code bit changed (container valid, CRCs right): refused with the SHA-256 reason, never run (no
    `modtest: init`); FDV's container damaged (one byte of its deflate data): refused (container CRC / unpack); MODDEP refused
    with its dependency; CWNN untouched still loads; the radio runs on"""
    bad = []; res = {}
    fwm = fwm_bytes()
    fl2 = repack(fwm, {"MODTEST": flip_code, "FDV": damage})
    s = session(flash=fl2)
    r = mod(s, "load MODTEST")
    d, hd = wait_state(s, "MODTEST", ("refused", "ready"), 3.0)
    m = d.get("MODTEST", {})
    ok(m.get("state") == "refused" and "SHA-256" in m.get("why", ""), "MODTEST %s / %r" % (m, r[-200:]), bad)
    r2 = mod(s, "load MODTEST")
    ok("refused" in r2 and "SHA-256" in r2, "second try is refused at once: %r" % r2[-200:], bad)
    mod(s, "load MODDEP")
    d, hd = wait_state(s, "MODDEP", ("refused", "ready"), 3.0)
    ok(d.get("MODDEP", {}).get("state") == "refused" and "dependency MODTEST" in d["MODDEP"]["why"], "MODDEP %s" % d.get("MODDEP"), bad)
    mod(s, "load FDV")
    d, hd = wait_state(s, "FDV", ("refused", "ready"), 3.0)
    ok(d.get("FDV", {}).get("state") == "refused" and re.search("CRC|unpack", d["FDV"]["why"]), "FDV %s" % d.get("FDV"), bad)
    log = s.ram_log()
    ok("modtest: init" not in log and "moddep: init" not in log, "a refused module ran: %s" % log[-600:], bad)
    load(s, "CWNN", bad, 10.0)
    unload(s, "CWNN", bad)
    res = dict(modtest=d.get("MODTEST", {}).get("why"), moddep=d.get("MODDEP", {}).get("why"), fdv=d.get("FDV", {}).get("why"))
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, **res)


@test
def t_ram_short():
    """`mod arena 100`: CWNN (280 K) refused "not enough module RAM: needs .. K, largest free .. K"; with the arena back (and after the
    1 s retry hold) it loads"""
    s = session(); bad = []
    mod(s, "arena 100")
    mod(s, "load CWNN")
    d, hd = wait_state(s, "CWNN", ("refused", "ready"), 3.0)
    m = d.get("CWNN", {})
    ok(m.get("state") == "refused" and "not enough module RAM" in m.get("why", ""), "CWNN %s" % m, bad)
    why = m.get("why")
    mod(s, "arena 0")
    s.run_for(1.1)
    load(s, "CWNN", bad, 10.0)
    unload(s, "CWNN", bad)
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, why=why)


@test
def t_fault():
    """`mod call MODTEST fault` traps inside the module: the call returns "faulted", the module is dropped at the next pass without fini,
    the reason and the count are reported, the main loop runs on; a reload works (add 42); after the third fault it is refused until
    the next start"""
    s = session(); bad = []
    load(s, "MODTEST", bad)
    r = mod(s, "call MODTEST fault")
    ok("faulted" in r, "call %r" % r[-200:], bad)
    d, hd = wait_state(s, "MODTEST", ("refused", "idle"), 1.0)
    m = d.get("MODTEST", {})
    ok(m.get("faults") == 1 and "CPU fault" in m.get("why", ""), "after the fault %s" % m, bad)
    log = s.ram_log()
    ok("FAULT inside module MODTEST" in log and "modtest: fini" not in log, "log %s" % log[-600:], bad)
    alive(s, bad)
    load(s, "MODTEST", bad)
    ok("add = 42" in mod(s, "call MODTEST add"), "add after the reload", bad)
    for k in range(2):
        mod(s, "call MODTEST fault"); wait_state(s, "MODTEST", ("refused", "idle"), 1.0)
        if k == 0: load(s, "MODTEST", bad)
    r = mod(s, "load MODTEST")
    d, hd = wait_state(s, "MODTEST", ("refused", "ready"), 1.0)
    ok(d.get("MODTEST", {}).get("state") == "refused" and d["MODTEST"]["faults"] == 3 and "refused" in r, "third fault %s / %r" % (d.get("MODTEST"), r[-200:]), bad)
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad, why=d.get("MODTEST", {}).get("why"))


@test
def t_deps():
    """MODDEP (deps MODTEST): `mod load MODDEP` -> MODTEST ready first (1 user: MODDEP), MODDEP ready; unloading MODDEP unloads both"""
    s = session(); bad = []
    load(s, "MODDEP", bad)
    d, hd, _ = mlist(s)
    ok(d.get("MODTEST", {}).get("state") == "ready" and d["MODTEST"]["users"] == 1, "MODTEST %s" % d.get("MODTEST"), bad)
    unload(s, "MODDEP", bad)
    d, hd = wait_state(s, "MODTEST", ("idle",), 1.0)
    ok(d.get("MODTEST", {}).get("state") == "idle", "MODTEST after %s" % d.get("MODTEST"), bad)
    log = s.ram_log()
    ok(log.find("modtest: init") < log.find("moddep: init") and log.find("modtest: init") >= 0, "order %s" % log[-600:], bad)
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
    return dict(passed=not bad, bad=bad)


@test
def t_clients():
    """the migrated features: dg_start(CW, neural) -> CWNN loaded and used (1 user), dg_stop -> unloaded; the classic CW engine does
    not load it; fdv_start(700D) -> FDV loaded (1 user), the engine open, fdv_stop -> unloaded; 20261219 (v55): dg_start(JS8) -> JS8
    loaded (1 user), switching to JTTY -> JS8 put, JTTY loaded, dg_stop -> both idle"""
    s = session(); bad = []; res = {}
    ok(s.m.call("dg_start", 7, 0) == 0, "dg_start CW", bad)
    d, hd = wait_state(s, "CWNN", ("ready", "refused"), 5.0)
    s.run_for(0.2); d, hd, _ = mlist(s)
    ok(d.get("CWNN", {}).get("state") == "ready" and d["CWNN"]["users"] == 1, "CWNN with CW on %s" % d.get("CWNN"), bad)
    res["cwnn_load_ms"] = d.get("CWNN", {}).get("load_ms")
    st = tc.cmd(s, "digi stat")
    ok("cw neural" in st, "digi stat %r" % st[-400:], bad)
    s.m.call("dg_stop")
    d, hd = wait_state(s, "CWNN", ("idle",), 1.0)
    ok(d.get("CWNN", {}).get("state") == "idle", "CWNN after dg_stop %s" % d.get("CWNN"), bad)
    ok(s.m.call("dg_start", 7, 1) == 0, "dg_start CW classic", bad)
    s.run_for(0.5); d, hd, _ = mlist(s)
    ok(d.get("CWNN", {}).get("state") == "idle", "classic CW loads no module %s" % d.get("CWNN"), bad)
    s.m.call("dg_stop")
    ok(s.m.call("fdv_start", 0) == 0, "fdv_start", bad)
    d, hd = wait_state(s, "FDV", ("ready", "refused"), 5.0)
    s.run_for(0.2); d, hd, _ = mlist(s)
    ok(d.get("FDV", {}).get("state") == "ready" and d["FDV"]["users"] == 1, "FDV with FreeDV on %s" % d.get("FDV"), bad)
    res["fdv_load_ms"] = d.get("FDV", {}).get("load_ms")
    st = tc.cmd(s, "fdv")
    ok("fault" not in st.split("\n")[0], "fdv status %r" % st[-300:], bad)
    s.m.call("fdv_stop")
    d, hd = wait_state(s, "FDV", ("idle",), 1.0)
    ok(d.get("FDV", {}).get("state") == "idle", "FDV after fdv_stop %s" % d.get("FDV"), bad)
    ok(s.m.call("dg_start", 20, 0) == 0, "dg_start JS8", bad)
    d, hd = wait_state(s, "JS8", ("ready", "refused"), 5.0)
    s.run_for(0.2); d, hd, _ = mlist(s)
    ok(d.get("JS8", {}).get("state") == "ready" and d["JS8"]["users"] == 1, "JS8 with JS8 on %s" % d.get("JS8"), bad)
    res["js8_load_ms"] = d.get("JS8", {}).get("load_ms")
    ok(s.m.call("dg_start", 21, 0) == 0, "dg_start JTTY", bad)
    d, hd = wait_state(s, "JTTY", ("ready", "refused"), 5.0)
    s.run_for(0.2); d, hd, _ = mlist(s)
    ok(d.get("JTTY", {}).get("state") == "ready" and d["JTTY"]["users"] == 1 and d.get("JS8", {}).get("users") == 0, "JTTY on, JS8 put: %s %s" % (d.get("JTTY"), d.get("JS8")), bad)
    res["jtty_load_ms"] = d.get("JTTY", {}).get("load_ms")
    s.m.call("dg_stop")
    d, hd = wait_state(s, "JTTY", ("idle",), 1.0)
    ok(d.get("JTTY", {}).get("state") == "idle", "JTTY after dg_stop %s" % d.get("JTTY"), bad)
    log = s.ram_log()
    ok("digi: cw on (its module is loaded)" in log and "module FDV loaded" in log, "log %s" % log[-900:], bad)
    alive(s, bad); tc.clean(s, bad); tb.common(s, bad)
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
        print("%s fw-mod/%-14s %s" % ("PASS" if res[n].get("passed") else "FAIL", n, json.dumps({k: v for k, v in res[n].items() if k != "passed"}, default=str)[:3000]))
        sys.stdout.flush()
    print("TOTAL fw-mod: %d/%d passed" % (sum(1 for r in res.values() if r.get("passed")), len(res)))
    sys.exit(0 if all(r.get("passed") for r in res.values()) else 1)
