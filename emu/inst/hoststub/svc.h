/* host stand-in for main/bootloader/core/svc.h: only what main/installer/policy.c and main/bootloader/core/sha256.c use (emu/inst/test_policy.c) */
#ifndef SVC_H
#define SVC_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define BL_REGION_LEN  0x00100000u
#define STATE_OFF      0x000F0000u
#define FWM_REGION_LEN 0x00F00000u      /* = main/bootloader/core/svc.h (firmware-main checks, policy.c fwm_stream_check) */
#define FWM_LOAD_LO    0x20100000u
#define FWM_LOAD_HI    0x20A00000u
struct fwm_hdr {
    char     magic[8];
    uint32_t hver, flags;
    char     version[32];
    uint32_t load, entry, len, crc;
    uint8_t  sha[32];
    uint8_t  zero[156];
    uint32_t hcrc;
};
uint32_t crc32_upd(uint32_t crc, const void *p, uint32_t n);
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; uint32_t fill; } sha256_t;
void sha256_init(sha256_t *c);
void sha256_update(sha256_t *c, const void *p, uint32_t n);
void sha256_final(sha256_t *c, uint8_t out[32]);
#endif
