#!/bin/sh
# Build cc1 and cpp of g21k inside the i386 container:   ./docker.sh build sh build_cc.sh
# Copies the pristine gcc tree from /g21k (read-only mount of the clone), applies
# patches/*.patch, configures for --target=21k and builds static i386 binaries into
# /work/out/ifdsp/cc/bin (static: they also run in the amd64 tool container).
# Host compiler flags: gnu89 (K&R code, implicit int / implicit declarations), -fcommon
# (tentative definitions in headers), -O0 -fno-strict-aliasing (1992 code: no optimiser games).
# The host MUST be ILP32: an LP64 build compiles and runs but miscompiles float constants
# (CONST_DOUBLE is filled with 8 bytes over two pointer-sized rtx fields; 1.0f came out as 0.0).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/work/out/ifdsp/cc}
B=$OUT/build
[ "$(getconf LONG_BIT)" = 32 ] || { echo "build_cc.sh: needs a 32-bit userland"; exit 1; }
if [ ! -d "$B/gcc" ]; then
    mkdir -p "$B"
    cp -r /g21k/gcc "$B/gcc"
    chmod -R u+w "$B/gcc"
    for p in "$HERE"/patches/*.patch; do
        echo "patch $p"; (cd "$B" && patch -p1 < "$p")
    done
fi
cd "$B/gcc/g21k"
[ -f Makefile ] || sh ./configure --target=21k --host=i486-unknown-linux > "$OUT/configure.log" 2>&1
make CC="gcc -std=gnu89 -w -fcommon -fno-strict-aliasing" CFLAGS="-O0 -static" cc1 cpp > "$OUT/make.log" 2>&1 \
    || { tail -30 "$OUT/make.log"; exit 1; }
mkdir -p "$OUT/bin"
cp cc1 cpp "$OUT/bin/"
ls -l "$OUT/bin"
