# Regions: open705 on a Japanese (J) IC-705

Analysis of 2026-12-19. Question: can open705 be installed on a radio that runs ICOM's `705J141.dat` (the
Japanese firmware), and do our packages "pretend" to be the European firmware?

Marks: **[V]** verified here (bytes compared / code disassembled / run on a private emulator instance),
**[D]** taken from an existing project document or RE note (source named), **[I]** inferred, not verified.
Nothing was run on a radio and nothing on the live emulator.

**Update 2026-12-20:** the J packages, the J-keyed bootloader variant and the sub-CPU safety are built and were run on a
private QEMU instance with ICOM's J firmware - section 6. Sections 1-5 are the analysis as it was (one correction in
section 5: the installer cannot read the sub-CPU application back).

**Update 2026-12-21:** a J radio cannot be read over SWD (owner's report), so the backup of section 6 does not exist in practice.
Section 7: install without it by explicit consent, and the boot-block risk that remains. Section 8: what can be restored afterwards.
**JA is experimental: it has never run on real Japanese hardware and the original sub-CPU firmware cannot be backed up or restored.**
(Until 2026-12-22 the TX warning table was IARU Region 1 on J radios too; since then the firmware reads the family of the bootloader
that started it and uses the Japan band plan by default under a J-keyed one - `docs/BANDPLANS.md` "Japan".)

## Short answers

| # | Question | Answer |
|---|---|---|
| 1 | Does package A present itself as ICOM's E firmware? | **Yes.** It carries 90 bytes of format fields of `705E140.dat`: the container header (version texts `4.52-E00`, `1.20-E00`, ...), the trailer and the 32-byte ID block (model key `JEBA88IP1BQAY3AV` + `SX4075 V4.52-E00`). The key is the key of the **E firmware family**, so it is region-specific: the J family has another one. |
| 2 | Will a J radio accept today's package A? | **No.** ICOM's updater compares the key with the running firmware's own key; J is `Q70RBTXTFUZ0LTF2`. The file is refused in the header check, before any write. |
| 3 | Can a J-keyed package A be built? | **Yes, technically** (header fields and ID block from a J file; the updater code is the same). **Not releasable yet**: the way back to stock does not work on a J radio (row 5) and nothing of open705 was ever tested on J hardware. |
| 4 | Does the region matter once our bootloader is installed? | For package B: only as a key comparison between the package and the bootloader in flash (a J-keyed bootloader needs a J-keyed package B). The bootloader's own firmware-main install checks no key. The product firmware reads no region at all. |
| 5 | Does Restore ICOM accept `705J141.dat`? | Today's (E-keyed) bootloader: **no**, refused as "another radio model". A J-keyed bootloader: **yes** for the main flash, **but the radio does not return to stock**: J files carry no sub-CPU image and ICOM's J firmware never re-flashes the sub-CPU, so our sub-CPU firmware would stay. |

## Files used

| File | md5 | Where |
|---|---|---|
| `705E140.dat` | `2c9c1d7f3fc80ef173e01d841cd1248a` | `inputs/` |
| `705E141.dat` | `642ea98f39d280e3c921c85694407039` | local RE workspace (not in the repository) |
| `705J140.dat` | `b605171288db4a74e0992a8f2afcb1c3` | local RE workspace |
| `705J141.dat` | `ed3093d8ac3239e442031782efe4ca7b` | local RE workspace |

All four were already on disk; nothing was downloaded. Decoded with `tools/icom_rza1_decode.py` in the tools
container; code disassembled with capstone from the decoded main images (load address 0x20005000).

## 1. What package A carries of ICOM's file

Built by `tools/mkrelease.py make_container()` from the constants in `tools/icom_format.py` (90 bytes, read once
from `705E140.dat`; no ICOM code, no ICOM body data):

| Bytes | Content | Why |
|---|---|---|
| file 0x00-0x03 | magic `44 00 77 55` | container check |
| file 0x04-0x0B | main version text `4.52-E00` | its byte sum is the start value of the container cipher |
| file 0x0C-0x13 | `1.00-000` | skipped by the updater |
| file 0x14-0x1B | sub-CPU version text `1.20-E00` | compared with the radio's sub-CPU: equal = no sub-CPU step |
| file 0x1C-0x2B | component texts `1.41` `3.06` `3.00` `3.00` | compared with the radio: equal = no DSP/FPGA/WLAN step |
| file 0x2C-0x37 | 12-byte block `02000000 02020007 03110004` | compared with the radio: equal = no step |
| file 0x38-0x43 | layout words main_len / aux_off / aux_len | **ours** (0x210000 / 0x100000 / 0x110000) |
| file 0x44-0x63 | group lengths | **ours**, all 0 |
| last 2 bytes | trailer `40 75` | container check |
| bootloader body +0x40 | model key `JEBA88IP1BQAY3AV` | the updater's model check (below) |
| bootloader body +0x50 | `SX4075 V4.52-E00` | version text, compared with the minimum `3.33-000` in one case |

So to ICOM's updater the package looks like "IC-705 E firmware 1.40, main CPU part only". That is the whole
"pretending"; everything after 0x64 is our bootloader and installer.

The model key **[V]**:

- It is the 16 bytes at +0x40 of ICOM's main image. Every E file from 1.10 to 1.41 has `JEBA88IP1BQAY3AV`
  (12 versions checked); `705J140` and `705J141` have `Q70RBTXTFUZ0LTF2`. So it identifies the firmware family
  (E = all export destinations, J = Japan), not the firmware version and not the single destination (USA / EUR are
  told apart by the diode matrix, section 3).
- It is an opaque text; no structure was found in it. The project's earlier name "model key" is kept, but it is in
  fact a "model + firmware family" key.
- A third key, `7UY80CILDA8G3JO2`, is a constant in the compare function of both families (below).

## 2. What ICOM's updater checks, and what a J radio does with our file

Header check, E 1.40 `0x2006c708` (decompile `FUN_2006c708` region, call at `0x2006cc28`), J 1.41 `0x2006c7c8`
(call at `0x2006cce8`). The two functions are instruction for instruction the same after normalising branch and
literal addresses (396 instructions, the only differences are two literal-pool words) **[V]**. Steps:

1. Magic and trailer.
2. Sub-CPU text: the radio's reported sub-CPU version text is tested by `FUN_2006b1dc` (E `0x2006b1dc`, J
   `0x2006b29c`, identical **[V]**): if its 6th character is `J` (and the text does not end in `JSP`), the file's
   field is **skipped** and the sub-CPU flag stays 0. Otherwise the file's text is compared with the radio's.
