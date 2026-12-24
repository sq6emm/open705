/* open705 - module RADE: the C library calls the ported code makes that the port of codec2 does not have. The only malloc()s are the FFT
 * tables at open(): a small pool, reset by the next open(). */
#include <stddef.h>
#include <stdint.h>
static uint8_t pool[24576] __attribute__((aligned(16))); static uint32_t used;
void rade_rt_reset(void) { used = 0; }
void *malloc(size_t n) { void *p; n = (n + 15u) & ~(size_t)15u; if (n > sizeof pool - used) return 0; p = pool + used; used += n; return p; }
void free(void *p) { (void)p; }
void abort(void) { for (;;) __builtin_trap(); }
/* the port's math has no double exp(): the float one (FARGAN's gain and pitch period need no more) */
float expf(float);
double exp(double x) { return (double)expf((float)x); }
void c2p_assert_fail(const char *e, const char *f, int l) { (void)e; (void)f; (void)l; __builtin_trap(); }   /* -> rtcore/fault.c: the test is dropped */
/* the receiver's verbose prints (rx->verbose, never set here) */
void *const stderr = 0;
int fprintf(void *f, const char *s, ...) { (void)f; (void)s; return 0; }
size_t fwrite(const void *p, size_t a, size_t b, void *f) { (void)p; (void)a; (void)f; return b; }
