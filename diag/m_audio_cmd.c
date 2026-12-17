/* open705 diagnostic firmware - module AUDIO: console `audio <subcommand>` and the tests of group m_audio.
 * Every subcommand that needs the audio hardware opens a session for itself and closes it again, so each
 * one stands alone; while the LCD page AUDIO is shown its session is shared (no second boot).
 * File commands (`play`, `rec`) close every session first: the SD card is used with the rails off only. */
#include "diag.h"
#include "aud.h"
#include "m_audio.h"
#include "m_ifdsp.h"

#define PLAY_PCM ((int16_t *)AUDIO_PLAY_BASE)
#define CAP_PCM  ((int16_t *)(AUDIO_CAP_BASE + 44u))

static void db_text(char *o, int cap, int db10)
{
    if (db10 <= -999) snprintf_(o, cap, "-inf");
    else snprintf_(o, cap, "%s%d.%d", db10 < 0 ? "-" : "", (db10 < 0 ? -db10 : db10) / 10, (db10 < 0 ? -db10 : db10) % 10);
}

static int wait_while(int (*busy)(void), uint32_t max_ms)
{
    uint32_t t0 = ms_now();
    while (busy()) {
        bg_poll();
        if (!audio_stream_ok()) { if (!audio_why[0]) snprintf_(audio_why, sizeof audio_why, "the DMA stream stopped (a register set was not served in time)"); return AUD_E_STALL; }
        if (test_expired()) { snprintf_(audio_why, sizeof audio_why, "aborted / time over"); return AUD_E_ABORT; }
        if (ms_now() - t0 > max_ms) { snprintf_(audio_why, sizeof audio_why, "not finished after %u ms", max_ms); return AUD_E_STALL; }
        delay_us(200);
    }
    return AUD_OK;
}

static uint32_t t_run_until;
static int timer_busy(void) { return (int32_t)(ms_now() - t_run_until) < 0; }
static int run_ms(uint32_t ms) { t_run_until = ms_now() + ms; return wait_while(timer_busy, ms + 1000u); }

/* play n samples of the play store; levels of the link while it played */
static int do_play(uint32_t n, struct audio_levels *lv)
{
    int r = audio_open();
    if (r != AUD_OK) return r;
    audio_levels_take(lv);
    if ((r = audio_play_start(PLAY_PCM, n)) == AUD_OK) r = wait_while(audio_play_busy, n / 8u + 2000u);
    audio_levels_take(lv);
    audio_close();
    return r;
}

static int do_rec(int mode, uint32_t ms, struct audio_levels *lv, uint32_t *count)
{
    uint32_t want = mode == AUD_CAP_8K ? ms * 8u : ms * 96u;
    int r;
    *count = 0;
    if (want > AUDIO_CAP_MAX) return AUD_E_ARG;
    if ((r = audio_open()) != AUD_OK) return r;
    audio_levels_take(lv);
    if ((r = audio_capture_start(mode, CAP_PCM, want)) == AUD_OK) r = wait_while(audio_capture_busy, ms + 2000u);
    *count = audio_capture_stop();
    audio_levels_take(lv);
    audio_close();
    return r;
}

static void say_levels(const char *what, const struct audio_levels *lv)
{
    char l[10], r[10];
    db_text(l, sizeof l, lv->rx_l.db10); db_text(r, sizeof r, lv->rx_r.db10);
    dprintf("audio: %s DCX_REC L %s dBFS pk %u ~%u Hz | R %s dBFS pk %u | DCR_PLAY pk %u", what, l, lv->rx_l.peak, lv->rx_l.hz, r, lv->rx_r.peak, lv->tx.peak);
}

static void fail(const char *what, int r) { dprintf("audio: %s FAILED (%s): %s", what, audio_err(r), audio_why[0] ? audio_why : "-"); }

static const char *route_name(unsigned r) { return r == 1 ? "internal speaker" : r == 0 ? "none" : r == 2 ? "[SP] jack function 2" : "[SP] jack function 3"; }

/* where a changed setting went */
static const char *where(const char *sent)
{
    return audio_shared() ? " set in the IF-DSP module's receiver (ifdsp status)" : audio_is_open() ? sent : " kept for the next session";
}

extern int aud_tx_was;                      /* m_audio_page.c: transmit was on when this console line arrived */

