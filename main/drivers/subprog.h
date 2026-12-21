/* open705 - sub-CPU (IC901 STM32L051) application updater for the main CPU (RZ/A1H), over the
 * existing main<->sub link, the way ICOM's stock main firmware does it (FUN_2006b78c, 705E 1.40).
 *
 * Protocol (evidence: main = decompiled FUN_2006b78c and helpers; boot = sub boot block flash
 * address; aux1 = ICOM RAM stub address):
 *   1. FB A1 A1 FE, 50 ms, FB A2 A2 FE (one SCTRG transaction each): the application jumps to
 *      the boot block updater 0x080007BC (stock app 0x08004184..0x080041AA, only in mode 0 = after
 *      A1; the open diag firmware takes A2 in every mode). Harmless when the updater already runs.
 *   2. "ICOM4075S", one byte per transaction, repeated until the boot block answers 0x55
 *      (boot 0x0800044C..0x08000484; main state 1).
 *   3. 00 -> 00 ; 55 -> AA (boot 0x08000606, 0x08000618: the answer is the complement and the
 *      byte seeds the cipher).
 *   4. key byte -> AA, or FF and the boot block hangs until reset (boot 0x08000636, 0x08000494:
 *      0x1E must match "CTCSS AGC" at *(0x08001FFC); 0x63 is always accepted).
 *   5. "0.00-000" -> AA (boot 0x08000696, 0x08000562: refused with FF + hang when it is lower
 *      than the string at *(0x0800FFF4) of the installed application).
 *   6. stub length, big-endian, both bytes echoed (boot 0x080006D4, 0x080006E0).
 *   7. stub bytes, enciphered c = (prev + ctr) ^ p, prev = p, ctr++ with prev0 = key ^ 0x55,
 *      ctr0 = 0x4B (boot 0x0800059C). Then the boot block copies its flash routines to
 *      0x20000608, ERASES 0x08002000..0x0800FFFF top-down (boot 0x08000CBA / 0x08000C68) and
 *      answers AA, then calls the word at 0x20000008.
 *   8. stub frames, enciphered with the continued cipher: FE FE <cmd> <payload> FD, payload bytes
 *      >= 0xFA sent as FF, (b & 0x0F). One answer byte: FB ok, FA failed.
 *   9. after the last command the main CPU pulses SCRES (stock FUN_2006c2bc: P10_7 low 10 ms).
 *
 * Deliberate differences from stock: the boot block is never written and ICOM stub command 8 is
 * never sent (it erases the boot block on a mismatch: aux1 0x200001E0..0x200001F4).
 */
#ifndef SUBPROG_H
#define SUBPROG_H
#include <stdint.h>

#define SUBPROG_APP_LO   0x2000u      /* first flash offset this module ever writes */
#define SUBPROG_FLASH_END 0x10000u
#define SUBPROG_STUB_MAX 0x5F8u       /* the boot block puts its own data at 0x20000608 */
#define SUBPROG_KEY_705  0x1Eu

enum { SUBPROG_STUB_OPEN = 0,         /* subprog/stub: read-back verify, range checked */
       SUBPROG_STUB_ICOM = 1 };       /* ICOM aux1 from the user's .dat: checksum only */

#define SUBPROG_F_NO_A2     0x01u     /* do not send FB A1 / FB A2 (sub known to sit in the boot block) */
#define SUBPROG_F_NO_RESET  0x02u     /* leave the sub in the stub after the update */
#define SUBPROG_F_FORCE     0x04u     /* install an image the boot block will not start */
#define SUBPROG_F_NO_RETRY  0x08u     /* no SCRES pulse + second attempt when the updater does not answer */

enum {
    SUBPROG_OK = 0,
    SUBPROG_E_ARG = -1,         /* missing pointer / bad stub kind / ICOM stub without boot reference */
    SUBPROG_E_RANGE = -2,       /* image would touch the boot block or leave the flash, or is not block aligned */
    SUBPROG_E_IMAGE = -3,       /* image lacks the boot block hand-over marker (see subprog_check_image) */
    SUBPROG_E_STUBSIZE = -4,
    SUBPROG_E_ENTER = -10,      /* no 0x55 after FB A2 A2 FE + "ICOM4075S" */
    SUBPROG_E_SYNC = -11,       /* 00 not echoed */
    SUBPROG_E_SYNC55 = -12,     /* 55 not answered with AA */
    SUBPROG_E_KEY = -13,        /* key byte refused (sub needs a reset now) */
    SUBPROG_E_VERSION = -14,    /* version string refused (sub needs a reset now) */
    SUBPROG_E_LENGTH = -15,     /* stub length not echoed */
    SUBPROG_E_UPLOAD = -16,     /* no AA after the stub (application region is erased now) */
    SUBPROG_E_IDENT = -17,      /* the open stub did not identify itself */
    SUBPROG_E_BOOTREAD = -18,   /* boot block read-back failed */
    SUBPROG_E_PROGRAM = -20,    /* a block was not accepted */
    SUBPROG_E_VERIFY = -21,     /* read-back differs from the image */
    SUBPROG_E_CHECKSUM = -22,   /* 64 KiB checksum refused */
    SUBPROG_E_BOOTCHANGED = -23,/* boot block read-back differs before/after (must never happen) */
    SUBPROG_E_BOOTUNKNOWN = -24,/* boot block not on the job's list: nothing programmed (application region erased) */
    SUBPROG_E_TX = -30,         /* a byte could not be sent (handshake) */
};

