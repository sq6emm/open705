/* open705 product firmware - RT-core declarations (the only layer that touches hardware; PRODUCT_FW_PLAN 1).
 * The shared sources come unchanged: main/bootloader/core/{util,sdhi,diskio}.c + main/bootloader/core/fatfs (through main/bootloader/core/svc.h, the bootloader's own
 * header), main/probes/common/lcd.c (through the pr_* shim in prshim.c) and main/drivers/subcpu.c (sub-CPU link, backlight). */
#ifndef RT_H
#define RT_H
#include "svc.h"
#include "o705api.h"

/* ---- version (main/firmware/Makefile: FW_VERSION = YYYYMMDDvNN, BUILD_ID = 12-hex source id) ---- */
#ifndef FW_VERSION
#define FW_VERSION "unversioned"
#endif
#ifndef FW_BUILD_ID
#define FW_BUILD_ID "unknown"
#endif
#define FW_LOAD 0x20100000u
#define CONFIRM_AFTER_MS 2000u              /* PRODUCT_FW_PLAN 4.1 step 7: confirm() after 2 s of main-loop life */

/* ---- plat.c: time base, watchdog (always on in RUN), LED, POWER key, reset ---- */
int  timebase_init(void);                   /* 0 = OSTM1, 1 = PMU fallback */
void wdt_start(void);                       /* longest period (~126 ms), fed by every bounded wait and the main loop */
void wdt_feed(void);
int  wdt_running(void);
void led_init(void);
void led_set(int on);
int  pwrk_pressed(void);
void safe_state(void);                      /* single exit of every fault: nothing switched on in M0, LED off */
extern uint32_t boot_flags;

/* ---- log.c: RAM log ring (read by the emulation rig: ring / ring_w / ring_n) ---- */
int  log_printf(const char *fmt, ...);

/* ---- boot.c: bootloader service block + confirm() ---- */
extern uint32_t boot_r1;
extern int bl_confirm_result;               /* -100 = not called (yet / no block), else confirm()'s return */
extern uint32_t bl_version, bl_attempt, bl_streak;
extern char bl_text[33];
int  boot_block_read(void);                 /* 1 = valid service block at r1 (read only, copied out) */
extern char bl_family;                      /* 2026-12-22: the starting bootloader's ICOM family from its ID block in RAM: 'E', 'J', 0 unknown (boot.c) */
void bl_family_read(void);
void boot_confirm_poll(uint32_t loop_ms);   /* main loop: calls confirm() once, at loop_ms >= CONFIRM_AFTER_MS */
int  boot_confirmed(void);                  /* 1 = confirm() was called this start */

/* ---- fault.c ---- */
struct fw_crumb { uint32_t magic, kind, pc, lr, addr, step; };
#define FW_CRUMB ((volatile struct fw_crumb *)0x209E0000u)
#define FW_CRUMB_MAGIC 0x46415554u          /* "FAUT": the last start ended in a fault */
/* 20261218: the main-loop hang detector (tick.c hang_tick): no rtcore_poll pass for HANG_MS while the 1 kHz tick runs (a loop that
 * keeps feeding the watchdog: owner's radio stuck in the FT8 screen, audio on, UI / keys / console dead) -> 8 PCs the tick interrupted,
 * 12 ms apart, in FW_HANG_PCS, the crumb with kind EXC_HANG (pc = the first sample, step = rt_prof_cur), then the watchdog no longer
 * fed: reset, the next start logs it */
#define EXC_HANG 8
#define EXC_LATE 11                         /* (v21) tick.c late_tick: no watchdog feed for 80 ms, the reset ~46 ms away */
#define EXC_STARVE 10                       /* (v20) plat.c wdt_feed: fed while the 1 kHz interrupt stood still */
#define EXC_IRQSTOP 9                       /* (v19) tick.c irq_watch: the 1 kHz interrupt stopped */
void irq_watch(void);
#define FW_HANG_PCS ((volatile uint32_t *)0x209E0040u)
#define HANG_MS 30000u
extern volatile uint32_t rt_passes, irq_pc;
void wdt_hold_off(void);
extern const char *volatile fw_step;        /* boot step running now (fault record) */

