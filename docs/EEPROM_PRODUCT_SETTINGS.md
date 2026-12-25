# Product settings in the main EEPROM: what stock uses, the free block, restore, format

Status: design and evidence, 2026-12-09. **No firmware code was changed.** The product does not write the EEPROM yet
(API.md §6.4). This document answers the four questions behind owner decision D3 (PRODUCT_FW_PLAN §11): settings live
only in the EEPROM, ICOM's calibration is never written, and flashing an ICOM `.dat` must return the whole radio to stock.

Evidence labels:
- **[C]** code-verified. The decompile (local RE notes, not published; base 0x20005000) was checked against
  a local copy of the raw image `main.application.bin` with capstone. That image's md5 is 62fbe39f…, byte-identical
  to the main image decoded from `inputs/705E140.dat`.
- **[E]** emulator-verified.
- **[D]** from project docs only.
- **[S]** service manual schematic.

The analysis scripts are in the session scratchpad and are not kept in the tree. Section 1.7 describes them well
enough to re-run.

Short answers:

1. Stock 1.40 (and 1.41) never accesses EEPROM logical **0x3D470..0x3FB3F** while ICOM's own index data holds values
   stock itself writes. The open705 block **0x3E800..0x3EFFF** lies inside this range, and so does the proposed state
   block 0x3F000..0x3F7FF. The proof is a complete list of every EEPROM call site (§1).
2. Stock never reads the block (under the condition above), so whatever it holds is harmless to stock after a restore.
   An erase is **not required** for stock behaviour. As an option, "Full restore" puts the block's original factory
   bytes back (§2).
3. ICOM's SD updater and Restore ICOM leave the EEPROM alone. The sub-CPU application is **rewritten by stock main at
   every start-up** whenever the sub does not report "1.20-E00", whether or not an update is running. **[C][E]** A
   restore of ICOM's flash is therefore enough to return the sub to stock (§3).
4. The record format, wear budget and I2C write rules are in §4 and §5.

**Update 2026-12-10: the radio dump `out/radio2/eeprom_sblock_read.txt` does not show the block's content.** It was
read with a 1-byte memory pointer, so the chips received only one address byte. The block is therefore neither proven
used nor proven free on the real radio. The re-read is specified in §1.8. Until it is done and shows the block free,
the block stays **unconfirmed on hardware**, and writes stay disabled (`EEP_WRITE_ENABLE=0`).

---

## 1. Every EEPROM access of stock main 1.40

### 1.1 Device and addressing [S][C]

**The chips.** Two GT24C1024 parts (1 Mbit each) sit on RIIC0, net ECK/EDT, pins P1_0/P1_1, schematic p.85:
- IC705: A1 = GND, A2 = GND, so I2C addresses 0x50/0x51.
- IC706: A1 = H3R3V, A2 = GND, so 0x52/0x53.
- WP on both chips goes to GND, so **writes are not hardware-protected**.
- 2.2 kΩ pull-ups R715/R716.

**The device's address byte** is `1 0 1 0 A2 A1 A16 R/W` (GT24C1024 datasheet, Fig. "device address"). Addresses
0x54..0x57 (A2 = 1) belong to no device and get a NACK.

**ICOM's logical-to-physical mapping.** ICOM uses a 256 KiB logical space and splits it in 64-byte pages
(`FUN_2005c32c` at 0x2005c32c, bank bit `FUN_2005c324`, control byte `FUN_2005e2d4`):

```
phys    = (off & 0x3f) + ((off >> 6) & 1) * 0x20000 + (off >> 7) * 0x40
control = 0xA0 | ((phys >> 17) & 0x3f) << 2 | ((phys >> 16) & 1) << 1
```

Even 64-byte logical pages go to IC705 and odd ones to IC706. Each chip holds them contiguously, so one physical
256-byte page holds four logical pages of the same parity.

**Aliasing.** An even logical page at L ≥ 0x40000 lands on the same cells as the odd page L − 0x3FFC0. Odd pages at or
above 0x40000, and everything from 0x80000 up, select A2 = 1 and get a NACK. The open705 odd pages can therefore be hit
from logical 0x7E800..0x7F7FF only. No stock access goes there (§1.5).

### 1.2 The driver: the complete set of entry points [C]

| Routine | Role | Callers in the image |
|---|---|---|
| `FUN_2005e3d8` | read(off, buf, len), bit-banged, ≤ 64-byte runs that never cross a logical page | 148 BL + 10 B |
| `FUN_2005e464` | write(off, buf, len) through the RIIC0 mailbox `FUN_2005bb18` | 133 BL + 23 B |
| `FUN_2005e698` | read through RIIC0 `FUN_2005bbc4` | 66 BL + 2 B |
| `FUN_2005f264` / `FUN_2005f1f4` | queued read / write, served by `FUN_2005e8cc` → e3d8/e464 | only through the function-pointer table at **0x202e03bc** = {f1f4, e464, f264, e3d8}, used by `FUN_2005eab8` / `FUN_2005f02c` |
| `FUN_2005ea1c` | bit-banged logical write (`FUN_2005e994`). No index entry; found by disassembly | **no reference at all** (no BL, no literal): dead code |
| physical primitives `FUN_2005e2dc`, `FUN_2005e994`, `FUN_2005bb18`, `FUN_2005bbc4` | — | one caller each, all inside the driver above |

How completeness was checked:
- Every 4-byte word of the image was scanned for ARM B/BL targets equal to these routines, and for literal words equal
  to their addresses (Thumb +1 included).
- The bit-bang helpers (`FUN_2005d698`, `d0d0`, `bc8c`, `bd64`, `cad4`, `c3b4`) are called only from 0x2005bfc0..0x2005ea18.
- The image holds exactly one RIIC0 literal: 0xFCFEE000 at 0x2005c7c8.

The stock bootstrap (identical in 1.40 and 1.41, md5 9f97d000…) has no RIIC0 literal. Its only GPIO literals address
PPR8 and P10/PM10, not port 1 (0x000048b4..0x00004910).

