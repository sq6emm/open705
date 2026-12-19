/* open705 - the codec2 port's run-time (port/c2_port.c): the heap arena and the fault hook of the FreeDV engine */
#ifndef C2_PORT_H
#define C2_PORT_H
#include <stdint.h>
typedef struct c2p_file FILE_T;
struct c2p_heap_stats { uint32_t arena, in_use, peak, allocs, frees, fails; };
void c2p_heap_init(void *base, uint32_t bytes);      /* the whole heap (every earlier block forgotten) */
void c2p_heap_stats(struct c2p_heap_stats *s);
void c2p_set_fail_hook(void (*h)(const char *expr, const char *file, int line));   /* assert / exit / abort / a bad free: h must not return */
void c2p_assert_fail(const char *expr, const char *file, int line) __attribute__((noreturn));
#endif
