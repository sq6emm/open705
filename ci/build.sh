#!/bin/sh
# open705 CI / local release build. Everything runs in Docker; the host needs only sh, docker and coreutils.
# No ICOM file is needed (tools/icom_format.py carries the format bytes of ICOM's SD update container).
#
#   ci/build.sh release     the release defined in release.conf; fails unless the packages match its EXPECT_SHA256_*
#   ci/build.sh nightly     today's sources as version <UTC date>v00, same pinned bootloader + sub-CPU images
#   ci/build.sh bootloader  build the bootloader from source (a check: its id differs from the pinned one when
#                           main/bootloader/core/, main/bootloader/start/ or the shared panel/LCD sources changed since that bootloader was released)
#
# Output: dist/ (zip of the release folder + SHA256SUMS). Images: DK_IMAGE (default svc705-tools:1, ci/Dockerfile).
set -e
cd "$(dirname "$0")/.."
MODE="${1:?usage: ci/build.sh release|nightly|bootloader}"
. ./release.conf
export DK_PREFIX="${DK_PREFIX:-o705-ci}"

images() {
    docker image inspect "${DK_IMAGE:-svc705-tools:1}" >/dev/null 2>&1 || docker build -q -t "${DK_IMAGE:-svc705-tools:1}" --label owner=claude -f ci/Dockerfile ci >/dev/null
    docker image inspect o705-fonttool:1 >/dev/null 2>&1 || docker build -q -t o705-fonttool:1 --label owner=claude tools/fonttool >/dev/null
}

case "$MODE" in
  release) ;;
  nightly) FW_VERSION="$(date -u +%Y%m%d)v00"; REL_VERSION="$FW_VERSION" ;;
  bootloader) images; mkdir -p out build; scripts/build.sh; exit 0 ;;
  *) echo "unknown mode $MODE"; exit 2 ;;
esac
images
mkdir -p out build sub/out dist
# the pinned images go to the paths the release script hashes into the installer's build id (tools/build_release.sh):
# the same bytes under another path would give another installer id, i.e. different packages
cp "$BL_IMAGE" out/open705_bootloader.bin
cp "$SUB_IMAGE" sub/out/open705_sub_diag.bin
FW_VERSION="$FW_VERSION" scripts/build_fw.sh
FW_VERSION="$FW_VERSION" REL_VERSION="$REL_VERSION" SUB_VERSION="$SUB_VERSION" BL_VARIANT=1 tools/build_release.sh
R="out/release/$REL_VERSION"
cp docs/TESTER_README.txt "$R/TESTER_README.txt" 2>/dev/null || true
if [ "$MODE" = release ]; then
    rc=0
    chk() { got=$(sha256sum "$R/$2" | cut -c1-64); if [ "$got" = "$1" ]; then echo "REPRODUCED $2 $got"; else echo "MISMATCH   $2 $got (expected $1)"; rc=1; fi; }
    chk "$EXPECT_SHA256_A" "OPEN705_$REL_VERSION.dat"
    chk "$EXPECT_SHA256_B" "OPEN705_${REL_VERSION}_UPD.dat"
    chk "$EXPECT_SHA256_B_BL" "OPEN705_${REL_VERSION}_UPD_WITH_BL03.dat"
    [ $rc = 0 ] || { echo "the build does not reproduce release $TAG"; exit 1; }
    NAME="open705_${TAG}_${REL_VERSION}"
else
    NAME="open705_nightly_${REL_VERSION}_$(git rev-parse --short=12 HEAD 2>/dev/null || echo nogit)"
fi
rm -rf "dist/$NAME" "dist/$NAME.zip"
cp -r "$R" "dist/$NAME"
docker run --rm --name "$DK_PREFIX-zip" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD/dist:/d" -w /d "${DK_IMAGE:-svc705-tools:1}" \
    python3 -I -c "import shutil,sys; shutil.make_archive(sys.argv[1], 'zip', '.', sys.argv[1])" "$NAME"
(cd dist && sha256sum "$NAME.zip" "$NAME"/*.dat > "$NAME.sha256")
echo "dist/$NAME.zip"
