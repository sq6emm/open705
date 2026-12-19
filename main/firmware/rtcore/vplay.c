/* open705 product firmware - the DATV picture player (docs/DATV_VIDEO.md). GPL-3.0-or-later.
 *
 * Transport-stream packets from the DVB-S receiver (rtcore/datv.c, datv_sink) -> main/datv/ts.c (PAT / PMT / SDT, the video PES)
 * -> the elementary stream into a ring in the arena -> the H.264 decoder of the DATV video module (main/h264/vdm.h) -> the last
 * picture, drawn by the DATV screen with api_datv_draw (YUV -> RGB565, letterboxed, in the module).
 *
 * The decoder needs millions of instructions per picture, the main loop must never wait that long (the watchdog's late-feed limit is
 * 80 ms, the panel and the radio want a pass every few ms). So it runs as a coroutine (main/h264/vcoro.h) on its own stack in the
 * arena: vplay_poll resumes it for at most VPLAY_SLICE_US; it hands the CPU back after every row of macroblocks once the slice is
 * used up (the module's row hook), between chunks of the stream, and while the module is being unpacked.
 *
 * Arena while the player is open (the digital-mode decoders are stopped and refused meanwhile, vplay_arena_busy):
 *   __dg_arena_start: the coroutine stack (VPLAY_STACK) | the decoder heap ... | VDM_BASE:
 *   the module (code, data, bss; 0x20860000..0x208FFFFF).
 * The module is unpacked from the image (vdm_z, raw deflate, rtcore/inflate.c) at every open: nothing of it survives a close, so the
 * arena is the decoders' again.
 *
 * Behind real time: the ring fills. Above half full the decoder skips the non-reference pictures (B-frames), below a quarter it
 * decodes everything again; when the ring is full the new bytes are dropped (counted) and the decoder is told of the gap (it
 * conceals the damage until the next intra refresh / IDR). */
#include "rt.h"
#include "api.h"
#include "../../datv/ts.h"
#include "../../h264/vdm.h"
#include "../../h264/vcoro.h"

#define VPLAY_RING     (64u << 10)        /* in .bss (uncached: written a byte at a time, read 2 kB at a time): 1.7 s at 300 kbit/s */
#define VPLAY_STACK    (32u << 10)
#define VPLAY_SLICE_US 12000u
#define VPLAY_NHASH    600u
#define VPLAY_NMARK    64u

extern uint8_t __dg_arena_start[];
extern const uint8_t vdm_z[], vdm_z_end[];
long inflate_raw(const uint8_t *in, size_t n, uint8_t *out, size_t cap, void (*idle)(void));
void dg_stop(void);
extern void (*datv_sink)(const uint8_t ts[188], int corrected);

static ts_demux_t TS;
static uint8_t es_ring[VPLAY_RING];
static vcoro_t CO;
static struct {
    uint8_t on, state, dead, skip, hash_on, busy;
    const vdm_api_t *api;
    uint8_t *ring; uint32_t rh, rt, disc, dropped, skipped_drop;
    uint32_t mark[VPLAY_NMARK], mh, mt;                    /* ring positions where a PES packet starts */
    uint8_t *heap; uint32_t heap_bytes;
    uint32_t t_slice, t_win, us_win, pics_win, fps10, cpu_pct, slice_us_max;
    uint32_t pics, pic_seq, nhash, unpack_ms, t_open;
    uint32_t us_total;                             /* microseconds spent in the coroutine since the open (instructions = us x the MIPS) */
    uint32_t load_us, load_slice_max; uint8_t reset_stats;   /* the unpack + open: time in the coroutine, its longest slice */
    char why[32];
} P;
uint32_t vplay_hash[VPLAY_NHASH];                  /* (tests, `datv video hash on`) CRC-32 of each decoded picture, in decode order */

