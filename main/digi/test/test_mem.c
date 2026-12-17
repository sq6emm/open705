/* test_mem.c - the one-region memory scheme (include/digi_mem.h): totals from the macros, slot hand-out, exclusion of a
 * second period decoder, real decoder inits inside the slots. */
#include "th.h"
#include "digi_mem.h"

/* the totals are preprocessor arithmetic: usable in #if */
#if DIGI_ARENA_MAX_BYTES < DIGI_JT4_ARENA_REC || DIGI_ARENA_MAX_BYTES < DIGI_FT8_ARENA_REC
#error "DIGI_ARENA_MAX_BYTES is not the maximum"
#endif
#if DIGI_MEM_TOTAL_BYTES != DIGI_MEM_FIXED_BYTES + DIGI_STREAM_MAX_BYTES + DIGI_ARENA_MAX_BYTES
#error "DIGI_MEM_TOTAL_BYTES formula"
#endif

#define RESERVED (2u * 1024u * 1024u)       /* what MEMORY_PLAN.md asks the firmware to reserve: 0x20700000-0x208FFFFF */

static const digi_mode_t PERIOD[] = { DIGI_FT8, DIGI_FT4, DIGI_WSPR, DIGI_JT4, DIGI_PI4, DIGI_Q65 };
static const digi_mode_t STREAM[] = { DIGI_CW, DIGI_DCF77, DIGI_ECZAS };

static void t_sizes(void)
{
    uint32_t mx = 0, mn = 0, sx = 0;
    for (unsigned i = 0; i < 6; i++) { if (digi_mem_need(PERIOD[i], 1) > mx) mx = digi_mem_need(PERIOD[i], 1); if (digi_mem_need(PERIOD[i], 0) > mn) mn = digi_mem_need(PERIOD[i], 0); }
#ifdef DIGI_MEM_Q65_REC_P                    /* Q65: per T/R period; the plan takes the largest, digi_mem_need(.., 0) the least (15 s) */
    static const int per[3] = { 15, 30, 60 };
    for (unsigned i = 0; i < 3; i++) {
        CHECK(DIGI_ARENA_MAX_BYTES >= DIGI_MEM_Q65_REC_P(per[i]), "Q65 %d s recommended arena %u exceeds the maximum", per[i], DIGI_MEM_Q65_REC_P(per[i]));
        if (DIGI_MEM_Q65_MIN_P(per[i]) > mn) mn = DIGI_MEM_Q65_MIN_P(per[i]);
    }
    CHECK(digi_mem_need(DIGI_Q65, 0) == DIGI_MEM_Q65_MIN_P(15) && digi_mem_need(DIGI_Q65, 1) >= DIGI_MEM_Q65_REC_P(30), "q65 needs");
#endif
    for (unsigned i = 0; i < 3; i++) if (digi_mem_need(STREAM[i], 1) > sx) sx = digi_mem_need(STREAM[i], 1);
    CHECK(DIGI_ARENA_MAX_BYTES == ((mx + 7u) & ~7u), "DIGI_ARENA_MAX_BYTES %u, maximum over the modes %u", DIGI_ARENA_MAX_BYTES, mx);
    CHECK(DIGI_ARENA_MAX_MIN_BYTES == ((mn + 7u) & ~7u), "DIGI_ARENA_MAX_MIN_BYTES %u vs %u", DIGI_ARENA_MAX_MIN_BYTES, mn);
    CHECK(DIGI_STREAM_MAX_BYTES == ((sx + 7u) & ~7u), "DIGI_STREAM_MAX_BYTES %u vs %u", DIGI_STREAM_MAX_BYTES, sx);
    CHECK(sizeof(digi_mem_fixed_t) <= DIGI_MEM_FIXED_BYTES, "fixed block %zu > %u", sizeof(digi_mem_fixed_t), DIGI_MEM_FIXED_BYTES);
    CHECK(sizeof(digi_cw_t) <= DIGI_MEM_CW_T_BYTES, "digi_cw_t %zu > %u", sizeof(digi_cw_t), DIGI_MEM_CW_T_BYTES);
    CHECK(digi_mem_need(DIGI_CW, 0) == DIGI_MEM_CW_BYTES && digi_mem_need(DIGI_DCF77, 0) == DIGI_DCF77_BYTES && digi_mem_need(DIGI_ECZAS, 1) == DIGI_ECZAS_BYTES, "stream needs");
    CHECK(digi_mem_need(DIGI_FT8, 0) == DIGI_FT8_ARENA_MIN && digi_mem_need(DIGI_FT8, 1) == DIGI_FT8_ARENA_REC, "ft8 needs");
    CHECK(digi_mem_need(DIGI_NMODES, 0) == 0 && digi_mem_need((digi_mode_t)77, 1) == 0, "unknown mode needs nothing");
    CHECK(digi_mem_is_period(DIGI_FT4) && digi_mem_is_period(DIGI_Q65) && !digi_mem_is_period(DIGI_CW) && !digi_mem_is_period(DIGI_DCF77), "classes");
    printf("  sizes: fixed %zu (budget %u), stream slot %u (cw %u dcf77 %u eczas %u), largest arena %u (largest minimum %u)\n", sizeof(digi_mem_fixed_t),
           DIGI_MEM_FIXED_BYTES, DIGI_STREAM_MAX_BYTES, DIGI_MEM_CW_BYTES, DIGI_DCF77_BYTES, DIGI_ECZAS_BYTES, DIGI_ARENA_MAX_BYTES, DIGI_ARENA_MAX_MIN_BYTES);
    printf("  sizes: fe %zu iq16 %zu wf %zu queue %zu pdec %zu cw_t %zu\n", sizeof(digi_fe_t), sizeof(digi_iq16_t), sizeof(digi_wf_t), sizeof(digi_queue_t), sizeof(digi_pdec_t), sizeof(digi_cw_t));
    printf("  TOTAL %u bytes = %.1f KiB with the stream slot, %u = %.1f KiB without; reserved in the plan: %u\n", DIGI_MEM_TOTAL_BYTES, DIGI_MEM_TOTAL_BYTES / 1024.0,
           DIGI_MEM_TOTAL_NOSTREAM_BYTES, DIGI_MEM_TOTAL_NOSTREAM_BYTES / 1024.0, RESERVED);
    CHECK(DIGI_MEM_TOTAL_BYTES <= RESERVED, "the total %u no longer fits the 2 MiB of MEMORY_PLAN.md: refresh the plan", DIGI_MEM_TOTAL_BYTES);
}

