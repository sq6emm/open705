/* open705 product firmware - decoder glue (docs/M3_PLAN.md WP3, owner: agent M3-C).
 *
 * Chain (main/digi/INTEGRATION.md 4-6): api_iq_ring() sets (IF-DSP stream mode 2, 4800 words = 50 ms each) -> digi_dfr_feed
 * (deframer: int32 I, Q pairs, losses, restarts) -> digi_fe_run32 (DIGI_IN_IQ32_12K, centre 0 = the USB dial, automatic gain)
 * -> 8 kS/s audio -> digi_pdec feed (FT8 / FT4 / WSPR / JT4 / PI4 / Q65) or digi_cw feed, digi_wf feed -> step(budget) once a
 * pass -> results through digi_queue -> the line ring (dg_lines) + one `=DIGI ...` log line each.
 * Time: dg_time.c (UTC of the next sample from api_utc_get and the ring's arrival stamps; the decode-dt servo).
 * Memory: the cached arena __dg_arena_start .. __dg_arena_end (main/firmware/link.ld): struct dg_work, then the digi_mem region
 * (fixed block + the one decoder's arena). Nothing here is reachable from an interrupt; everything runs from dg_poll().
 * Faults: dg_fault() (fault path, or a library error such as DIGI_ERR_STACK / DIGI_ERR_CORRUPT) forgets every instance
 * without a library call; dg_poll re-initialises the same mode 0.5 s later. The radio keeps running either way. */
#include <stdint.h>
#include <string.h>
#include "dg.h"
#include "dg_priv.h"
#include "api.h"
#include "o705api.h"
#include "js8_mod.h"
#include "jtty_mod.h"
#include "aprs.h"

struct dg_g dg_g;
volatile uint8_t dg_in_poll;                    /* 1 while dg_poll runs (fault.c: a fault inside the decoders) */
uint32_t dg_nn_us, dg_nn_ms0;                 /* the neural CW reader: time in cwnn_step since its start (CPU share: console `digi`) */
static const void *dg_pmx; static const char *dg_pmx_name;   /* 20261219: module JS8 / JTTY (the decoder core behind the library's glue) while that decoder runs */
static void pmx_put(void) { if (dg_pmx) { digi_js8_core(0); digi_jtty_core(0); mod_put(dg_pmx_name); dg_pmx = 0; } }
const struct cwnn_exports *dg_nnx;             /* 20261219: module CWNN (docs/MODULES.md), held while the neural engine is set up */
static uint8_t dg_mod_wait;                     /* 20261219: lib_init said DG_PENDING (a module is being loaded)  */
extern uint8_t __dg_arena_start[], __dg_arena_end[];

static const char *const mode_names[DG_NMODES] = { "off", "ft8", "ft4", "wspr", "jt4", "pi4", "q65", "cw", "olivia", "contestia", "mfsk", "dsc", "pocsag", "ax25",
                                                   "rtty", "navtex", "acars", "psk31", "sstv", "wefax", "js8", "jtty", "selcal", "ale" };
const char *dg_mode_name(int mode) { return mode >= 0 && mode < DG_NMODES ? mode_names[mode] : "?"; }

static digi_mode_t lib_mode(int m)
{
    switch (m) {
    case DG_RTTY: case DG_NAVTEX: case DG_ACARS: case DG_PSK31: case DG_SSTV: case DG_WEFAX: return DIGI_FT8;   /* (the large arena slot) */
    case DG_FT8: return DIGI_FT8;  case DG_FT4: return DIGI_FT4;  case DG_WSPR: return DIGI_WSPR;
    case DG_JT4: return DIGI_JT4;  case DG_PI4: return DIGI_PI4;  case DG_Q65: return DIGI_Q65;  case DG_JS8: return DIGI_JS8;  case DG_JTTY: return DIGI_JTTY;
    default:     return DIGI_CW;
    }
}
/* Q65 sub: bits 2..0 submode A..E (0..4), bits 5..4 period 0 = 60 s, 1 = 15 s, 2 = 30 s */
static int dg_q65_period(int sub) { int p = (sub >> 4) & 3; return p == 1 ? 15 : p == 2 ? 30 : 60; }
/* the combinations the library decodes at 8 kS/s (main/digi/DESIGN.md "Q65", digi.h digi_q65_init): 15A..C, 30A..D, 60A..E;
 * every other bit pattern (15D / 15E / 30E, period 3, bits 3 / 6 / 7) is refused. 120 / 300 s: not in the library. */
int dg_q65_ok(int sub)
{
    int p = (sub >> 4) & 3, m = sub & 7;
    if (sub < 0 || (sub & ~0x37) || p == 3) return 0;
    return m <= (p == 1 ? 2 : p == 2 ? 3 : 4);
}

