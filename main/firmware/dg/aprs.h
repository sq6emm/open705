/* open705 product firmware - APRS and D-PRS (docs/APRS.md). GPL-3.
 *
 * main/firmware/dg/aprs*.c is the receive side (FM discriminator on the IQ stream, Bell 202 AFSK 1200 demodulator, HDLC, AX.25, the
 * APRS parser, the station list, the messages) and the frame builder of the transmit side (AX.25 frame -> HDLC bits -> NRZI -> the
 * instantaneous frequency of an FM AFSK signal, int16 Hz at 48 kS/s, for the RT-core's transmit stream O705_TXA_FMT_FMFREQ).
 * dg/dstar.c: the D-STAR GMSK modem (header, slow data) for D-PRS on the same station list.
 * Built softfp + NEON with the rest of dg/; everything runs from the main loop. The UI (app/aprs*.c, app/map*.c) includes this header
 * (and dg.h) only. Pure functions (frame codec, parser, distance) are also built on the host by the tests (emu/fw/aprs_host). */
#ifndef APRS_H
#define APRS_H
#include <stdint.h>

/* ---- AX.25 / APRS frame codec (aprs_modem.c) */
#define APRS_MAXFRAME 330                   /* bytes of an AX.25 UI frame without the FCS (7 x 10 addresses + 2 + 256 info) */
#define APRS_MAXDIGI 8
struct ax25_frame {                         /* a decoded UI frame */
    char src[10], dst[10];                  /* "SP6ABC-9" */
    char digi[APRS_MAXDIGI][10];
    uint8_t ndigi, digi_h[APRS_MAXDIGI];    /* H bit (has been repeated) */
    uint8_t ctrl, pid;
    uint16_t ninfo;
    char info[257];                         /* NUL terminated (binary bytes kept) */
};
uint16_t ax25_crc(const uint8_t *p, int n);                 /* CRC-16-CCITT (X.25): init FFFF, reflected 8408, complemented */
int  ax25_decode(const uint8_t *f, int n, struct ax25_frame *o);       /* frame without the FCS: 0 = a UI frame, < 0 = not one */
int  ax25_tnc2(const struct ax25_frame *a, char *o, int cap);        /* "SRC>DST,DIGI*,DIGI:info" */
/* frame bytes (no FCS) of a UI frame: src / dst / path "WIDE1-1,WIDE2-1" (calls up to 6 letters + SSID 0..15); -1 = a bad call */
int  ax25_encode(const char *src, const char *dst, const char *path, const char *info, uint8_t *out, int cap);
/* HDLC + NRZI: txdelay flags, the frame + its FCS bit-stuffed, 3 flags; one byte per bit = the tone (1 mark 1200 Hz, 0 space 2200 Hz)
 * starting from mark. Returns the bits written (0 = too small). */
int  hdlc_bits(const uint8_t *frame, int n, int flags_pre, int flags_post, uint8_t *bits, int cap);

/* the AFSK modulator for the RT-core's FM transmit stream: instantaneous frequency (Hz) at 48 kS/s, phase continuous tones */
struct afsk_tx { const uint8_t *bits; int nbits, bi, si; uint32_t ph; int16_t dev; };
void afsk_tx_init(struct afsk_tx *t, const uint8_t *bits, int nbits, int dev_hz);
int  afsk_tx_run(struct afsk_tx *t, int16_t *out, int n);  /* samples written (< n at the end) */
int  afsk_tx_samples(int nbits);                            /* 40 a bit */

/* ---- receive: FM discriminator + AFSK demodulator + HDLC (aprs_modem.c) */
#define APRS_FS 12000                       /* the IQ stream's rate */
typedef void (*aprs_frame_cb)(void *user, const uint8_t *f, int n);  /* a frame with a good FCS, FCS removed */
struct afsk_rx {
    /* FM discriminator */
    float pi, pq;
    float hp_x, hp_y;                       /* DC blocker of the discriminator output */
    /* correlators: one bit (10 samples) sliding window, mark / space, I / Q */
    float ring[4][16]; float sum[4];
    uint32_t ph_m, ph_s; int ri;
    float lp;                               /* low-passed decision */
    int32_t pll; int last_d;                /* clock recovery */
    uint8_t last_bit, locked;
    /* HDLC */
    uint8_t pat, ones, in_frame;
    int nbits;
    uint8_t buf[APRS_MAXFRAME + 4];
    uint32_t dcd_ms;                        /* ms (sample clock / 12) of the last flag */
    uint32_t samples;
    /* statistics */
    uint32_t frames, crc_bad, aborts, flags;
    aprs_frame_cb cb; void *user;
};
void afsk_rx_init(struct afsk_rx *d, aprs_frame_cb cb, void *user);
void afsk_rx_iq(struct afsk_rx *d, const int32_t *iq, int n);      /* n pairs I, Q (int32, the stream's words) */
void afsk_rx_audio(struct afsk_rx *d, const float *hz, int n);     /* the discriminator output (Hz) */
int  afsk_rx_dcd(const struct afsk_rx *d);                          /* 1 = a packet heard in the last 0.5 s */