/* ---- power.c: wake source (PRODUCT_FW_PLAN 4.1 step 3, M_POWER 6) ---- */
#define WAKE_ALL 0x2418u                    /* DSSSR / DSFR: /VBUS 2000, POWER 0400, BTDET 0010, DCIN 0008 */
#define WAKE_KEY 0x0400u
extern uint16_t wake_flags;
int  power_wake_read(void);                 /* 1 = woken by a supply source and not by the key: charge-only start */
void power_charge_only(void);               /* 20261225: the charge-only start = charging while off (power.c 4.); never returns */
const char *power_wake_name(void);

/* ---- hmi.c: LCD + backlight ---- */
int  hmi_init(void);                        /* 0 = picture running (LCD), backlight through the sub-CPU */
extern int hmi_lcd_ok, hmi_sub_ok;
int  hmi_rx_led(int on);                    /* v09: the sub-CPU's RX LED (FC 02 01 FE / FC 02 00 FE); 0 = sent */

/* ---- rtcore.c: the API (rings, checks, ACK, events) ---- */
void rtcore_init(void);                     /* rings set up, EV_BOOT (+ EV_FAULT of the previous start) queued */
void rtcore_poll(void);                     /* every main-loop pass: watchdog, POWER key, commands of both ports, receiver */
int  rtcore_boot_event(void);               /* EV_BOOT: once the card and the settings are known, again when confirm() returned */
void rt_fault_take(void);                   /* previous start's fault record -> EV_FAULT, record cleared */
int  rt_event(uint16_t type, const void *payload, uint16_t n);     /* to the application's event ring; 0 = ring full (counted) */
int  rt_app_event(uint16_t type, const void *payload, uint16_t n); /* 20261219v15: to the application only (not to the external sessions) */
int  rt_setting_get(struct o705_setting *s);  /* 20261223v04: SETTINGS_GET without a port (s->kv "key" -> "key=value"): an O705_* status */
int  rt_setting_put(const char *kv, int *detail);   /* 20261223v04: SETTINGS_PUT without a port (kv: O705_SETTING_MAX bytes): an O705_* status */
int  civ_cfg_check(const char *kv);         /* 20261223v04 (civ.c): 1 = a CI-V key with a valid value, -O705_ERANGE bad, 0 not one */
void civ_cfg_load(void);                    /* the CI-V keys from the store (start, after a put) */
int  civ_cfg_get(char *kv, int cap);        /* "key" -> "key=value" of a CI-V key (the live value): 1 = taken */
const char *rt_version(void);               /* "fw <YYYYMMDDvNN> <id>" */
extern uint32_t rt_cmds, rt_bad, rt_acks, rt_ev_drops;

