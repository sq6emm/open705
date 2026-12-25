/* open705 release installer - the bundle inside the installer image (written by tools/mkrelease.py, read by main/installer/main.c).
 *
 * The installer is an ordinary firmware-main package (.fwm, docs/BOOTLOADER.md): code first, then this bundle
 * (section .bundle, main/installer/bundle.S). All fields little-endian. Layout (docs/RELEASE_PACKAGES.md "Format"):
 *
 *   +0    char  magic[8]        "O705PKG1"
 *   +8    u32   hdr_len         512
 *   +12   u32   nparts          number of used entries in part[]
 *   +16   char  version[32]     release version YYYYMMDDvNN (owner decision D5), NUL padded
 *   +48   char  model[16]       "IC-705"
 *   +64   u8    model_key[16]   ICOM model key of the radio type (ID block +0x40 of the bootloader body): E / J differ
 *   +80   u32   bl_min          lowest version (X << 16 | Y << 8) of the RUNNING bootloader the package may run under
 *   +84   u32   flags           PKG_F_*; 0 in a normal release
 *   +88   u32   hcrc            CRC-32 (zlib) of the 512 header bytes with this word taken as 0
 *   +92   ..    zero up to +128
 *   +128  struct pkg_part part[6]   (64 bytes each)
 *
 * Part data follows the header, each part 16-byte aligned, inside the bundle (off >= 512, off + len <= bundle length);
 * off is counted from the start of the bundle. version[] and model[] are NUL-terminated inside their fields.
 * Checked by main/installer/policy.c pkg_check() (installer) and tools/mkrelease.py parse_bundle() (build). */
#ifndef PKG_H
#define PKG_H
#include <stdint.h>

#define PKG_MAGIC   "O705PKG1"
#define PKG_HDR_LEN 512u
#define PKG_MAXPART 6

/* flags: PKG_F_BL_UPDATE = "bootloader update allowed". Off in every normal release (tools/build_release.sh sets it only
 * with BL_UPDATE_ALLOWED=1). Even with it set the installer writes the bootloader only when the card holds
 * \OPEN705\ALLOW_BL.TXT whose text is exactly the package's bootloader build id and the build ids differ. */
#define PKG_F_BL_UPDATE 0x00000001u
/* flags: PKG_F_STAGE1 = the bundle of the STEP-1 installer of the two-step install (docs/RELEASE_PACKAGES.md "Two-step install",
 * since release v0.5): BOOTLDR (+ NOTICE) only. Package A (ICOM's SD update, range 2 = at most 0x110000 bytes) carries this small
 * installer; it takes the full package B (installer + every part) from the card, checks it (policy.c stage2_check) and leaves
 * firmware-main to the bootloader, which installs \recovery.dat by itself. */
#define PKG_F_STAGE1    0x00000002u

/* part type bit PKG_T_LZSS: the part is stored compressed (since 20261215v06: firmware-main and sub-CPU only, so that
 * package B stays within the 0x110000 bytes ICOM's updater writes for package A - docs/RELEASE_PACKAGES.md "Size rule").
 * Stored data = char magic[4] "LZS1", u32 osz (uncompressed length, 1..PKG_PART_MAX), then an LZSS stream of exactly
 * len - 8 bytes in the bootloader body's format (Okumura, 4 KiB window, r = 0xFEE; main/bootloader/core/blupd.c lzss()). CRC-32 and
 * SHA-256 of the part table cover the STORED bytes; the decompressed part is then checked by its own format (fwm
 * header CRC + payload CRC-32 + SHA-256, sub-CPU CRC word). The low 14 bits are the PKG_* type. */
#define PKG_T_LZSS   0x8000u
#define PKG_LZ_MAGIC "LZS1"
/* part type bit PKG_T_DEFL (since 20261218: the firmware outgrew package B's limit with LZSS): the part is stored as
 * char magic[4] "DFL1", u32 osz (1..PKG_PART_MAX), then a raw deflate stream (RFC 1951, no zlib header) of exactly
 * len - 8 bytes that decodes to exactly osz bytes (policy.c inflate_dec). Same parts and the same checks as PKG_T_LZSS;
 * never both bits on one part. */
#define PKG_T_DEFL   0x4000u
#define PKG_DF_MAGIC "DFL1"
#define PKG_T_COMP   (PKG_T_LZSS | PKG_T_DEFL)
#define PKG_PART_MAX 0x400000u      /* a part (stored and decoded), except firmware-main: */
/* firmware-main up to its flash region (since 20261225: 6.2 MB with the RADE V2 weights; the installer streams it, pstream_*) */
#define PKG_FWM_MAX  0x00F00000u

enum {
    PKG_BOOTLOADER = 1,    /* bootloader region image, trailing FF trimmed; arg0 = full region length (0x100000) */
    PKG_FWMAIN     = 2,     /* firmware-main package (.fwm, O705FWM1 header + payload) */
    PKG_SUBAPP     = 3,     /* sub-CPU application; arg0 = sub flash offset (0x2000), arg1 = CRC word the image carries
                             * at its end (what FD 02 of the open sub firmware reports); ver = 0x0212 for 2.12 */
    PKG_NOTICE     = 4,     /* text: GPL-3 notice, versions, source pointer */
};

struct pkg_part {          /* 64 bytes */
    char     name[8];       /* "BOOTLDR", "FWMAIN", "SUBAPP", "NOTICE" (NUL padded) */
    uint16_t type, ver;     /* PKG_* (| PKG_T_LZSS or PKG_T_DEFL when compressed), version of the part as 0xXXYY (bootloader 0x0200, sub-CPU 0x0212; 0 = see its own header) */
    uint32_t off, len, crc;
    uint8_t  sha[32];       /* SHA-256 of the part bytes */
    uint32_t arg0, arg1;
};

struct pkg_hdr {
    char     magic[8];
    uint32_t hdr_len, nparts;
    char     version[32];
    char     model[16];
    uint8_t  model_key[16];
    uint32_t bl_min, flags, hcrc;
    uint8_t  zero[36];
    struct pkg_part part[PKG_MAXPART];
};
_Static_assert(sizeof(struct pkg_part) == 64 && sizeof(struct pkg_hdr) == PKG_HDR_LEN, "pkg.h layout");

#endif
