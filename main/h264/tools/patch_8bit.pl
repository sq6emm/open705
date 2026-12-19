#!/usr/bin/perl -i
# open705: the 8-bit-only patch of the vendored FFmpeg H.264 decoder (main/h264/PROVENANCE.md 4). Run in main/h264/ffmpeg/libavcodec:
#   perl ../../tools/patch_8bit.pl h264qpel.c h264dsp.c h264pred.c h264idct.c h264chroma.c h264_mb.c h264_slice.c
# Every change is guarded by OPEN705_ONLY_8BIT (config.h sets it to 1): the high-bit-depth template instances and their dispatch
# are left out (about 230 kB of code), and a stream with another bit depth is refused where the decoder checks the bit depth.
undef $/;
while (<>) {
    my $n = 0;
    # template instances for 9..16 bit
    $n += s{(#define BIT_DEPTH (?:9|10|12|14|16)\n#include "[a-z0-9_]+_template\.c"\n#undef BIT_DEPTH\n)}{#if !OPEN705_ONLY_8BIT\n$1#endif\n}g;
    # h264_mb.c: the simple 16-bit macroblock functions
    $n += s{(#undef  BITS\n#define BITS   16\n#include "h264_mb_template\.c"\n)}{#if !OPEN705_ONLY_8BIT\n$1#endif\n}g;
    $n += s{(    \} else if \(h->pixel_shift\) \{\n        hl_decode_mb_simple_16\(h, sl\);\n)}{#if !OPEN705_ONLY_8BIT\n$1#endif\n}g;
    # switch (bit_depth) cases 9 / 10 / 12 / 14
    $n += s{(\n( +)case (?:9|10|12|14):\n.*?\n\2    break;)}{\n#if !OPEN705_ONLY_8BIT$1\n#endif}gs;
    # if (bit_depth > 8 && bit_depth <= 16) { X(16); } else { X(8); }
    $n += s{(    if \(bit_depth > 8 && bit_depth <= 16\) \{\n.*?\n    \} else )\{}{#if !OPEN705_ONLY_8BIT\n$1\n#endif\n    \{}gs;
    # h264_slice.c: refuse what is not 8 bit
    $n += s{    if \(sps->bit_depth_luma < 8 \|\| }{    if ((OPEN705_ONLY_8BIT && sps->bit_depth_luma != 8) || sps->bit_depth_luma < 8 || }g;
    print STDERR "$ARGV: $n changes\n";
    print;
}
