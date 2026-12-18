/* open705 - host test signal generators of the continuous decoders (main/firmware/dg/dec_*.c). GPL-3.
 * Generators follow the published specifications / the fldigi transmitters (ported where noted); they are the "known content"
 * side of the TDD tests; the reference decoders in tools/dec2ref (fldigi, multimon-ng, direwolf) cross-check them. */
#ifndef DEC_GEN_H
#define DEC_GEN_H
#include <stdint.h>
#include <stddef.h>

/* a growing float buffer of samples */
struct sig { float *x; size_t n, cap; double fs; };
void   sig_init(struct sig *s, double fs);
void   sig_free(struct sig *s);
void   sig_push(struct sig *s, float v);
void   sig_silence(struct sig *s, double seconds);
/* white Gaussian noise so that the SNR in 2500 Hz is snr_db relative to a signal of rms sig_rms (real audio) */
void   sig_awgn(struct sig *s, double sig_rms, double snr_db, uint32_t seed);
double sig_rms(const struct sig *s, size_t from, size_t to);
void   sig_to_s16(const struct sig *s, int16_t *out, double peak_scale);   /* scale: full-scale fraction of the largest |x| */
int    sig_write_wav(const struct sig *s, const char *path, double peak_scale);

/* Olivia / Contestia (fldigi pj_mfsk.h MFSK_Encoder + MFSK_Modulator): sub as dec_olivia.c; text sent in blocks of bps chars,
 * padded with NUL; centre_hz the band centre */
void gen_olivia(struct sig *s, int sub, const char *text, double centre_hz, uint32_t seed);
/* MFSK16 (sub 0) / MFSK32 (sub 1): fldigi mfsk.cxx transmitter (preamble of zero bits, varicode, K7 r1/2, interleaver, Gray) */
void gen_mfsk(struct sig *s, int sub, const char *text, double centre_hz);

/* ---- binary FSK helpers */
/* continuous-phase FSK of a bit list into s (at s->fs): bit 1 = f1, bit 0 = f0 */
void gen_fsk(struct sig *s, const uint8_t *bits, int n, double baud, double f1, double f0);
/* complex baseband at 12 kS/s (I, Q float pairs) */
struct iqsig { float *x; size_t n, cap; };
void iq_init(struct iqsig *q);
void iq_free(struct iqsig *q);
void iq_silence(struct iqsig *q, double seconds);
/* FM: the audio a (12 kS/s) frequency-modulates a carrier at offset_hz, deviation dev_hz per unit of a, amplitude 1 */
void gen_fm(struct iqsig *q, const struct sig *a, double dev_hz, double offset_hz);
/* complex white noise: carrier-to-noise ratio cnr_db measured in bw_hz (for a carrier of amplitude 1) */
void iq_awgn(struct iqsig *q, double cnr_db, double bw_hz, uint32_t seed);
void iq_to_i32(const struct iqsig *q, int32_t *out, double scale);

/* DSC (ITU-R M.493): the bits of one call - dots dot-pattern bits, phasing, info = format, format, content[], EOS x 3, ECC
 * (DX / RX time diversity); returns the number of bits */
int gen_dsc_bits(uint8_t *bits, int max, int fmt, const int *content, int nc, int eos, int dots);

/* POCSAG (ITU-R M.584): preamble + batches for messages {address, function, text, alpha}; returns the number of bits */
struct pmsg { uint32_t addr; int func; const char *text; int alpha; };
int gen_pocsag_bits(uint8_t *bits, int max, const struct pmsg *m, int nm);
/* AX.25 UI frame (src / dst "CALL-SSID", path "DIGI1,DIGI2" or ""), HDLC + NRZI: tone states (1 = mark 1200 Hz) with nflags
 * flags before; returns the number of states */
int gen_ax25_tones(uint8_t *t, int max, const char *src, const char *dst, const char *path, const char *info, int nflags);
/* NRZ (+-1, bit 1 = -1) at fs, rectangular */
void gen_nrz(struct sig *s, const uint8_t *bits, int n, double baud, int one_is_low);
#endif
