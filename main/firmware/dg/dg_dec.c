/* open705 product firmware - the continuous decoders (dg_dec.h, dec_*.c) in the dg glue: which modes they are, their memory in
 * the decoder arena, the audio / IQ feed from dg.c's pump, their lines into the digi_queue (-> dg.c put_line -> the line ring and
 * the =DIGI log). GPL-3. Main loop only. CPU: dg_dec_us / dg_dec_samples (us spent in the decoders per audio sample fed;
 * `digi stat` prints the percentage, the emulator suite reads the two words). */
#include <stdint.h>
#include <string.h>
#include "dg.h"
#include "dg_priv.h"
#include "dg_dec.h"
#include "api.h"

/* 20261219: the digi_x.h stream decoders (SELCAL, ALE) on the same feed: the instance behind a small header with its mode */
#include "digi_x.h"
struct xwrap { const digi_xmode_t *xm; uint32_t rsv; uint64_t st[]; };
static digi_queue_t *cur_q;
static uint32_t x_bytes(const char *name, int sub) { const digi_xmode_t *m = digi_x_find(name); return m && sub >= 0 && sub < m->nsub ? (uint32_t)sizeof(struct xwrap) + m->state_bytes : 0u; }
static void x_line(void *user, const digi_result_t *r);
static int x_init(const char *name, void *mem, uint32_t bytes, int sub)
{
    struct xwrap *w = mem; digi_x_cfg_t c;
    memset(&c, 0, sizeof c);
    w->xm = digi_x_find(name);
    if (!w->xm || bytes < sizeof *w + w->xm->state_bytes) return -1;
    c.on_result = x_line; c.sub = sub; c.iq_rate = 12000u;
    return w->xm->init(w->st, &c);
}
static void x_audio(void *st, const int16_t *x, uint32_t n)
{
    struct xwrap *w = st;
    if (w->xm->feed_audio) w->xm->feed_audio(w->st, x, n);
    while (w->xm->step(w->st, 4000u) == DIGI_BUSY) { }           /* (as the other continuous decoders: the work is done in the feed) */
}
static uint32_t selcal_bytes(int sub) { return x_bytes("selcal", sub); }
static int selcal_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io) { (void)io; return x_init("selcal", mem, bytes, sub); }
static uint32_t ale_bytes(int sub) { return x_bytes("ale", sub); }
static int ale_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io) { (void)io; return x_init("ale", mem, bytes, sub); }

struct dec_desc {
    uint8_t mode;
    uint32_t (*bytes)(int sub);
    int  (*init)(void *mem, uint32_t bytes, int sub, const struct dec_io *io);
    void (*audio)(void *st, const int16_t *x, uint32_t n);
    void (*iq)(void *st, const int32_t *iq, uint32_t npairs);     /* (0: audio only) */
};
static const struct dec_desc DECS[] = {
    { DG_OLIVIA,    olivia_bytes, olivia_init, olivia_audio, 0 },
    { DG_CONTESTIA, olivia_bytes, olivia_init, olivia_audio, 0 },  /* (sub | 0x10) */
    { DG_MFSK,      mfsk_bytes,   mfsk_init,   mfsk_audio, 0 },
    { DG_DSC,       dsc_bytes,    dsc_init,    dsc_audio, dsc_iq },
    { DG_POCSAG,    pocsag_bytes, pocsag_init, pocsag_audio, pocsag_iq },
    { DG_AX25,      ax25_bytes,   ax25_init,   ax25_audio, ax25_iq },
    { DG_SELCAL,    selcal_bytes, selcal_init, x_audio, 0 },     /* (20261219: digi_x.h) */
    { DG_ALE,       ale_bytes,    ale_init,    x_audio, 0 },
};
static const struct dec_desc *cur;
static void *cur_st;
uint32_t dg_dec_us, dg_dec_samples, dg_dec_lines, dg_dec_call_us_max;

static const struct dec_desc *find(int mode)
{
    for (unsigned i = 0; i < sizeof DECS / sizeof DECS[0]; i++) if (DECS[i].mode == mode) return &DECS[i];
    return 0;
}
static int lib_sub(int mode, int sub) { return mode == DG_CONTESTIA ? (sub & 7) | 0x10 : sub; }
int dg_dec_is(int mode) { return find(mode) != 0; }
int dg_dec_sub_ok(int mode, int sub)
{
    const struct dec_desc *d = find(mode);
    if (!d || sub < 0 || (mode == DG_CONTESTIA && sub > 7)) return 0;
    return d->bytes(lib_sub(mode, sub)) != 0;
}