3. Four component texts and the 12-byte block against the radio (flags). These 28 bytes are **identical** in
   `705E140`, `705E141`, `705J140`, `705J141` **[V]**.
4. Model check `FUN_2002f2f0` (E `0x2002f2f0`, J `0x2002f3e0`, identical code **[V]**): the first 0x80 bytes of
   the file's main image are LZSS-decoded and bytes 0x40-0x4F are compared with
   - the constant `7UY80CILDA8G3JO2` (E `0x2002f3d4`, J `0x2002f4c4`) -> result bit 4,
   - the running firmware's own key at `0x20005040` (pointer literal at E `0x2002f3e8`, J `0x2002f4d8`) -> bit 1,
   - (bit 2: the firmware's own key equals the constant).

   Result 0 = neither matches -> error -0x13, nothing written (E `0x2006cc34`, J `0x2006ccf4`).
5. Only when the key is the radio's own (bits 2 and 4 clear) **and** a region test is true (E: `FUN_20098494`,
   plan index 4; J: the function at `0x20098538`), the version text at +0x58 must be >= `3.33-000`
   (`FUN_20078004`, same text in J at `0x202e29e0`) **[V]**.

Nothing in this check reads the EEPROM destination bytes or the diode matrix for the model decision: the
comparison is **file key against the key compiled into the running firmware**.

Consequences:

- **Today's package A on a J radio: refused.** Step 4 returns 0 (`JEBA88IP1BQAY3AV` is neither J's own key nor the
  constant). No flash write happens before this check. **[V] by code; [I] for the message shown** (a damaged file
  gave "Illegal Data." on the emulator, `docs/RELEASE_PACKAGES.md` T6; the wrong-key path returns the same error
  code family but was never run).
- The opposite also holds: ICOM's E firmware refuses J files, J firmware refuses E files.
- A file whose key is `7UY80CILDA8G3JO2` passes step 4 on **both** families and skips step 5 **[V] by code, never
  run**. That would allow one package A for E and J, but see section 3 for why that alone is not enough.

Byte-for-byte comparison `705E141.dat` / `705J141.dat` **[V]**:

| Item | E 1.41 | J 1.41 |
|---|---|---|
| file size | 12,279,020 | 12,259,086 |
| 0x04 main version | `4.61-E00` | `4.61-J00` |
| 0x14 sub-CPU version | `1.20-E00` | eight 00 bytes |
| 0x1C-0x37 components, 12-byte block | same | same |
| 0x38-0x43 main_len / aux_off / aux_len | 0x9C0000 / 0xC00000 / 0x3C0000 | same |
| 0x44-0x53 sub-CPU group lengths | 0x3AB, 0x380, 0x4A33, 0x10000 | **all 0** (no sub-CPU stub, no sub-CPU image) |
| 0x54-0x63 component group lengths | same | same |
| cipher start value | 0x9B | 0xA0 (sum of the version text) |
| boot stage, body 0x000000-0x00FFFF | identical | identical (tag `SX4075 V0.10-000` at 0x4F00) |
| ID block, main image +0x40 | `JEBA88IP1BQAY3AV` `SX4075 V4.61-E00` | `Q70RBTXTFUZ0LTF2` `SX4075 V4.61-J00` |
| main image | 0x3651A0 bytes | 0x364E60 bytes, different build |
| body 0x262000 (sub-CPU table inside the slot) | lengths + sub-CPU stub and image | **16 zero bytes, then FF** |
| fonts / images, body 0x600000-0x9BFFFF | identical | identical |
| DSP/FPGA and WLAN groups (their MD5) | identical | identical |
| trailer | `40 75` | `40 75` |

Header bytes that differ: 0x09, 0x14-0x1B, 0x44-0x4D, 0x52. `705J140` relates to `705E140` in the same way.

## 3. A J-keyed package A, and what else differs on a J radio

### Building it

Possible with small changes **[I]**: `tools/icom_format.py` gets a second constant set (J header: `4.52-J00`,
zero sub-CPU text; ID block `Q70RBTXTFUZ0LTF2` + `SX4075 V4.52-J00`), the bootloader is built with that ID block
(`build/icom_hdr.bin`), and `mkrelease.py` takes the reference by family. The model key then flows by itself into
the bundle header (`mkrelease.py cmd_bundle`: `model_key = body[0x40:0x50]`), the installer check and Restore ICOM.

What supports it:

- The J updater's header check is the same code (section 2), and the writer `FUN_2006dab0` (J `0x2006db70`) is
  identical after normalising addresses (492 instructions, 0 differences) **[V]**. The untagged path our package
  uses is therefore present in J.
- On a J radio the sub-CPU field is skipped (step 2), the component fields are the same bytes: no sub-CPU step, no
  DSP/FPGA step, as on E **[V] by code**, provided the J sub-CPU really reports a text with `J` at position 6.

Not verified: ICOM's J firmware never ran in our emulator with a package A; the flash layout of a J radio
(slots, marker) is assumed equal because the boot stage is byte-identical.

### What a J radio is, as far as we know

| Item | Finding | Mark |
|---|---|---|
| Main firmware | separate build; region selector differs (E `FUN_200984c0` returns 0..3, J `0x2009852c` returns 2..3 only) | [D] `705/notes_qemu/J_TX_CORRECTED.md` |
| Sub-CPU firmware | ICOM's J main compares the sub-CPU version with **`1.20-J00`** (J `0x2006c344`; E compares with `1.20-E00` at `0x2006c284`). The E sub-CPU image contains the literal `1.20-E00`. So the J sub-CPU application is a **different binary**, at least in that text. We have no dump of it. | [V] the compare texts; [I] the rest |
| Sub-CPU image in the update file | E: in the file and copied into the flash slot (table at flash 0x262000). J: **absent in every respect** (no group, zero table). | [V] |
| Sub-CPU self re-flash | `FUN_2006c1f4` (J `0x2006c2b4`) returns at once when the slot's table word is 0. In J it is always 0: **ICOM's J firmware never programs the sub-CPU.** | [V] |
| Destination coding | 3 x 8 diode matrix on the MAIN unit (service manual PDF p. 86: nets IMS0-7, IMR0-2, D921-D944), read by the sub-CPU, sent to the main CPU; ICOM keeps a copy in EEPROM logical 0x3FC81-0x3FC84 and in RAM 0x203804C2. Band plan index = bits 1-4 of byte 0. | SM page [V]; decoding [D] `705/notes_qemu/REGIONS_PLANS_TABLE.md`, `docs/EEPROM_PRODUCT_SETTINGS.md` line 99 |
| J diode pattern | unknown: the service manual lists only versions #12 USA and #13 EUR (PDF p. 2, parts lists p. 38-52). | [V] that it is missing |
| Hardware differences | unknown. The manual has separate order numbers per version for every unit (FRONT, MAIN, RF, FILTER, PA-A, CONNECT, DISPLAY), and does not cover the Japanese version at all. | [V] |
| TX limits of stock J | measured earlier on a J radio: 0 W above 146.0 MHz and above 440 MHz while the main CPU sends the same bias and the same sub-CPU command on both sides of the edge. The gate is not in the main firmware; candidates are the J sub-CPU firmware or hardware. | [D] `J_TX_CORRECTED.md` (hardware result 2026-11-16) |
| Calibration block | E and J builds keep their globals (0x20380000 and up) at the same RAM addresses (`J_TX_CORRECTED.md`); the EEPROM calibration format is assumed equal, not compared. | [D] + [I] |
| Power class | not examined. | - |

