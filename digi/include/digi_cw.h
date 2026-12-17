/* SPDX-License-Identifier: MIT
 * digi_cw.h - CW (Morse) stream decoder and keyer for the open705 main CPU.  Conventions: DESIGN.md / digi.h.
 *
 * Decoder: feed() stores 8 kS/s s16 in a ring, step() processes blocks of DIGI_CW_BLOCK samples (16 ms).
 * One step unit = one block (a few thousand flops, an FFT every second block); no clock is consulted.
 * Signals are searched in an STFT, locked by a per-signal channel (mixer, 16:1 decimator to 500 S/s, two envelope
 * detectors: a speed matched narrow coherent filter for tones and a non-coherent band-energy detector for
 * Doppler-spread signals (rain scatter, aurora); adaptive threshold, debounce, timing model, character assembler).
 * Results (digi_result_t, mode DIGI_CW): text = decoded characters of one word (or up to ~16 characters), a
 * trailing space marks a word gap; prosigns <AR> <SK> <AS>, BT = '=', undecodable patterns '*'; freq_hz = tone
 * (centre of the band for spread signals), snr_db = key-down power in 2500 Hz, aux = WPM (rounded),
 * quality = fit of the element timing (0..100).
 *
 * Keyer: digi_cw_tx_*: text -> PARIS timed key events (optional Farnsworth) -> raised-cosine envelope / audio.
 */
#ifndef DIGI_CW_H
#define DIGI_CW_H
#include "digi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DIGI_CW_BLOCK       128u        /* samples per step unit */
#define DIGI_CW_MAXSIG      4u          /* channels (simultaneous signals) */
#define DIGI_CW_RING        8192u       /* input ring, samples (1.02 s) */
#define DIGI_CW_NFFT        512u
#define DIGI_CW_ARENA_BYTES (DIGI_CW_RING * 2u + (2u * DIGI_CW_NFFT + (DIGI_CW_NFFT + 2u) + DIGI_CW_NFFT + \
                             3u * (DIGI_CW_NFFT / 2u + 1u)) * 4u + 64u)   /* 8-byte aligned memory */

/* cfg.flags */
#define DIGI_CW_NO_WIDE     1u          /* no wideband (Doppler-spread) fallback: tones only */

typedef struct {
    float    f_lo, f_hi;            /* search range, Hz (0, 0 = 300 .. 3000) */
    float    f_fixed;               /* > 0: decode this tone only (no search), Hz */
    float    wpm_min, wpm_max;      /* speed limits (0 = 5 .. 60) */
    uint32_t max_signals;           /* 1 .. DIGI_CW_MAXSIG (0 = 2) */
    digi_result_fn on_result;
    void    *user;
    uint32_t flags;                 /* DIGI_CW_NO_WIDE, 0 = everything on */
} digi_cw_cfg_t;

#define DIGI_CW_NEL   40u           /* element history per channel */
#define DIGI_CW_HOP   2u            /* blocks per STFT frame */
#define DIGI_CW_NTAP  128u
#define DIGI_CW_NGRID 72u

