/* open705 release installer - the decisions, without hardware (main/installer/policy.c). Compiled into the installer and, on
 * the host, into the unit and fuzz tests emu/inst/test_policy.c (scripts/test_all.sh rel-policy, ASan + UBSan). */
#ifndef INST_POLICY_H
#define INST_POLICY_H
#include <stdint.h>
#include "pkg.h"

/* the bundle: magic, header length + CRC, 3..6 parts (2..6 with PKG_F_STAGE1), version / model NUL-terminated, every part 16-aligned with
 * 512 <= off and off + len <= blen (no 32-bit wrap), len 1..4 MiB (FWMAIN: PKG_FWM_MAX), BOOTLDR / FWMAIN / SUBAPP present once each (PKG_F_STAGE1: BOOTLDR),
 * PKG_T_LZSS ("LZS1") or PKG_T_DEFL ("DFL1"), never both, only on BOOTLDR / FWMAIN / SUBAPP, with 1 <= osz <= 4 MiB (FWMAIN: PKG_FWM_MAX), CRC-32 + SHA-256 of every part. Reads nothing outside b[0 .. blen). NULL = good, else the reason. */
const char *pkg_check(const uint8_t *b, uint32_t blen);

/* ---- two-step install (docs/RELEASE_PACKAGES.md "Two-step install"): the step-1 installer (package A, ICOM's SD update) finds the
 * full package B on the card. stage2_check: is f[0 .. flen) a full package B for this radio? An O705FWM1 firmware-main package
 * (header CRC, version 1, flags 0, payload length = file length - 256, load = entry = STAGE2_LOAD, payload CRC-32 + SHA-256) whose
 * payload carries a full bundle (16-aligned, pkg_check, not PKG_F_STAGE1) of the same model key whose BOOTLDR part is byte for byte
 * the given one (the bootloader ICOM's updater has just written; the full installer would refuse any other). flen <= STAGE2_MAX.
 * Reads nothing outside f[0 .. flen). NULL = good (*out filled), else the reason. */
#define STAGE2_LOAD 0x20100000u
#define STAGE2_MAX  0x00580000u        /* the step-1 installer's RAM buffer for the file (main.c S2BUF 0x20180000 .. BLIMG 0x20700000; 0x480000 until 20261225) */
struct stage2_info { uint32_t payload_len, bundle_off; char version[32], fwm_version[33]; };
const char *stage2_check(const uint8_t *f, uint32_t flen, const uint8_t model_key[16], const struct pkg_part *bl, struct stage2_info *out);

/* LZSS of the bootloader body format (main/bootloader/core/blupd.c lzss(): Okumura, 4 KiB window, r = 0xFEE): decodes at most osz bytes
 * from src[0 .. csz), never reads outside it; returns the bytes written, *used (if not NULL) = stream bytes consumed. */
uint32_t lzss_dec(uint8_t *dst, uint32_t osz, const uint8_t *src, uint32_t csz, uint32_t *used);

/* raw deflate (RFC 1951) into dst[0 .. osz): never writes beyond osz, never reads outside src[0 .. csz), back references
 * only into what it wrote itself. Returns the bytes written when the final block ended, -1 on any error (damaged stream,
 * stream cut, more output than osz); *used (if not NULL) = stream bytes consumed (the final block's last partial byte counts). */
int32_t inflate_dec(uint8_t *dst, uint32_t osz, const uint8_t *src, uint32_t csz, uint32_t *used);

/* the content of part q of a bundle that passed pkg_check: stored as is -> *data points into b; PKG_T_LZSS / PKG_T_DEFL -> decoded
 * into buf (cap bytes), which must give exactly osz bytes from exactly the whole stream. NULL = good, else the reason.
 * The caller then checks the content by its own format (fwm header + CRC + SHA-256, sub-CPU CRC word). */
const char *pkg_part_get(const uint8_t *b, const struct pkg_part *q, uint8_t *buf, uint32_t cap, const uint8_t **data, uint32_t *len);

/* ---- streamed parts (since 20261225: firmware-main grew to 6.2 MB with the RADE V2 weights, more than the installer has free RAM).
 * One part at a time is read front to back, decoded on the way (stored as is, PKG_T_LZSS or PKG_T_DEFL; a 32 KiB window, no RAM copy
 * of the part): step 1 checks firmware-main with it (fwm_stream_check), step 6 writes it to flash 64 KiB at a time and compares it.
 * pstream_open: part q of a bundle that passed pkg_check; *osz = the bytes the part decodes to. pstream_read: exactly the next n bytes
 * (n <= osz - pstream_pos()). pstream_end: all osz bytes read and the stored stream used exactly (as pkg_part_get requires: deflate's
 * final block ends at the end of the part, no LZSS item left over). After any error every call fails until the next pstream_open.
 * NULL = good, else the reason. Single instance (the installer is single-threaded). */