static void emit(void *user, const char *text, float freq, float snr, int quality, int aux)
{
    digi_result_t r;
    (void)user;
    memset(&r, 0, sizeof r);
    r.mode = 0xFF; r.quality = (int16_t)quality; r.aux = aux; r.snr_db = snr; r.freq_hz = freq;
    for (unsigned i = 0; i < sizeof r.text - 1u && text[i]; i++) r.text[i] = text[i];
    if (cur_q) digi_queue_put(cur_q, &r);
    dg_dec_lines++;
}

static void x_line(void *user, const digi_result_t *r)            /* a digi_x line into the queue, as emit() */
{
    digi_result_t c = *r;
    (void)user;
    c.mode = 0xFF;
    if (cur_q) digi_queue_put(cur_q, &c);
    dg_dec_lines++;
}

int dg_dec_init(int mode, int sub, void *arena, uint32_t bytes, digi_queue_t *q)
{
    const struct dec_desc *d = find(mode);
    struct dec_io io = { emit, 0 };
    void *a = (void *)(((uintptr_t)arena + 7u) & ~(uintptr_t)7u);
    uint32_t need;
    int rc;
    cur = 0; cur_st = 0; cur_q = q;
    if (!d) return -1;
    need = d->bytes(lib_sub(mode, sub));
    if (!need) return -1;
    if (need + 8u > bytes) return DIGI_ERR_ARENA;
    rc = d->init(a, need, lib_sub(mode, sub), &io);
    if (rc) return rc;
    cur = d; cur_st = a;
    log_printf("digi: %s sub %d: %u K of the arena", dg_mode_name(mode), sub, need / 1024u);
    return 0;
}
void dg_dec_stop(void) { cur = 0; cur_st = 0; cur_q = 0; }

void dg_dec_audio(const int16_t *pcm, uint32_t n)
{
    uint32_t t0;
    if (!cur || !cur->audio || !n) return;
    t0 = api_time_us();
    cur->audio(cur_st, pcm, n);
    t0 = api_time_us() - t0;
    dg_dec_us += t0;
    if (t0 > dg_dec_call_us_max) dg_dec_call_us_max = t0;
    dg_dec_samples += n;
}
void dg_dec_iq(const int32_t *iq, uint32_t npairs)
{
    uint32_t t0;
    if (!cur || !cur->iq || !npairs) return;
    t0 = api_time_us();
    cur->iq(cur_st, iq, npairs);
    t0 = api_time_us() - t0;
    dg_dec_us += t0;
    if (t0 > dg_dec_call_us_max) dg_dec_call_us_max = t0;
}
/* the standard dials of the dg_dec.c modes: DSC (ITU-R M.493 / RR Appendix 15 distress and safety calling frequencies): MF / HF
 * the USB dial 1.7 kHz below 2187.5 / 4207.5 / 6312 / 8414.5 / 12577 / 16804.5 kHz, VHF channel 70 = 156.525 MHz (FM). k: the
 * index, 0 = none past the end */
static const uint32_t dial_dsc[7] = { 2185800u, 4205800u, 6310300u, 8412800u, 12575300u, 16802800u, 156525000u };
uint32_t dg_dec_dial(int mode, int sub, int k)
{
    if (mode == DG_DSC) {
        if (sub == 1) return k == 0 ? dial_dsc[6] : 0u;
        return k >= 0 && k < 6 ? dial_dsc[k] : 0u;
    }
    if (mode == DG_AX25) {                                   /* APRS IARU region 1 144.800, the ISS / satellite APRS 145.825 MHz */
        static const uint32_t d[2] = { 144800000u, 145825000u };
        return k >= 0 && k < 2 ? d[k] : 0u;
    }
    if (mode == DG_SELCAL) {                                 /* 20261219: North Atlantic HF (NAT families, USB, the channel = the dial) */
        static const uint32_t d[6] = { 2899000u, 5598000u, 8879000u, 8891000u, 11279000u, 13306000u };
        return k >= 0 && k < 6 ? d[k] : 0u;
    }
    if (mode == DG_ALE) {                                    /* 20261219: the amateur ALE channels (HFLink, USB): 80 m .. 10 m */
        static const uint32_t d[8] = { 3596000u, 7102000u, 10145000u, 14109000u, 18106000u, 21096000u, 24926000u, 28146000u };
        return k >= 0 && k < 8 ? d[k] : 0u;
    }
    return 0;
}
/* CPU in 0.1 % of one core: decoder time / audio time */
uint32_t dg_dec_cpu_permille(void)
{
    uint64_t audio_us = (uint64_t)dg_dec_samples * 125u;  /* 8 kS/s */
    return audio_us ? (uint32_t)((uint64_t)dg_dec_us * 1000u / audio_us) : 0u;
}
