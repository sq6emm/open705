/* digi_deframe.h - receiver for the IF-DSP's IQ stream (ifdsp/CONTRACT.md section 6, format version 1).
 *
 * Input: the 32-bit slots of the serial stream in the order received, one uint32_t per slot in CPU byte order with the
 * first bit received in bit 31 (what a 32-bit read of the SSIF receive register gives; the DMA buffer of such reads).
 * Word-oriented: a byte stream is not accepted.  Any block size, any start word (L or R slot, middle of a group).
 * Output: int32 pairs I, Q - the layout digi_fe_run32() takes without DIGI_FE_F_QI - and what was lost.
 *
 * Formats (contract 6.3):
 *   mode 2: groups of 8 words  HDR A5|seq16|00, INFO 5A|v|mode|flags|00, Q, I, 0, 0, 0, 0   -> 12 000 pairs / s
 *   mode 1 / 3: frames of 2 words  L = Q (bits 31..8) | n,  R = I (bits 31..8) | ~n(7..2) | TX | kind  -> 48 000 pairs / s
 * The format is found from the words (no mode has to be told); a change is reported.
 * No allocation, no libc beyond memcpy / memmove; state = one digi_dfr_t (about 200 bytes).  Main-loop context only.
 *
 * Points where the contract is silent or says two things are marked [open] here and listed in INTEGRATION.md 8. */
#ifndef DIGI_DEFRAME_H
#define DIGI_DEFRAME_H
#include <stdint.h>

/* command words (contract 6.2, 7) and the two replies */
#define DIGI_DFR_CMD_CAP          0x7E000000u                     /* 7E 00 00 00: capability query -> FE 4F vv cc */
#define DIGI_DFR_CMD_QUERY        0x7E01FF00u                     /* 7E 01 FF xx: stream query     -> FE 49 vm sc */
#define DIGI_DFR_CMD_MODE(mm, xx) (0x7E010000u | (((uint32_t)(mm) & 0xFFu) << 8) | ((uint32_t)(xx) & 0xFFu))   /* mm 0..3, xx 0..2 */
#define DIGI_DFR_STREAM_FMT 0u    /* xx: DCX_FMT (SSIF5), the default */
#define DIGI_DFR_STREAM_LAN 1u
#define DIGI_DFR_STREAM_REC 2u

#define DIGI_DFR_CAP_RX       0x01u   /* cc bits of FE 4F vv cc (contract 7) */
#define DIGI_DFR_CAP_TX       0x02u
#define DIGI_DFR_CAP_IQ       0x04u   /* the IQ stream of this file is present */
#define DIGI_DFR_CAP_CONV     0x08u
#define DIGI_DFR_CAP_CCODE    0x10u
#define DIGI_DFR_CAP_TONE     0x20u
#define DIGI_DFR_CAP_DIG_RFG  0x40u
typedef struct { uint8_t version, caps, iq, known_version; } digi_dfr_cap_t;      /* iq = caps bit 2; known_version = (version == 1) */
/* 1 = w is a capability reply FE 4F vv cc (c filled), 0 = it is not (c zeroed) */
int digi_dfr_parse_cap(uint32_t w, digi_dfr_cap_t *c);

typedef struct { uint8_t version, mode, stream, modes; uint32_t fs; } digi_dfr_query_t;   /* modes: bit 0 mode 1, bit 1 mode 2, bit 2 mode 3 */
/* 1 = w is a stream reply FE 49 vm sc with m <= 3 and s <= 2 (q filled; fs = 0 / 48000 / 12000 / 48000), 0 = it is not */
int digi_dfr_parse_query(uint32_t w, digi_dfr_query_t *q);

/* configuration flags */
#define DIGI_DFR_F_LAX           0x0001u  /* mode 2: test only what the contract's rx12() tests (top bytes A5 / 5A, sequence).  Default:
                                           * every defined field must hold: HDR bits 7..0 = 0, INFO bits 7..0 = 0, version 1, mode 2,
                                           * flag bits 15..10 = 0, words 4..7 = 0  [open: the contract defines them, its receiver ignores them] */
