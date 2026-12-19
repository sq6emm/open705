/* SPDX-License-Identifier: GPL-3.0-or-later
 * digi_x.h - the group-3 stream decoders (20261218: M17, radiosondes, SELCAL, ...): one small interface for decoders that run
 * continuously on complex IQ (FM / FSK / PSK signals, the dial = the IQ centre) or on 8 kS/s audio (USB audio tones), each in its
 * own files src/modes/dec_<name>.c, listed in src/modes/dec_x.c.  The firmware glue (main/firmware/dg/dg.c) feeds the running one.
 *
 * IQ input: float pairs I, Q (full scale 1.0 = int32 2^31 of the IF-DSP stream), z = I + jQ, positive frequency = above the dial,
 * at the rate given to init().  Today's stream (IF-DSP mode 2, dsp/CONTRACT.md 6.3.2) is 12 000 pairs/s, flat to +-4.5 kHz, -3 dB at
 * 5.6 kHz.  A wider stream (the bandwidth agent's work) only raises iq_rate: every IQ decoder states the least rate it needs
 * (iq_rate_min) and decodes at any rate >= it that is a multiple of 4000 (it resamples / decimates inside).
 * Lines: digi_result_t (digi.h) through on_result: text = one decoded line (<= 43 characters), mode = DIGI_X, aux = the decoder's
 * own code (frame type ...), quality = its figure of merit, freq_hz = offset from the dial (IQ) or audio frequency, snr_db = in its
 * own bandwidth (stated per decoder), t_ms = 0 (the glue stamps UTC).  Positions (sondes, APRS-like sources): digi_x_pos below.
 * Budget: feed() only stores / does O(n) filtering; step(budget_us) does the rest and returns within the budget (DIGI_IDLE / BUSY). */
#ifndef DIGI_X_H
#define DIGI_X_H
#include "digi.h"

#define DIGI_X_ARENA_BYTES (1024u * 1024u)   /* the most a stream decoder's instance (state_bytes) may take */
#define DIGI_X_IQ     1u            /* input: complex IQ at iq_rate */
#define DIGI_X_AUDIO  2u            /* input: 8 kS/s real s16 (the digi front end's output: USB audio of the dial) */

/* a position report (sonde / beacon): handed to the map module when there is one (the coordinator connects digi_x_pos_fn) */
typedef struct {
    char     id[16];                /* serial / callsign */
    int32_t  lat_e7, lon_e7;        /* degrees x 1e7 */
    int32_t  alt_dm;                /* altitude, decimetres above MSL */
    int16_t  climb_cms;             /* vertical speed, cm/s */
    int16_t  temp_c10;              /* temperature, 0.1 C (INT16_MIN = none) */
    uint16_t hum_pm;                /* relative humidity, per mille (0xFFFF = none) */
    uint8_t  kind;                  /* enum digi_x_kind */
    uint32_t utc_s;                 /* the report's own time (GPS), 0 = none */
} digi_x_pos_t;
typedef void (*digi_x_pos_fn)(void *user, const digi_x_pos_t *p);

typedef struct {
    digi_result_fn on_result; void *user;     /* decoded lines */
    digi_x_pos_fn  on_pos;    void *pos_user; /* positions (may be 0) */
    uint32_t iq_rate;                          /* IQ pairs / s (IQ decoders) */
    int      sub;                              /* decoder specific (submode / protocol) */
} digi_x_cfg_t;

typedef struct digi_xmode {
    const char *name;               /* short lower-case name: "m17", "rs41", "selcal" */
    uint8_t  input;                 /* DIGI_X_IQ or DIGI_X_AUDIO */
    uint8_t  nsub;                  /* submodes (cfg.sub 0 .. nsub - 1) */
    uint32_t iq_rate_min;           /* IQ decoders: the least rate */
    uint32_t state_bytes;           /* instance size (8-byte aligned memory from the caller) */
    int  (*init)(void *st, const digi_x_cfg_t *cfg);            /* 0 or DIGI_ERR_* */
    void (*feed_iq)(void *st, const float *iq, uint32_t npairs);
    void (*feed_audio)(void *st, const int16_t *x, uint32_t n);
    int  (*step)(void *st, uint32_t budget_us);
} digi_xmode_t;

/* the decoders of this build (src/modes/dec_x.c): NULL-terminated */
extern const digi_xmode_t *const digi_xmodes[];
const digi_xmode_t *digi_x_find(const char *name);
#endif
