# open705 DATV video tools (host side only, never in the firmware): ffmpeg with libx264 / libx265 to make the test streams,
# python3 + numpy for the PSNR comparisons, curl + xz to fetch the decoder source once (main/h264/PROVENANCE.md).
#   docker build -t o705-dtv-ffmpeg:1 --label owner=claude main/datv/video_tools
FROM debian:12-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
      ffmpeg python3 python3-numpy ca-certificates curl xz-utils make gcc libc6-dev \
    && rm -rf /var/lib/apt/lists/*
