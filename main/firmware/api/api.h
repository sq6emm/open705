/* open705 product firmware - the in-chip transport of the RT-core <-> application API (docs/API.md 5.1, PRODUCT_FW_PLAN 2.4).
 *
 * The application sends a command with api_cmd() (one message into its command ring) and takes ACKs and events with
 * api_event() (its event ring). The RT-core empties the command rings in rtcore_poll(), which runs in the same main loop
 * in M1 (no timing change); from the OSTM tick on (before M2) it may run elsewhere without an API change. This header and
 * o705api.h are all the application ever includes of the RT-core's side.
 * 0.3 (M1.5): the scope stream ring (api_stream_get), the clock word (api_time_ms: the RT-core's millisecond time, written every
 * pass), the sampling hook (api_sample: the application calls it inside long drawing loops so the RT-core can sample the panel's
 * encoders - no quadrature edge is lost while a 3D frame is drawn), and the back buffer's address (api_lcd_back). */
#ifndef O705_API_H
#define O705_API_H
#include <stdint.h>
#include "o705api.h"
#include "ring.h"

/* one ring pair = one client: commands in, ACKs + events out */
struct api_port { struct o705_ring *cmd, *ev; uint32_t seq; };
extern struct api_port api_app;                 /* the application's pair */
extern struct api_port api_aux;                 /* a second local client (emulator tests; same rules, ACKs only, no broadcast events) */
extern struct o705_ring *const api_scope_ring;  /* the scope stream (producer: RT-core, consumer: application) */
void api_rings_init(void);                      /* RT-core, once at start: both pairs and the stream rings empty, magic set */

/* application side */
uint32_t api_cmd(uint16_t type, const void *payload, uint16_t n);  /* the seq given to the command, 0 = not sent (ring full / bad) */
int      api_event(void *buf, int cap);                            /* next ACK / event (cap >= O705_MSG_MAX): its length, 0 = none */
int      api_stream_get(int ring_id, void *buf, int cap);          /* next record of a stream ring: its length, 0 = none */
uint32_t api_time_ms(void);                                        /* the RT-core's millisecond clock */
void     api_sample(void);                                         /* let the RT-core sample its inputs (cheap; any time) */
uint16_t *api_lcd_back(void);                                      /* the application's back buffer (O705_LCD_W x O705_LCD_H RGB565) */

/* RT-core side of the 0.3 additions */
extern volatile uint32_t api_clock_ms;          /* written by the RT-core every pass (and by every bounded wait) */
extern void (*api_sample_hook)(void);           /* set by the RT-core: its encoder sampler */

/* M3 (docs/M3_PLAN.md WP0): the IQ stream ring (o705api.h struct o705_iqring at O705_IQ_AREA) and UTC */
struct o705_iqring *api_iq_ring(void);          /* application: read head_set / data, write tail_set only */
int  api_utc_get(struct o705_utc *u);           /* the current UTC: 1 = known (u filled, source != NONE), 0 = unknown (u zeroed) */
uint32_t api_cycles(void);                      /* 20261219: the CPU cycle counter (384 MHz, wraps), for profiling only (app/view.c); = ccnt_read in start.S */
uint32_t api_time_us(void);                     /* M3: the RT-core's free-running microseconds (wraps at 2^32; digi_set_clock) */
/* RT-core side: rtcore/utc.c sets the base; api_utc_get() extrapolates it with api_clock_ms (no RT-core call from the app) */
struct api_utc_base { uint32_t unix_s; uint16_t ms; uint8_t source, quality; uint32_t at_ms; };
extern volatile struct api_utc_base api_utc_base;
/* 20261218 (API 0.9 addition, the offline maps of app/map.c): READ-ONLY file access on the SD card, synchronous, main loop only (FatFs is not
 * re-entrant). path = "/OPEN705/MAPS/..." (FatFs form); returns the bytes read (0 at the end), or < 0: -1 no card / not mounted, -2 no
 * such file (or being written by `sd put2`), -3 read error. api_file_size: the size, < 0 as above, and once -4 after a file on the card was
 * written / deleted over the console (v89: ask again; a reader caching a file reopens it). The RT-core (rtcore/sd.c) keeps the last file open
 * between calls. */
int api_file_read(const char *path, uint32_t off, void *buf, uint32_t n);
int api_file_size(const char *path);
extern int (*api_file_hook)(const char *path, uint32_t off, void *buf, uint32_t n, uint32_t *size);   /* set by the RT-core */

/* 20261219 (docs/DATV_VIDEO.md): DATV receive with pictures - direct calls into rtcore/datv.c + rtcore/vplay.c (main loop only) */
int  api_datv_start(uint32_t symrate, unsigned rate);   /* rate 0..4 = 1/2..7/8, 5 = search; receiver + video player: an O705_* status */
void api_datv_stop(void);
void api_datv_get(struct o705_datv *d);
/* the last picture into the rectangle x, y, w, h of fb (stride in pixels), letterboxed; 1 = drawn, 0 = no picture (fb untouched) */
int  api_datv_draw(uint16_t *fb, int stride, int x, int y, int w, int h);
/* 20261220: the MOTION / LEVEL screen (rtcore/accel.c) and the GPS screen (rtcore/gps_inc.c) - direct reads (main loop only; run / stand-by /
 * zero and the receiver's hold go through the ring: O705_MSG_ACCEL / O705_MSG_GNSS) */
void     api_accel_get(struct o705_accel *a);
int      api_accel_trace(int16_t *xyz, int max);    /* the low-passed X / Y / Z (mg) at 25 Hz, oldest first, up to max samples of 3: the count */
uint32_t api_accel_seq(void);                       /* +1 with every sample */
void     api_gnss_get(struct o705_gnss *g);
int      api_gnss_sats(struct o705_gnss_sat *s, int max);   /* the satellites in view (GSV), used ones marked (GSA): the count */
uint32_t api_gnss_seq(void);                        /* +1 with every accepted sentence */
#endif
