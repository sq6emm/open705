/* open705 module m_lftime - e-CzasPL receiver around the taken-over core, see m_lftime_ecz.h.
 * The handling of a detected frame follows the owner's firmware line by line (eczas/Firmware/host/sim.c main loop +
 * confirm(), which mirrors src/hw/main.c handle_candidate; the plausibility gate is firmware/nucleo-h723/src/main.c). */
#include <string.h>
#include "m_lftime_ecz.h"
#include "m_lftime_dcf.h"           /* lft_db10 */

void ecz_rx_init(ecz_rx_t *e)
{
    memset(e, 0, sizeof *e);
    dsp_init(&e->dsp);
    tk_init(&e->tk);
}

int64_t ecz_rx_now(const ecz_rx_t *e) { return ((int64_t)e->dsp.block * DSP_BLOCK + e->nblk) * TICKS_PER_SAMPLE; }

void ecz_rx_samples(ecz_rx_t *e, const int16_t *x, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        e->blk[e->nblk++] = x[i];
        if (e->nblk == DSP_BLOCK) { dsp_block(&e->dsp, e->blk); e->nblk = 0; }
    }
    tk_maintain(&e->tk, ecz_rx_now(e));
}

static uint8_t flags_of(const frame_info_t *f)
{
    return (uint8_t)(f->ls | f->lss << 1 | f->tzc << 2 | (f->sk & 1) << 3 | (f->sk >> 1) << 4);
}

/* a frame that could not be decoded, compared with the frame the SET clock expects at that moment (it can confirm
 * the time, never bring a new one): 0 no, 1 counted */
static int confirm(ecz_rx_t *e, int64_t tick, struct ecz_event *ev)
{
    uint32_t n3p;
    uint8_t bits[FRAME_BITS];
    int32_t tq = 0;
    frame_info_t fe;
    tk_result_t r;
    /* open705: before the first synchronisation ONLY fully decoded frames (Reed-Solomon + CRC) count - the owner's host
     * simulator also lets a not decodable frame confirm a stored candidate (tk_candidate_expected / _confirmed); with
     * that, one miscorrected frame of a station sending wrong check bits was "confirmed" by its neighbours and set a
     * wrong time (emu/diag/test_m_lftime.py host_eczas_bad_crc). The owner's NUCLEO receiver does the same as here. */
    if (!e->tk.synced) return 0;
    if (!e->have_last) return 0;
    if (!tk_expected_n3(&e->tk, tick, &n3p)) return 0;
    frame_build(n3p, e->last_fi.tz, flags_of(&e->last_fi), bits);
    if (frame_confirm(e->dsp.cand.ph + CAND_PRE, bits, &tq) < CONFIRM_MIN_Q10) return 0;
    fe = e->last_fi;
    fe.n3 = n3p;
    r = tk_frame(&e->tk, tick + (int64_t)tq * TICKS_PER_BLOCK / 32768, &fe);
    if (r != TK_ACCEPTED) return 0;
    ev->fi = fe; ev->tk = (uint8_t)r; ev->tick = tick + (int64_t)tq * TICKS_PER_BLOCK / 32768;
    return 1;
}

int ecz_rx_work(ecz_rx_t *e, struct ecz_event *ev)
{
    dsp_cand_t *c = &e->dsp.cand;
    frame_info_t fi;
    frame_status_t st;
    int64_t base;

    if (!e->dsp.cand_ready) return 0;
    memset(ev, 0, sizeof *ev);
    st = frame_decode(c->ph + CAND_PRE, &fi);
    base = (int64_t)(c->start_block - 1) * TICKS_PER_BLOCK;
    e->n_cand++;
    ev->status = (uint8_t)st; ev->corr_q10 = c->corr_q10; ev->fi = fi;
    e->last_corr_q10 = c->corr_q10;
    if (st == FR_OK) {
        e->last_snr_db = fi.snr_db;
        ev->tick = base + (int64_t)fi.timing_q15 * TICKS_PER_BLOCK / 32768;
        /* plausibility before the clock sees it: a weak non-time message "repaired" by the Reed-Solomon decoder can
         * pass the CRC as a wrong time - a date outside 2025..2045, or >= 2 RS fixes at snr <= -3 dB, is ignored */
        if (3UL * fi.n3 < ECZ_N_MIN_S || 3UL * fi.n3 >= ECZ_N_MAX_S || (fi.rs_fixed >= 2 && fi.snr_db <= -3)) {
            e->n_implausible++;
            ev->kind = ECZ_EV_IMPLAUSIBLE;
        } else {
            tk_result_t r = tk_frame(&e->tk, ev->tick, &fi);
            e->n_ok++;
            if (r == TK_ACCEPTED || r == TK_SYNCED || r == TK_STEPPED) { e->last_fi = fi; e->have_last = 1; }
            else if (r == TK_REJECTED) e->n_rejected++;
            ev->kind = ECZ_EV_FRAME; ev->tk = (uint8_t)r;
        }
    } else if (st == FR_UNCORRECTABLE && confirm(e, base, ev)) {
        e->n_conf++;
        ev->kind = ECZ_EV_CONFIRMED;
    } else if (st == FR_NOT_TIME) {
        e->n_not_time++;
        ev->kind = ECZ_EV_NOT_TIME;
    } else {
        e->n_bad++;
        ev->kind = ECZ_EV_BAD;
    }
    e->dsp.cand_ready = 0;
    return 1;
}

/* sigma of the block phase (rad) ~ 1.2533 x mean |error|; C / N0 = 1 / (2 sigma^2 T), T = 2 ms */
int ecz_rx_cn0_db(const ecz_rx_t *e)
{
    uint64_t m = (uint64_t)(e->dsp.lock_err_avg >> 4);
    if (e->dsp.pll_state == PLL_ACQ_FLL) return 0;
    return lft_db10(17315000000ULL, m ? m * m : 1u);
}

/* a tone of peak amplitude A gives a block amplitude of 1024 A (16 products with a Q15 sine, >> 8) */
int ecz_rx_level_db(const ecz_rx_t *e)
{
    uint64_t a = (uint64_t)(e->dsp.amp_avg > 0 ? e->dsp.amp_avg : 0);
    return lft_db10(a * a, (uint64_t)(1024u * 32768u) * (1024u * 32768u));
}
