/* open705 - freestanding <assert.h> for the codec2 port: a failed assertion calls c2p_assert_fail (port/c2_port.c), which the
 * firmware glue turns into a fault of the FreeDV engine only (main/firmware/fdv: the engine is dropped, the radio goes on) */
#ifndef C2P_ASSERT_H
#define C2P_ASSERT_H
void c2p_assert_fail(const char *expr, const char *file, int line) __attribute__((noreturn));
#ifdef NDEBUG
#define assert(e) ((void)0)
#else
#define assert(e) ((e) ? (void)0 : c2p_assert_fail(#e, __FILE__, __LINE__))
#endif
#endif
