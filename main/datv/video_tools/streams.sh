#!/bin/sh
# The test streams of suite fw-datv (emu/fw/test_fw_datv.py) in out/datv_video/, made once (main/datv/video_tools/make_streams.sh in
# its own container o705-dtv-ffmpeg:1, built here when missing). Docker only; nothing runs on the host.
#   main/datv/video_tools/streams.sh          (scripts/test_all.sh runs it before fw-datv)
cd "$(dirname "$0")/../../.." || exit 2
[ -f out/datv_video/.done ] && exit 0
docker image inspect o705-dtv-ffmpeg:1 >/dev/null 2>&1 || docker build -q -t o705-dtv-ffmpeg:1 --label owner=claude main/datv/video_tools >/dev/null || exit 1
exec docker run --rm --network none --name "${DK_PREFIX:-o705-dtv}-streams-$$" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/w" -w /w \
  o705-dtv-ffmpeg:1 sh main/datv/video_tools/make_streams.sh out/datv_video
