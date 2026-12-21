/* open705 bootloader - common declarations (the directory keeps its old name main/bootloader/core/) */
#ifndef SVC_H
#define SVC_H
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include "hw.h"
#include "plat.h"
#include "con.h"

#define BL_VERSION     0x00000700u
#define BL_VERSION_STR "bootloader 0.7"
#ifndef BL_BUILD_FULL
#define BL_BUILD_FULL  "unknown"         /* full build id (main/bootloader/core/Makefile, scripts/build.sh) */
#endif

/* ---- util.c ---- */
uint32_t crc32_upd(uint32_t crc, const void *p, uint32_t n);    /* zlib-compatible, start with 0 */
int  parse_u32(const char *s, uint32_t *v);                    /* hex (0x..) or decimal */
int  hex2bin(const char *s, uint8_t *out, int n);              /* exactly 2n hex digits */
void bin2hex(const uint8_t *in, int n, char *out);
int  vsnprintf_(char *b, int cap, const char *fmt, va_list ap);
int  snprintf_(char *b, int cap, const char *fmt, ...);
int  streq(const char *a, const char *b);
char to_upper(char c);

/* ---- sha256.c ---- */
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; uint32_t fill; } sha256_t;
void sha256_init(sha256_t *c);
void sha256_update(sha256_t *c, const void *p, uint32_t n);
void sha256_final(sha256_t *c, uint8_t out[32]);

/* ---- flash map (binding) ---- */
#define BL_REGION_LEN  0x00100000u      /* 0x000000-0x0FFFFF bootloader */
#define STATE_OFF      0x000F0000u      /* its last 64 KiB block: boot-attempt bits (fwm.c) */
#define FWM_OFF        0x00100000u      /* 0x100000-0xFFFFFF firmware-main */
#define FWM_REGION_LEN 0x00F00000u
#define SCRATCH_OFF    0x00FF0000u      /* last block of the firmware-main space: flash self-test */
#define FWM_LOAD_LO    0x20100000u      /* a payload must be loaded inside this RAM range */
#define FWM_LOAD_HI    0x20A00000u
#define FWM_MAX_UNCONFIRMED 3u

/* ---- plat.c / fault.c / start.S: see include/plat.h ---- */
#define CPU_HZ 384000000u       /* X701 48 MHz x 8 (boot stage FRQCR 0x7035; 3.0 s hold is HW-proven) */
void     led_init(void);
void     led_set(int on);
void     led_code(int code);    /* heartbeat: <code> short flashes per 2 s; -1 = solid on */
void     led_busy(int busy);    /* 5 Hz while a long operation runs */
/* LED patterns besides the heartbeat code (plat.c): */
enum { LM_CODE, LM_FAST, LM_REC, LM_CONFIRM, LM_ITEM };
void     led_mode(int mode, int arg);   /* LM_FAST 10 Hz, LM_REC 2.5 Hz, LM_CONFIRM 0.9 s on / 0.1 s off, LM_ITEM arg flashes + pause */
extern int led_key_override;    /* -1 = pattern; 0 / 1 = LED forced off / on (shown while POWER is held) */
int      pwrk_pressed(void);
int      key_tick(void);        /* POWER-key hold timing; safe anywhere (GPIO read only) */
extern int led_cur_code, key_long_fired, led_busy_on;
extern int key_boot_hold;       /* POWER was down at the first sample after reset and has not been released since */
extern uint32_t key_since;      /* ms when POWER went down, 0 = up */
extern uint32_t boot_arg[2];    /* r0, r1 at entry (start.S) */
extern int bl_started;          /* started by the bootloader's own start code (flash offset 0) */
extern int selftest_passed;     /* `flash selftest` passed in this session */
extern int op_inhibit;          /* a flash operation is running: no idle restart, no key actions */
extern int in_disk_io;          /* inside an SD sector transfer: bg_poll must not start flash work */
extern uint32_t idle_limit_min, idle_since_ms;
void     idle_touch(void);      /* activity seen: restart the idle timer */
extern uint32_t boot_jb[12];
extern volatile int boot_jb_armed, main_loop_running, panic_count;
extern struct regs panic_regs;
extern int panic_kind;
void     plat_quiesce(const char *why);     /* display, log file, USB, SD card: all off (before the hand-over) */
int      led_status_code(void); /* the LED code of the current state (main.c) */
extern volatile int plat_resetting;   /* plat_reset() has begun: a fault from here on must still end in the reset */
void plat_reset_now(void) __attribute__((noreturn));   /* the bare watchdog sequence */
void     con_shutdown(void);    /* usb0.c: detach (D+ pull-up off), controller + module clock off, USB3R3V off */
void     sd_off(void);          /* sdhi.c: card rail off, pins released, module clock off */
void     log_close(void);       /* log.c: close \OPEN705\LOG.TXT, unmount */
int      strcmp_nocase(const char *a, const char *b);