/* ---- the APRS parser (aprs_parse.c) */
enum { AP_NONE = 0, AP_POS, AP_OBJ, AP_ITEM, AP_STATUS, AP_MSG, AP_ACK, AP_REJ, AP_WX, AP_MICE, AP_NMEA, AP_TLM, AP_OTHER };
struct aprs_pkt {
    uint8_t type, has_pos, killed, msgr;    /* AP_*; position present; object / item killed; messaging capable */
    int32_t lat, lon;                       /* micro-degrees, N / E positive */
    char sym_tab, sym;
    int16_t course, speed_kmh;              /* -1 = none */
    int32_t alt_m; uint8_t has_alt;
    char name[10];                          /* object / item name */
    char to[10], text[68], msgid[6];        /* message: addressee, text, id */
    char comment[64];
    char wx[40];                            /* weather summary text ("" = none) */
    char mice[16];                          /* Mic-E message ("En Route") */
};
int  aprs_parse(const char *info, int n, const char *dst, struct aprs_pkt *p);     /* dst: the AX.25 destination (Mic-E); 0 = parsed */
int  aprs_pos_text(int32_t lat, int32_t lon, char sym_tab, char sym, char *o, int cap);   /* "5106.12N/01702.33E>" */

/* ---- station list, messages, my position (aprs_db.c) */
#define APRS_NST 40
#define APRS_NMSG 16
enum { SRC_APRS = 0, SRC_DPRS = 1, SRC_DSTAR = 2 };
struct aprs_station {
    char call[10];                          /* source call / object / item name */
    char via[10];                           /* object / item: the station that sent it; D-PRS: the MY call */
    char path[40];
    char comment[48];
    char wx[40];
    char status[48];
    int32_t lat, lon; uint8_t has_pos, src, type, sym_tab, sym, killed;
    int16_t course, speed_kmh; int32_t alt_m;
    uint32_t heard_ms, heard_utc, first_ms;
    uint16_t count;
    uint32_t dist_m; uint16_t brg_deg;      /* from my position (0xFFFF = unknown) */
    uint32_t seq;                           /* +1 at every update of this entry */
};
struct aprs_msg { char from[10], to[10], text[68], id[6]; uint32_t t_ms; uint8_t out, acked, tries, rej; uint32_t t_next; };
struct aprs_db {
    struct aprs_station st[APRS_NST]; int nst;
    struct aprs_msg msg[APRS_NMSG]; int nmsg; uint32_t msg_seq;
    int32_t my_lat, my_lon; uint8_t my_ok;
    char mycall[10];
    uint32_t seq, frames, parsed, last_heard_ms;
    char last[100];                         /* the newest frame (TNC2) */
};
extern struct aprs_db aprs_db;
/* one frame heard: parsed into the list (returns the station index or -1); a message to mycall: stored (and *need_ack = its id) */
int  aprs_db_frame(const struct ax25_frame *a, uint32_t now_ms, uint32_t utc, int src, char *ack_to, char *ack_id);
int  aprs_db_put(const char *call, const char *via, const char *path, const struct aprs_pkt *p, uint32_t now_ms, uint32_t utc, int src);
void aprs_db_set_me(int32_t lat, int32_t lon, int ok);       /* my position (GPS or fixed): distances again */
void aprs_db_clear(void);
uint32_t aprs_dist_m(int32_t lat1, int32_t lon1, int32_t lat2, int32_t lon2, uint16_t *brg_deg);
int  aprs_find(const char *call);
int  aprs_msg_add(const char *from, const char *to, const char *text, const char *id, int out, uint32_t now_ms);
int  aprs_call_eq(const char *a, const char *b);            /* calls equal (SSID 0 = no SSID) */

/* ---- the receiver on the IQ stream (aprs_dg.c); never beside the DIGI decoders (one IQ consumer): dg_start / dg_lf_start stop it */
struct aprs_rx_status { uint8_t on, dstar, dcd; uint32_t sets, lost, frames, crc_bad, flags, dstar_hdrs, dstar_frames; uint32_t step_us_max; float level_hz; };
int  aprs_rx_start(int dstar);              /* 0 = running (the AFSK receiver; dstar = 1: the D-STAR receiver as well) */
void aprs_rx_stop(void);
void aprs_rx_poll(void);                    /* (dg_poll) */
int  aprs_rx_status(struct aprs_rx_status *s);
void aprs_rx_fault(void);
/* frames decoded and not yet taken by the application (oldest first): 1 = one taken */
struct aprs_heard { uint8_t src; uint32_t t_ms; uint16_t n; uint8_t f[APRS_MAXFRAME]; };
int  aprs_rx_take(struct aprs_heard *h);
/* test entry: frames from the discriminator of an IQ buffer (tests, `aprs inject`) */
void aprs_rx_feed_iq(const int32_t *iq, int n);
#endif