const char *pstream_open(const uint8_t *b, const struct pkg_part *q, uint32_t *osz);
const char *pstream_read(uint8_t *dst, uint32_t n);
const char *pstream_end(void);
uint32_t pstream_pos(void);
/* the firmware-main part of a bundle that passed pkg_check, streamed: an O705FWM1 package (header CRC, version 1, flags 0, payload
 * length = decoded length - 256 <= FWM_REGION_LEN - 256, load / entry inside FWM_LOAD_LO .. FWM_LOAD_HI, payload CRC-32 + SHA-256),
 * the decoded stream ending exactly. hdr = its 256 header bytes; scratch (scap >= 256 bytes) = the read buffer. NULL = good. */
const char *fwm_stream_check(const uint8_t *b, const struct pkg_part *q, uint8_t hdr[256], uint8_t *scratch, uint32_t scap);

/* the 32-byte version field of a bootloader header (+0x420): "bootloader X.Y <build id>", NUL inside the field */
#define BL_ID_MAX 31
int blver_parse(const char *field, uint32_t n);                         /* X << 16 | Y << 8, -1 = unreadable */
int bl_build_id(const char *field, uint32_t n, char out[BL_ID_MAX + 1]); /* length of the build id, -1 = none */

/* may the installer write the bootloader region? */
struct bl_facts {
    int region_equal;               /* flash 0x000000-0x0EFFFF == the package's image */
    const char *run_ver, *pkg_ver;  /* the 32-byte version fields of the bootloader in flash and in the package */
    int blv_run;                    /* X.Y of the running bootloader (service block), -1 = unknown */
    uint32_t bl_min, flags;         /* package header */
    const char *token;              /* content of \OPEN705\ALLOW_BL.TXT */
    int token_len;                  /* its length, < 0 = no such file */
};
enum {
    BL_SAME = 0,                    /* identical: nothing to write */
    BL_WRITE = 1,                   /* differs, package flag set, token = the package's build id */
    BL_E_VERSION = -1,              /* a version text / build id unreadable */
    BL_E_MIN = -2,                  /* the running bootloader is below the package minimum */
    BL_E_OLDER = -3,                /* package X.Y older than the running one */
    BL_E_SAMEID = -4,               /* same build id but other bytes: never written */
    BL_E_FLAG = -5,                 /* differs, the package does not allow a bootloader update */
    BL_E_NOTOKEN = -6,              /* allowed by the package, but no \OPEN705\ALLOW_BL.TXT */
    BL_E_TOKEN = -7,                /* token is not exactly the package's build id */
};
int bl_decide(const struct bl_facts *f);
const char *bl_decide_text(int verdict);

/* the bootloader write, retried until one complete image is in flash (never a reset with a half-written region) */
struct bl_loop {
    int (*write_new)(void *ctx, uint32_t round);   /* one round; 0 = flash region == the package's image */
    int (*write_old)(void *ctx);                   /* the saved previous region back; 0 = flash region == saved image */
    int (*wait)(void *ctx, uint32_t round);        /* between rounds: 0 = retry, 1 = POWER held: put the old one back */
    void *ctx;
};
int bl_write_loop(const struct bl_loop *l);        /* 0 = the package's bootloader is in flash, 1 = the previous one is */

/* ---- sub-CPU safety (docs/REGIONS.md, docs/RELEASE_PACKAGES.md "Sub-CPU safety"). The sub-CPU application is the one part
 * of a radio that Restore ICOM puts back only on the E family: ICOM's E firmware re-flashes its own sub-CPU image (carried by
 * every E .dat); J files carry none and ICOM's J firmware never programs the sub-CPU. The boot block ERASES the whole
 * application before any stub of ours runs (docs/SUB_BOOTLOADER.md section 1 step 7), so the application can NOT be read
 * back over the link: an ICOM application other than E 1.20 is replaced only when the card holds a verified copy of it
 * (an SWD dump of the radio's sub-CPU flash), \OPEN705\BACKUP\SUB_<identity>_<CRC-32 of the file>.BIN. */
#define SUB_IDENT_LEN   12
#define ICOM_KEY_E      "JEBA88IP1BQAY3AV"      /* model key of ICOM's E family (tools/icom_format.py) */
#define SUB_IDENT_E120  "120E00101E00"          /* identity of ICOM's E sub-CPU application 1.20 (in every E .dat) */
#define SUB_BOOT_CRC_E  0x0F92C1C0u             /* CRC-32 of ICOM's sub-CPU boot block 0x0000-0x1FFF as read on the E radio */
#define SUB_BACKUP_DIR  "/OPEN705/BACKUP"
#define SUB_ACTIVE_FILE "/OPEN705/BACKUP/SUB_ACTIVE.TXT"   /* name of the backup that belongs to this radio, written before the first sub write */
#define RESTORE_SUB_FILE "/OPEN705/RESTORE_SUB.TXT"         /* restore mode: write the backup back (content RESTORE-SUB-CPU) */
enum { SUBC_NONE = 0,           /* no identity (no application, or no answer) */
       SUBC_OPEN = 1,           /* open705 sub-CPU firmware ("O705...") */
       SUBC_ICOM_E = 2,         /* ICOM's E application 1.20 */
       SUBC_OTHER = 3 };        /* anything else: J, another version, unknown */
