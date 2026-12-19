/* vdec.c - see vdec.h (open705, GPL-3.0-or-later, own code over the vendored libavcodec) */
#include "vdec.h"
#include "vlibc.h"
#include "libavcodec/avcodec.h"
#include "libavcodec/h264dec.h"
#include "libavutil/log.h"
#include "libavutil/pixdesc.h"

void (*vd_row_hook)(void);
static struct {
    int open;
    AVCodecContext *c;
    AVCodecParserContext *ps;
    AVPacket *pkt;
    AVFrame *fr;
    vd_pic_cb cb; void *user;
    vd_stats_t st;
} V;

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
    return AV_PIX_FMT_NONE;
}

int vd_open(void *heap, size_t bytes, vd_pic_cb cb, void *user)
{
    const AVCodec *codec;
    vd_close();
    vd_heap_init(heap, bytes);
    vd_memset(&V, 0, sizeof V);
    av_log_set_level(AV_LOG_QUIET);
    codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return -1;
    V.c = avcodec_alloc_context3(codec);
    V.ps = av_parser_init(AV_CODEC_ID_H264);
    V.pkt = av_packet_alloc();
    V.fr = av_frame_alloc();
    if (!V.c || !V.ps || !V.pkt || !V.fr) { vd_close(); return -1; }
    V.c->draw_horiz_band = band;
    V.c->slice_flags = SLICE_FLAG_CODED_ORDER | SLICE_FLAG_ALLOW_FIELD;
    V.c->get_format = get_format;
    V.c->flags2 |= AV_CODEC_FLAG2_SHOW_ALL;          /* joining a stream on an intra refresh (avc2ts: IDR every 4 s): show it building up */
    V.c->err_recognition = 0;
    V.c->thread_count = 1;
    if (avcodec_open2(V.c, codec, 0) < 0) { vd_close(); return -1; }
    V.cb = cb; V.user = user; V.open = 1;
    return 0;
}
void vd_close(void)
{
    if (V.fr) av_frame_free(&V.fr);
    if (V.pkt) av_packet_free(&V.pkt);
    if (V.ps) { av_parser_close(V.ps); V.ps = 0; }
    if (V.c) avcodec_free_context(&V.c);
    V.open = 0;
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
        V.st.pics++;
        if (V.fr->format != AV_PIX_FMT_YUV420P && V.fr->format != AV_PIX_FMT_YUVJ420P && V.fr->format != AV_PIX_FMT_GRAY8) { why("not 8-bit 4:2:0"); av_frame_unref(V.fr); continue; }
        p.y = V.fr->data[0]; p.ystride = V.fr->linesize[0];
        p.u = V.fr->format == AV_PIX_FMT_GRAY8 ? 0 : V.fr->data[1]; p.v = p.u ? V.fr->data[2] : 0; p.cstride = p.u ? V.fr->linesize[1] : 0;
        p.w = V.fr->width; p.h = V.fr->height;
        p.sar_num = V.fr->sample_aspect_ratio.num; p.sar_den = V.fr->sample_aspect_ratio.den ? V.fr->sample_aspect_ratio.den : 1;
        p.key = (V.fr->flags & AV_FRAME_FLAG_KEY) != 0;
        p.n = V.st.pics;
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
    if (r < 0) { V.st.errors++; if (r == AVERROR(ENOMEM)) { V.st.refused++; why("out of memory"); } }
    drain();
    {
        const H264Context *h = V.c->priv_data;
        V.st.w = V.c->width; V.st.h = V.c->height; V.st.profile = V.c->profile; V.st.level = V.c->level;
        if (h && h->ps.pps && h->ps.pps->cabac) V.st.cabac_seen = 1;
    }
}
void vd_feed(const uint8_t *data, size_t n, int discontinuity)
{
    if (!V.open) return;
    V.st.bytes_in += (uint32_t)n;
    (void)discontinuity;                         /* (the parser resynchronises on the next start code; the decoder conceals) */
    while (n) {
        uint8_t *out; int on, used = av_parser_parse2(V.ps, V.c, &out, &on, data, (int)(n > 0x10000 ? 0x10000 : n), AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        if (used < 0) break;
        data += used; n -= (size_t)used;
        if (on > 0) decode_au(out, on);
        if (!used && !on) break;
    }
}
void vd_flush(void)
{
    uint8_t *out; int on;
    if (!V.open) return;
    av_parser_parse2(V.ps, V.c, &out, &on, 0, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (on > 0) decode_au(out, on);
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
