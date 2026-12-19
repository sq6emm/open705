/* open705 product firmware - the neural CW reader (main/firmware/dg/cwnn*.c, tools/cwnn/).
 *
 * A port of the network path of the owner's EMMdecoder (emm/nnread.py: own station scan, causal strip normalisation,
 * the reader network, word assembly, the confirmation gate of network-only stations) for ONE 4 kHz audio zone at 8 kS/s,
 * with a small student network distilled for the A9 (tools/cwnn/model.py, weights cwnn_w.c from tools/cwnn/export.py).
 *
 *   8 kS/s s16 -> spectrum (40 ms Hann window, 25 Hz bins, a frame every 20 ms) -> ring of log10 power rows
 *     -> every 2.5 s: scan of the last 8 s for narrow keyed tones 100-3500 Hz (EMM _scan; from 4 s on), every 15 s (5 s in the
 *        first 30 s): the last 30 s for wide keyed
 *        bands (EMM _long: rain scatter, aurora) -> stations (at most CWNN_MAXST)
 *     -> per station: 32-bin strip around its centre -> Norm (EMM nn/features.py) -> network frame by frame (state kept)
 *        -> greedy CTC -> words (short words of E T I A N M dropped) -> held until the station is confirmed (EMM _emit: a
 *        call or locator twice, or call + report / locator + DE / UR in 30 s; or found by 2 scans / 1 long scan and its held
 *        text plausible: 6 characters, a call, a locator or a QSO word - cwnn_cfg_t), then results (digi_result_t, mode DIGI_CW: text = one word + ' ',
 *        freq_hz = station centre, snr_db in 2500 Hz, aux = WPM).
 *
 * Plain C, no allocation, deterministic; built softfp + NEON in the firmware and as is on the host (tools/cwnn/bench). */
#ifndef CWNN_H
#define CWNN_H
#include <stdint.h>
#include "digi.h"

#define CWNN_FS        8000u
#define CWNN_HOP       160u            /* 20 ms */
#define CWNN_WIN       320u            /* 40 ms: bins every 25 Hz */
#define CWNN_NBIN      161u            /* 0 .. 4000 Hz */
#define CWNN_K         32u             /* strip width (bins) */
#define CWNN_RING      1664u           /* frames of log power kept (33 s): the long scan's 30 s window + the 2 s until it is applied */
#define CWNN_MAXST     4u              /* stations read at once */

typedef struct {
    uint32_t max_stations;             /* 1 .. CWNN_MAXST (0 = 2) */
    uint32_t flags;                    /* CWNN_F_* */
    digi_result_fn on_result;
    void    *user;
    /* when a station's words go out (besides EMM's gate: a call / locator twice, or call + report / locator + DE / UR in 30 s):
     * found by narrow_ok scans (0 = CWNN_SEEN_OK) or wide_ok long scans (0 = 1), or a long-scan z >= wide_z (0 = off), and
     * then once its held text has min_chars characters (0 = 6) or a call, a 6-character locator or a QSO word in it */
    uint32_t wide_ok;
    float    wide_z;
    uint32_t narrow_ok;
    uint32_t min_chars;
    uint32_t long_decim;               /* long scan: frames per row, 1 or 2 (0 = the default) */
    uint32_t long_wmask;               /* long scan: band widths used, bit i = 3 5 8 12 16 bins (0 = the default) */
    void   (*on_tones)(void *user, const float *hz, const float *snr, uint32_t n);   /* every narrow tone a scan found (the skimmer channels, dg/cwnn_skim.c) */
    void    *tones_user;
} cwnn_cfg_t;
#define CWNN_F_NO_LONG   1u            /* no wide-band (rain / aurora) scan */
#define CWNN_F_NO_HOLD   2u            /* every word out at once (no confirmation gate; tests) */
#define CWNN_F_HOLD_ALL  4u            /* EMM's gate alone on every station (EMM: network-only stations) */
#define CWNN_F_NO_JUNK   8u            /* keep words of only E T I A N M up to 3 characters (noise reads as those) */
#define CWNN_SEEN_OK     2u

typedef struct cwnn cwnn_t;

uint32_t cwnn_bytes(void);                                       /* memory cwnn_init needs (8-byte aligned) */
int  cwnn_init(void *mem, uint32_t bytes, const cwnn_cfg_t *cfg); /* 0, or DIGI_ERR_ARENA / DIGI_ERR_ARG (bad weights) */
cwnn_t *cwnn_of(void *mem);
void cwnn_feed(cwnn_t *d, const int16_t *x, uint32_t n);         /* audio in (any n); copied to a ring (1 s) */
int  cwnn_step(cwnn_t *d, uint32_t budget);                      /* budget: frames to process (>= 1): DIGI_IDLE / DIGI_BUSY */
void cwnn_flush(cwnn_t *d);                                      /* end of stream: read everything, close the words */

struct cwnn_stat {
    uint32_t frames, net_frames, stations, results, held_words, dropped;
    uint32_t nst;                      /* stations now */
    float    st_hz[CWNN_MAXST];
    float    wpm, snr_db, hz;          /* of the last result */
};
void cwnn_stats(const cwnn_t *d, struct cwnn_stat *s);
int  cwnn_covers(const cwnn_t *d, float hz);                     /* 1 = a station the reader reads is at hz (75 Hz, or inside a wide one) */

/* the network alone (tests: tools/cwnn/test_net.py compares it with PyTorch) */
int  cwnn_net_check(void);             /* 0 = the built-in weights parse */
uint32_t cwnn_net_params(void);
#endif
