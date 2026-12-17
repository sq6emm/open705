#!/bin/sh
# Build the open705 release packages (docs/RELEASE_PACKAGES.md) into out/release/<ver>/. Everything runs in Docker.
#
#   tools/build_release.sh                    release = the product firmware version (default 20261213v17)
#   REL_VERSION=20261214v01 tools/build_release.sh      another release number (YYYYMMDDvNN, owner decision D5)
#   BL_UPDATE_ALLOWED=1 ...                   TEST / special packages only: sets "bootloader update allowed" (main/installer/pkg.h
#                                             PKG_F_BL_UPDATE); even then the installer needs \OPEN705\ALLOW_BL.TXT = build id
#
# Inputs (all must exist; nothing is rebuilt here - each part is built and tested by its own script):
#   out/fw/OPEN705_<fwver>.FWM        product firmware-main (scripts/build_fw.sh; TX_BUILD=1, EEP_WRITE_ENABLE=0)
#   out/open705_bootloader.bin        bootloader region image (scripts/build.sh); BL_IMAGE=<file> for another one
#   sub/out/open705_sub_diag.bin   open sub-CPU firmware (sub/, tools/sync_sub_image.sh), SUB_VERSION (hex, 0211)
#   inputs/705E140.dat  OPTIONAL: the official ICOM file; when present the packages are also checked against it and
#                       scanned for ICOM bytes (tools/mkrelease.py check). The format bytes come from tools/icom_format.py.
# Outputs in out/release/<ver>/:
#   OPEN705_<ver>.dat         package A: install on a STOCK radio with ICOM's own SD firmware update
#   OPEN705_<ver>_UPD.dat     package B: install on a radio running open705 (copy to the card root as recovery.dat)
#   sdcard/recovery.dat       = package B under the name the bootloader looks for (copy the folder's content to the card)
#   MD5SUMS SHA256SUMS manifest.json NOTICE.txt LICENSE-GPL-3.txt README.txt
set -e
cd "$(dirname "$0")/.."
FWVER="${FW_VERSION:-20261213v17}"
BLA=""; [ "${BL_UPDATE_ALLOWED:-0}" = 1 ] && BLA="--allow-bl-update"
VER="${REL_VERSION:-$FWVER}"
case "$VER" in [0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]v[0-9][0-9]) ;; *) echo "REL_VERSION must be YYYYMMDDvNN, got '$VER'"; exit 2 ;; esac
FWM="${FWM:-out/fw/OPEN705_$FWVER.FWM}"
BLI="${BL_IMAGE:-out/open705_bootloader.bin}"
SUB="${SUB_IMAGE:-sub/out/open705_sub_diag.bin}"
SUBV="${SUB_VERSION:-0211}"
REF="${ICOM_REF:-inputs/705E140.dat}"; [ -f "$REF" ] || REF=-     # optional: without it, no ICOM match scan (tools/icom_format.py has the format bytes)
for f in "$FWM" "$BLI" "$SUB"; do [ -f "$f" ] || { echo "missing input: $f"; exit 2; }; done
# pack: with ICOM's file mkrelease.py (format checked against it + ICOM match scan); without it tools/relpack.py (same bytes)
packcmd() { [ "$REF" = - ] && echo tools/relpack.py || echo "tools/mkrelease.py pack"; }
packref() { [ "$REF" = - ] || echo "$REF"; }
OUT="${REL_OUT:-out/release/$VER}"; B="${REL_BUILD:-build/release/$VER}"     # (REL_OUT / REL_BUILD: test packages only)
rm -rf "$OUT" "$B"; mkdir -p "$OUT/sdcard" "$B"
export DK_PREFIX="${DK_PREFIX:-o705-dat}"
# source id of the installer image = hash of its sources + the bundle inputs (identical inputs = identical packages)
ID=$( (find main/installer -type f | grep -v '/\.'; ls main/bootloader/core/util.c main/bootloader/core/sdhi.c main/bootloader/core/diskio.c main/bootloader/core/sha256.c main/bootloader/core/flash.c main/bootloader/core/svc.h main/bootloader/core/hw.h main/drivers/subcpu.c main/drivers/subprog.c \
        main/drivers/subprog_hal_rza1.c main/drivers/subprog.h main/drivers/subprog_stub_blob.h main/probes/common/lcd.c main/firmware/start.S main/firmware/rtcore/prshim.c \
        tools/mkrelease.py tools/fwmpack.py tools/mkbl.py "$FWM" "$BLI" "$SUB") | LC_ALL=C sort | xargs cat | sha256sum | cut -c1-12)