/* ---- private: per-signal channel ---- */
typedef struct {
    uint8_t  state;                 /* 0 free, 1 probing, 2 locked */
    uint8_t  cm, rm, started, fixed, seen_mark, gap_char, gap_word;
    uint8_t  steady;
    uint8_t  wide;                  /* 1: the band-energy detector feeds the slicer (spread signal) */
    uint8_t  hold;                  /* long key-down after text (beacon carrier): waiting for the key-up */
    uint8_t  need_sp;               /* a character has been emitted since the last word space */
    uint8_t  weak;                  /* the last mark was far below the key-down level (a noise blip if it stands alone) */
    float    f;                     /* tone, Hz */
    float    fd;                    /* drift estimate, Hz per channel sample */
    float    wr, wi, cr, ci;        /* mixer oscillator and its per-sample rotation */
    float    mre[2 * DIGI_CW_BLOCK], mim[2 * DIGI_CW_BLOCK];   /* mixed samples: previous block, this block */
    float    y1r, y1i, y2r, y2i, alpha;   /* narrow filter: two complex one-poles */
    float    pyr, pyi;              /* previous filter output (FLL) */
    float    ur, ui, alw, bwh;      /* band filter (one complex pole), its coefficient and cut-off (Hz) */
    float    p1, p2, alp;           /* band power after two real one-poles, their coefficient */
    float    pur, pui;              /* previous band filter output (pulse-pair frequency) */
    float    Pn, Pw;                /* mean power of the narrow and of the band filter output (2 s) */
    float    q20;                   /* 20th percentile of the envelope (its own noise floor) */
    float    mpr, mpi, fm_prev, hop; uint32_t nhop;   /* band detector: centre frequency of each mark, mean hop between marks */
    float    Sq;                    /* key-down band power (peak follower): gaps inside a "mark" of the narrow filter */
    uint8_t  dipn, dip, dipmask, pad2;   /* show keying faster than the filter passes (speed-up) */
    uint32_t gapq;                  /* samples of the current gap with band power far above the noise */
    float    En, Ew;                /* their noise expectations */
    float    fcr, fci; uint32_t fcn;/* FLL accumulator */
    float    N, nsd, S, Pall, duty; /* envelope noise mean and sd, key-down level; mean power at the decimator output, key-down duty (4 s) */
    float    Sref;                  /* key-down level at the end of the previous mark (weak single marks are noise) */
    float    amax, amax_el;         /* largest envelope in the mark being received / in the last committed mark */
    float    sdec;                  /* decay of S per sample */
    float    boot[256]; uint32_t nboot;
    uint32_t t, t_last, diff_n, diff_t, birth, t_mode;   /* sample counters at 500 S/s */
    float    el[DIGI_CW_NEL]; uint8_t el_mark[DIGI_CW_NEL]; uint32_t nel, el_head;   /* committed elements (ring) */
    float    d;                     /* dot length, samples at 500 S/s */
    float    m1, m3;                /* mean dot / dash lengths */
    float    g1, g3;                /* mean gap inside / between characters */
    float    fit;                   /* mean squared log timing error of the last fit */
    uint32_t code, ncode;           /* character being assembled: 1 + bits */
    uint32_t low_score_n, nchars, nmarks, badmask;   /* badmask: 1 bit per recent character, set = undecodable */
    uint32_t onemask;               /* 1 bit per recent character, set = a single element (E, T) */
    uint32_t off_n;                 /* STFT frames with the tone found beside the channel frequency */
    float    snr_db;
    float    gl[16]; uint32_t ngl, gl_head;   /* recent long gaps / dot length (character vs word gap classes) */
    float    wrel;                  /* word-gap threshold / dot length */
    char     txt[48]; uint32_t ntxt;
} digi_cw_chan_t;

typedef struct {
    digi_cw_cfg_t cfg;
    uint32_t nsig;
    /* input ring */
    int16_t *ring; uint32_t wr, rd, fill, dropped;
    /* STFT */
    digi_fft_t fft; float *ftab, *win, *work, *pw, *avg, *flo, *hist;
    uint32_t klo, khi, frames, blk;
    float    h[DIGI_CW_NTAP];       /* decimator prototype, DC gain 1 */
    float    hg;                    /* sum h^2 */
    float    cgrid[DIGI_CW_NGRID];  /* ln of candidate dot lengths */
    float    dmin, dmax;            /* dot length limits, samples at 500 S/s */
    float    last_d;                /* dot length of the most recent channel (new channels start here) */
    struct { float f; uint32_t until; float lvl; } black[8];   /* lvl > 0: a carrier; the entry ends when it goes away */
    uint32_t tick;                  /* blocks processed */
    digi_cw_chan_t ch[DIGI_CW_MAXSIG];
    uint32_t chars, locks, drops;   /* statistics */
    uint32_t wide_spawns, wide_locks;
} digi_cw_t;                        /* about 22 KB; see the report */

