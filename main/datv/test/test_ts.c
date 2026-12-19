/* test_ts.c - host tests of the transport-stream demultiplexer (main/datv/ts.c).  GPL-3.0-or-later.
 * A small multiplexer here builds the tables Portsdown sends (PAT, PMT on PID 4095, SDT with the call sign as the service name,
 * H.264 video on PID 256 with the PCR, MP2 audio on PID 257) and a video stream whose PES packets span many TS packets; the
 * demultiplexer must give back the elementary stream byte for byte, the PTS, the names and PIDs, and see lost packets, bad CRCs
 * and TEI-marked packets. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ts.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t es_out[1 << 20]; static size_t es_n; static int pes_starts, discs, ptss; static uint64_t last_pts;
static void es_cb(void *u, const uint8_t *d, size_t n, int start, int have_pts, uint64_t pts, int disc)
{
    (void)u;
    if (es_n + n <= sizeof es_out) memcpy(es_out + es_n, d, n);
    es_n += n; pes_starts += start; discs += disc;
    if (have_pts) { ptss++; last_pts = pts; }
}

/* ---- a minimal multiplexer */
static uint8_t cc[8192];
static void psi(uint8_t *out, int *nout, uint16_t pid, const uint8_t *sec, int len)       /* one section, pointer field 0, split into packets */
{
    int first = 1, i = 0;
    while (i < len || first) {
        uint8_t *p = out + 188 * (*nout)++; int k = 4;
        p[0] = 0x47; p[1] = (uint8_t)((first ? 0x40 : 0) | pid >> 8); p[2] = (uint8_t)pid; p[3] = (uint8_t)(0x10 | (cc[pid]++ & 15));
        if (first) p[k++] = 0;
        while (k < 188) p[k++] = i < len ? sec[i++] : 0xFF;
        first = 0;
    }
}
static int section(uint8_t *s, uint8_t tid, uint16_t ext, const uint8_t *body, int blen)
{
    int len = 5 + blen + 4; uint32_t crc;
    s[0] = tid; s[1] = (uint8_t)(0xB0 | len >> 8); s[2] = (uint8_t)len; s[3] = (uint8_t)(ext >> 8); s[4] = (uint8_t)ext; s[5] = 0xC1; s[6] = 0; s[7] = 0;
    memcpy(s + 8, body, (size_t)blen);
    crc = ts_crc32(s, (size_t)(8 + blen));
    s[8 + blen] = (uint8_t)(crc >> 24); s[9 + blen] = (uint8_t)(crc >> 16); s[10 + blen] = (uint8_t)(crc >> 8); s[11 + blen] = (uint8_t)crc;
    return 12 + blen;
}
static void tables(uint8_t *out, int *n, const char *call)
{
    uint8_t s[1024], b[512]; int k;
    /* PAT: programme 1 -> PMT 4095 */
    b[0] = 0; b[1] = 1; b[2] = 0xE0 | (4095 >> 8); b[3] = 4095 & 0xFF;
    psi(out, n, 0, s, section(s, 0x00, 1, b, 4));
    /* PMT: PCR PID 256, H.264 on 256, MP2 on 257 */
    k = 0; b[k++] = 0xE1; b[k++] = 0x00; b[k++] = 0xF0; b[k++] = 0x00;
    b[k++] = 0x1B; b[k++] = 0xE1; b[k++] = 0x00; b[k++] = 0xF0; b[k++] = 0x00;
    b[k++] = 0x03; b[k++] = 0xE1; b[k++] = 0x01; b[k++] = 0xF0; b[k++] = 0x00;
    psi(out, n, 4095, s, section(s, 0x02, 1, b, k));
    /* SDT actual: ONID 1, service 1, service descriptor (type 0x19 advanced codec HD), provider, name */
    {
        int pl = 11, nl = (int)strlen(call), dl = 3 + pl + nl;
        k = 0; b[k++] = 0; b[k++] = 1; b[k++] = 0xFF;                            /* original_network_id, reserved */
        b[k++] = 0; b[k++] = 1; b[k++] = 0xFC;                                    /* service_id, EIT flags */
        b[k++] = (uint8_t)(0x80 | (dl + 2) >> 8); b[k++] = (uint8_t)(dl + 2);       /* running, descriptors_loop_length */
        b[k++] = 0x48; b[k++] = (uint8_t)dl; b[k++] = 0x19; b[k++] = (uint8_t)pl; memcpy(b + k, "Portsdown_4", 11); k += pl;
        b[k++] = (uint8_t)nl; memcpy(b + k, call, (size_t)nl); k += nl;
        psi(out, n, 0x11, s, section(s, 0x42, 1, b, k));
    }
}
/* one PES packet of video with a PTS; the first TS packet carries a PCR in its adaptation field */
static void pes(uint8_t *out, int *n, uint16_t pid, const uint8_t *es, int len, uint64_t pts, uint64_t pcr_base)
{
    uint8_t h[14]; int i = 0, first = 1;
    h[0] = 0; h[1] = 0; h[2] = 1; h[3] = 0xE0; h[4] = 0; h[5] = 0;       /* length 0: unbounded (video) */
    h[6] = 0x80; h[7] = 0x80; h[8] = 5;
    h[9] = (uint8_t)(0x21 | ((pts >> 29) & 0x0E)); h[10] = (uint8_t)(pts >> 22); h[11] = (uint8_t)(0x01 | ((pts >> 14) & 0xFE)); h[12] = (uint8_t)(pts >> 7); h[13] = (uint8_t)(0x01 | ((pts << 1) & 0xFE));
    while (i < len) {
        uint8_t *p = out + 188 * (*n)++; int k = 4, room;
        p[0] = 0x47; p[1] = (uint8_t)((first ? 0x40 : 0) | pid >> 8); p[2] = (uint8_t)pid;
        if (first) {                                                      /* adaptation field with the PCR */
            int st = len < 162 ? 162 - len : 0;
            p[3] = (uint8_t)(0x30 | (cc[pid]++ & 15)); p[4] = (uint8_t)(7 + st); p[5] = 0x10;
            p[6] = (uint8_t)(pcr_base >> 25); p[7] = (uint8_t)(pcr_base >> 17); p[8] = (uint8_t)(pcr_base >> 9); p[9] = (uint8_t)(pcr_base >> 1); p[10] = (uint8_t)((pcr_base & 1) << 7 | 0x7E); p[11] = 0;
            memset(p + 12, 0xFF, (size_t)st); k = 12 + st; memcpy(p + k, h, 14); k += 14;
        } else {
            room = 184; if (len - i < room) {                             /* stuffing in an adaptation field */
                int st = room - (len - i);
                p[3] = (uint8_t)(0x30 | (cc[pid]++ & 15)); p[4] = (uint8_t)(st - 1);
                if (st > 1) { p[5] = 0; memset(p + 6, 0xFF, (size_t)(st - 2)); }
                k = 4 + st;
            } else p[3] = (uint8_t)(0x10 | (cc[pid]++ & 15));
        }
        while (k < 188 && i < len) p[k++] = es[i++];
        while (k < 188) p[k++] = 0xFF;                                    /* (first packet only, when the ES is short) */
        first = 0;
    }
}

