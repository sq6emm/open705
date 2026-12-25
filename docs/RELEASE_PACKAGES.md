# open705 release packages (one file each, the complete software)

Built by `tools/build_release.sh` into `out/release/<version>/`. Version scheme `YYYYMMDDvNN` (owner decision D5).
Releases: 20261213v14 (first), 20261213v15 (review fixes, "Changes in 20261213v15"), **20261213v17** (last one run on
:8099), **20261215v06** (built; compressed parts + size rule, see below; not yet on :8099). v17:
product firmware 20261213v17 (IF-DSP 23O) + **bootloader 0.3 2236e436080f** (no ICOM code, XIP-verify fix,
docs/BOOTLOADER.md "Bootloader 0.3") + the v15 installer (now built with the XIP fix of `main/bootloader/core/flash.c` too).
GPL-3: `NOTICE.txt` and `LICENSE-GPL-3.txt` lie next to the packages, and the same notice is inside both packages
(installer text + NOTICE part).

Statement about ICOM code in both packages, the installer and README since 20261213v17:
"Contains no ICOM code. It uses RE-derived data tables and the header format of ICOM's SD update file". It became true
with bootloader 0.3; `mkrelease.py check` now allows **0** ICOM bytes in the bootloader region and body (a 0.2
bootloader can no longer go into a release), and `tools/icom_scan.py` was run over every part (see "No ICOM code -
what the scan finds"). v15 said "Contains no ICOM firmware, DSP or FPGA code; bootloader 0.2 start code contains a
56-byte register-poll sequence matching ICOM's loader (to be replaced)"; v14 said "contains NO ICOM code" (not true
for 0.2: `pwrk_poll` 56 bytes + ARM's `cache_setway` 172 bytes byte-identical to ICOM's loader).

## Two-step install (since release v0.5, 2026-12-21)

**Why.** ICOM's updater writes package A's range 2 (flash `0x100000..`) with the one layout it was verified with:
aux_len `0x110000` = 1114112 bytes (size rule below). Up to v0.4 range 2 held package B itself (installer + bootloader +
sub-CPU + product firmware). The product firmware outgrew it in December (fw 20261221v85: package B 2029616 bytes,
915504 over). A bigger range 2 would be a layout ICOM's updater never ran with, so instead the install takes two steps.

**The packages** (`tools/build_release.sh`, `tools/mkrelease.py pack` / `tools/relpack.py`, per family EU / JA):

| File | Content | On the card |
|---|---|---|
| `OPEN705_<ver>_EU.dat` (JA: `_JA.dat`) = **package A, step 1** | ICOM SD-update container, body = [bootloader region 1 MiB][**step-1 installer** as a firmware-main package, `OPEN705 <ver> step 1`][FF to 0x210000] - the verified layout, 33 blocks | `IC-705/` |
| `OPEN705_<ver>_UPD.dat` (JA: `_JA_UPD.dat`) = **package B, step 2** | the full installer (unchanged: bundle with bootloader, product firmware, sub-CPU firmware, notice), at most `STAGE2_MAX` = 0x580000 bytes (0x480000 until 20261225) | card root as `recovery.dat` |
| `sdcard/` (JA: `sdcard_JA/`) | exactly the card: `recovery.dat` (= package B) + `IC-705/OPEN705_<ver>_EU.dat` (= package A) | copy its CONTENT to the card |

The step-1 installer is `main/installer` built with `STAGE1=1` (`-DINST_STAGE1`, `main.c stage1()`); its bundle
(`mkrelease.py bundle1`, flag `PKG_F_STAGE1` = 2) carries only the BOOTLDR part (stored byte for byte as in package B's
bundle) and a NOTICE. 20261221v85: step-1 package 144864 bytes (969248 below aux_len), package B 2029616 bytes.

**What the user does - two files, one ICOM update:**
1. Copy the content of the release's `sdcard/` folder (J radio: `sdcard_JA/`) to the FAT32 card: `recovery.dat` lands in
   the root, `OPEN705_<ver>_EU.dat` in the folder `IC-705`.
2. ICOM: MENU > SET > SD Card > Firmware Update, choose `OPEN705_<ver>_EU` (J: `_JA`), HOLD YES.
Nothing else: the rest runs by itself (about 2 minutes after ICOM's updater; LED blinking fast = do not switch off).

**What happens:**
1. ICOM's updater writes our bootloader (range 1) and the step-1 installer (range 2), restarts.
2. The bootloader starts the step-1 installer (firmware-main valid). It checks its own bundle and the radio exactly as the
   full installer's steps 1-2 do (model key of the bootloader in flash = the package's, bootloader region = the package's),
   then looks for package B: `\recovery.dat`, else the release file under its own name `OPEN705_<ver>_UPD.dat`
   (J: `OPEN705_<ver>_JA_UPD.dat`) in the card root or in `\IC-705` (renamed to `\recovery.dat`; an unusable
   `\recovery.dat` is kept as `\recovery.sav`). `policy.c stage2_check()` reads the whole file into RAM and requires: an
   O705FWM1 header (CRC, version 1, flags 0, load = entry = 0x20100000), payload CRC-32 and SHA-256, a full bundle that
   passes `pkg_check` (not a step-1 bundle) with the radio's model key and a BOOTLDR part identical to the step-1 installer's
   own (= the bootloader in flash: the full installer would refuse any other). `\recovery.dat` is read back and compared.
3. Only then it erases its own header block (`0x100000`, firmware-main "missing"), logs `RESULT: OK: step 1 of 2` and
   restarts. The bootloader finds firmware-main missing and installs `\recovery.dat` automatically (docs/BOOTLOADER.md
   "Boot flow"; it is a firmware-main package) and starts it.
4. Package B's installer runs as before (steps 1-7, docs "What the installer does"): its safety copy finds `\recovery.dat`
   already = itself; sub-CPU firmware, product firmware, `confirm()`, `\recovery.dat` -> `\recovery.done`, restart ->
   open705. Both installers write to `\OPEN705\INSTALL.TXT`.

**Without package B on the card** (or with an unusable one) the step-1 installer writes nothing: it logs what it found
(`package B: <name>: <reason>`), shows the reason and "copy this file: OPEN705_<ver>_UPD.dat to the card root as
recovery.dat, then menu 2 Install, then 1 Start firmware" and hands over to the bootloader menu. The step-1 installer stays in flash. Then either copy the file and
choose **2 Install open705** and then **1 Start firmware** (item 2 only writes package B into firmware-main and shows its result page), or switch off and on (the bootloader starts the step-1 installer again, which finds the file).
The way back to stock from there is Restore ICOM as always.

**Power cuts:** step 1 = ICOM's updater (the known window in range 1, below). Step-1 installer before the erase: nothing
written. Between the erase and the bootloader's install, or during it: firmware-main missing -> the bootloader installs
`\recovery.dat` at the next start. During package B: as before ("Power-cut windows").

**Updates of a radio that already runs open705** do not change: package B as `\recovery.dat`, menu item 2.

**Tests:** `emu/inst/test_policy.c` (rel-policy: the step-1 bundle in `pkg_check`, `stage2_check` with 15 crafted cases
and 20000 fuzzed files under ASan / UBSan), `emu/test_release.py` (rel-check: `two_step_layout`, `stage2_rule_refuses_big_b`,
`readme_two_step`, the card of `sdcard/`, size rule on the step-1 package), `emu/test_regions.py` (rel-regions: the JA step-1
installer), `emu/qemu/test_twostep.py` via `scripts/run_qemu_twostep.sh` (rel-twostep, QEMU IC-705 machine with the real
bootloader, sub-CPU firmware model and both installers: ICOM's untagged write of package A over the stock flash, then
full / no file / file added and power-cycled), and the rehearsal through ICOM's own updater on the emulator (docs/STATUS.md
2026-12-21).

## Release 20261217v01: the first TEST release for other IC-705 owners (built 2026-12-17 00:00)

The owner (2026-12-16 evening): a firmware he can give to someone whose radio runs ICOM 1.41, which lets them test.
Tester instructions (EN / PL) in the release folder: `TESTER_README.txt`, `TESTER_README_PL.txt`; everything zipped
as `out/release/open705_20261217v01_tester.zip` (md5 `06d6d3c65d90e68621ed95208f22f238`).

| File | Size | md5 | For |
|---|---|---|---|
| `OPEN705_20261217v01.dat` (package A) | 2162854 | `b2c46c18dbfd78a9c0c89aaf68b77154` | a stock radio (ICOM 1.40 / 1.41); the verified layout (main_len 0x210000 / aux_len 0x110000) |
| `OPEN705_20261217v01_UPD.dat` (package B) = `sdcard/recovery.dat` | 1093584 | `0763b4dc9bd825e5a533d9e10f856471` | a radio on open705 with bootloader 0.3 2236e436080f; flag OFF |
| `OPEN705_20261217v01_UPD_WITH_BL03.dat` | 1093616 | `3b3f0ad5aa8e35831aa137e21d10e02f` | the same with the flag ON |
| `OPEN705_BOOTLOADER_0.3_2236e436080f.bin` | 1048576 | `f2d66d1c188212cb112521192de174bf` | unchanged since v17 |

Parts: bootloader 0.3 2236e436080f (unchanged), firmware-main `fw 20261217v01 2b467eb534d7` (1242588 B; v07 headset mic
gain + fixes + the charge manager; IF-DSP 25Q, FPGA OWN18T), sub-CPU 2.11 (crc `1955d083`). Installer id f2600668a269.

