/* open705 product firmware - operator application (main/firmware/app). Talks to the RT-core only through main/firmware/api (api.h: commands, events,
 * the scope stream ring, the clock word; o705api.h: the messages). M1.5: the full operator UI of diag (layout-file screens,
 * themes, Nunito fonts, meters, scope, menu) on these interfaces - ui.h. This header is what main/firmware/main.c sees of the application. */
#ifndef APP_H
#define APP_H
#include "api.h"

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

/* ---- home.c: start, charge-only screen, the event loop */
void settings_defaults(void);               /* (main.c: before the RT-core starts) */
void app_init(void);                        /* HELLO, CAPS */
void app_splash(const char *step);          /* boot screen: "open705 <release>" + progress line */
void app_charge_screen(const char *wake);   /* charge-only start (no charger manager yet) */
void app_charge_poll(void);                 /* charge-only start: POWER held 2 s -> REBOOT_BL */
void app_home_draw(void);                   /* the home screen (layout MAIN / ANALOG / DUAL) */
void app_poll(void);                        /* main loop: events in, screen, commands out */

/* ---- commands: a queue in front of the command ring (a pass may want more than the ring's 16 slots); seq_out, when given,
 * gets the command's seq once it is in the ring (0 until then). 0 = queued, -1 = queue full (counted). */
int  app_cmd(uint16_t type, const void *payload, uint16_t n, uint32_t *seq_out);
void app_cmd_flush(void);
extern uint32_t app_cmd_drops;
struct app_model {                          /* what the application knows of the RT-core (events) - read by the tests */
    struct o705_boot boot; int have_boot, boots;
    char build[33]; int have_hello;
    struct o705_state st; int have_state;
    struct o705_meter mt; int have_meter;
    struct o705_fault fault; int have_fault;
    uint32_t rx_seq; int rx_status;         /* RX_START: seq, ACK status (-1 = no ACK yet) */
    uint32_t events, acks, keys, knobs, touches, nacks;
    int charge;
    struct o705_caps caps; int have_caps;
    struct o705_power pw; int have_power;
};
extern struct app_model app_m;
#endif
