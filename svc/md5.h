#ifndef MD5_H
#define MD5_H
#include <stdint.h>
typedef struct { uint32_t h[4]; uint64_t len; uint8_t buf[64]; uint32_t fill; } md5_t;
void md5_init(md5_t *c);
void md5_update(md5_t *c, const void *p, uint32_t n);
void md5_final(md5_t *c, uint8_t out[16]);
#endif