Two changes were needed to build it:
1. **Size rule**: package B came out 25984 bytes over ICOM's verified aux_len 0x110000. The BOOTLDR part is now stored
   LZSS-compressed too (142844 -> 96189 B; package B 1093584 B): `main/installer/policy.c pkg_check()` accepts PKG_T_LZSS on
   BOOTLDR, `main/installer/main.c` decodes it straight into the 1 MiB image (rest FF) before every check it had; `mkrelease.py`
   LZ_TYPES. Tests: rel-policy 128/128 (a compressed synthetic BOOTLDR accepted and decoded, the real bundle's BOOTLDR
   decodes to 'bootloader 0.3 2236e436080f'), rel-check 23/23 (BOOTLDR decoded == out/open705_bootloader.bin trimmed).
   The bootloader itself never reads the bundle (only the installer does), so radios on 0.3 are not affected.
2. **No-ICOM scan**: firmware-main now shows 1144 bytes in 48-byte windows (limit was 0x400): `tx_band` (696 B, RE
   data, as before), `cal_default` (404 B, RE data - already named by the 16-byte icom_scan of v17, now also hit by the
   48-byte windows after the layout moved) and 60 B inside `q65_perm` (the public WSJT-X Q65 permutation matching an
   ICOM index table by coincidence). Tables, not code; limit raised to 0x500 with this reason in `mkrelease.py`.

### Tests on the live emulator :8099 (2026-12-17 night, real installers only; logs + screenshots `out/release_test_night/`)

State before: the owner-mirror (bootloader 0.2 + fw 20261213v15), backup in `out/release_test_night/backup_pre/`.

| # | Test | Result |
|---|---|---|
| T5a | Restore ICOM 1.41 (`705E141.dat` md5 642ea98f) from bootloader 0.2: dryrun, then `YES-RESTORE-ICOM` | **PASS**: 33 of 256 blocks; ICOM 1.41 runs (`t5a_1.png`) |
| T5b | package A through ICOM 1.41's own SD Firmware Update (MENU > SET > SD Card > Firmware Update, file list page 3/3, hold YES) | **PASS**: our fw prompt after 31 s; INSTALL.TXT: all parts decoded (BOOTLDR LZSS 96189 -> 142844), bootloader decision 0, sub-CPU `120E00101E00` -> `O705D1211D01` (67 blocks, boot block crc 0f92c1c0 unchanged), firmware-main 19 blocks + SHA-256, RESULT OK; `ver` = fw 20261217v01 on bootloader 0.3 |
| T6 | the tester's way back: Restore ICOM 1.41 from bootloader 0.3 | **PASS**: 35 blocks, ICOM 1.41 runs (`t6_1.png`) |
| T7 | package A again through ICOM 1.41's updater | **PASS**: fw 20261217v01 on 0.3 |
| T1 | package B on the 0.3 radio (`recovery` on the bootloader console) | **PASS**: decision 0, sub-CPU identical (skipped), firmware-main 17 + 2 identical blocks, SHA-256, RESULT OK |

The emulator was left on release 20261217v01 (not on the owner-mirror).

## Release 20261215v06: files (built 2026-12-15, NOT yet run on the emulator :8099)

| File | Size | md5 | For |
|---|---|---|---|
| `OPEN705_20261215v06.dat` (package A) | 2162854 | `b0dc401ba7600af414a8180ecd231b10` | a stock radio (ICOM 1.40 / 1.41); header main_len 0x210000 / aux_off 0x100000 / aux_len 0x110000 (the verified layout, 33 blocks) |
| `OPEN705_20261215v06_UPD.dat` (package B) = `sdcard/recovery.dat` | 867808 | `5f8b6ddf3686645ec0e1d3cda292175c` | a radio on open705 with bootloader 0.3 2236e436080f; flag "bootloader update allowed" OFF |
| `OPEN705_20261215v06_UPD_WITH_BL03.dat` | 867840 | `399affe59c9f098a13401291b31566b0` | the same with the flag ON (`BL_VARIANT=1`) |
| `OPEN705_BOOTLOADER_0.3_2236e436080f.bin` | 1048576 | `f2d66d1c188212cb112521192de174bf` | unchanged since v17 |

Parts: bootloader 0.3 2236e436080f (unchanged, `flash sha256 0 0xF0000` = `53ad0e63...7729`), firmware-main
`fw 20261215v06 4a024699b073` (`OPEN705_20261215v06.FWM`, 862000 B, md5 `c81b8a6de3b211eb288d81562f2e890b`), sub-CPU 2.11
(crc `1955d083`). Package A sha256 `ca3511cbfcd65f9a46a521bded61568489e0696229741931fe6d80d5ba9df144`. Two builds give
identical md5s.

**What changed against v17**: the first v06 build (installer as in v17, parts stored as they are) gave a package B of
1126016 B, 11904 B more than aux_len 0x110000; `mkrelease.py` then silently made package A with main_len 0x220000 /
range 2 0x100000-0x21FFFF (34 blocks), a layout ICOM's updater never ran with (release test 16/19). That package was
never used. Fix:

1. **Size rule** (below): `mkrelease.py` refuses such a package (hard error); package A always has the verified layout.
2. **Compressed parts**: firmware-main and sub-CPU are stored LZSS-compressed in the bundle (`PKG_T_LZSS`, the format the
   installer already decodes for the bootloader body). Firmware-main 862000 -> 641008 B, sub-CPU 57344 -> 19258 B; bundle
   1064512 -> 805440 B; package B 1126016 -> **867808 B = 246304 B (240.5 KiB, 22 %) below aux_len**. The bootloader part
   stays as it is (its body is already compressed); package A still carries the bootloader both in range 1 and inside
   package B (package B stays one self-contained file, identical in A and on its own).

