/* vdec.h - H.264 video decoding for open705 DATV: a thin layer over the trimmed libavcodec of main/h264/ffmpeg (FFmpeg 7.1.3,
 * the H.264 decoder and parser only; main/h264/PROVENANCE.md). GPL-3.0-or-later.
 *
 * Feed it the bytes of the video elementary stream (Annex B, as the PES packets of a transport stream carry it, any split): the
 * H.264 parser cuts access units, the decoder decodes them and every picture ready for display goes to the callback as
 * YUV 4:2:0 planes (8 bit). All memory comes from the heap given to vd_open (main/h264/vlibc.c); nothing else is allocated.
 *
 * The decoder is slow next to a main loop pass (a QVGA picture is millions of instructions): vd_row_hook is called after every
 * row of macroblocks it has decoded (libavcodec's draw_horiz_band), which is where the firmware switches back to its main loop
 * (main/h264/vcoro.h). Profiles: everything libavcodec's H.264 decoder does in 8-bit 4:2:0 / 4:0:0 - baseline, main, high,
 * CAVLC and CABAC, B-frames, interlaced (PAFF / MBAFF). 10-bit and 4:2:2 / 4:4:4 streams are refused (the picture callback
 * is never called for them, vd_stats says why). */
#ifndef VDEC_H
#define VDEC_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *y, *u, *v;          /* planes; u / v = 0 for a 4:0:0 (grey) stream */
    int ystride, cstride;
    int w, h;                          /* the cropped picture */
    int sar_num, sar_den;              /* sample aspect ratio (0/1 = unknown = square) */
    int key;                           /* an IDR / intra picture */
    uint32_t n;                        /* pictures delivered so far (this one included) */
} vd_pic_t;

typedef struct {
    uint32_t bytes_in, aus, pics, errors, refused;   /* elementary-stream bytes, access units parsed, pictures out, decode errors, AUs not decoded (bad format / no memory) */
    uint32_t heap_total, heap_used, heap_peak;
    int w, h, profile, level, cabac_seen;            /* the stream as the decoder last saw it (profile_idc: 66 baseline, 77 main, 100 high) */
    char why[48];                                    /* the last reason a picture was not shown ("" = none) */
} vd_stats_t;

typedef void (*vd_pic_cb)(void *user, const vd_pic_t *p);
extern void (*vd_row_hook)(void);      /* after every macroblock row (0 = none) */

/* heap: at least about 1.2 MB for 352x288 (3 reference pictures + state), 3.5 MB for 704x576 (main/h264/PROVENANCE.md 3).
 * Returns 0, or -1 when libavcodec could not be opened in it. */
int  vd_open(void *heap, size_t bytes, vd_pic_cb cb, void *user);
void vd_close(void);
/* feed elementary-stream bytes; decodes every access unit completed by them (the picture callback runs from here).
 * discontinuity != 0: bytes were lost before these (TS continuity error): the parser starts again at the next start code */
void vd_feed(const uint8_t *data, size_t n, int discontinuity);
void vd_flush(void);                   /* end of stream: the pictures still held for reordering come out (then vd_open again) */
/* behind real time: 0 decode everything, 1 skip the non-reference pictures, 2 decode only the intra / IDR pictures */
void vd_skip(int level);
void vd_stats(vd_stats_t *s);
int  vd_is_open(void);
#endif