static void cmd_status(void)
{
    int sp = audio_extspk(), sh = audio_shared();
    extern int aud_refs; extern uint32_t aud_rx_halves, aud_tx_halves, aud_xruns, aud_stalls;
    dprintf("audio: session %s%s%s", audio_is_open() ? "open" : "closed", audio_is_open() ? ", IF-DSP program " : "", audio_is_open() ? aud_dsp_ver : "");
    if (sh) dprintf("audio: the IF-DSP module's receiver is on (program %s): audio uses ITS session; volume, mute and route below are the receiver's", aud_dsp_ver);
    dprintf("audio: volume %u/255 (word 50/52 byte 0), beep level %u, mute %s (word 01 bit 11), route %u = %s (word 02 bits 9:8)",
            aud_vol, aud_beep_lv, aud_muted ? "ON" : "off", aud_route, route_name(aud_route));
    dprintf("audio: USB AF gate %s (word 01 bit 14 of the receiver: audio usb on|off)", mif_usb_af_get() ? "ON" : "off");
    dprintf("audio: external speaker / phones plug %s (sub-CPU PC14, report byte 35)", sp < 0 ? "unknown: sub-CPU link is not up" : sp ? "IN" : "out");
    dprintf("audio: last stream: %u / %u sets of 50 ms received / sent, %u missed, %u stalls, %u frames/s", aud_rx_halves, aud_tx_halves, aud_xruns, aud_stalls, audio_frame_rate());
    dprintf("audio: mic bias MICBS (DAC IC111) is not driven by this module; TX slot of DCR_PLAY is always 0; no session while tx is on");
    (void)aud_refs;
}

static void usage(void)
{
    dprintf("audio status                      session, volume, mute, route, speaker plug");
    dprintf("audio on | off                    LCD page AUDIO (live session + meters) / leave it");
    dprintf("audio vol <0..255> | mute on|off | route <0..3> | beeplevel <0..255>");
    dprintf("audio usb [on|off]                receiver audio to the USB codec (word 01 bit 14 of the receiver; receive only)");
    dprintf("audio beep [hz 100..2550] [ms]    DSP beep generator (word 44)");
    dprintf("audio say <n> [n ...]             DSP voice clips 1..63 (word 45)");
    dprintf("audio tone [hz] [ms] [peak]       tone on DCR_PLAY (speaker path), default 1000 Hz 1000 ms %u", AUDIO_TONE_LEVEL);
    dprintf("audio play <file.wav>             16-bit PCM WAV from the SD card to the speaker path");
    dprintf("audio rec <file.wav> [ms] [48k]   DCX_REC to a WAV file: 8 kHz mono (default) or 48 kHz stereo");
    dprintf("audio meter [ms]                  levels of DCX_REC, a line every 100 ms");
    dprintf("audio frm                         word clock on P2_9 / frame rate of the DMA stream");
}

