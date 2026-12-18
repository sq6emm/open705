/* dvbs.h - DVB-S (ETSI EN 300 421) modem for open705: reduced-bandwidth DATV ("RB-TV") receive and transmit coding.
 * Copyright (C) 2026 SQ6EMM and the open705 contributors.  GPL-3.0-or-later.  Own code, written from the standard;
 * nothing is ported from leandvb, GNU Radio or any other program.
 *
 * Receive (dvbs_rx.c): complex baseband IQ (int8 or int16, I first) at fs -> 188-byte transport-stream packets.
 *   fs / symbol rate ("sps") may be any ratio from 1.25 to 8 (125 kS/s at 192 kS/s and 250 kS/s at 384 kS/s are 1.536).
 *   Chain: power-of-two input scaling, NCO mixer (carrier correction), root-raised-cosine (roll-off 0.35) matched filter
 *   as a 64-phase polyphase interpolator giving 2 samples per symbol, Gardner timing loop, symbol AGC, three-stage
 *   fourth-power frequency estimate (carrier within +-10 % of the symbol rate), decision-directed QPSK phase loop,
 *   4-bit soft decisions, depuncture, Viterbi K = 7 (171, 133), search over code rate (DVBS_RAUTO) / puncture phase /
 *   90 degree rotation / spectrum inversion with the MPEG sync bytes as the criterion (180 degrees = inverted data
 *   is resolved from the sync bytes), convolutional deinterleaver I = 12 M = 17, RS(204,188) t = 8, energy-dispersal
 *   removal.  All state is in dvbs_rx_t (no heap, no libm: usable freestanding); the sample-rate path is integer and
 *   gives the same result on the host and on the target.
 * Transmit (dvbs_tx.c): TS packets -> energy dispersal -> RS -> interleaver -> convolutional code + puncturing ->
 *   QPSK symbols as 2-bit values (dvbs_tx_symbols), and separately a floating-point RRC shaper / resampler to any
 *   sample rate (dvbs_shaper_*, for test signals; it uses libm and is host / test code).
 * Limits: QPSK only (DVB-S, not DVB-S2); roll-off fixed at 0.35; a 90 degree cycle slip of the phase loop costs a
 *   re-search (about 25 packets); one instance decodes one carrier. */
#ifndef DVBS_H
#define DVBS_H
#include <stdint.h>

#define DVBS_TS_LEN   188
#define DVBS_RS_LEN   204

typedef enum { DVBS_R12 = 0, DVBS_R23, DVBS_R34, DVBS_R56, DVBS_R78, DVBS_RAUTO } dvbs_rate_t;

/* ---- FEC building blocks (dvbs_fec.c) ---- */
void dvbs_rs_encode(const uint8_t msg[DVBS_TS_LEN], uint8_t cw[DVBS_RS_LEN]);
int  dvbs_rs_decode(uint8_t cw[DVBS_RS_LEN]);        /* corrects in place; returns bytes corrected 0..8, -1 = uncorrectable */
const uint8_t *dvbs_prbs(void);                      /* the 1503 bytes of the energy-dispersal sequence (after the inverted sync) */
#define DVBS_PRBS_LEN 1503

typedef struct { uint8_t cell[1122]; uint16_t pos[12]; uint8_t br, deint; } dvbs_ilv_t;
void    dvbs_ilv_init(dvbs_ilv_t *v, int deinterleave);
uint8_t dvbs_ilv_byte(dvbs_ilv_t *v, uint8_t in);    /* first byte after init goes through branch 0 (the sync byte) */

/* convolutional encoder step: state = the previous 6 input bits (bit 0 newest); returns X << 1 | Y */
unsigned dvbs_conv_step(unsigned *state, unsigned bit);
typedef struct { uint8_t n; uint8_t px[7], py[7]; } dvbs_punct_t;    /* n trellis steps per period; which of X / Y is sent */
const dvbs_punct_t *dvbs_punct(dvbs_rate_t r);

#define DVBS_VIT_TB   160                             /* traceback depth (steps) */
#define DVBS_VIT_BL   96                              /* decoded bits delivered per traceback */
#define DVBS_VIT_N    (DVBS_VIT_TB + DVBS_VIT_BL)
typedef struct {
    uint8_t metric[64] __attribute__((aligned(16)));
    uint8_t dec[DVBS_VIT_N][64] __attribute__((aligned(16)));
    uint8_t hard[DVBS_VIT_N];                         /* per step: bit 0 X hard, bit 1 Y hard, bit 2 X sent, bit 3 Y sent */
    uint16_t wi, fill, odd;
    uint32_t ber_bits, ber_errs;                      /* channel bits compared with the re-encoded decision / differing */
} dvbs_vit_t;
void dvbs_vit_init(dvbs_vit_t *v);
/* one trellis step. ux, uy = soft values 0..15 (15 = surely a one), ex, ey = 15 if the bit was sent, 0 if punctured (u = 0 then).
 * Returns 0, or DVBS_VIT_BL when it wrote that many decoded bits (0 / 1) to out[]. */
int  dvbs_vit_step(dvbs_vit_t *v, unsigned ux, unsigned ex, unsigned uy, unsigned ey, uint8_t *out);

