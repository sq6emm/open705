/* open705 probe: rx_tune - the IF-DSP side of "receive on a frequency": the stock word sequence that
 * takes the IF-DSP from "just booted" to "receiving, AF gate open", for a frequency given on the
 * command line, then a live report of what the DSP answers and of the level on DCX_REC.
 *
 *   go 0x20100000 <mode> <seconds limit> <options> <frequency Hz>
 *     mode 0  (default) dry run: prints the words for USB on that frequency, sends nothing
 *     mode 1  USB    2  LSB    3  CW (filter word unverified)    4  AM (filter word unverified)
 *     frequency: 30000 .. 24999999 (the direct-sampling range; default 7074000)
 *     options bit 0 (no watchdog): the boot is refused; bit 4: do not offer to boot the FPGA / DSPs (see audio_capture); bits 8..15: AF volume 1..0x40 (default 0x10; stock default is 0x33 of 0xFF)
 *   keys while it runs:  u / d  +-1 kHz   U / D  +-100 Hz   + / -  volume   m  mute   q  end
 *
 * WHAT THIS PROBE DOES NOT DO (docs/RX_CONTROL.md section 5): it sends nothing to the RF unit, the PA
 * unit or the sub-CPU. With their shift registers in reset no band-pass filter is selected and the
 * antenna is not connected to the ADC, so no station will be heard: expect the noise of the ADC
 * chain, changing with the volume and mute keys. That is the purpose: it proves (or refutes) the
 * word set, the reply classes and the audio gate before anything on the RF side is switched.
 *
 * Needs the FPGA configured and the IF-DSP started (see docs/PROBES.md for how the audio probes get
 * that). Sends only words that pass the receive-only guard in dsplink.c: the transmit bit of word 00
 * cannot be set by this probe. Touches: RSPI3 + P3_0..P3_3, input buffer of P7_6, and what
 * audio_capture touches for SSIF0. On exit: AF gate closed, volume 0, RSPI3 and SSIF0 off. */
#include "aud.h"
#include "dsplink.h"
#include "boot.h"

const char probe_name[] = "rx_tune";
const uint32_t probe_default_seconds = 120;

#define BLOCK_MS 100u

static void level_report(uint32_t hz, uint32_t af, int muted)
{
    struct aud_stat l, r; uint32_t w = 0, cls[16], seen = 0, t0, bytes = BLOCK_MS * 48u * 8u;
    int n = 0;
    pr_memset(cls, 0, sizeof cls);
    for (int i = 0; i < 8; i++) {                                          /* a few status words (stock polls continuously) */
        if (dl_poll(&w) != DL_OK) break;
        cls[w >> 28] = w; seen |= 1u << (w >> 28); n++;
    }
    aud_dma_rx_start(AUD_SRC_REC, AUD_RAW(AUD_BUF_BASE), bytes);
    t0 = pr_ms();
    while (aud_dma_left(AUD_CH_RX0) && pr_ms() - t0 < BLOCK_MS + 200u) pr_wdt_feed();
    bytes -= aud_dma_left(AUD_CH_RX0);
    aud_dma_stop(AUD_CH_RX0);
    aud_stats((const uint32_t *)AUD_RAW(AUD_BUF_BASE), bytes / 8u, 0, &l);
    aud_stats((const uint32_t *)AUD_RAW(AUD_BUF_BASE), bytes / 8u, 1, &r);
    pr_printf("%u Hz vol %u%s | DCX_REC L rms %u peak %d..%d ~%u Hz, R rms %u | DSP: %d replies, class0 %08x class1 %08x class2 %08x class8 %08x (mask %04x)",
              hz, af, muted ? " MUTED" : "", l.rms, l.min, l.max, l.est_hz, r.rms, n, cls[0], cls[1], cls[2], cls[8], seen);
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    struct aud_clk c;
    uint32_t hz = a3 ? a3 : 7074000u, af = (a2 >> 8) & 0xFFu, id = 0, last = 0, r = PR_OK;
    int k, muted = 0, booted = 0;
    if (!af) af = RX_AF_DEFAULT;
    if (a0 > 4 || hz < RX_F_MIN || hz > RX_F_MAX || af > RX_AF_MAX) {
        pr_printf("refused: mode 0..4, frequency %u..%u Hz, volume 1..%u (got mode %u, %u Hz, volume %u)", RX_F_MIN, RX_F_MAX, RX_AF_MAX, a0, hz, af);
        return PR_E_ARG;
    }
    if (a0 == 0) { rx_start(RX_USB, hz, af, 1); pr_printf("dry run: nothing sent"); return PR_OK; }
    if (!aud_clock_check(&c, 100)) {
        pr_printf("no 48 kHz word clock (FRM %u Hz): FPGA / IF-DSP not running - nothing sent", c.frm_hz);
        uint32_t br;
        if (a2 & 0x10u) return PR_E_HW;
        if ((br = aud_boot()) != PR_OK) return br;
        booted = 1;
        if (!aud_clock_check(&c, 100)) { pr_printf("still no word clock after the boot"); aud_shutdown(); return PR_E_HW; }
    }
    dl_init();
    if (dl_identity(0, 0, &id) != DL_OK) {
        pr_printf("the IF-DSP does not answer the identity request (HSK0=%d): nothing else sent", dl_hsk0());
        dl_off();
        if (booted) aud_shutdown();
        return PR_E_HW;
    }
    pr_printf("IF-DSP identity word %08x (DSP program %c.%c%c)", id, (int)((id >> 16) & 0xFF), (int)((id >> 8) & 0xFF), (int)(id & 0xFF));
    if (aud_ssif_start(AUD_SRC_REC, 0)) { pr_printf("FRM stopped during start-up"); r = PR_E_HW; }
    if (r == PR_OK && rx_start((int)a0, hz, af, 0) != DL_OK) r = PR_E_HW;
    while (r == PR_OK && pr_poll() == PR_RUN) {
        while ((k = pr_getc()) >= 0) {
            uint32_t nf = hz, nv = af;
            if (k == 'u') nf += 1000u; else if (k == 'd') nf -= 1000u; else if (k == 'U') nf += 100u; else if (k == 'D') nf -= 100u;
            else if (k == '+') nv += 4u; else if (k == '-') nv = nv > 4u ? nv - 4u : 1u;
            else if (k == 'm') { muted = !muted; if (muted) rx_mute(); else rx_unmute(af); }
            if (nf != hz && rx_retune(nf) == DL_OK) hz = nf;
            if (nv != af && !muted && rx_volume(nv) == DL_OK) af = nv;
        }
        if (pr_ms() - last >= 1000u) { last = pr_ms(); level_report(hz, af, muted); }
    }
    if (rx_mute() != DL_OK) pr_printf("mute words not accepted on exit");
    pr_printf("link: %u words sent, %u refused by the guard", dl_sent, dl_refused);
    aud_dma_stop(AUD_CH_RX0);
    aud_ssif_stop(AUD_SRC_REC, 0);
    dl_off();
    if (booted) aud_shutdown();
    return (r != PR_OK || dl_refused) ? PR_E_HW : PR_OK;
}
