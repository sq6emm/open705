/* vdec.c - see vdec.h (open705, GPL-3.0-or-later, own code over the vendored libavcodec) */
#include "vdec.h"
#include "vdm.h"
#include "vlibc.h"
#include <stdio.h>
#include <stdarg.h>
#include "libavcodec/avcodec.h"
#include "libavcodec/h264dec.h"
#include "libavutil/log.h"
#include "libavutil/pixdesc.h"
#include "libavutil/mem.h"

void (*vd_row_hook)(void);
static struct {
    int open;
    AVCodecContext *c;
    uint8_t *pb; size_t pn, pcap;        /* the access unit being collected (one PES packet), zero-padded */
    AVPacket *pkt;
    AVFrame *fr, *last;                  /* decoding into; the last picture, held for drawing (vd_hold) */
    int hold, have_last;
    vd_pic_cb cb; void *user;
    vd_stats_t st;
} V;

static void log_cb(void *avcl, int level, const char *fmt, va_list vl)     /* libavcodec messages to the log hook (warnings and worse) */
{
    char b[120];
    (void)avcl;
    if (!vd_log_hook || level > av_log_get_level()) return;
    vsnprintf(b, sizeof b, fmt, vl);
    vd_log_hook(b);
}
static void why(const char *s) { size_t i = 0; for (; s[i] && i + 1 < sizeof V.st.why; i++) V.st.why[i] = s[i]; V.st.why[i] = 0; }
static void band(struct AVCodecContext *s, const AVFrame *src, int offset[AV_NUM_DATA_POINTERS], int y, int type, int height)
{
    (void)s; (void)src; (void)offset; (void)y; (void)type; (void)height;
    if (vd_row_hook) vd_row_hook();
}
static enum AVPixelFormat get_format(struct AVCodecContext *s, const enum AVPixelFormat *fmt)
{
    (void)s;
    for (; *fmt != AV_PIX_FMT_NONE; fmt++) if (*fmt == AV_PIX_FMT_YUV420P || *fmt == AV_PIX_FMT_YUVJ420P || *fmt == AV_PIX_FMT_GRAY8) return *fmt;
    why("not 8-bit 4:2:0");
    V.st.refused++;
    return AV_PIX_FMT_NONE;
}

int vd_open(void *heap, size_t bytes, vd_pic_cb cb, void *user)
{
    const AVCodec *codec;
    vd_close();
    vd_heap_init(heap, bytes);
    vd_memset(&V, 0, sizeof V);
    av_log_set_level(vd_log_hook ? AV_LOG_WARNING : AV_LOG_QUIET);
    av_log_set_callback(log_cb);
    codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return -1;
    V.c = avcodec_alloc_context3(codec);
    V.pkt = av_packet_alloc();
    V.fr = av_frame_alloc();
    V.last = av_frame_alloc();
    if (!V.c || !V.pkt || !V.fr || !V.last) { vd_close(); return -1; }
    V.c->draw_horiz_band = band;
    V.c->slice_flags = SLICE_FLAG_CODED_ORDER | SLICE_FLAG_ALLOW_FIELD;
    V.c->get_format = get_format;
    V.c->flags2 |= AV_CODEC_FLAG2_SHOW_ALL;          /* joining a stream on an intra refresh (avc2ts: IDR every 4 s): show it building up */
    V.c->thread_count = 1;
    if (avcodec_open2(V.c, codec, 0) < 0) { vd_close(); return -1; }
    V.cb = cb; V.user = user; V.open = 1; V.hold = 1;
    return 0;
}
void vd_close(void)
{
    if (V.fr) av_frame_free(&V.fr);
    if (V.last) av_frame_free(&V.last);
    if (V.pkt) av_packet_free(&V.pkt);
    av_freep(&V.pb); V.pn = V.pcap = 0;
    if (V.c) avcodec_free_context(&V.c);
    V.open = 0; V.have_last = 0;
}
int vd_is_open(void) { return V.open; }
void vd_skip(int level)
{
    if (V.open) V.c->skip_frame = level >= 2 ? AVDISCARD_NONKEY : level == 1 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
}

