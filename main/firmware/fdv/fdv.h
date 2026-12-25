/* open705 product firmware - the FreeDV digital-voice mode (docs/FREEDV.md): main/firmware/fdv/ is the glue between the IQ stream
 * ring (api.h), the PCM paths (rtcore/apath.h) and the FreeDV engine (fdv_eng.c on the codec2 port, main/codec2).
 *
 * RX: api_iq_ring() sets (IF-DSP stream mode 2, 12 kS/s IQ, the dial = the IQ centre, USB) -> digi_dfr_feed -> digi_fe_run32
 * (DIGI_IN_IQ32_12K, centre 0: the USB pass band as 8 kS/s real audio, automatic gain - the DIGI decoders' front end) ->
 * fdv_eng_rx -> speech -> apath_rx_play (8 kS/s), the receiver's own audio muted (apath_rx_mute) while FreeDV runs.
 * TX (the RT-core reports TX ON - keyed through the normal gates by PTT; fdv_tx() tells the glue): apath_mic_read (8 kS/s speech)
 * -> fdv_eng_tx -> modem samples -> apath_tx_write, paced by apath_tx_space (real time).
 * Built softfp + NEON like main/firmware/dg; main loop only (fdv_poll), never reachable from the 1 kHz tick or tx.c.
 * Memory: the FreeDV heap is the start of the decoder arena (__dg_arena_start, cached): FreeDV and the DIGI decoders / the long-wave
 * time decoders never run together (fdv_start stops them; dg_start / dg_lf_start stop FreeDV).
 * Faults: a CPU fault or a failed codec2 assertion inside fdv_poll drops the engine only (fdv_fault, rtcore/fault.c); it is opened
 * again 0.5 s later. Includes: api.h / o705api.h / apath.h / the engine and digi headers only; app/ includes this header only. */
#ifndef FDV_H
#define FDV_H
#include <stdint.h>

enum fdv_st { FDV_ST_OFF = 0, FDV_ST_WAIT_IQ, FDV_ST_RX, FDV_ST_TX, FDV_ST_FAULT };
/* 20261225 (docs/FREEDV_RADE.md section 12): the submodes the glue knows - the codec2 engine's three (fdv_eng.h FDV_700D .. FDV_1600,
 * module FDV) and RADE V2 (module RADE, the same engine table): FDV_RADE2 = 3 */
#define FDV_RADE2 3
#define FDV_MODES 4

struct fdv_status {
    uint8_t  state, mode;           /* enum fdv_st; the submode (0 700D, 1 700E, 2 1600, 3 RADE V2) */
    uint8_t  sync, squelch;         /* demodulator in sync; squelch on */
    uint8_t  testframes, clip;      /* test frames (BER) instead of speech; TX clipper (700D / 700E) */
    int16_t  snr_db10;              /* SNR estimate, 0.1 dB (3 kHz) */
    int16_t  squelch_db10;          /* squelch threshold, 0.1 dB */
    int16_t  foff_hz10;             /* frequency offset, 0.1 Hz */
    int16_t  level_db10;            /* front-end level, dBFS x 10 */
    uint32_t frames, sync_frames, bad_frames;  /* freedv_rx calls since the start; in sync; FEC failed */
    uint32_t bits, errs;            /* test frames: total bits / bit errors */
    uint32_t ber_ppm;               /* errs / bits in ppm (test frames), 0 otherwise */
    uint32_t speech_out, speech_lost;   /* speech samples given to apath_rx_play; not taken */
    uint32_t tx_frames, modem_out, mic_in;  /* TX: modem frames made; modem samples written; microphone samples taken */
    uint32_t iq_sets, iq_lost;      /* IQ sets taken / lost */
    uint32_t rx_us_max, rx_us_avg;  /* fdv_eng_rx time per call that ran the demodulator (max since fdv_status, average since start) */
    uint32_t tx_us_max, tx_us_avg;  /* fdv_eng_tx (one codec frame and, every n-th, the modulator) */
    uint32_t heap_peak, heap_arena; /* the codec2 heap */
    uint32_t faults, opens;
    uint32_t text_seq;              /* +1 per received text character */
    char     text[48];              /* the received text: the newest line (FreeDV's text channel, '\r' ends a line) */
    char     tx_text[32];           /* what we send on the text channel */
};

int  fdv_start(int mode);                   /* 0 = running (waiting for IQ); -1 bad mode; -2 no arena / engine open failed */
void fdv_stop(void);
int  fdv_running(void);                     /* 1 = started (any state but OFF) */
void fdv_poll(void);                        /* main loop, once per pass (rtcore/fault.c fdv_poll_guarded) */
void fdv_tx(int on);                        /* the RT-core's TX state as the application sees it: 1 = ON (keyed through the gates) */
void fdv_set_squelch(int on, int db10);
void fdv_set_text(const char *t);           /* the TX text ("" = none; '\r' is added) */
void fdv_set_testframes(int on);            /* re-opens the engine */
void fdv_set_clip(int on);                  /* re-opens the engine */
void fdv_status(struct fdv_status *st);
int  fdv_console(const char *args, char *o, int cap);   /* `fdv ...` service console */
void fdv_fault(void);                       /* forget the engine (no library call): re-opened 0.5 s later */
/* 20261224 (docs/FREEDV_RADE.md): `fdv bench rade` - the RADE cost benchmark (fdv/fdvbench.c, module RADEB); it takes the decoder arena
 * like FreeDV: fdv_start / fdv_stop (and so dg_start) end it; it runs inside fdv_poll, one timed call a pass */
int  fdvb_start(uint32_t n, int int8);      /* 0, -1 running, -3 the transmitter is in use */
void fdvb_stop(const char *why);
int  fdvb_running(void);
void fdvb_poll(void);
void fdvb_fault(void);
int  fdvb_console(const char *args, char *o, int cap);
extern volatile uint8_t fdv_in_poll;        /* 1 while fdv_poll runs (rtcore/fault.c) */
#endif
