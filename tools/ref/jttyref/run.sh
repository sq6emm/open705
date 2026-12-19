#!/bin/sh
# tools/ref/jttyref/run.sh <out-dir> <sjtty|rjtty> <args...>   (files: paths under the current directory, mounted at /w)
OUT=$(cd "$1" && pwd); P="$2"; shift 2
exec docker run --rm --name "o705-jtty-ref-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$OUT:/o:ro" -v "$PWD:/w" -w /w o705-jttyref:1 "/o/$P" "$@"
