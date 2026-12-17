/* open705 probes - common runtime for RAM blobs started from the SVC monitor.
 *
 *   svc> go 0x20100000 <a0> <a1> <a2> <a3>
 *     a0  probe-specific step / mode (0 = the probe's safest default)
 *     a1  run time limit in seconds (0 = the probe's default)
 *     a2  options: bit 0 = do not start the hardware watchdog
 *     a3  probe-specific
 *   -> "=RET r0=<result> r1=<address of the RAM log>"   (r0: 0 = ok, see PR_E_*)
 *
 * What the runtime guarantees (probe.c):
 *  - it runs only next to the SVC build it was compiled against (CRC of the image's read-only
 *    part), otherwise it returns PR_E_SVC without touching anything;
 *  - console output goes to the USB console (the probe polls USB itself: the monitor's break-in
 *    interrupt is switched off for the run) and to a RAM log that survives the return;
 *  - every wait is bounded; pr_poll() ends the probe on: a console key (q / ESC / Ctrl-C), the
 *    [POWER] key held for 2 s, or the time limit. A probe must leave through its own clean-up;
 *  - a probe that stops calling pr_poll()/pr_wdt_feed() is reset by the on-chip watchdog after
 *    about 0.13 s (all pins back to inputs = every rail a probe switched on drops; the boot stage
 *    then starts the marked slot again). RULE for probe code: the watchdog is fed only from waits
 *    that have their own bound (time or count); a loop without a bound must not feed it.
 *    The watchdog is stopped on exit and - ONLY WHILE THE SWITCHED RAILS ARE OFF - around the two
 *    SVC calls that may block (console write: up to 0.5 s with a host that does not read; SD log line).
 *  - while PWRS is on (pr_rails(1) in rails_pwrs_on() .. pr_rails(0) after the pins are released) the watchdog is never stopped:
 *    lines for the SD log are kept in RAM and written after the rails are off; a console line is
 *    written only when it fits into the bootloader's transmit queue as a whole (then
 *    con_write() cannot wait), otherwise it is skipped on the console (it is in the RAM log, and
 *    the number of skipped lines is printed afterwards). A fault or stall anywhere therefore ends
 *    in the watchdog reset = rails off. The time limit is capped at PR_PWRS_MAX_S while PWRS is on.
 *    NOT covered by the watchdog: a run started with a2 bit 0 - every step that can switch PWRS
 *    refuses that option;
 *  - holding [POWER] for 5 s is still the SVC exit to the other slot: the probe leaves at 2 s, and
 *    if the key is still held at 5 s the monitor loop WRITES THE BOOT MARKER (main flash, done by
 *    the service image, not by the probe) and resets into the other slot when the key is
 *    released. To end a probe: hold [POWER] for 2-3 s and let go, or use q;
 *  - it runs only at its link address and only with the clock tree of the boot stage (FRQCR 7035,
 *    FRQCR2 0001: P1 = 64 MHz is behind every bit rate): otherwise bad00002 / bad00004, nothing touched;
 *  - a CPU fault inside a probe is caught by the monitor (it prints FAULT ... =STOP), but the
 *    watchdog is then still running: the reset follows 0.13 s later (the FAULT line may not reach
 *    the PC complete). That is intended - a crashed probe must not leave rails switched on.
 * Never in any probe: flash (SPIBSC), the RIIC EEPROMs, the boot stage, TX keying. */
#ifndef PROBE_H
#define PROBE_H
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#define REG8(a)  (*(volatile uint8_t  *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG32(a) (*(volatile uint32_t *)(a))

