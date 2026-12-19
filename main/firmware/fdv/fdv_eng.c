/* open705 - the FreeDV engine (fdv_eng.h; docs/FREEDV.md). Platform-free: the codec2 port (main/codec2) and its heap only. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "freedv_api.h"
#include "modem_stats.h"
#include "freedv_api_internal.h"         /* (f->stats / f->fdmdv: foff + clock without the 136 KB MODEM_STATS copy upstream's freedv_rx.c makes) */
#include "fdmdv_internal.h"
#include "codec2.h"
#include "fdv_eng.h"

static const char *const names[FDV_NMODES] = { "700D", "700E", "1600" };
static const int api_mode[FDV_NMODES] = { FREEDV_MODE_700D, FREEDV_MODE_700E, FREEDV_MODE_1600 };

const char *fdv_mode_name(int m) { return m >= 0 && m < FDV_NMODES ? names[m] : "?"; }
int fdv_mode_parse(const char *s)
{
    for (int m = 0; m < FDV_NMODES; m++) if (s && !strcmp(s, names[m])) return m;
    return -1;
}

static void put_rx_char(void *u, char c)
{
    struct fdv_eng *e = u;
    e->st.rx_chars++;
    if (e->char_fn) e->char_fn(e->user, c);
}
static char get_tx_char(void *u)                    /* as upstream freedv_tx.c my_get_next_tx_char: the string in a loop */
{
    struct fdv_eng *e = u;
    char c;
    if (!e->tx_text || !e->tx_text[0]) return 0;
    if (!e->tx_p || !*e->tx_p) e->tx_p = e->tx_text;
    c = *e->tx_p++;
    if (!*e->tx_p) e->tx_p = e->tx_text;
    return c;
}

int fdv_eng_open(struct fdv_eng *e, int mode, const struct fdv_cfg *c, fdv_pcm_fn speech, fdv_pcm_fn modem, fdv_chr_fn chars, void *user)
{
    struct fdv_cfg d = { 0, 0, 1, 0, 0.0f, 0 };
    memset(e, 0, sizeof *e);
    if (mode < 0 || mode >= FDV_NMODES) return -1;
    if (!c) c = &d;
    e->f = freedv_open(api_mode[mode]);
    if (!e->f) return -2;
    e->mode = mode; e->speech_fn = speech; e->modem_fn = modem; e->char_fn = chars; e->user = user;
    freedv_set_test_frames(e->f, c->testframes);
    freedv_set_clip(e->f, c->clip);
    freedv_set_tx_bpf(e->f, c->txbpf);
    freedv_set_eq(e->f, 1);                         /* (freedv_tx.c: for 700C/D/E; the encoder only) */
    if (c->squelch) { freedv_set_snr_squelch_thresh(e->f, c->squelch_db); freedv_set_squelch_en(e->f, 1); }
    e->tx_text = c->tx_text; e->tx_p = 0;
    freedv_set_callback_txt(e->f, put_rx_char, get_tx_char, e);
    e->nmax_modem = freedv_get_n_max_modem_samples(e->f);
    e->nmax_speech = freedv_get_n_max_speech_samples(e->f);
    e->n_speech = freedv_get_n_speech_samples(e->f);
    e->n_nom = freedv_get_n_nom_modem_samples(e->f);
    e->rx_buf = malloc(sizeof(int16_t) * (size_t)e->nmax_modem);
    e->rx_out = malloc(sizeof(int16_t) * (size_t)e->nmax_speech);
    e->tx_buf = malloc(sizeof(int16_t) * (size_t)e->n_speech);
    e->tx_out = malloc(sizeof(int16_t) * (size_t)e->n_nom);
    e->cf_samples = codec2_samples_per_frame(e->f->codec2);
    { int nt = freedv_get_n_tx_modem_samples(e->f) > e->n_nom ? freedv_get_n_tx_modem_samples(e->f) : e->n_nom; e->tx_fdm_v = malloc(sizeof(COMP) * (size_t)nt); }
    if (!e->rx_buf || !e->rx_out || !e->tx_buf || !e->tx_out || !e->tx_fdm_v) { fdv_eng_close(e); return -3; }
    e->nin = freedv_nin(e->f);
    return 0;
}

void fdv_eng_close(struct fdv_eng *e)
{
    free(e->rx_buf); free(e->rx_out); free(e->tx_buf); free(e->tx_out); free(e->tx_fdm_v);
    if (e->f) freedv_close(e->f);
    memset(e, 0, sizeof *e);
}

void fdv_eng_set_squelch(struct fdv_eng *e, int on, float db)
{
    if (!e->f) return;
    freedv_set_snr_squelch_thresh(e->f, db);
    freedv_set_squelch_en(e->f, on != 0);
}
void fdv_eng_set_text(struct fdv_eng *e, const char *t) { e->tx_text = t; e->tx_p = 0; }

