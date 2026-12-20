#!/bin/sh
# Copy the FFmpeg files the open705 H.264 decoder uses into main/h264/ffmpeg/ (run once per FFmpeg update; main/h264/PROVENANCE.md).
# In the svc705-tools container, with an FFmpeg tree configured as PROVENANCE.md 2 says and its objects built (make -k) in $CFG:
#   tools/vendor.sh <ffmpeg source dir> <configured build dir> <destination main/h264/ffmpeg> <object list file>
# The object list names the objects (libavcodec/h264dec.o ...) to take; every source and header their .d files name is copied,
# plus the configure outputs (config.h, config_components.h, libavutil/avconfig.h, libavutil/ffversion.h, the *_list.c tables).
set -e
SRC="$1"; CFG="$2"; DST="$3"; LIST="$4"
mkdir -p "$DST"
for o in $(cat "$LIST"); do
  d="$CFG/${o%.o}.d"
  [ -f "$d" ] || { echo "no $d"; exit 1; }
  sed -e 's/\\$//' -e 's/^[^:]*://' "$d" | tr ' ' '\n' | grep -v '^$' | while read -r f; do
    case "$f" in
      src/*) p="${f#src/}"; mkdir -p "$DST/$(dirname "$p")"; cp "$SRC/$p" "$DST/$p" ;;
      /*) ;;                                   # compat / system headers: not FFmpeg's
      *) mkdir -p "$DST/$(dirname "$f")"; cp "$CFG/$f" "$DST/$f" ;;
    esac
  done
done
for f in config.h config_components.h libavutil/avconfig.h libavutil/ffversion.h libavcodec/codec_list.c libavcodec/parser_list.c libavcodec/bsf_list.c; do
  mkdir -p "$DST/$(dirname "$f")"; cp "$CFG/$f" "$DST/$f"
done
for f in COPYING.LGPLv2.1 COPYING.GPLv3 LICENSE.md CREDITS VERSION RELEASE; do cp "$SRC/$f" "$DST/" 2>/dev/null || true; done
echo "vendored $(find "$DST" -type f | wc -l) files"