/* ---- 20261218: the own stream decoders (dgx.h). Their results go to the library's queue as every other decoder's. */
dgx_img_t dg_img;                                       /* the picture of the image decoders (SSTV, WEFAX); px in the arena slot */
static uint32_t img_saved_seq;
static int x_init(union dgx_any *x, int mode, int sub, digi_queue_t *q, uint32_t bytes)
{
    uintptr_t p = ((uintptr_t)x + sizeof *x + 63u) & ~(uintptr_t)63u;
    if (mode == DG_SSTV || mode == DG_WEFAX) {           /* the picture after the instance: the largest one fits (sizecheck: 1.5 MiB arena) */
        if (p + DGX_IMG_MAXW * DGX_IMG_MAXH * 2u > (uintptr_t)x + bytes) return DIGI_ERR_ARENA;
        dg_img.px = (uint16_t *)p; dg_img.w = dg_img.h = dg_img.rows = 0; dg_img.done = dg_img.busy = 0;
        img_saved_seq = dg_img.seq;
    }
    switch (mode) {
    case DG_SSTV:   return dgx_sstv_init(&x->sstv, sub, &dg_img, digi_queue_put, q);
    case DG_WEFAX:  return dgx_wefax_init(&x->wefax, sub, &dg_img, digi_queue_put, q);
    case DG_RTTY:   return dgx_rtty_init(&x->rtty, sub, digi_queue_put, q);
    case DG_NAVTEX: return dgx_navtex_init(&x->navtex, sub, digi_queue_put, q);
    case DG_ACARS:  return dgx_acars_init(&x->acars, digi_queue_put, q);
    case DG_PSK31:  return dgx_psk_init(&x->psk, sub, digi_queue_put, q);
    default:        return DIGI_ERR_ARG;
    }
}
static void x_feed_audio(union dgx_any *x, int mode, const int16_t *pcm, uint32_t n)
{
    if (mode == DG_RTTY) dgx_rtty_feed(&x->rtty, pcm, n);
    else if (mode == DG_NAVTEX) dgx_navtex_feed(&x->navtex, pcm, n);
    else if (mode == DG_PSK31) dgx_psk_feed(&x->psk, pcm, n);
}
int dg_x_msgs(char *o, int cap)                         /* (dg_console `digi msgs`): the NAVTEX message list */
{
    if (dg_g.mode != DG_NAVTEX || !dg_g.x) return dgx_fmt(o, cap, "digi: msgs: NAVTEX is not running");
    if (!dg_g.x->navtex.nlist) return dgx_fmt(o, cap, "digi: msgs: none yet");
    return dgx_navtex_list(&dg_g.x->navtex, o, cap);
}
static void x_feed_iq(union dgx_any *x, int mode, const int32_t *iq, uint32_t npairs)
{
    if (mode == DG_ACARS) dgx_acars_feed(&x->acars, iq, npairs);
    else if (mode == DG_SSTV) dgx_sstv_feed(&x->sstv, iq, npairs);
    else if (mode == DG_WEFAX) dgx_wefax_feed(&x->wefax, iq, npairs);
}
/* the picture for the view (app/dgview.c): 1 = there is one */
int dg_image(struct dg_image *o)
{
    memset(o, 0, sizeof *o);
    if (!dg_img.px || !dg_img.w || (dg_g.mode != DG_SSTV && dg_g.mode != DG_WEFAX)) return 0;
    o->px = dg_img.px; o->w = dg_img.w; o->h = dg_img.h; o->rows = dg_img.rows; o->done = dg_img.done; o->busy = dg_img.busy;
    o->seq = dg_img.seq; o->changed = dg_img.changed; memcpy(o->title, dg_img.title, sizeof o->title);
    return 1;
}
/* a finished picture -> the SD card (the RT-core writes \OPEN705\IMG\<prefix>nnnn.BMP in the background: O705_MSG_IMG_SAVE) */
static void img_autosave(void)
{
    struct o705_img_save s;
    if (!dg_img.done || dg_img.seq == img_saved_seq || !dg_img.rows) return;
    img_saved_seq = dg_img.seq;
    memset(&s, 0, sizeof s);
    s.addr = (uint32_t)(uintptr_t)dg_img.px; s.w = dg_img.w; s.h = dg_img.rows;
    memcpy(s.prefix, dg_g.mode == DG_WEFAX ? "WEFAX" : "SSTV", dg_g.mode == DG_WEFAX ? 5 : 4);
    log_printf("digi: %s picture %s %ux%u: saving (%u)", dg_mode_name(dg_g.mode), dg_img.title, dg_img.w, dg_img.rows, api_cmd(O705_MSG_IMG_SAVE, &s, sizeof s));
}
int dg_image_clear(void) { if (!dg_img.px || dg_img.busy) return 0; dg_img.w = dg_img.h = dg_img.rows = 0; dg_img.done = 0; dg_img.changed++; return 1; }   /* (not while one is being received) */

static void wf_row(void *user, const uint8_t *row, uint32_t nbins, uint32_t idx)   /* only stores (INTEGRATION.md 4) */
{
    (void)user; (void)idx;
    if (dg_g.wf_head - dg_g.wf_tail >= DG_WF_ROWS) { dg_g.wf_tail++; dg_g.wf_drop++; }
    memcpy(dg_g.wf_row[dg_g.wf_head % DG_WF_ROWS], row, nbins < DIGI_WF_BINS ? nbins : DIGI_WF_BINS);
    dg_g.wf_head++;
}

static uint32_t iq_cmd(uint16_t type, const void *p, uint16_t n) { return api_cmd(type, p, n); }
static void stream_open(void)
{
    struct o705_stream_open o = { O705_STREAM_IQ, O705_RING_IQ, O705_IQ_FMT_MODE2, 0, O705_IQ_RATE };
    iq_cmd(O705_MSG_STREAM_OPEN, &o, sizeof o);
    dg_g.open_ms = api_time_ms(); dg_g.opens++;
}
static void stream_close(void) { struct o705_set_u8 s = { O705_RING_IQ, { 0, 0, 0 } }; iq_cmd(O705_MSG_STREAM_CLOSE, &s, sizeof s); }