void m_audio_cmd(char *arg)
{
    char *tok[18]; int nt = 0; uint32_t v[4] = { 0, 0, 0, 0 }; struct audio_levels lv; int r;
    for (char *p = arg; *p && nt < 18; ) {
        while (*p == ' ') p++;
        if (!*p) break;
        tok[nt++] = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = 0;
    }
    abort_clear();
    audio_why[0] = 0;
    if (!nt || streq(tok[0], "help")) { usage(); return; }
    for (int i = 1; i < nt && i <= 4; i++) parse_u32(tok[i], &v[i - 1]);

    if (streq(tok[0], "status")) cmd_status();
    else if (aud_tx_was && !streq(tok[0], "off")) {
        dprintf("audio: refused: the transmit module was on when this line arrived (it is off now - any console line but `tx ...` ends");
        dprintf("audio: transmit). Audio never runs beside transmit: DCR_PLAY also feeds the modulator. Type the command again.");
    }
    else if (streq(tok[0], "on")) { ui_page = ui_audio_page(); ui_redraw(); dprintf("audio: LCD page AUDIO selected (page %d); the session starts in the main loop", ui_page + 1); }
    else if (streq(tok[0], "off")) { m_audio_suspend(); if (ui_page == ui_audio_page()) { ui_page = 0; ui_redraw(); } dprintf("audio: session closed, rails off"); }
    else if (streq(tok[0], "vol") && nt == 2) {
        if ((r = audio_set_volume(v[0])) != AUD_OK) fail("vol", r);
        else dprintf("audio: volume %u/255%s", aud_vol, where(" sent (50 / 52)"));
    }
    else if (streq(tok[0], "beeplevel") && nt == 2) {
        if ((r = audio_set_beep_level(v[0])) != AUD_OK) fail("beeplevel", r);
        else dprintf("audio: beep level %u%s", aud_beep_lv, audio_shared() ? " kept (with the receiver on, the beep level follows the AF setting: stock rule of the IF-DSP module)" : where(" sent (50 / 52)"));
    }
    else if (streq(tok[0], "mute") && nt == 2 && (streq(tok[1], "on") || streq(tok[1], "off"))) {
        if ((r = audio_set_mute(streq(tok[1], "on"))) != AUD_OK) fail("mute", r);
        else dprintf("audio: mute %s%s", aud_muted ? "ON (AF gate closed)" : "off (AF gate open)", where(" sent (01)"));
    }
    else if (streq(tok[0], "usb")) {                                          /* receive direction only; nothing of USB -> modulation */
        int on = nt == 2 && streq(tok[1], "on"), k;
        if (nt == 1) dprintf("audio: USB AF gate %s (word 01 bit 14)", mif_usb_af_get() ? "ON" : "off");
        else if (nt != 2 || (!on && !streq(tok[1], "off"))) dprintf("usage: audio usb on|off   (receiver audio to the USB codec IC1191: word 01 bit 14)");
        else if ((k = mif_usb_af(on)) < 0) dprintf("audio: usb FAILED: the IF-DSP link refused word 01");
        else dprintf("audio: USB AF gate %s (word 01 bit 14)%s", on ? "ON" : "off", k ? ", sent to the receiver" : ": stored, goes out when the receiver is on (ifdsp on)");
    }
    else if (streq(tok[0], "route") && nt == 2) {
        if ((r = audio_set_route(v[0])) != AUD_OK) fail("route", r);
        else dprintf("audio: route %u = %s%s", aud_route, route_name(aud_route), where(" sent (02)"));
    }
    else if (streq(tok[0], "beep")) {
        unsigned hz = nt > 1 ? v[0] : 1000u, ms = nt > 2 ? v[1] : 150u;
        if ((r = audio_open()) == AUD_OK) { r = audio_beep(hz, ms); audio_close(); }
        if (r != AUD_OK) fail("beep", r);
        else dprintf("audio: beep %u Hz %u ms at beep level %u, volume %u%s (word 44%02x0000, then 44000000)", hz / 10u * 10u, ms, aud_beep_lv, aud_vol, aud_muted ? ", MUTED" : "", hz / 10u);
    }
    else if (streq(tok[0], "say") && nt >= 2) {
        uint8_t ph[16]; int n = 0;
        for (int i = 1; i < nt && n < 16; i++) { uint32_t x = 0; parse_u32(tok[i], &x); ph[n++] = (uint8_t)(x > 255u ? 255u : x); }
        if ((r = audio_open()) == AUD_OK) { r = audio_say(ph, n); if (r == AUD_OK) r = run_ms(300); audio_close(); }
        if (r != AUD_OK) fail("say", r);
        else dprintf("audio: %d voice clip word(s) 45c0xx80 sent, then 45800000 (clip numbering is the DSP data's own)", n);
    }
    else if (streq(tok[0], "tone")) {
        unsigned hz = nt > 1 ? v[0] : 1000u, ms = nt > 2 ? v[1] : 1000u, level = nt > 3 ? v[2] : AUDIO_TONE_LEVEL; uint32_t n;
        if (!(n = audio_tone_render(PLAY_PCM, AUDIO_PLAY_MAX, hz, ms, level))) { dprintf("audio: tone refused: hz 50..3400, ms 20..65000, peak 0..32767"); return; }
        if ((r = do_play(n, &lv)) != AUD_OK) { fail("tone", r); return; }
        dprintf("audio: tone %u Hz %u ms peak %u played on DCR_PLAY (%u samples at 8 kHz, x6 zero-stuffed), volume %u%s", hz, ms, level, n, aud_vol, aud_muted ? ", MUTED" : "");
        say_levels("meanwhile", &lv);
    }
    else if (streq(tok[0], "play") && nt == 2) {
        struct audio_wav w;
        m_audio_suspend();
        if ((r = audio_wav_load(tok[1], PLAY_PCM, AUDIO_PLAY_MAX, &w)) != AUD_OK) { fail("play", r); return; }
        dprintf("audio: %s: %u Hz, %u channel(s), %u frames -> %u samples at 8 kHz (%u ms)", tok[1], w.rate, w.channels, w.frames, w.samples, w.samples / 8u);
        if ((r = do_play(w.samples, &lv)) != AUD_OK) { fail("play", r); return; }
        dprintf("audio: played on DCR_PLAY, volume %u%s", aud_vol, aud_muted ? ", MUTED" : "");
        say_levels("meanwhile", &lv);
    }
    else if (streq(tok[0], "rec") && nt >= 2) {
        uint32_t ms = nt > 2 && v[1] ? v[1] : 2000u, n; int mode = (nt > 3 && streq(tok[3], "48k")) || (nt > 2 && streq(tok[2], "48k")) ? AUD_CAP_48K : AUD_CAP_8K;
        if (nt > 2 && streq(tok[2], "48k")) ms = 2000u;
        m_audio_suspend();
        if (ms < 50u || (mode == AUD_CAP_8K ? ms * 8u : ms * 96u) > AUDIO_CAP_MAX) { dprintf("audio: rec refused: 50 ms .. %u s (8 kHz mono) / %u s (48k stereo)", AUDIO_CAP_MAX / 8000u, AUDIO_CAP_MAX / 96000u); return; }
        if ((r = do_rec(mode, ms, &lv, &n)) != AUD_OK) { fail("rec", r); return; }
        say_levels("recorded", &lv);
        if ((r = audio_wav_save(tok[1], AUDIO_CAP_BASE, n, mode == AUD_CAP_8K ? 8000u : 48000u, mode == AUD_CAP_8K ? 1u : 2u)) != AUD_OK) { fail("rec: save", r); return; }
        dprintf("audio: %s written: %u bytes, %s, %u ms", tok[1], n * 2u + 44u, mode == AUD_CAP_8K ? "8000 Hz mono (L of DCX_REC)" : "48000 Hz stereo (L, R of DCX_REC)",
                mode == AUD_CAP_8K ? n / 8u : n / 96u);
    }
    else if (streq(tok[0], "meter")) {
        uint32_t ms = nt > 1 && v[0] ? v[0] : 1000u, t0;
        if ((r = audio_open()) != AUD_OK) { fail("meter", r); return; }
        audio_levels_take(&lv);
        t0 = ms_now();
        while (ms_now() - t0 < ms && r == AUD_OK) {
            if ((r = run_ms(100)) != AUD_OK) break;
            audio_levels_take(&lv);
            say_levels("meter", &lv);
        }
        audio_close();
        if (r != AUD_OK) fail("meter", r);
    }
    else if (streq(tok[0], "frm")) {
        struct aud_clk ck; int ok;
        if ((r = audio_open()) != AUD_OK) { fail("frm", r); return; }
        ok = aud_clock_check(&ck, 20);
        r = run_ms(300);
        dprintf("audio: P2_9 FRM %u Hz (%u edges in %u us)%s, BCLK edges seen %u; DMA stream %u frames/s", ck.frm_hz, ck.frm_edges, ck.window_us,
                ok ? "" : " - not 48 kHz +-2 %", ck.bclk_edges, audio_frame_rate());
        audio_close();
        if (r != AUD_OK) fail("frm", r);
    }
    else { dprintf("audio: unknown subcommand or arguments"); usage(); }
}