static void t_slots(void)
{
    static uint64_t store[RESERVED / 8 + 1];
    uint8_t *reg = (uint8_t *)store;
    digi_mem_t m; uint32_t n = 0, n2 = 0;
    CHECK(digi_mem_init(0, reg, RESERVED, 0) == DIGI_ERR_ARG && digi_mem_init(&m, 0, RESERVED, 0) == DIGI_ERR_ARG, "null arguments");
    CHECK(digi_mem_init(&m, reg + 4, RESERVED, 0) == DIGI_ERR_ARENA, "misaligned region");
    CHECK(digi_mem_init(&m, reg, RESERVED, 12) == DIGI_ERR_ARENA, "misaligned stream size");
    CHECK(digi_mem_init(&m, reg, DIGI_MEM_FIXED_BYTES + 100, 0) == DIGI_ERR_ARENA, "too small");
    CHECK(digi_mem_init(&m, reg, DIGI_MEM_FIXED_BYTES + DIGI_STREAM_MAX_BYTES, DIGI_STREAM_MAX_BYTES) == DIGI_ERR_ARENA, "no room for the large slot");

    CHECK(digi_mem_init(&m, reg, DIGI_MEM_TOTAL_BYTES, DIGI_STREAM_MAX_BYTES) == 0, "init with the exact total");
    CHECK((uint8_t *)digi_mem_fixed(&m) == reg && m.stream == reg + DIGI_MEM_FIXED_BYTES && m.arena == m.stream + DIGI_STREAM_MAX_BYTES, "layout");
    CHECK(m.arena + m.arena_bytes == reg + DIGI_MEM_TOTAL_BYTES && m.arena_bytes == DIGI_ARENA_MAX_BYTES, "large slot = the largest arena (%u)", m.arena_bytes);
    CHECK(!((uintptr_t)m.stream & 7) && !((uintptr_t)m.arena & 7), "alignment");

    uint8_t *a = digi_mem_acquire(&m, DIGI_FT8, &n);
    CHECK(a == m.arena && n == m.arena_bytes && n >= DIGI_FT8_ARENA_REC, "FT8 gets the large slot (%u bytes)", n);
    CHECK(digi_mem_active(&m, DIGI_FT8) && !digi_mem_active(&m, DIGI_JT4), "active");
    CHECK(digi_mem_acquire(&m, DIGI_JT4, &n2) == 0 && n2 == 0 && m.refused == 1, "a second period decoder is refused");
    CHECK(digi_mem_acquire(&m, DIGI_FT8, 0) == 0 && m.refused == 2, "the same mode twice is refused");
    uint8_t *c = digi_mem_acquire(&m, DIGI_CW, &n);
    CHECK(c == m.stream && n == DIGI_STREAM_MAX_BYTES, "CW beside FT8 in the stream slot");
    CHECK(digi_mem_acquire(&m, DIGI_DCF77, 0) == 0 && m.refused == 3, "a second stream decoder is refused while both slots are taken");
    CHECK(digi_mem_release(&m, DIGI_JT4) == DIGI_ERR_ARG, "release of an inactive mode");
    CHECK(digi_mem_release(&m, DIGI_FT8) == 0 && !digi_mem_active(&m, DIGI_FT8), "release FT8");
    CHECK(digi_mem_acquire(&m, DIGI_JT4, &n) == m.arena && n >= DIGI_JT4_ARENA_REC, "JT4 after FT8 was released");
    CHECK(digi_mem_release(&m, DIGI_CW) == 0 && digi_mem_acquire(&m, DIGI_DCF77, &n) == m.stream, "DCF77 after CW was released");
    CHECK(digi_mem_release(&m, DIGI_JT4) == 0 && digi_mem_release(&m, DIGI_DCF77) == 0, "all released");
    /* with the large slot free a second stream decoder may use it (CW + DCF77, no period decoder) */
    CHECK(digi_mem_acquire(&m, DIGI_ECZAS, 0) == m.stream && digi_mem_acquire(&m, DIGI_CW, &n) == m.arena, "two stream decoders: small + large slot");
    CHECK(digi_mem_acquire(&m, DIGI_FT4, 0) == 0, "then no period decoder");
    CHECK(digi_mem_acquire(&m, DIGI_NMODES, 0) == 0 && digi_mem_acquire(&m, (digi_mode_t)200, 0) == 0, "unknown modes are refused");

    /* no stream slot: everything shares the large slot */
    CHECK(digi_mem_init(&m, reg, DIGI_MEM_TOTAL_NOSTREAM_BYTES, 0) == 0 && m.stream_bytes == 0 && m.arena_bytes == DIGI_ARENA_MAX_BYTES, "init without a stream slot");
    CHECK(digi_mem_acquire(&m, DIGI_CW, &n) == m.arena && digi_mem_acquire(&m, DIGI_FT8, 0) == 0, "CW takes the large slot, FT8 is refused");
    CHECK(digi_mem_release(&m, DIGI_CW) == 0 && digi_mem_acquire(&m, DIGI_FT8, 0) == m.arena, "FT8 after CW");
    /* a region too small for a mode: refused, smaller modes still run */
    CHECK(digi_mem_init(&m, reg, DIGI_MEM_FIXED_BYTES + DIGI_WSPR_ARENA_MIN, 0) == 0, "small region");
    CHECK(digi_mem_acquire(&m, DIGI_JT4, 0) == 0 && digi_mem_acquire(&m, DIGI_WSPR, &n) == m.arena && n == DIGI_WSPR_ARENA_MIN, "JT4 does not fit, WSPR does");
}

