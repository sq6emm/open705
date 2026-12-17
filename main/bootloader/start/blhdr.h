/* open705 bootloader - on-flash layout shared by the start code, the body and tools/mkbl.py.
 *
 * Flash map (16 MiB IS25LP128 at XIP 0x18000000):
 *   0x000000-0x0FFFFF  bootloader (1 MiB)
 *       0x000000  vectors + start code executed in place          (main/bootloader/start/start.S)
 *       0x000400  struct blhdr                                    (written by tools/mkbl.py)
 *       0x000444  u32 CRC-32 of block 0 with this word = FFFFFFFF (tools/mkbl.py; checked by `blupdate`,
 *                 main/bootloader/core/blupd.c - not by the start code)
 *       0x000800  part of the start code that runs from RAM 0x20004000 (main/bootloader/start/stage.c, cpu.S)
 *       0x010000  body: u32 csz, u32 osz, LZSS stream - the format of an ICOM main image, so
 *                 that ICOM's SD updater accepts and writes the file (docs/BOOTLOADER.md)
 *       0x0F0000  state block: boot-attempt bits of firmware-main (main/bootloader/core/fwm.c)
 *   0x100000-0xFFFFFF  firmware-main (15 MiB, to the end of the flash)
 */
#ifndef BLHDR_H
#define BLHDR_H

#define BL_XIP_BASE     0x18000000u
#define BL_REGION_OFF   0x00000000u
#define BL_REGION_LEN   0x00100000u
#define BL_MAIN_OFF     0x00100000u
#define BL_MAIN_LEN     0x00F00000u
#define BL_HDR_OFF      0x00000400u
#define BL_STAGE_OFF    0x00000800u     /* flash offset of the RAM part of the start code */
#define BL_STAGE_RAM    0x20004000u     /* where it runs (same address as ICOM's loader) */
#define BL_STAGE_MAX    0x00000F00u     /* 0x20004F20 = IOKEEP flag byte, as in ICOM's loader */
#define BL_BODY_OFF     0x00010000u     /* csz word; stream at +8 */
#define BL_STATE_OFF    0x000F0000u     /* last block of the region: boot-attempt bits (main/bootloader/core/fwm.c); never part of the body */
#define BL_BODY_CSZ_MAX (BL_STATE_OFF - BL_BODY_OFF - 8u)
#define BL_BODY_OSZ_MAX 0x0037B000u     /* image must end at/below 0x20380000 (same bound as the A/B stage) */
#define BL_LOAD         0x20005000u
#define BL_STACK_TOP    0x2084B000u     /* ICOM stage: sp literal at 0x18000124 */
#define BL_IOKEEP_FLAG  0x20004F20u     /* ICOM loader 0x20004998: DSFR bit 15 at reset */
#define BL_HDR_FMT      1u
#define BL_HANDOFF      0x4F373035u     /* r0 at the jump into the body ("O705"); r1 = &blhdr */

#ifndef __ASSEMBLER__
#include <stdint.h>
struct blhdr {
    char     magic[8];      /* "OPEN705B" */
    uint32_t fmt;           /* BL_HDR_FMT */
    uint32_t body_off;      /* BL_BODY_OFF */
    uint32_t body_len;      /* osz: bytes of the body once decompressed to RAM */
    uint32_t body_crc;      /* CRC-32 (zlib) of those bytes */
    uint32_t load;          /* BL_LOAD */
    uint32_t body_csz;      /* length of the LZSS stream */
    char     version[32];   /* text, NUL padded */
    uint32_t hdr_crc;       /* CRC-32 of the 0x40 bytes above */
};
#endif
#endif