/* ---- rx.c: the receiver (M1.2) ---- */
#define RX_HZ_MIN 30000u
#define RX_HZ_MAX 470000000u
int  rx_command(uint16_t type, const uint8_t *p, uint16_t n, int *detail);   /* the receive commands of o705api.h: an O705_* status */
int  rx_running(void);
int  rx_fpga_word(uint32_t w);              /* 20261219v02: AD / AE words for the FPGA's DV boot buffer through the receive link; 0 = sent */
int  dvdsp_console(const char *a, char *o, int cap);   /* 20261219v02: the DV-DSP coprocessor, phase 1 (dvdsp.c, docs/DVDSP.md) */
void dvdsp_poll(void);
int  dvdsp_state(void);
int  rx_sub_version(void);       /* 20261218v13: the open sub firmware version, cached (rx.c) */
unsigned rx_if_plan(void);      /* 20261219v13: the first-LO plan the sub-CPU tunes with (sub/subfw/ifplan.h IFP_*; rx.c) */
int  rx_sub_tune_args(uint32_t hz, uint8_t a[5]);   /* 20261219v13: the FD 15 arguments for hz (4 or 5 bytes: with the plan from 2.12) */
int  rx_codec_board(void);       /* 20261218v17: bit 0 IC251, bit 1 IC301 an AK4951 (clear: ICOM's 0x18 codec); -1 no answer (rx.c) */
void rx_poll(void);                         /* main loop: meter, lock watch, EV_STATE on change */
void rx_safe(void);                         /* safe_state(): receive path idle, FPGA / DSP in reset (rails dropped by the caller) */
int  rx_describe(char *o, int cap);           /* one line for the service console */
int  rx_level(int which);                    /* 20261220v69 (CI-V 14 01 / 02 / 03): the operator's AF (1) / RF gain (2) / SQL (3) 0..255, -1 otherwise */
/* M1.5: scope stream, CW side tone */
int  rx_scope_cfg(const struct o705_scope_cfg *c);
int  rx_scope_open(const struct o705_stream_open *o);
int  rx_scope_close(void);
void rx_after_tx(void);                     /* v05: tx.c give_back: the receiver is back - meter / squelch / PAVG settle first (RX_SETTLE_MS) */
extern uint32_t rx_settles;                 /* v05: settle windows completed (tests) */
int  rx_scope_tx(int on);               /* v22: the panorama while transmitting (IF-DSP 23Y: the transmit output); 1 = done */
void rx_scope_tx_poll(uint32_t t);      /* v22: its frames into the scope ring (tx_poll, while keyed) */
extern uint32_t rx_scope_tx_frames;     /* v22: frames forwarded while transmitting */
extern uint32_t rx_scope_tx_dropped;    /* v23: frames read and dropped (`tx scope nodraw`) */
extern uint8_t rx_scope_tx_drop;        /* v23: 1 = drop the transmit monitor frames (`tx scope nodraw`) */
int  rx_cw_stone(void);                     /* 1 = the side tone is the IF-DSP's own (capability bit 7, practice on) */
int  rx_cw_tone(int on, unsigned pitch_hz); /* 0 = sent */
void rx_cw_level(unsigned pct);
int  rx_scope_describe(char *o, int cap);     /* the console's `scope` line */
int  rx_caps_bits(void);                    /* the running program's 7E 00 capability bits, -1 = none / not running */
int  rx_usb_if_get(void);
int  rx_usb_if_set(unsigned mode);
/* 20261218: split / RIT / dTX / XFC (vfo.c, API 0.9): the receiver keeps the selected VFO (the dial), vfo.c the rest */
uint32_t rx_dial_hz(void);
int  rx_dial_mode(void);                    /* enum o705_mode of the dial */
int  rx_dial_filter(void);
uint32_t rx_tuned_hz(void);                 /* where the receiver listens: dial + RIT, or the transmit frequency while XFC is held */
void rx_state_mark(void);                   /* EV_STATE due */
int  rx_vfo_retune(void);                       /* the dial again with vfo.c's offset now (ESTATE while the transmitter holds the IF-DSP) */
uint32_t vfo_tx_hz(void);                   /* where the transmitter keys: the selected VFO, split: the unselected one; + the shift with dTX */
/* 20261218 (PMR446, FM tones; tone.c): the tone tokens of txtone / rxtone - "0", "c<Hz x 10>" (the IF-DSP's 51 CTCSS tones), "d<ooo>n|i" (DCS) */
#define TONE_NCTCSS 51
int  tone_parse(const char *s, int *kind, int *val);    /* 0 ok: kind 0 off, 1 CTCSS (val = table index), 2 DCS normal, 3 DCS inverted (val = 9-bit code) */
int  tone_text(char *o, int cap, int kind, int val);
int  tone_ctcss_dhz(int idx);               /* the table: Hz x 10 of index idx (0 = none) */
/* 20261225 (issue #8; memch.c): the memory channels 00..99 - RAM, \OPEN705\MEMORY.CSV (CHIRP columns) on the SD card */
struct memch { uint32_t hz; int32_t ofs; uint16_t rtone, ctone, dcs; uint8_t used, mode, fil, dup, tmode, pol; char name[17]; };   /* mode = enum o705_mode; dup 0 / 1 - / 2 +; ofs Hz; tmode 0 OFF 1 TONE 2 TSQL 3 DTCS; tones Hz x 10; dcs 9 bits; pol 1 = inverted */
int  memch_n(void), memch_used(void), memch_sel(void);
void memch_select(int n);
const struct memch *memch_get(int n);       /* NULL = no such channel */
int  memch_set(int n, const struct memch *m);   /* NULL / not used = clear; saved to the card 2 s after the last change */
int  memch_recall(int n);                   /* EV_SETTING memgo to the application (it tunes): 0 sent */
int  memch_setting(const char *kv, int put, char *out, int cap);   /* mem<NN> / memsel / memstat / memio */
int  memch_console(const char *a, char *o, int cap);               /* console `mem` */
void memch_poll(void);
int32_t vfo_rx_offset(uint32_t dial);       /* the receiver at dial + this (RIT, XFC) */
uint8_t vfo_state_bits(void);               /* EV_STATE.vfo (O705_SV_*) */
void vfo_get(struct o705_vfo *o);           /* EV_VFO payload (civ.c reads it) */
int  vfo_command(uint16_t type, const uint8_t *p, uint16_t n, int *detail);   /* VFO_OP, SET_FREQ vfo 1, SET_MODE rsv[0] 1 */
int  vfo_owns(uint16_t type, const uint8_t *p);
int  vfo_setting(const char *kv, int put, char *out, int cap);   /* SETTINGS_GET "vfo" */
void vfo_poll(void);                        /* main loop: the receiver follows a changed offset, EV_VFO on change */
void vfo_mark(void);
void vfo_xfc_drop(void);                    /* XFC released (receiver start / stop, a CI-V session ended) */
int  vfo_describe(char *o, int cap);        /* console `vfo` */
int  vfo_dup_describe(char *o, int cap);    /* 20261225: console `vfo`, the duplex line */