/* set the library up for dg_g.mode / dg_g.sub: 0 or a negative library error */
static int lib_init(void)
{
    uintptr_t a0 = ((uintptr_t)__dg_arena_start + 63u) & ~(uintptr_t)63u, r0;
    struct dg_work *w = (struct dg_work *)a0;
    digi_mem_fixed_t *fx;
    digi_fe32_cfg_t fc = { 0.0f, 0.0f, 0, DIGI_AGC_AUTO, 0 };
    void *arena; uint32_t bytes; int rc;
    digi_mode_t lm = lib_mode(dg_g.mode);

    dg_g.inited = 0;
    if (dg_g.mode == DG_CW && dg_g.sub != 1u && !dg_nnx) {  /* 20261219: the neural reader is module CWNN: loaded first (sliced, mod_poll) */
        int st;
        dg_nnx = mod_get("CWNN", &st);
        if (!dg_nnx) {
            if (st == MOD_PENDING) return DG_PENDING;
            log_printf("digi: neural CW reader not available: %s", mod_why("CWNN"));
            return DIGI_ERR_ARG;
        }
        if (dg_nnx->ver != CWNN_EXPORTS_VER) { mod_put("CWNN"); dg_nnx = 0; return DIGI_ERR_ARG; }
    }
    if ((dg_g.mode == DG_JS8 || dg_g.mode == DG_JTTY) && !dg_pmx) {   /* 20261219: the JS8 / JTTY core is a module: loaded first (sliced, mod_poll) */
        const char *mn = dg_g.mode == DG_JS8 ? "JS8" : "JTTY";
        int st;
        const void *x = mod_get(mn, &st);
        if (!x) {
            if (st == MOD_PENDING) return DG_PENDING;
            log_printf("digi: %s decoder not available: %s", mn, mod_why(mn));
            return DIGI_ERR_ARG;
        }
        if (dg_g.mode == DG_JS8) {
            const struct js8_exports *e = x;
            if (e->ver != JS8_EXPORTS_VER) { mod_put(mn); return DIGI_ERR_ARG; }
            digi_js8_core(&e->core);
        } else {
            const struct jtty_exports *e = x;
            if (e->ver != JTTY_EXPORTS_VER) { mod_put(mn); return DIGI_ERR_ARG; }
            digi_jtty_core(&e->core);
        }
        dg_pmx = x; dg_pmx_name = mn;
    }
    r0 = (a0 + sizeof *w + 63u) & ~(uintptr_t)63u;
    if (r0 >= (uintptr_t)__dg_arena_end) return DIGI_ERR_ARENA;
    memset(w, 0, sizeof *w);
    rc = digi_mem_init(&w->mem, (void *)r0, (uint32_t)((uintptr_t)__dg_arena_end - r0), 0);
    if (rc) return rc;
    fx = digi_mem_fixed(&w->mem);
    memset(fx, 0, sizeof *fx);
    digi_set_clock(api_time_us);
    digi_dfr_init(&w->dfr, 0);
    if ((rc = digi_fe_init32(&fx->fe, DIGI_IN_IQ32_12K, &fc))) return rc;
    digi_queue_init(&fx->queue);
    if ((rc = digi_wf_init(&fx->wf, DG_WF_HOP, -110.0f, wf_row, 0))) return rc;
    arena = digi_mem_acquire(&w->mem, lm, &bytes);
    if (!arena) return DIGI_ERR_ARENA;
    dg_g.w = w; dg_g.fe = &fx->fe; dg_g.wf = &fx->wf; dg_g.q = &fx->queue; dg_g.pd = 0; dg_g.cw = 0; dg_g.x = 0; dg_g.nn = 0; dg_skim_off();
    dg_g.arena_bytes = (uint32_t)((uintptr_t)__dg_arena_end - a0);
    if (DG_IS_X(dg_g.mode)) {               /* 20261218: an own stream decoder (dgx.h) in the arena slot */
        if (bytes < sizeof(union dgx_any)) return DIGI_ERR_ARENA;
        dg_g.x = (union dgx_any *)arena;
        rc = x_init(dg_g.x, dg_g.mode, dg_g.sub, &fx->queue, bytes);
    } else if (dg_dec_is(dg_g.mode)) rc = dg_dec_init(dg_g.mode, dg_g.sub, arena, bytes, &fx->queue);   /* (20261218: dg_dec.c) */
    else if (dg_g.mode == DG_CW && dg_g.sub != 1u) {        /* the neural reader (cwnn.h; sub 1 = the classic decoder below) */
        cwnn_cfg_t nc; memset(&nc, 0, sizeof nc);
        nc.max_stations = dg_cw_nst; nc.on_result = digi_queue_put; nc.user = &fx->queue; nc.on_tones = dg_skim_tones;
        rc = dg_nnx->init(arena, bytes, &nc);
        if (!rc) {
            dg_g.nn = dg_nnx->of(arena); dg_nn_us = 0; dg_nn_ms0 = api_time_ms();
            dg_skim_init((uint8_t *)arena + dg_nnx->bytes() + 16u, bytes - dg_nnx->bytes() - 16u, dg_g.nn, &fx->queue);   /* (the skimmer's cheap channels: the rest of the arena) */
        }
    } else if (dg_g.mode == DG_CW) {
        digi_cw_cfg_t cc; memset(&cc, 0, sizeof cc);
        cc.on_result = digi_queue_put; cc.user = &fx->queue;
        dg_g.cw = (digi_cw_t *)arena;
        rc = digi_cw_init(dg_g.cw, &cc, (uint8_t *)arena + DIGI_MEM_CW_T_BYTES, bytes - DIGI_MEM_CW_T_BYTES);
    } else {
        digi_pcfg_t pc; memset(&pc, 0, sizeof pc);
        pc.on_result = digi_queue_put; pc.user = &fx->queue;
        pc.submode = dg_g.mode == DG_Q65 ? (dg_g.sub & 7) : dg_g.sub;
        dg_g.pd = &fx->pdec;
        switch (dg_g.mode) {
        case DG_FT8:  rc = digi_ft8_init(dg_g.pd, &pc, arena, bytes); break;
        case DG_FT4:  rc = digi_ft4_init(dg_g.pd, &pc, arena, bytes); break;
        case DG_WSPR: rc = digi_wspr_init(dg_g.pd, &pc, arena, bytes); break;
        case DG_JT4:  rc = digi_jt4_init(dg_g.pd, &pc, arena, bytes); break;
        case DG_PI4:  rc = digi_pi4_init(dg_g.pd, &pc, arena, bytes); break;
        case DG_JS8:  rc = digi_js8_init(dg_g.pd, &pc, arena, bytes); break;
        case DG_JTTY: rc = digi_jtty_init(dg_g.pd, &pc, arena, bytes); break;
        default:      pc.period_s = dg_q65_period(dg_g.sub); rc = digi_q65_init(dg_g.pd, &pc, arena, bytes); break;
        }
    }
    if (rc) { dg_g.pd = 0; dg_g.cw = 0; dg_g.x = 0; dg_g.nn = 0; dg_skim_off(); return rc; }
    dg_time_reset();
    dg_g.decoding = 0; dg_g.sv_n = 0; dg_g.sv_hold_until = 0;
    dg_g.inited = 1;
    return 0;
}

