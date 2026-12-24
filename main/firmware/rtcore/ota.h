/* open705 product firmware - the online update from GitHub Releases (rtcore/ota.c, 20261224, docs/OTA.md). Only <stdint.h> here. */
#ifndef OTA_H
#define OTA_H
#include <stdint.h>

int  ota_put(const char *kv);               /* SETTINGS_PUT of an ota* key: 0 = not one, 1 = taken, < 0 = -O705_E* (none of them is stored) */
int  ota_get(char *kv, int cap);            /* SETTINGS_GET of otalist / otarel<n> / otapick / otavar / otastat / otainfo: 1 = answered */
void ota_poll(void);                        /* main loop: the list / the download in steps, never waiting for the network or the card */
int  ota_busy(void);                        /* 1 = a download / install runs: the transmitter refuses ARM and PTT (tx.c) */
int  ota_console(const char *args, char *o, int cap);      /* `ota [stat] | check | list | get <tag> [bl] | cancel | ca [del]` */
extern uint32_t ota_poll_us_max;            /* the longest ota_poll() pass (us) since start (tests: the stall) */
#endif