/* ---- transmit coding (dvbs_tx.c) ---- */
typedef struct {
    dvbs_ilv_t ilv; uint8_t rate, group, pstep, have, pend;
    unsigned cstate;
} dvbs_tx_t;
void dvbs_tx_init(dvbs_tx_t *t, dvbs_rate_t rate);
#define DVBS_TX_MAXSYM 1640
/* one TS packet (ts[0] = 0x47) -> QPSK symbols, each 0..3 = I bit << 1 | Q bit, bit 0 -> +1/sqrt2, bit 1 -> -1/sqrt2
 * (EN 300 421 figure 5).  Returns the number of symbols written (<= DVBS_TX_MAXSYM; it varies by one with the puncturing). */
int  dvbs_tx_symbols(dvbs_tx_t *t, const uint8_t ts[DVBS_TS_LEN], uint8_t *sym);

/* RRC shaper + resampler (float, libm): symbols -> complex samples at fs, mean power 1 */
#define DVBS_SH_SPAN 8                                /* symbols each side */
typedef struct { double sps, t, alpha; float hi[2 * DVBS_SH_SPAN], hq[2 * DVBS_SH_SPAN]; int w; } dvbs_shaper_t;
void dvbs_shaper_init(dvbs_shaper_t *s, double fs, double symrate, double rolloff, double t0);   /* t0 = 0..1 start phase (symbols) */
int  dvbs_shaper_run(dvbs_shaper_t *s, const uint8_t *sym, int nsym, float *iq, int cap);       /* returns complex samples written */

/* ---- receive (dvbs_rx.c) ---- */
/* corrected: bytes corrected by the RS decoder 0..8, or -1 = uncorrectable (the packet is delivered with the
 * transport_error_indicator set) */
typedef void (*dvbs_ts_cb)(void *user, const uint8_t ts[DVBS_TS_LEN], int corrected);

#define DVBS_LOCK_TIMING  1u       /* timing / AGC settled, frequency estimate running or done */
#define DVBS_LOCK_CARRIER 2u       /* phase loop closed */
#define DVBS_LOCK_SYNC    4u       /* code rate / phase found, MPEG sync bytes tracked */
#define DVBS_LOCK_TS      8u       /* deinterleaver full, scrambler phase known: packets are delivered */
typedef struct {
    uint32_t lock;                 /* DVBS_LOCK_* */
    dvbs_rate_t rate;              /* code rate in use (the one found with DVBS_RAUTO) */
    uint8_t  rot90, inverted_iq, inverted_data;
    float    mer_db;               /* modulation error ratio estimate (from the symbol moments; saturates near 30 dB) */
    float    ber_in;               /* channel bit error ratio at the Viterbi input (hard decisions against the re-encoded output) */
    float    carrier_hz;           /* correction applied by the mixer = the carrier offset of the input */
    float    timing_ppm;           /* symbol clock offset against fs */
    uint32_t packets, corrected_bytes, uncorrectable, relocks;
    uint32_t symbols;
} dvbs_stats_t;

#define DVBS_MF_MAXTAPS 64
#define DVBS_MF_PHASES  64
typedef struct dvbs_rx {
    /* configuration */
    uint32_t fs, symrate; dvbs_ts_cb cb; void *user; uint8_t rate_cfg;
    /* input scaling + mixer */
    int8_t sh; uint8_t sh_set; uint32_t lvl_acc, lvl_n;
    uint32_t ph, dph;
    /* matched filter / interpolator */
    uint16_t nt, wp;
    int32_t tper, tper0, td;                         /* Q24 samples: half-symbol period (with the loop integrator), nominal, time to the next strobe */
    uint8_t half;
    int16_t bi[2 * DVBS_MF_MAXTAPS] __attribute__((aligned(16))), bq[2 * DVBS_MF_MAXTAPS] __attribute__((aligned(16)));
    int16_t h[DVBS_MF_PHASES][DVBS_MF_MAXTAPS] __attribute__((aligned(16)));
    int16_t nco[1024];
    /* symbol rate */
    float g, zpi, zpq, zmi, zmq, m1, m2;
    float pll_kp, pll_ki, tkp, tki;
    uint8_t stage; uint32_t stage_n;
    float wri[16], wrq[16]; uint8_t wn; float fai, faq;
    /* decoder */
    uint8_t rate, rot, conj, softq[8], nsoft, pstep, skip, trial;
    uint32_t trial_bits, lost_n;
    dvbs_vit_t vit;
    uint8_t hist[1632], hb[1632]; uint16_t bitpos; uint8_t sr;
    uint8_t synced, inv, nbit, cur, badsync, deint_fill, group, group_ok, rsfail;
    uint16_t bytepos;
    dvbs_ilv_t ilv; uint8_t pkt[DVBS_RS_LEN];
    dvbs_stats_t st;
} dvbs_rx_t;

/* rate = the code rate, or DVBS_RAUTO to search it.  Returns 0, or -1 if fs / symrate is outside 1.25 .. 8. */
int  dvbs_rx_init(dvbs_rx_t *r, uint32_t fs, uint32_t symrate, dvbs_rate_t rate, dvbs_ts_cb cb, void *user);
void dvbs_rx_s8(dvbs_rx_t *r, const int8_t *iq, uint32_t npairs);
void dvbs_rx_s16(dvbs_rx_t *r, const int16_t *iq, uint32_t npairs);
void dvbs_rx_stats(const dvbs_rx_t *r, dvbs_stats_t *out);
#endif
