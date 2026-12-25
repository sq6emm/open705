/* open705 - module "RADEB": the RADE (FreeDV RADE V1 / V2) cost benchmark for the radio (docs/FREEDV_RADE.md). Its export table.
 * The resident client is main/firmware/fdv/fdvbench.c (`fdv bench rade`): it gives the module the decoder arena, then calls step()
 * once per main-loop pass and times every call with the CPU cycle counter. One item = one piece of the RADE receive / transmit chain,
 * run on its real code (rade_c + Opus 1.6.1, main/rade) with weight arrays of the real shapes filled with pseudo-random values - except
 * the mini-FARGAN (ezDV PR #62), which runs on its real int8 weights (main/rade/mini).
 * Exports version 2 (20261225): the item list and the chains (sums of items) come from the module, not the resident client. */
#ifndef RADEB_MOD_H
#define RADEB_MOD_H
#include <stdint.h>

#define RADEB_EXPORTS_VER 2u
#define RADEB_MAXITEMS 16u                              /* the client's tables; the module has nitems() <= this */
#define RADEB_STACK (96u * 1024u)                       /* the calls' own stack, at the start of the arena (Opus: 44 KB frames, radeb.c) */
#define RADEB_STACK_RX2 (32u * 1024u)                  /* the V2 receiver items: rade_rx_v2_process + the V2 decoder (14 KB) */
enum {
    RADEB_FARGAN,       /* FARGAN synthesis of one 10 ms frame (RX, V1 and V2), Opus's full model                 100 / s */
    RADEB_DEC1,         /* the RADE V1 neural decoder, one latent = 40 ms                                        25 / s */
    RADEB_SYNC1,        /* the RADE V1 receiver's modem work in sync, one modem frame = 120 ms: RX band-pass, fine timing / frequency,
                           pilot check + noise update, frequency correction, OFDM demodulation (rade_rx.c's sync branch)  8.33 / s */
    RADEB_ACQ1,         /* the RADE V1 acquisition search (rade_acq_detect_pilots), 1/16 of a modem frame's timing range per call
                           (the call is linear in that range; a whole one would hold the main loop for too long)  133.3 / s */
    RADEB_DEC2,         /* the RADE V2 neural decoder, one latent = 40 ms                                        25 / s */
    RADEB_LPCNET,       /* LPCNet feature analysis of one 10 ms frame (TX, V1 and V2)                             100 / s */
    RADEB_ENC1,         /* the RADE V1 neural encoder, 4 feature frames = 40 ms                                   25 / s */
    RADEB_MOD1,         /* the RADE V1 OFDM modulator, one modem frame = 120 ms                                   8.33 / s */
    RADEB_ENC2,         /* the RADE V2 neural encoder, 40 ms                                                      25 / s */
    /* 20261225 (phase 2) */
    RADEB_FARGANM,      /* the mini-FARGAN (ezDV PR #62, quarter width, real int8 weights), one 10 ms frame       100 / s */
    RADEB_RX2,          /* the whole RADE V2 receiver in sync (rade_rx_v2_process: band-pass, AGC, CP autocorrelation, wrong-carrier
                           detector, timing / frequency, demodulation, frame-sync net, and the decoder on every other symbol),
                           one 20 ms symbol of a V2 modem signal made by the module (smooth latents)            50 / s */
    RADEB_RX2S,         /* the same receiver searching (noise in)                                                  50 / s */
    RADEB_TX2,          /* the whole RADE V2 transmitter (rade_tx_v2_process: encoder, OFDM, TX band-pass), 40 ms 25 / s */
    RADEB_NITEMS
};
struct radeb_exports {
    uint32_t ver;                                               /* RADEB_EXPORTS_VER */
    const char *(*name)(int item);
    uint32_t (*rate_milli)(int item);                           /* calls per second of signal x 1000 */
    /* set an item up in [arena, arena + bytes) (weights, state, signal): 0, -1 = the arena is too small (*need = bytes it needs), -2 */
    int  (*open)(int item, int int8, void *arena, uint32_t bytes, uint32_t *need);
    void (*step)(void);                                         /* one call of the item (main loop) */
    uint32_t (*check)(void);                                    /* a checksum of the item's last output (not NaN / not all zero) */
    uint32_t (*stack_used)(void);                               /* the deepest the item's calls went on their stack, bytes */
    int  (*nitems)(void);                                       /* RADEB_NITEMS */
    /* chain c (0..): its name, up to 4 items (255 = none) whose CPU shares add up to it; 0 past the last chain */
    const char *(*chain)(int c, uint8_t it[4]);
    int  (*ready)(void);                                        /* 1 = the item is in the state it is measured in (V2 RX: in sync);
                                                                   the client calls step() untimed until then */
};
#endif