### 1.3 Accesses at constant addresses [C]

The addresses were taken from the literal pools: the `DAT_` values were read from the image. Everything at or above
0x3C800 is listed:

| Logical range | Access | Code |
|---|---|---|
| 0x3C800 + b·0x180, b = 0..7 (to 0x3D3FF) | band-slot ring, see b in §1.4 | R `FUN_200603d4`, `2002da98`, `2002e41c`, `2002dfa4`, `2002d9a8`, `200d9ae8`/`dbbb4`/`dd70c`/`df26c`; W `FUN_200604d0` |
| 0x3D400..0x3D43F | clone tail | clone W/R `FUN_2002cf68` case 4, `FUN_2002c434`, `FUN_2002d8a4`/`d8f8` via `FUN_2002d860` |
| 0x3D430..0x3D43F | 16-byte signature | R `FUN_20077ee8`; W `FUN_20077c4c`, `FUN_20077c90` |
| 0x3FB40..0x3FB5F | housekeeping (0x3FB40 2 B, 0x3FB42..46, 0x3FB47 10 B, 0x3FB51 11 B, 0x3FB5C, 0x3FB5D, 0x3FB5F) | `FUN_2007b9bc`/`200785a8`, `201fbf60`/`201fee8c`, `2005f2d4..2005f38c`, `2005e518`/`e648`/`e954`, `2005e454`/`e4f4`, `2007b168`, `2005e710`/`e72c`/`e754`, `2005e774`/`e7a4` |
| 0x3FC70..0x3FC7F | flags | `FUN_20077e9c`, `20077c3c`, `20077ca0` |
| 0x3FC80 (1 B) | band-slot index b | R as above; W only `FUN_200604d0` (0x200605f4) |
| 0x3FC81..0x3FC84 | 4 B | `FUN_2009838c`, `2009839c` |
| 0x3FCC0..0x3FCCF | "SX4075 V4.51-E00" (7 B "PartialVFO" variants) | R `FUN_20077d30`/`e04`/`e50`/`f94`; W `20077c2c`/`c60`/`c70`/`c80` |
| 0x3FCD0..0x3FCD5, 0x3FCE0..0x3FCEF | identity | R `FUN_2007b10c`; W `20077cb0`, `2002cd78` (window 0x3FCD0..0x3FCD6) |
| 0x3FD00..0x3FE93 | **adjust/calibration (0x194 B)** | R `FUN_200068f8`; W `FUN_20007d24` (offset = changed-byte position in the 0x194-byte buffer, so the maximum is 0x3FE93) |
| 0x3FF30..0x3FF7F | flags/identity | `FUN_2008d034`/`d964`, `20077cc0`, `2007b9e4`, `20077cd0`, service window 0x3FF50..0x3FF70 (`FUN_2002cc54` via `2002cd78`) |
| 0x3FF80..0x3FFFF | **chip-ID block (128 B)** | R `FUN_20077ce0`; W `FUN_20077c1c` |

Below 0x3C800, the settings blocks come from the persistence table at ROM 0x202de924, five entries:
- 0x355C0 / 0x2190
- 0x37780 / 0x90B
- 0x392C0 / 0x1099
- 0x3A780 / 0x14C
- 0x3AB80 / 0x1C7F, which ends at 0x3C7FF

Below those lie the memory channels, GPS memories and similar areas, from 0 to about 0x355BF.

**No constant-address access touches 0x3D440..0x3FB3F.**

### 1.4 Accesses at variable addresses: each class bounded [C]

All 59 R, 59 W and 20 R2 call sites whose offset is computed fall into one of four classes:

**A. Bounded by the code** (loop counter, clamp or type width). Worst-case end address:

| Code | Worst-case end |
|---|---|
| `FUN_2002e250` (0x368EB + i·0x6C + j·0x24, i < 15, j < 3) | 0x36F0B |
| `FUN_2002e118`/`2002dfa4` (0x36F54 + i·0x24, i ≤ 10) | 0x370DF |
| `FUN_2004e64c`/`2004e730` (table index clamped 0..4, offset < len) | 0x3C7FF |
| `FUN_20068c10`, SD settings load: writes 0.. min(len, 0x355C0) in 1 KiB chunks, only where the bytes differ | 0x355BF |
| SD settings readers `FUN_200d602c`, `200d90d4`, `200d9ae8`, `200dbbb4`, `200dd70c`, `200df26c` (slot clamped `if (7 < b) b = 0`) | 0x3D3FF |
| `FUN_2005eab8`/`2005f02c` (byte index into 0x309F5 / 0x3173D / 0x32935 tables) | below 0x3C800 even with index 255 |
| `FUN_2002ddb0` (0x36629/0x3662B/0x3662D) | constants |

**B. Host or file data, clamped by an explicit check.**
- *CI-V clone write* (`FUN_2002cf68` case 4):
  - The frame is rejected if `addr + len − 1 > 0x3C9BF` (literal 0x2002c594) or `len > 0x40`.
  - Addresses map as follows: below 0x3C800 unchanged; 0x3C800..0x3C97F → plus slot·0x180; 0x3C980..0x3C9AF →
    0x3D400; from 0x3C9B0 → 0x3D430.
  - Maximum write end: **0x3D43F**.
- *Clone/SD read* (`FUN_2002c434`, `2002d8f8`, the same map `FUN_2002d860`): maximum **0x3D46F**, whatever the window.
- *Service windows* (`FUN_2002cc54`): [0x3FF50, 0x3FF70] or [0x3FCD0, 0x3FCD6], end-checked.
- *SD CSV import* (`FUN_2003a4b8`, `FUN_20039024`, sites 0x200390f4..0x200391d0, 0x200397ac, 0x2003989c, 0x20039c38):
  - Entry counts are bounded by the parser: `param_6 < 300` for type 5 (0x32C19 + 300·0x22 = 0x353F1), and capacity
    field +0x2C08 (300) for GPS entries.
  - Maximum write end: 0x353F0.
  - Residual: field +0x2C08 is set as `300 − (a − b)` at decompile part_003.c:7674, and an underflow there was not
    excluded.