The installer change (main/installer/policy.c `pkg_part_get`, main/installer/main.c step 1) is covered by the host tests (rel-policy: real
v06 bundle decoded under ASan, crafted and fuzzed compressed parts) and the release test; **it has not run on the target
CPU yet**. Before v06 goes to the radio: on :8099 at least T1 (package B over the 0.3 mirror) and T5b (package A through
ICOM 1.41's SD update), as for v17.

## Size rule (since 20261215v06)

Since v0.5 range 2 holds the step-1 installer instead of package B ("Two-step install" above): the rule below applies to it
(`size_rule` on the step-1 package); package B itself is bounded only by `STAGE2_MAX` (0x580000 since 20261225, before 0x480000; `stage2_rule`) and by the full
installer's IMG of 6 MiB (`main/installer/link.ld`; the image + the decoded sub-CPU part, `mkrelease.py check`).

ICOM's updater was run (emulator T5b, v14 / v15 / v17) only with main_len 0x210000 / aux_off 0x100000 / aux_len 0x110000:
range 1 = flash 0x000000-0x0FFFFF (bootloader region), range 2 = 0x100000-0x20FFFF (package B + FF), 33 blocks. So:

- package A **always** has exactly this layout; a smaller package B is padded with FF to 0x110000 (ICOM writes the same
  33 blocks; the bootloader reads only the length in the `.fwm` header);
- a package B larger than **0x110000 = 1114112 bytes** is a hard error in `mkrelease.py pack` (`size_rule`, before any
  file is written) and in `make_container`; `mkrelease.py check` refuses any package A with another layout or a package B
  over the limit (tests `size_rule_pack_refuses_oversize_b`, `size_rule_check_refuses_34_blocks`, `a_layout_verified`);
- `manifest.json` `B.margin_bytes` = 0x110000 - size of package B (v06: 246304; 20261218 with LZSS: -53248, the nightly
  failed; with deflate since 20261218: 147200). When it gets small: shrink the parts
  (firmware size), compress better (only with a decoder in the installer and its tests), or - a decision for the owner -
  verify a larger layout on :8099 first and only then raise the limit.

### Deflate parts (since 20261218)

BOOTLDR, FWMAIN and SUBAPP are stored as `PKG_T_DEFL` (type bit 0x4000): `"DFL1"`, u32 osz, then a raw deflate stream
(RFC 1951, no zlib header) that must end exactly at the end of the part and decode to exactly osz bytes. `mkrelease.py`
compresses with zlib level 9, window 2^15, memLevel 9, default strategy (`DEFL_ARGS`), the zlib of the pinned build image -
a release reproduces byte for byte only with the same image. The installer's decoder is `main/installer/policy.c
inflate_dec` (no output beyond osz, no read beyond the part, back references only into its own output); its length /
distance base tables are derived from the RFC rule at run time. `PKG_T_LZSS` parts are still accepted; both bits on one
part are refused. Why: the LZSS of the bootloader body format (4 KiB window, matches up to 18 bytes) left package B
53248 bytes over the limit on 20261218; deflate stores the firmware in 810611 instead of 986711 bytes.

## Release 20261213v17: files and the owner's order

| File | md5 | For |
|---|---|---|
| `OPEN705_20261213v17.dat` (package A) | `e75c98c10a71baf5b29f40c50305af52` | a stock radio (ICOM 1.40 / 1.41), ICOM's SD Firmware Update; ICOM's updater writes bootloader 0.3 |
| `OPEN705_20261213v17_UPD.dat` (package B) = `sdcard/recovery.dat` | `38a4ee946b3d34fe1160bd20cc010ae0` | a radio on open705 **with bootloader 0.3 2236e436080f**; flag "bootloader update allowed" OFF |
| `OPEN705_20261213v17_UPD_WITH_BL03.dat` | `60dcbf69a308f16dac9e2feb4de38631` | the same package B with the flag ON: writes 0.3 only with `\OPEN705\ALLOW_BL.TXT` = `2236e436080f` (`BL_VARIANT=1 tools/build_release.sh`) |
| `OPEN705_BOOTLOADER_0.3_2236e436080f.bin` | `f2d66d1c188212cb112521192de174bf` | the region image for `blupdate` (token `YES-BLUPDATE-e9c52781`) |

Parts (both packages B and A): bootloader 0.3 2236e436080f (SHA-256 of 0x000000-0x0EFFFF
`53ad0e63bf45a8313fdf694cc57614621c9f7818de81518678984d00f7747729`), firmware-main `fw 20261213v17 34b4da2a27ab`
(`OPEN705_20261213v17.FWM`, md5 `65206e46cdb6965e23964ba31a33b070`), sub-CPU 2.11 (`O705D1211D01`, crc `1955d083`).
The build is reproducible (two builds, identical md5s).

**The owner's radio runs bootloader 0.2 70f2a8882957**, so package B v17 alone is refused there (installer step 2,
decision -5, before anything is written - shown on :8099, T3a). Order, in the morning with the owner present, DC +
charged battery:

1. `blupdate` to 0.3 per docs/BOOTLOADER.md "blupdate": `OPEN705_BOOTLOADER_0.3_2236e436080f.bin` to the card root as
   `BL03.BIN`; bootloader console `blupdate /BL03.BIN` (checks, prints `YES-BLUPDATE-e9c52781`), then
   `blupdate /BL03.BIN YES-BLUPDATE-e9c52781` (one copy: a power cut during these seconds needs the programmer; on a
   failure a second `blupdate` run is possible from the console). After the restart `flash sha256 0 0xF0000` =
   `53ad0e63...7729` and `ver` = `bootloader 0.3 monitor (built src 2236e436080f)`.
2. Then package B (`OPEN705_20261213v17_UPD.dat` as `\recovery.dat`, menu item 2): bootloader identical -> not written,
   sub-CPU 2.11 identical -> not written, firmware-main v17 written.

Alternative to 1 + 2: `OPEN705_20261213v17_UPD_WITH_BL03.dat` + `\OPEN705\ALLOW_BL.TXT` = `2236e436080f` (the installer
writes 0.3 itself, then v17). Same brick window, but on a write failure the installer can only retry (POWER 3 s = old
bootloader back), it has no console. Both paths were run on :8099 (T3d and M0-M2 below).

## Changes in 20261213v15 (review docs/REVIEW_RELEASE_FABLE.md)

- Bootloader write only with package flag `PKG_F_BL_UPDATE` (off in normal releases) + `\OPEN705\ALLOW_BL.TXT` =
  exact target build id + different full build ids; everything else refuses before any write (review 3, B3).
- `bl_min` compared with the running bootloader (was a tautology, review 2).
- `stay()` dead end replaced by an endless retry loop with POWER short = retry, POWER 3 s = old bootloader back ->
  bootloader menu; a CPU fault during the write uses the same loop (review B4).
- `check_bundle` -> `main/installer/policy.c pkg_check`: every part bounded inside the bundle, NUL-terminated texts, no duplicate
  parts; host fuzz tests under ASan (review 2, header parsing).
- Release scan also over the decompressed bootloader body; MD5 public table reported apart (review 7).
- Accurate ICOM statement instead of "contains NO ICOM code" (review 7); pre-install hash in README / manifest.
- Not changed (bootloader untouched): Restore ICOM allow-list -> open risk 13; XIP-mismatch hypothesis -> open risk 4.

## Before installing (read-only check on the radio)

Package B rewrites nothing in the bootloader region in a normal release, but the radio's bootloader must be the one
the release was built and tested with. On the **bootloader console** (USB console in the bootloader menu) run

    flash sha256 0 0xF0000

(read-only: SHA-256 of flash 0x000000-0x0EFFFF = the bootloader region without its state block). It must print the
value in the release's `README.txt` / `manifest.json` (`bootloader_check.sha256`):

    53ad0e63bf45a8313fdf694cc57614621c9f7818de81518678984d00f7747729   = bootloader 0.3 2236e436080f (20261213v17)
    454cb328dcbd10632931a40a93723e30652cb91192917546b82a115016e39b74   = bootloader 0.2 70f2a8882957 (20261213v14 / v15; the owner's radio today)

- **Equal**: install. The installer's step 5 finds the region identical and writes nothing there.
- **Different**: do **not** install this release (the installer would refuse it in step 2 anyway, before
  anything is written - but at that moment package B has already replaced firmware-main with the installer, see open
  risk 8). Write down the printed value and the output of `ver` on the same console (it names the build:
  `bootloader 0.x monitor (built src <build id>)`), keep the radio as it is (start the present firmware with menu
  item 1 / `boot`), and decide with the owner: either a release built with that bootloader (`BL_IMAGE=`), or a deliberate
  bootloader update - by `blupdate` on the console (a second run is possible there; for v17 the order above), or the
  `_UPD_WITH_BL03` package with its token file (see "What the installer does", step 2).

| File | For | Installed by |
|---|---|---|
| `OPEN705_<ver>.dat` (package **A**) | a **stock** radio (ICOM firmware 1.40 or 1.41) | ICOM's own SD *Firmware Update*, exactly like an official `705Exxx.dat` |
| `OPEN705_<ver>_UPD.dat` (package **B**) = `sdcard/recovery.dat` | a radio that **already runs open705** | the open705 bootloader: `\recovery.dat` + menu item 2, POWER 10 s, or console `fwinstall` |

Both carry the same installer and the same parts:

| Part | Content (release 20261213v17; v15 in brackets) |
|---|---|
| bootloader | `bootloader 0.3 2236e436080f` (md5 `f2d66d1c...`, SHA-256 of 0x000000-0x0EFFFF `53ad0e63...`) [v15: `bootloader 0.2 70f2a8882957`, md5 `baff204d51723d0acebeeb919937549d`, `454cb328...9b74`]; package flag "bootloader update allowed" **off** |
| firmware-main | `OPEN705_20261213v17.FWM` (`fw 20261213v17 34b4da2a27ab`, md5 `65206e46cdb6965e23964ba31a33b070`, IF-DSP 23O) [v15: `fw 20261213v15 d3bc25f73edc`, md5 `2cae55e53cf14a9061938c8c45ed6eae`]: TX_BUILD=1, EEP_WRITE_ENABLE=0, FPGA + IF-DSP built in |
| sub-CPU firmware | open sub-CPU firmware 2.11 (`O705D1211D01`, CRC word `1955d083`, md5 `154dc04e57a2cfd817edb95f007fddc0`), flash 0x2000-0xFFFF of IC901 (STM32L051R8H6, service manual PDF p. 86) |
| notice | GPL-3 notice, versions, source ids |
| installer | `main/installer/` (this work): checks, writes what differs, restarts |

The FPGA and IF-DSP images are not separate parts: they live inside firmware-main (`main/firmware/images`) and the product loads
them from there at every receiver start. Nothing else is needed for a radio that comes up fully working: the EEPROM is
not written by this firmware (EEP_WRITE_ENABLE=0), IC553 and the other chips are not touched.

## Owner instructions

### Radio already on open705 (today's radio): package B

1. Copy `OPEN705_<ver>_UPD.dat` to the root of the SD card and name it **`recovery.dat`** (or copy the content of the
   folder `sdcard/` to the card - it is the same file under that name). Leave the official `705E140.dat` /
   `705E141.dat` in `IC-705/...` as it is.
2. Bootloader menu: on the radio console `bootmenu`, or hold POWER 3 s at power-on (LED from solid to fast).
3. Menu item **2 Install open705** (touch, or POWER short presses to item 2 and hold 1.5 s). The bootloader checks the
   file and writes it (about 20 blocks). Then item **1 Start firmware**.
   Shortcut instead of 2 + 3: hold POWER 10 s at power-on (LED 2.5 Hz), release - the bootloader installs
   `recovery.dat` and starts it.
4. The installer screen shows steps 1-7 (LED blinks fast = do not switch off). On a radio with sub-CPU 2.11 and the
   release's bootloader (v17: 0.3 2236e436080f, after `blupdate`) only the firmware is written (about 15 s), then into
   open705. A sub-CPU that differs is written too (about 30 s). A bootloader that differs is **not** written: the
   installer refuses in step 2, before any write, and goes to the bootloader menu (see "Before installing").
5. Done when the product screen comes up. The card then holds `recovery.done` (the package) and
   `\OPEN705\INSTALL.TXT` (the installer's log, every step with its result).

Console alternative (bootloader console): `fwinstall /OPEN705_<ver>_UPD.dat` then `boot`.

### Stock radio: package A

1. The radio must run ICOM firmware **1.40 or 1.41** (only these two were analysed: same component versions in both
   headers). Charged battery **and** DC supply. A full flash dump of this radio should exist (the owner's: `inputs/dump1.bin`).
2. Copy `OPEN705_<ver>.dat` into the card folder **`IC-705`** (where ICOM's updater lists `.dat` files), and also put
   `OPEN705_<ver>_UPD.dat` in the card root as **`recovery.dat`** (it is the repair file if anything is interrupted;
   the installer creates it anyway).
3. ICOM menu: **MENU > SET > SD Card > Firmware Update**: two warning pages (scroll, YES), "Make a backup on the SD
   Card first?" (YES or NO as you like), the file list (files in the `IC-705` folder, without `.dat`), choose
   `OPEN705_<ver>`, then **hold YES** on "Do you want to start updating?" (a short tap does nothing). ICOM's updater
   checks the file (container MD5, model key; a damaged file gives "Illegal Data." and nothing is written), shows
   "Updating MAIN CPU firmware" (only that step: no sub-CPU, no DSP step) and restarts.
4. The radio starts the open705 bootloader, which starts the installer: it writes our sub-CPU firmware (ICOM's sub
   application is replaced; about 30 s), then the product firmware, and restarts into open705 (1-2 minutes in all,
   LED fast = do not switch off).

### The way back to stock (both cases)

Bootloader menu, with the official `705E140.dat` (or `705E141.dat`) copied to the card root as **`recovery.dat`**:
item **3 Restore ICOM** + YES (or POWER 10 s at power-on, release, press POWER again within 5 s; or console
`restoreicom /recovery.dat YES-RESTORE-ICOM`). The bootloader writes ICOM's complete main flash (boot stage, both
image copies, fonts) byte for byte as ICOM's updater leaves it; ICOM's firmware then starts and **re-flashes ICOM's
sub-CPU application by itself** because it finds a sub-CPU that is not `1.20-E00` (stock behaviour, see "Restore
rule" below). From then on ICOM's own updater works again and accepts any official file.

## What the installer does (main/installer/main.c)

1. **Package check** - `main/installer/policy.c pkg_check()`: bundle header CRC, 3..6 parts, version / model texts
   NUL-terminated, every part 16-aligned and **inside the bundle** (512 <= off, off + len <= bundle length, no 32-bit
   wrap), BOOTLDR / FWMAIN / SUBAPP once each, CRC-32 + SHA-256 of every part; then the firmware-main header (CRC-32 +
   SHA-256 of its payload; firmware-main / sub-CPU parts stored compressed - `PKG_T_LZSS` since 20261215v06, `PKG_T_DEFL` since 20261218. The
   sub-CPU part is decoded into the free RAM after the installer image by `policy.c pkg_part_get()` (1 <= osz <= 4 MiB). Firmware-main
   (6.2 MB since the RADE V2 weights, osz up to its 15 MiB flash region) is **streamed** since 20261225: `policy.c fwm_stream_check()`
   decodes it front to back through a 32 KiB window and checks the `.fwm` header, CRC-32 and SHA-256 on the way, no RAM copy; in
   both cases exactly osz bytes from exactly the whole stream), the bootloader image exactly as `blupdate` checks it (vectors, header, block-0 CRC, body
   decompressed + CRC, empty state block, nothing at the ICOM tag position), the sub-CPU image as `subprog` checks it
   (boot hand-over marker, version text, CRC word). Nothing is written before all of it passed.
2. **Radio check** - flash id 9D6018 and status register (QE set, no block protection); the ICOM model key in the
   bootloader now in flash (= the key ICOM's updater accepted for this radio) must equal the package's: a package for
   another model / region is refused. Then the **bootloader decision** (`policy.c bl_decide()`, every case logged with
   both version texts):
   - the RUNNING bootloader (service block `bl_version`) must be at least the package minimum `bl_min` (0x200) - the
     v14 check compared the package's bootloader with its own minimum (review: tautology);
   - flash 0x000000-0x0EFFFF identical to the package's image: nothing to write (the normal case);
   - otherwise the full build ids (`bootloader 0.2 70f2a8882957` -> `70f2a8882957`, not just "X.Y") are compared, and
     the bootloader is written **only** if (a) the build ids differ, (b) the package header carries the flag
     `PKG_F_BL_UPDATE` "bootloader update allowed" (main/installer/pkg.h; **off in every normal release**, set only by
     `BL_UPDATE_ALLOWED=1 tools/build_release.sh` / `mkrelease.py --allow-bl-update`, and `mkrelease.py check` fails a
     package with the flag unless it is given `--allow-bl-update` too), (c) the card holds `\OPEN705\ALLOW_BL.TXT`
     whose text (blanks / CR / LF around it ignored) is **exactly** the package's bootloader build id, and (d) the
     package's "X.Y" is not older than the running one;
   - every other case - same build id with other bytes, flag off, no token, wrong token, older X.Y, unreadable
     version - refuses the whole install here, before anything is written (bootloader menu after 20 s).
3. **Safety copy** - writes itself (its `.fwm` as it lies in flash) to the card as `\recovery.dat`, reads it back.
   An existing different `recovery.dat` (e.g. an ICOM file) is moved to `\recovery.sav` and put back at the end.
4. **Sub-CPU** - reads the identity; if the open firmware with the package's CRC already runs: nothing. Otherwise the
   update through the stock updater path (main/drivers/subprog.c: FB A1/A2, `ICOM4075S`, our open RAM stub, only flash
   0x2000-0xFFFF; ICOM's boot block 0x0000-0x1FFF is never written), two attempts, then identity + CRC checked.
5. **Bootloader** - only when step 2 decided "write": the old region is copied to RAM (0x20600000) and compared,
   then the package's image is written as `blupdate` writes it (0x010000-0x0FFFFF, then block 0, 1 MiB compare;
   5 attempts per range in a round). A failed round is retried every 10 s for as long as the power stays on (POWER
   short = retry now); **POWER held 3 s** writes the saved old region back instead, and once that is complete in flash
   the installer hands back to the bootloader menu ("previous bootloader was put back"). There is no reset while the
   region is incomplete. `\OPEN705\ALLOW_BL.TXT` is deleted after a successful write.
6. **Firmware-main** - written over the installer itself (it runs from RAM): header block erased first, all other
   blocks, header block last; the flash is then compared with the package and its SHA-256 checked. Since 20261225 the part is
   decoded on the way (`policy.c pstream_*`, 64 KiB per flash block, `main.c fw_reader`); the compare decodes it once more and
   compares every 64 KiB block with the flash (`fl_compare`), then the header block and the payload SHA-256.
7. **Finish** - `confirm()` of this start (not after a bootloader change), `recovery.dat` retired to `recovery.done`,
   log closed, watchdog reset: the bootloader starts the product.

On a failure before a write the reason is on the screen (a fresh page since 2026-12-21: reason, what to do, log file; it used to
scroll away) and in `\OPEN705\INSTALL.TXT`, and after 20 s the radio
goes to the bootloader menu (the installer writes `\OPEN705\CMD.TXT` with a line the bootloader does not know, as the
product's `bootmenu`). A CPU fault restarts the installer (unconfirmed start); after 3 unconfirmed starts the
bootloader stays in its menu (LED code 5). A failed **bootloader** write never ends in a reset while the region is
incomplete: the installer keeps retrying (screen "KEEP POWER ON - retry in 10 s", LED fast) until either the new or
(after POWER 3 s) the old bootloader is complete in flash. A CPU fault during that write enters the same loop (card
logging off: the FatFs state is unknown) and restarts only after one image is complete; only a second fault inside
that loop stops in an endless LED loop. The installer has no console of its own: the bootloader console / menu is
reachable again as soon as one complete bootloader image is in flash.

## Power-cut windows

| Moment | After a power cut | Way out |
|---|---|---|
| Package A: ICOM's updater writes flash `0x000000-0x02FFFF` (the first 3 of the 16 bootloader blocks: our block 0 is the FIRST block it writes, the body in blocks 1-2 follows) | **radio does not start** (our start code finds no matching body; LED 1 s + 2 short) | external flash programmer (CH341A clip on IC704 = IS25LP128F, service manual PDF p. 85; image `inputs/dump1.bin`). Unavoidable with ICOM's writer, which goes from the lowest address up; a few seconds |
| Package A: ICOM's updater writes `0x030000-0x0FFFFF` (rest of the bootloader region: ICOM data -> FF) or `0x100000..` (installer, 17 blocks) | our bootloader starts, firmware-main invalid: with `recovery.dat` = package B on the card it installs it by itself; without it: menu, LED 4 | put package B on the card as `recovery.dat`, menu item 2 |
| Installer steps 1-3 | the installer starts again | none needed |
| Installer step 4 (sub-CPU) | the installer starts again and repeats the sub-CPU update (ICOM's boot block waits for it) | none needed; after 3 interrupted starts: menu item 1 |
| Installer step 5 (bootloader; only with the package flag + `ALLOW_BL.TXT` = build id - never in a normal release) | **radio does not start** | external programmer. Not reachable with a normal release (it refuses a different bootloader in step 2) |
| Installer step 6 (firmware-main) | firmware-main missing (header block erased first): the bootloader installs `\recovery.dat` (the safety copy of step 3) by itself, the installer finishes | none needed (no card / no copy: menu item 2 with package B) |
| Package B: the bootloader writes the installer (menu item 2) | firmware-main invalid: `recovery.dat` is still there (renamed only after success) and is installed by itself | none needed |
| Restore ICOM: block 0 write | does not start (14 of 16,784 flash commands, docs/BOOTLOADER.md) | programmer |

## Package A - what ICOM's updater does with it

Format (built from scratch by `tools/mkrelease.py`, nothing of ICOM's body/aux/component data copied):

| Offset | Content |
|---|---|
| 0x00-0x37 | ICOM's header format fields as in `705E140.dat`: magic `44 00 77 55`, version texts `4.52-E00`, `1.00-000`, sub `1.20-E00`, components `1.41`/`3.06`/`3.00`/`3.00`, the 12-byte block at 0x2C |
| 0x38 / 0x3C / 0x40 | main_len = 0x210000, aux_off = 0x100000, aux_len = 0x110000 - always (size rule: package B <= 0x110000 bytes, padded with FF) |
| 0x44-0x63 | sub-CPU group and both component groups: all lengths 0 |
| 0x64.. | the domain (autokey as ICOM's, state = sum of the version text, 0x4B), body = [our bootloader region 1 MiB][package B][FF to 0x210000] |
| then | MD5 of the domain, three MD5 of empty groups, ICOM's 2-byte trailer |

ICOM's updater (decompile of firmware 1.40, `705/notes_qemu/fwmap/decomp/part_006.c`; the header check function at
line 4928, the verify pass `FUN_2006cd38` line 5113, the writer `FUN_2006dab0` line 5597):

1. **Header check** (before any write): magic and trailer; sub-CPU version text vs the radio's sub-CPU (flag 0x1b),
   four component texts vs the radio (flag bits 0x1c), the 12-byte block vs the radio (flag 0x1d) - each flag means
   "write that part". The texts are those of `705E140.dat`, which are **identical in `705E141.dat`** (checked: only
   the main version text differs, `4.52-E00` vs `4.61-E00`), so on a radio running 1.40 or 1.41 all three flags stay
   0 and ICOM's updater writes neither the sub-CPU nor IC553 nor the other component. Pre-flight of the main image:
   the model key at image +0x40 must be the radio's (`FUN_2002f2f0`), version text at +0x58 >= `3.33-000`
   (`FUN_20078004`): our bootloader body carries the ID block `JEBA88IP1BQAY3AV` / `SX4075 V4.52-E00`.
2. **Verify pass**: MD5 over the whole domain before writing.
3. **Writer, untagged path** (block 0 of the body has no `SX4075 V0.10-000` at 0x4F00): erase the marker block
   0xBF0000; write flash `0x000000-0x0FFFFF` <- body (only blocks that differ, lowest first); write flash
   `0x100000-0x20FFFF` <- the installer; MD5 compared again; no component step (flags 0); restart.
4. Modelled by `tools/install_regions.py model_untagged()` over the owner's flash dump: 33 blocks written,
   everything above 0x210000 except the erased marker block unchanged (`manifest.json`).

If a flag were set (a radio whose components differ from 1.40/1.41): the updater would try the matching step with a
length of 0. For the sub-CPU (flag 0x1b) that would start ICOM's sub flasher with an empty stub - ICOM's firmware
1.40/1.41 re-flashes its own sub-CPU at every start when it is not `1.20-E00`, so on a radio running ICOM's firmware
the flag is always 0. For IC553 (0x1c) the step would unprotect the chip and fail with -0x13 before writing (no data
change); main flash already holds open705 then and the radio starts it. Package A is therefore only for 1.40 / 1.41.

## Restore rule

Flashing an original ICOM `.dat` must return the whole radio to stock. After package A ICOM's updater is gone with
ICOM's firmware, so the official file goes in through the open bootloader's **Restore ICOM** (accepts 705E140 and
705E141: header layout, container MD5, boot-stage tag, model key; a file not on the built-in list is logged, not
refused). What it covers:

| Part | Changed by open705 | Put back by |
|---|---|---|
| main flash 0x000000-0xFFFFFF | bootloader + firmware-main | Restore ICOM: all 16 MiB = ICOM's end state (emulator: `emu/test_restore.py`; :8099 2026-12-06 with 1.40 and 2026-12-13 with 1.41, T5a / T6) |
| sub-CPU application 0x2000-0xFFFF | open firmware 2.11 | ICOM's firmware at its first start (`FUN_2006c1f4` -> `FUN_2006c2bc` -> `FUN_2006b78c` when the sub is not `1.20-E00`; shown on :8099 2026-12-13, T5a / T6); its boot block was never written |
| IC553 (FPGA / DSP flash), EEPROM, other chips | nothing (the product loads FPGA / IF-DSP from its own image into RAM; EEP_WRITE_ENABLE=0) | - |

**J family (since 20261220, "Sub-CPU safety" below):** ICOM's J files carry no sub-CPU image and ICOM's J firmware never
programs the sub-CPU, so the second row does not hold there. On a J radio the installer replaces the sub-CPU application only
with a verified backup of it on the card, and the way back is two steps: the installer's restore mode (backup back into the
sub-CPU, firmware-main invalidated), then Restore ICOM with `705J140.dat` / `705J141.dat` through the J-keyed bootloader. Run
on a private QEMU instance with ICOM J 1.40 (docs/REGIONS.md section 6): afterwards the 16 MiB flash equals the end state of
`705J141.dat` (0 of 256 blocks differ) and the sub-CPU flash is byte-identical to the original.

## Families and file names (since 20261220)

`tools/build_release.sh` builds every package for both ICOM firmware families (`REGIONS="EU JA"`, docs/REGIONS.md):

| File | For |
|---|---|
| `OPEN705_<ver>_EU.dat` | package A, a stock radio with ICOM's E firmware (version screen `...-E00`: Europe, USA, every export version) |
| `OPEN705_<ver>_JA.dat` | package A, a stock radio with ICOM's J firmware (`...-J00`, Japan) |
| `OPEN705_<ver>_UPD.dat` = `sdcard/recovery.dat` | package B for the E-keyed bootloader (unchanged name) |
| `OPEN705_<ver>_JA_UPD.dat` = `sdcard_JA/recovery.dat` | package B for the J-keyed bootloader |
| `OPEN705_<ver>_UPD_WITH_BLxx.dat`, `OPEN705_<ver>_JA_UPD_WITH_BLxx.dat` | package B with "bootloader update allowed" |
| `OPEN705_BOOTLOADER_<x.y>_<id>.bin`, `..._JA.bin` | the bootloader region images (blupdate) |
| `manifest.json` (EU), `manifest_JA.json` | the checks of each family |

The two families have the same parts; only the bootloader's 32-byte ICOM ID block (model key + version text,
`tools/blrekey.py`: the pinned image re-keyed, start code and build id unchanged; J -> E gives the pinned image back byte for
byte) and package A's header fields (`tools/icom_format.py` FAMILY) differ. A radio of the other family refuses the file before
anything is written: ICOM's updater ("Illegal Data", shown on QEMU with ICOM J 1.40 for the EU package), the installer and
the bootloader compare the model key. The EU packages are checked against `705E140.dat` and scanned for ICOM bytes when that
file is present; the JA packages are packed with `tools/relpack.py --region JA` (same parts, so the EU scan covers them).

**File names:** ICOM's updater lists only files whose name before `.dat` has **at most 23 characters** (QEMU, ICOM J 1.40:
names of 19-23 characters listed, 24-35 not; E assumed the same - its list showed the 19-character names of earlier releases).
Package A names are therefore `OPEN705_<ver>_EU` / `_JA` (22 characters); `build_release.sh` refuses a longer one,
`emu/test_regions.py package_a_names_listed_by_icom` checks the release. Package B names are not read by ICOM's updater.

Up to v0.4 package A was called `OPEN705_<ver>.dat` (E only); release.conf keeps v0.4's sums, its JA sums are empty.

## Sub-CPU safety (since 20261220)

The sub-CPU application (STM32L051, 0x2000-0xFFFF) is the one part Restore ICOM puts back only on the E family. Facts the design
rests on:

- ICOM's sub-CPU boot block **erases the whole application when it receives a stub, before the stub runs**
  (docs/SUB_BOOTLOADER.md section 1 step 7). The open stub's read-back (command 09) therefore never sees the old application:
  **the installer cannot take a backup of it.** Shown with the real boot block in the STM32 model (`sub/emu/test_subprog.py
  BootListAndBackup`: after a refusal on the boot block the application region reads all zero).
- No flash area of the main CPU survives Restore ICOM (it writes all 16 MiB; 0xFF0000 is the bootloader's self-test scratch),
  so a backup can live only on the SD card (and wherever the owner keeps a copy).

What the installer does in step 4 (`main/installer/policy.c sub_classify / sub_decide`, host-tested in `emu/inst/test_policy.c`):

| Sub-CPU reports | Radio family (package key = bootloader key) | Decision |
|---|---|---|
| open705, the package's CRC | any | not written |
| open705, another CRC | any | written |
| ICOM E 1.20 (`120E00101E00`) or no identity | E | written (ICOM's E firmware restores its own image) |
| anything else (J, another version, unknown), or E / no identity on a J radio | any | written **only with a verified backup** on the card; otherwise the install stops before anything but the identity request reached the sub-CPU |
| the same, no backup, but the consent file | J only | written; the original is lost for good (below) |

The backup: `\OPEN705\BACKUP\SUB_<identity>_<CRC-32>.BIN`, 65536 bytes (whole sub-CPU flash, SWD dump) or 57344 (application).
Checked: CRC-32 = name, the boot block's hand-over markers (`subprog_check_image`), the identity's version text (`120J00...` ->
`1.20-J00`) inside the application, not erased, not an open705 image; exactly one file per identity. Its name goes into
`\OPEN705\BACKUP\SUB_ACTIVE.TXT` (read back) before the first sub-CPU write; a later run without an identity (application erased
by an interrupted write) uses that file.

Boot blocks: `subprog_job.boot_crcs` (new): the open stub reads the boot block (after the application is erased) and refuses
with `SUBPROG_E_BOOTUNKNOWN` before the first block is programmed unless its CRC-32 is ICOM's E one (`0f92c1c0`) or that of the
radio's own 64 KiB backup. With a backup the original application is then written back at once (also after any other failure
past the handshake). On an E radio without a backup an unknown boot block leaves the application erased; Restore ICOM with the
E file puts ICOM's boot block and application back (ICOM's E firmware rewrites a differing boot block).

**Without a backup, J radios only (since 2026-12-21, `docs/REGIONS.md` section 7).** A J radio cannot be read over SWD, so its owner may
give the original sub-CPU firmware up: `\OPEN705\BACKUP\NO_BACKUP.TXT` with two lines, the sentence
`I ACCEPT THAT THE ORIGINAL SUB-CPU FIRMWARE IS LOST FOREVER` and the sub-CPU identity of the refusal screen. `policy.c sub_consent_check` accepts exactly that. It
stands in for a missing backup and for nothing else; it is never shipped (a release folder must not contain it), and it is renamed to
`NO_BACKUP.OLD` after use. `INSTALL.TXT` logs the consent with the old identity; `SUB_LOST.TXT` records it before the first write.
**The remaining risk:** the boot-block check comes after ICOM's boot block has erased the application. If a J boot block is not
`0f92c1c0`, the consented install ends with an EMPTY sub-CPU (screen dark, no original to put back). The installer then saves the boot block
as `SUB_BOOT_<CRC-32>.BIN` and says so; the ways out are in `docs/REGIONS.md` section 7. Do not use Restore ICOM in that state.
Restore ICOM on a consented radio brings back ICOM's J main firmware only, never the J sub-CPU firmware: **not stock** (section 8).

Restore mode (`\OPEN705\RESTORE_SUB.TXT` = `RESTORE-SUB-CPU`, any package B of the radio's family): steps 1-2 as usual, then
the recorded backup goes back into the sub-CPU (every block read back and compared, identity checked afterwards), the token is
deleted, `\recovery.dat` (the installer itself) renamed to `recovery.done`, firmware-main's header block erased, restart into the
bootloader menu for Restore ICOM. Bootloader 0.6 cannot refuse "3 Restore ICOM" on a J radio whose sub-CPU still runs open705
(docs/INSTALL_FROM_ICOM.md says how to get out of that state).

## Integrity and version rules (summary)

- Package B: bootloader-level header CRC + payload CRC-32 + SHA-256 (the bootloader refuses a damaged file before
  writing); inside, every part again CRC-32 + SHA-256 and each part's own format check.
- Package A: ICOM's container MD5 (checked by ICOM's updater before writing) + the same inside checks by the installer.
- Model: package A by ICOM's updater (model key); package B by the installer (model key of the bootloader in flash).
- Versions: release version = firmware-main version (`YYYYMMDDvNN`, checked at build and in the installer); the
  bootloader is never written unless package flag + `ALLOW_BL.TXT` = build id + different build ids (step 2); no
  bootloader downgrade; parts that are already identical are not written; the log names old and new versions.
- Same file name every time: `recovery.dat` in the card root (package B); `build_release.sh` writes it as
  `sdcard/recovery.dat`.

## Build

    scripts/build_fw.sh                      # product firmware (if changed)
    tools/build_release.sh             # REL_VERSION=YYYYMMDDvNN for another number

Inputs: `out/fw/OPEN705_<fwver>.FWM`, `out/open705_bootloader.bin` (= the radio's bootloader; BL_IMAGE= for another),
`sub/out/open705_sub_diag.bin` (SUB_VERSION=0211), `inputs/705E140.dat` (header format + trailer only).
`tools/mkrelease.py check A B ref` re-checks finished packages (also run by the build): structure, both re-decoded,
modelled ICOM write over `inputs/dump1.bin`, and the scan for ICOM data (below).

## No ICOM code - what the scan finds

`mkrelease.py` compares every part with everything in the reference `705E140.dat` (decoded main domain, main image
decompressed, sub-CPU group, both component groups; 48-byte windows) and fails the build beyond the reviewed matches.
Since 20261213v15 it also scans the bootloader body **decompressed** (`mkbl.body_of`; in the region image it is
LZSS-compressed, so the "bootloader" row alone could not see it - review section 7). Windows lying wholly inside a
public constant table (`PUBLIC_TABLES`: the RFC 1321 MD5 table) are listed as `public_constants`, not counted:

| Part | Bytes equal to ICOM data | What it is | Status |
|---|---|---|---|
| installer code | 0 | - | clean |
| firmware-main | 1548 (20261221v91, limit 1548 since owner review 2026-12-22) | `cal_default` 388 (rtcore/cal.c), `tx_band` 696 (rtcore/tx_tab.c), CTCSS tone list in 0.1 Hz 2 x 48 (`ctcss_dhz`, `pmr_ct`), DCS codes + PMR tables 308 (`icom_ct`, `pmr_dcs`), `q65_perm` 60 (the byte run 04 05 06 .. 23, WSJT-X, coincidence) | RE / public standard tables, allowed (owner rule 2026-12-09, limit reviewed 2026-12-22) |
| sub-CPU | 224 | `lo_tab` (sub/subfw): PLL LO register table | RE data, allowed |
| bootloader (region, body compressed) | 0 since bootloader 0.3 (limit 0; the releases carry 0.7) | bootloader 0.2 had 288 here: the start code RAM part (`main/bootloader/start/cpu.S`, flash 0x808-0x994): 172 bytes ARM's reference `cache_setway` loop, 60 bytes CP15 idioms, **56 bytes the compiled loop of ICOM's `pwrk_poll`** | clean; a 0.2 bootloader can no longer go into a release |
| bootloader body (decompressed) | 0 (+ 212 public) | 212 bytes inside the MD5 T table (`md5.o .rodata.T`, body 0x18dc0-0x18e94): public RFC 1321 constants | clean |
| package A header | 0x38 bytes | ICOM's header format fields (version texts) | format, allowed |

Limits of the scan (review section 7, unchanged): 48-byte windows at 4-byte steps (shorter or unaligned runs pass);
ICOM's component groups are compared as stored (enciphered), so "no ICOM FPGA / DSP bytes" rests on provenance.

**All four ICOM files, both families (since 2026-12-22, release v0.8):** the scan alone is `mkrelease.icom_scan_packages(A, B, ref)`
(`cmd_check` calls it with its reference); `icom_windows` takes a J file too (705J140 / 705J141 carry no sub-CPU group: their
windows are the main domain and the component groups). rel-check scans the EU pair against `705E140.dat` (all rules) and
`705E141.dat` (`icom_scan_e141`); rel-regions runs every rule of the JA pair against `705J140.dat` and the scan against
`705J141.dat` and `705E140.dat` (`ja_packages_check_and_icom_scan`). Result on fw 20261222v97 (EU and JA, with and without
the bootloader variant): firmware-main 1548 B against each of the four files (the same tables), sub-CPU 224 B against the E
files and 0 against the J files, every other part 0.

**20261213v17** (bootloader 0.3): the 48-byte release scan gives bootloader region **0**, decompressed body **0**
(+ 212 public MD5 bytes), installer code 0, firmware-main 784 (`tx_band` + `hamb`, RE data), sub-CPU 224 (`lo_tab`,
RE data), notice 0. In addition `tools/icom_scan.py` (16-byte windows at every byte offset, against every ICOM image
in inputs/, runs classified) was run over every part of the package (`out/release_test_v17/scan_package.sh`, logs and
JSON in `out/release_test_v17/scan/`):

| Part | icom_scan result | Classification of the runs |
|---|---|---|
| bootloader 0.3 region (start code + decompressed body, with build/boot.sym, svc.sym, svc.map) | **CLEAN**, 0 findings | vectors 2, icom_id 1 (model key / tag = format data), public 3, fatfs 3, text 7, idiom 23 |
| installer code (`--control`, no symbols) | 1 run | the ARM vector table `ldr pc, [pc, #0x18]` x 8 (+0x20, 33 bytes) = the vectors idiom (the tool allows it only at offset 0); idiom 15, text 3 |
| firmware-main (`--control`; mapped to build/fw/fw.sym by hand) | 18 runs | vector table (1); `ldr r0, [pc]; bx lr` getters (`power_wake_name`, 16 B) and a `str r5, [r4, #n]` x 4 sequence (`dsp_ifboot`, 16 B) = compiler idioms; RE data tables `tx_band` 696 B, `hamb` 89 B, `cal_default` 404 B, `ax_t` 16 B, `xs` 22 B; power-of-2 / power-of-10 constant tables (`v_edge`, `v_dial`, 18-27 B, and two 18-23 B linear tables in the built-in image area); 6 runs of 16-18 B inside our font bitmap `ufb_dig_l` matching ICOM bitmap data by coincidence (mostly 00 / FF) |
| sub-CPU 2.11 (`--control`; mapped to sub/build/subfw.elf) | 7 runs | RE data: `lo_tab` 224 B, `pll_tab` (3 runs, descending index tables), `range` 20 B, and two literal pools of STM32 register addresses / masks (`board_gpio_standby`, `spi_reset`, 16-21 B) |
| NOTICE, package A header [0:0x64] | CLEAN | (the header's ICOM format fields are shorter than 16 B windows of ICOM's images) |

Result: no ICOM instruction sequence anywhere in the package; what matches is format data, public tables, compiler
idioms and RE data (allowed, owner rule 2026-12-09) - hence the statement "Contains no ICOM code. It uses RE-derived
data tables and the header format of ICOM's SD update file". `cal_default` (404 B, firmware-main) is newly named by
this finer scan; like `tx_band` it is a table, not code. The `--control` runs have no automatic fatfs/public classes,
so their remaining runs were classified by hand from the symbol files.

## Tests (2026-12-13)

### Release 20261213v17 on the live QEMU emulator :8099

State before: the owner-mirror (bootloader 0.2 70f2a8882957 + `fw 20261213v15` + sub-CPU 2.11); backup of every
state file in `out/release_test_v17/backup_pre/`. Drivers / logs / installer logs / screenshots / scans in
`out/release_test_v17/`. Only release files were installed (plus the 0.2 image taken from the v15 package for the
way back).

| # | Test | Result |
|---|---|---|
| T3a | **release package B v17 (flag off, bootloader 0.3) on the 0.2 radio** = the owner's situation | **PASS**: decision -5, refused in step 2, nothing written; region hash `454cb328...` before / after |
| T3b | `_UPD_WITH_BL03`, no `ALLOW_BL.TXT` | **PASS**: decision -6, refused, hash unchanged |
| T3c | `_UPD_WITH_BL03`, token `70f2a8882957` (the running build) | **PASS**: decision -7, refused, hash unchanged |
| T3d | `_UPD_WITH_BL03`, token `2236e436080f` | **PASS**: decision 1, 0.3 written (3 + 1 blocks, 1 MiB compare), token deleted; hash `53ad0e63...` = the 0.3 image; v17 runs, `ver`: bootloader 0.3 (300) |
| T1 | release package B on the 0.3 mirror | **PASS**: decision 0 (not written), sub-CPU identical, firmware-main 13 blocks + SHA-256, `confirm()` 0 (0.3's confirm), v17 runs |
| T5a | Restore ICOM (705E141.dat) from bootloader 0.3 (dryrun, then `YES-RESTORE-ICOM`) | **PASS**: 16 MiB flash byte-identical to ICOM 1.41's end state; ICOM re-flashes its sub-CPU (md5 `2aaab4ad...`) |
| T5b | package A v17 through ICOM 1.41's SD Firmware Update (hold YES) | **PASS**: ICOM wrote bootloader 0.3 + installer; decision 0; sub-CPU `120E00101E00` -> `O705D1211D01` (67 blocks, boot block crc unchanged); v17 runs on 0.3; hash `53ad0e63...` |
| M0 | `blupdate` 0.3 -> 0.2 (the 70f2a image) | **PASS** (token `YES-BLUPDATE-f1de0831`): 0.2 again, v17 starts under 0.2 |
| M1 | **owner order step 1**: `blupdate /BL03.BIN`, then with the token printed in README.txt | **PASS**: the dry run printed exactly `YES-BLUPDATE-e9c52781` (= README); written, hash `53ad0e63...`, `ver` 0.3 2236e436080f |
| M2 | **owner order step 2**: release package B | **PASS**: decision 0, sub-CPU skipped, firmware-main v17 written and verified, v17 runs |

Afterwards back to the owner-mirror with `blupdate` 0.2 + release package B **v15**: the whole 16 MiB flash and the
sub-CPU flash are **byte-identical to the backup taken before the tests**; `fw 20261213v15` on bootloader 0.2.
Card: `IC-705/OPEN705_20261213v17.dat` added, `recovery.done` = v15 package B, no `ALLOW_BL.TXT`, no `BL0x.BIN`.
Note: one `recovery` console call dropped its connection while the host was busy with the icom_scan run (emulator speed
0.77); checked: nothing had been installed, the test was repeated (T3a above).

### Release 20261213v15 on the live QEMU emulator :8099

State before: bootloader 0.2 70f2a8882957 (`flash sha256 0 0xF0000` = `454cb328...`) + `fw 20261213v14` + open
sub-CPU 2.11 = the owner's radio; every state file backed up in `out/release_test_v15/backup_pre/`. Driver
`out/release_test_v15/live.sh` / `live.py` / `neg.sh`, test packages by `mk_v15_testpkgs.sh` (all
`*_TEST_NOT_FOR_RADIO.dat`), installer logs `t*_INSTALL.TXT` and screenshots in `out/release_test_v15/`.
Release files: A md5 `b64c6de2151fc70af23b8d600cb8dbe5`, B md5 `67eee33cfbc5e1d0ab2dad534fc36e26`.

| # | Test | Result |
|---|---|---|
| T1 | release package B (`recovery` + `boot`), pre-check `flash sha256 0 0xF0000` first | **PASS**: hash = `454cb328...`; flags 0; bootloader decision 0 "= the package's: not written"; sub-CPU crc 1955d083 = package, not written; firmware-main 13 blocks + SHA-256; `confirm()` 0; `fw 20261213v15 d3bc25f73edc` runs |
| T2a | corrupt FWMAIN part, outer `.fwm` re-sealed | **PASS**: `pkg_check`: "a part of the package is damaged" -> nothing written, menu; region hash unchanged |
| T2b | bootloader part with model key `TESTMODELKEY0000` | **PASS**: "model key: radio 'JEBA88IP1BQAY3AV', package 'TESTMODELKEY0000'" -> refused in step 2 |
| T3a | **other bootloader build f5c44c9332cd, package flag OFF, and the correct token `f5c44c9332cd` on the card** (the v14 T3 package wrote it silently) | **PASS**: decision -5 "does not allow a bootloader update" -> refused in step 2 (no safety copy, no sub-CPU step, nothing written); region hash `454cb328...` before and after |
| T3b | f5c44c9332cd, flag ON, no `ALLOW_BL.TXT` | **PASS**: decision -6, refused, hash unchanged |
| T3c | f5c44c9332cd, flag ON, `ALLOW_BL.TXT` = `70f2a8882957` (the running build, not the target) | **PASS**: decision -7, refused, hash unchanged |
| T3d | f5c44c9332cd, flag ON, `ALLOW_BL.TXT` = `f5c44c9332cd` | **PASS**: decision 1, old region saved, written 3 + 1 blocks, 1 MiB compare, token deleted; hash = `1edd08db...` = the f5c44 image; v15 runs under it |
| T4 | back: 70f2a8882957, flag ON, token `70f2a8882957` | **PASS**: written 3 + 1 blocks, token deleted, hash `454cb328...` again |
| T5a | Restore ICOM with 705E141.dat (console `restoreicom /recovery.dat YES-RESTORE-ICOM`, dryrun first) | **PASS**: 16 MiB flash byte-identical to the T5a end state of 2026-12-13 (`out/release_test/flash_after_restore141.bin`); ICOM 1.41 starts and re-flashes its sub-CPU image (md5 `2aaab4ad...`) |
| T5b | package A v15 through ICOM 1.41's SD Firmware Update (MENU > SET > SD Card > Firmware Update, YES, backup NO, `OPEN705_20261213v15`, hold YES) | **PASS**: "Firmware updating has completed", restart -> our bootloader -> installer: decision 0 (ICOM wrote our bootloader = package), sub-CPU `120E00101E00` -> `O705D1211D01` (67 blocks, boot block crc 0f92c1c0 unchanged), firmware-main 13 blocks -> v15 runs; region hash `454cb328...`, sub flash md5 = the pre-test backup |
| T6 | corrupted package A | not repeated for v15 (ICOM's container-MD5 check is independent of the installer change; v14 T6 PASS; offline `negative_corrupt_a`) |

Not testable on :8099: a flash write failure (the retry loop / POWER-3-s put-back) - host tests only.
Left on :8099: bootloader 0.2 70f2a8882957 + `fw 20261213v15 d3bc25f73edc` + open sub-CPU 2.11 (= the owner's
radio). Card: `IC-705/OPEN705_20261213v15.dat` added, `recovery.done` = 705E141.dat (renamed by Restore ICOM), no
`ALLOW_BL.TXT`.

### Release 20261213v14 on the live QEMU emulator :8099 (real installers only, as the emulator rules require)

State before: bootloader 0.2 70f2a8882957 + diagnostics 0.8 + open sub-CPU 2.11 (= the owner's radio with another
firmware-main); backup of every state file in `out/release_test/backup_pre/`. Driver: `out/release_test/live.py`
(run by `live.sh` in a container); logs, screenshots and the installer logs `t*_INSTALL.TXT` in `out/release_test/`.
Packages: the release files above (md5 `8a51912c...` / `b5492e98...`) unless a test package is named.

| # | Test | Result |
|---|---|---|
| T1 | package B on the owner-mirror: `recovery` + `boot` (bootloader menu item 2 + 1) | **PASS**: package checked, safety copy written and read back, sub-CPU `O705D1211D01` crc 1955d083 = package -> not written, bootloader = package -> not written, firmware-main 13 blocks written + SHA-256 verified, `confirm()` 0, `recovery.dat` retired, restart -> `fw 20261213v14` runs (`ver`). First run found two installer bugs (a `%.8s` the minimal printf does not have -> data abort; the 3 unconfirmed starts sent the radio to the menu as designed), fixed before every later run |
| T2a | corrupt part (FWMAIN byte flipped, outer `.fwm` re-sealed so the bootloader accepts it; `T_CORRUPT_UPD_TEST_NOT_FOR_RADIO.dat`) | **PASS**: "part FWMAIN ... DAMAGED" -> nothing written, bootloader menu after 20 s (CMD.TXT); bootloader and sub-CPU untouched |
| T2b | wrong model (bootloader part rebuilt with model key `TESTMODELKEY0000`; `T_WRONGMODEL_UPD_TEST_NOT_FOR_RADIO.dat`) | **PASS**: "model key: radio 'JEBA88IP1BQAY3AV', package 'TESTMODELKEY0000'" -> refused before any write, menu (screenshot `t2b_1.png`). `build_release.sh` itself refuses to make a package A of such a bootloader |
| T3 | bootloader update path (package with bootloader build f5c44c9332cd; `T_OLDBL_UPD_TEST_NOT_FOR_RADIO.dat`) | **PASS** (v14 behaviour, the review's B3 finding - since v15 refused without flag + token, see T3a-d above): bootloader written (3 + 1 blocks) and compared over 1 MiB, firmware-main written, the new bootloader starts v14 |
| T4 | release package B back over T3 | **PASS**: bootloader region = `out/open705_bootloader.bin` again |
| T2c | interrupted writes | power cut before the installer started and in step 3 (safety copy): **PASS**, the next start completes; a cut inside step 6 (0.8 s window) could not be placed from outside (the emulator flushes the flash file only 0.5 s after the last write; two tries landed in step 3 and after completion, both fine). The state such a cut leaves (header block erased first) was made with the bootloader's own `flash erase main YES-MAIN-ERASE` + `recovery.dat` = package B, then a reset: **PASS**, the bootloader installed `recovery.dat` by itself, the installer finished, v14 runs |
| T5a | Restore ICOM with the official **705E141.dat** (not on the built-in list) | **PASS**: 16 MiB = ICOM 1.41's end state in every region; ICOM 1.41 starts and **re-flashes ICOM's sub-CPU application by itself** (sub flash = the .dat's image, md5 `2aaab4ad...`): the restore rule, shown on :8099 for the first time |
| T5b | **package A through ICOM 1.41's own SD Firmware Update** (hold YES) | **PASS**: "Updating MAIN CPU firmware", ICOM wrote exactly flash 0x000000-0x20FFFF (33 blocks, = the model), restart -> our bootloader -> installer -> sub-CPU flashed from ICOM's `120E00101E00` to `O705D1211D01` (67 blocks, 224 verified, boot block crc unchanged) -> firmware-main -> v14 runs. Flash = release bootloader + v14; sub-CPU app = 2.11, boot block unchanged |
| T6 | Restore ICOM again from the package-A state, then a **corrupted package A** (one bit in the domain) in ICOM's updater, then the real package A again | **PASS**: ICOM end state + sub-CPU re-flashed to ICOM's image again; corrupted file: **"Illegal Data."**, flash unchanged; real package A: v14 + sub 2.11 again |

Left on :8099: bootloader 0.2 70f2a8882957 + firmware-main `fw 20261213v14` + open sub-CPU 2.11 (= the owner's
radio). On the card: `IC-705/OPEN705_20261213v14.dat`, `IC-705/705E141.dat` (copy), `recovery.done` (package B).

Emulator limits: ICOM's runtime component versions come from the emulator's models (flags 0x1c / 0x1d stayed 0
there; on a real radio they come from the chips - same values expected since 705E140 and 705E141 carry identical
component fields); emulated time runs faster in the flash / SD models than on the radio (a full package A run took
about 25 s there; plan 1-2 minutes on the radio).

### Offline suite

**20261215v06** (2026-12-15): `scripts/dk.sh t-rel-check python3 -u emu/test_release.py out/release/20261215v06` **23/23 PASS**
(19 + `a_layout_verified`, `size_rule_pack_refuses_oversize_b`, `size_rule_check_refuses_34_blocks`, `b_parts_compressed`;
the first v06 build without the fix: 16/19). `scripts/test_all.sh rel-policy` **123/123 PASS** (+ `t_lzss`: decoder, crafted
compressed parts - flag on BOOTLDR / NOTICE, wrong magic, osz 0 / > 4 MiB / larger than the RAM buffer / longer or shorter
than the stream, truncated stream, trailing bytes; the real v06 bundle's FWMAIN and SUBAPP decoded and checked by their
own format, cut by one byte and osz + 1 refused; 50 000 fuzz runs seeded with a compressed part; every accepted fuzzed
bundle also goes through `pkg_part_get` under ASan).

`scripts/test_all.sh rel-check` (`emu/test_release.py`, 16 tests; default = the newest `out/release/<ver>`): every build
rule (`mkrelease.py check`), the `sdcard/` copy, package B as bootloader 0.2 checks it, the parts, corrupt part
(re-sealed) / corrupt outer / corrupt container MD5 / wrong model key, the header fields equal to 705E141's, ICOM's
write over the owner's dump (`model_untagged`), the block-0-first order that makes the package-A brick window; since
v15 also: the accurate ICOM statement in NOTICE and installer (`b_parts`, `installer_text_accurate`), the package flag
"bootloader update allowed" off and refused by the release rules (`bundle_flags_bl_update_off`), the decompressed
bootloader body in the ICOM scan (`scan_covers_decompressed_body`), the pre-install hash in manifest + README
(`manifest_bootloader_check`), crafted bundles refused by `parse_bundle` (`crafted_bundles_python`).
20261213v15: **16/16 PASS** (the five new tests failed against v14 / the old tools first: 10/16).

`scripts/test_all.sh rel-policy` (`emu/inst/test_policy.c` + `main/installer/policy.c`, host gcc:13 with ASan + UBSan, 94 checks):
build-id parsing; `bl_decide` (identical / flag off with and without token / no token / wrong, partial, upper-case,
two-line, "X.Y" tokens / same id other bytes / older X.Y / the bl_min case the v14 tautology let through / unreadable
versions); `bl_write_loop` (500 failed rounds without giving up, POWER held -> old image back, failed put-back -> new
again); `pkg_check` on 40 crafted bundles (off = end, off+len one past, 32-bit wrap, 4 MiB len, off in the header,
unaligned, len 0 / 0xFFFFFFFF, nparts 0/2/7/max, no NUL in version / model, duplicate / missing parts, CRC / SHA /
data damage) and 200 000 random mutations of a synthetic bundle + 300 of the real v15 bundle, each in a buffer of
exactly its length (any read outside = ASan abort). A mutation check (off+len bound removed) ends in an ASan
heap-buffer-overflow, i.e. the fuzz does see the bound the review found missing. **94/94 PASS**.

## Open risks

1. **Package A has never run through ICOM's updater on a real radio** - only on the emulator (T5b, T6). The
   emulator runs ICOM's real firmware but models the chips; on hardware the runtime component versions (flags
   0x1c / 0x1d) and the real flash timing are unproven.
2. Package A's brick window: ICOM's updater writes our block 0 first; a power cut until blocks 1-2 (the bootloader
   body) are written as well leaves a radio that does not start (programmer). 3 blocks, about 1-2 s. DC + battery.
3. The installer has run only on the emulator. On the radio its pieces have run in other images (bootloader flash
   code `main/bootloader/core/flash.c`, the sub-CPU updater `main/drivers/subprog.c` in the diagnostics, `lcd.c`), not this combination.
4. Bootloader write by the installer: since 20261213v15 only with the package flag (off in normal releases) + the
   token file + different build ids. When it happens: one copy, power cut = programmer; the unexplained "verify (XIP)
   mismatch" of the first `blupdate` on the radio (docs/STATUS.md 2026-12-07; review: dummy XIP read at 0x18010000 =
   the first address of the failing block, unproven) may hit it too - the installer now retries without end and
   re-checks the whole region before each round, so a stale-read failure converges; POWER 3 s puts the old image back.
   The retry loop and the put-back have run only in the host tests (no flash failure can be injected on :8099).
5. Restore ICOM has never run on the real radio (block-0 window of 14 flash commands); the sub-CPU re-flash by
   ICOM's firmware was shown on the emulator only (and the power cut during that re-flash is untested: ICOM's own
   boot block would wait for the next attempt, as after any interrupted ICOM sub update).
6. Package A is for ICOM 1.40 / 1.41 only (header fields). Older ICOM firmware: update to 1.41 with ICOM's file first.
7. Firmware-main downgrade is not blocked (only the bootloader is): an older package B installs an older product.
8. After a package B install from the menu the firmware-main is the installer until it finished; a refusal (wrong
   model, damaged part) leaves the installer as firmware-main and the radio in the bootloader menu - install the
   right package (or the previous `.fwm`).
9. ~290 bytes of the bootloader start code are byte-identical to ICOM's loader routines (see the scan table); 56 of
   them are ICOM's compiled `pwrk_poll` loop. The NOTICE of 20261213v14 said "contains NO ICOM code" - not literally
   true. 20261213v15 said "Contains no ICOM firmware, DSP or FPGA code; bootloader 0.2 start code contains a
   56-byte register-poll sequence matching ICOM's loader (to be replaced)". **Resolved in 20261213v17**: bootloader 0.3
   has own code only (scan above), the statement is "Contains no ICOM code ...". The owner's radio keeps 0.2 until step 1.
10. The product's `bootmenu` failed on the emulator right after the card was pulled and pushed in while the product
    ran (its card mount is not refreshed): use POWER 3 s at power-on in that case.
11. A cut at the very end of step 6/7 can leave `recovery.dat` (= package B) on the card. Harmless (the bootloader
    only uses it on a missing firmware-main or POWER 10 s); delete it or let the next install retire it.
12. Code review of `main/installer/main.c` (2026-12-13): five low-severity items. Fixed in 20261213v15: the `h->len` bound in
    safety_copy (`FWM_REGION_LEN - 256`), the NUL guard of the bootloader `version[32]` field (and of the package
    version on the screen), `in_log` set in fault_c. Still open (practically unreachable):
    - when safety_copy is skipped, safety_retire can still rename someone else's `recovery.dat`;
    - `recovery.sav` can be overwritten after an interrupted earlier run.
14. **Bootloader 0.3 has never run on a radio** (emulator + :8099 only). Step 1 of the v17 order is its first hardware
    run, through 0.2's `blupdate` - the very code that failed 10/10 at block 0x010000 on the radio on 2026-12-07 ("verify
    (XIP) mismatch"; 0.2 has no XIP fix, the fix is in 0.3 and in the v17 installer). If that happens again: the region
    may be mixed - do NOT power off, run `blupdate` again in the same session (it skips identical blocks; the second run
    passed on 2026-12-07). The diagnostic `main/probes/xipcheck` for 0.2 (docs/BOOTLOADER.md) can prove the cause on the
    scratch block first. The `_UPD_WITH_BL03` path uses the 0.3 flash code (with the fix) but has no console retry.
15. The 0.3 start code's POWER-key window (`pwrk_still_down`) is bounded by the stock sample count, not by time; on the
    radio it should be close to stock (docs/BOOTLOADER.md) - check that "POWER 3 s = menu" still works after step 1.
13. **Open item (reviewer recommendation, not changed - the bootloader stays as it is in this work): Restore ICOM
    accepts non-official files.** `main/bootloader/core/icom.c:157-159` only logs whether the container MD5 is on the built-in list
    (`official_md5.h`; 705E141 is not on it). Any container with a valid MD5, the A/B tag, the 0x9C0000 / 0xC00000 /
    0x3C0000 layout and the right model key passes - e.g. `out/705_SVC_v1.dat` (built from 705E140 with the tag kept)
    would be written over the bootloader as an "ICOM file". Recommendation for the next bootloader build: refuse a
    container whose MD5 is not listed (add 705E141.dat, md5 `642ea98f39d280e3c921c85694407039`), or require an extra
    token for unlisted files. Conversely official files with another layout or without the tag are refused (state which
    versions qualify: 705E140 and 705E141 checked). Until then: only ever give Restore ICOM an official file.

## Safest first install on the owner's radio

The radio runs open705 already, so: **package B**, from the bootloader menu, with the owner watching, on DC +
battery. Only firmware-main differs (sub-CPU 2.11 and bootloader 70f2a8882957 are identical and are skipped), so
the flash writes are the same kind as every `fwinstall` since 2026-12-10, done by the same `main/bootloader/core/flash.c` code. The
new element is the installer itself; if it refuses or faults, the radio ends in the bootloader menu with the
installer as firmware-main, and `\recovery.dat` = the previous `OPEN705_20261213v14.FWM` + item 2 brings the
product back. Package A should be tried on hardware only when a stock radio has to be converted - and if the owner
wants to prove it on this radio: full `dump all` first, CH341A ready, then Restore ICOM (705E141.dat), check that
ICOM 1.41 runs and shows sub-CPU 1.20, then package A, each step on DC + battery.
Before any of it: the read-only check of "Before installing" (`flash sha256 0 0xF0000` = `454cb328...9b74`).
