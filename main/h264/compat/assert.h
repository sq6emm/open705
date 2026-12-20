#ifndef VD_ASSERT_H
#define VD_ASSERT_H
void vd_assert_fail(const char *what, const char *file, int line) __attribute__((noreturn));
#ifdef NDEBUG
#define assert(x) ((void)0)
#else
#define assert(x) ((x) ? (void)0 : vd_assert_fail(#x, __FILE__, __LINE__))
#endif
#ifndef __cplusplus
#define static_assert _Static_assert
#endif
#endif