**C. Indexed by ICOM's own stored data.** These reach the block only if ICOM's records hold a value that stock never
writes:

| Index source | Sites | Values that would reach 0x3E800..0x3EFFF (0x3F7FF with the state block) | What stock itself writes |
|---|---|---|---|
| band-slot byte b = EEPROM[0x3FC80], **read without a clamp** | `FUN_2002da98`, `2002e41c`, `2002dfa4`, `2002d9a8` (0x3C800/0x3C84E/0x3C84A/0x3C8BC + b·0x180) | b = 21..26 (21..31); aliased b ≈ 176..187 | 0..7 only. The RAM index is clamped in `FUN_200603d4` and wrapped `if (7 < b+1) b = 0` in `FUN_20060454`; `FUN_200604d0` writes that RAM value to 0x3FC80. This is a wear ring over 8 slots |
| memory-channel link value v (u16 from block 0x355C0 / table 0x206c0e24) | `FUN_2009b3f4` (v·0x53, v·0x53+0x43) used by `2002dbfc`, `2009bbe8`, `2009c07c`, `2009ef94`, `2003ad58`, `2009b464` | v = 3084..3109 (3133) | < 500 (0xA21C = 500·0x53). The 500-entry flag table at +0x106D implies the same |
| u16 index from block 0x3AB80 (+0x1527) | `FUN_2010ddd0`, `2010de3c`, `2022668c` (0x2F703 + v·0x10) | v = 3856..3983 | < 300 (0x12C0/0x10) |

The only ways to get such values into ICOM's area are a corrupt EEPROM, or clone/SD data that is itself corrupt. In
that state stock reads garbage wherever the index points, and our block is no worse than any other cell.

**D. Record accessors indexed by a parameter.** For these, a computed index would have to exceed its table by a large
factor:

| Base + stride | Index needed to reach 0x3E800 | Table size |
|---|---|---|
| 0xA60F + p·0x29 | p ≥ 5206 | 5 |
| 0xA6DC + p·0x16 | p ≥ 9694 | 5 |
| 0xA368 + p·0x1B (including the `ubfx #2,#5` sites, p ≤ 31) | p ≥ 7931 | 25 |
| 0xAA0F + i·0x34 | i ≥ 4085 | 2500 |
| 0x2EA3B + p·0x10 | p ≥ 4059 | 50 |
| 0x2ED5B + p·0xC | p ≥ 5346 | 6 |
| 0x2EDA3 + u·8 | u ≥ 8010 | 300 |
| 0x32BB5 + (p−1)·0x14 | p ≥ 2410 | 5 |

Their callers were not traced one by one. This is a residual of the static proof (§1.6).

### 1.5 Result

| Logical range | Stock 1.40/1.41 |
|---|---|
| 0x00000..0x3D46F | used |
| **0x3D470..0x3FB3F** | **no access, under the conditions of §1.4 C** |
| 0x3E000..0x3E06F, inside that range | `TRV7` record of the owner's patched TRV firmware (EEPROM_SETTINGS_NOTES §2). Not stock, but it may be on the radio: avoid |
| 0x3FB40..0x3FFFF | used. Contains calibration 0x3FD00..0x3FE93 and the chip-ID block 0x3FF80..0x3FFFF |

**Chosen block: 0x3E800..0x3EFFF (settings, S).** Optional state block: **0x3F000..0x3F7FF (V)**.

In physical terms:
- S = IC705 (0x51) memory 0xF400..0xFBFF and IC706 (0x53) memory 0xF400..0xFBFF (20261216v04, owner-approved: 2 KiB per copy;
  0xF400..0xF7FF = 1 KiB before - a copy of that era loads unchanged, the length is in its header).
- V = memory 0xF800..0xFBFF on both chips: never enabled, given to S in 20261216v04 (the rows about V below are history).

Neither shares a 256-byte physical page with stock data or with TRV7:
- nearest stock cells: 0x3D43F, which is memory 0xEA3F on 0x51/0x53, and 0x3FB40, which is 0xFD80 on 0x53;
- TRV7: memory 0xF000..0xF03F.

So no stock page write can disturb our cells either.

Factory/reset paths are covered by construction, because the list above holds every write site in the image,
whichever path calls it:
- full reset `FUN_2007a1b0`;
- partial `FUN_2007a180`;
- menu reset dispatch `FUN_2007a1fc` (cases 3/5);
- boot validators `FUN_2007b168`;
- chip-ID mismatch rewrite `FUN_20077c1c`;
- memory clear `FUN_2003a4b8` (0, 0xA21C);
- SD load `FUN_20068c10`.

None of them writes above 0x3D43F except the fixed records from 0x3FB40.

### 1.6 Firmware 1.41 [C, structural]

`main.application.bin` of the decoded stock 705E141 (local copy; md5 f0936fc5…):
- the driver entry points are at identical addresses (RIIC0 literal also at 0x2005c7c8);
- the physical primitives have one caller each, as in 1.40;
- the multiset of (routine, constant offset) over all call sites to e3d8/e464/e698 is **identical** to 1.40, and the
  variable-site counts are the same (59/59/20);
- the persistence table (moved to 0x202deb5c) has the same five entries;
- the clone bounds 0x2002c594..0x2002c5a4 and the SD-load limit 0x355C0 are byte-identical.

Not repeated for 1.41: the per-site bound reasoning of §1.4 (the code shifted).

### 1.7 Not proven / residuals

- Class D callers (above), and the +0x2C08 arithmetic in the CSV import.
- An access that bypasses the driver: no second RIIC0 literal exists, but a computed-address or port-1 bit-bang outside
  the driver was not ruled out exhaustively.