int dg_start(int mode, int sub)
{
    int rc; char db[24];
    if (mode <= DG_OFF || mode >= DG_NMODES) return -1;
    if (mode == DG_JT4 && (sub < 0 || sub > 6)) return -1;
    if (mode == DG_JS8 && (sub < 0 || sub > 3)) return -1;
    if (mode == DG_JTTY && sub) return -1;
    if (mode == DG_Q65 && !dg_q65_ok(sub)) return -1;
    if (dg_dec_is(mode) && !dg_dec_sub_ok(mode, sub)) return -1;     /* (20261218: dg_dec.c) */
    if (mode == DG_RTTY && ((sub & 7) >= DGX_RTTY_NPROF || (sub & ~0x0F))) return -1;
    if (mode == DG_NAVTEX && (sub & ~0x09)) return -1;
    if (mode == DG_ACARS && sub) return -1;
    if (mode == DG_PSK31 && (sub < 0 || sub > 2)) return -1;   /* 0 PSK31, 1 PSK63, 2 PSK125 */
    if (mode == DG_SSTV && (sub & ~DGX_SSTV_LSB)) return -1;
    if (mode == DG_WEFAX && (sub & ~(DGX_WEFAX_LSB | 1))) return -1;   /* 0 IOC 576, 1 IOC 288; | LSB */
    if (vplay_arena_busy()) { log_printf("digi: %s refused: the DATV picture player has the arena", dg_mode_name(mode)); return -3; }   /* (20261219, rtcore/vplay.c) */
    dg_lf_stop();                                        /* (20261218: a long-wave sync gives the ring and the arena back) */
    { void rade_stop(const char *why); rade_stop("a decoder was started"); }   /* (20261224: the RADE speed test uses the arena) */
    { void fdv_stop(void); fdv_stop(); }                 /* (20261218: so does FreeDV, main/firmware/fdv) */
    aprs_rx_stop();                                      /* (20261218: so does the APRS / D-PRS receiver) */
    if (dg_g.mode != DG_OFF) dg_stop();
    dg_g.mode = (uint8_t)mode; dg_g.sub = (uint8_t)sub;
    if (!dg_g.budget_us) dg_g.budget_us = 5000u;
    dg_g.servo_on = 1; dg_g.wf_on = 1;
    rc = lib_init();
    if (rc == DG_PENDING) { dg_mod_wait = 1; rc = 0; }   /* 20261219: its module is being loaded: dg_poll finishes the set-up */
    if (rc) {
        log_printf("digi: %s refused: library init %d", dg_mode_name(mode), rc);
        dg_g.mode = DG_OFF; dg_g.state = DG_ST_OFF;
        return rc < 0 ? rc : -1;
    }
    dg_g.state = DG_ST_WAIT_IQ;
    dg_g.epoch = api_iq_ring()->epoch; dg_g.ring_lost_seen = dg_g.sets_lost_ring0 = api_iq_ring()->lost_sets;
    dg_g.sets = 0; dg_g.lost_pairs = 0;                   /* (seq keeps counting: the UI asks with since_seq) */
    api_iq_ring()->tail_set = api_iq_ring()->head_set;  /* start from now: old sets are not ours */
    dg_g.last_set_ms = api_time_ms();
    stream_open();
    log_printf("digi: %s sub %d on: arena %u K, region %u K, centre 0 Hz (USB dial %s)", dg_mode_name(mode), sub,
               dg_mod_wait ? 0u : dg_g.w->mem.arena_bytes / 1024u, dg_g.arena_bytes / 1024u, dg_u64(dg_g.dial_hz, db));
    return 0;
}

void dg_stop(void)
{
    if (dg_g.mode != DG_OFF) {
        const digi_pstats_t *s = dg_g.pd ? digi_pdec_stats(dg_g.pd) : 0;
        log_printf("digi: %s off: %u periods, %u lines, %u skipped", dg_mode_name(dg_g.mode), s ? s->periods : 0u, dg_g.seq, s ? s->skipped : 0u);
        stream_close();
    }
    dg_g.mode = DG_OFF; dg_g.state = DG_ST_OFF; dg_g.inited = 0; dg_g.pd = 0; dg_g.cw = 0; dg_g.x = 0; dg_g.nn = 0; dg_dec_stop(); dg_skim_off();
    if (dg_nnx) { mod_put("CWNN"); dg_nnx = 0; }       /* 20261219: the module goes with the decoder */
    pmx_put();
    dg_mod_wait = 0;
}