/* ---------------------------------------------------------------- tests, group m_audio ---- */
static int open_fail(struct tctx *c, int r)
{
    audio_why[80] = 0;
    return r == AUD_E_NOSRC ? t_skip(c, "%s", audio_why) : t_fail(c, "open: %s", audio_why);
}

/* SSIF0 + DMAC ch 3 / 4 in the stock ping-pong, pumped by polling: sets counted both ways, frame rate */
int t_audlink(struct tctx *c)
{
    extern uint32_t aud_rx_halves, aud_tx_halves, aud_xruns;
    uint32_t ms = (boot_flags & BF_QUICK) ? 260u : 600u, rx, tx, xr, rate, want = ms / 50u; int r, ok;
    if ((r = audio_open()) != AUD_OK) return open_fail(c, r);
    wait_ms(ms);
    ok = audio_stream_ok(); rate = audio_frame_rate(); rx = aud_rx_halves; tx = aud_tx_halves; xr = aud_xruns;
    audio_close();
    if (!ok) return t_fail(c, "DMA stream stopped after %u / %u sets (pump late or FRM / BCLK lost)", rx, tx);
    if (rx + 2u < want || tx + 2u < want) return t_fail(c, "only %u / %u sets of 50 ms received / sent in %u ms", rx, tx, ms);
    if (xr) return t_fail(c, "%u register sets missed by the pump (%u / %u served)", xr, rx, tx);
    if (rate < AUDIO_FS - AUDIO_FS / 50u || rate > AUDIO_FS + AUDIO_FS / 50u) return t_fail(c, "frame rate %u /s, not 48000 +-2 %% (%u / %u sets in %u ms)", rate, rx, tx, ms);
    return t_pass(c, "SSIF0 + DMA 3/4: %u / %u sets of 50 ms in / out, %u frames/s, IF-DSP %s", rx, tx, rate, aud_dsp_ver);
}

