/* open705 product firmware - the spot reporter (spot.c, 20261218, docs/API.md 19.4): the radio's own digital decodes to PSKReporter
 * (UDP, IPFIX) and to WSPRnet (HTTP POST) over the WLAN station. Settings mycall / mygrid / pskrep / wsprnet (MENU > Spots, stored in
 * the settings store), spotstat (live, read only); console `spot [stat|send]`. Only <stdint.h> here. */
#ifndef SPOT_H
#define SPOT_H
#include <stdint.h>

#define SPOT_CALL_MAX 12
struct spot_cfg {
    uint8_t loaded, psk, wspr;      /* pskrep=1 / wsprnet=1 (default 0 both) */
    uint8_t valid;                  /* mycall set and valid (the locator: grid, or the GPS fix's - spot.c loc_update) */
    uint32_t gen;                   /* +1 per load */
    char call[SPOT_CALL_MAX + 1];   /* mycall, upper case, "" = not set */
    char grid[7];                   /* mygrid, 4 or 6 characters (JO81 / JO81lc) = manual, wins over GPS; "" = mygrid=auto (the default):
                                     * the 6-character square of the GPS fix (gps_fix_locator), none without a fix */
};
extern struct spot_cfg spot_cfg;
int  spot_cfg_check(const char *kv);        /* SETTINGS_PUT: 0 not a spot key, 1 valid (store the spot_cfg_norm form, then spot_cfg_load), < 0 -O705_E* */
void spot_cfg_norm(char *kv);               /* mycall upper case, mygrid AA00aa */
int  spot_cfg_get(char *kv, int cap);       /* SETTINGS_GET spotstat / spotloc (live): 1 = answered */
void spot_cfg_load(void);                   /* the keys from the settings store (start, and after a SETTINGS_PUT of one) */
void spot_poll(void);                       /* main loop: take new decode lines, send what is due; never waits for the network */
int  spot_console(const char *args, char *o, int cap);     /* `spot`, `spot stat`, `spot send` */
int  spot_call_ok(const char *c);           /* a callsign (A-Z 0-9 /, 3..12, a part with a digit and a letter that ends in a letter) */
int  spot_grid_ok(const char *g);           /* a Maidenhead locator of 4 or 6 characters */
int  spot_sender(const char *text, int mode, char *call, char *grid, int *dbm);   /* the transmitting station of a decode: 1 = found */
extern volatile uint32_t spot_test_send;    /* (tests, `spot send`): 1 = send what is queued at the next pass */
extern uint32_t spot_poll_us_max;           /* longest spot_poll() pass (us) since start */
#endif
