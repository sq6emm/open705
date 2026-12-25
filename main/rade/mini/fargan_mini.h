/* open705 - the mini-FARGAN (ezDV PR #62: a quarter-width FARGAN for RADE V2) as a second, renamed instance of Opus's dnn/fargan.c
 * (main/rade/mini/fargan_mini.c). Its state type has other sizes than Opus's FARGANState, so callers that also use Opus's own
 * FARGAN see it as an opaque block: fargan_mini_state_bytes() bytes, 16-byte aligned. Weights: main/rade/mini/fargan_mini.bin (an Opus
 * weight blob, tools/rade/fargan_q8.py), used in place - the blob must stay where it is while the state lives. GPL-3.0-or-later. */
#ifndef FARGAN_MINI_H
#define FARGAN_MINI_H
int  fargan_mini_state_bytes(void);
int  fargan_mini_open(void *st, const void *blob, int len);        /* 0, -1 the blob does not match the model */
void fargan_mini_cont(void *st, const float *pcm0, const float *features0);    /* as fargan_cont: 320 samples, 5 feature frames */
void fargan_mini_synthesize(void *st, float *pcm, const float *features);      /* as fargan_synthesize: 160 samples at 16 kHz */
extern const unsigned char fargan_mini_blob[];
extern const int fargan_mini_blob_len;
#endif
