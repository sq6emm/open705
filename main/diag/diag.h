/* open705 diagnostic firmware (first firmware-main) - common declarations.
 * Reuses main/bootloader/core/ sources unchanged (util, sha256, sdhi, diskio, fatfs, usb0) through main/bootloader/core/svc.h and the
 * probe library (main/probes/common lcd.c, rails.c, panel/touch.c, ...) through the pr_* shim in plat.c. */
#ifndef DIAG_H
#define DIAG_H
#include "svc.h"

#define DIAG_VERSION "0.8"
#define DIAG_LOAD    0x20100000u

/* ---- results ---- */
enum { T_NOTRUN = 0, T_PASS, T_FAIL, T_SKIP, T_UNKNOWN, T_WARN };   /* WARN: the function works, one check is not conclusive here */
enum {
    TF_PWRS   = 1,      /* needs the switched rails: the runner raises PWRS (stock idle pin set) around it */
    TF_TX     = 2,      /* group tx: never part of `run all`, only after tx-arm */
    TF_NOAUTO = 4,      /* not part of `run all` (interactive / disruptive) */
    TF_LCD    = 8,      /* draws on the whole screen: the result table is redrawn afterwards */
};
struct tctx { char msg[96]; };
typedef int (*test_fn)(struct tctx *c);
struct test {
    const char *name, *group, *what;
    test_fn fn;
    uint16_t limit_s;   /* time bound of the test (cooperative: every wait checks it) */
    uint8_t flags;
    const char *evid;   /* evidence level of the function tested (README) */
};
struct result { uint8_t st, ran; uint32_t ms; char msg[96]; };
extern const struct test tests[];
extern const int n_tests;
extern struct result results[];
extern const char *const unknown_list[];     /* functions with no evidence: reported, not tested */
extern const int n_unknown;

int  t_pass(struct tctx *c, const char *fmt, ...);
int  t_fail(struct tctx *c, const char *fmt, ...);
int  t_skip(struct tctx *c, const char *fmt, ...);
int  t_warn(struct tctx *c, const char *fmt, ...);
const char *st_name(int st);

/* ---- runner (fw.c) ---- */
int  run_one(int idx);                      /* -> status */
void run_all(void);
void run_group(const char *group);
int  test_find(const char *name);
void report_print(void);                    /* whole table -> console + REPORT.TXT */
int  test_expired(void);                    /* 1 = the running test's time is over or Ctrl-C was typed */
extern volatile int test_jb_armed;
extern uint32_t test_jb[12];
extern int tx_armed;
extern int run_counter;

/* ---- platform (plat.c) ---- */
extern uint32_t boot_flags;                 /* r0 at entry: bit0 = no auto-run, bit1 = quick RAM test */
#define BF_NOAUTO 1u
#define BF_QUICK  2u
void diag_poll(void);                       /* bg_poll + SD queue flush + UI events; top level only */
int  pll_locked(void);                      /* UNLK P0_4: 1 = the V/UHF synthesizer (LMX2571) is locked. Stock looks at it at 25 MHz and above */
int  abort_req(void);                       /* Ctrl-C seen (sticky until cleared) */
void abort_clear(void);
int  con_getc(void);                        /* -1 = none */
void wdt_guard(int on);                     /* watchdog guard used while PWRS is on */
int  wdt_guard_on(void);
void safe_state(void);                      /* fault path: rails off, flash back to XIP, watchdog off */
int  wait_ms(uint32_t ms);                  /* polls; returns 1 when the test expired */
extern int pwrs_refs;

/* ---- output (out.c) ---- */
void dprintf(const char *fmt, ...);         /* console line (+ RAM log), never blocks */
void rprintf(const char *fmt, ...);         /* report line: console + \DIAG\REPORT.TXT + RAM log */
void out_pump(void);                        /* console queue -> USB */
void con_raw(const char *s, int n);          /* raw bytes through the console queue (prompt, echo) */
uint32_t out_queued(void);                  /* bytes in the console queue that the host has not taken yet (of 65536) */
int  m_shot_line(const char *line);         /* 1 = the console line is `screenshot ...` / `shot ...` */
void m_shot_cmd(char *arg);                 /* m_shot.c: `screenshot` / `shot` (SHOT.md) */
void sdq_flush(void);                       /* queued file lines -> SD (only with the rails off) */
void out_sd_attach(void);
/* SD card state (out.c, 0.5): card-detect watched by the idle loop; removal drops the mount + output files */
void sd_poll(void);                         /* idle loop: removal / insertion (one log line each) */
int  sd_card_present(void);                 /* SDHI card-detect level (SD_INFO1 bit 5) */
int  sd_use(void);                          /* before any SD use: 0 ready, 1 no card, <0 = sd_init error; re-inits + re-mounts if needed */
void sd_drop(void);
/* LCD page INPUTS (inputs.c, 0.5) */
void inputs_poll(void); void inputs_suspend(void); void inputs_sample(void); void inputs_draw(void);
void inputs_fault_reset(void); void inputs_touch(int x, int y, int pen);
int  ui_inputs_page(void); void ui_touch_swallow(void);
extern int inp_active;
extern int sd_mounted, out_sd_ok;
extern uint32_t out_dropped;

