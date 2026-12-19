/* open705 product firmware - the continuous text / data decoders of main/firmware/dg (dg/dec_*.c). GPL-3.
 *
 * These decoders take the receiver's audio (8 kS/s s16, the USB pass band 0..4 kHz from the digi front end) or the complex
 * baseband itself (12 kS/s int32 I/Q pairs, centre 0 = the dial, +-4.5 kHz flat: rtcore/iq.c, dsp CONTRACT 6.3.2) and give
 * text lines through dec_io.emit. Every decoder is plain C99 with this header only (no library, no libc beyond string.h),
 * so the host tests (dg/test/) build the same files. Called from the main loop only (dg_poll -> dg_dec.c).
 *
 * A decoder: <x>_bytes(sub) = the memory it needs, <x>_init(mem, bytes, sub, io) = 0 or < 0, <x>_audio(st, pcm, n) and / or
 * <x>_iq(st, iq, npairs). The memory is 8-byte aligned and not cleared. */
#ifndef DG_DEC_H
#define DG_DEC_H
#include <stdint.h>
#include <stddef.h>

#define DEC_FS      8000                    /* audio rate */
#define DEC_IQ_FS   12000                   /* I/Q rate */
#define DEC_PI      3.14159265358979f

/* one output line. text: NUL terminated, at most 39 characters; quality / aux: decoder specific (dg_line has no field
 * for them: they go to the =DIGI log line) */
typedef void (*dec_emit_fn)(void *user, const char *text, float freq_hz, float snr_db, int quality, int aux);
struct dec_io { dec_emit_fn emit; void *user; };

/* host tests only: a printf-like trace (0 in the firmware) */
extern void (*dd_debug)(const char *fmt, ...);
/* ---- math (dg_dec_util.c): float, no libm */
float dd_sinf(float x);
float dd_cosf(float x);
float dd_atan2f(float y, float x);          /* abs error < 1e-4 rad */
float dd_sqrtf(float x);
float dd_log10f(float x);                   /* x > 0 */
float dd_expf(float x);
static inline float dd_absf(float x) { return x < 0 ? -x : x; }
/* in place complex FFT (re, im interleaved), n a power of two <= 4096; tw = dd_fft_tw(n) table of n floats */
void  dd_fft_tw(float *tw, int n);
void  dd_fft(float *z, int n, const float *tw);
static inline uint32_t dd_gray(uint32_t b) { return b ^ (b >> 1); }
static inline uint32_t dd_ungray(uint32_t g) { g ^= g >> 16; g ^= g >> 8; g ^= g >> 4; g ^= g >> 2; g ^= g >> 1; return g; }

/* ---- text line assembly for keyboard modes: characters in, lines out (on CR / LF, at 39 characters - broken at the last
 * space when there is one - or after `idle` samples without a character: dd_text_tick) */
struct dd_text {
    char     b[40];
    int      n;
    uint32_t idle, idle_max;
    float    freq, snr;
    int      quality;
};
void dd_text_init(struct dd_text *t, uint32_t idle_samples);
void dd_text_put(struct dd_text *t, const struct dec_io *io, int ch, float freq, float snr, int quality);
void dd_text_tick(struct dd_text *t, const struct dec_io *io, uint32_t nsamples);
void dd_text_flush(struct dd_text *t, const struct dec_io *io);

/* ---- dec_fsk.c: the FSK bit demodulator and the FM discriminator of the binary FSK decoders */
typedef void (*dec_bit_fn)(void *user, int bit, float soft);  /* bit 1 = the frequency above the centre */
#define FSK_BOX_MAX 64
struct fskdem {
    float fs, spb, inc, mix, mph, gain;
    int   box, bi, nsum;
    float bre[FSK_BOX_MAX], bim[FSK_BOX_MAX], sre, sim, pre, pim;
    float clk, acc, lastf, level, th, zc_clk, mid, tw, tph;
    float b2r[FSK_BOX_MAX], b2i[FSK_BOX_MAX], s2r, s2i;
    int   tone, lock, far;
    int   armed;
    uint32_t bits;
    dec_bit_fn bit; void *user;
};
/* fc: the centre between the two tones (real input; 0 for fskdem_cplx at baseband); box_bits: the low pass length in bits */
void  fskdem_init(struct fskdem *d, float fs, float fc, float baud, float box_bits, dec_bit_fn bit, void *user);
void  fskdem_dev(struct fskdem *d, float dev_hz);           /* the tones at +-dev_hz: the DPLL's crossing hysteresis (half of it) */
void  fskdem_real(struct fskdem *d, float x);
void  fskdem_cplx(struct fskdem *d, float re, float im);
struct fmdisc { float pre, pim; };
float fmdisc(struct fmdisc *m, float re, float im);         /* Hz */

/* ---- the decoders. sub: see each file */
/* dec_olivia.c: Olivia / Contestia (fldigi compatible). sub = submode 0..4: 8/250, 16/500, 32/1000, 8/500, 16/1000; bit 4 =
 * Contestia. Centre 1500 Hz audio, searched +-DEC_OLIVIA_SEARCH Hz. */
#define DEC_OLIVIA_SEARCH 200
uint32_t olivia_bytes(int sub);
int      olivia_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io);
void     olivia_audio(void *st, const int16_t *x, uint32_t n);
/* dec_mfsk.c: MFSK16 (sub 0) / MFSK32 (sub 1), fldigi compatible; centre 1500 Hz, searched +-DEC_MFSK_SEARCH Hz */
#define DEC_MFSK_SEARCH 200
extern const uint16_t dd_mfsk_varicode[256];
uint32_t mfsk_bytes(int sub);
int      mfsk_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io);
void     mfsk_audio(void *st, const int16_t *x, uint32_t n);
/* dec_dsc.c: DSC (ITU-R M.493). sub 0 = MF/HF: USB audio, 100 Bd, 1615 / 1785 Hz (the dial 1.7 kHz below the assigned frequency);
 * sub 1 = VHF channel 70: the FM channel's IQ (FM discriminator), 1200 Bd AFSK 1300 / 2100 Hz */
uint32_t dsc_bytes(int sub);
int      dsc_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io);
void     dsc_audio(void *st, const int16_t *x, uint32_t n);
void     dsc_iq(void *st, const int32_t *iq, uint32_t npairs);
/* dec_pocsag.c: POCSAG from the FM channel's IQ. sub 0 = 512, 1200 and 2400 Bd at once, 1 / 2 / 3 = only 512 / 1200 / 2400 */
uint32_t pocsag_bytes(int sub);
int      pocsag_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io);
void     pocsag_audio(void *st, const int16_t *x, uint32_t n);
void     pocsag_iq(void *st, const int32_t *iq, uint32_t npairs);
/* dec_ax25.c: AX.25 1200 Bd AFSK from the FM channel's IQ (packet, APRS, satellite AX.25 telemetry); the Doppler offset shown */
uint32_t ax25_bytes(int sub);
int      ax25_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io);
void     ax25_audio(void *st, const int16_t *x, uint32_t n);
void     ax25_iq(void *st, const int32_t *iq, uint32_t npairs);
#endif
