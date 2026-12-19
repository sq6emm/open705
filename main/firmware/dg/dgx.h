/* open705 product firmware - the own stream decoders of the DIGI screen (20261218: RTTY, NAVTEX, ACARS, PSK31 / 63 / 125, SSTV, WEFAX). GPL-3.0-or-later.
 *
 * Own implementations (no code taken from elsewhere) after the published standards: ITA2 / ITU-T S.1 (RTTY), ARINC 618 (ACARS
 * air-ground character protocol), the PSK31 varicode of G3PLX. They are pure C on floats (no
 * api.h, no library state): dg.c owns the instance in the decoder arena, feeds them from dg_poll and puts their results into the
 * library's result queue (digi_queue_put), so the lines take the same way as every other decoder's (dg_lines, `=DIGI`).
 * Inputs: RTTY, NAVTEX and PSK take the 8 kS/s audio of the front end (digi_fe_run32: USB, 0 .. 4 kHz above the dial); ACARS (AM),
 * SSTV and WEFAX (FM tones) take the 12 kS/s complex IQ pairs of the IF-DSP's stream mode 2 directly (int32 I, Q; 0 Hz = the dial;
 * +-4.5 kHz flat, -3 dB at 5.6 kHz: dsp/CONTRACT.md 6.3.2).
 * Every decoder does all its work in its feed function, sample by sample (a few hundred cycles a sample at most): the time a
 * dg_poll pass spends here is proportional to the IQ it pumps (at most DG_SETS_PASS sets = 200 ms of signal a pass). */
#ifndef DGX_H
#define DGX_H
#include <stdint.h>
#include "digi.h"

/* the library's float maths (main/digi/src/core/digi_math.c, linked from libdigi.a) */
float dm_sinf(float x);
float dm_cosf(float x);
float dm_atan2f(float y, float x);
float dm_logf(float x);
float dm_expf(float x);

typedef struct { float re, im; } dgx_c;

/* text assembly of the character decoders (RTTY, PSK31): one result per word group / line */
typedef struct {
    char     t[40];
    uint32_t n;
    uint32_t idle;              /* samples since the last character */
    float    freq, snr;
    int32_t  aux;
} dgx_text_t;

/* ---- the two-tone FSK receiver (dgx_fsk.c), shared by RTTY and NAVTEX / SITOR-B */
#define DGX_NFFT      256u      /* the signal searches (8 kS/s: 31.25 Hz bins) */
#define DGX_FSK_FS    2000.0f   /* the demodulator's rate after the 4:1 decimator */
#define DGX_FSK_NTAP  33u
typedef struct {
    float    baud, shift; uint8_t rev, locked, pad[2];
    float    fbuf[DGX_NFFT]; uint32_t fpos;          /* search */
    float    avg[DGX_NFFT / 2]; uint32_t frames;
    float    fc, snr_db;                             /* tone midpoint (audio Hz), SNR in 2500 Hz */
    uint32_t lock_age, lost_n;
    float    wr, wi, cr, ci; uint32_t dec;           /* mixer to fc, 4:1 decimation */
    float    h[DGX_FSK_NTAP], xr[DGX_FSK_NTAP], xi[DGX_FSK_NTAP]; uint32_t xp;
    float    ring[256]; uint32_t rpos, nbit;         /* correlators: 4 floats a sample (mark, space products), a bit <= 64 samples */
    dgx_c    om, os, pm, ps, sm, ss;                 /* tone rotations, phasors, sliding sums */
    float    mpk, spk, mfl, sfl;                     /* envelope peaks and floors */
    void   (*on_v)(void *ctx, float v);              /* a decision a sample at DGX_FSK_FS (> 0 mark); 0 = squelched */
    void   (*on_lock)(void *ctx), (*on_unlock)(void *ctx);
    void    *ctx;
} dgx_fsk_t;
void  dgx_fsk_init(dgx_fsk_t *d, float baud, float shift, int rev);
void  dgx_fsk_feed(dgx_fsk_t *d, const int16_t *x, uint32_t n);
void  dgx_spectrum(const float *ring, uint32_t pos, float *avg, uint32_t frames);   /* averaged Hann power spectrum, 128 bins */
float dgx_noise_floor(const float *p, float lo_hz, float hi_hz);
float dgx_peak_interp(const float *p, float f);

