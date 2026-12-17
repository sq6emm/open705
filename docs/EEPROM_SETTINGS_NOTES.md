# Settings in the main board's EEPROM: research note (NOT IMPLEMENTED)

**Status: not implemented.** The owner decided on 2026-12-06 that the diagnostic firmware does not write settings
to the EEPROM. A complete implementation for the diagnostics existed for a few hours (block store, `cfg` console
command, `wlan connect` storing the network, tests) and was removed again; the diagnostics keep their settings in
`\OPEN705\WLAN.TXT` as before, and `i2c_write()` refuses the whole EEPROM bus. This note keeps what was found out,
for the later firmware-main.

**Evidence level: decompiled stock firmware 1.40 and emulator EEPROM images only. There is no EEPROM dump of a
real radio in this project; nothing here was checked on hardware.**

## 1. Device and addressing

| | |
|---|---|
| Device | RIIC0 (P1_0 / P1_1), 7-bit addresses 0x50..0x53, each 64 KiB with a 2-byte memory address, 256 KiB in all; consistent with two GT24C1024 (IC705, IC706): chip 1 = 0x50 / 0x51, chip 2 = 0x52 / 0x53 |
| Stock transfers | at most 64 bytes per transaction, never across a 64-byte logical page |
| Logical -> physical | `phys = (off & 0x3f) + ((off >> 6) & 1) * 0x20000 + (off >> 7) * 0x40`: even 64-byte logical pages on chip 1, odd ones on chip 2; control byte `0xA0 \| ((phys >> 17) & 0x3f) << 2 \| ((phys >> 16) & 1) << 1` |
| Stock routines | read `FUN_2005e3d8(off, buf, len)` (158 call sites), write `FUN_2005e464` (156), second read path `FUN_2005e698` -> `FUN_2005bbc4` (68), queued writes `FUN_2005f264` / `FUN_2005f1f4` -> `FUN_2005e8cc` (users `FUN_2005eab8`, `FUN_20076ca4`, `FUN_200df674`) |
| Register literals | exactly one RIIC0 literal (0xFCFEE000 at 0x2005c7c8, the driver) in a local copy of `main.application.bin` (base 0x20005000); none in `inputs/bootstrap_stock.bin` |

Sources (local RE notes, not published): `settings-store-eeprom-at24c-on-riic0.md` (its DAT bindings are
swapped: `DAT_20078a10` = 0x3FCC0, `DAT_20078a20` = 0x3D430), `adjust_mode.md`,
`main/diag/m_tx.c` (reads the adjust block with the formula above).

## 2. Stock layout (logical offsets) and checks

| Range | Use |
|---|---|
| below 0x3C800 | memory channels and setting blocks (0x355C0 len 0x2190, 0x37780 len 0x90B, 0x392C0 len 0x1099, 0x3A780 len 0x14C, 0x3AB80 len 0x1C7F); init flag at 0x355A1 must be 6 |
| 0x3C800 + b * 0x180, b = 0..7 | band slots, to 0x3D3FF |
| 0x3D400..0x3D43F | clone tail, `IcomCloneFormat3` at 0x3D430 |
| 0x3D440..0x3FB3F | no access found (but see TRV7 below) |
| 0x3FB40..0x3FB5F | housekeeping records, 8-bit sums in the 0x3FB47 / 0x3FB51 records |
| 0x3FB60..0x3FC6F | no access found |
| 0x3FC70 (16), 0x3FC80 (slot index), 0x3FC81 (4) | flags |
| 0x3FC85..0x3FCBF | no access found |
| 0x3FCC0, 0x3FCD0, 0x3FCE0 | model string `SX4075 V4.51-E00`, flags |
| 0x3FCF0..0x3FCFF | no access found |
| 0x3FD00..0x3FE93 | adjust / calibration block |
| 0x3FE94..0x3FF2F | no access found |
| 0x3FF30 / 40 / 50 / 70 | flags |
| 0x3FF80..0x3FFFF | chip-ID block: compared with ROM at boot; a mismatch rewrites the signatures AND the whole adjust block (calibration lost) - never touch |

