#ifndef VD_INTTYPES_H
#define VD_INTTYPES_H
#include <stdint.h>
/* arm-none-eabi: int32_t is long, int64_t is long long */
#define PRId8 "d"
#define PRId16 "d"
#define PRId32 "ld"
#define PRIi32 "li"
#define PRIu32 "lu"
#define PRIx32 "lx"
#define PRIX32 "lX"
#define PRId64 "lld"
#define PRIi64 "lli"
#define PRIu64 "llu"
#define PRIx64 "llx"
#define PRIX64 "llX"
#define PRIu8 "u"
#define PRIu16 "u"
#define PRIx8 "x"
#define PRIx16 "x"
#define PRIdPTR "d"
#define PRIuPTR "u"
#define PRIxPTR "x"
#define SCNd64 "lld"
#define SCNi64 "lli"
#define SCNu64 "llu"
#define SCNd32 "ld"
#define SCNu32 "lu"
#endif