/* ---- RTTY (ITA2, asynchronous 1 start / 5 data / 1.5 stop): sub = profile (DGX_RTTY_*) | DGX_RTTY_REV */
enum { DGX_RTTY_45 = 0, DGX_RTTY_50, DGX_RTTY_50W, DGX_RTTY_75, DGX_RTTY_NPROF };   /* 45.45 Bd / 170 Hz, 50 / 170, 50 / 850, 75 / 170 */
#define DGX_RTTY_REV  0x08      /* mark = the lower audio tone (LSB convention / reversed) */
typedef struct {
    dgx_fsk_t f;
    uint8_t  st, bits, nb, figs;
    float    cnt, bacc; uint32_t bn;                 /* UART: samples into the character, the bit's sum */
    uint32_t chars, frame_err;
    dgx_text_t tx;
    digi_result_fn on_result; void *user;
} dgx_rtty_t;
int  dgx_rtty_init(dgx_rtty_t *d, int sub, digi_result_fn fn, void *user);
void dgx_rtty_feed(dgx_rtty_t *d, const int16_t *x, uint32_t n);

/* ---- NAVTEX / SITOR-B (CCIR 476 / ITU-R M.540 + M.625 mode B: 100 Bd, 170 Hz, 7-bit 4-of-7 code, FEC by time diversity):
 * sub 0 = NAVTEX (ZCZC B1B2B3B4 .. NNNN messages, the message list, repeats of a good copy not shown), 1 = SITOR-B text only;
 * | DGX_RTTY_REV = mark the lower tone */
#define DGX_NAV_MSGS  32u
typedef struct { char id[5]; uint8_t good; uint16_t chars, errs; uint32_t seen, t; } dgx_nav_msg_t;
typedef struct {
    dgx_fsk_t f;
    uint8_t  sitor, synced, inv, figs;
    float    ph, pv;                                 /* bit clock (samples into the bit), the previous decision */
    uint32_t sh, nbits;                              /* the last 32 bits (newest at bit 31), bits since the start */
    float    vs[7], vi[7];                           /* per alignment: share of valid (4 of 7) / inverted-valid (3 of 7) codes */
    uint8_t  slot[16]; uint32_t ns;                  /* the codes of the chosen alignment, ring */
    float    par[2];                                 /* per slot parity: share of slots equal to the slot 5 before (= the RX copies) */
    uint32_t align;
    /* messages */
    char     last4[4]; uint8_t in_msg, hdr_n, skip, pad;
    char     hdr[12];
    uint16_t m_chars, m_errs;
    uint32_t chars, errs, msgs, repeats, t;          /* t = samples (8 kS/s) since the start */
    dgx_nav_msg_t list[DGX_NAV_MSGS]; uint32_t nlist;
    dgx_text_t tx;
    digi_result_fn on_result; void *user;
} dgx_navtex_t;
int  dgx_navtex_init(dgx_navtex_t *d, int sub, digi_result_fn fn, void *user);
void dgx_navtex_feed(dgx_navtex_t *d, const int16_t *x, uint32_t n);
int  dgx_navtex_list(const dgx_navtex_t *d, char *o, int cap);   /* the message list, one line each, newest first */
const char *dgx_navtex_subject(char b2);

/* ---- ACARS (ARINC 618: AM, 2400 bit/s MSK 1200 / 2400 Hz, 7 bit + odd parity, CRC-16 BCS) from the IQ (12 kS/s, the carrier at
 * 0 Hz +- a few kHz of Doppler / offset: the envelope does not care) */
#define DGX_ACARS_MAX  240u
#define DGX_ACARS_NTAP 21u
typedef struct {
    uint32_t reg; uint8_t prev, inv, st, nb;     /* bits LSB first (newest at bit 31); the last bit; inverted; 0 hunt 1 text 2 BCS */
    uint8_t  cur, perr_n, pad[2];
    uint32_t len, perr_at[4];
    uint8_t  buf[DGX_ACARS_MAX + 4];
} dgx_acars_hy_t;
typedef struct {
    float    dc;                                 /* envelope mean (the carrier) */
    float    wr, wi, cr, ci;                     /* the 1800 Hz oscillator at 12 kS/s */
    float    h[DGX_ACARS_NTAP], xr[DGX_ACARS_NTAP], xi[DGX_ACARS_NTAP]; uint32_t xp;   /* low pass of the mixed audio */
    dgx_c    zb[8]; uint32_t n;                  /* the low-pass outputs (z[n - 5] = one bit ago) */
    float    pe[5]; uint32_t cnt;                /* bit timing: mean |Im z z*_T| per sample phase; samples to the next bit in a block */
    struct { uint32_t reg; uint8_t prev, pad[3]; } hunt[5][2];   /* the SYN SYN SOH search: every sample phase, both mappings */
    uint8_t  map, pad2[3];                       /* the block's mapping: 1 = the lower tone is a change */
    float    m1, m2;                             /* decision statistics (mean |d|, mean d^2) of the block: its SNR */
    dgx_acars_hy_t hy[1];                        /* the block being received */
    uint32_t msgs, crc_bad, fixed, ns;           /* blocks, bad BCS, corrected; decisions in the block (m1, m2 are their sums) */
    char     last[48];                           /* the last message's first line (tests / console) */
    digi_result_fn on_result; void *user;
} dgx_acars_t;
int  dgx_acars_init(dgx_acars_t *d, digi_result_fn fn, void *user);
void dgx_acars_feed(dgx_acars_t *d, const int32_t *iq, uint32_t npairs);
uint16_t dgx_crc16_kermit(const uint8_t *p, uint32_t n, uint16_t crc);