/* ---- disp.c: screen (LCD + backlight; code shared with main/probes/common, see disp.c) ---- */
#define DISP_LEVEL_DEFAULT 40   /* backlight level of 100 (the sub-CPU's scale; 100 = 24 % duty = the stock maximum) */
int  disp_on(int level);        /* 0 = picture + backlight on; <0 = skipped, everything off again (reason in the log) */
void disp_off(const char *why); /* backlight 0, sub-CPU standby, LCD off, pins released; bounded; safe in any state */
int  disp_keep_for_main(uint32_t load, uint32_t len);  /* 0.7: picture + backlight stay on for firmware-main (1); 0 = not kept */
void boot_screen(const char *next);                     /* main.c: the boot screen with the firmware-main line and this step */
void disp_force_off(void);      /* LCD power off by plain port writes (after a fault inside disp_off) */
void disp_poll(void);           /* main loop: read what the sub-CPU offers */
void disp_report(void);         /* `display`: state to the console / log */
int  disp_is_on(void);          /* picture + backlight on */
int  disp_lcd_on(void);         /* the LCD shows the frame buffer (also without backlight) */
extern int disp_boot_enable;
/* drawing into the frame buffer (480 x 272); colours are RGB565 */
void disp_rect(int x, int y, int w, int h, uint16_t c);
void disp_text(int x, int y, int sc, uint16_t fg, const char *s);        /* 5x7 font, cell 6 x 8, integer scale (the result page) */
void disp_rrect(int x, int y, int w, int h, uint16_t c);                 /* filled, corner radius 6 */
/* anti-aliased Nunito (bl_fonts.h, tools/fontgen_bl.py): y = the baseline, bg = the solid colour under the text */
enum { BF_LABEL, BF_BIG };              /* 14 px ASCII, 19 px ASCII (= the firmware's F_LABEL / F_BIG); the logo: main/common/splash.h */
int  disp_uwidth(int f, const char *s);
int  disp_utext(int f, int x, int y, uint16_t fg, uint16_t bg, const char *s);   /* -> x after the text */
void disp_ucentre(int f, int y, uint16_t fg, uint16_t bg, const char *s);
void disp_boot_screen(const char *status, uint16_t status_colour, const char *next);
/* the palette (docs/ui_proposal/README.md, owner-approved 2026-12-17): one accent on a dark ground, RGB565 */
#define UI_BG     0x0862        /* #0B0F14 background */
#define UI_SURF   0x1905        /* #18212C buttons */
#define UI_LINE   0x29C9        /* #2B3848 separators */
#define UI_TEXT   0xEF7E        /* #E8EEF4 text */
#define UI_DIM    0x9516        /* #93A1B2 secondary text */
#define UI_ACC    0xFD84        /* #FFB224 accent: selected, progress */
#define UI_SELBG  0x2922        /* #2A2415 fill of the selected button */
#define UI_ALARM  0xFAC9        /* #FF5A4F faults, Restore ICOM */

/* ---- menu.c ---- */
void menu_enter(const char *why);       /* the bootloader stays: draw the menu, take the POWER key and the touch screen */
void menu_poll(void);                   /* main loop */
void menu_redraw(void);
void menu_touch_off(void);               /* release the touch-controller pins (before the LCD rail goes off) */
int  menu_cmd(int argc, char **argv);   /* `menu ...` */
extern int menu_active;

/* ---- log.c ---- */
void log_sd_attach(void);                /* called once the card is mounted */
void log_dump(void);                     /* ring -> console */
int  log_contains(const char *needle);   /* text present in \\OPEN705\\LOG.TXT? */
extern int log_sd_ok;
enum { SINK_CON = 1, SINK_LOG = 2 };
extern int cur_sink;
void oprintf(const char *fmt, ...);      /* command output: console and/or log */
int  con_getc_t(uint32_t timeout_ms);    /* blocking console read helpers (poll con_*) */
int  con_read_t(void *p, uint32_t n, uint32_t timeout_ms);

/* ---- sdhi.c ---- */
int  sd_init(void);                       /* 0 ok, <0 error code (see sdhi.c) */
#define SD_EV_REMOVED  1
#define SD_EV_INSERTED 2
#define SD_EV_PRESENT  4
int  sd_card_poll(void);                  /* sdhi.c: card-detect events since the last call + level */
void sd_gone(void);                       /* sdhi.c: card pulled - no transfers until sd_init() */
void sd_poll(void);                       /* main.c: card pulled / pushed in while the bootloader runs: unmount / mount again */
int  sd_poll_settle(void);                /* main.c: sd_poll() until a just inserted card is mounted (or 1 s) */
void log_sd_detach(void);                 /* log.c: the card with LOG.TXT is gone */
int  sd_read(uint32_t lba, uint8_t *buf, uint32_t count);
int  sd_write(uint32_t lba, const uint8_t *buf, uint32_t count);
uint32_t sd_sectors(void);
extern int sd_ready, sd_err_step;
extern uint32_t sd_err_info, sd_clk_khz;

