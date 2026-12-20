/* open705 product firmware - digital-mode decoders in the application (docs/M3_PLAN.md WP0 interface, WP3 implementation).
 *
 * main/firmware/dg/ is the glue between the IQ stream ring (api.h api_iq_ring) and the main/digi/ library: ring -> digi_dfr_feed ->
 * digi_fe_run32 (DIGI_IN_IQ32_12K) -> digi_pdec feed / step(budget) -> digi_queue -> the line ring below. It is built
 * softfp + NEON (-mfpu=neon-vfpv3 -mfloat-abi=softfp, same calling convention as the soft-float rest), runs ONLY from the
 * main loop (dg_poll) and is never reachable from the 1 kHz tick or tx.c. Includes: api.h / o705api.h / digi headers only.
 * The UI (app/) includes this header and nothing else of dg/. Everything here is called from the main loop only. */
#ifndef DG_H
#define DG_H
#include <stdint.h>

/* 20261218 (decoders agent 2): the continuous text / data decoders of dg_dec.c (dg/dec_*.c) after CW: Olivia (sub 0..4 = 8/250,
 * 16/500, 32/1000, 8/500, 16/1000), Contestia (same subs), MFSK (sub 0 = MFSK16, 1 = MFSK32), DSC (sub 0 = MF/HF USB, 1 = VHF ch 70 FM),
 * POCSAG (FM; sub 0 = 512 + 1200 + 2400 Bd, 1..3 one of them), AX25 (1200 Bd AFSK on FM: packet / satellite AX.25, Doppler shown)
 * 20261218 (decoders agent 1, v44): the own stream decoders of dgx.h after them: RTTY, NAVTEX, ACARS, PSK31, SSTV, WEFAX */
enum dg_mode { DG_OFF = 0, DG_FT8, DG_FT4, DG_WSPR, DG_JT4, DG_PI4, DG_Q65, DG_CW, DG_OLIVIA, DG_CONTESTIA, DG_MFSK, DG_DSC, DG_POCSAG, DG_AX25,
               DG_RTTY, DG_NAVTEX, DG_ACARS, DG_PSK31, DG_SSTV, DG_WEFAX,   /* 20261218: the own stream decoders (dgx.h) */
               DG_JS8,      /* 20261218 group 3: JS8 (period decoder), sub = submode 0 Normal 1 Fast 2 Turbo 3 Slow */
               DG_JTTY,     /* 20261219: JTTY (WSJT-X 3.2 keyboard mode, a 472 ms search-step period decoder), sub 0 */
               DG_SELCAL,   /* 20261219: HF SELCAL (aviation selective calling, USB audio; digi_x.h dec_selcal.c through dg_dec.c), sub 0 */
               DG_ALE,      /* 20261219: ALE 2G (MIL-STD-188-141, USB audio; digi_x.h dec_ale.c through dg_dec.c), sub 0 */
               DG_NMODES };
#define DG_IS_X(m) ((m) >= DG_RTTY && (m) <= DG_WEFAX)          /* an own stream decoder (dgx*.c): no period, no time servo, never spotted */
enum dg_state { DG_ST_OFF = 0, DG_ST_WAIT_IQ, DG_ST_WAIT_TIME, DG_ST_RUN, DG_ST_FAULT };

/* one decoded line (FT8 etc.: one message of a period; CW: a chunk of text) */
struct dg_line {
    uint32_t utc_s;             /* UTC (unix seconds) of the period start */
    int16_t  snr;               /* dB in 2500 Hz */
    int16_t  dt_cs;             /* time offset, centiseconds */
    uint16_t audio_hz;          /* audio frequency in the pass band */
    uint64_t rf_hz;             /* dial + audio_hz (20261218v30: 64 bit - the RF of a transverter band) */
    uint8_t  mode;              /* enum dg_mode */
    char     text[40];          /* NUL terminated */
    uint32_t seq;               /* +1 per line, never 0 */
};