#define DIGI_DFR_F_KEEP_SETTLING 0x0002u  /* mode 2: deliver the samples flagged SETTLING (default: skipped, as rx12() says) */
#define DIGI_DFR_F_TX_PASS       0x0004u  /* samples flagged TX are delivered as received  [open: contract 6.5 / 6.7 item 6] */
#define DIGI_DFR_F_TX_DROP       0x0008u  /* samples flagged TX are not delivered and are counted as lost.  Default (neither flag):
                                           * delivered as zeros, so the sample count keeps the time */
#define DIGI_DFR_F_RELOCK_FRESH  0x0010u  /* a new lock forgets the old sequence number (rx12() does that).  Default: the loss across
                                           * the search is counted from the sequence numbers (the contract's text)  [open: the two differ] */
#define DIGI_DFR_F_NO_RESTART    0x0020u  /* mode 2: do not treat "SETTLING set, sequence < 20, not the successor" as a stream restart;
                                           * the sequence rule alone decides (repeat / loss)  [open: a restart is not described for the receiver] */
#define DIGI_DFR_F_TAG_ONLY      0x0080u  /* modes 1 / 3: while locked a frame is good when its tag check holds, nothing else (the contract's
                                           * rule, tools/iqcheck.py).  Default: it must also be the successor of the last good frame, or be
                                           * followed by its own successor (a gap is believed only when the next frame confirms it); a frame
                                           * that is neither counts as a tag error.  Reason: after one slipped word 3 of 4 misaligned pairs
                                           * pass the tag check, and with the tag check alone the lock is never given up
                                           * [open: the contract has no rule for losing the lock in modes 1 / 3] */
#define DIGI_DFR_F_RJ24          0x0040u  /* the receiver delivers 24-bit data right-justified (bits 23..0): every word is shifted left by 8
                                           * first.  Mode 2 only then (the tags of modes 1 / 3 are in the bits such a receiver drops) */

typedef struct {
    uint16_t flags;        /* DIGI_DFR_F_* */
    uint8_t  modes;        /* formats accepted, the mask of the FE 49 reply: bit 0 mode 1, bit 1 mode 2, bit 2 mode 3; 0 = all */
    uint8_t  bad_max;      /* modes 1 / 3: consecutive bad frames that end the lock; 0 = 4
                            * [open: the contract gives no rule; 4 is what tools/iqcheck.py uses] */
} digi_dfr_cfg_t;

typedef struct {
    uint32_t frames;         /* pairs delivered */
    uint32_t lost;           /* pairs reported missing (sum of out.lost) */
    uint32_t locks;          /* times a lock was found */
    uint32_t sync_losses;    /* times a lock was lost */
    uint32_t restarts;       /* stream restarts seen (mode 2) or re-locks whose gap cannot be counted */
    uint32_t format_changes; /* changes of the format of the delivered pairs (not the first one) */
    uint32_t repeats;        /* groups / frames dropped as repeats (mode 2: sequence step 0 or >= 0x8000; modes 1 / 3: step 0) */
    uint32_t hdr_errors;     /* mode 2: groups with the markers but a field that fails the validation (ends the lock) */
    uint32_t tag_errors;     /* modes 1 / 3: frames failing the tag check while locked */
    uint32_t tx_frames;      /* pairs flagged TX (zeroed, passed or dropped) */
    uint32_t settling;       /* mode 2 pairs flagged SETTLING (skipped or passed) */
    uint32_t ignored;        /* pairs of a format that cfg.modes excludes */
    uint32_t skipped_words;  /* words passed over while searching (the frames counted in tag_errors are not in here) */
} digi_dfr_stats_t;

#define DIGI_DFR_HOLD 24u    /* words examined for a lock = the most that is held between two calls */
typedef struct {
    digi_dfr_cfg_t cfg;
    uint32_t hold[DIGI_DFR_HOLD];
    uint8_t  nhold;
    uint8_t  locked;         /* 0 searching, else the format locked onto: 1 / 3 = frames of 2 words, 2 = groups of 8 words */
    uint8_t  mode;           /* format of the last pair delivered: 0 none yet, 1, 2, 3 */
    uint8_t  have_last;      /* last holds a sequence value of `last_kind` */
    uint8_t  last_kind;      /* format whose sequence value `last` is: 1 / 3 = 8-bit frame counter, 2 = 16-bit group sequence */
    uint8_t  bad;            /* consecutive tag errors */
    uint8_t  relock;         /* the next good frame / group is the first after a search */
    uint8_t  pend_ev;        /* events of words already consumed, reported with the next pair delivered */
    uint16_t last;
    uint16_t rem;            /* remainder of digi_dfr_lost_audio(), in units of 1/6 audio sample */
    uint32_t since;          /* words since the last good frame / group (saturating): a re-lock after more than the
                              * sequence can count (mode 2: 8 x 0x7FFF words, modes 1 / 3: 2 x 255) is a restart */
    digi_dfr_stats_t stats;
} digi_dfr_t;

