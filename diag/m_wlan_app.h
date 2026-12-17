/* open705 - WLAN module: application layer shared between m_wlan_app.c and m_wlan_cmd.c */
#ifndef M_WLAN_APP_H
#define M_WLAN_APP_H
#include "m_wlan.h"
#define WLAN_PROFILE_PATH "/OPEN705/WLAN.TXT"
struct wl_profile {
    char ssid[33], pass[65], ap_ssid[33], ap_pass[65], console_key[65], url[128];
    int sec, ap_channel;                /* sec: WL_SEC_*; from security= or from the presence of pass= */
    int mode, ap_max_sta;               /* mode=sta|ap -> 1 / 2, 0 = no such line; ap_max_sta=1..4, 0 = no such line (stock value 1) */
};
int  wlan_profile_load(struct wl_profile *p);           /* 0 ok, 1 no card, 2 file not found, 3 read error / rails on */
int  wlan_profile_get(const char *key, char *val, int cap);     /* one value: 0 ok, 1 no card, 2 no file, 3 read error / rails on, 4 too long, 5 no such key */
int  wlan_profile_put(const char *key, const char *val);       /* rewrite one line: 0 ok, 1 no card, 3 cannot write, 4 file would exceed 1023 bytes */
int  wlan_console_start(uint16_t port, const char *key);
int  wlan_console_stop(void);
int  wlan_console_state(uint16_t *port, uint32_t *client);     /* 0 off, 1 listening, 2 client connected */
#define WLAN_CONSOLE_PORT 2323
#endif