void dg_fault(void)                     /* no library call: its state is undefined after a fault */
{
    dg_g.faults++;
    dg_lf_fault();                                       /* (20261218) */
    aprs_rx_fault();
    dg_rds_fault();                                      /* (20261218v33) */
    dg_g.inited = 0; dg_g.pd = 0; dg_g.cw = 0; dg_g.x = 0; dg_g.nn = 0; dg_in_poll = 0; dg_dec_stop(); dg_skim_off();
    dg_mod_wait = 0;
    if (dg_nnx) { mod_put("CWNN"); dg_nnx = 0; }       /* 20261219: (a fault inside the module itself: the manager drops it, this put is then void) */
    pmx_put();
    dg_g.state = dg_g.mode ? DG_ST_FAULT : DG_ST_OFF;
    dg_g.fault_ms = api_time_ms();
}

void dg_set_dial(uint64_t hz) { dg_g.dial_hz = hz; }
void dg_servo(int on) { dg_g.servo_on = on != 0; }       /* the decode-dt time servo on / off (console `digi servo`, tests) */

/* ---- results -> lines */
static void put_line(const digi_result_t *r)
{
    struct dg_line *l = &dg_g.line[(dg_g.seq + 1u) % DG_LINES];   /* (v21: the slot of the line's own seq, as dg_lines reads it - it was seq - 1:
                                                                   * the DIGI screen's take() looped for ever on an empty slot at the first decode) */
    float snr = r->snr_db, dt = r->dt_s * 100.0f, f = r->freq_hz;
    uint32_t i, tod = r->t_ms, known = dg_g.pd ? dg_g.pd->have_time : 0u;
    int c;
    if (!dg_g.pd) known = dg_time_ms_of_day(&tod);       /* CW: the time of the line */
    memset(l, 0, sizeof *l);
    l->snr = (int16_t)(snr < 0 ? snr - 0.5f : snr + 0.5f);
    l->dt_cs = (int16_t)(dt < 0 ? dt - 0.5f : dt + 0.5f);
    l->audio_hz = (uint16_t)(f > 0 ? f + 0.5f : 0.0f);
    l->rf_hz = dg_g.dial_hz ? dg_g.dial_hz + l->audio_hz : 0u;     /* (64 bit: a transverter RF) */
    l->mode = dg_g.mode;
    for (i = 0; i < sizeof l->text - 1u && r->text[i]; i++) l->text[i] = r->text[i];
    l->utc_s = known ? dg_utc_day_s(tod) : 0u;
    l->seq = ++dg_g.seq;
    if (dg_g.mode == DG_CW) dg_cw_rows_put(l, (int)r->aux);    /* (20261219) the row of its signal (cwnn_rows.c) */
    c = l->dt_cs < 0 ? -l->dt_cs : l->dt_cs;
    /* =DIGI <mode> <hhmmss|p<count>> <snr> <dt s> <freq Hz> <quality> <aux> <text>  (INTEGRATION.md 7) */
    if (known)
        log_printf("=DIGI %s %02u%02u%02u %s%d %c%d.%02d %u.%u %d %d %s", dg_mode_name(dg_g.mode), tod / 3600000u, tod / 60000u % 60u,
                   tod / 1000u % 60u, DG_SG(l->snr), l->dt_cs < 0 ? '-' : '+', c / 100, c % 100, (uint32_t)(f * 10.0f + 0.5f) / 10u,
                   (uint32_t)(f * 10.0f + 0.5f) % 10u, r->quality, (int)r->aux, l->text);
    else
        log_printf("=DIGI %s p%u %s%d %c%d.%02d %u.%u %d %d %s", dg_mode_name(dg_g.mode), dg_g.pd && dg_g.pd->period_n ? tod / (dg_g.pd->period_n / 8u) : 0u,
                   DG_SG(l->snr), l->dt_cs < 0 ? '-' : '+', c / 100, c % 100, (uint32_t)(f * 10.0f + 0.5f) / 10u,
                   (uint32_t)(f * 10.0f + 0.5f) % 10u, r->quality, (int)r->aux, l->text);
}

int dg_lines(struct dg_line *out, int max, uint32_t since_seq)
{
    uint32_t first = dg_g.seq > DG_LINES ? dg_g.seq - DG_LINES + 1u : 1u, s;
    int n = 0;
    if (since_seq + 1u > first) first = since_seq + 1u;
    for (s = first; s <= dg_g.seq && n < max; s++) out[n++] = dg_g.line[s % DG_LINES];
    return n;
}

int dg_wf_take(uint8_t row[256])
{
    if (dg_g.wf_head == dg_g.wf_tail) return 0;
    memcpy(row, dg_g.wf_row[dg_g.wf_tail % DG_WF_ROWS], DIGI_WF_BINS);
    dg_g.wf_tail++;
    return 1;
}

void dg_status(struct dg_status *st)
{
    const digi_pstats_t *ps = dg_g.inited && dg_g.pd ? digi_pdec_stats(dg_g.pd) : 0;
    struct o705_utc u;
    memset(st, 0, sizeof *st);
    st->state = dg_g.state; st->mode = dg_g.mode; st->sub = dg_g.sub; st->faults = dg_g.faults;
    st->utc_source = api_utc_get(&u) ? u.source : O705_UTC_NONE;
    st->dial_hz = dg_g.dial_hz; st->lines = dg_g.seq;
    if (ps) { st->periods = ps->periods; st->skipped = ps->skipped; st->aborted = ps->aborted; st->damaged = ps->damaged_periods; }
    st->iq_sets = dg_g.sets;
    st->iq_lost = (api_iq_ring()->lost_sets - dg_g.sets_lost_ring0) + dg_g.lost_pairs / 600u;
    st->iq_epoch = dg_g.epoch;
    if (dg_g.inited) { float l = digi_fe_level_dbfs(dg_g.fe) * 10.0f; st->level_db10 = (int16_t)(l < -2000.0f ? -2000 : l); }
    st->time_off_ms = dg_g.time_off_ms;
    st->step_us_max = dg_g.step_us_max; dg_g.step_us_max = 0;
    st->arena_bytes = dg_g.inited ? dg_g.w->mem.arena_bytes : 0u;
}