/* ---- PSK31 / PSK63 / PSK125 (BPSK, varicode): sub 0 / 1 / 2; the strongest signal 300 .. 3000 Hz, AFC */
typedef struct {
    float    baud; uint32_t D;                   /* symbol rate; the first decimation (16 samples a symbol after it) */
    float    fbuf[DGX_NFFT]; uint32_t fpos;      /* search */
    float    avg[DGX_NFFT / 2]; uint32_t frames;
    float    f, snr_db; uint8_t locked, pad[3]; uint32_t lock_age, lost_n;
    float    wr, wi, cr, ci;                     /* the oscillator at f */
    dgx_c    acc; uint32_t dec;
    dgx_c    fb[32]; uint32_t fbp; float win[32];/* the 2-symbol Hann filter */
    float    ebuf[16], tacc; uint32_t cnt;       /* symbol timing: energy per sample phase, early-late sum; samples to the next symbol */
    dgx_c    prev; uint32_t vc; float q;         /* the previous symbol; varicode bits; quality (mean cos 2 dphi) */
    uint32_t after_run;                          /* a run of 1s longer than any code was seen */
    uint32_t chars;
    dgx_text_t tx;
    digi_result_fn on_result; void *user;
} dgx_psk_t;
int  dgx_psk_init(dgx_psk_t *d, int sub, digi_result_fn fn, void *user);
void dgx_psk_feed(dgx_psk_t *d, const int16_t *x, uint32_t n);

/* ---- the image decoders (SSTV, WEFAX): one picture in the arena, shown by the DIGI picture view (app/dgview.c, ui/DGIMG.LAY) and
 * saved to the SD card (rtcore/imgsave.c, O705_MSG_IMG_SAVE). Any decoder that makes pictures uses this (dgx_img.c). */
#define DGX_IMG_MAXW  1024u
#define DGX_IMG_MAXH  800u                      /* (1024 x 800 RGB565 = 1.6 MB: the arena slot holds it) */
typedef struct {
    uint16_t *px;                                /* RGB565, w x h, row by row (in the arena) */
    uint16_t w, h;                               /* the picture's size (the mode's) */
    uint16_t rows;                               /* rows written so far (a row at a time, top down) */
    uint8_t  done, busy;                         /* complete (or ended early); a picture is being received */
    uint32_t seq;                                /* +1 per new picture */
    uint32_t changed;                            /* +1 per row written (the view redraws on a change) */
    char     title[24];                          /* "Martin M1", "WEFAX 120/576" */
} dgx_img_t;
void dgx_img_begin(dgx_img_t *im, uint16_t w, uint16_t h, const char *title);
void dgx_img_row(dgx_img_t *im, uint32_t y, const uint8_t *r, const uint8_t *g, const uint8_t *b, uint32_t n);   /* n pixels, scaled to w */
void dgx_img_end(dgx_img_t *im);
/* the FM tone demodulator of the image modes: the IQ (12 kS/s, the tones above the dial; conj = LSB) mixed by -centre, a 31-tap
 * low pass (cut-off `bw`), the instantaneous frequency (Hz, audio) a sample */
#define DGX_FMD_NTAP  31u
typedef struct {
    float    centre, wr, wi, cr, ci, pr, pi; uint8_t conj, pad[3];
    float    h[DGX_FMD_NTAP], xr[DGX_FMD_NTAP], xi[DGX_FMD_NTAP]; uint32_t xp, n;
} dgx_fmd_t;
void  dgx_fmd_init(dgx_fmd_t *f, float centre, float bw, int conj);
float dgx_fmd_step(dgx_fmd_t *f, float I, float Q);  /* one IQ pair -> frequency (Hz) */