struct subprog_hal {
    /* one SCTRG transaction with n bytes (stock FUN_2006b350). 0 = sent, -1 = SCACK was not high
     * (nothing driven, may be retried), -2 = no SCACK low after SCTRG low, -3 = SCIF timeout */
    int (*tx)(const uint8_t *p, unsigned n);
    /* one byte from the sub with the per-byte handshake (stock FUN_2006b4e8). 0 = byte stored,
     * -1 = the sub does not offer a byte right now, other = error */
    int (*rx_byte)(uint8_t *b);
    void (*reset)(void);                    /* SCRES pulse (stock FUN_2006c2bc); may be 0 */
    void (*delay_us)(uint32_t us);
    uint32_t (*ms)(void);                   /* monotonic milliseconds */
    void (*log)(const char *fmt, ...);      /* printf style: only %s %u %x %02x %04x %08x are used; may be 0 */
};

struct subprog_job {
    const uint8_t *image;       /* bytes for flash offset image_base .. image_base + image_len - 1 */
    uint32_t image_base;        /* >= 0x2000, multiple of 0x100 */
    uint32_t image_len;         /* multiple of 0x100, image_base + image_len <= 0x10000 */
    const uint8_t *stub;        /* RAM stub, word 0 = entry */
    uint16_t stub_len;
    uint8_t stub_kind;          /* SUBPROG_STUB_* */
    uint8_t key;                /* 0 = SUBPROG_KEY_705 */
    uint8_t flags;              /* SUBPROG_F_* */
    const uint8_t *boot_ref;    /* optional 0x2000 bytes: expected boot block (aux2[0..0x1FFF] of the
                                   user's .dat). Needed for the checksum with the ICOM stub. */
    const uint32_t *boot_crcs;  /* optional (open stub): CRC-32s of the boot blocks this job may program over;
                                   another boot block read back -> SUBPROG_E_BOOTUNKNOWN before the first block
                                   is programmed (the boot block has erased the application by then) */
    uint32_t n_boot_crcs;       /* 0 = no list (any boot block) */
};

struct subprog_result {
    int err;                    /* SUBPROG_* */
    uint32_t fail_addr;         /* flash offset of the failing block (program / verify) */
    uint16_t blocks_programmed, blocks_verified, retries;
    uint32_t boot_crc_before, boot_crc_after;   /* CRC-32 of the boot block as read back (open stub) */
    uint8_t boot_matches_ref;   /* 1 = read-back boot block equals boot_ref, 0 = differs, 2 = not compared */
    uint8_t stub_version;
};

/* 0 when the boot block will start this image and the stock main firmware can replace it again:
 * word at 0xFFFC = 0x08000F4C (-> "Icom Inc" in the boot block) or a pointer into the image to
 * that text; word at 0xFFF4 -> a version text that parses to 0 ("0.00-000"). <0 = SUBPROG_E_*. */
int subprog_check_image(const struct subprog_job *j);

/* the whole update. Returns r->err. Programs only 0x2000..0xFFFF. */
int subprog_run(const struct subprog_hal *h, const struct subprog_job *j, struct subprog_result *r);

const char *subprog_strerror(int e);
uint32_t subprog_crc32(uint32_t crc, const uint8_t *p, uint32_t n);

/* ---- ICOM .dat container: take aux1 (ICOM RAM stub) and aux2 (64 KiB sub image) out of the
 * user's 705Exxx.dat at run time (nothing of ICOM's is stored in this source tree). */
typedef int (*subdat_read_fn)(void *ctx, uint32_t off, uint8_t *buf, uint32_t n);   /* 0 = ok */
enum { SUBDAT_E_READ = -40, SUBDAT_E_MAGIC = -41, SUBDAT_E_NOAUX = -42, SUBDAT_E_SIZE = -43,
       SUBDAT_E_MD5 = -44, SUBDAT_E_LZSS = -45, SUBDAT_E_SANITY = -46 };
/* work: scratch for the stored aux group (E140: 19934 bytes). aux1: >= 0x5F8 bytes; aux2: 65536. */
int subdat_extract(subdat_read_fn rd, void *ctx, uint8_t *work, uint32_t work_size,
                   uint8_t *aux1, uint32_t aux1_max, uint32_t *aux1_len, uint8_t *aux2);

/* ---- reference HAL for the RZ/A1H (subprog_hal_rza1.c). The integrator supplies three functions. */
extern void subprog_plat_delay_us(uint32_t us);
extern uint32_t subprog_plat_ms(void);
extern void subprog_plat_log(const char *fmt, ...);
void subprog_rza1_open(void);               /* SCIF3 + link pins as the stock firmware sets them */
const struct subprog_hal *subprog_rza1_hal(void);
#endif
