/* open705 release installer - the decisions, without hardware (main/installer/policy.c). Compiled into the installer and, on
 * the host, into the unit and fuzz tests emu/inst/test_policy.c (scripts/test_all.sh rel-policy, ASan + UBSan). */
#ifndef INST_POLICY_H
#define INST_POLICY_H
#include <stdint.h>
#include "pkg.h"

/* the bundle: magic, header length + CRC, 3..6 parts, version / model NUL-terminated, every part 16-aligned with
 * 512 <= off and off + len <= blen (no 32-bit wrap), len 1..4 MiB, BOOTLDR / FWMAIN / SUBAPP present once each,
 * PKG_T_LZSS ("LZS1") or PKG_T_DEFL ("DFL1"), never both, only on BOOTLDR / FWMAIN / SUBAPP, with 1 <= osz <= 4 MiB, CRC-32 + SHA-256 of every part. Reads nothing outside b[0 .. blen). NULL = good, else the reason. */
const char *pkg_check(const uint8_t *b, uint32_t blen);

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

#endif