/* events of one digi_dfr_feed() call (bit mask) */
#define DIGI_DFR_EV_LOCK     0x01u   /* a lock was found */
#define DIGI_DFR_EV_UNLOCK   0x02u   /* the lock was lost (a word slipped, garbage): searching again */
#define DIGI_DFR_EV_LOST     0x04u   /* out.lost pairs are missing in front of the pairs of this call */
#define DIGI_DFR_EV_RESTART  0x08u   /* the stream started again or a gap cannot be counted: the time of the pairs of this call is
                                      * not known from the sample count - set the decoders' time again (digi_pdec_set_time) */
#define DIGI_DFR_EV_FORMAT   0x10u   /* the pairs of this call have another format than the ones before: init the front end again;
                                      * every mode word restarts the stream (contract 6.2), so the time is unknown as with RESTART */
#define DIGI_DFR_EV_TX       0x20u   /* at least one pair of this call was flagged TX */

typedef struct {
    uint32_t nframes;    /* pairs written to iq[] */
    uint32_t lost;       /* pairs missing BEFORE iq[0] of this call (at the rate of `mode`) */
    uint32_t events;     /* DIGI_DFR_EV_* */
    uint32_t fs;         /* rate of the pairs of this call: 12000 or 48000; 0 = none delivered and none lost */
    uint8_t  mode;       /* their format 1 / 2 / 3 (a call without pairs: the format of the lost ones); 0 = neither */
    uint16_t seq;        /* sequence value of the last pair delivered (mode 2: 16 bit, modes 1 / 3: 8 bit) */
} digi_dfr_out_t;

void digi_dfr_init(digi_dfr_t *d, const digi_dfr_cfg_t *cfg);      /* cfg 0 = all defaults */

/* Take words from w[0..nwords).  Writes at most max_frames pairs (I, Q) to iq (which must not overlap w) and fills *o.
 * Returns the number of words taken (<= nwords).  It returns before the end of the block when iq is full, or when
 * a loss, a restart or a format change lies in front of the next pair while pairs were already written in this
 * call - so out.lost / RESTART / FORMAT always refer to the first pair of a call, and all pairs of one call have one
 * format.  Call again with the rest until the return value equals what was offered (a loop: see INTEGRATION.md 5).
 * The result does not depend on how the stream is cut into blocks.  max_frames >= nwords / 2 + 12 never fills up
 * (max_frames 0: the call stops in front of the first pair, so it must be >= 1 for the loop to progress).
 * A loss of pairs that are not followed by a delivered pair in the same call is reported with nframes 0.
 * Pairs skipped as SETTLING are not counted as lost (they follow a restart, which carries EV_RESTART);
 * pairs dropped by DIGI_DFR_F_TX_DROP are. */
uint32_t digi_dfr_feed(digi_dfr_t *d, const uint32_t *w, uint32_t nwords, int32_t *iq, uint32_t max_frames, digi_dfr_out_t *o);

/* out.lost of a call converted to 8 kS/s audio samples for digi_pdec_drop() / digi_cw / the LF decoders' own counts:
 * lost * 2 / 3 (mode 2) or lost / 6 (modes 1, 3), the remainder carried to the next call (cleared by a format change). */
uint32_t digi_dfr_lost_audio(digi_dfr_t *d, const digi_dfr_out_t *o);

/* forget the lock and the held words (call it after sending a mode word); cfg and stats stay, the next pair carries
 * EV_RESTART (or EV_FORMAT) when pairs were delivered before */
void digi_dfr_reset(digi_dfr_t *d);
#endif