/* ---- the pump: ring sets -> deframer -> front end -> decoder / waterfall */
static void feed_audio(const int16_t *pcm, uint32_t n)
{
    if (!n) return;
    if (dg_g.x) x_feed_audio(dg_g.x, dg_g.mode, pcm, n);
    else if (dg_g.pd) digi_pdec_feed(dg_g.pd, pcm, n); else if (dg_g.nn) { dg_nnx->feed(dg_g.nn, pcm, n); dg_skim_feed(pcm, n); } else if (dg_g.cw) digi_cw_feed(dg_g.cw, pcm, n); else dg_dec_audio(pcm, n);
    if (dg_g.wf_on) digi_wf_feed(dg_g.wf, pcm, n);
}

static void pump_set(const uint32_t *w, uint32_t nw)
{
    struct dg_work *k = dg_g.w;
    uint32_t off = 0;
    while (off < nw) {
        digi_dfr_out_t o;
        uint32_t used = digi_dfr_feed(&k->dfr, w + off, nw - off, k->iq, DG_PAIRS_MAX, &o);
        off += used;
        if (o.events & (DIGI_DFR_EV_RESTART | DIGI_DFR_EV_FORMAT)) {
            if (o.events & DIGI_DFR_EV_FORMAT) { digi_fe32_cfg_t fc = { 0.0f, 0.0f, 0, DIGI_AGC_AUTO, 0 }; digi_fe_init32(dg_g.fe, DIGI_IN_IQ32_12K, &fc); }
            dg_time_reset();
        } else if (o.lost) {
            uint32_t a = digi_dfr_lost_audio(&k->dfr, &o);
            dg_g.lost_pairs += o.lost;
            if (dg_g.pd) digi_pdec_drop(dg_g.pd, a);
        }
        dg_g.pairs += o.nframes + ((o.events & (DIGI_DFR_EV_RESTART | DIGI_DFR_EV_FORMAT)) ? 0u : o.lost);   /* dg_time.c reference */
        if (o.nframes && o.mode == 2) {
            if (dg_g.x) x_feed_iq(dg_g.x, dg_g.mode, k->iq, o.nframes);          /* (ACARS: the IQ itself) */
            else if (!dg_g.pd && !dg_g.cw) dg_dec_iq(k->iq, o.nframes);   /* (20261218: dg_dec.c decoders that take the I/Q: FM channels) */
            feed_audio(k->pcm, digi_fe_run32(dg_g.fe, k->iq, o.nframes, k->pcm));
        }
        if (!used && !o.nframes) break;                  /* (cannot happen with max_frames >= nwords / 2 + 12) */
    }
}

static void pump(void)
{
    struct o705_iqring *r = api_iq_ring();
    uint32_t n = 0, now = api_time_ms();
    if (r->magic != O705_IQ_MAGIC || r->set_words != O705_IQ_SET_WORDS) return;
    if (r->epoch != dg_g.epoch) {                         /* the stream (re)started: re-lock, time again */
        dg_g.epoch = r->epoch;
        digi_dfr_reset(&dg_g.w->dfr);
        dg_time_reset();
    }
    if (r->lost_sets != dg_g.ring_lost_seen) {            /* the ring overran (we were late): the arrival stamps of the sets
                                                          * still in it are not 50 ms apart - start the reference again */
        dg_g.ring_lost_seen = r->lost_sets;
        dg_time_reset();
    }
    while (r->head_set != r->tail_set && n < DG_SETS_PASS) {
        uint32_t t = r->tail_set, tm;
        if (r->head_set - t > O705_IQ_SETS) { r->tail_set = r->head_set - O705_IQ_SETS; continue; }   /* (producer behind us: the oldest) */
        tm = r->t_ms[t % O705_IQ_SETS];
        pump_set(O705_IQ_DATA(r, t), O705_IQ_SET_WORDS);
        if (r->tail_set != t) continue;                  /* the producer overwrote it while we read: lost (seq numbers tell) */
        r->tail_set = t + 1u;
        dg_time_set_arrival(t, tm);
        dg_time_feed_done();
        dg_g.sets++; n++;
        dg_g.last_set_ms = now;
    }
    if (n) {
        if (dg_g.state == DG_ST_WAIT_IQ || dg_g.state == DG_ST_WAIT_TIME || dg_g.state == DG_ST_RUN) {
            uint32_t tod;
            dg_g.state = dg_time_ms_of_day(&tod) ? DG_ST_RUN : DG_ST_WAIT_TIME;
        }
    } else if (now - dg_g.last_set_ms > 1000u) {
        dg_g.state = DG_ST_WAIT_IQ;
        if (now - dg_g.open_ms > 3000u) stream_open();   /* (RX restarted, stream refused while RX was off, ...) */
    }
}

static void drain(void)
{
    digi_result_t r;
    while (digi_queue_get(dg_g.q, &r)) {
        put_line(&r);
        dg_time_result(&r);
    }
}