### What open705 does with the region

- **Product firmware (`main/firmware`): reads no region.** No use of the diode matrix, of EEPROM 0x3FC81 or of any
  destination value; the only reader of the matrix is the diagnostics test `main/diag/t_sub.c` (prints 3 bytes)
  and our sub-CPU firmware, which scans it and reports it (`sub/subfw/board.c matrix_scan`). **[V]** (grep).
- TX: transmits at every frequency; the table `o705_hamb` (IARU Region 1 + Poland; since 20261222v93 the operator can choose IARU R2 or R3
  instead, MENU > Receiver > Band plan, `docs/BANDPLANS.md` - that is the amateur band plan, not the ICOM firmware region E / J) only produces the
  out-of-band warning (`docs/TX_OWN.md` 7.4). On a Japanese radio that table is wrong in both directions (for
  example 4 m and 60 m count as "in band" and 52-54 MHz as outside **[I]**); a J release needs a JA table chosen
  by a setting or by the matrix. Exact JA edges were not researched here.
- Calibration: `main/firmware/rtcore/cal.c` reads ICOM's block at EEPROM 0x3FD00 read-only, checks plausibility and
  falls back to defaults taken from the E firmware. On a J radio the block should be the radio's own; if its layout
  differed, the plausibility check is the only guard **[I]**.
- Sub-CPU: the installer **replaces the sub-CPU application** with ours (`main/installer/main.c do_sub()`), without
  comparing the boot block with a reference (`boot_ref` = 0) and **without a backup**. On an E radio that is safe
  because ICOM's E firmware puts its image back. On a J radio the original J application would be lost for good
  (section 5). The boot block of a J sub-CPU (which our programmer relies on) was never seen; on E its CRC-32 is
  `0f92c1c0`.

## 4. A J radio that already runs open705 (package B)

- Bootloader, firmware-main install (`recovery.dat`, menu item 2, `main/bootloader/core/fwm.c`): header CRC,
  payload CRC-32 and SHA-256 only. **No model key, no region.** **[V]** (the key is used only in `icom.c` and
  `blupd.c`).
- Installer inside package B (`main/installer/main.c` lines 508-518): the key in the package header must equal
  the key in the ID block of the bootloader now in flash, otherwise "package is for another radio model", nothing
  written. So a radio that received a J-keyed bootloader needs J-keyed packages; an E-keyed package B is refused
  there, and the other way round. This is a comparison of two of **our** fields, not a hardware check.
- `blupdate` (`blupd.c` line 70): the new bootloader image must carry the same key as the running one.
- Product firmware: region-blind (section 3).

So once our bootloader is on the radio the region matters only through the key that was built into that
bootloader, and that key matters for one more thing: Restore ICOM.

## 5. Back to ICOM on a J radio

`main/bootloader/core/icom.c verify()` (lines 126-190) checks: layout words 0x9C0000 / 0xC00000 / 0x3C0000,
container MD5, boot-stage tag at 0x4F00, plausible main image header, and **model key of the file = `icom_id` of
this bootloader** (line 179). The whole-file MD5 list (`official_md5.h`, only `705E140.dat`) is informational.

Private emulator runs (machine model `emu/svcemu.py`, bootloader 0.6 `2a2864e62388`, `restoreicom ... dryrun`,
2026-12-19) **[V]**:

| Bootloader ID block | File | Result |
|---|---|---|
| E (as released) | `705J141.dat` | container MD5 valid, then `ERR ... is for another radio model (model key differs from the one of this radio) - nothing written` |
| J (same build, ID block replaced by J's, image re-packed with `tools/mkbl.py`) | `705J141.dat` | `main image 'SX4075 V4.61-J00' ... model key matches this radio`; `OK dryrun: 241 of 256 blocks would be written, NOTHING written` |
| J | `705E141.dat` | refused, "another radio model" |

So a J-keyed bootloader would write the J main flash. **The restore rule would still be broken:**

- our sub-CPU firmware stays in the sub-CPU, because `705J141.dat` has no sub-CPU image and ICOM's J firmware never
  re-flashes it (section 3);
- ICOM's J main firmware would then talk to our sub-CPU firmware: not "stock" (emulator result: section 8).

What is needed before any J install (the analysis of 2026-12-19; what was built: section 6):

1. A **backup of the J sub-CPU flash** taken by the installer before it writes (our RAM stub has the read-back
   command 09, `main/drivers/subprog.c readback()`; `subflash dump` is still a TODO in `docs/SUB_BOOTLOADER.md`),
   stored on the card, and a bootloader / installer step that writes it back as part of Restore ICOM.
   **Correction (2026-12-20): the installer can not take this backup.** ICOM's boot block erases the whole application
   0x2000-0xFFFF when it receives a stub, before the stub runs (`docs/SUB_BOOTLOADER.md` section 1 step 7); our open
   stub's read-back command 09 therefore only ever sees an erased application. Shown with the real ICOM boot block in
   the STM32 model: `sub/emu/test_subprog.py BootListAndBackup.test_unknown_boot_block_nothing_programmed_and_application_already_erased`.
   The backup has to come from outside (an SWD dump of the radio's 64 KiB sub-CPU flash, section 6).
2. A check that the J sub-CPU boot block equals the one our programmer was verified against (CRC `0f92c1c0`), with
   a refusal otherwise.
3. `705J140.dat` / `705J141.dat` on the bootloader's list of known files.

## 6. What was built (2026-12-20) and what it was run on

Owner request 2026-12-20: the release builder makes a package A for each family. Built (details: `docs/RELEASE_PACKAGES.md`
"Families and file names", "Sub-CPU safety"; the user's guide: `docs/INSTALL_FROM_ICOM.md` "Japanese radios"):

| Item | Where |
|---|---|
| J format fields (header 0x00-0x37 of `705J140.dat`, ID block `Q70RBTXTFUZ0LTF2` + `SX4075 V4.52-J00`, trailer) as RE data; known-file list with size / CRC-32 / MD5 of 705E140/141 and 705J140/141 | `tools/icom_format.py` FAMILY, KNOWN_ICOM_FILES; `main/bootloader/core/official_md5.h` (next bootloader build) |
| J-keyed bootloader = the pinned build with the J ID block | `tools/blrekey.py` |
| both families from one build: `OPEN705_<ver>_EU.dat`, `OPEN705_<ver>_JA.dat`, `..._UPD.dat`, `..._JA_UPD.dat` (+ variants) | `tools/build_release.sh` `REGIONS="EU JA"`, `tools/relpack.py --region`, `ci/build.sh`, `release.conf` |
| sub-CPU safety: no sub-CPU write over an application Restore ICOM cannot put back unless the card holds a verified backup; boot-block allow-list; restore mode | `main/installer/main.c`, `policy.c`, `main/drivers/subprog.c` (`boot_crcs`, `SUBPROG_E_BOOTUNKNOWN`) |

Section 5 item 1 changed: the installer cannot read the application (the boot block erases it first), so the backup is an
SWD dump supplied by the owner (`\OPEN705\BACKUP\SUB_<identity>_<CRC-32>.BIN`).

Runs (no radio, never the live :8099):

| Test | Result |
|---|---|
| `emu/test_regions.py` (rel-regions): constants = `705E140` / `705J140` bytes, family fields of `705J141`, rekey round trip, model of the header check (section 2) on the official files and on the packages, names <= 23 characters | 13/13 (15/15 since 2026-12-22: J header fields of 705J141, the JA pair against every rule and the ICOM-data scan) |
| `emu/inst/test_policy.c` (rel-policy): classes, backup names and checks, decision table, boot list, restore token | all pass (ASan / UBSan) |
| `sub/emu/test_subprog.py BootListAndBackup` (real ICOM boot block in the STM32 model): known boot block programmed; unknown -> nothing programmed, application already erased; backup written back over open705 and after a boot refusal | 4/4 |
| **private QEMU instance, ICOM J 1.40 running** (`live_view.py` profile 705J: `flash_705J.bin`, sub-CPU image reporting `1.20-J00` / identity `120J00101J00`), ICOM's own SD Firmware Update: | |
| - EU package A | "不正なデータです" (Illegal Data) at selection; flash unchanged (md5 = the J image) |
| - JA package A, no backup on the card | accepted; ICOM wrote bootloader 0.6 (J-keyed) + installer; installer: identity `120J00101J00`, decision -1, "sub-CPU not touched", bootloader menu; sub-CPU flash unchanged |
| - backup `SUB_120J00101J00_E4B4435C.BIN` (the emulator's 64 KiB sub-CPU image) put on the card, menu 2 + 1 | verified, `SUB_ACTIVE.TXT` written, boot block `0f92c1c0` accepted, open705 sub-CPU 2.12 written (69 blocks, 224 verified), product firmware runs |
| - restore mode (`RESTORE_SUB.TXT`, JA package B as `recovery.dat`) | backup back (48 blocks, 224 verified), identity `120J00101J00` again, firmware-main invalidated, menu "firmware missing" |
| - Restore ICOM with `705J141.dat` (J-keyed bootloader) | ICOM J 1.41 runs; **flash = end state of `705J141.dat` (0 of 256 blocks differ), sub-CPU flash byte-identical to the original (md5 `f55d9dec...`)** |
| - file list of ICOM's updater | names with <= 23 characters before `.dat` listed, 24 and more not (the first JA name, 35 characters, was invisible): package A names shortened to `OPEN705_<ver>_EU` / `_JA` |
| - the final packages (installer `c466f9444f9b`, `OPEN705_20261218v24_EU.dat` / `_JA.dat`), from the stock J 1.41 state left by the run above | both listed; EU "Illegal Data"; JA with the backup installs and the product runs; restore mode + Restore ICOM `705J141.dat` again: flash = J141 end state (0 of 256), sub-CPU flash identical |

The runs used the installer built for fw 20261218v24 (v0.4's firmware): today's firmware makes package B too large for
package A (`docs/STATUS.md`, size rule) for both families alike.

Limits: the emulator's J sub-CPU image is ICOM's E sub-CPU dump with its version text changed (no J dump exists), so the
boot block, the identity format and the behaviour of a real J sub-CPU are assumptions; the J main firmware ran on the QEMU
machine model, not on J hardware.

### What a J owner would have to supply before a real install

1. The version screen (main CPU `...-J00`, sub-CPU text).
2. An SWD dump of the sub-CPU flash (64 KiB; PA13/PA14 have no pad in the service manual - the place used for the E dump is
   an open question in `docs/SUB_BOOTLOADER.md`). **Reported impossible on a J radio (2026-12-21): section 7.** Without it the J install stops before the sub-CPU (safe, Restore ICOM with
   `705J141.dat` returns to stock). A JA package A run without the dump is also the safe way to read the sub-CPU identity
   (installer log), at the cost of ICOM's updater and Restore ICOM writing the main flash once each.
3. The three diode-matrix bytes and full dumps of the main flash and the EEPROM before anything is written.
4. ~~The Japanese amateur band plan for the TX warning table~~ done 2026-12-22: band plan 4 = Japan, the default under a J-keyed
   bootloader (`docs/BANDPLANS.md`).

## 7. Installing without a sub-CPU backup (2026-12-21)

The backup of section 6 was to come from an SWD dump. The owner reports that a J radio **cannot be read over SWD**, so nobody
can supply it, and the installer cannot take it (section 5, item 1). Owner decision 2026-12-21: a J owner may give the original
sub-CPU firmware up **for good**, explicitly. The default stays: refuse.

**The consent file** `\OPEN705\BACKUP\NO_BACKUP.TXT` (never part of a release folder), two lines:

    I ACCEPT THAT THE ORIGINAL SUB-CPU FIRMWARE IS LOST FOREVER
    <the 12 characters after "Sub-CPU identity:" on your screen>

- Line 2 is the **sub-CPU identity the refusal screen shows** (`NONE` when the sub-CPU reports none). Upper case, nothing else in
  the file; blanks and line ends around the two texts do not matter. Anything else - empty, partial, another identity - is refused.
- Why the identity: it makes consent a deliberate second step after a refusal (the documents show a placeholder, not an example). It is the
  identity of the firmware *version*, not a serial number: two J radios with the same sub-CPU firmware show the same one. So the
  file is also **used up**: after the install it is renamed to `NO_BACKUP.OLD`, and the card does not carry consent to the next radio.
- `\OPEN705\BACKUP\SUB_LOST.TXT` records the identity given up, before the first sub-CPU write. After a power cut in the middle of
  the write the sub-CPU reports nothing; consent file + record let the next start finish the job.

**What it replaces:** only the missing backup (`policy.c sub_decide`: `SUBB_NONE` -> `SUBD_WRITE_CONSENT`). A valid backup is used
and the file ignored; a damaged or ambiguous backup still refuses; the boot-block list stays; on an E radio the file is not even read.

### The boot-block risk - it REMAINS

ICOM's boot block erases the application when it receives our stub, and only then can the stub read the boot block and compare it
with the list (`0f92c1c0`, the one read from an E radio). **Nobody has seen the boot block of a J radio.**

| J boot block | What happens with consent |
|---|---|
| equal to E's `0f92c1c0` | open705 is programmed, every block read back |
| speaks another protocol (no answer, key or version refused) | the run stops before the erase; the original application is untouched |
| same protocol, any other byte different | **the application is erased, nothing is programmed, there is no backup: the sub-CPU is empty** |

No check before the erase was found: up to there the protocol answers only to the magic text, the sync bytes, the key, the version
text and the stub length, and none of them identifies the boot block. Those answers are checked anyway (row 2).

In the third case the radio is not dead, but it is unusable until the sub-CPU gets an application again. On the emulator (J profile,
one unused boot-block byte changed): the bootloader menu runs, touch and POWER key work, but **the backlight is off** after
the restart. How a real radio with an empty sub-CPU behaves (power-on, charging) is not known. What exists then:

1. The installer saves the boot block as `\OPEN705\BACKUP\SUB_BOOT_<CRC-32>.BIN` (it only passes through the main CPU for the check).
   With that file the project can examine it and add its CRC to the list; the next package B then finishes the install
   (consent file and record are still on the card).
2. The open diagnostics firmware (`main/diag`, installed from the bootloader like any `.fwm`; not in the release folders) has no
   boot-block list: console `subflash diag REPLACE-SUB-FIRMWARE` writes our application through the same updater. Emulator: 69 blocks
   programmed, 224 verified, application runs, backlight back. Whether an unknown real boot block starts it depends on two texts
   (`Icom Inc` at 0x0F4C, `0.00-000` at 0x0EF8) being at the same addresses: look at the file of item 1 first.
3. `subflash icom <705E140.dat> REPLACE-SUB-FIRMWARE openstub` (diagnostics) writes ICOM's **E** application from the user's own
   file; same condition. Not run for this case.
4. **Not** Restore ICOM: ICOM's J firmware cannot program the sub-CPU, and the open705 bootloader - the only way to 1-3 - is gone.

### Runs (private QEMU, J profile, fw 20261221v86 test packages, through ICOM J 1.40's own updater; 2026-12-21)

| Case | Result |
|---|---|
| no file | refused, identity shown, sub-CPU flash unchanged (md5) |
| partial sentence / other identity / empty file | refused, sub-CPU flash unchanged |
| exact text | open705 sub-CPU 2.12 written (69 blocks, 224 verified), product firmware starts, file renamed |
| erased application + consent + record (= power cut in the write) | no identity -> consent accepted for the recorded identity -> installed |
| boot block with another CRC | refused after the erase, boot block saved, recovered with item 2 |
| E radio (stock 1.40 -> package A -> B) with a consent file | installed as always, the file neither read nor renamed |
| restore mode on the consented radio | refused: "Installed WITHOUT a backup ... NOT stock" |

The emulator's J sub-CPU is ICOM's E one with changed version texts, boot block included: none of this shows what a real J boot block is.

## 8. After a consented install: what can be restored?

Not stock: the original J sub-CPU firmware is gone. Checked on the private emulator with ICOM J 1.41 (`705J141.dat`), 2026-12-21:

| Main flash | Sub-CPU | ICOM J 1.41 does |
|---|---|---|
| (a) `705J141.dat` (also through the real Restore ICOM) | open705 2.12 | at every start the error window "sub-CPU firmware version differs, please redo the firmware update"; after "close" the radio runs: S9 carrier shown on 14.1 MHz, keys work. The sub-CPU is not written |
| (b) `705J141.dat` | ICOM E 1.20-E00 | exactly the same: J compares with `1.20-J00` and complains about `1.20-E00` too; receives, keys work |
| (c) `705J141.dat` + ICOM E's sub-CPU table and image at flash 0x262000 | open705 2.12 | "Updating SUB CPU firmware": ICOM's J firmware writes the E image itself, boots, then shows the same error window |
| (c) second start | ICOM E 1.20-E00 | **writes the sub-CPU again, at every start**, because `1.20-E00` never becomes `1.20-J00` |
| (c) | reporting `1.20-J00` | no update, no window |

Only HF receive and the front keys were looked at; transmit, VHF/UHF, charging and power-off with a foreign sub-CPU were not. One of five
instances of (c) starting from open705 never powered up (three attempts in the same state); not explained.

**Option (NOT implemented, owner decision): could Restore ICOM put the E image into flash 0x262000?** Technically yes - 0x4DEE
bytes from the user's own `705E140.dat`, inside one 64 KiB block that is otherwise written from the J file. It is not advisable as it is:
the sub-CPU would be erased and rewritten at **every power-on** (a power cut then leaves it empty for that start, and its flash wears
out), the window stays, the flash is no longer the official image, and it needs a new bootloader that reads two ICOM files.

**Smaller alternative (NOT implemented):** the installer's restore mode writes ICOM's E application once, from the user's
`705E140.dat`, with the open stub and read-back, before Restore ICOM. That is state (b): ICOM's own sub-CPU code under ICOM's J firmware,
no rewriting, but still the window at each start. The window goes away only if the two version texts in the image are changed to `-J00`,
i.e. a modified ICOM image that pretends to be J; what a J sub-CPU does differently (section 3: TX limits) would still be missing.
On the evidence so far (b) has no visible advantage over (a), which needs nothing.

### Release v0.8 rehearsal (2026-12-22/23): ICOM J 1.41, the release-candidate packages (fw 20261222v97)

Private QEMU instance `open705-rel08-ja` (`live_view.py` profile 705J, own state dir; never the live :8099, no radio). ICOM J 1.40
(the profile's image) was first updated to **J 1.41 by ICOM's own updater** with `705J141.dat` (md5 `ed3093d8...`, now in inputs/);
the sub-CPU reports `1.20-J00` (flash md5 `f55d9dec...`). From that stock J 1.41 state, each run through ICOM's SD Firmware Update:

| Run | Result |
|---|---|
| EU package A on J 1.41 | "不正なデータです" (Illegal Data) at selection, nothing written |
| JA package A + `recovery.dat` (= `sdcard_JA/`), no backup, no consent | step 1 -> step 2 -> stop at step 4: "Sub-CPU identity: 120J00101J00", the consent text in `INSTALL.TXT`, bootloader menu after 20 s; sub-CPU untouched |
| then Restore ICOM with `705J141.dat` | flash = 705J141 end state (0 of 256 blocks differ), sub-CPU flash = the original (md5 `f55d9dec...`) |
| JA again, with the backup `SUB_120J00101J00_E4B4435C.BIN` | decision 2 (verified backup), open705 sub-CPU 2.12 (70 blocks, 224 verified), fw 20261222v97 runs; flash 0..0xEFFFF = the JA bootloader image, firmware-main = the release's `.FWM` |
| restore mode (`RESTORE_SUB.TXT`, JA package B, menu 2 then 1), then Restore ICOM `705J141.dat` | sub-CPU identity back to `120J00101J00`, "firmware missing"; then flash = 705J141 end state (0 of 256), sub-CPU flash identical to the original |
| JA again, no backup: refusal, then `NO_BACKUP.TXT` (the sentence + `120J00101J00`), menu 1 | consent logged, `SUB_LOST.TXT` written, open705 sub-CPU written (70 blocks, 224 verified), file renamed `NO_BACKUP.OLD`, fw 20261222v97 runs |
| then Restore ICOM `705J141.dat` (no way back for the sub-CPU) | flash = 705J141 end state (0 of 256); ICOM J 1.41 shows "sub-CPU firmware version differs, redo the update" (section 8 (a)), runs after "close"; sub-CPU = open705 2.12 (not stock, as documented) |

rel-regions has no skips any more with the four ICOM files in inputs/ (15/15, incl. every build rule of the JA pair against `705J140.dat` and
the ICOM-data scan of the JA parts against both J files and `705E140.dat`). Limits as before: the J sub-CPU image is ICOM's E one with changed
version texts, so nothing here shows what a real J boot block is.

**Repeated with the final v0.8 packages (fw 20261222v99 6f45e40814ef, 2026-12-23)** from the same stock J 1.41 flash and sub-CPU: EU package A
"Illegal Data"; JA without backup / consent refused at step 4 (identity `120J00101J00`); with the backup: installed, the flash holds the JA
bootloader image and the radio's v99 `.FWM` (md5 `aa0f79dd...`), and the firmware log says `tx: band plan: Japan (region 4, the default of
this radio, warning only)`; restore mode + Restore ICOM `705J141.dat`: 0 of 256 blocks differ, sub-CPU flash identical to the original; then
the consent path (refusal, `NO_BACKUP.TXT`, menu 1): installed, `NO_BACKUP.OLD` + `SUB_LOST.TXT`, v99 runs with band plan Japan.

## What to test

On the emulator (private instances only):

1. ICOM J 1.41 as the running firmware, today's package A in its SD updater: expect the refusal of section 2 and an
   unchanged flash.
2. The same with a J-keyed package A: expect the untagged path, 33 blocks, our bootloader starting.
3. A package A with key `7UY80CILDA8G3JO2` on ICOM E 1.41 and J 1.41: accepted by both? (code says yes).
4. Done 2026-12-21, section 8 (Restore ICOM `705J141.dat`; ICOM J with our and with ICOM's E sub-CPU firmware).

With the owner of a J radio (read-only first, no install):

1. Version screen: main and sub-CPU version texts (expected `1.41` and a sub-CPU text containing `J`).
2. The three diode-matrix bytes (CI-V 1A D5 on stock, or a photo of D921-D944).
3. If possible an SWD dump of the sub-CPU flash (64 KiB): answers the boot-block question and gives the image a
   restore needs.
4. A full dump of the main flash and of the EEPROM before anything is written.

## Limits of this analysis

- Sections 1-5: statements about the J updater come from static comparison with the E code. Sections 6-8 ran ICOM's J firmware on the emulator only.
- The J sub-CPU binary and the J hardware are unknown to us; the service manual at hand covers USA and EUR only.
- Licensing / type-approval questions of running other firmware on a Japanese radio were not examined.