/* ---- SSTV receive: VIS detection; Martin M1 / M2, Scottie S1 / S2 / DX, Robot 36 / 72, PD90 / PD120 / PD180; sub | DGX_SSTV_LSB */
#define DGX_SSTV_LSB  0x10
typedef struct {
    const struct dgx_sstv_mode *m;               /* the mode being received (0 = waiting for a VIS) */
    dgx_fmd_t fm;
    float    f1;                                 /* 1 ms mean frequency (VIS / sync) */
    float    acc1; uint32_t n1;
    uint32_t n;                                  /* samples since the start */
    /* VIS */
    uint8_t  vst, pad[3];                        /* 0 leader search, 1 leader, 2 start bit / data */
    uint32_t lead_ms, t_start, miss;             /* leader length; the start bit's first sample; leader ms out of tolerance */
    float    f10b[10]; uint32_t f10p;            /* the last ten 1 ms means */
    float    vacc[10]; uint32_t vn[10];          /* per VIS bit (start, 7 data, parity, stop): frequency sums */
    /* picture */
    double   line0;                              /* the sample where the current line (pair) began */
    double   spl;                                /* samples per line (pair) */
    uint32_t line, nosync;                       /* the line (pair) being received; lines without a sync seen in a row */
    int32_t  by_vote;                            /* Robot 36: the separator of this line (> 0: 2300 Hz = B-Y follows) */
    float    sacc[4][640]; uint16_t scnt[4][640];/* the line's scan values (frequency sums), per channel and pixel */
    uint8_t  cr_ry[640], cr_by[640];             /* Robot 36: the last R-Y / B-Y line */
    float    sync_t, sync_next;                  /* the sync's falling edge seen for this line / for the next one (ms into the line), -1e9 none */
    float    prevf1;
    uint32_t pictures, vis_bad;
    dgx_img_t *img;
    digi_result_fn on_result; void *user;
} dgx_sstv_t;
int  dgx_sstv_init(dgx_sstv_t *d, int sub, dgx_img_t *img, digi_result_fn fn, void *user);
void dgx_sstv_feed(dgx_sstv_t *d, const int32_t *iq, uint32_t npairs);

/* ---- WEFAX (HF radiofax, 120 lines a minute, IOC 576 / 288, APT start / stop tones, phasing): sub bit 0 = IOC 288 by default,
 * | DGX_WEFAX_LSB */
#define DGX_WEFAX_LSB 0x10
typedef struct {
    dgx_fmd_t fm;
    uint32_t n, ioc;
    uint8_t  st, last_hi, apt_kind, pad;         /* st: 0 waiting, 1 start tone seen, 2 phasing, 3 picture */
    uint32_t xings, apt_n;                       /* crossings of the luminance in the 200 ms; 200 ms blocks of one APT tone */
    float    var, prevf;                         /* mean |f[n] - f[n - 1]| (Hz): signal or noise */
    uint32_t sig_ms, quiet_ms;
    float    fold[500], line_l[500];             /* phasing: luminance folded at the line period / of the last line (1 ms bins) */
    uint32_t ph_lines, ph_at, nonph;
    uint32_t line0, lines;                       /* the picture: the first line's first sample; lines so far */
    float    acc[904]; uint16_t cnt[904];        /* the pixels of the line pair being received */
    uint32_t pictures;
    dgx_img_t *img;
    digi_result_fn on_result; void *user;
} dgx_wefax_t;
int  dgx_wefax_init(dgx_wefax_t *d, int sub, dgx_img_t *img, digi_result_fn fn, void *user);
void dgx_wefax_feed(dgx_wefax_t *d, const int32_t *iq, uint32_t npairs);

/* shared helpers (dgx.c) */
void dgx_text_put(dgx_text_t *t, char c, digi_result_fn fn, void *user, int mode);
void dgx_text_tick(dgx_text_t *t, uint32_t n, uint32_t flush_after, digi_result_fn fn, void *user, int mode);
void dgx_text_flush(dgx_text_t *t, digi_result_fn fn, void *user, int mode);
void dgx_fft(float *z, uint32_t n);                 /* radix-2, in place, n complex (re, im interleaved), forward */
void dgx_emit(digi_result_fn fn, void *user, int mode, const char *text, float freq, float snr, int32_t aux, int quality);
int  dgx_fmt(char *o, int cap, const char *fmt, ...);   /* snprintf (the firmware: dg_console.c over vsnprintf_; the host runner: vsnprintf) */

/* one instance at a time (dg.c: in the decoder arena slot) */
union dgx_any {
    dgx_rtty_t rtty;
    dgx_navtex_t navtex;
    dgx_acars_t acars;
    dgx_psk_t psk;
    dgx_sstv_t sstv;
    dgx_wefax_t wefax;
};
#endif