/* ---- panel.c: POWER key, panel keys, knobs, touch -> EV_KEY / EV_KNOB / EV_TOUCH (M1.5) */
void input_init(void);
void input_poll(void);
void input_sample(void);                    /* the encoders: every pass, bg_poll, api_sample() */
void input_dialdiv_set(int d);
extern int input_dialdiv;

/* ---- cw.c: CW keyer practice (M1.5) */
int  cw_set(const struct o705_cw *s);
void cw_sample(void);
void cw_poll(void);
int  cw_on(void);
void cw_safe(void);
int  cw_describe(char *o, int cap);
int  cw_lat_describe(char *o, int cap);
void cw_practice(int on);
int  rx_restart(int why);

/* ---- power.c: Vin / Vd (M1.5) + the gated charge manager (20261216, from main/diag/m_power.c) */
void power_poll(void);                      /* main loop: sub-CPU analog report in steps; after confirm() the charge manager (one I2C transaction a pass) */
void state_flush(void);                  /* 20261221v85: a transmission given back, the application's state put, every change not yet committed
                                         * written (bounded 1 s): before power-off AND before every reset of our own (console reboot / bootmenu, REBOOT_BL) */
void power_off(const char *why);           /* v08: deep standby, wake by the POWER key; the charger left inhibited first; never returns */
int  pw_on_pack(void);                      /* 20261223v04 (CI-V 1A 0B): 1 = running on the battery pack alone (no DC jack, no USB supply) */
int  pw_describe(char *o, int cap);         /* the console's `charger` lines ('\n' separated) */
int  power_ota_ok(char *why, int cap);       /* 20261224 (ota.c): 1 = a supply, or the pack at >= 50 % and not low; 0 = why not */
int  pw_console(const char *arg, char *o, int cap);     /* `charger [status] | events | on | off | tick <min>` */
extern uint32_t pw_cycles, pw_poll_us_max;
void power_sub_seen(const uint8_t *rep, int n);     /* panel.c: a sub-CPU report it read (the analog one the power module waits for goes to it) */
int  hmi_temp_pws(int on);                  /* hmi.c: the sub-CPU's TEMP_PWS (command byte 02 bit 2) kept in every byte-02 frame; 0 = sent */

/* ---- console.c: the USB CDC service console ---- */
void console_init(void);
void console_poll(void);

