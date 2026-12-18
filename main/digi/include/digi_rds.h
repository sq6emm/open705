/* digi_rds.h - RDS (Radio Data System, IEC 62106 / EN 50067) decoder for FM broadcast (open705, 20261218).
 *
 * Input: the RDS subcarrier at complex baseband, interleaved int32 (I, Q), 12 kS/s: in WFM our FPGA (OWN19, fpga/rtl/wfm_rx.v)
 * mixes the discriminator output (MPX) with 57 kHz and puts the result on DFR_RXIF in place of the receiver IQ, and the IF-DSP's
 * IQ stream mode 2 (12 kS/s, dsp/src/iqout.inc) brings it to the CPU. 57 kHz is at 0 Hz; the carrier phase, a small frequency
 * error (a few Hz), the scale and the sign of Q (a mirrored spectrum) do not matter.
 *
 * Chain (DESIGN in digi_rds.c): low pass (2.6 kHz, 49 taps) -> bi-phase matched filter (running half-bit sums) -> symbol timing
 * from the energy of the matched filter over 16 phases of the bit (1187.5 bit/s = 19 / 192 of the sample rate) -> differential
 * detection Re(y_k conj(y_k-1)) (no carrier recovery: RDS is differentially coded) -> block sync on the (26, 16) code with the
 * offset words A, B, C, C', D -> groups (only blocks without error are used; no error correction, so no wrong characters
 * from a mis-correction) -> PI, PTY, TP, TA, MS, PS (0A / 0B), RadioText (2A / 2B), clock time (4A).
 *
 * The library has no libm and no malloc; the instance is plain memory. Licence: GPL-3.0-or-later. */
#ifndef DIGI_RDS_H
#define DIGI_RDS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DIGI_RDS_FS      12000u     /* input pairs per second */
#define DIGI_RDS_NTAP    49
#define DIGI_RDS_NBIN    16

typedef struct {
    uint8_t  sync;              /* 1 = block sync held */
    uint8_t  have_pi;           /* PI confirmed (two equal PI codes in a row) */
    uint16_t pi;                /* programme identification */
    uint8_t  have_pty, pty, tp, ta, ms;
    char     ps[9];             /* programme service name, 8 characters (the last complete one, else what came so far; ' ' = not yet) */
    uint8_t  ps_full;           /* ps holds a name of which all four segments came in one cycle */
    char     rt[65];            /* RadioText up to the 0x0D end mark, 64 characters at most (2B: 32), NUL terminated, trailing spaces cut */
    uint8_t  rt_ab;             /* the A/B flag of the text in rt */
    uint16_t rt_seen;           /* segments of rt received (bit k = characters 4k..4k+3 in 2A, 2k..2k+1 in 2B) */
    uint8_t  ct_valid;          /* clock time received (4A) */
    uint16_t ct_year;           /* UTC date and time of the last 4A group (the minute it began) */
    uint8_t  ct_month, ct_day, ct_hour, ct_min;
    int8_t   ct_offset;         /* local time offset in half hours (-24..+24) */
    uint32_t ct_count;
    uint32_t bits, groups, blocks_ok, blocks_bad, syncs, ps_names, rt_texts;
    uint32_t gtype[32];         /* groups by type: index 2 x type + version (0A = 0, 0B = 1, 2A = 4 ...) */
    float    level_db;          /* matched-filter energy at the chosen phase (dB, arbitrary reference) */
    float    eye_db;            /* best phase against the worst phase of the bit (dB): ~3 dB and more = an RDS signal, ~0 = noise */
} digi_rds_info_t;

/* one decoded group, for a caller that wants more (blocks A..D, ok bit k = block k had no error; C' is block 2 with cp = 1) */
typedef struct { uint16_t blk[4]; uint8_t ok, cp; } digi_rds_group_t;
typedef void (*digi_rds_group_fn)(void *user, const digi_rds_group_t *g);

typedef struct digi_rds {
    /* front end */
    float h[DIGI_RDS_NTAP];
    float dl[2 * DIGI_RDS_NTAP][2];
    uint32_t dp;
    float hs[10][2];            /* the last 10 filtered samples (two half bits of 5) */
    uint32_t hp;
    float s1[2], s2[2];         /* running sums: newest half bit, the one before */
    /* timing */
    float ph, theta;            /* bit phase of this sample (0..1); the decision phase */
    float e[DIGI_RDS_NBIN];
    uint8_t theta_set;
    float psi_prev, best_d, best[2], prev[2];
    uint8_t have_prev;
    uint32_t nsamp;
    /* block sync */
    uint32_t reg, nbits, cand_pos[8];
    uint8_t cand_ofs[8], ncand, blk_i, blk_n, cp;
    uint32_t blk_bits;
    uint64_t hist;              /* last 50 blocks: 1 = bad */
    uint8_t hist_n, bad_run;
    uint16_t blk[4];
    uint8_t ok;
    /* group data */
    uint16_t pi_last;
    uint8_t rt_ver, rt_done;     /* the text in rt_buf: 0 = 2A, 1 = 2B, 0xFF = none; complete (counted)  */
    uint32_t settle;             /* samples left without decisions after a gap */
    char ps_buf[8];
    uint8_t ps_seen;
    char rt_buf[64];
    digi_rds_group_fn on_group;
    void *user;
    digi_rds_info_t info;
} digi_rds_t;

void digi_rds_init(digi_rds_t *r, digi_rds_group_fn on_group, void *user);
void digi_rds_feed(digi_rds_t *r, const int32_t *iq, uint32_t npairs);  /* interleaved (I, Q) pairs at 12 kS/s */
void digi_rds_drop(digi_rds_t *r, uint32_t npairs);                     /* pairs lost: the bit timing and the block sync start again */
void digi_rds_forget(digi_rds_t *r);                                    /* a new station (retune): PI, PS, RT, PTY, CT forgotten */
const digi_rds_info_t *digi_rds_info(const digi_rds_t *r);
const char *digi_rds_pty_name(int pty);                                 /* RDS (Europe) programme type, short English name */
uint16_t digi_rds_check(uint16_t info);                                 /* the 10 check bits of a 16-bit word (no offset) */
/* encoder helpers (tests, generators): the 26-bit block of a 16-bit word with offset 0 A, 1 B, 2 C, 3 C', 4 D */
uint32_t digi_rds_block(uint16_t info, int offset);

#ifdef __cplusplus
}
#endif
#endif
