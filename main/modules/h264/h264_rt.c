/* open705 - module "H264": its run-time instead of main/modules/rt/modrt.c - the module's C library (main/h264/vlibc.c,
 * vlibc_str.c) already has memcpy / memset / strlen ... (the NEON copies of vd_memcpy); here only the API pointer and the AEABI
 * names gcc may emit. GPL-3.0-or-later. */
#include <stdint.h>
#include <stddef.h>
#include "o705mod.h"
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
const struct o705_modapi *o705_api;
void __aeabi_memcpy(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy4(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy8(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memmove(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memset(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memclr(void *d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr4(void *d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr8(void *d, size_t n) { memset(d, 0, n); }