static void say(const char *s) { int i = 0; for (; s[i] && i < (int)sizeof P.why - 1; i++) P.why[i] = s[i]; P.why[i] = 0; }
static void vlog(const char *line) { log_printf("h264: %s", line); }
static void maybe_yield(void) { if (rt_us_now() - P.t_slice >= VPLAY_SLICE_US) vcoro_yield(); }
static void panic_hook(const char *w)
{
    P.dead = 1; P.state = O705_DATV_V_FAIL; say(w);
    log_printf("vplay: the video module stopped: %s", w);
    for (;;) vcoro_yield();                        /* never resumed again (vplay_poll checks dead) */
}
static void pic_cb(void *user, const vd_pic_t *p)
{
    (void)user;
    P.pics++; P.pic_seq++; P.pics_win++;
    if (P.state != O705_DATV_V_PLAY) { P.state = O705_DATV_V_PLAY; P.why[0] = 0; log_printf("vplay: first picture %dx%d after %u ms", p->w, p->h, ms_now() - P.t_open); }
    if (P.hash_on && P.nhash < VPLAY_NHASH) vplay_hash[P.nhash++] = P.api->pic_hash();
}
/* ---- the module: unpack, check, link the hooks */
static int load(void)
{
    const uint8_t *z = vdm_z; uint32_t raw, crc, zn, t0 = ms_now(); long n;
    const vdm_api_t *a = (const vdm_api_t *)VDM_BASE;
    if (vdm_z_end - vdm_z < 16 || z[0] != 'V' || z[1] != 'D' || z[2] != 'M' || z[3] != 'Z') { say("no video module in the image"); return -1; }
    raw = (uint32_t)(z[4] | z[5] << 8 | z[6] << 16 | (uint32_t)z[7] << 24); crc = (uint32_t)(z[8] | z[9] << 8 | z[10] << 16 | (uint32_t)z[11] << 24);
    zn = (uint32_t)(z[12] | z[13] << 8 | z[14] << 16 | (uint32_t)z[15] << 24);
    if (raw > VDM_MAX || zn > (uint32_t)(vdm_z_end - vdm_z) - 16u) { say("video module too large"); return -1; }
    n = inflate_raw(z + 16, zn, (uint8_t *)VDM_BASE, VDM_MAX, maybe_yield);
    if (n != (long)raw || crc32_upd(0, (const void *)VDM_BASE, raw) != crc) { say("video module corrupt"); log_printf("vplay: unpack %ld of %u bytes", n, raw); return -1; }
    if (a->magic != VDM_MAGIC || a->version != VDM_VERSION || a->bss_end > VDM_BASE + VDM_MAX || a->bss_start < VDM_BASE + raw - 8u) { say("video module: wrong version"); return -1; }
    memset((void *)a->bss_start, 0, a->bss_end - a->bss_start);
    mmu_sync_code(VDM_BASE, a->bss_end - VDM_BASE);
    *a->row_hook = maybe_yield; *a->panic_hook = panic_hook; *a->log_hook = vlog;
    P.api = a; P.unpack_ms = ms_now() - t0;
    return 0;
}
static void body(void *arg)
{
    (void)arg;
    if (load() != 0 || P.api->open(P.heap, P.heap_bytes, pic_cb, 0) != 0) {
        if (!P.why[0]) say("the decoder did not open");
        P.state = O705_DATV_V_FAIL; log_printf("vplay: %s", P.why);
        for (;;) vcoro_yield();
    }
    P.state = O705_DATV_V_WAIT; say("waiting for H.264 video"); P.reset_stats = 1;
    log_printf("vplay: video module %u bytes unpacked in %u ms, heap %u bytes", (unsigned)P.api->image_bytes, P.unpack_ms, P.heap_bytes);
    for (;;) {
        uint32_t n = P.rh - P.rt, off = P.rt % VPLAY_RING, c; int f = 0;
        if (!n) { vcoro_yield(); continue; }
        c = n < VPLAY_RING - off ? n : VPLAY_RING - off; if (c > 2048u) c = 2048u;
        while (P.mt != P.mh && (int32_t)(P.mark[P.mt % VPLAY_NMARK] - P.rt) < 0) P.mt++;          /* (marks of dropped bytes) */
        if (P.mt != P.mh) {                         /* a PES packet starts at the mark: feed up to it, then from it with START */
            uint32_t m = P.mark[P.mt % VPLAY_NMARK];
            if (m == P.rt) { f |= VD_FEED_START; P.mt++; if (P.mt != P.mh && P.mark[P.mt % VPLAY_NMARK] - P.rt < c) c = P.mark[P.mt % VPLAY_NMARK] - P.rt; }
            else if (m - P.rt < c) c = m - P.rt;
        }
        if (P.disc) { f |= VD_FEED_DISC; P.disc = 0; }
        P.busy = 1;
        P.api->feed(P.ring + off, c, f);
        P.rt += c; P.busy = 0;
        maybe_yield();
    }
}
/* ---- the stream in */
static void es_cb(void *user, const uint8_t *d, size_t n, int start, int have_pts, uint64_t pts, int disc)
{
    (void)user; (void)have_pts; (void)pts;
    if (disc) P.disc = 1;
    if (TS.in.video_type != 0x1B) { if (TS.in.video_type) say(TS.in.video_type == 0x24 ? "H.265 video: not decoded here" : TS.in.video_type == 0x02 ? "MPEG-2 video: not decoded here" : "video format not decoded here"); return; }
    if (P.state < O705_DATV_V_WAIT || P.dead) return;
    if (VPLAY_RING - (P.rh - P.rt) < n) { P.dropped += (uint32_t)n; P.disc = 1; return; }
    if (start) {                                    /* the PES start: a mark at this byte (dropped when the marks are full) */
        if (P.mh - P.mt < VPLAY_NMARK) P.mark[P.mh++ % VPLAY_NMARK] = P.rh; else P.disc = 1;
    }
    for (size_t i = 0; i < n; i++) P.ring[(P.rh + i) % VPLAY_RING] = d[i];
    P.rh += (uint32_t)n;
}
static void ts_in(const uint8_t ts[188], int corrected) { (void)corrected; if (P.on) ts_push(&TS, ts); }