- What a real radio holds in 0x3E800..0x3F7FF today, and whether a TRV7 record sits at 0x3E000 on it. The 2026-12-10
  dump does not answer this (§1.8).
- No emulator run with a canary-filled block was done. The run that would show it: on :8099, an EEPROM image with
  0x3E800..0x3F7FF = a pattern, then boot, full reset, partial reset, ICOM menu "All Reset", SD save/load and a CI-V
  clone. Check the block is unchanged and the RIIC trace never addresses it.
- Method, to re-run: capstone xref over the image for BL/B/literals to the routines in §1.2. The decompile call-site
  extraction substituted `DAT_` values from the image. Binary sites outside the decompile's function bodies
  (0x2002c1b4, 0x20038f8c, 0x200390f4, 0x20039188, 0x200391d0, 0x200397ac, 0x2003989c, 0x20039c38, 0x200c9284,
  0x200e6a6c..0x200e6b10, 0x201fb99c) were read from disassembly.

### 1.8 Real-radio read of 2026-12-10: why it does not show the block, and the re-read needed

**What the dump shows.** `out/radio2/eeprom_sblock_read.txt` has 256 lines `i2c 0 rd <51|53> reg <f400..fbf0>: <16 B>`.
The command was the diag console's `i2c rd <ch> <addr> <reg> <n> [reglen]` (`main/diag/m_dbg.c:7`, line 162).
- **Without the trailing `2`, `reglen` is 1.** `i2c_read()` (`main/drivers/i2c.c`) then sends one pointer byte, `(uint8_t)reg`:
  0x00, 0x10, … 0xF0.
- The GT24C1024 takes a 2-byte address, so it received only the high address byte. Each line therefore came from
  memory `(reg & 0xFF) << 8 | (whatever the chip's address counter held)`, not from 0xF400 + n.
- The data proves this:
  - Apart from the first two reads, every line equals the line 0x100 further on, on both devices. For example,
    51/f410 = 51/f510 = … = 51/fb10, and every `…00` line reads FF.
  - The text ("Los Angeles", "California", "05,DSTAR*") fits ICOM's D-STAR repeater list. In §1.3 terms that list sits
    at logical 0x1A7F7..0x2A5DE (`FUN_200393dc`, read 65000 bytes), i.e. device 0x51/0x53 memory 0x0000..0x52FF. That
    matches high address bytes 0x00..0x50.
- Earlier correct reads on radio 1 used the trailing `2`: `out/radio1/rx_3.txt:183`, `i2c rd 0 0x53 0xFF3A 6 2`, which
  is logical 0x3FE7A in the adjust block.

**(1) Mapping, re-checked [C].** From the raw instructions:
- `FUN_2005c32c` at 0x2005c32c: `ubfx r1,r0,#6,#1; lsr r2,r0,#7; lsl r1,#17; and r0,#0x3f; add r1,r1,r2,lsl#6; add r0,r1`.
- Control bytes 0xA0/0xA1 in `FUN_2005e2d4` and its read twin (part_005.c: `… >> 0x11 & 0x3f) << 2 | (… >> 0x10) << 1 | 0xa1`).

So logical 0x3E800 → phys 0x1F400 → device **0x51** (IC705, A16 = 1, the upper 64 KiB), memory **0xF400**. Logical
0x3E840 → phys 0x3F400 → device **0x53** (IC706, upper half), memory 0xF400. The question was right that 0x51/0x53
are the upper halves of the two chips, and that is what the mapping says.

The re-read should begin with two checks of the mapping against records whose content is known:

| Logical | Device / memory | Expected |
|---|---|---|
| 0x3FCC0 (magic) | 0x53 / 0xFE40 | `SX4075 V4.51-E00` (or the stored variant) |
| 0x3D430 (format signature) | 0x51 / 0xEA30 | an `SX4075 …` string |

**(2) Stock code.** The dump does not contradict §1.3–§1.4, because it did not read the block. No stock code path
targets 0x3E800..0x3F7FF (§1.5).

**(3) The re-read (read only).** Use the trailing `2` and 32 bytes per command:
```
i2c rd 0 0x53 0xFE40 16 2          # check: "SX4075 V4.51-E00"
i2c rd 0 0x51 0xEA30 16 2          # check: SX4075 signature
i2c rd 0 0x51 0xF400 32 2          # then 0xF420, 0xF440 ... 0xFBE0  (S + V on IC705, 64 commands)
i2c rd 0 0x53 0xF400 32 2          # then 0xF420 ... 0xFBE0           (S + V on IC706, 64 commands)
i2c rd 0 0x51 0xF000 32 2          # optional: 0xF000..0xF3E0 on both, the TRV7 neighbourhood (logical 0x3E000..0x3E7FF)
i2c rd 0 0x53 0xF000 32 2
```

**Decision rule:**
- If S and V read all 0xFF (or all 0x00), or hold anything that is clearly not an ICOM structure, the block stands as
  designed. Its original bytes go to `EEPORIG.BIN` (§2).
- If it holds structured data, the fallback is the largest window in the gap 0x3D470..0x3FB3F that reads blank on this
  radio. On each chip that gap is memory 0xEA40..0xFD7F (0x51) and 0xEA40..0xFD9F (0x53); I would also ask for those
  ranges. Choose 256-byte pages that lie wholly inside it, outside TRV7 (memory 0xF000..0xF03F), and that read blank.

The diag console's default `reglen = 1` on the EEPROM bus is a pitfall for later reads. A future change could make
channel 0 addresses 0x50..0x53 default to 2. That is not done here: no code changes.

## 2. Is an arbitrary block content tolerated after a restore?

**Proof.** By §1 no stock code path reads the block. Stock's behaviour is a function of the EEPROM cells it reads. So
any content of 0x3E800..0x3F7FF leads to the same stock behaviour, with one exception: a radio whose ICOM index data
holds values stock never writes (§1.4 C). In that exception stock is already reading wrong cells, and the result is
undefined with or without our block.

