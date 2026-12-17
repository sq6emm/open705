/* open705 diagnostic firmware - transmit module: command words to the IF-DSP that the receive-only guard of
 * main/probes/audio_common/dsplink.c (dl_send / dl_allowed) refuses by design: word 00 with bit 23 (transmit) / bit 4
 * (modulation), word 22 with a transmit mode code, ... The link itself (RSPI3 set-up, HSK0, reply polling) is the
 * probe library's, unchanged (dl_init / dl_hsk0 / dl_poll); only the 4-byte shift is repeated here because the
 * library keeps it static. Called by m_tx.c only, which is armed-only (tx-arm). A file of its own: the register
 * macros collide with those of main/probes/dsp_common/dspfpga.h. */
#include "dsplink.h"
#include "m_tx.h"

#define RSPI3      0xE800E000u
#define SPCR       REG8(RSPI3 + 0x00)
#define SPDR8      REG8(RSPI3 + 0x04)
#define SPBFCR     REG8(RSPI3 + 0x20)
#define SPBFDR     REG16(RSPI3 + 0x22)
#define US(n)      ((n) * 384u)
static void gap(uint32_t us) { uint32_t t0 = pr_cycles(); while (pr_cycles() - t0 < US(us)) { } }

static int xfer(uint32_t tx)                                /* as dsplink.c xfer(): four bytes out, four in (dropped) */
{
    uint32_t t0;
    SPCR = 0x48;
    SPDR8 = (uint8_t)(tx >> 24); SPDR8 = (uint8_t)(tx >> 16); SPDR8 = (uint8_t)(tx >> 8); SPDR8 = (uint8_t)tx;
    t0 = pr_cycles();
    while ((SPBFDR & 0x3Fu) < 4u)
        if (pr_cycles() - t0 > US(2000)) { SPCR = 0x08; SPBFCR = 0xF2; SPBFCR = 0x32; return DL_E_SHIFT; }
    for (int i = 0; i < 4; i++) (void)SPDR8;
    SPCR = 0x08;
    return DL_OK;
}

uint32_t mtx_w00;                                           /* 08M: the last word 00 TAKEN by the link */
uint32_t mtx_w00_want;                                      /* 08S: the last word 00 m_tx / m_txmod WANTED sent (the refresh sends this) */
uint32_t mtx_resent;                                        /* 08M: words sent again (HSK0 rose right under them) */
struct mtx_w00_ev mtx_w00_log[MTX_W00_LOG]; uint32_t mtx_w00_n; /* 08S: every word-00 attempt (ms, word, result), a ring */
/* 08S: a waiting reply is read first - ALL of it: our program's scope frame is 61 words + pads with a short HSK0 gap between
 * words (m_ifdsp scope_frame waits 500 us per word). 08R read 16 and then waited 2 ms for HSK0 low: with RADIO's panorama
 * still on during a take-over the key words came back DL_E_BUSY, unseen, and the refresh kept the receive word 00400902 */
static void drain_all(void)
{
    uint32_t v;
    for (int i = 0; i < 128; i++) {
        if (!dl_hsk0()) {
            uint32_t t0 = pr_cycles();
            while (!dl_hsk0()) if (pr_cycles() - t0 > US(500)) return;     /* nothing more within a word's time: the block is over */
        }
        if (dl_poll(&v) != DL_OK) return;
    }
}
extern int mtx_state;
int mtx_unkeying;                                           /* 08S: stop() is un-keying (its 00800902 / 00400902 may go out) */
int mtx_dsp_word(uint32_t w)
{
    int r = DL_OK;
    /* 08S: while keyed, a word 00 without bit 23 (an un-key / receive word, e.g. 00400902) goes out ONLY from stop()'s un-key:
     * anything else is blocked and logged (r = DL_E_REFUSED) - the key holds until the transmission is ended on purpose */
    if (!(w >> 24) && mtx_state == 2 && !mtx_unkeying && !(w & 0x00800000u)) { r = DL_E_REFUSED; goto out; }
    if (!(w >> 24)) mtx_w00_want = w;
    for (int k = 0; k < 2; k++) {
        uint32_t t0 = pr_cycles();
        drain_all();
        while (dl_hsk0())                                   /* stock never writes while the DSP holds a reply */
            if (pr_cycles() - t0 > US(2000)) { r = k ? DL_OK : DL_E_BUSY; goto out; }
        gap(5);
        if (xfer(w) != DL_OK) { r = DL_E_SHIFT; goto out; }
        gap(30);                                            /* stock: 0x3C0 timer counts before the next word */
        if (!(w >> 24)) mtx_w00 = w;
        if (k || !dl_hsk0()) break;                         /* 08M, as m_ifdsp put(): HSK0 high at once = a frame started under */
        mtx_resent++;                                       /* the word (programs before 23C lost it): read, send it once more */
    }
out:
    if (!(w >> 24)) {
        struct mtx_w00_ev *e = &mtx_w00_log[mtx_w00_n++ % MTX_W00_LOG];
        e->t = pr_ms(); e->w = w; e->r = (int8_t)r;
    }
    return r;
}
