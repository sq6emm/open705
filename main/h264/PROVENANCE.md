# main/h264 - provenance of the H.264 decoder of the DATV picture player

## 1. What is here

| Path | Origin | Licence |
|---|---|---|
| `ffmpeg/` | FFmpeg 7.1.3, the H.264 decoder and the libavcodec / libavutil files it needs (98 sources + their headers, 277 files), patched (section 4) | LGPL-2.1-or-later (FFmpeg's `COPYING.LGPLv2.1`, `LICENSE.md`, `CREDITS` copied alongside); used under GPL-3.0-or-later as the LGPL permits. Configured with `--enable-gpl --enable-version3`, but no GPL-only FFmpeg file is among the vendored ones |
| `ffmpeg/config.h`, `config_components.h`, `libavutil/avconfig.h`, `libavutil/ffversion.h`, `libavcodec/*_list.c` | written by FFmpeg's `configure` (section 2); `config.h` has one line added at its end: `#define OPEN705_ONLY_8BIT 1` | as FFmpeg |
| `compat/`, `vlibc.c`, `vlibc_str.c`, `vstubs.c`, `vdec.c`, `vdraw.c`, `vdm*.{c,h,ld,S}`, `vcoro.*`, `vswitch.S`, `h264.mk`, `tools/` | own code (open705) | GPL-3.0-or-later |

Source: https://ffmpeg.org/releases/ffmpeg-7.1.3.tar.xz, SHA-256
`f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe` (fetched 2026-12-19; the `.asc` signature was downloaded beside
it but not checked - no FFmpeg signing key in the build container).

Why FFmpeg's decoder: the transmitters amateurs use send H.264 **High profile with CABAC** (Portsdown 4 / avc2ts: High, level 4,
no B-frames; libx264 defaults: High, CABAC, B-frames; docs/DATV_VIDEO.md 1). A baseline-only decoder (h264bsd: CAVLC, no 8x8
transform, no B) would decode none of them; OpenH264's decoder is C++ (exceptions, its own threads and allocators) and covers fewer
streams; libavcodec's H.264 decoder decodes everything 8-bit 4:2:0 and has NEON assembler for the ARMv7 CPU. It is bit-exact:
the pictures on the radio are the ones ffmpeg shows on a PC (emu/fw/test_fw_datv.py compares every picture's CRC).

## 2. How the subset was made (reproducible, Docker only)

1. `configure` (in the `svc705-tools:1` container, `arm-none-eabi-gcc` 12.2, the compat headers of `compat/` on the include path):

       ../ffmpeg-7.1.3/configure --enable-cross-compile --arch=arm --cpu=cortex-a9 --target-os=none --cross-prefix=arm-none-eabi- \
         --host-cc=arm-none-eabi-gcc --host-cflags="-isystem /compat" --host-ldflags=-nostdlib \
         --extra-cflags="-marm -mfloat-abi=softfp -mfpu=neon -ffreestanding -isystem /compat" --extra-ldflags="-nostdlib" \
         --disable-everything --enable-decoder=h264 --enable-parser=h264 --disable-programs --disable-doc --disable-avdevice \
         --disable-avformat --disable-swscale --disable-swresample --disable-avfilter --disable-network --disable-pthreads \
         --disable-w32threads --disable-os2threads --disable-runtime-cpudetect --disable-iconv --disable-zlib --disable-bzlib \
         --disable-lzma --disable-debug --enable-small --disable-hwaccels --disable-autodetect --enable-gpl --enable-version3

2. `make -k libavcodec/libavcodec.a libavutil/libavutil.a` (three libavutil files that need `fcntl.h` fail: not needed).
3. A probe linked against both archives with `--gc-sections` lists the archive members pulled in (`-Wl,-Map`): 97 objects +
   `libavutil/arm/cpu.o` (same name as `libavutil/cpu.o` in the archive) = `SOURCES.txt`.
4. `tools/vendor.sh <src> <build> ffmpeg <objects>` copies those sources and every header their `.d` files name, and the
   configure outputs.
5. `tools/patch_open705.pl` (section 4), then `OPEN705_ONLY_8BIT 1` appended to `ffmpeg/config.h`.

The parser (`h264_parser.c`, `parser*.c`) is vendored but not linked: the player hands whole PES packets to the decoder (section 3).

## 3. How it is built and used

`h264.mk` (included by `main/firmware/Makefile`) compiles the vendored files with FFmpeg's flags (the decoding hot path `-O2`, the
rest `-Os`, NEON `.S` files as they are) plus the own glue, and links them **on their own** at 0x20860000 (`vdm.ld`, the last
640 kB of the decoder arena): the "DATV video module" (`vdm.h`). Its image (~545 kB) is deflate-compressed (`tools/zpack.py`,
~262 kB) and assembled into the firmware image (`vdmdata.S`); `main/firmware/rtcore/vplay.c` unpacks it (`rtcore/inflate.c`) when
the DATV player opens and calls it only through the table at its start. The module needs nothing from the firmware: its C library
is `vlibc.c` / `vlibc_str.c` (heap in the arena, strings, printf, libm), `vstubs.c` replaces `av_expr_parse_and_eval` and
`av_get_random_seed` (not needed for decoding). `vcoro.c` / `vswitch.S` (in the firmware, not the module) run the decoder as a
coroutine that yields after each macroblock row (libavcodec's `draw_horiz_band` hook).

No H.264 parser: a PES packet is one access unit in practice (ffmpeg's mpegts muxer, avc2ts) and is decoded when the next one
starts; `AV_CODEC_FLAG2_CHUNKS` is not used (after a damaged access unit it never finds the next picture start again).

Memory (measured, emu/fw/test_fw_datv.py): heap 1.40 MB available; used 0.80 MB for 320x240 without B-frames, 0.90 MB for 352x288
without B-frames, 1.33 MB for 320x240 with 2 B-frames / 2 references; 352x288 with libx264's defaults (3 references, 3 B-frames,
pyramid) does not fit (refused: "out of memory").

## 4. The patches (`tools/patch_open705.pl`; every one guarded by `OPEN705_ONLY_8BIT`)

1. 8 bit only: the 9 / 10 / 12 / 14 / 16-bit template instances of `h264qpel.c`, `h264dsp.c`, `h264pred.c`, `h264idct.c`,
   `h264chroma.c`, `h264_mb.c` and their dispatch are left out (about 230 kB of code); `h264_slice.c` refuses another bit depth.
2. No film-grain synthesis: `H264Context` loses its `H274FilmGrainDatabase` (700 kB - half the heap); `h264_picture.c` treats a
   film-grain SEI as "cannot synthesize" (the picture is shown without the grain); `h264_slice.c` never marks a picture `needs_fg`.
3. `MAX_MBPAIR_SIZE` (`h2645_parse.h`, the zeroed over-read padding behind every NAL buffer) 16 kB instead of 256 kB.
4. `h264_ps.c` refuses an SPS that is not 8 bit; `h264_ps.h` sizes the PPS dequantisation tables for 52 QPs instead of 88
   (a PPS 100 kB instead of 173 kB).

Nothing else in the vendored files is changed (`diff -r` against the release shows only these).