static void step(void)
{
    int rc;
    uint32_t b = dg_g.budget_us, now = api_time_ms();
    if (!dg_g.pd && !dg_g.cw && !dg_g.nn) return;                   /* (dg_dec.c decoders and the own dgx decoders: the work is done in the feed) */
    if (dg_g.nn) {
        uint32_t t0 = api_time_us();
        do { rc = dg_nnx->step(dg_g.nn, 4); if (dg_skim_step(2) == DIGI_BUSY) rc = DIGI_BUSY; } while (rc == DIGI_BUSY && api_time_us() - t0 < b);
        dg_nn_us += api_time_us() - t0;
        return;
    }
    if (dg_g.cw) {
        uint32_t t0 = api_time_us();
        do rc = digi_cw_step(dg_g.cw, 4); while (rc == DIGI_BUSY && api_time_us() - t0 < b);
        return;
    }
    /* adaptive budget: the longer a decode has been running relative to the period, the more of each pass it gets */
    if (dg_g.pd->co_state == 1) {
        uint32_t per = dg_g.pd->pm ? dg_g.pd->period_n / 8u : 15000u, el;
        if (!dg_g.decoding) { dg_g.decoding = 1; dg_g.dec_t0_ms = now; }
        el = now - dg_g.dec_t0_ms;
        if (el > per * 8u / 10u) b *= 4u; else if (el > per / 2u) b *= 2u;
    } else if (dg_g.decoding) dg_g.decoding = 0;
    rc = digi_pdec_step(dg_g.pd, b);
    if (rc < 0) {                                        /* DIGI_ERR_STACK / DIGI_ERR_CORRUPT: the instance is dead */
        log_printf("digi: %s decoder failed (%d): re-init", dg_mode_name(dg_g.mode), rc);
        dg_fault();
        return;
    }
    if (rc == DIGI_IDLE && dg_g.pd->co_state == 0) dg_time_period_done();
}

void dg_poll(void)
{
    uint32_t t0;
    dg_in_poll = 1; dg_rds_poll(); dg_in_poll = 0;           /* (20261218v33: RDS in WFM, dg_rds.c: first, so that it pauses before another decoder uses the arena it shares) */
    if (dg_g.mode == DG_OFF) { dg_in_poll = 1; dg_lf_poll(); aprs_rx_poll(); dg_in_poll = 0; return; }   /* (20261218: the long-wave sync, when one runs; fault-guarded as the rest) */
    if (dg_g.state == DG_ST_FAULT || !dg_g.inited) {
        int rc;
        if (!dg_mod_wait && api_time_ms() - dg_g.fault_ms < 500u) return;
        rc = lib_init();
        if (rc == DG_PENDING) { dg_mod_wait = 1; return; }  /* (20261219: its module is still loading: next pass) */
        if (!dg_mod_wait) dg_g.reinits++;
        if (rc) { dg_mod_wait = 0; dg_g.fault_ms = api_time_ms(); dg_g.state = DG_ST_FAULT; return; }
        if (dg_mod_wait) log_printf("digi: %s on (its module is loaded)", dg_mode_name(dg_g.mode));
        else log_printf("digi: %s re-initialised after a fault (%u)", dg_mode_name(dg_g.mode), dg_g.faults);
        if (!dg_mod_wait) api_iq_ring()->tail_set = api_iq_ring()->head_set;   /* (after a fault: from now; after a module load: the sets since dg_start are kept) */
        dg_mod_wait = 0;
        dg_g.state = DG_ST_WAIT_IQ; dg_g.last_set_ms = api_time_ms();
        return;
    }
    t0 = api_time_us();
    dg_in_poll = 1;
    if (dg_g.inject) {                                   /* test hook (`digi inject fault|guard`) */
        uint32_t k = dg_g.inject; dg_g.inject = 0;
        if (k == 1) { log_printf("digi: injected fault"); dg_fault(); return; }
        if (k == 2 && dg_g.pd) ((uint32_t *)dg_g.pd->arena_end)[-1] ^= 0x5A5A5A5Au;   /* guard B: found after the next decode */
    }
    pump();
    if (dg_g.inited) step();
    if (dg_g.inited) {
        drain();
        if (dg_g.wf_on) digi_wf_step(dg_g.wf);
        if (dg_g.x) img_autosave();                     /* (20261218: a finished SSTV / WEFAX picture to the card) */
    }
    dg_in_poll = 0;
    dg_g.pass_us_last = api_time_us() - t0;
    if (dg_g.pass_us_last > dg_g.step_us_max) dg_g.step_us_max = dg_g.pass_us_last;
    if (dg_g.pass_us_last > dg_g.step_us_max_all) dg_g.step_us_max_all = dg_g.pass_us_last;
}

/* standard dials (WSJT-X defaults, IARU region 1) per o705_state.band_row (630m 160m 80m 60m 40m 30m 20m 17m 15m 12m 10m 6m 4m 2m 70cm) */
static const uint32_t dial_ft8[15]  = { 474200u, 1840000u, 3573000u, 5357000u, 7074000u, 10136000u, 14074000u, 18100000u, 21074000u,
                                        24915000u, 28074000u, 50313000u, 70154000u, 144174000u, 432174000u };
static const uint32_t dial_ft4[15]  = { 0u, 0u, 3575000u, 0u, 7047500u, 10140000u, 14080000u, 18104000u, 21140000u, 24919000u,
                                        28180000u, 50318000u, 0u, 144170000u, 0u };
static const uint32_t dial_wspr[15] = { 474200u, 1836600u, 3568600u, 5364700u, 7038600u, 10138700u, 14095600u, 18104600u, 21094600u,
                                        24924600u, 28124600u, 50293000u, 70091000u, 144489000u, 432300000u };
/* Q65: WSJT-X 2.7.0 models/FrequencyList.cpp, the Q65 entries for IARU region 1 / all regions: 6 m 50.275 (the
 * ionoscatter / meteor scatter dial; 50.211 = the EME one), 2 m 144.116, 70 cm 432.065 MHz. WSJT-X has no Q65 dial on
 * HF and none on 4 m: those rows are 0 (BAND skips them, entering Q65 there keeps the dial). */
