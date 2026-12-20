/* open705 product firmware - the transmitter (milestone M2): rtcore/tx.c (state machine, interlocks), tick.c (1 kHz IRQ),
 * tx_tab.c (stock band table data). docs/API.md 9 (API 0.4). */
#ifndef TX_H
#define TX_H
#include <stdint.h>
#ifndef TX_BUILD
#define TX_BUILD 0
#endif
#define TX_NBAND 29
struct tx_band { uint32_t lo; uint8_t b[20]; };            /* b[k] = byte +4+k of the stock table entry */
extern const struct tx_band tx_band[TX_NBAND];

/* tick.c */
extern volatile uint32_t tick_ms;
extern volatile uint32_t tick_skips;        /* 20261216v01: ms counted without their own interrupt (it came >= 1 ms late) */
extern int tick_on;
void tick_init(void);
uint32_t irq_save(void);
void irq_restore(uint32_t c);

/* tx.c */
void tx_irq(uint32_t now);                  /* from the 1 kHz interrupt: interlocks of a keyed transmitter */
int  tx_command(uint16_t type, const uint8_t *p, uint16_t n, int *detail);   /* TX_ARM / PTT / TX_HEARTBEAT / TX_ABORT */
void tx_poll(void);                         /* main loop */
void tx_safe(void);                         /* safe_state(): SCTXS low, pins only */
void tx_power_key(void);                    /* v04: the POWER key went down: un-key (TX_ABORT) */
int  tx_rx_busy(void);                      /* 1 = the transmitter holds the IF-DSP / RF path: receive commands wait (ESTATE) */
void tx_bt_set(int link, int mode, unsigned tot_s);   /* 20261216v05 (btsvc.c): link 1 = a headset connected; PTT mode 0 off, 1 level, 2 one-touch; tot_s =
                                             * the headset key's hard time-out (10..600; the shorter of it and txtimeout applies). link 0 while keyed by it = un-keyed */
int  tx_bt_active(void);                    /* 20261216v05: 1 = the headset PTT asks for transmit or keyed it (btsvc: activity) */
int  tx_bt_describe(char *o, int cap);      /* 20261216v05: one line for `bt status` */
extern volatile uint8_t tx_bt_link;
void tx_rx_note(uint16_t type, const uint8_t *p, int status);   /* rtcore.c: what the receiver was told (frequency, mode, scope) */
void tx_vfo_note(void);                     /* 0.9 (vfo.c): split / dTX / the other VFO changed - the TX warning flags follow vfo_tx_hz() */
int  tx_setting(const char *kv, int put, char *out, int cap);  /* txenable / txtimeout: 1 = handled (status in *out[0]) */
int  tx_send_check(const char *kv);         /* 20261218v29: SETTINGS_PUT of sendout / sendin / txdelayhf / txdelay50 / txdelay144 / txdelay430:
                                             * 0 not one of them, 1 valid (store it, then tx_send_load), -O705_ERANGE */
void tx_send_load(void);                    /* 20261218v29: those keys from the settings store (start, after a SETTINGS_PUT of one) */
int  tx_mic_check(const char *kv);          /* 20261219v15: SETTINGS_PUT of micssb / micam / micfm / micbtssb / micbtam / micbtfm: 0 not one of them,
                                             * 1 valid (store it, then tx_mic_load), -O705_ERANGE */
void tx_mic_load(void);                     /* 20261219v15: the MIC gain slots from the settings store (start, after a SETTINGS_PUT of one) */
int  tx_micgain_civ(int set, unsigned v);   /* 20261219v15: CI-V 14 0B - read: the current slot 0..255; set 0..255: 0 = taken, -1 refused */
int  tx_frame_ok(const uint8_t *f, int n);  /* hmi.c diag_tx_frame_ok: the sub-CPU frames of a running transmission */
int  tx_sub_txbit(void);                    /* v14: 1 = the sub-CPU's command byte 0B bit 0 (TX bit) is set by the transmitter: any frame
                                             * writing byte 0B must keep it (panel.c key request = FC 0B 0D FE then), else the open sub
                                             * firmware closes the hold for good (sub/subfw/diag.c:109, reason 5) */