int sub_classify(int answered, const char *ident);
int sub_backup_name(const char *ident, uint32_t crc, char out[40]);           /* "SUB_<ident>_<CRC>.BIN", length or -1 */
int sub_backup_parse_name(const char *name, char ident[SUB_IDENT_LEN + 1], uint32_t *crc);   /* 0 = a backup name */
/* a backup image: 0x10000 bytes (whole flash, boot block first) or 0xE000 (application 0x2000-0xFFFF); CRC-32 = name_crc, the
 * boot block's hand-over markers (subprog_check_image), the identity's version text ("120J00..." -> "1.20-J00") inside the
 * application, not erased, not an open705 image. *boot_crc = CRC-32 of its boot block (0 for an application-only image).
 * NULL = good, else the reason. */
const char *sub_backup_check(const uint8_t *img, uint32_t len, const char *ident, uint32_t name_crc, uint32_t *boot_crc);
/* ---- installing WITHOUT a backup (owner decision 2026-12-21; docs/REGIONS.md section 7). A J radio's application could not be read
 * over SWD, so its owner may give it up for good: SUB_CONSENT_FILE on the card holds SUB_CONSENT_TEXT and the sub-CPU identity
 * the refusal screen shows (SUB_CONSENT_NOID when the sub-CPU reports none). It replaces the missing backup and nothing else:
 * not a damaged / ambiguous backup, not the boot-block list; it is never looked at on an E radio or when a valid backup is there. */
#define SUB_CONSENT_FILE "/OPEN705/BACKUP/NO_BACKUP.TXT"
#define SUB_CONSENT_USED "/OPEN705/BACKUP/NO_BACKUP.OLD"    /* renamed after the install: one consent = one radio */
#define SUB_LOST_FILE    "/OPEN705/BACKUP/SUB_LOST.TXT"     /* identity of the application given up, written before the first sub write */
#define SUB_CONSENT_TEXT "I ACCEPT THAT THE ORIGINAL SUB-CPU FIRMWARE IS LOST FOREVER"
#define SUB_CONSENT_NOID "NONE"
enum { SUBK_NONE = 0, SUBK_OK = 1, SUBK_BAD = 2 };
/* the file's content s[0 .. n), n < 0 = no such file; ident = the identity it must name, NULL = none reported. Exactly the
 * sentence, blanks / line ends, the identity; blanks around are allowed, anything else is SUBK_BAD. */
int sub_consent_check(const char *s, int n, const char *ident);
enum { SUBB_NONE = 0, SUBB_OK = 1, SUBB_BAD = 2, SUBB_MANY = 3 };
struct sub_facts {
    int cls;                    /* SUBC_* */
    int key_e;                  /* the package (= the bootloader in flash) carries ICOM's E key */
    int same_crc;               /* open705 sub-CPU firmware with the package's CRC already installed */
    int backup;                 /* SUBB_*: the backup for this radio on the card */
    int consent;                /* SUBK_*: the consent file; only read when no backup is there on a radio that is not E */
};
enum { SUBD_SKIP = 0, SUBD_WRITE = 1, SUBD_WRITE_BACKED = 2, SUBD_WRITE_CONSENT = 3,
       SUBD_E_NOBACKUP = -1, SUBD_E_BADBACKUP = -2, SUBD_E_MANY = -3, SUBD_E_CONSENT = -4 };
int sub_decide(const struct sub_facts *f);
const char *sub_decide_text(int d);
int sub_boot_list(uint32_t backup_boot_crc, uint32_t out[4]);  /* boot blocks accepted before programming: E + the backup's */
int restore_token_ok(const char *s, int n);                     /* RESTORE_SUB_FILE content = "RESTORE-SUB-CPU" (blanks / CR LF around) */
/* the boot block as the open stub sent it: t[0 .. n) = the last bytes received from the sub-CPU before SUBPROG_E_BOOTUNKNOWN, which
 * end with 32 answers FB + 256 bytes. 0 = out[] holds it and its CRC-32 is crc, -1 = not. */
#define SUB_BOOT_LEN   0x2000u
#define SUB_BOOT_TRACE (32u * 257u)
int sub_boot_from_trace(const uint8_t *t, uint32_t n, uint32_t crc, uint8_t out[SUB_BOOT_LEN]);

#endif
