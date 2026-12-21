"""shared helpers for the emulator tests: flash/SD image construction, result checks"""
import hashlib, os, struct, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools")); sys.path.insert(0, HERE)
from icom_rza1_decode import autokey_decode, derive_key, find_start, lzss_decompress
from ic_rza1_repack import _find_md5_region
import svcemu
from svcemu import Machine, SDCard, TAG

IN = os.path.join(ROOT, "inputs"); OUT = os.path.join(ROOT, "out"); BUILD = os.path.join(ROOT, "build")
rd = lambda p: open(p, "rb").read()
md5 = lambda b: hashlib.md5(b).hexdigest()
sha = lambda b: hashlib.sha256(b).hexdigest()
AB_MD5 = "6194af1bd0dd5d554b6526cf36b2088d"
# the bootloader version of the tree (main/bootloader/core/svc.h): "bootloader X.Y" text and the service block word
import re as _re
_h = open(os.path.join(ROOT, "main", "bootloader", "core", "svc.h")).read()
BL_TEXT = _re.search(r"#define BL_VERSION_STR \"([^\"]+)\"", _h).group(1)
BL_WORD = int(_re.search(r"#define BL_VERSION +(0x[0-9A-Fa-f]+)u", _h).group(1), 16)
del _h
_c = {}


def dat_body(path):
    if path not in _c:
        raw = rd(path); key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
        da = _find_md5_region(raw, start)
        _c[path] = autokey_decode(raw[start:da], start, key, iv)[0]
    return _c[path]


def syms():
    return svcemu.load_syms(os.path.join(BUILD, "svc.sym"))


def bl_image():
    """the 1 MiB bootloader region image of this build"""
    return rd(os.path.join(OUT, "open705_bootloader.bin"))


def fwm(name="ok"):
    """a test firmware-main package (emu/fwmdummy): ok / wdt / undef / ret / cwdt / hang"""
    return rd(os.path.join(OUT, "fwm", "dummy_%s.fwm" % name))


def mk_flash(main="dump", bl=None):
    """16 MiB flash with the bootloader installed (0x000000-0x0FFFFF = out/open705_bootloader.bin) and, in
    the firmware-main space 0x100000-0xFFFFFF:
      "dump"    what is there right after the bootloader went in over ICOM's firmware (the owner's dump)
      "erased"  0xFF
      bytes     this .fwm package at 0x100000, the rest erased"""
    f = bytearray(rd(os.path.join(IN, "dump1.bin")))
    f[0:0x100000] = bl if bl is not None else bl_image()
    if main == "dump": pass
    elif main == "erased": f[0x100000:] = b"\xff" * 0xF00000
    else:
        f[0x100000:] = b"\xff" * 0xF00000
        f[0x100000:0x100000 + len(main)] = main
    return bytes(f)


def icom_end_state(dat_path=None):
    """the 16 MiB flash content ICOM's own updater leaves (and `Restore ICOM` must produce):
    body[0:0x600000] at 0, the main image again at 0x600000, marker block erased, shared images at 0xC00000,
    picture region erased"""
    body = dat_body(dat_path or os.path.join(IN, "705E140.dat"))
    f = bytearray(b"\xff" * 0x1000000)
    f[0:0x600000] = body[0:0x600000]
    f[0x600000:0xBF0000] = body[0x10000:0x600000]
    f[0xC00000:0xFC0000] = body[0x600000:0x9C0000]
    return bytes(f)


def names(m, path="/OPEN705"):
    """file names in a directory of the machine's card"""
    return [x.rsplit("/", 1)[-1] for x in sd_ls(m.card.img, path)]


def sdlog(m):
    return (sd_read(m.card.img, "OPEN705/LOG.TXT") or b"").decode(errors="replace")


def ringlog(m):
    return m.mem(m.syms["ring"], 0x4000).rstrip(b"\0").decode(errors="replace")


def var(m, name, fmt="<i"):
    return struct.unpack(fmt, m.mem(m.syms[name], struct.calcsize(fmt)))[0]


def in_menu(m):
    """the bootloader reached its main loop (= it stays in the menu)"""
    a = m.syms["main_loop_running"]
    return lambda: struct.unpack("<I", m.mem(a, 4))[0] == 1


def again(m, files=None, **kw):
    """the next power-on / reset: same flash content, same card (optionally with more files)"""
    img = m.card.img if m.card else None
    for p, d in (files or {}).items(): img = sd_put(img, p, d)
    kw.setdefault("usb", False)
    return Machine(m.flash_now(), SDCard(img) if img is not None else None, m.syms, **kw)


PART_LBA = 2048


def mk_sd(files, size_mb=64, partitioned=True, spc=1):
    """SD image (MBR + one FAT32 partition at LBA 2048, like a card formatted in a PC or in the radio)
    with the given {path: bytes}; needs dosfstools + mtools (tools container)"""
    d = tempfile.mkdtemp(); img = os.path.join(d, "sd.img")
    total = (size_mb << 20) // 512
    off = PART_LBA if partitioned else 0
    with open(img, "wb") as fh:
        fh.truncate(size_mb << 20)
        if partitioned:
            mbr = bytearray(512)
            mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff", PART_LBA, total - PART_LBA)
            mbr[510:512] = b"\x55\xaa"
            fh.write(mbr)
    subprocess.run(["mkfs.vfat", "-F", "32", "-s", str(spc), "-n", "OPEN705", "--offset", str(off), img], check=True, stdout=subprocess.DEVNULL)   # (spc: sectors a cluster; a real card: 64)
    dirs = set()
    for p, data in files.items():
        parts = p.strip("/").split("/")
        for i in range(1, len(parts)):
            dd = "/".join(parts[:i])
            if dd not in dirs:
                subprocess.run(["mmd", "-i", _mi(img), "::/" + dd], check=True); dirs.add(dd)
        t = os.path.join(d, "f"); open(t, "wb").write(data)
        subprocess.run(["mcopy", "-i", _mi(img), t, "::/" + p.strip("/")], check=True)
    return bytearray(rd(img))


