/* open705 probe: audio_tone - send a test tone to the IF-DSP on the wire the stock firmware uses for
 * its own playback (voice recorder / voice memory monitor): SSIF0 transmit, P2_11 = DCR_PLAY, left
 * slot, 8 kHz samples zero-stuffed to 48 kHz (stock FUN_200ffe2c). The DSP mixes that into the
 * speaker path; the speaker amplifier, the codec and the volume are on the DSP side and cannot be
 * reached from the main CPU (docs/RX_CONTROL.md). Whether the tone is audible therefore depends on
 * the state the DSP is in (AF volume word): see mode 2.
 *
 *   go 0x20100000 <mode> <seconds limit> <options> <level>
 *     mode 0  (default) look only: clocks present? prints what mode 1 would send. Nothing is driven.
 *     mode 1  play: 1 kHz, `level` = peak amplitude in 16-bit units, default 328 (-40 dBFS),
 *             refused above 4096 (-18 dBFS); 2 s with 100 ms fade in / out, then silence, then stop
 *     mode 2  as mode 1, 400 Hz (a second pitch helps to tell the tone from an alert beep)
 *     mode 3  as mode 1, but first the receive word set of main/probes/rx_tune is sent to the IF-DSP (USB,
 *             7.074 MHz, AF gate open, AF volume = options bits 8..15, default 0x10, at most 0x40) and
 *             the gate is closed again afterwards. A freshly booted DSP has its AF gate closed and
 *             volume 0 (stock default block), so this is the mode in which the tone can be heard.
 *   options bit 4: do not offer to boot the FPGA / DSPs when they are not running (see audio_capture);
 *   with options bit 0 (no watchdog) the boot is refused.
 *   The right slot (audio to the transmit modulator) is zero in every frame. Modes 1 and 2 send
 *   nothing on the DSP command link; mode 3 sends only words that pass the receive-only guard of
 *   audio_common/dsplink.c (the transmit bit cannot be set).
 *
 * Touches: what audio_capture touches for SSIF0, plus P2_11 as SSITxD0 output and DMAC channel 4.
 * While it plays it records DCX_REC and reports its level (shows whether playback leaks into the
 * record stream - unknown on the 705). */
#include "aud.h"
#include "dsplink.h"
#include "boot.h"

const char probe_name[] = "audio_tone";
const uint32_t probe_default_seconds = 60;      /* counted from the last typed word when the probe boots the DSPs itself */

#define LEVEL_DEFAULT 328u
#define LEVEL_MAX     4096u
#define PLAY_MS       2000u
#define FADE_MS       100u
#define TAIL_MS       100u
#define TXBUF         AUD_BUF_BASE                    /* raw frames to send */
#define RXBUF         (AUD_BUF_BASE + 0x200000u)      /* raw frames received meanwhile (WAV image at RXBUF) */

/* one period of a sine, 64 steps, amplitude 32767 */
static const int16_t sine64[64] = {
    0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212,
    0, -3212, -6393, -9512, -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609,
    -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212 };

/* 8 kHz samples of a tone, one sample in every 6th 48 kHz frame, the five frames between are zero
 * (exactly what the stock playback pump writes); right slot always zero */
static uint32_t render(uint32_t *buf, uint32_t hz, uint32_t level)
{
    uint32_t n8 = PLAY_MS * 8u, fade = FADE_MS * 8u, frames = (PLAY_MS + TAIL_MS) * 48u, phase = 0, step = (hz << 16) / 8000u * 64u;
    for (uint32_t o = 0; o < frames * 8u; o += 0x8000u) {                  /* in pieces: the watchdog wants a feed every 0.1 s, the data cache is off */
        uint32_t n = frames * 8u - o;
        pr_memset((uint8_t *)buf + o, 0, n > 0x8000u ? 0x8000u : n); pr_wdt_feed();
    }
    for (uint32_t i = 0; i < n8; i++) {
        int32_t s = sine64[(phase >> 16) & 63]; uint32_t env = 256u;
        if (i < fade) env = i * 256u / fade;
        else if (i >= n8 - fade) env = (n8 - 1u - i) * 256u / fade;
        s = (int32_t)(((int64_t)s * (int32_t)level) / 32767);
        s = s * (int32_t)env / 256;
        buf[2u * (i * 6u)] = ((uint32_t)(uint16_t)(int16_t)s) << 16;     /* left slot, 16-bit sample in the top half */
        phase += step;
        if ((i & 0xFFFu) == 0) pr_wdt_feed();
    }
    return frames;
}

uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3)
{
    struct aud_clk c; struct aud_stat st;
    uint32_t level = a3 ? a3 : LEVEL_DEFAULT, hz = a0 == 2 ? 400u : 1000u, frames, t0, left = 0, last = 0, rxleft, nz = 0, af = (a2 >> 8) & 0xFFu, id = 0;
    int ok, q = 0, booted = 0;
    if (!af) af = RX_AF_DEFAULT;
    if (a0 > 3 || af > RX_AF_MAX) { pr_printf("unknown mode %u (0 look, 1 play 1 kHz, 2 play 400 Hz, 3 DSP receive set-up + 1 kHz) or volume %u above %u", a0, af, RX_AF_MAX); return PR_E_ARG; }
    if (level > LEVEL_MAX) { pr_printf("level %u refused: the limit is %u (-18 dBFS)", level, LEVEL_MAX); return PR_E_ARG; }
    ok = aud_clock_check(&c, 100);
    pr_printf("clocks: FRM %u Hz (%u edges in %u us), BCLK edges seen %u; rails %s", c.frm_hz, c.frm_edges, c.window_us, c.bclk_edges, aud_rails_on() ? "on" : "OFF");
    pr_printf("plan: %u Hz, peak %u of 32767, %u ms + %u ms silence, left slot of DCR_PLAY (P2_11), right slot zero", hz, level, PLAY_MS, TAIL_MS);
    if (a0 == 0) { if (!ok) pr_printf("=> no 48 kHz word clock: the IF-DSP / FPGA are not running"); return PR_OK; }
    if (!ok) {
        pr_printf("=> no 48 kHz word clock; nothing driven");
        uint32_t br;
        if (a2 & 0x10u) return PR_E_HW;
        if ((br = aud_boot()) != PR_OK) return br;
        booted = 1;
        if (!aud_clock_check(&c, 100)) { pr_printf("still no word clock after the boot"); aud_shutdown(); return PR_E_HW; }
    }
    frames = render((uint32_t *)TXBUF, hz, level);
    for (uint32_t i = 0; i < frames; i++) nz |= ((const uint32_t *)TXBUF)[2u * i + 1u];
    if (nz) { pr_printf("internal error: right slot not zero"); if (booted) aud_shutdown(); return PR_E_HW; }   /* the modulator feed must stay silent */
    if (a0 == 3) {
        dl_init();
        if (dl_identity(0, 0, &id) != DL_OK || rx_start(RX_USB, 7074000u, af, 0) != DL_OK) {
            pr_printf("the IF-DSP did not take the receive set-up (identity %08x, HSK0=%d): no tone sent", id, dl_hsk0());
            dl_off(); if (booted) aud_shutdown();
            return PR_E_HW;
        }
    }
    /* both channels are set up first and enabled by aud_ssif_start() directly after the word-select edge,
     * in the stock order (FUN_200ff160): that fixes the slot of the first word = LEFT. Started at any
     * other instant the tone could land in the right slot, the transmit modulator feed. */
    aud_dma_rx_arm(AUD_SRC_REC, AUD_RAW(RXBUF), frames * 8u);
    aud_dma_tx_arm(TXBUF, frames * 8u);
    if (aud_ssif_start(AUD_SRC_REC, 1)) {
        pr_printf("FRM stopped during start-up");
        aud_dma_stop(AUD_CH_TX0); aud_dma_stop(AUD_CH_RX0);
        aud_ssif_stop(AUD_SRC_REC, 1); if (a0 == 3) { rx_mute(); dl_off(); } if (booted) aud_shutdown(); return PR_E_HW;
    }
    t0 = pr_ms();
    for (;;) {
        left = aud_dma_left(AUD_CH_TX0);
        if (left == 0) break;
        if ((q = pr_poll()) != PR_RUN) break;
        if (pr_ms() - t0 > PLAY_MS + TAIL_MS + 1000u) { pr_printf("transfer stalled, %u bytes to go (CHSTAT %08x)", left, aud_dma_stat(AUD_CH_TX0)); break; }
        if (pr_ms() - last >= 500u) { last = pr_ms(); pr_printf("  playing ... %u ms", (frames * 8u - left) / 384u); }
    }
    rxleft = aud_dma_left(AUD_CH_RX0);
    pr_printf("done: TX CHSTAT %08x, RX CHSTAT %08x, SSISR %08x (TX underrun %s, RX overrun %s)", aud_dma_stat(AUD_CH_TX0), aud_dma_stat(AUD_CH_RX0),
              SSISR(0), (SSISR(0) & SSISR_TUIRQ) ? "yes" : "no", (SSISR(0) & SSISR_ROIRQ) ? "yes" : "no");
    aud_dma_stop(AUD_CH_TX0);
    aud_dma_stop(AUD_CH_RX0);
    aud_ssif_stop(AUD_SRC_REC, 1);                                         /* transmitter off, P2_11 back to an input */
    if (a0 == 3) { if (rx_mute() != DL_OK) pr_printf("mute words not accepted"); dl_off(); }
    if (booted) aud_shutdown();                                            /* rails off before the statistics and the log line */
    frames = (frames * 8u - rxleft) / 8u;
    if (frames) {
        pr_printf("DCX_REC while playing:");
        aud_stats((const uint32_t *)AUD_RAW(RXBUF), frames, 0, &st); aud_print_stat("L", &st);
        aud_stats((const uint32_t *)AUD_RAW(RXBUF), frames, 1, &st); aud_print_stat("R", &st);
        pr_sdlog("audio_tone: WAV of DCX_REC at %08x len %u", RXBUF, aud_make_wav(RXBUF, frames));
    }
    return (left || q) ? PR_E_HW : PR_OK;
}