/* ---- eepcfg.c: the settings store (EEPROM block S, docs/EEPROM_PRODUCT_SETTINGS.md) ---- */
int  eepcfg_source(void);                   /* enum o705_settings_src */
int  eepcfg_active(void);                   /* 1 = the EEPROM store is in use (EEP_WRITE_ENABLE build, block read) */
int  eepcfg_get(struct o705_setting *s);    /* "key" -> "key=value" ("key=" when unknown): O705_OK */
int  eepcfg_put(const char *kv, int *detail);   /* "key=value": an O705_* status */
void eepcfg_poll(void);                     /* main loop: a commit deferred while keyed (20261216v03) */
void eepcfg_init(void);                     /* at start: the block read (EEP_WRITE_ENABLE build) or the built-in text */
/* 20261218v25: the operating state over power-off - the LAZY keys rstate / rstk<band> (docs/API.md 21): a change is in the RAM text
 * only; committed 60 s after the last lazy change (v85), with any normal commit, and by eepcfg_flush at power-off. 20261221v87: rstate / pmrch are
 * HOT keys - also into a ring of one-page slots inside block S ~1.5 s after the last change (eepcfg.c "hot ring") */
int  eepcfg_flush(uint32_t max_ms);         /* power_off(): every change not yet committed, synchronously, past the 32-commit cap; an O705_* status */
int  eepcfg_lazy_put(const char *kv);       /* "key=value" into the store (app_state_save's put); an O705_* status */
int  eepcfg_state_console(const char *a, char *o, int cap);   /* console `state [save]` ('\n' separated lines) */
void app_state_save(int (*put)(const char *kv));   /* the application's hook (weak, app/radio.c): its operating state now, through put */

/* ---- sd.c ---- */
int  sd_mount(void);                        /* 0 mounted, 1 no card, <0 error */
extern int sd_mounted;

