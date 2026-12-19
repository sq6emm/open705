#!/usr/bin/perl -i
# open705: the patches of the vendored FFmpeg H.264 decoder (main/h264/PROVENANCE.md 4). Run once on freshly vendored files, in
# main/h264/ffmpeg/libavcodec:
#   perl -i ../../tools/patch_open705.pl h264qpel.c h264dsp.c h264pred.c h264idct.c h264chroma.c h264_mb.c h264_slice.c h264_ps.c h264_ps.h \
#                                         h264dec.h h264_picture.c h2645_parse.h
# Every change is guarded by OPEN705_ONLY_8BIT (config.h sets it to 1):
#   1. 8 bit only: the high-bit-depth template instances and their dispatch are left out (about 230 kB of code); a stream with
#      another bit depth is refused where the decoder checks the bit depth.
#   2. no film-grain synthesis: H264Context loses its 700 kB H274FilmGrainDatabase (the heap is 1.3 MB); a film-grain SEI is
#      ignored (the picture is shown without the grain, as with AV_CODEC_EXPORT_DATA_FILM_GRAIN).
#   3. MAX_MBPAIR_SIZE 16 kB instead of 256 kB: the over-read padding of every NAL buffer (h2645_parse.c); two 8-bit 4:2:0
#      macroblocks are at most 2 x 384 bytes of samples plus their syntax, far below 16 kB.
#   4. an SPS that is not 8 bit is refused in h264_ps.c; the PPS dequantisation tables then hold 52 QPs instead of 88.
undef $/;
while (<>) {
    my $n = 0;
    # 1: template instances for 9..16 bit
    $n += s{(#define BIT_DEPTH (?:9|10|12|14|16)\n#include "[a-z0-9_]+_template\.c"\n#undef BIT_DEPTH\n)}{#if !OPEN705_ONLY_8BIT\n$1#endif\n}g;
    # 1: h264_mb.c: the simple 16-bit macroblock functions
    $n += s{(#undef  BITS\n#define BITS   16\n#include "h264_mb_template\.c"\n)}{#if !OPEN705_ONLY_8BIT\n$1#endif\n}g;
    $n += s{(    \} else if \(h->pixel_shift\) \{\n        hl_decode_mb_simple_16\(h, sl\);\n)}{#if !OPEN705_ONLY_8BIT\n$1#endif\n}g;
    # 1: switch (bit_depth) cases 9 / 10 / 12 / 14
    $n += s{(\n( +)case (?:9|10|12|14):\n.*?\n\2    break;)}{\n#if !OPEN705_ONLY_8BIT$1\n#endif}gs;
    # 1: if (bit_depth > 8 && bit_depth <= 16) { X(16); } else { X(8); }
    $n += s{(    if \(bit_depth > 8 && bit_depth <= 16\) \{\n.*?\n    \} else )\{}{#if !OPEN705_ONLY_8BIT\n$1\n#endif\n    \{}gs;
    # 1: h264_slice.c: refuse what is not 8 bit
    $n += s{    if \(sps->bit_depth_luma < 8 \|\| }{    if ((OPEN705_ONLY_8BIT && sps->bit_depth_luma != 8) || sps->bit_depth_luma < 8 || }g;
    # 2: h264dec.h: no film-grain database in H264Context
    $n += s{(\n    H274FilmGrainDatabase h274db;\n)}{\n#if !OPEN705_ONLY_8BIT$1#endif\n}g;
    # 2: h264_picture.c: no synthesis (the SEI is ignored with a warning)
    $n += s{(            err = ff_h274_apply_film_grain\(cur->f_grain, cur->f, &h->h274db,\n\s+\(AVFilmGrainParams \*\) sd->data\);\n)}{#if !OPEN705_ONLY_8BIT\n$1#else\n            err = AVERROR_PATCHWELCOME;\n#endif\n}g;
    # 2: h264_slice.c: no picture needs film grain (no second frame buffer for it)
    $n += s{(    pic->needs_fg =\n)(        h->sei\.common\.film_grain_characteristics &&)}{$1        !OPEN705_ONLY_8BIT &&\n$2}g;
    # 3: h2645_parse.h: 16 kB padding
    $n += s{(#define MAX_MBPAIR_SIZE \(256\*1024\)[^\n]*\n)}{#include "config.h"\n#if OPEN705_ONLY_8BIT\n#define MAX_MBPAIR_SIZE (16*1024)          /* open705: 8-bit 4:2:0 only (PROVENANCE.md 4) */\n#else\n$1#endif\n}g;
    # 4: h264_ps.c: an SPS that is not 8 bit is refused right away (the parser and the decoder never hold one) ...
    $n += s{(        if \()(sps->bit_depth_luma   < 8 \|\| sps->bit_depth_luma   > 14 \|\|\n)}{$1(OPEN705_ONLY_8BIT && (sps->bit_depth_luma != 8 || sps->bit_depth_chroma != 8)) ||\n            $2}g;
    # 4: ... so the PPS dequantisation tables need 52 QPs, not 88 (PPS 173 kB -> 100 kB; the parser and the decoder each keep one,
    #    two while a repeated PPS replaces the old one)
    $n += s{    uint32_t dequant4_buffer\[6\]\[QP_MAX_NUM \+ 1\]\[16\];\n    uint32_t dequant8_buffer\[6\]\[QP_MAX_NUM \+ 1\]\[64\];}{    uint32_t dequant4_buffer[6][OPEN705_ONLY_8BIT ? 52 : QP_MAX_NUM + 1][16];   /* open705: 8 bit only (PROVENANCE.md 4) */\n    uint32_t dequant8_buffer[6][OPEN705_ONLY_8BIT ? 52 : QP_MAX_NUM + 1][64];}g;
    print STDERR "$ARGV: $n changes\n";
    print;
}
