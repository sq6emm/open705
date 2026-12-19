#!/bin/sh
# Test transport streams for the DATV picture tests (emu/fw/test_fw_datv.py, docs/DATV_VIDEO.md 4). Run in the o705-dtv-ffmpeg:1
# container (main/datv/video_tools/Dockerfile) from the repository root:
#   docker run --rm --user $(id -u):$(id -g) -v $PWD:/w -w /w o705-dtv-ffmpeg:1 sh main/datv/video_tools/make_streams.sh [outdir]
# Everything is made from ffmpeg's own test sources (no camera, no files from elsewhere):
#   still 2 s of SMPTE bars (the golden picture) then 4 s of ffmpeg's `testsrc` (moving colour bars, a sweeping gradient, the frame
#   counter) - so the picture moves and every frame is different.
# Encodings (libx264, what the Portsdown 4 / avc2ts practice of docs/DATV_VIDEO.md 1 sends):
#   a  320x240 15 fps, High profile, CABAC, no B-frames (avc2ts style), keyint 15, ~110 kbit/s: for 125 kS/s rate 3/4 (TS 172.8 kbit/s)
#   b  352x288 25 fps, High, CABAC, no B-frames, 1 reference (avc2ts style), ~190 kbit/s: for 250 kS/s rate 2/3 (TS 307.2 kbit/s)
#   c  320x240 15 fps, Constrained Baseline (CAVLC), ~110 kbit/s
#   d  320x240 15 fps, High, CABAC, 2 B-frames, 2 references (libx264 style with fewer references), ~110 kbit/s
#   e  352x288 25 fps, libx264 defaults (3 B-frames, 3 references, B-pyramid): more reference pictures than the heap holds
# The TS: PMT PID 4095, video 256 (PCR on it), SDT service "SQ6EMM" provider "Portsdown_4", constant mux rate (null packets fill up).
# Outputs per stream X: X.ts, X_src.yuv (the source pictures, yuv420p), X_dec.yuv (ffmpeg's own decode of X.ts = the bit-exact reference).
set -e
O="${1:-out/datv_video}"
mkdir -p "$O"
src() {   # $1 size, $2 fps
  echo "smptebars=size=$1:rate=$2:duration=2[a];testsrc=size=$1:rate=$2:duration=4[b];[a][b]concat=n=2:v=1:a=0,format=yuv420p"
}
ts() {    # $1 name, $2 size, $3 fps, $4 muxrate, $5.. x264 options
  n=$1; sz=$2; fps=$3; mux=$4; shift 4
  ffmpeg -v error -y -f lavfi -i "$(src $sz $fps)" -f rawvideo "$O/${n}_src.yuv"
  ffmpeg -v error -y -f lavfi -i "$(src $sz $fps)" -c:v libx264 -threads 1 "$@" -an \
    -f mpegts -mpegts_pmt_start_pid 4095 -mpegts_start_pid 256 -mpegts_service_id 1 -mpegts_original_network_id 1 -mpegts_transport_stream_id 1 \
    -metadata service_name=SQ6EMM -metadata service_provider=Portsdown_4 -muxrate "$mux" -pcr_period 100 "$O/$n.ts"
  ffmpeg -v error -y -i "$O/$n.ts" -f rawvideo -pix_fmt yuv420p "$O/${n}_dec.yuv"
  echo "$n: $(stat -c %s "$O/$n.ts") bytes TS, $(ffprobe -v error -select_streams v -show_entries stream=profile,width,height,has_b_frames,r_frame_rate -of csv=p=0 "$O/$n.ts")"
}
ts a 320x240 15 172800 -profile:v high -preset veryfast -tune zerolatency -g 15 -keyint_min 15 -b:v 100k -maxrate 110k -bufsize 110k -x264-params bframes=0:ref=1
ts b 352x288 25 307200 -profile:v high -preset veryfast -tune zerolatency -g 25 -keyint_min 25 -b:v 180k -maxrate 190k -bufsize 190k -x264-params bframes=0:ref=1
ts c 320x240 15 172800 -profile:v baseline -preset veryfast -tune zerolatency -g 15 -b:v 100k -maxrate 110k -bufsize 110k
ts d 320x240 15 172800 -profile:v high -preset medium -g 15 -b:v 100k -maxrate 110k -bufsize 110k -x264-params bframes=2:ref=2
ts e 352x288 25 307200 -profile:v high -preset medium -g 25 -b:v 180k -maxrate 200k -bufsize 200k
# the IQ capture of stream a for the real-time chain test: DVB-S 125 kS/s rate 3/4 at 192 kS/s int16, Es/N0 10 dB, 1 s of null
# packets first, the carrier off 3.5 .. 4.0 s (main/datv/test/ts2iq.c, built here with the container's gcc)
gcc -O2 -std=gnu11 -fno-math-errno -ffp-contract=off -Imain/datv main/datv/test/ts2iq.c main/datv/dvbs_tx.c main/datv/dvbs_fec.c main/datv/dvbs_rx.c -lm -o "$O/ts2iq"
"$O/ts2iq" "$O/a.ts" "$O/a_125k_r34.raw" 192000 125000 2 16 10 1.0 3.5 0.5
touch "$O/.done"