Two more points close the argument:
- The ICOM validators (`FUN_2007b168` → `FUN_200991fc`, `FUN_20077d30`, `FUN_2002d580`, `FUN_20077ee8`, and the
  chip-ID compare `FUN_20077ce0`) read only fixed records outside the block. Our data cannot trigger a factory reset or
  a calibration rewrite.
- No checksum covers the whole EEPROM. The 16-bit sum in `FUN_20065420` covers a RAM image of ICOM's own blocks.

**Consequences for "Full restore":**
- Not needed: erasing the block for stock behaviour.
- For byte-exact stock: the factory content of the block is unknown. The emulator images hold 0xFF or 0x00 there; the
  real radio was never read. So:
  1. Before the first-ever write, the RT-core reads S and V on both chips (4 KiB) and saves them to
     `\OPEN705\EEPORIG.BIN`. It also stores the CRC-32 of those bytes as key `eeporig` in S.
  2. "Full restore to ICOM" offers an optional last step: write `EEPORIG.BIN` back, or 0xFF if the file is missing.
     This is the only step that needs our firmware, and it runs before Restore ICOM. Skipping it changes nothing for
     stock.

## 3. What the ICOM `.dat` path rewrites, and the sub-CPU

Main 1.40, base 0x20005000. Every point below is code-verified [C] unless marked otherwise.

**ICOM SD updater `FUN_2006dab0`, with checks in `FUN_2006c708`:**
- QSPI: 64 KiB blocks, written only where the bytes differ (`FUN_20069af0`):
  - block 0 (bootstrap);
  - the **inactive** slot (0x10000 or 0x600000, length 0x5F0000, selector byte 0x2038089d);
  - the constant/font region 0xC00000 + 0x3C0000;
  - the marker at 0xBF0000.
- IC553 DSP/FPGA image (`FUN_2006a218`): only if component versions differ (0x203802D8).
- WLAN (`FUN_2006ab5c(…, 1)`): only if its version differs (0x203802D9).
- Sub-CPU: only if 0x203802D7 is set, meaning the sub's version ≠ the `.dat` header sub version "1.20-E00". It then runs
  `FUN_2006b78c` with aux1/aux2 taken from the file.
- **EEPROM: not written.** A call-graph walk from 2006dab0, 2006c708, 2006b78c, 2006c1f4, 2006c2bc and 201211b4 reaches
  no EEPROM routine. The same walk from `FUN_2007b168` does reach them. Calls through function pointers are not covered
  by this walk.

**Sub-CPU at every start-up:**
- `FUN_201211b4` asks the sub for its version.
- `FUN_2006c1f4` sets flag 0x203802D7 when all of these hold:
  - the running slot's aux table at 0x18262000 (or 0x18852000) is non-zero;
  - the first version ≠ "1.20-E00" (compared at 0x2006c28c);
  - the second ≠ "0.00-000" (0x2006c2a4). "0.00-000" means the sub never answered.
- `FUN_2006c2bc` (in `FUN_2007a1fc`) then reprograms the sub from the copy of aux1/aux2 **in the main flash slot**:
  `FUN_2006b78c`, pulse SCRES, read the versions again.

The comparison is against a string built into main, so it runs **always**, not only during an update. 1.41 holds the
same code at 0x2006c21c, and aux2 is identical in every E `.dat` from 1.10 to 1.41 (md5 2aaab4ad…).

**Against our sub firmware 2.11 [C][E]:**
- Our sub reports "O.70-5D1" / "2.11-D01" and accepts `FB A2` into ICOM's boot block, which is intact (CRC-32 of
  0x0000..0x1FFF = 0f92c1c0, the same as before our install, out/radio2/log_after_subdiag.txt:174).
- Version step: the pointer at 0x0800FFF4 gives "0.00-000".
- Emulator run of stock 1.40 with our 2.11:
  - the screen showed "Updating SUB CPU firmware. Please wait for 4sec.";
  - the sub flash ended byte-identical to aux2, with the boot block untouched;
  - versions then read "1.20-E00" / "1.01-E00", and the VFO screen came up.
- Not tested: a power cut during that rewrite. By code, the next start retries.

**ICOM's SD updater is not reachable today.** Flash 0x000000 holds our bootloader. The path is: bootloader "Restore
ICOM", which writes all 16 MiB including ICOM block 0 and both slots with the aux table [D: BOOTLOADER.md, emulator
test_restore]. ICOM 1.40 then starts and rewrites the sub by itself.

**Not restored by any ICOM path:**
- the STM32 data-EEPROM word 0x08080000, which our sub self-test may have used as a counter. ICOM's sub never reads it
  [D: PARITY.md];
- our EEPROM block (§2: harmless).

**Answer: Restore ICOM alone returns the radio to stock in behaviour.** Main, bootstrap and fonts come back; the sub
comes back at the first start; the EEPROM keeps ICOM's data, because we never wrote it. The optional steps are:
- `subflash icom` beforehand, so the sub's restore does not depend on stock's start-up rewrite;
- the `EEPORIG` write-back of §2.

Docs to correct:
- PRODUCT_FW_PLAN §6.5 and STATUS ("not shown"): answered here.
- HW_INVENTORY §3: "0.00-000" means "no answer", in which case nothing happens; "0.01-000" means "link, no report", in
  which case the rewrite happens.

## 4. Record format

### 4.1 Part, endurance, page size