struct dg_status {
    uint8_t  state;             /* enum dg_state */
    uint8_t  mode, sub;         /* running mode / submode (Q65 period etc.) */
    uint8_t  utc_source;        /* enum o705_utc_src of the time in use */
    uint64_t dial_hz;           /* dial the decodes are referred to (20261218v30: 64 bit) */
    uint32_t lines;             /* lines produced (= seq of the newest) */
    uint32_t periods, skipped, aborted, damaged;    /* digi_pstats_t */
    uint32_t iq_sets, iq_lost, iq_epoch;            /* sets taken from the ring, lost (ring + deframer), restarts seen */
    int16_t  level_db10;        /* front-end level, dBFS x 10 */
    int16_t  time_off_ms;       /* servo: decode-dt median offset applied (decodes source) */
    uint32_t step_us_max;       /* longest dg_poll since the last dg_status call */
    uint32_t arena_bytes;       /* arena in use */
    uint32_t faults;            /* dg_fault() calls */
};

int  dg_start(int mode, int sub);       /* 0 = running (or waiting for IQ / time), <0 = refused (bad mode, no arena) */
void dg_stop(void);
void dg_poll(void);                     /* main loop, once per pass: pump the IQ ring, step(budget), drain results */
int  dg_lines(struct dg_line *out, int max, uint32_t since_seq);   /* lines with seq > since_seq, oldest first: count copied */
void dg_status(struct dg_status *st);
int  dg_wf_take(uint8_t row[256]);      /* 1 = a new waterfall row (0..4 kHz, 0.5 dB a step), 0 = none */
int  dg_console(const char *args, char *o, int cap);   /* `digi ...` service console: lines '\n' separated, length */
void dg_fault(void);                    /* forget every instance (library state undefined after a fault): re-init on next start */
uint32_t dg_band_dial(int mode, int band_row);         /* the standard dial of a mode on an o705_state.band_row, 0 = none */
uint32_t dg_chan_dial(int mode, int i);                 /* 20261218: NAVTEX / ACARS / WEFAX channel i (carrier / assigned Hz), 0 = past the list / not a channel mode */
uint32_t dg_navtex_dial(uint32_t carrier_hz);           /* the USB-D dial for a NAVTEX carrier (1700 Hz below it) */
uint32_t dg_wefax_dial(uint32_t assigned_hz);          /* the USB-D dial of a WEFAX station (1.9 kHz below its assigned frequency) */
int  dg_sstv_lsb(uint32_t dial_hz);                     /* 1 = SSTV is LSB on this dial (below 10 MHz, by custom) */
/* 20261218: the picture of the image decoders (SSTV, WEFAX) for the DIGI picture view; saved to \OPEN705\IMG\ by the RT-core when
 * complete (O705_MSG_IMG_SAVE). sub of dg_start: SSTV 0x10 = LSB; WEFAX bit 0 = IOC 288 (else 576), 0x10 = LSB. */
struct dg_image {
    const uint16_t *px;         /* RGB565, w x h (rows of them written so far) */
    uint16_t w, h, rows;
    uint8_t  done, busy;        /* complete; being received */
    uint32_t seq, changed;      /* +1 a picture; +1 a row */
    char     title[24];
};
int  dg_image(struct dg_image *o);                      /* 1 = there is a picture (the decoder running is SSTV / WEFAX) */
int  dg_image_clear(void);                              /* forget the picture shown (not while one is being received) */
#define DG_SSTV_LSB  0x10
#define DG_WEFAX_LSB 0x10
/* 20261218 (tools/cwnn): CW engines - dg_start(DG_CW, sub): sub 0 = the default (the neural reader, cwnn.h), 1 = the classic
 * decoder (digi_cw), 2 = the neural reader. dg_cw_info: one line for the DIGI screen ("neural 2 st 23 WPM 712 Hz +3 dB"). */