int  digi_cw_init(digi_cw_t *d, const digi_cw_cfg_t *cfg, void *arena, uint32_t arena_bytes);
void digi_cw_feed(digi_cw_t *d, const int16_t *x, uint32_t n);
int  digi_cw_step(digi_cw_t *d, uint32_t budget);     /* budget: blocks per call (>= 1); DIGI_IDLE / DIGI_BUSY */
/* flush text waiting in the channels (end of stream) */
void digi_cw_flush(digi_cw_t *d);

/* ---- Morse table ---- */
/* character -> pattern string of '.' and '-' ("" if none).  Lower case is accepted.  Returns the pattern length
 * (0 = no such character).  '+' is <AR>, '$' <SK>, '&' <AS>, '=' <BT>. */
int  digi_cw_pattern(char c, char *out /* >= 12 bytes */);
/* pattern bits (1 + dot=0 / dash=1 per element, MSB first) -> text ("A", "<AR>", ...); NULL if unknown */
const char *digi_cw_char(uint32_t code);

/* ---- keyer ---- */
#define DIGI_CW_TX_MAXTEXT 480u
typedef struct {
    float wpm;                      /* 5 .. 60 (0 = 20) */
    float farns_wpm;                /* overall speed with Farnsworth spacing (0 or >= wpm: off) */
    float rise_ms;                  /* edge (raised cosine) time, 0 = 5 ms */
    float tone_hz;                  /* audio tone, 0 = 700 */
    float fs;                       /* sample rate of envelope / audio, 0 = 8000 */
} digi_cw_txcfg_t;

typedef struct {
    digi_cw_txcfg_t cfg;
    char     text[DIGI_CW_TX_MAXTEXT + 1];      /* tokens folded to single characters */
    uint32_t len, pos;                          /* text length, next character */
    uint8_t  pat[12]; uint8_t npat, ie;         /* pattern of the character being sent (1 = dash), element index */
    uint8_t  state;                             /* 0 start, 1 in character, 2 character ended, 3 done */
    uint8_t  lead, intra, env_started, pad;     /* gap before the character pending, intra-character gap pending */
    float    lead_units;                        /* that gap in spacing units */
    double   t_cum;                             /* seconds from the start to the end of the last event */
    float    dot_s, sp_s;                       /* dot and spacing unit (Farnsworth) */
    /* envelope generator */
    double   b0, b1, nb0, nb1; uint8_t have_cur, have_nxt;   /* current and next mark, sample positions */
    uint32_t n;                                 /* next sample */
    double   rs;                                /* rise, samples */
    uint32_t ph;                                /* audio phase */
} digi_cw_tx_t;

/* Text: A-Z a-z 0-9 . , ? ' ! / ( ) & : ; = + - _ " $ @, space (word gap), and "<AR>" "<SK>" "<BT>" "<KN>" "<AS>"
 * "<SOS>".  Returns 0 or DIGI_ERR_ARG (bad config / too long); unknown characters are skipped. */
int  digi_cw_tx_start(digi_cw_tx_t *t, const digi_cw_txcfg_t *cfg, const char *text);
/* Timing generator: next key event.  *key_on 1 = mark, 0 = gap; *seconds = its length.  Returns 0 when the text is
 * finished (no trailing gap).  Do not mix with the envelope functions on one object. */
int  digi_cw_tx_next(digi_cw_tx_t *t, int *key_on, float *seconds);
/* Envelope 0..1 at cfg.fs.  Returns samples written; 0 = finished (the last edge has completed). */
uint32_t digi_cw_tx_envelope(digi_cw_tx_t *t, float *env, uint32_t n);
/* Audio: tone * envelope, peak = level (s16 units, 0 = 16000) */
uint32_t digi_cw_tx_audio(digi_cw_tx_t *t, int16_t *out, uint32_t n, float level);
/* total duration of a text with this configuration, seconds (including the edges' half rise) */
float digi_cw_tx_duration(const digi_cw_txcfg_t *cfg, const char *text);

#ifdef __cplusplus
}
#endif
#endif