/* a 1 kHz tone on the playback slot of DCR_PLAY at the current volume (audible check on a radio) */
int t_audtone(struct tctx *c)
{
    struct audio_levels lv; char l[10];
    uint32_t ms = (boot_flags & BF_QUICK) ? 200u : 500u, level = 4096u, n; int r;
    n = audio_tone_render(PLAY_PCM, AUDIO_PLAY_MAX, 1000, ms, level);
    if ((r = do_play(n, &lv)) != AUD_OK) return r == AUD_E_NOSRC ? t_skip(c, "%s", audio_why) : t_fail(c, "%s: %s", audio_err(r), audio_why[0] ? audio_why : "-");
    if (lv.tx.peak + 80u < level || lv.tx.peak > level) return t_fail(c, "tone sent with peak %u, expected %u", lv.tx.peak, level);
    db_text(l, sizeof l, lv.rx_l.db10);
    return t_pass(c, "1 kHz %u ms pk %u on DCR_PLAY, vol %u%s (audible?); DCX_REC L %s dB pk %u", ms, lv.tx.peak, aud_vol, aud_muted ? " MUTED" : "", l, lv.rx_l.peak);
}

/* DCX_REC to RAM, then (rails off) to \DIAG\AUDTEST.WAV and back */
int t_audrec(struct tctx *c)
{
    struct audio_levels lv; struct audio_wav w; char l[10];
    uint32_t ms = (boot_flags & BF_QUICK) ? 200u : 1000u, n; int r;
    if ((r = do_rec(AUD_CAP_8K, ms, &lv, &n)) != AUD_OK) return r == AUD_E_NOSRC ? t_skip(c, "%s", audio_why) : t_fail(c, "%s: %s", audio_err(r), audio_why[0] ? audio_why : "-");
    db_text(l, sizeof l, lv.rx_l.db10);
    if (n != ms * 8u) return t_fail(c, "%u samples captured in %u ms, expected %u", n, ms, ms * 8u);
    if (!sd_card_present()) return t_pass(c, "%u samples 8 kHz of DCX_REC L (%s dB, ~%u Hz); no card: not saved", n, l, lv.rx_l.hz);
    if ((r = audio_wav_save("/DIAG/AUDTEST.WAV", AUDIO_CAP_BASE, n, 8000, 1)) != AUD_OK) return t_fail(c, "captured, but save: %s", audio_why);
    if ((r = audio_wav_load("/DIAG/AUDTEST.WAV", PLAY_PCM, AUDIO_PLAY_MAX, &w)) != AUD_OK) return t_fail(c, "saved, but read-back: %s", audio_why);
    if (w.samples != n || w.rate != 8000u || memcmp(PLAY_PCM, CAP_PCM, n * 2u)) return t_fail(c, "AUDTEST.WAV read back differs (%u samples, %u Hz)", w.samples, w.rate);
    return t_pass(c, "%u samples 8 kHz DCX_REC L %s dB ~%u Hz, R pk %u; AUDTEST.WAV ok", n, l, lv.rx_l.hz, lv.rx_r.peak);
}