/* ---- flash.c ---- */
enum { RG_BL, RG_MAIN, RG_SCRATCH, RG_ALL, RG_COUNT };
struct region { const char *name; uint32_t off, len; };
extern const struct region regions[RG_COUNT];
int  region_find(const char *name);
int  fl_probe(uint32_t *id, uint32_t *sr);           /* enters + leaves manual mode */
typedef int (*blk_reader)(void *ctx, uint32_t off, uint8_t *buf, uint32_t n);
#define FL_HDR_LAST 1u                               /* first block erased first, programmed last */
int  fl_write(uint32_t off, uint32_t len, blk_reader rd, void *ctx, uint32_t flags, uint32_t *n_written, uint32_t *n_skipped);
int  fl_erase(uint32_t off, uint32_t len, uint32_t *n_written);
int  fl_compare(uint32_t off, uint32_t len, blk_reader rd, void *ctx, uint32_t *n_diff);   /* dry run, no flash commands */
int  fl_ff_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n);
int  fl_state_clear(uint32_t off, uint32_t val);     /* state block: clear bits of one word */
void fl_bl_unlock(void);                             /* blupdate / Restore ICOM only */
void fl_bl_lock(void);
void fl_sha256(uint32_t off, uint32_t len, uint8_t out[32]);
void fl_force_xip(void);                             /* fault recovery */
void fl_xip_refresh(uint32_t off, uint32_t len);     /* after a manual-mode write: fresh XIP view of [off, off+len) (flash.c) */
extern uint8_t blkbuf[0x10000];
extern const char *fl_err;

/* ---- fwm.c: firmware-main ---- */
struct fwm_hdr {                                     /* 256 bytes at flash 0x100000 / start of a .fwm file */
    char     magic[8];                               /* "O705FWM1" */
    uint32_t hver, flags;                            /* 1, 0 */
    char     version[32];
    uint32_t load, entry, len, crc;                  /* payload: RAM address, entry, length, CRC-32 (zlib) */
    uint8_t  sha[32];                                /* SHA-256 of the payload */
    uint8_t  zero[156];
    uint32_t hcrc;                                   /* CRC-32 of the 252 bytes above */
};
struct blsvc {                                       /* service block the bootloader leaves at RAM 0x20004000 */
    char     magic[8];                               /* "O705BLSV" */
    uint32_t version;                                /* 1 */
    uint32_t attempt;                                /* number of this start in the attempt counter; 0xFFFFFFFF = not counted */
    uint32_t streak;                                 /* unconfirmed starts in a row before this one */
    uint32_t confirm;                                /* address of `int confirm(void)` (ARM code, 0x20004100) */
    uint32_t bl_version;                             /* BL_VERSION */
    char     text[32];                               /* BL_VERSION_STR */
    uint32_t crc;                                    /* CRC-32 of the bytes above */
};
#define BLSVC_ADDR 0x20004000u
enum { FWM_OK, FWM_MISSING, FWM_INVALID };
struct att { int usable; uint32_t n, streak; };
extern int fwm_state;
extern const char *fwm_why;
extern char fwm_version[33];
extern volatile int handed_over;
const char *fwm_hdr_bad(const struct fwm_hdr *h);
int  fwm_check(int deep);
uint32_t fwm_end(void);
const char *fwm_state_text(void);
void att_read(struct att *a);
void att_forgive(void);
int  fwm_boot(int force);
int  fwm_file_is(const char *path);
int  fwm_install(const char *path, int dryrun);

/* ---- icom.c / blupd.c ---- */
int  icom_file_is(const char *path);
int  icom_restore(const char *path, int dryrun, void (*done)(void));
int  bl_update(const char *path, const char *token);

/* ---- cmd.c / sec.c ---- */
void cmd_register_all(void);
int  flash_selftest(int quiet);                     /* quiet: result to the log only (automatic run before a write) */
int  selftest_auto(void);                            /* once per session before the first write; 0 = go on */
int  flash_gate(void);                               /* id 9D6018, SR: no BP, QE set - else ERR printed */
int  cmd_line(char *line, int sink);                 /* run one command line (CMD.TXT) */
int  cmd_action(const char *cmd);                    /* menu item / key gesture: same command, logged */
enum { REC_NONE, REC_FWM, REC_ICOM, REC_UNKNOWN };
int  recovery_kind(void);                            /* what \recovery.dat is */
const char *recovery_kind_text(int k);
void sec_init(void);
extern int sd_mounted, pending_reset, pending_boot, cmd_stay;
int  flash_writable(void);                           /* id 9D6018, SR: no BP, QE set */
extern uint32_t session_token;
extern uint32_t flash_id, flash_sr;
#endif
