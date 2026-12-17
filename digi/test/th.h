/* th.h - host test harness: RNG, scenes (signals + AWGN at a stated SNR), runner, checks.  Host only (libc/libm). */
#ifndef TH_H
#define TH_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "digi.h"

typedef struct { uint64_t s[2]; int have; double spare; } th_rng_t;
void   th_seed(th_rng_t *r, uint64_t seed);
double th_uniform(th_rng_t *r);                  /* [0, 1) */
double th_gauss(th_rng_t *r);                    /* N(0, 1) */

/* A scene: float samples at the input rate fs (real, or I/Q interleaved).  sigma = noise RMS per component. */
typedef struct { float *x; uint32_t n; double fs, sigma; int iq; } th_scene_t;
void   th_scene_init(th_scene_t *s, double fs, double seconds, int iq, double sigma);
void   th_scene_free(th_scene_t *s);
/* amplitude of a constant-envelope signal for snr_db in 2500 Hz against the scene's noise */
double th_amp(const th_scene_t *s, double snr_db);
/* add a transmission starting t0 seconds into the scene, tone 0 at f0 (audio; IQ scenes: offset from centre) */
int    th_scene_add(th_scene_t *s, const digi_txmsg_t *m, double f0, double t0, double snr_db);
void   th_scene_add_tone(th_scene_t *s, double f, double amp, double t0, double t1);
void   th_scene_noise(th_scene_t *s, th_rng_t *r);
/* s16 copy (I/Q interleaved for iq scenes); caller frees */
int16_t *th_scene_s16(const th_scene_t *s, uint32_t *clipped);

typedef struct { digi_result_t r[128]; int n; } th_results_t;
void   th_collect(void *user, const digi_result_t *r);
int    th_find(const th_results_t *res, const char *text);       /* index or -1 */
/* feed a scene through the front end into a period decoder in 50 ms blocks, calling step(budget) `steps` times
 * per block, then step until idle.  Returns the number of step() calls that did work. */
uint32_t th_run(const th_scene_t *s, digi_in_t in, float center_hz, digi_pdec_t *d, uint32_t budget, int steps);
/* front end only: scene -> 8 kS/s s16 (caller frees) */
int16_t *th_fe(const th_scene_t *s, digi_in_t in, float center_hz, uint32_t *nout);

/* 16-bit PCM WAV reader (mono or first channel); returns samples (caller frees) or NULL */
int16_t *th_wav_read(const char *path, uint32_t *rate, uint32_t *n);
int      th_wav_write(const char *path, const int16_t *x, uint32_t n, uint32_t rate);

extern int th_fail, th_pass;
#define CHECK(cond, ...) do { if (cond) th_pass++; else { th_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
int th_summary(const char *name);                /* prints the totals, returns the exit code */
double th_now(void);                             /* seconds, monotonic */
#endif
