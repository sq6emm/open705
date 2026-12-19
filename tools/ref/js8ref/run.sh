#!/bin/sh
# tools/ref/js8ref/run.sh <js8call-source-dir> <js8ref args...>   (files: paths under the current directory, mounted at /w)
SRC=$(cd "$1" && pwd); shift
exec docker run --rm -e LC_ALL=C.UTF-8 --label owner=claude --user "$(id -u):$(id -g)" -v "$SRC:/src:ro" -v "$PWD:/w" -w /w o705-js8ref:1 /src/js8ref "$@"
