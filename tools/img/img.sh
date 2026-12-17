#!/bin/sh
# img.sh <imgtool args> - sources under /in (IMG_SRC, a local folder, read-only), output under /out (<repo>/out/photos)
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
mkdir -p "$ROOT/out/photos"
exec docker run --rm --label owner=claude --network none --user "$(id -u):$(id -g)" \
  -v "${IMG_SRC:?set IMG_SRC to the folder with the source images}":/in:ro -v "$ROOT/tools/img":/t:ro -v "$ROOT/out/photos":/out \
  o705-img:1 python3 -I /t/imgtool.py "$@"
