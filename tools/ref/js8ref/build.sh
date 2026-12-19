#!/bin/sh
# The JS8Call reference for the open705 JS8 decoder tests (Docker only; not part of any build).
#   tools/ref/js8ref/build.sh <js8call-source-dir>    image o705-js8ref:1 (toolchain), binary <src>/js8ref
#   tools/ref/js8ref/run.sh <js8call-source-dir> <args...>
# Source: JS8Call (GPL-3), js8call/js8call commit a7ff1be0b389d287fdc56e2ea0d06962aa68127d (2025-12-05); its JS8.cpp (decoder +
# encoder), varicode.cpp, jsc*.cpp, decodedtext.cpp, JS8Submode.cpp are compiled unchanged with js8ref.cpp.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$1" && pwd)
docker build --label owner=claude -t o705-js8ref:1 - < "$HERE/Dockerfile"
cp "$HERE/js8ref.cpp" "$SRC/js8ref.cpp"
docker run --rm --label owner=claude --user "$(id -u):$(id -g)" -v "$SRC:/src" -w /src o705-js8ref:1 sh -c '
  /usr/lib/qt6/libexec/moc -o JS8.moc JS8.cpp && /usr/lib/qt6/libexec/moc -o moc_varicode.cpp varicode.h && /usr/lib/qt6/libexec/moc -o moc_JS8.cpp JS8.hpp &&
  g++ -O2 -std=c++20 -fPIC -I. -Ivendor $(pkg-config --cflags Qt6Core) -DQT_NO_DEBUG_OUTPUT \
    js8ref.cpp JS8.cpp JS8Submode.cpp varicode.cpp jsc.cpp jsc_list.cpp jsc_map.cpp decodedtext.cpp moc_varicode.cpp moc_JS8.cpp \
    -o js8ref $(pkg-config --libs Qt6Core) -lfftw3f -lfftw3f_threads'
