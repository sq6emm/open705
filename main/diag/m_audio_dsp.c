/* open705 diagnostic firmware - module AUDIO, the IF-DSP side of an audio session.
 *
 * Bringing the DSP up is not this module's business. Two kinds of session (M_AUDIO.md 9):
 *   SHARED  the IF-DSP module's receiver is on (`ifdsp on ...`, m_ifdsp.c): nothing is booted and no word is rebuilt
 *           here. The audio settings are read from that module (mif_audio_get) and changed through it: volume =
 *           mif_set_af(), route = mif_set_route(), mute = mif_audio_gate() (bit 11 of ITS word 01 only), beep and
 *           voice words through mif_raw(). The receive state (mode, filter, frequency, squelch, hold bit, mode
 *           class bits of word 02) is never touched; closing the audio session leaves the receiver as it was.
 *   OWN     no receiver: the verified bring-up of t_dsp.c through m_audio_glue.h (FPGA configuration, SHARC boot,
 *           identity, idle pin set on every path), the receive default block of main/probes/audio_common/dsplink.c
 *           (rx_start: USB, 7.074 MHz), then the words below, composed from the stock receive values.
 *
 * Words this module composes in an OWN session (docs/RX_CONTROL.md 4.2, main/diag/M_AUDIO.md 5), all sent through
 * dl_send() and therefore through the receive-only guard dl_allowed():
 *   50 / 52   byte 2 beep level, byte 1 side-tone level (always 0 here), byte 0 AF volume 0..255
 *   01        bit 11 = AF gate (1 = audio on); the other bits are the stock receive value 01841650
 *   02        bits 9:8 output route; the other bits are the stock receive value of rx_start() (020000A4:
 *             FPGA boot-select field "run", below 25 MHz, SSB class)
 *   44        byte 2 = beep pitch / 10 Hz, 0 = off
 *   45        c0 xx 80 = voice clip xx of the DSP's own flash; 45800000 = idle */
#include "diag.h"
#include "probe.h"
#include "dsplink.h"
#include "m_audio.h"
#include "m_ifdsp.h"
#include "subcpu.h"

int  maud_boot(char *why, int cap, uint32_t *id);       /* m_audio_glue.h (in t_dsp.c) */
int  maud_word(uint32_t w);
void maud_settle(void);
const char *maud_why(int r);
void maud_ver(char *o, uint32_t id);
void maud_quit(void);
void maud_quiet(void);

uint8_t aud_vol = AUDIO_VOL_DEFAULT, aud_beep_lv = AUDIO_BEEP_DEFAULT, aud_muted, aud_route = 1;
char aud_dsp_ver[5];
int aud_dsp_kind;                           /* 0 no session, 1 OWN, 2 SHARED (read by the emulation tests) */
#define OWN    1
#define SHARED 2

static uint32_t w50(unsigned op) { return (uint32_t)op << 24 | (uint32_t)aud_beep_lv << 16 | aud_vol; }
static uint32_t w01(void) { return 0x01841650u | (aud_muted ? 0u : 0x800u); }
static uint32_t w02(void) { return 0x020000A4u | (uint32_t)(aud_route & 3u) << 8; }

static int send(uint32_t w)                 /* OWN session only */
{
    int r;
    if (aud_dsp_kind != OWN) return AUD_E_CLOSED;
    r = maud_word(w);
    if (r != DL_OK) { snprintf_(audio_why, sizeof audio_why, "DSP word %08x: %s", w, maud_why(r)); return AUD_E_LINK; }
    return AUD_OK;
}

/* the receiver's answer to a change asked through it */
static int from_mif(int r, const char *what)
{
    if (r == MIF_OK) return AUD_OK;
    if (r == MIF_E_ARG) return AUD_E_ARG;
    snprintf_(audio_why, sizeof audio_why, "%s: the IF-DSP module's receiver %s", what,
              r == MIF_E_OFF || r == MIF_E_LOST ? "is no longer on" : r == MIF_E_BUSY ? "is with the transmit module" : r == MIF_E_REFUSED ? "refused the word (receive guard)" : "did not take the word");
    return AUD_E_LINK;
}

/* 1 = the IF-DSP module's receiver is on and this module has no session of its own: its settings are the ones that count.
 * They are taken over here (volume, route, this module's mute), so status and the page show what the DSP has. */
int audio_shared(void)
{
    unsigned af = 0, route = 1; int closed = 0; uint32_t id = 0;
    if (aud_dsp_kind == OWN || !mif_is_on() || mif_audio_get(&af, &route, &closed, &id) != MIF_OK) return 0;
    aud_vol = (uint8_t)af; aud_route = (uint8_t)route; aud_muted = (uint8_t)(closed != 0);
    maud_ver(aud_dsp_ver, id);
    return 1;
}

/* PWRS is on (audio_open took it). SHARED: nothing to do but to take the settings over. OWN: FPGA + SHARC, identity, receive
 * default block with the gate open and volume 0, then this module's levels, route and gate. */