/* GPIO, port n (RZ/A1H) */
#define GPIO_P(n)     (0xFCFE3000u + 4u * (n))
#define GPIO_PSR(n)   (0xFCFE3100u + 4u * (n))
#define GPIO_PPR(n)   (0xFCFE3200u + 4u * (n))
#define GPIO_PM(n)    (0xFCFE3300u + 4u * (n))
#define GPIO_PMC(n)   (0xFCFE3400u + 4u * (n))
#define GPIO_PFC(n)   (0xFCFE3500u + 4u * (n))
#define GPIO_PFCE(n)  (0xFCFE3600u + 4u * (n))
#define GPIO_PFCAE(n) (0xFCFE3A00u + 4u * (n))
#define GPIO_PIBC(n)  (0xFCFE7000u + 4u * (n))
#define GPIO_PBDC(n)  (0xFCFE7100u + 4u * (n))
#define GPIO_PIPC(n)  (0xFCFE7200u + 4u * (n))

enum {
    PR_OK = 0,
    PR_E_SVC   = 0xBAD00001,    /* not the SVC build this probe was compiled for: rebuild both */
    PR_E_ARG   = 0xBAD00002,    /* unknown step / argument */
    PR_E_NOCONF = 0xBAD00003,   /* a confirmation was required and not given */
    PR_E_HW    = 0xBAD00004,    /* a hardware check failed (details in the log) */
};
enum { PR_RUN = 0, PR_QUIT_KEY = 1, PR_QUIT_POWER = 2, PR_QUIT_TIME = 3 };

/* each probe provides: */
extern const char probe_name[];
extern const uint32_t probe_default_seconds;
extern const uint8_t probe_any_clock __attribute__((weak));     /* optional, = 1: run with any FRQCR (display_id: it reports the value) */
uint32_t probe_main(uint32_t a0, uint32_t a2, uint32_t a3);

/* runtime */
void     pr_printf(const char *fmt, ...);       /* one line: console + RAM log (CR LF added). %s %c %d %u %x, width, 0 and - flags */
void     pr_sdlog(const char *fmt, ...);        /* same + a line in \OPEN705\LOG.TXT (keep under 100 characters) */
int      pr_vsnprintf(char *b, int cap, const char *fmt, va_list ap);
int      pr_snprintf(char *b, int cap, const char *fmt, ...);
int      pr_poll(void);                         /* USB, keys, LED, watchdog; PR_RUN or a PR_QUIT_* reason (sticky) */
int      pr_quit(void);                         /* the sticky reason without polling */
int      pr_getc(void);                         /* console character or -1 (quit keys are consumed by pr_poll) */
uint32_t pr_ms(void);                           /* ms since SVC start */
uint32_t pr_cycles(void);                       /* CPU cycle counter, 384 MHz */
void     pr_delay_us(uint32_t us);              /* busy wait, feeds the watchdog */
int      pr_delay_ms(uint32_t ms);              /* polls while waiting; returns pr_quit() */
void     pr_wdt_feed(void);                     /* only from a wait that has its own bound */
int      pr_wdt_enabled(void);                  /* 0 = started with a2 bit 0 (or after pr_wdt_off) */
void     pr_rails(int on);                      /* 1: PWRS is about to go on (SD lines deferred, console non-blocking, watchdog never stopped,
                                                   time limit capped; called by rails_pwrs_on); 0: PWRS is off and every pin released -
                                                   deferred lines are written (called by the probe's rails-off code, and by the runtime on exit) */
uint32_t pr_limit_s(void);                      /* the run time limit asked for: a1, or the probe's default */
#define  PR_PWRS_MAX_S 600u                     /* longest time limit while PWRS is on */
void     pr_wdt_off(void);                      /* for a probe (step) that switches nothing: run the rest without the watchdog */
int      pr_power_key(void);                    /* [POWER] (P8_7) pressed right now */
int      pr_confirm(const char *word, uint32_t seconds);   /* 1 = the user typed <word> + Enter on the console */
void     pr_seconds_left(uint32_t s);           /* restart the time limit (at most 3600 s; PR_PWRS_MAX_S while PWRS is on) */
const char *pr_quit_name(int q);
void    *pr_memset(void *d, int c, size_t n);
void    *pr_memcpy(void *d, const void *s, size_t n);
#endif
