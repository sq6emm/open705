#!/usr/bin/env python3
"""Which flash blocks does the STOCK SD updater write when given a .dat?  (model of stock FUN_2006dab0,
normal A/B path, 64 KiB differential writer FUN_20069af0 - see the 705 RE notes BOOTLOADER_RE.md §9)

    python3 tools/install_regions.py <file.dat>                                  (boot-stage check only)
    python3 tools/install_regions.py <file.dat> <current_flash_dump.bin> [A|B]   (slot the radio runs now)

  1. block 0 (boot stage)            <- body[0x000000:0x010000]        written only if different
  2. the INACTIVE slot (0x5F0000)    <- body[0x010000:0x600000]        per 64 KiB block, if different
  3. shared area 0xC00000+0x3C0000   <- body[0x600000:0x9C0000]        per 64 KiB block, if different
  4. marker block 0xBF0000           -> now selects the slot just written (if anything was written)
The slot the radio is running from is never written by this path."""
import hashlib, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from icom_rza1_decode import autokey_decode, derive_key, find_start
from ic_rza1_repack import _find_md5_region
TAG = b"SX4075 V0.10-000"


def model(dat, flash, running=None):
    raw = open(dat, "rb").read(); key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    da = _find_md5_region(raw, start); body, _ = autokey_decode(raw[start:da], start, key, iv)
    assert body[0x4F00:0x4F10] == TAG, "no tag in the .dat boot stage: updater would take the legacy path (NOT modelled, do not install)"
    if running is None: running = "B" if flash[0xBF0000:0xBF0010] == TAG else "A"
    tgt = 0x600000 if running == "A" else 0x010000
    diff = lambda fo, bo, n: [fo + i for i in range(0, n, 0x10000) if flash[fo + i:fo + i + 0x10000] != body[bo + i:bo + i + 0x10000]]
    return dict(running_slot=running, target_slot="B" if running == "A" else "A",
                boot_stage_blocks_written=[hex(x) for x in diff(0, 0, 0x10000)],
                boot_stage_md5_in_dat=hashlib.md5(body[:0x10000]).hexdigest(), boot_stage_md5_in_flash=hashlib.md5(flash[:0x10000]).hexdigest(),
                target_slot_blocks_written=len(diff(tgt, 0x10000, 0x5F0000)), target_slot_range="0x%06x..0x%06x" % (tgt, tgt + 0x5EFFFF),
                shared_blocks_written=[hex(x) for x in diff(0xC00000, 0x600000, 0x3C0000)],
                marker_after="tag (boot B)" if running == "A" else "erased (boot A)",
                running_slot_untouched=True, picture_area_untouched=True)


def model_untagged(dat, flash):
    """What the STOCK updater (firmware 1.40, FUN_2006dab0) writes when the .dat's block 0 does NOT carry
    the tag "SX4075 V0.10-000" at body 0x4F00 (its else-branch, decompile part_006.c:5759-5766), in order:

      0. pre-flight (before any write): model key / version in the first 0x80 decoded bytes of the main image
      1. FUN_20069a54(0): ERASE the 64 KiB block 0xBF0000, program 16 x FF (constant 0x20069C60) = nothing
      2. FUN_20069af0(file, 0, main_len - aux_len): flash 0x000000.. <- body[0:main_len-aux_len], per 64 KiB
         block, lowest address first, a block is erased + programmed only if it differs from the flash
      3. FUN_20069af0(file, aux_off, aux_len): flash aux_off.. <- body[main_len-aux_len:main_len], same writer
      4. container MD5 compared only now (after the writes); the marker is not written again
    main_len / aux_off / aux_len = u32 at file offsets 0x38 / 0x3C / 0x40 (705E140: 0x9C0000, 0xC00000, 0x3C0000).
    This is a MODEL written from the decompile - it is not ICOM's code running. Returns (flash_after, report)."""
    import struct
    raw = open(dat, "rb").read() if isinstance(dat, str) else dat
    key, _ = derive_key(raw); start, iv, _ = find_start(raw, key)
    da = _find_md5_region(raw, start); body, _ = autokey_decode(raw[start:da], start, key, iv)
    assert body[0x4F00:0x4F10] != TAG, "tagged block 0: the updater takes the A/B path (see model())"
    main_len, aux_off, aux_len = struct.unpack_from("<III", raw, 0x38)
    f = bytearray(flash)
    order = []
    f[0xBF0000:0xC00000] = b"\xff" * 0x10000; order.append("erase 0xbf0000")
    def writer(fo, bo, n):
        w = []
        for i in range(0, n, 0x10000):
            blk = body[bo + i:bo + i + 0x10000].ljust(0x10000, b"\xff")
            if bytes(f[fo + i:fo + i + 0x10000]) != blk:
                f[fo + i:fo + i + 0x10000] = blk; w.append(fo + i)
        return w
    w1 = writer(0, 0, main_len - aux_len)
    w2 = writer(aux_off, main_len - aux_len, aux_len)
    order += ["write 0x%06x" % a for a in w1 + w2]
    rep = dict(main_len=hex(main_len), aux_off=hex(aux_off), aux_len=hex(aux_len),
               range1="flash 0x000000..0x%06x <- body[0:0x%x]" % (main_len - aux_len - 1, main_len - aux_len),
               range2="flash 0x%06x..0x%06x <- body[0x%x:0x%x]" % (aux_off, aux_off + aux_len - 1, main_len - aux_len, main_len),
               marker_block_0xbf0000="erased first, left erased", blocks_written_range1=[hex(a) for a in w1],
               blocks_written_range2=[hex(a) for a in w2], order_head=order[:6],
               never_written=["0x%06x..0xbeffff" % (main_len - aux_len), "0x%06x..0xffffff" % (aux_off + aux_len)],
               container_md5_ok=hashlib.md5(raw[start:da]).digest() == raw[da:da + 16])
    return bytes(f), rep


AB_BOOT_MD5 = "6194af1bd0dd5d554b6526cf36b2088d"


def boot_check(dat):
    """boot stage carried by a .dat (no flash dump needed): is it the A/B stage?"""
    raw = open(dat, "rb").read(); key, _ = derive_key(raw); start, iv, boot = find_start(raw, key)
    return hashlib.md5(boot).hexdigest(), boot[0x4F00:0x4F10] == TAG


if __name__ == "__main__":
    import json
    if len(sys.argv) == 2:
        # python3 tools/install_regions.py <file.dat>   -> what happens to flash block 0 on a radio with the A/B stage
        m, tag = boot_check(sys.argv[1])
        print("boot stage in %s: md5 %s" % (os.path.basename(sys.argv[1]), m))
        if m == AB_BOOT_MD5 and tag:
            print("block 0: not written (same bytes as the A/B boot stage %s)" % AB_BOOT_MD5[:8])
        else:
            print("block 0: WOULD BE REWRITTEN - this file does NOT carry the A/B boot stage; do not use it at this step")
        sys.exit(0 if m == AB_BOOT_MD5 else 1)
    fl = open(sys.argv[2], "rb").read()
    r = model(sys.argv[1], fl, sys.argv[3] if len(sys.argv) > 3 else None)
    print(json.dumps(r, indent=1))
    print("block 0: " + ("not written" if not r["boot_stage_blocks_written"] else "WOULD BE REWRITTEN"))
