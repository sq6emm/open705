/* open705 probe: audio_capture - record what the IF-DSP sends to the main CPU over the SSIF link.
 *
 *   go 0x20100000 <mode> <seconds limit> <options> <capture ms>
 *     mode 0  (default) look only: are BCLK / FRM there, at what rate, does DCX_REC move. No peripheral
 *             is enabled, three pins get their input buffer switched on for 100 ms.
 *     mode 1  capture DCX_REC (SSIF0): receive audio L, second stream R
 *     mode 2  capture DCX_LAN (SSIF3)      mode 3  capture DCX_FMT (SSIF5)
 *     capture ms: 100..12000, default 2000
 *   result: statistics on the console and in the log; a 48 kHz 16-bit stereo WAV file image in RAM at
 *   0x20200000 (length printed; fetch it from the PC: tools/gdbtool/svc705.py get 0x20200000 <len> file.wav;
 *   tools/svcfile.py put file.wav /SVC/REC.WAV stores a copy on the SD card).
 *
 * Needs the DSP / FPGA running. If they are not (no word clock), modes 1-3 offer to run the boot of
 * main/probes/dsp_boot first (typed confirmations PWRS and DSP, see audio_common/boot.h) and switch the
 * rails off again at the end; options bit 4 = never boot (fail instead); with options bit 0 (no
 * watchdog) the boot is refused (bad00002). Mode 0 never switches anything. The time limit (default
 * 60 s) is counted from the last typed word.
 * Touches: STBCR11 (SSIF0/3/5 clock), STBCR8.1 (SCUX clock), SCUX SWRSR/SSIPMD, SSIF0 (+3 or 5),
 * DMAC channel 3 (or 8 / 12) + its DMARS half, pin function of P2_8, P2_9, P2_10 (+ P2_6 or P7_10) -
 * all inputs. Nothing is driven, no rail is switched, nothing is sent to the DSP. */
#include "aud.h"
#include "boot.h"

const char probe_name[] = "audio_capture";
const uint32_t probe_default_seconds = 60;      /* counted from the last typed word when the probe boots the DSPs itself */

static int look(void)
{
    struct aud_clk c;
    int ok = aud_clock_check(&c, 100);
    pr_printf("clocks over %u us: FRM (P2_9) %u edges = %u Hz, BCLK (P2_8) %u edges seen (sampled, not a count), DCX_REC (P2_10) %u edges",
              c.window_us, c.frm_edges, c.frm_hz, c.bclk_edges, c.data_edges);
    pr_printf("PPR2 AND %04x OR %04x; rails (P7_15 PWRS output high): %s", c.ppr2_and, c.ppr2_or, aud_rails_on() ? "yes" : "NO");
    if (!ok) pr_printf("=> no 48 kHz word clock: the IF-DSP / FPGA are not running (run fpga_cfg + dsp_boot first)");
    else pr_printf("=> word clock present: the audio link is alive");
    return ok;
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    int src, ch, q = 0, booted = 0;
    uint32_t ms = a3 ? a3 : 2000u, frames, bytes, left, last = 0, t0, len;
    struct aud_stat st;
    if (a0 && (ms < 100u || ms > 12000u)) { pr_printf("capture time %u ms out of range (100..12000)", ms); return PR_E_ARG; }
    if (a0 > 3) { pr_printf("unknown mode %u (0 look, 1 REC, 2 LAN, 3 FMT)", a0); return PR_E_ARG; }
    if (a0 == 0) { look(); return PR_OK; }
    if (!look()) {
        uint32_t br;
        if (a2 & 0x10u) return PR_E_HW;
        if ((br = aud_boot()) != PR_OK) return br;
        booted = 1;
        if (!look()) { aud_shutdown(); return PR_E_HW; }
    }
    src = a0 == 1 ? AUD_SRC_REC : a0 == 2 ? AUD_SRC_LAN : AUD_SRC_FMT;
    ch = aud_rx_channel(src);
    frames = ms * (AUD_FS / 1000u); bytes = frames * 8u;
    pr_printf("capture %s: SSIF%d, DMAC channel %d, %u frames (%u ms) to %08x", src == 0 ? "DCX_REC" : src == 3 ? "DCX_LAN" : "DCX_FMT",
              src, ch, frames, ms, AUD_RAW(AUD_BUF_BASE));
    aud_dma_rx_arm(src, AUD_RAW(AUD_BUF_BASE), bytes);                     /* enabled by aud_ssif_start() right after the word-select edge */
    if (aud_ssif_start(src, 0)) {
        pr_printf("FRM stopped toggling during start-up: nothing captured");
        aud_dma_stop(ch);
        aud_ssif_stop(src, 0);
        if (booted) aud_shutdown();
        return PR_E_HW;
    }
    t0 = pr_ms();
    for (;;) {
        left = aud_dma_left(ch);
        if (left == 0) break;
        if ((q = pr_poll()) != PR_RUN) break;
        if (pr_ms() - t0 > ms + 1000u) { pr_printf("transfer stalled with %u bytes to go (CHSTAT %08x): clocks lost?", left, aud_dma_stat(ch)); break; }
        if (pr_ms() - last >= 1000u) { last = pr_ms(); pr_printf("  ... %u ms", (bytes - left) / (8u * (AUD_FS / 1000u))); }
    }
    pr_printf("done: CHSTAT %08x, SSISR %08x (overrun %s), %u bytes not transferred", aud_dma_stat(ch), SSISR(src),
              (SSISR(src) & SSISR_ROIRQ) ? "YES" : "no", left);
    aud_dma_stop(ch);
    aud_ssif_stop(src, 0);
    if (booted) aud_shutdown();
    frames = (bytes - left) / 8u;
    if (frames == 0) return PR_E_HW;
    aud_stats((const uint32_t *)AUD_RAW(AUD_BUF_BASE), frames, 0, &st); aud_print_stat("L", &st);
    aud_stats((const uint32_t *)AUD_RAW(AUD_BUF_BASE), frames, 1, &st); aud_print_stat("R", &st);
    len = aud_make_wav(AUD_BUF_BASE, frames);
    pr_sdlog("audio_capture: WAV at %08x len %u (%u frames, 48 kHz, 16 bit, stereo)", AUD_BUF_BASE, len, frames);
    return (left || q) ? PR_E_HW : PR_OK;
}
