#ifndef SUBPROG_MD5_H
#define SUBPROG_MD5_H
#include <stdint.h>
/* MD5 (RFC 1321), only to check the integrity field of ICOM's .dat container */
void subprog_md5(const uint8_t *p, uint32_t n, uint8_t out[16]);
#endif
