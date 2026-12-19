/* gcc's limits.h plus what POSIX adds */
#ifndef VD_LIMITS_H
#define VD_LIMITS_H
#include_next <limits.h>
#ifndef PATH_MAX
#define PATH_MAX 256
#endif
#endif
