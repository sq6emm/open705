/* open705 product firmware - Bluetooth (HRM1016, IC1131 on SCIF4) as another external session (milestone M4, docs/M4_PLAN.md
 * WP-C "BT stretch", docs/API.md 17): the declarations shared by
 *   btcfg.c    MENU > Bluetooth: the settings-store keys bt / btname / btpin / btctrl / btptt, loaded after eepcfg_init and
 *              after every SETTINGS_PUT of one (applied at once); the PIN is held in RAM (the module may ask for it at any
 *              pairing) and NEVER logged or printed (SETTINGS_GET: "***")
 *   bt_inc.c   main/diag/m_bt.c compiled in by inclusion (no rt.h: diag's header comes through drvenv/diag.h) + a non-blocking layer
 *              (bti_*): power-up in steps, one module request at a time, the SPP data channel (FE FE .. FD frames) as a byte pipe
 *   btsvc.c    the state machine (off unless enabled; power, radio on, pairing reception only on request, the SPP data link =
 *              one ext.h session "bt", CI-V only), console `bt status|on|off|discoverable [on|off]` (RAM only)
 * Only <stdint.h> here: bt_inc.c includes it next to main/diag/m_bt.c. */
#ifndef BT_H
#define BT_H
#include <stdint.h>

/* ---- btcfg.c */
/* MENU > Bluetooth = settings-store keys (owner decision D1: no file on the card; \OPEN705\BT.TXT is gone):
 * bt=0|1, btname=<1..16 printable>, btpin=<1..16 digits>, btctrl=0|1, btptt=0|1; btstat read only (the live state) */
#define BT_NAME_MAX 16
#define BT_PIN_MAX 16
#define BT_HS_MIC_DEF 20            /* 20261216v07: the headset mic gain default (dB; the IF-DSP's own default too) */
struct bt_cfg {
    uint8_t  loaded;            /* 1 = btcfg_load() ran (after eepcfg_init) */
    uint8_t  bt_on;             /* bt=1: without it the module is never powered (unless `bt on` on the console, RAM only) */
    uint8_t  ctrl;              /* btctrl=1: the BT session may take the control lease (default 0: read only) */
    uint8_t  civ_ptt;           /* btptt=1: CI-V 1C 00 01 may key (needs btctrl=1; default 0) */
    uint8_t  has_pin;           /* 1 = a PIN is set (legacy PIN pairing; never printed) */
    uint32_t gen;               /* +1 per load */
    char     name[BT_NAME_MAX + 1];     /* btname: the module's local name; empty = leave the module's own */
    char     pin[BT_PIN_MAX + 1];       /* btpin: NEVER logged or printed */
    /* 20261216v05: the headset (MENU > Bluetooth > Headset; docs/BT_HEADSET_PLAN.md 8) */
    uint8_t  hs_auto;           /* bthsauto=0|1 (default 1): connect the last headset when the module starts (0E 00, 07 00 bd 01) */
    uint8_t  hs_route;          /* bthsaf=0|1|2 (default 1): headset audio off / headset only / headset + speaker */
    uint8_t  hs_lvl;            /* bthslvl=0..100 (default 40): the headset's receive level (word 52 byte 0, headset only) */
    uint8_t  hs_ptt;            /* bthsptt=0..3 (default 1): PTT off / auto (one-touch for a third-party headset, level for an Icom one) / level / one-touch */
    uint16_t hs_tot;            /* bthstot=10..600 s (default 180): the hard time-out of a headset key (the shorter of it and txtimeout) */
    uint8_t  hs_idle;           /* bthsidle=0..60 s (default 0 = never): audio link (SCO) off (1B) after this long without activity */
    uint8_t  hs_mic;            /* 20261216v07: bthsmic=0..30 dB (default BT_HS_MIC_DEF): the IF-DSP's BT MOD gain (7E 0A 00 gg, 25Q) */
};
extern struct bt_cfg bt_cfg;
void btcfg_load(void);          /* the keys from the settings store (start, and after a SETTINGS_PUT of one) */
int  btcfg_check(const char *kv);                   /* SETTINGS_PUT: 0 not a BT key, 1 a valid one (store, load, apply), < 0 -O705_E* */
int  btcfg_get(char *kv, int cap);                  /* SETTINGS_GET: 1 = answered here (btpin "***", btstat), 0 = the store's */
int  btsvc_stat(char *o, int cap);                  /* one short line for MENU > Bluetooth > Status */
int  btsvc_hs_action(const char *kv);       /* 20261216v05: bthsscan=1 / bthspick=<n> / bthsconn=1 / bthsdisc=1 -> O705_* */
int  btsvc_hs_get(const char *k, char *o, int cap);   /* 20261216v05: bthsstat / bthsscan / bthsscan<n> (value only); -1 = not one */
void btsvc_apply(void);         /* the settings changed: on / off / new name / new policy, at the next poll */

