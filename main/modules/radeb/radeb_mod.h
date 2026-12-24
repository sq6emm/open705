/* open705 - module "RADEB": the RADE (FreeDV RADE V1 / V2) cost benchmark for the radio (docs/FREEDV_RADE.md). Its export table.
 * The resident client is main/firmware/fdv/fdvbench.c (`fdv bench rade`): it gives the module the decoder arena, then calls step()
 * once per main-loop pass and times every call with the CPU cycle counter. One item = one piece of the RADE receive / transmit chain,
 * run on its real code (rade_c + Opus 1.6.1, main/rade) with weight arrays of the real shapes filled with pseudo-random values. */
#ifndef RADEB_MOD_H
#define RADEB_MOD_H
#include <stdint.h>

#define RADEB_EXPORTS_VER 1u
#define RADEB_STACK (96u * 1024u)                       /* the calls' own stack, at the start of the arena (Opus: 44 KB frames, radeb.c) */
enum {
    RADEB_FARGAN,       /* FARGAN synthesis of one 10 ms frame (RX, V1 and V2)                                   100 / s */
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
};
#endif
