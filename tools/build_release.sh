#!/bin/sh
# Build the open705 release packages (docs/RELEASE_PACKAGES.md) into out/release/<ver>/. Everything runs in Docker.
#
#   tools/build_release.sh                    release = the product firmware version (default 20261213v17)
#   REL_VERSION=20261214v01 tools/build_release.sh      another release number (YYYYMMDDvNN, owner decision D5)
#   REGIONS="EU JA" (default) | EU | JA       which ICOM firmware families get packages (docs/REGIONS.md): EU = ICOM's E family
#                                             (all export versions: Europe, USA, ...; model key JEBA88IP1BQAY3AV), JA = the
#                                             Japanese J family (Q70RBTXTFUZ0LTF2). Same parts; only the bootloader's ICOM ID
#                                             block (tools/blrekey.py) and package A's header fields (tools/icom_format.py) differ.
#   BL_UPDATE_ALLOWED=1 ...                   TEST / special packages only: sets "bootloader update allowed" (main/installer/pkg.h
#                                             PKG_F_BL_UPDATE); even then the installer needs \OPEN705\ALLOW_BL.TXT = build id
#
# Inputs (all must exist; nothing is rebuilt here - each part is built and tested by its own script):
#   out/fw/OPEN705_<fwver>.FWM        product firmware-main (scripts/build_fw.sh; TX_BUILD=1, EEP_WRITE_ENABLE=0)
#   out/open705_bootloader.bin        bootloader region image (scripts/build.sh), E-keyed; BL_IMAGE=<file> for another one
#   sub/out/open705_sub_diag.bin   open sub-CPU firmware (sub/, tools/sync_sub_image.sh), SUB_VERSION (hex, 0212)
#   inputs/705E140.dat  OPTIONAL: the official ICOM file; when present the EU packages are also checked against it and
#                       scanned for ICOM bytes (tools/mkrelease.py check). The format bytes come from tools/icom_format.py.
# Outputs in out/release/<ver>/:
#   OPEN705_<ver>_EU.dat   package A (step 1 of the two-step install: bootloader + step-1 installer) for a STOCK radio with ICOM's E firmware
#   OPEN705_<ver>_JA.dat   package A (step 1) for a STOCK radio with ICOM's J firmware (version screen ...-J00)
#   OPEN705_<ver>_UPD.dat               package B (the full installer): step 2 after package A, or alone on a radio running open705 (E bootloader)
#   OPEN705_<ver>_JA_UPD.dat            package B for a radio running open705 with the J-keyed bootloader
#   sdcard/, sdcard_JA/    the card of each family: recovery.dat (= package B) + IC-705/<package A>; copy the content to the card
#   OPEN705_BOOTLOADER_<x.y>_<id>.bin / ..._JA.bin   the bootloader region images (blupdate)
#   MD5SUMS SHA256SUMS manifest.json (EU) manifest_JA.json NOTICE.txt LICENSE-GPL-3.txt README.txt
set -e
cd "$(dirname "$0")/.."
FWVER="${FW_VERSION:-20261213v17}"
BLA=""; [ "${BL_UPDATE_ALLOWED:-0}" = 1 ] && BLA="--allow-bl-update"
VER="${REL_VERSION:-$FWVER}"
case "$VER" in [0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]v[0-9][0-9]) ;; *) echo "REL_VERSION must be YYYYMMDDvNN, got '$VER'"; exit 2 ;; esac
REGIONS="${REGIONS:-EU JA}"
for R in $REGIONS; do case "$R" in EU|JA) ;; *) echo "REGIONS: EU and/or JA, got '$R'"; exit 2 ;; esac; done
FWM="${FWM:-out/fw/OPEN705_$FWVER.FWM}"
BLI="${BL_IMAGE:-out/open705_bootloader.bin}"
SUB="${SUB_IMAGE:-sub/out/open705_sub_diag.bin}"
SUBV="${SUB_VERSION:-0212}"
REF="${ICOM_REF:-inputs/705E140.dat}"; [ -f "$REF" ] || REF=-     # optional: without it, no ICOM match scan (tools/icom_format.py has the format bytes)
for f in "$FWM" "$BLI" "$SUB"; do [ -f "$f" ] || { echo "missing input: $f"; exit 2; }; done
[ "$(wc -c < "$BLI")" -eq 1048576 ] || { echo "$BLI must be the 1 MiB region image"; exit 2; }
OUT="${REL_OUT:-out/release/$VER}"; B="${REL_BUILD:-build/release/$VER}"     # (REL_OUT / REL_BUILD: test packages only)
rm -rf "$OUT" "$B"; mkdir -p "$OUT" "$B"
export DK_PREFIX="${DK_PREFIX:-o705-dat}"
# source id of the installer image = hash of its sources + the bundle inputs (identical inputs = identical packages)
ID=$( (find main/installer -type f | grep -v '/\.'; ls main/bootloader/core/util.c main/bootloader/core/sdhi.c main/bootloader/core/diskio.c main/bootloader/core/sha256.c main/bootloader/core/flash.c main/bootloader/core/svc.h main/bootloader/core/hw.h main/drivers/subcpu.c main/drivers/subprog.c \
        main/drivers/subprog_hal_rza1.c main/drivers/subprog.h main/drivers/subprog_stub_blob.h main/probes/common/lcd.c main/firmware/start.S main/firmware/rtcore/prshim.c \
        tools/mkrelease.py tools/fwmpack.py tools/mkbl.py tools/blrekey.py tools/icom_format.py tools/relpack.py "$FWM" "$BLI" "$SUB") | LC_ALL=C sort | xargs cat | sha256sum | cut -c1-12)