/* ---- M3 (docs/M3_PLAN.md WP0) ---- */
/* iq.c (WP2): the IQ stream from the IF-DSP (SSIF5 DMA -> struct o705_iqring at O705_IQ_AREA) */
void iq_init(void);                         /* rtcore_init: ring header set up (magic, sizes), stream closed */
int  iq_open(const struct o705_stream_open *o);     /* STREAM_OPEN kind IQ: an O705_* status */
int  iq_close(void);                        /* STREAM_CLOSE(O705_RING_IQ) */
void iq_poll(void);                         /* rtcore_poll: DMA sets -> ring */
uint32_t iq_cap_flags(void);                /* O705_CAP_IQ when the running program offers the stream, else 0 */
void iq_safe(void);                         /* safe_state / RX stop: DMA stopped, stream closed */
int  iq_console(const char *args, char *o, int cap);   /* `iq stat|...` lines ('\n' separated) */
/* utc.c (WP2): UTC base for api_utc_get (RTC seed, TIME_SET) */
void utc_init(void);
int  utc_set(const struct o705_time *t);    /* TIME_SET: an O705_* status */
int  utc_offer_msg(const struct o705_time_offer *o);   /* 0.9 TIME_OFFER (DCF77 / e-CzasPL): an O705_* status */
int  imgsave_cmd(const struct o705_img_save *m);   /* 20261218 IMG_SAVE (rtcore/imgsave.c): an O705_* status */
void imgsave_poll(void);                    /* the save in the background, a few rows a pass */
void utc_poll(void);                        /* 1 Hz: RTC re-read / quality */
int  utc_console(const char *args, char *o, int cap);
/* mmu.c (WP1): flat map + D-cache, enabled once after confirm() (MMU=0 build: never) */
void mmu_after_confirm(void);
int  mmu_on(void);
void mmu_sync_code(uint32_t a, uint32_t n);  /* 20261219: after writing code to RAM (rtcore/vplay.c) */
/* plat.c (WP1): free-running microseconds, wraps at 2^32 (digi_set_clock) */
uint32_t rt_us_now(void);
/* M3-B (WP2): rx.c <-> iq.c / utc.c */
int  rx_iq_word(uint32_t w);                /* 7E 00 / 7E 01 / 7E 03 to the IF-DSP through the receive guard: an O705_* status */
int  rx_wide_word(uint32_t w);              /* wide IQ: AB mm gg oo to the FPGA / IF-DSP through the receive guard (never AC = transmit) */
extern int rx_wide_iq;                      /* wide IQ stream on: the FPGA scope links carry samples, spans 4..8 refused */
void iqw_init(void);                        /* rtcore/iqw.c (docs/BANDWIDTH.md): the wide IQ stream 96 / 192 / 384 kS/s */
int  iqw_open(unsigned mode, unsigned gain, unsigned pat);   /* mode 1..3, gain 2^0..2^15, pat 1 = the FPGA's counter pattern: an O705_* status */
int  iqw_close(void);
int  iqw_gain(unsigned gain);
int  iqw_is_open(void);
unsigned iqw_read(uint32_t *dst, unsigned max_frames);   /* whole 48 kHz frames (2 or 4 words each), oldest first: the count */
void iqw_poll(void);
void iqw_rx_stopped(void);
void iqw_safe(void);
int  iqw_console(const char *args, char *o, int cap);
int  iq_is_open(void);                      /* iq.c: the 12 kS/s stream is wanted */
void datv_poll(void);                       /* rtcore/datv.c: DVB-S receive on the wide IQ stream (a slice of work per call) */
int  datv_open(uint32_t symrate, unsigned rate);   /* rate 0..4 = 1/2 .. 7/8, 5 = search */
int  datv_close(void);
int  datv_console(const char *args, char *o, int cap);
struct o705_datv;
void datv_status(struct o705_datv *d);       /* 20261219: the receiver part of api_datv_get */
void vplay_poll(void);                       /* rtcore/vplay.c (docs/DATV_VIDEO.md): the DATV picture player, a coroutine slice per call */
int  vplay_open(void);
void vplay_close(void);
int  vplay_arena_busy(void);                 /* 1 while the player holds the decoder arena (dg_start refuses) */
int  vplay_console(const char *args, char *o, int cap);
void iq_rx_stopped(void);                   /* rx.c stop(): the SSIF5 DMA off (rx_restart keeps the stream wanted) */
void iq_rx_started(void);                   /* rx.c start() done: 7E 01 02 00 again when the stream is open, epoch + 1 */
int  utc_setting(const char *kv, int put, char *out, int cap);   /* utc_off=<minutes> (RAM): 1 handled, -status refused, 0 not this key */
/* 20261219v12: the CPU audio paths (rtcore/apath.c, apath.h; IF-DSP 27A words 7E 0C / 7E 0D, dsp/CONTRACT.md 7.2) */
int  rx_ap_word(uint32_t w);                /* 7E 0C / 7E 0D through the receive guard (receive only): an O705_* status */
int  tx_ap_word(uint32_t w);                /* 7E 0C / 7E 0D while the transmitter holds the IF-DSP: 0 = sent */
void apath_rx_started(void);                /* rx.c start() done: the 7E 0D state (mute) again */
void apath_cap_reset(void);                 /* ask the IF-DSP for the paths again (tests)  */
void apath_poll(void);                      /* main loop: the receive playback's idle stop, the words after a transmission */
void apath_key_end(void);                   /* txa.c txa_key(0): the transmission's stream stopped */
void apath_rx_fill(uint32_t *frames, uint32_t n);   /* txa.c: n DCR_PLAY frames of the receive playback (L = sample << 16, R = 0) */
int  txa_play_start(void);                  /* txa.c: SSIF0 transmit in receive for the playback (0 = running) */
void txa_play_stop(void);
int  txa_play_running(void);
int  txa_rxlink_on(void);                   /* (issue 7) SSIF0 runs in receive: the playback and / or the recorder (iq.c keeps the clock) */
int  apath_describe(char *o, int cap);
/* ---- rec.c: the tape recorder (GitHub issue 7, docs/API.md 33) ---- */
void rec_poll(void);
void rec_card_gone(void);                   /* sd.c: the card went (no FatFs call) */
void rec_finish(void);                      /* power.c state_flush: the file closed now */
int  rec_put(const char *kv);               /* SETTINGS_PUT: 0 not ours, 1 done, 2 stored key, < 0 -error */
int  rec_get(char *kv, int cap);
void rec_cfg_load(void);
int  rec_console(const char *cmd, const char *a, char *o, int cap);
#endif