GT24C1024, datasheet rev. C9 of Aug. 2025 (Giantec, <https://www.giantec-semi.com/uploads/pdf/250408/gg/GT24C1024_DS.pdf>,
features p.1 and §5.9.2):
- endurance **1 million cycles**, data retention 100 years;
- **256-byte page**, page write up to 256 bytes;
- the byte address wraps inside the page ("If a byte address is incremented from the last byte of a page, it returns to
  the first byte of that page");
- tWR = 5 ms max.

Endurance is counted per write cycle of a page. A write of 1 byte costs the page one cycle, the same as a write of 256
bytes. So we write whole 256-byte physical pages, aligned, one write cycle each. (Stock writes in 64-byte runs. That
does not concern us, because we use our own pages.)

### 4.2 Layout (physical addressing; the logical equivalents are in §1.5)

| Block | IC705 0x51 | IC706 0x53 | Contents |
|---|---|---|---|
| S, settings | mem 0xF400..0xFBFF = copy A (8 pages; 4 before v04) | mem 0xF400..0xFBFF = copy B (8 pages; 4 before v04) | user settings, `key=value` text |
| V, state (never enabled; its memory belongs to S since v04) | mem 0xF800..0xFBFF = slots 0..3 | mem 0xF800..0xFBFF = slots 4..7 | VFO, band stacks, last AF; one 256-byte record per slot |
| H, hot ring (fw 20261221v87, inside S) | every page of S above copy A's text: slots 0, 2, .. 12 = mem 0xFB00, 0xFA00 .. 0xF500 | every page above copy B's text: slots 1, 3, .. 13 = mem 0xFB00 .. 0xF500 | the hot keys `rstate`, `pmrch`; one 256-byte slot per page |

**Hot ring H (fw 20261221v87).** Owner: "the state kept about 2 s after the last change, as stock ICOM does" (stock commits its
VFO record 1.3..1.5 s after the last change, with no copy, no CRC and no sequence: docs/ICOM_STATE_MEMORY.md). H lives in the pages
of S that the text of a copy does not use, so the text keeps its full 2032 bytes; a longer text simply leaves fewer slots
(14 with a text of up to 240 bytes, 8 with up to 1008, 0 above 1776 on both chips). Slot i is on chip A (i even) or B (i odd),
page 7 − (i >> 1). A slot:

| Offset | Size | Field |
|---|---|---|
| 0 | 16 | header as above, magic "O7HS", version 1, flags 0, length = 4 + payload (≤ 240), sequence = ring sequence (+1 per slot commit), CRC-32 over header bytes 0..11 and the `length` bytes after the header |
| 16 | 4 | tseq: the text sequence current when the slot was written |
| 20 | ≤ 236 | the hot lines, `rstate=...\npmrch=...\n` (the same text as in the copy) |
| .. | | 0xFF |

- **Commit:** one page write into the next usable slot after the newest (they alternate chips), ACK polling, read back. Never
  closer than 2 s; 1.5 s after the last hot change, at the latest 5 s after the first one not yet in. Not counted against
  the 32 commits. Before EEPORIG was ever saved, or with no usable slot, the change goes with a text commit instead.
- **Every text commit still carries the hot lines** (they stay in the text) and writes only the pages its text needs, so it never
  touches a slot above its text.
- **Start:** the valid usable slot with the highest ring sequence; it is taken when its tseq ≥ the current copy's sequence,
  otherwise the text's lines are (a text commit came after it). A torn slot write fails its CRC: the slot before it, on the
  other chip, is current.
- **Migration / downgrade:** v86 and older read only the text (the pages above its length are never looked at) and overwrite
  the slot pages with 0xFF when they commit, which only empties the ring. A v86 store has no valid slot: v87 takes the text's
  lines and writes the ring once.

Each copy (S) or slot (V) begins with the 16-byte header of API.md §6.1 (`struct o705_eep_cfg_hdr`), little-endian:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic "O7CF" (S) / "O7ST" (V) |
| 4 | 1 | format version = 1 |
| 5 | 1 | flags: bit 0 = "eeporig saved"; others 0 |
| 6 | 2 | payload length n: S ≤ 2032 (≤ 1008 before v04), V ≤ 240 |
| 8 | 4 | sequence: +1 per commit, compared in serial-number arithmetic (`(int32_t)(a−b) > 0`) |
| 12 | 4 | CRC-32 (zlib/IEEE, as in BOOTLOADER.md) over header bytes 0..11, then the n payload bytes |

The bytes after the payload are 0xFF, so a commit rewrites only the pages it uses.

**A copy is valid when** the magic matches, version = 1, n is in range and the CRC matches. The current copy is the
valid one with the higher sequence.

**Reading rules:**
- A copy that cannot be read (NACK or timeout) is "unknown", not "empty". If the other copy is not valid, report
  "settings unreadable" and do not write. The unreadable copy may be the valid one.
- If neither copy is valid and both were read: use the built-in defaults and show a banner.

**Commit for S** (power-fail safe):
1. Build the new text.
2. If it equals the current text: do nothing.
3. Otherwise write it into the **other** copy with sequence + 1: payload pages 1..3 first (only those that differ from
   what is already there), page 0 last, because it holds the header.
4. Read back every page. If a page reads back wrong, stop; the old copy stays current.

A power cut at any point leaves the old copy valid, because the new one fails its CRC until page 0 is written.

**Commit for V:** write the next slot in the order 0,4,1,5,2,6,3,7, which alternates the chips. The newest valid slot
wins.

**Payload rules:**
- S: ASCII 0x20..0x7E plus `\n`, one `key=value` per line; no tabs, no CR.
- The first line is `cfgver=1`.
- Unknown keys are kept, as RADIO.CFG does today.
- The RT-core treats values as opaque, apart from the keys it owns (API.md §6.2).

### 4.3 Key set (S)

The S keys are RADIO.CFG's managed keys (`main/diag/m_settings.c:592`), grouped like the MENU groups (`grp_name`, line 29),
plus the product additions of PRODUCT_FW_PLAN §4.2:

| Group | Keys |
|---|---|
| Display | `bl`, `theme`, `home`, `uiset`, `keys`, `aa` |
| Audio | `af`, `mute`, `aflimit`, `usbaf` |
| Receiver | `agc`, `step`, `dialdiv` (RT-core owned), `autostart`, `runall`, `adcprime`, `restart` |
| Scope | `scope3d`, `scopeauto`, `wfmap`, `range`, `wfspeed`, `speed3d`, `scopeacc`, `smooth` |
| Meters | `meterstyle`, `meterdyn`, `meter`, `pep`, `smeterdbm` |
| Transverters | `xvtr1`..`xvtr4` (20261218v30: `v2,name,IF,RF,LO error,TX delay,power limit` on one line; the old name, RF lo/hi, IF, LO error, power line still loads) |
| DIGI (2026-12-18) | `dgq65`: the DIGI screen's Q65 period and submode, `15A`..`15C`, `30A`..`30D`, `60A`..`60E` (default `60A`); written by `main/firmware/app/dgview.c` on every change, asked for at the first DIGI entry (taken back by `dgv_load_key` once `menu.c` set_load_key passes it unknown keys) |
| System | `dsp`, `dspcrc`, `fpga`, `fpgacrc` (Service only), `cfgver`, `eeporig` |
| WLAN (M4, RT-core owned) | `wlan`, `wlanssid` (≤ 32), `wlanpass` (≤ 63; `SETTINGS_GET` answers `***`), `wlansec`, `wlanport`, `wlanctrl`, `wlanptt`; `wlanstat` read only, never stored |
| Bluetooth (M4, RT-core owned) | `bt`, `btname` (≤ 16), `btpin` (≤ 16 digits; `***`), `btctrl`, `btptt`; `btstat` read only, never stored |
| Power / Time / Transmit (product) | charger manager on/off and pack type (RT-core owned), low-battery action, power save, time zone/source; TX power and timeout (M2). The TX-ban state and protection thresholds are **read-only** and never stored as writable keys |

Calibration (S-meter `smcal[]`) stays built in. Bands/Stacks live in V, not S.

Estimated size: about 38 lines of ≤ 16 bytes plus 4 transverter lines of about 48 bytes, so roughly 800 bytes. That
fits the 1008 limit, but with little margin. If it overflows: SETTINGS_PUT returns `ENOSPC`, and the remedy is to
shorten the keys or move the transverters into V. Never spill outside the block.

Measured (M4, emu/fw/test_fw_wlan.py `budget`, 2026-12-16): every key of the application at its longest plus the WLAN and
Bluetooth keys at their longest = **1004 of 1008 bytes** (`eeporig` included). The WLAN keys take at most 171 bytes, the BT keys
69, the four transverter lines at their extreme values 224. A new key needs room first.

20261216v04 (block S 2 KiB): the same measurement with the access-point keys added (`wlanapssid` 32, `wlanappass` 63,
`wlanapsec`, `wlanapch`) = **1150 of 2032 bytes** - over the old 1008, which is why S grew; 882 bytes spare.

**V payload (binary, version 1, ≤ 240 bytes):**
- VFO A and B: u32 Hz, u8 mode, u8 filter;
- the last register of each of the 15 bands: 6 bytes each;
- last AF, last band, flags.

### 4.4 Wear budget

| Rule | Value |
|---|---|
| S writes | only on an explicit change (MENU exit, SETTINGS_PUT, IMPORT); at most 32 commits per power-up (then `EBUSY`, kept in RAM until the next start) |
| S pages per commit | ≤ 4, alternating copies |
| Example | 20 changes a day is about 10 cycles a day on the worst page, which takes about 270 years to reach 10⁶ |
| V writes | at power-off, low-battery shutdown, and at most once per 60 s while something changed (API.md §6.2) |
| V spread | over 8 pages |
| V worst case | 24 h/day with a change every minute: 1440 commits a day → 180 cycles per page a day → about 15 years |
| V typical | 4 h/day: 240 a day → 30 per page → about 90 years |
| No write | below a battery threshold set by the RT-core power manager, or while the TX state machine is active |
| Wear display | the sequence numbers act as wear counters, shown under System |
| H (hot ring, v87) | one page per commit, at most 1800 an hour (2 s apart), spread over N usable slots (N = 8 with a text ≤ 1008 bytes). Source: GT24C1024 data sheet rev. C9, features p.1, "Endurance: 1 Million cycles". N = 8: continuous tuning (a commit every 5 s) = 90 cycles a page an hour → 11,100 h (3.8 years at 8 h a day of a dial that never rests); worst pattern (a commit every 2 s) = 225 an hour → 4,400 h; tune-and-listen (one a minute) = 7.5 an hour → 133,000 h. The ring sequence is the counter (console `state`) |

### 4.5 The compact stored form (fw 20261222v92)

Owner 2026-12-22: shrink the settings text in block S so the hot ring (4.2, H) gets more slots. On the owner's radio the text of v91 was
1652 bytes (7 of 8 pages): 2 slots. Since v92 what is **stored** is shorter; the **RAM text** (what `SETTINGS_GET` / `PUT`, the application
and the modules see) never changes its form (long keys, every value put). Code: `main/firmware/rtcore/eepcfg.c` (`compact()`, `expand()`,
`mig_check()`), the tables in `main/firmware/rtcore/eepcfg_keys.h`, tests `emu/fw/test_fw_state.py compact_*`
(reference implementation in `emu/fw/test_fw_settings.py`).

Four steps, each checked line by line when a text is written (the line is stored in the short form only if it expands back to exactly
the same line, else as it is):

1. **Short keys** (`KEY_TABLE`): `bl` = `Bl`, `wlanssid` = `Wi`, `mycall` = `Mc`, ... A code starts with an upper-case letter (a long key is
   `[a-z0-9_]` only: no collision); `rstk<N>` (N = 0..99) = `K<N>`. A key in neither list (a newer image's, a line without `=`) is kept as it is.
2. **Defaults are not stored** (`DEF_TABLE`): a line `key=value` whose value is the built-in default of the application
   (`bl=60`, `theme=day`, `step=100`, `xvtr1=v2,XVTR1,0,0,0,0,0`, ...) is left out; a missing key is the default (menu.c
   `set_load_key`: "key= = not stored: the default stays"). Only keys whose load is a plain application variable are in the table, not the
   ones that call into the RT-core on load (`cw*`, `eq*`, `ssbbw`, `cessb` = `Ce`, `cessblvl` = `Cd` (20261225, issue 12), `micgate`, `pmrtx`, `dialdiv`, `widespan`: stored as before, only the key is
   short), and not the module keys (`wlan*`, `bt*`, `mycall`, ...). MENU "Keep settings" still puts every managed key; the store drops the
   defaults again and writes nothing when the stored text would not change.
3. **Registers**: `rstate` / `rstk<N>` registers `<hz>,<mode>,<fil>` = `<hz><mode letter><fil>` (`7074000,usbd,1` = `7074000D1`; letters
   `l u c r t y a f w d D` = lsb usb cw cwr rtty rttyr am fm wfm dv usbd).
4. **Band stacks** (`BAND_STACKS`): a register of `rstk<N>` that is the band's built-in one is an empty field (`K4=0;7074000D1;;`); a stack that
   is entirely built-in (position 0) is not stored.

The owner's real v91 text (1592 bytes in the emulator fixture `emu/fw/fixtures/settings_long_v91.txt`: the owner's keys with the SSID /
password / call replaced; the radio's was 1652) becomes **669 bytes** (about 59 % less): header + text = 685 bytes = 3 pages, so each chip
keeps 5 pages for the ring = **10 slots** (was 2). A text up to 1008 bytes would still give 8.

**Reading** accepts the old long form, the compact form and a mix (an older image that wrote long keys into a compact text; a later line of the
same key wins, as in the RAM text). Nothing is lost on the way: a stored `key=default` of the old text is simply not there afterwards.

**Migration** (first start of v92 on a store of v91 or older): the text is read as it is; `mig_check()` finds an old-format line and the store
commits twice (the other copy, then the first one; both are normal commits, 2 of the 32 of that power-up, 500 ms apart): both chips then hold
the compact text and the ring has its slots. A power cut between the two leaves a valid compact copy current and one old copy, which the next
start rewrites (one commit). The hot ring itself is untouched (the first slot pages were above the old text anyway); the pages between the
new text and the old end hold stale old-text bytes, which fail the slot CRC and are overwritten by the first slot written there.

**Downgrade** (v92 -> v91 or older): the old image reads the compact text as a RAM text: the short keys are unknown to it and ignored
(`SETTINGS_GET` of a long key finds no line), so it starts with its built-in defaults for everything (a missing key = the default is how every
fresh radio starts: the application takes a stored value over its default and leaves it alone when the key is missing; checked in
menu.c `set_load_key`, rtcore wlancfg / btcfg / utc / spot: every module starts on its defaults without a key). The compact lines stay in the
RAM text of the old image and in every copy it commits (unknown lines are kept, as RADIO.CFG's always were); the long keys that the old image
puts (MENU "Keep settings" puts all of them) are appended after them. A later upgrade reads both forms and the **later line wins**: a
setting changed under the old image is taken, one not touched under it reverts to the value the old image holds (its default, unless it was
set there). So after a downgrade, settings made under v92 are not seen by the old image and are not lost in the EEPROM, but may be overridden by
the old image's defaults when it saved. The hot ring slots (`O7HS`, the long `rstate` / `pmrch` lines) keep their format; v87..v91 read them as before. v86 and older read the text only: `rstate` is
`Rs` in it, so they start on the default frequency (they had no ring).

**Wear and size rules** do not change (4.4). New keys: add a row to `KEY_TABLE` with a new unique code; never change or reuse a code or a
default that has shipped (the stored texts would change their meaning): `compact_table` / `compact_defaults` / `compact_stacks` fail then.

## 5. I2C access rules

1. **`i2c_write()` keeps its gate unchanged.** `main/drivers/i2c.c:251`, product `main/drivers/i2c.c`:
   ```c
   if (ch == 0 || (addr == 0x6B && !(ch == 1 && power_charger_write_allowed(reg, buf, n))) || (addr >= 0x50 && addr <= 0x57)) return I2C_DENIED;
   ```
   It refuses channel 0 (RIIC0, the EEPROM bus) entirely, and devices 0x50..0x57 on any channel. No caller, API
   message or console command gets a general EEPROM write.
2. **There is exactly one new writer, `eep_blk_write(dev, mem, buf, n)`, static in the RT-core settings store.** It
   uses a private raw RIIC0 start/tx/stop path that sends a 2-byte memory address; that path is not exported. It
   proceeds only if every one of these holds, and otherwise returns `EDENIED` and counts a refusal:
   - `dev` ∈ {0x51, 0x53};
   - `mem` 256-aligned, with `mem` ∈ [0xF400, 0xFC00) for S (v04; [0xF400, 0xF800) before);
   - `n == 256`, so no write crosses a page and the address never wraps;
   - the caller is the settings commit (an internal token, not a parameter).

   The address range is written as compile-time constants derived from `O705_EEP_CFG_LO/HI` (and `O705_EEP_ST_LO/HI`)
   with the §1.1 mapping. A static assert checks that the range does not intersect calibration 0x3FD00..0x3FE93,
   chip-ID 0x3FF80..0x3FFFF, TRV7 0x3E000..0x3E06F or anything below 0x3D470.
3. **Each write is checked:**
   - after the stop, poll for ACK for at most 10 ms (tWR 5 ms);
   - read the page back with `i2c_read(0, dev, mem, 2, …)` and compare;
   - a mismatch stops the commit (§4.2).
4. **Reads** of ch 0 stay allowed, through `i2c_read` with a 2-byte address. Reads have no effect on ICOM's data.
5. **Tests before the first real write** (the API.md §6.4 gate):
   - unit tests that the writer refuses every other device, address, length and alignment;
   - on :8099, the canary run of §1.7 under stock 1.40;
   - our commit and power-cut tests;
   - then a read-only dump of 0x3E000..0x3F7FF on the radio (the factory content and TRV7 check), before any write.