/* ---- UI (ui.c) ---- */
int  ui_init(void);                         /* LCD + sub-CPU mode 2 + backlight; 0 ok */
void ui_redraw(void);
void ui_status(const char *fmt, ...);
void ui_poll(void);                         /* touch buttons + POWER key gestures */
void ui_next_page(void);
extern int ui_lcd_ok, ui_sub_ok, ui_page, ui_hold;
extern int ui_req_rerun;

/* ---- QSPI read-only (qspi.c) ---- */
int  qspi_probe(uint32_t *id, uint32_t *sr);
void qspi_force_xip(void);

/* ---- rails helper (fw.c) ---- */
int  rails_get(void);                       /* 1 = PWRS on (ref-counted), 0 = refused */
void rails_put(void);

/* ---- receive path (rf_path.c, 0.6) ---- */
int  rfp_cmd(const char *cmd, const char *arg);     /* band / bpf / lpf / preamp / att / rfpath / rfoff; 1 = handled */
int  rfp_band(int row);                     /* stock receive frames of band-table row 0..28; 0 ok */
int  rfp_off(void);                         /* back to the idle state (chains zero, RESL low, PWRS reference given back) */
void rfp_fault_reset(void);
int  rfp_active(void);
int  rfp_row_of(uint32_t hz);
enum { RFP_T_FAIL = -1, RFP_T_SAME = 0, RFP_T_ROW = 1, RFP_T_LENT = 2 };
int  rfp_tune(uint32_t hz);                  /* receiver: the row of hz as `band <MHz>` does, only on a row change (else tuned filters only) */
int  rfp_lend(int lpf, int hfvu, uint8_t rf[5], uint8_t *pa0);   /* transmit module: the path that is up, relays moved for the transmit band, bus open; 0 ok */
int  rfp_resume(const uint8_t rf[5], uint8_t pa0);               /* ... and back: the selection sent again, relays back, bus closed; 0 ok, 1 not lent, -1 failed (idle) */
int  rfp_lent_moved(void);                                       /* 1 = the relays stand elsewhere than the selection has them (lent, other band) */
int  rfp_row(void);                                              /* band-table row of the selection, -1 = none / path off */
int  rfp_preamp(void);                                           /* pre-amplifier of the selection: 0 off, 1, 2 (path off: 0) */
int  rfp_att(void);                                              /* HF attenuator of the selection: 0 / 1 (path off: 0) */
int  rfp_set_preamp(int k);                                      /* module RADIO: as `preamp off|1|2` on the path that is up, quietly; 0 ok */
int  rfp_set_att(int on);                                        /* ... as `att on|off`; 0 ok */
#define RFP_SAVE 12
int  rfp_save(uint8_t buf[RFP_SAVE]);                            /* module m_lftime: the selection taken (1; 0 = the path is idle) ... */
int  rfp_restore(const uint8_t buf[RFP_SAVE]);                   /* ... and put back as it was; 0 ok */
void rfp_print(void);
void rfp_decode(char *o, int size);
int  parse_hex32(const char *s, uint32_t *v);   /* console WORD / address: hex always, 0x optional (m_dbg.c); 0 ok */          /* the selection in the words of the shared emulator's decoder (one line) */
const char *rfp_error(void);

void periph_all_off(void);                  /* t_radio.c: module supplies off (fault path) */
int  timebase_init(void);
void diag_confirm_boot(void);
void boot_confirm_run(void);                /* bootconf.c */
extern char bl_text[33];
extern int bl_confirm_result;
void fw_main(uint32_t r0);
#endif