int vplay_arena_busy(void) { return P.on; }
int vplay_open(void)
{
    uintptr_t a0 = ((uintptr_t)__dg_arena_start + 63u) & ~(uintptr_t)63u;
    if (P.on) return O705_EBUSY;
    dg_stop();
    memset(&P, 0, sizeof P);
    P.ring = es_ring;
    P.heap = (uint8_t *)a0 + VPLAY_STACK;
    if ((uintptr_t)P.heap + (512u << 10) > VDM_BASE) return O705_ESTATE;
    P.heap_bytes = (uint32_t)(VDM_BASE - (uintptr_t)P.heap);
    vcoro_init(&CO, (uint8_t *)a0, VPLAY_STACK, body, 0);
    ts_init(&TS, es_cb, 0);
    P.on = 1; P.state = O705_DATV_V_LOADING; P.t_open = P.t_win = ms_now(); say("loading the decoder");
    datv_sink = ts_in;
    return O705_OK;
}
void vplay_close(void)
{
    if (!P.on) return;
    datv_sink = 0;
    P.on = 0; P.api = 0; P.state = O705_DATV_V_OFF;   /* (the coroutine is dropped where it stands: its stack, the heap and the module are free arena again) */
}
void vplay_poll(void)
{
    uint32_t t0, now, used;
    if (!P.on) return;
    now = ms_now();
    if (now - P.t_win >= 1000u) {                   /* the per-second figures */
        uint32_t dt = now - P.t_win;
        P.fps10 = P.pics_win * 10000u / dt; P.cpu_pct = P.us_win / (dt * 10u); if (P.cpu_pct > 100u) P.cpu_pct = 100u;
        P.pics_win = 0; P.us_win = 0; P.t_win = now;
    }
    if (P.dead || P.state == O705_DATV_V_FAIL) return;
    if (P.state >= O705_DATV_V_WAIT && P.api) {    /* behind real time: skip the non-reference pictures */
        uint32_t fill = (P.rh - P.rt) * 100u / VPLAY_RING;
        int want = fill > 50u ? 1 : fill < 25u ? 0 : P.skip;
        if (want != P.skip) { P.skip = (uint8_t)want; P.api->skip(want); if (want) P.skipped_drop++; }
        if (P.rh == P.rt && !P.busy) return;    /* nothing to do: the coroutine would only yield */
    }
    t0 = rt_us_now(); P.t_slice = t0;
    vcoro_resume(&CO);
    used = rt_us_now() - t0; P.us_win += used; P.us_total += used;
    if (used > P.slice_us_max) P.slice_us_max = used;
    if (P.reset_stats) { P.load_us = P.us_total; P.load_slice_max = P.slice_us_max; P.us_total = 0; P.slice_us_max = 0; P.reset_stats = 0; }
}
static void stats(vd_stats_t *s) { memset(s, 0, sizeof *s); if (P.api && P.state >= O705_DATV_V_WAIT) P.api->stats(s); }
void vplay_get(struct o705_datv *d)
{
    vd_stats_t s;
    const ts_info_t *in = ts_info(&TS);
    stats(&s);
    d->cc_errors = in->cc_errors; d->vpid = in->video_pid; d->apid = in->audio_pid; d->vtype = in->video_type; d->atype = in->audio_type;
    d->service_type = in->service_type; d->have_sdt = in->have_sdt;
    memcpy(d->service, in->service, sizeof d->service - 1); d->service[sizeof d->service - 1] = 0;
    memcpy(d->provider, in->provider, sizeof d->provider - 1); d->provider[sizeof d->provider - 1] = 0;
    d->vstate = P.state; d->cabac = (uint8_t)s.cabac_seen; d->w = (uint16_t)s.w; d->h = (uint16_t)s.h; d->profile = (uint8_t)s.profile; d->level = (uint8_t)s.level;
    d->fps10 = (uint16_t)P.fps10; d->pics = P.pics; d->dropped = P.dropped; d->skipped = P.skipped_drop;
    d->cpu_pct = (uint8_t)P.cpu_pct; d->backlog_pct = (uint8_t)((P.rh - P.rt) * 100u / VPLAY_RING); d->skip_level = P.skip;
    d->heap_peak = s.heap_peak; d->heap_total = s.heap_total; d->pic_seq = P.pic_seq;
    memcpy(d->why, P.why[0] ? P.why : s.why, sizeof d->why); d->why[sizeof d->why - 1] = 0;   /* (the player's reason, else the decoder's: "out of memory", "not 8-bit 4:2:0") */
}
int vplay_draw(uint16_t *fb, int stride, int x, int y, int w, int h)
{
    vd_draw_t i;
    if (!P.on || !P.api || P.dead || P.state != O705_DATV_V_PLAY) return 0;
    return P.api->draw(fb, stride, x, y, w, h, &i);
}
int vplay_console(const char *a, char *o, int cap)
{
    int n = 0; struct o705_datv d; vd_stats_t s;
    while (*a == ' ') a++;
    if (!strcmp(a, "on")) { int r = vplay_open(); return snprintf_(o, cap, "datv video: %s", r == O705_OK ? "open (the module is being unpacked)" : r == O705_EBUSY ? "open already" : "refused (no arena)"); }
    if (!strcmp(a, "off")) { vplay_close(); return snprintf_(o, cap, "datv video: closed"); }
    if (!strcmp(a, "hash on")) { P.hash_on = 1; P.nhash = 0; return snprintf_(o, cap, "datv video: picture hashes on (vplay_hash)"); }
    if (!strncmp(a, "ts ", 3)) {                    /* (tests) `datv video ts <hex address> <packets>`: transport-stream packets from RAM, without the receiver */
        const char *q = a + 3; uint32_t ad = 0, np = 0;
        while (*q == ' ') q++;
        for (;; q++) { unsigned c = (unsigned char)*q, v = c >= '0' && c <= '9' ? c - '0' : (c | 32u) >= 'a' && (c | 32u) <= 'f' ? (c | 32u) - 'a' + 10u : 16u; if (v > 15u) break; ad = ad << 4 | v; }
        while (*q == ' ') q++;
        while (*q >= '0' && *q <= '9') np = np * 10u + (uint32_t)(*q++ - '0');
        if (!P.on || ad < 0x20000000u || ad + np * 188u > 0x20A00000u) return snprintf_(o, cap, "datv video: ts: refused (player off, or not RAM)");
        for (uint32_t i = 0; i < np; i++) ts_push(&TS, (const uint8_t *)ad + i * 188u);
        return snprintf_(o, cap, "datv video: ts: %u packets, backlog %u bytes", np, P.rh - P.rt);
    }
    if (!strncmp(a, "draw ", 5)) {                  /* (tests) `datv video draw <hex address> <w> <h>`: the last picture letterboxed into w x h pixels there */
        const char *q = a + 5; uint32_t ad = 0, w = 0, h = 0;
        while (*q == ' ') q++;
        for (;; q++) { unsigned c = (unsigned char)*q, v = c >= '0' && c <= '9' ? c - '0' : (c | 32u) >= 'a' && (c | 32u) <= 'f' ? (c | 32u) - 'a' + 10u : 16u; if (v > 15u) break; ad = ad << 4 | v; }
        while (*q == ' ') q++;
        while (*q >= '0' && *q <= '9') w = w * 10u + (uint32_t)(*q++ - '0');
        while (*q == ' ') q++;
        while (*q >= '0' && *q <= '9') h = h * 10u + (uint32_t)(*q++ - '0');
        if (ad < 0x20000000u || !w || !h || w > 1024u || ad + w * h * 2u > 0x20A00000u) return snprintf_(o, cap, "datv video: draw: refused");
        return snprintf_(o, cap, "datv video: draw: %s", vplay_draw((uint16_t *)ad, (int)w, 0, 0, (int)w, (int)h) ? "drawn" : "no picture");
    }
    if (!strcmp(a, "flush")) {                      /* (tests) end of a recorded stream: the pictures held for reordering come out */
        if (P.api && P.state >= O705_DATV_V_WAIT && !P.busy) P.api->flush();
        return snprintf_(o, cap, "datv video: flushed, %u pictures", P.pics);
    }
    if (*a && strcmp(a, "stat")) return snprintf_(o, cap, "datv video: usage: datv video [stat] | on | off | hash on | flush");
    memset(&d, 0, sizeof d); vplay_get(&d); stats(&s);
    n += snprintf_(o + n, cap - n, "datv video: %s%s%s, TS video PID %u %s, audio PID %u %s, service '%s' provider '%s'\n",
                   !P.on ? "off" : d.vstate == O705_DATV_V_LOADING ? "loading" : d.vstate == O705_DATV_V_WAIT ? "waiting" : d.vstate == O705_DATV_V_PLAY ? "playing" : "FAILED",
                   d.why[0] ? ": " : "", d.why, d.vpid, ts_stream_name(d.vtype), d.apid, ts_stream_name(d.atype), d.service, d.provider);
    n += snprintf_(o + n, cap - n, "datv video: %ux%u profile %u level %u %s, pictures %u, fps %u.%u, decode cpu %u %%, slice max %u us, backlog %u %%, skip %u, dropped %u bytes, aus %u, errors %u (last %d), refused %u\n",
                   d.w, d.h, d.profile, d.level, d.cabac ? "CABAC" : "CAVLC", d.pics, d.fps10 / 10u, d.fps10 % 10u, d.cpu_pct, P.slice_us_max, d.backlog_pct, d.skip_level, d.dropped, s.aus, s.errors, s.last_err, s.refused);
    n += snprintf_(o + n, cap - n, "datv video: heap peak %u of %u bytes, stack %u of %u, module %u bytes (+bss %u), unpacked in %u ms (load + open %u us in the coroutine, longest slice %u us), hashes %u, decode us total %u",
                   s.heap_peak, P.heap_bytes, (unsigned)vcoro_stack_used(&CO), VPLAY_STACK, P.api ? (unsigned)P.api->image_bytes : 0u,
                   P.api ? (unsigned)(P.api->bss_end - P.api->bss_start) : 0u, P.unpack_ms, P.load_us, P.load_slice_max, P.nhash, P.us_total);
    return n;
}
/* ---- the API (api.h, application side) */
int api_datv_start(uint32_t symrate, unsigned rate)
{
    int r = vplay_open();
    if (r != O705_OK && r != O705_EBUSY) return r;
    r = datv_open(symrate, rate);
    if (r != O705_OK && r != O705_EBUSY) { vplay_close(); return r; }
    return O705_OK;
}
void api_datv_stop(void) { datv_close(); vplay_close(); }
void api_datv_get(struct o705_datv *d) { memset(d, 0, sizeof *d); datv_status(d); vplay_get(d); }
int api_datv_draw(uint16_t *fb, int stride, int x, int y, int w, int h) { return vplay_draw(fb, stride, x, y, w, h); }