int m_audio_dsp_up(void)
{
    uint32_t id = 0; int r;
    if (audio_shared()) { aud_dsp_kind = SHARED; return AUD_OK; }
    if ((r = maud_boot(audio_why, sizeof audio_why, &id)) != 0) return r == 1 ? AUD_E_RAILS : r == 2 ? AUD_E_NOSRC : r == 3 ? AUD_E_BOOT : AUD_E_LINK;
    maud_ver(aud_dsp_ver, id);
    aud_dsp_kind = OWN;
    r = rx_start(RX_USB, 7074000u, 0, 0) == DL_OK ? AUD_OK : AUD_E_LINK;
    if (r == AUD_OK && aud_muted) r = send(w01());                  /* gate closed before the volume goes up */
    if (r == AUD_OK) r = send(w50(0x50));
    if (r == AUD_OK) r = send(w50(0x52));
    if (r == AUD_OK && aud_route != 1) r = send(w02());
    if (r != AUD_OK || dl_refused) {
        if (dl_refused) snprintf_(audio_why, sizeof audio_why, "word guard refused %u word(s)", dl_refused);
        else if (!audio_why[0]) snprintf_(audio_why, sizeof audio_why, "IF-DSP link stopped after %u words", dl_sent);
        m_audio_dsp_down();
        return AUD_E_LINK;
    }
    return AUD_OK;
}

void m_audio_dsp_down(void)
{
    if (aud_dsp_kind == OWN) {
        maud_word(0x44000000u);             /* beep off, speech idle, gate closed, levels 0 - on every path */
        maud_word(0x45800000u);
        maud_settle();
        rx_mute();
        maud_quit();
    }                                       /* SHARED: the receiver stays exactly as it is; it is not this module's to stop */
    aud_dsp_kind = 0;
}

void m_audio_dsp_fault(void)                /* after a CPU fault: safe_state() dropped PWRS; modules and pins back */
{
    aud_dsp_kind = 0;
    maud_quiet();                           /* (a receiver that was on notices by itself: m_ifdsp.c alive()) */
}

int audio_set_volume(unsigned af)
{
    int r;
    if (af > 255u) return AUD_E_ARG;
    if (audio_shared()) { if ((r = from_mif(mif_set_af(af), "volume")) == AUD_OK) aud_vol = (uint8_t)af; return r; }
    aud_vol = (uint8_t)af;
    if (aud_dsp_kind != OWN) return AUD_OK;
    if ((r = send(w50(0x50))) != AUD_OK) return r;
    return send(w50(0x52));
}

int audio_set_beep_level(unsigned lv)       /* SHARED: only kept - the receiver derives the beep level from the AF setting (stock rule) */
{
    if (lv > 255u) return AUD_E_ARG;
    aud_beep_lv = (uint8_t)lv;
    if (audio_shared()) return AUD_OK;
    return audio_set_volume(aud_vol);
}

int audio_set_mute(int on)
{
    int r;
    if (audio_shared()) { if ((r = from_mif(mif_audio_gate(on), "mute")) == AUD_OK) aud_muted = on ? 1 : 0; return r; }
    aud_muted = on ? 1 : 0;
    return aud_dsp_kind == OWN ? send(w01()) : AUD_OK;
}

int audio_set_route(unsigned r)
{
    int k;
    if (r > 3u) return AUD_E_ARG;
    if (audio_shared()) { if ((k = from_mif(mif_set_route(r), "route")) == AUD_OK) aud_route = (uint8_t)r; return k; }   /* (the receiver knows 1..3) */
    aud_route = (uint8_t)r;
    return aud_dsp_kind == OWN ? send(w02()) : AUD_OK;
}

static int word(uint32_t w)                 /* a word that is in no block: beep, voice clip */
{
    if (aud_dsp_kind == SHARED) return from_mif(mif_raw(w), "word");
    return send(w);
}

int audio_beep(unsigned hz, unsigned ms)
{
    int r, r2;
    if (hz < 100u || hz > 2550u || ms < 10u || ms > 5000u) return AUD_E_ARG;
    if ((r = word(0x44000000u | (uint32_t)(hz / 10u) << 16)) != AUD_OK) return r;
    pr_delay_ms(ms);                        /* (bg_poll inside: the stream pump keeps running) */
    r2 = word(0x44000000u);
    if (aud_dsp_kind == OWN) maud_settle();
    return r2;
}

int audio_say(const uint8_t *phrase, int n)
{
    int r = AUD_OK;
    if (n < 1 || n > 16) return AUD_E_ARG;
    for (int i = 0; i < n; i++) if (!phrase[i] || phrase[i] > 0x3Fu) return AUD_E_ARG;   /* (bits 6 / 7 of byte 1 were never seen set) */
    for (int i = 0; i < n && r == AUD_OK; i++) {
        r = word(0x45C00080u | (uint32_t)phrase[i] << 8);
        pr_delay_ms(96);                    /* stock: one phrase word about every 96 ms */
    }
    if (r == AUD_OK) r = word(0x45800000u);
    if (aud_dsp_kind == OWN) maud_settle();
    return r;
}

/* external speaker plug: sub-CPU PC14, report byte 0x35 bit 0 (request FC 0B 0C FE, allow-listed) */
int audio_extspk(void)
{
    static uint8_t rp[SUB_REPLY];
    uint32_t t0;
    if (!ui_sub_ok) return -1;
    for (int i = 0; i < 6; i++) if (sub_rx(rp, 3000, 0, 0, 0) == 0) break;
    if (sub_request_keys() != SUB_OK) return -1;
    t0 = ms_now();
    while (ms_now() - t0 < 300u) {
        int n = sub_rx(rp, 2000, 0, 0, 0);
        if (n > 0 && sub_last_offset <= SUB_R_STATUS && sub_last_offset + n > SUB_R_STATUS) return rp[SUB_R_STATUS] & 1;
        if (n < 0 && n != SUB_E_NOFRAME) return -1;
        bg_poll();
    }
    return -1;
}