enum { DG_CW_DEFAULT = 0, DG_CW_CLASSIC = 1, DG_CW_NEURAL = 2 };
int  dg_cw_info(char *o, int cap);
/* 20261219 (owner: CW Skimmer style): the CW decodes as one row per signal (dg/cwnn_rows.c). Each CW line joins the row of its
 * audio frequency (within 60 Hz) or opens one (the least recently heard row goes when all are taken); a row keeps the newest
 * DG_CWTEXT - 1 characters of its station. Rows not heard for dg_cw_drop_ms go (dg_cw_rows); the view dims them after
 * dg_cw_dim_ms. dg_cw_rows_shift: the dial moved by dhz (the rows' audio offsets follow, their RF stays). dg_cw_stations:
 * signals the neural reader reads at once (1..4, default 2: CPU, tools/cwnn/README.md); a running CW decoder restarts on it. */
#define DG_CWROWS  12
#define DG_CWTEXT  256
struct dg_cwrow {
    uint32_t id;                /* +1 per new row, never 0 */
    uint16_t hz;                /* audio frequency (the latest line) */
    uint8_t  wpm; int8_t snr;
    uint32_t rf_hz;             /* dial + hz when the last line came (0 = dial unknown) */
    uint32_t first_ms, last_ms; /* api_time_ms of the first / the latest line */
    uint32_t chars;             /* characters received in all */
    uint16_t len;               /* text[0..len) = the newest characters, NUL terminated */
    char     text[DG_CWTEXT];
};
extern uint32_t dg_cw_dim_ms, dg_cw_drop_ms;            /* 30 s, 120 s */
int  dg_cw_rows(const struct dg_cwrow **out, int max);  /* the rows heard within dg_cw_drop_ms, by audio frequency: count */
void dg_cw_rows_clear(void);
void dg_cw_rows_shift(int32_t dhz);
void dg_cw_stations(int n);
int  dg_cw_stations_max(void);
/* 20261219 (owner: Reverse Beacon Network): skimmer spots from the CW rows (cwnn_rows.c), as CW Skimmer makes them: in a row, a
 * keyword (CQ TEST FD SS NA UP NCDXF BEACON) and then the same callsign at least twice within the next 8 words ("CQ CQ DE DL1ABC
 * DL1ABC K"); the call must have a callsign's shape, a digit and 4..10 characters, not our own (dg_cw_mycall). The frequency =
 * the row's rf_hz (dial + audio offset: the IQ is upper sideband whatever the receiver's CW / CW-R); no spot without a dial.
 * The same call within 300 Hz is not spotted again for dg_cw_spot_ms (10 min). Ring of DG_CWSPOTS, read by seq (rtcore/rbn.c). */
#define DG_CWSPOTS 32
struct dg_cwspot {
    uint32_t seq;               /* +1 per spot, never 0 */
    uint32_t rf_hz, utc_s;      /* utc_s 0 = time unknown */
    uint16_t hz; int8_t snr; uint8_t wpm;
    char     call[12], kw[8];
};
extern uint32_t dg_cw_spot_ms, dg_cw_spots_made, dg_cw_spots_dup;
extern char dg_cw_mycall[12];
int  dg_cw_spots(struct dg_cwspot *out, int max, uint32_t since_seq);   /* spots with seq > since_seq, oldest first: count */
int  dg_q65_ok(int sub);                /* 1 = a Q65 sub (below) the library decodes: 15A..C, 30A..D, 60A..E */
int  dg_selftest(char *o, int cap);     /* `digi selftest` (dg_selftest.c, M3-LEAD): NEON FFT check + time, one line */
/* WP3 additions (M3-C) */
uint32_t dg_dec_dial(int mode, int sub, int k);   /* 20261218: the dials of the dg_dec.c modes (DSC: k-th calling frequency), 0 = none */
void dg_set_dial(uint64_t hz);          /* (20261218v30: 64 bit, the RF of a transverter band) the dial the lines' rf_hz refer to (the UI calls it on every tune while DIGI runs) */
void dg_servo(int on);                  /* the decode-dt time servo on / off (default on) */
extern volatile uint8_t dg_in_poll;     /* 1 while dg_poll runs: a CPU fault then belongs to the decoders (fault.c may call
                                         * dg_fault() and longjmp back to the main loop instead of a reset) */
