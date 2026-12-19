/* open705 product firmware - the CW skimmer's cheap channels (owner 2026-12-19: decode ALL CW signals of the <= 3 kHz passband).
 *
 * The neural reader (cwnn.c) reads at most dg_cw_nst stations (its CPU: ~15 % of the A9 each). Every OTHER narrow keyed tone its
 * scan finds (cwnn_cfg_t on_tones, every 2.5 s) gets a cheap channel here: one instance of the classic decoder (main/digi digi_cw)
 * fixed on that tone (cfg f_fixed: no search of its own; its envelope detector, timing model and character assembler). Channels
 * whose tone the scan has not found for SKIM_LOST scans (10 s), or that a neural station took over (within SKIM_NEAR Hz), are
 * flushed and freed. Their results go to the same queue as the neural reader's (the rows of cwnn_rows.c, the =DIGI log).
 * Memory: the decoder arena after the neural reader's (dg.c lib_init), one block of DIGI_MEM_CW_T_BYTES + DIGI_CW_ARENA_BYTES a
 * channel; the count: what fits, at most dg_cw_skim (default SKIM_DEF, console `digi cwskim N`). Main loop only. */
#include <stdint.h>
#include <string.h>
#include "dg_priv.h"

#define SKIM_MAXCH 16u
#define SKIM_DEF   8u
#define SKIM_NEAR  50.0f                /* a tone this close to a channel's is that channel */
#define SKIM_LOST  4u                   /* scans */
#define SKIM_BLOCK ((DIGI_MEM_CW_T_BYTES + DIGI_CW_ARENA_BYTES + 63u) & ~63u)

uint8_t dg_cw_skim = SKIM_DEF;
struct skim_ch { uint8_t used, lost; float hz; digi_cw_t *cw; };
static struct { struct skim_ch ch[SKIM_MAXCH]; uint8_t *mem; uint32_t nmax; cwnn_t *nn; digi_queue_t *q; uint32_t opened, closed; } K;

int dg_skim_init(void *mem, uint32_t bytes, cwnn_t *nn, digi_queue_t *q)
{
    uintptr_t a = ((uintptr_t)mem + 63u) & ~(uintptr_t)63u;
    memset(&K, 0, sizeof K);
    if (a - (uintptr_t)mem >= bytes) return 0;
    bytes -= (uint32_t)(a - (uintptr_t)mem);
    K.mem = (uint8_t *)a; K.nn = nn; K.q = q;
    K.nmax = bytes / SKIM_BLOCK;
    if (K.nmax > dg_cw_skim) K.nmax = dg_cw_skim;
    if (K.nmax > SKIM_MAXCH) K.nmax = SKIM_MAXCH;
    return (int)K.nmax;
}
void dg_skim_off(void) { memset(&K, 0, sizeof K); }

static void ch_close(struct skim_ch *c) { digi_cw_flush(c->cw); c->used = 0; K.closed++; }

/* cwnn on_tones: the narrow tones of a scan */
void dg_skim_tones(void *user, const float *hz, const float *snr, uint32_t n)
{
    uint32_t i, k;
    (void)user; (void)snr;
    if (!K.nmax) return;
    for (k = 0; k < K.nmax; k++) if (K.ch[k].used) {
        K.ch[k].lost++;
        if (dg_nnx->covers(K.nn, K.ch[k].hz)) ch_close(&K.ch[k]);       /* (the neural reader took it) */
    }
    for (i = 0; i < n; i++) {
        struct skim_ch *c = 0;
        if (dg_nnx->covers(K.nn, hz[i])) continue;
        for (k = 0; k < K.nmax; k++) if (K.ch[k].used && K.ch[k].hz - hz[i] < SKIM_NEAR && hz[i] - K.ch[k].hz < SKIM_NEAR) { c = &K.ch[k]; break; }
        if (c) { c->lost = 0; continue; }
        for (k = 0; k < K.nmax; k++) if (!K.ch[k].used) { c = &K.ch[k]; break; }
        if (!c) continue;                                              /* (all channels busy: the CPU cap) */
        {
            digi_cw_cfg_t cc;
            uint8_t *blk = K.mem + (uint32_t)(c - K.ch) * SKIM_BLOCK;
            memset(&cc, 0, sizeof cc);
            cc.f_fixed = hz[i]; cc.max_signals = 1; cc.flags = DIGI_CW_NO_WIDE; cc.on_result = digi_queue_put; cc.user = K.q;
            c->cw = (digi_cw_t *)blk;
            if (digi_cw_init(c->cw, &cc, blk + DIGI_MEM_CW_T_BYTES, DIGI_CW_ARENA_BYTES)) continue;
            c->used = 1; c->lost = 0; c->hz = hz[i]; K.opened++;
        }
    }
    for (k = 0; k < K.nmax; k++) if (K.ch[k].used && K.ch[k].lost >= SKIM_LOST) ch_close(&K.ch[k]);
}

void dg_skim_feed(const int16_t *x, uint32_t n)
{
    uint32_t k;
    for (k = 0; k < K.nmax; k++) if (K.ch[k].used) digi_cw_feed(K.ch[k].cw, x, n);
}

int dg_skim_step(uint32_t budget)       /* DIGI_BUSY while a channel has blocks waiting */
{
    uint32_t k;
    int busy = 0;
    for (k = 0; k < K.nmax; k++) if (K.ch[k].used && digi_cw_step(K.ch[k].cw, budget) == DIGI_BUSY) busy = 1;
    return busy ? DIGI_BUSY : DIGI_IDLE;
}

int dg_skim_info(uint32_t *open, uint32_t *opened, uint32_t *closed)
{
    uint32_t k, n = 0;
    for (k = 0; k < K.nmax; k++) n += K.ch[k].used;
    if (open) *open = n;
    if (opened) *opened = K.opened;
    if (closed) *closed = K.closed;
    return (int)K.nmax;
}