/* the slots really hold the decoders: every init succeeds inside the 2 MiB of the plan, one FT8 period decodes there,
 * CW runs beside it, nothing writes outside the region */
static void t_real(void)
{
    static uint64_t store[RESERVED / 8 + 16];
    uint8_t *reg = (uint8_t *)(store + 8);
    for (unsigned i = 0; i < 8; i++) store[i] = store[RESERVED / 8 + 8 + i] = 0x5AA55AA5C33CC33Cull;       /* guards */
    digi_mem_t m; uint32_t n;
    CHECK(digi_mem_init(&m, reg, RESERVED, DIGI_STREAM_MAX_BYTES) == 0, "init 2 MiB");
    digi_mem_fixed_t *fx = digi_mem_fixed(&m);
    th_results_t res; res.n = 0;
    digi_pcfg_t pc = { .on_result = th_collect, .user = &res };
    static int (*const init[])(digi_pdec_t *, const digi_pcfg_t *, void *, uint32_t) = { digi_ft8_init, digi_ft4_init, digi_wspr_init, digi_jt4_init, digi_pi4_init };
    for (unsigned i = 0; i < 5; i++) {
        void *a = digi_mem_acquire(&m, PERIOD[i], &n);
        int rc = a ? init[i](&fx->pdec, &pc, a, n) : -99;
        CHECK(rc == 0, "mode %d init in the large slot: %d", (int)PERIOD[i], rc);
        CHECK(digi_mem_release(&m, PERIOD[i]) == 0, "release %d", (int)PERIOD[i]);
    }
#ifdef DIGI_MEM_Q65_REC_P
    for (int per = 15; per <= 60; per *= 2) {
        digi_pcfg_t qc = pc; qc.period_s = per;
        void *a = digi_mem_acquire(&m, DIGI_Q65, &n);
        int rc = a ? digi_q65_init(&fx->pdec, &qc, a, n) : -99;
        CHECK(rc == 0 && (per == 60 || fx->pdec.nslots == 2), "Q65 %d s init in the large slot: %d, %d slot(s)", per, rc, fx->pdec.nslots);
        CHECK(digi_mem_release(&m, DIGI_Q65) == 0, "release Q65");
    }
#endif
    /* FT8 + CW side by side, fed from the fixed block's front end (32-bit IQ, centre 0 = dial on the IQ centre) */
    void *a = digi_mem_acquire(&m, DIGI_FT8, &n);
    CHECK(a && digi_ft8_init(&fx->pdec, &pc, a, n) == 0, "ft8 init");
    uint8_t *cb = digi_mem_acquire(&m, DIGI_CW, &n);
    digi_cw_t *cw = (digi_cw_t *)(void *)cb; digi_cw_cfg_t cc; memset(&cc, 0, sizeof cc); cc.on_result = th_collect; cc.user = &res;
    CHECK(cb && digi_cw_init(cw, &cc, cb + DIGI_MEM_CW_T_BYTES, n - DIGI_MEM_CW_T_BYTES) == 0, "cw init in the stream slot");
    digi_queue_init(&fx->queue);
    digi_fe32_cfg_t fc = { 0.0f, 0.0f, 0, DIGI_AGC_AUTO, 0 };
    CHECK(digi_fe_init32(&fx->fe, DIGI_IN_IQ32_12K, &fc) == 0, "front end in the fixed block");
    digi_txmsg_t msg; th_scene_t s; th_rng_t r;
    digi_tx_ft8(&msg, "CQ SP6ABC JO81");
    th_scene_init(&s, 12000, 15.0, 1, 1.0); th_seed(&r, 77);
    th_scene_add(&s, &msg, 1200.0, 0.8, -10.0); th_scene_noise(&s, &r);
    int16_t o[420]; int32_t x[1200];
    for (uint32_t i = 0; i < s.n; i += 600) {
        for (uint32_t j = 0; j < 1200; j++) x[j] = (int32_t)floor((double)s.x[2 * i + j] * 2147483648.0 * 1e-4 + 0.5);    /* noise at -80 dBFS */
        uint32_t no = digi_fe_run32(&fx->fe, x, 600, o);
        digi_pdec_feed(&fx->pdec, o, no); digi_cw_feed(cw, o, no);
        digi_pdec_step(&fx->pdec, 8); while (digi_cw_step(cw, 1) == DIGI_BUSY) { }
    }
    while (digi_pdec_step(&fx->pdec, 1000) == DIGI_BUSY) { }
    int k = th_find(&res, "CQ SP6ABC JO81");
    CHECK(k >= 0, "FT8 decoded inside the region (%d results)", res.n);
    if (k >= 0) CHECK(fabs(res.r[k].freq_hz - 1200.0) < 1.5 && fabs(res.r[k].snr_db + 10.0) < 2.5, "ft8 f %.1f snr %.1f (centre 0: audio = IQ offset)", res.r[k].freq_hz, res.r[k].snr_db);
    int bad = 0;
    for (unsigned i = 0; i < 8; i++) bad += store[i] != 0x5AA55AA5C33CC33Cull || store[RESERVED / 8 + 8 + i] != 0x5AA55AA5C33CC33Cull;
    CHECK(bad == 0, "guard words around the region were overwritten");
    th_scene_free(&s);
}

int main(void)
{
    t_sizes(); t_slots(); t_real();
    return th_summary("test_mem");
}