/* 20261218: the long-wave time decoders (dg_lf.c; docs/API.md 19). Instead of the period decoders, never beside them (one IQ ring
 * consumer, one arena): dg_lf_start refuses while dg_start's decoder runs (-2), dg_start stops a running sync. The caller tunes the
 * receiver: USB, the IQ centre (= the dial) offset_hz below the carrier. A confirmed fix -> TIME_OFFER (the RT-core's selector). */
enum { DG_LF_DCF77 = 1, DG_LF_ECZAS = 2 };
struct dg_lf_status {
    uint8_t  on, kind, state, faulted, offered;  /* state: the decoder's 0 searching carrier, 1 carrier, 2 second marks / frames, 3 time, 4 confirmed */
    uint8_t  last_q;
    int16_t  cn0_db, freq_err_hz10;            /* C/N0 dB-Hz; carrier offset 0.1 Hz */
    uint32_t secs, sets, lost, fixes, offers, restarts, step_us_max;
    int32_t  last_err_ms;                      /* the last offer minus the clock it met (ms) */
    uint32_t last_unix;                        /* the last offer's UTC (unix s) */
};
int  dg_lf_start(int kind, float offset_hz);    /* 0 = running; -1 bad kind, -2 the period decoders run, -3 no arena, -4 library init */
void dg_lf_stop(void);
void dg_lf_poll(void);                          /* (dg_poll) */
void dg_lf_fault(void);                         /* (dg_fault) */
int  dg_lf_status(struct dg_lf_status *st);     /* 1 = running */
/* sub of dg_start: FT8 decoder profile 0..3 (0 default); JT4 0..6 = A..G; Q65 (period << 4) | submode, period 0 = 60 s,
 * 1 = 15 s, 2 = 30 s, submode 0..4 = A..E (Q65-60A = 0, Q65-15A = 0x10, Q65-30B = 0x21); others 0. The dial: dg_set_dial. */
/* 20261218v33: RDS in WFM (dg_rds.c, main/digi digi_rds.h). In WFM the FPGA (OWN19T) sends the RDS subcarrier at baseband instead of the
 * receiver IQ, the IF-DSP's stream mode 2 brings it here. The application says once a pass whether it wants RDS (WFM and the receiver
 * running) and the dial; the decoder takes the IQ ring only while neither the period decoders nor a long-wave sync have it (they win:
 * RDS pauses, the ring stays theirs). A new dial forgets the station. */
struct dg_rds_status {
    uint8_t  want, on, sync, have_pi, have_pty, pty, tp, ta, ps_full, ct_valid, ct_month, ct_day, ct_hour, ct_min;
    int8_t   ct_offset;                 /* local time offset, half hours */
    uint16_t pi, ct_year;
    int16_t  eye_db10;                  /* best / worst bit phase, 0.1 dB: ~30 and more = an RDS signal */
    char     ps[9], rt[65];
    uint32_t dial_hz, groups, blocks_ok, blocks_bad, sets, lost, restarts, opens;
};
void dg_rds_want(int on, uint32_t dial_hz);     /* application, every pass */
void dg_rds_poll(void);                         /* (dg_poll) */
void dg_rds_fault(void);                        /* (dg_fault) */
int  dg_rds_status(struct dg_rds_status *st);   /* 1 = decoding */
int  dg_rds_line(int k, char *o, int cap);      /* the home screen rows: 0 = "PS  PTY  PI  CT", 1 = RadioText; length, 0 = nothing to show */
int  dg_rds_console(const char *args, char *o, int cap);    /* `rds [stat]` */
#endif