# BUILD_ID_OVERRIDE=<id>: build the installer with this id instead (proof that a change moved files but not code)
ID="${BUILD_ID_OVERRIDE:-$ID}"
echo "release $VER ($REGIONS), installer source id $ID"
BLVER=$(dd if="$BLI" bs=1 skip=1056 count=32 2>/dev/null | tr -d '\000')          # "bootloader 0.3 2236e436080f"
BLID=${BLVER##* }; BLXY=$(echo "$BLVER" | cut -d' ' -f2)
BLXX=$(echo "$BLXY" | tr -d .); [ ${#BLXX} -lt 2 ] && BLXX=0$BLXX

# one family: bootloader (EU = the input image, JA = the same build re-keyed), bundles, installers, packages A + B (+ variant)
#   $1 region; sets the file names below
# Two-step install (since v0.5, docs/RELEASE_PACKAGES.md "Two-step install"): package A carries the bootloader + the STEP-1
# installer (STAGE1=1, bundle1 = BOOTLDR + NOTICE); package B (the full installer) is step 2, from the card as \recovery.dat.
region() {
    R=$1; RB="$B/$R"; mkdir -p "$RB" "$RB/s1"
    if [ "$R" = EU ]; then SFX=""; BLR="$BLI"
    else SFX="_$R"; BLR="$RB/bootloader.bin"
         scripts/dk.sh rel-rekey python3 -I tools/blrekey.py "$BLI" "$BLR" "$R" > "$RB/rekey.log" 2>&1 || { cat "$RB/rekey.log"; exit 1; }
    fi
    scripts/dk.sh rel-bundle python3 -I tools/mkrelease.py bundle "$VER" "$FWM" "$BLR" "$SUB" "$SUBV" "$RB/bundle.bin" $BLA
    scripts/dk.sh rel-inst sh -c "make -s -C main/installer B=../../$RB BUNDLE=../../$RB/bundle.bin INST_VERSION=$VER BUILD_ID=$ID" > "$RB/inst_build.log" 2>&1 || { cat "$RB/inst_build.log"; exit 1; }
    scripts/dk.sh rel-bundle1 python3 -I tools/mkrelease.py bundle1 "$VER" "$BLR" "$RB/s1/bundle.bin"
    scripts/dk.sh rel-inst1 sh -c "make -s -C main/installer B=../../$RB/s1 BUNDLE=../../$RB/s1/bundle.bin INST_VERSION=$VER BUILD_ID=$ID STAGE1=1" > "$RB/s1/inst_build.log" 2>&1 || { cat "$RB/s1/inst_build.log"; exit 1; }
    # pack: EU with ICOM's file mkrelease.py (format checked against it + ICOM match scan), otherwise tools/relpack.py (same bytes)
    if [ "$R" = EU ] && [ "$REF" != - ]; then PK="tools/mkrelease.py pack $VER $RB/inst.bin $RB/bundle.bin $RB/s1/inst.bin $RB/s1/bundle.bin $REF $RB/out"
    else PK="tools/relpack.py $VER $RB/inst.bin $RB/bundle.bin $RB/s1/inst.bin $RB/s1/bundle.bin $RB/out --region $R"; fi
    scripts/dk.sh rel-pack python3 -I $PK $BLA > "$RB/pack.log" 2>&1 || { cat "$RB/pack.log"; exit 1; }
    AN="OPEN705_${VER}_${R}"                                         # ICOM's updater lists only names of <= 23 characters (+ .dat):
    [ ${#AN} -le 23 ] || { echo "package A name $AN is longer than the 23 characters ICOM's file list shows"; exit 2; }   # (docs/RELEASE_PACKAGES.md "File names")
    cp "$RB/out/OPEN705_$VER.dat" "$OUT/$AN.dat"
    cp "$RB/out/OPEN705_${VER}_UPD.dat" "$OUT/OPEN705_${VER}${SFX}_UPD.dat"
    # the card as the two-step install wants it: copy the CONTENT of sdcard$SFX/ to the card, then ICOM's SD update once
    mkdir -p "$OUT/sdcard$SFX/IC-705"
    cp "$RB/out/OPEN705_${VER}_UPD.dat" "$OUT/sdcard$SFX/recovery.dat"
    cp "$OUT/$AN.dat" "$OUT/sdcard$SFX/IC-705/$AN.dat"
    cp "$RB/out/manifest.json" "$OUT/manifest$SFX.json"; cp "$RB/out/NOTICE.txt" "$OUT/NOTICE.txt"
    cp "$BLR" "$OUT/OPEN705_BOOTLOADER_${BLXY}_${BLID}$SFX.bin"            # the image for `blupdate` (owner order: blupdate first)
    # second package B (BL_VARIANT=1): the same parts, flag "bootloader update allowed" ON - for the installer path with the token
    if [ "${BL_VARIANT:-0}" = 1 ] && [ -z "$BLA" ]; then
        V="$RB/blvar"; mkdir -p "$V/out"
        scripts/dk.sh rel-vbundle python3 -I tools/mkrelease.py bundle "$VER" "$FWM" "$BLR" "$SUB" "$SUBV" "$V/bundle.bin" --allow-bl-update
        scripts/dk.sh rel-vinst sh -c "make -s -C main/installer B=../../$V BUNDLE=../../$V/bundle.bin INST_VERSION=$VER BUILD_ID=$ID" > "$V/inst_build.log" 2>&1 || { cat "$V/inst_build.log"; exit 1; }
        if [ "$R" = EU ] && [ "$REF" != - ]; then PK="tools/mkrelease.py pack $VER $V/inst.bin $V/bundle.bin $RB/s1/inst.bin $RB/s1/bundle.bin $REF $V/out"
        else PK="tools/relpack.py $VER $V/inst.bin $V/bundle.bin $RB/s1/inst.bin $RB/s1/bundle.bin $V/out --region $R"; fi
        scripts/dk.sh rel-vpack python3 -I $PK --allow-bl-update > "$V/pack.log" 2>&1 || { cat "$V/pack.log"; exit 1; }
        cp "$V/out/OPEN705_${VER}_UPD.dat" "$OUT/OPEN705_${VER}${SFX}_UPD_WITH_BL${BLXX}.dat"
    fi
}
for R in $REGIONS; do region "$R"; done
scripts/dk.sh rel-lic sh -c "cp /usr/share/common-licenses/GPL-3 $OUT/LICENSE-GPL-3.txt 2>/dev/null || cp third_party/GPL-3.txt $OUT/LICENSE-GPL-3.txt"

# ---------------------------------------------------------------- README.txt
md5of() { md5sum "$1" | cut -c1-32; }
blsha() { head -c 983040 "$1" | sha256sum | cut -c1-64; }              # = manifest bootloader_check.sha256
blcrc() { scripts/dk.sh rel-crc python3 -I -c "import zlib,sys; print('%08x' % (zlib.crc32(open(sys.argv[1],'rb').read()) & 0xFFFFFFFF))" "$1"; }
if [ -n "$BLA" ]; then BLUPD="is ALLOWED by this TEST package, and only with \\\\OPEN705\\\\ALLOW_BL.TXT = $BLID on the card"
else BLUPD="is NOT allowed by this package: a radio whose bootloader differs is refused before anything is written"; fi
{
cat <<EOF
open705 release $VER - the COMPLETE open705 software
(bootloader $BLXY $BLID, product firmware $FWVER, open sub-CPU firmware $SUBV, built-in FPGA + IF-DSP images). GPL-3.
Contains no ICOM code. It uses RE-derived data tables and the header format of ICOM's SD update file
(docs/RELEASE_PACKAGES.md "No ICOM code - what the scan finds").

WHICH FILE: ICOM sells two firmware families of the IC-705. Look at the radio's version screen
(MENU > SET > Others > Information > Version): a main version ending in -E00 (e.g. 1.41 / 4.61-E00: every export version,
Europe, USA, ...) = family EU; ending in -J00 = the Japanese family JA. The files of one family are refused by a radio of
the other family before anything is written (ICOM's updater and our installer compare the model key). Details and the
J caveats: docs/INSTALL_FROM_ICOM.md, docs/REGIONS.md.
EOF
for R in $REGIONS; do
    if [ "$R" = EU ]; then SFX=""; FAM="EU (ICOM E family, version screen -E00)"; else SFX="_$R"; FAM="JA (ICOM J family, version screen -J00)"; fi
    BLF="OPEN705_BOOTLOADER_${BLXY}_${BLID}$SFX.bin"
    A="OPEN705_${VER}_${R}.dat"; BB="OPEN705_${VER}${SFX}_UPD.dat"
    cat <<EOF

==================== family $FAM ====================
$A      md5 $(md5of "$OUT/$A")
   For a radio of this family that still runs ICOM's firmware 1.40 or 1.41. TWO FILES, ONE ICOM UPDATE:
   (1) copy the CONTENT of the folder sdcard$SFX/ to the card (FAT32): it puts  recovery.dat  (= $BB, package B)
       into the card root and  IC-705/$A  (this package A) into the folder IC-705;
   (2) MENU > SET > SD Card > Firmware Update, choose OPEN705_${VER}_${R}, HOLD the YES button.
   ICOM's updater writes the bootloader $BLXY and the small step-1 installer; the radio restarts into it. It checks
   recovery.dat (package B) completely and hands over to the bootloader, which installs it by itself; package B's installer
   then puts in the sub-CPU firmware and the product firmware (about 1-2 minutes, LED blinking fast: do not switch off)
   and restarts into open705. Package A alone (no recovery.dat) is safe: the step-1 installer stops in the bootloader menu;
   copy recovery.dat then, choose 2 Install open705 and then 1 Start firmware (or switch off and on).
EOF
    if [ "$R" = JA ]; then cat <<EOF
   J FAMILY - READ docs/INSTALL_FROM_ICOM.md "Japanese radios" FIRST. ICOM's J firmware never re-installs the sub-CPU
   firmware and J update files carry none, so the installer replaces the sub-CPU firmware ONLY when the card holds a
   verified copy of this radio's own sub-CPU flash (\\OPEN705\\BACKUP\\SUB_<identity>_<crc32>.BIN, 64 KiB SWD dump).
   Without it the install stops BEFORE the sub-CPU is touched; Restore ICOM with 705J141.dat then returns the radio to
   stock. JA IS EXPERIMENTAL: nothing of open705 has run on a J radio yet, and no such copy could be made so far (a J radio
   cannot be read over SWD). Going on without it needs your written consent on the card (same document) and destroys the
   original sub-CPU firmware FOR GOOD; the radio then never returns to stock, and it can end with an empty sub-CPU.
   The out-of-band transmit warning uses the Japanese band plan by default on a J radio (MENU > Receiver > Band plan: Japan).
EOF
    fi
    cat <<EOF

$BB  md5 $(md5of "$OUT/$BB")   (same bytes: sdcard$SFX/recovery.dat)
   For a radio that already runs open705 with the $R bootloader $BLXY $BLID. Copy it to the card ROOT as  recovery.dat
   (or copy the content of the folder sdcard$SFX/ to the card), then: bootloader menu (hold POWER 3 s at power-on, or
   console 'bootmenu') -> 2 Install open705. Or hold POWER 10 s at power-on. It updates the sub-CPU firmware and the
   product firmware where they differ and restarts into open705. It never rewrites the bootloader.
   BEFORE INSTALLING it (read-only check on the bootloader console):  flash sha256 0 0xF0000
   must print  $(blsha "$OUT/$BLF")
   (= $BLVER, $R ID block). Equal: the installer leaves the bootloader alone.
   Different: do NOT install package B. A bootloader update $BLUPD.
EOF
    VARN="OPEN705_${VER}${SFX}_UPD_WITH_BL${BLXX}.dat"
    if [ -f "$OUT/$VARN" ]; then cat <<EOF

$VARN  md5 $(md5of "$OUT/$VARN")
   The same package B with "bootloader update allowed" ON - INSTEAD of blupdate + package B if the owner prefers the installer
   path. It rewrites the bootloader ONLY if the card also holds the file \\OPEN705\\ALLOW_BL.TXT containing exactly
       $BLID
   (and the radio's bootloader is another build, not newer than $BLXY). Copy it to the card root as recovery.dat, put the
   token file in, then menu item 2 as above. Same one-copy brick window as blupdate, but no second attempt from the
   console: on a failure the installer retries every 10 s (POWER 3 s = put the old bootloader back). ALLOW_BL.TXT is
   deleted after use.
EOF
    fi
    CRC=$(blcrc "$OUT/$BLF")
    cat <<EOF

$BLF   the $R bootloader region image (md5 $(md5of "$OUT/$BLF")). On a radio that runs open705 with ANOTHER bootloader:
   blupdate first, with the owner present, DC + charged battery: copy it to the card root as BL${BLXX}.BIN; bootloader console:
       blupdate /BL${BLXX}.BIN                        (checks the image, prints the token; nothing written)
       blupdate /BL${BLXX}.BIN YES-BLUPDATE-$CRC   (writes 0x010000-0x0FFFFF, then block 0; ONE copy:
                                                   a power cut in these seconds needs the flash programmer)
   then package B. Package B alone refuses a radio whose bootloader differs (installer step 2, before anything is written).
EOF
done
cat <<EOF

THE WAY BACK TO STOCK
   EU: bootloader menu -> 3 Restore ICOM with the official 705E140.dat / 705E141.dat as \\recovery.dat; ICOM's E firmware
       then puts its own sub-CPU firmware back by itself.
   JA: only with a sub-CPU backup (installed without one: Restore ICOM brings back the main firmware only, NOT stock).
       TWO steps (ICOM's J firmware does not restore the sub-CPU): (1) the JA package B with \\OPEN705\\RESTORE_SUB.TXT =
       RESTORE-SUB-CPU on the card writes the saved sub-CPU backup back and leaves the radio in the bootloader menu;
       (2) menu -> 3 Restore ICOM with 705J140.dat / 705J141.dat as \\recovery.dat. docs/INSTALL_FROM_ICOM.md.
Read docs/RELEASE_PACKAGES.md (risks, power-cut windows, the first-install plan) before the first use.
EOF
} > "$OUT/README.txt"
( cd "$OUT" && md5sum OPEN705_*.dat OPEN705_*.bin sdcard*/recovery.dat > MD5SUMS && sha256sum OPEN705_*.dat OPEN705_*.bin sdcard*/recovery.dat > SHA256SUMS )
cat "$OUT/MD5SUMS"
echo "release $VER ($REGIONS) in $OUT (installer id $ID); checks: $B/<region>/pack.log"
