/* open705 - RADE V2 receive as the loadable module "RADE" (docs/RADE.md): its export table. Client: main/firmware/fdv/rade.c. */
#ifndef RADE_MOD_H
#define RADE_MOD_H
#include <stdint.h>
#define RADE_EXPORTS_VER 1u
#define RADE_VOICE_N     160                     /* samples of one voice frame (10 ms, 16 kS/s) */
#define RADE_FRAMES      4                       /* voice frames of one decoded vector (40 ms) */
struct rade_exports {
    uint32_t ver;
    uint32_t state_bytes;                        /* of the block open() gets (16-byte aligned) */
    uint32_t weight_bytes;                       /* the RADEW pack */
    int  (*open)(void *st, const void *weights); /* 0, or < 0: the weights are not the ones this module was made for (~20 ms: reads all) */
    int  (*nin)(void *st);                       /* input samples of the next demod() */
    int  (*demod)(void *st, const int16_t *x);   /* nin real samples at 8 kS/s; 1 = a vector for decode(), 2 = end of over (flags) */
    void (*decode)(void *st);                    /* the vector -> RADE_FRAMES feature frames */
    void (*voice)(void *st, int k, int16_t *pcm);/* feature frame k -> RADE_VOICE_N samples (FARGAN), k in order */
    int  (*sync)(void *st);
    void (*preload)(int on);                     /* the weight kernel with / without cache preloading (the same results) */
    uint32_t (*memread)(const void *p, uint32_t n, int pld);   /* reads n bytes (the memory speed test) */
};
#endif
