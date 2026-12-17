/* open705 SVC - common declarations */
#ifndef SVC_H
#define SVC_H
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include "hw.h"
#include "plat.h"
#include "con.h"

#define SVC_VERSION_STR "open705-svc 1.0"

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

/* ---- plat.c / fault.c / start.S: see include/plat.h ---- */
#define CPU_HZ 384000000u       /* X701 48 MHz x 8 (boot stage FRQCR 0x7035; 3.0 s hold is HW-proven) */
void     led_init(void);
void     led_set(int on);
void     led_code(int code);    /* heartbeat: <code> short flashes per 2 s; -1 = solid on */
void     led_busy(int busy);    /* 5 Hz while a long operation runs */
int      pwrk_pressed(void);
int      key_tick(void);        /* POWER-key hold timing; safe anywhere (GPIO read only) */
extern int led_cur_code, key_long_fired, led_busy_on;
extern int run_slot_b;          /* slot this image was loaded from, latched ONCE at entry (1 = B) */
extern int selftest_passed;     /* `flash selftest` passed in this session: slot / shared writes allowed */
extern int exit_inhibit;        /* POWER-key exit and idle timeout suspended (selftest in progress) */
extern int in_disk_io;          /* inside an SD sector transfer: bg_poll must not start flash work */
extern uint32_t idle_limit_min, idle_since_ms;
void     idle_touch(void);      /* activity seen: restart the idle timer */
int      exit_to_other_slot(const char *why);   /* marker -> the slot we are NOT running from, reset; returns only on refusal */
extern uint32_t boot_jb[12];
extern volatile int boot_jb_armed, main_loop_running, panic_count;
extern struct regs panic_regs;
extern int panic_kind;

/* ---- log.c ---- */
void log_sd_attach(void);                /* called once the card is mounted */
void log_dump(void);                     /* ring -> console */
int  log_contains(const char *needle);   /* text present in \\SVC\\LOG.TXT? */
extern int log_sd_ok;
enum { SINK_CON = 1, SINK_LOG = 2 };
extern int cur_sink;
void oprintf(const char *fmt, ...);      /* command output: console and/or log */
int  con_getc_t(uint32_t timeout_ms);    /* blocking console read helpers (poll con_*) */
int  con_read_t(void *p, uint32_t n, uint32_t timeout_ms);

/* ---- sdhi.c ---- */
int  sd_init(void);                       /* 0 ok, <0 error code (see sdhi.c) */
int  sd_read(uint32_t lba, uint8_t *buf, uint32_t count);
int  sd_write(uint32_t lba, const uint8_t *buf, uint32_t count);
uint32_t sd_sectors(void);
extern int sd_ready, sd_err_step;
extern uint32_t sd_err_info;

/* ---- flash.c ---- */
enum { RG_BOOT, RG_SLOTA, RG_SLOTB, RG_MARKER, RG_SHARED, RG_PICTURE, RG_COUNT };
struct region { const char *name; uint32_t off, len; uint8_t writable, need_token; };
extern const struct region regions[RG_COUNT];
int  region_find(const char *name);
int  fl_probe(uint32_t *id, uint32_t *sr);           /* enters + leaves manual mode */
int  fl_marker_is_b(void);
int  fl_slot_valid(uint32_t slot_off, uint32_t *csz, uint32_t *osz);
int  fl_set_marker(int to_b);                        /* 2-state marker function */
int  fl_slot_is_svc(uint32_t slot_off);              /* "SVC705" magic in the slot's image */
/* program region rg from an open reader (64 KiB blocks, compare/erase/program/verify) */
typedef int (*blk_reader)(void *ctx, uint32_t off, uint8_t *buf, uint32_t n);
int  fl_write_region(int rg, blk_reader rd, void *ctx, uint32_t *n_written, uint32_t *n_skipped);
int  fl_erase_region(int rg);
int  fl_compare_region(int rg, blk_reader rd, void *ctx, uint32_t *n_diff);   /* dry run, no flash commands */
void fl_sha256(uint32_t off, uint32_t len, uint8_t out[32]);
void fl_force_xip(void);                             /* fault recovery */
extern uint8_t blkbuf[0x10000];
extern const char *fl_err;

/* ---- cmd.c / datdec.c / sec.c ---- */
void cmd_register_all(void);
int  flash_selftest(void);
int  cmd_line(char *line, int sink);                 /* run one command line (CMD.TXT) */
int  dat_restore_a(const char *path, const char *md5arg, const char *shared_tok, int dryrun);
void sec_init(void);
extern int sd_mounted, pending_reset, pending_boot;
int  flash_writable(void);                           /* id 9D6018, SR: no BP, QE set */
extern uint32_t session_token;
extern uint32_t flash_id, flash_sr;
#endif