static uint8_t tsb[188 * 4000], es[300000];

int main(void)
{
    static ts_demux_t d;
    int n = 0;
    /* CRC-32/MPEG-2 check value */
    CHECK(ts_crc32((const uint8_t *)"123456789", 9) == 0x0376E6E7u, "crc32 %08x", ts_crc32((const uint8_t *)"123456789", 9));
    CHECK(!strcmp(ts_stream_name(0x1B), "H.264") && !strcmp(ts_stream_name(0x24), "H.265") && !strcmp(ts_stream_name(0x03), "MP2"), "names");

    for (int i = 0; i < (int)sizeof es; i++) es[i] = (uint8_t)(i * 7 + (i >> 9));
    tables(tsb, &n, "SQ6EMM");
    pes(tsb, &n, 256, es, 1000, 900000, 890000);
    pes(tsb, &n, 256, es + 1000, 45000, 903600, 893600);
    { uint8_t *p = tsb + 188 * n++; memset(p, 0xFF, 188); p[0] = 0x47; p[1] = 0x1F; p[2] = 0xFF; p[3] = 0x10; }   /* a null packet */
    tables(tsb, &n, "SQ6EMM");                                            /* repeated tables: no change */
    pes(tsb, &n, 256, es + 46000, 3, 907200, 897200);                     /* a tiny PES (stuffing in the first packet's payload area) */

    ts_init(&d, es_cb, 0);
    for (int i = 0; i < n; i++) ts_push(&d, tsb + 188 * i);
    {
        const ts_info_t *in = ts_info(&d);
        CHECK(in->have_pat && in->have_pmt && in->have_sdt, "tables pat %d pmt %d sdt %d", in->have_pat, in->have_pmt, in->have_sdt);
        CHECK(in->pmt_pid == 4095 && in->video_pid == 256 && in->audio_pid == 257 && in->pcr_pid == 256 && in->program == 1, "pids pmt %u v %u a %u pcr %u prog %u", in->pmt_pid, in->video_pid, in->audio_pid, in->pcr_pid, in->program);
        CHECK(in->video_type == 0x1B && in->audio_type == 0x03, "types %02x %02x", in->video_type, in->audio_type);
        CHECK(!strcmp(in->service, "SQ6EMM") && !strcmp(in->provider, "Portsdown_4") && in->service_type == 0x19, "sdt '%s' '%s' %02x", in->service, in->provider, in->service_type);
        CHECK(in->have_pcr && in->pcr27m == 897200ull * 300 && in->pcr_count == 3, "pcr %llu count %u", (unsigned long long)in->pcr27m, in->pcr_count);
        CHECK(in->packets == (uint32_t)n && in->nulls == 1 && in->cc_errors == 0 && in->crc_errors == 0 && in->bad == 0, "counts %u/%d nulls %u cc %u crc %u bad %u", in->packets, n, in->nulls, in->cc_errors, in->crc_errors, in->bad);
        CHECK(in->pes == 3 && pes_starts == 3 && ptss == 3 && last_pts == 907200, "pes %u starts %d pts %d last %llu", in->pes, pes_starts, ptss, (unsigned long long)last_pts);
    }
    CHECK(es_n == 46003 && !memcmp(es_out, es, 46003), "es bytes %zu, equal %d", es_n, es_n == 46003 && !memcmp(es_out, es, 46003));
    CHECK(discs == 0, "no discontinuity: %d", discs);

    /* lost packet in the middle of a PES: one continuity error, the ES has a gap and the next bytes come with discontinuity */
    n = 0; memset(cc, 0, sizeof cc); es_n = 0; pes_starts = discs = ptss = 0;
    tables(tsb, &n, "SP6ABC");
    pes(tsb, &n, 256, es, 20000, 1000, 1000);
    ts_init(&d, es_cb, 0);
    for (int i = 0; i < n; i++) if (i != 40) ts_push(&d, tsb + 188 * i);
    CHECK(ts_info(&d)->cc_errors == 1 && discs == 1 && es_n == 20000 - 184, "lost packet: cc %u disc %d es %zu", ts_info(&d)->cc_errors, discs, es_n);
    CHECK(!strcmp(ts_info(&d)->service, "SP6ABC"), "name %s", ts_info(&d)->service);

    /* TEI set: dropped, counted, discontinuity on the next video bytes; a PMT with a bad CRC is ignored */
    n = 0; memset(cc, 0, sizeof cc); es_n = 0; pes_starts = discs = 0;
    tables(tsb, &n, "SQ6EMM");
    tsb[188 * 1 + 20] ^= 0x55;                                            /* corrupt the PMT (packet 1) */
    pes(tsb, &n, 256, es, 5000, 1000, 1000);
    tsb[188 * 10 + 1] |= 0x80;                                            /* TEI on a video packet */
    ts_init(&d, es_cb, 0);
    for (int i = 0; i < n; i++) ts_push(&d, tsb + 188 * i);
    CHECK(ts_info(&d)->crc_errors == 1 && !ts_info(&d)->have_pmt && ts_info(&d)->video_pid == 0x1FFF, "bad crc: errors %u pmt %d vpid %u", ts_info(&d)->crc_errors, ts_info(&d)->have_pmt, ts_info(&d)->video_pid);
    CHECK(ts_info(&d)->bad == 1, "tei counted %u", ts_info(&d)->bad);
    /* no PMT -> no video PID -> nothing delivered; then good tables: delivery starts at the next PES start */
    CHECK(es_n == 0, "no video before the PMT: %zu", es_n);
    n = 0; tables(tsb, &n, "SQ6EMM"); pes(tsb, &n, 256, es, 400, 2000, 2000);
    for (int i = 0; i < n; i++) ts_push(&d, tsb + 188 * i);
    CHECK(es_n == 400 && pes_starts >= 1, "after the PMT: es %zu starts %d", es_n, pes_starts);

    /* sync byte wrong: bad */
    { uint8_t p[188]; memset(p, 0, 188); ts_push(&d, p); CHECK(ts_info(&d)->bad == 2, "no sync: bad %u", ts_info(&d)->bad); }

    printf("%s test_ts: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails != 0;
}