- No checksum over the whole EEPROM, no scan, fill or erase at boot. Checks cover their own records only.
- CI-V clone and SD save / load cover logical 0..0x3C9BF (worst-case write end 0x3D43F). Resets write fixed ranges
  below 0x355C0.
- Logical 0x3E000..0x3E06F holds a `TRV7` record of the owner's own patched TRV firmware (livestate images;
  `build_trv32.py`: TRV_EEP = 0x3E000, TRV_LEN = 0x70): avoid.
- All emulator images at hand (the IC-705 QEMU machine's `eeprom_*.bin`, 256 KiB, physical order set0..set3) are blank
  (0xFF or 0x00) in logical 0x3E800..0x3FB3F; the model string maps to logical 0x3FCC0, which confirms the formula.

## 3. Candidate region and block design (as it was built and tested in the rig)

- Region: logical **0x3E800..0x3EFFF** = copy A on device 0x51, copy B on device 0x53, memory 0xF400..0xF7FF each
  (1 KiB per copy, one copy per chip). 4.9 KiB above the last stock write, 2.8 KiB below the next stock record,
  1.9 KiB above the TRV7 record.
- Copy: 16-byte header ("O7CF", version, 0, length u16, sequence u32, CRC-32 over header bytes 0..11 + text) +
  up to 1008 bytes of `key=value\n` lines. The valid copy with the higher sequence counts; a change is written to
  the other copy, pages that differ only, header page last, each page read back; written only when the text
  changes; a limit of changes per power-up; a single write routine that refuses every address outside the block.
- Review points worth keeping: a copy that cannot be READ while the other is not valid must not be treated as
  "empty" (the unread copy may be the valid one); erase the copy that counts last; reject tabs in values if the
  reader trims blanks.
- The removed implementation (sources, rig helper, tests, its document) is not kept in the tree.
- 20261216v04 (owner decision 2026-12-16: enlarge to 2 KB): the block is now logical **0x3E800..0x3F7FF** = memory
  **0xF400..0xFBFF** on 0x51 (copy A) and 0x53 (copy B), 2 KiB per copy (8 pages), up to 2032 bytes of text. It took
  the memory of the never-used state block V. The region still lies in stock's untouched range (it ends 0.8 KiB below
  the next stock record at 0x3FB40 = memory 0xFD80; ICOM's other data starts at 0xFD80 on 0x53 and 0xFE40 on 0x51,
  the calibration at 0xFE80); the radio reads all 0xFF in 0xF800..0xFBFF. Header version stays 1: a 1 KiB-era copy
  (length <= 1008, 0xFF after it) is a valid 2 KiB copy as it is. EEPORIG.BIN is still the same 4096 bytes (0xF400..0xFBFF
  of 0x51, then of 0x53).

## 4. Not proven

- Run-time index bounds of stock sites with a base below 0x3C800 (resolved by their constant base only). Four
  readers use the byte at 0x3FC80 without a clamp (`0x3C800 + b * 0x180`; stock stores 0..7; b = 21..26 would READ
  the candidate region).
- EEPROM access that does not go through the routines above (indirect / literal-free access not excluded
  exhaustively); firmware-update mode; other firmware versions; the stock bootstrap (no RIIC0 literal: bit-banged
  access on P1_0 / P1_1 not analysed); service tools that dump or rewrite the whole EEPROM.
- What a real radio holds in the region from the factory, and the state of the chips' write-protect pins.

## 5. Alternative for the network only

The CC3120 keeps connection profiles in its own serial flash (SimpleLink profile storage). That survives without
the main EEPROM and costs nothing in ICOM's address space, but holds only the network, not mode or time settings.
Not analysed further, not implemented.
