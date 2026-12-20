#!/bin/sh
# open705 CI / local release build. Everything runs in Docker; the host needs only sh, docker and coreutils.
# No ICOM file is needed (tools/icom_format.py carries the format bytes of ICOM's SD update container).
#
#   ci/build.sh release     the release defined in release.conf; fails unless the packages match its EXPECT_SHA256_*
#                           (an empty EXPECT_SHA256_* - the first build of a new release - is printed instead of compared)
#   ci/build.sh nightly     today's sources as version <UTC date>v00, bootloader NIGHTLY_BL_IMAGE (else BL_IMAGE), pinned sub-CPU
#   ci/build.sh bootloader  build the bootloader from source (a check: its id differs from the pinned one when
#                           main/bootloader/, the shared panel/LCD sources or their paths changed since that bootloader
#                           was released)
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
  release) [ -n "$TAG" ] && [ -n "$FW_VERSION" ] && [ -n "$REL_VERSION" ] || { echo "release.conf defines no release yet (TAG, FW_VERSION, REL_VERSION are empty): nothing to build"; exit 2; } ;;
  nightly) FW_VERSION="$(date -u +%Y%m%d)v00"; REL_VERSION="$FW_VERSION"; BL_IMAGE="${NIGHTLY_BL_IMAGE:-$BL_IMAGE}"; SUB_VERSION="${NIGHTLY_SUB_VERSION:-$SUB_VERSION}" ;;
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
# both ICOM firmware families (REGIONS="EU JA", the default of tools/build_release.sh): EU = E family, JA = Japanese J family
FW_VERSION="$FW_VERSION" REL_VERSION="$REL_VERSION" SUB_VERSION="$SUB_VERSION" BL_VARIANT=1 REGIONS="EU JA" tools/build_release.sh
R="out/release/$REL_VERSION"
cp docs/TESTER_README.txt "$R/TESTER_README.txt" 2>/dev/null || true
if [ "$MODE" = release ]; then
    rc=0
    # an empty EXPECT_SHA256_* = the first build of this release: the sum is printed, not compared (record it in release.conf)
    chk() { got=$(sha256sum "$R/$2" | cut -c1-64); if [ -z "$1" ]; then echo "NEW        $2 $got (no expected sum in release.conf: not compared)";
            elif [ "$got" = "$1" ]; then echo "REPRODUCED $2 $got"; else echo "MISMATCH   $2 $got (expected $1)"; rc=1; fi; }
    chk "$EXPECT_SHA256_A" "OPEN705_${REL_VERSION}_ICOM_EU_TO_OPEN.dat"           # (package A was OPEN705_<ver>.dat up to v0.4)
    chk "$EXPECT_SHA256_B" "OPEN705_${REL_VERSION}_UPD.dat"
    # the variant name carries the pinned bootloader's version (0.4 -> BL04), as tools/build_release.sh names it
    BLXX=$(dd if="$BL_IMAGE" bs=1 skip=1056 count=32 2>/dev/null | tr -d '\000' | cut -d' ' -f2 | tr -d .)
    [ ${#BLXX} -lt 2 ] && BLXX=0$BLXX
    chk "$EXPECT_SHA256_B_BL" "OPEN705_${REL_VERSION}_UPD_WITH_BL${BLXX}.dat"
    # the Japanese family (docs/REGIONS.md): built since 20261220; a release without JA sums prints them (NEW) instead
    chk "${EXPECT_SHA256_A_JA:-}" "OPEN705_${REL_VERSION}_ICOM_JA_TO_OPEN.dat"
    chk "${EXPECT_SHA256_B_JA:-}" "OPEN705_${REL_VERSION}_JA_UPD.dat"
    chk "${EXPECT_SHA256_B_BL_JA:-}" "OPEN705_${REL_VERSION}_JA_UPD_WITH_BL${BLXX}.dat"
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
