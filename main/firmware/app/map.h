/* open705 product firmware - offline map tiles (app/map.c) and the APRS screens (app/aprsview.c), app/aprs.c's interface. GPL-3. */
#ifndef APP_MAP_H
#define APP_MAP_H
#include <stdint.h>
int memcmp(const void *a, const void *b, __SIZE_TYPE__ n);
struct map_pack { uint8_t ok, tried, zmin, zmax; uint32_t n, idx; uint16_t pal[16]; };
extern struct map_pack map_pk;
extern uint32_t map_reads, map_decodes, map_misses, map_errors;
int  map_open(void);                        /* \OPEN705\MAPS\MAP.PAK: 0 = a pack */
const uint8_t *map_tile(int z, uint32_t x, uint32_t y);
void map_project(int32_t lat_u, int32_t lon_u, uint32_t *u, uint32_t *v);   /* micro-degrees -> Q32 world (Web Mercator) */
void map_unproject(uint32_t u, uint32_t v, int32_t *lat_u, int32_t *lon_u);
void map_draw(int x0, int y0, int w, int h, int z, uint32_t cu, uint32_t cv);
int  map_screen_xy(int x0, int y0, int w, int h, int z, uint32_t cu, uint32_t cv, int32_t lat, int32_t lon, int *sx, int *sy);
/* app/aprs.c */
struct o705_gps;
void aprs_poll(uint32_t now);
void aprs_gps_event(const struct o705_gps *g);
void aprs_request_keys(void);
int  aprs_load_key(const char *k, const char *v);
int  aprs_beacon_now(void), aprs_dprs_now(void);
void aprs_qsy(void);
int  aprs_on_freq(void);
uint32_t aprs_freq(void);
int  aprs_my_pos(int32_t *lat, int32_t *lon);
int  aprs_send_msg(const char *to, const char *text);
int  aprs_m_n(void), aprs_m_kind(int k), aprs_m_enum_n(int k), aprs_m_get(int k), aprs_m_str_set(int k, const char *v);
const char *aprs_m_name(int k);
void aprs_m_put(int k, int v), aprs_m_label(int k, int v, char *o, int cap), aprs_m_str_info(int k, int *max, const char **cs);
void aprs_m_str_get(int k, char *o, int cap, int shown), aprs_m_act(int k), aprs_m_ro(int k, char *o, int cap);
/* app/aprsview.c */
int  aprsv_action(int a, int arg);
int  aprsv_bind(int b, int arg, char *o, int cap);
struct uiw;
void aprsv_widget(struct uiw *w, int full);
struct o705_touch;
int  aprsv_touch(const struct o705_touch *e);   /* 1 = taken by the map */
int  aprsv_knob(int delta);                      /* MULTI on the map: zoom; 1 = taken */
/* radio.c (20261218): a transmission from the application's transmit stream (APRS / D-PRS): TX_ARM in the receiver's mode + PTT */
int  rad_tx_data(void);
int  rad_tx_keyed(void);
extern int dgv_running;
extern char rad_sp_call[13];                /* menu.c: MENU > Spots > My call */
int ts_active(void);                        /* timesync.c */
#endif