# BUILD_ID_OVERRIDE=<id>: build the installer with this id instead (proof that a change moved files but not code)
ID="${BUILD_ID_OVERRIDE:-$ID}"
echo "release $VER, installer source id $ID"
scripts/dk.sh rel-bundle python3 -I tools/mkrelease.py bundle "$VER" "$FWM" "$BLI" "$SUB" "$SUBV" "$B/bundle.bin" $BLA
scripts/dk.sh rel-inst sh -c "make -s -C main/installer B=../../$B BUNDLE=../../$B/bundle.bin INST_VERSION=$VER BUILD_ID=$ID" > "$B/inst_build.log" 2>&1 || { cat "$B/inst_build.log"; exit 1; }
scripts/dk.sh rel-pack python3 -I $(packcmd) "$VER" "$B/inst.bin" "$B/bundle.bin" $(packref) "$OUT" $BLA > "$B/pack.log" 2>&1 || { cat "$B/pack.log"; exit 1; }
cp "$OUT/OPEN705_${VER}_UPD.dat" "$OUT/sdcard/recovery.dat"
scripts/dk.sh rel-lic sh -c "cp /usr/share/common-licenses/GPL-3 $OUT/LICENSE-GPL-3.txt 2>/dev/null || cp third_party/GPL-3.txt $OUT/LICENSE-GPL-3.txt"
[ "$(wc -c < "$BLI")" -eq 1048576 ] || { echo "$BLI must be the 1 MiB region image"; exit 2; }
BLSHA=$(head -c 983040 "$BLI" | sha256sum | cut -c1-64)            # = manifest.json bootloader_check.sha256
BLVER=$(dd if="$BLI" bs=1 skip=1056 count=32 2>/dev/null | tr -d '\000')          # "bootloader 0.3 2236e436080f"
BLID=${BLVER##* }; BLXY=$(echo "$BLVER" | cut -d' ' -f2)
BLXX=$(echo "$BLXY" | tr -d .); [ ${#BLXX} -lt 2 ] && BLXX=0$BLXX
BLFILE="OPEN705_BOOTLOADER_${BLXY}_${BLID}.bin"                     # the image for `blupdate` (owner order: blupdate first)
cp "$BLI" "$OUT/$BLFILE"
BLCRC=$(scripts/dk.sh rel-crc python3 -I -c "import zlib; print('%08x' % (zlib.crc32(open('$BLI','rb').read()) & 0xFFFFFFFF))")
# second package B (BL_VARIANT=1): the same parts, flag "bootloader update allowed" ON - for the installer path with the token
VARN=""
if [ "${BL_VARIANT:-0}" = 1 ] && [ -z "$BLA" ]; then
    VARN="OPEN705_${VER}_UPD_WITH_BL${BLXX}.dat"; V="$B/blvar"; mkdir -p "$V/out"
    scripts/dk.sh rel-vbundle python3 -I tools/mkrelease.py bundle "$VER" "$FWM" "$BLI" "$SUB" "$SUBV" "$V/bundle.bin" --allow-bl-update
    scripts/dk.sh rel-vinst sh -c "make -s -C main/installer B=../../$V BUNDLE=../../$V/bundle.bin INST_VERSION=$VER BUILD_ID=$ID" > "$V/inst_build.log" 2>&1 || { cat "$V/inst_build.log"; exit 1; }
    scripts/dk.sh rel-vpack python3 -I $(packcmd) "$VER" "$V/inst.bin" "$V/bundle.bin" $(packref) "$V/out" --allow-bl-update > "$V/pack.log" 2>&1 || { cat "$V/pack.log"; exit 1; }
    cp "$V/out/OPEN705_${VER}_UPD.dat" "$OUT/$VARN"
fi
MDA=$(md5sum "$OUT/OPEN705_$VER.dat" | cut -c1-32); MDB=$(md5sum "$OUT/OPEN705_${VER}_UPD.dat" | cut -c1-32)
if [ -n "$BLA" ]; then BLUPD="is ALLOWED by this TEST package, and only with \\\\OPEN705\\\\ALLOW_BL.TXT = $BLID on the card"
else BLUPD="is NOT allowed by this package: a radio whose bootloader differs is refused before anything is written"; fi
cat > "$OUT/README.txt" <<EOF
open705 release $VER - the COMPLETE open705 software
(bootloader $BLXY $BLID, product firmware $FWVER, open sub-CPU firmware $SUBV, built-in FPGA + IF-DSP images). GPL-3.
Contains no ICOM code. It uses RE-derived data tables and the header format of ICOM's SD update file
(docs/RELEASE_PACKAGES.md "No ICOM code - what the scan finds").

A RADIO THAT RUNS open705 WITH ANOTHER BOOTLOADER (the owner's radio: bootloader 0.2 70f2a8882957):
   (1) blupdate to $BLXY first, per docs/BOOTLOADER.md "blupdate", with the owner present, DC + charged battery:
       copy $BLFILE to the card root as BL${BLXX}.BIN; bootloader console:
         blupdate /BL${BLXX}.BIN                        (checks the image, prints the token; nothing written)
         blupdate /BL${BLXX}.BIN YES-BLUPDATE-$BLCRC   (writes 0x010000-0x0FFFFF, then block 0; ONE copy:
                                                   a power cut in these seconds needs the flash programmer)
       After the restart: flash sha256 0 0xF0000 must print the value below.
   (2) then package B (OPEN705_${VER}_UPD.dat, below).
   Package B alone refuses a radio whose bootloader differs (installer step 2, before anything is written).

BEFORE INSTALLING package B (read-only check on the bootloader console):
   flash sha256 0 0xF0000
   must print  $BLSHA
   (= $BLVER, the bootloader inside this release). Equal: the installer leaves the bootloader alone.
   Different: do NOT install package B. A bootloader update $BLUPD.
   Note the value printed and see docs/RELEASE_PACKAGES.md "Before installing".

OPEN705_$VER.dat      md5 $MDA
   For a radio that still runs ICOM's firmware 1.40 or 1.41. Install it exactly like an official ICOM update
   (card folder IC-705, MENU > SET > SD Card > Firmware Update, choose OPEN705_$VER, HOLD the YES button).
   ICOM's updater writes the bootloader $BLXY itself; then the radio restarts into the
   open705 installer, which puts in the sub-CPU firmware and the product firmware by itself (about 1-2 minutes,
   LED blinking fast: do not switch off) and restarts into open705.

OPEN705_${VER}_UPD.dat  md5 $MDB   (same bytes: sdcard/recovery.dat)
   For a radio that already runs open705 with bootloader $BLXY $BLID. Copy it to the card ROOT as  recovery.dat
   (or copy the content of the folder sdcard/ to the card), then: bootloader menu (hold POWER 3 s at power-on, or
   console 'bootmenu') -> 2 Install Open705. Or hold POWER 10 s at power-on. It updates the sub-CPU firmware and the
   product firmware where they differ and restarts into open705. It never rewrites the bootloader.
EOF
if [ -n "$VARN" ]; then cat >> "$OUT/README.txt" <<EOF

$VARN  md5 $(md5sum "$OUT/$VARN" | cut -c1-32)
   The same package B with "bootloader update allowed" ON - INSTEAD of (1) + (2) if the owner prefers the installer
   path. It rewrites the bootloader ONLY if the card also holds the file \\OPEN705\\ALLOW_BL.TXT containing exactly
       $BLID
   (and the radio's bootloader is another build, not newer than $BLXY). Copy it to the card root as recovery.dat, put the
   token file in, then menu item 2 as above. Same one-copy brick window as blupdate, but no second attempt from the
   console: on a failure the installer retries every 10 s (POWER 3 s = put the old bootloader back). ALLOW_BL.TXT is
   deleted after use.
EOF
fi
cat >> "$OUT/README.txt" <<EOF

$BLFILE   the bootloader region image for (1) (md5 $(md5sum "$BLI" | cut -c1-32), blupdate token YES-BLUPDATE-$BLCRC)

The way back to stock: bootloader menu -> 3 Restore ICOM with the official 705E140.dat as \\recovery.dat;
ICOM's firmware then puts its own sub-CPU firmware back by itself.
Read docs/RELEASE_PACKAGES.md (risks, power-cut windows, the first-install plan) before the first use.
EOF
( cd "$OUT" && md5sum OPEN705_*.dat OPEN705_*.bin sdcard/recovery.dat > MD5SUMS && sha256sum OPEN705_*.dat OPEN705_*.bin sdcard/recovery.dat > SHA256SUMS )
cat "$OUT/MD5SUMS"
echo "release $VER in $OUT (installer id $ID); checks: $B/pack.log"