static void drain(void)
{
    for (;;) {
        int r = avcodec_receive_frame(V.c, V.fr);
        vd_pic_t p;
        if (r < 0) break;
        if (V.fr->format != AV_PIX_FMT_YUV420P && V.fr->format != AV_PIX_FMT_YUVJ420P && V.fr->format != AV_PIX_FMT_GRAY8) { why("not 8-bit 4:2:0"); av_frame_unref(V.fr); continue; }
        V.st.pics++;
        p.y = V.fr->data[0]; p.ystride = V.fr->linesize[0];
        p.u = V.fr->format == AV_PIX_FMT_GRAY8 ? 0 : V.fr->data[1]; p.v = p.u ? V.fr->data[2] : 0; p.cstride = p.u ? V.fr->linesize[1] : 0;
        p.w = V.fr->width; p.h = V.fr->height;
        p.sar_num = V.fr->sample_aspect_ratio.num; p.sar_den = V.fr->sample_aspect_ratio.den ? V.fr->sample_aspect_ratio.den : 1;
        p.key = (V.fr->flags & AV_FRAME_FLAG_KEY) != 0;
        p.n = V.st.pics;
        av_frame_unref(V.last); V.have_last = 0;
        if (V.hold) { av_frame_move_ref(V.last, V.fr); V.have_last = 1; }
        if (V.cb) V.cb(V.user, &p);
        av_frame_unref(V.fr);
    }
}
static void decode_au(const uint8_t *d, int n)
{
    int r;
    V.st.aus++;
    V.pkt->data = (uint8_t *)d; V.pkt->size = n;
    r = avcodec_send_packet(V.c, V.pkt);
    if (r == AVERROR(EAGAIN)) { drain(); r = avcodec_send_packet(V.c, V.pkt); }
    if (r < 0) { V.st.errors++; V.st.last_err = r; if (r == AVERROR(ENOMEM)) { V.st.refused++; why("out of memory"); } }
    drain();
    {
        const H264Context *h = V.c->priv_data;
        V.st.w = V.c->width; V.st.h = V.c->height; V.st.profile = V.c->profile; V.st.level = V.c->level;
        if (h && h->ps.pps && h->ps.pps->cabac) V.st.cabac_seen = 1;
    }
}
/* No H.264 parser: a transport stream already cuts the stream into PES packets, one access unit each in practice (ffmpeg's muxer,
 * avc2ts); a PES packet is decoded when the next one starts, as one whole access unit. (AV_CODEC_FLAG2_CHUNKS would join access
 * units split over PES packets, but after a damaged one it never finds the next frame start again: every later slice is refused
 * with "Frame num change". Whole packets keep the damage to one picture.) The parser would cost ~110 kB of heap (its own SPS / PPS). */
static void decode_pending(void)
{
    if (V.pn) decode_au(V.pb, (int)V.pn);
    V.pn = 0;
}
void vd_feed(const uint8_t *data, size_t n, int flags)
{
    if (!V.open) return;
    V.st.bytes_in += (uint32_t)n;
    if (flags & VD_FEED_START) decode_pending();
    if (V.pn + n > VD_MAX_AU) { V.st.errors++; why("access unit too large"); V.pn = 0; return; }
    if (V.pn + n + AV_INPUT_BUFFER_PADDING_SIZE > V.pcap) {
        size_t cap = (V.pn + n + AV_INPUT_BUFFER_PADDING_SIZE) * 5 / 4 + 4096u;
        uint8_t *p = av_realloc(V.pb, cap);
        if (!p) { V.st.errors++; V.st.refused++; why("out of memory"); V.pn = 0; return; }
        V.pb = p; V.pcap = cap;
    }
    vd_memcpy(V.pb + V.pn, data, n);
    V.pn += n;
    vd_memset(V.pb + V.pn, 0, AV_INPUT_BUFFER_PADDING_SIZE);
}
void vd_flush(void)
{
    if (!V.open) return;
    decode_pending();
    avcodec_send_packet(V.c, 0);
    drain();
}
void vd_stats(vd_stats_t *s)
{
    vd_heap_stats_t h;
    vd_heap_stats(&h);
    *s = V.st;
    s->heap_total = h.total; s->heap_used = h.used; s->heap_peak = h.peak;
}

/* ---- the held picture (vdm.h draw / hold / pic_hash) */
static int last_pic(vd_pic_t *p)
{
    const AVFrame *f = V.last;
    if (!V.open || !V.have_last) return 0;
    p->y = f->data[0]; p->ystride = f->linesize[0];
    p->u = f->format == AV_PIX_FMT_GRAY8 ? 0 : f->data[1]; p->v = p->u ? f->data[2] : 0; p->cstride = p->u ? f->linesize[1] : 0;
    p->w = f->width; p->h = f->height;
    p->sar_num = f->sample_aspect_ratio.num; p->sar_den = f->sample_aspect_ratio.den ? f->sample_aspect_ratio.den : 1;
    p->key = (f->flags & AV_FRAME_FLAG_KEY) != 0; p->n = V.st.pics;
    return 1;
}
void vd_hold(int on) { V.hold = on; if (!on && V.last) { av_frame_unref(V.last); V.have_last = 0; } }
int vd_draw(uint16_t *fb, int stride, int x, int y, int w, int h, vd_draw_t *info)
{
    vd_pic_t p;
    if (!last_pic(&p)) return 0;
    return vd_draw_pic(&p, V.last->color_range == AVCOL_RANGE_JPEG || V.last->format == AV_PIX_FMT_YUVJ420P, fb, stride, x, y, w, h, info);
}
static uint32_t crc_tab[256];
static uint32_t crc_rows(uint32_t c, const uint8_t *p, int stride, int w, int h)
{
    for (int r = 0; r < h; r++) for (int i = 0; i < w; i++) c = crc_tab[(c ^ p[r * stride + i]) & 0xFFu] ^ (c >> 8);
    return c;
}
uint32_t vd_pic_hash(void)                     /* CRC-32 (as zlib's) over Y, then U, then V, cropped, row by row */
{
    vd_pic_t p; uint32_t c = 0xFFFFFFFFu;
    if (!last_pic(&p)) return 0;
    if (!crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1; crc_tab[i] = v; }
    c = crc_rows(c, p.y, p.ystride, p.w, p.h);
    if (p.u) { c = crc_rows(c, p.u, p.cstride, (p.w + 1) / 2, (p.h + 1) / 2); c = crc_rows(c, p.v, p.cstride, (p.w + 1) / 2, (p.h + 1) / 2); }
    return ~c;
}