/* ---- bt_inc.c: the driver's non-blocking layer (main loop only; every call returns within one UART FIFO of bytes) */
int  bti_power_step(void);      /* 0 = in progress, 1 = up (15 seen, settings answered), < 0 = failed (powered down again) */
void bti_power_off(void);       /* pins low, SCIF4 off (no wait; the polite 00 request is the service's: bti_req(0x00)) */
int  bti_up(void);              /* 1 = powered by us and running */
int  bti_lost(void);            /* 1 = the supply was taken away by another function since the last power-up (cleared by power-up) */
int  bti_restarted(void);       /* 1 = the module restarted by itself (unasked 15) since the last call (cleared by the call) */
void bti_pump(void);            /* receive: module events (-> diag's parser) and data frames (-> the data ring); transmit the data ring */
int  bti_req(uint8_t cmd, const uint8_t *p, int n, uint8_t reply);  /* a module request FE F1 cmd p FD (escaped by the caller where
                                 * needed); reply = the event awaited (0xFF none): 0 sent, -1 not now (data frame in flight), -2 error */
int  bti_req_done(void);        /* 1 = the awaited reply came (bti_reply_*), 0 = not yet */
const uint8_t *bti_reply(int *n);
int  bti_radio(void);           /* 1 = radio enabled (01 01 answered) */
void bti_radio_set(int on);     /* the service saw 01 answered: radio on / off (off: pairing reception off too) */
int  bti_discoverable(void);    /* the last 28 answer */
int  bti_datalink(void);        /* 1 = the SPP data link is up (event 1F, not yet 20) */
int  bti_auth(uint8_t *type);   /* 1 = an auth request (06) is waiting: *type 0 PIN, 1 numeric comparison, 2 passkey notification */
int  bti_auth_answer(int accept, const char *pin);  /* 06 00 [pin] / 06 01 ["0"]: 0 sent */
int  bti_pair_result(void);     /* the last pairing result (05) since the last call: -1 none, 0 paired, > 0 failed */
const char *bti_info(void), *bti_name(void), *bti_addr(void), *bti_peer(void);
int  bti_paired(void);          /* paired devices in the module's list (0C) */
/* 20261216v05: the headset (docs/BT_HEADSET_PLAN.md 6 / 8): requests (escaped here) and what the module said. 0 = sent, -1 not now, -2 error */
int  bti_hs_search(void);                   /* 02 00 (headsets); the results 02 collected by diag's parser (10 at most), 03 = done */
int  bti_hs_search_stop(void);              /* 04 */
int  bti_searching(void);                   /* 1 = a search runs (no 03 yet) */
int  bti_found(int i, char *name, int cap, uint8_t bd[6], uint8_t cod[3]);   /* search result i: 1 = there */
int  bti_found_n(void);
int  bti_hs_pair(const uint8_t bd[6], const uint8_t cod[3]);   /* 05 bd cod */
int  bti_auth_bd(uint8_t bd[6]);            /* the address of the waiting auth request (06): 1 = one waits */
int  bti_hs_connect(int prof, const uint8_t bd[6], uint8_t tail);   /* 07 prof bd tail (prof 0 HFP, 1 HSP; tail 03 menu, 01 auto) */
int  bti_conn_result(void);                 /* the last 07 answer since the call: -1 none, 0 ok, > 0 refused */
int  bti_hs_disconnect(const uint8_t bd[6]);   /* 08 00 00 bd */
int  bti_hs_audio(int on, const uint8_t bd[6]);   /* 1A bd (audio link on) / 1B bd (off) */
int  bti_audio_result(int *on);             /* the last 1A / 1B answer since the call: -1 none, else its status (*on = 1 for 1A) */
int  bti_hs_last(void);                     /* 0E 00 (the last headset), awaited: bti_reply */
int  bti_reply_bd(int off, uint8_t bd[6]);  /* an (escaped) address at byte off of the last awaited reply: 1 = read */
/* 20261216v07 */
void bti_irq(void);              /* the 1 kHz interrupt (tick.c): SCIF4's receive FIFO into the ring (16 bytes = 2.1 ms: a main-loop pass is longer) */
uint32_t bti_rx_overruns(void); /* bytes lost: SCIF4 overruns (ORER) + ring full */
int  bti_hs_hfp(void);          /* 1 = the connected headset sent 21 / 22 (VGS / VGM): HFP */
int  bti_paired_rec(int i, char *name, int cap, uint8_t bd[6], int *type);   /* record i of the module's paired list (0C): 1 = there */
int  bti_hs_conn(uint8_t bd[6]);            /* 1 = a headset is connected (event 16 type 00, not 17 yet) */
int  bti_hs_drop_reason(void);              /* the reason byte of the last 17 of the headset (-1 none) */
int  bti_paired_hs(int i, char *name, int cap, uint8_t bd[6]);   /* the i-th paired HEADSET in the 0C list: 1 = there */
uint32_t bti_counts(uint32_t *rx_frames, uint32_t *rx_data, uint32_t *tx_data, uint32_t *rx_drop);
/* the data channel (ext.h link of the session) */
int  bti_read(void *buf, int max);
int  bti_write(const void *buf, int n);
int  bti_space(void);
void bti_data_reset(void);

/* ---- btsvc.c */
void btsvc_poll(void);          /* rtcore_poll: the state machine (non-blocking) */
int  btsvc_describe(char *o, int cap);                  /* `bt status` lines ('\n' separated): never the PIN */
int  btsvc_console(const char *arg, char *o, int cap);  /* `bt ...` */
extern uint32_t btsvc_poll_us_max;                      /* longest btsvc_poll() pass (us) since start (tests: the stall) */
extern uint32_t btsvc_close_us_max;                     /* longest ext_close() inside a pass */
extern uint32_t btsvc_state;                            /* (tests) S_* */
#endif