static const uint32_t dial_q65[15]  = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 50275000u, 0u, 144116000u, 432065000u };
/* 20261218, the own decoders (IARU region 1 band plans; signals 0 .. 3 kHz above the USB-D dial, as FT8): RTTY the start of the RTTY
 * segment (14.080 / 7.040 ...), PSK31 the customary PSK31 dials (14.070 / 7.040 / 3.580 ...), SSTV the calling frequencies (3.735 and
 * 7.165 are LSB by custom: the DIGI screen tunes LSB-D there, dg_sstv_lsb) */
static const uint32_t dial_rtty[15]  = { 0u, 0u, 3580000u, 0u, 7040000u, 10140000u, 14080000u, 18100000u, 21080000u, 24920000u,
                                         28080000u, 0u, 0u, 0u, 0u };
static const uint32_t dial_psk[15]   = { 0u, 1838000u, 3580000u, 0u, 7040000u, 10142000u, 14070000u, 18097000u, 21070000u, 24920000u,
                                         28120000u, 50290000u, 0u, 144138000u, 0u };
static const uint32_t dial_sstv[15]  = { 0u, 0u, 3735000u, 0u, 7165000u, 0u, 14230000u, 0u, 21340000u, 0u, 28680000u, 50510000u, 0u, 144500000u, 0u };
/* the channel modes (no amateur band row): NAVTEX 518 kHz (international, English) / 490 kHz (national) / 4209.5 kHz (HF NAVTEX);
 * ACARS VHF: 131.725 (Europe primary), 131.525 (Europe secondary), 131.825, 131.550 (world primary), 129.125, 130.025, 130.450 MHz */
static const uint32_t chan_navtex[] = { 518000u, 490000u, 4209500u, 0u };
static const uint32_t chan_acars[]  = { 131725000u, 131525000u, 131825000u, 131550000u, 129125000u, 130025000u, 130450000u, 0u };
/* WEFAX (the assigned frequencies; the dial is 1.9 kHz below: dg_wefax_dial): DWD Pinneberg 3855 / 7880 / 13882.5 kHz, Northwood
 * (UK Met Office) 2618.5 / 4610 / 8040 / 11086.5 kHz */
static const uint32_t chan_wefax[]  = { 3855000u, 7880000u, 13882500u, 2618500u, 4610000u, 8040000u, 11086500u, 0u };
uint32_t dg_wefax_dial(uint32_t assigned_hz) { return assigned_hz - 1900u; }
uint32_t dg_chan_dial(int mode, int i)
{
    const uint32_t *t = mode == DG_NAVTEX ? chan_navtex : mode == DG_ACARS ? chan_acars : mode == DG_WEFAX ? chan_wefax : 0;
    int k;
    if (!t || i < 0) return 0;
    for (k = 0; k < i && t[k]; k++) { }
    return t[k];
}
/* the NAVTEX dial: the receiver in USB-D, the dial 1700 Hz below the carrier (the SITOR-B tones at 1615 / 1785 Hz audio) */
uint32_t dg_navtex_dial(uint32_t carrier_hz) { return carrier_hz - 1700u; }
int dg_sstv_lsb(uint32_t dial_hz) { return dial_hz < 10000000u; }
/* JS8: JS8Call FrequencyList.cpp (a7ff1be0), every region: 160 m .. 2 m; no 630 m / 60 m / 4 m / 70 cm dial */
static const uint32_t dial_js8[15]  = { 0u, 1842000u, 3578000u, 0u, 7078000u, 10130000u, 14078000u, 18104000u, 21078000u, 24922000u,
                                        28078000u, 50318000u, 0u, 144178000u, 0u };
/* JTTY: WSJT-X v3.2.0-rc1 models/FrequencyList.cpp, the JTTY entries (every region): 160 m .. 10 m; none on 630 m / 60 m / 6 m and up */
static const uint32_t dial_jtty[15] = { 0u, 1838000u, 3575000u, 0u, 7090000u, 10140000u, 14090000u, 18100000u, 21090000u, 24920000u,
                                        28090000u, 0u, 0u, 0u, 0u };
uint32_t dg_band_dial(int mode, int band_row)
{
    if (band_row < 0 || band_row >= 15) return 0;
    if (mode == DG_RTTY) return dial_rtty[band_row];
    if (mode == DG_PSK31) return dial_psk[band_row];
    if (mode == DG_SSTV) return dial_sstv[band_row];
    if (mode == DG_FT8) return dial_ft8[band_row];
    if (mode == DG_FT4) return dial_ft4[band_row];
    if (mode == DG_WSPR) return dial_wspr[band_row];
    if (mode == DG_Q65) return dial_q65[band_row];
    if (mode == DG_JS8) return dial_js8[band_row];
    if (mode == DG_JTTY) return dial_jtty[band_row];
    return 0;
}

/* 20261218 (tools/cwnn): the CW engine's line for the DIGI screen */
int dg_cw_info(char *o, int cap)
{
    struct cwnn_stat s;
    int snr;
    if (dg_g.mode != DG_CW) return dg_fmt(o, cap, "-");
    if (!dg_g.nn) return dg_fmt(o, cap, dg_g.sub == DG_CW_CLASSIC ? "classic" : "neural (not running)");
    dg_nnx->stats(dg_g.nn, &s);
    if (!s.results) return dg_fmt(o, cap, "neural %u st", s.nst);
    snr = (int)(s.snr_db < 0 ? s.snr_db - 0.5f : s.snr_db + 0.5f);
    return dg_fmt(o, cap, "neural %u st %d WPM %d Hz %s%d dB", s.nst, (int)(s.wpm + 0.5f), (int)(s.hz + 0.5f), DG_SG(snr));
}
