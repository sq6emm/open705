#!/bin/sh
# Host build + tests in Docker (gcc:13).   tools/host.sh [command...]     default: make all
#   NAME=suffix   container name suffix (several may run at once)       EXTRA_MOUNTS="-v /a:/b:ro ..."
D=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(cd "$D/../../out/digi" && pwd)
[ $# -eq 0 ] && set -- make -s -j16 all
exec docker run --rm --name "o705-digi-${NAME:-host}" --label owner=claude --user "$(id -u):$(id -g)" \
    -v "$D:/w" -v "$OUT:/o" $EXTRA_MOUNTS -w /w gcc:13 "$@"
