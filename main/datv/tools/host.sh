#!/bin/sh
# Host build + tests of main/datv in Docker (gcc:13).   tools/host.sh [command...]     default: make all
#   NAME=suffix   container name suffix (several may run at once).  Output: out/datv/ of the repository.
D=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$D/../../out/datv"
OUT=$(cd "$D/../../out/datv" && pwd)
[ $# -eq 0 ] && set -- make -s -j16 all
exec docker run --rm --network none --name "o705-bw-datv-${NAME:-host}" --label owner=claude --user "$(id -u):$(id -g)" \
    -v "$D:/w:ro" -v "$OUT:/o" -w /w gcc:13 "$@"