int  tx_describe(char *o, int cap);         /* console `tx` */
int  tx_console(const char *arg, char *o, int cap);
void tx_ka_hook(void);                      /* v25: FD 31 keep-alive if due (the UI's api_sample() during long draws) */
void tx_send_hook(void);                    /* 20261218v29: main.c (top level of the main loop): a key-up whose SEND-jack TX delay is over */
void tx_cw_pump(void);                      /* v12: the CW key words of a keyed CW transmission (rtcore_poll, the UI's api_sample()) */
extern volatile uint8_t tx_link_main;       /* v21: > 0 while the main loop works the IF-DSP link (the interrupt then sends no CW key word) */
extern uint8_t tx_bl_level;                 /* last BACKLIGHT level (the sub-CPU's mode change clears it) */

/* rtcore.c (20261216v01, M3/M4 timing): the main-loop profile. rt_prof_cur = the participant running now; rt_prof_ms[] = its longest
 * call (ms, tick_ms) while the transmitter holds the IF-DSP; the 1 kHz interrupt counts, by participant, the ticks with the FD 31 keep-alive
 * overdue (rt_prof_ka_late) and with a CW key word due but kept from the interrupt (rt_prof_cw_late) - tests, console `tx prof` */
enum { RT_P_LOOP = 0, RT_P_INPUT, RT_P_PORTS, RT_P_CONSOLE, RT_P_WLAN, RT_P_BT, RT_P_EXT, RT_P_RX, RT_P_TX, RT_P_CW, RT_P_POWER,
       RT_P_IQ, RT_P_UTC, RT_P_APP, RT_P_DG, RT_P_CONFIRM, RT_P_TXREF, RT_P_TXMON, RT_P_TXSCOPE, RT_P_KA, RT_P_N };
extern volatile uint8_t rt_prof_cur;
extern uint32_t rt_prof_ms[RT_P_N], rt_prof_ka_late[RT_P_N], rt_prof_cw_late[RT_P_N];
uint32_t rt_prof_begin(int p);              /* the cycle counter; rt_prof_cur = p */
void rt_prof_end(int p, uint32_t c0);       /* rt_prof_ms[p] (while tx_rx_busy), rt_prof_cur = RT_P_LOOP */
int  rt_prof_describe(char *o, int cap);

/* rx.c (v21): the equalizer payload of 7E 08 (TX, tx.c) / 7E 09 (RX), IF-DSP 23W, dsp/CONTRACT.md 7 */
uint32_t eq_word(int on, const int8_t g[3]);    /* bit 15 on, 14..10 low, 9..5 mid, 4..0 high; index = dB + 10 */
int  eq_parse(const char *s, uint8_t *on, int8_t g[3]);    /* "on,L,M,H" (0|1, -10..+10 dB): 0 = taken */
int  eq_args(const char *p, uint8_t *on, int8_t g[3]);     /* console: "L M H" (sets, on) / "on" / "off": 0 = taken */
int  eq_text(char *o, int cap, int on, const int8_t g[3]); /* "ON +3/0/-2 dB" (low / mid / high) */
int  rx_setting(const char *kv, int put, char *out, int cap);   /* rxeq: 1 = handled, -status = refused, 0 = not this key */
int  rx_eq_console(const char *arg, char *o, int cap);     /* console `rx eq ...` */
void rx_bt_route(int route, unsigned lvl_pct);   /* 20261216v05 (btsvc.c): headset audio 0 off, 1 headset only, 2 headset + speaker; the headset level 0..100 % */
void rx_bt_mic(unsigned db);    /* 20261216v07 (btsvc.c): the headset mic gain 0..30 dB = the IF-DSP's 7E 0A 00 gg (25Q), sent while a headset is on */
unsigned rx_bt_mic_db(void);    /* 20261216v07: that gain (tx.c sends it again at every key-up by the headset) */
int  rx_af_open(void);                      /* 20261216v05: 1 = receive audio passes the gate (running, not held, squelch open, not muted) */

/* cw.c (v12): the keyer also runs for a CW transmission (practice off); its key edges, time-stamped, for tx.c */
void cw_tx(int on);                         /* 1 = run the keyer for transmit (armed in CW / CW-R), 0 = only for practice */
uint32_t cw_us(void);                       /* the keyer's microsecond clock */
int  cw_edge_peek(uint32_t *t_us, int *key);    /* 1 = an edge is queued (oldest) */
void cw_edge_pop(void);
void cw_edge_flush(void);
int  cw_key_now(void);                      /* the keyer's output now */
void input_irq(void);                       /* panel.c: the encoders every millisecond from the interrupt (v13) */
void cw_irq(uint32_t now_ms);               /* tick.c: the KEY jack sampled every millisecond in the interrupt (v12) */
#endif