def _mi(img):
    b = rd(img)[:512]
    part = b[510:512] == b"\x55\xaa" and b[450] == 0x0C and b[0] not in (0xEB, 0xE9)
    return img + ("@@%d" % (PART_LBA * 512) if part else "")


def _fsimg(image):
    d = tempfile.mkdtemp(); img = os.path.join(d, "sd.img"); open(img, "wb").write(bytes(image))
    return d, img


def sd_put(image, path, data):
    """add / replace one file in an existing card image; returns the new image"""
    d, img = _fsimg(image)
    parts = path.strip("/").split("/")
    for i in range(1, len(parts)): subprocess.run(["mmd", "-i", _mi(img), "::/" + "/".join(parts[:i])], capture_output=True)
    t = os.path.join(d, "f"); open(t, "wb").write(data)
    subprocess.run(["mcopy", "-o", "-i", _mi(img), t, "::/" + path.strip("/")], check=True)
    return bytearray(rd(img))


def sd_read(image, path):
    d, img = _fsimg(image)
    r = subprocess.run(["mcopy", "-n", "-i", _mi(img), "::/" + path.strip("/"), os.path.join(d, "o")], capture_output=True)
    return rd(os.path.join(d, "o")) if r.returncode == 0 else None


def sd_ls(image, path="/"):
    d, img = _fsimg(image)
    return subprocess.run(["mdir", "-b", "-i", _mi(img), "::" + path], capture_output=True, text=True).stdout.split()


def sd_fsck(image):
    d, img = _fsimg(image)
    b = rd(img)
    if _mi(img) != img:                      # check the partition contents
        open(img, "wb").write(b[PART_LBA * 512:])
    r = subprocess.run(["fsck.vfat", "-n", img], capture_output=True, text=True)
    return r.returncode, r.stdout.strip().splitlines()[-1] if r.stdout else ""


def ring_log(m):
    """the RAM log ring of the image (always available, also without a card)"""
    s = m.syms
    return None


def led_summary(m, t0=0.0):
    ev = [e for e in m.led_log if e[0] >= t0]
    return "%d LED edges" % len(ev) + (", first %s last %s" % (ev[0], ev[-1]) if ev else "")


def go(m, insns_after=3000000, max_seconds=900, from_menu=False):
    """run a machine until something final happens:
       "menu"   the bootloader stays (main loop)          "reset:<why>"  watchdog reset / injected power cut
       "fwm"    firmware-main was entered and ran for insns_after instructions without a reset"""
    m.stop_at["handover"] = True
    if from_menu:                                  # a command given in the menu is running: wait for the hand-over / reset (10 s at most)
        t1 = m.t() + 10
        r = m.run(until=lambda: m.t() > t1, max_seconds=max_seconds)
    else: r = m.run(until=in_menu(m), max_seconds=max_seconds)
    if r == "until": return "menu"
    if r == "stop" and m.phase == "fwm":
        r = m.run(max_insns=insns_after, max_seconds=max_seconds, chunk=100000)
        return "fwm" if r == "insns" else r
    return r


def fw_state(m):
    """what the test firmware-main (emu/fwmdummy/dummy.S) recorded at RAM 0x20900000"""
    w = struct.unpack("<10I", m.mem(0x20900000, 40))
    return dict(entered=w[7] == 0x454E5452, r0=w[0], r1=w[1], cpsr=w[2], sctlr=w[3], sp=w[4], lr=w[5],
                confirm_returned=w[8] == 0x434F4E46, confirm_result=struct.unpack("<i", struct.pack("<I", w[6]))[0], loops=w[9])


def attempts(flash):
    """(attempts started, unconfirmed in a row) from the state block 0x0F0000, as main/bootloader/core/fwm.c reads it"""
    a = int.from_bytes(flash[0xF0000:0xF8000], "little"); c = int.from_bytes(flash[0xF8000:0x100000], "little")
    n = 0
    while n < 0x40000 and not (a >> n) & 1: n += 1
    streak = 0
    while streak < n and (c >> (n - 1 - streak)) & 1: streak += 1
    return n, streak


def bl_region_same(f0, f1):
    """the bootloader region without its state block is unchanged"""
    return bytes(f0[:0xF0000]) == bytes(f1[:0xF0000])


def run_tests(tests, name, argv):
    import json, time, traceback
    which = argv or list(tests)
    res = {}
    for n in which:
        t0 = time.time()
        try: r = tests[n]()
        except Exception: r = dict(error=traceback.format_exc()); r["pass"] = False
        r["host_seconds_total"] = round(time.time() - t0)
        res[n] = r
        print(("PASS " if r.get("pass") else "FAIL ") + n + " " + json.dumps(r, indent=1, default=str))
        sys.stdout.flush()
    os.makedirs(OUT, exist_ok=True)
    json.dump(res, open(os.path.join(OUT, "emu_%s_%s.json" % (name, "all" if not argv else "_".join(which))), "w"), indent=1, default=str)
    npass = sum(bool(r.get("pass")) for r in res.values())
    print("TOTAL %s: %d/%d passed" % (name, npass, len(res)))
    return 0 if npass == len(res) else 1