static void rx_frame(struct fdv_eng *e)                 /* = one pass of upstream freedv_rx.c's loop */
{
    int nout, sync = 0;
    float snr = 0.0f;
    nout = freedv_rx(e->f, e->rx_out, e->rx_buf);
    e->nin = freedv_nin(e->f);
    freedv_get_modem_stats(e->f, &sync, &snr);
    /* = freedv_get_modem_extended_stats().foff / .clock_offset: OFDM modes copy f->stats, 1600 reads the FDMDV state (clock 0) */
    e->st.frames++;
    e->st.sync = sync; e->st.snr_db = snr;
    if (e->mode == FDV_1600) { e->st.foff_hz = e->f->fdmdv->foff; e->st.clock_off = 0.0f; }
    else { e->st.foff_hz = e->f->stats.foff; e->st.clock_off = e->f->stats.clock_offset; }
    e->st.rx_status = freedv_get_rx_status(e->f);
    if (sync) e->st.sync_frames++;
    if (e->st.rx_status & FREEDV_RX_BIT_ERRORS) e->st.bad_frames++;
    e->st.bits = (uint32_t)freedv_get_total_bits(e->f); e->st.errs = (uint32_t)freedv_get_total_bit_errors(e->f);
    e->st.bits_coded = (uint32_t)freedv_get_total_bits_coded(e->f); e->st.errs_coded = (uint32_t)freedv_get_total_bit_errors_coded(e->f);
    if (nout > 0) { e->st.speech_out += (uint32_t)nout; if (e->speech_fn) e->speech_fn(e->user, e->rx_out, nout); }
    if (e->frame_fn) e->frame_fn(e->user);
}

int fdv_eng_rx(struct fdv_eng *e, const int16_t *x, int n)
{
    int calls = 0;
    if (!e->f) return 0;
    while (n > 0) {
        int k = e->nin - e->rx_have;
        if (k > n) k = n;
        memcpy(e->rx_buf + e->rx_have, x, sizeof(int16_t) * (size_t)k);
        e->rx_have += k; x += k; n -= k;
        if (e->rx_have >= e->nin) { e->rx_have = 0; rx_frame(e); calls++; }
    }
    return calls;
}

/* freedv_tx() split at its codec frames (freedv_api.c freedv_tx -> freedv_comptx): each codec frame (40 ms of speech) is encoded as
 * soon as its speech is in, the modulator runs when the modem frame's last codec frame is done - the same calls in the same order
 * with the same data as freedv_tx (ref_test.sh: bit-identical), but the work is spread: 700D's 44 ms of one freedv_tx call
 * becomes four encodes of ~7 ms and one modulation of ~15 ms (192 MIPS), so one main-loop pass never holds the CPU that long. */
static void tx_codec_frame(struct fdv_eng *e)
{
    struct freedv *f = e->f;
    uint8_t packed[8];                                  /* (700C: 28 bits, 1300: 52 bits) */
    codec2_encode(f->codec2, packed, e->tx_buf + e->tx_cf * e->cf_samples);
    freedv_unpack(f->tx_payload_bits + e->tx_cf * f->bits_per_codec_frame, packed, f->bits_per_codec_frame);
    if (++e->tx_cf < f->n_codec_frames) return;
    e->tx_cf = 0; e->tx_have = 0;
    if (e->mode == FDV_1600) freedv_comptx_fdmdv_1600(f, (COMP *)e->tx_fdm_v); else freedv_comptx_ofdm(f, (COMP *)e->tx_fdm_v);
    for (int i = 0; i < e->n_nom; i++) e->tx_out[i] = (int16_t)((COMP *)e->tx_fdm_v)[i].real;     /* (freedv_tx: mod_out[i] = tx_fdm[i].real) */
    e->st.tx_frames++; e->st.modem_out += (uint32_t)e->n_nom;
    if (e->modem_fn) e->modem_fn(e->user, e->tx_out, e->n_nom);
}

int fdv_eng_tx(struct fdv_eng *e, const int16_t *x, int n)
{
    uint32_t f0 = e->st.tx_frames;
    if (!e->f) return 0;
    while (n > 0) {
        int k = (e->tx_cf + 1) * e->cf_samples - e->tx_have;
        if (k > n) k = n;
        memcpy(e->tx_buf + e->tx_have, x, sizeof(int16_t) * (size_t)k);
        e->tx_have += k; x += k; n -= k;
        if (e->tx_have == (e->tx_cf + 1) * e->cf_samples) tx_codec_frame(e);
    }
    return (int)(e->st.tx_frames - f0);
}

void fdv_eng_tx_reset(struct fdv_eng *e) { e->tx_have = 0; e->tx_cf = 0; }
int  fdv_eng_nin(const struct fdv_eng *e) { return e->nin; }
int  fdv_eng_rx_pending(const struct fdv_eng *e) { return e->rx_have; }
int  fdv_eng_n_nom_modem(const struct fdv_eng *e) { return e->n_nom; }
int  fdv_eng_n_speech(const struct fdv_eng *e) { return e->n_speech; }
void fdv_eng_stats(const struct fdv_eng *e, struct fdv_stats *s) { *s = e->st; }
