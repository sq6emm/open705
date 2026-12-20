/* open705 - the FreeDV engine (docs/FREEDV.md): the platform-free part between 8 kS/s PCM and the codec2 port (main/codec2).
 *
 * RX: modem audio (8 kS/s real, the USB pass band) in any block size -> freedv_rx once per nin samples (exactly upstream
 * freedv_rx.c's call sequence: the same input gives the same speech, sync and BER) -> speech through the speech callback.
 * TX: speech (8 kS/s) in any block size -> freedv_tx per frame (as upstream freedv_tx.c: eq on, clip / tx BPF as configured)
 * -> modem samples through the modem callback. Text: the FreeDV varicode text channel both ways.
 * Built for the target (softfp + NEON, main loop only, never from an interrupt) and for the host (main/codec2/test/fdv_host.c,
 * the reference comparison). Memory: everything comes from the codec2 heap (port/c2_port.c on the target). */
#ifndef FDV_ENG_H
#define FDV_ENG_H
#include <stdint.h>

enum fdv_mode { FDV_700D = 0, FDV_700E, FDV_1600, FDV_NMODES };

struct fdv_cfg {
    uint8_t testframes;         /* 1 = test frames instead of speech (BER measurement, both ways) */
    uint8_t clip, txbpf;        /* TX: upstream freedv_set_clip / freedv_set_tx_bpf (freedv_tx.c defaults: clip 0, txbpf 1) */
    uint8_t squelch;            /* 1 = speech muted below squelch_db (freedv_set_squelch_en) */
    float   squelch_db;         /* SNR threshold, dB */
    const char *tx_text;        /* sent in a loop on the text channel (NULL / "" = nothing; upstream sends 0 then) */
};

struct fdv_stats {
    int      sync;              /* 1 = demodulator in sync */
    float    snr_db;            /* demodulator SNR estimate (3 kHz) */
    float    foff_hz, clock_off;    /* modem stats foff (Hz), clock_offset (as upstream prints it) */
    uint32_t frames;            /* freedv_rx calls */
    uint32_t sync_frames;       /* ... with sync */
    uint32_t bad_frames;        /* ... the FEC reported uncorrected errors (700D / E: LDPC parity failed) */
    uint32_t bits, errs;        /* test frames: total bits / bit errors (freedv_get_total_bits / _bit_errors) */
    uint32_t bits_coded, errs_coded;
    uint32_t speech_out;        /* speech samples given out */
    uint32_t tx_frames, modem_out;
    uint32_t rx_chars;          /* text characters received */
    int      rx_status;         /* last freedv_get_rx_status */
};

typedef void (*fdv_pcm_fn)(void *user, const int16_t *pcm, int n);
typedef void (*fdv_chr_fn)(void *user, char c);

struct fdv_eng {
    struct freedv *f;
    int mode;
    int16_t *rx_buf, *rx_out, *tx_buf, *tx_out;
    int rx_have, nin, nmax_modem, nmax_speech, tx_have, n_speech, n_nom;
    int tx_cf, cf_samples;          /* TX: codec frames of the modem frame encoded so far; speech samples per codec frame */
    void *tx_fdm_v;                 /* TX: COMP[n_tx] of the modulator (freedv_tx's tx_fdm) */
    fdv_pcm_fn speech_fn, modem_fn;
    fdv_chr_fn char_fn;
    void (*frame_fn)(void *user);   /* optional: after every freedv_rx call (the host tool prints its -v line there) */
    void *user;
    const char *tx_text, *tx_p;
    struct fdv_stats st;
};

const char *fdv_mode_name(int mode);        /* "700D" "700E" "1600" */
int  fdv_mode_parse(const char *s);         /* -1 = none */
/* open: 0 = ok; -1 bad mode; -2 freedv_open failed (heap); -3 buffers. speech / modem / chars: the callbacks (any may be NULL) */
int  fdv_eng_open(struct fdv_eng *e, int mode, const struct fdv_cfg *c, fdv_pcm_fn speech, fdv_pcm_fn modem, fdv_chr_fn chars, void *user);
void fdv_eng_close(struct fdv_eng *e);
void fdv_eng_set_squelch(struct fdv_eng *e, int on, float db);
void fdv_eng_set_text(struct fdv_eng *e, const char *text);   /* the TX text (kept by pointer: the caller's storage) */
int  fdv_eng_rx(struct fdv_eng *e, const int16_t *x, int n);  /* modem audio in: the number of freedv_rx calls made */
int  fdv_eng_tx(struct fdv_eng *e, const int16_t *x, int n);  /* speech in: the number of freedv_tx frames made */
void fdv_eng_tx_reset(struct fdv_eng *e);                     /* drop a partial TX speech frame (PTT released) */
int  fdv_eng_nin(const struct fdv_eng *e);                    /* samples freedv_rx wants next */
int  fdv_eng_rx_pending(const struct fdv_eng *e);             /* samples held for the next freedv_rx */
int  fdv_eng_n_nom_modem(const struct fdv_eng *e);            /* modem samples per TX frame */
int  fdv_eng_n_speech(const struct fdv_eng *e);               /* speech samples per TX frame */
void fdv_eng_stats(const struct fdv_eng *e, struct fdv_stats *s);
#endif
